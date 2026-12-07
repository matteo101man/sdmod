#pragma once

namespace sdmod
{
    bool BeginIncheonIntro(bool capture);
    void UpdateIncheonIntro();
    void ResetIncheonIntro();
    bool IncheonIntroActive();
    void SkipIncheonIntro();
    bool IncheonIntroCamera(float* eye, float* look, float& blendToGameplay);
    const wchar_t* IncheonSubtitle();
    const wchar_t* IncheonObjective();
    bool IncheonCurrentObjective(float* posOut, wchar_t* captionOut, size_t captionCap);
    void RestartIncheonOperation();
    bool IncheonMissionHasEvacuees();
    bool IncheonWarehouseCombatOpen();
    bool LoadIncheonIslandObjectives(const char* scenario);
    bool IncheonIslandActorMaySpawn(const char* name, const float* spawn, const float* player);
    unsigned IncheonMissionPhase();
    void StartIncheonGameplay(bool capture);
    bool IncheonReinforcementsReleased();
    void UpdateIncheonMission(bool ready, bool probe);
    bool PlayIncheonCombatCue(const char* id, void* speakerOverride = nullptr);
    bool ShowIncheonTacticalCallout(const wchar_t* subtitle, const char* faction, const char* category, void* speaker, unsigned long long durationMs = 4200);
}
