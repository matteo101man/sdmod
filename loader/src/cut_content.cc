// Cut Content Restoration mod for Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// Restores:
//   1. Real retail English(US).pck external-source Wwise voice playback + subtitles
//   2. All 15 Cut Hitman Contracts (JOB_HITMAN_OBJECTIVE_001..015, replayable)
//   3. All 10 Cut VIP Delivery Jobs (JOB_VIPDELIVERY_OBJECTIVE_001..020) + Limo Ambush
//   4. Restored Girlfriend Dates & Hangouts (Sandra, Amanda, Tiffany, Ilyana, Not Ping)
//   5. Bonus Cut Jobs (Black Pearl Harvest, Bus Driver, Repo Fong)
//   6. Cut Weapons Armory (12 weapons) & Cut Vehicles Garage (9 vehicles incl. Hearse01)
//   7. Ambient Restored Voice Lines & Native Scaleform Mod Manager page
//
// All engine RVAs are verified GOG CL492282 (matching engine.hh, npcspawn.cc, audio.cc,
// vehweapon.cc, expanded_movesets.cc, and sdhdship.exe disassembly). Steam RVAs are left 0.
#include "cut_content.hh"
#include "content.hh"
#include "engine.hh"
#include "log.hh"
#include "modmenu.hh"
#include "npcspawn.hh"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s);       // content.cc (case-sensitive CRC32)
    int ActivatePhysics(void* simObject); // tcguard.cc
    bool PauseMenuOpen();                 // fastboot.cc

    namespace
    {
        constexpr float kPi = 3.14159265f;

        // ---- Verified GOG CL492282 Engine Functions ----
        constexpr Func kOrmInstance    = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
        constexpr Func kPreLoad        = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
        constexpr Func kIsLoaded       = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
        constexpr Func kRelease        = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
        constexpr Func kSpawnPrio      = { "SpawnInfoInterface::SpawnObject(name,set,prio)", 0, 0x5B7460, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
        constexpr Func kPsmInstance    = { "PedSpawnManager::Instance", 0, 0x40C600, "48 8B 05 09 00 FD 01 C3" };
        constexpr Func kAquire         = { "PedSpawnManager::AquireOwnership", 0, 0x407E90, "40 56 57 41 56 48 83 EC 50 48 C7 44 24 20" };
        constexpr Func kSuspend        = { "PedSpawnManager::SetSuspendOption", 0, 0x416D20, "40 53 48 83 EC 20 41 8B D8 4C 8B CA 48 85" };
        constexpr Func kChangeStatus   = { "PedSpawnManager::ChangeStatus", 0, 0x4084F0, "48 83 EC 28 4D 8B D8 4C 8B C9 4D 85 C0 0F" };
        constexpr Func kFactionInst    = { "FactionInterface::Instance", 0, 0x359350, "E9 6B 24 15 00" };
        constexpr Func kSetFaction     = { "FactionInterface::SetFaction", 0, 0x3861C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24" };
        constexpr Func kGetComp        = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33" };
        constexpr Func kGetCompHK      = { "SimObjectGame::GetComponentOfTypeHK", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
        constexpr Func kSetMotionType  = { "RigidBody::SetMotionType", 0, 0xB15A0, "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF" };
        constexpr Func kEquip          = { "InventoryComponent::Equip", 0, 0x5271F0, "45 33 C9 45 33 C0 E9 05 00 00 00" };
        constexpr Func kSetObjective   = { "AIEntityComponent::SetObjective", 0, 0x3851A0, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC" };
        constexpr Func kTsSetTarget    = { "TargetingSystemBase::SetTarget", 0, 0x54EF80, nullptr };
        constexpr Func kSetDesiredTgt  = { "AI::SetDesiredTarget", 0, 0x385F50, "4C 8B 89 E8 01 00 00 4D 85 C9 74 4B 48 63" };
        constexpr Func kFindSimObj     = { "SimObjectManager::Find", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
        constexpr Func kDeleteSO       = { "SimObject::QueueDelete", 0, 0x190550, "48 8B D1 48 8D 0D 46 BE 1C 02 E9" };
        constexpr Func kForceEnter     = { "VehicleUtil::ForceEnterVehicle", 0, 0x686500, "48 8B C4 44 88 48 20 55 56 57 41 54 41 55 41 56" };
        constexpr Func kSeatDetach     = { "SeatDetach Immediate", 0, 0x678340, "40 57 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE" };
        // Functions that may already be hooked by earlier sdmod modules (audio.cc / npcspawn.cc):
        constexpr Func kPostEvent      = { "AK::SoundEngine::PostEvent", 0, 0xA42700, nullptr };
        constexpr Func kCreateAndPlay  = { "AudioEntity::CreateAndPlayEvent", 0, 0x143F20, nullptr };
        constexpr Func kAddActorBlip   = { "Attach actor minimap blip", 0, 0x522640, nullptr };

        // ---- Verified GOG CL492282 Native Scaleform HUD, Subtitles, Hints, GPS, Blips & Cash ----
        constexpr Func kQMalloc            = { "qMalloc", 0, 0x187C90, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48" };
        constexpr Func kObjFlasherShow     = { "UIHKObjectiveFlasherWidget::Show", 0, 0x60D320, "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B D1" };
        constexpr Func kObjFlasherClear    = { "UIHKObjectiveFlasherWidget::Clear", 0, 0x5D5390, "8B 05 4E BC E5 01 B9 03 00 00 00 A9 FB FF FF FF" };
        constexpr Func kSubMsgCtor         = { "UISubtitleMessage::ctor", 0, 0x3E05D0, "48 89 4C 24 08 41 56 48 83 EC 30 48 C7 44 24 20" };
        constexpr Func kTextOverlayQueue   = { "UIHKTextOverlay::QueueMessage", 0, 0x5FEF70, "48 8B C4 41 56 48 81 EC A0 00 00 00 48 C7 40 88" };
        constexpr Func kTextOverlayStop    = { "UIHKTextOverlay::StopAllSubtitles", 0, 0x612670, "40 53 48 83 EC 20 48 8B 1D BB E6 E1 01 48 85 DB" };
        constexpr Func kHintTextShow       = { "UIHKHintText::show", 0, 0x63B160, "40 55 56 57 48 83 EC 60 48 C7 44 24 20 FE FF FF" };
        constexpr Func kHintTextHide       = { "UIHKHintText::hide", 0, 0x62FD90, "80 B9 85 00 00 00 01 C6 41 0C 00 C6 41 68 00 C6" };
        constexpr Func kGpsSetLineColor    = { "UITiledMapWidget::SetGPSLineColor", 0, 0x0CA760, "F3 0F 10 01 0F 2E 05 15 16 F7 01 F3 0F 11 05 95" };
        constexpr Func kGpsSetActive       = { "UITiledMapGPS::SetActive", 0, 0x0CA390, "38 51 07 88 51 07 0F 95 C0 08 41 05 C3 CC CC CC" };
        constexpr Func kGpsSetVisible      = { "UITiledMapGPS::SetVisible", 0, 0x0CB830, "38 51 08 88 51 08 0F 95 C0 08 41 05 C3 CC CC CC" };
        constexpr Func kGpsSetDest         = { "UITiledMapGPS::SetDestination", 0, 0x0CA650, "40 53 48 83 EC 20 F3 0F 10 49 30 F3 0F 10 41 34" };
        constexpr Func kGpsInitialize      = { "UITiledMapGPS::Initialize", 0, 0x0C5AC0, "33 C0 C7 41 05 01 01 00 01 C7 41 09 00 01 00 00" };
        constexpr Func kBlipGetIcon        = { "UIMapBlipManager::GetIcon", 0, 0x0C0AA0, "85 D2 75 03 33 C0 C3 48 83 C1 08 E9 50 E5 0A 00" };
        constexpr Func kBlipCreateIcon     = { "UIMapBlipManager::CreateIcon", 0, 0x0BE980, nullptr };
        constexpr Func kBlipRemoveIcon     = { "UIMapBlipManager::RemoveIcon", 0, 0x0C7100, "85 D2 74 43 57 48 83 EC 20 48 8B F9 48 83 C1 08" };
        constexpr Func kBlipSetPos         = { "UIMapBlip::SetPosition", 0, 0x0CB310, "F3 0F 10 51 44 F3 0F 10 41 48 F3 0F 10 1A F3 0F" };
        constexpr Func kBlipSetCaption     = { "UIMapBlip::SetCaption", 0, 0x0CB850, "48 89 74 24 10 57 48 83 EC 20 48 8B F9 48 8B 49" };
        constexpr Func kBlipSetIsObjective = { "UIMapBlip::SetIsObjective", 0, 0x0CAB90, "38 51 69 88 51 69 0F 95 C0 08 41 2D C3 CC CC CC" };
        constexpr Func kStatTrackerInst    = { "GameStatTracker::Instance", 0, 0x4AB7C0, "40 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 8B" };
        constexpr Func kStatTrackerGet     = { "GameStatTracker::GetStat", 0, 0x4A6710, "48 8B 81 10 18 00 00 48 63 D2 8B 84 90 CC 02 00" };
        constexpr Func kStatTrackerSet     = { "GameStatTracker::SetStat", 0, 0x4BD460, "48 83 EC 38 48 C7 44 24 20 FE FF FF FF F6 81 48" };

        // ---- Verified GOG CL492282 Engine Globals & Component UIDs ----
        constexpr uint32_t kSimObjectManager      = 0x235C3A0;
        constexpr uint32_t kTiDoInstance          = 0x2175ED0;
        constexpr uint32_t kExtSpeechEventRva     = 0x242E98C; // Default external speech event (0x5A8F9D)
        constexpr uint32_t kExtSpeechCookieRva    = 0x242EA44; // External source cookie (0x5A8FE4)
        constexpr uint32_t kObjFlasherVisibleRva  = 0x2430FC5; // UIHKObjectiveFlasherWidget::mVisible
        constexpr uint32_t kGlobalOverlayRva      = 0x2430D38; // UIHKScreenGlobalOverlay::mInstance
        constexpr uint32_t kTextOverlayOffset     = 0x90;      // UIHKScreenGlobalOverlay::TextOverlay
        constexpr uint32_t kHintTextInstanceRva   = 0x2430C40; // UIHKHintText::mInstance
        constexpr uint32_t kMapGpsInstanceRva     = 0x24310A0; // UITiledMapGPS::mInstance
        constexpr uint32_t kMapBlipManagerRva     = 0x2430CD8; // UIMapBlipManager::mInstance
        constexpr uint32_t kCutWaypointBlipUid    = 0x53444343u; // "SDCC" objective waypoint blip UID
        constexpr int      kGameStatMoney         = 0x3E;      // GameStat::Money
        constexpr int      kSubTypeSubtitle       = 0;         // UISubtitleMessage::TYPE_SUBTITLE_TEXT
        constexpr int      kSubTypeMissionDone    = 2;         // UISubtitleMessage::TYPE_MISSION_COMPLETE
        constexpr uint32_t kUidRigidBody          = 0x2081658;
        constexpr uint32_t kUidInventory          = 0x2086F74;
        constexpr uint32_t kUidAIEntity           = 0x206C02C;
        constexpr uint32_t kUidAttackTarget       = 0x206D0E4;
        constexpr uint32_t kUidTargeting          = 0x2087160;
        constexpr uint32_t kCharacterOccupantType = 0x96000001u;
        constexpr uint32_t kActorEntityOff        = 0x40;
        constexpr uint32_t kAIHostilityEnabled    = 0x3A1;
        constexpr uint32_t kAIRange0              = 0x1030;
        constexpr uint32_t kAIRange1              = 0x1034;
        constexpr uint32_t kTargetFocus           = 0x16u;
        constexpr uint32_t kTargetAIObjective     = 0x1Du;
        constexpr uint32_t kTargetVehicle         = 28u;
        constexpr uint32_t kTargetAttacking       = 0x26u;
        constexpr int      kObjectiveAttackTarget = 1;
        constexpr int      kSeatDriver            = 4;
        constexpr int      kSeatPassenger         = 5;
        constexpr uint32_t kPhoneRingEventId      = 3453892191u; // fnv1("play_phone_ring")
        constexpr uint32_t kCodecIdVorbis         = 4u;          // Verified at 0x2C2E70
        constexpr int      kLoadTimeoutFrames     = 450;

        struct qVector3 { float x, y, z; };
        struct qColour  { float r, g, b, a; };

        // Exact Wwise 2012 x64 AkExternalSourceInfo layout (verified against 0x14A680)
        struct AkExternalSourceInfo
        {
            uint32_t       iExternalSrcCookie; // +0x00: *reinterpret_cast<uint32_t*>(Base() + 0x242EA44)
            uint32_t       idCodec;            // +0x04: 4 (Vorbis)
            const wchar_t* szFile;             // +0x08: nullptr
            void*          pInMemory;          // +0x10: nullptr
            uint32_t       uiMemorySize;       // +0x18: 0
            uint32_t       idFile;             // +0x1C: FNV1_32(lowercase(line_key))
        };
        static_assert(sizeof(AkExternalSourceInfo) == 0x20, "AkExternalSourceInfo layout");

        struct EngineApi
        {
            void*(__fastcall* ormInstance)() = nullptr;
            void(__fastcall* preload)(void*, void*) = nullptr;
            bool(__fastcall* isLoaded)(void*, void*) = nullptr;
            void(__fastcall* release)(void*, void*) = nullptr;
            void*(__fastcall* findPropSet)(const qSymbol&) = nullptr;
            void*(__fastcall* spawnXform)(const qSymbol&, void*, const qMatrix44&, int, void*, void*) = nullptr;
            void*(__fastcall* spawnPrio)(const qSymbol&, void*, int, void*, void*, void*) = nullptr;
            void*(__fastcall* psmInstance)() = nullptr;
            bool(__fastcall* aquire)(void*, bool, bool, int) = nullptr;
            bool(__fastcall* suspend)(void*, void*, uint32_t) = nullptr;
            bool(__fastcall* changeStatus)(void*, uint32_t, void*, const char*, int) = nullptr;
            void*(__fastcall* factionInst)() = nullptr;
            void(__fastcall* setFaction)(void*, void*, const qSymbol*) = nullptr;
            uint8_t*(__fastcall* getComp)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompHK)(void*, uint32_t) = nullptr;
            void(__fastcall* setMotion)(uint8_t*, uint32_t) = nullptr;
            bool(__fastcall* equip)(void*, void*) = nullptr;
            void(__fastcall* setObjective)(void*, int, const char*) = nullptr;
            void(__fastcall* tsSetTarget)(void*, uint32_t, void*) = nullptr;
            void(__fastcall* setDesiredTgt)(void*, uint32_t, void*) = nullptr;
            void*(__fastcall* findSimObj)(void*, uint32_t) = nullptr;
            void(__fastcall* deleteSO)(void*) = nullptr;
            void(__fastcall* forceEnter)(void*, void*, int, bool, bool, bool) = nullptr;
            void(__fastcall* seatDetach)(void*) = nullptr;
            uint32_t(__fastcall* postEvent)(uint32_t, uint64_t, uint32_t, void*, void*, uint32_t, void*, uint32_t) = nullptr;
            bool(__fastcall* createAndPlay)(void*, uint32_t, const void*, uint32_t, void*) = nullptr;
            void(__fastcall* addBlip)(void*, const char*, bool, float, const char*) = nullptr;
            // Native Scaleform HUD, Subtitles, Hints, GPS, Blips & Cash Rewards
            void*(__fastcall* qMalloc)(size_t, const char*, uint64_t) = nullptr;
            void(__fastcall* objShow)(const char*, const char*, bool) = nullptr;
            void(__fastcall* objClear)() = nullptr;
            void*(__fastcall* subMsgCtor)(void*, int, const char*, const char*) = nullptr;
            uint32_t(__fastcall* queueMessage)(void*, void*) = nullptr;
            void(__fastcall* stopSubtitles)(bool) = nullptr;
            void(__fastcall* hintShow)(void*, const char*, float, bool, float) = nullptr;
            void(__fastcall* hintHide)(void*) = nullptr;
            void(__fastcall* gpsSetLineColor)(const qColour*) = nullptr;
            void(__fastcall* gpsSetActive)(void*, bool) = nullptr;
            void(__fastcall* gpsSetVisible)(void*, bool) = nullptr;
            void(__fastcall* gpsSetDest)(void*, const qVector3*, bool) = nullptr;
            void(__fastcall* gpsInitialize)(void*) = nullptr;
            void*(__fastcall* blipGetIcon)(void*, uint32_t) = nullptr;
            void*(__fastcall* blipCreateIcon)(void*, uint32_t, const char*, float, float) = nullptr;
            void(__fastcall* blipRemoveIcon)(void*, uint32_t) = nullptr;
            void(__fastcall* blipSetPos)(void*, const qVector3*) = nullptr;
            void(__fastcall* blipSetCaption)(void*, const char*) = nullptr;
            void(__fastcall* blipSetIsObjective)(void*, bool) = nullptr;
            void*(__fastcall* statInstance)() = nullptr;
            int(__fastcall* statGet)(void*, int) = nullptr;
            void(__fastcall* statSet)(void*, int, int) = nullptr;
            bool resolved = false;
            bool ok = false;
        };
        static EngineApi E;

        // ---- Persistent Configuration ([cut_content] in sdmod\mods\cut_content\mod.ini) ----
        struct Config
        {
            bool enabled       = true;
            int  hitmanIdx     = 0; // 0..14
            int  vipIdx        = 0; // 0..9
            bool limoAmbush    = true;
            int  dateIdx       = 0; // 0..4
            bool dateBanter    = true;
            int  bonusIdx      = 0; // 0..2
            int  weaponIdx     = 0; // 0..11
            int  vehicleIdx    = 0; // 0..8
            bool ambientVoices = true;
            bool debugLog      = false;
        };
        static Config gCfg;
        static char gIniPath[MAX_PATH]{};
        static bool gInstalled = false;

        // ---- Data Tables ----
        struct Vec3 { float x, y, z; };

        struct VoiceLine
        {
            const char* key;      // Verified against English(US).pck FNV-1 table
            const char* speaker;  // Display speaker prefix
            const char* text;     // Authentic fallback subtitle
            bool        byWei;    // true = play on Wei, false = play on partner/phone
        };

        struct HitmanContractDef
        {
            const char* objective;
            const char* location;
            Vec3        pos;
            int         count;
            const char* weapon;      // nullptr = melee brawlers
            const char* altWeapon;   // optional second weapon for variety
            const char* vehicleSet;  // optional parked/ambush vehicle
            int         vehicleCount;
            int         rewardHK;
        };

        static constexpr HitmanContractDef kHitmanContracts[15] = {
            { "Take out the alley thugs", "North Point Night Market Alley", { 1146.6f, -114.4f, 17.6f },
              5, nullptr, nullptr, nullptr, 0, 5000 },
            { "Take out the parking spot thugs", "Golden Koi Lot", { 1016.4f, -291.3f, 23.7f },
              5, nullptr, nullptr, "object-physical-vehicle-625MHCGTS01", 1, 6000 },
            { "Take out the dock thugs", "Kennedy Town Docks", { -1247.5f, 496.9f, 2.9f },
              6, "object-physical-weapon-melee-cleaver", "object-physical-weapon-melee-crowbar", nullptr, 0, 6500 },
            { "Take out the park thugs", "North Point South Park", { 1009.6f, -786.2f, 12.1f },
              6, nullptr, nullptr, nullptr, 0, 6500 },
            { "Take out the pack of thugs", "Central Street Plaza", { -35.3f, 978.1f, 16.1f },
              8, nullptr, nullptr, nullptr, 0, 8000 },
            { "Take out the pistol thugs", "North Point Slum Docks", { 1398.6f, -777.3f, 0.5f },
              6, "object-physical-weapon-firearm-pistol-9mm", nullptr, nullptr, 0, 9000 },
            { "Take out the armed thugs", "Top Glamour Warehouse", { 1415.1f, -515.9f, 9.9f },
              7, "object-physical-weapon-firearm-smg-45cal", "object-physical-weapon-firearm-shotgun-pump", nullptr, 0, 11000 },
            { "Take out the night market thugs", "Night Market North", { 1088.9f, -154.9f, 16.1f },
              6, nullptr, nullptr, nullptr, 0, 7000 },
            { "Take out the basketball court thugs", "North Point Courts", { 966.0f, -357.3f, 20.2f },
              6, nullptr, nullptr, nullptr, 0, 7000 },
            { "Take out the loading bay thugs", "Industrial Loading Bay", { 1756.1f, -356.9f, 22.0f },
              7, "object-physical-weapon-firearm-pistol-45cal", "object-physical-weapon-firearm-smg-45cal", "object-physical-vehicle-MovitThug", 1, 12000 },
            { "Take out the store thugs", "Kennedy Town Upper Shopping", { -756.4f, 607.5f, 23.7f },
              6, "object-physical-weapon-firearm-pistol-9mm", "object-physical-weapon-melee-crowbar", nullptr, 0, 9500 },
            { "Take out overpass thugs", "Aberdeen Overpass", { 1176.6f, -660.2f, 0.0f },
              6, "object-physical-weapon-firearm-pistol-9mm", "object-physical-weapon-firearm-smg-45cal", nullptr, 0, 10000 },
            { "Take out the thugs at the bus depot", "North Point Bus Depot", { 1479.5f, 408.5f, 0.1f },
              8, "object-physical-weapon-firearm-pistol-45cal", "object-physical-weapon-melee-cleaver", "object-physical-vehicle-CommonMinibus", 1, 13000 },
            { "Take out thugs dealing drugs", "Aberdeen Fishery", { -605.0f, -264.9f, 4.2f },
              6, "object-physical-weapon-firearm-pistol-45cal", nullptr, nullptr, 0, 11500 },
            { "Take out highway thugs", "Coastal Highway", { -861.7f, 308.1f, 14.0f },
              6, "object-physical-weapon-firearm-smg-45cal", "object-physical-weapon-firearm-shotgun-pump", "object-physical-vehicle-625MHCGTS01", 2, 15000 },
        };

        struct VipRouteDef
        {
            const char* name;
            const char* pickupLabel;
            Vec3        pickup;
            const char* dropoffLabel;
            Vec3        dropoff;
            int         rewardHK;
        };

        static constexpr VipRouteDef kVipRoutes[10] = {
            { "01: Park -> Clinic", "North Point Park", { 1009.6f, -786.2f, 12.1f },
              "Clinic", { -37.1f, -337.7f, 22.5f }, 6000 },
            { "02: Upper St -> Clothing Store", "Upper Street", { -586.0f, 536.6f, 31.8f },
              "Clothing Store", { -756.4f, 607.5f, 23.7f }, 5500 },
            { "03: High Crest -> Sing Wing Shipyard", "High Crest Ad", { 436.2f, 609.1f, 27.0f },
              "Across from Sing Wing Shipyard", { -1247.5f, 496.9f, 2.9f }, 9500 },
            { "04: Construction -> PC Ping", "Construction Site", { 791.3f, 1026.7f, 7.8f },
              "PC Ping", { 1071.2f, -138.8f, 18.1f }, 7500 },
            { "05: Chop Shop Alley -> Parking Spot", "Alley near Chop Shop", { 1159.4f, -633.2f, 17.7f },
              "Golden Koi Parking Spot", { 1016.4f, -291.3f, 23.7f }, 5000 },
            { "06: Mrs. Chu's -> Diesel Store", "Mrs. Chu's Restaurant", { 907.4f, -220.4f, 23.6f },
              "Diesel Store", { -35.3f, 978.1f, 16.1f }, 8000 },
            { "07: Night Market -> Club Bam Bam", "Night Market", { 1091.9f, -19.1f, 12.2f },
              "Club Bam Bam", { 866.6f, 45.3f, 24.9f }, 5500 },
            { "08: Docks -> Basketball Courts", "North Point Docks", { 1398.6f, -777.3f, 0.5f },
              "Basketball Courts", { 966.0f, -357.3f, 20.2f }, 6500 },
            { "09: Double Planters -> Top Glamour", "Double Planters", { 618.7f, 1514.0f, 24.1f },
              "Top Glamour Warehouse", { 1415.1f, -515.9f, 9.9f }, 9000 },
            { "10: Police Station -> Mrs. Chu's", "Police Station", { 1367.8f, -78.0f, 14.0f },
              "Mrs. Chu's Restaurant", { 907.4f, -220.4f, 23.6f }, 6000 },
        };

        struct ArmoryItem
        {
            const char* label;
            const char* propSet;
        };

        static constexpr ArmoryItem kCutWeapons[12] = {
            { "Fire Extinguisher",       "object-physical-weapon-firearm-fireextinguisher-fireextinguisher" },
            { "Game Guitar (Hero)",      "object-physical-weapon-melee-GameGuitar001" },
            { "Golden .45cal SMG",       "object-physical-weapon-firearm-smg-45cal_gold" },
            { "Hunting Shotgun",         "object-physical-weapon-firearm-shotgun-hunter" },
            { "Multi-Grenade Launcher",  "object-physical-weapon-firearm-rifle-DLC_MGL" },
            { "Picket Sign",             "object-physical-weapon-melee-PicketSign001" },
            { "Shuga! Energy Drink Can", "object-physical-weapon-melee-PopCan_ShugaA" },
            { "Golden Cleaver",          "object-physical-weapon-melee-cleaver_Gold" },
            { "Stun Baton",              "object-physical-weapon-melee-ElectroWeapon001" },
            { "Hand Grinder",            "object-physical-weapon-melee-HandGrinder001" },
            { "Tai Chi Sword",           "object-physical-weapon-melee-SwordTaiChi001" },
            { "Telescoping Baton",       "object-physical-weapon-melee-TelescopingBaton001" },
        };

        static constexpr ArmoryItem kCutVehicles[9] = {
            { "Hearse01 (Restored)",     "object-physical-vehicle-Hearse01" },
            { "Executive Limo (Limo01)", "object-physical-vehicle-Limo01" },
            { "Wedding Limousine",       "object-physical-vehicle-Limo_Wedding01" },
            { "Lowin (Armored Panzer)",  "object-physical-vehicle-Lowin" },
            { "Sonny's Bismarck",        "object-physical-vehicle-Bismarck_Sonny01" },
            { "Ace's Drifter GT",        "object-physical-vehicle-DrifterGT_Ace01" },
            { "SWAT RidgeSport",         "object-physical-vehicle-RidgeSportSWAT01" },
            { "CS750R Superbike",        "object-physical-vehicle-CS750R" },
            { "Common Minibus",          "object-physical-vehicle-CommonMinibus" },
        };

        // ---- 100% Verified Retail English(US).pck Voice Line Tables ----
        static constexpr VoiceLine kRolandIntro[] = {
            { "rolandho.j_dc.501.a", "Roland Ho", "Wei, I've got a job that needs handling quietly.", false },
            { "wei.j_dc.506.a",      "Wei",       "Tell me where they are. I'm on it.", true },
            { "rolandho.j_dc.502.a", "Roland Ho", "Take care of the problem and I'll wire your cut.", false },
            { "rolandho.j_dc.503.a", "Roland Ho", "Don't leave anyone standing.", false },
            { "rolandho.j_dc.504.a", "Roland Ho", "These guys owe us — make an example of them.", false },
            { "wei.j_dc.507.a",      "Wei",       "Consider it done.", true },
        };

        static constexpr VoiceLine kRolandComplete[] = {
            { "rolandho.j_dc.505.a", "Roland Ho", "Clean work, Wei. Money's already in your account.", false },
            { "rolandho.j_dc.509.a", "Roland Ho", "Good job. Call me when you want another contract.", false },
            { "rolandho.j_dc.510.a", "Roland Ho", "That sends the right message. Here's your pay.", false },
            { "wei.j_dc.508.a",      "Wei",       "Pleasure doing business, Roland.", true },
        };

        static constexpr VoiceLine kTranIntro[] = {
            { "tran.j_td.010.a", "Tran", "Wei! I've got a VIP pickup waiting. Don't keep them waiting.", false },
            { "wei.j_td.001.a",  "Wei",  "Got it, Tran. Heading to the pickup point now.", true },
            { "tran.j_td.011.a", "Tran", "Need a clean ride across town — keep the heat off them.", false },
            { "wei.j_td.002.a",  "Wei",  "I'll get them there in one piece.", true },
            { "tran.j_td.012.a", "Tran", "Easy money, Wei. Pick them up and drop them at the spot.", false },
            { "wei.j_td.003.a",  "Wei",  "On my way.", true },
        };

        static constexpr VoiceLine kTranComplete[] = {
            { "tran.j_td.013.a", "Tran", "Nice driving, Wei. Client's happy — here's your cut.", false },
            { "tran.j_td.014.a", "Tran", "Smooth drop-off. Call me anytime for more work.", false },
            { "tran.j_td.015.a", "Tran", "You've got a real touch behind the wheel, Wei.", false },
            { "wei.j_td.004.a",  "Wei",  "Anytime, Tran.", true },
        };

        static constexpr VoiceLine kSandraIntro[] = {
            { "wei.d_ss.001.a",    "Wei",    "Hey Sandra, ready to get out of here?", true },
            { "sandra.d_ss.002.a", "Sandra", "Wei! I was hoping you'd show up. Let's go for a drive!", false },
        };

        static constexpr VoiceLine kSandraBanter[] = {
            { "sandra.d_ss.004.a", "Sandra", "You know how to show a girl a good time in Hong Kong.", false },
            { "wei.d_ss.003.a",    "Wei",    "Stick with me, the night's just getting started.", true },
            { "sandra.d_ss.006.a", "Sandra", "I love cruising through Central when the neon comes on.", false },
            { "wei.d_ss.005.a",    "Wei",    "Wait till you see where I'm taking you.", true },
            { "sandra.d_ss.008.a", "Sandra", "Don't scratch the paint, Wei — or do you always drive like this?", false },
            { "wei.d_ss.007.a",    "Wei",    "Relax, I've got everything under control.", true },
            { "sandra.d_ss.010.a", "Sandra", "We should check out the jewelry shop in Central.", false },
            { "sandra.d_ss.012.a", "Sandra", "You're full of surprises, Wei Shen.", false },
            { "wei.d_ss.017.a",    "Wei",    "I try to keep things interesting.", true },
            { "sandra.d_ss.014.a", "Sandra", "Whoa, watch the turns! You're crazy!", false },
            { "sandra.d_ss.016.a", "Sandra", "That was way too close!", false },
            { "sandra.d_ss.018.a", "Sandra", "Not bad, Wei. Not bad at all.", false },
        };

        static constexpr VoiceLine kSandraCrash[] = {
            { "sandra.d_ss.020.a", "Sandra", "Hey! Watch where you're going!", false },
            { "sandra.d_ss.022.a", "Sandra", "Are you trying to get us killed?!", false },
            { "sandra.d_ss.024.a", "Sandra", "Easy on the bumper, Wei!", false },
        };

        static constexpr VoiceLine kSandraOutro[] = {
            { "wei.d_ss.039.a",    "Wei",    "Made it back in one piece. Had a great time, Sandra.", true },
            { "sandra.d_ss.160.a", "Sandra", "Tonight was unforgettable, Wei. Call me soon.", false },
        };

        static constexpr VoiceLine kAmandaIntro[] = {
            { "amanda.d_am.002.a", "Amanda", "Hey Wei! Thanks for coming with me today.", false },
            { "wei.d_am.017.a",    "Wei",    "Always happy to show you around Hong Kong, Amanda.", true },
        };

        static constexpr VoiceLine kAmandaBanter[] = {
            { "amanda.d_am.004.a",             "Amanda", "I heard there's an amazing boutique in Central.", false },
            { "wei.d_am.019.a",                "Wei",    "I know the exact place. Let's head over.", true },
            { "amanda.d_am.006.a",             "Amanda", "Hong Kong has so much energy — I love it here.", false },
            { "wei.d_am.024.a",                "Wei",    "You've only seen half of it so far.", true },
            { "amanda.d_am.008.a",             "Amanda", "You're a pretty good tour guide, you know that?", false },
            { "wei.d_am.034.a",                "Wei",    "Just making sure you get the full experience.", true },
            { "amanda.d_am.011.a",             "Amanda", "Wait until you see the dress I've been eyeing.", false },
            { "amanda.d_am.013.a",             "Amanda", "This city looks incredible from the road.", false },
        };

        static constexpr VoiceLine kAmandaCrash[] = {
            { "amanda.passenger_reaction.001.a", "Amanda", "Whoa! Careful!", false },
            { "amanda.passenger_reaction.001.b", "Amanda", "Watch out, Wei!", false },
            { "amanda.passenger_reaction.001.c", "Amanda", "Easy! Take it slow!", false },
            { "amanda.passenger_reaction.001.d", "Amanda", "Hey, eyes on the road!", false },
            { "amanda.passenger_reaction.001.e", "Amanda", "You're going to give me a heart attack!", false },
            { "amanda.passenger_reaction.001.f", "Amanda", "Slow down a little!", false },
        };

        static constexpr VoiceLine kAmandaShop[] = {
            { "claire.d_am.064.a", "Shopkeeper", "Welcome! Are you looking for something special today?", false },
            { "wei.d_am.096.a",    "Wei",        "Get the dress, Amanda. It's on me.", true },
            { "amanda.d_am.097.a", "Amanda",     "Wei, you're the sweetest! Thank you!", false },
        };

        static constexpr VoiceLine kAmandaOutro[] = {
            { "amanda.d_am.297.a", "Amanda", "I had such a wonderful time, Wei. Let's do this again!", false },
            { "wei.d_am.190.a",    "Wei",    "Count on it, Amanda. See you soon.", true },
        };

        static constexpr VoiceLine kTiffanyIntro[] = {
            { "wei.f_ts.001.a",     "Wei",     "Tiffany — what's got you worked up?", true },
            { "tiffany.f_ts.002.a", "Tiffany", "Someone bought the last C.LIMAK designer purse right before I got here!", false },
            { "tiffany.f_ts.004.a", "Tiffany", "Track down the buyers in Central and get that purse for me, Wei!", false },
        };

        static constexpr VoiceLine kTiffanyMid[] = {
            { "wei.f_ts.003.a",     "Wei",     "Excuse me — did you just pick up a C.LIMAK bag?", true },
            { "wei.f_ts.005.a",     "Wei",     "Name your price, I really need that purse.", true },
            { "wei.f_ts.008.a",     "Wei",     "Found it! Better bring this straight back to Tiffany.", true },
        };

        static constexpr VoiceLine kTiffanyOutro[] = {
            { "tiffany.f_ts.116.a", "Tiffany", "Oh my god, you actually got it! You're amazing, Wei!", false },
            { "wei.f_ts.115.a",     "Wei",     "Anything for you, Tiffany.", true },
        };

        static constexpr VoiceLine kIlyanaIntro[] = {
            { "wei.d_i.001.a",    "Wei",    "Ready for a run across Hong Kong, Ilyana?", true },
            { "ilyana.d_i.002.a", "Ilyana", "Always ready, Wei. Let's see if you can keep up!", false },
        };

        static constexpr VoiceLine kIlyanaBanter[] = {
            { "ilyana.d_i.004.a", "Ilyana", "This city never slows down, does it?", false },
            { "wei.d_i.003.a",    "Wei",    "Not if you know where to look.", true },
            { "ilyana.d_i.006.a", "Ilyana", "Push it faster, Wei! Let's feel the wind!", false },
            { "wei.d_i.005.a",    "Wei",    "Hold on tight.", true },
            { "ilyana.d_i.008.a", "Ilyana", "I knew hanging out with you wouldn't be boring.", false },
            { "wei.d_i.007.a",    "Wei",    "Never a dull moment.", true },
        };

        static constexpr VoiceLine kIlyanaOutro[] = {
            { "ilyana.d_i.147.a", "Ilyana", "That was exhilarating, Wei. Call me next time!", false },
            { "wei.d_i.107.a",    "Wei",    "You got it, Ilyana.", true },
        };

        static constexpr VoiceLine kNotPingIntro[] = {
            { "notping.d_np.511.a", "Not Ping", "Wei! Finally got a break from the shop. Ready to hang out?", false },
            { "wei.d_np.514.a",     "Wei",      "Hop in, Not Ping. Let's grab something in Central.", true },
        };

        static constexpr VoiceLine kNotPingBanter[] = {
            { "notping.d_np.512.a", "Not Ping", "I've been working on a new hack all week — needed the fresh air.", false },
            { "wei.d_np.516.a",     "Wei",      "You spend too much time behind those monitors.", true },
            { "notping.d_np.513.a", "Not Ping", "Hey, someone has to keep North Point wired up!", false },
            { "wei.d_np.517.a",     "Wei",      "Fair enough. Let's check out Central.", true },
            { "notping.d_np.526.a", "Not Ping", "Whoa, nice ride, Wei!", false },
            { "wei.d_np.532.a",     "Wei",      "Only the best for my favorite hacker.", true },
        };

        static constexpr VoiceLine kNotPingOutro[] = {
            { "notping.d_np.902.a", "Not Ping", "Thanks for taking me out, Wei! Text me later!", false },
            { "wei.d_np.675.a",     "Wei",      "Will do, Not Ping.", true },
        };

        static constexpr const char* kCombatIntimidateKeys[24] = {
            "wei.combat_intimidate.001.a", "wei.combat_intimidate.001.b", "wei.combat_intimidate.001.c",
            "wei.combat_intimidate.001.d", "wei.combat_intimidate.001.e", "wei.combat_intimidate.001.f",
            "wei.combat_intimidate.001.g", "wei.combat_intimidate.001.h", "wei.combat_intimidate.001.i",
            "wei.combat_intimidate.001.j", "wei.combat_intimidate.001.k", "wei.combat_intimidate.001.l",
            "wei.combat_intimidate.001.m", "wei.combat_intimidate.001.n", "wei.combat_intimidate.001.o",
            "wei.combat_intimidate.001.p", "wei.combat_intimidate.001.q", "wei.combat_intimidate.001.r",
            "wei.combat_intimidate.001.s", "wei.combat_intimidate.001.t", "wei.combat_intimidate.001.u",
            "wei.combat_intimidate.001.v", "wei.combat_intimidate.001.w", "wei.combat_intimidate.001.x",
        };

        static constexpr const char* kGreetGirlfriendKeys[11] = {
            "wei.greet_girlfriend.001.a", "wei.greet_girlfriend.001.b", "wei.greet_girlfriend.001.c",
            "wei.greet_girlfriend.001.d", "wei.greet_girlfriend.001.e", "wei.greet_girlfriend.001.f",
            "wei.greet_girlfriend.001.g", "wei.greet_girlfriend.001.h", "wei.greet_girlfriend.001.i",
            "wei.greet_girlfriend.001.j", "wei.greet_girlfriend.001.k",
        };

        static constexpr const char* kInspectKeys[23] = {
            "wei.inspect_casual.001.a", "wei.inspect_casual.001.b", "wei.inspect_casual.001.c",
            "wei.inspect_casual.001.d", "wei.inspect_casual.001.e", "wei.inspect_casual.001.f",
            "wei.inspect_rich.001.a",   "wei.inspect_rich.001.b",   "wei.inspect_rich.001.c",
            "wei.inspect_rich.001.d",   "wei.inspect_rich.001.e",
            "wei.inspect_gangster.001.a", "wei.inspect_gangster.001.b", "wei.inspect_gangster.001.c",
            "wei.inspect_gangster.001.d", "wei.inspect_gangster.001.e", "wei.inspect_gangster.001.f",
            "wei.inspect_ladykiller.001.a", "wei.inspect_ladykiller.001.b", "wei.inspect_ladykiller.001.c",
            "wei.inspect_dismiss.001.a", "wei.inspect_dismiss.001.b", "wei.inspect_dismiss.001.c",
        };

        // ---- Utility Helpers ----
        template<class T> T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        uint32_t Fnv1Lower(const char* s)
        {
            uint32_t h = 2166136261u;
            for (; s && *s; ++s) {
                h *= 16777619u;
                h ^= static_cast<uint8_t>(std::tolower(static_cast<unsigned char>(*s)));
            }
            return h;
        }

        static uint64_t gRng = 0x51A7F3C29E3779B9ull;
        uint32_t NextRand()
        {
            uint64_t x = gRng;
            x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
            gRng = x;
            return static_cast<uint32_t>((x * 0x2545F4914F6CDD1Dull) >> 32);
        }

        void* ResolveMaybeHooked(const Func& f)
        {
            if (void* p = Resolve(f)) return p;
            if (DetectBuild() == Build::GogCL492282 && f.gog) {
                uint8_t* raw = reinterpret_cast<uint8_t*>(Base() + f.gog);
                if (raw[0] == 0xE9 || raw[0] == 0xEB || (raw[0] == 0xFF && raw[1] == 0x25))
                    return raw;
            }
            return nullptr;
        }

        bool ResolveApi()
        {
            if (E.resolved) return E.ok;
            E.resolved      = true;
            E.ormInstance   = reinterpret_cast<decltype(E.ormInstance)>(Resolve(kOrmInstance));
            E.preload       = reinterpret_cast<decltype(E.preload)>(Resolve(kPreLoad));
            E.isLoaded      = reinterpret_cast<decltype(E.isLoaded)>(Resolve(kIsLoaded));
            E.release       = reinterpret_cast<decltype(E.release)>(Resolve(kRelease));
            E.findPropSet   = reinterpret_cast<decltype(E.findPropSet)>(Resolve(FindPropertySet));
            E.spawnXform    = reinterpret_cast<decltype(E.spawnXform)>(Resolve(SpawnObjectSetXform));
            E.spawnPrio     = reinterpret_cast<decltype(E.spawnPrio)>(Resolve(kSpawnPrio));
            E.psmInstance   = reinterpret_cast<decltype(E.psmInstance)>(Resolve(kPsmInstance));
            E.aquire        = reinterpret_cast<decltype(E.aquire)>(Resolve(kAquire));
            E.suspend       = reinterpret_cast<decltype(E.suspend)>(Resolve(kSuspend));
            E.changeStatus  = reinterpret_cast<decltype(E.changeStatus)>(Resolve(kChangeStatus));
            E.factionInst   = reinterpret_cast<decltype(E.factionInst)>(Resolve(kFactionInst));
            E.setFaction    = reinterpret_cast<decltype(E.setFaction)>(Resolve(kSetFaction));
            E.getComp       = reinterpret_cast<decltype(E.getComp)>(Resolve(kGetComp));
            E.getCompHK     = reinterpret_cast<decltype(E.getCompHK)>(Resolve(kGetCompHK));
            E.setMotion     = reinterpret_cast<decltype(E.setMotion)>(Resolve(kSetMotionType));
            E.equip         = reinterpret_cast<decltype(E.equip)>(Resolve(kEquip));
            E.setObjective  = reinterpret_cast<decltype(E.setObjective)>(Resolve(kSetObjective));
            E.tsSetTarget   = reinterpret_cast<decltype(E.tsSetTarget)>(ResolveMaybeHooked(kTsSetTarget));
            E.setDesiredTgt = reinterpret_cast<decltype(E.setDesiredTgt)>(Resolve(kSetDesiredTgt));
            E.findSimObj    = reinterpret_cast<decltype(E.findSimObj)>(Resolve(kFindSimObj));
            E.deleteSO      = reinterpret_cast<decltype(E.deleteSO)>(Resolve(kDeleteSO));
            E.forceEnter    = reinterpret_cast<decltype(E.forceEnter)>(Resolve(kForceEnter));
            E.seatDetach    = reinterpret_cast<decltype(E.seatDetach)>(Resolve(kSeatDetach));
            E.postEvent     = reinterpret_cast<decltype(E.postEvent)>(ResolveMaybeHooked(kPostEvent));
            E.createAndPlay = reinterpret_cast<decltype(E.createAndPlay)>(ResolveMaybeHooked(kCreateAndPlay));
            E.addBlip       = reinterpret_cast<decltype(E.addBlip)>(ResolveMaybeHooked(kAddActorBlip));
            // Native Scaleform HUD, Subtitles, Hints, GPS, Blips & Cash Rewards
            E.qMalloc            = reinterpret_cast<decltype(E.qMalloc)>(Resolve(kQMalloc));
            E.objShow            = reinterpret_cast<decltype(E.objShow)>(Resolve(kObjFlasherShow));
            E.objClear           = reinterpret_cast<decltype(E.objClear)>(Resolve(kObjFlasherClear));
            E.subMsgCtor         = reinterpret_cast<decltype(E.subMsgCtor)>(Resolve(kSubMsgCtor));
            E.queueMessage       = reinterpret_cast<decltype(E.queueMessage)>(Resolve(kTextOverlayQueue));
            E.stopSubtitles      = reinterpret_cast<decltype(E.stopSubtitles)>(Resolve(kTextOverlayStop));
            E.hintShow           = reinterpret_cast<decltype(E.hintShow)>(Resolve(kHintTextShow));
            E.hintHide           = reinterpret_cast<decltype(E.hintHide)>(Resolve(kHintTextHide));
            E.gpsSetLineColor    = reinterpret_cast<decltype(E.gpsSetLineColor)>(Resolve(kGpsSetLineColor));
            E.gpsSetActive       = reinterpret_cast<decltype(E.gpsSetActive)>(Resolve(kGpsSetActive));
            E.gpsSetVisible      = reinterpret_cast<decltype(E.gpsSetVisible)>(Resolve(kGpsSetVisible));
            E.gpsSetDest         = reinterpret_cast<decltype(E.gpsSetDest)>(Resolve(kGpsSetDest));
            E.gpsInitialize      = reinterpret_cast<decltype(E.gpsInitialize)>(Resolve(kGpsInitialize));
            E.blipGetIcon        = reinterpret_cast<decltype(E.blipGetIcon)>(Resolve(kBlipGetIcon));
            E.blipCreateIcon     = reinterpret_cast<decltype(E.blipCreateIcon)>(Resolve(kBlipCreateIcon));
            E.blipRemoveIcon     = reinterpret_cast<decltype(E.blipRemoveIcon)>(Resolve(kBlipRemoveIcon));
            E.blipSetPos         = reinterpret_cast<decltype(E.blipSetPos)>(Resolve(kBlipSetPos));
            E.blipSetCaption     = reinterpret_cast<decltype(E.blipSetCaption)>(Resolve(kBlipSetCaption));
            E.blipSetIsObjective = reinterpret_cast<decltype(E.blipSetIsObjective)>(Resolve(kBlipSetIsObjective));
            E.statInstance       = reinterpret_cast<decltype(E.statInstance)>(Resolve(kStatTrackerInst));
            E.statGet            = reinterpret_cast<decltype(E.statGet)>(Resolve(kStatTrackerGet));
            E.statSet            = reinterpret_cast<decltype(E.statSet)>(Resolve(kStatTrackerSet));
            E.ok = (E.ormInstance && E.preload && E.isLoaded && E.release &&
                    E.findPropSet && E.spawnXform && E.findSimObj);
            Log("cut_content: API resolved ok=%d postEvent=%d forceEnter=%d obj=%d sub=%d hint=%d gps=%d cash=%d",
                E.ok ? 1 : 0, E.postEvent ? 1 : 0, E.forceEnter ? 1 : 0,
                (E.objShow && E.objClear) ? 1 : 0,
                (E.qMalloc && E.subMsgCtor && E.queueMessage) ? 1 : 0,
                (E.hintShow && E.hintHide) ? 1 : 0,
                (E.gpsSetDest && E.gpsInitialize) ? 1 : 0,
                (E.statInstance && E.statGet && E.statSet) ? 1 : 0);
            return E.ok;
        }

        void* LocalPlayer()
        {
            return *reinterpret_cast<void**>(Base() + kLocalPlayer);
        }

        void* FindSimObj(uint32_t uid)
        {
            if (!uid || !E.findSimObj) return nullptr;
            return E.findSimObj(reinterpret_cast<void*>(Base() + kSimObjectManager), uid);
        }

        uint8_t* GetCompByUidRva(void* so, uint32_t uidRva)
        {
            if (!so || !E.getComp) return nullptr;
            const uint32_t type = *reinterpret_cast<const uint32_t*>(Base() + uidRva);
            if (!type || type == 0xFFFFFFFFu) return nullptr;
            const uint16_t f = Rd<uint16_t>(so, 0x4C);
            if ((f & 0xF000u) && E.getCompHK) return E.getCompHK(so, type);
            return E.getComp(so, type);
        }

        bool GetWorldMatrix(void* so, qMatrix44& out)
        {
            if (!so) return false;
            auto* tn = Rd<uint8_t*>(so, kSimObjectTransform);
            if (!tn) return false;
            out = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            return true;
        }

        qMatrix44 MakeTransform(Vec3 pos, float yawRad)
        {
            qMatrix44 m{};
            const float c = cosf(yawRad), s = sinf(yawRad);
            m.m[0][0] = c;  m.m[0][1] = s;  m.m[0][2] = 0.f; m.m[0][3] = 0.f;
            m.m[1][0] = -s; m.m[1][1] = c;  m.m[1][2] = 0.f; m.m[1][3] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f; m.m[2][3] = 0.f;
            m.m[3][0] = pos.x; m.m[3][1] = pos.y; m.m[3][2] = pos.z; m.m[3][3] = 1.f;
            return m;
        }

        float Dist2D(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.y - b.y); }

        void* TargetOf(void* so, uint32_t type)
        {
            if (!so) return nullptr;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            uint8_t* comp = nullptr;
            if (flags & 0xC000u) {
                uint8_t* arr = Rd<uint8_t*>(so, 0x68);
                if (arr) comp = Rd<uint8_t*>(arr, 0x140);
            } else {
                comp = GetCompByUidRva(so, kUidTargeting);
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

        void* OccupiedVehicle(void* so)
        {
            if (!so) return nullptr;
            const uint16_t f = Rd<uint16_t>(so, 0x4C);
            uint8_t* occ = nullptr;
            if (f & 0x4000u) {
                uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
                occ = tbl ? Rd<uint8_t*>(tbl, 0x2C0) : nullptr;
            } else if (E.getComp) {
                auto get = ((f & 0xF000u) && E.getCompHK) ? E.getCompHK : E.getComp;
                occ = get(so, kCharacterOccupantType);
            }
            if (occ) {
                if (void* v = Rd<void*>(occ, 0x78)) return v;
            }
            return TargetOf(so, kTargetVehicle);
        }

        uint64_t ActorAudioEntity(void* so)
        {
            if (!so) return 0;
            uint8_t* o = static_cast<uint8_t*>(so);
            const uint32_t n = Rd<uint32_t>(o, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(o, 0x68);
            if (!tbl || n <= 40) return 0;
            uint8_t* comp = Rd<uint8_t*>(tbl, 40u * 0x10u);
            if (!comp) return 0;
            const uint32_t t = Rd<uint32_t>(comp, 0x18);
            if ((t & 0xFE000000u) != 0xD2000000u || !(t & 1u)) return 0;
            return reinterpret_cast<uint64_t>(comp + kActorEntityOff);
        }

        // ---- 100% Native Sleeping Dogs Scaleform HUD, Subtitles, Hints, GPS, Blips & Cash ----
        void NativeShowObjective(const char* caption, const char* objectiveType)
        {
            if (DetectBuild() != Build::GogCL492282 || !E.objShow || !caption || !*caption) return;
            *reinterpret_cast<bool*>(Base() + kObjFlasherVisibleRva) = true;
            E.objShow(caption, (objectiveType && *objectiveType) ? objectiveType : "$COMMON_OBJECTIVE", false);
        }

        void NativeClearObjective()
        {
            if (DetectBuild() != Build::GogCL492282 || !E.objClear) return;
            E.objClear();
        }

        void NativeQueueOverlayMessage(int type, const char* text, float lifetimeSec)
        {
            if (DetectBuild() != Build::GogCL492282 || !E.qMalloc || !E.subMsgCtor || !E.queueMessage) return;
            if (!text || !*text) return;
            const uintptr_t overlay = *reinterpret_cast<const uintptr_t*>(Base() + kGlobalOverlayRva);
            if (!overlay) return;
            void* textOverlay = reinterpret_cast<void*>(overlay + kTextOverlayOffset);
            void* msg = E.qMalloc(0xD0, "UISubtitleMessage", 0);
            if (!msg) return;
            E.subMsgCtor(msg, type, text, nullptr);
            *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(msg) + 0x18) = lifetimeSec;
            E.queueMessage(textOverlay, msg);
        }

        void NativeShowSubtitle(const char* text, float lifetimeSec = 4.5f)
        {
            NativeQueueOverlayMessage(kSubTypeSubtitle, text, lifetimeSec);
        }

        void NativeShowMissionComplete(const char* text, float lifetimeSec = 5.0f)
        {
            NativeQueueOverlayMessage(kSubTypeMissionDone, text, lifetimeSec);
        }

        void NativeStopSubtitles(bool fadeOut = true)
        {
            if (DetectBuild() != Build::GogCL492282 || !E.stopSubtitles) return;
            E.stopSubtitles(fadeOut);
        }

        void NativeShowHint(const char* text, float displayTime = 3.5f)
        {
            if (DetectBuild() != Build::GogCL492282 || !E.hintShow || !text || !*text) return;
            void* ht = *reinterpret_cast<void**>(Base() + kHintTextInstanceRva);
            if (!ht) return;
            E.hintShow(ht, text, displayTime, false, 0.f);
        }

        void NativeHideHint()
        {
            if (DetectBuild() != Build::GogCL492282 || !E.hintHide) return;
            void* ht = *reinterpret_cast<void**>(Base() + kHintTextInstanceRva);
            if (!ht) return;
            E.hintHide(ht);
        }

        void NativeClearWaypointBlip()
        {
            if (DetectBuild() != Build::GogCL492282 || !E.blipRemoveIcon) return;
            void* mgr = *reinterpret_cast<void**>(Base() + kMapBlipManagerRva);
            if (mgr) E.blipRemoveIcon(mgr, kCutWaypointBlipUid);
        }

        void NativeSetWaypointBlip(Vec3 pos, const char* symbol, const char* caption)
        {
            NativeClearWaypointBlip();
            if (DetectBuild() != Build::GogCL492282 || !E.blipCreateIcon) return;
            void* mgr = *reinterpret_cast<void**>(Base() + kMapBlipManagerRva);
            if (!mgr) return;
            const char* sym = (symbol && *symbol) ? symbol : "mission_objective";
            void* blip = E.blipCreateIcon(mgr, kCutWaypointBlipUid, sym, pos.x, pos.y);
            if (!blip) return;
            const qVector3 v{ pos.x, pos.y, pos.z };
            if (E.blipSetPos) E.blipSetPos(blip, &v);
            if (E.blipSetIsObjective) E.blipSetIsObjective(blip, true);
            if (caption && *caption && E.blipSetCaption) E.blipSetCaption(blip, caption);
        }

        void NativeSetGPSDestination(Vec3 dest, const char* blipSymbol = "mission_objective", const char* blipCaption = nullptr)
        {
            NativeSetWaypointBlip(dest, blipSymbol, blipCaption);
            if (DetectBuild() != Build::GogCL492282) return;
            void* gps = *reinterpret_cast<void**>(Base() + kMapGpsInstanceRva);
            if (!gps) return;
            if (E.gpsSetLineColor) {
                const qColour yellow{ 1.0f, 0.85f, 0.0f, 1.0f };
                E.gpsSetLineColor(&yellow);
            }
            if (E.gpsSetActive)  E.gpsSetActive(gps, true);
            if (E.gpsSetVisible) E.gpsSetVisible(gps, true);
            if (E.gpsSetDest) {
                const qVector3 v{ dest.x, dest.y, dest.z };
                E.gpsSetDest(gps, &v, false);
            }
        }

        void NativeClearGPS()
        {
            NativeClearWaypointBlip();
            if (DetectBuild() != Build::GogCL492282 || !E.gpsInitialize) return;
            void* gps = *reinterpret_cast<void**>(Base() + kMapGpsInstanceRva);
            if (gps) E.gpsInitialize(gps);
        }

        void NativeMarkActorBlipObjective(void* so, bool isObj)
        {
            if (!so || DetectBuild() != Build::GogCL492282 || !E.blipGetIcon || !E.blipSetIsObjective) return;
            void* mgr = *reinterpret_cast<void**>(Base() + kMapBlipManagerRva);
            if (!mgr) return;
            const uint32_t uid = Rd<uint32_t>(so, 0x48);
            if (!uid) return;
            if (void* blip = E.blipGetIcon(mgr, uid)) {
                E.blipSetIsObjective(blip, isObj);
            }
        }

        void NativeRemoveBlipByUid(uint32_t uid)
        {
            if (!uid || DetectBuild() != Build::GogCL492282 || !E.blipRemoveIcon) return;
            void* mgr = *reinterpret_cast<void**>(Base() + kMapBlipManagerRva);
            if (mgr) E.blipRemoveIcon(mgr, uid);
        }

        void NativeAwardCash(int rewardHK)
        {
            if (rewardHK <= 0 || DetectBuild() != Build::GogCL492282) return;
            if (!E.statInstance || !E.statGet || !E.statSet) return;
            void* st = E.statInstance();
            if (!st) return;
            const int cur = E.statGet(st, kGameStatMoney);
            E.statSet(st, kGameStatMoney, cur + rewardHK);
        }

        // ---- Subtitle & Retail English(US).pck Voice Engine ----
        struct QueuedLine
        {
            const char* key = nullptr;
            std::string subtitle;
            uint32_t    speakerUid = 0;
            bool        byWei = true;
            ULONGLONG   playAt = 0;
        };

        static std::deque<QueuedLine> gVoiceQueue;

        void PostPhoneRing()
        {
            if (E.createAndPlay) {
                void* tido = *reinterpret_cast<void**>(Base() + kTiDoInstance);
                if (tido && E.createAndPlay(tido, kPhoneRingEventId, nullptr, 0, nullptr))
                    return;
            }
            if (E.postEvent) {
                uint64_t ent = ActorAudioEntity(LocalPlayer());
                if (ent) E.postEvent(kPhoneRingEventId, ent, 0, nullptr, nullptr, 0, nullptr, 0);
            }
        }

        bool PlayCutVoiceNow(const char* key, uint32_t speakerUid, bool byWei, const char* subtitleText)
        {
            if (!key || !*key) return false;
            bool posted = false;
            if (E.postEvent && DetectBuild() == Build::GogCL492282) {
                const uint32_t speechEv = *reinterpret_cast<const uint32_t*>(Base() + kExtSpeechEventRva);
                const uint32_t cookieId = *reinterpret_cast<const uint32_t*>(Base() + kExtSpeechCookieRva);
                void* speaker = (!byWei && speakerUid) ? FindSimObj(speakerUid) : nullptr;
                uint64_t ent = speaker ? ActorAudioEntity(speaker) : 0;
                if (!ent) ent = ActorAudioEntity(LocalPlayer());
                if (speechEv && cookieId && ent) {
                    AkExternalSourceInfo ext{};
                    ext.iExternalSrcCookie = cookieId;
                    ext.idCodec            = kCodecIdVorbis;
                    ext.idFile             = Fnv1Lower(key);
                    const uint32_t pid = E.postEvent(speechEv, ent, 0, nullptr, nullptr, 1, &ext, 0);
                    posted = (pid != 0);
                    if (gCfg.debugLog) {
                        Log("cut_content: voice '%s' id=%08X ev=%08X cookie=%08X -> playingId=%u",
                            key, ext.idFile, speechEv, cookieId, pid);
                    }
                }
            }
            if (subtitleText && *subtitleText) {
                NativeShowSubtitle(subtitleText, 4.5f);
            }
            return posted;
        }

        void QueueVoice(const VoiceLine& vl, uint32_t partnerUid, ULONGLONG delayMs)
        {
            const ULONGLONG now = GetTickCount64();
            ULONGLONG when = now + delayMs;
            if (!gVoiceQueue.empty() && when < gVoiceQueue.back().playAt + 3600)
                when = gVoiceQueue.back().playAt + 3600;
            char sub[160];
            sprintf_s(sub, "%s: %s", vl.speaker, vl.text);
            gVoiceQueue.push_back({ vl.key, sub, vl.byWei ? 0u : partnerUid, vl.byWei, when });
        }

        // ---- Async ORM Spawn Pipeline ----
        enum class SpawnKind
        {
            HostileNpc,
            FriendlyNpc,
            Vehicle,
            WeaponDrop,
            Prop,
        };

        struct PendingSpawn
        {
            SpawnKind   kind = SpawnKind::Prop;
            std::string propSetName;
            std::string weaponName;
            std::string faction;
            std::string tag;
            void*       propSet = nullptr;
            void*       weaponSet = nullptr;
            qMatrix44   xf{};
            int         frames = 0;
            bool        equipPlayer = false;
            bool        attachBlip = false;
            bool        isObjectiveBlip = false;
            const char* blipSymbol = "enemy_small";
            uint32_t    seatVehicleUid = 0;
            int         seatIndex = kSeatPassenger;
        };

        static std::vector<PendingSpawn> gPendingSpawns;
        static unsigned gSpawnSerial = 1;

        // Spawn callback registry (populated per active mission)
        struct SpawnedEntity
        {
            uint32_t    uid = 0;
            SpawnKind   kind = SpawnKind::Prop;
            std::string tag;
        };
        static std::vector<SpawnedEntity> gMissionEntities;

        bool QueueEntitySpawn(PendingSpawn req)
        {
            if (!E.ok) return false;
            void* orm = E.ormInstance();
            if (!orm) return false;
            void* ps = E.findPropSet(qSymbol{ Hash32(req.propSetName.c_str()) });
            if (!ps) {
                Log("cut_content: PropertySet not found: %s", req.propSetName.c_str());
                return false;
            }
            req.propSet = ps;
            E.preload(orm, ps);
            if (!req.weaponName.empty()) {
                req.weaponSet = E.findPropSet(qSymbol{ Hash32(req.weaponName.c_str()) });
                if (req.weaponSet) E.preload(orm, req.weaponSet);
            }
            gPendingSpawns.push_back(std::move(req));
            return true;
        }

        void EquipWeaponOnActor(void* actor, const std::string& weaponName, void* weaponSet)
        {
            if (!actor || !E.spawnPrio || !E.equip) return;
            void* ws = weaponSet ? weaponSet : E.findPropSet(qSymbol{ Hash32(weaponName.c_str()) });
            if (!ws) return;
            char wname[64];
            sprintf_s(wname, "sdmod_cc_wep_%u", gSpawnSerial++);
            void* wso = E.spawnPrio(qSymbol{ Hash32(wname) }, ws, 0, nullptr, nullptr, actor);
            if (!wso) return;
            if (uint8_t* rb = GetCompByUidRva(wso, kUidRigidBody)) {
                if (E.setMotion) E.setMotion(rb, 0x100);
            }
            if (uint8_t* inv = GetCompByUidRva(actor, kUidInventory)) {
                E.equip(inv, wso);
            }
        }

        void ConfigureNpc(void* so, const PendingSpawn& req)
        {
            if (E.aquire && E.psmInstance && E.suspend && E.changeStatus) {
                E.aquire(so, false, true, -1);
                if (void* psm = E.psmInstance()) {
                    E.suspend(psm, so, 1 /* NoSuspend */);
                    uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
                    if (tn && (tn[0x20] & 3) != 1)
                        E.changeStatus(psm, 1 /* Active */, so, "cut_content.cc", __LINE__);
                }
            }
            if (E.factionInst && E.setFaction && !req.faction.empty()) {
                if (void* fi = E.factionInst()) {
                    qSymbol fsym{ Hash32(req.faction.c_str()) };
                    E.setFaction(fi, so, &fsym);
                }
            }
            if (!req.weaponName.empty()) {
                EquipWeaponOnActor(so, req.weaponName, req.weaponSet);
            }
            if (uint8_t* ai = GetCompByUidRva(so, kUidAIEntity)) {
                if (req.kind == SpawnKind::HostileNpc) {
                    ai[kAIHostilityEnabled] = 1;
                    *reinterpret_cast<float*>(ai + kAIRange0) = 1000.f;
                    *reinterpret_cast<float*>(ai + kAIRange1) = 1000.f;
                    if (void* player = LocalPlayer()) {
                        if (E.setObjective) E.setObjective(ai, kObjectiveAttackTarget, "cut_content");
                        if (uint8_t* ts = GetCompByUidRva(so, kUidTargeting); ts && E.tsSetTarget) {
                            E.tsSetTarget(ts, kTargetAIObjective, player);
                            E.tsSetTarget(ts, kTargetFocus, player);
                        }
                        if (uint8_t* atk = GetCompByUidRva(so, kUidAttackTarget); atk && E.setDesiredTgt) {
                            E.setDesiredTgt(atk, kTargetFocus, player);
                        }
                    }
                } else {
                    ai[kAIHostilityEnabled] = 0;
                }
            }
            if (req.seatVehicleUid && E.forceEnter) {
                if (void* veh = FindSimObj(req.seatVehicleUid)) {
                    E.forceEnter(so, veh, req.seatIndex, false, true, false);
                }
            }
        }

        void ClearPendingAndEntities(bool deleteProps)
        {
            if (void* orm = (E.ormInstance && E.release) ? E.ormInstance() : nullptr) {
                for (auto& p : gPendingSpawns) {
                    if (p.propSet) E.release(orm, p.propSet);
                    if (p.weaponSet) E.release(orm, p.weaponSet);
                }
            }
            gPendingSpawns.clear();

            for (const auto& ent : gMissionEntities) {
                void* so = FindSimObj(ent.uid);
                if (!so) continue;
                if (ent.kind == SpawnKind::FriendlyNpc && E.seatDetach && OccupiedVehicle(so)) {
                    E.seatDetach(so);
                }
                if (deleteProps && ent.kind == SpawnKind::Prop && E.deleteSO) {
                    E.deleteSO(so);
                }
            }
            gMissionEntities.clear();
            gVoiceQueue.clear();
        }

        void ServicePendingSpawns()
        {
            if (gPendingSpawns.empty() || !E.ok) return;
            void* orm = E.ormInstance();
            if (!orm) return;

            for (size_t i = 0; i < gPendingSpawns.size();) {
                PendingSpawn& req = gPendingSpawns[i];
                const bool mainReady = E.isLoaded(orm, req.propSet);
                const bool wepReady  = !req.weaponSet || E.isLoaded(orm, req.weaponSet);
                if (mainReady && wepReady) {
                    PendingSpawn done = std::move(req);
                    gPendingSpawns.erase(gPendingSpawns.begin() + i);

                    char name[64];
                    sprintf_s(name, "sdmod_cc_%u", gSpawnSerial++);
                    const uint32_t uid = Hash32(name);
                    void* so = E.spawnXform(qSymbol{ uid }, done.propSet, done.xf, 0, nullptr, nullptr);
                    E.release(orm, done.propSet);
                    if (done.weaponSet) E.release(orm, done.weaponSet);

                    if (!so) {
                        Log("cut_content: SpawnObject failed for %s", done.propSetName.c_str());
                        continue;
                    }
                    if (done.kind == SpawnKind::Vehicle || done.kind == SpawnKind::WeaponDrop) {
                        ActivatePhysics(so);
                    }
                    if (done.kind == SpawnKind::HostileNpc || done.kind == SpawnKind::FriendlyNpc) {
                        ConfigureNpc(so, done);
                    }
                    if (done.equipPlayer && E.equip) {
                        if (void* player = LocalPlayer()) {
                            if (uint8_t* inv = GetCompByUidRva(player, kUidInventory))
                                E.equip(inv, so);
                        }
                    }
                    if (done.attachBlip && E.addBlip && done.blipSymbol) {
                        E.addBlip(so, done.blipSymbol, false, 0.f, "");
                    }
                    if (!done.tag.empty()) {
                        gMissionEntities.push_back({ uid, done.kind, done.tag });
                    }
                    if (gCfg.debugLog) {
                        Log("cut_content: spawned %s (%s) tag='%s' uid=%08X at %.1f, %.1f, %.1f",
                            name, done.propSetName.c_str(), done.tag.c_str(), uid,
                            done.xf.m[3][0], done.xf.m[3][1], done.xf.m[3][2]);
                    }
                    continue;
                }
                if (++req.frames > kLoadTimeoutFrames) {
                    Log("cut_content: preload timeout for %s", req.propSetName.c_str());
                    E.release(orm, req.propSet);
                    if (req.weaponSet) E.release(orm, req.weaponSet);
                    gPendingSpawns.erase(gPendingSpawns.begin() + i);
                    continue;
                }
                ++i;
            }
        }

        // ---- Mission State Machine ----
        enum class JobType
        {
            None = 0,
            Hitman,
            VipDelivery,
            DateSandra,
            DateAmanda,
            DateTiffany,
            DateIlyana,
            DateNotPing,
            BonusBlackPearl,
            BonusBusDriver,
            BonusRepoFong,
        };

        struct ActiveJob
        {
            JobType     type = JobType::None;
            int         index = 0;
            int         stage = 0; // Per-job state machine stage
            bool        entitiesSpawned = false;
            bool        ambushSpawned = false;
            bool        partnerSeated = false;
            bool        ownerHarmed = false;
            int         subProgress = 0;
            int         subTotal = 0;
            Vec3        waypoint{};
            std::string title;
            std::string objective;
            ULONGLONG   startedAt = 0;
            ULONGLONG   nextBanterAt = 0;
            ULONGLONG   lastCrashAt = 0;
            float       prevSpeed = 0.f;
            Vec3        prevPlayerPos{};
            bool        havePrevPos = false;
            int         banterCursor = 0;
            std::array<bool, 6> nodeDone{};
        };
        static ActiveJob gJob;

        // Pending action triggered from Native Scaleform Mod Manager
        enum class PendingAction
        {
            None = 0,
            LaunchHitman,
            LaunchVip,
            LaunchDate,
            LaunchBonus,
            SpawnWeapon,
            SpawnVehicle,
            AbortJob,
        };
        static std::atomic<int> gPendingAction{ 0 };

        // Native Scaleform HUD Sync State (100% native UI, zero procedural HUD)
        static int         gTotalEarnedHK = 0;
        static std::string gLastNativeObj;
        static Vec3        gLastNativeGps{};
        static bool        gHaveNativeGps = false;

        const char* CompassLabel(const qMatrix44& playerMat, Vec3 target)
        {
            const float dx = target.x - playerMat.m[3][0];
            const float dy = target.y - playerMat.m[3][1];
            const float ang = atan2f(dy, dx);
            const float deg = ang * (180.f / 3.14159265f);
            if (deg >= -22.5f && deg < 22.5f) return "E";
            if (deg >= 22.5f && deg < 67.5f) return "NE";
            if (deg >= 67.5f && deg < 112.5f) return "N";
            if (deg >= 112.5f && deg < 157.5f) return "NW";
            if (deg >= 157.5f || deg < -157.5f) return "W";
            if (deg >= -157.5f && deg < -112.5f) return "SW";
            if (deg >= -112.5f && deg < -67.5f) return "S";
            return "SE";
        }

        void ShowToast(const char* /*title*/, const char* msg, ULONGLONG durMs = 3500)
        {
            if (!msg || !*msg) return;
            const float sec = (std::max)(1.5f, (std::min)(8.0f, static_cast<float>(durMs) / 1000.f));
            NativeShowHint(msg, sec);
        }

        void ResetNativeJobHud()
        {
            gLastNativeObj.clear();
            gHaveNativeGps = false;
            NativeClearGPS();
            NativeClearObjective();
            NativeHideHint();
        }

        void SyncNativeJobHud()
        {
            if (gJob.type == JobType::None) return;
            if (!gJob.objective.empty() && gJob.objective != gLastNativeObj) {
                gLastNativeObj = gJob.objective;
                const char* objType = "$COMMON_MISSION";
                if (gJob.type == JobType::Hitman) objType = "HITMAN CONTRACT";
                else if (gJob.type == JobType::VipDelivery) objType = "VIP DELIVERY";
                else if (gJob.type >= JobType::DateSandra && gJob.type <= JobType::DateNotPing) objType = "DATE";
                else objType = "$COMMON_OBJECTIVE";
                NativeShowObjective(gJob.objective.c_str(), objType);
            }
            const float dx = gJob.waypoint.x - gLastNativeGps.x;
            const float dy = gJob.waypoint.y - gLastNativeGps.y;
            const float dz = gJob.waypoint.z - gLastNativeGps.z;
            if (!gHaveNativeGps || (dx * dx + dy * dy + dz * dz) > 2.0f) {
                gLastNativeGps = gJob.waypoint;
                gHaveNativeGps = true;
                NativeSetGPSDestination(gJob.waypoint, "mission_objective", gJob.title.c_str());
            }
        }

        // ---- Helper Spawners ----
        uint32_t FindFirstEntityByTag(const char* tag)
        {
            for (const auto& e : gMissionEntities) {
                if (e.tag == tag) return e.uid;
            }
            return 0;
        }

        int CountLivingByTag(const char* tag)
        {
            int alive = 0;
            for (const auto& e : gMissionEntities) {
                if (e.tag != tag) continue;
                if (void* so = FindSimObj(e.uid); so && IsLivingSimObject(so)) ++alive;
            }
            return alive;
        }

        int CountPendingByTag(const char* tag)
        {
            int n = 0;
            for (const auto& p : gPendingSpawns) {
                if (p.tag == tag) ++n;
            }
            return n;
        }

        void SpawnVehicleNearPlayer(const char* propSet, const char* tag, float forwardDist = 6.5f)
        {
            qMatrix44 pm{};
            if (!GetWorldMatrix(LocalPlayer(), pm)) return;
            Vec3 pos{
                pm.m[3][0] + pm.m[0][0] * forwardDist,
                pm.m[3][1] + pm.m[0][1] * forwardDist,
                pm.m[3][2] + 0.35f
            };
            const float yaw = atan2f(pm.m[0][1], pm.m[0][0]) + kPi * 0.5f;
            PendingSpawn req{};
            req.kind        = SpawnKind::Vehicle;
            req.propSetName = propSet;
            req.tag         = tag ? tag : "";
            req.xf          = MakeTransform(pos, yaw);
            req.attachBlip  = (tag && *tag);
            req.blipSymbol  = "cop_foot_patrol_symbol";
            QueueEntitySpawn(std::move(req));
        }

        void SpawnCutWeaponNow(int idx)
        {
            if (idx < 0 || idx >= static_cast<int>(_countof(kCutWeapons))) return;
            const auto& item = kCutWeapons[idx];
            if (!E.ok || !E.findPropSet(qSymbol{ Hash32(item.propSet) })) {
                ShowToast("CUT WEAPON ARMORY", "Weapon PropertySet unavailable on this build.");
                return;
            }
            qMatrix44 pm{};
            if (!GetWorldMatrix(LocalPlayer(), pm)) return;
            Vec3 pos{
                pm.m[3][0] + pm.m[0][0] * 2.2f,
                pm.m[3][1] + pm.m[0][1] * 2.2f,
                pm.m[3][2] + 0.9f
            };
            PendingSpawn req{};
            req.kind        = SpawnKind::WeaponDrop;
            req.propSetName = item.propSet;
            req.xf          = MakeTransform(pos, atan2f(pm.m[0][1], pm.m[0][0]));
            req.equipPlayer = true;
            if (QueueEntitySpawn(std::move(req))) {
                char msg[128];
                sprintf_s(msg, "Spawned & equipped: %s", item.label);
                ShowToast("CUT WEAPON ARMORY", msg);
                Log("cut_content: spawned cut weapon %s (%s)", item.label, item.propSet);
            }
        }

        void SpawnCutVehicleNow(int idx)
        {
            if (idx < 0 || idx >= static_cast<int>(_countof(kCutVehicles))) return;
            const auto& item = kCutVehicles[idx];
            if (!E.ok || !E.findPropSet(qSymbol{ Hash32(item.propSet) })) {
                char msg[128];
                sprintf_s(msg, "Vehicle PropertySet missing: %s", item.label);
                ShowToast("CUT VEHICLE GARAGE", msg);
                return;
            }
            SpawnVehicleNearPlayer(item.propSet, nullptr, 6.5f);
            char msg[128];
            sprintf_s(msg, "Delivering %s ahead of Wei...", item.label);
            ShowToast("CUT VEHICLE GARAGE", msg);
            Log("cut_content: spawned cut vehicle %s (%s)", item.label, item.propSet);
        }

        void SaveIni();

        // ---- Job Launchers ----
        void AbortActiveJob(bool showNotice)
        {
            const bool had = (gJob.type != JobType::None);
            ClearPendingAndEntities(true);
            gJob = {};
            ResetNativeJobHud();
            NativeStopSubtitles(true);
            if (showNotice && had) {
                ShowToast("CUT CONTENT RESTORATION", "Active cut job aborted.", 3000);
            }
        }

        void StartHitmanContract(int idx)
        {
            AbortActiveJob(false);
            idx = (std::max)(0, (std::min)(14, idx));
            const auto& c = kHitmanContracts[idx];
            gJob.type      = JobType::Hitman;
            gJob.index     = idx;
            gJob.stage     = 0;
            gJob.waypoint  = c.pos;
            gJob.subTotal  = c.count;
            gJob.startedAt = GetTickCount64();
            char ttl[96];
            sprintf_s(ttl, "HITMAN CONTRACT #%02d - %s", idx + 1, c.location);
            gJob.title     = ttl;
            gJob.objective = c.objective;

            PostPhoneRing();
            QueueVoice(kRolandIntro[idx % _countof(kRolandIntro)], 0, 1200);
            QueueVoice(kRolandIntro[(idx + 1) % _countof(kRolandIntro)], 0, 4800);
            Log("cut_content: started Hitman #%d (%s)", idx + 1, c.objective);
        }

        void StartVipDelivery(int idx)
        {
            AbortActiveJob(false);
            idx = (std::max)(0, (std::min)(9, idx));
            const auto& r = kVipRoutes[idx];
            gJob.type      = JobType::VipDelivery;
            gJob.index     = idx;
            gJob.stage     = 0; // 0=drive to pickup, 1=drive to dropoff
            gJob.waypoint  = r.pickup;
            gJob.startedAt = GetTickCount64();
            char ttl[96], obj[128];
            sprintf_s(ttl, "VIP DELIVERY #%02d", idx + 1);
            sprintf_s(obj, "Pick up the VIP at %s", r.pickupLabel);
            gJob.title     = ttl;
            gJob.objective = obj;

            // If Wei is on foot, deliver a Limo01 nearby!
            if (!OccupiedVehicle(LocalPlayer())) {
                SpawnVehicleNearPlayer("object-physical-vehicle-Limo01", "vip_limo", 7.0f);
            }
            PostPhoneRing();
            QueueVoice(kTranIntro[(idx * 2) % _countof(kTranIntro)], 0, 1100);
            QueueVoice(kTranIntro[(idx * 2 + 1) % _countof(kTranIntro)], 0, 4600);
            Log("cut_content: started VIP Delivery #%d (%s)", idx + 1, r.name);
        }

        void StartCutDate(int idx)
        {
            AbortActiveJob(false);
            idx = (std::max)(0, (std::min)(4, idx));
            gJob.index     = idx;
            gJob.stage     = 0;
            gJob.startedAt = GetTickCount64();
            gJob.nextBanterAt = gJob.startedAt + 14000;
            PostPhoneRing();

            switch (idx) {
            case 0: // Sandra Hangout & Jewelry Shopping Date
                gJob.type      = JobType::DateSandra;
                gJob.waypoint  = { -161.9f, -455.1f, 3.6f };
                gJob.title     = "SANDRA - HANGOUT & SHOPPING DATE";
                gJob.objective = "Pick up Sandra at her meeting spot";
                break;
            case 1: // Amanda Shopping Date (D_A2)
                gJob.type      = JobType::DateAmanda;
                gJob.waypoint  = { 896.9f, -133.1f, 23.6f };
                gJob.title     = "AMANDA - CENTRAL SHOPPING DATE";
                gJob.objective = "Pick up Amanda in North Point";
                break;
            case 2: // Tiffany C.LIMAK Designer Purse Quest (D_T2)
                gJob.type      = JobType::DateTiffany;
                gJob.waypoint  = { -35.3f, 978.1f, 16.1f };
                gJob.title     = "TIFFANY - C.LIMAK PURSE QUEST";
                gJob.objective = "Meet Tiffany at the Central Boutique";
                break;
            case 3: // Ilyana Hangout
                gJob.type      = JobType::DateIlyana;
                gJob.waypoint  = { -580.0f, -290.0f, 4.0f };
                gJob.title     = "ILYANA - FREE-RUN HANGOUT";
                gJob.objective = "Pick up Ilyana at Aberdeen Waterfront";
                break;
            case 4: // Not Ping Hangout
                gJob.type      = JobType::DateNotPing;
                gJob.waypoint  = { 1071.2f, -138.8f, 18.1f };
                gJob.title     = "NOT PING - TECH HANGOUT";
                gJob.objective = "Pick up Not Ping outside PC Ping";
                break;
            }
            Log("cut_content: started Date #%d (%s)", idx + 1, gJob.title.c_str());
        }

        // Bus Driver 5 stops across North Point & Night Market
        static constexpr Vec3 kBusStops[5] = {
            { 1380.0f,  150.0f, 12.0f },
            { 1185.0f,  -40.0f, 14.0f },
            { 1091.9f,  -19.1f, 12.2f },
            {  966.0f, -357.3f, 20.2f },
            { 1159.4f, -633.2f, 17.7f },
        };

        // Black Pearl Harvest 6 offshore buoys around Aberdeen Harbor
        static constexpr Vec3 kPearlBuoys[6] = {
            { -745.0f, -345.0f, 0.2f },
            { -825.0f, -415.0f, 0.2f },
            { -895.0f, -320.0f, 0.2f },
            { -830.0f, -230.0f, 0.2f },
            { -765.0f, -255.0f, 0.2f },
            { -710.0f, -395.0f, 0.2f },
        };

        struct RepoTargetDef
        {
            const char* label;
            const char* vehicleSet;
            Vec3        pos;
        };
        static constexpr RepoTargetDef kRepoTargets[3] = {
            { "CungSau Coupe",   "object-physical-vehicle-CungSau", { 1016.4f, -291.3f, 23.7f } },
            { "CanZi Sedan",     "object-physical-vehicle-CanZi",   {  -35.3f,  978.1f, 16.1f } },
            { "CS750R Superbike","object-physical-vehicle-CS750R",  {  866.6f,   45.3f, 24.9f } },
        };
        static int gRepoCycle = 0;

        void StartBonusJob(int idx)
        {
            AbortActiveJob(false);
            idx = (std::max)(0, (std::min)(2, idx));
            gJob.index     = idx;
            gJob.stage     = 0;
            gJob.startedAt = GetTickCount64();
            PostPhoneRing();

            if (idx == 0) {
                gJob.type      = JobType::BonusBlackPearl;
                gJob.waypoint  = { -673.4f, -306.2f, 2.3f };
                gJob.subTotal  = 6;
                gJob.title     = "BLACK PEARL HARVEST (J_BPH)";
                gJob.objective = "Head to Aberdeen Harbor and board the RedSiren boat";
                QueueVoice(kTranIntro[0], 0, 1200);
            } else if (idx == 1) {
                gJob.type      = JobType::BonusBusDriver;
                gJob.waypoint  = { 1479.5f, 408.5f, 0.1f };
                gJob.subTotal  = 5;
                gJob.title     = "BUS DRIVER ROUTE (J_BD)";
                gJob.objective = "Board the CommonMinibus at North Point Bus Depot";
                QueueVoice(kTranIntro[2], 0, 1200);
            } else {
                const auto& repo = kRepoTargets[gRepoCycle % 3];
                gJob.type      = JobType::BonusRepoFong;
                gJob.index     = gRepoCycle % 3;
                gJob.waypoint  = repo.pos;
                gJob.title     = "REPO FONG (JOB_REPO)";
                char obj[128];
                sprintf_s(obj, "Locate and repossess the %s (spare the owner!)", repo.label);
                gJob.objective = obj;
                QueueVoice(kTranIntro[4], 0, 1200);
            }
            Log("cut_content: started Bonus Job #%d (%s)", idx + 1, gJob.title.c_str());
        }

        // ---- Mission Updaters ----
        void CompleteJob(const char* banner, int rewardHK, bool advanceHitman, bool advanceVip)
        {
            gTotalEarnedHK += rewardHK;
            char msg[128];
            sprintf_s(msg, "%s (+HK$%d)", banner, rewardHK);
            Log("cut_content: %s (Total: HK$%d)", msg, gTotalEarnedHK);

            ClearPendingAndEntities(true);
            gJob = {};
            ResetNativeJobHud();
            NativeShowMissionComplete(msg, 5.0f);
            NativeAwardCash(rewardHK);

            if (advanceHitman) {
                gCfg.hitmanIdx = (gCfg.hitmanIdx + 1) % 15;
                SaveIni();
            }
            if (advanceVip) {
                gCfg.vipIdx = (gCfg.vipIdx + 1) % 10;
                SaveIni();
            }
        }

        void SpawnHitmanGroup(const HitmanContractDef& c)
        {
            static constexpr const char* kThugSets[4] = {
                "object-physical-character-Thug_18k_brawler",
                "object-physical-character-Thug_18k_striker",
                "object-physical-character-Thug_18k_grap",
                "object-physical-character-Thug_18k_brawler_pistol",
            };
            for (int i = 0; i < c.count; ++i) {
                const float angle = (2.f * kPi * static_cast<float>(i)) / static_cast<float>(c.count);
                const float radius = 2.8f + static_cast<float>(i % 3) * 1.4f;
                Vec3 p{ c.pos.x + cosf(angle) * radius, c.pos.y + sinf(angle) * radius, c.pos.z + 0.25f };
                PendingSpawn req{};
                req.kind        = SpawnKind::HostileNpc;
                req.propSetName = kThugSets[i % 4];
                if (c.weapon) {
                    req.weaponName = (c.altWeapon && (i & 1)) ? c.altWeapon : c.weapon;
                }
                req.faction     = "TRIAD_18K";
                req.tag         = "hitman_target";
                req.xf          = MakeTransform(p, angle + kPi);
                req.attachBlip  = true;
                req.blipSymbol  = "enemy_small";
                QueueEntitySpawn(std::move(req));
            }
            if (c.vehicleSet && c.vehicleCount > 0) {
                for (int v = 0; v < c.vehicleCount; ++v) {
                    Vec3 vp{ c.pos.x + (v == 0 ? 6.5f : -6.5f), c.pos.y + 4.0f, c.pos.z + 0.35f };
                    PendingSpawn vreq{};
                    vreq.kind        = SpawnKind::Vehicle;
                    vreq.propSetName = c.vehicleSet;
                    vreq.tag         = "hitman_veh";
                    vreq.xf          = MakeTransform(vp, v * 0.7f);
                    QueueEntitySpawn(std::move(vreq));
                }
            }
        }

        void UpdateHitman(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            const auto& c = kHitmanContracts[gJob.index];
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, c.pos);

            if (!gJob.entitiesSpawned && dist <= 110.f) {
                gJob.entitiesSpawned = true;
                SpawnHitmanGroup(c);
            }
            if (!gJob.entitiesSpawned) {
                sprintf_s(statusOut, "Distance: %.0fm %s  |  Reward: HK$%d",
                    dist, CompassLabel(playerMat, c.pos), c.rewardHK);
                return;
            }
            const int pending = CountPendingByTag("hitman_target");
            const int alive   = CountLivingByTag("hitman_target") + pending;
            if (pending == 0 && alive == 0) {
                QueueVoice(kRolandComplete[gJob.index % _countof(kRolandComplete)], 0, 500);
                CompleteJob("Hitman Contract Complete!", c.rewardHK, true, false);
                return;
            }
            sprintf_s(statusOut, "Targets Remaining: %d / %d  |  %.0fm %s",
                alive, c.count, dist, CompassLabel(playerMat, c.pos));
        }

        void UpdateVipDelivery(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            const auto& r = kVipRoutes[gJob.index];
            void* player = LocalPlayer();
            void* playerVeh = OccupiedVehicle(player);
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, gJob.waypoint);

            if (gJob.stage == 0) {
                // Approach pickup & spawn VIP
                if (!gJob.entitiesSpawned && dist <= 95.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn vip{};
                    vip.kind        = SpawnKind::FriendlyNpc;
                    vip.propSetName = "object-physical-character-Sprinkles-GenericCharacters-BusinessMan";
                    vip.faction     = "INNOCENT";
                    vip.tag         = "vip_client";
                    vip.xf          = MakeTransform({ r.pickup.x, r.pickup.y, r.pickup.z + 0.25f }, 0.f);
                    vip.attachBlip  = true;
                    vip.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(vip));
                }
                if (gJob.entitiesSpawned && dist <= 16.f) {
                    const uint32_t vipUid = FindFirstEntityByTag("vip_client");
                    void* vipActor = FindSimObj(vipUid);
                    if (vipActor && !IsLivingSimObject(vipActor)) {
                        ShowToast("VIP DELIVERY FAILED", "The VIP client was killed!");
                        AbortActiveJob(false);
                        return;
                    }
                    if (vipActor && playerVeh) {
                        if (E.forceEnter) E.forceEnter(vipActor, playerVeh, kSeatPassenger, false, true, false);
                        gJob.partnerSeated = true;
                        gJob.stage = 1;
                        gJob.waypoint = r.dropoff;
                        char obj[128];
                        sprintf_s(obj, "Drive the VIP to %s", r.dropoffLabel);
                        gJob.objective = obj;
                        ShowToast("VIP BOARDED", obj, 3500);
                    } else {
                        sprintf_s(statusOut, "Pull up in a vehicle to pick up the VIP (%.0fm %s)",
                            dist, CompassLabel(playerMat, gJob.waypoint));
                        return;
                    }
                }
                sprintf_s(statusOut, "Pickup: %.0fm %s  |  Reward: HK$%d",
                    dist, CompassLabel(playerMat, gJob.waypoint), r.rewardHK);
                return;
            }

            // Stage 1: Drive VIP to drop-off
            const uint32_t vipUid = FindFirstEntityByTag("vip_client");
            void* vipActor = FindSimObj(vipUid);
            if (vipUid && vipActor && !IsLivingSimObject(vipActor)) {
                ShowToast("VIP DELIVERY FAILED", "The VIP client did not survive!");
                AbortActiveJob(false);
                return;
            }
            if (vipActor && playerVeh && !OccupiedVehicle(vipActor) && E.forceEnter) {
                E.forceEnter(vipActor, playerVeh, kSeatPassenger, false, true, false);
            }

            // Halfway Limo Service Ambush!
            const float totalDist = (std::max)(80.f, Dist2D(r.pickup, r.dropoff));
            if (gCfg.limoAmbush && !gJob.ambushSpawned && dist < totalDist * 0.55f && dist > 45.f) {
                gJob.ambushSpawned = true;
                Vec3 ambPos{
                    ppos.x + playerMat.m[0][0] * 32.f,
                    ppos.y + playerMat.m[0][1] * 32.f,
                    ppos.z + 0.35f
                };
                PendingSpawn car{};
                car.kind        = SpawnKind::Vehicle;
                car.propSetName = "object-physical-vehicle-625MHCGTS01";
                car.tag         = "limo_ambush_car";
                car.xf          = MakeTransform(ambPos, atan2f(-playerMat.m[0][1], -playerMat.m[0][0]));
                car.attachBlip  = true;
                car.blipSymbol  = "enemy_small";
                QueueEntitySpawn(std::move(car));

                for (int k = 0; k < 3; ++k) {
                    PendingSpawn thug{};
                    thug.kind        = SpawnKind::HostileNpc;
                    thug.propSetName = "object-physical-character-Thug_18k_brawler_pistol";
                    thug.weaponName  = (k == 0) ? "object-physical-weapon-firearm-smg-45cal"
                                                : "object-physical-weapon-firearm-pistol-9mm";
                    thug.faction     = "TRIAD_18K";
                    thug.tag         = "limo_ambush_thug";
                    thug.xf          = MakeTransform({ ambPos.x + (k - 1) * 2.5f, ambPos.y + 3.0f, ambPos.z }, 0.f);
                    thug.attachBlip  = true;
                    thug.blipSymbol  = "enemy_small";
                    QueueEntitySpawn(std::move(thug));
                }
                ShowToast("LIMO SERVICE AMBUSH!", "18K ambush ahead — protect the VIP!", 4500);
            }

            if (dist <= 15.f) {
                if (vipActor && E.seatDetach && OccupiedVehicle(vipActor)) E.seatDetach(vipActor);
                QueueVoice(kTranComplete[gJob.index % _countof(kTranComplete)], 0, 400);
                CompleteJob("VIP Delivered Safely!", r.rewardHK, false, true);
                return;
            }
            sprintf_s(statusOut, "Drop-off (%s): %.0fm %s%s",
                r.dropoffLabel, dist, CompassLabel(playerMat, gJob.waypoint),
                gJob.ambushSpawned ? "  [AMBUSH ACTIVE]" : "");
        }

        void ServiceDateDrivingBanter(const qMatrix44& playerMat, uint32_t partnerUid,
            const VoiceLine* banterArr, size_t banterCount,
            const VoiceLine* crashArr, size_t crashCount)
        {
            if (!gCfg.dateBanter) return;
            const ULONGLONG now = GetTickCount64();
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            if (gJob.havePrevPos) {
                const float stepDist = Dist2D(ppos, gJob.prevPlayerPos);
                const float speed = stepDist * 60.f; // approximate m/s
                if (crashArr && crashCount > 0 && gJob.prevSpeed > 14.f && (gJob.prevSpeed - speed) > 8.5f &&
                    now - gJob.lastCrashAt > 7500) {
                    gJob.lastCrashAt = now;
                    const auto& cl = crashArr[NextRand() % crashCount];
                    PlayCutVoiceNow(cl.key, partnerUid, cl.byWei,
                        (std::string(cl.speaker) + ": " + cl.text).c_str());
                }
                gJob.prevSpeed = speed;
            }
            gJob.prevPlayerPos = ppos;
            gJob.havePrevPos   = true;

            if (banterArr && banterCount > 0 && now >= gJob.nextBanterAt && gVoiceQueue.empty()) {
                const auto& bl = banterArr[gJob.banterCursor % banterCount];
                gJob.banterCursor++;
                QueueVoice(bl, partnerUid, 0);
                gJob.nextBanterAt = now + 18500 + (NextRand() % 6500);
            }
        }

        void UpdateDateSandra(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            void* player = LocalPlayer();
            void* veh = OccupiedVehicle(player);
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, gJob.waypoint);
            const uint32_t sandraUid = FindFirstEntityByTag("date_partner");
            void* sandra = FindSimObj(sandraUid);

            if (gJob.stage == 0) {
                if (!gJob.entitiesSpawned && dist <= 95.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn sp{};
                    sp.kind        = SpawnKind::FriendlyNpc;
                    sp.propSetName = "object-physical-character-SandraDate";
                    sp.faction     = "INNOCENT";
                    sp.tag         = "date_partner";
                    sp.xf          = MakeTransform({ gJob.waypoint.x, gJob.waypoint.y, gJob.waypoint.z + 0.25f }, 0.f);
                    sp.attachBlip  = true;
                    sp.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(sp));
                }
                if (sandra && dist <= 16.f && veh) {
                    if (E.forceEnter) E.forceEnter(sandra, veh, kSeatPassenger, false, true, false);
                    gJob.stage = 1;
                    gJob.waypoint = { -35.3f, 978.1f, 16.1f };
                    gJob.objective = "Drive Sandra to the Central Jewelry Store";
                    QueueVoice(kSandraIntro[0], sandraUid, 300);
                    QueueVoice(kSandraIntro[1], sandraUid, 3800);
                    gJob.nextBanterAt = GetTickCount64() + 18000;
                }
                sprintf_s(statusOut, "Sandra Pickup: %.0fm %s%s", dist, CompassLabel(playerMat, gJob.waypoint),
                    (sandra && !veh) ? " (Get in a car!)" : "");
                return;
            }
            if (gJob.stage == 1) {
                if (sandra && veh && !OccupiedVehicle(sandra) && E.forceEnter)
                    E.forceEnter(sandra, veh, kSeatPassenger, false, true, false);
                ServiceDateDrivingBanter(playerMat, sandraUid,
                    kSandraBanter, _countof(kSandraBanter), kSandraCrash, _countof(kSandraCrash));
                if (dist <= 22.f) {
                    gJob.stage = 2;
                    gJob.objective = "Take down the Jewelry Thief!";
                    PendingSpawn thief{};
                    thief.kind        = SpawnKind::HostileNpc;
                    thief.propSetName = "object-physical-character-Thug_18k_striker";
                    thief.weaponName  = "object-physical-weapon-melee-cleaver";
                    thief.faction     = "TRIAD_18K";
                    thief.tag         = "sandra_thief";
                    thief.xf          = MakeTransform({ -29.0f, 984.0f, 16.3f }, 0.f);
                    thief.attachBlip  = true;
                    thief.blipSymbol  = "enemy_small";
                    QueueEntitySpawn(std::move(thief));
                    ShowToast("JEWELRY THIEF AMBUSH!", "Stop the thief attacking the shop!", 4500);
                }
                sprintf_s(statusOut, "Central Jewelry Store: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            if (gJob.stage == 2) {
                const int rem = CountLivingByTag("sandra_thief") + CountPendingByTag("sandra_thief");
                if (rem == 0) {
                    gJob.stage = 3;
                    gJob.waypoint = { -410.1f, 384.9f, 42.1f };
                    gJob.objective = "Drop Sandra off at her condo";
                    ShowToast("THIEF NEUTRALIZED", "Drive Sandra back to her condo.", 4000);
                }
                sprintf_s(statusOut, "Jewelry Thief remaining: %d", rem);
                return;
            }
            if (sandra && veh && !OccupiedVehicle(sandra) && E.forceEnter)
                E.forceEnter(sandra, veh, kSeatPassenger, false, true, false);
            ServiceDateDrivingBanter(playerMat, sandraUid,
                kSandraBanter, _countof(kSandraBanter), kSandraCrash, _countof(kSandraCrash));
            if (dist <= 16.f) {
                if (sandra && E.seatDetach && OccupiedVehicle(sandra)) E.seatDetach(sandra);
                QueueVoice(kSandraOutro[0], sandraUid, 200);
                QueueVoice(kSandraOutro[1], sandraUid, 3600);
                CompleteJob("Sandra Date Complete!", 5000, false, false);
                return;
            }
            sprintf_s(statusOut, "Sandra's Condo: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
        }

        void UpdateDateAmanda(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            void* player = LocalPlayer();
            void* veh = OccupiedVehicle(player);
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, gJob.waypoint);
            const uint32_t amandaUid = FindFirstEntityByTag("date_partner");
            void* amanda = FindSimObj(amandaUid);

            if (gJob.stage == 0) {
                if (!gJob.entitiesSpawned && dist <= 95.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn sp{};
                    sp.kind        = SpawnKind::FriendlyNpc;
                    sp.propSetName = "object-physical-character-AmandaDate";
                    sp.faction     = "INNOCENT";
                    sp.tag         = "date_partner";
                    sp.xf          = MakeTransform({ gJob.waypoint.x, gJob.waypoint.y, gJob.waypoint.z + 0.25f }, 0.f);
                    sp.attachBlip  = true;
                    sp.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(sp));
                }
                if (amanda && dist <= 16.f && veh) {
                    if (E.forceEnter) E.forceEnter(amanda, veh, kSeatPassenger, false, true, false);
                    gJob.stage = 1;
                    gJob.waypoint = { -35.3f, 978.1f, 16.1f };
                    gJob.objective = "Drive Amanda to the Central Boutique";
                    QueueVoice(kAmandaIntro[0], amandaUid, 300);
                    QueueVoice(kAmandaIntro[1], amandaUid, 3800);
                    gJob.nextBanterAt = GetTickCount64() + 18000;
                }
                sprintf_s(statusOut, "Amanda Pickup: %.0fm %s%s", dist, CompassLabel(playerMat, gJob.waypoint),
                    (amanda && !veh) ? " (Get in a car!)" : "");
                return;
            }
            if (gJob.stage == 1) {
                if (amanda && veh && !OccupiedVehicle(amanda) && E.forceEnter)
                    E.forceEnter(amanda, veh, kSeatPassenger, false, true, false);
                ServiceDateDrivingBanter(playerMat, amandaUid,
                    kAmandaBanter, _countof(kAmandaBanter), kAmandaCrash, _countof(kAmandaCrash));
                if (dist <= 20.f) {
                    gJob.stage = 2;
                    gJob.objective = "Buy Amanda's dress from the Shopkeeper";
                    PendingSpawn sk{};
                    sk.kind        = SpawnKind::FriendlyNpc;
                    sk.propSetName = "object-physical-character-ShopkeeperFemaleNormal";
                    sk.faction     = "INNOCENT";
                    sk.tag         = "amanda_shopkeeper";
                    sk.xf          = MakeTransform({ -33.0f, 980.0f, 16.25f }, kPi);
                    QueueEntitySpawn(std::move(sk));
                    QueueVoice(kAmandaShop[0], 0, 400);
                    QueueVoice(kAmandaShop[1], amandaUid, 4000);
                    QueueVoice(kAmandaShop[2], amandaUid, 7600);
                    gJob.startedAt = GetTickCount64();
                }
                sprintf_s(statusOut, "Central Boutique: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            if (gJob.stage == 2) {
                if (GetTickCount64() - gJob.startedAt > 9500) {
                    gJob.stage = 3;
                    gJob.waypoint = { 902.6f, -459.6f, 13.9f };
                    gJob.objective = "Drop Amanda off in North Point";
                    ShowToast("DRESS PURCHASED!", "Drive Amanda back to North Point.", 3500);
                }
                sprintf_s(statusOut, "Buying dress for Amanda at Central Boutique...");
                return;
            }
            if (amanda && veh && !OccupiedVehicle(amanda) && E.forceEnter)
                E.forceEnter(amanda, veh, kSeatPassenger, false, true, false);
            ServiceDateDrivingBanter(playerMat, amandaUid,
                kAmandaBanter, _countof(kAmandaBanter), kAmandaCrash, _countof(kAmandaCrash));
            if (dist <= 16.f) {
                if (amanda && E.seatDetach && OccupiedVehicle(amanda)) E.seatDetach(amanda);
                QueueVoice(kAmandaOutro[0], amandaUid, 200);
                QueueVoice(kAmandaOutro[1], amandaUid, 3600);
                CompleteJob("Amanda Shopping Date Complete!", 5000, false, false);
                return;
            }
            sprintf_s(statusOut, "Amanda Drop-off: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
        }

        void UpdateDateTiffany(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            static constexpr Vec3 kBuyers[3] = {
                { -120.0f, 910.0f, 16.0f }, // Woman_Bribe
                { -210.0f, 820.0f, 18.0f }, // Woman_Help
                {   55.0f, 895.0f, 16.0f }, // Woman_Charm
            };
            static constexpr const char* kBuyerNames[3] = {
                "Purse Buyer #1 (Bribe)",
                "Purse Buyer #2 (Help)",
                "Purse Buyer #3 (Charm)",
            };
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, gJob.waypoint);
            const uint32_t tiffUid = FindFirstEntityByTag("date_partner");

            if (gJob.stage == 0) {
                if (!gJob.entitiesSpawned && dist <= 95.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn sp{};
                    sp.kind        = SpawnKind::FriendlyNpc;
                    sp.propSetName = "object-physical-character-TiffanyDate";
                    sp.faction     = "INNOCENT";
                    sp.tag         = "date_partner";
                    sp.xf          = MakeTransform({ -35.3f, 978.1f, 16.3f }, 0.f);
                    sp.attachBlip  = true;
                    sp.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(sp));
                }
                if (dist <= 12.f && gJob.entitiesSpawned) {
                    gJob.stage = 1;
                    gJob.subProgress = 0;
                    gJob.waypoint = kBuyers[0];
                    gJob.objective = "Track down the 3 C.LIMAK purse buyers in Central";
                    QueueVoice(kTiffanyIntro[0], tiffUid, 200);
                    QueueVoice(kTiffanyIntro[1], tiffUid, 3600);
                    QueueVoice(kTiffanyIntro[2], tiffUid, 7200);
                    for (int b = 0; b < 3; ++b) {
                        PendingSpawn buyer{};
                        buyer.kind        = SpawnKind::FriendlyNpc;
                        buyer.propSetName = (b == 1)
                            ? "object-physical-character-Sprinkles-GenericCharacters-BusinessWomanAdult"
                            : "object-physical-character-AmbientCharacters-CN_Soho_Day_Female";
                        buyer.faction     = "INNOCENT";
                        buyer.tag         = "tiffany_buyer";
                        buyer.xf          = MakeTransform({ kBuyers[b].x, kBuyers[b].y, kBuyers[b].z + 0.25f }, b * 1.5f);
                        buyer.attachBlip  = true;
                        buyer.blipSymbol  = "enemy_small";
                        QueueEntitySpawn(std::move(buyer));
                    }
                }
                sprintf_s(statusOut, "Meet Tiffany: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            if (gJob.stage == 1) {
                if (dist <= 11.f) {
                    QueueVoice(kTiffanyMid[gJob.subProgress % _countof(kTiffanyMid)], 0, 200);
                    gJob.subProgress++;
                    if (gJob.subProgress < 3) {
                        gJob.waypoint = kBuyers[gJob.subProgress];
                        ShowToast("PURSE TRAIL", kBuyerNames[gJob.subProgress], 3500);
                    } else {
                        // Obtain Purse001_Hand!
                        PendingSpawn purse{};
                        purse.kind        = SpawnKind::WeaponDrop;
                        purse.propSetName = "object-physical-weapon-melee-Purse001_Hand";
                        purse.xf          = MakeTransform({ ppos.x, ppos.y, ppos.z + 0.9f }, 0.f);
                        purse.equipPlayer = true;
                        QueueEntitySpawn(std::move(purse));
                        gJob.stage = 2;
                        gJob.waypoint = { -35.3f, 978.1f, 16.1f };
                        gJob.objective = "Return the C.LIMAK Designer Purse to Tiffany";
                        ShowToast("DESIGNER PURSE OBTAINED!", "Bring the C.LIMAK purse back to Tiffany!", 4500);
                    }
                }
                sprintf_s(statusOut, "Buyer %d/3 (%s): %.0fm %s",
                    gJob.subProgress + 1, kBuyerNames[(std::min)(2, gJob.subProgress)],
                    dist, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            if (dist <= 12.f) {
                QueueVoice(kTiffanyOutro[0], tiffUid, 200);
                QueueVoice(kTiffanyOutro[1], tiffUid, 3600);
                CompleteJob("Tiffany Purse Quest Complete!", 6000, false, false);
                return;
            }
            sprintf_s(statusOut, "Return to Tiffany: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
        }

        void UpdateDateSimple(const qMatrix44& playerMat, char (&statusOut)[128],
            const char* charSet, const char* fallbackSet,
            Vec3 midPt, const char* midLabel, Vec3 dropPt, const char* dropLabel,
            const VoiceLine* intro, size_t introN,
            const VoiceLine* banter, size_t banterN,
            const VoiceLine* outro, size_t outroN, const char* completeMsg)
        {
            void* player = LocalPlayer();
            void* veh = OccupiedVehicle(player);
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const float dist = Dist2D(ppos, gJob.waypoint);
            const uint32_t partnerUid = FindFirstEntityByTag("date_partner");
            void* partner = FindSimObj(partnerUid);

            if (gJob.stage == 0) {
                if (!gJob.entitiesSpawned && dist <= 95.f) {
                    gJob.entitiesSpawned = true;
                    const char* useSet = E.findPropSet(qSymbol{ Hash32(charSet) }) ? charSet : fallbackSet;
                    PendingSpawn sp{};
                    sp.kind        = SpawnKind::FriendlyNpc;
                    sp.propSetName = useSet;
                    sp.faction     = "INNOCENT";
                    sp.tag         = "date_partner";
                    sp.xf          = MakeTransform({ gJob.waypoint.x, gJob.waypoint.y, gJob.waypoint.z + 0.25f }, 0.f);
                    sp.attachBlip  = true;
                    sp.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(sp));
                }
                if (partner && dist <= 16.f && veh) {
                    if (E.forceEnter) E.forceEnter(partner, veh, kSeatPassenger, false, true, false);
                    gJob.stage = 1;
                    gJob.waypoint = midPt;
                    gJob.objective = midLabel;
                    for (size_t i = 0; i < introN; ++i) QueueVoice(intro[i], partnerUid, 300 + i * 3500);
                    gJob.nextBanterAt = GetTickCount64() + 18000;
                }
                sprintf_s(statusOut, "Pickup: %.0fm %s%s", dist, CompassLabel(playerMat, gJob.waypoint),
                    (partner && !veh) ? " (Get in a vehicle!)" : "");
                return;
            }
            if (partner && veh && !OccupiedVehicle(partner) && E.forceEnter)
                E.forceEnter(partner, veh, kSeatPassenger, false, true, false);
            ServiceDateDrivingBanter(playerMat, partnerUid, banter, banterN, nullptr, 0);

            if (gJob.stage == 1) {
                if (dist <= 22.f) {
                    gJob.stage = 2;
                    gJob.waypoint = dropPt;
                    gJob.objective = dropLabel;
                    ShowToast("HANGOUT STOP REACHED", dropLabel, 3500);
                }
                sprintf_s(statusOut, "Destination: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            if (dist <= 16.f) {
                if (partner && E.seatDetach && OccupiedVehicle(partner)) E.seatDetach(partner);
                for (size_t i = 0; i < outroN; ++i) QueueVoice(outro[i], partnerUid, 200 + i * 3400);
                CompleteJob(completeMsg, 4500, false, false);
                return;
            }
            sprintf_s(statusOut, "Drop-off: %.0fm %s", dist, CompassLabel(playerMat, gJob.waypoint));
        }

        void UpdateBlackPearl(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const Vec3 dock{ -673.4f, -306.2f, 2.3f };

            if (gJob.stage == 0) {
                const float dist = Dist2D(ppos, dock);
                if (!gJob.entitiesSpawned && dist <= 130.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn boat{};
                    boat.kind        = SpawnKind::Vehicle;
                    boat.propSetName = "object-physical-vehicle-RedSiren01";
                    boat.tag         = "bph_boat";
                    boat.xf          = MakeTransform({ -680.0f, -312.0f, 0.4f }, -2.2f);
                    boat.attachBlip  = true;
                    boat.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(boat));

                    for (int i = 0; i < 6; ++i) {
                        PendingSpawn buoy{};
                        buoy.kind        = SpawnKind::Prop;
                        buoy.propSetName = "object-physical-prop-LOM_BuoyDrug001";
                        char btag[32];
                        sprintf_s(btag, "bph_buoy_%d", i);
                        buoy.tag         = btag;
                        buoy.xf          = MakeTransform(kPearlBuoys[i], 0.f);
                        buoy.attachBlip  = true;
                        buoy.blipSymbol  = "enemy_small";
                        QueueEntitySpawn(std::move(buoy));
                    }
                    // Harbor thugs guarding the pier
                    for (int t = 0; t < 3; ++t) {
                        PendingSpawn thug{};
                        thug.kind        = SpawnKind::HostileNpc;
                        thug.propSetName = "object-physical-character-Thug_18k_brawler_pistol";
                        thug.weaponName  = "object-physical-weapon-firearm-pistol-9mm";
                        thug.faction     = "TRIAD_18K";
                        thug.tag         = "bph_thug";
                        thug.xf          = MakeTransform({ dock.x + t * 3.0f, dock.y + 4.0f, dock.z + 0.25f }, 0.f);
                        thug.attachBlip  = true;
                        thug.blipSymbol  = "enemy_small";
                        QueueEntitySpawn(std::move(thug));
                    }
                }
                if (gJob.entitiesSpawned && OccupiedVehicle(LocalPlayer()) && dist <= 55.f) {
                    gJob.stage = 1;
                    gJob.waypoint = kPearlBuoys[0];
                    gJob.objective = "Harvest all 6 Black Pearl buoys offshore";
                }
                sprintf_s(statusOut, "Aberdeen Dock Boat: %.0fm %s", dist, CompassLabel(playerMat, dock));
                return;
            }
            if (gJob.stage == 1) {
                // Find nearest unharvested buoy
                int nearest = -1;
                float bestD = 1e9f;
                for (int i = 0; i < 6; ++i) {
                    if (gJob.nodeDone[i]) continue;
                    const float d = Dist2D(ppos, kPearlBuoys[i]);
                    if (d <= 15.f) {
                        gJob.nodeDone[i] = true;
                        gJob.subProgress++;
                        char btag[32];
                        sprintf_s(btag, "bph_buoy_%d", i);
                        if (uint32_t buid = FindFirstEntityByTag(btag)) {
                            if (void* bso = FindSimObj(buid); bso && E.deleteSO) E.deleteSO(bso);
                        }
                        char msg[96];
                        sprintf_s(msg, "Harvested Black Pearl Buoy %d / 6!", gJob.subProgress);
                        ShowToast("BLACK PEARL HARVEST", msg, 2500);
                        continue;
                    }
                    if (d < bestD) { bestD = d; nearest = i; }
                }
                if (gJob.subProgress >= 6) {
                    gJob.stage = 2;
                    gJob.waypoint = dock;
                    gJob.objective = "Return to Aberdeen Harbor Dock";
                    ShowToast("ALL PEARLS HARVESTED!", "Head back to Aberdeen Dock!", 4000);
                    return;
                }
                if (nearest >= 0) gJob.waypoint = kPearlBuoys[nearest];
                sprintf_s(statusOut, "Buoys: %d / 6  |  Next: %.0fm %s",
                    gJob.subProgress, bestD, CompassLabel(playerMat, gJob.waypoint));
                return;
            }
            const float dist = Dist2D(ppos, dock);
            if (dist <= 24.f) {
                QueueVoice(kTranComplete[0], 0, 300);
                CompleteJob("Black Pearl Harvest Complete!", 10000, false, false);
                return;
            }
            sprintf_s(statusOut, "Return to Dock: %.0fm %s", dist, CompassLabel(playerMat, dock));
        }

        void UpdateBusDriver(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const Vec3 depot{ 1479.5f, 408.5f, 0.1f };

            if (gJob.stage == 0) {
                const float dist = Dist2D(ppos, depot);
                if (!gJob.entitiesSpawned && dist <= 120.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn bus{};
                    bus.kind        = SpawnKind::Vehicle;
                    bus.propSetName = "object-physical-vehicle-CommonMinibus";
                    bus.tag         = "bus_vehicle";
                    bus.xf          = MakeTransform({ depot.x, depot.y, depot.z + 0.35f }, 0.f);
                    bus.attachBlip  = true;
                    bus.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(bus));
                }
                if (gJob.entitiesSpawned && OccupiedVehicle(LocalPlayer()) && dist <= 35.f) {
                    gJob.stage = 1;
                    gJob.subProgress = 0;
                    gJob.waypoint = kBusStops[0];
                    gJob.objective = "Drive the North Point Bus Route (Stop 1 / 5)";
                }
                sprintf_s(statusOut, "North Point Bus Depot: %.0fm %s", dist, CompassLabel(playerMat, depot));
                return;
            }
            const float dist = Dist2D(ppos, gJob.waypoint);
            if (dist <= 14.f && OccupiedVehicle(LocalPlayer())) {
                gJob.subProgress++;
                if (gJob.subProgress >= 5) {
                    QueueVoice(kTranComplete[1], 0, 300);
                    CompleteJob("North Point Bus Route Complete!", 7500, false, false);
                    return;
                }
                gJob.waypoint = kBusStops[gJob.subProgress];
                char obj[128];
                sprintf_s(obj, "Drive to Bus Stop %d / 5", gJob.subProgress + 1);
                gJob.objective = obj;
                ShowToast("PASSENGERS BOARDED", obj, 2800);
            }
            sprintf_s(statusOut, "Stop %d / 5: %.0fm %s",
                gJob.subProgress + 1, dist, CompassLabel(playerMat, gJob.waypoint));
        }

        void UpdateRepoFong(const qMatrix44& playerMat, char (&statusOut)[128])
        {
            const auto& repo = kRepoTargets[gJob.index % 3];
            const Vec3 ppos{ playerMat.m[3][0], playerMat.m[3][1], playerMat.m[3][2] };
            const Vec3 chopShop{ 1159.4f, -633.2f, 17.7f };
            void* playerVeh = OccupiedVehicle(LocalPlayer());

            const uint32_t ownerUid = FindFirstEntityByTag("repo_owner");
            if (ownerUid) {
                void* owner = FindSimObj(ownerUid);
                if (owner && !IsLivingSimObject(owner)) gJob.ownerHarmed = true;
            }

            if (gJob.stage == 0) {
                const float dist = Dist2D(ppos, repo.pos);
                if (!gJob.entitiesSpawned && dist <= 115.f) {
                    gJob.entitiesSpawned = true;
                    PendingSpawn veh{};
                    veh.kind        = SpawnKind::Vehicle;
                    veh.propSetName = repo.vehicleSet;
                    veh.tag         = "repo_target_veh";
                    veh.xf          = MakeTransform({ repo.pos.x, repo.pos.y, repo.pos.z + 0.35f }, 0.f);
                    veh.attachBlip  = true;
                    veh.blipSymbol  = "cop_foot_patrol_symbol";
                    QueueEntitySpawn(std::move(veh));

                    PendingSpawn owner{};
                    owner.kind        = SpawnKind::FriendlyNpc;
                    owner.propSetName = "object-physical-character-AmbientCharacters-CN_Soho_Day_Male";
                    owner.faction     = "INNOCENT";
                    owner.tag         = "repo_owner";
                    owner.xf          = MakeTransform({ repo.pos.x + 3.2f, repo.pos.y + 1.5f, repo.pos.z + 0.25f }, kPi);
                    QueueEntitySpawn(std::move(owner));
                }
                const uint32_t vehUid = FindFirstEntityByTag("repo_target_veh");
                void* targetVeh = FindSimObj(vehUid);
                if (targetVeh && playerVeh == targetVeh) {
                    gJob.stage = 1;
                    gJob.waypoint = chopShop;
                    gJob.objective = "Deliver the repossessed vehicle to Tran's Chop Shop";
                    ShowToast("VEHICLE REPOSSESSED!", "Deliver to Tran's Chop Shop in North Point.", 4000);
                }
                sprintf_s(statusOut, "%s: %.0fm %s  |  Owner: %s",
                    repo.label, dist, CompassLabel(playerMat, repo.pos),
                    gJob.ownerHarmed ? "HARMED (No Bonus)" : "SAFE (+Bonus)");
                return;
            }
            const float dist = Dist2D(ppos, chopShop);
            if (dist <= 16.f) {
                const int reward = gJob.ownerHarmed ? 6000 : 9500;
                gRepoCycle = (gRepoCycle + 1) % 3;
                QueueVoice(kTranComplete[2], 0, 300);
                CompleteJob(gJob.ownerHarmed ? "Repo Delivered (Owner Harmed)" : "Clean Repo + Stealth Bonus!",
                    reward, false, false);
                return;
            }
            sprintf_s(statusOut, "Tran's Chop Shop: %.0fm %s", dist, CompassLabel(playerMat, chopShop));
        }

        // ---- Ambient Cut Voice Lines ----
        static ULONGLONG gNextAmbientVoiceAt = 0;

        void ServiceAmbientVoices(ULONGLONG now)
        {
            if (!gCfg.ambientVoices || !gCfg.enabled || gJob.type != JobType::None) return;
            if (now < gNextAmbientVoiceAt || !gVoiceQueue.empty()) return;
            void* player = LocalPlayer();
            if (!player || OccupiedVehicle(player)) return;

            if (TargetOf(player, kTargetAttacking) != nullptr) {
                const char* key = kCombatIntimidateKeys[NextRand() % _countof(kCombatIntimidateKeys)];
                PlayCutVoiceNow(key, 0, true, nullptr);
                gNextAmbientVoiceAt = now + 14000 + (NextRand() % 8000);
            } else if (now >= gNextAmbientVoiceAt + 25000) {
                const char* key = (NextRand() & 3) == 0
                    ? kGreetGirlfriendKeys[NextRand() % _countof(kGreetGirlfriendKeys)]
                    : kInspectKeys[NextRand() % _countof(kInspectKeys)];
                PlayCutVoiceNow(key, 0, true, nullptr);
                gNextAmbientVoiceAt = now + 45000 + (NextRand() % 20000);
            }
        }

        // ---- INI Load / Save ----
        void LoadIni()
        {
            if (!*gIniPath) return;
            gCfg.enabled       = GetPrivateProfileIntA("cut_content", "enabled", 1, gIniPath) != 0;
            gCfg.hitmanIdx     = (std::max)(0, (std::min)(14, static_cast<int>(GetPrivateProfileIntA("cut_content", "hitman_index", 0, gIniPath))));
            gCfg.vipIdx        = (std::max)(0, (std::min)(9,  static_cast<int>(GetPrivateProfileIntA("cut_content", "vip_index", 0, gIniPath))));
            gCfg.limoAmbush    = GetPrivateProfileIntA("cut_content", "limo_ambush", 1, gIniPath) != 0;
            gCfg.dateIdx       = (std::max)(0, (std::min)(4,  static_cast<int>(GetPrivateProfileIntA("cut_content", "date_index", 0, gIniPath))));
            gCfg.dateBanter    = GetPrivateProfileIntA("cut_content", "date_banter", 1, gIniPath) != 0;
            gCfg.bonusIdx      = (std::max)(0, (std::min)(2,  static_cast<int>(GetPrivateProfileIntA("cut_content", "bonus_index", 0, gIniPath))));
            gCfg.weaponIdx     = (std::max)(0, (std::min)(11, static_cast<int>(GetPrivateProfileIntA("cut_content", "weapon_index", 0, gIniPath))));
            gCfg.vehicleIdx    = (std::max)(0, (std::min)(8,  static_cast<int>(GetPrivateProfileIntA("cut_content", "vehicle_index", 0, gIniPath))));
            gCfg.ambientVoices = GetPrivateProfileIntA("cut_content", "ambient_voices", 1, gIniPath) != 0;
            gCfg.debugLog      = GetPrivateProfileIntA("cut_content", "debug_log", 0, gIniPath) != 0;
        }

        void SaveIni()
        {
            if (!*gIniPath) return;
            auto wr = [](const char* k, int v) {
                char buf[16];
                sprintf_s(buf, "%d", v);
                WritePrivateProfileStringA("cut_content", k, buf, gIniPath);
            };
            wr("enabled",        gCfg.enabled ? 1 : 0);
            wr("hitman_index",   gCfg.hitmanIdx);
            wr("vip_index",      gCfg.vipIdx);
            wr("limo_ambush",    gCfg.limoAmbush ? 1 : 0);
            wr("date_index",     gCfg.dateIdx);
            wr("date_banter",    gCfg.dateBanter ? 1 : 0);
            wr("bonus_index",    gCfg.bonusIdx);
            wr("weapon_index",   gCfg.weaponIdx);
            wr("vehicle_index",  gCfg.vehicleIdx);
            wr("ambient_voices", gCfg.ambientVoices ? 1 : 0);
            wr("debug_log",      gCfg.debugLog ? 1 : 0);
        }

        // ---- Native Scaleform Mod Manager Registration ----
        void RegisterModMenu()
        {
            ModSettingsProvider prov;
            prov.modId       = "cut_content";
            prov.displayName = "Cut Content Restoration";
            prov.pageTitle   = "CUT CONTENT RESTORATION";
            prov.summary     = "Restores 15 Hitman Contracts, 10 VIP Deliveries, Girlfriend Dates w/ retail English(US).pck cut voice lines, Bonus Jobs, Cut Weapons, and Cut Vehicles (Hearse01).";
            prov.isEnabled   = [] { return gCfg.enabled; };
            prov.onResetDefaults = [] {
                gCfg = Config{};
                SaveIni();
                AbortActiveJob(false);
            };

            prov.buildItems = [](std::vector<ModSettingItem>& out) {
                // 1. Cut Content Enabled
                {
                    ModSettingItem it;
                    it.label       = "Cut Content Enabled";
                    it.description = "Master enable for Cut Content Restoration missions, voices, and spawners.";
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [] { return gCfg.enabled; };
                    it.setBool     = [](bool v) { gCfg.enabled = v; SaveIni(); if (!v) AbortActiveJob(false); };
                    out.push_back(std::move(it));
                }
                // 2. Hitman Contract (1-15)
                {
                    ModSettingItem it;
                    it.label       = "Hitman Contract (1-15)";
                    it.description = "Select one of the 15 restored cut Hitman Contracts across Hong Kong.";
                    it.kind        = ModSettingKind::Spinner;
                    for (int i = 0; i < 15; ++i) {
                        char buf[96];
                        sprintf_s(buf, "%02d: %s", i + 1, kHitmanContracts[i].objective);
                        it.options.emplace_back(buf);
                    }
                    it.getIndex = [] { return gCfg.hitmanIdx; };
                    it.setIndex = [](int v) { gCfg.hitmanIdx = (std::max)(0, (std::min)(14, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 3. Launch Hitman Contract
                {
                    ModSettingItem it;
                    it.label       = "Launch Hitman Contract";
                    it.description = "Starts the selected Hitman Contract immediately on resume with Roland Ho voice briefing.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "LAUNCH";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::LaunchHitman)); };
                    out.push_back(std::move(it));
                }
                // 4. VIP Delivery Route (1-10)
                {
                    ModSettingItem it;
                    it.label       = "VIP Delivery Route (1-10)";
                    it.description = "Select one of the 10 restored VIP Delivery routes (including Sing Wing Shipyard).";
                    it.kind        = ModSettingKind::Spinner;
                    for (int i = 0; i < 10; ++i) it.options.emplace_back(kVipRoutes[i].name);
                    it.getIndex = [] { return gCfg.vipIdx; };
                    it.setIndex = [](int v) { gCfg.vipIdx = (std::max)(0, (std::min)(9, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 5. Launch VIP Delivery
                {
                    ModSettingItem it;
                    it.label       = "Launch VIP Delivery";
                    it.description = "Starts the selected VIP Delivery job (delivers a Limo01 nearby if Wei is on foot).";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "LAUNCH";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::LaunchVip)); };
                    out.push_back(std::move(it));
                }
                // 6. Limo Service Ambush
                {
                    ModSettingItem it;
                    it.label       = "Limo Service Ambush";
                    it.description = "Spawns an armed 18K Limo Service ambush halfway through VIP Delivery routes.";
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [] { return gCfg.limoAmbush; };
                    it.setBool     = [](bool v) { gCfg.limoAmbush = v; SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 7. Cut Date / Hangout
                {
                    ModSettingItem it;
                    it.label       = "Cut Date / Hangout";
                    it.description = "Select a restored girlfriend date or hangout with real English(US).pck cut voice lines.";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "Sandra Hangout", "Amanda Shopping", "Tiffany Purse Quest", "Ilyana Hangout", "Not Ping Hangout" };
                    it.getIndex    = [] { return gCfg.dateIdx; };
                    it.setIndex    = [](int v) { gCfg.dateIdx = (std::max)(0, (std::min)(4, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 8. Start Cut Date
                {
                    ModSettingItem it;
                    it.label       = "Start Cut Date";
                    it.description = "Begins the selected restored girlfriend date or hangout immediately on resume.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "START";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::LaunchDate)); };
                    out.push_back(std::move(it));
                }
                // 9. Date Dynamic Banter
                {
                    ModSettingItem it;
                    it.label       = "Date Dynamic Banter";
                    it.description = "Enables GTA IV-style dynamic driving banter and crash reactions during restored dates.";
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [] { return gCfg.dateBanter; };
                    it.setBool     = [](bool v) { gCfg.dateBanter = v; SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 10. Bonus Cut Job
                {
                    ModSettingItem it;
                    it.label       = "Bonus Cut Job";
                    it.description = "Select a restored bonus side job: Black Pearl Harvest, Bus Driver Route, or Repo Fong.";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "Black Pearl Harvest", "Bus Driver Route", "Repo Fong" };
                    it.getIndex    = [] { return gCfg.bonusIdx; };
                    it.setIndex    = [](int v) { gCfg.bonusIdx = (std::max)(0, (std::min)(2, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 11. Launch Bonus Job
                {
                    ModSettingItem it;
                    it.label       = "Launch Bonus Job";
                    it.description = "Launches the selected restored bonus job immediately on resume.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "LAUNCH";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::LaunchBonus)); };
                    out.push_back(std::move(it));
                }
                // 12. Cut Weapon Armory
                {
                    ModSettingItem it;
                    it.label       = "Cut Weapon Armory";
                    it.description = "Select one of 12 restored cut or rare weapons from retail Global.big.";
                    it.kind        = ModSettingKind::Spinner;
                    for (const auto& w : kCutWeapons) it.options.emplace_back(w.label);
                    it.getIndex = [] { return gCfg.weaponIdx; };
                    it.setIndex = [](int v) { gCfg.weaponIdx = (std::max)(0, (std::min)(11, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 13. Spawn Cut Weapon
                {
                    ModSettingItem it;
                    it.label       = "Spawn Cut Weapon";
                    it.description = "Spawns and equips the selected cut weapon on Wei immediately on resume.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "SPAWN";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::SpawnWeapon)); };
                    out.push_back(std::move(it));
                }
                // 14. Cut Vehicle Garage
                {
                    ModSettingItem it;
                    it.label       = "Cut Vehicle Garage";
                    it.description = "Select one of 9 cut or mission-only vehicles (including restored Hearse01).";
                    it.kind        = ModSettingKind::Spinner;
                    for (const auto& v : kCutVehicles) it.options.emplace_back(v.label);
                    it.getIndex = [] { return gCfg.vehicleIdx; };
                    it.setIndex = [](int v) { gCfg.vehicleIdx = (std::max)(0, (std::min)(8, v)); SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 15. Spawn Cut Vehicle
                {
                    ModSettingItem it;
                    it.label       = "Spawn Cut Vehicle";
                    it.description = "Spawns the selected cut or rare vehicle right ahead of Wei on resume.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "SPAWN";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::SpawnVehicle)); };
                    out.push_back(std::move(it));
                }
                // 16. Ambient Cut Voice Lines
                {
                    ModSettingItem it;
                    it.label       = "Ambient Cut Voice Lines";
                    it.description = "Periodically plays unused retail Wei combat intimidation, greeting, and inspection voice lines.";
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [] { return gCfg.ambientVoices; };
                    it.setBool     = [](bool v) { gCfg.ambientVoices = v; SaveIni(); };
                    out.push_back(std::move(it));
                }
                // 17. Abort Active Cut Job
                {
                    ModSettingItem it;
                    it.label       = "Abort Active Cut Job";
                    it.description = "Cancels any active Hitman Contract, VIP Delivery, Date, or Bonus Cut Job.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "ABORT";
                    it.onActivate  = [] { gPendingAction.store(static_cast<int>(PendingAction::AbortJob)); };
                    out.push_back(std::move(it));
                }
            };

            RegisterModSettingsProvider(std::move(prov));
        }
    } // anonymous namespace

    void InstallCutContent(const std::vector<Mod>& mods)
    {
        if (gInstalled) return;
        gInstalled = true;
        for (const auto& m : mods) {
            if (m.id == "cut_content") {
                GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, gIniPath, nullptr);
                break;
            }
        }
        if (!*gIniPath) {
            GetFullPathNameA("sdmod\\mods\\cut_content\\mod.ini", MAX_PATH, gIniPath, nullptr);
        }
        LoadIni();
        RegisterModMenu();
        Log("cut_content: installed (enabled=%d, ini=%s)", gCfg.enabled ? 1 : 0, gIniPath);
    }

    void CutContentFrame()
    {
        if (!gInstalled) return;
        if (!ResolveApi()) return;

        // Dispatch queued Mod Manager action cleanly once menu is closed / gameplay resumes
        const int act = gPendingAction.load();
        if (act != 0) {
            if (IsModMenuActive()) {
                CloseModMenu();
                return;
            }
            if (PauseMenuOpen()) return;
            gPendingAction.store(0);
            if (!gCfg.enabled && act != static_cast<int>(PendingAction::AbortJob)) {
                gCfg.enabled = true;
                SaveIni();
            }
            switch (static_cast<PendingAction>(act)) {
            case PendingAction::LaunchHitman: StartHitmanContract(gCfg.hitmanIdx); break;
            case PendingAction::LaunchVip:    StartVipDelivery(gCfg.vipIdx); break;
            case PendingAction::LaunchDate:   StartCutDate(gCfg.dateIdx); break;
            case PendingAction::LaunchBonus:  StartBonusJob(gCfg.bonusIdx); break;
            case PendingAction::SpawnWeapon:  SpawnCutWeaponNow(gCfg.weaponIdx); break;
            case PendingAction::SpawnVehicle: SpawnCutVehicleNow(gCfg.vehicleIdx); break;
            case PendingAction::AbortJob:     AbortActiveJob(true); break;
            default: break;
            }
        }

        if (!gCfg.enabled || IncheonSessionActive()) {
            return;
        }

        ServicePendingSpawns();

        const ULONGLONG now = GetTickCount64();
        while (!gVoiceQueue.empty() && now >= gVoiceQueue.front().playAt) {
            const QueuedLine q = std::move(gVoiceQueue.front());
            gVoiceQueue.pop_front();
            PlayCutVoiceNow(q.key, q.speakerUid, q.byWei, q.subtitle.c_str());
        }

        qMatrix44 playerMat{};
        if (!GetWorldMatrix(LocalPlayer(), playerMat)) {
            return;
        }

        char statusBuf[128]{};
        switch (gJob.type) {
        case JobType::Hitman:
            UpdateHitman(playerMat, statusBuf);
            break;
        case JobType::VipDelivery:
            UpdateVipDelivery(playerMat, statusBuf);
            break;
        case JobType::DateSandra:
            UpdateDateSandra(playerMat, statusBuf);
            break;
        case JobType::DateAmanda:
            UpdateDateAmanda(playerMat, statusBuf);
            break;
        case JobType::DateTiffany:
            UpdateDateTiffany(playerMat, statusBuf);
            break;
        case JobType::DateIlyana:
            UpdateDateSimple(playerMat, statusBuf,
                "object-physical-character-caseCharacters-C_KID01_Ilyana",
                "object-physical-character-IllyanaDate",
                { -320.0f, 520.0f, 68.0f }, "Cruise with Ilyana up to Victoria Peak Overlook",
                { -35.3f, 978.1f, 16.1f },  "Drop Ilyana off at Central Plaza",
                kIlyanaIntro, _countof(kIlyanaIntro),
                kIlyanaBanter, _countof(kIlyanaBanter),
                kIlyanaOutro, _countof(kIlyanaOutro), "Ilyana Hangout Complete!");
            break;
        case JobType::DateNotPing:
            UpdateDateSimple(playerMat, statusBuf,
                "object-physical-character-NotPingDate",
                "object-physical-character-NotPing",
                { -35.3f, 978.1f, 16.1f },  "Take Not Ping to Central Tech Boutique",
                { 1091.9f, -19.1f, 12.2f }, "Drop Not Ping off at North Point Night Market",
                kNotPingIntro, _countof(kNotPingIntro),
                kNotPingBanter, _countof(kNotPingBanter),
                kNotPingOutro, _countof(kNotPingOutro), "Not Ping Hangout Complete!");
            break;
        case JobType::BonusBlackPearl:
            UpdateBlackPearl(playerMat, statusBuf);
            break;
        case JobType::BonusBusDriver:
            UpdateBusDriver(playerMat, statusBuf);
            break;
        case JobType::BonusRepoFong:
            UpdateRepoFong(playerMat, statusBuf);
            break;
        case JobType::None:
        default:
            ServiceAmbientVoices(now);
            break;
        }

        if (gJob.type != JobType::None) {
            SyncNativeJobHud();
        }
    }
}
