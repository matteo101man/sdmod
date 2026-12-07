#pragma once
#include <vector>
#include "mods.hh"

namespace sdmod
{
    // Lip flap for mod voices (lipsync.cc, spec: specs/CHARACTER.md section 9).
    // Call once from InstallHooks after MH_Initialize (reads each mod's mod.ini [lipsync]).
    void BeginIncheonLipSync(void* actor, uint32_t event);
    void StopIncheonLipSync(void* actor);
    void LipsyncApplyPose(void* creature);
    void InstallLipsync(const std::vector<Mod>& mods);
}
