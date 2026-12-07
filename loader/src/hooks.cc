// Engine hooks (MinHook; every target is prologue-checked by Resolve()).
//
// * LoadBigFileIndex: when the game mounts its first stock index, mount every mod archive right
//   after it through the same engine function. Lookup order does not matter because mod archives
//   only contain new uids (sdpack refuses clashes).
// * Weapon StaticInit (called once from InitGameSystems at GOG 0x422108, no args): stock
//   PropertySets are loaded and the weapon table is built; ItemProfiles is built later in the same
//   function (0x422C4E) -> RegisterContent runs here so mod items get their profiles.
// * InitGameSystems: logged only (boot finished).
// * GameStateInGame update (per frame, game thread): GameFrame (debug spawn hotkey). Our work runs
//   before the original, which is then tail-called so its return value passes through untouched.
#include "hooks.hh"
#include "engine.hh"
#include "content.hh"
#include "log.hh"
#include "config.hh"
#include "npcspawn.hh"
#include "audio.hh"
#include "lipsync.hh"
#include "modmenu.hh"
#include "gore.hh"
#include "infantryai.hh"
#include "expanded_movesets.hh"
#include "qolfixes.hh"
#include "spatch.hh"
#include "cut_content.hh"
#include "jason.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>

namespace sdmod
{
    bool InstallVehWeapon(); // vehweapon.cc
    void VehLhdInit();       // vehlhd.cc
    static std::vector<Mod> gMods;
    static bool gMounted;

    using LoadBigFileIndex_t = char(__fastcall*)(const char*, bool);
    static LoadBigFileIndex_t gLoadBigFileIndex;
    // both called with no argument setup and the result unused (GOG 0xA40509 / 0x422108)
    using Void_t = void(__fastcall*)();
    static Void_t gInitGameSystems;
    static Void_t gWeaponStaticInit;
    using InGameUpdate_t = uint64_t(__fastcall*)(void*, float);
    static InGameUpdate_t gInGameUpdate;

    static void MountMods()
    {
        for (auto& m : gMods) {
            for (auto& a : m.archives) {
                char ok = gLoadBigFileIndex(a.c_str(), false);
                Log("[%s] mount %s: %s", m.id.c_str(), a.c_str(), ok ? "ok" : "FAILED");
            }
        }
    }

    static char __fastcall HookLoadBigFileIndex(const char* index_filename, bool load_debug_names)
    {
        char r = gLoadBigFileIndex(index_filename, load_debug_names);
        Log("stock index %s -> %d", index_filename ? index_filename : "(null)", r);
        if (!gMounted) {
            gMounted = true;
            if (gConfig.mount) MountMods();
        }
        return r;
    }

    static void __fastcall HookWeaponStaticInit()
    {
        gWeaponStaticInit();
        Log("weapon StaticInit done; registering mod content");
        RegisterContent(gMods);
    }

    static void __fastcall HookInitGameSystems()
    {
        gInitGameSystems();
        Log("InitGameSystems done");
    }

    static uint64_t __fastcall HookInGameUpdate(void* self, float dt)
    {
        GameFrame();
        return gInGameUpdate(self, dt);
    }

    static bool Hook(const Func& f, void* detour, void** orig)
    {
        void* p = Resolve(f);
        if (!p) return false;
        if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
            Log("hook FAILED: %s", f.name);
            return false;
        }
        Log("hooked %s at +%llX", f.name, (unsigned long long)(reinterpret_cast<uintptr_t>(p) - Base()));
        return true;
    }

    void InstallHooks(std::vector<Mod> mods)
    {
        gMods = std::move(mods);
        if (MH_Initialize() != MH_OK) {
            Log("MinHook init failed");
            return;
        }
        InstallEngineLog();
        InstallFastBoot();
        InstallPlayableJason(gMods);
        InstallTrueCrowdGuard();
        InstallTrueCrowdAdditions(gMods);
        if (!InstallNpcSpawn()) Log("NPC test spawn unavailable on this build");
        if (!InstallVehWeapon()) Log("vehicle weapons (vehweapon.cc) inactive");
        VehLhdInit();
        if (!Hook(eng::LoadBigFileIndex, reinterpret_cast<void*>(&HookLoadBigFileIndex), reinterpret_cast<void**>(&gLoadBigFileIndex)))
            Log("archive mounting unavailable on this build");
        if (!Hook(eng::WeaponStaticInit, reinterpret_cast<void*>(&HookWeaponStaticInit), reinterpret_cast<void**>(&gWeaponStaticInit)))
            Log("content registration unavailable on this build");
        Hook(eng::InitGameSystems, reinterpret_cast<void*>(&HookInitGameSystems), reinterpret_cast<void**>(&gInitGameSystems));
        InstallContentHooks(gMods);
        InstallAudio(gMods);
        InstallLipsync(gMods);
        InstallModMenu(gMods);
        const auto enabled = [](const char* id) {
            for (const auto& mod : gMods) if (_stricmp(mod.id.c_str(), id) == 0) return true;
            return false;
        };
        if (enabled("spatch")) InstallSpatch(gMods);
        InstallQolFixes(gMods);
        InstallInfantryAI(gMods);
        InstallGore(gMods);
        if (enabled("expanded_movesets")) InstallExpandedMovesets(gMods);
        if (enabled("cut_content")) InstallCutContent(gMods);
        if (!Hook(eng::GameStateInGameUpdate, reinterpret_cast<void*>(&HookInGameUpdate), reinterpret_cast<void**>(&gInGameUpdate)))
            Log("in-game frame hook unavailable (no debug spawn)");
    }
}
