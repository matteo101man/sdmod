// Vehicle-mounted weapons for mod vehicles (tank, armed Sturmwagen). Spec: specs/VEHICLE_WEAPONS.md.
//
// SD already has a vehicle weapon system (Wheels of Fury TransTerr03/04/05): a vehicle whose
// PropertySet has MountedHardPoint = TwinAuto makes Vehicle.act's "MountedHardPoint" bank (player
// in the vehicle + Request VehicleFocus or Fire) create
// object-physical-weapon-firearm-rifle-assault_vehiclemounted (ObjectCreateTrack), give it to the
// driver hidden in his hand and fire it with the drive-by aiming. The mod vehicles set TwinAuto, so
// shooting works from data alone. This file adds, per mod.ini [vehweapon.<id>]:
//
//  1. weapon substitution: the ObjectCreateTrack's creator (GOG 0x2FD480, below) is asked for the
//     stock vehiclemounted set by the local player while his current vehicle (targeting slot
//     eTARGET_TYPE_VEHICLE) carries SDMOD_VehWeapon = <id> -> it creates weapons[i] instead
//     (cannon / MG42 / MG34 sets from the mod XML). cycle_key steps i (next aim uses it).
//  2. turret driving: after the stock per-frame vehicle visual update that poses the wheel bones
//     (PhysicsMoverInterface vtable slot 16, GOG 0x69A650), the turret / gun / hull-MG bones
//     (spare donor bones M_PlaceHolder01..03 that sdpack armed-vehicle-model skins the parts to)
//     get local transforms toward the camera aim point, rate-limited, clamped, with a recoil kick
//     on the gun bone (visual) when the fire key goes down.
//
// Evidence (GOG CL492282, [N] read in the disassembly):
//  * 0x2FD480 CreateFromSymbol(ActionContext* ctx, const qSymbol* set, const qMatrix44* xf, const
//    u32* prio): 0x1F7BF0(set) -> PropertySet; name "%s_CreatedItem_%s" (ctx+0x10 actor +0x48
//    m_Name, set); SpawnObject 0x5B73A0. Callers: ObjectCreateTask::Begin 0x2F0760 (vtable
//    0x1718450 slot 1, track +0x38 = the set symbol) and 0x2EFF8B [N].
//  * targeting: ObjectCreateTask::Begin gets the actor's targeting component (character / vehicle:
//    [[so+0x68]+0x140], else GetComponentOfType(so, *0x2087160)), vfunc +0x78 -> TargetingSystem;
//    0x54EF80 AssignTarget: map = ts+0x60 (index byte at +8+type), entries ts+0x58 stride 0x38,
//    target SimObject* at entry+0x28 [N] (SDK TargetingSystemBaseComponent::GetTarget agrees).
//    eTARGET_TYPE_VEHICLE = 28 (SDK enum order), the slot Vehicle.act's TargetIsPlaying uses.
//  * 0x69A650 (PhysicsMoverInterface / Car / Bike / Boat mover vtables 0x17F5D38 / 0x17F7408 ...
//    slot 16, (this, float dt)): so = this+0x28, BaseAnimationComponent = 0x513DF0(so), its +0x98
//    -> pose = +0xF0 (SkeletalPose), wheels written with SetQsTransformLS 0x1BDCF0 /
//    SetPositionLS 0x1BC700 [N]. SkeletalPose::GetQsTransformLS 0x1BBE70 uses hkaPose at
//    pose+0xF8 [N]. hkQsTransform = {t, q (x y z w), s}, 3 x 16 B (wheel call: t 0, s 1) [N].
//  * camera: Director::Instance 0xB9AE0 = *(0x2173DF0); +0x50 current BaseCameraComponent; its
//    Camera at +0x50; Camera +0x80 mTransformation (rows), +0xA0 row 2, +0xB0 position; the game
//    takes -row2 as the view direction (0x145B40) [N].
//  * vehicle world matrix: SimObject +0x58 TransformNode, +0x80 world (row 0 = +X forward, row 1 =
//    +Y left, row 2 = up, row 3 = position) (engine.hh).
//  * qPropertySet::Get<qSymbol> (content.cc hooks it; calling the address goes through that
//    detour, which passes other names through).
//
// mod.ini (see mods\tank\mod.ini, mods\sturmwagen\mod.ini):
//   [vehweapon.<id>] weapons=set[,set..]  cycle_key=0x58
//     turret_bone= turret_pivot=x,y,z turret_yaw_min= turret_yaw_max= turret_speed=
//     gun_bone= gun_pivot= gun_pitch_min= gun_pitch_max= gun_speed= recoil= recoil_time=
//     recoil_cooldown= recoil_weapon=  mg_bone= mg_pivot= mg_yaw_min/max= mg_pitch_min/max= mg_speed=
//     aim_distance=
//   Bones are rig indices printed by sdpack armed-vehicle-model ("vehweapon bone ..."), pivots in
//   the vehicle's model space; all bones are children of M_Body (identity at the origin).
#include "engine.hh"
#include "content.hh"
#include "log.hh"
#include "audio.hh"
#include "npcspawn.hh"
#include "../third_party/minhook/MinHook.h"
#include "incheon_render.hh"
#include "incheon_intro.hh"
#include "infantryai.hh"
#include <windows.h>
#include <ctype.h>
#include <math.h>
#include <cmath>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <algorithm>
#include <list>
#include <vector>

namespace sdmod
{
    using namespace eng;
    uint32_t Hash32(const char* s); // content.cc (qStringHash32, case-sensitive)
    bool DisablePropCollision(void* simObject); // tcguard.cc

    // hooked
    static constexpr Func kCreateFromSymbol = { "ObjectCreateTrack: create from qSymbol", 0, 0x2FD480, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC 40 01 00 00" };
    static constexpr Func kMoverVisualUpdate = { "PhysicsMoverInterface vfunc 16 (wheel pose update)", 0, 0x69A650, "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 28 FD FF FF" };
    static constexpr Func kChaseUpdate = { "ChaseCameraComponent::Update", 0, 0x3CFEA0, "40 55 57 48 8D AC 24 A8 FD FF FF 48 81 EC 58 03 00 00" };
    static constexpr Func kFollowUpdate = { "FollowCameraComponent::Update", 0, 0x3D3500, "40 55 57 48 8D AC 24 78 FD FF FF 48 81 EC 88 03 00 00" };
    static constexpr Func kDesiredCamera = { "GameCameraComponent::SetDesiredEyeLookUp", 0, 0x3CB060,
        "48 8B C4 4C 89 48 20 48 89 48 08 55 53 56 57 41 54 41 56" };
    static constexpr Func kCameraProjection = { "Camera::SetViewProjection", 0, 0xBA790,
        "80 7C 24 40 00 0F 28 E1 74 04 F3 0F 58 21" };
    static constexpr Func kHudReticle = { "UIHKReticleWidget::Update", 0, 0x616C60, "48 8B C4 55 41 56 41 57 48 8D A8 38 FF FF FF" };
    static constexpr Func kSetClipAmmo = { "GunComponent::SetClipAmmo", 0, 0x54C1A0, "4C 8B 91 88 00 00 00 49 8B 82 B0 00 00 00" };
    static constexpr uint32_t kViewport = 0x2439A50;
    // called
    static constexpr Func kGetAnimComp = { "SimObject: BaseAnimationComponent (slot 9)", 0, 0x513DF0, "48 8B 41 68 48 8B 80 90 00 00 00 48 85 C0 74 24" };
    static constexpr Func kGetQsLS = { "SkeletalPose::GetQsTransformLS", 0, 0x1BBE70, "40 53 48 83 EC 20 48 8B 89 F8 00 00 00 48 63 DA" };
    static constexpr Func kSetQsLS = { "SkeletalPose::SetQsTransformLS", 0, 0x1BDCF0, "85 D2 0F 88 60 03 00 00 4C 8B DC 4D 89 43 18 48" };
    static constexpr Func kGetExtraComp = { "SimObjectGame::GetComponentOfTypeHK", 0, 0x52BE30, "44 8B 89 80 00 00 00 44 8B 51 60 45" };
    static constexpr Func kFindSimObject = { "SimObject manager lookup by name UID", 0, 0x190BD0, "48 89 5C 24 08 57 48 83 EC 20 8B DA 48 8B F9" };
    static constexpr uint32_t kSimObjectManager = 0x235C3A0;
    static constexpr Func kGetComp = { "SimObject::GetComponentOfType", 0, 0x190A60, "44 8B 49 60 44 8B DA 45 85 C9 74 4C 45 33 C0 45" };
    static constexpr Func kDirector = { "Director::Instance", 0, 0xB9AE0, "48 8B 05 09 A3 0B 02 C3" };
    // explosions (crash fix, see section 3 below): ExplosionTypeInfo table 0x2403430 (34 slots,
    // built by 0x469420 from object-manifest explosion archetypes only), instance ctor 0x449C20
    static constexpr Func kExplosionCtor = { "Explosion ctor (type lookup)", 0, 0x449C20, "48 8B C4 48 89 48 08 55 56 57 41 54 41 55 41 56" };
    static constexpr Func kPoolAlloc = { "qMemoryPool::Allocate", 0, 0x166B90, "48 89 5C 24 10 48 89 6C 24 20 4C 89 44 24 18 57" };
    static constexpr Func kExplTypeCtor = { "ExplosionTypeInfo ctor", 0, 0x44A1B0, "48 C7 01 FF FF FF FF 33 C0 48 89 41 08 48 89 41" };
    static constexpr Func kExplTypeInit = { "ExplosionTypeInfo::InitFromPropertySet", 0, 0x469770, "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41" };
    static constexpr Func kPropSetFromSym = { "PropertySet from qSymbol", 0, 0x1F7BF0, "48 89 4C 24 08 48 83 EC 38 48 8B 4C 24 40 E8 1D" };
    // VehicleUtil force-enter (vehicleutil.cpp; Skookum force_enter_vehicle_seat 0x4F9F00 calls
    // it as (character, vehicle, eTargetType seat, bool, false, false)) and the immediate seat
    // detach (plays \Global\Vehicle\Interactions\Action\GetIn\HelperFunctions\SeatDetach\Immediate)
    static constexpr Func kForceEnter = { "VehicleUtil::ForceEnterVehicle", 0, 0x686500, "48 8B C4 44 88 48 20 55 56 57 41 54 41 55 41 56" };
    static constexpr Func kSeatDetach = { "SeatDetach Immediate", 0, 0x678340, "40 57 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE" };
    // HUD context button ("ActionButton" Flash widget, the prompt SD uses for e.g. the struggle /
    // pickup actions). Widget object = *(0x2430BB8): +0 button id, +4 visible, +5 dirty, +8
    // caption qString (localised: '$KEY'), +0x30 mode string; drawn by 0x613500 each HUD frame
    // (ActionButton_Show / ActionButton_Hide Flash calls). Show 0x60CC20(widget, caption, button,
    // mode) as the Skookum show_action_button command 0x4EF860 calls it (button a=1 b=2 x=3 y=4,
    // stick ids 0x15..0x1A); Hide 0x5ECB30(widget).
    static constexpr Func kActionShow = { "ActionButton::Show", 0, 0x60CC20, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20" };
    static constexpr Func kActionHide = { "ActionButton::Hide", 0, 0x5ECB30, "80 79 04 00 C6 41 04 00 0F 95 C0 08 41 05 C3" };
    static constexpr uint32_t kActionWidget = 0x2430BB8;
    // ---- round 5: firing through the game's gun (section 9 of specs/VEHICLE_WEAPONS.md)
    // GunComponent::Shoot(gun, owner, aiming, flags, subTarget, origin SimObject, const qSymbolUC*
    // bone) 0x54F7B0: checks the clip (gun+0xD4[mode]), stores the shot (gun+0xE8 flags, +0x100
    // origin, +0x108 bone uid, +0x120 owner, +0x128 aiming, +0x130 sub), runs the rate timer and
    // posts play_gunshot. The shot is spent by 0x5615A0 (GunComponent fire stage): origin's
    // BaseAnimation creature -> bone world matrix 0x3A94E0(creature, boneIdx, out) -> projectile
    // from out row 3 along out row 0 at ProjectileSpeed, BulletPerShot times; with aiming == null
    // the direction is the bone's own X axis (no reticle correction) [N 0x561740..0x561A8B].
    static constexpr Func kShoot = { "GunComponent::Shoot", 0, 0x54F7B0, "40 57 41 56 41 57 48 83 EC 30 48 C7 44 24 20" };
    static constexpr Func kShotStage = { "GunComponent fire stage (spends the stored shot)", 0, 0x5615A0, "48 8B C4 55 41 56 41 57 48 8D 6C 24 80 48 81 EC" };
    static constexpr Func kCreateMuzzleFX = { "FXManager::CreateEffect at position and direction", 0, 0x1CA2B0, "48 8B C4 48 81 EC E8 00 00 00 F3 0F 10 15" };
    static constexpr uint32_t kFXManager = 0x2366990;
    static constexpr uint32_t kShootTracer = 2; // ShootTrackTU flag passed to the projectile's beam setup
    static constexpr Func kBoneWorld = { "Creature bone world matrix (pose +0xF0)", 0, 0x3A94E0, "48 81 C1 F0 00 00 00 E9" };
    static constexpr Func kGetOrm = { "ObjectResourceManager::Instance", 0, 0x43F270, "48 8B 05 71 23 FC 01 C3" };
    static constexpr Func kPreloadCritical = { "ObjectResourceManager::PreLoadCriticalResource", 0, 0x43FDF0, "40 53 48 81 EC 40 01 00 00 48 8B D9 41 B8" };
    static constexpr Func kReleaseCritical = { "ObjectResourceManager::ReleaseCriticalResource", 0, 0x441B20, "40 53 48 83 EC 20 48 8B D9 48 8B 0D B0 FA" };
    static constexpr Func kIsLoaded = { "ObjectResourceManager::IsLoaded", 0, 0x43F460, "48 83 EC 28 48 8B 0D 75 21 FC 01 45 33 C0" };
    // holster: InventoryComponent::Stow(inv, srcSlot, dstStowSlot) 0x552CA0 (Skookum
    // stow_equipped_firearm 0x50C3C0 calls it as (inv, 0, 4); inv = [[so+0x68]+0x270] when the
    // SimObject flag bit 14 is set); re-equip = InventoryComponent::Equip(inv, item) 0x5271F0
    static constexpr Func kStow = { "InventoryComponent::Stow", 0, 0x552CA0, "44 89 44 24 18 89 54 24 10 53 57 41 56 48 83 EC" };
    static constexpr Func kEquip = { "InventoryComponent::Equip", 0, 0x5271F0, "45 33 C9 45 33 C0 E9" };
    static constexpr Func kUnequip = { "InventoryComponent::UnEquip", 0, 0x557CA0, "44 88 44 24 18 41 54 41 55 48 83 EC 68" };
    static constexpr Func kHideItem = { "HideTask::Begin", 0, 0x2EF300, "48 83 EC 28 48 8B 4A 10 48 85 C9" };
    static constexpr uint32_t kGunCompUid = 0x20871BC;
    // round 6: SimObjectManager delete (queued) 0x190550(so) = 0x1906F0(&manager 0x235C3A0, so)
    static constexpr Func kDeleteSO = { "SimObject delete (manager queue)", 0, 0x190550, "48 8B D1 48 8D 0D 46 BE 1C 02 E9" };
    static constexpr uint32_t kCharacterOccupantType = 0x96000001; // CharacterOccupantComponent, vehicle @+0x78 (vehlhd.cc)
    static constexpr uint32_t kExplTable = 0x2403430, kExplTableInit = 0x2403419, kExplPool = 0x216B300;
    static constexpr int kExplSlots = 0x22;

    static constexpr uint32_t kVehicleMountedSet = 0xF0E43AEC; // object-physical-weapon-firearm-rifle-assault_vehiclemounted
    static constexpr uint32_t kTargetingCompUid = 0x2087160;    // u32 runtime type uid (read, not hardcoded value)
    static constexpr uint32_t kTargetVehicle = 28;              // eTARGET_TYPE_VEHICLE

    struct alignas(16) QsTransform { float t[4]; float q[4]; float s[4]; };
    using CreateFromSymbol_t = void*(__fastcall*)(void* ctx, const qSymbol* set, const qMatrix44* xf, const uint32_t* prio);
    using MoverUpdate_t = void(__fastcall*)(void* mover, float dt);
    using GetAnimComp_t = void*(__fastcall*)(void* so);
    using GetQsLS_t = QsTransform*(__fastcall*)(void* pose, int bone);
    using SetQsLS_t = void(__fastcall*)(void* pose, int bone, const QsTransform* t);
    using GetComp_t = void*(__fastcall*)(void* so, uint32_t uid);
    using GetSymbol_t = qSymbol*(__fastcall*)(void* set, const qSymbol& name, uint32_t depth);
    using Director_t = uint8_t*(__fastcall*)();
    using ExplCtor_t = void*(__fastcall*)(void*, void*, const uint32_t*, void*, void*, uint64_t, uint64_t);
    using PoolAlloc_t = void*(__fastcall*)(void* pool, uint64_t size, const char* name, uint64_t flags, uint32_t one);
    using ExplTypeCtor_t = void(__fastcall*)(void*);
    using ExplTypeInit_t = void(__fastcall*)(void* info, void* props);
    using PropFromSym_t = void*(__fastcall*)(const qSymbol*);
    static ExplCtor_t gExplCtor;
    static PoolAlloc_t gPoolAlloc;
    static ExplTypeCtor_t gExplTypeCtor;
    static ExplTypeInit_t gExplTypeInit;
    static PropFromSym_t gPropFromSym;
    using ForceEnter_t = void(__fastcall*)(void* character, void* vehicle, int seat, bool a, bool b, bool c);
    using SeatDetach_t = void(__fastcall*)(void* character);
    static ForceEnter_t gForceEnter;
    using ActionShow_t = void(__fastcall*)(void* widget, const char* caption, int button, const char* mode);
    using ActionHide_t = void(__fastcall*)(void* widget);
    static ActionShow_t gActionShow;
    using Shoot_t = bool(__fastcall*)(void* gun, void* owner, void* aiming, uint32_t flags, void* sub, void* origin, const uint32_t* bone);
    using ShotStage_t = void(__fastcall*)(void* gun, void* a2, void* a3, void* a4);
    using BoneWorld_t = void(__fastcall*)(void* creature, int bone, float* out);
    using GetOrm_t = void*(__fastcall*)();
    using OrmSet_t = void(__fastcall*)(void*, void*);
    using OrmIsLoaded_t = bool(__fastcall*)(void*, void*);
    using Spawn_t = void*(__fastcall*)(const qSymbol&, void*, const qMatrix44&, int, void*, void*);
    using Stow_t = void(__fastcall*)(void* inv, int src, int dst);
    using Equip_t = bool(__fastcall*)(void* inv, void* item);
    using Unequip_t = void(__fastcall*)(void* inv, int slot, bool deleteItem);
    using HideItem_t = void(__fastcall*)(void*, void* context);
    static Shoot_t gShoot;        // trampoline once hooked
    static ShotStage_t gShotStage;
    static BoneWorld_t gBoneWorld;
    using CreateMuzzleFX_t = uint32_t(__fastcall*)(void*, uint32_t, const float*, const float*, uint32_t, void*);
    static CreateMuzzleFX_t gCreateMuzzleFX;
    static GetOrm_t gGetOrm;
    static OrmSet_t gPreload, gReleaseCritical;
    static OrmIsLoaded_t gIsLoaded;
    static Spawn_t gSpawn;
    static Stow_t gStow;
    static Equip_t gEquip;
    static Unequip_t gUnequip;
    static HideItem_t gHideItem;

    bool HideIncheonCollisionModel(void* object)
    {
        if (!object || !gHideItem) return false;
        alignas(16) uint8_t context[0x18]{};
        *reinterpret_cast<void**>(context + 0x10) = object;
        gHideItem(nullptr, context);
        return true;
    }
    using DeleteSO_t = void(__fastcall*)(void* so);
    static DeleteSO_t gDeleteSO;
    static ActionShow_t gShowOrig; // trampolines of the prompt-priority hooks
    using ActionHideFn_t = void(__fastcall*)(void* widget);
    static ActionHideFn_t gHideOrig;
    static ActionHide_t gActionHide;
    static void* gPromptOwner;      // vehicle whose prompt is on screen
    static float gPromptTimer;      // > 0: timed message (weapon switch) still showing
    static SeatDetach_t gSeatDetach;

    static CreateFromSymbol_t gCreate;
    static MoverUpdate_t gMover, gChaseUpdate, gFollowUpdate;
    using Reticle_t = void(__fastcall*)(uint8_t*, void*);
    using SetAmmo_t = void(__fastcall*)(void*, int);
    static Reticle_t gHudReticle;
    static SetAmmo_t gSetClipAmmo;
    static GetAnimComp_t gAnimComp;
    static GetQsLS_t gGetLS;
    static SetQsLS_t gSetLS;
    static int(__fastcall* gRigBoneIndex)(void*, uint32_t);
    using FindSimObject_t = void*(__fastcall*)(void*, uint32_t);
    static FindSimObject_t gFindSimObject;
    static GetComp_t gGetComp, gGetExtraComp;
    static GetSymbol_t gGetSymbol;
    static Director_t gDirector;

    struct Joint
    {
        int bone = -1;
        float pivot[3] = { 0, 0, 0 };
        float ymin = -180, ymax = 180, pmin = 0, pmax = 0, speed = 90; // degrees, deg/s
    };
    struct Cfg
    {
        std::string id;
        uint32_t idUid = 0;
        std::vector<std::string> weapons;
        std::vector<qSymbol> weaponSyms;
        int cycleKey = 0, current = 0;
        Joint turret, gun, mg;
        float recoil = 0, recoilTime = 0.3f, recoilCooldown = 1.0f, aimDistance = 60;
        int recoilWeapon = 0;
        // who aims the guns: 0 = any occupant, 1 = only a passenger in gunner mode
        int aimRoles = 0;
        bool driverFires = true;
        // gunner mode (passenger stands at the gun): seat sync bones per role (driver, p1..p4)
        int seatBones[5] = { -1, -1, -1, -1, -1 };
        int gunnerKey = 0;
        float gunnerPos[3] = { 0, 0, 0 };
        float gunnerRot[4] = { 0, 0, 0, 1 }; // seat-bone rotation in gunner mode (identity = keep rest)
        bool gunnerRotSet = false;
        // standing gunner pose table (sdpack gunner-pose): local transforms of the gunner's
        // skeleton per MG elevation, written onto the gunner after the vehicle pose update
        std::vector<uint32_t> poseBones;
        std::vector<float> poseData; // npitch x nbones x 7 (t xyz, q xyzw)
        int posePitches = 0;
        float posePitchMin = 0, posePitchStep = 1;
        // occupancy fallback box (vehicle model space) when the vehicle has no role targets
        float occMin[3] = { -3, -1.6f, -0.5f }, occMax[3] = { 3, 1.6f, 2.5f };
        // seated = the player's origin within seat_radius of the driver seat bone (seat_bones[0])
        float seatRadius = 0.7f;
        // gunner mount (round 3): on foot within mount_radius of mount_point, gunner_key mounts
        // the player straight into seat gunner_seat (eTargetType) via VehicleUtil force-enter;
        // the key again dismounts (immediate seat detach)
        int gunnerSeat = 0;           // 0 = no mount; 5..8 = VEHICLE_PASSENGER..PASSENGER4
        bool enterFlag = true;
        float mountPoint[3] = { 0, 0, 0 };
        bool mountPointSet = false;
        float mountRadius = 2.0f;
        // HUD prompts (localisation keys, mod.ini [strings] provides the text)
        std::string promptMount = "$SDMOD_GUNNER_MOUNT", promptDismount = "$SDMOD_GUNNER_DISMOUNT", promptMode;
        int promptButton = 4;
        std::vector<std::string> weaponCaptions; // shown for 2 s on a weapon switch
        // gunner traverse arc (deg, 0 = straight ahead): keeps the gunner behind the post
        float gunnerYawMin = -180, gunnerYawMax = 180;
        float npcGunnerHalfArc = 90;
        float windshieldHalfArc = 0, windshieldPitchMin = 0;
        bool ignoreOwnGunnerImpacts = false;
        int cycleKey2 = 0;
        // round 5: fire through the game's gun from the vehicle's own bones
        int gunnerKey2 = 0;                 // second mount key (E = context key, G kept)
        std::vector<int> tracerEvery;
        std::vector<uint32_t> muzzleFlash;
        bool quietVehicle = false;
        bool mountKeyHeld = false;
        bool directFire = false;            // gunner: LMB fires the MG (loader-driven)
        std::vector<uint32_t> fireBones;    // qSymbolUC of the rig bone each weapon fires from
        std::vector<float> muzzleLen;       // muzzle distance along that bone's X axis (m)
        float muzzleOffset[3] = {};
        bool explicitMuzzle = false;
        std::vector<float> minRate;         // loader cadence floor per weapon (s), 0 = FireModeInfo
        std::vector<std::string> fmOverride, fmExplosion, fmBullet, fmEffect;
        bool fmApplied = false;
        bool holster = true;                // stow the on-foot gun while in / on the vehicle
        bool gunnerCamera = false;
        float camBack = 1.6f, camUp = 0.45f, camSide = 0.0f, zoomBack = 0.7f, zoomFov = -25.0f, camSmooth = 12.0f;
    };
    struct State
    {
        void* so = nullptr;
        void* props = nullptr;
        int cfg = -1;
        float yaw = 0, pitch = 0, mgYaw = 0, mgPitch = 0, recoilT = 1e9f, cooldown = 0;
        bool fireWas = false;
        int role = -1;          // player's role in this vehicle this frame (-1 none, 0 driver, 1..4 passenger)
        bool gunner = false;    // gunner mode on
        int gunnerRole = -1;    // seat currently moved to the gun
        bool haveRest[5] = {}; // rest local transform of each seat bone (read before the first write)
        QsTransform rest[5];
        bool atRest = true;
        bool hostileGunner = false;
        bool npcGunnerDead = false;
        double npcGunnerDeathAt = 0;
        void* npcGunner = nullptr;
        float npcAim[3] = {};
        uint32_t npcTargetUid = 0;
        double nextTargetScan = 0;
        bool hasNpcTarget = false;
        bool mounted = false;   // the loader put the player into the gunner seat
        int mountedRole = -1;
        uint32_t gunUid = 0;   // loader-spawned gun name, resolved through the engine registry
        void* gunProps = nullptr;
        int gunFrames = -1;     // >= 0: waiting for the preload
        bool gunResolved = false;
        bool gunStatusLogged = false, npcRoundLogged = false;
        uint32_t burstRounds[4] = {};
        double lastRound[4] = { -1e9, -1e9, -1e9, -1e9 };
        uint64_t burstEntity = 0;
        double lastBurstRound = -1.0;
        double npcBurstUntil = 0.0, npcResumeAt = 0.0;
        bool npcBurstFired = false;
        double nextMountedGunSpawn = 0;
        double mountedGunRequestedAt = 0;
        unsigned npcBursts = 0;
        float fireT = 0;
        float camYaw = 0, camPitch = 0;
        bool camInit = false;
        void* stowed = nullptr; // on-foot gun put away by the loader
        bool holstered = false;
        double lastShot[4] = { -1e9, -1e9, -1e9, -1e9 };
        bool physicsLocked = false;
        double nextPhysicsCheck = 0;
    };
    static std::vector<std::string> gExplosions; // mod explosion sets to register (mod.ini explosions=)
    static std::vector<Cfg> gCfg;
    static std::vector<State> gState;
    // the mover update may run on a job thread [I]: the state table is guarded
    static SRWLOCK gLock = SRWLOCK_INIT;
    static thread_local int tGuardDepth;
    struct Guard
    {
        Guard() { if (tGuardDepth++ == 0) AcquireSRWLockExclusive(&gLock); }
        ~Guard() { if (--tGuardDepth == 0) ReleaseSRWLockExclusive(&gLock); }
    };
    static qSymbol gIdName;
    static bool gKeyWas;

    static float IniF(const char* f, const char* s, const char* k, float d)
    {
        char b[64];
        GetPrivateProfileStringA(s, k, "", b, sizeof(b), f);
        return b[0] ? (float)atof(b) : d;
    }
    static void IniV(const char* f, const char* s, const char* k, float* v)
    {
        char b[128];
        GetPrivateProfileStringA(s, k, "", b, sizeof(b), f);
        if (b[0]) sscanf(b, "%f , %f , %f", &v[0], &v[1], &v[2]);
    }
    static void ReadJoint(const char* f, const char* s, const char* p, Joint& j, bool pitch, bool yaw)
    {
        std::string k(p);
        j.bone = (int)IniF(f, s, (k + "_bone").c_str(), -1);
        IniV(f, s, (k + "_pivot").c_str(), j.pivot);
        j.ymin = yaw ? IniF(f, s, (k + "_yaw_min").c_str(), -180) : 0;
        j.ymax = yaw ? IniF(f, s, (k + "_yaw_max").c_str(), 180) : 0;
        j.pmin = pitch ? IniF(f, s, (k + "_pitch_min").c_str(), -10) : 0;
        j.pmax = pitch ? IniF(f, s, (k + "_pitch_max").c_str(), 20) : 0;
        j.speed = IniF(f, s, (k + "_speed").c_str(), 90);
    }

    static void LoadConfig()
    {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA("sdmod\\mods\\*", &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            char full[MAX_PATH];
            GetFullPathNameA((std::string("sdmod\\mods\\") + fd.cFileName + "\\mod.ini").c_str(), MAX_PATH, full, nullptr);
            static char secs[32768];
            if (!GetPrivateProfileSectionNamesA(secs, sizeof(secs), full)) continue;
            for (const char* s = secs; *s; s += strlen(s) + 1) {
                if (_strnicmp(s, "vehweapon.", 10) != 0) continue;
                Cfg c;
                c.id = s + 10;
                c.idUid = Hash32(c.id.c_str());
                char w[2048];
                GetPrivateProfileStringA(s, "weapons", "", w, sizeof(w), full);
                for (char* t = strtok(w, ","); t; t = strtok(nullptr, ",")) {
                    while (*t == ' ') ++t;
                    std::string n(t);
                    while (!n.empty() && (n.back() == ' ' || n.back() == '\t')) n.pop_back();
                    if (n.empty()) continue;
                    c.weapons.push_back(n);
                    c.weaponSyms.push_back(qSymbol{ Hash32(n.c_str()) });
                }
                char k[32];
                GetPrivateProfileStringA(s, "cycle_key", "0", k, sizeof(k), full);
                c.cycleKey = (int)strtol(k, nullptr, 0);
                ReadJoint(full, s, "turret", c.turret, false, true);
                ReadJoint(full, s, "gun", c.gun, true, false);
                ReadJoint(full, s, "mg", c.mg, true, true);
                c.recoil = IniF(full, s, "recoil", 0);
                c.recoilTime = IniF(full, s, "recoil_time", 0.3f);
                c.recoilCooldown = IniF(full, s, "recoil_cooldown", 1.0f);
                c.recoilWeapon = (int)IniF(full, s, "recoil_weapon", 0);
                c.aimDistance = IniF(full, s, "aim_distance", 60);
                c.aimRoles = (int)IniF(full, s, "aim_roles", 0);
                c.driverFires = IniF(full, s, "driver_fires", 1) != 0;
                char sb[128];
                GetPrivateProfileStringA(s, "seat_bones", "", sb, sizeof(sb), full);
                if (sb[0]) sscanf(sb, "%d , %d , %d , %d , %d", &c.seatBones[0], &c.seatBones[1], &c.seatBones[2], &c.seatBones[3], &c.seatBones[4]);
                GetPrivateProfileStringA(s, "gunner_key", "0", k, sizeof(k), full);
                c.gunnerKey = (int)strtol(k, nullptr, 0);
                IniV(full, s, "gunner_pos", c.gunnerPos);
                {
                    char gr[128];
                    GetPrivateProfileStringA(s, "gunner_rot", "", gr, sizeof(gr), full);
                    if (gr[0] && sscanf(gr, "%f , %f , %f , %f", &c.gunnerRot[0], &c.gunnerRot[1], &c.gunnerRot[2], &c.gunnerRot[3]) == 4) c.gunnerRotSet = true;
                    char gp[MAX_PATH];
                    GetPrivateProfileStringA(s, "gunner_pose", "", gp, sizeof(gp), full);
                    if (gp[0]) {
                        std::string path = std::string("sdmod\\mods\\") + fd.cFileName + "\\" + gp;
                        FILE* pf = fopen(path.c_str(), "rb");
                        uint32_t hdr[4] = {};
                        float pm[2] = {};
                        if (pf && fread(hdr, 4, 4, pf) == 4 && hdr[0] == 0x50474453u /* "SDGP" */ && hdr[1] == 1 && fread(pm, 4, 2, pf) == 2 && hdr[2] < 256 && hdr[3] < 512) {
                            c.poseBones.resize(hdr[2]);
                            c.poseData.resize(size_t(hdr[2]) * hdr[3] * 7);
                            if (fread(c.poseBones.data(), 4, hdr[2], pf) == hdr[2] && fread(c.poseData.data(), 4, c.poseData.size(), pf) == c.poseData.size()) {
                                c.posePitches = (int)hdr[3];
                                c.posePitchMin = pm[0];
                                c.posePitchStep = pm[1] > 0 ? pm[1] : 1;
                                Log("vehweapon: [%s] gunner pose %s: %u bones x %d elevations", s, path.c_str(), hdr[2], c.posePitches);
                            } else {
                                c.poseBones.clear();
                                c.poseData.clear();
                            }
                        }
                        if (!c.posePitches) Log("vehweapon: [%s] gunner pose %s missing or invalid (gunner keeps the seated pose)", s, path.c_str());
                        if (pf) fclose(pf);
                    }
                }
                IniV(full, s, "occupant_box_min", c.occMin);
                IniV(full, s, "occupant_box_max", c.occMax);
                c.seatRadius = IniF(full, s, "seat_radius", 0.7f);
                c.gunnerSeat = (int)IniF(full, s, "gunner_seat", 0);
                c.enterFlag = IniF(full, s, "gunner_enter_flag", 1) != 0;
                {
                    char mp[128];
                    GetPrivateProfileStringA(s, "mount_point", "", mp, sizeof(mp), full);
                    if (mp[0] && sscanf(mp, "%f , %f , %f", &c.mountPoint[0], &c.mountPoint[1], &c.mountPoint[2]) == 3) c.mountPointSet = true;
                }
                c.mountRadius = IniF(full, s, "mount_radius", 2.0f);
                {
                    char t[256];
                    GetPrivateProfileStringA(s, "prompt_mount", "$SDMOD_GUNNER_MOUNT", t, sizeof(t), full);
                    c.promptMount = t;
                    GetPrivateProfileStringA(s, "prompt_dismount", "$SDMOD_GUNNER_DISMOUNT", t, sizeof(t), full);
                    c.promptDismount = t;
                    GetPrivateProfileStringA(s, "prompt_mode", "", t, sizeof(t), full);
                    c.promptMode = t;
                    c.promptButton = (int)IniF(full, s, "prompt_button", 4);
                    char wc[1024];
                    GetPrivateProfileStringA(s, "weapon_captions", "", wc, sizeof(wc), full);
                    for (char* x = strtok(wc, ","); x; x = strtok(nullptr, ",")) {
                        while (*x == ' ') ++x;
                        c.weaponCaptions.push_back(x);
                    }
                    c.gunnerYawMin = IniF(full, s, "gunner_yaw_min", -180);
                    c.gunnerYawMax = IniF(full, s, "gunner_yaw_max", 180);
                    c.npcGunnerHalfArc = IniF(full, s, "npc_gunner_half_arc", 170);
                    if (!(c.npcGunnerHalfArc > 0 && c.npcGunnerHalfArc <= 180)) c.npcGunnerHalfArc = 170;
                    c.windshieldHalfArc = IniF(full, s, "windshield_half_arc", 0);
                    c.windshieldPitchMin = IniF(full, s, "windshield_pitch_min", 0);
                    c.ignoreOwnGunnerImpacts = GetPrivateProfileIntA(s, "ignore_own_gunner_impacts", 0, full) != 0;
                    GetPrivateProfileStringA(s, "cycle_key2", "0", t, sizeof(t), full);
                    c.cycleKey2 = (int)strtol(t, nullptr, 0);
                    GetPrivateProfileStringA(s, "gunner_key2", "0", t, sizeof(t), full);
                    c.gunnerKey2 = (int)strtol(t, nullptr, 0);
                    c.directFire = IniF(full, s, "gunner_direct_fire", 0) != 0;
                    c.holster = IniF(full, s, "holster", 1) != 0;
                    char fb[512];
                    GetPrivateProfileStringA(s, "fire_bones", "", fb, sizeof(fb), full);
                    for (char* x = strtok(fb, ","); x; x = strtok(nullptr, ",")) {
                        while (*x == ' ') ++x;
                        std::string n(x);
                        while (!n.empty() && n.back() == ' ') n.pop_back();
                        for (auto& ch : n) ch = (char)toupper((unsigned char)ch);
                        c.fireBones.push_back(Hash32(n.c_str())); // qSymbolUC = hash of the upper-case name
                    }
                    c.quietVehicle = GetPrivateProfileIntA(s, "quiet_vehicle", 0, full) != 0;
                    int tracerDefault = GetPrivateProfileIntA(s, "tracer_every", 0, full);
                    char flashDefault[128];
                    GetPrivateProfileStringA(s, "muzzle_flash", "", flashDefault, sizeof(flashDefault), full);
                    GetPrivateProfileStringA(s, "muzzle_lengths", "", fb, sizeof(fb), full);
                    for (char* x = strtok(fb, ","); x; x = strtok(nullptr, ",")) c.muzzleLen.push_back((float)atof(x));
                    GetPrivateProfileStringA(s, "muzzle_offset", "", fb, sizeof(fb), full);
                    c.explicitMuzzle = sscanf(fb, "%f , %f , %f", &c.muzzleOffset[0], &c.muzzleOffset[1], &c.muzzleOffset[2]) == 3;
                    GetPrivateProfileStringA(s, "fire_rates", "", fb, sizeof(fb), full);
                    for (char* x = strtok(fb, ","); x; x = strtok(nullptr, ",")) c.minRate.push_back((float)atof(x));
                    for (size_t wi = 0; wi < c.weapons.size(); ++wi) {
                        char key[64];
                        sprintf_s(key, "tracer_every.%zu", wi);
                        c.tracerEvery.push_back(GetPrivateProfileIntA(s, key, tracerDefault, full));
                        sprintf_s(key, "muzzle_flash.%zu", wi);
                        GetPrivateProfileStringA(s, key, flashDefault, fb, sizeof(fb), full);
                        for (char* ch = fb; *ch; ++ch) *ch = static_cast<char>(toupper(static_cast<unsigned char>(*ch)));
                        c.muzzleFlash.push_back(*fb ? Hash32(fb) : 0);
                        sprintf_s(key, "firemode.%zu", wi);
                        GetPrivateProfileStringA(s, key, "", fb, sizeof(fb), full);
                        c.fmOverride.push_back(fb);
                        sprintf_s(key, "firemode_explosion.%zu", wi);
                        GetPrivateProfileStringA(s, key, "", fb, sizeof(fb), full);
                        c.fmExplosion.push_back(fb);
                        sprintf_s(key, "firemode_bullet.%zu", wi);
                        GetPrivateProfileStringA(s, key, "", fb, sizeof(fb), full);
                        c.fmBullet.push_back(fb);
                        sprintf_s(key, "firemode_effect.%zu", wi);
                        GetPrivateProfileStringA(s, key, "", fb, sizeof(fb), full);
                        c.fmEffect.push_back(fb);
                    }
                    c.gunnerCamera = IniF(full, s, "gunner_camera", 0) != 0;
                    c.camBack = IniF(full, s, "gunner_cam_back", 1.6f);
                    c.camUp = IniF(full, s, "gunner_cam_up", 0.45f);
                    c.camSide = IniF(full, s, "gunner_cam_side", 0.0f);
                    c.zoomBack = IniF(full, s, "gunner_zoom_back", 0.7f);
                    c.zoomFov = IniF(full, s, "gunner_zoom_fov", -25.0f);
                    c.camSmooth = IniF(full, s, "gunner_cam_smooth", 12.0f);
                }
                char ex[1024];
                GetPrivateProfileStringA(s, "explosions", "", ex, sizeof(ex), full);
                for (char* t = strtok(ex, ","); t; t = strtok(nullptr, ",")) {
                    while (*t == ' ') ++t;
                    std::string n(t);
                    while (!n.empty() && (n.back() == ' ' || n.back() == '\t')) n.pop_back();
                    if (!n.empty()) gExplosions.push_back(n);
                }
                Log("vehweapon: [%s] %zu weapon(s), turret bone %d, gun bone %d, mg bone %d, cycle key %#x", s, c.weapons.size(), c.turret.bone, c.gun.bone, c.mg.bone, c.cycleKey);
                gCfg.push_back(std::move(c));
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    // ---- engine object access (layouts in the header comment)
    template <typename T> static T Rd(const void* p, size_t o) { return *reinterpret_cast<const T*>(reinterpret_cast<const uint8_t*>(p) + o); }

    static void* LocalPlayer() { return *reinterpret_cast<void**>(Base() + kLocalPlayer); }

    static void* TargetOf(void* so, uint32_t type, bool* mapped = nullptr)
    {
        if (mapped) *mapped = false;
        if (!so) return nullptr;
        uint16_t flags = Rd<uint16_t>(so, 0x4C);
        void* comp = nullptr;
        if (flags & 0xC000) { // character / vehicle: component slot 20
            uint8_t* arr = Rd<uint8_t*>(so, 0x68);
            if (arr) comp = *reinterpret_cast<void**>(arr + 0x140);
        } else {
            uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kTargetingCompUid);
            if (uid != 0xFFFFFFFF) comp = gGetComp(so, uid);
        }
        if (!comp) return nullptr;
        using V_t = void*(__fastcall*)(void*);
        void* ts = (*reinterpret_cast<V_t**>(comp))[0x78 / 8](comp);
        if (!ts) return nullptr;
        uint8_t* map = Rd<uint8_t*>(ts, 0x60);
        uint8_t* ents = Rd<uint8_t*>(ts, 0x58);
        if (!map || !ents) return nullptr;
        uint8_t i = map[8 + type];
        if (mapped) *mapped = i != 0;
        return i ? *reinterpret_cast<void**>(ents + i * 0x38 + 0x28) : nullptr;
    }

    void* IncheonEquippedWeapon(void* actor)
    {
        return TargetOf(actor, 0x11); // eTARGET_TYPE_EQUIPPED
    }

    static bool WorldPos(void* so, float* p)
    {
        uint8_t* tn = so ? Rd<uint8_t*>(so, kSimObjectTransform) : nullptr;
        if (!tn) return false;
        const float* m = reinterpret_cast<const float*>(tn + kTransformWorld);
        p[0] = m[12]; p[1] = m[13]; p[2] = m[14];
        return true;
    }

    // the player's role in vehicle `so`: the vehicle's own targeting slots
    // eTARGET_TYPE_VEHICLE_DRIVER (4) .. VEHICLE_PASSENGER4 (8) (SDK enum order) name its
    // occupants [I: vehicles map these slots]; if the vehicle maps none of them, fall back to the
    // player's eTARGET_TYPE_VEHICLE + being inside the occupant box (that target outlives the
    // ride, which made the tank's turret follow the camera with nobody inside).
    // vehicle model-space point -> world
    static bool ModelToWorld(void* so, const float* lp, float* w)
    {
        uint8_t* tn = so ? Rd<uint8_t*>(so, kSimObjectTransform) : nullptr;
        if (!tn) return false;
        const float* m = reinterpret_cast<const float*>(tn + kTransformWorld);
        for (int k = 0; k < 3; ++k) w[k] = m[12 + k] + lp[0] * m[k] + lp[1] * m[4 + k] + lp[2] * m[8 + k];
        return true;
    }
    bool PlayIncheonActorAnimation(void* actor, uint32_t clip, float blend, bool loop)
    {
        static constexpr Func kPlayAnimation = {"Creature::PlayAnimation", 0, 0x3AC5C0,
            "48 8B C4 57 48 81 EC B0 00 00 00 48 C7 40 88 FE FF FF"};
        using Play = void*(__fastcall*)(void*, const uint32_t*, int, float, float, float, bool, int&);
        static const auto play = reinterpret_cast<Play>(Resolve(kPlayAnimation));
        auto* anim = actor && gAnimComp ? gAnimComp(actor) : nullptr;
        auto* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        if (!play || !creature || !Rd<void*>(creature, 0x1E8)) return false;
        int result = 0;
        auto* node = play(creature, &clip, loop ? 1 : 0, 0.f, -1.f, blend, false, result);
        return node && Rd<void*>(node, 0xC0);
    }

    static void* VehiclePose(void* so)
    {
        void* anim = so && gAnimComp ? gAnimComp(so) : nullptr;
        uint8_t* creature = anim ? Rd<uint8_t*>(anim, 0x98) : nullptr;
        if (!creature) return nullptr;
        void* pose = creature + 0xF0;
        return Rd<void*>(pose, 0xF8) ? pose : nullptr;
    }

    // The player's role in vehicle `so`: -1 none, 0 driver, 1..4 passenger.
    // Round 2: the vehicle's own role slots (eTARGET_TYPE_VEHICLE_DRIVER 4 .. PASSENGER4 8) are not
    // mapped on vehicles, and the box fallback fired while the player merely stood next to the
    // tank. Now: the player's eTARGET_TYPE_VEHICLE must be this vehicle AND either the loader
    // mounted him (gunner) or his origin is within seat_radius of the driver seat bone (the
    // occupant's Sync01 sits on it; standing outside is >= 1 m away).
    static int RoleOf(void* so, void* player, const Cfg& c, State* st)
    {
        if (!so || !player) return -1;
        for (int r = 0; r < 5; ++r) {
            bool m = false;
            void* t = TargetOf(so, 4 + r, &m);
            if (m && t == player) return r;
        }
        if (TargetOf(player, kTargetVehicle) != so) return -1;
        if (st && st->mounted) return st->mountedRole;
        int sb = c.seatBones[0] >= 0 ? c.seatBones[0] : 48; // C_SeatSync01 in the 625MHC01-derived rigs
        void* pose = VehiclePose(so);
        QsTransform* seat = pose && gGetLS ? gGetLS(pose, sb) : nullptr;
        float sw[3], pw[3];
        if (!seat || !ModelToWorld(so, seat->t, sw) || !WorldPos(player, pw)) return -1;
        float d2 = 0;
        for (int k = 0; k < 3; ++k) d2 += (pw[k] - sw[k]) * (pw[k] - sw[k]);
        return d2 <= c.seatRadius * c.seatRadius ? 0 : -1;
    }

    // vehicle SimObject -> index into gCfg (or -1), via its PropertySet's SDMOD_VehWeapon symbol
    static int RegisteredVehicleConfig(void* so);
    static int CfgOf(void* so, int configHint = -1)
    {
        if (!so || gCfg.empty()) return -1;
        uint8_t* sop = Rd<uint8_t*>(so, 0x50); // SceneObjectProperties
        void* props = sop ? Rd<void*>(sop, 0x98) : nullptr;
        void* wprops = sop ? Rd<void*>(sop, 0x90) : nullptr;
        if (configHint < 0) configHint = RegisteredVehicleConfig(so);
        for (auto& s : gState)
            if (s.so == so && s.props == (props ? props : wprops) && (configHint < 0 || s.cfg == configHint))
                return s.cfg;
        int found = configHint;
        for (void* ps : { props, wprops }) {
            if (!ps || found >= 0) continue;
            qSymbol* v = gGetSymbol(ps, gIdName, 1);
            if (!v) continue;
            for (size_t i = 0; i < gCfg.size(); ++i)
                if (gCfg[i].idUid == v->mUID) found = (int)i;
        }
        if (gState.size() > 1024) { // forget non-mod vehicles (pointers get reused)
            std::vector<State> keep;
            for (auto& s : gState)
                if (s.cfg >= 0) keep.push_back(s);
            gState.swap(keep);
        }
        State st;
        st.so = so;
        st.props = props ? props : wprops;
        st.cfg = found;
        for (auto& s : gState)
            if (s.so == so) { s = st; goto done; }
        gState.push_back(st);
    done:
        if (found >= 0) Log("vehweapon: vehicle %p is [vehweapon.%s]", so, gCfg[found].id.c_str());
        return found;
    }
    static State* StateOf(void* so)
    {
        for (auto& s : gState)
            if (s.so == so) return &s;
        return nullptr;
    }

    // ---- 1. weapon substitution
    static void* __fastcall HookCreate(void* ctx, const qSymbol* set, const qMatrix44* xf, const uint32_t* prio)
    {
        if (set && set->mUID == kVehicleMountedSet && ctx) {
            void* actor = Rd<void*>(ctx, 0x10);
            void* player = LocalPlayer();
            const qSymbol* pick = nullptr;
            std::string id, wname;
            if (actor && actor == player) {
                Guard g; // released before the engine call (SpawnObject may run other hooks)
                void* veh = TargetOf(player, kTargetVehicle);
                int c = CfgOf(veh);
                if (c >= 0 && !gCfg[c].driverFires && RoleOf(veh, player, gCfg[c], StateOf(veh)) == 0) {
                    Log("vehweapon: [%s] the driver does not get the mounted gun (driver_fires=0; gunner mode fires it)", gCfg[c].id.c_str());
                    return nullptr; // ObjectCreateTask::Begin skips the assignment on null [N 0x2F0866]
                }
                if (c >= 0 && !gCfg[c].weaponSyms.empty()) {
                    Cfg& cf = gCfg[c];
                    int i = cf.current % (int)cf.weaponSyms.size();
                    pick = &cf.weaponSyms[i]; // gCfg never reallocates after LoadConfig
                    id = cf.id;
                    wname = cf.weapons[i];
                }
            }
            if (pick) {
                Log("vehweapon: [%s] mounted weapon -> %s", id.c_str(), wname.c_str());
                void* r = gCreate(ctx, pick, xf, prio);
                if (r) return r;
                Log("vehweapon: %s could not be created (XML not loaded?); stock weapon used", wname.c_str());
            }
        }
        return gCreate(ctx, set, xf, prio);
    }

    // ---- 2. turret driving
    static const float kDeg = 3.14159265f / 180.0f;
    static float Wrap(float a)
    {
        while (a > 3.14159265f) a -= 6.2831853f;
        while (a < -3.14159265f) a += 6.2831853f;
        return a;
    }
    static float Slew(float cur, float want, float maxStep)
    {
        float d = Wrap(want - cur);
        if (d > maxStep) d = maxStep;
        if (d < -maxStep) d = -maxStep;
        return Wrap(cur + d);
    }
    static float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
    static void QMul(const float* a, const float* b, float* o)
    {
        float r[4] = { a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                       a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2] };
        memcpy(o, r, sizeof(r));
    }

    struct Frame { float r[4][3]; };
    // world point -> vehicle frame (rows normalised; translation row 3)
    static void ToLocal(const Frame& f, const float* w, float* l)
    {
        float d[3] = { w[0] - f.r[3][0], w[1] - f.r[3][1], w[2] - f.r[3][2] };
        for (int k = 0; k < 3; ++k) l[k] = d[0] * f.r[k][0] + d[1] * f.r[k][1] + d[2] * f.r[k][2];
    }

    static void SetBone(void* pose, int bone, const float* t, const float* q)
    {
        QsTransform x;
        memcpy(x.t, t, 12);
        x.t[3] = 0;
        memcpy(x.q, q, 16);
        x.s[0] = x.s[1] = x.s[2] = x.s[3] = 1.0f;
        gSetLS(pose, bone, &x);
    }

    static void Drive(void* so, Cfg& c, State& st, float dt, bool track)
    {
        if (!track && st.atRest && st.gunnerRole < 0) return; // nothing to aim, nothing to restore
        void* anim = gAnimComp(so);
        if (!anim) return;
        uint8_t* creature = Rd<uint8_t*>(anim, 0x98);
        if (!creature) return;
        void* pose = creature + 0xF0;
        if (!Rd<void*>(pose, 0xF8)) return; // hkaPose not built yet
        uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
        uint8_t* dir = gDirector ? gDirector() : nullptr;
        uint8_t* camc = dir ? Rd<uint8_t*>(dir, 0x50) : nullptr;
        if (!tn || !camc) return;
        const float* wm = reinterpret_cast<const float*>(tn + kTransformWorld);
        Frame f;
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 3; ++k) f.r[r][k] = wm[r * 4 + k];
        for (int r = 0; r < 3; ++r) {
            float n = sqrtf(f.r[r][0] * f.r[r][0] + f.r[r][1] * f.r[r][1] + f.r[r][2] * f.r[r][2]);
            if (n < 1e-6f) return;
            for (int k = 0; k < 3; ++k) f.r[r][k] /= n;
        }
        const float* cm = reinterpret_cast<const float*>(camc + 0x50 + 0x80); // Camera::mTransformation
        float aim[3] = { cm[12] - cm[8] * c.aimDistance, cm[13] - cm[9] * c.aimDistance, cm[14] - cm[10] * c.aimDistance };
        if (st.npcGunner && st.hostileGunner) {
            memcpy(aim, st.npcAim, sizeof(aim));
        } else if (c.gunnerCamera && st.gunner) {
            // round 5: the render camera is ours while manned (section 6), so the aim comes from
            // the chase camera component's own state: mEyeCurr +0x2B4 / mLookCurr +0x2C0
            const float* eye = reinterpret_cast<const float*>(camc + 0x2B4);
            const float* look = reinterpret_cast<const float*>(camc + 0x2C0);
            float d[3] = { look[0] - eye[0], look[1] - eye[1], look[2] - eye[2] };
            float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (n > 1e-3f)
                for (int k = 0; k < 3; ++k) aim[k] = eye[k] + d[k] / n * c.aimDistance;
        }
        float al[3];
        ToLocal(f, aim, al); // aim point in the vehicle's model space
        if (dt < 0 || dt > 0.1f) dt = 0.033f;
        if (!track) {
            // nobody aiming: return to the rest pose (straight ahead, level), then stop writing
            al[0] = 1000; al[1] = 0; al[2] = c.gun.bone >= 0 ? c.gun.pivot[2] : c.turret.pivot[2];
        }

        // turret yaw about its pivot
        const float* tp = c.turret.pivot;
        float yawWant = atan2f(al[1] - tp[1], al[0] - tp[0]);
        yawWant = Clamp(yawWant, c.turret.ymin * kDeg, c.turret.ymax * kDeg);
        if (st.gunner) yawWant = Clamp(yawWant, c.gunnerYawMin * kDeg, c.gunnerYawMax * kDeg);
        if (st.npcGunner && c.gunnerSeat) {
            const float arc = c.npcGunnerHalfArc * kDeg;
            yawWant = Clamp(yawWant, -arc, arc);
            st.yaw = Clamp(st.yaw, -arc, arc);
        }
        if (!st.npcGunnerDead) st.yaw = Slew(st.yaw, yawWant, c.turret.speed * kDeg * dt);
        AudioTurretAngle(c.id.c_str(), so, st.yaw, dt); // turret traverse loop (audio.cc)
        float qy[4] = { 0, 0, sinf(st.yaw * 0.5f), cosf(st.yaw * 0.5f) };
        if (c.turret.bone >= 0) SetBone(pose, c.turret.bone, tp, qy);

        // gun: rides the turret yaw, elevates about its own pivot, recoils along the barrel
        if (c.gun.bone >= 0) {
            const float* gp = c.gun.pivot;
            float cy = cosf(st.yaw), sy = sinf(st.yaw);
            float rel[3] = { gp[0] - tp[0], gp[1] - tp[1], gp[2] - tp[2] };
            float g[3] = { tp[0] + cy * rel[0] - sy * rel[1], tp[1] + sy * rel[0] + cy * rel[1], tp[2] + rel[2] };
            float d[3] = { al[0] - g[0], al[1] - g[1], al[2] - g[2] };
            float pitchWant = track ? Clamp(atan2f(d[2], sqrtf(d[0] * d[0] + d[1] * d[1])), c.gun.pmin * kDeg, c.gun.pmax * kDeg) : 0.0f;
            if (!st.npcGunnerDead) st.pitch = Slew(st.pitch, pitchWant, c.gun.speed * kDeg * dt);
            // The barrel sweeps just above the windscreen. Enforce clearance using the actual
            // turret heading so a fast sweep cannot carry a depressed barrel into the glass.
            const float arc = c.windshieldHalfArc * kDeg;
            if (st.gunner && fabsf(st.yaw) < arc) {
                float blend = Clamp((arc - fabsf(st.yaw)) / (10 * kDeg), 0, 1);
                float minimum = (c.gun.pmin + blend * (c.windshieldPitchMin - c.gun.pmin)) * kDeg;
                if (st.pitch < minimum) st.pitch = minimum;
            }
            float qp[4] = { 0, sinf(-st.pitch * 0.5f), 0, cosf(-st.pitch * 0.5f) };
            float q[4];
            QMul(qy, qp, q);
            // recoil: kick back on the fire key edge (visual only; cadence = recoil_cooldown)
            bool fire = track && !st.npcGunner && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            st.cooldown -= dt;
            if (c.recoil > 0 && fire && !st.fireWas && st.cooldown <= 0 && c.current % (int)(c.weapons.empty() ? 1 : c.weapons.size()) == c.recoilWeapon) {
                st.recoilT = 0;
                st.cooldown = c.recoilCooldown;
            }
            st.fireWas = fire;
            float back = 0;
            if (st.recoilT < c.recoilTime) {
                float u = st.recoilT / c.recoilTime; // fast kick, slower return
                back = c.recoil * (u < 0.15f ? u / 0.15f : 1.0f - (u - 0.15f) / 0.85f);
                st.recoilT += dt;
            }
            float cp = cosf(st.pitch), sp = sinf(st.pitch);
            float fwd[3] = { cy * cp, sy * cp, sp };
            float t[3] = { g[0] - fwd[0] * back, g[1] - fwd[1] * back, g[2] - fwd[2] * back };
            SetBone(pose, c.gun.bone, t, q);
        }

        // hull MG: own cone, independent of the turret
        if (c.mg.bone >= 0) {
            const float* mp = c.mg.pivot;
            float d[3] = { al[0] - mp[0], al[1] - mp[1], al[2] - mp[2] };
            float yw = Clamp(atan2f(d[1], d[0]), c.mg.ymin * kDeg, c.mg.ymax * kDeg);
            float pw = Clamp(atan2f(d[2], sqrtf(d[0] * d[0] + d[1] * d[1])), c.mg.pmin * kDeg, c.mg.pmax * kDeg);
            if (!track) yw = pw = 0;
            st.mgYaw = Slew(st.mgYaw, yw, c.mg.speed * kDeg * dt);
            st.mgPitch = Slew(st.mgPitch, pw, c.mg.speed * kDeg * dt);
            float a[4] = { 0, 0, sinf(st.mgYaw * 0.5f), cosf(st.mgYaw * 0.5f) };
            float b[4] = { 0, sinf(-st.mgPitch * 0.5f), 0, cosf(-st.mgPitch * 0.5f) };
            float q[4];
            QMul(a, b, q);
            SetBone(pose, c.mg.bone, mp, q);
        }

        // gunner mode: the passenger's seat sync bone (his Sync01 attachment) is moved to the gun
        // and turns with it, so he stays behind the MG while it traverses. His pose stays the
        // stock passenger / drive-by pose (SD has no standing-ride clip), raised to gun height.
        int want = (st.gunner && st.role > 0 && c.seatBones[st.role] >= 0) ? st.role : -1;
        if (st.gunnerRole >= 0 && st.gunnerRole != want) {
            int b = c.seatBones[st.gunnerRole];
            if (st.haveRest[st.gunnerRole]) gSetLS(pose, b, &st.rest[st.gunnerRole]);
            st.gunnerRole = -1;
        }
        if (want >= 0) {
            int b = c.seatBones[want];
            if (!st.haveRest[want]) {
                QsTransform* r = gGetLS(pose, b);
                if (r) { st.rest[want] = *r; st.haveRest[want] = true; }
            }
            const float* tp2 = c.turret.pivot;
            float cy = cosf(st.yaw), sy = sinf(st.yaw);
            float rel[3] = { c.gunnerPos[0] - tp2[0], c.gunnerPos[1] - tp2[1], c.gunnerPos[2] - tp2[2] };
            float t[3] = { tp2[0] + cy * rel[0] - sy * rel[1], tp2[1] + sy * rel[0] + cy * rel[1], tp2[2] + rel[2] };
            float q[4], q0[4] = { 0, 0, 0, 1 };
            if (c.gunnerRotSet) memcpy(q0, c.gunnerRot, 16);
            else if (st.haveRest[want]) memcpy(q0, st.rest[want].q, 16);
            QMul(qy, q0, q);
            SetBone(pose, b, t, q);
            st.gunnerRole = want;
        }
        float eps = 0.002f;
        st.atRest = !track && fabsf(st.yaw) < eps && fabsf(st.pitch) < eps && fabsf(st.mgYaw) < eps && fabsf(st.mgPitch) < eps && st.recoilT >= c.recoilTime;
    }

    // ---- 3. mod explosion types (crash fix 2026-11-30: shooting with the tank cannon crashed at
    // GOG 0x449DC2 = [null + 8]). The explosion ctor 0x449C20 looks the ExplosionType symbol up in
    // ExplosionTypeInfo[34] at 0x2403430 (filled at physics init 0x469420 from
    // object-manifest.archetypes.subfolders.physical.explosion = 16 stock types; scan stops at the
    // first empty slot) and dereferences the result without a check. A mod explosion set is not
    // in that list -> null. Fix: append mod types to the table the way 0x469420 builds its entries
    // (pool 0x216B300 alloc 0xC0 "ExplosionTypeInfo", ctor 0x44A1B0, init 0x469770(info, set));
    // the table teardown 0x4760D0 frees them with the same pool. Guard: an explosion whose type is
    // still unknown is created as object-physical-explosion-basic instead of crashing.
    static int FindExplosion(uint32_t uid)
    {
        void** tab = reinterpret_cast<void**>(Base() + kExplTable);
        for (int i = 0; i < kExplSlots && tab[i]; ++i)
            if (*reinterpret_cast<uint32_t*>(tab[i]) == uid) return i;
        return -1;
    }
    static void RegisterExplosions()
    {
        if (gExplosions.empty() || !gPoolAlloc || !gExplTypeCtor || !gExplTypeInit || !gPropFromSym) return;
        if (!*reinterpret_cast<uint8_t*>(Base() + kExplTableInit)) return;
        void** tab = reinterpret_cast<void**>(Base() + kExplTable);
        for (auto& n : gExplosions) {
            qSymbol sym{ Hash32(n.c_str()) };
            if (FindExplosion(sym.mUID) >= 0) continue;
            int slot = 0;
            while (slot < kExplSlots && tab[slot]) ++slot;
            if (slot >= kExplSlots) return;
            void* props = gPropFromSym(&sym);
            if (!props) continue; // XML not loaded yet; retried next frame
            void* info = gPoolAlloc(reinterpret_cast<void*>(Base() + kExplPool), 0xC0, "ExplosionTypeInfo", 0, 1);
            if (!info) return;
            gExplTypeCtor(info);
            gExplTypeInit(info, props);
            tab[slot] = info;
            Log("vehweapon: explosion type %s registered in slot %d", n.c_str(), slot);
        }
    }
    static uint32_t gFallbackExplosion;
    static void* __fastcall HookExplosionCtor(void* self, void* a, const uint32_t* type, void* b, void* c, uint64_t d, uint64_t e)
    {
        if (type && FindExplosion(*type) < 0 && FindExplosion(gFallbackExplosion) >= 0) {
            static int warned;
            if (warned++ < 8) Log("vehweapon: explosion type %08X not registered; using object-physical-explosion-basic", *type);
            type = &gFallbackExplosion;
        }
        if (a) {
            const float* ep = reinterpret_cast<const float*>(a);
            if (std::isfinite(ep[0]) && std::isfinite(ep[1]) && std::isfinite(ep[2]))
                InfantryAIOnExplosion(ep);
        }
        return gExplCtor(self, a, type, b, c, d, e);
    }

    // ---- 4. standing gunner (2026-11-30): the pose table is written onto the gunner's own
    // skeleton (local transforms via SetQsTransformLS, like the vehicle bones), interpolated by
    // the MG elevation. It has to land after the gunner's animation pose and before skinning;
    // the vehicle visual update 0x69A650 is the point where our vehicle-bone writes are already
    // proven visible, so the gunner is written there too [I for the character pose order].
    static void WriteGunnerPose(void* character, const Cfg& c, float pitchRad, float slump = 0.f)
    {
        if (!c.posePitches || !character || !Rd<void*>(character, 0x68)) return;
        void* anim = gAnimComp(character);
        uint8_t* creature = anim ? Rd<uint8_t*>(anim, 0x98) : nullptr;
        if (!creature) return;
        void* pose = creature + 0xF0;
        if (!Rd<void*>(pose, 0xF8)) return;
        auto* rig = Rd<void*>(creature, 0x1E0);
        const int neck = slump > 0 && rig && gRigBoneIndex ? gRigBoneIndex(rig, Hash32("BIP01 NECK")) : -1;
        float x = (pitchRad / kDeg - c.posePitchMin) / c.posePitchStep;
        if (x < 0) x = 0;
        if (x > c.posePitches - 1) x = (float)(c.posePitches - 1);
        int a = (int)x, b = a + 1 < c.posePitches ? a + 1 : a;
        float w = x - a;
        size_t nb = c.poseBones.size();
        for (size_t i = 0; i < nb; ++i) {
            const float* pa = &c.poseData[(size_t(a) * nb + i) * 7];
            const float* pb = &c.poseData[(size_t(b) * nb + i) * 7];
            float t[3], q[4];
            for (int k = 0; k < 3; ++k) t[k] = pa[k] + (pb[k] - pa[k]) * w;
            float sgn = (pa[3] * pb[3] + pa[4] * pb[4] + pa[5] * pb[5] + pa[6] * pb[6]) < 0 ? -1.0f : 1.0f;
            float n = 0;
            for (int k = 0; k < 4; ++k) { q[k] = pa[3 + k] + (sgn * pb[3 + k] - pa[3 + k]) * w; n += q[k] * q[k]; }
            n = n > 1e-12f ? 1.0f / sqrtf(n) : 1.0f;
            for (int k = 0; k < 4; ++k) q[k] *= n;
            if (static_cast<int>(c.poseBones[i]) == neck) {
                // Let the head drop over the mount while the arms retain their grip.
                const float halfAngle = -0.38f * slump;
                const float drop[] = {0.f, sinf(halfAngle), 0.f, cosf(halfAngle)};
                QMul(q, drop, q);
            }
            SetBone(pose, (int)c.poseBones[i], t, q);
        }
    }

    // ---- 5. HUD prompt + immediate weapon switch (round 4)
    // Prompt priority (round 6: at the MG post the stock pickup prompt of a nearby item took the
    // same ActionButton widget every frame). While our prompt is up (renewed each frame, expires
    // after 0.3 s), other Show calls are answered with our caption and other Hide calls ignored.
    static const char* gForceCaption;
    static const char* gForceMode;
    static int gForceButton;
    static ULONGLONG gForceUntil;
    static thread_local int tOwnPrompt;
    static void __fastcall HookActionShow(void* widget, const char* caption, int button, const char* mode)
    {
        if (!tOwnPrompt && gForceCaption && GetTickCount64() < gForceUntil) {
            gShowOrig(widget, gForceCaption, gForceButton, gForceMode);
            return;
        }
        gShowOrig(widget, caption, button, mode);
    }
    static void __fastcall HookActionHide(void* widget)
    {
        if (!tOwnPrompt && gForceCaption && GetTickCount64() < gForceUntil) return;
        gHideOrig(widget);
    }
    static void Prompt(void* owner, const char* caption, int button, const char* mode)
    {
        void* w = *reinterpret_cast<void**>(Base() + kActionWidget);
        if (!w || !gActionShow || button <= 0) return;
        gForceCaption = caption;
        gForceMode = mode ? mode : "";
        gForceButton = button;
        gForceUntil = GetTickCount64() + 300;
        ++tOwnPrompt;
        gActionShow(w, caption, button, mode ? mode : "");
        --tOwnPrompt;
        gPromptOwner = owner;
    }
    static void PromptOff(void* owner)
    {
        if (gPromptOwner != owner || gPromptTimer > 0) return;
        gForceCaption = nullptr;
        gForceUntil = 0;
        void* w = *reinterpret_cast<void**>(Base() + kActionWidget);
        ++tOwnPrompt;
        if (w && gActionHide) gActionHide(w);
        --tOwnPrompt;
        gPromptOwner = nullptr;
    }
    // The mounted gun the player holds (eTARGET_TYPE_EQUIPPED, where the TwinAuto bank assigns
    // it): its SimObjectWeaponPropertiesComponent keeps the WeaponTypeInfo* at +0xB0 (GunComponent
    // reads weaponProps+0xAC fire mode, +0xB0 type info, info+8+mode*8 FireModeInfo [N 0x54F91E]).
    // WeaponTypeInfo = 0x18-byte entries of the table 0x240EEC0 ({u32 set name uid, u32 modes,
    // FireModeInfo* [2]}, InitFromPropertySet 0x538F70). Switching = pointing +0xB0 at the other
    // set's entry: rate, damage, tracer, explosion change at once (model / sound stay).
    static bool SwapMountedWeapon(void* player, const Cfg& c, int to)
    {
        void* gun = TargetOf(player, 0x11);
        if (!gun || to < 0 || to >= (int)c.weaponSyms.size()) return false;
        auto* want = FindRegisteredWeaponType(c.weaponSyms[to].mUID);
        if (!want) return false;
        uint32_t cnt = Rd<uint32_t>(gun, 0x60);
        uint8_t* arr = Rd<uint8_t*>(gun, 0x68);
        for (uint32_t k = 0; arr && k < cnt && k < 64; ++k) {
            uint8_t* comp = *reinterpret_cast<uint8_t**>(arr + k * 0x10);
            if (!comp) continue;
            uint8_t* cur = Rd<uint8_t*>(comp, 0xB0);
            if (IsRegisteredWeaponType(cur)) {
                if (Rd<uint32_t>(comp, 0xAC) >= Rd<uint32_t>(want, 4)) *reinterpret_cast<uint32_t*>(comp + 0xAC) = 0;
                *reinterpret_cast<uint8_t**>(comp + 0xB0) = want;
                return true;
            }
        }
        return false;
    }

    // ---- 6. gunner camera + zoom (round 5): the render camera (Camera at +0x50 of the current
    // camera component: mTransformation +0x80, mView +0x40, view direction = -row 2, mFOVOffset +0)
    // is placed behind the MG and follows its yaw / pitch smoothly (so it stays inside the
    // gunner arc); right mouse moves it closer and narrows the view. Written after the vehicle
    // visual update; [I] that no later camera update in the same frame rewrites them.
    static void WriteCameraView(uint8_t* camera, const float* eye, const float* look, const float* upw)
    {
        float* cam = reinterpret_cast<float*>(camera + 0x50);
        float fw[3] = { look[0] - eye[0], look[1] - eye[1], look[2] - eye[2] };
        float n = sqrtf(fw[0] * fw[0] + fw[1] * fw[1] + fw[2] * fw[2]);
        if (n < 1e-4f) return;
        for (int i = 0; i < 3; ++i) fw[i] /= n;
        float r2[3] = { -fw[0], -fw[1], -fw[2] };
        float r0[3] = { upw[1] * r2[2] - upw[2] * r2[1], upw[2] * r2[0] - upw[0] * r2[2], upw[0] * r2[1] - upw[1] * r2[0] };
        float l0 = sqrtf(r0[0] * r0[0] + r0[1] * r0[1] + r0[2] * r0[2]);
        if (l0 < 1e-4f) return;
        for (int i = 0; i < 3; ++i) r0[i] /= l0;
        float r1[3] = { r2[1] * r0[2] - r2[2] * r0[1], r2[2] * r0[0] - r2[0] * r0[2], r2[0] * r0[1] - r2[1] * r0[0] };
        float* T = cam + 0x80 / 4;
        float* V = cam + 0x40 / 4;
        const float* rows[3] = { r0, r1, r2 };
        for (int r = 0; r < 3; ++r) {
            for (int i = 0; i < 3; ++i) T[r * 4 + i] = rows[r][i];
            T[r * 4 + 3] = 0;
        }
        for (int i = 0; i < 3; ++i) T[12 + i] = eye[i];
        T[15] = 1;
        for (int r = 0; r < 3; ++r) {
            for (int i = 0; i < 3; ++i) V[r * 4 + i] = rows[i][r];
            V[r * 4 + 3] = 0;
        }
        for (int i = 0; i < 3; ++i) V[12 + i] = -(eye[0] * rows[i][0] + eye[1] * rows[i][1] + eye[2] * rows[i][2]);
        V[15] = 1;
    }

    static void GunnerCamera(uint8_t* camc, void* so, const Cfg& c, State& st, float dt)
    {
        uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
        if (!camc || !tn) return;
        const float* m = reinterpret_cast<const float*>(tn + kTransformWorld);
        if (!st.camInit) { st.camYaw = st.yaw; st.camPitch = st.pitch; st.camInit = true; }
        float k = 1.0f - expf(-c.camSmooth * dt);
        st.camYaw = Wrap(st.camYaw + Wrap(st.yaw - st.camYaw) * k);
        st.camPitch += (st.pitch - st.camPitch) * k;
        bool zoom = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        float back = zoom ? c.zoomBack : c.camBack;
        float cy = cosf(st.camYaw), sy = sinf(st.camYaw), cp = cosf(st.camPitch), sp = sinf(st.camPitch);
        float f[3] = { cy * cp, sy * cp, sp };
        float side[3] = { -sy, cy, 0 };
        const float* pv = c.gun.bone >= 0 ? c.gun.pivot : c.turret.pivot;
        float eyeL[3], lookL[3];
        for (int i = 0; i < 3; ++i) {
            eyeL[i] = pv[i] - f[i] * back + side[i] * c.camSide;
            lookL[i] = pv[i] + f[i] * 30.0f;
        }
        eyeL[2] += c.camUp;
        float eye[3], look[3];
        if (!ModelToWorld(so, eyeL, eye) || !ModelToWorld(so, lookL, look)) return;
        WriteCameraView(camc, eye, look, m + 8);
    }

    static void* OccupiedVehicle(void* ch);

    static State* MountedGunner()
    {
        auto* player = LocalPlayer();
        if (!player) return nullptr;
        State* st = StateOf(TargetOf(player, kTargetVehicle));
        return st && st->cfg >= 0 && st->mounted && st->gunner && st->role > 0 ? st : nullptr;
    }

    static void UpdateGunnerCamera(void* camera, float dt, MoverUpdate_t original)
    {
        // The engine reads the zoom offset while updating projection. Restore it before
        // returning control to the stock camera, including when a different camera takes over.
        static void* zoomCamera;
        static float savedFov;
        {
            Guard guard;
            if (zoomCamera == camera) {
                *reinterpret_cast<float*>(static_cast<uint8_t*>(camera) + 0x50) = savedFov;
                zoomCamera = nullptr;
            }
            uint8_t* dir = gDirector ? gDirector() : nullptr;
            State* st = dir && Rd<void*>(dir, 0x50) == camera ? MountedGunner() : nullptr;
            if (st && gCfg[st->cfg].gunnerCamera && (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) {
                auto* fov = reinterpret_cast<float*>(static_cast<uint8_t*>(camera) + 0x50);
                savedFov = *fov;
                *fov = savedFov + gCfg[st->cfg].zoomFov;
                zoomCamera = camera;
            }
        }
        original(camera, dt);
        Guard guard;
        uint8_t* dir = gDirector ? gDirector() : nullptr;
        if (!dir || Rd<void*>(dir, 0x50) != camera) return;
        auto* st = MountedGunner();
        if (!st || !gCfg[st->cfg].gunnerCamera) return;
        GunnerCamera(static_cast<uint8_t*>(camera), st->so, gCfg[st->cfg], *st,
            (dt > 0.0f && dt < 0.2f) ? dt : 0.033f);
    }

    using DesiredCamera = void(__fastcall*)(void*, float, const float*, const float*, const float*, bool, float*, float*);
    static DesiredCamera gDesiredCamera;
    using CameraProjection = void(__fastcall*)(void*, float, float, float, float, float, float, bool);
    static CameraProjection gCameraProjection;
    static thread_local void* gCargoChaseCamera;
    static thread_local void* gCargoChaseVehicle;

    static void __fastcall HookIncheonCameraProjection(void* camera, float fov, float aspect, float nearPlane,
        float farPlane, float xOffset, float yOffset, bool applyFovOffset)
    {
        auto* director = IncheonWeatherEnabled() && gDirector ? gDirector() : nullptr;
        const auto* active = director ? Rd<const uint8_t*>(director, 0x50) : nullptr;
        if (active && camera == active + 0x50) {
            // Convex hull of the expanded 10x Wolmi-do island coast (X in [-1660, -710], Y in [-1415, -774])
            constexpr float coast[][2] = {
                {-1660,-1165}, {-1635,-1265}, {-1570,-1335}, {-1465,-1360}, {-1120,-1392}, {-835,-1415},
                {-765,-1410}, {-722,-1350}, {-710,-1250}, {-735,-945}, {-752,-878}, {-854,-786},
                {-866,-774}, {-1060,-782}, {-1275,-812}, {-1610,-985}, {-1658,-1060}
            };
            const auto* view = reinterpret_cast<const float*>(static_cast<const uint8_t*>(camera) + 0x80);
            const float x = view[12], y = view[13];
            const float fx = -view[8], fy = -view[9];
            // Aberdeen / Hong Kong sits strictly NE (+X, +Y) across the strait; cap far plane
            // tighter whenever the view frustum can glimpse the NE skyline while keeping all of
            // Wolmi-do crisp inside the winter fog.
            const float maxHorizon = (fx > -0.15f && fy > -0.15f) ? 285.f : 1150.f;
            float horizon = maxHorizon;
            if (x > -1720.f && x < -680.f && y > -1460.f && y < -740.f && hypotf(view[8], view[9]) > .78f) {
                float extent = 0.f;
                for (const auto& point : coast)
                    extent = (std::max)(extent, (x - point[0]) * view[8] + (y - point[1]) * view[9]);
                horizon = std::clamp(extent + 85.f, 180.f, maxHorizon);
            }
            if (nearPlane < horizon && farPlane > horizon) farPlane = horizon;
        }
        gCameraProjection(camera, fov, aspect, nearPlane, farPlane, xOffset, yOffset, applyFovOffset);
    }

    static bool UsesIncheonCargoCamera(void* vehicle)
    {
        auto* scene = vehicle ? Rd<uint8_t*>(vehicle, 0x50) : nullptr;
        if (!scene || !gGetSymbol) return false;
        static const qSymbol property{Hash32("SDMOD_CameraRig")};
        static const uint32_t cargo = Hash32("IncheonCargo");
        for (size_t field : {0x98u, 0x90u}) {
            auto* properties = Rd<void*>(scene, field);
            auto* value = properties ? gGetSymbol(properties, property, 1) : nullptr;
            if (value && value->mUID == cargo) return true;
        }
        return false;
    }

    static void __fastcall HookIncheonDesiredCamera(void* camera, float dt, const float* eye, const float* look,
        const float* up, bool collide, float* newEye, float* newLook)
    {
        float center[3];
        if (camera == gCargoChaseCamera && WorldPos(gCargoChaseVehicle, center)) {
            const float dx = eye[0] - center[0];
            const float dy = eye[1] - center[1];
            const float distance = hypotf(dx, dy);
            if (distance > .1f) {
                // The larger body needs clearance throughout the native orbit, including
                // when the player zooms or swings the camera past the front corners.
                const float scale = (std::max)(distance, 10.75f) / distance;
                const float raisedEye[] = {center[0] + dx * scale, center[1] + dy * scale,
                    (std::max)(eye[2], center[2] + 4.7f)};
                const float raisedLook[] = {look[0], look[1], (std::max)(look[2], center[2] + 1.65f)};
                gDesiredCamera(camera, dt, raisedEye, raisedLook, up, collide, newEye, newLook);
                return;
            }
        }
        gDesiredCamera(camera, dt, eye, look, up, collide, newEye, newLook);
    }

    static void __fastcall HookChaseCamera(void* camera, float dt)
    {
        auto* director = IncheonWeatherEnabled() && gDirector ? gDirector() : nullptr;
        auto* player = director && Rd<void*>(director, 0x50) == camera ? LocalPlayer() : nullptr;
        auto* vehicle = player ? OccupiedVehicle(player) : nullptr;
        if (UsesIncheonCargoCamera(vehicle)) {
            gCargoChaseCamera = camera;
            gCargoChaseVehicle = vehicle;
        }
        UpdateGunnerCamera(camera, dt, gChaseUpdate);
        gCargoChaseCamera = nullptr;
        gCargoChaseVehicle = nullptr;
    }
    static void FitIncheonCameraToWorld(float* eye, const float* look);
    static void __fastcall HookFollowCamera(void* camera, float dt)
    {
        UpdateGunnerCamera(camera, dt, gFollowUpdate);
        auto* director = IncheonWeatherEnabled() && gDirector ? gDirector() : nullptr;
        if (!director || Rd<void*>(director, 0x50) != camera) return;
        const auto* transform = reinterpret_cast<const float*>(static_cast<uint8_t*>(camera) + 0x50 + 0x80);
        if (!IncheonIntroActive()) {
            SetIncheonSnowView(transform, transform + 16);
            return;
        }
        float eye[3], look[3], blend;
        if (!IncheonIntroCamera(eye, look, blend)) return;
        auto* cam = static_cast<uint8_t*>(camera);
        for (int i = 0; i < 3; ++i) {
            eye[i] += (transform[12 + i] - eye[i]) * blend;
            look[i] += (transform[12 + i] - 22.f * transform[8 + i] - look[i]) * blend;
        }
        FitIncheonCameraToWorld(eye, look);
        const float up[] = {0.f, 0.f, 1.f};
        WriteCameraView(cam, eye, look, up);
        SetIncheonSnowView(transform, transform + 16);

        // BaseCameraComponent embeds Camera at 0x50, with DepthOfField::Focus at 0x1C.
        // Wide establishing shots stay crisp across the whole island; close-ups get authentic shallow DOF.
        const float dx = look[0] - eye[0], dy = look[1] - eye[1], dz = look[2] - eye[2];
        const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
        const bool wideEstablish = distance > 12.f;
        const float shotFocus[] = {
            distance,
            wideEstablish ? distance * 0.90f : std::clamp(distance * .28f, .55f, 1.6f),
            wideEstablish ? 4.0f : .65f,
            wideEstablish ? 0.0f : .12f,
            wideEstablish ? 18.0f : 3.5f,
            wideEstablish ? 0.25f : 2.2f
        };
        auto* focus = reinterpret_cast<float*>(cam + 0x50 + 0x1C);
        for (size_t i = 0; i < _countof(shotFocus); ++i)
            focus[i] = shotFocus[i] + (focus[i] - shotFocus[i]) * blend;
        extern bool ConsumeIncheonIntroShotShake();
        if (ConsumeIncheonIntroShotShake()) {
            static constexpr Func kShake{"GameCameraComponent::AddShakeAmplitude", 0, 0x3BEFC0,
                "48 89 5C 24 08 57 48 83 EC 30 0F 29 74 24 20 48"};
            static const auto addShake = reinterpret_cast<void(__fastcall*)(void*, float)>(Resolve(kShake));
            if (addShake) addShake(camera, 0.38f);
        }
    }

    static void __fastcall HookHudReticle(uint8_t* reticle, void* screen)
    {
        bool mounted;
        {
            Guard guard;
            mounted = MountedGunner() != nullptr;
        }
        static bool shown;
        const auto* size = *reinterpret_cast<const int**>(Base() + kViewport);
        if (mounted && size && size[0] > 0 && size[1] > 0) {
            reticle[0] = reticle[1] = reticle[3] = reticle[8] = reticle[0x26] = 1;
            *reinterpret_cast<int*>(reticle + 4) = 2; // free aim
            *reinterpret_cast<float*>(reticle + 0x0C) = size[0] * 0.5f;
            *reinterpret_cast<float*>(reticle + 0x10) = size[1] * 0.5f;
            *reinterpret_cast<float*>(reticle + 0x14) = 8.0f;
            *reinterpret_cast<float*>(reticle + 0x18) = 0.0f;
            *reinterpret_cast<float*>(reticle + 0x1C) = 1.0f;
            *reinterpret_cast<float*>(reticle + 0x20) = 0.5f;
            *reinterpret_cast<int*>(reticle + 0xAC) = 2; // rifle
            shown = true;
        } else if (shown) {
            shown = false;
            reticle[0] = reticle[1] = 1;
            reticle[8] = 0;
            *reinterpret_cast<int*>(reticle + 4) = 1; // hide
        }
        gHudReticle(reticle, screen);
    }

    // ---- 7. firing (round 5). Every Shoot of one of our weapon sets by the local player while he
    // is in / on our vehicle is redirected: origin = the vehicle, bone = fire_bones[weapon], aiming
    // = null (straight along the barrel bone), cadence = max(FireModeInfo RateOfFire, fire_rates),
    // so the stock twin-pod tracks (several Shoot calls per trigger, origin = the hidden gun in the
    // hand) become one shot from the barrel. The fire stage then gets the muzzle pushed
    // muzzle_lengths m along the bone (hook of the bone-matrix query, active only for that call).
    static void* GunComponentOf(void* weapon)
    {
        if (!weapon) return nullptr;
        uint16_t flags = Rd<uint16_t>(weapon, 0x4C);
        // Game objects have reserved slots. The native gun lookup only scans the extra entries.
        auto get = (flags & 0xF000) ? gGetExtraComp : gGetComp;
        uint32_t uid = *reinterpret_cast<uint32_t*>(Base() + kGunCompUid);
        return get && uid != 0xFFFFFFFF ? get(weapon, uid) : nullptr;
    }

    bool IncheonSuppressAttachedEffect(void* object)
    {
        return IncheonIntroActive() && (IsIncheonCinematicActor(object) || GunComponentOf(object));
    }
    static uint8_t* WtiOfGun(void* gun)
    {
        uint8_t* props = gun ? Rd<uint8_t*>(gun, 0x88) : nullptr;
        uint8_t* wti = props ? Rd<uint8_t*>(props, 0xB0) : nullptr;
        if (!IsRegisteredWeaponType(wti)) return nullptr;
        return wti;
    }
    static uint8_t* FireModeOfGun(void* gun)
    {
        uint8_t* props = gun ? Rd<uint8_t*>(gun, 0x88) : nullptr;
        uint8_t* wti = WtiOfGun(gun);
        if (!wti) return nullptr;
        uint32_t mode = Rd<uint32_t>(props, 0xAC);
        if (mode >= Rd<uint32_t>(wti, 4) || mode > 1) mode = 0;
        return Rd<uint8_t*>(wti, 8 + mode * 8);
    }
    static void LogFireMode(const char* tag, const uint8_t* fm)
    {
        if (!fm) { Log("vehweapon: %s: no FireModeInfo", tag); return; }
        Log("vehweapon: %s FireModeInfo %p: RateOfFire %.3f ProjectileSpeed %.1f Gravity %.2f ArmingDistance %.1f BulletLifeSpan %.2f "
            "BulletPerShot %u IsAutomatic %u BulletType %08X ExplosionType %08X BulletEffect %08X Inaccuracy %.2f..%.2f Clip %d",
            tag, fm, Rd<float>(fm, 0x10), Rd<float>(fm, 0x34), Rd<float>(fm, 0x3C), Rd<float>(fm, 0x40), Rd<float>(fm, 0x70),
            Rd<uint32_t>(fm, 0x80), Rd<uint8_t>(fm, 0x75), Rd<uint32_t>(fm, 0x78), Rd<uint32_t>(fm, 0x6C), Rd<uint32_t>(fm, 0x7C),
            Rd<float>(fm, 0x2C), Rd<float>(fm, 0x30), Rd<int>(fm, 8));
    }
    // mod.ini firemode.N = rate,speed,gravity,arming,bullets,inacc_min,inacc_max,lifespan,automatic
    // ("-" keeps a field), firemode_explosion.N = explosion set, firemode_bullet.N = BulletType:
    // written into the FireModeInfo(s) of OUR weapon set's own WeaponTypeInfo (never a stock one)
    static void ApplyFireModeOverrides(Cfg& c)
    {
        if (c.fmApplied) return;
        if (!*reinterpret_cast<uint32_t*>(Base() + kNumWeaponTypeInfos)) return;
        c.fmApplied = true;
        for (size_t wi = 0; wi < c.weaponSyms.size(); ++wi) {
            auto* w = FindRegisteredWeaponType(c.weaponSyms[wi].mUID);
            if (!w) { Log("vehweapon: [%s] %s has no WeaponTypeInfo (not registered?)", c.id.c_str(), c.weapons[wi].c_str()); continue; }
            uint32_t modes = Rd<uint32_t>(w, 4);
            for (uint32_t m = 0; m < modes && m < 2; ++m) {
                uint8_t* fm = Rd<uint8_t*>(w, 8 + m * 8);
                if (!fm) continue;
                char tag[160];
                sprintf_s(tag, "[%s] %s mode %u (registered)", c.id.c_str(), c.weapons[wi].c_str(), m);
                LogFireMode(tag, fm);
                bool any = false;
                if (wi < c.fmOverride.size() && !c.fmOverride[wi].empty()) {
                    static const int offs[9] = { 0x10, 0x34, 0x3C, 0x40, 0x80, 0x2C, 0x30, 0x70, 0x75 };
                    std::string v = c.fmOverride[wi];
                    size_t pos = 0;
                    for (int f = 0; f < 9 && pos <= v.size(); ++f) {
                        size_t e = v.find(',', pos);
                        std::string x = v.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
                        pos = e == std::string::npos ? v.size() + 1 : e + 1;
                        while (!x.empty() && x[0] == ' ') x.erase(0, 1);
                        if (x.empty() || x == "-") continue;
                        if (f == 4) *reinterpret_cast<uint32_t*>(fm + offs[f]) = (uint32_t)atoi(x.c_str());
                        else if (f == 8) *reinterpret_cast<uint8_t*>(fm + offs[f]) = (uint8_t)(atoi(x.c_str()) != 0);
                        else *reinterpret_cast<float*>(fm + offs[f]) = (float)atof(x.c_str());
                        any = true;
                    }
                }
                if (wi < c.fmExplosion.size() && !c.fmExplosion[wi].empty()) {
                    *reinterpret_cast<uint32_t*>(fm + 0x6C) = Hash32(c.fmExplosion[wi].c_str()); // qSymbol (0x180910)
                    any = true;
                }
                if (wi < c.fmBullet.size() && !c.fmBullet[wi].empty()) {
                    std::string b = c.fmBullet[wi];
                    for (auto& ch : b) ch = (char)toupper((unsigned char)ch);
                    *reinterpret_cast<uint32_t*>(fm + 0x78) = Hash32(b.c_str()); // SymbolUC (0x18BB00)
                    any = true;
                }
                if (wi < c.fmEffect.size() && !c.fmEffect[wi].empty()) {
                    std::string b = c.fmEffect[wi];
                    for (auto& ch : b) ch = (char)toupper((unsigned char)ch);
                    *reinterpret_cast<uint32_t*>(fm + 0x7C) = Hash32(b.c_str()); // BulletEffectID (0x18BB00, upper)
                    any = true;
                }
                if (any) {
                    sprintf_s(tag, "[%s] %s mode %u (mod.ini override)", c.id.c_str(), c.weapons[wi].c_str(), m);
                    LogFireMode(tag, fm);
                }
            }
        }
    }

    // pending muzzle offsets: gun component -> distance, consumed by its fire stage
    struct Pending {
        void* gun; float len; uint32_t flash;
        float lateral = 0, height = 0; int boneHint = -1;
        bool hasAimTarget = false; float aimTarget[3] = {};
    };
    static Pending gPending[16];
    static SRWLOCK gPendLock = SRWLOCK_INIT;
    struct MuzzleFrame
    {
        float advance;
        bool drawn = false;
        float pos[3] = {}, forward[3] = {};
        int bone = -1;
        float lateral = 0, height = 0;
        int boneHint = -1;
        bool hasAimTarget = false;
        float aimTarget[3] = {};
    };
    static thread_local MuzzleFrame* tMuzzleFrame;
    static thread_local int tOwnShot;
    static double Now()
    {
        static LARGE_INTEGER f = {};
        if (!f.QuadPart) QueryPerformanceFrequency(&f);
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return double(t.QuadPart) / double(f.QuadPart);
    }
    static int WeaponIndex(const Cfg& c, uint32_t uid)
    {
        for (size_t i = 0; i < c.weaponSyms.size(); ++i)
            if (c.weaponSyms[i].mUID == uid) return (int)i;
        return -1;
    }
    static uint32_t gFlammenwerferWeapon;
    static bool IsFlammenwerfer(const void* wti)
    {
        return gFlammenwerferWeapon && wti && Rd<uint32_t>(wti, 0) == gFlammenwerferWeapon;
    }

    static constexpr Func kFireBullet = { "BulletManager::FireBullet", 0, 0x464C50, "48 8B C4 48 89 48 08 55 56 57 41 54 41 55" };
    static constexpr Func kInitFlameRay = { "RayCastData::Init", 0, 0xAC160, "F3 0F 10 42 08 F3 0F 10 52 04 F3 0F 10 1A" };
    static constexpr Func kCastFlameRay = { "BasePhysicsSystem::CastRay", 0, 0xA1B00, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18" };
    static constexpr Func kKillFlameEffect = { "FXManager::KillEffect", 0, 0x1D14F0, "40 57 48 83 EC 20 48 89 6C 24 38 48 89 74 24 40" };
    static constexpr Func kFindFlameEffect = { "FXManager effect lookup", 0, 0x16F000, "4C 8D 49 20 48 8B C1 49 3B C9 74 47" };
    static constexpr Func kStartActionEffect = { "ActionTree effect start", 0, 0x4035E0, "48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18" };
    static constexpr Func kFollowGunRecoil = { "FollowCameraComponent::GunRecoil", 0, 0x3C5020, "48 8B C4 48 89 58 08 48 89 70 10 57 48 81 EC 90" };
    static constexpr Func kRigBoneIndex = { "Skeleton::GetBoneIndex", 0, 0x1B94E0, "48 8B 41 08 45 33 C9 44 8B D2 44 8B 40 30" };
    static constexpr Func kBackpackWorldTransform = { "TransformNodeComponent::SetWorldTransform", 0, 0x191440, "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC A0 00" };
    static constexpr Func kIgniteCharacter = { "CharacterEffectsComponent::ForceIgniteFire", 0, 0x52A520, "80 B9 A0 01 00 00 00 74 15" };
    static constexpr Func kIgniteVehicle = { "VehicleEffectsComponent::TurnOnFire", 0, 0x68E5E0, "48 89 5C 24 10 57 48 83 EC 20" };
    using Ignite = void(__fastcall*)(void*);
    using FireBullet = void(__fastcall*)(void*, void*, const float*, const float*, const float*, float, float, bool, const float*, const void*, bool, bool, int);
    using InitFlameRay = void(__fastcall*)(void*, const float*, const float*, uint32_t);
    using CastFlameRay = bool(__fastcall*)(void*, void*);
    using KillFlameEffect = void(__fastcall*)(void*, uint32_t, int);
    using FindFlameEffect = void*(__fastcall*)(void*, uint32_t);
    using StartActionEffect = void(__fastcall*)(void*, void*, const void*, float, float, void*);
    using FollowGunRecoil = void(__fastcall*)(void*, float, float, float);
    static Ignite gIgniteCharacter, gIgniteVehicle;
    static FireBullet gFireBullet;
    static InitFlameRay gInitFlameRay;
    static CastFlameRay gCastFlameRay;
    static KillFlameEffect gKillFlameEffect;
    static FindFlameEffect gFindFlameEffect;
    static StartActionEffect gStartActionEffect;
    static FollowGunRecoil gFollowGunRecoil;
    static void(__fastcall* gBackpackWorldTransform)(void*, const qMatrix44*);
    static constexpr uint32_t kPhysicsSystem = 0x216B2C8;
    static constexpr uint32_t kFlameAnimationType = 0x208A040;
    // Effect resources in Global.bix, distinct from the ActionTree track IDs.
    static constexpr uint32_t kFlameJet = 0xBFAFA56A; // HK_FireBreather_Effect
    static constexpr uint32_t kFlameImpact = 0x7211921E; // HK_BurnFace_SourceFlames_01
    static constexpr float kFlameNozzleOffset = 0.256f;
    static constexpr float kFlameRange = 14.0f;
    static constexpr double kFlameRequestGrace = 0.42;
    struct FlameStream
    {
        void* source = nullptr; // identity only; main loop resolves the live held gun again
        int bone = -1;
        bool playerOrigin = false;
        bool mouse = false;
        bool recoil = false;
        bool sampled = false;
        uint32_t jet = 0, impact = 0;
        uint64_t audioEntity = 0;
        double lastRequest = 0, lastEquipped = 0, nextFuel = 0, fuelPeriod = .12, nextCollision = 0, nextProjectile = 0, lastRecoil = 0;
        float pos[3] = {}, dir[3] = {};
    };
    static FlameStream gFlame;
    struct FlameProjectile
    {
        void* owner;
        double updated;
        float remaining;
        float pos[3], dir[3];
    };
    static FlameProjectile gFlameProjectiles[4];
    struct FlameScorch { float pos[3]; double expires; uint32_t effect; };
    static FlameScorch gFlameScorches[8];
    static thread_local bool tFlameShot;

    static void __fastcall HookFollowGunRecoil(void* camera, float up, float back, float speed)
    {
        void* gun = GunComponentOf(TargetOf(LocalPlayer(), 0x11));
        if (IsFlammenwerfer(WtiOfGun(gun))) {
            if (gFlame.recoil) return;
            gFlame.recoil = true;
            gFlame.lastRecoil = Now();
        }
        gFollowGunRecoil(camera, up, back, speed);
    }

    static void __fastcall HookStartActionEffect(void* handle, void* ctx, const void* effect,
        float start, float end, void* target)
    {
        if (effect) {
            // PlayEffect stores the attachment bone at +0 and the effect resource at +0x60.
            const uint32_t uid = Rd<uint32_t>(effect, 0x60);
            switch (uid) {
            case 0xED0E08FA: case 0xFFFE7EBA: case 0x5296C84D: // rifle muzzle flashes
            case 0x0F44A116: case 0x093DC204: case 0xA80FD84A: // rifle shell casings
                {
                    void* actor = ctx ? Rd<void*>(ctx, 0x10) : nullptr;
                    void* held = actor ? TargetOf(actor, 0x11) : nullptr;
                    if (tFlameShot || IsFlammenwerfer(WtiOfGun(GunComponentOf(target))) ||
                        (held != target && IsFlammenwerfer(WtiOfGun(GunComponentOf(held))))) {
                        *reinterpret_cast<uint32_t*>(handle) = 0xFFFFFFFFu;
                        *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(handle) + 4) = 0xFFFFFFFFu;
                        return;
                    }
                }
                break;
            }
        }
        gStartActionEffect(handle, ctx, effect, start, end, target);
    }

    static void IgniteFlameTarget(void* target)
    {
        const uint16_t flags = Rd<uint16_t>(target, 0x4C);
        void* parts = flags & 0xC000 ? Rd<void*>(target, 0x68) : nullptr;
        if (!parts || (flags & 2)) return;
        if (flags & 0x4000) {
            void* effects = Rd<void*>(parts, 0x260);
            if (gIgniteCharacter && effects && !Rd<uint8_t>(effects, 0x16C)) {
                gIgniteCharacter(effects);
                static bool logged;
                if (!logged) { logged = true; Log("flammenwerfer: stream ignited a character"); }
            }
        } else if (flags & 0x8000) {
            void* effects = Rd<void*>(parts, 0x200);
            if (gIgniteVehicle && effects && Rd<uintptr_t>(effects, 0) == Base() + 0x17F5E08 && !(Rd<uint32_t>(effects, 0x75C) & 1)) {
                gIgniteVehicle(effects);
                static bool logged;
                if (!logged) { logged = true; Log("flammenwerfer: stream ignited a vehicle"); }
            }
        }
    }

    static void StopFlameEffect(uint32_t& id)
    {
        if (id && gKillFlameEffect)
            gKillFlameEffect(reinterpret_cast<void*>(Base() + kFXManager), id, 0);
        id = 0;
    }

    static void StopFlame()
    {
        StopFlameEffect(gFlame.jet);
        StopFlameEffect(gFlame.impact);
        AudioStopBurst("flammenwerfer", gFlame.audioEntity);
        gFlame = {};
    }

    static void MoveFlameEffect(uint32_t& id, uint32_t effect, const float* pos, const float* dir)
    {
        if (!gCreateMuzzleFX || !gKillFlameEffect || !gFindFlameEffect) return;
        auto* fx = reinterpret_cast<void*>(Base() + kFXManager);
        void* instance = id ? gFindFlameEffect(fx, id) : nullptr;
        if (!instance) {
            id = gCreateMuzzleFX(fx, effect, pos, dir, 0xFFFFFFFFu, nullptr);
            if (!id || id == 0xFFFFFFFFu) { id = 0; return; }
            instance = gFindFlameEffect(fx, id);
            if (!instance) return;
            // The stock street performer's jet is a one-shot. Loop this instance for the hold.
            *reinterpret_cast<uint8_t*>(static_cast<uint8_t*>(instance) + 0x8C) = 1;
            if (effect == kFlameJet)
                Log("flammenwerfer: continuous jet started (instance %08X)", id);
        }
        // Match the orientation of FXManager's position-and-direction overload (row 2 forward).
        const bool vertical = fabsf(dir[2]) > .99f;
        float side[3] = { vertical ? dir[2] : -dir[1], vertical ? 0.f : dir[0], vertical ? -dir[0] : 0.f };
        const float length = sqrtf(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
        for (float& axis : side) axis /= length;
        const float up[3] = { dir[1] * side[2] - dir[2] * side[1], dir[2] * side[0] - dir[0] * side[2], dir[0] * side[1] - dir[1] * side[0] };
        const float lengthScale = effect == kFlameJet ? 1.5f : 1.0f;
        const float basis[16] = { side[0], side[1], side[2], 0, up[0], up[1], up[2], 0,
            dir[0] * lengthScale, dir[1] * lengthScale, dir[2] * lengthScale, 0, pos[0], pos[1], pos[2], 1 };
        auto* previousBasis = reinterpret_cast<float*>(static_cast<uint8_t*>(instance) + 0x100);
        auto* cull = reinterpret_cast<float*>(static_cast<uint8_t*>(instance) + 0x90);
        for (int i = 0; i < 3; ++i) cull[12 + i] += pos[i] - previousBasis[12 + i];
        memcpy(previousBasis, basis, sizeof(basis));
    }

    struct FlameHit { void* target; float fraction; bool hit; };

    static FlameHit RaycastFlame(void* physics, const float* start, const float* end, void* owner, int layer = 25)
    {
        alignas(16) uint8_t ray[0xF0] = {};
        *reinterpret_cast<float*>(ray + 0x40) = 1.0f;
        for (const size_t off : { 0x44, 0x50, 0x98 })
            *reinterpret_cast<uint32_t*>(ray + off) = 0xFFFFFFFFu;
        gInitFlameRay(ray, start, end, layer);
        if (!gCastFlameRay(physics, ray)) return { nullptr, 1.0f, false };
        void* rigid = Rd<void*>(ray, 0xB8);
        void* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
        void* component = data ? Rd<void*>(data, 0x18) : nullptr;
        void* target = component ? Rd<void*>(component, 0x28) : nullptr;
        if (target && target == owner) return { nullptr, 1.0f, false };
        return { target, Clamp(Rd<float>(ray, 0xB4), 0.0f, 1.0f), true };
    }

    bool IncheonCoverTrace(const float* from, const float* to)
    {
        if (!gInitFlameRay || !gCastFlameRay) return false;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return false;
        const auto hit = RaycastFlame(physics, from, to, nullptr, 19);
        return hit.hit && hit.fraction > .015f && hit.fraction < .985f;
    }

    bool IncheonPropCollisionTrace(void* prop, const float* at)
    {
        if (!prop || !gInitFlameRay || !gCastFlameRay) return false;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return false;
        constexpr float offsets[][2] = {{0, 0}, {.2f, 0}, {-.2f, 0}, {0, .2f}, {0, -.2f}};
        for (const auto& offset : offsets) {
            const float from[] = {at[0] + offset[0], at[1] + offset[1], at[2] + 6.f};
            const float to[] = {from[0], from[1], at[2] - .15f};
            if (RaycastFlame(physics, from, to, nullptr, 19).target == prop) return true;
        }
        return false;
    }

    bool IncheonWallCollisionTrace(void* prop, const qMatrix44& transform)
    {
        if (!prop || !gInitFlameRay || !gCastFlameRay) return false;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return false;
        const auto* center = transform.m[3];
        const auto* tangent = transform.m[0];
        const auto* normal = transform.m[1];
        for (float along : {0.f, .35f, -.35f, .65f, -.65f}) {
            const float x = center[0] + tangent[0] * along, y = center[1] + tangent[1] * along;
            const float from[] = {x - normal[0] * .35f, y - normal[1] * .35f, center[2]};
            const float to[] = {x + normal[0] * .35f, y + normal[1] * .35f, center[2]};
            if (RaycastFlame(physics, from, to, nullptr, 19).target == prop ||
                RaycastFlame(physics, to, from, nullptr, 19).target == prop) return true;
        }
        return false;
    }

    bool IncheonGroundHeight(const float* at, float& height)
    {
        if (!gInitFlameRay || !gCastFlameRay) return false;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return false;
        const float from[] = {at[0], at[1], at[2] + .25f};
        const float to[] = {at[0], at[1], at[2] - 6.f};
        const auto hit = RaycastFlame(physics, from, to, nullptr, 19);
        if (!hit.hit) return false;
        height = from[2] + (to[2] - from[2]) * hit.fraction;
        return true;
    }

    static void FitIncheonCameraToWorld(float* eye, const float* look)
    {
        if (!gInitFlameRay || !gCastFlameRay) return;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return;
        const float x = eye[0] - look[0], y = eye[1] - look[1], z = eye[2] - look[2];
        const float distance = sqrtf(x * x + y * y + z * z);
        const float horizontal = hypotf(x, y);
        if (distance < .35f || horizontal < .02f) return;
        float allowed = 1.f;
        for (const float side : {-.13f, 0.f, .13f}) {
            const float ox = -y * side / horizontal, oy = x * side / horizontal;
            const float from[] = {look[0] + ox, look[1] + oy, look[2]};
            const float to[] = {eye[0] + ox, eye[1] + oy, eye[2]};
            // The focus can lie on a character's head. Skip that initial half metre
            // so the actor's collider cannot pull the lens into their face.
            const float skip = (std::min)(.55f / distance, .37f);
            const float start[] = {from[0] + x * skip, from[1] + y * skip, from[2] + z * skip};
            const auto hit = RaycastFlame(physics, start, to, nullptr, 19); // CAMERA_LAYER
            if (hit.hit) allowed = (std::min)(allowed, skip + (1.f - skip) * hit.fraction);
        }
        if (allowed == 1.f) return;
        const float fraction = (std::max)(.8f / distance, allowed - .2f / distance);
        eye[0] = look[0] + x * fraction;
        eye[1] = look[1] + y * fraction;
        eye[2] = look[2] + z * fraction;
    }

    void* FindIncheonSceneObject(uint32_t uid);
    bool IncheonProbeQuaySurface(uint32_t uid, const float* point, float& surface)
    {
        if (!gInitFlameRay || !gCastFlameRay) return false;
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        auto* expected = FindIncheonSceneObject(uid);
        if (!physics || !expected) {
            Log("incheon: quay probe found object=%d physics=%d", expected != nullptr, physics != nullptr);
            return false;
        }
        const float start[3] = { point[0], point[1], point[2] + 4.f };
        const float end[3] = { start[0], start[1], start[2] - 12.f };
        for (const int layer : {19, 25}) {
            const auto hit = RaycastFlame(physics, start, end, nullptr, layer);
            surface = start[2] - 12.f * hit.fraction;
            if (hit.hit && hit.target == expected) return true;
        }
        return false;
    }

    static void TraceFlame(void* owner, const float* pos, const float* dir, bool updateImpact)
    {
        if (!gInitFlameRay || !gCastFlameRay) return;
        void* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return;
        const float start[3] = { pos[0] + dir[0] * .04f, pos[1] + dir[1] * .04f, pos[2] + dir[2] * .04f };
        const float hz = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]);
        const float right[3] = { hz > 1e-4f ? -dir[1] / hz : 1.0f, hz > 1e-4f ? dir[0] / hz : 0.0f, 0.0f };
        const float up[3] = { right[1] * dir[2], -right[0] * dir[2], right[0] * dir[1] - right[1] * dir[0] };
        constexpr float offsets[][2] = {{0, 0}, {-1.30f, 0}, {1.30f, 0}, {0, -1.30f}, {0, 1.30f}};
        float reach = kFlameRange;
        for (const auto& offset : offsets) {
            float end[3];
            for (int axis = 0; axis < 3; ++axis)
                end[axis] = start[axis] + dir[axis] * kFlameRange + right[axis] * offset[0] + up[axis] * offset[1];
            const FlameHit hit = RaycastFlame(physics, start, end, owner);
            if (hit.target) IgniteFlameTarget(hit.target);
            if (!offset[0] && !offset[1]) reach = kFlameRange * hit.fraction;
        }
        if (!updateImpact) return;
        if (reach < kFlameRange) {
            float point[3] = { start[0] + dir[0] * reach, start[1] + dir[1] * reach, start[2] + dir[2] * reach };
            MoveFlameEffect(gFlame.impact, kFlameImpact, point, dir);
        } else StopFlameEffect(gFlame.impact);
    }

    static void LeaveFlameScorch(const float* point, double now)
    {
        FlameScorch* replace = &gFlameScorches[0];
        for (auto& spot : gFlameScorches) {
            const float x = spot.pos[0] - point[0], y = spot.pos[1] - point[1], z = spot.pos[2] - point[2];
            if (spot.effect && x*x + y*y + z*z < .36f) {
                spot.expires = now + 2.0;
                return;
            }
            if (spot.expires < replace->expires) replace = &spot;
        }
        StopFlameEffect(replace->effect);
        memcpy(replace->pos, point, sizeof(replace->pos));
        const float up[] = {0, 0, 1};
        MoveFlameEffect(replace->effect, kFlameImpact, point, up);
        replace->expires = now + 2.0;
    }

    static void UpdateFlameProjectiles(void* player, double now)
    {
        for (auto& spot : gFlameScorches) {
            if (now < spot.expires) continue;
            StopFlameEffect(spot.effect);
            spot = {};
        }
        if (!gInitFlameRay || !gCastFlameRay) return;
        void* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        if (!physics) return;
        for (auto& p : gFlameProjectiles) {
            if (!p.owner) continue;
            if (p.owner != player || now - p.updated > .5) { p = {}; continue; }
            const float distance = Clamp(static_cast<float>((now - p.updated) * 34.0), 0.0f, p.remaining);
            if (distance < .01f) continue;
            p.updated = now;
            float end[3];
            for (int i = 0; i < 3; ++i) end[i] = p.pos[i] + p.dir[i] * distance;
            FlameHit closest = RaycastFlame(physics, p.pos, end, p.owner);
            // Give the small glob some width while using the same world blockers as the center ray.
            const float h = sqrtf(p.dir[0] * p.dir[0] + p.dir[1] * p.dir[1]);
            const float side[3] = { h > 1e-4f ? -p.dir[1] / h : 1.f, h > 1e-4f ? p.dir[0] / h : 0.f, 0 };
            const float up[3] = { side[1] * p.dir[2], -side[0] * p.dir[2], side[0] * p.dir[1] - side[1] * p.dir[0] };
            const float offsets[4][2] = {{.23f, 0}, {-.23f, 0}, {0, .23f}, {0, -.23f}};
            for (const auto& offset : offsets) {
                float start[3], tip[3];
                for (int i = 0; i < 3; ++i) {
                    const float delta = side[i] * offset[0] + up[i] * offset[1];
                    start[i] = p.pos[i] + delta;
                    tip[i] = end[i] + delta;
                }
                const FlameHit hit = RaycastFlame(physics, start, tip, p.owner);
                if (hit.target && (!closest.hit || hit.fraction <= closest.fraction)) closest = hit;
            }
            if (closest.hit) {
                if (closest.target) IgniteFlameTarget(closest.target);
                for (int i = 0; i < 3; ++i) end[i] = p.pos[i] + p.dir[i] * distance * closest.fraction;
                if (!closest.target || !(Rd<uint16_t>(closest.target, 0x4C) & 0xC000)) LeaveFlameScorch(end, now);
                p = {};
            } else {
                p.remaining -= distance;
                if (p.remaining <= .01f) p = {};
                else memcpy(p.pos, end, sizeof(p.pos));
            }
        }
    }

    // Post to the game's own PC input dispatcher, without changing desktop keyboard state.
    static HWND gIncheonDriveWindow;

    static BOOL CALLBACK FindIncheonGameWindow(HWND window, LPARAM result)
    {
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process != GetCurrentProcessId() || GetWindow(window, GW_OWNER) || !IsWindowVisible(window)) return TRUE;
        *reinterpret_cast<HWND*>(result) = window;
        return FALSE;
    }

    bool SendIncheonInputMessage(HWND window, UINT msg, WPARAM key, LPARAM data);

    static bool PostDriveProbeKey(UINT key, bool pressed)
    {
        if (!gIncheonDriveWindow) return false;
        const auto scan = static_cast<LPARAM>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC)) << 16;
        const LPARAM flags = pressed ? 1 : (1u << 31) | (1u << 30) | 1;
        if (SendIncheonInputMessage(gIncheonDriveWindow, pressed ? WM_KEYDOWN : WM_KEYUP, key, scan | flags))
            return true;
        return PostMessageW(gIncheonDriveWindow, pressed ? WM_KEYDOWN : WM_KEYUP, key, scan | flags) != 0;
    }

    static void* IncheonVehicleMover(void* vehicle);

    bool BeginIncheonDriveProbe(void* player, void* vehicle, bool useDoor)
    {
        if (!player || !vehicle || (!useDoor && !gForceEnter)) return false;
        EnumWindows(FindIncheonGameWindow, reinterpret_cast<LPARAM>(&gIncheonDriveWindow));
        if (!gIncheonDriveWindow) return false;
        const bool fg = GetForegroundWindow() == gIncheonDriveWindow;
        if (!fg) {
            SendMessageW(gIncheonDriveWindow, WM_ACTIVATEAPP, TRUE, 0);
            SendMessageW(gIncheonDriveWindow, WM_ACTIVATE, WA_ACTIVE, 0);
            SendMessageW(gIncheonDriveWindow, WM_SETFOCUS, 0, 0);
        }
        float position[3];
        if (WorldPos(vehicle, position)) {
            auto* mover = IncheonVehicleMover(vehicle);
            auto* phys = mover ? Rd<uint8_t*>(mover, 0x288) : nullptr;
            Log("incheon: player drive probe chassis ray hit=%d fg=%d mover=%p phys=%p profile=%08X",
                IncheonPropCollisionTrace(vehicle, position), fg, mover, phys,
                mover ? Rd<uint32_t>(mover, 0x230) : 0u);
        }
        if (useDoor) return PostDriveProbeKey('E', true);
        gForceEnter(player, vehicle, 4, false, true, false);
        return true;
    }

    void ReleaseIncheonDriveProbeDoor() { PostDriveProbeKey('E', false); }

    void SetIncheonDriveProbeInput(bool accelerate)
    {
        if (accelerate) *reinterpret_cast<uint8_t*>(Base() + 0x235FB80) = 1;
        if (PostDriveProbeKey('W', accelerate))
            Log("incheon: player drive probe %s accelerator key", accelerate ? "pressed" : "released");
    }

    void RefreshIncheonDriveProbeInput()
    {
        *reinterpret_cast<uint8_t*>(Base() + 0x235FB80) = 1;
        PostDriveProbeKey('W', true);
    }

    void SetIncheonDriveProbeBrake(bool pressed)
    {
        PostDriveProbeKey(VK_SPACE, pressed);
        if (!pressed) gIncheonDriveWindow = nullptr;
    }

    static void StartFlameStream(void* player, double now)
    {
        if (gFlame.sampled) return;
        gFlame.sampled = true;
        gFlame.nextFuel = now + gFlame.fuelPeriod;
        gFlame.nextCollision = now + .10;
        gFlame.audioEntity = AudioStartActorBurst("flammenwerfer", player);
        MoveFlameEffect(gFlame.jet, kFlameJet, gFlame.pos, gFlame.dir);
        TraceFlame(player, gFlame.pos, gFlame.dir, true);
        Log("flammenwerfer: opened fuel stream (audio entity %p)", reinterpret_cast<void*>(gFlame.audioEntity));
    }

    static void UpdateFlame()
    {
        if (!gFlammenwerferWeapon) return;
        const double now = Now();
        void* player = LocalPlayer();
        UpdateFlameProjectiles(player, now);
        if (!gFlame.source && !gFlame.recoil) return;
        if (!gFlame.source) {
            if (now - gFlame.lastRecoil > kFlameRequestGrace) StopFlame();
            return;
        }
        void* weapon = TargetOf(player, 0x11);
        void* gun = GunComponentOf(weapon);
        DWORD foregroundProcess = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
        const bool held = gFlame.mouse ? (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 :
            now - gFlame.lastRequest <= kFlameRequestGrace;
        if (!player || !held || foregroundProcess != GetCurrentProcessId() || OccupiedVehicle(player)) {
            StopFlame();
            return;
        }
        if (gun == gFlame.source && IsFlammenwerfer(WtiOfGun(gun))) gFlame.lastEquipped = now;
        else if (now - gFlame.lastEquipped > .32) {
            StopFlame();
            return;
        }
        if (gBoneWorld && gun == gFlame.source) {
            const uint32_t animUid = Rd<uint32_t>(reinterpret_cast<void*>(Base() + kFlameAnimationType), 0);
            auto get = weapon && (Rd<uint16_t>(weapon, 0x4C) & 0xF000) ? gGetExtraComp : gGetComp;
            void* anim = weapon && get && animUid != 0xFFFFFFFFu ? get(weapon, animUid) : nullptr;
            void* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
            void* rig = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
            int bone = rig && gRigBoneIndex ? gRigBoneIndex(rig, 0x009DD9CC /* Muzzle */) : -1;
            if (bone < 0 && gFlame.bone >= 0) {
                bone = gFlame.bone;
                if (gFlame.playerOrigin && gAnimComp) {
                    anim = gAnimComp(player);
                    creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
                }
            }
            if (bone >= 0 && creature && Rd<void*>(creature, 0x1E8)) {
                alignas(16) float muzzle[16];
                gBoneWorld(creature, bone, muzzle);
                const float n = sqrtf(muzzle[0] * muzzle[0] + muzzle[1] * muzzle[1] + muzzle[2] * muzzle[2]);
                if (n > 1e-4f) {
                    for (int i = 0; i < 3; ++i) {
                        gFlame.dir[i] = muzzle[i] / n;
                        gFlame.pos[i] = muzzle[12 + i] + gFlame.dir[i] * kFlameNozzleOffset;
                    }
                    StartFlameStream(player, now);
                }
            }
        }
        if (!gFlame.sampled) {
            if (now >= gFlame.nextFuel + kFlameRequestGrace) StopFlame();
            return;
        }
        // The initial native shot consumes the first unit. Each later unit drains fuel
        // directly so aiming cannot turn the stream back into repeated native fire events.
        if (gun == gFlame.source && now >= gFlame.nextFuel) {
            void* properties = Rd<void*>(gun, 0x88);
            const uint32_t mode = properties ? Rd<uint32_t>(properties, 0xAC) : 2;
            const int fuel = mode < 2 ? Rd<int>(gun, 0xD4 + mode * sizeof(int)) : 0;
            if (!gSetClipAmmo || fuel <= 0) {
                StopFlame();
                return;
            }
            gSetClipAmmo(gun, fuel - 1);
            gFlame.nextFuel = now + gFlame.fuelPeriod;
        }
        MoveFlameEffect(gFlame.jet, kFlameJet, gFlame.pos, gFlame.dir);
        if (now >= gFlame.nextProjectile) {
            gFlame.nextProjectile = now + .32;
            for (auto& p : gFlameProjectiles) {
                if (p.owner) continue;
                p.owner = player;
                p.updated = now;
                p.remaining = kFlameRange;
                memcpy(p.dir, gFlame.dir, sizeof(p.dir));
                for (int i = 0; i < 3; ++i) p.pos[i] = gFlame.pos[i] + p.dir[i] * .10f;
                break;
            }
        }
        if (now >= gFlame.nextCollision) {
            gFlame.nextCollision = now + .10;
            TraceFlame(player, gFlame.pos, gFlame.dir, true);
        }
    }

    static bool IncheonRifleMuzzle(void* weapon, float* origin, float* dir)
    {
        if (!weapon) return false;
        const uint32_t animUid = *reinterpret_cast<const uint32_t*>(Base() + kFlameAnimationType);
        auto get = (Rd<uint16_t>(weapon, 0x4C) & 0xF000) ? gGetExtraComp : gGetComp;
        auto* anim = get && animUid != 0xFFFFFFFFu ? get(weapon, animUid) : nullptr;
        auto* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        auto* rig = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
        const int bone = rig && gRigBoneIndex ? gRigBoneIndex(rig, 0x009DD9CC /* Muzzle */) : -1;
        alignas(16) float muzzle[16]{};
        if (bone >= 0 && gBoneWorld && Rd<void*>(creature, 0x1E8))
            gBoneWorld(creature, bone, muzzle);
        float length = sqrtf(muzzle[0] * muzzle[0] + muzzle[1] * muzzle[1] + muzzle[2] * muzzle[2]);
        if (!(length > .5f)) {
            // The compiled Kar98 barrel tip and forward axis in weapon model space.
            constexpr float barrelTip[] = { .0104f, -.9444f, .0132f };
            constexpr float barrelAhead[] = { .0104f, -1.9444f, .0132f };
            float ahead[3];
            if (!ModelToWorld(weapon, barrelTip, muzzle + 12) || !ModelToWorld(weapon, barrelAhead, ahead))
                return false;
            for (int axis = 0; axis < 3; ++axis) muzzle[axis] = ahead[axis] - muzzle[12 + axis];
            length = sqrtf(muzzle[0] * muzzle[0] + muzzle[1] * muzzle[1] + muzzle[2] * muzzle[2]);
            if (!(length > .5f)) return false;
        }
        std::copy_n(muzzle + 12, 3, origin);
        for (int axis = 0; axis < 3; ++axis) dir[axis] = muzzle[axis] / length;
        return true;
    }

    bool IncheonRifleMuzzleFlash(void* actor, void* rifle)
    {
        float muzzle[3], fireDirection[3];
        if (!gCreateMuzzleFX || !IncheonRifleMuzzle(rifle ? rifle : actor ? TargetOf(actor, 0x11) : nullptr,
            muzzle, fireDirection)) return false;
        auto* fx = reinterpret_cast<void*>(Base() + kFXManager);
        constexpr uint32_t rifleFlash = 0xED0E08FA;
        const auto instance = gCreateMuzzleFX(fx, rifleFlash, muzzle, fireDirection, 0xFFFFFFFFu, nullptr);
        Log("incheon: rifle muzzle flash %08X at %.2f %.2f %.2f", instance, muzzle[0], muzzle[1], muzzle[2]);
        return instance && instance != 0xFFFFFFFFu;
    }

    bool IncheonExecutionImpact(void* actor, void* source, void* rifle)
    {
        float hit[3], from[3];
        if (!gCreateMuzzleFX || !WorldPos(actor, hit) || !WorldPos(source, from)) return false;
        float muzzle[3], directionFromRifle[3];
        const float ground = hit[2];
        hit[2] += 1.32f;
        if (IncheonRifleMuzzle(rifle, muzzle, directionFromRifle)) {
            const float distance = (hit[0] - muzzle[0]) * directionFromRifle[0] +
                (hit[1] - muzzle[1]) * directionFromRifle[1];
            hit[2] = Clamp(muzzle[2] + distance * directionFromRifle[2], ground + .95f, ground + 1.52f);
        }
        const float x = hit[0] - from[0], y = hit[1] - from[1], length = hypotf(x, y);
        if (length < .1f) return false;
        const float direction[] = {x / length, y / length, 0.f};
        constexpr uint32_t blood = 0xA2730C44; // Stock short blood spray
        const auto id = gCreateMuzzleFX(reinterpret_cast<void*>(Base() + kFXManager), blood,
            hit, direction, 0xFFFFFFFFu, nullptr);
        return id && id != 0xFFFFFFFFu;
    }

    bool IsLivingSimObject(void* object);

    bool IncheonExecutionBloodPool(void* victim)
    {
        if (!victim || IsLivingSimObject(victim) || !gCreateMuzzleFX) return false;
        float at[3];
        if (!WorldPos(victim, at)) return false;
        auto* anim = gAnimComp ? gAnimComp(victim) : nullptr;
        auto* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        auto* rig = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
        const int chest = rig && gRigBoneIndex ? gRigBoneIndex(rig, Hash32("BIP01 SPINE2")) : -1;
        if (chest >= 0 && gBoneWorld && Rd<void*>(creature, 0x1E8)) {
            alignas(16) float world[16];
            gBoneWorld(creature, chest, world);
            if (hypotf(world[12] - at[0], world[13] - at[1]) < 2.5f) {
                at[0] = world[12];
                at[1] = world[13];
            }
        }
        at[1] += .20f; // Leave the near edge visible beside the torso.
        const float from[] = {at[0], at[1], at[2] + .85f};
        const float to[] = {at[0], at[1], at[2] - 1.15f};
        auto* physics = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
        const auto floor = physics && gInitFlameRay && gCastFlameRay
            ? RaycastFlame(physics, from, to, victim, 19) : FlameHit{};
        at[2] = floor.hit ? from[2] - 2.f * floor.fraction + .012f : 4.212f;
        constexpr float forward[] = {1.f, 0.f, 0.f};
        constexpr uint32_t bloodPool = 0xF982CB05; // HK_BloodPool_01_Effect
        const auto id = gCreateMuzzleFX(reinterpret_cast<void*>(Base() + kFXManager), bloodPool,
            at, forward, 0xFFFFFFFFu, nullptr);
        return id && id != 0xFFFFFFFFu;
    }

    static void __fastcall HookFireBullet(void* manager, void* owner, const float* muzzleDir, const float* pos,
        const float* velocity, float gravity, float arming, bool obscured, const float* unobscuredPos,
        const void* projectileInfo, bool tracer, bool proxy, int mustHitTarget)
    {
        if (IncheonIntroActive()) return;
        void* properties = projectileInfo ? Rd<void*>(projectileInfo, 0x10) : nullptr;
        if (tFlameShot || (properties && IsFlammenwerfer(Rd<void*>(properties, 0xB0)))) {
            const float n = sqrtf(muzzleDir[0] * muzzleDir[0] + muzzleDir[1] * muzzleDir[1] + muzzleDir[2] * muzzleDir[2]);
            if (n > 1e-4f) {
                const float dir[3] = { muzzleDir[0] / n, muzzleDir[1] / n, muzzleDir[2] / n };
                if (gFlame.source && owner == LocalPlayer()) {
                    if (!gFlame.sampled) {
                        memcpy(gFlame.pos, pos, sizeof(gFlame.pos));
                        memcpy(gFlame.dir, dir, sizeof(gFlame.dir));
                        StartFlameStream(owner, Now());
                    }
                } else TraceFlame(owner, pos, dir, false);
            }
            return;
        }
        float modPos[3]{}, modDir[3]{}, modVel[3]{};
        bool modified = false;
        if (!InfantryAIOnFireBullet(owner, pos, muzzleDir, velocity, modPos, modDir, modVel, modified))
            return;
        if (modified) {
            muzzleDir = modDir;
            pos = modPos;
            if (velocity) velocity = modVel;
        }
        gFireBullet(manager, owner, muzzleDir, pos, velocity, gravity, arming, obscured, unobscuredPos,
            projectileInfo, tracer, proxy, mustHitTarget);
    }

    // one redirected shot (caller holds Guard); false = refused (empty clip / cadence)
    static bool FireFromVehicle(void* gun, void* owner, uint32_t flags, void* sub, void* veh, const Cfg& c, State& st, int wi, bool honourRate,
        bool refillClip = false)
    {
        if (!gShoot || wi < 0) return false;
        uint8_t* fm = FireModeOfGun(gun);
        float rate = fm ? Rd<float>(fm, 0x10) : 0.1f;
        if (wi < (int)c.minRate.size() && c.minRate[wi] > rate) rate = c.minRate[wi];
        double now = Now();
        int slot = wi & 3;
        if (honourRate && now - st.lastShot[slot] < rate * 0.95) return false;
        st.lastShot[slot] = now;
        uint32_t bone = c.fireBones.empty() ? 0xFFFFFFFFu : c.fireBones[wi < (int)c.fireBones.size() ? wi : (int)c.fireBones.size() - 1];
        float len = c.muzzleLen.empty() ? 0.0f : c.muzzleLen[wi < (int)c.muzzleLen.size() ? wi : (int)c.muzzleLen.size() - 1];
        if (c.explicitMuzzle) len = c.muzzleOffset[0];
        const int tracerEvery = c.tracerEvery[wi];
        const uint32_t muzzleFlash = c.muzzleFlash[wi];
        if (now - st.lastRound[slot] > 0.25) st.burstRounds[slot] = 0;
        if (tracerEvery > 0 && st.burstRounds[slot] % tracerEvery == 0) flags |= kShootTracer;
        if (refillClip && fm && gSetClipAmmo) {
            const int capacity = Rd<int>(fm, 8);
            if (capacity > 0) gSetClipAmmo(gun, capacity);
        }
        ++tOwnShot;
        bool ok = gShoot(gun, owner, nullptr, flags, sub, bone != 0xFFFFFFFFu ? veh : Rd<void*>(gun, 0x28), &bone);
        --tOwnShot;
        if (ok) {
            float at[3];
            if (WorldPos(veh, at)) ReportIncheonGunfire(at);
            st.lastRound[slot] = now;
            ++st.burstRounds[slot];
        }
        if (ok && (len != 0 || muzzleFlash)) {
            AcquireSRWLockExclusive(&gPendLock);
            int free = -1;
            for (int i = 0; i < 16; ++i) {
                if (gPending[i].gun == gun) { free = i; break; }
                if (free < 0 && !gPending[i].gun) free = i;
            }
            if (free >= 0) {
                gPending[free] = { gun, len, muzzleFlash };
                if (c.explicitMuzzle) {
                    gPending[free].lateral = c.muzzleOffset[1];
                    gPending[free].height = c.muzzleOffset[2];
                    gPending[free].boneHint = c.gun.bone;
                }
                if (st.npcGunner && st.hostileGunner && st.hasNpcTarget) {
                    gPending[free].hasAimTarget = true;
                    memcpy(gPending[free].aimTarget, st.npcAim, sizeof(st.npcAim));
                }
            }
            ReleaseSRWLockExclusive(&gPendLock);
        }
        static int logged[4];
        if (logged[slot]++ < 3) {
            char tag[160];
            sprintf_s(tag, "[%s] shot %s from bone %08X +%.2f m (%s)", c.id.c_str(), c.weapons[wi].c_str(), bone, len, ok ? "fired" : "refused: empty clip?");
            LogFireMode(tag, fm);
        }
        return ok;
    }
    void ReportIncheonInfantryShot(void* actor);
    bool ConsumeIncheonNativeRifleCue(void* actor);

    static bool __fastcall HookShoot(void* gun, void* owner, void* aiming, uint32_t flags, void* sub, void* origin, const uint32_t* bone)
    {
        if (IncheonIntroActive()) return ConsumeIncheonNativeRifleCue(owner);
        if (tOwnShot || !gun) return gShoot(gun, owner, aiming, flags, sub, origin, bone);
        uint8_t* wti = WtiOfGun(gun);
        if (IsFlammenwerfer(wti)) {
            void* local = LocalPlayer();
            const bool player = local && (owner == local || gFlame.source == gun ||
                gun == GunComponentOf(TargetOf(local, 0x11)));
            if (!player || !gFireBullet || !gSetClipAmmo) return gShoot(gun, owner, aiming, flags & ~kShootTracer, sub, origin, bone);
            const double now = Now();
            if (gFlame.source == gun) {
                gFlame.lastRequest = now;
                return true;
            }
            if (gFlame.source) StopFlame();
            gFlame.source = gun;
            gFlame.mouse = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            gFlame.lastRequest = now;
            gFlame.lastEquipped = now;
            const uint8_t* mode = FireModeOfGun(gun);
            gFlame.fuelPeriod = mode ? Clamp(Rd<float>(mode, 0x10), .05f, .5f) : .12;
            gFlame.nextFuel = now + gFlame.fuelPeriod;
            const bool accepted = gShoot(gun, local, aiming, (flags & ~kShootTracer) | 1u, sub, origin, bone);
            if (!accepted) StopFlame();
            return accepted;
        }
        void* player = LocalPlayer();
        if (wti && player) {
            uint32_t uid = Rd<uint32_t>(wti, 0);
            Guard g;
            void* veh = TargetOf(player, kTargetVehicle);
            int c = veh ? CfgOf(veh) : -1;
            State* st = c >= 0 ? StateOf(veh) : nullptr;
            int wi = c >= 0 ? WeaponIndex(gCfg[c], uid) : -1;
            if (st && wi >= 0 && !gCfg[c].fireBones.empty()) {
                ApplyFireModeOverrides(gCfg[c]);
                FireFromVehicle(gun, owner ? owner : player, flags, sub, veh, gCfg[c], *st, wi, true);
                return false; // the stock call itself fires nothing (one barrel shot per cadence)
            }
        }
        const bool fired = gShoot(gun, owner, aiming, flags, sub, origin, bone);
        if (fired && owner && IncheonWeatherEnabled()) {
            ReportIncheonInfantryShot(owner);
            float at[3];
            if (WorldPos(owner, at)) ReportIncheonGunfire(at);
        }
        return fired;
    }
    static void __fastcall HookShotStage(void* gun, void* a2, void* a3, void* a4)
    {
        if (IncheonIntroActive()) return;
        Pending shot = {};
        if (gun && Rd<int>(gun, 0xE8) != -1) {
            AcquireSRWLockExclusive(&gPendLock);
            for (auto& p : gPending)
                if (p.gun == gun) { shot = p; p = {}; break; }
            ReleaseSRWLockExclusive(&gPendLock);
        }
        const bool flame = gun && IsFlammenwerfer(WtiOfGun(gun));
        if (!shot.gun && flame) shot = { gun, kFlameNozzleOffset, 0 };
        if (!shot.gun) { gShotStage(gun, a2, a3, a4); return; }
        MuzzleFrame muzzle{ shot.len };
        muzzle.lateral = shot.lateral;
        muzzle.height = shot.height;
        muzzle.boneHint = shot.boneHint;
        muzzle.hasAimTarget = shot.hasAimTarget;
        memcpy(muzzle.aimTarget, shot.aimTarget, sizeof(muzzle.aimTarget));
        auto* previousMuzzle = tMuzzleFrame;
        const bool previousFlame = tFlameShot;
        void* flameOrigin = flame && gFlame.source == gun ? Rd<void*>(gun, 0x100) : nullptr;
        tMuzzleFrame = &muzzle;
        tFlameShot = flame;
        gShotStage(gun, a2, a3, a4);
        tFlameShot = previousFlame;
        tMuzzleFrame = previousMuzzle;
        if (muzzle.drawn && flameOrigin && gFlame.source == gun) {
            gFlame.playerOrigin = flameOrigin == LocalPlayer();
            if (gFlame.playerOrigin || flameOrigin == Rd<void*>(gun, 0x28)) gFlame.bone = muzzle.bone;
        }
        if (muzzle.drawn && shot.flash && gCreateMuzzleFX) {
            auto* fx = reinterpret_cast<void*>(Base() + kFXManager); // static FXManager instance
            uint32_t instance = gCreateMuzzleFX(fx, shot.flash, muzzle.pos, muzzle.forward, 0xFFFFFFFFu, nullptr);
            static bool logged;
            if (!logged) {
                logged = true;
                Log("vehweapon: muzzle flash %08X at the barrel (instance %08X)", shot.flash, instance);
            }
        }
    }
    static void __fastcall HookBoneWorld(void* creature, int bone, float* out)
    {
        auto* muzzle = tMuzzleFrame;
        if (muzzle && !muzzle->drawn && muzzle->boneHint >= 0) bone = muzzle->boneHint;
        gBoneWorld(creature, bone, out);
        if (!muzzle || muzzle->drawn || !out) return;
        float n = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        if (n <= 1e-4f) return;
        for (int i = 0; i < 3; ++i) {
            muzzle->forward[i] = out[i] / n;
            out[12 + i] += muzzle->forward[i] * muzzle->advance +
                out[4 + i] * muzzle->lateral + out[8 + i] * muzzle->height;
            muzzle->pos[i] = out[12 + i];
        }
        // For NPC mounted gunners, align the live shot vector from the muzzle straight onto the
        // tracked target (when already within ~15 deg of the barrel) to eliminate 1-frame vehicle
        // movement lag, suspension bounce drift, and barrel-offset parallax.
        if (muzzle->hasAimTarget) {
            float dx = muzzle->aimTarget[0] - muzzle->pos[0];
            float dy = muzzle->aimTarget[1] - muzzle->pos[1];
            float dz = muzzle->aimTarget[2] - muzzle->pos[2];
            const float dn = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dn > 1.5f) {
                dx /= dn; dy /= dn; dz /= dn;
                const float dot = dx * muzzle->forward[0] + dy * muzzle->forward[1] + dz * muzzle->forward[2];
                if (dot > 0.965f) {
                    muzzle->forward[0] = dx; muzzle->forward[1] = dy; muzzle->forward[2] = dz;
                    // Rebuild orthonormal basis with row 0 = aim forward, row 2 ~ world up
                    float up[3] = { 0.f, 0.f, 1.f };
                    if (fabsf(dz) > 0.98f) { up[0] = 1.f; up[2] = 0.f; }
                    float r1[3] = { up[1] * dz - up[2] * dy, up[2] * dx - up[0] * dz, up[0] * dy - up[1] * dx };
                    const float n1 = sqrtf(r1[0] * r1[0] + r1[1] * r1[1] + r1[2] * r1[2]);
                    if (n1 > 1e-4f) {
                        r1[0] /= n1; r1[1] /= n1; r1[2] /= n1;
                        float r2[3] = { dy * r1[2] - dz * r1[1], dz * r1[0] - dx * r1[2], dx * r1[1] - dy * r1[0] };
                        out[0] = dx; out[1] = dy; out[2] = dz;
                        out[4] = r1[0]; out[5] = r1[1]; out[6] = r1[2];
                        out[8] = r2[0]; out[9] = r2[1]; out[10] = r2[2];
                    }
                }
            }
        }
        muzzle->drawn = true;
        muzzle->bone = bone;
    }

    // gunner: LMB fires the MG42 (the stock tree gives the passenger no fire path). The gun: the
    // mounted gun he holds if it is our set, else a loader-spawned MG42 object parked in the body
    static void* FindObjectByName(uint32_t uid)
    {
        return uid && gFindSimObject ? gFindSimObject(reinterpret_cast<void*>(Base() + kSimObjectManager), uid) : nullptr;
    }

    bool IncheonDialoguePose(void* actor, float* center, float* forward, bool crouched)
    {
        if (!actor || !gAnimComp || !gRigBoneIndex || !gBoneWorld) return false;
        void* anim = gAnimComp(actor);
        void* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        if (!creature || !Rd<void*>(creature, 0x1B8) || !Rd<void*>(creature, 0x1E8)) return false;
        void* rig = Rd<void*>(creature, 0x1E0);
        const auto* transform = Rd<uint8_t*>(actor, kSimObjectTransform);
        if (!rig || !transform) return false;
        const int head = gRigBoneIndex(rig, Hash32("BIP01 HEAD"));
        if (!WorldPos(actor, center)) return false;
        const float floor = center[2];
        center[2] += crouched ? 1.02f : 1.65f;
        if (head >= 0) {
            alignas(16) float world[16];
            gBoneWorld(creature, head, world);
            if (std::abs(world[12] - center[0]) < 1.f && std::abs(world[13] - center[1]) < 1.f &&
                world[14] > floor + .4f && world[14] < floor + 2.2f) {
                memcpy(center, world + 12, 3 * sizeof(float));
                center[2] += .065f;
            }
        }
        memcpy(forward, transform + kTransformWorld, 3 * sizeof(float));
        return true;
    }

    static bool BackpackPose(void* player, qMatrix44& pose)
    {
        void* anim = gAnimComp ? gAnimComp(player) : nullptr;
        void* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        if (!creature || !Rd<void*>(creature, 0x1B8) || !Rd<void*>(creature, 0x1E8)) return false;
        void* rig = Rd<void*>(creature, 0x1E0);
        if (!rig || !gRigBoneIndex || !gBoneWorld) return false;
        const uint32_t spine = 0xC1370681, neck = 0x7A930844, left = 0x66DAA3C6, right = 0x5079DA61;
        const uint32_t bones[] = { spine, neck, left, right };
        float positions[4][3];
        for (int i = 0; i < 4; ++i) {
            const int index = gRigBoneIndex(rig, bones[i]);
            if (index < 0) return false;
            alignas(16) float world[16];
            gBoneWorld(creature, index, world);
            memcpy(positions[i], world + 12, sizeof(positions[i]));
        }
        const auto normalize = [](float* v) {
            const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (!(n > 1e-4f)) return false;
            for (int i = 0; i < 3; ++i) v[i] /= n;
            return true;
        };
        const auto cross = [](const float* a, const float* b, float* out) {
            out[0] = a[1] * b[2] - a[2] * b[1];
            out[1] = a[2] * b[0] - a[0] * b[2];
            out[2] = a[0] * b[1] - a[1] * b[0];
        };
        pose = {};
        for (int i = 0; i < 3; ++i) {
            pose.m[0][i] = positions[3][i] - positions[2][i];
            pose.m[2][i] = positions[1][i] - positions[0][i];
        }
        if (!normalize(pose.m[2])) return false;
        cross(pose.m[2], pose.m[0], pose.m[1]);
        if (!normalize(pose.m[1])) return false;
        cross(pose.m[1], pose.m[2], pose.m[0]);
        memcpy(pose.m[3], positions[0], sizeof(positions[0]));
        pose.m[3][3] = 1.0f;
        return true;
    }

    static void UpdateFlameBackpack()
    {
        if (!gFlammenwerferWeapon || !gBackpackWorldTransform || !gDeleteSO || !gFindSimObject ||
            !gGetOrm || !gPreload || !gReleaseCritical || !gIsLoaded || !gPropFromSym || !gSpawn) return;
        static void* pending;
        static uint32_t modelUid;
        static double retryAt;
        static unsigned serial;
        void* player = LocalPlayer();
        void* gun = GunComponentOf(TargetOf(player, 0x11));
        void* pack = FindObjectByName(modelUid);
        if (!IsFlammenwerfer(WtiOfGun(gun))) {
            if (pack) gDeleteSO(pack);
            modelUid = 0;
            if (pending) {
                if (void* orm = gGetOrm()) gReleaseCritical(orm, pending);
                pending = nullptr;
            }
            retryAt = 0;
            return;
        }
        alignas(16) qMatrix44 pose;
        if (!BackpackPose(player, pose)) return;
        if (pack) {
            if (!DisablePropCollision(pack)) return;
            if (void* transform = Rd<void*>(pack, kSimObjectTransform)) gBackpackWorldTransform(transform, &pose);
            return;
        }
        const double now = Now();
        if (now < retryAt) return;
        void* orm = gGetOrm();
        if (!orm) return;
        if (!pending) {
            const qSymbol set{ Hash32("object-physical-prop-StreamedObject-SDMOD_FlammenwerferFuelPack") };
            pending = gPropFromSym(&set);
            if (!pending) { retryAt = now + 1; return; }
            gPreload(orm, pending);
        }
        if (!gIsLoaded(orm, pending)) return;
        char name[64];
        sprintf_s(name, "sdmod_flammenwerfer_backpack_%u", serial++);
        // Apply the no-collision layer before the streamed prop comes near the player.
        pose.m[3][2] += 4.0f;
        void* spawned = gSpawn(qSymbol{ Hash32(name) }, pending, pose, 0, nullptr, nullptr);
        if (spawned && !DisablePropCollision(spawned)) {
            gDeleteSO(spawned);
            spawned = nullptr;
        }
        gReleaseCritical(orm, pending);
        pending = nullptr;
        modelUid = spawned ? Rd<uint32_t>(spawned, 0x48) : 0;
        retryAt = now + .5;
        if (spawned) Log("flammenwerfer: fuel backpack equipped (%08X)", modelUid);
    }

    static void* InventoryOf(void* so);

    static void GunnerFire(void* so, void* player, Cfg& c, State& st, bool pressed, bool npc = false)
    {
        if (!gShoot || c.weaponSyms.empty()) return;
        ApplyFireModeOverrides(c);
        void* gun = nullptr;
        void* held = GunComponentOf(TargetOf(player, 0x11));
        uint8_t* wti = WtiOfGun(held);
        if (wti && Rd<uint32_t>(wti, 0) == c.weaponSyms[0].mUID)
            gun = held;
        const bool missionNpc = npc && IncheonSessionActive();
        const bool unlimited = missionNpc && c.id == "sturmwagen";
        if (!gun && st.gunUid) {
            if (auto* weapon = FindObjectByName(st.gunUid)) {
                gun = GunComponentOf(weapon);
            } else if (missionNpc) {
                st.gunUid = 0;
                st.gunResolved = false;
                st.gunStatusLogged = false;
                st.gunFrames = 0;
                st.nextMountedGunSpawn = Now() + .25;
            }
        }

        // Use the same main-thread spawn path as other mod objects. Do not keep the pointer
        // returned by SpawnObject across frames because streamed props can be deleted or reused.
        if (!gun && !st.gunUid && Now() >= st.nextMountedGunSpawn && gFindSimObject && gGetOrm && gPreload && gIsLoaded && gSpawn && gPropFromSym) {
            void* orm = gGetOrm();
            if (!st.gunProps && orm) {
                st.gunProps = gPropFromSym(&c.weaponSyms[0]);
                if (st.gunProps) {
                    gPreload(orm, st.gunProps);
                    st.gunFrames = 0;
                    st.mountedGunRequestedAt = Now();
                }
            }
            void* readyProps = nullptr;
            if (orm && st.gunProps && st.gunFrames >= 0) {
                if (gIsLoaded(orm, st.gunProps)) {
                    readyProps = st.gunProps;
                } else if (unlimited && Now() - st.mountedGunRequestedAt >= 5.0) {
                    // Use a resident firearm's fire component while the hidden custom
                    // rifle streams. Model, muzzle and sound still come from the scout.
                    static const qSymbol alternatives[] = {
                        {Hash32("object-physical-weapon-firearm-rifle-assault_vehiclemounted")},
                        {Hash32("object-physical-weapon-firearm-rifle-SDMOD_M1Garand")},
                        {Hash32("object-physical-weapon-firearm-smg-SDMOD_PPSh41")}
                    };
                    for (const auto& alternative : alternatives) {
                        auto* properties = gPropFromSym(&alternative);
                        if (properties && gIsLoaded(orm, properties)) {
                            readyProps = properties;
                            break;
                        }
                    }
                }
            }
            if (readyProps) {
                const float parked[3] = { 0, 0, 0.35f };
                float world[3];
                uint8_t* tn = Rd<uint8_t*>(so, kSimObjectTransform);
                if (tn && ModelToWorld(so, parked, world)) {
                    qMatrix44 xf;
                    memcpy(&xf, tn + kTransformWorld, sizeof(xf));
                    memcpy(xf.m[3], world, sizeof(world));
                    static unsigned serial;
                    char name[64];
                    sprintf_s(name, "sdmod_vehweapon_gun_%u", serial++);
                    void* spawned = gSpawn(qSymbol{ Hash32(name) }, readyProps, xf, 0, nullptr, nullptr);
                    bool equipped = false;
                    if (spawned) {
                        st.gunUid = Rd<uint32_t>(spawned, 0x48);
                        // A mounted-only weapon does not stay alive as a loose world prop.
                        // Attach it through the same inventory slot the stock hardpoint uses.
                        void* inv = InventoryOf(player);
                        equipped = inv && gEquip && gEquip(inv, spawned);
                        if (equipped && gHideItem) {
                            alignas(16) uint8_t ctx[0x18] = {};
                            *reinterpret_cast<void**>(ctx + 0x10) = spawned;
                            gHideItem(nullptr, ctx);
                        }
                        gun = GunComponentOf(spawned);
                    }
                    if (!missionNpc) {
                        if (gReleaseCritical) gReleaseCritical(orm, st.gunProps);
                        st.gunFrames = -1;
                    }
                    st.nextMountedGunSpawn = Now() + .5;
                    Log("vehweapon: [%s] mounted weapon spawned -> %p (name UID %08X, equipped %d, gun %p, native fallback %d)",
                        c.id.c_str(), spawned, st.gunUid, equipped, gun, readyProps != st.gunProps);
                }
            }
        }
        if (gun && !st.gunResolved) {
            auto* mode = FireModeOfGun(gun);
            if (mode && gun != held && gSetClipAmmo)
                gSetClipAmmo(gun, Rd<int>(mode, 8));
            Log("vehweapon: [%s] mounted gun component ready (%p)", c.id.c_str(), gun);
            st.gunResolved = true;
        }
        if (pressed && gun) {
            if (FireFromVehicle(gun, player, 0, nullptr, so, c, st, 0, true, unlimited)) {
                const char* audioId = c.id == "halftrack" ? "sturmwagen" : c.id.c_str();
                if (npc) {
                    if (!st.npcRoundLogged) {
                        st.npcRoundLogged = true;
                        Log("vehweapon: [%s] NPC gunner fired at %08X", c.id.c_str(), st.npcTargetUid);
                    }
                    if (unlimited && !st.npcBurstFired) {
                        st.npcBurstFired = true;
                        ++st.npcBursts;
                        if (st.npcBursts <= 12 || st.npcBursts % 10 == 0)
                            Log("incheon: scout fired burst %u (%08X)", st.npcBursts, Rd<uint32_t>(so, 0x48));
                    }
                    AudioPlayMountedRound(audioId, so);
                } else {
                    if (!st.burstEntity) st.burstEntity = AudioStartMountedBurst(audioId, so);
                    st.lastBurstRound = Now();
                }
            }
        } else if (pressed && !st.gunStatusLogged) {
            Log("vehweapon: [%s] fire input received while the mounted weapon is unavailable (object %p)", c.id.c_str(), FindObjectByName(st.gunUid));
            st.gunStatusLogged = true;
        }
        if (st.burstEntity && (!pressed || Now() - st.lastBurstRound > 0.25)) {
            AudioStopBurst(c.id == "halftrack" ? "sturmwagen" : c.id.c_str(), st.burstEntity);
            st.burstEntity = 0;
        }
        if (!pressed && !npc) st.burstRounds[0] = 0;
    }

    // Keep the mission-spawned car parked until the player is manning its gun.
    // Installing CarAI earlier lets the ambient traffic system relocate or recycle it.
    static constexpr Func kRemoveDriverComponent = { "SimObjectManager::DestroyComponent", 0, 0x1906B0, "48 85 D2 74 33 53 48 83 EC 20" };
    static constexpr Func kSwitchToAiDriver = { "VehicleUtil::SwitchToAiDriver", 0, 0x68A2B0, "48 8B C4 57 48 83 EC 60 48 C7 40 C8 FE FF FF FF" };
    static constexpr Func kSetAiDriver = { "VehicleDriverInterface::SetDriver", 0, 0x68A700, "4C 8D 81 E8 00 00 00 49 83 78 10 00" };
    static constexpr Func kSetDrivingMode = { "AiDriverComponent::SetDrivingMode", 0, 0x658D40, "4C 8B C1 39 91 48 03 00 00" };
    using SwitchToAiDriver = void*(__fastcall*)(void*, void*, bool);
    using SetAiDriver = void(__fastcall*)(void*, void*);
    using SetDrivingMode = void(__fastcall*)(void*, unsigned);
    struct CrewLink { CrewLink* prev; CrewLink* next; };
    struct TroopReference {
        CrewLink link{};
        void* actor = nullptr; // qSafePointer clears the pointer immediately after its list node.
    };
    static_assert(offsetof(TroopReference, actor) == sizeof(CrewLink));
    struct GunnerVehicle
    {
        CrewLink link{};
        void* vehicle = nullptr; // UFG qSafePointer slot. SimObject destruction clears it.
        CrewLink driverLink{};
        void* driver = nullptr;
        CrewLink gunnerLink{};
        void* gunner = nullptr;
        bool hostile = false;
        int config = -1;
        uint32_t uid = 0;
        std::string vehicleModel;
        bool crew = false;
        bool trafficStarted = false;
        bool physicsLocked = false;
        bool physicsWarningLogged = false;
        bool retiringWreck = false;
        bool engineAudioRequested = false;
        double nextPhysicsCheck = 0;
        bool released = false;
        bool measureTraffic = false;
        bool trafficSampleLogged = false;
        std::vector<qMatrix44> route;
        size_t waypoint = 0;
        unsigned routeSamples = 0;
        double nextRouteSample = 0;
        float start[3] = {};
        double nextCrewCheck = 0;
        bool reinforcements = false;
        bool troopsDropped = false;
        double boardingStarted = 0;
        double nextBoardingCheck = 0;
        bool nativePassengersReady = false;
        double dropStarted = 0;
        double nextDismountCheck = 0;
        unsigned dismounted = 0;
        double lastRouteMovement = 0;
        float routePosition[3]{};
        float patrolDistance = 0;
        double routeRecoveryUntil = 0;
        TroopReference troops[3]{};
        uint8_t priorProtection[5]{};
    };
    static std::list<GunnerVehicle> gGunnerVehicles;

    static int RegisteredVehicleConfig(void* so)
    {
        for (const auto& entry : gGunnerVehicles)
            if (entry.vehicle == so) return entry.config;
        return -1;
    }

    static auto FindCrew(uint32_t uid)
    {
        auto it = gGunnerVehicles.begin();
        while (it != gGunnerVehicles.end() && it->uid != uid) ++it;
        return it;
    }

    bool VehWeaponCrewWaiting(uint32_t uid)
    {
        auto it = FindCrew(uid);
        return it != gGunnerVehicles.end() && it->vehicle && it->crew;
    }

    static void LinkCrewObject(CrewLink& link, void* object)
    {
        // qSafePointer link insertion, as in VehicleOccupantComponent::AddOccupant.
        auto* list = reinterpret_cast<CrewLink*>(static_cast<uint8_t*>(object) + 8);
        link = { list->prev, list };
        list->prev->next = &link;
        list->prev = &link;
    }

    static void SetRiderProtection(void* actor, uint8_t& prior, bool protect);

    static void RemoveGunnerVehicle(std::list<GunnerVehicle>::iterator it)
    {
        if (it->reinforcements && !it->troopsDropped) {
            SetRiderProtection(it->driver, it->priorProtection[4], false);
            for (size_t i = 0; i < _countof(it->troops); ++i)
                SetRiderProtection(it->troops[i].actor, it->priorProtection[i], false);
        }
        if (it->vehicle) {
            it->link.prev->next = it->link.next;
            it->link.next->prev = it->link.prev;
        }
        if (it->driver) {
            it->driverLink.prev->next = it->driverLink.next;
            it->driverLink.next->prev = it->driverLink.prev;
        }
        if (it->gunner) {
            it->gunnerLink.prev->next = it->gunnerLink.next;
            it->gunnerLink.next->prev = it->gunnerLink.prev;
        }
        for (size_t i = 0; i < _countof(it->troops); ++i) {
            if (!it->troops[i].actor) continue;
            auto& link = it->troops[i].link;
            link.prev->next = link.next;
            link.next->prev = link.prev;
        }
        gGunnerVehicles.erase(it);
    }

    static constexpr Func kUnrequestStimuli = { "StimulusReceiverComponent::UnrequestAllStimuli", 0, 0x38AE70, "48 89 5C 24 08 48 89 6C 24 10 48 89 74" };
    static constexpr Func kUnparkCrew = { "AiDriverComponent::SetParked", 0, 0x6597D0, "40 53 48 83 EC 40 48 8B D9 38 91 B9 05" };

    void ClearIncheonActorStimuli(void* object)
    {
        using Unrequest = void(__fastcall*)(void*);
        static auto unrequest = reinterpret_cast<Unrequest>(Resolve(kUnrequestStimuli));
        auto* components = object ? Rd<void*>(object, 0x68) : nullptr;
        auto* receiver = components ? Rd<void*>(components, 0xB0) : nullptr;
        if (unrequest && receiver && Rd<uintptr_t>(receiver, 0) == Base() + 0x1768C38 &&
            Rd<uint8_t>(receiver, 0x420)) unrequest(receiver);
    }

    bool IsLivingSimObject(void* object)
    {
        auto* components = object ? Rd<void*>(object, 0x68) : nullptr;
        auto* health = components ? Rd<void*>(components, 0x60) : nullptr;
        return health && (Rd<uint32_t>(health, 0x18) & 0xFE000000u) == 0xAA000000u && Rd<float>(health, 0x54) > 0;
    }

    static void SetRiderProtection(void* actor, uint8_t& prior, bool protect)
    {
        auto* components = actor ? Rd<void*>(actor, 0x68) : nullptr;
        auto* health = components ? Rd<uint8_t*>(components, 0x60) : nullptr;
        if (!health) return;
        if (protect) prior = health[0x75];
        health[0x75] = protect ? 1 : prior;
    }

    void VehWeaponRegisterVehicle(void* vehicle, uint32_t uid, const qMatrix44& spawn, bool crew, bool hostile, const std::string& config,
        const std::string& driverSet, const std::string& gunnerSet, const std::vector<qMatrix44>& route, bool reinforcements, bool civilianDriver, const std::string& vehicleModel)
    {
        Guard guard;
        int hint = -1;
        for (size_t i = 0; !config.empty() && i < gCfg.size(); ++i)
            if (config == gCfg[i].id) { hint = static_cast<int>(i); break; }
        int index = CfgOf(vehicle, hint);
        const bool hasGunnerSeat = index >= 0 && gCfg[index].gunnerKey &&
            gCfg[index].gunnerSeat >= 5 && gCfg[index].gunnerSeat <= 8;
        const bool sceneDriver = crew && !driverSet.empty();
        const bool canSeatCrew = gForceEnter && (hasGunnerSeat || (sceneDriver && (!hostile || index >= 0)));
        if (!canSeatCrew) {
            if (crew || !config.empty()) Log("vehweapon: spawn %08X has no usable gunner configuration (%s)", uid, config.c_str());
            if (vehicleModel.empty()) return;
        }
        auto& entry = gGunnerVehicles.emplace_back();
        entry.vehicle = vehicle;
        entry.uid = uid;
        entry.vehicleModel = vehicleModel;
        entry.config = index;
        LinkCrewObject(entry.link, vehicle);
        if (!crew || !canSeatCrew) return;
        entry.hostile = hostile;
        entry.released = sceneDriver;
        entry.reinforcements = reinforcements && !route.empty() && gSeatDetach;
        entry.route = route;
        entry.measureTraffic = sceneDriver;
        if (sceneDriver) memcpy(entry.start, spawn.m[3], sizeof(entry.start));
        entry.crew = QueueVehicleCrew(uid, hostile, false, spawn, sceneDriver ? driverSet.c_str() : nullptr,
            sceneDriver, nullptr, entry.reinforcements ? 4 : 0, civilianDriver);
        if (entry.crew && (hostile || !gunnerSet.empty()) && hasGunnerSeat) {
            const char* sceneName = sceneDriver && !route.empty() ? (hostile ? "quay_vehicle_gunner" : "allied_vehicle_gunner") : nullptr;
            if (!QueueVehicleCrew(uid, hostile, true, spawn, gunnerSet.empty() ? nullptr : gunnerSet.c_str(), sceneDriver, sceneName))
                Log("vehweapon: could not load gunner for %08X", uid);
        }
        if (entry.crew) Log("vehweapon: crewed vehicle %08X is waiting at its spawn point", uid);
        else Log("vehweapon: could not load a driver for crewed vehicle %08X", uid);
    }

    bool IncreaseIncheonCrewHealth(void* actor, float multiplier);

    static bool IsIncheonScoutCrew(const GunnerVehicle& crew)
    {
        return !crew.route.empty() && crew.config >= 0 &&
            (gCfg[crew.config].id == "sturmwagen" || gCfg[crew.config].id == "halftrack");
    }

    void VehWeaponSeatCrew(uint32_t uid, void* actor, bool gunner)
    {
        auto it = FindCrew(uid);
        if (it == gGunnerVehicles.end() || !it->vehicle || !it->crew) return;
        auto& occupant = gunner ? it->gunner : it->driver;
        auto& link = gunner ? it->gunnerLink : it->driverLink;
        occupant = actor;
        LinkCrewObject(link, actor);
        ClearIncheonActorStimuli(actor);
        const int seat = gunner ? gCfg[it->config].gunnerSeat : 4;
        gForceEnter(actor, it->vehicle, seat, gunner && gCfg[it->config].enterFlag, true, false);
        if (IsIncheonScoutCrew(*it) || (it->config >= 0 && (gCfg[it->config].id == "t34_85" || gCfg[it->config].id == "is2" || gCfg[it->config].id == "tank"))) {
            const float multiplier = gunner ? 3.5f : 3.25f;
            if (IncreaseIncheonCrewHealth(actor, multiplier))
                Log("incheon: armored crew %s health increased to %.2fx", gunner ? "gunner" : "driver", multiplier);
        }
        if (it->reinforcements && !gunner) SetRiderProtection(actor, it->priorProtection[4], true);
        Log("vehweapon: seated %s %p in crewed vehicle %08X", gunner ? "gunner" : "driver", actor, uid);
    }

    static void FitReinforcementSeats(GunnerVehicle& entry)
    {
        static constexpr struct {
            const char* bone;
            float position[3];
        } mounts[] = {
            // Raised 0.38 m: at 1.20 the passengers sat inside the bed floor.
            {"C_SEATSYNC02", {-.96f, -.48f, 1.58f}},
            {"C_SEATSYNC03", {-1.98f, -.48f, 1.58f}},
            {"C_SEATSYNC04", {-1.98f, .48f, 1.58f}},
            {"C_FEETSYNC02", {-1.38f, -.48f, 1.25f}},
            {"C_FEETSYNC03", {-2.40f, -.48f, 1.25f}},
            {"C_FEETSYNC04", {-2.40f, .48f, 1.25f}},
        };
        auto* pose = VehiclePose(entry.vehicle);
        if (!pose || !gRigBoneIndex || !gGetLS || !gSetLS) return;
        auto* anim = gAnimComp(entry.vehicle);
        auto* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
        auto* rig = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
        if (!rig) return;
        for (const auto& mount : mounts) {
            const int index = gRigBoneIndex(rig, Hash32(mount.bone));
            if (index < 0) continue;
            if (const auto* rest = gGetLS(pose, index)) {
                auto fitted = *rest;
                memcpy(fitted.t, mount.position, sizeof(mount.position));
                gSetLS(pose, index, &fitted);
            }
        }
    }

    bool PlaceIncheonActor(void* actor, const float* position);

    static bool IncheonPassengerInSeat(void* actor, void* vehicle, int seat)
    {
        auto* occupant = actor && gGetComp ? gGetComp(actor, kCharacterOccupantType) : nullptr;
        return occupant && Rd<void*>(occupant, 0x78) == vehicle && Rd<int>(occupant, 0x50) == seat;
    }

    void ReleaseIncheonReinforcement(void* actor, unsigned index);

    void SeatIncheonReinforcement(uint32_t uid, void* actor, int seat)
    {
        auto entry = FindCrew(uid);
        if (entry == gGunnerVehicles.end() || !entry->vehicle || seat < 5 ||
            seat >= 5 + static_cast<int>(_countof(entry->troops))) return;
        const auto i = seat - 5;
        if (entry->troopsDropped || entry->dropStarted) {
            ReleaseIncheonReinforcement(actor, static_cast<unsigned>(i));
            return;
        }
        auto& troop = entry->troops[i];
        troop.actor = actor;
        LinkCrewObject(troop.link, actor);
        SetRiderProtection(actor, entry->priorProtection[i], true);
        FitReinforcementSeats(*entry);
        gForceEnter(actor, entry->vehicle, seat, false, true, false);
        Log("incheon: reinforcement seat %d native occupant=%d", seat, IncheonPassengerInSeat(actor, entry->vehicle, seat));
    }

    void IncheonBackupNotification();

    static void DropReinforcements(GunnerVehicle& entry)
    {
        static constexpr Func exitVehicle = {"VehicleUtil::ExitVehicleNow", 0, 0x679040,
            "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 68 A1"};
        using ExitVehicle = void(__fastcall*)(void*, bool, bool, bool);
        static const auto leave = reinterpret_cast<ExitVehicle>(Resolve(exitVehicle));
        if (!leave) return;
        bool stillAboard = false;
        for (size_t i = 0; i < _countof(entry.troops); ++i) {
            auto* actor = entry.troops[i].actor;
            const unsigned mask = 1u << i;
            if ((entry.dismounted & mask) || !IsLivingSimObject(actor)) continue;
            if (OccupiedVehicle(actor) == entry.vehicle) {
                leave(actor, false, true, false);
                if (OccupiedVehicle(actor) == entry.vehicle && gSeatDetach) gSeatDetach(actor);
            }
            if (OccupiedVehicle(actor)) {
                stillAboard = true;
                continue;
            }
            const float edge[] = {-3.55f - static_cast<float>(i / 2), i % 2 ? 1.1f : -1.1f, 0.f};
            float position[3];
            float ground;
            if (ModelToWorld(entry.vehicle, edge, position) && IncheonGroundHeight(position, ground)) {
                // Released at tailgate height just behind the truck so each soldier drops off
                // the back and lands, instead of appearing on the ground beside it.
                position[2] = ground + 1.05f;
                PlaceIncheonActor(actor, position);
            }
            SetRiderProtection(actor, entry.priorProtection[i], false);
            ReleaseIncheonReinforcement(actor, static_cast<unsigned>(i));
            entry.dismounted |= mask;
        }
        constexpr unsigned driverMask = 1u << 4;
        if (!(entry.dismounted & driverMask) && IsLivingSimObject(entry.driver)) {
            if (OccupiedVehicle(entry.driver) == entry.vehicle) {
                leave(entry.driver, true, true, false);
                if (OccupiedVehicle(entry.driver) == entry.vehicle && gSeatDetach)
                    gSeatDetach(entry.driver);
            }
            if (OccupiedVehicle(entry.driver)) {
                stillAboard = true;
            } else {
                const float cabExit[] = {.7f, 1.9f, 0.f};
                float position[3];
                float ground;
                if (ModelToWorld(entry.vehicle, cabExit, position) && IncheonGroundHeight(position, ground)) {
                    position[2] = ground + .12f;
                    PlaceIncheonActor(entry.driver, position);
                }
                SetRiderProtection(entry.driver, entry.priorProtection[4], false);
                ReleaseIncheonReinforcement(entry.driver, 4);
                entry.dismounted |= driverMask;
            }
        }
        if (stillAboard) return;
        entry.troopsDropped = true;
        unsigned released = 0;
        for (size_t i = 0; i < _countof(entry.troops); ++i) released += (entry.dismounted >> i) & 1u;
        if (released) IncheonBackupNotification();
        Log("incheon: reinforcement truck delivered %u soldiers, driver dismounted (%d)",
            released, (entry.dismounted & driverMask) != 0);
    }

    static void ApplyIncheonDestination(void* road, const qMatrix44& point)
    {
        static constexpr Func destination = { "RoadSpaceComponent::SetCarDestination", 0, 0x6587A0,
            "48 85 D2 75 61 F3 0F 10 0D E7 2A D0 01" };
        static auto set = reinterpret_cast<void(__fastcall*)(void*, const qMatrix44&)>(Resolve(destination));
        if (set && road) set(road, point);
    }

    static constexpr Func kDriverDesiredSpeed{"AiDriverComponent::UpdateDesiredSpeed", 0, 0x660EC0,
        "48 89 74 24 10 57 48 83 EC 50 48 8B 91 58 01 00 00"};
    static void(__fastcall* gDriverDesiredSpeed)(void*, float);

    static constexpr Func kTrafficVehicleSpeed{"Traffic vehicle speed", 0, 0x67A880,
        "48 8B 89 A8 01 00 00 48 85 C9 74 10"};
    static float(__fastcall* gTrafficVehicleSpeed)(void*);

    static float __fastcall HookTrafficVehicleSpeed(void* trafficVehicle)
    {
        if (IncheonSessionActive()) {
            const auto* mover = Rd<void*>(trafficVehicle, 0x1A8);
            const auto* physics = mover ? Rd<void*>(mover, 0x288) : nullptr;
            const auto* body = physics ? Rd<void*>(physics, 0x60) : nullptr;
            // The native query accepts a missing mover or physics component, but
            // assumes the body has either a live entity or its fallback motion data.
            if (physics && (!body || (!Rd<void*>(body, 0xA8) && !Rd<void*>(body, 0xA0)))) {
                static volatile LONG logged;
                if (InterlockedExchange(&logged, 1) == 0)
                    Log("incheon: treated a streaming traffic body as stationary");
                return 0.f;
            }
        }
        return gTrafficVehicleSpeed(trafficVehicle);
    }

    static void __fastcall HookDriverDesiredSpeed(void* ai, float dt)
    {
        bool scoutRecovery = false;
        bool dropBraking = false;
        if (IncheonSessionActive()) {
            Guard guard;
            const auto* vehicle = Rd<void*>(ai, 0x28);
            const auto* seatedDriver = Rd<void*>(ai, 0xF8);
            const auto entry = std::find_if(gGunnerVehicles.begin(), gGunnerVehicles.end(),
                [&](const GunnerVehicle& crew) {
                    return vehicle && crew.vehicle == vehicle && crew.trafficStarted &&
                        crew.driver && crew.driver == seatedDriver && !crew.route.empty() &&
                        !crew.troopsDropped;
                });
            if (entry != gGunnerVehicles.end() && IsLivingSimObject(entry->driver)) {
                // Keep mode 5 (GoTo) locked on every update so ActionTree never reverts to HK ambient road mode.
                static const auto setMode = reinterpret_cast<SetDrivingMode>(Resolve(kSetDrivingMode));
                if (setMode && Rd<unsigned>(ai, 0x348) != 5) setMode(ai, 5);
                ApplyIncheonDestination(Rd<void*>(ai, 0x158), entry->route[entry->waypoint]);
                const bool stop = entry->dropStarted ||
                    (entry->reinforcements && entry->waypoint + 1 == entry->route.size());
                auto* state = static_cast<uint8_t*>(ai);
                state[0x5D2] = stop; // m_GoToSlowDownForDestination
                state[0x5D3] = stop; // m_GoToStopAtEnabled
                state[0x5F8] = 0;    // m_StopAtUseDestinationDirection
                dropBraking = entry->dropStarted;
                scoutRecovery = !dropBraking && Now() < entry->routeRecoveryUntil;
            }
        }
        gDriverDesiredSpeed(ai, dt);
        if (dropBraking) {
            *reinterpret_cast<float*>(static_cast<uint8_t*>(ai) + 0x41C) = 0.0f;
        } else if (scoutRecovery) {
            // Feed a solid rolling speed to the native controller during a stalled turn.
            auto& desired = *reinterpret_cast<float*>(static_cast<uint8_t*>(ai) + 0x41C);
            if (desired >= 0.f && desired < 4.5f) desired = 4.5f;
        }
    }

    static void* IncheonVehicleMover(void* vehicle)
    {
        if (!vehicle) return nullptr;
        const auto* components = Rd<uint8_t*>(vehicle, 0x68);
        const auto count = Rd<uint32_t>(vehicle, 0x60);
        if (!components || count > 128) return nullptr;
        // These are the GOG base mover and CarPhysicsMoverComponent vtables.
        // The type ID query can return another component in the same group.
        for (uint32_t slot = 0; slot < count; ++slot) {
            auto* component = Rd<void*>(components, slot * 0x10);
            if (!component) continue;
            const auto vtable = Rd<uintptr_t>(component, 0) - Base();
            if (vtable == 0x17F5D38 || vtable == 0x17F7408) return component;
        }
        return nullptr;
    }

    static bool IncheonVehicleStopped(void* vehicle)
    {
        const auto* mover = IncheonVehicleMover(vehicle);
        const auto* physics = mover ? Rd<void*>(mover, 0x288) : nullptr;
        if (!physics) return false;
        const auto type = Rd<uintptr_t>(physics, 0) - Base();
        if (type != 0x1798188 && type != 0x1797BA8) return false;
        const auto* body = Rd<void*>(physics, 0x60);
        const auto* entity = body ? Rd<void*>(body, 0xA8) : nullptr;
        // hkpEntity::m_motion + hkpMotion::m_linearVelocity.
        return entity && hypotf(Rd<float>(entity, 0x230), Rd<float>(entity, 0x234)) < .65f;
    }

    static void RetainArmedVehiclePhysics(State& st, const char* cfgId, double now)
    {
        if (st.physicsLocked || !st.so || now < st.nextPhysicsCheck) return;
        st.nextPhysicsCheck = now + 0.35;
        const char* modelName = nullptr;
        if (!strcmp(cfgId, "t34_85")) modelName = "KWT3485";
        else if (!strcmp(cfgId, "is2")) modelName = "KWIS2";
        else if (!strcmp(cfgId, "halftrack")) modelName = "HALFTRACK";
        else if (!strcmp(cfgId, "tank")) modelName = "TANKPZ3";
        else if (!strcmp(cfgId, "sturmwagen")) modelName = "STURMWAGEN";
        if (!modelName) { st.physicsLocked = true; return; }
        auto* mover = IncheonVehicleMover(st.so);
        if (!mover || Rd<void*>(mover, 0x28) != st.so) return;

        static constexpr Func lockLod{"VehicleMoverInterface::LockHighLod", 0, 0x67FE20,
            "48 89 5C 24 08 57 48 83 EC 30 8B 81 80 03 00 00"};
        static constexpr Func reloadMover{"PhysicsMoverInterface::Reload", 0, 0x689330,
            "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF"};
        static constexpr Func hashSuffix{"qStringHashUpper", 0, 0x18BB00,
            "44 8B C2 4C 8B C9 48 85 C9 74 51"};
        static constexpr Func lookupResource{"CollisionMeshData::Find", 0, 0xC0AA0,
            "85 D2 75 03 33 C0 C3 48 83 C1 08"};
        static constexpr Func assignModel{"qString::Set", 0, 0x17CA30,
            "48 83 EC 38 48 85 D2 74 29"};
        static auto lockHighLod = reinterpret_cast<void(__fastcall*)(void*, int, float)>(Resolve(lockLod));
        static auto reload = reinterpret_cast<void(__fastcall*)(void*, int)>(Resolve(reloadMover));
        static const auto hash = reinterpret_cast<uint32_t(__fastcall*)(const char*, uint32_t)>(Resolve(hashSuffix));
        static const auto lookup = reinterpret_cast<void*(__fastcall*)(void*, uint32_t)>(Resolve(lookupResource));
        static const auto assign = reinterpret_cast<void(__fastcall*)(void*, const char*)>(Resolve(assignModel));
        if (!lockHighLod || !reload || !hash || !lookup || !assign || Rd<unsigned>(mover, 0xE0) == UINT32_MAX)
            return;

        const auto modelUid = hash(modelName, UINT32_MAX);
        const auto bodyUid = hash("_Body_P", modelUid);
        auto* registry = *reinterpret_cast<void**>(Base() + 0x216B2C8);
        const auto* resource = registry ? lookup(registry, bodyUid) : nullptr;
        const auto coverUid = resource ? Rd<uint32_t>(resource, 0x54) : 0;
        if (!resource) return;
        if (coverUid && coverUid != bodyUid) {
            Log("vehweapon: [%s] skipping reload: stale CollisionMeshData cover=%08X != body=%08X (rebuild %s with current sdpack)",
                cfgId, coverUid, bodyUid, modelName);
            st.physicsLocked = true;
            return;
        }

        auto* model = static_cast<uint8_t*>(mover) + 0x250;
        auto& cachedUid = *reinterpret_cast<uint32_t*>(model + 0x24);
        auto hasLivePhysics = [&]() -> bool {
            const auto* phys = Rd<void*>(mover, 0x288);
            if (!phys) return false;
            const auto vt = Rd<uintptr_t>(phys, 0) - Base();
            if (vt != 0x1798188 && vt != 0x1797BA8) return false;
            const auto* b = Rd<void*>(phys, 0x60);
            return b && Rd<void*>(b, 0xA8);
        };
        if (!hasLivePhysics() || cachedUid != modelUid) {
            const auto* previousName = Rd<const char*>(model, 0x18);
            const std::string donorName = previousName ? previousName : "";
            const auto donorUid = cachedUid;
            assign(model, modelName);
            cachedUid = modelUid;
            reload(mover, 0);
            lockHighLod(mover, 0 /* FOREVER */, 0.f);
            if (!hasLivePhysics()) {
                assign(model, donorName.c_str());
                cachedUid = donorUid;
                return;
            }
        }
        lockHighLod(mover, 0 /* FOREVER */, 0.f);
        if (!hasLivePhysics()) return;
        st.physicsLocked = true;
        Log("vehweapon: [%s] locked high-LOD Havok physics chassis (%s) on %p (cover=%08X body=%08X)",
            cfgId, modelName, st.so, coverUid, bodyUid);
    }

    static void RetainIncheonVehiclePhysics(GunnerVehicle& entry, double now)
    {
        if (entry.vehicleModel.empty() || entry.physicsLocked || now < entry.nextPhysicsCheck) return;
        entry.nextPhysicsCheck = now + 0.5;
        auto* mover = IncheonVehicleMover(entry.vehicle);
        if (!mover || Rd<void*>(mover, 0x28) != entry.vehicle) return;

        static constexpr Func lockLod{"VehicleMoverInterface::LockHighLod", 0, 0x67FE20,
            "48 89 5C 24 08 57 48 83 EC 30 8B 81 80 03 00 00"};
        static constexpr Func reloadMover{"PhysicsMoverInterface::Reload", 0, 0x689330,
            "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF"};
        static constexpr Func hashSuffix{"qStringHashUpper", 0, 0x18BB00,
            "44 8B C2 4C 8B C9 48 85 C9 74 51"};
        static constexpr Func lookupResource{"CollisionMeshData::Find", 0, 0xC0AA0,
            "85 D2 75 03 33 C0 C3 48 83 C1 08"};
        static constexpr Func assignModel{"qString::Set", 0, 0x17CA30,
            "48 83 EC 38 48 85 D2 74 29"};
        static auto lockHighLod = reinterpret_cast<void(__fastcall*)(void*, int, float)>(Resolve(lockLod));
        static auto reload = reinterpret_cast<void(__fastcall*)(void*, int)>(Resolve(reloadMover));
        static const auto hash = reinterpret_cast<uint32_t(__fastcall*)(const char*, uint32_t)>(Resolve(hashSuffix));
        static const auto lookup = reinterpret_cast<void*(__fastcall*)(void*, uint32_t)>(Resolve(lookupResource));
        static const auto assign = reinterpret_cast<void(__fastcall*)(void*, const char*)>(Resolve(assignModel));

        if (!lockHighLod || !reload || !hash || !lookup || !assign)
            return;
        if (Rd<unsigned>(mover, 0xE0) == UINT32_MAX) {
            if (!entry.physicsWarningLogged) {
                Log("incheon: vehicle %08X (%s) mover=%p has unset tuning (+0xE0=FFFFFFFF)",
                    entry.uid, entry.vehicleModel.c_str(), mover);
                entry.physicsWarningLogged = true;
            }
            return;
        }

        const auto modelUid = hash(entry.vehicleModel.c_str(), UINT32_MAX);
        const auto bodyUid = hash("_Body_P", modelUid);
        auto* registry = *reinterpret_cast<void**>(Base() + 0x216B2C8);
        const auto* resource = registry ? lookup(registry, bodyUid) : nullptr;
        const auto coverUid = resource ? Rd<uint32_t>(resource, 0x54) : 0;
        auto hasLivePhysics = [&]() -> bool {
            const auto* phys = Rd<void*>(mover, 0x288);
            if (!phys) return false;
            const auto vt = Rd<uintptr_t>(phys, 0) - Base();
            if (vt != 0x1798188 && vt != 0x1797BA8) return false;
            const auto* b = Rd<void*>(phys, 0x60);
            return b && Rd<void*>(b, 0xA8);
        };
        if (!resource) {
            if (!entry.physicsWarningLogged) {
                Log("incheon: waiting for custom chassis %08X (%s) for %08X",
                    bodyUid, entry.vehicleModel.c_str(), entry.uid);
                entry.physicsWarningLogged = true;
            }
            return;
        }
        if (coverUid && coverUid != bodyUid) {
            if (!entry.physicsWarningLogged) {
                Log("incheon: skipping reload for %08X (%s): stale CollisionMeshData cover=%08X != body=%08X (rebuild archive with current sdpack)",
                    entry.uid, entry.vehicleModel.c_str(), coverUid, bodyUid);
                entry.physicsWarningLogged = true;
            }
            return;
        }

        // Reload resolves the body through both the owned model name and its cached UID.
        auto* model = static_cast<uint8_t*>(mover) + 0x250;
        auto& cachedUid = *reinterpret_cast<uint32_t*>(model + 0x24);
        if (!hasLivePhysics() || cachedUid != modelUid) {
            const auto* previousName = Rd<const char*>(model, 0x18);
            const std::string donorName = previousName ? previousName : "";
            const auto donorUid = cachedUid;
            assign(model, entry.vehicleModel.c_str());
            cachedUid = modelUid;
            reload(mover, 0 /* RELOAD_AI */);
            lockHighLod(mover, 0 /* FOREVER */, 0.f);
            if (!hasLivePhysics()) {
                assign(model, donorName.c_str());
                cachedUid = donorUid;
                if (!entry.physicsWarningLogged) {
                    const auto* p = Rd<void*>(mover, 0x288);
                    const auto* b = p ? Rd<void*>(p, 0x60) : nullptr;
                    Log("incheon: chassis reload incomplete for %08X (%s): cover=%08X bodyUid=%08X phys=%p vt=%llX lod=%d body=%p ent=%p",
                        entry.uid, entry.vehicleModel.c_str(), coverUid, bodyUid, p, p ? Rd<uintptr_t>(p, 0) - Base() : 0,
                        p ? Rd<int>(p, 0x220) : -1, b, b ? Rd<void*>(b, 0xA8) : nullptr);
                    entry.physicsWarningLogged = true;
                }
                return;
            }
        }
        lockHighLod(mover, 0 /* FOREVER */, 0.f);
        entry.physicsLocked = hasLivePhysics();
        if (entry.physicsLocked)
            Log("incheon: retained vehicle physics for %08X (%s) (cover=%08X body=%08X)",
                entry.uid, entry.vehicleModel.c_str(), coverUid, bodyUid);
    }

    static void ServiceVehicleCrews(void* activeVehicle)
    {
        for (auto it = gGunnerVehicles.begin(); it != gGunnerVehicles.end();) {
            auto curr = it++;
            void* vehicle = curr->vehicle;
            if (!vehicle) {
                if (!curr->route.empty())
                    Log("incheon: offshore vehicle %08X was removed", curr->uid);
                RemoveGunnerVehicle(curr);
                continue;
            }
            if (curr->retiringWreck) continue;
            if (gDeleteSO && vehicle != activeVehicle && curr->trafficStarted && !curr->route.empty() &&
                !IsLivingSimObject(curr->driver)) {
                float position[3];
                if (WorldPos(vehicle, position) && position[2] < -.75f) {
                    curr->retiringWreck = true;
                    gDeleteSO(vehicle);
                    Log("incheon: retired submerged NPC road vehicle %08X", curr->uid);
                    continue;
                }
            }
            const double now = Now();
            RetainIncheonVehiclePhysics(*curr, now);
            if (IncheonSessionActive()) {
                auto* player = LocalPlayer();
                const bool playerAboard = vehicle == activeVehicle ||
                    (player && OccupiedVehicle(player) == vehicle);
                const bool driverAboard = IsLivingSimObject(curr->driver) && OccupiedVehicle(curr->driver) == vehicle;
                if (playerAboard || driverAboard || curr->engineAudioRequested) {
                    const bool running = playerAboard || driverAboard;
                    if (SetIncheonVehicleEngine(vehicle, running, driverAboard && !playerAboard)) {
                        if (running && !curr->engineAudioRequested)
                            Log("incheon: native vehicle audio enabled for %08X (%s)", curr->uid, curr->vehicleModel.c_str());
                        curr->engineAudioRequested = running;
                    }
                }
            }
            if (!curr->crew) continue;
            // Native traffic steering depends on gameplay state that the opening cinematic suspends.
            if (IncheonSessionActive() && !curr->route.empty() && !IncheonEncounterReady()) continue;
            if (curr->reinforcements && curr->troopsDropped) continue;
            if (curr->reinforcements) {
                FitReinforcementSeats(*curr);
                if (!IncheonReinforcementsReleased()) continue;
                if (!curr->boardingStarted) {
                    const auto* node = Rd<uint8_t*>(vehicle, kSimObjectTransform);
                    if (!node) continue;
                    const auto& at = *reinterpret_cast<const qMatrix44*>(node + kTransformWorld);
                    curr->boardingStarted = now;
                    // The stock passenger seats can release their occupants during the NIS.
                    // Board the backup squad where the truck is waiting, just before departure.
                    for (int seat = 5; seat < 5 + static_cast<int>(_countof(curr->troops)); ++seat)
                        if (!QueueVehicleCrew(curr->uid, false, false, at,
                            seat == 7 ? "object-physical-character-SDMOD_IncheonUSAutomaticRifleman"
                                      : "object-physical-character-SDMOD_IncheonUSRifleman", true, nullptr, seat))
                            Log("incheon: reinforcement seat %d could not be queued", seat);
                }
                if (!curr->nativePassengersReady && now >= curr->nextBoardingCheck) {
                    curr->nextBoardingCheck = now + .65;
                    unsigned seated = 0, available = 0;
                    for (unsigned i = 0; i < _countof(curr->troops); ++i) {
                        auto* actor = curr->troops[i].actor;
                        if (!IsLivingSimObject(actor)) continue;
                        ++available;
                        const int seat = static_cast<int>(i) + 5;
                        if (!OccupiedVehicle(actor)) gForceEnter(actor, vehicle, seat, false, true, false);
                        if (IncheonPassengerInSeat(actor, vehicle, seat)) ++seated;
                    }
                    const double boardingTime = now - curr->boardingStarted;
                    if (seated == _countof(curr->troops) || boardingTime >= 18.0 ||
                        (available == _countof(curr->troops) && boardingTime >= 6.0)) {
                        curr->nativePassengersReady = true;
                        Log("incheon: reinforcement truck ready with %u/%zu passengers", seated, _countof(curr->troops));
                    }
                }
                if (!curr->nativePassengersReady) continue;
                if (curr->dropStarted) {
                    float position[3];
                    if (WorldPos(vehicle, position) &&
                        hypotf(position[0] - curr->routePosition[0], position[1] - curr->routePosition[1]) > .45f) {
                        curr->lastRouteMovement = now;
                        memcpy(curr->routePosition, position, sizeof(curr->routePosition));
                    }
                    if (now >= curr->nextDismountCheck && now - curr->dropStarted > 0.8 &&
                        (IncheonVehicleStopped(vehicle) || now - curr->dropStarted > 2.2)) {
                        curr->nextDismountCheck = now + .35;
                        DropReinforcements(*curr);
                    }
                    continue;
                }
            }
            if (!curr->route.empty() && curr->routeSamples < 20 && now >= curr->nextRouteSample) {
                ++curr->routeSamples;
                curr->nextRouteSample = now + 2.0;
                float position[3]{};
                WorldPos(vehicle, position);
                void* components = Rd<void*>(vehicle, 0x68);
                void* ai = components ? Rd<void*>(components, 0x170) : nullptr;
                void* seats = components ? Rd<void*>(components, 0x1E0) : nullptr;
                void* road = components ? Rd<void*>(components, 0x180) : nullptr;
                Log("incheon: offshore vehicle %08X at %.2f %.2f %.2f (driver %p, alive %d, seat %p, driver type %llX, destination %.2f %.2f)",
                    curr->uid, position[0], position[1], position[2], curr->driver, IsLivingSimObject(curr->driver),
                    seats ? Rd<void*>(seats, 0x68) : nullptr, ai ? Rd<uintptr_t>(ai, 0) - Base() : 0,
                    road ? Rd<float>(road, 0x670) : 0.f, road ? Rd<float>(road, 0x674) : 0.f);
                if (curr->routeSamples <= 3) {
                    const auto* mover = IncheonVehicleMover(vehicle);
                    const auto* physics = mover ? Rd<void*>(mover, 0x288) : nullptr;
                    const auto* body = physics ? Rd<void*>(physics, 0x60) : nullptr;
                    const bool nativeDriver = ai && Rd<uintptr_t>(ai, 0) == Base() + 0x17EF1F8;
                    Log("incheon: route controller %08X mover %p (owner %d, model %08X, tuning %08X, LOD %d, live body %d), mode %u, speed limit %.2f, native road %d",
                        curr->uid, mover, mover && Rd<void*>(mover, 0x28) == vehicle,
                        mover ? Rd<uint32_t>(mover, 0x274) : 0u, mover ? Rd<uint32_t>(mover, 0xE0) : 0u,
                        physics ? Rd<int>(physics, 0x220) : -1, body && Rd<void*>(body, 0xA8),
                        nativeDriver ? Rd<unsigned>(ai, 0x348) : 0u, nativeDriver ? Rd<float>(ai, 0x5CC) : 0.f,
                        road && Rd<uint8_t>(road, 0x220));
                }
            }
            if (!curr->driver) continue;
            const bool checkCrew = now >= curr->nextCrewCheck;
            if (checkCrew) {
                curr->nextCrewCheck = now + 0.5;
                ClearIncheonActorStimuli(curr->driver);
                ClearIncheonActorStimuli(vehicle);
                if (curr->gunner) ClearIncheonActorStimuli(curr->gunner);
            }
            void* components = Rd<void*>(vehicle, 0x68);
            void* seats = components ? Rd<void*>(components, 0x1E0) : nullptr;
            void* driver = seats ? Rd<void*>(seats, 0x68) : nullptr;
            if (curr->trafficStarted && (checkCrew || !curr->route.empty()) && IsLivingSimObject(curr->driver)) {
                if (driver == curr->driver) {
                    void* ai = Rd<void*>(components, 0x170);
                    if (ai && Rd<uintptr_t>(ai, 0) == Base() + 0x17EF1F8) {
                        using Unpark = void(__fastcall*)(void*, bool);
                        static auto unpark = reinterpret_cast<Unpark>(Resolve(kUnparkCrew));
                        static auto setMode = reinterpret_cast<SetDrivingMode>(Resolve(kSetDrivingMode));
                        void* road = Rd<void*>(components, 0x180);
                        if (unpark && road && (!curr->route.empty() || Rd<uint8_t>(road, 0x220)) && Rd<uint8_t>(ai, 0x5B9)) unpark(ai, false);
                        if (setMode && Rd<unsigned>(ai, 0x348) == 0) setMode(ai, curr->route.empty() ? 1u : 5u);
                        if (!curr->route.empty() && road) {
                            float position[3];
                            const auto& point = curr->route[curr->waypoint];
                            const auto& nextPoint = curr->route[(curr->waypoint + 1) % curr->route.size()];
                            const auto& previousPoint = curr->route[(curr->waypoint + curr->route.size() - 1) % curr->route.size()];
                            const float inX = point.m[3][0] - previousPoint.m[3][0];
                            const float inY = point.m[3][1] - previousPoint.m[3][1];
                            const float outX = nextPoint.m[3][0] - point.m[3][0];
                            const float outY = nextPoint.m[3][1] - point.m[3][1];
                            const float incoming = hypotf(inX, inY), outgoing = hypotf(outX, outY);
                            const float shortestLeg = (std::min)(incoming, outgoing);
                            // Follow closely spaced bends without cutting across their inside edge.
                            const bool tightPatrolTurn = curr->hostile && shortestLeg < 17.f &&
                                (shortestLeg < 6.f || inX * outX + inY * outY < .92f * incoming * outgoing);
                            const auto* turret = IsIncheonScoutCrew(*curr) ? StateOf(vehicle) : nullptr;
                            const bool pressingAttack = turret && turret->hasNpcTarget;
                            const bool finalApproach = curr->reinforcements && curr->waypoint + 1 == curr->route.size();
                            const float speedLimit = finalApproach ? 5.2f :
                                tightPatrolTurn ? (shortestLeg < 6.f ? 4.5f : 7.5f) :
                                (pressingAttack ? 10.0f : 9.0f);
                            *reinterpret_cast<float*>(static_cast<uint8_t*>(ai) + 0x5CC) = speedLimit;
                            if (setMode && Rd<unsigned>(ai, 0x348) != 5) setMode(ai, 5);
                            if (checkCrew) {
                                // Offshore waypoints use the driver's native destination steering.
                                // Keep the island cars out of the city lane-following guide.
                                static constexpr Func detachRoad{"RoadSpaceComponent::DetachFromRoadNetwork", 0, 0x64C1C0,
                                    "48 81 C1 78 01 00 00 E9 04 3C A9 FF"};
                                static const auto detach = reinterpret_cast<void(__fastcall*)(void*)>(Resolve(detachRoad));
                                if (detach && Rd<uint8_t>(road, 0x220)) detach(road);
                                auto* driverState = static_cast<uint8_t*>(ai);
                                driverState[0x5D2] = finalApproach; // m_GoToSlowDownForDestination
                                driverState[0x5D3] = finalApproach; // m_GoToStopAtEnabled
                                driverState[0x5F8] = 0;    // m_StopAtUseDestinationDirection
                                ApplyIncheonDestination(road, point);
                            }
                            const bool hasPosition = WorldPos(vehicle, position);
                            if (hasPosition) {
                                const float traveled = hypotf(position[0] - curr->routePosition[0],
                                    position[1] - curr->routePosition[1]);
                                if (!curr->lastRouteMovement || traveled > .60f) {
                                    if (curr->lastRouteMovement && traveled < 8.f) curr->patrolDistance += traveled;
                                    curr->lastRouteMovement = now;
                                    memcpy(curr->routePosition, position, sizeof(curr->routePosition));
                                }
                            }
                            const bool stationary = IncheonVehicleStopped(vehicle) ||
                                (curr->lastRouteMovement && now - curr->lastRouteMovement >= 2.0);
                            if (curr->reinforcements && hasPosition && stationary && curr->waypoint > 0 &&
                                now - curr->lastRouteMovement >= 6.0) {
                                // Let a blocked transport unload on solid ground
                                // so the infantry can continue the route on foot.
                                float ground;
                                if (IncheonGroundHeight(position, ground) && ground > 1.f &&
                                    std::abs(position[2] - ground) < 1.5f) {
                                    if (unpark) unpark(ai, true);
                                    curr->dropStarted = now;
                                    Log("incheon: reinforcement truck unloading on solid ground near waypoint %zu/%zu",
                                        curr->waypoint + 1, curr->route.size());
                                    continue;
                                }
                            }
                            const float arrivalRadius = curr->reinforcements && curr->waypoint + 1 == curr->route.size()
                                ? 6.5f : (curr->reinforcements ? 4.5f :
                                    tightPatrolTurn ? std::clamp(shortestLeg * .34f, 2.0f, 4.0f) : 6.0f);
                            if (!hasPosition) continue;
                            const float distance = hypotf(position[0] - point.m[3][0], position[1] - point.m[3][1]);
                            // The native driver can settle just outside a tight waypoint.
                            const bool settledAtTurn = tightPatrolTurn && distance < arrivalRadius + 2.0f && stationary;
                            const bool retryScoutLeg = !curr->reinforcements && now - curr->lastRouteMovement >= 4.5;
                            if (distance < arrivalRadius || settledAtTurn || retryScoutLeg) {
                                if (finalApproach) {
                                    if (unpark) unpark(ai, true);
                                    curr->dropStarted = now;
                                    Log("incheon: reinforcement truck reached target drop-off (dist %.1f m), braking to unload", distance);
                                    continue;
                                }
                                if (retryScoutLeg) {
                                    curr->routeRecoveryUntil = now + 4.5;
                                    if (setMode) {
                                        setMode(ai, 0);
                                        setMode(ai, 5);
                                    }
                                    Log("incheon: stalled patrol vehicle %08X at %.2f %.2f %.2f redirected to waypoint %zu/%zu",
                                        curr->uid, position[0], position[1], position[2],
                                        (curr->waypoint + 1) % curr->route.size() + 1, curr->route.size());
                                }
                                const auto reached = curr->waypoint + 1;
                                curr->lastRouteMovement = now;
                                curr->waypoint = (curr->waypoint + 1) % curr->route.size();
                                ApplyIncheonDestination(road, curr->route[curr->waypoint]);
                                if (distance < arrivalRadius || settledAtTurn)
                                    Log("incheon: %s offshore patrol reached waypoint %zu/%zu (%08X)",
                                        curr->hostile ? "hostile" : "allied", reached, curr->route.size(), curr->uid);
                                if (curr->waypoint == 0 && (distance < arrivalRadius || settledAtTurn)) {
                                    if (!IsIncheonScoutCrew(*curr) || curr->patrolDistance >= 29.f) {
                                        Log("incheon: %s offshore patrol finished a circuit (%08X)",
                                            curr->hostile ? "hostile" : "allied", curr->uid);
                                        if (IsIncheonScoutCrew(*curr))
                                            Log("incheon: scout traveled %.1f m on that circuit", curr->patrolDistance);
                                    }
                                    curr->patrolDistance = 0.f;
                                }
                            }
                        }
                        if (curr->measureTraffic && curr->route.empty()) {
                            float position[3];
                            if (!WorldPos(vehicle, position)) continue;
                            const bool onRoad = road && Rd<uint8_t>(road, 0x220);
                            if (!curr->trafficSampleLogged) {
                                curr->trafficSampleLogged = true;
                                Log("incheon: crew %08X at %.2f %.2f %.2f (road %d, mode %u)",
                                    curr->uid, position[0], position[1], position[2], onRoad, Rd<unsigned>(ai, 0x348));
                            }
                            if (onRoad && hypotf(position[0] - curr->start[0], position[1] - curr->start[1]) >= 4.f) {
                                Log("incheon: %s driver traveled on the road (%08X)",
                                    curr->hostile ? "hostile" : "allied", curr->uid);
                                curr->measureTraffic = false;
                            }
                        }
                    }
                } else if (checkCrew && !driver && seats && !OccupiedVehicle(curr->driver) && IsLivingSimObject(vehicle)) {
                    float actorPos[3], carPos[3];
                    if (WorldPos(curr->driver, actorPos) && WorldPos(vehicle, carPos)) {
                        const float x = actorPos[0] - carPos[0], y = actorPos[1] - carPos[1];
                        if (x * x + y * y < 25 && fabsf(actorPos[2] - carPos[2]) < 3) {
                            gForceEnter(curr->driver, vehicle, 4, false, true, false);
                            curr->trafficStarted = false;
                        }
                    }
                }
            }
            if ((curr->hostile || curr->gunner) && curr->config >= 0 && gCfg[curr->config].gunnerSeat &&
                (!curr->gunner || OccupiedVehicle(curr->gunner) != vehicle)) {
                if (checkCrew && curr->gunner && IsLivingSimObject(curr->gunner) && !OccupiedVehicle(curr->gunner)) {
                    const Cfg& config = gCfg[curr->config];
                    gForceEnter(curr->gunner, vehicle, config.gunnerSeat, config.enterFlag, true, false);
                }
                // Keep scout driver startup independent of the gunner's seat.
                if (!curr->trafficStarted && driver == curr->driver && !IsIncheonScoutCrew(*curr)) continue;
            }
            if (checkCrew && !curr->trafficStarted && seats && !driver &&
                IsLivingSimObject(curr->driver) && !OccupiedVehicle(curr->driver))
                gForceEnter(curr->driver, vehicle, 4, false, true, false);
            if (curr->trafficStarted || !checkCrew || (!curr->released && !curr->hostile && vehicle != activeVehicle) || driver != curr->driver) continue;
            static auto removeComponent = reinterpret_cast<SetAiDriver>(Resolve(kRemoveDriverComponent));
            static auto switchToAi = reinterpret_cast<SwitchToAiDriver>(Resolve(kSwitchToAiDriver));
            static auto setDriver = reinterpret_cast<SetAiDriver>(Resolve(kSetAiDriver));
            static auto setMode = reinterpret_cast<SetDrivingMode>(Resolve(kSetDrivingMode));
            if (!removeComponent || !switchToAi || !setDriver || !setMode) continue;
            void* previous = Rd<void*>(components, 0x170);
            if (previous && Rd<uintptr_t>(previous, 0) == Base() + 0x17F5FF8) {
                removeComponent(reinterpret_cast<void*>(Base() + kSimObjectManager), previous);
            }
            void* ai = switchToAi(driver, vehicle, curr->route.empty());
            components = Rd<void*>(vehicle, 0x68);
            if (!ai || !components || Rd<void*>(components, 0x170) != ai) {
                Log("vehweapon: could not switch crewed vehicle %08X to traffic control", curr->uid);
                continue;
            }
            setDriver(ai, driver);
            if (!curr->route.empty()) {
                ApplyIncheonDestination(Rd<void*>(components, 0x180), curr->route.front());
                setMode(ai, 5); // Native point-to-point steering for authored roads without stock lanes.
                curr->lastRouteMovement = now;
                WorldPos(vehicle, curr->routePosition);
                curr->routeRecoveryUntil = now + 3.0;
            } else {
                setMode(ai, 1); // Ambient road-following mode.
            }
            curr->released = true;
            Log("vehweapon: crewed vehicle %08X released into traffic", curr->uid);
            curr->trafficStarted = true;
        }
    }

    static float GunnerMountDistance(void* vehicle, const Cfg& config, const float* playerPos)
    {
        float point[3];
        const float* local = config.mountPointSet ? config.mountPoint : config.turret.pivot;
        if (!ModelToWorld(vehicle, local, point) || fabsf(playerPos[2] - point[2]) >= 3.0f) return 1e6f;
        const float dx = playerPos[0] - point[0], dy = playerPos[1] - point[1];
        return sqrtf(dx * dx + dy * dy);
    }

    // Handle the input on the game thread even when the parked vehicle's visual mover is idle.
    static void HandleGunnerMount(void* player)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool focused = pid == GetCurrentProcessId();
        State* current = player ? StateOf(TargetOf(player, kTargetVehicle)) : nullptr;
        float playerPos[3];
        const bool onFoot = player && !OccupiedVehicle(player) && WorldPos(player, playerPos);
        for (auto& config : gCfg) {
            if (!config.gunnerKey || config.gunnerSeat < 5 || config.gunnerSeat > 8) continue;
            bool down = (GetAsyncKeyState(config.gunnerKey) & 0x8000) ||
                (config.gunnerKey2 && (GetAsyncKeyState(config.gunnerKey2) & 0x8000));
            bool pressed = focused && down && !config.mountKeyHeld;
            config.mountKeyHeld = down;
            if (!pressed || !player || !gForceEnter) continue;
            if (current && current->mounted && &gCfg[current->cfg] == &config) {
                if (gSeatDetach) gSeatDetach(player);
                current->mounted = false;
                current->gunner = false;
                Log("vehweapon: [%s] gunner dismounted", config.id.c_str());
                return;
            }
            if (!onFoot) continue;
            State* selected = nullptr;
            void* fallenGunner = nullptr;
            float closest = config.mountRadius;
            for (const auto& entry : gGunnerVehicles) {
                auto* state = entry.vehicle ? StateOf(entry.vehicle) : nullptr;
                if (!state || state->cfg < 0 || &gCfg[state->cfg] != &config ||
                    (entry.hostile && IsLivingSimObject(entry.gunner))) continue;
                float distance = GunnerMountDistance(entry.vehicle, config, playerPos);
                if (distance > closest) continue;
                selected = state;
                fallenGunner = entry.gunner;
                closest = distance;
            }
            if (!selected) continue;
            void* vehicle = selected->so;
            // Keep the casualty at the mount until another gunner takes the seat.
            if (fallenGunner && OccupiedVehicle(fallenGunner) == vehicle) {
                if (!gSeatDetach || IsLivingSimObject(fallenGunner)) continue;
                gSeatDetach(fallenGunner);
            }
            gForceEnter(player, vehicle, config.gunnerSeat, config.enterFlag, false, false);
            selected = StateOf(vehicle);
            if (selected && (TargetOf(player, kTargetVehicle) == vehicle || OccupiedVehicle(player) == vehicle)) {
                selected->mounted = true;
                selected->mountedRole = config.gunnerSeat - 4;
                selected->gunner = true;
                selected->role = selected->mountedRole;
                Log("vehweapon: [%s] gunner mounted (seat type %d, %.1f m from the post)", config.id.c_str(), config.gunnerSeat, closest);
            } else {
                Log("vehweapon: [%s] the game refused gunner entry (%.1f m from the post)", config.id.c_str(), closest);
            }
            return;
        }
    }

    static bool FriendlyCrewActor(void* actor)
    {
        for (const auto& entry : gGunnerVehicles)
            if (entry.hostile && (entry.driver == actor || entry.gunner == actor)) return true;
        return false;
    }

    bool IsIncheonAlliedActor(void* actor);
    bool IsIncheonHostileActor(void* actor);

    static bool IsArmoredVehicle(const Cfg& config)
    {
        return config.id == "tank" || config.id == "t34_85" || config.id == "is2";
    }

    static bool FindHostileTarget(const GunnerVehicle& crew, const Cfg& config, float* aim,
        uint32_t& targetUid)
    {
        targetUid = 0;
        static constexpr Func kTreeHead = { "qBaseTreeRB::GetHead", 0, 0x170B20, "48 8B 51 08 48 83 C1 20 48 8B 42 08" };
        static constexpr Func kTreeNext = { "qBaseTreeRB::GetNext", 0, 0x1714C0, "4C 8B 42 10 4C 8D 49 20 4C 8B D1" };
        using TreeHead = void*(__fastcall*)(void*);
        using TreeNext = void*(__fastcall*)(void*, void*);
        static auto head = reinterpret_cast<TreeHead>(Resolve(kTreeHead));
        static auto next = reinterpret_cast<TreeNext>(Resolve(kTreeNext));
        float origin[3], forward[3];
        const float ahead[] = {config.turret.pivot[0] + 1.f, config.turret.pivot[1], config.turret.pivot[2]};
        if (!head || !next || !ModelToWorld(crew.vehicle, config.turret.pivot, origin) ||
            !ModelToWorld(crew.vehicle, ahead, forward)) return false;
        const float fx = forward[0] - origin[0], fy = forward[1] - origin[1];
        void* tree = reinterpret_cast<void*>(Base() + kSimObjectManager);
        const bool islandBattle = IncheonSessionActive();
        const bool scout = islandBattle && IsIncheonScoutCrew(crew);
        const float halfArc = config.npcGunnerHalfArc;
        const float cone = config.gunnerSeat ? cosf(halfArc * kDeg) * hypotf(fx, fy) : -2.f;
        void* player = islandBattle ? LocalPlayer() : nullptr;
        const bool armor = islandBattle && IsArmoredVehicle(config);
        // Mounted gunners used to open fire from 95-155 m, well before the vehicle could be
        // made out through the island fog. They now engage at about the distance they are seen.
        const float range = armor ? 100.f : 70.f;
        (void)scout;
        float best = range * range;
        if (armor) {
            for (const auto& opposite : gGunnerVehicles) {
                if (opposite.hostile == crew.hostile || !opposite.vehicle || opposite.config < 0 ||
                    !IsArmoredVehicle(gCfg[opposite.config]) || !IsLivingSimObject(opposite.vehicle) ||
                    !IsLivingSimObject(opposite.driver) || OccupiedVehicle(opposite.driver) != opposite.vehicle)
                    continue;
                float pos[3];
                if (!WorldPos(opposite.vehicle, pos)) continue;
                pos[2] += 1.12f;
                const float x = pos[0] - origin[0], y = pos[1] - origin[1], z = pos[2] - origin[2];
                const float distance = x * x + y * y + z * z;
                if (distance >= best || distance <= 64.f || fabsf(z) > 18.f) continue;
                const float length = sqrtf(distance);
                const float start = 3.0f / length, end = 3.6f / length;
                const float from[] = {origin[0] + x * start, origin[1] + y * start, origin[2] + z * start};
                const float to[] = {pos[0] - x * end, pos[1] - y * end, pos[2] - z * end};
                if (IncheonCoverTrace(from, to)) continue;
                best = distance;
                memcpy(aim, pos, sizeof(pos));
                targetUid = opposite.uid;
            }
            if (targetUid) return true;
        }
        bool found = false;
        bool foundPriority = false;
        for (void* node = head(tree); node; node = next(tree, node)) {
            auto* actor = static_cast<uint8_t*>(node) - 0x28;
            if ((Rd<uint16_t>(actor, 0x4C) & 0x4002) != 0x4000 || !IsLivingSimObject(actor) ||
                IsIncheonMissionCivilian(actor) || OccupiedVehicle(actor) == crew.vehicle) continue;
            if (crew.hostile) {
                if (FriendlyCrewActor(actor)) continue;
                if (islandBattle && actor != player && !IsIncheonAlliedActor(actor)) continue;
            } else {
                if (actor == player || IsIncheonAlliedActor(actor)) continue;
                if (!IsIncheonHostileActor(actor)) continue;
            }
            float pos[3];
            if (!WorldPos(actor, pos)) continue;
            pos[2] += 1.07f;
            const float x = pos[0] - origin[0], y = pos[1] - origin[1], z = pos[2] - origin[2];
            const float distance = x * x + y * y + z * z;
            const bool priority = crew.hostile && scout && actor == player && distance < 65.f * 65.f;
            if (distance >= range * range || distance < 4 || fabsf(z) > 18.0f) continue;
            if (found && ((foundPriority && !priority) || (foundPriority == priority && distance >= best))) continue;
            if (x * fx + y * fy < cone * hypotf(x, y)) continue;
            if (islandBattle) {
                const float fraction = 1.6f / sqrtf(distance);
                const float muzzle[] = {origin[0] + x * fraction, origin[1] + y * fraction, origin[2] + z * fraction};
                const float target[] = {pos[0] - x * .018f, pos[1] - y * .018f, pos[2] - z * .018f};
                if (IncheonCoverTrace(muzzle, target)) continue;
            }
            best = distance;
            memcpy(aim, pos, 3 * sizeof(float));
            targetUid = Rd<uint32_t>(actor, 0x48);
            found = true;
            foundPriority = priority;
        }
        return found;
    }

    static void ServiceHostileGunners()
    {
        for (auto& state : gState) {
            state.npcGunner = nullptr;
            state.hostileGunner = false;
        }
        for (const auto& crew : gGunnerVehicles) {
            if (!crew.vehicle) continue;
            State* st = StateOf(crew.vehicle);
            if (!st || st->cfg < 0) continue;
            Cfg& config = gCfg[st->cfg];
            if (!crew.hostile && !IncheonSessionActive()) continue;
            void* operatorActor = config.gunnerSeat ? crew.gunner : crew.driver;
            if (!operatorActor || OccupiedVehicle(operatorActor) != crew.vehicle || st->mounted) {
                st->npcGunnerDead = false;
                st->npcGunnerDeathAt = 0;
                continue;
            }
            st->npcGunner = operatorActor;
            const double now = Now();
            if (!IsLivingSimObject(operatorActor)) {
                st->npcGunnerDead = true;
                if (!st->npcGunnerDeathAt) {
                    st->npcGunnerDeathAt = now;
                    Log("vehweapon: [%s] mounted NPC gunner died at the gun", gCfg[st->cfg].id.c_str());
                }
                st->hasNpcTarget = false;
                st->npcBurstUntil = 0.0;
                GunnerFire(crew.vehicle, operatorActor, config, *st, false, true);
                continue;
            }
            st->npcGunnerDead = false;
            st->npcGunnerDeathAt = 0;
            if (IncheonIntroActive()) {
                st->hasNpcTarget = false;
                continue;
            }
            const bool scout = IsIncheonScoutCrew(crew);
            void* currentTarget = st->hasNpcTarget ? FindObjectByName(st->npcTargetUid) : nullptr;
            const bool targetAlive = currentTarget && IsLivingSimObject(currentTarget);
            const bool keepBurstTarget = targetAlive && now < st->npcBurstUntil;
            if (now >= st->nextTargetScan && !keepBurstTarget) {
                st->nextTargetScan = now + (scout ? .15 : .18);
                st->hasNpcTarget = FindHostileTarget(crew, config, st->npcAim, st->npcTargetUid);
                currentTarget = st->hasNpcTarget ? FindObjectByName(st->npcTargetUid) : nullptr;
            } else if (st->hasNpcTarget && !targetAlive) {
                st->hasNpcTarget = false;
                st->npcTargetUid = 0;
            }
            // Refresh live target coordinates EVERY frame so moving vehicles never lag behind target!
            if (st->hasNpcTarget && currentTarget && WorldPos(currentTarget, st->npcAim)) {
                const float sway = static_cast<float>(now * 4.2 + (st->npcTargetUid & 7));
                st->npcAim[0] += sinf(sway) * 0.14f;
                st->npcAim[1] += cosf(sway * 1.17f) * 0.14f;
                st->npcAim[2] += 1.12f + sinf(sway * 0.83f) * 0.08f;
            }
            if (!st->hasNpcTarget) {
                st->npcBurstUntil = 0.0;
                st->burstRounds[0] = 0;
                if (IncheonSessionActive()) GunnerFire(crew.vehicle, operatorActor, config, *st, false, true);
                continue;
            }
            st->hostileGunner = true;
            uint8_t* tn = Rd<uint8_t*>(crew.vehicle, kSimObjectTransform);
            if (!tn) continue;
            const float* wm = reinterpret_cast<const float*>(tn + kTransformWorld);
            Frame vf;
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 3; ++k) vf.r[r][k] = wm[r * 4 + k];
            for (int r = 0; r < 3; ++r) {
                const float n = sqrtf(vf.r[r][0] * vf.r[r][0] + vf.r[r][1] * vf.r[r][1] + vf.r[r][2] * vf.r[r][2]);
                if (n < 1e-6f) { tn = nullptr; break; }
                for (int k = 0; k < 3; ++k) vf.r[r][k] /= n;
            }
            if (!tn) continue;
            float al[3];
            ToLocal(vf, st->npcAim, al);
            const float* tp = config.turret.pivot;
            float yawWant = Clamp(atan2f(al[1] - tp[1], al[0] - tp[0]), config.turret.ymin * kDeg, config.turret.ymax * kDeg);
            if (config.gunnerSeat) {
                const float arc = config.npcGunnerHalfArc * kDeg;
                yawWant = Clamp(yawWant, -arc, arc);
            }
            const float* gp = config.gun.bone >= 0 ? config.gun.pivot : tp;
            const float cy = cosf(st->yaw), sy = sinf(st->yaw);
            const float rel[3] = { gp[0] - tp[0], gp[1] - tp[1], gp[2] - tp[2] };
            const float g[3] = { tp[0] + cy * rel[0] - sy * rel[1], tp[1] + sy * rel[0] + cy * rel[1], tp[2] + rel[2] };
            const float dl[3] = { al[0] - g[0], al[1] - g[1], al[2] - g[2] };
            const float pitchWant = Clamp(atan2f(dl[2], sqrtf(dl[0] * dl[0] + dl[1] * dl[1])), config.gun.pmin * kDeg, config.gun.pmax * kDeg);
            const float yawError = fabsf(Wrap(yawWant - st->yaw));
            const float pitchError = fabsf(pitchWant - st->pitch);
            const bool linedUp = yawError < (scout ? .16f : .095f) && pitchError < .085f;
            if (linedUp && now >= st->npcResumeAt) {
                if (IncheonWeatherEnabled() && !st->npcResumeAt)
                    Log("vehweapon: [%s] NPC gunner began firing in bursts", config.id.c_str());
                st->npcBurstFired = false;
                st->burstRounds[0] = 0;
                st->npcBurstUntil = now + (scout ? 0.95 : config.gunnerSeat ? .70 : .25);
                st->npcResumeAt = st->npcBurstUntil + (scout ? .35 : config.gunnerSeat ? .65 : 3.5);
            }
            // Keep a burst available while the turret catches up with a turning vehicle.
            const bool tracking = linedUp || (scout && yawError < .31f && pitchError < .14f);
            GunnerFire(crew.vehicle, operatorActor, config, *st, tracking && now < st->npcBurstUntil, true);
        }
    }

    void VehWeaponFrame()
    {
        UpdateFlame();
        UpdateFlameBackpack();
        if (gCfg.empty() || !gGetComp) return;
        void* activeVehicle = nullptr;
        {
            Guard guard;
            void* player = LocalPlayer();
            HandleGunnerMount(player);
            State* active = MountedGunner();
            if (active) activeVehicle = active->so;
            const double frameNow = Now();
            for (auto& st : gState) {
                if (st.cfg >= 0 && st.cfg < static_cast<int>(gCfg.size()))
                    RetainArmedVehiclePhysics(st, gCfg[st.cfg].id.c_str(), frameNow);
                if (&st == active || st.npcGunner) continue;
                if (st.burstEntity) {
                    AudioStopBurst(gCfg[st.cfg].id == "halftrack" ? "sturmwagen" : gCfg[st.cfg].id.c_str(), st.burstEntity);
                    st.burstEntity = 0;
                }
                if (!st.gunProps && !st.gunUid) continue;
                st.burstRounds[0] = 0;
                if (void* gun = FindObjectByName(st.gunUid)) {
                    void* inv = InventoryOf(player);
                    if (inv && gUnequip && TargetOf(player, 0x11) == gun) {
                        gUnequip(inv, 0, true);
                    } else if (gDeleteSO) {
                        gDeleteSO(gun);
                    }
                }
                if (st.gunFrames >= 0 && gReleaseCritical && gGetOrm) {
                    if (void* orm = gGetOrm()) gReleaseCritical(orm, st.gunProps);
                }
                st.gunUid = 0;
                st.gunProps = nullptr;
                st.gunFrames = -1;
                st.gunResolved = false;
                st.gunStatusLogged = false;
            }
            if (active && gCfg[active->cfg].directFire)
                GunnerFire(active->so, player, gCfg[active->cfg], *active, (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
            ServiceHostileGunners();
        }
        ServiceVehicleCrews(activeVehicle);
    }

    // ---- 8. holster (round 5): the on-foot gun is stowed (InventoryComponent::Stow slot 0 -> 4,
    // as Skookum stow_equipped_firearm) while the player is in / on the vehicle and re-equipped
    // after he leaves. The mounted gun (our sets / the stock vehicle-mounted set) is never stowed.
    static void* InventoryOf(void* so)
    {
        if (!so || !(Rd<uint16_t>(so, 0x4C) & 0x4000)) return nullptr;
        uint8_t* comps = Rd<uint8_t*>(so, 0x68);
        return comps ? Rd<void*>(comps, 0x270) : nullptr;
    }
    // the vehicle the character occupies (CharacterOccupantComponent @+0x78), else null
    static void* OccupiedVehicle(void* ch)
    {
        uint8_t* occ = (ch && gGetComp) ? reinterpret_cast<uint8_t*>(gGetComp(ch, kCharacterOccupantType)) : nullptr;
        return occ ? Rd<void*>(occ, 0x78) : nullptr;
    }
    void* FindIncheonSceneObject(uint32_t uid) { return FindObjectByName(uid); }
    bool IncheonDriveProbePosition(void* vehicle, float* position)
    {
        return WorldPos(vehicle, position);
    }

    void LogIncheonDriveProbeState(void* vehicle)
    {
        auto* components = Rd<void*>(vehicle, 0x68);
        auto* drv = components ? Rd<uint8_t*>(components, 0x170) : nullptr;
        auto* mover = IncheonVehicleMover(vehicle);
        auto* phys = mover ? Rd<uint8_t*>(mover, 0x288) : nullptr;
        auto* body = phys ? Rd<void*>(phys, 0x60) : nullptr;
        auto* entity = body ? Rd<void*>(body, 0xA8) : nullptr;
        const float vx = entity ? Rd<float>(entity, 0x230) : 0.f;
        const float vy = entity ? Rd<float>(entity, 0x234) : 0.f;
        const uint8_t active = *reinterpret_cast<const uint8_t*>(Base() + 0x235FB80);
        const uint8_t ignore = *reinterpret_cast<const uint8_t*>(Base() + 0x249CDE8);
        auto* tn = Rd<uint8_t*>(vehicle, kSimObjectTransform);
        const float* wm = tn ? reinterpret_cast<const float*>(tn + kTransformWorld) : nullptr;
        void* hitObj = nullptr;
        uint32_t hitUid = 0;
        float hitFrac = -1.f;
        if (wm && gInitFlameRay && gCastFlameRay) {
            auto* physSys = Rd<void*>(reinterpret_cast<void*>(Base() + kPhysicsSystem), 0);
            if (physSys) {
                const float from[3] = { wm[12] + wm[0] * 1.9f, wm[13] + wm[1] * 1.9f, wm[14] + 0.65f };
                const float to2[3]  = { wm[12] + wm[0] * 8.0f, wm[13] + wm[1] * 8.0f, wm[14] + 0.65f };
                const auto h = RaycastFlame(physSys, from, to2, vehicle, 19);
                if (h.hit) {
                    hitObj = h.target;
                    hitFrac = h.fraction;
                    if (hitObj) hitUid = Rd<uint32_t>(hitObj, 0x48);
                }
            }
        }
        Log("incheon: drive probe state mover=%p profile=%08X drv=%p(mvr=%p) in=(str=%.2f gas=%.2f flg=%04X) physLod=%d bodyFlags=%04X vel=(%.2f,%.2f) pos=(%.2f,%.2f,%.2f) fwd=(%.2f,%.2f,%.2f) hit=(%p uid=%08X f=%.3f)",
            mover, mover ? Rd<uint32_t>(mover, 0x230) : 0u,
            drv, drv ? Rd<void*>(drv, 0x70) : nullptr,
            mover ? Rd<float>(mover, 0x58) : -1.f,
            mover ? Rd<float>(mover, 0x60) : -1.f,
            mover ? Rd<uint32_t>(mover, 0x68) : 0u,
            phys ? Rd<int>(phys, 0x220) : -1,
            body ? Rd<uint32_t>(body, 0x108) : 0u,
            vx, vy,
            wm ? wm[12] : 0.f, wm ? wm[13] : 0.f, wm ? wm[14] : 0.f,
            wm ? wm[0] : 0.f, wm ? wm[1] : 0.f, wm ? wm[2] : 0.f,
            hitObj, hitUid, hitFrac);
    }

    bool IncheonDriveProbeSeated(void* player, void* vehicle)
    {
        const auto components = Rd<void*>(vehicle, 0x68);
        const auto seats = Rd<void*>(components, 0x1E0);
        return seats && Rd<void*>(seats, 0x68) == player && OccupiedVehicle(player) == vehicle;
    }

    // BulletManager installs this callback for each projectile segment. Supply the
    // exposed gunner's real character body when the stock cast misses his seated proxy.
    static constexpr Func kBulletSegmentImpact = { "BulletManager segment impact callback", 0, 0x458BA0,
        "48 8B C4 56 57 41 54 41 56 41 57 48 81 EC 00 01 00 00" };
    using BulletSegmentImpact = void(__fastcall*)(uint8_t*, void*, uint8_t*);
    static BulletSegmentImpact gBulletSegmentImpact;

    static float GunnerSphereHit(const float* start, const float* delta, float lenSq, const float* center, float radius)
    {
        float projection = 0.f, distanceSq = 0.f;
        for (int i = 0; i < 3; ++i) {
            const float offset = center[i] - start[i];
            projection += offset * delta[i];
            distanceSq += offset * offset;
        }
        const float outside = distanceSq - radius * radius;
        if (outside <= 0.f) return 0.f;
        const float discriminant = projection * projection - lenSq * outside;
        if (discriminant < 0.f) return 2.f;
        const float t = (projection - sqrtf(discriminant)) / lenSq;
        return t >= 0.f ? t : 2.f;
    }

    static void __fastcall HookBulletSegmentImpact(uint8_t* ray, void* component, uint8_t* bullet)
    {
        if (ray && bullet && ray[0xC8]) {
            const auto* rigid = Rd<void*>(ray, 0xB8);
            const auto* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
            const auto* hitComponent = data ? Rd<void*>(data, 0x18) : nullptr;
            auto* victim = hitComponent ? Rd<void*>(hitComponent, 0x28) : nullptr;
            if (IsIncheonAlliedFireAtCivilian(Rd<void*>(bullet, 0x20), victim)) {
                bullet[0xF8] = (bullet[0xF8] & ~0x20) | 0x10; // Consume the hit without dispatching damage.
                return;
            }
        }
        void* hitActor = nullptr;
        if (ray && bullet && Rd<void*>(bullet, 0x20) && gRigBoneIndex && gBoneWorld) {
            const float* start = reinterpret_cast<float*>(ray);
            const float* end = reinterpret_cast<float*>(ray + 0x10);
            const float delta[] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]};
            const float lenSq = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
            if (lenSq > 1e-6f) {
                const auto owner = Rd<void*>(bullet, 0x20);
                void* body = nullptr;
                float closest = ray[0xC8] ? Rd<float>(ray, 0xB4) : 1.f;
                float hitNormal[3]{};
                {
                    Guard guard;
                    const auto consider = [&](void* actor, void* vehicle) {
                        if (!actor || actor == owner) return;
                        float position[3];
                        if (!WorldPos(actor, position) ||
                            GunnerSphereHit(start, delta, lenSq, position, 3.f) >= closest ||
                            OccupiedVehicle(actor) != vehicle || !IsLivingSimObject(actor)) return;
                        auto* physics = gGetComp(actor, 0x7A000001);
                        auto* character = physics ? Rd<void*>(physics, 0x1B0) : nullptr;
                        auto* rigid = character ? Rd<void*>(character, 0x20) : nullptr;
                        auto* data = rigid ? Rd<void*>(rigid, 0x18) : nullptr;
                        auto* hitComponent = data ? Rd<void*>(data, 0x18) : nullptr;
                        if (!hitComponent || Rd<void*>(hitComponent, 0x28) != actor) return;
                        auto* anim = gAnimComp ? gAnimComp(actor) : nullptr;
                        auto* creature = anim ? Rd<void*>(anim, 0x98) : nullptr;
                        auto* rig = creature ? Rd<void*>(creature, 0x1E0) : nullptr;
                        if (!rig || !Rd<void*>(creature, 0x1B8) || !Rd<void*>(creature, 0x1E8)) return;
                        struct Zone { uint32_t bone; float radius; };
                        static const Zone zones[] = {
                            {0xC1370681, .24f}, // upper spine
                            {0x7A930844, .17f}, // neck / upper chest
                            {Hash32("BIP01 HEAD"), .17f}
                        };
                        for (const auto& zone : zones) {
                            const int index = gRigBoneIndex(rig, zone.bone);
                            if (index < 0) continue;
                            alignas(16) float transform[16];
                            gBoneWorld(creature, index, transform);
                            const auto* center = transform + 12;
                            const float t = GunnerSphereHit(start, delta, lenSq, center, zone.radius);
                            if (t >= closest) continue;
                            closest = t;
                            body = rigid;
                            hitActor = actor;
                            for (int i = 0; i < 3; ++i)
                                hitNormal[i] = (start[i] + t * delta[i] - center[i]) / zone.radius;
                        }
                    };
                    for (const auto& crew : gGunnerVehicles)
                        if (crew.vehicle && crew.gunner) consider(crew.gunner, crew.vehicle);
                    if (const auto* mounted = MountedGunner()) consider(LocalPlayer(), mounted->so);
                }
                if (body) {
                    *reinterpret_cast<void**>(ray + 0xB8) = body;
                    *reinterpret_cast<void**>(ray + 0xC0) = nullptr;
                    *reinterpret_cast<float*>(ray + 0xB4) = closest;
                    *reinterpret_cast<uint64_t*>(ray + 0xD0) = 0;
                    *reinterpret_cast<uint64_t*>(ray + 0xD8) = 0;
                    ray[0xC8] = 1;
                    for (int i = 0; i < 3; ++i) {
                        reinterpret_cast<float*>(ray + 0x9C)[i] = start[i] + closest * delta[i];
                        reinterpret_cast<float*>(ray + 0xA8)[i] = hitNormal[i];
                    }
                }
            }
        }
        if (hitActor) {
            static volatile LONG logged = 0;
            if (InterlockedIncrement(&logged) <= 4)
                Log("vehweapon: projectile contacted exposed mounted gunner %p", hitActor);
        }
        gBulletSegmentImpact(ray, component, bullet);
    }

    static constexpr Func kIgnoreVehicleBullet = { "VehicleMoverComponent::ShouldIgnoreBulletImpactDamageSphereEvent", 0, 0x68BCF0, "40 53 48 83 EC 20 4C 8B C2 48 8B D9" };
    static bool(__fastcall* gIgnoreVehicleBullet)(void*, void*);
    static bool __fastcall HookIgnoreVehicleBullet(void* mover, void* owner)
    {
        if (owner) {
            void* vehicle = Rd<void*>(mover, 0x28);
            Guard guard;
            State* gunner = MountedGunner();
            if (owner == LocalPlayer() && gunner && gunner->so == vehicle &&
                gCfg[gunner->cfg].ignoreOwnGunnerImpacts) return true;
            State* state = StateOf(vehicle);
            if (state && state->npcGunner == owner) return true;
            if (vehicle && owner != LocalPlayer() && (Rd<uint16_t>(owner, 0x4C) & 0x4000) &&
                IsIncheonAlliedActor(owner)) {
                const auto scout = std::find_if(gGunnerVehicles.begin(), gGunnerVehicles.end(),
                    [&](const GunnerVehicle& crew) { return crew.vehicle == vehicle && IsIncheonScoutCrew(crew); });
                if (scout != gGunnerVehicles.end() && IsLivingSimObject(scout->driver)) {
                    // Allied AI is targeting the crew. Keep near misses from
                    // disabling the scout chassis before its patrol starts.
                    static unsigned reports = 0;
                    if (reports++ == 0) Log("incheon: scout absorbed allied fire on the chassis");
                    return true;
                }
            }
        }
        return gIgnoreVehicleBullet(mover, owner);
    }

    static constexpr Func kStimulusTaskBegin = { "StimulusTask::Begin", 0, 0x2F4620, "48 89 5C 24 08 48 89 6C 24 10 48 89 74" };
    static void(__fastcall* gStimulusTaskBegin)(void*, void*);
    static void __fastcall HookStimulusTaskBegin(void* task, void* context)
    {
        void* track = Rd<void*>(task, 0x18);
        const auto type = track ? Rd<uint32_t>(track, 0x54) : 0;
        // These are the Vehicle.act tracks for dangerous driving, reckless driving and parking on the sidewalk.
        if (type == 0x1C || type == 0x30 || type == 0x57 ||
            type == 0x0D || type == 0x18 || type == 0x19) {
            void* actor = Rd<void*>(context, 0x10);
            void* player = LocalPlayer();
            void* vehicle = actor && actor == player ? OccupiedVehicle(player) : actor;
            void* scene = vehicle && (Rd<uint16_t>(vehicle, 0x4C) & 0x8000) ? Rd<void*>(vehicle, 0x50) : nullptr;
            if (scene) {
                for (size_t offset : { 0x98u, 0x90u }) {
                    void* props = Rd<void*>(scene, offset);
                    auto* tag = props ? gGetSymbol(props, gIdName, 1) : nullptr;
                    if (!tag) continue;
                    for (const auto& cfg : gCfg)
                        if (cfg.quietVehicle && cfg.idUid == tag->mUID) return;
                }
            }
        }
        gStimulusTaskBegin(task, context);
    }

    static void Holster(void* player, const Cfg& c, State& st, bool want)
    {
        if (!c.holster || !gStow || !gEquip || !player) return;
        void* inv = InventoryOf(player);
        if (!inv) return;
        if (want && !st.holstered) {
            void* held = TargetOf(player, 0x11);
            if (!held) return;
            uint8_t* w = WtiOfGun(GunComponentOf(held));
            if (!w) return; // not a firearm (melee items stay)
            uint32_t uid = Rd<uint32_t>(w, 0);
            if (uid == kVehicleMountedSet || WeaponIndex(c, uid) >= 0) return;
            gStow(inv, 0, 4);
            st.stowed = held;
            st.holstered = true;
            Log("vehweapon: [%s] on-foot gun %p stowed (held now %p)", c.id.c_str(), held, TargetOf(player, 0x11));
        } else if (!want && st.holstered) {
            void* held = TargetOf(player, 0x11);
            if (held && held == FindObjectByName(st.gunUid)) return; // main thread removes the mounted gun first
            st.holstered = false;
            if (st.stowed && (!held || held == st.stowed)) {
                gEquip(inv, st.stowed);
                Log("vehweapon: [%s] on-foot gun %p re-equipped (held now %p)", c.id.c_str(), st.stowed, TargetOf(player, 0x11));
            }
            st.stowed = nullptr;
        }
    }

    static void UpdateIncheonTruckWheelRadius(void* mover)
    {
        // The wheel rig and the Havok suspension must use the same radius.
        // Reloading the native AI/human profile can restore the donor settings.
        constexpr float radius = .48168f;
        auto* physics = Rd<uint8_t*>(mover, 0x288);
        if (!physics) return;
        auto& radiusForGroundFixup = *reinterpret_cast<float*>(physics + 0x3E4);
        if (!(radiusForGroundFixup > .1f && radiusForGroundFixup < 1.f)) return;
        const float stockRadius = radiusForGroundFixup;
        radiusForGroundFixup = radius;
        auto* instance = Rd<void*>(physics, 0x268);
        auto* data = instance ? Rd<void*>(instance, 0x38) : nullptr;
        auto* wheels = data ? Rd<uint8_t*>(data, 0x90) : nullptr;
        if (wheels && Rd<int>(data, 0x98) == 4) {
            for (unsigned i = 0; i < 4; ++i) {
                auto& wheelRadius = *reinterpret_cast<float*>(wheels + i * 0x28);
                if (wheelRadius > .1f && wheelRadius < 1.f) wheelRadius = radius;
            }
        }
        if (stockRadius != radius) {
            static volatile LONG logged = 0;
            if (InterlockedIncrement(&logged) <= 4)
                Log("incheon: cargo wheel support radius %.3f -> %.3f", stockRadius, radius);
        }
    }

    static void __fastcall HookMover(void* mover, float dt)
    {
        void* so = mover ? Rd<void*>(mover, 0x28) : nullptr;
        if (UsesIncheonCargoCamera(so)) UpdateIncheonTruckWheelRadius(mover);
        gMover(mover, dt);
        if (!so) return;
        Guard g;
        int c = CfgOf(so);
        if (c < 0) return;
        void* player = LocalPlayer();
        Cfg& cf = gCfg[c];
        State* st = StateOf(so);
        if (!st) return;
        RegisterExplosions();
        if (gPromptTimer > 0) gPromptTimer -= (dt > 0 && dt < 0.2f) ? dt : 0.033f;
        if (cf.gunnerSeat >= 5 && player && gPromptTimer <= 0) {
            bool show = false;
            if (st->mounted) {
                Prompt(so, cf.promptDismount.c_str(), cf.promptButton, cf.promptMode.c_str());
                show = true;
            } else if (!OccupiedVehicle(player) && RoleOf(so, player, cf, st) < 0) {
                float playerPos[3];
                if (WorldPos(player, playerPos) && GunnerMountDistance(so, cf, playerPos) <= cf.mountRadius) {
                    Prompt(so, cf.promptMount.c_str(), cf.promptButton, cf.promptMode.c_str());
                    show = true;
                }
            }
            if (!show) PromptOff(so);
        }
        if (st->mounted && TargetOf(player, kTargetVehicle) != so) {
            st->mounted = false; // left the vehicle some other way
            st->gunner = false;
        }
        st->role = RoleOf(so, player, cf, st);
        {
            // round 6: in-vehicle = the occupant component / mounted, not the seat-radius role test
            // (the drive-by aim lean moved the driver out of seat_radius -> stow / re-equip every
            // frame while aiming, which took the driving controls away)
            bool inVeh = st->mounted || st->role >= 0 || (player && OccupiedVehicle(player) == so);
            Holster(player, cf, *st, inVeh);
        }
        if (st->npcGunner && !st->mounted) {
            // Crew actors can despawn between vehicle AI and the visual update.
            auto crew = std::find_if(gGunnerVehicles.begin(), gGunnerVehicles.end(),
                [so](const GunnerVehicle& entry) { return entry.vehicle == so; });
            if (crew == gGunnerVehicles.end() || (cf.gunnerSeat ? crew->gunner : crew->driver) != st->npcGunner ||
                OccupiedVehicle(st->npcGunner) != so) {
                st->npcGunner = nullptr;
                st->hostileGunner = false;
                st->npcGunnerDead = false;
            }
        }
        if (st->npcGunner && !st->mounted) {
            st->role = cf.gunnerSeat - 4;
            st->gunner = true;
            Drive(so, cf, *st, dt, st->hostileGunner);
            float slump = st->npcGunnerDead ? Clamp(float((Now() - st->npcGunnerDeathAt) / .55), 0.f, 1.f) : 0.f;
            slump *= slump * (3.f - 2.f * slump);
            if (cf.gunnerSeat) WriteGunnerPose(st->npcGunner, cf, st->pitch, slump);
            return;
        }
        if (!st->gunner) st->camInit = false;
        if (st->role < 0) {
            st->gunner = false;
            Drive(so, cf, *st, dt, false); // relax to rest / restore a moved seat
            return;
        }
        bool track = cf.aimRoles == 0 || (st->gunner && st->role > 0);
        if (cf.cycleKey || cf.cycleKey2) {
            bool k = (cf.cycleKey && (GetAsyncKeyState(cf.cycleKey) & 0x8000)) || (cf.cycleKey2 && (GetAsyncKeyState(cf.cycleKey2) & 0x8000));
            if (k && !gKeyWas && cf.weapons.size() > 1) {
                cf.current = (cf.current + 1) % (int)cf.weapons.size();
                bool now = SwapMountedWeapon(player, cf, cf.current);
                ApplyFireModeOverrides(cf);
                if (now) {
                    char tag[128];
                    sprintf_s(tag, "[%s] after switch to %s", cf.id.c_str(), cf.weapons[cf.current].c_str());
                    LogFireMode(tag, FireModeOfGun(GunComponentOf(TargetOf(player, 0x11))));
                }
                Log("vehweapon: [%s] weapon -> %s (%s)", cf.id.c_str(), cf.weapons[cf.current].c_str(), now ? "switched on the held mounted gun" : "no mounted gun held: used on the next aim");
                if (cf.current < (int)cf.weaponCaptions.size()) {
                    gPromptTimer = 0;
                    Prompt(so, cf.weaponCaptions[cf.current].c_str(), cf.promptButton, cf.promptMode.c_str());
                    gPromptTimer = 2.0f;
                }
            }
            gKeyWas = k;
        }
        if (gPromptTimer <= 0 && gPromptOwner == so && cf.gunnerSeat < 5) PromptOff(so);
        Drive(so, cf, *st, dt, track);
        if (st->gunner && st->gunnerRole > 0) WriteGunnerPose(player, cf, st->pitch);

    }

    static bool Hook(const Func& f, void* detour, void** orig)
    {
        void* p = Resolve(f);
        if (!p) return false;
        if (MH_CreateHook(p, detour, orig) != MH_OK || MH_EnableHook(p) != MH_OK) {
            Log("hook FAILED: %s", f.name);
            return false;
        }
        Log("hooked %s at +%llX", f.name, (unsigned long long)(reinterpret_cast<uintptr_t>(p) - Base()));
        return true;
    }

    // Call once from InstallHooks (after MH_Initialize). Returns false when nothing is installed.
    bool InstallVehWeapon()
    {
        LoadConfig();
        if (GetFileAttributesA("sdmod\\mods\\flammenwerfer\\mod.ini") != INVALID_FILE_ATTRIBUTES) {
            gFlammenwerferWeapon = Hash32("object-physical-weapon-firearm-rifle-SDMOD_Flammenwerfer");
        }
        if (gCfg.empty() && !gFlammenwerferWeapon) {
            Log("vehweapon: no [vehweapon.*] sections");
            return false;
        }
        gIdName = qSymbol{ Hash32("SDMOD_VehWeapon") };
        gAnimComp = reinterpret_cast<GetAnimComp_t>(Resolve(kGetAnimComp));
        gGetLS = reinterpret_cast<GetQsLS_t>(Resolve(kGetQsLS));
        gSetLS = reinterpret_cast<SetQsLS_t>(Resolve(kSetQsLS));
        gGetComp = reinterpret_cast<GetComp_t>(Resolve(kGetComp));
        gGetExtraComp = reinterpret_cast<GetComp_t>(Resolve(kGetExtraComp));
        gFindSimObject = reinterpret_cast<FindSimObject_t>(Resolve(kFindSimObject));
        gGetSymbol = reinterpret_cast<GetSymbol_t>(Resolve(GetSymbol));
        gDirector = reinterpret_cast<Director_t>(Resolve(kDirector));
        gPoolAlloc = reinterpret_cast<PoolAlloc_t>(Resolve(kPoolAlloc));
        gExplTypeCtor = reinterpret_cast<ExplTypeCtor_t>(Resolve(kExplTypeCtor));
        gExplTypeInit = reinterpret_cast<ExplTypeInit_t>(Resolve(kExplTypeInit));
        gPropFromSym = reinterpret_cast<PropFromSym_t>(Resolve(kPropSetFromSym));
        gForceEnter = reinterpret_cast<ForceEnter_t>(Resolve(kForceEnter));
        gActionShow = reinterpret_cast<ActionShow_t>(Resolve(kActionShow));
        gActionHide = reinterpret_cast<ActionHide_t>(Resolve(kActionHide));
        gSeatDetach = reinterpret_cast<SeatDetach_t>(Resolve(kSeatDetach));
        gGetOrm = reinterpret_cast<GetOrm_t>(Resolve(kGetOrm));
        gPreload = reinterpret_cast<OrmSet_t>(Resolve(kPreloadCritical));
        gReleaseCritical = reinterpret_cast<OrmSet_t>(Resolve(kReleaseCritical));
        gCreateMuzzleFX = reinterpret_cast<CreateMuzzleFX_t>(Resolve(kCreateMuzzleFX));
        gSetClipAmmo = reinterpret_cast<SetAmmo_t>(Resolve(kSetClipAmmo));
        gIsLoaded = reinterpret_cast<OrmIsLoaded_t>(Resolve(kIsLoaded));
        gSpawn = reinterpret_cast<Spawn_t>(Resolve(SpawnObjectSetXform));
        gStow = reinterpret_cast<Stow_t>(Resolve(kStow));
        gEquip = reinterpret_cast<Equip_t>(Resolve(kEquip));
        gUnequip = reinterpret_cast<Unequip_t>(Resolve(kUnequip));
        gHideItem = reinterpret_cast<HideItem_t>(Resolve(kHideItem));
        gDeleteSO = reinterpret_cast<DeleteSO_t>(Resolve(kDeleteSO));
        gState.reserve(1100); // engine calls under the guard must not see the table move
        gFallbackExplosion = Hash32("object-physical-explosion-basic");
        if (!Hook(kExplosionCtor, reinterpret_cast<void*>(&HookExplosionCtor), reinterpret_cast<void**>(&gExplCtor)))
            Log("vehweapon: explosion guard unavailable (an unregistered explosion type would crash)");
        if (!gGetComp || !gGetSymbol) {
            Log("vehweapon: engine functions missing; disabled");
            return false;
        }
        for (const auto& cfg : gCfg) {
            if (!cfg.quietVehicle) continue;
            if (!Hook(kStimulusTaskBegin, reinterpret_cast<void*>(&HookStimulusTaskBegin), reinterpret_cast<void**>(&gStimulusTaskBegin)))
                Log("vehweapon: quiet vehicle stimuli filter unavailable");
            break;
        }
        Hook(kChaseUpdate, reinterpret_cast<void*>(&HookChaseCamera), reinterpret_cast<void**>(&gChaseUpdate));
        Hook(kDesiredCamera, reinterpret_cast<void*>(&HookIncheonDesiredCamera), reinterpret_cast<void**>(&gDesiredCamera));
        Hook(kCameraProjection, reinterpret_cast<void*>(&HookIncheonCameraProjection), reinterpret_cast<void**>(&gCameraProjection));
        Hook(kFollowUpdate, reinterpret_cast<void*>(&HookFollowCamera), reinterpret_cast<void**>(&gFollowUpdate));
        Hook(kHudReticle, reinterpret_cast<void*>(&HookHudReticle), reinterpret_cast<void**>(&gHudReticle));
        bool any = Hook(kCreateFromSymbol, reinterpret_cast<void*>(&HookCreate), reinterpret_cast<void**>(&gCreate));
        if (!any) Log("vehweapon: weapon substitution unavailable (stock vehicle-mounted MG stays)");
        {
            bool mountAny = false;
            for (auto& c : gCfg) mountAny |= c.gunnerSeat >= 5;
            if (mountAny && gActionShow && gActionHide) {
                if (Hook(kActionShow, reinterpret_cast<void*>(&HookActionShow), reinterpret_cast<void**>(&gShowOrig)) &&
                    Hook(kActionHide, reinterpret_cast<void*>(&HookActionHide), reinterpret_cast<void**>(&gHideOrig))) {
                    gActionShow = gShowOrig; // our own calls go straight to the game
                    gActionHide = gHideOrig;
                } else {
                    Log("vehweapon: prompt priority unavailable (another context prompt may cover the MG prompt)");
                }
            }
        }
        for (const auto& cfg : gCfg) {
            if (!cfg.ignoreOwnGunnerImpacts) continue;
            Hook(kIgnoreVehicleBullet, reinterpret_cast<void*>(&HookIgnoreVehicleBullet), reinterpret_cast<void**>(&gIgnoreVehicleBullet));
            break;
        }
        gRigBoneIndex = reinterpret_cast<decltype(gRigBoneIndex)>(Resolve(kRigBoneIndex));
        if (gFlammenwerferWeapon) {
            gIgniteCharacter = reinterpret_cast<Ignite>(Resolve(kIgniteCharacter));
            gIgniteVehicle = reinterpret_cast<Ignite>(Resolve(kIgniteVehicle));
            gInitFlameRay = reinterpret_cast<InitFlameRay>(Resolve(kInitFlameRay));
            gCastFlameRay = reinterpret_cast<CastFlameRay>(Resolve(kCastFlameRay));
            gKillFlameEffect = reinterpret_cast<KillFlameEffect>(Resolve(kKillFlameEffect));
            gFindFlameEffect = reinterpret_cast<FindFlameEffect>(Resolve(kFindFlameEffect));
            gBackpackWorldTransform = reinterpret_cast<decltype(gBackpackWorldTransform)>(Resolve(kBackpackWorldTransform));
            Hook(kStartActionEffect, reinterpret_cast<void*>(&HookStartActionEffect), reinterpret_cast<void**>(&gStartActionEffect));
            Hook(kFollowGunRecoil, reinterpret_cast<void*>(&HookFollowGunRecoil), reinterpret_cast<void**>(&gFollowGunRecoil));
            if (Hook(kFireBullet, reinterpret_cast<void*>(&HookFireBullet), reinterpret_cast<void**>(&gFireBullet))) any = true;
        } else if (GetFileAttributesA("sdmod\\mods\\infantryai\\mod.ini") != INVALID_FILE_ATTRIBUTES) {
            if (Hook(kFireBullet, reinterpret_cast<void*>(&HookFireBullet), reinterpret_cast<void**>(&gFireBullet))) any = true;
        }
        bool fireAny = gFlammenwerferWeapon != 0;
        for (auto& c : gCfg) fireAny |= !c.fireBones.empty();
        if (fireAny) {
            // all three or none: a redirected shot without its muzzle offset would start inside the body
            if (Hook(kShoot, reinterpret_cast<void*>(&HookShoot), reinterpret_cast<void**>(&gShoot))) {
                if (!Hook(kShotStage, reinterpret_cast<void*>(&HookShotStage), reinterpret_cast<void**>(&gShotStage)) ||
                    !Hook(kBoneWorld, reinterpret_cast<void*>(&HookBoneWorld), reinterpret_cast<void**>(&gBoneWorld)))
                    Log("vehweapon: muzzle offset unavailable (shots start at the barrel pivot)");
            } else {
                gShoot = nullptr;
                Log("vehweapon: barrel firing unavailable (stock mounted-gun fire path stays)");
            }
        }
        if (gRigBoneIndex && gBoneWorld &&
            Hook(kBulletSegmentImpact, reinterpret_cast<void*>(&HookBulletSegmentImpact), reinterpret_cast<void**>(&gBulletSegmentImpact)))
            Log("vehweapon: mounted gunner bullet hits enabled");
        if (gAnimComp && gGetLS && gSetLS && gDirector) {
            if (Hook(kMoverVisualUpdate, reinterpret_cast<void*>(&HookMover), reinterpret_cast<void**>(&gMover))) any = true;
            else Log("vehweapon: turret driving unavailable");
        }
        Hook(kTrafficVehicleSpeed, reinterpret_cast<void*>(&HookTrafficVehicleSpeed), reinterpret_cast<void**>(&gTrafficVehicleSpeed));
        Hook(kDriverDesiredSpeed, reinterpret_cast<void*>(&HookDriverDesiredSpeed), reinterpret_cast<void**>(&gDriverDesiredSpeed));
        return any;
    }
}
