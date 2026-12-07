// Content registration, all additive. Runs right after the engine's weapon StaticInit (GOG call
// at 0x422108), i.e. after stock PropertySets load and before ItemProfiles is built (0x422C4E).
//
//  1. preload: each `[mod] preload=` file is queued on the DataStreamer like the boot's global
//     files (prio 0x2000, flags 7) and kept resident, so its rigs/models/textures are registered
//     before anything spawns (a weapon's rig is looked up by RigName).
//  2. item slots: each `[items] key=profile` gets one of the engine's reserved DLC inventory
//     slots (eINVENTORY_ITEM_DLC_01..25) that no stock data uses (no propprofiles-manifest
//     entry) and no other mod holds. Assignments persist in sdmod\slots.ini so saves stay valid.
//  3. XML: `@ITEM:key@` tokens are replaced with the slot names (copy in sdmod\cache\<mod>\) and
//     the file goes through the engine's own PropertySetManager::NewLoadXML. A set whose name
//     exists before the mod loads is refused, so a mod can never redefine a stock set.
//  4. weapons: use the engine's initializer for mod weapons, retaining overflow records separately.
//  5. item profiles: while ItemProfiles is being built, Get<qSymbol>(propprofiles-manifest,
//     slot) is answered with the mod's profile set ONLY when the stock manifest has no entry.
//  6. debug: F8 spawns the next mod weapon in front of the player (game thread).
#include "content.hh"
#include "engine.hh"
#include "log.hh"
#include "config.hh"
#include "npcspawn.hh"
#include "spawnmenu.hh"
#include "incheon_render.hh"
#include "incheon_intro.hh"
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
#include <string>
#include <string_view>
#include <fstream>
#include <sstream>
#include <map>
#include <unordered_set>
#include <cmath>
#include <atomic>
#include "playervault.hh"

namespace sdmod
{
    using namespace eng;
    int ActivatePhysics(void* simObject); // tcguard.cc
    extern bool gTraceSpawn;             // tcguard.cc

    using NewLoadXML_t = void*(__fastcall*)(const char*, bool&);
    using FindPropertySet_t = void*(__fastcall*)(const qSymbol&);
    // void WeaponTypeInfo::InitFromPropertySet(WeaponTypeInfo* this, qPropertySet*)
    using InitWeaponType_t = void(__fastcall*)(void*, void*);
    using SpawnObject_t = void*(__fastcall*)(const qSymbol&, void*, const qMatrix44&, int, void*, void*);
    using QueueStream_t = bool(__fastcall*)(StreamHandle&, const char*, int, int, uint32_t, void*, void*);
    using GetSymbol_t = qSymbol*(__fastcall*)(void*, const qSymbol&, uint32_t);
    using Void_t = void(__fastcall*)();

    struct SpawnableWeapon { std::string mod, set, label; void* propset; };
    static std::vector<SpawnableWeapon> gWeapons;
    static std::vector<Mod>* gModsRef;
    struct PendingPhysics { void* so; int frames; };
    static std::vector<PendingPhysics> gPendingPhysics;
    static SpawnObject_t gSpawn;
    static unsigned gSpawnCount;

    // item profile fallback (5)
    static void* gManifest;
    static std::map<uint32_t, qSymbol> gProfileFallback; // slot symbol uid -> mod profile set symbol
    static GetSymbol_t gGetSymbol;      // trampoline once hooked
    static GetSymbol_t gGetSymbolRaw;   // the engine function
    static void* gGetSymbolTarget;
    static bool gInItemProfiles;
    static Void_t gItemProfilesInit;

    // item enum / icon / text fallbacks
    struct Binding { void* prev; void* next; uint32_t uid; int32_t value; int32_t index; int32_t aux; };
    using ResolveBinding_t = bool(__fastcall*)(void*, Binding*);
    static ResolveBinding_t gResolveBinding;
    using GetIcon_t = bool(__fastcall*)(int, const char**, const char**);
    static GetIcon_t gGetIcon;
    using GetString_t = const char*(__fastcall*)(void*, uint32_t);
    static GetString_t gGetString;
    struct IconDef { std::string icon, pack; };
    static std::map<int, IconDef> gIcons;          // item enum value -> icon (persistent strings)
    static std::map<uint32_t, std::string> gStrings; // qStringHashUpper32(key) -> UTF-8 text

    uint32_t Hash32(const char* s)
    {
        // qSymbol uid = CRC32 (poly 0x04C11DB7, MSB first, seed ~0), case-sensitive
        static uint32_t table[256];
        if (!table[1]) {
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i << 24;
                for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
                table[i] = c;
            }
        }
        uint32_t h = 0xFFFFFFFFu;
        for (; *s; ++s) h = (h << 8) ^ table[((h >> 24) ^ static_cast<uint8_t>(*s)) & 0xFF];
        return h;
    }

    static uint32_t NumWeaponTypes() { return *reinterpret_cast<uint32_t*>(Base() + kNumWeaponTypeInfos); }

    static constexpr uint32_t kStockWeaponCapacity = 120;
    struct alignas(8) WeaponTypeRecord { uint8_t data[0x18]{}; };
    static std::map<uint32_t, WeaponTypeRecord> gOverflowWeapons;
    using ConstructWeaponProperties = void*(__fastcall*)(void*, void*, void*, void*);
    static ConstructWeaponProperties gConstructWeaponProperties;

    uint8_t* FindRegisteredWeaponType(uint32_t uid)
    {
        const auto extension = gOverflowWeapons.find(uid);
        if (extension != gOverflowWeapons.end()) return extension->second.data;
        auto* table = reinterpret_cast<uint8_t*>(Base() + kWeaponTypeInfos);
        for (uint32_t i = 0, count = NumWeaponTypes(); i < count && i < kStockWeaponCapacity; ++i) {
            auto* entry = table + i * sizeof(WeaponTypeRecord);
            if (*reinterpret_cast<uint32_t*>(entry) == uid) return entry;
        }
        return nullptr;
    }

    bool IsRegisteredWeaponType(const uint8_t* type)
    {
        const uintptr_t address = reinterpret_cast<uintptr_t>(type);
        const uintptr_t table = Base() + kWeaponTypeInfos;
        if (address >= table && address - table < kStockWeaponCapacity * sizeof(WeaponTypeRecord))
            return (address - table) % sizeof(WeaponTypeRecord) == 0;
        for (const auto& entry : gOverflowWeapons)
            if (entry.second.data == type) return true;
        return false;
    }

    static void* __fastcall HookConstructWeaponProperties(void* self, void* object, void* set, void* params)
    {
        auto* result = static_cast<uint8_t*>(gConstructWeaponProperties(self, object, set, params));
        if (result && set) {
            auto& type = *reinterpret_cast<uint8_t**>(result + 0xB0);
            if (!type) {
                auto* properties = static_cast<uint8_t*>(set);
                // Spawn can wrap the weapon set. Resolve the same first parent
                // that the stock constructor uses for its table lookup.
                if (*reinterpret_cast<uint16_t*>(properties + 0x46)) {
                    static constexpr Func kParent{"qPropertySet::GetParent", 0, 0x1F7070,
                        "89 54 24 10 48 89 4C 24 08 48 83 EC 48"};
                    static const auto parent =
                        reinterpret_cast<uint8_t*(__fastcall*)(void*, unsigned)>(Resolve(kParent));
                    if (parent) properties = parent(set, 0);
                }
                if (properties) {
                    const auto uid = *reinterpret_cast<uint32_t*>(properties + 0x40);
                    const auto entry = gOverflowWeapons.find(uid);
                    if (entry != gOverflowWeapons.end()) {
                        type = entry->second.data;
                    } else if (!gOverflowWeapons.empty()) {
                        Log("weapon properties: no registered type for %08X", uid);
                    }
                }
            }
        }
        return result;
    }

    static bool InstallOverflowWeaponLookup()
    {
        static constexpr Func kConstructor{"SimObjectWeaponPropertiesComponent::constructor", 0, 0x519420,
            "48 8B C4 48 89 48 08 55 57 41 54 41 56 41 57"};
        auto* site = reinterpret_cast<void*>(Resolve(kConstructor));
        if (!site || MH_CreateHook(site, reinterpret_cast<void*>(&HookConstructWeaponProperties),
                reinterpret_cast<void**>(&gConstructWeaponProperties)) != MH_OK)
            return false;
        return MH_EnableHook(site) == MH_OK;
    }

    static std::string SlotName(int i)
    {
        char b[40];
        sprintf_s(b, "eINVENTORY_ITEM_DLC_%02d", i);
        return b;
    }

    static bool SlotUsedByStock(int i)
    {
        if (!gManifest || !gGetSymbolRaw) return i == 3; // DLC_03 = Silver Baller (stock data)
        qSymbol s{ Hash32(SlotName(i).c_str()) };
        return gGetSymbolRaw(gManifest, s, 1) != nullptr;
    }

    static void AssignSlots(std::vector<Mod>& mods)
    {
        const char* ini = "sdmod\\slots.ini";
        char full[MAX_PATH];
        GetFullPathNameA(ini, MAX_PATH, full, nullptr);
        std::map<int, std::string> taken; // slot -> owner "mod.key"
        for (int i = 1; i <= 25; ++i) if (SlotUsedByStock(i)) taken[i] = "<stock>";
        // keep previous assignments first (stable across sessions / saves)
        for (auto& m : mods) for (auto& it : m.items) {
            std::string owner = m.id + "." + it.key;
            int prev = GetPrivateProfileIntA("slots", owner.c_str(), 0, full);
            if (prev >= 1 && prev <= 25 && !taken.count(prev)) { taken[prev] = owner; it.slot = SlotName(prev); it.index = kItemDLC01 - 1 + prev; }
            else if (prev) Log("[%s] item %s: previous slot DLC_%02d is no longer free", m.id.c_str(), it.key.c_str(), prev);
        }
        for (auto& m : mods) for (auto& it : m.items) {
            if (!it.slot.empty()) continue;
            std::string owner = m.id + "." + it.key;
            for (int i = 1; i <= 25; ++i) {
                if (taken.count(i)) continue;
                taken[i] = owner;
                it.slot = SlotName(i);
                it.index = kItemDLC01 - 1 + i;
                WritePrivateProfileStringA("slots", owner.c_str(), std::to_string(i).c_str(), full);
                break;
            }
            if (it.slot.empty()) Log("[%s] item %s: no free DLC inventory slot left (25 max)", m.id.c_str(), it.key.c_str());
        }
        for (auto& m : mods) for (auto& it : m.items) {
            if (it.slot.empty()) continue;
            Log("[%s] item %s -> %s (profile %s)", m.id.c_str(), it.key.c_str(), it.slot.c_str(), it.profile.empty() ? "none" : it.profile.c_str());
            // stock ammo items have no profile either; only items with one get the fallback
            if (!it.profile.empty()) gProfileFallback[Hash32(it.slot.c_str())] = qSymbol{ Hash32(it.profile.c_str()) };
            if (!it.icon.empty()) gIcons[it.index] = { it.icon, it.iconPack };
        }
    }

    // Copy an XML with @ITEM:key@ replaced; returns the path to load (original if no tokens).
    static std::string Preprocess(const Mod& m, const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f) return path;
        std::stringstream ss;
        ss << f.rdbuf();
        std::string s = ss.str(), out;
        bool changed = false;
        size_t i = 0;
        while (i < s.size()) {
            size_t a = s.find("@ITEM:", i);
            if (a == std::string::npos) { out += s.substr(i); break; }
            size_t b = s.find('@', a + 6);
            if (b == std::string::npos) { out += s.substr(i); break; }
            std::string key = s.substr(a + 6, b - a - 6), val;
            for (auto& it : m.items) if (it.key == key) val = it.slot;
            if (val.empty()) { Log("[%s] %s: unknown or unassigned item token @ITEM:%s@", m.id.c_str(), path.c_str(), key.c_str()); val = "eINVENTORY_ITEM_INVALID"; }
            out += s.substr(i, a - i) + val;
            changed = true;
            i = b + 1;
        }
        if (!changed) return path;
        std::string dir = "sdmod\\cache\\" + m.id;
        CreateDirectoryA("sdmod\\cache", nullptr);
        CreateDirectoryA(dir.c_str(), nullptr);
        std::string dst = dir + "\\" + path.substr(path.find_last_of("\\/") + 1);
        std::ofstream o(dst, std::ios::binary);
        o << out;
        return dst;
    }

    static void Preload(const Mod& m)
    {
        auto queue = reinterpret_cast<QueueStream_t>(Resolve(QueueStream));
        if (!queue) return;
        for (auto& p : m.preload) {
            {
                // texture sets (*_tsNNN.perm.bin) crash this stream pool (verified with stock files)
                std::string low = p;
                for (auto& ch : low) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                size_t ts = low.rfind("_ts");
                if (ts != std::string::npos && ts + 3 < low.size() && isdigit(static_cast<unsigned char>(low[ts + 3]))) {
                    Log("[%s] preload %s: SKIPPED (texture sets cannot be preloaded; the object streams them itself)", m.id.c_str(), p.c_str());
                    continue;
                }
            }
            auto* h = new StreamHandle(); // kept for the lifetime of the process (resident)
            // same parameters the game uses for its gameplay-global loads (GOG call at 0x2348E3):
            // DATA_GAMEPLAY_GLOBAL, prio 0x2000, flags 1 (FIXED). That pool is not ready during boot
            // (queuing there corrupted the heap), so this runs on the first in-game frame.
            bool ok = queue(*h, p.c_str(), 5 /* DATA_GAMEPLAY_GLOBAL */, 0x2000, 1 /* FIXED */, nullptr, nullptr);
            Log("[%s] preload %s: %s", m.id.c_str(), p.c_str(), ok ? "queued" : "FAILED");
        }
    }

    static qSymbol* __fastcall HookGetSymbol(void* set, const qSymbol& name, uint32_t depth)
    {
        qSymbol* r = gGetSymbol(set, name, depth);
        if (!r && gInItemProfiles && set == gManifest) {
            auto it = gProfileFallback.find(name.mUID);
            if (it != gProfileFallback.end()) return &it->second;
        }
        return r;
    }

    static void __fastcall HookItemProfilesInit()
    {
        gInItemProfiles = true;
        if (gGetSymbolTarget) MH_EnableHook(gGetSymbolTarget);
        gItemProfilesInit();
        if (gGetSymbolTarget) MH_DisableHook(gGetSymbolTarget);
        gInItemProfiles = false;
        Log("ItemProfiles built with %zu mod item profile(s)", gProfileFallback.size());
    }

    // DLC_xx item names are valid enum values (the symbol table at 0x23B8540 has them) but
    // InventoryItems.xml lacks them; answer only those, only when the stock resolve fails.
    static bool __fastcall HookResolveBinding(void* self, Binding* b)
    {
        bool r = gResolveBinding(self, b);
        if (r || !b || self != reinterpret_cast<void*>(Base() + kInventoryItemEnum)) return r;
        auto syms = reinterpret_cast<const uint32_t*>(Base() + kInventoryItemSymbols);
        for (int i = kItemDLC01; i <= kItemDLC25; ++i) {
            if (syms[i] == b->uid) {
                b->value = i;
                return true;
            }
        }
        return r;
    }

    static bool __fastcall HookGetIcon(int item, const char** pack, const char** icon)
    {
        bool r = gGetIcon(item, pack, icon);
        if (pack && !*pack) {
            auto it = gIcons.find(item);
            if (it != gIcons.end()) {
                *pack = it->second.pack.c_str();
                if (icon) *icon = it->second.icon.c_str();
                return true;
            }
        }
        return r;
    }

    static const char* __fastcall HookGetString(void* self, uint32_t key)
    {
        const char* r = gGetString(self, key);
        if (r) return SpatchTranslateString(r);
        auto it = gStrings.find(key);
        return it != gStrings.end() ? it->second.c_str() : nullptr;
    }

    static uint32_t HashUpper32(const std::string& s)
    {
        std::string u = s;
        for (auto& c : u) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        return Hash32(u.c_str());
    }

    static void HookOptional(const Func& f, void* detour, void** orig, const char* what)
    {
        void* p = Resolve(f);
        if (p && MH_CreateHook(p, detour, orig) == MH_OK && MH_EnableHook(p) == MH_OK) Log("hooked %s", f.name);
        else Log("%s unavailable on this build", what);
    }

    using SetRegionVisible = void(__fastcall*)(uint8_t*, void*, bool);
    using ShowRegion = void(__fastcall*)(uint8_t*, void*, uint32_t, float);
    static SetRegionVisible gSetRegionVisible;
    static ShowRegion gShowRegion;
    static std::atomic<bool> gIncheonRegion{false};

    static std::atomic<bool> gIncheonSession{false};

    bool IncheonInstalled()
    {
        return GetFileAttributesA("sdmod\\mods\\incheon\\scenario.txt") != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA("sdmod\\mods\\incheon\\starting-save.dat") != INVALID_FILE_ATTRIBUTES;
    }

    bool IncheonSessionActive() { return gIncheonSession.load(std::memory_order_relaxed); }


    using DrawMinimapTiles = void(__fastcall*)(const uint8_t*, void*, const void*, uint32_t, uint32_t, const void*);
    static DrawMinimapTiles gDrawMinimapTiles;

    static std::atomic<bool> gIncheonMinimapReady{false};
    static std::atomic<bool> gIncheonWorldMapReady{false};

    static void __fastcall IncheonMinimapLoaded()
    {
        gIncheonMinimapReady.store(true, std::memory_order_release);
    }

    static void __fastcall IncheonWorldMapLoaded()
    {
        gIncheonWorldMapReady.store(true, std::memory_order_release);
    }

    void IncheonNavBakeFrame();
    void ResetIncheonNav();

    static void LoadIncheonMinimap()
    {
        static bool queued;
        if (!gDrawMinimapTiles || queued || !IncheonSessionActive()) return;
        static constexpr Func getManager{"UI texture pack manager", 0, 0x5C1990,
            "48 8B 05 01 E6 E6 01 C3"};
        static constexpr Func load{"Queue native UI texture pack", 0, 0x5C1D20,
            "48 8B C4 57 41 54 41 55 41 56 41 57 48 83 EC 50"};
        using Queue = void(__fastcall*)(void*, const char*, uint32_t, void(__fastcall*)(), void*);
        static const auto manager = reinterpret_cast<void*(__fastcall*)()>(Resolve(getManager));
        static const auto queue = reinterpret_cast<Queue>(Resolve(load));
        if (!manager || !queue) return;
        if (auto* ui = manager()) {
            queued = true;
            queue(ui, "Data\\Mods\\Incheon\\Minimap\\Island.perm.bin", 0x4000, IncheonMinimapLoaded, nullptr);
            queue(ui, "Data\\Mods\\Incheon\\Minimap\\IslandWorld.perm.bin", 0x4000, IncheonWorldMapLoaded, nullptr);
        }
    }

    using WorldMapRenderTiles_t = void(__fastcall*)(uint8_t*, void*);
    using WorldMapClamp_t = void(__fastcall*)(uint8_t*);
    using WorldMapInit_t = void(__fastcall*)(uint8_t*, void*);
    using MapLabelsLoad_t = void(__fastcall*)(void*, void*);
    static WorldMapRenderTiles_t gWorldMapRenderTiles;
    static WorldMapClamp_t gWorldMapClamp;
    static WorldMapInit_t gWorldMapInit;
    static MapLabelsLoad_t gMapLabelsLoad;
    static float gIncheonMapCenterX = 0.f;
    static float gIncheonMapCenterY = 0.f;
    static bool gIncheonMapCenterValid = false;
    static int gIncheonMapNeedsCenter = 0;
    static ULONGLONG gIncheonMapNextStepAt = 0;

    static void __fastcall HookWorldMapTiles(uint8_t* screen, void* view)
    {
        if (!IncheonSessionActive() || (!gIncheonWorldMapReady.load(std::memory_order_acquire) &&
            !gIncheonMinimapReady.load(std::memory_order_acquire))) {
            gWorldMapRenderTiles(screen, view);
            return;
        }
        static constexpr Func kWorldToScreen{"UITiledMapMath::WorldToScreen", 0, 0xBB780,
            "40 53 48 83 EC 20 F3 0F 10 15 72 11 5B 01 33 C0"};
        static constexpr Func kRenderGrid{"UIHKScreenWorldMap::RenderMapGrid", 0, 0x601470,
            "48 8B C4 4C 89 40 18 48 89 50 10 48 89 48 08 55"};
        using WorldToScreen_t = void(__fastcall*)(float*, const float*, const void*);
        using RenderGrid_t = void(__fastcall*)(void*, void*, const void*, int, int, int, float, const float*);
        static const auto worldToScreen = reinterpret_cast<WorldToScreen_t>(Resolve(kWorldToScreen));
        static const auto renderGrid = reinterpret_cast<RenderGrid_t>(Resolve(kRenderGrid));
        if (!worldToScreen || !renderGrid) {
            gWorldMapRenderTiles(screen, view);
            return;
        }
        // Closed-loop resolution-independent centering: wait 120ms between steps so Update() refreshes mMapGeo
        if (gIncheonMapNeedsCenter > 0 && GetTickCount64() >= gIncheonMapNextStepAt) {
            gIncheonMapNextStepAt = GetTickCount64() + 120;
            float pt0[2]{};
            const float islandCenter[2] = { -1185.f, -1095.f };
            worldToScreen(pt0, islandCenter, screen + 0xCEC);
            float bbW = 1920.f, bbH = 1080.f;
            IncheonBackBufferSize(bbW, bbH);
            const float errX = pt0[0] - bbW * 0.5f;
            const float errY = pt0[1] - bbH * 0.5f;
            if (fabsf(errX) > 6.f || fabsf(errY) > 6.f) {
                // Verified Pass 2G Jacobian: both X and Y converge cleanly in 1-2 steps with gain 0.50
                const float stepX = (std::max)(-600.f, (std::min)(600.f, errX * 0.50f));
                const float stepY = (std::max)(-600.f, (std::min)(600.f, errY * 0.50f));
                *reinterpret_cast<float*>(screen + 0xD24) += stepX;
                *reinterpret_cast<float*>(screen + 0xD28) -= stepY;
                --gIncheonMapNeedsCenter;
                Log("incheon: WorldMap centering step (%d left): mPos=%.1f,%.1f centerScreen=%.1f,%.1f target=%.0f,%.0f",
                    gIncheonMapNeedsCenter, *reinterpret_cast<float*>(screen + 0xD24), *reinterpret_cast<float*>(screen + 0xD28),
                    pt0[0], pt0[1], bbW * 0.5f, bbH * 0.5f);
            } else {
                gIncheonMapNeedsCenter = 0;
            }
            if (gIncheonMapNeedsCenter == 0) {
                gIncheonMapCenterX = *reinterpret_cast<float*>(screen + 0xD24);
                gIncheonMapCenterY = *reinterpret_cast<float*>(screen + 0xD28);
                gIncheonMapCenterValid = true;
                Log("incheon: native WorldMap centered on Wolmi-do (mPos=%.1f,%.1f zoom=%.2f centerScreen=%.1f,%.1f)",
                    gIncheonMapCenterX, gIncheonMapCenterY, *reinterpret_cast<float*>(screen + 0xD04), pt0[0], pt0[1]);
            }
        }
        struct FakeTileItem {
            uint8_t pad[0x18];
            const char* nameMinus6;
            uint8_t pad2[0x08];
        };
        static_assert(sizeof(FakeTileItem) == 0x28);
        struct FakeTexMgr {
            uint8_t pad[0x10];
            uint32_t count;
            uint32_t pad2;
            const FakeTileItem* items;
        };

        const bool hiRes = gIncheonWorldMapReady.load(std::memory_order_acquire);
        // 1. Fill full map area with deep AMS Korean Yellow Sea backdrop (extended west/north so zero seams ever show)
        if (hiRes) {
            static constexpr char kSeaName[] = "______SDMOD_INCHEON_SEA";
            static FakeTileItem seaItems[192]{};
            static bool seaInit = false;
            if (!seaInit) {
                seaInit = true;
                for (auto& item : seaItems) item.nameMinus6 = kSeaName;
            }
            const FakeTexMgr seaMgr{{}, 192, 0, seaItems};
            const float seaWorld[2] = { -3200.f, 2600.f };
            float seaScreen[2]{};
            worldToScreen(seaScreen, seaWorld, screen + 0xCEC);
            const float seaOffset[3] = { seaScreen[0], seaScreen[1], 0.f };
            renderGrid(screen, view, &seaMgr, 256, 16, 12, 1.0f, seaOffset);
        }

        // 2. Draw razor-sharp 1024x1024 1950s AMS expanded Wolmi-do island map (1073.35m x 1073.35m)
        static constexpr char kWorldName[] = "______SDMOD_INCHEON_WORLDMAP";
        static constexpr char kHudName[] = "______SDMOD_INCHEON_MINIMAP";
        const FakeTileItem islandItem{{}, hiRes ? kWorldName : kHudName, {}};
        const FakeTexMgr islandMgr{{}, 1, 0, &islandItem};
        const float islandWorld[2] = { -1720.f, -740.f };
        float islandScreen[2]{};
        worldToScreen(islandScreen, islandWorld, screen + 0xCEC);
        const float islandOffset[3] = { islandScreen[0], islandScreen[1], 0.f };
        renderGrid(screen, view, &islandMgr, hiRes ? 1024 : 256, 1, 1, hiRes ? 1.44f : 0.36f, islandOffset);
        static bool logged;
        if (!logged) {
            logged = true;
            Log("incheon: rendered expanded Wolmi-do 1950 AMS map natively inside UIHKScreenWorldMap (hires=%d)", hiRes);
        }
    }

    static void __fastcall HookWorldMapClamp(uint8_t* screen)
    {
        if (!IncheonSessionActive()) {
            gWorldMapClamp(screen);
            return;
        }
        if (!gIncheonMapCenterValid) return; // let initial Wolmi-do centering complete unclamped
        // Keep native World Map pan cleanly centered around expanded Wolmi-do
        auto& cx = *reinterpret_cast<float*>(screen + 0xD24);
        auto& cy = *reinterpret_cast<float*>(screen + 0xD28);
        cx = (std::max)(gIncheonMapCenterX - 650.f, (std::min)(gIncheonMapCenterX + 650.f, cx));
        cy = (std::max)(gIncheonMapCenterY - 560.f, (std::min)(gIncheonMapCenterY + 560.f, cy));
    }

    static void __fastcall HookWorldMapInit(uint8_t* screen, void* message)
    {
        // Raise native World Map max zoom while in Incheon so players can inspect Wolmi-do clearly
        auto& maxZoom = *reinterpret_cast<float*>(Base() + 0x208E724);
        maxZoom = IncheonSessionActive() ? 5.0f : 2.0f;
        gIncheonMapCenterValid = false;
        gIncheonMapNeedsCenter = 0;
        gWorldMapInit(screen, message);
        if (!IncheonSessionActive()) return;
        *reinterpret_cast<float*>(screen + 0xD24) = -1650.f;
        *reinterpret_cast<float*>(screen + 0xD28) = -730.f;
        *reinterpret_cast<float*>(screen + 0xD04) = 1.45f; // frame expanded 10x Wolmi-do generously on open
        gIncheonMapNeedsCenter = 6;
        gIncheonMapNextStepAt = GetTickCount64() + 120;
    }

    using CreateMapIcon_t = void*(__fastcall*)(void*, uint32_t, const char*, float, float);
    static CreateMapIcon_t gCreateMapIcon;
    using RenderRangeCircle_t = void(__fastcall*)(void*, void*, void*, void*);
    static RenderRangeCircle_t gRenderRangeCircle;

    static void __fastcall HookRenderRangeCircle(void* a, void* b, void* c, void* d)
    {
        // Suppress feathered translucent blue police radar circles on the minimap/WorldMap during Incheon
        if (IncheonSessionActive()) return;
        gRenderRangeCircle(a, b, c, d);
    }

    static void* __fastcall HookCreateMapIcon(void* mgr, uint32_t uid, const char* typeName, float x, float y)
    {
        // Only suppress cop_symbol (which attaches a blue radar radius); allow our own cop_foot_patrol_symbol blips
        if (IncheonSessionActive() && typeName &&
            (!strcmp(typeName, "cop_symbol") || !strcmp(typeName, "cop_vehicle_patrol_symbol")))
            return nullptr;
        return gCreateMapIcon(mgr, uid, typeName, x, y);
    }

    static void __fastcall HookMapLabelsLoad(void* widget, void* screen)
    {
        // Do not populate Hong Kong district names (Aberdeen, Central, North Point) over Wolmi-do
        if (IncheonSessionActive()) return;
        gMapLabelsLoad(widget, screen);
    }

    static void __fastcall HookMinimapTiles(const uint8_t* geometry, void* view, const void* color,
        uint32_t alphaState, uint32_t rasterState, const void* transform)
    {
        if (!IncheonSessionActive() || !gIncheonMinimapReady.load(std::memory_order_acquire) || geometry[0x34]) {
            gDrawMinimapTiles(geometry, view, color, alphaState, rasterState, transform);
            return;
        }

        static constexpr Func draw{"Draw native minimap rectangles", 0, 0xBFA10,
            "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18"};
        struct MapTile {
            float left, u0, right, u1, top, v0, bottom, v1;
            void* stockTile = nullptr;
        };
        using DrawTile = void(__fastcall*)(void*, const MapTile*, int, const void*, uint32_t, uint32_t, uint32_t, const void*);
        static const auto drawTile = reinterpret_cast<DrawTile>(Resolve(draw));
        if (!drawTile) {
            gDrawMinimapTiles(geometry, view, color, alphaState, rasterState, transform);
            return;
        }

        const auto* center = reinterpret_cast<const float*>(geometry + 8);
        constexpr float pixelsPerMetre = 3082.f / (2526.55493f + 2125.39209f);
        constexpr float mapSpanPx = 1024.f / 1.44f; // 711.111 map-px = 1073.35 m exact match to AMS WorldMap
        const float left = (-1720.f - center[0]) * pixelsPerMetre;
        const float top = (center[1] + 740.f) * pixelsPerMetre;
        const MapTile tile{left, 0.f, left + mapSpanPx, 1.f, top, 0.f, top + mapSpanPx, 1.f};
        static const uint32_t hiResTex = Hash32("SDMOD_INCHEON_WORLDMAP");
        static const uint32_t loResTex = Hash32("SDMOD_INCHEON_MINIMAP");
        const uint32_t texture = gIncheonWorldMapReady.load(std::memory_order_acquire) ? hiResTex : loResTex;
        drawTile(view, &tile, 1, color, texture, alphaState, rasterState, transform);
        static bool logged;
        if (!logged) {
            logged = true;
            Log("incheon: drew expanded 10x island map through the native HUD minimap (1024x1024)");
        }
    }

    static void __fastcall HookRegionVisible(uint8_t* widget, void* screen, bool visible)
    {
        const bool incheon = gIncheonRegion.load(std::memory_order_relaxed);
        gSetRegionVisible(widget, screen, visible && !incheon);
        if (incheon && screen) widget[2] = visible; // Keep the widget's mIsVisible bookkeeping in sync.
    }

    static void __fastcall HookRegionShow(uint8_t* widget, void* screen, uint32_t zone, float time)
    {
        if (!gIncheonRegion.load(std::memory_order_relaxed)) {
            gShowRegion(widget, screen, zone, time);
            return;
        }
        if (screen) HookRegionVisible(widget, screen, true);
    }

    // Developer switches for bisecting a problem without rebuilding: set the environment
    // variable SDMOD_DEBUG to a comma separated list of tokens before starting the game.
    static bool IncheonDebugFlag(const char* token)
    {
        static const std::string flags = [] {
            char value[256]{};
            GetEnvironmentVariableA("SDMOD_DEBUG", value, sizeof(value));
            return std::string(",") + value + ",";
        }();
        return flags.find(std::string(",") + token + ",") != std::string::npos;
    }

    using EnvironmentSettings = void(__fastcall*)(void*, float*, void*, void*);
    static EnvironmentSettings gEnvironmentSettings;

    static void __fastcall HookEnvironmentSettings(void* manager, float* environment, void* view, void* sky)
    {
        gEnvironmentSettings(manager, environment, view, sky);
        if (!IncheonWeatherEnabled() || !environment) return;
        // CB_EnvironmentSettings::FogStartStopSky at +0xA0.
        // Keep the distant stock city obscured behind the island scenery.
        float* fog = environment + 0xA0 / sizeof(float);
        static const int mode = [] {
            char settings[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            return static_cast<int>(GetPrivateProfileIntA("incheon", "island_fog", 1, settings));
        }();
        static unsigned logged;
        if (logged < 1) {
            ++logged;
            Log("incheon: environment fog %.2f %.2f %.2f %.2f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f (island_fog=%d)",
                fog[0], fog[1], fog[2], fog[3], fog[4], fog[5], fog[6], fog[7], fog[-4], fog[-3], fog[-2], fog[-1], mode);
        }
        // SDMOD_DEBUG=fogfar pushes the fog out so whatever stands behind it can be inspected.
        if (IncheonDebugFlag("fogfar")) { fog[0] = 5000.f; fog[1] = 20000.f; return; }
        if (mode == 0) return;
        if (fog[1] > 275.f && fog[0] >= 0.f) {
            fog[0] = (std::min)(fog[0], 75.f);
            fog[1] = 275.f;
        }
    }

    using SceneDrawModel = void(__fastcall*)(void*, const uint8_t*, float, float, const void*, unsigned);
    static SceneDrawModel gSceneDrawModel;
    static SRWLOCK gIncheonCollisionDrawLock = SRWLOCK_INIT;
    static std::unordered_set<uint32_t> gIncheonCollisionDrawIds;
    static unsigned(__fastcall* gSceneModelLod)(const uint8_t*, float);

    static void __fastcall HookSceneDrawModel(void* context, const uint8_t* model, float lodMetric,
        float blend, const void* view, unsigned flags)
    {
        static const bool bypass = IncheonDebugFlag("nosceneguard");
        if (!bypass && IncheonSessionActive() && model) {
            const auto* owner = *reinterpret_cast<const uint8_t* const*>(model + 0x28);
            if (owner) {
                const auto uid = *reinterpret_cast<const uint32_t*>(owner + 0x48);
                AcquireSRWLockShared(&gIncheonCollisionDrawLock);
                const bool collisionOnly = gIncheonCollisionDrawIds.count(uid) != 0;
                ReleaseSRWLockShared(&gIncheonCollisionDrawLock);
                if (collisionOnly) return;
            }
            if (owner && (*reinterpret_cast<const uint16_t*>(owner + 0x4C) & 0x2000)) {
                // The island has its own scenery. Suppress Hong Kong props across the strait
                // without reducing the distance at which island models can be drawn.
                if (const auto* node = *reinterpret_cast<const uint8_t* const*>(owner + kSimObjectTransform)) {
                    const float* position = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                    if (position[0] > -675.f || position[0] < -1740.f ||
                        position[1] > -744.f || position[1] < -1475.f) return;
                }
            }
            // Use the renderer's own LOD and blend pair. The selector can return
            // slot zero before its mesh has streamed, so skip only an empty slot.
            const unsigned lod = gSceneModelLod(model, lodMetric);
            if (lod >= 6 || !*reinterpret_cast<void* const*>(model + 0x590 + lod * sizeof(void*))) {
                static std::atomic_flag logged = ATOMIC_FLAG_INIT;
                if (!logged.test_and_set(std::memory_order_relaxed))
                    Log("incheon: skipped a scene model whose mesh LOD was not resident");
                return;
            }
        }
        gSceneDrawModel(context, model, lodMetric, blend, view, flags);
    }

    void InstallContentHooks(const std::vector<Mod>& mods)
    {
        if (IncheonInstalled()) {
            static constexpr Func selectLod{"Scene model LOD selection", 0, 0x3B60,
                "F3 0F 10 91 B8 05 00 00 33 D2 0F 28 C2"};
            static constexpr Func sceneDraw{"Scene render model submission", 0, 0x7340,
                "48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20"};
            gSceneModelLod = reinterpret_cast<decltype(gSceneModelLod)>(Resolve(selectLod));
            if (gSceneModelLod)
                HookOptional(sceneDraw, reinterpret_cast<void*>(&HookSceneDrawModel),
                    reinterpret_cast<void**>(&gSceneDrawModel), "Incheon scene model LOD guard");
            if (GetFileAttributesA("sdmod\\mods\\incheon\\minimap.bix") != INVALID_FILE_ATTRIBUTES) {
                static constexpr Func tiles{"UITiledMapWidget::DrawClipRects", 0, 0xBF720,
                    "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20"};
                HookOptional(tiles, reinterpret_cast<void*>(&HookMinimapTiles),
                    reinterpret_cast<void**>(&gDrawMinimapTiles), "Incheon HUD minimap");
                static constexpr Func worldTiles{"UIHKScreenWorldMap::RenderMapTiles", 0, 0x6013C0,
                    "48 89 5C 24 10 57 48 83 EC 50 F3 0F 10 05 AE 2A"};
                HookOptional(worldTiles, reinterpret_cast<void*>(&HookWorldMapTiles),
                    reinterpret_cast<void**>(&gWorldMapRenderTiles), "Incheon native World Map tiles");
                static constexpr Func worldClamp{"UIHKScreenWorldMap::ClampMapPos", 0, 0x5D4360,
                    "40 53 48 83 EC 50 48 8B 41 60 48 8B D9 0F 29 74"};
                HookOptional(worldClamp, reinterpret_cast<void*>(&HookWorldMapClamp),
                    reinterpret_cast<void**>(&gWorldMapClamp), "Incheon native World Map bounds");
                static constexpr Func worldInit{"UIHKScreenWorldMap::init", 0, 0x6372C0,
                    "40 55 56 48 83 EC 38 48 8B F1 E8 C1 89 3F 00 48"};
                HookOptional(worldInit, reinterpret_cast<void*>(&HookWorldMapInit),
                    reinterpret_cast<void**>(&gWorldMapInit), "Incheon native World Map framing");
                static constexpr Func mapLabels{"UIHKMapLabelsWidget::Load", 0, 0x5EBB80,
                    "48 85 D2 0F 84 22 04 00 00 48 8B C4 55 56 57 41"};
                HookOptional(mapLabels, reinterpret_cast<void*>(&HookMapLabelsLoad),
                    reinterpret_cast<void**>(&gMapLabelsLoad), "Incheon native World Map labels");
                static constexpr Func createIcon{"UIMapBlipManager::CreateIcon", 0, 0xBE980,
                    "40 56 57 41 56 48 83 EC 40 48 C7 44 24 20 FE FF"};
                HookOptional(createIcon, reinterpret_cast<void*>(&HookCreateMapIcon),
                    reinterpret_cast<void**>(&gCreateMapIcon), "Incheon police radar blip filter");
                static constexpr Func rangeCircle{"UITiledMapBlipGraphic::RenderRangeCircle", 0, 0xC73A0,
                    "48 8B C4 57 41 56 41 57 48 81 EC 10 01 00 00 48"};
                HookOptional(rangeCircle, reinterpret_cast<void*>(&HookRenderRangeCircle),
                    reinterpret_cast<void**>(&gRenderRangeCircle), "Incheon minimap range-circle filter");
            }
            static constexpr Func environment = { "TimeOfDayManager::GetEnvironmentSettings", 0, 0x6A1D0,
                "48 8B C4 55 53 56 57 41 56 48 8D A8 68 FE FF FF" };
            if (auto* address = Resolve(environment)) {
                if (MH_CreateHook(address, reinterpret_cast<void*>(&HookEnvironmentSettings),
                    reinterpret_cast<void**>(&gEnvironmentSettings)) == MH_OK && MH_EnableHook(address) == MH_OK)
                    Log("incheon: local fog profile attached");
            }
            static constexpr Func visible = { "UIHKRegionIndicatorWidget::Flash_SetVisible", 0x5E1DF0, 0x5E1F90,
                "48 85 D2 0F 84 C3 00 00 00 4C 8B DC" };
            static constexpr Func show = { "UIHKRegionIndicatorWidget::Flash_Show", 0x5E36F0, 0x5E3890,
                "48 85 D2 0F 84 CB 01 00 00 48 8B C4 55" };
            HookOptional(visible, reinterpret_cast<void*>(&HookRegionVisible),
                reinterpret_cast<void**>(&gSetRegionVisible), "Incheon region visibility");
            if (gSetRegionVisible)
                HookOptional(show, reinterpret_cast<void*>(&HookRegionShow),
                    reinterpret_cast<void**>(&gShowRegion), "Incheon region indicator");
        }
        for (auto& m : mods)
            for (auto& kv : m.strings) {
                uint32_t k = HashUpper32(kv.first);
                if (!gStrings.count(k)) gStrings[k] = kv.second;
                else Log("[%s] string %s defined twice; keeping the first", m.id.c_str(), kv.first.c_str());
            }
        if (gConfig.items) HookOptional(ResolveBinding, reinterpret_cast<void*>(&HookResolveBinding), reinterpret_cast<void**>(&gResolveBinding), "DLC item name resolve");
        if (gConfig.icons) HookOptional(GetInventoryItemIcon, reinterpret_cast<void*>(&HookGetIcon), reinterpret_cast<void**>(&gGetIcon), "mod item icons");
        if (gConfig.strings && !gStrings.empty())
            HookOptional(TranslatorGetString, reinterpret_cast<void*>(&HookGetString), reinterpret_cast<void**>(&gGetString), "mod strings");

        gGetSymbolRaw = reinterpret_cast<GetSymbol_t>(Resolve(GetSymbol));
        if (!gConfig.profiles) { Log("item profiles disabled by config"); return; }
        void* ip = Resolve(ItemProfilesInit);
        if (gGetSymbolRaw && ip &&
            MH_CreateHook(reinterpret_cast<void*>(gGetSymbolRaw), reinterpret_cast<void*>(&HookGetSymbol), reinterpret_cast<void**>(&gGetSymbol)) == MH_OK &&
            MH_CreateHook(ip, reinterpret_cast<void*>(&HookItemProfilesInit), reinterpret_cast<void**>(&gItemProfilesInit)) == MH_OK &&
            MH_EnableHook(ip) == MH_OK) {
            gGetSymbolTarget = reinterpret_cast<void*>(gGetSymbolRaw); // enabled only inside ItemProfiles init
            Log("item profile fallback hooks ready");
        } else {
            Log("item profile hooks unavailable: mod items will have no name/cost profile");
        }
    }

    void InstallItemAliases(const std::vector<Mod>& mods); // alias.cc
    void InstallClipSwaps(const std::vector<Mod>& mods);   // clipswap.cc
    void RegisterContent(std::vector<Mod>& mods)
    {
        auto loadXml = reinterpret_cast<NewLoadXML_t>(Resolve(NewLoadXML));
        auto find = reinterpret_cast<FindPropertySet_t>(Resolve(FindPropertySet));
        auto initWeapon = reinterpret_cast<InitWeaponType_t>(Resolve(WeaponTypeInfoInit));
        gSpawn = reinterpret_cast<SpawnObject_t>(Resolve(SpawnObjectSetXform));
        if (!loadXml || !find) {
            Log("PropertySet API unavailable; content registration skipped");
            return;
        }
        gManifest = find(qSymbol{ Hash32("propprofiles-manifest") });
        Log("propprofiles-manifest at %p", gManifest);
        gModsRef = &mods;
        if (gConfig.xml) {
            bool found_existing = false;
            const char* modMenuXml = EnsureModManagerPauseXml();
            void* ps = loadXml(modMenuXml, found_existing);
            Log("modmenu: PropertySet XML %s -> %p", modMenuXml, ps);
        }
        if (gConfig.items) AssignSlots(mods);
        for (auto& m : mods) {
            // refuse sets that already exist before this mod loads anything (additive rule)
            for (auto& w : m.weapons) {
                w.blocked = find(qSymbol{ Hash32(w.propertyset.c_str()) }) != nullptr;
                if (w.blocked) Log("[%s] REFUSED %s: a PropertySet with that name already exists", m.id.c_str(), w.propertyset.c_str());
            }
            for (auto& it : m.items)
                if (!it.profile.empty() && find(qSymbol{ Hash32(it.profile.c_str()) })) Log("[%s] WARNING profile set %s already exists before load", m.id.c_str(), it.profile.c_str());
            if (gConfig.xml) for (auto& x : m.propertysets) {
                std::string path = Preprocess(m, x);
                bool found_existing = false;
                void* ps = loadXml(path.c_str(), found_existing);
                Log("[%s] PropertySet XML %s -> %p%s", m.id.c_str(), path.c_str(), ps, found_existing ? " (EXISTING set: not additive!)" : "");
            }
            for (auto& w : m.weapons) {
                if (w.blocked) continue;
                qSymbol s{ Hash32(w.propertyset.c_str()) };
                void* ps = find(s);
                if (!ps) {
                    Log("[%s] weapon %s: set not found after XML load", m.id.c_str(), w.propertyset.c_str());
                    continue;
                }
                uint32_t before = NumWeaponTypes();
                if (gConfig.weapons && initWeapon && before < kStockWeaponCapacity) {
                    // what AddWeaponTypeInfosForPropertySet does per listed weapon (GOG 0x5217E2..0x521804)
                    initWeapon(reinterpret_cast<uint8_t*>(Base() + kWeaponTypeInfos) + before * 0x18, ps);
                    ++*reinterpret_cast<uint32_t*>(Base() + kNumWeaponTypeInfos);
                } else if (gConfig.weapons && initWeapon) {
                    static const bool overflowAvailable = InstallOverflowWeaponLookup();
                    if (!overflowAvailable) {
                        Log("[%s] weapon %s unavailable: stock table full", m.id.c_str(), w.propertyset.c_str());
                        continue;
                    }
                    auto& record = gOverflowWeapons[s.mUID];
                    initWeapon(record.data, ps);
                    Log("[%s] weapon %s registered in overflow", m.id.c_str(), w.propertyset.c_str());
                    gWeapons.push_back({ m.id, w.propertyset, w.label, ps });
                    continue;
                }
                Log("[%s] weapon %s registered: weapon types %u -> %u", m.id.c_str(), w.propertyset.c_str(), before, NumWeaponTypes());
                gWeapons.push_back({ m.id, w.propertyset, w.label, ps });
            }
        }
        char debugSet[160], configPath[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, configPath, nullptr);
        GetPrivateProfileStringA("debug", "spawn_set", "", debugSet, sizeof(debugSet), configPath);
        if (*debugSet) {
            void* ps = find(qSymbol{ Hash32(debugSet) });
            if (ps) gWeapons.push_back({ "debug", debugSet, std::string("Debug: ") + debugSet, ps });
            else Log("spawn_set %s: not found", debugSet);
        }
        if (gConfig.items) InstallItemAliases(mods);
        if (gConfig.items) InstallClipSwaps(mods);
        // ItemProfiles init aborts on a profile symbol whose set does not exist (every later item
        // would lose its profile), so only keep fallbacks whose profile set actually loaded.
        for (auto it = gProfileFallback.begin(); it != gProfileFallback.end();) {
            if (!find(it->second)) {
                Log("item profile set %08X did not load; its item gets no profile", it->second.mUID);
                it = gProfileFallback.erase(it);
            } else ++it;
        }
    }

    // ---- debug spawning through the game's own resource preload (as the script command
    // _spawn_object_at_xform, GOG 0x4DDE80, does): ORM (0x43F270) -> PreLoadCriticalResource
    // (0x43FDF0) -> poll IsLoaded (0x43F460) each frame -> SpawnObject (0x5B73A0) ->
    // ReleaseCriticalResource (0x441B20).
    static constexpr Func kGetOrm = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
    static constexpr Func kPreloadCritical = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
    static constexpr Func kIsLoaded = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
    static constexpr Func kReleaseCritical = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
    using GetOrm_t = void*(__fastcall*)();
    using OrmSet_t = void(__fastcall*)(void*, void*);
    using OrmIsLoaded_t = bool(__fastcall*)(void*, void*);

    struct SpawnReq { std::string mod, set; void* ps; qMatrix44 at; int prio; bool vehicle; int frames; bool lhd = false, crew = false, hostile = false; std::string vehweapon; bool activatePhysics = true; std::string driverSet, gunnerSet; bool driveProbe = false; bool fixedCollision = false; bool collisionOnly = false; bool quayProbeTarget = false; bool terraceProbeTarget = false; bool roadSurface = false; bool offshore = false; std::vector<qMatrix44> route; bool reinforcements = false; bool keepResident = false; bool anchor = false; bool civilianDriver = false; unsigned deployStage = 0; std::string vehicleModel; bool awaitingPreload = false; std::string collisionMesh; bool keepVisible = false;  bool followPlayer = false; };
    bool FixIncheonCollision(void* simObject, const qMatrix44& transform);
    bool AttachIncheonCover(void* object, const char* mesh);
    void SyncIncheonBodyTransform(void* simObject, const qMatrix44& transform);
    bool ApplyIncheonRelief(void* simObject, const float* position, bool floorTile);
    bool ApplyIncheonCollisionMesh(void* simObject, const char* path);
    bool IncheonReliefAvailable();
    void LogIncheonLandingCollider(void* object);
    bool RetainIncheonCollision(void* simObject);
    bool AnchorIncheonProp(void* simObject, const qMatrix44& transform);
    bool HideIncheonCollisionModel(void* object);
    bool ShowIncheonProp(void* object);
    bool HideIncheonProp(void* object);
    struct IncheonTerrainBody {
        uint32_t uid;
        qMatrix44 transform;
        void* properties;
        bool ready, roadSurface, wolmiRelief, floorTile;
        std::string collisionProbe, collisionMesh;
    };
    static std::vector<IncheonTerrainBody> gIncheonTerrain;
    // follow: the prop is re-centred on the player every frame (the sky sphere).
    struct IncheonVisualAnchor { uint32_t uid; qMatrix44 transform; bool follow = false; };
    static std::vector<IncheonVisualAnchor> gIncheonVisualAnchors;
    static std::vector<uint32_t> gIncheonHiddenModels, gIncheonVisibleProps;
    static std::vector<void*> gIncheonResidentScenery;

    static unsigned gIncheonFixedBodies;
    static unsigned gIncheonReliefSamples;
    static float gIncheonFloorTileSize = 48.f;
    static uint32_t gIncheonQuayUid;
    static uint32_t gIncheonTerraceUid;
    static unsigned gCasualtyProbeStep;
    static ULONGLONG gCasualtyProbeAt;
    static bool gCasualtyProbe;
    static bool gIncheonQuayReady, gIncheonNpcMapReady, gIncheonIntroPending, gIncheonIntroCapture, gIncheonMissionProbe;
    static std::atomic<bool> gIncheonMissionEnabled;
    static ULONGLONG gIncheonIntroAt;
    static ULONGLONG gIncheonSkipProbeAt;
    static bool gIncheonSkipProbe;
    struct IncheonGunPost {
        std::string name, gunner;
        float position[3]{}, yaw{};
        unsigned stage{};
        ULONGLONG eligibleSince{};
    };
    static std::vector<IncheonGunPost> gIncheonGunPosts;
    struct IncheonReaction {
        std::string name, character, weapon, faction;
        qMatrix44 transform{};
        unsigned stage{};
        bool attacks{};
    };
    static std::vector<IncheonReaction> gIncheonReactions;

    bool IncheonStoryEnabled() { return gIncheonMissionEnabled; }

    bool IncheonEncounterReady() { return !gIncheonIntroPending && !IncheonIntroActive(); }
    bool IncheonProbeQuaySurface(uint32_t uid, const float* point, float& surface);
    enum class IncheonPhase { waiting, landed, failed };
    static IncheonPhase gIncheonPhase;
    struct IncheonLanding {
        bool finished = false, sampled = false;
        ULONGLONG fixedAt = 0, sentAt = 0, sceneCaptureAt = 0;
        float target[3]{}, height = 0.f, sampledZ = 0.f;
    };
    static IncheonLanding gIncheonLanding;
    static uint32_t gIncheonDriveVehicleUid;
    bool BeginIncheonDriveProbe(void* player, void* vehicle, bool useDoor);
    void ReleaseIncheonDriveProbeDoor();
    void SetIncheonDriveProbeInput(bool accelerate);
    void RefreshIncheonDriveProbeInput();
    void SetIncheonDriveProbeBrake(bool pressed);
    void* FindIncheonSceneObject(uint32_t uid);
    bool IncheonPropCollisionTrace(void* prop, const float* at);
    bool IncheonWallCollisionTrace(void* prop, const qMatrix44& transform);
    bool IncheonCoverTrace(const float* from, const float* to);
    bool IncheonDriveProbeSeated(void* player, void* vehicle);
    bool IncheonDriveProbePosition(void* vehicle, float* position);
    void LogIncheonDriveProbeState(void* vehicle);
    static std::vector<SpawnReq> gReqs;
    struct VehicleDef { std::string mod, set, label; float distance; bool lhd, crew, hostile; std::string vehweapon; };
    void VehWeaponRegisterVehicle(void* vehicle, uint32_t uid, const qMatrix44& spawn, bool crew, bool hostile, const std::string& config, const std::string& driverSet, const std::string& gunnerSet, const std::vector<qMatrix44>& route, bool reinforcements, bool civilianDriver, const std::string& vehicleModel);
    void VehLhdRegister(uint8_t* vehicle, uint32_t mod, uint32_t propertySet); // vehlhd.cc
    static std::vector<VehicleDef> gVehicles;

    static bool PlayerMatrix(qMatrix44& w)
    {
        auto player = *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer);
        if (!player) return false;
        auto xf = *reinterpret_cast<uint8_t**>(player + kSimObjectTransform);
        if (!xf) return false;
        w = *reinterpret_cast<qMatrix44*>(xf + kTransformWorld);
        return true;
    }

    bool IncheonMapPlayerPosition(float* xy)
    {
        qMatrix44 world;
        if (!IncheonSessionActive() || !PlayerMatrix(world)) return false;
        xy[0] = world.m[3][0];
        xy[1] = world.m[3][1];
        return true;
    }

    static void QueueSpawn(const std::string& mod, const std::string& set, void* ps, const qMatrix44& at,
        int prio, bool vehicle, bool deferPreload = false)
    {
        auto orm = reinterpret_cast<GetOrm_t>(Resolve(kGetOrm));
        auto pre = reinterpret_cast<OrmSet_t>(Resolve(kPreloadCritical));
        auto* manager = orm ? orm() : nullptr;
        if (manager && pre && !deferPreload) pre(manager, ps);
        gReqs.push_back({ mod, set, ps, at, prio, vehicle, 0 });
        gReqs.back().awaitingPreload = pre && (!manager || deferPreload);
        Log("spawn queued: %s", set.c_str());
    }

    static void ServiceSpawns()
    {
        auto orm = reinterpret_cast<GetOrm_t>(Resolve(kGetOrm));
        auto loaded = reinterpret_cast<OrmIsLoaded_t>(Resolve(kIsLoaded));
        auto rel = reinterpret_cast<OrmSet_t>(Resolve(kReleaseCritical));
        auto pre = reinterpret_cast<OrmSet_t>(Resolve(kPreloadCritical));
        static ULONGLONG nextCrewWarmAt = 0;
        const auto nowMs = GetTickCount64();
        for (size_t i = 0; i < gReqs.size();) {
            auto& r = gReqs[i];
            // Stagger heavy vehicle preloads in the active sector so later vehicles
            // don't compete with the current patrol and troop transport for streaming.
            const bool warmMissionCrew = r.offshore && r.deployStage && r.awaitingPreload &&
                gIncheonQuayReady && IncheonEncounterReady() &&
                r.deployStage <= IncheonMissionPhase() && nowMs >= nextCrewWarmAt;
            if (warmMissionCrew && pre && orm && orm()) {
                auto* manager = orm();
                pre(manager, r.ps);
                r.awaitingPreload = false;
                nextCrewWarmAt = nowMs + 1200;
                const auto find = reinterpret_cast<FindPropertySet_t>(Resolve(FindPropertySet));
                for (const auto* crew : {&r.driverSet, &r.gunnerSet}) {
                    if (!find || crew->empty()) continue;
                    auto* properties = find(qSymbol{Hash32(crew->c_str())});
                    if (!properties) continue;
                    pre(manager, properties);
                    gIncheonResidentScenery.push_back(properties);
                }
            }
            if (r.offshore && (r.vehicle && (!gIncheonQuayReady || (r.hostile && !IncheonEncounterReady())))) { ++i; continue; }
            if (gIncheonMissionEnabled && r.deployStage > IncheonMissionPhase()) { ++i; continue; }
            if (r.reinforcements && !IncheonReinforcementsReleased()) { ++i; continue; }
            if (r.awaitingPreload && pre) {
                auto* manager = orm ? orm() : nullptr;
                if (!manager) { ++i; continue; }
                pre(manager, r.ps);
                r.awaitingPreload = false;
            }
            bool ready = !orm || !loaded || !orm() || loaded(orm(), r.ps);
            if (!ready && ++r.frames < 900) { ++i; continue; }
            if (!ready && r.vehicle && !r.vehicleModel.empty()) {
                Log("incheon: still streaming full vehicle %s", r.set.c_str());
                r.frames = 0;
                ++i;
                continue;
            }
            if (!ready) Log("spawn %s: resources not loaded after %d frames, spawning anyway", r.set.c_str(), r.frames);
            char name[64];
            sprintf_s(name, "sdmod_%s_%u", r.mod.c_str(), gSpawnCount++);
            Log("spawning %s (%s) after %d frames at %.2f %.2f %.2f", name, r.set.c_str(), r.frames, r.at.m[3][0], r.at.m[3][1], r.at.m[3][2]);
            gTraceSpawn = true;
            const auto uid = Hash32(name);
            const bool collisionOnly = r.fixedCollision && (r.collisionOnly ||
                r.set.rfind("object-physical-prop-StreamedObject-SDMOD_IncheonWall", 0) == 0);
            if (collisionOnly) {
                AcquireSRWLockExclusive(&gIncheonCollisionDrawLock);
                gIncheonCollisionDrawIds.insert(uid);
                ReleaseSRWLockExclusive(&gIncheonCollisionDrawLock);
            }
            void* so = gSpawn(qSymbol{ uid }, r.ps, r.at, r.prio, nullptr, nullptr);
            gTraceSpawn = false;
            Log("spawned %s -> %p", name, so);
            // The offshore meshes can stream out after the teleport even while their fixed
            // collision is still alive. Keep the existing ORM preload reference for terrain.
            const bool keepResource = r.keepResident || !r.vehicleModel.empty();
            if (!(so && (r.fixedCollision || keepResource)) && orm && rel && orm()) rel(orm(), r.ps);
            if (so && keepResource && !r.fixedCollision) gIncheonResidentScenery.push_back(r.ps);
            if (so && r.anchor && !r.fixedCollision && AnchorIncheonProp(so, r.at))
                gIncheonVisualAnchors.push_back({uid, r.at, r.followPlayer});
            if (so && r.lhd) { VehLhdRegister(reinterpret_cast<uint8_t*>(so), Hash32(r.mod.c_str()), Hash32(r.set.c_str())); Log("vehlhd: registered %s as left-hand drive", name); }
            if (so && r.fixedCollision) {
                const bool wolmiRelief = r.set == "object-physical-prop-StreamedObject-SDMOD_RwWolmiDEM";
                const bool floorTile = r.set == "object-physical-prop-StreamedObject-SDMOD_WolmiFloor";
                const bool fixed = FixIncheonCollision(so, r.at) &&
                    (!(wolmiRelief || floorTile) || ApplyIncheonRelief(so, r.at.m[3], floorTile)) &&
                    (r.collisionMesh.empty() || ApplyIncheonCollisionMesh(so, r.collisionMesh.c_str()));
                if (fixed && (wolmiRelief || floorTile || !r.collisionMesh.empty()))
                    SyncIncheonBodyTransform(so, r.at);
                if (fixed && !r.collisionMesh.empty()) {
                    static constexpr const char* coverMeshes[]{
                        "CoverCrate", "RwSandbag", "RwCrate", "SibCrateRu", "KwHouseA", "KwHouseB",
                        "KwCabin", "KwGuard", "KwDepot", "KwCmdHQ", "DockHomes", "Storehouse",
                        "WaterfrontShop", "FishShed", "WarehouseAnnex", "CargoDepot",
                    };
                    const std::string_view path = r.collisionMesh;
                    const auto begin = path.find_last_of('\\') + 1;
                    const auto end = path.find('.', begin);
                    const auto mesh = path.substr(begin, end - begin);
                    const auto found = std::find(std::begin(coverMeshes), std::end(coverMeshes), mesh);
                    if (found != std::end(coverMeshes)) AttachIncheonCover(so, *found);
                }
                static const bool probeCollision = [] {
                    char settings[MAX_PATH];
                    GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
                    return GetPrivateProfileIntA("incheon", "collision_probe", 0, settings) != 0;
                }();
                gIncheonTerrain.push_back({ uid, r.at, r.ps, fixed, r.roadSurface, wolmiRelief, floorTile,
                    probeCollision ? r.set : std::string{}, r.collisionMesh });
                if (fixed) ++gIncheonFixedBodies;
                if (r.quayProbeTarget) gIncheonQuayUid = uid;
                if (r.terraceProbeTarget) gIncheonTerraceUid = uid;
                Log("incheon: fixed collision for %s (%d)", r.set.c_str(), fixed);
                if (collisionOnly) {
                    HideIncheonCollisionModel(so);
                    HideIncheonProp(so);
                    gIncheonHiddenModels.push_back(uid);
                }
            }
            if (so && r.keepVisible && !r.collisionOnly) gIncheonVisibleProps.push_back(uid);
            if (so && r.driveProbe) gIncheonDriveVehicleUid = uid;
            if (so && r.vehicle) VehWeaponRegisterVehicle(so, uid, r.at, r.crew, r.hostile, r.vehweapon, r.driverSet, r.gunnerSet, r.route, r.reinforcements, r.civilianDriver, r.vehicleModel);
            if (so && !r.vehicle && r.activatePhysics && ActivatePhysics(so) <= 0) gPendingPhysics.push_back({ so, 0 });
            gReqs.erase(gReqs.begin() + i);
        }
    }

    static void SpawnWeapon(size_t index)
    {
        if (index >= gWeapons.size() || !gSpawn || !gConfig.spawn) return;
        qMatrix44 w;
        if (!PlayerMatrix(w)) return;
        qMatrix44 at = w;
        // UFG matrices: row 0 = forward, row 2 = up, row 3 = translation (the engine's XML
        // TransRotation parser writes the normalized Forward into row 0, GOG 0x1F0E5E..0x1F0F2E);
        // drop the weapon 1.2 m ahead of the player and 0.8 m up so it falls to the ground
        for (int i = 0; i < 3; ++i) at.m[3][i] += w.m[0][i] * 1.2f + w.m[2][i] * 0.8f;
        const auto& wp = gWeapons[index];
        QueueSpawn(wp.mod, wp.set, wp.propset, at, 5 /* DontCare */, false);
    }

    static void LoadVehicleDefs()
    {
        if (!gModsRef) return;
        for (auto& m : *gModsRef) {
            char full[MAX_PATH], secs[8192];
            GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
            GetPrivateProfileStringA(nullptr, nullptr, "", secs, sizeof(secs), full);
            for (const char* sec = secs; *sec; sec += strlen(sec) + 1) {
                if (_strnicmp(sec, "vehicle.", 8) != 0) continue;
                char set[160], dist[32], label[160], vehweapon[128];
                GetPrivateProfileStringA(sec, "propertyset", "", set, sizeof(set), full);
                GetPrivateProfileStringA(sec, "spawn_distance", "5", dist, sizeof(dist), full);
                if (!set[0]) continue;
                bool lhd = GetPrivateProfileIntA(sec, "lhd", 0, full) != 0;
                bool crew = GetPrivateProfileIntA(sec, "traffic_driver", 0, full) != 0;
                bool hostile = GetPrivateProfileIntA(sec, "hostile_crew", 0, full) != 0;
                GetPrivateProfileStringA(sec, "label", sec + 8, label, sizeof(label), full);
                GetPrivateProfileStringA(sec, "vehweapon", "", vehweapon, sizeof(vehweapon), full);
                gVehicles.push_back({ m.id, set, label, static_cast<float>(atof(dist)), lhd, crew || hostile, hostile, vehweapon });
                Log("[%s] vehicle %s (F9, %.1f m ahead%s)", m.id.c_str(), set, atof(dist), lhd ? ", left-hand drive" : "");
            }
        }
    }

    static void SpawnVehicle(size_t index)
    {
        if (index >= gVehicles.size() || !gSpawn || !gConfig.spawn) return;
        auto& v = gVehicles[index];
        auto find = reinterpret_cast<FindPropertySet_t>(Resolve(FindPropertySet));
        void* ps = find ? find(qSymbol{ Hash32(v.set.c_str()) }) : nullptr;
        if (!ps) { Log("vehicle %s: PropertySet not found (XML not loaded?)", v.set.c_str()); return; }
        qMatrix44 w;
        if (!PlayerMatrix(w)) return;
        qMatrix44 at = w; // same heading as the player, on the ground, v.distance ahead
        for (int i = 0; i < 3; ++i) at.m[3][i] += w.m[0][i] * v.distance;
        QueueSpawn(v.mod, v.set, ps, at, 0, true);
        gReqs.back().lhd = v.lhd;
        gReqs.back().crew = v.crew;
        gReqs.back().hostile = v.hostile;
        gReqs.back().vehweapon = v.vehweapon;
    }

    void VehWeaponFrame(); // vehweapon.cc

    static bool ReadScenePosition(const char* file, const char* section, const char* key, float* xyz)
    {
        char value[128];
        GetPrivateProfileStringA(section, key, "", value, sizeof(value), file);
        return sscanf_s(value, "%f,%f,%f", xyz, xyz + 1, xyz + 2) == 3 &&
            std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2]);
    }

    static bool gIncheonSkyLocked;
    static int gPreviousSkyIndex;
    static uint8_t gPreviousSkyLock;
    static float gPreviousSkyFade[2];

    static void SetIncheonNativeSky(bool active)
    {
        static constexpr Func lockSky{"SkyMarshall::SetSkydome", 0, 0x666F0,
            "48 83 EC 08 44 8B 1A 45 33 C9 4C 8B C1"};
        static const auto setSky = reinterpret_cast<void(__fastcall*)(uint8_t*, const qSymbol*)>(Resolve(lockSky));
        if (!setSky || gIncheonSkyLocked == active) return;
        auto* sky = reinterpret_cast<uint8_t*>(Base() + 0x2138DF0);
        auto& lockIndex = *reinterpret_cast<int*>(sky + 0x9F94);
        auto& lockEnabled = sky[0x9FE8];
        auto* fade = reinterpret_cast<float*>(sky + 0x9FEC);
        if (active) {
            const auto count = *reinterpret_cast<unsigned*>(sky + 0x9FD8);
            const auto* entries = *reinterpret_cast<uint8_t**>(sky + 0x9FE0);
            const auto* groups = reinterpret_cast<const unsigned*>(sky + 0x9FF4);
            if (!entries || !count) {
                static bool reported;
                if (!reported) {
                    reported = true;
                    Log("incheon: cloudy skydome unavailable (entries=%u, cloudy=%u, stormy=%u)", count, groups[1], groups[2]);
                }
                return;
            }
            // mSkydomeTypeIndex holds the first preset of each weather group. This build ships two
            // presets (0 = DefaultTexturePack placeholder, 1 = WTHK weather dome) with groups
            // 0/1/1/1, so the "cloudy" group [1,1) is empty and waiting for it never ended:
            // the session stayed on placeholder preset 0, whose dome has no sky textures and
            // shows whatever render target is bound (the mirrored water-reflection scene).
            // Lock the first preset at or after the cloudy group instead.
            if (count < 2) return; // table not populated yet; never lock placeholder preset 0
            unsigned index = groups[1];
            if (index == 0 || index >= count) index = count - 1;
            gPreviousSkyIndex = lockIndex;
            gPreviousSkyLock = lockEnabled;
            std::copy_n(fade, 2, gPreviousSkyFade);
            const qSymbol cloudy{*reinterpret_cast<const unsigned*>(entries + index * 0x60)};
            setSky(sky, &cloudy);
            Log("incheon: locked native skydome %08X (preset %u, groups=%u/%u/%u count=%u)",
                cloudy.mUID, index, groups[0], groups[1], groups[2], count);
        } else {
            lockIndex = gPreviousSkyIndex;
            lockEnabled = gPreviousSkyLock;
            std::copy_n(gPreviousSkyFade, 2, fade);
        }
        gIncheonSkyLocked = active;
    }

    // The island sits in Victoria Harbour, a few hundred metres from the stock map. Hong
    // Kong's distant-LOD city (towers, hills, flyovers) therefore loomed over the island and
    // read as a broken sky: grey shapes of buildings and ground hanging in the haze. The
    // engine already has a switch for this, UFG::SectionChooser::SetSuppressLOD (it is how
    // interiors drop the city): SUPRESS_ISLAND_AND_LOW hides the far "island" LOD and the LOW
    // scenery layer. Hold it for the whole session and put the old value back afterwards.
    static void SetIncheonCitySuppressed(bool active)
    {
        static constexpr Func setter{"SectionChooser::SetSuppressLOD", 0x235170, 0x2351D0,
            "8B 05 C6 3B 17 02 83 F8 02 0F 45 C1 89 05"};
        static uint32_t* const mode = [] () -> uint32_t* {
            auto* code = static_cast<const uint8_t*>(Resolve(setter));
            if (!code || DetectBuild() != Build::GogCL492282) return nullptr;
            int32_t displacement;
            memcpy(&displacement, code + 2, sizeof(displacement));
            return reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(code) + 6 + displacement);
        }();
        static bool held;
        static uint32_t previous;
        if (!mode || IncheonDebugFlag("showcity")) return;
        constexpr uint32_t kSuppressIslandAndLow = 2;
        if (active) {
            if (!held) {
                previous = *mode;
                held = true;
                Log("incheon: stock city LOD suppressed for the island session (was %u)", previous);
            }
            *mode = kSuppressIslandAndLow;
        } else if (held) {
            *mode = previous;
            held = false;
        }
    }

    // Render::SkyMarshall state dump (upstream/SDK/render/skymarshall.hh), a few samples per
    // session, so a broken sky can be diagnosed from sdmod.log instead of from screenshots.
    static void LogIncheonSkyState()
    {
        static unsigned samples;
        static ULONGLONG next;
        static bool listed;
        if (!IncheonSessionActive()) { samples = 0; next = 0; return; }
        const auto now = GetTickCount64();
        if (samples >= 10 || now < next) return;
        next = now + (samples < 4 ? 1500 : 6000);
        ++samples;
        const auto* sky = reinterpret_cast<const uint8_t*>(Base() + 0x2138DF0);
        const auto rd = [sky](size_t offset) { return *reinterpret_cast<const int*>(sky + offset); };
        const auto count = static_cast<unsigned>(rd(0x9FD8));
        const auto* entries = *reinterpret_cast<const uint8_t* const*>(sky + 0x9FE0);
        Log("incheon: sky dome=%d index=%d next=%d lock=%d/%d state=%d opacity=%.2f models=%d groups=%d/%d/%d/%d count=%u locked=%d",
            sky[0xC0], rd(0x9F8C), rd(0x9F90), rd(0x9F94), sky[0x9FE8], rd(0x9F9C),
            *reinterpret_cast<const float*>(sky + 0x9FA0), rd(0xA0C8),
            rd(0x9FF4), rd(0x9FF8), rd(0x9FFC), rd(0xA000), count, gIncheonSkyLocked);
        const auto* handle = reinterpret_cast<const uint64_t*>(sky + 0x9FA8);
        Log("incheon: sky stream handle %llX %llX %llX %llX %llX %llX", handle[0], handle[1], handle[2],
            handle[3], handle[4], handle[5]);
        if (!listed && entries && count && count < 64) {
            listed = true;
            for (unsigned i = 0; i < count; ++i) {
                const auto* entry = entries + i * 0x60;
                const char* pack = *reinterpret_cast<const char* const*>(entry + 0x50);
                Log("incheon: sky preset %u uid=%08X models=%u pack=%s", i, *reinterpret_cast<const unsigned*>(entry),
                    *reinterpret_cast<const unsigned*>(entry + 0x34),
                    pack && !IsBadReadPtr(pack, 1) ? pack : "?");
            }
        }
    }

    static void SetIncheonOvercast()
    {
        static constexpr Func instance = { "TimeOfDayManager::Instance", 0, 0x6AD80,
            "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF" };
        static constexpr Func lock = { "TimeOfDayManager::LockWeather", 0, 0x6BD40,
            "84 D2 74 12 8B 41 40 85 C0 74 17 89 41 44" };
        static constexpr Func weather = { "TimeOfDayManager::SetWeather", 0, 0x6BF10,
            "0F 57 C0 0F 2F C8 76 1D F3 0F 10 05" };
        static constexpr Func setTime = { "TimeOfDayManager::SetTime", 0, 0x6BDF0,
            "40 57 48 83 EC 60 0F 29 7C 24 40 0F 28 F9 F3 0F" };
        auto get = reinterpret_cast<void*(__fastcall*)()>(Resolve(instance));
        auto hold = reinterpret_cast<void(__fastcall*)(void*, bool)>(Resolve(lock));
        auto set = reinterpret_cast<void(__fastcall*)(void*, float)>(Resolve(weather));
        auto time = reinterpret_cast<void(__fastcall*)(void*, float, bool)>(Resolve(setTime));
        if (!get || !hold || !set) return;
        if (void* manager = get()) {
            if (time) time(manager, 9.5f * 3600.f, false); // crisp winter morning daylight (09:30)
            set(manager, 0.45f); // crisp overcast winter sky strictly below rain/wet-puddle threshold
            hold(manager, true);
            Log("incheon: native winter morning overcast set (09:30)");
        }
    }

    static std::vector<qMatrix44> ReadIncheonRoute(const char* file, const char* section)
    {
        char label[80], routeSection[96];
        GetPrivateProfileStringA(section, "route", "", label, sizeof(label), file);
        std::vector<qMatrix44> route;
        if (!*label) return route;
        sprintf_s(routeSection, "route.%s", label);
        for (unsigned i = 0; i < 64; ++i) {
            char key[16];
            sprintf_s(key, "%u", i + 1);
            qMatrix44 point{};
            if (!ReadScenePosition(file, routeSection, key, point.m[3])) break;
            point.m[2][2] = point.m[3][3] = 1;
            route.push_back(point);
        }
        if (route.size() < 2) {
            Log("incheon: route %s needs at least two points", label);
            return {};
        }
        for (size_t i = 0; i < route.size(); ++i) {
            auto& point = route[i];
            const auto& next = route[(i + 1) % route.size()];
            const float x = next.m[3][0] - point.m[3][0];
            const float y = next.m[3][1] - point.m[3][1];
            const float length = hypotf(x, y);
            if (length < 1.f) {
                Log("incheon: route %s has overlapping points", label);
                return {};
            }
            point.m[0][0] = point.m[1][1] = x / length;
            point.m[0][1] = y / length;
            point.m[1][0] = -point.m[0][1];
        }
        return route;
    }

    static void IncheonDriveProbeFrame()
    {
        enum class Phase { waiting, sitting, driving, parking, finished };
        static Phase phase = Phase::waiting;
        static ULONGLONG started;
        static float start[3];
        static float target[3];
        static bool headland;
        static bool doorPressed;
        static bool approachCaptured;
        static bool streetCaptured;
        static bool terraceHeld;
        if (!gIncheonDriveVehicleUid || phase == Phase::finished) return;
        float position[3];
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        void* vehicle = FindIncheonSceneObject(gIncheonDriveVehicleUid);
        if (!player || !vehicle || !IncheonDriveProbePosition(vehicle, position)) {
            if (phase == Phase::waiting) return;
            if (phase == Phase::parking) SetIncheonDriveProbeBrake(false);
            if (doorPressed) ReleaseIncheonDriveProbeDoor();
            SetIncheonDriveProbeInput(false);
            phase = Phase::finished;
            Log("incheon: player drive probe lost its player or vehicle");
            return;
        }
        const auto now = GetTickCount64();
        if (phase == Phase::parking) {
            if (fabsf(position[0] - target[0]) > 18.f || fabsf(position[1] - target[1]) > 11.f ||
                fabsf(position[2] - target[2]) > 1.2f || !IncheonDriveProbeSeated(player, vehicle)) {
                SetIncheonDriveProbeBrake(false);
                phase = Phase::finished;
                Log("incheon: player drive probe lost the terrace (%.2f %.2f %.2f)",
                    position[0], position[1], position[2]);
            } else if (!terraceHeld && now - started >= 18000) {
                terraceHeld = true;
                Log("incheon: player remained on the headland terrace (%.2f %.2f %.2f)",
                    position[0], position[1], position[2]);
            }
            return;
        }
        if (!started) started = now;
        if (phase == Phase::waiting && now - started >= 2750) {
            char scene[MAX_PATH], settings[MAX_PATH];
            GetFullPathNameA("sdmod\\mods\\incheon\\scenario.txt", MAX_PATH, scene, nullptr);
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            headland = GetPrivateProfileIntA("incheon", "drive_probe", 0, settings) == 2;
            const bool door = GetPrivateProfileIntA("incheon", "door_probe", 0, settings) != 0;
            const char* targetKey = headland ? "headland_drive_target" : "drive_probe_target";
            if (!ReadScenePosition(scene, "level", targetKey, target) ||
                !BeginIncheonDriveProbe(player, vehicle, door)) {
                phase = Phase::finished;
                Log("incheon: player drive probe unavailable");
                return;
            }
            started = now;
            phase = Phase::sitting;
            doorPressed = door;
            Log("incheon: player drive probe requested the driver seat%s", door ? " with E" : "");
            return;
        }
        if (doorPressed && now - started >= 160) {
            ReleaseIncheonDriveProbeDoor();
            doorPressed = false;
        }
        if (phase == Phase::sitting && IncheonDriveProbeSeated(player, vehicle)) {
            memcpy(start, position, sizeof(start));
            SetIncheonDriveProbeInput(true);
            started = now;
            phase = Phase::driving;
            Log("incheon: player drive probe seated at %.2f %.2f %.2f", start[0], start[1], start[2]);
        }
        static ULONGLONG lastKeyRefresh;
        if (phase == Phase::driving && now - lastKeyRefresh >= 200) {
            lastKeyRefresh = now;
            RefreshIncheonDriveProbeInput();
        }
        if ((phase == Phase::sitting || phase == Phase::driving) && now - started >= (phase == Phase::driving ? 14000 : 5500)) {
            SetIncheonDriveProbeInput(false);
            Log("incheon: player drive probe timed out (%s; vehicle %.2f %.2f %.2f)",
                phase == Phase::driving ? "driving" : "boarding", position[0], position[1], position[2]);
            phase = Phase::finished;
        }
        if (phase == Phase::driving && !IncheonDriveProbeSeated(player, vehicle)) {
            SetIncheonDriveProbeInput(false);
            phase = Phase::finished;
            Log("incheon: player drive probe lost the driver seat");
        }
        if (phase == Phase::driving && !streetCaptured && now - started >= 1000) {
            streetCaptured = true;
            LogIncheonDriveProbeState(vehicle);
            RequestIncheonSceneFrame(headland ? "sdmod\\headland-street-drive.bmp" : "sdmod\\truck-chase-preview.bmp");
        }
        if (phase == Phase::driving && headland && !approachCaptured && position[0] - start[0] >= 28.f) {
            approachCaptured = true;
            RequestIncheonSceneFrame("sdmod\\headland-approach.bmp");
        }
        const float goalRadius = headland ? 4.5f : 1.5f;
        if (phase == Phase::driving &&
            hypotf(position[0] - target[0], position[1] - target[1]) < goalRadius &&
            fabsf(position[2] - target[2]) < .8f) {
            SetIncheonDriveProbeInput(false);
            phase = Phase::finished;
            Log("incheon: player drove to the %s (%.2f %.2f %.2f -> %.2f %.2f %.2f)",
                headland ? "headland terrace" : "waterfront lane",
                start[0], start[1], start[2], position[0], position[1], position[2]);
            if (headland) {
                started = now;
                phase = Phase::parking;
                SetIncheonDriveProbeBrake(true);
                RequestIncheonSceneFrame("sdmod\\headland-preview.bmp");
            }
        }
    }

    static constexpr Func kIncheonTeleport = { "SimObjectUtility::Teleport", 0x556870, 0x556AD0,
        "40 57 48 83 EC 40 48 C7 44 24 30 FE FF FF FF" };

    bool IncheonFaceActor(void* actor, const float* target)
    {
        auto* node = actor ? *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + kSimObjectTransform) : nullptr;
        const auto teleport = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(kIncheonTeleport));
        if (!node || !teleport) return false;
        alignas(16) qMatrix44 facing = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
        const float x = target[0] - facing.m[3][0], y = target[1] - facing.m[3][1];
        const float length = std::hypot(x, y);
        if (length < .01f) return false;
        facing.m[0][0] = facing.m[1][1] = x / length;
        facing.m[0][1] = y / length;
        facing.m[1][0] = -facing.m[0][1];
        facing.m[0][2] = facing.m[1][2] = facing.m[2][0] = facing.m[2][1] = 0.f;
        facing.m[2][2] = 1.f;
        teleport(actor, facing);
        return true;
    }

    bool PlaceIncheonActor(void* actor, const float* position)
    {
        auto* node = actor ? *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + kSimObjectTransform) : nullptr;
        static const auto teleport = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(kIncheonTeleport));
        if (!node || !teleport) return false;
        alignas(16) qMatrix44 at = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
        std::copy_n(position, 3, at.m[3]);
        teleport(actor, at);
        return true;
    }

    bool IncheonMissionProbeMove(const float* destination)
    {
        const auto teleport = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(kIncheonTeleport));
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        alignas(16) qMatrix44 at;
        if (!player || !teleport || !PlayerMatrix(at)) return false;
        std::copy_n(destination, 3, at.m[3]);
        at.m[3][2] += .65f;
        teleport(player, at);
        return true;
    }

    bool RedeployIncheonPlayer()
    {
        if (!IncheonSessionActive()) return false;
        const auto teleport = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(kIncheonTeleport));
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        if (!player || !teleport) return false;
        char scene[MAX_PATH];
        GetFullPathNameA("sdmod\\mods\\incheon\\scenario.txt", MAX_PATH, scene, nullptr);
        float target[3] = { -962.0f, -864.0f, 4.85f };
        ReadScenePosition(scene, "level", "quay_landing", target);
        alignas(16) qMatrix44 dest{};
        dest.m[0][0] = dest.m[1][1] = dest.m[2][2] = dest.m[3][3] = 1.f;
        std::copy_n(target, 3, dest.m[3]);
        teleport(player, dest);
        // Restore player health cleanly on beachhead redeploy
        auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(player) + 0x68);
        auto* health = components ? *reinterpret_cast<uint8_t**>(components + 0x60) : nullptr;
        if (health) {
            const float maxH = *reinterpret_cast<float*>(health + 0x5C);
            if (maxH > 0.f) *reinterpret_cast<float*>(health + 0x54) = maxH;
        }
        Log("incheon: player redeployed at Green Beach / Quay (%.1f, %.1f, %.1f)", target[0], target[1], target[2]);
        return true;
    }

    void ResetIncheonStaticCollision();
    void VehLhdReset();
    void GuardIncheonMenuTeardown(bool enabled);

    static bool gIncheonFreeRoam;

    bool IncheonFreeRoam() { return gIncheonFreeRoam; }

    void SetIncheonSession(bool active, bool freeRoam)
    {
        GuardIncheonMenuTeardown(!active && IncheonSessionActive());
        ResetIncheonStaticCollision();
        if (!active) ResetIncheonNav();
        gIncheonSession.store(active, std::memory_order_relaxed);
        gIncheonRegion.store(active, std::memory_order_relaxed);
        gIncheonFreeRoam = active && freeRoam;
        if (!active) SetIncheonNativeSky(false);
        if (!active) SetIncheonCitySuppressed(false);
        if (!active) PlayerVaultReset();
        gIncheonPhase = IncheonPhase::waiting;
        gIncheonLanding = {};
        gIncheonFixedBodies = 0;
        gIncheonReliefSamples = 0;
        gIncheonQuayUid = gIncheonTerraceUid = gIncheonDriveVehicleUid = 0;
        gIncheonQuayReady = gIncheonNpcMapReady = gIncheonIntroPending = gIncheonIntroCapture = false;
        gIncheonIntroAt = 0;
        gIncheonSkipProbeAt = 0;
        gIncheonMissionEnabled = false;
        gIncheonGunPosts.clear();
        gIncheonReactions.clear();
        auto orm = reinterpret_cast<GetOrm_t>(Resolve(kGetOrm));
        auto release = reinterpret_cast<OrmSet_t>(Resolve(kReleaseCritical));
        auto* manager = orm ? orm() : nullptr;
        if (manager && release) {
            for (const auto& terrain : gIncheonTerrain) release(manager, terrain.properties);
            for (void* properties : gIncheonResidentScenery) release(manager, properties);
        }
        gIncheonTerrain.clear();
        gIncheonVisualAnchors.clear();
        gIncheonHiddenModels.clear();
        AcquireSRWLockExclusive(&gIncheonCollisionDrawLock);
        gIncheonCollisionDrawIds.clear();
        ReleaseSRWLockExclusive(&gIncheonCollisionDrawLock);
        gIncheonVisibleProps.clear();
        gIncheonResidentScenery.clear();
        if (!active) {
            SetIncheonArrivalLoading(false);
            ResetIncheonIntro();
            ClearIncheonWeather();
            gPendingPhysics.clear();
            gReqs.erase(std::remove_if(gReqs.begin(), gReqs.end(), [&](const SpawnReq& request) {
                if (request.mod != "incheon") return false;
                if (manager && release && !request.awaitingPreload) release(manager, request.ps);
                return true;
            }), gReqs.end());
            ResetIncheonNpcs();
            VehLhdReset();
        }
    }

    static void IncheonQuayProbeFrame()
    {
        if (!IncheonSessionActive()) return;
        struct Options { bool run; bool waterfront; bool headland; bool terrace; bool door; bool capture; };
        static const Options options = [] {
            char file[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, file, nullptr);
            return Options{
                GetPrivateProfileIntA("incheon", "quay_spawn", 1, file) != 0,
                GetPrivateProfileIntA("incheon", "waterfront_probe", 0, file) != 0,
                GetPrivateProfileIntA("incheon", "drive_probe", 0, file) == 2,
                GetPrivateProfileIntA("incheon", "terrace_probe", 0, file) != 0,
                GetPrivateProfileIntA("incheon", "door_probe", 0, file) != 0,
                GetPrivateProfileIntA("incheon", "capture", 0, file) != 0
            };
        }();
        auto& [finished, sampled, fixedAt, sentAt, sceneCaptureAt, target, height, sampledZ] = gIncheonLanding;
        const uint32_t landingSurface = options.terrace ? gIncheonTerraceUid : gIncheonQuayUid;
        const auto now = GetTickCount64();
        if (sceneCaptureAt && now >= sceneCaptureAt) {
            sceneCaptureAt = 0;
            RequestIncheonSceneFrame(options.terrace ? "sdmod\\terrace-preview.bmp" :
                options.waterfront ? "sdmod\\waterfront-preview.bmp" : "sdmod\\quay-preview.bmp");
        }
        if (!options.run || finished || gIncheonFixedBodies < 16 || !landingSurface) return;
        if (!fixedAt) fixedAt = now;
        if (now - fixedAt < 300) return;
        qMatrix44 location;
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        if (!player || !PlayerMatrix(location)) return;
        if (!sentAt) {
            using Teleport = void(__fastcall*)(void*, const qMatrix44&);
            auto teleport = reinterpret_cast<Teleport>(Resolve(kIncheonTeleport));
            if (!teleport) { finished = true; SetIncheonArrivalLoading(false); return; }
            char scene[MAX_PATH], value[32];
            GetFullPathNameA("sdmod\\mods\\incheon\\scenario.txt", MAX_PATH, scene, nullptr);
            GetPrivateProfileStringA("level", options.terrace ? "terrace_height" : "quay_height", "", value, sizeof(value), scene);
            const char* landingKey = options.terrace ? "terrace_landing" : options.door ? "headland_door_start" :
                options.headland ? "headland_start" :
                (options.waterfront ? "waterfront_landing" : "quay_landing");
            if (!ReadScenePosition(scene, "level", landingKey, target) || sscanf(value, "%f", &height) != 1) {
                finished = true;
                SetIncheonArrivalLoading(false);
                Log("incheon: quay landing failed, no target");
                return;
            }
            alignas(16) qMatrix44 destination{};
            const char* yawKey = options.terrace ? "terrace_yaw" : options.door ? "headland_door_yaw" :
                options.headland ? "headland_start_yaw" :
                (options.waterfront ? "waterfront_yaw" : "quay_yaw");
            const auto yaw = static_cast<int>(GetPrivateProfileIntA("level", yawKey, 0, scene)) *
                (3.14159265f / 180.f);
            destination.m[0][0] = destination.m[1][1] = cosf(yaw);
            destination.m[0][1] = sinf(yaw);
            destination.m[1][0] = -destination.m[0][1];
            destination.m[2][2] = destination.m[3][3] = 1;
            if (options.headland) {
                // Stand clear on the driver's side on flat d_vle so v1 sits cleanly at headland_start before the ramp.
                target[0] += destination.m[1][0] * 2.8f;
                target[1] += destination.m[1][1] * 2.8f;
            }
            memcpy(destination.m[3], target, sizeof(target));
            teleport(player, destination);
            sentAt = now;
            return;
        }
        if (now - sentAt < 300) return;
        const float* pos = location.m[3];
        if (!sampled) {
            sampled = true;
            sampledZ = pos[2];
        }
        if (now - sentAt < 550) return;
        float surface = 0;
        // Sample below the tops of the nearby cover props, beside the player's capsule.
        const float landingRay[] = {target[0] -.9f, target[1] + .25f, height - 3.55f};
        const bool hitQuay = IncheonProbeQuaySurface(landingSurface, landingRay, surface);
        const bool landed = (hitQuay || (options.headland && fabsf(surface - height) < .8f)) &&
            fabsf(pos[0] - target[0]) < 2.f && fabsf(pos[1] - target[1]) < 2.f &&
            fabsf(pos[2] - surface) < .8f && fabsf(pos[2] - sampledZ) < .15f;
        if (!landed && now - sentAt < 3800) {
            sampledZ = pos[2];
            return;
        }
        finished = true;
        Log("incheon: quay ray hit=%d z=%.2f (designed %.2f); player z %.2f -> %.2f", hitQuay, surface, height, sampledZ, pos[2]);
        if (landed) Log("incheon: landed on island at %.2f %.2f %.2f", pos[0], pos[1], pos[2]);
        else LogIncheonLandingCollider(FindIncheonSceneObject(landingSurface));
        if (options.capture) sceneCaptureAt = now + 2500;
        if (landed) {
            if (!options.terrace) {
                for (const auto& terrain : gIncheonTerrain) {
                    if (!terrain.roadSurface) continue;
                    const float* at = terrain.transform.m[3];
                    for (const float offset : { -40.f, 0.f, 39.f }) {
                        const auto* lateral = terrain.transform.m[1];
                        const auto* normal = terrain.transform.m[2];
                        const float roadPoint[] = {
                            at[0] + lateral[0] * offset + normal[0] * 3.f,
                            at[1] + lateral[1] * offset + normal[1] * 3.f,
                            at[2] + lateral[2] * offset + normal[2] * 3.f
                        };
                        float roadHeight = 0;
                        const bool roadHit = IncheonProbeQuaySurface(terrain.uid, roadPoint, roadHeight);
                        Log("incheon: road surface at %.2f %.2f: hit=%d z=%.2f",
                            roadPoint[0], roadPoint[1], roadHit, roadHeight);
                    }
                }
                for (const float edge : { -23.f, 23.f }) {
                    const float extension[] = { -925.f, -856.f + edge, 4.20f };
                    float elevation = 0;
                    const bool ground = IncheonProbeQuaySurface(gIncheonQuayUid, extension, elevation);
                    Log("incheon: waterfront extension y=%.2f: hit=%d z=%.2f", extension[1], ground, elevation);
                }
            }
            if (gIncheonIntroPending)
                gIncheonIntroAt = now;
            else {
                SetIncheonArrivalLoading(false);
                ShowIncheonTitle();
                StartIncheonGameplay(gIncheonIntroCapture);
            }
            gIncheonQuayReady = true;
            gIncheonNpcMapReady = true;
            if (gIncheonMissionEnabled) PreloadIncheonPlayerWeapon();
            Log("incheon: player stood on the %s at %.2f %.2f %.2f",
                options.terrace ? "headland terrace" : options.waterfront ? "waterfront street" : "new quay",
                pos[0], pos[1], pos[2]);
            Log("incheon: map ready for NPC streaming");
        }
        else {
            gIncheonIntroPending = false;
            SetIncheonArrivalLoading(false);
            Log("incheon: quay landing failed at %.2f %.2f %.2f", pos[0], pos[1], pos[2]);
        }
    }

    static void IncheonFrame()
    {
        if (!IncheonSessionActive()) return;
        static const std::string scene = [] {
            char path[MAX_PATH];
            GetFullPathNameA("sdmod\\mods\\incheon\\scenario.txt", MAX_PATH, path, nullptr);
            return std::string(path);
        }();
        if (scene.empty()) return;

        auto& phase = gIncheonPhase;
        if (phase == IncheonPhase::landed || phase == IncheonPhase::failed) return;
        qMatrix44 world;
        if (!PlayerMatrix(world)) return;
        char settings[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
        const bool quayEnabled = GetPrivateProfileIntA("incheon", "quay_spawn", 1, settings) != 0;
        if (!quayEnabled) {
            auto teleport = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(kIncheonTeleport));
            if (!teleport || !ReadScenePosition(scene.c_str(), "level", "spawn", world.m[3])) {
                phase = IncheonPhase::failed;
                SetIncheonArrivalLoading(false);
                return;
            }
            const float yaw = static_cast<int>(GetPrivateProfileIntA("level", "spawn_yaw", 0, scene.c_str())) *
                (3.14159265f / 180.f);
            world.m[0][0] = world.m[1][1] = cosf(yaw);
            world.m[0][1] = sinf(yaw);
            world.m[1][0] = -world.m[0][1];
            teleport(*reinterpret_cast<void**>(Base() + kLocalPlayer), world);
            Log("incheon: landed on island at %.2f %.2f %.2f", world.m[3][0], world.m[3][1], world.m[3][2]);
        }
        phase = IncheonPhase::landed;
        SetIncheonOvercast();
        gIncheonIntroCapture = GetPrivateProfileIntA("incheon", "capture", 0, settings) != 0;
        SetIncheonWeather(gIncheonIntroCapture);
        gIncheonNpcMapReady = !quayEnabled;
        if (gIncheonNpcMapReady) {
            SetIncheonArrivalLoading(false);
            Log("incheon: map ready for NPC streaming");
        }
        gIncheonIntroPending = quayEnabled && !IncheonFreeRoam() && GetPrivateProfileIntA("incheon", "intro", 1, settings) != 0;
        const bool islandMission = LoadIncheonIslandObjectives(scene.c_str());
        gIncheonFloorTileSize = static_cast<float>((std::max)(1u,
            GetPrivateProfileIntA("level", "floor_tile_size", 48, scene.c_str())));
        std::vector<std::array<float, 3>> paths;
        for (unsigned i = 1; i <= 256; ++i) {
            char key[8];
            sprintf_s(key, "%u", i);
            std::array<float, 3> point;
            if (!ReadScenePosition(scene.c_str(), "infantry_navigation", key, point.data())) break;
            paths.push_back(point);
        }
        SetIncheonBattlePaths(std::move(paths));
        gIncheonMissionEnabled = quayEnabled && !IncheonFreeRoam() && (islandMission || gIncheonIntroPending) &&
            GetPrivateProfileIntA("incheon", "mission", 1, settings) != 0;
        gIncheonMissionProbe = GetPrivateProfileIntA("incheon", "mission_probe", 0, settings) != 0;
        gIncheonSkipProbe = GetPrivateProfileIntA("incheon", "skip_intro_probe", 0, settings) != 0;
        gCasualtyProbe = GetPrivateProfileIntA("incheon", "casualty_probe", 0, settings) != 0;
        gCasualtyProbeStep = 0;
        gCasualtyProbeAt = 0;
        if (!gSpawn) return;
        auto find = reinterpret_cast<FindPropertySet_t>(Resolve(FindPropertySet));
        if (!find) return;
        std::vector<char> sections(4096);
        while (GetPrivateProfileStringA(nullptr, nullptr, "", sections.data(), static_cast<DWORD>(sections.size()),
            scene.c_str()) == sections.size() - 2) sections.resize(sections.size() * 2);
        const uint32_t encounterSeed = static_cast<uint32_t>(GetTickCount64());
        for (const char* section = sections.data(); *section; section += strlen(section) + 1) {
            const bool vehicle = _strnicmp(section, "vehicle.", 8) == 0;
            const bool infantry = _strnicmp(section, "infantry.", 9) == 0;
            const bool civilian = _strnicmp(section, "civilian.", 9) == 0;
            if (_strnicmp(section, "emplacement.", 12) == 0) {
                IncheonGunPost post;
                if (!gIncheonMissionEnabled || !ReadScenePosition(scene.c_str(), section, "position", post.position)) continue;
                char gunner[80]{};
                GetPrivateProfileStringA(section, "gunner", "", gunner, sizeof(gunner), scene.c_str());
                post.name = section + 12;
                post.gunner = gunner;
                post.stage = GetPrivateProfileIntA(section, "deploy_stage", 1, scene.c_str());
                post.yaw = static_cast<int>(GetPrivateProfileIntA(section, "yaw", 0, scene.c_str())) *
                    (3.14159265f / 180.f);
                gIncheonGunPosts.push_back(std::move(post));
                continue;
            }
            if (!vehicle && !infantry && !civilian && _strnicmp(section, "prop.", 5) != 0) continue;
            const bool offshoreGroup = GetPrivateProfileIntA(section, "offshore", 0, scene.c_str()) != 0;
            if (offshoreGroup && !quayEnabled) continue;
            const bool peacefulOnly = GetPrivateProfileIntA(section, "free_roam_only", 0, scene.c_str()) != 0;
            if (peacefulOnly && !IncheonFreeRoam()) continue;
            if (!gIncheonIntroPending && GetPrivateProfileIntA(section, "requires_intro", 0, scene.c_str())) continue;
            char name[160];
            GetPrivateProfileStringA(section, "propertyset", "", name, sizeof(name), scene.c_str());
            if (!*name) continue;
            qMatrix44 transform{};
            if (!ReadScenePosition(scene.c_str(), section, "position", transform.m[3])) continue;
            const float angle = static_cast<float>(static_cast<int>(GetPrivateProfileIntA(section, "yaw", 0, scene.c_str()))) *
                (3.14159265f / 180.f);
            const auto pitch = static_cast<int>(GetPrivateProfileIntA(section, "pitch", 0, scene.c_str())) *
                (3.14159265f / 180.f);
            const float cy = cosf(angle), sy = sinf(angle);
            const float cp = cosf(pitch), sp = sinf(pitch);
            transform.m[0][0] = cy * cp;
            transform.m[0][1] = sy * cp;
            transform.m[0][2] = sp;
            transform.m[1][0] = -sy;
            transform.m[1][1] = cy;
            transform.m[2][0] = -cy * sp;
            transform.m[2][1] = -sy * sp;
            transform.m[2][2] = cp;
            transform.m[3][3] = 1;
            if (infantry || civilian) {
                char weapon[160]{}, faction[80]{};
                if (infantry) {
                    GetPrivateProfileStringA(section, "weapon", "", weapon, sizeof(weapon), scene.c_str());
                    GetPrivateProfileStringA(section, "faction", "", faction, sizeof(faction), scene.c_str());
                }
                const bool attacks = infantry && GetPrivateProfileIntA(section, "attack_player", 0, scene.c_str()) != 0;
                if (attacks && IncheonFreeRoam()) continue;
                const unsigned stage = infantry ? GetPrivateProfileIntA(section, "deploy_stage", 0, scene.c_str()) : 0;
                if (stage) {
                    if (!gIncheonMissionEnabled) continue;
                    const unsigned variant = GetPrivateProfileIntA(section, "event_variant", 0, scene.c_str());
                    // Select one authored approach per sector for this operation.
                    uint32_t roll = encounterSeed ^ (stage * 0x9E3779B9u);
                    roll ^= roll >> 16;
                    roll *= 0x7FEB352Du;
                    roll ^= roll >> 15;
                    if (variant && variant != 1 + (roll & 1)) continue;
                    gIncheonReactions.push_back({section + 9, name, weapon, faction, transform, stage, attacks});
                    continue;
                }
                CivilianRoute route{};
                const bool hasRoute = ReadScenePosition(scene.c_str(), section, "walk_to", route.walkTo) &&
                    (!civilian || ReadScenePosition(scene.c_str(), section, "shelter", route.shelter));
                route.indoor = civilian && GetPrivateProfileIntA(section, "indoor", 0, scene.c_str()) != 0;
                if (!QueueSceneNpc(section + 9, name, weapon, faction, attacks, civilian, transform,
                    hasRoute ? &route : nullptr, GetPrivateProfileIntA(section, "intro_cast", 0, scene.c_str()) != 0))
                    Log("incheon: %s %s could not be queued (%s)", civilian ? "civilian" : "infantry", section + 9, name);
                continue;
            }
            if (void* set = find(qSymbol{ Hash32(name) })) {
                if (!strcmp(name, "object-physical-prop-StreamedObject-SDMOD_RwWolmiDEM") &&
                    !IncheonReliefAvailable()) continue;
                // Register tactical infantry cover spots around sandbags, trenches, crates, and barricades
                // with generous per-prop clearance so soldiers never walk into a prop's collision hull.
                if (!vehicle) {
                    float clearDist = 0.f;
                    const bool sandbag = strstr(name, "Sandbag") != nullptr;
                    if (sandbag) clearDist = 1.10f;
                    else if (strstr(name, "CoverCrate") || strstr(name, "RwCrate") || strstr(name, "SibCrate")) clearDist = 2.35f;
                    else if (strstr(name, "LogPile") || strstr(name, "Palisade")) clearDist = 2.05f;
                    else if (strstr(name, "Trench")) clearDist = 2.65f;
                    else if (strstr(name, "Wagon")) clearDist = 2.95f;
                    if (clearDist > 0.f) {
                        const float cx = transform.m[3][0], cy = transform.m[3][1], cz = transform.m[3][2];
                        // Sandbags are long along local Y. Approach either broad side.
                        const auto* normal = transform.m[sandbag ? 0 : 1];
                        const float nx = normal[0], ny = normal[1];
                        const float spotA[] = { cx + nx * clearDist, cy + ny * clearDist, cz };
                        const float spotB[] = { cx - nx * clearDist, cy - ny * clearDist, cz };
                        AddIncheonCoverSpot(spotA, sandbag);
                        AddIncheonCoverSpot(spotB, sandbag);
                    }
                }
                auto route = vehicle ? ReadIncheonRoute(scene.c_str(), section) : std::vector<qMatrix44>{};
                const bool offshore = !route.empty() || offshoreGroup;
                if (offshore && !quayEnabled) continue;
                char gunner[160]{};
                if (vehicle) GetPrivateProfileStringA(section, "gunner", "", gunner, sizeof(gunner), scene.c_str());
                const bool hostile = vehicle && (*gunner || GetPrivateProfileIntA(section, "hostile", 0, scene.c_str()) != 0);
                const bool reinforcements = vehicle && GetPrivateProfileIntA(section, "reinforcements", 0, scene.c_str()) != 0;
                if (IncheonFreeRoam() && (hostile || reinforcements)) continue;
                const auto deployStage = vehicle ? GetPrivateProfileIntA(section, "deploy_stage", 0, scene.c_str()) : 0;
                QueueSpawn("incheon", name, set, transform, 0, vehicle, deployStage > 1);
                gReqs.back().activatePhysics = vehicle;
                gReqs.back().offshore = offshore;
                gReqs.back().fixedCollision = GetPrivateProfileIntA(section, "fixed", 0, scene.c_str()) != 0;
                if (gReqs.back().fixedCollision) {
                    char mesh[80]{};
                    GetPrivateProfileStringA(section, "collision_mesh", "", mesh, sizeof(mesh), scene.c_str());
                    if (*mesh && std::string(mesh).find_first_not_of(
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos)
                        gReqs.back().collisionMesh = "sdmod\\mods\\incheon\\" + std::string(mesh) + ".collision.bin";
                }
                gReqs.back().collisionOnly = gReqs.back().fixedCollision &&
                    GetPrivateProfileIntA(section, "collision_only", 0, scene.c_str()) != 0;
                gReqs.back().keepResident = GetPrivateProfileIntA(section, "keep_resident", 0, scene.c_str()) != 0;
                // anchor=1 pins a visual prop to its authored transform; anchor=2 keeps it
                // centred on the player (the 300 m sky sphere, matched to the 275 m fog).
                const int anchorMode = vehicle ? 0 : GetPrivateProfileIntA(section, "anchor", 0, scene.c_str());
                gReqs.back().anchor = anchorMode != 0;
                gReqs.back().followPlayer = anchorMode == 2;
                gReqs.back().keepVisible = !vehicle && GetPrivateProfileIntA(section, "keep_visible", 0, scene.c_str()) != 0;
                gReqs.back().keepResident |= gReqs.back().anchor || gReqs.back().keepVisible;
                gReqs.back().roadSurface = GetPrivateProfileIntA(section, "road_surface", 0, scene.c_str()) != 0;
                gReqs.back().quayProbeTarget = GetPrivateProfileIntA(section, "quay_probe_target", 0, scene.c_str()) != 0;
                gReqs.back().terraceProbeTarget = GetPrivateProfileIntA(section, "terrace_probe_target", 0, scene.c_str()) != 0;
                gReqs.back().lhd = vehicle && GetPrivateProfileIntA(section, "lhd", 0, scene.c_str()) != 0;
                if (vehicle) {
                    char value[160];
                    auto& request = gReqs.back();
                    GetPrivateProfileStringA(section, "driver", "", value, sizeof(value), scene.c_str());
                    request.driverSet = value;
                    request.gunnerSet = gunner;
                    GetPrivateProfileStringA(section, "vehweapon", "", value, sizeof(value), scene.c_str());
                    request.vehweapon = value;
                    GetPrivateProfileStringA(section, "physics_model", "", value, sizeof(value), scene.c_str());
                    request.vehicleModel = value;
                    request.route = std::move(route);
                    request.crew = !request.driverSet.empty();
                    request.hostile = hostile;
                    request.reinforcements = reinforcements;
                    request.civilianDriver = GetPrivateProfileIntA(section, "civilian_driver", 0, scene.c_str()) != 0;
                    request.deployStage = deployStage;
                    const auto probe = GetPrivateProfileIntA("incheon", "drive_probe", 0, settings);
                    const int secProbe = GetPrivateProfileIntA(section, "drive_probe", 0, scene.c_str());
                    request.driveProbe = probe != 0 && (secProbe == probe || (!secProbe && !gIncheonDriveVehicleUid && !strcmp(section, "vehicle.v1")));
                    if (probe == 2 && !secProbe && !strcmp(section, "vehicle.v1")) {
                        float hStart[3]{};
                        if (ReadScenePosition(scene.c_str(), "level", "headland_start", hStart)) {
                            const float hYaw = static_cast<float>(static_cast<int>(GetPrivateProfileIntA("level", "headland_start_yaw", 345, scene.c_str())));
                            const float rad = hYaw * (3.14159265f / 180.f);
                            const float c = cosf(rad), s = sinf(rad);
                            request.at = {};
                            request.at.m[0][0] = c;  request.at.m[0][1] = s;
                            request.at.m[1][0] = -s; request.at.m[1][1] = c;
                            request.at.m[2][2] = 1.f;
                            request.at.m[3][0] = hStart[0];
                            request.at.m[3][1] = hStart[1];
                            request.at.m[3][2] = 4.35f;
                            request.at.m[3][3] = 1.f;
                        }
                    }
                }
            } else Log("incheon: scene prop %s missing", name);
        }
    }

    static void RestoreIncheonProbeHealth()
    {
        static const bool enabled = [] {
            char settings[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            return GetPrivateProfileIntA("incheon", "hold_health", 0, settings) != 0;
        }();
        if (!enabled || !IncheonSessionActive()) return;
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        auto* components = player ? *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(player) + 0x68) : nullptr;
        auto* health = components ? *reinterpret_cast<uint8_t**>(components + 0x60) : nullptr;
        if (!health || (*reinterpret_cast<uint32_t*>(health + 0x18) & 0xFE000000u) != 0xAA000000u) return;
        float& current = *reinterpret_cast<float*>(health + 0x54);
        static float entryHealth;
        if (!entryHealth && current > 0) entryHealth = current;
        if (current > 0 && current < entryHealth) current = entryHealth;
    }

    using SetPoliceHeat = void(__fastcall*)(void*, int, int);
    static SetPoliceHeat gSetPoliceHeat;

    static void __fastcall HookSetPoliceHeat(void* manager, int level, int reason)
    {
        if (level > 0 && IncheonSessionActive()) return;
        gSetPoliceHeat(manager, level, reason);
    }

    static void ServiceIncheonPoliceHeat()
    {
        if (!IncheonSessionActive() || !gIncheonQuayReady) return;
        static constexpr Func singleton{"CopSystem::GetInstance", 0, 0x3EF260,
            "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF"};
        static const auto getManager = reinterpret_cast<void*(__fastcall*)()>(Resolve(singleton));
        auto* manager = getManager ? static_cast<uint8_t*>(getManager()) : nullptr;
        if (!manager) return;
        auto** vtable = *reinterpret_cast<void***>(manager);
        if (!gSetPoliceHeat) {
            auto* setter = vtable[0x2C0 / sizeof(void*)];
            if (MH_CreateHook(setter, reinterpret_cast<void*>(&HookSetPoliceHeat),
                    reinterpret_cast<void**>(&gSetPoliceHeat)) == MH_OK) {
                const auto result = MH_EnableHook(setter);
                if (result == MH_OK) Log("incheon: police heat escalation suppressed for this session");
            }
        }
        const auto level = reinterpret_cast<int(__fastcall*)(void*)>(vtable[0x2C8 / sizeof(void*)]);
        if (level(manager) > 0) {
            reinterpret_cast<SetPoliceHeat>(vtable[0x2C0 / sizeof(void*)])(manager, 0, 0);
            *reinterpret_cast<int*>(manager + 0xC9C) = 4;
        }
    }

    void GameFrame()
    {
        RestoreIncheonProbeHealth();
        VehWeaponFrame();
        IncheonFrame();
        ServiceIncheonPoliceHeat();
        if (gIncheonQuayReady && IncheonSessionActive()) SetIncheonNativeSky(true);
        if (IncheonSessionActive()) SetIncheonCitySuppressed(true);
        if (IncheonSessionActive() && gIncheonQuayReady) PlayerVaultFrame();
        if (gIncheonQuayReady) LogIncheonSkyState();
        for (auto& anchor : gIncheonVisualAnchors) {
            if (anchor.follow) {
                auto* player = *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer);
                const auto* node = player ? *reinterpret_cast<const uint8_t* const*>(player + kSimObjectTransform) : nullptr;
                if (node) {
                    const auto& world = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
                    std::copy_n(world.m[3], 3, anchor.transform.m[3]);
                    // The sky sphere has a 300 m radius, but nothing farther than roughly
                    // 288 m from the camera is drawn (a round patch of sky straight ahead
                    // stayed empty and showed stale frames), and props ignore scale. With
                    // the centre 150 m below the player the sky is at most 260 m away.
                    anchor.transform.m[3][2] -= 150.f;
                }
            }
            if (auto* object = FindIncheonSceneObject(anchor.uid))
                AnchorIncheonProp(object, anchor.transform);
        }
        for (const auto uid : gIncheonHiddenModels) {
            if (auto* object = FindIncheonSceneObject(uid)) {
                HideIncheonCollisionModel(object);
                HideIncheonProp(object);
            }
        }
        for (const auto uid : gIncheonVisibleProps) {
            if (auto* object = FindIncheonSceneObject(uid)) ShowIncheonProp(object);
        }
        for (auto& terrain : gIncheonTerrain) {
            void* object = FindIncheonSceneObject(terrain.uid);
            if (!object) continue;
            const auto* node = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(object) + kSimObjectTransform);
            if (!node) continue;
            const auto& world = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
            const float* at = terrain.transform.m[3];
            float difference = 0.f;
            for (int row = 0; row < 4; ++row)
                for (int axis = 0; axis < 3; ++axis)
                    difference += fabsf(world.m[row][axis] - terrain.transform.m[row][axis]);
            if (!terrain.ready || !RetainIncheonCollision(object) || difference > .10f) {
                const bool fixed = FixIncheonCollision(object, terrain.transform) &&
                    (!(terrain.wolmiRelief || terrain.floorTile) || ApplyIncheonRelief(object, at, terrain.floorTile)) &&
                    (terrain.collisionMesh.empty() || ApplyIncheonCollisionMesh(object, terrain.collisionMesh.c_str()));
                if (fixed && (terrain.wolmiRelief || terrain.floorTile || !terrain.collisionMesh.empty()))
                    SyncIncheonBodyTransform(object, terrain.transform);
                if (fixed && !terrain.ready) ++gIncheonFixedBodies;
                terrain.ready = fixed;
            }
            if (terrain.ready && !terrain.collisionProbe.empty() && gIncheonNpcMapReady) {
                if (terrain.collisionMesh.find("KwGuard.collision.bin") != std::string::npos) {
                    const auto point = [&](float x, float y, float* result) {
                        for (int axis = 0; axis < 3; ++axis)
                            result[axis] = at[axis] + x * world.m[0][axis] + y * world.m[1][axis] + 1.1f * world.m[2][axis];
                    };
                    float from[3], to[3];
                    point(2.6f, 1.5f, from);
                    point(1.05f, 1.5f, to);
                    const bool doorBlocked = IncheonCoverTrace(from, to);
                    point(2.6f, .65f, from);
                    point(1.05f, .65f, to);
                    Log("incheon: guardhouse collision doorway clear=%d wall solid=%d",
                        !doorBlocked, IncheonCoverTrace(from, to));
                    terrain.collisionProbe.clear();
                    continue;
                }
                const bool wall = terrain.collisionMesh.empty() && !terrain.roadSurface && terrain.collisionProbe.rfind(
                    "object-physical-prop-StreamedObject-SDMOD_IncheonWall", 0) == 0;
                const bool hit = wall ? IncheonWallCollisionTrace(object, terrain.transform) :
                    IncheonPropCollisionTrace(object, at);
                if (hit) {
                    Log("incheon: physics ray hit %s (%08X)", terrain.collisionProbe.c_str(), terrain.uid);
                    terrain.collisionProbe.clear();
                }
            }
            if (terrain.ready && (terrain.wolmiRelief || terrain.floorTile) && gIncheonNpcMapReady) {
                static const bool probe = GetPrivateProfileIntA("incheon", "relief_probe", 0,
                    ".\\sdmod\\sdmod.ini") != 0;
                if (probe) {
                    const float samples[][3] = {
                        {-738.f, -874.f, 32.22099f}, {-752.f, -861.f, 17.46226f},
                        {-780.f, -900.f, 14.45206f},
                        {-992.f, -892.f, 4.20f}, {-961.f, -805.f, 4.20f}, {-751.f, -852.f, 8.0263f},
                        {-1025.f, -878.f, 2.513f}, {-1065.f, -804.f, 4.2f},
                        {-1072.f, -1082.f, 4.2f}, {-1465.f, -1085.f, 4.2f},
                        {-765.f, -1255.f, 15.5f}
                    };
                    for (size_t i = 0; i < std::size(samples); ++i) {
                        if (terrain.floorTile != (i >= 3)) continue;
                        const auto& point = samples[i];
                        if (terrain.floorTile && (floorf(point[0] / gIncheonFloorTileSize) * gIncheonFloorTileSize != at[0] ||
                            floorf(point[1] / gIncheonFloorTileSize) * gIncheonFloorTileSize != at[1])) continue;
                        const unsigned bit = 1u << i;
                        if (gIncheonReliefSamples & bit) continue;
                        gIncheonReliefSamples |= bit;
                        float z = 0.f;
                        const bool hit = IncheonProbeQuaySurface(terrain.uid, point, z);
                        Log("incheon: Wolmisan collision at %.0f,%.0f hit=%d height=%.3f expected=%.3f",
                            point[0], point[1], hit, z, point[2]);
                    }
                }
            }
        }
        IncheonDriveProbeFrame();
        IncheonQuayProbeFrame();
        for (size_t i = 0; i < gPendingPhysics.size();) {
            auto& pp = gPendingPhysics[i];
            if (++pp.frames % 10 == 0 && ActivatePhysics(pp.so) > 0) { Log("physics: activated after %d frames", pp.frames); gPendingPhysics.erase(gPendingPhysics.begin() + i); continue; }
            if (pp.frames > 600) { Log("physics: gave up on %p", pp.so); gPendingPhysics.erase(gPendingPhysics.begin() + i); continue; }
            ++i;
        }
        LoadIncheonMinimap();
        if (IncheonSessionActive() && gIncheonNpcMapReady && IncheonEncounterReady()) IncheonNavBakeFrame();
        static bool preloaded;
        if (!preloaded && gModsRef) {
            preloaded = true;
            if (gConfig.preload) for (auto& m : *gModsRef) Preload(m);
            // [debug] probe=<game path>: queue one file through the same path (diagnostics)
            char probe[260], full[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, full, nullptr);
            GetPrivateProfileStringA("debug", "probe", "", probe, sizeof(probe), full);
            int dtype = GetPrivateProfileIntA("debug", "probe_type", 5, full);
            int flags = GetPrivateProfileIntA("debug", "probe_flags", 1, full);
            if (probe[0]) {
                auto queue = reinterpret_cast<QueueStream_t>(Resolve(QueueStream));
                auto* h = new StreamHandle();
                bool ok = queue && queue(*h, probe, dtype, 0x2000, static_cast<uint32_t>(flags), nullptr, nullptr);
                Log("probe %s type %d flags %d: %s", probe, dtype, flags, ok ? "queued" : "FAILED");
            }
        }
        static bool vehDefs;
        if (!vehDefs && gModsRef) { vehDefs = true; LoadVehicleDefs(); }
        const bool openingCastReady = gIncheonIntroPending && gIncheonIntroAt && IncheonOpeningCastReady();
        if (gIncheonIntroPending && gIncheonIntroAt &&
            // 12 s: the cast streams behind everything queued at landing (the sky sphere now
            // included); with the old 5 s limit Lin sometimes missed it and the opening was skipped.
            (openingCastReady || GetTickCount64() >= gIncheonIntroAt + 12000)) {
            gIncheonIntroPending = false;
            const bool started = openingCastReady && BeginIncheonIntro(gIncheonIntroCapture);
            if (started) {
                if (gIncheonSkipProbe) gIncheonSkipProbeAt = GetTickCount64() + 1500;
                float openingMark[3];
                char scene[MAX_PATH];
                GetFullPathNameA("sdmod\\mods\\incheon\\scenario.txt", MAX_PATH, scene, nullptr);
                if (ReadScenePosition(scene, "level", "intro_player", openingMark))
                    PlaceIncheonActor(*reinterpret_cast<void**>(Base() + kLocalPlayer), openingMark);
            } else {
                Log("incheon: opening cinematic unavailable, continuing in gameplay");
                ShowIncheonTitle();
                StartIncheonGameplay(gIncheonIntroCapture);
            }
            SetIncheonArrivalLoading(false);
        }
        if (gIncheonSkipProbeAt && GetTickCount64() >= gIncheonSkipProbeAt) {
            gIncheonSkipProbeAt = 0;
            SkipIncheonIntro();
        }
        UpdateIncheonIntro();
        ServiceSpawns();
        GoreFrame();
        InfantryAIFrame();
        ExpandedMovesetsFrame();
        PlayableJasonFrame();
        QolFixesFrame();
        SpatchFrame();
        CutContentFrame();
        NpcSpawnFrame(gIncheonNpcMapReady, IncheonEncounterReady());
        if (gIncheonMissionEnabled && gIncheonNpcMapReady && IncheonEncounterReady()) {
            const auto stage = IncheonMissionPhase();
            const auto now = GetTickCount64();
            qMatrix44 player;
            if (!gIncheonReactions.empty() && PlayerMatrix(player)) {
                for (auto event = gIncheonReactions.begin(); event != gIncheonReactions.end();) {
                    const auto& spot = event->transform.m[3];
                    if (event->stage != stage ||
                        hypotf(player.m[3][0] - spot[0], player.m[3][1] - spot[1]) > 112.f) {
                        ++event;
                        continue;
                    }
                    const bool queued = QueueSceneNpc(event->name.c_str(), event->character.c_str(),
                        event->weapon.c_str(), event->faction.c_str(), event->attacks, false, event->transform, nullptr);
                    Log("incheon: sector %u encounter %s %s", stage, event->name.c_str(), queued ? "queued" : "unavailable");
                    event = gIncheonReactions.erase(event);
                }
            }
            for (auto post = gIncheonGunPosts.begin(); post != gIncheonGunPosts.end();) {
                if (post->stage > stage) { ++post; continue; }
                if (!post->eligibleSince) post->eligibleSince = now;
                auto* gunner = post->gunner.empty() ? nullptr : IncheonSceneActor(post->gunner.c_str());
                const auto uid = gunner ? *reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(gunner) + 0x48) : 0;
                // Costume and weapon packs can take longer than ordinary props at first arrival.
                if (!uid && !post->gunner.empty() && now - post->eligibleSince < 65000) { ++post; continue; }
                if (InfantryAIQueueEmplacement(post->position, post->yaw, uid)) {
                    Log("incheon: queued %s machine gun position (stage %u, gunner %08X)", post->name.c_str(), post->stage, uid);
                    post = gIncheonGunPosts.erase(post);
                } else if (now - post->eligibleSince > 85000) {
                    Log("incheon: machine gun position %s unavailable", post->name.c_str());
                    post = gIncheonGunPosts.erase(post);
                } else {
                    ++post;
                }
            }
        }
        if (gCasualtyProbe && gIncheonMissionEnabled && IncheonEncounterReady() && !IncheonIntroActive()) {
            const auto now = GetTickCount64();
            if (!gCasualtyProbeAt) gCasualtyProbeAt = now;
            const auto elapsed = now - gCasualtyProbeAt;
            auto* reed = IncheonSceneActor("allied_landing_party");
            if (gCasualtyProbeStep == 0 && elapsed >= 1700 && IncheonCasualtyProbeInjure(reed)) {
                gCasualtyProbeStep = 1;
                Log("incheon: casualty probe injured Reed");
            }
            if (gCasualtyProbeStep == 1 && elapsed >= 7900 && IncheonScriptedDeath(reed)) {
                gCasualtyProbeStep = 2;
                Log("incheon: casualty probe marked Reed dead");
            }
        }
        if ((gIncheonMissionProbe || IncheonInfantryCompareMode()) && IncheonIntroActive() && IncheonSceneActor("lin") && IncheonSceneActor("ferryman"))
            SkipIncheonIntro();
        UpdateIncheonMission(gIncheonMissionEnabled && gIncheonNpcMapReady && IncheonEncounterReady(), gIncheonMissionProbe);
        if (gConfig.spawn && gModsRef) {
            static const SpawnMenuCategory categories[] = {
                { "Weapons", [](size_t i) { return i < gWeapons.size() ? gWeapons[i].label.c_str() : nullptr; }, SpawnWeapon },
                { "NPCs", ModNpcLabel, SpawnModNpc },
                { "Vehicles", [](size_t i) { return i < gVehicles.size() ? gVehicles[i].label.c_str() : nullptr; }, SpawnVehicle },
                { "InfantryAI", InfantryAIMenuLabel, InfantryAIMenuAction }
            };
            qMatrix44 world;
            SpawnMenuFrame(categories, _countof(categories), PlayerMatrix(world));
        }
    }
}
