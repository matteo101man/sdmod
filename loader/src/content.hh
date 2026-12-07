#pragma once
#include <stdint.h>
#include <vector>
#include "mods.hh"

namespace sdmod
{
    // Install the item-profile fallback hooks (call after MH_Initialize, before boot runs).
    void InstallContentHooks(const std::vector<Mod>& mods);
    // After weapon StaticInit: preload, assign item slots, load mod XML, register weapons.
    void RegisterContent(std::vector<Mod>& mods);
    uint8_t* FindRegisteredWeaponType(uint32_t uid);
    bool IsRegisteredWeaponType(const uint8_t* type);
    // Called on the game thread every in-game frame: debug spawn hotkey.
    void GameFrame();
    bool IncheonInstalled();
    bool IncheonSessionActive();
    bool IncheonEncounterReady();
    bool IncheonStoryEnabled();
    void SetIncheonSession(bool active, bool freeRoam = false);
    bool IncheonFreeRoam();
    bool IncheonMapPlayerPosition(float* xy);
}
