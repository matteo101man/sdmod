// Test spawn of a hostile AI character (armed thug), reproducing what the game itself does.
// All RVAs are GOG CL492282 (read from the exe, nothing run). Steam RVAs are left 0 on purpose:
// Resolve() has no prologue check on Steam, so an unverified Steam number would be unsafe.
//
// Game sequences this follows:
//  * Skookum `_spawn_object_at_xform` (GOG 0x4DDE80): ObjectResourceManager::PreLoadCriticalResource
//    (set), wait until IsLoaded(set), SpawnObject(name, set, xform, prio 0 (Mission), layer, 0)
//    0x5B73A0, then ReleaseCriticalResource(set). SpawnObject registers the ped
//    (0x5B29F0 -> 0x5B2AC0 -> PedSpawnManager::RegisterPed 0x414DB0); its AI components come from
//    the PropertySet.
//  * Encounter unit spawn (GOG 0x3F63F0): AquireOwnership(so, false, true, -1) 0x407E90,
//    SetSuspendOption(NoSuspend) 0x416D20, ChangeStatus(Active) 0x4084F0, SetFaction 0x3861C0,
//    weapon: SpawnObject(prio 0) 0x5B7460 -> RigidBody SetMotionType(0x100) 0xB15A0 ->
//    InventoryComponent::Equip 0x5271F0.
//  * WHY A THUG ATTACKS (the fix for "cowers when aimed at, only fights back"): faction standing
//    alone does not do it. The default standing table (FactionInterface init 0x3693B0, emulated)
//    already has TRIAD_DOGBOYS <-> PLAYER = HOSTILE, like TRIAD_18K / LEE / GENERIC; ambient thugs of
//    those factions still only fight when provoked. Encounters make their units engage by giving
//    them an AI objective (encounter property AIObjective = eAI_OBJECTIVE_ATTACK_TARGET, enum 1,
//    name table 0x206C240):
//      EncounterBase::HandleOnFootSpawnPost (0x3F6E4E..0x3F6E90):
//          ai+0x1030 = ai+0x1034 = 1000.0f; SetObjective(ai, objective, dbg) 0x3851A0;
//          (then 0x384FD0(ai, [encounter+0xC88]) when the encounter has one: NOT a SimObject - it
//          links a safe handle into the list at arg+0x78, which in a SimObject is
//          m_UnboundComponentHandles; passing the player corrupted that list and crashed the AI's
//          ActionTree at 0x23C842 in game. Not called here.)
//      EncounterBase::HandleHeatLevelChange (0x3F6350..0x3F636D) and Skookum
//      TSCharacter::Mthd_set_objective_and_actor (0x509013..0x509037):
//          SetObjective(ai, objective, dbg) 0x3851A0;
//          TargetingSystem SetTarget(ts, eTARGET_TYPE_AI_OBJECTIVE 0x1D, actor) 0x54EF80
//    with ai = component of type *0x206C02C (AIEntity) and ts = component of type *0x2087160
//    (TargetingSystem; Skookum reads it as [so+0x68]+0x140 for characters). This file does exactly
//    that with actor = the local player: per NPC, no global table edit.
//
// Per-NPC settings (default objective=attack): mod.ini [npc.<name>] of a mod, overridden by
// <game>\sdmod\sdmod.ini [npc] for quick tests:
//   character=<PropertySet>  weapon=<PropertySet>     (mod.ini; used by SpawnNextModNpc)
//   objective=attack|none     attack = eAI_OBJECTIVE_ATTACK_TARGET at the player (encounter style)
//   objective_id=<n>          any eAI_OBJECTIVE_* value instead (0..35, table 0x206C240)
//   faction=<FactionClass>    SetFaction on this NPC only (e.g. HOSTILE_SPECIAL_1)
//   attack_player=1           also set FOCUS = player (Skookum set_attack_target's call 0x385F50)
//   force_hostile=1           global: set standing(npc faction <-> PLAYER) = HOSTILE (avoid)
#include "npcspawn.hh"
#include "content.hh"
#include "incheon_gait.hh"
#include "engine.hh"
#include "audio.hh"
#include "log.hh"
#include "incheon_render.hh"
#include "incheon_intro.hh"
#include "infantryai.hh"
#include "expanded_movesets.hh"
#include "../third_party/minhook/MinHook.h"
#include <array>
#include <atomic>
#include <cmath>
#include <algorithm>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc (qSymbol uid = CRC32, case-sensitive)
    bool IncheonFaceActor(void* actor, const float* target);
    bool IncheonDriveProbePosition(void* actor, float* position);
    bool PlayIncheonActorAnimation(void* actor, uint32_t clip, float blend, bool loop);

    // ---- engine functions (GOG RVA, first 14 bytes) ----
    static constexpr Func kOrmInstance = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
    static constexpr Func kPreLoad = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
    static constexpr Func kIsLoaded = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
    static constexpr Func kRelease = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
    static constexpr Func kSpawnPrio = { "SpawnInfoInterface::SpawnObject(name,set,prio)", 0, 0x5B7460, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
    static constexpr Func kPsmInstance = { "PedSpawnManager::Instance", 0, 0x40C600, "48 8B 05 09 00 FD 01 C3" };
    static constexpr Func kAquire = { "PedSpawnManager::AquireOwnership", 0, 0x407E90, "40 56 57 41 56 48 83 EC 50 48 C7 44 24 20" };
    static constexpr Func kSuspend = { "PedSpawnManager::SetSuspendOption", 0, 0x416D20, "40 53 48 83 EC 20 41 8B D8 4C 8B CA 48 85" };
    static constexpr Func kChangeStatus = { "PedSpawnManager::ChangeStatus", 0, 0x4084F0, "48 83 EC 28 4D 8B D8 4C 8B C9 4D 85 C0 0F" };
    // FactionInterface* Instance() (thunk -> 0x4AB7C0, object 0x24084D0); standings u32[39][39]
    static constexpr Func kFactionInstance = { "FactionInterface::Instance", 0, 0x359350, "E9 6B 24 15 00" };
    // void SetFaction(FactionInterface*, SimObject*, qSymbol*): writes the CharacterProperties faction
    static constexpr Func kSetFaction = { "FactionInterface::SetFaction", 0, 0x3861C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24" };
    static constexpr Func kGetComponent = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33" };
    static constexpr Func kSetMotionType = { "RigidBody::SetMotionType", 0, 0xB15A0, "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF" };
    static constexpr Func kEquip = { "InventoryComponent::Equip", 0, 0x5271F0, "45 33 C9 45 33 C0 E9 05 00 00 00" };
    // void SetObjective(AIEntityComponent*, eAIObjective, const char* debugCaller): ai+0x1044 = objective
    static constexpr Func kSetObjective = { "AIEntityComponent::SetObjective", 0, 0x3851A0, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC" };
    // void TargetingSystemBase::SetTarget(ts, eTargetTypeEnum, SimObject*): both game call sites pass
    // a SimObject (0x509028: r8 = [TSCharacter+0xD0] = its SimObject; 0x3F6362: r12 = encounter vfunc
    // +0x90 = its target), rcx = the TargetingSystem component (type *0x2087160)
    static constexpr Func kTsSetTarget = { "TargetingSystemBase::SetTarget", 0, 0x54EF80, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
    // set_attack_target's callee: (component of type *0x206D0E4, eTargetTypeEnum, SimObject*)
    static constexpr Func kSetDesiredTarget = { "AI SetDesiredTarget (Skookum set_attack_target)", 0, 0x385F50, "4C 8B 89 E8 01 00 00 4D 85 C9 74 4B 48 63" };

    // component type UIDs: u32 globals filled at runtime by each GetDesc (0xFFFFFFFF until then)
    static constexpr uint32_t kUidRigidBody = 0x2081658;
    static constexpr uint32_t kUidInventory = 0x2086F74;
    static constexpr uint32_t kUidAIEntity = 0x206C02C;
    static constexpr uint32_t kUidAttackTarget = 0x206D0E4;
    static constexpr uint32_t kUidTargeting = 0x2087160;     // read at 0x3F6310 (HandleHeatLevelChange)
    static constexpr uint32_t kUidCharProps = 0x2086FC8;     // read at 0x283BD3 / 0x38622D
    static constexpr uint32_t kCharPropsFaction = 0xC8;      // u32 eFactionClassEnum (0x283BE0)
    static constexpr uint32_t kAIHostilityEnabled = 0x3A1;   // AIEntityComponent::m_HostilityEnabled
    static constexpr uint32_t kAIObjective = 0x1044;         // written by SetObjective
    static constexpr uint32_t kAIRange0 = 0x1030, kAIRange1 = 0x1034; // encounter sets both to 1000.0f [I meaning]
    static constexpr int kFactionPlayer = 2, kFactionInnocent = 17, kFactionIncheonHostile = 32, kFactionIncheonAllied = 34, kNumFactions = 39;
    static constexpr uint32_t kStandingIndifferent = 1, kStandingHostile = 2;
    static constexpr uint32_t kTargetFocus = 0x16, kTargetAIObjective = 0x1D;
    static constexpr uint32_t kTargetAttacking = 0x26, kTargetPhysical = 0x31;
    static constexpr int kObjectiveAttackTarget = 1, kNumObjectives = 0x24;

    using Getter_t = void*(__fastcall*)();
    using SetOp_t = void(__fastcall*)(void*, void*);
    using IsLoaded_t = bool(__fastcall*)(void*, void*);
    using SpawnXform_t = void*(__fastcall*)(const qSymbol&, void*, const qMatrix44&, int, void*, void*);
    using SpawnPrio_t = void*(__fastcall*)(const qSymbol&, void*, int, void*, void*, void*);
    using FindSet_t = void*(__fastcall*)(const qSymbol&);
    using Aquire_t = bool(__fastcall*)(void*, bool, bool, int);
    using Suspend_t = bool(__fastcall*)(void*, void*, uint32_t);
    using ChangeStatus_t = bool(__fastcall*)(void*, uint32_t, void*, const char*, int);
    using SetFaction_t = void(__fastcall*)(void*, void*, const qSymbol*);
    using GetComp_t = uint8_t*(__fastcall*)(void*, uint32_t);
    using SetMotion_t = void(__fastcall*)(uint8_t*, uint32_t);
    using Equip_t = bool(__fastcall*)(void*, void*);
    using SetTarget_t = void(__fastcall*)(void*, uint32_t, void*);
    using SetObjective_t = void(__fastcall*)(void*, int, const char*);

    static struct
    {
        Getter_t ormInstance, psmInstance, factionInstance;
        SetOp_t preload, release;
        IsLoaded_t isLoaded;
        SpawnXform_t spawnXform;
        SpawnPrio_t spawnPrio;
        FindSet_t find;
        Aquire_t aquire;
        Suspend_t suspend;
        ChangeStatus_t changeStatus;
        SetFaction_t setFaction;
        GetComp_t getComp;
        SetMotion_t setMotion;
        Equip_t equip;
        SetTarget_t setFocus;
        SetObjective_t setObjective;
        SetTarget_t tsSetTarget;
        bool ready;
    } E;

    struct NpcCfg
    {
        std::string name, label, character, weapon, faction;
        int objective = kObjectiveAttackTarget; // -1 = leave the AI alone
        bool attackFocus = false, forceHostile = false;
    };
    struct PendingNpc
    {
        NpcCfg cfg;
        void* set;
        qMatrix44 xf;
        int frames;
        uint32_t crewVehicleUid = 0;
        bool crewGunner = false;
        void* weaponSet = nullptr;
        std::string sceneName;
        bool civilian = false;
        bool hasRoute = false;
        CivilianRoute route{};
        bool preloading = true, scene = false, waitForEncounter = false, introCast = false;
        int transportSeat = 0;
        bool triedFallback = false;
    };
    static std::vector<PendingNpc> gPending;
    static std::vector<NpcCfg> gModNpcs;
    static unsigned gNpcCount;

    struct SceneCombatant
    {
        uint32_t uid;
        std::string name;
        bool allied;
        uint32_t target = 0;
        int coverPoint = -1;
        int badCoverPoint = -1;
        ULONGLONG badCoverUntil = 0;
        ULONGLONG coverUntil = 0, coverRetry = 0, targetUntil = 0;
        ULONGLONG crouchUntil = 0;
        bool routingToCover = false;
        bool crouchingInCover = false;
        bool blipAttached = false;
        uint8_t role = 0; // 0 = rifleman, 1 = smg/assault flanker, 2 = heavy/mg suppressor
        std::vector<std::array<float, 3>> path;
        size_t pathStep = 0;
        float stepDistance = 0.f;
        ULONGLONG lastStepAt = 0;
        float lastHealth = -1.f;
        std::array<float, 2> previousPosition{};
        bool positionTracked = false;
        const char* voiceFaction = nullptr;
        ULONGLONG nextBarkAt = 0;
    };
    static SRWLOCK gTacticalLock = SRWLOCK_INIT;
    static IncheonTacticalSnapshot gTacticalSnapshot;

    static const char* ClassifyVoiceFaction(const std::string& character, bool allied)
    {
        if (allied) {
            if (character.find("IncheonUSAutomaticRifleman") != std::string::npos) return "us_automatic_rifleman";
            if (character.find("IncheonUSRifleman") != std::string::npos) return "us_rifleman";
            if (character.find("ROK") != std::string::npos || character.find("Han") != std::string::npos)
                return "rok";
            return "us";
        }
        if (character.find("KPA") != std::string::npos) return "kpa";
        return "pva";
    }

    void GetIncheonTacticalSnapshot(IncheonTacticalSnapshot& out)
    {
        AcquireSRWLockShared(&gTacticalLock);
        out = gTacticalSnapshot;
        ReleaseSRWLockShared(&gTacticalLock);
    }

    static uint8_t ClassifyInfantryRole(const std::string& weapon, const std::string& name)
    {
        if (weapon.find("DP27") != std::string::npos || weapon.find("BAR") != std::string::npos ||
            weapon.find("PTRD") != std::string::npos || name.find("mg") != std::string::npos)
            return 2; // heavy suppressor
        if (weapon.find("Thompson") != std::string::npos || weapon.find("PPSh") != std::string::npos ||
            weapon.find("PPS43") != std::string::npos || weapon.find("GreaseGun") != std::string::npos ||
            weapon.find("MP40") != std::string::npos || weapon.find("Sten") != std::string::npos ||
            weapon.find("smg") != std::string::npos)
            return 1; // assault flanker
        return 0; // rifleman
    }
    static std::vector<SceneCombatant> gSceneCombatants;
    static std::vector<std::pair<std::string, uint32_t>> gSceneActors;
    static std::vector<std::pair<uint32_t, NpcCfg>> gIntroOpponents;
    static std::atomic<uint32_t> gLinUid{0};
    static uint32_t gChoeWeaponUid;
    static std::atomic<ULONGLONG> gLinReloadAt{0};
    struct IntroAlly { std::string name, character, weapon; uint32_t uid; };
    static std::vector<IntroAlly> gIntroAllies;
    static constexpr char kQuayPlayerWeapon[] = "object-physical-weapon-firearm-smg-SDMOD_Thompson";
    static void* gPlayerWeaponSet;
    static void* gChoeWeaponSet;
    static std::vector<void*> gOpeningWeaponSets;
    struct AlliedLoadout {
        uint32_t actorUid, weaponUid;
        std::string name, weapon;
        void* set;
        ULONGLONG retryAt = 0;
        unsigned attempts = 0;
    };
    static std::vector<AlliedLoadout> gAlliedLoadouts;
    static bool gIncheonStandingsSaved;
    static uint32_t gIncheonPreviousStandings[4];
    static unsigned gPlayerWeaponFrames;
    void* FindIncheonSceneObject(uint32_t uid); // vehweapon.cc
    bool IsLivingSimObject(void* object);

    void* IncheonSceneActor(const char* name)
    {
        for (const auto& entry : gSceneActors)
            if (entry.first == name) return FindIncheonSceneObject(entry.second);
        return nullptr;
    }

    static uint8_t* Component(void* so, uint32_t uidRva);
    static void __fastcall FilterIncheonTarget(void* targeting, uint32_t type, void* target);
    using AddActorBlip = void(__fastcall*)(void*, const char*, bool, float, const char*);
    static AddActorBlip gAddActorBlip;

    static void AttachIncheonForceBlip(void* actor, bool allied)
    {
        if (!actor || !gAddActorBlip || !IncheonSessionActive()) return;
        // Native Sleeping Dogs minimap & World Map blips:
        //   cop_foot_patrol_symbol -> crisp solid blue unit icon for Allied UN/ROK forces (no siren flash, no radius blob)
        //   enemy_small            -> crisp solid red enemy icon for Communist KPA/PVA forces
        gAddActorBlip(actor, allied ? "cop_foot_patrol_symbol" : "enemy_small", false, 0.f, "");
    }

    static void __fastcall FilterIncheonPoliceBlip(void* actor, const char* symbol, bool objective, float radius, const char* label)
    {
        if (actor && symbol && IncheonSessionActive()) {
            // Suppress all engine-originated Hong Kong police blips (and their blue patrol radius)
            // during an Incheon session; our own AttachIncheonForceBlip calls gAddActorBlip directly.
            if (!strcmp(symbol, "cop_foot_patrol_symbol") || !strcmp(symbol, "cop_vehicle_patrol_symbol") ||
                !strcmp(symbol, "cop_foot_symbol") || !strcmp(symbol, "cop_symbol"))
                return;
            static volatile LONG logged = 0;
            if (InterlockedIncrement(&logged) <= 12)
                Log("incheon: engine blip symbol=%s obj=%d radius=%.1f", symbol, objective ? 1 : 0, radius);
            if (radius > 0.f) radius = 0.f;
        }
        gAddActorBlip(actor, symbol, objective, radius, label);
    }
    bool IncheonHeadTrack(void* actor, const float* focus)
    {
        static constexpr Func kHeadTrack{"AIEntityComponent::SetHeadTrackingPosition", 0x3865A0, 0x386490,
            "C7 81 68 03 00 00 01 00 00 00 F3 0F 10 42 04"};
        using SetPosition = void(__fastcall*)(void*, const float*);
        static auto set = reinterpret_cast<SetPosition>(Resolve(kHeadTrack));
        auto* ai = actor && set ? Component(actor, kUidAIEntity) : nullptr;
        if (!ai) return false;
        if (focus)
            set(ai, focus);
        else if (DetectBuild() == Build::GogCL492282)
            *reinterpret_cast<int*>(ai + 0x368) = -1;
        return true;
    }

    bool IsIncheonMissionCivilian(void* actor)
    {
        if (!actor || !IncheonMissionHasEvacuees()) return false;
        const auto uid = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(actor) + 0x48);
        for (const auto& entry : gSceneActors) {
            if (entry.second != uid) continue;
            return entry.first == "shopkeeper" || entry.first == "warehouse_worker" || entry.first == "warehouse_family";
        }
        return false;
    }

    void* IncheonGuardRifle()
    {
        return gChoeWeaponUid ? FindIncheonSceneObject(gChoeWeaponUid) : nullptr;
    }

    void ReportIncheonReload(void* actor)
    {
        const auto lin = gLinUid.load();
        if (!actor || !lin || IncheonIntroActive()) return;
        if (*reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(actor) + 0x48) == lin)
            gLinReloadAt.store(GetTickCount64());
    }

    static bool SetSceneActorHealth(void* actor, int value)
    {
        if (!IsLivingSimObject(actor)) return false;
        auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68);
        auto* health = *reinterpret_cast<void**>(components + 0x60);
        static constexpr Func kSetHealth = {"HealthComponent::SetHealth", 0, 0x54D630,
            "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF"};
        using SetHealth = bool(__fastcall*)(void*, int, void*);
        const auto setHealth = reinterpret_cast<SetHealth>(Resolve(kSetHealth));
        if (!setHealth) return false;
        setHealth(health, value, nullptr);
        return true;
    }

    bool IncreaseIncheonCrewHealth(void* actor, float multiplier)
    {
        if (!IsLivingSimObject(actor)) return false;
        auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68);
        auto* health = *reinterpret_cast<uint8_t**>(components + 0x60);
        if (!health) return false;
        auto& maximum = *reinterpret_cast<float*>(health + 0x5C);
        if (!(maximum > 0.f)) return false;
        const float original = maximum;
        maximum = std::ceil(original * multiplier);
        if (SetSceneActorHealth(actor, static_cast<int>(maximum))) return true;
        maximum = original;
        return false;
    }

    bool IncheonScriptedDeath(void* actor)
    {
        return SetSceneActorHealth(actor, 0) && !IsLivingSimObject(actor);
    }

    bool IncheonCasualtyProbeInjure(void* actor)
    {
        if (!IsLivingSimObject(actor)) return false;
        auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68);
        auto* health = *reinterpret_cast<uint8_t**>(components + 0x60);
        return SetSceneActorHealth(actor, (std::max)(1, static_cast<int>(
            *reinterpret_cast<float*>(health + 0x54) * .52f)));
    }
    struct TownPedestrian
    {
        uint8_t* actor;
        uint8_t* intention;
        uint32_t uid;
        std::string name;
        std::array<float, 3> home;
        CivilianRoute route;
        bool outbound = true, escaped = false, walked = false;
        bool indoor = false, cowering = false;
        ULONGLONG waitUntil = 0, retreatUntil = 0, nextCowerAnim = 0;
        std::array<float, 3> escapeGoal{};
        bool escorting = false;
        std::array<float, 3> escortTarget{};
        bool soldier = false;
        unsigned actionUpdates = 0;
        unsigned legsCompleted = 0;
        // Progress watchdog: a civilian that is asked to move but stays put is pushing
        // against a wall or a prop. Give up on that leg instead of running in place.
        std::array<float, 2> progressAnchor{};
        ULONGLONG progressSince = 0;
        unsigned blockedLegs = 0;
    };
    struct Gunfire { std::array<float, 3> position; ULONGLONG time; };
    static std::array<Gunfire, 32> gGunfire;
    static size_t gNextGunfire;
    static std::vector<TownPedestrian> gTown;
    static ULONGLONG gBystanderStart;
    static SRWLOCK gTownLock = SRWLOCK_INIT;
    struct BattleMove {
        uint8_t* controller;
        uint8_t* actor;
        uint32_t uid;
        float destination[3];
        float speed = .82f;
        bool authoredPatrol = false;
        bool combatBound = false;
        float facing[2]{};
        bool changedPosition = false;
        bool nativeRoute = false;
    };
    static std::vector<BattleMove> gBattleMoves;
    struct InfantryPoseActor { void* creature; uint8_t* actor; uint32_t uid; };
    static std::vector<InfantryPoseActor> gInfantryPoseActors;

    bool IncheonInfantryWalkMotion(void* creature, InfantryWalkMotion& motion)
    {
        AcquireSRWLockShared(&gTownLock);
        const auto entry = std::find_if(gInfantryPoseActors.begin(), gInfantryPoseActors.end(),
            [creature](const InfantryPoseActor& e) { return e.creature == creature; });
        bool found = false;
        if (entry != gInfantryPoseActors.end() && IsLivingSimObject(entry->actor) &&
            *reinterpret_cast<uint32_t*>(entry->actor + 0x48) == entry->uid) {
            if (const auto* node = *reinterpret_cast<const uint8_t**>(entry->actor + kSimObjectTransform)) {
                const auto& world = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
                const auto route = std::find_if(gBattleMoves.begin(), gBattleMoves.end(), [&](const BattleMove& order) {
                    return order.combatBound && order.actor == entry->actor && order.uid == entry->uid;
                });
                motion = {entry->uid, {world.m[3][0], world.m[3][1]},
                    {world.m[0][0], world.m[0][1]}, {world.m[1][0], world.m[1][1]},
                    route != gBattleMoves.end(), route != gBattleMoves.end() && route->nativeRoute};
                found = true;
            }
        }
        ReleaseSRWLockShared(&gTownLock);
        return found;
    }

    static BattleMove gCinematicWalk{};

    void SetIncheonCinematicWalk(void* actor, const float* destination)
    {
        AcquireSRWLockExclusive(&gTownLock);
        gCinematicWalk = {};
        if (actor && destination) {
            auto* object = static_cast<uint8_t*>(actor);
            gCinematicWalk = {nullptr, object, *reinterpret_cast<uint32_t*>(object + 0x48),
                {destination[0], destination[1], destination[2]}, .62f, true};
        }
        ReleaseSRWLockExclusive(&gTownLock);
    }
    static std::array<void*, 7> gCinematicActors{};

    void SetIncheonCinematicActors(bool active)
    {
        std::array<void*, 7> actors{};
        if (active) {
            actors[0] = *reinterpret_cast<void**>(Base() + kLocalPlayer);
            static constexpr const char* names[] = {"quay_guard", "allied_landing_party", "lin", "choe", "shopkeeper", "ferryman"};
            for (size_t i = 0; i < _countof(names); ++i) actors[i + 1] = IncheonSceneActor(names[i]);
        }
        AcquireSRWLockExclusive(&gTownLock);
        gCinematicActors = actors;
        gBystanderStart = active ? GetTickCount64() : 0;
        if (!active) gCinematicWalk = {};
        ReleaseSRWLockExclusive(&gTownLock);
    }

    bool IsIncheonCinematicActor(void* actor)
    {
        if (!actor || !IncheonIntroActive()) return false;
        AcquireSRWLockShared(&gTownLock);
        const auto i = std::find(gCinematicActors.begin(), gCinematicActors.end(), actor);
        const bool found = i != gCinematicActors.end();
        ReleaseSRWLockShared(&gTownLock);
        return found;
    }
    bool IncheonCoverTrace(const float* from, const float* to);
    bool IncheonGroundHeight(const float* at, float& height);


    static constexpr Func kUpdateActionController{"ActionController::Update", 0x272E40, 0x272D40,
        "40 55 53 48 8D 6C 24 B1 48 81 EC 88 00 00 00"};
    using UpdateActionController = void(__fastcall*)(void*, float);
    static UpdateActionController gUpdateActionController;
    static constexpr Func kUpdateCharacterPhysics{"CharacterPhysicsComponent::Update", 0, 0x477050,
        "48 8B C4 48 89 58 18 48 89 70 20 55 57 41 54"};
    using UpdateCharacterPhysics = void(__fastcall*)(uint8_t*, float);
    static UpdateCharacterPhysics gUpdateCharacterPhysics;

    bool SetIncheonCivilianDestination(const char* name, const float* position)
    {
        auto* actor = static_cast<uint8_t*>(IncheonSceneActor(name));
        if (!gUpdateActionController || !IsLivingSimObject(actor)) return false;
        AcquireSRWLockExclusive(&gTownLock);
        const auto ped = std::find_if(gTown.begin(), gTown.end(), [actor](const TownPedestrian& entry) {
            return entry.actor == actor && *reinterpret_cast<uint32_t*>(actor + 0x48) == entry.uid;
        });
        const bool found = ped != gTown.end();
        if (found) {
            std::copy_n(position, 3, ped->escortTarget.begin());
            ped->escorting = true;
        }
        ReleaseSRWLockExclusive(&gTownLock);
        if (found) ServiceIncheonEscort(actor);
        return found;
    }

    static bool PlayPedestrianAction(void* controller, const char* path)
    {
        static constexpr Func kPlayActionNode = {"CharacterControllerInterface::PlayActionNode", 0x5425C0, 0x542820,
            "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF"};
        using PlayAction = bool(__fastcall*)(void*, const char*);
        static const auto play = reinterpret_cast<PlayAction>(Resolve(kPlayActionNode));
        return play && controller && play(controller, path);
    }

    void PlayIncheonArmedLocomotion(void* characterController, IncheonArmedPace pace, IncheonArmedAnimation animation)
    {
        // Select the stock gun animation leaves directly so Chan.act does not pick its rifle variants.
        static constexpr const char* sharedPaths[] = {
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Idle/Loco/Anims/Default",
            "Global/Player/Locomotion/Spawn/Moveing/Walk/Loco/Anims/Gun/Aiming",
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Run/Loco/Anims/Default/Player",
        };
        // Enter the parent when switching to aim so the stock graph rebuilds its
        // weapon-specific animation and upper-body action.
        static constexpr const char* weaponPaths[] = {
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Idle/Loco",
            "Global/Player/Locomotion/Spawn/Moveing/Walk/Loco",
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Run/Loco",
        };
        static constexpr const char* riflePaths[] = {
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Idle/Loco/Anims/Default_Rifle",
            "Global/Player/Locomotion/Spawn/Moveing/Walk/Loco/Anims/Rifle/Aiming",
            "Global/Player/Locomotion/Spawn/Moveing/Strafe/Gun/Run/Loco/Anims/Default_Rifle/NPC",
        };
        static constexpr const decltype(sharedPaths)* paths[] = {&sharedPaths, &weaponPaths, &riflePaths};
        static constexpr const char* messages[] = {
            "incheon: native armed %s accepted",
            "incheon: weapon-specific aim resumed from %s",
            "incheon: native two-handed rifle aim accepted for %s",
        };
        static constexpr const char* names[] = {"standing idle", "walk", "run"};
        static std::atomic_flag logged[3][3] = {};
        if (pace < IncheonArmedPace::Idle || pace > IncheonArmedPace::Run) return;
        const auto index = static_cast<unsigned>(pace) - static_cast<unsigned>(IncheonArmedPace::Idle);
        const auto mode = static_cast<unsigned>(animation);
        if (!PlayPedestrianAction(characterController, (*paths[mode])[index])) {
            if (animation == IncheonArmedAnimation::RifleAim)
                PlayPedestrianAction(characterController, weaponPaths[index]);
            return;
        }
        if (!logged[mode][index].test_and_set(std::memory_order_relaxed))
            Log(messages[mode], names[index]);
    }

    bool IncheonArmedCowerActive(void* object)
    {
        auto* actor = static_cast<uint8_t*>(object);
        auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
        auto* tree = components ? *reinterpret_cast<uint8_t**>(components + 0x70) : nullptr;
        auto* node = tree ? *reinterpret_cast<uint8_t**>(tree + 0xD0) : nullptr;
        static const uint32_t cowerActions[] = {
            Hash32("COWER"), Hash32("COWERING"), Hash32("CROUCHCOWER"),
            Hash32("COWERINDEFINITE"), Hash32("COWERTHENFLEE"), Hash32("COWER_CROUCH"),
        };
        for (int depth = 0; node && depth < 16; ++depth) {
            const auto name = *reinterpret_cast<uint32_t*>(node + 0x28);
            if (std::find(std::begin(cowerActions), std::end(cowerActions), name) != std::end(cowerActions))
                return true;
            const auto parent = *reinterpret_cast<int64_t*>(node + 0x10);
            node = parent ? node + 0x10 + parent : nullptr;
        }
        return false;
    }

    void ServiceIncheonEscort(void* object)
    {
        if (!IsLivingSimObject(object)) return;
        auto* actor = static_cast<uint8_t*>(object);
        auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
        auto* tree = *reinterpret_cast<uint8_t**>(components + 0x70);
        auto* controller = *reinterpret_cast<uint8_t**>(components + 0x150);
        auto* node = tree ? *reinterpret_cast<uint8_t**>(tree + 0xD0) : nullptr;
        for (int level = 0; node && level < 12; ++level) {
            // A native Flee node on the reaction tree can hold a civilian in place indefinitely
            // on the custom quay. Resume the ordinary pedestrian run branch.
            if (*reinterpret_cast<uint32_t*>(node + 0x28) == 0x5C4C4933) {
                PlayPedestrianAction(controller, "Global/Pedestrian/LOCOMOTION/Spawn/Moveing/Run/Loco");
                break;
            }
            const auto parent = *reinterpret_cast<int64_t*>(node + 0x10);
            node = parent ? node + 0x10 + parent : nullptr;
        }
    }
    static constexpr Func kCopyIntention{ "Intention::operator=",
        0, 0x26A250, "40 53 48 83 EC 20 41 B8 48 03 00 00" };
    using CopyIntention = void*(__fastcall*)(void*, const void*);
    static CopyIntention gCopyIntention;
    void ReportIncheonGunfire(const float* position)
    {
        if (!IncheonWeatherEnabled() || !position) return;
        const ULONGLONG now = GetTickCount64();
        AcquireSRWLockExclusive(&gTownLock);
        auto& last = gGunfire[(gNextGunfire + gGunfire.size() - 1) % gGunfire.size()];
        if (now - last.time > 120 ||
            std::hypot(last.position[0] - position[0], last.position[1] - position[1]) > 2.f) {
            gGunfire[gNextGunfire] = {{position[0], position[1], position[2]}, now};
            gNextGunfire = (gNextGunfire + 1) % gGunfire.size();
        }
        ReleaseSRWLockExclusive(&gTownLock);
    }

    static bool CivilianMotion(uint8_t* actor, TownPedestrian& ped, float* direction, float& speed,
        std::array<float, 3>* destination = nullptr)
    {
        if (IncheonIntroActive() && ped.name == "shopkeeper") {
            direction[0] = direction[1] = direction[2] = speed = 0.f;
            return true;
        }
        auto* node = *reinterpret_cast<uint8_t**>(actor + kSimObjectTransform);
        if (!node) return false;
        const float* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
        const auto distance = [](const float* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1]); };
        if (ped.escorting) return false;
        const auto now = GetTickCount64();
        const Gunfire* nearest = nullptr;
        float radius = ped.indoor ? 55.f : 48.f;
        for (const auto& shot : gGunfire) {
            if (ped.soldier) break;
            if (!shot.time || now - shot.time > 2500 || std::abs(at[2] - shot.position[2]) > 8.f) continue;
            const float d = distance(at, shot.position.data());
            if (d < radius) { radius = d; nearest = &shot; }
        }
        if (nearest) {
            if (now >= ped.retreatUntil) {
                Log("incheon: civilian %s %s nearby gunfire", ped.name.c_str(), ped.indoor ? "hiding indoors from" : "fleeing");
                ped.escaped = ped.indoor;
                // Always prioritize the authored indoor house shelter when fleeing combat!
                std::copy_n(ped.route.shelter, 3, ped.escapeGoal.begin());
            }
            ped.retreatUntil = now + 22000;
        }
        const bool fleeing = now < ped.retreatUntil;
        if (!fleeing && ped.cowering) ped.cowering = false;
        if (gBystanderStart && now >= gBystanderStart && !fleeing) {
            const auto elapsed = now - gBystanderStart;
            const auto delay = 600 + (ped.uid % 8) * 540;
            const auto cycle = (elapsed + (ped.uid % 7) * 830) % 11500;
            if (elapsed < delay || cycle < 1250 + (ped.uid % 4) * 900) {
                direction[0] = direction[1] = direction[2] = speed = 0.f;
                return true;
            }
        }
        const float* target = fleeing ? ped.escapeGoal.data() :
            ped.outbound ? ped.route.walkTo : ped.home.data();
        if (destination) std::copy_n(target, 3, destination->begin());
        const float d = distance(at, target);
        if (!fleeing && !ped.walked && distance(at, ped.home.data()) >= 1.5f) {
            ped.walked = true;
            Log("incheon: %s %s walked its route", ped.soldier ? "patrol" : "civilian", ped.name.c_str());
        }
        constexpr float arrivalRadius = 1.15f;
        if (d < arrivalRadius) {
            if (fleeing && !ped.escaped) {
                ped.escaped = true;
                Log("incheon: civilian %s reached indoor shelter", ped.name.c_str());
            } else if (!fleeing) {
                if (ped.legsCompleted++ < 2)
                    Log("incheon: %s %s reached %s at %.2f %.2f", ped.soldier ? "patrol" : "civilian",
                        ped.name.c_str(), ped.outbound ? "routine destination" : "routine home", at[0], at[1]);
                ped.outbound = !ped.outbound;
                ped.waitUntil = now + (ped.indoor ? 4500 : 1800);
            }
        }
        speed = d < arrivalRadius || (!fleeing && now < ped.waitUntil) ? 0.f : fleeing ? 1.f : (ped.indoor ? .28f : .44f);
        // A civilian that already reached (or gave up reaching) shelter stays put and cowers.
        if (fleeing && ped.escaped) speed = 0.f;
        if (speed <= 0.f) {
            ped.progressSince = 0;
        } else if (!ped.progressSince ||
            std::hypot(at[0] - ped.progressAnchor[0], at[1] - ped.progressAnchor[1]) > .6f) {
            ped.progressAnchor = {at[0], at[1]};
            ped.progressSince = now;
        } else if (now - ped.progressSince > (fleeing ? 2200u : 3200u)) {
            // No ground covered: the way is blocked (wall, prop, closed house).
            ped.progressSince = 0;
            if (ped.blockedLegs++ < 6)
                Log("incheon: civilian %s blocked at %.2f %.2f, %s", ped.name.c_str(), at[0], at[1],
                    fleeing ? "sheltering in place" : "turning back");
            if (fleeing) {
                ped.escaped = true;
            } else {
                ped.outbound = !ped.outbound;
                ped.waitUntil = now + 2500;
            }
            speed = 0.f;
        }
        direction[0] = speed > 0.f ? (target[0] - at[0]) / d : 0.f;
        direction[1] = speed > 0.f ? (target[1] - at[1]) / d : 0.f;
        direction[2] = 0.f;
        return true;
    }

    static void* __fastcall HookCivilianIntention(void* destination, const void* intention)
    {
        alignas(16) uint8_t emFiltered[0x348];
        if (destination && intention && ExpandedMovesetsFilterIntentionCopy(destination, intention, emFiltered)) {
            return gCopyIntention(destination, emFiltered);
        }
        float direction[3], speed = 0.f;
        bool moving = false;
        if (destination && intention && IncheonWeatherEnabled()) {
            AcquireSRWLockExclusive(&gTownLock);
            const auto ped = std::find_if(gTown.begin(), gTown.end(), [destination](const TownPedestrian& entry) {
                return destination == entry.intention && *reinterpret_cast<uint32_t*>(entry.actor + 0x48) == entry.uid;
            });
            if (ped != gTown.end()) moving = CivilianMotion(ped->actor, *ped, direction, speed);
            ReleaseSRWLockExclusive(&gTownLock);
        }
        if (!moving) return gCopyIntention(destination, intention);
        // Submit directional input to the native walk and run animation tree.
        // The stock locomotion tracks move the character with the animated stride.
        alignas(16) uint8_t routed[0x348];
        memcpy(routed, intention, sizeof(routed));
        float* motion = reinterpret_cast<float*>(routed);
        for (int offset : {0, 4}) {
            motion[offset] = speed;
            memcpy(motion + offset + 1, direction, sizeof(direction));
        }
        if (speed > 0.f) memcpy(routed + 0x30, direction, sizeof(direction));
        return gCopyIntention(destination, routed);
    }

    static void SetEscortIntention(uint8_t* intention, const float* direction, float speed)
    {
        auto* motion = reinterpret_cast<float*>(intention);
        for (size_t offset : {0u, 4u}) {
            motion[offset] = speed;
            memcpy(motion + offset + 1, direction, 3 * sizeof(float));
        }
        intention[0x20] = intention[0x3C] = intention[0x4C] = 0;
        if (speed) memcpy(intention + 0x30, direction, 3 * sizeof(float));
        memset(intention + 0xA4, 0, sizeof(uint32_t)); // node request
        memset(intention + 0xB0, 0, 9 * sizeof(uint64_t)); // action requests
        memset(intention + 0xF8, 0, 548); // request charge times
        constexpr unsigned runRequest = 65592 - 65536;
        if (speed >= .65f) *reinterpret_cast<uint64_t*>(intention + 0xB0) = 1ULL << runRequest;
    }

    static std::atomic<void*> gCinematicRifleActor{nullptr};
    static std::atomic<ULONGLONG> gCinematicTriggerUntil{0};

    bool SetIncheonNativeRifleAim(void* actor, void* target)
    {
        if (!target) {
            gCinematicRifleActor.store(nullptr);
            gCinematicTriggerUntil.store(0);
        }
        auto* ai = actor ? Component(actor, kUidAIEntity) : nullptr;
        auto* targeting = actor ? Component(actor, kUidTargeting) : nullptr;
        if (!ai || !targeting || !E.tsSetTarget || !E.setObjective) return false;
        ai[kAIHostilityEnabled] = target != nullptr;
        E.setObjective(ai, target ? kObjectiveAttackTarget : 0, "sdmod::Incheon cinematic rifle");
        E.tsSetTarget(targeting, kTargetAIObjective, target);
        E.tsSetTarget(targeting, kTargetFocus, target);
        if (E.setFocus) {
            if (auto* attack = Component(actor, kUidAttackTarget))
                E.setFocus(attack, kTargetFocus, target);
        }
        if (target) gCinematicRifleActor.store(actor);
        return true;
    }

    bool PullIncheonNativeRifleTrigger(void* actor)
    {
        if (!actor || actor != gCinematicRifleActor.load()) return false;
        gCinematicTriggerUntil.store(GetTickCount64() + 180);
        return true;
    }

    bool IncheonNativeRifleCueReady() { return !gCinematicTriggerUntil.load(); }

    bool ConsumeIncheonNativeRifleCue(void* actor)
    {
        if (!actor || actor != gCinematicRifleActor.load() ||
            GetTickCount64() >= gCinematicTriggerUntil.load()) return false;
        gCinematicTriggerUntil.store(0);
        Log("incheon: native rifle action accepted Choe's cue");
        return true;
    }

    static void SetCinematicRifleIntention(uint8_t* intention, bool shoot)
    {
        constexpr float still[3]{};
        SetEscortIntention(intention, still, 0.f);
        auto* requests = reinterpret_cast<uint64_t*>(intention + 0xB0);
        requests[0] |= 1ULL << 54; // Combat
        requests[1] |= 1ULL << (73 - 64); // Aiming
        if (shoot) requests[1] |= (1ULL << (76 - 64)) | (1ULL << (77 - 64)); // PullTrigger, FireWeapon
    }

    // Preserve the action requests and aim targets produced by the AI, so the
    // action tree can select its armed walk/strafe and firing branches together.
    static void SetInfantryMotion(uint8_t* intention, const float* direction, float speed, const float* facing)
    {
        for (size_t offset : {0u, 0x10u}) {
            *reinterpret_cast<float*>(intention + offset) = speed;
            memcpy(intention + offset + 4, direction, 3 * sizeof(float));
        }
        if (facing[0] || facing[1]) {
            intention[0x20] = 1;
            const float strafe[] = {facing[0], facing[1], 0.f};
            memcpy(intention + 0x24, strafe, sizeof(strafe));
        }
    }

    void ReportIncheonInfantryShot(void* actor)
    {
        static constexpr unsigned kLogLimit = 12;
        static std::atomic<unsigned> logged{0};
        if (logged.load() >= kLogLimit || !actor) return;
        AcquireSRWLockShared(&gTownLock);
        const bool moving = std::any_of(gBattleMoves.begin(), gBattleMoves.end(),
            [actor](const BattleMove& order) { return order.combatBound && order.actor == actor && order.changedPosition; });
        ReleaseSRWLockShared(&gTownLock);
        if (moving && logged.fetch_add(1) < kLogLimit)
            Log("incheon: infantry %p fired while moving on its route", actor);
    }

    namespace {
        static bool FollowNativeInfantryWaypoint(void* actor, uint8_t* components, const float* point, float speed);
    }

    static bool StepNativeInfantryNav(const BattleMove& order, uint8_t* intention, float timestep, float speed = .62f)
    {
        auto* actor = order.actor;
        auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
        auto* nav = components ? *reinterpret_cast<uint8_t**>(components + 0x240) : nullptr;
        auto* character = components ? *reinterpret_cast<uint8_t**>(components + 0x150) : nullptr;
        if (!nav || !character || *reinterpret_cast<const uintptr_t*>(nav) != Base() + 0x176D4B8) return false;
        auto* local = *reinterpret_cast<uint8_t**>(nav + 0x98);
        auto* pedestrian = *reinterpret_cast<uint8_t**>(nav + 0xA0);
        if (!local || !pedestrian || *reinterpret_cast<const uintptr_t*>(pedestrian) != Base() + 0x176D568)
            return false;
        static constexpr Func kPathTarget{"NavModuleLocal::UpdatePathTarget", 0, 0x266A50,
            "40 53 55 48 83 EC 68 33 ED 48 8B D9"};
        static constexpr Func kDirectControl{"NavModuleLocalNone::UpdateControl", 0, 0x266760,
            "48 89 5C 24 08 57 48 83 EC 60 48 8B 41 08"};
        static const auto updateTarget = reinterpret_cast<void(__fastcall*)(void*, float)>(Resolve(kPathTarget));
        static const auto controlDirect = reinterpret_cast<void(__fastcall*)(void*)>(Resolve(kDirectControl));
        if (!updateTarget || !controlDirect) return false;

        // The authored route already checks obstacles. Use the engine's direct
        // local controller, which does not require a registered avoidance agent.
        if (!FollowNativeInfantryWaypoint(actor, components, order.destination, speed)) return false;
        updateTarget(local, timestep);
        controlDirect(local);
        auto** pedestrianMethods = *reinterpret_cast<void***>(pedestrian);
        reinterpret_cast<void(__fastcall*)(void*)>(pedestrianMethods[1])(pedestrian);

        const auto* nativeIntent = character + 0x80;
        memcpy(intention + 0x10, nativeIntent + 0x10, 0x10);
        memcpy(intention, nativeIntent, 0x10);
        static std::atomic<unsigned> samples{0};
        if (samples.load() < 12 && samples.fetch_add(1) < 12) {
            const auto* at = reinterpret_cast<const float*>(nav + 0x58);
            Log("incheon: native follower position=%.2f %.2f %.2f local=%llX targetSpeed=%.2f speed=%.2f input=%.2f",
                at[0], at[1], at[2], *reinterpret_cast<const uintptr_t*>(local) - Base(),
                *reinterpret_cast<const float*>(local + 0x94), *reinterpret_cast<const float*>(local + 0x34),
                *reinterpret_cast<const float*>(nativeIntent + 0x10));
        }
        return true;
    }

    static void __fastcall HookEscortLocomotion(void* controller, float timestep)
    {
        if (ExpandedMovesetsApplyIntention(controller, timestep)) {
            gUpdateActionController(controller, timestep);
            return;
        }
        if (InfantryAIApplyIntention(controller, timestep)) {
            gUpdateActionController(controller, timestep);
            return;
        }
        // Apply the path just before Pedestrian.act consumes the intention. The ambient AI
        // controller can overwrite movement and requests after SetIntention returns.
        if (IncheonWeatherEnabled()) {
            auto* intention = static_cast<uint8_t*>(controller) + 0x158;
            BattleMove townOrder{};
            AcquireSRWLockExclusive(&gTownLock);
            const auto routine = std::find_if(gTown.begin(), gTown.end(), [intention](const TownPedestrian& entry) {
                return entry.intention == intention && !entry.escorting &&
                    *reinterpret_cast<uint32_t*>(entry.actor + 0x48) == entry.uid;
            });
            if (routine != gTown.end() && IsLivingSimObject(routine->actor)) {
                ++routine->actionUpdates;
                float direction[3], speed;
                std::array<float, 3> destination{};
                if (CivilianMotion(routine->actor, *routine, direction, speed, &destination)) {
                    SetEscortIntention(intention, direction, speed);
                    auto* components = *reinterpret_cast<uint8_t**>(routine->actor + 0x68);
                    if (auto* character = *reinterpret_cast<uint8_t**>(components + 0x150))
                        SetEscortIntention(character + 0x80, direction, speed);
                    if (speed > 0.f) townOrder = {static_cast<uint8_t*>(controller), routine->actor, routine->uid,
                        {destination[0], destination[1], destination[2]}, speed >= .65f ? 2.2f : 1.1f};
                }
            }
            ReleaseSRWLockExclusive(&gTownLock);
            if (townOrder.actor) StepNativeInfantryNav(townOrder, intention, timestep, townOrder.speed);
            AcquireSRWLockShared(&gTownLock);
            if (IncheonIntroActive()) {
                for (auto* object : gCinematicActors) {
                    if (!object || !IsLivingSimObject(object)) continue;
                    auto* actor = static_cast<uint8_t*>(object);
                    auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
                    auto* tree = components ? *reinterpret_cast<uint8_t**>(components + 0x70) : nullptr;
                    if (tree && tree + 0xC0 == controller) {
                        ReleaseSRWLockShared(&gTownLock);
                        if (object == gCinematicRifleActor.load()) {
                            const bool shoot = GetTickCount64() < gCinematicTriggerUntil.load();
                            SetCinematicRifleIntention(intention, shoot);
                            if (auto* character = *reinterpret_cast<uint8_t**>(components + 0x150))
                                SetCinematicRifleIntention(character + 0x80, shoot);
                            gUpdateActionController(controller, timestep);
                        }
                        return;
                    }
                }
            }
            const auto ped = std::find_if(gTown.begin(), gTown.end(), [intention](const TownPedestrian& entry) {
                return entry.intention == intention && entry.escorting;
            });
            if (ped != gTown.end() && *reinterpret_cast<uint32_t*>(ped->actor + 0x48) == ped->uid &&
                IsLivingSimObject(ped->actor)) {
                auto* node = *reinterpret_cast<uint8_t**>(ped->actor + kSimObjectTransform);
                if (node) {
                    const auto* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                    const float dx = ped->escortTarget[0] - at[0], dy = ped->escortTarget[1] - at[1];
                    const float distance = std::hypot(dx, dy);
                    const float speed = distance > .7f ? 1.f : 0.f;
                    const float direction[] = {speed ? dx / distance : 0.f, speed ? dy / distance : 0.f, 0.f};
                    SetEscortIntention(intention, direction, speed);
                    // ActionRequestCondition reads the character controller's own intention,
                    // while locomotion tracks also use the copy in the action tree component.
                    auto* components = *reinterpret_cast<uint8_t**>(ped->actor + 0x68);
                    auto* characterController = *reinterpret_cast<uint8_t**>(components + 0x150);
                    if (characterController) SetEscortIntention(characterController + 0x80, direction, speed);
                }
            }
            const auto move = std::find_if(gBattleMoves.begin(), gBattleMoves.end(),
                [controller](const BattleMove& order) { return order.controller == controller; });
            if (move != gBattleMoves.end() && *reinterpret_cast<uint32_t*>(move->actor + 0x48) == move->uid) {
                const BattleMove order = *move;
                ReleaseSRWLockShared(&gTownLock);
                if (order.nativeRoute && StepNativeInfantryNav(order, intention, timestep, order.speed)) {
                    gUpdateActionController(controller, timestep);
                    return;
                }
                if (order.authoredPatrol && IncheonIntroActive()) return;
                auto* node = *reinterpret_cast<uint8_t**>(order.actor + kSimObjectTransform);
                if (node) {
                    const auto* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                    const float x = order.destination[0] - at[0], y = order.destination[1] - at[1];
                    const float distance = std::hypot(x, y);
                    if (distance > .65f) {
                        const float direction[] = {x / distance, y / distance, 0.f};
                        if (order.combatBound) SetInfantryMotion(intention, direction, order.speed, order.facing);
                        else SetEscortIntention(intention, direction, order.speed);
                        auto* components = *reinterpret_cast<uint8_t**>(order.actor + 0x68);
                        auto* character = components ? *reinterpret_cast<uint8_t**>(components + 0x150) : nullptr;
                        if (character && order.combatBound)
                            SetInfantryMotion(character + 0x80, direction, order.speed, order.facing);
                        else if (character) SetEscortIntention(character + 0x80, direction, order.speed);
                    }
                }
                gUpdateActionController(controller, timestep);
                return;
            }
            ReleaseSRWLockShared(&gTownLock);
        }
        gUpdateActionController(controller, timestep);
    }

    static void __fastcall HookEscortPhysics(uint8_t* physics, float timestep)
    {
        auto* actor = *reinterpret_cast<uint8_t**>(physics + 0x28);
        float velocity[2]{};
        bool following = false;
        if (actor && ExpandedMovesetsApplyPhysics(physics, timestep, velocity)) {
            following = true;
        }
        if (!following && actor && IncheonWeatherEnabled() && (physics[0x19C] & 1)) {
            AcquireSRWLockShared(&gTownLock);
            const auto ped = std::find_if(gTown.begin(), gTown.end(), [actor](const TownPedestrian& entry) {
                return actor == entry.actor && entry.escorting &&
                    *reinterpret_cast<uint32_t*>(actor + 0x48) == entry.uid;
            });
            if (ped != gTown.end() && IsLivingSimObject(actor)) {
                auto* node = *reinterpret_cast<uint8_t**>(actor + kSimObjectTransform);
                if (node) {
                    const auto* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                    const float dx = ped->escortTarget[0] - at[0], dy = ped->escortTarget[1] - at[1];
                    const float distance = std::hypot(dx, dy);
                    if (distance > .7f) {
                        const float speed = (std::min)(1.8f, distance);
                        velocity[0] = dx * speed / distance;
                        velocity[1] = dy * speed / distance;
                        following = true;
                    }
                }
            }
            if (!following && IncheonIntroActive()) {
                // Patrol walk clips already carry about 1.2 m/s of root motion.
                // Only Yun's individually scripted movement uses the extra physics input.
                const BattleMove* order = gCinematicWalk.actor == actor &&
                    gCinematicWalk.uid == *reinterpret_cast<uint32_t*>(actor + 0x48) ? &gCinematicWalk : nullptr;
                if (order && IsLivingSimObject(actor)) {
                    auto* node = *reinterpret_cast<uint8_t**>(actor + kSimObjectTransform);
                    if (node) {
                        const auto* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                        const float x = order->destination[0] - at[0], y = order->destination[1] - at[1];
                        const float distance = std::hypot(x, y);
                        if (distance > .12f) {
                            // One persistent walking loop, with ground contact and collisions
                            // handled by the native character controller.
                            const float step = (std::min)(order->speed, distance * 2.0f);
                            velocity[0] = x * step / distance;
                            velocity[1] = y * step / distance;
                            following = true;
                        }
                    }
                }
            }
            if (!following && !IncheonIntroActive() && IncheonWalkPoseReady()) {
                const auto move = std::find_if(gBattleMoves.begin(), gBattleMoves.end(),
                    [actor](const BattleMove& order) { return order.combatBound && !order.nativeRoute && order.actor == actor; });
                if (move != gBattleMoves.end() && move->uid == *reinterpret_cast<uint32_t*>(actor + 0x48) &&
                    IsLivingSimObject(actor)) {
                    if (const auto* node = *reinterpret_cast<uint8_t**>(actor + kSimObjectTransform)) {
                        const auto* at = reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3];
                        const float x = move->destination[0] - at[0], y = move->destination[1] - at[1];
                        const float distance = std::hypot(x, y);
                        if (distance > .65f) {
                            // The walk pose is driven by the resulting movement after Havok
                            // resolves collisions, while the upper body keeps firing.
                            const float speed = (std::min)(1.40f, distance);
                            velocity[0] = speed * x / distance;
                            velocity[1] = speed * y / distance;
                            following = true;
                        }
                    }
                }
            }
            ReleaseSRWLockShared(&gTownLock);
        }
        if (!following && actor && (physics[0x19C] & 1) && InfantryAIApplyPhysics(physics, timestep, velocity)) {
            following = true;
        }
        if (!following) {
            gUpdateCharacterPhysics(physics, timestep);
            return;
        }
        // Add horizontal steering through Havok. Preserve the engine's vertical velocity,
        // collision, and the running stance selected by the pedestrian action controller.
        auto* additive = reinterpret_cast<float*>(physics + 0x1A0);
        const float previous[] = {additive[0], additive[1]};
        additive[0] += velocity[0];
        additive[1] += velocity[1];
        gUpdateCharacterPhysics(physics, timestep);
        additive[0] = previous[0];
        additive[1] = previous[1];
    }

    static constexpr int kLoadTimeoutFrames = 1800; // ~30 s at 60 fps

    template <class T> static void Bind(T& out, const Func& f) { out = reinterpret_cast<T>(Resolve(f)); }

    // ---- settings ------------------------------------------------------------------------------
    static bool IniStr(const std::string& file, const char* sec, const char* key, std::string& out)
    {
        char b[256];
        GetPrivateProfileStringA(sec, key, "\x01", b, sizeof(b), file.c_str());
        if (b[0] == '\x01') return false; // key absent
        out = b;
        return true;
    }

    // apply the keys present in one ini section onto cfg
    static void ApplyKeys(NpcCfg& c, const std::string& file, const char* sec)
    {
        std::string v;
        if (IniStr(file, sec, "character", v) && !v.empty()) c.character = v;
        if (IniStr(file, sec, "weapon", v)) c.weapon = v;
        if (IniStr(file, sec, "faction", v)) c.faction = v;
        if (IniStr(file, sec, "objective", v)) c.objective = (v.empty() || _stricmp(v.c_str(), "none") == 0) ? -1 : kObjectiveAttackTarget;
        if (IniStr(file, sec, "objective_id", v)) { int n = atoi(v.c_str()); if (n >= 0 && n < kNumObjectives) c.objective = n; }
        if (IniStr(file, sec, "attack_player", v)) c.attackFocus = atoi(v.c_str()) != 0;
        if (IniStr(file, sec, "force_hostile", v)) c.forceHostile = atoi(v.c_str()) != 0;
    }

    static std::string FullPath(const std::string& rel)
    {
        char full[MAX_PATH];
        GetFullPathNameA(rel.c_str(), MAX_PATH, full, nullptr);
        return full;
    }

    static void ApplyUserOverrides(NpcCfg& c) { ApplyKeys(c, FullPath("sdmod\\sdmod.ini"), "npc"); }

    // mod.ini [npc.<name>] of every mod in sdmod\mods\* (same discovery as mods.cc)
    static void DiscoverModNpcs()
    {
        gModNpcs.clear();
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA("sdmod\\mods\\*", &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            std::string ini = FullPath(std::string("sdmod\\mods\\") + fd.cFileName + "\\mod.ini");
            static char secs[16384];
            if (!GetPrivateProfileStringA(nullptr, nullptr, "", secs, sizeof(secs), ini.c_str())) continue;
            for (const char* s = secs; *s; s += strlen(s) + 1) {
                if (_strnicmp(s, "npc.", 4) != 0) continue;
                NpcCfg c;
                c.name = std::string(fd.cFileName) + "." + (s + 4);
                c.label = s + 4;
                IniStr(ini, s, "label", c.label);
                ApplyKeys(c, ini, s);
                if (c.character.empty()) { Log("npc: %s [%s] has no character=", fd.cFileName, s); continue; }
                Log("npc: registered %s: %s, weapon %s, objective %d, faction %s, focus %d", c.name.c_str(), c.character.c_str(),
                    c.weapon.empty() ? "-" : c.weapon.c_str(), c.objective, c.faction.empty() ? "(set's own)" : c.faction.c_str(), c.attackFocus);
                gModNpcs.push_back(c);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    bool InstallNpcSpawn()
    {
        InstallIncheonWalkPose();
        if (void* address = Resolve(kCopyIntention)) {
            if (MH_CreateHook(address, reinterpret_cast<void*>(&HookCivilianIntention),
                    reinterpret_cast<void**>(&gCopyIntention)) == MH_OK && MH_EnableHook(address) == MH_OK)
                Log("incheon: civilian locomotion ready");
        }
        if (void* address = Resolve(kUpdateActionController)) {
            if (MH_CreateHook(address, reinterpret_cast<void*>(&HookEscortLocomotion),
                    reinterpret_cast<void**>(&gUpdateActionController)) == MH_OK && MH_EnableHook(address) == MH_OK)
                Log("incheon: escort locomotion ready");
        }
        if (void* address = Resolve(kUpdateCharacterPhysics)) {
            if (MH_CreateHook(address, reinterpret_cast<void*>(&HookEscortPhysics),
                    reinterpret_cast<void**>(&gUpdateCharacterPhysics)) == MH_OK && MH_EnableHook(address) == MH_OK)
                Log("incheon: escort physical steering ready");
        }
        Bind(E.ormInstance, kOrmInstance);
        Bind(E.preload, kPreLoad);
        Bind(E.isLoaded, kIsLoaded);
        Bind(E.release, kRelease);
        Bind(E.spawnXform, SpawnObjectSetXform); // engine.hh, GOG 0x5B73A0
        Bind(E.spawnPrio, kSpawnPrio);
        Bind(E.find, FindPropertySet);           // engine.hh, GOG 0x1F5620
        Bind(E.psmInstance, kPsmInstance);
        Bind(E.aquire, kAquire);
        Bind(E.suspend, kSuspend);
        Bind(E.changeStatus, kChangeStatus);
        Bind(E.factionInstance, kFactionInstance);
        Bind(E.setFaction, kSetFaction);
        Bind(E.getComp, kGetComponent);
        Bind(E.setMotion, kSetMotionType);
        Bind(E.equip, kEquip);
        Bind(E.setFocus, kSetDesiredTarget);
        Bind(E.setObjective, kSetObjective);
        Bind(E.tsSetTarget, kTsSetTarget);
        if (E.tsSetTarget) {
            auto* target = reinterpret_cast<void*>(E.tsSetTarget);
            if (MH_CreateHook(target, reinterpret_cast<void*>(&FilterIncheonTarget),
                    reinterpret_cast<void**>(&E.tsSetTarget)) == MH_OK) MH_EnableHook(target);
        }
        static constexpr Func addBlip{"Attach actor minimap blip", 0, 0x522640,
            "48 8B C4 57 48 83 EC 70 48 C7 40 B8 FE FF FF FF"};
        if (auto* site = Resolve(addBlip)) {
            if (MH_CreateHook(site, reinterpret_cast<void*>(&FilterIncheonPoliceBlip),
                    reinterpret_cast<void**>(&gAddActorBlip)) == MH_OK) MH_EnableHook(site);
        }
        E.ready = E.ormInstance && E.preload && E.isLoaded && E.release && E.spawnXform && E.find && E.getComp;
        Log("npc spawn: %s (ownership %s, faction %s, weapon %s, objective %s, focus %s)",
            E.ready ? "ready" : "UNAVAILABLE",
            (E.psmInstance && E.aquire && E.suspend && E.changeStatus) ? "ok" : "off",
            (E.factionInstance && E.setFaction) ? "ok" : "off",
            (E.spawnPrio && E.setMotion && E.equip) ? "ok" : "off",
            (E.setObjective && E.tsSetTarget) ? "ok" : "off",
            E.setFocus ? "ok" : "off");
        DiscoverModNpcs();
        return E.ready;
    }

    static uint8_t* Component(void* so, uint32_t uidRva)
    {
        uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + uidRva);
        if (!so || !E.getComp || uid == 0xFFFFFFFFu) return nullptr; // type not registered yet
        return E.getComp(so, uid);
    }

    // ---- faction (per NPC) -----------------------------------------------------------------------
    static void SetIncheonFactionStandings(bool active)
    {
        if (active == gIncheonStandingsSaved) return;
        auto* fi = E.factionInstance ? static_cast<uint32_t*>(E.factionInstance()) : nullptr;
        if (!fi) return;
        auto& alliedToCivilians = fi[kFactionIncheonAllied * kNumFactions + kFactionInnocent];
        auto& civiliansToAllied = fi[kFactionInnocent * kNumFactions + kFactionIncheonAllied];
        auto& alliedToHostiles = fi[kFactionIncheonAllied * kNumFactions + kFactionIncheonHostile];
        auto& hostilesToAllied = fi[kFactionIncheonHostile * kNumFactions + kFactionIncheonAllied];
        if (active) {
            gIncheonPreviousStandings[2] = alliedToHostiles;
            gIncheonPreviousStandings[3] = hostilesToAllied;
            alliedToHostiles = hostilesToAllied = kStandingHostile;
            gIncheonPreviousStandings[0] = alliedToCivilians;
            gIncheonPreviousStandings[1] = civiliansToAllied;
            alliedToCivilians = civiliansToAllied = kStandingIndifferent;
        } else {
            alliedToCivilians = gIncheonPreviousStandings[0];
            civiliansToAllied = gIncheonPreviousStandings[1];
            alliedToHostiles = gIncheonPreviousStandings[2];
            hostilesToAllied = gIncheonPreviousStandings[3];
        }
        gIncheonStandingsSaved = active;
    }

    bool IsIncheonAlliedActor(void* actor)
    {
        const auto* props = actor ? Component(actor, kUidCharProps) : nullptr;
        return props && *reinterpret_cast<const uint32_t*>(props + kCharPropsFaction) == kFactionIncheonAllied;
    }

    bool IsIncheonHostileActor(void* actor)
    {
        const auto* props = actor ? Component(actor, kUidCharProps) : nullptr;
        if (!props) return false;
        const auto fac = *reinterpret_cast<const uint32_t*>(props + kCharPropsFaction);
        return fac == 32 || fac == 13; // HOSTILE_SPECIAL_1 (32) or TRIAD_DOGBOYS (13)
    }

    bool IsIncheonAlliedFireAtCivilian(void* shooter, void* victim)
    {
        if (!IncheonWeatherEnabled() || !shooter || !victim) return false;
        const auto* to = Component(victim, kUidCharProps);
        return to && IsIncheonAlliedActor(shooter) &&
            *reinterpret_cast<const uint32_t*>(to + kCharPropsFaction) == kFactionInnocent;
    }

    static void __fastcall FilterIncheonTarget(void* targeting, uint32_t type, void* target)
    {
        if (target && IncheonSessionActive() && !IncheonIntroActive() &&
            (type == kTargetFocus || type == kTargetAttacking || type == kTargetPhysical || type == kTargetAIObjective)) {
            auto* holder = *reinterpret_cast<void**>(static_cast<uint8_t*>(targeting) + 0x28);
            auto* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
            if (holder && holder == player && type != kTargetAIObjective) {
                if (IsIncheonAlliedActor(target)) target = nullptr;
            } else if (IsIncheonAlliedFireAtCivilian(holder, target)) {
                target = nullptr;
            }
        }
        E.tsSetTarget(targeting, type, target);
    }

    static void SetupFaction(void* so, const NpcCfg& c)
    {
        auto* fi = E.factionInstance ? reinterpret_cast<uint32_t*>(E.factionInstance()) : nullptr;
        if (!c.faction.empty()) {
            if (fi && E.setFaction) {
                qSymbol fac{ Hash32(c.faction.c_str()) };
                E.setFaction(fi, so, &fac); // what the Encounter does with EncounterFactionClass
                Log("npc: SetFaction(%s)", c.faction.c_str());
            } else Log("npc: SetFaction unavailable; faction=%s ignored", c.faction.c_str());
        }
        uint8_t* cp = Component(so, kUidCharProps);
        if (!cp || !fi) { Log("npc: no CharacterProperties component / FactionInterface; standings not checked"); return; }
        int f = static_cast<int>(*reinterpret_cast<uint32_t*>(cp + kCharPropsFaction));
        if (f <= 0 || f >= kNumFactions) { Log("npc: faction enum %d out of range", f); return; }
        uint32_t& toPlayer = fi[f * kNumFactions + kFactionPlayer];
        uint32_t& fromPlayer = fi[kFactionPlayer * kNumFactions + f];
        Log("npc: faction %d (13 = TRIAD_DOGBOYS, 32 = HOSTILE_SPECIAL_1): standing to PLAYER %u, PLAYER to it %u (0 allied, 1 indifferent, 2 hostile, 3 scared)",
            f, toPlayer, fromPlayer);
        if (toPlayer != kStandingHostile && c.forceHostile) {
            toPlayer = fromPlayer = kStandingHostile; // global, whole faction (SDK inline SetStanding)
            Log("npc: force_hostile: faction %d <-> PLAYER set to HOSTILE (global)", f);
        }
    }

    // ---- engage the player: the encounter's attack objective ------------------------------------
    static void Engage(void* so, uint8_t* ai, const NpcCfg& c)
    {
        void* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        if (!player) { Log("npc: no local player to engage"); return; }
        if (c.objective >= 0) {
            uint8_t* ts = Component(so, kUidTargeting);
            if (!E.setObjective || !E.tsSetTarget || !ts) {
                Log("npc: WARNING objective not set (API %d, TargetingSystem %p)", E.setObjective && E.tsSetTarget, ts);
            } else {
                // HandleOnFootSpawnPost
                *reinterpret_cast<float*>(ai + kAIRange0) = 1000.0f;
                *reinterpret_cast<float*>(ai + kAIRange1) = 1000.0f;
                E.setObjective(ai, c.objective, "sdmod::npcspawn");
                // HandleHeatLevelChange / Mthd_set_objective_and_actor
                E.tsSetTarget(ts, kTargetAIObjective, player);
                Log("npc: objective %d (1 = ATTACK_TARGET) at the player; ai objective now %d", c.objective, *reinterpret_cast<int*>(ai + kAIObjective));
            }
        }
        if (c.attackFocus || c.objective == kObjectiveAttackTarget) {
            uint8_t* tc = Component(so, kUidAttackTarget);
            if (tc && E.setFocus) { E.setFocus(tc, kTargetFocus, player); Log("npc: desired target FOCUS = player"); }
            else Log("npc: attack_player: component/API unavailable");
        }
    }

    static const float* LiveScenePosition(void* actor)
    {
        if (!IsLivingSimObject(actor)) return nullptr;
        auto* node = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + kSimObjectTransform);
        return node ? reinterpret_cast<const qMatrix44*>(node + kTransformWorld)->m[3] : nullptr;
    }

    struct PerimeterPatrol {
        const char* name;
        float points[4][3];
        unsigned waypoint;
        bool walking = false;
    };
    static ULONGLONG gPatrolStart, gPatrolHandoff;
    static PerimeterPatrol gPerimeterPatrols[] = {
        {"perimeter_west_a", {{-937,-872,4.2f},{-937,-858,4.2f},{-934,-858,4.2f},{-934,-872,4.2f}}, 1},
        {"perimeter_west_b", {{-937,-875,4.2f},{-937,-861,4.2f},{-934,-861,4.2f},{-934,-875,4.2f}}, 1},
        {"perimeter_south_a", {{-907,-873,4.2f},{-892,-873,4.2f},{-892,-871,4.2f},{-907,-871,4.2f}}, 1},
        {"perimeter_south_b", {{-910,-873,4.2f},{-895,-873,4.2f},{-895,-871,4.2f},{-910,-871,4.2f}}, 1},
        {"perimeter_north_a", {{-929,-844,4.2f},{-910,-844,4.2f},{-910,-847,4.2f},{-929,-847,4.2f}}, 1},
        {"perimeter_north_b", {{-931,-844,4.2f},{-912,-844,4.2f},{-912,-847,4.2f},{-931,-847,4.2f}}, 1},
        {"perimeter_east_a", {{-882,-863,4.2f},{-882,-851,4.2f},{-886,-851,4.2f},{-886,-863,4.2f}}, 1},
        {"perimeter_east_b", {{-882,-866,4.2f},{-882,-854,4.2f},{-886,-854,4.2f},{-886,-866,4.2f}}, 1},
    };

    static void ServiceIntroPatrols()
    {
        static ULONGLONG next;
        const auto now = GetTickCount64();
        if (now < next) return;
        next = now + 250;
        std::vector<BattleMove> moves;
        if (!gPatrolStart) gPatrolStart = now;
        static constexpr ULONGLONG startDelay[] = {250, 1540, 820, 2610, 490, 2050, 1120, 3260};
        // Both resident clips travel at about 1.2 m/s, with different stride cycles.
        static constexpr uint32_t walkClips[] = {0x78D28019, 0x7C139DAE};
        for (size_t index = 0; index < _countof(gPerimeterPatrols); ++index) {
            auto& patrol = gPerimeterPatrols[index];
            auto* actor = static_cast<uint8_t*>(IncheonSceneActor(patrol.name));
            const auto* at = LiveScenePosition(actor);
            if (!at) continue;
            auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
            auto* tree = components ? *reinterpret_cast<uint8_t**>(components + 0x70) : nullptr;
            if (!tree) continue;
            const auto* goal = patrol.points[patrol.waypoint];
            if (std::hypot(at[0] - goal[0], at[1] - goal[1]) < 1.f) {
                patrol.waypoint = (patrol.waypoint + 1) % _countof(patrol.points);
                goal = patrol.points[patrol.waypoint];
                IncheonFaceActor(actor, goal);
                Log("incheon: %s reached patrol waypoint %u", patrol.name, patrol.waypoint);
            }
            if (!patrol.walking) {
                if (now - gPatrolStart < startDelay[index]) continue;
                IncheonFaceActor(actor, goal);
                patrol.walking = PlayIncheonActorAnimation(actor, walkClips[index % _countof(walkClips)], .22f, true) ||
                    PlayIncheonActorAnimation(actor, 0x78D28019, .22f, true);
                if (patrol.walking) Log("incheon: %s started native patrol walk", patrol.name);
            }
            if (patrol.walking) moves.push_back({tree + 0xC0, actor, *reinterpret_cast<uint32_t*>(actor + 0x48),
                {goal[0], goal[1], goal[2]}, 0.f, true});
        }
        AcquireSRWLockExclusive(&gTownLock);
        gBattleMoves.swap(moves);
        ReleaseSRWLockExclusive(&gTownLock);
    }

    static constexpr float kBattleCover[][3] = {
        {-924.96f,-870.10f,4.2f}, {-924.96f,-871.18f,4.2f},
        {-925.33f,-867.72f,4.2f}, {-920.55f,-855.4f,4.2f},
        {-918.05f,-855.4f,4.2f}, {-947.0f,-863.0f,4.2f},
        {-909.5f,-876.7f,4.2f}, {-920.0f,-875.3f,4.2f},
    };

    using BattlePoint = std::array<float, 3>;
    static std::vector<BattlePoint> gIncheonBattlePaths;
    static std::vector<BattlePoint> gIncheonCoverSpots;
    static std::vector<BattlePoint> gIncheonSandbagSpots;

    const std::vector<BattlePoint>& IncheonSandbagCoverSpots() { return gIncheonSandbagSpots; }

    void SetIncheonBattlePaths(std::vector<BattlePoint> points)
    {
        gIncheonBattlePaths = std::move(points);
        if (!gIncheonBattlePaths.empty())
            Log("incheon: loaded %zu island infantry navigation points", gIncheonBattlePaths.size());
    }

    void AddIncheonCoverSpot(const float* position, bool sandbag)
    {
        if (!position) return;
        // Deduplicate spots within 1.2m of each other
        for (const auto& existing : gIncheonCoverSpots) {
            if (std::hypot(existing[0] - position[0], existing[1] - position[1]) < 1.2f &&
                std::abs(existing[2] - position[2]) < 1.2f) return;
        }
        gIncheonCoverSpots.push_back({position[0], position[1], position[2]});
        if (sandbag) gIncheonSandbagSpots.push_back(gIncheonCoverSpots.back());
    }

    // The quay extends beyond the shipping navigation mesh. Intersections and
    // building corners form a small local graph, with each link checked against
    // the current collision scene before an infantryman commits to it.
    static constexpr BattlePoint kQuayPaths[] = {
        {-936,-879,4.20f}, {-936,-867,4.20f}, {-936,-856,4.20f}, {-936,-847,4.20f},
        {-926,-880,4.20f}, {-926,-875,4.20f}, {-926,-862,4.20f}, {-926,-850,4.20f},
        {-919,-878,4.20f}, {-919,-868,4.20f}, {-919,-860,4.20f}, {-919,-847,4.20f},
        {-909,-876,4.20f}, {-909,-867,4.20f}, {-909,-862,4.20f}, {-906,-847,4.20f},
        {-897,-877,5.26f}, {-897,-867,5.26f}, {-897,-857,5.26f}, {-897,-847,5.26f},
        {-888,-876,7.18f}, {-888,-867,7.18f}, {-888,-857,7.18f}, {-888,-847,7.18f},
        {-879,-876,9.09f}, {-879,-867,9.09f}, {-879,-857,9.09f}, {-879,-847,9.09f},
        {-951,-883,4.20f}, {-951,-899,4.20f}, {-951,-915,4.20f}, {-951,-931,4.20f},
        {-935,-883,4.20f}, {-935,-899,4.20f}, {-935,-915,4.20f}, {-935,-931,4.20f},
        {-918,-886,4.20f}, {-918,-902,4.20f}, {-918,-918,4.20f}, {-918,-934,4.20f},
        {-902,-887,4.20f}, {-902,-903,4.20f}, {-902,-919,4.20f}, {-902,-935,4.20f},
        {-886,-891,7.60f}, {-886,-907,7.60f}, {-886,-923,7.60f}, {-886,-939,7.60f},
        {-870,-893,10.32f}, {-870,-909,10.32f}, {-870,-925,10.32f}, {-870,-941,10.32f},
        {-854,-895,10.32f}, {-854,-911,10.32f}, {-854,-927,10.32f}, {-854,-941,10.32f},
        {-899,-951,4.84f}, {-885,-951,7.81f}, {-873,-951,10.32f},
        {-899,-967,4.84f}, {-885,-967,7.81f}, {-873,-967,10.32f},
        {-886,-971,7.60f}, {-870,-971,10.32f}, {-854,-971,10.32f},
        {-886,-987,7.60f}, {-870,-987,10.32f}, {-854,-987,10.32f}, {-838,-987,10.32f},
        {-886,-1003,7.60f}, {-870,-1003,10.32f}, {-854,-1003,10.32f}, {-838,-1003,10.32f},
    };

    static float QuayDistance(const float* from, const float* to)
    {
        return std::hypot(to[0] - from[0], to[1] - from[1]);
    }

    static bool WalkableQuayLink(const float* from, const float* to)
    {
        const float distance = QuayDistance(from, to);
        if (distance < .3f) return true;
        if (std::abs(from[2] - to[2]) > (std::min)(3.5f, (std::max)(.85f, distance * .24f))) return false;
        const float nx = (to[1] - from[1]) / distance, ny = (from[0] - to[0]) / distance;
        for (const float side : {-.38f, .38f}) {
            const float a[] = {from[0] + nx * side, from[1] + ny * side, from[2] + .65f};
            const float b[] = {to[0] + nx * side, to[1] + ny * side, to[2] + .65f};
            if (IncheonCoverTrace(a, b)) return false;
        }
        if (!gIncheonBattlePaths.empty()) {
            // A clear line can still cross a gap in the deck or cut across a steep bank.
            const int samples = static_cast<int>(std::ceil(distance / 2.f));
            for (int i = 0; i <= samples; ++i) {
                const float t = static_cast<float>(i) / samples;
                const float at[] = {from[0] + (to[0] - from[0]) * t,
                    from[1] + (to[1] - from[1]) * t, from[2] + (to[2] - from[2]) * t};
                float ground = 0.f;
                if (!IncheonGroundHeight(at, ground) || std::abs(ground - at[2]) > .85f) return false;
            }
        }
        return true;
    }

    static std::vector<BattlePoint> BuildQuayPath(const float* origin, const float* goal)
    {
        if (WalkableQuayLink(origin, goal)) return {{goal[0], goal[1], goal[2]}};
        const auto* points = gIncheonBattlePaths.empty() ? kQuayPaths : gIncheonBattlePaths.data();
        const size_t count = gIncheonBattlePaths.empty() ? _countof(kQuayPaths) : gIncheonBattlePaths.size();
        const size_t finish = count;
        const size_t start = count + 1;
        constexpr float unreachable = 1.e6f;
        std::vector<float> cost(count + 2, unreachable);
        std::vector<int> previous(count + 2, -1);
        std::vector<uint8_t> visited(count + 2);
        cost[start] = 0.f;
        const auto point = [&](size_t i) -> const float* {
            return i == start ? origin : i == finish ? goal : points[i].data();
        };
        for (size_t visit = 0; visit <= start; ++visit) {
            size_t current = count + 2;
            float best = unreachable;
            for (size_t i = 0; i <= start; ++i) {
                if (visited[i] || cost[i] == unreachable) continue;
                const float score = cost[i] + QuayDistance(point(i), goal);
                if (score < best) { best = score; current = i; }
            }
            if (current == finish || current > start) break;
            visited[current] = true;
            for (size_t i = 0; i <= finish; ++i) {
                if (visited[i]) continue;
                const float leg = QuayDistance(point(current), point(i));
                if (leg > 19.f || cost[current] + leg >= cost[i] ||
                    !WalkableQuayLink(point(current), point(i))) continue;
                cost[i] = cost[current] + leg;
                previous[i] = static_cast<int>(current);
            }
        }
        if (previous[finish] < 0) return {};
        std::vector<BattlePoint> path;
        for (int i = static_cast<int>(finish); i != static_cast<int>(start); i = previous[i]) {
            const auto* p = point(i);
            path.push_back({p[0], p[1], p[2]});
        }
        std::reverse(path.begin(), path.end());
        return path;
    }

    // Next road-junction waypoint on the way from `from` to `goal` over the scenario's
    // [infantry_navigation] graph. False when the straight line is walkable or no route exists.
    // Used by infantryai.cc when the Havok path search gives up on a route.
    bool IncheonWaypointStep(const float* from, const float* goal, float* out)
    {
        if (!from || !goal || !out || gIncheonBattlePaths.empty()) return false;
        const auto path = BuildQuayPath(from, goal);
        if (path.size() < 2) return false;
        std::copy_n(path.front().data(), 3, out);
        return true;
    }

    static int PickBoundPosition(const float* from, const float* enemy, const std::vector<uint8_t>& reserved,
        bool allied, uint8_t role, bool currentSight, bool wounded, int badCover, BattlePoint& spot)
    {
        if (!enemy) return -2;
        const float currentDistance = QuayDistance(from, enemy);
        const float toEnemyX = currentDistance > .1f ? (enemy[0] - from[0]) / currentDistance : 1.f;
        const float toEnemyY = currentDistance > .1f ? (enemy[1] - from[1]) / currentDistance : 0.f;
        const float threat[] = {enemy[0], enemy[1], enemy[2] + 1.25f};
        // Role-based ideal engagement distances: SMG flankers push closer, rifles/LMGs anchor mid-long range
        const float idealRange = role == 1 ? 14.f : (role == 2 ? 26.f : 21.f);
        const float minRange = role == 1 ? 6.f : 9.f;
        const float maxMove = role == 1 ? 28.f : 24.f;
        int selected = -2;
        float best = -100.f;
        const auto consider = [&](const float* point, int coverIndex) {
            if (coverIndex >= 0 && coverIndex == badCover) return;
            const float movement = QuayDistance(from, point), range = QuayDistance(enemy, point);
            if (movement < 2.2f || movement > maxMove || range < minRange || std::abs(from[2] - point[2]) > 3.2f) return;
            if (!allied && std::hypot(point[0] + 925.4f, point[1] + 871.0f) < 7.5f) return;
            float groundZ = 0.f;
            if (!IncheonGroundHeight(point, groundZ) || std::abs(groundZ - point[2]) > .45f) return;
            const float low[] = {point[0], point[1], point[2] + .68f};
            const float high[] = {point[0], point[1], point[2] + 1.52f};
            const bool cover = IncheonCoverTrace(low, threat);
            const bool visible = !IncheonCoverTrace(high, threat);
            if (!wounded && !visible && (!cover || currentSight) && range >= currentDistance - 4.f) return;
            if (!cover && currentSight && currentDistance < idealRange + 4.f && range >= currentDistance - 3.f && !wounded) return;
            // Lateral flanking bonus for SMG/assault and riflemen (reward perpendicular angles off current line)
            const float mvX = (point[0] - from[0]) / movement, mvY = (point[1] - from[1]) / movement;
            const float lateral = std::abs(mvX * (-toEnemyY) + mvY * toEnemyX);
            const float flankBonus = (role == 1 ? 9.5f : 4.5f) * lateral;
            // High-ground advantage bonus
            const float elevationBonus = std::clamp((point[2] - enemy[2]) * 1.6f, -3.f, 8.f);
            // Wounded soldiers strongly prefer solid cover
            const float coverWeight = wounded ? 26.f : (role == 2 ? 22.f : 17.f);
            const float score = (visible ? 18.f : 0.f) + (cover ? coverWeight : 0.f) +
                flankBonus + elevationBonus -
                std::abs(range - idealRange) * .58f - movement * .32f;
            if (score <= best) return;
            best = score;
            selected = coverIndex;
            std::copy_n(point, 3, spot.begin());
        };
        const size_t baseCount = _countof(kBattleCover);
        for (size_t i = allied ? 0 : 3; i < baseCount; ++i)
            if (i < reserved.size() && !reserved[i]) consider(kBattleCover[i], static_cast<int>(i));
        for (size_t i = 0; i < gIncheonCoverSpots.size(); ++i) {
            const size_t idx = baseCount + i;
            if (idx < reserved.size() && reserved[idx]) continue;
            // Quick spatial prefilter before raycasting cover
            if (QuayDistance(from, gIncheonCoverSpots[i].data()) > maxMove) continue;
            consider(gIncheonCoverSpots[i].data(), static_cast<int>(idx));
        }
        if (gIncheonBattlePaths.empty()) {
            for (const auto& point : kQuayPaths) consider(point.data(), -1);
        } else {
            for (const auto& point : gIncheonBattlePaths) {
                if (QuayDistance(from, point.data()) <= maxMove) consider(point.data(), -1);
            }
        }
        return selected;
    }

    unsigned IncheonInfantryCompareMode()
    {
        static const unsigned mode = [] {
            char settings[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            return GetPrivateProfileIntA("incheon", "infantry_compare", 0, settings);
        }();
        return mode;
    }

    static bool UseNativeIncheonInfantry()
    {
        const auto compare = IncheonInfantryCompareMode();
        if (compare) return compare == 2;
        static const auto setting = [] {
            char settings[MAX_PATH];
            GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
            return GetPrivateProfileIntA("incheon", "native_infantry", 2, settings);
        }();
        return setting == 2 ? !gIncheonBattlePaths.empty() : setting != 0;
    }

    uint32_t IncheonBakedNavUid();

    namespace
    {
        struct alignas(16) NativeNavPosition {
            uintptr_t vtable;
            float position[3];
            uint32_t padding;
            bool valid;
            alignas(16) float meshPosition[4];
            uint32_t packedKey, meshUid;
        };
        static_assert(sizeof(NativeNavPosition) == 0x40);

        static bool FollowNativeInfantryWaypoint(void* actor, uint8_t* components, const float* point, float speed)
        {
            auto* slot = components ? *reinterpret_cast<uint8_t**>(components + 0x240) : nullptr;
            auto* nav = Component(actor, 0x2045538);
            if (!nav) nav = slot;
            static std::atomic<unsigned> inspected{0};
            if (inspected.load() < 6 && inspected.fetch_add(1) < 6) {
                Log("incheon: native nav lookup actor=%p component=%p slot=%p type=%llX", actor,
                    nav, slot, nav ? *reinterpret_cast<const uintptr_t*>(nav) - Base() : 0);
            }
            if (!nav || *reinterpret_cast<const uintptr_t*>(nav) != Base() + 0x176D4B8) return false;
            auto* pathing = *reinterpret_cast<uint8_t**>(nav + 0x90);
            if (!pathing || *reinterpret_cast<uintptr_t*>(pathing) != Base() + 0x16D2618) return false;

            static constexpr Func kAddGoal{"NavComponent::AddGoalPoint", 0, 0x263430,
                "48 83 EC 48 F3 0F 10 44 24 70 48 8B 89 90 00 00 00"};
            static const auto add = reinterpret_cast<void(__fastcall*)(void*, const NativeNavPosition&, unsigned, float, float)>(Resolve(kAddGoal));
            if (!add) return false;
            using PathStep = void(__fastcall*)(void*, NativeNavPosition&);
            static constexpr Func kSchedule{"NavModulePathing::SchedulePathing", 0, 0x265F70,
                "48 8B C4 56 57 41 56 48 81 EC 90 00 00 00"};
            static constexpr Func kRead{"NavModulePathing::ReadPathingResults", 0, 0x2657D0,
                "40 53 55 48 83 EC 28 48 8B D9 8B 89 20 02 00 00"};
            static constexpr Func kUpdate{"NavModulePathing::UpdatePath", 0, 0x266EF0,
                "40 53 48 83 EC 20 48 8B 81 10 02 00 00 48 8B D9"};
            static const auto schedule = reinterpret_cast<PathStep>(Resolve(kSchedule));
            static const auto read = reinterpret_cast<PathStep>(Resolve(kRead));
            static const auto update = reinterpret_cast<PathStep>(Resolve(kUpdate));
            auto& origin = *reinterpret_cast<NativeNavPosition*>(nav + 0x50);

            NativeNavPosition goal{};
            goal.vtable = Base() + 0x1693068;
            std::copy_n(point, 3, goal.position);
            std::copy_n(point, 3, goal.meshPosition);
            goal.packedKey = goal.meshUid = 0xFFFFFFFF;
            bool baked = false;
            if (const auto island = IncheonBakedNavUid(); island && schedule && read && update) {
                using Validate = void(__fastcall*)(NativeNavPosition*, float, float, float);
                const auto validate = *reinterpret_cast<const Validate*>(goal.vtable);
                // HavokNavPosition::Validate(toleranceXY, toleranceZ, radius). A character that
                // was just spawned or pushed has no mesh key yet, and shelters / cover points sit
                // inside the holes cut for buildings: snap both to the nearest walkable polygon
                // instead of falling back to a straight line through the wall.
                if (origin.packedKey == UINT32_MAX && origin.vtable == goal.vtable) {
                    validate(&origin, 1.2f, 2.f, .35f);
                    if (origin.packedKey == UINT32_MAX) validate(&origin, 4.5f, 3.5f, .35f);
                }
                validate(&goal, .85f, 1.5f, .35f);
                if (goal.packedKey == UINT32_MAX) {
                    // Buildings are solid holes in the baked mesh, so a shelter in the middle
                    // of a large house is up to ~6 m from the nearest walkable polygon.
                    std::copy_n(point, 3, goal.meshPosition);
                    validate(&goal, 7.f, 3.5f, .35f);
                }
                baked = goal.packedKey != UINT32_MAX && origin.packedKey != UINT32_MAX &&
                    goal.meshUid == island && origin.meshUid == island;
                if (baked) read(pathing, origin);
                const unsigned count = *reinterpret_cast<unsigned*>(pathing + 0x220);
                auto* active = *reinterpret_cast<uint8_t**>(pathing + 0x228);
                if (baked && count == 1 && active &&
                    !memcmp(active + 0x28, point, 3 * sizeof(float))) {
                    using Reset = void(__fastcall*)(void*);
                    // +0x19 marks our own straight-line goal, not a failure: the old test kept
                    // a character on direct goals for good once it had walked a single one.
                    if (active[0x19]) reinterpret_cast<Reset>((*reinterpret_cast<void***>(pathing))[2])(pathing);
                    else if (pathing[0x230]) {
                        // A rejected query can still use this short, pre-checked authored leg.
                        using Reset = void(__fastcall*)(void*);
                        const auto reset = reinterpret_cast<Reset>((*reinterpret_cast<void***>(pathing))[2]);
                        reset(pathing);
                        baked = false;
                    }
                }
            }
            if (!baked) {
                goal.valid = false;
                std::copy_n(point, 3, goal.meshPosition);
                goal.packedKey = goal.meshUid = UINT32_MAX;
            }
            add(nav, goal, baked ? 0u /* AiGoal_Replace */ : 1u /* AiGoal_Replace_Direct */, speed, .65f);
            if (baked) update(pathing, origin);
            if (schedule) schedule(pathing, origin);
            static std::atomic<unsigned> samples{0};
            static std::atomic<unsigned> bakedSamples{0};
            const auto* path = *reinterpret_cast<uint8_t**>(pathing + 0x210);
            const unsigned points = path ? *reinterpret_cast<const unsigned*>(path + 8) : 0;
            if (baked && points && bakedSamples.load() < 8 && bakedSamples.fetch_add(1) < 8)
                Log("incheon: native Havok route accepted with %u waypoints", points);
            if (samples.load() < 25 && samples.fetch_add(1) < 25) {
                const unsigned goals = *reinterpret_cast<unsigned*>(pathing + 0x220);
                auto* local = *reinterpret_cast<uint8_t**>(nav + 0x98);
                Log("incheon: native infantry goals=%u path points=%u steering=%.2f baked=%d",
                    goals, points, local ? *reinterpret_cast<float*>(local + 0x34) : 0.f, baked);
            }
            return true;
        }
    }

    static void UpdateIncheonTacticalSnapshot()
    {
        if (!IncheonSessionActive()) return;
        IncheonTacticalSnapshot snap;
        auto* player = *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer);
        if (player) {
            if (const auto* node = *reinterpret_cast<const uint8_t**>(player + kSimObjectTransform)) {
                const auto& w = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
                snap.hasPlayer = true;
                snap.playerX = w.m[3][0];
                snap.playerY = w.m[3][1];
                snap.playerZ = w.m[3][2];
                snap.playerFwdX = w.m[0][0];
                snap.playerFwdY = w.m[0][1];
            }
        }
        snap.hasObjective = IncheonCurrentObjective(snap.objectivePos, snap.objectiveCaption, _countof(snap.objectiveCaption));
        for (const auto& c : gSceneCombatants) {
            auto* actor = FindIncheonSceneObject(c.uid);
            const float* at = LiveScenePosition(actor);
            if (!at) continue;
            float heading = 0.f;
            if (const auto* node = *reinterpret_cast<const uint8_t**>(static_cast<uint8_t*>(actor) + kSimObjectTransform)) {
                const auto& w = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
                heading = atan2f(w.m[0][1], w.m[0][0]);
            }
            const bool isGunner = c.name == "mounted gunner";
            snap.markers.push_back({at[0], at[1], at[2], heading,
                static_cast<uint8_t>(c.allied ? 1 : 0),
                static_cast<uint8_t>(isGunner ? 1 : 0)});
            if (c.allied) ++snap.alliedAlive;
            else ++snap.enemyAlive;
        }
        AcquireSRWLockExclusive(&gTacticalLock);
        gTacticalSnapshot = std::move(snap);
        ReleaseSRWLockExclusive(&gTacticalLock);
    }

    static void ServiceBattleInfantry()
    {
        if (!E.setObjective || !E.tsSetTarget || gSceneCombatants.empty()) return;
        static ULONGLONG nextScan;
        const auto now = GetTickCount64();
        if (now < nextScan) return;
        nextScan = now + 150;
        auto* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        const float* playerPos = LiveScenePosition(player);
        std::vector<uint8_t> reserved(_countof(kBattleCover) + gIncheonCoverSpots.size(), 0);
        std::vector<BattleMove> moves;
        std::vector<InfantryPoseActor> poseActors;
        unsigned movers[2]{};
        for (const auto& soldier : gSceneCombatants)
            if (soldier.routingToCover) ++movers[soldier.allied ? 1 : 0];
        for (auto& combatant : gSceneCombatants) {
            auto* actor = FindIncheonSceneObject(combatant.uid);
            const float* origin = LiveScenePosition(actor);
            if (!origin) {
                combatant.routingToCover = false;
                combatant.positionTracked = false;
                continue;
            }
            if (!combatant.blipAttached) {
                combatant.blipAttached = true;
                AttachIncheonForceBlip(actor, combatant.allied);
            }
            if (combatant.name == "mounted gunner") continue;
            if (InfantryAIManagesActor(combatant.uid)) continue;
            if (auto* creature = IncheonWalkCreature(actor))
                poseActors.push_back({creature, static_cast<uint8_t*>(actor), combatant.uid});
            const bool changedPosition = combatant.positionTracked &&
                std::hypot(origin[0] - combatant.previousPosition[0], origin[1] - combatant.previousPosition[1]) > .08f;
            combatant.previousPosition = {origin[0], origin[1]};
            combatant.positionTracked = true;

            // Detect recent damage to trigger evasive cover seeking
            bool recentlyWounded = false;
            if (auto* comps = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68)) {
                if (auto* h = *reinterpret_cast<uint8_t**>(comps + 0x60)) {
                    const float maxH = *reinterpret_cast<float*>(h + 0x5C);
                    const float frac = maxH > 0.f ? *reinterpret_cast<float*>(h + 0x54) / maxH : 1.f;
                    if (combatant.lastHealth > 0.f && combatant.lastHealth - frac >= .08f) recentlyWounded = true;
                    if (!combatant.allied) combatant.lastHealth = frac; // allies tracked by casualty dialogue
                }
            }

            void* target = nullptr;
            uint32_t targetUid = 0;
            const char* targetName = nullptr;
            float best = 165.f;
            const auto consider = [&](void* candidate, uint32_t uid, const char* name) {
                const float* at = LiveScenePosition(candidate);
                if (!at || std::abs(at[2] - origin[2]) > 14.f) return;
                const float distance = std::hypot(at[0] - origin[0], at[1] - origin[1]);
                if (distance > 85.f) return;
                const auto occupied = std::count_if(gSceneCombatants.begin(), gSceneCombatants.end(),
                    [&](const SceneCombatant& other) { return other.uid != combatant.uid && other.target == uid; });
                const float from[] = {origin[0], origin[1], origin[2] + 1.52f};
                const float to[] = {at[0], at[1], at[2] + 1.25f};
                const bool blocked = IncheonCoverTrace(from, to);
                const float score = distance + 5.5f * occupied + (blocked ? 18.f : 0.f) -
                    (combatant.target == uid ? (now < combatant.targetUntil ? 15.f : 6.f) : 0.f);
                if (score >= best) return;
                best = score;
                target = candidate;
                targetUid = uid;
                targetName = name;
            };
            for (const auto& other : gSceneCombatants) {
                if (other.allied == combatant.allied) continue;
                consider(FindIncheonSceneObject(other.uid), other.uid, other.name.c_str());
            }
            if (!combatant.allied && player)
                consider(player, *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(player) + 0x48), "player");

            auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68);
            auto* tree = components ? *reinterpret_cast<uint8_t**>(components + 0x70) : nullptr;
            auto* ai = Component(actor, kUidAIEntity);
            auto* targeting = Component(actor, kUidTargeting);
            if (!ai || !targeting) continue;
            const auto team = combatant.allied ? 1u : 0u;
            const auto rememberMove = [&](const BattlePoint& next, float moveSpeed = .72f) {
                BattleMove order{tree + 0xC0, static_cast<uint8_t*>(actor), combatant.uid,
                    {next[0], next[1], next[2]}, moveSpeed, false, true};
                order.changedPosition = changedPosition;
                order.nativeRoute = UseNativeIncheonInfantry();
                if (const auto* enemy = LiveScenePosition(target)) {
                    const float distance = QuayDistance(origin, enemy);
                    if (distance > .25f) {
                        order.facing[0] = (enemy[0] - origin[0]) / distance;
                        order.facing[1] = (enemy[1] - origin[1]) / distance;
                    }
                }
                moves.push_back(order);
            };
            if (combatant.routingToCover) {
                const auto& goal = combatant.path[combatant.pathStep];
                float distance = QuayDistance(origin, goal.data());
                bool advancing = tree && now < combatant.coverUntil && (target || combatant.allied || distance > .9f);
                if (advancing && distance < 1.15f) {
                    if (++combatant.pathStep >= combatant.path.size()) {
                        advancing = false;
                        // Hold cover briefly before next tactical bound
                        const ULONGLONG holdMs = combatant.role == 1 ? 2600 : (combatant.role == 2 ? 5500 : 3800);
                        combatant.coverRetry = now + holdMs + (combatant.uid % 1100);
                    }
                    else {
                        const auto& next = combatant.path[combatant.pathStep];
                        distance = QuayDistance(origin, next.data());
                        combatant.stepDistance = distance;
                        combatant.lastStepAt = now;
                    }
                }
                if (advancing && distance + .20f < combatant.stepDistance) {
                    combatant.stepDistance = distance;
                    combatant.lastStepAt = now;
                }
                if (advancing && now - combatant.lastStepAt < 1200) {
                    if (combatant.coverPoint >= 0 && static_cast<size_t>(combatant.coverPoint) < reserved.size())
                        reserved[combatant.coverPoint] = 1;
                    const auto& next = combatant.path[combatant.pathStep];
                    rememberMove(next, combatant.role == 1 ? .82f : .68f);
                } else {
                    if (advancing && combatant.coverPoint >= 0) {
                        // Blocked route: briefly blacklist this cover spot so the soldier picks a clear flank
                        combatant.badCoverPoint = combatant.coverPoint;
                        combatant.badCoverUntil = now + 7000;
                    }
                    combatant.routingToCover = false;
                    combatant.path.clear();
                    combatant.coverRetry = now + (advancing ? 900 : 1800);
                    if (movers[team]) --movers[team];
                }
            }
            // Tactical fire-and-maneuver: up to 4 bounding movers per team!
            const bool urgentReposition = recentlyWounded && !combatant.routingToCover;
            if (!combatant.routingToCover && tree && now >= (urgentReposition ? 0ULL : combatant.coverRetry) && movers[team] < 4) {
                const auto* enemy = LiveScenePosition(target);
                if (enemy && (urgentReposition || ((combatant.uid ^ static_cast<uint32_t>(now / 2100)) & 1) == 0)) {
                    const float from[] = {origin[0], origin[1], origin[2] + 1.5f};
                    const float to[] = {enemy[0], enemy[1], enemy[2] + 1.25f};
                    BattlePoint goal{};
                    const int badIdx = now < combatant.badCoverUntil ? combatant.badCoverPoint : -1;
                    const int cover = PickBoundPosition(origin, enemy, reserved, combatant.allied,
                        combatant.role, !IncheonCoverTrace(from, to), recentlyWounded, badIdx, goal);
                    if (cover >= -1) {
                        combatant.path = BuildQuayPath(origin, goal.data());
                        if (!combatant.path.empty()) {
                            const auto& next = combatant.path.front();
                            combatant.coverPoint = cover;
                            combatant.routingToCover = true;
                            combatant.coverUntil = now + 11000;
                            combatant.pathStep = 0;
                            combatant.stepDistance = QuayDistance(origin, next.data());
                            combatant.lastStepAt = now;
                            ++movers[team];
                            if (cover >= 0 && static_cast<size_t>(cover) < reserved.size()) reserved[cover] = 1;
                            rememberMove(next, combatant.role == 1 ? .82f : .68f);
                        }
                    }
                    combatant.coverRetry = now + 1200;
                } else if (combatant.allied && playerPos) {
                    // Allied squad dynamically advances with the player across the island!
                    const float distToPlayer = QuayDistance(origin, playerPos);
                    if (distToPlayer > 22.f && (!enemy || QuayDistance(origin, enemy) > 36.f)) {
                        const float ang = static_cast<float>(combatant.uid % 12) * (6.28318f / 12.f);
                        float flankGoal[3] = {
                            playerPos[0] + cosf(ang) * 9.f,
                            playerPos[1] + sinf(ang) * 9.f,
                            playerPos[2]
                        };
                        float gnd = flankGoal[2];
                        if (IncheonGroundHeight(flankGoal, gnd)) flankGoal[2] = gnd;
                        combatant.path = BuildQuayPath(origin, flankGoal);
                        if (!combatant.path.empty()) {
                            const auto& next = combatant.path.front();
                            combatant.coverPoint = -1;
                            combatant.routingToCover = true;
                            combatant.coverUntil = now + 12000;
                            combatant.pathStep = 0;
                            combatant.stepDistance = QuayDistance(origin, next.data());
                            combatant.lastStepAt = now;
                            ++movers[team];
                            rememberMove(next, .85f);
                        }
                        combatant.coverRetry = now + 1800;
                    }
                }
            } else if (combatant.coverPoint >= 0 && static_cast<size_t>(combatant.coverPoint) < reserved.size()) {
                reserved[combatant.coverPoint] = 1;
            }
            if (targetUid == combatant.target && *reinterpret_cast<float*>(ai + kAIRange0) == 85.f) {
                // Periodic 3D combat shouting during active firefights (staggered globally so battle feels alive)
                static ULONGLONG gNextBattleShout = 0;
                if (target && combatant.voiceFaction && playerPos && now >= gNextBattleShout && now >= combatant.nextBarkAt &&
                    QuayDistance(origin, playerPos) < 65.f) {
                    const char* cat = combatant.routingToCover ? "advance" : "combat";
                    if (PlayIncheonCombatBark(combatant.voiceFaction, cat, actor)) {
                        combatant.nextBarkAt = now + 9000 + (combatant.uid % 5000);
                        gNextBattleShout = now + 2600 + (now % 1800);
                    }
                }
                continue;
            }
            if (targetUid != combatant.target) {
                combatant.targetUntil = now + 1350;
                if (target && combatant.voiceFaction && playerPos && now >= combatant.nextBarkAt &&
                    QuayDistance(origin, playerPos) < 65.f) {
                    const char* cat = combatant.target ? "combat" : "alert";
                    if (PlayIncheonCombatBark(combatant.voiceFaction, cat, actor))
                        combatant.nextBarkAt = now + 7500 + (combatant.uid % 4000);
                }
            }
            *reinterpret_cast<float*>(ai + kAIRange0) = 85.f;
            *reinterpret_cast<float*>(ai + kAIRange1) = 85.f;
            E.setObjective(ai, target ? kObjectiveAttackTarget : 0, "sdmod::Incheon");
            E.tsSetTarget(targeting, kTargetAIObjective, target);
            if (E.setFocus) {
                if (auto* attack = Component(actor, kUidAttackTarget)) E.setFocus(attack, kTargetFocus, target);
            }
            combatant.target = targetUid;
            if (targetName)
                Log("incheon: %s infantry %s engaging %s", combatant.allied ? "allied" : "hostile",
                    combatant.name.c_str(), targetName);
        }
        AcquireSRWLockExclusive(&gTownLock);
        gBattleMoves.swap(moves);
        gInfantryPoseActors.swap(poseActors);
        ReleaseSRWLockExclusive(&gTownLock);
    }

    static void ServiceFleeingCivilians()
    {
        std::vector<uint32_t> runners;
        std::vector<std::pair<uint32_t, uint32_t>> cowerers;
        const auto now = GetTickCount64();
        AcquireSRWLockExclusive(&gTownLock);
        for (auto& ped : gTown) {
            if (ped.soldier || ped.escorting) continue;
            if (now < ped.retreatUntil) {
                if (!ped.escaped) {
                    runners.push_back(ped.uid);
                } else if (now >= ped.nextCowerAnim) {
                    ped.nextCowerAnim = now + 2600;
                    if (!ped.cowering) {
                        ped.cowering = true;
                        Log("incheon: civilian %s cowering in shelter", ped.name.c_str());
                    }
                    static constexpr uint32_t kCowerClips[] = { 0xE6318FDE, 0x0904839E, 0x07530B08 };
                    cowerers.push_back({ ped.uid, kCowerClips[ped.uid % 3] });
                }
            }
        }
        ReleaseSRWLockExclusive(&gTownLock);
        for (const auto uid : runners) ServiceIncheonEscort(FindIncheonSceneObject(uid));
        for (const auto& [uid, clip] : cowerers) {
            auto* actor = FindIncheonSceneObject(uid);
            if (IsLivingSimObject(actor)) PlayIncheonActorAnimation(actor, clip, 0.20f, true);
        }
    }

    static float ActorHealthFraction(void* actor)
    {
        if (!IsLivingSimObject(actor)) return 0.f;
        auto* components = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(actor) + 0x68);
        auto* health = *reinterpret_cast<uint8_t**>(components + 0x60);
        const float max = *reinterpret_cast<float*>(health + 0x5C);
        return max > 0 ? *reinterpret_cast<float*>(health + 0x54) / max : 0.f;
    }

    struct CasualtyReaction {
        uint32_t uid = 0;
        ULONGLONG expires = 0;
        bool dead = false;
    };
    static CasualtyReaction gCasualty;
    static ULONGLONG gCasualtySampleAt;

    static bool ServiceAlliedCasualtyDialogue(ULONGLONG now)
    {
        if (now >= gCasualtySampleAt) {
            gCasualtySampleAt = now + 180;
            for (auto& soldier : gSceneCombatants) {
                auto* actor = FindIncheonSceneObject(soldier.uid);
                if (!actor) continue; // Streaming out is not a death.
                const float health = ActorHealthFraction(actor);
                const float previous = soldier.lastHealth;
                soldier.lastHealth = health;
                if (previous <= 0.f) continue;
                const bool dead = health <= 0.f;
                const bool wounded = previous - health >= .14f || (previous > .70f && health <= .70f);
                if ((dead || wounded) && soldier.voiceFaction)
                    PlayIncheonCombatBark(soldier.voiceFaction, dead ? "death" : "pain", actor);
                if (soldier.allied && (dead || wounded) && (dead || !gCasualty.dead || now >= gCasualty.expires))
                    gCasualty = {soldier.uid, now + (dead ? 8500 : 4700), dead};
            }
        }
        if (!gCasualty.uid || now >= gCasualty.expires) return false;
        auto* casualty = FindIncheonSceneObject(gCasualty.uid);
        float incident[3], playerAt[3];
        auto* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        if (!IncheonDriveProbePosition(casualty, incident) || !IncheonDriveProbePosition(player, playerAt) ||
            std::hypot(incident[0] - playerAt[0], incident[1] - playerAt[1]) > 38.f) return false;

        void* speaker = nullptr;
        bool useHan = false;
        float bestDistance = 26.f;
        for (const auto& soldier : gSceneCombatants) {
            if (!soldier.allied || (gCasualty.dead && soldier.uid == gCasualty.uid)) continue;
            auto* actor = FindIncheonSceneObject(soldier.uid);
            const auto* at = LiveScenePosition(actor);
            if (!at || std::abs(at[2] - incident[2]) > 4.f) continue;
            const float distance = std::hypot(at[0] - incident[0], at[1] - incident[1]);
            if (distance >= bestDistance) continue;
            speaker = actor;
            useHan = soldier.name == "quay_guard";
            bestDistance = distance;
        }
        if (!speaker) return false;
        const char* cue = gCasualty.dead ? (useHan ? "combat_han_ally_down" : "combat_reed_ally_down") :
            speaker == casualty ? (useHan ? "combat_han_wounded" : "combat_reed_wounded") :
                                  (useHan ? "combat_han_ally_hit" : "combat_reed_ally_hit");
        if (PlayIncheonCombatCue(cue, speaker)) gCasualty = {};
        return true; // Keep regular barks from taking the next free dialogue slot.
    }

    static void ServiceQuayCombatDialogue()
    {
        const auto now = GetTickCount64();
        if (ServiceAlliedCasualtyDialogue(now)) return;
        bool yunFleeing = false;
        AcquireSRWLockShared(&gTownLock);
        for (const auto& ped : gTown)
            if (ped.name == "shopkeeper") yunFleeing = now < ped.retreatUntil;
        ReleaseSRWLockShared(&gTownLock);
        if (yunFleeing) {
            PlayIncheonCombatCue("combat_yun_flee");
            PlayIncheonCombatCue("combat_han_shelter");
        }
        const auto reloadAt = gLinReloadAt.load();
        if (reloadAt && now - reloadAt < 2500) PlayIncheonCombatCue("combat_lin_reload");
        const float health = ActorHealthFraction(IncheonSceneActor("allied_landing_party"));
        if (health > 0 && health < .75f) PlayIncheonCombatCue("combat_reed_cover");
        const auto target = std::find_if(gSceneCombatants.begin(), gSceneCombatants.end(), [](const SceneCombatant& actor) {
            return actor.allied && actor.target != 0;
        });
        if (target == gSceneCombatants.end()) return;
        PlayIncheonCombatCue("combat_wilcox_contact");
        PlayIncheonCombatCue("combat_lin_contact");
        PlayIncheonCombatCue("combat_choe_contact");
    }

    static bool GiveWeapon(void* so, const std::string& weaponSet, void* loadedSet, unsigned spawnNumber, bool localSpawn)
    {
        if (!E.spawnPrio || !E.equip) { Log("npc: weapon spawn/equip unavailable"); return false; }
        void* ws = loadedSet ? loadedSet : E.find(qSymbol{ Hash32(weaponSet.c_str()) });
        if (!ws) { Log("npc: weapon set %s not found", weaponSet.c_str()); return false; }
        char name[64];
        sprintf_s(name, "sdmod_npcweapon_%u", spawnNumber);
        void* wso = E.spawnPrio(qSymbol{ Hash32(name) }, ws, 0, nullptr, nullptr, localSpawn ? so : nullptr);
        if (!wso) { Log("npc: weapon %s failed to spawn", weaponSet.c_str()); return false; }
        uint8_t* rb = Component(wso, kUidRigidBody);
        if (rb && E.setMotion) E.setMotion(rb, 0x100); // Encounter 0x3F6972
        uint8_t* inv = Component(so, kUidInventory);
        if (!inv) { Log("npc: character has no InventoryComponent; weapon %p left in the world", wso); return false; }
        if (!E.equip(inv, wso)) {
            Log("npc: inventory refused %s (%p)", weaponSet.c_str(), wso);
            return false;
        }
        Log("npc: equipped %s (%p)", weaponSet.c_str(), wso);
        return true;
    }

    static uint32_t SceneWeaponUid(unsigned spawnNumber)
    {
        char name[64];
        sprintf_s(name, "sdmod_npcweapon_%u", spawnNumber);
        return Hash32(name);
    }

    static void ServiceAlliedLoadouts(ULONGLONG now)
    {
        for (auto& loadout : gAlliedLoadouts) {
            if (loadout.attempts >= 4 || now < loadout.retryAt) continue;
            loadout.retryAt = now + 750;
            auto* actor = FindIncheonSceneObject(loadout.actorUid);
            if (!IsLivingSimObject(actor) || IncheonEquippedWeapon(actor) || InfantryAIWantsUnarmed(loadout.actorUid)) continue;
            ++loadout.attempts;
            auto* weapon = loadout.weaponUid ? FindIncheonSceneObject(loadout.weaponUid) : nullptr;
            auto* inventory = Component(actor, kUidInventory);
            if (weapon && inventory && E.equip(inventory, weapon)) {
                Log("incheon: %s drew their assigned weapon", loadout.name.c_str());
                continue;
            }
            if (weapon) continue;
            const auto number = gNpcCount++;
            if (GiveWeapon(actor, loadout.weapon, loadout.set, number, true)) {
                loadout.weaponUid = SceneWeaponUid(number);
                Log("incheon: restored the assigned weapon for %s", loadout.name.c_str());
            }
        }
    }

    static void ReleaseOpeningWeapons(void* orm)
    {
        if (orm) {
            for (auto* set : gOpeningWeaponSets) E.release(orm, set);
        }
        gOpeningWeaponSets.clear();
        gChoeWeaponSet = nullptr;
    }

    bool EnsureIncheonGuardRifle(void* actor)
    {
        if (!IsLivingSimObject(actor)) return false;
        if (IncheonEquippedWeapon(actor)) return true;
        if (auto* rifle = IncheonGuardRifle()) {
            auto* inventory = Component(actor, kUidInventory);
            if (inventory && E.equip(inventory, rifle)) return true;
        }
        if (!gChoeWeaponSet || !GiveWeapon(actor, "Kar98", gChoeWeaponSet, gNpcCount, true)) return false;
        char name[64];
        sprintf_s(name, "sdmod_npcweapon_%u", gNpcCount++);
        gChoeWeaponUid = Hash32(name);
        Log("incheon: restored Choe's rifle before his scripted shot");
        return true;
    }

    bool VehWeaponCrewWaiting(uint32_t uid); // vehweapon.cc
    void VehWeaponSeatCrew(uint32_t uid, void* actor, bool gunner);
    void SeatIncheonReinforcement(uint32_t uid, void* actor, int seat);

    void ReleaseIncheonReinforcement(void* actor, unsigned index)
    {
        if (!IsLivingSimObject(actor)) return;
        const auto uid = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(actor) + 0x48);
        const auto name = index == 4 ? std::string("US reinforcement driver") : "US reinforcement " + std::to_string(index + 1);
        if (auto* ai = Component(actor, kUidAIEntity)) ai[kAIHostilityEnabled] = 1;
        SceneCombatant sc{uid, name, true};
        const char* role = index == 2 ? "us_automatic_rifleman" : index == 4 ? "us" : "us_rifleman";
        sc.voiceFaction = role;
        gSceneCombatants.push_back(std::move(sc));
        const char* wep = index == 2 ? "object-physical-weapon-firearm-rifle-SDMOD_M1918BAR" :
            index == 4 ? "object-physical-weapon-firearm-smg-SDMOD_Thompson" :
                         "object-physical-weapon-firearm-rifle-SDMOD_M1Garand";
        gSceneCombatants.back().role = ClassifyInfantryRole(wep, name);
        InfantryAIRegisterIncheonSoldier(actor, uid, true, name.c_str(), wep, role);
    }

    static std::vector<void*> gIncheonInfantryResources;

    static void Finish(PendingNpc& p, bool encounterReady)
    {
        void* orm = E.ormInstance();
        if (p.crewVehicleUid && !VehWeaponCrewWaiting(p.crewVehicleUid)) {
            if (orm) E.release(orm, p.set);
            return;
        }
        char name[64];
        sprintf_s(name, "sdmod_npc_%u", gNpcCount);
        void* so = E.spawnXform(qSymbol{ Hash32(name) }, p.set, p.xf, 0, nullptr, nullptr); // prio 0 = Mission
        if (orm) {
            if (so && p.scene && !p.civilian) gIncheonInfantryResources.push_back(p.set);
            else E.release(orm, p.set);
        }
        if (!so) {
            if (orm && p.weaponSet) E.release(orm, p.weaponSet);
            Log("npc: SpawnObject(%s) failed", p.cfg.character.c_str());
            return;
        }
        Log("npc: spawned %s (%s) -> %p at %.2f %.2f %.2f", name, p.cfg.character.c_str(), so, p.xf.m[3][0], p.xf.m[3][1], p.xf.m[3][2]);
        if (!p.sceneName.empty()) gSceneActors.emplace_back(p.sceneName, Hash32(name));
        if (p.sceneName == "lin") gLinUid.store(Hash32(name));

        if (E.aquire && E.psmInstance && E.suspend && E.changeStatus) { // Encounter 0x3F661F..0x3F666C
            bool own = E.aquire(so, false, true, -1);
            void* psm = E.psmInstance();
            bool sus = psm && E.suspend(psm, so, 1 /* NoSuspend */);
            uint8_t* tn = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(so) + kSimObjectTransform);
            bool act = false;
            if (psm && tn && (tn[0x20] & 3) != 1) act = E.changeStatus(psm, 1 /* Active */, so, "npcspawn.cc", __LINE__);
            Log("npc: AquireOwnership %d, NoSuspend %d, ChangeStatus(Active) %d", own, sus, act);
        }
        if (p.crewVehicleUid) {
            if (!p.cfg.faction.empty()) SetupFaction(so, p.cfg);
            if (p.weaponSet) {
                if (auto* ai = Component(so, kUidAIEntity)) ai[kAIHostilityEnabled] = 0;
                GiveWeapon(so, p.cfg.weapon, p.weaponSet, gNpcCount, true);
                if (orm) E.release(orm, p.weaponSet);
            }
            ++gNpcCount;
            if (p.transportSeat >= 5) {
                if (auto* ai = Component(so, kUidAIEntity)) ai[kAIHostilityEnabled] = 0;
                SeatIncheonReinforcement(p.crewVehicleUid, so, p.transportSeat);
                return;
            }
            VehWeaponSeatCrew(p.crewVehicleUid, so, p.crewGunner);
            if (p.scene && p.crewGunner)
                gSceneCombatants.push_back({Hash32(name), "mounted gunner", false});
            return;
        }
        if (p.hasRoute && gCopyIntention) {
            auto* actor = static_cast<uint8_t*>(so);
            auto* components = *reinterpret_cast<uint8_t**>(actor + 0x68);
            auto* tree = components ? *reinterpret_cast<uint8_t**>(components + 0x70) : nullptr;
            if (tree) {
                AcquireSRWLockExclusive(&gTownLock);
                gTown.push_back({actor, tree + 0x218, Hash32(name), p.sceneName,
                    {p.xf.m[3][0], p.xf.m[3][1], p.xf.m[3][2]}, p.route});
                gTown.back().soldier = !p.civilian;
                gTown.back().indoor = p.civilian && p.route.indoor;
                gTown.back().waitUntil = GetTickCount64() + 300 + (Hash32(name) % 1800);
                ReleaseSRWLockExclusive(&gTownLock);
            }
        }
        if (p.civilian) {
            NpcCfg civilian;
            civilian.faction = "INNOCENT";
            SetupFaction(so, civilian);
            if (auto* ai = Component(so, kUidAIEntity)) ai[kAIHostilityEnabled] = 0;
            Log("incheon: civilian %s spawned", p.sceneName.c_str());
            ++gNpcCount;
            return;
        }
        if (p.introCast && !encounterReady && p.cfg.objective == kObjectiveAttackTarget) {
            auto neutral = p.cfg;
            neutral.faction = "INNOCENT";
            neutral.objective = -1;
            SetupFaction(so, neutral);
            const bool armed = !p.cfg.weapon.empty() && GiveWeapon(so, p.cfg.weapon, p.weaponSet, gNpcCount, true);
            if (armed && p.sceneName == "choe") {
                gChoeWeaponSet = p.weaponSet;
                char weaponName[64];
                sprintf_s(weaponName, "sdmod_npcweapon_%u", gNpcCount);
                gChoeWeaponUid = Hash32(weaponName);
            }
            if (armed && p.weaponSet) gOpeningWeaponSets.push_back(p.weaponSet);
            else if (orm && p.weaponSet) E.release(orm, p.weaponSet);
            gIntroOpponents.emplace_back(Hash32(name), p.cfg);
            if (auto* ai = Component(so, kUidAIEntity)) ai[kAIHostilityEnabled] = 0;
            ++gNpcCount;
            Log("incheon: opponent %s ready for the opening", p.sceneName.c_str());
            return;
        }
        SetupFaction(so, p.cfg);
        const bool allied = p.cfg.faction == "ALLIED_SPECIAL_1";
        const bool armed = !p.cfg.weapon.empty() && GiveWeapon(so, p.cfg.weapon, p.weaponSet, gNpcCount, true);
        if (p.scene && allied && p.weaponSet) {
            gAlliedLoadouts.push_back({Hash32(name), armed ? SceneWeaponUid(gNpcCount) : 0u, p.sceneName, p.cfg.weapon, p.weaponSet});
        } else if (armed && p.weaponSet && p.introCast && !encounterReady) {
            gOpeningWeaponSets.push_back(p.weaponSet);
        } else if (orm && p.weaponSet) {
            E.release(orm, p.weaponSet);
        }
        if (!p.sceneName.empty()) {
            Log("incheon: infantry %s spawned (armed %d)", p.sceneName.c_str(), armed);
            if (allied && p.weaponSet && !encounterReady) {
                gIntroAllies.push_back({p.sceneName, p.cfg.character, p.cfg.weapon, Hash32(name)});
                auto neutral = p.cfg;
                neutral.faction = "INNOCENT";
                neutral.objective = -1;
                SetupFaction(so, neutral);
            } else if ((allied && p.weaponSet) || p.cfg.faction == "HOSTILE_SPECIAL_1") {
                SceneCombatant sc{Hash32(name), p.sceneName, allied, 0};
                sc.role = ClassifyInfantryRole(p.cfg.weapon, p.sceneName);
                sc.voiceFaction = ClassifyVoiceFaction(p.cfg.character, allied);
                const char* vf = sc.voiceFaction;
                gSceneCombatants.push_back(std::move(sc));
                InfantryAIRegisterIncheonSoldier(so, Hash32(name), allied, p.sceneName.c_str(), p.cfg.weapon.c_str(), vf);
            }
        } else if (IncheonSessionActive() &&
            (allied || p.cfg.faction == "HOSTILE_SPECIAL_1" || p.cfg.faction == "TRIAD_DOGBOYS" ||
             p.cfg.objective == kObjectiveAttackTarget)) {
            SceneCombatant sc{Hash32(name), p.cfg.name.empty() ? name : p.cfg.name, allied, 0};
            sc.role = ClassifyInfantryRole(p.cfg.weapon, sc.name);
            sc.voiceFaction = ClassifyVoiceFaction(p.cfg.character, allied);
            const char* vf = sc.voiceFaction;
            const std::string regName = sc.name;
            if (sc.voiceFaction) PlayIncheonCombatBark(sc.voiceFaction, "alert", so);
            gSceneCombatants.push_back(std::move(sc));
            InfantryAIRegisterIncheonSoldier(so, Hash32(name), allied, regName.c_str(), p.cfg.weapon.c_str(), vf);
        } else if (!IncheonSessionActive()) {
            if (const char* vf = ClassifyVoiceFaction(p.cfg.character, allied))
                PlayIncheonCombatBark(vf, "alert", so);
        }
        uint8_t* ai = Component(so, kUidAIEntity);
        if (ai) {
            ai[kAIHostilityEnabled] = !p.scene || !allied || encounterReady;
            if (!IncheonSessionActive() || !UseNativeIncheonInfantry() ||
                (!allied && p.cfg.faction != "HOSTILE_SPECIAL_1"))
                Engage(so, ai, p.cfg);
        } else {
            Log("npc: WARNING no AIEntityComponent on %s: the set has no AI", p.cfg.character.c_str());
        }
        ++gNpcCount;
    }

    static void Queue(NpcCfg c)
    {
        if (!E.ready) { Log("npc: spawn unavailable (InstallNpcSpawn failed or not called)"); return; }
        ApplyUserOverrides(c);
        if (c.character.empty()) { Log("npc: no character set given"); return; }
        void* set = E.find(qSymbol{ Hash32(c.character.c_str()) });
        if (!set) { Log("npc: character set %s not found", c.character.c_str()); return; }
        auto player = *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer);
        if (!player) { Log("npc: no local player"); return; }
        auto tn = *reinterpret_cast<uint8_t**>(player + kSimObjectTransform);
        if (!tn) { Log("npc: player has no transform"); return; }
        const qMatrix44& w = *reinterpret_cast<qMatrix44*>(tn + kTransformWorld);
        PendingNpc p{ c, set, w, 0 };
        for (int i = 0; i < 3; ++i) { // 6 m ahead (row 0 = forward), turned to face the player
            p.xf.m[3][i] = w.m[3][i] + w.m[0][i] * 6.0f;
            p.xf.m[0][i] = -w.m[0][i];
            p.xf.m[1][i] = -w.m[1][i];
        }
        void* orm = E.ormInstance();
        if (!orm) { Log("npc: no ObjectResourceManager"); return; }
        if (!c.weapon.empty()) {
            p.weaponSet = E.find(qSymbol{ Hash32(c.weapon.c_str()) });
            if (p.weaponSet) E.preload(orm, p.weaponSet);
        }
        E.preload(orm, set); // balanced by the release in Finish / on timeout
        Log("npc: queued %s (weapon %s, objective %d); waiting for its TrueCrowd resources", c.character.c_str(), c.weapon.empty() ? "none" : c.weapon.c_str(), c.objective);
        gPending.push_back(p);
    }

    bool QueueVehicleCrew(uint32_t vehicleUid, bool hostile, bool gunner, const qMatrix44& transform, const char* character,
        bool scene, const char* sceneName, int transportSeat, bool civilian)
    {
        if (!E.ready) return false;
        NpcCfg cfg;
        cfg.character = character ? character : hostile ? "object-physical-character-sdmod-soldier" :
            "object-physical-character-AmbientCharacters-CN_Soho_Eve_Male";
        cfg.objective = -1;
        if (character) cfg.faction = civilian ? "INNOCENT" : hostile ? "HOSTILE_SPECIAL_1" : "ALLIED_SPECIAL_1";
        if (transportSeat)
            cfg.weapon = transportSeat == 4 ? "object-physical-weapon-firearm-smg-SDMOD_Thompson"
                : transportSeat == 7 ? "object-physical-weapon-firearm-rifle-SDMOD_M1918BAR"
                                     : "object-physical-weapon-firearm-rifle-SDMOD_M1Garand";
        void* set = E.find(qSymbol{ Hash32(cfg.character.c_str()) });
        void* orm = E.ormInstance();
        void* weaponSet = transportSeat ? E.find(qSymbol{Hash32(cfg.weapon.c_str())}) : nullptr;
        if (!set || !orm || (transportSeat && !weaponSet)) return false;
        PendingNpc pending{ cfg, set, transform, 0, vehicleUid, gunner, weaponSet };
        pending.scene = scene;
        if (sceneName) pending.sceneName = sceneName;
        pending.preloading = !scene;
        pending.waitForEncounter = scene && hostile;
        pending.transportSeat = transportSeat;
        if (transportSeat >= 5) {
            // Start on the ground beside the truck if native boarding needs a retry.
            const float behind = transportSeat == 5 ? -1.4f : -2.5f;
            const float beside = transportSeat == 7 ? 2.2f : -2.2f;
            for (int axis = 0; axis < 2; ++axis)
                pending.xf.m[3][axis] += behind * transform.m[0][axis] + beside * transform.m[1][axis];
        }
        if (pending.preloading) {
            E.preload(orm, set);
            if (weaponSet) E.preload(orm, weaponSet);
        }
        gPending.push_back(std::move(pending));
        return true;
    }

    bool QueueSceneNpc(const char* name, const char* character, const char* weapon, const char* faction,
        bool attackPlayer, bool civilian, const qMatrix44& transform, const CivilianRoute* route, bool introCast)
    {
        if (!E.ready) return false;
        void* orm = E.ormInstance();
        void* set = E.find(qSymbol{ Hash32(character) });
        void* ws = *weapon ? E.find(qSymbol{ Hash32(weapon) }) : nullptr;
        if (!orm || !set || (*weapon && !ws)) return false;

        NpcCfg cfg;
        cfg.name = name;
        cfg.character = character;
        cfg.weapon = weapon;
        cfg.faction = faction;
        cfg.objective = attackPlayer ? kObjectiveAttackTarget : -1;
        PendingNpc pending{ cfg, set, transform, 0, 0, false, ws, name, civilian };
        pending.scene = true;
        pending.preloading = false;
        pending.waitForEncounter = attackPlayer && !introCast;
        pending.introCast = introCast;
        if (route) {
            pending.hasRoute = true;
            pending.route = *route;
        }
        gPending.push_back(std::move(pending));
        return true;
    }

    void SpawnTestNpc(const char* characterSet, const char* weaponSet)
    {
        NpcCfg c;
        c.character = characterSet ? characterSet : "";
        c.weapon = weaponSet ? weaponSet : "";
        for (auto& m : gModNpcs) // a mod-declared NPC with this character keeps its mod.ini settings
            if (m.character == c.character) { c = m; if (weaponSet && *weaponSet) c.weapon = weaponSet; break; }
        Queue(c);
    }

    const char* ModNpcLabel(size_t index)
    {
        return index < gModNpcs.size() ? gModNpcs[index].label.c_str() : nullptr;
    }

    void SpawnModNpc(size_t index)
    {
        if (index >= gModNpcs.size()) return;
        const NpcCfg& c = gModNpcs[index];
        Log("npc: spawning mod NPC %s", c.name.c_str());
        Queue(c);
    }

    void PreloadIncheonPlayerWeapon()
    {
        auto* orm = E.ready ? E.ormInstance() : nullptr;
        if (!orm || gPlayerWeaponSet) return;
        gPlayerWeaponSet = E.find(qSymbol{ Hash32(kQuayPlayerWeapon) });
        if (gPlayerWeaponSet) E.preload(orm, gPlayerWeaponSet);
    }

    bool IncheonOpeningCastReady()
    {
        if (gPlayerWeaponSet) return false;
        if (!IncheonEquippedWeapon(*reinterpret_cast<void**>(Base() + kLocalPlayer))) return false;
        for (const auto* name : {"quay_guard", "allied_landing_party", "lin", "choe", "ferryman", "shopkeeper"}) {
            if (!IncheonSceneActor(name)) return false;
        }
        for (const auto* name : {"quay_guard", "allied_landing_party", "lin", "choe"}) {
            if (!IncheonEquippedWeapon(IncheonSceneActor(name))) return false;
        }
        return true;
    }

    void ProbeIncheonGroundedCast()
    {
        const auto log = [](const char* name, void* actor) {
            const auto* at = LiveScenePosition(actor);
            if (!at) return;
            const auto* bits = E.getComp(actor, 0x7A000001);
            const bool grounded = bits && (bits[0x19C] & 1);
            float ground;
            if (IncheonGroundHeight(at, ground))
                Log("incheon: ground probe %s at %.2f %.2f z=%.2f floor=%.2f grounded=%d armed=%d", name,
                    at[0], at[1], at[2], ground, grounded, IncheonEquippedWeapon(actor) != nullptr);
            else
                Log("incheon: ground probe %s at %.2f %.2f z=%.2f has no floor hit", name, at[0], at[1], at[2]);
        };
        log("player", *reinterpret_cast<void**>(Base() + kLocalPlayer));
        for (const auto* name : {"quay_guard", "allied_landing_party", "choe", "perimeter_east_a", "perimeter_south_b", "shopkeeper"})
            log(name, IncheonSceneActor(name));
    }

    void ResetIncheonNpcs()
    {
        void* orm = E.ormInstance ? E.ormInstance() : nullptr;
        SetIncheonFactionStandings(false);
        ReleaseOpeningWeapons(orm);
        if (orm) for (const auto& loadout : gAlliedLoadouts) E.release(orm, loadout.set);
        gAlliedLoadouts.clear();
        if (orm) for (auto* set : gIncheonInfantryResources) E.release(orm, set);
        gIncheonInfantryResources.clear();
        gPending.erase(std::remove_if(gPending.begin(), gPending.end(), [&](const PendingNpc& npc) {
            if (!npc.scene) return false;
            if (orm && npc.preloading) {
                E.release(orm, npc.set);
                if (npc.weaponSet) E.release(orm, npc.weaponSet);
            }
            return true;
        }), gPending.end());
        if (orm) {
            if (gPlayerWeaponSet) E.release(orm, gPlayerWeaponSet);
        }
        gPlayerWeaponSet = nullptr;
        gPlayerWeaponFrames = 0;
        gIntroAllies.clear();
        gPatrolStart = gPatrolHandoff = 0;
        for (auto& patrol : gPerimeterPatrols) {
            patrol.waypoint = 1;
            patrol.walking = false;
        }
        gSceneCombatants.clear();
        InfantryAIClearIncheonSoldiers();
        gIncheonBattlePaths.clear();
        gIncheonCoverSpots.clear();
        gIncheonSandbagSpots.clear();
        AcquireSRWLockExclusive(&gTacticalLock);
        gTacticalSnapshot = {};
        ReleaseSRWLockExclusive(&gTacticalLock);
        gCasualty = {};
        gCasualtySampleAt = 0;
        gSceneActors.clear();
        gLinUid.store(0);
        gChoeWeaponUid = 0;
        gLinReloadAt.store(0);
        gIntroOpponents.clear();
        AcquireSRWLockExclusive(&gTownLock);
        gTown.clear();
        gBattleMoves.clear();
        gInfantryPoseActors.clear();
        gGunfire = {};
        gNextGunfire = 0;
        ReleaseSRWLockExclusive(&gTownLock);
    }

    void NpcSpawnFrame(bool sceneReady, bool encounterReady)
    {
        if (!E.ready) return;
        void* orm = E.ormInstance();
        if (!orm) return;
        if (sceneReady) {
            SetIncheonFactionStandings(true);
            static ULONGLONG nextTactical = 0;
            const auto nowTact = GetTickCount64();
            if (nowTact >= nextTactical) {
                nextTactical = nowTact + 120;
                UpdateIncheonTacticalSnapshot();
            }
        }
        if (sceneReady) {
            static const auto probe = GetPrivateProfileIntA("incheon", "pedestrian_probe", 0, ".\\sdmod\\sdmod.ini");
            static ULONGLONG nextSample = 0;
            static ULONGLONG firstSample = 0;
            static bool threatSampled = false;
            const auto now = GetTickCount64();
            if (probe && now >= nextSample) {
                nextSample = now + 2000;
                if (!firstSample) firstSample = now;
                if (probe == 2 && !threatSampled && now - firstSample >= 24000) {
                    const float shot[] = {-891.f, -903.f, 4.2f};
                    ReportIncheonGunfire(shot);
                    threatSampled = true;
                }
                AcquireSRWLockShared(&gTownLock);
                for (const auto& ped : gTown) {
                    if (!IsLivingSimObject(ped.actor)) continue;
                    const auto* transform = *reinterpret_cast<uint8_t**>(ped.actor + kSimObjectTransform);
                    const auto* components = *reinterpret_cast<uint8_t**>(ped.actor + 0x68);
                    const auto* tree = components ? *reinterpret_cast<uint8_t* const*>(components + 0x70) : nullptr;
                    const auto* active = tree ? *reinterpret_cast<uint8_t* const*>(tree + 0xD0) : nullptr;
                    const auto* nav = components ? *reinterpret_cast<uint8_t* const*>(components + 0x240) : nullptr;
                    if (!transform) continue;
                    const auto& at = reinterpret_cast<const qMatrix44*>(transform + kTransformWorld)->m[3];
                    Log("incheon: pedestrian %s %.2f %.2f %.2f updates=%u action=%08X nav=%llX input=%.2f",
                        ped.name.c_str(), at[0], at[1], at[2], ped.actionUpdates,
                        active ? *reinterpret_cast<const uint32_t*>(active + 0x28) : 0u,
                        nav ? *reinterpret_cast<const uintptr_t*>(nav) - Base() : 0,
                        *reinterpret_cast<const float*>(ped.intention));
                }
                ReleaseSRWLockShared(&gTownLock);
            }
        }
        if (sceneReady) PrepareIncheonWalkPose(IncheonSceneActor("choe"));
        if (sceneReady && gPlayerWeaponSet) {
            auto* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
            if (player && E.isLoaded(orm, gPlayerWeaponSet)) {
                const bool armed = GiveWeapon(player, kQuayPlayerWeapon, gPlayerWeaponSet, gNpcCount++, true);
                Log("incheon: mission player equipped with Thompson (%d)", armed);
                if (armed && !encounterReady) gOpeningWeaponSets.push_back(gPlayerWeaponSet);
                else E.release(orm, gPlayerWeaponSet);
                gPlayerWeaponSet = nullptr;
            } else if (++gPlayerWeaponFrames >= kLoadTimeoutFrames) {
                Log("incheon: mission player weapon timed out");
                E.release(orm, gPlayerWeaponSet);
                gPlayerWeaponSet = nullptr;
            }
        }
        if (sceneReady && encounterReady) {
            ReleaseOpeningWeapons(orm);
            for (const auto& ally : gIntroAllies) {
                if (auto* actor = FindIncheonSceneObject(ally.uid)) {
                    NpcCfg allied;
                    allied.faction = "ALLIED_SPECIAL_1";
                    SetupFaction(actor, allied);
                    if (auto* ai = Component(actor, kUidAIEntity)) ai[kAIHostilityEnabled] = 1;
                    SceneCombatant sc{ally.uid, ally.name, true, 0};
                    sc.role = ClassifyInfantryRole(ally.weapon, ally.name);
                    sc.voiceFaction = ClassifyVoiceFaction(ally.character, true);
                    const char* vf = sc.voiceFaction;
                    gSceneCombatants.push_back(std::move(sc));
                    InfantryAIRegisterIncheonSoldier(actor, ally.uid, true, ally.name.c_str(), ally.weapon.c_str(), vf);
                }
            }
            gIntroAllies.clear();
            const auto now = GetTickCount64();
            if (!gPatrolHandoff) {
                gPatrolHandoff = now;
                for (const auto& patrol : gPerimeterPatrols) {
                    auto* actor = IncheonSceneActor(patrol.name);
                    if (patrol.walking && IsLivingSimObject(actor))
                        PlayIncheonActorAnimation(actor, 0x09117884, .25f, false);
                }
                Log("incheon: perimeter patrols held clear of squad cover");
            }
            const auto* player = LiveScenePosition(*reinterpret_cast<void**>(Base() + kLocalPlayer));
            const bool movedOut = player && std::hypot(player[0] + 925.4f, player[1] + 871.0f) > 9.5f;
            for (auto it = gIntroOpponents.begin(); it != gIntroOpponents.end();) {
                const auto& [uid, cfg] = *it;
                if (cfg.name.rfind("perimeter_", 0) == 0 && !movedOut && now - gPatrolHandoff < 10500) {
                    ++it;
                    continue;
                }
                auto* actor = FindIncheonSceneObject(uid);
                if (IsLivingSimObject(actor)) {
                    SetupFaction(actor, cfg);
                    if (auto* ai = Component(actor, kUidAIEntity)) {
                        ai[kAIHostilityEnabled] = 1;
                        if (!UseNativeIncheonInfantry()) Engage(actor, ai, cfg);
                    }
                    SceneCombatant sc{uid, cfg.name, false, 0};
                    sc.role = ClassifyInfantryRole(cfg.weapon, cfg.name);
                    sc.voiceFaction = ClassifyVoiceFaction(cfg.character, false);
                    const char* vf = sc.voiceFaction;
                    gSceneCombatants.push_back(std::move(sc));
                    InfantryAIRegisterIncheonSoldier(actor, uid, false, cfg.name.c_str(), cfg.weapon.c_str(), vf);
                    Log("incheon: infantry %s armed after the intro (1)", cfg.name.c_str());
                }
                it = gIntroOpponents.erase(it);
            }
            ServiceAlliedLoadouts(now);
            ServiceBattleInfantry();
            ServiceFleeingCivilians();
            ServiceQuayCombatDialogue();
        }
        else if (sceneReady) ServiceIntroPatrols();
        auto* player = *reinterpret_cast<void**>(Base() + kLocalPlayer);
        if (!player) return;
        float playerAt[3]{};
        const bool havePlayerAt = IncheonDriveProbePosition(player, playerAt);
        unsigned scenePreloads = 0;
        for (size_t i = 0; i < gPending.size();) {
            PendingNpc& p = gPending[i];
            if (p.scene && !sceneReady) {
                ++i;
                continue;
            }
            if (p.scene && !IncheonIslandActorMaySpawn(
                p.sceneName.c_str(), p.xf.m[3], havePlayerAt ? playerAt : nullptr)) {
                ++i;
                continue;
            }
            if (!p.preloading) {
                if (p.scene && scenePreloads >= 4) { ++i; continue; }
                if (p.crewVehicleUid && !VehWeaponCrewWaiting(p.crewVehicleUid)) {
                    gPending.erase(gPending.begin() + i);
                    continue;
                }
                E.preload(orm, p.set);
                if (p.weaponSet) E.preload(orm, p.weaponSet);
                p.preloading = true;
                if (p.scene) ++scenePreloads;
                Log("incheon: streaming NPC %s", p.sceneName.empty() ? p.cfg.character.c_str() : p.sceneName.c_str());
            }
            // Warm perimeter assets during the intro while preserving the battle handoff.
            const bool waitingForEncounter = p.scene && p.waitForEncounter && !encounterReady;
            if (!IncheonWarehouseCombatOpen() &&
                (p.sceneName == "quay_patrol" || p.sceneName == "quay_scout" || p.sceneName == "kpa_pier_scout")) {
                ++i;
                continue;
            }
            const bool characterReady = E.isLoaded(orm, p.set);
            const bool weaponReady = !p.weaponSet || E.isLoaded(orm, p.weaponSet);
            if (characterReady && weaponReady) {
                if (waitingForEncounter) { ++i; continue; }
                Log("npc: %s resources loaded after %d frames", p.cfg.character.c_str(), p.frames);
                PendingNpc done = p;
                gPending.erase(gPending.begin() + i);
                Finish(done, encounterReady);
                continue;
            }
            const bool crewDelayed = p.crewVehicleUid && p.cfg.faction != "INNOCENT" && p.frames >= 450;
            const bool hostileDelayed = p.cfg.faction == "HOSTILE_SPECIAL_1" && p.frames >= 600;
            if (p.scene && !p.civilian && !p.introCast && !p.triedFallback &&
                (crewDelayed || hostileDelayed)) {
                p.triedFallback = true;
                if (!characterReady) {
                    const bool hostile = p.cfg.faction == "HOSTILE_SPECIAL_1";
                    const bool rok = p.cfg.character.find("ROK") != std::string::npos;
                    const char* replacement;
                    if (hostile && strcmp(ClassifyVoiceFaction(p.cfg.character, false), "pva") == 0) {
                        replacement = "object-physical-character-SDMOD_IncheonLin";
                    } else if (hostile) {
                        replacement = p.cfg.character == "object-physical-character-SDMOD_IncheonKPA"
                            ? "object-physical-character-SDMOD_IncheonKPA16"
                            : "object-physical-character-SDMOD_IncheonKPA";
                    } else if (rok) {
                        replacement = "object-physical-character-SDMOD_IncheonROK";
                    } else {
                        replacement = "object-physical-character-SDMOD_IncheonUSRifleman";
                    }
                    if (auto* set = E.find(qSymbol{Hash32(replacement)}); set && set != p.set) {
                        E.release(orm, p.set);
                        p.set = set;
                        p.cfg.character = replacement;
                        E.preload(orm, p.set);
                        Log("incheon: %s using a reserve field uniform after delayed streaming",
                            p.sceneName.empty() ? replacement : p.sceneName.c_str());
                    }
                }
                if (!weaponReady) {
                    const bool allied = p.cfg.faction == "ALLIED_SPECIAL_1";
                    const char* replacement = allied
                        ? "object-physical-weapon-firearm-rifle-SDMOD_M1Garand"
                        : "object-physical-weapon-firearm-rifle-SDMOD_Mosin9130";
                    auto* set = E.find(qSymbol{Hash32(replacement)});
                    // Reserve weapons can be delayed too. Kar98 and Thompson are
                    // already streamed for the opening encounter on this map.
                    if (!set || !E.isLoaded(orm, set)) {
                        const char* resident = allied
                            ? "object-physical-weapon-firearm-smg-SDMOD_Thompson"
                            : "object-physical-weapon-firearm-rifle-SDMOD_Kar98";
                        if (auto* ready = E.find(qSymbol{Hash32(resident)}); ready && E.isLoaded(orm, ready)) {
                            set = ready;
                            replacement = resident;
                        }
                    }
                    if (set && set != p.weaponSet) {
                        E.release(orm, p.weaponSet);
                        p.weaponSet = set;
                        p.cfg.weapon = replacement;
                        E.preload(orm, p.weaponSet);
                        Log("incheon: %s using a reserve firearm after delayed streaming", p.sceneName.c_str());
                    }
                }
            }
            const int timeout = p.scene && IncheonSessionActive() ? 4 * kLoadTimeoutFrames : kLoadTimeoutFrames;
            if (waitingForEncounter) {
                if (p.frames < kLoadTimeoutFrames) ++p.frames;
                ++i;
                continue;
            }
            if (++p.frames > timeout) {
                Log("npc: %s never finished loading; giving up", p.cfg.character.c_str());
                E.release(orm, p.set);
                if (p.weaponSet) E.release(orm, p.weaponSet);
                gPending.erase(gPending.begin() + i);
                continue;
            }
            ++i;
        }
    }
}
