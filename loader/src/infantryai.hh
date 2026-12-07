#pragma once
#include "mods.hh"
#include "incheon_gait.hh"
#include <cstdint>
#include <vector>

namespace sdmod
{
    void InstallInfantryAI(const std::vector<Mod>& mods);
    void InfantryAIFrame();

    // Hook taps called from existing engine hooks (avoids double-hooking MinHook targets)
    bool InfantryAIApplyIntention(void* controller, float timestep);
    bool InfantryAIApplyPhysics(uint8_t* physics, float timestep, float outVel[2]);
    void InfantryAIApplyPose(void* creature);
    bool InfantryAIWalkMotion(void* creature, InfantryWalkMotion& motion);

    // Applies a clip from the tactical pose bank to any creature (full body) at clip time `seconds` with blend weight 0..1. Returns false if the clip is unknown.
    bool InfantryAIApplyClipToCreature(void* creature, const char* clip, float seconds, float weight);
    float InfantryAIClipDuration(const char* clip);

    // Bullet / Damage / Death / Explosion taps
    bool InfantryAIOnFireBullet(void* owner, const float* pos, const float* muzzleDir,
        const float* velocity, float outPos[3], float outDir[3], float outVel[3], bool& modified);
    // Returns true if lethal hit was intercepted and converted into Downed/Last Stand (clamps iDamage in-place).
    bool InfantryAIOnDamage(void* healthComp, int& iDamage, void* attacker,
        const uint8_t* hitRecord, bool bProjectileDamage);
    void InfantryAIOnDeath(void* victim, const uint8_t* hitRecord);
    void InfantryAIOnExplosion(const float* pos);

    // F9 Spawn Menu category callbacks ("InfantryAI" tab)
    const char* InfantryAIMenuLabel(size_t index);
    void InfantryAIMenuAction(size_t index);

    // Tactical HUD snapshot for D3D11 overlay (rendered in spawnmenu.cc)
    struct InfantryAIHudInfo
    {
        bool visible = false;
        int alliedTotal = 0;
        int alliedDowned = 0;
        int alliedSuppressed = 0;
        int hostileTotal = 0;
        int hostileSurrendered = 0;
        int hostileBroken = 0;
        int emplacements = 0;
        bool surrenderEnabled = true;
        char orderLine[96]{};
        char statusLine[128]{};
    };
    void GetInfantryAIHudInfo(InfantryAIHudInfo& out);

    // Query if actor is currently downed/surrendered (used by gore.cc to skip dismembering downed soldiers)
    bool InfantryAIIsDownedOrSurrendered(uint32_t simUid);
    bool InfantryAIIsSurrendered(uint32_t simUid);
    bool InfantryAIWantsUnarmed(uint32_t simUid);
    bool InfantryAIManagesActor(uint32_t simUid);

    // Incheon integration: register existing Incheon allied/hostile soldiers into InfantryAI
    void InfantryAIRegisterIncheonSoldier(void* actor, uint32_t simUid, bool allied,
        const char* sceneName, const char* weaponSet, const char* voiceFaction);
    bool InfantryAIQueueEmplacement(const float pos[3], float yawRadians, uint32_t gunnerUid = 0);
    void InfantryAIClearIncheonSoldiers();
}
