#include "playervault.hh"
#include "incheon_gait.hh"
#include "engine.hh"
#include "incheon_render.hh"
#include "incheon_intro.hh"
#include "log.hh"
#include "npcspawn.hh"
#include "infantryai.hh"
#include "expanded_movesets.hh"
#include "lipsync.hh"
#include "../third_party/minhook/MinHook.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace sdmod
{
    uint32_t Hash32(const char* name);
    const uint8_t* IncheonStockAnimationBinding(uint32_t clip);

    namespace
    {
        constexpr Func kGetAnimComp{"SimObject::GetBaseAnimation", 0, 0x513DF0,
            "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24"};
        constexpr Func kBoneIndex{"Skeleton::GetBoneIndex", 0, 0x1B94E0,
            "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30"};
        constexpr Func kGetLocal{"SkeletalPose::GetQsTransformLS", 0, 0x1BBE70,
            "40 53 48 83 EC 20 48 8B 89 F8 00 00 00 48 63 DA"};
        constexpr Func kSetLocal{"SkeletalPose::SetQsTransformLS", 0, 0x1BDCF0,
            "85 D2 0F 88 60 03 00 00 4C 8B DC 4D 89 43 18 48"};
        constexpr Func kPoseDrivers{"Creature::ApplyPoseDrivers", 0, 0x3B88E0,
            "40 57 48 83 EC 20 80 3D 6E 57 01 02 00"};
        constexpr Func kBindGroup{"AnimationGroupHandle::Bind", 0, 0x3A2950,
            "40 53 48 83 EC 20 48 83 79 38 00 48 8B D9"};

        template<class T> T At(const void* object, size_t offset)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(object) + offset);
        }
        struct alignas(16) Qs { float t[4], q[4], s[4]; };
        using Q = std::array<float, 4>;
        using PosePass = void(__fastcall*)(void*);
        using BoneIndex = int(__fastcall*)(void*, uint32_t);
        using SampleTracks = void(__fastcall*)(const void*, float, int, Qs*, int, float*);
        static PosePass gPosePass;
        static BoneIndex gBoneIndex;
        static Qs*(__fastcall* gGetLocal)(void*, int);
        static void(__fastcall* gSetLocal)(void*, int, const Qs*);
        static void*(__fastcall* gGetAnim)(void*);
        static void(__fastcall* gBoneWorld)(void*, int, float*);

        constexpr const char* kLegBones[] = {
            "BIP01 L THIGH", "BIP01 R THIGH", "BIP01 L CALF", "BIP01 R CALF",
            "BIP01 L FOOT", "BIP01 R FOOT", "BIP01 L TOE0", "BIP01 R TOE0"
        };
        constexpr uint32_t kWalkClips[] = {
            0x537318F1, 0xAF572EAE, 0x64054CE2, 0x51E21DA8,
            0xC80E5AA3, 0xFB03B5FB, 0xCEE4E4B1, 0x05B686FD
        };
        constexpr size_t kFrames = 40;
        struct WalkFrame { float distance; std::array<Q, _countof(kLegBones)> legs; };
        struct WalkCycle { float stride; std::array<WalkFrame, kFrames + 1> frames; };
        static WalkCycle gCycles[_countof(kWalkClips)];
        static std::atomic<bool> gWalkReady{false};

        struct alignas(16) GroupHandle {
            void* link[4];
            uint32_t name, padding;
            void* safe[3];
            uint16_t priority, subPriority;
            uint32_t bound;
            void* reference;
        };
        static_assert(sizeof(GroupHandle) == 0x50);
        static GroupHandle gWalkGroups[2];

        struct SoldierWalk {
            void* creature;
            uint32_t uid;
            ULONGLONG updated;
            float position[2], direction, phase, weight;
        };
        static SoldierWalk gWalkers[64]{};
        static SRWLOCK gWalkLock = SRWLOCK_INIT;

        static Q LerpRotation(const Q& a, const Q& b, float amount)
        {
            float dot = 0.f;
            for (int i = 0; i < 4; ++i) dot += a[i] * b[i];
            const float sign = dot < 0.f ? -1.f : 1.f;
            Q q{};
            float length = 0.f;
            for (int i = 0; i < 4; ++i) {
                q[i] = a[i] + (sign * b[i] - a[i]) * amount;
                length += q[i] * q[i];
            }
            if (length < .01f) return a;
            const float inverse = 1.f / sqrtf(length);
            for (float& component : q) component *= inverse;
            return q;
        }

        static bool ReadWalk(uint32_t uid, const int* bones, WalkCycle& cycle)
        {
            const auto* binding = IncheonStockAnimationBinding(uid);
            if (!binding || At<uint8_t>(binding, 0x50) != 0) return false;
            const auto* animation = At<const uint8_t*>(binding, 0x18);
            if (!animation || At<uintptr_t>(animation, 0) != Base() + 0x1A47738) return false;
            const float duration = At<float>(animation, 0x14);
            const auto* reference = At<const uint8_t*>(animation, 0x20);
            const auto* map = At<const int16_t*>(binding, 0x20);
            const int count = At<int>(binding, 0x28);
            if (!reference || !map || count < 19 || count > 125 || duration <= 0.f) return false;
            const auto* root = At<const float(*)[4]>(reference, 0x48);
            const int samples = At<int>(reference, 0x50);
            if (!root || samples < 2 || samples > 300) return false;
            cycle.stride = std::hypot(root[samples - 1][0], root[samples - 1][1]);
            if (!(cycle.stride > 1.f && cycle.stride < 6.f)) return false;
            int16_t tracks[_countof(kLegBones)]{};
            for (size_t i = 0; i < _countof(tracks); ++i) {
                const auto* track = std::find(map, map + count, bones[i]);
                if (track == map + count) return false;
                tracks[i] = static_cast<int16_t>(track - map);
            }
            // The shipping locomotion clips omit the per-track seek table.
            // The engine uses its sequential sampler for those clips.
            const auto sample = reinterpret_cast<SampleTracks>(Base() + 0xB28650);
            const int prefix = *std::max_element(std::begin(tracks), std::end(tracks)) + 1;
            for (size_t i = 0; i <= kFrames; ++i) {
                alignas(16) Qs joints[125]{};
                const float fraction = static_cast<float>(i) / kFrames;
                sample(animation, duration * fraction, prefix, joints, 0, nullptr);
                const auto index = static_cast<int>(fraction * (samples - 1));
                const float t = fraction * (samples - 1) - index;
                const auto* a = root[index];
                const auto* b = root[(std::min)(index + 1, samples - 1)];
                cycle.frames[i].distance = ((a[0] + (b[0] - a[0]) * t) * root[samples - 1][0] +
                    (a[1] + (b[1] - a[1]) * t) * root[samples - 1][1]) / cycle.stride;
                if (i) cycle.frames[i].distance = (std::max)(cycle.frames[i].distance, cycle.frames[i - 1].distance);
                for (size_t joint = 0; joint < _countof(tracks); ++joint) {
                    const auto& q = joints[tracks[joint]].q;
                    const float norm = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
                    if (!(norm > .96f && norm < 1.04f)) return false;
                    std::copy_n(q, 4, cycle.frames[i].legs[joint].begin());
                }
            }
            return true;
        }

        struct Step { const WalkFrame* first; const WalkFrame* second; float blend; };

        static Step AtDistance(const WalkCycle& cycle, float phase)
        {
            const auto& frames = cycle.frames;
            const float distance = cycle.stride * phase;
            const auto* end = std::upper_bound(frames.data(), frames.data() + kFrames, distance,
                [](float x, const WalkFrame& frame) { return x < frame.distance; });
            const auto* start = end > frames.data() ? end - 1 : end;
            const float length = end->distance - start->distance;
            return {start, end, length > .001f ? std::clamp((distance - start->distance) / length, 0.f, 1.f) : 0.f};
        }

        static void ApplyWalkPose(void* creature, const InfantryWalkMotion& motion)
        {
            const auto now = GetTickCount64();
            AcquireSRWLockExclusive(&gWalkLock);
            auto* state = std::find_if(std::begin(gWalkers), std::end(gWalkers),
                [creature, &motion](const SoldierWalk& walk) { return walk.creature == creature && walk.uid == motion.uid; });
            if (state == std::end(gWalkers)) {
                state = std::min_element(std::begin(gWalkers), std::end(gWalkers),
                    [](const SoldierWalk& a, const SoldierWalk& b) { return a.updated < b.updated; });
                *state = {creature, motion.uid, now, {motion.position[0], motion.position[1]}, 0.f, 0.f, 0.f};
            }
            const float seconds = std::clamp((now - state->updated) * .001f, 0.f, .1f);
            const float x = motion.position[0] - state->position[0], y = motion.position[1] - state->position[1];
            const float distance = std::hypot(x, y);
            const bool stepped = motion.onRoute && distance > .0004f && distance < .45f;
            if (stepped) {
                const float direction = atan2f(x * motion.left[0] + y * motion.left[1],
                    x * motion.forward[0] + y * motion.forward[1]);
                constexpr float halfTurn = 3.14159265f;
                const float delta = remainderf(direction - state->direction, 2.f * halfTurn);
                state->direction += state->weight > .05f ? std::clamp(delta, -10.f * seconds, 10.f * seconds) : delta;
                state->weight = (std::min)(1.f, state->weight + seconds * 7.f);
            } else if (seconds >= .008f) {
                state->weight = (std::max)(0.f, state->weight - seconds * 6.f);
            }
            float sector = fmodf(state->direction * (4.f / 3.14159265f) + 8.f, 8.f);
            if (sector < 0.f) sector += 8.f;
            const unsigned first = static_cast<unsigned>(sector) & 7, second = (first + 1) & 7;
            const float blend = sector - floorf(sector);
            const float stride = gCycles[first].stride + (gCycles[second].stride - gCycles[first].stride) * blend;
            if (stepped) state->phase = fmodf(state->phase + distance / stride, 1.f);
            const float phase = state->phase, weight = state->weight;
            if (seconds || distance > .0004f) {
                state->position[0] = motion.position[0];
                state->position[1] = motion.position[1];
                state->updated = now;
            }
            ReleaseSRWLockExclusive(&gWalkLock);

            if (weight <= .001f || !At<void*>(creature, 0x1E8)) return;
            auto* rig = At<void*>(creature, 0x1E0);
            auto* pose = static_cast<uint8_t*>(creature) + 0xF0;
            if (!rig || !At<void*>(pose, 0xF8)) return;
            const Step a = AtDistance(gCycles[first], phase), b = AtDistance(gCycles[second], phase);
            for (size_t i = 0; i < _countof(kLegBones); ++i) {
                const int index = gBoneIndex(rig, Hash32(kLegBones[i]));
                const auto* source = index >= 0 ? gGetLocal(pose, index) : nullptr;
                if (!source) continue;
                Qs leg = *source;
                const Q current{leg.q[0], leg.q[1], leg.q[2], leg.q[3]};
                const auto q = LerpRotation(current, LerpRotation(
                    LerpRotation(a.first->legs[i], a.second->legs[i], a.blend),
                    LerpRotation(b.first->legs[i], b.second->legs[i], b.blend), blend), weight);
                std::copy(q.begin(), q.end(), leg.q);
                gSetLocal(pose, index, &leg);
            }
            static std::atomic<bool> measured{false};
            static std::atomic<void*> captureSubject{nullptr};
            if (phase > .2f && weight > .8f && !measured.exchange(true)) {
                Log("incheon: stock infantry gait applied to legs at traveled phase %.2f", phase);
                if (IncheonCaptureEnabled()) {
                    RequestIncheonSceneFrame("sdmod\\incheon-infantry-step-a.bmp");
                    captureSubject.store(creature);
                }
            }
            void* expected = creature;
            if (phase > .43f && weight > .8f && captureSubject.compare_exchange_strong(expected, nullptr))
                RequestIncheonSceneFrame("sdmod\\incheon-infantry-step-b.bmp");
        }

        static void SampleFootSlide(void* creature, const InfantryWalkMotion& motion)
        {
            if (!gBoneWorld || !motion.onRoute || !At<void*>(creature, 0x1E8)) return;
            auto* rig = At<void*>(creature, 0x1E0);
            if (!rig) return;
            struct Sample {
                uint32_t uid;
                ULONGLONG time;
                float root[2], feet[2][3];
            };
            static Sample previous[64]{};
            const auto now = GetTickCount64();
            AcquireSRWLockExclusive(&gWalkLock);
            auto& saved = previous[motion.uid % _countof(previous)];
            if (saved.uid == motion.uid && now - saved.time < 45) {
                ReleaseSRWLockExclusive(&gWalkLock);
                return;
            }
            const Sample before = saved;
            ReleaseSRWLockExclusive(&gWalkLock);

            Sample current{motion.uid, now, {motion.position[0], motion.position[1]}, {}};
            for (int side = 0; side < 2; ++side) {
                const int toe = gBoneIndex(rig, Hash32(kLegBones[6 + side]));
                if (toe < 0) return;
                alignas(16) float world[16]{};
                gBoneWorld(creature, toe, world);
                std::copy_n(world + 12, 3, current.feet[side]);
            }
            AcquireSRWLockExclusive(&gWalkLock);
            saved = current;
            ReleaseSRWLockExclusive(&gWalkLock);

            if (before.uid != current.uid || now - before.time > 105) return;
            const float root = std::hypot(current.root[0] - before.root[0], current.root[1] - before.root[1]);
            if (root < .015f || root > .3f) return;
            const int lower = current.feet[0][2] < current.feet[1][2] ? 0 : 1;
            const auto* toe = current.feet[lower];
            const auto* oldToe = before.feet[lower];
            if (toe[2] > current.feet[1 - lower][2] - .035f ||
                oldToe[2] > before.feet[1 - lower][2] - .035f || std::abs(toe[2] - oldToe[2]) > .028f)
                return;
            const float slide = std::hypot(toe[0] - oldToe[0], toe[1] - oldToe[1]);
            Log("incheon: infantry foot sample root-mm=%d slide-mm=%d",
                static_cast<int>(root * 1000.f), static_cast<int>(slide * 1000.f));
        }

        static void __fastcall HookWalkPose(void* creature)
        {
            gPosePass(creature);
            InfantryAIApplyPose(creature);
            PlayerVaultApplyPose(creature);
            if (gWalkReady.load(std::memory_order_acquire)) {
                InfantryWalkMotion iaMotion{};
                if (InfantryAIWalkMotion(creature, iaMotion)) {
                    if (!iaMotion.nativeRoute) ApplyWalkPose(creature, iaMotion);
                } else if (IncheonWeatherEnabled() && !IncheonIntroActive()) {
                    InfantryWalkMotion motion{};
                    if (IncheonInfantryWalkMotion(creature, motion)) {
                        if (!motion.nativeRoute) ApplyWalkPose(creature, motion);
                        if (IncheonInfantryCompareMode()) SampleFootSlide(creature, motion);
                    }
                }
            }
            ExpandedMovesetsApplyPose(creature);
            LipsyncApplyPose(creature);
        }
    }

    void InstallIncheonWalkPose()
    {
        gGetAnim = reinterpret_cast<decltype(gGetAnim)>(Resolve(kGetAnimComp));
        if (IncheonInfantryCompareMode()) {
            static constexpr Func kBoneWorld{"Creature::GetBoneWorld", 0, 0x3A94E0, "48 81 C1 F0 00 00 00 E9"};
            gBoneWorld = reinterpret_cast<decltype(gBoneWorld)>(Resolve(kBoneWorld));
        }
        gBoneIndex = reinterpret_cast<BoneIndex>(Resolve(kBoneIndex));
        gGetLocal = reinterpret_cast<decltype(gGetLocal)>(Resolve(kGetLocal));
        gSetLocal = reinterpret_cast<decltype(gSetLocal)>(Resolve(kSetLocal));
        if (!gGetAnim || !gBoneIndex || !gGetLocal || !gSetLocal) return;
        if (auto* address = Resolve(kPoseDrivers)) {
            if (MH_CreateHook(address, reinterpret_cast<void*>(&HookWalkPose),
                reinterpret_cast<void**>(&gPosePass)) == MH_OK && MH_EnableHook(address) == MH_OK)
                Log("incheon: infantry walk pose driver attached");
            else gPosePass = nullptr;
        }
    }

    void* IncheonWalkCreature(void* actor)
    {
        auto* anim = actor && gGetAnim ? gGetAnim(actor) : nullptr;
        return anim ? At<void*>(anim, 0x98) : nullptr;
    }

    bool IncheonWalkPoseReady() { return gWalkReady.load(std::memory_order_acquire); }

    void PrepareIncheonWalkPose(void* sampleActor)
    {
        if (!gPosePass || IncheonWalkPoseReady()) return;
        static const auto bind = reinterpret_cast<bool(__fastcall*)(void*)>(Resolve(kBindGroup));
        if (!bind) return;
        static ULONGLONG next;
        const auto now = GetTickCount64();
        if (now < next) return;
        next = now + 250;
        constexpr uint32_t groupNames[]{0x41227EF3, 0x31389199};
        for (size_t i = 0; i < _countof(gWalkGroups); ++i) {
            auto& group = gWalkGroups[i];
            if (group.bound) continue;
            group.link[0] = group.link[1] = &group.link[0];
            group.link[2] = group.link[3] = &group.link[2];
            group.safe[0] = group.safe[1] = &group.safe[0];
            group.name = groupNames[i];
            group.priority = *reinterpret_cast<uint8_t*>(Base() + 0x23CE0D5) ? 15 : 11;
            group.subPriority = 0xffff;
            if (!bind(&group)) group.bound = 0;
        }
        void* creature = IncheonWalkCreature(sampleActor);
        void* rig = creature ? At<void*>(creature, 0x1E0) : nullptr;
        if (!rig) return;
        int indices[_countof(kLegBones)]{};
        for (size_t i = 0; i < _countof(indices); ++i) {
            indices[i] = gBoneIndex(rig, Hash32(kLegBones[i]));
            if (indices[i] < 0) return;
        }
        for (size_t i = 0; i < _countof(kWalkClips); ++i)
            if (!ReadWalk(kWalkClips[i], indices, gCycles[i])) return;
        gWalkReady.store(true, std::memory_order_release);
        Log("incheon: eight stock walk and strafe cycles sampled for infantry");
    }
}
