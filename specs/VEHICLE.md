# Vehicle (car) files and runtime: how a stock SD car is built, and how sdmod adds one

Reference donor: `625MHC01` (PropertySet `object-physical-vehicle-625MHC01`, "4Dr- 625MHC", the
common 4-door sedan that the taxis also use). Checked against Klienod01, Enterprise01, Loewe01,
Odaiko01, Cheer01, SES01, Limo01, Bismarck01, Terre01. Byte dumps: `specs/dumps/vehicles/`
(`625MHC01.txt`, `WheelStyle13.txt`); dumps of the mod files: `mods/citroen/build/dumps/`.
Same conventions as `WEAPON_MODEL.md` (qChunk, qResourceData header, uid rules, buffers,
materials, texture sets: everything there applies unchanged). Tags: **[N]** proven from bytes or
exe disassembly, **[I]** inferred / needs an in-game check. Exe addresses are GOG CL492282.

---------------------------------------------------------------------------------------------------

## 1. PropertySet chain

```
object-physical-vehicle                 ObjectType = Vehicle, ActFileName = Data\Global\Act\Vehicle.act [N props]
 └ object-physical-vehicle-CommonCar    driver classes (VehiclePriorityClassList AverageDriver ...), defaults
    └ object-physical-vehicle-625MHC01  the archetype (all fields below)
       └ (625MHCTaxi01 ...)             re-skins: other ResourceList / TextureSetList / VehicleLook
```

Archetype fields that matter [N, upstream/Files/GlobalProperties/object-physical-vehicle-625MHC01.xml]:

| property | 625MHC01 value | meaning |
|---|---|---|
| `component_PhysicsMover` (PropSet `component_CarPhysicsMover`) | | read by the exe at 0x6877A0 [N] |
| .physicsPropertySetHuman / AI | `Vehicles-625MHC01Properties` / `Vehicles-AI_625MHCProperties` | handling definition, see sect. 5 |
| .modelName | `625MHC01` | prefix of the collision mesh names (`<M>_Body_P`, `<M>_BodyBullet_P`) [N 0x475B30] |
| .boundingBoxMin / boundingBoxMAx | (-2.3 -0.8 0) / (2.25 0.8 1.4) | spawn-area clear (VehicleSpawnSensor 0x5B3000) [N], culling [I] |
| .lowLod* | throttle 12, brakes -60, max speed 50, min turn radius 2 | kinematic traffic model [N values, I units] |
| `component_BaseAnimation` (PropSet `component_CharacterAnimation`) | RigName `625MHC01`, WeightSetFileName `Data\Global\Act\VehicleWeightSets.wst`, PoseDriverSet `Car` | the rig (sect. 3) |
| `component_StreamedResource` | ResourceList [`Data\Vehicles_New\625MHC01`, `Data\Vehicles_New\WheelStyle13`], TextureSetList [`..\625MHC01_ts001`, empty], EntityType `FourWheelVehicle`, TrueCrowdSelectionType 2 | files (sect. 2) through the TrueCrowd database (sect. 2.4) |
| `component_VehicleProperties` | eSIM_OBJ_VEHICLE_TYPE_CAR, aim limits ±45, door_phantom_info per door (M_DoorR01 ... extentX 1.65, extentY 0.78, door_height 0.55, height_offset 0.3) | occupants / door blocking volumes |
| `component_VehicleAudio` | `Vehicles-Audio-CompactCarFourAudioProperties` | engine / horn / skid banks |
| `component_VehicleEffects` | DamageTransfer `vehicle4door`, EffectGroupName `common4doorcar`, dirt | smoke / fire / glass / sparks |
| `VehicleLook` | 9 paint names (GoldPaint ...) | `StateBlock.<name>_VehicleLook` (exe format string at 0x5881CD [N]) |
| `ChaseCameraParameters` | `Cameras-ChaseCameraCommon` | names exe-table cameras ("Car Drive") |
| `component_SimObjectProperties` | eSIM_OBJ_TYPE_VEHICLE, `Targeting-SubTargetingProfiles-VehicleFourWheels` | |
| Parkable, TranJobName, Description | | |

The `Vehicles-*Properties` PropertySets are empty shells (`Vehicles-SESProperties` = Parent only);
the values printed in the port's `cache/props.txt` come from the Global PropertySet binaries, but the
exe builds the physics from qReflect objects, see sect. 5 [N].

## 2. Files

### 2.1 Body file `Data\Vehicles_New\625MHC01.perm.bin` (Vehicles E2B54E93; temp is 0 bytes)

| chunks | content |
|---|---|
| 8 × Material `F5F8516F` | `625MHC01|n|<tex>.625mhc01`: paint (shader 9EBC315A hk_vehicle, sbVehicleLook = DefaultPaint_VehicleLook 13346281, texDiffuse = DEFAULTDIFFUSE01 placeholder, texBump/texDamage = V_DAMAGE01_N/_D, texSpecular DEFAULTBLACK), misc (hk_vehicle, MiscTexPage_VehicleLook C795FDFF, V_625MHC01_MISC01_D/N/S), engine (V_ENGINE01_*), taxi decal / massive (texDiffuse2 = DEFAULTDIFFUSE02/03, UV1), glass (shader ADE348E5, Glass_VehicleLook 8E379A55, V_GLASS01_D, DoubleSided), light glass (+ texEmission V_625MHC01_GLASS01_E), one HK_SCENERY UVNT material |
| 5 × BonePalette `982456DB` | one per skinned model; 125 names = the rig's bones in rig order |
| 39 × Buffer, 5 × Model | `625MHC01_MT00_BODY_A/B/C` (LODs; A: 8 meshes, 4899 tris, AABB (-2.287 -0.943 0.155)..(2.293 0.943 1.401)) and `625MHC01_MT01_BODY_A/B` (morph targets: `MorphTarget.0.0.n` buffers, 0.1 m AABB) |
| 3 × `E5150CC0` (type E5150EE3) | `625MHC01_Body_P`, `_DoorR01_P`, `_DoorL01_P`: count @0x58, u32 @0x60, records @0x70 stride 0x24 {float3 pos (z 0), float3 vector (|v| ≈ 1.06), u32 flag, f32 1.0, u32 0}: footprint points around the car [N layout, I meaning] |
| 1 × CollisionMeshBundle `BD226A08` (type 1723EA91) | named `625MHC01`; 14 bodies (sect. 4) |
| 4 × ParkourContainer `BDE53ECA` | `_Body_P` ×2 (identical), `_DoorR01_P`, `_DoorL01_P`: AABB @0x58/@0x64, u32 edges @0x88, u32 vertices @0x8C, float3 vertices @0xA0, then u16 edge triples [N layout] |
| 1 × RigResource `1418DD74` | `625MHC01` (sect. 3) |

No textures in the body file [N]. Texture sets: `625MHC01_ts001` (GLASS01_E/D, MISC01_S/D/N,
V_DECAL_BLANK01_D2); shared vehicle textures (V_GLASS01_D, V_DAMAGE01_D/N, V_ENGINE01_*,
V_BULLETHOLE01_*, V_PAINT01_D) are in Vehicles `9023724C`, referenced by uid from every car [N].

### 2.2 Vertex formats (engine built-in decls, from TheoryEngine vertexformat.hh, sizes checked on the buffers [N])

| decl | uid | stream 0 | stream 1 | stream 2 |
|---|---|---|---|---|
| VehicleUVNTC | E234EF7A | FLOAT4 pos (w = 0 on disk; runtime damage/light state), BYTE4N normal, BYTE4N tangent (w = handedness) — 24 B | UBYTE4 blend indices, UBYTE4N weights — 8 B | HALF2 uv0 — 4 B |
| VehicleUV2NTC | BF900E9E | as above | as above | HALF2 uv0, HALF2 uv1 — 8 B |
| VehicleGlassUV2NTC | D08FF31A | as above | as above | HALF2 uv0, HALF2 uv1, COLOR4 — 12 B |
| UVNTC (wheels) | 911E1A51 | FLOAT3 pos — 12 B | HALF2 uv, BYTE4N N, BYTE4N T, COLOR4 — 16 B | |

Blend bytes [N data, I semantics]: index 0 = palette index of the rigid part bone (M_Body 0,
doors 1-4, hood 5, trunk 6, steer 7, bumpers 8/9, windows 14-20/25, lights ...), weight 0 = 0x01;
indices 1-3 = damage-marker bones `D_*` (101..124) with weights 0xFE / 0xFE / 0x00..0xFF: the body
is rigid per part (the port splits doors by index 0 and animates them [N, port vehicles5]) and
deforms towards the D_ markers on damage. Glass COLOR4 = tint 0x32 / opacity 0xB2 typical; uv0
indexes the V_GLASS01_D damage atlas (left half shatter mask, right half crack overlay).

### 2.3 Wheel file `Data\Vehicles_New\WheelStyle13` (Vehicles F6C11CC5)

1 material (shader D47FFA88 hk_vehicle_wheel, WheelSpec_SpecularLook, BuildingGlass_Fresnel,
V_WHEELSTYLE27_D/S/N), models `WHEELSTYLE13_A/B/C` (UVNTC, centred, axle along Y, radius 0.33,
COLOR0.a = 0 tyre / 1 rim). No rig. Right wheels use the mesh as is (wheel bones R identity),
left wheel bones are rotated 180° about Z [N rig].

### 2.4 TrueCrowd database (Global `Data\Global\TrueCrowd.bin`, chunk 90EEF023) [N]

`component_StreamedResource` resolves every ResourceList symbol through the TrueCrowd database
(EntityType `FourWheelVehicle` → entity with components FourWheelVehicleBody (14) and Wheel (16)).
Each resource entry (0x60 B: 128-bit tag mask + TrueCrowdModel, SDK truecrowddatabase.hh) holds
the resource path symbol (= **hash32 case-sensitive** of the path as written: `Data\Vehicles_New\625MHC01`
→ 6EC783DB), the model parts per LOD and the texture sets:

```
FourWheelVehicleBody entry 42 "625MHC01" path 6EC783DB, 3 LODs, 4 texture sets
  LOD0 [625MHC01_MT01_Body_A 9EC7A50F skinned 0 morph 2 (target), 625MHC01_MT00_Body_A C56679C5 skinned 1 morph 1 (base)]
  LOD1 [..._MT01_Body_B, ..._MT00_Body_B]          LOD2 [625MHC01_MT00_Body_C CCE442AB skinned 1 morph 0]
  TS 625MHC01_ts001 (symbol B4D29707), 625MHCTaxiCNY001_ts001, ..._ts002, 625MHCTaxi001_ts001
Wheel entry 30 "WheelStyle13" path 99B4CC63: LOD0..2 WheelStyle13_A/B/C (skinned 0), TS WheelStyle13_ts_001
```
(model part name hash = hash32_upper(name) = the Model resource uid.) **So the models a car draws
are named by its TrueCrowd entry, not by its files.** A new car needs entries whose parts name
its own models (sdmod: loader `tcdb.cc`, mod.ini `[truecrowd]`, `[truecrowd.models]`,
`[truecrowd.texturesets]`). No vehicle uses PartList / the PartDatabase (character parts system).

## 3. Rig (RigResource in the body file)

Payload 0x55A0 [N]: header as weapons (WEAPON_MODEL.md sect. 8) plus damage-marker tables:
counts @0xD0 (14 damage markers), @0xE0 (10 trigger markers), @0xF0 (26 base markers); Havok
2013 packfile @0x110 (hkaSkeleton, 125 bones), bone guids @0x110+hs, guid→index lookup, ModelMap
and CollisionMap **empty** (count 0: the body is skinned through BonePalettes, not bound by
ModelMap), inverse model-space matrices @align16(after the tables) = 0x3570 (125 × 64 B,
column-major, translation in the last 4 floats; verified = inverse of the ref pose, max error
7e-7), then u32 bone indices of the damage markers (D_ bones). PropertySetName @0x58 313F0ABA
(unresolved). Frame: +X forward, +Y left, Z up, ground z 0, origin near the cabin [N].

Bones (625MHC01; model-space translation) — the names the exe and Vehicle.act use:

| bones | role | evidence |
|---|---|---|
| M_Body, M_DoorL01/L02/R01/R02, M_Hood, M_Trunk, M_Steer | first 8 bones = tracks of Car_Drive_In/Out_Object (door / hood / trunk / steering animation) | [N port vehicles5] |
| M_AxleL01 (1.541 0.691 0.318), R01, L02 (-1.182 ...), R02; M_WheelL01... (children, L rotated 180° Z) | **wheel hardpoints**: CarPhysicsMover OnAttach 0x682A20 looks up these 8 names, 0x6752E0 passes their pose positions to the PhysicsWheeledVehicle ctor (added to the definition's hardpoint offsets) | [N RE] |
| C_SeatSync01 (0.207 -0.403 0.401) .. 04, C_SeatSyncTrunk | seat anchors: the character's Sync01 joint goes here (RHD: driver on the right, y < 0) | [N data, I attach rule] |
| C_FeetSync01 (-0.213 -1.228 0) .. 04, C_FeetSyncTrunk | enter/exit stand points outside the doors | [N data] |
| C_HandSyncL/R (children of M_Steer), C_PedalL/R01..04, C_RoofHijackHand, C_DoorR01_Handle | hand / pedal / hijack / handle anchors | [N data] |
| M_Win*, M_HLiteGlassL/R, M_BLiteL/R, M_BumpF/B, M_Roof, M_Var01, M_ParcelShelf, M_PlaceHolder01-04 | detachable / breakable parts | |
| E_* (E_HLiteL/R, E_BackLite*, E_BrakeLite*, E_Signal*, E_Reverse*, E_ExhL, E_Engine, E_GasTank, E_Radiator01-03, E_Tire*, E_Undercarriage*, E_Roof, E_IntLite, E_Cop*) | effect / light emitters | |
| D_111 .. D_431, D_Win*, D_WinLight_* | damage markers (deformation targets, glass break points) | [N rig tables] |

## 4. Collision (CollisionMeshBundle in the body file) [N]

Bundle layout = collision.rs (port): N bodies @0x58, packfile size @0x5C, body→root-child index
u16[N] @0x88, Havok 2013 packfile at align16(0x88 + 10N), then N mesh-data blobs (body uid @+0x18,
size @+0xDC, subpart records @rel(+0x98), float3 vertices @rel(+0xB8), u16 indices @rel(+0xB0)).

625MHC01: 14 bodies, all model-space, names `625MHC01_<X>_P` (uid = hash32_upper):

| body | shape | |
|---|---|---|
| Body_P | hkpListShape of 2 hkpConvexTransformShape → hkpConvexVerticesShape (r 0.05 / 0.039) | the dynamic chassis (looked up by `modelName` + "_Body_P", 0x475B30; car stays without physics if missing) |
| BodyBullet_P | hkpMoppBvTreeShape → hkpExtendedMeshShape (4 subparts sharing one vertex pool, 50 verts) | bullet hits (`_BodyBullet_P`, 0x475B30) |
| DoorL01/L02/R01/R02_P, Hood_P, Trunk_P | hkpConvexVerticesShape | part bodies |
| DoorX0nBullet_P, HoodBullet_P, TrunkBullet_P | MOPP → EMS | part bullet meshes |

Object layouts (64-bit, Havok 2013) [N bytes]: hkpConvexVerticesShape radius @0x20, aabbHalfExtents
@0x30, aabbCenter @0x40, rotatedVertices hkArray @0x50 (hkFourTransposedPoints, 48 B: x[4] y[4]
z[4]), numVertices @0x60, planeEquations hkArray @0x68 (float4, n·p + d = 0); hkpConvexTransformShape
child @0x30, hkQsTransform @0x40 (t, q @0x50, s @0x60; identity rotation/scale in all car bodies);
hkpListShape children @0x30 (ChildInfo 0x20, shape pointer +0), aabbHalfExtents @0x50, center @0x60;
hkpExtendedMeshShape aabbHalfExtents @0xC0, center @0xD0, triangle subparts @0xF0 (0x90 each,
transform @+0x60); hkpMoppCode codeInfo offset @0x10 (w = scale). The root-list → MOPP pointers are
**global** fixups (12-byte entries) in the data section.

## 5. Physics / handling [N RE, see the agent report in the toolkit notes]

* PhysicsVehicle ctor 0x44BF40 looks `physicsPropertySet*` (qSymbol) up in the DNA tree at
  0x2403D40 and binds `qReflectHandle<UFG::BaseVehiclePhysicsDef>` / `WheeledVehiclePhysicsDef` /
  `CarPhysicsDef`. The objects come from the qReflect inventory (chunk 616A903F) in
  `Data\Global\PhysicsProperties.perm.bin` (Global 8BBD231A), loaded by InitGameSystems at 0x421EBD
  through `StreamResourceLoader::LoadResourceFile` 0x22AEF0. **The Vehicles-*Properties
  PropertySets are not read.** An unknown name leaves the handle empty → null deref in 0x46BD40.
  So a new car must use a stock definition name until a mod qReflect inventory can be written
  (serialized format not decoded).
* Wheel positions come from the rig (sect. 3); everything else (mass, engine, gears, suspension,
  tyres, brakes, steering) from the definition. The physics body is created when a driver / AI
  mode is set (0x689390 / 0x682C30) and only if `<modelName>_Body_P` is registered.
* Stock values (props.txt, same names as the reflect fields) — 625MHC01: mass 1600, maxTorque 230,
  RPM 600/5500/7000, gears 6/4/2.8/1.9/1.5, final 4.5, RWD (rear ratio 0.5, front 0), governor 130,
  steering 40°, friction 1.65/1.55, wheel radius 0.36, springs 25/30. Cheer (only FWD 4-door
  sedan): mass 2000, 200 Nm, governor 100, front ratio 0.5, steering 30°.

## 6. Spawning and driving [N RE]

* `SpawnObject(qSymbol name, qPropertySet* set, const qMatrix44& xf, int prio, SceneLayer*, SceneObjectProperties*)`
  0x5B73A0 works for cars: `ObjectType = Vehicle` → SimObjectVehicle (0x57D3B0) with TSActor ...
  StreamedResource, VehicleEffects, VehicleLook, ActionTree, Health, CarPhysicsMover (0x688100);
  0x5B3000 clears the spawn area with the bounding box. The game's own script command
  `_spawn_object_at_xform` (0x4DDE80) does: `PreLoadCriticalResource(orm, set)` 0x43FDF0 once →
  `IsLoaded(orm, set)` 0x43F460 every frame → `SpawnObject(..., prio 0, 0, 0)` →
  `ReleaseCriticalResource(orm, set)` 0x441B20. ORM = `*(void**)(base + 0x24015E8)` (or 0x43F270).
  No per-car registration table exists (no vehicle list / garage table needed for a direct spawn).
* Entering / driving is data driven (Vehicle.act + rig bones C_SeatSync / C_FeetSync / M_Door*,
  VehicleOccupant); 0x682C30 switches to the Human definition when the player becomes the driver.

---------------------------------------------------------------------------------------------------

## 7. sdmod: `sdpack vehicle-model` (sdpack/src/vehicle.rs)

```
sdpack vehicle-model <car.glb> --name CITROEN15 --path "Data\Mods\Citroen\Citroen15" --out <src dir>
       [--donor 625MHC01] [--donor-path Data\Vehicles_New\625MHC01] [--donor-wheel Data\Vehicles_New\WheelStyle13]
       [--scale 0.929] [--game <dir>]
```

Input: a The Saboteur car glb from `SaboteurDecompMod` (`world/<car>.glb`: native mesh frame Y up,
+Z forward, +X = vehicle left; nodes carry `saboteurBoneHash`, resolved with the Saboteur
`pandemic_hash`; materials carry `nativeMaterial` {flags, textures, render_pass}).

Output (all new names; uids checked against every stock archive and resource, sect. 9):

| file | content |
|---|---|
| `<path>.perm.bin` | materials (from the donor's paint / misc / glass materials, texture params pointed at `<NAME>_P1_D` / `_P2_D` / `_D` / `_N` / `_S`; DoubleSided variants for glTF MASK/double-sided parts), BonePalette `<NAME>_MT00_BODY_A.BonePalette` (donor list), model `<NAME>_MT00_BODY_A` (VehicleUVNTC + VehicleGlassUV2NTC, one index buffer), E5150CC0 ×3, CollisionMeshBundle `<NAME>`, ParkourContainer ×4, RigResource `<NAME>` |
| `<path>Wheel.perm.bin` | material from the donor wheel material, model `<NAME>WHEEL_A` (UVNTC) |
| `<path>_ts001.perm/.temp` | `<NAME>_D` (atlas, DXT1 + 1-bit alpha), `_P1_D` (atlas, alpha 1 → primary paint), `_P2_D` (DXT5, alpha 0 → secondary paint), `_N` (DXN), `_S` (16×16 constant spec) |
| `<path>.temp.bin`, `<path>Wheel.temp.bin` | empty, as stock |

### 7.1 Alignment [choice, printed in build\vehicle-model.log]

* `game = s · (z, x, y) + (dx, 0, 0)` — a cyclic axis permutation (keeps handedness), uniform
  scale `s = 0.892` = SD stock wheel radius 0.33 m / Saboteur tyre radius 0.370 m (first build used
  0.929 = real wheelbase ratio; in game the car read too big next to the player and stock cars:
  SD builds its cars a little under real size, the Saboteur mesh is ~7 % over). Result: length
  4.58 m (= donor 625MHC01), width 1.66 m, height 1.55 m, wheelbase 2.965 m, track 1.34 m,
  tyre radius 0.330, wheel centre z 0.332; `dx` puts the axle midpoint on the donor's.
* Rig: donor rig copied (same 125 bones, parents, **rotations**), translations refitted:
  axles/wheels at each Saboteur wheel's geometry centre (the Saboteur front wheel bones sit on the
  tyre's inner face); doors pivoted at their leading edge (the Traction Avant front doors are
  rear-hinged, but SD's door animation swings front-hinged doors — documented deviation);
  hood at its rear edge, trunk at its top-front edge; bumper pivots at one end like the donor;
  window / light / exhaust / engine / radiator bones on the Saboteur parts and hardpoints;
  **steering wheel mirrored to the right** (the stock driver seat and enter animations are RHD)
  and M_Steer at its centre; `C_SeatSync01 = M_Steer − (donor M_Steer − donor C_SeatSync01)`
  (keeps the donor driver pose: seat (0.048 −0.323 0.535), cushion top measured at 0.65);
  rear seats from the Saboteur passenger hardpoints; feet syncs at the donor offsets from the
  seats, outside the body; all other bones on the body and the damage markers follow the
  axis-wise map below. Inverse bind matrices recomputed.
* Donor → Citroën axis-wise map (D_/E_ bones, collision, parkour, edge records):
  x' = 1.0412 x + 0.022, y' = 0.916 y, z' = 1.1536 z (donor body AABB → Citroën body AABB, ground
  and centre line fixed).

### 7.2 Mesh, skin, materials

* PropertySet: the stock archetype has BOTH `component_CharacterAnimation` (empty, inherits
  RigName 625MHC01 through the parents) and `component_BaseAnimation`; both must name the new rig,
  otherwise the car runs without a skeleton (wheel hardpoints all at the origin: PhysicsCar setup
  0x6752E0 reads them from the rig pose via 0x1BBF30 and skips when the rig is missing; no door /
  steering animation). [I: inferred from the in-game symptoms + disassembly]
* Steering wheel: mirrored to the right, then rotated about its centre so its column axis (local Y
  of the Saboteur `bone_steering`, (-0.90 0 0.44)) matches the donor wheel plane normal
  (-0.94 0 0.33, PCA of the donor's M_Steer vertices): the stock animation spins M_Steer about
  the donor axis.
* Cut-outs: hk_vehicle has no alpha test, so MASK triangles more than half cut out (15 samples)
  are dropped (38); partly cut-out triangles still show the texel colour of the holes.
* Every triangle's uv is shifted by whole tiles into [0,1] where it fits (Saboteur uvs run
  outside 0..1; same result under wrap, correct under clamp addressing, e.g. a wheel sampler).

* Parts by Saboteur node: `door_fl/fr/rl/rr_pristine` → M_DoorL01/R01/L02/R02 (their glass →
  M_WinL01/R01/L02/R02), `hood_l/r_pristine` → M_Hood (both halves; opens as one panel),
  `trunk_pristine` → M_Trunk, `bumper_r_pristine` → M_BumpB, the unnamed front bumper/grille node
  (ahead of the front axle, below 1.25 m) → M_BumpF, `windshield_front` → M_WinF,
  `window_rear` → M_WinB, `bone_steering` → M_Steer, fenders + chassis → M_Body, `*_damage`
  variants dropped, `wheel_fr_pristine` → the wheel model (all four wheels use it).
* Saboteur colour-pass materials only (no `nativeMaterial` = depth/shadow pass, skipped). Flag 0x40
  = primary paint → donor paint material + `_P1_D`; flag 0x80 = secondary paint → `_P2_D`; BLEND
  window glass → donor glass material (shared V_GLASS01_D, planar uv per pane in the atlas' intact
  half); other BLEND overlays (dirt, damage decals) dropped; the rest → donor misc material.
* Skin: blend index 0 = palette index of the part bone; damage-marker indices/weights copied from
  the nearest donor vertex of the same part after the axis-wise map (so dents follow the donor's D_
  markers).
* Normal map kept in D3D convention (both games are D3D9-era; green not flipped), uv not flipped.

### 7.3 Collision [choice]

Donor bundle copied and renamed (`CITROEN15_<X>_P`); the Havok shape tree stays byte-identical in
structure (verified: same class per body as the donor). Geometry:
* convex bodies (Body_P list of transform+convex shapes, door/hood/trunk hulls): the axis-wise map
  (vertices as transposed points, plane equations n' ∝ S⁻¹n with d recomputed, AABBs, transform-shape
  translations by the linear part);
* MOPP mesh bodies (BodyBullet_P, DoorX0nBullet_P, HoodBullet_P, TrunkBullet_P): a **uniform** map
  (s = mean of the length and height factors = 1.0974, donor body centre on the Citroën's in x,
  ground fixed) applied to the blob vertices and the EMS AABB, with the hkpMoppCode codeInfo
  rescaled (offset' = s·offset + b, scale' = scale / s). The quantized vertex coordinates are then
  identical to the donor's (checked: same min/max per body), so the MOPP code stays valid.
* every root hkpListShape AABB encloses both maps.

**Why not drop the MOPP:** an earlier build pointed the root list at the hkpExtendedMeshShape
directly; the exe crashed while streaming the body file (C0000005 read 0xF0 at GOG 0x97D50). The
CollisionMeshData ctor (GOG 0x97CA0, called from 0x97AF0 / 0x9FDA0 under the DataStreamer fixup
0x22AFF0) does, for every mesh blob: `ems = [[blob+0xC0] + 0x58]` (the body shape must be an
hkpMoppBvTreeShape, +0x58 = its child) and then writes vertex / index bases into
`[ems+0xF0]` subparts +0x28 / +0x38 [N disassembly]. With the EMS itself as the body shape,
[EMS+0x58] is 0 → null + 0xF0. A generated convex hull was not attempted: writing new Havok
objects / MOPP code is not supported by the toolkit yet.

### 7.4 Physics / handling

Stock definitions only (sect. 5): `Vehicles-625MHC01Properties` / `Vehicles-AI_625MHCProperties`
(the donor's; RWD 1600 kg 230 Nm, governor 130 km/h). Saboteur VH_CV_CR_Citroen15_01 for
reference (runtime.json): VirSmallCarChassis mass 900, MaxSpeed 80 (= 129 km/h if mph, the real
15-Six top speed), 5 gears 3.5/2.25/1.3/1.05/0.95, reverse 2.5, shift 4000/1700, RPM 1250/2500/4100,
wheel radius 0.381, suspension 0.35 m, strength 60, damping 3, rear wheels powered (the real car is
front-wheel drive). What maps where it can: wheel positions (rig), bounding box, low-LOD traffic
speeds (40 / 8 / -45 in the XML). If a mod CarPhysicsDef becomes possible, the values to use are
listed at the end of `mods/citroen/mod.ini` (mass ~1250, maxTorque 185, RPM
1250/2500/4100, governor 120, front torque ratio 1.0 / rear 0, steering 35°).

### 7.5 In-game findings (rounds 1-4) [N in game unless noted]

* TrueCrowd body entry must follow the donor's part layout: LOD0/LOD1 = `<NAME>_MT01_BODY_A`
  (unskinned, morph type 2 = damage morph target) + `<NAME>_MT00_BODY_A` (skinned, morph type 1 =
  base), LOD2 = MT00 (morph 0). The MT01 model mirrors MT00's mesh table (same materials, index
  ranges, decls) with one 8-byte MorphTarget buffer per vertex group (bytes copied from the
  nearest donor vertex; donor MT01 AABB), an index-buffer handle to a non-existent buffer (as the
  donor) and its own BonePalette copy. With morph type 0 the skin path is not used [I]: doors and
  steering did not animate and breaking a window crashed in `SkinVehicleGlassBufferTask` (null
  output buffer, GOG 0x1F544 inside the 4-influence SIMD skinning loop 0x1EDDD.., rsi = 16727 =
  the then vertex-group size).
* The vehicle skinning uses all 4 blend indices (bytes × 64 = palette matrix offset) [N
  disassembly 0x1F0F4..]: the D_ damage markers are real skin influences.
* Vertex groups are kept <= 5730 vertices (largest stock VehicleUVNTC group, scanned over all
  150 vehicle files; donor 4901): body (M_Body) / moving parts / glass get separate buffer sets
  (`.0`, `.1` suffixes), identical vertices are welded (pos 0.1 mm, uv 1/2048, normal bucket,
  palette bone) and tangents recomputed per group. The per-triangle uv tile shift is disabled
  (it duplicated vertices).
* `component_CharacterAnimation` must name the new rig (sect. 7.2).

### 7.6 Left-hand drive (LHD): complete recipe

SD has only right-hand-drive cars. Vehicle.act selects everything by seat ROLE, never by side:

| role | character clips | anchors (rig) | door (object clip track = bone index) | door physics body |
|---|---|---|---|---|
| Driver | Car_Drive_* | C_SeatSync01, C_FeetSync01, C_HandSyncL/R, C_PedalL/R01 | Car_Drive_In/Out_Object track 3 = M_DoorR01 | `<M>_DoorR01_P` (+Bullet) |
| Front passenger | Car_Passenger_* | C_SeatSync02, C_FeetSync02 | Car_Passenger_In/Out_Object track 1 = M_DoorL01 | `<M>_DoorL01_P` |
| Rear passengers | Car_Passenger2/3_* | C_SeatSync03/04, C_FeetSync03/04 | M_DoorL02 / M_DoorR02 | `<M>_DoorL02_P` / `R02_P` |

The doors are physics-driven after the first frames (`VehicleDoorPhysicsTrack`, `UsePoweredHinge`
in the DoorControllers banks) on the door collision bodies, and the game tests
`component_VehicleProperties.door_phantom_info` (free volume per door, by bone name) before
opening a door; a blocked driver door makes the driver use the passenger door
(`DriverViaPassenger`). So an LHD car must swap ALL of: anchors, door bones, door collision bodies,
door phantoms, and play mirrored character clips.

**1. Data (`sdpack vehicle-model ... --lhd`)**
* Steering wheel and M_Steer on the left (unmirrored source geometry).
* `C_SeatSync01` = M_Steer − (donor M_Steer − donor C_SeatSync01) with the offset's y negated;
  `C_SeatSync02` its mirror. `C_FeetSync01` on the left with C_FeetSync02's facing and vice versa.
  `C_HandSyncL/R` local translation y → −y and rotation (x,y,z,w) → (−x,y,−z,w); driver pedals
  mirrored. Rear seats / feet unchanged.
* Door roles: the LEFT front door geometry is skinned to M_DoorR01, the right front door to
  M_DoorL01 (door windows follow: M_WinR01 / M_WinL01 are children of those bones).
* Hinges: the role swap reuses the stock door swing (track 3 rotates +θ about Z, track 1 −θ).
  That opens a door on the other side OUTWARD only if the door is hinged at its REAR edge — true
  for the Traction Avant's front doors, which are pivoted there. A front-hinged LHD door instead
  needs mirrored object clips (step 2b).
* Collision: the donor's front-door bodies are renamed crosswise (`DoorL01*_P` → `<M>_DoorR01*_P`,
  `DoorR01*_P` → `<M>_DoorL01*_P`), and the same for the ParkourContainer / E5150CC0 door
  records, so each physics door body sits on the side of the bone that drives it. (First LHD
  test without this: the right door swung on entry, the driver got out on the right.)

**2. Clips**
* a) Character clips: `<clip>_LHD` for the 155 Car_* clips of Vehicle.act (`mods/citroen/lhd_clips.txt`),
  mirrored across the sync bone's local XZ plane (translations y → −y, rotations
  (x,y,z,w) → (−x,y,−z,w), Bip01 L*↔R* swapped): `sdpack anim-mirror` (animation agent), written to
  `Data\Mods\<Mod>\<Mod>_LHD_Anims.bin`. Car-independent: other LHD cars can reuse the file.
  The swap list holds only driver and front-passenger clips (141; `Car_Pass2/3_*`,
  `Car_Passenger2/3_*` removed: rear doors keep their sides). Loader test (vehlhd.cc
  `VehLhdIsFrontOccupant`): the actor's targeting slot eTARGET_TYPE_VEHICLE (28) or its
  CharacterOccupantComponent vehicle (@+0x78) is a registered LHD vehicle; occupant target type
  6..8 (rear) excluded. Note: flags 0xC000 at SimObject+0x4C mark characters / vehicles — the
  first build rejected those and never matched a character. Diagnostics: one `vehlhd: actor ...`
  log line per actor and outcome.
* b) Only for front-hinged LHD doors: mirrored object clips with tracks 1↔3 swapped:
  `sdpack anim-mirror --object Car_Drive_In_Object,Car_Drive_Out_Object,Car_Passenger_In_Object,Car_Passenger_Out_Object --swap 1:3`,
  played through a `when=lhd_vehicle_object` clipswap rule.

**2c. Door swing (rear-hinged LHD front doors) [N in game round 4]:** with the role swap, the
stock swing of a door track applied to a rear-hinged door on the other side turns it INWARD, so
each front-door track is reflected IN PLACE (angle negated, no track exchange): driver-door clips
`sdpack anim-mirror --object <15 Car_Drive_*_Object clips> --swap 3:3 --suffix _LHD --file ..._DoorDrv.bin`,
passenger-door clips `--object <16 Car_Pass*/Car_Drive_Pass*_Object clips> --swap 1:1 --file ..._DoorPas.bin`
(lists: `mods/citroen/lhd_doors_drv.txt`, `lhd_doors_pas.txt`; build.cmd runs both), played by two
`when=lhd_vehicle_object` clipswap rules. (`--swap 1:3` = exchange + reflect would reproduce the
stock swing for symmetric clips and does not help here.)

**2d. Entry side [N disassembly]:** which route the player takes (driver door vs DriverViaPassenger,
break-in variants) comes from per-player flags (*0x23D8F40 +0x1BA driver side / +0x1BB passenger
side, read by VehicleTargetedForInteractionOnFoot{Driver,Passenger}SideCondition 0x3E99E0 /
0x3E9A20) written only at GOG 0x3EBC58..0x3EBD60: passenger side iff
dot(player.pos − vehicle.pos, vehicle +Y axis) > 0 — RHD hard-coded. `vehlhd.cc` redirects the 21
bytes at 0x3EBCA9 to a stub that negates the dot for the TransformNodes of registered LHD
vehicles (8 slots), so the left side is the driver side. Generic: works for any registered LHD
vehicle (Sturmwagen, Kübelwagen) with no data.

**3. PropertySet** (`citroen15.xml`): `component_VehicleProperties` with door_phantom_info per
door: M_DoorR01 extend_left = true, M_DoorL01 = false (rear doors as stock), extend_forward = true
for rear-hinged doors [I flag meaning], extentX scaled to the door length.

**4. mod.ini**
```
[vehicle.<id>]
propertyset=object-physical-vehicle-SDMOD_<Name>
lhd=1                                   ; loader vehlhd.cc registers the spawned car
[clipswap.<id>_lhd]
when=lhd_vehicle                        ; driver + front passenger of a registered LHD car
animfile=Data\Mods\<Mod>\<Mod>_LHD_Anims.bin
animfile_type=11
suffix=_LHD
list=lhd_clips.txt
[clipswap.<id>_lhd_doors_drv]           ; door object clips (2c / 2b), one rule per anim file
when=lhd_vehicle_object
animfile=Data\Mods\<Mod>\<Mod>_LHD_DoorDrv.bin
suffix=_LHD
list=lhd_doors_drv.txt                  ; + a _pas rule with lhd_doors_pas.txt
```

**Checklist in game:** driver walks to the left door, the left front door swings out about its
rear hinge, he sits behind the left-hand wheel, hands on the wheel, exits to the left; front
passenger mirror image on the right; rear passengers unchanged.

## 8. Validation (`VEHICLE_MODEL_VERIFY PASSED`)

Every produced file read back with sd-data: chunk alignment, Model parse, palette handle resolves
and equals the donor list, every mesh decodes (`model::extract`), buffer strides match the decls,
every material's parameter table equals a donor material's, rig bones/parents/rotations equal the
donor's and the inverse bind table equals the new pose, collision bundle parses with the port's
reader and contains `_Body_P` / `_BodyBullet_P` / door bodies, chunk-type counts equal the donor's,
wheel model decodes, all five textures present with pixels inside the temp file. Additive check:
archive entry uids, resource uids per chunk type, texture-file uid and collision body uids against
the stock install (cached stock resource scan) — 53 uids, no clash.

## 9. Open (in-game only)

TrueCrowd clone with our model parts; rig found by RigName from the mod body file (stock does the
same from its body file [N pattern]); the stretched collision in physics/bullet use; front-hinged door swing on the
Citroën doors; driver pose / hands vs the moved steering wheel; paint tint (alpha semantics of
hk_vehicle) and MASK alpha test; glass uv; damage deformation weights; headlight glass is not
emissive (no light-glass material); wheel orientation of left wheels; handling with the 625MHC01
definition on a 3.09 m wheelbase.
