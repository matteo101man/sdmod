// Lip flap for mod voice lines (spec: specs/CHARACTER.md section 9). GOG CL492282 only: every
// address is prologue-checked; a mismatch disables the feature, stock behaviour is untouched.
//
// How the game animates a speaking face [N = read in the GOG disassembly]:
//  * Every AudioEvent is posted by AudioEvent::Post 0x14A180 = AK::SoundEngine::PostEvent(
//    +0x20 event id, +0x68 AudioEntity* (game object), flags 0x30005, callback 0x14E7C0, this).
//    The callback parses Wwise markers: label "len:<ms>" -> event+0x60 = ms * 0.001; any other
//    label -> event+0x58 = qSymbolUC(label) (CRC32 of the upper-cased text).
//  * Stock voice WEMs carry two markers at sample 0: "len:1251" and the line name, e.g.
//    "Lonnie.shocked.001.C" (2,770 of the first 3,000 English(US).pck WEMs).
//  * Speech queued by ActorAudioComponent (QueueSpeechExternalAmbient 0x5A8B70 -> 0x5A7D20)
//    attaches a SpeechControlCallback (vtable slot 1 = 0x59B4E0): on the marker notification it
//    copies the line uid / length into the speaker's DialogueAnimationComponent (+0x58 / +0x5C);
//    at the end of the line it calls DialogueAnimationComponent::Stop 0x5ACAB0.
//  * DialogueAnimationComponent::Update(comp, dt) 0x5AF370: when idle (+0xA8 bit 0) and +0x58 is
//    an AnimationResource uid present in the animation database (*0x23CE050 + 0x58, qTree by uid,
//    entry = node - 0x28, entry+0x68 -> resource with +0x60 != 0), it sets +0x60 = uid and calls
//    PlayAnim 0x5A5BD0: a BlendAddNode (blend-in 0.1 s; BlendNode +0x9B fading in, +0x9C rate,
//    +0xA0 weight) with an AnimationNode of that clip, added at priority 10 to the character's pose
//    tree. So lip sync = a per-line ADDITIVE facial clip named like the line ("Wei.purchase.001.C",
//    235 such clips, all in mission banks); free-roam barks without a clip keep a still face.
//
// What this file does for a mod voice (mod.ini [lipsync], tools/gen_lipsync.py):
//  1. AudioEvent::Post hook: an event listed as ev.<name> (or d_tags when dtags=1) posted on an
//     ActorAudioComponent's entity (entity - 0x40) whose VoiceProfile (+0x1A0) TagVoice (+0x2C)
//     is the [lipsync] voice -> the speaker (component +0x28 = SimObject) starts talking with the
//     event's mean envelope.
//  2. Marker callback hook: a marker label "SDMOD:<wav stem>" on such an event swaps in that
//     line's exact envelope / length (only if the bank's WEMs carry the label; optional).
//  3. DialogueAnimationComponent::Update hook (game thread, per character per frame): starts a
//     stock additive talking clip (FAC_PedTalking_0x, Facial group, jaw + lips + eyelids) on an
//     idle component exactly as the engine does for a stock line, drives the BlendAddNode weight
//     with the envelope every frame (rate 0, so the engine keeps our weight), and calls the
//     engine's Stop (0.1 s fade) when the line is over. A stock dialogue clip always wins.
#include "lipsync.hh"
#include "content.hh"
#include "game.hh"
#include "jason.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace sdmod
{
    uint32_t Hash32(const char* s); // content.cc (qStringHash32, case-sensitive CRC32)

    // hooked
    static constexpr Func kDacUpdate = { "DialogueAnimationComponent::Update", 0, 0x5AF370, "48 89 5C 24 18 56 48 83 EC 30 0F B6 81 A8 00 00" };
    static constexpr Func kEventPost = { "AudioEvent::Post", 0, 0x14A180, "48 89 5C 24 10 57 48 83 EC 40 33 DB 48 8B F9 48" };
    static constexpr Func kMarkerCb = { "AudioEvent::WwiseCallback", 0, 0x14E7C0, "40 57 48 83 EC 20 48 8B FA F6 C1 01 74 20 48 8B" };
    // called
    static constexpr Func kDacPlay = { "DialogueAnimationComponent::PlayAnim", 0, 0x5A5BD0, "48 8B C4 56 57 41 54 41 56 41 57 48 83 EC 70 48" };
    static constexpr Func kDacStop = { "DialogueAnimationComponent::Stop", 0, 0x5ACAB0, "40 53 48 83 EC 20 80 3D ED 1A E8 01 00 48 8B D9" };
    static constexpr Func kTreeFind = { "qTree::Find(uid)", 0, 0x16F000, "4C 8D 49 20 48 8B C1 49 3B C9 74 47 44 8B 40 18" };
    static constexpr Func kGetCompA = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45 8B C1 45 3B" };
    static constexpr Func kGetCompB = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33 C0 45" };
    static constexpr Func kGetAnimComp = { "SimObject::GetBaseAnimation", 0, 0x513DF0, "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24" };
    static constexpr Func kBoneIndex = { "Skeleton::GetBoneIndex", 0, 0x1B94E0, "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30" };
    static constexpr Func kGetLocal = { "SkeletalPose::GetQsTransformLS", 0, 0x1BBE70, "40 53 48 83 EC 20 48 8B 89 F8 00 00 00 48 63 DA" };
    static constexpr Func kSetLocal = { "SkeletalPose::SetQsTransformLS", 0, 0x1BDCF0, "85 D2 0F 88 60 03 00 00 4C 8B DC 4D 89 43 18 48" };
    // data
    static constexpr uint32_t kDacTypeUid = 0x208B098; // u32 component type, set by static init 0x595EB0
    static constexpr uint32_t kAnimDatabase = 0x23CE050; // AnimationDatabase*, +0x58 qTree<SkeletalAnimation> by clip uid
    static constexpr uint32_t kDTags = 0xFE15D2F1;     // Wwise dialogue event d_tags
    static constexpr uint32_t kLocalPlayer = 0x235C488; // SimObjectCharacter* of the player [engine.hh]
    // layouts [N]
    static constexpr uint32_t kCompOwner = 0x28;       // component -> SimObject
    static constexpr uint32_t kActorEntity = 0x40;     // ActorAudioComponent -> its AudioEntity
    static constexpr uint32_t kActorProfile = 0x1A0;   // ActorAudioComponent -> VoiceProfile*
    static constexpr uint32_t kProfileTag = 0x2C;      // VoiceProfile -> TagVoice (Wwise id)
    static constexpr uint32_t kEvId = 0x20, kEvEntity = 0x68;
    static constexpr uint32_t kDacTime = 0x50, kDacB54 = 0x54, kDacPending = 0x58, kDacLen = 0x5C, kDacUid = 0x60;
    static constexpr uint32_t kDacBlend = 0x78, kDacAnimNode = 0x90, kDacT98 = 0x98, kDacFlags = 0xA8;
    static constexpr uint32_t kBlendFadeIn = 0x9B, kBlendRate = 0x9C, kBlendWeight = 0xA0;

    struct alignas(16) Qs { float t[4], q[4], s[4]; };

    using Update_t = void(__fastcall*)(uint8_t*, float);
    using Post_t = uint32_t(__fastcall*)(uint8_t*);
    using Marker_t = void(__fastcall*)(uint64_t, uint64_t*);
    using Play_t = void(__fastcall*)(uint8_t*, uint32_t);
    using Stop_t = void(__fastcall*)(uint8_t*);
    using Find_t = uint8_t*(__fastcall*)(void*, uint32_t);
    using GetComp_t = uint8_t*(__fastcall*)(void*, uint32_t);
    using GetAnim_t = void*(__fastcall*)(void*);
    using BoneIndex_t = int(__fastcall*)(void*, uint32_t);
    using GetLocal_t = Qs*(__fastcall*)(void*, int);
    using SetLocal_t = void(__fastcall*)(void*, int, const Qs*);

    static Update_t gUpdate;
    static Post_t gPost;
    static Marker_t gMarker;
    static Play_t gPlay;
    static Stop_t gStop;
    static Find_t gFind;
    static GetComp_t gCompA, gCompB;
    static GetAnim_t gGetAnim;
    static BoneIndex_t gBoneIndex;
    static GetLocal_t gGetLocal;
    static SetLocal_t gSetLocal;

    struct Env
    {
        uint32_t ms = 0;
        std::vector<uint8_t> v; // 20 Hz
        bool isVocal = false;   // grunt / hit / scream / death vocalization (4.3 deg assist vs 5.4 deg speech)
    };
    struct Clip
    {
        std::string name;
        uint32_t uid;
        float dur;
    };
    struct Voice
    {
        std::string mod;
        uint32_t tag = 0;
        float gain = 1.0f;
        bool dtags = false, direct = false;
        std::unordered_map<uint32_t, Env> events; // Wwise event id -> mean envelope
        std::unordered_map<uint32_t, Env> lines;  // Hash32(upper("SDMOD:<stem>")) -> envelope
        Env dtagsEnv;
        std::vector<Clip> clips;                  // ascending duration
    };
    struct Talk
    {
        const Env* env = nullptr;
        const Voice* voice = nullptr;
        ULONGLONG t0 = 0;
        bool started = false;
        bool releasing = false; // line ended: BlendAddNode stopped, jaw smoothly decaying to 0
        bool isDtags = false;   // true for d_tags / grunt vocalizations (~4.3 deg assist vs ~5.4 deg speech)
        uint32_t clip = 0;
        float clipDur = 0.0f;
        float smoothOpen = 0.0f;
        void* creature = nullptr;
        int logId = 0;          // > 0: this line is traced in sdmod.log
        float nextLog = 0.0f;
    };

    struct JawSlot
    {
        void* creature = nullptr;
        float open = 0.0f;
        float maxAngle = 0.095f; // rad (~5.4 deg speech assist, ~0.075 rad ~4.3 deg grunts/d_tags)
        ULONGLONG updatedTick = 0;
    };
    struct FaceRigCache
    {
        void* rig = nullptr;
        int jaw = -1;
        int lUpperLip = -1;
        int rUpperLip = -1;
        int lLowerLip = -1;
        int rLowerLip = -1;
    };

    static std::vector<Voice> gVoices;
    static std::unordered_map<uint8_t*, Talk> gTalk; // SimObject -> line in progress
    static SRWLOCK gLock = SRWLOCK_INIT;
    static std::atomic<size_t> gTalkCount{ 0 }; // gTalk.size(), readable without the lock
    static constexpr size_t kMaxJawSlots = 8;
    static JawSlot gJawSlots[kMaxJawSlots]{};
    static size_t gJawCount = 0;
    static SRWLOCK gJawLock = SRWLOCK_INIT;
    static std::atomic<size_t> gJawSlotCount{ 0 }; // fast-path atomic check for LipsyncApplyPose
    static constexpr size_t kRigCacheSize = 4;
    static FaceRigCache gRigCache[kRigCacheSize]{};
    static size_t gRigCacheNext = 0;
    static SRWLOCK gRigCacheLock = SRWLOCK_INIT;
    static constexpr float kRate = 20.0f;
    static constexpr float kJawSpeechRad = 0.095f; // ~5.4 deg assist (+ FAC_PedTalking ~6-8 deg -> natural ~10-12 deg max)
    static constexpr float kJawVocalRad  = 0.075f; // ~4.3 deg assist for d_tags grunts/shouts
    static constexpr float kUpperLipLift = 0.0014f; // +1.4 mm subtle upper-lip lift along Bip01 Head local +X (= model +Z UP)
    static int gLogLines = 8;      // [debug] lipsync_log: trace the first N lines (0 = off)
    static int gLogged = 0;
    static int gDebugKey = 0x76;   // [debug] lipsync_key: force a talk on the player (VK, 0 = off)
    static Env gDebugEnv;          // 3 s, 3 syllables per second

    template<class T> static inline T Rd(const void* p, size_t off)
    {
        return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
    }
    static uint32_t Hash32Upper(const char* s)
    {
        char buf[96];
        size_t i = 0;
        for (; s && s[i] && i + 1 < sizeof(buf); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            buf[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : static_cast<char>(c);
        }
        buf[i] = '\0';
        return Hash32(buf);
    }
    static void QMul(const float a[4], const float b[4], float out[4])
    {
        const float ax = a[0], ay = a[1], az = a[2], aw = a[3];
        const float bx = b[0], by = b[1], bz = b[2], bw = b[3];
        out[0] = aw * bx + ax * bw + ay * bz - az * by;
        out[1] = aw * by - ax * bz + ay * bw + az * bx;
        out[2] = aw * bz + ax * by - ay * bx + az * bw;
        out[3] = aw * bw - ax * bx - ay * by - az * bz;
        const float lenSq = out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3];
        if (lenSq > 1e-6f) {
            const float inv = 1.0f / sqrtf(lenSq);
            for (int i = 0; i < 4; ++i) out[i] *= inv;
        }
    }
    static void* CreatureOf(uint8_t* so)
    {
        if (!so || !gGetAnim) return nullptr;
        void* anim = gGetAnim(so);
        return anim ? Rd<void*>(anim, 0x98) : nullptr;
    }
    static void ClearJaw(void* creature)
    {
        if (!creature || gJawSlotCount.load(std::memory_order_acquire) == 0) return;
        AcquireSRWLockExclusive(&gJawLock);
        for (size_t i = 0; i < gJawCount; ++i) {
            if (gJawSlots[i].creature == creature) {
                gJawSlots[i] = gJawSlots[gJawCount - 1];
                gJawSlots[gJawCount - 1] = JawSlot{};
                --gJawCount;
                break;
            }
        }
        gJawSlotCount.store(gJawCount, std::memory_order_release);
        ReleaseSRWLockExclusive(&gJawLock);
    }
    static void PublishJaw(void* creature, float open, float maxAngle)
    {
        if (!creature) return;
        if (open <= 0.01f) { ClearJaw(creature); return; }
        const ULONGLONG now = GetTickCount64();
        AcquireSRWLockExclusive(&gJawLock);
        // prune expired slots (e.g. despawned actors)
        for (size_t i = 0; i < gJawCount;) {
            if (now - gJawSlots[i].updatedTick > 500) {
                gJawSlots[i] = gJawSlots[gJawCount - 1];
                gJawSlots[gJawCount - 1] = JawSlot{};
                --gJawCount;
            } else {
                ++i;
            }
        }
        size_t hit = gJawCount;
        for (size_t i = 0; i < gJawCount; ++i) {
            if (gJawSlots[i].creature == creature) { hit = i; break; }
        }
        if (hit < gJawCount) {
            gJawSlots[hit].open = open;
            gJawSlots[hit].maxAngle = maxAngle;
            gJawSlots[hit].updatedTick = now;
        } else if (gJawCount < kMaxJawSlots) {
            gJawSlots[gJawCount++] = JawSlot{ creature, open, maxAngle, now };
        } else {
            size_t oldest = 0;
            for (size_t i = 1; i < kMaxJawSlots; ++i)
                if (gJawSlots[i].updatedTick < gJawSlots[oldest].updatedTick) oldest = i;
            gJawSlots[oldest] = JawSlot{ creature, open, maxAngle, now };
        }
        gJawSlotCount.store(gJawCount, std::memory_order_release);
        ReleaseSRWLockExclusive(&gJawLock);
    }
    static FaceRigCache LookupFaceBones(void* rig)
    {
        AcquireSRWLockShared(&gRigCacheLock);
        for (size_t i = 0; i < kRigCacheSize; ++i) {
            if (gRigCache[i].rig == rig) {
                const FaceRigCache hit = gRigCache[i];
                ReleaseSRWLockShared(&gRigCacheLock);
                return hit;
            }
        }
        ReleaseSRWLockShared(&gRigCacheLock);

        // Verified against PrimaryBasicMale (specs/dumps/character/rig_PrimaryBasicMale.txt):
        // mBoneNameGuids stores qStringHashUpper32 (Hash32Upper), NOT lowercase Hash32:
        //   FACE_INGAME_JAW         = 0xE37B11AE (bone 63)
        //   FACE_INGAME_L_UPPER_LIP = 0xFA57E4BC (bone 67)
        //   FACE_INGAME_R_UPPER_LIP = 0x979A639E (bone 64)
        //   FACE_INGAME_L_LOWER_LIP = 0x89C522C6 (bone 77)
        //   FACE_INGAME_R_LOWER_LIP = 0xE408A5E4 (bone 76)
        static const uint32_t kHashJaw       = Hash32Upper("FACE_INGAME_JAW");
        static const uint32_t kHashLUpperLip = Hash32Upper("FACE_INGAME_L_UPPER_LIP");
        static const uint32_t kHashRUpperLip = Hash32Upper("FACE_INGAME_R_UPPER_LIP");
        static const uint32_t kHashLLowerLip = Hash32Upper("FACE_INGAME_L_LOWER_LIP");
        static const uint32_t kHashRLowerLip = Hash32Upper("FACE_INGAME_R_LOWER_LIP");

        FaceRigCache entry{};
        entry.rig       = rig;
        entry.jaw       = gBoneIndex(rig, kHashJaw);
        entry.lUpperLip = gBoneIndex(rig, kHashLUpperLip);
        entry.rUpperLip = gBoneIndex(rig, kHashRUpperLip);
        entry.lLowerLip = gBoneIndex(rig, kHashLLowerLip);
        entry.rLowerLip = gBoneIndex(rig, kHashRLowerLip);

        AcquireSRWLockExclusive(&gRigCacheLock);
        for (size_t i = 0; i < kRigCacheSize; ++i) {
            if (gRigCache[i].rig == rig) {
                ReleaseSRWLockExclusive(&gRigCacheLock);
                return gRigCache[i];
            }
        }
        gRigCache[gRigCacheNext] = entry;
        gRigCacheNext = (gRigCacheNext + 1) % kRigCacheSize;
        ReleaseSRWLockExclusive(&gRigCacheLock);
        return entry;
    }

    void LipsyncApplyPose(void* creature)
    {
        if (!creature || !gBoneIndex || !gGetLocal || !gSetLocal) return;
        if (gJawSlotCount.load(std::memory_order_acquire) == 0) return;

        JawSlot slot{};
        bool found = false;
        AcquireSRWLockShared(&gJawLock);
        for (size_t i = 0; i < gJawCount; ++i) {
            if (gJawSlots[i].creature == creature) {
                slot = gJawSlots[i];
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&gJawLock);
        if (!found || slot.open <= 0.01f) return;
        if (GetTickCount64() - slot.updatedTick > 500) return;

        // Validate Creature / Skeleton / hkaPose pointers (matches ExpandedMovesetsApplyPose)
        if (!Rd<void*>(creature, 0x1E8)) return;
        void* rig = Rd<void*>(creature, 0x1E0);
        uint8_t* pose = static_cast<uint8_t*>(creature) + 0xF0;
        if (!rig || !Rd<void*>(pose, 0xF8)) return;

        const FaceRigCache bones = LookupFaceBones(rig);
        if (bones.jaw >= 0) {
            if (const Qs* cur = gGetLocal(pose, bones.jaw)) {
                Qs dst = *cur;
                const float theta = slot.open * slot.maxAngle;
                const float half = -0.5f * theta;
                const float qOpen[4] = { 0.0f, 0.0f, sinf(half), cosf(half) };
                QMul(cur->q, qOpen, dst.q);
                gSetLocal(pose, bones.jaw, &dst);
            }
        }
        const float lift = kUpperLipLift * slot.open;
        for (int lipIdx : { bones.lUpperLip, bones.rUpperLip }) {
            if (lipIdx < 0) continue;
            if (const Qs* cur = gGetLocal(pose, lipIdx)) {
                Qs dst = *cur;
                dst.t[0] += lift; // Bip01 Head local +X = model +Z (UP)
                gSetLocal(pose, lipIdx, &dst);
            }
        }
    }

    static uint32_t Fnv1Lower(const char* s)
    {
        uint32_t h = 2166136261u;
        for (; *s; ++s) {
            char c = *s;
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            h = (h * 16777619u) ^ static_cast<uint8_t>(c);
        }
        return h;
    }
    static uint32_t WwiseId(const std::string& s)
    {
        if (!s.empty() && s[0] == '#') return static_cast<uint32_t>(strtoul(s.c_str() + 1, nullptr, 16));
        return Fnv1Lower(s.c_str());
    }
    static uint32_t HashUpper(const std::string& s)
    {
        std::string u = s;
        for (auto& c : u)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return Hash32(u.c_str());
    }
    static std::string Trim(const std::string& s)
    {
        size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }
    static bool ParseEnv(const std::string& v, Env& e)
    {
        size_t c = v.find(',');
        if (c == std::string::npos) return false;
        e.ms = static_cast<uint32_t>(strtoul(v.c_str(), nullptr, 10));
        std::string hx = Trim(v.substr(c + 1));
        if (hx.size() % 2) return false;
        e.v.clear();
        for (size_t i = 0; i + 1 < hx.size(); i += 2) e.v.push_back(static_cast<uint8_t>(strtoul(hx.substr(i, 2).c_str(), nullptr, 16)));
        return e.ms > 0 && !e.v.empty();
    }

    // ---- engine reads (guarded: the entity behind an AudioEvent is not always an actor) --------
    static bool SafeRead64(const void* p, uint64_t& out)
    {
        __try {
            out = *reinterpret_cast<const volatile uint64_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    static bool SafeRead32(const void* p, uint32_t& out)
    {
        __try {
            out = *reinterpret_cast<const volatile uint32_t*>(p);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    // AudioEntity* -> speaker SimObject when it is an ActorAudioComponent with voice `tag`
    static uint8_t* Speaker(uint8_t* entity, uint32_t tag)
    {
        if (!entity) return nullptr;
        uint8_t* actor = entity - kActorEntity;
        uint64_t prof = 0, so = 0;
        uint32_t t = 0;
        if (!SafeRead64(actor + kActorProfile, prof) || prof < 0x10000) return nullptr;
        if (!SafeRead32(reinterpret_cast<uint8_t*>(prof) + kProfileTag, t) || t != tag) return nullptr;
        if (!SafeRead64(actor + kCompOwner, so) || so < 0x10000) return nullptr;
        return reinterpret_cast<uint8_t*>(so);
    }
    // the DialogueAnimationComponent of a SimObject (same dispatch as the engine's callers)
    static uint8_t* DialogueComp(uint8_t* so)
    {
        uint32_t type = *reinterpret_cast<uint32_t*>(Base() + kDacTypeUid);
        if (!so || !type) return nullptr;
        uint16_t f = *reinterpret_cast<uint16_t*>(so + 0x4C);
        if (f & 0x4000) return *reinterpret_cast<uint8_t**>(*reinterpret_cast<uint8_t**>(so + 0x68) + 0x290);
        if ((f & 0x8000) || (f & 0x2000) || (f & 0x1000)) return gCompA(so, type);
        return gCompB(so, type);
    }
    // clip in the animation database with its resource loaded (the engine's own start test)
    static bool Resident(uint32_t uid)
    {
        uint8_t* db = *reinterpret_cast<uint8_t**>(Base() + kAnimDatabase);
        if (!db) return false;
        uint8_t* node = gFind(db + 0x58, uid);
        if (!node || node == reinterpret_cast<uint8_t*>(0x28)) return false;
        uint8_t* res = *reinterpret_cast<uint8_t**>(node - 0x28 + 0x68);
        return res && *reinterpret_cast<void**>(res + 0x60);
    }

    static void Begin(uint8_t* so, const Voice& v, const Env* e, bool exact, bool isDtags = false)
    {
        std::vector<void*> staleCreatures;
        AcquireSRWLockExclusive(&gLock);
        // prune stale entries (despawned speakers)
        ULONGLONG now = GetTickCount64();
        for (auto it = gTalk.begin(); it != gTalk.end();) {
            if (now - it->second.t0 > 15000) {
                if (it->second.creature) staleCreatures.push_back(it->second.creature);
                it = gTalk.erase(it);
            } else {
                ++it;
            }
        }
        Talk& t = gTalk[so];
        if (exact && !t.releasing && t.env && !t.started && now - t.t0 < 500) {
            t.env = e; // marker refinement of a line that has not started its clip yet
        } else if (exact && !t.releasing && t.started && now - t.t0 < 500) {
            t.env = e; // already flapping: switch envelope, keep the clip
        } else {
            const float carryOpen = t.smoothOpen;
            void* carryCreature = t.creature;
            t = Talk{};
            t.env = e;
            t.voice = &v;
            t.t0 = now;
            t.isDtags = isDtags || (e && e->isVocal);
            t.smoothOpen = carryOpen;
            t.creature = carryCreature;
            if (gLogged < gLogLines) t.logId = ++gLogged;
        }
        gTalkCount = gTalk.size();
        ReleaseSRWLockExclusive(&gLock);
        for (void* c : staleCreatures) ClearJaw(c);
    }

    void BeginIncheonLipSync(void* actor, uint32_t event)
    {
        if (!actor || !gUpdate) return;
        for (const auto& voice : gVoices) {
            if (!voice.direct || voice.mod != "incheon") continue;
            const auto envelope = voice.events.find(event);
            if (envelope != voice.events.end()) Begin(static_cast<uint8_t*>(actor), voice, &envelope->second, false);
        }
    }

    void StopIncheonLipSync(void* actor)
    {
        if (!actor || !gUpdate) return;
        auto* speaker = static_cast<uint8_t*>(actor);
        uint32_t clip = 0;
        void* creature = nullptr;
        AcquireSRWLockExclusive(&gLock);
        const auto active = gTalk.find(speaker);
        if (active != gTalk.end() && active->second.voice->direct) {
            clip = active->second.clip;
            creature = active->second.creature;
            gTalk.erase(active);
            gTalkCount = gTalk.size();
        }
        ReleaseSRWLockExclusive(&gLock);
        if (creature) ClearJaw(creature);
        if (clip) {
            auto* comp = DialogueComp(speaker);
            if (comp && *reinterpret_cast<uint32_t*>(comp + kDacUid) == clip) gStop(comp);
        }
    }

    static bool LipsyncVoiceAllowed(const Voice& v)
    {
        if (v.mod == "playable_jason")
            return IsJasonVoiceEnabled() && IsJasonLipsyncEnabled() && !IncheonSessionActive();
        return true;
    }

    // ---- hooks ---------------------------------------------------------------------------------
    static uint32_t __fastcall HookPost(uint8_t* ev)
    {
        uint32_t r = gPost(ev);
        if (!r || !ev) return r;
        uint32_t id = *reinterpret_cast<uint32_t*>(ev + kEvId);
        for (auto& v : gVoices) {
            if (v.direct || !LipsyncVoiceAllowed(v)) continue;
            const Env* e = nullptr;
            bool isDtags = false;
            auto it = v.events.find(id);
            if (it != v.events.end()) {
                e = &it->second;
                isDtags = e->isVocal;
            } else if (id == kDTags && v.dtags && !v.dtagsEnv.v.empty()) {
                e = &v.dtagsEnv;
                isDtags = true;
            }
            if (!e) continue;
            uint8_t* so = Speaker(*reinterpret_cast<uint8_t**>(ev + kEvEntity), v.tag);
            if (!so) continue;
            Begin(so, v, e, false, isDtags);
            static bool once = false;
            if (!once) {
                once = true;
                Log("lipsync: [%s] first line on speaker %p (event %08X, %u ms), dialogue component %p", v.mod.c_str(), so, id, e->ms, DialogueComp(so));
            }
            break;
        }
        return r;
    }

    // Wwise callback (audio thread): (AkCallbackType, AkCallbackInfo*); info[0] = cookie
    // (AudioEvent*), marker info: [3] identifier/position, [4] const char* label
    static void __fastcall HookMarker(uint64_t type, uint64_t* info)
    {
        gMarker(type, info);
        if (!(type & 4) || (type & 1) || !info) return;
        const char* label = reinterpret_cast<const char*>(info[4]);
        if (!label || _strnicmp(label, "SDMOD:", 6) != 0) return;
        uint8_t* ev = reinterpret_cast<uint8_t*>(info[0]);
        if (!ev) return;
        uint32_t h = HashUpper(label);
        for (auto& v : gVoices) {
            if (!LipsyncVoiceAllowed(v)) continue;
            auto it = v.lines.find(h);
            if (it == v.lines.end()) continue;
            uint8_t* so = Speaker(*reinterpret_cast<uint8_t**>(ev + kEvEntity), v.tag);
            if (so) Begin(so, v, &it->second, true);
            break;
        }
    }

    static float Sample(const Env& e, float t)
    {
        float x = t * kRate;
        if (x <= 0.0f) return e.v.front() / 255.0f;
        size_t i = static_cast<size_t>(x);
        if (i + 1 >= e.v.size()) return i < e.v.size() ? e.v[i] / 255.0f : 0.0f;
        float f = x - static_cast<float>(i);
        return (e.v[i] * (1.0f - f) + e.v[i + 1] * f) / 255.0f;
    }

    using SetTime_t = void(__fastcall*)(void*, float);
    static constexpr uint32_t kNodeSetTime = 0x120; // AnimationNode vtable slot 36 (0x3AF170): time -> +0x118
    static constexpr uint32_t kNodeTime = 0x118, kNodeSpeed = 0x128; // +0x128 = 0.01 after PlayAnim (slot 37)

    static void __fastcall HookUpdate(uint8_t* comp, float dt)
    {
        uint8_t* so = comp ? *reinterpret_cast<uint8_t**>(comp + kCompOwner) : nullptr;
        // debug key: make the player talk (tests the start path on a stock character)
        if (gDebugKey && so && so == *reinterpret_cast<uint8_t**>(Base() + kLocalPlayer) && !gVoices.empty()) {
            static bool was = false;
            bool down = (GetAsyncKeyState(gDebugKey) & 0x8000) != 0;
            if (down && !was) {
                Log("lipsync: debug key: player %p talks %u ms (dialogue component %p, flags %02X)", so, gDebugEnv.ms, comp, comp[kDacFlags]);
                Begin(so, gVoices[0], &gDebugEnv, false);
            }
            was = down;
        }
        Talk t;
        bool have = false;
        if (so && gTalkCount.load(std::memory_order_relaxed)) {
            AcquireSRWLockShared(&gLock);
            auto it = gTalk.find(so);
            if (it != gTalk.end()) { t = it->second; have = true; }
            ReleaseSRWLockShared(&gLock);
        }
        if (have && !t.started && !t.releasing) {
            if (t.voice && !LipsyncVoiceAllowed(*t.voice)) {
                void* oldCreature = t.creature;
                AcquireSRWLockExclusive(&gLock);
                auto it = gTalk.find(so);
                if (it != gTalk.end() && it->second.t0 == t.t0) gTalk.erase(it);
                gTalkCount = gTalk.size();
                ReleaseSRWLockExclusive(&gLock);
                if (oldCreature) ClearJaw(oldCreature);
                have = false;
            }
        }
        if (have && !t.started && !t.releasing) {
            float len = t.env->ms / 1000.0f;
            uint8_t flags = comp[kDacFlags];
            if (!(flags & 1) && t.logId && GetTickCount64() - t.t0 < 40)
                Log("lipsync: line %d: dialogue component %p busy (flags %02X, uid %08X): waiting", t.logId, comp, flags, *reinterpret_cast<uint32_t*>(comp + kDacUid));
            if (flags & 1) {
                // pick the shortest resident talking clip that covers the line (else the longest)
                const Clip* pick = nullptr;
                for (auto& c : t.voice->clips) {
                    if (!Resident(c.uid)) continue;
                    pick = &c;
                    if (c.dur >= len) break;
                }
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    std::string s;
                    for (auto& c : t.voice->clips) s += c.name + (Resident(c.uid) ? "=resident " : "=absent ");
                    Log("lipsync: talking clips %s", s.c_str());
                }
                if (pick) {
                    // the engine's own start sequence (Update 0x5AF3CE..0x5AF406)
                    *reinterpret_cast<uint32_t*>(comp + kDacUid) = pick->uid;
                    *reinterpret_cast<float*>(comp + kDacTime) = 0.0f;
                    *reinterpret_cast<float*>(comp + kDacT98) = 0.0f;
                    comp[kDacB54] = 0;
                    *reinterpret_cast<uint32_t*>(comp + kDacPending) = 0;
                    *reinterpret_cast<float*>(comp + kDacLen) = len;
                    comp[kDacFlags] = static_cast<uint8_t>((flags & 0xFE) | 4);
                    gPlay(comp, 0);
                    t.started = true;
                    t.clip = pick->uid;
                    t.clipDur = pick->dur;
                    if (t.logId)
                        Log("lipsync: line %d: start %s on %p (line %u ms): anim node %p, blend node %p, flags %02X", t.logId, pick->name.c_str(), comp, t.env->ms,
                            *reinterpret_cast<void**>(comp + kDacAnimNode), *reinterpret_cast<void**>(comp + kDacBlend), comp[kDacFlags]);
                    if (!*reinterpret_cast<void**>(comp + kDacAnimNode)) {
                        static bool warned = false;
                        if (!warned) { warned = true; Log("lipsync: PlayAnim made no animation node (character without a pose tree?)"); }
                    }
                }
            }
            void* droppedCreature = nullptr;
            AcquireSRWLockExclusive(&gLock);
            auto it = gTalk.find(so);
            if (it != gTalk.end() && it->second.t0 == t.t0) {
                if (t.started) { it->second.started = true; it->second.clip = t.clip; it->second.clipDur = t.clipDur; }
                else if (GetTickCount64() - t.t0 > 500) { // busy with a stock clip / no clip
                    if (t.logId) Log("lipsync: line %d: dropped (component never idle, flags %02X)", t.logId, comp[kDacFlags]);
                    droppedCreature = it->second.creature;
                    gTalk.erase(it);
                }
            }
            gTalkCount = gTalk.size();
            ReleaseSRWLockExclusive(&gLock);
            if (droppedCreature) ClearJaw(droppedCreature);
        }
        gUpdate(comp, dt);
        if (!have) return;
        const float clampedDt = std::clamp(dt, 0.001f, 0.05f);
        // Smooth jaw release after line ends (BlendAddNode already stopped so component is idle)
        if (t.releasing) {
            void* curCreature = CreatureOf(so);
            if (t.creature && curCreature != t.creature) ClearJaw(t.creature);
            t.creature = curCreature;
            const bool allowed = !t.voice || LipsyncVoiceAllowed(*t.voice);
            t.smoothOpen *= expf(-14.0f * clampedDt);
            if (!allowed || !t.creature || t.smoothOpen <= 0.01f) {
                if (t.creature) ClearJaw(t.creature);
                AcquireSRWLockExclusive(&gLock);
                auto jt = gTalk.find(so);
                if (jt != gTalk.end() && jt->second.t0 == t.t0) gTalk.erase(jt);
                gTalkCount = gTalk.size();
                ReleaseSRWLockExclusive(&gLock);
            } else {
                PublishJaw(t.creature, t.smoothOpen, t.isDtags ? kJawVocalRad : kJawSpeechRad);
                AcquireSRWLockExclusive(&gLock);
                auto jt = gTalk.find(so);
                if (jt != gTalk.end() && jt->second.t0 == t.t0) {
                    jt->second.smoothOpen = t.smoothOpen;
                    jt->second.creature = t.creature;
                }
                ReleaseSRWLockExclusive(&gLock);
            }
            return;
        }
        if (!t.started) return;
        AcquireSRWLockShared(&gLock);
        auto it = gTalk.find(so);
        if (it != gTalk.end()) t = it->second; // envelope may have been refined by a marker
        ReleaseSRWLockShared(&gLock);
        float el = (GetTickCount64() - t.t0) / 1000.0f;
        bool ours = *reinterpret_cast<uint32_t*>(comp + kDacUid) == t.clip;
        bool allowed = !t.voice || LipsyncVoiceAllowed(*t.voice);
        bool done = el >= t.env->ms / 1000.0f || !allowed;
        uint8_t* node = *reinterpret_cast<uint8_t**>(comp + kDacAnimNode);
        uint8_t* blend = *reinterpret_cast<uint8_t**>(comp + kDacBlend);
        float rawEnv = 0.0f;
        float w = 0.0f;
        if (ours && !done && node && blend) {
            // clip time: PlayAnim sets the node speed to 0.01 (slot 37) because the engine drives
            // the time itself from the speech source position (0x5B00E0 -> slot 36) - which it
            // cannot do for our lines. Natural speed, held on the last frame past the clip end.
            float ct = el;
            if (t.clipDur > 0.1f && ct > t.clipDur - 0.04f)
                ct = t.voice->direct ? fmodf(ct, t.clipDur - 0.04f) : t.clipDur - 0.04f;
            reinterpret_cast<SetTime_t>((*reinterpret_cast<void***>(node))[kNodeSetTime / 8])(node, ct);
            rawEnv = Sample(*t.env, el + 0.04f); // 40 ms lead: jaw opens before the sound
            const float scaled = rawEnv * t.voice->gain;
            w = std::clamp(scaled, 0.0f, 1.0f);
            blend[kBlendFadeIn] = 1;
            *reinterpret_cast<float*>(blend + kBlendRate) = 0.0f;
            *reinterpret_cast<float*>(blend + kBlendWeight) = w;
            // Direct jaw/lip pose assist: linear clamped envelope with fast attack (~40 ms) / smooth release (~70 ms)
            // Quiet syllables stay subtle while loud vowels open cleanly without stacking excessive jaw drop on FAC_PedTalking.
            const float jawTarget = std::clamp(scaled, 0.0f, 1.0f);
            const float rate = (jawTarget > t.smoothOpen) ? 25.0f : 14.0f;
            t.smoothOpen += (jawTarget - t.smoothOpen) * (1.0f - expf(-rate * clampedDt));
            void* curCreature = CreatureOf(so);
            if (t.creature && curCreature != t.creature) ClearJaw(t.creature);
            t.creature = curCreature;
            PublishJaw(t.creature, t.smoothOpen, t.isDtags ? kJawVocalRad : kJawSpeechRad);
            AcquireSRWLockExclusive(&gLock);
            auto jt = gTalk.find(so);
            if (jt != gTalk.end() && jt->second.t0 == t.t0) {
                jt->second.smoothOpen = t.smoothOpen;
                jt->second.creature = t.creature;
            }
            ReleaseSRWLockExclusive(&gLock);
        }
        if (t.logId && (el >= t.nextLog || done || !ours)) {
            if (!ours) Log("lipsync: line %d: %p now plays uid %08X (not ours): released", t.logId, comp, *reinterpret_cast<uint32_t*>(comp + kDacUid));
            else if (done) Log("lipsync: line %d: stop at %.2f s", t.logId, el);
            else Log("lipsync: line %d: t %.2f env %.2f weight %.2f jaw %.2f | node %p time %.3f speed %.3f | blend %p weight %.2f rate %.2f flags %02X",
                     t.logId, el, rawEnv, w, t.smoothOpen, node, node ? *reinterpret_cast<float*>(node + kNodeTime) : -1.0f,
                     node ? *reinterpret_cast<float*>(node + kNodeSpeed) : -1.0f, blend, blend ? *reinterpret_cast<float*>(blend + kBlendWeight) : -1.0f,
                     blend ? *reinterpret_cast<float*>(blend + kBlendRate) : -1.0f, comp[kDacFlags]);
            AcquireSRWLockExclusive(&gLock);
            auto jt = gTalk.find(so);
            if (jt != gTalk.end() && jt->second.t0 == t.t0) jt->second.nextLog = el + 0.1f;
            ReleaseSRWLockExclusive(&gLock);
        }
        if (ours && done) gStop(comp); // engine stop: BlendAddNode fades out over 0.1 s, component idle again
        if (!ours || done) {
            const bool smoothRelease = ours && done && allowed && t.creature && t.smoothOpen > 0.01f;
            if (!smoothRelease && t.creature) ClearJaw(t.creature);
            AcquireSRWLockExclusive(&gLock);
            auto jt = gTalk.find(so);
            if (jt != gTalk.end() && jt->second.t0 == t.t0) {
                if (smoothRelease) {
                    jt->second.releasing = true;
                    jt->second.clip = 0;
                    jt->second.smoothOpen = t.smoothOpen;
                    jt->second.creature = t.creature;
                } else {
                    gTalk.erase(jt);
                }
            }
            gTalkCount = gTalk.size();
            ReleaseSRWLockExclusive(&gLock);
        }
    }

    static bool IsVocalEventName(const std::string& name)
    {
        std::string lo = name;
        for (auto& c : lo)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (lo.find("apology") != std::string::npos) return false;
        static constexpr const char* kVocalKeys[] = {
            "_mis_", "die", "injr", "death", "hit", "scream", "exert",
            "grapple", "heavy", "charge", "fall", "strangle", "cough", "winded"
        };
        for (const char* key : kVocalKeys) {
            if (lo.find(key) != std::string::npos) return true;
        }
        return false;
    }

    // ---- config / install ------------------------------------------------------------------------
    static bool ReadMod(const Mod& m, Voice& v)
    {
        char full[MAX_PATH];
        GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
        static char sec[131072];
        DWORD n = GetPrivateProfileSectionA("lipsync", sec, sizeof(sec), full);
        if (!n) return false;
        if (n >= sizeof(sec) - 2) Log("lipsync: [%s] [lipsync] section truncated at %u bytes", m.id.c_str(), n);
        v.mod = m.id;
        std::vector<std::pair<std::string, Env>> evs;
        for (const char* p = sec; *p; p += strlen(p) + 1) {
            std::string line = p;
            if (line.empty() || line[0] == ';') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = Trim(line.substr(0, eq)), val = Trim(line.substr(eq + 1));
            if (k == "voice") v.tag = WwiseId(val);
            else if (k == "direct") v.direct = atoi(val.c_str()) != 0;
            else if (k == "gain") v.gain = static_cast<float>(atof(val.c_str()));
            else if (k == "dtags") v.dtags = atoi(val.c_str()) != 0;
            else if (k == "clips") {
                size_t i = 0;
                while (i < val.size()) {
                    size_t j = val.find(',', i);
                    std::string c = Trim(val.substr(i, j == std::string::npos ? std::string::npos : j - i));
                    size_t col = c.find(':');
                    if (!c.empty()) v.clips.push_back({ c.substr(0, col), HashUpper(c.substr(0, col)), col == std::string::npos ? 0.0f : static_cast<float>(atof(c.c_str() + col + 1)) });
                    if (j == std::string::npos) break;
                    i = j + 1;
                }
            } else if (k.rfind("ev.", 0) == 0) {
                Env e;
                std::string evName = k.substr(3);
                if (ParseEnv(val, e)) {
                    e.isVocal = IsVocalEventName(evName);
                    v.events[WwiseId(evName)] = e;
                    evs.emplace_back(std::move(evName), std::move(e));
                }
            } else if (k.rfind("line.", 0) == 0) {
                Env e;
                if (ParseEnv(val, e)) v.lines[HashUpper("SDMOD:" + k.substr(5))] = e;
            }
        }
        // d_tags: mean of the grunt / hit / scream / death events (no fixed line is known at post time)
        if (v.dtags) {
            std::vector<const Env*> g;
            for (auto& e : evs)
                if (IsVocalEventName(e.first)) g.push_back(&e.second);
            if (!g.empty()) {
                Env& d = v.dtagsEnv;
                d.isVocal = true;
                for (auto* e : g) { d.ms = e->ms > d.ms ? e->ms : d.ms; if (e->v.size() > d.v.size()) d.v.resize(e->v.size(), 0); }
                std::vector<float> acc(d.v.size(), 0.0f);
                for (auto* e : g) for (size_t i = 0; i < e->v.size(); ++i) acc[i] += e->v[i];
                for (size_t i = 0; i < acc.size(); ++i) d.v[i] = static_cast<uint8_t>(acc[i] / g.size());
            }
        }
        for (size_t i = 1; i < v.clips.size(); ++i) // ascending duration
            for (size_t j = i; j > 0 && v.clips[j].dur < v.clips[j - 1].dur; --j) std::swap(v.clips[j], v.clips[j - 1]);
        Log("lipsync: [%s] voice %08X, %zu event / %zu line envelopes, %zu clips, gain %.2f, d_tags %s (%u ms)", m.id.c_str(), v.tag, v.events.size(), v.lines.size(), v.clips.size(), v.gain, v.dtags ? "on" : "off", v.dtagsEnv.ms);
        return (v.tag || v.direct) && !v.clips.empty() && !v.events.empty();
    }

    static bool Hook(const Func& f, void* detour, void** orig)
    {
        void* p = Resolve(f);
        if (!p) return false;
        if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
            Log("lipsync: hook FAILED: %s", f.name);
            return false;
        }
        Log("lipsync: hooked %s at +%llX", f.name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - Base()));
        return true;
    }

    void InstallLipsync(const std::vector<Mod>& mods)
    {
        char ini[MAX_PATH];
        GetFullPathNameA("sdmod\\sdmod.ini", MAX_PATH, ini, nullptr);
        if (!GetPrivateProfileIntA("debug", "lipsync", 1, ini)) { Log("lipsync: off ([debug] lipsync=0)"); return; }
        gLogLines = GetPrivateProfileIntA("debug", "lipsync_log", 8, ini);
        gDebugKey = GetPrivateProfileIntA("debug", "lipsync_key", 0x76, ini); // F7
        gDebugEnv.ms = 3000;
        for (int i = 0; i < 60; ++i) { // 3 open-close cycles per second
            float x = 0.5f - 0.5f * cosf(i / 20.0f * 3.0f * 6.2831853f);
            gDebugEnv.v.push_back(static_cast<uint8_t>(x * 255.0f));
        }
        gVoices.reserve(mods.size()); // Talk keeps Voice* (no reallocation after this)
        for (auto& m : mods) {
            Voice v;
            if (ReadMod(m, v)) gVoices.push_back(std::move(v));
        }
        if (gVoices.empty()) return;
        gPlay = reinterpret_cast<Play_t>(Resolve(kDacPlay));
        gStop = reinterpret_cast<Stop_t>(Resolve(kDacStop));
        gFind = reinterpret_cast<Find_t>(Resolve(kTreeFind));
        gCompA = reinterpret_cast<GetComp_t>(Resolve(kGetCompA));
        gCompB = reinterpret_cast<GetComp_t>(Resolve(kGetCompB));
        gGetAnim = reinterpret_cast<GetAnim_t>(Resolve(kGetAnimComp));
        gBoneIndex = reinterpret_cast<BoneIndex_t>(Resolve(kBoneIndex));
        gGetLocal = reinterpret_cast<GetLocal_t>(Resolve(kGetLocal));
        gSetLocal = reinterpret_cast<SetLocal_t>(Resolve(kSetLocal));
        if (!gPlay || !gStop || !gFind || !gCompA || !gCompB) { Log("lipsync: engine functions missing on this build: off"); return; }
        if (!Hook(kDacUpdate, reinterpret_cast<void*>(&HookUpdate), reinterpret_cast<void**>(&gUpdate))) return;
        if (!Hook(kEventPost, reinterpret_cast<void*>(&HookPost), reinterpret_cast<void**>(&gPost))) return;
        Hook(kMarkerCb, reinterpret_cast<void*>(&HookMarker), reinterpret_cast<void**>(&gMarker)); // optional
        if (gGetAnim && gBoneIndex && gGetLocal && gSetLocal)
            Log("lipsync: direct face_ingame_jaw + upper-lip pose assist ready");
    }
}
