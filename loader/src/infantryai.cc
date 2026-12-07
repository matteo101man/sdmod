// InfantryAI: 1:1 port of Tactical Infantry Framework (Workshop 3847492320) +
// RVB Emplacements Support (Workshop 3837713627) into Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// Systems implemented 1:1 (Source inches converted via kU = 0.0254 m):
//   1. 8 Squad Roles (Rifleman, Squad Leader, Assault, Support Gunner, Marksman,
//      AT Gunner, Breacher, Security) + Fireteam (4) & Squad (8) group spawns.
//   2. 5-state Perception & Awareness (UNAWARE/SUSPICIOUS/ALERTED/ENGAGED/SEARCHING),
//      detection meter, touch range, FOV cones, LOS raycasts, memory/uncertainty,
//      gunfire/blast/man-down hearing, callout sharing, squad & inter-squad radio.
//   3. Raycast Cover System (18-ray primary + 3 offset fans, waist/chest/head height,
//      left/right corners, scoring, exclusion, bad-cover blacklist, peeking, blindfire).
//   4. Suppression System (bullet cylinder 2.3m, blast 11.4m, 0.6s hold, decay,
//      whizby flinch, spread scaling, blindfire trigger, forced duck, pinned prone).
//   5. Morale System (base by resist, SL recovery aura, casualty/wound/supp/outnumbered
//      losses, kill/revive gains, STEADY/SHAKEN/BROKEN panic-flee-spray/SURRENDERED).
//   6. Downed Soldiers & Medics (20% lethal-intercept -> 10 HP downed, 45s bleedout,
//      wounded crawl, squadmate medic assignment, approach/combat-pause, kneel/buddy-lift revive).
//   7. Role Specials: Support Gunner long-range prone & braced bipod sustained pinning,
//      Marksman auto-sidearm switch (<11.4m / CQB, >16m hysteresis), AT Gunner RPG-7
//      launcher switch vs vehicles/clusters/dug-in targets, Breacher CQB pointman.
//   8. Squad Orders (FREE/HOLD/FOLLOW/REGROUP/ADVANCE/PATROL/CLEAR), Formations
//      (WEDGE/COLUMN/LINE/FILE), Bounding Overwatch, Flanking & Tactical Withdrawal.
//   9. Room-by-Room Building Clearing (CQB): upward ceiling indoor check, geometric
//      doorway scan, 3-phase STACK -> ENTRY (cross-corner buttonhook) -> HOLD -> next room.
//  10. RVB Emplacements Support (DShK 12.7mm Tripod): AI claiming/mounting/aiming/leading/
//      bursting/FF-gating/flank-dismounting + player E mount/dismount.
//  11. Retargeted MW19 ValveBiped tactical pose bank (tactical_poses.sdanim) blended cleanly
//      in Creature::ApplyPoseDrivers (prone, surrender, downed/crawl, medic heal, blindfire,
//      hand signals, DShK gunner).
#include "infantryai.hh"
#include "modmenu.hh"
#include "engine.hh"
#include "content.hh"
#include "audio.hh"
#include "log.hh"
#include "incheon_intro.hh"
#include "npcspawn.hh"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>
#include "grenade_prop.hh"

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc
    bool IncheonArmedCowerActive(void* object);
    int AnimationInventoryItem(void* object);
    bool IsRifleAnimationItem(int item);
    bool IsLivingSimObject(void* object); // npcspawn.cc
    bool IncheonFaceActor(void* actor, const float* target); // content.cc
    bool IncheonSessionActive(); // content.cc

    namespace
    {
        // ---- Unit conversion: 1 Source Hammer unit = 0.0254 metres ----
        constexpr float kU = 0.0254f;
        constexpr float kPi = 3.14159265f;
        constexpr float kDeg2Rad = kPi / 180.0f;
        constexpr float kRad2Deg = 180.0f / kPi;

        // ---- Verified GOG CL492282 Engine Addresses ----
        constexpr Func kOrmInstance    = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
        constexpr Func kPreLoad        = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
        constexpr Func kIsLoaded       = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
        constexpr Func kRelease        = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
        constexpr Func kSpawnPrio      = { "SpawnInfoInterface::SpawnObject(prio)", 0, 0x5B7460, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
        constexpr Func kPsmInstance    = { "PedSpawnManager::Instance", 0, 0x40C600, "48 8B 05 09 00 FD 01 C3" };
        constexpr Func kAquire         = { "PedSpawnManager::AquireOwnership", 0, 0x407E90, "40 56 57 41 56 48 83 EC 50 48 C7 44 24 20" };
        constexpr Func kSuspend        = { "PedSpawnManager::SetSuspendOption", 0, 0x416D20, "40 53 48 83 EC 20 41 8B D8 4C 8B CA 48 85" };
        constexpr Func kChangeStatus   = { "PedSpawnManager::ChangeStatus", 0, 0x4084F0, "48 83 EC 28 4D 8B D8 4C 8B C9 4D 85 C0 0F" };
        constexpr Func kFactionInst    = { "FactionInterface::Instance", 0, 0x359350, "E9 6B 24 15 00" };
        constexpr Func kSetFaction     = { "FactionInterface::SetFaction", 0, 0x3861C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24" };
        constexpr Func kGetComp        = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33" };
        constexpr Func kFindSimObj     = { "SimObjectManager::Find", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
        constexpr Func kQueueDelete    = { "SimObject::QueueDelete", 0, 0x190550, "48 8B D1 48 8D 0D 46 BE 1C 02 E9" };
        constexpr Func kSetMotion      = { "RigidBody::SetMotionType", 0, 0xB15A0, "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF" };
        constexpr Func kEquip          = { "InventoryComponent::Equip", 0, 0x5271F0, "45 33 C9 45 33 C0 E9 05 00 00 00" };
        constexpr Func kUnequip        = { "InventoryComponent::UnEquip", 0, 0x557CA0, "44 88 44 24 18 41 54 41 55 48 83 EC 68" };
        constexpr Func kSetObjective   = { "AIEntityComponent::SetObjective", 0, 0x3851A0, "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC" };
        constexpr Func kTsSetTarget    = { "TargetingSystemBase::SetTarget", 0, 0x54EF80, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC" };
        constexpr Func kSetDesiredTgt  = { "AI SetDesiredTarget", 0, 0x385F50, "4C 8B 89 E8 01 00 00 4D 85 C9 74 4B 48 63" };
        constexpr Func kSetHealth      = { "HealthComponent::SetHealth", 0, 0x54D630, "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF" };
        constexpr Func kApplyHealthDmg = { "HealthComponent::ApplyHealthDamage", 0, 0x5221C0, "40 55 56 57 48 83 EC 40 48 8B 41 28 49 8B E9 49" };
        constexpr Func kGetAnimComp    = { "SimObject::GetBaseAnimation", 0, 0x513DF0, "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24" };
        constexpr Func kBoneIndex      = { "Skeleton::GetBoneIndex", 0, 0x1B94E0, "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30" };
        constexpr Func kGetLocal       = { "SkeletalPose::GetQsTransformLS", 0, 0x1BBE70, "40 53 48 83 EC 20 48 8B 89 F8 00 00 00 48 63 DA" };
        constexpr Func kSetLocal       = { "SkeletalPose::SetQsTransformLS", 0, 0x1BDCF0, "85 D2 0F 88 60 03 00 00 4C 8B DC 4D 89 43 18 48" };
        constexpr Func kBoneWorld      = { "Creature::GetBoneWorld", 0, 0x3A94E0, "48 81 C1 F0 00 00 00 E9" };
        constexpr Func kInitRay        = { "RayCastData::Init", 0, 0xAC160, "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A" };
        constexpr Func kCastRay        = { "BasePhysicsSystem::CastRay", 0, 0xA1B00, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18" };
        constexpr Func kCreateFX       = { "FXManager::CreateEffect", 0, 0x1CA2B0, "48 8B C4 48 81 EC E8 00 00 00 F3 0F 10 15" };
        constexpr Func kSetWorldXform  = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        constexpr Func kDirector       = { "Director::Instance", 0, 0xB9AE0, "48 8B 05 09 A3 0B 02 C3" };
        constexpr Func kActionShow     = { "ActionButton::Show", 0, 0x60CC20, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20" };
        constexpr Func kActionHide     = { "ActionButton::Hide", 0, 0x5ECB30, "80 79 04 00 C6 41 04 00 0F 95 C0 08 41 05 C3" };
        constexpr Func kAddGoal        = { "NavComponent::AddGoalPoint", 0, 0x263430, "48 83 EC 48 F3 0F 10 44 24 70 48 8B 89 90 00 00 00" };
        constexpr Func kSchedulePath   = { "NavModulePathing::SchedulePathing", 0, 0x265F70, "48 8B C4 56 57 41 56 48 81 EC 90 00 00 00" };
        constexpr Func kReadPath       = { "NavModulePathing::ReadPathingResults", 0, 0x2657D0, "40 53 55 48 83 EC 28 48 8B D9 8B 89 20 02 00 00" };
        constexpr Func kUpdatePath     = { "NavModulePathing::UpdatePath", 0, 0x266EF0, "40 53 48 83 EC 20 48 8B 81 10 02 00 00 48 8B D9" };
        constexpr Func kPathTarget     = { "NavModuleLocal::UpdatePathTarget", 0, 0x266A50, "40 53 55 48 83 EC 68 33 ED 48 8B D9" };
        constexpr Func kDirectControl  = { "NavModuleLocalNone::UpdateControl", 0, 0x266760, "48 89 5C 24 08 57 48 83 EC 60 48 8B 41 08" };

        // Engine globals
        constexpr uint32_t kSimObjectManager = 0x235C3A0;
        constexpr uint32_t kPhysicsSystem    = 0x216B2C8;
        constexpr uint32_t kFXManager        = 0x2366990;
        constexpr uint32_t kActionWidget     = 0x2430BB8;
        constexpr uint32_t kUidRigidBody     = 0x2081658;
        constexpr uint32_t kUidInventory     = 0x2086F74;
        constexpr uint32_t kUidAIEntity      = 0x206C02C;
        constexpr uint32_t kUidAttackTarget  = 0x206D0E4;
        constexpr uint32_t kUidTargeting     = 0x2087160;
        constexpr uint32_t kUidCharProps     = 0x2086FC8;
        constexpr uint32_t kUidNavComp       = 0x2045538;
        constexpr uint32_t kCharPropsFaction = 0xC8;
        constexpr int      kFactionPlayer       = 2;
        constexpr int      kFactionLaw          = 3;
        constexpr int      kFactionInnocent     = 17;
        constexpr int      kFactionStudent      = 18;
        constexpr int      kFactionHostileSpec1 = 32;
        constexpr int      kFactionHostileSpec2 = 33;
        constexpr int      kFactionAlliedSpec1  = 34;
        constexpr int      kFactionAlliedSpec2  = 35;
        constexpr int      kFactionLawHostile   = 36;
        constexpr int      kFactionRooster1     = 37;
        constexpr int      kNumFactions         = 39;
        constexpr uint32_t kStandingAllied      = 0;
        constexpr uint32_t kStandingIndifferent = 1;
        constexpr uint32_t kStandingHostile     = 2;
        constexpr uint32_t kStandingScared      = 3;
        constexpr uint32_t kAIHostility      = 0x3A1;
        constexpr uint32_t kAIObjective      = 0x1044;
        constexpr uint32_t kAIRange0         = 0x1030;
        constexpr uint32_t kAIRange1         = 0x1034;
        constexpr uint32_t kTargetFocus      = 0x16;
        constexpr uint32_t kTargetAIObject   = 0x1D;
        constexpr uint32_t kFxMuzzleRifle    = 0xED0E08FAu;
        constexpr uint32_t kFxBloodSpray     = 0xA2730C44u;
        constexpr uint32_t kFxExplosion      = 0x7211921Eu;

        // NativeNavPosition layout (matches npcspawn.cc)
        struct alignas(16) NativeNavPosition
        {
            uintptr_t vtable;
            float position[3];
            uint32_t padding;
            bool valid;
            alignas(16) float meshPosition[4];
            uint32_t packedKey, meshUid;
        };
        static_assert(sizeof(NativeNavPosition) == 0x40);

        struct alignas(16) Qs { float t[4], q[4], s[4]; };

        struct EngineApi
        {
            void*(__fastcall* ormInstance)() = nullptr;
            void(__fastcall* preload)(void*, void*) = nullptr;
            bool(__fastcall* isLoaded)(void*, void*) = nullptr;
            void(__fastcall* release)(void*, void*) = nullptr;
            void*(__fastcall* findSet)(const qSymbol&) = nullptr;
            void*(__fastcall* spawnXform)(const qSymbol&, void*, const qMatrix44&, int, void*, void*) = nullptr;
            void*(__fastcall* spawnPrio)(const qSymbol&, void*, int, void*, void*, void*) = nullptr;
            void*(__fastcall* psmInstance)() = nullptr;
            bool(__fastcall* aquire)(void*, bool, bool, int) = nullptr;
            bool(__fastcall* suspend)(void*, void*, uint32_t) = nullptr;
            bool(__fastcall* changeStatus)(void*, uint32_t, void*, const char*, int) = nullptr;
            void*(__fastcall* factionInst)() = nullptr;
            void(__fastcall* setFaction)(void*, void*, const qSymbol*) = nullptr;
            uint8_t*(__fastcall* getComp)(void*, uint32_t) = nullptr;
            void*(__fastcall* findSimObj)(void*, uint32_t) = nullptr;
            void(__fastcall* queueDelete)(void*) = nullptr;
            void(__fastcall* setMotion)(uint8_t*, uint32_t) = nullptr;
            bool(__fastcall* equip)(void*, void*) = nullptr;
            void(__fastcall* unequip)(void*, int, bool) = nullptr;
            void(__fastcall* setObjective)(void*, int, const char*) = nullptr;
            void(__fastcall* tsSetTarget)(void*, uint32_t, void*) = nullptr;
            void(__fastcall* setDesiredTgt)(void*, uint32_t, void*) = nullptr;
            bool(__fastcall* setHealth)(void*, int, void*) = nullptr;
            bool(__fastcall* applyHealthDmg)(void*, int, void*, const uint8_t*, bool) = nullptr;
            void*(__fastcall* getAnimComp)(void*) = nullptr;
            int(__fastcall* boneIndex)(void*, uint32_t) = nullptr;
            Qs*(__fastcall* getLocal)(void*, int) = nullptr;
            void(__fastcall* setLocal)(void*, int, const Qs*) = nullptr;
            void(__fastcall* boneWorld)(void*, int, float*) = nullptr;
            void(__fastcall* initRay)(void*, const float*, const float*, int) = nullptr;
            bool(__fastcall* castRay)(void*, void*) = nullptr;
            uint32_t(__fastcall* createFX)(void*, uint32_t, const float*, const float*, uint32_t, void*) = nullptr;
            void(__fastcall* setWorldXform)(void*, const qMatrix44*) = nullptr;
            uint8_t*(__fastcall* director)() = nullptr;
            void(__fastcall* actionShow)(void*, const char*, int, const char*) = nullptr;
            void(__fastcall* actionHide)(void*) = nullptr;
            void(__fastcall* addGoal)(void*, const NativeNavPosition&, unsigned, float, float) = nullptr;
            void(__fastcall* schedulePath)(void*, NativeNavPosition&) = nullptr;
            void(__fastcall* readPath)(void*, NativeNavPosition&) = nullptr;
            void(__fastcall* updatePath)(void*, NativeNavPosition&) = nullptr;
            void(__fastcall* pathTarget)(void*, float) = nullptr;
            void(__fastcall* directControl)(void*) = nullptr;
            bool ready = false;
        };
        static EngineApi E;

        template<class T> static T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        // ---- Fast deterministic PRNG ----
        static uint64_t gRng = 0x71F3A9C5D2E4810Bull;
        static uint32_t NextRand()
        {
            uint64_t x = gRng;
            x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
            gRng = x;
            return static_cast<uint32_t>((x * 0x2545F4914F6CDD1Dull) >> 32);
        }
        static float Rand01() { return static_cast<float>(NextRand() & 0xFFFFFFu) / 16777215.0f; }
        static float RandRange(float lo, float hi) { return lo + Rand01() * (hi - lo); }

        static float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
        static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
        static float Dist2D(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }
        static float Dist3D(const float* a, const float* b)
        {
            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            return sqrtf(dx * dx + dy * dy + dz * dz);
        }
        static float WrapAngle(float rad)
        {
            while (rad > kPi) rad -= 2.0f * kPi;
            while (rad < -kPi) rad += 2.0f * kPi;
            return rad;
        }

        static uint8_t* Component(void* so, uint32_t uidRva)
        {
            if (!so || !E.getComp) return nullptr;
            const uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + uidRva);
            if (uid == 0xFFFFFFFFu) return nullptr;
            return E.getComp(so, uid);
        }

        static void* FindSimObj(uint32_t uid)
        {
            if (!uid || !E.findSimObj) return nullptr;
            return E.findSimObj(reinterpret_cast<void*>(Base() + kSimObjectManager), uid);
        }

        static void* LocalPlayer()
        {
            return *reinterpret_cast<void**>(Base() + kLocalPlayer);
        }

        static bool GetWorldMatrix(void* so, qMatrix44& out)
        {
            if (!so) return false;
            auto* tn = Rd<uint8_t*>(so, kSimObjectTransform);
            if (!tn) return false;
            out = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            return true;
        }

        static bool GetPos(void* so, float out[3])
        {
            qMatrix44 m;
            if (!GetWorldMatrix(so, m)) return false;
            out[0] = m.m[3][0]; out[1] = m.m[3][1]; out[2] = m.m[3][2];
            return true;
        }

        static float GetYaw(void* so)
        {
            qMatrix44 m;
            if (!GetWorldMatrix(so, m)) return 0.f;
            return atan2f(m.m[0][1], m.m[0][0]);
        }

        static void* CreatureOf(void* so)
        {
            if (!so || !E.getAnimComp) return nullptr;
            void* anim = E.getAnimComp(so);
            return anim ? Rd<void*>(anim, 0x98) : nullptr;
        }

        static float GetHealthFrac(void* so, float* curOut = nullptr, float* maxOut = nullptr)
        {
            if (!so) return 0.f;
            auto* comps = Rd<uint8_t*>(so, 0x68);
            auto* h = comps ? Rd<uint8_t*>(comps, 0x60) : nullptr;
            if (!h || (Rd<uint32_t>(h, 0x18) & 0xFE000000u) != 0xAA000000u) return 0.f;
            const float cur = Rd<float>(h, 0x54);
            const float mx  = Rd<float>(h, 0x5C);
            if (curOut) *curOut = cur;
            if (maxOut) *maxOut = mx;
            return mx > 0.f ? cur / mx : 0.f;
        }

        static bool IsVehicleSimObject(void* so)
        {
            if (!so) return false;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            return (flags & 0x8000u) != 0 && (flags & 0x0002u) == 0;
        }

        // ---- Physics Raycast Wrapper (uses engine BasePhysicsSystem::CastRay) ----
        struct RayHit
        {
            bool hit = false;
            float fraction = 1.0f;
            float pos[3]{};
            float normal[3]{};
            void* target = nullptr;
        };

        static int gTraceBudget = 180;

        static RayHit CastRay(const float from[3], const float to[3], int layer = 19, bool countBudget = false)
        {
            RayHit res;
            if (countBudget) {
                if (gTraceBudget <= 0) return res;
                --gTraceBudget;
            }
            if (!E.initRay || !E.castRay) return res;
            void* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
            if (!physics) return res;
            alignas(16) uint8_t ray[0x120]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.f;
            for (size_t offset : {0x44, 0x50, 0x98})
                *reinterpret_cast<uint32_t*>(ray + offset) = UINT32_MAX;
            E.initRay(ray, from, to, layer);
            if (!E.castRay(physics, ray)) return res;
            res.hit = true;
            res.fraction = Clampf(Rd<float>(ray, 0xB4), 0.0f, 1.0f);
            for (int i = 0; i < 3; ++i)
                res.pos[i] = from[i] + (to[i] - from[i]) * res.fraction;
            // Normal at +0x90 in UFG::RayCastData (fallback to inverse ray dir if zero)
            const float nx = Rd<float>(ray, 0x90), ny = Rd<float>(ray, 0x94), nz = Rd<float>(ray, 0x98);
            const float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
            if (nlen > 0.2f && nlen < 2.0f) {
                res.normal[0] = nx / nlen; res.normal[1] = ny / nlen; res.normal[2] = nz / nlen;
            } else {
                const float dx = from[0] - to[0], dy = from[1] - to[1], dz = from[2] - to[2];
                const float d = sqrtf(dx * dx + dy * dy + dz * dz);
                if (d > 1e-4f) { res.normal[0] = dx / d; res.normal[1] = dy / d; res.normal[2] = dz / d; }
            }
            void* rigid = Rd<void*>(ray, 0xB8);
            void* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
            void* comp = data ? Rd<void*>(data, 0x18) : nullptr;
            res.target = comp ? Rd<void*>(comp, 0x28) : nullptr;
            return res;
        }

        // Returns: 0 = clear, 1 = blocked, -1 = trace budget exhausted (caller must preserve previous LOS state)
        static int LineBlockedCheck(const float from[3], const float to[3], bool countBudget = false)
        {
            const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
            const float len = sqrtf(dx * dx + dy * dy + dz * dz);
            if (len < 1.2f) return 0;
            if (countBudget && gTraceBudget <= 0) return -1;
            // Pull ray endpoints inward by 0.55m past character Havok capsules (radius 0.35m)
            // so LOS checks NEVER self-hit the shooter's or target's own capsule!
            const float trim = (std::min)(0.55f, len * 0.25f) / len;
            const float a[3] = { from[0] + dx * trim, from[1] + dy * trim, from[2] + dz * trim };
            const float b[3] = { to[0]   - dx * trim, to[1]   - dy * trim, to[2]   - dz * trim };
            const auto h = CastRay(a, b, 19, countBudget);
            return (h.hit && h.fraction > 0.015f && h.fraction < 0.985f) ? 1 : 0;
        }

        static bool LineBlocked(const float from[3], const float to[3], bool countBudget = false)
        {
            const int r = LineBlockedCheck(from, to, countBudget);
            return r != 0; // fail-closed if budget exhausted
        }

        // Smooth angular yaw rotation via TransformNodeComponent::SetWorldTransform (NO CharacterTeleport snap!)
        static void SmoothFaceActor(void* actor, const float target[3], float dt, float maxDegPerSec = 240.f)
        {
            if (!actor || !target || !E.setWorldXform) return;
            auto* tn = Rd<uint8_t*>(actor, kSimObjectTransform);
            if (!tn) return;
            qMatrix44 m = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            const float dx = target[0] - m.m[3][0], dy = target[1] - m.m[3][1];
            if (dx * dx + dy * dy < 0.01f) return;
            const float curYaw = atan2f(m.m[0][1], m.m[0][0]);
            const float wantYaw = atan2f(dy, dx);
            const float diff = WrapAngle(wantYaw - curYaw);
            if (fabsf(diff) < 2.0f * kDeg2Rad) return;
            const float maxStep = Clampf(dt, 0.005f, 0.25f) * maxDegPerSec * kDeg2Rad;
            const float newYaw = WrapAngle(curYaw + Clampf(diff, -maxStep, maxStep));
            const float c = cosf(newYaw), s = sinf(newYaw);
            m.m[0][0] = c;  m.m[0][1] = s; m.m[0][2] = 0.f;
            m.m[1][0] = -s; m.m[1][1] = c; m.m[1][2] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f;
            E.setWorldXform(tn, &m);
        }

        static bool GroundZ(const float at[3], float& outZ)
        {
            const float from[3] = { at[0], at[1], at[2] + 0.9f };
            const float to[3]   = { at[0], at[1], at[2] - 4.0f };
            const auto h = CastRay(from, to, 19, false);
            if (!h.hit) return false;
            outZ = h.pos[2];
            return true;
        }

        // Exact UFG::HavokNavPosition::Validate(fToleranceXY, fToleranceZ, fRadius)
        static bool SnapToNativeNavMesh(float pos[3], float tolXY = 4.5f)
        {
            NativeNavPosition np{};
            np.vtable = Base() + 0x1693068;
            memcpy(np.position, pos, 12);
            memcpy(np.meshPosition, pos, 12);
            np.packedKey = np.meshUid = UINT32_MAX;
            using ValidateFn = void(__fastcall*)(NativeNavPosition*, float, float, float);
            const auto validate = *reinterpret_cast<const ValidateFn*>(np.vtable);
            if (!validate) return false;
            // Always use character radius 0.35m so narrow Hong Kong sidewalks/doorways validate cleanly!
            validate(&np, (std::min)(tolXY, 1.2f), 2.0f, 0.35f);
            if (np.packedKey == UINT32_MAX && tolXY > 1.2f)
                validate(&np, tolXY, 3.5f, 0.35f);
            if (np.packedKey != UINT32_MAX) {
                memcpy(pos, np.meshPosition, 12);
                return true;
            }
            // Off-mesh fallback for Incheon sectors outside the baked quay Havok mesh (railhead, town, depot, garrison, hill):
            // validate against Incheon's cooked Havok terrain floor tiles and reject sea level (< 1.0m).
            if (IncheonSessionActive()) {
                float gz = pos[2];
                if (GroundZ(pos, gz) && gz > 1.0f && fabsf(gz - pos[2]) < 5.0f) {
                    pos[2] = gz;
                    return true;
                }
            }
            return false;
        }

        static bool GetCameraRay(float eye[3], float dir[3])
        {
            if (!E.director) return false;
            uint8_t* d = E.director();
            uint8_t* bcam = d ? Rd<uint8_t*>(d, 0x50) : nullptr;
            if (!bcam) return false;
            uint8_t* cam = bcam + 0x50;
            const float* m = reinterpret_cast<const float*>(cam + 0x80);
            // Row 2 negated is view dir, row 3 is position (vehweapon.cc verified)
            dir[0] = -m[8]; dir[1] = -m[9]; dir[2] = -m[10];
            eye[0] = m[12]; eye[1] = m[13]; eye[2] = m[14];
            const float l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (l < 1e-4f) return false;
            dir[0] /= l; dir[1] /= l; dir[2] /= l;
            return true;
        }

        // =========================================================================
        // 1. TACTICAL POSE BANK (MW19 retargeted ValveBiped -> PrimaryBasicMale)
        // =========================================================================
        struct PoseSample { float t[3]; float q[4]; };
        struct PoseClip
        {
            std::string name;
            float fps = 30.f;
            uint32_t numFrames = 0;
            uint32_t numBones = 0;
            std::vector<uint32_t> boneHashes; // Hash32(uppercase SD bone name)
            std::vector<PoseSample> frames;   // [frame * numBones + bone]
        };
        struct PoseRequest
        {
            char clip[32]{};
            double startTime = 0.0;
            bool loop = true;
            bool upperOnly = false;
            float targetWeight = 0.f;
            float currentWeight = 0.f;
            // Smooth clip-to-clip crossfade (eliminates 1-frame animation snapping!)
            char prevClip[32]{};
            double prevStartTime = 0.0;
            bool prevLoop = true;
            bool prevUpperOnly = false;
            float crossfade = 1.f; // 0 = prevClip, 1 = clip
        };
        static std::unordered_map<std::string, PoseClip> gPoseBank;
        static bool gPoseBankLoaded = false;

        static float ClipDuration(const char* name)
        {
            if (!name || !*name) return 0.f;
            auto it = gPoseBank.find(name);
            if (it == gPoseBank.end() || it->second.numFrames <= 1 || it->second.fps <= 0.f) return 0.f;
            return static_cast<float>(it->second.numFrames - 1) / it->second.fps;
        }

        static void LoadTacticalPoseBank()
        {
            if (gPoseBankLoaded) return;
            gPoseBankLoaded = true;
            std::ifstream f("sdmod\\mods\\infantryai\\tactical_poses.sdanim", std::ios::binary);
            if (!f) {
                Log("infantryai: tactical_poses.sdanim not found (procedural pose fallback active)");
                return;
            }
            char magic[4]{};
            uint32_t ver = 0, count = 0;
            f.read(magic, 4);
            f.read(reinterpret_cast<char*>(&ver), 4);
            f.read(reinterpret_cast<char*>(&count), 4);
            if (!f || memcmp(magic, "SDIA", 4) != 0 || ver != 1 || count > 256) {
                Log("infantryai: invalid tactical_poses.sdanim header");
                return;
            }
            for (uint32_t i = 0; i < count; ++i) {
                PoseClip c;
                char nm[32]{};
                f.read(nm, 32);
                nm[31] = '\0';
                c.name = nm;
                f.read(reinterpret_cast<char*>(&c.fps), 4);
                f.read(reinterpret_cast<char*>(&c.numFrames), 4);
                f.read(reinterpret_cast<char*>(&c.numBones), 4);
                if (!f || c.numFrames == 0 || c.numFrames > 600 || c.numBones == 0 || c.numBones > 96) break;
                c.boneHashes.resize(c.numBones);
                f.read(reinterpret_cast<char*>(c.boneHashes.data()), c.numBones * sizeof(uint32_t));
                c.frames.resize(static_cast<size_t>(c.numFrames) * c.numBones);
                f.read(reinterpret_cast<char*>(c.frames.data()), c.frames.size() * sizeof(PoseSample));
                if (!f) break;
                gPoseBank[c.name] = std::move(c);
            }
            Log("infantryai: loaded %zu retargeted MW19 tactical pose clip(s) from tactical_poses.sdanim", gPoseBank.size());
        }

        static void QLerp(const float a[4], const float b[4], float t, float out[4])
        {
            float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
            const float s = dot < 0.f ? -1.f : 1.f;
            float lenSq = 0.f;
            for (int i = 0; i < 4; ++i) {
                out[i] = a[i] + (s * b[i] - a[i]) * t;
                lenSq += out[i] * out[i];
            }
            if (lenSq < 1e-6f) { memcpy(out, a, 16); return; }
            const float inv = 1.f / sqrtf(lenSq);
            for (int i = 0; i < 4; ++i) out[i] *= inv;
        }

        static float SmoothStep(float x)
        {
            x = Clampf(x, 0.f, 1.f);
            return x * x * (3.f - 2.f * x);
        }

        static bool IsLowerBodyBoneIndex(int idx)
        {
            // BasicMale bone indices: 0=Bip01, 1=Pelvis, 2=Dir, 3=Sync01, 4=Balance, 11..18=Thigh/Calf/Foot/Toe
            return idx == 0 || idx == 1 || idx == 2 || idx == 3 || idx == 4 || (idx >= 11 && idx <= 18);
        }

        static bool SampleClipAt(void* rig, const char* clipName, float timeSec, bool loop, bool upperBodyOnly,
            bool hasBone[125], float boneQ[125][4], bool& hasRootT, float rootT[3])
        {
            if (!clipName || !*clipName) return false;
            auto it = gPoseBank.find(clipName);
            if (it == gPoseBank.end()) return false;
            const PoseClip& c = it->second;
            const float dur = (c.numFrames > 1 && c.fps > 0.f) ? (static_cast<float>(c.numFrames - 1) / c.fps) : 0.f;
            float fpos = 0.f;
            if (dur > 1e-4f) {
                float t = loop ? fmodf(timeSec, dur) : Clampf(timeSec, 0.f, dur);
                if (t < 0.f) t += dur;
                fpos = t * c.fps;
            }
            const uint32_t f0 = (std::min)(static_cast<uint32_t>(floorf(fpos)), c.numFrames - 1);
            const uint32_t f1 = (f0 + 1 < c.numFrames) ? (f0 + 1) : (loop ? 0u : f0);
            const float alpha = Clampf(fpos - floorf(fpos), 0.f, 1.f);

            for (uint32_t b = 0; b < c.numBones; ++b) {
                const int idx = E.boneIndex(rig, c.boneHashes[b]);
                if (idx < 0 || idx >= 125) continue;
                if (upperBodyOnly && IsLowerBodyBoneIndex(idx)) continue;
                const PoseSample& s0 = c.frames[static_cast<size_t>(f0) * c.numBones + b];
                const PoseSample& s1 = c.frames[static_cast<size_t>(f1) * c.numBones + b];
                QLerp(s0.q, s1.q, alpha, boneQ[idx]);
                hasBone[idx] = true;
                if (idx == 0) {
                    rootT[0] = s0.t[0] + (s1.t[0] - s0.t[0]) * alpha;
                    rootT[1] = s0.t[1] + (s1.t[1] - s0.t[1]) * alpha;
                    rootT[2] = Clampf(s0.t[2] + (s1.t[2] - s0.t[2]) * alpha, 0.14f, 1.08f);
                    hasRootT = true;
                }
            }
            return true;
        }

        static bool ApplyPoseRequest(void* creature, const PoseRequest& req, double now)
        {
            const float weight = SmoothStep(req.currentWeight);
            if (!creature || weight <= 0.005f || !E.boneIndex || !E.getLocal || !E.setLocal) return false;
            if (!Rd<void*>(creature, 0x1E8)) return false;
            auto* rig = Rd<void*>(creature, 0x1E0);
            auto* pose = static_cast<uint8_t*>(creature) + 0xF0;
            if (!rig || !Rd<void*>(pose, 0xF8)) return false;

            bool hasA[125]{}, hasB[125]{};
            float qA[125][4]{}, qB[125][4]{};
            bool hasRootA = false, hasRootB = false;
            float rootA[3]{}, rootB[3]{};

            const bool okCur = SampleClipAt(rig, req.clip, static_cast<float>(now - req.startTime),
                req.loop, req.upperOnly, hasB, qB, hasRootB, rootB);
            const float xf = SmoothStep(req.crossfade);
            const bool wantPrev = (xf < 0.995f && req.prevClip[0] != '\0');
            const bool okPrev = wantPrev && SampleClipAt(rig, req.prevClip, static_cast<float>(now - req.prevStartTime),
                req.prevLoop, req.prevUpperOnly, hasA, qA, hasRootA, rootA);
            if (!okCur && !okPrev) return false;

            for (int idx = 0; idx < 125; ++idx) {
                if (!hasA[idx] && !hasB[idx]) continue;
                const Qs* cur = E.getLocal(pose, idx);
                if (!cur) continue;
                Qs dst = *cur;
                float targetQ[4];
                if (okPrev && hasA[idx] && okCur && hasB[idx]) {
                    QLerp(qA[idx], qB[idx], xf, targetQ);
                } else if (okCur && hasB[idx]) {
                    if (okPrev) QLerp(cur->q, qB[idx], xf, targetQ);
                    else memcpy(targetQ, qB[idx], 16);
                } else {
                    QLerp(qA[idx], cur->q, xf, targetQ);
                }
                QLerp(cur->q, targetQ, weight, dst.q);

                if (idx == 0 && (hasRootA || hasRootB)) {
                    float tT[3] = { cur->t[0], cur->t[1], cur->t[2] };
                    if (okPrev && hasRootA && okCur && hasRootB) {
                        for (int k = 0; k < 3; ++k) tT[k] = rootA[k] + (rootB[k] - rootA[k]) * xf;
                    } else if (okCur && hasRootB) {
                        const float k2 = okPrev ? xf : 1.f;
                        for (int k = 0; k < 3; ++k) tT[k] = cur->t[k] + (rootB[k] - cur->t[k]) * k2;
                    } else if (okPrev && hasRootA) {
                        for (int k = 0; k < 3; ++k) tT[k] = rootA[k] + (cur->t[k] - rootA[k]) * xf;
                    }
                    for (int k = 0; k < 3; ++k) dst.t[k] = cur->t[k] + (tT[k] - cur->t[k]) * weight;
                }
                E.setLocal(pose, idx, &dst);
            }
            return true;
        }

        // =========================================================================
        // 2. TIF ARCHETYPES / ROLES & CONFIG (Exact sh_archetypes.lua values)
        // =========================================================================
        enum Role : uint8_t
        {
            ROLE_RIFLEMAN = 0,
            ROLE_LEADER,
            ROLE_ASSAULT,
            ROLE_SUPPORT,
            ROLE_MARKSMAN,
            ROLE_AT_GUNNER,
            ROLE_BREACHER,
            ROLE_SECURITY,
            ROLE_COUNT
        };

        struct Archetype
        {
            const char* id;
            const char* label;
            int health;
            float fov;            // deg
            float fovUnaware;     // deg
            float viewDist;       // metres (scaled from u)
            float detectTime;     // s
            float reactionMin, reactionMax;
            float spread;         // deg
            float spreadMoving;
            float firstShots;
            int burstMin, burstMax;
            float burstPauseMin, burstPauseMax;
            float coverFire;
            float prefRangeMin, prefRangeMax; // metres
            float crouchChance;
            float aggression;
            float loseContact;    // s
            float searchTime;     // s
            float headshotChance;
            float coverUse;
            float coverPauseMin, coverPauseMax;
            float coverBurstMin, coverBurstMax;
            float suppressResist;
            float proneChance;
            bool longRangeProne;
            float secondaryBelow; // metres (0 = disabled)
            bool hasLauncher;
            int cqbPref;          // lower = preferred for entry team
            const char* kpaPrimary;
            const char* kpaSecondary;
            const char* kpaLauncher;
        };

        // KPA Korean War loadouts + TIF Breacher Shotgun & RPG-7 AT Launcher
        constexpr const char* kCharKPA      = "object-physical-character-SDMOD_IncheonKPA";
        constexpr const char* kCharKPAAlt1  = "object-physical-character-SDMOD_IncheonKPA16";
        constexpr const char* kCharKPAAlt2  = "object-physical-character-SDMOD_IncheonKPA104";
        constexpr const char* kWepMosin     = "object-physical-weapon-firearm-rifle-SDMOD_Mosin9130";
        constexpr const char* kWepPPSh41    = "object-physical-weapon-firearm-smg-SDMOD_PPSh41";
        constexpr const char* kWepPPS43     = "object-physical-weapon-firearm-smg-SDMOD_PPS43";
        constexpr const char* kWepDP27      = "object-physical-weapon-firearm-rifle-SDMOD_DP27";
        constexpr const char* kWepTT33      = "object-physical-weapon-firearm-pistol-SDMOD_TT33";
        constexpr const char* kWepPTRD41    = "object-physical-weapon-firearm-rifle-SDMOD_PTRD41";
        constexpr const char* kWepRPG7      = "object-physical-weapon-firearm-rifle-SDMOD_RPG7";
        constexpr const char* kWepM680      = "object-physical-weapon-firearm-shotgun-SDMOD_M680Breach";
        constexpr const char* kPropDShK     = "object-physical-prop-StreamedObject-SDMOD_DShK";

        static const Archetype kArch[ROLE_COUNT] = {
            // ROLE_RIFLEMAN
            { "rifleman", "Rifleman", 185, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.2f, 1.6f, 1.8f,
              3, 7, 0.30f, 0.80f, 0.35f, 350*kU, 1800*kU, 0.45f, 0.50f, 6.f, 40.f, 0.08f,
              0.85f, 0.8f, 2.2f, 1.4f, 3.2f, 0.30f, 0.25f, false, 0.f, false, 2,
              kWepMosin, nullptr, nullptr },
            // ROLE_LEADER
            { "leader", "Squad Leader", 205, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.2f, 1.6f, 1.8f,
              3, 7, 0.30f, 0.80f, 0.45f, 350*kU, 1800*kU, 0.45f, 0.55f, 6.f, 40.f, 0.08f,
              0.85f, 0.8f, 2.2f, 1.4f, 3.2f, 0.50f, 0.25f, false, 0.f, false, 3,
              kWepPPSh41, nullptr, nullptr },
            // ROLE_ASSAULT
            { "assault", "Assault", 185, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.2f, 1.6f, 1.8f,
              4, 9, 0.30f, 0.80f, 0.60f, 200*kU, 1000*kU, 0.25f, 0.80f, 6.f, 40.f, 0.08f,
              0.60f, 0.5f, 1.4f, 1.4f, 3.2f, 0.45f, 0.25f, false, 0.f, false, 1,
              kWepPPS43, nullptr, nullptr },
            // ROLE_SUPPORT
            { "support", "Support Gunner", 205, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.8f, 1.6f, 1.8f,
              8, 16, 0.40f, 0.90f, 0.30f, 600*kU, 2200*kU, 0.70f, 0.30f, 6.f, 40.f, 0.08f,
              0.85f, 0.8f, 2.2f, 2.5f, 5.0f, 0.65f, 0.60f, true, 0.f, false, 5,
              kWepDP27, nullptr, nullptr },
            // ROLE_MARKSMAN
            { "marksman", "Marksman", 185, 100.f, 95.f, 7000*kU, 1.4f, 0.35f, 0.70f, 0.6f, 1.6f, 1.3f,
              1, 1, 0.90f, 1.70f, 0.00f, 1200*kU, 4000*kU, 0.60f, 0.25f, 6.f, 40.f, 0.25f,
              0.85f, 1.5f, 3.0f, 1.4f, 3.2f, 0.40f, 0.70f, true, 450*kU, false, 6,
              kWepMosin, kWepTT33, nullptr },
            // ROLE_AT_GUNNER
            { "rpg", "AT Gunner", 185, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.2f, 1.6f, 1.8f,
              3, 7, 0.30f, 0.80f, 0.30f, 450*kU, 2200*kU, 0.50f, 0.35f, 6.f, 40.f, 0.08f,
              0.80f, 1.2f, 2.8f, 1.4f, 3.2f, 0.45f, 0.25f, false, 0.f, true, 4,
              kWepMosin, nullptr, kWepRPG7 },
            // ROLE_BREACHER
            { "breacher", "Breacher", 185, 120.f, 95.f, 4500*kU, 1.4f, 0.35f, 0.70f, 2.2f, 1.6f, 1.8f,
              3, 8, 0.30f, 0.80f, 0.50f, 100*kU, 700*kU, 0.20f, 0.75f, 6.f, 40.f, 0.08f,
              0.50f, 0.8f, 2.2f, 1.4f, 3.2f, 0.50f, 0.25f, false, 0.f, false, 1,
              kWepM680, nullptr, nullptr },
            // ROLE_SECURITY
            { "guard", "Security", 165, 120.f, 80.f, 4500*kU, 2.0f, 0.60f, 1.10f, 2.9f, 1.6f, 1.8f,
              3, 7, 0.30f, 0.80f, 0.20f, 350*kU, 1800*kU, 0.45f, 0.40f, 8.f, 40.f, 0.08f,
              0.85f, 1.2f, 3.0f, 1.4f, 3.2f, 0.05f, 0.25f, false, 0.f, false, 4,
              kWepMosin, nullptr, nullptr }
        };

        // Exact TIF.SquadMix order
        static const Role kFireteamMix[4] = { ROLE_LEADER, ROLE_RIFLEMAN, ROLE_SUPPORT, ROLE_RIFLEMAN };
        static const Role kSquadMix[8]    = { ROLE_LEADER, ROLE_RIFLEMAN, ROLE_SUPPORT, ROLE_RIFLEMAN,
                                              ROLE_ASSAULT, ROLE_MARKSMAN, ROLE_AT_GUNNER, ROLE_ASSAULT };
        static const Role kBreachMix[4]   = { ROLE_LEADER, ROLE_BREACHER, ROLE_ASSAULT, ROLE_RIFLEMAN };

        struct Config
        {
            bool installed = false;
            bool enabled = false;
            bool moraleEnabled = true;
            bool surrenderEnabled = true;
            bool downedEnabled = true;
            float downedChance = 0.20f;
            float bleedoutSec = 45.0f;
            bool rvbEnabled = true;
            bool rvbInfiniteAmmo = true;
            bool grenadesEnabled = true;
            bool rpgEnabled = true;
            bool cqbMeleeEnabled = true;
            bool coverProneEnabled = true;
            bool debugLog = true;
            bool autotest = false;
            float viewScale = 1.0f;
            float detectScale = 1.0f;
            float accuracyScale = 1.0f;
        };
        static Config gCfg;
        static char gIniPath[MAX_PATH]{};
        static std::atomic<bool> gDisableCleanupPending{ false };
        static std::atomic<bool> gHasDownedWhileDisabled{ false };

        // =========================================================================
        // 3. STATE STRUCTURES (Soldiers, Squads, Cover, CQB, RVB Emplacements)
        // =========================================================================
        enum Awareness : uint8_t { AWARE_UNAWARE = 0, AWARE_SUSPICIOUS, AWARE_ALERTED, AWARE_ENGAGED, AWARE_SEARCHING };
        enum MoraleState : uint8_t { MORALE_STEADY = 0, MORALE_SHAKEN, MORALE_BROKEN, MORALE_SURRENDERED };
        enum Stance : uint8_t { STANCE_STAND = 0, STANCE_CROUCH, STANCE_PRONE };
        enum CoverPhase : uint8_t {
            COV_NONE = 0, COV_MOVE, COV_IDLE, COV_EDGE, COV_AIM_IN, COV_AIM, COV_BLIND, COV_AIM_OUT, COV_RETURN
        };
        enum PronePhase : uint8_t { PRONE_NONE = 0, PRONE_DOWN, PRONE_IN, PRONE_UP };
        enum WeaponSlot : uint8_t { SLOT_PRIMARY = 0, SLOT_SECONDARY, SLOT_LAUNCHER };
        enum OrderKind : uint8_t { ORD_FREE = 0, ORD_HOLD, ORD_FOLLOW, ORD_REGROUP, ORD_ADVANCE, ORD_PATROL, ORD_CLEAR };
        enum Formation : uint8_t { FORM_WEDGE = 0, FORM_COLUMN, FORM_LINE, FORM_FILE };
        enum TacticKind : uint8_t { TAC_NONE = 0, TAC_HOLD, TAC_ENGAGE, TAC_BOUND, TAC_FLANK, TAC_WITHDRAW };
        enum SquadRole : uint8_t { SQROLE_NONE = 0, SQROLE_BASE, SQROLE_MANEUVER };
        enum CqbPhase : uint8_t { CQB_NONE = 0, CQB_STACK, CQB_ENTRY, CQB_HOLD };

        struct Contact
        {
            uint32_t entUid = 0;
            void* entPtr = nullptr; // re-resolved each tick
            bool isPlayer = false;
            bool isVehicle = false;
            bool isCombatant = false; // Player, InfantryAI, Police, Triads (vs unarmed fleeing civilians)
            bool confirmed = false;
            bool visible = false;
            float meter = 0.f;
            float pos[3]{};
            float vel[3]{};
            float dir[2]{};
            float suspectPos[3]{};
            float baseUnc = 0.f;
            float unc = 0.f;
            double seenAt = -100.0;
            double heardAt = -100.0;
            double lostAt = -100.0;
            double reacquired = -100.0;
            double suspectAt = -100.0;
            double lastCheck = -100.0;
            double firstSeenHpAt = 0.0;
            float firstSeenHp = 1.0f;
            uint8_t source = 0; // 0=sight, 1=heard, 2=hit, 3=suppressed, 4=callout, 5=squad
        };

        struct CoverSpot
        {
            bool valid = false;
            float pos[3]{};
            float normal[3]{};
            bool high = false;
            bool mid = false;
            bool sandbag = false;
            bool edgeL = false;
            bool edgeR = false;
            bool canShoot = false;
            float peekPos[3]{};
            float score = -999.f;
        };

        struct BadCover { float pos[3]; double expires; };

        struct Soldier
        {
            uint32_t uid = 0;
            void* lastPtr = nullptr;
            void* creature = nullptr;
            uint8_t* actionController = nullptr;
            Role role = ROLE_RIFLEMAN;
            bool allied = false;
            bool dead = false;
            bool fromIncheon = false;
            int squadId = 0;
            bool isPro = false;
            float moraleScale = 1.0f;
            std::string sceneName;
            std::string primaryWeaponSet;
            std::string secondaryWeaponSet;
            std::string voiceFaction;

            // Perception & awareness
            Awareness aware = AWARE_UNAWARE;
            double awareSince = 0.0;
            double heightenedUntil = 0.0;
            double reactUntil = 0.0;
            double engagedAt = 0.0;
            double lastReacq = -100.0;
            uint32_t primaryUid = 0;
            uint32_t lockedTargetUid = 0;
            double targetLockUntil = 0.0;
            uint32_t engagedTargetUid = 0;
            bool engagedHostile = false;
            double lastEngagePushAt = -100.0;
            double nextThinkAt = 0.0;
            double lastThinkAt = 0.0;
            uint32_t targetSwitches = 0;
            uint32_t shotsFired = 0;
            std::vector<Contact> contacts;
            bool hasStimulus = false;
            float stimPos[3]{};
            double stimAt = -100.0;

            // Search state
            bool searching = false;
            float searchPos[3]{};
            double searchStart = 0.0;
            std::vector<std::array<float, 3>> searchPts;
            size_t searchIdx = 0;
            double searchPauseUntil = 0.0;
            bool searchOverwatch = false;

            // Post & movement
            bool hasPost = false;
            float postPos[3]{};
            float postYaw = 0.f;
            bool hasMoveGoal = false;
            float moveGoal[3]{};
            float moveSpeed = 0.f;    // m/s
            float moveArrival = 0.55f;
            bool moveSprint = false;
            bool moveCombatFace = false;
            float faceDir[2]{};
            float prevPos[3]{};
            double stuckCheckAt = 0.0;
            int stuckCount = 0;
            bool detouring = false;
            float detourGoal[3]{};
            double detourUntil = 0.0;
            bool indoor = false;
            double nextIndoorAt = 0.0;
            double nextScanAt = 0.0;
            float scanYaw = 0.f;

            // Stance & Cover
            Stance stance = STANCE_STAND;
            double nextStanceRoll = 0.0;
            CoverPhase covPhase = COV_NONE;
            CoverSpot cov;
            double covEnteredAt = 0.0;
            double covNextAction = 0.0;
            double covPhaseUntil = 0.0;
            double covNextCheck = 0.0;
            double nextCoverSearch = 0.0;
            bool coverSearchFailed = false;
            double nextCoverWantRoll = 0.0;
            bool wantCover = true;
            std::vector<BadCover> badCovers;

            // Suppression
            float supp = 0.f;
            double suppAt = -100.0;
            double nextWhizbyAt = 0.0;

            // Morale
            float morale = 0.8f;
            MoraleState moraleState = MORALE_STEADY;
            double moraleSince = 0.0;
            bool panic = false;
            // Set each think while the soldier must stay on a spot it chose (behind cover,
            // at a peek position). The native AI still aims and fires, but its own wish to run
            // to a different (native) cover object is dropped so the two cover brains do not fight.
            bool holdPosition = false;
            // Island soldiers move on the stock walk/run animation's root motion. An aiming or
            // combat stance has none, so a soldier that must move while engaged stood still
            // (telemetry: most soldiers with a move goal were stalled). After 0.6 s without
            // progress the route is driven through Havok with the stock leg cycles instead,
            // the same fallback the F9-spawned squads always had.
            bool moveAssist = false;
            // Hand grenades: two per soldier, thrown only at clustered or dug-in enemies.
            int grenadesLeft = 2;
            double nextGrenadeAt = 0.0, nextGrenadeCheck = 0.0;
            double grenadePrepUntil = 0.0;   // > 0 while the soldier stops to prepare the throw
            float grenadeTarget[3]{};
            // One-shot full-body clip (jumping down from the truck bed).
            char oneShotClip[32]{};
            double oneShotUntil = 0.0;
            // Vault over low cover (sandbags, low crates): the actor is carried across on an arc
            // while the retargeted vault clip plays.
            double vaultStart = 0.0, vaultUntil = 0.0, nextVaultAt = 0.0;
            float vaultFrom[3]{}, vaultTo[3]{};
            bool fledUnarmed = false;     // threw the weapon away when morale broke
            uint32_t meleeTargetUid = 0;  // hand-to-hand opponent; the fight lasts until one is dead
            bool navWantWaypoint = false; // the Havok search failed: ask the waypoint graph for a leg
            int navFailStreak = 0;        // consecutive failed navmesh queries for the submitted goal
            double navDirectUntil = 0.0;  // keep a direct goal to navDirectGoal until then
            float navDirectGoal[3]{};
            double coverDriftSince = 0.0;
            bool surrenderRolled = false;
            bool hasFleeGoal = false;
            float fleeGoal[3]{};
            float fleeThreatOrigin[3]{};
            double nextPanicSprayAt = 0.0;
            double panicSprayUntil = 0.0;

            // Downed & Medic
            bool downed = false;
            bool treated = false;
            double downedAt = 0.0;
            double bleedoutAt = 0.0;
            bool downedCrawled = false;
            double downedCrawlStart = 0.0;
            double downedCrawlUntil = 0.0;
            double nextGroanAt = 0.0;
            uint32_t medicUid = 0;       // on patient: who is treating me
            uint32_t patientUid = 0;     // on medic: who I am treating
            double medicAssignedAt = 0.0;
            bool medicTreating = false;
            double medicTreatStart = 0.0;
            bool medicBuddyLift = false;

            // Prone & Bipod
            PronePhase pronePhase = PRONE_NONE;
            double proneAt = 0.0;
            double lastProneAt = -100.0;
            double pronePhaseUntil = 0.0;
            double nextProneCheck = 0.0;
            bool pronePinned = false;
            double stationarySince = 0.0;
            bool bipodBraced = false;

            // Weapon switching & AT Launcher & Burst tracking
            WeaponSlot activeSlot = SLOT_PRIMARY;
            double nextSwitchAt = 0.0;
            int rocketsLeft = 2;
            bool launching = false;
            double launchStartAt = 0.0;
            double launchReadyAt = 0.0;
            double launchHoldUntil = 0.0;
            double nextLauncherCheck = 0.0;
            double nextLauncherUse = 0.0;
            int burstShots = 0;
            double lastShotAt = -100.0;
            bool blindFiring = false;
            bool coverFiring = false;
            bool allowFiring = true;

            // Squad tactical role & CQB
            SquadRole sqRole = SQROLE_NONE;
            bool hasSquadGoal = false;
            float squadGoal[3]{};
            bool inCqbTeam = false;
            bool cqbOutside = false;
            float cqbGoal[3]{};
            float cqbLook[3]{};
            bool cqbReleased = false;
            bool cqbAtGoal = false;
            bool cqbLowReady = false;

            // RVB Emplacement
            int rvbGunId = -1;       // mounted emplacement id
            int rvbClaimId = -1;     // approaching emplacement id
            int rvbPostId = -1;      // assigned post emplacement id
            double rvbClaimAt = 0.0;
            double rvbCooldown = 0.0;
            double nextRvbScan = 0.0;

            // Bark & pose animation
            double nextBarkAt = 0.0;
            double lastHurtAt = -100.0;
            PoseRequest pose;

            // Close-quarters hand-to-hand melee mode (unequip gun & brawl like street thugs!)
            bool inMelee = false;
            bool weaponUnequipped = false;
            double meleeSince = 0.0;
            double meleeFarSince = 0.0;

            // Native Sleeping Dogs Havok AI navmesh & TIF tactical navigation state
            bool navActive = false;
            bool navOnMesh = false;
            bool navNeedClear = false;
            bool navUsingNativeAnim = true;
            uint32_t navMeshUid = 0;
            unsigned navWaypoints = 0;
            float navSubmittedGoal[3]{};
            double navSubmitAt = -100.0;
            float navLastDir[3]{};
            float navLastSpeed = 0.f;
            float spawnPos[3]{};
            float moveTrackPos[2]{};
            double moveTrackAt = 0.0;
            float actualMoveSpeed = 0.f;
            float stalledMoveSec = 0.f;
            double nextNativeLocomotion = 0.0;
            IncheonArmedPace nativeArmedPace = IncheonArmedPace::Inactive;
            float totalMoved = 0.f;
            struct FailedNavGoal { float pos[3]; double time; };
            std::vector<FailedNavGoal> failedNavGoals;

            // Magazine model (TIF W.StartReload). The engine weapon is not asked; this only
            // decides when the soldier pauses to reload. magSize 0 = not initialised yet.
            int magSize = 0, magAmmo = 0;
            double reloadUntil = 0.0;
            // Covering burst on starting a run (TIF W.CoveringBurst).
            double nextCoverFireAt = 0.0, coverFireUntil = 0.0;
            int coverFireShots = 0;
            uint32_t coverFireTargetUid = 0;
            // Friendly in the line of fire (TIF ally_in_line) and periodic lateral shift.
            double lowReadyUntil = 0.0, ffBlockedAt = -100.0, nextShiftAt = 0.0, shiftUntil = 0.0;
            uint32_t ffBlockerUid = 0;
            // Cover peeking while the contact is unseen (TIF CB.Update "peek").
            double covPeekUntil = 0.0, covNextPeek = 0.0;
            // Coordinated search (TIF S.Plan): planned by the squad, overwatch point for one member.
            bool searchAssigned = false;
            float searchWatch[3]{};
            double searchNextLook = 0.0;
        };

        struct Doorway
        {
            float center[3]{};
            float normal[3]{}; // points inward
            float width = 1.2f;
        };

        struct CqbState
        {
            bool active = false;
            CqbPhase phase = CQB_NONE;
            Doorway door;
            float targetPos[3]{};
            float roomCenter[3]{};
            float entryPts[4][3]{};
            float stackPts[4][3]{};
            std::vector<uint32_t> team;
            std::vector<uint32_t> outside;
            double startedAt = 0.0;
            double phaseAt = 0.0;
            double settledAt = 0.0;
            double nextReleaseAt = 0.0;
            size_t releasedCount = 0;
            double quietSince = 0.0;
            int roomsCleared = 0;
            std::vector<std::array<float, 3>> clearedCenters;
            OrderKind prevOrder = ORD_FREE;
        };

        struct Squad
        {
            int id = 0;
            bool allied = false;
            bool playerLed = false;
            bool fromIncheon = false;
            uint32_t leaderUid = 0;
            std::vector<uint32_t> members;
            int peakSize = 0;

            OrderKind order = ORD_FREE;
            Formation formation = FORM_WEDGE;
            float orderPos[3]{};
            float orderYaw = 0.f;
            double orderTime = 0.0;
            bool advanceSlowed = false;

            // Patrol breadcrumb trail
            std::vector<std::array<float, 3>> trail;
            std::vector<std::array<float, 3>> patrolRoute;
            size_t patrolIdx = 0;
            double patrolPauseUntil = 0.0;
            bool patrolIdxSet = false;      // first leg starts at the nearest route point
            float patrolLookYaw = 0.f;
            uint32_t trailLeaderUid = 0;    // trail is reset when the leader changes

            // Squad combat tactics
            TacticKind tactic = TAC_NONE;
            double tacticAt = 0.0;
            int movingGroup = 1; // 0 = A (base), 1 = B (maneuver)
            float tacticGoal[3]{};
            float threatAnchor[3]{};
            double threatStillSince = 0.0;
            double nextFlankAt = 0.0;
            double nextWithdrawAt = 0.0;
            double withdrawHoldUntil = 0.0;
            OrderKind preWithdrawOrder = ORD_FREE;
            double nextDownAt = 0.0;
            double nextLauncherAt = 0.0;
            double nextGrenadeAt = 0.0;
            double nextBackupRadioAt = 0.0;
            double lastContactAt = -100.0;
            double lastSpeechAt = -100.0;

            // Shared knowledge
            std::unordered_map<uint32_t, Contact> knowledge;
            CqbState cqb;
        };

        // RVB Emplacement (DShK 12.7mm Tripod, 3837713627 specs)
        struct Emplacement
        {
            int id = 0;
            uint32_t propUid = 0;
            float pos[3]{};
            float baseYaw = 0.f;
            float yaw = 0.f;     // current turret yaw (world rad)
            float pitch = 0.f;   // current pitch (rad, -35..+35 deg)
            int ammo = 50;
            int spares = 6;
            bool reloading = false;
            double reloadEnd = 0.0;
            double nextShot = 0.0;
            double burstUntil = 0.0;
            double burstPauseUntil = 0.0;
            bool burstActive = false;
            double jitterAt = 0.0;
            float jitter[3]{};
            double outOfArcSince = 0.0;
            double quietSince = 0.0;
            uint32_t gunnerUid = 0;   // AI soldier uid, or 0
            uint32_t postedGunnerUid = 0;
            bool playerMounted = false;
            bool fromIncheon = false;
            uint32_t claimedBy = 0;
            float aimPos[3]{};
            bool hasAim = false;
            int yawBone = -1;
            int pitchBone = -1;
        };

        struct PendingSpawn
        {
            std::string charSet;
            std::string wepSet;
            qMatrix44 xf{};
            void* cSet = nullptr;
            void* wSet = nullptr;
            Role role = ROLE_RIFLEMAN;
            bool allied = false;
            int squadId = 0;
            bool isEmplacement = false;
            bool fromIncheon = false;
            uint32_t postedGunnerUid = 0;
            float baseYaw = 0.f;
            int frames = 0;
        };

        struct RadioRelay
        {
            int toSquadId = 0;
            Contact contact;
            double arriveAt = 0.0;
        };

        static double gSimNow = 0.0;

        // ---- Active World Pedestrian Tracker (populated from HookEscortPhysics for civilian/police perception) ----
        struct WorldActor
        {
            uint32_t uid = 0;
            void* ptr = nullptr;
            uint32_t faction = 0;
            double seenAt = -100.0;
        };
        static SRWLOCK gWorldLock = SRWLOCK_INIT;
        static WorldActor gWorldActors[128]{};

        static void TrackWorldActor(void* actor)
        {
            if (!actor || actor == LocalPlayer() || !IsLivingSimObject(actor)) return;
            const uint32_t uid = Rd<uint32_t>(actor, 0x48);
            if (!uid) return;
            const double now = gSimNow;
            AcquireSRWLockExclusive(&gWorldLock);
            int emptyIdx = -1, oldestIdx = 0;
            double oldestT = 1e18;
            for (int i = 0; i < 128; ++i) {
                if (gWorldActors[i].uid == uid) {
                    gWorldActors[i].seenAt = now;
                    ReleaseSRWLockExclusive(&gWorldLock);
                    return;
                }
                if (gWorldActors[i].uid == 0 && emptyIdx < 0) emptyIdx = i;
                if (gWorldActors[i].seenAt < oldestT) { oldestT = gWorldActors[i].seenAt; oldestIdx = i; }
            }
            const int slot = (emptyIdx >= 0) ? emptyIdx : oldestIdx;
            gWorldActors[slot] = { uid, nullptr, 0u, now };
            ReleaseSRWLockExclusive(&gWorldLock);
        }

        static void EnsureHostileFactionStandings()
        {
            if (!E.factionInst) return;
            auto* fi = reinterpret_cast<uint32_t*>(E.factionInst());
            if (!fi) return;
            auto setPair = [&](int a, int b, uint32_t ab, uint32_t ba) {
                fi[a * kNumFactions + b] = ab;
                fi[b * kNumFactions + a] = ba;
            };
            // Hostile KPA (HOSTILE_SPECIAL_1): hostile to Player, Police, Allied KPA, Triads, and ALL Civilians!
            setPair(kFactionHostileSpec1, kFactionHostileSpec1, kStandingAllied, kStandingAllied);
            setPair(kFactionHostileSpec1, kFactionPlayer, kStandingHostile, kStandingHostile);
            setPair(kFactionHostileSpec1, kFactionLaw, kStandingHostile, kStandingHostile);
            setPair(kFactionHostileSpec1, kFactionLawHostile, kStandingHostile, kStandingHostile);
            setPair(kFactionHostileSpec1, kFactionAlliedSpec1, kStandingHostile, kStandingHostile);
            setPair(kFactionHostileSpec1, kFactionAlliedSpec2, kStandingHostile, kStandingHostile);
            // Civilians & students flee in terror while hostile KPA shoot them on sight
            for (int f : { 1, kFactionInnocent, kFactionStudent, 20, 21, 22, 23 })
                setPair(kFactionHostileSpec1, f, kStandingHostile, kStandingScared);
            // Triads, bouncers, aggressive ambient peds fight back
            for (int f = 4; f <= 16; ++f)
                setPair(kFactionHostileSpec1, f, kStandingHostile, kStandingHostile);
            setPair(kFactionHostileSpec1, 19, kStandingHostile, kStandingHostile);
            // Allied KPA (ALLIED_SPECIAL_1): allied to Player, indifferent to Civilians
            setPair(kFactionAlliedSpec1, kFactionPlayer, kStandingAllied, kStandingAllied);
            setPair(kFactionAlliedSpec1, kFactionAlliedSpec1, kStandingAllied, kStandingAllied);
            setPair(kFactionAlliedSpec1, kFactionInnocent, kStandingIndifferent, kStandingIndifferent);
            setPair(kFactionAlliedSpec1, kFactionStudent, kStandingIndifferent, kStandingIndifferent);

            static bool logged = false;
            if (!logged) {
                logged = true;
                Log("infantryai: FactionInterface configured (HOSTILE_SPECIAL_1 hostile to PLAYER, LAW, ALLIED, TRIADS, and CIVILIANS)");
            }
        }

        struct AvoidZone { float pos[3]; double until; };
        static std::vector<AvoidZone> gAvoidZones; // TIF explosion/danger avoid zones (sv_move.lua)

        // ---- Global State ----
        static SRWLOCK gLock = SRWLOCK_INIT;
        static std::vector<Soldier> gSoldiers;
        static std::vector<Squad> gSquads;
        static std::vector<Emplacement> gEmplacements;
        static std::vector<PendingSpawn> gPending;
        static std::vector<RadioRelay> gRadioQueue;
        static int gNextSquadId = 1;
        static int gNextEmpId = 1;
        static unsigned gSpawnSeq = 1;
        static bool gPromptShowing = false;
        static char gHudStatus[128] = "Ready (F9 -> InfantryAI)";
        static double gHudStatusUntil = 0.0;

        static double NowSec()
        {
            static LARGE_INTEGER freq{};
            if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
            LARGE_INTEGER t{};
            QueryPerformanceCounter(&t);
            return static_cast<double>(t.QuadPart) / static_cast<double>(freq.QuadPart);
        }

        static void SetHudNotice(const char* msg, double dur = 4.0)
        {
            strcpy_s(gHudStatus, msg);
            gHudStatusUntil = gSimNow + dur;
            Log("infantryai: %s", msg);
        }

        static Soldier* FindSoldier(uint32_t uid)
        {
            for (auto& s : gSoldiers) if (s.uid == uid) return &s;
            return nullptr;
        }
        static Squad* FindSquad(int id)
        {
            for (auto& q : gSquads) if (q.id == id) return &q;
            return nullptr;
        }
        static Emplacement* FindEmplacement(int id)
        {
            for (auto& e : gEmplacements) if (e.id == id) return &e;
            return nullptr;
        }

        static float BaseMoraleOf(Role r)
        {
            return Clampf(0.65f + 0.4f * kArch[r].suppressResist, 0.5f, 0.95f);
        }

        static float EyeHeightOf(Stance st)
        {
            return st == STANCE_PRONE ? (16.f * kU) : (st == STANCE_CROUCH ? (40.f * kU) : (62.f * kU));
        }

        static bool IsLiveSoldier(const Soldier& s)
        {
            if (s.dead || s.downed || s.moraleState == MORALE_SURRENDERED) return false;
            void* obj = FindSimObj(s.uid);
            return obj && IsLivingSimObject(obj) && GetHealthFrac(obj) > 0.001f;
        }

        static bool IsAbleAlly(const Soldier& s)
        {
            return IsLiveSoldier(s) && s.moraleState != MORALE_BROKEN;
        }

        static bool IsHostileRelation(bool alliedA, bool alliedB) { return alliedA != alliedB; }

        static uint32_t FactionOf(void* actor)
        {
            if (const auto* props = Component(actor, kUidCharProps))
                return Rd<uint32_t>(props, kCharPropsFaction);
            return UINT32_MAX;
        }

        static bool IsIncheonHostileTarget(const Soldier& soldier, void* actor)
        {
            if (!actor || !IsLivingSimObject(actor)) return false;
            if (actor == LocalPlayer()) return !soldier.allied;
            if (const auto* other = FindSoldier(Rd<uint32_t>(actor, 0x48)))
                return IsHostileRelation(soldier.allied, other->allied) && IsLiveSoldier(*other);
            const uint32_t faction = FactionOf(actor);
            return soldier.allied ? faction == kFactionHostileSpec1 || faction == kFactionHostileSpec2
                                  : faction == kFactionAlliedSpec1 || faction == kFactionAlliedSpec2;
        }

        // =========================================================================
        // 4. WEAPON EQUIPPING & SWAPPING HELPERS
        // =========================================================================
        static bool EquipWeaponSet(void* actor, const char* weaponSetName)
        {
            if (!actor || !weaponSetName || !*weaponSetName || !E.findSet || !E.spawnPrio || !E.equip) return false;
            void* ws = E.findSet(qSymbol{ Hash32(weaponSetName) });
            if (!ws) return false;
            uint8_t* inv = Component(actor, kUidInventory);
            if (!inv) return false;
            if (E.unequip) E.unequip(inv, 0, true);
            char name[64];
            sprintf_s(name, "sdmod_ia_wep_%u", gSpawnSeq++);
            void* wso = E.spawnPrio(qSymbol{ Hash32(name) }, ws, 0, nullptr, nullptr, actor);
            if (!wso) return false;
            if (uint8_t* rb = Component(wso, kUidRigidBody); rb && E.setMotion) E.setMotion(rb, 0x100);
            return E.equip(inv, wso);
        }

        static void DropOrStripWeapon(void* actor)
        {
            if (!actor || !E.unequip) return;
            if (uint8_t* inv = Component(actor, kUidInventory)) E.unequip(inv, 0, true);
        }

        static const char* VoiceOf(const Soldier& s)
        {
            if (!s.voiceFaction.empty()) return s.voiceFaction.c_str();
            return s.allied ? "us" : "kpa";
        }

        static const char* PrimaryWeaponOf(const Soldier& s)
        {
            return !s.primaryWeaponSet.empty() ? s.primaryWeaponSet.c_str() : kArch[s.role].kpaPrimary;
        }

        static const char* SecondaryWeaponOf(const Soldier& s)
        {
            if (!s.secondaryWeaponSet.empty()) return s.secondaryWeaponSet.c_str();
            return kArch[s.role].kpaSecondary;
        }

        // Rounds per magazine of the mod's weapon sets; unknown sets get a generic rifle magazine.
        static int MagazineFor(const char* weaponSet)
        {
            if (!weaponSet) return 30;
            static const struct { const char* key; int rounds; } kMags[] = {
                { "Mosin", 5 }, { "PPSh", 71 }, { "PPS43", 35 }, { "DP27", 47 }, { "TT33", 8 },
                { "M680", 5 }, { "PTRD", 1 }, { "RPG", 1 }, { "M1Garand", 8 }, { "M1918BAR", 20 },
                { "Thompson", 30 }, { "Kar98", 5 }, { "M1911", 7 }, { "shotgun", 6 }, { "pistol", 8 }, { "smg", 32 },
            };
            for (const auto& m : kMags) if (strstr(weaponSet, m.key)) return m.rounds;
            return 30;
        }

        static void SwitchSoldierWeapon(Soldier& s, void* actor, WeaponSlot slot, double now)
        {
            if (s.activeSlot == slot || now < s.nextSwitchAt) return;
            const Archetype& a = kArch[s.role];
            const char* targetSet = PrimaryWeaponOf(s);
            if (slot == SLOT_SECONDARY && SecondaryWeaponOf(s)) targetSet = SecondaryWeaponOf(s);
            else if (slot == SLOT_LAUNCHER) {
                targetSet = (a.kpaLauncher && E.findSet && E.findSet(qSymbol{ Hash32(a.kpaLauncher) }))
                    ? a.kpaLauncher : kWepPTRD41;
            }
            if (EquipWeaponSet(actor, targetSet)) {
                s.activeSlot = slot;
                s.nextSwitchAt = now + 3.0;
                s.burstShots = 0;
                // A freshly equipped weapon comes loaded.
                s.magSize = s.magAmmo = MagazineFor(targetSet);
                s.reloadUntil = 0.0;
                if (gCfg.debugLog)
                    Log("infantryai: %s (%08X) switched to slot %d (%s)", a.label, s.uid, (int)slot, targetSet);
            }
        }

        // Behaviour telemetry, summarised every 10 s by InfantryAIFrame ("infantryai: stats").
        struct Stats {
            std::atomic<unsigned> locoIdle{0}, locoWalk{0}, locoRun{0}, locoAimHandoff{0};
            unsigned poseChanges = 0, engageOn = 0, engageOff = 0, coverSought = 0, coverReached = 0,
                coverFailed = 0, coverLeft = 0, coverDrift = 0, stuck = 0, failedGoals = 0, blockedShots = 0, assists = 0, waypointLegs = 0, vaults = 0,
                reloads = 0, coverBursts = 0, ffHolds = 0, sidesteps = 0, peeks = 0, coverSwitches = 0, searchPlans = 0, leashClamps = 0;
        };
        static Stats gStats;

        static bool Reloading(const Soldier& s) { return s.reloadUntil > 0.0; }

        // TIF W.StartReload: 2.2 s (x1.5 when panicking); no reload animation is played, the
        // soldier only withholds fire for the duration.
        static void StartReload(Soldier& s, double now)
        {
            if (Reloading(s) || s.magSize <= 0 || s.magAmmo >= s.magSize || s.activeSlot == SLOT_LAUNCHER) return;
            s.reloadUntil = now + 2.2 * (s.panic ? 1.5 : 1.0);
            s.coverFireShots = 0;
            ++gStats.reloads;
        }

        // ---- Hand grenades -------------------------------------------------------------
        // Sleeping Dogs has no hand grenade item, model or throw animation, so a grenade is a
        // prepared, timed blast: the soldier stops for the wind-up, the grenade "flies" for a
        // time that grows with the distance, then the engine's own explosion is created at the
        // (slightly scattered) landing point. It uses the RPG-7 warhead set already registered
        // by this mod (lethal to ~3.5 m, nothing beyond 8.5 m).
        struct PendingGrenade { float pos[3]; double detonateAt; uint32_t throwerUid; };
        static std::vector<PendingGrenade> gGrenades;

        // Called with gLock held: move the grenades whose fuse ran out into `due`.
        static void CollectDueGrenades(double now, std::vector<PendingGrenade>& due)
        {
            for (size_t i = 0; i < gGrenades.size();) {
                if (now < gGrenades[i].detonateAt) { ++i; continue; }
                due.push_back(gGrenades[i]);
                gGrenades.erase(gGrenades.begin() + i);
            }
        }

        // Called WITHOUT gLock: creating an explosion re-enters InfantryAIOnExplosion, which
        // takes the lock itself.
        static void ExplodeGrenades(const std::vector<PendingGrenade>& due)
        {
            static constexpr Func kCreateExplosion{"Explosion create", 0, 0x45CBB0,
                "40 57 48 83 EC 50 48 C7 44 24 40 FE FF FF FF 48"};
            // (position, explosion set uid, owner sim object, instigator, bool, bool) -> the
            // arguments the engine's weapon code passes at GOG 0x4628EC.
            using Create = void*(__fastcall*)(const float*, const uint32_t*, void*, void*, bool, bool);
            static const auto create = reinterpret_cast<Create>(Resolve(kCreateExplosion));
            static const uint32_t blast = Hash32("object-physical-explosion-SDMOD_RPG7Blast");
            if (!create) return;
            for (const auto& g : due) {
                void* thrower = FindSimObj(g.throwerUid);
                alignas(16) float at[4] = { g.pos[0], g.pos[1], g.pos[2] + 0.25f, 0.f };
                create(at, &blast, thrower && IsLivingSimObject(thrower) ? thrower : nullptr, nullptr, false, true);
                Log("infantryai: grenade detonated at %.1f %.1f %.1f", at[0], at[1], at[2]);
            }
        }

        static void ClearSoldierPoseImmediate(Soldier& s)
        {
            s.pose = {};
        }

        static void SetSoldierPose(Soldier& s, const char* clip, bool loop, bool upperOnly = false)
        {
            if (s.dead) { s.pose = {}; return; }
            if (!clip || !*clip) {
                s.pose.targetWeight = 0.f;
                return;
            }
            if (strcmp(s.pose.clip, clip) != 0) {
                ++gStats.poseChanges;
                // Smoothly cross-fade from previous clip instead of snapping in 1 frame!
                if (s.pose.clip[0] != '\0' && s.pose.currentWeight > 0.05f) {
                    strcpy_s(s.pose.prevClip, s.pose.clip);
                    s.pose.prevStartTime = s.pose.startTime;
                    s.pose.prevLoop = s.pose.loop;
                    s.pose.prevUpperOnly = s.pose.upperOnly;
                    s.pose.crossfade = 0.f;
                } else {
                    s.pose.prevClip[0] = '\0';
                    s.pose.crossfade = 1.f;
                }
                strcpy_s(s.pose.clip, clip);
                s.pose.startTime = gSimNow;
            }
            s.pose.loop = loop;
            s.pose.upperOnly = upperOnly;
            s.pose.targetWeight = 1.f;
        }

        static void ApplyAIEngagement(Soldier& s, void* actor, void* target, bool hostile, double now)
        {
            if (!actor) return;
            // A covering burst keeps the target while the branch that runs the soldier would
            // otherwise lower the weapon (sprinting to cover or to a squad goal).
            if (!(hostile && target) && now < s.coverFireUntil && s.coverFireShots > 0 && !s.downed &&
                s.moraleState < MORALE_BROKEN && !s.inMelee && !s.launching && s.grenadePrepUntil <= 0.0 &&
                !Reloading(s)) {
                for (const auto& c : s.contacts) {
                    if (c.entUid == s.coverFireTargetUid && c.entPtr) { target = c.entPtr; hostile = true; break; }
                }
            }
            const uint32_t wantUid = (hostile && target) ? Rd<uint32_t>(target, 0x48) : 0u;
            const bool wantHostile = hostile && (wantUid != 0);
            // CRITICAL: Do NOT spam SetObjective / tsSetTarget / setDesiredTgt at 10 Hz when unchanged!
            // Resetting AI targets every 100ms cancels Sleeping Dogs' native aiming/burst state machine.
            if (wantHostile == s.engagedHostile && wantUid == s.engagedTargetUid &&
                (wantUid == 0 || now - s.lastEngagePushAt < 2.5)) {
                return;
            }
            uint8_t* ai = Component(actor, kUidAIEntity);
            uint8_t* ts = Component(actor, kUidTargeting);
            if (!ai || !ts) return;
            if (wantHostile != s.engagedHostile) ++(wantHostile ? gStats.engageOn : gStats.engageOff);
            s.engagedHostile = wantHostile;
            s.engagedTargetUid = wantUid;
            s.lastEngagePushAt = now;
            ai[kAIHostility] = wantHostile ? 1 : 0;
            *reinterpret_cast<float*>(ai + kAIRange0) = 120.f;
            *reinterpret_cast<float*>(ai + kAIRange1) = 120.f;
            void* tObj = wantHostile ? target : nullptr;
            if (E.setObjective) E.setObjective(ai, wantHostile ? 1 : 0, "sdmod::InfantryAI");
            if (E.tsSetTarget) {
                E.tsSetTarget(ts, kTargetAIObject, tObj);
                E.tsSetTarget(ts, kTargetFocus, tObj);
            }
            if (E.setDesiredTgt) {
                if (uint8_t* atk = Component(actor, kUidAttackTarget))
                    E.setDesiredTgt(atk, kTargetFocus, tObj);
            }
        }

        // =========================================================================
        // 5. MORALE SYSTEM (Exact sv_morale.lua)
        // =========================================================================
        static void AddMorale(Soldier& s, float delta)
        {
            if (!gCfg.moraleEnabled || s.moraleState == MORALE_SURRENDERED) return;
            if (delta < 0.f) delta *= s.moraleScale;
            s.morale = Clampf(s.morale + delta, 0.f, 1.f);
        }

        static float SquadAverageMorale(const Squad& sq)
        {
            float sum = 0.f; int n = 0;
            for (uint32_t uid : sq.members) {
                if (auto* s = FindSoldier(uid); s && IsLiveSoldier(*s)) { sum += s->morale; ++n; }
            }
            return n > 0 ? sum / n : 1.0f;
        }

        static void UpdateMoraleTick(double dt, double now)
        {
            if (!gCfg.moraleEnabled) return;
            for (auto& s : gSoldiers) {
                if (s.moraleState == MORALE_SURRENDERED || s.downed) continue;
                void* actor = FindSimObj(s.uid);
                if (!actor || !IsLivingSimObject(actor)) continue;
                const Archetype& arch = kArch[s.role];

                // Suppression morale drain: -(supp - 0.4) * 0.06 * (1 - resist)
                if (s.supp > 0.4f) {
                    AddMorale(s, -(s.supp - 0.4f) * 0.06f * (1.f - arch.suppressResist) * static_cast<float>(dt));
                }

                // Outnumbered drain: known recent ARMED combatants > members * 1.5 (never count fleeing civilians!)
                if (auto* sq = FindSquad(s.squadId)) {
                    int aliveMembers = 0, recentEnemies = 0;
                    for (uint32_t uid : sq->members)
                        if (auto* m = FindSoldier(uid); m && IsLiveSoldier(*m)) ++aliveMembers;
                    for (const auto& kv : sq->knowledge) {
                        if (!kv.second.isCombatant) continue;
                        if (now - (std::max)(kv.second.seenAt, kv.second.heardAt) < 10.0) ++recentEnemies;
                    }
                    if (aliveMembers > 0 && recentEnemies > static_cast<int>(ceilf(aliveMembers * 1.5f))) {
                        AddMorale(s, -0.012f * static_cast<float>(dt));
                    }
                }

                // Quiet recovery: +0.04/s (+0.07/s within 600u = 15.24m of living squad leader).
                // TIF's 0.02/0.035 assumed short skirmishes; in a long island battle a soldier
                // that broke once stayed useless for most of a minute.
                if (s.supp < 0.1f && now - s.lastHurtAt > 5.0) {
                    float rate = 0.04f;
                    if (auto* sq = FindSquad(s.squadId); sq && sq->leaderUid && sq->leaderUid != s.uid) {
                        if (auto* ld = FindSoldier(sq->leaderUid); ld && IsLiveSoldier(*ld)) {
                            float pA[3], pB[3];
                            if (GetPos(actor, pA) && GetPos(FindSimObj(ld->uid), pB) && Dist2D(pA, pB) < 600.f * kU)
                                rate = 0.07f;
                        }
                    }
                    const float base = BaseMoraleOf(s.role);
                    if (s.morale < base) s.morale = (std::min)(base, s.morale + rate * static_cast<float>(dt));
                }

                // State transitions (SHAKEN=0.45, BROKEN=0.20, RECOVER=0.35, min broken 12s)
                const MoraleState prev = s.moraleState;
                if (s.moraleState == MORALE_STEADY) {
                    if (s.morale < 0.45f) { s.moraleState = MORALE_SHAKEN; s.moraleSince = now; }
                } else if (s.moraleState == MORALE_SHAKEN) {
                    if (s.morale < 0.20f) { s.moraleState = MORALE_BROKEN; s.moraleSince = now; }
                    else if (s.morale > 0.50f) { s.moraleState = MORALE_STEADY; s.moraleSince = now; }
                } else if (s.moraleState == MORALE_BROKEN) {
                    if (s.morale > 0.35f && now - s.moraleSince > 12.0) {
                        s.moraleState = (s.morale > 0.45f) ? MORALE_STEADY : MORALE_SHAKEN;
                        s.moraleSince = now;
                        s.panic = false;
                        s.hasFleeGoal = false;
                    }
                }
                if (s.moraleState != prev) {
                    if (s.moraleState == MORALE_BROKEN) {
                        s.panic = true;
                        s.covPhase = COV_NONE;
                        if (Rand01() < 0.6f) PlayIncheonCombatBark(VoiceOf(s), "pain", actor);
                        Log("infantryai: %s (%08X) MORALE BROKEN (%.2f) -> panicking/retreating", arch.label, s.uid, s.morale);
                    } else if (prev == MORALE_BROKEN) {
                        Log("infantryai: %s (%08X) morale recovered to %s (%.2f)", arch.label, s.uid,
                            s.moraleState == MORALE_STEADY ? "STEADY" : "SHAKEN", s.morale);
                    }
                }
            }
        }

        // =========================================================================
        // 6. SUPPRESSION SYSTEM (Exact sv_suppression.lua)
        // =========================================================================
        static void AddSuppression(Soldier& s, float amount, const float srcPos[3], void* shooter, double now)
        {
            if (s.downed || s.moraleState == MORALE_SURRENDERED) return;
            const float resist = kArch[s.role].suppressResist;
            const float before = s.supp;
            s.supp = Clampf(before + amount * (1.f - resist), 0.f, 1.f);
            s.suppAt = now;
            if (before < 0.45f && s.supp >= 0.45f && Rand01() < 0.5f) {
                if (void* actor = FindSimObj(s.uid)) PlayIncheonCombatBark(VoiceOf(s), "combat", actor);
            }
            // Confirm suppressed-from contact (P.OnSuppressed)
            if (srcPos && (!s.fromIncheon || !IncheonSessionActive() || IsIncheonHostileTarget(s, shooter))) {
                uint32_t shooterUid = shooter ? Rd<uint32_t>(shooter, 0x48) : 0xCAFEBABEu;
                bool found = false;
                for (auto& c : s.contacts) {
                    if (c.entUid == shooterUid) {
                        c.confirmed = true;
                        if (!c.visible) {
                            const float ang = RandRange(0.f, 2.f * kPi);
                            const float unc = Clampf(1.5f + Rand01() * 3.0f, 60*kU, 400*kU);
                            c.pos[0] = srcPos[0] + cosf(ang) * unc;
                            c.pos[1] = srcPos[1] + sinf(ang) * unc;
                            c.pos[2] = srcPos[2];
                            c.heardAt = now;
                            c.source = 3;
                        }
                        found = true;
                        break;
                    }
                }
                if (!found && shooter) {
                    Contact c;
                    c.entUid = shooterUid;
                    c.entPtr = shooter;
                    c.isPlayer = (shooter == LocalPlayer());
                    c.isCombatant = true; // anyone firing/suppressing us is an armed combatant!
                    c.confirmed = true;
                    c.pos[0] = srcPos[0]; c.pos[1] = srcPos[1]; c.pos[2] = srcPos[2];
                    c.heardAt = now;
                    c.source = 3;
                    s.contacts.push_back(c);
                }
                // If an armed attacker shoots/suppresses us while we were locked on a civilian, immediately unlock so we return fire!
                if (shooter && s.lockedTargetUid != shooterUid) {
                    for (const auto& ex : s.contacts) {
                        if (ex.entUid == s.lockedTargetUid && !ex.isCombatant) {
                            s.targetLockUntil = 0.0;
                            break;
                        }
                    }
                }
            }
        }

        // =========================================================================
        // 7. COVER DISCOVERY & SCORING (Exact sv_cover.lua + sv_cover_behave.lua)
        // =========================================================================
        static bool CoverStillGood(const CoverSpot& pt, const float threat[3])
        {
            if (!pt.valid) return false;
            const float dx = threat[0] - pt.pos[0], dy = threat[1] - pt.pos[1];
            const float d = std::hypot(dx, dy);
            if (d < 0.5f) return false;
            const float dirX = dx / d, dirY = dy / d;
            if (pt.normal[0] * (-dirX) + pt.normal[1] * (-dirY) < 0.25f) return false;
            const float from[3] = { threat[0], threat[1], threat[2] + 60.f * kU };
            const float to[3]   = { pt.pos[0], pt.pos[1], pt.pos[2] + (pt.high ? 56.f : 26.f) * kU };
            return LineBlocked(from, to, true);
        }

        static bool EvaluateCoverProbe(const float probe[3], const float threat[3], CoverSpot& out)
        {
            const float dx = threat[0] - probe[0], dy = threat[1] - probe[1];
            const float dist = std::hypot(dx, dy);
            if (dist < 2.5f) return false;
            const float dirX = dx / dist, dirY = dy / dist;

            // Step 1: Wall trace 90u (2.29m) toward threat at WAIST (30u) or CHEST (44u)
            RayHit wall;
            for (float zh : { 30.f * kU, 44.f * kU }) {
                const float a[3] = { probe[0], probe[1], probe[2] + zh };
                const float b[3] = { probe[0] + dirX * (90.f * kU), probe[1] + dirY * (90.f * kU), probe[2] + zh };
                wall = CastRay(a, b, 19, true);
                if (wall.hit && fabsf(wall.normal[2]) <= 0.55f) break;
                wall.hit = false;
            }
            if (!wall.hit) return false;
            const float nLen = std::hypot(wall.normal[0], wall.normal[1]);
            if (nLen < 0.2f) return false;
            const float nx = wall.normal[0] / nLen, ny = wall.normal[1] / nLen;
            if (nx * (-dirX) + ny * (-dirY) < 0.35f) return false;

            // Step 2: Origin HUG = 20u (0.51m) back from wall, grounded & snapped onto native Sleeping Dogs Havok navmesh
            float origin[3] = { wall.pos[0] + nx * (20.f * kU), wall.pos[1] + ny * (20.f * kU), probe[2] };
            float gz = origin[2];
            if (!GroundZ(origin, gz) || fabsf(gz - probe[2]) > 2.0f) return false;
            origin[2] = gz;
            // Validate & snap cover spot onto native Havok AI navmesh so it is always reachable
            if (!SnapToNativeNavMesh(origin, 1.5f) || fabsf(origin[2] - gz) > 0.40f) return false;

            // Step 3: Height classification (HEAD 60u / CHEST 44u)
            const float backDist = 44.f * kU;
            auto checkBack = [&](float zOff, float latX, float latY) {
                const float a[3] = { origin[0] + latX, origin[1] + latY, origin[2] + zOff };
                const float b[3] = { a[0] - nx * backDist, a[1] - ny * backDist, a[2] };
                return CastRay(a, b, 19, true).hit;
            };
            const bool isHigh = checkBack(60.f * kU, 0.f, 0.f);
            const bool isMid  = !isHigh && checkBack(44.f * kU, 0.f, 0.f);

            // Step 4: Protection check from threat eye (+60u)
            const float thEye[3] = { threat[0], threat[1], threat[2] + 60.f * kU };
            const float protPt[3] = { origin[0], origin[1], origin[2] + (isHigh ? 56.f : 26.f) * kU };
            if (LineBlockedCheck(thEye, protPt, true) != 1) return false;

            // Step 5: Corner edges (EDGE_STEP = 36u = 0.91m) & shootability
            const float tLx =  ny, tLy = -nx; // left tangent
            const float tRx = -ny, tRy =  nx; // right tangent
            const float eZ = (isHigh ? 60.f : 30.f) * kU;
            const float eStep = 36.f * kU;
            const bool edgeL = !checkBack(eZ, tLx * eStep, tLy * eStep);
            const bool edgeR = !checkBack(eZ, tRx * eStep, tRy * eStep);

            const float thBody[3] = { threat[0], threat[1], threat[2] + 40.f * kU };
            bool canShoot = false;
            if (!isHigh) {
                const float over[3] = { origin[0], origin[1], origin[2] + 62.f * kU };
                canShoot = !LineBlocked(over, thBody, true);
            } else {
                const float dotL = tLx * dirX + tLy * dirY;
                const float dotR = tRx * dirX + tRy * dirY;
                auto trySide = [&](bool hasEdge, float tx, float ty) {
                    if (!hasEdge || gTraceBudget < 2) return false;
                    float foot[3] = {origin[0] + tx * (40.f * kU), origin[1] + ty * (40.f * kU), origin[2]};
                    float floor = foot[2];
                    if (!GroundZ(foot, floor) || fabsf(floor - origin[2]) > 0.35f) return false;
                    foot[2] = floor;
                    const float peek[3] = {foot[0], foot[1], foot[2] + 60.f * kU};
                    const float hide[3] = {origin[0], origin[1], origin[2] + 40.f * kU};
                    const float step[3] = {foot[0], foot[1], foot[2] + 40.f * kU};
                    if (CastRay(hide, step, 19, true).hit || LineBlocked(peek, thBody, true)) return false;
                    memcpy(out.peekPos, foot, sizeof(out.peekPos));
                    return true;
                };
                canShoot = dotL >= dotR ? trySide(edgeL, tLx, tLy) || trySide(edgeR, tRx, tRy)
                                       : trySide(edgeR, tRx, tRy) || trySide(edgeL, tLx, tLy);
            }

            out.valid = true;
            memcpy(out.pos, origin, sizeof(origin));
            out.normal[0] = nx; out.normal[1] = ny; out.normal[2] = 0.f;
            out.high = isHigh; out.mid = isMid;
            out.edgeL = edgeL; out.edgeR = edgeR;
            out.canShoot = canShoot;
            return true;
        }

        static bool EvaluateSandbagCover(const float* approach, const float* threat, CoverSpot& out)
        {
            float foot[3]{approach[0], approach[1], approach[2]};
            float ground = foot[2];
            if (!GroundZ(foot, ground) || fabsf(ground - foot[2]) > .6f) return false;
            foot[2] = ground;
            if (!SnapToNativeNavMesh(foot, .65f) || fabsf(foot[2] - ground) > .40f ||
                Dist2D(foot, approach) > .6f) return false;

            const float dx = foot[0] - threat[0], dy = foot[1] - threat[1];
            const float range = std::hypot(dx, dy);
            if (range < 2.5f) return false;
            const float low[] = {foot[0], foot[1], foot[2] + 26.f * kU};
            const float front[] = {low[0] - dx / range * 2.f, low[1] - dy / range * 2.f, low[2]};
            if (!CastRay(low, front, 19, true).hit) return false;
            const float threatEye[] = {threat[0], threat[1], threat[2] + 60.f * kU};
            if (LineBlockedCheck(threatEye, low, true) != 1) return false;

            const float peek[] = {foot[0], foot[1], foot[2] + 62.f * kU};
            const float threatBody[] = {threat[0], threat[1], threat[2] + 40.f * kU};
            out.valid = out.sandbag = true;
            memcpy(out.pos, foot, sizeof(foot));
            out.normal[0] = dx / range;
            out.normal[1] = dy / range;
            out.canShoot = !LineBlocked(peek, threatBody, true);
            return true;
        }

        // TIF SQ.Leash: a squad on HOLD stays within 550u of the order position, a squad on
        // FOLLOW/REGROUP within 900u of its leader (the leader itself is not leashed).
        static bool SquadLeash(const Soldier& s, float center[3], float& radius)
        {
            const Squad* sq = FindSquad(s.squadId);
            if (!sq) return false;
            if (sq->order == ORD_HOLD) {
                memcpy(center, sq->orderPos, 12);
                radius = 550.f * kU;
                return true;
            }
            if (sq->order == ORD_FOLLOW || sq->order == ORD_REGROUP) {
                if (!sq->playerLed && sq->leaderUid == s.uid) return false;
                void* lead = sq->playerLed ? LocalPlayer() : FindSimObj(sq->leaderUid);
                if (!lead || !IsLivingSimObject(lead) || !GetPos(lead, center)) return false;
                radius = 900.f * kU;
                return true;
            }
            return false;
        }

        // TIF M.SetGoal: a combat goal outside the leash is pulled back to 0.9 R on the same bearing.
        static void ClampToLeash(const Soldier& s, float goal[3])
        {
            float c[3], r = 0.f;
            if (!SquadLeash(s, c, r)) return;
            const float dx = goal[0] - c[0], dy = goal[1] - c[1];
            const float d = std::hypot(dx, dy);
            if (d <= r || d < 0.01f) return;
            goal[0] = c[0] + dx / d * r * 0.9f;
            goal[1] = c[1] + dy / d * r * 0.9f;
            goal[2] = c[2];
            GroundZ(goal, goal[2]);
            ++gStats.leashClamps;
        }

        static bool FindBestCover(const Soldier& s, const float origin[3], const float threat[3],
            const float* searchCenter, float radius, float maxTravel, double now, CoverSpot& bestOut)
        {
            const float* center = searchCenter ? searchCenter : origin;
            // TIF CB.Seek: search around the leash centre once the soldier is beyond 0.6 R of it;
            // cover outside the leash is rejected below.
            float leashC[3]{}, leashR = 0.f;
            const bool leashed = SquadLeash(s, leashC, leashR);
            if (leashed && Dist2D(origin, leashC) > leashR * 0.6f) center = leashC;
            const Archetype& arch = kArch[s.role];
            const float dxT = threat[0] - center[0], dyT = threat[1] - center[1];
            const float distT = std::hypot(dxT, dyT);
            if (distT < 1.5f) return false;
            const float baseYaw = atan2f(dyT, dxT);

            struct Probe { std::array<float, 3> pos; bool sandbag; };
            std::vector<Probe> probes;
            probes.reserve(24);
            if (s.fromIncheon) {
                for (const auto& spot : IncheonSandbagCoverSpots()) {
                    if (fabsf(spot[2] - origin[2]) > 1.5f ||
                        Dist2D(spot.data(), center) > radius ||
                        Dist2D(spot.data(), origin) > maxTravel) continue;
                    probes.push_back({spot, true});
                }
            }
            const float rayLen = (std::min)(radius, (std::max)(80.f * kU, distT - 40.f * kU));

            // Primary 12-ray fan over 200 deg (lean budget so cover searches never starve perception)
            constexpr int kRays = 12;
            for (int i = 0; i < kRays && gTraceBudget > 10; ++i) {
                const float frac = static_cast<float>(i) / (kRays - 1) - 0.5f;
                const float yaw = baseYaw + frac * (200.f * kDeg2Rad);
                const float zh = ((i & 1) == 0 ? 30.f : 44.f) * kU;
                const float a[3] = { center[0], center[1], center[2] + zh };
                const float b[3] = { center[0] + cosf(yaw) * rayLen, center[1] + sinf(yaw) * rayLen, center[2] + zh };
                const auto hit = CastRay(a, b, 19, true);
                if (!hit.hit || hit.fraction <= 0.02f || fabsf(hit.normal[2]) >= 0.55f) continue;
                const float toX = threat[0] - hit.pos[0], toY = threat[1] - hit.pos[1];
                const float toD = std::hypot(toX, toY);
                if (toD < 1.5f) continue;
                if ((hit.normal[0] * toX + hit.normal[1] * toY) / toD > 0.1f) continue;
                float pr[3] = { hit.pos[0] - (toX / toD) * (16.f * kU), hit.pos[1] - (toY / toD) * (16.f * kU), center[2] };
                // Dedup 32u (0.81m)
                bool dup = false;
                for (const auto& ep : probes) if (Dist2D(ep.pos.data(), pr) < 32.f * kU) { dup = true; break; }
                if (!dup) probes.push_back({{pr[0], pr[1], pr[2]}, false});
            }

            // Sort nearest to search center
            std::sort(probes.begin(), probes.end(), [&](const auto& a, const auto& b) {
                return Dist2D(a.pos.data(), center) < Dist2D(b.pos.data(), center);
            });

            CoverSpot best;
            best.score = -2.5f; // TIF CB.Seek minimum acceptable score
            int evaluated = 0;
            for (const auto& pr : probes) {
                if (evaluated >= 6 || gTraceBudget < 10) break;
                CoverSpot cand;
                const bool valid = pr.sandbag ? EvaluateSandbagCover(pr.pos.data(), threat, cand) :
                    EvaluateCoverProbe(pr.pos.data(), threat, cand);
                if (!valid) continue;
                ++evaluated;

                const float travel = Dist2D(origin, cand.pos);
                if (travel > maxTravel) continue;
                if (leashed && Dist2D(cand.pos, leashC) > leashR) continue;

                // Reject bad cover blacklist (64u = 1.63m)
                bool bad = false;
                for (const auto& bc : s.badCovers)
                    if (now < bc.expires && Dist2D(bc.pos, cand.pos) < 64.f * kU) { bad = true; break; }
                if (bad) continue;

                // Reject reserved exclusion (56u = 1.42m) & compute crowding (80u = 2.03m)
                bool reserved = false, crowded = false;
                for (const auto& o : gSoldiers) {
                    if (o.uid == s.uid || !IsLiveSoldier(o)) continue;
                    if (o.covPhase != COV_NONE && Dist2D(o.cov.pos, cand.pos) < 56.f * kU) { reserved = true; break; }
                    float oPos[3];
                    if (GetPos(FindSimObj(o.uid), oPos) && Dist2D(oPos, cand.pos) < 80.f * kU) crowded = true;
                }
                if (reserved) continue;

                // Exact TIF cover score formula (converted to metres)
                const float dThreat = Dist2D(cand.pos, threat);
                const float off = (std::max)(0.f, (std::max)(arch.prefRangeMin - dThreat, dThreat - arch.prefRangeMax));
                float sc = (cand.canShoot ? 3.0f : 0.3f) - off / (400.f * kU) - travel / (350.f * kU);
                if (cand.high && cand.canShoot) sc += 0.4f;
                if (cand.sandbag) sc += 1.0f;
                if (travel > 120.f * kU) {
                    const float mvX = (cand.pos[0] - origin[0]) / travel, mvY = (cand.pos[1] - origin[1]) / travel;
                    const float thX = (threat[0] - origin[0]) / (std::max)(0.1f, Dist2D(origin, threat));
                    const float thY = (threat[1] - origin[1]) / (std::max)(0.1f, Dist2D(origin, threat));
                    if (mvX * thX + mvY * thY > 0.6f) sc -= (1.f - arch.aggression) * 1.2f;
                }
                if (crowded) sc -= 2.0f;

                cand.score = sc;
                if (sc > best.score) best = cand;
            }
            if (!best.valid) return false;
            bestOut = best;
            return true;
        }

        // =========================================================================
        // 8. BUILDING DETECTION & ROOM-BY-ROOM CQB CLEARING (sv_building + sv_clear)
        // =========================================================================
        static bool IsPositionIndoor(const float pos[3])
        {
            const float a[3] = { pos[0], pos[1], pos[2] + 40.f * kU };
            const float b[3] = { pos[0], pos[1], pos[2] + 420.f * kU };
            return CastRay(a, b, 19, false).hit;
        }

        // Geometric doorway test (gap_at in sv_building.lua): walls on both sides width 24..100u + lintel overhead
        static bool ProbeDoorwayAt(const float p[3], float yaw, Doorway& out)
        {
            const float dx = cosf(yaw), dy = sinf(yaw);
            const float sx = -dy, sy = dx;
            const float base[3] = { p[0], p[1], p[2] + 48.f * kU };
            const float rMax = 72.f * kU;
            const float lEnd[3] = { base[0] + sx * rMax, base[1] + sy * rMax, base[2] };
            const float rEnd[3] = { base[0] - sx * rMax, base[1] - sy * rMax, base[2] };
            const auto hL = CastRay(base, lEnd, 19, false);
            const auto hR = CastRay(base, rEnd, 19, false);
            if (!hL.hit || !hR.hit) return false;
            const float dL = hL.fraction * rMax, dR = hR.fraction * rMax;
            const float width = dL + dR;
            if (width < 24.f * kU || width > 100.f * kU) return false;

            const float shift = (dL - dR) * 0.5f;
            float cx = p[0] + sx * shift, cy = p[1] + sy * shift, cz = p[2];
            GroundZ(p, cz);
            // Overhead lintel check (150u up) + clear passage ±20u along normal
            const float upA[3] = { cx, cy, cz + 48.f * kU };
            const float upB[3] = { cx, cy, cz + 198.f * kU };
            const auto lintel = CastRay(upA, upB, 19, false);
            if (!lintel.hit) return false;
            const float passA[3] = { cx - dx * (20.f * kU), cy - dy * (20.f * kU), cz + 48.f * kU };
            const float passB[3] = { cx + dx * (20.f * kU), cy + dy * (20.f * kU), cz + 48.f * kU };
            if (LineBlocked(passA, passB, false)) return false;

            out.center[0] = cx; out.center[1] = cy; out.center[2] = cz;
            out.normal[0] = dx; out.normal[1] = dy; out.normal[2] = 0.f;
            out.width = width;
            return true;
        }

        static bool FindNearbyDoorway(const float from[3], const float target[3],
            const std::vector<std::array<float, 3>>& skipCenters, Doorway& out)
        {
            const float dx = target[0] - from[0], dy = target[1] - from[1];
            const float dist = (std::max)(1.f, std::hypot(dx, dy));
            const float baseYaw = atan2f(dy, dx);
            // Scan along radial rays from target & midpoint looking for geometric doorways
            for (int ring = 1; ring <= 6; ++ring) {
                const float r = ring * 2.2f;
                for (int a = 0; a < 12; ++a) {
                    const float ang = baseYaw + a * (2.f * kPi / 12.f);
                    float p[3] = { from[0] + cosf(ang) * r, from[1] + sinf(ang) * r, from[2] };
                    Doorway d;
                    if (ProbeDoorwayAt(p, ang, d)) {
                        bool used = false;
                        for (const auto& sc : skipCenters)
                            if (Dist2D(sc.data(), d.center) < 3.0f) { used = true; break; }
                        if (!used) { out = d; return true; }
                    }
                }
            }
            // Fallback virtual breach threshold at target if outdoor/open compound
            float gz = target[2];
            GroundZ(target, gz);
            out.center[0] = target[0]; out.center[1] = target[1]; out.center[2] = gz;
            out.normal[0] = dx / dist; out.normal[1] = dy / dist; out.normal[2] = 0.f;
            out.width = 1.4f;
            return true;
        }

        static void PlanCqbRoom(CqbState& cq)
        {
            const Doorway& d = cq.door;
            const float ix = d.normal[0], iy = d.normal[1];
            const float sx = -iy, sy = ix; // left

            // Stack slots alternating left (+1) and right (-1) outside doorway (BLD.StackSlots)
            for (int i = 0; i < 4; ++i) {
                const float side = (i % 2 == 0) ? 1.f : -1.f;
                const int k = i / 2;
                const float lat = d.width * 0.5f + (24.f + k * 34.f) * kU;
                cq.stackPts[i][0] = d.center[0] - ix * (30.f * kU) + sx * side * lat;
                cq.stackPts[i][1] = d.center[1] - iy * (30.f * kU) + sy * side * lat;
                cq.stackPts[i][2] = d.center[2];
                GroundZ(cq.stackPts[i], cq.stackPts[i][2]);
            }

            // 4-man buttonhook / strong-wall EntryPoints (BLD.EntryPoints)
            const float start[3] = { d.center[0] + ix * (40.f * kU), d.center[1] + iy * (40.f * kU), d.center[2] + 48.f * kU };
            const float fwdEnd[3] = { start[0] + ix * (700.f * kU), start[1] + iy * (700.f * kU), start[2] };
            const auto hF = CastRay(start, fwdEnd, 19, false);
            const float depth = (std::max)(80.f * kU, (hF.hit ? hF.fraction : 1.f) * (700.f * kU));
            const float fwd = (std::min)(80.f * kU, depth * 0.5f);
            const float baseIn[3] = { d.center[0] + ix * fwd, d.center[1] + iy * fwd, start[2] };
            const float lEnd[3] = { baseIn[0] + sx * (500.f * kU), baseIn[1] + sy * (500.f * kU), baseIn[2] };
            const float rEnd[3] = { baseIn[0] - sx * (500.f * kU), baseIn[1] - sy * (500.f * kU), baseIn[2] };
            const auto hL = CastRay(baseIn, lEnd, 19, false);
            const auto hR = CastRay(baseIn, rEnd, 19, false);
            const float rl = (std::max)(30.f * kU, (hL.hit ? hL.fraction : 0.35f) * (500.f * kU) - 32.f * kU);
            const float rr = (std::max)(30.f * kU, (hR.hit ? hR.fraction : 0.35f) * (500.f * kU) - 32.f * kU);
            const float deepFwd = (std::min)(depth * 0.6f, 260.f * kU);

            // 0: near-left, 1: near-right, 2: deep-left, 3: deep-right
            cq.entryPts[0][0] = baseIn[0] + sx * rl; cq.entryPts[0][1] = baseIn[1] + sy * rl; cq.entryPts[0][2] = d.center[2];
            cq.entryPts[1][0] = baseIn[0] - sx * rr; cq.entryPts[1][1] = baseIn[1] - sy * rr; cq.entryPts[1][2] = d.center[2];
            cq.entryPts[2][0] = d.center[0] + ix * deepFwd + sx * (rl * 0.4f); cq.entryPts[2][1] = d.center[1] + iy * deepFwd + sy * (rl * 0.4f); cq.entryPts[2][2] = d.center[2];
            cq.entryPts[3][0] = d.center[0] + ix * deepFwd - sx * (rr * 0.4f); cq.entryPts[3][1] = d.center[1] + iy * deepFwd - sy * (rr * 0.4f); cq.entryPts[3][2] = d.center[2];
            for (int i = 0; i < 4; ++i) GroundZ(cq.entryPts[i], cq.entryPts[i][2]);
            cq.roomCenter[0] = d.center[0] + ix * (deepFwd * 0.65f);
            cq.roomCenter[1] = d.center[1] + iy * (deepFwd * 0.65f);
            cq.roomCenter[2] = d.center[2];
        }

        static void StartSquadCqb(Squad& sq, const float target[3], double now)
        {
            std::vector<uint32_t> candidates;
            float fromPos[3]{}; bool haveFrom = false;
            for (uint32_t uid : sq.members) {
                if (auto* s = FindSoldier(uid); s && IsAbleAlly(*s)) {
                    candidates.push_back(uid);
                    if (!haveFrom) haveFrom = GetPos(FindSimObj(uid), fromPos);
                }
            }
            if (candidates.empty() || !haveFrom) return;
            std::sort(candidates.begin(), candidates.end(), [](uint32_t a, uint32_t b) {
                auto* sa = FindSoldier(a); auto* sb = FindSoldier(b);
                return (sa ? kArch[sa->role].cqbPref : 9) < (sb ? kArch[sb->role].cqbPref : 9);
            });

            CqbState& cq = sq.cqb;
            cq = {};
            cq.active = true;
            cq.phase = CQB_STACK;
            cq.prevOrder = sq.order;
            sq.order = ORD_CLEAR;
            memcpy(cq.targetPos, target, sizeof(cq.targetPos));
            cq.startedAt = cq.phaseAt = now;
            FindNearbyDoorway(fromPos, target, cq.clearedCenters, cq.door);
            PlanCqbRoom(cq);

            for (size_t i = 0; i < candidates.size(); ++i) {
                auto* s = FindSoldier(candidates[i]);
                if (!s) continue;
                s->covPhase = COV_NONE;
                if (cq.team.size() < 4 && (kArch[s->role].cqbPref < 5 || cq.team.size() < 2)) {
                    const size_t slot = cq.team.size();
                    cq.team.push_back(s->uid);
                    s->inCqbTeam = true; s->cqbOutside = false; s->cqbReleased = false; s->cqbAtGoal = false;
                    memcpy(s->cqbGoal, cq.stackPts[slot], sizeof(s->cqbGoal));
                    memcpy(s->cqbLook, cq.door.center, sizeof(s->cqbLook));
                    s->cqbLowReady = (slot > 0);
                } else {
                    const size_t oi = cq.outside.size();
                    cq.outside.push_back(s->uid);
                    s->inCqbTeam = false; s->cqbOutside = true;
                    const float side = (oi % 2 == 0) ? 1.f : -1.f;
                    const float ix = cq.door.normal[0], iy = cq.door.normal[1];
                    const float sx = -iy, sy = ix;
                    s->cqbGoal[0] = cq.door.center[0] - ix * ((220.f + oi * 40.f) * kU) + sx * side * ((90.f + oi * 30.f) * kU);
                    s->cqbGoal[1] = cq.door.center[1] - iy * ((220.f + oi * 40.f) * kU) + sy * side * ((90.f + oi * 30.f) * kU);
                    s->cqbGoal[2] = cq.door.center[2];
                    GroundZ(s->cqbGoal, s->cqbGoal[2]);
                    memcpy(s->cqbLook, cq.door.center, sizeof(s->cqbLook));
                }
            }
            if (sq.allied) SetHudNotice("Squad CQB: Stacking on doorway for room-by-room clearing");
            Log("infantryai: squad %d started CQB room-by-room clearing (%zu entry, %zu overwatch)",
                sq.id, cq.team.size(), cq.outside.size());
        }

        static void EndSquadCqb(Squad& sq, const char* reason)
        {
            for (uint32_t uid : sq.members) {
                if (auto* s = FindSoldier(uid)) {
                    s->inCqbTeam = s->cqbOutside = s->cqbReleased = s->cqbAtGoal = s->cqbLowReady = false;
                }
            }
            sq.order = (sq.cqb.prevOrder == ORD_CLEAR) ? ORD_HOLD : sq.cqb.prevOrder;
            sq.cqb.active = false;
            sq.cqb.phase = CQB_NONE;
            if (sq.allied) {
                char buf[96]; sprintf_s(buf, "Squad CQB finished: %s", reason);
                SetHudNotice(buf);
            }
            Log("infantryai: squad %d CQB ended (%s, %d rooms cleared)", sq.id, reason, sq.cqb.roomsCleared);
        }

        static void TickSquadCqb(Squad& sq, double now)
        {
            CqbState& cq = sq.cqb;
            if (!cq.active) return;
            if (now - cq.startedAt > 180.0 || cq.team.empty()) { EndSquadCqb(sq, "timeout"); return; }

            // Prune dead/downed from entry team
            cq.team.erase(std::remove_if(cq.team.begin(), cq.team.end(), [](uint32_t uid) {
                auto* s = FindSoldier(uid); return !s || !IsAbleAlly(*s);
            }), cq.team.end());
            if (cq.team.empty()) { EndSquadCqb(sq, "entry team lost"); return; }

            if (cq.phase == CQB_STACK) {
                int ready = 0;
                for (uint32_t uid : cq.team) {
                    auto* s = FindSoldier(uid);
                    float pos[3];
                    if (s && GetPos(FindSimObj(uid), pos) && Dist2D(pos, s->cqbGoal) < 45.f * kU) {
                        s->cqbAtGoal = true;
                        ++ready;
                    }
                }
                const bool allReady = (ready == static_cast<int>(cq.team.size()));
                if (allReady && cq.settledAt == 0.0) cq.settledAt = now;
                if ((allReady && now - cq.settledAt >= 1.0) || (ready >= 1 && now - cq.phaseAt > 12.0)) {
                    // Breach! Pointman kicks/breaches doorway -> transition to ENTRY
                    cq.phase = CQB_ENTRY;
                    cq.phaseAt = now;
                    cq.releasedCount = 0;
                    cq.nextReleaseAt = now;
                    if (auto* pt = FindSoldier(cq.team[0])) {
                        if (void* obj = FindSimObj(pt->uid)) PlayIncheonCombatBark("kpa", "advance", obj);
                    }
                    Log("infantryai: squad %d CQB BREACH -> ENTRY (room #%d)", sq.id, cq.roomsCleared + 1);
                }
            } else if (cq.phase == CQB_ENTRY) {
                if (cq.releasedCount < cq.team.size() && now >= cq.nextReleaseAt) {
                    const size_t i = cq.releasedCount++;
                    cq.nextReleaseAt = now + 0.45; // ENTRY_GAP = 0.45s
                    if (auto* s = FindSoldier(cq.team[i])) {
                        s->cqbReleased = true;
                        s->cqbAtGoal = false;
                        s->cqbLowReady = false;
                        // Dynamic cross-corner buttonhook: man 0 (left stack) -> right corner (1), man 1 (right stack) -> left corner (0), men 2/3 -> deep corners
                        const size_t ptIdx = (i == 0) ? 1 : (i == 1 ? 0 : (std::min)(i, size_t(3)));
                        memcpy(s->cqbGoal, cq.entryPts[ptIdx], sizeof(s->cqbGoal));
                        memcpy(s->cqbLook, cq.roomCenter, sizeof(s->cqbLook));
                    }
                }
                if (cq.releasedCount >= cq.team.size()) {
                    cq.phase = CQB_HOLD;
                    cq.phaseAt = now;
                    cq.quietSince = now;
                }
            } else if (cq.phase == CQB_HOLD) {
                int inPos = 0;
                bool seesEnemy = false;
                for (uint32_t uid : cq.team) {
                    auto* s = FindSoldier(uid);
                    if (!s) continue;
                    float pos[3];
                    if (GetPos(FindSimObj(uid), pos) && Dist2D(pos, s->cqbGoal) < 60.f * kU) {
                        s->cqbAtGoal = true;
                        ++inPos;
                    }
                    for (const auto& c : s->contacts) if (c.confirmed && c.visible) seesEnemy = true;
                }
                if (seesEnemy) cq.quietSince = now;
                if ((inPos == static_cast<int>(cq.team.size()) || now - cq.phaseAt > 5.0) && now - cq.quietSince >= 1.0) {
                    ++cq.roomsCleared;
                    cq.clearedCenters.push_back({ cq.roomCenter[0], cq.roomCenter[1], cq.roomCenter[2] });
                    if (cq.roomsCleared >= 10) {
                        EndSquadCqb(sq, "max rooms cleared");
                        return;
                    }
                    // Look for next adjoining uncleared doorway inside the building
                    Doorway nextDoor;
                    if (IsPositionIndoor(cq.roomCenter) &&
                        FindNearbyDoorway(cq.roomCenter, cq.targetPos, cq.clearedCenters, nextDoor) &&
                        Dist2D(nextDoor.center, cq.door.center) > 2.5f &&
                        Dist2D(nextDoor.center, cq.roomCenter) < 15.0f) {
                        cq.door = nextDoor;
                        PlanCqbRoom(cq);
                        cq.phase = CQB_STACK;
                        cq.phaseAt = now;
                        cq.settledAt = 0.0;
                        for (size_t i = 0; i < cq.team.size(); ++i) {
                            if (auto* s = FindSoldier(cq.team[i])) {
                                s->cqbReleased = false; s->cqbAtGoal = false; s->cqbLowReady = (i > 0);
                                memcpy(s->cqbGoal, cq.stackPts[i], sizeof(s->cqbGoal));
                                memcpy(s->cqbLook, cq.door.center, sizeof(s->cqbLook));
                            }
                        }
                        Log("infantryai: squad %d room #%d CLEAR -> advancing to next doorway", sq.id, cq.roomsCleared);
                    } else {
                        EndSquadCqb(sq, "building clear");
                    }
                }
            }
        }

        // =========================================================================
        // 9. RVB EMPLACEMENT SYSTEM (DShK 12.7mm Tripod - 3837713627 + sv_rvb.lua)
        // =========================================================================
        static void EmplacementSeatPos(const Emplacement& e, float out[3])
        {
            // DShK seat offset (-39.86, -0.07, 1.18) in Source inches -> (-1.01m, 0, 0.03m) behind gun rotated by yaw
            const float back = 1.01f;
            out[0] = e.pos[0] - cosf(e.yaw) * back;
            out[1] = e.pos[1] - sinf(e.yaw) * back;
            out[2] = e.pos[2];
        }

        static void EmplacementMuzzle(const Emplacement& e, float pos[3], float dir[3])
        {
            const float cp = cosf(e.pitch), sp = sinf(e.pitch);
            dir[0] = cosf(e.yaw) * cp;
            dir[1] = sinf(e.yaw) * cp;
            dir[2] = sp;
            pos[0] = e.pos[0] + dir[0] * 1.15f;
            pos[1] = e.pos[1] + dir[1] * 1.15f;
            pos[2] = e.pos[2] + 1.18f + sp * 0.4f;
        }

        static bool EmplacementInArc(const Emplacement& e, const float target[3])
        {
            // DShK is 360 deg yaw, -35..+35 deg pitch
            const float d2 = Dist2D(e.pos, target);
            if (d2 < 0.5f) return false;
            const float pitch = atan2f((target[2] + 1.0f) - (e.pos[2] + 1.18f), d2);
            return fabsf(pitch) <= 35.0f * kDeg2Rad;
        }

        static bool EmplacementAllyInLine(const Emplacement& e, const float aim[3], bool shooterAllied)
        {
            float src[3], dir[3];
            EmplacementMuzzle(e, src, dir);
            const float dx = aim[0] - src[0], dy = aim[1] - src[1], dz = aim[2] - src[2];
            const float len = sqrtf(dx * dx + dy * dy + dz * dz);
            if (len < 1.f) return false;
            const float ux = dx / len, uy = dy / len, uz = dz / len;
            auto checkEnt = [&](const float p[3]) {
                const float rx = p[0] - src[0], ry = p[1] - src[1], rz = (p[2] + 1.0f) - src[2];
                const float along = rx * ux + ry * uy + rz * uz;
                if (along < 30.f * kU || along > len + 60.f * kU) return false;
                const float px = rx - ux * along, py = ry - uy * along, pz = rz - uz * along;
                const float lat = sqrtf(px * px + py * py + pz * pz);
                return lat < (40.f * kU + 0.02f * along);
            };
            if (shooterAllied) {
                float pPos[3];
                if (GetPos(LocalPlayer(), pPos) && checkEnt(pPos)) return true;
            }
            for (const auto& s : gSoldiers) {
                if (s.allied != shooterAllied || !IsLiveSoldier(s) || s.uid == e.gunnerUid) continue;
                float sPos[3];
                if (GetPos(FindSimObj(s.uid), sPos) && checkEnt(sPos)) return true;
            }
            return false;
        }

        struct MountedHit {
            uint32_t targetUid, shooterUid;
            int emplacementId;
        };

        static void FireEmplacementRound(Emplacement& e, void* shooterObj, bool shooterAllied, double now,
            std::vector<MountedHit>& hits)
        {
            if (e.reloading || e.ammo <= 0) return;
            --e.ammo;
            e.nextShot = now + (60.0 / 500.0); // 500 RPM DShK
            float muzzle[3], dir[3];
            EmplacementMuzzle(e, muzzle, dir);

            // Apply 0.35 deg mechanical spread
            const float sp = 0.35f * kDeg2Rad;
            dir[0] += RandRange(-sp, sp);
            dir[1] += RandRange(-sp, sp);
            dir[2] += RandRange(-sp, sp);
            const float dl = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (dl > 1e-4f) { dir[0] /= dl; dir[1] /= dl; dir[2] /= dl; }

            // Visual muzzle flash + Wwise DShK 12.7mm audio
            if (E.createFX) E.createFX(reinterpret_cast<void*>(Base() + kFXManager), kFxMuzzleRifle, muzzle, dir, 0, nullptr);
            if (void* prop = FindSimObj(e.propUid)) AudioPlayMountedRound("infantryai", prop);

            // Ballistic hitscan ray (127m range) + 75 heavy damage + suppression on nearby enemies
            const float end[3] = { muzzle[0] + dir[0] * 127.f, muzzle[1] + dir[1] * 127.f, muzzle[2] + dir[2] * 127.f };
            const auto hit = CastRay(muzzle, end, 19, false);
            const float hitDist = hit.hit ? hit.fraction * 127.f : 127.f;

            // Check character hits along beam (including player if hostile)
            auto tryHitActor = [&](void* targetObj, bool targetAllied) {
                if (!targetObj || targetObj == shooterObj || targetAllied == shooterAllied) return;
                if (!IsLivingSimObject(targetObj)) return;
                float tp[3];
                if (!GetPos(targetObj, tp)) return;
                const float rx = tp[0] - muzzle[0], ry = tp[1] - muzzle[1], rz = (tp[2] + 1.05f) - muzzle[2];
                const float along = rx * dir[0] + ry * dir[1] + rz * dir[2];
                if (along < 0.8f || along > hitDist + 0.5f) return;
                const float px = rx - dir[0] * along, py = ry - dir[1] * along, pz = rz - dir[2] * along;
                const float perp = sqrtf(px * px + py * py + pz * pz);
                if (perp < 0.42f) {
                    hits.push_back({Rd<uint32_t>(targetObj, 0x48), Rd<uint32_t>(shooterObj, 0x48), e.id});
                    if (E.createFX) {
                        const float bp[3] = { tp[0], tp[1], tp[2] + 1.1f };
                        E.createFX(reinterpret_cast<void*>(Base() + kFXManager), kFxBloodSpray, bp, dir, 0, nullptr);
                    }
                } else if (perp < 90.f * kU) {
                    const uint32_t tUid = Rd<uint32_t>(targetObj, 0x48);
                    if (auto* ts = FindSoldier(tUid)) {
                        AddSuppression(*ts, (1.f - perp / (90.f * kU)) * 0.24f, muzzle, shooterObj, now);
                    }
                }
            };
            for (auto& s : gSoldiers) tryHitActor(FindSimObj(s.uid), s.allied);
            if (!shooterAllied) tryHitActor(LocalPlayer(), true);

            if (e.ammo <= 0) {
                if (e.spares > 0 || gCfg.rvbInfiniteAmmo) {
                    if (e.spares > 0) --e.spares;
                    if (gCfg.rvbInfiniteAmmo && e.spares < 1) e.spares = 3;
                    e.reloading = true;
                    e.reloadEnd = now + 8.4; // RVB DShK reload = 8.4s
                }
            }
        }

        static void DismountEmplacement(Emplacement& e, double now, const char* why)
        {
            if (e.gunnerUid) {
                if (auto* s = FindSoldier(e.gunnerUid)) {
                    s->rvbGunId = -1;
                    if (s->weaponUnequipped && IsLiveSoldier(*s)) {
                        if (auto* actor = FindSimObj(s->uid)) {
                            s->weaponUnequipped = !EquipWeaponSet(actor, PrimaryWeaponOf(*s));
                            if (!s->weaponUnequipped) s->activeSlot = SLOT_PRIMARY;
                        }
                    }
                    s->rvbCooldown = now + 20.0; // R.COOLDOWN = 20s
                    SetSoldierPose(*s, nullptr, false);
                    Log("infantryai: %s (%08X) dismounted DShK #%d (%s)", kArch[s->role].label, s->uid, e.id, why);
                }
                e.gunnerUid = 0;
            }
            if (e.playerMounted) {
                e.playerMounted = false;
                SetHudNotice("Dismounted DShK 12.7mm Emplacement");
            }
            e.burstActive = false;
        }

        static void UpdateEmplacements(double dt, double now, std::vector<MountedHit>& hits)
        {
            void* player = LocalPlayer();
            float playerPos[3]{};
            const bool havePlayer = GetPos(player, playerPos);
            bool anyPrompt = false;

            static bool prevE = false;
            const bool curE = (GetAsyncKeyState('E') & 0x8000) != 0;
            const bool pressedE = curE && !prevE;
            prevE = curE;

            const bool incheonIntro = IncheonIntroActive();
            for (auto& e : gEmplacements) {
                if (e.fromIncheon && incheonIntro) continue;
                void* prop = FindSimObj(e.propUid);
                if (!prop) continue;
                GetPos(prop, e.pos);

                if (e.postedGunnerUid) {
                    if (auto* soldier = FindSoldier(e.postedGunnerUid)) {
                        if (soldier->allied || soldier->dead) {
                            e.postedGunnerUid = 0;
                        } else if (gCfg.rvbEnabled && !e.gunnerUid && !e.playerMounted && !e.claimedBy &&
                                   soldier->rvbGunId < 0 && soldier->rvbClaimId < 0 && IsAbleAlly(*soldier)) {
                            e.claimedBy = soldier->uid;
                            soldier->rvbClaimId = e.id;
                            soldier->rvbClaimAt = now;
                            soldier->rvbPostId = e.id;
                            e.postedGunnerUid = 0;
                        }
                    }
                }

                if (e.reloading && now >= e.reloadEnd) {
                    e.reloading = false;
                    e.ammo = 50;
                }

                // Player mount / dismount via E (yields AI gunner immediately, matching sv_rvb.lua PlayerUse!)
                if (havePlayer && Dist2D(playerPos, e.pos) < 2.2f) {
                    anyPrompt = true;
                    if (pressedE) {
                        if (e.playerMounted) {
                            DismountEmplacement(e, now, "player dismount");
                        } else {
                            if (e.gunnerUid) DismountEmplacement(e, now, "yielded to player");
                            e.claimedBy = 0;
                            e.playerMounted = true;
                            SetHudNotice("Mounted DShK 12.7mm HMG (LMB fire, E dismount)");
                        }
                    }
                }

                if (e.playerMounted) {
                    // Track camera aim at 80 deg/s yaw, 55 deg/s pitch
                    float eye[3], dir[3];
                    if (GetCameraRay(eye, dir)) {
                        const float wantYaw = atan2f(dir[1], dir[0]);
                        const float wantPitch = Clampf(asinf(Clampf(dir[2], -0.99f, 0.99f)), -35.f * kDeg2Rad, 35.f * kDeg2Rad);
                        const float dy = WrapAngle(wantYaw - e.yaw);
                        const float maxY = 80.f * kDeg2Rad * static_cast<float>(dt);
                        e.yaw = WrapAngle(e.yaw + Clampf(dy, -maxY, maxY));
                        const float maxP = 55.f * kDeg2Rad * static_cast<float>(dt);
                        e.pitch += Clampf(wantPitch - e.pitch, -maxP, maxP);
                    }
                    // Snap player cleanly behind grips
                    if (E.setWorldXform && player) {
                        qMatrix44 m{};
                        float seat[3]; EmplacementSeatPos(e, seat);
                        m.m[0][0] = cosf(e.yaw);  m.m[0][1] = sinf(e.yaw);
                        m.m[1][0] = -sinf(e.yaw); m.m[1][1] = cosf(e.yaw);
                        m.m[2][2] = 1.f;
                        m.m[3][0] = seat[0]; m.m[3][1] = seat[1]; m.m[3][2] = seat[2]; m.m[3][3] = 1.f;
                        if (auto* tn = Rd<void*>(player, kSimObjectTransform)) E.setWorldXform(tn, &m);
                    }
                    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) && now >= e.nextShot) {
                        FireEmplacementRound(e, player, true, now, hits);
                    }
                } else if (e.gunnerUid) {
                    auto* s = FindSoldier(e.gunnerUid);
                    void* gObj = s ? FindSimObj(s->uid) : nullptr;
                    if (!s || !gObj || !IsAbleAlly(*s) || !gCfg.rvbEnabled) {
                        DismountEmplacement(e, now, "gunner unavailable");
                        continue;
                    }
                    // Position gunner behind DShK grips + apply retargeted dshk_gunner pose
                    if (E.setWorldXform) {
                        qMatrix44 m{};
                        float seat[3]; EmplacementSeatPos(e, seat);
                        m.m[0][0] = cosf(e.yaw);  m.m[0][1] = sinf(e.yaw);
                        m.m[1][0] = -sinf(e.yaw); m.m[1][1] = cosf(e.yaw);
                        m.m[2][2] = 1.f;
                        m.m[3][0] = seat[0]; m.m[3][1] = seat[1]; m.m[3][2] = seat[2]; m.m[3][3] = 1.f;
                        if (auto* tn = Rd<void*>(gObj, kSimObjectTransform)) E.setWorldXform(tn, &m);
                    }
                    SetSoldierPose(*s, "dshk_gunner", true, false);
                    ApplyAIEngagement(*s, gObj, nullptr, false, now); // emplacement drives firing directly

                    // Primary target acquisition + ballistic lead + jitter
                    const Contact* prim = nullptr;
                    for (const auto& c : s->contacts) if (c.entUid == s->primaryUid && c.confirmed) { prim = &c; break; }
                    bool haveTarget = prim && (prim->visible || (now - (std::max)(prim->seenAt, prim->heardAt) < 4.0));
                    // The emplaced machine gun only engages inside 70 m, about where the gun and
                    // its crew can actually be seen through the fog (it used to fire from 114 m+).
                    constexpr float kEmplacementRange = 70.f;
                    if (haveTarget && Dist2D(e.pos, prim->pos) > kEmplacementRange) haveTarget = false;
                    if (!haveTarget) {
                        if (e.quietSince == 0.0) e.quietSince = now;
                        if (s->rvbPostId != e.id && now - e.quietSince > 25.0) {
                            DismountEmplacement(e, now, "quiet 25s");
                            continue;
                        }
                        e.burstActive = false;
                    } else {
                        e.quietSince = 0.0;
                        const float dist = Dist2D(e.pos, prim->pos);
                        if (!EmplacementInArc(e, prim->pos)) {
                            if (prim->visible && dist < 600.f * kU) { DismountEmplacement(e, now, "flanked"); continue; }
                            if (e.outOfArcSince == 0.0) e.outOfArcSince = now;
                            if (s->rvbPostId != e.id && now - e.outOfArcSince > 6.0) { DismountEmplacement(e, now, "out of arc"); continue; }
                            e.burstActive = false;
                        } else {
                            e.outOfArcSince = 0.0;
                            if (now >= e.jitterAt) {
                                e.jitterAt = now + 0.35;
                                const float deg = 1.2f * (kArch[s->role].spread / 2.2f) * (1.f + s->supp) * (prim->visible ? 1.f : 2.5f);
                                const float r = dist * tanf(deg * kDeg2Rad);
                                e.jitter[0] = RandRange(-r, r); e.jitter[1] = RandRange(-r, r); e.jitter[2] = RandRange(-r * 0.6f, r * 0.6f);
                            }
                            const float aim[3] = {
                                prim->pos[0] + e.jitter[0] + (prim->visible ? prim->vel[0] * (dist / 250.f) : 0.f),
                                prim->pos[1] + e.jitter[1] + (prim->visible ? prim->vel[1] * (dist / 250.f) : 0.f),
                                prim->pos[2] + 1.0f + e.jitter[2]
                            };
                            const float wantYaw = atan2f(aim[1] - e.pos[1], aim[0] - e.pos[0]);
                            const float wantPitch = Clampf(atan2f(aim[2] - (e.pos[2] + 1.18f), (std::max)(0.5f, dist)), -35.f * kDeg2Rad, 35.f * kDeg2Rad);
                            const float dy = WrapAngle(wantYaw - e.yaw);
                            const float maxY = 80.f * kDeg2Rad * static_cast<float>(dt);
                            e.yaw = WrapAngle(e.yaw + Clampf(dy, -maxY, maxY));
                            const float maxP = 55.f * kDeg2Rad * static_cast<float>(dt);
                            e.pitch += Clampf(wantPitch - e.pitch, -maxP, maxP);

                            const bool aligned = fabsf(WrapAngle(wantYaw - e.yaw)) < 3.0f * kDeg2Rad && fabsf(wantPitch - e.pitch) < 4.5f * kDeg2Rad;
                            if (aligned && !EmplacementAllyInLine(e, aim, s->allied)) {
                                if (!e.burstActive && now >= e.burstPauseUntil) {
                                    e.burstActive = true;
                                    e.burstUntil = now + RandRange(0.6f, 1.6f) * (prim->visible ? 1.f : 0.6f);
                                }
                                if (e.burstActive) {
                                    if (now < e.burstUntil) {
                                        if (now >= e.nextShot) FireEmplacementRound(e, gObj, s->allied, now, hits);
                                    } else {
                                        e.burstActive = false;
                                        e.burstPauseUntil = now + RandRange(0.5f, 1.2f);
                                    }
                                }
                            } else {
                                e.burstActive = false;
                            }
                        }
                    }
                }

                // Visually rotate the DShK prop to face current yaw
                if (E.setWorldXform) {
                    qMatrix44 m{};
                    m.m[0][0] = cosf(e.yaw);  m.m[0][1] = sinf(e.yaw);
                    m.m[1][0] = -sinf(e.yaw); m.m[1][1] = cosf(e.yaw);
                    m.m[2][2] = 1.f;
                    m.m[3][0] = e.pos[0]; m.m[3][1] = e.pos[1]; m.m[3][2] = e.pos[2]; m.m[3][3] = 1.f;
                    if (auto* tn = Rd<void*>(prop, kSimObjectTransform)) E.setWorldXform(tn, &m);
                }
            }

            if (E.actionShow && E.actionHide) {
                void* widget = *reinterpret_cast<void**>(Base() + kActionWidget);
                if (widget) {
                    if (anyPrompt && !gPromptShowing) {
                        gPromptShowing = true;
                        E.actionShow(widget, "$SDMOD_DSHK_MOUNT", 4, "");
                    } else if (!anyPrompt && gPromptShowing) {
                        gPromptShowing = false;
                        E.actionHide(widget);
                    }
                }
            }
        }

        // =========================================================================
        // 10. SQUAD FORMATIONS, ORDERS, TACTICS & RADIO (sv_squad + sv_squad_tactics + sv_radio)
        // =========================================================================
        static void FormationSlotPos(Formation f, int idx1, float spacing, const float anchor[3], float yaw, float out[3])
        {
            const int k = (idx1 + 1) / 2;
            const float side = (idx1 % 2 == 1) ? 1.f : -1.f;
            float lx = 0.f, ly = 0.f;
            switch (f) {
            case FORM_COLUMN: lx = -spacing * idx1; ly = 0.f; break;
            case FORM_LINE:   lx = -20.f * kU;      ly = side * spacing * k; break;
            case FORM_FILE:   lx = -spacing * k;    ly = side * (45.f * kU); break;
            case FORM_WEDGE:
            default:          lx = -spacing * k;    ly = side * spacing * k; break;
            }
            const float c = cosf(yaw), s = sinf(yaw);
            out[0] = anchor[0] + lx * c - ly * s;
            out[1] = anchor[1] + lx * s + ly * c;
            out[2] = anchor[2];
            GroundZ(out, out[2]);
        }

        static void ElectSquadLeader(Squad& sq)
        {
            uint32_t best = 0;
            float bestScore = -1.f;
            for (uint32_t uid : sq.members) {
                auto* s = FindSoldier(uid);
                if (!s || !IsLiveSoldier(*s)) continue;
                float hp = 0.f;
                GetHealthFrac(FindSimObj(uid), &hp, nullptr);
                const float sc = hp + (s->role == ROLE_LEADER ? 1000.f : 0.f);
                if (sc > bestScore) { bestScore = sc; best = uid; }
            }
            sq.leaderUid = best;
        }

        // TIF S.Plan (sv_search.lua): split a squad's search of the last known position. With 3+
        // searchers the best-placed marksman/support/leader takes a crouched overwatch 350-750u
        // back toward the squad with the LKP in view; the rest share distinct navmesh points
        // (>= 220u apart, up to 3 each, within 900u), the first mover starting at the LKP itself.
        static void PlanSquadSearch(Squad& sq, std::vector<Soldier*>& searchers, const float lkp[3])
        {
            if (searchers.empty()) return;
            float centre[3]{};
            int placed = 0;
            for (auto* m : searchers) {
                float p[3];
                if (!GetPos(FindSimObj(m->uid), p)) continue;
                for (int k = 0; k < 3; ++k) centre[k] += p[k];
                ++placed;
            }
            if (!placed) return;
            for (auto& c : centre) c /= static_cast<float>(placed);

            Soldier* watcher = nullptr;
            float watchAt[3]{};
            if (searchers.size() >= 3) {
                auto rank = [](Role r) { return r == ROLE_MARKSMAN ? 1 : r == ROLE_SUPPORT ? 2 : r == ROLE_LEADER ? 3 : 9; };
                for (auto* m : searchers) if (!watcher || rank(m->role) < rank(watcher->role)) watcher = m;
                const float bl = (std::max)(0.1f, Dist2D(centre, lkp));
                const float bx = (centre[0] - lkp[0]) / bl, by = (centre[1] - lkp[1]) / bl;
                const float baseAng = atan2f(by, bx);
                float bestScore = 1e30f;
                bool found = false;
                int rays = 0;
                for (int i = 0; i < 14 && rays < 6; ++i) {
                    const float ang = baseAng + RandRange(-75.f, 75.f) * kDeg2Rad;
                    const float r = RandRange(350.f, 750.f) * kU;
                    float p[3] = { lkp[0] + cosf(ang) * r, lkp[1] + sinf(ang) * r, lkp[2] };
                    if (!SnapToNativeNavMesh(p, 2.0f)) continue;
                    const float d = Dist2D(p, lkp);
                    if (d <= 350.f * kU || d >= 750.f * kU) continue;
                    if (((p[0] - lkp[0]) * bx + (p[1] - lkp[1]) * by) / d <= 0.2f) continue;
                    const float score = Dist2D(centre, p);
                    if (score >= bestScore) continue;
                    ++rays;
                    const float eye[3] = { p[0], p[1], p[2] + 60.f * kU };
                    const float at[3] = { lkp[0], lkp[1], lkp[2] + 40.f * kU };
                    if (LineBlocked(eye, at, false)) continue;
                    bestScore = score;
                    memcpy(watchAt, p, 12);
                    found = true;
                }
                if (!found) watcher = nullptr;
            }

            std::vector<Soldier*> movers;
            for (auto* m : searchers) if (m != watcher) movers.push_back(m);

            struct Cand { std::array<float, 3> p; float score; };
            std::vector<Cand> cands;
            for (int i = 0; i < 24; ++i) {
                const float ang = RandRange(0.f, 2.f * kPi);
                const float r = RandRange(160.f, 900.f) * kU;
                float p[3] = { lkp[0] + cosf(ang) * r, lkp[1] + sinf(ang) * r, lkp[2] };
                if (!SnapToNativeNavMesh(p, 2.0f) || fabsf(p[2] - lkp[2]) > 150.f * kU) continue;
                const float d = Dist2D(p, lkp);
                if (d <= 160.f * kU) continue;
                cands.push_back({ { p[0], p[1], p[2] }, Rand01() * 0.6f + (d < 500.f * kU ? 0.3f : 0.f) });
            }
            std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
            std::vector<std::array<float, 3>> picked;
            for (const auto& c : cands) {
                if (picked.size() >= movers.size() * 3) break;
                bool ok = true;
                for (const auto& q : picked) if (Dist2D(q.data(), c.p.data()) < 220.f * kU) { ok = false; break; }
                if (ok) picked.push_back(c.p);
            }

            std::vector<std::vector<std::array<float, 3>>> lists(movers.size());
            for (size_t i = 0; i < picked.size() && !movers.empty(); ++i) lists[i % movers.size()].push_back(picked[i]);
            for (size_t i = 0; i < movers.size(); ++i) {
                Soldier* m = movers[i];
                float mp[3];
                if (GetPos(FindSimObj(m->uid), mp))
                    std::sort(lists[i].begin(), lists[i].end(), [&](const auto& a, const auto& b) {
                        return Dist2D(a.data(), mp) < Dist2D(b.data(), mp);
                    });
                if (i == 0) lists[i].insert(lists[i].begin(), { lkp[0], lkp[1], lkp[2] });
                m->searchPts = std::move(lists[i]);
                m->searchIdx = 0;
                m->searchPauseUntil = 0.0;
                m->searchOverwatch = false;
                m->searchAssigned = true;
                memcpy(m->searchPos, lkp, 12);
            }
            if (watcher) {
                watcher->searchPts.clear();
                watcher->searchIdx = 0;
                watcher->searchOverwatch = true;
                watcher->searchAssigned = true;
                memcpy(watcher->searchWatch, watchAt, 12);
                memcpy(watcher->searchPos, lkp, 12);
            }
            ++gStats.searchPlans;
            Log("infantryai: squad %d search: %zu searching %zu points%s", sq.id, movers.size(), picked.size() + 1,
                watcher ? ", 1 on overwatch" : "");
        }

        static void UpdateSquadTacticsTick(double now)
        {
            // Deliver delayed inter-squad radio contacts
            for (size_t i = 0; i < gRadioQueue.size();) {
                if (now >= gRadioQueue[i].arriveAt) {
                    if (auto* sq = FindSquad(gRadioQueue[i].toSquadId)) {
                        Contact c = gRadioQueue[i].contact;
                        c.visible = false;
                        c.source = 5;
                        auto it = sq->knowledge.find(c.entUid);
                        if (it == sq->knowledge.end() || c.heardAt > it->second.heardAt + 0.5)
                            sq->knowledge[c.entUid] = c;
                    }
                    gRadioQueue.erase(gRadioQueue.begin() + i);
                } else ++i;
            }

            for (auto& sq : gSquads) {
                // Prune dead/surrendered from member list
                sq.members.erase(std::remove_if(sq.members.begin(), sq.members.end(), [](uint32_t uid) {
                    auto* s = FindSoldier(uid);
                    return !s || s->moraleState == MORALE_SURRENDERED || !FindSimObj(uid) || !IsLivingSimObject(FindSimObj(uid));
                }), sq.members.end());
                if (sq.members.empty()) continue;
                if (static_cast<int>(sq.members.size()) > sq.peakSize) sq.peakSize = static_cast<int>(sq.members.size());
                if (!sq.leaderUid || !FindSoldier(sq.leaderUid) || !IsLiveSoldier(*FindSoldier(sq.leaderUid)))
                    ElectSquadLeader(sq);

                // Prune dead or stale (>25s) entries from squad knowledge
                for (auto it = sq.knowledge.begin(); it != sq.knowledge.end();) {
                    const double t = (std::max)(it->second.seenAt, it->second.heardAt);
                    void* eObj = it->second.isPlayer ? LocalPlayer() : FindSimObj(it->first);
                    if (now - t > 25.0 || !eObj || !IsLivingSimObject(eObj)) it = sq.knowledge.erase(it);
                    else ++it;
                }

                // Sync squad knowledge to members (0.3s radio delay, armed combatants only)
                for (uint32_t uid : sq.members) {
                    auto* s = FindSoldier(uid);
                    if (!s || !IsLiveSoldier(*s)) continue;
                    for (const auto& kv : sq.knowledge) {
                        const Contact& kc = kv.second;
                        if (!kc.isCombatant) continue;
                        const double kTime = (std::max)(kc.seenAt, kc.heardAt);
                        if (now - kTime < 0.3 || now - kTime > 25.0) continue;
                        bool updated = false;
                        for (auto& mc : s->contacts) {
                            if (mc.entUid == kc.entUid) {
                                if (!mc.visible && kTime > (std::max)(mc.seenAt, mc.heardAt) + 0.25) {
                                    mc.confirmed = true;
                                    memcpy(mc.pos, kc.pos, sizeof(mc.pos));
                                    mc.heardAt = kTime;
                                    mc.baseUnc = 48.f * kU;
                                    mc.source = 5;
                                }
                                updated = true; break;
                            }
                        }
                        if (!updated) {
                            Contact nc = kc;
                            nc.visible = false;
                            nc.confirmed = true;
                            nc.baseUnc = 48.f * kU;
                            nc.source = 5;
                            s->contacts.push_back(nc);
                        }
                    }
                }

                // Post-withdraw hold expiry (30s)
                if (sq.withdrawHoldUntil > 0.0 && now >= sq.withdrawHoldUntil) {
                    sq.withdrawHoldUntil = 0.0;
                    sq.order = sq.preWithdrawOrder;
                }

                // If CQB active, tick CQB instead of open-field tactics
                if (sq.cqb.active) { TickSquadCqb(sq, now); continue; }

                // Compute centroid, engaged count, threat & fireteam split
                float centroid[3]{};
                int aliveCount = 0, engagedCount = 0, searchCount = 0;
                float avgSupp = 0.f;
                std::vector<Soldier*> groupA, groupB;
                float threatPos[3]{}; bool haveThreat = false;
                double bestThreatTime = -1e9;
                int recentEnemies = 0;

                for (const auto& kv : sq.knowledge) {
                    if (!kv.second.isCombatant) continue; // Only armed threats count for squad tactics & outnumbered checks!
                    const double t = (std::max)(kv.second.seenAt, kv.second.heardAt);
                    if (now - t < 10.0) ++recentEnemies;
                    if (t > bestThreatTime && now - t < 20.0) {
                        bestThreatTime = t;
                        memcpy(threatPos, kv.second.pos, sizeof(threatPos));
                        haveThreat = true;
                    }
                }

                for (uint32_t uid : sq.members) {
                    auto* s = FindSoldier(uid);
                    if (!s || !IsLiveSoldier(*s)) continue;
                    float p[3];
                    if (GetPos(FindSimObj(uid), p)) {
                        centroid[0] += p[0]; centroid[1] += p[1]; centroid[2] += p[2];
                        ++aliveCount;
                    }
                    avgSupp += s->supp;
                    if (s->aware == AWARE_ENGAGED || s->aware == AWARE_ALERTED) ++engagedCount;
                    if (s->aware == AWARE_SEARCHING) ++searchCount;
                    if (s->role == ROLE_SUPPORT || s->role == ROLE_MARKSMAN || s->role == ROLE_LEADER) groupA.push_back(s);
                    else if (s->role == ROLE_ASSAULT || s->role == ROLE_BREACHER) groupB.push_back(s);
                    else ((groupA.size() <= groupB.size()) ? groupA : groupB).push_back(s);
                }
                if (aliveCount > 0) { centroid[0] /= aliveCount; centroid[1] /= aliveCount; centroid[2] /= aliveCount; avgSupp /= aliveCount; }

                // Coordinated Search -> auto-CQB if >=3 searchers and LKP is indoors (sv_search.lua!)
                if (searchCount >= 3 && haveThreat && IsPositionIndoor(threatPos) && !sq.cqb.active) {
                    StartSquadCqb(sq, threatPos, now);
                    continue;
                }

                // Coordinated search: plan once a member starts a search the squad has not split yet.
                {
                    std::vector<Soldier*> searchers;
                    const Soldier* fresh = nullptr;
                    for (uint32_t uid : sq.members) {
                        auto* s = FindSoldier(uid);
                        if (!s || !IsLiveSoldier(*s) || s->aware != AWARE_SEARCHING || !s->searching) continue;
                        searchers.push_back(s);
                        if (!s->searchAssigned) fresh = s;
                    }
                    if (fresh) {
                        const float lkp[3] = { fresh->searchPos[0], fresh->searchPos[1], fresh->searchPos[2] };
                        PlanSquadSearch(sq, searchers, lkp);
                    }
                }

                if (aliveCount < 2 || engagedCount == 0 || !haveThreat) {
                    sq.tactic = TAC_NONE;
                    for (uint32_t uid : sq.members) if (auto* s = FindSoldier(uid)) { s->sqRole = SQROLE_NONE; s->hasSquadGoal = false; }
                    continue;
                }
                sq.lastContactAt = now;

                // Inter-squad radio relay (4000u = 101.6m, 2..4s delay) + backup request (40s)
                for (auto& other : gSquads) {
                    if (other.id == sq.id || other.allied != sq.allied || other.members.empty()) continue;
                    float oPos[3];
                    if (!GetPos(FindSimObj(other.members[0]), oPos) || Dist2D(centroid, oPos) > 4000.f * kU) continue;
                    for (const auto& kv : sq.knowledge) {
                        if (now - (std::max)(kv.second.seenAt, kv.second.heardAt) < 5.0) {
                            gRadioQueue.push_back({ other.id, kv.second, now + RandRange(2.0f, 4.0f) });
                        }
                    }
                    if (!sq.playerLed && now >= sq.nextBackupRadioAt) {
                        const bool losing = (aliveCount < sq.peakSize) || (SquadAverageMorale(sq) < 0.5f) || (recentEnemies > aliveCount);
                        if (losing && other.tactic == TAC_NONE && !other.cqb.active) {
                            sq.nextBackupRadioAt = now + 40.0;
                            other.order = ORD_ADVANCE;
                            memcpy(other.orderPos, threatPos, sizeof(other.orderPos));
                            Log("infantryai: squad %d radioed backup -> squad %d advancing to reinforce!", sq.id, other.id);
                        }
                    }
                }

                // Balance fireteams if either empty
                if (groupA.empty() || groupB.empty()) {
                    groupA.clear(); groupB.clear();
                    int idx = 0;
                    for (uint32_t uid : sq.members) {
                        if (auto* s = FindSoldier(uid); s && IsLiveSoldier(*s))
                            (((idx++ & 1) == 0) ? groupA : groupB).push_back(s);
                    }
                }

                // Track static threat anchor for flanking (FLANK_STILL = 8s within 150u)
                if (Dist2D(sq.threatAnchor, threatPos) > 150.f * kU) {
                    memcpy(sq.threatAnchor, threatPos, sizeof(threatPos));
                    sq.threatStillSince = now;
                }

                auto assignAllBase = [&]() {
                    for (uint32_t uid : sq.members) if (auto* s = FindSoldier(uid)) { s->sqRole = SQROLE_BASE; s->hasSquadGoal = false; }
                };

                // 1. Tactical Withdrawal (non-player-led, cooldown 60s)
                if (!sq.playerLed && sq.tactic != TAC_WITHDRAW && now >= sq.nextWithdrawAt) {
                    const bool beaten = (sq.peakSize >= 3 && aliveCount <= sq.peakSize / 2 && (recentEnemies >= aliveCount || aliveCount <= sq.peakSize / 3));
                    const bool pinned = (avgSupp > 0.8f && (aliveCount < sq.peakSize || recentEnemies > aliveCount));
                    const bool spent  = (SquadAverageMorale(sq) < 0.3f);
                    if (beaten || pinned || spent) {
                        sq.tactic = TAC_WITHDRAW;
                        sq.tacticAt = now;
                        sq.nextWithdrawAt = now + 60.0;
                        const float dx = centroid[0] - threatPos[0], dy = centroid[1] - threatPos[1];
                        const float d = (std::max)(0.5f, std::hypot(dx, dy));
                        sq.tacticGoal[0] = centroid[0] + (dx / d) * (700.f * kU);
                        sq.tacticGoal[1] = centroid[1] + (dy / d) * (700.f * kU);
                        sq.tacticGoal[2] = centroid[2];
                        GroundZ(sq.tacticGoal, sq.tacticGoal[2]);
                        Log("infantryai: squad %d TACTICAL WITHDRAWAL (beaten=%d pinned=%d spent=%d)", sq.id, beaten, pinned, spent);
                    }
                }
                if (sq.tactic == TAC_WITHDRAW) {
                    int arrived = 0;
                    for (uint32_t uid : sq.members) {
                        auto* s = FindSoldier(uid);
                        if (!s || !IsLiveSoldier(*s)) continue;
                        s->sqRole = SQROLE_MANEUVER; s->hasSquadGoal = true;
                        memcpy(s->squadGoal, sq.tacticGoal, sizeof(s->squadGoal));
                        float p[3]; if (GetPos(FindSimObj(uid), p) && Dist2D(p, sq.tacticGoal) < 220.f * kU) ++arrived;
                    }
                    if (arrived >= static_cast<int>(ceilf(aliveCount * 0.6f)) || now - sq.tacticAt > 18.0) {
                        sq.preWithdrawOrder = sq.order;
                        sq.order = ORD_HOLD;
                        memcpy(sq.orderPos, centroid, sizeof(centroid));
                        sq.withdrawHoldUntil = now + 30.0;
                        sq.tactic = TAC_HOLD;
                        assignAllBase();
                    }
                    continue;
                }

                // 2. Hold / Player-led / Small squad -> Hold
                if (sq.order == ORD_HOLD || sq.playerLed || (aliveCount < 3 && sq.order != ORD_ADVANCE)) {
                    sq.tactic = TAC_HOLD;
                    assignAllBase();
                    continue;
                }

                const float distThreat = Dist2D(centroid, threatPos);

                // 3. Flank Maneuver (>=4 members, threat still >8s, dist >500u, cooldown 25s)
                if (sq.tactic != TAC_FLANK && aliveCount >= 4 && now - sq.threatStillSince > 8.0 &&
                    now >= sq.nextFlankAt && distThreat > 500.f * kU) {
                    const float dx = (threatPos[0] - centroid[0]) / distThreat;
                    const float dy = (threatPos[1] - centroid[1]) / distThreat;
                    const float side = (Rand01() < 0.5f) ? 1.f : -1.f;
                    const float fl = 650.f * kU;
                    sq.tacticGoal[0] = threatPos[0] - dx * (fl * 0.4f) + (-dy) * side * fl;
                    sq.tacticGoal[1] = threatPos[1] - dy * (fl * 0.4f) + ( dx) * side * fl;
                    sq.tacticGoal[2] = threatPos[2];
                    GroundZ(sq.tacticGoal, sq.tacticGoal[2]);
                    sq.tactic = TAC_FLANK;
                    sq.tacticAt = now;
                    sq.nextFlankAt = now + 25.0;
                    Log("infantryai: squad %d FLANKING (%s side, %.1fm)", sq.id, side > 0 ? "left" : "right", distThreat);
                }
                if (sq.tactic == TAC_FLANK) {
                    int arrived = 0;
                    for (auto* s : groupA) { s->sqRole = SQROLE_BASE; s->hasSquadGoal = false; }
                    for (auto* s : groupB) {
                        s->sqRole = SQROLE_MANEUVER; s->hasSquadGoal = true;
                        memcpy(s->squadGoal, sq.tacticGoal, sizeof(s->squadGoal));
                        float p[3]; if (GetPos(FindSimObj(s->uid), p) && Dist2D(p, sq.tacticGoal) < 250.f * kU) ++arrived;
                    }
                    if (arrived >= static_cast<int>(ceilf(groupB.size() * 0.5f)) || now - sq.tacticAt > 21.0) {
                        sq.tactic = TAC_ENGAGE;
                        sq.tacticAt = now;
                        assignAllBase();
                    }
                    continue;
                }

                // 4. Close Engagement Hold
                if (distThreat < 450.f * kU) {
                    sq.tactic = TAC_ENGAGE;
                    assignAllBase();
                    continue;
                }

                // Advance from the moving team's own position so it can pass the covering team.
                auto advanceGoal = [&](const std::vector<Soldier*>& team) {
                    float start[3]{};
                    int positioned = 0;
                    for (const auto* member : team) {
                        float p[3];
                        if (!GetPos(FindSimObj(member->uid), p)) continue;
                        for (int axis = 0; axis < 3; ++axis) start[axis] += p[axis];
                        ++positioned;
                    }
                    if (!positioned) {
                        memcpy(sq.tacticGoal, centroid, sizeof(centroid));
                        return;
                    }
                    for (auto& axis : start) axis /= static_cast<float>(positioned);
                    const float dx = threatPos[0] - start[0], dy = threatPos[1] - start[1];
                    const float distance = std::hypot(dx, dy);
                    memcpy(sq.tacticGoal, start, sizeof(start));
                    if (distance < 1.f) return;
                    const float fraction = (std::min)(450.f * kU / distance, 0.45f);
                    float goal[3] = {start[0] + dx * fraction, start[1] + dy * fraction, start[2]};
                    if (SnapToNativeNavMesh(goal, 3.0f)) memcpy(sq.tacticGoal, goal, sizeof(goal));
                };
                if (sq.tactic != TAC_BOUND) {
                    sq.tactic = TAC_BOUND;
                    sq.tacticAt = now;
                    sq.movingGroup = 1;
                    advanceGoal(groupB);
                }
                auto& movers = (sq.movingGroup == 1) ? groupB : groupA;
                auto& baseF  = (sq.movingGroup == 1) ? groupA : groupB;
                for (auto* s : baseF) { s->sqRole = SQROLE_BASE; s->hasSquadGoal = false; }
                int arrived = 0;
                for (auto* s : movers) {
                    s->sqRole = SQROLE_MANEUVER; s->hasSquadGoal = true;
                    memcpy(s->squadGoal, sq.tacticGoal, sizeof(s->squadGoal));
                    float p[3];
                    if (GetPos(FindSimObj(s->uid), p)) {
                        if (Dist2D(p, sq.tacticGoal) < 130.f * kU ||
                            (s->covPhase != COV_NONE && s->covPhase != COV_MOVE && Dist2D(s->cov.pos, sq.tacticGoal) < 420.f * kU))
                            ++arrived;
                    }
                }
                const double elapsed = now - sq.tacticAt;
                if ((arrived >= static_cast<int>(ceilf(movers.size() * 0.6f)) && elapsed > 3.0) || elapsed > 14.0) {
                    sq.movingGroup = 1 - sq.movingGroup;
                    sq.tacticAt = now;
                    advanceGoal(baseF);
                }
            }
        }

        // =========================================================================
        // 11. CASUALTY & MEDIC ASSIGNMENT (sv_casualty.lua + sv_laststand_mw.lua)
        // =========================================================================
        static void UpdateCasualtiesTick(double now)
        {
            for (auto& p : gSoldiers) {
                if (!p.downed || p.treated) continue;
                void* pObj = FindSimObj(p.uid);
                if (!pObj || !IsLivingSimObject(pObj)) { p.downed = false; continue; }

                // Bleedout check (45s)
                if (now >= p.bleedoutAt) {
                    Log("infantryai: %s (%08X) bled out", kArch[p.role].label, p.uid);
                    p.downed = false;
                    if (E.setHealth) {
                        if (auto* comps = Rd<uint8_t*>(pObj, 0x68))
                            if (auto* h = Rd<void*>(comps, 0x60)) E.setHealth(h, 0, nullptr);
                    }
                    continue;
                }

                // Validate existing medic
                if (p.medicUid) {
                    auto* m = FindSoldier(p.medicUid);
                    if (!m || !IsAbleAlly(*m) || m->patientUid != p.uid) {
                        p.medicUid = 0;
                    }
                }

                // Assign closest eligible squadmate within 1500u (38.1m); SL penalized 2x
                if (!p.medicUid && p.squadId) {
                    float pPos[3];
                    if (!GetPos(pObj, pPos)) continue;
                    Soldier* best = nullptr;
                    float bestScore = 1500.f * kU;
                    for (auto& cand : gSoldiers) {
                        if (cand.uid == p.uid || cand.squadId != p.squadId || !IsAbleAlly(cand)) continue;
                        if (cand.patientUid || cand.inCqbTeam || cand.rvbGunId >= 0) continue;
                        float cPos[3];
                        if (!GetPos(FindSimObj(cand.uid), cPos)) continue;
                        const float d = Dist2D(pPos, cPos);
                        if (d > 1500.f * kU) continue;
                        const float eff = d * (cand.role == ROLE_LEADER ? 2.0f : 1.0f);
                        if (eff < bestScore) { bestScore = eff; best = &cand; }
                    }
                    if (best) {
                        p.medicUid = best->uid;
                        best->patientUid = p.uid;
                        best->medicAssignedAt = now;
                        best->medicTreating = false;
                        best->medicBuddyLift = (Rand01() < 0.5f);
                        best->covPhase = COV_NONE;
                        if (void* mObj = FindSimObj(best->uid)) PlayIncheonCombatBark("kpa", "advance", mObj);
                        Log("infantryai: %s (%08X) assigned as MEDIC for downed %s (%08X)",
                            kArch[best->role].label, best->uid, kArch[p.role].label, p.uid);
                    }
                }
            }
        }

        static bool IsUnarmedCivilianFaction(uint32_t fac)
        {
            return fac == 1 || fac == static_cast<uint32_t>(kFactionInnocent) ||
                   fac == static_cast<uint32_t>(kFactionStudent) || (fac >= 20 && fac <= 23);
        }

        // =========================================================================
        // 12. PERCEPTION UPDATE (TIF sv_perception.lua + Dedicated Target Locking)
        // =========================================================================
        static void UpdatePerception(Soldier& s, void* actor, const float pos[3], float yaw, double dt, double now)
        {
            const Archetype& arch = kArch[s.role];
            const float eye[3] = { pos[0], pos[1], pos[2] + EyeHeightOf(s.stance) };
            const float fwdX = cosf(yaw), fwdY = sinf(yaw);
            // Default "long" profile: view=1.6, detect=1.5, ref=1800u, fov=+25 deg
            const float vd = arch.viewDist * gCfg.viewScale * 1.6f;
            const float fovDeg = (s.aware >= AWARE_ALERTED) ? arch.fov : (arch.fovUnaware + 25.f);
            const float cosHalfFov = cosf(fovDeg * 0.5f * kDeg2Rad);
            const float detectK = (std::max)(0.05f, gCfg.detectScale) * 1.5f;

            struct Cand {
                uint32_t uid;
                void* ptr;
                float pos[3];
                float dist;
                Stance stance;
                bool isPlayer;
                bool isCombatant;
            };
            const bool inIncheon = s.fromIncheon && IncheonSessionActive();
            std::vector<Cand> combCands, civCands;
            combCands.reserve(16);
            civCands.reserve(16);

            // 1. Scan opposing InfantryAI soldiers (always armed combatants)
            for (const auto& o : gSoldiers) {
                if (o.uid == s.uid || !IsHostileRelation(s.allied, o.allied) || !IsLiveSoldier(o)) continue;
                void* oPtr = FindSimObj(o.uid);
                float oPos[3];
                if (!oPtr || !GetPos(oPtr, oPos)) continue;
                const float d = Dist2D(pos, oPos);
                if (d < vd && fabsf(oPos[2] - pos[2]) < 16.f)
                    combCands.push_back({ o.uid, oPtr, {oPos[0], oPos[1], oPos[2]}, d, o.stance, false, true });
            }
            if (!s.allied) {
                if (void* player = LocalPlayer(); player && IsLivingSimObject(player)) {
                    float playerPos[3];
                    if (GetPos(player, playerPos)) {
                        const float dist = Dist2D(pos, playerPos);
                        if (dist < vd && fabsf(playerPos[2] - pos[2]) < 16.f)
                            combCands.push_back({ Rd<uint32_t>(player, 0x48), player,
                                {playerPos[0], playerPos[1], playerPos[2]}, dist, STANCE_STAND, true, true });
                    }
                }
            }

            // Mission crews and reinforcements may still use native AI. Check their faction,
            // while keeping the ambient combatant/civilian rules for standalone encounters.
            if (!s.allied || inIncheon) {
                uint32_t worldUids[128];
                size_t count = 0;
                AcquireSRWLockShared(&gWorldLock);
                for (const auto& world : gWorldActors) {
                    if (world.uid && now - world.seenAt < 0.75)
                        worldUids[count++] = world.uid;
                }
                ReleaseSRWLockShared(&gWorldLock);
                for (size_t i = 0; i < count; ++i) {
                    const uint32_t uid = worldUids[i];
                    if (FindSoldier(uid)) continue;
                    void* target = FindSimObj(uid);
                    if (!target || !IsLivingSimObject(target)) continue;
                    const uint32_t faction = FactionOf(target);
                    if (inIncheon ? !IsIncheonHostileTarget(s, target)
                                  : faction == kFactionHostileSpec1 || faction == kFactionHostileSpec2 ||
                                    faction >= kFactionRooster1)
                        continue;
                    float targetPos[3];
                    if (!GetPos(target, targetPos) || fabsf(targetPos[2] - pos[2]) > 16.f) continue;
                    const float dist = Dist2D(pos, targetPos);
                    const bool civilian = !inIncheon && IsUnarmedCivilianFaction(faction);
                    if (dist >= (civilian ? 38.f : vd * 0.95f)) continue;
                    Cand candidate{ uid, target, {targetPos[0], targetPos[1], targetPos[2]},
                        dist, STANCE_STAND, false, !civilian };
                    (civilian ? civCands : combCands).push_back(candidate);
                }
            }
            auto byDist = [](const Cand& a, const Cand& b) { return a.dist < b.dist; };
            std::sort(combCands.begin(), combCands.end(), byDist);
            std::sort(civCands.begin(), civCands.end(), byDist);

            // Build prioritized scan queue: locked primary FIRST, then up to 5 closest armed combatants, then up to 3 closest civilians!
            std::vector<Cand> cands;
            cands.reserve(10);
            auto pushUnique = [&](const Cand& x) {
                for (const auto& e : cands) if (e.uid == x.uid) return;
                cands.push_back(x);
            };
            const uint32_t keepUid = s.lockedTargetUid ? s.lockedTargetUid : s.primaryUid;
            if (keepUid) {
                for (const auto& x : combCands) if (x.uid == keepUid) { pushUnique(x); break; }
                for (const auto& x : civCands)  if (x.uid == keepUid) { pushUnique(x); break; }
            }
            for (size_t i = 0; i < combCands.size() && i < 5; ++i) pushUnique(combCands[i]);
            for (size_t i = 0; i < civCands.size()  && i < 3; ++i) pushUnique(civCands[i]);

            int checks = 0;
            for (const auto& cand : cands) {
                const bool isLocked = (cand.uid == keepUid);
                if (checks >= 5 && !isLocked && !cand.isPlayer) break;

                const float dx = cand.pos[0] - pos[0], dy = cand.pos[1] - pos[1];
                const float d2 = (std::max)(0.01f, cand.dist);
                const float dotFwd = (dx * fwdX + dy * fwdY) / d2;
                const bool touch = (cand.dist < 140.f * kU);
                // Locked/active target gets wider peripheral awareness (180 deg) so turning doesn't break lock
                const float effCos = isLocked || (inIncheon && cand.isCombatant && cand.dist < 32.f)
                    ? -0.15f : cosHalfFov;
                Contact* c = nullptr;
                for (auto& existing : s.contacts) {
                    if (existing.entUid == cand.uid) { c = &existing; break; }
                }
                if (!touch && dotFwd < effCos) {
                    if (c && c->visible) { c->visible = false; c->lostAt = now; }
                    continue;
                }

                // Budget-safe LOS raycast: if trace budget runs out (-1), preserve existing visibility instead of flipping!
                ++checks;
                const float height = EyeHeightOf(cand.stance);
                const float tEye[3] = { cand.pos[0], cand.pos[1], cand.pos[2] + height };
                const float tMid[3] = { cand.pos[0], cand.pos[1], cand.pos[2] + height * 0.6f };
                const int r1 = LineBlockedCheck(eye, tEye, true);
                if (r1 < 0) continue; // budget out -> leave contact state untouched
                bool canSee = (r1 == 0);
                if (!canSee) {
                    const int r2 = LineBlockedCheck(eye, tMid, true);
                    if (r2 < 0) continue;
                    canSee = (r2 == 0);
                }

                if (!c && canSee) {
                    // Cap unarmed civilian contacts to 4 max per soldier so crowds never bloat contact memory
                    if (!cand.isCombatant) {
                        int civN = 0;
                        int oldestCiv = -1;
                        double oldestT = 1e18;
                        for (int ci = 0; ci < static_cast<int>(s.contacts.size()); ++ci) {
                            if (!s.contacts[ci].isCombatant && s.contacts[ci].entUid != s.lockedTargetUid) {
                                ++civN;
                                const double ct = (std::max)(s.contacts[ci].seenAt, s.contacts[ci].heardAt);
                                if (ct < oldestT) { oldestT = ct; oldestCiv = ci; }
                            }
                        }
                        if (civN >= 4 && oldestCiv >= 0)
                            s.contacts.erase(s.contacts.begin() + oldestCiv);
                    }
                    s.contacts.push_back({});
                    c = &s.contacts.back();
                    c->entUid = cand.uid;
                    c->isPlayer = cand.isPlayer;
                    c->isCombatant = cand.isCombatant;
                }
                if (!c) continue;
                c->entPtr = cand.ptr;
                if (cand.isCombatant) c->isCombatant = true;
                c->lastCheck = now;

                if (canSee) {
                    const float distF = powf(Clampf((1800.f * kU) / (std::max)(cand.dist, 0.5f), 0.15f, 3.0f), 0.8f);
                    const float periph = (dotFwd > 0.85f) ? 1.0f : 0.55f;
                    const float awareF = (s.aware >= AWARE_ALERTED) ? 2.2f : (now < s.heightenedUntil ? 1.6f : (s.aware == AWARE_SUSPICIOUS ? 1.3f : 0.8f));
                    const float stanceFactor = cand.stance == STANCE_PRONE ? 0.35f :
                                               cand.stance == STANCE_CROUCH ? 0.6f : 1.f;
                    const float rate = (1.f / arch.detectTime) * distF * stanceFactor * periph * awareF * detectK;
                    c->meter = touch ? 1.0f : (std::min)(1.0f, c->meter + rate * static_cast<float>(dt));

                    if (c->meter >= 1.0f) {
                        if (!c->confirmed || now - c->seenAt > 3.0) {
                            c->reacquired = now;
                            c->firstSeenHpAt = now;
                            c->firstSeenHp = GetHealthFrac(cand.ptr);
                        }
                        if (c->confirmed && now > c->seenAt + 0.05) {
                            const float invDt = static_cast<float>(1.0 / (std::max)(0.05, now - c->seenAt));
                            for (int i = 0; i < 3; ++i) c->vel[i] = (cand.pos[i] - c->pos[i]) * invDt;
                        }
                        c->confirmed = true;
                        c->visible = true;
                        c->seenAt = now;
                        memcpy(c->pos, cand.pos, sizeof(c->pos));
                        c->unc = 0.f;
                        c->lostAt = -100.0;
                        c->source = 0;
                        // Track dug-in undamaged timer for AT Gunner
                        const float curHp = GetHealthFrac(cand.ptr);
                        if (curHp < c->firstSeenHp - 0.01f) { c->firstSeenHp = curHp; c->firstSeenHpAt = now; }
                    } else {
                        c->visible = false;
                        memcpy(c->suspectPos, cand.pos, sizeof(c->suspectPos));
                        c->suspectAt = now;
                    }
                } else {
                    if (c->visible) { c->visible = false; c->lostAt = now; }
                }
            }

            // Decay contacts & count visible threats for squad fire distribution
            int visibleCombatants = 0;
            Contact* lockedContact = nullptr;
            for (size_t i = 0; i < s.contacts.size();) {
                auto& c = s.contacts[i];
                void* ePtr = c.isPlayer ? LocalPlayer() : FindSimObj(c.entUid);
                bool alive = ePtr && Rd<uint32_t>(ePtr, 0x48) == c.entUid && IsLivingSimObject(ePtr);
                if (alive && inIncheon) {
                    alive = IsIncheonHostileTarget(s, ePtr);
                } else if (alive && !c.isPlayer) {
                    if (const auto* other = FindSoldier(c.entUid))
                        alive = IsHostileRelation(s.allied, other->allied) && IsLiveSoldier(*other);
                }
                if (!alive) {
                    if (c.entUid == s.lockedTargetUid) { s.lockedTargetUid = 0; s.targetLockUntil = 0.0; }
                    s.contacts.erase(s.contacts.begin() + i);
                    continue;
                }
                c.entPtr = ePtr;
                if (c.visible && now - c.lastCheck > 0.75) { c.visible = false; c.lostAt = now; }
                if (!c.visible) {
                    if (!c.confirmed) c.meter = (std::max)(0.f, c.meter - 0.25f * static_cast<float>(dt));
                    const double since = now - (std::max)(c.seenAt, c.heardAt);
                    const float drift = (std::min)(220.f * kU, std::hypot(c.vel[0], c.vel[1]) + 60.f * kU);
                    c.unc = (std::min)(1200.f * kU, c.baseUnc + static_cast<float>(since) * drift);
                    // Drop stale unseen unarmed civilians faster (12s) so soldiers move on cleanly
                    if ((!c.isCombatant && since > 12.0) || (since > 240.0 && !c.confirmed && c.meter <= 0.f)) {
                        if (c.entUid == s.lockedTargetUid) { s.lockedTargetUid = 0; s.targetLockUntil = 0.0; }
                        s.contacts.erase(s.contacts.begin() + i);
                        continue;
                    }
                }
                if (c.confirmed) {
                    if (c.visible && c.isCombatant) ++visibleCombatants;
                    // Report ONLY armed combatants to squad knowledge so fleeing pedestrians never fake-outnumber the squad!
                    if (c.isCombatant) {
                        if (auto* sq = FindSquad(s.squadId)) {
                            if (c.source <= 3) {
                                auto& k = sq->knowledge[c.entUid];
                                if ((std::max)(c.seenAt, c.heardAt) >= (std::max)(k.seenAt, k.heardAt)) k = c;
                            }
                        }
                    }
                }
                ++i;
            }

            // Re-locate locked contact pointer safely after erasures
            for (auto& c : s.contacts) if (c.entUid == s.lockedTargetUid && c.confirmed) { lockedContact = &c; break; }

            // Check if current target lock should stay committed (prevents scanning/ping-pong loops!)
            bool lockActive = false;
            if (lockedContact && now < s.targetLockUntil) {
                const bool armedReplacement = visibleCombatants > 0 &&
                                              (!lockedContact->visible || !lockedContact->isCombatant);
                lockActive = !armedReplacement;
            }

            uint32_t bestUid = 0;
            if (lockActive) {
                bestUid = lockedContact->entUid;
            } else {
                float bestScore = -1e9f;
                const Squad* mySq = FindSquad(s.squadId);
                for (const auto& c : s.contacts) {
                    if (!c.confirmed) continue;
                    const float age = static_cast<float>(now - (std::max)(c.seenAt, c.heardAt));
                    const float dist = Dist2D(pos, c.pos);
                    // Spread fire across multiple visible threats within the same squad
                    int peersOnTarget = 0;
                    if (mySq && visibleCombatants > 1) {
                        for (uint32_t mUid : mySq->members) {
                            if (mUid == s.uid) continue;
                            if (const auto* m = FindSoldier(mUid); m && m->lockedTargetUid == c.entUid) ++peersOnTarget;
                        }
                    }
                    // One enemy at a time, the nearest visible armed one first. The current
                    // target keeps a 12 m head start so two equally near enemies do not make
                    // the soldier flip between them. (peersOnTarget is no longer used to spread
                    // fire: every soldier simply fights the enemy closest to it.)
                    (void)peersOnTarget;
                    const float sc = (c.visible ? 1000.f : 0.f) +
                        (c.isCombatant ? 550.f : 0.f) -
                        age * 12.f - dist * 6.f +
                        (c.entUid == s.lockedTargetUid ? 72.f : 0.f) +
                        (c.entUid == s.meleeTargetUid && s.inMelee ? 5000.f : 0.f);
                    if (sc > bestScore) { bestScore = sc; bestUid = c.entUid; }
                }
                if (bestUid != s.lockedTargetUid) {
                    if (s.lockedTargetUid != 0 && bestUid != 0) ++s.targetSwitches;
                    s.lockedTargetUid = bestUid;
                    s.targetLockUntil = bestUid ? (now + RandRange(6.0f, 8.0f)) : 0.0;
                } else if (bestUid != 0) {
                    // Renew lock cleanly on the same surviving target
                    s.targetLockUntil = now + RandRange(5.0f, 7.0f);
                }
            }
            s.primaryUid = bestUid;
        }

        // =========================================================================
        // 13. TIF TACTICAL NAVMESH LAYER (sv_move.lua + sv_rescue.lua on Havok NavMesh)
        // =========================================================================
        static bool IsRecentlyFailedGoal(Soldier& s, const float pos[3], double now)
        {
            for (size_t i = 0; i < s.failedNavGoals.size();) {
                if (now - s.failedNavGoals[i].time > 10.0) {
                    s.failedNavGoals.erase(s.failedNavGoals.begin() + i);
                    continue;
                }
                if (Dist2D(s.failedNavGoals[i].pos, pos) < 96.f * kU) return true;
                ++i;
            }
            return false;
        }

        static void MarkFailedGoal(Soldier& s, const float pos[3], double now)
        {
            ++gStats.failedGoals;
            s.failedNavGoals.push_back({ { pos[0], pos[1], pos[2] }, now });
            if (s.failedNavGoals.size() > 12) s.failedNavGoals.erase(s.failedNavGoals.begin());
        }

        static bool IsNavSpotTaken(const Soldier& self, const float p[3])
        {
            constexpr float r = 72.f * kU; // SPREAD_R = 1.83m
            for (const auto& o : gSoldiers) {
                if (o.uid == self.uid || !IsLiveSoldier(o)) continue;
                if (o.hasMoveGoal && Dist2D(o.moveGoal, p) < r) return true;
                float op[3];
                if (!o.hasMoveGoal && GetPos(FindSimObj(o.uid), op) && Dist2D(op, p) < r) return true;
            }
            return false;
        }

        // TIF M.Spread (sv_move.lua): fan out squadmates on native Havok navmesh (2 rings x 8 angles)
        static void SpreadNavGoal(const Soldier& self, const float me[3], float pos[3])
        {
            if (!IsNavSpotTaken(self, pos)) return;
            const float a0 = atan2f(me[1] - pos[1], me[0] - pos[0]);
            const float pUp[3] = { pos[0], pos[1], pos[2] + 1.0f };
            for (int ring = 1; ring <= 2; ++ring) {
                const float rad = (80.f * ring + RandRange(0.f, 16.f)) * kU;
                for (int i = 0; i < 8; ++i) {
                    const float sign = (i % 2 == 0) ? 1.f : -1.f;
                    const float ang = a0 + sign * ceilf(i * 0.5f) * (45.f * kDeg2Rad);
                    float cand[3] = { pos[0] + cosf(ang) * rad, pos[1] + sinf(ang) * rad, pos[2] };
                    if (!SnapToNativeNavMesh(cand, 2.2f)) continue;
                    if (fabsf(cand[2] - pos[2]) > 48.f * kU) continue;
                    if (IsNavSpotTaken(self, cand)) continue;
                    const float cUp[3] = { cand[0], cand[1], cand[2] + 1.0f };
                    if (!LineBlocked(pUp, cUp, false)) {
                        memcpy(pos, cand, 12);
                        return;
                    }
                }
            }
        }

        // TIF Fire-Lane (10 deg cone) & Danger-Zone check (sv_move.lua cost_fn)
        static bool PointInFireLaneOrDanger(const Soldier& self, const float pt[3], double now)
        {
            // Explosion danger zones (8s avoid memory)
            for (const auto& az : gAvoidZones) {
                if (now < az.until && Dist2D(pt, az.pos) < 5.0f) return true;
            }
            // Friendly 10-degree fire lanes
            if (auto* sq = FindSquad(self.squadId)) {
                constexpr float kLaneTan = 0.176327f; // tan(10 deg)
                for (uint32_t mUid : sq->members) {
                    if (mUid == self.uid) continue;
                    auto* m = FindSoldier(mUid);
                    if (!m || !IsLiveSoldier(*m) || !m->allowFiring || !m->primaryUid) continue;
                    float mp[3];
                    if (!GetPos(FindSimObj(mUid), mp)) continue;
                    for (const auto& c : m->contacts) {
                        if (c.entUid != m->primaryUid || !c.visible) continue;
                        const float lx = c.pos[0] - mp[0], ly = c.pos[1] - mp[1];
                        const float len = std::hypot(lx, ly);
                        if (len < 1.5f) break;
                        const float dx = lx / len, dy = ly / len;
                        const float rx = pt[0] - mp[0], ry = pt[1] - mp[1];
                        const float along = rx * dx + ry * dy;
                        if (along > 1.0f && along < len) {
                            const float lat = fabsf(rx * dy - ry * dx);
                            if (lat < 1.0f + along * kLaneTan) return true;
                        }
                        break;
                    }
                }
            }
            return false;
        }

        // TIF W.CoveringBurst: an engaged soldier that starts a run fires 3-5 rounds over
        // 0.55-0.9 s at the enemy it saw in the last 2.5 s (chance = archetype coverFire, 3 s cooldown).
        static void TryCoveringBurst(Soldier& s, double now)
        {
            if (Reloading(s) || s.magAmmo < 4 || s.activeSlot == SLOT_LAUNCHER || s.launching) return;
            if (s.aware != AWARE_ENGAGED || now < s.nextCoverFireAt || s.pronePhase != PRONE_NONE) return;
            if (s.moraleState >= MORALE_BROKEN || s.weaponUnequipped || s.inMelee || s.downed) return;
            s.nextCoverFireAt = now + 3.0;
            const Contact* c = nullptr;
            for (const auto& k : s.contacts) if (k.entUid == s.primaryUid && k.confirmed) { c = &k; break; }
            if (!c || now - c->seenAt > 2.5) return;
            if (Rand01() > kArch[s.role].coverFire) return;
            s.coverFireUntil = now + RandRange(0.55f, 0.9f);
            s.coverFireShots = 3 + static_cast<int>(NextRand() % 3u);
            s.coverFireTargetUid = c->entUid;
            ++gStats.coverBursts;
        }

        static void SetMoveGoal(Soldier& s, const float goal[3], float speed, bool sprint, bool combatFace,
            bool preciseCoverPoint = false)
        {
            float snapped[3] = { goal[0], goal[1], goal[2] };
            const float arrival = preciseCoverPoint ? 0.3f : 0.55f;
            const bool sameGoal = s.hasMoveGoal && s.moveArrival == arrival &&
                                  Dist2D(s.moveGoal, snapped) < (preciseCoverPoint ? 0.1f : 48.f * kU);
            if (!sameGoal) {
                if (!preciseCoverPoint) SnapToNativeNavMesh(snapped, 4.5f);
                if (IsRecentlyFailedGoal(s, snapped, gSimNow)) return;
                float me[3];
                if (GetPos(FindSimObj(s.uid), me)) {
                    if (!preciseCoverPoint) SpreadNavGoal(s, me, snapped);
                    // Check midpoint against friendly fire lanes & active explosion danger zones -> lateral navmesh detour!
                    const float mid[3] = { (me[0] + snapped[0]) * 0.5f, (me[1] + snapped[1]) * 0.5f, (me[2] + snapped[2]) * 0.5f };
                    if (Dist2D(me, snapped) > 4.0f && PointInFireLaneOrDanger(s, mid, gSimNow)) {
                        const float dx = snapped[0] - me[0], dy = snapped[1] - me[1];
                        const float len = (std::max)(0.1f, std::hypot(dx, dy));
                        const float px = -dy / len, py = dx / len;
                        for (float side : { 1.f, -1.f }) {
                            float det[3] = { mid[0] + px * side * 3.2f, mid[1] + py * side * 3.2f, mid[2] };
                            if (SnapToNativeNavMesh(det, 2.5f) && !PointInFireLaneOrDanger(s, det, gSimNow)) {
                                s.detouring = true;
                                memcpy(s.detourGoal, det, 12);
                                s.detourUntil = gSimNow + 4.5;
                                break;
                            }
                        }
                    }
                }
                memcpy(s.moveGoal, snapped, sizeof(s.moveGoal));
                if (sprint || speed >= 3.4f) TryCoveringBurst(s, gSimNow);
            }
            s.hasMoveGoal = true;
            s.moveSpeed = speed;
            s.moveArrival = arrival;
            s.moveSprint = sprint;
            s.moveCombatFace = combatFace;
        }

        static void ClearMoveGoal(Soldier& s)
        {
            s.hasMoveGoal = false;
            s.moveSpeed = 0.f;
            s.moveSprint = false;
            s.detouring = false;
            s.stalledMoveSec = 0.f;
            s.moveAssist = false;
        }

        static void LeaveCover(Soldier& s, bool failed, double now)
        {
            ++(failed ? gStats.coverFailed : gStats.coverLeft);
            if (failed) {
                s.badCovers.push_back({{s.cov.pos[0], s.cov.pos[1], s.cov.pos[2]}, now + 30.0});
                if (s.badCovers.size() > 8) s.badCovers.erase(s.badCovers.begin());
            }
            s.covPhase = COV_NONE;
            s.nextCoverSearch = now + (failed ? 0.5 : 1.0);
            s.stance = STANCE_STAND;
            ClearMoveGoal(s);
            SetSoldierPose(s, nullptr, false);
        }

        // TIF ally_in_line (sv_weapon.lua): a friend's chest inside the shot cone (24u body radius
        // widening with tan(0.7 * spread)), from 16u out to 500u past the target. Returns the
        // blocker's uid (0 = clear) and its position.
        static uint32_t AllyInLine(const Soldier& s, const float src[3], const float aim[3], float deg, float blockerPos[3])
        {
            const float dir0[3] = { aim[0] - src[0], aim[1] - src[1], aim[2] - src[2] };
            const float dist = sqrtf(dir0[0] * dir0[0] + dir0[1] * dir0[1] + dir0[2] * dir0[2]);
            if (dist < 1.f * kU) return 0;
            const float dir[3] = { dir0[0] / dist, dir0[1] / dist, dir0[2] / dist };
            const float tanc = tanf((std::min)(deg, 60.f) * 0.7f * kDeg2Rad);
            const float reach = dist + 500.f * kU;
            auto inCone = [&](const float chest[3]) {
                const float rx = chest[0] - src[0], ry = chest[1] - src[1], rz = chest[2] - src[2];
                const float along = rx * dir[0] + ry * dir[1] + rz * dir[2];
                if (along < 16.f * kU || along > reach) return false;
                const float rad = 24.f * kU + along * tanc;
                return rx * rx + ry * ry + rz * rz - along * along < rad * rad;
            };
            for (const auto& o : gSoldiers) {
                if (o.uid == s.uid || o.dead || o.allied != s.allied) continue;
                void* obj = FindSimObj(o.uid);
                float p[3];
                if (!obj || !IsLivingSimObject(obj) || !GetPos(obj, p) || Dist3D(p, src) > reach) continue;
                const float z = (o.downed || o.stance == STANCE_PRONE) ? 10.f : (o.stance == STANCE_CROUCH ? 30.f : 42.f);
                const float chest[3] = { p[0], p[1], p[2] + z * kU };
                if (inCone(chest)) { memcpy(blockerPos, p, 12); return o.uid; }
            }
            float pp[3];
            void* player = LocalPlayer();
            if (s.allied && player && GetPos(player, pp) && Dist3D(pp, src) < reach) {
                const float chest[3] = { pp[0], pp[1], pp[2] + 40.f * kU };
                if (inCone(chest)) { memcpy(blockerPos, pp, 12); return Rd<uint32_t>(player, 0x48); }
            }
            return 0;
        }

        // TIF W.Think: with a friend in the line of fire the soldier lowers the weapon for 0.8-1.4 s.
        // Returns true while the shot must be withheld.
        static bool FriendlyFireHold(Soldier& s, const float pos[3], const Contact& c, double now)
        {
            if (now < s.lowReadyUntil) return true;
            const float src[3] = { pos[0], pos[1], pos[2] + (s.stance == STANCE_PRONE ? 12.f : s.stance == STANCE_CROUCH ? 38.f : 58.f) * kU };
            const float aim[3] = { c.pos[0], c.pos[1], c.pos[2] + 40.f * kU };
            float bp[3];
            const uint32_t blocker = AllyInLine(s, src, aim, kArch[s.role].spread * (1.f + 1.5f * s.supp), bp);
            if (!blocker) return false;
            s.ffBlockedAt = now;
            s.ffBlockerUid = blocker;
            s.lowReadyUntil = now + RandRange(0.8f, 1.4f);
            ++gStats.ffHolds;
            return true;
        }

        static bool UpdateCover(Soldier& s, void* actor, const float pos[3], const Contact& threat,
            double dt, double now)
        {
            const Archetype& arch = kArch[s.role];
            const double unseen = now - threat.seenAt;
            const double lost = now - (std::max)(threat.seenAt, threat.heardAt);
            bool peeking = false;
            const float rolePause = s.sqRole == SQROLE_BASE ? 0.6f : 1.f;
            const char* hide = s.cov.high ? "cover_hide_stand" : "cover_hide_crouch";
            const float wall[3] = {pos[0] - s.cov.normal[0] * 3.f, pos[1] - s.cov.normal[1] * 3.f, pos[2]};
            if (s.covPhase != COV_MOVE && now >= s.covNextCheck) {
                s.covNextCheck = now + 1.5;
                if (!CoverStillGood(s.cov, threat.pos)) {
                    LeaveCover(s, false, now);
                    return false;
                }
            }

            // Drifted off the cover spot (shoved, flinched, or the native AI walked off while it
            // was allowed to engage): go back before hiding or popping out again. Without this
            // the soldier played the crouch-behind-cover pose wherever it happened to stand.
            {
                const bool atPeek = s.cov.high && (s.covPhase == COV_AIM_IN || s.covPhase == COV_AIM ||
                    s.covPhase == COV_BLIND || s.covPhase == COV_AIM_OUT);
                const bool settled = s.covPhase == COV_IDLE || s.covPhase == COV_AIM_IN ||
                    s.covPhase == COV_AIM || s.covPhase == COV_BLIND || s.covPhase == COV_AIM_OUT;
                // 1.75 m for 0.6 s: a soldier slides up to a metre past the spot when it stops
                // running, and re-centring on that made it shuffle back and forth every second.
                if (settled && !atPeek && Dist2D(pos, s.cov.pos) > 1.75f) {
                    if (s.coverDriftSince == 0.0) s.coverDriftSince = now;
                    else if (now - s.coverDriftSince > 0.6) {
                        ++gStats.coverDrift;
                        s.coverDriftSince = 0.0;
                        s.covPhase = COV_RETURN;
                        s.covEnteredAt = now;
                    }
                } else {
                    s.coverDriftSince = 0.0;
                }
            }

            if (s.covPhase != COV_AIM && s.covPhase != COV_BLIND)
                ApplyAIEngagement(s, actor, nullptr, false, now);
            switch (s.covPhase) {
            case COV_MOVE:
            case COV_RETURN: {
                const bool returning = s.covPhase == COV_RETURN;
                const float remaining = Dist2D(pos, s.cov.pos);
                if (remaining > 0.35f) {
                    if (now - s.covEnteredAt > (returning ? 4.0 : 9.0)) {
                        LeaveCover(s, true, now);
                        return false;
                    }
                    const bool sprint = !returning && remaining > 200.f * kU;
                    s.stance = STANCE_STAND;
                    SetMoveGoal(s, s.cov.pos, sprint ? 3.8f : 2.0f, sprint, false, true);
                    SetSoldierPose(s, nullptr, false);
                    return true;
                }
                s.covPhase = COV_IDLE;
                if (!returning) {
                    ++gStats.coverReached;
                    s.covEnteredAt = now;
                    if (s.cov.sandbag)
                        Log("infantryai: %s %08X reached sandbag cover", s.allied ? "allied" : "hostile", s.uid);
                }
                s.covNextAction = now + RandRange(arch.coverPauseMin, arch.coverPauseMax) *
                    rolePause * (1.f + s.supp * 1.5f);
                break;
            }
            case COV_IDLE: {
                // High cover with no edge to shoot from is useless; low cover can always pop up
                // over the top (TIF canPop = canShoot or not high), so it is kept.
                if (s.cov.high && !s.cov.canShoot && s.supp < 0.35f && now - s.covEnteredAt > 4.0) {
                    LeaveCover(s, true, now);
                    return false;
                }
                // TIF cover "reload" phase: reload hidden once the magazine is below 35 %.
                if (!Reloading(s) && s.magSize > 0 && s.magAmmo < s.magSize * 0.35f) StartReload(s, now);
                if (Reloading(s) && s.covNextAction < s.reloadUntil) s.covNextAction = s.reloadUntil;
                // TIF side switch: the threat moved round to the other edge of high cover.
                if (s.cov.high && now - s.covEnteredAt > 1.5 && gTraceBudget > 4) {
                    const float dx = threat.pos[0] - s.cov.pos[0], dy = threat.pos[1] - s.cov.pos[1];
                    const float d = (std::max)(0.1f, std::hypot(dx, dy));
                    const float tLx = s.cov.normal[1], tLy = -s.cov.normal[0];
                    const bool wantLeft = (tLx * dx + tLy * dy) / d >= 0.f;
                    const bool atLeft = (s.cov.peekPos[0] - s.cov.pos[0]) * tLx + (s.cov.peekPos[1] - s.cov.pos[1]) * tLy > 0.f;
                    const bool edgeOk = wantLeft ? s.cov.edgeL : s.cov.edgeR;
                    if (edgeOk && (wantLeft != atLeft || !s.cov.canShoot)) {
                        const float sx = wantLeft ? tLx : -tLx, sy = wantLeft ? tLy : -tLy;
                        float foot[3] = { s.cov.pos[0] + sx * (40.f * kU), s.cov.pos[1] + sy * (40.f * kU), s.cov.pos[2] };
                        float floor = foot[2];
                        if (GroundZ(foot, floor) && fabsf(floor - s.cov.pos[2]) <= 0.35f) {
                            foot[2] = floor;
                            const float peek[3] = { foot[0], foot[1], foot[2] + 60.f * kU };
                            const float body[3] = { threat.pos[0], threat.pos[1], threat.pos[2] + 40.f * kU };
                            const bool clear = !LineBlocked(peek, body, true);
                            if (clear || wantLeft != atLeft) {
                                memcpy(s.cov.peekPos, foot, 12);
                                s.cov.canShoot = clear;
                                s.covEnteredAt = now; // TIF waits 1.5 s in idle before switching again
                                ++gStats.coverSwitches;
                            }
                        }
                    }
                }
                if (now >= s.covNextAction && unseen < arch.loseContact + 4.0) {
                    const float blindThreshold = s.isPro ? 0.80f : 0.55f;
                    const bool canPop = s.cov.canShoot || !s.cov.high;
                    if (!s.cov.high && unseen < 1.5 && s.supp > blindThreshold &&
                        arch.aggression >= 0.3f && s.activeSlot != SLOT_SECONDARY) {
                        s.covPhase = COV_BLIND;
                        s.covPhaseUntil = now + RandRange(1.0f, 2.0f);
                    } else if (canPop && s.supp < 0.70f) {
                        s.covPhase = s.cov.high ? COV_EDGE : COV_AIM_IN;
                        s.covPhaseUntil = now + (s.cov.high ? 2.5 : (std::max)(0.25f, ClipDuration("cover_pop_in")));
                    } else {
                        s.covNextAction = now + 1.5;
                    }
                }
                // TIF peek: with the enemy out of sight, low cover rises for 0.8-1.3 s every
                // 3-5 s; behind high cover the soldier keeps looking toward it.
                if (s.covPhase == COV_IDLE && !threat.visible && lost < arch.loseContact + 4.0 && !Reloading(s)) {
                    if (s.cov.high) {
                        if (now > s.covPeekUntil) ++gStats.peeks;
                        s.covPeekUntil = now + 0.25;
                        peeking = true;
                    } else {
                        if (now > s.covPeekUntil && now > s.covNextPeek) {
                            s.covPeekUntil = now + RandRange(0.8f, 1.3f);
                            s.covNextPeek = s.covPeekUntil + RandRange(3.0f, 5.0f);
                            ++gStats.peeks;
                        }
                        peeking = now < s.covPeekUntil;
                    }
                }
                break;
            }
            case COV_EDGE:
                if (Dist2D(pos, s.cov.peekPos) > 0.35f) {
                    if (now >= s.covPhaseUntil) {
                        LeaveCover(s, true, now);
                        return false;
                    }
                    s.stance = STANCE_STAND;
                    SetSoldierPose(s, nullptr, false);
                    SetMoveGoal(s, s.cov.peekPos, 1.5f, false, false, true);
                    return true;
                }
                s.covPhase = COV_AIM_IN;
                s.covPhaseUntil = now + 0.25;
                break;
            case COV_AIM_IN:
                if (now >= s.covPhaseUntil) {
                    s.covPhase = COV_AIM;
                    s.covPhaseUntil = now + RandRange(arch.coverBurstMin, arch.coverBurstMax) *
                        (1.f - 0.5f * s.supp);
                }
                break;
            case COV_AIM:
            case COV_BLIND: {
                const bool blind = s.covPhase == COV_BLIND;
                // TIF aim phase: the base-of-fire element keeps suppressing the last known
                // position for 6 s after losing sight, everyone else for 1.5 s.
                const bool base = s.sqRole == SQROLE_BASE;
                const double maxUnseen = blind ? 1.5 : (base ? 6.0 : 1.5);
                const double sinceFix = blind ? unseen : lost;
                if (now >= s.covPhaseUntil || (!blind && s.supp > 0.75f) || sinceFix > maxUnseen || Reloading(s)) {
                    s.covPhase = COV_AIM_OUT;
                    s.covPhaseUntil = now + (s.cov.high ? 0.25 : (std::max)(0.25f, ClipDuration("cover_pop_out")));
                    ApplyAIEngagement(s, actor, nullptr, false, now);
                    break;
                }
                s.stance = blind ? STANCE_CROUCH : STANCE_STAND;
                s.blindFiring = blind;
                s.holdPosition = true;
                const bool fireOk = blind ? (threat.visible || unseen < maxUnseen)
                                          : (threat.visible || lost < 1.0 || (base && lost < 6.0));
                s.allowFiring = now >= s.reactUntil && fireOk;
                ApplyAIEngagement(s, actor, s.allowFiring ? threat.entPtr : nullptr, s.allowFiring, now);
                if (s.allowFiring && FriendlyFireHold(s, pos, threat, now)) s.allowFiring = false;
                SmoothFaceActor(actor, threat.pos, static_cast<float>(dt), 240.f);
                SetSoldierPose(s, blind ? "cover_blindfire" : nullptr, true);
                return true;
            }
            case COV_AIM_OUT:
                if (now >= s.covPhaseUntil) {
                    s.covPhase = s.cov.high ? COV_RETURN : COV_IDLE;
                    s.covEnteredAt = now;
                    s.covNextAction = now + RandRange(arch.coverPauseMin, arch.coverPauseMax) *
                        rolePause * (1.f + s.supp * 1.5f);
                }
                break;
            default:
                return false;
            }

            ClearMoveGoal(s);
            s.holdPosition = true;
            if (s.covPhase == COV_AIM_IN || s.covPhase == COV_AIM) {
                s.stance = STANCE_STAND;
                SmoothFaceActor(actor, threat.pos, static_cast<float>(dt), 240.f);
                SetSoldierPose(s, s.cov.high ? nullptr : "cover_pop_in", false);
            } else if (s.covPhase == COV_AIM_OUT) {
                s.stance = s.cov.high ? STANCE_STAND : STANCE_CROUCH;
                SmoothFaceActor(actor, wall, static_cast<float>(dt), 200.f);
                SetSoldierPose(s, s.cov.high ? nullptr : "cover_pop_out", false);
            } else if (peeking) {
                // Eyes over the top (low cover: the pop-up clip held on its last frame) so
                // perception can reacquire; no shot is taken during a peek.
                s.stance = STANCE_STAND;
                SmoothFaceActor(actor, threat.pos, static_cast<float>(dt), 200.f);
                SetSoldierPose(s, s.cov.high ? nullptr : "cover_pop_in", false);
            } else {
                s.stance = s.cov.high ? STANCE_STAND : STANCE_CROUCH;
                SmoothFaceActor(actor, wall, static_cast<float>(dt), 200.f);
                SetSoldierPose(s, hide, true);
            }
            return true;
        }

        static bool ProneSpaceClear(const float pos[3], float yaw)
        {
            if (!E.initRay || !E.castRay) return false;
            const float forwardX = cosf(yaw), forwardY = sinf(yaw);
            for (float distance : {-0.85f, 0.85f}) {
                const float end[] = {pos[0] + forwardX * distance, pos[1] + forwardY * distance, pos[2] + 0.38f};
                const float start[] = {pos[0] + forwardX * std::copysign(0.40f, distance),
                    pos[1] + forwardY * std::copysign(0.40f, distance), end[2]};
                if (CastRay(start, end).hit) return false;
                float floor = end[2];
                if (!GroundZ(end, floor) || fabsf(floor - pos[2]) > 0.24f) return false;
            }
            return true;
        }

        static bool StartProne(Soldier& s, void* actor, const float pos[3], float yaw, bool pinned, double now)
        {
            const float duration = ClipDuration("prone_down");
            if (duration <= 0.f || ClipDuration("prone_aim") <= 0.f ||
                ClipDuration("prone_up") <= 0.f || !ProneSpaceClear(pos, yaw)) return false;
            ClearMoveGoal(s);
            s.pronePhase = PRONE_DOWN;
            s.proneAt = now;
            s.pronePhaseUntil = now + duration;
            s.pronePinned = pinned;
            s.stance = STANCE_PRONE;
            s.allowFiring = false;
            ApplyAIEngagement(s, actor, nullptr, false, now);
            SetSoldierPose(s, "prone_down", false);
            Log("infantryai: %s (%08X) went PRONE (%s)", kArch[s.role].label, s.uid,
                pinned ? "pinned" : "long range");
            return true;
        }

        static bool UpdateProne(Soldier& s, void* actor, const float pos[3], Contact* threat,
            double dt, double now)
        {
            if (s.pronePhase == PRONE_NONE) return false;
            if (s.pronePhase == PRONE_UP && now >= s.pronePhaseUntil) {
                s.pronePhase = PRONE_NONE;
                s.lastProneAt = now;
                s.stance = STANCE_STAND;
                SetSoldierPose(s, nullptr, false);
                return false;
            }
            if (s.pronePhase == PRONE_DOWN && now >= s.pronePhaseUntil)
                s.pronePhase = PRONE_IN;

            if (s.pronePhase == PRONE_IN) {
                const double held = now - s.proneAt;
                const bool rising = !threat || held > 40.0 ||
                    Dist2D(pos, threat->pos) < (s.pronePinned ? 120.f : 900.f) * kU ||
                    (s.pronePinned ? s.supp < 0.25f && held > 6.0
                                   : now - (std::max)(threat->seenAt, threat->heardAt) > 4.0);
                if (rising) {
                    s.pronePhase = PRONE_UP;
                    s.pronePhaseUntil = now + ClipDuration("prone_up");
                }
            }

            ClearMoveGoal(s);
            s.holdPosition = true; // a prone soldier lies still; the native AI used to slide it around
            const bool settled = s.pronePhase == PRONE_IN;
            s.bipodBraced = settled && s.role == ROLE_SUPPORT && s.stationarySince > 0.0 &&
                            now - s.stationarySince >= 0.4;
            s.allowFiring = settled && threat && threat->visible && now >= s.reactUntil;
            ApplyAIEngagement(s, actor, s.allowFiring ? threat->entPtr : nullptr, s.allowFiring, now);
            if (settled && threat) SmoothFaceActor(actor, threat->pos, static_cast<float>(dt), 80.f);
            if (s.pronePhase == PRONE_DOWN) SetSoldierPose(s, "prone_down", false);
            else if (s.pronePhase == PRONE_UP) SetSoldierPose(s, "prone_up", false);
            else SetSoldierPose(s, "prone_aim", true);
            return true;
        }

        // ---- Patrol & file-following (TIF SQ.Duty / patrol_lead / trail_slot) ----
        // The patrol leader drops a breadcrumb every 32u; members walk the leader's own path,
        // 110u apart and staggered 34u left/right, chasing a carrot 80u ahead of their slot.
        static void TrailRecord(Squad& sq, uint32_t leaderUid, const float lp[3])
        {
            auto& t = sq.trail;
            if (t.empty() || sq.trailLeaderUid != leaderUid || Dist3D(t.back().data(), lp) > 300.f * kU) {
                t.assign(1, { lp[0], lp[1], lp[2] });
                sq.trailLeaderUid = leaderUid;
                return;
            }
            if (Dist3D(t.back().data(), lp) < 32.f * kU) return;
            t.push_back({ lp[0], lp[1], lp[2] });
            const size_t keep = static_cast<size_t>(ceilf((sq.members.size() + 1) * 110.f / 32.f)) + 8;
            if (t.size() > keep) t.erase(t.begin(), t.begin() + (t.size() - keep));
        }

        // Point `dist` back along the trail from the leader, with the walking direction there.
        static bool TrailPoint(const Squad& sq, const float lp[3], float leaderYaw, float dist, float out[3], float dir[2])
        {
            const auto& t = sq.trail;
            if (t.empty()) return false;
            float prev[3] = { lp[0], lp[1], lp[2] };
            float left = dist;
            for (size_t i = t.size(); i-- > 0;) {
                const float* p = t[i].data();
                const float seg = Dist3D(prev, p);
                if (seg >= left && seg > 0.f) {
                    for (int k = 0; k < 3; ++k) out[k] = prev[k] + (p[k] - prev[k]) * (left / seg);
                    dir[0] = prev[0] - p[0]; dir[1] = prev[1] - p[1];
                    return true;
                }
                left -= seg;
                memcpy(prev, p, 12);
            }
            // Past the end of the trail: extend it straight back.
            float bx = -cosf(leaderYaw), by = -sinf(leaderYaw);
            if (t.size() >= 2) {
                const float ex = t[0][0] - t[1][0], ey = t[0][1] - t[1][1], el = std::hypot(ex, ey);
                if (el > 1.f * kU) { bx = ex / el; by = ey / el; }
            }
            out[0] = t[0][0] + bx * left; out[1] = t[0][1] + by * left; out[2] = t[0][2];
            dir[0] = -bx; dir[1] = -by;
            return true;
        }

        static void TrailStagger(float q[3], float dir[2], float sign)
        {
            const float len = std::hypot(dir[0], dir[1]);
            if (len > 1.f * kU) { dir[0] /= len; dir[1] /= len; } else { dir[0] = 1.f; dir[1] = 0.f; }
            q[0] += -dir[1] * (34.f * kU) * sign;
            q[1] += dir[0] * (34.f * kU) * sign;
        }

        // Returns false when the patrol does not apply (no route for the leader, no usable leader);
        // the caller then falls back to guarding the post.
        static bool DutyPatrol(Soldier& s, Squad& sq, void* actor, const float pos[3], float yaw, double dt, double now)
        {
            if (sq.leaderUid == s.uid) {
                const auto& route = sq.patrolRoute;
                if (route.empty()) return false;
                TrailRecord(sq, s.uid, pos);
                if (!sq.patrolIdxSet || sq.patrolIdx >= route.size()) {
                    size_t best = 0;
                    for (size_t i = 1; i < route.size(); ++i)
                        if (Dist3D(route[i].data(), pos) < Dist3D(route[best].data(), pos)) best = i;
                    sq.patrolIdx = best;
                    sq.patrolIdxSet = true;
                }
                const float* p = route[sq.patrolIdx].data();
                if (Dist3D(pos, p) < 90.f * kU) {
                    // Pause 2-5 s at each point and look up to 70 deg either side.
                    ClearMoveGoal(s);
                    if (sq.patrolPauseUntil == 0.0) {
                        sq.patrolPauseUntil = now + RandRange(2.0f, 5.0f);
                        sq.patrolLookYaw = yaw + RandRange(-70.f, 70.f) * kDeg2Rad;
                    }
                    const float look[3] = { pos[0] + cosf(sq.patrolLookYaw) * 5.f, pos[1] + sinf(sq.patrolLookYaw) * 5.f, pos[2] };
                    SmoothFaceActor(actor, look, static_cast<float>(dt), 120.f);
                    if (now > sq.patrolPauseUntil) {
                        sq.patrolPauseUntil = 0.0;
                        sq.patrolIdx = (sq.patrolIdx + 1) % route.size();
                    }
                } else if (IsRecentlyFailedGoal(s, p, now)) {
                    sq.patrolIdx = (sq.patrolIdx + 1) % route.size();
                } else {
                    SetMoveGoal(s, p, 1.5f, false, false);
                }
                return true;
            }

            const Soldier* lead = FindSoldier(sq.leaderUid);
            void* leadObj = lead ? FindSimObj(lead->uid) : nullptr;
            float lp[3];
            if (!lead || !IsLiveSoldier(*lead) || lead->squadId != sq.id || !GetPos(leadObj, lp)) return false;
            int index = 0, count = 0;
            for (uint32_t m : sq.members) {
                if (m == sq.leaderUid) continue;
                const Soldier* o = FindSoldier(m);
                if (!o || o->dead) continue;
                ++count;
                if (m == s.uid) index = count;
            }
            if (index == 0) return false;
            const float leadYaw = GetYaw(leadObj);
            float slot[3], dir[2];
            if (!TrailPoint(sq, lp, leadYaw, index * 110.f * kU, slot, dir)) {
                ClearMoveGoal(s);
                return true;
            }
            const float sign = (index % 2 == 1) ? 1.f : -1.f;
            TrailStagger(slot, dir, sign);
            SnapToNativeNavMesh(slot, 2.0f);
            const float heading = atan2f(dir[1], dir[0]);
            const bool leaderMoving = lead->actualMoveSpeed >= 20.f * kU;
            if (leaderMoving) {
                float carrot[3], cdir[2];
                if (TrailPoint(sq, lp, leadYaw, (std::max)(0.f, index * 110.f * kU - 80.f * kU), carrot, cdir)) {
                    TrailStagger(carrot, cdir, sign);
                    SnapToNativeNavMesh(carrot, 2.0f);
                    const bool run = Dist2D(pos, slot) > 160.f * kU;
                    const bool keep = s.hasMoveGoal && Dist2D(s.moveGoal, carrot) < 120.f * kU &&
                                      Dist2D(pos, s.moveGoal) > 40.f * kU;
                    if (keep) {
                        s.moveSpeed = run ? 3.7f : 1.5f;
                        s.moveSprint = run;
                    } else {
                        // The trail is already a walkable path: no spreading off it.
                        SetMoveGoal(s, carrot, run ? 3.7f : 1.5f, run, false, true);
                    }
                    return true;
                }
            }
            // Leader halted: hold the slot, flankers facing out, the last man covering the rear.
            if (Dist2D(pos, slot) > 70.f * kU) {
                const bool run = Dist2D(pos, slot) > 450.f * kU;
                SetMoveGoal(s, slot, run ? 3.7f : 2.1f, run, false);
            } else {
                ClearMoveGoal(s);
                const float face = (index == count && count > 1) ? heading + kPi : heading + sign * kPi * 0.5f;
                if (now >= s.nextScanAt) {
                    s.nextScanAt = now + RandRange(2.5f, 5.0f);
                    s.scanYaw = face + RandRange(-35.f, 35.f) * kDeg2Rad;
                }
                const float look[3] = { pos[0] + cosf(s.scanYaw) * 5.f, pos[1] + sinf(s.scanYaw) * 5.f, pos[2] };
                SmoothFaceActor(actor, look, static_cast<float>(dt), 120.f);
            }
            return true;
        }

        static void ThinkSoldier(Soldier& s, double dt, double now)
        {
            if (s.dead) return;
            void* actor = FindSimObj(s.uid);
            if (!actor || !IsLivingSimObject(actor) || (!s.downed && GetHealthFrac(actor) <= 0.001f)) {
                s.dead = true;
                ClearSoldierPoseImmediate(s);
                ClearMoveGoal(s);
                return;
            }
            s.lastPtr = actor;
            s.creature = CreatureOf(actor);
            if (auto* comps = Rd<uint8_t*>(actor, 0x68)) {
                if (auto* tree = Rd<uint8_t*>(comps, 0x70)) s.actionController = tree + 0xC0;
            }

            float pos[3];
            if (!GetPos(actor, pos)) return;
            const float yaw = GetYaw(actor);
            const Archetype& arch = kArch[s.role];
            if (!s.hasPost) { memcpy(s.postPos, pos, sizeof(pos)); s.postYaw = yaw; s.hasPost = true; }
            if (s.magSize <= 0) s.magSize = s.magAmmo = MagazineFor(PrimaryWeaponOf(s));
            if (Reloading(s) && now >= s.reloadUntil) { s.reloadUntil = 0.0; s.magAmmo = s.magSize; }

            // TIF Stuck Watch & Off-Mesh NavMesh Rescue (sv_move.lua + sv_rescue.lua)
            if (s.detouring && (now >= s.detourUntil || Dist2D(pos, s.detourGoal) < 1.1f)) {
                s.detouring = false;
            }
            if (s.navWantWaypoint) {
                // The engine's path search gave up on this route (it does on some longer ones
                // even though the mesh is connected). Walk it leg by leg over the scenario's
                // road-junction graph instead of in a straight line into the scenery.
                s.navWantWaypoint = false;
                float leg[3];
                if (s.hasMoveGoal && !s.detouring && IncheonWaypointStep(pos, s.moveGoal, leg) &&
                    Dist2D(pos, leg) > 1.5f) {
                    s.detouring = true;
                    memcpy(s.detourGoal, leg, 12);
                    s.detourUntil = now + 15.0;
                    s.navDirectUntil = 0.0;
                    ++gStats.waypointLegs;
                } else if (s.hasMoveGoal) {
                    MarkFailedGoal(s, s.moveGoal, now);
                }
            }
            if (s.hasMoveGoal && !s.downed && s.pronePhase == PRONE_NONE && s.rvbGunId < 0) {
                if (s.stuckCheckAt == 0.0) { s.stuckCheckAt = now; }
                else if (now - s.stuckCheckAt >= 1.6) {
                    s.stuckCheckAt = now;
                    if (s.actualMoveSpeed < 0.25f) {
                        ++s.stuckCount;
                        ++gStats.stuck;
                        // Blocked by something low (sandbags, a low crate) with clear space above
                        // it and firm ground beyond: vault over instead of walking round.
                        if (now >= s.nextVaultAt && !s.inMelee && ClipDuration("vault_over") > 0.f) {
                            const float* g = s.detouring ? s.detourGoal : s.moveGoal;
                            const float vx = g[0] - pos[0], vy = g[1] - pos[1];
                            const float vl = std::hypot(vx, vy);
                            if (vl > 2.6f) {
                                const float ux = vx / vl, uy = vy / vl;
                                const float lowA[3] = { pos[0], pos[1], pos[2] + 0.45f };
                                const float lowB[3] = { pos[0] + ux * 1.4f, pos[1] + uy * 1.4f, pos[2] + 0.45f };
                                const float highA[3] = { pos[0], pos[1], pos[2] + 1.30f };
                                const float highB[3] = { pos[0] + ux * 2.6f, pos[1] + uy * 2.6f, pos[2] + 1.30f };
                                float land[3] = { pos[0] + ux * 2.4f, pos[1] + uy * 2.4f, pos[2] };
                                float landZ = land[2];
                                if (CastRay(lowA, lowB).hit && !CastRay(highA, highB).hit &&
                                    GroundZ(land, landZ) && fabsf(landZ - pos[2]) < 0.5f) {
                                    land[2] = landZ;
                                    memcpy(s.vaultFrom, pos, 12);
                                    memcpy(s.vaultTo, land, 12);
                                    s.vaultStart = now;
                                    s.vaultUntil = now + Clampf(ClipDuration("vault_over"), 0.8f, 1.3f);
                                    s.nextVaultAt = s.vaultUntil + 2.5;
                                    s.stuckCount = 0;
                                    s.covPhase = COV_NONE;
                                    SetSoldierPose(s, "vault_over", false);
                                    ++gStats.vaults;
                                    return;
                                }
                            }
                        }
                        // Try lateral navmesh-snapped detour first, then off-mesh rescue snap!
                        const float dx = s.moveGoal[0] - pos[0], dy = s.moveGoal[1] - pos[1];
                        const float dl = (std::max)(0.1f, std::hypot(dx, dy));
                        const float px = -dy / dl, py = dx / dl;
                        const float side = (s.stuckCount & 1) ? 1.f : -1.f;
                        float det[3] = { pos[0] + px * side * 2.2f + (dx / dl) * 1.2f,
                                         pos[1] + py * side * 2.2f + (dy / dl) * 1.2f, pos[2] };
                        if (SnapToNativeNavMesh(det, 3.5f)) {
                            s.detouring = true;
                            memcpy(s.detourGoal, det, 12);
                            s.detourUntil = now + 2.8;
                        } else if (!s.navOnMesh) {
                            float rescue[3] = { pos[0], pos[1], pos[2] };
                            if (SnapToNativeNavMesh(rescue, 8.0f)) {
                                s.detouring = true;
                                memcpy(s.detourGoal, rescue, 12);
                                s.detourUntil = now + 2.5;
                            }
                        }
                        if (s.stuckCount >= 3) {
                            MarkFailedGoal(s, s.moveGoal, now);
                            s.stuckCount = 0;
                        }
                    } else {
                        s.stuckCount = 0;
                    }
                }
            } else {
                s.stuckCheckAt = 0.0;
                s.stuckCount = 0;
            }

            // Track stationary duration (for LMG prone bipod 0.4s settle)
            if (Dist2D(pos, s.prevPos) < 0.08f) {
                if (s.stationarySince == 0.0) s.stationarySince = now;
            } else {
                s.stationarySince = 0.0;
                memcpy(s.prevPos, pos, sizeof(pos));
            }

            // Suppression decay (0.6s hold, 0.22*(1+resist)/s)
            if (s.supp > 0.f && now - s.suppAt > 0.6) {
                s.supp = (std::max)(0.f, s.supp - static_cast<float>(dt) * 0.22f * (1.f + arch.suppressResist));
            }

            // Indoor check every 1.0s
            if (now >= s.nextIndoorAt) {
                s.nextIndoorAt = now + 1.0;
                s.indoor = IsPositionIndoor(pos);
            }

            // Priority 1: RVB Emplacement mounted
            if (s.rvbGunId >= 0) {
                ClearMoveGoal(s);
                UpdatePerception(s, actor, pos, yaw, dt, now);
                return;
            }

            s.allowFiring = false;
            s.blindFiring = false;
            s.holdPosition = false;

            // One-shot clip (truck dismount) and vault in progress: nothing else runs.
            if (now < s.oneShotUntil) {
                ClearMoveGoal(s);
                s.holdPosition = true;
                SetSoldierPose(s, s.oneShotClip, false);
                return;
            }
            if (s.oneShotClip[0]) { s.oneShotClip[0] = '\0'; SetSoldierPose(s, nullptr, false); }
            if (now < s.vaultUntil) {
                s.holdPosition = true;
                SetSoldierPose(s, "vault_over", false);
                return;
            }
            if (s.vaultUntil > 0.0) { s.vaultUntil = 0.0; SetSoldierPose(s, nullptr, false); }

            // Priority 2: Surrendered
            if (s.moraleState == MORALE_SURRENDERED) {
                ClearMoveGoal(s);
                s.allowFiring = false;
                s.stance = STANCE_CROUCH;
                ApplyAIEngagement(s, actor, nullptr, false, now);
                const float surrDur = (std::max)(1.3f, ClipDuration("surrender_down") - 0.15f);
                if (now - s.moraleSince < surrDur) SetSoldierPose(s, "surrender_down", false);
                else SetSoldierPose(s, "surrender_idle", true);
                return;
            }

            // Priority 3: Downed / Last Stand (with wounded crawl & medic revive!)
            if (s.downed) {
                s.allowFiring = false;
                ApplyAIEngagement(s, actor, nullptr, false, now);
                if (s.treated) {
                    // Revive complete!
                    s.downed = false; s.treated = false; s.medicUid = 0;
                    s.stance = STANCE_STAND;
                    float curH = 0.f, maxH = 185.f; GetHealthFrac(actor, &curH, &maxH);
                    if (E.setHealth) {
                        if (auto* comps = Rd<uint8_t*>(actor, 0x68))
                            if (auto* hc = Rd<void*>(comps, 0x60))
                                E.setHealth(hc, (std::max)(40, static_cast<int>(maxH * 0.40f)), nullptr);
                    }
                    EquipWeaponSet(actor, PrimaryWeaponOf(s));
                    s.activeSlot = SLOT_PRIMARY;
                    AddMorale(s, +0.15f);
                    SetSoldierPose(s, nullptr, false);
                    Log("infantryai: %s (%08X) REVIVED (+0.15 morale)!", arch.label, s.uid);
                    return;
                }
                if (now >= s.nextGroanAt) {
                    s.nextGroanAt = now + RandRange(4.0f, 8.0f);
                    if (Rand01() < 0.5f) PlayIncheonCombatBark(VoiceOf(s), "pain", actor);
                }
                // Check if medic is actively treating me
                if (auto* m = FindSoldier(s.medicUid); m && m->medicTreating && m->patientUid == s.uid) {
                    ClearMoveGoal(s);
                    SetSoldierPose(s, m->medicBuddyLift ? "buddy_hurt" : "down_idle", true);
                    return;
                }
                if (now - s.downedAt < 1.2) {
                    ClearMoveGoal(s);
                    SetSoldierPose(s, "down_fall", false);
                } else if (!s.downedCrawled && now - s.downedAt > RandRange(1.0f, 2.5f)) {
                    // Crawl 220u (5.6m) away from threat / toward nearest able ally
                    s.downedCrawled = true;
                    s.downedCrawlStart = now;
                    s.downedCrawlUntil = now + 7.0;
                    float gx = 0.f, gy = 0.f;
                    for (const auto& o : gSoldiers) {
                        if (o.uid != s.uid && o.allied == s.allied && IsAbleAlly(o)) {
                            float op[3];
                            if (GetPos(FindSimObj(o.uid), op)) {
                                const float d = (std::max)(0.5f, Dist2D(pos, op));
                                gx += (op[0] - pos[0]) / d; gy += (op[1] - pos[1]) / d;
                                break;
                            }
                        }
                    }
                    const float gl = std::hypot(gx, gy);
                    if (gl > 0.1f) {
                        float goal[3] = { pos[0] + (gx / gl) * (220.f * kU), pos[1] + (gy / gl) * (220.f * kU), pos[2] };
                        GroundZ(goal, goal[2]);
                        SetMoveGoal(s, goal, 0.85f, false, false);
                    }
                }
                if (s.hasMoveGoal && now < s.downedCrawlUntil && Dist2D(pos, s.moveGoal) > 0.6f) {
                    SetSoldierPose(s, "down_crawl", true);
                } else {
                    ClearMoveGoal(s);
                    SetSoldierPose(s, "down_idle", true);
                }
                return;
            }

            // Update perception & awareness
            const uint32_t previousPrimary = s.primaryUid;
            UpdatePerception(s, actor, pos, yaw, dt, now);

            Contact* prim = nullptr;
            for (auto& c : s.contacts) if (c.entUid == s.primaryUid && c.confirmed) { prim = &c; break; }

            // Update awareness state machine (exact sv_brain.lua)
            if (prim) {
                if (prim->visible) {
                    if (s.aware != AWARE_ENGAGED) {
                        s.reactUntil = now + RandRange(arch.reactionMin, arch.reactionMax);
                        s.engagedAt = now;
                        s.lastReacq = prim->reacquired;
                        s.aware = AWARE_ENGAGED;
                        s.awareSince = now;
                        if (now >= s.nextBarkAt) {
                            PlayIncheonCombatBark(VoiceOf(s), "alert", actor);
                            s.nextBarkAt = now + RandRange(6.0f, 11.0f);
                        }
                        // Share contact to same-faction allies within 1300u (33m)
                        for (auto& ally : gSoldiers) {
                            if (ally.uid == s.uid || ally.allied != s.allied || !IsLiveSoldier(ally)) continue;
                            float aPos[3];
                            if (!GetPos(FindSimObj(ally.uid), aPos) || Dist2D(pos, aPos) > 1300.f * kU) continue;
                            bool has = false;
                            for (auto& ac : ally.contacts) if (ac.entUid == prim->entUid) { ac.confirmed = true; has = true; break; }
                            if (!has) {
                                Contact sc = *prim; sc.visible = false; sc.baseUnc = 64.f * kU; sc.source = 4;
                                ally.contacts.push_back(sc);
                            }
                        }
                    } else if (prim->entUid != previousPrimary || prim->reacquired > s.lastReacq) {
                        s.lastReacq = prim->reacquired;
                        s.reactUntil = now + RandRange(arch.reactionMin, arch.reactionMax) * 0.5f;
                        s.engagedAt = now;
                    }
                    s.searching = false;
                } else {
                    const double lost = now - (std::max)(prim->seenAt, prim->heardAt);
                    if (s.aware == AWARE_ENGAGED && lost > arch.loseContact) {
                        s.aware = AWARE_SEARCHING; s.awareSince = now;
                        s.searching = true; s.searchStart = now; s.searchIdx = 0;
                        s.searchPauseUntil = 0.0;
                        // Own points until the squad plans a coordinated search (UpdateSquadTacticsTick).
                        s.searchAssigned = false; s.searchOverwatch = false;
                        memcpy(s.searchPos, prim->pos, sizeof(s.searchPos));
                        s.searchPts.clear();
                        s.searchPts.push_back({ prim->pos[0], prim->pos[1], prim->pos[2] });
                        for (int k = 0; k < 3; ++k) {
                            const float ang = RandRange(0.f, 2.f * kPi);
                            const float r = RandRange(4.f, 14.f);
                            float sp[3] = { prim->pos[0] + cosf(ang) * r, prim->pos[1] + sinf(ang) * r, prim->pos[2] };
                            GroundZ(sp, sp[2]);
                            s.searchPts.push_back({ sp[0], sp[1], sp[2] });
                        }
                    } else if (s.aware == AWARE_SEARCHING && now - s.searchStart > arch.searchTime) {
                        s.aware = AWARE_UNAWARE; s.awareSince = now;
                        s.heightenedUntil = now + 90.0;
                        s.searching = false;
                        for (auto& c : s.contacts) { c.confirmed = false; c.meter = 0.f; }
                    } else if (s.aware < AWARE_ALERTED) {
                        s.aware = (lost < 30.0) ? AWARE_ALERTED : AWARE_SEARCHING;
                        s.awareSince = now;
                    }
                }
            } else {
                if (s.aware == AWARE_ENGAGED || s.aware == AWARE_ALERTED) {
                    s.aware = AWARE_UNAWARE; s.awareSince = now; s.heightenedUntil = now + 90.0;
                } else if (s.aware == AWARE_SEARCHING && now - s.searchStart > arch.searchTime) {
                    s.aware = AWARE_UNAWARE; s.awareSince = now; s.heightenedUntil = now + 90.0; s.searching = false;
                } else if ((s.aware == AWARE_UNAWARE || s.aware == AWARE_SUSPICIOUS) && s.hasStimulus && now - s.stimAt < 20.0) {
                    if (s.aware != AWARE_SUSPICIOUS) { s.aware = AWARE_SUSPICIOUS; s.awareSince = now; }
                } else if (s.aware == AWARE_SUSPICIOUS && now - s.awareSince > 20.0) {
                    s.aware = AWARE_UNAWARE; s.awareSince = now;
                }
            }

            const bool fighting = prim && (s.aware == AWARE_ENGAGED || s.aware == AWARE_ALERTED);
            const bool stayProne = gCfg.coverProneEnabled && fighting && !s.patientUid && s.rvbClaimId < 0 &&
                !s.inCqbTeam && !s.cqbOutside && s.moraleState != MORALE_BROKEN &&
                !(s.sqRole == SQROLE_MANEUVER && s.hasSquadGoal && Dist2D(pos, s.squadGoal) > 100.f * kU);
            if (UpdateProne(s, actor, pos, stayProne ? prim : nullptr, dt, now)) return;
            if (!fighting) {
                if (s.covPhase != COV_NONE) s.stance = STANCE_STAND;
                s.covPhase = COV_NONE;
                s.bipodBraced = false;
                if (s.activeSlot != SLOT_PRIMARY && !s.launching) SwitchSoldierWeapon(s, actor, SLOT_PRIMARY, now);
            }

            // Priority 4: Approaching claimed RVB Emplacement
            if (s.rvbClaimId >= 0) {
                auto* emp = FindEmplacement(s.rvbClaimId);
                if (!gCfg.rvbEnabled || !emp || emp->gunnerUid || emp->playerMounted || s.moraleState == MORALE_BROKEN || now - s.rvbClaimAt > 12.0) {
                    if (emp) {
                        if (emp->claimedBy == s.uid) emp->claimedBy = 0;
                        float seat[3]; EmplacementSeatPos(*emp, seat);
                        MarkFailedGoal(s, seat, now);
                    }
                    s.rvbClaimId = -1;
                    s.rvbCooldown = now + 20.0;
                } else {
                    float seat[3]; EmplacementSeatPos(*emp, seat);
                    if (Dist2D(pos, seat) <= 1.35f) {
                        emp->gunnerUid = s.uid; emp->claimedBy = 0; emp->quietSince = now;
                        s.rvbGunId = emp->id; s.rvbClaimId = -1;
                        s.inMelee = false;
                        if (IncheonEquippedWeapon(actor)) {
                            DropOrStripWeapon(actor);
                            s.weaponUnequipped = true;
                        }
                        ClearMoveGoal(s);
                        Log("infantryai: %s (%08X) MOUNTED DShK #%d!", arch.label, s.uid, emp->id);
                    } else {
                        SetMoveGoal(s, seat, 3.6f, true, false);
                    }
                    return;
                }
            }

            // Priority 5: Medic Duty (sv_casualty.lua)
            if (s.patientUid) {
                auto* pt = FindSoldier(s.patientUid);
                void* pObj = pt ? FindSimObj(pt->uid) : nullptr;
                float pPos[3]{};
                if (!pt || !pt->downed || pt->treated || !pObj || !GetPos(pObj, pPos) ||
                    (!s.medicTreating && now - s.medicAssignedAt > 25.0)) {
                    s.patientUid = 0; s.medicTreating = false;
                    SetSoldierPose(s, nullptr, false);
                } else {
                    // Pause medic approach to fight if enemy visible within 800u (20.3m)
                    if (!s.medicTreating && prim && prim->visible && Dist2D(pos, prim->pos) < 800.f * kU) {
                        // Fall through to combat!
                    } else {
                        const float dist = Dist2D(pos, pPos);
                        if (dist > 60.f * kU && !s.medicTreating) {
                            SetMoveGoal(s, pPos, dist > 300.f * kU ? 3.8f : 2.3f, dist > 300.f * kU, false);
                            ApplyAIEngagement(s, actor, nullptr, false, now);
                            SetSoldierPose(s, nullptr, false);
                        } else {
                            ClearMoveGoal(s);
                            SmoothFaceActor(actor, pPos, static_cast<float>(dt), 200.f);
                            ApplyAIEngagement(s, actor, nullptr, false, now);
                            if (!s.medicTreating) {
                                s.medicTreating = true;
                                s.medicTreatStart = now;
                                Log("infantryai: medic %s (%08X) treating downed %s (%08X)",
                                    arch.label, s.uid, kArch[pt->role].label, pt->uid);
                            }
                            SetSoldierPose(s, s.medicBuddyLift ? "buddy_help" : "medic_heal", true);
                            if (now - s.medicTreatStart >= (s.medicBuddyLift ? 3.5 : 5.0)) {
                                pt->treated = true;
                                s.patientUid = 0;
                                s.medicTreating = false;
                                SetSoldierPose(s, nullptr, false);
                            }
                        }
                        return;
                    }
                }
            }

            // A soldier that recovered its nerve picks a weapon up again.
            if (s.fledUnarmed && s.moraleState != MORALE_BROKEN && !s.inMelee) {
                EquipWeaponSet(actor, PrimaryWeaponOf(s));
                s.activeSlot = SLOT_PRIMARY;
                s.weaponUnequipped = false;
                s.fledUnarmed = false;
            }

            // Priority 6: Morale Broken (Panic / Retreat / Surrender)
            if (s.moraleState == MORALE_BROKEN) {
                s.panic = true;
                // Broken soldiers throw their weapon away and run; no spraying over the shoulder.
                if (!s.fledUnarmed && !s.inMelee) {
                    DropOrStripWeapon(actor);
                    s.weaponUnequipped = true;
                    s.fledUnarmed = true;
                    s.covPhase = COV_NONE;
                }
                // Surrender check (sv_morale.lua: visible threat < 500u = 12.7m, helpers==0 within 600u OR hp < 50%, 65% roll)
                if (gCfg.surrenderEnabled && !s.fromIncheon && prim && prim->visible &&
                    Dist2D(pos, prim->pos) < 500.f * kU && !s.surrenderRolled) {
                    int helpers = 0;
                    for (const auto& o : gSoldiers) {
                        if (o.uid != s.uid && o.allied == s.allied && IsLiveSoldier(o)) {
                            float op[3];
                            if (GetPos(FindSimObj(o.uid), op) && Dist2D(pos, op) < 600.f * kU) ++helpers;
                        }
                    }
                    if (helpers == 0 || GetHealthFrac(actor) < 0.5f) {
                        s.surrenderRolled = true;
                        if (Rand01() < 0.65f) {
                            s.moraleState = MORALE_SURRENDERED;
                            s.moraleSince = now;
                            s.panic = false;
                            s.covPhase = COV_NONE;
                            s.pronePhase = PRONE_NONE;
                            ClearMoveGoal(s);
                            DropOrStripWeapon(actor);
                            ApplyAIEngagement(s, actor, nullptr, false, now);
                            SetSoldierPose(s, "surrender_down", false);
                            Log("infantryai: %s (%08X) SURRENDERED (dropped weapon, hands up!)", arch.label, s.uid);
                            return;
                        }
                    }
                }

                // Flee 1200u (30.5m) away from threat while panic-spraying
                if (prim) {
                    if (!s.hasFleeGoal || Dist2D(s.fleeThreatOrigin, prim->pos) > 400.f * kU) {
                        const float dx = pos[0] - prim->pos[0], dy = pos[1] - prim->pos[1];
                        const float d = (std::max)(0.5f, std::hypot(dx, dy));
                        s.fleeGoal[0] = pos[0] + (dx / d) * (1200.f * kU);
                        s.fleeGoal[1] = pos[1] + (dy / d) * (1200.f * kU);
                        s.fleeGoal[2] = pos[2];
                        GroundZ(s.fleeGoal, s.fleeGoal[2]);
                        memcpy(s.fleeThreatOrigin, prim->pos, sizeof(s.fleeThreatOrigin));
                        s.hasFleeGoal = true;
                    }
                    if (Dist2D(pos, s.fleeGoal) > 80.f * kU) {
                        SetMoveGoal(s, s.fleeGoal, 4.1f, true, false);
                        // Panic spray-and-pray while running if target < 1200u
                        if (prim->visible && Dist2D(pos, prim->pos) < 1200.f * kU) {
                            if (now >= s.nextPanicSprayAt) {
                                s.panicSprayUntil = now + RandRange(0.7f, 1.1f);
                                s.nextPanicSprayAt = s.panicSprayUntil + RandRange(1.0f, 2.0f);
                            }
                            s.allowFiring = !s.fledUnarmed && (now < s.panicSprayUntil);
                            ApplyAIEngagement(s, actor, s.allowFiring ? prim->entPtr : nullptr, s.allowFiring, now);
                        } else {
                            s.allowFiring = false;
                            ApplyAIEngagement(s, actor, nullptr, false, now);
                        }
                        SetSoldierPose(s, nullptr, false);
                    } else {
                        // Stop at the retreat point and face the threat.
                        ClearMoveGoal(s);
                        s.stance = s.fromIncheon ? STANCE_STAND : STANCE_CROUCH;
                        const bool canFire = !s.fledUnarmed && prim->visible && Dist2D(pos, prim->pos) < 2500.f * kU;
                        s.allowFiring = canFire;
                        ApplyAIEngagement(s, actor, canFire ? prim->entPtr : nullptr, canFire, now);
                        SetSoldierPose(s, (canFire || s.fromIncheon) ? nullptr : "crouch_hide", true);
                    }
                    return;
                }
                // TIF MO.BrokenThink: a broken soldier with nobody in sight still falls back
                // (the port let it resume duty unarmed).
                if (Dist2D(pos, s.spawnPos) > 3.f) SetMoveGoal(s, s.spawnPos, 3.6f, true, false);
                else ClearMoveGoal(s);
                ApplyAIEngagement(s, actor, nullptr, false, now);
                SetSoldierPose(s, nullptr, false);
                return;
            }

            // Priority 6.5: Close-quarters hand-to-hand. Both soldiers ditch their weapons and
            // fight until one of them is dead; nobody steps back and re-arms mid-fight.
            const auto startMelee = [&](Soldier& who, void* whoActor, uint32_t opponentUid) {
                who.inMelee = true;
                who.meleeSince = now;
                who.meleeFarSince = 0.0;
                who.meleeTargetUid = opponentUid;
                who.lockedTargetUid = opponentUid;
                who.targetLockUntil = now + 30.0;
                who.covPhase = COV_NONE;
                who.pronePhase = PRONE_NONE;
                who.blindFiring = false;
                who.allowFiring = false;
                who.launching = false;
                ClearMoveGoal(who);
                SetSoldierPose(who, nullptr, false);
                if (!who.weaponUnequipped) { DropOrStripWeapon(whoActor); who.weaponUnequipped = true; }
            };
            if (s.inMelee) {
                void* foe = s.meleeTargetUid ? FindSimObj(s.meleeTargetUid) : nullptr;
                float foePos[3]{};
                const bool foeAlive = foe && IsLivingSimObject(foe) && GetHealthFrac(foe) > 0.001f && GetPos(foe, foePos);
                const float foeDist = foeAlive ? Dist2D(pos, foePos) : 999.f;
                if (foeAlive && foeDist > 12.f) {
                    if (s.meleeFarSince == 0.0) s.meleeFarSince = now;
                } else {
                    s.meleeFarSince = 0.0;
                }
                if (gCfg.cqbMeleeEnabled && foeAlive && (s.meleeFarSince == 0.0 || now - s.meleeFarSince < 4.0)) {
                    s.allowFiring = false;
                    s.lockedTargetUid = s.meleeTargetUid;
                    s.targetLockUntil = now + 30.0;
                    SetSoldierPose(s, nullptr, false);
                    // Close the distance on foot, then let the native brawler AI do the fighting.
                    if (foeDist > 2.2f) SetMoveGoal(s, foePos, 3.4f, true, false);
                    else ClearMoveGoal(s);
                    ApplyAIEngagement(s, actor, foe, true, now);
                    return;
                }
                // The opponent is dead (or got away): pick the weapon back up.
                s.inMelee = false;
                s.meleeTargetUid = 0;
                s.meleeFarSince = 0.0;
                s.targetLockUntil = 0.0;
                if (s.weaponUnequipped && !s.fledUnarmed) {
                    EquipWeaponSet(actor, PrimaryWeaponOf(s));
                    s.weaponUnequipped = false;
                    s.activeSlot = SLOT_PRIMARY;
                }
            } else if (gCfg.cqbMeleeEnabled && prim && prim->visible && prim->entPtr && IsLivingSimObject(prim->entPtr) &&
                       Dist2D(pos, prim->pos) < 3.0f && !s.launching && s.rvbGunId < 0 &&
                       s.moraleState != MORALE_BROKEN) {
                startMelee(s, actor, prim->entUid);
                ApplyAIEngagement(s, actor, prim->entPtr, true, now);
                // The other soldier is pulled into the same fight.
                if (auto* other = FindSoldier(prim->entUid); other && IsLiveSoldier(*other) && !other->inMelee &&
                    other->rvbGunId < 0 && other->moraleState != MORALE_SURRENDERED) {
                    startMelee(*other, prim->entPtr, s.uid);
                }
                Log("infantryai: %s (%08X) hand-to-hand with %08X at %.1f m (weapons dropped, to the death)",
                    arch.label, s.uid, prim->entUid, Dist2D(pos, prim->pos));
                return;
            }

            // Priority 7: AT Gunner Launcher Sequence (sv_launcher.lua)
            if (s.launching) {
                if (!gCfg.rpgEnabled || !prim || !prim->visible || s.moraleState >= MORALE_SHAKEN || now - s.launchStartAt > 8.3 || s.inCqbTeam) {
                    s.launching = false;
                    SwitchSoldierWeapon(s, actor, SLOT_PRIMARY, now);
                } else {
                    ClearMoveGoal(s);
                    SmoothFaceActor(actor, prim->pos, static_cast<float>(dt), 240.f);
                    const bool ready = (now >= s.launchReadyAt);
                    s.allowFiring = ready;
                    ApplyAIEngagement(s, actor, prim->entPtr, true, now);
                    if (s.launchHoldUntil > 0.0 && now >= s.launchHoldUntil) {
                        s.launching = false;
                        s.launchHoldUntil = 0.0;
                        SwitchSoldierWeapon(s, actor, SLOT_PRIMARY, now);
                    }
                    return;
                }
            }

            // Priority 8: Active CQB Room-by-Room Clearing
            if (s.inCqbTeam || s.cqbOutside) {
                const float distGoal = Dist2D(pos, s.cqbGoal);
                if (distGoal > 32.f * kU) {
                    const bool sprint = (distGoal > 220.f * kU);
                    SetMoveGoal(s, s.cqbGoal, sprint ? 3.5f : 2.1f, sprint, false);
                } else {
                    ClearMoveGoal(s);
                    SmoothFaceActor(actor, s.cqbLook, static_cast<float>(dt), 240.f);
                }
                // Suppress distant shooting while uncommitted in STACK (unless enemy < 220u or recently hurt)
                const bool inStack = s.inCqbTeam && !s.cqbReleased;
                const bool fireOk = prim && prim->visible && (!inStack || Dist2D(pos, prim->pos) < 220.f * kU || now - s.lastHurtAt < 3.0);
                s.allowFiring = fireOk;
                ApplyAIEngagement(s, actor, fireOk ? prim->entPtr : nullptr, fireOk, now);
                if (s.cqbOutside && distGoal <= 45.f * kU) s.stance = STANCE_CROUCH;
                // Marksman prefers sidearm indoors in CQB
                if (arch.secondaryBelow > 0.f && s.activeSlot != SLOT_SECONDARY) SwitchSoldierWeapon(s, actor, SLOT_SECONDARY, now);
                SetSoldierPose(s, nullptr, false);
                return;
            }

            // Give alerted fireteams their assigned maneuver while they look for the enemy.
            if (prim && (s.aware == AWARE_ENGAGED ||
                         (s.aware == AWARE_ALERTED && s.sqRole == SQROLE_MANEUVER && s.hasSquadGoal))) {
                const float dist = Dist2D(pos, prim->pos);
                const float ddx = (prim->pos[0] - pos[0]) / (std::max)(0.1f, dist);
                const float ddy = (prim->pos[1] - pos[1]) / (std::max)(0.1f, dist);
                s.faceDir[0] = ddx; s.faceDir[1] = ddy;

                // Marksman sidearm switching (<450u = 11.4m -> TT-33; >1.4x = 16.0m -> Mosin)
                if (arch.secondaryBelow > 0.f && !s.launching) {
                    if (s.activeSlot == SLOT_PRIMARY && dist < arch.secondaryBelow)
                        SwitchSoldierWeapon(s, actor, SLOT_SECONDARY, now);
                    else if (s.activeSlot == SLOT_SECONDARY && dist > arch.secondaryBelow * 1.4f)
                        SwitchSoldierWeapon(s, actor, SLOT_PRIMARY, now);
                }

                // ---- Hand grenade: finish a throw in progress -----------------------------
                if (s.grenadePrepUntil > 0.0) {
                    if (!gCfg.grenadesEnabled) {
                        s.grenadePrepUntil = 0.0;
                        SetSoldierPose(s, nullptr, false);
                    } else {
                        ClearMoveGoal(s);
                        s.holdPosition = true;
                        s.allowFiring = false;
                        SetSoldierPose(s, "grenade_throw", false, true); // arms and torso; legs keep their stance
                        SmoothFaceActor(actor, s.grenadeTarget, static_cast<float>(dt), 300.f);
                        if (now >= s.grenadePrepUntil) {
                            const float range = Dist2D(pos, s.grenadeTarget);
                            const float ang = RandRange(0.f, 2.f * kPi), miss = RandRange(0.f, 1.6f);
                            PendingGrenade g{};
                            g.pos[0] = s.grenadeTarget[0] + cosf(ang) * miss;
                            g.pos[1] = s.grenadeTarget[1] + sinf(ang) * miss;
                            g.pos[2] = s.grenadeTarget[2];
                            GroundZ(g.pos, g.pos[2]);
                            {   // the visible M67 leaves the hand and lies at the landing point until the blast
                                const float hand[3] = { pos[0] + s.faceDir[0] * 0.35f, pos[1] + s.faceDir[1] * 0.35f, pos[2] + 1.6f };
                                GrenadePropLaunch(hand, g.pos, range / 16.f, 1.0f);
                            }
                            g.detonateAt = now + 1.0 + range / 16.0; // flight, then a short fuse
                            g.throwerUid = s.uid;
                            gGrenades.push_back(g);
                            s.grenadePrepUntil = 0.0;
                            SetSoldierPose(s, nullptr, false);
                            --s.grenadesLeft;
                            Log("infantryai: %s (%08X) threw a grenade %.0f m (%d left)", arch.label, s.uid, range, s.grenadesLeft);
                        }
                        return;
                    }
                }
                // ---- Hand grenade: decide. Never spammed: two per soldier, 40-70 s between a
                // soldier's throws, 18 s between throws of one squad, and only at a worthwhile
                // target with no friend (or the player, for allies) near the blast.
                if (gCfg.grenadesEnabled && s.grenadesLeft > 0 && now >= s.nextGrenadeAt && now >= s.nextGrenadeCheck && !s.indoor &&
                    s.moraleState == MORALE_STEADY && s.covPhase != COV_MOVE && !s.inMelee && !s.launching &&
                    dist >= 9.f && dist <= 30.f && now - (std::max)(prim->seenAt, prim->heardAt) < 2.5) {
                    s.nextGrenadeCheck = now + 1.5;
                    auto* sq = FindSquad(s.squadId);
                    // One grenade per side every 25 s at most, however many squads are fighting.
                    static double nextSideGrenade[2];
                    if ((!sq || now >= sq->nextGrenadeAt) && now >= nextSideGrenade[s.allied ? 1 : 0]) {
                        int cluster = 0;
                        bool friendNear = false;
                        for (const auto& o : gSoldiers) {
                            if (o.uid == s.uid || !IsLiveSoldier(o)) continue;
                            float op[3];
                            if (!GetPos(FindSimObj(o.uid), op)) continue;
                            const float d = Dist2D(op, prim->pos);
                            if (o.allied != s.allied && d < 5.5f) ++cluster;
                            if (o.allied == s.allied && d < 10.f) friendNear = true;
                        }
                        float playerPos[3];
                        if (GetPos(LocalPlayer(), playerPos)) {
                            const float d = Dist2D(playerPos, prim->pos);
                            if (s.allied && d < 11.f) friendNear = true;
                            if (!s.allied && d < 5.5f) ++cluster;
                        }
                        const bool dugIn = now - prim->firstSeenHpAt >= 10.0;
                        const bool worth = cluster >= 3 || (cluster == 2 && Rand01() < 0.35f) ||
                                           (dugIn && cluster >= 1 && Rand01() < 0.2f);
                        if (worth && !friendNear) {
                            memcpy(s.grenadeTarget, prim->pos, 12);
                            // The grenade leaves the hand about two thirds through the throw clip.
                            s.grenadePrepUntil = now + Clampf(ClipDuration("grenade_throw") * 0.65f, 1.0f, 1.8f);
                            s.nextGrenadeAt = now + RandRange(40.f, 70.f);
                            if (sq) sq->nextGrenadeAt = now + 18.0;
                            nextSideGrenade[s.allied ? 1 : 0] = now + 25.0;
                            if (s.covPhase != COV_NONE) LeaveCover(s, false, now);
                            ApplyAIEngagement(s, actor, nullptr, false, now);
                            PlayIncheonCombatBark(VoiceOf(s), "assault", actor);
                            Log("infantryai: %s (%08X) preparing a grenade (cluster=%d dugIn=%d range=%.0f m)",
                                arch.label, s.uid, cluster, dugIn ? 1 : 0, dist);
                            return;
                        }
                    }
                }

                // AT Gunner launcher consideration (vehicles, clusters >=3 in 250u, dug-in >=8s, 10% lone)
                if (gCfg.rpgEnabled && arch.hasLauncher && s.rocketsLeft > 0 && s.moraleState == MORALE_STEADY && !s.indoor &&
                    now >= s.nextLauncherCheck && now >= s.nextLauncherUse && prim->visible &&
                    dist >= 500.f * kU && dist <= 2600.f * kU) {
                    s.nextLauncherCheck = now + 1.5;
                    auto* sq = FindSquad(s.squadId);
                    if (!sq || now >= sq->nextLauncherAt) {
                        int cluster = 0;
                        bool allyTooClose = false;
                        for (const auto& o : gSoldiers) {
                            if (!IsLiveSoldier(o)) continue;
                            float op[3];
                            if (!GetPos(FindSimObj(o.uid), op)) continue;
                            if (o.allied != s.allied && Dist2D(op, prim->pos) < 250.f * kU) ++cluster;
                            if (o.allied == s.allied && Dist2D(op, prim->pos) < 320.f * kU) allyTooClose = true;
                        }
                        const bool dugIn = (now - prim->firstSeenHpAt >= 8.0);
                        const bool worth = prim->isVehicle || cluster >= 3 || dugIn || (Rand01() < 0.10f);
                        if (worth && !allyTooClose) {
                            s.launching = true;
                            s.covPhase = COV_NONE;
                            s.pronePhase = PRONE_NONE;
                            s.launchStartAt = now;
                            s.launchReadyAt = now + RandRange(0.9f, 1.3f);
                            s.launchHoldUntil = 0.0;
                            SwitchSoldierWeapon(s, actor, SLOT_LAUNCHER, now);
                            PlayIncheonCombatBark(VoiceOf(s), "combat", actor);
                            Log("infantryai: AT Gunner (%08X) switching to RPG-7 (cluster=%d dugIn=%d veh=%d)",
                                s.uid, cluster, dugIn ? 1 : 0, prim->isVehicle ? 1 : 0);
                            return;
                        }
                    }
                }

                // Opportunistic RVB Emplacement claiming (sv_rvb.lua: 70% every 2s within 900u = 22.9m)
                if (gCfg.rvbEnabled && s.role != ROLE_LEADER && s.rvbClaimId < 0 && now >= s.rvbCooldown && now >= s.nextRvbScan) {
                    s.nextRvbScan = now + 2.0;
                    if (Rand01() < 0.70f) {
                        for (auto& emp : gEmplacements) {
                            if (emp.gunnerUid || emp.playerMounted || emp.claimedBy || emp.postedGunnerUid) continue;
                            float seat[3]; EmplacementSeatPos(emp, seat);
                            if (IsRecentlyFailedGoal(s, seat, now)) continue;
                            if (!SnapToNativeNavMesh(seat, 3.0f)) continue;
                            if (Dist2D(pos, emp.pos) <= 900.f * kU && dist >= 250.f * kU && dist <= 5000.f * kU && EmplacementInArc(emp, prim->pos)) {
                                s.rvbClaimId = emp.id; s.rvbClaimAt = now; emp.claimedBy = s.uid;
                                s.covPhase = COV_NONE; s.pronePhase = PRONE_NONE;
                                Log("infantryai: %s (%08X) claimed DShK #%d", arch.label, s.uid, emp.id);
                                return;
                            }
                        }
                    }
                }

                // ---- Cover State Machine (sv_cover_behave.lua + sv_cover_mw.lua) ----
                if (gCfg.coverProneEnabled) {
                    if (now >= s.nextCoverWantRoll) {
                        s.nextCoverWantRoll = now + RandRange(5.0f, 9.0f);
                        s.wantCover = (Rand01() < arch.coverUse + s.supp * 0.5f);
                    }

                    // Leave cover if maneuvering > 360u (9.1m) away from squad maneuver goal
                    // Not when the squad leash is what put the cover there: with a leash the search is
                    // centred on the leash, the cover it finds is far from the maneuver goal, and
                    // this rule then dropped it and searched again ten times a second.
                    {
                        float leashC[3]{}, leashR = 0.f;
                        const bool leashHeld = SquadLeash(s, leashC, leashR) && Dist2D(s.squadGoal, leashC) > leashR;
                        if (s.covPhase != COV_NONE && s.sqRole == SQROLE_MANEUVER && s.hasSquadGoal && !leashHeld &&
                            now - s.covEnteredAt > 3.0 && Dist2D(s.cov.pos, s.squadGoal) > 360.f * kU) {
                            LeaveCover(s, false, now);
                            s.nextCoverSearch = now + 1.0;
                        }
                    }

                    // Seek cover if not in cover and wantCover
                    if (s.covPhase == COV_NONE && s.wantCover && now >= s.nextCoverSearch) {
                        s.nextCoverSearch = now + (s.indoor ? RandRange(4.0f, 6.0f) : RandRange(2.5f, 4.0f));
                        const float* center = (s.sqRole == SQROLE_MANEUVER && s.hasSquadGoal) ? s.squadGoal : pos;
                        const float radius = (s.sqRole == SQROLE_MANEUVER) ? 380.f * kU : (s.indoor ? 400.f * kU : 650.f * kU);
                        const float maxTrav = (s.sqRole == SQROLE_MANEUVER) ? (s.indoor ? 800.f * kU : 1600.f * kU) : (s.indoor ? 550.f * kU : 900.f * kU);
                        CoverSpot found;
                        if (FindBestCover(s, pos, prim->pos, center, radius, maxTrav, now, found)) {
                            ++gStats.coverSought;
                            s.cov = found;
                            s.covPhase = COV_MOVE;
                            s.covEnteredAt = now;
                            s.covNextCheck = now + 1.5;
                            s.coverSearchFailed = false;
                            if (s.supp > 0.4f && now >= s.nextBarkAt) {
                                PlayIncheonCombatBark(VoiceOf(s), "advance", actor);
                                s.nextBarkAt = now + 7.0;
                            }
                        } else {
                            s.coverSearchFailed = true;
                        }
                    }

                    if (s.covPhase != COV_NONE && UpdateCover(s, actor, pos, *prim, dt, now)) return;
                } else if (s.covPhase != COV_NONE) {
                    LeaveCover(s, false, now);
                }

                // ---- Open-field Maneuver & Engagement ----
                SetSoldierPose(s, nullptr, false);
                if (s.sqRole == SQROLE_MANEUVER && s.hasSquadGoal && Dist2D(pos, s.squadGoal) > 100.f * kU) {
                    const float dg = Dist2D(pos, s.squadGoal);
                    const bool sprint = (dg > 180.f * kU && s.supp < 0.35f);
                    const bool moveShoot = prim->visible && !sprint && dg < 4.5f;
                    SetMoveGoal(s, s.squadGoal, sprint ? 3.8f : 2.4f, sprint, moveShoot);
                    s.allowFiring = moveShoot;
                    ApplyAIEngagement(s, actor, moveShoot ? prim->entPtr : nullptr, moveShoot, now);
                    return;
                }

                if (gCfg.coverProneEnabled && !s.hasMoveGoal && !s.indoor && now - s.lastProneAt > 8.0 && now >= s.nextProneCheck) {
                    s.nextProneCheck = now + 0.5;
                    const bool pinned = s.supp > 0.65f && (!s.wantCover || s.coverSearchFailed) &&
                                        Rand01() < arch.proneChance;
                    const bool longRange = arch.longRangeProne && prim->visible && dist > 1400.f * kU &&
                                           s.supp < 0.5f && Rand01() < 0.3f;
                    if ((pinned || longRange) && StartProne(s, actor, pos, yaw, pinned, now)) return;
                }

                if (prim->visible) {
                    if (dist > arch.prefRangeMax && s.moraleState == MORALE_STEADY && s.sqRole != SQROLE_BASE) {
                        const float wantDist = (std::max)(4.f, arch.prefRangeMax * 0.75f);
                        float g[3] = { prim->pos[0] - ddx * wantDist, prim->pos[1] - ddy * wantDist, prim->pos[2] };
                        GroundZ(g, g[2]);
                        ClampToLeash(s, g);
                        const bool sprint = (dist - arch.prefRangeMax * 0.85f > 200.f * kU && s.supp < 0.25f);
                        const bool moveShoot = !sprint && (dist - wantDist) < 4.5f;
                        s.shiftUntil = 0.0;
                        SetMoveGoal(s, g, sprint ? 3.8f : 2.3f, sprint, moveShoot);
                    } else if (dist < arch.prefRangeMin) {
                        float g[3] = { pos[0] - ddx * (280.f * kU), pos[1] - ddy * (280.f * kU), pos[2] };
                        GroundZ(g, g[2]);
                        ClampToLeash(s, g);
                        s.shiftUntil = 0.0;
                        SetMoveGoal(s, g, 2.2f, false, true);
                    } else {
                        // TIF engage(): step 110-240u sideways (away from the blocker) when a friend
                        // blocked the shot in the last second, and otherwise shift every 4-9 s with
                        // chance 0.25 + 0.3 * aggression.
                        const bool blocked = now - s.ffBlockedAt < 1.0;
                        if ((blocked || now > s.nextShiftAt) && now >= s.shiftUntil) {
                            s.nextShiftAt = now + RandRange(4.0f, 9.0f);
                            if (blocked || Rand01() < 0.25f + arch.aggression * 0.3f) {
                                float sx = -ddy, sy = ddx;
                                if (Rand01() < 0.5f) { sx = -sx; sy = -sy; }
                                float bp[3];
                                void* pl = LocalPlayer();
                                void* blocker = !blocked ? nullptr :
                                    ((pl && s.ffBlockerUid == Rd<uint32_t>(pl, 0x48)) ? pl : FindSimObj(s.ffBlockerUid));
                                if (blocker && GetPos(blocker, bp) && sx * (bp[0] - pos[0]) + sy * (bp[1] - pos[1]) > 0.f) {
                                    sx = -sx; sy = -sy;
                                }
                                const float step = RandRange(110.f, 240.f) * kU;
                                float p[3] = { pos[0] + sx * step, pos[1] + sy * step, pos[2] };
                                if (SnapToNativeNavMesh(p, 2.0f)) {
                                    ClampToLeash(s, p);
                                    SetMoveGoal(s, p, 2.0f, false, true);
                                    // at most one sidestep every 6 s per soldier, so a crowded firing
                                    // line does not shuffle constantly
                                    if (s.hasMoveGoal) { s.shiftUntil = now + 6.0; ++gStats.sidesteps; }
                                }
                            }
                        }
                        if (now < s.shiftUntil && s.hasMoveGoal && Dist2D(pos, s.moveGoal) > s.moveArrival) {
                            SmoothFaceActor(actor, prim->pos, static_cast<float>(dt), 240.f);
                        } else {
                            s.shiftUntil = 0.0;
                            ClearMoveGoal(s);
                            SmoothFaceActor(actor, prim->pos, static_cast<float>(dt), 240.f);
                            if (now >= s.nextStanceRoll) {
                                s.nextStanceRoll = now + RandRange(3.0f, 6.0f);
                                s.stance = (dist > 450.f * kU && Rand01() < arch.crouchChance) ? STANCE_CROUCH : STANCE_STAND;
                            }
                        }
                    }
                    // Keep native AI locked onto prim while engaged (even during brief reactUntil) so aim/volley finishes smoothly!
                    const bool canEngage = (!s.hasMoveGoal || s.moveCombatFace);
                    s.allowFiring = (now >= s.reactUntil && canEngage);
                    ApplyAIEngagement(s, actor, canEngage ? prim->entPtr : nullptr, canEngage, now);
                    if (s.allowFiring && FriendlyFireHold(s, pos, *prim, now)) s.allowFiring = false;
                } else {
                    // Unseen: suppressing fire or reacquire advance
                    const double lost = now - (std::max)(prim->seenAt, prim->heardAt);
                    const double unseen = now - prim->seenAt;
                    const bool suppress = (unseen < 1.2 && arch.aggression > 0.45f) ||
                                          (s.sqRole == SQROLE_BASE && unseen < 3.0);
                    s.allowFiring = suppress;
                    // Keep focus briefly (< 1.0s LOS blip) so native aiming doesn't reset mid-burst
                    const bool holdFocus = suppress || (lost < 1.0);
                    ApplyAIEngagement(s, actor, holdFocus ? prim->entPtr : nullptr, holdFocus, now);
                    if (!suppress && lost > 1.5 && s.moraleState == MORALE_STEADY) {
                        // TIF sv_brain engage(): close in at a tactical walk and stop short of the
                        // last known position (the port sprinted straight onto it).
                        const float keep = (std::max)(4.f, arch.prefRangeMin);
                        float shortOf[3] = { prim->pos[0] - ddx * keep, prim->pos[1] - ddy * keep, prim->pos[2] };
                        GroundZ(shortOf, shortOf[2]);
                        ClampToLeash(s, shortOf);
                        if (dist > keep + 1.5f) SetMoveGoal(s, shortOf, 2.2f, false, true);
                        else { ClearMoveGoal(s); SmoothFaceActor(actor, prim->pos, static_cast<float>(dt), 200.f); }
                    } else {
                        // Holding: keep watching where the enemy was last seen instead of
                        // standing frozen in whatever direction the last move left the soldier.
                        ClearMoveGoal(s);
                        SmoothFaceActor(actor, prim->pos, static_cast<float>(dt), 200.f);
                    }
                }
                return;
            }

            // Priority 10: SEARCHING
            if (s.aware == AWARE_SEARCHING && s.searching &&
                (s.searchOverwatch || s.searchAssigned || !s.searchPts.empty())) {
                SetSoldierPose(s, nullptr, false);
                ApplyAIEngagement(s, actor, nullptr, false, now);
                // TIF search(): look around the last known position, re-aiming every 1.5-3 s.
                auto lookAround = [&](float spreadDeg) {
                    if (now >= s.searchNextLook) {
                        s.searchNextLook = now + RandRange(1.5f, 3.0f);
                        s.scanYaw = atan2f(s.searchPos[1] - pos[1], s.searchPos[0] - pos[0]) +
                                    RandRange(-spreadDeg, spreadDeg) * kDeg2Rad;
                    }
                    const float look[3] = { pos[0] + cosf(s.scanYaw) * 5.f, pos[1] + sinf(s.scanYaw) * 5.f, pos[2] };
                    SmoothFaceActor(actor, look, static_cast<float>(dt), 150.f);
                };
                if (s.searchOverwatch) {
                    // Overwatch: crouch where the last known position is in view and cover the searchers.
                    if (Dist2D(pos, s.searchWatch) > 80.f * kU) {
                        s.stance = STANCE_STAND;
                        if (IsRecentlyFailedGoal(s, s.searchWatch, now)) {
                            // Overwatch unreachable: search the last known position instead.
                            s.searchOverwatch = false;
                            s.searchPts.assign(1, { s.searchPos[0], s.searchPos[1], s.searchPos[2] });
                            s.searchIdx = 0;
                            return;
                        }
                        SetMoveGoal(s, s.searchWatch, 2.0f, false, true);
                        SmoothFaceActor(actor, s.searchPos, static_cast<float>(dt), 180.f);
                    } else {
                        ClearMoveGoal(s);
                        s.stance = STANCE_CROUCH;
                        lookAround(25.f);
                    }
                    return;
                }
                s.stance = STANCE_STAND;
                // Points that cannot be reached are skipped.
                while (s.searchIdx < s.searchPts.size() && IsRecentlyFailedGoal(s, s.searchPts[s.searchIdx].data(), now)) {
                    ++s.searchIdx;
                    s.searchPauseUntil = 0.0;
                }
                if (s.searchIdx >= s.searchPts.size()) {
                    // All points checked: stand and watch until the search times out.
                    ClearMoveGoal(s);
                    lookAround(90.f);
                    return;
                }
                const auto& pt = s.searchPts[s.searchIdx];
                if (Dist2D(pos, pt.data()) > 2.0f && s.searchPauseUntil == 0.0) {
                    float g[3] = { pt[0], pt[1], pt[2] };
                    ClampToLeash(s, g);
                    SetMoveGoal(s, g, 2.1f, false, false);
                    if (Dist2D(g, pt.data()) > 2.0f && Dist2D(pos, g) <= 2.0f) s.searchPauseUntil = now + RandRange(2.0f, 4.0f);
                } else {
                    // Look 2-4 s at each point, then move on.
                    ClearMoveGoal(s);
                    if (s.searchPauseUntil == 0.0) s.searchPauseUntil = now + RandRange(2.0f, 4.0f);
                    else if (now >= s.searchPauseUntil) {
                        s.searchPauseUntil = 0.0;
                        ++s.searchIdx;
                    }
                    lookAround(90.f);
                }
                return;
            }

            // Priority 11: ALERTED / SUSPICIOUS
            if ((s.aware == AWARE_ALERTED && prim) || (s.aware == AWARE_SUSPICIOUS && s.hasStimulus)) {
                SetSoldierPose(s, nullptr, false);
                ApplyAIEngagement(s, actor, nullptr, false, now);
                const float* target = (s.aware == AWARE_ALERTED && prim) ? prim->pos : s.stimPos;
                SmoothFaceActor(actor, target, static_cast<float>(dt), 180.f);
                if (Dist2D(pos, target) > 3.5f && now - s.awareSince > 1.5) {
                    float g[3] = { target[0], target[1], target[2] };
                    ClampToLeash(s, g);
                    SetMoveGoal(s, g, 2.0f, false, true);
                } else {
                    ClearMoveGoal(s);
                }
                return;
            }

            // Priority 12: DUTY (Squad Formations & Orders: FOLLOW / HOLD / REGROUP / ADVANCE / PATROL / FREE)
            SetSoldierPose(s, nullptr, false);
            ApplyAIEngagement(s, actor, nullptr, false, now);
            // TIF duty(): top off a magazine that is below half while nothing is happening.
            if (!Reloading(s) && s.magSize > 0 && s.magAmmo < s.magSize * 0.5f) StartReload(s, now);
            if (auto* sq = FindSquad(s.squadId)) {
                // Determine anchor (player if playerLed, else NPC leader or orderPos)
                float anchor[3]{}; float anchorYaw = sq->orderYaw;
                bool isAnchor = false;
                if (sq->order == ORD_PATROL && !sq->playerLed && DutyPatrol(s, *sq, actor, pos, yaw, dt, now)) return;
                if (sq->order == ORD_HOLD) {
                    memcpy(anchor, sq->orderPos, sizeof(anchor));
                    if (sq->leaderUid == s.uid && !sq->playerLed) {
                        if (Dist2D(pos, anchor) > 80.f * kU) SetMoveGoal(s, anchor, 1.5f, false, false);
                        else ClearMoveGoal(s);
                        return;
                    }
                } else if (sq->order == ORD_ADVANCE) {
                    if (sq->leaderUid == s.uid && !sq->playerLed) {
                        const float da = Dist2D(pos, sq->orderPos);
                        if (da <= 90.f * kU) {
                            sq->order = ORD_HOLD;
                            ClearMoveGoal(s);
                        } else {
                            const bool slow = sq->advanceSlowed || (now - sq->lastContactAt < 25.0) || (da < 1600.f * kU);
                            if (slow) sq->advanceSlowed = true;
                            SetMoveGoal(s, sq->orderPos, slow ? 2.2f : 3.4f, !slow, slow);
                        }
                        return;
                    }
                    if (!GetPos(FindSimObj(sq->leaderUid), anchor)) return;
                    anchorYaw = GetYaw(FindSimObj(sq->leaderUid));
                } else if (sq->order == ORD_FOLLOW || sq->order == ORD_REGROUP ||
                           (sq->order == ORD_PATROL && sq->playerLed)) { // TIF: a player-led patrol is a formation
                    void* leadObj = sq->playerLed ? LocalPlayer() : FindSimObj(sq->leaderUid);
                    if (!leadObj || !GetPos(leadObj, anchor)) return;
                    anchorYaw = GetYaw(leadObj);
                    isAnchor = (!sq->playerLed && sq->leaderUid == s.uid);
                } else {
                    // ORD_FREE: guard post & scan ±70 deg
                    if (Dist2D(pos, s.postPos) > 80.f * kU) SetMoveGoal(s, s.postPos, 1.5f, false, false);
                    else {
                        ClearMoveGoal(s);
                        if (now >= s.nextScanAt) {
                            s.nextScanAt = now + RandRange(2.5f, 5.0f);
                            s.scanYaw = s.postYaw + RandRange(-70.f, 70.f) * kDeg2Rad;
                        }
                        {
                            float look[3] = { pos[0] + cosf(s.scanYaw) * 5.f, pos[1] + sinf(s.scanYaw) * 5.f, pos[2] };
                            SmoothFaceActor(actor, look, static_cast<float>(dt), 120.f);
                        }
                    }
                    return;
                }

                if (!isAnchor) {
                    int slotIdx = 1;
                    for (uint32_t mUid : sq->members) {
                        if (!sq->playerLed && mUid == sq->leaderUid) continue;
                        if (mUid == s.uid) break;
                        ++slotIdx;
                    }
                    const Formation form = (sq->order == ORD_HOLD) ? FORM_LINE : sq->formation;
                    const float spacing = (sq->order == ORD_REGROUP) ? (60.f * kU) : (95.f * kU);
                    float slotPos[3];
                    FormationSlotPos(form, slotIdx, spacing, anchor, anchorYaw, slotPos);
                    const float ds = Dist2D(pos, slotPos);
                    if (ds > 70.f * kU) {
                        const bool run = (ds > 450.f * kU);
                        SetMoveGoal(s, slotPos, run ? 3.7f : 2.1f, run, false);
                    } else {
                        ClearMoveGoal(s);
                        if (sq->order == ORD_REGROUP && now - sq->orderTime > 4.0) sq->order = ORD_FOLLOW;
                        if (now >= s.nextScanAt) {
                            s.nextScanAt = now + RandRange(2.5f, 5.0f);
                            s.scanYaw = anchorYaw + RandRange(-35.f, 35.f) * kDeg2Rad;
                        }
                        {
                            float look[3] = { pos[0] + cosf(s.scanYaw) * 5.f, pos[1] + sinf(s.scanYaw) * 5.f, pos[2] };
                            SmoothFaceActor(actor, look, static_cast<float>(dt), 120.f);
                        }
                    }
                }
            }
        }

        // =========================================================================
        // 14. SPAWNING & SQUAD COMMAND HELPERS
        // =========================================================================
        static void QueueSoldierSpawn(Role role, bool allied, int squadId, const float pos[3], float yaw)
        {
            if (!E.ready) return;
            const Archetype& arch = kArch[role];
            const char* charName = (role == ROLE_ASSAULT || role == ROLE_BREACHER) ? kCharKPAAlt1 :
                                   (role == ROLE_SUPPORT || role == ROLE_MARKSMAN) ? kCharKPAAlt2 : kCharKPA;
            void* cSet = E.findSet(qSymbol{ Hash32(charName) });
            if (!cSet) cSet = E.findSet(qSymbol{ Hash32(kCharKPA) });
            if (!cSet) { Log("infantryai: character set %s missing (is incheon installed?)", charName); return; }

            const char* wepName = arch.kpaPrimary;
            void* wSet = wepName ? E.findSet(qSymbol{ Hash32(wepName) }) : nullptr;
            if (!wSet) {
                // Fallback to Mosin if custom weapon not yet built
                wepName = kWepMosin;
                wSet = E.findSet(qSymbol{ Hash32(wepName) });
            }

            PendingSpawn ps;
            ps.charSet = charName;
            ps.wepSet = wepName ? wepName : "";
            ps.cSet = cSet;
            ps.wSet = wSet;
            ps.role = role;
            ps.allied = allied;
            ps.squadId = squadId;
            ps.xf = {};
            ps.xf.m[0][0] = cosf(yaw);  ps.xf.m[0][1] = sinf(yaw);
            ps.xf.m[1][0] = -sinf(yaw); ps.xf.m[1][1] = cosf(yaw);
            ps.xf.m[2][2] = 1.f;
            ps.xf.m[3][0] = pos[0]; ps.xf.m[3][1] = pos[1]; ps.xf.m[3][2] = pos[2]; ps.xf.m[3][3] = 1.f;
            if (void* orm = E.ormInstance()) {
                E.preload(orm, cSet);
                if (wSet) E.preload(orm, wSet);
            }
            gPending.push_back(std::move(ps));
        }

        static bool QueueEmplacementSpawn(const float pos[3], float yaw, bool fromIncheon = false,
            uint32_t postedGunnerUid = 0)
        {
            if (!E.ready) return false;
            void* pSet = E.findSet(qSymbol{ Hash32(kPropDShK) });
            void* orm = E.ormInstance();
            if (!pSet || !orm) {
                if (!fromIncheon) SetHudNotice("DShK emplacement model not loaded yet");
                return false;
            }
            PendingSpawn ps;
            ps.charSet = kPropDShK;
            ps.cSet = pSet;
            ps.isEmplacement = true;
            ps.fromIncheon = fromIncheon;
            ps.postedGunnerUid = postedGunnerUid;
            ps.baseYaw = yaw;
            ps.xf = {};
            ps.xf.m[0][0] = cosf(yaw);  ps.xf.m[0][1] = sinf(yaw);
            ps.xf.m[1][0] = -sinf(yaw); ps.xf.m[1][1] = cosf(yaw);
            ps.xf.m[2][2] = 1.f;
            ps.xf.m[3][0] = pos[0]; ps.xf.m[3][1] = pos[1]; ps.xf.m[3][2] = pos[2]; ps.xf.m[3][3] = 1.f;
            E.preload(orm, pSet);
            gPending.push_back(std::move(ps));
            return true;
        }

        static void ServicePendingSpawns()
        {
            if (gPending.empty() || !E.ready) return;
            void* orm = E.ormInstance();
            if (!orm) return;

            for (size_t i = 0; i < gPending.size();) {
                auto& p = gPending[i];
                const bool cReady = E.isLoaded(orm, p.cSet);
                const bool wReady = !p.wSet || E.isLoaded(orm, p.wSet);
                if (!cReady || !wReady) {
                    if (++p.frames > (p.fromIncheon ? 7200 : 900)) {
                        E.release(orm, p.cSet);
                        if (p.wSet) E.release(orm, p.wSet);
                        Log("infantryai: spawn preload timed out (%s)", p.charSet.c_str());
                        gPending.erase(gPending.begin() + i);
                    } else ++i;
                    continue;
                }

                char name[64];
                sprintf_s(name, p.isEmplacement ? "sdmod_ia_emp_%u" : "sdmod_ia_sol_%u", gSpawnSeq++);
                const uint32_t uid = Hash32(name);
                void* so = E.spawnXform(qSymbol{ uid }, p.cSet, p.xf, 0, nullptr, nullptr);
                E.release(orm, p.cSet);
                if (p.wSet) E.release(orm, p.wSet);

                if (so && p.isEmplacement) {
                    if (uint8_t* rb = Component(so, kUidRigidBody); rb && E.setMotion) E.setMotion(rb, 0x100);
                    Emplacement e;
                    e.id = gNextEmpId++;
                    e.propUid = uid;
                    e.fromIncheon = p.fromIncheon;
                    e.postedGunnerUid = p.postedGunnerUid;
                    e.pos[0] = p.xf.m[3][0]; e.pos[1] = p.xf.m[3][1]; e.pos[2] = p.xf.m[3][2];
                    e.baseYaw = e.yaw = p.baseYaw;
                    gEmplacements.push_back(e);
                    SetHudNotice("Spawned RVB DShK 12.7mm Tripod Emplacement (E to mount)");
                    Log("infantryai: spawned DShK #%d (%08X) at %.1f %.1f %.1f", e.id, uid, e.pos[0], e.pos[1], e.pos[2]);
                } else if (so) {
                    // Standard encounter ownership + active status
                    if (E.aquire && E.psmInstance && E.suspend && E.changeStatus) {
                        E.aquire(so, false, true, -1);
                        if (void* psm = E.psmInstance()) {
                            E.suspend(psm, so, 1);
                            E.changeStatus(psm, 1, so, "infantryai.cc", __LINE__);
                        }
                    }
                    // Set faction & ensure hostile KPA are hostile to civilians, police, allied KPA, and player
                    if (E.factionInst && E.setFaction) {
                        EnsureHostileFactionStandings();
                        if (void* fi = E.factionInst()) {
                            qSymbol fac{ Hash32(p.allied ? "ALLIED_SPECIAL_1" : "HOSTILE_SPECIAL_1") };
                            E.setFaction(fi, so, &fac);
                        }
                    }
                    // Ensure Sleeping Dogs 8-directional stock gait cycles are sampled for armed combat-strafe fallback
                    PrepareIncheonWalkPose(so);
                    // Set role health
                    if (E.setHealth) {
                        if (auto* comps = Rd<uint8_t*>(so, 0x68)) {
                            if (auto* hc = Rd<uint8_t*>(comps, 0x60)) {
                                *reinterpret_cast<float*>(hc + 0x5C) = static_cast<float>(kArch[p.role].health);
                                E.setHealth(hc, kArch[p.role].health, nullptr);
                            }
                        }
                    }
                    // Immediately enable combat awareness/ranges on hostiles so they never idle passively on spawn
                    if (!p.allied) {
                        if (uint8_t* ai = Component(so, kUidAIEntity)) {
                            ai[kAIHostility] = 1;
                            *reinterpret_cast<float*>(ai + kAIRange0) = 120.f;
                            *reinterpret_cast<float*>(ai + kAIRange1) = 120.f;
                        }
                    }
                    // Equip primary weapon
                    if (!p.wepSet.empty()) EquipWeaponSet(so, p.wepSet.c_str());

                    Soldier s;
                    s.uid = uid;
                    s.lastPtr = so;
                    s.role = p.role;
                    s.allied = p.allied;
                    s.squadId = p.squadId;
                    s.isPro = (p.role == ROLE_LEADER) || (Rand01() < 0.12f);
                    s.moraleScale = s.isPro ? 0.85f : 1.0f;
                    s.morale = BaseMoraleOf(p.role);
                    s.awareSince = gSimNow;
                    s.nextLauncherUse = gSimNow + RandRange(4.0f, 10.0f);
                    s.postPos[0] = p.xf.m[3][0]; s.postPos[1] = p.xf.m[3][1]; s.postPos[2] = p.xf.m[3][2];
                    memcpy(s.spawnPos, s.postPos, sizeof(s.spawnPos));
                    s.moveTrackPos[0] = s.postPos[0]; s.moveTrackPos[1] = s.postPos[1];
                    s.moveTrackAt = gSimNow;
                    s.postYaw = atan2f(p.xf.m[0][1], p.xf.m[0][0]);
                    s.hasPost = true;
                    gSoldiers.push_back(std::move(s));

                    if (auto* sq = FindSquad(p.squadId)) {
                        sq->members.push_back(uid);
                        if (static_cast<int>(sq->members.size()) > sq->peakSize) sq->peakSize = static_cast<int>(sq->members.size());
                        if (!sq->leaderUid || p.role == ROLE_LEADER) ElectSquadLeader(*sq);
                    }
                    PlayIncheonCombatBark("kpa", "alert", so);
                    Log("infantryai: spawned %s KPA %s (%08X) squad=%d",
                        p.allied ? "ALLIED" : "HOSTILE", kArch[p.role].label, uid, p.squadId);
                }
                gPending.erase(gPending.begin() + i);
            }
        }

        static int SpawnGroup(const Role* roles, size_t count, bool allied, float distAhead, bool facePlayer)
        {
            qMatrix44 pw;
            if (!GetWorldMatrix(LocalPlayer(), pw)) return 0;
            const float pYaw = atan2f(pw.m[0][1], pw.m[0][0]);
            const float spawnYaw = facePlayer ? WrapAngle(pYaw + kPi) : pYaw;
            float anchor[3] = {
                pw.m[3][0] + pw.m[0][0] * distAhead,
                pw.m[3][1] + pw.m[0][1] * distAhead,
                pw.m[3][2]
            };
            GroundZ(anchor, anchor[2]);
            SnapToNativeNavMesh(anchor, 4.0f);

            Squad sq;
            sq.id = gNextSquadId++;
            sq.allied = allied;
            sq.playerLed = allied;
            sq.order = allied ? ORD_FOLLOW : ORD_FREE;
            sq.formation = FORM_WEDGE;
            memcpy(sq.orderPos, anchor, sizeof(anchor));
            sq.orderYaw = spawnYaw;
            sq.orderTime = gSimNow;
            gSquads.push_back(sq);

            for (size_t i = 0; i < count; ++i) {
                float pos[3];
                if (i == 0) memcpy(pos, anchor, sizeof(pos));
                else {
                    FormationSlotPos(FORM_WEDGE, static_cast<int>(i), 90.f * kU, anchor, spawnYaw, pos);
                    SnapToNativeNavMesh(pos, 2.5f);
                }
                QueueSoldierSpawn(roles[i], allied, sq.id, pos, spawnYaw);
            }
            return sq.id;
        }

        static Squad* ActiveAlliedSquad()
        {
            for (auto it = gSquads.rbegin(); it != gSquads.rend(); ++it)
                if (it->allied && !it->members.empty()) return &(*it);
            return nullptr;
        }

        static void IssueAlliedOrder(OrderKind kind)
        {
            auto* sq = ActiveAlliedSquad();
            if (!sq) { SetHudNotice("No allied squad active (spawn one via F9 -> InfantryAI)"); return; }
            if (sq->cqb.active && kind != ORD_CLEAR) EndSquadCqb(*sq, "new order");

            qMatrix44 pw;
            if (!GetWorldMatrix(LocalPlayer(), pw)) return;
            const float pYaw = atan2f(pw.m[0][1], pw.m[0][0]);
            float aimPt[3] = { pw.m[3][0] + pw.m[0][0] * 18.f, pw.m[3][1] + pw.m[0][1] * 18.f, pw.m[3][2] };
            float eye[3], dir[3];
            if (GetCameraRay(eye, dir)) {
                const float end[3] = { eye[0] + dir[0] * 60.f, eye[1] + dir[1] * 60.f, eye[2] + dir[2] * 60.f };
                const auto h = CastRay(eye, end, 19, false);
                if (h.hit) memcpy(aimPt, h.pos, sizeof(aimPt));
            }
            GroundZ(aimPt, aimPt[2]);

            if (kind == ORD_CLEAR) {
                StartSquadCqb(*sq, aimPt, gSimNow);
                return;
            }
            sq->order = kind;
            sq->orderTime = gSimNow;
            sq->advanceSlowed = false;
            if (kind == ORD_HOLD) {
                memcpy(sq->orderPos, pw.m[3], 12);
                sq->orderYaw = pYaw;
                SetHudNotice("Order: HOLD POSITION (Line formation)");
            } else if (kind == ORD_ADVANCE) {
                sq->playerLed = false;
                memcpy(sq->orderPos, aimPt, 12);
                sq->orderYaw = pYaw;
                SetHudNotice("Order: ADVANCE to aimed point");
            } else if (kind == ORD_FOLLOW) {
                sq->playerLed = true;
                SetHudNotice("Order: FOLLOW ME");
            } else if (kind == ORD_REGROUP) {
                sq->playerLed = true;
                SetHudNotice("Order: REGROUP (tight formation)");
            } else if (kind == ORD_FREE) {
                sq->playerLed = false;
                SetHudNotice("Order: FREE / AUTONOMOUS");
            }
        }

        static void CycleAlliedFormation()
        {
            auto* sq = ActiveAlliedSquad();
            if (!sq) { SetHudNotice("No allied squad active"); return; }
            sq->formation = static_cast<Formation>((static_cast<int>(sq->formation) + 1) % 4);
            static constexpr const char* kNames[] = { "Wedge", "Column", "Line", "File" };
            char buf[64]; sprintf_s(buf, "Formation: %s", kNames[sq->formation]);
            SetHudNotice(buf);
        }

        static void ClearNativeNavIfNeeded(Soldier& s, void* actor);

        // =========================================================================
        // 15. DYNAMIC RUNTIME SETTINGS, LIVE REFRESH & MOD MANAGER REGISTRATION
        // =========================================================================
        static void SaveInfantryAIConfigSnapshot(const Config& cfg)
        {
            if (!gIniPath[0]) return;
            auto wr = [](const char* key, int val) {
                char buf[32];
                sprintf_s(buf, "%d", val);
                WritePrivateProfileStringA("infantryai", key, buf, gIniPath);
            };
            wr("enabled",            cfg.enabled ? 1 : 0);
            wr("morale",             cfg.moraleEnabled ? 1 : 0);
            wr("surrender",          cfg.surrenderEnabled ? 1 : 0);
            wr("downed",             cfg.downedEnabled ? 1 : 0);
            wr("downed_chance_pct",  ClampInt(static_cast<int>(lroundf(cfg.downedChance * 100.0f)), 0, 100));
            wr("bleedout_sec",       ClampInt(static_cast<int>(lroundf(cfg.bleedoutSec)), 10, 120));
            wr("rvb",                cfg.rvbEnabled ? 1 : 0);
            wr("rvb_infinite_ammo",  cfg.rvbInfiniteAmmo ? 1 : 0);
            wr("grenades",           cfg.grenadesEnabled ? 1 : 0);
            wr("rpg",                cfg.rpgEnabled ? 1 : 0);
            wr("cqb_melee",          cfg.cqbMeleeEnabled ? 1 : 0);
            wr("cover_and_prone",    cfg.coverProneEnabled ? 1 : 0);
            wr("view_scale_pct",     ClampInt(static_cast<int>(lroundf(cfg.viewScale * 100.0f)), 50, 200));
            wr("detect_scale_pct",   ClampInt(static_cast<int>(lroundf(cfg.detectScale * 100.0f)), 50, 200));
            wr("accuracy_scale_pct", ClampInt(static_cast<int>(lroundf(cfg.accuracyScale * 100.0f)), 50, 200));
            wr("debug_log",          cfg.debugLog ? 1 : 0);
        }

        static void SaveInfantryAIConfig()
        {
            AcquireSRWLockShared(&gLock);
            const Config snap = gCfg;
            ReleaseSRWLockShared(&gLock);
            SaveInfantryAIConfigSnapshot(snap);
        }

        static void RefreshMoraleOffLocked()
        {
            for (auto& s : gSoldiers) {
                if (s.dead) continue;
                if (s.moraleState == MORALE_SHAKEN || s.moraleState == MORALE_BROKEN) {
                    const bool wasBroken = (s.moraleState == MORALE_BROKEN);
                    s.moraleState = MORALE_STEADY;
                    s.morale = BaseMoraleOf(s.role);
                    s.moraleSince = gSimNow;
                    s.panic = false;
                    s.hasFleeGoal = false;
                    if (wasBroken) ClearMoveGoal(s);
                }
            }
        }

        static void RefreshRvbOffLocked()
        {
            for (auto& s : gSoldiers) {
                if (s.rvbClaimId >= 0) {
                    s.rvbClaimId = -1;
                    ClearMoveGoal(s);
                }
            }
            for (auto& e : gEmplacements) {
                e.claimedBy = 0;
            }
        }

        static void RefreshCoverProneOffLocked()
        {
            for (auto& s : gSoldiers) {
                if (s.dead || s.downed || s.moraleState == MORALE_SURRENDERED) continue;
                if (s.covPhase != COV_NONE) {
                    s.covPhase = COV_NONE;
                    s.blindFiring = false;
                    s.holdPosition = false;
                    s.stance = STANCE_STAND;
                    ClearMoveGoal(s);
                    SetSoldierPose(s, nullptr, false);
                }
                if (s.pronePhase != PRONE_NONE) {
                    s.pronePhase = PRONE_NONE;
                    s.pronePinned = false;
                    s.bipodBraced = false;
                    s.holdPosition = false;
                    s.stance = STANCE_STAND;
                    ClearMoveGoal(s);
                    SetSoldierPose(s, nullptr, false);
                }
            }
        }

        static void RefreshEnabledOffLocked()
        {
            bool anyDowned = false;
            for (auto& s : gSoldiers) {
                if (s.dead) continue;
                s.rvbClaimId = -1;
                s.covPhase = COV_NONE;
                s.pronePhase = PRONE_NONE;
                s.pronePinned = false;
                s.bipodBraced = false;
                s.blindFiring = false;
                s.holdPosition = false;
                s.allowFiring = true;
                s.grenadePrepUntil = 0.0;
                s.patientUid = 0;
                s.medicTreating = false;
                s.inCqbTeam = s.cqbOutside = s.cqbReleased = s.cqbAtGoal = s.cqbLowReady = false;
                ClearMoveGoal(s);
                if (s.moraleState == MORALE_SHAKEN || s.moraleState == MORALE_BROKEN) {
                    s.moraleState = MORALE_STEADY;
                    s.morale = BaseMoraleOf(s.role);
                    s.moraleSince = gSimNow;
                    s.panic = false;
                    s.hasFleeGoal = false;
                }
                if (s.downed) {
                    anyDowned = true;
                } else {
                    s.stance = STANCE_STAND;
                    ClearSoldierPoseImmediate(s);
                }
            }
            for (auto& e : gEmplacements) {
                e.claimedBy = 0;
            }
            for (auto& sq : gSquads) {
                sq.cqb.active = false;
                sq.cqb.phase = CQB_NONE;
            }
            gHasDownedWhileDisabled.store(anyDowned, std::memory_order_release);
            gDisableCleanupPending.store(true, std::memory_order_release);
        }

        static void ApplyLiveConfigEffectsLocked(const Config& prev)
        {
            if (!gCfg.enabled && prev.enabled) {
                RefreshEnabledOffLocked();
            } else if (gCfg.enabled && !prev.enabled) {
                gDisableCleanupPending.store(false, std::memory_order_release);
                gHasDownedWhileDisabled.store(false, std::memory_order_release);
            }
            if (!gCfg.moraleEnabled) {
                RefreshMoraleOffLocked();
            }
            if (!gCfg.rvbEnabled) {
                RefreshRvbOffLocked();
            }
            if (!gCfg.coverProneEnabled) {
                RefreshCoverProneOffLocked();
            }
        }

        static void ResetInfantryAIDefaults()
        {
            AcquireSRWLockExclusive(&gLock);
            const Config prev = gCfg;
            gCfg.enabled           = true;
            gCfg.moraleEnabled     = true;
            gCfg.surrenderEnabled  = true;
            gCfg.downedEnabled     = true;
            gCfg.downedChance      = 0.20f;
            gCfg.bleedoutSec       = 45.0f;
            gCfg.rvbEnabled        = true;
            gCfg.rvbInfiniteAmmo   = true;
            gCfg.grenadesEnabled   = true;
            gCfg.rpgEnabled        = true;
            gCfg.cqbMeleeEnabled   = true;
            gCfg.coverProneEnabled = true;
            gCfg.viewScale         = 1.0f;
            gCfg.detectScale       = 1.0f;
            gCfg.accuracyScale     = 1.0f;
            gCfg.debugLog          = true;
            ApplyLiveConfigEffectsLocked(prev);
            ReleaseSRWLockExclusive(&gLock);
            SaveInfantryAIConfig();
            Log("infantryai: settings reset to defaults");
        }

        static void RegisterInfantryAISettings()
        {
            ModSettingsProvider prov;
            prov.modId       = "infantryai";
            prov.displayName = "InfantryAI (TIF + RVB)";
            prov.pageTitle   = "INFANTRY AI SETTINGS";
            prov.summary     = "Configure tactical squad AI, morale, surrender, downed/medics, grenades, RPGs, emplacements, and perception.";
            prov.isEnabled   = []() {
                AcquireSRWLockShared(&gLock);
                const bool en = gCfg.enabled;
                ReleaseSRWLockShared(&gLock);
                return en;
            };
            prov.onResetDefaults = []() {
                ResetInfantryAIDefaults();
            };
            prov.buildItems = [](std::vector<ModSettingItem>& out) {
                auto addToggle = [&](const char* label, const char* desc, bool Config::* member) {
                    ModSettingItem item;
                    item.label       = label;
                    item.description = desc;
                    item.kind        = ModSettingKind::Toggle;
                    item.getBool     = [member]() {
                        AcquireSRWLockShared(&gLock);
                        const bool v = gCfg.*member;
                        ReleaseSRWLockShared(&gLock);
                        return v;
                    };
                    item.setBool     = [member](bool v) {
                        Config snap;
                        AcquireSRWLockExclusive(&gLock);
                        const Config prev = gCfg;
                        gCfg.*member = v;
                        ApplyLiveConfigEffectsLocked(prev);
                        snap = gCfg;
                        ReleaseSRWLockExclusive(&gLock);
                        SaveInfantryAIConfigSnapshot(snap);
                    };
                    out.push_back(std::move(item));
                };

                auto addScaleSpinner = [&](const char* label, const char* desc, float Config::* member) {
                    ModSettingItem item;
                    item.label       = label;
                    item.description = desc;
                    item.kind        = ModSettingKind::Spinner;
                    item.options     = { "50%", "75%", "100%", "125%", "150%", "175%", "200%" };
                    item.getIndex    = [member]() {
                        AcquireSRWLockShared(&gLock);
                        const int pct = static_cast<int>(lroundf((gCfg.*member) * 100.0f));
                        ReleaseSRWLockShared(&gLock);
                        return ClampInt((std::max)(0, pct - 50 + 12) / 25, 0, 6);
                    };
                    item.setIndex    = [member](int idx) {
                        const int pct = 50 + ClampInt(idx, 0, 6) * 25;
                        Config snap;
                        AcquireSRWLockExclusive(&gLock);
                        gCfg.*member = pct / 100.0f;
                        snap = gCfg;
                        ReleaseSRWLockExclusive(&gLock);
                        SaveInfantryAIConfigSnapshot(snap);
                    };
                    out.push_back(std::move(item));
                };

                addToggle("InfantryAI Enabled",
                    "Master tactical AI toggle. Disabling releases emplacements and stops tactical overrides cleanly.",
                    &Config::enabled);

                addToggle("Morale System",
                    "Soldiers lose morale under suppression or casualties and can shake or break. Turning OFF restores fleeing troops.",
                    &Config::moraleEnabled);

                addToggle("Enemy Surrender",
                    "Isolated or wounded broken soldiers may drop their weapons and surrender instead of fleeing.",
                    &Config::surrenderEnabled);

                addToggle("Downed & Medics",
                    "Lethal non-explosive hits can put soldiers into a bleedout state where squadmates rush to revive them.",
                    &Config::downedEnabled);

                {
                    ModSettingItem item;
                    item.label       = "Downed Chance";
                    item.description = "Probability that a lethal non-explosive hit puts an eligible soldier into the downed state.";
                    item.kind        = ModSettingKind::Spinner;
                    item.options.reserve(21);
                    for (int pct = 0; pct <= 100; pct += 5) {
                        item.options.push_back(std::to_string(pct) + "%");
                    }
                    item.getIndex = []() {
                        AcquireSRWLockShared(&gLock);
                        const int pct = static_cast<int>(lroundf(gCfg.downedChance * 100.0f));
                        ReleaseSRWLockShared(&gLock);
                        return ClampInt((std::max)(0, pct + 2) / 5, 0, 20);
                    };
                    item.setIndex = [](int idx) {
                        const int pct = ClampInt(idx, 0, 20) * 5;
                        Config snap;
                        AcquireSRWLockExclusive(&gLock);
                        gCfg.downedChance = pct / 100.0f;
                        snap = gCfg;
                        ReleaseSRWLockExclusive(&gLock);
                        SaveInfantryAIConfigSnapshot(snap);
                    };
                    out.push_back(std::move(item));
                }

                {
                    ModSettingItem item;
                    item.label       = "Bleedout Time";
                    item.description = "Seconds a downed soldier survives before bleeding out if not revived by a medic.";
                    item.kind        = ModSettingKind::Spinner;
                    item.options.reserve(23);
                    for (int sec = 10; sec <= 120; sec += 5) {
                        item.options.push_back(std::to_string(sec) + "s");
                    }
                    item.getIndex = []() {
                        AcquireSRWLockShared(&gLock);
                        const int sec = static_cast<int>(lroundf(gCfg.bleedoutSec));
                        ReleaseSRWLockShared(&gLock);
                        return ClampInt((std::max)(0, sec - 10 + 2) / 5, 0, 22);
                    };
                    item.setIndex = [](int idx) {
                        const int sec = 10 + ClampInt(idx, 0, 22) * 5;
                        Config snap;
                        AcquireSRWLockExclusive(&gLock);
                        gCfg.bleedoutSec = static_cast<float>(sec);
                        snap = gCfg;
                        ReleaseSRWLockExclusive(&gLock);
                        SaveInfantryAIConfigSnapshot(snap);
                    };
                    out.push_back(std::move(item));
                }

                addToggle("DShK Emplacements",
                    "Allow AI soldiers to claim, mount, and operate RVB DShK 12.7mm tripod machine gun emplacements.",
                    &Config::rvbEnabled);

                addToggle("Emplacement Infinite Ammo",
                    "Keep RVB DShK emplacements supplied with spare ammunition belts after reloading.",
                    &Config::rvbInfiniteAmmo);

                addToggle("Hand Grenades",
                    "Allow steady soldiers to throw M67 fragmentation grenades at clustered or dug-in targets.",
                    &Config::grenadesEnabled);

                addToggle("AT Gunner RPG-7",
                    "Allow AT Gunners to switch to RPG-7 launchers against vehicles, clusters, or dug-in enemies.",
                    &Config::rpgEnabled);

                addToggle("Close-Quarters Melee",
                    "Soldiers within 3 meters drop their firearms and engage enemies in hand-to-hand brawls.",
                    &Config::cqbMeleeEnabled);

                addToggle("Tactical Cover & Prone",
                    "Soldiers seek raycast cover, peek/blindfire, and drop prone when pinned or at long range.",
                    &Config::coverProneEnabled);

                addScaleSpinner("View Range Scale",
                    "Multiplier for soldier visual sighting distance (100% = default).",
                    &Config::viewScale);

                addScaleSpinner("Detection Speed Scale",
                    "Multiplier for how quickly soldiers spot and confirm targets (100% = default).",
                    &Config::detectScale);

                addScaleSpinner("Accuracy Scale",
                    "Multiplier for soldier shooting accuracy; higher values tighten bullet spread (100% = default).",
                    &Config::accuracyScale);

                addToggle("Debug Logging",
                    "Write detailed InfantryAI weapon-switch and diagnostic messages to the mod log.",
                    &Config::debugLog);
            };
            RegisterModSettingsProvider(std::move(prov));
        }

        // ---- F9 Menu Items ----
        struct MenuItem { const char* label; void(*fn)(); };
        static const MenuItem kMenuItems[] = {
            { "KPA Fireteam (4) - Hostile", [] { SpawnGroup(kFireteamMix, 4, false, 14.f, true); SetHudNotice("Spawned Hostile KPA Fireteam (4)"); } },
            { "KPA Squad (8) - Hostile",    [] { SpawnGroup(kSquadMix, 8, false, 18.f, true);    SetHudNotice("Spawned Hostile KPA Squad (8)"); } },
            { "KPA Fireteam (4) - Allied",  [] { SpawnGroup(kFireteamMix, 4, true, 6.f, false);  SetHudNotice("Spawned Allied KPA Fireteam (4) [Num1-7 Orders]"); } },
            { "KPA Squad (8) - Allied",     [] { SpawnGroup(kSquadMix, 8, true, 7.f, false);     SetHudNotice("Spawned Allied KPA Squad (8) [Num1-7 Orders]"); } },
            { "KPA Breach Team (4) - Allied", [] { SpawnGroup(kBreachMix, 4, true, 6.f, false);  SetHudNotice("Spawned Allied KPA CQB Breach Team (4)"); } },
            { "Skirmish: Allied FT + DShK vs Hostile Squad", [] {
                qMatrix44 pw;
                if (GetWorldMatrix(LocalPlayer(), pw)) {
                    const float y = atan2f(pw.m[0][1], pw.m[0][0]);
                    float dPos[3] = { pw.m[3][0] + pw.m[0][0] * 4.5f + pw.m[1][0] * 2.5f,
                                      pw.m[3][1] + pw.m[0][1] * 4.5f + pw.m[1][1] * 2.5f, pw.m[3][2] };
                    GroundZ(dPos, dPos[2]);
                    QueueEmplacementSpawn(dPos, y);
                }
                SpawnGroup(kFireteamMix, 4, true, 6.f, false);
                SpawnGroup(kSquadMix, 8, false, 28.f, true);
                SetHudNotice("Skirmish started: Allied KPA Fireteam + DShK vs Hostile KPA Squad (8)!");
            } },
            { "RVB DShK 12.7mm Tripod Emplacement", [] {
                qMatrix44 pw;
                if (GetWorldMatrix(LocalPlayer(), pw)) {
                    const float y = atan2f(pw.m[0][1], pw.m[0][0]);
                    float p[3] = { pw.m[3][0] + pw.m[0][0] * 3.5f, pw.m[3][1] + pw.m[0][1] * 3.5f, pw.m[3][2] };
                    GroundZ(p, p[2]);
                    QueueEmplacementSpawn(p, y);
                }
            } },
            { "Role: KPA Rifleman (Mosin 91/30)",        [] { Role r = ROLE_RIFLEMAN; SpawnGroup(&r, 1, false, 10.f, true); } },
            { "Role: KPA Squad Leader (PPSh-41)",        [] { Role r = ROLE_LEADER;   SpawnGroup(&r, 1, false, 10.f, true); } },
            { "Role: KPA Assault (PPS-43)",              [] { Role r = ROLE_ASSAULT;  SpawnGroup(&r, 1, false, 10.f, true); } },
            { "Role: KPA Support Gunner (DP-27 LMG)",    [] { Role r = ROLE_SUPPORT;  SpawnGroup(&r, 1, false, 12.f, true); } },
            { "Role: KPA Marksman (Mosin + TT-33)",      [] { Role r = ROLE_MARKSMAN; SpawnGroup(&r, 1, false, 14.f, true); } },
            { "Role: KPA AT Gunner (Mosin + RPG-7)",     [] { Role r = ROLE_AT_GUNNER; SpawnGroup(&r, 1, false, 14.f, true); } },
            { "Role: KPA Breacher (M680 Shotgun)",       [] { Role r = ROLE_BREACHER; SpawnGroup(&r, 1, false, 10.f, true); } },
            { "Role: KPA Security (Guard)",              [] { Role r = ROLE_SECURITY; SpawnGroup(&r, 1, false, 10.f, true); } },
            { "Order Allied: Follow / Hold / Advance / CQB", [] { IssueAlliedOrder(ORD_CLEAR); } },
            { "Toggle Surrender System", [] {
                gCfg.surrenderEnabled = !gCfg.surrenderEnabled;
                SetHudNotice(gCfg.surrenderEnabled ? "Surrender System: ENABLED" : "Surrender System: DISABLED");
                SaveInfantryAIConfigSnapshot(gCfg);
            } }
        };
    }

    // =========================================================================
    // PUBLIC INTERFACE IMPLEMENTATION
    // =========================================================================
    void InstallInfantryAI(const std::vector<Mod>& mods)
    {
        for (const auto& m : mods) {
            if (_stricmp(m.id.c_str(), "infantryai") == 0) {
                gCfg.installed = true;
                GetFullPathNameA((m.dir + "\\mod.ini").c_str(), MAX_PATH, gIniPath, nullptr);
                gCfg.enabled           = GetPrivateProfileIntA("infantryai", "enabled", 1, gIniPath) != 0;
                gCfg.moraleEnabled     = GetPrivateProfileIntA("infantryai", "morale", 1, gIniPath) != 0;
                gCfg.surrenderEnabled  = GetPrivateProfileIntA("infantryai", "surrender", 1, gIniPath) != 0;
                gCfg.downedEnabled     = GetPrivateProfileIntA("infantryai", "downed", 1, gIniPath) != 0;
                gCfg.downedChance      = ClampInt(static_cast<int>(GetPrivateProfileIntA("infantryai", "downed_chance_pct", 20, gIniPath)), 0, 100) / 100.f;
                gCfg.bleedoutSec       = static_cast<float>(ClampInt(static_cast<int>(GetPrivateProfileIntA("infantryai", "bleedout_sec", 45, gIniPath)), 10, 120));
                gCfg.rvbEnabled        = GetPrivateProfileIntA("infantryai", "rvb", 1, gIniPath) != 0;
                gCfg.rvbInfiniteAmmo   = GetPrivateProfileIntA("infantryai", "rvb_infinite_ammo", 1, gIniPath) != 0;
                gCfg.grenadesEnabled   = GetPrivateProfileIntA("infantryai", "grenades", 1, gIniPath) != 0;
                gCfg.rpgEnabled        = GetPrivateProfileIntA("infantryai", "rpg", 1, gIniPath) != 0;
                gCfg.cqbMeleeEnabled   = GetPrivateProfileIntA("infantryai", "cqb_melee", 1, gIniPath) != 0;
                gCfg.coverProneEnabled = GetPrivateProfileIntA("infantryai", "cover_and_prone", 1, gIniPath) != 0;
                gCfg.viewScale         = ClampInt(static_cast<int>(GetPrivateProfileIntA("infantryai", "view_scale_pct", 100, gIniPath)), 50, 200) / 100.f;
                gCfg.detectScale       = ClampInt(static_cast<int>(GetPrivateProfileIntA("infantryai", "detect_scale_pct", 100, gIniPath)), 50, 200) / 100.f;
                gCfg.accuracyScale     = ClampInt(static_cast<int>(GetPrivateProfileIntA("infantryai", "accuracy_scale_pct", 100, gIniPath)), 50, 200) / 100.f;
                gCfg.debugLog          = GetPrivateProfileIntA("infantryai", "debug_log", 1, gIniPath) != 0;
                gCfg.autotest          = GetPrivateProfileIntA("infantryai", "autotest", 0, gIniPath) != 0;
                break;
            }
        }
        if (!gCfg.installed) {
            Log("infantryai: mod not present in sdmod\\mods\\infantryai");
            return;
        }
        auto bind = [](auto& fn, const Func& f) { fn = reinterpret_cast<std::decay_t<decltype(fn)>>(Resolve(f)); };
        bind(E.ormInstance, kOrmInstance);
        bind(E.preload, kPreLoad);
        bind(E.isLoaded, kIsLoaded);
        bind(E.release, kRelease);
        bind(E.findSet, FindPropertySet);
        bind(E.spawnXform, SpawnObjectSetXform);
        bind(E.spawnPrio, kSpawnPrio);
        bind(E.psmInstance, kPsmInstance);
        bind(E.aquire, kAquire);
        bind(E.suspend, kSuspend);
        bind(E.changeStatus, kChangeStatus);
        bind(E.factionInst, kFactionInst);
        bind(E.setFaction, kSetFaction);
        bind(E.getComp, kGetComp);
        bind(E.findSimObj, kFindSimObj);
        bind(E.queueDelete, kQueueDelete);
        bind(E.setMotion, kSetMotion);
        bind(E.equip, kEquip);
        bind(E.unequip, kUnequip);
        bind(E.setObjective, kSetObjective);
        bind(E.tsSetTarget, kTsSetTarget);
        bind(E.setDesiredTgt, kSetDesiredTgt);
        bind(E.setHealth, kSetHealth);
        bind(E.applyHealthDmg, kApplyHealthDmg);
        bind(E.getAnimComp, kGetAnimComp);
        bind(E.boneIndex, kBoneIndex);
        bind(E.getLocal, kGetLocal);
        bind(E.setLocal, kSetLocal);
        bind(E.boneWorld, kBoneWorld);
        bind(E.initRay, kInitRay);
        bind(E.castRay, kCastRay);
        bind(E.createFX, kCreateFX);
        bind(E.setWorldXform, kSetWorldXform);
        bind(E.director, kDirector);
        bind(E.actionShow, kActionShow);
        bind(E.actionHide, kActionHide);
        bind(E.addGoal, kAddGoal);
        bind(E.schedulePath, kSchedulePath);
        bind(E.readPath, kReadPath);
        bind(E.updatePath, kUpdatePath);
        bind(E.pathTarget, kPathTarget);
        bind(E.directControl, kDirectControl);
        E.ready = E.ormInstance && E.preload && E.isLoaded && E.release && E.findSet && E.spawnXform && E.getComp;
        LoadTacticalPoseBank();
        RegisterInfantryAISettings();
        Log("infantryai: initialized (ready=%d enabled=%d morale=%d surrender=%d downed=%d rvb=%d grenades=%d rpg=%d melee=%d cover=%d poses=%zu)",
            E.ready ? 1 : 0, gCfg.enabled, gCfg.moraleEnabled, gCfg.surrenderEnabled, gCfg.downedEnabled,
            gCfg.rvbEnabled, gCfg.grenadesEnabled, gCfg.rpgEnabled, gCfg.cqbMeleeEnabled, gCfg.coverProneEnabled, gPoseBank.size());
    }

    void InfantryAIFrame()
    {
        if (!gCfg.installed || !E.ready) return;
        const double now = NowSec();
        static double lastFrame = 0.0;
        const double frameDt = (lastFrame > 0.0) ? Clampf(static_cast<float>(now - lastFrame), 0.001f, 0.1f) : 0.016;
        lastFrame = now;
        gSimNow = now;
        if (!gCfg.enabled) {
            if (!gDisableCleanupPending.load(std::memory_order_acquire) &&
                !gHasDownedWhileDisabled.load(std::memory_order_acquire) &&
                !gPromptShowing && gGrenades.empty()) {
                return;
            }
            std::vector<PendingGrenade> dueGrenades;
            AcquireSRWLockExclusive(&gLock);
            if (!gCfg.enabled) {
                if (gDisableCleanupPending.exchange(false, std::memory_order_acq_rel)) {
                    for (auto& e : gEmplacements) {
                        if (e.gunnerUid || e.playerMounted) {
                            DismountEmplacement(e, now, "infantryai disabled");
                        }
                        e.claimedBy = 0;
                        e.postedGunnerUid = 0;
                    }
                    if (gPromptShowing && E.actionHide) {
                        if (void* widget = *reinterpret_cast<void**>(Base() + kActionWidget)) {
                            E.actionHide(widget);
                        }
                        gPromptShowing = false;
                    }
                    for (auto& s : gSoldiers) {
                        s.rvbClaimId = -1;
                        s.rvbGunId = -1;
                        s.nativeArmedPace = IncheonArmedPace::Inactive;
                        s.engagedHostile = false;
                        s.engagedTargetUid = 0;
                        void* actor = FindSimObj(s.uid);
                        if (actor) {
                            ClearNativeNavIfNeeded(s, actor);
                            if (!s.dead && !s.downed && s.moraleState != MORALE_SURRENDERED && IsLivingSimObject(actor)) {
                                if (s.inMelee) {
                                    s.inMelee = false;
                                    s.meleeTargetUid = 0;
                                    s.meleeFarSince = 0.0;
                                }
                                if (s.launching) {
                                    s.launching = false;
                                    if (s.activeSlot == SLOT_LAUNCHER) {
                                        EquipWeaponSet(actor, PrimaryWeaponOf(s));
                                        s.activeSlot = SLOT_PRIMARY;
                                    }
                                }
                                if (s.weaponUnequipped || s.fledUnarmed) {
                                    if (EquipWeaponSet(actor, PrimaryWeaponOf(s))) {
                                        s.activeSlot = SLOT_PRIMARY;
                                        s.weaponUnequipped = false;
                                        s.fledUnarmed = false;
                                    }
                                }
                                if (uint8_t* ai = Component(actor, kUidAIEntity)) {
                                    ai[kAIHostility] = 1;
                                }
                            }
                        }
                    }
                }

                bool anyDowned = false;
                for (auto& s : gSoldiers) {
                    if (!s.downed) continue;
                    void* pObj = FindSimObj(s.uid);
                    if (!pObj || !IsLivingSimObject(pObj) || GetHealthFrac(pObj) <= 0.001f) {
                        s.downed = false;
                        s.dead = true;
                        ClearSoldierPoseImmediate(s);
                        continue;
                    }
                    if (now >= s.bleedoutAt) {
                        Log("infantryai: %s (%08X) bled out (while disabled)", kArch[s.role].label, s.uid);
                        s.downed = false;
                        s.dead = true;
                        ClearSoldierPoseImmediate(s);
                        if (E.setHealth) {
                            if (auto* comps = Rd<uint8_t*>(pObj, 0x68))
                                if (auto* h = Rd<void*>(comps, 0x60)) E.setHealth(h, 0, nullptr);
                        }
                        continue;
                    }
                    anyDowned = true;
                }
                gHasDownedWhileDisabled.store(anyDowned, std::memory_order_release);

                gSoldiers.erase(std::remove_if(gSoldiers.begin(), gSoldiers.end(), [](const Soldier& s) {
                    if (s.dead) return true;
                    void* o = FindSimObj(s.uid);
                    return !o || (!s.downed && (!IsLivingSimObject(o) || GetHealthFrac(o) <= 0.001f));
                }), gSoldiers.end());

                CollectDueGrenades(now, dueGrenades);
            }
            ReleaseSRWLockExclusive(&gLock);
            if (!dueGrenades.empty()) ExplodeGrenades(dueGrenades);
            GrenadePropFrame(now);
            return;
        }
        gTraceBudget = 180;

        std::vector<MountedHit> mountedHits;

        std::vector<PendingGrenade> dueGrenades;
        AcquireSRWLockExclusive(&gLock);
        ServicePendingSpawns();

        // Optional automated verification probe (disabled by default: autotest=0)
        if (gCfg.autotest) {
            static int autoStage = 0;
            static double autoT0 = 0.0;
            qMatrix44 pw{};
            if (GetWorldMatrix(LocalPlayer(), pw)) {
                if (autoT0 == 0.0) autoT0 = now;
                const double elapsed = now - autoT0;
                auto logSnap = [&](const char* tag) {
                    int inCov = 0, supp = 0, prone = 0, downed = 0, surr = 0, panic = 0, dshkGunners = 0, flank = 0, blind = 0, aware = 0;
                    int onMesh = 0, nativeAnim = 0, gaitAnim = 0, civContacts = 0, playerContacts = 0, movers = 0, locked = 0, melee = 0;
                    uint32_t totalSwitches = 0, totalShots = 0;
                    float sumMoved = 0.f;
                    for (const auto& s : gSoldiers) {
                        if (s.dead) continue;
                        if (s.covPhase != COV_NONE) ++inCov;
                        if (s.supp > 0.05f) ++supp;
                        if (s.pronePhase != PRONE_NONE) ++prone;
                        if (s.downed) ++downed;
                        if (s.moraleState == MORALE_SURRENDERED) ++surr;
                        if (s.moraleState == MORALE_BROKEN || s.panic) ++panic;
                        if (s.rvbGunId >= 0) ++dshkGunners;
                        if (s.sqRole == SQROLE_MANEUVER) ++flank;
                        if (s.blindFiring) ++blind;
                        if (s.aware >= AWARE_ALERTED) ++aware;
                        if (s.navOnMesh) ++onMesh;
                        if (s.navUsingNativeAnim) ++nativeAnim; else ++gaitAnim;
                        if (s.totalMoved > 1.0f) ++movers;
                        if (s.lockedTargetUid) ++locked;
                        if (s.inMelee) ++melee;
                        totalSwitches += s.targetSwitches;
                        totalShots += s.shotsFired;
                        sumMoved += s.totalMoved;
                        if (!s.allied) {
                            for (const auto& c : s.contacts) {
                                if (!c.confirmed) continue;
                                if (c.isPlayer) ++playerContacts;
                                else if (FindSoldier(c.entUid) == nullptr) ++civContacts;
                            }
                        }
                    }
                    const float avgMoved = gSoldiers.empty() ? 0.f : sumMoved / static_cast<float>(gSoldiers.size());
                    Log("infantryai: AUTOTEST %s: soldiers=%zu aware=%d locked=%d switches=%u shots=%u melee=%d onMesh=%d movers=%d avgMoved=%.1fm inCover=%d flank=%d supp=%d panic=%d",
                        tag, gSoldiers.size(), aware, locked, totalSwitches, totalShots, melee, onMesh, movers, avgMoved, inCov, flank, supp, panic);
                };
                if (autoStage == 0 && elapsed >= 3.0) {
                    autoStage = 1;
                    Log("infantryai: AUTOTEST stage 1: spawning Allied FT(4) + RVB DShK + Hostile Squad(8) + Breacher + Security");
                    kMenuItems[5].fn(); // Skirmish: Allied FT + DShK vs Hostile Squad
                    Role rB = ROLE_BREACHER, rS = ROLE_SECURITY;
                    SpawnGroup(&rB, 1, false, 16.f, true);
                    SpawnGroup(&rS, 1, false, 20.f, true);
                } else if (autoStage == 1 && elapsed >= 9.0) {
                    autoStage = 2;
                    CycleAlliedFormation();
                    IssueAlliedOrder(ORD_ADVANCE);
                    logSnap("stage 2 (+6s)");
                } else if (autoStage == 2 && elapsed >= 15.0) {
                    autoStage = 3;
                    IssueAlliedOrder(ORD_CLEAR);
                    logSnap("stage 3 (+12s)");
                } else if (autoStage == 3 && elapsed >= 22.0) {
                    autoStage = 4;
                    logSnap("COMPLETE (+19s)");
                }
            }
        }

        // Hotkeys for tactical squad orders (Num1..Num8)
        static bool prevNum[8]{};
        static constexpr int kNumKeys[8] = { VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4,
                                             VK_NUMPAD5, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8 };
        for (int i = 0; i < 8; ++i) {
            const bool down = (GetAsyncKeyState(kNumKeys[i]) & 0x8000) != 0;
            if (down && !prevNum[i]) {
                switch (i) {
                case 0: IssueAlliedOrder(ORD_FOLLOW); break;
                case 1: IssueAlliedOrder(ORD_HOLD); break;
                case 2: IssueAlliedOrder(ORD_ADVANCE); break;
                case 3: IssueAlliedOrder(ORD_REGROUP); break;
                case 4: IssueAlliedOrder(ORD_CLEAR); break;
                case 5: IssueAlliedOrder(ORD_FREE); break;
                case 6: CycleAlliedFormation(); break;
                case 7:
                    gCfg.surrenderEnabled = !gCfg.surrenderEnabled;
                    SetHudNotice(gCfg.surrenderEnabled ? "Surrender System: ENABLED" : "Surrender System: DISABLED");
                    SaveInfantryAIConfigSnapshot(gCfg);
                    break;
                }
            }
            prevNum[i] = down;
        }

        // Smoothly advance pose blend weights & clip-to-clip crossfade every frame (eliminates snapping!)
        for (auto& s : gSoldiers) {
            if (s.dead) { ClearSoldierPoseImmediate(s); continue; }
            const float step = static_cast<float>(frameDt) * 4.0f; // smooth ~0.25s ease
            if (s.pose.currentWeight < s.pose.targetWeight)
                s.pose.currentWeight = (std::min)(s.pose.targetWeight, s.pose.currentWeight + step);
            else if (s.pose.currentWeight > s.pose.targetWeight)
                s.pose.currentWeight = (std::max)(s.pose.targetWeight, s.pose.currentWeight - step);
            if (s.pose.crossfade < 1.f) {
                s.pose.crossfade = (std::min)(1.f, s.pose.crossfade + static_cast<float>(frameDt) * 4.2f);
                if (s.pose.crossfade >= 1.f) s.pose.prevClip[0] = '\0';
            }
            if (s.pose.currentWeight <= 0.001f && s.pose.targetWeight <= 0.001f) {
                s.pose.clip[0] = '\0';
                s.pose.prevClip[0] = '\0';
                s.pose.crossfade = 1.f;
            }
        }

        CollectDueGrenades(now, dueGrenades);

        // Carry vaulting soldiers over the obstacle: straight across with an arc on top.
        for (auto& s : gSoldiers) {
            if (s.vaultUntil <= 0.0 || now >= s.vaultUntil || s.dead || !E.setWorldXform) continue;
            void* actor = FindSimObj(s.uid);
            qMatrix44 m{};
            if (!actor || !IsLivingSimObject(actor) || !GetWorldMatrix(actor, m)) continue;
            const float t = Clampf(static_cast<float>((now - s.vaultStart) / (s.vaultUntil - s.vaultStart)), 0.f, 1.f);
            // the body crosses during the middle of the clip
            const float k = SmoothStep(Clampf((t - 0.15f) / 0.6f, 0.f, 1.f));
            for (int a = 0; a < 3; ++a) m.m[3][a] = s.vaultFrom[a] + (s.vaultTo[a] - s.vaultFrom[a]) * k;
            m.m[3][2] += sinf(k * kPi) * 0.95f;
            const float dx = s.vaultTo[0] - s.vaultFrom[0], dy = s.vaultTo[1] - s.vaultFrom[1];
            const float dl = (std::max)(0.01f, std::hypot(dx, dy));
            m.m[0][0] = dx / dl; m.m[0][1] = dy / dl; m.m[0][2] = 0.f;
            m.m[1][0] = -dy / dl; m.m[1][1] = dx / dl; m.m[1][2] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f;
            if (auto* tn = Rd<void*>(actor, kSimObjectTransform)) E.setWorldXform(tn, &m);
        }

        // Behaviour telemetry: one line every 10 s while soldiers exist.
        {
            static double nextStats;
            if (!gSoldiers.empty() && now >= nextStats) {
                nextStats = now + 10.0;
                int alive = 0, moving = 0, inCover = 0, posed = 0, engaged = 0, broken = 0, prone = 0, idle = 0;
                for (const auto& s : gSoldiers) {
                    if (!IsLiveSoldier(s)) continue;
                    ++alive;
                    moving += s.hasMoveGoal;
                    inCover += s.covPhase != COV_NONE;
                    posed += s.pose.currentWeight > .5f;
                    engaged += s.engagedHostile;
                    broken += s.moraleState >= MORALE_BROKEN;
                    prone += s.pronePhase != PRONE_NONE;
                    idle += !s.hasMoveGoal && !s.engagedHostile && s.covPhase == COV_NONE && s.aware >= AWARE_ALERTED;
                }
                Log("infantryai: stats alive=%d moving=%d cover=%d posed=%d engaged=%d broken=%d prone=%d alertIdle=%d | "
                    "loco idle/walk/run/aim=%u/%u/%u/%u pose=%u engage on/off=%u/%u cover sought/reached/failed/left/drift=%u/%u/%u/%u/%u "
                    "stuck=%u failedGoals=%u blockedShots=%u assists=%u waypointLegs=%u vaults=%u "
                    "reloads=%u coverBursts=%u ffHolds=%u sidesteps=%u peeks=%u coverSwitches=%u searchPlans=%u leashClamps=%u",
                    alive, moving, inCover, posed, engaged, broken, prone, idle,
                    gStats.locoIdle.exchange(0), gStats.locoWalk.exchange(0), gStats.locoRun.exchange(0),
                    gStats.locoAimHandoff.exchange(0), gStats.poseChanges, gStats.engageOn, gStats.engageOff,
                    gStats.coverSought, gStats.coverReached, gStats.coverFailed, gStats.coverLeft, gStats.coverDrift,
                    gStats.stuck, gStats.failedGoals, gStats.blockedShots, gStats.assists, gStats.waypointLegs, gStats.vaults,
                    gStats.reloads, gStats.coverBursts, gStats.ffHolds, gStats.sidesteps, gStats.peeks, gStats.coverSwitches,
                    gStats.searchPlans, gStats.leashClamps);
                gStats.assists = gStats.waypointLegs = gStats.vaults = 0;
                gStats.reloads = gStats.coverBursts = gStats.ffHolds = gStats.sidesteps = gStats.peeks =
                    gStats.coverSwitches = gStats.searchPlans = gStats.leashClamps = 0;
                gStats.poseChanges = gStats.engageOn = gStats.engageOff = gStats.coverSought = gStats.coverReached =
                    gStats.coverFailed = gStats.coverLeft = gStats.coverDrift = gStats.stuck = gStats.failedGoals =
                    gStats.blockedShots = 0;
            }
        }

        // Emplacements tick every frame for smooth turret traverse & shooting
        if (!gEmplacements.empty()) UpdateEmplacements(frameDt, now, mountedHits);

        // Staggered per-soldier brain scheduler at 10 Hz with fair per-soldier raycast budget
        // (eliminates synchronized frame spikes and prevents one soldier's cover search from blinding others!)
        const bool incheonIntro = IncheonSessionActive() && IncheonIntroActive();
        for (size_t i = 0; i < gSoldiers.size(); ++i) {
            auto& s = gSoldiers[i];
            if (s.fromIncheon && incheonIntro) continue;
            if (s.nextThinkAt == 0.0) {
                s.nextThinkAt = now + static_cast<double>(i % 10) * 0.01;
                s.lastThinkAt = now;
            }
            if (now >= s.nextThinkAt) {
                const double sDt = Clampf(static_cast<float>(now - s.lastThinkAt), 0.04f, 0.25f);
                s.lastThinkAt = now;
                s.nextThinkAt = now + 0.10;
                gTraceBudget = 36;
                ThinkSoldier(s, sDt, now);
            }
        }

        // Casualty / medic check at 2 Hz (0.5s TIF tick)
        static double nextCas = 0.0;
        if (now >= nextCas) {
            nextCas = now + 0.5;
            UpdateCasualtiesTick(now);
        }

        // Morale & Squad Tactics at 1 Hz (1.0s TIF tick)
        static double nextTact = 0.0;
        if (now >= nextTact) {
            nextTact = now + 1.0;
            UpdateMoraleTick(1.0, now);
            UpdateSquadTacticsTick(now);
        }

        // Periodic GC of deleted/dead soldiers every 1.0s (leave downed/surrendered intact)
        static double nextGc = 0.0;
        if (now >= nextGc) {
            nextGc = now + 1.0;
            gSoldiers.erase(std::remove_if(gSoldiers.begin(), gSoldiers.end(), [](const Soldier& s) {
                if (s.dead) return true;
                void* o = FindSimObj(s.uid);
                return !o || (!s.downed && (!IsLivingSimObject(o) || GetHealthFrac(o) <= 0.001f));
            }), gSoldiers.end());
            gSquads.erase(std::remove_if(gSquads.begin(), gSquads.end(), [](const Squad& q) {
                return q.members.empty();
            }), gSquads.end());
        }

        ReleaseSRWLockExclusive(&gLock);
        ExplodeGrenades(dueGrenades);
        GrenadePropFrame(now);

        // Native damage synchronously calls the infantry damage and death handlers.
        // Deliver mounted hits after releasing the infantry lock.
        if (E.applyHealthDmg) {
            for (const auto& hit : mountedHits) {
                auto* target = FindSimObj(hit.targetUid);
                if (!IsLivingSimObject(target)) continue;
                auto* components = Rd<void*>(target, 0x68);
                auto* health = components ? Rd<void*>(components, 0x60) : nullptr;
                if (!health) continue;
                auto* shooter = FindSimObj(hit.shooterUid);
                E.applyHealthDmg(health, 75, shooter, nullptr, true);
                static unsigned loggedHits;
                if (loggedHits++ < 10)
                    Log("infantryai: DShK #%d hit actor %08X", hit.emplacementId, hit.targetUid);
            }
        }
    }

    namespace
    {
        static void WriteNativeMoveIntention(uint8_t* intention, const float dir[3], float speed, bool sprint)
        {
            // Exact SetEscortIntention layout so Pedestrian.act plays native armed walk/jog/sprint
            // root-motion animations instead of locking into a stationary aiming pose.
            auto* motion = reinterpret_cast<float*>(intention);
            for (size_t off : { 0u, 4u }) {
                motion[off] = speed;
                memcpy(motion + off + 1, dir, 3 * sizeof(float));
            }
            intention[0x20] = intention[0x3C] = intention[0x4C] = 0;
            if (speed > 0.f) memcpy(intention + 0x30, dir, 3 * sizeof(float));
            memset(intention + 0xA4, 0, sizeof(uint32_t));
            memset(intention + 0xB0, 0, 9 * sizeof(uint64_t));
            memset(intention + 0xF8, 0, 548);
            constexpr unsigned runRequest = 65592 - 65536;
            if (sprint || speed >= 0.65f)
                *reinterpret_cast<uint64_t*>(intention + 0xB0) = 1ULL << runRequest;
        }

        static bool StepNativeNavForSoldier(Soldier& s, void* actor, float timestep, float outDir[3], float& outSpeed)
        {
            if (!actor || !E.addGoal || !E.pathTarget || !E.directControl) return false;
            auto* comps = Rd<uint8_t*>(actor, 0x68);
            if (!comps) return false;
            auto* nav = Component(actor, kUidNavComp);
            if (!nav) nav = Rd<uint8_t*>(comps, 0x240);
            auto* cc = Rd<uint8_t*>(comps, 0x150);
            if (!nav || !cc || *reinterpret_cast<const uintptr_t*>(nav) != Base() + 0x176D4B8) return false;
            auto* pathing = Rd<uint8_t*>(nav, 0x90);
            auto* local = Rd<uint8_t*>(nav, 0x98);
            auto* pedestrian = Rd<uint8_t*>(nav, 0xA0);
            if (!pathing || !local || !pedestrian) return false;
            if (*reinterpret_cast<const uintptr_t*>(pathing) != Base() + 0x16D2618 ||
                *reinterpret_cast<const uintptr_t*>(pedestrian) != Base() + 0x176D568)
                return false;

            const float* goalPos = s.detouring ? s.detourGoal : s.moveGoal;
            const float wantSpd = Clampf(s.moveSpeed / 3.8f, 0.35f, 1.0f);

            auto& origin = *reinterpret_cast<NativeNavPosition*>(nav + 0x50);
            NativeNavPosition goal{};
            goal.vtable = Base() + 0x1693068;
            memcpy(goal.position, goalPos, 12);
            memcpy(goal.meshPosition, goalPos, 12);
            goal.packedKey = goal.meshUid = UINT32_MAX;

            using ValidateFn = void(__fastcall*)(NativeNavPosition*, float, float, float);
            const auto validate = *reinterpret_cast<const ValidateFn*>(goal.vtable);
            bool onMesh = false;
            if (E.schedulePath && E.readPath && E.updatePath && validate) {
                if (origin.packedKey == UINT32_MAX && origin.vtable == goal.vtable) {
                    // Exact UFG::HavokNavPosition::Validate(fToleranceXY, fToleranceZ, fRadius=0.35m)
                    validate(&origin, 1.2f, 2.0f, 0.35f);
                    if (origin.packedKey == UINT32_MAX) validate(&origin, 4.5f, 3.5f, 0.35f);
                }
                validate(&goal, 1.2f, 2.0f, 0.35f);
                if (goal.packedKey == UINT32_MAX) validate(&goal, 4.5f, 3.5f, 0.35f);
                onMesh = (goal.packedKey != UINT32_MAX && origin.packedKey != UINT32_MAX);
                if (onMesh) E.readPath(pathing, origin);
                const unsigned count = *reinterpret_cast<const unsigned*>(pathing + 0x220);
                auto* active = *reinterpret_cast<uint8_t**>(pathing + 0x228);
                // Goal byte +0x19 is set on OUR OWN straight-line (AiGoal_Replace_Direct) goals and
                // pathing +0x230 is the "last query found no path" latch (ReadPathingResults,
                // status 4). The old code read either one as a failure, every frame: after a
                // single direct goal the soldier never used the navmesh again (it walked
                // straight lines into walls) and its destination was blacklisted ~60 times a
                // second, which made SetMoveGoal refuse it and left the soldier standing.
                using ResetFn = void(__fastcall*)(void*);
                const auto resetPath = [pathing] {
                    reinterpret_cast<ResetFn>((*reinterpret_cast<void***>(pathing))[2])(pathing);
                };
                const bool sameGoal = Dist2D(goalPos, s.navSubmittedGoal) <= 0.65f;
                if (onMesh && gSimNow < s.navDirectUntil && Dist2D(goalPos, s.navDirectGoal) <= 0.65f) {
                    onMesh = false; // proven unreachable on the mesh a moment ago: keep the direct goal
                } else if (onMesh && count >= 1 && active) {
                    if (active[0x19]) {
                        resetPath(); // we were walking a direct goal; try the navmesh again
                    } else if (pathing[0x230]) {
                        resetPath();
                        if (s.navOnMesh && sameGoal && ++s.navFailStreak >= 3) {
                            static std::atomic<unsigned> failLogs{ 0 };
                            if (failLogs.load() < 12 && failLogs.fetch_add(1) < 12) {
                                float me[3]{}; GetPos(actor, me);
                                Log("infantryai: no navmesh path for %s %08X from %.1f %.1f %.1f to %.1f %.1f %.1f (walking it directly)",
                                    kArch[s.role].label, s.uid, me[0], me[1], me[2], goalPos[0], goalPos[1], goalPos[2]);
                            }
                            if (s.fromIncheon && !s.detouring) s.navWantWaypoint = true; // resolved in ThinkSoldier
                            else MarkFailedGoal(s, goalPos, gSimNow);
                            s.navFailStreak = 0;
                            s.navDirectUntil = gSimNow + 6.0;
                            memcpy(s.navDirectGoal, goalPos, 12);
                            onMesh = false;
                        }
                    } else if (sameGoal) {
                        s.navFailStreak = 0;
                    }
                }
            }
            if (!onMesh) {
                goal.valid = false;
                memcpy(goal.meshPosition, goalPos, 12);
                goal.packedKey = goal.meshUid = UINT32_MAX;
            }

            const unsigned goalsCount = *reinterpret_cast<const unsigned*>(pathing + 0x220);
            const bool needSubmit = (goalsCount == 0) ||
                (Dist2D(goalPos, s.navSubmittedGoal) > 0.65f) ||
                (gSimNow - s.navSubmitAt > 1.0) ||
                (onMesh != s.navOnMesh);
            if (needSubmit) {
                E.addGoal(nav, goal, onMesh ? 0u /* AiGoal_Replace */ : 1u /* AiGoal_Replace_Direct */, wantSpd, 0.55f);
                memcpy(s.navSubmittedGoal, goalPos, 12);
                s.navSubmitAt = gSimNow;
                s.navOnMesh = onMesh;
                s.navNeedClear = true;
            }
            if (onMesh && E.updatePath) E.updatePath(pathing, origin);
            if (E.schedulePath) E.schedulePath(pathing, origin);

            E.pathTarget(local, timestep);
            E.directControl(local);
            auto** pedVt = *reinterpret_cast<void***>(pedestrian);
            reinterpret_cast<void(__fastcall*)(void*)>(pedVt[1])(pedestrian);

            const auto* path = *reinterpret_cast<const uint8_t* const*>(pathing + 0x210);
            const unsigned pts = path ? *reinterpret_cast<const unsigned*>(path + 8) : 0;
            s.navWaypoints = pts;
            s.navMeshUid = onMesh ? goal.meshUid : 0;
            s.navActive = true;

            static std::atomic<unsigned> navLogs{ 0 };
            if (onMesh && pts >= 1 && navLogs.load() < 12 && navLogs.fetch_add(1) < 12) {
                Log("infantryai: native Havok navmesh route accepted for %s (%08X): waypoints=%u mesh=%08X",
                    kArch[s.role].label, s.uid, pts, goal.meshUid);
            }

            const auto* nativeIntent = cc + 0x80;
            const float nSpd = *reinterpret_cast<const float*>(nativeIntent + 0x10);
            const float* nDir = reinterpret_cast<const float*>(nativeIntent + 0x14);
            const float nLen = std::hypot(nDir[0], nDir[1]);
            if (nSpd > 0.05f && nLen > 0.05f) {
                outDir[0] = nDir[0] / nLen;
                outDir[1] = nDir[1] / nLen;
                outDir[2] = 0.f;
                outSpeed = Clampf(s.moveSprint ? (std::max)(nSpd, wantSpd) : nSpd, 0.35f, 1.0f);
                return true;
            }
            return false;
        }

        static void ClearNativeNavIfNeeded(Soldier& s, void* actor)
        {
            if (!s.navNeedClear || !actor) return;
            s.navNeedClear = false;
            s.navActive = false;
            s.navLastSpeed = 0.f;
            if (auto* comps = Rd<uint8_t*>(actor, 0x68)) {
                auto* nav = Component(actor, kUidNavComp);
                if (!nav) nav = Rd<uint8_t*>(comps, 0x240);
                if (nav && *reinterpret_cast<const uintptr_t*>(nav) == Base() + 0x176D4B8) {
                    if (auto* pathing = Rd<uint8_t*>(nav, 0x90); pathing &&
                        *reinterpret_cast<const uintptr_t*>(pathing) == Base() + 0x16D2618) {
                        using ResetFn = void(__fastcall*)(void*);
                        reinterpret_cast<ResetFn>((*reinterpret_cast<void***>(pathing))[2])(pathing);
                    }
                }
            }
        }
    }

    // ---- Movement & Intention Hook Taps (called from npcspawn.cc) ----
    bool InfantryAIApplyIntention(void* controller, float timestep)
    {
        if (!gCfg.enabled || gSoldiers.empty()) return false;
        bool handled = false;
        bool longGun = false;
        void* resumeLocomotion = nullptr;
        auto requestedPace = IncheonArmedPace::Inactive;
        auto animation = IncheonArmedAnimation::Shared;
        AcquireSRWLockExclusive(&gLock);
        for (auto& s : gSoldiers) {
            if (s.actionController != controller) continue;
            void* actor = FindSimObj(s.uid);
            if (s.dead || !actor || !IsLivingSimObject(actor) || (!s.downed && GetHealthFrac(actor) <= 0.001f)) break;
            s.lastPtr = actor;
            uint8_t* cc = nullptr;
            if (auto* comps = Rd<uint8_t*>(actor, 0x68)) cc = Rd<uint8_t*>(comps, 0x150);
            auto* intention = static_cast<uint8_t*>(controller) + 0x158;
            auto* weapon = s.fromIncheon && cc ? IncheonEquippedWeapon(actor) : nullptr;
            const bool armed = weapon != nullptr;
            constexpr uint64_t aimOrFire = (1ULL << (73 - 64)) | (1ULL << (76 - 64)) | (1ULL << (77 - 64));
            const bool nativeAim = armed && (s.engagedHostile || s.allowFiring ||
                ((Rd<uint64_t>(intention, 0xB8) | Rd<uint64_t>(cc, 0x138)) & aimOrFire));
            const bool tacticalPose = s.stance != STANCE_STAND || s.covPhase != COV_NONE ||
                s.launching || s.inCqbTeam || s.cqbOutside ||
                s.pose.targetWeight > .05f || s.pose.currentWeight > .05f;
            const bool sharedArmedLocomotion = armed && !nativeAim && !tacticalPose;
            // Every long gun (rifles, SMGs, LMGs) is carried and aimed two-handed. The shared
            // "Gun" locomotion leaves are the pistol set, which is why soldiers ran and aimed
            // with a one-handed pistol grip whatever they carried.
            {
                const char* held = s.activeSlot == SLOT_SECONDARY ? SecondaryWeaponOf(s) : PrimaryWeaponOf(s);
                longGun = armed && !(held && strstr(held, "-pistol-"));
            }
            const bool rifleAim = nativeAim && !tacticalPose &&
                (longGun || IsRifleAnimationItem(AnimationInventoryItem(weapon)));
            const bool specialPose = s.inMelee || s.downed || s.moraleState == MORALE_SURRENDERED ||
                s.pronePhase != PRONE_NONE || s.rvbGunId >= 0;
            const bool cowering = sharedArmedLocomotion && !specialPose && IncheonArmedCowerActive(actor);
            const auto handOffToAim = [&](IncheonArmedPace pace) {
                if (!nativeAim || tacticalPose) return;
                if (rifleAim) {
                    constexpr auto rifleOffset = static_cast<unsigned>(IncheonArmedPace::RifleIdle) -
                        static_cast<unsigned>(IncheonArmedPace::Idle);
                    const auto riflePace = static_cast<IncheonArmedPace>(static_cast<unsigned>(pace) + rifleOffset);
                    if (s.nativeArmedPace == riflePace) return;
                    animation = IncheonArmedAnimation::RifleAim;
                    s.nativeArmedPace = riflePace;
                } else {
                    if (s.nativeArmedPace == IncheonArmedPace::Inactive) return;
                    animation = IncheonArmedAnimation::Native;
                    s.nativeArmedPace = IncheonArmedPace::Inactive;
                }
                resumeLocomotion = cc;
                requestedPace = pace;
            };
            const auto useStandingIdle = [&] {
                handOffToAim(IncheonArmedPace::Idle);
                if (cowering && gSimNow >= s.nextNativeLocomotion) {
                    resumeLocomotion = cc;
                    s.nativeArmedPace = requestedPace = IncheonArmedPace::Idle;
                    s.nextNativeLocomotion = gSimNow + .8;
                    return;
                }
                // Leave aimed fire, cover and tactical poses under their own controllers.
                if (!sharedArmedLocomotion || gSimNow - s.lastShotAt < 3.0) {
                    if (!rifleAim) s.nativeArmedPace = IncheonArmedPace::Inactive;
                    return;
                }
                if (s.nativeArmedPace == IncheonArmedPace::Idle) return;
                s.nativeArmedPace = requestedPace = IncheonArmedPace::Idle;
                resumeLocomotion = cc;
                s.nextNativeLocomotion = gSimNow;
            };
            if (specialPose || !s.hasMoveGoal) {
                if (specialPose) s.nativeArmedPace = IncheonArmedPace::Inactive;
                else useStandingIdle();
                ClearNativeNavIfNeeded(s, actor);
                if (s.holdPosition && !s.inMelee && !s.downed && s.moraleState != MORALE_SURRENDERED) {
                    // Behind cover: keep the native aim / fire requests but drop the native AI's
                    // locomotion input, so it cannot sprint off to a cover object of its own.
                    for (uint8_t* dst : { intention, cc ? cc + 0x80 : static_cast<uint8_t*>(nullptr) }) {
                        if (!dst) continue;
                        *reinterpret_cast<float*>(dst) = 0.f;
                        *reinterpret_cast<float*>(dst + 0x10) = 0.f;
                    }
                    handled = true;
                }
                break;
            }
            float pos[3];
            if (!GetPos(actor, pos)) break;
            const float* goal = s.detouring ? s.detourGoal : s.moveGoal;
            const float dx = goal[0] - pos[0], dy = goal[1] - pos[1];
            const float dist = std::hypot(dx, dy);
            if (dist <= s.moveArrival) {
                useStandingIdle();
                ClearNativeNavIfNeeded(s, actor);
                break;
            }

            // Track real ground displacement & speed so we know immediately if native ActionTree root motion
            // is moving the soldier or if an armed combat stance needs Havok+gait-synced stride assistance!
            const double mDt = gSimNow - s.moveTrackAt;
            if (mDt >= 0.04) {
                const float stepDist = std::hypot(pos[0] - s.moveTrackPos[0], pos[1] - s.moveTrackPos[1]);
                if (stepDist < 4.0f) {
                    s.totalMoved += stepDist;
                    const float instSpd = stepDist / static_cast<float>(mDt);
                    s.actualMoveSpeed = s.actualMoveSpeed * 0.65f + instSpd * 0.35f;
                }
                s.moveTrackPos[0] = pos[0]; s.moveTrackPos[1] = pos[1];
                s.moveTrackAt = gSimNow;
            }

            // 1. Run Sleeping Dogs' native Havok AI navmesh pathfinder & local steering!
            float dir[3] = { dx / dist, dy / dist, 0.f };
            float spdNorm = Clampf(s.moveSpeed / 3.8f, 0.42f, 1.0f);
            StepNativeNavForSoldier(s, actor, timestep, dir, spdNorm);

            // Light soft separation in steering direction only
            for (const auto& o : gSoldiers) {
                if (o.uid == s.uid) continue;
                void* oActor = FindSimObj(o.uid);
                float op[3];
                if (oActor && GetPos(oActor, op)) {
                    const float rx = pos[0] - op[0], ry = pos[1] - op[1];
                    const float rd = std::hypot(rx, ry);
                    if (rd > 0.05f && rd < 0.80f) {
                        const float w = (0.80f - rd) * 1.1f;
                        dir[0] += (rx / rd) * w;
                        dir[1] += (ry / rd) * w;
                    }
                }
            }
            const float dLen = std::hypot(dir[0], dir[1]);
            if (dLen > 1e-4f) { dir[0] /= dLen; dir[1] /= dLen; }

            memcpy(s.navLastDir, dir, 12);
            s.navLastSpeed = spdNorm;

            // 2. Drive native Sleeping Dogs ActionTree locomotion WITHOUT wiping intention + 0xB0!
            // (Matches npcspawn.cc::StepNativeInfantryNav: copy speed/dir into 0x00..0x20 and preserve ActionRequests)
            const bool combatFacing = s.moveCombatFace && (s.faceDir[0] || s.faceDir[1]);
            auto writeMotion = [&](uint8_t* dst) {
                for (size_t off : { 0u, 0x10u }) {
                    *reinterpret_cast<float*>(dst + off) = spdNorm;
                    memcpy(dst + off + 4, dir, 12);
                }
                // Native aiming owns the facing vector, including its vertical component.
                if (nativeAim) return;
                if (combatFacing || sharedArmedLocomotion) {
                    dst[0x20] = 1;
                    const float strafe[3] = { combatFacing ? s.faceDir[0] : dir[0],
                                              combatFacing ? s.faceDir[1] : dir[1], 0.f };
                    memcpy(dst + 0x24, strafe, 12);
                } else {
                    dst[0x20] = 0;
                    memcpy(dst + 0x30, dir, 12);
                }
                if (s.moveSprint || spdNorm >= 0.72f) {
                    *reinterpret_cast<uint64_t*>(dst + 0xB0) |= (1ULL << (65592 - 65536));
                }
            };
            writeMotion(intention);
            if (cc) writeMotion(cc + 0x80);

            // Watchdog: if native ActionTree root motion is moving them (>= 0.55 m/s), keep pure native anim;
            // if armed combat ActionTree holds them in place (< 0.45 m/s for >= 0.12s), enable Havok navmesh
            // steering + 8-directional stock Sleeping Dogs leg walk/strafe animation (incheon_gait.cc) in 1:1 sync!
            if (s.fromIncheon) {
                const auto pace = s.moveSprint || spdNorm >= .72f ? IncheonArmedPace::Run : IncheonArmedPace::Walk;
                handOffToAim(pace);
                if (sharedArmedLocomotion && gSimNow >= s.nextNativeLocomotion &&
                    (cowering || pace != s.nativeArmedPace || s.actualMoveSpeed < .45f)) {
                    resumeLocomotion = cc;
                    s.nativeArmedPace = requestedPace = pace;
                    s.nextNativeLocomotion = gSimNow + .8;
                } else if (!sharedArmedLocomotion && !rifleAim) {
                    s.nativeArmedPace = IncheonArmedPace::Inactive;
                }
                if (!s.moveAssist) {
                    if (s.actualMoveSpeed < 0.45f) {
                        s.stalledMoveSec += timestep;
                        if (s.stalledMoveSec >= 0.6f) { s.moveAssist = true; ++gStats.assists; }
                    } else {
                        s.stalledMoveSec = 0.f;
                    }
                } else if (!nativeAim) {
                    // Assisted and not aiming: turn toward the direction of travel.
                    float lookPt[3] = { pos[0] + dir[0] * 4.f, pos[1] + dir[1] * 4.f, pos[2] };
                    SmoothFaceActor(actor, lookPt, timestep, 220.f);
                }
            } else if (s.navUsingNativeAnim) {
                if (s.actualMoveSpeed < 0.45f) {
                    s.stalledMoveSec += timestep;
                    if (s.stalledMoveSec >= 0.12f) s.navUsingNativeAnim = false;
                } else {
                    s.stalledMoveSec = 0.f;
                }
            } else {
                // While gait-assisted, turn smoothly (no CharacterTeleport snap!) toward move dir or combat target
                if (!s.moveCombatFace) {
                    float lookPt[3] = { pos[0] + dir[0] * 4.f, pos[1] + dir[1] * 4.f, pos[2] };
                    SmoothFaceActor(actor, lookPt, timestep, 220.f);
                } else if (s.faceDir[0] || s.faceDir[1]) {
                    float lookPt[3] = { pos[0] + s.faceDir[0] * 4.f, pos[1] + s.faceDir[1] * 4.f, pos[2] };
                    SmoothFaceActor(actor, lookPt, timestep, 280.f);
                }
            }
            handled = true;
            break;
        }
        ReleaseSRWLockExclusive(&gLock);
        if (resumeLocomotion && longGun && animation == IncheonArmedAnimation::Shared)
            animation = IncheonArmedAnimation::RifleAim; // rifle / SMG carry, not the one-handed pistol run
        if (resumeLocomotion) {
            if (animation != IncheonArmedAnimation::Shared) ++gStats.locoAimHandoff;
            else if (requestedPace == IncheonArmedPace::Idle) ++gStats.locoIdle;
            else if (requestedPace == IncheonArmedPace::Walk) ++gStats.locoWalk;
            else ++gStats.locoRun;
            PlayIncheonArmedLocomotion(resumeLocomotion, requestedPace, animation);
        }
        return handled;
    }

    bool InfantryAIApplyPhysics(uint8_t* physics, float timestep, float outVel[2])
    {
        if (!gCfg.enabled || !physics) return false;
        void* actor = Rd<void*>(physics, 0x28);
        if (!actor) return false;

        // Track ALL active world pedestrians so hostile KPA squads can perceive civilians & police!
        if (!gSoldiers.empty()) TrackWorldActor(actor);

        // When native Pedestrian.act root-motion is moving the soldier, return false (zero physics push).
        // When an armed combat ActionTree node stalls root motion while the soldier has a navmesh route,
        // steer through Havok along the native Havok navmesh vector (s.navLastDir) while incheon_gait.cc
        // drives all 8 leg bones with Sleeping Dogs' stock 8-directional walk/strafe animation cycles in 1:1 sync!
        if (gSoldiers.empty() || !IncheonWalkPoseReady()) return false;
        bool steering = false;
        AcquireSRWLockShared(&gLock);
        for (const auto& s : gSoldiers) {
            if (s.lastPtr != actor) continue;
            if ((s.fromIncheon ? !s.moveAssist : s.navUsingNativeAnim) || s.dead || s.inMelee || !s.hasMoveGoal || s.downed ||
                s.moraleState == MORALE_SURRENDERED || s.pronePhase != PRONE_NONE || s.rvbGunId >= 0)
                break;
            if (s.navLastSpeed > 0.05f) {
                const float spd = s.moveSprint ? (std::min)(3.1f, s.moveSpeed) : (std::min)(1.85f, s.moveSpeed);
                outVel[0] = s.navLastDir[0] * spd;
                outVel[1] = s.navLastDir[1] * spd;
                steering = true;
            }
            break;
        }
        ReleaseSRWLockShared(&gLock);
        return steering;
    }

    bool InfantryAIWalkMotion(void* creature, InfantryWalkMotion& motion)
    {
        if (!gCfg.enabled || !creature || gSoldiers.empty()) return false;
        bool found = false;
        AcquireSRWLockShared(&gLock);
        for (const auto& s : gSoldiers) {
            if (s.creature != creature) continue;
            void* actor = FindSimObj(s.uid);
            qMatrix44 w{};
            if (s.dead || !actor || !IsLivingSimObject(actor) || (!s.downed && GetHealthFrac(actor) <= 0.001f) || !GetWorldMatrix(actor, w)) break;
            motion.uid = s.uid;
            motion.position[0] = w.m[3][0];
            motion.position[1] = w.m[3][1];
            motion.forward[0] = w.m[0][0];
            motion.forward[1] = w.m[0][1];
            motion.left[0] = w.m[1][0];
            motion.left[1] = w.m[1][1];
            const bool fullBodyPose = (s.pose.currentWeight > 0.25f && !s.pose.upperOnly);
            motion.onRoute = s.hasMoveGoal && !s.inMelee && !fullBodyPose && !s.downed &&
                             s.moraleState != MORALE_SURRENDERED && s.pronePhase == PRONE_NONE && s.rvbGunId < 0;
            // nativeRoute == true skips gait override so native Pedestrian.act walk/run animations play untouched
            motion.nativeRoute = (s.fromIncheon ? !s.moveAssist : s.navUsingNativeAnim) || s.inMelee;
            found = true;
            break;
        }
        ReleaseSRWLockShared(&gLock);
        return found;
    }

    // ---- Skeletal Pose Hook Tap (called from incheon_gait.cc::HookWalkPose) ----
    void InfantryAIApplyPose(void* creature)
    {
        if (!gCfg.installed || !creature || gSoldiers.empty()) return;
        if (!gCfg.enabled && !gHasDownedWhileDisabled.load(std::memory_order_acquire)) return;
        PoseRequest req{};
        bool active = false;
        AcquireSRWLockShared(&gLock);
        for (const auto& s : gSoldiers) {
            if (s.creature != creature) continue;
            // CRITICAL: Never overwrite skeleton on dead/dying soldiers -> instant death animation & ragdoll!
            if (s.dead || (s.inMelee && s.rvbGunId < 0)) break;
            if (!gCfg.enabled && !s.downed) break;
            void* actor = FindSimObj(s.uid);
            if (!actor || !IsLivingSimObject(actor) || (!s.downed && GetHealthFrac(actor) <= 0.001f)) break;
            if (s.pose.currentWeight > 0.01f && (s.pose.clip[0] || s.pose.prevClip[0])) {
                req = s.pose;
                active = true;
            }
            break;
        }
        ReleaseSRWLockShared(&gLock);
        if (active && ApplyPoseRequest(creature, req, gSimNow) && strcmp(req.clip, "dshk_gunner") == 0) {
            static std::atomic_flag logged = ATOMIC_FLAG_INIT;
            if (!logged.test_and_set(std::memory_order_relaxed)) Log("infantryai: applied DShK gunner grip pose");
        }
    }

    // Applies a clip from the tactical pose bank to any creature (full body) at clip time `seconds`
    // with blend weight 0..1. Returns false if the clip is unknown. Call it from the pose stage
    // (Creature::ApplyPoseDrivers), the same place InfantryAIApplyPose runs.
    bool InfantryAIApplyClipToCreature(void* creature, const char* clip, float seconds, float weight)
    {
        if (!creature || !clip || !*clip || strlen(clip) >= sizeof(PoseRequest::clip)) return false;
        if (gPoseBank.find(clip) == gPoseBank.end()) return false;
        PoseRequest req;
        strcpy_s(req.clip, clip);
        const double now = gSimNow;
        req.startTime = now - static_cast<double>(seconds);
        req.loop = false;
        req.upperOnly = false;
        req.targetWeight = req.currentWeight = Clampf(weight, 0.f, 1.f);
        return ApplyPoseRequest(creature, req, now);
    }

    float InfantryAIClipDuration(const char* clip)
    {
        return ClipDuration(clip);
    }

    // ---- Bullet Fire Hook Tap (suppression, gunfire hearing, spread scaling, FF gating) ----
    bool InfantryAIOnFireBullet(void* owner, const float* pos, const float* muzzleDir,
        const float* velocity, float outPos[3], float outDir[3], float outVel[3], bool& modified)
    {
        modified = false;
        if (!gCfg.enabled || gSoldiers.empty() || !pos || !muzzleDir) return true;
        const double now = gSimNow;
        const float dl = sqrtf(muzzleDir[0] * muzzleDir[0] + muzzleDir[1] * muzzleDir[1] + muzzleDir[2] * muzzleDir[2]);
        if (dl < 1e-4f) return true;
        float dir[3] = { muzzleDir[0] / dl, muzzleDir[1] / dl, muzzleDir[2] / dl };

        bool allowShot = true;
        AcquireSRWLockExclusive(&gLock);

        bool shooterAllied = owner && owner == LocalPlayer();
        Soldier* shooterSol = nullptr;
        if (owner) {
            const uint32_t oUid = Rd<uint32_t>(owner, 0x48);
            shooterSol = FindSoldier(oUid);
            if (shooterSol) shooterAllied = shooterSol->allied;
        }

        // If shooter is an InfantryAI soldier: apply TIF spread formula, muzzle lift, FF check, rocket tracking!
        if (shooterSol) {
            // A covering burst fires even though the running branch has firing off.
            const bool covering = now < shooterSol->coverFireUntil && shooterSol->coverFireShots > 0;
            // Covering shots skip the think-time friend check, so check the real muzzle line here.
            bool coverBlocked = false;
            if (covering && !shooterSol->allowFiring) {
                const float aim[3] = { pos[0] + dir[0] * 25.f, pos[1] + dir[1] * 25.f, pos[2] + dir[2] * 25.f };
                float bp[3];
                coverBlocked = AllyInLine(*shooterSol, pos, aim, kArch[shooterSol->role].spread * 2.2f, bp) != 0;
            }
            if ((!shooterSol->allowFiring && (!covering || coverBlocked)) || shooterSol->dead || shooterSol->inMelee || shooterSol->downed ||
                shooterSol->moraleState == MORALE_SURRENDERED || Reloading(*shooterSol)) {
                allowShot = false;
                ++gStats.blockedShots;
            } else {
                const Archetype& arch = kArch[shooterSol->role];
                if (now - shooterSol->lastShotAt > 0.8) shooterSol->burstShots = 0;
                ++shooterSol->burstShots;
                ++shooterSol->shotsFired;
                // One round per frame (shotgun pellets arrive as several calls with the same time).
                if (now != shooterSol->lastShotAt && shooterSol->activeSlot != SLOT_LAUNCHER) {
                    if (shooterSol->magAmmo > 0) --shooterSol->magAmmo;
                    if (covering) --shooterSol->coverFireShots;
                    if (shooterSol->magAmmo <= 0) StartReload(*shooterSol, now);
                }
                shooterSol->lastShotAt = now;

                // If AT Gunner just fired launcher: decrement rockets & enter 0.6s post-shot hold
                if (shooterSol->launching && shooterSol->activeSlot == SLOT_LAUNCHER) {
                    if (shooterSol->rocketsLeft > 0) --shooterSol->rocketsLeft;
                    shooterSol->launchHoldUntil = now + 0.6;
                    shooterSol->nextLauncherUse = now + RandRange(25.0f, 40.0f);
                    if (auto* sq = FindSquad(shooterSol->squadId)) sq->nextLauncherAt = now + 15.0;
                    Log("infantryai: AT Gunner (%08X) FIRED RPG-7 (%d rockets left)", shooterSol->uid, shooterSol->rocketsLeft);
                }

                // TIF spread_deg formula (sv_weapon.lua)
                float deg = arch.spread;
                if (shooterSol->hasMoveGoal && shooterSol->moveSpeed > 0.5f) deg *= arch.spreadMoving;
                if (now - shooterSol->engagedAt < 1.5)
                    deg *= 1.f + (arch.firstShots - 1.f) * static_cast<float>(1.0 - (now - shooterSol->engagedAt) / 1.5);
                deg *= (1.f + 1.5f * shooterSol->supp);
                if (shooterSol->blindFiring) deg *= 4.0f;
                if (shooterSol->pronePhase == PRONE_IN) deg *= 0.4f; // prone and settled: steady aim
                if (shooterSol->moraleState >= MORALE_SHAKEN) deg *= 1.25f;
                if (shooterSol->panic) deg *= 3.0f;
                if (covering) deg *= 2.2f; // TIF spread_deg: covering fire on the run
                const float drift = shooterSol->bipodBraced ? 0.05f : 0.14f;
                deg *= (std::min)(2.0f, 1.f + drift * shooterSol->burstShots);
                deg /= (std::max)(0.1f, gCfg.accuracyScale);
                if (shooterSol->fromIncheon && !shooterSol->allied && !shooterSol->launching)
                    deg *= 1.15f;

                // Triangular spread perturbation
                const float yawErr = ((RandRange(-1.f, 1.f) + RandRange(-1.f, 1.f)) * 0.5f) * deg * kDeg2Rad;
                const float pitErr = ((RandRange(-1.f, 1.f) + RandRange(-1.f, 1.f)) * 0.5f) * deg * 0.7f * kDeg2Rad;
                const float cy = cosf(yawErr), sy = sinf(yawErr);
                outDir[0] = dir[0] * cy - dir[1] * sy;
                outDir[1] = dir[0] * sy + dir[1] * cy;
                outDir[2] = dir[2] + pitErr;
                const float ol = sqrtf(outDir[0] * outDir[0] + outDir[1] * outDir[1] + outDir[2] * outDir[2]);
                if (ol > 1e-4f) { outDir[0] /= ol; outDir[1] /= ol; outDir[2] /= ol; }
                memcpy(outPos, pos, 12);
                if (shooterSol->blindFiring) outPos[2] += 14.f * kU; // Blindfire raised muzzle
                if (velocity) {
                    const float speed = sqrtf(velocity[0] * velocity[0] + velocity[1] * velocity[1] + velocity[2] * velocity[2]);
                    outVel[0] = outDir[0] * speed; outVel[1] = outDir[1] * speed; outVel[2] = outDir[2] * speed;
                }
                modified = true;
                memcpy(dir, outDir, 12);
            }
        }

        // Apply bullet suppression (90u = 2.29m cylinder) & gunfire hearing (3500u = 88.9m) to opposing soldiers
        if (allowShot) {
            for (auto& s : gSoldiers) {
                if (!IsLiveSoldier(s)) continue;
                if (s.fromIncheon && IncheonSessionActive()) {
                    if (!IsIncheonHostileTarget(s, owner)) continue;
                } else if (s.allied == shooterAllied) {
                    continue;
                }
                float sp[3];
                if (!GetPos(FindSimObj(s.uid), sp)) continue;
                const float rx = sp[0] - pos[0], ry = sp[1] - pos[1], rz = (sp[2] + 1.0f) - pos[2];
                const float along = rx * dir[0] + ry * dir[1] + rz * dir[2];
                const float dist = sqrtf(rx * rx + ry * ry + rz * rz);

                // Gunfire hearing (3500u = 88.9m)
                if (dist < 3500.f * kU) {
                    s.hasStimulus = true;
                    memcpy(s.stimPos, pos, 12);
                    s.stimAt = now;
                    if (dist < 1600.f * kU && owner) {
                        const uint32_t oUid = Rd<uint32_t>(owner, 0x48);
                        bool found = false;
                        for (auto& c : s.contacts) {
                            if (c.entUid == oUid) {
                                c.confirmed = true;
                                if (!c.visible) { memcpy(c.pos, pos, 12); c.heardAt = now; c.source = 1; }
                                found = true; break;
                            }
                        }
                        if (!found) {
                            Contact c;
                            c.entUid = oUid; c.entPtr = owner; c.isPlayer = (owner == LocalPlayer());
                            c.isCombatant = true;
                            c.confirmed = true; memcpy(c.pos, pos, 12); c.heardAt = now; c.source = 1;
                            s.contacts.push_back(c);
                        }
                    }
                }

                // Near-miss bullet suppression cylinder (60u..8000u along, perp < 90u = 2.29m)
                if (along > 60.f * kU && along < 8000.f * kU) {
                    const float px = rx - dir[0] * along, py = ry - dir[1] * along, pz = rz - dir[2] * along;
                    const float perp = sqrtf(px * px + py * py + pz * pz);
                    const float nearR = 90.f * kU;
                    if (perp < nearR) {
                        const float amt = (1.f - perp / nearR) * 0.16f;
                        AddSuppression(s, amt, pos, owner, now);
                        // Whizby flinch (< 45u = 1.14m, 30% chance, 4s cooldown)
                        if (perp < nearR * 0.5f && now >= s.nextWhizbyAt && Rand01() < 0.30f) {
                            s.nextWhizbyAt = now + 4.0;
                            s.reactUntil = (std::max)(s.reactUntil, now + 0.3);
                        }
                    }
                }
            }
        }

        ReleaseSRWLockExclusive(&gLock);
        return allowShot;
    }

    // ---- Health Damage & Lethal-to-Downed Interception (called from gore.cc) ----
    bool InfantryAIOnDamage(void* healthComp, int& iDamage, void* attacker,
        const uint8_t* hitRecord, bool bProjectileDamage)
    {
        if (!gCfg.enabled || !healthComp || gSoldiers.empty()) return false;
        void* victim = Rd<void*>(healthComp, 0x28);
        if (!victim) return false;
        const uint32_t uid = Rd<uint32_t>(victim, 0x48);
        const float hpBefore = Rd<float>(healthComp, 0x54);
        const bool isExpl = hitRecord && (Rd<void*>(hitRecord, 0x110) != nullptr);

        bool interceptedDown = false;
        AcquireSRWLockExclusive(&gLock);
        if (auto* s = FindSoldier(uid)) {
            const double now = gSimNow;
            s->lastHurtAt = now;
            if (!s->dead && !s->downed && s->moraleState != MORALE_SURRENDERED) {
                const bool lethalHit = (hpBefore - static_cast<float>(iDamage) <= 0.f);

                // Downed / Last Stand check (sv_casualty.lua: lethal hit, dmg<=150, non-explosion, 20% roll, >=2 able allies within 38m, 40s squad cooldown)
                if (lethalHit && gCfg.downedEnabled && hpBefore > 10.f && !isExpl && iDamage <= 150) {
                    auto* sq = FindSquad(s->squadId);
                    if (sq && now >= sq->nextDownAt && Rand01() < gCfg.downedChance) {
                        bool anyDown = false;
                        int ableAllies = 0;
                        float vPos[3]{}; GetPos(victim, vPos);
                        for (uint32_t mUid : sq->members) {
                            if (mUid == s->uid) continue;
                            auto* m = FindSoldier(mUid);
                            if (!m) continue;
                            if (m->downed) { anyDown = true; break; }
                            float mp[3];
                            if (IsAbleAlly(*m) && GetPos(FindSimObj(mUid), mp) && Dist2D(vPos, mp) <= 1500.f * kU)
                                ++ableAllies;
                        }
                        if (!anyDown && ableAllies >= 2) {
                            // Clamp damage to leave 10 HP and enter DOWNED state!
                            iDamage = (std::max)(0, static_cast<int>(hpBefore) - 10);
                            s->downed = true;
                            s->treated = false;
                            s->downedAt = now;
                            s->bleedoutAt = now + gCfg.bleedoutSec;
                            s->downedCrawled = false;
                            s->covPhase = COV_NONE;
                            s->pronePhase = PRONE_NONE;
                            s->inMelee = false;
                            s->rvbGunId = -1;
                            s->rvbClaimId = -1;
                            sq->nextDownAt = now + 40.0;
                            DropOrStripWeapon(victim);
                            ApplyAIEngagement(*s, victim, nullptr, false, now);
                            PlayIncheonCombatBark(VoiceOf(*s), "pain", victim);
                            for (uint32_t mUid : sq->members) {
                                if (mUid != s->uid) if (auto* m = FindSoldier(mUid)) AddMorale(*m, -0.08f);
                            }
                            interceptedDown = true;
                            Log("infantryai: %s (%08X) DOWNED (10 HP, %.0fs bleedout, waiting for medic!)",
                                kArch[s->role].label, s->uid, gCfg.bleedoutSec);
                        }
                    }
                }

                if (lethalHit && !interceptedDown) {
                    // IMMEDIATE release on killing blow: clear custom pose/cover/movement right now
                    // so Sleeping Dogs plays the native death animation & ragdoll on frame 0 with ZERO delay!
                    s->dead = true;
                    s->covPhase = COV_NONE;
                    s->pronePhase = PRONE_NONE;
                    s->inMelee = false;
                    s->allowFiring = false;
                    ClearSoldierPoseImmediate(*s);
                    ClearMoveGoal(*s);
                } else if (!interceptedDown) {
                    // Non-lethal hit: hurt suppression (+0.35) & morale loss (-min(0.25, dmg/120))
                    float attPos[3]{};
                    const bool haveAtt = attacker && GetPos(attacker, attPos);
                    AddSuppression(*s, 0.35f, haveAtt ? attPos : nullptr, attacker, now);
                    // Morale loss scales with the share of health lost. The GMod formula
                    // (min(0.25, dmg/120)) was tuned for 100 HP soldiers and ~25 damage hits; with
                    // Sleeping Dogs weapon damage it took a quarter of morale per bullet, so two
                    // hits plus one nearby casualty broke nearly every soldier within seconds.
                    float curHp = 0.f, maxHp = 185.f;
                    GetHealthFrac(victim, &curHp, &maxHp);
                    AddMorale(*s, -(std::min)(0.12f, 0.45f * static_cast<float>(iDamage) / (std::max)(60.f, maxHp)));
                }
            }
        }
        ReleaseSRWLockExclusive(&gLock);
        return interceptedDown;
    }

    void InfantryAIOnDeath(void* victim, const uint8_t* hitRecord)
    {
        if (!gCfg.installed || !victim || gSoldiers.empty()) return;
        if (!gCfg.enabled) {
            if (!gHasDownedWhileDisabled.load(std::memory_order_acquire)) return;
            const uint32_t uid = Rd<uint32_t>(victim, 0x48);
            AcquireSRWLockExclusive(&gLock);
            if (auto* dead = FindSoldier(uid)) {
                dead->dead = true;
                dead->downed = false;
                ClearSoldierPoseImmediate(*dead);
                ClearMoveGoal(*dead);
            }
            ReleaseSRWLockExclusive(&gLock);
            return;
        }
        const uint32_t uid = Rd<uint32_t>(victim, 0x48);
        float vPos[3]{}; GetPos(victim, vPos);
        const double now = gSimNow;

        AcquireSRWLockExclusive(&gLock);
        if (auto* dead = FindSoldier(uid)) {
            const int sqId = dead->squadId;
            const bool wasAllied = dead->allied;
            const bool wasLeader = (dead->role == ROLE_LEADER);
            if (dead->rvbGunId >= 0) {
                if (auto* emp = FindEmplacement(dead->rvbGunId)) DismountEmplacement(*emp, now, "gunner killed");
            }
            dead->dead = true;
            dead->downed = false;
            dead->covPhase = COV_NONE;
            dead->pronePhase = PRONE_NONE;
            dead->inMelee = false;
            dead->allowFiring = false;
            ClearSoldierPoseImmediate(*dead);
            ClearMoveGoal(*dead);
            PlayIncheonCombatBark(VoiceOf(*dead), "death", victim);

            // Morale penalties & man_down alert (sv_morale.lua + tif_soldier.lua)
            for (auto& o : gSoldiers) {
                if (o.uid == uid || !IsLiveSoldier(o)) continue;
                float op[3]{}; GetPos(FindSimObj(o.uid), op);
                if (o.allied == wasAllied) {
                    // Casualty shock, sized for battles with dozens of deaths per minute (TIF used
                    // -0.38 / -0.18 / -0.10 for four-man skirmishes, which chain-broke whole sectors).
                    if (o.squadId == sqId && sqId > 0) {
                        AddMorale(o, wasLeader ? -0.22f : -0.10f);
                    } else if (Dist2D(vPos, op) <= 1000.f * kU) {
                        AddMorale(o, -0.04f);
                    }
                    if (Dist2D(vPos, op) <= 1200.f * kU) {
                        o.hasStimulus = true; memcpy(o.stimPos, vPos, 12); o.stimAt = now;
                    }
                } else {
                    // Opposing side morale boost (+0.03 squad)
                    if (Dist2D(vPos, op) <= 1500.f * kU) AddMorale(o, +0.03f);
                }
            }
        }
        ReleaseSRWLockExclusive(&gLock);
    }

    void InfantryAIOnExplosion(const float* pos)
    {
        if (!gCfg.enabled || !pos || gSoldiers.empty()) return;
        const double now = gSimNow;
        AcquireSRWLockExclusive(&gLock);
        // Record 8-second TIF explosion danger zone for navmesh avoidance (sv_move.lua)
        gAvoidZones.push_back({ { pos[0], pos[1], pos[2] }, now + 8.0 });
        if (gAvoidZones.size() > 16) gAvoidZones.erase(gAvoidZones.begin());
        for (auto& s : gSoldiers) {
            if (!IsLiveSoldier(s)) continue;
            float sp[3]{};
            if (!GetPos(FindSimObj(s.uid), sp)) continue;
            const float d = Dist2D(pos, sp);
            if (d < 450.f * kU) {
                AddSuppression(s, 0.7f * (1.f - d / (450.f * kU)), pos, nullptr, now);
            }
            if (d < 4500.f * kU) {
                s.hasStimulus = true; memcpy(s.stimPos, pos, 12); s.stimAt = now;
            }
        }
        ReleaseSRWLockExclusive(&gLock);
    }

    bool InfantryAIIsDownedOrSurrendered(uint32_t simUid)
    {
        if (!gCfg.installed || gSoldiers.empty()) return false;
        if (!gCfg.enabled && !gHasDownedWhileDisabled.load(std::memory_order_acquire)) return false;
        bool res = false;
        AcquireSRWLockShared(&gLock);
        if (auto* s = FindSoldier(simUid))
            res = s->downed || (gCfg.enabled && s->moraleState == MORALE_SURRENDERED);
        ReleaseSRWLockShared(&gLock);
        return res;
    }

    bool InfantryAIIsSurrendered(uint32_t simUid)
    {
        if (!gCfg.enabled || gSoldiers.empty()) return false;
        bool res = false;
        AcquireSRWLockShared(&gLock);
        if (auto* s = FindSoldier(simUid))
            res = (s->moraleState == MORALE_SURRENDERED);
        ReleaseSRWLockShared(&gLock);
        return res;
    }

    bool InfantryAIWantsUnarmed(uint32_t simUid)
    {
        if (!gCfg.enabled || gSoldiers.empty()) return false;
        bool res = false;
        AcquireSRWLockShared(&gLock);
        if (auto* s = FindSoldier(simUid))
            res = s->inMelee || s->downed || s->rvbGunId >= 0 || s->moraleState == MORALE_SURRENDERED || s->dead;
        ReleaseSRWLockShared(&gLock);
        return res;
    }

    bool InfantryAIManagesActor(uint32_t simUid)
    {
        if (!gCfg.enabled || !simUid || gSoldiers.empty()) return false;
        bool found = false;
        AcquireSRWLockShared(&gLock);
        found = (FindSoldier(simUid) != nullptr);
        ReleaseSRWLockShared(&gLock);
        return found;
    }

    static Role ClassifyIncheonTifRole(const char* weaponSet, const char* sceneName)
    {
        const std::string w = weaponSet ? weaponSet : "";
        const std::string n = sceneName ? sceneName : "";
        if (w.find("DP27") != std::string::npos || w.find("BAR") != std::string::npos) return ROLE_SUPPORT;
        if (w.find("PTRD") != std::string::npos || w.find("RPG") != std::string::npos) return ROLE_AT_GUNNER;
        if (w.find("Springfield") != std::string::npos || w.find("Kar98") != std::string::npos) return ROLE_MARKSMAN;
        if (n == "lin" || n == "u01" || n == "allied_landing_party" || n == "e02") return ROLE_LEADER;
        if (w.find("PPSh") != std::string::npos || w.find("PPS43") != std::string::npos ||
            w.find("Thompson") != std::string::npos || w.find("GreaseGun") != std::string::npos ||
            w.find("MP40") != std::string::npos) return ROLE_ASSAULT;
        if (w.find("Shotgun") != std::string::npos || w.find("M680") != std::string::npos) return ROLE_BREACHER;
        if (w.find("TT33") != std::string::npos || w.find("ColtM1911") != std::string::npos) return ROLE_SECURITY;
        return ROLE_RIFLEMAN;
    }

    void InfantryAIRegisterIncheonSoldier(void* actor, uint32_t simUid, bool allied,
        const char* sceneName, const char* weaponSet, const char* voiceFaction)
    {
        if (!gCfg.enabled || !E.ready || !actor || !simUid) return;
        qMatrix44 wf{};
        if (!GetWorldMatrix(actor, wf)) return;
        const float pos[3] = { wf.m[3][0], wf.m[3][1], wf.m[3][2] };
        const float yaw = atan2f(wf.m[0][1], wf.m[0][0]);

        AcquireSRWLockExclusive(&gLock);
        if (FindSoldier(simUid) != nullptr) {
            ReleaseSRWLockExclusive(&gLock);
            return;
        }

        const Role role = ClassifyIncheonTifRole(weaponSet, sceneName);
        PrepareIncheonWalkPose(actor);

        // Cluster into spatial sector squads (<= 6 members within 58m of squad anchor)
        int sqId = 0;
        float playerPos[3]{};
        const bool havePlayer = GetPos(LocalPlayer(), playerPos);
        const bool nearPlayer = allied && havePlayer && Dist2D(pos, playerPos) < 85.f;
        for (auto& q : gSquads) {
            if (!q.fromIncheon || q.allied != allied) continue;
            if (q.members.size() >= 6) continue;
            if (allied && q.playerLed != nearPlayer) continue;
            if (Dist2D(q.orderPos, pos) <= 58.f) {
                sqId = q.id;
                break;
            }
        }
        if (sqId == 0) {
            Squad sq;
            sq.id = gNextSquadId++;
            sq.allied = allied;
            sq.fromIncheon = true;
            sq.playerLed = nearPlayer;
            sq.order = nearPlayer ? ORD_FOLLOW : ORD_FREE;
            sq.formation = FORM_WEDGE;
            memcpy(sq.orderPos, pos, sizeof(sq.orderPos));
            sq.orderYaw = yaw;
            sq.orderTime = gSimNow;
            sqId = sq.id;
            gSquads.push_back(std::move(sq));
        }

        Soldier s;
        s.uid = simUid;
        s.lastPtr = actor;
        s.role = role;
        s.allied = allied;
        s.fromIncheon = true;
        s.squadId = sqId;
        s.sceneName = sceneName ? sceneName : "";
        s.primaryWeaponSet = (weaponSet && *weaponSet) ? weaponSet : kArch[role].kpaPrimary;
        s.secondaryWeaponSet = allied ? "object-physical-weapon-firearm-pistol-SDMOD_ColtM1911" : kWepTT33;
        s.voiceFaction = (voiceFaction && *voiceFaction) ? voiceFaction : (allied ? "us" : "kpa");
        s.isPro = (role == ROLE_LEADER) || (Rand01() < 0.15f);
        s.moraleScale = s.isPro ? 0.85f : 1.0f;
        s.morale = BaseMoraleOf(role);
        s.awareSince = gSimNow;
        s.nextLauncherUse = gSimNow + RandRange(4.0f, 10.0f);
        memcpy(s.postPos, pos, sizeof(s.postPos));
        memcpy(s.spawnPos, pos, sizeof(s.spawnPos));
        s.moveTrackPos[0] = pos[0]; s.moveTrackPos[1] = pos[1];
        s.moveTrackAt = gSimNow;
        s.postYaw = yaw;
        s.hasPost = true;
        // Soldiers released from the reinforcement truck bed play the jump-down clip as they drop.
        if (sceneName && !strncmp(sceneName, "US reinforcement", 16) && !strstr(sceneName, "driver") &&
            ClipDuration("jump_down") > 0.f) {
            strcpy_s(s.oneShotClip, "jump_down");
            s.oneShotUntil = gSimNow + Clampf(ClipDuration("jump_down"), 0.8f, 1.6f);
        }
        if (uint8_t* ai = Component(actor, kUidAIEntity)) {
            ai[kAIHostility] = 1;
            *reinterpret_cast<float*>(ai + kAIRange0) = 120.f;
            *reinterpret_cast<float*>(ai + kAIRange1) = 120.f;
        }
        gSoldiers.push_back(std::move(s));

        if (auto* sq = FindSquad(sqId)) {
            sq->members.push_back(simUid);
            if (static_cast<int>(sq->members.size()) > sq->peakSize) sq->peakSize = static_cast<int>(sq->members.size());
            if (!sq->leaderUid || role == ROLE_LEADER) ElectSquadLeader(*sq);
        }
        Log("infantryai: registered Incheon %s %s '%s' (%08X) role=%s squad=%d voice=%s wep=%s",
            allied ? "ALLIED" : "HOSTILE", nearPlayer ? "(player-led)" : "(sector)",
            sceneName ? sceneName : "?", simUid, kArch[role].label, sqId,
            voiceFaction ? voiceFaction : "?", weaponSet ? weaponSet : "none");
        ReleaseSRWLockExclusive(&gLock);
    }

    bool InfantryAIQueueEmplacement(const float pos[3], float yawRadians, uint32_t gunnerUid)
    {
        if (!gCfg.enabled || !gCfg.rvbEnabled || !pos || !std::isfinite(yawRadians) ||
            !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return false;
        AcquireSRWLockExclusive(&gLock);
        const bool queued = QueueEmplacementSpawn(pos, yawRadians, true, gunnerUid);
        ReleaseSRWLockExclusive(&gLock);
        return queued;
    }

    void InfantryAIClearIncheonSoldiers()
    {
        GrenadePropClear();
        std::vector<uint32_t> mapProps;
        AcquireSRWLockExclusive(&gLock);
        for (auto& e : gEmplacements) {
            if (!e.fromIncheon) continue;
            if (e.gunnerUid || e.playerMounted)
                DismountEmplacement(e, gSimNow, "mission ended");
            mapProps.push_back(e.propUid);
        }
        gEmplacements.erase(std::remove_if(gEmplacements.begin(), gEmplacements.end(),
            [](const Emplacement& e) { return e.fromIncheon; }), gEmplacements.end());
        if (E.ready) {
            if (void* orm = E.ormInstance()) {
                for (const auto& p : gPending)
                    if (p.fromIncheon) E.release(orm, p.cSet);
            }
        }
        gPending.erase(std::remove_if(gPending.begin(), gPending.end(),
            [](const PendingSpawn& p) { return p.fromIncheon; }), gPending.end());
        gSoldiers.erase(std::remove_if(gSoldiers.begin(), gSoldiers.end(),
            [](const Soldier& s) { return s.fromIncheon; }), gSoldiers.end());
        gSquads.erase(std::remove_if(gSquads.begin(), gSquads.end(),
            [](const Squad& q) { return q.fromIncheon; }), gSquads.end());
        ReleaseSRWLockExclusive(&gLock);
        if (E.queueDelete) {
            for (uint32_t uid : mapProps)
                if (void* prop = FindSimObj(uid)) E.queueDelete(prop);
        }
    }

    const char* InfantryAIMenuLabel(size_t index)
    {
        if (!gCfg.enabled || index >= _countof(kMenuItems)) return nullptr;
        return kMenuItems[index].label;
    }

    void InfantryAIMenuAction(size_t index)
    {
        if (!gCfg.enabled || index >= _countof(kMenuItems)) return;
        AcquireSRWLockExclusive(&gLock);
        kMenuItems[index].fn();
        ReleaseSRWLockExclusive(&gLock);
    }

    void GetInfantryAIHudInfo(InfantryAIHudInfo& out)
    {
        out = {};
        if (!gCfg.enabled) return;
        AcquireSRWLockShared(&gLock);
        out.surrenderEnabled = gCfg.surrenderEnabled;
        out.emplacements = static_cast<int>(gEmplacements.size());
        for (const auto& s : gSoldiers) {
            if (s.allied) {
                ++out.alliedTotal;
                if (s.downed) ++out.alliedDowned;
                if (s.supp > 0.45f) ++out.alliedSuppressed;
            } else {
                ++out.hostileTotal;
                if (s.moraleState == MORALE_SURRENDERED) ++out.hostileSurrendered;
                else if (s.moraleState == MORALE_BROKEN) ++out.hostileBroken;
            }
        }
        out.visible = (out.alliedTotal > 0 || out.hostileTotal > 0 || out.emplacements > 0 || gSimNow < gHudStatusUntil);
        if (auto* sq = ActiveAlliedSquad()) {
            static constexpr const char* kOrd[]  = { "FREE", "HOLD", "FOLLOW", "REGROUP", "ADVANCE", "PATROL", "CQB CLEAR" };
            static constexpr const char* kForm[] = { "Wedge", "Column", "Line", "File" };
            static constexpr const char* kTac[]  = { "", " [HOLD]", " [ENGAGE]", " [BOUNDING]", " [FLANKING]", " [WITHDRAW]" };
            sprintf_s(out.orderLine, "Allied Squad: %s / %s%s (Morale %.0f%%)",
                kOrd[sq->order], kForm[sq->formation], kTac[sq->tactic], SquadAverageMorale(*sq) * 100.f);
        } else {
            strcpy_s(out.orderLine, "InfantryAI Active  [Num1-6 Orders | Num7 Form | Num8 Surrender]");
        }
        strcpy_s(out.statusLine, (gSimNow < gHudStatusUntil) ? gHudStatus : "F9 -> InfantryAI to spawn KPA Fireteams, Squads, Roles & DShK");
        ReleaseSRWLockShared(&gLock);
    }
}
