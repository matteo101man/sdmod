# Characters: how a stock armed thug is built, and how sdmod adds one (Sleeping Dogs DE, PC64)

GOG CL492282 RVAs unless marked Steam. **[N]** = proven from file bytes or exe disassembly,
**[I]** = inferred / not confirmed in game. Formats shared with props (qChunk, qResourceData,
Buffer, Material, Texture, TextureSet perm/temp, uid rules) are in `WEAPON_MODEL.md`; the
TrueCrowd database and the loader's additive clones are in `TRUECROWD.md`. Dumps of the stock
reference files: `specs/dumps/character/` (`Dbs_QuickA_Body.txt`, `Dbs_QuickA_Head.txt`,
`rig_PrimaryBasicMale.txt`). Faces: section 8, lip sync: section 9. Compiler: `sdpack character-model` (`sdpack/src/character.rs`).
Worked example: `mods/soldier/`.

---------------------------------------------------------------------------------------------------

## 1. The donor: `object-physical-character-Thug_Dbs_quickA01_NIS` [N data]

A Dogs Brothers "quick striker" thug whose stats parent carries an SMG
(`DefaultRangedWeapon = smg_45cal_taclight`, from `object-physical-character-stats-dogboys_quick`).
Chain (decompiled XML in `upstream/Files/GlobalProperties/`):

```
Thug_Dbs_quickA01_NIS            look only: component_StreamedResource (TrueCrowd TwoPartPed),
                                  Description "ThugFactions"
 └ Thug_Dbs_quick                component_AIActionTree.AIBehaviour = Thug_Behaviour.act,
   │                              component_HitReaction (Data/Global/Act/HitTree.act),
   │                              component_BaseAnimation: RigName PrimaryBasicMale,
   │                              ChanWeightSets.wst, PoseDriverSet PED, RequiredAnimBanks
   │                              Thug, THUG_STRIKES, Thug_LowHealth, Thug_QuickStriker(_Strikes),
   │                              VoiceTagList Thug/Cantonese, BaseAttackParameters, classlist Triad
   ├ drivers-nothing             VehicleDriverTypeList
   ├ animbanks-ThugQuickStriker  CharacterAnimation banks
   ├ stats-dogboys_quick         FactionClass TRIAD_DOGBOYS, maxHealth, BlockChance, CounterAttack,
   │                              RangedCombatStrategy Aggressive, DefaultMeleeWeapon knife,
   │                              DefaultRangedWeapon smg_45cal_taclight, AttackableByAI
   ├ stats-dogboys_ranged        (-> stats-base_ranged) volley / cover / accuracy timings
   └ object-physical-character   components: TransformNode, ActionTree, AIAwareness,
                                  ActiveAIEntity, TargetingSystemPedNPCCombatant, AIActionTree,
                                  FacialActionTree, HitReaction, TSActor, CharacterAnimation,
                                  FXSimComponent, CompositeDrawable, CharacterEffects,
                                  CharacterPhysics, WorldContext, Health, CharacterProperties
                                  (FactionClass INNOCENT default), StreamedResource, DropShadow,
                                  Interactable, MissionFailCondition ...
```

* **Behaviour** = everything above except `component_StreamedResource`. A new character keeps it
  by `<Parent>`ing the donor and overriding only the look.
* **`DefaultRangedWeapon` is not read by the exe** [N, RE report: neither the string nor its
  hash32 C8A86C64 occurs in `sdhdship.exe`]. The Encounter spawner arms units from its own
  `weapon` property (a full PropertySet name) or, without one, hands `DefaultFirearm` /
  `DefaultMelee` to Skookum scripts (`equip_firearm`). To give a spawned NPC a specific weapon the
  loader spawns the weapon set and calls `InventoryComponent::Equip` (section 6).
* **Ragdoll / collision**: not in the character files. Physics comes from
  `component_CharacterPhysics` (capsules: WalkCollisionRadius 0.32 ...) and the rig-keyed ragdoll
  data of PrimaryBasicMale [I: ragdoll asset per rig]; a new look on the stock rig inherits both.

## 2. The look: TrueCrowd TwoPartPed [N]

```xml
<Property name="component_StreamedResource" type="PropSet">
  <PropertySet name="component_StreamedResource" schema="default-component-StreamedResource">
    ResourceTags (Male, Dbs, Quick)  ResourceList (empty)
    ComponentList: PropSet "Head" {Model = Data\Characters_New\Dbs_QuickA_Head,
                                   TextureSet = Data\Characters_New\Dbs_QuickA_Head_TS00}
                   PropSet "Body" {ColorTintIndex 0, Model = ..\Dbs_QuickA_Body,
                                   TextureSet = ..\Dbs_QuickA_Body_TS00}
    EntityType SymbolUC TwoPartPed (25C77A1C)  TrueCrowdSelectionType 3  BMIMin -1 BMIMax -0.9
```

* Entity 20 of TrueCrowd.bin, uid 25C77A1C = TwoPartPed: component `Head` (A8245162) -> slot 1
  (Head), component `Body` (0A416151) -> slot 4 (Body), both required. The ComponentList element
  **names** are the entity component names; Model / TextureSet are the entries' `mPathSymbol`s.
  Other entities: one-part (`UniqueCharacter` slot 5, entity A196621B), multi-part peds (Torso,
  Pants, Shoes, Hat, Glasses ... slots 2-11).
* Donor entries: `Dbs_QuickA_Head` (Head #95, tags Male|Dbs|Quick, 1 LOD with parts
  `Object001` (unskinned!) + `Dbs_QuickA_Skin_Head` (skinned), 1 texture set, overrides
  texDiffuse DEFAULTDIFFUSE01 / texSpecular DEFAULTSPEC01) and `Dbs_QuickA_Body` (Body #30,
  1 LOD, part `Dbs_QuickA_Skin_Body` skinned, 2 texture sets with 4 colour tints each, overrides
  DEFAULTDIFFUSE00 / DEFAULTSPEC00).
* Head/body texture sets select per-instance diffuse/spec through the placeholder overrides
  (TRUECROWD.md sect. 1); the normal map is referenced directly by the material.
* LODs: these thugs ship **one** LOD per part (`nLOD 1`), no hi-res resource.

## 3. Skinned model file (`Data\Characters_New\Dbs_QuickA_Body.perm.bin`, Characters 304A397F) [N]

Chunk order: `Material x3, BonePalette, IndexBuffer, VB stream 0, VB stream 1, VB stream 2,
Model` (the head file holds two models, each with its own buffers). Temp file: 0-byte entry.

* **Model** `DBS_QUICKA_SKIN_BODY` (uid = hash32_upper): layout identical to the weapon Model
  (WEAPON_MODEL.md sect. 4) with `mBonePaletteHandle` (+0x98, uid @+0xB0) = the palette uid,
  MaterialTable / MorphTargets / Locators 0, 3 meshes sharing one index buffer and one set of
  vertex buffers (IndexStart partitions), AABB in model space (feet z ~0, top of neck 1.587).
* **Vertex decl `VertexDecl.Skinned` 276B9567** (engine built-in), 3 streams:

  | stream | stride | content |
  |---|---|---|
  | 0 | 24 | FLOAT4 position (w = 0.0 on disk), BYTE4N normal (w 0xFF), BYTE4N tangent (w = handedness 0xFF/0x00) |
  | 1 | 8  | UBYTE4 blend indices (into the palette), UBYTE4N weights (sum 255, unused = 0 / index 0) |
  | 2 | 4  | HALF2 uv0 (D3D, v down) |

  Buffer names `<Model>.VertexBuffer.VertexDecl.Skinned.<s>.0`, `<Model>.IndexBuffer` (u16).
  Positions are in **model space of the rig bind pose** (game frame: Z up, faces -Y, left +X).
* **BonePalette** (chunk 982456DB, type uid 50A819E3, name `<Model>.BonePalette`, uid hash32):

  ```
  +0x58 u32 NumPalettes = 1        +0x5C u32 NumBones n (body 57, head 22)
  +0x60 qOffset64 -> names (char[64] x n, starts at 0x120)
  +0x68 qOffset64 -> uids  (u32 hash32_upper(name) x n)
  +0x70 qOffset64 -> uids2 (same values)          +0x78 8 zero bytes
  +0x80 u8[160] remap: identity 0..k-1 then 0xFF (body k = n; head k = 21 for n = 22)
  ```
  Stock payload is not padded to 16 (next chunk gets data_offset 8); sdpack pads, harmless.
  Palette bones are looked up **by name** in the character rig; the body palette uses only Bip01
  bones (incl. `LUpArmTwist`/`RUpArmTwist`, `L/R ForeTwist`), the head adds `face_ingame_*`.
* **Materials** (HK_CHARACTER 3C1D8CA0): body #0 `|0|` 10 params: iShader, iAlphaState -1,
  sbCharacterLook (`StateBlock.Default_CharacterLook` 23C7102E, Global), texDiffuse
  (placeholder DEFAULTDIFFUSE00), texSpecular (DEFAULTSPEC00), texBump (direct `_N`), texBump2
  (detail normal, `DM_SKIN_N` / `DM_DENIM02_N`, Characters 56DCACD7), texAmbientDiffuseMask
  DEFAULTWHITE, texDamage BLOODSPLATTER (Global), iRasterState -1. Head material: 9 params (no
  texBump2). Metal parts add texSpecular2 / texSphericalMap.
* **Textures** (TS file, e.g. Characters 5998E3BF): `_D` DXT5 1024 (alpha ~255 on 75 % of
  blocks, ~110 elsewhere: a mask, meaning [I]), `_S` DXT1, `_N` DXN (BC5), full mips to 4x4.

## 4. Rig `PrimaryBasicMale` (`Data\Characters_New\CharacterRigs.bin`, Characters 3592CD1B) [N]

RigResource like the prop rigs (WEAPON_MODEL.md sect. 8): 125 bones, Havok image 0x3280,
ModelMap / CollisionMap empty, then **16-aligned** `mInverseModelSpace[125]` (row-major,
translation row 3; at 0x3970, not 0x396C: the bone tables end 4 bytes short of 16). The stored
inverse bind equals the inverse of the Havok reference pose for every bone (checked by sdpack).

Bind pose: A-pose, Z up, faces -Y, left +X, root `Bip01` at z 1.0. Bones used by skins:
`Bip01 Pelvis`, `Spine`, `Spine1`, `Spine2`, `Spine3`, `Neck`, `Head`, `L/R Clavicle`,
`UpperArm`, `Forearm`, `Hand`, `Finger0/01/02` (thumb), `Finger1x` (index), `Finger2x`,
`Finger3x`, `Finger4x` (pinky), `LUpArmTwist` (parent Clavicle, at the shoulder), `L ForeTwist`
(parent UpperArm, at the elbow), `Thigh`, `Calf`, `Foot`, `Toe0`; head: 15 `face_ingame_*` bones.
Helpers: `Bip01 L/R Prop` (weapon attach, `AttachBone`), Jiggle_*, Direction/Balance/Sync.
`Ace_Body`-style peds use `BasicMale` with the same Bip01 names.

Measured on the donor body skin (sdpack `stock_shares`): the twist bones carry most of the upper
arm (share of UpArmTwist in UpperArm+UpArmTwist: 1.0 at the shoulder -> 0.24 at the elbow) and of
the wrist end of the forearm (ForeTwist 0.0 at the elbow -> ~1.0 at the wrist); Spine3 takes the
upper chest (0.14 at Spine2 -> 1.0 at the neck).

## 5. Adding a character (what `sdpack character-model` + `mods/soldier` do)

1. **Parts**: one skinned model per TwoPartPed component, `<NAME>_SKIN_HEAD` / `_SKIN_BODY`,
   files `Data\Mods\<Id>\<Stem>Head(.perm/.temp)` + `<Stem>Head_TS00` (paths < 48 chars).
2. **Skin onto Bip01**: Saboteur bones map one-to-one by role (table `MAP` in character.rs:
   root -> Pelvis, spine1/bone1/chest -> Spine/Spine1/Spine2, neck, head, shoulder -> Clavicle,
   bicep -> UpperArm, forearm, hand, thumb1-3 -> Finger0/01/02, index -> Finger1x, middle ->
   Finger2x, ring -> Finger3x, pinky -> Finger4x, thigh, shin -> Calf, footbone1 -> Foot,
   footbone2 -> Toe0). Each vertex is re-posed from the source bind onto the Bip01 bind pose:
   per source bone, origin -> mapped Bip01 origin, bone direction (origin -> child joint) turned
   onto the Bip01 direction (minimal rotation), the along-bone part stretched to the Bip01 length;
   leaves keep their parent's rotation; the pelvis moves hip-centre to hip-centre; the height
   below the ankle is scaled by the ankle-height ratio (soles on the ground); blended with the
   source weights (= posing the source mesh into the SD bind pose). Weights are renamed to Bip01;
   Spine3 / twist shares are taken from the donor body at the same point along the bone; top 4
   influences, quantised to 255. Rigid source meshes (helmet) get 100 % on their nearest mapped
   ancestor bone. The head joint is the exception: it is placed by the face landmarks, and the
   head part gets the SD facial-rig weights (section 8).
3. **Materials**: byte copies of the donor's materials (skin parts: head material; cloth: body
   material #1 with the denim detail normal), renamed, with texDiffuse / texSpecular / texBump
   pointing **directly** at the part's own textures (no placeholders, so no TextureSet overrides).
4. **TrueCrowd**: `[truecrowd]` clones of untagged, untinted, single-part, single-LOD stock
   entries in the same slots (`Zodiac_StrikerA_Head` for Head, `Ace_Body` for Body), parts with
   explicit flags `NAME:1:0`. A tagged donor would let random/ambient peds pick the mod parts; a
   two-part head donor would give the first part the donor's `unskinned` flag.
5. **PropertySet**: `<Parent>` the donor thug, override only `component_StreamedResource`
   (ComponentList Head/Body -> mod paths, EntityType `TWOPARTPED` in upper case, empty tags).
6. **Checks**: archive-entry / resource / texture-file uids vs every stock archive and within the
   run; read-back with sd-data (Model, Buffer, BonePalette, skin streams, materials, textures),
   chunk order identical to the donor, palette bones present in the rig, weight sums, blend
   indices < palette size, dominant-bone vertex centroids within 0.35 m of their bone, every
   texDiffuse/Specular/Bump in the part's own set -> `CHARACTER_MODEL_VERIFY PASSED`; preview OBJ
   + joints (`build/character_preview.obj`, `rig_joints.tsv`).

## 6. Spawning one for a test (loader `npcspawn.cc`) [N calls from the exe, I in-game result]

`SpawnObject(name, characterSet, xform, prio, layer, owner)` (0x5B73A0) **does** produce an AI
ped: 0x5B29F0 -> 0x5B2AC0 registers it with `PedSpawnManager::RegisterPed` 0x414DB0, and all AI
components come from the set. What the game adds around it (Skookum `_spawn_object_at_xform`
0x4DDE80, Encounter unit spawn 0x3F63F0):

| step | function (GOG) | args |
|---|---|---|
| request the TrueCrowd parts | `ObjectResourceManager::PreLoadCriticalResource` 0x43FDF0 | (`*0x24015E8`, set) |
| wait (per frame) | `ObjectResourceManager::IsLoaded` 0x43F460 | (mgr, set) -> bool |
| spawn | `SpawnObject` 0x5B73A0 | (&name, set, xform, **prio 0** (Mission), 0, 0) |
| release the request | `ReleaseCriticalResource` 0x441B20 | (mgr, set) |
| keep alive | `AquireOwnership` 0x407E90; `SetSuspendOption` 0x416D20 (NoSuspend 1); `ChangeStatus` 0x4084F0 (Active 1) | (so,false,true,-1); (`*0x23DC610`, so, 1); (psm, 1, so, file, line) |
| faction (optional) | `FactionInterface::SetFaction` 0x3861C0 (instance thunk 0x359350) | (fi, so, &qSymbol) |
| weapon | `SpawnObject` 0x5B7460 (no xform), `RigidBody::SetMotionType` 0xB15A0 (0x100), `InventoryComponent::Equip` 0x5271F0 | (&name, wset, 0,0,0,0); (rb, 0x100); (inv comp, weapon) |

**Engaging on sight.** In-game finding: the hostility flag plus a hostile faction gives an NPC
that cowers when aimed at and fights only when shot, like an ambient gang member. Encounters
make units engage with an AI objective (encounter property `AIObjective =
eAI_OBJECTIVE_ATTACK_TARGET`, enum 1; names at 0x206C240) [N]:

| step | function (GOG) | args |
|---|---|---|
| ranges (HandleOnFootSpawnPost 0x3F6E4E) | write | `ai+0x1030 = ai+0x1034 = 1000.0f` [I meaning] |
| objective | `AIEntityComponent::SetObjective` 0x3851A0 | (ai, 1, debug string); stored at ai+0x1044 |
| (encounter only) | 0x384FD0 | (ai, [encounter+0xC88]): links a handle at ai+0x3C8 into the list at arg+0x78; the arg is **not** a SimObject (SimObject+0x78 = m_UnboundComponentHandles). Passing the player crashed the AI ActionTree (GOG 0x23C842) in game: do not call |
| targeting (HandleHeatLevelChange 0x3F635D, Skookum set_objective_and_actor 0x509023) | `TargetingSystemBase::SetTarget` 0x54EF80 | (ts, eTARGET_TYPE_AI_OBJECTIVE 0x1D, target) |

`ai` = component of type `*0x206C02C`, `ts` = component of type `*0x2087160`. npcspawn applies
this per NPC (mod.ini `[npc.<name>] objective=attack`, the soldier's default).

Hostility flag: `AIEntityComponent+0x3A1` is 1 after `ActiveAIEntityComponent::Reset` 0x382710.
Faction standings `fi[a*39+b]` (0 allied, 1 indifferent, 2 hostile, 3 scared; PLAYER = 2); the
live faction enum is `CharacterProperties component (*0x2086FC8)+0xC8`. Defaults (initialiser
0x3693B0, emulated from its stores; saves can change them): hostile to PLAYER: TRIAD_GENERIC,
TRIAD_18K, TRIAD_DOGBOYS, TRIAD_LEE, AMBIENT_AGGRESSIVE, NETWORK_TEAM_1..8,
HOSTILE_SPECIAL_1/2; allied: TRIAD_WINSTON, ALLIED_SPECIAL_1/2; everything else indifferent
(LAW too). Options `faction=` (per NPC, SetFaction), `attack_player=1` (FOCUS via 0x385F50),
`force_hostile=1` (global table write, avoid).

## 7. Open points (in-game only)

* Whether the cloned TrueCrowd parts stream and render (GetFullPath redirect for type-0
  Character entries, IsLoaded becoming true), and the skinned deformation quality in motion.
* Twist-bone behaviour (driven procedurally or by clips) with the donor-measured shares.
* Face (section 8): whether the transferred face weights animate cleanly (jaw / lips during
  barks, blinks, brow and eye motion, no tearing at the lip slit or lids), and how the head
  sitting 5.7 cm higher on a longer neck looks with the tunic collar.
* Default faction standing; whether an indifferent TRIAD_DOGBOYS thug engages without
  `force_hostile` / `attack_player`.
* `_D` alpha mask meaning (sdpack writes opaque DXT1); detail-normal file 56DCACD7 residency.

## 8. Faces: what animates a stock SD head, and how sdmod rigs a foreign head

### 8.1 Stock heads are bone-driven [N data]

* **Rig**: PrimaryBasicMale (and BasicMale) carries 15 facial bones, all children of `Bip01 Head`
  except the lower lips, which hang under the jaw (bind positions in game model space, metres):

  | bone | parent | bind (x, y, z) |
  |---|---|---|
  | `face_ingame_jaw` | Bip01 Head | (0, -0.016, 1.693), the hinge |
  | `face_ingame_l/r_lower_lip` | **jaw** | (+-0.012, -0.098, 1.650) |
  | `face_ingame_l/r_upper_lip` | Head | (+-0.012, -0.101, 1.662) |
  | `face_ingame_l/r_lip` (corners) | Head | (+-0.025, -0.087, 1.656) |
  | `face_ingame_l/r_upper_eyelid` | Head | (+-0.030, -0.090, 1.732) |
  | `face_ingame_l/r_inner_eyebrow` | Head | (+-0.014, -0.099, 1.737) |
  | `face_ingame_l/r_outer_eyebrow` | Head | (+-0.042, -0.093, 1.745) |
  | `face_ingame_l/r_eye` | Head | (+-0.029, -0.075, 1.729), eyeball centre |

  (`l` = +X = character left.) No lower-eyelid, cheek or tongue bones.
* **Head model**: every stock head palette lists all 15 bones next to Head / Neck / Spine2-3 /
  Clavicles (Dbs_QuickA_Skin_Head 22 bones, Zodiac_StrikerA_Head 21). The eyeballs are vertices
  of the same model weighted 100 % to `face_ingame_l/r_eye` (25 vertices per eye in
  Dbs_QuickA_Head); teeth / lower face go to the jaw, the lip ring to the six lip bones, the lid
  skin to the eyelid bones. Not every head uses every bone: **Dbs_QuickA_Head's brow bones carry
  no weight** (sum 0.0); Dbs_QuickB_Head and Zodiac_StrikerA_Head use all 15.
* **No facial morph targets**: the named-character heads have `MorphTargets` handle 0 and one
  TrueCrowd part `isSkinned 1, morphType 0` (33 head entries like Zodiac_StrikerA_Head,
  PCPoliceA_Head; Dbs_QuickA_Head has an extra unskinned 40-triangle `Object001`). The 132
  ambient crowd heads (`AM_H_*`, `AF_H_*`) use morph parts per LOD (`*_MT00` skinned morph 1 =
  base, `*_MT01` morph 2, `*_MT02` morph 3: targets without index buffers); those are body-shape
  morphs selected by the ped's BMI (`BMIMin/BMIMax` of the archetype) [I: BMI meaning], not
  facial animation. A foreign head therefore needs only skin weights on the face bones; part
  flags stay `NAME:1:0`.

### 8.2 What drives the face bones [N exe + data, I where marked]

* **Expressions / idle / reactions**: every character inherits `component_FacialActionTree` from
  `object-physical-character` (`FacialActFileName = Data\Global\Act\Facial\GlobalFace.act`; the
  soldier gets it through the donor chain). Its tracks (`FacialRequestTrack/Task` with
  `FacialRequestEnum` POI / combat reactions, `SetFacialEmotionTrack/Task`,
  `FacialEmotionCondition`) play the stock additive `FAC_*` clips of the Facial group (Animation
  file 4E2A809C, bank `Facial.abk`, 43 clips: `FAC_Idle_Cyc01`, `FAC_ANGRY1-3`, `FAC_HAPPY1-3`,
  `FAC_Reac_Hit_*`, `FAC_Taunt_01/02`, `FAC_Yell_Long_01`, `FAC_PedTalking_01-05` ...). These clips
  are 78-track additive deltas on the rig order (root delta 0; face bones 63-77). [I] Idle blinks
  and brow motion come from these clips (FAC_Idle_Cyc01 moves the lids 6.7 mm and the brows up to
  23 mm).
* **Lip sync** is a per-line additive facial clip, **not** phonemes at run time (section 9.1).
  The `Phoneme_A / AA / Ee / Eh / Fr / Mm / OW / Rr` member names are reflection entries with no
  run-time path found from speech. `face_ingame_jaw` is named in the exe only by the wardrobe
  camera (0x609300, a focus bone), not by a procedural jaw.

### 8.3 Rigging a foreign head (`sdpack character-model`, default; `--no-face` disables) [N build, I in game]

The Saboteur ped heads are skinned to 5 joints only (chest, neck, head, shoulders). Their glb node
tree has FaceFX-style face joints (`bone_jawbone`, `bone_eye_*`, `bone_eyeblink_*`,
`bone_lipcorner_*`, `bone_upper/lowerlip_*`, `bone_brow_*`, `bone_outbrow_*` ...) but no vertex
uses them and there are no blend shapes, so nothing facial can be carried over: the weights come
from a stock SD head instead.

1. **Face on the face rig** (`face_head_target`): with the plain joint-to-joint head mapping the
   Saboteur face sat 5.4-6.3 cm below the SD face bones (the Saboteur head joint is 4 cm under
   the eyes, SD's 10 cm). The head joint target becomes `Bip01 Head + mean(SD bone - Saboteur
   joint)` over 12 landmark pairs (eyes, lip corners, upper / lower lips, inner / outer brows):
   +5.7 cm up; residuals 4-6 mm (inner brows 11 mm); eye spacing 0.060 vs 0.059 m, so no scale.
   The neck rebind targets the same point (Saboteur neck 0.113 m -> 0.134 m, x1.19, instead of
   x0.69), so the stretch is spread along the neck and head / body seams stay consistent. Bone
   rotations then pivot where the stock rig expects (jaw hinge, lids, eye centres).
2. **Weight transfer** (`face_transfer`, donor `FACE_DONOR` = `Dbs_QuickB_Head`, `--face-donor`
   overrides), per head vertex by source surface:
   * skin: closest point on the donor head surface whose interpolated normal agrees (dot > 0.3;
     keeps the upper / lower lip and lid sides apart), donor weights barycentric-interpolated;
     the donor's face-bone share F replaces F of the vertex's own weights
     (`(1 - F) * own + F * donor face bones`, top 4), faded out between 1.5 and 3 cm from the
     donor surface; the Saboteur neck / Spine blend is kept;
   * eyeballs (`*eyes*` image): 100 % `face_ingame_l/r_eye` by side;
   * mouth interior (`*mouth*` image, teeth / tongue): nearest Saboteur joint of teeth_top ->
     Bip01 Head, teeth_bottom / tongue_mid -> jaw;
   * rigid meshes (helmet): unchanged, 100 % Bip01 Head.
3. **Soldier result** (`build/character-model.log`, per vertex `build/face_weights.tsv`): 1237 skin
   / 146 eye / 128 mouth / 272 helmet vertices; skin-to-donor distance median 4.3 mm, 90 %
   1.35 cm; jaw 165 dominant vertices, 14-16 per upper / lower lip bone, eyelids 25-26 per side,
   brows 6-17 weight each, eyes 74 vertices each; 0 vertices > 1.2 cm above the mouth line on the
   jaw group and 0 below it on upper-lip / lid bones; eyeball centroid 8 mm in front of the eye
   bone (the mesh is the front cap). Head palette 4 -> 19 bones; model / part names unchanged,
   so the mod.ini `parts=SOLDIER01_SKIN_HEAD:1:0` line stays. Donor choice (same report on other
   heads): Dbs_QuickA_Head no brows; Zodiac_StrikerA_Head 4 jaw-above-mouth vertices;
   Zodiac_BrawlerA_Head lips nearly unweighted; PCPoliceA / Wsg_QuickB lips weak.
4. **Check**: `CHARACTER_MODEL_VERIFY` requires all 15 `face_ingame_*` bones in the read-back
   head palette.

In game only: blinks, emotion clips, eye look, lid closure over the Saboteur eye cap, and the
longer neck under the helmet. Talking: section 9.

## 9. Lip sync: how a stock line moves the mouth, and the lip flap for mod voices

### 9.1 Stock path [N, GOG disassembly + data]

1. **Markers in the WEM.** Stock voice WEMs (English(US).pck) carry a `cue ` chunk with two points
   at sample 0 and a `LIST/adtl` with two `labl`s: `len:<ms>` and the line name, e.g.
   `Lonnie.shocked.001.C` (2,770 of the first 3,000 WEMs; 162 have none). External speech files are
   looked up by `"%s.%s.001."` = voice + context (`QueueSpeechExternalAmbient` 0x5A8B70).
2. **Marker callback.** `AudioEvent::Post` 0x14A180 posts every AudioEvent with
   `PostEvent(+0x20 id, +0x68 AudioEntity*, flags 0x30005, cb 0x14E7C0, cookie = event)`. The
   callback (AkMarkerCallbackInfo: [0] cookie, [3] id/position, [4] label) stores `len:N` ->
   `event+0x60 = N * 0.001` and any other label -> `event+0x58 = qSymbolUC(label)` (CRC32 of the
   upper-cased text, e.g. `Wei.purchase.001.C` = 03C732CE).
3. **Speech callback.** Speech queued by an ActorAudioComponent (0x5A7D20) creates the AudioEvent
   at `ActorAudioComponent+0x190` with a `UFG::SpeechControlCallback` (vtable slot 1 0x59B4E0)
   and, if subtitled, an `AACSubtitleCallback`. On the marker notification (type 3) it writes
   `DialogueAnimationComponent+0x5C = event+0x60` (length) and `+0x58 = event+0x58` (clip uid). On
   the end of the line (type 2) it calls `DialogueAnimationComponent::Stop` 0x5ACAB0.
4. **DialogueAnimationComponent** (0xF8 bytes; ctor 0x5935A0, created for every character by
   0x5A8A10 from the character setup 0x57FB60, fast component slot 0x29; type uid at 0x208B098;
   update list 0x208B590). `Update(comp, dt)` 0x5AF370: when idle (`+0xA8` bit 0) and `+0x58` is a
   clip in the animation database (`*0x23CE050 + 0x58`, qTree by uid, entry = node - 0x28,
   `entry+0x68` -> resource with `+0x60 != 0`), it sets `+0x60 = uid`, clears `+0x50/+0x54/+0x58/
   +0x98`, sets bit 2 and calls `PlayAnim` 0x5A5BD0. That builds a `BlendAddNode` (BlendNode
   `+0x9B` fading in, `+0x9C` rate = 1 / 0.1 s, `+0xA0` weight) holding an AnimationNode of the
   clip (`DialogueAnimationComponent.AnimationNode`), inserted at priority 10 in the character's
   pose tree. Each frame 0x5B00E0 sets the node time from the speech source position:
   `pos / length * clip duration - 0.05` (flag 0x208ADFB = 1). `Stop`: Ending sets the fade (rate
   -1 / 0.1 s), `+0x60 = -1`, idle again.
5. **The clips** are AnimationResources named exactly like the line (`Wei.purchase.001.C`):
   **235 exist, all in mission banks** (`TG3_Shoot_Gun.abk`, `E_GD_1.abk` ...). So only scripted
   or story lines move the mouth. A free-roam thug bark has the markers but no clip, and the
   stock thug's face stays still while he talks [I by the data; consistent with the absence of
   clips].

Supplying this additively for our lines would need: markers in our WEMs, the speech posted
through the 0x5A7D20 path (to get a SpeechControlCallback), and new per-line additive facial
clips in an animation bank the game loads (new `.abk` ActionTreeResource and DB entries). That is
feasible but needs a bank writer and bank loading; the loader route below gets the mouth moving
with stock data only.

### 9.2 Lip flap for mod voices (loader `lipsync.cc`, mod.ini `[lipsync]`) [N addresses, I in game]

* **Build** (`tools/gen_lipsync.py`, run by `mods/soldier/build.cmd`): per voice WAV, a mouth
  envelope at 20 Hz. The level is RMS over 50 ms windows in dB relative to the line's 95th
  percentile, mapped -20..0 dB -> 0..1 with gamma 1.5, then smoothed (10 ms attack, 80 ms
  release). It writes `line.<wav stem>=<ms>,<hex bytes>`, and `ev.<event>=...` (the mean over the
  event's random-container variants, with the longest length), `clips=` and `gain=` into the
  `[lipsync]` section of mod.ini, which install.ps1 already copies. `--check` verifies the section
  is current. Soldier: 77 lines (0.74-3.42 s), 41 events, 13.5 KB.
* **Run time** (all prologue-checked; `[debug] lipsync=0` in sdmod.ini turns it off):
  1. `AudioEvent::Post` 0x14A180 hook: a listed event (or `d_tags` when `dtags=1`) posted on an
     ActorAudioComponent entity (entity - 0x40) whose VoiceProfile (+0x1A0) TagVoice (+0x2C) is
     the `[lipsync] voice` marks the speaker (component +0x28) as talking with the event envelope.
  2. The Wwise callback 0x14E7C0 is hooked as well. A marker labelled `SDMOD:<wav stem>` swaps in
     that line's exact envelope. This only takes effect if the bank writer adds such `labl`
     markers to the PCM WEMs; without them the event mean is used.
  3. `DialogueAnimationComponent::Update` 0x5AF370 hook, on the game thread for each character
     every frame. If the component is idle, it runs the engine's own start sequence with a
     resident stock talking clip, the shortest `FAC_PedTalking_0x` (1.8-3.83 s) that covers the
     line, and calls PlayAnim. Every frame it then **sets the clip time** through AnimationNode
     vtable slot 36 (0x3AF170, time at node +0x118): natural speed, held on the last frame past the
     clip end. It also sets the BlendAddNode weight to `gain * envelope(t + 50 ms)` with rate 0,
     so the engine keeps that weight. At the end of the line it calls the engine's Stop (0.1 s
     fade). A stock dialogue clip (comp not idle, or `+0x60` changed) always wins.
     **Why the time must be set** [N]: PlayAnim sets the node speed to 0.01 (slot 37, node
     `+0x128`; slot 18 advances `time += speed * dt`, 0x3B77F0). The engine itself drives the time
     from the speech source position (0x5B00E0: `pos / length * clip duration - 0.05` -> slot 36).
     It can only do that for the AudioEvent at `ActorAudioComponent+0x190`, which our lines don't
     use. Without slot 36 the additive clip stays at t = 0, where every delta is identity, and
     the mouth does not move. That was the first in-game result.
  The FAC_PedTalking clips move the jaw up to 8-9 deg, the lips up to 24-34 deg (37-43 mm) and
  the eyes / lids a little (scratch probe over the Facial group).
* **What is not covered**: d_tags grunts are off by default, because the resolve hook may map an
  action to silence. The mouth shape follows loudness, not visemes. The variant within a random
  container is unknown unless markers are added, so the mean envelope is used.
* **Wiring** (other loader files): `loader/build.cmd` compiles `src\lipsync.cc`; `hooks.cc`
  includes `lipsync.hh` and calls `InstallLipsync(gMods);` after `InstallAudio(gMods);`.
  audio.cc needs no change.
* **In-game checks**: `sdmod.log` shows `lipsync: [soldier] voice EEA3FFA6, 41 event / 77 line
  envelopes`, three `hooked` lines, then on the first German line `first line on speaker ...
  dialogue component <non-null>` and `talking clips FAC_PedTalking_0x=resident ...`. A null
  component or `absent` clips mean the start precondition failed (then nothing moves and nothing
  breaks). Look for the jaw / lips moving with the German lines and closing in the pauses and
  after the line, and for no face pop when a stock reaction (hit) plays.
* **Debug** (`sdmod\sdmod.ini [debug]`): `lipsync_log=8` traces the first N lines. It logs the
  start (clip, anim node, blend node, flags), then every 100 ms the time, envelope, weight, node
  time / speed and blend weight / rate as read back, then the stop / release, plus "busy" and
  "dropped" when the component is not idle. `lipsync_key=0x76` (F7, 0 = off) makes the player
  talk for 3 s (three open/close cycles per second) through the same start path, to test it on a
  stock character. `lipsync=0` turns the feature off.
