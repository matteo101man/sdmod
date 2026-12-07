#pragma once
#include "mods.hh"
#include <vector>

namespace sdmod
{
    // Playable Jason runtime: settings persistence, Mod Manager provider, and GTA-style gameplay barks.
    void InstallPlayableJason(const std::vector<Mod>& mods);
    void PlayableJasonFrame();

    bool IsJasonModActive();
    bool IsJasonModelEnabled();
    const char* GetJasonPlayerPropSetName();
    bool IsJasonVoiceEnabled();
    bool IsJasonLipsyncEnabled();
    bool IsJasonNpcInteractEnabled();
    bool IsJasonNpcInteractActive();
}
