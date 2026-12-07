#pragma once
#include <cstdint>
#include <vector>
#include "mods.hh"

namespace sdmod
{
    // Mod soundbanks + per-object event substitution (audio.cc, spec: specs/AUDIO.md).
    // Call once from InstallHooks after MH_Initialize (reads each mod's mod.ini [audio]).
    void SetIncheonCinematicAudio(bool active);
    void InstallAudio(const std::vector<Mod>& mods);

    // Turret traverse sound: call every vehicle update with the turret's current yaw (radians)
    // and the frame time. Posts mod.ini [audio] turret.<vehweaponId>=start,stop[,deg/s] on the
    // vehicle's audio entity when the yaw starts / stops changing (any thread; cheap).
    void AudioTurretAngle(const char* vehweaponId, void* vehicleSimObject, float yawRad, float dt);
    // One firing loop per mounted burst, tied to the vehicle's audio entity.
    uint64_t AudioStartMountedBurst(const char* modId, void* vehicle);
    void AudioPlayMountedRound(const char* modId, void* vehicle);
    uint64_t AudioStartActorBurst(const char* modId, void* actor);
    void AudioStopBurst(const char* modId, uint64_t entity);
    bool SetIncheonVehicleEngine(void* vehicle, bool running, bool traffic);
    bool PlayIncheonCombatBark(const char* faction, const char* category, void* actor);
    bool PlayGoreSound(void* actor, const char* eventName);
    bool PlayJasonBark(void* actor, uint32_t eventId);
    bool TriggerNpcAmbientSpeech(void* npcSimObject, const char* context);
}
