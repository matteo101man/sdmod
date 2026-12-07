// Expanded Movesets: native melee combat runtime for Sleeping Dogs: Definitive Edition (GOG CL492282).
//
// Plays retargeted OPG melee/wrestling clips packed into expanded_movesets.sdanim (SDEM v2 format,
// expanded_movesets_fmt.hh) with native Sleeping Dogs controls (KB+M and XInput), 200ms input buffer,
// 4-hit light/heavy combo chains, drop kicks & flying kicks, sprint spear tackles & clotheslines,
// rear grabs & suplexes, front clinch wrestling slams, timed counter throws/parries, ground attacks,
// collision-safe Havok root motion, synchronized world-anchored paired transforms, impact hitstop,
// camera FOV punch, Gore/InfantryAI damage integration, and live Mod Manager settings.
//
// All engine RVAs and offsets are verified GOG CL492282 (matching gore.cc, infantryai.cc, npcspawn.cc,
// playervault.cc, vehweapon.cc, and engine.hh). Steam RVAs are intentionally 0.
#include "expanded_movesets.hh"
#include "expanded_movesets_fmt.hh"
#include "expanded_movesets_ui.hh"
#include "content.hh"
#include "gore.hh"
#include "jason.hh"
#include "modmenu.hh"
#include "spawnmenu.hh"
#include "engine.hh"
#include "incheon_intro.hh"
#include "log.hh"
#include "../third_party/minhook/MinHook.h"
#include <windows.h>
#include <xinput.h>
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

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc (case-sensitive CRC32)
    bool PauseMenuOpen();           // fastboot.cc

    namespace
    {
        constexpr float kPi = 3.14159265f;
        constexpr float kDeg2Rad = kPi / 180.0f;

        // ---- Verified GOG CL492282 Engine Functions ----
        constexpr Func kGetAnimComp   = { "SimObject::GetBaseAnimation", 0, 0x513DF0, "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24" };
        constexpr Func kBoneIndex     = { "Skeleton::GetBoneIndex", 0, 0x1B94E0, "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30" };
        constexpr Func kGetLocal      = { "SkeletalPose::GetQsTransformLS", 0, 0x1BBE70, "40 53 48 83 EC 20 48 8B 89 F8 00 00 00 48 63 DA" };
        constexpr Func kSetLocal      = { "SkeletalPose::SetQsTransformLS", 0, 0x1BDCF0, "85 D2 0F 88 60 03 00 00 4C 8B DC 4D 89 43 18 48" };
        constexpr Func kBoneWorld     = { "SkeletalPose::GetPositionWS", 0, 0x1BBCE0, nullptr }; // hooked by tcguard.cc
        constexpr Func kSetWorldXform = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
        constexpr Func kInitRay       = { "RayCastData::Init", 0, 0xAC160, "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A" };
        constexpr Func kCastRay       = { "BasePhysicsSystem::CastRay", 0, 0xA1B00, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18" };
        constexpr Func kFindSimObj    = { "SimObjectManager::Find", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
        constexpr Func kGetCompA      = { "SimObject::GetComponentOfType (0x52BE30)", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
        constexpr Func kGetCompB      = { "SimObject::GetComponentOfType (0x190A60)", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C" };
        constexpr Func kApplyHealthDmg= { "HealthComponent::ApplyHealthDamage", 0, 0x5221C0, nullptr }; // hooked earlier by gore.cc
        constexpr Func kCreateFX      = { "FXManager::CreateEffect", 0, 0x1CA2B0, "48 8B C4 48 81 EC E8 00 00 00 F3 0F 10 15" };
        constexpr Func kDirector      = { "Director::Instance", 0, 0xB9AE0, "48 8B 05 09 A3 0B 02 C3" };
        constexpr Func kFollowCamOrbit= { "FollowCameraComponent::Orbit", 0, 0x3C9000, "48 8B C4 53 48 81 EC C0 00 00 00 0F 29 70 E8 F3" };
        constexpr Func kCamAddShake   = { "GameCameraComponent::AddShakeAmplitude", 0, 0x3BEFC0, "48 89 5C 24 08 57 48 83 EC 30 0F 29 74 24 20 48" };
        constexpr Func kTsSetTarget   = { "TargetingSystemBase::SetTarget", 0, 0x54EF80, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B" };
        constexpr Func kCreateAndPlay = { "AudioEntity::CreateAndPlayEvent", 0, 0x143F20, "40 57 48 83 EC 40 48 C7 44 24 38 FE FF FF FF" };
        constexpr Func kGetTopScreen  = { "UIScreenManager::getTopScreen", 0, 0xA2BE30, "48 8B 41 08 33 D2 48 83 E8 08 48 3B C1 48 0F 44 C2 C3" };
        constexpr Func kPlayActionNode         = { "CharacterControllerInterface::PlayActionNode", 0, 0x542820, "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF 48" };
        constexpr Func kRagdollAcquire         = { "RagdollComponent::Acquire", 0, 0x4547C0, "40 57 48 83 EC 60 48 C7 44 24 30 FE FF FF FF 48" };
        constexpr Func kRagdollApplyImpulse    = { "RagdollComponent::ApplyImpulse", 0, 0x4588A0, "48 83 EC 48 F3 41 0F 10 40 08 F3 41 0F 10 50 04" };
        constexpr Func kRagdollCompUpdate      = { "RagdollComponent::Update", 0, 0x47C050, "40 55 56 41 54 41 55 48 8D 6C 24 F8 48 81 EC 08" };
        constexpr Func kRagdollDeactivate      = { "Ragdoll::RemoveFromWorld", 0, 0x0AFA20, "40 53 48 83 EC 20 48 8B D9 48 8B 89 80 00 00 00" };
        constexpr Func kRagdollFactoryRelease  = { "RagdollFactory::ReleaseRagdoll", 0, 0x472C80, "40 57 48 83 EC 30 80 BA 60 01 00 00 00 48 8B FA" };
        constexpr Func kHandleHitReaction      = { "HitReactionComponent::HandleHitReaction", 0, 0x534680, nullptr }; // hooked earlier by gore.cc
        constexpr Func kHitRecordCtor          = { "HitRecord::HitRecord", 0, 0x517D90, "4C 8B DC 49 89 4B 08 53 48 83 EC 30 49 C7 43 E8" };
        constexpr Func kHitRecordDtor          = { "HitRecord::~HitRecord", 0, 0x15D950, "48 89 4C 24 08 57 48 83 EC 30 48 C7 44 24 20 FE" };
        constexpr Func kRbActivate             = { "hkpRigidBody::activate", 0, 0xD60960, "40 53 48 83 EC 20 48 8B 81 28 01 00 00 48 8B D9" };
        constexpr Func kRbSetPos               = { "hkpRigidBody::setPosition", 0, 0xD62150, "40 53 48 83 EC 20 48 8B D9 48 81 C1 50 01 00 00" };
        constexpr Func kRbSetRot               = { "hkpRigidBody::setRotation", 0, 0xD62180, "40 53 48 83 EC 20 48 8B D9 48 81 C1 50 01 00 00" };
        constexpr Func kClearPairedGrapple     = { "CharacterPhysicsComponent::ClearPairedGrapple", 0, 0x45A940, "4C 8D 81 C0 00 00 00 49 83 78 10 00 74 15 49 8B" };
        constexpr Func kActionReqMatch         = { "ActionRequestCondition::Match", 0, 0x27DF00, "40 53 48 83 EC 20 48 8B D9 48 8B 4A 10 0F B7 41" };
        constexpr Func kVehMeleeDmg            = { "VehicleEffectsComponent::MeleeBasedDamage", 0, 0x681BD0, "48 8B C4 48 89 70 10 57 48 81 EC E0 00 00 00 83" };
        constexpr Func kVehDamageGlass         = { "VehicleEffectsComponent::DamageGlass", 0, 0x676050, "48 89 5C 24 10 48 89 7C 24 18 55 48 8D 6C 24 A9" };
        constexpr Func kRbApplyLinImp          = { "RigidBody::ApplyLinearImpulse", 0, 0xA11B0, "40 53 48 83 EC 40 48 8B 99 A8 00 00 00 48 85 DB" };
        constexpr Func kRbFracturePart         = { "RigidBodyComponent::FracturePart", 0, 0x465830, "48 8B C4 89 50 10 48 89 48 08 55 53 56 57 41 54" };

        // ---- Verified GOG CL492282 Engine Globals & Constants ----
        constexpr uint32_t kSimObjectManager      = 0x235C3A0;
        constexpr uint32_t kPhysicsSystem         = 0x216B2C8;
        constexpr uint32_t kTiDoInstance          = 0x2175ED0;
        constexpr uint32_t kFXManager             = 0x2366990;
        constexpr uint32_t kUIScreenManagerPtr    = 0x249C1C0;
        constexpr uint32_t kRagdollFactoryPtr     = 0x24035B8; // Verified GOG CL492282 RagdollFactory::msInstance
        constexpr uint32_t kRagdollListHead       = 0x2081A38; // Verified GOG CL492282 qList<RagdollComponent> sentinel (node @ +0x58)
        constexpr uint32_t kTargetingCompUid      = 0x2087160;
        constexpr uint32_t kVehicleEffectsCompUid = 0x2090C78;
        constexpr uint32_t kFollowCameraVtable    = 0x1774758; // Verified GOG CL492282 FollowCameraComponent vtable (Update 0x3D3500 @ +0x78)
        constexpr uint32_t kCharacterOccupantType = 0x96000001u;
        constexpr uint32_t kActorEntityOff        = 0x40;
        constexpr uint32_t kTargetEquipped               = 0x11u; // eTARGET_TYPE_EQUIPPED
        constexpr uint32_t kTargetFocus                  = 0x16u; // eTARGET_TYPE_FOCUS
        constexpr uint32_t kTargetLookAt                 = 0x18u; // eTARGET_TYPE_LOOK_AT
        constexpr uint32_t kTargetPoiUse                 = 26u;   // eTARGET_TYPE_POI_USE
        constexpr uint32_t kTargetVehicle                = 28u;   // eTARGET_TYPE_VEHICLE
        constexpr uint32_t kTargetAttacking              = 0x26u; // eTARGET_TYPE_ATTACKING
        constexpr uint32_t kTargetInteractiveProp        = 40u;   // eTARGET_TYPE_INTERACTIVE_PROP
        constexpr uint32_t kTargetPickupItem             = 41u;   // eTARGET_TYPE_PICKUP_ITEM
        constexpr uint32_t kTargetVehicleActionHijack    = 44u;   // eTARGET_TYPE_VEHICLE_ACTION_HIJACK
        constexpr uint32_t kTargetVehicleActionHijackPot = 45u;   // eTARGET_TYPE_VEHICLE_ACTION_HIJACK_POTENTIAL
        constexpr uint32_t kTargetHijackableVehicle      = 75u;   // eTARGET_TYPE_HIJACKABLE_VEHICLE

        // ---- Verified Sleeping Dogs Native Martial-Arts & Grapple VFX SymbolUC IDs ----
        constexpr uint32_t kFxMeleeBodyStrike     = 0x430CE805u; // Impact_Melee_BodyStrike
        constexpr uint32_t kFxMeleeSmallDust      = 0x2D2B0C71u; // Impact_Melee_SmallDust
        constexpr uint32_t kFxPunchDust           = 0xB439717Eu; // HK_PunchDust_01
        constexpr uint32_t kFxKickDust            = 0x3DFAB94Fu; // HK_KickDust_01
        constexpr uint32_t kFxBodySlamDust        = 0x1B820A6Au; // Impact_Body_Dust
        constexpr uint32_t kFxHeadSlamConcrete    = 0x2CE3AD4Eu; // Impact_HeadSlam_Concrete
        constexpr uint32_t kFxBackBreakerDust     = 0x1234E182u; // HK_BackBreakerDust_Effect_01
        constexpr uint32_t kFxFinalKillDust       = 0xA5A0EC3Du; // HK_FinalKillDust_Effect
        constexpr uint32_t kFxBloodSpray          = 0xA2730C44u; // Stock short directional blood spray

        // ---- Verified Sleeping Dogs AudioTag.xml Wwise Event IDs ----
        constexpr uint32_t kSfxWhooshPunch        = 1757630239u; // PLAY_WHOOSH_RUN_PUNCH
        constexpr uint32_t kSfxWhooshPunchHeavy   = 2551285782u; // PLAY_WHOOSH_RUN_PUNCH_LOUD
        constexpr uint32_t kSfxWhooshKick         = 519133651u;  // PLAY_WHOOSH_ROUND_HOUSE_LOUD
        constexpr uint32_t kSfxWhooshSweep        = 4062854893u; // PLAY_WHOOSH_SWEEP_KICK_LOUD
        constexpr uint32_t kSfxGrabShove          = 1364811626u; // PLAY_FIGHT_SHOVE_HARD
        constexpr uint32_t kSfxGrabLight          = 1550788316u; // PLAY_FIGHT_SHOVE_MEDIUM

        constexpr uint32_t kSfxPunchLight         = 1035722500u; // PLAY_FIGHT_PUNCH_HEAD_GENERIC
        constexpr uint32_t kSfxPunchBody          = 1920388676u; // PLAY_FIGHT_PUNCH_BODY_HARD
        constexpr uint32_t kSfxPunchHard          = 317721346u;  // PLAY_FIGHT_PUNCH_HEAD_HARD
        constexpr uint32_t kSfxPunchKO            = 1460138071u; // PLAY_FIGHT_PUNCH_HEAD_KO
        constexpr uint32_t kSfxBackHeadPunch      = 1136893006u; // PLAY_FIGHT_BACK_OF_HEAD_PUNCH
        constexpr uint32_t kSfxKickBody           = 2134208411u; // PLAY_FIGHT_KICK_BODY_GEN
        constexpr uint32_t kSfxKickKO             = 761520913u;  // PLAY_FIGHT_KICK_BODY_KO
        constexpr uint32_t kSfxKickHeadKO         = 1029692323u; // PLAY_FIGHT_KICK_HEAD_KO
        constexpr uint32_t kSfxBodySlam           = 1430895613u; // PLAY_FIGHT_BODY_HARD
        constexpr uint32_t kSfxBodySlamAlt        = 3957705817u; // PLAY_FIGHT_BODY_HARD_01
        constexpr uint32_t kSfxBoneBreak          = 1153983597u; // PLAY_FIGHT_BONE_BREAK
        constexpr uint32_t kSfxBoneBreakDull      = 431611009u;  // PLAY_FIGHT_BONE_BREAK_DULL
        constexpr uint32_t kSfxBodyThud           = 2704829794u; // PLAY_BODY_THUD_MUFFLE

        struct alignas(16) Qs { float t[4], q[4], s[4]; };

        struct EngineApi
        {
            void*(__fastcall* getAnimComp)(void*) = nullptr;
            int(__fastcall* boneIndex)(void*, uint32_t) = nullptr;
            Qs*(__fastcall* getLocal)(void*, int) = nullptr;
            void(__fastcall* setLocal)(void*, int, const Qs*) = nullptr;
            void(__fastcall* boneWorld)(void*, int, float*) = nullptr;
            void(__fastcall* setWorldXform)(void*, const qMatrix44*) = nullptr;
            void(__fastcall* initRay)(void*, const float*, const float*, int) = nullptr;
            bool(__fastcall* castRay)(void*, void*) = nullptr;
            void*(__fastcall* findSimObj)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompA)(void*, uint32_t) = nullptr;
            uint8_t*(__fastcall* getCompB)(void*, uint32_t) = nullptr;
            bool(__fastcall* applyHealthDmg)(void*, int, void*, const uint8_t*, bool) = nullptr;
            uint32_t(__fastcall* createFX)(void*, uint32_t, const float*, const float*, uint32_t, void*) = nullptr;
            uint8_t*(__fastcall* director)() = nullptr;
            void(__fastcall* followCamOrbit)(void*, float, float) = nullptr;
            void(__fastcall* camAddShake)(void*, float) = nullptr;
            void(__fastcall* tsSetTarget)(void*, uint32_t, void*) = nullptr;
            bool(__fastcall* createAndPlay)(void*, uint32_t, const void*, uint32_t, void*) = nullptr;
            void*(__fastcall* getTopScreen)(void*) = nullptr;
            void(__fastcall* playActionNode)(void*, const char*) = nullptr;
            void*(__fastcall* ragdollAcquire)(void*) = nullptr;
            void(__fastcall* ragdollApplyImpulse)(void*, int, const float*, const float*) = nullptr;
            void(__fastcall* ragdollDeactivate)(void*) = nullptr;
            void(__fastcall* ragdollFactoryRelease)(void*, void*) = nullptr;
            void(__fastcall* handleHitReaction)(void*, const uint8_t*) = nullptr;
            void(__fastcall* hitRecordCtor)(void*) = nullptr;
            void(__fastcall* hitRecordDtor)(void*) = nullptr;
            void(__fastcall* rbActivate)(void*) = nullptr;
            void(__fastcall* rbSetPos)(void*, const float*) = nullptr;
            void(__fastcall* rbSetRot)(void*, const float*) = nullptr;
            void(__fastcall* clearPairedGrapple)(void*) = nullptr;
            void(__fastcall* vehMeleeDmg)(void*, const float*, float, float) = nullptr;
            void(__fastcall* vehDamageGlass)(void*, const float*) = nullptr;
            void(__fastcall* rbApplyLinImp)(void*, const float*, const float*) = nullptr;
            void*(__fastcall* rbFracturePart)(void*, uint32_t) = nullptr;
            bool resolved = false;
            bool ok = false;
        };
        static EngineApi E;

        // ---- Config ([expanded_movesets] in sdmod\mods\expanded_movesets\mod.ini) ----
        enum FightingStyle : int
        {
            STYLE_BALANCED = 0,
            STYLE_BRAWLER  = 1,
            STYLE_STRIKER  = 2,
        };

        struct Config
        {
            bool enabled          = true;
            int style             = STYLE_BALANCED;
            int damageScaleIdx    = 2; // 0=50%, 1=75%, 2=100%, 3=125%, 4=150%, 5=175%, 6=200%
            bool grappleFinishers = true;
            bool rearGrabs        = true;
            bool sprintMoves      = true;
            bool counterThrows    = true;
            bool hitstop          = true;
            bool cameraFx         = true;
            bool opgPrompts       = true;
            bool bodyCarry        = true;
            bool npcOpgCombat     = true;
            bool debugLog         = false;
        };

        static constexpr float kDamageScales[7] = { 0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 1.75f, 2.00f };
        static Config gCfg;
        static char gIniPath[MAX_PATH]{};
        static bool gInstalled = false;

        // ---- Utility Helpers ----
        template<class T> static T Rd(const void* p, size_t off)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
        }

        static double NowSec()
        {
            static LARGE_INTEGER freq{};
            if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
            LARGE_INTEGER c{};
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
        }

        static float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
        static float SmoothStep(float x)
        {
            x = Clampf(x, 0.f, 1.f);
            return x * x * (3.f - 2.f * x);
        }

        static float WrapAngle(float rad)
        {
            while (rad > kPi) rad -= 2.0f * kPi;
            while (rad < -kPi) rad += 2.0f * kPi;
            return rad;
        }

        static float LerpAngle(float a, float b, float t)
        {
            return WrapAngle(a + WrapAngle(b - a) * t);
        }

        static void QLerp(const float a[4], const float b[4], float t, float out[4])
        {
            const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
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

        static void QNorm(float q[4])
        {
            const float lenSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
            if (lenSq < 1e-8f) { q[0] = q[1] = q[2] = 0.f; q[3] = 1.f; return; }
            const float inv = 1.f / sqrtf(lenSq);
            for (int i = 0; i < 4; ++i) q[i] *= inv;
        }

        static void QMul(const float a[4], const float b[4], float out[4])
        {
            const float ax = a[0], ay = a[1], az = a[2], aw = a[3];
            const float bx = b[0], by = b[1], bz = b[2], bw = b[3];
            out[0] = aw * bx + ax * bw + ay * bz - az * by;
            out[1] = aw * by - ax * bz + ay * bw + az * bx;
            out[2] = aw * bz + ax * by - ay * bx + az * bw;
            out[3] = aw * bw - ax * bx - ay * by - az * bz;
        }

        static void QConj(const float q[4], float out[4])
        {
            out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
        }

        static void QAxisAngle(float ax, float ay, float az, float rad, float out[4])
        {
            const float half = rad * 0.5f;
            const float s = sinf(half);
            out[0] = ax * s;
            out[1] = ay * s;
            out[2] = az * s;
            out[3] = cosf(half);
        }

        static void QRotVec(const float q[4], const float v[3], float out[3])
        {
            const float qv[4] = { v[0], v[1], v[2], 0.f };
            float qc[4], tmp[4], res[4];
            QConj(q, qc);
            QMul(q, qv, tmp);
            QMul(tmp, qc, res);
            out[0] = res[0]; out[1] = res[1]; out[2] = res[2];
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

        static void* ResolveMaybeHooked(const Func& f)
        {
            if (void* p = Resolve(f)) return p;
            if (DetectBuild() == Build::GogCL492282 && f.gog) {
                uint8_t* raw = reinterpret_cast<uint8_t*>(Base() + f.gog);
                if (raw[0] == 0xE9 || raw[0] == 0xEB || (raw[0] == 0xFF && raw[1] == 0x25)) {
                    return raw; // Already detoured by an earlier sdmod module (e.g. gore.cc / tcguard.cc)
                }
            }
            return nullptr;
        }

        static void InstallActionRequestMatchHook();
        static void InstallRagdollCompUpdateHook();

        static bool ResolveApi()
        {
            if (E.resolved) return E.ok;
            E.resolved = true;
            InstallActionRequestMatchHook();
            InstallRagdollCompUpdateHook();
            E.getAnimComp    = reinterpret_cast<decltype(E.getAnimComp)>(Resolve(kGetAnimComp));
            E.boneIndex      = reinterpret_cast<decltype(E.boneIndex)>(Resolve(kBoneIndex));
            E.getLocal       = reinterpret_cast<decltype(E.getLocal)>(Resolve(kGetLocal));
            E.setLocal       = reinterpret_cast<decltype(E.setLocal)>(Resolve(kSetLocal));
            E.boneWorld      = reinterpret_cast<decltype(E.boneWorld)>(Resolve(kBoneWorld));
            E.setWorldXform  = reinterpret_cast<decltype(E.setWorldXform)>(Resolve(kSetWorldXform));
            E.initRay        = reinterpret_cast<decltype(E.initRay)>(Resolve(kInitRay));
            E.castRay        = reinterpret_cast<decltype(E.castRay)>(Resolve(kCastRay));
            E.findSimObj     = reinterpret_cast<decltype(E.findSimObj)>(Resolve(kFindSimObj));
            E.getCompA       = reinterpret_cast<decltype(E.getCompA)>(Resolve(kGetCompA));
            E.getCompB       = reinterpret_cast<decltype(E.getCompB)>(Resolve(kGetCompB));
            E.applyHealthDmg = reinterpret_cast<decltype(E.applyHealthDmg)>(ResolveMaybeHooked(kApplyHealthDmg));
            E.createFX       = reinterpret_cast<decltype(E.createFX)>(Resolve(kCreateFX));
            E.director       = reinterpret_cast<decltype(E.director)>(Resolve(kDirector));
            E.followCamOrbit = reinterpret_cast<decltype(E.followCamOrbit)>(Resolve(kFollowCamOrbit));
            E.camAddShake    = reinterpret_cast<decltype(E.camAddShake)>(Resolve(kCamAddShake));
            E.tsSetTarget    = reinterpret_cast<decltype(E.tsSetTarget)>(ResolveMaybeHooked(kTsSetTarget));
            E.createAndPlay          = reinterpret_cast<decltype(E.createAndPlay)>(ResolveMaybeHooked(kCreateAndPlay));
            E.getTopScreen           = reinterpret_cast<decltype(E.getTopScreen)>(Resolve(kGetTopScreen));
            E.playActionNode         = reinterpret_cast<decltype(E.playActionNode)>(Resolve(kPlayActionNode));
            E.ragdollAcquire         = reinterpret_cast<decltype(E.ragdollAcquire)>(Resolve(kRagdollAcquire));
            E.ragdollApplyImpulse    = reinterpret_cast<decltype(E.ragdollApplyImpulse)>(Resolve(kRagdollApplyImpulse));
            E.ragdollDeactivate      = reinterpret_cast<decltype(E.ragdollDeactivate)>(Resolve(kRagdollDeactivate));
            E.ragdollFactoryRelease  = reinterpret_cast<decltype(E.ragdollFactoryRelease)>(Resolve(kRagdollFactoryRelease));
            E.handleHitReaction      = reinterpret_cast<decltype(E.handleHitReaction)>(ResolveMaybeHooked(kHandleHitReaction));
            E.hitRecordCtor          = reinterpret_cast<decltype(E.hitRecordCtor)>(Resolve(kHitRecordCtor));
            E.hitRecordDtor          = reinterpret_cast<decltype(E.hitRecordDtor)>(Resolve(kHitRecordDtor));
            E.rbActivate             = reinterpret_cast<decltype(E.rbActivate)>(Resolve(kRbActivate));
            E.rbSetPos               = reinterpret_cast<decltype(E.rbSetPos)>(Resolve(kRbSetPos));
            E.rbSetRot               = reinterpret_cast<decltype(E.rbSetRot)>(Resolve(kRbSetRot));
            E.clearPairedGrapple     = reinterpret_cast<decltype(E.clearPairedGrapple)>(Resolve(kClearPairedGrapple));
            E.vehMeleeDmg            = reinterpret_cast<decltype(E.vehMeleeDmg)>(ResolveMaybeHooked(kVehMeleeDmg));
            E.vehDamageGlass         = reinterpret_cast<decltype(E.vehDamageGlass)>(ResolveMaybeHooked(kVehDamageGlass));
            E.rbApplyLinImp          = reinterpret_cast<decltype(E.rbApplyLinImp)>(ResolveMaybeHooked(kRbApplyLinImp));
            E.rbFracturePart         = reinterpret_cast<decltype(E.rbFracturePart)>(ResolveMaybeHooked(kRbFracturePart));
            E.ok = E.getAnimComp && E.boneIndex && E.getLocal && E.setLocal &&
                   E.setWorldXform && E.findSimObj && E.applyHealthDmg;
            Log("expanded_movesets: engine API %s (pose=%d xform=%d rb=%d dmg=%d ray=%d fx=%d dir=%d cam=%d ts=%d sfx=%d ui=%d rag=%d hrc=%d veh=%d imp=%d frac=%d)",
                E.ok ? "ready" : "unavailable",
                (E.getAnimComp && E.boneIndex && E.getLocal && E.setLocal) ? 1 : 0,
                E.setWorldXform != nullptr ? 1 : 0,
                (E.rbActivate && E.rbSetPos && E.rbSetRot) ? 1 : 0,
                E.applyHealthDmg != nullptr ? 1 : 0,
                (E.initRay && E.castRay) ? 1 : 0,
                E.createFX != nullptr ? 1 : 0,
                E.director != nullptr ? 1 : 0,
                (E.followCamOrbit && E.camAddShake) ? 1 : 0,
                E.tsSetTarget != nullptr ? 1 : 0,
                E.createAndPlay != nullptr ? 1 : 0,
                E.getTopScreen != nullptr ? 1 : 0,
                (E.playActionNode && E.ragdollAcquire && E.ragdollApplyImpulse) ? 1 : 0,
                (E.handleHitReaction && E.hitRecordCtor && E.hitRecordDtor) ? 1 : 0,
                (E.vehMeleeDmg && E.vehDamageGlass) ? 1 : 0,
                E.rbApplyLinImp != nullptr ? 1 : 0,
                E.rbFracturePart != nullptr ? 1 : 0);
            return E.ok;
        }

        // ---- Config Persistence ----
        static void SaveConfig()
        {
            if (!gIniPath[0]) return;
            auto wr = [](const char* key, int val) {
                char buf[32];
                sprintf_s(buf, "%d", val);
                WritePrivateProfileStringA("expanded_movesets", key, buf, gIniPath);
            };
            wr("enabled",           gCfg.enabled ? 1 : 0);
            wr("fighting_style",    gCfg.style);
            wr("damage_scale_idx",  gCfg.damageScaleIdx);
            wr("grapple_finishers", gCfg.grappleFinishers ? 1 : 0);
            wr("rear_grabs",        gCfg.rearGrabs ? 1 : 0);
            wr("sprint_moves",      gCfg.sprintMoves ? 1 : 0);
            wr("counter_throws",    gCfg.counterThrows ? 1 : 0);
            wr("hitstop",           gCfg.hitstop ? 1 : 0);
            wr("camera_fx",         gCfg.cameraFx ? 1 : 0);
            wr("opg_prompts",       gCfg.opgPrompts ? 1 : 0);
            wr("body_carry",        gCfg.bodyCarry ? 1 : 0);
            wr("npc_opg_combat",    gCfg.npcOpgCombat ? 1 : 0);
            wr("debug_log",         gCfg.debugLog ? 1 : 0);
        }

        static void LoadConfig()
        {
            if (!gIniPath[0]) return;
            gCfg.enabled          = GetPrivateProfileIntA("expanded_movesets", "enabled", 1, gIniPath) != 0;
            gCfg.style            = (std::max)(0, (std::min)(2, static_cast<int>(GetPrivateProfileIntA("expanded_movesets", "fighting_style", 0, gIniPath))));
            gCfg.damageScaleIdx   = (std::max)(0, (std::min)(6, static_cast<int>(GetPrivateProfileIntA("expanded_movesets", "damage_scale_idx", 2, gIniPath))));
            gCfg.grappleFinishers = GetPrivateProfileIntA("expanded_movesets", "grapple_finishers", 1, gIniPath) != 0;
            gCfg.rearGrabs        = GetPrivateProfileIntA("expanded_movesets", "rear_grabs", 1, gIniPath) != 0;
            gCfg.sprintMoves      = GetPrivateProfileIntA("expanded_movesets", "sprint_moves", 1, gIniPath) != 0;
            gCfg.counterThrows    = GetPrivateProfileIntA("expanded_movesets", "counter_throws", 1, gIniPath) != 0;
            gCfg.hitstop          = GetPrivateProfileIntA("expanded_movesets", "hitstop", 1, gIniPath) != 0;
            gCfg.cameraFx         = GetPrivateProfileIntA("expanded_movesets", "camera_fx", 1, gIniPath) != 0;
            gCfg.opgPrompts       = GetPrivateProfileIntA("expanded_movesets", "opg_prompts", 1, gIniPath) != 0;
            gCfg.bodyCarry        = GetPrivateProfileIntA("expanded_movesets", "body_carry", 1, gIniPath) != 0;
            gCfg.npcOpgCombat     = GetPrivateProfileIntA("expanded_movesets", "npc_opg_combat", 1, gIniPath) != 0;
            gCfg.debugLog         = GetPrivateProfileIntA("expanded_movesets", "debug_log", 0, gIniPath) != 0;
        }

        static void ResetDefaults()
        {
            gCfg.enabled          = true;
            gCfg.style            = STYLE_BALANCED;
            gCfg.damageScaleIdx   = 2;
            gCfg.grappleFinishers = true;
            gCfg.rearGrabs        = true;
            gCfg.sprintMoves      = true;
            gCfg.counterThrows    = true;
            gCfg.hitstop          = true;
            gCfg.cameraFx         = true;
            gCfg.opgPrompts       = true;
            gCfg.bodyCarry        = true;
            gCfg.npcOpgCombat     = true;
            gCfg.debugLog         = false;
            SaveConfig();
        }

        static float DamageScale()
        {
            return kDamageScales[(std::max)(0, (std::min)(6, gCfg.damageScaleIdx))];
        }

        // ---- Engine Object Helpers ----
        static void* LocalPlayer()
        {
            return *reinterpret_cast<void**>(Base() + kLocalPlayer);
        }

        static uint32_t SimUidOf(void* so)
        {
            return so ? Rd<uint32_t>(so, 0x48) : 0u;
        }

        static bool IsCharacterSimObject(void* so)
        {
            if (!so) return false;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            return (flags & 0x4000u) != 0 && (flags & 0x0002u) == 0;
        }

        static uint8_t* HealthCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 6) return nullptr;
            uint8_t* h = Rd<uint8_t*>(tbl, 0x60);
            if (!h || (Rd<uint32_t>(h, 0x18) & 0xFE000000u) != 0xAA000000u) return nullptr;
            return h;
        }

        static uint8_t* AnyHealthCompOf(void* so)
        {
            if (!so) return nullptr;
            if (uint8_t* h = HealthCompOf(so)) return h;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count == 0u || count > 256u) return nullptr;
            const uint32_t limit = (std::min)(count, 64u);
            for (uint32_t i = 0; i < limit; ++i) {
                uint8_t* c = Rd<uint8_t*>(tbl, static_cast<size_t>(i) * 0x10u);
                if (c && reinterpret_cast<uintptr_t>(c) > 0x10000u &&
                    (Rd<uint32_t>(c, 0x18) & 0xFE000000u) == 0xAA000000u) {
                    return c;
                }
            }
            return nullptr;
        }

        static void* VehicleEffectsCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            if (flags & 0x0002u) return nullptr;
            const uint32_t uid = *reinterpret_cast<const uint32_t*>(Base() + kVehicleEffectsCompUid);
            if (uid != 0xFFFFFFFFu) {
                auto get = ((flags & 0xF000u) && E.getCompA) ? E.getCompA : E.getCompB;
                if (get) return get(so, uid);
            }
            return nullptr;
        }

        static bool IsLivingCharacter(void* so)
        {
            uint8_t* h = HealthCompOf(so);
            return h && Rd<float>(h, 0x54) > 0.f;
        }

        static float HealthOf(void* so)
        {
            uint8_t* h = HealthCompOf(so);
            return h ? Rd<float>(h, 0x54) : 0.f;
        }

        static float HealthFractionOf(void* so)
        {
            uint8_t* h = HealthCompOf(so);
            if (!h) return 0.f;
            const float cur = Rd<float>(h, 0x54);
            const float mx  = Rd<float>(h, 0x5C);
            return (mx > 1.f) ? Clampf(cur / mx, 0.f, 1.f) : Clampf(cur / 100.f, 0.f, 1.f);
        }

        static void* FindSimObj(uint32_t uid)
        {
            if (!uid || !E.findSimObj) return nullptr;
            return E.findSimObj(reinterpret_cast<void*>(Base() + kSimObjectManager), uid);
        }

        static uint8_t* TransformNodeOf(void* so)
        {
            return so ? Rd<uint8_t*>(so, kSimObjectTransform) : nullptr;
        }

        static bool GetWorldMatrix(void* so, qMatrix44& out)
        {
            uint8_t* tn = TransformNodeOf(so);
            if (!tn) return false;
            out = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            return true;
        }

        static bool GetPos(void* so, float out[3])
        {
            qMatrix44 m{};
            if (!GetWorldMatrix(so, m)) return false;
            out[0] = m.m[3][0]; out[1] = m.m[3][1]; out[2] = m.m[3][2];
            return true;
        }

        static float GetYaw(void* so)
        {
            qMatrix44 m{};
            if (!GetWorldMatrix(so, m)) return 0.f;
            return atan2f(m.m[0][1], m.m[0][0]);
        }

        static void* CreatureOf(void* so)
        {
            if (!so || !E.getAnimComp) return nullptr;
            void* anim = E.getAnimComp(so);
            return anim ? Rd<void*>(anim, 0x98) : nullptr;
        }

        static void* ActionControllerOf(void* so)
        {
            if (!so) return nullptr;
            uint8_t* comps = Rd<uint8_t*>(so, 0x68);
            uint8_t* tree = comps ? Rd<uint8_t*>(comps, 0x70) : nullptr;
            return tree ? static_cast<void*>(tree + 0xC0) : nullptr;
        }

        static uint8_t* CharControllerOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* comps = Rd<uint8_t*>(so, 0x68);
            if (!comps || count <= 21) return nullptr;
            return Rd<uint8_t*>(comps, 0x150);
        }

        static uint8_t* HitReactCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 15) return nullptr;
            return Rd<uint8_t*>(tbl, 0xF0);
        }

        static uint8_t* CharPhysCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 27) return nullptr;
            return Rd<uint8_t*>(tbl, 0x1B0);
        }

        static uint8_t* RagdollCompOf(void* so)
        {
            if (!so) return nullptr;
            const uint32_t count = Rd<uint32_t>(so, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
            if (!tbl || count <= 42) return nullptr;
            return Rd<uint8_t*>(tbl, 0x2A0);
        }

        static uint8_t* TargetingSystemOf(void* so)
        {
            if (!so) return nullptr;
            const uint16_t flags = Rd<uint16_t>(so, 0x4C);
            uint8_t* comp = nullptr;
            if (flags & 0xC000u) {
                uint8_t* arr = Rd<uint8_t*>(so, 0x68);
                if (arr) comp = Rd<uint8_t*>(arr, 0x140);
            } else if (E.getCompB) {
                const uint32_t uid = *reinterpret_cast<const uint32_t*>(Base() + kTargetingCompUid);
                if (uid != 0xFFFFFFFFu) comp = E.getCompB(so, uid);
            }
            if (!comp) return nullptr;
            auto* vtbl = Rd<void**>(comp, 0);
            if (!vtbl || !vtbl[0x78 / 8]) return nullptr;
            using V_t = uint8_t*(__fastcall*)(void*);
            return reinterpret_cast<V_t>(vtbl[0x78 / 8])(comp);
        }

        static void* TargetOf(void* so, uint32_t type)
        {
            uint8_t* ts = TargetingSystemOf(so);
            if (!ts) return nullptr;
            uint8_t* map = Rd<uint8_t*>(ts, 0x60);
            uint8_t* ents = Rd<uint8_t*>(ts, 0x58);
            if (!map || !ents) return nullptr;
            const uint8_t i = map[8 + type];
            return i ? Rd<void*>(ents, static_cast<size_t>(i) * 0x38u + 0x28u) : nullptr;
        }

        static void* OccupiedVehicle(void* so)
        {
            if (!so) return nullptr;
            const uint16_t f = Rd<uint16_t>(so, 0x4C);
            uint8_t* occ = nullptr;
            if (f & 0x4000u) {
                uint8_t* table = Rd<uint8_t*>(so, 0x68);
                occ = table ? Rd<uint8_t*>(table, 0x2C0) : nullptr;
            } else {
                auto get = ((f & 0xF000u) && E.getCompA) ? E.getCompA : E.getCompB;
                occ = get ? get(so, kCharacterOccupantType) : nullptr;
            }
            return occ ? Rd<void*>(occ, 0x78) : nullptr;
        }

        static bool InVehicle(void* so)
        {
            // CRITICAL: Only check CharacterOccupantComponent (+0x78) for actually being seated in a vehicle!
            // NEVER check TargetOf(so, kTargetVehicle /* 28 */): eTARGET_TYPE_VEHICLE is populated with the
            // nearest street/parked car whenever Wei steps outside onto the street, which disabled the moveset!
            return OccupiedVehicle(so) != nullptr;
        }

        static bool HasEquippedWeapon(void* so)
        {
            return TargetOf(so, kTargetEquipped) != nullptr;
        }

        static bool GetBoneWorldPos(void* creature, int boneIdx, float posOut[3])
        {
            if (!creature || boneIdx < 0 || !E.boneWorld || !Rd<void*>(creature, 0x1E8)) return false;
            alignas(16) float mat[16]{};
            E.boneWorld(static_cast<uint8_t*>(creature) + 0xF0, boneIdx, mat);
            posOut[0] = mat[12];
            posOut[1] = mat[13];
            posOut[2] = mat[14];
            return true;
        }

        static bool CastRayIgnore2(const float from[3], const float to[3], void* ignoreA, void* ignoreB, float* fracOut = nullptr)
        {
            if (!E.initRay || !E.castRay) return false;
            void* physics = *reinterpret_cast<void**>(Base() + kPhysicsSystem);
            if (!physics) return false;
            alignas(16) uint8_t ray[0x120]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.f;
            for (size_t off : { 0x44u, 0x50u, 0x98u })
                *reinterpret_cast<uint32_t*>(ray + off) = UINT32_MAX;
            E.initRay(ray, from, to, 19);
            if (!E.castRay(physics, ray)) return false;
            if (ignoreA || ignoreB) {
                void* rigid = Rd<void*>(ray, 0xB8);
                void* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
                void* comp = data ? Rd<void*>(data, 0x18) : nullptr;
                void* target = comp ? Rd<void*>(comp, 0x28) : nullptr;
                if (target && (target == ignoreA || target == ignoreB)) return false;
            }
            if (fracOut) *fracOut = Clampf(Rd<float>(ray, 0xB4), 0.f, 1.f);
            return true;
        }

        static bool CastRay(const float from[3], const float to[3], void* ignore, float* fracOut = nullptr)
        {
            return CastRayIgnore2(from, to, ignore, nullptr, fracOut);
        }

        static bool GroundZ(const float at[3], void* ignore, float& outZ)
        {
            const float from[3] = { at[0], at[1], at[2] + 0.9f };
            const float to[3]   = { at[0], at[1], at[2] - 3.5f };
            float frac = 1.f;
            if (!CastRay(from, to, ignore, &frac)) return false;
            outZ = from[2] + (to[2] - from[2]) * frac;
            return true;
        }

        static void SetWorldPosYaw(void* so, const float pos[3], float yaw)
        {
            uint8_t* tn = TransformNodeOf(so);
            if (!tn || !E.setWorldXform) return;
            const qMatrix44 prev = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            const float prevYaw = atan2f(prev.m[0][1], prev.m[0][0]);
            const float dPos2 = (pos[0] - prev.m[3][0]) * (pos[0] - prev.m[3][0]) +
                                (pos[1] - prev.m[3][1]) * (pos[1] - prev.m[3][1]) +
                                (pos[2] - prev.m[3][2]) * (pos[2] - prev.m[3][2]);
            const float dYaw  = fabsf(WrapAngle(yaw - prevYaw));

            const float c = cosf(yaw), s = sinf(yaw);
            qMatrix44 m{};
            m.m[0][0] = c;   m.m[0][1] = s;   m.m[0][2] = 0.f; m.m[0][3] = 0.f;
            m.m[1][0] = -s;  m.m[1][1] = c;   m.m[1][2] = 0.f; m.m[1][3] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f; m.m[2][3] = 0.f;
            m.m[3][0] = pos[0]; m.m[3][1] = pos[1]; m.m[3][2] = pos[2]; m.m[3][3] = 1.f;
            E.setWorldXform(tn, &m);

            // Sync Havok hkpRigidBody only when transform meaningfully changed (avoids broadphase AABB thrashing on slams/hitstop!)
            if (E.rbActivate && E.rbSetPos && E.rbSetRot && (dPos2 > (0.015f * 0.015f) || dYaw > 0.015f)) {
                uint8_t* cpc = CharPhysCompOf(so);
                uint8_t* proxy = cpc ? Rd<uint8_t*>(cpc, 0x1B0) : nullptr;
                void* rb = (proxy && reinterpret_cast<uintptr_t>(proxy) > 0x10000u)
                           ? Rd<void*>(proxy, 0x20) : nullptr;
                if (rb && reinterpret_cast<uintptr_t>(rb) > 0x10000u && Rd<void*>(rb, 0x128) != nullptr) {
                    alignas(16) float p4[4] = { pos[0], pos[1], pos[2], 0.f };
                    alignas(16) float q4[4] = { 0.f, 0.f, sinf(yaw * 0.5f), cosf(yaw * 0.5f) };
                    E.rbActivate(rb);
                    E.rbSetPos(rb, p4);
                    E.rbSetRot(rb, q4);
                }
            }
        }

        static void SmoothTurnActor(void* so, float wantYaw, float dt, float maxDegPerSec = 540.f)
        {
            uint8_t* tn = TransformNodeOf(so);
            if (!tn || !E.setWorldXform) return;
            qMatrix44 m = *reinterpret_cast<const qMatrix44*>(tn + kTransformWorld);
            const float curYaw = atan2f(m.m[0][1], m.m[0][0]);
            const float diff = WrapAngle(wantYaw - curYaw);
            const float step = Clampf(dt, 0.001f, 0.1f) * maxDegPerSec * kDeg2Rad;
            const float ny = (fabsf(diff) < 0.015f) ? wantYaw : WrapAngle(curYaw + Clampf(diff, -step, step));
            const float c = cosf(ny), s = sinf(ny);
            m.m[0][0] = c;   m.m[0][1] = s;   m.m[0][2] = 0.f;
            m.m[1][0] = -s;  m.m[1][1] = c;   m.m[1][2] = 0.f;
            m.m[2][0] = 0.f; m.m[2][1] = 0.f; m.m[2][2] = 1.f;
            E.setWorldXform(tn, &m);

            // Sync Havok hkpRigidBody rotation too so PostPhysicsUpdate (0x47E3E2) NEVER snaps yaw back!
            if (E.rbActivate && E.rbSetRot) {
                uint8_t* cpc = CharPhysCompOf(so);
                uint8_t* proxy = cpc ? Rd<uint8_t*>(cpc, 0x1B0) : nullptr;
                void* rb = (proxy && reinterpret_cast<uintptr_t>(proxy) > 0x10000u)
                           ? Rd<void*>(proxy, 0x20) : nullptr;
                if (rb && reinterpret_cast<uintptr_t>(rb) > 0x10000u && Rd<void*>(rb, 0x128) != nullptr) {
                    alignas(16) float q4[4] = { 0.f, 0.f, sinf(ny * 0.5f), cosf(ny * 0.5f) };
                    E.rbActivate(rb);
                    E.rbSetRot(rb, q4);
                }
            }
        }

        static inline void RecomputeIntentionMask(uint8_t* intention)
        {
            if (!intention) return;
            const uint64_t* words = reinterpret_cast<const uint64_t*>(intention + 0xB0);
            uint64_t mask = 0ULL;
            for (int i = 0; i < 9; ++i) mask |= words[i];
            *reinterpret_cast<uint64_t*>(intention + 0xA8) = mask;
        }

        static void ClearIntention(uint8_t* intention)
        {
            if (!intention) return;
            float* motion = reinterpret_cast<float*>(intention);
            for (size_t off : { 0u, 4u }) {
                motion[off] = 0.f;
                motion[off + 1] = 0.f;
                motion[off + 2] = 0.f;
                motion[off + 3] = 0.f;
            }
            intention[0x20] = intention[0x3C] = intention[0x4C] = 0;
            memset(intention + 0xA4, 0, sizeof(uint32_t));
            *reinterpret_cast<uint64_t*>(intention + 0xA8) = 0ULL;
            memset(intention + 0xB0, 0, 9 * sizeof(uint64_t));
            memset(intention + 0xF8, 0, 548);
        }

        static inline bool TestIntentionBit(const uint8_t* intention, uint32_t bit)
        {
            if (!intention || bit >= 548u) return false;
            const uint64_t* words = reinterpret_cast<const uint64_t*>(intention + 0xB0);
            return (words[bit >> 6] & (1ULL << (bit & 63u))) != 0;
        }

        static inline void ClearIntentionBit(uint8_t* intention, uint32_t bit)
        {
            if (!intention || bit >= 548u) return;
            uint64_t* words = reinterpret_cast<uint64_t*>(intention + 0xB0);
            words[bit >> 6] &= ~(1ULL << (bit & 63u));
            intention[0xF8 + bit] = 0;
        }

        // Suppresses stock HumanDriver unarmed melee/counter/focus bits without touching movement,
        // Weapon(17), Pickup(149), VehicleEnter(9), Jump(10), Sprint(55), or Freerun(58).
        // Grab(8), Action(7), and POI_Use(144) are gated dynamically so car hijacking, vehicle entry,
        // ground weapon pickups, and world POIs ALWAYS work cleanly!
        static void ClearUnarmedCombatBits(uint8_t* intention, bool clearAction, bool clearPoiUse, bool clearGrab)
        {
            if (!intention) return;
            static constexpr uint32_t kUnarmedCombatBits[] = {
                15u, 16u,                                   // Attack, Attack2 (NEVER block Weapon 17 or Pickup 149!)
                27u, 28u,                                   // RunningAttack, MidRangeAttack
                32u, 34u, 35u, 36u, 37u,                    // Block, BlockShove, StrikeCounter, FailedCounter, BurstCounter
                38u, 39u, 40u, 41u, 42u,                    // Grapple, GrappleStrike, GroundGrapple, GrappleTackleAttempt, GrappleBreak
                44u,                                        // EvadeAttack
                60u, 61u,                                   // Focus, Focus_Lock
                87u, 88u, 99u,                              // FirePartial, Fire, StrikeRelease
                100u, 101u, 102u, 103u,                     // GrappleDownUp..RightLeft
                134u, 135u,                                 // Guard, GrabAndHold
                345u, 346u, 347u,                           // Raw_Focus*
                418u                                        // SuckerPunch
            };
            for (uint32_t b : kUnarmedCombatBits) ClearIntentionBit(intention, b);
            if (clearGrab)   ClearIntentionBit(intention, 8u);   // Grab
            if (clearAction) ClearIntentionBit(intention, 7u);   // Action
            if (clearPoiUse) ClearIntentionBit(intention, 144u); // POI_Use
            RecomputeIntentionMask(intention);
        }

        static void* ActorAudioEntityOf(void* so)
        {
            if (!so) return nullptr;
            uint8_t* o = static_cast<uint8_t*>(so);
            const uint32_t n = Rd<uint32_t>(o, 0x60);
            uint8_t* tbl = Rd<uint8_t*>(o, 0x68);
            if (!tbl || n <= 40) return nullptr;
            uint8_t* comp = Rd<uint8_t*>(tbl, 40u * 0x10u);
            if (!comp) return nullptr;
            const uint32_t t = Rd<uint32_t>(comp, 0x18);
            if ((t & 0xFE000000u) != 0xD2000000u || !(t & 1u)) return nullptr;
            return comp + kActorEntityOff;
        }

        static void PlayCombatSfx(void* actor, uint32_t eventId)
        {
            if (!eventId || !E.createAndPlay) return;
            if (void* ent = ActorAudioEntityOf(actor)) {
                if (E.createAndPlay(ent, eventId, nullptr, 0, nullptr)) return;
            }
            void* tido = *reinterpret_cast<void**>(Base() + kTiDoInstance);
            if (tido) E.createAndPlay(tido, eventId, nullptr, 0, nullptr);
        }

        static bool IsModalUiScreenOpen()
        {
            if (IsModMenuActive() || PauseMenuOpen() || IncheonIntroActive()) return true;
            if (!E.getTopScreen) return false;
            void* mgr = *reinterpret_cast<void**>(Base() + kUIScreenManagerPtr);
            auto* screen = mgr ? static_cast<const uint8_t*>(E.getTopScreen(mgr)) : nullptr;
            if (!screen) return false;
            const char* name = reinterpret_cast<const char*>(screen) + 0x18;
            static constexpr const char* kModalPrefixes[] = {
                "Pause", "Options", "WorldMap", "MainMenu", "Splash", "Loading",
                "Dialog", "Wardrobe", "Garage", "Shop", "Purchase", "Upgrade",
                "SocialHub", "SaveLoad", "Phone", "Hacking", "LockPick", "Karaoke",
                "UIHKScreenPause", "UIHKScreenOptions", "UIHKScreenWorldMap",
                "UIHKScreenMainMenu", "UIHKScreenDialog", "UIHKScreenShop",
                "UIHKScreenWardrobe", "UIHKScreenGarage", "UIHKScreenUpgrade",
                "UIHKScreenSaveLoad", "UIHKScreenSocialHub", "UIHKScreenPhone"
            };
            for (const char* pfx : kModalPrefixes) {
                if (_strnicmp(name, pfx, strlen(pfx)) == 0) return true;
            }
            return false;
        }

        static bool GetCameraForward2D(float outFwd[2], float outRight[2])
        {
            if (!E.director) return false;
            uint8_t* d = E.director();
            uint8_t* bcam = d ? Rd<uint8_t*>(d, 0x50) : nullptr;
            if (!bcam) return false;
            const float* m = reinterpret_cast<const float*>(bcam + 0x50 + 0x80);
            float fx = -m[8], fy = -m[9];
            const float len = std::hypot(fx, fy);
            if (len < 1e-4f) return false;
            fx /= len; fy /= len;
            outFwd[0] = fx; outFwd[1] = fy;
            // In SD (+X fwd, +Y left, +Z up), right = forward x up = (fy, -fx)
            outRight[0] = fy; outRight[1] = -fx;
            return true;
        }

        // Verified UFG::Camera projection (Camera::SetViewProjection 0xBA790 / vehweapon.cc:1301-1305)
        static bool ProjectWorldToNormScreen(const float P[3], float& outNormX, float& outNormY,
            float* outCamRight2D = nullptr, float* outCamFwd2D = nullptr)
        {
            if (!E.director) return false;
            uint8_t* dir = E.director();
            uint8_t* baseCam = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;
            if (!baseCam) return false;
            const float* t = reinterpret_cast<const float*>(baseCam + 0x50 + 0x80);
            const float* proj = t + 16;
            const float lensX = fabsf(proj[0]);
            const float lensY = fabsf(proj[5]);
            if (lensX < 1e-4f || lensY < 1e-4f) return false;

            const float rel[3] = { P[0] - t[12], P[1] - t[13], P[2] - t[14] };
            const float depth  = -(rel[0] * t[8] + rel[1] * t[9] + rel[2] * t[10]);
            if (depth <= 0.15f) return false;
            const float vx = rel[0] * t[0] + rel[1] * t[1] + rel[2] * t[2];
            const float vy = rel[0] * t[4] + rel[1] * t[5] + rel[2] * t[6];
            outNormX = (vx * lensX / depth) * 0.5f + 0.5f;
            outNormY = 0.5f - (vy * lensY / depth) * 0.5f;

            if (outCamRight2D) {
                float rx = t[0], ry = t[1];
                const float rlen = std::hypot(rx, ry);
                if (rlen > 1e-4f) { outCamRight2D[0] = rx / rlen; outCamRight2D[1] = ry / rlen; }
                else { outCamRight2D[0] = 1.f; outCamRight2D[1] = 0.f; }
            }
            if (outCamFwd2D) {
                float fx = -t[8], fy = -t[9];
                const float flen = std::hypot(fx, fy);
                if (flen > 1e-4f) { outCamFwd2D[0] = fx / flen; outCamFwd2D[1] = fy / flen; }
                else { outCamFwd2D[0] = 0.f; outCamFwd2D[1] = 1.f; }
            }
            return true;
        }

        // ---- 1. SDEM v2 Binary Clip Bank ----
        struct Clip
        {
            std::string name;
            float fps = 30.f;
            uint32_t numFrames = 0;
            uint32_t numBones = 0;
            uint32_t flags = 0;
            float impactNorm = 0.45f;
            float cancelNorm = 0.72f;
            float duration = 0.f;
            std::vector<uint32_t> boneHashes;
            std::vector<emfmt::TrajSample> traj;
            std::vector<emfmt::BoneSample> samples;
        };

        static std::vector<Clip> gClips;
        static std::unordered_map<std::string, int> gClipMap;
        static uint32_t gHashPelvis = 0;
        static uint32_t gHashSpine = 0;
        static uint32_t gHashSpine1 = 0;
        static uint32_t gHashSpine2 = 0;
        static uint32_t gHashSpine3 = 0;
        static uint32_t gHashNeck = 0;
        static uint32_t gHashHead = 0;
        static uint32_t gHashLClavicle = 0;
        static uint32_t gHashRClavicle = 0;
        static uint32_t gHashLUpperArm = 0;
        static uint32_t gHashLForearm = 0;
        static uint32_t gHashLHand = 0;
        static uint32_t gHashRUpperArm = 0;
        static uint32_t gHashRForearm = 0;
        static uint32_t gHashRHand = 0;
        static uint32_t gHashLThigh = 0;
        static uint32_t gHashLCalf = 0;
        static uint32_t gHashLFoot = 0;
        static uint32_t gHashRThigh = 0;
        static uint32_t gHashRCalf = 0;
        static uint32_t gHashRFoot = 0;

        static int FindClip(const char* name)
        {
            if (!name || !*name) return -1;
            auto it = gClipMap.find(name);
            return (it != gClipMap.end()) ? it->second : -1;
        }

        static bool LoadClipBankFile(const std::string& path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return false;

            emfmt::FileHeader hdr{};
            f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
            if (!f || memcmp(hdr.magic, emfmt::kMagic, 4) != 0 ||
                hdr.version != emfmt::kVersion || hdr.numClips == 0 || hdr.numClips > emfmt::kMaxClips) {
                Log("expanded_movesets: invalid SDEM header in %s (ver=%u clips=%u)",
                    path.c_str(), hdr.version, hdr.numClips);
                return false;
            }

            std::vector<Clip> loaded;
            loaded.reserve(hdr.numClips);

            for (uint32_t i = 0; i < hdr.numClips; ++i) {
                emfmt::ClipHeader ch{};
                f.read(reinterpret_cast<char*>(&ch), sizeof(ch));
                if (!f) break;
                if (ch.numFrames == 0 || ch.numFrames > emfmt::kMaxFrames ||
                    ch.numBones == 0 || ch.numBones > emfmt::kMaxBones ||
                    !(ch.fps > 0.f && ch.fps <= 240.f)) {
                    Log("expanded_movesets: bad clip #%u header in %s (frames=%u bones=%u fps=%.2f)",
                        i, path.c_str(), ch.numFrames, ch.numBones, ch.fps);
                    break;
                }

                Clip c;
                char nm[41]{};
                memcpy(nm, ch.name, 40);
                nm[40] = '\0';
                c.name       = nm;
                c.fps        = ch.fps;
                c.numFrames  = ch.numFrames;
                c.numBones   = ch.numBones;
                c.flags      = ch.flags;
                c.impactNorm = Clampf(ch.impactNorm, 0.f, 1.f);
                c.cancelNorm = Clampf(ch.cancelNorm, 0.f, 1.f);
                c.duration   = (ch.numFrames > 1) ? (static_cast<float>(ch.numFrames - 1) / ch.fps) : (1.f / ch.fps);

                c.boneHashes.resize(ch.numBones);
                f.read(reinterpret_cast<char*>(c.boneHashes.data()),
                       static_cast<std::streamsize>(ch.numBones) * sizeof(uint32_t));

                c.traj.resize(ch.numFrames);
                f.read(reinterpret_cast<char*>(c.traj.data()),
                       static_cast<std::streamsize>(ch.numFrames) * sizeof(emfmt::TrajSample));

                const size_t totalSamples = static_cast<size_t>(ch.numFrames) * ch.numBones;
                c.samples.resize(totalSamples);
                f.read(reinterpret_cast<char*>(c.samples.data()),
                       static_cast<std::streamsize>(totalSamples) * sizeof(emfmt::BoneSample));

                if (!f) {
                    Log("expanded_movesets: truncated clip #%u (%s) in %s", i, c.name.c_str(), path.c_str());
                    break;
                }
                loaded.push_back(std::move(c));
            }

            if (loaded.empty()) return false;
            gClips = std::move(loaded);
            gClipMap.clear();
            for (int i = 0; i < static_cast<int>(gClips.size()); ++i) {
                gClipMap[gClips[i].name] = i;
            }
            Log("expanded_movesets: loaded %zu SDEM v2 clip(s) from %s", gClips.size(), path.c_str());
            return true;
        }

        static emfmt::TrajSample SampleTraj(const Clip& c, float timeSec)
        {
            emfmt::TrajSample out{};
            if (c.traj.empty()) return out;
            if (c.numFrames <= 1 || c.duration <= 1e-4f) return c.traj[0];
            const float fpos = Clampf(timeSec, 0.f, c.duration) * c.fps;
            const uint32_t f0 = (std::min)(static_cast<uint32_t>(floorf(fpos)), c.numFrames - 1);
            const uint32_t f1 = (f0 + 1 < c.numFrames) ? (f0 + 1) : f0;
            const float a = Clampf(fpos - floorf(fpos), 0.f, 1.f);
            const auto& s0 = c.traj[f0];
            const auto& s1 = c.traj[f1];
            out.pos[0] = s0.pos[0] + (s1.pos[0] - s0.pos[0]) * a;
            out.pos[1] = s0.pos[1] + (s1.pos[1] - s0.pos[1]) * a;
            out.pos[2] = s0.pos[2] + (s1.pos[2] - s0.pos[2]) * a;
            out.yaw    = LerpAngle(s0.yaw, s1.yaw, a);
            return out;
        }

        // ---- 2. World Actor Tracker (populated from HookEscortPhysics / HookEscortLocomotion) ----
        struct TrackedActor
        {
            uint32_t uid = 0;
            double seenAt = -100.0;
        };
        static SRWLOCK gActorsLock = SRWLOCK_INIT;
        static TrackedActor gWorldActors[128]{};
        static TrackedActor gCorpseActors[64]{};
        static std::atomic<double> gSimNow{ 0.0 };

        static void TrackWorldActor(void* actor)
        {
            if (!actor || actor == LocalPlayer() || !IsCharacterSimObject(actor)) return;
            const uint32_t uid = SimUidOf(actor);
            if (!uid) return;
            const bool living = IsLivingCharacter(actor);
            const double now = gSimNow.load(std::memory_order_relaxed);
            AcquireSRWLockExclusive(&gActorsLock);
            if (living) {
                int emptyIdx = -1, oldestIdx = 0;
                double oldestT = 1e18;
                for (int i = 0; i < 128; ++i) {
                    if (gWorldActors[i].uid == uid) {
                        gWorldActors[i].seenAt = now;
                        ReleaseSRWLockExclusive(&gActorsLock);
                        return;
                    }
                    if (gWorldActors[i].uid == 0 && emptyIdx < 0) emptyIdx = i;
                    if (gWorldActors[i].seenAt < oldestT) { oldestT = gWorldActors[i].seenAt; oldestIdx = i; }
                }
                const int slot = (emptyIdx >= 0) ? emptyIdx : oldestIdx;
                gWorldActors[slot] = { uid, now };
            } else {
                int emptyIdx = -1, oldestIdx = 0;
                double oldestT = 1e18;
                for (int i = 0; i < 64; ++i) {
                    if (gCorpseActors[i].uid == uid) {
                        gCorpseActors[i].seenAt = now;
                        ReleaseSRWLockExclusive(&gActorsLock);
                        return;
                    }
                    if (gCorpseActors[i].uid == 0 && emptyIdx < 0) emptyIdx = i;
                    if (gCorpseActors[i].seenAt < oldestT) { oldestT = gCorpseActors[i].seenAt; oldestIdx = i; }
                }
                const int slot = (emptyIdx >= 0) ? emptyIdx : oldestIdx;
                gCorpseActors[slot] = { uid, now };
            }
            ReleaseSRWLockExclusive(&gActorsLock);
        }

        // ---- 3. Input Tracking & 380ms Hitstop-Safe Input Buffer ----
        enum class Action : uint8_t
        {
            None = 0,
            LightAttack,
            HeavyAttack,
            Grapple,
            Counter,
            Throw,
            Struggle,
            ClinchSpin,
            ClinchRelease,
            RearPunch,
        };

        struct BufferedAction
        {
            Action action = Action::None;
            double expiresAt = 0.0;
            float relFwd = 0.f;
            float relRight = 0.f;
            bool sprinting = false;
        };

        // Raw WndProc edges recorded asynchronously by ExpandedMovesetsOnInput
        struct RawInputEdges
        {
            std::atomic<bool> lmbDown{ false };
            std::atomic<bool> lmbPressed{ false };
            std::atomic<bool> lmbReleased{ false };
            std::atomic<bool> rmbDown{ false };
            std::atomic<bool> rmbPressed{ false };
            std::atomic<bool> rmbSwallowed{ false };
            std::atomic<bool> grapplePressed{ false };
            std::atomic<bool> fSwallowed{ false };
            std::atomic<bool> heavyPressed{ false };
            std::atomic<bool> throwPressed{ false };
            std::atomic<bool> strugglePressed{ false };
            std::atomic<bool> cPressed{ false };
            std::atomic<bool> vPressed{ false };
            std::atomic<bool> ePressed{ false };
            std::atomic<bool> gPressed{ false };
            std::atomic<bool> qSwallowed{ false };
            std::atomic<bool> vSwallowed{ false };
            std::atomic<bool> rSwallowed{ false };
            std::atomic<bool> cSwallowed{ false };
            std::atomic<bool> eSwallowed{ false };
            std::atomic<bool> gSwallowed{ false };
            std::atomic<bool> spaceSwallowed{ false };
            std::atomic<bool> shiftSwallowed{ false };
            std::atomic<bool> xbtn1Swallowed{ false };
            std::atomic<bool> hadWndProcMouse{ false };
        };
        static RawInputEdges gRawIn;

        // Native Intention combat bits sampled inside Intention::operator= / ActionController::Update
        // (before clearing) so Raw Mouse Input, custom keybinds, and Gamepads all drive Expanded Movesets.
        struct IntentionInputEdges
        {
            std::atomic<bool> attackDown{ false };
            std::atomic<bool> attackPressed{ false };
            std::atomic<bool> attackReleased{ false };
            std::atomic<bool> grapplePressed{ false };
            std::atomic<bool> counterPressed{ false };
            bool prevAttack = false;
            bool prevGrapple = false;
            bool prevCounter = false;
        };
        static IntentionInputEdges gIntentionIn;

        // Published per-frame by ExpandedMovesetsFrame() for WndProc, ActionRequestCondition::Match,
        // Intention::operator=, & ActionController hooks
        static std::atomic<bool> gPlayerMovesetActive{ false };
        static std::atomic<bool> gNearGrappleTarget{ false };
        static std::atomic<bool> gNearGrappleNpc{ false };
        static std::atomic<bool> gNearCounterTarget{ false };
        static std::atomic<bool> gHasPickupTarget{ false };
        static std::atomic<bool> gHasWorldInteractTarget{ false };
        static std::atomic<bool> gNearVehicleEnter{ false };
        static std::atomic<bool> gPlayerInMove{ false };
        static std::atomic<bool> gPlayerInClinch{ false };
        static std::atomic<bool> gPlayerCarrying{ false };
        static std::atomic<bool> gNearCarryCorpse{ false };
        static std::atomic<uint32_t> gCarrySuspendedUid{ 0 };
        static std::atomic<void*> gCarryCorpseCreature{ nullptr };
        static std::atomic<uint64_t> gPoseFrameId{ 0 };
        static std::atomic<uint64_t> gCarryPoseAppliedFrame{ 0 };
        static std::atomic<bool> gPlayerFullIntentionLock{ false };
        static constexpr size_t kMaxNpcFighters = 6;
        static std::atomic<uint32_t> gActiveOpgNpcUids[kMaxNpcFighters]{};
        static std::atomic<bool> gCombatHudActive{ false };
        static std::atomic<bool> gUsingGamepad{ false };
        static std::atomic<bool> gFilterIntentionActive{ false };
        static std::atomic<bool> gLockOnHeld{ false };
        static std::atomic<bool> gWantFacingOverride{ false };
        static std::atomic<float> gWantFacingYaw{ 0.f };
        static uint32_t gLockedTargetUid = 0;

        static inline bool ShouldBlockGrab()
        {
            if (gPlayerInClinch.load(std::memory_order_acquire) ||
                gPlayerCarrying.load(std::memory_order_acquire) ||
                gPlayerInMove.load(std::memory_order_acquire)) return true;
            // F is Grapple whenever a standing NPC is in reach or RMB Lock-On is held;
            // NEVER disable F grapple because a sidewalk prop/door/dropped cash is nearby!
            // Vehicle hijacking/entering still works cleanly when no grapple NPC has priority.
            return gLockOnHeld.load(std::memory_order_acquire) ||
                   gNearGrappleNpc.load(std::memory_order_acquire);
        }

        static inline bool ShouldBlockAction()
        {
            if (gPlayerCarrying.load(std::memory_order_acquire)) return true;
            const bool wantBlock = gLockOnHeld.load(std::memory_order_acquire) ||
                                   gPlayerInMove.load(std::memory_order_acquire) ||
                                   gNearCounterTarget.load(std::memory_order_acquire);
            const bool worldPriority = gNearVehicleEnter.load(std::memory_order_acquire) ||
                                       gHasWorldInteractTarget.load(std::memory_order_acquire) ||
                                       gHasPickupTarget.load(std::memory_order_acquire);
            return wantBlock && !worldPriority;
        }

        static inline bool ShouldBlockPoiUse()
        {
            return gPlayerInMove.load(std::memory_order_acquire) ||
                   gPlayerCarrying.load(std::memory_order_acquire);
        }

        // Shared main-thread lock-on snapshot for Playable Jason's NPC conversation system
        struct SharedLockState
        {
            bool  enabled = false;
            void* targetSimObj = nullptr;
            bool  lockHeld = false;
            bool  busyInCombat = false;
        };
        static SharedLockState gSharedLock{};

        static inline void ApplyFacingOverride(uint8_t* intention)
        {
            if (!intention || !gWantFacingOverride.load(std::memory_order_acquire)) return;
            const float yaw = gWantFacingYaw.load(std::memory_order_relaxed);
            float* dir = reinterpret_cast<float*>(intention + 0x30);
            dir[0] = cosf(yaw);
            dir[1] = sinf(yaw);
            dir[2] = 0.f;
            intention[0x3C] = 1; // mFacingIntentionOverride
        }
        static std::atomic<void*> gPlayerActionCtrl{ nullptr };
        static std::atomic<void*> gPlayerCCIntent{ nullptr };
        static std::atomic<void*> gPlayerTreeIntent{ nullptr };
        static std::atomic<double> gLastWndProcMouseAt{ -10.0 };
        static bool gLastLoggedMovesetActive = false;

        // Lock-free, ultra-fast detour on ActionRequestCondition::Match (0x27DF00)
        // Guarantees 0% stock unarmed punches, grabs, counters, or focus leak through.
        using ActionReqMatch_t = bool(__fastcall*)(void*, void*);
        static ActionReqMatch_t gOrigActionReqMatch = nullptr;

        static bool __fastcall HookActionRequestConditionMatch(void* cond, void* actionCtx)
        {
            if (gCfg.enabled && !gClips.empty() && cond && actionCtx) {
                void* so = Rd<void*>(actionCtx, 0x10);
                void* player = LocalPlayer();
                if (so && so == player && gPlayerMovesetActive.load(std::memory_order_acquire)) {
                    const uint16_t req = Rd<uint16_t>(cond, 0x18);
                    switch (req) {
                    case 15:  // Attack
                    case 16:  // Attack2
                    case 27:  // RunningAttack
                    case 28:  // MidRangeAttack
                    case 32:  // Block
                    case 34:  // BlockShove
                    case 35:  // StrikeCounter
                    case 36:  // FailedCounter
                    case 37:  // BurstCounter
                    case 38:  // Grapple
                    case 39:  // GrappleStrike
                    case 40:  // GroundGrapple
                    case 41:  // GrappleTackleAttempt
                    case 42:  // GrappleBreak
                    case 44:  // EvadeAttack
                    case 60:  // Focus
                    case 61:  // Focus_Lock
                    case 87:  // FirePartial
                    case 88:  // Fire
                    case 99:  // StrikeRelease
                    case 100: // GrappleDownUp
                    case 101: // GrappleUpDown
                    case 102: // GrappleLeftRight
                    case 103: // GrappleRightLeft
                    case 134: // Guard
                    case 135: // GrabAndHold
                    case 345: // Raw_Focus
                    case 346: // Raw_Focus_Lock
                    case 347: // Raw_Focus*
                    case 418: // SuckerPunch
                        return false;

                    case 8:   // Grab (NEVER block when near vehicle/pickup/POI with no closer grapple NPC!)
                        if (ShouldBlockGrab()) return false;
                        break;

                    case 7:   // Action (allow cleanly whenever near vehicle, world POI, or pickup!)
                        if (ShouldBlockAction()) return false;
                        break;

                    case 144: // POI_Use (only block when actively mid-move or carrying a body!)
                        if (ShouldBlockPoiUse()) return false;
                        break;

                    case 10:  // Jump
                    case 20:  // Avoid
                    case 21:  // Vault
                    case 55:  // Sprint
                    case 58:  // Freerun
                    case 59:  // Roll
                        if (gPlayerFullIntentionLock.load(std::memory_order_acquire)) {
                            return false;
                        }
                        break;

                    default:
                        break;
                    }
                } else if (gCfg.npcOpgCombat && so && so != player) {
                    // Suppress stock melee attack/grapple bits for active OPG NPC fighters so their
                    // native SD punch never double-hits or clashes with their OPG martial-arts move!
                    const uint32_t npcUid = SimUidOf(so);
                    if (npcUid != 0) {
                        bool isOpgNpc = false;
                        for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                            if (gActiveOpgNpcUids[i].load(std::memory_order_relaxed) == npcUid) {
                                isOpgNpc = true;
                                break;
                            }
                        }
                        if (isOpgNpc) {
                            const uint16_t req = Rd<uint16_t>(cond, 0x18);
                            switch (req) {
                            case 8:   // Grab
                            case 15:  // Attack
                            case 16:  // Attack2
                            case 27:  // RunningAttack
                            case 28:  // MidRangeAttack
                            case 38:  // Grapple
                            case 39:  // GrappleStrike
                            case 40:  // GroundGrapple
                            case 41:  // GrappleTackleAttempt
                            case 418: // SuckerPunch
                                return false;
                            default:
                                break;
                            }
                        }
                    }
                }
            }
            return gOrigActionReqMatch ? gOrigActionReqMatch(cond, actionCtx) : false;
        }

        // Safe RagdollComponent::Update (0x47C050) detour: cleanly suspends Havok ragdoll on a carried corpse
        // (matching SD's native LOD deactivation at 0x47C1BB..0x47C1D9) so OPG carry clips own 100% of the pose,
        // and lets SD's native 0x47C1DD + 0x47C563 seamlessly recreate & initialize dynamic ragdoll on release!
        using RagdollCompUpdate_t = void(__fastcall*)(uint8_t*, float);
        static RagdollCompUpdate_t gOrigRagdollCompUpdate = nullptr;

        static void DeactivateRagdollComponentSafe(uint8_t* rc, void* so)
        {
            if (!rc) return;
            if (void* ragdoll = Rd<void*>(rc, 0x70)) {
                if (E.ragdollDeactivate) {
                    E.ragdollDeactivate(ragdoll);
                }
                if (E.ragdollFactoryRelease) {
                    void* factory = *reinterpret_cast<void**>(Base() + kRagdollFactoryPtr);
                    if (factory) E.ragdollFactoryRelease(factory, ragdoll);
                }
                *reinterpret_cast<void**>(rc + 0x70) = nullptr;
            }
            *reinterpret_cast<uint32_t*>(rc + 0x88) = 4u; // STATE_UNINITIALIZED
            *reinterpret_cast<uint32_t*>(rc + 0x90) = 1u; // Force recreation on next enabled Update (0x47C1DD)
            // Clear ragdoll-pose flag on slot 0xD0 component (matches 0x47C693 / 0x47C6BC)
            if (so && (Rd<uint16_t>(so, 0x4C) & 0xC000u) != 0) {
                uint8_t* tbl = Rd<uint8_t*>(so, 0x68);
                uint8_t* compD0 = tbl ? Rd<uint8_t*>(tbl, 0xD0) : nullptr;
                if (compD0 && reinterpret_cast<uintptr_t>(compD0) > 0x10000u) {
                    *(compD0 + 0x138) &= static_cast<uint8_t>(~0x08u);
                }
            }
        }

        static void __fastcall HookRagdollCompUpdate(uint8_t* rc, float dt)
        {
            const uint32_t suspUid = gCarrySuspendedUid.load(std::memory_order_acquire);
            if (suspUid != 0 && rc) {
                void* so = Rd<void*>(rc, 0x28);
                if (so && SimUidOf(so) == suspUid) {
                    DeactivateRagdollComponentSafe(rc, so);
                    return;
                }
            }
            if (gOrigRagdollCompUpdate) gOrigRagdollCompUpdate(rc, dt);
        }

        static void InstallRagdollCompUpdateHook()
        {
            static bool hooked = false;
            if (hooked) return;
            hooked = true;
            if (void* p = Resolve(kRagdollCompUpdate)) {
                MH_Initialize();
                if (MH_CreateHook(p, reinterpret_cast<void*>(&HookRagdollCompUpdate),
                                  reinterpret_cast<void**>(&gOrigRagdollCompUpdate)) == MH_OK) {
                    MH_EnableHook(p);
                    Log("expanded_movesets: hooked RagdollComponent::Update @ %p", p);
                } else {
                    Log("expanded_movesets: failed to hook RagdollComponent::Update @ %p", p);
                }
            } else {
                Log("expanded_movesets: RagdollComponent::Update not resolved");
            }
        }

        static void InstallActionRequestMatchHook()
        {
            static bool hooked = false;
            if (hooked) return;
            hooked = true;
            if (void* p = Resolve(kActionReqMatch)) {
                MH_Initialize();
                if (MH_CreateHook(p, reinterpret_cast<void*>(&HookActionRequestConditionMatch),
                                  reinterpret_cast<void**>(&gOrigActionReqMatch)) == MH_OK) {
                    MH_EnableHook(p);
                    Log("expanded_movesets: hooked ActionRequestCondition::Match @ %p", p);
                } else {
                    Log("expanded_movesets: failed to hook ActionRequestCondition::Match @ %p", p);
                }
            } else {
                Log("expanded_movesets: ActionRequestCondition::Match not resolved");
            }
        }

        struct InputState
        {
            bool prevAttackDown = false;
            double attackDownAt = 0.0;
            bool heavyHoldFired = false;

            bool prevHeavyDown = false;
            double lastHeavyAt = -10.0;
            bool prevThrowDown = false;
            double lastThrowAt = -10.0;
            bool prevGrappleDown = false;
            double lastGrappleAt = -10.0;
            bool prevRmbDown = false;
            bool prevCounterDown = false;
            double lastCounterAt = -10.0;
            bool prevStruggleDown = false;
            double lastStruggleAt = -10.0;
            bool prevVDown = false;
            bool prevCDown = false;
            bool prevEDown = false;
            double lastClinchUtilAt = -10.0;
            double sprintHoldSince = 0.0;

            float rawMoveX = 0.f;
            float rawMoveY = 0.f;
            float moveWorldX = 0.f;
            float moveWorldY = 0.f;
            float relFwd = 0.f;
            float relRight = 0.f;
            bool moveHeld = false;
            bool sprintHeld = false;
            bool struggleTapped = false;
            bool carryThrowEdge = false;
            bool carryPutDownEdge = false;

            BufferedAction buf{};
        };
        static InputState gIn;

        using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        static XInputGetState_t XInputFn()
        {
            static XInputGetState_t fn = nullptr;
            static bool tried = false;
            if (tried) return fn;
            tried = true;
            for (const char* dll : { "xinput9_1_0.dll", "xinput1_4.dll", "xinput1_3.dll" }) {
                if (HMODULE m = GetModuleHandleA(dll)) {
                    fn = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState"));
                    if (fn) break;
                }
            }
            if (!fn) {
                if (HMODULE m = LoadLibraryA("xinput9_1_0.dll"))
                    fn = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState"));
            }
            return fn;
        }

        static bool GameHasFocus()
        {
            HWND w = GetForegroundWindow();
            DWORD pid = 0;
            if (w) GetWindowThreadProcessId(w, &pid);
            return w && pid == GetCurrentProcessId();
        }

        static void QueueBufferedAction(Action act, double now, bool sprinting)
        {
            if (act == Action::None) return;
            gIn.buf.action    = act;
            gIn.buf.expiresAt = now + 0.38; // 380ms hitstop-safe input buffer
            gIn.buf.relFwd    = gIn.relFwd;
            gIn.buf.relRight  = gIn.relRight;
            gIn.buf.sprinting = sprinting;
        }

        static void ClearBufferedAction()
        {
            gIn.buf.action = Action::None;
            gIn.buf.expiresAt = 0.0;
        }

        static bool HasBufferedAction(double now)
        {
            return gIn.buf.action != Action::None && now <= gIn.buf.expiresAt;
        }

        // ---- 4. Combat State Machine & Move Metadata ----
        enum class CombatState : uint8_t
        {
            Idle = 0,
            Standalone,
            Paired,
            RearHold,
            FrontClinch,
        };

        enum class MoveKind : uint8_t
        {
            LightStrike = 0,
            HeavyStrike,
            Dropkick,
            Spear,
            RearGrabEnter,
            FrontClinchEnter,
            Suplex,
            Slam,
            Throw,
            Counter,
            Ground,
        };

        struct MoveSpec
        {
            const char* attClip = nullptr;
            const char* vicClip = nullptr;   // nullptr for standalone moves
            const char* reactClip = nullptr; // reaction clip for standalone hits
            MoveKind kind = MoveKind::LightStrike;
            int baseDamage = 15;
            float hitRange = 2.2f;
            float hitArcCos = 0.35f;
            float lungeDist = 1.1f;
            float knockbackSpeed = 0.f;
            float hitstopSec = 0.030f;
            float fovPunch = -0.020f;        // RADIANS! (UFG::Camera::mFOVOffset is in radians)
            float whooshSec = 0.f;
            uint32_t whooshSfx = 0;
            uint32_t whooshSfx2 = 0;
            float impactSec = 0.f;
            uint32_t impactSfx = 0;
            uint32_t impactSfx2 = 0;
            float secondarySec = 0.f;
            uint32_t secondarySfx = 0;
            float cancelSec = 0.f;
            float moveCancelSec = 0.f;
            int nextComboStage = 0;          // 1..4 for combo chain, 0 resets
            bool isRearEnter = false;
            bool secondaryOnSelf = false;    // true when Wei lands on ground (e.g. running_dropkick)
            bool isFrontEnter = false;       // true for front_clinch_enter -> FrontClinch
            bool endsWithRagdoll = false;    // true when paired victim transitions into native Havok ragdoll + organic get-up
            float ragdollReleaseSec = 0.f;   // clip time (sec) to release victim to native ragdoll
            float playSpeed = 1.0f;          // playback speed multiplier (e.g. 1.10..1.18 for snappy combos)
            bool returnsToFrontClinch = false; // true for clinch_punch / clinch_knee / rear_to_clinch
            bool returnsToRearHold = false;    // true for rear_punch / clinch_to_rear
            bool isBreakout = false;           // true for clinch_breakout / rear_breakout
        };

        // Active player move state
        struct ActiveMove
        {
            CombatState state = CombatState::Idle;
            MoveSpec spec{};
            int attClipIdx = -1;
            int vicClipIdx = -1;
            int prevClipIdx = -1;
            float prevClipTime = 0.f;
            int prevVicClipIdx = -1;
            float prevVicClipTime = 0.f;
            float crossfadeDur = 0.08f;
            float crossfadeTime = 0.08f;

            float moveTime = 0.f;
            float duration = 0.f;
            float impactSec = 0.35f;
            float cancelSec = 0.60f;
            float moveCancelSec = 0.85f;
            bool whooshFired = false;
            bool impactFired = false;
            bool secondaryFired = false;
            bool victimReleasedToRagdoll = false;
            bool isLoopingHold = false;

            uint32_t playerUid = 0;
            uint32_t victimUid = 0;
            float anchorPos[3]{};
            float anchorYaw = 0.f;
            float startPlayerYaw = 0.f;
            float startVictimPos[3]{};
            float startVictimYaw = 0.f;
            bool haveStartVictim = false;

            // Standalone root-motion tracking
            float prevTrajPos[2]{};
            bool havePrevTraj = false;
            float lungeYaw = 0.f;
            float currentRootVel[2]{};

            // Interactive clinch dominance, movement & struggle state
            float clinchControl = 0.62f;        // 0..1 grip dominance shown on radial MeterMicrogame ring
            float clinchTimeHeld = 0.f;         // Total time held in clinch (safety cap 12.0s)
            double nextStruggleBurstAt = 0.0;   // Periodic victim struggle surge (every 1.1-1.6s)
            double struggleActiveUntil = 0.0;   // Active struggle surge end timestamp
            int clinchLocoMode = 0;             // 0=idle, 1=fwd, 2=bwd, 3=left, 4=right, 5=struggle
            int clinchStrikesLanded = 0;        // Clinch punches/knees landed (softens enemy resistance)

            // Smooth ease-out ghost after move returns to Idle
            int fadeOutClipIdx = -1;
            float fadeOutClipTime = 0.f;
            float fadeOutRemaining = 0.f;
            float fadeOutTotal = 0.14f;
            bool fadeOutUpperBody = false;
        };
        static ActiveMove gMove;

        // Standalone reacting NPCs (up to 12)
        struct VictimReaction
        {
            uint32_t uid = 0;
            void* creature = nullptr;
            void* actionController = nullptr;
            int clipIdx = -1;
            float time = 0.f;
            float duration = 0.f;
            float knockVel[2]{};
            float knockDur = 0.f;
            float facingYaw = 0.f;
            bool isKnockdown = false;
            float groundThudSec = 0.f;
            bool groundThudFired = false;
        };
        static constexpr size_t kMaxReactions = 12;
        static std::vector<VictimReaction> gReactions;

        // Pending dynamic Havok ragdoll handoff queue (holds frozen slam/knockdown pose until rc+0x88 <= 1!)
        struct PendingRagdollImpulse
        {
            uint32_t uid = 0;
            void*    creature = nullptr;
            int      holdClipIdx = -1;     // Frozen victim slam/knockdown clip held until rc+0x88 <= 1!
            float    holdClipTime = 0.f;   // Exact floor-impact frame time
            float    vel[3]{};
            double   expireAt = 0.0;
            bool     applyCarryRagdoll = false; // Preserve live carry ragdoll limb dangle on handoff!
        };
        static std::vector<PendingRagdollImpulse> gPendingRagdolls;

        // Combo & cycling state
        static int gComboStage = 0;          // 0..3
        static double gComboResetAt = 0.0;
        static int gCounterCycle = 0;
        static bool gStrikerHeavyToggle = false;

        // Parry window & pending counter (written by OnIncomingHit, consumed by Frame)
        static std::atomic<double> gParryUntil{ 0.0 };
        static std::atomic<uint32_t> gPendingCounterUid{ 0 };
        static std::atomic<double> gIncomingHitAt{ 0.0 };
        static double gLastCounterAt = -10.0;

        // Hitstop, Hitmarker & Native Lock-On / Impact Camera FX
        static double gHitstopUntil = 0.0;
        static double gHitmarkerUntil = 0.0;
        static bool gHitmarkerHeavy = false;
        static double gFovPunchStart = -10.0;
        static float gFovPunchPeak = 0.f;
        static float gFovPunchDur = 0.22f;
        static float gLockFovOffset = 0.f;          // Smooth dynamic lock-on / clinch FOV zoom (radians)
        static float gAppliedFovDelta = 0.f;
        static uint8_t* gAppliedFovCam = nullptr;
        static bool gHasExpectedCamYaw = false;
        static float gExpectedCamYaw = 0.f;
        static double gLastUserCamMoveAt = -10.0;
        static void* gSyncedLockPlayer = nullptr;
        static uint32_t gSyncedLockUid = 0;

        // Player velocity history for sprint detection & OPG fight idle stance
        static double gLastFrameSec = 0.0;
        static void* gPrevPlayer = nullptr;
        static bool gHavePrevPos = false;
        static float gPrevPos[3]{};
        static float gPlayerVel[2]{};

        // OPG fight idle state
        static double gCombatActiveUntil = 0.0;
        static float gFightIdleTime = 0.f;
        static float gFightIdleWeight = 0.f;
        static float gPlayerLowerBodyWeight = 1.f; // Smooth 0..1 lower-body blend (0 = native legs/walk, 1 = full OPG body)

        static bool IsMoveWhilePunchingActive()
        {
            return gMove.state == CombatState::Standalone &&
                   (gMove.spec.kind == MoveKind::LightStrike || gMove.spec.kind == MoveKind::HeavyStrike);
        }

        // ---- 5. Worker-Thread-Safe Pose & Control Snapshots ----
        struct PoseSlot
        {
            void* creature = nullptr;
            int clipIdx = -1;
            float clipTime = 0.f;
            float weight = 0.f;
            int prevClipIdx = -1;
            float prevClipTime = 0.f;
            float crossfade = 1.f;
            float lowerBodyWeight = 1.f; // 1.0 = full body, 0.0 = upper-body only (smoothly ramped, zero snap!)
            bool  hasLookTarget = false;
            float lookYawDelta = 0.f;    // desired head yaw relative to actor forward (radians, + = left, - = right)
            float lookPitchDelta = 0.f;  // desired head pitch relative to horizontal (radians, + = up, - = down)
            bool  enableNeckFix = true;  // false for ragdoll-hold / knocked-down victim poses
            bool  applyCarryRagdoll = false; // blend live secondary ragdoll limb dangle on carried corpse
        };
        struct CarryRagdollSnapshot
        {
            float weight = 0.f;
            float torsoPitch = 0.f, torsoRoll = 0.f;
            float headPitch  = 0.f, headRoll  = 0.f;
            float armLPitch  = 0.f, armLRoll  = 0.f;
            float armRPitch  = 0.f, armRRoll  = 0.f;
            float legLPitch  = 0.f, legLRoll  = 0.f;
            float legRPitch  = 0.f, legRRoll  = 0.f;
        };
        static constexpr size_t kMaxPoseSlots = 24;
        static constexpr size_t kMaxControlSlots = 24;
        static SRWLOCK gPoseLock = SRWLOCK_INIT;
        static PoseSlot gPoseSlots[kMaxPoseSlots]{};
        static size_t gPoseSlotCount = 0;
        static CarryRagdollSnapshot gCarryRagdollSnap{};
        static float gSmoothPlayerLookYaw = 0.f;
        static float gSmoothPlayerLookPitch = 0.f;

        struct ControlSlot
        {
            uint32_t uid = 0;
            void* actionController = nullptr;
            bool freezePhysics = false;
            bool applyVel = false;
            bool keepLocomotion = false;
            float vel[2]{};
            bool exactVel = false;
        };
        static SRWLOCK gControlLock = SRWLOCK_INIT;
        static ControlSlot gControlSlots[kMaxControlSlots]{};
        static size_t gControlSlotCount = 0;

        // ---- 5b. OPG Dead-Body Carry State ----
        enum class CarryState : uint8_t
        {
            None = 0,
            PickingUp,
            Carrying,
            Dropping,
            PuttingDown,
            Throwing,
        };

        struct LimbPendulum2D
        {
            float p = 0.f, r = 0.f;
            float vp = 0.f, vr = 0.f;
        };

        struct CarryRagdollSim
        {
            bool  haveShoulderCalib = false;
            float baseClavLocal[3]{};
            float smoothShoulderDelta[3]{};
            bool  havePrevMotion = false;
            float prevRefPos[3]{};
            float prevVel[3]{};
            float prevYaw = 0.f;
            float idlePhase = 0.f;
            float weight = 0.f;
            LimbPendulum2D torso{};
            LimbPendulum2D head{};
            LimbPendulum2D armL{};
            LimbPendulum2D armR{};
            LimbPendulum2D legL{};
            LimbPendulum2D legR{};
        };

        struct BodyCarry
        {
            CarryState state = CarryState::None;
            uint32_t corpseUid = 0;
            void*    corpseCreature = nullptr;
            int      attClipIdx = -1;
            int      vicClipIdx = -1;
            int      prevClipIdx = -1;
            float    prevClipTime = 0.f;
            int      prevVicClipIdx = -1;
            float    prevVicClipTime = 0.f;
            float    crossfadeDur = 0.f;
            float    crossfadeTime = 0.f;
            float    time = 0.f;
            float    duration = 0.f;
            int      locoMode = 0; // 0=idle, 1=walk, 2=sprint
            float    lowerBodyWeight = 1.f;
            float    anchorPos[3]{};
            float    anchorYaw = 0.f;
            float    startPlayerYaw = 0.f;
            float    startCorpsePos[3]{};
            float    startCorpseYaw = 0.f;
            bool     haveStartCorpse = false;
            bool     sfx1Fired = false;
            bool     sfx2Fired = false;
            bool     corpseReleased = false;
            CarryRagdollSim rag{};
        };
        static BodyCarry gCarry;
        static CarryRagdollSnapshot gLastCarryRagdollSnap{};
        static uint32_t gNearCarryCorpseUid = 0;
        static float    gNearCarryCorpsePos[3]{};
        static double   gCarryHoldESince = 0.0;
        static double   gCarryHoldPadSince = 0.0;
        static bool     gPrevGDown = false;
        static double   gLastCarryActionAt = -10.0;
        static bool     gPrevCarryPadX = false;
        static bool     gPrevCarryPadB = false;
        static bool     gPrevCarryPadY = false;

        // ---- 5c. OPG NPC Fighting Styles & AI Combat State ----
        enum class NpcStyle : uint8_t
        {
            Brawler = 0,
            Brute   = 1,
            Striker = 2,
            Scrappy = 3,
        };

        enum class NpcCombatState : uint8_t
        {
            Inactive = 0,
            Stance,
            Attack,
            Block,
            Taunt,
        };

        struct NpcAttackDef
        {
            const char* clip;
            float       impactSec;
            float       cancelNorm;
            int         dmgPlayer;
            int         dmgNpc;
            bool        isHeavy;
            bool        isKick;
            bool        isStagger;
            uint32_t    whooshSfx;
            uint32_t    impactSfx;
            int         nextChainIdx; // -1 = none, else index in same style table (Trained Striker combos)
        };

        static constexpr NpcAttackDef kBrawlerAttacks[] = {
            { "npc_brawler_jab",      0.267f, 0.72f,  8, 10, false, false, false, kSfxWhooshPunch,      kSfxPunchLight, -1 },
            { "npc_brawler_straight", 0.267f, 0.72f,  9, 12, false, false, false, kSfxWhooshPunch,      kSfxPunchBody,  -1 },
            { "npc_brawler_hook",     0.433f, 0.74f, 11, 14, false, false, false, kSfxWhooshPunch,      kSfxPunchHard,  -1 },
            { "npc_brawler_bodyhook", 0.333f, 0.74f, 10, 13, false, false, false, kSfxWhooshPunch,      kSfxPunchBody,  -1 },
            { "npc_brawler_uppercut", 0.300f, 0.76f, 12, 16, true,  false, true,  kSfxWhooshPunchHeavy, kSfxPunchKO,    -1 },
            { "npc_brawler_kick",     0.400f, 0.74f, 11, 14, false, true,  false, kSfxWhooshKick,       kSfxKickBody,   -1 },
            { "npc_brawler_heavy",    0.633f, 0.78f, 14, 18, true,  false, true,  kSfxWhooshPunchHeavy, kSfxPunchHard,  -1 },
        };
        static constexpr NpcAttackDef kBruteAttacks[] = {
            { "npc_brute_swing1",   0.233f, 0.76f, 11, 14, false, false, false, kSfxWhooshPunchHeavy, kSfxPunchHard,  -1 },
            { "npc_brute_swing2",   0.600f, 0.76f, 13, 17, true,  false, true,  kSfxWhooshPunchHeavy, kSfxPunchKO,    -1 },
            { "npc_brute_headbutt", 0.867f, 0.78f, 14, 19, true,  false, true,  kSfxGrabShove,        kSfxBodySlam,   -1 },
            { "npc_brute_heavy",    0.800f, 0.78f, 15, 20, true,  false, true,  kSfxWhooshPunchHeavy, kSfxPunchKO,    -1 },
        };
        static constexpr NpcAttackDef kStrikerAttacks[] = {
            { "npc_striker_combo1",     0.500f, 0.72f,  8, 11, false, false, false, kSfxWhooshPunch,      kSfxPunchLight,  1 },
            { "npc_striker_combo2",     0.367f, 0.72f,  9, 12, false, false, false, kSfxWhooshPunch,      kSfxPunchHard,   2 },
            { "npc_striker_combo3",     0.633f, 0.74f, 12, 16, true,  false, true,  kSfxWhooshPunchHeavy, kSfxPunchKO,    -1 },
            { "npc_striker_midkick",    0.500f, 0.74f, 11, 14, false, true,  false, kSfxWhooshKick,       kSfxKickBody,   -1 },
            { "npc_striker_heavykick",  1.533f, 0.78f, 14, 18, true,  true,  true,  kSfxWhooshKick,       kSfxKickKO,     -1 },
            { "npc_striker_roundhouse", 0.867f, 0.78f, 14, 19, true,  true,  true,  kSfxWhooshSweep,      kSfxKickHeadKO, -1 },
        };
        static constexpr NpcAttackDef kScrappyAttacks[] = {
            { "npc_scrappy_hook",     0.367f, 0.74f,  9, 12, false, false, false, kSfxWhooshPunch, kSfxPunchHard, -1 },
            { "npc_scrappy_straight", 0.433f, 0.74f,  9, 12, false, false, false, kSfxWhooshPunch, kSfxPunchBody, -1 },
            { "npc_scrappy_lowkick",  0.433f, 0.74f, 10, 13, false, true,  false, kSfxWhooshKick,  kSfxKickBody,  -1 },
            { "npc_scrappy_shove",    0.300f, 0.76f,  7, 10, true,  false, true,  kSfxGrabShove,   kSfxBodySlam,  -1 },
        };

        struct NpcCombatSlot
        {
            uint32_t       uid = 0;
            uint32_t       opponentUid = 0;
            void*          creature = nullptr;
            void*          actionController = nullptr;
            NpcStyle       style = NpcStyle::Brawler;
            NpcCombatState state = NpcCombatState::Inactive;

            int   clipIdx = -1;
            int   prevClipIdx = -1;
            float prevClipTime = 0.f;
            float crossfadeDur = 0.f;
            float crossfadeTime = 0.f;
            float time = 0.f;
            float duration = 0.f;
            float impactSec = 0.f;
            float cancelSec = 0.f;
            float stanceWeight = 0.f;
            float lowerBodyWeight = 1.f;
            int   attackIdx = -1;
            int   lastAttackIdx = -1;
            bool  whooshFired = false;
            bool  impactFired = false;
            bool  chainRolled = false;

            float prevPos[3]{};
            bool  havePrevPos = false;
            float speed = 0.f;
            float prevTrajPos[2]{};
            bool  havePrevTraj = false;
            float rootVel[2]{};

            double nextAttackAt = 0.0;
            double nextTauntAt = 0.0;
            double lastSeenHostileAt = 0.0;
        };
        static NpcCombatSlot gNpcSlots[kMaxNpcFighters]{};

        struct ProvokedNpc
        {
            uint32_t uid = 0;
            double   until = 0.0;
        };
        static ProvokedNpc gProvokedNpcs[16]{};

        static void MarkNpcProvoked(uint32_t uid, double now)
        {
            if (!uid) return;
            int freeSlot = -1, oldestSlot = 0;
            double oldestT = 1e18;
            for (int i = 0; i < 16; ++i) {
                if (gProvokedNpcs[i].uid == uid) {
                    gProvokedNpcs[i].until = now + 6.0;
                    return;
                }
                if ((gProvokedNpcs[i].uid == 0 || gProvokedNpcs[i].until < now) && freeSlot < 0) freeSlot = i;
                if (gProvokedNpcs[i].until < oldestT) { oldestT = gProvokedNpcs[i].until; oldestSlot = i; }
            }
            const int s = (freeSlot >= 0) ? freeSlot : oldestSlot;
            gProvokedNpcs[s] = { uid, now + 6.0 };
        }

        static bool IsNpcRecentlyProvoked(uint32_t uid, double now)
        {
            if (!uid) return false;
            for (int i = 0; i < 16; ++i) {
                if (gProvokedNpcs[i].uid == uid && now <= gProvokedNpcs[i].until) return true;
            }
            return false;
        }

        static NpcStyle StyleForNpcUid(uint32_t uid)
        {
            return static_cast<NpcStyle>(uid % 4u);
        }

        static const NpcAttackDef* GetStyleAttackTable(NpcStyle style, int& outCount)
        {
            switch (style) {
            case NpcStyle::Brute:   outCount = static_cast<int>(_countof(kBruteAttacks));   return kBruteAttacks;
            case NpcStyle::Striker: outCount = static_cast<int>(_countof(kStrikerAttacks)); return kStrikerAttacks;
            case NpcStyle::Scrappy: outCount = static_cast<int>(_countof(kScrappyAttacks)); return kScrappyAttacks;
            default:                outCount = static_cast<int>(_countof(kBrawlerAttacks)); return kBrawlerAttacks;
            }
        }

        static NpcCombatSlot* FindNpcSlot(uint32_t uid)
        {
            if (!uid) return nullptr;
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                if (gNpcSlots[i].state != NpcCombatState::Inactive && gNpcSlots[i].uid == uid) {
                    return &gNpcSlots[i];
                }
            }
            return nullptr;
        }

        static bool IsNpcWindingUpAgainstPlayer(uint32_t npcUid, uint32_t playerUid)
        {
            if (!npcUid || !playerUid) return false;
            const NpcCombatSlot* s = FindNpcSlot(npcUid);
            if (!s || s->state != NpcCombatState::Attack || s->opponentUid != playerUid) return false;
            return s->time >= 0.05f && s->time <= (s->impactSec + 0.12f);
        }

        static void ClearNpcSlot(NpcCombatSlot& s)
        {
            s = NpcCombatSlot{};
        }

        static void ClearAllNpcSlots()
        {
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                gNpcSlots[i] = NpcCombatSlot{};
                gActiveOpgNpcUids[i].store(0u, std::memory_order_release);
            }
        }

        static void ComputeLookDelta(void* actor, void* target, bool targetDowned,
            float maxYaw, float maxPitch, float& outYaw, float& outPitch, bool& outHasTarget)
        {
            outYaw = 0.f;
            outPitch = 0.f;
            outHasTarget = false;
            if (!actor || !target || actor == target) return;
            float aPos[3]{}, tPos[3]{};
            if (!GetPos(actor, aPos) || !GetPos(target, tPos)) return;
            const float dx = tPos[0] - aPos[0];
            const float dy = tPos[1] - aPos[1];
            const float dist2D = std::hypot(dx, dy);
            if (dist2D < 0.15f || dist2D > 12.0f) return;
            const float dz = (tPos[2] - aPos[2]) - (targetDowned ? 1.05f : 0.f);
            const float actorYaw = GetYaw(actor);
            const float targetYaw = atan2f(dy, dx);
            outYaw = Clampf(WrapAngle(targetYaw - actorYaw), -maxYaw, maxYaw);
            outPitch = Clampf(atan2f(dz, dist2D), -maxPitch, maxPitch);
            outHasTarget = true;
        }

        static void PublishRuntimeSnapshots(void* player, void* victim, void* lookTarget, bool lookTargetDowned, float dt)
        {
            PoseSlot pslots[kMaxPoseSlots]{};
            size_t pcount = 0;
            ControlSlot cslots[kMaxControlSlots]{};
            size_t ccount = 0;

            auto addPose = [&](void* creature, int clipIdx, float clipTime, float weight,
                               int prevClipIdx, float prevClipTime, float xf, float lowerBodyWeight,
                               bool hasLook, float lookYaw, float lookPitch, bool enableNeckFix,
                               bool applyCarryRagdoll = false) {
                if (!creature || clipIdx < 0 || weight <= 0.005f || pcount >= kMaxPoseSlots) return;
                pslots[pcount++] = { creature, clipIdx, clipTime, weight, prevClipIdx, prevClipTime, xf,
                                     Clampf(lowerBodyWeight, 0.f, 1.f),
                                     hasLook, lookYaw, lookPitch, enableNeckFix, applyCarryRagdoll };
            };

            auto addCtrl = [&](uint32_t uid, void* ctrl, bool freeze, bool applyVel, bool keepLoco, float vx, float vy, bool exactVel = false) {
                if (!uid || ccount >= kMaxControlSlots) return;
                cslots[ccount++] = { uid, ctrl, freeze, applyVel, keepLoco, { vx, vy }, exactVel };
            };

            // Compute & smoothly filter player head look aim (12/s exponential lerp, zero snapping!)
            float wantPlayerYaw = 0.f, wantPlayerPitch = 0.f;
            bool playerHasLook = false;
            if (player && lookTarget) {
                ComputeLookDelta(player, lookTarget, lookTargetDowned, 0.70f, 0.30f,
                                 wantPlayerYaw, wantPlayerPitch, playerHasLook);
            }
            const float lookAlpha = 1.f - expf(-12.f * Clampf(dt, 0.001f, 0.08f));
            gSmoothPlayerLookYaw   += (wantPlayerYaw   - gSmoothPlayerLookYaw)   * lookAlpha;
            gSmoothPlayerLookPitch += (wantPlayerPitch - gSmoothPlayerLookPitch) * lookAlpha;

            const int fightIdleIdx = FindClip("fight_idle");

            if (gCarry.state != CarryState::None && player) {
                const bool isCarrying = (gCarry.state == CarryState::Carrying);
                const float easeIn = Clampf(gCarry.time / 0.14f, 0.f, 1.f);
                const float weight = (gCarry.prevClipIdx >= 0 || isCarrying) ? 1.f : easeIn;
                const float xf = (gCarry.crossfadeDur > 1e-4f) ? Clampf(gCarry.crossfadeTime / gCarry.crossfadeDur, 0.f, 1.f) : 1.f;
                float attT = gCarry.time;
                if (isCarrying && gCarry.duration > 1e-4f) {
                    attT = fmodf(gCarry.time, gCarry.duration);
                }
                const float lbW = isCarrying ? gCarry.lowerBodyWeight : 1.f;
                const bool playerNeckFix = isCarrying; // Keep Jason's head natural & forward while carrying; pickup/throw bend naturally
                if (gCarry.attClipIdx >= 0) {
                    addPose(CreatureOf(player), gCarry.attClipIdx, attT, weight,
                            gCarry.prevClipIdx, gCarry.prevClipTime, xf, lbW,
                            false, 0.f, 0.f, playerNeckFix);
                }
                addCtrl(SimUidOf(player), ActionControllerOf(player),
                        !isCarrying /*freezePhysics*/, false /*applyVel*/, isCarrying /*keepLocomotion*/, 0.f, 0.f);

                if (gCarry.corpseUid && !gCarry.corpseReleased) {
                    void* corpse = FindSimObj(gCarry.corpseUid);
                    void* cCre = corpse ? CreatureOf(corpse) : gCarry.corpseCreature;
                    if (corpse && cCre && gCarry.vicClipIdx >= 0) {
                        const float vicT = isCarrying ? 0.f : gCarry.time;
                        const float vicWeight = (gCarry.prevVicClipIdx >= 0 || isCarrying) ? 1.f : Clampf(gCarry.time / 0.18f, 0.f, 1.f);
                        addPose(cCre, gCarry.vicClipIdx, vicT, vicWeight,
                                gCarry.prevVicClipIdx, gCarry.prevVicClipTime, xf, 1.f,
                                false, 0.f, 0.f, false /*enableNeckFix: let dead head drape naturally!*/,
                                gCarry.rag.weight > 0.01f /*applyCarryRagdoll*/);
                        addCtrl(gCarry.corpseUid, ActionControllerOf(corpse), true /*freezePhysics*/, false, false, 0.f, 0.f);
                    }
                }
            } else if (gMove.state != CombatState::Idle && player) {
                // Keep full weight = 1.0 during crossfades (prevClipIdx >= 0) so combo chains, clinch->slam,
                // and fight_idle->attack NEVER dip back to stock Sleeping Dogs idle between moves!
                // When entering cold from stock locomotion (prevClipIdx < 0), smoothly ease in over 0.12s.
                // Do NOT prematurely fade out before EndMoveToIdle: EndMoveToIdle runs one continuous 0.22s blend!
                const float easeIn = Clampf(gMove.moveTime / 0.12f, 0.f, 1.f);
                const float weight = (gMove.prevClipIdx >= 0) ? 1.f : easeIn;
                const float xf = (gMove.crossfadeDur > 1e-4f) ? Clampf(gMove.crossfadeTime / gMove.crossfadeDur, 0.f, 1.f) : 1.f;

                float sampleT = gMove.moveTime;
                if (gMove.isLoopingHold && gMove.duration > 1e-4f) {
                    sampleT = fmodf(gMove.moveTime, gMove.duration);
                }

                const bool moveWhilePunch = IsMoveWhilePunchingActive();
                const bool upperBody = moveWhilePunch && gIn.moveHeld;
                const float lbWeight = moveWhilePunch ? gPlayerLowerBodyWeight : 1.f;

                if (gMove.attClipIdx >= 0) {
                    addPose(CreatureOf(player), gMove.attClipIdx, sampleT, weight,
                            gMove.prevClipIdx, gMove.prevClipTime, xf, lbWeight,
                            playerHasLook, gSmoothPlayerLookYaw, gSmoothPlayerLookPitch, true);
                }

                const bool paired = (gMove.state == CombatState::Paired ||
                                     gMove.state == CombatState::RearHold ||
                                     gMove.state == CombatState::FrontClinch);
                const bool lockStrafePunch = upperBody && gLockOnHeld.load(std::memory_order_acquire) && gIn.moveHeld;
                const bool applyVel = (!paired && !upperBody) || lockStrafePunch;
                const float vx = lockStrafePunch ? (gIn.moveWorldX * 2.15f) : gMove.currentRootVel[0];
                const float vy = lockStrafePunch ? (gIn.moveWorldY * 2.15f) : gMove.currentRootVel[1];
                addCtrl(gMove.playerUid, ActionControllerOf(player),
                        paired, applyVel, moveWhilePunch, vx, vy, lockStrafePunch);

                if (paired && victim && gMove.victimUid && !gMove.victimReleasedToRagdoll) {
                    if (gMove.vicClipIdx >= 0) {
                        const float vicWeight = (gMove.prevVicClipIdx >= 0) ? 1.f : easeIn;
                        const bool vicNeckFix = !gMove.spec.endsWithRagdoll && !gMove.spec.isBreakout;
                        float vicYaw = 0.f, vicPitch = 0.f;
                        bool vicHasLook = false;
                        if (vicNeckFix && gMove.state != CombatState::RearHold) {
                            ComputeLookDelta(victim, player, false, 0.55f, 0.25f, vicYaw, vicPitch, vicHasLook);
                        }
                        addPose(CreatureOf(victim), gMove.vicClipIdx, sampleT, vicWeight,
                                gMove.prevVicClipIdx, gMove.prevVicClipTime, xf, 1.f,
                                vicHasLook, vicYaw, vicPitch, vicNeckFix);
                    }
                    addCtrl(gMove.victimUid, ActionControllerOf(victim), true, false, false, 0.f, 0.f);
                }
            } else if (player) {
                const bool haveFade = (gMove.fadeOutRemaining > 0.f && gMove.fadeOutClipIdx >= 0);
                const bool haveFightIdle = (fightIdleIdx >= 0 && gFightIdleWeight > 0.005f);
                if (haveFade && haveFightIdle) {
                    const float fadeFrac = Clampf(gMove.fadeOutRemaining / gMove.fadeOutTotal, 0.f, 1.f);
                    const float xf = 1.f - fadeFrac;
                    const float w = (std::max)(fadeFrac, gFightIdleWeight);
                    addPose(CreatureOf(player), fightIdleIdx, gFightIdleTime, w,
                            gMove.fadeOutClipIdx, gMove.fadeOutClipTime, xf, gPlayerLowerBodyWeight,
                            playerHasLook, gSmoothPlayerLookYaw, gSmoothPlayerLookPitch, true);
                } else if (haveFade) {
                    const float w = Clampf(gMove.fadeOutRemaining / gMove.fadeOutTotal, 0.f, 1.f);
                    addPose(CreatureOf(player), gMove.fadeOutClipIdx, gMove.fadeOutClipTime, w,
                            -1, 0.f, 1.f, gPlayerLowerBodyWeight,
                            playerHasLook, gSmoothPlayerLookYaw, gSmoothPlayerLookPitch, true);
                } else if (haveFightIdle) {
                    addPose(CreatureOf(player), fightIdleIdx, gFightIdleTime, gFightIdleWeight,
                            -1, 0.f, 1.f, gPlayerLowerBodyWeight,
                            playerHasLook, gSmoothPlayerLookYaw, gSmoothPlayerLookPitch, true);
                }

                // Collision-safe 360-deg Havok strafe velocity while locked on (fixes A/D lateral movement!)
                if (gLockOnHeld.load(std::memory_order_acquire) &&
                    gWantFacingOverride.load(std::memory_order_acquire) &&
                    gIn.moveHeld) {
                    const float strafeSpd = gIn.sprintHeld ? 3.80f : 2.55f;
                    addCtrl(SimUidOf(player), ActionControllerOf(player),
                            false /*freezePhysics*/, true /*applyVel*/, true /*keepLocomotion*/,
                            gIn.moveWorldX * strafeSpd, gIn.moveWorldY * strafeSpd, true /*exactVel*/);
                }
            }

            for (const auto& r : gReactions) {
                if (r.clipIdx < 0 || !r.uid) continue;
                const float ein = Clampf(r.time / 0.08f, 0.f, 1.f);
                const float eout = Clampf((r.duration - r.time) / 0.20f, 0.f, 1.f);
                const float w = (std::min)(ein, eout);
                const bool rNeckFix = !r.isKnockdown;
                float rYaw = 0.f, rPitch = 0.f;
                bool rHasLook = false;
                if (rNeckFix && player) {
                    if (void* rActor = FindSimObj(r.uid)) {
                        ComputeLookDelta(rActor, player, false, 0.55f, 0.25f, rYaw, rPitch, rHasLook);
                    }
                }
                addPose(r.creature, r.clipIdx, r.time, w, -1, 0.f, 1.f, 1.f,
                        rHasLook, rYaw, rPitch, rNeckFix);
                const bool push = r.knockDur > 0.f;
                const float kscale = push ? Clampf(r.knockDur / 0.25f, 0.25f, 1.f) : 0.f;
                addCtrl(r.uid, r.actionController, !push, push, false, r.knockVel[0] * kscale, r.knockVel[1] * kscale);
            }

            // Hold victims flat in their exact floor-impact pose right through RagdollComponent::Update (0x591620)
            // until Havok initializes dynamic ragdoll (rc+0x88 <= 1), eliminating standing-idle ragdoll snaps!
            for (const auto& p : gPendingRagdolls) {
                if (p.holdClipIdx < 0 || !p.uid) continue;
                void* v = FindSimObj(p.uid);
                if (!v || !IsCharacterSimObject(v)) continue;
                uint8_t* rc = RagdollCompOf(v);
                if (!rc || Rd<void*>(rc, 0x70) == nullptr || Rd<uint32_t>(rc, 0x88) > 1u) {
                    void* cr = CreatureOf(v);
                    addPose(cr ? cr : p.creature, p.holdClipIdx, p.holdClipTime, 1.0f, -1, 0.f, 1.f, 1.f,
                            false, 0.f, 0.f, false, p.applyCarryRagdoll);
                    addCtrl(p.uid, ActionControllerOf(v), true /*freezePhysics*/, false, false, 0.f, 0.f);
                }
            }

            // Publish active OPG NPC combat stances, attacks, blocks, and taunts (up to 6 simultaneous fighters)
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                const auto& ns = gNpcSlots[i];
                if (ns.state == NpcCombatState::Inactive || !ns.uid || ns.clipIdx < 0) continue;
                void* npc = FindSimObj(ns.uid);
                if (!npc || !IsLivingCharacter(npc)) continue;
                void* cr = CreatureOf(npc);
                if (!cr) continue;

                const float xf = (ns.crossfadeDur > 1e-4f) ? Clampf(ns.crossfadeTime / ns.crossfadeDur, 0.f, 1.f) : 1.f;
                float sampleT = ns.time;
                float weight = 1.f;
                float lbW = 1.f;
                if (ns.state == NpcCombatState::Stance) {
                    sampleT = (ns.duration > 1e-4f) ? fmodf(ns.time, ns.duration) : 0.f;
                    weight = ns.stanceWeight;
                    lbW = ns.lowerBodyWeight;
                } else {
                    const float ein = Clampf(ns.time / 0.08f, 0.f, 1.f);
                    const float eout = Clampf((ns.duration - ns.time) / 0.14f, 0.f, 1.f);
                    weight = (ns.prevClipIdx >= 0) ? (std::min)(1.f, eout) : (std::min)(ein, eout);
                    lbW = 1.f;
                }

                float nYaw = 0.f, nPitch = 0.f;
                bool nHasLook = false;
                if (void* opp = FindSimObj(ns.opponentUid)) {
                    ComputeLookDelta(npc, opp, false, 0.65f, 0.28f, nYaw, nPitch, nHasLook);
                }
                addPose(cr, ns.clipIdx, sampleT, weight, ns.prevClipIdx, ns.prevClipTime, xf, lbW,
                        nHasLook, nYaw, nPitch, true);

                if (ns.state == NpcCombatState::Attack) {
                    addCtrl(ns.uid, ActionControllerOf(npc), false, true /*applyVel*/, false, ns.rootVel[0], ns.rootVel[1]);
                } else if (ns.state == NpcCombatState::Block || ns.state == NpcCombatState::Taunt) {
                    addCtrl(ns.uid, ActionControllerOf(npc), true /*freezePhysics*/, false, false, 0.f, 0.f);
                }
            }

            AcquireSRWLockExclusive(&gPoseLock);
            gPoseSlotCount = pcount;
            if (pcount) memcpy(gPoseSlots, pslots, pcount * sizeof(PoseSlot));
            gCarryRagdollSnap = gLastCarryRagdollSnap;
            ReleaseSRWLockExclusive(&gPoseLock);

            AcquireSRWLockExclusive(&gControlLock);
            gControlSlotCount = ccount;
            if (ccount) memcpy(gControlSlots, cslots, ccount * sizeof(ControlSlot));
            ReleaseSRWLockExclusive(&gControlLock);
        }

        static void ClearAllControlSnapshots()
        {
            AcquireSRWLockExclusive(&gPoseLock);
            gPoseSlotCount = 0;
            ReleaseSRWLockExclusive(&gPoseLock);
            AcquireSRWLockExclusive(&gControlLock);
            gControlSlotCount = 0;
            ReleaseSRWLockExclusive(&gControlLock);
        }

        // ---- 6. Target Acquisition & Geometry ----
        struct TargetInfo
        {
            void* actor = nullptr;
            uint32_t uid = 0;
            float pos[3]{};
            float dist2D = 1e9f;
            float yawToTarget = 0.f;
            bool isBehindTarget = false;
            bool isDowned = false;
            bool isAttackingPlayer = false;
        };

        static bool IsActorDowned(void* actor, uint32_t uid, const float rootPos[3])
        {
            for (const auto& r : gReactions) {
                if (r.uid == uid && r.isKnockdown) return true;
            }
            void* creature = CreatureOf(actor);
            if (!creature) return false;
            void* skel = Rd<void*>(creature, 0x1E0);
            if (!skel || !E.boneIndex) return false;
            const int pelvisIdx = E.boneIndex(skel, gHashPelvis);
            float ppos[3]{};
            if (pelvisIdx >= 0 && GetBoneWorldPos(creature, pelvisIdx, ppos)) {
                return (ppos[2] - rootPos[2]) < 0.55f;
            }
            return false;
        }

        static bool FindBestTarget(void* player, const float pPos[3], float pYaw, float maxRange,
            const float preferDir[2], bool hasPreferDir, TargetInfo& out, float omniRadius = 1.7f,
            bool skipDowned = false)
        {
            out = {};
            const double now = gSimNow.load(std::memory_order_relaxed);

            // Always prioritize the RMB/LT locked-on target if valid and within generous reach!
            if (gLockedTargetUid != 0) {
                void* so = FindSimObj(gLockedTargetUid);
                if (so && so != player && IsCharacterSimObject(so) && IsLivingCharacter(so) && !InVehicle(so)) {
                    qMatrix44 m{};
                    if (GetWorldMatrix(so, m)) {
                        const float tPos[3] = { m.m[3][0], m.m[3][1], m.m[3][2] };
                        if (fabsf(tPos[2] - pPos[2]) <= 1.85f) {
                            const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
                            const float d = std::hypot(dx, dy);
                            const bool downed = IsActorDowned(so, gLockedTargetUid, tPos);
                            if (d >= 0.05f && d <= maxRange + 0.75f && (!skipDowned || !downed)) {
                                const float ux = dx / d, uy = dy / d;
                                const float tfLen = (std::max)(0.01f, std::hypot(m.m[0][0], m.m[0][1]));
                                const float tfx = m.m[0][0] / tfLen, tfy = m.m[0][1] / tfLen;
                                out.actor = so;
                                out.uid = gLockedTargetUid;
                                memcpy(out.pos, tPos, sizeof(tPos));
                                out.dist2D = d;
                                out.yawToTarget = atan2f(dy, dx);
                                out.isBehindTarget = (tfx * (-ux) + tfy * (-uy)) < -0.30f;
                                out.isDowned = downed;
                                out.isAttackingPlayer = (TargetOf(so, kTargetAttacking) == player) ||
                                                        IsNpcWindingUpAgainstPlayer(gLockedTargetUid, SimUidOf(player));
                                return true;
                            }
                        }
                    }
                }
            }

            uint32_t uids[128]{};
            size_t count = 0;
            AcquireSRWLockShared(&gActorsLock);
            for (int i = 0; i < 128; ++i) {
                if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 3.5) {
                    uids[count++] = gWorldActors[i].uid;
                }
            }
            ReleaseSRWLockShared(&gActorsLock);

            const float fwdX = hasPreferDir ? preferDir[0] : cosf(pYaw);
            const float fwdY = hasPreferDir ? preferDir[1] : sinf(pYaw);

            float bestScore = 1e9f;
            for (size_t i = 0; i < count; ++i) {
                void* so = FindSimObj(uids[i]);
                if (!so || so == player || !IsCharacterSimObject(so) || !IsLivingCharacter(so) || InVehicle(so))
                    continue;
                qMatrix44 m{};
                if (!GetWorldMatrix(so, m)) continue;
                const float tPos[3] = { m.m[3][0], m.m[3][1], m.m[3][2] };
                if (fabsf(tPos[2] - pPos[2]) > 1.85f) continue;
                const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
                const float d = std::hypot(dx, dy);
                if (d > maxRange || d < 0.05f) continue;

                const bool downed = IsActorDowned(so, uids[i], tPos);
                if (skipDowned && downed) continue;

                const float ux = dx / d, uy = dy / d;
                const float align = ux * fwdX + uy * fwdY;
                // Allow nearby targets in 360 deg (<omniRadius), otherwise prefer front cone
                if (d > omniRadius && align < -0.20f) continue;

                const bool attackingMe = (TargetOf(so, kTargetAttacking) == player) ||
                                         IsNpcWindingUpAgainstPlayer(uids[i], SimUidOf(player));
                float score = d - align * 1.15f - (attackingMe ? 0.65f : 0.f);
                if (score < bestScore) {
                    bestScore = score;
                    out.actor = so;
                    out.uid = uids[i];
                    memcpy(out.pos, tPos, sizeof(tPos));
                    out.dist2D = d;
                    out.yawToTarget = atan2f(dy, dx);
                    // Behind check: dot(target_fwd, to_wei) < -0.30
                    const float tfLen = (std::max)(0.01f, std::hypot(m.m[0][0], m.m[0][1]));
                    const float tfx = m.m[0][0] / tfLen, tfy = m.m[0][1] / tfLen;
                    const float toWeiX = -ux, toWeiY = -uy;
                    out.isBehindTarget = (tfx * toWeiX + tfy * toWeiY) < -0.30f;
                    out.isDowned = downed;
                    out.isAttackingPlayer = attackingMe;
                }
            }
            return out.actor != nullptr;
        }

        // ---- 7. Impact Juice (Damage, Blood FX, Hitstop, Camera FOV Punch, Reactions) ----
        static void TriggerHitstopAndCamera(float hitstopSec, float fovPunchRad, double now)
        {
            if (gCfg.hitstop && hitstopSec > 0.005f) {
                // Keep hitstop snappy (<= 45ms) so heavy slams feel punchy without feeling like frame lag
                const float clampedStop = (std::min)(hitstopSec, 0.045f);
                gHitstopUntil = (std::max)(gHitstopUntil, now + static_cast<double>(clampedStop));
            }
            // UFG::Camera::mFOVOffset is in RADIANS! Clamp safely to [-0.08, +0.08] rad (~4.6 deg).
            const float clamped = Clampf(fovPunchRad, -0.08f, 0.08f);
            if (gCfg.cameraFx && fabsf(clamped) > 0.002f) {
                gFovPunchStart = now;
                gFovPunchPeak = clamped;
                gFovPunchDur = (fabsf(clamped) >= 0.045f) ? 0.26f : 0.18f;
                // Subtle native Sleeping Dogs camera impact rumble on heavy strikes, dropkicks, slams & counters
                if (E.camAddShake && E.director && fabsf(clamped) >= 0.032f) {
                    uint8_t* dir = E.director();
                    uint8_t* bcam = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;
                    if (bcam && Rd<uintptr_t>(bcam, 0) == Base() + kFollowCameraVtable) {
                        const float amp = Clampf(fabsf(clamped) * 5.2f, 0.12f, 0.30f);
                        E.camAddShake(bcam, amp);
                    }
                }
            }
        }

        static void SyncNativeLockTarget(void* player, void* desiredTarget)
        {
            if (!E.tsSetTarget) return;
            const uint32_t wantUid = desiredTarget ? SimUidOf(desiredTarget) : 0u;
            if (player == gSyncedLockPlayer && wantUid == gSyncedLockUid) return;

            // If player pointer changed, clear previous sync record without dereferencing stale player
            if (player != gSyncedLockPlayer) {
                gSyncedLockPlayer = player;
                gSyncedLockUid = 0u;
            }
            if (!player) return;

            if (uint8_t* ts = TargetingSystemOf(player)) {
                E.tsSetTarget(ts, kTargetFocus, desiredTarget);
                E.tsSetTarget(ts, kTargetLookAt, desiredTarget);
            }
            gSyncedLockUid = wantUid;
        }

        static void UpdateCameraEffects(void* player, void* focusTarget, bool lockHeld,
            bool inClinchOrPaired, bool runningFree, double now, float dt)
        {
            if (!E.director) return;
            uint8_t* dir = E.director();
            uint8_t* bcam = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;

            // Always restore previously applied FOV offset cleanly before updating (zero drift across camera cuts)
            if (gAppliedFovCam && fabsf(gAppliedFovDelta) > 1e-6f) {
                if (gAppliedFovCam == bcam) {
                    *reinterpret_cast<float*>(gAppliedFovCam + 0x50) -= gAppliedFovDelta;
                }
                gAppliedFovDelta = 0.f;
                gAppliedFovCam = nullptr;
            }

            if (!gCfg.cameraFx || !bcam) {
                gLockFovOffset = 0.f;
                gHasExpectedCamYaw = false;
                return;
            }

            const bool isFollowCam = (Rd<uintptr_t>(bcam, 0) == Base() + kFollowCameraVtable);

            // 1. Dynamic Lock-On / Clinch Combat FOV Zoom (smooth exponential lerp, ~0.18 s, zero pop!)
            float wantLockFov = 0.f;
            if (isFollowCam && !runningFree) {
                if (inClinchOrPaired && focusTarget) {
                    wantLockFov = -0.105f; // ~-6.0 deg tight cinematic grapple/slam framing
                } else if (lockHeld && focusTarget) {
                    wantLockFov = -0.095f; // ~-5.4 deg native Sleeping Dogs RMB lock-on focus zoom
                } else if (lockHeld) {
                    wantLockFov = -0.042f; // ~-2.4 deg subtle focus cue while scanning for target
                }
            }
            const float fovRate = (wantLockFov < gLockFovOffset) ? 7.5f : 5.5f;
            gLockFovOffset += (wantLockFov - gLockFovOffset) * (1.f - expf(-fovRate * dt));
            if (fabsf(gLockFovOffset) < 0.0004f && wantLockFov == 0.f) gLockFovOffset = 0.f;

            // 2. Impact FOV Punch envelope
            float punchDelta = 0.f;
            if (gFovPunchStart >= 0.0) {
                const float elapsed = static_cast<float>(now - gFovPunchStart);
                if (elapsed < 0.f || elapsed >= gFovPunchDur) {
                    gFovPunchStart = -10.0;
                } else {
                    const float u = elapsed / gFovPunchDur;
                    const float env = (u < 0.20f) ? (u / 0.20f) : (1.f - SmoothStep((u - 0.20f) / 0.80f));
                    punchDelta = Clampf(gFovPunchPeak * env, -0.08f, 0.08f);
                }
            }

            const float totalFovDelta = Clampf(gLockFovOffset + punchDelta, -0.17f, 0.08f);
            if (fabsf(totalFovDelta) > 0.0005f) {
                *reinterpret_cast<float*>(bcam + 0x50) += totalFovDelta;
                gAppliedFovDelta = totalFovDelta;
                gAppliedFovCam = bcam;
            }

            // 3. Smooth Target-Centered Lock-On Camera Framing via verified FollowCameraComponent::Orbit (0x3C9000)
            //    Uses Sleeping Dogs' own damped camera spring & wall collision; gently backs off whenever the player
            //    actively orbits with the mouse or right stick so camera control NEVER feels stiff or fought!
            if (!isFollowCam || !E.followCamOrbit || !player || !focusTarget || (!lockHeld && !inClinchOrPaired)) {
                gHasExpectedCamYaw = false;
                return;
            }

            float pPos[3]{}, tPos[3]{};
            if (!GetPos(player, pPos) || !GetPos(focusTarget, tPos)) {
                gHasExpectedCamYaw = false;
                return;
            }

            // Verified FollowCameraComponent spring-target eye (+0x1934) and look (+0x19AC) used directly by 0x3C9000
            const float eyeX = Rd<float>(bcam, 0x1934);
            const float eyeY = Rd<float>(bcam, 0x1938);
            const float eyeZ = Rd<float>(bcam, 0x193C);
            const float lookX = Rd<float>(bcam, 0x19AC);
            const float lookY = Rd<float>(bcam, 0x19B0);
            const float lookZ = Rd<float>(bcam, 0x19B4);
            const float dxEL = eyeX - lookX;
            const float dyEL = eyeY - lookY;
            const float dzEL = eyeZ - lookZ;
            const float horizEL = std::hypot(dxEL, dyEL);
            if (horizEL < 0.25f) {
                gHasExpectedCamYaw = false;
                return;
            }

            const float curCamYaw = atan2f(-dyEL, -dxEL);
            const float curElev   = atan2f(dzEL, horizEL);

            // Detect active player mouse/stick orbit and yield smoothly for 0.35 s
            if (gHasExpectedCamYaw) {
                const float userDelta = fabsf(WrapAngle(curCamYaw - gExpectedCamYaw));
                if (userDelta > 0.015f) {
                    gLastUserCamMoveAt = now;
                }
            }
            const float userYield = ((now - gLastUserCamMoveAt) < 0.35) ? 0.15f : 1.0f;

            // Frame combat midpoint biased toward locked opponent so both Jason/Wei and opponent stay centered
            const float midX = pPos[0] * 0.30f + tPos[0] * 0.70f;
            const float midY = pPos[1] * 0.30f + tPos[1] * 0.70f;
            const float toMidX = midX - eyeX;
            const float toMidY = midY - eyeY;
            const float wantYaw = (toMidX * toMidX + toMidY * toMidY > 0.36f)
                ? atan2f(toMidY, toMidX)
                : atan2f(tPos[1] - pPos[1], tPos[0] - pPos[0]);

            const float yawErr = WrapAngle(wantYaw - curCamYaw);
            const float yawRate = (inClinchOrPaired ? 3.2f : 5.2f) * userYield;
            const float yawAlpha = 1.f - expf(-yawRate * dt);
            const float maxYawStep = (inClinchOrPaired ? 1.8f : 3.2f) * dt;
            const float dYaw = Clampf(yawErr * yawAlpha, -maxYawStep, maxYawStep);

            // Gently keep elevation in a clean over-the-shoulder combat viewing band [0.18, 0.34] rad (~10..19 deg)
            // without overriding normal modest vertical mouse look
            const float bandElev = Clampf(curElev, 0.18f, 0.34f);
            const float elevErr = bandElev - curElev;
            const float pitchAlpha = 1.f - expf(-3.0f * userYield * dt);
            const float dPitch = (fabsf(elevErr) > 0.005f)
                ? Clampf(elevErr * pitchAlpha, -1.2f * dt, 1.2f * dt)
                : 0.f;

            if (fabsf(dYaw) > 1e-4f || fabsf(dPitch) > 1e-4f) {
                E.followCamOrbit(bcam, dPitch, dYaw);
            }
            gExpectedCamYaw = WrapAngle(curCamYaw + dYaw);
            gHasExpectedCamYaw = true;
        }

        static void LaunchVictimIntoNativeRagdoll(void* victim, const float vel[3],
            int holdClipIdx = -1, float holdClipTime = 0.f, bool applyCarryRagdoll = false)
        {
            if (!victim || !IsCharacterSimObject(victim)) return;

            const uint32_t uid = SimUidOf(victim);
            if (uid) {
                gReactions.erase(std::remove_if(gReactions.begin(), gReactions.end(),
                    [uid](const VictimReaction& r) { return r.uid == uid; }), gReactions.end());
                gPendingRagdolls.erase(std::remove_if(gPendingRagdolls.begin(), gPendingRagdolls.end(),
                    [uid](const PendingRagdollImpulse& p) { return p.uid == uid; }), gPendingRagdolls.end());
            }

            // Defensively clear any pre-existing native paired grapple on victim
            if (E.clearPairedGrapple) {
                if (uint8_t* cpc = CharPhysCompOf(victim)) E.clearPairedGrapple(cpc);
            }

            // Always play pure Ragdoll (NEVER RagdollWithImpulse which reads stale HitRecord!)
            if (E.playActionNode) {
                if (uint8_t* cc = CharControllerOf(victim)) {
                    E.playActionNode(cc, "\\Global\\HitTree\\PostHit\\Ragdoll\\Ragdoll");
                }
            }

            // Ensure RagdollComponent is acquired once (subsequent frames poll RagdollCompOf without refcount bump)
            if (E.ragdollAcquire) {
                E.ragdollAcquire(victim);
            }

            const float v[3] = {
                vel ? vel[0] : 0.f,
                vel ? vel[1] : 0.f,
                vel ? vel[2] : 0.f
            };
            // ALWAYS enqueue into gPendingRagdolls so PublishRuntimeSnapshots holds the victim's floor-impact
            // pose through RagdollComponent::Update (0x591620) until rc+0x88 <= 1!
            if (uid) {
                const double now = gSimNow.load(std::memory_order_relaxed);
                PendingRagdollImpulse p{};
                p.uid          = uid;
                p.creature     = CreatureOf(victim);
                p.holdClipIdx  = holdClipIdx;
                p.holdClipTime = holdClipTime;
                p.vel[0]       = v[0];
                p.vel[1]       = v[1];
                p.vel[2]       = v[2];
                p.expireAt     = now + 0.50;
                p.applyCarryRagdoll = applyCarryRagdoll;
                gPendingRagdolls.push_back(p);
            }

            if (gCfg.debugLog) {
                Log("expanded_movesets: launched uid=%08X into native ragdoll (holdClip=%d@%.2fs vel=%.2f,%.2f,%.2f carryRag=%d)",
                    uid, holdClipIdx, holdClipTime, v[0], v[1], v[2], applyCarryRagdoll ? 1 : 0);
            }
        }

        static void ProcessPendingRagdolls(double now)
        {
            for (size_t i = 0; i < gPendingRagdolls.size();) {
                const auto& p = gPendingRagdolls[i];
                if (now > p.expireAt) {
                    gPendingRagdolls.erase(gPendingRagdolls.begin() + i);
                    continue;
                }
                void* victim = FindSimObj(p.uid);
                if (!victim || !IsCharacterSimObject(victim)) {
                    gPendingRagdolls.erase(gPendingRagdolls.begin() + i);
                    continue;
                }
                uint8_t* rc = RagdollCompOf(victim);
                // Wait until Havok ragdoll instance (+0x70) exists AND enters active dynamic state (+0x88 <= 1:
                // 0 = STATE_VELOCITY_TRACKING or 1 = STATE_POWERED_TRACKING — already initialized from our flat pose!)
                if (!rc || Rd<void*>(rc, 0x70) == nullptr || Rd<uint32_t>(rc, 0x88) > 1u) {
                    ++i;
                    continue;
                }

                const float vMag = sqrtf(p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]);
                if (vMag > 0.05f && E.ragdollApplyImpulse) {
                    // Distribute realistic impulse across Bip01 Pelvis (bone 1, ~13kg) and Bip01 Spine1 (bone 6, ~13kg)
                    constexpr float kBoneMass = 13.0f;
                    const float imp[3] = { p.vel[0] * kBoneMass, p.vel[1] * kBoneMass, p.vel[2] * kBoneMass };

                    void* creature = CreatureOf(victim);
                    float rootPos[3]{};
                    GetPos(victim, rootPos);
                    float pelvisPos[3]{};
                    if (!GetBoneWorldPos(creature, 1, pelvisPos)) {
                        pelvisPos[0] = rootPos[0]; pelvisPos[1] = rootPos[1]; pelvisPos[2] = rootPos[2] + 0.90f;
                    }
                    float spinePos[3]{};
                    if (!GetBoneWorldPos(creature, 6, spinePos)) {
                        spinePos[0] = rootPos[0]; spinePos[1] = rootPos[1]; spinePos[2] = rootPos[2] + 1.20f;
                    }

                    E.ragdollApplyImpulse(rc, 1, pelvisPos, imp);
                    E.ragdollApplyImpulse(rc, 6, spinePos, imp);

                    if (gCfg.debugLog) {
                        Log("expanded_movesets: applied dynamic ragdoll vel (%.2f,%.2f,%.2f) on bones 1&6 for uid=%08X",
                            p.vel[0], p.vel[1], p.vel[2], p.uid);
                    }
                }
                gPendingRagdolls.erase(gPendingRagdolls.begin() + i);
            }
        }

        static void ComputePairedRagdollVelocity(const MoveSpec& spec, float anchorYaw, float outVel[3])
        {
            const float ux = cosf(anchorYaw);
            const float uy = sinf(anchorYaw);
            const char* nm = spec.attClip ? spec.attClip : "";

            // Rear throw releases while standing at shove peak -> strong forward launch into ragdoll!
            if (strcmp(nm, "rear_throw_att") == 0) {
                outVel[0] = ux * 3.2f;
                outVel[1] = uy * 3.2f;
                outVel[2] = 0.5f;
                return;
            }
            // Grounded-at-release heavy strikes / throws / clotheslines / takedowns:
            // natural pavement slide & floor settle (ZERO upward pop back into the air!)
            if (strcmp(nm, "combo_4_uppercut_att") == 0 || strcmp(nm, "heavy_roundhouse_att") == 0 ||
                strcmp(nm, "running_clothesline_att") == 0 || strcmp(nm, "rear_takedown_ko_att") == 0 ||
                strcmp(nm, "hip_throw_att") == 0 || strcmp(nm, "combo_throw_att") == 0) {
                outVel[0] = ux * 1.15f;
                outVel[1] = uy * 1.15f;
                outVel[2] = -0.6f;
                return;
            }
            // Slams / Suplexes / Spinebuster / Bodyslam / Powerbomb / Rock Bottom / Spear / Counters:
            // weighty natural floor settle, zero flying into space!
            outVel[0] = ux * 0.85f;
            outVel[1] = uy * 0.85f;
            outVel[2] = -0.6f;
        }

        static void TriggerNativeStaggerHitReaction(void* player, void* victim, int attackTypeId,
            const float hitPos[3], const float hitDir[3])
        {
            if (!victim || !IsLivingCharacter(victim) ||
                !E.handleHitReaction || !E.hitRecordCtor || !E.hitRecordDtor) return;
            uint8_t* hrc = HitReactCompOf(victim);
            if (!hrc) return;

            float dir[3] = { hitDir[0], hitDir[1], hitDir[2] };
            const float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (len > 1e-4f) { dir[0] /= len; dir[1] /= len; dir[2] /= len; }
            else { dir[0] = 1.f; dir[1] = 0.f; dir[2] = 0.f; }

            // Compute true lateral hit direction (0=Front, 1=Right, 2=Left, 3=Back) and mHitFromBehind
            int32_t lateralId = 0;
            uint8_t hitFromBehind = 0;
            qMatrix44 vm{};
            if (GetWorldMatrix(victim, vm)) {
                const float fLen = (std::max)(0.01f, std::hypot(vm.m[0][0], vm.m[0][1]));
                const float vfx = vm.m[0][0] / fLen, vfy = vm.m[0][1] / fLen;
                const float vrx = vfy, vry = -vfx; // +X fwd, +Y left, +Z up -> right = (fy, -fx)
                const float toAttX = -dir[0], toAttY = -dir[1];
                const float fwdDot   = vfx * toAttX + vfy * toAttY;
                const float rightDot = vrx * toAttX + vry * toAttY;
                if (fwdDot < -0.5f) {
                    lateralId = 3; // Back
                    hitFromBehind = 1;
                } else if (fabsf(rightDot) > fabsf(fwdDot)) {
                    lateralId = (rightDot >= 0.f) ? 1 : 2; // 1=Right, 2=Left
                } else {
                    lateralId = 0; // Front
                }
            }

            int spineIdx = 6;
            if (void* creature = CreatureOf(victim)) {
                if (void* skel = Rd<void*>(creature, 0x1E0); skel && E.boneIndex) {
                    const int idx = E.boneIndex(skel, gHashSpine1);
                    if (idx >= 0) spineIdx = idx;
                }
            }

            alignas(16) uint8_t hr[0x128]{};
            E.hitRecordCtor(hr);

            // Link mAttacker (qSafePointer<SimObject> at hr+0x10) into player+0x08 intrusive safe-pointer list
            if (player) {
                uint8_t* head = static_cast<uint8_t*>(player) + 0x08;
                uint8_t* prev = *reinterpret_cast<uint8_t**>(head + 0x00);
                uint8_t* node = hr + 0x10;
                if (prev && reinterpret_cast<uintptr_t>(prev) > 0x10000u) {
                    *reinterpret_cast<uint8_t**>(node + 0x00) = prev;
                    *reinterpret_cast<uint8_t**>(node + 0x08) = head;
                    *reinterpret_cast<uint8_t**>(prev + 0x08) = node;
                    *reinterpret_cast<uint8_t**>(head + 0x00) = node;
                    *reinterpret_cast<void**>(node + 0x10)    = player;
                }
            }

            *reinterpret_cast<int32_t*>(hr + 0x04) = attackTypeId; // 10=PlayerStrike, 11=Heavy
            *reinterpret_cast<int32_t*>(hr + 0x08) = 0;            // Damage already deducted by ApplyMoveDamage
            *reinterpret_cast<float*>(hr + 0x28)   = 0.0f;         // mTimeSinceHit
            *reinterpret_cast<int32_t*>(hr + 0x30) = lateralId;    // 0=Front, 1=Right, 2=Left, 3=Back
            *reinterpret_cast<int32_t*>(hr + 0x34) = 1;            // mHorizontalID = Mid
            *reinterpret_cast<uint8_t*>(hr + 0x38) = hitFromBehind;
            *reinterpret_cast<int32_t*>(hr + 0x44) = spineIdx;     // mHitBone
            float* hp = reinterpret_cast<float*>(hr + 0x48);
            float* hd = reinterpret_cast<float*>(hr + 0x54);
            float* hn = reinterpret_cast<float*>(hr + 0x60);
            hp[0] = hitPos[0]; hp[1] = hitPos[1]; hp[2] = hitPos[2];
            hd[0] = dir[0];    hd[1] = dir[1];    hd[2] = dir[2];
            hn[0] = -dir[0];   hn[1] = -dir[1];   hn[2] = -dir[2];
            *reinterpret_cast<int32_t*>(hr + 0xF8) = spineIdx;     // mEffectBone

            // Mark previous hit record processed so combo follow-ups are never rejected by priority check
            *(hrc + 0xB8) = 1;

            E.handleHitReaction(hrc, hr);
            E.hitRecordDtor(hr); // Immediately unlink mAttacker before stack unwind!
        }

        static bool IsKickSpec(const MoveSpec& spec)
        {
            return spec.kind == MoveKind::Dropkick ||
                   spec.impactSfx == kSfxKickBody ||
                   spec.impactSfx == kSfxKickKO ||
                   spec.impactSfx == kSfxKickHeadKO;
        }

        static void SpawnImpactFx(void* victim, const float dir[3], MoveKind kind, bool isKick, bool isHeavyOrKo,
            bool isSlamCounter = false)
        {
            if (!E.createFX || !victim) return;
            float pos[3]{};
            void* creature = CreatureOf(victim);
            void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
            const int spineIdx = (skel && E.boneIndex) ? E.boneIndex(skel, gHashSpine1) : -1;
            if (!(spineIdx >= 0 && GetBoneWorldPos(creature, spineIdx, pos))) {
                if (!GetPos(victim, pos)) return;
                pos[2] += 1.0f;
            }

            float groundPos[3] = { pos[0], pos[1], pos[2] };
            float gz = groundPos[2];
            if (GroundZ(pos, victim, gz)) {
                groundPos[2] = gz + 0.05f;
            } else {
                float rPos[3]{};
                if (GetPos(victim, rPos)) groundPos[2] = rPos[2] + 0.05f;
            }

            float nrm[3] = { dir[0], dir[1], dir[2] + 0.35f };
            const float l = sqrtf(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
            if (l > 1e-4f) { nrm[0] /= l; nrm[1] /= l; nrm[2] /= l; }
            else { nrm[0] = 0.f; nrm[1] = 0.f; nrm[2] = 1.f; }
            const float upNrm[3] = { 0.f, 0.f, 1.f };

            void* fxMgr = reinterpret_cast<void*>(Base() + kFXManager);

            switch (kind) {
            case MoveKind::RearGrabEnter:
            case MoveKind::FrontClinchEnter:
                E.createFX(fxMgr, kFxMeleeSmallDust, pos, nrm, 0xFFFFFFFFu, nullptr);
                break;

            case MoveKind::LightStrike:
                E.createFX(fxMgr, kFxMeleeBodyStrike, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, isKick ? kFxKickDust : kFxPunchDust, pos, nrm, 0xFFFFFFFFu, nullptr);
                if (isHeavyOrKo) {
                    E.createFX(fxMgr, kFxBloodSpray, pos, nrm, 0xFFFFFFFFu, nullptr);
                }
                break;

            case MoveKind::HeavyStrike:
                E.createFX(fxMgr, kFxMeleeBodyStrike, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, isKick ? kFxKickDust : kFxPunchDust, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, kFxBloodSpray, pos, nrm, 0xFFFFFFFFu, nullptr);
                if (isHeavyOrKo) {
                    E.createFX(fxMgr, kFxFinalKillDust, pos, upNrm, 0xFFFFFFFFu, nullptr);
                }
                break;

            case MoveKind::Dropkick:
                E.createFX(fxMgr, kFxKickDust, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, kFxMeleeBodyStrike, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, kFxBloodSpray, pos, nrm, 0xFFFFFFFFu, nullptr);
                break;

            case MoveKind::Slam:
            case MoveKind::Suplex:
            case MoveKind::Spear:
            case MoveKind::Throw:
                // Keep at most 2 lightweight particle emitters on slams (stacking 5 simultaneous emitters caused impact hitching!)
                E.createFX(fxMgr, kFxBodySlamDust, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                if (isHeavyOrKo) {
                    E.createFX(fxMgr, kFxHeadSlamConcrete, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                }
                break;

            case MoveKind::Counter:
                if (isSlamCounter) {
                    E.createFX(fxMgr, kFxBodySlamDust, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                    if (isHeavyOrKo) {
                        E.createFX(fxMgr, kFxHeadSlamConcrete, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                    }
                } else {
                    E.createFX(fxMgr, kFxMeleeBodyStrike, pos, nrm, 0xFFFFFFFFu, nullptr);
                    E.createFX(fxMgr, kFxPunchDust, pos, nrm, 0xFFFFFFFFu, nullptr);
                }
                break;

            case MoveKind::Ground:
                E.createFX(fxMgr, kFxBodySlamDust, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, kFxMeleeBodyStrike, pos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, kFxBloodSpray, pos, nrm, 0xFFFFFFFFu, nullptr);
                if (isHeavyOrKo) {
                    E.createFX(fxMgr, kFxHeadSlamConcrete, groundPos, upNrm, 0xFFFFFFFFu, nullptr);
                }
                break;
            }
        }

        static void StartVictimReaction(void* victim, const char* reactClipName,
            const float knockDir[2], float knockSpeed, float faceYaw)
        {
            if (!victim || !reactClipName || !IsLivingCharacter(victim)) return;
            const int idx = FindClip(reactClipName);
            if (idx < 0) return;

            const uint32_t uid = SimUidOf(victim);
            if (!uid) return;

            // Replace any existing reaction on the same victim
            gReactions.erase(std::remove_if(gReactions.begin(), gReactions.end(),
                [uid](const VictimReaction& r) { return r.uid == uid; }), gReactions.end());

            if (gReactions.size() >= kMaxReactions) {
                gReactions.erase(gReactions.begin());
            }

            VictimReaction r{};
            r.uid              = uid;
            r.creature         = CreatureOf(victim);
            r.actionController = ActionControllerOf(victim);
            r.clipIdx          = idx;
            r.time             = 0.f;
            r.duration         = gClips[idx].duration;
            r.knockVel[0]      = knockDir[0] * knockSpeed;
            r.knockVel[1]      = knockDir[1] * knockSpeed;
            r.knockDur         = (knockSpeed > 0.1f) ? 0.28f : 0.f;
            r.facingYaw        = faceYaw;
            const bool isKdFront    = (strcmp(reactClipName, "react_knockdown_front") == 0) ||
                                      (strcmp(reactClipName, "npc_react_kd_front") == 0);
            const bool isKdBack     = (strcmp(reactClipName, "npc_react_kd_back") == 0);
            const bool isKoFront    = (strcmp(reactClipName, "react_ko_front") == 0);
            const bool isNpcKoFront = (strcmp(reactClipName, "npc_react_ko_front") == 0);
            const bool isNpcKoBack  = (strcmp(reactClipName, "npc_react_ko_back") == 0);
            r.isKnockdown      = isKdFront || isKdBack || isKoFront || isNpcKoFront || isNpcKoBack;
            r.groundThudSec    = isKdFront ? 0.933f
                               : (isKdBack ? 0.767f
                               : (isNpcKoFront ? 1.133f
                               : (isNpcKoBack ? 0.633f
                               : (isKoFront ? 0.70f : 0.f))));
            r.groundThudFired  = false;
            gReactions.push_back(r);
            if (NpcCombatSlot* ns = FindNpcSlot(uid)) {
                ClearNpcSlot(*ns);
            }
        }

        static const char* PickVariedNpcReactionClip(void* target, const float hitDir[3],
            bool isHeavy, bool isLethal, uint32_t seed)
        {
            bool fromBehind = false;
            float rightDot = 0.f;
            qMatrix44 vm{};
            if (target && GetWorldMatrix(target, vm)) {
                const float fLen = (std::max)(0.01f, std::hypot(vm.m[0][0], vm.m[0][1]));
                const float vfx = vm.m[0][0] / fLen, vfy = vm.m[0][1] / fLen;
                const float vrx = vfy, vry = -vfx;
                const float toAttX = -hitDir[0], toAttY = -hitDir[1];
                fromBehind = (vfx * toAttX + vfy * toAttY) < -0.35f;
                rightDot   = vrx * toAttX + vry * toAttY;
            }
            if (isLethal) {
                const char* c = fromBehind ? "npc_react_ko_back" : "npc_react_ko_front";
                if (FindClip(c) >= 0) return c;
                return "react_ko_front";
            }
            if (isHeavy) {
                const char* c = fromBehind ? "npc_react_kd_back" : "npc_react_kd_front";
                if (FindClip(c) >= 0) return c;
                return "react_knockdown_front";
            }
            const char* c = "npc_react_stumble_front";
            if (rightDot > 0.35f)       c = "npc_react_stumble_right";
            else if (rightDot < -0.35f) c = "npc_react_stumble_left";
            else if ((seed % 3u) == 1u) c = "npc_react_stumble_left";
            else if ((seed % 3u) == 2u) c = "npc_react_stumble_right";
            if (FindClip(c) >= 0) return c;
            return "react_light_front";
        }

        static bool TryNpcBlockIncomingStrike(void* player, void* target, MoveKind kind, double now)
        {
            if (!gCfg.npcOpgCombat || kind != MoveKind::LightStrike || !player || !target) return false;
            const uint32_t uid = SimUidOf(target);
            NpcCombatSlot* ns = FindNpcSlot(uid);
            if (!ns || ns->state != NpcCombatState::Stance) return false;

            float pPos[3]{}, tPos[3]{};
            qMatrix44 tm{};
            if (!GetPos(player, pPos) || !GetWorldMatrix(target, tm)) return false;
            tPos[0] = tm.m[3][0]; tPos[1] = tm.m[3][1]; tPos[2] = tm.m[3][2];
            const float dx = pPos[0] - tPos[0], dy = pPos[1] - tPos[1];
            const float d = std::hypot(dx, dy);
            if (d < 0.05f) return false;
            const float tfLen = (std::max)(0.01f, std::hypot(tm.m[0][0], tm.m[0][1]));
            const float dot = (tm.m[0][0] / tfLen) * (dx / d) + (tm.m[0][1] / tfLen) * (dy / d);
            if (dot < 0.35f) return false; // Must be facing attacker to block!

            const uint32_t roll = (uid * 2654435761u ^ static_cast<uint32_t>(now * 31.0)) % 100u;
            const uint32_t chance = (ns->style == NpcStyle::Striker || ns->style == NpcStyle::Brute) ? 28u : 18u;
            if (roll >= chance) return false;

            const char* blockName = ((roll & 1u) == 0u) ? "npc_block_torso" : "npc_block_head";
            int blkIdx = FindClip(blockName);
            if (blkIdx < 0) blkIdx = FindClip("npc_block_torso");
            if (blkIdx < 0) return false;

            ns->prevClipIdx   = ns->clipIdx;
            ns->prevClipTime  = (ns->duration > 1e-4f) ? fmodf(ns->time, ns->duration) : ns->time;
            ns->crossfadeDur  = 0.08f;
            ns->crossfadeTime = 0.f;
            ns->state         = NpcCombatState::Block;
            ns->clipIdx       = blkIdx;
            ns->time          = 0.f;
            ns->duration      = (std::min)(gClips[blkIdx].duration, 0.85f);
            ns->cancelSec     = 0.65f;
            ns->nextAttackAt  = (std::max)(ns->nextAttackAt, now + 0.75);
            ns->rootVel[0]    = ns->rootVel[1] = 0.f;
            return true;
        }

        static bool ApplyMoveDamage(void* player, void* victim, int baseDmg, const float hitDir[3],
            MoveKind kind, bool isKick, bool isSlamCounter, int* scaledDmgOut = nullptr)
        {
            if (!victim || !E.applyHealthDmg) return false;
            uint8_t* health = HealthCompOf(victim);
            if (!health) return false;
            const int scaled = (std::max)(1, static_cast<int>(lroundf(static_cast<float>(baseDmg) * DamageScale())));
            if (scaledDmgOut) *scaledDmgOut = scaled;
            E.applyHealthDmg(health, scaled, player, nullptr, false);
            const bool killed = !IsLivingCharacter(victim);
            const bool heavyOrKo = killed || baseDmg >= 32;
            SpawnImpactFx(victim, hitDir, kind, isKick, heavyOrKo, isSlamCounter);
            return killed;
        }

        struct WorldMeleeHit
        {
            void* rigid = nullptr;
            void* rbComp = nullptr;
            void* hitObj = nullptr;
            float hitPos[3]{};
            float frac = 1.f;
            bool  hit = false;
        };

        static WorldMeleeHit CastWorldMeleeRay(const float from[3], const float to[3], void* player, int layer)
        {
            WorldMeleeHit out{};
            if (!E.initRay || !E.castRay) return out;
            void* physics = *reinterpret_cast<void**>(Base() + kPhysicsSystem);
            if (!physics) return out;
            alignas(16) uint8_t ray[0x120]{};
            *reinterpret_cast<float*>(ray + 0x40) = 1.f;
            for (size_t off : { 0x44u, 0x50u, 0x98u })
                *reinterpret_cast<uint32_t*>(ray + off) = UINT32_MAX;
            E.initRay(ray, from, to, layer);
            if (!E.castRay(physics, ray)) return out;

            void* rigid = Rd<void*>(ray, 0xB8);
            void* userData = (rigid && reinterpret_cast<uintptr_t>(rigid) > 0x10000u) ? Rd<void*>(rigid, 0x18) : nullptr;
            void* rbComp = (userData && reinterpret_cast<uintptr_t>(userData) > 0x10000u) ? Rd<void*>(userData, 0x18) : nullptr;
            void* hitObj = (rbComp && reinterpret_cast<uintptr_t>(rbComp) > 0x10000u) ? Rd<void*>(rbComp, 0x28) : nullptr;
            if (!hitObj || hitObj == player || IsCharacterSimObject(hitObj)) return out;

            out.rigid = rigid;
            out.rbComp = rbComp;
            out.hitObj = hitObj;
            out.frac = Clampf(Rd<float>(ray, 0xB4), 0.f, 1.f);
            for (int k = 0; k < 3; ++k) {
                out.hitPos[k] = from[k] + (to[k] - from[k]) * out.frac;
            }
            out.hit = true;
            return out;
        }

        static bool ApplyWorldMeleeImpact(void* player, const float pPos[3], float attackYaw,
            float dmg, bool isHeavy, bool isKick, double now, bool playFeedback, float maxRange = 1.65f)
        {
            const float fwd[3] = { cosf(attackYaw), sinf(attackYaw), 0.f };
            WorldMeleeHit best{};
            const float heights[2] = { 1.15f, 0.70f };
            for (float zOff : heights) {
                const float from[3] = { pPos[0] + fwd[0] * 0.15f, pPos[1] + fwd[1] * 0.15f, pPos[2] + zOff };
                const float to[3]   = { pPos[0] + fwd[0] * maxRange, pPos[1] + fwd[1] * maxRange, pPos[2] + zOff };
                WorldMeleeHit h = CastWorldMeleeRay(from, to, player, 25);
                if (!h.hit) h = CastWorldMeleeRay(from, to, player, 19);
                if (h.hit && (!best.hit || h.frac < best.frac)) {
                    best = h;
                }
            }
            if (!best.hit || !best.hitObj) return false;

            const uint16_t flags = Rd<uint16_t>(best.hitObj, 0x4C);
            void* vehEff = VehicleEffectsCompOf(best.hitObj);
            const bool isVehicle = ((flags & 0x8000u) != 0) || (vehEff != nullptr);
            const bool validRb = (best.rbComp != nullptr && best.rigid != nullptr &&
                                  Rd<void*>(best.rbComp, 0xA8) == best.rigid &&
                                  Rd<void*>(best.rigid, 0x128) != nullptr);

            const float nrm[3] = { -fwd[0], -fwd[1], 0.25f };
            void* fxMgr = E.createFX ? reinterpret_cast<void*>(Base() + kFXManager) : nullptr;

            auto addSubtleShake = [&](float amp) {
                if (!gCfg.cameraFx || !E.camAddShake || !E.director) return;
                uint8_t* dir = E.director();
                uint8_t* bcam = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;
                if (bcam && Rd<uintptr_t>(bcam, 0) == Base() + kFollowCameraVtable) {
                    E.camAddShake(bcam, amp);
                }
            };

            if (isVehicle) {
                if (vehEff && E.vehMeleeDmg) {
                    E.vehMeleeDmg(vehEff, best.hitPos, isHeavy ? 14.0f : 9.0f, isHeavy ? 1.8f : 1.0f);
                }
                if ((isHeavy || isKick) && vehEff && E.vehDamageGlass) {
                    E.vehDamageGlass(vehEff, best.hitPos);
                }
                if (E.applyHealthDmg) {
                    if (uint8_t* h = AnyHealthCompOf(best.hitObj)) {
                        const int vDmg = (std::max)(1, static_cast<int>(lroundf(dmg * 0.45f)));
                        E.applyHealthDmg(h, vDmg, player, nullptr, false);
                    }
                }
                if (validRb && E.rbApplyLinImp) {
                    const float mag = isHeavy ? 650.f : 320.f;
                    const float impulse[3] = { fwd[0] * mag, fwd[1] * mag, isHeavy ? 55.f : 25.f };
                    E.rbApplyLinImp(best.rbComp, impulse, best.hitPos);
                }
                if (fxMgr) {
                    E.createFX(fxMgr, kFxMeleeSmallDust, best.hitPos, nrm, 0xFFFFFFFFu, nullptr);
                    E.createFX(fxMgr, isKick ? kFxKickDust : kFxPunchDust, best.hitPos, nrm, 0xFFFFFFFFu, nullptr);
                }
                if (playFeedback) {
                    PlayCombatSfx(player, isHeavy ? kSfxBodySlam : (isKick ? kSfxKickBody : kSfxPunchBody));
                    TriggerHitstopAndCamera(isHeavy ? 0.032f : 0.020f, isHeavy ? -0.034f : -0.020f, now);
                    addSubtleShake(isHeavy ? 0.22f : 0.12f);
                    gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.0);
                }
                if (gCfg.debugLog) {
                    Log("expanded_movesets: vehicle melee impact obj=%p vehEff=%p heavy=%d",
                        best.hitObj, vehEff, isHeavy ? 1 : 0);
                }
                return true;
            }

            // Non-character dynamic / destructible prop or structure
            if (!validRb) return false;
            const uint32_t motionFlags = Rd<uint32_t>(best.rbComp, 0x108) & 0x3C0u;
            const bool isDynamic = (motionFlags == 0x100u || motionFlags == 0x80u); // Dynamic or Keyframed
            const bool hasFracture = (Rd<void*>(best.rbComp, 0xF0) != nullptr);
            uint8_t* propHealth = AnyHealthCompOf(best.hitObj);
            if (!isDynamic && !hasFracture && !propHealth) return false; // Never damage/fracture static terrain!

            if (propHealth && E.applyHealthDmg) {
                const int pDmg = (std::max)(1, static_cast<int>(lroundf(dmg * 1.2f)));
                E.applyHealthDmg(propHealth, pDmg, player, nullptr, false);
            }
            if (isDynamic && E.rbApplyLinImp) {
                const float mag = isHeavy ? 180.f : 90.f;
                const float impulse[3] = { fwd[0] * mag, fwd[1] * mag, isHeavy ? 45.f : 35.f };
                E.rbApplyLinImp(best.rbComp, impulse, best.hitPos);
            }
            if (hasFracture && E.rbFracturePart && (isHeavy || isKick || dmg >= 18.f)) {
                E.rbFracturePart(best.rbComp, 0u);
            }
            if (fxMgr) {
                E.createFX(fxMgr, kFxMeleeSmallDust, best.hitPos, nrm, 0xFFFFFFFFu, nullptr);
                E.createFX(fxMgr, isKick ? kFxKickDust : kFxPunchDust, best.hitPos, nrm, 0xFFFFFFFFu, nullptr);
            }
            if (playFeedback) {
                PlayCombatSfx(player, isHeavy ? kSfxBodySlam : (isKick ? kSfxKickBody : kSfxPunchBody));
                TriggerHitstopAndCamera(isHeavy ? 0.026f : 0.016f, isHeavy ? -0.028f : -0.016f, now);
                addSubtleShake(isHeavy ? 0.18f : 0.10f);
                gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 2.5);
            }
            if (gCfg.debugLog) {
                Log("expanded_movesets: prop melee impact obj=%p dyn=%d frac=%d hp=%d heavy=%d",
                    best.hitObj, isDynamic ? 1 : 0, hasFracture ? 1 : 0, propHealth ? 1 : 0, isHeavy ? 1 : 0);
            }
            return true;
        }

        static void FireMoveImpact(void* player, void* pairedVictim, double now)
        {
            if (gMove.impactFired) return;
            gMove.impactFired = true;

            float pPos[3]{};
            if (!GetPos(player, pPos)) return;
            const float pYaw = GetYaw(player);
            const float fwd[3] = { cosf(pYaw), sinf(pYaw), 0.f };
            const bool isKick = IsKickSpec(gMove.spec);

            if (gMove.state == CombatState::Paired) {
                if (pairedVictim && IsLivingCharacter(pairedVictim)) {
                    MarkNpcProvoked(gMove.victimUid, now);
                    const float dir[3] = { cosf(gMove.anchorYaw), sinf(gMove.anchorYaw), 0.25f };
                    int scaledDmg = 0;
                    const bool killed = ApplyMoveDamage(player, pairedVictim, gMove.spec.baseDamage, dir,
                        gMove.spec.kind, isKick, gMove.spec.endsWithRagdoll, &scaledDmg);
                    if (gMove.spec.impactSfx)  PlayCombatSfx(pairedVictim, gMove.spec.impactSfx);
                    if (gMove.spec.impactSfx2) PlayCombatSfx(pairedVictim, gMove.spec.impactSfx2);
                    TriggerHitstopAndCamera(gMove.spec.hitstopSec, gMove.spec.fovPunch, now);
                    const bool heavyHit = (gMove.spec.kind != MoveKind::LightStrike) || killed || gMove.spec.baseDamage >= 30;
                    gHitmarkerUntil = now + (heavyHit ? 0.24 : 0.16);
                    gHitmarkerHeavy = heavyHit;
                    gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
                    if (gMove.spec.returnsToFrontClinch || gMove.spec.returnsToRearHold) {
                        gMove.clinchControl = Clampf(gMove.clinchControl + 0.25f, 0.f, 1.f);
                        gMove.clinchStrikesLanded++;
                    }
                    if (gCfg.debugLog) {
                        Log("expanded_movesets: paired impact %s on uid=%08X dmg=%d killed=%d",
                            gMove.spec.attClip ? gMove.spec.attClip : "?", gMove.victimUid,
                            scaledDmg, killed ? 1 : 0);
                    }
                }
                return;
            }

            // Standalone strike / dropkick / flying kick / ground attack:
            // Pick the single best target in range/arc (never splash-hit two people on a normal punch/kick!).
            // Only wide sweeping Dropkicks may clip a second tightly-clustered target.
            uint32_t uids[128]{};
            size_t count = 0;
            AcquireSRWLockShared(&gActorsLock);
            for (int i = 0; i < 128; ++i) {
                if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 1.5) {
                    uids[count++] = gWorldActors[i].uid;
                }
            }
            ReleaseSRWLockShared(&gActorsLock);

            struct StrikeCand
            {
                uint32_t uid = 0;
                void*    target = nullptr;
                float    tPos[3]{};
                float    ux = 1.f, uy = 0.f;
                float    dist = 0.f;
                float    score = -1e9f;
            };
            StrikeCand best[2]{};
            int bestCount = 0;
            const int maxHits = (gMove.spec.kind == MoveKind::Dropkick) ? 2 : 1;

            for (size_t i = 0; i < count; ++i) {
                void* target = FindSimObj(uids[i]);
                if (!target || target == player || !IsCharacterSimObject(target) || !IsLivingCharacter(target) || InVehicle(target))
                    continue;
                float tPos[3]{};
                if (!GetPos(target, tPos)) continue;
                if (fabsf(tPos[2] - pPos[2]) > 1.75f) continue;

                const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
                const float d = std::hypot(dx, dy);
                if (d > gMove.spec.hitRange) continue;

                const float ux = (d > 0.05f) ? (dx / d) : fwd[0];
                const float uy = (d > 0.05f) ? (dy / d) : fwd[1];
                const float align = ux * fwd[0] + uy * fwd[1];
                if (d > 0.9f && align < gMove.spec.hitArcCos) continue;

                float score = align * 2.2f - d * 0.55f;
                if (gLockedTargetUid != 0 && uids[i] == gLockedTargetUid) score += 2.5f;

                StrikeCand cand{};
                cand.uid = uids[i];
                cand.target = target;
                memcpy(cand.tPos, tPos, sizeof(tPos));
                cand.ux = ux;
                cand.uy = uy;
                cand.dist = d;
                cand.score = score;

                if (bestCount == 0 || cand.score > best[0].score) {
                    if (maxHits > 1 && bestCount > 0) best[1] = best[0];
                    best[0] = cand;
                    bestCount = (std::min)(maxHits, bestCount + 1);
                } else if (maxHits > 1 && (bestCount < 2 || cand.score > best[1].score)) {
                    best[1] = cand;
                    bestCount = 2;
                }
            }

            bool hitAny = false;
            bool killedAny = false;
            void* firstHitVictim = nullptr;
            for (int hi = 0; hi < bestCount; ++hi) {
                void* target = best[hi].target;
                const uint32_t targetUid = best[hi].uid;
                const float* tPos = best[hi].tPos;
                const float ux = best[hi].ux;
                const float uy = best[hi].uy;

                int dmg = gMove.spec.baseDamage;
                if (gMove.spec.kind == MoveKind::Ground) {
                    // Ground attacks deal heavy damage to downed enemies
                    dmg = (std::max)(dmg, 45);
                }
                MarkNpcProvoked(targetUid, now);
                const float hitDir[3] = { ux, uy, 0.25f };
                const bool blocked = TryNpcBlockIncomingStrike(player, target, gMove.spec.kind, now);
                if (blocked) {
                    // Blocked strike: 60% damage reduction, crisp block SFX + spark, no stagger!
                    const int blkDmg = (std::max)(2, (dmg * 40) / 100);
                    int scaledDmg = 0;
                    const bool killed = ApplyMoveDamage(player, target, blkDmg, hitDir,
                        MoveKind::RearGrabEnter, false, false, &scaledDmg);
                    PlayCombatSfx(target, kSfxGrabShove);
                    PlayCombatSfx(target, kSfxPunchBody);
                    hitAny = true;
                    if (killed) {
                        killedAny = true;
                        const float vel[3] = { ux * 1.4f, uy * 1.4f, 0.3f };
                        LaunchVictimIntoNativeRagdoll(target, vel);
                    }
                    if (!firstHitVictim) firstHitVictim = target;
                    continue;
                }

                int scaledDmg = 0;
                const bool killed = ApplyMoveDamage(player, target, dmg, hitDir,
                    gMove.spec.kind, isKick, false, &scaledDmg);
                hitAny = true;
                if (killed) killedAny = true;
                if (!firstHitVictim) firstHitVictim = target;

                // Seamless native Sleeping Dogs hit reactions & OPG varied stumbles / grounded Havok ragdoll!
                if (gMove.spec.kind == MoveKind::Dropkick) {
                    const bool isRunningDrop = (gMove.spec.attClip && strcmp(gMove.spec.attClip, "running_dropkick") == 0);
                    const float hSpeed = isRunningDrop ? 4.8f : 3.8f;
                    const float zLift  = isRunningDrop ? 1.8f : 1.4f;
                    const float vel[3] = { ux * hSpeed, uy * hSpeed, zLift };
                    LaunchVictimIntoNativeRagdoll(target, vel);
                } else if (gMove.spec.kind == MoveKind::HeavyStrike) {
                    const float vel[3] = { ux * 2.6f, uy * 2.6f, 1.1f };
                    LaunchVictimIntoNativeRagdoll(target, vel);
                } else if (gMove.spec.kind == MoveKind::Ground) {
                    const float vel[3] = { ux * 0.6f, uy * 0.6f, -0.8f };
                    LaunchVictimIntoNativeRagdoll(target, vel);
                } else if (killed) {
                    const float vel[3] = { ux * 1.8f, uy * 1.8f, 0.5f };
                    LaunchVictimIntoNativeRagdoll(target, vel);
                } else {
                    // Standalone LightStrike: mix rich OPG directional stumbles with native SD staggers
                    const uint32_t rSeed = targetUid ^ static_cast<uint32_t>(now * 17.0);
                    const bool useOpgStumble = gCfg.npcOpgCombat && ((rSeed & 1u) == 0u) &&
                                               (FindClip("npc_react_stumble_front") >= 0);
                    if (useOpgStumble) {
                        const char* rcName = PickVariedNpcReactionClip(target, hitDir, false, false, rSeed);
                        const float knockDir[2] = { ux, uy };
                        StartVictimReaction(target, rcName, knockDir, gMove.spec.knockbackSpeed, atan2f(-uy, -ux));
                    } else {
                        float hitPos[3] = { tPos[0], tPos[1], tPos[2] + 1.15f };
                        void* creature = CreatureOf(target);
                        void* skel = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
                        const int spineIdx = (skel && E.boneIndex) ? E.boneIndex(skel, gHashSpine1) : -1;
                        if (spineIdx >= 0) GetBoneWorldPos(creature, spineIdx, hitPos);

                        if (E.handleHitReaction && E.hitRecordCtor && E.hitRecordDtor && HitReactCompOf(target)) {
                            TriggerNativeStaggerHitReaction(player, target, 10 /*PlayerStrike*/, hitPos, hitDir);
                        } else {
                            const float knockDir[2] = { ux, uy };
                            StartVictimReaction(target, gMove.spec.reactClip, knockDir, gMove.spec.knockbackSpeed, atan2f(-uy, -ux));
                        }
                    }
                }
            }

            if (hitAny) {
                void* sfxActor = firstHitVictim ? firstHitVictim : player;
                if (gMove.spec.impactSfx)  PlayCombatSfx(sfxActor, gMove.spec.impactSfx);
                if (gMove.spec.impactSfx2) PlayCombatSfx(sfxActor, gMove.spec.impactSfx2);
                TriggerHitstopAndCamera(gMove.spec.hitstopSec, gMove.spec.fovPunch, now);
                const bool heavyHit = (gMove.spec.kind != MoveKind::LightStrike) || killedAny || gMove.spec.baseDamage >= 30;
                gHitmarkerUntil = now + (heavyHit ? 0.24 : 0.16);
                gHitmarkerHeavy = heavyHit;
                gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
                if (gCfg.debugLog) {
                    Log("expanded_movesets: standalone impact %s hit!", gMove.spec.attClip ? gMove.spec.attClip : "?");
                }
            }

            // World melee impact: dent/shatter vehicles & smash/knock dynamic/destructible props!
            const bool isWorldHeavy = (gMove.spec.kind != MoveKind::LightStrike) || (gMove.spec.baseDamage >= 28);
            const float worldDmg = static_cast<float>(gMove.spec.baseDamage) * DamageScale();
            ApplyWorldMeleeImpact(player, pPos, pYaw, worldDmg, isWorldHeavy, isKick, now,
                                  !hitAny, hitAny ? 1.55f : 1.65f);
        }

        // ---- 8. Move Launch & FK-Verified Spec Library (All fovPunch in RADIANS; all timings in SECONDS) ----
        // Fields: attClip, vicClip, reactClip, kind, dmg, range, arcCos, lunge, kb, hitstop, fovRad,
        //         whooshSec, whooshSfx, whooshSfx2, impactSec, impactSfx, impactSfx2,
        //         secondarySec, secondarySfx, cancelSec, moveCancelSec, nextCombo,
        //         isRearEnter, secondaryOnSelf, isFrontEnter, endsWithRagdoll, ragdollReleaseSec
        static MoveSpec MakeCombo1()
        {
            return { "combo_1_jab", nullptr, "react_light_front", MoveKind::LightStrike,
                     15, 2.25f, 0.25f, 1.20f, 1.2f, 0.030f, -0.018f,
                     0.13f, kSfxWhooshPunch, 0u,
                     0.26f, kSfxPunchLight, 0u,
                     0.f, 0u, 0.34f, 0.50f, 1,
                     false, false, false, false, 0.f, 1.18f };
        }
        static MoveSpec MakeCombo2()
        {
            return { "combo_2_straight_att", "combo_2_straight_vic", "react_light_front", MoveKind::LightStrike,
                     18, 2.25f, 0.25f, 1.20f, 1.8f, 0.032f, -0.020f,
                     0.12f, kSfxWhooshPunch, 0u,
                     0.26f, kSfxPunchHard, 0u,
                     0.f, 0u, 0.35f, 0.56f, 2,
                     false, false, false, false, 0.f, 1.15f };
        }
        static MoveSpec MakeCombo3()
        {
            return { "combo_3_bodyshot_att", "combo_3_bodyshot_vic", "react_heavy_knockback", MoveKind::LightStrike,
                     22, 2.25f, 0.25f, 1.15f, 2.4f, 0.038f, -0.024f,
                     0.09f, kSfxWhooshPunchHeavy, 0u,
                     0.22f, kSfxPunchBody, 0u,
                     0.f, 0u, 0.32f, 0.54f, 3,
                     false, false, false, false, 0.f, 1.15f };
        }
        static MoveSpec MakeCombo4()
        {
            return { "combo_4_uppercut_att", "combo_4_uppercut_vic", "react_ko_front", MoveKind::HeavyStrike,
                     32, 2.30f, 0.25f, 1.25f, 4.2f, 0.058f, -0.035f,
                     0.14f, kSfxWhooshPunchHeavy, 0u,
                     0.30f, kSfxPunchKO, 0u,
                     1.03f, kSfxBodyThud, 1.05f, 1.20f, 0,
                     false, false, false, true, 1.03f, 1.10f };
        }
        static MoveSpec MakeRoundhouse()
        {
            return { "heavy_roundhouse_att", "heavy_roundhouse_vic", "react_heavy_knockback", MoveKind::HeavyStrike,
                     28, 2.35f, 0.20f, 1.35f, 4.4f, 0.055f, -0.035f,
                     0.62f, kSfxWhooshKick, 0u,
                     0.83f, kSfxKickHeadKO, 0u,
                     2.00f, kSfxBodyThud, 2.05f, 2.25f, 0,
                     false, false, false, true, 2.00f };
        }
        static MoveSpec MakeSpinKick()
        {
            return { "heavy_spin_kick", nullptr, "react_heavy_knockback", MoveKind::HeavyStrike,
                     28, 2.45f, 0.10f, 1.40f, 4.8f, 0.055f, -0.035f,
                     0.34f, kSfxWhooshSweep, 0u,
                     0.53f, kSfxKickKO, 0u,
                     0.f, 0u, 0.80f, 1.15f, 0,
                     false, false, false, false, 0.f };
        }
        static MoveSpec MakeComboThrow()
        {
            return { "combo_throw_att", "combo_throw_vic", "react_knockdown_front", MoveKind::Throw,
                     36, 2.25f, 0.20f, 1.10f, 4.0f, 0.068f, -0.048f,
                     0.88f, kSfxGrabShove, 0u,
                     1.37f, kSfxBodySlam, kSfxBodyThud,
                     0.f, 0u, 2.05f, 2.35f, 0,
                     false, false, false, true, 1.40f };
        }

        static MoveSpec MakeRunningDropkick()
        {
            return { "running_dropkick", nullptr, "react_knockdown_front", MoveKind::Dropkick,
                     36, 2.65f, 0.20f, 2.60f, 7.2f, 0.075f, -0.055f,
                     0.38f, kSfxWhooshKick, 0u,
                     0.60f, kSfxKickKO, kSfxBodySlam,
                     1.10f, kSfxBodyThud, 1.85f, 2.15f, 0,
                     false, true, false, false, 0.f };
        }
        static MoveSpec MakeStandingDropkick()
        {
            return { "standing_dropkick", nullptr, "react_heavy_knockback", MoveKind::Dropkick,
                     34, 2.60f, 0.20f, 2.10f, 6.2f, 0.068f, -0.048f,
                     0.55f, kSfxWhooshKick, 0u,
                     0.76f, kSfxKickKO, 0u,
                     0.f, 0u, 1.25f, 1.50f, 0,
                     false, false, false, false, 0.f };
        }
        static MoveSpec MakeFlyingKick()
        {
            return { "flying_kick", nullptr, "react_heavy_knockback", MoveKind::Dropkick,
                     32, 2.60f, 0.20f, 2.35f, 5.8f, 0.062f, -0.045f,
                     0.48f, kSfxWhooshKick, 0u,
                     0.70f, kSfxKickKO, 0u,
                     0.f, 0u, 1.25f, 1.55f, 0,
                     false, false, false, false, 0.f };
        }

        static MoveSpec MakeSpearFront()
        {
            return { "spear_tackle_front_att", "spear_tackle_front_vic", "react_knockdown_front", MoveKind::Spear,
                     38, 2.60f, 0.20f, 2.80f, 6.0f, 0.075f, -0.055f,
                     0.33f, kSfxGrabShove, kSfxPunchBody,
                     0.77f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 1.22f, 1.32f, 0,
                     false, false, false, true, 0.89f };
        }
        static MoveSpec MakeSpearBack()
        {
            return { "spear_tackle_back_att", "spear_tackle_back_vic", "react_knockdown_front", MoveKind::Spear,
                     40, 2.60f, 0.20f, 2.80f, 6.0f, 0.075f, -0.055f,
                     0.60f, kSfxGrabShove, kSfxPunchBody,
                     1.17f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 1.40f, 1.48f, 0,
                     false, false, false, true, 1.23f };
        }
        static MoveSpec MakeClothesline()
        {
            return { "running_clothesline_att", "running_clothesline_vic", "react_knockdown_front", MoveKind::Spear,
                     34, 2.60f, 0.20f, 2.20f, 5.5f, 0.068f, -0.048f,
                     0.38f, kSfxWhooshPunchHeavy, 0u,
                     0.53f, kSfxPunchKO, 0u,
                     1.17f, kSfxBodyThud, 1.55f, 1.80f, 0,
                     false, false, false, true, 1.17f };
        }

        static MoveSpec MakeFrontClinchEnter()
        {
            return { "front_clinch_enter_att", "front_clinch_enter_vic", nullptr, MoveKind::FrontClinchEnter,
                     0, 2.15f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.38f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 0.70f, 0.70f, 0,
                     false, false, true, false, 0.f };
        }

        static MoveSpec MakeClinchPunch()
        {
            return { "clinch_punch_att", "clinch_punch_vic", nullptr, MoveKind::LightStrike,
                     14, 2.15f, 0.0f, 0.f, 0.f, 0.028f, -0.018f,
                     0.10f, kSfxWhooshPunch, 0u,
                     0.f, kSfxPunchHard, 0u,
                     0.f, 0u, 0.52f, 9.0f, 0,
                     false, false, false, false, 0.f, 1.20f,
                     true /*returnsToFrontClinch*/, false, false };
        }
        static MoveSpec MakeClinchKnee()
        {
            return { "clinch_knee_att", "clinch_knee_vic", nullptr, MoveKind::LightStrike,
                     18, 2.15f, 0.0f, 0.f, 0.f, 0.034f, -0.022f,
                     0.12f, kSfxWhooshKick, 0u,
                     0.f, kSfxPunchBody, kSfxKickBody,
                     0.f, 0u, 0.72f, 9.0f, 0,
                     false, false, false, false, 0.f, 1.20f,
                     true /*returnsToFrontClinch*/, false, false };
        }
        static MoveSpec MakeClinchToRear()
        {
            return { "clinch_to_rear_att", "clinch_to_rear_vic", nullptr, MoveKind::RearGrabEnter,
                     0, 2.15f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.16f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 9.0f, 9.0f, 0,
                     false, false, false, false, 0.f, 1.05f,
                     false, true /*returnsToRearHold*/, false };
        }
        static MoveSpec MakeClinchRelease()
        {
            return { "clinch_release_att", "clinch_release_vic", nullptr, MoveKind::Throw,
                     0, 2.15f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.14f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 0.65f, 0.72f, 0,
                     false, false, false, false, 0.f, 1.0f };
        }
        static MoveSpec MakeClinchBreakout()
        {
            return { "clinch_breakout_att", "clinch_breakout_vic", nullptr, MoveKind::Throw,
                     0, 2.15f, 0.0f, 0.f, 0.f, 0.025f, 0.024f,
                     0.14f, kSfxGrabShove, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 0.90f, 0.95f, 0,
                     false, false, false, false, 0.f, 1.0f,
                     false, false, true /*isBreakout*/ };
        }

        static MoveSpec MakeRearGrabEnter()
        {
            return { "rear_grab_enter_att", "rear_grab_enter_vic", nullptr, MoveKind::RearGrabEnter,
                     0, 2.10f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.38f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 1.10f, 1.10f, 0,
                     true, false, false, false, 0.f };
        }
        static MoveSpec MakeRearPunch()
        {
            return { "rear_punch_att", "rear_punch_vic", nullptr, MoveKind::LightStrike,
                     16, 2.10f, 0.0f, 0.f, 0.f, 0.030f, -0.020f,
                     0.10f, kSfxWhooshPunch, 0u,
                     0.f, kSfxPunchBody, 0u,
                     0.f, 0u, 0.58f, 9.0f, 0,
                     false, false, false, false, 0.f, 1.20f,
                     false, true /*returnsToRearHold*/, false };
        }
        static MoveSpec MakeRearToClinch()
        {
            return { "rear_to_clinch_att", "rear_to_clinch_vic", nullptr, MoveKind::FrontClinchEnter,
                     0, 2.10f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.16f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 9.0f, 9.0f, 0,
                     false, false, false, false, 0.f, 1.05f,
                     true /*returnsToFrontClinch*/, false, false };
        }
        static MoveSpec MakeRearRelease()
        {
            return { "rear_release_att", "rear_release_vic", nullptr, MoveKind::Throw,
                     0, 2.10f, 0.0f, 0.f, 0.f, 0.f, 0.f,
                     0.14f, kSfxGrabLight, 0u,
                     0.f, 0u, 0u,
                     0.f, 0u, 0.65f, 0.72f, 0,
                     false, false, false, false, 0.f, 1.0f };
        }
        static MoveSpec MakeRearBreakout()
        {
            return { "rear_breakout_att", "rear_breakout_vic", nullptr, MoveKind::Throw,
                     0, 2.10f, 0.0f, 0.f, 0.f, 0.032f, 0.028f,
                     0.12f, kSfxWhooshPunchHeavy, 0u,
                     0.f, 0u, 0u,
                     0.26f, kSfxPunchBody, 0.90f, 0.95f, 0,
                     false, false, false, false, 0.f, 1.0f,
                     false, false, true /*isBreakout*/ };
        }
        static MoveSpec MakeRearChokeKO()
        {
            return { "rear_choke_ko_att", "rear_choke_ko_vic", nullptr, MoveKind::Slam,
                     52, 2.10f, 0.0f, 0.f, 0.f, 0.072f, -0.048f,
                     0.25f, kSfxGrabLight, 0u,
                     1.00f, kSfxBoneBreakDull, kSfxBodyThud,
                     0.f, 0u, 1.55f, 1.70f, 0,
                     false, false, false, true, 1.12f };
        }
        static MoveSpec MakeRearThrow()
        {
            return { "rear_throw_att", "rear_throw_vic", nullptr, MoveKind::Throw,
                     36, 2.10f, 0.0f, 0.f, 0.f, 0.068f, -0.048f,
                     0.f, 0u, 0u,
                     0.37f, kSfxGrabShove, kSfxPunchBody,
                     1.05f, kSfxBodyThud, 1.45f, 1.75f, 0,
                     false, false, false, true, 0.52f };
        }
        static MoveSpec MakeRearTakedownKO()
        {
            return { "rear_takedown_ko_att", "rear_takedown_ko_vic", nullptr, MoveKind::Slam,
                     55, 2.10f, 0.0f, 0.f, 0.f, 0.075f, -0.052f,
                     0.36f, kSfxWhooshPunchHeavy, 0u,
                     0.54f, kSfxBackHeadPunch, kSfxPunchKO,
                     1.27f, kSfxBodyThud, 1.75f, 2.10f, 0,
                     false, false, false, true, 1.27f };
        }

        static MoveSpec MakeSuplexStanding()
        {
            return { "suplex_standing_att", "suplex_standing_vic", nullptr, MoveKind::Suplex,
                     48, 2.10f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     0.63f, kSfxGrabShove, 0u,
                     1.50f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.20f, 2.40f, 0,
                     false, false, false, true, 1.58f };
        }
        static MoveSpec MakeSuplexGerman()
        {
            return { "suplex_german_att", "suplex_german_vic", nullptr, MoveKind::Suplex,
                     52, 2.10f, 0.0f, 0.f, 0.f, 0.078f, -0.055f,
                     0.75f, kSfxGrabShove, 0u,
                     1.57f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.65f, 2.95f, 0,
                     false, false, false, true, 1.63f };
        }
        static MoveSpec MakeSuplexBackthrow()
        {
            return { "suplex_backthrow_att", "suplex_backthrow_vic", nullptr, MoveKind::Counter,
                     48, 2.30f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     1.13f, kSfxGrabShove, 0u,
                     1.93f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.30f, 2.48f, 0,
                     false, false, false, true, 1.97f };
        }

        static MoveSpec MakeBodySlam()
        {
            return { "bodyslam_att", "bodyslam_vic", nullptr, MoveKind::Slam,
                     48, 2.10f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     0.70f, kSfxGrabShove, 0u,
                     1.43f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 1.95f, 2.15f, 0,
                     false, false, false, true, 1.48f };
        }
        static MoveSpec MakeSpinebuster()
        {
            return { "spinebuster_att", "spinebuster_vic", nullptr, MoveKind::Slam,
                     50, 2.10f, 0.0f, 0.f, 0.f, 0.078f, -0.055f,
                     1.63f, kSfxGrabShove, 0u,
                     2.30f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.75f, 2.95f, 0,
                     false, false, false, true, 2.34f };
        }
        static MoveSpec MakeBearhugSlam()
        {
            return { "bearhug_slam_att", "bearhug_slam_vic", nullptr, MoveKind::Slam,
                     48, 2.10f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     1.67f, kSfxGrabShove, 0u,
                     2.57f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 3.60f, 3.95f, 0,
                     false, false, false, true, 2.60f };
        }
        static MoveSpec MakePowerbomb()
        {
            return { "powerbomb_att", "powerbomb_vic", nullptr, MoveKind::Slam,
                     54, 2.10f, 0.0f, 0.f, 0.f, 0.080f, -0.055f,
                     1.80f, kSfxGrabShove, 0u,
                     3.03f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 4.85f, 5.30f, 0,
                     false, false, false, true, 3.15f };
        }
        static MoveSpec MakeRockBottom()
        {
            return { "rock_bottom_att", "rock_bottom_vic", nullptr, MoveKind::Slam,
                     48, 2.10f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     0.83f, kSfxGrabShove, 0u,
                     1.47f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.45f, 2.75f, 0,
                     false, false, false, true, 1.50f };
        }
        static MoveSpec MakeHipThrow()
        {
            return { "hip_throw_att", "hip_throw_vic", nullptr, MoveKind::Throw,
                     36, 2.20f, 0.0f, 0.f, 0.f, 0.068f, -0.048f,
                     0.73f, kSfxGrabShove, 0u,
                     1.13f, kSfxBodySlam, kSfxBodyThud,
                     0.f, 0u, 1.65f, 1.85f, 0,
                     false, false, false, true, 1.16f };
        }

        static MoveSpec MakeCounterHook()
        {
            return { "counter_hook_att", "counter_hook_vic", nullptr, MoveKind::Counter,
                     32, 2.30f, 0.0f, 0.f, 0.f, 0.062f, -0.040f,
                     0.26f, kSfxWhooshPunchHeavy, 0u,
                     0.42f, kSfxPunchKO, 0u,
                     0.f, 0u, 1.10f, 1.45f, 0,
                     false, false, false, false, 0.f };
        }
        static MoveSpec MakeParrySlam()
        {
            return { "parry_slam_att", "parry_slam_vic", nullptr, MoveKind::Counter,
                     46, 2.30f, 0.0f, 0.f, 0.f, 0.075f, -0.055f,
                     0.73f, kSfxGrabShove, 0u,
                     1.20f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.20f, 2.55f, 0,
                     false, false, false, true, 1.32f };
        }

        static MoveSpec MakeGroundStomp()
        {
            return { "ground_stomp", nullptr, "react_knockdown_front", MoveKind::Ground,
                     45, 2.05f, 0.0f, 0.80f, 0.5f, 0.055f, -0.038f,
                     0.32f, kSfxWhooshKick, 0u,
                     0.50f, kSfxKickKO, kSfxBodySlam,
                     0.f, 0u, 0.95f, 1.25f, 0,
                     false, false, false, false, 0.f };
        }
        static MoveSpec MakeDivingElbow()
        {
            return { "diving_elbow", nullptr, "react_knockdown_front", MoveKind::Ground,
                     52, 2.40f, 0.0f, 1.80f, 1.0f, 0.072f, -0.052f,
                     1.15f, kSfxWhooshPunchHeavy, 0u,
                     1.47f, kSfxBodySlam, kSfxBoneBreak,
                     0.f, 0u, 2.35f, 2.65f, 0,
                     false, false, false, false, 0.f };
        }

        static bool ComputeCurrentAnalyticalAtt(float outPos[3], float& outYaw)
        {
            if (gMove.attClipIdx < 0 || gMove.attClipIdx >= static_cast<int>(gClips.size())) return false;
            const Clip& prevClip = gClips[gMove.attClipIdx];
            if (prevClip.traj.empty()) return false;
            const float prevT = (gMove.isLoopingHold && gMove.duration > 1e-4f)
                                ? fmodf(gMove.moveTime, gMove.duration)
                                : Clampf(gMove.moveTime, 0.f, gMove.duration);
            const auto tAtt = SampleTraj(prevClip, prevT);
            const float c = cosf(gMove.anchorYaw), s = sinf(gMove.anchorYaw);
            outPos[0] = gMove.anchorPos[0] + tAtt.pos[0] * c - tAtt.pos[1] * s;
            outPos[1] = gMove.anchorPos[1] + tAtt.pos[0] * s + tAtt.pos[1] * c;
            outPos[2] = gMove.anchorPos[2] + tAtt.pos[2];
            outYaw = WrapAngle(gMove.anchorYaw + tAtt.yaw);
            return true;
        }

        static bool ComputeCurrentAnalyticalVic(float outPos[3], float& outYaw)
        {
            if (gMove.vicClipIdx < 0 || gMove.vicClipIdx >= static_cast<int>(gClips.size())) return false;
            const Clip& prevVic = gClips[gMove.vicClipIdx];
            if (prevVic.traj.empty()) return false;
            const float prevT = (gMove.isLoopingHold && gMove.duration > 1e-4f)
                                ? fmodf(gMove.moveTime, gMove.duration)
                                : Clampf(gMove.moveTime, 0.f, gMove.duration);
            const auto tVic = SampleTraj(prevVic, prevT);
            const float c = cosf(gMove.anchorYaw), s = sinf(gMove.anchorYaw);
            outPos[0] = gMove.anchorPos[0] + tVic.pos[0] * c - tVic.pos[1] * s;
            outPos[1] = gMove.anchorPos[1] + tVic.pos[0] * s + tVic.pos[1] * c;
            outPos[2] = gMove.anchorPos[2] + tVic.pos[2];
            outYaw = WrapAngle(gMove.anchorYaw + tVic.yaw);
            return true;
        }

        static void ReleasePairedVictimIfNeeded()
        {
            if (gMove.state == CombatState::Paired && gMove.victimUid &&
                gMove.impactFired && !gMove.victimReleasedToRagdoll) {
                void* v = FindSimObj(gMove.victimUid);
                if (v && (gMove.spec.endsWithRagdoll || !IsLivingCharacter(v))) {
                    float vel[3]{};
                    ComputePairedRagdollVelocity(gMove.spec, gMove.anchorYaw, vel);
                    gMove.victimReleasedToRagdoll = true;
                    LaunchVictimIntoNativeRagdoll(v, vel, gMove.vicClipIdx, gMove.moveTime);
                }
            }
        }

        static void EndMoveToIdle(bool smoothFadeOut)
        {
            ReleasePairedVictimIfNeeded();

            const bool wasMovePunch = IsMoveWhilePunchingActive() && gIn.moveHeld;
            if (smoothFadeOut && gMove.attClipIdx >= 0) {
                gMove.fadeOutClipIdx   = gMove.attClipIdx;
                gMove.fadeOutClipTime  = (gMove.isLoopingHold && gMove.duration > 1e-4f)
                                         ? fmodf(gMove.moveTime, gMove.duration) : gMove.moveTime;
                gMove.fadeOutTotal     = 0.22f;
                gMove.fadeOutRemaining = 0.22f;
                gMove.fadeOutUpperBody = wasMovePunch;
            } else {
                gMove.fadeOutClipIdx   = -1;
                gMove.fadeOutRemaining = 0.f;
                gMove.fadeOutUpperBody = false;
            }
            gMove.state = CombatState::Idle;
            gMove.attClipIdx = -1;
            gMove.vicClipIdx = -1;
            gMove.prevClipIdx = -1;
            gMove.prevVicClipIdx = -1;
            gMove.victimUid = 0;
            gMove.isLoopingHold = false;
            gMove.currentRootVel[0] = gMove.currentRootVel[1] = 0.f;
            gMove.victimReleasedToRagdoll = false;
        }

        static bool StartMove(void* player, void* victim, const MoveSpec& spec, bool reuseAnchor = false)
        {
            if (!player || !spec.attClip) return false;
            const int attIdx = FindClip(spec.attClip);
            if (attIdx < 0) {
                if (gCfg.debugLog) Log("expanded_movesets: clip missing: %s", spec.attClip);
                return false;
            }

            const int vicIdx = (spec.vicClip && victim && IsLivingCharacter(victim)) ? FindClip(spec.vicClip) : -1;
            const bool wantPaired = (spec.vicClip != nullptr);
            // If a strictly paired slam/suplex/grab has no valid victim or missing _vic clip, abort unless it's a strike that can swing standalone
            const bool canSwingStandalone = (spec.kind == MoveKind::LightStrike || spec.kind == MoveKind::HeavyStrike ||
                                             spec.kind == MoveKind::Dropkick || spec.kind == MoveKind::Ground);
            if (wantPaired && (vicIdx < 0 || !victim || !IsLivingCharacter(victim))) {
                if (!canSwingStandalone) return false;
            }
            const bool isPaired = wantPaired && vicIdx >= 0 && victim && IsLivingCharacter(victim);

            float pPos[3]{};
            if (!GetPos(player, pPos)) return false;

            // If cancelling out of a previous paired knockdown move after impact, release old victim into ragdoll first!
            const uint32_t newVicUid = isPaired ? SimUidOf(victim) : 0u;
            if (gMove.state == CombatState::Paired && gMove.victimUid &&
                gMove.impactFired && !gMove.victimReleasedToRagdoll) {
                void* oldV = FindSimObj(gMove.victimUid);
                if (oldV && (gMove.spec.endsWithRagdoll || !IsLivingCharacter(oldV))) {
                    float vel[3]{};
                    ComputePairedRagdollVelocity(gMove.spec, gMove.anchorYaw, vel);
                    gMove.victimReleasedToRagdoll = true;
                    LaunchVictimIntoNativeRagdoll(oldV, vel, gMove.vicClipIdx, gMove.moveTime);
                }
            }

            // Save previous clip for smooth crossfade (including from OPG fight_idle!)
            int prevIdx = -1;
            float prevTime = 0.f;
            int prevVicIdx = -1;
            float prevVicTime = 0.f;
            if (gMove.state != CombatState::Idle && gMove.attClipIdx >= 0) {
                prevIdx = gMove.attClipIdx;
                prevTime = (gMove.isLoopingHold && gMove.duration > 1e-4f)
                           ? fmodf(gMove.moveTime, gMove.duration) : gMove.moveTime;
                if (isPaired && gMove.vicClipIdx >= 0 && gMove.victimUid == newVicUid) {
                    prevVicIdx = gMove.vicClipIdx;
                    prevVicTime = prevTime;
                }
            } else if (gMove.fadeOutRemaining > 0.02f && gMove.fadeOutClipIdx >= 0) {
                // Blend smoothly out of the previous move's fade-out pose instead of popping!
                prevIdx = gMove.fadeOutClipIdx;
                prevTime = gMove.fadeOutClipTime;
            } else if (gFightIdleWeight > 0.15f) {
                const int fi = FindClip("fight_idle");
                if (fi >= 0) {
                    prevIdx = fi;
                    prevTime = gFightIdleTime;
                }
            }

            const bool fromClinchOrHold = (gMove.state == CombatState::RearHold ||
                                           gMove.state == CombatState::FrontClinch ||
                                           (gMove.state == CombatState::Paired &&
                                            (gMove.spec.isFrontEnter || gMove.spec.isRearEnter ||
                                             gMove.spec.returnsToFrontClinch || gMove.spec.returnsToRearHold)));
            float startPlayerYaw = GetYaw(player);

            float startVictimPos[3]{};
            float startVictimYaw = startPlayerYaw;
            bool haveStartVictim = false;
            if (isPaired && victim) {
                if (reuseAnchor && fromClinchOrHold && gMove.victimUid == newVicUid &&
                    ComputeCurrentAnalyticalVic(startVictimPos, startVictimYaw)) {
                    haveStartVictim = true;
                } else {
                    haveStartVictim = GetPos(victim, startVictimPos);
                    startVictimYaw = GetYaw(victim);
                }
            }

            float anchorPos[3] = { pPos[0], pPos[1], pPos[2] };
            float anchorYaw = startPlayerYaw;

            if (reuseAnchor && fromClinchOrHold) {
                // Exact analytical anchor handoff: zero snap-back between enter -> hold -> slam/suplex!
                float attCur[3]{};
                float attYawCur = gMove.anchorYaw;
                if (ComputeCurrentAnalyticalAtt(attCur, attYawCur)) {
                    memcpy(anchorPos, attCur, sizeof(anchorPos));
                    anchorYaw = attYawCur;
                    startPlayerYaw = attYawCur;
                } else {
                    anchorYaw = gMove.anchorYaw;
                    float gz = anchorPos[2];
                    if (GroundZ(anchorPos, player, gz) && fabsf(gz - anchorPos[2]) < 0.45f) {
                        anchorPos[2] = gz;
                    }
                }
            } else {
                float gz = anchorPos[2];
                if (GroundZ(anchorPos, player, gz) && fabsf(gz - anchorPos[2]) < 0.45f) {
                    anchorPos[2] = gz;
                }
                if (victim) {
                    float vPos[3]{};
                    if (GetPos(victim, vPos)) {
                        const float dx = vPos[0] - pPos[0], dy = vPos[1] - pPos[1];
                        if (dx * dx + dy * dy > 0.01f) anchorYaw = atan2f(dy, dx);
                    }
                } else if (gLockOnHeld.load(std::memory_order_acquire) && gLockedTargetUid != 0) {
                    if (void* locked = FindSimObj(gLockedTargetUid); locked && IsLivingCharacter(locked)) {
                        float lPos[3]{};
                        if (GetPos(locked, lPos)) {
                            const float dx = lPos[0] - pPos[0], dy = lPos[1] - pPos[1];
                            const float d2 = dx * dx + dy * dy;
                            if (d2 > 0.01f && d2 <= 10.5f * 10.5f) anchorYaw = atan2f(dy, dx);
                        }
                    }
                }
            }

            const Clip& attClip = gClips[attIdx];
            // Zero frame-0 position pop: subtract R(anchorYaw) * attTraj[0] so newAnchor + R(anchorYaw)*newAttTraj[0] == attCur!
            if (isPaired && !attClip.traj.empty()) {
                const auto tAtt0 = SampleTraj(attClip, 0.f);
                const float c0 = cosf(anchorYaw), s0 = sinf(anchorYaw);
                anchorPos[0] -= (tAtt0.pos[0] * c0 - tAtt0.pos[1] * s0);
                anchorPos[1] -= (tAtt0.pos[0] * s0 + tAtt0.pos[1] * c0);
                anchorPos[2] -= tAtt0.pos[2];
            }

            gMove.state                   = isPaired ? CombatState::Paired : CombatState::Standalone;
            gMove.spec                    = spec;
            gMove.attClipIdx              = attIdx;
            gMove.vicClipIdx              = isPaired ? vicIdx : -1;
            gMove.prevClipIdx             = prevIdx;
            gMove.prevClipTime            = prevTime;
            gMove.prevVicClipIdx          = prevVicIdx;
            gMove.prevVicClipTime         = prevVicTime;
            gMove.crossfadeDur            = (prevIdx >= 0) ? (fromClinchOrHold ? 0.14f : 0.13f) : 0.f;
            gMove.crossfadeTime           = 0.f;
            gMove.moveTime                = 0.f;
            gMove.duration                = attClip.duration;
            gMove.impactSec               = (spec.impactSec > 0.f)
                                            ? (std::min)(spec.impactSec, attClip.duration)
                                            : (attClip.impactNorm * attClip.duration);
            gMove.cancelSec               = (spec.cancelSec > 0.f)
                                            ? (std::min)(spec.cancelSec, attClip.duration)
                                            : (attClip.cancelNorm * attClip.duration);
            gMove.moveCancelSec           = (spec.moveCancelSec > 0.f)
                                            ? (std::min)(spec.moveCancelSec, attClip.duration)
                                            : attClip.duration;
            gMove.whooshFired             = false;
            gMove.impactFired             = false;
            gMove.secondaryFired          = false;
            gMove.victimReleasedToRagdoll = false;
            gMove.isLoopingHold           = false;
            gMove.playerUid               = SimUidOf(player);
            gMove.victimUid               = newVicUid;
            memcpy(gMove.anchorPos, anchorPos, sizeof(anchorPos));
            gMove.anchorYaw               = anchorYaw;
            gMove.startPlayerYaw          = startPlayerYaw;
            memcpy(gMove.startVictimPos, startVictimPos, sizeof(startVictimPos));
            gMove.startVictimYaw          = startVictimYaw;
            gMove.haveStartVictim         = haveStartVictim;
            gMove.lungeYaw                = anchorYaw;
            gMove.havePrevTraj            = false;
            gMove.currentRootVel[0]       = 0.f;
            gMove.currentRootVel[1]       = 0.f;
            gMove.fadeOutClipIdx          = -1;
            gMove.fadeOutRemaining        = 0.f;
            gMove.fadeOutUpperBody        = false;

            const double now = gSimNow.load(std::memory_order_relaxed);
            if (spec.isFrontEnter || spec.isRearEnter) {
                gMove.clinchControl       = 0.62f;
                gMove.clinchTimeHeld      = 0.f;
                gMove.nextStruggleBurstAt = now + 1.30;
                gMove.struggleActiveUntil = 0.0;
                gMove.clinchLocoMode      = 0;
                gMove.clinchStrikesLanded = 0;
            }
            gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
            // Keep gFightIdleWeight primed so EndMoveToIdle crossfades smoothly into fight_idle with zero drop to stock idle!
            gFightIdleWeight = (std::max)(gFightIdleWeight, 1.f);

            // Remove victim from standalone reactions & OPG NPC combat slots
            if (isPaired && gMove.victimUid) {
                const uint32_t vUid = gMove.victimUid;
                gReactions.erase(std::remove_if(gReactions.begin(), gReactions.end(),
                    [vUid](const VictimReaction& r) { return r.uid == vUid; }), gReactions.end());
                if (NpcCombatSlot* ns = FindNpcSlot(vUid)) {
                    ClearNpcSlot(*ns);
                }
                MarkNpcProvoked(vUid, now);
            }

            // Update combo stage tracking
            if (spec.nextComboStage > 0) {
                gComboStage = spec.nextComboStage;
                gComboResetAt = now + 1.35;
            } else {
                gComboStage = 0;
            }

            if (gCfg.debugLog) {
                Log("expanded_movesets: start %s (%s, dur=%.2fs, impact=%.2fs, cancel=%.2fs, moveCancel=%.2fs, vic=%08X)",
                    spec.attClip, isPaired ? "paired" : "standalone",
                    gMove.duration, gMove.impactSec, gMove.cancelSec, gMove.moveCancelSec, gMove.victimUid);
            }
            return true;
        }

        static void TransitionToFrontClinch(void* player, void* victim, double now, bool preserveClinchStats = false)
        {
            if (!player || !victim || !IsLivingCharacter(victim)) {
                EndMoveToIdle(true);
                return;
            }

            float pPos[3]{}, vPos[3]{};
            if (!GetPos(player, pPos) || !GetPos(victim, vPos)) {
                EndMoveToIdle(true);
                return;
            }

            const int idleAtt = FindClip("front_clinch_idle_att");
            const int idleVic = FindClip("front_clinch_idle_vic");
            const bool haveIdleClips = (idleAtt >= 0 && idleVic >= 0);

            const int prevAtt = gMove.attClipIdx;
            const int prevVic = gMove.vicClipIdx;
            const float prevT = gMove.moveTime;

            // Exact analytical anchor handoff from front_clinch_enter / clinch strike / spin -> FrontClinch (zero snap-back!)
            float anchorPos[3] = { pPos[0], pPos[1], pPos[2] };
            float anchorYaw = gMove.anchorYaw;
            float startPlayerYaw = GetYaw(player);
            if (ComputeCurrentAnalyticalAtt(anchorPos, anchorYaw)) {
                startPlayerYaw = anchorYaw;
            } else {
                float gz = anchorPos[2];
                if (GroundZ(anchorPos, player, gz) && fabsf(gz - anchorPos[2]) < 0.45f) anchorPos[2] = gz;
            }

            float startVicPos[3] = { vPos[0], vPos[1], vPos[2] };
            float startVicYaw = GetYaw(victim);
            ComputeCurrentAnalyticalVic(startVicPos, startVicYaw);

            if (haveIdleClips && !gClips[idleAtt].traj.empty()) {
                const auto tAtt0 = SampleTraj(gClips[idleAtt], 0.f);
                const float c0 = cosf(anchorYaw), s0 = sinf(anchorYaw);
                anchorPos[0] -= (tAtt0.pos[0] * c0 - tAtt0.pos[1] * s0);
                anchorPos[1] -= (tAtt0.pos[0] * s0 + tAtt0.pos[1] * c0);
                anchorPos[2] -= tAtt0.pos[2];
            }

            gMove.state                   = CombatState::FrontClinch;
            gMove.spec                    = {};
            gMove.attClipIdx              = haveIdleClips ? idleAtt : -1;
            gMove.vicClipIdx              = haveIdleClips ? idleVic : -1;
            gMove.prevClipIdx             = prevAtt;
            gMove.prevClipTime            = prevT;
            gMove.prevVicClipIdx          = prevVic;
            gMove.prevVicClipTime         = prevT;
            gMove.crossfadeDur            = (prevAtt >= 0) ? 0.14f : 0.f;
            gMove.crossfadeTime           = 0.f;
            gMove.moveTime                = 0.f;
            gMove.duration                = haveIdleClips ? gClips[idleAtt].duration : 2.0f;
            gMove.whooshFired             = true;
            gMove.impactFired             = true;
            gMove.secondaryFired          = true;
            gMove.victimReleasedToRagdoll = false;
            gMove.isLoopingHold           = haveIdleClips;
            gMove.playerUid               = SimUidOf(player);
            gMove.victimUid               = SimUidOf(victim);
            memcpy(gMove.anchorPos, anchorPos, sizeof(anchorPos));
            gMove.anchorYaw               = anchorYaw;
            gMove.startPlayerYaw          = startPlayerYaw;
            memcpy(gMove.startVictimPos, startVicPos, sizeof(startVicPos));
            gMove.startVictimYaw          = startVicYaw;
            gMove.haveStartVictim         = true;
            if (!preserveClinchStats) {
                gMove.clinchControl       = 0.62f;
                gMove.clinchTimeHeld      = 0.f;
                gMove.clinchStrikesLanded = 0;
            } else {
                gMove.clinchControl       = (std::max)(gMove.clinchControl, 0.25f);
            }
            gMove.nextStruggleBurstAt     = now + 1.25;
            gMove.struggleActiveUntil     = 0.0;
            gMove.clinchLocoMode          = 0;
            gMove.currentRootVel[0]       = 0.f;
            gMove.currentRootVel[1]       = 0.f;
            gMove.fadeOutClipIdx          = -1;
            gMove.fadeOutRemaining        = 0.f;
            gComboStage                   = 0;
            gCombatActiveUntil            = (std::max)(gCombatActiveUntil, now + 3.5);

            if (gCfg.debugLog) {
                Log("expanded_movesets: entered FRONT_CLINCH idle (clips=%d ctrl=%.2f) with uid=%08X",
                    haveIdleClips ? 1 : 0, gMove.clinchControl, gMove.victimUid);
            }
        }

        static void TransitionToRearHold(void* player, void* victim, double now, bool preserveClinchStats = false)
        {
            if (!player || !victim || !IsLivingCharacter(victim)) {
                EndMoveToIdle(true);
                return;
            }

            const int idleAtt = FindClip("rear_grab_idle_att");
            const int idleVic = FindClip("rear_grab_idle_vic");
            const bool haveIdleClips = (idleAtt >= 0 && idleVic >= 0);

            if (!preserveClinchStats) {
                gMove.clinchControl       = 0.62f;
                gMove.clinchTimeHeld      = 0.f;
                gMove.clinchStrikesLanded = 0;
            } else {
                gMove.clinchControl       = (std::max)(gMove.clinchControl, 0.25f);
            }
            gMove.nextStruggleBurstAt = now + 1.25;
            gMove.struggleActiveUntil = 0.0;
            gMove.clinchLocoMode      = 0;

            if (haveIdleClips) {
                float pPos[3]{}, vPos[3]{};
                if (GetPos(player, pPos) && GetPos(victim, vPos)) {
                    const int prevAtt = gMove.attClipIdx;
                    const int prevVic = gMove.vicClipIdx;
                    const float prevT = gMove.moveTime;

                    // Exact analytical anchor handoff from rear_grab_enter / rear_punch / spin -> RearHold (zero snap-back!)
                    float anchorPos[3] = { pPos[0], pPos[1], pPos[2] };
                    float anchorYaw = gMove.anchorYaw;
                    float startPlayerYaw = GetYaw(player);
                    if (ComputeCurrentAnalyticalAtt(anchorPos, anchorYaw)) {
                        startPlayerYaw = anchorYaw;
                    } else {
                        float gz = anchorPos[2];
                        if (GroundZ(anchorPos, player, gz) && fabsf(gz - anchorPos[2]) < 0.45f) anchorPos[2] = gz;
                    }

                    float startVicPos[3] = { vPos[0], vPos[1], vPos[2] };
                    float startVicYaw = GetYaw(victim);
                    ComputeCurrentAnalyticalVic(startVicPos, startVicYaw);

                    if (!gClips[idleAtt].traj.empty()) {
                        const auto tAtt0 = SampleTraj(gClips[idleAtt], 0.f);
                        const float c0 = cosf(anchorYaw), s0 = sinf(anchorYaw);
                        anchorPos[0] -= (tAtt0.pos[0] * c0 - tAtt0.pos[1] * s0);
                        anchorPos[1] -= (tAtt0.pos[0] * s0 + tAtt0.pos[1] * c0);
                        anchorPos[2] -= tAtt0.pos[2];
                    }

                    gMove.state           = CombatState::RearHold;
                    gMove.spec            = {};
                    gMove.attClipIdx      = idleAtt;
                    gMove.vicClipIdx      = idleVic;
                    gMove.prevClipIdx     = prevAtt;
                    gMove.prevClipTime    = prevT;
                    gMove.prevVicClipIdx  = prevVic;
                    gMove.prevVicClipTime = prevT;
                    gMove.crossfadeDur    = 0.14f;
                    gMove.crossfadeTime   = 0.f;
                    gMove.moveTime        = 0.f;
                    gMove.duration        = gClips[idleAtt].duration;
                    gMove.isLoopingHold   = true;
                    gMove.playerUid       = SimUidOf(player);
                    gMove.victimUid       = SimUidOf(victim);
                    memcpy(gMove.anchorPos, anchorPos, sizeof(anchorPos));
                    gMove.anchorYaw       = anchorYaw;
                    gMove.startPlayerYaw  = startPlayerYaw;
                    memcpy(gMove.startVictimPos, startVicPos, sizeof(startVicPos));
                    gMove.startVictimYaw  = startVicYaw;
                    gMove.haveStartVictim = true;
                    gCombatActiveUntil    = (std::max)(gCombatActiveUntil, now + 3.5);
                    if (gCfg.debugLog) Log("expanded_movesets: entered REAR_HOLD looping rear_grab_idle (ctrl=%.2f) with uid=%08X", gMove.clinchControl, gMove.victimUid);
                    return;
                }
            }

            // Graceful fallback if rear_grab_idle clips are missing
            gMove.state = CombatState::RearHold;
            gMove.moveTime = gMove.duration;
            gMove.isLoopingHold = false;
            gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
            if (gCfg.debugLog) Log("expanded_movesets: entered REAR_HOLD (fallback) with uid=%08X", gMove.victimUid);
        }

        static bool StartFrontClinch(void* player, void* victim, double now)
        {
            if (!player || !victim || !IsLivingCharacter(victim)) return false;

            // Use authentic OPG front_clinch_enter when available in SDEM clip bank
            if (FindClip("front_clinch_enter_att") >= 0 && FindClip("front_clinch_enter_vic") >= 0) {
                return StartMove(player, victim, MakeFrontClinchEnter(), false);
            }

            float pPos[3]{}, vPos[3]{};
            if (!GetPos(player, pPos) || !GetPos(victim, vPos)) return false;

            const float startPlayerYaw = GetYaw(player);
            const float dx = vPos[0] - pPos[0], dy = vPos[1] - pPos[1];
            const float anchorYaw = (dx * dx + dy * dy > 0.01f) ? atan2f(dy, dx) : startPlayerYaw;

            gMove.anchorYaw = anchorYaw;
            gMove.attClipIdx = -1;
            gMove.vicClipIdx = -1;
            TransitionToFrontClinch(player, victim, now);

            const float dir[3] = { cosf(anchorYaw), sinf(anchorYaw), 0.1f };
            PlayCombatSfx(player, kSfxGrabLight);
            SpawnImpactFx(victim, dir, MoveKind::FrontClinchEnter, false, false);
            return true;
        }

        static bool LaunchNextCounter(void* player, void* attacker)
        {
            const MoveSpec pool[4] = {
                MakeSuplexBackthrow(), MakeParrySlam(), MakeHipThrow(), MakeCounterHook()
            };
            const int idx = gCounterCycle++ % 4;
            return StartMove(player, attacker, pool[idx], false);
        }

        // ---- 9. Dispatch Logic (Idle / Cancel / RearHold / FrontClinch) ----
        static bool TryDispatchBuffered(void* player, double now, bool isCancel, float playerSpeed = 0.f)
        {
            if (!HasBufferedAction(now)) return false;

            const BufferedAction ba = gIn.buf;
            float pPos[3]{};
            if (!GetPos(player, pPos)) return false;
            const float pYaw = GetYaw(player);

            // Determine preferred facing direction from camera + movement input
            float camFwd[2]{}, camRight[2]{};
            float prefDir[2] = { cosf(pYaw), sinf(pYaw) };
            bool hasPref = false;
            if (GetCameraForward2D(camFwd, camRight)) {
                prefDir[0] = camFwd[0];
                prefDir[1] = camFwd[1];
                hasPref = true;
            }

            // ---- A. Inside REAR_HOLD (or immediate follow-up cancel out of rear_punch) ----
            // LMB/X: Standing Suplex | Q/Mouse4/RB: German Suplex | F/RT: Rear Choke KO |
            // R/B: Bearhug Slam | V: Rear Rib Punch | RMB/Y/LT: Rear Throw |
            // C: Spin to Front Clinch | Space/Shift/A: Struggle/Grip | E: Clean Release
            const bool inRearHoldDispatch = (gMove.state == CombatState::RearHold) ||
                (gMove.state == CombatState::Paired && gMove.spec.returnsToRearHold && gMove.spec.baseDamage > 0);
            if (inRearHoldDispatch) {
                void* victim = FindSimObj(gMove.victimUid);
                if (!victim || !IsLivingCharacter(victim)) {
                    EndMoveToIdle(true);
                    return false;
                }
                if (ba.action == Action::Struggle) {
                    gMove.clinchControl = Clampf(gMove.clinchControl + 0.16f, 0.f, 1.f);
                    if (gMove.clinchControl > 0.72f) gMove.struggleActiveUntil = 0.0;
                    PlayCombatSfx(player, kSfxGrabLight);
                    TriggerHitstopAndCamera(0.f, -0.012f, now);
                    ClearBufferedAction();
                    return true;
                }
                bool ok = false;
                static uint32_t sRearSuplexCycle = 0;
                if (ba.action == Action::LightAttack || ba.action == Action::RearPunch) {
                    // LMB Tap in Rear Hold -> Rear Rib Punch (stays in Rear Hold & boosts grip!)
                    ok = StartMove(player, victim, MakeRearPunch(), true) ||
                         StartMove(player, victim, MakeSuplexStanding(), true);
                } else if (ba.action == Action::HeavyAttack) {
                    // Q / Mouse4 / RB / Hold LMB in Rear Hold -> Standing Suplex / German Suplex
                    const bool german = ((sRearSuplexCycle++ % 2u) == 1u);
                    ok = StartMove(player, victim, german ? MakeSuplexGerman() : MakeSuplexStanding(), true) ||
                         StartMove(player, victim, MakeSuplexStanding(), true);
                } else if (ba.action == Action::Grapple) {
                    ok = StartMove(player, victim, MakeRearChokeKO(), true);
                } else if (ba.action == Action::Throw) {
                    ok = StartMove(player, victim, MakeBearhugSlam(), true);
                } else if (ba.action == Action::Counter) {
                    ok = StartMove(player, victim, MakeRearThrow(), true);
                } else if (ba.action == Action::ClinchSpin) {
                    ok = StartMove(player, victim, MakeRearToClinch(), true);
                } else if (ba.action == Action::ClinchRelease) {
                    if (!StartMove(player, victim, MakeRearRelease(), true)) {
                        PlayCombatSfx(player, kSfxGrabLight);
                        EndMoveToIdle(true);
                    }
                    ok = true;
                }
                if (ok) { ClearBufferedAction(); return true; }
                return false;
            }

            // ---- B. Inside FRONT_CLINCH (or immediate cancel during front_clinch_enter / clinch strike) ----
            // LMB/X Tap: Clinch Punch / Knee (stays in clinch & boosts grip!) |
            // Q/Mouse4/RB or Hold LMB: Body Slam / Spine Buster | F/RT: Rock Bottom |
            // R/B: Hip Throw | RMB/Y/LT: Powerbomb (or S+RMB Spin to Rear) |
            // C/V: Spin to Rear | Space/Shift/A: Struggle/Grip | E: Clean Release
            const bool inFrontClinchDispatch = (gMove.state == CombatState::FrontClinch) ||
                (gMove.state == CombatState::Paired &&
                 (gMove.spec.isFrontEnter || (gMove.spec.returnsToFrontClinch && gMove.spec.baseDamage > 0)));
            if (inFrontClinchDispatch) {
                void* victim = FindSimObj(gMove.victimUid);
                if (!victim || !IsLivingCharacter(victim)) {
                    EndMoveToIdle(true);
                    return false;
                }
                if (ba.action == Action::Struggle) {
                    gMove.clinchControl = Clampf(gMove.clinchControl + 0.16f, 0.f, 1.f);
                    if (gMove.clinchControl > 0.72f) gMove.struggleActiveUntil = 0.0;
                    PlayCombatSfx(player, kSfxGrabLight);
                    TriggerHitstopAndCamera(0.f, -0.012f, now);
                    ClearBufferedAction();
                    return true;
                }
                bool ok = false;
                static uint32_t sFrontHeavyCycle = 0;
                if (ba.action == Action::LightAttack) {
                    // LMB Tap in Front Clinch -> alternating Clinch Head Punch / Clinch Body Knee!
                    const MoveSpec primary   = (gMove.clinchStrikesLanded % 2 == 0) ? MakeClinchPunch() : MakeClinchKnee();
                    const MoveSpec secondary = (gMove.clinchStrikesLanded % 2 == 0) ? MakeClinchKnee()  : MakeClinchPunch();
                    ok = StartMove(player, victim, primary, true) ||
                         StartMove(player, victim, secondary, true) ||
                         StartMove(player, victim, MakeBodySlam(), true);
                } else if (ba.action == Action::HeavyAttack) {
                    // Q / Mouse4 / RB / Hold LMB -> Body Slam / Spine Buster!
                    const bool spine = ((sFrontHeavyCycle++ % 2u) == 1u);
                    ok = StartMove(player, victim, spine ? MakeSpinebuster() : MakeBodySlam(), true) ||
                         StartMove(player, victim, MakeBodySlam(), true);
                } else if (ba.action == Action::Grapple) {
                    ok = StartMove(player, victim, MakeRockBottom(), true);
                } else if (ba.action == Action::Throw) {
                    ok = StartMove(player, victim, MakeHipThrow(), true);
                } else if (ba.action == Action::Counter) {
                    if (gIn.rawMoveY < -0.45f && FindClip("clinch_to_rear_att") >= 0 && FindClip("clinch_to_rear_vic") >= 0) {
                        ok = StartMove(player, victim, MakeClinchToRear(), true);
                    } else {
                        ok = StartMove(player, victim, MakePowerbomb(), true);
                    }
                } else if (ba.action == Action::ClinchSpin) {
                    ok = StartMove(player, victim, MakeClinchToRear(), true);
                } else if (ba.action == Action::ClinchRelease) {
                    if (!StartMove(player, victim, MakeClinchRelease(), true)) {
                        PlayCombatSfx(player, kSfxGrabLight);
                        EndMoveToIdle(true);
                    }
                    ok = true;
                }
                if (ok) { ClearBufferedAction(); return true; }
                return false;
            }

            // ---- C. Idle or Cancel Window ----
            if (now > gComboResetAt) gComboStage = 0;

            const bool wantSprintGrapple = ba.sprinting || gIn.sprintHeld || (playerSpeed > 3.0f);
            const float searchRange = (ba.action == Action::Grapple && wantSprintGrapple)
                ? 5.8f
                : (ba.sprinting ? 4.8f : 3.5f);
            const float omniRadius  = (ba.action == Action::Grapple) ? 2.6f : 1.7f;
            const bool skipDowned   = (ba.action == Action::Grapple || ba.action == Action::Throw);
            TargetInfo tgt{};
            const bool haveTgt = FindBestTarget(player, pPos, pYaw, searchRange, prefDir, hasPref, tgt, omniRadius, skipDowned);
            const bool isLockedTgt = haveTgt && (gLockedTargetUid != 0) && (tgt.uid == gLockedTargetUid);

            // 1. Grapple (F): Sprint -> Spear Tackle FIRST (front or back, up to 5.6m);
            //    else Behind -> Rear Grab -> RearHold; else -> Front Clinch!
            if (ba.action == Action::Grapple) {
                if (!isCancel && wantSprintGrapple && gCfg.sprintMoves && haveTgt && !tgt.isDowned && tgt.dist2D <= 5.6f) {
                    const MoveSpec spec = tgt.isBehindTarget ? MakeSpearBack() : MakeSpearFront();
                    if (StartMove(player, tgt.actor, spec)) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                const float grabRange = isLockedTgt ? 3.30f : 3.10f;
                if (haveTgt && !tgt.isDowned && tgt.dist2D <= grabRange && tgt.isBehindTarget && gCfg.rearGrabs) {
                    if (StartMove(player, tgt.actor, MakeRearGrabEnter())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                if (haveTgt && !tgt.isDowned && tgt.dist2D <= grabRange && gCfg.grappleFinishers) {
                    if (StartFrontClinch(player, tgt.actor, now)) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                return false;
            }

            // 2. Sprint Moves (only from Idle, not mid-combo cancel)
            if (!isCancel && ba.sprinting && gCfg.sprintMoves) {
                if (ba.action == Action::LightAttack || ba.action == Action::HeavyAttack) {
                    if (haveTgt && tgt.isDowned && tgt.dist2D <= 2.4f) {
                        if (StartMove(player, tgt.actor, MakeDivingElbow())) { ClearBufferedAction(); return true; }
                    }
                    if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeRunningDropkick())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                if (ba.action == Action::Counter) {
                    if (haveTgt && tgt.dist2D <= 2.6f) {
                        if (StartMove(player, tgt.actor, MakeClothesline())) { ClearBufferedAction(); return true; }
                    }
                    if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeFlyingKick())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
            }

            // 2b. Quick Throw (R): Rear Throw from behind, Combo Throw mid-combo, or Hip Throw!
            if (ba.action == Action::Throw) {
                const float throwRange = isLockedTgt ? 2.75f : 2.30f;
                if (haveTgt && tgt.dist2D <= throwRange && !tgt.isDowned) {
                    if (tgt.isBehindTarget && gCfg.rearGrabs) {
                        if (StartMove(player, tgt.actor, MakeRearThrow())) {
                            ClearBufferedAction();
                            return true;
                        }
                    } else if (gComboStage >= 2) {
                        if (StartMove(player, tgt.actor, MakeComboThrow())) {
                            ClearBufferedAction();
                            return true;
                        }
                    } else if (StartMove(player, tgt.actor, MakeHipThrow())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                return false;
            }

            // 3. Counter / Parry (opens 0.38s window; also launches immediately if enemy is attacking in range)
            if (ba.action == Action::Counter) {
                if (gCfg.counterThrows) {
                    gParryUntil.store(now + 0.38, std::memory_order_release);
                    const float ctrRange = isLockedTgt ? 2.65f : 2.30f;
                    if (haveTgt && tgt.dist2D <= ctrRange && tgt.isAttackingPlayer && (now - gLastCounterAt) > 0.35) {
                        gLastCounterAt = now;
                        gParryUntil.store(0.0, std::memory_order_release);
                        if (LaunchNextCounter(player, tgt.actor)) {
                            ClearBufferedAction();
                            return true;
                        }
                    }
                    ClearBufferedAction();
                    return false;
                }
                return false;
            }

            // 4. Ground Attack on downed target
            if ((ba.action == Action::LightAttack || ba.action == Action::HeavyAttack) &&
                haveTgt && tgt.isDowned && tgt.dist2D <= (isLockedTgt ? 2.4f : 2.0f)) {
                if (StartMove(player, tgt.actor, MakeGroundStomp())) {
                    ClearBufferedAction();
                    return true;
                }
            }

            // 5. Heavy Attack (Stealth Rear KO / Standing Dropkick / Style Finishers)
            if (ba.action == Action::HeavyAttack) {
                // Quick Stealth KO from behind
                if (haveTgt && tgt.dist2D <= (isLockedTgt ? 2.5f : 2.1f) && tgt.isBehindTarget && !tgt.isDowned && gCfg.rearGrabs) {
                    if (StartMove(player, tgt.actor, MakeRearTakedownKO())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                // Mid-range or Forward + Heavy -> Standing Dropkick
                if ((haveTgt && tgt.dist2D >= 1.8f && tgt.dist2D <= 3.4f) || ba.relFwd > 0.45f) {
                    if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeStandingDropkick())) {
                        ClearBufferedAction();
                        return true;
                    }
                }
                // Style-based Heavy / Combo Finisher
                const bool closeTgt = haveTgt && tgt.dist2D <= (isLockedTgt ? 2.65f : 2.15f);
                if (gCfg.style == STYLE_BRAWLER) {
                    if (closeTgt && gComboStage >= 2) {
                        if (StartMove(player, tgt.actor, MakeRockBottom())) { ClearBufferedAction(); return true; }
                    }
                    if (closeTgt && StartMove(player, tgt.actor, MakeComboThrow())) { ClearBufferedAction(); return true; }
                } else if (gCfg.style == STYLE_STRIKER) {
                    gStrikerHeavyToggle = !gStrikerHeavyToggle;
                    if (gStrikerHeavyToggle && closeTgt) {
                        if (StartMove(player, tgt.actor, MakeRoundhouse())) { ClearBufferedAction(); return true; }
                    }
                    if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeSpinKick())) { ClearBufferedAction(); return true; }
                } else {
                    // Balanced: combo finishers & roundhouse / spin kick / combo throw
                    if (closeTgt && gComboStage >= 2) {
                        if (StartMove(player, tgt.actor, MakeComboThrow())) { ClearBufferedAction(); return true; }
                    }
                    if (closeTgt && StartMove(player, tgt.actor, MakeRoundhouse())) { ClearBufferedAction(); return true; }
                    if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeSpinKick())) { ClearBufferedAction(); return true; }
                }
                // Fallback standing dropkick
                if (StartMove(player, haveTgt ? tgt.actor : nullptr, MakeStandingDropkick())) {
                    ClearBufferedAction();
                    return true;
                }
                return false;
            }

            // 6. Light Attack: 4-Hit Combo Chain
            if (ba.action == Action::LightAttack) {
                const float pairedRange = isLockedTgt ? 2.95f : 2.45f;
                void* pairedTgt = (haveTgt && tgt.dist2D <= pairedRange && !tgt.isDowned) ? tgt.actor : nullptr;
                MoveSpec spec = MakeCombo1();
                switch (gComboStage) {
                case 0: spec = MakeCombo1(); break;
                case 1: spec = MakeCombo2(); break;
                case 2: spec = MakeCombo3(); break;
                default: spec = MakeCombo4(); break;
                }
                if (StartMove(player, pairedTgt, spec)) {
                    ClearBufferedAction();
                    return true;
                }
            }
            return false;
        }

        // ---- 10. Input Polling (Zero-Delay KB+M + XInput + Native Intention) ----
        static void PollInputs(void* player, double now, float playerSpeed)
        {
            const bool focused = GameHasFocus();
            const bool wndLmbPressed      = gRawIn.lmbPressed.exchange(false, std::memory_order_acq_rel);
            const bool intAttPressed      = gIntentionIn.attackPressed.exchange(false, std::memory_order_acq_rel);
            gRawIn.lmbReleased.exchange(false, std::memory_order_acq_rel);
            gIntentionIn.attackReleased.exchange(false, std::memory_order_acq_rel);
            const bool wndHeavyPressed    = gRawIn.heavyPressed.exchange(false, std::memory_order_acq_rel);
            const bool wndThrowPressed    = gRawIn.throwPressed.exchange(false, std::memory_order_acq_rel);
            const bool wndRmbPressed      = gRawIn.rmbPressed.exchange(false, std::memory_order_acq_rel);
            const bool intCtrPressed      = gIntentionIn.counterPressed.exchange(false, std::memory_order_acq_rel);
            const bool wndGrapPressed     = gRawIn.grapplePressed.exchange(false, std::memory_order_acq_rel);
            const bool intGrpPressed      = gIntentionIn.grapplePressed.exchange(false, std::memory_order_acq_rel);
            const bool wndStrugglePressed = gRawIn.strugglePressed.exchange(false, std::memory_order_acq_rel);
            const bool wndCPressed        = gRawIn.cPressed.exchange(false, std::memory_order_acq_rel);
            const bool wndVPressed        = gRawIn.vPressed.exchange(false, std::memory_order_acq_rel);
            const bool wndEPressed        = gRawIn.ePressed.exchange(false, std::memory_order_acq_rel);
            gIn.struggleTapped = false;
            gIn.carryThrowEdge = false;
            gIn.carryPutDownEdge = false;

            if (!focused) {
                gRawIn.lmbDown.store(false, std::memory_order_relaxed);
                gRawIn.rmbDown.store(false, std::memory_order_relaxed);
                gIntentionIn.attackDown.store(false, std::memory_order_relaxed);
                gLockOnHeld.store(false, std::memory_order_release);
                gLockedTargetUid = 0;
                gIn.prevAttackDown = false;
                gIn.heavyHoldFired = false;
                gIn.prevHeavyDown = false;
                gIn.prevThrowDown = false;
                gIn.prevGrappleDown = false;
                gIn.prevRmbDown = false;
                gIn.prevCounterDown = false;
                gIn.prevStruggleDown = false;
                gIn.prevVDown = false;
                gIn.prevCDown = false;
                gIn.prevEDown = false;
                gIn.rawMoveX = gIn.rawMoveY = 0.f;
                gIn.moveWorldX = gIn.moveWorldY = 0.f;
                gIn.moveHeld = false;
                gIn.sprintHeld = false;
                return;
            }

            const bool inFrontClinchState = (gMove.state == CombatState::FrontClinch) ||
                (gMove.state == CombatState::Paired && (gMove.spec.isFrontEnter || gMove.spec.returnsToFrontClinch));
            const bool inRearHoldState = (gMove.state == CombatState::RearHold) ||
                (gMove.state == CombatState::Paired && (gMove.spec.isRearEnter || gMove.spec.returnsToRearHold));
            const bool inClinchOrHold = inFrontClinchState || inRearHoldState;

            const bool npcConvSuppress = !inClinchOrHold && (gMove.state == CombatState::Idle) && IsJasonNpcInteractActive();
            const bool allowPickupR = gHasPickupTarget.load(std::memory_order_acquire) &&
                                      !inClinchOrHold && (gMove.state == CombatState::Idle);
            const bool kbmLmbDown   = gRawIn.lmbDown.load(std::memory_order_relaxed) ||
                                      ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
            const bool kbmVDown     = ((GetAsyncKeyState('V') & 0x8000) != 0);
            const bool kbmHeavyDown = (!npcConvSuppress && ((GetAsyncKeyState('Q') & 0x8000) != 0)) ||
                                      (!inClinchOrHold && kbmVDown) ||
                                      ((GetAsyncKeyState(VK_XBUTTON1) & 0x8000) != 0);
            const bool kbmThrowDown = !npcConvSuppress && !allowPickupR && ((GetAsyncKeyState('R') & 0x8000) != 0);
            const bool kbmGrapDown  = ((GetAsyncKeyState('F') & 0x8000) != 0);
            const bool kbmRmbDown   = gRawIn.rmbDown.load(std::memory_order_relaxed) ||
                                      ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
            const bool kbmCDown     = ((GetAsyncKeyState('C') & 0x8000) != 0);
            const bool kbmEDown     = ((GetAsyncKeyState('E') & 0x8000) != 0);
            const bool kbmParryKey  = !inClinchOrHold && kbmCDown;
            const bool kbmSprint    = ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0) ||
                                      ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0);

            // Movement vector in camera space (inX = right, inY = forward)
            float inX = 0.f, inY = 0.f;
            if (GetAsyncKeyState('W') & 0x8000) inY += 1.f;
            if (GetAsyncKeyState('S') & 0x8000) inY -= 1.f;
            if (GetAsyncKeyState('D') & 0x8000) inX += 1.f;
            if (GetAsyncKeyState('A') & 0x8000) inX -= 1.f;

            const bool kbmAny = kbmLmbDown || kbmHeavyDown || kbmVDown || kbmThrowDown || kbmGrapDown ||
                                kbmRmbDown || kbmCDown || kbmEDown || kbmSprint || wndLmbPressed || wndHeavyPressed ||
                                wndThrowPressed || wndRmbPressed || wndGrapPressed || wndStrugglePressed ||
                                wndCPressed || wndVPressed || wndEPressed ||
                                (inX != 0.f || inY != 0.f);
            if (kbmAny) {
                gUsingGamepad.store(false, std::memory_order_relaxed);
            }

            bool padAttackDown  = false;
            bool padHeavyDown   = false;
            bool padThrowDown   = false;
            bool padGrappleDown = false;
            bool padLockOnDown  = false;
            bool padCounterDown = false;
            bool padSprintDown  = false;

            // XInput Gamepad polling (with 2s backoff on missing slots, same idiom as playervault.cc)
            if (auto fn = XInputFn()) {
                static ULONGLONG skipUntil[4]{};
                const ULONGLONG tick = GetTickCount64();
                for (DWORD i = 0; i < 4; ++i) {
                    if (tick < skipUntil[i]) continue;
                    XINPUT_STATE st{};
                    if (fn(i, &st) != ERROR_SUCCESS) { skipUntil[i] = tick + 2000ull; continue; }

                    const WORD btn = st.Gamepad.wButtons;
                    const bool rtDown = st.Gamepad.bRightTrigger > 90;
                    const bool ltDown = st.Gamepad.bLeftTrigger > 90;
                    const float lx = st.Gamepad.sThumbLX / 32767.f;
                    const float ly = st.Gamepad.sThumbLY / 32767.f;
                    const float rx = st.Gamepad.sThumbRX / 32767.f;
                    const float ry = st.Gamepad.sThumbRY / 32767.f;
                    const bool lStick = (lx * lx + ly * ly) > (0.28f * 0.28f);
                    const bool rStick = (rx * rx + ry * ry) > (0.28f * 0.28f);

                    if (btn != 0 || rtDown || ltDown || lStick || rStick) {
                        gUsingGamepad.store(true, std::memory_order_relaxed);
                    }
                    if (!npcConvSuppress && (btn & XINPUT_GAMEPAD_X)) padAttackDown  = true;
                    if (btn & XINPUT_GAMEPAD_RIGHT_SHOULDER)          padHeavyDown   = true;
                    if (rtDown)                                       padGrappleDown = true;
                    if (!npcConvSuppress && (btn & XINPUT_GAMEPAD_B)) {
                        if (inClinchOrHold) padThrowDown   = true;
                        else                padGrappleDown = true;
                    }
                    if (ltDown)                                       padLockOnDown  = true;
                    if (!npcConvSuppress && (btn & XINPUT_GAMEPAD_Y)) padCounterDown = true;
                    if (btn & XINPUT_GAMEPAD_A)              padSprintDown  = true;
                    if (lStick) {
                        inX = lx;
                        inY = ly;
                    }
                    break;
                }
            }

            // Only fall back to gIntentionIn.attackDown/attackPressed when WndProc mouse is NOT active
            // (e.g. Raw Mouse Input or custom keyboard attack bind).
            const bool wndMouseActive = gRawIn.hadWndProcMouse.load(std::memory_order_relaxed) &&
                                        ((now - gLastWndProcMouseAt.load(std::memory_order_relaxed)) < 2.0);
            const bool attackDown  = kbmLmbDown || padAttackDown ||
                                     (!wndMouseActive && gIntentionIn.attackDown.load(std::memory_order_relaxed));
            const bool heavyDown   = kbmHeavyDown || padHeavyDown;
            const bool throwDown   = kbmThrowDown || padThrowDown;
            const bool grappleDown = kbmGrapDown || padGrappleDown;
            const bool lockOnDown  = kbmRmbDown || padLockOnDown;
            const bool counterDown = kbmParryKey || padCounterDown;
            const bool sprintDown  = kbmSprint || padSprintDown;

            // OPG Lock-On Hold (RMB / Gamepad LT): cleanly engages Lock-On without triggering stock counter/dodge!
            gLockOnHeld.store(lockOnDown, std::memory_order_release);
            if (!lockOnDown) {
                gLockedTargetUid = 0;
            }

            // Convert camera-relative movement into world-space & Wei-relative (relFwd, relRight)
            const float inLen = std::hypot(inX, inY);
            gIn.rawMoveX = inX;
            gIn.rawMoveY = inY;
            gIn.moveHeld = inLen > 0.25f;
            gIn.moveWorldX = 0.f;
            gIn.moveWorldY = 0.f;
            gIn.relFwd = 0.f;
            gIn.relRight = 0.f;
            if (gIn.moveHeld) {
                const float nx = inX / inLen, ny = inY / inLen;
                float camFwd[2]{}, camRight[2]{};
                if (GetCameraForward2D(camFwd, camRight)) {
                    const float worldMoveX = camFwd[0] * ny + camRight[0] * nx;
                    const float worldMoveY = camFwd[1] * ny + camRight[1] * nx;
                    gIn.moveWorldX = worldMoveX;
                    gIn.moveWorldY = worldMoveY;
                    const float pYaw = GetYaw(player);
                    const float pFwdX = cosf(pYaw), pFwdY = sinf(pYaw);
                    const float pRightX = pFwdY, pRightY = -pFwdX;
                    gIn.relFwd   = worldMoveX * pFwdX + worldMoveY * pFwdY;
                    gIn.relRight = worldMoveX * pRightX + worldMoveY * pRightY;
                } else {
                    const float pYaw = GetYaw(player);
                    const float pFwdX = cosf(pYaw), pFwdY = sinf(pYaw);
                    const float pRightX = pFwdY, pRightY = -pFwdX;
                    gIn.moveWorldX = pFwdX * ny + pRightX * nx;
                    gIn.moveWorldY = pFwdY * ny + pRightY * nx;
                    gIn.relFwd = ny;
                    gIn.relRight = nx;
                }
            }

            // Sprint state: responsive instant sprint detection (Space/Shift + move, OR high run speed > 3.3 m/s)
            if (sprintDown && gIn.moveHeld) {
                if (gIn.sprintHoldSince <= 0.0) gIn.sprintHoldSince = now;
            } else {
                gIn.sprintHoldSince = 0.0;
            }
            gIn.sprintHeld = sprintDown;
            const bool sprinting = (sprintDown && (playerSpeed > 1.7f || gIn.moveHeld)) || (playerSpeed > 3.3f);

            // 1. INSTANT ON-PRESS Light Attack (0ms lag! Zero release-wait!)
            const bool attackJustPressed = (attackDown && !gIn.prevAttackDown) ||
                                           (wndLmbPressed && !gIn.prevAttackDown) ||
                                           (!wndMouseActive && intAttPressed && !gIn.prevAttackDown);

            // While carrying a body, route LMB / E to Carry Throw / Put Down and suppress melee buffering!
            if (gCarry.state != CarryState::None) {
                gIn.carryThrowEdge   = attackJustPressed;
                gIn.carryPutDownEdge = (kbmEDown && !gIn.prevEDown) || (wndEPressed && !gIn.prevEDown);
                gIn.prevAttackDown   = attackDown;
                gIn.prevHeavyDown    = heavyDown;
                gIn.prevThrowDown    = throwDown;
                gIn.prevGrappleDown  = grappleDown;
                gIn.prevRmbDown      = lockOnDown;
                gIn.prevCounterDown  = counterDown;
                gIn.prevStruggleDown = sprintDown;
                gIn.prevVDown        = kbmVDown;
                gIn.prevCDown        = kbmCDown;
                gIn.prevEDown        = kbmEDown;
                gLockOnHeld.store(false, std::memory_order_release);
                gLockedTargetUid = 0;
                ClearBufferedAction();
                return;
            }

            if (attackJustPressed) {
                gIn.attackDownAt = now;
                gIn.heavyHoldFired = false;
                QueueBufferedAction(Action::LightAttack, now, sprinting);
            }
            // Optional Hold-LMB/X >= 0.24s Heavy Upgrade during idle, light strike, OR clinch/rear hold (Tap = Clinch Punch, Hold = Slam/Suplex!)
            if (attackDown && !gIn.heavyHoldFired && (now - gIn.attackDownAt) >= 0.24) {
                const bool allowHoldUpgrade = (gMove.state == CombatState::Idle) ||
                    (gMove.state == CombatState::FrontClinch) ||
                    (gMove.state == CombatState::RearHold) ||
                    ((gMove.state == CombatState::Standalone || gMove.state == CombatState::Paired) &&
                     gMove.spec.kind == MoveKind::LightStrike);
                if (allowHoldUpgrade) {
                    gIn.heavyHoldFired = true;
                    QueueBufferedAction(Action::HeavyAttack, now, sprinting);
                }
            }
            gIn.prevAttackDown = attackDown;

            // 2. Dedicated Instant Heavy Attack (Q / Mouse4 / Gamepad RB; V outside clinch)
            if (!npcConvSuppress &&
                ((heavyDown && !gIn.prevHeavyDown) || (wndHeavyPressed && !gIn.prevHeavyDown)) &&
                (now - gIn.lastHeavyAt) > 0.06) {
                gIn.lastHeavyAt = now;
                QueueBufferedAction(Action::HeavyAttack, now, sprinting);
            }
            gIn.prevHeavyDown = heavyDown;

            // 3. Dedicated Instant Throw (R / Gamepad B in clinch — Clinch Strike / Hip Throw / Bearhug Slam / Quick Throw!)
            if (!npcConvSuppress && !allowPickupR &&
                ((throwDown && !gIn.prevThrowDown) || (wndThrowPressed && !gIn.prevThrowDown)) &&
                (now - gIn.lastThrowAt) > 0.06) {
                gIn.lastThrowAt = now;
                QueueBufferedAction(Action::Throw, now, sprinting);
            }
            gIn.prevThrowDown = throwDown;

            // 4. Grapple rising edge (F / Gamepad RT / B outside clinch — ALWAYS responsive; car enter still wins when no NPC is closer!)
            if (((grappleDown && !gIn.prevGrappleDown) ||
                 ((wndGrapPressed || intGrpPressed) && !gIn.prevGrappleDown)) &&
                (now - gIn.lastGrappleAt) > 0.06) {
                gIn.lastGrappleAt = now;
                QueueBufferedAction(Action::Grapple, now, sprinting);
            }
            gIn.prevGrappleDown = grappleDown;

            // 5. RMB/LT tap & Dedicated Counter/Parry (C / Gamepad Y)
            // - In Front Clinch / Rear Hold: RMB/LT or Gamepad Y triggers Powerbomb (or S+RMB Spin) / Rear Throw.
            //   Keyboard C spins FrontClinch <-> RearHold; V spins in FrontClinch or rib-punches in RearHold;
            //   E releases cleanly; Space / Left Shift / Gamepad A taps Struggle/Grip!
            // - Outside clinches: tapping RMB/LT opens a 0.38s parry window WITHOUT breaking Lock-On.
            const bool rmbJustPressed = (lockOnDown && !gIn.prevRmbDown) ||
                                        (wndRmbPressed && !gIn.prevRmbDown);
            const bool ctrJustPressed = (counterDown && !gIn.prevCounterDown) ||
                                        (intCtrPressed && !gIn.prevCounterDown);
            if (inClinchOrHold) {
                if ((rmbJustPressed || ctrJustPressed) && (now - gIn.lastCounterAt) > 0.06) {
                    gIn.lastCounterAt = now;
                    QueueBufferedAction(Action::Counter, now, false);
                }

                // Struggle / Grip overpower tap (Space / Left Shift / Gamepad A)
                const bool struggleJustPressed = (sprintDown && !gIn.prevStruggleDown) ||
                                                 (wndStrugglePressed && !gIn.prevStruggleDown);
                if (struggleJustPressed && (now - gIn.lastStruggleAt) > 0.05) {
                    gIn.lastStruggleAt = now;
                    gIn.struggleTapped = true;
                    if (!HasBufferedAction(now)) {
                        QueueBufferedAction(Action::Struggle, now, false);
                    }
                }

                // Front <-> Rear Spin (C in FrontClinch/RearHold, or V in FrontClinch) & Rear Rib Punch (V in RearHold)
                const bool cJustPressed = (kbmCDown && !gIn.prevCDown) || (wndCPressed && !gIn.prevCDown);
                const bool vJustPressed = (kbmVDown && !gIn.prevVDown) || (wndVPressed && !gIn.prevVDown);
                const bool eJustPressed = (kbmEDown && !gIn.prevEDown) || (wndEPressed && !gIn.prevEDown);
                if ((now - gIn.lastClinchUtilAt) > 0.08) {
                    if (eJustPressed) {
                        gIn.lastClinchUtilAt = now;
                        QueueBufferedAction(Action::ClinchRelease, now, false);
                    } else if (cJustPressed) {
                        gIn.lastClinchUtilAt = now;
                        QueueBufferedAction(Action::ClinchSpin, now, false);
                    } else if (vJustPressed) {
                        gIn.lastClinchUtilAt = now;
                        QueueBufferedAction(inRearHoldState ? Action::RearPunch : Action::ClinchSpin, now, false);
                    }
                }
            } else {
                if (rmbJustPressed && (now - gIn.lastCounterAt) > 0.06 && gCfg.counterThrows) {
                    gIn.lastCounterAt = now;
                    gParryUntil.store(now + 0.38, std::memory_order_release);
                    if (gNearCounterTarget.load(std::memory_order_acquire)) {
                        QueueBufferedAction(Action::Counter, now, false);
                    }
                } else if (ctrJustPressed && (now - gIn.lastCounterAt) > 0.06) {
                    gIn.lastCounterAt = now;
                    if (gCfg.counterThrows) {
                        gParryUntil.store(now + 0.38, std::memory_order_release);
                    }
                    QueueBufferedAction(Action::Counter, now, sprinting);
                }
            }
            gIn.prevRmbDown = lockOnDown;
            gIn.prevCounterDown = counterDown;
            gIn.prevStruggleDown = sprintDown;
            gIn.prevVDown = kbmVDown;
            gIn.prevCDown = kbmCDown;
            gIn.prevEDown = kbmEDown;
        }

        // ---- 11. Mod Manager Settings Provider Registration ----
        static void RegisterSettingsProvider()
        {
            ModSettingsProvider p{};
            p.modId       = "expanded_movesets";
            p.displayName = "Expanded Movesets";
            p.pageTitle   = "EXPANDED MOVESETS SETTINGS";
            p.summary     = "Melee combat overhaul: 4-hit combos, drop kicks, spear tackles, rear grabs, suplexes, wrestling slams, and counter throws.";
            p.isEnabled   = []() { return gCfg.enabled; };
            p.onResetDefaults = []() { ResetDefaults(); };
            p.buildItems  = [](std::vector<ModSettingItem>& out) {
                auto addToggle = [&](const char* label, const char* desc, bool* field) {
                    ModSettingItem it{};
                    it.label       = label;
                    it.description = desc;
                    it.kind        = ModSettingKind::Toggle;
                    it.getBool     = [field]() { return *field; };
                    it.setBool     = [field](bool v) { *field = v; SaveConfig(); };
                    out.push_back(std::move(it));
                };

                addToggle("Expanded Movesets",
                    "Master toggle for custom melee combos, slams, drop kicks, and counters.",
                    &gCfg.enabled);

                {
                    ModSettingItem it{};
                    it.label       = "Fighting Style";
                    it.description = "Adjusts Heavy Attack finishers: Balanced, Brawler (Throws & Rock Bottoms), or Striker (Roundhouse & Spin Kicks).";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "Balanced", "Brawler (Slams)", "Striker (Kicks)" };
                    it.getIndex    = []() { return gCfg.style; };
                    it.setIndex    = [](int idx) { gCfg.style = (std::max)(0, (std::min)(2, idx)); SaveConfig(); };
                    out.push_back(std::move(it));
                }

                {
                    ModSettingItem it{};
                    it.label       = "Move Damage Scale";
                    it.description = "Scales melee damage dealt by Expanded Movesets strikes, slams, suplexes, and counters.";
                    it.kind        = ModSettingKind::Spinner;
                    it.options     = { "50%", "75%", "100%", "125%", "150%", "175%", "200%" };
                    it.getIndex    = []() { return gCfg.damageScaleIdx; };
                    it.setIndex    = [](int idx) { gCfg.damageScaleIdx = (std::max)(0, (std::min)(6, idx)); SaveConfig(); };
                    out.push_back(std::move(it));
                }

                addToggle("Wrestling Slams & Grapples",
                    "Front grapple clinch into Body Slam, Spine Buster, Rock Bottom, Powerbomb, Bearhug Slam, and Hip Throw.",
                    &gCfg.grappleFinishers);

                addToggle("Rear Grabs & Suplexes",
                    "Grab enemies from behind for Standing Suplex, German Suplex, Rear Choke KO, Rear Throw, and Stealth KO.",
                    &gCfg.rearGrabs);

                addToggle("Sprint Dropkick & Spear",
                    "Running Drop Kick (Sprint+Attack), Spear Tackle (Sprint+Grapple), and Running Clothesline / Flying Kick.",
                    &gCfg.sprintMoves);

                addToggle("Counter Throws & Parries",
                    "Timed Counter (RMB / Y) intercepts incoming melee hits into Over-the-Shoulder Suplex, Parry Slam, Hip Throw, or Counter Hook.",
                    &gCfg.counterThrows);

                addToggle("Impact Hitstop",
                    "Brief martial-arts impact freeze frames on heavy strikes, drop kicks, spears, and slams.",
                    &gCfg.hitstop);

                addToggle("Combat & Lock-On Camera FX",
                    "Native-style RMB lock-on target framing & zoom FOV plus subtle impact camera punch and shake.",
                    &gCfg.cameraFx);

                addToggle("OPG Combat Prompts",
                    "Show contextual OPG melee & grapple prompts, clinch meter, and hitmarkers.",
                    &gCfg.opgPrompts);

                addToggle("Body Pickup & Carry",
                    "Pick up, carry over the shoulder, put down, drop, or throw dead and KO'd bodies (G / Hold E).",
                    &gCfg.bodyCarry);

                addToggle("NPC OPG Fighting Styles",
                    "Unarmed hostile NPCs fight with 4 distinct OPG martial-arts styles (Brawler, Brute, Striker, Scrappy) with blocks, taunts, and counterable attacks.",
                    &gCfg.npcOpgCombat);

                addToggle("Debug Logging",
                    "Write detailed move dispatch and impact diagnostics to sdmod.log.",
                    &gCfg.debugLog);

                {
                    ModSettingItem it{};
                    it.label       = "Reset Defaults";
                    it.description = "Restore all Expanded Movesets settings to their default values.";
                    it.kind        = ModSettingKind::Action;
                    it.actionText  = "RESET";
                    it.onActivate  = []() { ResetDefaults(); };
                    out.push_back(std::move(it));
                }
            };
            RegisterModSettingsProvider(std::move(p));
        }

        // ---- 12. Pose Clip Sampling Helper (Worker-Thread Safe!) ----
        // Fast 8-slot MRU cache of (rig, numBones, firstBoneHash) -> resolved Sleeping Dogs bone indices!
        // Eliminates up to 236 engine Skeleton::GetBoneIndex calls per frame during paired slams/crossfades.
        struct RigBoneCacheEntry
        {
            void*    rig = nullptr;
            uint32_t numBones = 0;
            uint32_t firstHash = 0;
            int8_t   indices[emfmt::kMaxBones]{};
        };
        static SRWLOCK gRigCacheLock = SRWLOCK_INIT;
        static RigBoneCacheEntry gRigCache[8]{};
        static size_t gRigCacheNext = 0;

        static bool SampleClipBones(void* rig, int clipIdx, float clipTime,
            bool hasBone[125], float boneQ[125][4], bool& hasRootT, float rootT[3])
        {
            if (clipIdx < 0 || clipIdx >= static_cast<int>(gClips.size())) return false;
            const Clip& c = gClips[clipIdx];
            if (c.numFrames == 0 || c.numBones == 0 || c.numBones > emfmt::kMaxBones || c.samples.empty()) return false;

            int8_t boneIdx[emfmt::kMaxBones]{};
            bool cacheHit = false;
            const uint32_t firstHash = c.boneHashes[0];
            AcquireSRWLockShared(&gRigCacheLock);
            for (size_t i = 0; i < 8; ++i) {
                if (gRigCache[i].rig == rig && gRigCache[i].numBones == c.numBones && gRigCache[i].firstHash == firstHash) {
                    memcpy(boneIdx, gRigCache[i].indices, c.numBones);
                    cacheHit = true;
                    break;
                }
            }
            ReleaseSRWLockShared(&gRigCacheLock);

            if (!cacheHit) {
                for (uint32_t b = 0; b < c.numBones; ++b) {
                    const int idx = E.boneIndex(rig, c.boneHashes[b]);
                    boneIdx[b] = (idx >= 0 && idx < 125) ? static_cast<int8_t>(idx) : static_cast<int8_t>(-1);
                }
                AcquireSRWLockExclusive(&gRigCacheLock);
                RigBoneCacheEntry& slot = gRigCache[gRigCacheNext++ & 7u];
                slot.rig = rig;
                slot.numBones = c.numBones;
                slot.firstHash = firstHash;
                memcpy(slot.indices, boneIdx, c.numBones);
                ReleaseSRWLockExclusive(&gRigCacheLock);
            }

            const float fpos = (c.numFrames > 1 && c.duration > 1e-4f)
                ? Clampf(clipTime, 0.f, c.duration) * c.fps : 0.f;
            const uint32_t f0 = (std::min)(static_cast<uint32_t>(floorf(fpos)), c.numFrames - 1);
            const uint32_t f1 = (f0 + 1 < c.numFrames) ? (f0 + 1) : f0;
            const float alpha = Clampf(fpos - floorf(fpos), 0.f, 1.f);

            const bool unclampedZ = (c.flags & (emfmt::kClipAirborne | emfmt::kClipPaired)) != 0;

            for (uint32_t b = 0; b < c.numBones; ++b) {
                const int idx = static_cast<int>(boneIdx[b]);
                if (idx < 0) continue;
                const auto& s0 = c.samples[static_cast<size_t>(f0) * c.numBones + b];
                const auto& s1 = c.samples[static_cast<size_t>(f1) * c.numBones + b];
                QLerp(s0.q, s1.q, alpha, boneQ[idx]);
                hasBone[idx] = true;
                if (idx == 0) {
                    rootT[0] = s0.t[0] + (s1.t[0] - s0.t[0]) * alpha;
                    rootT[1] = s0.t[1] + (s1.t[1] - s0.t[1]) * alpha;
                    const float z = s0.t[2] + (s1.t[2] - s0.t[2]) * alpha;
                    rootT[2] = unclampedZ ? z : Clampf(z, 0.14f, 1.08f);
                    hasRootT = true;
                }
            }
            return true;
        }
    }

    // =========================================================================
    // EXPORTED HOOK TAPS
    // =========================================================================

    void InstallExpandedMovesets(const std::vector<Mod>& mods)
    {
        if (gInstalled) return;
        gInstalled = true;

        gHashPelvis    = Hash32Upper("BIP01 PELVIS");
        gHashSpine     = Hash32Upper("BIP01 SPINE");
        gHashSpine1    = Hash32Upper("BIP01 SPINE1");
        gHashSpine2    = Hash32Upper("BIP01 SPINE2");
        gHashSpine3    = Hash32Upper("BIP01 SPINE3");
        gHashNeck      = Hash32Upper("BIP01 NECK");
        gHashHead      = Hash32Upper("BIP01 HEAD");
        gHashLClavicle = Hash32Upper("BIP01 L CLAVICLE");
        gHashRClavicle = Hash32Upper("BIP01 R CLAVICLE");
        gHashLUpperArm = Hash32Upper("BIP01 L UPPERARM");
        gHashLForearm  = Hash32Upper("BIP01 L FOREARM");
        gHashLHand     = Hash32Upper("BIP01 L HAND");
        gHashRUpperArm = Hash32Upper("BIP01 R UPPERARM");
        gHashRForearm  = Hash32Upper("BIP01 R FOREARM");
        gHashRHand     = Hash32Upper("BIP01 R HAND");
        gHashLThigh    = Hash32Upper("BIP01 L THIGH");
        gHashLCalf     = Hash32Upper("BIP01 L CALF");
        gHashLFoot     = Hash32Upper("BIP01 L FOOT");
        gHashRThigh    = Hash32Upper("BIP01 R THIGH");
        gHashRCalf     = Hash32Upper("BIP01 R CALF");
        gHashRFoot     = Hash32Upper("BIP01 R FOOT");

        std::string modDir = "sdmod\\mods\\expanded_movesets";
        for (const auto& m : mods) {
            if (m.id == "expanded_movesets") {
                modDir = m.dir;
                break;
            }
        }

        sprintf_s(gIniPath, "%s\\mod.ini", modDir.c_str());
        LoadConfig();
        RegisterSettingsProvider();
        InitExpandedMovesetsUi(modDir.c_str());

        // Try canonical bank paths in priority order
        const std::string paths[] = {
            modDir + "\\expanded_movesets.sdanim",
            modDir + "\\build\\expanded_movesets.sdanim",
            "sdmod\\mods\\expanded_movesets\\expanded_movesets.sdanim",
            "sdmod\\mods\\expanded_movesets\\build\\expanded_movesets.sdanim",
        };
        bool bankLoaded = false;
        for (const auto& path : paths) {
            if (LoadClipBankFile(path)) {
                bankLoaded = true;
                break;
            }
        }
        if (!bankLoaded) {
            Log("expanded_movesets: expanded_movesets.sdanim not found (mod standing by safely)");
        }

        Log("expanded_movesets: initialized (enabled=%d style=%d dmg=%.0f%% clips=%zu)",
            gCfg.enabled ? 1 : 0, gCfg.style, DamageScale() * 100.f, gClips.size());
    }

    bool ExpandedMovesetsOnInput(HWND /*window*/, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (!gCfg.enabled || gClips.empty() || !gPlayerMovesetActive.load(std::memory_order_acquire))
            return false;
        if (IsModMenuActive() || PauseMenuOpen() || IncheonIntroActive())
            return false;

        const bool inClinch = gPlayerInClinch.load(std::memory_order_acquire);
        const bool inCombatOrMove = gPlayerInMove.load(std::memory_order_acquire) ||
                                    inClinch ||
                                    gLockOnHeld.load(std::memory_order_acquire) ||
                                    gNearGrappleTarget.load(std::memory_order_acquire) ||
                                    gNearCounterTarget.load(std::memory_order_acquire) ||
                                    gCombatHudActive.load(std::memory_order_acquire);

        switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            gUsingGamepad.store(false, std::memory_order_relaxed);
            gRawIn.hadWndProcMouse.store(true, std::memory_order_relaxed);
            gLastWndProcMouseAt.store(NowSec(), std::memory_order_relaxed);
            gRawIn.lmbDown.store(true, std::memory_order_relaxed);
            gRawIn.lmbPressed.store(true, std::memory_order_release);
            return true; // Unconditionally swallow native unarmed melee punch
        case WM_LBUTTONUP:
            gRawIn.lmbDown.store(false, std::memory_order_relaxed);
            gRawIn.lmbReleased.store(true, std::memory_order_release);
            return false; // Let button-UP pass through so game never latches a stuck mouse button
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
            if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
                gUsingGamepad.store(false, std::memory_order_relaxed);
                gRawIn.hadWndProcMouse.store(true, std::memory_order_relaxed);
                gLastWndProcMouseAt.store(NowSec(), std::memory_order_relaxed);
                gRawIn.heavyPressed.store(true, std::memory_order_release);
                if (inCombatOrMove) {
                    gRawIn.xbtn1Swallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
            }
            return false;
        case WM_XBUTTONUP:
            if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1 &&
                gRawIn.xbtn1Swallowed.exchange(false, std::memory_order_acq_rel)) {
                return true;
            }
            return false;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
            gUsingGamepad.store(false, std::memory_order_relaxed);
            gRawIn.hadWndProcMouse.store(true, std::memory_order_relaxed);
            gLastWndProcMouseAt.store(NowSec(), std::memory_order_relaxed);
            gRawIn.rmbDown.store(true, std::memory_order_relaxed);
            gRawIn.rmbPressed.store(true, std::memory_order_release);
            gRawIn.rmbSwallowed.store(true, std::memory_order_relaxed);
            return true; // Unconditionally routed to Expanded Movesets Lock-On (+ quick counter tap)
        case WM_RBUTTONUP:
            gRawIn.rmbDown.store(false, std::memory_order_relaxed);
            gRawIn.rmbSwallowed.store(false, std::memory_order_relaxed);
            return false; // Let button-UP pass through so game never latches a stuck RMB state
        case WM_KEYDOWN: {
            const bool isRepeat = (lParam & (1LL << 30)) != 0;
            gUsingGamepad.store(false, std::memory_order_relaxed);
            if (wParam == 'F') {
                if (ShouldBlockGrab()) {
                    if (!isRepeat) gRawIn.grapplePressed.store(true, std::memory_order_release);
                    gRawIn.fSwallowed.store(true, std::memory_order_relaxed);
                    return true; // Routed to Expanded Movesets Front Clinch / Rear Grab / Spear
                }
                return false; // Let Sleeping Dogs handle vehicle hijack/enter, pickups, and world POIs!
            } else if (wParam == 'Q') {
                if (!inClinch && IsJasonNpcInteractActive()) {
                    gRawIn.qSwallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
                if (!isRepeat) gRawIn.heavyPressed.store(true, std::memory_order_release);
                if (inCombatOrMove) {
                    gRawIn.qSwallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
            } else if (wParam == 'V') {
                if (!isRepeat) {
                    if (inClinch) gRawIn.vPressed.store(true, std::memory_order_release);
                    else          gRawIn.heavyPressed.store(true, std::memory_order_release);
                }
                if (inCombatOrMove) {
                    gRawIn.vSwallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
            } else if (wParam == 'R') {
                const bool hasPickup = gHasPickupTarget.load(std::memory_order_acquire);
                if (hasPickup && !inClinch && !gPlayerInMove.load(std::memory_order_acquire)) {
                    return false; // Always let Sleeping Dogs pick up ground weapons!
                }
                if (!inClinch && IsJasonNpcInteractActive()) {
                    gRawIn.rSwallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
                if (!isRepeat) gRawIn.throwPressed.store(true, std::memory_order_release);
                if (inCombatOrMove && !hasPickup) {
                    gRawIn.rSwallowed.store(true, std::memory_order_relaxed);
                    return true;
                }
            } else if (wParam == 'G') {
                if (gCfg.bodyCarry &&
                    (gNearCarryCorpse.load(std::memory_order_acquire) || gPlayerCarrying.load(std::memory_order_acquire))) {
                    if (!isRepeat) gRawIn.gPressed.store(true, std::memory_order_release);
                    gRawIn.gSwallowed.store(true, std::memory_order_relaxed);
                    return true; // Routed to OPG Body Pick Up / Drop Body!
                }
            } else if (gPlayerCarrying.load(std::memory_order_acquire) && wParam == 'E') {
                if (!isRepeat) gRawIn.ePressed.store(true, std::memory_order_release);
                gRawIn.eSwallowed.store(true, std::memory_order_relaxed);
                return true; // Routed to OPG Body Put Down!
            } else if (!inClinch && wParam == 'E' && IsJasonNpcInteractActive() &&
                       !gNearVehicleEnter.load(std::memory_order_acquire)) {
                gRawIn.eSwallowed.store(true, std::memory_order_relaxed);
                return true; // Swallow E while conversing so stock car-enter / shop POI never fires!
            } else if (inClinch && wParam == VK_SPACE) {
                if (!isRepeat) gRawIn.strugglePressed.store(true, std::memory_order_release);
                gRawIn.spaceSwallowed.store(true, std::memory_order_relaxed);
                return true; // Swallow Space during clinch so Wei overpowers instead of jumping!
            } else if (inClinch && (wParam == VK_SHIFT || wParam == VK_LSHIFT)) {
                if (!isRepeat) gRawIn.strugglePressed.store(true, std::memory_order_release);
                gRawIn.shiftSwallowed.store(true, std::memory_order_relaxed);
                return true; // Swallow Shift during clinch so SHIFT icon on radial ring works cleanly!
            } else if (inClinch && wParam == 'C') {
                if (!isRepeat) gRawIn.cPressed.store(true, std::memory_order_release);
                gRawIn.cSwallowed.store(true, std::memory_order_relaxed);
                return true; // Swallow C during clinch for Front <-> Rear Spin!
            } else if (inClinch && wParam == 'E') {
                if (!isRepeat) gRawIn.ePressed.store(true, std::memory_order_release);
                gRawIn.eSwallowed.store(true, std::memory_order_relaxed);
                return true; // Swallow E during clinch for Clean Release!
            }
            return false;
        }
        case WM_KEYUP:
            if (wParam == 'F') {
                gRawIn.fSwallowed.store(false, std::memory_order_relaxed);
                return false; // Let key-UP pass through so game never latches a stuck F state
            }
            if (wParam == VK_SPACE) {
                gRawIn.spaceSwallowed.store(false, std::memory_order_relaxed);
                return false; // Let key-UP pass through so game never latches Space
            }
            if (wParam == VK_SHIFT || wParam == VK_LSHIFT) {
                gRawIn.shiftSwallowed.store(false, std::memory_order_relaxed);
                return false; // Let key-UP pass through so game never latches Shift
            }
            if (wParam == 'C') {
                gRawIn.cSwallowed.store(false, std::memory_order_relaxed);
                return false;
            }
            if (wParam == 'E') {
                gRawIn.eSwallowed.store(false, std::memory_order_relaxed);
                return false;
            }
            if (wParam == 'G') {
                gRawIn.gSwallowed.store(false, std::memory_order_relaxed);
                return false;
            }
            if (wParam == 'Q' && gRawIn.qSwallowed.exchange(false, std::memory_order_acq_rel)) return true;
            if (wParam == 'V' && gRawIn.vSwallowed.exchange(false, std::memory_order_acq_rel)) return true;
            if (wParam == 'R' && gRawIn.rSwallowed.exchange(false, std::memory_order_acq_rel)) return true;
            return false;
        default:
            return false;
        }
    }

    bool ExpandedMovesetsOnIncomingHit(void* target, void* attacker, const uint8_t* hitRecord)
    {
        if (!gCfg.enabled || gClips.empty() || !target) return false;
        void* player = LocalPlayer();
        if (!player || target != player) return false;

        // Never counter explosions
        if (hitRecord && Rd<void*>(hitRecord, 0x110) != nullptr) return false;

        const double now = gSimNow.load(std::memory_order_relaxed);
        gIncomingHitAt.store(now, std::memory_order_release);

        // If hit while carrying a dead body, flag main thread to safely release the corpse to ragdoll
        if (gPlayerCarrying.load(std::memory_order_acquire)) {
            gRawIn.gPressed.store(true, std::memory_order_release);
        }

        // Protect Wei from stray melee interruptions while executing a paired sync move
        if (gMove.state == CombatState::Paired) {
            return true;
        }

        if (!gCfg.counterThrows) return false;

        const double parryUntil = gParryUntil.load(std::memory_order_acquire);
        if (now <= parryUntil && (now - gLastCounterAt) > 0.35) {
            uint32_t attUid = 0;
            if (attacker && attacker != player && IsCharacterSimObject(attacker) && IsLivingCharacter(attacker)) {
                attUid = SimUidOf(attacker);
            }
            // If HitReaction hook had no attacker param, mark sentinel 0xFFFFFFFFu so Frame() resolves nearest melee attacker
            gPendingCounterUid.store(attUid ? attUid : 0xFFFFFFFFu, std::memory_order_release);
            gParryUntil.store(0.0, std::memory_order_release);
            return true;
        }
        return false;
    }

    static void UpdateNearbyTargetFlags(void* player, const float pPos[3], float /*pYaw*/, double now, float grappleRange, float counterRange)
    {
        // Always inspect native Sleeping Dogs TargetingSystemBase slots for pickups, world POIs & vehicles!
        const bool hasPickup = (TargetOf(player, kTargetPickupItem) != nullptr);
        const bool hasWorldInteract = (TargetOf(player, kTargetPoiUse) != nullptr) ||
                                      (TargetOf(player, kTargetInteractiveProp) != nullptr);

        void* hijackVeh = TargetOf(player, kTargetHijackableVehicle);
        void* vehActHijack = TargetOf(player, kTargetVehicleActionHijack);
        void* vehActHijackPot = TargetOf(player, kTargetVehicleActionHijackPot);
        void* nearVeh = TargetOf(player, kTargetVehicle);

        float vehDist = 1e9f;
        auto sampleVehDist = [&](void* v) {
            if (!v) return;
            float vPos[3]{};
            if (GetPos(v, vPos) && fabsf(vPos[2] - pPos[2]) <= 2.5f) {
                const float d = std::hypot(vPos[0] - pPos[0], vPos[1] - pPos[1]);
                if (d < vehDist) vehDist = d;
            }
        };
        sampleVehDist(hijackVeh);
        sampleVehDist(vehActHijack);
        sampleVehDist(vehActHijackPot);
        sampleVehDist(nearVeh);

        const bool nearVehicleEnter = (hijackVeh != nullptr) || (vehActHijack != nullptr) ||
                                      (vehActHijackPot != nullptr) ||
                                      (nearVeh != nullptr && vehDist <= 3.0f);
        if (nearVehicleEnter && vehDist > 1e8f) vehDist = 3.0f;

        gHasPickupTarget.store(hasPickup, std::memory_order_release);
        gHasWorldInteractTarget.store(hasWorldInteract, std::memory_order_release);
        gNearVehicleEnter.store(nearVehicleEnter, std::memory_order_release);

        if (gMove.state != CombatState::Idle) {
            gNearGrappleNpc.store(true, std::memory_order_release);
            gNearGrappleTarget.store(true, std::memory_order_release);
            gNearCounterTarget.store(true, std::memory_order_release);
            gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
            return;
        }

        uint32_t uids[128]{};
        size_t count = 0;
        AcquireSRWLockShared(&gActorsLock);
        for (int i = 0; i < 128; ++i) {
            if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 3.5) {
                uids[count++] = gWorldActors[i].uid;
            }
        }
        ReleaseSRWLockShared(&gActorsLock);

        float minGrappleNpcDist = 1e9f;
        bool nearCounter = false;
        bool attackingEnemyNearby = false;
        for (size_t i = 0; i < count; ++i) {
            void* so = FindSimObj(uids[i]);
            if (!so || so == player || !IsCharacterSimObject(so) || !IsLivingCharacter(so) || InVehicle(so))
                continue;
            float tPos[3]{};
            if (!GetPos(so, tPos)) continue;
            if (fabsf(tPos[2] - pPos[2]) > 1.85f) continue;
            const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
            const float d = std::hypot(dx, dy);
            const bool attackingMe = (d <= 5.5f) &&
                                     ((TargetOf(so, kTargetAttacking) == player) ||
                                      IsNpcWindingUpAgainstPlayer(uids[i], SimUidOf(player)));
            if (d <= grappleRange && d < minGrappleNpcDist && !IsActorDowned(so, uids[i], tPos)) {
                minGrappleNpcDist = d;
            }
            if (d <= counterRange && attackingMe) nearCounter = true;
            // ONLY extend combat stance when an enemy is actively attacking Wei (NOT passive pedestrians!)
            if (attackingMe) attackingEnemyNearby = true;
        }
        const bool carCloserIdle = nearVehicleEnter && (vehDist <= 2.6f) &&
                                   !gLockOnHeld.load(std::memory_order_acquire) &&
                                   (now >= gCombatActiveUntil) &&
                                   (vehDist < minGrappleNpcDist);
        const bool nearGrappleNpc = (minGrappleNpcDist <= grappleRange) && !carCloserIdle;
        gNearGrappleNpc.store(nearGrappleNpc, std::memory_order_release);
        gNearGrappleTarget.store(nearGrappleNpc, std::memory_order_release);
        gNearCounterTarget.store(nearCounter, std::memory_order_release);
        if (attackingEnemyNearby) {
            gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
        }
    }

    struct LockOnInfo
    {
        void* actor = nullptr;
        uint32_t uid = 0;
        float pos[3]{};
        float dist2D = 0.f;
        float yawToLock = 0.f;
        bool isBehind = false;
        bool isThreat = false;
        bool isDowned = false;
    };

    static bool UpdateLockOnTarget(void* player, const float pPos[3], float pYaw, double now, LockOnInfo& out)
    {
        out = {};
        if (!gLockOnHeld.load(std::memory_order_acquire)) {
            gLockedTargetUid = 0;
            return false;
        }
        if (gMove.state == CombatState::Paired ||
            gMove.state == CombatState::FrontClinch ||
            gMove.state == CombatState::RearHold) {
            return false;
        }

        auto fillLock = [&](uint32_t uid, float maxDist) -> bool {
            if (!uid) return false;
            void* so = FindSimObj(uid);
            if (!so || so == player || !IsCharacterSimObject(so) || !IsLivingCharacter(so) || InVehicle(so))
                return false;
            qMatrix44 m{};
            if (!GetWorldMatrix(so, m)) return false;
            const float tPos[3] = { m.m[3][0], m.m[3][1], m.m[3][2] };
            if (fabsf(tPos[2] - pPos[2]) > 2.5f) return false;
            const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
            const float d = std::hypot(dx, dy);
            if (d > maxDist || d < 0.05f) return false;

            const float ux = dx / d, uy = dy / d;
            const float tfLen = (std::max)(0.01f, std::hypot(m.m[0][0], m.m[0][1]));
            const float tfx = m.m[0][0] / tfLen, tfy = m.m[0][1] / tfLen;

            out.actor = so;
            out.uid = uid;
            memcpy(out.pos, tPos, sizeof(tPos));
            out.dist2D = d;
            out.yawToLock = atan2f(dy, dx);
            out.isBehind = (tfx * (-ux) + tfy * (-uy)) < -0.30f;
            out.isThreat = (TargetOf(so, kTargetAttacking) == player) ||
                           IsNpcWindingUpAgainstPlayer(uid, SimUidOf(player));
            out.isDowned = IsActorDowned(so, uid, tPos);
            return true;
        };

        // 1. Keep existing locked target if alive and within 10.5m horizontally, |dz| <= 2.5m
        if (gLockedTargetUid != 0 && fillLock(gLockedTargetUid, 10.5f)) {
            return true;
        }
        gLockedTargetUid = 0;

        // 2. Acquire nearest living character within 9.0m (prefer camera forward cone, 360-deg fallback)
        uint32_t uids[128]{};
        size_t count = 0;
        AcquireSRWLockShared(&gActorsLock);
        for (int i = 0; i < 128; ++i) {
            if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 3.5) {
                uids[count++] = gWorldActors[i].uid;
            }
        }
        ReleaseSRWLockShared(&gActorsLock);

        float camFwd[2]{}, camRight[2]{};
        float fwdX = cosf(pYaw), fwdY = sinf(pYaw);
        if (GetCameraForward2D(camFwd, camRight)) {
            fwdX = camFwd[0];
            fwdY = camFwd[1];
        }

        uint32_t bestConeUid = 0;
        float bestConeScore = 1e9f;
        uint32_t bestAnyUid = 0;
        float bestAnyScore = 1e9f;

        for (size_t i = 0; i < count; ++i) {
            void* so = FindSimObj(uids[i]);
            if (!so || so == player || !IsCharacterSimObject(so) || !IsLivingCharacter(so) || InVehicle(so))
                continue;
            float tPos[3]{};
            if (!GetPos(so, tPos)) continue;
            if (fabsf(tPos[2] - pPos[2]) > 2.5f) continue;
            const float dx = tPos[0] - pPos[0], dy = tPos[1] - pPos[1];
            const float d = std::hypot(dx, dy);
            if (d > 9.0f || d < 0.05f) continue;

            const float align = (dx / d) * fwdX + (dy / d) * fwdY;
            const bool attackingMe = (TargetOf(so, kTargetAttacking) == player) ||
                                     IsNpcWindingUpAgainstPlayer(uids[i], SimUidOf(player));
            const float threatBonus = attackingMe ? 1.0f : 0.f;

            if (align >= 0.25f) {
                const float sc = d - align * 2.5f - threatBonus;
                if (sc < bestConeScore) {
                    bestConeScore = sc;
                    bestConeUid = uids[i];
                }
            }
            const float anySc = d - threatBonus;
            if (anySc < bestAnyScore) {
                bestAnyScore = anySc;
                bestAnyUid = uids[i];
            }
        }

        const uint32_t chosen = bestConeUid ? bestConeUid : bestAnyUid;
        if (chosen && fillLock(chosen, 9.0f)) {
            gLockedTargetUid = chosen;
            return true;
        }
        return false;
    }

        // ---- Clinch Movement, Wall Collision & Seamless Loop Crossfade Helpers ----
        static bool CanClinchStepDir(void* player, void* victim, const float attPos[3], const float vicPos[3],
            float dx, float dy)
        {
            const float len = std::hypot(dx, dy);
            if (len < 1e-5f) return true;
            const float ux = dx / len, uy = dy / len;
            const float look = 0.55f + len;
            const float aFrom[3] = { attPos[0], attPos[1], attPos[2] + 1.0f };
            const float aTo[3]   = { attPos[0] + ux * look, attPos[1] + uy * look, attPos[2] + 1.0f };
            if (CastRayIgnore2(aFrom, aTo, player, victim)) return false;
            const float vFrom[3] = { vicPos[0], vicPos[1], vicPos[2] + 1.0f };
            const float vTo[3]   = { vicPos[0] + ux * look, vicPos[1] + uy * look, vicPos[2] + 1.0f };
            if (CastRayIgnore2(vFrom, vTo, player, victim)) return false;
            return true;
        }

        static void ApplyClinchMovementAndSteering(void* player, void* victim,
            float maxFwdSpeed, float maxStrafeSpeed, float maxTurnDegSec, float dt)
        {
            float attPos[3]{}, vicPos[3]{}, dummyYaw = 0.f;
            if (!ComputeCurrentAnalyticalAtt(attPos, dummyYaw)) GetPos(player, attPos);
            if (!ComputeCurrentAnalyticalVic(vicPos, dummyYaw)) GetPos(victim, vicPos);

            // Smoothly steer anchorYaw toward camera forward so Wei can aim throws & slams
            float camFwd[2]{}, camRight[2]{};
            if (GetCameraForward2D(camFwd, camRight)) {
                const float camYaw = atan2f(camFwd[1], camFwd[0]);
                const float diff = WrapAngle(camYaw - gMove.anchorYaw);
                const float turnDeg = gIn.moveHeld ? maxTurnDegSec : 45.f;
                if (gIn.moveHeld || fabsf(diff) > 0.12f) {
                    const float step = turnDeg * kDeg2Rad * dt;
                    gMove.anchorYaw = WrapAngle(gMove.anchorYaw + Clampf(diff, -step, step));
                }
            }

            if (gIn.moveHeld) {
                const float aFwdX = cosf(gMove.anchorYaw), aFwdY = sinf(gMove.anchorYaw);
                const float aRightX = aFwdY, aRightY = -aFwdX;
                const float cRelFwd   = gIn.moveWorldX * aFwdX   + gIn.moveWorldY * aFwdY;
                const float cRelRight = gIn.moveWorldX * aRightX + gIn.moveWorldY * aRightY;
                const float speed = (fabsf(cRelFwd) >= fabsf(cRelRight)) ? maxFwdSpeed : maxStrafeSpeed;
                const float dx = gIn.moveWorldX * speed * dt;
                const float dy = gIn.moveWorldY * speed * dt;

                if (CanClinchStepDir(player, victim, attPos, vicPos, dx, dy)) {
                    gMove.anchorPos[0] += dx;
                    gMove.anchorPos[1] += dy;
                } else if (fabsf(dx) > 1e-4f && CanClinchStepDir(player, victim, attPos, vicPos, dx, 0.f)) {
                    gMove.anchorPos[0] += dx;
                } else if (fabsf(dy) > 1e-4f && CanClinchStepDir(player, victim, attPos, vicPos, 0.f, dy)) {
                    gMove.anchorPos[1] += dy;
                }
            }

            // Smoothly conform anchor Z to floor elevation
            float gz = gMove.anchorPos[2];
            if (GroundZ(gMove.anchorPos, player, gz) && fabsf(gz - gMove.anchorPos[2]) < 0.65f) {
                gMove.anchorPos[2] += (gz - gMove.anchorPos[2]) * Clampf(dt * 14.f, 0.f, 1.f);
            }
        }

        static void SwitchClinchLoopClip(int wantMode, int wantAtt, int wantVic)
        {
            if (wantAtt < 0 || wantVic < 0) return;
            if (wantMode == gMove.clinchLocoMode && gMove.attClipIdx == wantAtt && gMove.vicClipIdx == wantVic) return;

            const float curLoopT = (gMove.isLoopingHold && gMove.duration > 1e-4f)
                                   ? fmodf(gMove.moveTime, gMove.duration)
                                   : gMove.moveTime;
            if (gMove.attClipIdx >= 0) {
                gMove.prevClipIdx     = gMove.attClipIdx;
                gMove.prevClipTime    = curLoopT;
            }
            if (gMove.vicClipIdx >= 0) {
                gMove.prevVicClipIdx  = gMove.vicClipIdx;
                gMove.prevVicClipTime = curLoopT;
            }
            gMove.crossfadeDur   = 0.14f;
            gMove.crossfadeTime  = 0.f;
            gMove.attClipIdx     = wantAtt;
            gMove.vicClipIdx     = wantVic;
            gMove.duration       = gClips[wantAtt].duration;
            gMove.moveTime       = 0.f;
            gMove.isLoopingHold  = true;
            gMove.clinchLocoMode = wantMode;
        }

        static void UpdateClinchStruggleState(void* victim, double now, float dt)
        {
            gMove.clinchTimeHeld += dt;
            if (gMove.nextStruggleBurstAt <= 0.0) {
                gMove.nextStruggleBurstAt = now + 1.25;
            }
            if (now >= gMove.nextStruggleBurstAt) {
                gMove.struggleActiveUntil = now + 0.55;
                // Next struggle surge every 1.15-1.60s
                const float jitter = fmodf(gMove.clinchTimeHeld * 0.37f + static_cast<float>(gMove.clinchStrikesLanded) * 0.19f, 0.45f);
                gMove.nextStruggleBurstAt = now + 1.15 + static_cast<double>(jitter);
                PlayCombatSfx(victim, kSfxGrabShove);
                TriggerHitstopAndCamera(0.f, 0.015f, now);
            }

            const bool victimWeakened = (HealthFractionOf(victim) < 0.35f) || (gMove.clinchStrikesLanded > 0);
            const bool inBurst = (now < gMove.struggleActiveUntil);
            const float drainRate = victimWeakened
                ? (inBurst ? 0.15f : 0.09f)
                : (inBurst ? 0.24f : 0.15f);
            gMove.clinchControl = Clampf(gMove.clinchControl - drainRate * dt, 0.f, 1.f);
        }

        // =========================================================================
        // FEATURE 1: OPG Dead-Body Pick Up / Carry / Put Down / Drop / Throw
        // =========================================================================
        static bool IsUidInPendingRagdolls(uint32_t uid)
        {
            for (const auto& p : gPendingRagdolls) {
                if (p.uid == uid) return true;
            }
            return false;
        }

        static bool IsUidInReactions(uint32_t uid)
        {
            for (const auto& r : gReactions) {
                if (r.uid == uid) return true;
            }
            return false;
        }

        static bool GetCorpsePickPos(void* corpse, float outPos[3])
        {
            if (!corpse) return false;
            void* cr = CreatureOf(corpse);
            if (cr && E.boneIndex) {
                if (void* skel = Rd<void*>(cr, 0x1E0)) {
                    const int pelv = E.boneIndex(skel, gHashPelvis);
                    if (pelv >= 0 && GetBoneWorldPos(cr, pelv, outPos)) return true;
                }
            }
            return GetPos(corpse, outPos);
        }

        static bool FindNearestCarryCorpse(void* player, const float pPos[3], double now,
            uint32_t& outUid, float outPos[3])
        {
            outUid = 0;
            outPos[0] = outPos[1] = outPos[2] = 0.f;
            if (!player || !gCfg.bodyCarry) return false;

            uint32_t candidates[160]{};
            size_t count = 0;
            auto pushCand = [&](uint32_t uid) {
                if (!uid || count >= 160) return;
                for (size_t i = 0; i < count; ++i) {
                    if (candidates[i] == uid) return;
                }
                candidates[count++] = uid;
            };

            // 1. Walk Sleeping Dogs' live intrusive qList<RagdollComponent> (0x2081A38, node @ +0x58)
            //    so corpses killed by gunfire, vehicles, or minutes ago are always discoverable!
            {
                const uintptr_t sentinel = Base() + kRagdollListHead;
                uintptr_t node = *reinterpret_cast<const uintptr_t*>(sentinel + 0x08);
                int safety = 0;
                while (node > 0x10000u && node != sentinel && safety++ < 128) {
                    uint8_t* rc = reinterpret_cast<uint8_t*>(node - 0x58u);
                    void* so = Rd<void*>(rc, 0x28);
                    if (so && reinterpret_cast<uintptr_t>(so) > 0x10000u &&
                        so != player && IsCharacterSimObject(so) && !IsLivingCharacter(so)) {
                        pushCand(SimUidOf(so));
                    }
                    node = *reinterpret_cast<const uintptr_t*>(node + 0x08);
                }
            }

            // 2. Also include dead characters recorded by TrackWorldActor within last 120s
            //    and any newly-dead actors still in gWorldActors!
            AcquireSRWLockShared(&gActorsLock);
            for (int i = 0; i < 64; ++i) {
                if (gCorpseActors[i].uid && (now - gCorpseActors[i].seenAt) < 120.0) {
                    pushCand(gCorpseActors[i].uid);
                }
            }
            for (int i = 0; i < 128; ++i) {
                if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 15.0) {
                    pushCand(gWorldActors[i].uid);
                }
            }
            ReleaseSRWLockShared(&gActorsLock);

            // 3. Fallback: periodic lightweight SimObjectManager scan if no candidate was found yet
            static double sLastTreeCorpseScan = -10.0;
            if (count == 0 && (now - sLastTreeCorpseScan) >= 0.30) {
                sLastTreeCorpseScan = now;
                using TreeHead_t = void*(__fastcall*)(void*);
                using TreeNext_t = void*(__fastcall*)(void*, void*);
                static constexpr Func kCorpseTreeHead = { "qBaseTreeRB::GetHead", 0, 0x170B20, "48 8B 51 08 48 83 C1 20 48 8B 42 08" };
                static constexpr Func kCorpseTreeNext = { "qBaseTreeRB::GetNext", 0, 0x1714C0, "4C 8B 42 10 4C 8D 49 20 4C 8B D1" };
                static const auto fnHead = reinterpret_cast<TreeHead_t>(Resolve(kCorpseTreeHead));
                static const auto fnNext = reinterpret_cast<TreeNext_t>(Resolve(kCorpseTreeNext));
                if (fnHead && fnNext) {
                    void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);
                    int walked = 0;
                    for (void* node = fnHead(tree); node && walked++ < 600; node = fnNext(tree, node)) {
                        auto* so = static_cast<uint8_t*>(node) - 0x28;
                        if (so == player || !IsCharacterSimObject(so) || IsLivingCharacter(so) || InVehicle(so)) continue;
                        pushCand(SimUidOf(so));
                    }
                }
            }

            float bestDist = 2.85f;
            for (size_t i = 0; i < count; ++i) {
                const uint32_t uid = candidates[i];
                if (IsUidInPendingRagdolls(uid) || IsUidInReactions(uid) || GoreIsDismembered(uid)) continue;
                void* so = FindSimObj(uid);
                if (!so || so == player || !IsCharacterSimObject(so) || IsLivingCharacter(so) || InVehicle(so)) continue;
                if (!CreatureOf(so) || !TransformNodeOf(so)) continue;

                float cPos[3]{};
                if (!GetCorpsePickPos(so, cPos)) continue;
                if (fabsf(cPos[2] - pPos[2]) >= 1.50f) continue;
                const float d = std::hypot(cPos[0] - pPos[0], cPos[1] - pPos[1]);
                if (d <= bestDist) {
                    bestDist = d;
                    outUid = uid;
                    memcpy(outPos, cPos, sizeof(cPos));
                }
            }
            return outUid != 0;
        }

        static void ReleaseCarriedCorpseToRagdoll(void* corpse, const float vel[3],
            int holdClipIdx, float holdClipTime, bool preserveCarryRagdoll = true)
        {
            gCarrySuspendedUid.store(0u, std::memory_order_release);
            gCarryCorpseCreature.store(nullptr, std::memory_order_release);
            if (!corpse || !IsCharacterSimObject(corpse)) return;

            // Ensure RagdollComponent will immediately recreate & initialize dynamic Havok ragdoll from live pose!
            if (uint8_t* rc = RagdollCompOf(corpse)) {
                *reinterpret_cast<uint32_t*>(rc + 0x8C) = 0u; // STATE_VELOCITY_TRACKING
                *reinterpret_cast<uint32_t*>(rc + 0x90) = 1u; // Force 0x47C1DD recreation if mRagdoll == nullptr
            }
            LaunchVictimIntoNativeRagdoll(corpse, vel, holdClipIdx, holdClipTime, preserveCarryRagdoll);
        }

        static void StepLimbPendulum(LimbPendulum2D& s, float driveP, float driveR,
            float omega, float zeta, float maxP, float maxR, float dt)
        {
            // Sub-stepped semi-implicit Euler: unconditionally stable at any framerate (30..240+ FPS)
            const int steps = (dt > 0.012f) ? (std::min)(6, static_cast<int>(ceilf(dt / 0.010f))) : 1;
            const float h = dt / static_cast<float>(steps);
            const float k = omega * omega;
            const float d = 2.0f * zeta * omega;
            for (int i = 0; i < steps; ++i) {
                const float ap = driveP - k * s.p - d * s.vp;
                const float ar = driveR - k * s.r - d * s.vr;
                s.vp += ap * h;
                s.vr += ar * h;
                s.p  += s.vp * h;
                s.r  += s.vr * h;
                if (s.p > maxP)  { s.p = maxP;  if (s.vp > 0.f) s.vp *= -0.25f; }
                if (s.p < -maxP) { s.p = -maxP; if (s.vp < 0.f) s.vp *= -0.25f; }
                if (s.r > maxR)  { s.r = maxR;  if (s.vr > 0.f) s.vr *= -0.25f; }
                if (s.r < -maxR) { s.r = -maxR; if (s.vr < 0.f) s.vr *= -0.25f; }
            }
        }

        static void UpdateCarryRagdollSim(const float refPos[3], float yaw, float playerSpeed,
            float targetWeight, float dt, float extraPitchKick = 0.f, float extraRollKick = 0.f)
        {
            auto& rag = gCarry.rag;
            const float safeDt = Clampf(dt, 0.001f, 0.05f);

            // Smoothly blend secondary ragdoll limb weight
            const float wStep = safeDt * 3.5f;
            if (rag.weight < targetWeight)      rag.weight = (std::min)(targetWeight, rag.weight + wStep);
            else if (rag.weight > targetWeight) rag.weight = (std::max)(targetWeight, rag.weight - wStep);

            float aFwd = 0.f, aRight = 0.f, aUp = 0.f, yawVel = 0.f;
            if (rag.havePrevMotion) {
                const float vx = (refPos[0] - rag.prevRefPos[0]) / safeDt;
                const float vy = (refPos[1] - rag.prevRefPos[1]) / safeDt;
                const float vz = (refPos[2] - rag.prevRefPos[2]) / safeDt;
                const float axW = Clampf((vx - rag.prevVel[0]) / safeDt, -22.f, 22.f);
                const float ayW = Clampf((vy - rag.prevVel[1]) / safeDt, -22.f, 22.f);
                const float azW = Clampf((vz - rag.prevVel[2]) / safeDt, -26.f, 26.f);

                const float c = cosf(yaw), s = sinf(yaw);
                const float rx = s, ry = -c; // SD right = (sin(yaw), -cos(yaw))
                aFwd   = axW * c  + ayW * s;
                aRight = axW * rx + ayW * ry;
                aUp    = azW;
                yawVel = Clampf(WrapAngle(yaw - rag.prevYaw) / safeDt, -9.f, 9.f);

                // Light low-pass on stored velocity prevents single-frame teleports from spiking
                const float va = 1.f - expf(-24.f * safeDt);
                rag.prevVel[0] += (Clampf(vx, -12.f, 12.f) - rag.prevVel[0]) * va;
                rag.prevVel[1] += (Clampf(vy, -12.f, 12.f) - rag.prevVel[1]) * va;
                rag.prevVel[2] += (Clampf(vz, -10.f, 10.f) - rag.prevVel[2]) * va;
            } else {
                rag.prevVel[0] = rag.prevVel[1] = rag.prevVel[2] = 0.f;
                rag.havePrevMotion = true;
            }
            memcpy(rag.prevRefPos, refPos, sizeof(rag.prevRefPos));
            rag.prevYaw = yaw;

            // Organic footstep & idle-breath excitation (keeps corpse feeling weighty, limp, never plastic-frozen!)
            const float pace = (playerSpeed > 0.35f) ? Clampf(1.45f + playerSpeed * 0.95f, 1.5f, 6.2f) : 1.15f;
            rag.idlePhase += safeDt * pace;
            const float strideAmp = Clampf(playerSpeed / 3.8f, 0.f, 1.25f);
            const float strideBounce = sinf(rag.idlePhase * 2.0f) * strideAmp * 4.5f;
            const float strideSway   = cosf(rag.idlePhase) * strideAmp * 2.6f;
            const float idleBreath   = sinf(rag.idlePhase * 1.15f) * 0.55f;

            const float vertExc = aUp + strideBounce;
            const float latExc  = aRight + yawVel * 2.8f + strideSway;

            // 6 independent damped ragdoll chains with staggered natural frequencies (out-of-phase organic motion!)
            StepLimbPendulum(rag.torso,
                -vertExc * 0.38f - aFwd * 0.25f + idleBreath * 0.50f + extraPitchKick * 0.5f,
                -latExc  * 0.28f + extraRollKick * 0.5f,
                9.2f, 0.42f, 0.20f, 0.16f, safeDt);

            StepLimbPendulum(rag.head,
                -vertExc * 0.95f - aFwd * 0.72f + sinf(rag.idlePhase * 1.4f) * (0.85f + strideAmp * 1.8f) + extraPitchKick,
                -latExc  * 0.85f + cosf(rag.idlePhase * 0.9f) * (0.65f + strideAmp * 1.4f) + extraRollKick,
                6.0f, 0.26f, 0.50f, 0.42f, safeDt);

            StepLimbPendulum(rag.armL,
                -vertExc * 0.88f - aFwd * 0.82f + sinf(rag.idlePhase * 1.6f + 0.7f) * (0.90f + strideAmp * 2.4f) + extraPitchKick,
                -latExc  * 0.92f + cosf(rag.idlePhase * 1.1f + 0.3f) * (0.70f + strideAmp * 1.9f) + extraRollKick,
                5.3f, 0.23f, 0.56f, 0.46f, safeDt);

            StepLimbPendulum(rag.armR,
                -vertExc * 0.84f - aFwd * 0.78f + sinf(rag.idlePhase * 1.5f + 2.1f) * (0.85f + strideAmp * 2.2f) + extraPitchKick,
                -latExc  * 0.88f + cosf(rag.idlePhase * 1.2f + 1.8f) * (0.65f + strideAmp * 1.8f) + extraRollKick,
                5.8f, 0.24f, 0.54f, 0.44f, safeDt);

            StepLimbPendulum(rag.legL,
                -vertExc * 0.76f + aFwd * 0.68f + sinf(rag.idlePhase * 1.9f + 0.4f) * (0.55f + strideAmp * 2.6f) - extraPitchKick * 0.8f,
                -latExc  * 0.66f + cosf(rag.idlePhase * 1.0f + 1.1f) * (0.45f + strideAmp * 1.6f) + extraRollKick * 0.7f,
                6.6f, 0.28f, 0.48f, 0.34f, safeDt);

            StepLimbPendulum(rag.legR,
                -vertExc * 0.72f + aFwd * 0.64f + sinf(rag.idlePhase * 1.9f + 2.9f) * (0.55f + strideAmp * 2.5f) - extraPitchKick * 0.8f,
                -latExc  * 0.62f + cosf(rag.idlePhase * 1.0f + 2.5f) * (0.45f + strideAmp * 1.5f) + extraRollKick * 0.7f,
                7.1f, 0.29f, 0.48f, 0.34f, safeDt);

            gLastCarryRagdollSnap.weight     = SmoothStep(rag.weight);
            gLastCarryRagdollSnap.torsoPitch = rag.torso.p;
            gLastCarryRagdollSnap.torsoRoll  = rag.torso.r;
            gLastCarryRagdollSnap.headPitch  = rag.head.p;
            gLastCarryRagdollSnap.headRoll   = rag.head.r;
            gLastCarryRagdollSnap.armLPitch  = rag.armL.p;
            gLastCarryRagdollSnap.armLRoll   = rag.armL.r;
            gLastCarryRagdollSnap.armRPitch  = rag.armR.p;
            gLastCarryRagdollSnap.armRRoll   = rag.armR.r;
            gLastCarryRagdollSnap.legLPitch  = rag.legL.p;
            gLastCarryRagdollSnap.legLRoll   = rag.legL.r;
            gLastCarryRagdollSnap.legRPitch  = rag.legR.p;
            gLastCarryRagdollSnap.legRRoll   = rag.legR.r;
        }

        static bool SamplePlayerCarryShoulder(void* player, const float pPos[3], float curYaw,
            float dt, float outDelta[3])
        {
            outDelta[0] = outDelta[1] = outDelta[2] = 0.f;
            void* cr = CreatureOf(player);
            if (!cr || !E.boneIndex || !gHashLClavicle) return false;
            void* skel = Rd<void*>(cr, 0x1E0);
            if (!skel) return false;
            const int clavIdx = E.boneIndex(skel, gHashLClavicle);
            if (clavIdx < 0) return false;

            float clavW[3]{};
            if (!GetBoneWorldPos(cr, clavIdx, clavW)) return false;

            const float c = cosf(curYaw), s = sinf(curYaw);
            if (!gCarry.rag.haveShoulderCalib) {
                // Calibrate exact rest shoulder offset in player-local frame on frame 1 of Carrying (zero pop!)
                const float dx = clavW[0] - pPos[0];
                const float dy = clavW[1] - pPos[1];
                const float dz = clavW[2] - pPos[2];
                gCarry.rag.baseClavLocal[0] =  dx * c + dy * s;
                gCarry.rag.baseClavLocal[1] = -dx * s + dy * c;
                gCarry.rag.baseClavLocal[2] =  dz;
                gCarry.rag.smoothShoulderDelta[0] = 0.f;
                gCarry.rag.smoothShoulderDelta[1] = 0.f;
                gCarry.rag.smoothShoulderDelta[2] = 0.f;
                gCarry.rag.haveShoulderCalib = true;
                return true;
            }

            // Live world shoulder bob/lean/sway relative to flat character root (pPos, curYaw)
            const float expX = pPos[0] + gCarry.rag.baseClavLocal[0] * c - gCarry.rag.baseClavLocal[1] * s;
            const float expY = pPos[1] + gCarry.rag.baseClavLocal[0] * s + gCarry.rag.baseClavLocal[1] * c;
            const float expZ = pPos[2] + gCarry.rag.baseClavLocal[2];
            const float rawDX = Clampf(clavW[0] - expX, -0.22f, 0.22f);
            const float rawDY = Clampf(clavW[1] - expY, -0.22f, 0.22f);
            const float rawDZ = Clampf(clavW[2] - expZ, -0.22f, 0.22f);

            const float alpha = 1.f - expf(-28.f * Clampf(dt, 0.001f, 0.05f));
            gCarry.rag.smoothShoulderDelta[0] += (rawDX - gCarry.rag.smoothShoulderDelta[0]) * alpha;
            gCarry.rag.smoothShoulderDelta[1] += (rawDY - gCarry.rag.smoothShoulderDelta[1]) * alpha;
            gCarry.rag.smoothShoulderDelta[2] += (rawDZ - gCarry.rag.smoothShoulderDelta[2]) * alpha;
            memcpy(outDelta, gCarry.rag.smoothShoulderDelta, 12);
            return true;
        }

        static void ResetCarryState(bool smoothPlayerFade)
        {
            if (smoothPlayerFade && gCarry.attClipIdx >= 0) {
                gMove.fadeOutClipIdx   = gCarry.attClipIdx;
                gMove.fadeOutClipTime  = (gCarry.state == CarryState::Carrying && gCarry.duration > 1e-4f)
                                         ? fmodf(gCarry.time, gCarry.duration) : gCarry.time;
                gMove.fadeOutTotal     = 0.20f;
                gMove.fadeOutRemaining = 0.20f;
                gMove.fadeOutUpperBody = (gCarry.state == CarryState::Carrying && gCarry.locoMode != 0);
            }
            gCarrySuspendedUid.store(0u, std::memory_order_release);
            gCarryCorpseCreature.store(nullptr, std::memory_order_release);
            gCarry = BodyCarry{};
        }

        static void AbortBodyCarryImmediate(void* player)
        {
            if (gCarry.state == CarryState::None) return;
            if (gCarry.corpseUid && !gCarry.corpseReleased) {
                if (void* corpse = FindSimObj(gCarry.corpseUid)) {
                    const float pYaw = player ? GetYaw(player) : gCarry.anchorYaw;
                    const float dropVel[3] = { -cosf(pYaw) * 0.4f, -sinf(pYaw) * 0.4f, -0.5f };
                    const float holdT = (gCarry.state == CarryState::Carrying) ? 0.f : gCarry.time;
                    ReleaseCarriedCorpseToRagdoll(corpse, dropVel, gCarry.vicClipIdx, holdT);
                }
            }
            ResetCarryState(false);
        }

        static bool StartBodyPickup(void* player, void* corpse, const float corpsePos[3], double now)
        {
            if (!player || !corpse || IsLivingCharacter(corpse)) return false;
            const int attIdx = FindClip("carry_pickup_att");
            const int vicIdx = FindClip("carry_pickup_vic");
            if (attIdx < 0 || vicIdx < 0) return false;

            float pPos[3]{};
            if (!GetPos(player, pPos)) return false;
            float gz = pPos[2];
            if (GroundZ(pPos, player, gz) && fabsf(gz - pPos[2]) < 0.45f) pPos[2] = gz;

            const float startPYaw = GetYaw(player);
            const float dx = corpsePos[0] - pPos[0], dy = corpsePos[1] - pPos[1];
            const float anchorYaw = (dx * dx + dy * dy > 0.01f) ? atan2f(dy, dx) : startPYaw;

            const uint32_t cUid = SimUidOf(corpse);
            if (!cUid) return false;

            // Suspend dynamic Havok ragdoll immediately so carry_pickup_vic owns 100% of the corpse pose!
            gCarrySuspendedUid.store(cUid, std::memory_order_release);
            gCarryCorpseCreature.store(CreatureOf(corpse), std::memory_order_release);
            if (uint8_t* rc = RagdollCompOf(corpse)) {
                DeactivateRagdollComponentSafe(rc, corpse);
            }

            gCarry = BodyCarry{};
            gCarry.state           = CarryState::PickingUp;
            gCarry.corpseUid       = cUid;
            gCarry.corpseCreature  = CreatureOf(corpse);
            gCarry.attClipIdx      = attIdx;
            gCarry.vicClipIdx      = vicIdx;
            gCarry.prevClipIdx     = -1;
            gCarry.prevVicClipIdx  = -1;
            gCarry.crossfadeDur    = 0.f;
            gCarry.crossfadeTime   = 0.f;
            gCarry.time            = 0.f;
            gCarry.duration        = gClips[attIdx].duration; // 4.333s
            gCarry.lowerBodyWeight = 1.f;
            memcpy(gCarry.anchorPos, pPos, sizeof(pPos));
            gCarry.anchorYaw       = anchorYaw;
            gCarry.startPlayerYaw  = startPYaw;
            gCarry.startCorpsePos[0] = corpsePos[0];
            gCarry.startCorpsePos[1] = corpsePos[1];
            gCarry.startCorpsePos[2] = pPos[2];
            gCarry.startCorpseYaw  = GetYaw(corpse);
            gCarry.haveStartCorpse = true;
            gLastCarryActionAt     = now;
            ClearBufferedAction();

            if (gCfg.debugLog) {
                Log("expanded_movesets: started carry_pickup on corpse uid=%08X", cUid);
            }
            return true;
        }

        static void TransitionToBodyCarrying(void* player, void* corpse)
        {
            const int idleIdx = FindClip("carry_idle_att");
            const int holdVic = FindClip("carry_hold_vic");
            if (idleIdx < 0 || holdVic < 0 || !player || !corpse) {
                AbortBodyCarryImmediate(player);
                return;
            }
            gCarry.prevClipIdx     = gCarry.attClipIdx;
            gCarry.prevClipTime    = gCarry.time;
            gCarry.prevVicClipIdx  = gCarry.vicClipIdx;
            gCarry.prevVicClipTime = gCarry.time;
            gCarry.crossfadeDur    = 0.18f;
            gCarry.crossfadeTime   = 0.f;
            gCarry.state           = CarryState::Carrying;
            gCarry.attClipIdx      = idleIdx;
            gCarry.vicClipIdx      = holdVic;
            gCarry.time            = 0.f;
            gCarry.duration        = gClips[idleIdx].duration;
            gCarry.locoMode        = 0;
            gCarry.lowerBodyWeight = 1.f;
            gCarry.corpseCreature  = CreatureOf(corpse);
            gCarryCorpseCreature.store(gCarry.corpseCreature, std::memory_order_release);
        }

        static void StartBodyReleaseMove(void* player, void* corpse, CarryState nextState,
            const char* attName, const char* vicName, double now)
        {
            const int attIdx = FindClip(attName);
            const int vicIdx = FindClip(vicName);
            if (attIdx < 0 || vicIdx < 0 || !player || !corpse) {
                AbortBodyCarryImmediate(player);
                return;
            }
            float pPos[3]{};
            if (!GetPos(player, pPos)) {
                AbortBodyCarryImmediate(player);
                return;
            }
            float gz = pPos[2];
            if (GroundZ(pPos, player, gz) && fabsf(gz - pPos[2]) < 0.45f) pPos[2] = gz;
            const float pYaw = GetYaw(player);

            const float curAttT = (gCarry.duration > 1e-4f) ? fmodf(gCarry.time, gCarry.duration) : 0.f;
            gCarry.prevClipIdx     = gCarry.attClipIdx;
            gCarry.prevClipTime    = curAttT;
            gCarry.prevVicClipIdx  = gCarry.vicClipIdx;
            gCarry.prevVicClipTime = 0.f;
            gCarry.crossfadeDur    = 0.14f;
            gCarry.crossfadeTime   = 0.f;
            gCarry.state           = nextState;
            gCarry.attClipIdx      = attIdx;
            gCarry.vicClipIdx      = vicIdx;
            gCarry.time            = 0.f;
            gCarry.duration        = gClips[attIdx].duration;
            gCarry.lowerBodyWeight = 1.f;
            memcpy(gCarry.anchorPos, pPos, sizeof(pPos));
            gCarry.anchorYaw       = pYaw;
            gCarry.startPlayerYaw  = pYaw;
            gCarry.haveStartCorpse = false;
            gCarry.sfx1Fired       = false;
            gCarry.sfx2Fired       = false;
            gCarry.corpseReleased  = false;
            gLastCarryActionAt     = now;
            ClearBufferedAction();

            if (gCfg.debugLog) {
                Log("expanded_movesets: body carry action %s on uid=%08X", attName, gCarry.corpseUid);
            }
        }

        static void UpdateBodyCarry(void* player, const float pPos[3], float playerSpeed,
            float dt, double now, bool playerBlocked)
        {
            const bool focused = GameHasFocus();
            const bool wndGPressed = gRawIn.gPressed.exchange(false, std::memory_order_acq_rel);
            const bool kbmGDown = focused && ((GetAsyncKeyState('G') & 0x8000) != 0);
            const bool gJustPressed = focused && ((kbmGDown && !gPrevGDown) || (wndGPressed && !gPrevGDown));
            gPrevGDown = kbmGDown;

            const bool kbmEDown = focused && ((GetAsyncKeyState('E') & 0x8000) != 0);
            bool padXDown = false, padBDown = false, padYDown = false;
            if (focused) {
                if (auto fn = XInputFn()) {
                    for (DWORD i = 0; i < 4; ++i) {
                        XINPUT_STATE st{};
                        if (fn(i, &st) == ERROR_SUCCESS) {
                            padXDown = (st.Gamepad.wButtons & XINPUT_GAMEPAD_X) != 0;
                            padBDown = (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) != 0;
                            padYDown = (st.Gamepad.wButtons & XINPUT_GAMEPAD_Y) != 0;
                            break;
                        }
                    }
                }
            }
            const bool padXJust = padXDown && !gPrevCarryPadX;
            const bool padBJust = padBDown && !gPrevCarryPadB;
            const bool padYJust = padYDown && !gPrevCarryPadY;
            gPrevCarryPadX = padXDown;
            gPrevCarryPadB = padBDown;
            gPrevCarryPadY = padYDown;

            if (!gCfg.enabled || !gCfg.bodyCarry || playerBlocked || !player || InVehicle(player)) {
                AbortBodyCarryImmediate(player);
                gNearCarryCorpseUid = 0;
                gCarryHoldESince = 0.0;
                gCarryHoldPadSince = 0.0;
                gNearCarryCorpse.store(false, std::memory_order_release);
                gPlayerCarrying.store(false, std::memory_order_release);
                return;
            }

            // ---- A. Idle: Scan for eligible nearby corpse and handle Pick Up trigger ----
            if (gCarry.state == CarryState::None) {
                // Always scan & show the dedicated [G] Pick Up Body prompt near dead ragdolls
                // (never hide [G] just because a parked car or sidewalk POI is within 3m!).
                // Only gate the optional Hold [E] shortcut on !car/!POI/!pickup so E never clashes.
                const bool canScanCorpse = (gMove.state == CombatState::Idle) && !IsJasonNpcInteractActive();
                const bool canHoldE = !gHasPickupTarget.load(std::memory_order_acquire) &&
                                      !gNearVehicleEnter.load(std::memory_order_acquire) &&
                                      !gHasWorldInteractTarget.load(std::memory_order_acquire);
                if (canScanCorpse && FindNearestCarryCorpse(player, pPos, now, gNearCarryCorpseUid, gNearCarryCorpsePos)) {
                    gNearCarryCorpse.store(true, std::memory_order_release);

                    if (kbmEDown && canHoldE) {
                        if (gCarryHoldESince <= 0.0) gCarryHoldESince = now;
                    } else {
                        gCarryHoldESince = 0.0;
                    }
                    if ((padXDown || padBDown) && canHoldE) {
                        if (gCarryHoldPadSince <= 0.0) gCarryHoldPadSince = now;
                    } else {
                        gCarryHoldPadSince = 0.0;
                    }

                    const bool holdETrigger   = (gCarryHoldESince > 0.0) && ((now - gCarryHoldESince) >= 0.35);
                    const bool holdPadTrigger = (gCarryHoldPadSince > 0.0) && ((now - gCarryHoldPadSince) >= 0.35);
                    if ((gJustPressed || holdETrigger || holdPadTrigger) && (now - gLastCarryActionAt) > 0.30) {
                        gCarryHoldESince = 0.0;
                        gCarryHoldPadSince = 0.0;
                        if (void* corpse = FindSimObj(gNearCarryCorpseUid)) {
                            StartBodyPickup(player, corpse, gNearCarryCorpsePos, now);
                        }
                    }
                } else {
                    gNearCarryCorpseUid = 0;
                    gCarryHoldESince = 0.0;
                    gCarryHoldPadSince = 0.0;
                    gNearCarryCorpse.store(false, std::memory_order_release);
                }
                gPlayerCarrying.store(gCarry.state != CarryState::None, std::memory_order_release);
                return;
            }

            // ---- B. Active Carry State Machine ----
            gNearCarryCorpseUid = 0;
            gNearCarryCorpse.store(false, std::memory_order_release);
            gCarryHoldESince = 0.0;
            gCarryHoldPadSince = 0.0;

            void* corpse = gCarry.corpseUid ? FindSimObj(gCarry.corpseUid) : nullptr;
            if (!gCarry.corpseReleased && (!corpse || !IsCharacterSimObject(corpse))) {
                ResetCarryState(true);
                gPlayerCarrying.store(false, std::memory_order_release);
                return;
            }
            if (corpse && !gCarry.corpseReleased) {
                gCarry.corpseCreature = CreatureOf(corpse);
                gCarryCorpseCreature.store(gCarry.corpseCreature, std::memory_order_release);
            }

            auto syncCorpseToAnchor = [&](float anchorPos[3], float anchorYaw, float sampleT, float startBlend) {
                if (!corpse || gCarry.corpseReleased || gCarry.vicClipIdx < 0) return;
                const auto tVic = SampleTraj(gClips[gCarry.vicClipIdx], sampleT);
                const float c = cosf(anchorYaw), s = sinf(anchorYaw);
                float vicWorld[3] = {
                    anchorPos[0] + tVic.pos[0] * c - tVic.pos[1] * s,
                    anchorPos[1] + tVic.pos[0] * s + tVic.pos[1] * c,
                    anchorPos[2] + tVic.pos[2]
                };
                float vicYaw = WrapAngle(anchorYaw + tVic.yaw);
                if (gCarry.haveStartCorpse && startBlend < 0.999f) {
                    for (int k = 0; k < 3; ++k) {
                        vicWorld[k] = gCarry.startCorpsePos[k] + (vicWorld[k] - gCarry.startCorpsePos[k]) * startBlend;
                    }
                    vicYaw = LerpAngle(gCarry.startCorpseYaw, vicYaw, startBlend);
                }
                SetWorldPosYaw(corpse, vicWorld, vicYaw);
            };

            if (gCarry.state == CarryState::PickingUp) {
                gCarry.time += dt;
                gCarry.crossfadeTime += dt;
                const float pBlend = SmoothStep(gCarry.time / 0.16f);
                const float cBlend = SmoothStep(gCarry.time / 0.25f);
                const float pYaw = LerpAngle(gCarry.startPlayerYaw, gCarry.anchorYaw, pBlend);
                SetWorldPosYaw(player, gCarry.anchorPos, pYaw);
                syncCorpseToAnchor(gCarry.anchorPos, gCarry.anchorYaw, gCarry.time, cBlend);

                // Ramp secondary ragdoll limb drape smoothly over the final second as body lands on shoulder
                const float pickupRagTarget = Clampf((gCarry.time - 3.10f) / 1.00f, 0.f, 1.f);
                UpdateCarryRagdollSim(gCarry.anchorPos, gCarry.anchorYaw, 0.f, pickupRagTarget, dt);

                if (!gCarry.sfx1Fired && gCarry.time >= 0.45f) {
                    gCarry.sfx1Fired = true;
                    PlayCombatSfx(player, kSfxGrabLight);
                }
                if (!gCarry.sfx2Fired && gCarry.time >= 2.05f) {
                    gCarry.sfx2Fired = true;
                    PlayCombatSfx(player, kSfxGrabShove);
                }
                if (gCarry.time >= 4.20f || gCarry.time >= gCarry.duration) {
                    TransitionToBodyCarrying(player, corpse);
                }
            } else if (gCarry.state == CarryState::Carrying) {
                // Select carry locomotion clip smoothly by playerSpeed:
                //   < 0.35 m/s -> carry_idle_att (full-body lowerBodyWeight=1.0)
                //   0.35..3.4 m/s -> carry_walk_att (upper-body shoulder grip + native SD legs, lowerBodyWeight=0.0!)
                //   >= 3.4 m/s -> carry_sprint_att (upper-body sprint grip + native SD legs, lowerBodyWeight=0.0!)
                int wantMode = 0;
                const char* wantName = "carry_idle_att";
                float clipRate = 1.0f;
                if (playerSpeed >= 3.4f && FindClip("carry_sprint_att") >= 0) {
                    wantMode = 2;
                    wantName = "carry_sprint_att";
                    clipRate = Clampf(playerSpeed / 4.2f, 0.75f, 1.45f);
                } else if (playerSpeed >= 0.35f && FindClip("carry_walk_att") >= 0) {
                    wantMode = 1;
                    wantName = "carry_walk_att";
                    clipRate = Clampf(playerSpeed / 1.4f, 0.60f, 1.50f);
                }

                const int wantIdx = FindClip(wantName);
                if (wantIdx >= 0 && wantIdx != gCarry.attClipIdx) {
                    gCarry.prevClipIdx   = gCarry.attClipIdx;
                    gCarry.prevClipTime  = (gCarry.duration > 1e-4f) ? fmodf(gCarry.time, gCarry.duration) : 0.f;
                    gCarry.crossfadeDur  = 0.16f;
                    gCarry.crossfadeTime = 0.f;
                    gCarry.attClipIdx    = wantIdx;
                    gCarry.duration      = gClips[wantIdx].duration;
                    gCarry.time          = 0.f;
                    gCarry.locoMode      = wantMode;
                }

                const float wantLb = (wantMode == 0) ? 1.f : 0.f;
                const float lbStep = dt / 0.16f;
                if (gCarry.lowerBodyWeight < wantLb)      gCarry.lowerBodyWeight = (std::min)(wantLb, gCarry.lowerBodyWeight + lbStep);
                else if (gCarry.lowerBodyWeight > wantLb) gCarry.lowerBodyWeight = (std::max)(wantLb, gCarry.lowerBodyWeight - lbStep);

                gCarry.time += dt * clipRate;
                gCarry.crossfadeTime += dt;

                // Anchor corpse directly to Jason's LIVE moving left shoulder bone (step bounce + lean + sway!)
                // instead of hovering rigidly at flat root height, and step limp ragdoll limb pendulums!
                const float curYaw = GetYaw(player);
                float shoulderDelta[3]{};
                SamplePlayerCarryShoulder(player, pPos, curYaw, dt, shoulderDelta);
                float curPos[3] = {
                    pPos[0] + shoulderDelta[0],
                    pPos[1] + shoulderDelta[1],
                    pPos[2] + shoulderDelta[2]
                };
                syncCorpseToAnchor(curPos, curYaw, 0.f, 1.f);
                UpdateCarryRagdollSim(curPos, curYaw, playerSpeed, 1.0f, dt);

                // Handle Drop ([G] / Pad Y), Put Down ([E] / Pad B), Throw ([LMB] / Pad X)
                const bool eJust   = gIn.carryPutDownEdge;
                const bool lmbJust = gIn.carryThrowEdge;

                if ((now - gLastCarryActionAt) > 0.25) {
                    if (gJustPressed || padYJust) {
                        StartBodyReleaseMove(player, corpse, CarryState::Dropping, "carry_drop_att", "carry_drop_vic", now);
                    } else if (eJust || padBJust) {
                        StartBodyReleaseMove(player, corpse, CarryState::PuttingDown, "carry_putdown_att", "carry_putdown_vic", now);
                    } else if (lmbJust || padXJust) {
                        StartBodyReleaseMove(player, corpse, CarryState::Throwing, "carry_throw_att", "carry_throw_vic", now);
                    }
                }
            } else {
                // Mid-air ragdoll handoff (ZERO ground penetration bounce!):
                //   Dropping    -> release_sec = 0.400s (mid-air off shoulder), thud @ 0.78s
                //   PuttingDown -> release_sec = 0.540s (lowered cleanly above floor), thud @ 0.82s
                //   Throwing    -> release_sec = 1.600s (mid-air off hands), thud @ 2.05s
                gCarry.time += dt;
                gCarry.crossfadeTime += dt;

                const float c = cosf(gCarry.anchorYaw), s = sinf(gCarry.anchorYaw);
                float attWorld[3] = { gCarry.anchorPos[0], gCarry.anchorPos[1], gCarry.anchorPos[2] };
                if (gCarry.attClipIdx >= 0) {
                    const auto tAtt = SampleTraj(gClips[gCarry.attClipIdx], gCarry.time);
                    attWorld[0] = gCarry.anchorPos[0] + tAtt.pos[0] * c - tAtt.pos[1] * s;
                    attWorld[1] = gCarry.anchorPos[1] + tAtt.pos[0] * s + tAtt.pos[1] * c;
                    attWorld[2] = gCarry.anchorPos[2] + tAtt.pos[2];
                    SetWorldPosYaw(player, attWorld, WrapAngle(gCarry.anchorYaw + tAtt.yaw));
                }
                if (!gCarry.corpseReleased) {
                    syncCorpseToAnchor(gCarry.anchorPos, gCarry.anchorYaw, gCarry.time, 1.f);
                    const float whipKick = (gCarry.state == CarryState::Throwing && gCarry.time >= 1.25f) ? 4.5f : -1.5f;
                    UpdateCarryRagdollSim(attWorld, gCarry.anchorYaw, 0.f, 0.85f, dt, whipKick, 0.f);
                }

                if (gCarry.state == CarryState::Throwing) {
                    if (!gCarry.sfx1Fired && gCarry.time >= 1.35f) {
                        gCarry.sfx1Fired = true;
                        PlayCombatSfx(player, kSfxGrabShove);
                    }
                    // Exact manifest release_sec = 1.600s -> launch corpse mid-air into Havok ragdoll!
                    if (!gCarry.corpseReleased && gCarry.time >= 1.600f) {
                        gCarry.corpseReleased = true;
                        const float throwVel[3] = { c * 4.3f, s * 4.3f, 0.85f };
                        ReleaseCarriedCorpseToRagdoll(corpse, throwVel, gCarry.vicClipIdx, gCarry.time, true);
                        PlayCombatSfx(player, kSfxWhooshPunchHeavy);
                        TriggerHitstopAndCamera(0.f, -0.025f, now);
                    }
                    if (!gCarry.sfx2Fired && gCarry.time >= 2.05f) {
                        gCarry.sfx2Fired = true;
                        PlayCombatSfx(corpse ? corpse : player, kSfxBodyThud);
                    }
                    if ((gCarry.time >= 2.75f && gIn.moveHeld) || gCarry.time >= gCarry.duration) {
                        ResetCarryState(true);
                    }
                } else {
                    const bool isDrop = (gCarry.state == CarryState::Dropping);
                    const float releaseAt = isDrop ? 0.400f : 0.540f;
                    const float thudAt    = isDrop ? 0.780f : 0.820f;
                    if (!gCarry.corpseReleased && gCarry.time >= releaseAt) {
                        gCarry.corpseReleased = true;
                        const float releaseVel[3] = {
                            isDrop ? (-c * 0.50f) : (c * 0.30f),
                            isDrop ? (-s * 0.50f) : (s * 0.30f),
                            isDrop ? -0.35f : -0.30f
                        };
                        ReleaseCarriedCorpseToRagdoll(corpse, releaseVel, gCarry.vicClipIdx, gCarry.time, true);
                        PlayCombatSfx(player, kSfxGrabLight);
                    }
                    if (!gCarry.sfx2Fired && gCarry.time >= thudAt) {
                        gCarry.sfx2Fired = true;
                        PlayCombatSfx(corpse ? corpse : player, kSfxBodyThud);
                        if (isDrop && corpse) {
                            const float dir[3] = { -c, -s, 0.2f };
                            SpawnImpactFx(corpse, dir, MoveKind::Throw, false, false);
                        }
                    }
                    const float cancelAt = isDrop ? 1.75f : 2.25f;
                    if ((gCarry.time >= cancelAt && gIn.moveHeld) || gCarry.time >= gCarry.duration) {
                        ResetCarryState(true);
                    }
                }
            }

            gPlayerCarrying.store(gCarry.state != CarryState::None, std::memory_order_release);
        }

        // =========================================================================
        // FEATURE 2: OPG NPC Fighting Styles & AI Combat Movesets (up to 6 NPCs)
        // =========================================================================
        static void EnterNpcStance(NpcCombatSlot& s, double now, bool fromAction)
        {
            const char* idleName = (s.style == NpcStyle::Striker) ? "fight_idle" : "npc_brawler_idle";
            int idleIdx = FindClip(idleName);
            if (idleIdx < 0) idleIdx = FindClip("fight_idle");
            if (idleIdx < 0) { ClearNpcSlot(s); return; }

            if (fromAction && s.clipIdx >= 0) {
                s.prevClipIdx  = s.clipIdx;
                s.prevClipTime = Clampf(s.time, 0.f, s.duration);
                s.crossfadeDur = 0.16f;
                s.crossfadeTime = 0.f;
            } else {
                s.prevClipIdx  = -1;
                s.crossfadeDur = 0.f;
                s.crossfadeTime = 0.f;
            }
            s.state       = NpcCombatState::Stance;
            s.clipIdx     = idleIdx;
            s.time        = fmodf(static_cast<float>(s.uid % 37u) * 0.13f, (std::max)(0.1f, gClips[idleIdx].duration));
            s.duration    = gClips[idleIdx].duration;
            s.attackIdx   = -1;
            s.whooshFired = false;
            s.impactFired = false;
            s.chainRolled = false;
            s.havePrevTraj = false;
            s.rootVel[0]  = s.rootVel[1] = 0.f;
            if (fromAction) {
                // Fair, cinematic attack cadence: 1.3..2.6 s per-NPC cooldown
                const uint32_t h = (s.uid * 1103515245u + static_cast<uint32_t>(now * 100.0)) & 0xFFFFu;
                const double cd = 1.3 + (static_cast<double>(h % 130u) * 0.01);
                s.nextAttackAt = now + cd;
            }
        }

        static bool StartNpcAttack(NpcCombatSlot& s, int forcedAtkIdx, double now)
        {
            int count = 0;
            const NpcAttackDef* tbl = GetStyleAttackTable(s.style, count);
            if (!tbl || count <= 0) return false;

            int pick = forcedAtkIdx;
            if (pick < 0 || pick >= count) {
                const uint32_t h = (s.uid * 2654435761u ^ static_cast<uint32_t>(now * 53.0));
                pick = static_cast<int>(h % static_cast<uint32_t>(count));
                // Avoid starting Striker on combo2/combo3 directly; pick combo1 instead
                if (s.style == NpcStyle::Striker && (pick == 1 || pick == 2)) pick = 0;
                if (pick == s.lastAttackIdx && count > 1) {
                    pick = (pick + 1) % count;
                    if (s.style == NpcStyle::Striker && (pick == 1 || pick == 2)) pick = 3;
                }
            }

            const NpcAttackDef& def = tbl[pick];
            const int clipIdx = FindClip(def.clip);
            if (clipIdx < 0) return false;

            s.prevClipIdx   = s.clipIdx;
            s.prevClipTime  = (s.state == NpcCombatState::Stance && s.duration > 1e-4f)
                              ? fmodf(s.time, s.duration) : s.time;
            s.crossfadeDur  = (s.prevClipIdx >= 0) ? 0.12f : 0.f;
            s.crossfadeTime = 0.f;
            s.state         = NpcCombatState::Attack;
            s.clipIdx       = clipIdx;
            s.attackIdx     = pick;
            s.lastAttackIdx = pick;
            s.time          = 0.f;
            s.duration      = gClips[clipIdx].duration;
            s.impactSec     = (std::min)(def.impactSec, s.duration);
            s.cancelSec     = Clampf(def.cancelNorm, 0.55f, 0.95f) * s.duration;
            s.whooshFired   = false;
            s.impactFired   = false;
            s.chainRolled   = false;
            s.havePrevTraj  = false;
            s.rootVel[0]    = s.rootVel[1] = 0.f;
            return true;
        }

        static bool StartNpcTaunt(NpcCombatSlot& s, double now)
        {
            const char* name = "npc_taunt_aggro";
            const uint32_t h = (s.uid ^ static_cast<uint32_t>(now * 29.0)) % 3u;
            if (s.style == NpcStyle::Brute && FindClip("npc_brute_taunt") >= 0) {
                name = (h == 0u) ? "npc_taunt_aggro" : "npc_brute_taunt";
            } else if (h == 1u && FindClip("npc_stepback") >= 0) {
                name = "npc_stepback";
            }
            const int clipIdx = FindClip(name);
            if (clipIdx < 0) return false;

            s.prevClipIdx   = s.clipIdx;
            s.prevClipTime  = (s.duration > 1e-4f) ? fmodf(s.time, s.duration) : 0.f;
            s.crossfadeDur  = 0.14f;
            s.crossfadeTime = 0.f;
            s.state         = NpcCombatState::Taunt;
            s.clipIdx       = clipIdx;
            s.time          = 0.f;
            s.duration      = gClips[clipIdx].duration;
            s.cancelSec     = gClips[clipIdx].duration * 0.78f;
            s.nextTauntAt   = now + 5.5 + static_cast<double>((s.uid % 25u) * 0.1);
            s.rootVel[0]    = s.rootVel[1] = 0.f;
            return true;
        }

        static void UpdateNpcOpgCombat(void* player, const float pPos[3], float dt, double now)
        {
            if (!gCfg.enabled || !gCfg.npcOpgCombat || gClips.empty() || !player || IncheonSessionActive()) {
                ClearAllNpcSlots();
                return;
            }

            const uint32_t playerUid = SimUidOf(player);

            auto isEligibleFighter = [&](void* npc, uint32_t uid, void*& outOpp, uint32_t& outOppUid) -> bool {
                outOpp = nullptr;
                outOppUid = 0;
                if (!npc || npc == player || !uid) return false;
                if (!IsCharacterSimObject(npc) || !IsLivingCharacter(npc) || InVehicle(npc)) return false;
                if (HasEquippedWeapon(npc)) return false; // NEVER hijack gun-wielding shooters or weapon users!
                if (uid == gMove.victimUid || uid == gCarry.corpseUid) return false;
                if (IsUidInReactions(uid) || IsUidInPendingRagdolls(uid)) return false;

                float nPos[3]{};
                if (!GetPos(npc, nPos)) return false;
                if (fabsf(nPos[2] - pPos[2]) > 2.2f) return false;
                if (std::hypot(nPos[0] - pPos[0], nPos[1] - pPos[1]) > 12.0f) return false;
                if (IsActorDowned(npc, uid, nPos)) return false;

                void* atkTgt = TargetOf(npc, kTargetAttacking);
                if (atkTgt == player && IsLivingCharacter(player) && !InVehicle(player)) {
                    outOpp = player;
                    outOppUid = playerUid;
                    return true;
                }
                if (atkTgt && atkTgt != npc && IsCharacterSimObject(atkTgt) && IsLivingCharacter(atkTgt) && !InVehicle(atkTgt)) {
                    float oPos[3]{};
                    if (GetPos(atkTgt, oPos) && std::hypot(oPos[0] - pPos[0], oPos[1] - pPos[1]) <= 10.0f) {
                        outOpp = atkTgt;
                        outOppUid = SimUidOf(atkTgt);
                        return outOppUid != 0;
                    }
                }
                if (IsNpcRecentlyProvoked(uid, now) && TargetOf(npc, kTargetFocus) == player &&
                    IsLivingCharacter(player) && !InVehicle(player)) {
                    outOpp = player;
                    outOppUid = playerUid;
                    return true;
                }
                return false;
            };

            // 1. Prune invalid / dead / armed / paired / distant slots
            int activePlayerAttackers = 0;
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                auto& s = gNpcSlots[i];
                if (s.state == NpcCombatState::Inactive) continue;
                void* npc = FindSimObj(s.uid);
                void* opp = nullptr;
                uint32_t oppUid = 0;
                const bool stillEligible = isEligibleFighter(npc, s.uid, opp, oppUid);
                if (!stillEligible) {
                    // Allow brief grace window ONLY if already mid-stance/hostile, otherwise clear immediately
                    if (!npc || !IsLivingCharacter(npc) || HasEquippedWeapon(npc) || InVehicle(npc) ||
                        s.uid == gMove.victimUid || s.uid == gCarry.corpseUid ||
                        IsUidInReactions(s.uid) || IsUidInPendingRagdolls(s.uid) ||
                        (now - s.lastSeenHostileAt) > 1.2) {
                        ClearNpcSlot(s);
                        continue;
                    }
                    opp = FindSimObj(s.opponentUid);
                    if (!opp || !IsLivingCharacter(opp)) {
                        ClearNpcSlot(s);
                        continue;
                    }
                } else {
                    s.opponentUid = oppUid;
                    s.lastSeenHostileAt = now;
                }
                if (s.state == NpcCombatState::Attack && s.opponentUid == playerUid) {
                    ++activePlayerAttackers;
                }
            }

            // 2. Discover & fill open fighter slots from nearby hostile unarmed NPCs
            size_t openSlots = 0;
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                if (gNpcSlots[i].state == NpcCombatState::Inactive) ++openSlots;
            }
            if (openSlots > 0) {
                uint32_t uids[128]{};
                size_t count = 0;
                AcquireSRWLockShared(&gActorsLock);
                for (int i = 0; i < 128; ++i) {
                    if (gWorldActors[i].uid && (now - gWorldActors[i].seenAt) < 1.5) {
                        uids[count++] = gWorldActors[i].uid;
                    }
                }
                ReleaseSRWLockShared(&gActorsLock);

                for (size_t i = 0; i < count && openSlots > 0; ++i) {
                    const uint32_t uid = uids[i];
                    if (FindNpcSlot(uid) != nullptr) continue;
                    void* npc = FindSimObj(uid);
                    void* opp = nullptr;
                    uint32_t oppUid = 0;
                    if (!isEligibleFighter(npc, uid, opp, oppUid)) continue;

                    for (size_t j = 0; j < kMaxNpcFighters; ++j) {
                        if (gNpcSlots[j].state == NpcCombatState::Inactive) {
                            auto& s = gNpcSlots[j];
                            s = NpcCombatSlot{};
                            s.uid               = uid;
                            s.opponentUid       = oppUid;
                            s.creature          = CreatureOf(npc);
                            s.actionController  = ActionControllerOf(npc);
                            s.style             = StyleForNpcUid(uid);
                            s.lastSeenHostileAt = now;
                            s.nextAttackAt      = now + 0.65 + static_cast<double>((uid % 11u) * 0.09);
                            s.nextTauntAt       = now + 3.0 + static_cast<double>((uid % 15u) * 0.2);
                            EnterNpcStance(s, now, false);
                            --openSlots;
                            break;
                        }
                    }
                }
            }

            // 3. Advance per-NPC state machines
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                auto& s = gNpcSlots[i];
                if (s.state == NpcCombatState::Inactive) continue;
                void* npc = FindSimObj(s.uid);
                void* opp = FindSimObj(s.opponentUid);
                if (!npc || !opp || !IsLivingCharacter(npc) || !IsLivingCharacter(opp)) {
                    ClearNpcSlot(s);
                    continue;
                }
                s.creature = CreatureOf(npc);
                s.actionController = ActionControllerOf(npc);

                float nPos[3]{}, oPos[3]{};
                if (!GetPos(npc, nPos) || !GetPos(opp, oPos)) { ClearNpcSlot(s); continue; }
                if (s.havePrevPos && dt > 1e-4f) {
                    const float sp = std::hypot(nPos[0] - s.prevPos[0], nPos[1] - s.prevPos[1]) / dt;
                    if (sp < 14.f) s.speed += (sp - s.speed) * Clampf(dt * 10.f, 0.f, 1.f);
                } else {
                    s.speed = 0.f;
                }
                memcpy(s.prevPos, nPos, sizeof(nPos));
                s.havePrevPos = true;

                const float dx = oPos[0] - nPos[0], dy = oPos[1] - nPos[1];
                const float dist = std::hypot(dx, dy);
                const float yawToOpp = (dist > 0.05f) ? atan2f(dy, dx) : GetYaw(npc);

                s.crossfadeTime += dt;
                if (s.state == NpcCombatState::Stance) {
                    s.time += dt;
                    const bool inStanceBand = (dist <= 5.5f && fabsf(oPos[2] - nPos[2]) <= 1.8f);
                    const float wantW = inStanceBand ? 1.f : 0.f;
                    const float wStep = dt / 0.22f;
                    if (s.stanceWeight < wantW)      s.stanceWeight = (std::min)(wantW, s.stanceWeight + wStep);
                    else if (s.stanceWeight > wantW) s.stanceWeight = (std::max)(wantW, s.stanceWeight - wStep);

                    const float wantLb = (s.speed > 0.45f) ? 0.f : ((s.speed < 0.25f) ? 1.f : s.lowerBodyWeight);
                    const float lbStep = dt / 0.16f;
                    if (s.lowerBodyWeight < wantLb)      s.lowerBodyWeight = (std::min)(wantLb, s.lowerBodyWeight + lbStep);
                    else if (s.lowerBodyWeight > wantLb) s.lowerBodyWeight = (std::max)(wantLb, s.lowerBodyWeight - lbStep);

                    if (inStanceBand && s.speed < 0.35f) {
                        SmoothTurnActor(npc, yawToOpp, dt, 360.f);
                    }

                    // Attack decision (max 2 simultaneous attackers on player!)
                    const bool targetingPlayer = (opp == player);
                    const bool oppBusyPaired = (targetingPlayer && gMove.state == CombatState::Paired);
                    if (!oppBusyPaired && dist <= 2.35f && fabsf(oPos[2] - nPos[2]) <= 1.4f &&
                        now >= s.nextAttackAt && (!targetingPlayer || activePlayerAttackers < 2)) {
                        if (StartNpcAttack(s, -1, now)) {
                            if (targetingPlayer) ++activePlayerAttackers;
                            continue;
                        }
                    }

                    // Occasional cinematic taunt while circling outside attack reach
                    if (dist >= 2.8f && dist <= 4.5f && now >= s.nextTauntAt && s.speed < 1.2f) {
                        s.nextTauntAt = now + 3.5;
                        const uint32_t roll = (s.uid * 2654435761u ^ static_cast<uint32_t>(now * 19.0)) % 100u;
                        if (roll < 15u) {
                            StartNpcTaunt(s, now);
                        }
                    }
                } else if (s.state == NpcCombatState::Attack) {
                    s.time += dt;
                    SmoothTurnActor(npc, yawToOpp, dt, 480.f);

                    // Collision-safe forward lunge from clip trajectory
                    s.rootVel[0] = s.rootVel[1] = 0.f;
                    if (s.clipIdx >= 0 && dt > 1e-4f) {
                        const auto tr = SampleTraj(gClips[s.clipIdx], s.time);
                        float dxL = 0.f, dyL = 0.f;
                        if (s.havePrevTraj) {
                            dxL = tr.pos[0] - s.prevTrajPos[0];
                            dyL = tr.pos[1] - s.prevTrajPos[1];
                        }
                        s.prevTrajPos[0] = tr.pos[0];
                        s.prevTrajPos[1] = tr.pos[1];
                        s.havePrevTraj = true;

                        // Gentle step-in if target backed up slightly during windup
                        if (s.time < s.impactSec && dist > 1.35f && dist < 2.8f) {
                            dxL += (std::min)(1.8f, (dist - 1.2f) * 1.4f) * dt;
                        }
                        const float c = cosf(yawToOpp), sn = sinf(yawToOpp);
                        const float wx = dxL * c - dyL * sn;
                        const float wy = dxL * sn + dyL * c;
                        s.rootVel[0] = Clampf(wx / dt, -4.5f, 4.5f);
                        s.rootVel[1] = Clampf(wy / dt, -4.5f, 4.5f);
                    }

                    int tblCount = 0;
                    const NpcAttackDef* tbl = GetStyleAttackTable(s.style, tblCount);
                    if (!tbl || s.attackIdx < 0 || s.attackIdx >= tblCount) {
                        EnterNpcStance(s, now, true);
                        continue;
                    }
                    const NpcAttackDef& def = tbl[s.attackIdx];

                    // Whoosh SFX during windup
                    if (!s.whooshFired && def.whooshSfx && s.time >= (s.impactSec * 0.45f)) {
                        s.whooshFired = true;
                        PlayCombatSfx(npc, def.whooshSfx);
                    }

                    // Active Parry Window Intercept (player tapped RMB/C/Y during NPC windup!)
                    if (!s.impactFired && opp == player && gCfg.counterThrows &&
                        s.time >= 0.08f && s.time <= (s.impactSec + 0.08f) && dist <= 2.65f) {
                        const double parryUntil = gParryUntil.load(std::memory_order_acquire);
                        if (now <= parryUntil && (now - gLastCounterAt) > 0.35 &&
                            gMove.state == CombatState::Idle && gCarry.state == CarryState::None) {
                            gLastCounterAt = now;
                            gParryUntil.store(0.0, std::memory_order_release);
                            gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
                            ClearNpcSlot(s);
                            LaunchNextCounter(player, npc);
                            continue;
                        }
                    }

                    // Impact delivery at exact manifest impact_sec!
                    if (!s.impactFired && s.time >= s.impactSec) {
                        s.impactFired = true;
                        const float nYaw = GetYaw(npc);
                        const float ux = (dist > 0.05f) ? (dx / dist) : cosf(nYaw);
                        const float uy = (dist > 0.05f) ? (dy / dist) : sinf(nYaw);
                        const float dot = cosf(nYaw) * ux + sinf(nYaw) * uy;

                        if (dist <= 2.45f && fabsf(oPos[2] - nPos[2]) <= 1.5f && dot > 0.25f) {
                            const float hitDir[3] = { ux, uy, 0.20f };
                            if (opp == player) {
                                // Player invulnerable during paired moves / clinch slams
                                if (gMove.state != CombatState::Paired) {
                                    if (gCarry.state != CarryState::None) {
                                        AbortBodyCarryImmediate(player);
                                    }
                                    if (uint8_t* pHealth = HealthCompOf(player); pHealth && E.applyHealthDmg) {
                                        E.applyHealthDmg(pHealth, def.dmgPlayer, npc, nullptr, false);
                                    }
                                    PlayCombatSfx(player, def.impactSfx ? def.impactSfx : kSfxPunchHard);
                                    SpawnImpactFx(player, hitDir, def.isHeavy ? MoveKind::HeavyStrike : MoveKind::LightStrike,
                                                  def.isKick, def.isHeavy);
                                    gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
                                    // Subtle camera impact shake
                                    if (gCfg.cameraFx && E.camAddShake && E.director) {
                                        uint8_t* dir = E.director();
                                        uint8_t* bcam = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;
                                        if (bcam && Rd<uintptr_t>(bcam, 0) == Base() + kFollowCameraVtable) {
                                            E.camAddShake(bcam, def.isHeavy ? 0.22f : 0.13f);
                                        }
                                    }
                                    // Short hit flinch / stagger on player when Idle (or heavy stagger)
                                    if (gMove.state == CombatState::Idle && IsLivingCharacter(player)) {
                                        float hitPos[3] = { oPos[0], oPos[1], oPos[2] + 1.15f };
                                        TriggerNativeStaggerHitReaction(npc, player, def.isStagger ? 11 : 10, hitPos, hitDir);
                                    }
                                }
                            } else {
                                // NPC-vs-NPC brawl impact!
                                if (uint8_t* oHealth = HealthCompOf(opp); oHealth && E.applyHealthDmg) {
                                    E.applyHealthDmg(oHealth, def.dmgNpc, npc, nullptr, false);
                                }
                                const bool killed = !IsLivingCharacter(opp);
                                PlayCombatSfx(opp, def.impactSfx ? def.impactSfx : kSfxPunchBody);
                                SpawnImpactFx(opp, hitDir, def.isHeavy ? MoveKind::HeavyStrike : MoveKind::LightStrike,
                                              def.isKick, def.isHeavy || killed);
                                if (killed) {
                                    const float vel[3] = { ux * 2.2f, uy * 2.2f, 0.7f };
                                    LaunchVictimIntoNativeRagdoll(opp, vel);
                                } else {
                                    const uint32_t seed = s.uid ^ s.opponentUid ^ static_cast<uint32_t>(now * 37.0);
                                    const char* reactName = PickVariedNpcReactionClip(opp, hitDir, def.isStagger, false, seed);
                                    const float kDir[2] = { ux, uy };
                                    StartVictimReaction(opp, reactName, kDir, def.isStagger ? 2.6f : 1.4f, atan2f(-uy, -ux));
                                }
                            }
                        }
                    }

                    // Trained Striker combo chaining: combo1 -> combo2 -> combo3!
                    if (s.impactFired && !s.chainRolled && def.nextChainIdx >= 0 &&
                        s.time >= (s.impactSec + 0.22f) && dist <= 2.35f && IsLivingCharacter(opp)) {
                        s.chainRolled = true;
                        const uint32_t roll = (s.uid * 1103515245u + static_cast<uint32_t>(now * 71.0)) % 100u;
                        const uint32_t chance = (def.nextChainIdx == 1) ? 62u : 45u;
                        if (roll < chance && StartNpcAttack(s, def.nextChainIdx, now)) {
                            continue;
                        }
                    }

                    if (s.time >= s.cancelSec || s.time >= s.duration) {
                        EnterNpcStance(s, now, true);
                    }
                } else if (s.state == NpcCombatState::Block) {
                    s.time += dt;
                    SmoothTurnActor(npc, yawToOpp, dt, 420.f);
                    if (s.time >= s.duration || s.time >= s.cancelSec) {
                        EnterNpcStance(s, now, true);
                    }
                } else if (s.state == NpcCombatState::Taunt) {
                    s.time += dt;
                    SmoothTurnActor(npc, yawToOpp, dt, 300.f);
                    if (dist < 1.65f || s.time >= s.cancelSec || s.time >= s.duration) {
                        EnterNpcStance(s, now, false);
                    }
                }
            }

            // 4. Publish lock-free active OPG NPC UIDs for ActionRequestCondition::Match stock-melee suppression
            size_t pubIdx = 0;
            for (size_t i = 0; i < kMaxNpcFighters; ++i) {
                const auto& s = gNpcSlots[i];
                if (s.uid != 0 &&
                    (s.state == NpcCombatState::Attack || s.state == NpcCombatState::Block || s.state == NpcCombatState::Taunt)) {
                    gActiveOpgNpcUids[pubIdx++].store(s.uid, std::memory_order_release);
                }
            }
            while (pubIdx < kMaxNpcFighters) {
                gActiveOpgNpcUids[pubIdx++].store(0u, std::memory_order_release);
            }
        }

    void ExpandedMovesetsFrame()
    {
        if (!ResolveApi()) return;
        const double now = NowSec();
        const double gap = (gLastFrameSec > 0.0) ? (now - gLastFrameSec) : 0.016;
        const float dt = Clampf(static_cast<float>(gap), 0.001f, 0.08f);
        gLastFrameSec = now;
        gSimNow.store(now, std::memory_order_relaxed);

        void* player = LocalPlayer();
        if (player) {
            EnsureMenuRenderer(); // Ensure HookInputMessage (0xA3BB40) is installed immediately on frame 1
        }
        if (player != gPrevPlayer) {
            AbortBodyCarryImmediate(nullptr);
            EndMoveToIdle(false);
            gReactions.clear();
            gPendingRagdolls.clear();
            ClearAllNpcSlots();
            ClearAllControlSnapshots();
            gLockOnHeld.store(false, std::memory_order_release);
            gWantFacingOverride.store(false, std::memory_order_release);
            gLockedTargetUid = 0;
            gSyncedLockPlayer = nullptr;
            gSyncedLockUid = 0;
            gLockFovOffset = 0.f;
            gHasExpectedCamYaw = false;
            gFightIdleWeight = 0.f;
            gCombatActiveUntil = 0.0;
            gHitmarkerUntil = 0.0;
            gSmoothPlayerLookYaw = 0.f;
            gSmoothPlayerLookPitch = 0.f;
            gHavePrevPos = false;
            gPrevPlayer = player;
        }

        if (!gCfg.enabled || gClips.empty() || !player || IsModalUiScreenOpen()) {
            SyncNativeLockTarget(player, nullptr);
            UpdateCameraEffects(nullptr, nullptr, false, false, false, now, dt);
            gPlayerMovesetActive.store(false, std::memory_order_release);
            gNearGrappleTarget.store(false, std::memory_order_release);
            gNearGrappleNpc.store(false, std::memory_order_release);
            gHasPickupTarget.store(false, std::memory_order_release);
            gHasWorldInteractTarget.store(false, std::memory_order_release);
            gNearVehicleEnter.store(false, std::memory_order_release);
            gSharedLock = SharedLockState{};
            gNearCounterTarget.store(false, std::memory_order_release);
            gPlayerInMove.store(false, std::memory_order_release);
            gPlayerInClinch.store(false, std::memory_order_release);
            gPlayerCarrying.store(false, std::memory_order_release);
            gNearCarryCorpse.store(false, std::memory_order_release);
            gPlayerFullIntentionLock.store(false, std::memory_order_release);
            gCombatHudActive.store(false, std::memory_order_release);
            gLockOnHeld.store(false, std::memory_order_release);
            gWantFacingOverride.store(false, std::memory_order_release);
            gLockedTargetUid = 0;
            gPlayerActionCtrl.store(nullptr, std::memory_order_release);
            gPlayerCCIntent.store(nullptr, std::memory_order_release);
            gPlayerTreeIntent.store(nullptr, std::memory_order_release);
            gRawIn.lmbDown.store(false, std::memory_order_relaxed);
            gRawIn.rmbDown.store(false, std::memory_order_relaxed);
            gRawIn.rmbSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.fSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.qSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.vSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.rSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.cSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.eSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.gSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.spaceSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.shiftSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.xbtn1Swallowed.store(false, std::memory_order_relaxed);
            gIntentionIn.attackDown.store(false, std::memory_order_relaxed);
            gIn.prevRmbDown = false;
            gIn.prevCounterDown = false;
            gIn.prevStruggleDown = false;
            gIn.prevVDown = false;
            gIn.prevCDown = false;
            gIn.prevEDown = false;
            gFightIdleWeight = 0.f;
            gCombatActiveUntil = 0.0;
            gHitmarkerUntil = 0.0;
            if (gLastLoggedMovesetActive) {
                gLastLoggedMovesetActive = false;
                if (gCfg.debugLog) Log("expanded_movesets: moveset standby (disabled/menu/no-player)");
            }
            if (gMove.state != CombatState::Idle || gCarry.state != CarryState::None ||
                !gReactions.empty() || !gPendingRagdolls.empty() || gMove.fadeOutRemaining > 0.f) {
                AbortBodyCarryImmediate(player);
                EndMoveToIdle(false);
                gReactions.clear();
                gPendingRagdolls.clear();
                ClearAllNpcSlots();
                ClearAllControlSnapshots();
            } else {
                ClearAllNpcSlots();
            }
            PublishExpandedMovesetsUi(ExpandedMovesetsUiState{});
            return;
        }

        const bool alive = IsLivingCharacter(player);
        const bool inVeh = InVehicle(player);
        const bool equipped = HasEquippedWeapon(player);
        const bool playerBlocked = !alive || inVeh || equipped;
        const bool movesetActive = !playerBlocked;

        void* playerCtrl = movesetActive ? ActionControllerOf(player) : nullptr;
        uint8_t* playerCC = movesetActive ? CharControllerOf(player) : nullptr;
        gPlayerMovesetActive.store(movesetActive, std::memory_order_release);
        gPlayerActionCtrl.store(playerCtrl, std::memory_order_release);
        gPlayerCCIntent.store(playerCC ? (playerCC + 0x80) : nullptr, std::memory_order_release);
        gPlayerTreeIntent.store(playerCtrl ? (static_cast<uint8_t*>(playerCtrl) + 0x158) : nullptr, std::memory_order_release);
        if (movesetActive != gLastLoggedMovesetActive) {
            gLastLoggedMovesetActive = movesetActive;
            Log("expanded_movesets: moveset %s (alive=%d inVeh=%d equipped=%d)",
                movesetActive ? "ACTIVE" : "standby", alive ? 1 : 0, inVeh ? 1 : 0, equipped ? 1 : 0);
        }

        // Track horizontal speed for sprint detection
        float pPos[3]{};
        if (GetPos(player, pPos)) {
            if (gHavePrevPos && gap < 0.25) {
                const float vx = (pPos[0] - gPrevPos[0]) / dt;
                const float vy = (pPos[1] - gPrevPos[1]) / dt;
                if (std::hypot(vx, vy) < 16.f) {
                    const float a = Clampf(dt * 10.f, 0.f, 1.f);
                    gPlayerVel[0] += (vx - gPlayerVel[0]) * a;
                    gPlayerVel[1] += (vy - gPlayerVel[1]) * a;
                }
            } else {
                gPlayerVel[0] = gPlayerVel[1] = 0.f;
            }
            memcpy(gPrevPos, pPos, sizeof(gPrevPos));
            gHavePrevPos = true;
        }
        const float playerSpeed = std::hypot(gPlayerVel[0], gPlayerVel[1]);

        LockOnInfo lockInfo{};
        bool haveLock = false;

        if (playerBlocked) {
            gNearGrappleTarget.store(false, std::memory_order_release);
            gNearGrappleNpc.store(false, std::memory_order_release);
            gHasPickupTarget.store(false, std::memory_order_release);
            gHasWorldInteractTarget.store(false, std::memory_order_release);
            gNearVehicleEnter.store(false, std::memory_order_release);
            gNearCounterTarget.store(false, std::memory_order_release);
            gSmoothPlayerLookYaw = 0.f;
            gSmoothPlayerLookPitch = 0.f;
            gPlayerInClinch.store(false, std::memory_order_release);
            gLockOnHeld.store(false, std::memory_order_release);
            gWantFacingOverride.store(false, std::memory_order_release);
            gLockedTargetUid = 0;
            gRawIn.lmbDown.store(false, std::memory_order_relaxed);
            gRawIn.rmbDown.store(false, std::memory_order_relaxed);
            gRawIn.rmbSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.fSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.qSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.vSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.rSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.cSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.eSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.gSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.spaceSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.shiftSwallowed.store(false, std::memory_order_relaxed);
            gRawIn.xbtn1Swallowed.store(false, std::memory_order_relaxed);
            gIntentionIn.attackDown.store(false, std::memory_order_relaxed);
            gFightIdleWeight = 0.f;
            gCombatActiveUntil = 0.0;
            gHitmarkerUntil = 0.0;
            if (gMove.state != CombatState::Idle) {
                EndMoveToIdle(false);
            }
            gIn.prevAttackDown = false;
            gIn.heavyHoldFired = false;
            gIn.prevHeavyDown = false;
            gIn.prevThrowDown = false;
            gIn.prevGrappleDown = false;
            gIn.prevRmbDown = false;
            gIn.prevCounterDown = false;
            gIn.prevStruggleDown = false;
            gIn.prevVDown = false;
            gIn.prevCDown = false;
            gIn.prevEDown = false;
            ClearBufferedAction();
        } else {
            const double incomingHitAt = gIncomingHitAt.exchange(0.0, std::memory_order_acq_rel);
            if (incomingHitAt > 0.0) {
                gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
            }
            const float grappleRange = (gIn.sprintHeld || playerSpeed > 2.2f) ? 5.8f : 3.25f;
            UpdateNearbyTargetFlags(player, pPos, GetYaw(player), now, grappleRange, 3.2f);
            PollInputs(player, now, playerSpeed);
            haveLock = UpdateLockOnTarget(player, pPos, GetYaw(player), now, lockInfo);
        }

        // ---- Feature 1: Update OPG Dead-Body Pick Up / Carry / Put Down / Drop / Throw ----
        UpdateBodyCarry(player, pPos, playerSpeed, dt, now, playerBlocked);

        // ---- Handle pending counter queued by ExpandedMovesetsOnIncomingHit ----
        const uint32_t pendingCounter = gPendingCounterUid.exchange(0, std::memory_order_acq_rel);
        if (pendingCounter && !playerBlocked && gCfg.counterThrows && gCarry.state == CarryState::None) {
            void* attacker = (pendingCounter != 0xFFFFFFFFu) ? FindSimObj(pendingCounter) : nullptr;
            if (!attacker || !IsLivingCharacter(attacker)) {
                TargetInfo tgt{};
                float dummy[2]{};
                if (FindBestTarget(player, pPos, GetYaw(player), 2.8f, dummy, false, tgt)) {
                    attacker = tgt.actor;
                }
            }
            if (attacker && IsLivingCharacter(attacker)) {
                gLastCounterAt = now;
                gCombatActiveUntil = (std::max)(gCombatActiveUntil, now + 3.5);
                LaunchNextCounter(player, attacker);
            }
        }

        const bool inHitstop = (now < gHitstopUntil);
        const float animDt = inHitstop ? 0.f : dt;
        // Hitstop-safe input buffer: extend buffer deadline during freeze frames so combo taps never drop!
        if (inHitstop && gIn.buf.action != Action::None) {
            gIn.buf.expiresAt += static_cast<double>(dt);
        }

        // ---- Process pending dynamic Havok ragdoll impulses ----
        ProcessPendingRagdolls(now);

        // ---- Update standalone victim reactions (fallback path; knockdowns transition to native ragdoll!) ----
        for (size_t i = 0; i < gReactions.size();) {
            auto& r = gReactions[i];
            void* actor = FindSimObj(r.uid);
            if (!actor || !IsLivingCharacter(actor)) {
                gReactions.erase(gReactions.begin() + i);
                continue;
            }
            r.creature = CreatureOf(actor);
            r.actionController = ActionControllerOf(actor);
            r.time += animDt;
            if (!r.groundThudFired && r.groundThudSec > 0.f && r.time >= r.groundThudSec) {
                r.groundThudFired = true;
                PlayCombatSfx(actor, kSfxBodyThud);
            }
            if (r.knockDur > 0.f) r.knockDur = (std::max)(0.f, r.knockDur - dt);
            SmoothTurnActor(actor, r.facingYaw, dt, 420.f);
            if (r.time >= r.duration) {
                const bool wasKd = r.isKnockdown;
                const int kdClip = r.clipIdx;
                const float kdTime = r.duration;
                gReactions.erase(gReactions.begin() + i);
                if (wasKd) {
                    const float settleVel[3] = { 0.f, 0.f, -0.6f };
                    LaunchVictimIntoNativeRagdoll(actor, settleVel, kdClip, kdTime);
                }
            } else {
                ++i;
            }
        }

        // ---- Update smooth fade-out ghost when Idle (advance follow-through gently; accelerate when sprinting!) ----
        if (gMove.state == CombatState::Idle && gMove.fadeOutRemaining > 0.f) {
            const bool sprintFade = !gLockOnHeld.load(std::memory_order_acquire) &&
                                    (gIn.sprintHeld || playerSpeed > 3.4f);
            const float fadeStep = sprintFade ? (dt * 2.8f) : dt;
            gMove.fadeOutRemaining = (std::max)(0.f, gMove.fadeOutRemaining - fadeStep);
            if (gMove.fadeOutClipIdx >= 0 && gMove.fadeOutClipIdx < static_cast<int>(gClips.size())) {
                gMove.fadeOutClipTime = (std::min)(gClips[gMove.fadeOutClipIdx].duration,
                                                   gMove.fadeOutClipTime + dt * 0.40f);
            }
            if (gMove.fadeOutRemaining <= 0.f) {
                gMove.fadeOutClipIdx = -1;
                gMove.fadeOutUpperBody = false;
            }
        }

        // Advance outgoing crossfade clip time gently during active crossfade so transitions blend live motion
        if (gMove.state != CombatState::Idle && gMove.crossfadeTime < gMove.crossfadeDur) {
            if (gMove.prevClipIdx >= 0 && gMove.prevClipIdx < static_cast<int>(gClips.size())) {
                gMove.prevClipTime = (std::min)(gClips[gMove.prevClipIdx].duration,
                                                gMove.prevClipTime + dt * 0.35f);
            }
            if (gMove.prevVicClipIdx >= 0 && gMove.prevVicClipIdx < static_cast<int>(gClips.size())) {
                gMove.prevVicClipTime = (std::min)(gClips[gMove.prevVicClipIdx].duration,
                                                   gMove.prevVicClipTime + dt * 0.35f);
            }
        }

        // ---- Feature 2: Update OPG NPC Fighting Styles & AI Combat Movesets ----
        UpdateNpcOpgCombat(player, pPos, dt, now);

        // ---- Update Active Move State Machine ----
        void* pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;

        if (gMove.state == CombatState::Idle) {
            if (!playerBlocked && gCarry.state == CarryState::None) {
                TryDispatchBuffered(player, now, false, playerSpeed);
                pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
            }
        } else if (gMove.state == CombatState::RearHold) {
            if (!pairedVictim || !IsLivingCharacter(pairedVictim)) {
                EndMoveToIdle(true);
            } else {
                UpdateClinchStruggleState(pairedVictim, now, dt);
                ApplyClinchMovementAndSteering(player, pairedVictim, 0.95f, 0.95f, 75.f, dt);

                // Crossfade rear_grab_idle <-> rear_struggle smoothly during struggle surges
                {
                    const int idleAtt = FindClip("rear_grab_idle_att");
                    const int idleVic = FindClip("rear_grab_idle_vic");
                    const int strgAtt = FindClip("rear_struggle_att");
                    const int strgVic = FindClip("rear_struggle_vic");
                    if (now < gMove.struggleActiveUntil && strgAtt >= 0 && strgVic >= 0) {
                        SwitchClinchLoopClip(5, strgAtt, strgVic);
                    } else if (idleAtt >= 0 && idleVic >= 0) {
                        SwitchClinchLoopClip(0, idleAtt, idleVic);
                    }
                }

                if (gMove.attClipIdx >= 0 && gMove.vicClipIdx >= 0) {
                    const float c = cosf(gMove.anchorYaw), s = sinf(gMove.anchorYaw);
                    float sampleT = gMove.duration;
                    float startBlend = 1.f;
                    if (gMove.isLoopingHold) {
                        gMove.moveTime += dt;
                        gMove.crossfadeTime += dt;
                        sampleT = (gMove.duration > 1e-4f) ? fmodf(gMove.moveTime, gMove.duration) : 0.f;
                        startBlend = SmoothStep(gMove.clinchTimeHeld / 0.10f);
                    }
                    const auto tAtt = SampleTraj(gClips[gMove.attClipIdx], sampleT);
                    const auto tVic = SampleTraj(gClips[gMove.vicClipIdx], sampleT);
                    const float attWorld[3] = {
                        gMove.anchorPos[0] + tAtt.pos[0] * c - tAtt.pos[1] * s,
                        gMove.anchorPos[1] + tAtt.pos[0] * s + tAtt.pos[1] * c,
                        gMove.anchorPos[2] + tAtt.pos[2]
                    };
                    float vicWorld[3] = {
                        gMove.anchorPos[0] + tVic.pos[0] * c - tVic.pos[1] * s,
                        gMove.anchorPos[1] + tVic.pos[0] * s + tVic.pos[1] * c,
                        gMove.anchorPos[2] + tVic.pos[2]
                    };
                    float attYaw = WrapAngle(gMove.anchorYaw + tAtt.yaw);
                    float vicYaw = WrapAngle(gMove.anchorYaw + tVic.yaw);
                    if (gMove.isLoopingHold && startBlend < 0.999f) {
                        attYaw = LerpAngle(gMove.startPlayerYaw, attYaw, startBlend);
                        if (gMove.haveStartVictim) {
                            for (int k = 0; k < 3; ++k) {
                                vicWorld[k] = gMove.startVictimPos[k] + (vicWorld[k] - gMove.startVictimPos[k]) * startBlend;
                            }
                            vicYaw = LerpAngle(gMove.startVictimYaw, vicYaw, startBlend);
                        }
                    }
                    SetWorldPosYaw(player, attWorld, attYaw);
                    SetWorldPosYaw(pairedVictim, vicWorld, vicYaw);
                }

                if (!TryDispatchBuffered(player, now, true)) {
                    // Victim wins struggle (or 12s safety cap): rear back-elbow breakout!
                    if (gMove.clinchControl <= 0.f || gMove.clinchTimeHeld >= 12.0f) {
                        if (!StartMove(player, pairedVictim, MakeRearBreakout(), true)) {
                            PlayCombatSfx(pairedVictim, kSfxGrabShove);
                            EndMoveToIdle(true);
                        }
                    }
                }
                pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
            }
        } else if (gMove.state == CombatState::FrontClinch) {
            if (!pairedVictim || !IsLivingCharacter(pairedVictim)) {
                EndMoveToIdle(true);
            } else {
                UpdateClinchStruggleState(pairedVictim, now, dt);
                ApplyClinchMovementAndSteering(player, pairedVictim, 1.45f, 1.25f, 95.f, dt);

                // Select matching 4-way clinch locomotion or struggle clip with seamless 0.14s crossfade
                {
                    const int idleAtt = FindClip("front_clinch_idle_att");
                    const int idleVic = FindClip("front_clinch_idle_vic");
                    int wantMode = 0;
                    int wantAtt = idleAtt, wantVic = idleVic;

                    if (gIn.moveHeld) {
                        const float aFwdX = cosf(gMove.anchorYaw), aFwdY = sinf(gMove.anchorYaw);
                        const float aRightX = aFwdY, aRightY = -aFwdX;
                        const float cRelFwd   = gIn.moveWorldX * aFwdX   + gIn.moveWorldY * aFwdY;
                        const float cRelRight = gIn.moveWorldX * aRightX + gIn.moveWorldY * aRightY;
                        if (fabsf(cRelFwd) >= fabsf(cRelRight)) {
                            if (cRelFwd >= 0.f) {
                                const int a = FindClip("clinch_move_fwd_att"), v = FindClip("clinch_move_fwd_vic");
                                if (a >= 0 && v >= 0) { wantMode = 1; wantAtt = a; wantVic = v; }
                            } else {
                                const int a = FindClip("clinch_move_bwd_att"), v = FindClip("clinch_move_bwd_vic");
                                if (a >= 0 && v >= 0) { wantMode = 2; wantAtt = a; wantVic = v; }
                            }
                        } else {
                            if (cRelRight < 0.f) {
                                const int a = FindClip("clinch_move_left_att"), v = FindClip("clinch_move_left_vic");
                                if (a >= 0 && v >= 0) { wantMode = 3; wantAtt = a; wantVic = v; }
                            } else {
                                const int a = FindClip("clinch_move_right_att"), v = FindClip("clinch_move_right_vic");
                                if (a >= 0 && v >= 0) { wantMode = 4; wantAtt = a; wantVic = v; }
                            }
                        }
                    } else if (now < gMove.struggleActiveUntil) {
                        const int a = FindClip("clinch_struggle_att"), v = FindClip("clinch_struggle_vic");
                        if (a >= 0 && v >= 0) { wantMode = 5; wantAtt = a; wantVic = v; }
                    }

                    if (wantAtt >= 0 && wantVic >= 0) {
                        SwitchClinchLoopClip(wantMode, wantAtt, wantVic);
                    }
                }

                gMove.moveTime += dt;
                gMove.crossfadeTime += dt;
                const float blend = SmoothStep(gMove.clinchTimeHeld / 0.10f);
                const float c = cosf(gMove.anchorYaw), s = sinf(gMove.anchorYaw);

                if (gMove.isLoopingHold && gMove.attClipIdx >= 0 && gMove.vicClipIdx >= 0) {
                    // Authentic OPG front clinch idle / 4-way walk / struggle continuous loop
                    const float loopT = (gMove.duration > 1e-4f) ? fmodf(gMove.moveTime, gMove.duration) : 0.f;
                    const auto tAtt = SampleTraj(gClips[gMove.attClipIdx], loopT);
                    const auto tVic = SampleTraj(gClips[gMove.vicClipIdx], loopT);
                    const float attWorld[3] = {
                        gMove.anchorPos[0] + tAtt.pos[0] * c - tAtt.pos[1] * s,
                        gMove.anchorPos[1] + tAtt.pos[0] * s + tAtt.pos[1] * c,
                        gMove.anchorPos[2] + tAtt.pos[2]
                    };
                    float vicWorld[3] = {
                        gMove.anchorPos[0] + tVic.pos[0] * c - tVic.pos[1] * s,
                        gMove.anchorPos[1] + tVic.pos[0] * s + tVic.pos[1] * c,
                        gMove.anchorPos[2] + tVic.pos[2]
                    };
                    const float attYaw = (blend < 0.999f)
                        ? LerpAngle(gMove.startPlayerYaw, WrapAngle(gMove.anchorYaw + tAtt.yaw), blend)
                        : WrapAngle(gMove.anchorYaw + tAtt.yaw);
                    float vicYaw = WrapAngle(gMove.anchorYaw + tVic.yaw);
                    if (gMove.haveStartVictim && blend < 0.999f) {
                        for (int k = 0; k < 3; ++k) {
                            vicWorld[k] = gMove.startVictimPos[k] + (vicWorld[k] - gMove.startVictimPos[k]) * blend;
                        }
                        vicYaw = LerpAngle(gMove.startVictimYaw, vicYaw, blend);
                    }
                    SetWorldPosYaw(player, attWorld, attYaw);
                    SetWorldPosYaw(pairedVictim, vicWorld, vicYaw);
                } else {
                    // Graceful fallback if front_clinch_idle clips are missing: 0.75m, 180 deg lock
                    const float targetVic[3] = {
                        gMove.anchorPos[0] + 0.75f * c,
                        gMove.anchorPos[1] + 0.75f * s,
                        gMove.anchorPos[2]
                    };
                    float vicWorld[3] = { targetVic[0], targetVic[1], targetVic[2] };
                    float vicYaw = WrapAngle(gMove.anchorYaw + kPi);
                    if (gMove.haveStartVictim && blend < 0.999f) {
                        for (int k = 0; k < 3; ++k) {
                            vicWorld[k] = gMove.startVictimPos[k] + (targetVic[k] - gMove.startVictimPos[k]) * blend;
                        }
                        vicYaw = LerpAngle(gMove.startVictimYaw, vicYaw, blend);
                    }
                    const float attYaw = (blend < 0.999f) ? LerpAngle(gMove.startPlayerYaw, gMove.anchorYaw, blend) : gMove.anchorYaw;
                    SetWorldPosYaw(player, gMove.anchorPos, attYaw);
                    SetWorldPosYaw(pairedVictim, vicWorld, vicYaw);
                }

                if (!TryDispatchBuffered(player, now, true)) {
                    // Victim wins struggle (or 12s safety cap): snappy shove-apart breakout!
                    if (gMove.clinchControl <= 0.f || gMove.clinchTimeHeld >= 12.0f) {
                        if (!StartMove(player, pairedVictim, MakeClinchBreakout(), true)) {
                            PlayCombatSfx(pairedVictim, kSfxGrabShove);
                            EndMoveToIdle(true);
                        }
                    }
                }
                pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
            }
        } else if (gMove.state == CombatState::Paired) {
            const bool abortIfVictimDead = gMove.spec.isFrontEnter || gMove.spec.isRearEnter ||
                ((gMove.spec.returnsToFrontClinch || gMove.spec.returnsToRearHold) && gMove.spec.baseDamage == 0);
            if (!pairedVictim || (abortIfVictimDead && !IsLivingCharacter(pairedVictim))) {
                EndMoveToIdle(true);
            } else {
                const float speedMul = (gMove.spec.playSpeed > 0.1f) ? gMove.spec.playSpeed : 1.0f;
                gMove.moveTime += animDt * speedMul;
                gMove.crossfadeTime += dt;

                // Smooth 0.10s yaw & victim start blend prevents FollowCamera snaps or whiplashes
                const float startBlend = SmoothStep(gMove.moveTime / 0.10f);

                // Evaluate shared-origin _att and _vic trajectories
                const float c = cosf(gMove.anchorYaw), s = sinf(gMove.anchorYaw);
                if (gMove.attClipIdx >= 0) {
                    const auto tAtt = SampleTraj(gClips[gMove.attClipIdx], gMove.moveTime);
                    const float attWorld[3] = {
                        gMove.anchorPos[0] + tAtt.pos[0] * c - tAtt.pos[1] * s,
                        gMove.anchorPos[1] + tAtt.pos[0] * s + tAtt.pos[1] * c,
                        gMove.anchorPos[2] + tAtt.pos[2]
                    };
                    const float targetAttYaw = WrapAngle(gMove.anchorYaw + tAtt.yaw);
                    const float attYaw = LerpAngle(gMove.startPlayerYaw, targetAttYaw, startBlend);
                    SetWorldPosYaw(player, attWorld, attYaw);
                }
                if (gMove.vicClipIdx >= 0 && !gMove.victimReleasedToRagdoll) {
                    const auto tVic = SampleTraj(gClips[gMove.vicClipIdx], gMove.moveTime);
                    float vicWorld[3] = {
                        gMove.anchorPos[0] + tVic.pos[0] * c - tVic.pos[1] * s,
                        gMove.anchorPos[1] + tVic.pos[0] * s + tVic.pos[1] * c,
                        gMove.anchorPos[2] + tVic.pos[2]
                    };
                    float vicYaw = WrapAngle(gMove.anchorYaw + tVic.yaw);
                    if (gMove.haveStartVictim && startBlend < 0.999f) {
                        for (int k = 0; k < 3; ++k) {
                            vicWorld[k] = gMove.startVictimPos[k] + (vicWorld[k] - gMove.startVictimPos[k]) * startBlend;
                        }
                        vicYaw = LerpAngle(gMove.startVictimYaw, vicYaw, startBlend);
                    }
                    SetWorldPosYaw(pairedVictim, vicWorld, vicYaw);
                }

                // Stage 1: Whoosh / Grab / Lift SFX (+ cloth-grab dust VFX on clinch/rear-grab lock-in)
                if (!gMove.whooshFired && gMove.spec.whooshSfx && gMove.moveTime >= gMove.spec.whooshSec) {
                    gMove.whooshFired = true;
                    PlayCombatSfx(player, gMove.spec.whooshSfx);
                    if (gMove.spec.whooshSfx2) PlayCombatSfx(pairedVictim, gMove.spec.whooshSfx2);
                    if (gMove.spec.isFrontEnter || gMove.spec.isRearEnter) {
                        const float gDir[3] = { c, s, 0.15f };
                        SpawnImpactFx(pairedVictim, gDir, gMove.spec.kind, false, false);
                    } else if (gMove.spec.isBreakout && gMove.spec.secondarySfx == 0u) {
                        TriggerHitstopAndCamera(gMove.spec.hitstopSec, gMove.spec.fovPunch, now);
                    }
                }

                // Stage 2: Frame-accurate Primary Impact (Damage + Native VFX + SFX + Hitstop + FOV Punch)
                if (!gMove.impactFired && gMove.spec.baseDamage > 0 && gMove.moveTime >= gMove.impactSec) {
                    FireMoveImpact(player, pairedVictim, now);
                }

                // Stage 3: Secondary Ground-Fall / Mat Thud / Breakout Back-Elbow SFX
                if (!gMove.secondaryFired && gMove.spec.secondarySfx && gMove.spec.secondarySec > 0.f &&
                    gMove.moveTime >= gMove.spec.secondarySec) {
                    gMove.secondaryFired = true;
                    PlayCombatSfx(pairedVictim ? pairedVictim : player, gMove.spec.secondarySfx);
                    if (gMove.spec.isBreakout) {
                        TriggerHitstopAndCamera(gMove.spec.hitstopSec, gMove.spec.fovPunch, now);
                    }
                }

                // Seamless handoff to native Havok ragdoll + organic GetupFaceup/GetupFaceDown (ZERO upright snap!)
                if (gMove.impactFired && !gMove.victimReleasedToRagdoll) {
                    const bool victimDead = !IsLivingCharacter(pairedVictim);
                    const float releaseAt = (gMove.spec.ragdollReleaseSec > 0.f)
                                            ? gMove.spec.ragdollReleaseSec
                                            : (gMove.impactSec + 0.12f);
                    const bool deadRelease = victimDead && (gMove.moveTime >= gMove.impactSec + 0.06f);
                    const bool slamRelease = gMove.spec.endsWithRagdoll && (gMove.moveTime >= releaseAt);
                    if (deadRelease || slamRelease) {
                        gMove.victimReleasedToRagdoll = true;
                        float vel[3]{};
                        ComputePairedRagdollVelocity(gMove.spec, gMove.anchorYaw, vel);
                        LaunchVictimIntoNativeRagdoll(pairedVictim, vel, gMove.vicClipIdx, gMove.moveTime);
                    }
                }

                // Transitions: front_clinch_enter -> FrontClinch; rear_grab_enter -> RearHold;
                // clinch strikes & Front<->Rear spins -> return cleanly to FrontClinch / RearHold!
                if (gMove.spec.isFrontEnter) {
                    if (HasBufferedAction(now) && TryDispatchBuffered(player, now, true)) {
                        pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
                    } else if (gMove.moveTime >= gMove.cancelSec || gMove.moveTime >= gMove.duration) {
                        TransitionToFrontClinch(player, pairedVictim, now, false);
                    }
                } else if (gMove.spec.isRearEnter) {
                    if (gMove.moveTime >= gMove.cancelSec || gMove.moveTime >= gMove.duration) {
                        TransitionToRearHold(player, pairedVictim, now, false);
                    }
                } else if (gMove.spec.returnsToFrontClinch) {
                    if (gMove.spec.baseDamage > 0 && gMove.moveTime >= gMove.cancelSec &&
                        HasBufferedAction(now) && IsLivingCharacter(pairedVictim) &&
                        TryDispatchBuffered(player, now, true)) {
                        pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
                    } else if (gMove.moveTime >= gMove.duration) {
                        if (pairedVictim && IsLivingCharacter(pairedVictim)) {
                            TransitionToFrontClinch(player, pairedVictim, now, true);
                        } else {
                            EndMoveToIdle(true);
                        }
                    }
                } else if (gMove.spec.returnsToRearHold) {
                    if (gMove.spec.baseDamage > 0 && gMove.moveTime >= gMove.cancelSec &&
                        HasBufferedAction(now) && IsLivingCharacter(pairedVictim) &&
                        TryDispatchBuffered(player, now, true)) {
                        pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
                    } else if (gMove.moveTime >= gMove.duration) {
                        if (pairedVictim && IsLivingCharacter(pairedVictim)) {
                            TransitionToRearHold(player, pairedVictim, now, true);
                        } else {
                            EndMoveToIdle(true);
                        }
                    }
                } else if (gMove.moveTime >= gMove.cancelSec && HasBufferedAction(now)) {
                    if (TryDispatchBuffered(player, now, true)) {
                        pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
                    }
                } else if (gMove.moveTime >= gMove.moveCancelSec && gIn.moveHeld) {
                    EndMoveToIdle(true);
                } else if (gMove.moveTime >= gMove.duration) {
                    EndMoveToIdle(true);
                }
            }
        } else if (gMove.state == CombatState::Standalone) {
            const float speedMul = (gMove.spec.playSpeed > 0.1f) ? gMove.spec.playSpeed : 1.0f;
            gMove.moveTime += animDt * speedMul;
            gMove.crossfadeTime += dt;

            const bool freeMovePunch = IsMoveWhilePunchingActive() && gIn.moveHeld;

            // Compute collision-safe root motion velocity from clip trajectory + gentle homing toward target
            gMove.currentRootVel[0] = 0.f;
            gMove.currentRootVel[1] = 0.f;
            if (gMove.attClipIdx >= 0 && animDt > 1e-4f) {
                const auto tr = SampleTraj(gClips[gMove.attClipIdx], gMove.moveTime);
                float dxLocal = 0.f, dyLocal = 0.f;
                if (gMove.havePrevTraj) {
                    dxLocal = tr.pos[0] - gMove.prevTrajPos[0];
                    dyLocal = tr.pos[1] - gMove.prevTrajPos[1];
                }
                gMove.prevTrajPos[0] = tr.pos[0];
                gMove.prevTrajPos[1] = tr.pos[1];
                gMove.havePrevTraj = true;

                if (haveLock) {
                    gMove.lungeYaw = LerpAngle(gMove.lungeYaw, lockInfo.yawToLock, Clampf(dt * 14.f, 0.f, 1.f));
                }

                if (!freeMovePunch) {
                    // Subtle target homing during startup before impact when standing still / lunging
                    if (gMove.moveTime < gMove.impactSec && gMove.spec.lungeDist > 0.f) {
                        TargetInfo tgt{};
                        float pref[2] = { cosf(gMove.lungeYaw), sinf(gMove.lungeYaw) };
                        if (FindBestTarget(player, pPos, gMove.lungeYaw, gMove.spec.hitRange + 1.5f, pref, true, tgt)) {
                            gMove.lungeYaw = LerpAngle(gMove.lungeYaw, tgt.yawToTarget, Clampf(dt * 12.f, 0.f, 1.f));
                            if (tgt.dist2D > 1.05f) {
                                const float extraSpeed = (std::min)(4.2f, (tgt.dist2D - 0.9f) * 3.5f);
                                dxLocal += extraSpeed * animDt;
                            }
                        }
                    }

                    SmoothTurnActor(player, gMove.lungeYaw, dt, haveLock ? 720.f : 620.f);
                    const float c = cosf(gMove.lungeYaw), s = sinf(gMove.lungeYaw);
                    const float wx = dxLocal * c - dyLocal * s;
                    const float wy = dxLocal * s + dyLocal * c;
                    gMove.currentRootVel[0] = Clampf(wx / animDt, -11.f, 11.f);
                    gMove.currentRootVel[1] = Clampf(wy / animDt, -11.f, 11.f);
                } else if (haveLock) {
                    // Continuously face locked-on target even while strafing/walking and punching!
                    SmoothTurnActor(player, lockInfo.yawToLock, dt, 720.f);
                }
            }

            // Stage 1: Whoosh SFX (always plays on swing!)
            if (!gMove.whooshFired && gMove.spec.whooshSfx && gMove.moveTime >= gMove.spec.whooshSec) {
                gMove.whooshFired = true;
                PlayCombatSfx(player, gMove.spec.whooshSfx);
                if (gMove.spec.whooshSfx2) PlayCombatSfx(player, gMove.spec.whooshSfx2);
            }

            // Stage 2: Frame-accurate Primary Impact
            if (!gMove.impactFired && gMove.moveTime >= gMove.impactSec) {
                FireMoveImpact(player, nullptr, now);
            }

            // Stage 3: Secondary Self-Landing Thud (e.g. Wei hitting the pavement after running_dropkick)
            if (!gMove.secondaryFired && gMove.spec.secondaryOnSelf &&
                gMove.spec.secondarySfx && gMove.spec.secondarySec > 0.f &&
                gMove.moveTime >= gMove.spec.secondarySec) {
                gMove.secondaryFired = true;
                PlayCombatSfx(player, gMove.spec.secondarySfx);
            }

            if (gMove.moveTime >= gMove.cancelSec && HasBufferedAction(now)) {
                if (TryDispatchBuffered(player, now, true)) {
                    pairedVictim = (gMove.victimUid != 0) ? FindSimObj(gMove.victimUid) : nullptr;
                }
            } else if (gMove.moveTime >= gMove.moveCancelSec && gIn.moveHeld) {
                EndMoveToIdle(true);
            } else if (gMove.moveTime >= gMove.duration) {
                EndMoveToIdle(true);
            }
        }

        // ---- Refresh Lock-On & Auto-Rotate Wei toward Locked Enemy in Idle ----
        if (!playerBlocked && gLockOnHeld.load(std::memory_order_acquire) &&
            (gMove.state == CombatState::Idle || gMove.state == CombatState::Standalone)) {
            haveLock = UpdateLockOnTarget(player, pPos, GetYaw(player), now, lockInfo);
            if (haveLock && gMove.state == CombatState::Idle) {
                SmoothTurnActor(player, lockInfo.yawToLock, dt, 720.f);
            }
        } else {
            haveLock = false;
        }

        // Publish native facing override so CharacterPhysicsComponent & locomotion steer Wei toward the target
        // instead of fighting SmoothTurnActor!
        if (!playerBlocked && haveLock) {
            gWantFacingYaw.store(lockInfo.yawToLock, std::memory_order_relaxed);
            gWantFacingOverride.store(true, std::memory_order_release);
        } else if (!playerBlocked && gMove.state == CombatState::Standalone && !(IsMoveWhilePunchingActive() && gIn.moveHeld)) {
            gWantFacingYaw.store(gMove.lungeYaw, std::memory_order_relaxed);
            gWantFacingOverride.store(true, std::memory_order_release);
        } else {
            gWantFacingOverride.store(false, std::memory_order_release);
        }

        // ---- Smoothly ramp lower-body blend weight (0 = native walk/strafe legs, 1 = full OPG body) ----
        {
            static bool sMovingLowerBody = false;
            if (gIn.moveHeld || playerSpeed > 0.55f) sMovingLowerBody = true;
            else if (playerSpeed < 0.18f)            sMovingLowerBody = false;

            float wantLower = 1.f;
            if (gMove.state == CombatState::Paired ||
                gMove.state == CombatState::FrontClinch ||
                gMove.state == CombatState::RearHold) {
                wantLower = 1.f;
            } else if (IsMoveWhilePunchingActive()) {
                wantLower = gIn.moveHeld ? 0.f : 1.f;
            } else if (gMove.state == CombatState::Idle) {
                wantLower = sMovingLowerBody ? 0.f : 1.f;
            }
            const float step = dt / 0.16f;
            if (gPlayerLowerBodyWeight < wantLower)      gPlayerLowerBodyWeight = (std::min)(wantLower, gPlayerLowerBodyWeight + step);
            else if (gPlayerLowerBodyWeight > wantLower) gPlayerLowerBodyWeight = (std::max)(wantLower, gPlayerLowerBodyWeight - step);
        }

        // ---- Drop Fighting Stance Cleanly When Running / Sprinting (non-locked) ----
        const bool lockHeldNow = !playerBlocked && gLockOnHeld.load(std::memory_order_acquire);
        const bool runningFree = (gMove.state == CombatState::Idle) &&
                                 !lockHeldNow &&
                                 (gIn.sprintHeld || playerSpeed > 3.4f);
        if (runningFree) {
            // Expire combat stance timer immediately so Jason/Wei drops into Sleeping Dogs' native full-body run/sprint!
            gCombatActiveUntil = 0.0;
        }

        // ---- Sync Native Sleeping Dogs Targeting & Lock-On Camera Effects ----
        const bool inPairedOrClinch = (gMove.state == CombatState::Paired ||
                                       gMove.state == CombatState::FrontClinch ||
                                       gMove.state == CombatState::RearHold);
        void* activeFocusTarget = (!playerBlocked && haveLock && lockInfo.actor)
            ? lockInfo.actor
            : ((!playerBlocked && inPairedOrClinch && pairedVictim && IsLivingCharacter(pairedVictim))
                ? pairedVictim : nullptr);
        SyncNativeLockTarget(player, activeFocusTarget);
        UpdateCameraEffects(player, activeFocusTarget, lockHeldNow,
                            !playerBlocked && inPairedOrClinch, runningFree, now, dt);

        // ---- Update Authentic OPG Fight Idle Stance (`fight_idle`) ----
        const int fightIdleIdx = FindClip("fight_idle");
        const bool wantFightIdle = (gMove.state == CombatState::Idle) &&
                                   (gCarry.state == CarryState::None) &&
                                   movesetActive &&
                                   !runningFree &&
                                   (now < gCombatActiveUntil) &&
                                   (fightIdleIdx >= 0) &&
                                   (playerSpeed < 3.4f);
        if (wantFightIdle) {
            const float dur = gClips[fightIdleIdx].duration;
            if (dur > 1e-4f) gFightIdleTime = fmodf(gFightIdleTime + dt, dur);
            gFightIdleWeight = Clampf(gFightIdleWeight + dt / 0.16f, 0.f, 1.f);
        } else if (gMove.state == CombatState::Idle) {
            if (fightIdleIdx >= 0 && gFightIdleWeight > 0.005f) {
                const float dur = gClips[fightIdleIdx].duration;
                if (dur > 1e-4f) gFightIdleTime = fmodf(gFightIdleTime + dt, dur);
            }
            // Rapid ~0.15 s smooth blend-out when running/sprinting (zero pop!), gentle 0.45 s ease-out when walking/stopping
            const float decayStep = runningFree ? (dt * 6.5f) : (dt / 0.45f);
            gFightIdleWeight = Clampf(gFightIdleWeight - decayStep, 0.f, 1.f);
        } else if (movesetActive && (now < gCombatActiveUntil)) {
            // Keep fight_idle primed at 1.0 during active combat moves so returning to idle never flashes stock idle
            gFightIdleWeight = 1.f;
        } else {
            gFightIdleWeight = 0.f;
        }

        // ---- Publish Player Lock Flags & Live OPG Combat UI State ----
        const bool inCarryLocked = (gCarry.state != CarryState::None && gCarry.state != CarryState::Carrying);
        const bool inMove = (gMove.state != CombatState::Idle) || inCarryLocked;
        const bool inClinchNow = (gMove.state == CombatState::FrontClinch ||
                                  gMove.state == CombatState::RearHold ||
                                  (gMove.state == CombatState::Paired &&
                                   (gMove.spec.isFrontEnter || gMove.spec.isRearEnter ||
                                    gMove.spec.returnsToFrontClinch || gMove.spec.returnsToRearHold)));
        const bool fullLock = (gMove.state != CombatState::Idle && !IsMoveWhilePunchingActive()) || inCarryLocked;
        const bool busyInCombatNow = inMove || inClinchNow || (gCarry.state != CarryState::None) ||
                                     (haveLock && (lockInfo.isThreat || lockInfo.isDowned || (FindNpcSlot(lockInfo.uid) != nullptr)));
        gSharedLock.enabled      = gCfg.enabled && !gClips.empty() && movesetActive && !playerBlocked;
        gSharedLock.targetSimObj = (gSharedLock.enabled && haveLock && lockInfo.actor) ? lockInfo.actor : nullptr;
        gSharedLock.lockHeld     = gSharedLock.enabled && lockHeldNow;
        gSharedLock.busyInCombat = busyInCombatNow || playerBlocked;

        gPlayerInMove.store(inMove, std::memory_order_release);
        gPlayerInClinch.store(inClinchNow, std::memory_order_release);
        gPlayerFullIntentionLock.store(fullLock, std::memory_order_release);

        ExpandedMovesetsUiState ui{};
        ui.usingGamepad = gUsingGamepad.load(std::memory_order_relaxed);
        ui.combatBusy   = busyInCombatNow;
        if (now < gHitmarkerUntil) {
            const float dur = gHitmarkerHeavy ? 0.24f : 0.16f;
            ui.hitmarkerAlpha = Clampf(static_cast<float>((gHitmarkerUntil - now) / dur), 0.f, 1.f);
            ui.hitmarkerHeavy = gHitmarkerHeavy;
        }

        // Project 3D ground lock-on circle (`lock_ring`, R = 0.62m) under locked-on target
        if (gCfg.enabled && movesetActive && haveLock && lockInfo.actor) {
            float cx = 0.5f, cy = 0.5f, camR2[2]{}, camF2[2]{};
            const float gz = lockInfo.pos[2] + 0.04f;
            const float p0[3] = { lockInfo.pos[0], lockInfo.pos[1], gz };
            if (ProjectWorldToNormScreen(p0, cx, cy, camR2, camF2) &&
                cx >= -0.15f && cx <= 1.15f && cy >= -0.15f && cy <= 1.15f) {
                constexpr float kLockR = 0.62f;
                const float pR[3] = { lockInfo.pos[0] + kLockR * camR2[0], lockInfo.pos[1] + kLockR * camR2[1], gz };
                const float pL[3] = { lockInfo.pos[0] - kLockR * camR2[0], lockInfo.pos[1] - kLockR * camR2[1], gz };
                const float pF[3] = { lockInfo.pos[0] + kLockR * camF2[0], lockInfo.pos[1] + kLockR * camF2[1], gz };
                const float pB[3] = { lockInfo.pos[0] - kLockR * camF2[0], lockInfo.pos[1] - kLockR * camF2[1], gz };
                float rx = cx, ry = cy, lx = cx, ly = cy, fx = cx, fy = cy, bx = cx, by = cy;
                const bool okR = ProjectWorldToNormScreen(pR, rx, ry);
                const bool okL = ProjectWorldToNormScreen(pL, lx, ly);
                const bool okF = ProjectWorldToNormScreen(pF, fx, fy);
                const bool okB = ProjectWorldToNormScreen(pB, bx, by);
                float halfW = (okR && okL) ? (0.5f * fabsf(rx - lx))
                                           : (okR ? fabsf(rx - cx) : (okL ? fabsf(lx - cx) : 0.045f));
                float halfH = (okF && okB) ? (0.5f * fabsf(fy - by))
                                           : (okF ? fabsf(fy - cy) : (okB ? fabsf(by - cy) : halfW * 0.45f));
                halfW = Clampf(halfW, 0.018f, 0.22f);
                halfH = (std::max)(halfH, halfW * 0.38f);
                halfH = Clampf(halfH, 0.010f, 0.16f);

                ui.lockActive  = true;
                ui.lockScreenX = cx;
                ui.lockScreenY = cy;
                ui.lockHalfW   = halfW;
                ui.lockHalfH   = halfH;
                ui.lockThreat  = lockInfo.isThreat;
                ui.lockBehind  = lockInfo.isBehind;
            }
        }

        if (gCfg.enabled && gCfg.opgPrompts && movesetActive) {
            auto addPrompt = [](ExpandedMovesetsUiState& st, OpgIcon icon, const char* label, bool highlight = false) {
                if (st.promptCount >= 5) return;
                auto& e = st.prompts[st.promptCount++];
                e.icon = icon;
                strcpy_s(e.label, label);
                e.highlight = highlight;
            };

            const bool parryWindow = (now <= gParryUntil.load(std::memory_order_acquire));
            const bool isFrontClinchUi = (gMove.state == CombatState::FrontClinch) ||
                                         (gMove.state == CombatState::Paired &&
                                          (gMove.spec.isFrontEnter || gMove.spec.returnsToFrontClinch));
            const bool isRearHoldUi = (gMove.state == CombatState::RearHold) ||
                                      (gMove.state == CombatState::Paired &&
                                       (gMove.spec.isRearEnter || gMove.spec.returnsToRearHold));

            if (gCarry.state == CarryState::Carrying) {
                ui.visible = true;
                addPrompt(ui, OpgIcon::Attack,   "Throw Body");
                addPrompt(ui, OpgIcon::Interact, "Put Down");
                addPrompt(ui, ui.usingGamepad ? OpgIcon::Counter : OpgIcon::Carry, "Drop Body");
            } else if (gCarry.state != CarryState::None) {
                // Picking up / dropping / throwing transition — keep HUD clean
            } else if (isFrontClinchUi) {
                ui.visible = true;
                ui.clinchActive = true;
                ui.clinchProgress = Clampf(gMove.clinchControl, 0.f, 1.f);
                ui.clinchDanger = (gMove.clinchControl < 0.30f);
                ui.clinchIcon = OpgIcon::Sprint;
                strcpy_s(ui.clinchLabel, ui.clinchDanger ? "STRUGGLE!" : "FRONT CLINCH");
                const bool haveClinchStrikes = (FindClip("clinch_punch_att") >= 0 || FindClip("clinch_knee_att") >= 0);
                const char* atkLabel = haveClinchStrikes
                    ? ((gMove.clinchStrikesLanded % 2 == 0) ? "Clinch Punch" : "Clinch Knee")
                    : "Body Slam";
                const bool wantSpinLabel = (gIn.rawMoveY < -0.45f) &&
                                           (FindClip("clinch_to_rear_att") >= 0 && FindClip("clinch_to_rear_vic") >= 0);
                addPrompt(ui, OpgIcon::Attack,  atkLabel);
                addPrompt(ui, OpgIcon::Heavy,   "Slam / Buster");
                addPrompt(ui, OpgIcon::Grapple, "Rock Bottom");
                addPrompt(ui, OpgIcon::Throw,   "Hip Throw");
                addPrompt(ui, OpgIcon::Counter, wantSpinLabel ? "Spin to Rear" : "Powerbomb");
            } else if (isRearHoldUi) {
                ui.visible = true;
                ui.clinchActive = true;
                ui.clinchProgress = Clampf(gMove.clinchControl, 0.f, 1.f);
                ui.clinchDanger = (gMove.clinchControl < 0.30f);
                ui.clinchIcon = OpgIcon::Sprint;
                strcpy_s(ui.clinchLabel, ui.clinchDanger ? "STRUGGLE!" : "REAR GRAB");
                const bool haveRearPunch = (FindClip("rear_punch_att") >= 0);
                addPrompt(ui, OpgIcon::Attack,  haveRearPunch ? "Rear Punch" : "Suplex");
                addPrompt(ui, OpgIcon::Heavy,   "Suplex");
                addPrompt(ui, OpgIcon::Grapple, "Choke KO");
                addPrompt(ui, OpgIcon::Throw,   "Bearhug Slam");
                addPrompt(ui, OpgIcon::Counter, "Rear Throw");
            } else if (gLockOnHeld.load(std::memory_order_acquire) && haveLock) {
                ui.visible = true;
                const bool counterHi = lockInfo.isThreat || parryWindow;
                if (lockInfo.isDowned && lockInfo.dist2D <= 2.6f) {
                    addPrompt(ui, OpgIcon::Attack, "Ground Stomp");
                    addPrompt(ui, OpgIcon::Heavy,  "Diving Elbow");
                    if (counterHi) addPrompt(ui, OpgIcon::Counter, "Counter", true);
                } else {
                    addPrompt(ui, OpgIcon::Attack,  "Strike");
                    addPrompt(ui, OpgIcon::Heavy,   lockInfo.isBehind ? "Stealth KO" : "Heavy");
                    addPrompt(ui, OpgIcon::Grapple, lockInfo.isBehind ? "Rear Grab" : "Grapple");
                    addPrompt(ui, OpgIcon::Throw,   "Throw");
                    if (counterHi) {
                        addPrompt(ui, OpgIcon::Counter, "Counter", true);
                    }
                }
            } else {
                float camFwd[2]{}, camRight[2]{};
                float prefDir[2] = { cosf(GetYaw(player)), sinf(GetYaw(player)) };
                const bool hasPref = GetCameraForward2D(camFwd, camRight);
                if (hasPref) { prefDir[0] = camFwd[0]; prefDir[1] = camFwd[1]; }

                TargetInfo nearTgt{};
                const bool haveNear = FindBestTarget(player, pPos, GetYaw(player), 6.5f, prefDir, hasPref, nearTgt, 2.2f);
                const bool sprintingNow = (gIn.sprintHeld && (playerSpeed > 1.7f || gIn.moveHeld)) || (playerSpeed > 3.3f);

                if (haveNear) {
                    ui.visible = true;
                    const bool counterHi = nearTgt.isAttackingPlayer || parryWindow;
                    if (nearTgt.isDowned && nearTgt.dist2D <= 2.6f) {
                        addPrompt(ui, OpgIcon::Attack,  "Ground Stomp");
                        addPrompt(ui, OpgIcon::Heavy,   "Diving Elbow");
                        addPrompt(ui, OpgIcon::Counter, counterHi ? "Counter" : "Lock On", counterHi);
                    } else if (sprintingNow && gCfg.sprintMoves) {
                        addPrompt(ui, OpgIcon::Attack,  "Dropkick");
                        addPrompt(ui, OpgIcon::Grapple, "Spear Tackle");
                        addPrompt(ui, OpgIcon::Counter, counterHi ? "Counter" : "Lock On", counterHi);
                    } else {
                        addPrompt(ui, OpgIcon::Attack,  "Strike");
                        addPrompt(ui, OpgIcon::Heavy,   nearTgt.isBehindTarget ? "Stealth KO" : "Heavy");
                        addPrompt(ui, OpgIcon::Grapple, nearTgt.isBehindTarget ? "Rear Grab" : "Grapple");
                        addPrompt(ui, OpgIcon::Counter, counterHi ? "Counter" : "Lock On", counterHi);
                    }
                    if (gNearCarryCorpseUid != 0 && ui.promptCount < 5) {
                        addPrompt(ui, OpgIcon::Carry, ui.usingGamepad ? "Pick Up Body (Hold)" : "Pick Up Body");
                    }
                } else if (gNearCarryCorpseUid != 0) {
                    ui.visible = true;
                    addPrompt(ui, OpgIcon::Carry, ui.usingGamepad ? "Pick Up Body (Hold)" : "Pick Up Body");
                } else if (inMove || (now < gCombatActiveUntil)) {
                    ui.visible = true;
                    addPrompt(ui, OpgIcon::Attack,  "Strike");
                    addPrompt(ui, OpgIcon::Heavy,   "Heavy");
                    addPrompt(ui, OpgIcon::Grapple, "Grapple");
                    addPrompt(ui, OpgIcon::Counter, parryWindow ? "Counter" : "Lock On", parryWindow);
                } else if (ui.hitmarkerAlpha > 0.01f) {
                    ui.visible = true;
                }
            }
        }
        gCombatHudActive.store(ui.visible || inMove || (now < gCombatActiveUntil), std::memory_order_release);
        PublishExpandedMovesetsUi(ui);

        // Resolve player head-tracking target for natural OPG neck/head alignment
        void* lookTarget = nullptr;
        bool lookTargetDowned = false;
        if (!playerBlocked) {
            if (haveLock && lockInfo.actor && IsLivingCharacter(lockInfo.actor)) {
                lookTarget = lockInfo.actor;
                lookTargetDowned = lockInfo.isDowned;
            } else if (pairedVictim && IsLivingCharacter(pairedVictim) && !gMove.victimReleasedToRagdoll) {
                lookTarget = pairedVictim;
            } else if (gMove.state == CombatState::Idle && gFightIdleWeight > 0.01f) {
                const float pYawNow = GetYaw(player);
                const float fwdDir[2] = { cosf(pYawNow), sinf(pYawNow) };
                TargetInfo nearLook{};
                if (FindBestTarget(player, pPos, pYawNow, 9.0f, fwdDir, true, nearLook, 3.0f) &&
                    (nearLook.isAttackingPlayer || nearLook.dist2D <= 6.0f)) {
                    lookTarget = nearLook.actor;
                    lookTargetDowned = nearLook.isDowned;
                }
            }
        }

        PublishRuntimeSnapshots(player, pairedVictim, lookTarget, lookTargetDowned, dt);

        // Fallback pose push for long-dead carried corpses whose Creature::ApplyPoseDrivers slept while ragdolled
        const uint64_t prevPoseFrame = gPoseFrameId.fetch_add(1ull, std::memory_order_acq_rel);
        if (gCarry.state != CarryState::None && !gCarry.corpseReleased && gCarry.corpseCreature) {
            if (gCarryPoseAppliedFrame.load(std::memory_order_acquire) < prevPoseFrame) {
                ExpandedMovesetsApplyPose(gCarry.corpseCreature);
            }
        }
    }

    static void ApplyNeckHeadAim(void* rig, uint8_t* pose, float yawDelta, float pitchDelta, float weight)
    {
        if (!rig || !pose || !E.boneIndex || !E.getLocal || !E.setLocal || !gHashNeck || !gHashHead) return;
        const int neckIdx = E.boneIndex(rig, gHashNeck);
        const int headIdx = E.boneIndex(rig, gHashHead);
        if (neckIdx < 0 || headIdx < 0) return;

        // Verified Havok hkaSkeleton layout at UFG::Skeleton + 0x08:
        // +0x18 m_parentIndices.m_data (int16_t*), +0x20 m_size
        // +0x38 m_referencePose.m_data (Qs*),      +0x40 m_size
        void* hkSkel = Rd<void*>(rig, 0x08);
        if (!hkSkel || reinterpret_cast<uintptr_t>(hkSkel) <= 0x10000u) return;
        const int16_t* parents = Rd<const int16_t*>(hkSkel, 0x18);
        const int32_t numParents = Rd<int32_t>(hkSkel, 0x20);
        const Qs* refPose = Rd<const Qs*>(hkSkel, 0x38);
        const int32_t numRefPose = Rd<int32_t>(hkSkel, 0x40);
        if (!parents || !refPose ||
            neckIdx >= numParents || headIdx >= numParents ||
            neckIdx >= numRefPose || headIdx >= numRefPose ||
            parents[headIdx] != neckIdx) {
            return;
        }

        // Walk parent chain from Bip01 Spine3 (parents[neckIdx]) up to root (Bip01)
        int chain[24]{};
        int chainLen = 0;
        int curIdx = static_cast<int>(parents[neckIdx]);
        while (curIdx >= 0 && curIdx < numParents && curIdx < numRefPose && chainLen < 24) {
            chain[chainLen++] = curIdx;
            curIdx = static_cast<int>(parents[curIdx]);
        }
        if (chainLen == 0) return;

        // Accumulate live model-space rotation of Bip01 Spine3 AND rest model-space rotation of Spine3/Head.
        // CRITICAL: In PrimaryBasicMale/Chan m_referencePose, bone[0] (Bip01) has local q = (0,0,-0.70711,+0.70711)
        // (-90 deg around Z -> facing -Y = 90 deg RIGHT), whereas in live hkaPose bone[0] is aligned to +X FORWARD!
        // Skipping refPose[0].q maps qSpineRef & qHeadRestModel cleanly into live hkaPose space (+X=FWD, +Y=LEFT, +Z=UP).
        float qSpineLive[4] = { 0.f, 0.f, 0.f, 1.f };
        float qSpineRef[4]  = { 0.f, 0.f, 0.f, 1.f };
        for (int i = chainLen - 1; i >= 0; --i) {
            const int b = chain[i];
            const Qs* liveQs = E.getLocal(pose, b);
            if (!liveQs) return;
            float nextLive[4], nextRef[4];
            QMul(qSpineLive, liveQs->q, nextLive);
            memcpy(qSpineLive, nextLive, 16);
            if (b != 0) {
                QMul(qSpineRef, refPose[b].q, nextRef);
                memcpy(qSpineRef, nextRef, 16);
            }
        }
        QNorm(qSpineLive);
        QNorm(qSpineRef);

        // Upright spine guard: fade out smoothly during horizontal airborne kicks/dives or slams!
        const float modelUp[3] = { 0.f, 0.f, 1.f };
        float qSpineRefConj[4], localUp[3], curUp[3];
        QConj(qSpineRef, qSpineRefConj);
        QRotVec(qSpineRefConj, modelUp, localUp);
        QRotVec(qSpineLive, localUp, curUp);
        const float upright = Clampf((curUp[2] - 0.50f) / 0.30f, 0.f, 1.f);
        const float effW = Clampf(weight * upright, 0.f, 1.f);
        if (effW <= 0.01f) return;

        // Reference live-actor-space orientation of Bip01 Head (+X = FORWARD, +Y = LEFT, +Z = UP)
        float qNeckRefModel[4], qHeadRestModel[4];
        QMul(qSpineRef, refPose[neckIdx].q, qNeckRefModel);
        QMul(qNeckRefModel, refPose[headIdx].q, qHeadRestModel);
        QNorm(qHeadRestModel);

        // Desired live-actor-space head orientation:
        // Live hkaPose space is +X = FORWARD, +Y = LEFT, +Z = UP.
        // +yawDelta (target left) rotates +yawDelta around +Z; +pitchDelta (target up) rotates -pitchDelta around +Y.
        float qYaw[4], qPitch[4], qAim[4], qHeadDesiredModel[4];
        QAxisAngle(0.f, 0.f, 1.f, yawDelta, qYaw);
        QAxisAngle(0.f, 1.f, 0.f, -pitchDelta, qPitch);
        QMul(qYaw, qPitch, qAim);
        QMul(qAim, qHeadRestModel, qHeadDesiredModel);
        QNorm(qHeadDesiredModel);

        const Qs* curNeckPtr = E.getLocal(pose, neckIdx);
        const Qs* curHeadPtr = E.getLocal(pose, headIdx);
        if (!curNeckPtr || !curHeadPtr) return;
        Qs dstNeck = *curNeckPtr;
        Qs dstHead = *curHeadPtr;
        float prevNeckQ[4];
        memcpy(prevNeckQ, curNeckPtr->q, 16);

        // Split total spine-to-head correction 35% on Bip01 Neck, 65% exact remainder on Bip01 Head!
        float qHeadRefConj[4], qNeck100Model[4], qSpineLiveConj[4], qNeck100Local[4];
        QConj(refPose[headIdx].q, qHeadRefConj);
        QMul(qHeadDesiredModel, qHeadRefConj, qNeck100Model);
        QConj(qSpineLive, qSpineLiveConj);
        QMul(qSpineLiveConj, qNeck100Model, qNeck100Local);
        QNorm(qNeck100Local);

        float qNeckGoalLocal[4];
        QLerp(refPose[neckIdx].q, qNeck100Local, 0.35f, qNeckGoalLocal);
        QLerp(prevNeckQ, qNeckGoalLocal, effW, dstNeck.q);

        float qNeckFinalModel[4], qNeckFinalModelConj[4], qHeadGoalLocal[4];
        QMul(qSpineLive, dstNeck.q, qNeckFinalModel);
        QNorm(qNeckFinalModel);
        QConj(qNeckFinalModel, qNeckFinalModelConj);
        QMul(qNeckFinalModelConj, qHeadDesiredModel, qHeadGoalLocal);
        QNorm(qHeadGoalLocal);
        QLerp(curHeadPtr->q, qHeadGoalLocal, effW, dstHead.q);

        E.setLocal(pose, neckIdx, &dstNeck);
        E.setLocal(pose, headIdx, &dstHead);

        // Compensate L/R Clavicles (children of Bip01 Neck in PrimaryBasicMale) so shoulders/arms stay 100% calm!
        float qNeckFinalConj[4], qClavComp[4];
        QConj(dstNeck.q, qNeckFinalConj);
        QMul(qNeckFinalConj, prevNeckQ, qClavComp);
        QNorm(qClavComp);

        const int clavIndices[2] = {
            gHashLClavicle ? E.boneIndex(rig, gHashLClavicle) : -1,
            gHashRClavicle ? E.boneIndex(rig, gHashRClavicle) : -1
        };
        for (int clavIdx : clavIndices) {
            if (clavIdx >= 0 && clavIdx < numParents && parents[clavIdx] == neckIdx) {
                if (const Qs* curClav = E.getLocal(pose, clavIdx)) {
                    Qs dstClav = *curClav;
                    QMul(qClavComp, curClav->q, dstClav.q);
                    QNorm(dstClav.q);
                    E.setLocal(pose, clavIdx, &dstClav);
                }
            }
        }
    }

    static void ApplyCarryRagdollLimbs(void* rig, uint8_t* pose, const CarryRagdollSnapshot& snap)
    {
        if (!rig || !pose || !E.boneIndex || !E.getLocal || !E.setLocal || snap.weight <= 0.01f) return;
        const float w = Clampf(snap.weight, 0.f, 1.f);

        auto swingBone = [&](uint32_t hash, float pitchRad, float swingRad) {
            if (!hash) return;
            const float p = pitchRad * w;
            const float r = swingRad * w;
            if (fabsf(p) < 1e-4f && fabsf(r) < 1e-4f) return;
            const int idx = E.boneIndex(rig, hash);
            if (idx < 0 || idx >= 125) return;
            const Qs* cur = E.getLocal(pose, idx);
            if (!cur) return;
            float qY[4], qZ[4], qDelta[4];
            QAxisAngle(0.f, 1.f, 0.f, p, qY);
            QAxisAngle(0.f, 0.f, 1.f, r, qZ);
            QMul(qY, qZ, qDelta);
            Qs dst = *cur;
            QMul(cur->q, qDelta, dst.q);
            QNorm(dst.q);
            E.setLocal(pose, idx, &dst);
        };

        // Soft spine sag/bounce against Jason's shoulder
        swingBone(gHashSpine,  snap.torsoPitch * 0.45f, snap.torsoRoll * 0.40f);
        swingBone(gHashSpine2, snap.torsoPitch * 0.55f, snap.torsoRoll * 0.50f);

        // Limp heavy dangling neck & head
        swingBone(gHashNeck,   snap.headPitch * 0.42f, snap.headRoll * 0.42f);
        swingBone(gHashHead,   snap.headPitch * 0.68f, snap.headRoll * 0.65f);

        // Dangling left & right arms with secondary forearm & hand follow-through whip
        swingBone(gHashLUpperArm, snap.armLPitch * 0.55f, snap.armLRoll * 0.50f);
        swingBone(gHashLForearm,  snap.armLPitch * 0.72f, snap.armLRoll * 0.62f);
        swingBone(gHashLHand,     snap.armLPitch * 0.60f, snap.armLRoll * 0.55f);

        swingBone(gHashRUpperArm, snap.armRPitch * 0.55f, snap.armRRoll * 0.50f);
        swingBone(gHashRForearm,  snap.armRPitch * 0.72f, snap.armRRoll * 0.62f);
        swingBone(gHashRHand,     snap.armRPitch * 0.60f, snap.armRRoll * 0.55f);

        // Dangling thighs, floppy knees/calves & ankles/feet
        swingBone(gHashLThigh, snap.legLPitch * 0.35f, snap.legLRoll * 0.38f);
        swingBone(gHashLCalf,  snap.legLPitch * 0.82f, snap.legLRoll * 0.52f);
        swingBone(gHashLFoot,  snap.legLPitch * 0.65f, snap.legLRoll * 0.48f);

        swingBone(gHashRThigh, snap.legRPitch * 0.35f, snap.legRRoll * 0.38f);
        swingBone(gHashRCalf,  snap.legRPitch * 0.82f, snap.legRRoll * 0.52f);
        swingBone(gHashRFoot,  snap.legRPitch * 0.65f, snap.legRRoll * 0.48f);
    }

    void ExpandedMovesetsApplyPose(void* creature)
    {
        if (!creature || !gCfg.enabled || !E.ok || gClips.empty()) return;

        PoseSlot slot{};
        CarryRagdollSnapshot carryRag{};
        bool found = false;
        AcquireSRWLockShared(&gPoseLock);
        for (size_t i = 0; i < gPoseSlotCount; ++i) {
            if (gPoseSlots[i].creature == creature) {
                slot = gPoseSlots[i];
                if (slot.applyCarryRagdoll) carryRag = gCarryRagdollSnap;
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&gPoseLock);

        if (!found || slot.clipIdx < 0) return;
        if (creature == gCarryCorpseCreature.load(std::memory_order_relaxed)) {
            gCarryPoseAppliedFrame.store(gPoseFrameId.load(std::memory_order_relaxed), std::memory_order_release);
        }

        const float weight = SmoothStep(slot.weight);
        if (weight <= 0.005f) return;

        // Validate Creature / Skeleton / hkaPose pointers (matches infantryai.cc:607-610)
        if (!Rd<void*>(creature, 0x1E8)) return;
        void* rig = Rd<void*>(creature, 0x1E0);
        uint8_t* pose = static_cast<uint8_t*>(creature) + 0xF0;
        if (!rig || !Rd<void*>(pose, 0xF8)) return;

        bool hasA[125]{}, hasB[125]{};
        float qA[125][4]{}, qB[125][4]{};
        bool hasRootA = false, hasRootB = false;
        float rootA[3]{}, rootB[3]{};

        const bool okCur = SampleClipBones(rig, slot.clipIdx, slot.clipTime, hasB, qB, hasRootB, rootB);
        if (!okCur) return;

        const float xf = SmoothStep(slot.crossfade);
        const bool wantPrev = (xf < 0.995f && slot.prevClipIdx >= 0);
        const bool okPrev = wantPrev && SampleClipBones(rig, slot.prevClipIdx, slot.prevClipTime, hasA, qA, hasRootA, rootA);

        const float lowerWeight = weight * SmoothStep(slot.lowerBodyWeight);

        for (int idx = 0; idx < 125; ++idx) {
            // Smoothly masked lower-body bones: Bip01(0), Pelvis(1), Direction(2), Sync01(3), and L/R Thigh/Calf/Foot/Toe0 (11..18)
            const bool isLowerBone = ((idx >= 0 && idx <= 3) || (idx >= 11 && idx <= 18));
            const float boneW = isLowerBone ? lowerWeight : weight;
            if (boneW <= 0.005f) continue;
            if (!hasB[idx] && !(okPrev && hasA[idx])) continue;
            const Qs* cur = E.getLocal(pose, idx);
            if (!cur) continue;
            Qs dst = *cur;

            float targetQ[4];
            if (okPrev && hasA[idx] && hasB[idx]) {
                QLerp(qA[idx], qB[idx], xf, targetQ);
            } else if (hasB[idx]) {
                if (okPrev) QLerp(cur->q, qB[idx], xf, targetQ);
                else memcpy(targetQ, qB[idx], 16);
            } else {
                QLerp(qA[idx], cur->q, xf, targetQ);
            }
            QLerp(cur->q, targetQ, boneW, dst.q);

            if (idx == 0 && lowerWeight > 0.005f && (hasRootB || (okPrev && hasRootA))) {
                float tT[3] = { cur->t[0], cur->t[1], cur->t[2] };
                if (okPrev && hasRootA && hasRootB) {
                    for (int k = 0; k < 3; ++k) tT[k] = rootA[k] + (rootB[k] - rootA[k]) * xf;
                } else if (hasRootB) {
                    const float k2 = okPrev ? xf : 1.f;
                    for (int k = 0; k < 3; ++k) tT[k] = cur->t[k] + (rootB[k] - cur->t[k]) * k2;
                } else if (okPrev && hasRootA) {
                    for (int k = 0; k < 3; ++k) tT[k] = rootA[k] + (cur->t[k] - rootA[k]) * xf;
                }
                for (int k = 0; k < 3; ++k) dst.t[k] = cur->t[k] + (tT[k] - cur->t[k]) * lowerWeight;
            }
            E.setLocal(pose, idx, &dst);
        }

        // Blend live secondary ragdoll limb dangle on carried corpse (and through Havok ragdoll handoff!)
        if (slot.applyCarryRagdoll && carryRag.weight > 0.01f) {
            ApplyCarryRagdollLimbs(rig, pose, carryRag);
        }

        // Universal OPG Neck/Head Alignment: cancels upper-body-masked spine twist & bladed-stance sideways head offset
        if (slot.enableNeckFix && weight > 0.05f) {
            ApplyNeckHeadAim(rig, pose, slot.lookYawDelta, slot.lookPitchDelta, weight);
        }
    }

    bool ExpandedMovesetsFilterIntentionCopy(void* destIntent, const void* srcIntent, uint8_t outIntent[0x348])
    {
        if (!destIntent || !srcIntent || !outIntent || !gCfg.enabled || gClips.empty())
            return false;
        if (!gPlayerMovesetActive.load(std::memory_order_acquire))
            return false;

        void* ccI   = gPlayerCCIntent.load(std::memory_order_acquire);
        void* treeI = gPlayerTreeIntent.load(std::memory_order_acquire);
        if (destIntent != ccI && destIntent != treeI)
            return false;

        memcpy(outIntent, srcIntent, 0x348);

        // BEFORE clearing, sample HumanDriver's raw combat bits on the CC Intention copy
        // (avoid re-sampling already-cleared copies on treeIntent / aiIntent!).
        if (destIntent == ccI) {
            gFilterIntentionActive.store(true, std::memory_order_relaxed);
            const uint8_t* raw = static_cast<const uint8_t*>(srcIntent);
            const bool rawAtt = TestIntentionBit(raw, 15u) || TestIntentionBit(raw, 16u) ||
                                TestIntentionBit(raw, 27u) || TestIntentionBit(raw, 28u);
            const bool rawGrp = TestIntentionBit(raw, 8u)  || TestIntentionBit(raw, 38u) ||
                                TestIntentionBit(raw, 41u);
            const bool rawCtr = TestIntentionBit(raw, 35u);

            gIntentionIn.attackDown.store(rawAtt, std::memory_order_relaxed);
            if (rawAtt && !gIntentionIn.prevAttack)  gIntentionIn.attackPressed.store(true, std::memory_order_release);
            if (!rawAtt && gIntentionIn.prevAttack)  gIntentionIn.attackReleased.store(true, std::memory_order_release);
            gIntentionIn.prevAttack = rawAtt;

            if (rawGrp && !gIntentionIn.prevGrapple) gIntentionIn.grapplePressed.store(true, std::memory_order_release);
            gIntentionIn.prevGrapple = rawGrp;

            if (rawCtr && !gIntentionIn.prevCounter) gIntentionIn.counterPressed.store(true, std::memory_order_release);
            gIntentionIn.prevCounter = rawCtr;
        }

        // Full lock during paired moves / clinches / dropkicks / ground attacks
        if (gPlayerFullIntentionLock.load(std::memory_order_acquire)) {
            ClearIntention(outIntent);
            return true;
        }

        // Otherwise clear stock HumanDriver unarmed melee bits while preserving vehicle enter/hijack,
        // weapon pickups, and world POIs!
        ClearUnarmedCombatBits(outIntent, ShouldBlockAction(), ShouldBlockPoiUse(), ShouldBlockGrab());
        ApplyFacingOverride(outIntent);
        return true;
    }

    bool ExpandedMovesetsApplyIntention(void* controller, float /*timestep*/)
    {
        if (!controller || !gCfg.enabled) return false;

        ControlSlot match{};
        bool found = false;
        AcquireSRWLockShared(&gControlLock);
        for (size_t i = 0; i < gControlSlotCount; ++i) {
            if (gControlSlots[i].actionController == controller) {
                match = gControlSlots[i];
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&gControlLock);

        void* player = LocalPlayer();
        void* mainPlayerCtrl = gPlayerActionCtrl.load(std::memory_order_acquire);
        // CRITICAL: Only ActionTreeComponent::mActionController (tree + 0xC0) has mIntention at +0x158!
        // Embedded ActionControllers inside SpawnTask (+0x120) are small (~0x80B) and have NO Intention at +0x158;
        // writing +0x158 on them corrupts adjacent SpawnTasks on the heap!
        const bool isPlayerCtrl =
            gPlayerMovesetActive.load(std::memory_order_acquire) &&
            mainPlayerCtrl != nullptr &&
            controller == mainPlayerCtrl;

        if (isPlayerCtrl) {
            uint8_t* intent = static_cast<uint8_t*>(controller) + 0x158;
            uint8_t* cc = player ? CharControllerOf(player) : nullptr;
            uint8_t* ccIntent = cc ? (cc + 0x80) : nullptr;

            // 1. Fallback sampling ONLY if Intention::operator= hook is not yet active
            if (!gFilterIntentionActive.load(std::memory_order_relaxed) && controller == mainPlayerCtrl) {
                auto testEither = [&](uint32_t bit) {
                    return TestIntentionBit(intent, bit) || (ccIntent && TestIntentionBit(ccIntent, bit));
                };
                const bool rawAtt = testEither(15u) || testEither(16u) || testEither(27u) || testEither(28u);
                const bool rawGrp = testEither(8u)  || testEither(38u) || testEither(41u);
                const bool rawCtr = testEither(35u);

                gIntentionIn.attackDown.store(rawAtt, std::memory_order_relaxed);
                if (rawAtt && !gIntentionIn.prevAttack)  gIntentionIn.attackPressed.store(true, std::memory_order_release);
                if (!rawAtt && gIntentionIn.prevAttack)  gIntentionIn.attackReleased.store(true, std::memory_order_release);
                gIntentionIn.prevAttack = rawAtt;

                if (rawGrp && !gIntentionIn.prevGrapple) gIntentionIn.grapplePressed.store(true, std::memory_order_release);
                gIntentionIn.prevGrapple = rawGrp;

                if (rawCtr && !gIntentionIn.prevCounter) gIntentionIn.counterPressed.store(true, std::memory_order_release);
                gIntentionIn.prevCounter = rawCtr;
            }

            // 2. If Wei is actively executing an Expanded Movesets move (applies to ALL player controllers!):
            //    - Full-lock moves (paired/hold/dropkick/ground): clear full intention & return true.
            //    - Move-while-punching strikes: keep locomotion intact, clear ALL combat bits!
            const bool inMove = gPlayerInMove.load(std::memory_order_acquire);
            if (gPlayerFullIntentionLock.load(std::memory_order_acquire) ||
                (found && match.uid != 0 && !match.keepLocomotion)) {
                ClearIntention(intent);
                if (ccIntent) ClearIntention(ccIntent);
                return true;
            }
            const bool clearAction = ShouldBlockAction();
            const bool clearPoiUse = ShouldBlockPoiUse();
            const bool clearGrab   = ShouldBlockGrab();
            if (inMove || (found && match.uid != 0)) {
                ClearUnarmedCombatBits(intent, clearAction, clearPoiUse, clearGrab);
                ApplyFacingOverride(intent);
                if (ccIntent) {
                    ClearUnarmedCombatBits(ccIntent, clearAction, clearPoiUse, clearGrab);
                    ApplyFacingOverride(ccIntent);
                }
                return false;
            }

            // 3. While Idle (unarmed, on foot), suppress stock unarmed melee bits while letting
            //    car hijacking, vehicle entry, weapon pickups, and world POIs pass straight through!
            ClearUnarmedCombatBits(intent, clearAction, clearPoiUse, clearGrab);
            ApplyFacingOverride(intent);
            if (ccIntent) {
                ClearUnarmedCombatBits(ccIntent, clearAction, clearPoiUse, clearGrab);
                ApplyFacingOverride(ccIntent);
            }
            return false;
        }

        if (!found || !match.uid) return false;

        // Zero stock movement/attack intention for paired victims and reacting NPCs
        ClearIntention(static_cast<uint8_t*>(controller) + 0x158);
        if (void* actor = FindSimObj(match.uid)) {
            if (uint8_t* cc = CharControllerOf(actor)) {
                ClearIntention(cc + 0x80);
            }
        }
        return true;
    }

    bool ExpandedMovesetsApplyPhysics(uint8_t* physics, float /*timestep*/, float outVel[2])
    {
        if (!physics || !gCfg.enabled) return false;
        void* actor = Rd<void*>(physics, 0x28);
        if (!actor) return false;

        // Always track active living world characters so melee target discovery works everywhere!
        TrackWorldActor(actor);

        const uint32_t uid = SimUidOf(actor);
        if (!uid) return false;

        // Suppress capsule collision on carried corpse via native CP_COLLISION_MODEL_NO_COLLIDE (6 -> layer 0x15)
        if (uid == gCarrySuspendedUid.load(std::memory_order_acquire)) {
            *reinterpret_cast<uint32_t*>(physics + 0x234) = 6u;
        }

        ControlSlot match{};
        bool found = false;
        AcquireSRWLockShared(&gControlLock);
        for (size_t i = 0; i < gControlSlotCount; ++i) {
            if (gControlSlots[i].uid == uid) {
                match = gControlSlots[i];
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&gControlLock);

        if (!found) return false;

        if (match.freezePhysics) {
            outVel[0] = -Rd<float>(physics, 0x1A0);
            outVel[1] = -Rd<float>(physics, 0x1A4);
            return true;
        }
        if (match.applyVel) {
            if (match.exactVel) {
                outVel[0] = match.vel[0] - Rd<float>(physics, 0x1A0);
                outVel[1] = match.vel[1] - Rd<float>(physics, 0x1A4);
            } else {
                outVel[0] = match.vel[0];
                outVel[1] = match.vel[1];
            }
            return true;
        }
        return false;
    }

    bool ExpandedMovesetsIsActorControlled(uint32_t simUid)
    {
        if (!simUid || !gCfg.enabled) return false;
        bool controlled = false;
        AcquireSRWLockShared(&gControlLock);
        for (size_t i = 0; i < gControlSlotCount; ++i) {
            if (gControlSlots[i].uid == simUid) {
                controlled = true;
                break;
            }
        }
        ReleaseSRWLockShared(&gControlLock);
        return controlled;
    }

    bool ExpandedMovesetsGetLockInfo(void** outTargetSimObj, bool* outLockHeld, bool* outBusyInCombat)
    {
        if (outTargetSimObj) *outTargetSimObj = gSharedLock.targetSimObj;
        if (outLockHeld)     *outLockHeld     = gSharedLock.lockHeld;
        if (outBusyInCombat) *outBusyInCombat = gSharedLock.busyInCombat;
        return gSharedLock.enabled;
    }

    bool ExpandedMovesetsUsingGamepad()
    {
        return gUsingGamepad.load(std::memory_order_relaxed);
    }
}
