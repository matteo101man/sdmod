# Vehicle-mounted weapons: how SD does it, how The Saboteur's tank / Sturmwagen are built, and how sdmod maps one onto the other

Worked examples: `mods/sturmwagen/` (armed Kuebelwagen, pintle MG42) and `mods/tank/` (Panzer III,
turret + 5 cm gun + MG34). Tools: `sdpack armed-vehicle-model` (`sdpack/src/armedveh.rs`),
`sdpack vehweapon-act` (`sdpack/src/vehweapon.rs`), loader `loader/src/vehweapon.cc`.
Tags as in VEHICLE.md: **[N]** proven from bytes / disassembly, **[I]** inferred, needs an in-game
check. Exe addresses are GOG CL492282. Everything in VEHICLE.md (car files, rig, collision,
TrueCrowd, spawning, pitfalls 7.5) applies unchanged.

---------------------------------------------------------------------------------------------------

## 1. Sleeping Dogs

### 1.1 What exists in the data

| PropertySet | what | status |
|---|---|---|
| `object-physical-vehicle-TransTerr03/04/05` | Wheels of Fury car ("TransTerr", DLC) | `MountedHardPoint = TwinAuto` (qSymbol 0x35CC6CEB; property name hash32 0x04A7A080) [N] |
| `object-physical-vehicle-TurretTerr05` | TransTerr05 + `ActFileName Data\Global\Act\Turret.act`, `EMPEquipped` | **dead**: Turret.act is in no archive (sdpack vehweapon-act scanned all 11) [N] |
| `object-physical-weapon-firearm-rifle-assault_vehiclemounted` (0xF0E43AEC) | the mounted gun: AssaultRifle001 model, Rifle.act, 200-round looping automatic, Damage 32, RateOfFire 0.1, `simObjectInventoryItem` 0x53038A7B = **eINVENTORY_ITEM_CAR_TURRET**, listed in object-manifest "rifle" archetypes | used [N] |
| `object-physical-weapon-firearm-rifle-turret` | 9mm-pistol-like with `ActFileName PedTurret.act`, `ExplosionType object-physical-explosion-turretprojectile`, ProjectileGravity, GrenadeShell_01 | **dead**: PedTurret.act missing [N] |
| `object-physical-explosion-turretprojectile` | HK_DLC_FireGrate_01_Effect, ExplosionNoDamage | only referenced by the dead set |
| `object-physical-character-Thug_18k_turret` | an ordinary ranged 18K thug archetype | no turret behaviour |
| `object-physical-explosion-basic` | grenade explosion: HK_GrenadeExplosion_01, CanTriggerVehicleExplosion, shake 5 / 60 m, full force to 3.25 m, 0 at 4.25 m | used by the grenade launcher's FireMode2 |
| weapons with an explosive projectile | rifle-grenade FireMode2 (`ExplosionType basic`, ProjectileGravity 9.8, BulletLifeSpan 2, BulletEffectID GrenadeShell_01, Tracer Grenade_TracerBeam), rifle-DLC_MGL (top level `ExplosionType invisible_force`), rifle-turret (top level) | top-level keys are read like the FireModes ones (base `object-physical-weapon-firearm` carries ProjectileGravity / BulletType at top level) [N data, I engine] |

No SD vehicle has a turret, gunner seat, cannon or a character-manned mounted gun; the only
vehicle weapon is the TwinAuto pod pair of the Wheels of Fury car [N: data + Vehicle.act].

### 1.2 The TwinAuto system (Vehicle.act, dumped with `sdpack vehweapon-act Vehicle.act`, `mods/tank/research/act_dump.txt`)

Global entry E893198E, 25972 objects. Two cooperating parts [N]:

* **Vehicle side** — bank `GunPods` @0x17B870 (in the vehicle object's tree):
  `PropertySymbolCondition MountedHardPoint == TwinAuto` (+0x34 name, +0x40 value),
  `TargetIsPlaying Ride`, not reloading. Child `GunPodsOpen` @0x18A8A8 plays
  `AnimationTrack TransTerr_Guns_Object` on weight sets `GunPodR` / `GunPodL`, references the
  animation bank `DLC_TransTerr` (AnimationBankReferenceTrack), plays the pod-open sound, then
  `FullyDeployedKEY` / `GunSpawner` (SpawnTracks, StimulusTracks) and `AimModeKEY`:
  `RightAimed/Right` with 12-degree sectors `330to342`, `342to354`, `354to6`, `6to18`, ...
  each playing **one frame range** of `TransTerr_Guns_Aim_BlendTree_Object` (1/30 s per sector,
  blend 0.067 s) on `GunPodR`, plus `TransToRearRight` / `TransToFrontRight` transition clips.
  So SD's "turret aim" is data: an ActionTree picks a pre-baked frame of a sweep clip by the aim
  sector. `GunPodsClose` folds them. The clip (Animation C258591C, 18 tracks, 21 frames, 0.67 s)
  carries **translations** for the gun bones (M_GunDoorR01 / M_GunArmR01 ... at the TransTerr
  bind positions) [N anim-info], so it cannot drive a gun placed elsewhere on another rig.
* **Occupant side** — bank `MountedHardPoint` @0xCF610 (in the occupant's vehicle tree):
  `IsPlayer`, `TargetPropertySymbol` (target = the vehicle) `MountedHardPoint == TwinAuto`,
  `TargetIsPlaying GunPodsOpen`, `Request VehicleFocus (215) OR Fire (88)`, not `NotInteractable`.
  `MasterSpawn` → `AddWeaponToInven`: **`ObjectCreateTrack` +0x38 = 0xF0E43AEC
  (rifle-assault_vehiclemounted)**, `TargetAssignTrack` (0x37 LAST_CREATED_OBJECT → 0x11
  EQUIPPED), `TargetSpawnTrack`, `TargetAttachTrack` to `Bip01 R Prop` / `Grip R Hand`,
  `HideWeapon` (HideTrack); `RemoveWeaponFromInven` detaches; `ForceStow*` stows the
  character's own guns first. `Exit` when the pods close.
  Result: the driver holds the hidden mounted gun and SD's **drive-by aiming** fires it toward the
  reticle (the bullets come from the hidden weapon's `Muzzle`, i.e. the driver's hand) [N tree,
  I: muzzle origin].
* `FireEMP` @0xCF098: AttackCollisionTrack + HK_Vehicle_EMP_01 when the AI behaviour `EMPFire`
  is set (Wheels of Fury EMP).
* **AI**: the bank requires `IsPlayer`; AI drivers never get the mounted weapon [N].
* **HUD**: the hidden weapon's `HudReticle RIFLE` and ammo counter (inventory item CAR_TURRET).

### 1.3 Engine functions involved [N]

| GOG | what |
|---|---|
| 0x2F0760 | ObjectCreateTask::Begin (vtable 0x1718450 slot 1): ctx+0x10 = actor; calls 0x2FD480(ctx, &track+0x38, actor TransformNode+0x80, prio); assigns the result to target 0x37 through the actor's targeting system (0x54EF80) |
| 0x2FD480 | create-from-qSymbol: 0x1F7BF0(set) → PropertySet, name `%s_CreatedItem_%s`, SpawnObject 0x5B73A0. Also called from 0x2EFF8B |
| 0x54EF80 / 0x54EDC0 | TargetingSystem AssignTarget: map ts+0x60 (index byte at +8+type), entries ts+0x58 stride 0x38, SimObject* at +0x28 |
| 0x69A650 | PhysicsMoverInterface vfunc 16 (also Car/Bike/Boat mover vtables 0x17F7408 / 0x17F6128 / 0x17F7298): per-frame vehicle visual update, so = this+0x28, BaseAnimationComponent 0x513DF0(so) +0x98 → pose = +0xF0, writes wheel / axle bones with SetQsTransformLS 0x1BDCF0, SetPositionLS 0x1BC700, SetPositionMS 0x1BCA90 |
| 0x1BBE70 / 0x1BDCF0 | SkeletalPose::GetQsTransformLS / SetQsTransformLS (hkaPose at pose+0xF8; hkQsTransform t, q, s) |
| 0xB9AE0 | Director::Instance (= *0x2173DF0), +0x50 current camera component, its Camera at +0x50: mView +0x40, mTransformation +0x80 (view dir = -row 2, used so at 0x145B40), mProjection +0xC0 |

## 2. The Saboteur

### 2.1 Which vehicles

Dynamic0.megapack bundles (tools: `mods/tank/stage/find_packs.py`, `list_pack.py`):
`VH_NZ_TK_PanzerMk3_01` ("Medium tank. These are the beasts that conquered most of Europe." — the
common Nazi tank, chosen), `VH_NZ_TK_KingTiger_01` (heavy, 10 m), `VH_NZ_TR_HalfTrack_01`
(weapon `WP_TUR_MG42_HalfTrack`), `VH_NZ_CR_Kubelwagen_mount` (the **Armed Sturmwagen**, strings
"Sturmwagen" / "Armed Sturmwagen"), plus gun objects `VH_OP_Panzer_barrel`, `VH_OP_Panzer_mg_front`,
`VH_OP_Panzer_Shell`, `TankSecondaryWeapons`, `VH_OP_KingTiger_*`, `MG42_Mount_Shield`.

### 2.2 How they are built [N mesh / templates]

* **Panzer III** `VH_OP_Panzer_mk3.msh`: hull + tracks + 12 road wheels; `bone_turret`
  (pivot native (0, 1.881, 0.223)) → `bone_turret_pristine` / `_damage`, with `bone_hatch`,
  `hp_barrel` (trunnion, local (0, 0.253, 1.008)) and `hp_driverseat` inside the turret group;
  `hp_mg_front` (hull MG ball, (-0.763, 1.615, 1.807)); `wheel_fl/fr/rl/rr` at the track
  corners. The gun is a **separate weapon object** `VH_OP_Panzer_barrel` (Weapon template:
  Ordnance `VH_OP_Panzer_Shell`, Crosshairs `reticle_tank`, CameraSetting `Camera_SightedIn`,
  MuzzleFlashTime 0.2, Light `LIGHT_Weapon_Panzer`, Automatic) mounted at `hp_barrel`, the hull
  MG another (`VH_OP_Panzer_mg_front`: Ordnance `BULLET_Tank`, flash 0.02, automatic). Physics
  `VirPanzerMk3` (OnGround / OffGround / FakeDrive wheels). Materials: occumed_main01 atlas with
  a `camouflage` (uv × (1,5) / (1,1)) or `det_charred` albedo multiply (shader listings),
  decals (decal_nazi_2_ab), crack sheets.
* **Kuebelwagen_mount**: a 4-door car (doors, bone_steering, hp_driverseat / passengerseat1-3,
  windshield) + `hp_mg_mount` (pintle head, native y 2.10), `hp_mg_gunner` (gunner stand point);
  gun object `GB_WP_MG42_weapon01` (hp_barrel at its muzzle, hp_shelleject) in the same bundle.
  `WP_TUR_MG42_HalfTrack`: Ordnance `Turret_Bullet`, Crosshairs `mounted`, CameraSetting
  `Camera_MG42_Kubelwagon`, automatic, flash 0.1.
* **Animations** (`extracted/anims/animations.json`): there are **no turret traverse / gun
  elevation / recoil clips** — Saboteur turns turrets and guns procedurally (the weapon objects
  are aimed by code). Gunner character clips exist (`vehicle_kubel_gun_AIM_LMR_UP/MID/DWN`,
  `vehicle_kubel_gun_bail/eject`, `vehicle_mg42_low_*`, `MG42_fire_*`), for the separate gunner
  seat SD does not have.
* Ordnance template values (`VH_OP_Panzer_Shell`, `BULLET_Tank`, `Turret_Bullet`) are not in the
  extracted template set; SD values were tuned instead (section 3.3).

## 3. Mapping and implementation

### 3.1 Design

| feature | how | data / loader |
|---|---|---|
| drivable body, wheels, collision, damage, TrueCrowd | the Citroen pipeline generalised: `sdpack armed-vehicle-model` (625MHC01 donor rig / collision / palette, VEHICLE.md 7) | data |
| shooting while driving | `MountedHardPoint = TwinAuto` in the mod vehicle set → SD's own bank gives the driver the hidden `rifle-assault_vehiclemounted` (MG) | **data** |
| own weapons (cannon with explosive shells, MG42, MG34) | weapon sets derived from `rifle-assault_vehiclemounted` (keeps item CAR_TURRET, hidden model, Rifle.act); the loader makes 0x2FD480 create them instead of the stock set when the player's vehicle carries `SDMOD_VehWeapon = <id>`; `cycle_key` switches (next aim) | loader (`vehweapon.cc` part 1) |
| explosions / impacts / tracers / muzzle flash / shake | stock SD FX through the weapon sets: `ExplosionType object-physical-explosion-SDMOD_TankShell` (parent `explosion-basic`: HK_GrenadeExplosion_01, radius 4-5.5 m, shake 7), `BulletEffectID GrenadeShell_01`, `Grenade_TracerBeam`, stock bullet impacts / decals / muzzle flash of the hidden weapon | data |
| turret traverse, gun elevation, recoil, hull MG | the parts are skinned to free donor bones `M_PlaceHolder01..03` (children of M_Body, identity at the origin in 625MHC01, nothing in Vehicle.act animates them [I]); the loader writes their local transforms after the stock wheel-pose update 0x69A650 toward the camera aim point (rate-limited, clamped; recoil = visual kick on the fire-key edge) | loader (part 2) |
| native Saboteur turret / recoil clips | none exist (2.2) → procedural, like Saboteur | — |
| TransTerr gun-pod aim (sector clip) | not reusable: the clip translates the TransTerr's own gun bones (1.2) | — |
| gunner seat | SD has no gunner seat / manned-gun state; the driver fires (TwinAuto) — Saboteur's gunner clips unused | — |

### 3.2 `sdpack armed-vehicle-model` (armedveh.rs; a copy of vehicle.rs, which is unchanged)

```
sdpack armed-vehicle-model <body.glb> --name TANKPZ3 --path "Data\Mods\Tank\PanzerIII" --out <src>
   [--scale 0.9] [--donor 625MHC01] [--donor-wheel ...]
   [--part <sabNode>=<SDBone>]...  [--attach <part.glb>@<sabNode>=<SDBone>]...
   [--pivot <SDBone>=<sabNode>]... [--drop <sabNode>]... [--seat <sabNode>]
   [--report-bones b1,b2,..]       -> "vehweapon bone <b>: index i, model-space pivot x,y,z, rest rotation q"
```
Differences to vehicle-model: one material (donor misc |6|) + texture pair `<NAME>_D<k>` /
`_N<k>` per Saboteur colour image (no single civilian atlas; military paint is in the textures);
albedo multiply terms (camouflage) **baked** into a per-image variant; decals (`dec*`) and every
`*_damage` / `Damage` subtree dropped; MASK cut-outs per image; attached parts placed at the host
node's world transform; vertex groups split at 5000 (tank: 4168 / 2509 / 4645 / 2009); doors,
steering, rear seats fall back to the donor's mapped pivots when absent; `--seat` puts the
driver at a Saboteur seat node (tank: inside the hull; Kuebelwagen: seat height only);
collision / bounding box from the body without attached parts and with the top at the 99.7 %
vertex quantile (the Panzer's antenna would make it 3.2 m tall). Staging of the Saboteur meshes:
`mods/tank/stage/stage_sab.py` (rigid intact variant, albedo terms, externalised PNGs; bone names
resolved by `resolve_bones.py` → `bone_names.json`).

Results (build\vehicle-model.log, both `ARMED_VEHICLE_MODEL_VERIFY PASSED`, packs `SDPACK_VERIFY PASSED`):

| | Sturmwagen (scale 0.86) | Panzer III (scale 0.9) |
|---|---|---|
| size | 4.10 × 1.89 × 1.79 m (MG to 1.95) | 5.62 × 3.05 × 2.61 m (gun to +4.49) |
| wheelbase / track / wheel radius | 2.67 / 1.46 / 0.361 m | 2.98 / 2.59 / 0.285 m (road wheel) |
| handling (stock defs only) | Vehicles-GopherProperties (2000 kg) | Vehicles-CungSauProperties (8000 kg, 900 Nm, 90 km/h, r 0.38) |
| parts → bones | MG42 → M_PlaceHolder02 (34), pintle pivot M_PlaceHolder01 (33) at (-0.003, 0, 1.807) | turret → 33 at (0.298, 0, 1.693), gun → 34 at (1.206, 0, 1.921), hull MG → 35 at (1.724, -0.687, 1.453) |
| body | 19 meshes, 9932 tris, 8 texture keys | 14 meshes, 8478 tris, 4 texture keys (2 camouflage bakes) |

### 3.3 Weapon / explosion sets (new names, parents stock)

| set | parent | key values |
|---|---|---|
| `object-physical-weapon-firearm-rifle-SDMOD_MG42_Mounted` | rifle-assault_vehiclemounted | Damage 36, RateOfFire 0.06, 250 rounds, HEAVY reaction |
| `object-physical-weapon-firearm-rifle-SDMOD_TankCannon` | rifle-assault_vehiclemounted | Damage 400, PropDamage 500, RateOfFire 2.5, single shot, ExplosionType SDMOD_TankShell, ProjectileSpeed 220, gravity 2, life 4 s, GrenadeShell_01, Grenade_TracerBeam, 40 rounds |
| `object-physical-weapon-firearm-rifle-SDMOD_TankMG` | rifle-assault_vehiclemounted | MG34: Damage 34, RateOfFire 0.07, 300 rounds |
| `object-physical-explosion-SDMOD_TankShell` | explosion-basic | full force to 5.25 m, 0 at 5.5 m, shake 7 / 70 m |

All are registered as weapons (`[weapon.*]`, content.cc). The vehicles: `object-physical-vehicle-SDMOD_Sturmwagen` /
`-SDMOD_Tank` (parent 625MHC01; both animation components name the new rig; `MountedHardPoint`;
`SDMOD_VehWeapon`; tank armour multipliers 0.05-0.1, tyres 0, CopBus audio, CungSau chase camera).

### 3.4 Loader `vehweapon.cc`

mod.ini `[vehweapon.<id>]` (full key list in the file header and `mods/*/mod.ini`): `weapons=`,
`cycle_key=`, `turret_bone/pivot/yaw_min/yaw_max/speed`, `gun_bone/pivot/pitch_min/pitch_max/speed`,
`recoil/recoil_time/recoil_cooldown/recoil_weapon`, `mg_bone/pivot/yaw_*/pitch_*/speed`, `aim_distance`.

* Hooks (prologue-checked, `scripts/prologue_check.py ... vehweapon.cc` → 7 OK): 0x2FD480
  (substitution; only for 0xF0E43AEC, actor = local player, his VEHICLE target a configured mod
  vehicle) and 0x69A650 (call original, then drive the bones of a configured vehicle the player is
  in). Calls: 0x513DF0, 0x1BBE70, 0x1BDCF0, 0x190A60, 0xB9AE0, qPropertySet::Get<qSymbol> 0x1EA060.
* Aim point = camera position + view direction × aim_distance, taken into the vehicle frame
  (TransformNode world rows). Turret yaw about its pivot; gun = turret yaw × elevation about its
  pivot rotated with the turret, recoil along the barrel; hull MG independent in its cone.
* Wiring: `loader/src/hooks.cc` — add `bool InstallVehWeapon(); // vehweapon.cc` inside
  `namespace sdmod` (above `static std::vector<Mod> gMods;`) and, in `InstallHooks` right after
  the `InstallNpcSpawn()` line, `if (!InstallVehWeapon()) Log("vehicle weapons (vehweapon.cc) inactive");`
  (before `InstallContentHooks`, which temporarily patches Get<qSymbol>). `loader/build.cmd`: add
  `"%ROOT%src\vehweapon.cc"` to the cl source list. Checked in a scratch copy of the loader: builds
  with no warnings (/W3).

## 4. What only the game can confirm [I]

1. The TwinAuto bank fires for a non-TransTerr rig (GunPodsOpen plays clips whose bones our rig
   lacks; `AnimationRequiredIsLoaded` must pass for DLC_TransTerr) — first test: Sturmwagen without
   the loader's vehweapon part, hold VehicleFocus / Fire while driving.
2. Bullets / shells from the hidden weapon: origin (driver's hand inside the tank hull) and
   whether the projectile ignores the own vehicle; explosive shell from a vehiclemounted-derived
   set (top-level ExplosionType).
3. M_PlaceHolder bones: not animated or reset by the vehicle pose / PoseDriverSet CAR; writes after
   0x69A650 are visible (same point the wheels are written); skinning follows.
4. Camera row 2 sign and frame (turret faces the camera direction, not the opposite).
5. Handling: CungSau definition on the tank's 2.98 m wheelbase / 2.59 m track, road-wheel radius
   0.285 vs definition 0.38 (hull ~6 cm high); Gopher on the Sturmwagen.
6. Tank driver enter / exit through the donor side doors (no door geometry), seat inside the hull.
7. Collision: donor boxes stretched (tank Body_P ×1.23 / ×1.64 / ×1.86; bullet MOPP uniform ×1.76
   is longer than the hull).
8. Default drive-by aim limits (`default_left/right_aim_limit` ±45, inherited) vs turret yaw ±180.

## 5. In-game round 1 (2026-11-30) and fixes

| report | cause | fix |
|---|---|---|
| CRASH shooting the tank: C0000005 read 0x8 at GOG 0x449DC2 (stack 0x45CC28 ← 0x464151 ← 0x44F8AB ...) | not the collision: 0x45CBB0 allocates an explosion instance and its ctor 0x449C20 looks the weapon's `ExplosionType` up in `ExplosionTypeInfo[34]` @0x2403430 and reads `[entry+8]` unchecked. The table is filled once by 0x469420 from `object-manifest` → `archetypes.subfolders.physical.explosion` (16 stock types), so `object-physical-explosion-SDMOD_TankShell` was null [N] | `vehweapon.cc` appends mod types (mod.ini `explosions=`) exactly as 0x469420 does (pool 0x216B300, 0xC0 "ExplosionTypeInfo", ctor 0x44A1B0, init 0x469770; teardown 0x4760D0 frees them like stock), retried every frame until the set exists; plus a guard hook on 0x449C20: an unknown type becomes `object-physical-explosion-basic` instead of a crash. **Any mod `ExplosionType` needs this** |
| tank turret turns with nobody inside | the player's `eTARGET_TYPE_VEHICLE` target outlives the ride | occupancy = the vehicle's own role targets `VEHICLE_DRIVER`..`PASSENGER4` (4..8) == player; if the vehicle maps none, player VEHICLE target + inside `occupant_box_*`. Not occupied → turret / gun / MG slew back to rest, then writing stops |
| Sturmwagen: player sits too low | `--seat hp_driverseat` set the sync to the Saboteur seat node (0.58 m); the Kübelwagen's front seats are a raised box (cushion top ~0.91 m) | `--seat` dropped: sync from the donor's steering-wheel-to-seat offset = 0.80 m front, 0.78 m rear (Citroën rule: sync ≈ cushion − 0.115) |
| Sturmwagen: MG must be manned | SD has no gunner seat / standing-ride state | **gunner mode** (loader): sit in a rear seat, press G (`gunner_key`): that seat's sync bone (`seat_bones`) is moved to `gunner_pos` behind the pintle at gun height and turns with the MG (the occupant's Sync01 attachment follows the bone); the MG follows the aim only in gunner mode (`aim_roles=1`); the passenger's drive-by fires the MG42 set (the TwinAuto bank only needs IsPlayer); the driver gets no mounted gun (`driver_fires=0`). G again / leaving the seat restores the seat bone |
| tank collision = stretched sedan | donor hulls affine-mapped | `--box-collision M_PlaceHolder01`: the two Body_P convex hulls become boxes (hull (-2.51 -1.49 0.25)..(3.01 1.49 1.76), turret (-1.20 -0.96 1.66)..(1.27 0.96 2.61)) with unchanged vertex / plane counts (corners cycled, 6 face planes cycled, convex radius inset); bullet MOPP meshes uniform `--mopp-scale 1.45` (was 1.76: overhang 1.1 m → 0.5 m) |

Gunner-mode limits / next step: the gunner keeps the stock seated passenger pose (raised); a
standing pose needs a clip — Saboteur's `vehicle_kubel_gun_AIM_LMR_UP/MID/DWN` retargeted with
`sdpack anim-retarget` and played for the gunner (clip-swap of the rear-passenger drive-by aim
clips, which needs the MG42 set to carry its own `[items]` key + `[actiontree] alias` to
`eINVENTORY_ITEM_CAR_TURRET` so `clipswap.cc` scopes to it). Role → seat bone order
(passenger 1 = C_SeatSync02 ...) and passengers getting the TwinAuto gun are [I].

## 6. Round 2 (2026-11-30): bullet-decal crash, standing gunner

**Crash GOG 0x1EBA8** (NPC shooting the Sturmwagen; stack 0x1BFB98 ← 0x4645): skinned bullet
decals. 0x1BF970 builds a `SkinnedDecalQuery` (0xF8 bytes, **8** `ClipResult` slots at +0x00..+0x38,
count at +0xF0); its ctor 0x1BF20 stores the count it is given (one per mesh of the hit body
model) and fills that many slots, then 0x1EA60 writes the query matrices from +0x40 — a 9th
mesh overwrote slot 8 and the loop read a matrix float as a pointer [N]. Stock body models have
at most **8 meshes** (`sdpack vehweapon-meshstats`: histogram 1..8, max 8 WANGANCOP01) and at most 4
vertex groups. The Sturmwagen had 19, the tank 14 (one mesh per material × image × group).
Fix in `armed-vehicle-model`: all colour images in **one atlas** (shelf-packed, ≤ 2048 × 4096;
triangles of tiling textures are **split along the integer uv lines** so each piece maps exactly
into its cell — Sturmwagen 815, tank 2186 pieces, nothing clamped), one double-sided misc
material, vertex groups filled in order to ≤ 5730 → **4 meshes / 4 groups** for both (hard error
above 8). **The Citroën (vehicle-model) has 9 meshes and is exposed to the same crash.**

**Standing gunner** (Sturmwagen gunner mode, `vehweapon.cc` + `sdpack gunner-pose`, `sdpack/src/gunner.rs`):
* clips: `tools/sab_streamed_clip_export.py` exports the streamed Saboteur clips
  `vehicle_kubel_gun_AIM_LMR_UP/MID/DWN` (51 frames each; model space = the vehicle's native frame:
  the `globalsrt` root sits on `hp_mg_gunner`, `bone_attach_rhand` on `hp_mg_mount` [N]). The
  LMR sweep is not needed (the gunner turns with the mount); the middle frame of each clip is used:
  gun elevation UP +41.6°, DWN −44.4° (measured from the hands about the mount).
* retarget onto BasicMale with the anim_retarget method (basis C, rest alignment; unmapped bones
  from stock `RIFLE_Stand_Idle`), body blended MID↔UP/DWN by the MG elevation, both hands solved
  onto the MG42 grips (Saboteur hand positions about the mount, scaled with the vehicle, turned
  with the MG) by two-bone IK for every elevation −12..40° step 2° (IK error 0.000 / 0.002 m), and
  `Direction` solved so `Sync01` keeps the stock `Car_Passenger2_Idle` model transform S (the
  passenger attachment point). Feet on the rear bench (toes z 0.68–0.82), head 2.12 m.
* output `build\gunner_pose.sdgp` (61 bones × 27 elevations; `GUNNER_POSE_VERIFY PASSED`) and the
  seat-bone transform G = V·S (`gunner_pos`, `gunner_rot` in mod.ini), V = character → vehicle.
* loader: in gunner mode the seat bone gets G turned with the MG yaw, and the table row for the
  current MG elevation (lerp/nlerp) is written onto the gunner's own skeleton with
  SetQsTransformLS after the vehicle visual update 0x69A650. **[I]** that this lands after the
  character's animation pose (vehicle-bone writes at that point are proven visible; the
  character's pose order is not). If the gunner still shows the seated pose, the write point has
  to move to a per-character post-pose hook (next RE step).
* `install.ps1` also copies `build\*.sdgp`.

## 7. Round 3 (2026-11-30): gunner mount, seated test, ammo, projectile origin

* **Gunner mount** (Sturmwagen): SD gives the player no way into a passenger seat. The loader now
  calls the engine's own force-enter, `VehicleUtil` 0x686500 (vehicleutil.cpp; the Skookum command
  `force_enter_vehicle_seat` 0x4F9F00 calls it as (character, vehicle, eTargetType seat, bool,
  false, false)) when the player is on foot within `mount_radius` of `mount_point` and presses
  `gunner_key` (G): seat `gunner_seat=6` (VEHICLE_PASSENGER2) → gunner mode (standing pose, MG
  follows the aim, fire = MG42). G again → immediate seat detach 0x678340 (plays
  `...\GetIn\HelperFunctions\SeatDetach\Immediate`). [I] the bool argument (`gunner_enter_flag`)
  and that the call is safe from the vehicle visual update. **Not done: the HUD context-button
  prompt** (SD's interaction prompt system is not reversed yet; the key works without it).
* **Seated test**: vehicles do not map the driver/passenger role targets, and the occupant-box
  fallback fired next to the tank. Now: the player's VEHICLE target is this vehicle AND (mounted
  by the loader OR his origin within `seat_radius` 0.7 m of the driver seat bone C_SeatSync01).
* **Ammo**: cannon, MG34, MG42: clip = reserve = 9999 (no reload in a session).
* **No shells / bullets**: the hidden mounted gun fires from its `Muzzle` bone in the occupant's
  hand, inside the tank hull (and inside the Sturmwagen's stretched collision). New
  `sdpack vehweapon-gunrig`: a copy of the stock AssaultRifle001 rig (PropRigs.bin, same bones,
  ModelMap and model) with `Muzzle` moved along the barrel (−Y): TANKGUN001 +3.6 m (out of the hull
  in every direction), SWMG42GUN001 +1.4 m; shipped as `Data\Mods\<id>\*GunRig.perm.bin`, preloaded,
  named by the weapon sets' `RigName`. `GUNRIG_VERIFY PASSED` (only Muzzle moved, inverse binds
  refitted). [I] that SD spawns the projectile at that bone (ProjectileSpawnBoneName) and aims it
  at the reticle target; tracers / muzzle flash start there too.

## 8. Round 4 (2026-11-30): HUD prompt, immediate weapon switch, explosive shells, gunner arc

* **HUD prompt** = SD's `ActionButton` widget (`*(0x2430BB8)`: +0 button id, +4 visible, +5 dirty,
  +8 caption qString, +0x30 mode), drawn every HUD frame by 0x613500 → Flash `ActionButton_Show`
  (0x5E2560: icon from the button id via the input map, caption, mode) / `ActionButton_Hide`
  [N]. Driven like the Skookum command at 0x4EF860 (`show_action_button`: button letters a/b/x/y
  → 1/2/3/4, stick ids 0x15..0x1A) → `ActionButton::Show` 0x60CC20(widget, "$KEY", button, mode),
  `Hide` 0x5ECB30. The loader shows `prompt_mount` on foot within `mount_radius` of the post and
  `prompt_dismount` while mounted; texts via `[strings]`. The key that acts is still `gunner_key`
  (G), named in the text; the drawn icon is `prompt_button`'s (the game's action button) [I which
  key it shows on PC].
* **Weapon switch** (tank): immediate on the held mounted gun — its weapon-properties component
  keeps `WeaponTypeInfo*` at +0xB0 (fire mode +0xAC) [N GunComponent::Shoot 0x54F7B0 @0x54F91E];
  WeaponTypeInfo = 0x18-byte entries of 0x240EEC0 ({set uid, modes, FireModeInfo*[2]},
  0x538F70). The loader repoints +0xB0 at the other set's entry; caption shown 2 s on the same
  widget; keys `cycle_key` (X) and `cycle_key2` (middle mouse).
* **Explosive shells**: cannon now follows the stock explosive recipe (rifle-grenade FireMode2 /
  rifle-DLC_MGL): BulletType `Bullet` (not the mounted gun's `Bullet_Rifle`), ProjectileSpeed 110
  (was 220: suspected tunnelling past impacts), gravity 5, ArmingDistance 2 [I].
* **Gunner arc**: `gunner_yaw_min/max` ±110° while manned.
* Open (next round): gunner camera, RMB zoom, firing while manned without a driver (if the
  TwinAuto bank does not run for a passenger of an undriven car — its GunPods branch requires the
  vehicle's `Ride` node — fire directly through GunComponent::Shoot 0x54F7B0 / Shoot(flags)
  0x54F780 on the held gun).

## 9. Round 5 (2026-11-30): barrel firing, fire-mode control, holster, gunner camera / zoom, E key

### 9.1 The game's fire path [N, GOG]
* `GunComponent::Shoot(gun, owner, aiming, flags, sub, originSO, const qSymbolUC* bone)` 0x54F7B0:
  needs the weapon's props component (gun+0x88) and a non-empty clip (gun+0xD4[mode]); flags bit 0
  = spend a round; stores the shot: +0xE8 flags (-1 = none pending), +0x100 origin (safe ptr
  +0xF0), +0x108 bone uid (**read unchecked: never pass null**), +0x120 owner, +0x128 aiming,
  +0x130 sub; runs the cadence timer (+0xDC) and posts `play_gunshot` on the weapon.
* Fire stage 0x5615A0 (one caller 0x5918F9): origin's BaseAnimation creature (+0x98) → bone
  index (bone uid, -1 → default 0x2410290) → **0x3A94E0(creature, bone, out44)** (stub: pose
  +0xF0 → 0x1BBCE0) → projectile origin = out row 3, direction = out row 0 × ProjectileSpeed
  (0x526150); with `aiming` set it is re-aimed at the aiming component's target point; loop
  BulletPerShot × 0x464C50(ProjectileMgr *0x24033D0, owner, …, gravity +0x3C, arming +0x40, …).
* FireModeInfo (0x536D80) offsets: +0 weaponType, +4 ammo item, +8 clip, +0xC total, +0x10
  RateOfFire, +0x2C/+0x30 inaccuracy min/max, +0x34 ProjectileSpeed, +0x3C Gravity, +0x40
  ArmingDistance, +0x5C impulse, +0x64 spawn bone, +0x6C ExplosionType (qSymbol, case-sensitive
  0x180910), +0x70 BulletLifeSpan, +0x74 two-handed, +0x75 IsAutomatic, +0x78 BulletType (UC,
  default "Bullet"), +0x7C BulletEffectID (UC), +0x80 BulletPerShot, +0x88 damage mult, +0x8C
  VehicleDamage, +0x98 reaction, +0x110.. aim, +0x1A0.. recoil.
* Why the tank fired "minigun" bullets: the stock TwinAuto tree fires the hidden gun in the
  driver's hand once per gun-pod shoot track (several calls per trigger, origin = the weapon,
  bone = the track's pod bone, aiming = the drive-by aim) — so several rifle-like rounds from
  the hand, regardless of our set.
* Holster: Skookum `stow_equipped_firearm` 0x50C3C0 = `InventoryComponent::Stow(inv, 0, 4)`
  0x552CA0, inv = [[so+0x68]+0x270] (SimObject flag bit 14); `InventoryComponent::Equip(inv,
  item)` 0x5271F0 (thunk → 0x527200(inv, item, 0, 0)).

### 9.2 Loader (vehweapon.cc)
* Hooks Shoot 0x54F7B0, the fire stage 0x5615A0 and 0x3A94E0 (only when some `[vehweapon.*]`
  has `fire_bones`). A Shoot of one of OUR sets while the local player is in / on our vehicle is
  replaced by one shot per cadence (max(FireModeInfo RateOfFire, `fire_rates`)): origin = the
  vehicle, bone = `fire_bones[weapon]`, aiming = null (straight along the barrel bone, which the
  turret logic already points at the reticle). The fire stage of that gun gets the origin pushed
  `muzzle_lengths[weapon]` m along the bone's X axis (thread-local, one query). Stock calls of
  any other weapon pass untouched.
* `firemode.N`, `firemode_explosion.N`, `firemode_bullet.N`, `firemode_effect.N` write into the
  FireModeInfo of OUR set's own WeaponTypeInfo (logged before and after; also logged on each
  switch and on the first 3 shots per weapon) — covers XML values that do not reach the info.
* Gunner (`gunner_direct_fire=1`): LMB while manned fires through the same path; the gun is the
  held mounted gun if it is our set, else a loader-spawned MG42 object (ORM preload → SpawnObject
  0x5B73A0, parked in the body).
* `holster=1`: stow when the player is in our vehicle or mounted, re-equip the same item after.
* `gunner_camera=1`: Camera mTransformation / mView written behind the MG pivot (`gunner_cam_back
  / up / side`, smoothing `gunner_cam_smooth`), RMB → `gunner_zoom_back` + mFOVOffset
  `gunner_zoom_fov`; the aim is then taken from the chase camera component (+0x2B4 eye / +0x2C0
  look), not from the overridden matrix.
* `gunner_key2`: second mount key (Sturmwagen: E = gunner_key, G = gunner_key2).
* Guard made re-entrant (thread-local depth); gState reserved (engine calls under the lock).

### 9.3 Open [I]
* Whether the spawned MG42's GunComponent fire stage runs for an unequipped world weapon (log
  "gunner gun object … spawned" then "shot … fired" but no tracer = it does not).
* Camera writes vs a later camera update in the same frame (jitter / no effect = needs a camera
  hook); E key may also trigger the game's context action when one is in range.
* MG loop audio: each Shoot posts play_gunshot; the loop stop comes from the game's own release.
* Re-equip after holster: Equip of the stowed item (log shows the held object before / after).

## 10. Round 6 (2026-11-30): left-hand drive Sturmwagen (recipe specs/VEHICLE.md 7.6)

* Source [N, VH_OP_Kubelwagen_mount, native left = +x]: `hp_driverseat` (0.336, 0.557, 0.73) and
  `bone_steering` (0.38, …) on the LEFT; `door_fl/fr_pristine` pivots at z 0.469 = the REAR edge
  of the front doors (z 0.47..1.31), `door_rl/rr` pivots at the same z = the FRONT edge of the rear
  doors: front doors rear-hinged, rear doors front-hinged (both on the B pillar).
* `sdpack armed-vehicle-model --lhd` (armedveh.rs, ported from vehicle.rs): steering wheel kept on
  the left (no x mirror); C_SeatSync01 = M_Steer − mirrored donor offset (now (0.091, +0.315,
  0.80)), C_SeatSync02 its mirror; C_FeetSync01/02 swapped sides + each other's facing;
  C_HandSyncL/R reflected on the wheel; driver pedals mirrored; door roles swapped (left front
  door geometry → M_DoorR01, right → M_DoorL01, windows follow), front doors pivoted at their rear
  edge (x 0.121), rear doors at their front edge; door handle on the left door's front edge;
  front-door collision bodies / parkour / edge records renamed crosswise (`STURMWAGEN_DoorR01*_P`
  = the left body). `fit_rig` takes the rotation overrides (vehweapon-gunrig passes none).
* `sturmwagen.xml`: component_VehicleProperties.door_phantom_info as the Citroën's (M_DoorR01
  extend_left, rear-hinged front doors extend_forward), extentX 1.08 for the 0.72 m doors.
* mod.ini `[vehicle.sturmwagen] lhd=1`. Character clips: the Citroën's global
  `[clipswap.citroen_lhd]` rule (when=lhd_vehicle matches every registered LHD car, file
  Data\Mods\Citroen\Citroen_LHD_Anims.bin) — a commented copy of the rule is in the Sturmwagen
  mod.ini for installs without the Citroën mod (`lhd_clips.txt` copied). No door object clips
  (front doors rear-hinged).
* Gunner unaffected: rear seat (type 6, C_SeatSync03) is not mirrored (vehlhd excludes 6..8).
* Tank: not LHD (no doors / enter-exit clips relevance; the driver test uses C_SeatSync01).

## 11. Round 6b (2026-11-30): MG prompt lost to a pickup prompt, no driving while aiming

* "Tire iron" pickup at the post = most likely the loader-spawned MG42 object (round 5 gunner fire
  fallback): a SpawnObject weapon is never attached, keeps the spawn position in the world (no
  SetMotionType, WEAPON_PHYSICS.md) and is a pickup with its inventory item. Now deleted
  (SimObject delete 0x190550 → 0x1906F0(manager 0x235C3A0, so)) as soon as the player is not the
  mounted gunner.
* Prompt priority: ActionButton Show 0x60CC20 / Hide 0x5ECB30 hooked; while our prompt is renewed
  (each frame, 0.3 s expiry) other callers' Show gets our caption and their Hide is ignored.
* Driving while aiming: the holster used the seat-radius role test; the drive-by aim lean moves
  the driver out of seat_radius, so every aim frame toggled Stow / Equip (re-equipping the on-foot
  gun inside the vehicle) [I: cause, log shows the stow / re-equip lines]. In-vehicle is now the
  CharacterOccupantComponent (0x96000001, vehicle @+0x78) or mounted or the role test.
