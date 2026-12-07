# TrueCrowd database: layout, lookup, and how the loader adds entries

GOG CL492282 `sdhdship.exe` RVAs unless marked Steam. **[N]** = proven from file bytes or
disassembly, **[I]** = inferred, not tested in game. Loader code: `loader/src/tcdb.cc`.
Dumper: `scripts/tcdump.py` (run on the extracted file, `--stats` checks the rules below on
every entry).

## 1. The file

`Data\Global\TrueCrowd.bin` = Global archive entry `2E5711A1` (= hash32_upper(path)), raw
0x94388 bytes, one chunk `90EEF023` (TrueCrowdDB resource type) named `TrueCrowdDB`
(resource uid 05CC1B35), data_offset 0. The payload is a `UFG::TrueCrowdDataBase`
(SDK `objectresourcemanagement/truecrowddatabase.hh`, sizeof 0x8240) followed by its
out-of-line arrays; every pointer is a self-relative `qOffset64` (target = field + value,
0 = null). [N]

```
TrueCrowdDataBase (offsets from the payload start; 0x24015E0 holds a pointer to it at runtime)
0x0000 qResourceData (0x58)
0x0058 TrueCrowdDefinition (0x81C8)
  0x0058 u32 mComponentCount = 25
  0x005C Component[25] {u32 mNameUID; char mName[32]}      stride 0x24
         0 LegacyModel 1 Head 2 Glasses 3 Neck 4 Body 5 UniqueCharacter 6 Torso 7 LeftWrist
         8 RightWrist 9 Pants 10 Shoes 11 Hat 12 BoatBody 13 TwoWheelVehicleBody
         14 FourWheelVehicleBody 15 SixWheelVehicleBody 16 Wheel 17 PropModel 18 Mast 19 Canopy
         20 VehicleRoofAttachment 21 Fender 22 TruckCargo 23 DashboardAccessory 24 CargoAccessory
  0x03E0 u32 mEntityCount = 23
  0x03E4 Entity[25]                                          stride 0x50C
         +0x00 u32 mNameUID   (the EntityType of component_StreamedResource, e.g. 0D452A50)
         +0x04 u32 mComponentCount   +0x08 u32 mRequiredComponentCount
         +0x0C EntityComponent[16] stride 0x50:
               +0x00 qSymbol mName  +0x04 u32 mResourceIndex (= slot index into ComponentEntries)
               +0x08 u32 mBoneUID[16]  +0x48 u32 mNumBoneUIDs  +0x4C u32 mbRequired
  0x81B8 u32 mNumTags = 92     0x81C0 qOffset64 mTagList (qSymbol[])
0x8220 u32 mNumComponentEntries = 25
0x8228 qOffset64 mComponentEntries -> ComponentEntries[25] {u32 mNumEntries; u32 pad; qOffset64 mEntries}
0x8230 qList<TrueCrowdSet> mKnownRequests (runtime: cache of built sets)
```

So `table + idx*0x50C + 0x3F4` (what the builder reads) is `Entity[idx].mComponents[k].mResourceIndex`
(+ k*0x50) and `table + idx*0x50C + 0x43C` is its `mbRequired`. [N]

Entity 14 `0D452A50` (PROP) has one component `92750FDF`, mResourceIndex 17 (PropModel), required.
Entities 12 (E3BD9D5E) and 22 (A196621B) use slots 0 and 5 the same way. Slot sizes: Head 195,
Body 193, UniqueCharacter 200, FourWheelVehicleBody 55, Wheel 45, **PropModel 341**, ...

### ResourceEntry (0x60) = BitFlags128 tags + TrueCrowdModel (0x50) [N]

| entry off | model off | field | notes |
|---|---|---|---|
| +0x00 | | BitFlags128 mTagBitFlag | bit i = mTagList[i]; tag queries need (key & tags) == key |
| **+0x10** | 0x00 | qOffset64 mName | short name, e.g. `SMG45001` (no directory) |
| +0x18 | 0x08 | ResourceRequest* mRequest | 0 in file; set when a request is created (0x442810) |
| +0x20 | 0x10 | u32 mModelSize | 0 in file; ctor = size of `<path>.perm.bin` rounded to 4 KiB |
| +0x24 | 0x14 | u32 mTextureSize | ctor = size of `<path>.temp.bin` rounded to 4 KiB |
| +0x28 | 0x18 | u32 mType | 0 Character, 1 Vehicle, 2 Prop |
| **+0x2C** | 0x1C | qSymbol mPathSymbol | **hash32(dir + mName)**, dir by type: `Data\Characters_New\`, `Data\Vehicles_New\`, `Data\Props_New\` |
| +0x30 | 0x20 | qSymbol mPropSetName | hash32(`TrueCrowd-` + path without `Data\`, `\` -> `-`) |
| +0x34 | 0x24 | u32 mNonDefraggable | |
| +0x38 | 0x28 | qPropertySet* mPropSet | ctor: FindPropertySet(mPropSetName); only characters have such sets (HelmetOffset/HatOffset), props -> null |
| +0x40 | 0x30 | qOffset64 mHighResolutionResource | TrueCrowdResource, 95 models have one, SMG45001 none |
| +0x48 | 0x38 | u16 mNumLODs, +0x4A u16 mNumTextureSets | |
| +0x4C | 0x3C | u32 mComponentTypeSymbolUC | hash32_upper(component name), e.g. 82F41DF2 = PROPMODEL |
| +0x50 | 0x40 | qOffset64 mLODModel -> TrueCrowdLOD[mNumLODs] | LOD {u32 mNumModelParts; qOffset64 mModelParts} (0x10) |
| +0x58 | 0x48 | qOffset64 mTextureSets -> qOffset64[mNumTextureSets] -> TrueCrowdTextureSet | |

`entry+0x10` (what the builder appends to the set) is the `TrueCrowdModel*`. `entry+0x2C` is
its `mPathSymbol`, i.e. exactly the ResourceList element symbol (`Data\Props_New\SMG45001` -> C0401905).

TrueCrowdModelPart (0x10): qOffset64 mModelName (mixed case, e.g. `SMG45001Bolt_A`),
u32 mModelNameHash = **hash32_upper(name)** (= the Model resource uid in the perm file),
u16 mIsSkinned, s16 mMorphType.

TrueCrowdTextureSet (0x50): the same TrueCrowdResource header 0x00-0x37 (mName =
`SMG45001_ts001`, mPathSymbol = hash32(`Data\Props_New\SMG45001_ts001`), mPropSetName by the same
rule), then +0x38 qOffset64 mColourTints (qColour = 4 floats), +0x40 qOffset64
mTextureOverrideParams, +0x48 u32 mNumColorTints, +0x4C u16 mNumTextureOverrideParams,
+0x4E u16 mTintIndex (ctor picks a random index < mNumColorTints).
TextureOverrideParams (0x18): u32 mSampler (hash32 of the material param name: texDiffuse
DCE06689, texBump ADBE1A5A, texSpecular CB460EC7), u32 mTextureNameUID (texture to use,
hash32_upper), u32 mTextureOverrideUID[3] (placeholder texture uids in the material), u32 pad.
[N data; I: "replace the material's placeholder ov[] in that sampler with mTextureNameUID" -
consistent with SMG45001's DEFAULTDIFFUSE01/02 body material, not traced in code]

`tcdump.py --stats` confirms on all 1295 entries / 1579 texture sets / 4202 parts: the path,
propset-name and part-hash rules above hold with no exception; runtime fields are 0 in the file. [N]

### Reference: `Data\Props_New\SMG45001` (PropModel entry 95 of 341, payload +0x5D348)

```
+00: 00000000 00000000 00000000 00000000        tags: none
+10: mName -> "SMG45001"   mRequest 0   sizes 0/0   type 2 (Prop)
+2C: mPathSymbol C0401905  mPropSetName 0882A67C (TrueCrowd-Props_New-SMG45001, no such set)
+40: hi-res none   LODs 1   texture sets 2   component 82F41DF2 (PROPMODEL)
LOD0: 4 parts  SMG45001Bolt_A DAA17776 | SMG45001Clip_A BD64B637 | SMG45001_A BF58051C |
               SMG45001TacLight_A 24F36EEA   (all unskinned, morph 0)
TS0 SMG45001_ts002 (gold)  path 983CEEDB  propset ACACE743  0 tints  2 params:
      texBump    ADBE1A5A: texture 88EC3A23 replaces BDDB8B12 (DEFAULTDIFFUSE02)
      texDiffuse DCE06689: texture A766ECF5 replaces B098ADCB (DEFAULTDIFFUSE01)
TS1 SMG45001_ts001         path 957FC802  propset A1EFC19A  0 tints  2 params:
      texBump    ADBE1A5A: SMG45001_N 8717B8A1 replaces DEFAULTDIFFUSE02
      texDiffuse DCE06689: SMG45001_D A89D6E77 replaces DEFAULTDIFFUSE01
raw: 5D348+10: EC B0 01 00 00 00 00 00 | 00.. | +28: 02 00 00 00 05 19 40 C0 | 7C A6 82 08 ...
     +48: 01 00 02 00 F2 1D F4 82 | C8 8E 00 00 00 00 00 00 | D0 8E 00 00 00 00 00 00
```
(This decodes the "placeholder pairing rule" left open in WEAPON_MODEL.md sect. 6.)
`SMG45Clip001` (entry 34): 1 part SMG45Clip001_A 04CCC206, ts002 (1 param, diffuse) + ts001 (none).

## 2. Lookup at spawn [N]

`0x4401D0` = TrueCrowdDataBase::QueryCharacterDataBase(db, entityIndex, query_tags,
componentList (ResourceList), overrides, textureSetList, property_set) (Steam 0x43FFC0):

1. per entity component i: uid_i = ResourceList[i], ts_i = TextureSetList[i] (or tag/props
   from a PropertySet path); the uid array is hashed (0x182C00) and looked up in
   `mKnownRequests` (cached TrueCrowdSet, 0x1F0 bytes; key at +0x10/+0x18).
2. new set: for each component i, slot = mResourceIndex; linear search of
   `ComponentEntries[slot].mEntries` for `entry+0x2C == uid_i`; found -> `&entry->mResource`
   appended to `set->mFiles[i]` (qArray at set+0x30+i*0x10: u32 size, u32 cap, T** p). Then
   linear search of that model's `mTextureSets` for `ts->mPathSymbol == ts_i`; found ->
   `mComponentDetails[i]` (+0x130 + i*0xC) = {specific 1, tsIndexValid 1, tsIndex}.
   Colour tint index from the overrides list.
3. uid_i == -1 and the component is required: every entry whose tags contain the query key
   is added (random-ped path). Not used by props with a ResourceList.
4. Not found + required: mFiles[0] stays empty and 0x440A1A dereferences it (the crash seen
   with the MP40 before this work).

`0x440D20` QueryModelFromPath(entity, component, pathSymbol) is the same linear search.
No other code reads `db+0x8220/0x8228` (displacement scan of .text: only the ctor 0x437860,
0x4401D0, 0x440D20). No sort order is assumed anywhere.

Loading: `0x438770` (per Instance part) requests `model` and `model->mTextureSets[tsIndex]`
through `ObjectResourceManager::CreateRequest 0x442810` (manager global 0x24015E8; requests
deduplicated by `resource->mPathSymbol` in the list at mgr+0x60, request+0x10 uid,
request+0x20 resource, request+0xB0 char[0x30] file base name). The file name comes from
**`TrueCrowdResource::GetFullPath 0x43DF10`** = `snprintf(buf, 0x30, dir_by_type + "%s", mName)`
(its only caller). `0x441230` then streams `<name>.perm.bin` (QueueStream 0x22C6D0) and adds
mModelSize/mTextureSize to the streaming budget. => a resource outside the three stock
directories (e.g. `Data\Mods\MP40\MP40`) cannot be expressed through mName alone.

## 3. When the database exists [N]

* `InitGameSystems` (0x421710) calls `TrueCrowdDataBase::Init 0x43E790` at **0x421FB2**:
  `StreamResourceLoader::LoadResourceFile("Data\Global\TrueCrowd.bin")` with no callback ->
  synchronous load -> `TrueCrowdDataBaseInventory::Add 0x4385F0` (vtable, inventory object at
  0x2403070 registered by 0x1511CC0 for type 90EEF023) -> in-place ctor `0x437860`
  (per entry: `0x437A80` FindPropertySet for model + texture sets, `0x439840` sizes; random
  tint index) -> `[0x24015E0] = db` -> qResourceInventory::Add.
* **0x421FEF** `0x43E1E0` creates the ObjectResourceManager (0x24015E8) and immediately
  queries + requests 6 PropModel sets: MoneyStack_Basic, CellPhoneWei001,
  VehicleDebris_Lrg001/Med001/Sml001, melee-tireiron. From here on, TrueCrowdSets and
  ResourceRequests hold pointers to PropModel entries.
* 0x422108 weapon StaticInit (our content registration point) is later.
* Reload: Init has one caller; nothing reloads the file explicitly. If the resource were ever
  unloaded/reloaded, Add runs again (tcdb.cc re-applies from its Add hook). [I: never seen]

## 4. Adding an entry (tcdb.cc)

Because entries are contiguous (stride 0x60) and searched by count, a slot can only grow by
moving it. tcdb.cc, right after `Add` returns (before 0x421FEF, so nothing references entries):

1. per slot that contains the donor (or the `slot=` named one), allocate `(n+k)*0x60` on the
   heap; copy the n stock entries and **rebase** their 4 qOffset64 fields (+0x10 mName, +0x40
   hi-res, +0x50 LODs, +0x58 texture sets) so they point at the same bytes in TrueCrowd.bin -
   every value is unchanged, only the entry address differs; the old array is left unused.
2. append the clones; set the header offset, then the count.
3. hook GetFullPath: for clone models / texture sets return the mod path.

Clone rules (donor = the entry with `mPathSymbol == hash32(donor path)`):

| field | value |
|---|---|
| tags, mType, mNonDefraggable, mComponentTypeSymbolUC | donor |
| mName | last path component (`MP40`), heap string (debug only; the file comes from the hook) |
| mPathSymbol | hash32(mod path), case-sensitive = the XML ResourceList symbol |
| mPropSetName / mPropSet | hash32(`TrueCrowd-Mods-MP40-MP40`) / FindPropertySet (null unless the mod defines it) |
| mRequest, mHighResolutionResource | null |
| mModelSize / mTextureSize | engine file size of `<path>.perm.bin` / `.temp.bin` rounded to 4 KiB (0x229760), refreshed in the hook if 0 |
| LODs / parts | `parts=` (+ `lod1=`..): one LOD per list; else donor LODs with the donor short-name prefix of each part replaced by `partprefix` (default: mod short name). uid = hash32_upper(name); skinned/morph from the donor part at the same index |
| texture sets | one per `texturesets=` path (default `<path>_ts001`): donor set i (or 0) copied, header as above, donor colour tints kept (shared), override params = the mod's `overrideN=` only (none by default, i.e. direct-texture materials), tint index 0 |

Duplicates: a slot that already holds the mod uid (stock or earlier addition) is skipped and
logged; a donor that is in no slot is logged.

Late call (database already loaded): applied at once, then `mKnownRequests` set file arrays
and ObjectResourceManager request->resource pointers into the moved array are repointed.
[I: assumes nothing else caches TrueCrowdModel* before the first spawn]

### mod.ini

```
[truecrowd]
; <mod resource path> = <donor resource path>
Data\Mods\MP40\MP40 = Data\Props_New\SMG45001

[truecrowd:Data\Mods\MP40\MP40]           ; optional
parts = MP40001_A, MP40001BOLT_A, MP40001CLIP_A
texturesets = Data\Mods\MP40\MP40_ts001  ; default <path>_ts001
; override1 = 1, texDiffuse, MP40001_D, DEFAULTDIFFUSE01   ; texset#, sampler, texture, placeholder[,2,3]
; partprefix = MP40001                    ; derive parts from the donor instead of parts=
; slot = PropModel                        ; default: every slot holding the donor
```
Paths must be < 48 characters (request buffer 0x30). The PropertySet's ResourceList /
TextureSetList strings must be byte-identical to the ini paths (uids are case-sensitive).

## 5. Open points

* [I] perm/temp streaming of a mod path through the request (bigfile lookup is by
  hash32_upper of the path, the mod archive must contain `<path>.perm.bin`, `.temp.bin` may be
  a 0-byte entry as in stock).
* [I] behaviour when a part's model uid is missing from the loaded file (avoid: list only
  parts that exist - the MP40 has no TacLight).
* [I] texture-override semantics (section 1), texture-set selection when the TextureSetList
  names no set of the model (likely a random set of the model).
* Steam addresses for the three hooked functions are not mapped (feature off on Steam).
