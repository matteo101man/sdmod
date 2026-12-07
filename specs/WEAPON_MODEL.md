# Weapon model files: byte-level spec (Sleeping Dogs: Definitive Edition, PC64)

Reference: `smg_45cal` (PropertySet `object-physical-weapon-firearm-smg-45cal`), compared against
`smg_machine_pistol` (SMG30001) and `HandGun002`. Every field below was read from the shipping
files with `tools/permdump` (dumps are in `specs/dumps/`). Tags: **[N]** = proven from bytes or exe
disassembly, **[I]** = inferred / not yet confirmed in-game.

All integers are little-endian. "Payload" means the bytes after the 16-byte chunk header (the
structure starts at payload + `data_offset`, which is always 0 in these files). `qOffset64` fields
are **self-relative** signed 64-bit offsets (target = field address + value, 0 = null).

---------------------------------------------------------------------------------------------------

## 0. What a weapon is made of (files and how they are found)

The weapon PropertySet (Global PropertySets, see port `cache/props.txt`) gives [N]:

```
component_StreamedResource.ResourceList   = [ Data\Props_New\SMG45001 ]          -> model file
component_StreamedResource.TextureSetList = [ Data\Props_New\SMG45001_ts001 ]    -> texture file (gold: _ts002)
component_CharacterAnimation.RigName      = "SMG45001"   (also component_BaseAnimation.RigName)
PropBone = "Grip R Hand", AttachBone = "Bip01 R Prop", ProjectileSpawnBoneName = "Muzzle"
MagazineType = object-physical-prop-StreamedObject-SMG45Clip001  (separate dropped-clip prop, own model+rig)
```

| file (game path) | archive entry uid = `hash32_upper(path)` | size | contents |
|---|---|---|---|
| `Data\Props_New\SMG45001.perm.bin` | Characters `F44FEA7E` | 0x1DCC0 (QCMP in the .big) | 4 Material, 13 Buffer, 4 Model chunks |
| `Data\Props_New\SMG45001.temp.bin` | Characters `1B12EA7A` | **0 bytes** (entry exists, empty) | nothing |
| `Data\Props_New\SMG45001_ts001.perm.bin` | Characters `11A4A9C1` | 0x5A0 (raw) | 3 Texture descriptor chunks |
| `Data\Props_New\SMG45001_ts001.temp.bin` | Characters `FEF9A9C5` | 0x20AC0 (QCMP) | 1 TextureData chunk (all pixels) |
| `Data\Props_New\PropRigs.bin` (shared, path is hard-coded in the exe) | Characters `EF80FCAC` | 0x89F00 | ~all prop RigResource chunks, incl. `SMG45001` |

* Entry uid: `hash32_upper(path)` where hash32 = CRC-32/MPEG-2 (poly 0x04C11DB7, MSB-first,
  init 0xFFFFFFFF, no final xor) and `_upper` upper-cases ASCII first. Path uses `\`, no leading `\`.
* Pairing: `temp_uid = perm_uid ^ 0xEF5D0004` for any `X.perm.bin`/`X.temp.bin` (CRC linearity) [N].
* So the model data is perm-only; **all texture pixels live in the TextureSet's temp file**. The
  model's temp file is a zero-length archive entry (ship one too, see section 9) [N for stock; I that it is required].

SMG30001 (`smg_machine_pistol`) is the same pattern: `Data\Props_New\SMG30001` (Characters
`603FB746`, 3 materials, 11 buffers, 3 models) + `Data\Props_New\SMG30001_ts001` (`BFDCAFDE`,
2 textures) + rig `SMG30001` in PropRigs.bin.

---------------------------------------------------------------------------------------------------

## 1. Chunk container (qChunk)

```
+0x00 u32 chunk uid      (= inventory/chunk type, table below)
+0x04 u32 chunk_size     (bytes after this 16-byte header)
+0x08 u32 data_size      (= chunk_size in every chunk here)
+0x0C u32 data_offset    (padding between header and structure; 0 in every chunk here)
+0x10 payload[chunk_size]
next chunk at +0x10 + chunk_size
```

Rules observed in all weapon files [N]:
* Chunks are back to back, no uid-0 padding chunks, no trailing `0xB1DD1EED` "Chunk.Cruft.Buffer".
  The file ends exactly at the end of the last chunk.
* Every payload size is a **multiple of 16**, so every chunk header is 16-aligned and
  `data_offset` stays 0. (TheoryEngine's `qChunkFileBuilder::EndChunk` only pads to 8 and
  `BeginChunk` then inserts `data_offset` padding; stock files never need it - pad to 16.)
* Payload padding bytes are zero.

| chunk uid | resource | qResourceData type uid (+0x30) | type name hashed |
|---|---|---|---|
| `F5F8516F` | Illusion::Material | `B4C26312` | hash32("Illusion.Material") |
| `7A971479` | Illusion::Buffer | `92CDEC8F` | hash32("Illusion.Buffer") |
| `6DF963B3` | Illusion::Model | `A2ADCD77` | hash32("Illusion.Model") |
| `CDBFA090` | Illusion::Texture | `8B43FABF` | hash32("Illusion.Texture") |
| `5E73CDD7` | TextureData (temp file, raw, **no** resource header) | - | - |
| `1418DD74` | RigResource (PropRigs.bin) | `39BC0A7E` | ? |
| `982456DB` | Illusion::BonePalette (characters only; **absent** in weapon files) | | |

Chunk order in `SMG45001.perm.bin` [N]: all Materials first, then per model
`IndexBuffer, VertexBuffer(s)..., Model` (models in export order BOLT, CLIP, _A, TACLIGHT; SMG30001
uses CLIP, _A, BOLT - not sorted). In the TextureSet perm, Texture chunks are **sorted by name uid
ascending** (true for all three ts files checked). References between resources are by uid, so the
model-file order is believed not to matter [I]; mirror the stock order anyway.

---------------------------------------------------------------------------------------------------

## 2. qResourceData header (first 0x58 bytes of every resource payload)

```
+0x00 u64 qNodeRB parent      0 on disk (runtime)
+0x08 u64 qNodeRB child[0]    0
+0x10 u64 qNodeRB child[1]    0
+0x18 u32 name uid            THE resource id (handles point at this)
+0x1C u32 pad                 0
+0x20 u64 mResourceHandles.prev  0 (runtime list)
+0x28 u64 mResourceHandles.next  0
+0x30 u32 type uid            (table above)
+0x34 char mDebugName[36]     NUL-terminated; if the name is > 35 chars it is stored as
                              first 20 chars + '~' + last 14 chars [N on all buffer/material names]
```

Name uid derivation [N, every chunk in both weapon files checked by permdump]:

| resource | uid | example |
|---|---|---|
| Model | `hash32_upper(name)` (names are upper case so == hash32) | `SMG45001_A` -> `BF58051C` |
| Buffer | `hash32(full name)` - **case-sensitive** | `SMG45001_A.VertexBuffer.VertexDecl.UVNT.0.0` -> `5F5AD46A` |
| Material | `hash32_upper(full name)` | `TACTICALLIGHT001.smg45001.ufg` -> `218419C1` |
| Texture | `hash32(name)`; names are upper case | `SMG45001_D` -> `A89D6E77` |
| Rig | `hash32_upper(name)` (= RigName) | `SMG45001` -> `4D410FFB` |

Buffer naming convention [N]: `<Model>.IndexBuffer` and
`<Model>.VertexBuffer.<VertexDecl name>.<stream>.0` (e.g. `...VertexDecl.UVN.1.0`).
Material naming convention (stock, truncated so not fully recoverable):
`SMG45001|<n>|SMG45001_~<x>.smg45001.ufg`, `TACTICALLIGHT001.smg45001.ufg`. Any unique name works;
only the uid is referenced.

## 2a. qResourceHandle (0x20 bytes, embedded in other resources)

```
+0x00 u64 prev, +0x08 u64 next, +0x10 u64 mData   all 0 on disk
+0x18 u32 mNameUID                                 target resource name uid (0 = none, -1 = default)
+0x1C u32 mTailPad                                 0
```
qGenericResourceHandle adds `+0x20 u32 mTypeUID, +0x24 pad`.

---------------------------------------------------------------------------------------------------

## 3. Illusion::Buffer (chunk 7A971479)

Payload layout (identical for index and vertex buffers) [N]:

```
0x000 qResourceData (0x58)
0x058 s8  mBufferType       0 = VERTEX, 1 = INDEX
0x059 s8  mRunTimeCreated   0
0x05A u16 mFlags            0
0x05C u32 mDataByteSize     = ElementByteSize * NumElements (exact, unpadded)
0x060 qOffset64 mData       = 0xD0  (-> 0x130)
0x068 u32 mElementByteSize  index: 2 (u16) | vertex: stream stride
0x06C u32 mNumElements      index: index count | vertex: vertex count
0x070 qOffset64 mBufferUser = 0xA0  (-> 0x110)
0x078 u32 mLastUsedFrameNum 0
0x07C u32 pad0              0
0x080 u64 mMemoryPool       0
0x088 u32 pad1, 0x08C u32 pad2   0
0x090 BufferPlat (0x80):
      0x090 qOffset64 mBufferUserPlat = 0x90 (-> 0x120)
      0x098..0x10F  zero (cpu access, mapped ptr, D3D handle, 72-byte padding)
0x110 BufferUser     { s32 77, f32 99.0 }  = bytes 4D 00 00 00 00 00 C6 42, then 8 zero bytes
0x120 BufferUserPlat { s32 66, f32 11.0 }  = bytes 42 00 00 00 00 00 30 41, then 8 zero bytes
0x130 data[mDataByteSize]
      zero pad to a multiple of 16  -> payload size = align16(0x130 + mDataByteSize)
```
The 77/99.0 and 66/11.0 values are the pipeline's "ExampleOf...UserData" placeholders; they are
present in every stock buffer. Write them verbatim (cheap, removes a variable) [N values, I relevance].

## 4. Illusion::Model (chunk 6DF963B3) and Mesh records

Payload layout for a model with `n` meshes [N, n = 1 and n = 3 checked]:

```
0x000 qResourceData (0x58)
0x058 f32[3] mAABBMin      exact min over the model's vertex positions (bone-local space)
0x064 u32    mNumPrims     sum of mesh NumPrims (triangles)
0x068 f32[3] mAABBMax
0x074 u32    pad0 = 0
0x078 qResourceHandle mMaterialTableHandle   uid 0
0x098 qResourceHandle mBonePaletteHandle     uid 0   (weapon parts are rigid: no palette)
0x0B8 qOffset64 mMeshOffsetTable = 0xA8 (-> 0x160)
0x0C0 u32 mNumMeshes = n, 0x0C4 pad 0
0x0C8 qOffset64 mModelUser = 0x88 (-> 0x150)
0x0D0 u32 pad1 0, 0x0D4 u32 mLastUsedFrameNum 0, 0x0D8 u32 pad2 0, 0x0DC 0
0x0E0 u64 mMemoryPool 0
0x0E8 qResourceHandle mMorphTargetsHandle    uid 0
0x108 qResourceHandle mLocatorsHandle        uid 0
0x128 8 zero bytes
0x130 ModelPlat     { qOffset64 mModelUserPlat = 0x10 (-> 0x140) }, 8 zero bytes
0x140 ModelUserPlat { s32 66, f32 11.0 } (42 00 00 00 00 00 30 41), 8 zero bytes
0x150 ModelUser     { qOffset64 mSoftbodyData = payload_size - 0x150 (points at the END of the payload),
                      u32 mHasSoftbodyInfo = 0, u32 0 }
0x160 qOffset64 meshOffset[n]   slot i at 0x160+8i holds (mesh_i - (0x160+8i))
      zero pad to 16  -> M0 = align16(0x160 + 8n)   (0x170 for n=1, 0x180 for n=3)
M0 + i*0x110: Mesh i (0x110 bytes each):
      +0x00 qResourceHandle mMaterialHandle     material name uid
      +0x20 qResourceHandle mVertexDeclHandle   vertex decl uid (engine built-in, sect. 5)
      +0x40 qResourceHandle mIndexBufferHandle  index buffer uid
      +0x60 qResourceHandle mVertexBufferHandles[0]  stream 0 buffer uid
      +0x80 qResourceHandle mVertexBufferHandles[1]  stream 1 buffer uid
      +0xA0 qResourceHandle [2]   uid 0
      +0xC0 qResourceHandle [3]   uid 0
      +0xE0 s32 mPrimType   3 (triangle list)
      +0xE4 s32 mIndexStart first index (in indices, = 3 * triangles before it)
      +0xE8 u32 mNumPrims   triangle count
      +0xEC u32 pad 0
      +0xF0 u64 mDescription 0
      +0xF8 0x18 zero bytes (MeshPlat at +0x100, 4 bytes, then align)
payload size = M0 + 0x110*n
```

Geometry facts [N, SMG45001_A]:
* One index buffer per model, shared by all its meshes; `IndexStart` partitions it
  (mesh0 0/2306 tris, mesh1 6918/344, mesh2 7950/8). u16 indices, triangle list.
* Meshes with the same vertex decl share the same vertex buffers; indices are **absolute** into
  those buffers (no base-vertex). A mesh with another decl has its own buffers (mesh2 = UVN,
  9 verts, indices 0..8).
* Positions are in the **space of the model's own rig bone** (the part bone, sect. 7), metres;
  the gun's barrel points along **-Y**, top is **+Z** (Muzzle at (0,-0.393,0.067), grip at +Y).
  E.g. the bolt part's verts are centred on its bone origin; the bone supplies (0,-0.105,0.067).

## 5. Vertex declarations (engine built-in, referenced by uid; not stored in files)

| uid | name | stream 0 | stream 1 |
|---|---|---|---|
| `9BA68DBC` | VertexDecl.UVNT | FLOAT3 position (12 B) | HALF2 uv0 @0, BYTE4N normal @4, BYTE4N tangent @8 (12 B) |
| `F2700F96` | VertexDecl.UVN  | FLOAT3 position (12 B) | HALF2 uv0 @0, BYTE4N normal @4 (8 B) |

Used by SMG45001: `_A` mesh0+mesh1, BOLT, CLIP = UVNT; `_A` mesh2 + TACLIGHT = UVN. Use UVNT
for normal-mapped parts (texBump present), UVN otherwise.

Encodings [N from bytes]:
* BYTE4N on PC is **biased unsigned**: `byte = (v + 1) * 127.5` (0 -> -1, 0x7F -> ~0, 0xFF -> +1);
  decode `b / 127.5 - 1`. Normal `.w` is always 0xFF. Tangent `.w` is the handedness:
  0xFF = +1, 0x00 = -1 (both occur). Port convention: T ~ +dP/du, `w * cross(N, T)` ~ -dP/dv.
* HALF2 uv: IEEE half floats, D3D convention (v = 0 at the top of the image). glTF uses the same
  origin, so **do not flip v** when converting from glTF (ModelScriber flips because FBX is bottom-up).

## 6. Illusion::Material (chunk F5F8516F)

```
0x000 qResourceData (0x58)
0x058 8 zero bytes
0x060 BitFlags128 mStateBlockMask   16 zero bytes on disk
0x070 u32 mNumParams = p, 0x074 pad 0
0x078 qOffset64 mMaterialUser -> MU
0x080 MaterialParam[p], 0x38 bytes each:
      +0x00 u32 param name uid    (hash32 of e.g. "texDiffuse")
      +0x04 u32 param type uid    ("iTexture" for textures, else = name uid)
      +0x08 s16 mParamIndex 0, +0x0A u16 0, +0x0C u32 0
      +0x10 qGenericResourceHandle: prev/next/mData 0, +0x28 u32 resource name uid,
            +0x2C 0, +0x30 u32 resource type uid, +0x34 0
MU = align16(0x80 + 0x38*p): MaterialUser { s16 mVisibilityFlags = 0x1F, s16 mShadowFlags = 0 } + zero pad
payload size = MU + 0x10
```

SMG45001 body material `SMG45001|0|...` (uid 45C6300C), 10 params, in this order [N]:

| # | param (name uid) | type uid | resource uid | resource type |
|---|---|---|---|---|
| 0 | iShader 5C19C934 | 5C19C934 | HK_SCENERY 84141A2A | Illusion.Shader 8B5561A1 |
| 1 | iAlphaState EB98748F | EB98748F | FFFFFFFF (default) | Illusion.AlphaState 12C800F2 |
| 2 | sbSpecularLook EA270604 | EA270604 | 9EB20BCD `StateBlock.Global-We~d_SpecularLook` (Global C7D123DF) | Illusion.StateBlock 4D04C7F2 |
| 3 | sbTextureAnim B2F5D3F2 | B2F5D3F2 | D0B4527C StateBlock.Default_TextureAnim | 4D04C7F2 |
| 4 | sbDepthBiasSortLayer F173D303 | F173D303 | AF2B2668 StateBlock.Default_DepthBiasSortLayer | 4D04C7F2 |
| 5 | texDiffuse DCE06689 | iTexture C8377453 | B098ADCB DEFAULTDIFFUSE01 (placeholder) | Illusion.Texture 8B43FABF |
| 6 | texBump ADBE1A5A | C8377453 | BDDB8B12 DEFAULTDIFFUSE02 (placeholder) | 8B43FABF |
| 7 | texSphericalMap 0490650C | C8377453 | 785D3471 (not a texture in any archive: engine/runtime env map) | 8B43FABF |
| 8 | texNoise 63E8D31B | C8377453 | 1D8308D9 LITWINDOWNOISE (Global B04A4C10) | 8B43FABF |
| 9 | iRasterState C0C265E6 | C0C265E6 | FFFFFFFF (default) | Illusion.RasterState 3BC715E0 |

Other materials: `|2|` (9 params, no texSphericalMap, spec look F73FF044), `|1|` (8 params,
diffuse only, spec look BD55900C, used by the UVN mesh), `TACTICALLIGHT001` (texDiffuse and
texSpecular both = TACTICALLIGHT001_D 94EC32A6 direct, spec look A4C767BD). The four
`StateBlock.Global-Weapons...SpecularLook` blocks (9EB20BCD, A4C767BD, F73FF044, BD55900C) live
in Global `C7D123DF` and are shared by all guns - **reference them, do not copy them**.

### How materials reach their textures [N for data, I for runtime]

Material texture params hold a **texture name uid**. The TextureSet file only loads Texture
resources into the global texture inventory; handles resolve by uid. Two stock styles:

* **Direct (SMG30001, HandGun002, TACTICALLIGHT001)**: texDiffuse = `SMG30001_D` (3770532F),
  texBump = `SMG30001_N` (18FA85F9); those textures are in `SMG30001_ts001`. Use this style.
* **Placeholder (SMG45001 body only)**: texDiffuse = `DEFAULTDIFFUSE01`, texBump = `DEFAULTDIFFUSE02`
  (32x32 white textures in Global B04A4C10); the engine swaps in the textures of whichever
  TextureSet the instance uses (ts001 normal, ts002 gold). The slot-to-texture pairing rule is
  **not decoded** (no table in the file; the port's `texset.rs` uses a heuristic). Avoid it.

---------------------------------------------------------------------------------------------------

## 7. TextureSet file `SMG45001_ts001` (perm = descriptors, temp = pixels)

Perm: three Illusion::Texture chunks, sorted by uid: `SMG45001_N` 8717B8A1, `TACTICALLIGHT001_D`
94EC32A6, `SMG45001_D` A89D6E77. Each payload is 0x1D0 bytes [N]:

```
0x000 qResourceData (0x58)
0x058 u32 mFlags 0
0x05C u8  mFormat        1 = DXT1 (BC1) for _D, 9 = DXN (BC5, 2-channel normal) for _N
0x05D u8  mType 0 (2D), 0x05E mAniso 0, 0x05F mMipMapBiasPreset 0
0x060 u32 mMipMapBias 0
0x064 u16 mWidth, 0x066 u16 mHeight     256x256 (TACTICALLIGHT 64x64)
0x068 u8  mNumMipMaps    full chain down to 4x4: 256 -> 7, 64 -> 5
0x069 u8  mFilter 0, 0x06A u16 mDepth 1
0x06C u32 mAlphaStateUID 2782CCE6 = hash32("Illusion.AlphaState.None")
0x070 qOffset64 mTextureUser = 0x110 (-> 0x180)
0x078 u32 mImageDataByteSize   whole mip chain (DXT1 256: 0xAAA8, DXN 256: 0x15550, DXT1 64: 0xAA8)
0x07C u32 mLastUsedFrameNum 0
0x080 u64 mImageDataPosition   ABSOLUTE byte offset into the .temp.bin file
0x088 u64 mVRAMPool 0, 0x090 u64 mMemoryPool 0
0x098 qResourceFileHandle mTextureDataHandle (0x30): ptrs 0, +0x18 (=0x0B0) u32 name uid (below), rest 0
0x0C8 8 zero bytes
0x0D0 TexturePlat: qOffset64 mTextureUserPlat = 0xF0 (-> 0x1C0), rest zero up to 0x180
0x180 TextureUser   0x40 zero bytes
0x1C0 TextureUserPlat { s32 66, f32 11.0 } (42 00 00 00 00 00 30 41), 8 zero bytes
```

**mTextureDataHandle uid** [N, from exe `GenerateResourceFileUID(ContentType_Texture, path)`
(Steam RVA 0x16EE60, GOG 0x16EEB0) and verified on 4 files in Characters + UI]: take the temp path
from its first `data\` (or `data/`), delete every `\` and `/`, upper-case, CRC-32/MPEG-2 with
**seed 0x02791787** (instead of 0xFFFFFFFF):
`Data\Props_New\SMG45001_ts001.temp.bin` -> `DATAPROPS_NEWSMG45001_TS001.TEMP.BIN` -> `DB1B3FC7`.
All textures of one file carry the same value. `permdump tdh <path>` computes it.

Temp (`.temp.bin`): exactly one chunk, uid `5E73CDD7`, data_offset 0, no resource header [N]:
```
0x00 header {5E73CDD7, size, size, 0}
0x10 image 0 (mip 0 first, then each smaller mip back to back, D3D block order)
     next image starts at align16(previous end); chunk_size = align16(total) - 0x10
```
SMG45001_ts001: N @0x10 (0x15550), TACTICALLIGHT @0x15560 (0xAA8), D @0x16010 (0xAAA8), file
0x20AC0. Images are in the same order as the perm descriptors (sorted by uid).

`TACTICALLIGHT001_D` (same uid) is in both ts001 and ts002: duplicate texture uids across
loaded files are tolerated by the engine [N data, I runtime: which copy wins is undefined - never
rely on it, and never reuse a stock texture name for different pixels].

---------------------------------------------------------------------------------------------------

## 8. The rig `SMG45001` (PropRigs.bin, RigResource 1418DD74) and how parts bind to bones

Payload 0xCA0 [N]:
```
0x000 qResourceData (uid 4D410FFB "SMG45001", type 39BC0A7E)
0x058 u32 mPropertySetName B1C4D31C (unresolved), 0x05C u32 mHavokMemImagedDataSize 0x740
0x060..0x10F pointers (0 on disk) and counts: mNumModelMap @0x80 = 4, mNumCollisionMap @0x90 = 1, others 0
0x110 Havok 2013 packfile (hkaSkeleton "SMG45001"), 0x740 bytes
0x850 u32 mBoneNameGuids[14]              hash32_upper(bone name), bone order
0x888 {u32 guid, u32 index}[14]           mBoneNameToIndexLookup, sorted by guid
0x8F8 {u32 boneIndex, u32 modelGuid}[4]   mModelMap
0x918 {u32 boneIndex, u32 collisionGuid}[1]  {1, F788C3DB} (collision resource, unresolved)
0x920 qMatrix44 mInverseModelSpace[14]    inverse bind (row-major, translation in row 3)
```

Bones (local bind pose; quaternions xyzw; all scales 1) [N]:

| # | bone | parent | local translation | local rotation |
|---|---|---|---|---|
| 0 | SMG45001_00 | - | 0,0,0 | identity |
| 1 | SMG45001_A | 0 | 0,0,0 | identity |
| 2 | SMG45001Bolt_A | 1 | 0, -0.10462, 0.06727 | identity |
| 3 | SMG45001Clip_A | 1 | 0, -0.14245, -0.08472 | identity |
| 4 | SMG45001TacLight_A | 1 | 0, -0.35085, -0.00031 | (0,0,-0.70711,0.70711) |
| 5 | Grip R Hand | 0 | -0.02846, 0.14627, -0.05209 | (-0.11729,0.01303,-0.68045,0.72323) |
| 6 | Grip L Hand | 0 | 0.04300, 0.15822, -0.01068 | (-0.69143,0.70807,0.05200,0.13363) |
| 7 | Magazine_Pos | 0 | 0, -0.14245, -0.08472 | identity |
| 8 | Muzzle | 0 | 0, -0.39293, 0.06692 | (0,0,-0.70711,0.70711) |
| 9 | ShellCasing | 0 | -0.02556, -0.08978, 0.06567 | (0.21562,0.01886,0.97258,0.08509) |
| 10 | CollisionBone | 0 | 0, 0.21410, 0.05126 | identity |
| 11 | Light | 0 | 0, -0.42106, -0.01638 | (-0.70711,0,0,0.70711) |
| 12 | Grip Hand Guard | 0 | 0, -0.15968, 0.01268 | (0,0.70711,0.70711,0) |
| 13 | Grip L Hand Guard | 12 | -0.08921, -0.00202, -0.01737 | (0.14769,0.16691,-0.11855,0.96761) |

(There is no `HandGun002_A`/`Slide`/`Clip` here; those are HandGun002's bones. SMG45001's
part bones are `SMG45001_A`, `SMG45001Bolt_A`, `SMG45001Clip_A`, `SMG45001TacLight_A`.)

**Mesh to bone binding is by uid through the rig's ModelMap, not through a bone palette** [N data]:
```
ModelMap = {1, BF58051C SMG45001_A}, {2, DAA17776 SMG45001BOLT_A},
           {3, BD64B637 SMG45001CLIP_A}, {4, 24F36EEA SMG45001TACLIGHT_A}
```
`modelGuid` = the Model resource's name uid (= hash32_upper of the bone name). Each Model is drawn
rigidly at its bone, vertices in that bone's space. SMG30001 is identical in form (ModelMap
{1,20B53844 SMG30001_A},{2,B434C107 BOLT},{3,D3F10046 CLIP}).

### Consequence for "reuse rig SMG45001 unchanged" (important)

The unchanged rig names the **stock model uids** BF58051C / DAA17776 / BD64B637 / 24F36EEA.
A new model file can only be bound by that rig if its Models carry those same uids, i.e. it would
**re-register stock resource uids** - forbidden by the additive rule and it would make the stock
SMG (and anything streaming `SMG45001`) ambiguous. Options:

1. **(Recommended) new rig resource = byte copy of `SMG45001` with only**: name/debug name/uid
   changed (e.g. `MP40001`, uid 0D9A25DE) and the 4 ModelMap `modelGuid`s changed to the new model
   uids (drop or keep the TacLight entry). Keep the Havok skeleton, bone names, bone guid tables,
   bind pose, inverse matrices and CollisionMap identical, so weapon animations, `Grip R Hand`,
   `Muzzle`, `Magazine_Pos`, `ShellCasing` all keep working. Ship this chunk inside the mod's model
   perm (PropRigs.bin is a stock file and must not be edited) and set the PropertySet
   `RigName = "MP40001"`. [I: that a RigResource loaded from a ResourceList file is found by
   RigName before the prop spawns - must be tested in-game.]
2. Keep `RigName = SMG45001` and accept that no part model attaches (nothing would render) - not useful.

---------------------------------------------------------------------------------------------------

## 9. Minimum content of a new weapon (MP40), all names new

Verified free with `permdump hash --names cache/names.tsv` (no collision with any stock resource
uid) and `permdump find` (no stock archive entry):

| file | entry uid | content |
|---|---|---|
| `Data\Mods\MP40\MP40.perm.bin` | E3232CCD | Materials, Buffers, Models (+ the MP40001 RigResource, option 1) |
| `Data\Mods\MP40\MP40.temp.bin` | 0C7E2CC9 | 0-byte entry (as stock) |
| `Data\Mods\MP40\MP40_ts001.perm.bin` | FD35E0E7 | Texture descriptors, sorted by uid |
| `Data\Mods\MP40\MP40_ts001.temp.bin` | 1268E0E3 | one TextureData chunk; TextureDataHandle uid = **3FE005BD** |

Resources (suggested names, uid):
* Rig `MP40001` (0D9A25DE) - copy of SMG45001 as in sect. 8, ModelMap -> the models below.
* Model `MP40001_A` (EEEBE9D8) - body, at bone 1 `SMG45001_A`; IB `MP40001_A.IndexBuffer`
  (hash32 54B3AD5C), VBs `MP40001_A.VertexBuffer.VertexDecl.UVNT.0.0` (4E9208ED) / `.1.0` (4F4AA46A).
* Model `MP40001BOLT_A` (8AE0B8E2) at bone 2, `MP40001CLIP_A` (ED2579A3) at bone 3 (the clip must
  be a separate model so the reload animation of bone 3 moves it). Bolt can be omitted (drop its
  ModelMap entry) if the MP40 bolt is part of the body mesh.
* 1+ Material, e.g. `MP40001|0|MP40001_BODY.mp40001.ufg` (hash32_upper 155F0152): copy the 10-param
  table of `SMG45001|0|` but texDiffuse = `MP40001_D`, texBump = `MP40001_N` (direct style);
  keep HK_SCENERY, the Global weapon spec-look block, Default_TextureAnim/DepthBiasSortLayer,
  texSphericalMap 785D3471, LITWINDOWNOISE, AlphaState/RasterState -1.
* Textures `MP40001_D` (F92E82B3, DXT1) and `MP40001_N` (D6A45465, DXN), power-of-two, full mip
  chain to 4x4.
* PropertySet (loader side): derive from `...smg-45cal`, override ResourceList =
  `[Data\Mods\MP40\MP40]`, TextureSetList = `[Data\Mods\MP40\MP40_ts001]`, RigName (both animation
  components) = `MP40001`; MagazineType stays SMG45Clip001 unless a clip prop is also made.

Never write a chunk whose name uid equals a stock uid (models, buffers, materials, textures, rig),
never ship a file at a stock path, never edit PropRigs.bin or any stock file.

---------------------------------------------------------------------------------------------------

## 10. ModelScriber (upstream) vs. what a stock weapon contains

ModelScriber (`upstream/ModelScriber/ModelScriber/core/*.hh`, `modelscriber.cc`) produces one Model
from an FBX. Gaps for a weapon prop:

1. **One Model, many meshes, one name**: a weapon needs one Model per rig part (body, bolt, clip),
   each named so its uid is in the rig ModelMap, each in its bone's local space. ModelScriber has
   no notion of parts, ModelMap or rig; it never writes a RigResource.
2. **No TextureSet / temp handling**: materials point at texture names derived from FBX file names
   (+`_N`/`_S` suffixes) and textures are expected from a separate TextureScriber run; nothing writes
   the TextureSet perm/temp pair or the `mTextureDataHandle` uid (sect. 7).
3. **Vertex decls**: only UVN, UVNTC, Skinned are registered; weapons use **UVNT (9BA68DBC)**.
4. **Per-control-point vertices**: vertices are written per FBX control point while UV/normal are
   per polygon-vertex, so UV seams and hard edges collapse (last write wins). Stock data has split
   vertices. (glTF input is already split per vertex - write glTF vertices 1:1.)
5. **UV handling**: wraps u,v into [0,1] (breaks tiling/seams at 1.0) and flips v (right for FBX,
   wrong for glTF).
6. **AABB starts at zero** (NewModel memory is zeroed and only min/max-updated), so it always
   contains the origin; stock AABBs are exact (BOLT x = -0.042..-0.022 excludes 0).
7. **NumPrims bug**: `SetMeshPrims` sums `GetMesh(mesh_index)` instead of `GetMesh(i)`.
8. **Index size**: switches to u32 at >= 65535 control points; stock weapons are u16 (keep < 65536 verts per buffer).
9. **Material params differ** from stock weapons: adds `texDiffuse = DEFAULTGREY` fallback,
   `iRasterState = Illusion.RasterState.Normal` (stock: -1), `sbSpecularLook = Default_SpecularLook
   241AB391` (stock: the Global weapon spec looks), no `texNoise`, no `texSphericalMap`; param order differs.
10. **Placeholder struct data**: leaves BufferUser/BufferUserPlat/ModelUserPlat/TextureUserPlat zero;
    stock has {77, 99.0} / {66, 11.0} (sect. 3, 4, 7). MaterialUser 0x1F matches.
11. **Chunk padding**: `EndChunk` pads to 8, so a chunk can start 8-misaligned and get
    `data_offset` 8; stock always pads payloads to 16 with data_offset 0.
12. **Chunk names**: vertex-buffer chunks are begun with `GetIndexBufferName()` (log-only name; the
    resource debug name/uid inside are right).
13. Byte4n: `GetByteN = (s8)((v+1)*0.5*255)` gives the same bytes as the stock biased encoding
    (truncation instead of rounding) - fine. Uid hashing matches stock (Model/Material upper,
    Buffer case-sensitive).
14. No 0-byte model temp entry, no BonePalette needed (correct to omit for rigid weapons).

---------------------------------------------------------------------------------------------------

## 11. Open unknowns

* Whether a RigResource shipped in a mod ResourceList file is found by `RigName` (sect. 8 option 1).
  Must be tested in-game; fallback is a loader hook that loads the rig chunk at mount time.
* Whether the 0-byte model `.temp.bin` entry is required (stock has it; ship it).
* The DEFAULTDIFFUSEnn placeholder -> TextureSet pairing rule (only matters for multi-skin weapons).
* `mPropertySetName` B1C4D31C and CollisionMap guid F788C3DB of the rig: names unresolved; copied
  unchanged they keep the SMG45's physics/collision.
* Texture `785D3471` (texSphericalMap) is in no archive: presumably a runtime/engine texture.
* Material param `mParamIndex` is 0 on disk everywhere (runtime-filled) [N]; StateBlockMask 0 on disk.
* Archive `compressed_extra` field semantics (sdpack's concern, not this spec).

---------------------------------------------------------------------------------------------------

## 12. Tool: `tools/permdump`

Standalone cargo project (`D:\Games\gamesfordecomp\mods\sdmod\tools\permdump`, depends on the
port's `sd-data` by path, builds into `D:\Games\gamesfordecomp\mods\sdmod\target`). Read-only.

```
cd D:\Games\gamesfordecomp\mods\sdmod\tools\permdump
cargo build --release
set P=D:\Games\gamesfordecomp\mods\sdmod\target\release\permdump.exe
set G=D:\Games\Sleeping Dogs Definitive Edition
set N=D:\Games\gamesfordecomp\ports\sleepingdogs\cache\names.tsv

%P% file "%G%" Characters "Data\Props_New\SMG45001" --names %N%        :: every chunk + decoded fields (perm + temp)
%P% file "%G%" Characters "Data\Props_New\SMG45001_ts001" --hex         :: + full hexdumps
%P% rig  "%G%" Characters "Data\Props_New\PropRigs.bin" SMG45001        :: bones, bind pose, ModelMap, tables
%P% find "%G%" "Data\Mods\MP40\MP40" E3232CCD                          :: which archives hold an entry
%P% hash MP40001_A "Data\Mods\MP40\MP40.perm.bin" --names %N%           :: hashes + COLLISION warnings
%P% tdh  "Data\Mods\MP40\MP40_ts001.temp.bin"                          :: texture-data handle uid
```
The second argument may be a hex uid or a game path (`.perm.bin` appended). Saved dumps:
`specs/dumps/SMG45001.txt`, `SMG45001.hex.txt`, `SMG45001_ts001.txt`, `SMG30001.txt`,
`SMG30001_ts001.txt`, `rig_SMG45001.txt` (with hex), `rig_SMG30001.txt`.

---------------------------------------------------------------------------------------------------

## 13. Compiler: `sdpack weapon-model` (sdpack/src/weapon.rs, glb.rs, bc.rs, stockres.rs)

```
sdpack weapon-model <in.glb> --name MP40001 --path "Data\Mods\MP40\MP40" --rig-from SMG45001 \
       --magazine MP40Clip --magazine-rig-from SMG45Clip001 --out <src dir> \
       [--align axis-grip|grip|muzzle] [--size 1024] [--nm-dx] [--muzzle-node <name>] [--game <dir>]
```
* Parts: the mesh node nearest the root = body (`<name>_A` on bone `<rig>_A`); other mesh nodes:
  taller (glTF Y) than 1.5x their length (glTF Z) = clip (`<name>CLIP_A` on `<rig>Clip_A`), else
  bolt (`<name>BOLT_A` on `<rig>Bolt_A`). Bones without a part get no ModelMap entry (stock
  SMG30001 also has fewer entries; layout is count-driven).
* Alignment: game = R * glTF + t with R (x,y,z) -> (x,-z,y). `axis-grip` (default): x,z of t put the
  muzzle helper on the rig Muzzle line (barrel on the stock barrel axis), y matches the pistol-grip
  bottom cluster to the stock body's (same rule on both meshes); `grip` matches the grip in 3-D;
  `muzzle` puts the muzzle helper exactly on the Muzzle bone.
* Materials: SMG45001|0| parameter table, texDiffuse/texBump -> `<name>_D`/`<name>_N`; glTF MASK
  materials get a second material (iRasterState DoubleSided when doubleSided); BLEND (decal
  overlay) primitives are dropped. Textures: one atlas (images largest first in columns), DXT1
  (1-bit alpha only where a MASK material uses the image) + DXN, full mips to 4x4; glTF normal
  maps have green inverted (OpenGL -> game, `--nm-dx` keeps it).
* Magazine prop: the clip part re-expressed in the magazine rig's `<rig>_A` bone (stock:
  SMG45CLIP001_A has the same bounds as SMG45001CLIP_A), own texture set (gun atlas at 256x256).
* Checks: every archive entry uid + resource uid (per chunk type) + texture-file uid against all
  stock archives (cached scan, `target/stock_resource_uids.v1.bin`) and unique within the run;
  read-back with sd-data (Model/Buffer/Material/Texture/Rig parsers, mesh extract, mip decode) and
  byte-layout comparison with SMG45001 / SMG45Clip001 -> `WEAPON_MODEL_VERIFY PASSED`.
* Bolt (`--bolt auto|none|<node>`): `auto` splits the body's opaque triangle island (position-welded
  connectivity) that sticks out sideways furthest, < 3 cm, upper half, >= 8 tris (MP40: the 56-tri
  cocking handle on the left, +X) onto `<rig>Bolt_A` as `<name>BOLT_A`, keeping the body's UVs.
* Stock bolt motion [N, sampled from Animation D0B9E6BA / 7B2ECCDE]: weapon object clips have no
  skeleton name and 4 tracks -> prop bones 0..3. SMG45001Bolt_A local y: SMG_Fire_Object
  -0.1071..-0.0387 (6.8 cm rearward from bind -0.1046, 0.33 s), SMG_Reload_Object -0.1046..-0.0472
  (5.7 cm); x, z constant. Translations are absolute in the clips, so travel cannot be rescaled per
  weapon without new clips.
