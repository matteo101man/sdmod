#pragma once
#include "mods.hh"
#include <windows.h>
#include <cstdint>
#include <vector>

namespace sdmod
{
    // Initializes the Expanded Movesets melee combat runtime: loads config from
    // sdmod\mods\expanded_movesets\mod.ini, loads expanded_movesets.sdanim (SDEM v2),
    // resolves verified GOG CL492282 engine APIs, and registers the native Mod Manager
    // settings provider ("expanded_movesets").
    void InstallExpandedMovesets(const std::vector<Mod>& mods);

    // Per-frame main-thread tick (called from content.cc::GameFrame()).
    void ExpandedMovesetsFrame();

    // Worker-thread-safe skeletal pose override (called from incheon_gait.cc::HookWalkPose /
    // Creature::ApplyPoseDrivers 0x3B88E0).
    void ExpandedMovesetsApplyPose(void* creature);

    // Suppresses stock combat/locomotion intention when Wei or a paired/reacting victim is
    // driven by an Expanded Movesets move (called from npcspawn.cc::HookEscortLocomotion /
    // ActionController::Update 0x272D40).
    bool ExpandedMovesetsApplyIntention(void* controller, float timestep);

    // Filters Wei's Intention during Intention::operator= (0x26A250, called from
    // npcspawn.cc::HookCivilianIntention) so stock unarmed strikes, counters, and
    // grapples never leak into HumanDriver / PlayerAI / ActionTree.
    // Returns true if srcIntent was copied+filtered into outIntent[0x348] for Wei.
    bool ExpandedMovesetsFilterIntentionCopy(void* destIntent, const void* srcIntent, uint8_t outIntent[0x348]);

    // Applies collision-safe root motion / knockback velocity via Havok mAdditiveVelocity
    // and freezes capsule drift during paired sync moves (called from
    // npcspawn.cc::HookEscortPhysics / CharacterPhysicsComponent::Update 0x477050).
    bool ExpandedMovesetsApplyPhysics(uint8_t* physics, float timestep, float outVel[2]);

    // Observes and optionally swallows keyboard/mouse combat inputs from WndProc (called from
    // spawnmenu.cc::HookInputMessage 0xA3BB40). Returns true if the message was consumed
    // to replace Wei's default unarmed melee/grapple/counter input.
    bool ExpandedMovesetsOnInput(HWND window, UINT msg, WPARAM wParam, LPARAM lParam);

    // Intercepts incoming melee hits on Wei during an active counter/parry window (or while
    // locked in a paired move) and launches a paired counter throw/suplex/parry slam
    // (called from gore.cc::HookHitReactionHandle 0x534680 / HookApplyHealthDamage 0x5221C0).
    // Returns true if the incoming hit was countered/suppressed.
    bool ExpandedMovesetsOnIncomingHit(void* target, void* attacker, const uint8_t* hitRecord);

    // Returns true if the actor (by SimObject UID) is currently controlled by Expanded Movesets.
    bool ExpandedMovesetsIsActorControlled(uint32_t simUid);

    // Shares the current RMB/LT lock-on target & combat state with Playable Jason's NPC conversation system.
    // Returns true if Expanded Movesets is enabled and actively tracking lock-on this frame.
    bool ExpandedMovesetsGetLockInfo(void** outTargetSimObj, bool* outLockHeld, bool* outBusyInCombat);

    // Returns true if the most recent input came from an XInput gamepad.
    bool ExpandedMovesetsUsingGamepad();
}
