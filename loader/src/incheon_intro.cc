#include "incheon_intro.hh"
#include "incheon_render.hh"
#include "engine.hh"
#include "npcspawn.hh"
#include "game.hh"
#include "audio.hh"
#include "content.hh"
#include "infantryai.hh"
#include "log.hh"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <array>
#include <sstream>
#include <string>
#include <vector>

namespace sdmod
{
    // The same HUD, letterbox, curtains, subtitles, and skip prompt used by the game's native NIS sequences.
    static constexpr Func kShowLetterbox{ "UIHK_NISOverlay::ShowLetterBox", 0x610B70, 0x610D10, "48 8B 05 21 00 E2 01 48 85 C0" };
    static constexpr Func kHideLetterbox{ "UIHK_NISOverlay::HideLetterBox", 0x5ED0B0, 0x5ED250, "48 8B 05 E1 3A E4 01 48 85 C0" };
    static constexpr Func kShowCurtains{ "UIHK_NISOverlay::ShowCurtains", 0, 0x60D560, "40 53 48 83 EC 30 0F B6 DA 48 8B 15 C8 37 E2 01" };
    static constexpr Func kHideCurtains{ "UIHK_NISOverlay::HideCurtains", 0, 0x5ECE40, "48 83 EC 38 0F B6 C2 48 8B 15 EA 3E E4 01 48 85" };
    static constexpr Func kSetSkipPrompt{ "UIHK_NISOverlay::Flash_SetSkipButtonPromptVisible", 0, 0x5E0DE0, "4C 8B DC 57 48 83 EC 70 49 C7 43 B8 FE FF FF FF" };
    static constexpr Func kQAlloc{ "qMalloc", 0, 0x187C90, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48" };
    static constexpr Func kSubMsgCtor{ "UISubtitleMessage::ctor", 0, 0x3E05D0, "48 89 4C 24 08 41 56 48 83 EC 30 48 C7 44 24 20" };
    static constexpr Func kQueueSubMsg{ "UIHKTextOverlay::QueueMessage", 0, 0x5FEF70, "48 8B C4 41 56 48 81 EC A0 00 00 00 48 C7 40 88" };
    static constexpr Func kStopAllSubs{ "UIHKTextOverlay::StopAllSubtitles", 0, 0x612660, "48 83 C1 18 E9 97 39 FC FF CC CC CC CC CC CC CC" };
    static constexpr Func kCamAddShake{ "GameCameraComponent::AddShakeAmplitude", 0, 0x3BEFC0, "48 89 5C 24 08 57 48 83 EC 30 0F 29 74 24 20 48" };
    static constexpr Func kCamSetDutch{ "GameCameraComponent::SetDutch", 0, 0x3CC120, "40 53 48 83 EC 30 0F 29 74 24 20 0F 28 F0 48 8D" };
    static constexpr Func kCamResetDutch{ "GameCameraComponent::ResetDutch", 0, 0x3C8BC0, "48 83 EC 28 C6 05 96 65 00 02 00 C7 05 7F 9B CA" };
    static constexpr Func kSetHud{ "UIHKScreenHud::SetVisible", 0x60C670, 0x60C810, "48 83 EC 28 38 0D 16 1B A8 01" };
    static constexpr uintptr_t kHudVisible = 0x208E330;
    static constexpr uintptr_t kTextOverlayScreen = 0x2430D38;
    static constexpr uintptr_t kLetterboxRequested = 0x2430D4B;

    using OverlayCall = void(__fastcall*)();
    using SetHud = void(__fastcall*)(bool);
    using CurtainCall = void(__fastcall*)(float, bool);
    using SkipPromptCall = void(__fastcall*)(void*, void*, bool);
    static OverlayCall gHideLetterbox;
    static SetHud gSetHud;
    static std::atomic<bool> gIntroShotShake{false};

    bool ConsumeIncheonIntroShotShake() { return gIntroShotShake.exchange(false); }

    struct SubtitleGFxValue {
        void* pPrev = nullptr;
        void* pNext = nullptr;
        void* pObjectInterface = nullptr;
        uint32_t type = 0;
        uint32_t pad = 0;
        union { const char* str; double num; bool b; } val{};
        uint64_t extra = 0;
    };
    static_assert(sizeof(SubtitleGFxValue) == 0x30);

    static void* NativeTextOverlayMovie(uint8_t*& outScreen)
    {
        outScreen = *reinterpret_cast<uint8_t**>(Base() + kTextOverlayScreen);
        if (!outScreen) return nullptr;
        auto* renderable = *reinterpret_cast<uint8_t**>(outScreen + 0x60);
        return renderable ? *reinterpret_cast<void**>(renderable + 0x140) : nullptr;
    }

    static void ShowNativeSubtitle(const wchar_t* wideText, ULONGLONG durationMs)
    {
        uint8_t* screen = nullptr;
        void* movie = NativeTextOverlayMovie(screen);
        if (!screen || !movie || !wideText || !*wideText) return;
        char utf8[512]{};
        const int n = WideCharToMultiByte(CP_UTF8, 0, wideText, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
        if (n <= 1) return;
        static constexpr Func kSetSubsVisible{ "UIHKTextOverlay::Flash_SetSubtitlesVisible", 0, 0x5E1100,
            "4C 8B DC 57 48 83 EC 60 49 C7 43 B8 FE FF FF FF" };
        static constexpr Func kGfxSetVar{ "GFxMovie::SetVariable", 0, 0x90EB90,
            "48 8B 49 18 48 8B 01 48 FF A0 80 01 00 00" };
        static constexpr Func kGfxInvoke{ "GFxMovie::Invoke", 0, 0x8E6750,
            "48 8B 49 18 4C 8B 11 49 FF A2 C0 01 00 00" };
        static const auto setSubsVis = reinterpret_cast<void(__fastcall*)(void*, void*, bool)>(Resolve(kSetSubsVisible));
        static const auto setVar = reinterpret_cast<bool(__fastcall*)(void*, const char*, const SubtitleGFxValue*, int)>(Resolve(kGfxSetVar));
        static const auto invoke = reinterpret_cast<bool(__fastcall*)(void*, const char*, void*, const SubtitleGFxValue*, uint32_t)>(Resolve(kGfxInvoke));
        if (!setVar || !invoke) return;
        // Enable UIHKTextOverlay's native Scaleform subtitles_1 widget and drive the exact Flash
        // sequence used by UIHKTextOverlay::ShowSubtitle (0x5F3340): SetVariable htmlText + Invoke showSubtitle_1.
        screen[0x99] = 1;
        if (setSubsVis) setSubsVis(screen + 0x90, screen, true);
        SubtitleGFxValue htmlVal{};
        htmlVal.type = 6; // VT_String
        htmlVal.val.str = utf8;
        setVar(movie, "subtitles_1.m_text.dispTxt.htmlText", &htmlVal, 1);
        SubtitleGFxValue args[5]{};
        args[0].type = 6; args[0].val.str = utf8;
        args[1].type = 5; args[1].val.num = 0.15; // fadeIn seconds
        args[2].type = 5; args[2].val.num = 0.25; // fadeOut seconds
        args[3].type = 6; args[3].val.str = "FFFFFF"; // native white subtitle color
        args[4].type = 6; args[4].val.str = "";
        (void)durationMs;
        const bool ok = invoke(movie, "showSubtitle_1", nullptr, args, 5);
        static int subLogs = 0;
        if (subLogs++ < 6) Log("incheon: native Scaleform subtitle shown ok=%d text=%.48s", ok, utf8);
    }

    static void ClearNativeSubtitles(bool fadeOut)
    {
        uint8_t* screen = nullptr;
        void* movie = NativeTextOverlayMovie(screen);
        static const auto stop = reinterpret_cast<void(__fastcall*)(void*, bool)>(Resolve(kStopAllSubs));
        if (screen && stop) stop(screen + 0x90, fadeOut);
        static constexpr Func kGfxInvoke{ "GFxMovie::Invoke", 0, 0x8E6750,
            "48 8B 49 18 4C 8B 11 49 FF A2 C0 01 00 00" };
        static const auto invoke = reinterpret_cast<bool(__fastcall*)(void*, const char*, void*, const SubtitleGFxValue*, uint32_t)>(Resolve(kGfxInvoke));
        if (movie && invoke) {
            SubtitleGFxValue slot{};
            slot.type = 6; // VT_String
            slot.val.str = "subtitles_1";
            invoke(movie, "fadeOutSubtext", nullptr, &slot, 1);
        }
    }

    static void SetNativeSkipPrompt(bool visible)
    {
        auto* screen = *reinterpret_cast<uint8_t**>(Base() + kTextOverlayScreen);
        static const auto setPrompt = reinterpret_cast<SkipPromptCall>(Resolve(kSetSkipPrompt));
        if (screen && setPrompt) setPrompt(screen + 0x198, screen, visible);
    }

    static void SetNativeDutch(float angle)
    {
        static const auto setDutch = reinterpret_cast<void(__fastcall*)(float, bool)>(Resolve(kCamSetDutch));
        static const auto resetDutch = reinterpret_cast<void(__fastcall*)(bool)>(Resolve(kCamResetDutch));
        if (angle != 0.f && setDutch) setDutch(angle, false);
        else if (resetDutch) resetDutch(false);
    }
    static std::atomic<ULONGLONG> gIntroStart{0};
    static std::atomic<bool> gSkip{false};
    static std::atomic<float> gIncidentOffset[2];
    static bool gShotCaptured, gAfterShotCaptured, gAimCaptured, gBloodPoolPlaced, gYunWalking, gYunAtWall;
    static bool gCaptureIntro, gHandoffHeld, gFaceCaptured, gCoverReady, gFerryCaptured, gOverlookCaptured, gYunShoved, gYunCapture, gGuardAimed, gRifleCueRequested, gIncidentFired;
    static ULONGLONG gRestoreHudUntil;
    static ULONGLONG gGameplayCaptureStart;
    static size_t gGameplayCaptureIndex;
    bool IncheonWorldMapOpen();
    bool IncheonPauseMenuOpen();
    void QueueIncheonWorldMapProbe();
    void QueueIncheonPauseMenuProbe();
    bool OpenModMenu();
    bool IsModMenuActive();
    void TriggerIncheonPauseQuitProbe(bool confirmDialog);
    static constexpr const char* kCoverSquad[] = {"wilcox", "han", "reed"};
    static bool gSquadPosed[_countof(kCoverSquad)];
    static float gReedHandoffMark[3];
    static ULONGLONG gCoverRetryAt;
    static int gShot;
    static size_t gLineIndex;
    static ULONGLONG gNextLineAt, gSubtitleUntil;
    static std::atomic<const wchar_t*> gSubtitle{nullptr};
    static uint8_t* gProtectedHealth;
    static uint8_t gSavedPlayerProtection;

    static void SetNativeNisPlayerProtection(bool active)
    {
        auto* player = *reinterpret_cast<uint8_t**>(Base() + eng::kLocalPlayer);
        auto* components = player ? *reinterpret_cast<uint8_t**>(player + 0x68) : nullptr;
        auto* health = components ? *reinterpret_cast<uint8_t**>(components + 0x60) : nullptr;
        if (active && health && !gProtectedHealth) {
            // The stock NIS setup saves this HealthComponent flag at GOG 0x3E4277.
            gProtectedHealth = health;
            gSavedPlayerProtection = health[0x75];
            health[0x75] = 1;
        } else if (!active && gProtectedHealth) {
            if (health == gProtectedHealth) health[0x75] = gSavedPlayerProtection;
            gProtectedHealth = nullptr;
        }
    }

    bool PlayIncheonDialogue(const char* event, void* actor);
    bool SetIncheonNativeRifleAim(void* actor, void* target);
    bool PullIncheonNativeRifleTrigger(void* actor);
    bool IncheonNativeRifleCueReady();
    bool IncheonExecutionBloodPool(void* victim);
    void SetIncheonCinematicWalk(void* actor, const float* destination);
    static bool StageCrouch(const char* role);
    bool PlayIncheonActorAnimation(void* actor, uint32_t clip, float blend, bool loop = false);
    bool IncheonRifleMuzzleFlash(void* actor, void* rifle);
    bool IncheonExecutionImpact(void* actor, void* source, void* rifle);
    bool IncheonFaceActor(void* actor, const float* target);
    bool IncheonDialoguePose(void* actor, float* center, float* forward, bool crouched);
    static SRWLOCK gCloseupLock = SRWLOCK_INIT;
    struct Closeup {
        float head[3], forward[3];
        int cut;
        bool ready;
    };
    static Closeup gCloseup;

    struct QuayLine
    {
        const char *id, *speaker, *event, *stop;
        ULONGLONG duration;
        const wchar_t* subtitle;
    };
    #include "incheon_dialogue.inc"
    static const QuayLine* gPlaying;
    static bool gCombatReady;
    static ULONGLONG gCombatLastPlayed[_countof(kQuayCombat)];
    static bool gCombatPlayedOnce[_countof(kQuayCombat)];
    static ULONGLONG gNextCombatAt;
    enum class QuayStage { waiting, waterfront, warehouse, depot, garrison, landing, complete };
    static std::atomic<QuayStage> gQuayStage;
    static std::atomic<const wchar_t*> gObjective{nullptr};
    static size_t gResolutionLine;
    static ULONGLONG gResolutionAt, gStageAt, gReinforcementAt, gCompletionUntil;
    static bool gProbeMoved;
    bool IncheonMissionProbeMove(const float* destination);
    static constexpr const char* kQuayPatrol[] = {
        "choe", "lin", "quay_patrol", "quay_scout", "kpa_pier_scout", "quay_vehicle_gunner"
    };
    static bool gPatrolSeen[_countof(kQuayPatrol)], gPatrolDown[_countof(kQuayPatrol)];
    static constexpr float kStreet[] = {-912.f,-874.5f,4.2f};
    static constexpr float kWarehouse[] = {-951.f,-922.f,4.2f};
    static constexpr float kRidge[] = {-854.f,-996.f,10.32f};
    struct IslandDefender {
        std::string name;
        bool down = false;
    };
    struct IslandObjective {
        float position[3]{};
        float radius = 0.f;
        wchar_t caption[128]{};
        std::vector<IslandDefender> defenders;
    };
    static std::vector<IslandObjective> gIslandObjectives;
    static bool gIslandMission;
    bool IncheonDriveProbePosition(void* actor, float* position);
    bool IncheonCoverTrace(const float* from, const float* to);

    struct Shot
    {
        const QuayLine* lines;
        size_t count;
        float eyeFrom[3], eyeTo[3], lookFrom[3], lookTo[3];
        const char* capture;
    };

    static constexpr Shot kShots[] = {
        { kQuayArrival, _countof(kQuayArrival), {-940.2f,-833.f,10.5f}, {-937.2f,-832.2f,9.3f}, {-927.f,-820.7f,1.7f}, {-927.f,-820.7f,1.7f},
          "sdmod\\incheon-intro-harbor.bmp" },
        { kQuaySearch, _countof(kQuaySearch), {-917,-872,6.3f}, {-916,-874,6.f}, {-913,-877,5.3f}, {-913,-877,5.2f},
          "sdmod\\incheon-intro-town.bmp" },
        { kQuayShot, _countof(kQuayShot), {-911.8f,-873.85f,5.72f}, {-911.8f,-873.85f,5.72f}, {-911.8f,-877.1f,5.14f}, {-911.8f,-877.1f,5.14f},
          "sdmod\\incheon-intro-incident.bmp" },
        { kQuayHandoff, _countof(kQuayHandoff), {-927.6f,-867.2f,5.9f}, {-927.6f,-867.2f,5.9f}, {-922.3f,-871.f,5.1f}, {-922.3f,-871.f,5.1f},
          "sdmod\\incheon-intro-landing.bmp" }
    };

    static constexpr ULONGLONG kCueLead = 2100, kLineGap = 730;
    static constexpr float kCoverEye[] = {-928.4f, -866.9f, 5.85f};
    static constexpr float kCoverLook[] = {-924.1f, -870.1f, 5.10f};
    static constexpr ULONGLONG kYunPlea = kCueLead + kQuaySearch[0].duration + kQuaySearch[1].duration + 2 * kLineGap;
    static constexpr ULONGLONG kYunShove = kYunPlea + kQuaySearch[2].duration + 240;
    static constexpr ULONGLONG kYunWalk = kYunPlea + kQuaySearch[2].duration + kLineGap +
        kQuaySearch[3].duration + 530;
    static constexpr float kYunEyeFrom[] = {-915.0f, -873.2f, 5.62f};
    static constexpr float kYunEyeTo[] = {-914.0f, -872.7f, 5.74f};
    static constexpr float kYunLookFrom[] = {-910.6f, -875.7f, 5.42f};
    static constexpr float kYunLookTo[] = {-910.6f, -874.4f, 5.32f};

    static ULONGLONG ShotDuration(const Shot& shot)
    {
        ULONGLONG duration = kCueLead + 875;
        for (size_t i = 0; i < shot.count; ++i) duration += shot.lines[i].duration + kLineGap;
        if (shot.lines == kQuaySearch) duration += 3300;
        if (shot.lines == kQuayShot) duration += 950;
        return duration;
    }

    static int ShotAt(ULONGLONG age, ULONGLONG& elapsed)
    {
        elapsed = age;
        for (int i = 0; i < static_cast<int>(_countof(kShots)); ++i) {
            const auto duration = ShotDuration(kShots[i]);
            if (elapsed < duration) return i;
            elapsed -= duration;
        }
        return -1;
    }

    static void* Speaker(const char* name)
    {
        if (!strcmp(name, "wilcox")) return *reinterpret_cast<void**>(Base() + eng::kLocalPlayer);
        if (!strcmp(name, "han")) return IncheonSceneActor("quay_guard");
        if (!strcmp(name, "reed")) return IncheonSceneActor("allied_landing_party");
        return IncheonSceneActor(name);
    }

    static void FaceConversation(const char* role, const char* listener, bool reciprocate)
    {
        auto* speaker = Speaker(role);
        auto* other = Speaker(listener);
        if (!strcmp(role, "lin") && !strcmp(listener, "ferryman")) {
            float at[3];
            if (IncheonDriveProbePosition(speaker, at)) IncheonFaceActor(other, at);
            if (IncheonDriveProbePosition(other, at)) IncheonFaceActor(speaker, at);
        }
        const bool atCover = !strcmp(role, "reed") || !strcmp(role, "han") || !strcmp(role, "wilcox");
        if (atCover && gShot == 0) {
            const auto face = [](const char* name, void* toward) {
                if (strcmp(name, "wilcox") != 0) return; // NPCs keep their shoulders against their own crate.
                float at[3];
                if (!IncheonDriveProbePosition(toward, at)) return;
                if (IncheonFaceActor(Speaker(name), at)) StageCrouch(name);
            };
            face(role, other);
            if (reciprocate) face(listener, speaker);
        }
        const auto turn = [atCover](void* self, void* toward) {
            float at[3];
            if (!IncheonDriveProbePosition(toward, at)) return;
            at[2] += atCover ? 1.18f : 1.55f;
            IncheonHeadTrack(self, at);
        };
        turn(speaker, other);
        if (reciprocate) turn(other, speaker);
    }

    static bool TrackSpeaker(void* actor, int cut, bool crouched)
    {
        float head[3], forward[3];
        if (!IncheonDialoguePose(actor, head, forward, crouched)) return false;
        const float length = std::hypot(forward[0], forward[1]);
        if (length < .1f) return false;
        forward[0] /= length;
        forward[1] /= length;
        AcquireSRWLockExclusive(&gCloseupLock);
        if (!gCloseup.ready || gCloseup.cut != cut) {
            gCloseup.cut = cut;
            gCloseup.ready = true;
            std::copy_n(head, 3, gCloseup.head);
            std::copy_n(forward, 3, gCloseup.forward);
        } else {
            for (int i = 0; i < 3; ++i) {
                gCloseup.head[i] += (head[i] - gCloseup.head[i]) * .15f;
                gCloseup.forward[i] += (forward[i] - gCloseup.forward[i]) * .15f;
            }
        }
        ReleaseSRWLockExclusive(&gCloseupLock);
        return true;
    }

    static void ClearLine(bool stop)
    {
        if (gPlaying && stop) PlayIncheonDialogue(gPlaying->stop, Speaker(gPlaying->speaker));
        gPlaying = nullptr;
        gSubtitle.store(nullptr);
        ClearNativeSubtitles(true);
    }

    static void ClearCloseup()
    {
        AcquireSRWLockExclusive(&gCloseupLock);
        gCloseup = {};
        ReleaseSRWLockExclusive(&gCloseupLock);
    }

    static bool StageCrouch(const char* role)
    {
        auto* actor = Speaker(role);
        const uint32_t idle = !strcmp(role, "reed") ? 0x07530B08 :
            !strcmp(role, "han") ? 0x0904839E : 0xE6318FDE;
        return PlayIncheonActorAnimation(actor, idle, .12f, true) ||
            PlayIncheonActorAnimation(actor, 0xE6318FDE, .08f, true) ||
            PlayIncheonActorAnimation(actor, 0x0904839E, .1f, true) ||
            PlayIncheonActorAnimation(actor, 0x07530B08, .18f, true) ||
            PlayIncheonActorAnimation(actor, 0x51947950, .18f, true);
    }

    static void ServiceCoverLooks(int shot, ULONGLONG elapsed, const QuayLine* speaking)
    {
        if (shot != 0 && shot != 3) return;
        static constexpr float street[] = {-913.f, -875.f, 5.35f};
        for (unsigned i = 1; i < _countof(kCoverSquad); ++i) {
            const char* role = kCoverSquad[i];
            if (!gSquadPosed[i] || (speaking && !strcmp(speaking->speaker, role))) continue;
            auto* actor = Speaker(role);
            const auto phase = (elapsed + (i == 1 ? 0 : 900)) % 4200;
            float focus[3];
            const char* toward = speaking ? speaking->speaker : kCoverSquad[i == 1 ? 2 : 1];
            if (phase < (i == 1 ? 2500u : 1700u) && IncheonDriveProbePosition(Speaker(toward), focus)) {
                focus[2] += 1.10f;
                IncheonHeadTrack(actor, focus);
            } else {
                IncheonHeadTrack(actor, street);
            }
        }
    }

    const wchar_t* IncheonSubtitle() { return gSubtitle.load(); }

    static bool IsOneShotCombatCue(const char* id)
    {
        return !strcmp(id, "combat_wilcox_contact") || !strcmp(id, "combat_lin_contact") ||
            !strcmp(id, "combat_choe_contact") || !strcmp(id, "combat_yun_flee") ||
            !strcmp(id, "combat_han_shelter") || !strcmp(id, "combat_reed_cover");
    }

    bool PlayIncheonCombatCue(const char* id, void* speakerOverride)
    {
        const auto now = GetTickCount64();
        if (!gCombatReady || now < gNextCombatAt) return false;
        for (size_t i = 0; i < _countof(kQuayCombat); ++i) {
            const auto& line = kQuayCombat[i];
            if (strcmp(id, line.id)) continue;
            if (IsOneShotCombatCue(id) && gCombatPlayedOnce[i]) return false;
            if (gCombatLastPlayed[i] && now - gCombatLastPlayed[i] < 48000) return false;
            auto* castActor = Speaker(line.speaker);
            auto* actor = speakerOverride ? speakerOverride : castActor;
            if (!IsLivingSimObject(actor) || !PlayIncheonDialogue(line.event, actor)) return false;
            gCombatLastPlayed[i] = now;
            gCombatPlayedOnce[i] = true;
            gPlaying = &line;
            const wchar_t* sub = actor == castActor ? line.subtitle : nullptr;
            gSubtitle.store(sub);
            if (sub) ShowNativeSubtitle(sub, line.duration);
            gSubtitleUntil = now + line.duration;
            gNextCombatAt = gSubtitleUntil + 1200;
            Log("incheon: combat dialogue %s", id);
            return true;
        }
        return false;
    }

    bool ShowIncheonTacticalCallout(const wchar_t* subtitle, const char* faction, const char* category, void* speaker, ULONGLONG durationMs)
    {
        const auto now = GetTickCount64();
        if (!subtitle || !*subtitle) return false;
        if (faction && category && speaker && IsLivingSimObject(speaker))
            PlayIncheonCombatBark(faction, category, speaker);
        gSubtitle.store(subtitle);
        ShowNativeSubtitle(subtitle, durationMs);
        gSubtitleUntil = now + durationMs;
        gNextCombatAt = gSubtitleUntil + 1200;
        return true;
    }

    const wchar_t* IncheonObjective() { return gObjective.load(); }

    static SRWLOCK gObjectiveInfoLock = SRWLOCK_INIT;
    static bool gHasActiveObjective = false;
    static float gActiveObjectivePos[3]{};
    static wchar_t gActiveObjectiveCaption[128]{};

    bool IncheonCurrentObjective(float* posOut, wchar_t* captionOut, size_t captionCap)
    {
        AcquireSRWLockShared(&gObjectiveInfoLock);
        const bool active = gHasActiveObjective;
        if (active && posOut) std::copy_n(gActiveObjectivePos, 3, posOut);
        if (captionOut && captionCap > 0) {
            if (active && gActiveObjectiveCaption[0]) wcsncpy_s(captionOut, captionCap, gActiveObjectiveCaption, _TRUNCATE);
            else captionOut[0] = L'\0';
        }
        ReleaseSRWLockShared(&gObjectiveInfoLock);
        return active;
    }

    void RestartIncheonOperation()
    {
        gQuayStage = QuayStage::waiting;
        for (auto& seen : gPatrolSeen) seen = false;
        for (auto& down : gPatrolDown) down = false;
        for (auto& obj : gIslandObjectives) {
            for (auto& d : obj.defenders) d.down = false;
        }
        gCompletionUntil = 0;
        gResolutionAt = 0;
        gResolutionLine = 0;
        memset(gCombatLastPlayed, 0, sizeof(gCombatLastPlayed));
        memset(gCombatPlayedOnce, 0, sizeof(gCombatPlayedOnce));
        Log("incheon: mission stage reset via Korean War pause menu");
    }

    static bool SetNativeQuayObjective(const wchar_t* text, const float* position)
    {
        static constexpr Func flasher = {"UIHKObjectiveFlasherWidget::Show", 0, 0x60D320,
            "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B D1"};
        static constexpr Func clear = {"UIHKObjectiveDistanceWidget::Clear", 0, 0x5D5300,
            "40 53 48 83 EC 20 48 8B D9 C6 41 05 00"};
        static constexpr Func assign = {"qString::Set", 0, 0x17CA30,
            "48 83 EC 38 48 85 D2 74 29"};
        using Flash = void(__fastcall*)(const char*, const char*, bool);
        using Clear = void(__fastcall*)(void*);
        using Assign = void(__fastcall*)(void*, const char*);
        static const auto show = reinterpret_cast<Flash>(Resolve(flasher));
        static const auto reset = reinterpret_cast<Clear>(Resolve(clear));
        static const auto caption = reinterpret_cast<Assign>(Resolve(assign));
        if (DetectBuild() != Build::GogCL492282) return false;
        auto* widget = *reinterpret_cast<uint8_t**>(Base() + 0x2430BC8);
        if (!widget || !reset || !caption || !show) return false;
        reset(widget);
        widget[2] = 1; // changed
        widget[1] = widget[3] = widget[5] = position ? 1 : 0; // visible, enabled, position set
        if (!text) return true;
        char narrow[160]{};
        WideCharToMultiByte(CP_UTF8, 0, text, -1, narrow, sizeof(narrow), nullptr, nullptr);
        if (position) {
            std::copy_n(position, 3, reinterpret_cast<float*>(widget + 8));
            *reinterpret_cast<unsigned*>(widget + 0x7C) = 23; // TPUpArrow
            caption(widget + 0x28, narrow);
        }
        show(narrow, "", false);
        Log("incheon: native objective %s", narrow);
        return true;
    }
    bool IncheonMissionHasEvacuees()
    {
        return false;
    }

    bool IncheonWarehouseCombatOpen()
    {
        return !IncheonStoryEnabled() || gQuayStage.load() >= QuayStage::warehouse;
    }

    bool LoadIncheonIslandObjectives(const char* scenario)
    {
        static constexpr const char* sections[] = {
            "mission.railhead", "mission.village", "mission.depot", "mission.garrison", "mission.hill"
        };
        std::vector<IslandObjective> objectives;
        for (const char* sec : sections) {
            IslandObjective stage{};
            char line[512]{};
            GetPrivateProfileStringA(sec, "position", "", line, sizeof(line), scenario);
            if (sscanf_s(line, "%f,%f,%f", &stage.position[0], &stage.position[1], &stage.position[2]) != 3) continue;
            stage.radius = static_cast<float>(GetPrivateProfileIntA(sec, "radius", 24, scenario));
            GetPrivateProfileStringA(sec, "objective", "", line, sizeof(line), scenario);
            if (!*line || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, -1, stage.caption, _countof(stage.caption)))
                continue;
            GetPrivateProfileStringA(sec, "defenders", "", line, sizeof(line), scenario);
            std::istringstream names(line);
            for (std::string name; names >> name;) stage.defenders.push_back({std::move(name)});
            if (!stage.defenders.empty()) objectives.push_back(std::move(stage));
        }
        if (objectives.empty()) return false;
        gIslandObjectives = std::move(objectives);
        gIslandMission = true;
        Log("incheon: loaded %zu expanded Operation Chromite island objectives", gIslandObjectives.size());
        return true;
    }

    bool IncheonIslandActorMaySpawn(const char* name, const float* spawn, const float* player)
    {
        if (!gIslandMission || !IncheonStoryEnabled()) return true;
        const auto stage = static_cast<size_t>(gQuayStage.load());
        for (size_t i = stage; i < gIslandObjectives.size(); ++i) {
            for (const auto& defender : gIslandObjectives[i].defenders) {
                if (defender.name != name) continue;
                // Upcoming defenders can be seen on approach. The active sector
                // always spawns, even if the player takes a different route.
                return (stage || i == 0) && player &&
                    std::hypot(spawn[0] - player[0], spawn[1] - player[1]) <= 220.f;
            }
        }
        return true;
    }

    unsigned IncheonMissionPhase() { return static_cast<unsigned>(gQuayStage.load()); }

    bool IncheonReinforcementsReleased()
    {
        return gReinforcementAt && GetTickCount64() >= gReinforcementAt && !IncheonIntroActive();
    }

    void IncheonBackupNotification()
    {
        using Flash = void(__fastcall*)(const char*, const char*, bool);
        static constexpr Func flasher = {"UIHKObjectiveFlasherWidget::Show", 0, 0x60D320,
            "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B D1"};
        static const auto show = reinterpret_cast<Flash>(Resolve(flasher));
        if (show) show("U.S. reinforcements have arrived", "", false);
    }

    static void SetStage(QuayStage stage, const wchar_t* objective, const char* log)
    {
        gQuayStage = stage;
        gStageAt = GetTickCount64();
        gProbeMoved = false;
        const float* position = stage == QuayStage::waterfront ? kStreet :
            stage == QuayStage::warehouse ? kWarehouse : stage == QuayStage::landing ? kRidge : nullptr;
        if (gIslandMission && stage != QuayStage::waiting && stage != QuayStage::complete) {
            const size_t idx = static_cast<size_t>(stage) - 1;
            if (idx < gIslandObjectives.size()) position = gIslandObjectives[idx].position;
        }
        AcquireSRWLockExclusive(&gObjectiveInfoLock);
        gHasActiveObjective = position != nullptr;
        if (position) std::copy_n(position, 3, gActiveObjectivePos);
        if (objective) wcsncpy_s(gActiveObjectiveCaption, objective, _TRUNCATE);
        else gActiveObjectiveCaption[0] = L'\0';
        ReleaseSRWLockExclusive(&gObjectiveInfoLock);
        gObjective.store(SetNativeQuayObjective(objective, position) ? nullptr : objective);
        Log("incheon: mission %s", log);
    }

    static bool At(void* actor, const float* target, float radius)
    {
        float at[3];
        return IncheonDriveProbePosition(actor, at) && std::abs(at[2] - target[2]) < 2.f &&
            std::hypot(at[0] - target[0], at[1] - target[1]) < radius;
    }

    static void UpdateIslandMission(void* player, bool probe)
    {
        const auto phase = gQuayStage.load();
        if (phase == QuayStage::complete || gIslandObjectives.empty()) return;
        if (phase == QuayStage::waiting) {
            gReinforcementAt = GetTickCount64() + 6000;
            SetStage(QuayStage::waterfront, gIslandObjectives.front().caption, "sector 1 causeway advance started");
            ShowIncheonTacticalCallout(
                L"Sgt. Wilcox: Push south to the causeway — reinforcements inbound!",
                "us", "advance", player, 4500);
            return;
        }
        const auto index = static_cast<size_t>(phase) - 1;
        if (index >= gIslandObjectives.size()) return;
        auto& stage = gIslandObjectives[index];
        if (probe && !gProbeMoved && GetTickCount64() - gStageAt > 1400)
            gProbeMoved = IncheonMissionProbeMove(stage.position);
        for (size_t i = index; i < gIslandObjectives.size(); ++i) {
            for (auto& defender : gIslandObjectives[i].defenders) {
                if (defender.down) continue;
                auto* actor = IncheonSceneActor(defender.name.c_str());
                if (!actor) continue;
                if (i == index && probe && gProbeMoved && IsLivingSimObject(actor))
                    IncheonScriptedDeath(actor);
                const auto uid = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(actor) + 0x48);
                if (!IsLivingSimObject(actor) || InfantryAIIsSurrendered(uid)) {
                    defender.down = true;
                    Log("incheon: mission defender %s neutralized", defender.name.c_str());
                }
            }
        }
        if (!At(player, stage.position, stage.radius) ||
            !std::all_of(stage.defenders.begin(), stage.defenders.end(), [](const auto& defender) { return defender.down; }))
            return;
        if (index + 1 >= gIslandObjectives.size()) {
            ClearLine(true);
            gCombatReady = false;
            gCompletionUntil = GetTickCount64() + 6000;
            ShowIncheonTacticalCallout(
                L"Sgt. Wilcox: Observation Hill is ours! Signal the fleet — Wolmi-do is secure!",
                "us", "kill", player, 5200);
            SetStage(QuayStage::complete, L"Operation Chromite complete — Wolmi-do secured", "Observation Hill secured");
        } else {
            static constexpr const wchar_t* kStageCallouts[] = {
                L"Sgt. Wilcox: Causeway clear! Advance into Wolmi Port Town — watch for civilians!",
                L"Sgt. Wilcox: Market Square secured! Armor spotted at West Naval Depot — move west!",
                L"Sgt. Wilcox: Naval Depot neutralized! Break the East Garrison blocking the hill highway!",
                L"Sgt. Wilcox: Garrison shattered! Push up Observation Hill and take the Coastal Battery!",
            };
            const auto next = static_cast<QuayStage>(static_cast<unsigned>(phase) + 1);
            ShowIncheonTacticalCallout(kStageCallouts[index < 4 ? index : 3], "us", "advance", player, 4800);
            SetStage(next, gIslandObjectives[index + 1].caption, "advanced to next Operation Chromite sector");
        }
    }

    void UpdateIncheonMission(bool ready, bool probe)
    {
        if (!ready || IncheonIntroActive()) return;
        auto* player = Speaker("wilcox");
        if (!player) return;
        if (gIslandMission) {
            UpdateIslandMission(player, probe);
            return;
        }
        for (size_t i = 0; i < _countof(kQuayPatrol); ++i) {
            if (gPatrolDown[i]) continue;
            auto* actor = IncheonSceneActor(kQuayPatrol[i]);
            if (actor) gPatrolSeen[i] = true;
            const uint32_t uid = actor ? *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(actor) + 0x48) : 0u;
            if (gPatrolSeen[i] && (!IsLivingSimObject(actor) || (uid && InfantryAIIsSurrendered(uid)))) {
                gPatrolDown[i] = true;
                Log("incheon: mission %s neutralized", kQuayPatrol[i]);
            }
        }
        const auto advance = [&](const float* destination, float radius, size_t first, size_t end) {
            if (probe && GetTickCount64() - gStageAt > 1400) {
                if (!gProbeMoved) gProbeMoved = IncheonMissionProbeMove(destination);
                for (size_t i = first; i < end; ++i)
                    if (!gPatrolDown[i]) IncheonScriptedDeath(IncheonSceneActor(kQuayPatrol[i]));
            }
            return At(player, destination, radius) && std::all_of(
                gPatrolDown + first, gPatrolDown + end, [](bool down) { return down; });
        };
        switch (gQuayStage.load()) {
        case QuayStage::waiting:
            gReinforcementAt = GetTickCount64() + (probe ? 1800 : 8000);
            SetStage(QuayStage::waterfront, L"Break through the waterfront checkpoint", "waterfront advance started");
            break;
        case QuayStage::waterfront:
            if (advance(kStreet, 10.f, 0, 2))
                SetStage(QuayStage::warehouse, L"Advance to the warehouse and clear its defenders", "waterfront clear");
            break;
        case QuayStage::warehouse:
            if (advance(kWarehouse, 11.f, 2, 5))
                SetStage(QuayStage::landing, L"Take the ridge checkpoint and stop the mounted gun", "warehouse clear");
            break;
        case QuayStage::landing:
            if (advance(kRidge, 10.f, 5, _countof(kQuayPatrol))) {
                ClearLine(true);
                gCombatReady = false;
                gResolutionAt = GetTickCount64() + 400;
                SetStage(QuayStage::complete, L"Break the Line complete", "ferry landing secured");
            }
            break;
        default:
            break;
        }
    }

    bool BeginIncheonIntro(bool capture)
    {
        // The GOG build is the supported Incheon runtime. Only start after its HUD is ready.
        if (DetectBuild() != Build::GogCL492282 ||
            !*reinterpret_cast<void**>(Base() + kTextOverlayScreen) ||
            *reinterpret_cast<bool*>(Base() + kLetterboxRequested)) return false;
        const auto show = reinterpret_cast<OverlayCall>(Resolve(kShowLetterbox));
        gHideLetterbox = reinterpret_cast<OverlayCall>(Resolve(kHideLetterbox));
        gSetHud = reinterpret_cast<SetHud>(Resolve(kSetHud));
        if (!show || !gHideLetterbox || !gSetHud) return false;
        gCaptureIntro = capture;
        gShot = -1;
        gHandoffHeld = gFaceCaptured = gCoverReady = gFerryCaptured = gOverlookCaptured = gYunShoved = gYunCapture = gGuardAimed = gRifleCueRequested = gIncidentFired = gShotCaptured = gAfterShotCaptured = gAimCaptured = gBloodPoolPlaced = gYunWalking = gYunAtWall = false;
        for (auto& offset : gIncidentOffset) offset.store(0.f);
        for (auto& posed : gSquadPosed) posed = false;
        gCoverRetryAt = 200;
        ClearLine(false);
        ClearCloseup();
        gSkip.store(false);
        SetIncheonCinematicAudio(true);
        show();
        gSetHud(false);
        SetNativeSkipPrompt(true);
        SetIncheonCinematicActors(true);
        SetNativeNisPlayerProtection(true);
        gIntroStart.store(GetTickCount64());
        Log("incheon: opening cinematic started (native NIS letterbox, subtitles & skip prompt)");
        return true;
    }

    bool IncheonIntroActive() { return gIntroStart.load() != 0; }

    void SkipIncheonIntro() { gSkip.store(true); }

    void StartIncheonGameplay(bool capture)
    {
        if (!gSetHud) gSetHud = reinterpret_cast<SetHud>(Resolve(kSetHud));
        if (gSetHud) {
            gSetHud(true);
            gRestoreHudUntil = GetTickCount64() + 2000;
        }
        if (IncheonFreeRoam()) SetNativeQuayObjective(nullptr, nullptr);
        if (capture) {
            gGameplayCaptureStart = GetTickCount64();
            gGameplayCaptureIndex = 0;
        }
        gCombatReady = true;
        gNextCombatAt = GetTickCount64() + 2500;
    }

    void ResetIncheonIntro()
    {
        if (gIntroStart.load() && gSetHud) gSetHud(true);
        gRestoreHudUntil = 0;
        gGameplayCaptureStart = 0;
        SetIncheonNativeRifleAim(Speaker("choe"), nullptr);
        gIntroStart.store(0);
        SetNativeSkipPrompt(false);
        SetNativeDutch(0.f);
        SetIncheonCinematicActors(false);
        SetNativeNisPlayerProtection(false);
        gSkip.store(false);
        ClearLine(true);
        ClearCloseup();
        SetIncheonCinematicAudio(false);
        gCombatReady = false;
        gNextCombatAt = 0;
        for (auto& played : gCombatLastPlayed) played = 0;
        for (auto& once : gCombatPlayedOnce) once = false;
        for (auto& seen : gPatrolSeen) seen = false;
        for (auto& down : gPatrolDown) down = false;
        gQuayStage = QuayStage::waiting;
        if (IncheonWeatherEnabled()) SetNativeQuayObjective(nullptr, nullptr);
        gObjective.store(nullptr);
        AcquireSRWLockExclusive(&gObjectiveInfoLock);
        gHasActiveObjective = false;
        gActiveObjectiveCaption[0] = L'\0';
        ReleaseSRWLockExclusive(&gObjectiveInfoLock);
        gResolutionLine = 0;
        gResolutionAt = 0;
        gReinforcementAt = 0;
        gCompletionUntil = 0;
        gIslandMission = false;
        gIslandObjectives = {};
    }

    void UpdateIncheonIntro()
    {
        const auto start = gIntroStart.load();
        if (!start) {
            const auto now = GetTickCount64();
            if (now < gRestoreHudUntil && !*reinterpret_cast<const bool*>(Base() + kHudVisible))
                gSetHud(true);
            if (gGameplayCaptureStart) {
                static const int mapProbe = [] {
                    char settings[MAX_PATH];
                    GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
                    return GetPrivateProfileIntA("incheon", "map_probe", 0, settings);
                }();
                static const int pauseProbe = [] {
                    char settings[MAX_PATH];
                    GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, settings, nullptr);
                    return GetPrivateProfileIntA("incheon", "pause_probe", 0, settings);
                }();
                if (mapProbe && now - gGameplayCaptureStart >= 4500) {
                    static bool requested;
                    static ULONGLONG openedAt;
                    if (!requested) {
                        requested = true;
                        QueueIncheonWorldMapProbe();
                    }
                    if (IncheonWorldMapOpen()) {
                        if (!openedAt) openedAt = now;
                        if (now - openedAt >= 850) {
                            RequestIncheonSceneFrame("sdmod\\incheon-island-map.bmp");
                            gGameplayCaptureStart = 0;
                        }
                        return;
                    }
                }
                if (pauseProbe && now - gGameplayCaptureStart >= 4500) {
                    static bool requested;
                    static bool quitSent;
                    static bool confirmSent;
                    static ULONGLONG openedAt;
                    static ULONGLONG quitAt;
                    static ULONGLONG managerAt;
                    if (!requested) {
                        requested = true;
                        QueueIncheonPauseMenuProbe();
                    }
                    if (quitSent && !confirmSent && now - quitAt >= 500) {
                        confirmSent = true;
                        TriggerIncheonPauseQuitProbe(true);
                        gGameplayCaptureStart = 0;
                        return;
                    }
                    if (managerAt && IsModMenuActive()) {
                        if (now - managerAt >= 1000) {
                            RequestIncheonSceneFrame("sdmod\\mod-manager-preview.bmp");
                            gGameplayCaptureStart = 0;
                        }
                        return;
                    }
                    if (IncheonPauseMenuOpen()) {
                        if (!openedAt) openedAt = now;
                        if (now - openedAt >= 850) {
                            if (pauseProbe == 3) {
                                if (!managerAt && OpenModMenu()) managerAt = now;
                            } else if (pauseProbe == 2) {
                                if (!quitSent) {
                                    quitSent = true;
                                    quitAt = now;
                                    TriggerIncheonPauseQuitProbe(false);
                                }
                            } else {
                                RequestIncheonSceneFrame("sdmod\\incheon-pause-native.bmp");
                                gGameplayCaptureStart = 0;
                            }
                        }
                        return;
                    }
                }
                static constexpr ULONGLONG offsets[] = {1000, 9000, 13000, 21000};
                static constexpr const char* paths[] = {"sdmod\\incheon-handoff-01.bmp", "sdmod\\incheon-handoff-09.bmp",
                    "sdmod\\incheon-handoff-13.bmp", "sdmod\\incheon-handoff-21.bmp"};
                if (now - gGameplayCaptureStart >= offsets[gGameplayCaptureIndex]) {
                    RequestIncheonSceneFrame(paths[gGameplayCaptureIndex]);
                    ProbeIncheonGroundedCast();
                    Log("incheon: gameplay UI at %llu ms, HUD visible (%d)", now - gGameplayCaptureStart,
                        *reinterpret_cast<const bool*>(Base() + kHudVisible));
                    if (++gGameplayCaptureIndex == _countof(offsets)) gGameplayCaptureStart = 0;
                }
            }
            if (gPlaying && now >= gSubtitleUntil) ClearLine(false);
            if (gCompletionUntil && now >= gCompletionUntil) {
                gObjective.store(nullptr);
        AcquireSRWLockExclusive(&gObjectiveInfoLock);
        gHasActiveObjective = false;
        gActiveObjectiveCaption[0] = L'\0';
        ReleaseSRWLockExclusive(&gObjectiveInfoLock);
                gCompletionUntil = 0;
                Log("incheon: island mission completion dismissed");
            }
            if (gResolutionAt && now >= gResolutionAt) {
                if (gResolutionLine < _countof(kQuayResolution)) {
                    const auto& line = kQuayResolution[gResolutionLine++];
                    const bool played = PlayIncheonDialogue(line.event, Speaker(line.speaker));
                    gPlaying = &line;
                    gSubtitle.store(line.subtitle);
                    ShowNativeSubtitle(line.subtitle, line.duration);
                    gSubtitleUntil = now + line.duration;
                    gResolutionAt = gSubtitleUntil + kLineGap;
                    Log("incheon: resolution dialogue %s, audio %d", line.id, played);
                } else {
                    gResolutionAt = 0;
                    gObjective.store(nullptr);
        AcquireSRWLockExclusive(&gObjectiveInfoLock);
        gHasActiveObjective = false;
        gActiveObjectiveCaption[0] = L'\0';
        ReleaseSRWLockExclusive(&gObjectiveInfoLock);
                }
            }
            return;
        }
        const auto age = GetTickCount64() - start;
        const bool skip = gSkip.exchange(false);
        ULONGLONG elapsed;
        const int shot = ShotAt(age, elapsed);
        if (skip || shot < 0) {
            SetIncheonNativeRifleAim(Speaker("choe"), nullptr);
            if (!gIncidentFired) IncheonScriptedDeath(Speaker("ferryman"));
            ClearLine(true);
            ClearCloseup();
            if (gCaptureIntro && gHandoffHeld) {
                float nowAt[3];
                if (IncheonDriveProbePosition(Speaker("reed"), nowAt)) {
                    const float moved = std::hypot(nowAt[0] - gReedHandoffMark[0], nowAt[1] - gReedHandoffMark[1]);
                    Log("incheon: Reed held his cover mark through the whole handoff (%d, %.2f m)",
                        moved < .35f, moved);
                }
            }
            for (const auto* role : {"wilcox", "han", "reed", "lin", "choe", "shopkeeper", "ferryman"})
                IncheonHeadTrack(Speaker(role), nullptr);
            for (const auto* role : kCoverSquad) {
                PlayIncheonActorAnimation(Speaker(role), 0x39BF1B9E, .15f);
            }
            gIntroStart.store(0);
            SetNativeSkipPrompt(false);
            SetNativeDutch(0.f);
            SetIncheonCinematicActors(false);
            SetNativeNisPlayerProtection(false);
            SetIncheonCinematicAudio(false);
            gHideLetterbox();
            if (skip) {
                if (auto showCurtains = reinterpret_cast<CurtainCall>(Resolve(kShowCurtains))) showCurtains(0.12f, false);
                if (auto hideCurtains = reinterpret_cast<CurtainCall>(Resolve(kHideCurtains))) hideCurtains(0.45f, false);
            }
            // The menu/loading transition can already have hidden the HUD by
            // the time the scene starts. Gameplay explicitly owns it again.
            StartIncheonGameplay(gCaptureIntro);
            Log("incheon: gameplay HUD visible (%d)", *reinterpret_cast<const bool*>(Base() + kHudVisible));
            Log("incheon: opening cinematic %s, gameplay restored", skip ? "skipped" : "finished");
            return;
        }
        if (shot != gShot) {
            ClearLine(true);
            ClearCloseup();
            gShot = shot;
            gLineIndex = 0;
            gNextLineAt = kCueLead;
            if (shot == 0) ShowIncheonTitle();
            SetNativeDutch(shot == 2 ? 0.032f : 0.f);
            if (shot == 2) {
                float victim[3];
                if (IncheonDriveProbePosition(Speaker("ferryman"), victim)) {
                    gIncidentOffset[0].store(victim[0] + 912.8f);
                    gIncidentOffset[1].store(victim[1] + 877.5f);
                    Log("incheon: incident camera follows ferryman at %.2f %.2f %.2f", victim[0], victim[1], victim[2]);
                }
            }
        }
        if (shot < 3 && !gCoverReady && age >= gCoverRetryAt) {
            gCoverRetryAt = age + 250;
            const bool wasReady = gCoverReady;
            for (size_t i = 0; i < _countof(kCoverSquad); ++i) {
                if (!gSquadPosed[i]) gSquadPosed[i] = StageCrouch(kCoverSquad[i]);
            }
            gCoverReady = std::all_of(std::begin(gSquadPosed), std::end(gSquadPosed), [](bool posed) { return posed; });
            if (gCoverReady && !wasReady) Log("incheon: opening squad crouched behind cover (Wilcox=1, Han=1, Reed=1)");
        }
        if (shot == 0 && gCaptureIntro && !gFerryCaptured && elapsed >= 680) {
            gFerryCaptured = true;
            RequestIncheonSceneFrame(kShots[0].capture);
        }
        if (shot == 0 && gCaptureIntro && !gOverlookCaptured && elapsed >= 1770) {
            ProbeIncheonGroundedCast();
            gOverlookCaptured = true;
            const float from[] = {-925.5f, -870.6f, 5.42f};
            const float to[] = {-921.9f, -870.6f, 5.42f};
            Log("incheon: opening cover blocks camera ray (%d)", IncheonCoverTrace(from, to));
            RequestIncheonSceneFrame("sdmod\\incheon-intro-entry.bmp");
        }
        if (shot == 1 && !gYunShoved && elapsed >= kYunShove) {
            gYunShoved = true;
            auto* guard = Speaker("choe");
            auto* yun = Speaker("shopkeeper");
            float at[3];
            if (IncheonDriveProbePosition(yun, at)) IncheonFaceActor(guard, at);
            if (IncheonDriveProbePosition(guard, at)) IncheonFaceActor(yun, at);
            // Front-facing two-handed push and matching step back. The hostage clips
            // expect both characters to share a forward axis and overlap at these marks.
            const bool shove = PlayIncheonActorAnimation(guard, 0xB4C51562, .08f);
            const bool recoil = PlayIncheonActorAnimation(yun, 0x854F1ED4, .08f);
            Log("incheon: guard shove=%d, Yun reaction=%d", shove, recoil);
        }
        if (shot == 1 && gCaptureIntro && !gYunCapture && elapsed >= kYunShove + 350) {
            gYunCapture = true;
            RequestIncheonSceneFrame("sdmod\\incheon-intro-yun.bmp");
        }
        if (shot == 1 && elapsed >= kYunWalk && !gYunWalking) {
            constexpr float wallMark[] = {-908.85f, -877.85f, 4.23f};
            auto* yun = Speaker("shopkeeper");
            const bool walked = IncheonFaceActor(yun, wallMark) &&
                PlayIncheonActorAnimation(yun, 0x5F94E183, .24f, true);
            if (walked) {
                SetIncheonCinematicWalk(yun, wallMark);
                Log("incheon: Yun started walking after Choe's order");
            }
            gYunWalking = walked;
        }
        if (gYunWalking && !gYunAtWall) {
            float at[3];
            auto* yun = Speaker("shopkeeper");
            if (IncheonDriveProbePosition(yun, at) && std::hypot(at[0] + 908.85f, at[1] + 877.85f) < .45f) {
                SetIncheonCinematicWalk(nullptr, nullptr);
                const float towardWall[] = {at[0], at[1] - 1.f, at[2]};
                IncheonFaceActor(yun, towardWall);
                PlayIncheonActorAnimation(yun, 0x0501F427, .25f, true);
                gYunAtWall = true;
                Log("incheon: Yun reached the wall and stopped");
            }
        }
        if (shot == 1 && !gGuardAimed && elapsed + 2150 >= ShotDuration(kShots[1])) {
            gGuardAimed = true;
            auto* guard = Speaker("choe");
            float victim[3];
            if (IncheonDriveProbePosition(Speaker("ferryman"), victim)) IncheonFaceActor(guard, victim);
            IncheonHeadTrack(guard, nullptr);
            EnsureIncheonGuardRifle(guard);
            const bool aimed = SetIncheonNativeRifleAim(guard, Speaker("ferryman"));
            Log("incheon: opening guard raised his rifle (%d)", aimed);
        }
        if (shot == 2 && gCaptureIntro && !gAimCaptured && elapsed >= 150 && elapsed < 540) {
            ProbeIncheonGroundedCast();
            gAimCaptured = true;
            RequestIncheonSceneFrame("sdmod\\incheon-intro-aim.bmp");
        }
        if (shot == 2 && !gRifleCueRequested && elapsed >= 540) {
            gRifleCueRequested = true;
            if (PullIncheonNativeRifleTrigger(Speaker("choe")))
                Log("incheon: Choe pulled the native rifle trigger");
        }
        if (shot == 2 && gRifleCueRequested && !gIncidentFired &&
            (IncheonNativeRifleCueReady() || elapsed >= 740)) {
            auto* guard = Speaker("choe");
            auto* victim = Speaker("ferryman");
            gIncidentFired = true;
            EnsureIncheonGuardRifle(guard);
            // Create the flash from the held aim before changing the rifle pose.
            const bool flash = IncheonRifleMuzzleFlash(guard, IncheonGuardRifle());
            const bool shotSound = PlayIncheonDialogue("play_incheon_kar98_single_ai", guard);
            const bool impact = IncheonExecutionImpact(victim, guard, IncheonGuardRifle());
            const bool died = IncheonScriptedDeath(victim);
            gIntroShotShake.store(true);
            Log("incheon: opening shot sound=%d, ferryman died=%d, guard alive=%d, flash=%d, impact=%d",
                shotSound, died, IsLivingSimObject(guard), flash, impact);
        }
        if (shot == 2 && gIncidentFired && elapsed >= 1470 && !gBloodPoolPlaced) {
            SetIncheonNativeRifleAim(Speaker("choe"), nullptr);
            gBloodPoolPlaced = IncheonExecutionBloodPool(Speaker("ferryman"));
            if (gBloodPoolPlaced) Log("incheon: blood pool started under Kim");
        }
        if (shot == 2 && gCaptureIntro && gIncidentFired) {
            if (!gShotCaptured && elapsed >= 564) {
                gShotCaptured = true;
                RequestIncheonSceneFrame("sdmod\\incheon-intro-shot.bmp");
            }
            if (!gAfterShotCaptured && elapsed >= 2650) {
                gAfterShotCaptured = true;
                RequestIncheonSceneFrame("sdmod\\incheon-intro-shot-aftermath.bmp");
            }
        }
        if (shot == 3 && !gHandoffHeld && elapsed >= 650) {
            gHandoffHeld = true;
            // Keep all three soldiers on their cover marks until the native action tree
            // gets control back. The crouch-to-jog clip carries forward root motion.
            const float street[] = {-913.f, -875.f, 5.35f};
            IncheonHeadTrack(Speaker("reed"), street);
            IncheonHeadTrack(Speaker("han"), street);
            if (gCaptureIntro) {
                IncheonDriveProbePosition(Speaker("reed"), gReedHandoffMark);
                RequestIncheonSceneFrame("sdmod\\incheon-intro-cover-handoff.bmp");
            }
            Log("incheon: opening squad held cover through the handoff");
        }
        if (gPlaying && elapsed >= gSubtitleUntil) ClearLine(false);
        if (gCoverReady) ServiceCoverLooks(shot, elapsed, gPlaying);
        if (gPlaying && !(shot == 1 && elapsed >= kYunShove - 250 && elapsed <= kYunShove + 1000)) {
            const bool crouched = shot == 0 || (shot == 3 && !strcmp(gPlaying->speaker, "wilcox"));
            const bool tracked = TrackSpeaker(Speaker(gPlaying->speaker),
                shot * 16 + static_cast<int>(gLineIndex), crouched);
            if (tracked && gCaptureIntro && !gFaceCaptured && shot == 0 && gLineIndex == 1 && elapsed + 2800 >= gSubtitleUntil) {
                gFaceCaptured = true;
                RequestIncheonSceneFrame("sdmod\\incheon-intro-face.bmp");
            }
        }
        const auto& frame = kShots[shot];
        if (!gPlaying && gLineIndex < frame.count && elapsed >= gNextLineAt) {
            const QuayLine& line = frame.lines[gLineIndex++];
            auto* speaker = Speaker(line.speaker);
            if (shot == 0) {
                FaceConversation(line.speaker, gLineIndex == 1 ? "han" : "reed", true);
            } else if (shot == 1) {
                static constexpr const char* listeners[] = {"ferryman", "lin", "choe", "ferryman"};
                FaceConversation(line.speaker, listeners[gLineIndex - 1], true);
            } else if (shot == 2) {
                FaceConversation(line.speaker, gLineIndex == 1 ? "choe" : "ferryman", false);
            } else if (gLineIndex == 1) {
                FaceConversation("wilcox", "han", true);
            } else {
                FaceConversation("han", "shopkeeper", false);
            }
            const bool played = PlayIncheonDialogue(line.event, speaker);
            gPlaying = &line;
            gSubtitle.store(line.subtitle);
            ShowNativeSubtitle(line.subtitle, line.duration);
            gSubtitleUntil = elapsed + line.duration;
            gNextLineAt = gSubtitleUntil + kLineGap;
            if (gCaptureIntro && shot != 0 && gLineIndex == 1) RequestIncheonDelayedFrame(frame.capture, 350);
            Log("incheon: opening dialogue %s, audio %d", line.id, played);
        }
    }

    bool IncheonIntroCamera(float* eye, float* look, float& blendToGameplay)
    {
        const auto start = gIntroStart.load();
        if (!start) return false;
        ULONGLONG elapsed;
        const int shot = ShotAt(GetTickCount64() - start, elapsed);
        if (shot < 0) return false;
        const auto& frame = kShots[shot];
        const auto ease = [](float t) {
            t = std::clamp(t, 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        };
        const float t = std::clamp(static_cast<float>(elapsed) / ShotDuration(frame), 0.f, 1.f);
        const float* eyeFrom = frame.eyeFrom, *eyeTo = frame.eyeTo;
        const float* lookFrom = frame.lookFrom, *lookTo = frame.lookTo;
        float progress = shot == 0 ? ease(static_cast<float>(elapsed) / 1200.f) : 0.f;
        const bool atCover = shot == 0 && elapsed >= 1680;
        const bool showShove = shot == 1 && elapsed >= kYunShove - 220 && elapsed < kYunShove + 940;
        if (gIslandMission && shot == 0) {
            // Sweeping elevated harbor establish framing Quay, Port Village, and Observation Hill sharply
            static constexpr float islandEyeFrom[] = {-988.f, -869.f, 11.2f};
            static constexpr float islandEyeTo[] = {-978.f, -866.f, 9.6f};
            static constexpr float islandLookFrom[] = {-928.f, -862.f, 5.2f};
            static constexpr float islandLookTo[] = {-916.f, -866.f, 5.0f};
            eyeFrom = islandEyeFrom;
            eyeTo = islandEyeTo;
            lookFrom = islandLookFrom;
            lookTo = islandLookTo;
        }
        if (atCover) {
            eyeFrom = eyeTo = kCoverEye;
            lookFrom = lookTo = kCoverLook;
        } else if (showShove) {
            eyeFrom = kYunEyeFrom; eyeTo = kYunEyeTo;
            lookFrom = kYunLookFrom; lookTo = kYunLookTo;
            progress = ease(static_cast<float>(elapsed - (kYunShove - 220)) / 1350.f);
        }
        for (int i = 0; i < 3; ++i) {
            const float offset = shot == 2 && i < 2 ? gIncidentOffset[i].load() : 0.f;
            eye[i] = eyeFrom[i] + (eyeTo[i] - eyeFrom[i]) * progress + offset;
            look[i] = lookFrom[i] + (lookTo[i] - lookFrom[i]) * progress + offset;
        }
        if (shot == 2 && elapsed >= 1500 && elapsed < 3400) {
            // Give the aftermath its own held framing, including the ground beside Kim.
            const float settle = ease(static_cast<float>(elapsed - 1500) / 540.f);
            eye[2] += .42f * settle;
            look[0] -= .28f * settle;
            look[2] -= .54f * settle;
        }
        Closeup face;
        AcquireSRWLockShared(&gCloseupLock);
        face = gCloseup;
        ReleaseSRWLockShared(&gCloseupLock);
        const bool finalWide = shot == 3 && t > .86f;
        const float timeSec = static_cast<float>(GetTickCount64() - start) * 0.001f;
        if (face.ready && face.cut / 16 == shot && !showShove && !finalWide &&
            !(shot == 2 && elapsed < 3400)) {
            // Hold the camera on the staged side of the street as the listener turns,
            // with slow cinematic dolly push-in & subtle handheld micro-motion.
            static constexpr float streetEyes[][3] = {
                {-916.2f,-874.7f,5.75f}, {-915.3f,-875.3f,5.72f},
                {-913.0f,-872.7f,5.68f}, {-908.7f,-873.9f,5.84f}
            };
            const int line = face.cut % 16;
            std::copy_n(face.head, 3, look);
            look[2] -= .08f;
            if (atCover || shot == 3) {
                // 3/4 front-side close-up from the open west side of the cover crates (clear of squad_cover crate corner)
                const bool reverse = line == 2;
                const float sideX = reverse ? -1.45f : -1.25f;
                const float sideY = reverse ? 1.05f : -1.15f;
                eye[0] = face.head[0] + sideX;
                eye[1] = face.head[1] + sideY;
                eye[2] = face.head[2] + .18f;
            } else if (shot == 1) {
                std::copy_n(streetEyes[line - 1], 3, eye);
            }
            // Subtle organic handheld breathing & slow 0.14m push-in toward speaker
            const float push = 0.08f * (0.5f + 0.5f * sinf(timeSec * 0.7f));
            for (int i = 0; i < 3; ++i) eye[i] += (look[i] - eye[i]) * push;
        }
        // Subtle Sleeping Dogs ScriptCamera-style handheld micro-motion on non-blending shots
        const float blend = shot == static_cast<int>(_countof(kShots)) - 1 ? std::clamp((t - .89f) / .11f, 0.f, 1.f) : 0.f;
        const float sway = (1.f - blend) * 0.014f;
        eye[0] += sinf(timeSec * 1.15f) * sway;
        eye[1] += cosf(timeSec * 0.85f) * sway;
        eye[2] += sinf(timeSec * 1.45f) * sway * 0.6f;
        blendToGameplay = blend * blend * (3.f - 2.f * blend);
        return true;
    }
}
