#pragma once
#include <vector>
#include "mods.hh"

namespace sdmod
{
    // Native gore & dismemberment runtime (gore.cc).
    // Call InstallGore once from InstallHooks after MH_Initialize, and GoreFrame once per
    // in-game frame from GameFrame() on the main game thread.
    void InstallGore(const std::vector<Mod>& mods);
    void GoreFrame();
    bool GoreInstalled();
    bool GoreIsDismembered(uint32_t simUid);
}
