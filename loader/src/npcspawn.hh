#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
// Test spawn of an AI character (armed thug) in front of the local player. Game thread only.
namespace sdmod
{
    namespace eng { struct qMatrix44; }
    // Resolve and prologue-check every engine function used below (no hooks). Call once after
    // DetectBuild() (e.g. from InstallHooks). Returns false when the core spawn path is unavailable.
    bool InstallNpcSpawn();
    // Queue a spawn of PropertySet `characterSet` ~4 m in front of the player, facing him, and
    // (when weaponSet is non-empty) give him that weapon PropertySet in hand. The character's
    // TrueCrowd model is requested first; the spawn itself happens in NpcSpawnFrame() once loaded.
    // If a mod declares an [npc.*] with this character, its settings (objective=attack by
    // default, faction, ...) apply; <game>\sdmod\sdmod.ini [npc] overrides for tests.
    void SpawnTestNpc(const char* characterSet, const char* weaponSet);
    bool QueueVehicleCrew(uint32_t vehicleUid, bool hostile, bool gunner, const eng::qMatrix44& transform, const char* character = nullptr, bool scene = false, const char* sceneName = nullptr, int transportSeat = 0, bool civilian = false);
    struct CivilianRoute { float walkTo[3], shelter[3]; bool indoor = false; };
    void ReportIncheonGunfire(const float* position);
    bool QueueSceneNpc(const char* name, const char* character, const char* weapon, const char* faction,
        bool attackPlayer, bool civilian, const eng::qMatrix44& transform, const CivilianRoute* route,
        bool introCast = false);
    void* IncheonSceneActor(const char* name);
    bool IncheonHeadTrack(void* actor, const float* focus);
    void SetIncheonCinematicActors(bool active);
    bool IsIncheonCinematicActor(void* actor);
    void* IncheonGuardRifle();
    bool IsIncheonMissionCivilian(void* actor);
    bool IncheonScriptedDeath(void* actor);
    bool IncheonCasualtyProbeInjure(void* actor);
    bool SetIncheonCivilianDestination(const char* name, const float* position);
    void ServiceIncheonEscort(void* actor);
    bool IsLivingSimObject(void* actor);
    void ReportIncheonReload(void* actor);
    const char* ModNpcLabel(size_t index);
    void SpawnModNpc(size_t index);
    // Call every in-game frame on the game thread (e.g. from GameFrame()).
    void PreloadIncheonPlayerWeapon();
    bool IncheonOpeningCastReady();
    void ProbeIncheonGroundedCast();
    bool IsIncheonAlliedFireAtCivilian(void* shooter, void* victim);
    void* IncheonEquippedWeapon(void* actor);
    bool EnsureIncheonGuardRifle(void* actor);
    void ResetIncheonNpcs();
    void SetIncheonBattlePaths(std::vector<std::array<float, 3>> points);
    void AddIncheonCoverSpot(const float* position, bool sandbag);
    const std::vector<std::array<float, 3>>& IncheonSandbagCoverSpots();
    bool IncheonWaypointStep(const float* from, const float* goal, float* out);
    enum class IncheonArmedPace : uint8_t { Inactive, Idle, Walk, Run, RifleIdle, RifleWalk, RifleRun };
    enum class IncheonArmedAnimation : uint8_t { Shared, Native, RifleAim };
    void PlayIncheonArmedLocomotion(void* characterController, IncheonArmedPace pace, IncheonArmedAnimation animation);
    struct IncheonTacticalMarker {
        float x, y, z;
        float heading; // radians
        uint8_t team;  // 0 = communist (KPA/PVA), 1 = allied (UN/ROK), 2 = objective
        uint8_t kind;  // 0 = infantry, 1 = vehicle/gunner, 2 = objective
    };
    struct IncheonTacticalSnapshot {
        float playerX = 0.f, playerY = 0.f, playerZ = 0.f;
        float playerFwdX = 1.f, playerFwdY = 0.f;
        bool hasPlayer = false;
        int alliedAlive = 0;
        int enemyAlive = 0;
        bool hasObjective = false;
        float objectivePos[3]{};
        wchar_t objectiveCaption[128]{};
        std::vector<IncheonTacticalMarker> markers;
    };
    void GetIncheonTacticalSnapshot(IncheonTacticalSnapshot& out);
    unsigned IncheonInfantryCompareMode();
    void NpcSpawnFrame(bool sceneReady, bool encounterReady);
}
