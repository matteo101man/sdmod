#pragma once
#include "mods.hh"
#include <vector>

struct IDXGISwapChain;

namespace sdmod
{
    // Initializes SPatch 2.0.3 native engine patches, hooks, AgX tonemapping, and Mod Manager settings UI.
    void InstallSpatch(const std::vector<Mod>& mods);

    // Per-frame main-thread service (called from content.cc::GameFrame).
    void SpatchFrame();

    // Render-thread Present tap (called from spawnmenu.cc::HookPresent).
    // Drives RTSS-style QPC CustomFrameLimiter and fallback AgX hook attachment.
    void SpatchOnPresent(IDXGISwapChain* chain);

    // In-memory UI localization tap (called from content.cc::HookGetString).
    // Replaces "FXAA" with "SMAA" when SMAA UI label override is active.
    const char* SpatchTranslateString(const char* origStr);

    // Optional HealthComponent::ApplyHealthDamage tap (called from gore.cc::HookApplyHealthDamage).
    void SpatchOnDamage(void* healthComp, int iDamage, void* attacker);
}
