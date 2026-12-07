// Playable Jason runtime for Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// Features:
//   1. Persistent settings in <gameDir>\sdmod\mods\playable_jason\settings.ini
//   2. Native Scaleform Mod Manager page ("PLAYABLE JASON") with live voice/bark/lipsync
//      toggles and outfit selection (Classic / Vice / Denim)
//   3. Query API consumed by tcguard.cc (TrueCrowd player swap), audio.cc (live voice gating),
//      and lipsync.cc (live 20 Hz facial lip-sync gating)
//   4. Bonus GTA-style Jason gameplay barks (carjacking, crashes, road rage, fight victory,
//      stunt jumps) fired via AudioEntity::CreateAndPlayEvent so 20 Hz lip-sync drives
//      automatically with strict anti-spam cooldowns and cutscene/pause/dialogue guards.
//
// All engine RVAs and component offsets are verified GOG CL492282 (matching engine.hh,
// expanded_movesets.cc, vehweapon.cc, infantryai.cc, lipsync.cc, and spatch.cc).
#include "jason.hh"
#include "audio.hh"
#include "content.hh"
#include "engine.hh"
#include "expanded_movesets.hh"
#include "expanded_movesets_ui.hh"
#include "incheon_intro.hh"
#include "log.hh"
#include "modmenu.hh"
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace sdmod
{
    using namespace eng;
    bool PauseMenuOpen(); // fastboot.cc
    uint32_t Hash32(const char* s); // content.cc (qSymbol CRC32, case-sensitive)

    namespace
    {
        // ---- Verified GOG CL492282 Engine Functions & Globals ----
        constexpr Func kTreeHead         = { "qBaseTreeRB::GetHead", 0, 0x170B20, "48 8B 51 08 48 83 C1 20 48 8B 42 08" };
        constexpr Func kTreeNext         = { "qBaseTreeRB::GetNext", 0, 0x1714C0, "4C 8B 42 10 4C 8D 49 20 4C 8B D1" };
        constexpr Func kFindSimObj       = { "SimObjectManager::Find", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
        constexpr Func kGetCompA         = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
        constexpr Func kGetCompB         = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C" };
        constexpr Func kGetTopScreen     = { "UIScreenManager::getTopScreen", 0, 0xA2BE30, "48 8B 41 08 33 D2 48 83 E8 08 48 3B C1 48 0F 44 C2 C3" };
        constexpr Func kIsUiPaused       = { "UIScreenManager::IsPaused", 0, 0x5EE350, "40 57 48 83 EC 20 48 8D 0D A3 EB DF 01" };
        constexpr Func kInitRay          = { "RayCastData::Init", 0, 0xAC160, "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A" };
        constexpr Func kCastRay          = { "BasePhysicsSystem::CastRay", 0, 0xA1B00, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18" };
        constexpr Func kDirector         = { "Director::Instance", 0, 0xB9AE0, "48 8B 05 09 A3 0B 02 C3" };
        constexpr Func kSetObjective     = { "AIEntityComponent::SetObjective", 0, 0x3851A0, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC" };
        constexpr Func kTsSetTarget      = { "TargetingSystemBase::SetTarget", 0, 0x54EF80, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
        constexpr Func kSetDesiredTarget = { "AI SetDesiredTarget (Skookum set_attack_target)", 0, 0x385F50, "4C 8B 89 E8 01 00 00 4D 85 C9 74 4B 48 63" };
        constexpr Func kFactionInstance  = { "FactionInterface::Instance", 0, 0x359350, "E9 6B 24 15 00" };
        constexpr Func kSetFaction       = { "FactionInterface::SetFaction", 0, 0x3861C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24" };
        constexpr Func kHeadTrack        = { "AIEntityComponent::SetHeadTrackingPosition", 0x3865A0, 0x386490, "C7 81 68 03 00 00 01 00 00 00 F3 0F 10 42 04" };

        constexpr uint32_t kSimObjectManager      = 0x235C3A0;
        constexpr uint32_t kPhysicsSystem         = 0x216B2C8;
        constexpr uint32_t kUIScreenManagerPtr    = 0x249C1C0;
        constexpr uint32_t kUidAIEntity           = 0x206C02C;
        constexpr uint32_t kUidAttackTarget       = 0x206D0E4;
        constexpr uint32_t kTargetingCompUid      = 0x2087160;
        constexpr uint32_t kUidCharProps          = 0x2086FC8;
        constexpr uint32_t kDacTypeUid            = 0x208B098;
        constexpr uint32_t kRvaInCutsceneDof      = 0x2136362;
        constexpr uint32_t kCharPropsFaction      = 0xC8;
        constexpr uint32_t kAIHostilityEnabled    = 0x3A1;
        constexpr uint32_t kAIRange0              = 0x1030;
        constexpr uint32_t kAIRange1              = 0x1034;
        constexpr uint32_t kCharacterOccupantType = 0x96000001u;
        constexpr uint32_t kTargetFocus           = 0x16u; // eTARGET_TYPE_FOCUS
        constexpr uint32_t kTargetLookAt          = 0x18u; // eTARGET_TYPE_LOOK_AT
        constexpr uint32_t kTargetVehicle         = 28u;   // eTARGET_TYPE_VEHICLE
        constexpr uint32_t kTargetAIObjective     = 0x1Du; // eTARGET_TYPE_AI_OBJECTIVE
        constexpr uint32_t kTargetAttacking       = 0x26u; // eTARGET_TYPE_ATTACKING
        constexpr int      kObjectiveNone         = 0;     // eAI_OBJECTIVE_NONE
        constexpr int      kObjectiveAttackTarget = 1;     // eAI_OBJECTIVE_ATTACK_TARGET
        constexpr int      kObjectiveFlee         = 8;     // eAI_OBJECTIVE_FLEE
        constexpr int      kObjectiveFaceTarget   = 15;    // eAI_OBJECTIVE_FACE_TARGET

        // ---- Verified Bonus & Conversation Bark Wwise Event IDs (mods/playable_jason/build/jason_voice_manifest.json) ----
        constexpr uint32_t kEvJasonCarjack      = 0xBC1B2A5Bu; // play_sdmod_jason_carjack
        constexpr uint32_t kEvJasonCrash        = 0x9DF44F05u; // play_sdmod_jason_crash
        constexpr uint32_t kEvJasonRoadRage     = 0x771EE892u; // play_sdmod_jason_road_rage
        constexpr uint32_t kEvJasonWonFight     = 0xB4E73837u; // play_sdmod_jason_won_fight
        constexpr uint32_t kEvJasonStuntJump    = 0x90C6BA07u; // play_sdmod_jason_stunt_jump
        constexpr uint32_t kEvJasonInsult       = 0xE59F6D25u; // play_sdmod_jason_insult
        constexpr uint32_t kEvJasonConvGreet    = 0x1024E0F0u; // play_sdmod_jason_conv_greet
        constexpr uint32_t kEvJasonConvGreetPos = 0x1841531Bu; // play_sdmod_jason_conv_greet_pos
        constexpr uint32_t kEvJasonConvAntag1   = 0x8C65704Du; // play_sdmod_jason_conv_antag1
        constexpr uint32_t kEvJasonConvAntag2   = 0x8C65704Eu; // play_sdmod_jason_conv_antag2
        constexpr uint32_t kEvJasonConvAntag3   = 0x8C65704Fu; // play_sdmod_jason_conv_antag3
        constexpr uint32_t kEvJasonConvDefuse   = 0x21C8D1BBu; // play_sdmod_jason_conv_defuse

        constexpr const char* kOutfitPropSets[3] = {
            "object-physical-character-SDMOD_JasonClassic",
            "object-physical-character-SDMOD_JasonVice",
            "object-physical-character-SDMOD_JasonDenim",
        };

        // ---- Cooldowns (seconds) ----
        constexpr double kGlobalBarkCooldownSec = 5.5;
        constexpr double kStartupGraceSec       = 3.0;

        enum BarkCategory : int
        {
            BARK_CARJACK = 0,
            BARK_CRASH,
            BARK_ROAD_RAGE,
            BARK_WON_FIGHT,
            BARK_STUNT_JUMP,
            BARK_COUNT
        };

        constexpr double kCategoryCooldownSec[BARK_COUNT] = {
            10.0, // Carjack
            8.5,  // Crash
            10.0, // Road rage
            10.0, // Fight victory
            9.0,  // Stunt jump
        };

        // ---- Config State (atomic for lock-free cross-thread reads by tcguard/audio/lipsync) ----
        struct JasonConfig
        {
            std::atomic<bool> modelEnabled{ true };
            std::atomic<int>  outfit{ 0 }; // 0=Classic, 1=Vice, 2=Denim
            std::atomic<bool> voiceEnabled{ true };
            std::atomic<bool> extraBarks{ true };
            std::atomic<bool> lipsyncEnabled{ true };
            std::atomic<bool> npcInteract{ true };
        };

        std::atomic<bool> gModActive{ false };
        std::atomic<bool> gNpcInteractActive{ false };
        JasonConfig       gCfg;
        char              gSettingsIniPath[MAX_PATH]{};

        // ---- Engine Function Pointers (lazy-resolved on first gameplay frame) ----
        struct EngineApi
        {
            void*(__fastcall* treeHead)(void*) = nullptr;
            void*(__fastcall* treeNext)(void*, void*) = nullptr;
            void*(__fastcall* findSimObj)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompA)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompB)(void*, uint32_t) = nullptr;
            void*(__fastcall* getTopScreen)(void*) = nullptr;
            bool(__fastcall* isUiPaused)() = nullptr;
            void(__fastcall* initRay)(void*, const float*, const float*, int) = nullptr;
            bool(__fastcall* castRay)(void*, void*) = nullptr;
            uint8_t*(__fastcall* director)() = nullptr;
            void(__fastcall* setObjective)(void*, int, const char*) = nullptr;
            void(__fastcall* tsSetTarget)(void*, uint32_t, void*) = nullptr;
            void(__fastcall* setDesiredTarget)(void*, uint32_t, void*) = nullptr;
            void*(__fastcall* factionInstance)() = nullptr;
            void(__fastcall* setFaction)(void*, void*, const qSymbol*) = nullptr;
            void(__fastcall* headTrack)(void*, const float*) = nullptr;
            bool resolved = false;
        };
        EngineApi E;

        // ---- Runtime State for Bonus GTA-Style Gameplay Barks ----
        struct SpeedSample
        {
            double t = 0.0;
            float  horizSpeed = 0.f;
        };

        struct OccupiedVehRecord
        {
            void*    vehPtr = nullptr;
            uint32_t vehUid = 0;
            uint32_t npcUid = 0;
            double   seenAt = -100.0;
            bool     driverInside = false;
        };

        struct TrackedFighter
        {
            uint32_t uid = 0;
            double   lastSeenAt = -100.0;
            bool     wasAlive = true;
        };

        struct BarkState
        {
            void*    lastPlayer = nullptr;
            double   playerReadyAt = 0.0;
            double   lastGlobalBarkAt = -100.0;
            double   lastCatBarkAt[BARK_COUNT] = { -100.0, -100.0, -100.0, -100.0, -100.0 };

            // Vehicle tracking
            void*    prevVeh = nullptr;
            double   enteredVehAt = -100.0;
            bool     hasVehPrevPos = false;
            float    vehPrevPos[3]{};
            double   vehPrevT = 0.0;
            float    smoothVz = 0.f;
            SpeedSample speedHist[16]{};
            int      speedHistCount = 0;
            int      speedHistHead = 0;

            // Stunt jump tracking
            bool     airborne = false;
            double   airborneStart = 0.0;
            float    launchZ = 0.f;
            float    peakZ = 0.f;
            bool     sawDescent = false;

            // Road rage horn tracking
            double   hornDownSince = 0.0;
            bool     hornFiredForHold = false;
            bool     nearbyTrafficForHorn = false;
            bool     nearbyPedForHorn = false;

            // Carjack & combat tracking
            double   lastScanAt = -100.0;
            double   lastCombatAt = -100.0;
            OccupiedVehRecord recentNpcVehs[16]{};
            bool     prevEnterKeyDown = false;
            std::vector<TrackedFighter> fighters;
            int      fightKOs = 0;
            double   lastKoAt = -100.0;
            double   pendingWonFightAt = 0.0;

            // On-foot movement tracking (for idle scan throttling)
            bool     hasFootPrevPos = false;
            float    footPrevPos[3]{};
            double   footPrevT = 0.0;
            float    footSpeed = 0.f;

            // Cached top-screen modal check (0.10 s cadence)
            double   lastScreenCheckAt = -100.0;
            bool     cachedScreenBlocked = false;
        };
        BarkState gBark;

        // ---- Utilities ----
        template <class T>
        static inline T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        static double NowSec()
        {
            static LARGE_INTEGER freq{};
            if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
            LARGE_INTEGER c{};
            QueryPerformanceCounter(&c);
            return freq.QuadPart ? (static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart)) : 0.0;
        }

        static void* ResolveMaybeHooked(const Func& f)
        {
            if (void* p = Resolve(f)) return p;
            if (DetectBuild() == Build::GogCL492282 && f.gog) {
                uint8_t* raw = reinterpret_cast<uint8_t*>(Base() + f.gog);
                if (raw[0] == 0xE9 || raw[0] == 0xEB || (raw[0] == 0xFF && raw[1] == 0x25)) {
                    return raw; // Already detoured by an earlier sdmod module (e.g. npcspawn.cc)
                }
            }
            return nullptr;
        }

        static void ResolveApi()
        {
            if (E.resolved) return;
            E.resolved         = true;
            E.treeHead         = reinterpret_cast<decltype(E.treeHead)>(Resolve(kTreeHead));
            E.treeNext         = reinterpret_cast<decltype(E.treeNext)>(Resolve(kTreeNext));
            E.findSimObj       = reinterpret_cast<decltype(E.findSimObj)>(Resolve(kFindSimObj));
            E.getCompA         = reinterpret_cast<decltype(E.getCompA)>(Resolve(kGetCompA));
            E.getCompB         = reinterpret_cast<decltype(E.getCompB)>(Resolve(kGetCompB));
            E.getTopScreen     = reinterpret_cast<decltype(E.getTopScreen)>(Resolve(kGetTopScreen));
            E.isUiPaused       = reinterpret_cast<decltype(E.isUiPaused)>(Resolve(kIsUiPaused));
            E.initRay          = reinterpret_cast<decltype(E.initRay)>(Resolve(kInitRay));
            E.castRay          = reinterpret_cast<decltype(E.castRay)>(Resolve(kCastRay));
            E.director         = reinterpret_cast<decltype(E.director)>(Resolve(kDirector));
            E.setObjective     = reinterpret_cast<decltype(E.setObjective)>(Resolve(kSetObjective));
            E.tsSetTarget      = reinterpret_cast<decltype(E.tsSetTarget)>(ResolveMaybeHooked(kTsSetTarget));
            E.setDesiredTarget = reinterpret_cast<decltype(E.setDesiredTarget)>(Resolve(kSetDesiredTarget));
            E.factionInstance  = reinterpret_cast<decltype(E.factionInstance)>(Resolve(kFactionInstance));
            E.setFaction       = reinterpret_cast<decltype(E.setFaction)>(Resolve(kSetFaction));
            E.headTrack        = reinterpret_cast<decltype(E.headTrack)>(Resolve(kHeadTrack));
        }

        static bool IsCharacterSimObject(void* so)
        {
            if (!so) return false;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            return (flags & 0x4000u) != 0 && (flags & 0x0002u) == 0;
        }

        static bool IsVehicleSimObject(void* so)
        {
            if (!so) return false;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            return (flags & 0x8000u) != 0 && (flags & 0x0002u) == 0;
        }

        static uint8_t* HealthCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 6) return nullptr;
            uint8_t* h = Rd<uint8_t*>(tbl, 0x60);
            if (!h || (Rd<uint32_t>(h, 0x18) & 0xFE000000u) != 0xAA000000u) return nullptr;
            return h;
        }

        static bool IsLivingCharacter(void* so)
        {
            uint8_t* h = HealthCompOf(so);
            return h && Rd<float>(h, 0x54) > 0.f;
        }

        static bool IsDamagedCharacter(void* so)
        {
            uint8_t* h = HealthCompOf(so);
            if (!h) return false;
            const float cur = Rd<float>(h, 0x54);
            const float mx  = Rd<float>(h, 0x5C);
            return cur > 0.f && mx > 1.f && cur < mx - 1.f;
        }

        static bool GetPos(void* so, float out[3])
        {
            if (!so) return false;
            uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
            if (!tn) return false;
            const auto& m = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            out[0] = m.m[3][0];
            out[1] = m.m[3][1];
            out[2] = m.m[3][2];
            return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
        }

        static void* OccupiedVehicle(void* so)
        {
            if (!so) return nullptr;
            const uint16_t f = Rd<uint16_t>(so, 0x4C);
            uint8_t* occ = nullptr;
            if (f & 0x4000u) {
                const uint32_t count = Rd<uint32_t>(so, 0x60);
                uint8_t* table = Rd<uint8_t*>(so, 0x68);
                if (table && count > 44u) occ = Rd<uint8_t*>(table, 0x2C0);
            } else {
                auto get = ((f & 0xF000u) && E.getCompA) ? E.getCompA : E.getCompB;
                occ = get ? get(so, kCharacterOccupantType) : nullptr;
            }
            return occ ? Rd<void*>(occ, 0x78) : nullptr;
        }

        static void* TargetOf(void* so, uint32_t type)
        {
            if (!so) return nullptr;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            uint8_t* comp = nullptr;
            if (flags & 0xC000u) {
                const uint32_t count = Rd<uint32_t>(so, 0x60);
                uint8_t* arr = Rd<uint8_t*>(so, 0x68);
                if (arr && count > 20u) comp = Rd<uint8_t*>(arr, 0x140);
            } else if (E.getCompB) {
                const uint32_t uid = *reinterpret_cast<const uint32_t*>(Base() + kTargetingCompUid);
                if (uid != 0xFFFFFFFFu) comp = E.getCompB(so, uid);
            }
            if (!comp) return nullptr;
            auto* vtbl = Rd<void**>(comp, 0);
            if (!vtbl || !vtbl[0x78 / 8]) return nullptr;
            using GetTs_t = uint8_t*(__fastcall*)(void*);
            uint8_t* ts = reinterpret_cast<GetTs_t>(vtbl[0x78 / 8])(comp);
            if (!ts) return nullptr;
            uint8_t* map  = Rd<uint8_t*>(ts, 0x60);
            uint8_t* ents = Rd<uint8_t*>(ts, 0x58);
            if (!map || !ents) return nullptr;
            const uint8_t idx = map[8 + type];
            return idx ? Rd<void*>(ents, static_cast<size_t>(idx) * 0x38u + 0x28u) : nullptr;
        }

        static bool IsPlayerDialogueBusy(void* player)
        {
            if (!player) return false;
            const uint32_t dacType = *reinterpret_cast<const uint32_t*>(Base() + kDacTypeUid);
            if (!dacType) return false;
            const uint16_t f = Rd<uint16_t>(player, 0x4C);
            uint8_t* dac = nullptr;
            if (f & 0x4000u) {
                const uint32_t count = Rd<uint32_t>(player, 0x60);
                uint8_t* tbl = Rd<uint8_t*>(player, 0x68);
                if (tbl && count > 41u) dac = Rd<uint8_t*>(tbl, 0x290);
            } else if ((f & 0xF000u) && E.getCompA) {
                dac = E.getCompA(player, dacType);
            } else if (E.getCompB) {
                dac = E.getCompB(player, dacType);
            }
            // DialogueAnimationComponent +0xA8 bit 0 = idle (lipsync.cc:15,367)
            return dac && ((dac[0xA8] & 1u) == 0);
        }

        static bool IsModalOrCutsceneActive(double now)
        {
            if (IsModMenuActive() || PauseMenuOpen() || IncheonIntroActive()) return true;
            if (*reinterpret_cast<const uint8_t*>(Base() + kRvaInCutsceneDof) != 0) return true;
            if (E.isUiPaused && E.isUiPaused()) return true;
            if (!E.getTopScreen) return false;
            if ((now - gBark.lastScreenCheckAt) < 0.10) return gBark.cachedScreenBlocked;
            gBark.lastScreenCheckAt = now;
            void* mgr = *reinterpret_cast<void**>(Base() + kUIScreenManagerPtr);
            auto* screen = mgr ? static_cast<const uint8_t*>(E.getTopScreen(mgr)) : nullptr;
            bool blocked = false;
            if (screen) {
                const char* name = reinterpret_cast<const char*>(screen) + 0x18;
                static constexpr const char* kBlockedPrefixes[] = {
                    "Pause", "Options", "WorldMap", "MainMenu", "Splash", "Loading",
                    "Dialog", "Wardrobe", "Garage", "Shop", "Purchase", "Upgrade",
                    "SocialHub", "SaveLoad", "Phone", "Hacking", "LockPick", "Karaoke",
                    "UIHKScreenPause", "UIHKScreenOptions", "UIHKScreenWorldMap",
                    "UIHKScreenMainMenu", "UIHKScreenDialog", "UIHKScreenShop",
                    "UIHKScreenWardrobe", "UIHKScreenGarage", "UIHKScreenUpgrade",
                    "UIHKScreenSaveLoad", "UIHKScreenSocialHub", "UIHKScreenPhone"
                };
                for (const char* pfx : kBlockedPrefixes) {
                    if (_strnicmp(name, pfx, strlen(pfx)) == 0) {
                        blocked = true;
                        break;
                    }
                }
            }
            gBark.cachedScreenBlocked = blocked;
            return blocked;
        }

        static bool IsGameWindowForeground()
        {
            HWND fg = GetForegroundWindow();
            if (!fg) return false;
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            return pid == GetCurrentProcessId();
        }

        static bool HasGroundNear(const float pos[3], void* ignoreA, void* ignoreB)
        {
            if (!E.initRay || !E.castRay) return true;
            void* physics = *reinterpret_cast<void**>(Base() + kPhysicsSystem);
            if (!physics) return true;
            const float from[3] = { pos[0], pos[1], pos[2] + 0.55f };
            const float to[3]   = { pos[0], pos[1], pos[2] - 1.35f };
            alignas(16) uint8_t ray[0x120]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.f;
            for (size_t off : { 0x44u, 0x50u, 0x98u })
                *reinterpret_cast<uint32_t*>(ray + off) = UINT32_MAX;
            E.initRay(ray, from, to, 19);
            if (!E.castRay(physics, ray)) return false;
            void* rigid  = Rd<void*>(ray, 0xB8);
            void* data   = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
            void* comp   = data ? Rd<void*>(data, 0x18) : nullptr;
            void* target = comp ? Rd<void*>(comp, 0x28) : nullptr;
            if (target && (target == ignoreA || target == ignoreB)) return false;
            return true;
        }

        // ---- Settings Persistence ----
        static void SaveSettings()
        {
            if (!gSettingsIniPath[0]) return;
            auto wr = [](const char* key, int val) {
                char buf[32];
                sprintf_s(buf, "%d", val);
                WritePrivateProfileStringA("playable_jason", key, buf, gSettingsIniPath);
            };
            wr("model_enabled",   gCfg.modelEnabled.load(std::memory_order_relaxed) ? 1 : 0);
            wr("outfit",          gCfg.outfit.load(std::memory_order_relaxed));
            wr("voice_enabled",   gCfg.voiceEnabled.load(std::memory_order_relaxed) ? 1 : 0);
            wr("extra_barks",     gCfg.extraBarks.load(std::memory_order_relaxed) ? 1 : 0);
            wr("lipsync_enabled", gCfg.lipsyncEnabled.load(std::memory_order_relaxed) ? 1 : 0);
            wr("npc_interact",    gCfg.npcInteract.load(std::memory_order_relaxed) ? 1 : 0);
        }

        static void LoadSettings()
        {
            if (!gSettingsIniPath[0]) return;
            const bool model   = GetPrivateProfileIntA("playable_jason", "model_enabled", 1, gSettingsIniPath) != 0;
            const int  outfit  = (std::max)(0, (std::min)(2, static_cast<int>(GetPrivateProfileIntA("playable_jason", "outfit", 0, gSettingsIniPath))));
            const bool voice   = GetPrivateProfileIntA("playable_jason", "voice_enabled", 1, gSettingsIniPath) != 0;
            const bool barks   = GetPrivateProfileIntA("playable_jason", "extra_barks", 1, gSettingsIniPath) != 0;
            const bool lipsync = GetPrivateProfileIntA("playable_jason", "lipsync_enabled", 1, gSettingsIniPath) != 0;
            const bool npcInt  = GetPrivateProfileIntA("playable_jason", "npc_interact", 1, gSettingsIniPath) != 0;
            gCfg.modelEnabled.store(model, std::memory_order_relaxed);
            gCfg.outfit.store(outfit, std::memory_order_relaxed);
            gCfg.voiceEnabled.store(voice, std::memory_order_relaxed);
            gCfg.extraBarks.store(barks, std::memory_order_relaxed);
            gCfg.lipsyncEnabled.store(lipsync, std::memory_order_relaxed);
            gCfg.npcInteract.store(npcInt, std::memory_order_relaxed);
        }

        static void ResetDefaults()
        {
            gCfg.modelEnabled.store(true, std::memory_order_relaxed);
            gCfg.outfit.store(0, std::memory_order_relaxed);
            gCfg.voiceEnabled.store(true, std::memory_order_relaxed);
            gCfg.extraBarks.store(true, std::memory_order_relaxed);
            gCfg.lipsyncEnabled.store(true, std::memory_order_relaxed);
            gCfg.npcInteract.store(true, std::memory_order_relaxed);
            SaveSettings();
        }

        static void RegisterJasonModSettings()
        {
            ModSettingsProvider prov;
            prov.modId       = "playable_jason";
            prov.displayName = "PLAYABLE JASON";
            prov.pageTitle   = "PLAYABLE JASON";
            prov.summary     = "Play as Jason Duval (GTA VI): 3 outfits, gameplay voice, 20 Hz facial lip-sync, and GTA-style barks.";
            prov.isEnabled   = []() {
                return gCfg.modelEnabled.load(std::memory_order_relaxed) ||
                       gCfg.voiceEnabled.load(std::memory_order_relaxed);
            };
            prov.onResetDefaults = []() { ResetDefaults(); };
            prov.buildItems = [](std::vector<ModSettingItem>& out) {
                {
                    ModSettingItem it{};
                    it.label       = "JASON MODEL";
                    it.description = "Replace Wei's player model with Jason. Takes effect on save load, wardrobe change, or respawn.";
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = []() { return gCfg.modelEnabled.load(std::memory_order_relaxed); };
                    it.setBool     = [](bool v) { gCfg.modelEnabled.store(v, std::memory_order_relaxed); SaveSettings(); };
                    out.push_back(std::move(it));
                }
                {
                    ModSettingItem it{};
                    it.label       = "OUTFIT";
                    it.description = "Classic (Tee & Jeans), Vice (Floral & Shorts), Denim (Jacket & Jeans). Takes effect on save load, wardrobe change, or respawn.";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "CLASSIC", "VICE", "DENIM" };
                    it.getIndex    = []() { return gCfg.outfit.load(std::memory_order_relaxed); };
                    it.setIndex    = [](int idx) {
                        const int clamped = (std::max)(0, (std::min)(2, idx));
                        gCfg.outfit.store(clamped, std::memory_order_relaxed);
                        SaveSettings();
                    };
                    out.push_back(std::move(it));
                }
                {
                    ModSettingItem it{};
                    it.label       = "JASON VOICE";
                    it.description = "Gameplay grunts and free-roam speech (story dialogue stays Wei). Takes effect live.";
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = []() { return gCfg.voiceEnabled.load(std::memory_order_relaxed); };
                    it.setBool     = [](bool v) { gCfg.voiceEnabled.store(v, std::memory_order_relaxed); SaveSettings(); };
                    out.push_back(std::move(it));
                }
                {
                    ModSettingItem it{};
                    it.label       = "GTA GAMEPLAY BARKS";
                    it.description = "Bonus Jason lines for carjacking, crashes, road rage, fight victory, and stunt jumps. Takes effect live.";
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = []() { return gCfg.extraBarks.load(std::memory_order_relaxed); };
                    it.setBool     = [](bool v) { gCfg.extraBarks.store(v, std::memory_order_relaxed); SaveSettings(); };
                    out.push_back(std::move(it));
                }
                {
                    ModSettingItem it{};
                    it.label       = "LIP-SYNC";
                    it.description = "20 Hz facial mouth animation for Jason's gameplay lines. Takes effect live.";
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = []() { return gCfg.lipsyncEnabled.load(std::memory_order_relaxed); };
                    it.setBool     = [](bool v) { gCfg.lipsyncEnabled.store(v, std::memory_order_relaxed); SaveSettings(); };
                    out.push_back(std::move(it));
                }
                {
                    ModSettingItem it{};
                    it.label       = "NPC INTERACTIONS";
                    it.description = "GTA-style Greet, Antagonize & Defuse prompts when locking onto NPCs (RMB + E/Q/R). Takes effect live.";
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = []() { return gCfg.npcInteract.load(std::memory_order_relaxed); };
                    it.setBool     = [](bool v) { gCfg.npcInteract.store(v, std::memory_order_relaxed); SaveSettings(); };
                    out.push_back(std::move(it));
                }
            };

            RegisterModSettingsProvider(std::move(prov));
        }

        // ---- Bonus Bark Helpers ----
        static void ResetVehicleKinematics()
        {
            gBark.hasVehPrevPos    = false;
            gBark.smoothVz         = 0.f;
            gBark.speedHistCount   = 0;
            gBark.speedHistHead    = 0;
            gBark.airborne         = false;
            gBark.sawDescent       = false;
            gBark.hornDownSince    = 0.0;
            gBark.hornFiredForHold = false;
        }

        static void PushSpeedSample(double now, float speed)
        {
            gBark.speedHist[gBark.speedHistHead] = { now, speed };
            gBark.speedHistHead = (gBark.speedHistHead + 1) % 16;
            if (gBark.speedHistCount < 16) ++gBark.speedHistCount;
        }

        static float PeakRecentSpeed(double now, double windowSec)
        {
            float peak = 0.f;
            for (int i = 0; i < gBark.speedHistCount; ++i) {
                const auto& s = gBark.speedHist[i];
                const double age = now - s.t;
                if (age >= 0.008 && age <= windowSec && s.horizSpeed > peak)
                    peak = s.horizSpeed;
            }
            return peak;
        }

        static void RecordNpcVehicle(void* veh, uint32_t npcUid, double now)
        {
            if (!veh) return;
            const uint32_t vehUid = Rd<uint32_t>(veh, 0x48);
            int emptyIdx = -1;
            int oldestIdx = 0;
            double oldestT = 1e18;
            for (int i = 0; i < 16; ++i) {
                auto& r = gBark.recentNpcVehs[i];
                if (r.vehPtr == veh || (vehUid && r.vehUid == vehUid)) {
                    r.vehPtr = veh;
                    r.vehUid = vehUid;
                    if (npcUid != 0) {
                        r.npcUid = npcUid;
                        r.driverInside = true;
                    }
                    r.seenAt = now;
                    return;
                }
                if (!r.vehPtr && emptyIdx < 0) emptyIdx = i;
                if (r.seenAt < oldestT) { oldestT = r.seenAt; oldestIdx = i; }
            }
            const int slot = (emptyIdx >= 0) ? emptyIdx : oldestIdx;
            gBark.recentNpcVehs[slot] = { veh, vehUid, npcUid, now, npcUid != 0 };
        }

        static void TrackFighterUid(uint32_t uid, double now)
        {
            if (!uid) return;
            for (auto& f : gBark.fighters) {
                if (f.uid == uid) {
                    f.lastSeenAt = now;
                    f.wasAlive   = true;
                    return;
                }
            }
            constexpr size_t kMaxTrackedFighters = 8;
            if (gBark.fighters.size() < kMaxTrackedFighters) {
                gBark.fighters.push_back({ uid, now, true });
                return;
            }
            // Replace stalest tracked fighter slot so per-frame polling stays <= 8 lookups
            size_t oldestIdx = 0;
            for (size_t i = 1; i < gBark.fighters.size(); ++i) {
                if (gBark.fighters[i].lastSeenAt < gBark.fighters[oldestIdx].lastSeenAt)
                    oldestIdx = i;
            }
            gBark.fighters[oldestIdx] = { uid, now, true };
        }

        static void PollTrackedFighters(void* player, const float pPos[3], double now)
        {
            // Expire any stale KO counter immediately so won_fight can NEVER fire > 1.5 s late
            if (gBark.fightKOs > 0 && (now - gBark.lastKoAt) > 1.5) {
                gBark.fightKOs = 0;
                gBark.pendingWonFightAt = 0.0;
            }

            // Instantly enroll the player's current melee attack target without waiting for ScanNearbyWorld
            if (void* atkTgt = TargetOf(player, kTargetAttacking);
                atkTgt && atkTgt != player && IsCharacterSimObject(atkTgt) && IsLivingCharacter(atkTgt)) {
                gBark.lastCombatAt = now;
                TrackFighterUid(Rd<uint32_t>(atkTgt, 0x48), now);
            }

            if (gBark.fighters.empty() || !E.findSimObj) return;

            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);
            int aliveNearby = 0;
            for (auto it = gBark.fighters.begin(); it != gBark.fighters.end();) {
                void* so = E.findSimObj(tree, it->uid);
                const bool alive = so && IsCharacterSimObject(so) && IsLivingCharacter(so);
                if (!alive) {
                    if (it->wasAlive) {
                        it->wasAlive = false;
                        ++gBark.fightKOs;
                        gBark.lastKoAt = now;
                    }
                    it = gBark.fighters.erase(it);
                    continue;
                }
                if (TargetOf(so, kTargetAttacking) == player) {
                    it->lastSeenAt = now;
                    gBark.lastCombatAt = now;
                }
                float fPos[3]{};
                bool tooFar = false;
                if (GetPos(so, fPos)) {
                    const float dx = fPos[0] - pPos[0];
                    const float dy = fPos[1] - pPos[1];
                    if ((dx * dx + dy * dy) > 14.0f * 14.0f) tooFar = true;
                }
                if (tooFar || (now - it->lastSeenAt) > 5.0) {
                    it = gBark.fighters.erase(it);
                    continue;
                }
                ++aliveNearby;
                ++it;
            }

            if (gBark.fightKOs > 0 && (now - gBark.lastKoAt) > 1.5) {
                gBark.fightKOs = 0;
                gBark.pendingWonFightAt = 0.0;
            }

            if (gBark.fightKOs > 0 && aliveNearby == 0) {
                if ((now - gBark.lastKoAt) <= 1.5) {
                    gBark.pendingWonFightAt = gBark.lastKoAt + 0.15;
                }
                gBark.fightKOs = 0;
            } else if (aliveNearby > 0) {
                gBark.pendingWonFightAt = 0.0;
            }
        }

        static bool TryFireBark(void* player, BarkCategory cat, uint32_t eventId, double now, const char* tag);

        static void CheckCarjackStart(void* player, void* tgtVeh, const float pPos[3], double now)
        {
            if (!E.findSimObj) return;
            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);

            // A. Immediate driver-ejected detection: NPC occupying a nearby tracked car just got yanked out
            for (auto& r : gBark.recentNpcVehs) {
                if (!r.driverInside || !r.vehUid || !r.npcUid || (now - r.seenAt) > 4.5) continue;
                void* veh = E.findSimObj(tree, r.vehUid);
                if (!veh || !IsVehicleSimObject(veh)) {
                    r.driverInside = false;
                    continue;
                }
                float vPos[3]{};
                if (!GetPos(veh, vPos)) continue;
                const float dx = vPos[0] - pPos[0];
                const float dy = vPos[1] - pPos[1];
                if ((dx * dx + dy * dy) > 3.2f * 3.2f || fabsf(vPos[2] - pPos[2]) > 2.5f) continue;

                void* npc = E.findSimObj(tree, r.npcUid);
                if (!npc || !IsCharacterSimObject(npc)) {
                    r.driverInside = false;
                    continue;
                }
                if (OccupiedVehicle(npc) != veh) {
                    r.driverInside = false;
                    TryFireBark(player, BARK_CARJACK, kEvJasonCarjack, now, "carjack_yank");
                    return;
                }
            }

            // B. Immediate enter-vehicle key press while targeting an NPC-occupied vehicle within 3.5 m
            const bool enterDown = IsGameWindowForeground() && ((GetAsyncKeyState('E') & 0x8000) != 0);
            const bool enterJustPressed = enterDown && !gBark.prevEnterKeyDown;
            gBark.prevEnterKeyDown = enterDown;
            if (!enterJustPressed || !tgtVeh || !IsVehicleSimObject(tgtVeh)) return;

            float vPos[3]{};
            if (!GetPos(tgtVeh, vPos)) return;
            const float dx = vPos[0] - pPos[0];
            const float dy = vPos[1] - pPos[1];
            if ((dx * dx + dy * dy) > 3.5f * 3.5f || fabsf(vPos[2] - pPos[2]) > 2.5f) return;

            const uint32_t tgtUid = Rd<uint32_t>(tgtVeh, 0x48);
            for (const auto& r : gBark.recentNpcVehs) {
                if ((now - r.seenAt) > 4.5 || !r.npcUid) continue;
                if (r.vehPtr != tgtVeh && !(tgtUid && r.vehUid == tgtUid)) continue;
                void* npc = E.findSimObj(tree, r.npcUid);
                if (npc && IsCharacterSimObject(npc) && IsLivingCharacter(npc) && OccupiedVehicle(npc) == tgtVeh) {
                    TryFireBark(player, BARK_CARJACK, kEvJasonCarjack, now, "carjack_start");
                    return;
                }
            }
        }

        static bool WasVehicleRecentlyNpcOccupied(void* veh, double now)
        {
            if (!veh) return false;
            const uint32_t vehUid = Rd<uint32_t>(veh, 0x48);
            for (const auto& r : gBark.recentNpcVehs) {
                if ((now - r.seenAt) <= 5.5 && (r.vehPtr == veh || (vehUid && r.vehUid == vehUid)))
                    return true;
            }
            return false;
        }

        static bool TryFireBark(void* player, BarkCategory cat, uint32_t eventId, double now, const char* tag)
        {
            if (now < gBark.playerReadyAt) return false;
            if ((now - gBark.lastGlobalBarkAt) < kGlobalBarkCooldownSec) return false;
            if ((now - gBark.lastCatBarkAt[cat]) < kCategoryCooldownSec[cat]) return false;
            if (IsPlayerDialogueBusy(player)) return false;
            if (!PlayJasonBark(player, eventId)) return false;
            gBark.lastGlobalBarkAt   = now;
            gBark.lastCatBarkAt[cat] = now;
            Log("jason: bark [%s] event %08X", tag, eventId);
            return true;
        }

        static void ScanNearbyWorld(void* player, void* curVeh, const float pPos[3], double now)
        {
            if (!E.treeHead || !E.treeNext) return;
            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);
            void* playerAtkTarget = TargetOf(player, kTargetAttacking);

            bool foundTraffic = false;
            bool foundPed     = false;

            for (void* node = E.treeHead(tree); node; node = E.treeNext(tree, node)) {
                auto* obj = static_cast<uint8_t*>(node) - 0x28;
                if (obj == player || obj == curVeh) continue;

                const bool isChar = IsCharacterSimObject(obj);
                const bool isVeh  = !isChar && IsVehicleSimObject(obj);
                if (!isChar && !isVeh) continue;

                float oPos[3]{};
                if (!GetPos(obj, oPos)) continue;
                const float dz = fabsf(oPos[2] - pPos[2]);
                if (dz > 5.0f) continue;
                const float dx = oPos[0] - pPos[0];
                const float dy = oPos[1] - pPos[1];
                const float d2 = dx * dx + dy * dy;

                if (isVeh) {
                    if (curVeh && d2 <= 12.0f * 12.0f) foundTraffic = true;
                    continue;
                }

                // Character NPC
                if (!IsLivingCharacter(obj)) continue;
                if (curVeh) {
                    if (d2 <= 10.0f * 10.0f) foundPed = true;
                    continue;
                }

                // On foot: track NPCs occupying nearby vehicles (for carjack detection)
                if (d2 <= 14.0f * 14.0f) {
                    if (void* occVeh = OccupiedVehicle(obj)) {
                        RecordNpcVehicle(occVeh, Rd<uint32_t>(obj, 0x48), now);
                        continue;
                    }
                }

                // On foot: track nearby active combat opponents (tight criteria so passive/injured bystanders never hold fightKOs!)
                if (d2 <= 12.0f * 12.0f) {
                    const bool attackingPlayer = (TargetOf(obj, kTargetAttacking) == player);
                    const bool playerAttacking = (playerAtkTarget == obj);
                    const bool damagedInFight  = (d2 <= 6.5f * 6.5f) && IsDamagedCharacter(obj) &&
                                                 ((now - gBark.lastCombatAt) < 2.5);
                    if (attackingPlayer || playerAttacking) {
                        gBark.lastCombatAt = now;
                        TrackFighterUid(Rd<uint32_t>(obj, 0x48), now);
                    } else if (damagedInFight) {
                        TrackFighterUid(Rd<uint32_t>(obj, 0x48), now);
                    }
                }
            }

            gBark.nearbyTrafficForHorn = foundTraffic;
            gBark.nearbyPedForHorn     = foundPed;
        }

        static bool CheckCarjackOnBoard(void* player, void* curVeh, const float pPos[3], double now)
        {
            if (WasVehicleRecentlyNpcOccupied(curVeh, now)) return true;
            if (!E.treeHead || !E.treeNext) return false;
            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);
            const bool recentFight = (now - gBark.lastCombatAt) < 8.0;
            for (void* node = E.treeHead(tree); node; node = E.treeNext(tree, node)) {
                auto* obj = static_cast<uint8_t*>(node) - 0x28;
                if (obj == player || !IsCharacterSimObject(obj) || !IsLivingCharacter(obj)) continue;
                if (OccupiedVehicle(obj) == curVeh) return true;
                if (recentFight) {
                    float oPos[3]{};
                    if (GetPos(obj, oPos)) {
                        const float dx = oPos[0] - pPos[0];
                        const float dy = oPos[1] - pPos[1];
                        if ((dx * dx + dy * dy) <= 4.5f * 4.5f && fabsf(oPos[2] - pPos[2]) <= 2.5f)
                            return true;
                    }
                }
            }
            return false;
        }

        // =====================================================================
        // OPG / GTA VI Multi-Turn NPC Conversation System (Greet / Antagonize / Defuse)
        // =====================================================================
        enum NpcMood : int
        {
            MOOD_NEUTRAL  = 0,
            MOOD_FRIENDLY = 1,
            MOOD_ANNOYED  = 2,
            MOOD_AGITATED = 3,
            MOOD_HOSTILE  = 4,
            MOOD_DEFUSED  = 5
        };

        enum PendingReplyKind : int
        {
            REPLY_NONE = 0,
            REPLY_GREET,
            REPLY_GREET_POS,
            REPLY_ANNOYED,
            REPLY_AGITATED,
            REPLY_FIGHT,
            REPLY_FLEE,
            REPLY_DEFUSE
        };

        struct NpcConvRecord
        {
            uint32_t npcUid = 0;
            int      mood = MOOD_NEUTRAL;
            int      greetCount = 0;
            int      antagCount = 0;
            double   lastInteractAt = -1000.0;
            double   npcReplyAt = 0.0;
            int      pendingReplyKind = REPLY_NONE;
            bool     pendingEscalate = false;
            bool     escalateToFight = false;
            bool     escalated = false;
            bool     facingPlayer = false;
            double   releaseFaceAt = 0.0;
        };

        struct ConvRuntime
        {
            static constexpr int kMaxRecords = 16;
            NpcConvRecord records[kMaxRecords]{};
            double        cooldownUntil = 0.0;
            int           flashSlot = -1;
            double        flashUntil = 0.0;
            bool          prevGreetDown = false;
            bool          prevAntagDown = false;
            bool          prevDefuseDown = false;
            uint32_t      fallbackLockUid = 0;
            bool          uiPublishedActive = false;
        };
        ConvRuntime gConv;

        using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        static XInputGetState_t ResolveXInput()
        {
            static XInputGetState_t fn = nullptr;
            static bool tried = false;
            if (tried) return fn;
            tried = true;
            static constexpr const char* kDlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
            for (const char* dll : kDlls) {
                HMODULE m = LoadLibraryA(dll);
                if (!m) continue;
                fn = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState"));
                if (fn) break;
            }
            return fn;
        }

        static uint8_t* GetCompByUidRva(void* so, uint32_t uidRva)
        {
            if (!so || !E.getCompB) return nullptr;
            const uint32_t uid = *reinterpret_cast<const uint32_t*>(Base() + uidRva);
            if (uid == 0xFFFFFFFFu || uid == 0u) return nullptr;
            return E.getCompB(so, uid);
        }

        static uint8_t* GetTargetingComp(void* so)
        {
            if (!so) return nullptr;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            if (flags & 0xC000u) {
                const uint32_t count = Rd<uint32_t>(so, 0x60);
                uint8_t* arr = Rd<uint8_t*>(so, 0x68);
                if (arr && count > 20u) return Rd<uint8_t*>(arr, 0x140);
            }
            return GetCompByUidRva(so, kTargetingCompUid);
        }

        static int GetNpcFaction(void* npc)
        {
            uint8_t* cp = GetCompByUidRva(npc, kUidCharProps);
            if (!cp) return -1;
            return static_cast<int>(*reinterpret_cast<const uint32_t*>(cp + kCharPropsFaction));
        }

        static bool IsAggressiveNpcFaction(int faction)
        {
            // Verified GOG CL492282 eFactionClass table:
            // 3=LAW, 5..16=Triads & Bouncers, 19=AMBIENT_AGGRESSIVE, 32..33=HOSTILE_SPECIAL_1/2, 36=LAW_HOSTILE
            return (faction == 3) || (faction >= 5 && faction <= 16) ||
                   (faction == 19) || (faction == 32) || (faction == 33) || (faction == 36);
        }

        static bool IsIndifferentCivilianFaction(int faction)
        {
            // 1=INDIFFERENT, 17=INNOCENT, 18=STUDENT, 20..23=AMBIENT_GROUP_1..4
            return faction == 1 || faction == 17 || faction == 18 || (faction >= 20 && faction <= 23);
        }

        static bool DecideNpcWillFight(void* npc, uint32_t npcUid)
        {
            const int fac = GetNpcFaction(npc);
            if (IsAggressiveNpcFaction(fac)) return true;
            // Deterministic per-NPC personality: ~65% pick a fistfight, ~35% panic & flee
            const uint32_t h = (npcUid * 2654435761u) ^ (npcUid >> 13);
            return (h % 100u) < 65u;
        }

        static bool TriggerNpcSpeechChain(void* npc, std::initializer_list<const char*> contexts)
        {
            for (const char* ctx : contexts) {
                if (TriggerNpcAmbientSpeech(npc, ctx)) return true;
            }
            return false;
        }

        static void PlayNpcMoodReply(void* npc, int replyKind)
        {
            switch (replyKind) {
            case REPLY_GREET:
                TriggerNpcSpeechChain(npc, { "GREET", "GREET_FRIEND", "REACT_AMUSED", "AGREE_RESPECTFUL", "PLEASED" });
                break;
            case REPLY_GREET_POS:
                TriggerNpcSpeechChain(npc, { "PLEASED", "REACT_AMUSED", "CHARM", "AGREE_RESPECTFUL", "GREET" });
                break;
            case REPLY_ANNOYED:
                TriggerNpcSpeechChain(npc, { "SHOCKED", "PUSHED", "UNHAPPY", "DISMISS", "MOVE" });
                break;
            case REPLY_AGITATED:
                TriggerNpcSpeechChain(npc, { "REACT_HOSTILE", "INSULT", "COMBAT_PRE_POSTURE", "ARGUMENT", "SHOCKED" });
                break;
            case REPLY_FIGHT:
                TriggerNpcSpeechChain(npc, { "COMBAT_TAUNT_ANGRY", "COMBAT_PRE_POSTURE", "REACT_HOSTILE", "INSULT" });
                break;
            case REPLY_FLEE:
                TriggerNpcSpeechChain(npc, { "CONFUSED_FEAR", "COMBAT_BEG", "SHOCKED", "DONT_SHOOT" });
                break;
            case REPLY_DEFUSE:
                TriggerNpcSpeechChain(npc, { "AGREE_RESPECTFUL", "DISMISS_RESPECTFUL", "BYE", "PLEASED", "GREET" });
                break;
            default:
                break;
            }
        }

        static void ApplyNpcLookAtPlayer(void* npc, void* player, const float pPos[3], bool alsoFaceBody)
        {
            if (!npc || !player) return;
            if (E.tsSetTarget) {
                if (uint8_t* ts = GetTargetingComp(npc)) {
                    E.tsSetTarget(ts, kTargetLookAt, player);
                    if (alsoFaceBody) {
                        E.tsSetTarget(ts, kTargetAIObjective, player);
                    }
                }
            }
            if (uint8_t* ai = GetCompByUidRva(npc, kUidAIEntity)) {
                if (E.headTrack) {
                    const float headPos[3] = { pPos[0], pPos[1], pPos[2] + 1.62f };
                    E.headTrack(ai, headPos);
                }
                if (alsoFaceBody && E.setObjective) {
                    E.setObjective(ai, kObjectiveFaceTarget, "sdmod::jason_conv");
                }
            }
            // Also have Jason look naturally at the NPC
            if (E.tsSetTarget) {
                if (uint8_t* pTs = GetTargetingComp(player)) {
                    E.tsSetTarget(pTs, kTargetLookAt, npc);
                }
            }
        }

        static void ReleaseNpcFaceObjective(void* npc)
        {
            if (!npc) return;
            if (uint8_t* ai = GetCompByUidRva(npc, kUidAIEntity)) {
                if (E.setObjective) {
                    E.setObjective(ai, kObjectiveNone, "sdmod::jason_conv_end");
                }
                if (DetectBuild() == Build::GogCL492282) {
                    *reinterpret_cast<int*>(ai + 0x368) = -1; // Release head-track override
                }
            }
        }

        static void ExecuteNpcEscalation(void* npc, void* player, bool fight)
        {
            if (!npc || !player) return;
            uint8_t* ai = GetCompByUidRva(npc, kUidAIEntity);
            uint8_t* ts = GetTargetingComp(npc);
            if (!ai || !ts || !E.setObjective || !E.tsSetTarget) return;

            if (fight) {
                // Per-NPC faction upgrade only for indifferent street peds (NEVER modifies global standing table!)
                const int fac = GetNpcFaction(npc);
                if (IsIndifferentCivilianFaction(fac) && E.factionInstance && E.setFaction) {
                    if (void* fi = E.factionInstance()) {
                        const qSymbol aggro{ Hash32("AMBIENT_AGGRESSIVE") };
                        E.setFaction(fi, npc, &aggro);
                    }
                }
                ai[kAIHostilityEnabled] = 1;
                *reinterpret_cast<float*>(ai + kAIRange0) = 1000.0f;
                *reinterpret_cast<float*>(ai + kAIRange1) = 1000.0f;
                // Verified safe encounter-style attack objective (NEVER calls 0x384FD0!)
                E.setObjective(ai, kObjectiveAttackTarget, "sdmod::jason_conv_fight");
                E.tsSetTarget(ts, kTargetAIObjective, player);
                if (E.setDesiredTarget) {
                    if (uint8_t* tc = GetCompByUidRva(npc, kUidAttackTarget)) {
                        E.setDesiredTarget(tc, kTargetFocus, player);
                    }
                }
                Log("jason: NPC %08X escalated to FISTFIGHT (faction=%d)", Rd<uint32_t>(npc, 0x48), fac);
            } else {
                // Verified native eAI_OBJECTIVE_FLEE (enum 8 in 0x206C240)
                E.setObjective(ai, kObjectiveFlee, "sdmod::jason_conv_flee");
                E.tsSetTarget(ts, kTargetAIObjective, player);
                Log("jason: NPC %08X escalated to PANIC/FLEE", Rd<uint32_t>(npc, 0x48));
            }
        }

        static NpcConvRecord* FindConvRecord(uint32_t uid)
        {
            if (!uid) return nullptr;
            for (auto& r : gConv.records) {
                if (r.npcUid == uid) return &r;
            }
            return nullptr;
        }

        static NpcConvRecord* FindOrCreateConvRecord(uint32_t uid, double now)
        {
            if (auto* existing = FindConvRecord(uid)) return existing;
            int slot = 0;
            double oldest = 1e18;
            for (int i = 0; i < ConvRuntime::kMaxRecords; ++i) {
                if (gConv.records[i].npcUid == 0) {
                    slot = i;
                    break;
                }
                if (gConv.records[i].lastInteractAt < oldest) {
                    oldest = gConv.records[i].lastInteractAt;
                    slot = i;
                }
            }
            auto& r = gConv.records[slot];
            r = NpcConvRecord{};
            r.npcUid = uid;
            r.lastInteractAt = now;
            return &r;
        }

        static bool GetCameraForward2D(float outFwd[2])
        {
            if (!E.director) return false;
            uint8_t* d = E.director();
            uint8_t* bcam = d ? Rd<uint8_t*>(d, 0x50) : nullptr;
            if (!bcam) return false;
            const float* m = reinterpret_cast<const float*>(bcam + 0x50 + 0x80);
            const float fx = -m[8], fy = -m[9];
            const float len = std::hypot(fx, fy);
            if (len < 1e-4f) return false;
            outFwd[0] = fx / len;
            outFwd[1] = fy / len;
            return true;
        }

        // Standalone fallback target picker when Expanded Movesets is disabled
        static void* FindFallbackConvTarget(void* player, const float pPos[3])
        {
            if (!E.treeHead || !E.treeNext) return nullptr;
            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);

            // Stick to existing locked target if still alive and within 8.0 m
            if (gConv.fallbackLockUid && E.findSimObj) {
                void* cur = E.findSimObj(tree, gConv.fallbackLockUid);
                if (cur && cur != player && IsCharacterSimObject(cur) && IsLivingCharacter(cur) && !OccupiedVehicle(cur)) {
                    float oPos[3]{};
                    if (GetPos(cur, oPos)) {
                        const float dx = oPos[0] - pPos[0];
                        const float dy = oPos[1] - pPos[1];
                        if ((dx * dx + dy * dy) <= 8.0f * 8.0f && fabsf(oPos[2] - pPos[2]) <= 2.6f) {
                            return cur;
                        }
                    }
                }
                gConv.fallbackLockUid = 0;
            }

            float fwd[2] = { 1.f, 0.f };
            const bool hasCam = GetCameraForward2D(fwd);
            void* best = nullptr;
            float bestScore = 1e9f;

            for (void* node = E.treeHead(tree); node; node = E.treeNext(tree, node)) {
                auto* obj = static_cast<uint8_t*>(node) - 0x28;
                if (obj == player || !IsCharacterSimObject(obj) || !IsLivingCharacter(obj) || OccupiedVehicle(obj))
                    continue;
                float oPos[3]{};
                if (!GetPos(obj, oPos)) continue;
                const float dz = fabsf(oPos[2] - pPos[2]);
                if (dz > 2.5f) continue;
                const float dx = oPos[0] - pPos[0];
                const float dy = oPos[1] - pPos[1];
                const float d2 = dx * dx + dy * dy;
                if (d2 < 0.04f || d2 > 7.5f * 7.5f) continue;
                const float dist = sqrtf(d2);
                float score = dist;
                if (hasCam) {
                    const float dot = (dx * fwd[0] + dy * fwd[1]) / dist;
                    if (dot < 0.25f) continue; // must be in front of camera
                    score += (1.0f - dot) * 4.5f;
                }
                if (score < bestScore) {
                    bestScore = score;
                    best = obj;
                }
            }
            if (best) gConv.fallbackLockUid = Rd<uint32_t>(best, 0x48);
            return best;
        }

        static void ClearNpcInteractOverlay()
        {
            gNpcInteractActive.store(false, std::memory_order_release);
            if (gConv.uiPublishedActive) {
                gConv.uiPublishedActive = false;
                SetNpcInteractUi(NpcInteractUiSnapshot{});
            }
        }

        static void ServicePendingNpcRepliesAndExpiry(void* player, const float pPos[3], uint32_t activeLockUid, double now)
        {
            if (!E.findSimObj) return;
            void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);

            for (auto& r : gConv.records) {
                if (!r.npcUid) continue;
                void* npc = E.findSimObj(tree, r.npcUid);
                const bool alive = npc && IsCharacterSimObject(npc) && IsLivingCharacter(npc) && !OccupiedVehicle(npc);
                if (!alive || (now - r.lastInteractAt) > 90.0) {
                    if (alive && r.facingPlayer && !r.escalated) {
                        ReleaseNpcFaceObjective(npc);
                    }
                    r = NpcConvRecord{};
                    continue;
                }

                // Fire scheduled native Sleeping Dogs NPC voice reply + AI escalation
                if (r.npcReplyAt > 0.0 && now >= r.npcReplyAt) {
                    r.npcReplyAt = 0.0;
                    const int replyKind = r.pendingReplyKind;
                    r.pendingReplyKind = REPLY_NONE;

                    if (r.pendingEscalate) {
                        r.pendingEscalate = false;
                        r.escalated       = true;
                        r.facingPlayer    = false;
                        PlayNpcMoodReply(npc, replyKind);
                        ExecuteNpcEscalation(npc, player, r.escalateToFight);
                    } else {
                        ApplyNpcLookAtPlayer(npc, player, pPos, true);
                        r.facingPlayer  = true;
                        r.releaseFaceAt = now + 4.5;
                        PlayNpcMoodReply(npc, replyKind);
                    }
                }

                // Release temporary FACE_TARGET objective once conversation idles & player isn't locked on
                if (r.facingPlayer && !r.escalated && r.npcUid != activeLockUid &&
                    r.npcReplyAt <= 0.0 && now >= r.releaseFaceAt) {
                    r.facingPlayer = false;
                    ReleaseNpcFaceObjective(npc);
                }
            }
        }

        static const char* MoodHeaderLabel(int mood, bool fleeEscalated)
        {
            switch (mood) {
            case MOOD_FRIENDLY: return "FRIENDLY";
            case MOOD_ANNOYED:  return "ANNOYED";
            case MOOD_AGITATED: return "AGITATED";
            case MOOD_HOSTILE:  return fleeEscalated ? "PANICKING" : "HOSTILE";
            case MOOD_DEFUSED:  return "CALMED";
            default:            return "STRANGER";
            }
        }

        static void UpdateNpcInteraction(void* player, void* curVeh, const float pPos[3], double now)
        {
            if (!IsJasonNpcInteractEnabled() || curVeh != nullptr) {
                gConv.fallbackLockUid = 0;
                gConv.prevGreetDown = gConv.prevAntagDown = gConv.prevDefuseDown = false;
                ClearNpcInteractOverlay();
                ServicePendingNpcRepliesAndExpiry(player, pPos, 0, now);
                return;
            }

            // 1. Acquire lock-on state seamlessly from Expanded Movesets (or standalone RMB/LT fallback)
            void* lockedNpc = nullptr;
            bool  lockHeld = false;
            bool  busyInCombat = false;
            bool  usingGamepad = false;
            const bool emActive = ExpandedMovesetsGetLockInfo(&lockedNpc, &lockHeld, &busyInCombat);
            if (emActive) {
                usingGamepad = ExpandedMovesetsUsingGamepad();
            }

            // Read XInput buttons (used both for pad conversation actions and standalone LT fallback)
            bool padLtDown = false, padYDown = false, padXDown = false, padBDown = false;
            if (auto fn = ResolveXInput()) {
                static ULONGLONG skipUntil[4]{};
                const ULONGLONG tick = GetTickCount64();
                for (DWORD i = 0; i < 4; ++i) {
                    if (tick < skipUntil[i]) continue;
                    XINPUT_STATE st{};
                    if (fn(i, &st) != ERROR_SUCCESS) { skipUntil[i] = tick + 2000ull; continue; }
                    padLtDown = (st.Gamepad.bLeftTrigger > 90);
                    padYDown  = (st.Gamepad.wButtons & XINPUT_GAMEPAD_Y) != 0;
                    padXDown  = (st.Gamepad.wButtons & XINPUT_GAMEPAD_X) != 0;
                    padBDown  = (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) != 0;
                    if (!emActive && (padLtDown || padYDown || padXDown || padBDown)) {
                        usingGamepad = true;
                    }
                    break;
                }
            }

            const bool fg = IsGameWindowForeground();
            if (!emActive) {
                lockHeld = (fg && ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0)) || padLtDown;
                if (lockHeld) {
                    lockedNpc = FindFallbackConvTarget(player, pPos);
                } else {
                    gConv.fallbackLockUid = 0;
                }
                busyInCombat = (TargetOf(player, kTargetAttacking) != nullptr);
            }

            // Validate target eligibility: living on-foot pedestrian within 7.5 m, not actively attacking Jason
            bool eligible = false;
            uint32_t npcUid = 0;
            if (lockHeld && !busyInCombat && lockedNpc && lockedNpc != player &&
                IsCharacterSimObject(lockedNpc) && IsLivingCharacter(lockedNpc) && !OccupiedVehicle(lockedNpc)) {
                float nPos[3]{};
                if (GetPos(lockedNpc, nPos)) {
                    const float dx = nPos[0] - pPos[0];
                    const float dy = nPos[1] - pPos[1];
                    const float dz = fabsf(nPos[2] - pPos[2]);
                    const bool npcAttackingPlayer = (TargetOf(lockedNpc, kTargetAttacking) == player);
                    if ((dx * dx + dy * dy) <= 7.5f * 7.5f && dz <= 2.6f && !npcAttackingPlayer) {
                        npcUid = Rd<uint32_t>(lockedNpc, 0x48);
                        if (npcUid != 0) {
                            auto* existing = FindConvRecord(npcUid);
                            // Once an NPC has escalated to a fistfight/flee, yield prompts to combat after a brief beat
                            if (!existing || !existing->escalated || (now - existing->lastInteractAt) < 1.6) {
                                eligible = true;
                            }
                        }
                    }
                }
            }

            ServicePendingNpcRepliesAndExpiry(player, pPos, eligible ? npcUid : 0u, now);

            if (!eligible) {
                gConv.prevGreetDown = gConv.prevAntagDown = gConv.prevDefuseDown = false;
                ClearNpcInteractOverlay();
                return;
            }

            // Keep natural eye-contact while holding lock-on
            ApplyNpcLookAtPlayer(lockedNpc, player, pPos, false);
            gNpcInteractActive.store(true, std::memory_order_release);

            NpcConvRecord* rec = FindConvRecord(npcUid);
            const int  mood      = rec ? rec->mood : MOOD_NEUTRAL;
            const int  greetCnt  = rec ? rec->greetCount : 0;
            const int  antagCnt  = rec ? rec->antagCount : 0;
            const bool escalated = rec && rec->escalated;
            const bool isHostile = (mood == MOOD_HOSTILE) || escalated;
            const bool canGreet  = !isHostile;
            const bool canAntag  = !isHostile;
            const bool canDefuse = !escalated && (mood == MOOD_ANNOYED || mood == MOOD_AGITATED);
            const bool cooling   = (now < gConv.cooldownUntil) || (rec && rec->npcReplyAt > 0.0);

            // Poll rising edges: E/Y = Greet, Q/X = Antagonize, R/B = Defuse
            const bool greetDown  = (fg && ((GetAsyncKeyState('E') & 0x8000) != 0)) || (usingGamepad && padYDown);
            const bool antagDown  = (fg && ((GetAsyncKeyState('Q') & 0x8000) != 0)) || (usingGamepad && padXDown);
            const bool defuseDown = (fg && ((GetAsyncKeyState('R') & 0x8000) != 0)) || (usingGamepad && padBDown);

            const bool greetPressed  = greetDown  && !gConv.prevGreetDown;
            const bool antagPressed  = antagDown  && !gConv.prevAntagDown;
            const bool defusePressed = defuseDown && !gConv.prevDefuseDown;
            gConv.prevGreetDown  = greetDown;
            gConv.prevAntagDown  = antagDown;
            gConv.prevDefuseDown = defuseDown;

            if (!cooling && !IsPlayerDialogueBusy(player)) {
                auto triggerTurn = [&](int actionSlot, uint32_t jasonEventId, int newMood, int replyKind,
                                       double replyDelay, bool escalate, bool willFight, const char* tag) {
                    NpcConvRecord* r = FindOrCreateConvRecord(npcUid, now);
                    r->lastInteractAt   = now;
                    r->mood             = newMood;
                    r->npcReplyAt       = now + replyDelay;
                    r->pendingReplyKind = replyKind;
                    r->pendingEscalate  = escalate;
                    r->escalateToFight  = willFight;
                    r->facingPlayer     = true;
                    r->releaseFaceAt    = now + 5.0;

                    ApplyNpcLookAtPlayer(lockedNpc, player, pPos, true);
                    PlayJasonBark(player, jasonEventId);

                    gConv.cooldownUntil = now + 1.85;
                    gConv.flashSlot     = actionSlot;
                    gConv.flashUntil    = now + 0.32;
                    Log("jason: conv [%s] npc=%08X mood=%d ev=%08X escalate=%d fight=%d",
                        tag, npcUid, newMood, jasonEventId, escalate ? 1 : 0, willFight ? 1 : 0);
                };

                if (defusePressed && canDefuse) {
                    NpcConvRecord* r = FindOrCreateConvRecord(npcUid, now);
                    r->antagCount = 0;
                    triggerTurn(2, kEvJasonConvDefuse, MOOD_DEFUSED, REPLY_DEFUSE, 1.35, false, false, "defuse");
                } else if (greetPressed && canGreet) {
                    NpcConvRecord* r = FindOrCreateConvRecord(npcUid, now);
                    if (mood == MOOD_ANNOYED) {
                        // Polite pivot from Annoyed -> calms NPC down
                        r->antagCount = 0;
                        r->greetCount++;
                        triggerTurn(0, kEvJasonConvGreetPos, MOOD_DEFUSED, REPLY_DEFUSE, 1.35, false, false, "greet_calm");
                    } else if (r->greetCount == 0) {
                        r->greetCount++;
                        triggerTurn(0, kEvJasonConvGreet, MOOD_FRIENDLY, REPLY_GREET, 1.35, false, false, "greet_1");
                    } else {
                        r->greetCount++;
                        triggerTurn(0, kEvJasonConvGreetPos, MOOD_FRIENDLY, REPLY_GREET_POS, 1.35, false, false, "greet_pos");
                    }
                } else if (antagPressed && canAntag) {
                    NpcConvRecord* r = FindOrCreateConvRecord(npcUid, now);
                    const int fac = GetNpcFaction(lockedNpc);
                    const bool toughNpc = IsAggressiveNpcFaction(fac);
                    if (r->antagCount == 0) {
                        r->antagCount = 1;
                        triggerTurn(1, kEvJasonConvAntag1, MOOD_ANNOYED, REPLY_ANNOYED, 1.35, false, false, "antag_1");
                    } else if (r->antagCount == 1) {
                        r->antagCount = 2;
                        if (toughNpc) {
                            triggerTurn(1, kEvJasonConvAntag2, MOOD_HOSTILE, REPLY_FIGHT, 1.25, true, true, "antag_2_tough_fight");
                        } else {
                            triggerTurn(1, kEvJasonConvAntag2, MOOD_AGITATED, REPLY_AGITATED, 1.35, false, false, "antag_2");
                        }
                    } else {
                        r->antagCount = 3;
                        const bool fight = DecideNpcWillFight(lockedNpc, npcUid);
                        triggerTurn(1, kEvJasonConvAntag3, MOOD_HOSTILE, fight ? REPLY_FIGHT : REPLY_FLEE,
                                    1.20, true, fight, fight ? "antag_3_fight" : "antag_3_flee");
                    }
                }
            }

            // Refresh state after potential press and publish crisp OPG bottom-right UI snapshot
            rec = FindConvRecord(npcUid);
            const int  curMood      = rec ? rec->mood : MOOD_NEUTRAL;
            const int  curGreetCnt  = rec ? rec->greetCount : 0;
            const int  curAntagCnt  = rec ? rec->antagCount : 0;
            const bool curEscalated = rec && rec->escalated;
            const bool curHostile   = (curMood == MOOD_HOSTILE) || curEscalated;
            const bool curFlee      = rec && (rec->pendingEscalate || rec->escalated) && !rec->escalateToFight;

            NpcInteractUiSnapshot snap{};
            snap.active        = true;
            snap.usingGamepad  = usingGamepad;
            snap.moodLevel     = curMood;
            snap.canGreet      = !curHostile;
            snap.canAntagonize = !curHostile;
            snap.canDefuse     = !curEscalated && (curMood == MOOD_ANNOYED || curMood == MOOD_AGITATED);
            snap.coolingDown   = (now < gConv.cooldownUntil) || (rec && rec->npcReplyAt > 0.0);
            strcpy_s(snap.header, MoodHeaderLabel(curMood, curFlee));
            strcpy_s(snap.greetLabel, (curGreetCnt > 0 && curMood == MOOD_FRIENDLY) ? "CHAT" : "GREET");
            strcpy_s(snap.antagLabel, (curAntagCnt >= 1) ? "PROVOKE" : "ANTAGONIZE");
            strcpy_s(snap.defuseLabel, "DEFUSE");

            if (now < gConv.flashUntil && gConv.flashSlot >= 0) {
                snap.flashSlot  = gConv.flashSlot;
                snap.flashAlpha = static_cast<float>((gConv.flashUntil - now) / 0.32);
            } else {
                snap.flashSlot  = -1;
                snap.flashAlpha = 0.0f;
            }

            gConv.uiPublishedActive = true;
            SetNpcInteractUi(snap);
        }
    } // anonymous namespace

    void InstallPlayableJason(const std::vector<Mod>& mods)
    {
        const Mod* jasonMod = nullptr;
        for (const auto& m : mods) {
            if (_stricmp(m.id.c_str(), "playable_jason") == 0) {
                jasonMod = &m;
                break;
            }
        }
        if (!jasonMod) {
            gModActive.store(false, std::memory_order_relaxed);
            return;
        }

        GetFullPathNameA((jasonMod->dir + "\\settings.ini").c_str(), MAX_PATH, gSettingsIniPath, nullptr);
        LoadSettings();
        gModActive.store(true, std::memory_order_relaxed);
        RegisterJasonModSettings();
        InitExpandedMovesetsUi(nullptr);

        Log("jason: Playable Jason active (model=%d outfit=%d [%s] voice=%d barks=%d lipsync=%d npc_interact=%d)",
            gCfg.modelEnabled.load(std::memory_order_relaxed) ? 1 : 0,
            gCfg.outfit.load(std::memory_order_relaxed),
            GetJasonPlayerPropSetName(),
            gCfg.voiceEnabled.load(std::memory_order_relaxed) ? 1 : 0,
            gCfg.extraBarks.load(std::memory_order_relaxed) ? 1 : 0,
            gCfg.lipsyncEnabled.load(std::memory_order_relaxed) ? 1 : 0,
            gCfg.npcInteract.load(std::memory_order_relaxed) ? 1 : 0);
    }

    bool IsJasonModActive()
    {
        return gModActive.load(std::memory_order_relaxed);
    }

    bool IsJasonModelEnabled()
    {
        return gModActive.load(std::memory_order_relaxed) &&
               gCfg.modelEnabled.load(std::memory_order_relaxed);
    }

    const char* GetJasonPlayerPropSetName()
    {
        const int idx = gCfg.outfit.load(std::memory_order_relaxed);
        return kOutfitPropSets[(idx >= 0 && idx < 3) ? idx : 0];
    }

    bool IsJasonVoiceEnabled()
    {
        return gModActive.load(std::memory_order_relaxed) &&
               gCfg.voiceEnabled.load(std::memory_order_relaxed);
    }

    bool IsJasonLipsyncEnabled()
    {
        return gModActive.load(std::memory_order_relaxed) &&
               gCfg.lipsyncEnabled.load(std::memory_order_relaxed);
    }

    bool IsJasonNpcInteractEnabled()
    {
        return gModActive.load(std::memory_order_relaxed) &&
               gCfg.npcInteract.load(std::memory_order_relaxed);
    }

    bool IsJasonNpcInteractActive()
    {
        return gNpcInteractActive.load(std::memory_order_acquire);
    }

    void PlayableJasonFrame()
    {
        if (!IsJasonModActive() || IncheonSessionActive()) {
            ClearNpcInteractOverlay();
            return;
        }

        const bool wantBarks    = IsJasonVoiceEnabled() && gCfg.extraBarks.load(std::memory_order_relaxed);
        const bool wantInteract = IsJasonNpcInteractEnabled();
        if (!wantBarks && !wantInteract) {
            ClearNpcInteractOverlay();
            return;
        }

        ResolveApi();
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        const double now = NowSec();
        if (!player || !IsLivingCharacter(player) || IsModalOrCutsceneActive(now)) {
            ResetVehicleKinematics();
            gBark.pendingWonFightAt = 0.0;
            gBark.hasFootPrevPos    = false;
            gBark.footSpeed         = 0.f;
            ClearNpcInteractOverlay();
            return;
        }

        if (player != gBark.lastPlayer) {
            gBark.lastPlayer        = player;
            gBark.playerReadyAt     = now + kStartupGraceSec;
            gBark.prevVeh           = OccupiedVehicle(player);
            gBark.enteredVehAt      = now;
            gBark.fighters.clear();
            gBark.fightKOs          = 0;
            gBark.pendingWonFightAt = 0.0;
            gBark.prevEnterKeyDown  = false;
            gBark.hasFootPrevPos    = false;
            gBark.footSpeed         = 0.f;
            ResetVehicleKinematics();
            gConv = ConvRuntime{};
            ClearNpcInteractOverlay();
            return;
        }

        float pPos[3]{};
        if (!GetPos(player, pPos)) {
            ClearNpcInteractOverlay();
            return;
        }

        void* curVeh = OccupiedVehicle(player);

        // Run OPG / GTA VI Multi-Turn NPC Conversation System (Greet / Antagonize / Defuse)
        UpdateNpcInteraction(player, curVeh, pPos, now);

        if (!wantBarks) return;

        // Track on-foot horizontal speed (20 Hz sample) to throttle idle world scans
        if (!curVeh) {
            if (!gBark.hasFootPrevPos) {
                memcpy(gBark.footPrevPos, pPos, sizeof(pPos));
                gBark.footPrevT      = now;
                gBark.footSpeed      = 0.f;
                gBark.hasFootPrevPos = true;
            } else {
                const double fdt = now - gBark.footPrevT;
                if (fdt >= 0.05) {
                    const float dist = std::hypot(pPos[0] - gBark.footPrevPos[0], pPos[1] - gBark.footPrevPos[1]);
                    const float inst = (fdt <= 0.5) ? static_cast<float>(dist / fdt) : 0.f;
                    gBark.footSpeed  = gBark.footSpeed * 0.5f + inst * 0.5f;
                    memcpy(gBark.footPrevPos, pPos, sizeof(pPos));
                    gBark.footPrevT  = now;
                }
            }
        } else {
            gBark.hasFootPrevPos = false;
            gBark.footSpeed      = 0.f;
        }

        // Also note if player is targeting an occupied vehicle right before boarding
        void* tgtVeh = !curVeh ? TargetOf(player, kTargetVehicle) : nullptr;
        if (tgtVeh && WasVehicleRecentlyNpcOccupied(tgtVeh, now)) {
            RecordNpcVehicle(tgtVeh, 0, now);
        }

        // Periodic nearby world scan:
        //   - On-foot near combat or occupied vehicles: 0.25 s (crisp fighter & carjack pickup)
        //   - Driving / moving: 0.50 s
        //   - Idle on-foot (stationary, out of combat, no tracked fighters, no targets): 1.00 s
        const double scanElapsed = now - gBark.lastScanAt;
        const bool fastOnFootScan = !curVeh &&
            (!gBark.fighters.empty() || tgtVeh != nullptr || (now - gBark.lastCombatAt) < 4.0);
        const double scanInterval = fastOnFootScan ? 0.25 : 0.50;
        if (scanElapsed >= scanInterval) {
            bool runScan = true;
            if (!curVeh && gBark.fighters.empty() &&
                gBark.footSpeed < 0.25f &&
                (now - gBark.lastCombatAt) > 6.0 &&
                tgtVeh == nullptr &&
                TargetOf(player, kTargetAttacking) == nullptr) {
                runScan = (scanElapsed >= 1.00);
            }
            if (runScan) {
                gBark.lastScanAt = now;
                ScanNearbyWorld(player, curVeh, pPos, now);
            }
        }

        // Instant per-frame fighter KO & carjack-start polling (zero tree walk, < 0.001 ms!)
        if (!curVeh) {
            PollTrackedFighters(player, pPos, now);
            if (!IsJasonNpcInteractActive()) {
                CheckCarjackStart(player, tgtVeh, pPos, now);
            } else {
                gBark.prevEnterKeyDown = false;
            }
        } else {
            gBark.prevEnterKeyDown = false;
        }

        // 1. Carjack fallback: on-foot -> occupied vehicle transition (deduplicated by BARK_CARJACK cooldown)
        if (!gBark.prevVeh && curVeh) {
            gBark.enteredVehAt      = now;
            gBark.fightKOs          = 0;
            gBark.pendingWonFightAt = 0.0;
            ResetVehicleKinematics();
            if (CheckCarjackOnBoard(player, curVeh, pPos, now)) {
                TryFireBark(player, BARK_CARJACK, kEvJasonCarjack, now, "carjack");
            }
        } else if (gBark.prevVeh && !curVeh) {
            ResetVehicleKinematics();
        }
        gBark.prevVeh = curVeh;

        // 4. Fight victory crisp trigger (0.15 s beat after last nearby attacker KO'd, hard-capped <= 1.5 s after KO)
        if (!curVeh && gBark.pendingWonFightAt > 0.0 && now >= gBark.pendingWonFightAt) {
            gBark.pendingWonFightAt = 0.0;
            if (gBark.fighters.empty() && (now - gBark.lastKoAt) <= 1.5) {
                TryFireBark(player, BARK_WON_FIGHT, kEvJasonWonFight, now, "won_fight");
            }
        }

        // Vehicle-only barks: 2. Crash, 3. Stunt Jump, 5. Road Rage
        if (!curVeh) return;

        float vPos[3]{};
        if (!GetPos(curVeh, vPos)) return;

        if (!gBark.hasVehPrevPos) {
            memcpy(gBark.vehPrevPos, vPos, sizeof(vPos));
            gBark.vehPrevT      = now;
            gBark.hasVehPrevPos = true;
            return;
        }

        const double dt = now - gBark.vehPrevT;
        if (dt < 0.004) return;
        if (dt > 0.25) {
            memcpy(gBark.vehPrevPos, vPos, sizeof(vPos));
            gBark.vehPrevT = now;
            ResetVehicleKinematics();
            return;
        }

        const float invDt = static_cast<float>(1.0 / dt);
        const float vx = (vPos[0] - gBark.vehPrevPos[0]) * invDt;
        const float vy = (vPos[1] - gBark.vehPrevPos[1]) * invDt;
        const float vz = (vPos[2] - gBark.vehPrevPos[2]) * invDt;
        const float horizSpeed = std::hypot(vx, vy);
        const float totalSpeed = std::hypot(horizSpeed, vz);

        memcpy(gBark.vehPrevPos, vPos, sizeof(vPos));
        gBark.vehPrevT = now;

        // Reject teleports / streaming snaps (> 120 m/s ~ 432 km/h)
        if (totalSpeed > 120.0f) {
            ResetVehicleKinematics();
            return;
        }

        gBark.smoothVz = gBark.smoothVz * 0.65f + vz * 0.35f;
        PushSpeedSample(now, horizSpeed);

        const double inVehFor = now - gBark.enteredVehAt;
        if (inVehFor < 0.65) return;

        // 2. Crash & 5a. Road Rage fender-bender (tight 0.14 s speed drop window for exact impact-frame trigger)
        const float peakSpeed = PeakRecentSpeed(now, 0.14);
        const float speedDrop = peakSpeed - horizSpeed;
        if (peakSpeed > 14.0f && speedDrop > 8.5f) {
            if (TryFireBark(player, BARK_CRASH, kEvJasonCrash, now, "crash")) {
                gBark.speedHistCount = 0;
                gBark.speedHistHead  = 0;
            }
        } else if (peakSpeed > 8.0f && speedDrop >= 4.0f && speedDrop <= 8.5f && inVehFor >= 0.9) {
            if (TryFireBark(player, BARK_ROAD_RAGE, kEvJasonRoadRage, now, "road_rage_bump")) {
                gBark.speedHistCount = 0;
                gBark.speedHistHead  = 0;
            }
        }

        // 3. Stunt Jump (high horizontal speed + upward launch / airborne >= 0.45 s -> landing)
        if (!gBark.airborne) {
            if (horizSpeed > 15.0f && gBark.smoothVz > 3.5f) {
                gBark.airborne      = true;
                gBark.airborneStart = now;
                gBark.launchZ       = vPos[2];
                gBark.peakZ         = vPos[2];
                gBark.sawDescent    = false;
            }
        } else {
            const double airTime = now - gBark.airborneStart;
            if (vPos[2] > gBark.peakZ) gBark.peakZ = vPos[2];
            if (gBark.smoothVz < -1.5f) gBark.sawDescent = true;

            if (airTime > 6.0) {
                gBark.airborne = false;
            } else if (airTime >= 0.45) {
                const bool groundNear = HasGroundNear(vPos, curVeh, player);
                const bool landed = (gBark.sawDescent && fabsf(gBark.smoothVz) < 1.2f) ||
                                    (groundNear && gBark.smoothVz > -2.0f && gBark.smoothVz < 1.5f);
                if (landed) {
                    const float climb = gBark.peakZ - gBark.launchZ;
                    gBark.airborne = false;
                    if (climb >= 0.75f || gBark.sawDescent) {
                        TryFireBark(player, BARK_STUNT_JUMP, kEvJasonStuntJump, now, "stunt_jump");
                    }
                }
            }
        }

        // 5b. Road Rage horn hold ('H' held >= 0.20 s with another vehicle or pedestrian nearby)
        if (IsGameWindowForeground() && ((GetAsyncKeyState('H') & 0x8000) != 0)) {
            if (gBark.hornDownSince <= 0.0) {
                gBark.hornDownSince    = now;
                gBark.hornFiredForHold = false;
            } else if (!gBark.hornFiredForHold && (now - gBark.hornDownSince) >= 0.20 &&
                       (gBark.nearbyTrafficForHorn || gBark.nearbyPedForHorn)) {
                gBark.hornFiredForHold = true;
                const uint32_t ev = (gBark.nearbyPedForHorn && !gBark.nearbyTrafficForHorn)
                    ? kEvJasonInsult
                    : kEvJasonRoadRage;
                TryFireBark(player, BARK_ROAD_RAGE, ev, now, "road_rage_horn");
            }
        } else {
            gBark.hornDownSince    = 0.0;
            gBark.hornFiredForHold = false;
        }
    }
}
