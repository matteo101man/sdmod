# Animation clips: format, selection, writer, retarget (MP40 reload from The Saboteur)

Evidence tags: **[N]** read from game bytes / exe disassembly (GOG `sdhdship.exe`), **[I]** inferred,
**[choice]** a decision of ours. Tools: `sdanim` (sdpack/src/bin/sdanim.rs + anim_res.rs,
anim_write.rs, anim_retarget.rs), readers from `ports/sleepingdogs/crates/sd-data` (anim.rs,
havok.rs, spline.rs, actiontree.rs).

```
sdanim info <clip> [--file <uid>]        byte dump of a stock AnimationResource (+ frame 0)
sdanim banks <clip>...                   .abk banks listing the clip, AnimationGroup/SkeletalAnimation bytes, event tracks
sdanim bankrefs [filter]                 every AnimationBankReferenceTrack (which tree loads which bank)
sdanim survey                            spline degree / knot / quantization statistics of all 9,233 stock clips
sdanim rawpf <clip> --at <hex> --len <hex>  hex of a clip's packfile
sdanim roundtrip <clip>|--all            decode stock -> re-encode with our writer -> compare bytes + decoded values
sdanim anim-retarget --src <saboteur clip.json> --out <mod src> [--report f] [--warp none|s:d,...]
        [--yaw-from barrel|hips|none] [--fire-travel 0.10] [--name ..] [--file Data\Mods\MP40\MP40_Anims.bin]
python -I tools/sab_clip_export.py <SaboteurDecompMod root> <clip id> <out.json>   (Saboteur side)
```

## 1. Where a clip lives and how a tree reaches it

* **AnimationResource** = qChunk `8ACF9964`, resource uid = `hash32_upper(clip name)` [N, e.g.
  SMG_Stand_Reload 284E183E]. All body/object clips are in the **Animation** archive, grouped in
  one file per animation group: entry uid = `path_uid("Data\Animation\<GroupName>.bin")` [N:
  `Data\Animation\Rifle_Equipped.bin` = D0B9E6BA, 87 clips; SMG_Equipped = 7B2ECCDE, 3 clips]. A
  group file is just the AnimationResource chunks back to back (16-aligned, no temp part).
* **Banks** (`*.abk`) are ActionTreeResources (`4BCE8537`, Global) whose root is an
  `AnimationGroup` (name uid @+0x40 of the root = `hash32_upper("Rifle_Equipped")` = 7FE7ABF4,
  clip count @+0x78, array @+0x80) of `SkeletalAnimation` objects (clip name uid @+0x40, resource
  handle with the clip uid @+0xA8 [I], event TrackGroup @+0xB0) [N]. Event tracks of
  SMG_Stand_Reload: AudioTrackSimple at 0.175, 0.19, 0.27 (magazine out), 0.57, 0.59, 0.80, 0.95
  (insert), 1.30, 1.90 s (bolt) [N].
* Banks are loaded by `AnimationBankReferenceTrack`s (bank name BinString @+0x38) in
  Streaming.act / Player_behaviour.act (`Rifle_Equipped` x7, `SMG_Equipped` x2, ...) [N, `sdanim
  bankrefs`]; weapon PropertySets have empty RequiredAnimBanks.
* `AnimationTrack` (TheoryEngine `actiontree/tracksanimation.hh`) holds `SkeletalAnimation*
  mAnimation` resolved by `mAnimationName` against the loaded banks; frames @+0x40/+0x44, blend
  @+0x48/+0x4C [N layout]. So a clip is playable only if some loaded bank lists it.

## 2. AnimationResource chunk (byte level) [N, every stock clip]

| offset (payload) | field |
|---|---|
| chunk header | `8ACF9964, chunk_size, data_size (= chunk_size), data_offset 0` (16 bytes) |
| +0x00..0x17 | 0 (qNode, runtime) |
| +0x18 | name uid = hash32_upper(name) |
| +0x30 | type uid `53F1685E` (RTypeUID_AnimationResource) |
| +0x34 | char[36] name (names > 35 chars are stored abbreviated with `~`) |
| +0x58 | u32 packfile size |
| +0x70 | Havok 2013.2 packfile (to the end of the payload) |

## 3. Havok packfile (2013.2, x64, version 11) [N]

* Header 0x40: magic `57E0E057 10C0C010`, user tag 0, version 11, layout `08 01 00 01`, 3
  sections, contents section 2 offset 0 (**the hkaAnimationBinding is the contents root**, no
  hkRootLevelContainer), class-name section 0 offset = offset of the string "hkaAnimationBinding"
  (0x4B), `"hk_2013.2.0-r1\0" FF`, flags 0, max predicate -1, predicate size -1.
* Section headers 0x40 each at 0x40/0x80/0xC0: tag[19] + FF, absolute start, offsets (local,
  global, virtual, exports, imports, end) relative to the start, 16 x FF.
  `__classnames__` at 0x100: entries `u32 signature, 09, name\0` for hkClass 33D42383,
  hkClassMember B0EFA719, hkClassEnum 8A3609CF, hkClassEnumItem CE6F8A6C, hkaAnimationBinding
  A808529F, hkaSplineCompressedAnimation A57D6A61, [hkaDefaultAnimatedReferenceFrame B287B5E8],
  FF-padded to 16. `__types__` empty, starts where `__data__` starts.
* `__data__` (all objects 16-aligned):
  * +0x00 **hkaAnimationBinding** (0x58): +0x10 originalSkeletonName ptr (null in body/object
    clips; "Bip01" in face clips), +0x18 animation ptr, +0x20 hkArray<i16> track->bone
    (`ptr, size, size|0x80000000`), +0x30 float slots and +0x40 partitions empty
    (`0, 0x80000000`), +0x50 blendHint (0 normal; face clips 1). Then the (optional name and) i16
    array, padded to 16.
  * **hkaSplineCompressedAnimation** (0xA8): +0x10 type 3, +0x14 duration, +0x18 tracks, +0x1C
    float tracks, +0x20 extractedMotion ptr, +0x28 annotations (empty), +0x38 numFrames, +0x3C
    numBlocks, +0x40 maxFramesPerBlock 256, +0x44 maskAndQuantizationSize = 4 x tracks, +0x48
    blockDuration = 255 x frameDuration, +0x4C 1/blockDuration, +0x50 frameDuration (1/30), +0x58
    blockOffsets, +0x68 floatBlockOffsets (= unpadded byte length of the block), +0x78/+0x88 empty,
    +0x98 data hkArray<u8> (each block padded to 16).
  * optional **hkaDefaultAnimatedReferenceFrame** (0x58, root motion): +0x20 up (0,0,1,0), +0x30
    forward (1,0,0,0), +0x40 duration, +0x48 hkArray<hkVector4> (x,y,z,yaw) one per frame.
  * Fixups: object pointers (binding->animation, animation->reference frame) are **global**
    fixups `(src, section 2, dst)`; array pointers are **local** `(src, dst)`; virtual fixups
    `(object, 0, class-name offset)`; each table FF-padded to 16.
* Spline block [N, HavokLib + sd-data spline.rs]: per track 4 mask bytes (quantization, position
  flags, rotation flags, scale flags), float tracks, align 4, then per track position, rotation,
  align 4, scale. Quantization byte 0x45 = position 16-bit, rotation 40-bit, scale 16-bit
  (377,606 of 378,035 stock tracks; the rest 8-bit vectors). Vector flags: bit k static
  component k, bit k+4 spline component k, neither = identity (UFG fills identity position
  components from the target rig's reference pose). Rotation flags: static = bit k per non-zero
  component (0x0C = z,w), spline = bit 4+k per varying component (0xC0) [N, reproduced byte-exact].
  A spline: u16 n (control points - 1), u8 degree, n+degree+2 u8 knots (frame indices in the
  block, clamped), align 4, per dynamic component f32 min,max (static: f32 value), then the points
  (u16 per dynamic component, interleaved), align 4. 40-bit quaternion: three 12-bit components
  `(raw-2047) * 0.000345436`, 2-bit index of the dropped (largest) one, sign bit 38.
* Survey of all 9,233 spline clips [N]: rotation splines degree 1: 251,338, degree 3: 18,140;
  position degree 1: 42,819, degree 3: 12,578; every knot vector clamped and monotone; every clip
  256 frames per block. **Degree-1 splines with one control point per frame are an
  engine-proven encoding**; our writer uses exactly that (`knots = 0,0,1,..,n-1,n,n`).

## 4. Writer check (`sdanim roundtrip`)

Decode a stock clip with sd-data, re-encode with `anim_write::encode` from the same knots and
control points, compare: **SMG_Reload_Object: every structure byte identical**; SMG_Stand_Reload:
1 structure byte differs (a 12-bit quaternion component off by one LSB), same length 0x5B60.
Over all 9,237 stock chunks: 3,939 fully identical, 9,189 same length (the 44 others are the
8-bit-quantized clips we write as 16-bit), 5,103 differ in 1..8 structure bytes (40-bit
dropped-component near-ties / LSB), decoded max error vs stock 6.4e-3 (8-bit clips) and
1.4e-3 rad. Value bytes of requantized 16-bit vectors are excluded from the structure count
(Havok's stored min/max is not recoverable from the decoded values).

## 5. How the engine selects the reload / fire clip (GOG CL492282)

* **Character reload** = the character's tree (Chan.act; `ActFileName` of the *character*):
  `PLAYER/Inventory/Inventory/MasterSpawn/SpawnActions/Equipped/Reload` (Request(Reload),
  TargetSimObjectWeaponCanReload) -> `Anims` -> `Cover/High|Low/...` or `DEFAULT/` children in
  order DLC_MGL, GrenadeLauncher (TargetInventoryItem 46/49), AssaultRifle (TargetSimObjectWeapon
  Type RIFLE), ShotgunSemiAuto (InventoryIsItemEquipped 52/53), **SMG (InventoryIsItemEquipped
  55 OR 57 OR 58 OR 59) -> SMG30 (55: Gun_Reload) / SMG45 (57..59: SMG_Stand_Reload)** with
  `_FastReload_Timewarp` / `_FastReload` (clip frames 0..1.233 s when a round is left) /
  `_Default`, PISTOL (type), SHOTGUN (items 50..) [N, sdsim]. It keys on the **inventory item
  enum** (smg-45cal = eINVENTORY_ITEM_SMG_45CAL); not on the weapon's ActFileName,
  RequiredAnimBanks or prop rig.
  SMG45_Default tracks: AnimationTrack SMG_Stand_Reload (blend 0.27/0.27), TargetPlayTrack at -1
  and 0 (the weapon plays `Reload/Reload/Anims/SMG` = SMG_Reload_Object), SpawnTrack 0.43..0.97 s
  -> `Reload/Anims/Util/SpawnClip/SMG_UMP` (InventoryIsItemEquipped 57: ObjectCreateTrack +
  TargetAttachTrack + TargetDetachTrack = the magazine prop in the hand).
* **Fire object clip** = the *weapon's* own tree (weapon `ActFileName` =
  `Data\Global\Act\Submachinegun.act`): `Submachinegun/MasterSpawn/Animations/BoltActuate/SMG_45`
  (owner InventoryIsItemEquipped 57) / `SMG_35` [N].
* Stock object clip meaning [N, sampled]: SMG_Reload_Object hides Clip_A 0.17..0.97 s by moving it
  to (0, -0.121, 0.040) at scale 0.1, bolt pull 1.53..1.70 s; the character's left hand is back at
  the magazine well at 0.97..1.0 s.
* Condition code [N disassembly]: `InventoryIsItemEquipped` vtable 0x16E8078, slot 10 =
  **0x283440**: equipped item's InventoryItemComponent `+0x68 (m_eInventoryItem) == cond+0x18`.
  `TargetInventoryItemCondition` vtable 0x16EA4B8, slot 10 = **0x28C200**: target slot cond+0x18,
  `item+0x68 == cond+0x1C`. A mod weapon's DLC slot (184..208) never equals a stock index.
* **Consequence for the MP40 today** [I, in-game check needed]: its item is a DLC slot and its
  type is SMG, so no `Reload/Anims/DEFAULT` child holds -> no reload animation, no magazine prop,
  and its own Submachinegun.act plays the SMG_35 branch for the bolt.

## 6. Why data alone cannot bind it, and the loader hooks needed

A per-weapon reload needs (a) the MP40 to be selected by trees that only list stock item
indices (Chan.act is shared by every character; replacing it is not additive) and (b) our clips
to be reachable by an AnimationTrack (only through a SkeletalAnimation of a loaded bank).
Proposed loader features (new code, nothing stock replaced):

1. **H1 item alias** (mod.ini `[actiontree] alias.mp40=eINVENTORY_ITEM_SMG_45CAL`): detour
   0x283440 and 0x28C200; when the original returns false and the condition's item (cond+0x18 /
   +0x1C) is an alias base, call the original again on a 0x40-byte stack copy of the condition with
   the item field set to the mod item's slot (no mutation of shared tree data). This alone gives
   the MP40 the complete SMG45 behaviour (stock reload, magazine prop, cover reloads, bolt anim,
   aim banks keyed by item).
2. **H2 clip remap per weapon** (mod.ini `[anim.mp40] SMG_Stand_Reload=MP40_Stand_Reload`,
   `SMG_Reload_Object=MP40_Reload_Object`, `SMG_Fire_Object=MP40_Fire_Object`): in
   `AnimationTask` begin (vtable 0x1740198 slot 1 = **0x310760** [N vtable; I meaning]: task+0x18 =
   AnimationTrack, ctx+0x10 = SimObject), if the SimObject is the mod weapon (object clips) or a
   character whose equipped item is the mod item (character clip), substitute the track's
   SkeletalAnimation for the duration of the call. The substitute is a loader-made clone of the
   stock SkeletalAnimation (copy, set clip uid @+0x40 and the handle uid to our resource; drop the
   1.30/1.90 s bolt audio events, the MP40 does not cock) bound to our AnimationResource, which is
   resident by preloading `Data\Mods\MP40\MP40_Anims.bin` (mod.ini `preload=`).
   Alternative to the clone: an additive bank (`MP40_Equipped.abk` + group file
   `Data\Animation\MP40_Equipped.bin`, a new uid outside `Data\Mods\MP40\`, so the packer's
   namespace rule would need an exception) requested by the loader at equip time.
3. Magazine prop: Util/SpawnClip/SMG_UMP creates its prop through ObjectCreateTrack; whether that
   uses the weapon's `MagazineType` (our MP40Clip001) or a fixed set is unknown [in-game].

## 7. Retarget (sdanim anim-retarget)

* Source: `Weapon_SMG_mp40_reload` (Saboteur animations.hkx main blob, 26 frames at 15 fps,
  1.667 s, 56 tracks: Sean's biped only; **no weapon or magazine tracks**, magazine handled by
  game events at frames 11/14/18 = AB55CCAB, EC22A2EE, CD252DC4). Exported by
  `tools/sab_clip_export.py` with the workspace's own sampler, rest pose = Sean's glTF nodes.
* Basis: Saboteur Y-up facing +Z -> SD Z-up facing -Y (C0 = 90 deg about X), plus a stance yaw
  of 57.7 deg [choice] so the frame-0 barrel matches the stock SMG_Stand_Reload frame-0 barrel
  (SD's SMG stance turns the body ~58 deg; the hip line gives 52.5 deg, consistent).
* Bones: 52 mapped by role (root, spine x3, neck, head, legs, clavicles, arms, 30 fingers);
  M_sd = D * A * R_sd with D the Saboteur world delta from rest and A the rest-direction swing
  (e.g. upper arms 29/48 deg, clavicles 57 deg, fingers up to 70 deg). Unmapped bones (Pelvis,
  Spine3, twist, Direction, Sync01, Balance = parent of the spine, CameraSync01) use the stock
  clip's frame-0 locals; UpArmTwist = UpperArm, ForeTwist = half the hand twist. Translations:
  only Bip01 (Saboteur root delta x 0.941 hip-height ratio) and the helpers; all others identity
  (rig lengths), like the stock clip.
* Gun and hands: gun pose = Saboteur `bone_attach_rhand` (= mp40.glb frame) mapped through C,
  positioned relative to the right shoulder x 0.996 arm ratio; MP40001 rig root = glb frame x
  inverse(weapon-model alignment `rig = R(+90 X) glb + (0.01499, 0.05648, -0.02849)`); right
  hand from `Bip01 R Prop == rig Grip R Hand` (R Prop local = rest translation, identity
  rotation, as stock); left hand at its Saboteur position in gun space (same mesh, metres).
  Two-bone IK both arms (never out of reach for this clip).
* Timing [choice]: piecewise warp `0:0, 0.267:0.43, 0.667:0.97, 1.667:1.80` (left hand at the
  pouch -> 0.43 s and insert -> 0.97 s = the SMG45 node's SpawnTrack window and the stock insert
  audio at 0.95 s; tail 1.0 -> 0.83 s). Output 55 frames at 30 fps, 1.80 s, in place (root motion
  zero, 55 samples). `--warp none` keeps the source timing.
* Object clips: `MP40_Reload_Object` (1.80 s): Clip_A slides 12 cm down out of the well
  0.11..0.21 s, hidden like stock (scale 0.1 at (0,-0.121,0.040)) until 0.87 s, slides in by
  0.97 s; Bolt_A at bind. `MP40_Fire_Object` (0.133 s, 5 frames): Bolt_A +0.10 m along +Y
  (open-bolt cycle, back by frame 2, returns by frame 4; stock SMG_Fire_Object 0.068 m / 0.33 s).

## 8. Output and validation (mods/mp40/build/anim-retarget.log)

`mods/mp40/src/Data/Mods/MP40/MP40_Anims.bin` (28,128 bytes, uid 13201195) =
MP40_Stand_Reload (098674FA, 64 tracks, binding identical to SMG_Stand_Reload),
MP40_Reload_Object (35DB97D9), MP40_Fire_Object (E617A203); no uid in any stock archive (archive
entries and the cached resource-uid index), packs with `SDPACK_VERIFY PASSED`. Read-back through
sd-data: decoded vs intended max 1.3e-7 m / 9.8e-4 rad; R Prop on Grip R Hand every frame (1 mm);
left hand reaches the magazine well (4.7 cm at 1.03 s); largest per-frame step = the source's own
90.6 deg pinky snap (15 fps source); frame 0 vs stock SMG reload frame 0: barrel 6.5 deg, spine
1.2 cm, head 3 cm, shoulders <= 22 cm, hands 32-50 cm (the Saboteur reload starts from a low-ready
hip hold, SD's from chest height; the node's 0.27 s blend-in bridges it).

## 9. Only an in-game test can confirm

The hooks themselves (H1/H2), that a preloaded group-less AnimationResource can be bound by a
cloned SkeletalAnimation, the blend-in from the SD stance, hand/magazine contact in the real
skinning, the spawned magazine prop type, foot sliding from the stance difference, the audio event
timing, and the MP40's current (pre-hook) reload behaviour.

## 10. H2 as implemented (loader/src/clipswap.cc, `InstallClipSwaps`)

Engine path [N, GOG disassembly]: `AnimationTask::Begin` 0x310760 (vtable 0x1740198 slot 1;
task+0x18 track, ctx+0x10 SimObject, task+0x28 = ctx) and `AnimationTask::RebuildNodes` 0x310040
construct the clip node with `AnimationNode::AnimationNode(node, &track->mAnimationName (+0x5C),
mode +0x60, start +0x40, end +0x44)` 0x39CFA0 (the only constructor; also reached via 0x3AC5C0).
The node keeps the uid at +0x44 and binds its SkeletalAnimation handle (node+0x98) in 0x3B9000 ->
0x3AAA40: qTree lookup in `*0x23CE050 + 0x58` (find 0x16F000, tree node = entry+0x28), list
links at entry+0x18 / +0x90, u16 refcounts entry+0xC0/+0xC2, group refcounts group+0xB8/+0xC0,
then streams the entry's AnimationGroup (group+0xAC, data type 0xB). Bank entries are bound to
their AnimationResource by `qResourceHandle::Init(entry+0x58, 0x53F1685E, entry+0xA8,
AnimationInventory)` 0x1735F0 at group init (0x3AB350); clips are filled from
`Data\Animation\<group>.bin` ('Data\Animation\%s.bin', 0x3A62BC).

Swap: Begin/RebuildNodes mark the thread when ctx's SimObject is the mod weapon (its
InventoryItemComponent +0x68) or a character for which `InventoryIsItemEquipped::Check` 0x283440
(called on a stack condition) holds for the mod item; the node constructor then receives the mod
clip uid; the bind hook binds a mod uid to a loader-owned copy of the stock bank entry (qOffsets to
the group and events rebased, runtime lists/refcounts reset, resource handle re-initialised to the
mod uid, optional event filter `drop_events_after.<clip>=t`). The mod file is streamed once with
DataStreamer::QueueStream(type `animfile_type`, default 11 = DATA_ANIMATION, prio 0x2000, FIXED).

```
[clipswap]
item=mp40
animfile=Data\Mods\MP40\MP40_Anims.bin
animfile_type=11
SMG_Stand_Reload=MP40_Stand_Reload
SMG_Reload_Object=MP40_Reload_Object
SMG_Fire_Object=MP40_Fire_Object
drop_events_after.SMG_Stand_Reload=1.25
```

## 11. Mirrored clips for left-hand-drive vehicles (`anim-mirror`, sdpack/src/anim_mirror.rs)

* Car clips are authored in the sync bone's frame (+X forward, +Y left, Z up), so the mirror is
  R: y -> -y. The BasicMale reference pose faces -Y and is symmetric under S: x -> -x (its own
  plane; pairs agree within 5 mm except four jiggle bones). Per frame, in model space:
  `rot'(b) = conjR(M(p) . Rest(p)^-1) . Rz(180) . Rest(b)`, `t'(b) = R t(p)` (p = left/right
  partner by name: `Bip01 L*`/`R*`, `LUpArmTwist`, `l_/r_`, `_L_/_R_`, `Lft/Rgt`; centre bones are
  their own partner). Mirroring twice is the identity. Partial clips without Bip01 (hand/arm
  overlays) are mirrored across the rig plane S instead; one-sided tracks move to the partner
  bone. Root motion (x, -y, z, -yaw). Event tracks are in the bank entry, not the clip.
* Object option (`--object a,b,.. --swap 1:3`): the two front-door tracks (1 = M_DoorL01,
  3 = M_DoorR01) exchange their data, reflected; other tracks unchanged.
* Citroën: 155 clips of `mods/citroen/lhd_clips.txt` -> `Data\Mods\Citroen\Citroen_LHD_Anims.bin`
  (uid C23FB94A, 7.27 MB): `ANIM_MIRROR_VERIFY PASSED`, double mirror vs stock in model space
  max 3.1e-3 rad / 2.8 mm (median 1.2e-3 rad / 0.2 mm), forward symmetry within the same bound.
  Names > 35 chars are stored abbreviated (`first 20 ~ last 14`), the uid is the full name's.
* Fix (in-game: LHD occupants faced 180 deg the wrong way): the unskinned alignment helpers
  Direction, Sync01, Balance, CameraSync01 are mirrored as plain reflected frames `R.M.R`
  (quaternion (-x, y, -z, w), t.y -> -t.y). The engine places the character by these frames at
  the vehicle's sync bone, so the skinned-bone axis correction (`.. S . Rest`) must not be applied
  to them: it differed from the reflected frame by exactly 180 deg about the vertical for
  Direction, Sync01 and Balance (0 deg for CameraSync01). Skinned bones keep the corrected formula
  (their mirrored poses are unchanged). Validation now also checks, at frame 0 in the seat frame,
  that every helper axis equals the reflected stock axis and that the hip-line forward equals the
  reflected stock forward (worst 0.0 deg over the clip list). List is now 141 clips (rear-seat clips
  removed from lhd_clips.txt).
