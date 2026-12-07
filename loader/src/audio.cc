// Mod audio (spec: specs/AUDIO.md). GOG CL492282 only (every address prologue-checked; a
// mismatch disables the feature that needs it, stock audio is never touched).
//
// mod.ini:
//   [audio]
//   bank=sdmod_mp40.bnk               ; Wwise v88 bank in the mod dir (sdpack audio-bank), loaded
//                                      ; from memory once the sound engine is up; new ids only
//   ; weapons: game objects whose weapon_type switch is <mod value> get <stand-in> passed to
//   ; Wwise (stock containers keep working) and the event table below
//   switch=SDMOD_MP40_WEAPON:SMG_45CAL
//   event.<stock event>=<mod event>[,<group>[,<window ms>]]   ; '-' = drop the stock event
//   ; ActionTree audio tracks (AudioTaskSimple) of a character holding the [items] key
//   holder.item=mp40
//   holder.<stock event>=<mod event>[,<group>[,<window ms>]] (or holder.<tag>.<key>)
//   ; voices: the TagVoice of the character (stored in its VoiceProfile +0x2C)
//   voice=SDMOD_GERMAN_SOLDIER
//   dialogue.<ACTION_TYPE>=<mod node>[,<mod node>...]          ; d_tags resolution (random pick)
//   dialogue.*=                                                ; unlisted actions (empty = silent)
//   context.<CONTEXT>=<mod event>                              ; external speech by context string
//   context.*=-                                                ; unlisted contexts ('-' = silent)
//   speech_cooldown_ms=1500
// Names are Wwise names (FNV-1 of the lower-cased text) or #hex ids. <group>: posting the event
// stamps the group for this game object; with a window, a post inside the window is dropped
// (used so stop_loop's built-in tail and the game's own tail_p don't double).
//
// Engine facts [N = read in the GOG disassembly]:
//  * AK::SoundEngine::PostEvent(id, gameobj, flags, cb, cookie, nExt, ext, playingId) 0xA42700;
//    only callers AudioEvent::Post 0x14A180 / 0x14AADD. Game object id = the AudioEntity*.
//  * AK::SoundEngine::SetSwitch(group, state, gameobj) 0xA43460 (only caller
//    AudioEntity::SetWwiseSwitch 0x14C450); GunshotManager 0x59F352 sets weapon_type
//    (0xEAFBB478) = the weapon's AudioWeaponType on the gun's OneShot entity, then posts
//    play_gunshot_single/loop/tail_p|ai and stop_gunshot_loop_p|ai on the same entity.
//  * AK::SoundEngine::ExecuteActionOnEvent(id, action, gameobj, ms, curve, playingId) 0xA41E50
//    (AudioEvent stop / pause by the event id the AudioEvent was created with).
//  * AK::SoundEngine::DynamicDialogue::ResolveDialogueEvent(id, args, n, seq) 0xA42EA0 (index
//    +0x31C0); args of d_tags = VOICE_TAGS, ACTION_TYPE, INTENSITIES, WEAPON_TYPE, VARIATION;
//    ActorAudioComponent::SetupTaggedDialog 0x5AC6B0 puts VoiceProfile(+0x1A0)->+0x2C first.
//  * ActorAudioComponent::QueueSpeechExternalAmbient(this, event, const char* context, cb,
//    priority, force, subtitle) 0x5A8B70 (= Steam 0x5A8930 + 0x240, the run 0x5A1B50..0x5AFEA0
//    is +0x240); the component's AudioEntity is this+0x40.
//  * AudioEntity::CreateAndPlayEvent(entity, id, initParams, fadeMs, ext) 0x143F20 (379 callers).
//  * AudioTaskSimple::Begin(task, ActionContext* ctx) 0x2E93B0 (vtable 0x173D948 slot 1; ctx+0x10
//    = SimObject); InventoryIsItemEquipped::Check(cond, ctx) 0x283440 reads only cond+0x18.
//  * AK::SoundEngine::IsInitialized 0xA424A0; g_pBankManager 0x249E950; CAkBankMgr::
//    QueueBankCommand(mgr, AkBankQueueItem*) 0xA60210. AkBankQueueItem (0x38 B, from the async
//    LoadBank-by-id 0xA424B0): +0 type (0 load), +8 callback, +0x10 cookie, +0x18 load flag
//    (1 in-memory, 2 by file id; the bank thread 0xA5DAE0 reads +0x28/+0x30 when 1), +0x20 bank
//    id, +0x24 pool, +0x28 memory, +0x30 size. Callback (bankID, mem, AKRESULT, pool, cookie).
//    The in-memory LoadBank API itself is not linked into the exe, so the item is queued here.
#include "audio.hh"
#include "content.hh"
#include "engine.hh"
#include "jason.hh"
#include "lipsync.hh"
#include <atomic>
#include <algorithm>
#include "game.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <malloc.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace sdmod
{
    static constexpr Func kPostEvent = { "AK::SoundEngine::PostEvent", 0, 0xA42700, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 4C 89 74 24 20 41 57 48 83 EC 60" };
    static constexpr Func kSetSwitch = { "AK::SoundEngine::SetSwitch", 0, 0xA43460, "48 83 EC 68 B8 08 00 00 00 4C 89 44 24 28 89 4C 24 30" };
    static constexpr Func kExecAction = { "AK::SoundEngine::ExecuteActionOnEvent", 0, 0xA41E50, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 60 8B F2 8B D1" };
    static constexpr Func kResolveDialogue = { "AK::SoundEngine::DynamicDialogue::ResolveDialogueEvent", 0, 0xA42EA0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B EA 8B D1" };
    static constexpr Func kIsInitialized = { "AK::SoundEngine::IsInitialized", 0, 0xA424A0, "0F B6 05 19 C5 A5 01 C3" };
    static constexpr Func kQueueBank = { "CAkBankMgr::QueueBankCommand", 0, 0xA60210, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 48 83 C1" };
    static constexpr Func kQueueSpeechExtAmbient = { "ActorAudioComponent::QueueSpeechExternalAmbient", 0x5A8930, 0x5A8B70, "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 6C 24" };
    static constexpr Func kCreateAndPlay = { "AudioEntity::CreateAndPlayEvent", 0x1440B0, 0x143F20, "40 57 48 83 EC 40 48 C7 44 24 38 FE FF FF FF" };
    // AudioDialogEvent::Prepare(this, DialogArgList*, u32): opens the DynamicSequence, resolves
    // d_tags, enqueues the node (callers PlayPanic 0x5A6FA5, PlayScreamPain 0x5A7845, PlaySpeech
    // 0x5A7C60); DialogArgList +8 args[6], +0x20 count, +0x24 event; this+0x68 = AudioEntity [N]
    static constexpr Func kDialogPrepare = { "AudioDialogEvent::Prepare", 0, 0x144EB0, "4C 8B DC 57 48 83 EC 60 49 C7 43 C8 FE FF FF FF 49 89 5B 08" };
    static constexpr Func kAudioTaskBegin = { "AudioTaskSimple::Begin", 0, 0x2E93B0, "48 89 5C 24 08 57 48 83 EC 20 48 89 51 28" };
    static constexpr uint32_t kItemEquippedRva = 0x283440; // may already be detoured by alias.cc
    static constexpr const char* kItemEquippedBytes = "40 53 48 83 EC 20 48 8B D9 48 8B 4A 10 48";
    static constexpr uint32_t kBankManager = 0x249E950;      // CAkBankMgr* g_pBankManager
    static constexpr uint32_t kWeaponTypeGroup = 0xEAFBB478; // fnv1("weapon_type")
    static constexpr uint32_t kDTags = 0xFE15D2F1;            // fnv1("d_tags")
    static constexpr uint32_t kVoiceProfileOff = 0x1A0;       // ActorAudioComponent::m_voiceProfile
    static constexpr uint32_t kProfileTagVoice = 0x2C;        // VoiceProfile: TagVoice (WwiseID)
    static constexpr uint32_t kActorEntityOff = 0x40;         // ActorAudioComponent -> AudioEntity

    using PostEvent_t = uint32_t(__fastcall*)(uint32_t, uint64_t, uint32_t, void*, void*, uint32_t, void*, uint32_t);
    using SetSwitch_t = int(__fastcall*)(uint32_t, uint32_t, uint64_t);
    using ExecAction_t = int(__fastcall*)(uint32_t, int, uint64_t, int, int, uint32_t);
    using Resolve_t = uint32_t(__fastcall*)(uint32_t, const uint32_t*, uint32_t, uint32_t);
    using IsInit_t = bool(__fastcall*)();
    using QueueBank_t = int(__fastcall*)(void*, void*);
    using QSEA_t = bool(__fastcall*)(uint8_t*, uint32_t, const char*, void*, uint32_t, bool, bool);
    using CreatePlay_t = bool(__fastcall*)(void*, uint32_t, const void*, uint32_t, void*);
    using TaskBegin_t = void(__fastcall*)(void*, uint8_t*);
    using DialogPrepare_t = uint32_t(__fastcall*)(uint8_t*, uint8_t*, uint32_t);
    using Check_t = bool(__fastcall*)(uint8_t*, uint8_t*);
    using BankCb_t = void(__fastcall*)(uint32_t, const void*, int, int, void*);

    static PostEvent_t gPostEvent;
    static SetSwitch_t gSetSwitch;
    static ExecAction_t gExecAction;
    static Resolve_t gResolve;
    static IsInit_t gIsInit;
    static QueueBank_t gQueueBank;
    static QSEA_t gQSEA;
    static CreatePlay_t gCreatePlay;
    static TaskBegin_t gTaskBegin;
    static DialogPrepare_t gDialogPrepare;
    static Check_t gItemEquipped;
    static constexpr uintptr_t kAmbienceEntity = 0x2175EC8;
    static std::atomic<bool> gIncheonCinematicAudio{false};
    static SRWLOCK gAmbienceLock = SRWLOCK_INIT;
    static std::vector<uint32_t> gAmbienceEvents;

    void SetIncheonCinematicAudio(bool active)
    {
        if (gIncheonCinematicAudio.exchange(active) == active || !gExecAction) return;
        const auto entity = *reinterpret_cast<const uint64_t*>(Base() + kAmbienceEntity);
        if (!entity) return;
        AcquireSRWLockShared(&gAmbienceLock);
        const auto events = gAmbienceEvents;
        ReleaseSRWLockShared(&gAmbienceLock);
        for (const auto event : events)
            gExecAction(event, active ? 1 : 2, entity, 180, 4, 0);
        Log("incheon: cinematic audio mix %s (%zu ambient events)", active ? "enabled" : "restored", events.size());
    }

    struct AkBankQueueItem
    {
        uint32_t type, pad0;
        void* callback;
        void* cookie;
        uint32_t loadFlag, pad1;
        uint32_t bankID;
        int32_t pool;
        const void* memory;
        uint32_t size, pad2;
    };
    static_assert(sizeof(AkBankQueueItem) == 0x38, "AkBankQueueItem layout");

    struct EvMap
    {
        uint32_t to = 0;       // 0 = drop
        uint32_t group = 0;    // fnv1(group name), 0 = none
        uint32_t windowMs = 0;
    };

    struct Bank
    {
        std::string mod, path;
        void* mem = nullptr;
        uint32_t size = 0, id = 0;
        volatile LONG state = 0; // 0 not queued, 1 queued, 2 loaded, 3 failed
        int result = 0;
        bool logged = false;
    };

    struct ModAudio
    {
        std::string id;
        int bank = -1;
        // weapons
        uint32_t switchValue = 0, standIn = 0;
        uint32_t mountedStart = 0, mountedStop = 0, mountedRound = 0;
        std::unordered_map<uint32_t, EvMap> events;
        // holders
        std::string holderKey;
        int holderItem = -1;
        std::unordered_map<uint32_t, EvMap> holder;
        // voices
        uint32_t voice = 0;
        std::unordered_map<uint32_t, std::vector<uint32_t>> dialogue;
        std::unordered_map<uint32_t, std::vector<uint32_t>> dialogueEvents; // play_<container> per entry
        std::vector<uint32_t> dialogueDefault, dialogueDefaultEvents;
        bool dialogueDirect = false; // dialogue_route=direct: post play_<container> on the speaker
        bool dialogueDefaultSet = false;
        std::unordered_map<std::string, EvMap> contexts;
        EvMap contextDefault;
        bool contextDefaultSet = false;
        uint32_t speechCooldownMs = 1500;
    };

    struct TurretCfg
    {
        std::string id;          // [vehweapon.<id>] of vehweapon.cc
        uint32_t start = 0, stop = 0;
        float threshold = 3.0f;  // deg/s of turret yaw that counts as traversing
        int mod = -1;            // gAudio index (bank readiness)
    };
    struct TurretState
    {
        float yaw = 0;
        bool have = false, moving = false;
        float above = 0, below = 0;
        uint64_t entity = 0;
        ULONGLONG lastTick = 0;
    };
    static std::vector<TurretCfg> gTurretCfg;
    static std::unordered_map<void*, TurretState> gTurret;
    static SRWLOCK gTurretLock = SRWLOCK_INIT;
    static ULONGLONG gTurretSweep;

    static std::vector<Bank> gBanks;
    static std::vector<ModAudio> gAudio;
    static volatile LONG gQueued;
    static SRWLOCK gLock = SRWLOCK_INIT;
    static std::unordered_map<uint64_t, int> gObjRule;        // gameobj -> gAudio index (weapon switch)
    static std::unordered_map<uint64_t, ULONGLONG> gStamps;   // (gameobj, group) -> tick
    static thread_local uint8_t* tTaskCtx;
    static uint64_t gRng = 0x9E3779B97F4A7C15ull;

    static uint32_t Fnv1Lower(const char* s)
    {
        uint32_t h = 2166136261u;
        for (; *s; ++s) {
            h *= 16777619u;
            h ^= static_cast<uint8_t>(tolower(static_cast<unsigned char>(*s)));
        }
        return h;
    }

    static std::string Trim(std::string s)
    {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
        return s;
    }

    static std::vector<std::string> Split(const std::string& s, char c)
    {
        std::vector<std::string> out;
        size_t i = 0;
        while (i <= s.size()) {
            size_t j = s.find(c, i);
            if (j == std::string::npos) j = s.size();
            std::string t = Trim(s.substr(i, j - i));
            if (!t.empty()) out.push_back(t);
            i = j + 1;
        }
        return out;
    }

    static uint32_t IdOf(const std::string& s)
    {
        if (!s.empty() && s[0] == '#') return static_cast<uint32_t>(strtoul(s.c_str() + 1, nullptr, 16));
        return Fnv1Lower(s.c_str());
    }

    static std::string Upper(std::string s)
    {
        for (auto& c : s) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        return s;
    }

    static EvMap ParseMap(const std::string& v)
    {
        EvMap m;
        auto p = Split(v, ',');
        if (p.empty() || p[0] == "-") return m;
        m.to = IdOf(p[0]);
        if (p.size() > 1) m.group = Fnv1Lower(p[1].c_str());
        if (p.size() > 2) m.windowMs = static_cast<uint32_t>(strtoul(p[2].c_str(), nullptr, 10));
        return m;
    }

    static uint32_t Rand()
    {
        uint64_t x = gRng;
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        gRng = x;
        return static_cast<uint32_t>((x * 0x2545F4914F6CDD1Dull) >> 32);
    }

    // ---- timing (lag hunt): every hook measures itself and the original it calls; a call over
    // 2 ms is logged (rate-limited to one line per hook per second), and a main-thread gap of
    // more than 150 ms between two PostEvent calls is logged as a hitch with what our hooks did
    // in that interval, so a run tells whether the time goes into our code, the original engine
    // call, or elsewhere.
    enum HookId { H_POST, H_SWITCH, H_EXEC, H_RESOLVE, H_QSEA, H_TASK, H_PREPARE, H_COUNT };
    static const char* kHookName[H_COUNT] = { "PostEvent", "SetSwitch", "ExecuteActionOnEvent", "ResolveDialogueEvent", "QueueSpeechExternalAmbient", "AudioTaskSimple::Begin", "AudioDialogEvent::Prepare" };
    static double gTickMs;
    static volatile LONG64 gCalls[H_COUNT], gOrigTicks[H_COUNT], gOwnTicks[H_COUNT], gSoldier[H_COUNT];
    static volatile LONG64 gLastSlowLog[H_COUNT];
    static DWORD gMainThread;
    static LONG64 gLastMainPost;

    static inline LONG64 Now()
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    }

    struct HookTimer
    {
        HookId id;
        LONG64 t0, orig = 0;
        bool soldier = false;
        explicit HookTimer(HookId h) : id(h), t0(Now()) { InterlockedIncrement64(&gCalls[h]); }
        template <class F> auto Orig(F f) -> decltype(f())
        {
            LONG64 a = Now();
            struct Acc { LONG64& o; LONG64 a; ~Acc() { o += Now() - a; } } acc{ orig, a };
            return f();
        }
        ~HookTimer()
        {
            LONG64 total = Now() - t0, own = total - orig;
            InterlockedAdd64(&gOrigTicks[id], orig);
            InterlockedAdd64(&gOwnTicks[id], own);
            if (soldier) InterlockedIncrement64(&gSoldier[id]);
            double ms = total * gTickMs;
            if (ms > 2.0) {
                LONG64 now = Now(), last = gLastSlowLog[id];
                if ((now - last) * gTickMs > 1000.0 && InterlockedCompareExchange64(&gLastSlowLog[id], now, last) == last)
                    Log("audio: SLOW %s %.2f ms (ours %.3f ms, original %.2f ms)%s", kHookName[id], ms, own * gTickMs, orig * gTickMs, soldier ? " [soldier voice]" : "");
            }
        }
    };

    static void HitchCheck()
    {
        if (GetCurrentThreadId() != gMainThread) return;
        LONG64 now = Now();
        LONG64 last = gLastMainPost;
        gLastMainPost = now;
        if (!last) return;
        double gap = (now - last) * gTickMs;
        if (gap < 150.0) return;
        static LONG64 lastLog;
        if (lastLog && (now - lastLog) * gTickMs < 1000.0) return;
        lastLog = now;
        char buf[512];
        int n = snprintf(buf, sizeof(buf), "audio: HITCH %.0f ms between main-thread PostEvent calls; hook totals so far (calls / ours ms / original ms / soldier):", gap);
        for (int h = 0; h < H_COUNT && n < static_cast<int>(sizeof(buf)) - 64; ++h)
            n += snprintf(buf + n, sizeof(buf) - n, " %s %lld/%.1f/%.1f/%lld;", kHookName[h], gCalls[h], gOwnTicks[h] * gTickMs, gOrigTicks[h] * gTickMs, gSoldier[h]);
        Log("%s", buf);
    }

    static bool BankReady(const ModAudio& a)
    {
        return a.bank >= 0 && gBanks[a.bank].state == 2;
    }

    // ---- bank loading --------------------------------------------------------------------------
    // AKRESULT names (Wwise 2012 AkTypes.h order; 7 / 52 / 64 / 69 confirmed by the GOG bank code:
    // ProcessBankHeader 0xA5F570 returns 7 / 64, LoadBank 0xA5DAE0 returns 69, the game's bank
    // callback 0x143190 tests 52). 15 = AK_IDNotFound: an object referenced a child / action / id
    // that was not loaded yet (first run: containers were written before their children).
    static const char* AkResultName(int r)
    {
        switch (r) {
        case 0: return "AK_NotImplemented";
        case 1: return "AK_Success";
        case 2: return "AK_Fail";
        case 3: return "AK_PartialSuccess";
        case 4: return "AK_NotCompatible";
        case 7: return "AK_InvalidFile";
        case 14: return "AK_InvalidID";
        case 15: return "AK_IDNotFound";
        case 31: return "AK_InvalidParameter";
        case 52: return "AK_InsufficientMemory";
        case 54: return "AK_UnknownBankID";
        case 56: return "AK_BankReadError";
        case 64: return "AK_WrongBankVersion";
        case 69: return "AK_BankAlreadyLoaded";
        default: return "?";
        }
    }

    static void __fastcall BankCallback(uint32_t bankID, const void* mem, int result, int pool, void* cookie)
    {
        Bank* b = static_cast<Bank*>(cookie);
        b->result = result;
        InterlockedExchange(&b->state, result == 1 ? 2 : 3);
        Log("audio: bank %08X (%s) %s (AKRESULT %d %s; mem %p of %p, pool %d)", bankID, b->path.c_str(), result == 1 ? "loaded" : "FAILED", result,
            AkResultName(result), mem, b->mem, pool);
    }

    static void TryLoadBanks()
    {
        if (gQueued || gBanks.empty() || !gIsInit || !gQueueBank) return;
        void* mgr = *reinterpret_cast<void**>(Base() + kBankManager);
        if (!mgr || !gIsInit()) return;
        if (InterlockedExchange(&gQueued, 1)) return;
        for (auto& b : gBanks) {
            AkBankQueueItem it = {};
            it.type = 0;
            it.callback = reinterpret_cast<void*>(&BankCallback);
            it.cookie = &b;
            it.loadFlag = 1; // in memory
            it.bankID = b.id;
            it.pool = -1;
            it.memory = b.mem;
            it.size = b.size;
            InterlockedExchange(&b.state, 1);
            int r = gQueueBank(mgr, &it);
            Log("audio: queued bank %08X %s (%u bytes) -> %d", b.id, b.path.c_str(), b.size, r);
            if (r != 1) InterlockedExchange(&b.state, 3);
        }
    }

    // ---- maps ----------------------------------------------------------------------------------
    // Applies the cooldown group; returns false when the post has to be dropped.
    static bool Admit(uint64_t obj, const EvMap& m)
    {
        if (!m.group) return true;
        uint64_t key = obj * 1000003ull ^ m.group;
        ULONGLONG now = GetTickCount64();
        AcquireSRWLockExclusive(&gLock);
        auto it = gStamps.find(key);
        bool ok = !(m.windowMs && it != gStamps.end() && now - it->second < m.windowMs);
        if (ok) gStamps[key] = now;
        ReleaseSRWLockExclusive(&gLock);
        return ok;
    }

    static int RuleForObject(uint64_t obj)
    {
        AcquireSRWLockShared(&gLock);
        auto it = gObjRule.find(obj);
        int r = it == gObjRule.end() ? -1 : it->second;
        ReleaseSRWLockShared(&gLock);
        return r;
    }

    static bool HolderMatch(ModAudio& a, uint8_t* ctx)
    {
        if (!ctx || a.holderItem < 0 || !gItemEquipped) return false;
        alignas(16) uint8_t cond[0x80] = {};
        *reinterpret_cast<int*>(cond + 0x18) = a.holderItem; // the check reads only cond+0x18
        return gItemEquipped(cond, ctx);
    }

    static void TurretSweep(); // turret section below

    // ---- hooks ---------------------------------------------------------------------------------
    static uint32_t __fastcall HookPostEvent(uint32_t ev, uint64_t obj, uint32_t flags, void* cb, void* cookie, uint32_t nExt, void* ext, uint32_t pid)
    {
        HookTimer t(H_POST);
        HitchCheck();
        TryLoadBanks();
        TurretSweep();
        if (obj && obj == *reinterpret_cast<const uint64_t*>(Base() + kAmbienceEntity)) {
            AcquireSRWLockExclusive(&gAmbienceLock);
            if (std::find(gAmbienceEvents.begin(), gAmbienceEvents.end(), ev) == gAmbienceEvents.end())
                gAmbienceEvents.push_back(ev);
            ReleaseSRWLockExclusive(&gAmbienceLock);
            // Suppress the stock ambience bed during the opening. Vehicle
            // engine starts and other positional events must still reach Wwise.
            if (gIncheonCinematicAudio.load()) return 0;
        }
        int r = RuleForObject(obj);
        if (r >= 0 && BankReady(gAudio[r])) {
            auto it = gAudio[r].events.find(ev);
            if (it != gAudio[r].events.end()) {
                if (!it->second.to || !Admit(obj, it->second)) return 0;
                ev = it->second.to;
            }
        } else if (tTaskCtx) {
            for (auto& a : gAudio) {
                if (a.holder.empty() || !BankReady(a)) continue;
                auto it = a.holder.find(ev);
                if (it == a.holder.end() || !HolderMatch(a, tTaskCtx)) continue;
                if (!it->second.to || !Admit(obj, it->second)) return 0;
                ev = it->second.to;
                break;
            }
        }
        const auto playing = t.Orig([&] { return gPostEvent(ev, obj, flags, cb, cookie, nExt, ext, pid); });
        if (playing && IncheonSessionActive()) {
            static const bool probe = GetPrivateProfileIntA("incheon", "vehicle_sound_probe", 0,
                ".\\sdmod\\sdmod.ini") != 0;
            if (probe) {
                static const uint32_t engineStarts[] = {
                    IdOf("play_sdmod_sturmwagen_engine_traffic"), IdOf("play_sdmod_sturmwagen_engine"),
                    IdOf("play_sdmod_citroen15_engine_traffic"), IdOf("play_sdmod_citroen15_engine"),
                    IdOf("play_sdmod_kwt3485_engine_traffic"), IdOf("play_sdmod_kwis2_engine_traffic")
                };
                if (std::find(std::begin(engineStarts), std::end(engineStarts), ev) != std::end(engineStarts))
                    Log("incheon: Wwise accepted vehicle engine event %08X playing %u", ev, playing);
            }
        }
        return playing;
    }

    static int __fastcall HookSetSwitch(uint32_t group, uint32_t state, uint64_t obj)
    {
        HookTimer t(H_SWITCH);
        TryLoadBanks();
        if (group == kWeaponTypeGroup) {
            int hit = -1;
            for (size_t i = 0; i < gAudio.size(); ++i)
                if (gAudio[i].switchValue && gAudio[i].switchValue == state) hit = static_cast<int>(i);
            AcquireSRWLockExclusive(&gLock);
            if (hit >= 0) gObjRule[obj] = hit;
            else gObjRule.erase(obj);
            ReleaseSRWLockExclusive(&gLock);
            // the stock containers never see the mod value: anything not remapped plays the stand-in
            if (hit >= 0 && gAudio[hit].standIn) state = gAudio[hit].standIn;
        }
        return t.Orig([&] { return gSetSwitch(group, state, obj); });
    }

    static int __fastcall HookExecAction(uint32_t ev, int action, uint64_t obj, int ms, int curve, uint32_t pid)
    {
        HookTimer t(H_EXEC);
        int r = RuleForObject(obj);
        if (r >= 0 && BankReady(gAudio[r])) {
            auto it = gAudio[r].events.find(ev);
            if (it != gAudio[r].events.end() && it->second.to) ev = it->second.to;
        }
        return t.Orig([&] { return gExecAction(ev, action, obj, ms, curve, pid); });
    }

    static void LogUnlistedAction(const ModAudio& a, uint32_t action)
    {
        static std::unordered_map<uint32_t, int> seen;
        AcquireSRWLockExclusive(&gLock);
        bool first = seen.emplace(action, 1).second;
        ReleaseSRWLockExclusive(&gLock);
        if (first) Log("audio: [%s] d_tags action %08X not in [audio] dialogue.* table", a.id.c_str(), action);
    }

    static bool VoiceRuleAllowed(const ModAudio& a)
    {
        if (a.id == "playable_jason" || a.id.rfind("playable_jason.", 0) == 0)
            return IsJasonVoiceEnabled() && !IncheonSessionActive();
        return true;
    }

    // d_tags pick for one of our voices: index into the action's list; -1 = not ours / not
    // configured (let Wwise resolve), -2 = configured silent
    static int PickDialogue(const ModAudio& a, const uint32_t* args, uint32_t n, const std::vector<uint32_t>** nodes, const std::vector<uint32_t>** events)
    {
        if (!a.voice || n < 2 || args[0] != a.voice || !BankReady(a) || !VoiceRuleAllowed(a)) return -1;
        auto it = a.dialogue.find(args[1]);
        if (it == a.dialogue.end()) {
            LogUnlistedAction(a, args[1]);
            if (!a.dialogueDefaultSet) return -1;
            *nodes = &a.dialogueDefault;
            *events = &a.dialogueDefaultEvents;
        } else {
            *nodes = &it->second;
            *events = &a.dialogueEvents.at(args[1]);
        }
        if ((*nodes)->empty()) return -2;
        return static_cast<int>(Rand() % (*nodes)->size());
    }

    static uint32_t __fastcall HookResolve(uint32_t ev, const uint32_t* args, uint32_t n, uint32_t seq)
    {
        HookTimer t(H_RESOLVE);
        if (ev == kDTags && args) {
            for (auto& a : gAudio) {
                if (!VoiceRuleAllowed(a)) continue;
                const std::vector<uint32_t>* nodes = nullptr;
                const std::vector<uint32_t>* events = nullptr;
                int k = PickDialogue(a, args, n, &nodes, &events);
                if (k == -1) continue;
                t.soldier = true;
                return k < 0 ? 0 : (*nodes)[k];
            }
        }
        if (ev == kDTags && IncheonSessionActive()) return 0;
        return t.Orig([&] { return gResolve(ev, args, n, seq); });
    }

    // dialogue_route=direct: our voice's d_tags requests never reach the DynamicSequence; the
    // picked container's play_ event is posted on the speaker's AudioEntity like the context lines
    // (per-speaker cooldown), and Prepare reports failure so no speech state is held for it.
    static uint32_t __fastcall HookDialogPrepare(uint8_t* self, uint8_t* args, uint32_t flag)
    {
        HookTimer t(H_PREPARE);
        if (self && args) {
            const uint32_t* av = reinterpret_cast<const uint32_t*>(args + 8);
            uint32_t n = *reinterpret_cast<const uint32_t*>(args + 0x20);
            uint32_t ev = *reinterpret_cast<const uint32_t*>(args + 0x24);
            if (ev == kDTags && n <= 6) {
                for (auto& a : gAudio) {
                    if (!a.dialogueDirect || !VoiceRuleAllowed(a)) continue;
                    const std::vector<uint32_t>* nodes = nullptr;
                    const std::vector<uint32_t>* events = nullptr;
                    int k = PickDialogue(a, av, n, &nodes, &events);
                    if (k == -1) continue;
                    t.soldier = true;
                    void* entity = *reinterpret_cast<void**>(self + 0x68);
                    if (k >= 0 && entity && gCreatePlay) {
                        EvMap cool;
                        cool.group = 0x5BEEC5u;
                        cool.windowMs = a.speechCooldownMs / 2;
                        if (Admit(reinterpret_cast<uint64_t>(entity), cool)) {
                            uint32_t e = (*events)[k];
                            t.Orig([&] { return gCreatePlay(entity, e, nullptr, 0, nullptr); });
                        }
                    }
                    return 0;
                }
            }
        }
        // Suppress stock Hong Kong Cantonese dialogue sequences during Incheon.
        if (IncheonSessionActive()) return 0;
        return t.Orig([&] { return gDialogPrepare(self, args, flag); });
    }

    static bool __fastcall HookQSEA(uint8_t* self, uint32_t ev, const char* context, void* cb, uint32_t prio, bool force, bool subtitle)
    {
        HookTimer t(H_QSEA);
        uint8_t* prof = self ? *reinterpret_cast<uint8_t**>(self + kVoiceProfileOff) : nullptr;
        if (prof) {
            uint32_t tag = *reinterpret_cast<uint32_t*>(prof + kProfileTagVoice);
            for (auto& a : gAudio) {
                if (!a.voice || tag != a.voice || !BankReady(a) || !VoiceRuleAllowed(a)) continue;
                t.soldier = true;
                char c[96];
                size_t i = 0;
                for (const char* p = context ? context : ""; *p && i + 1 < sizeof(c); ++p) c[i++] = static_cast<char>(toupper(static_cast<unsigned char>(*p)));
                c[i] = 0;
                auto it = a.contexts.find(c);
                if (it == a.contexts.end()) {
                    // first sighting of an unlisted context: log it once (mod.ini context.<name>=)
                    static std::unordered_map<std::string, int> seen;
                    AcquireSRWLockExclusive(&gLock);
                    bool first = seen.emplace(c, 1).second;
                    ReleaseSRWLockExclusive(&gLock);
                    if (first) Log("audio: [%s] speech context %s (event %08X) not in [audio] context.* table", a.id.c_str(), c, ev);
                }
                const EvMap* m = it != a.contexts.end() ? &it->second : (a.contextDefaultSet ? &a.contextDefault : nullptr);
                if (!m) break;
                if (!m->to) return false;
                void* entity = self + kActorEntityOff;
                EvMap cool = *m;
                cool.group = 0x5BEEC4u; // one speech group per speaker
                cool.windowMs = a.speechCooldownMs;
                if (!Admit(reinterpret_cast<uint64_t>(entity), cool)) return false;
                uint32_t e = m->to;
                return gCreatePlay && t.Orig([&] { return gCreatePlay(entity, e, nullptr, 0, nullptr); });
            }
        }
        if (IncheonSessionActive()) return false;
        return t.Orig([&] { return gQSEA(self, ev, context, cb, prio, force, subtitle); });
    }

    static void __fastcall HookTaskBegin(void* task, uint8_t* ctx)
    {
        HookTimer t(H_TASK);
        uint8_t* prev = tTaskCtx;
        tTaskCtx = ctx;
        t.Orig([&] { gTaskBegin(task, ctx); return 0; });
        tTaskCtx = prev;
    }

    // ---- turret traverse (called by vehweapon.cc every vehicle update) ------------------------
    // The vehicle's AudioEntity: SimObject components (qArray +0x60, data +0x68, 0x10 per holder),
    // slot Vehicle_HkAudioEntityComponent = 28 (SDK simobjectgame.hh: CVBase_COUNT 27 - 1 + 2);
    // type uid family 0xD2000001 (HkAudioEntityComponent, SDK _TypeUID), AudioEntity at +0x40.
    static uint64_t ComponentAudioEntity(void* so, uint32_t slot)
    {
        if (!so) return 0;
        uint8_t* o = static_cast<uint8_t*>(so);
        uint32_t n = *reinterpret_cast<uint32_t*>(o + 0x60);
        uint8_t* tbl = *reinterpret_cast<uint8_t**>(o + 0x68);
        if (!tbl || n <= slot) return 0;
        uint8_t* comp = *reinterpret_cast<uint8_t**>(tbl + slot * 0x10);
        if (!comp) return 0;
        uint32_t t = *reinterpret_cast<uint32_t*>(comp + 0x18);
        if ((t & 0xFE000000u) != 0xD2000000u || !(t & 1)) return 0;
        return reinterpret_cast<uint64_t>(comp + kActorEntityOff);
    }

    static void PostOwn(uint32_t ev, uint64_t obj)
    {
        if (gPostEvent && ev && obj) gPostEvent(ev, obj, 0, nullptr, nullptr, 0, nullptr, 0);
    }

    bool PlayIncheonDialogue(const char* event, void* actor)
    {
        const auto entity = ComponentAudioEntity(actor, 40);
        if (!gPostEvent || !entity) return false;
        for (const auto& audio : gAudio) {
            if (audio.id != "incheon.quay" || !BankReady(audio)) continue;
            const auto id = IdOf(event);
            if (!gPostEvent(id, entity, 0, nullptr, nullptr, 0, nullptr, 0)) return false;
            if (strncmp(event, "play_sdmod_quay_", 16) == 0) BeginIncheonLipSync(actor, id);
            if (strncmp(event, "stop_sdmod_quay_", 16) == 0) StopIncheonLipSync(actor);
            return true;
        }
        return false;
    }

    bool PlayIncheonCombatBark(const char* faction, const char* category, void* actor)
    {
        if (!faction || !category || !actor || !gPostEvent) return false;
        const auto entity = ComponentAudioEntity(actor, 40);
        if (!entity) return false;
        for (const auto& audio : gAudio) {
            if (audio.id != "incheon.voices" || !BankReady(audio)) continue;
            EvMap cool{};
            cool.group = 0x5BEEC6u;
            cool.windowMs = (!strcmp(category, "death") || !strcmp(category, "pain")) ? 900u : 4500u;
            if (!Admit(entity, cool)) return false;
            char eventName[96];
            sprintf_s(eventName, "play_sdmod_inc_%s_%s", faction, category);
            const auto id = IdOf(eventName);
            const bool ok = gPostEvent(id, entity, 0, nullptr, nullptr, 0, nullptr, 0) != 0;
            if (ok) {
                static unsigned logged = 0;
                if (logged < 16) {
                    ++logged;
                    Log("audio: incheon combat bark %s on %p", eventName, actor);
                }
            }
            return ok;
        }
        return false;
    }

    bool PlayGoreSound(void* actor, const char* eventName)
    {
        if (!eventName || !*eventName || !gPostEvent) return false;
        uint64_t entity = ComponentAudioEntity(actor, 40);
        if (!entity) {
            void* player = *reinterpret_cast<void**>(Base() + eng::kLocalPlayer);
            if (player) entity = ComponentAudioEntity(player, 40);
        }
        if (!entity) return false;
        for (const auto& audio : gAudio) {
            if (audio.id != "gore" || !BankReady(audio)) continue;
            const auto id = IdOf(eventName);
            return gPostEvent(id, entity, 0, nullptr, nullptr, 0, nullptr, 0) != 0;
        }
        return false;
    }

    bool PlayJasonBark(void* actor, uint32_t eventId)
    {
        if (!actor || !eventId || !gCreatePlay || !IsJasonVoiceEnabled() || IncheonSessionActive()) return false;
        const uint64_t entity = ComponentAudioEntity(actor, 40);
        if (!entity) return false;
        for (const auto& audio : gAudio) {
            if (audio.id != "playable_jason" || !BankReady(audio)) continue;
            EvMap cool{};
            cool.group = 0x5BEEC4u; // share speech group with HookQSEA so barks never talk over free-roam lines
            cool.windowMs = audio.speechCooldownMs;
            if (!Admit(entity, cool)) return false;
            return gCreatePlay(reinterpret_cast<void*>(entity), eventId, nullptr, 0, nullptr);
        }
        return false;
    }

    bool TriggerNpcAmbientSpeech(void* npcSimObject, const char* context)
    {
        if (!npcSimObject || !context || !*context || IncheonSessionActive()) return false;
        const uint16_t flags = *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(npcSimObject) + 0x4C);
        if ((flags & 0x4000u) == 0 || (flags & 0x0002u) != 0) return false;
        QSEA_t fn = gQSEA;
        if (!fn) {
            static QSEA_t directFn = reinterpret_cast<QSEA_t>(Resolve(kQueueSpeechExtAmbient));
            fn = directFn;
        }
        if (!fn) return false;
        const uint64_t entity = ComponentAudioEntity(npcSimObject, 40);
        if (!entity) return false;
        uint8_t* comp = reinterpret_cast<uint8_t*>(entity - kActorEntityOff);
        // ActorAudioComponent: +0x168 = speech enabled, +0x1A0 = VoiceProfile*
        if (!comp[0x168]) return false;
        uint8_t* prof = *reinterpret_cast<uint8_t**>(comp + kVoiceProfileOff);
        if (!prof) return false;
        // Call original QueueSpeechExternalAmbient with ev=0 (resolves default ambient speech event at 0x5A8F9B),
        // priority=5, force=false, subtitle=false (matches DialogueTask 0x2ED6F8).
        return fn(comp, 0u, context, nullptr, 5u, false, false);
    }

    static uint64_t StartBurst(const char* modId, uint64_t entity)
    {
        for (const auto& audio : gAudio) {
            if (audio.id != modId || !audio.mountedStart || !audio.mountedStop || !BankReady(audio)) continue;
            if (entity && gPostEvent && gPostEvent(audio.mountedStart, entity, 0, nullptr, nullptr, 0, nullptr, 0))
                return entity;
        }
        return 0;
    }

    static uint64_t VehicleAudioEntity(void* vehicle)
    {
        return ComponentAudioEntity(vehicle, 28);
    }

    bool SetIncheonVehicleEngine(void* vehicle, bool running, bool traffic)
    {
        const auto entity = VehicleAudioEntity(vehicle);
        if (!entity) return false;
        auto* component = reinterpret_cast<uint8_t*>(entity - kActorEntityOff);
        if (*reinterpret_cast<const uint32_t*>(component + 0x18) != 0xD2000005 ||
            !component[0x27D] || !*reinterpret_cast<void**>(component + 0x1B8)) return false;

        auto& driverOverride = *reinterpret_cast<int*>(component + 0x1B4);
        auto& useOverride = component[0x27F];
        auto& engineFlags = component[0x27C];
        if (traffic) {
            // Scripted offshore driving uses normal traffic audio rather than
            // the stock silent AI subprofile. The engine keeps ownership of RPM
            // and soundbank changes through its usual audio update.
            driverOverride = 2; // VehicleAudioComponent::eDriverType_Traffic
            useOverride = 1;
        } else if (useOverride && driverOverride == 2) {
            useOverride = 0;
        }
        if (running) engineFlags |= 2;
        else engineFlags &= ~2;
        return true;
    }

    uint64_t AudioStartMountedBurst(const char* modId, void* vehicle)
    {
        return StartBurst(modId, VehicleAudioEntity(vehicle));
    }

    void AudioPlayMountedRound(const char* modId, void* vehicle)
    {
        for (const auto& audio : gAudio) {
            if (audio.id != modId || !audio.mountedRound || !BankReady(audio)) continue;
            uint64_t entity = VehicleAudioEntity(vehicle);
            if (!entity) entity = ComponentAudioEntity(vehicle, 40);
            if (!entity) {
                void* player = *reinterpret_cast<void**>(Base() + eng::kLocalPlayer);
                if (player) entity = ComponentAudioEntity(player, 40);
            }
            if (entity) PostOwn(audio.mountedRound, entity);
            return;
        }
    }

    uint64_t AudioStartActorBurst(const char* modId, void* actor)
    {
        return StartBurst(modId, ComponentAudioEntity(actor, 40)); // Character_HkAudioEntityComponent
    }

    void AudioStopBurst(const char* modId, uint64_t entity)
    {
        if (!entity) return;
        for (const auto& audio : gAudio) {
            if (audio.id == modId && audio.mountedStop) {
                PostOwn(audio.mountedStop, entity);
                return;
            }
        }
    }

    // stop loops of vehicles whose update stopped calling (exit / despawn); from PostEvent
    static void TurretSweep()
    {
        if (gTurretCfg.empty()) return;
        ULONGLONG now = GetTickCount64();
        if (now - gTurretSweep < 250) return;
        gTurretSweep = now;
        AcquireSRWLockExclusive(&gTurretLock);
        for (auto it = gTurret.begin(); it != gTurret.end();) {
            if (now - it->second.lastTick > 500) {
                if (it->second.moving) {
                    for (auto& c : gTurretCfg) // the loop is stopped by every configured stop event (same entity)
                        PostOwn(c.stop, it->second.entity);
                }
                it = gTurret.erase(it);
            } else {
                ++it;
            }
        }
        ReleaseSRWLockExclusive(&gTurretLock);
    }

    void AudioTurretAngle(const char* vehweaponId, void* vehicleSimObject, float yawRad, float dt)
    {
        if (!vehweaponId || !vehicleSimObject || dt <= 0.0f) return;
        const TurretCfg* c = nullptr;
        for (auto& t : gTurretCfg)
            if (_stricmp(t.id.c_str(), vehweaponId) == 0) c = &t;
        if (!c || c->mod < 0 || !BankReady(gAudio[c->mod])) return;
        AcquireSRWLockExclusive(&gTurretLock);
        TurretState& st = gTurret[vehicleSimObject];
        st.lastTick = GetTickCount64();
        if (!st.entity) st.entity = VehicleAudioEntity(vehicleSimObject);
        float rate = 0.0f;
        if (st.have) {
            float d = yawRad - st.yaw;
            while (d > 3.14159265f) d -= 6.2831853f;
            while (d < -3.14159265f) d += 6.2831853f;
            rate = fabsf(d) / dt * 57.29578f;
        }
        st.have = true;
        st.yaw = yawRad;
        uint32_t post = 0;
        if (rate > c->threshold) { st.above += dt; st.below = 0; }
        else { st.below += dt; st.above = 0; }
        if (!st.moving && st.above >= 0.06f) { st.moving = true; post = c->start; }
        else if (st.moving && st.below >= 0.12f) { st.moving = false; post = c->stop; }
        uint64_t ent = st.entity;
        ReleaseSRWLockExclusive(&gTurretLock);
        if (post) {
            if (!ent) {
                static bool warned;
                if (!warned) { warned = true; Log("audio: turret %s: vehicle has no audio entity (component slot 28 check failed)", vehweaponId); }
                return;
            }
            PostOwn(post, ent);
        }
    }

    static bool Hook(const Func& f, void* detour, void** orig)
    {
        void* p = Resolve(f);
        if (!p) return false;
        if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
            Log("audio: hook FAILED: %s", f.name);
            return false;
        }
        Log("audio: hooked %s at +%llX", f.name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - Base()));
        return true;
    }

    // ---- config --------------------------------------------------------------------------------
    static int SlotIndex(const std::string& mod, const std::string& key)
    {
        char full[MAX_PATH];
        GetFullPathNameA("sdmod\\slots.ini", MAX_PATH, full, nullptr);
        int n = GetPrivateProfileIntA("slots", (mod + "." + key).c_str(), 0, full);
        return n > 0 ? 183 + n : -1; // eINVENTORY_ITEM_DLC_01 = 184
    }

    static bool ReadMod(const Mod& m, ModAudio& a, std::unordered_map<std::string, ModAudio>& subs)
    {
        char full[MAX_PATH];
        GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
        static char sec[32768];
        DWORD n = GetPrivateProfileSectionA("audio", sec, sizeof(sec), full);
        if (!n) return false;
        a.id = m.id;
        for (const char* p = sec; *p; p += strlen(p) + 1) {
            std::string line = p;
            if (line.empty() || line[0] == ';') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = Trim(line.substr(0, eq)), v = line.substr(eq + 1);
            size_t sc = v.find(';');
            if (sc != std::string::npos) v = v.substr(0, sc);
            v = Trim(v);
            if (k == "bank" || k.rfind("bank.", 0) == 0) {
                if (gBanks.size() == gBanks.capacity()) { Log("audio: [%s] too many banks", m.id.c_str()); continue; }
                Bank b;
                b.mod = m.id;
                b.path = m.dir + "\\" + v;
                FILE* f = fopen(b.path.c_str(), "rb");
                if (!f) { Log("audio: [%s] bank %s not found", m.id.c_str(), b.path.c_str()); continue; }
                fseek(f, 0, SEEK_END);
                long sz = ftell(f);
                fseek(f, 0, SEEK_SET);
                b.mem = _aligned_malloc(static_cast<size_t>(sz), 16); // in-memory banks: 16-aligned, kept for the session
                b.size = static_cast<uint32_t>(sz);
                bool ok = b.mem && fread(b.mem, 1, sz, f) == static_cast<size_t>(sz);
                fclose(f);
                const uint8_t* d = static_cast<const uint8_t*>(b.mem);
                if (!ok || sz < 28 || memcmp(d, "BKHD", 4) != 0 || *reinterpret_cast<const uint32_t*>(d + 8) != 88) {
                    Log("audio: [%s] %s is not a v88 bank", m.id.c_str(), b.path.c_str());
                    continue;
                }
                b.id = *reinterpret_cast<const uint32_t*>(d + 12);
                auto& owner = k == "bank" ? a : subs[k.substr(5)];
                owner.bank = static_cast<int>(gBanks.size());
                gBanks.push_back(b);
            } else if (k == "switch" || k.rfind("switch.", 0) == 0) {
                ModAudio& t = k == "switch" ? a : subs[k.substr(7)];
                auto p2 = Split(v, ':');
                if (!p2.empty()) t.switchValue = IdOf(p2[0]);
                if (p2.size() > 1) t.standIn = IdOf(p2[1]);
            } else if (k.rfind("event.", 0) == 0) {
                // event.<stock> (main switch) or event.<tag>.<stock> (switch.<tag>)
                std::string rest = k.substr(6);
                size_t dot = rest.find('.');
                if (dot == std::string::npos) a.events[IdOf(rest)] = ParseMap(v);
                else subs[rest.substr(0, dot)].events[IdOf(rest.substr(dot + 1))] = ParseMap(v);
            } else if (k == "mounted_round") {
                a.mountedRound = IdOf(v);
            } else if (k == "mounted_burst" || k == "burst") {
                auto events = Split(v, ',');
                if (events.size() == 2) {
                    a.mountedStart = IdOf(events[0]);
                    a.mountedStop = IdOf(events[1]);
                }
            } else if (k.rfind("turret.", 0) == 0) {
                // turret.<vehweapon id>=<start event>,<stop event>[,<deg/s threshold>]
                auto p2 = Split(v, ',');
                if (p2.size() >= 2) {
                    TurretCfg tc;
                    tc.id = k.substr(7);
                    tc.start = IdOf(p2[0]);
                    tc.stop = IdOf(p2[1]);
                    if (p2.size() > 2) tc.threshold = static_cast<float>(atof(p2[2].c_str()));
                    tc.mod = static_cast<int>(gAudio.size()); // index of this mod's main entry (pushed first)
                    gTurretCfg.push_back(tc);
                }
            } else if (k == "holder.item") {
                a.holderKey = v;
            } else if (k.rfind("holder.", 0) == 0) {
                const auto name = k.substr(7);
                const auto dot = name.find('.');
                if (dot == std::string::npos) a.holder[IdOf(name)] = ParseMap(v);
                else {
                    auto& holder = subs[name.substr(0, dot)];
                    const auto key = name.substr(dot + 1);
                    if (key == "item") holder.holderKey = v;
                    else holder.holder[IdOf(key)] = ParseMap(v);
                }
            } else if (k == "voice" || k.rfind("voice.", 0) == 0) {
                ModAudio& t = k == "voice" ? a : subs[k.substr(6)];
                t.voice = IdOf(v);
            } else if (k.rfind("dialogue.", 0) == 0) {
                std::string rest = k.substr(9);
                size_t dot = rest.find('.');
                ModAudio& t = (dot != std::string::npos && rest.substr(dot + 1) != "*")
                    ? subs[rest.substr(0, dot)]
                    : (dot != std::string::npos ? subs[rest.substr(0, dot)] : a);
                std::string act = dot != std::string::npos ? rest.substr(dot + 1) : rest;
                std::vector<uint32_t> ids, evs;
                for (auto& s : Split(v, ',')) {
                    ids.push_back(IdOf(s));
                    evs.push_back(IdOf("play_" + s)); // sdpack spec convention: play_<container>
                }
                if (act == "*") { t.dialogueDefault = ids; t.dialogueDefaultEvents = evs; t.dialogueDefaultSet = true; }
                else { t.dialogue[IdOf(act)] = ids; t.dialogueEvents[IdOf(act)] = evs; }
            } else if (k == "dialogue_route" || k.rfind("dialogue_route.", 0) == 0) {
                ModAudio& t = k == "dialogue_route" ? a : subs[k.substr(15)];
                t.dialogueDirect = _stricmp(v.c_str(), "direct") == 0;
            } else if (k.rfind("context.", 0) == 0) {
                std::string rest = k.substr(8);
                size_t dot = rest.find('.');
                ModAudio& t = dot != std::string::npos ? subs[rest.substr(0, dot)] : a;
                std::string c = Upper(dot != std::string::npos ? rest.substr(dot + 1) : rest);
                if (c == "*") { t.contextDefault = ParseMap(v); t.contextDefaultSet = true; }
                else t.contexts[c] = ParseMap(v);
            } else if (k == "speech_cooldown_ms" || k.rfind("speech_cooldown_ms.", 0) == 0) {
                ModAudio& t = k == "speech_cooldown_ms" ? a : subs[k.substr(19)];
                t.speechCooldownMs = static_cast<uint32_t>(strtoul(v.c_str(), nullptr, 10));
            } else if (k.rfind("voice_bank.", 0) == 0) {
                // Share an already-loaded bank.<bankTag> with a voice sub-entry (e.g. voice_bank.pva=voices)
                auto it = subs.find(v);
                if (it != subs.end() && it->second.bank >= 0) subs[k.substr(11)].bank = it->second.bank;
            }
        }
        if (!a.holderKey.empty()) a.holderItem = SlotIndex(m.id, a.holderKey);
        Log("audio: [%s] bank %s, switch %08X->%08X, %zu event map(s), holder item %d with %zu map(s), voice %08X with %zu dialogue / %zu context map(s), dialogue route %s",
            m.id.c_str(), a.bank >= 0 ? gBanks[a.bank].path.c_str() : "-", a.switchValue, a.standIn, a.events.size(), a.holderItem, a.holder.size(), a.voice, a.dialogue.size(), a.contexts.size(), a.dialogueDirect ? "direct" : "sequence");
        return true;
    }

    void InstallAudio(const std::vector<Mod>& mods)
    {
        char ini[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, ini, nullptr);
        if (!GetPrivateProfileIntA("debug", "audio", 1, ini)) { Log("audio: off ([debug] audio=0)"); return; }
        {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            gTickMs = 1000.0 / static_cast<double>(f.QuadPart);
            gMainThread = GetCurrentThreadId(); // InstallHooks runs on the thread that loads the proxy (main)
        }
        gBanks.reserve(mods.size() * 4 + 4); // Bank* cookies must stay valid (no reallocation)
        for (auto& m : mods) {
            ModAudio a;
            std::unordered_map<std::string, ModAudio> subs;
            if (!ReadMod(m, a, subs)) continue;
            gAudio.push_back(a);
            for (auto& kv : subs) {
                ModAudio t = std::move(kv.second);
                t.id = m.id + "." + kv.first;
                if (t.bank < 0) t.bank = a.bank;
                if (!t.holderKey.empty()) t.holderItem = SlotIndex(m.id, t.holderKey);
                Log("audio: [%s] bank %s, switch %08X->%08X, %zu event map(s), holder item %d with %zu map(s), voice %08X (%zu dialogue / %zu context)",
                    t.id.c_str(), t.bank >= 0 ? gBanks[t.bank].path.c_str() : "-", t.switchValue, t.standIn, t.events.size(), t.holderItem, t.holder.size(), t.voice, t.dialogue.size(), t.contexts.size());
                gAudio.push_back(std::move(t));
            }
        }
        if (gAudio.empty()) return;
        bool anySwitch = false, anyHolder = false, anyVoice = false;
        for (auto& a : gAudio) {
            anySwitch |= a.switchValue != 0;
            anyHolder |= !a.holder.empty();
            anyVoice |= a.voice != 0;
        }
        gIsInit = reinterpret_cast<IsInit_t>(Resolve(kIsInitialized));
        gQueueBank = reinterpret_cast<QueueBank_t>(Resolve(kQueueBank));
        gCreatePlay = reinterpret_cast<CreatePlay_t>(Resolve(kCreateAndPlay));
        {
            Func f = { "InventoryIsItemEquipped::Check", 0, kItemEquippedRva, kItemEquippedBytes };
            void* p = Resolve(f);
            uint8_t* raw = reinterpret_cast<uint8_t*>(Base() + kItemEquippedRva);
            if (!p && *raw == 0xE9) p = raw; // detoured by alias.cc: calling through it is fine
            gItemEquipped = reinterpret_cast<Check_t>(p);
        }
        if (!gIsInit || !gQueueBank) Log("audio: bank loading unavailable on this build (mod banks off)");
        // PostEvent also drives the lazy bank load, so it is hooked whenever a bank exists
        if (!Hook(kPostEvent, reinterpret_cast<void*>(&HookPostEvent), reinterpret_cast<void**>(&gPostEvent)))
            Log("audio: PostEvent hook unavailable: mod banks are not loaded");
        if (anySwitch) {
            if (!Hook(kSetSwitch, reinterpret_cast<void*>(&HookSetSwitch), reinterpret_cast<void**>(&gSetSwitch))) Log("audio: weapon sounds stay stock");
            Hook(kExecAction, reinterpret_cast<void*>(&HookExecAction), reinterpret_cast<void**>(&gExecAction));
        }
        if (anyHolder && gItemEquipped)
            Hook(kAudioTaskBegin, reinterpret_cast<void*>(&HookTaskBegin), reinterpret_cast<void**>(&gTaskBegin));
        if (anyVoice || IncheonInstalled()) {
            bool anyDirect = IncheonInstalled();
            for (auto& a : gAudio) anyDirect |= a.dialogueDirect;
            if (anyDirect && gCreatePlay)
                Hook(kDialogPrepare, reinterpret_cast<void*>(&HookDialogPrepare), reinterpret_cast<void**>(&gDialogPrepare));
            Hook(kResolveDialogue, reinterpret_cast<void*>(&HookResolve), reinterpret_cast<void**>(&gResolve));
            if (gCreatePlay) Hook(kQueueSpeechExtAmbient, reinterpret_cast<void*>(&HookQSEA), reinterpret_cast<void**>(&gQSEA));
        }
    }
}
