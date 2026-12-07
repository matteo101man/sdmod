// Native Gore & Dismemberment runtime for Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// Architecture:
//   1. Universal dismemberment rendering across living, dying, and ragdolled NPCs (all LODs + shadows):
//      - CompositeDrawableComponent::DrawSkinnedModel (0x3790) tags thread_local tDrawSimUid via RAII.
//      - Skinning::DrawSkinnedModel (0x1D300) collapses severed skeleton bones by substituting a slot
//        from a 64-slot static ring buffer for bone_inverse_array (indexed by skelBone) with tiny
//        1e-4 diagonal rows and row3=(0,0,0,1), copying stump translation into a stack transform_array
//        copy, and disabling mUsePersistentCache (+0xA1).
//      - CompositeDrawableComponent::DrawRigidModel (0x35E0) skips rigid attachments (hats, helmets,
//        glasses, watches, held props) mounted on severed bones (binding +0x70).
//   2. Damage, hit-position, melee, explosion, death, and post-death corpse hooks:
//      - BulletManager::ApplyDamage (0x456DF0) captures exact bullet hit point/normal, queues subtle
//        bullet blood sprays, and enables shooting limbs off already-dead ragdolls.
//      - HitReactionComponent::HandleHitReaction (0x534680) captures melee/collision hit positions.
//      - HealthComponent::ApplyHealthDamage (0x5221C0) evaluates limb severing on lethal blows,
//        heavy hits above threshold, explosions, and corpse hacking.
//      - HealthComponent::OnDeath (0x53F740) guarantees headshot kills, full-gib explosions, and
//        expanding blood pools even when damage bypassed ApplyHealthDamage.
//   3. Main-thread GoreFrame() service (called from content.cc::GameFrame()):
//      - Preloads all 18 gib PropertySets once via ObjectResourceManager::PreLoadCriticalResource.
//      - Executes all SpawnObject / Inflate / SetMotionType / SetVelocity / SetAngularVelocity /
//        CreateEffect / CastRay / QueueDelete / PlayGoreSound operations safely on the game thread.
//      - Drives live arterial stump blood spurts, delayed ground-projected blood pools, fixed
//        ring-buffer gib GC, and stale DismemberState cleanup.
#include "gore.hh"
#include "modmenu.hh"
#include "engine.hh"
#include "audio.hh"
#include "log.hh"
#include "infantryai.hh"
#include "expanded_movesets.hh"
#include "spatch.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc (case-sensitive CRC32)

    namespace
    {
        // ---- Verified GOG CL492282 engine addresses (all prologue-checked by Resolve) ----
        static constexpr Func kCDCDrawSkinned = {
            "CompositeDrawableComponent::DrawSkinnedModel", 0, 0x3790,
            "48 89 74 24 18 55 57 41 54 41 56 41 57 48 8D 6C"
        };
        static constexpr Func kCDCDrawRigid = {
            "CompositeDrawableComponent::DrawRigidModel", 0, 0x35E0,
            "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57"
        };
        static constexpr Func kSkinningDraw = {
            "Skinning::DrawSkinnedModel", 0, 0x1D300,
            "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41"
        };
        static constexpr Func kBulletApplyDamage = {
            "BulletManager::ApplyDamage", 0, 0x456DF0,
            "48 8B C4 55 41 56 41 57 48 8D 68 A9 48 81 EC A0"
        };
        static constexpr Func kHealthApplyDamage = {
            "HealthComponent::ApplyHealthDamage", 0, 0x5221C0,
            "40 55 56 57 48 83 EC 40 48 8B 41 28 49 8B E9 49"
        };
        static constexpr Func kHealthOnDeath = {
            "HealthComponent::OnDeath", 0, 0x53F740,
            "40 56 57 41 56 48 83 EC 30 48 C7 44 24 20 FE FF"
        };
        static constexpr Func kHitReactionHandle = {
            "HitReactionComponent::HandleHitReaction", 0, 0x534680,
            "80 B9 B8 00 00 00 01 74 35 44 8B 42 04 8B 05 81"
        };

        // Called engine functions
        static constexpr Func kGetAnimComp = {
            "SimObject::GetBaseAnimation", 0, 0x513DF0,
            "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24"
        };
        static constexpr Func kGetBoneIndex = {
            "Skeleton::GetBoneIndex", 0, 0x1B94E0,
            "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30"
        };
        // SkeletalPose::GetPositionWS (0x1BBCE0) is hooked earlier by tcguard.cc::InstallTrueCrowdGuard();
        // pass nullptr prologue so Resolve() succeeds and calls cleanly through tcguard's detour.
        static constexpr Func kBoneWorld = {
            "SkeletalPose::GetPositionWS", 0, 0x1BBCE0, nullptr
        };
        static constexpr Func kGetOrm = {
            "ObjectResourceManager::Instance", 0, 0x43F270,
            "48 8B 05 71 23 FC 01 C3"
        };
        static constexpr Func kPreloadCritical = {
            "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0,
            "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8"
        };
        static constexpr Func kGetComp = {
            "SimObject::GetComponentOfType", 0, 0x190A60,
            "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33"
        };
        static constexpr Func kGetCompNext = {
            "SimObject::GetComponentOfTypeNext", 0, 0x190AC0,
            "48 89 5C 24 08 8B 59 60 45 8B D0 44 8B DA"
        };
        static constexpr Func kFindSimObject = {
            "SimObjectManager::Find", 0, 0x190BD0,
            "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9"
        };
        static constexpr Func kQueueDelete = {
            "SimObject::QueueDelete", 0, 0x190550,
            "48 8B D1 48 8D 0D 46 BE 1C 02 E9"
        };
        static constexpr Func kInflate = {
            "RigidBodyComponent::Inflate", 0, 0x468E90,
            "40 53 48 83 EC 20 8B 81 08 01 00 00 48 8B D9"
        };
        static constexpr Func kSetMotionType = {
            "RigidBody::SetMotionType", 0, 0xB15A0,
            "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF"
        };
        static constexpr Func kSetVelocity = {
            "RigidBody::SetVelocity", 0, 0xB28F0,
            "40 53 48 83 EC 30 48 8B 99 A8 00 00 00 48 85 DB"
        };
        static constexpr Func kSetAngularVelocity = {
            "RigidBody::SetAngularVelocity", 0, 0xB0670,
            "40 53 48 83 EC 30 48 8B 99 A8 00 00 00 48 85 DB"
        };
        static constexpr Func kCreateEffect = {
            "FXManager::CreateEffect", 0, 0x1CA2B0,
            "48 8B C4 48 81 EC E8 00 00 00 F3 0F 10 15"
        };
        static constexpr Func kInitRay = {
            "RayCastData::Init", 0, 0xAC160,
            "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A"
        };
        static constexpr Func kCastRay = {
            "BasePhysicsSystem::CastRay", 0, 0xA1B00,
            "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18"
        };

        // Engine globals
        static constexpr uint32_t kSimObjectManager = 0x235C3A0;
        static constexpr uint32_t kFXManager        = 0x2366990;
        static constexpr uint32_t kPhysicsSystem    = 0x216B2C8;
        static constexpr uint32_t kRigidBodyTypeUid = 0x208165C;

        // Stock blood effect UIDs
        static constexpr uint32_t kFxBloodSpray = 0xA2730C44u; // short directional blood spray
        static constexpr uint32_t kFxBloodPool  = 0xF982CB05u; // HK_BloodPool_01_Effect

        // Shared contract: 18 gib PropertySet names
        enum GibId : int
        {
            GIB_HEAD1 = 0, GIB_HEAD2, GIB_HEAD3, GIB_BRAIN, GIB_EYE,
            GIB_ARM_UP, GIB_ARM_LO, GIB_HAND,
            GIB_LEG_UP, GIB_LEG_LO, GIB_FOOT,
            GIB_HEART, GIB_LIVER, GIB_LUNG, GIB_GUT,
            GIB_MEAT1, GIB_MEAT2, GIB_MEAT3,
            GIB_COUNT
        };

        static constexpr const char* kGibSetNames[GIB_COUNT] = {
            "object-physical-prop-StreamedObject-SDMOD_GoreHead1",
            "object-physical-prop-StreamedObject-SDMOD_GoreHead2",
            "object-physical-prop-StreamedObject-SDMOD_GoreHead3",
            "object-physical-prop-StreamedObject-SDMOD_GoreBrain",
            "object-physical-prop-StreamedObject-SDMOD_GoreEye",
            "object-physical-prop-StreamedObject-SDMOD_GoreArmUp",
            "object-physical-prop-StreamedObject-SDMOD_GoreArmLo",
            "object-physical-prop-StreamedObject-SDMOD_GoreHand",
            "object-physical-prop-StreamedObject-SDMOD_GoreLegUp",
            "object-physical-prop-StreamedObject-SDMOD_GoreLegLo",
            "object-physical-prop-StreamedObject-SDMOD_GoreFoot",
            "object-physical-prop-StreamedObject-SDMOD_GoreHeart",
            "object-physical-prop-StreamedObject-SDMOD_GoreLiver",
            "object-physical-prop-StreamedObject-SDMOD_GoreLung",
            "object-physical-prop-StreamedObject-SDMOD_GoreGut",
            "object-physical-prop-StreamedObject-SDMOD_GoreMeat1",
            "object-physical-prop-StreamedObject-SDMOD_GoreMeat2",
            "object-physical-prop-StreamedObject-SDMOD_GoreMeat3",
        };

        // ---- Config ([gore] in sdmod\mods\gore\mod.ini) ----
        struct GoreConfig
        {
            bool enabled            = false;
            int bulletThreshold     = 20;
            int meleeThreshold      = 20;
            int explosionThreshold  = 15;
            bool alwaysHeadshotKill = true;
            bool fullGibExplosion   = true;
            bool bloodSpurts        = true;
            bool bloodPools         = true;
            int maxGibs             = 24;
            int gibLifetimeSec      = 15;
            bool protectPlayer      = true;
            bool sound              = true;
            bool debugLog           = true;
        };
        static GoreConfig gCfg;
        static bool gGoreModLoaded = false;
        static bool gGoreHooksActive = false;
        static char gGoreIniPath[MAX_PATH]{};

        static void SaveGoreConfig()
        {
            if (!gGoreIniPath[0]) return;
            auto wr = [](const char* key, int val) {
                char buf[32];
                sprintf_s(buf, "%d", val);
                WritePrivateProfileStringA("gore", key, buf, gGoreIniPath);
            };
            wr("enabled",              gCfg.enabled ? 1 : 0);
            wr("bullet_threshold",     gCfg.bulletThreshold);
            wr("melee_threshold",      gCfg.meleeThreshold);
            wr("explosion_threshold",  gCfg.explosionThreshold);
            wr("always_headshot_kill", gCfg.alwaysHeadshotKill ? 1 : 0);
            wr("full_gib_explosion",   gCfg.fullGibExplosion ? 1 : 0);
            wr("blood_spurts",         gCfg.bloodSpurts ? 1 : 0);
            wr("blood_pools",          gCfg.bloodPools ? 1 : 0);
            wr("max_gibs",             gCfg.maxGibs);
            wr("gib_lifetime_sec",     gCfg.gibLifetimeSec);
            wr("protect_player",       gCfg.protectPlayer ? 1 : 0);
            wr("sound",                gCfg.sound ? 1 : 0);
            wr("debug_log",            gCfg.debugLog ? 1 : 0);
        }

        static void ResetGoreDefaults()
        {
            gCfg.enabled            = true;
            gCfg.bulletThreshold    = 20;
            gCfg.meleeThreshold     = 20;
            gCfg.explosionThreshold = 15;
            gCfg.alwaysHeadshotKill = true;
            gCfg.fullGibExplosion   = true;
            gCfg.bloodSpurts        = true;
            gCfg.bloodPools         = true;
            gCfg.maxGibs            = 24;
            gCfg.gibLifetimeSec     = 15;
            gCfg.protectPlayer      = true;
            gCfg.sound              = true;
            gCfg.debugLog           = true;
            SaveGoreConfig();
        }

        static int ClosestIndex(const int* values, int count, int cur)
        {
            int bestIdx = 0;
            int bestDiff = std::abs(values[0] - cur);
            for (int i = 1; i < count; ++i) {
                const int d = std::abs(values[i] - cur);
                if (d < bestDiff) {
                    bestDiff = d;
                    bestIdx = i;
                }
            }
            return bestIdx;
        }

        static void RegisterGoreModSettings()
        {
            static constexpr int kThresholds[] = { 1, 5, 10, 15, 20, 25, 30, 40, 50, 60, 75, 100 };
            static constexpr int kMaxGibs[]    = { 4, 8, 12, 16, 20, 24, 32, 40, 48, 64 };
            static constexpr int kLifetimes[]  = { 5, 10, 15, 20, 30, 45, 60, 90, 120 };

            ModSettingsProvider prov;
            prov.modId       = "gore";
            prov.displayName = "Dismemberment & Gore";
            prov.pageTitle   = "GORE SETTINGS";
            prov.summary     = "Configure dismemberment thresholds, blood spurts, blood pools, gib limits, and gore sound effects.";
            prov.isEnabled   = []() { return gCfg.enabled; };
            prov.onResetDefaults = []() {
                ResetGoreDefaults();
                SaveGoreConfig();
            };
            prov.buildItems = [](std::vector<ModSettingItem>& out) {
                auto addToggle = [&](const char* label, const char* desc, bool* field) {
                    ModSettingItem it;
                    it.label       = label;
                    it.description = desc;
                    it.kind        = ModSettingKind::Toggle;
                    it.offLabel    = "OFF";
                    it.onLabel     = "ON";
                    it.getBool     = [field]() { return *field; };
                    it.setBool     = [field](bool v) { *field = v; SaveGoreConfig(); };
                    out.push_back(std::move(it));
                };
                auto addSpinner = [&](const char* label, const char* desc, int* field,
                    const int* vals, int count, const char* suffix) {
                    ModSettingItem it;
                    it.label       = label;
                    it.description = desc;
                    it.kind        = ModSettingKind::Spinner;
                    it.options.reserve(count);
                    for (int i = 0; i < count; ++i) {
                        char buf[24];
                        sprintf_s(buf, "%d%s", vals[i], suffix);
                        it.options.emplace_back(buf);
                    }
                    it.getIndex = [field, vals, count]() {
                        return ClosestIndex(vals, count, *field);
                    };
                    it.setIndex = [field, vals, count](int idx) {
                        if (idx >= 0 && idx < count) {
                            *field = vals[idx];
                            SaveGoreConfig();
                        }
                    };
                    out.push_back(std::move(it));
                };

                addToggle("Gore & Dismemberment",
                    "Master switch for limb dismemberment, flying gibs, blood spurts, and blood pools.",
                    &gCfg.enabled);
                addSpinner("Bullet Sever Threshold",
                    "Minimum firearm hit damage required to sever a limb or head.",
                    &gCfg.bulletThreshold, kThresholds, static_cast<int>(_countof(kThresholds)), "");
                addSpinner("Melee Sever Threshold",
                    "Minimum melee or blade hit damage required to sever a limb.",
                    &gCfg.meleeThreshold, kThresholds, static_cast<int>(_countof(kThresholds)), "");
                addSpinner("Explosion Threshold",
                    "Minimum explosive damage required to dismember or gib nearby targets.",
                    &gCfg.explosionThreshold, kThresholds, static_cast<int>(_countof(kThresholds)), "");
                addToggle("Always Headshot Kill",
                    "Guarantee head destruction when an NPC is killed by a headshot.",
                    &gCfg.alwaysHeadshotKill);
                addToggle("Full Gib on Explosion",
                    "Sever all limbs and burst full gib clusters on lethal explosions.",
                    &gCfg.fullGibExplosion);
                addToggle("Blood Spurts",
                    "Emit live arterial blood sprays from freshly severed limb stumps.",
                    &gCfg.bloodSpurts);
                addToggle("Blood Pools",
                    "Project expanding blood pools onto the ground beneath severed bodies.",
                    &gCfg.bloodPools);
                addSpinner("Max Active Gibs",
                    "Maximum number of physical gib props active in the world at once.",
                    &gCfg.maxGibs, kMaxGibs, static_cast<int>(_countof(kMaxGibs)), "");
                addSpinner("Gib Lifetime",
                    "Seconds before spawned gibs are automatically cleaned up.",
                    &gCfg.gibLifetimeSec, kLifetimes, static_cast<int>(_countof(kLifetimes)), "s");
                addToggle("Protect Player",
                    "Prevent Wei Shen from ever being dismembered.",
                    &gCfg.protectPlayer);
                addToggle("Gore Sound Effects",
                    "Play custom Wwise dismemberment and gore impact sounds.",
                    &gCfg.sound);
                addToggle("Debug Logging",
                    "Write detailed gore and dismemberment diagnostic events to sdmod.log.",
                    &gCfg.debugLog);
            };

            RegisterModSettingsProvider(std::move(prov));
        }

        // ---- Typedefs & function pointers ----
        using CDCDrawSkinned_t = void(__fastcall*)(void*, void*, void*, void*, void*, uint32_t);
        using CDCDrawRigid_t   = void(__fastcall*)(void*, void*, void*, void*, void*);
        using SkinningDraw_t   = void(__fastcall*)(void*, uint8_t*);
        using BulletApplyDmg_t = bool(__fastcall*)(void*, void*, const uint8_t*, void*, void*);
        using HealthApplyDmg_t = bool(__fastcall*)(void*, int, void*, const uint8_t*, bool);
        using HealthOnDeath_t  = void(__fastcall*)(void*, const uint8_t*);
        using HitReactHandle_t = void(__fastcall*)(void*, const uint8_t*);

        using GetAnimComp_t    = void*(__fastcall*)(void*);
        using GetBoneIndex_t   = int(__fastcall*)(void*, uint32_t);
        using BoneWorld_t      = void(__fastcall*)(void*, int, float*);
        using FindPropSet_t    = void*(__fastcall*)(const qSymbol&);
        using GetOrm_t         = void*(__fastcall*)();
        using PreloadCrit_t    = void(__fastcall*)(void*, void*);
        using SpawnObject_t    = void*(__fastcall*)(const qSymbol&, void*, const qMatrix44&, int, void*, void*);
        using GetComp_t        = uint8_t*(__fastcall*)(void*, uint32_t);
        using GetCompNext_t    = uint8_t*(__fastcall*)(void*, uint32_t, uint32_t, void*);
        using FindSimObject_t  = void*(__fastcall*)(void*, uint32_t);
        using QueueDelete_t    = void(__fastcall*)(void*);
        using Inflate_t        = void(__fastcall*)(void*, bool);
        using SetMotion_t      = void(__fastcall*)(void*, uint32_t);
        using SetVec3_t        = void(__fastcall*)(void*, const float*);
        using CreateEffect_t   = uint32_t(__fastcall*)(void*, uint32_t, const float*, const float*, uint32_t, void*);
        using InitRay_t        = void(__fastcall*)(void*, const float*, const float*, int);
        using CastRay_t        = bool(__fastcall*)(void*, void*);

        static CDCDrawSkinned_t gCDCDrawSkinned;
        static CDCDrawRigid_t   gCDCDrawRigid;
        static SkinningDraw_t   gSkinningDraw;
        static BulletApplyDmg_t gBulletApplyDmg;
        static HealthApplyDmg_t gHealthApplyDmg;
        static HealthOnDeath_t  gHealthOnDeath;
        static HitReactHandle_t gHitReactHandle;

        static GetAnimComp_t    gGetAnimComp;
        static GetBoneIndex_t   gGetBoneIndex;
        static BoneWorld_t      gBoneWorld;
        static FindPropSet_t    gFindPropSet;
        static GetOrm_t         gGetOrm;
        static PreloadCrit_t    gPreloadCrit;
        static SpawnObject_t    gSpawnObject;
        static GetComp_t        gGetComp;
        static GetCompNext_t    gGetCompNext;
        static FindSimObject_t  gFindSimObject;
        static QueueDelete_t    gQueueDelete;
        static Inflate_t        gInflate;
        static SetMotion_t      gSetMotion;
        static SetVec3_t        gSetVelocity;
        static SetVec3_t        gSetAngularVelocity;
        static CreateEffect_t   gCreateEffect;
        static InitRay_t        gInitRay;
        static CastRay_t        gCastRay;

        // ---- Helpers ----
        template <class T>
        static T Rd(const void* base, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + off);
        }

        static uint32_t Hash32Upper(const char* s)
        {
            char buf[96];
            size_t i = 0;
            for (; s && s[i] && i + 1 < sizeof(buf); ++i) {
                unsigned char c = static_cast<unsigned char>(s[i]);
                buf[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : static_cast<char>(c);
            }
            buf[i] = '\0';
            return Hash32(buf);
        }

        static uint64_t gRngState = 0x5A17C3E91234567Full;
        static uint32_t NextRand()
        {
            uint64_t x = gRngState;
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            gRngState = x;
            return static_cast<uint32_t>((x * 0x2545F4914F6CDD1Dull) >> 32);
        }
        static float RandRange(float lo, float hi)
        {
            return lo + (static_cast<float>(NextRand() & 0xFFFFu) / 65535.f) * (hi - lo);
        }

        static bool VecNonZero(const float v[3])
        {
            return (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) > 1e-6f;
        }

        static void Normalize3(const float in[3], float out[3], float fx = 0.f, float fy = 0.f, float fz = 1.f)
        {
            const float lenSq = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
            if (lenSq > 1e-8f) {
                const float inv = 1.f / sqrtf(lenSq);
                out[0] = in[0] * inv;
                out[1] = in[1] * inv;
                out[2] = in[2] * inv;
            } else {
                out[0] = fx;
                out[1] = fy;
                out[2] = fz;
            }
        }

        static float DistSq3(const float a[3], const float b[3])
        {
            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            return dx * dx + dy * dy + dz * dz;
        }

        static void* LocalPlayer()
        {
            return *reinterpret_cast<void**>(Base() + kLocalPlayer);
        }

        static bool IsCharacterSimObject(void* so)
        {
            if (!so) return false;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            return (flags & 0x4000u) != 0 && (flags & 0x0002u) == 0;
        }

        static bool IsProtectedTarget(void* so)
        {
            return !so || (gCfg.protectPlayer && so == LocalPlayer());
        }

        static uint32_t SimUidOf(void* so)
        {
            return so ? Rd<uint32_t>(so, 0x48) : 0u;
        }

        static bool IsLivingCharacter(void* so)
        {
            if (!so) return false;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 6) return false;
            uint8_t* health = Rd<uint8_t*>(tbl, 0x60);
            if (!health) return false;
            return (Rd<uint32_t>(health, 0x18) & 0xFE000000u) == 0xAA000000u && Rd<float>(health, 0x54) > 0.f;
        }

        static bool WorldPosOf(void* so, float out[3])
        {
            if (!so) return false;
            uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
            if (!tn) return false;
            const float* m = reinterpret_cast<const float*>(tn + kTransformWorld);
            out[0] = m[12]; out[1] = m[13]; out[2] = m[14];
            return true;
        }

        static void* FindSimObjectByUid(uint32_t uid)
        {
            if (!uid || !gFindSimObject) return nullptr;
            return gFindSimObject(reinterpret_cast<void*>(Base() + kSimObjectManager), uid);
        }

        static void* CreatureOf(void* so)
        {
            if (!so || !gGetAnimComp) return nullptr;
            void* anim = gGetAnimComp(so);
            if (!anim) return nullptr;
            return Rd<void*>(anim, 0x98);
        }

        static bool GetBoneWorldPos(void* creature, int boneIdx, float posOut[3], float axisOut[3] = nullptr)
        {
            if (!creature || boneIdx < 0 || !gBoneWorld || !Rd<void*>(creature, 0x1E8)) return false;
            alignas(16) float mat[16]{};
            // Creature::GetBoneWorld (0x3A94E0) is literally: add rcx, 0xF0; jmp 0x1BBCE0.
            // Calling SkeletalPose::GetBoneWorld directly avoids vehweapon.cc's hook on 0x3A94E0.
            gBoneWorld(static_cast<uint8_t*>(creature) + 0xF0, boneIdx, mat);
            posOut[0] = mat[12];
            posOut[1] = mat[13];
            posOut[2] = mat[14];
            if (axisOut) {
                axisOut[0] = mat[0];
                axisOut[1] = mat[1];
                axisOut[2] = mat[2];
            }
            return true;
        }

        // ---- Dismemberment state & rendering ----
        static constexpr uint32_t kMaxBones = 192;

        enum LimbRegion : uint32_t
        {
            LIMB_NONE   = 0,
            LIMB_HEAD   = 1u << 0,
            LIMB_LARM_U = 1u << 1,
            LIMB_LARM_L = 1u << 2,
            LIMB_RARM_U = 1u << 3,
            LIMB_RARM_L = 1u << 4,
            LIMB_LLEG_U = 1u << 5,
            LIMB_LLEG_L = 1u << 6,
            LIMB_RLEG_U = 1u << 7,
            LIMB_RLEG_L = 1u << 8,
        };

        struct BoneMask
        {
            uint64_t lo = 0; // bones 0..63
            uint64_t hi = 0; // bones 64..127
            uint64_t ex = 0; // bones 128..191
            uint8_t stumpBone[kMaxBones]{};

            bool Any() const { return (lo | hi | ex) != 0; }

            bool Test(uint32_t b) const
            {
                if (b < 64)  return (lo & (1ull << b)) != 0;
                if (b < 128) return (hi & (1ull << (b - 64))) != 0;
                if (b < kMaxBones) return (ex & (1ull << (b - 128))) != 0;
                return false;
            }

            void Set(uint32_t b, uint8_t stump)
            {
                if (b < 64) lo |= (1ull << b);
                else if (b < 128) hi |= (1ull << (b - 64));
                else if (b < kMaxBones) ex |= (1ull << (b - 128));
                else return;
                stumpBone[b] = stump;
            }
        };

        struct DismemberState
        {
            BoneMask mask{};
            uint32_t severedRegions = 0;
            bool poolScheduled      = false;
            ULONGLONG createdMs     = 0;
            ULONGLONG missingSince  = 0;
            ULONGLONG lastCorpseHit = 0;
        };

        static SRWLOCK gDismemberLock = SRWLOCK_INIT;
        static std::unordered_map<uint32_t, DismemberState> gDismemberMap;
        static std::atomic<size_t> gDismemberCount{0};

        // 64-slot static ring buffer for bone_inverse_array passed to async skinning worker tasks
        static alignas(16) qMatrix44 gInvRing[64][kMaxBones];
        static std::atomic<uint32_t> gInvRingCursor{0};

        static thread_local uint32_t tDrawSimUid = 0;

        struct DrawUidGuard
        {
            uint32_t prev;
            explicit DrawUidGuard(uint32_t uid) : prev(tDrawSimUid) { tDrawSimUid = uid; }
            ~DrawUidGuard() { tDrawSimUid = prev; }
        };

        static void __fastcall HookCDCDrawSkinned(void* self, void* view, void* binding,
            void* rootMat, void* pose, uint32_t instanceUid)
        {
            if (!gCfg.enabled || gDismemberCount.load(std::memory_order_relaxed) == 0 || !self) {
                gCDCDrawSkinned(self, view, binding, rootMat, pose, instanceUid);
                return;
            }
            void* so = Rd<void*>(self, 0x28);
            const uint32_t uid = SimUidOf(so);
            DrawUidGuard guard(uid);
            gCDCDrawSkinned(self, view, binding, rootMat, pose, instanceUid);
        }

        static void __fastcall HookSkinningDraw(void* skinning, uint8_t* params)
        {
            const uint32_t uid = tDrawSimUid;
            if (!gCfg.enabled || !uid || !params || gDismemberCount.load(std::memory_order_relaxed) == 0) {
                gSkinningDraw(skinning, params);
                return;
            }

            BoneMask mask;
            bool found = false;
            AcquireSRWLockShared(&gDismemberLock);
            auto it = gDismemberMap.find(uid);
            if (it != gDismemberMap.end() && it->second.mask.Any()) {
                mask = it->second.mask;
                found = true;
            }
            ReleaseSRWLockShared(&gDismemberLock);

            if (!found) {
                gSkinningDraw(skinning, params);
                return;
            }

            qMatrix44* origInv    = *reinterpret_cast<qMatrix44**>(params + 0x20);
            uint8_t* origXform    = *reinterpret_cast<uint8_t**>(params + 0x30);
            const uint32_t xCount = *reinterpret_cast<uint32_t*>(params + 0x3C);
            const uint8_t origCache = params[0xA1];

            if (!origInv || !origXform || xCount == 0 || xCount > kMaxBones) {
                gSkinningDraw(skinning, params);
                return;
            }

            const uint32_t slot = gInvRingCursor.fetch_add(1, std::memory_order_relaxed) & 63u;
            qMatrix44* invSlot = gInvRing[slot];
            alignas(16) uint8_t xformCopy[kMaxBones * 48];

            memcpy(invSlot, origInv, static_cast<size_t>(xCount) * sizeof(qMatrix44));
            memcpy(xformCopy, origXform, static_cast<size_t>(xCount) * 48u);

            for (uint32_t b = 0; b < xCount; ++b) {
                if (!mask.Test(b)) continue;
                const uint8_t stump = mask.stumpBone[b];
                if (stump < xCount) {
                    // Copy hkQsTransformf::m_translation (float[4] at +0x00) from unsevered stump
                    memcpy(xformCopy + static_cast<size_t>(b) * 48u,
                           origXform + static_cast<size_t>(stump) * 48u, 16u);
                }
                qMatrix44& m = invSlot[b];
                m.m[0][0] = 1e-4f; m.m[0][1] = 0.f;   m.m[0][2] = 0.f;   m.m[0][3] = 0.f;
                m.m[1][0] = 0.f;   m.m[1][1] = 1e-4f; m.m[1][2] = 0.f;   m.m[1][3] = 0.f;
                m.m[2][0] = 0.f;   m.m[2][1] = 0.f;   m.m[2][2] = 1e-4f; m.m[2][3] = 0.f;
                m.m[3][0] = 0.f;   m.m[3][1] = 0.f;   m.m[3][2] = 0.f;   m.m[3][3] = 1.f;
            }

            *reinterpret_cast<qMatrix44**>(params + 0x20) = invSlot;
            *reinterpret_cast<uint8_t**>(params + 0x30)   = xformCopy;
            params[0xA1] = 0; // mUsePersistentCache = false

            gSkinningDraw(skinning, params);

            *reinterpret_cast<qMatrix44**>(params + 0x20) = origInv;
            *reinterpret_cast<uint8_t**>(params + 0x30)   = origXform;
            params[0xA1] = origCache;
        }

        static void __fastcall HookCDCDrawRigid(void* self, void* view, void* binding,
            void* rootMat, void* pose)
        {
            if (gCfg.enabled && gDismemberCount.load(std::memory_order_relaxed) != 0 && self && binding) {
                void* so = Rd<void*>(self, 0x28);
                const uint32_t uid = SimUidOf(so);
                const uint16_t boneIdx = Rd<uint16_t>(binding, 0x70);
                if (uid && boneIdx < kMaxBones) {
                    bool hide = false;
                    AcquireSRWLockShared(&gDismemberLock);
                    auto it = gDismemberMap.find(uid);
                    if (it != gDismemberMap.end() && it->second.mask.Test(boneIdx)) hide = true;
                    ReleaseSRWLockShared(&gDismemberLock);
                    if (hide) return;
                }
            }
            gCDCDrawRigid(self, view, binding, rootMat, pose);
        }

        // ---- Deferred main-thread action queues (strictly drained in GoreFrame) ----
        struct PendingGib
        {
            GibId gib;
            float pos[3];
            float vel[3];
            float angVel[3];
        };

        struct PendingFx
        {
            uint32_t fxUid;
            float pos[3];
            float dir[3];
        };

        struct PendingSound
        {
            uint32_t simUid;
            const char* eventName;
        };

        struct StumpSpurt
        {
            uint32_t simUid;
            int stumpBone;
            ULONGLONG expiresAt;
            ULONGLONG nextPulseAt;
        };

        struct PendingPool
        {
            uint32_t simUid;
            float fallbackPos[3];
            ULONGLONG spawnAt;
        };

        struct ActiveGib
        {
            uint32_t uid;
            ULONGLONG spawnedAt;
        };

        struct PendingGibPhysics
        {
            uint32_t uid;
            float vel[3];
            float angVel[3];
            int frames;
        };

        static SRWLOCK gQueueLock = SRWLOCK_INIT;
        static std::vector<PendingGib>   gPendingGibs;
        static std::vector<PendingFx>    gPendingFx;
        static std::vector<PendingSound> gPendingSounds;
        static std::vector<StumpSpurt>   gPendingSpurts;
        static std::vector<PendingPool>  gPendingPools;

        // Main-thread only state (touched exclusively inside GoreFrame)
        static bool gGibsPreloaded = false;
        static void* gGibPropSets[GIB_COUNT]{};
        static uint32_t gGibSpawnSeq = 1;
        static std::deque<ActiveGib> gActiveGibs;
        static std::vector<PendingGibPhysics> gPendingGibPhysics;
        static std::vector<StumpSpurt> gActiveSpurts;
        static std::vector<PendingPool> gActivePools;

        // ---- Last-hit tracking per victim SimObject UID ----
        struct LastHit
        {
            float pos[3]{};
            float normal[3]{};
            int damage       = 0;
            bool hasPos      = false;
            bool isExplosion = false;
            bool isMelee     = false;
            bool isBullet    = false;
            ULONGLONG tickMs = 0;
        };

        static SRWLOCK gHitLock = SRWLOCK_INIT;
        static std::unordered_map<uint32_t, LastHit> gLastHitMap;

        static void RecordLastHit(uint32_t uid, const LastHit& h)
        {
            if (!uid) return;
            AcquireSRWLockExclusive(&gHitLock);
            gLastHitMap[uid] = h;
            ReleaseSRWLockExclusive(&gHitLock);
        }

        static bool FetchRecentHit(uint32_t uid, ULONGLONG maxAgeMs, LastHit& out)
        {
            if (!uid) return false;
            const ULONGLONG now = GetTickCount64();
            bool ok = false;
            AcquireSRWLockShared(&gHitLock);
            auto it = gLastHitMap.find(uid);
            if (it != gLastHitMap.end() && now - it->second.tickMs <= maxAgeMs) {
                out = it->second;
                ok = true;
            }
            ReleaseSRWLockShared(&gHitLock);
            return ok;
        }

        // ---- Queue push helpers (thread-safe) ----
        static void EnqueueFx(uint32_t fxUid, const float pos[3], const float dir[3])
        {
            PendingFx fx;
            fx.fxUid = fxUid;
            memcpy(fx.pos, pos, sizeof(fx.pos));
            Normalize3(dir, fx.dir, 0.f, 0.f, 1.f);
            AcquireSRWLockExclusive(&gQueueLock);
            if (gPendingFx.size() < 96) gPendingFx.push_back(fx);
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        static void EnqueueSound(uint32_t simUid, const char* eventName)
        {
            if (!gCfg.sound || !eventName) return;
            AcquireSRWLockExclusive(&gQueueLock);
            if (gPendingSounds.size() < 32) gPendingSounds.push_back({ simUid, eventName });
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        static void EnqueueGib(GibId gib, const float pos[3], const float baseDir[3], float speedMin, float speedMax)
        {
            PendingGib g{};
            g.gib = gib;
            g.pos[0] = pos[0] + RandRange(-0.07f, 0.07f);
            g.pos[1] = pos[1] + RandRange(-0.07f, 0.07f);
            g.pos[2] = pos[2] + RandRange(-0.03f, 0.08f);
            float dir[3];
            Normalize3(baseDir, dir, RandRange(-1.f, 1.f), RandRange(-1.f, 1.f), 0.7f);
            const float spd = RandRange(speedMin, speedMax);
            g.vel[0] = dir[0] * spd + RandRange(-1.6f, 1.6f);
            g.vel[1] = dir[1] * spd + RandRange(-1.6f, 1.6f);
            g.vel[2] = dir[2] * spd + RandRange(1.4f, 3.8f);
            g.angVel[0] = RandRange(-10.f, 10.f);
            g.angVel[1] = RandRange(-10.f, 10.f);
            g.angVel[2] = RandRange(-10.f, 10.f);
            AcquireSRWLockExclusive(&gQueueLock);
            if (gPendingGibs.size() < 64) gPendingGibs.push_back(g);
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        static void EnqueueSpurt(uint32_t simUid, int stumpBone)
        {
            if (!gCfg.bloodSpurts || !simUid || stumpBone < 0) return;
            const ULONGLONG now = GetTickCount64();
            AcquireSRWLockExclusive(&gQueueLock);
            if (gPendingSpurts.size() < 32) {
                gPendingSpurts.push_back({ simUid, stumpBone, now + 2800ull, now });
            }
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        static void ScheduleBloodPool(uint32_t simUid, const float fallbackPos[3])
        {
            if (!gCfg.bloodPools || !simUid) return;
            bool shouldSchedule = false;
            AcquireSRWLockExclusive(&gDismemberLock);
            auto& st = gDismemberMap[simUid];
            if (!st.createdMs) st.createdMs = GetTickCount64();
            if (!st.poolScheduled) {
                st.poolScheduled = true;
                shouldSchedule = true;
            }
            gDismemberCount.store(gDismemberMap.size(), std::memory_order_relaxed);
            ReleaseSRWLockExclusive(&gDismemberLock);

            if (!shouldSchedule) return;
            PendingPool p{};
            p.simUid = simUid;
            memcpy(p.fallbackPos, fallbackPos, sizeof(p.fallbackPos));
            p.spawnAt = GetTickCount64() + 1200ull;
            AcquireSRWLockExclusive(&gQueueLock);
            if (gPendingPools.size() < 32) gPendingPools.push_back(p);
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        // ---- Skeleton subtree resolution & limb severing ----
        static uint32_t gHashHead, gHashNeck, gHashPelvis, gHashSpine, gHashSpine1, gHashSpine2;
        static uint32_t gHashLClav, gHashLUArm, gHashLFarm, gHashLHand, gHashLUpTwist, gHashLForeTwist;
        static uint32_t gHashRClav, gHashRUArm, gHashRFarm, gHashRHand, gHashRUpTwist, gHashRForeTwist;
        static uint32_t gHashLThigh, gHashLCalf, gHashLFoot;
        static uint32_t gHashRThigh, gHashRCalf, gHashRFoot;

        static void InitBoneHashes()
        {
            gHashHead       = Hash32Upper("BIP01 HEAD");
            gHashNeck       = Hash32Upper("BIP01 NECK");
            gHashPelvis     = Hash32Upper("BIP01 PELVIS");
            gHashSpine      = Hash32Upper("BIP01 SPINE");
            gHashSpine1     = Hash32Upper("BIP01 SPINE1");
            gHashSpine2     = Hash32Upper("BIP01 SPINE2");

            gHashLClav      = Hash32Upper("BIP01 L CLAVICLE");
            gHashLUArm      = Hash32Upper("BIP01 L UPPERARM");
            gHashLFarm      = Hash32Upper("BIP01 L FOREARM");
            gHashLHand      = Hash32Upper("BIP01 L HAND");
            gHashLUpTwist   = Hash32Upper("BIP01 LUPARMTWIST");
            gHashLForeTwist = Hash32Upper("BIP01 L FORETWIST");

            gHashRClav      = Hash32Upper("BIP01 R CLAVICLE");
            gHashRUArm      = Hash32Upper("BIP01 R UPPERARM");
            gHashRFarm      = Hash32Upper("BIP01 R FOREARM");
            gHashRHand      = Hash32Upper("BIP01 R HAND");
            gHashRUpTwist   = Hash32Upper("BIP01 RUPARMTWIST");
            gHashRForeTwist = Hash32Upper("BIP01 R FORETWIST");

            gHashLThigh     = Hash32Upper("BIP01 L THIGH");
            gHashLCalf      = Hash32Upper("BIP01 L CALF");
            gHashLFoot      = Hash32Upper("BIP01 L FOOT");

            gHashRThigh     = Hash32Upper("BIP01 R THIGH");
            gHashRCalf      = Hash32Upper("BIP01 R CALF");
            gHashRFoot      = Hash32Upper("BIP01 R FOOT");
        }

        static int BoneIdx(void* skel, uint32_t hash)
        {
            return (skel && gGetBoneIndex) ? gGetBoneIndex(skel, hash) : -1;
        }

        static bool MarkSubtree(void* skel, int rootIdx, int stumpIdx,
            const int* extraRoots, int extraCount, BoneMask& mask)
        {
            if (!skel || rootIdx < 0 || stumpIdx < 0 || stumpIdx >= static_cast<int>(kMaxBones))
                return false;
            uint8_t* hkaSkel = Rd<uint8_t*>(skel, 0x08);
            if (!hkaSkel) return false;
            const int16_t* parents = Rd<const int16_t*>(hkaSkel, 0x18);
            const int32_t count    = Rd<int32_t>(hkaSkel, 0x20);
            if (!parents || count <= 0) return false;

            const int limit = (std::min)(count, static_cast<int>(kMaxBones));
            bool markedAny = false;
            for (int b = 0; b < limit; ++b) {
                int cur = b;
                for (int depth = 0; cur >= 0 && cur < count && depth < count; ++depth) {
                    bool match = (cur == rootIdx);
                    if (!match) {
                        for (int e = 0; e < extraCount; ++e) {
                            if (extraRoots[e] >= 0 && cur == extraRoots[e]) {
                                match = true;
                                break;
                            }
                        }
                    }
                    if (match) {
                        mask.Set(static_cast<uint32_t>(b), static_cast<uint8_t>(stumpIdx));
                        markedAny = true;
                        break;
                    }
                    cur = parents[cur];
                }
            }
            return markedAny;
        }

        static LimbRegion ClassifyHitLimb(void* actor, const float hitPos[3], int effectBone)
        {
            void* creature = CreatureOf(actor);
            void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
            if (!creature || !skel) return LIMB_NONE;

            struct Candidate { uint32_t hash; LimbRegion region; float bias; };
            const Candidate kCandidates[] = {
                { gHashHead,   LIMB_HEAD,   -0.06f }, // slight headshot preference when hitting cranium
                { gHashLUArm,  LIMB_LARM_U,  0.00f },
                { gHashLFarm,  LIMB_LARM_L, -0.02f },
                { gHashLHand,  LIMB_LARM_L, -0.02f },
                { gHashRUArm,  LIMB_RARM_U,  0.00f },
                { gHashRFarm,  LIMB_RARM_L, -0.02f },
                { gHashRHand,  LIMB_RARM_L, -0.02f },
                { gHashLThigh, LIMB_LLEG_U,  0.00f },
                { gHashLCalf,  LIMB_LLEG_L, -0.02f },
                { gHashLFoot,  LIMB_LLEG_L, -0.02f },
                { gHashRThigh, LIMB_RLEG_U,  0.00f },
                { gHashRCalf,  LIMB_RLEG_L, -0.02f },
                { gHashRFoot,  LIMB_RLEG_L, -0.02f },
                { gHashSpine2, LIMB_NONE,    0.04f },
                { gHashSpine1, LIMB_NONE,    0.04f },
                { gHashSpine,  LIMB_NONE,    0.04f },
                { gHashPelvis, LIMB_NONE,    0.04f },
            };

            float queryPos[3]{};
            bool haveQuery = hitPos && VecNonZero(hitPos);
            if (haveQuery) {
                memcpy(queryPos, hitPos, sizeof(queryPos));
            } else if (effectBone >= 0) {
                haveQuery = GetBoneWorldPos(creature, effectBone, queryPos);
            }
            if (!haveQuery) return LIMB_NONE;

            // Check direct head proximity first (cranium is slightly above BIP01 HEAD pivot)
            const int headIdx = BoneIdx(skel, gHashHead);
            if (headIdx >= 0) {
                float headPos[3]{};
                if (GetBoneWorldPos(creature, headIdx, headPos)) {
                    headPos[2] += 0.06f;
                    if (DistSq3(queryPos, headPos) <= 0.22f * 0.22f) return LIMB_HEAD;
                }
            }

            float bestScore = 0.55f; // max 0.55 m away from any bone
            LimbRegion best = LIMB_NONE;
            for (const auto& c : kCandidates) {
                const int idx = BoneIdx(skel, c.hash);
                if (idx < 0) continue;
                float bpos[3]{};
                if (!GetBoneWorldPos(creature, idx, bpos)) continue;
                const float d = sqrtf(DistSq3(queryPos, bpos)) + c.bias;
                if (d < bestScore) {
                    bestScore = d;
                    best = c.region;
                }
            }
            return best;
        }

        static const char* RegionName(LimbRegion r)
        {
            switch (r) {
            case LIMB_HEAD:   return "HEAD";
            case LIMB_LARM_U: return "L_UPPERARM";
            case LIMB_LARM_L: return "L_FOREARM";
            case LIMB_RARM_U: return "R_UPPERARM";
            case LIMB_RARM_L: return "R_FOREARM";
            case LIMB_LLEG_U: return "L_THIGH";
            case LIMB_LLEG_L: return "L_CALF";
            case LIMB_RLEG_U: return "R_THIGH";
            case LIMB_RLEG_L: return "R_CALF";
            default:          return "NONE";
            }
        }

        static bool SeverLimb(void* actor, LimbRegion region, const float impulseDir[3],
            bool isExplosion, bool emitSound)
        {
            if (region == LIMB_NONE || !IsCharacterSimObject(actor) || IsProtectedTarget(actor))
                return false;

            const uint32_t uid = SimUidOf(actor);
            if (!uid) return false;

            void* creature = CreatureOf(actor);
            void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
            if (!creature || !skel) return false;

            // Resolve root, stump, and sibling twist bones per exact Sleeping Dogs rig rules
            int rootIdx = -1, stumpIdx = -1;
            int extras[2] = { -1, -1 };
            int extraCount = 0;

            switch (region) {
            case LIMB_HEAD:
                // NEVER sever BIP01 NECK (clavicles parent to Neck!)
                rootIdx  = BoneIdx(skel, gHashHead);
                stumpIdx = BoneIdx(skel, gHashNeck);
                break;
            case LIMB_LARM_U:
                rootIdx  = BoneIdx(skel, gHashLUArm);
                stumpIdx = BoneIdx(skel, gHashLClav);
                extras[extraCount++] = BoneIdx(skel, gHashLUpTwist);
                extras[extraCount++] = BoneIdx(skel, gHashLForeTwist);
                break;
            case LIMB_LARM_L:
                rootIdx  = BoneIdx(skel, gHashLFarm);
                stumpIdx = BoneIdx(skel, gHashLUArm);
                extras[extraCount++] = BoneIdx(skel, gHashLForeTwist);
                break;
            case LIMB_RARM_U:
                rootIdx  = BoneIdx(skel, gHashRUArm);
                stumpIdx = BoneIdx(skel, gHashRClav);
                extras[extraCount++] = BoneIdx(skel, gHashRUpTwist);
                extras[extraCount++] = BoneIdx(skel, gHashRForeTwist);
                break;
            case LIMB_RARM_L:
                rootIdx  = BoneIdx(skel, gHashRFarm);
                stumpIdx = BoneIdx(skel, gHashRUArm);
                extras[extraCount++] = BoneIdx(skel, gHashRForeTwist);
                break;
            case LIMB_LLEG_U:
                rootIdx  = BoneIdx(skel, gHashLThigh);
                stumpIdx = BoneIdx(skel, gHashPelvis);
                break;
            case LIMB_LLEG_L:
                rootIdx  = BoneIdx(skel, gHashLCalf);
                stumpIdx = BoneIdx(skel, gHashLThigh);
                break;
            case LIMB_RLEG_U:
                rootIdx  = BoneIdx(skel, gHashRThigh);
                stumpIdx = BoneIdx(skel, gHashPelvis);
                break;
            case LIMB_RLEG_L:
                rootIdx  = BoneIdx(skel, gHashRCalf);
                stumpIdx = BoneIdx(skel, gHashRThigh);
                break;
            default:
                return false;
            }

            if (rootIdx < 0 || stumpIdx < 0) return false;

            uint32_t prevRegions = 0;
            bool newlySevered = false;
            {
                AcquireSRWLockExclusive(&gDismemberLock);
                auto& st = gDismemberMap[uid];
                if (!st.createdMs) st.createdMs = GetTickCount64();
                prevRegions = st.severedRegions;

                // Skip if this region (or its parent upper-limb region) is already severed
                bool already = (prevRegions & region) != 0;
                if (region == LIMB_LARM_L && (prevRegions & LIMB_LARM_U)) already = true;
                if (region == LIMB_RARM_L && (prevRegions & LIMB_RARM_U)) already = true;
                if (region == LIMB_LLEG_L && (prevRegions & LIMB_LLEG_U)) already = true;
                if (region == LIMB_RLEG_L && (prevRegions & LIMB_RLEG_U)) already = true;

                if (!already && MarkSubtree(skel, rootIdx, stumpIdx, extras, extraCount, st.mask)) {
                    st.severedRegions |= region;
                    if (region == LIMB_LARM_U) st.severedRegions |= LIMB_LARM_L;
                    if (region == LIMB_RARM_U) st.severedRegions |= LIMB_RARM_L;
                    if (region == LIMB_LLEG_U) st.severedRegions |= LIMB_LLEG_L;
                    if (region == LIMB_RLEG_U) st.severedRegions |= LIMB_RLEG_L;
                    newlySevered = true;
                }
                gDismemberCount.store(gDismemberMap.size(), std::memory_order_relaxed);
                ReleaseSRWLockExclusive(&gDismemberLock);
            }

            if (!newlySevered) return false;

            float jointPos[3]{};
            if (!GetBoneWorldPos(creature, rootIdx, jointPos)) {
                if (!WorldPosOf(actor, jointPos)) return true;
                jointPos[2] += 1.0f;
            }
            float dir[3] = { 0.f, 0.f, 1.f };
            if (impulseDir && VecNonZero(impulseDir)) {
                Normalize3(impulseDir, dir, 0.f, 0.f, 1.f);
            }

            const float spdMin = isExplosion ? 5.5f : 2.2f;
            const float spdMax = isExplosion ? 11.5f : 5.2f;

            // Spawn matching gib pieces
            switch (region) {
            case LIMB_HEAD: {
                const GibId headChunk = static_cast<GibId>(GIB_HEAD1 + (NextRand() % 3u));
                EnqueueGib(headChunk, jointPos, dir, spdMin, spdMax);
                EnqueueGib(GIB_BRAIN, jointPos, dir, spdMin * 0.9f, spdMax * 1.1f);
                EnqueueGib(GIB_EYE, jointPos, dir, spdMin * 0.8f, spdMax);
                EnqueueGib(static_cast<GibId>(GIB_MEAT1 + (NextRand() % 3u)), jointPos, dir, spdMin * 0.7f, spdMax);
                break;
            }
            case LIMB_LARM_U:
            case LIMB_RARM_U:
                EnqueueGib(GIB_ARM_UP, jointPos, dir, spdMin, spdMax);
                if (!((region == LIMB_LARM_U && (prevRegions & LIMB_LARM_L)) ||
                      (region == LIMB_RARM_U && (prevRegions & LIMB_RARM_L)))) {
                    EnqueueGib(GIB_ARM_LO, jointPos, dir, spdMin * 0.9f, spdMax);
                    EnqueueGib(GIB_HAND, jointPos, dir, spdMin * 0.8f, spdMax * 1.1f);
                }
                break;
            case LIMB_LARM_L:
            case LIMB_RARM_L:
                EnqueueGib(GIB_ARM_LO, jointPos, dir, spdMin, spdMax);
                EnqueueGib(GIB_HAND, jointPos, dir, spdMin * 0.9f, spdMax);
                break;
            case LIMB_LLEG_U:
            case LIMB_RLEG_U:
                EnqueueGib(GIB_LEG_UP, jointPos, dir, spdMin, spdMax);
                if (!((region == LIMB_LLEG_U && (prevRegions & LIMB_LLEG_L)) ||
                      (region == LIMB_RLEG_U && (prevRegions & LIMB_RLEG_L)))) {
                    EnqueueGib(GIB_LEG_LO, jointPos, dir, spdMin * 0.9f, spdMax);
                    EnqueueGib(GIB_FOOT, jointPos, dir, spdMin * 0.8f, spdMax * 1.1f);
                }
                break;
            case LIMB_LLEG_L:
            case LIMB_RLEG_L:
                EnqueueGib(GIB_LEG_LO, jointPos, dir, spdMin, spdMax);
                EnqueueGib(GIB_FOOT, jointPos, dir, spdMin * 0.9f, spdMax);
                break;
            default:
                break;
            }

            // Immediate blood burst + arterial stump spurt + audio + scheduled blood pool
            EnqueueFx(kFxBloodSpray, jointPos, dir);
            {
                float upDir[3] = { dir[0] * 0.4f, dir[1] * 0.4f, 1.f };
                EnqueueFx(kFxBloodSpray, jointPos, upDir);
            }
            EnqueueSpurt(uid, stumpIdx);
            if (emitSound) {
                EnqueueSound(uid, region == LIMB_HEAD ? "play_sdmod_gore_head" : "play_sdmod_gore_gib");
                if (gCfg.bloodSpurts) EnqueueSound(uid, "play_sdmod_gore_spray");
            }
            ScheduleBloodPool(uid, jointPos);

            if (gCfg.debugLog) {
                Log("gore: severed %s on simUid=%08X (root=%d stump=%d expl=%d)",
                    RegionName(region), uid, rootIdx, stumpIdx, isExplosion ? 1 : 0);
            }
            return true;
        }

        static void FullGibExplosion(void* actor, const float blastDir[3])
        {
            if (!IsCharacterSimObject(actor) || IsProtectedTarget(actor)) return;
            const uint32_t uid = SimUidOf(actor);
            if (!uid) return;

            const bool any =
                SeverLimb(actor, LIMB_HEAD,   blastDir, true, false) |
                SeverLimb(actor, LIMB_LARM_U, blastDir, true, false) |
                SeverLimb(actor, LIMB_RARM_U, blastDir, true, false) |
                SeverLimb(actor, LIMB_LLEG_U, blastDir, true, false) |
                SeverLimb(actor, LIMB_RLEG_U, blastDir, true, false);

            if (!any) return;

            // Blast torso organs & meat chunks outward
            float torsoPos[3]{};
            void* creature = CreatureOf(actor);
            void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
            const int spineIdx = skel ? BoneIdx(skel, gHashSpine1) : -1;
            if (!(spineIdx >= 0 && GetBoneWorldPos(creature, spineIdx, torsoPos))) {
                if (!WorldPosOf(actor, torsoPos)) return;
                torsoPos[2] += 0.95f;
            }
            const float upDir[3] = {
                blastDir ? blastDir[0] : 0.f,
                blastDir ? blastDir[1] : 0.f,
                1.0f
            };
            EnqueueGib(GIB_HEART, torsoPos, upDir, 5.f, 10.f);
            EnqueueGib(GIB_LIVER, torsoPos, upDir, 5.f, 10.f);
            EnqueueGib(GIB_LUNG,  torsoPos, upDir, 4.5f, 9.5f);
            EnqueueGib(GIB_GUT,   torsoPos, upDir, 4.f, 8.5f);
            EnqueueGib(GIB_MEAT1, torsoPos, upDir, 5.f, 11.f);
            EnqueueGib(GIB_MEAT2, torsoPos, upDir, 5.f, 11.f);
            EnqueueGib(GIB_MEAT3, torsoPos, upDir, 5.f, 11.f);
            EnqueueFx(kFxBloodSpray, torsoPos, upDir);
            EnqueueSound(uid, "play_sdmod_gore_head");
            EnqueueSound(uid, "play_sdmod_gore_gib");
            ScheduleBloodPool(uid, torsoPos);

            if (gCfg.debugLog) {
                Log("gore: full-gib explosion on simUid=%08X", uid);
            }
        }

        // ---- Extract hit details from a HitRecord* ----
        static void ExtractHitRecord(const uint8_t* hr, int paramDmg, bool paramProj,
            float posOut[3], float dirOut[3], bool& hasPos, int& dmgOut,
            bool& isExplosion, bool& isMelee, int& effectBone)
        {
            hasPos      = false;
            dmgOut      = paramDmg;
            isExplosion = false;
            isMelee     = false;
            effectBone  = -1;
            memset(posOut, 0, sizeof(float) * 3);
            dirOut[0] = 0.f; dirOut[1] = 0.f; dirOut[2] = 1.f;
            if (!hr) return;

            const int hrDmg = Rd<int>(hr, 0x08);
            if (hrDmg > dmgOut) dmgOut = hrDmg;

            isExplosion = Rd<void*>(hr, 0x110) != nullptr;
            effectBone  = Rd<int>(hr, 0xF8);

            // MeleeInfo at +0x30: mHitPosition +0x48, mHitDirection +0x54, mHitNormal +0x60
            float meleePos[3] = { Rd<float>(hr, 0x48), Rd<float>(hr, 0x4C), Rd<float>(hr, 0x50) };
            float meleeDir[3] = { Rd<float>(hr, 0x54), Rd<float>(hr, 0x58), Rd<float>(hr, 0x5C) };
            float meleeNrm[3] = { Rd<float>(hr, 0x60), Rd<float>(hr, 0x64), Rd<float>(hr, 0x68) };

            // CollisionInfo at +0xA8: mHitLocation +0xC8, mHitImpulse +0xD4
            float collPos[3]  = { Rd<float>(hr, 0xC8), Rd<float>(hr, 0xCC), Rd<float>(hr, 0xD0) };
            float collImp[3]  = { Rd<float>(hr, 0xD4), Rd<float>(hr, 0xD8), Rd<float>(hr, 0xDC) };

            if (VecNonZero(meleePos)) {
                memcpy(posOut, meleePos, sizeof(meleePos));
                if (VecNonZero(meleeNrm)) memcpy(dirOut, meleeNrm, sizeof(meleeNrm));
                else if (VecNonZero(meleeDir)) memcpy(dirOut, meleeDir, sizeof(meleeDir));
                hasPos = true;
                isMelee = !paramProj && !isExplosion;
            } else if (VecNonZero(collPos)) {
                memcpy(posOut, collPos, sizeof(collPos));
                if (VecNonZero(collImp)) memcpy(dirOut, collImp, sizeof(collImp));
                hasPos = true;
            }
        }

        static void EvaluateDismember(void* victim, int dmg, bool willDie, bool isDead,
            bool isExplosion, bool isMelee, bool isBullet,
            const float* hitPos, const float* hitDir, int effectBone)
        {
            if (!IsCharacterSimObject(victim) || IsProtectedTarget(victim)) return;

            // Strictly restrict gore & dismemberment to fatal blows or already-dead NPCs.
            if (!willDie && !isDead) return;

            if (gCfg.debugLog) {
                static int dbgCount = 0;
                if (dbgCount < 20) {
                    ++dbgCount;
                    Log("gore: eval uid=%08X dmg=%d willDie=%d dead=%d expl=%d melee=%d bullet=%d pos=%d eBone=%d",
                        SimUidOf(victim), dmg, willDie ? 1 : 0, isDead ? 1 : 0,
                        isExplosion ? 1 : 0, isMelee ? 1 : 0, isBullet ? 1 : 0,
                        (hitPos && VecNonZero(hitPos)) ? 1 : 0, effectBone);
                }
            }

            if (isExplosion) {
                if (gCfg.fullGibExplosion && (dmg >= gCfg.explosionThreshold || willDie || isDead)) {
                    FullGibExplosion(victim, hitDir);
                    return;
                }
                if (dmg >= gCfg.explosionThreshold) {
                    LimbRegion r = ClassifyHitLimb(victim, hitPos, effectBone);
                    if (r == LIMB_NONE) {
                        static constexpr LimbRegion kExplPool[] = { LIMB_HEAD, LIMB_LARM_U, LIMB_RARM_U, LIMB_LLEG_U, LIMB_RLEG_U };
                        r = kExplPool[NextRand() % 5u];
                    }
                    SeverLimb(victim, r, hitDir, true, true);
                }
                return;
            }

            const LimbRegion region = ClassifyHitLimb(victim, hitPos, effectBone);
            if (region == LIMB_NONE) return;

            const int threshold = isMelee ? gCfg.meleeThreshold : gCfg.bulletThreshold;

            if (region == LIMB_HEAD) {
                if (gCfg.alwaysHeadshotKill || dmg >= threshold) {
                    SeverLimb(victim, LIMB_HEAD, hitDir, false, true);
                }
                return;
            }

            // Arms & legs: sever on killing blows above threshold or post-death corpse hits
            if (dmg >= threshold || (isDead && (isBullet || isMelee))) {
                SeverLimb(victim, region, hitDir, false, true);
            }
        }

        // ---- Gameplay hooks ----
        static bool __fastcall HookBulletApplyDamage(void* self, void* bullet,
            const uint8_t* ray, void* hd, void* victimArg)
        {
            if (!gCfg.enabled) return gBulletApplyDmg(self, bullet, ray, hd, victimArg);

            void* victim = victimArg;
            if (!victim && hd) {
                void* comp = Rd<void*>(hd, 0x18);
                if (comp) victim = Rd<void*>(comp, 0x28);
            }

            if (ray && IsCharacterSimObject(victim) && !IsProtectedTarget(victim)) {
                const uint32_t uid = SimUidOf(victim);
                float hitPos[3] = { Rd<float>(ray, 0x9C), Rd<float>(ray, 0xA0), Rd<float>(ray, 0xA4) };
                float hitNrm[3] = { Rd<float>(ray, 0xA8), Rd<float>(ray, 0xAC), Rd<float>(ray, 0xB0) };
                if (VecNonZero(hitPos)) {
                    LastHit lh{};
                    memcpy(lh.pos, hitPos, sizeof(hitPos));
                    memcpy(lh.normal, hitNrm, sizeof(hitNrm));
                    lh.hasPos   = true;
                    lh.isBullet = true;
                    lh.tickMs   = GetTickCount64();
                    RecordLastHit(uid, lh);

                    // Subtle bullet blood spray at exact impact point
                    EnqueueFx(kFxBloodSpray, hitPos, hitNrm);

                    // Shooting an already-dead corpse can dismember remaining limbs
                    if (!IsLivingCharacter(victim)) {
                        const ULONGLONG now = lh.tickMs;
                        bool allow = true;
                        AcquireSRWLockExclusive(&gDismemberLock);
                        auto& st = gDismemberMap[uid];
                        if (!st.createdMs) st.createdMs = now;
                        if (now - st.lastCorpseHit < 90ull) allow = false;
                        else st.lastCorpseHit = now;
                        gDismemberCount.store(gDismemberMap.size(), std::memory_order_relaxed);
                        ReleaseSRWLockExclusive(&gDismemberLock);
                        if (allow) {
                            EvaluateDismember(victim, gCfg.bulletThreshold, false, true,
                                false, false, true, hitPos, hitNrm, -1);
                        }
                    }
                }
            }

            return gBulletApplyDmg(self, bullet, ray, hd, victimArg);
        }

        static void __fastcall HookHitReactionHandle(void* self, const uint8_t* hitRecord)
        {
            if (self && ExpandedMovesetsOnIncomingHit(Rd<void*>(self, 0x28), nullptr, hitRecord)) {
                return;
            }
            if (gCfg.enabled && self && hitRecord) {
                void* victim = Rd<void*>(self, 0x28);
                if (IsCharacterSimObject(victim) && !IsProtectedTarget(victim)) {
                    float pos[3]{}, dir[3]{};
                    bool hasPos = false, isExpl = false, isMelee = false;
                    int dmg = 0, effectBone = -1;
                    ExtractHitRecord(hitRecord, 0, false, pos, dir, hasPos, dmg, isExpl, isMelee, effectBone);
                    if (hasPos || isExpl) {
                        LastHit lh{};
                        memcpy(lh.pos, pos, sizeof(pos));
                        memcpy(lh.normal, dir, sizeof(dir));
                        lh.damage      = dmg;
                        lh.hasPos      = hasPos;
                        lh.isExplosion = isExpl;
                        lh.isMelee     = isMelee;
                        lh.tickMs      = GetTickCount64();
                        const uint32_t uid = SimUidOf(victim);
                        RecordLastHit(uid, lh);

                        // Allow melee/explosion hits on already-dead corpses to sever limbs
                        if (!IsLivingCharacter(victim) && (isMelee || isExpl)) {
                            bool allow = true;
                            AcquireSRWLockExclusive(&gDismemberLock);
                            auto& st = gDismemberMap[uid];
                            if (!st.createdMs) st.createdMs = lh.tickMs;
                            if (lh.tickMs - st.lastCorpseHit < 90ull) allow = false;
                            else st.lastCorpseHit = lh.tickMs;
                            gDismemberCount.store(gDismemberMap.size(), std::memory_order_relaxed);
                            ReleaseSRWLockExclusive(&gDismemberLock);
                            if (allow) {
                                EvaluateDismember(victim, dmg > 0 ? dmg : gCfg.meleeThreshold,
                                    false, true, isExpl, isMelee, false,
                                    hasPos ? pos : nullptr, dir, effectBone);
                            }
                        }
                    }
                }
            }
            gHitReactHandle(self, hitRecord);
        }

        static bool __fastcall HookApplyHealthDamage(void* self, int iDamage, void* attacker,
            const uint8_t* hitRecord, bool bProjectileDamage)
        {
            if (self && !bProjectileDamage &&
                ExpandedMovesetsOnIncomingHit(Rd<void*>(self, 0x28), attacker, hitRecord)) {
                return false;
            }
            const bool downedIntercept = InfantryAIOnDamage(self, iDamage, attacker, hitRecord, bProjectileDamage);
            SpatchOnDamage(self, iDamage, attacker);
            void* victim = self ? Rd<void*>(self, 0x28) : nullptr;
            const float hpBefore = self ? Rd<float>(self, 0x54) : 0.f;
            const bool wasAlreadyDead = hpBefore <= 0.f;

            bool canEvaluate = false;
            float pos[3]{}, dir[3]{};
            bool hasPos = false, isExpl = false, isMelee = false, isBullet = false;
            int dmg = iDamage, effectBone = -1;

            if (gCfg.enabled && !downedIntercept && IsCharacterSimObject(victim) && !IsProtectedTarget(victim) &&
                !InfantryAIIsDownedOrSurrendered(SimUidOf(victim))) {
                const uint32_t uid = SimUidOf(victim);
                ExtractHitRecord(hitRecord, iDamage, bProjectileDamage, pos, dir, hasPos, dmg, isExpl, isMelee, effectBone);

                // Merge with recent BulletManager / HitReaction hit position (within 250 ms)
                LastHit cached{};
                const bool haveCached = FetchRecentHit(uid, 250ull, cached);
                if (!hasPos && haveCached && cached.hasPos) {
                    memcpy(pos, cached.pos, sizeof(pos));
                    memcpy(dir, cached.normal, sizeof(dir));
                    hasPos = true;
                }
                if (!isExpl && haveCached && cached.isExplosion) isExpl = true;
                isBullet = bProjectileDamage || (haveCached && cached.isBullet);
                if (!isBullet && !isExpl) isMelee = true;

                // Store merged LastHit BEFORE gHealthApplyDmg so HookHealthOnDeath sees it immediately
                LastHit merged{};
                memcpy(merged.pos, pos, sizeof(pos));
                memcpy(merged.normal, dir, sizeof(dir));
                merged.damage      = dmg;
                merged.hasPos      = hasPos;
                merged.isExplosion = isExpl;
                merged.isMelee     = isMelee;
                merged.isBullet    = isBullet;
                merged.tickMs      = GetTickCount64();
                RecordLastHit(uid, merged);
                canEvaluate = true;
            }

            const bool res = gHealthApplyDmg(self, iDamage, attacker, hitRecord, bProjectileDamage);

            // Check actual post-damage health so non-lethal hits NEVER dismember living NPCs,
            // while actual killing blows (including headshot/weapon multipliers) and corpse hits always do.
            if (canEvaluate && self) {
                const float hpAfter = Rd<float>(self, 0x54);
                const bool killedNow = !wasAlreadyDead && (hpAfter <= 0.f);
                if (killedNow || wasAlreadyDead) {
                    EvaluateDismember(victim, dmg, killedNow, wasAlreadyDead, isExpl, isMelee, isBullet,
                        hasPos ? pos : nullptr, dir, effectBone);
                }
            }

            return res;
        }

        static void __fastcall HookHealthOnDeath(void* self, const uint8_t* hitRecord)
        {
            void* victim = self ? Rd<void*>(self, 0x28) : nullptr;
            InfantryAIOnDeath(victim, hitRecord);
            if (gCfg.enabled && IsCharacterSimObject(victim) && !IsProtectedTarget(victim)) {
                const uint32_t uid = SimUidOf(victim);
                float pos[3]{}, dir[3]{};
                bool hasPos = false, isExpl = false, isMelee = false;
                int dmg = 0, effectBone = -1;
                ExtractHitRecord(hitRecord, 0, false, pos, dir, hasPos, dmg, isExpl, isMelee, effectBone);

                LastHit cached{};
                const bool haveCached = FetchRecentHit(uid, 600ull, cached);
                if (!hasPos && haveCached && cached.hasPos) {
                    memcpy(pos, cached.pos, sizeof(pos));
                    memcpy(dir, cached.normal, sizeof(dir));
                    hasPos = true;
                }
                if (haveCached) {
                    if (cached.damage > dmg) dmg = cached.damage;
                    if (cached.isExplosion) isExpl = true;
                    if (cached.isMelee && !cached.isBullet) isMelee = true;
                }
                const bool isBullet = haveCached && cached.isBullet;

                EvaluateDismember(victim, dmg, true, false, isExpl, isMelee, isBullet,
                    hasPos ? pos : nullptr, dir, effectBone);

                float fallback[3]{};
                if (!WorldPosOf(victim, fallback) && hasPos) memcpy(fallback, pos, sizeof(fallback));
                ScheduleBloodPool(uid, fallback);
            }

            gHealthOnDeath(self, hitRecord);
        }

        // ---- Main-thread helpers (called ONLY inside GoreFrame) ----
        static void PreloadGibsOnce()
        {
            if (gGibsPreloaded) return;
            gGibsPreloaded = true;
            if (!gFindPropSet || !gGetOrm || !gPreloadCrit) {
                Log("gore: gib preload APIs unavailable");
                return;
            }
            void* orm = gGetOrm();
            if (!orm) {
                gGibsPreloaded = false; // ORM not ready yet, retry next frame
                return;
            }
            int loaded = 0;
            for (int i = 0; i < GIB_COUNT; ++i) {
                void* ps = gFindPropSet(qSymbol{ Hash32(kGibSetNames[i]) });
                gGibPropSets[i] = ps;
                if (ps) {
                    gPreloadCrit(orm, ps);
                    ++loaded;
                } else if (gCfg.debugLog) {
                    Log("gore: gib PropertySet missing: %s", kGibSetNames[i]);
                }
            }
            Log("gore: preloaded %d/%d gib PropertySets via PreLoadCriticalResource", loaded, GIB_COUNT);
        }

        static bool ActivateGibPhysics(void* so, const float vel[3], const float angVel[3])
        {
            if (!so || !gGetComp || !gSetMotion) return false;
            const uint32_t rbTypeUid = *reinterpret_cast<uint32_t*>(Base() + kRigidBodyTypeUid);
            if (rbTypeUid == 0xFFFFFFFFu) return false;

            int activated = 0;
            for (uint8_t* rb = gGetComp(so, rbTypeUid); rb && activated < 8;
                 rb = gGetCompNext ? gGetCompNext(so, rbTypeUid, 0, rb) : nullptr) {
                if (!Rd<void*>(rb, 0xA8) && Rd<void*>(rb, 0xA0) && gInflate) {
                    gInflate(rb, true);
                }
                if (!Rd<void*>(rb, 0xA8)) continue;
                gSetMotion(rb, 0x100u); // hard keyframe
                gSetMotion(rb, 0x080u); // simulated
                if (gSetVelocity) gSetVelocity(rb, vel);
                if (gSetAngularVelocity) gSetAngularVelocity(rb, angVel);
                ++activated;
            }
            return activated > 0;
        }

        static void EvictOldestGib()
        {
            if (gActiveGibs.empty()) return;
            const ActiveGib oldest = gActiveGibs.front();
            gActiveGibs.pop_front();
            if (void* so = FindSimObjectByUid(oldest.uid)) {
                if (gQueueDelete) gQueueDelete(so);
            }
        }

        static void SpawnGibNow(const PendingGib& req, ULONGLONG now)
        {
            if (!gSpawnObject || req.gib < 0 || req.gib >= GIB_COUNT) return;
            void* ps = gGibPropSets[req.gib];
            if (!ps) return;

            while (static_cast<int>(gActiveGibs.size()) >= gCfg.maxGibs) {
                EvictOldestGib();
            }

            // Build orthonormal transform with random yaw/pitch
            const float yaw   = RandRange(0.f, 6.2831853f);
            const float pitch = RandRange(-0.8f, 0.8f);
            const float cy = cosf(yaw), sy = sinf(yaw);
            const float cp = cosf(pitch), sp = sinf(pitch);

            qMatrix44 xf{};
            xf.m[0][0] = cy * cp;  xf.m[0][1] = sy * cp;  xf.m[0][2] = sp;  xf.m[0][3] = 0.f;
            xf.m[1][0] = -sy;      xf.m[1][1] = cy;       xf.m[1][2] = 0.f; xf.m[1][3] = 0.f;
            xf.m[2][0] = -cy * sp; xf.m[2][1] = -sy * sp; xf.m[2][2] = cp;  xf.m[2][3] = 0.f;
            xf.m[3][0] = req.pos[0];
            xf.m[3][1] = req.pos[1];
            xf.m[3][2] = req.pos[2];
            xf.m[3][3] = 1.f;

            char name[48];
            sprintf_s(name, "sdmod_gore_gib_%u", gGibSpawnSeq++);
            const uint32_t uid = Hash32(name);

            void* so = gSpawnObject(qSymbol{ uid }, ps, xf, 5 /* DontCare */, nullptr, nullptr);
            if (!so) return;

            gActiveGibs.push_back({ uid, now });
            if (!ActivateGibPhysics(so, req.vel, req.angVel)) {
                PendingGibPhysics pend{};
                pend.uid = uid;
                memcpy(pend.vel, req.vel, sizeof(pend.vel));
                memcpy(pend.angVel, req.angVel, sizeof(pend.angVel));
                pend.frames = 0;
                gPendingGibPhysics.push_back(pend);
            }
        }

        static bool RaycastGroundZ(const float pos[3], float& outZ)
        {
            if (!gInitRay || !gCastRay) return false;
            void* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
            if (!physics) return false;

            const float from[3] = { pos[0], pos[1], pos[2] + 0.85f };
            const float to[3]   = { pos[0], pos[1], pos[2] - 2.15f };

            alignas(16) uint8_t ray[0xF0]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.0f;
            *reinterpret_cast<uint32_t*>(ray + 0x44) = 0xFFFFFFFFu;
            *reinterpret_cast<uint32_t*>(ray + 0x50) = 0xFFFFFFFFu;
            *reinterpret_cast<uint32_t*>(ray + 0x98) = 0xFFFFFFFFu;

            gInitRay(ray, from, to, 19);
            if (!gCastRay(physics, ray)) return false;

            const float frac = (std::max)(0.f, (std::min)(1.f, Rd<float>(ray, 0xB4)));
            outZ = from[2] + (to[2] - from[2]) * frac;
            return true;
        }

        static void SpawnBloodPoolNow(const PendingPool& pool)
        {
            if (!gCreateEffect) return;
            float at[3];
            memcpy(at, pool.fallbackPos, sizeof(at));

            if (void* actor = FindSimObjectByUid(pool.simUid)) {
                void* creature = CreatureOf(actor);
                void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
                const int pelvis = skel ? BoneIdx(skel, gHashPelvis) : -1;
                float bpos[3]{};
                if (pelvis >= 0 && GetBoneWorldPos(creature, pelvis, bpos)) {
                    memcpy(at, bpos, sizeof(at));
                } else {
                    WorldPosOf(actor, at);
                }
            }

            float hitZ = at[2];
            if (RaycastGroundZ(at, hitZ)) {
                at[2] = hitZ + 0.012f;
            } else {
                at[2] += 0.012f;
            }

            const float fwd[3] = { 1.f, 0.f, 0.f };
            gCreateEffect(reinterpret_cast<void*>(Base() + kFXManager), kFxBloodPool,
                at, fwd, 0xFFFFFFFFu, nullptr);
        }

        static bool HookFunc(const Func& f, void* detour, void** orig)
        {
            void* p = Resolve(f);
            if (!p) {
                Log("gore: resolve FAILED: %s", f.name);
                return false;
            }
            if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
                Log("gore: hook FAILED: %s", f.name);
                return false;
            }
            Log("gore: hooked %s at +%llX", f.name,
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - Base()));
            return true;
        }
    } // anonymous namespace

    void InstallGore(const std::vector<Mod>& mods)
    {
        const Mod* goreMod = nullptr;
        for (const auto& m : mods) {
            if (m.id == "gore") {
                goreMod = &m;
                break;
            }
        }
        if (!goreMod) return;
        gGoreModLoaded = true;

        GetFullPathNameA((goreMod->dir + "\\mod.ini").c_str(), MAX_PATH, gGoreIniPath, nullptr);

        gCfg.enabled            = GetPrivateProfileIntA("gore", "enabled", 1, gGoreIniPath) != 0;
        gCfg.bulletThreshold    = (std::max)(1, (std::min)(100, static_cast<int>(GetPrivateProfileIntA("gore", "bullet_threshold", 20, gGoreIniPath))));
        gCfg.meleeThreshold     = (std::max)(1, (std::min)(100, static_cast<int>(GetPrivateProfileIntA("gore", "melee_threshold", 20, gGoreIniPath))));
        gCfg.explosionThreshold = (std::max)(1, (std::min)(100, static_cast<int>(GetPrivateProfileIntA("gore", "explosion_threshold", 15, gGoreIniPath))));
        gCfg.alwaysHeadshotKill = GetPrivateProfileIntA("gore", "always_headshot_kill", 1, gGoreIniPath) != 0;
        gCfg.fullGibExplosion   = GetPrivateProfileIntA("gore", "full_gib_explosion", 1, gGoreIniPath) != 0;
        gCfg.bloodSpurts        = GetPrivateProfileIntA("gore", "blood_spurts", 1, gGoreIniPath) != 0;
        gCfg.bloodPools         = GetPrivateProfileIntA("gore", "blood_pools", 1, gGoreIniPath) != 0;
        gCfg.maxGibs            = (std::max)(4, (std::min)(64, static_cast<int>(GetPrivateProfileIntA("gore", "max_gibs", 24, gGoreIniPath))));
        gCfg.gibLifetimeSec     = (std::max)(5, (std::min)(120, static_cast<int>(GetPrivateProfileIntA("gore", "gib_lifetime_sec", 15, gGoreIniPath))));
        gCfg.protectPlayer      = GetPrivateProfileIntA("gore", "protect_player", 1, gGoreIniPath) != 0;
        gCfg.sound              = GetPrivateProfileIntA("gore", "sound", 1, gGoreIniPath) != 0;
        gCfg.debugLog           = GetPrivateProfileIntA("gore", "debug_log", 1, gGoreIniPath) != 0;

        InitBoneHashes();

        // Resolve called engine APIs
        gGetAnimComp        = reinterpret_cast<GetAnimComp_t>(Resolve(kGetAnimComp));
        gGetBoneIndex       = reinterpret_cast<GetBoneIndex_t>(Resolve(kGetBoneIndex));
        gBoneWorld          = reinterpret_cast<BoneWorld_t>(Resolve(kBoneWorld));
        gFindPropSet        = reinterpret_cast<FindPropSet_t>(Resolve(FindPropertySet));
        gGetOrm             = reinterpret_cast<GetOrm_t>(Resolve(kGetOrm));
        gPreloadCrit        = reinterpret_cast<PreloadCrit_t>(Resolve(kPreloadCritical));
        gSpawnObject        = reinterpret_cast<SpawnObject_t>(Resolve(SpawnObjectSetXform));
        gGetComp            = reinterpret_cast<GetComp_t>(Resolve(kGetComp));
        gGetCompNext        = reinterpret_cast<GetCompNext_t>(Resolve(kGetCompNext));
        gFindSimObject      = reinterpret_cast<FindSimObject_t>(Resolve(kFindSimObject));
        gQueueDelete        = reinterpret_cast<QueueDelete_t>(Resolve(kQueueDelete));
        gInflate            = reinterpret_cast<Inflate_t>(Resolve(kInflate));
        gSetMotion          = reinterpret_cast<SetMotion_t>(Resolve(kSetMotionType));
        gSetVelocity        = reinterpret_cast<SetVec3_t>(Resolve(kSetVelocity));
        gSetAngularVelocity = reinterpret_cast<SetVec3_t>(Resolve(kSetAngularVelocity));
        gCreateEffect       = reinterpret_cast<CreateEffect_t>(Resolve(kCreateEffect));
        gInitRay            = reinterpret_cast<InitRay_t>(Resolve(kInitRay));
        gCastRay            = reinterpret_cast<CastRay_t>(Resolve(kCastRay));

        if (!gGetAnimComp || !gGetBoneIndex || !gBoneWorld) {
            Log("gore: skeleton APIs unavailable on this build; disabled");
            gCfg.enabled = false;
            return;
        }

        // Install render dismemberment hooks
        const bool okSkinned = HookFunc(kCDCDrawSkinned,
            reinterpret_cast<void*>(&HookCDCDrawSkinned), reinterpret_cast<void**>(&gCDCDrawSkinned));
        const bool okSkinning = HookFunc(kSkinningDraw,
            reinterpret_cast<void*>(&HookSkinningDraw), reinterpret_cast<void**>(&gSkinningDraw));
        HookFunc(kCDCDrawRigid,
            reinterpret_cast<void*>(&HookCDCDrawRigid), reinterpret_cast<void**>(&gCDCDrawRigid));

        if (!okSkinned || !okSkinning) {
            Log("gore: core skinning hooks unavailable; disabled");
            gCfg.enabled = false;
            return;
        }

        // Install gameplay damage/hit/death hooks
        HookFunc(kBulletApplyDamage,
            reinterpret_cast<void*>(&HookBulletApplyDamage), reinterpret_cast<void**>(&gBulletApplyDmg));
        HookFunc(kHealthApplyDamage,
            reinterpret_cast<void*>(&HookApplyHealthDamage), reinterpret_cast<void**>(&gHealthApplyDmg));
        HookFunc(kHealthOnDeath,
            reinterpret_cast<void*>(&HookHealthOnDeath), reinterpret_cast<void**>(&gHealthOnDeath));
        HookFunc(kHitReactionHandle,
            reinterpret_cast<void*>(&HookHitReactionHandle), reinterpret_cast<void**>(&gHitReactHandle));

        gGoreHooksActive = true;
        RegisterGoreModSettings();
        Log("gore: active (enabled=%d bullet>=%d melee>=%d expl>=%d headKill=%d fullExpl=%d spurts=%d pools=%d maxGibs=%d life=%ds protectPlayer=%d sound=%d)",
            gCfg.enabled ? 1 : 0, gCfg.bulletThreshold, gCfg.meleeThreshold, gCfg.explosionThreshold,
            gCfg.alwaysHeadshotKill ? 1 : 0, gCfg.fullGibExplosion ? 1 : 0,
            gCfg.bloodSpurts ? 1 : 0, gCfg.bloodPools ? 1 : 0,
            gCfg.maxGibs, gCfg.gibLifetimeSec, gCfg.protectPlayer ? 1 : 0, gCfg.sound ? 1 : 0);
    }

    void GoreFrame()
    {
        if (!gGoreHooksActive) return;

        // 1. Preload all 18 gib PropertySets once in-game (even if toggled off initially)
        PreloadGibsOnce();
        if (!gCfg.enabled) return;

        const ULONGLONG now = GetTickCount64();

        // 2. Drain deferred queues under minimal lock duration
        std::vector<PendingGib>   gibs;
        std::vector<PendingFx>    fxs;
        std::vector<PendingSound> sounds;
        std::vector<StumpSpurt>   newSpurts;
        std::vector<PendingPool>  newPools;
        {
            AcquireSRWLockExclusive(&gQueueLock);
            gibs.swap(gPendingGibs);
            fxs.swap(gPendingFx);
            sounds.swap(gPendingSounds);
            newSpurts.swap(gPendingSpurts);
            newPools.swap(gPendingPools);
            ReleaseSRWLockExclusive(&gQueueLock);
        }

        void* fxMgr = reinterpret_cast<void*>(Base() + kFXManager);
        if (gCreateEffect) {
            for (const auto& fx : fxs) {
                gCreateEffect(fxMgr, fx.fxUid, fx.pos, fx.dir, 0xFFFFFFFFu, nullptr);
            }
        }
        for (const auto& snd : sounds) {
            void* actor = FindSimObjectByUid(snd.simUid);
            PlayGoreSound(actor, snd.eventName);
        }
        for (const auto& g : gibs) {
            SpawnGibNow(g, now);
        }
        for (const auto& s : newSpurts) {
            if (gActiveSpurts.size() >= 32) gActiveSpurts.erase(gActiveSpurts.begin());
            gActiveSpurts.push_back(s);
        }
        for (const auto& p : newPools) {
            if (gActivePools.size() >= 32) gActivePools.erase(gActivePools.begin());
            gActivePools.push_back(p);
        }

        // 3. Retry physics activation for newly spawned gibs whose RigidBodyComponent attached asynchronously
        for (size_t i = 0; i < gPendingGibPhysics.size();) {
            auto& p = gPendingGibPhysics[i];
            void* so = FindSimObjectByUid(p.uid);
            if (!so || ++p.frames > 30 || ActivateGibPhysics(so, p.vel, p.angVel)) {
                gPendingGibPhysics.erase(gPendingGibPhysics.begin() + i);
            } else {
                ++i;
            }
        }

        // 4. Live arterial stump blood spurts (every ~120 ms for 2.8 s)
        for (size_t i = 0; i < gActiveSpurts.size();) {
            auto& s = gActiveSpurts[i];
            if (now >= s.expiresAt) {
                gActiveSpurts.erase(gActiveSpurts.begin() + i);
                continue;
            }
            if (now >= s.nextPulseAt) {
                s.nextPulseAt = now + static_cast<ULONGLONG>(105 + (NextRand() % 35u));
                void* actor = FindSimObjectByUid(s.simUid);
                void* creature = CreatureOf(actor);
                if (!actor || !creature) {
                    gActiveSpurts.erase(gActiveSpurts.begin() + i);
                    continue;
                }
                float pos[3]{}, axis[3]{};
                if (gCreateEffect && GetBoneWorldPos(creature, s.stumpBone, pos, axis)) {
                    float dir[3] = {
                        axis[0] + RandRange(-0.35f, 0.35f),
                        axis[1] + RandRange(-0.35f, 0.35f),
                        axis[2] + RandRange(0.20f, 0.65f)
                    };
                    Normalize3(dir, dir, 0.f, 0.f, 1.f);
                    gCreateEffect(fxMgr, kFxBloodSpray, pos, dir, 0xFFFFFFFFu, nullptr);
                }
            }
            ++i;
        }

        // 5. Delayed ground-projected expanding blood pools
        for (size_t i = 0; i < gActivePools.size();) {
            if (now >= gActivePools[i].spawnAt) {
                SpawnBloodPoolNow(gActivePools[i]);
                gActivePools.erase(gActivePools.begin() + i);
            } else {
                ++i;
            }
        }

        // 6. Gib ring-buffer lifetime GC
        const ULONGLONG maxGibLifeMs = static_cast<ULONGLONG>(gCfg.gibLifetimeSec) * 1000ull;
        while (!gActiveGibs.empty() && now - gActiveGibs.front().spawnedAt >= maxGibLifeMs) {
            EvictOldestGib();
        }

        // 7. Periodic stale DismemberState & LastHit cleanup (once per second)
        static ULONGLONG nextSweepAt = 0;
        if (now >= nextSweepAt) {
            nextSweepAt = now + 1000ull;

            // Gather UIDs under shared lock so FindSimObjectByUid runs lock-free
            std::vector<uint32_t> uids;
            AcquireSRWLockShared(&gDismemberLock);
            uids.reserve(gDismemberMap.size());
            for (const auto& kv : gDismemberMap) uids.push_back(kv.first);
            ReleaseSRWLockShared(&gDismemberLock);

            std::vector<std::pair<uint32_t, bool>> presence;
            presence.reserve(uids.size());
            for (uint32_t u : uids) {
                presence.emplace_back(u, FindSimObjectByUid(u) != nullptr);
            }

            if (!presence.empty()) {
                AcquireSRWLockExclusive(&gDismemberLock);
                for (const auto& pr : presence) {
                    auto it = gDismemberMap.find(pr.first);
                    if (it == gDismemberMap.end()) continue;
                    auto& st = it->second;
                    bool evict = (now - st.createdMs >= 90000ull);
                    if (!evict) {
                        if (pr.second) {
                            st.missingSince = 0;
                        } else {
                            if (!st.missingSince) st.missingSince = now;
                            if (now - st.missingSince >= 5000ull) evict = true;
                        }
                    }
                    if (evict) gDismemberMap.erase(it);
                }
                gDismemberCount.store(gDismemberMap.size(), std::memory_order_relaxed);
                ReleaseSRWLockExclusive(&gDismemberLock);
            }

            AcquireSRWLockExclusive(&gHitLock);
            for (auto it = gLastHitMap.begin(); it != gLastHitMap.end();) {
                if (now - it->second.tickMs >= 5000ull) it = gLastHitMap.erase(it);
                else ++it;
            }
            ReleaseSRWLockExclusive(&gHitLock);
        }
    }

    bool GoreInstalled()
    {
        return gGoreModLoaded || GetFileAttributesA("sdmod\\mods\\gore\\mod.ini") != INVALID_FILE_ATTRIBUTES;
    }

    bool GoreIsDismembered(uint32_t simUid)
    {
        if (!simUid || gDismemberCount.load(std::memory_order_relaxed) == 0) return false;
        AcquireSRWLockShared(&gDismemberLock);
        auto it = gDismemberMap.find(simUid);
        const bool dism = (it != gDismemberMap.end() && it->second.mask.Any());
        ReleaseSRWLockShared(&gDismemberLock);
        return dism;
    }
}
