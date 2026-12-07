#pragma once
#include <vector>
#include "mods.hh"

namespace sdmod
{
    // Definitive Edition Bug Fixes runtime (qolfixes.cc):
    //   1. NPC lower-body bullet pass-through fix (sanitizes inverted/degenerate Havok
    //      hkpConvexVerticesShape planes in RagdollDefinitions.perm.bin and optionally
    //      widens RagdollDefault thigh/calf capsule radius by +1.5 cm).
    //   2. Wei's default blue jacket sleeve seam fix (removes stray Bip01 root weight on
    //      T_JACKETBASE VB1 0x82A48AAF vertices v1161 and v1164).
    //
    // Call InstallQolFixes once from InstallHooks after MH_Initialize, and QolFixesFrame
    // once per in-game frame from GameFrame() on the main game thread.
    void InstallQolFixes(const std::vector<Mod>& mods);
    void QolFixesFrame();
}
