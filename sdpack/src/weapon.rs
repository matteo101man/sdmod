//! `sdpack weapon-model`: glTF (.glb, rigid) -> a new weapon model file pair + texture set, laid
//! out like the stock `Data\Props_New\SMG45001` (see specs/WEAPON_MODEL.md, all offsets there).
//!
//!   sdpack weapon-model <in.glb> --name MP40001 --path "Data\Mods\MP40\MP40" --rig-from SMG45001
//!                       --out <src dir> [--game <dir>] [--size 1024] [--nm-dx] [--muzzle-node <name>] [--grip-node <name>] [--relocate-muzzle]
//!                       [--align axis-grip|grip|muzzle] [--bolt auto|none|<node>] [--rigid] [--matte] [--magazine MP40Clip [--magazine-rig-from SMG45Clip001]]
//!
//! Writes (under <src dir>, by game path):
//!   <path>.perm.bin        Materials, per part {IndexBuffer, VertexBuffer.UVNT.0.0, .1.0, Model},
//!                          then the RigResource `<name>` (byte copy of the `--rig-from` rig with a
//!                          new name/uid and a ModelMap that points at the new models)
//!   <path>.temp.bin        empty (as stock)
//!   <path>_ts001.perm.bin  Texture descriptors <name>_D (DXT1) / <name>_N (DXN), sorted by uid
//!   <path>_ts001.temp.bin  one TextureData chunk with both mip chains
//! Every produced uid (archive entries and resources) is checked against the stock install and
//! the outputs are read back with the sd-data readers and compared with the stock SMG45001
//! structures (`WEAPON_MODEL_VERIFY PASSED`).

use crate::bc::{self, Rgba};
use crate::glb::{self, AlphaMode, Glb};
use sd_data::bigfile::BigFile;
use sd_data::chunk;
use sd_data::hash::{hash32, hash32_seeded, hash32_upper};
use std::collections::HashMap;
use std::path::{Path, PathBuf};

pub const CHUNK_MATERIAL: u32 = 0xF5F8_516F;
pub const CHUNK_BUFFER: u32 = 0x7A97_1479;
pub const CHUNK_MODEL: u32 = 0x6DF9_63B3;
pub const CHUNK_TEXTURE: u32 = 0xCDBF_A090;
pub const CHUNK_TEXTURE_DATA: u32 = 0x5E73_CDD7;
pub const CHUNK_RIG: u32 = 0x1418_DD74;
const TYPE_MATERIAL: u32 = 0xB4C2_6312;
const TYPE_BUFFER: u32 = 0x92CD_EC8F;
const TYPE_MODEL: u32 = 0xA2AD_CD77;
const TYPE_TEXTURE: u32 = 0x8B43_FABF;
pub const VDECL_UVNT: u32 = 0x9BA6_8DBC;
const ALPHA_NONE: u32 = 0x2782_CCE6; // hash32("Illusion.AlphaState.None")
const RASTER_DOUBLE_SIDED: u32 = 0x940F_B8EC; // hash32("Illusion.RasterState.DoubleSided")
/// Texture.mTextureDataHandle: GenerateResourceFileUID(Texture) seed [N, spec sect. 7]
pub const TEXTURE_FILE_SEED: u32 = 0x0279_1787;
/// SMG45001 body material state (spec sect. 6): Global weapon spec look, default blocks, env/noise
const SPEC_LOOK_WEAPON: u32 = 0x9EB2_0BCD;
const SPEC_LOOK_DEFAULT: u32 = 0x241A_B391;
const SB_TEXTURE_ANIM_DEFAULT: u32 = 0xD0B4_527C;
const SB_DEPTH_BIAS_DEFAULT: u32 = 0xAF2B_2668;
const TEX_SPHERICAL: u32 = 0x785D_3471;
const TEX_LITWINDOWNOISE: u32 = 0x1D83_08D9;
const SHADER_HK_SCENERY: u32 = 0x8414_1A2A;
const NONE: u32 = 0xFFFF_FFFF;
const STOCK_SMG45001_PERM: u32 = 0xF44F_EA7E;
const STOCK_SMG45001_TS001_PERM: u32 = 0x11A4_A9C1;
const STOCK_PROPRIGS: u32 = 0xEF80_FCAC; // Data\Props_New\PropRigs.bin

// ------------------------------------------------------------------------------------------
// byte helpers

fn r32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn w32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}
fn w64(b: &mut [u8], o: usize, v: u64) {
    b[o..o + 8].copy_from_slice(&v.to_le_bytes());
}
fn wf(b: &mut [u8], o: usize, v: f32) {
    w32(b, o, v.to_bits());
}
/// self-relative qOffset64 at `at` pointing to `target`
fn wrel(b: &mut [u8], at: usize, target: usize) {
    w64(b, at, (target as i64 - at as i64) as u64);
}
fn align16(x: usize) -> usize {
    (x + 15) & !15
}

/// Engine debug-name form: names longer than 35 chars become first 20 + '~' + last 14 [N].
pub fn debug_name(s: &str) -> String {
    if s.len() <= 35 { s.to_string() } else { format!("{}~{}", &s[..20], &s[s.len() - 14..]) }
}

/// qResourceData header (0x58 bytes) at the start of `p`.
fn res_header(p: &mut [u8], uid: u32, type_uid: u32, name: &str) {
    p[..0x58].fill(0);
    w32(p, 0x18, uid);
    w32(p, 0x30, type_uid);
    let d = debug_name(name);
    p[0x34..0x34 + d.len()].copy_from_slice(d.as_bytes());
}

/// qChunk: 16-byte header + payload padded to 16 (data_offset 0, data_size = chunk_size) [N].
pub fn chunk_bytes(uid: u32, mut payload: Vec<u8>) -> Vec<u8> {
    payload.resize(align16(payload.len()), 0);
    let mut c = Vec::with_capacity(16 + payload.len());
    for v in [uid, payload.len() as u32, payload.len() as u32, 0] {
        c.extend(v.to_le_bytes());
    }
    c.extend(payload);
    c
}

pub fn texture_data_uid(path: &str) -> u32 {
    let low = path.to_ascii_lowercase();
    let start = low.find("data\\").or_else(|| low.find("data/")).unwrap_or(0);
    let s: String = path[start..].chars().filter(|&c| c != '\\' && c != '/').collect();
    hash32_seeded(s.to_ascii_uppercase().as_bytes(), TEXTURE_FILE_SEED)
}

fn f16(x: f32) -> u16 {
    let b = x.to_bits();
    let sign = ((b >> 16) & 0x8000) as u16;
    let e = ((b >> 23) & 0xFF) as i32;
    let m = b & 0x7F_FFFF;
    if e == 0xFF {
        return sign | 0x7C00 | if m != 0 { 0x200 } else { 0 };
    }
    let e2 = e - 127 + 15;
    if e2 >= 31 {
        return sign | 0x7C00;
    }
    if e2 <= 0 {
        if e2 < -10 {
            return sign;
        }
        let m = m | 0x80_0000;
        let shift = (14 - e2) as u32;
        let mut h = (m >> shift) as u16;
        if (m >> (shift - 1)) & 1 != 0 {
            h += 1;
        }
        return sign | h;
    }
    let mut h = sign | ((e2 as u16) << 10) | ((m >> 13) as u16);
    if m & 0x1000 != 0 {
        h = h.wrapping_add(1); // round half up (carry into exponent is correct)
    }
    h
}

/// BYTE4N as stored on PC: biased unsigned, (v + 1) * 127.5 [N spec sect. 5]
fn byte4n(v: f32) -> u8 {
    ((v.clamp(-1.0, 1.0) + 1.0) * 127.5).round() as u8
}

// ------------------------------------------------------------------------------------------
// model data

#[derive(Clone, Copy, Debug, Default)]
pub struct Vtx {
    pub pos: [f32; 3],
    pub nrm: [f32; 3],
    pub uv: [f32; 2],
    /// xyz + handedness w (+1/-1), game convention: w*cross(N,T) ~ -dP/dv
    pub tan: [f32; 4],
}

#[derive(Clone, Debug)]
pub struct MeshIn {
    /// index into the material list
    pub material: usize,
    /// triangle list, indices into the part's vertex array
    pub indices: Vec<u32>,
}

#[derive(Clone, Debug)]
pub struct PartIn {
    pub model_name: String,
    pub verts: Vec<Vtx>,
    pub meshes: Vec<MeshIn>,
}

#[derive(Clone, Debug)]
pub struct MaterialIn {
    pub name: String,
    pub diffuse: u32,
    pub bump: u32,
    pub double_sided: bool,
    matte: bool,
}

/// glTF-ish tangents for a vertex set, in the game convention (see `Vtx::tan`).
pub fn compute_tangents(verts: &mut [Vtx], tris: &[u32]) {
    let n = verts.len();
    let mut t = vec![[0f32; 3]; n];
    let mut bt = vec![[0f32; 3]; n];
    for tri in tris.chunks_exact(3) {
        let (i0, i1, i2) = (tri[0] as usize, tri[1] as usize, tri[2] as usize);
        let (p0, p1, p2) = (verts[i0].pos, verts[i1].pos, verts[i2].pos);
        let (u0, u1, u2) = (verts[i0].uv, verts[i1].uv, verts[i2].uv);
        let e1 = [p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]];
        let e2 = [p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]];
        let (d1, d2) = ([u1[0] - u0[0], u1[1] - u0[1]], [u2[0] - u0[0], u2[1] - u0[1]]);
        let r = d1[0] * d2[1] - d2[0] * d1[1];
        if r.abs() < 1e-12 {
            continue;
        }
        let f = 1.0 / r;
        let sdir: [f32; 3] = std::array::from_fn(|k| (e1[k] * d2[1] - e2[k] * d1[1]) * f);
        let tdir: [f32; 3] = std::array::from_fn(|k| (e2[k] * d1[0] - e1[k] * d2[0]) * f);
        for &i in &[i0, i1, i2] {
            for k in 0..3 {
                t[i][k] += sdir[k];
                bt[i][k] += tdir[k];
            }
        }
    }
    let dot = |a: [f32; 3], b: [f32; 3]| a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    let cross = |a: [f32; 3], b: [f32; 3]| [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    for i in 0..n {
        let nv = verts[i].nrm;
        let d = dot(nv, t[i]);
        let mut tv = [t[i][0] - nv[0] * d, t[i][1] - nv[1] * d, t[i][2] - nv[2] * d];
        let mut l = dot(tv, tv).sqrt();
        if l < 1e-8 {
            tv = if nv[0].abs() < 0.9 { cross(nv, [1.0, 0.0, 0.0]) } else { cross(nv, [0.0, 1.0, 0.0]) };
            l = dot(tv, tv).sqrt().max(1e-8);
        }
        let tv = [tv[0] / l, tv[1] / l, tv[2] / l];
        let w = if dot(cross(nv, tv), bt[i]) > 0.0 { -1.0 } else { 1.0 };
        verts[i].tan = [tv[0], tv[1], tv[2], w];
    }
}

fn buffer_payload(name: &str, kind: u8, elem: u32, count: u32, data: &[u8]) -> Vec<u8> {
    let mut p = vec![0u8; 0x130 + data.len()];
    res_header(&mut p, hash32(name), TYPE_BUFFER, name);
    p[0x58] = kind;
    w32(&mut p, 0x5C, data.len() as u32);
    wrel(&mut p, 0x60, 0x130);
    w32(&mut p, 0x68, elem);
    w32(&mut p, 0x6C, count);
    wrel(&mut p, 0x70, 0x110); // BufferUser
    wrel(&mut p, 0x90, 0x120); // BufferPlat.mBufferUserPlat
    // stock "ExampleOf...UserData" placeholders [N]
    w32(&mut p, 0x110, 77);
    wf(&mut p, 0x114, 99.0);
    w32(&mut p, 0x120, 66);
    wf(&mut p, 0x124, 11.0);
    p[0x130..].copy_from_slice(data);
    p
}

struct MeshRec {
    material: u32,
    ib: u32,
    vb: [u32; 2],
    index_start: u32,
    prims: u32,
}

fn model_payload(name: &str, aabb: ([f32; 3], [f32; 3]), meshes: &[MeshRec]) -> Vec<u8> {
    let n = meshes.len();
    let m0 = align16(0x160 + 8 * n);
    let size = m0 + 0x110 * n;
    let mut p = vec![0u8; size];
    res_header(&mut p, hash32_upper(name), TYPE_MODEL, name);
    for k in 0..3 {
        wf(&mut p, 0x58 + 4 * k, aabb.0[k]);
        wf(&mut p, 0x68 + 4 * k, aabb.1[k]);
    }
    w32(&mut p, 0x64, meshes.iter().map(|m| m.prims).sum());
    wrel(&mut p, 0xB8, 0x160);
    w32(&mut p, 0xC0, n as u32);
    wrel(&mut p, 0xC8, 0x150);
    wrel(&mut p, 0x130, 0x140); // ModelPlat.mModelUserPlat
    w32(&mut p, 0x140, 66); // ModelUserPlat placeholders [N]
    wf(&mut p, 0x144, 11.0);
    wrel(&mut p, 0x150, size); // ModelUser.mSoftbodyData -> end of payload [N]
    for (i, m) in meshes.iter().enumerate() {
        let at = m0 + i * 0x110;
        wrel(&mut p, 0x160 + 8 * i, at);
        w32(&mut p, at + 0x18, m.material);
        w32(&mut p, at + 0x38, VDECL_UVNT);
        w32(&mut p, at + 0x58, m.ib);
        w32(&mut p, at + 0x78, m.vb[0]);
        w32(&mut p, at + 0x98, m.vb[1]);
        w32(&mut p, at + 0xE0, 3);
        w32(&mut p, at + 0xE4, m.index_start);
        w32(&mut p, at + 0xE8, m.prims);
    }
    p
}

/// stock body-material parameter table (SMG45001|0|, spec sect. 6), textures/raster patched
fn material_payload(m: &MaterialIn) -> Vec<u8> {
    let it = hash32("iTexture");
    let st = 0x4D04_C7F2; // Illusion.StateBlock
    let params: [(u32, u32, u32, u32); 10] = [
        (hash32("iShader"), hash32("iShader"), SHADER_HK_SCENERY, 0x8B55_61A1),
        (hash32("iAlphaState"), hash32("iAlphaState"), NONE, 0x12C8_00F2),
        (hash32("sbSpecularLook"), hash32("sbSpecularLook"), if m.matte { SPEC_LOOK_DEFAULT } else { SPEC_LOOK_WEAPON }, st),
        (hash32("sbTextureAnim"), hash32("sbTextureAnim"), SB_TEXTURE_ANIM_DEFAULT, st),
        (hash32("sbDepthBiasSortLayer"), hash32("sbDepthBiasSortLayer"), SB_DEPTH_BIAS_DEFAULT, st),
        (hash32("texDiffuse"), it, m.diffuse, TYPE_TEXTURE),
        (hash32("texBump"), it, m.bump, TYPE_TEXTURE),
        (hash32("texSphericalMap"), it, if m.matte { hash32("DEFAULTBLACK") } else { TEX_SPHERICAL }, TYPE_TEXTURE),
        (hash32("texNoise"), it, TEX_LITWINDOWNOISE, TYPE_TEXTURE),
        (hash32("iRasterState"), hash32("iRasterState"), if m.double_sided { RASTER_DOUBLE_SIDED } else { NONE }, 0x3BC7_15E0),
    ];
    let mu = align16(0x80 + 0x38 * params.len());
    let mut p = vec![0u8; mu + 0x10];
    res_header(&mut p, hash32_upper(&m.name), TYPE_MATERIAL, &m.name);
    w32(&mut p, 0x70, params.len() as u32);
    wrel(&mut p, 0x78, mu);
    for (i, (name, ty, res, rty)) in params.iter().enumerate() {
        let o = 0x80 + i * 0x38;
        w32(&mut p, o, *name);
        w32(&mut p, o + 4, *ty);
        w32(&mut p, o + 0x28, *res);
        w32(&mut p, o + 0x30, *rty);
    }
    p[mu] = 0x1F; // MaterialUser.mVisibilityFlags
    p
}

/// Build the model file (`.perm.bin`) bytes. `rig` = optional RigResource payload appended last.
pub fn build_model_file(materials: &[MaterialIn], parts: &[PartIn], rig: Option<Vec<u8>>) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    for m in materials {
        out.extend(chunk_bytes(CHUNK_MATERIAL, material_payload(m)));
    }
    for part in parts {
        if part.verts.len() > 0xFFFF {
            return Err(format!("{}: {} vertices (u16 index limit)", part.model_name, part.verts.len()));
        }
        let ib_name = format!("{}.IndexBuffer", part.model_name);
        let vb_names = [0, 1].map(|s| format!("{}.VertexBuffer.VertexDecl.UVNT.{s}.0", part.model_name));
        let mut idx = Vec::new();
        let mut recs = Vec::new();
        for m in &part.meshes {
            let start = idx.len() / 2;
            for &i in &m.indices {
                idx.extend((i as u16).to_le_bytes());
            }
            recs.push(MeshRec {
                material: hash32_upper(&materials[m.material].name),
                ib: hash32(&ib_name),
                vb: [hash32(&vb_names[0]), hash32(&vb_names[1])],
                index_start: start as u32,
                prims: (m.indices.len() / 3) as u32,
            });
        }
        let mut s0 = Vec::with_capacity(part.verts.len() * 12);
        let mut s1 = Vec::with_capacity(part.verts.len() * 12);
        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
        for v in &part.verts {
            for k in 0..3 {
                s0.extend(v.pos[k].to_le_bytes());
                lo[k] = lo[k].min(v.pos[k]);
                hi[k] = hi[k].max(v.pos[k]);
            }
            s1.extend(f16(v.uv[0]).to_le_bytes());
            s1.extend(f16(v.uv[1]).to_le_bytes());
            s1.extend([byte4n(v.nrm[0]), byte4n(v.nrm[1]), byte4n(v.nrm[2]), 0xFF]);
            s1.extend([byte4n(v.tan[0]), byte4n(v.tan[1]), byte4n(v.tan[2]), if v.tan[3] < 0.0 { 0x00 } else { 0xFF }]);
        }
        let n = part.verts.len() as u32;
        out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&ib_name, 1, 2, (idx.len() / 2) as u32, &idx)));
        out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vb_names[0], 0, 12, n, &s0)));
        out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vb_names[1], 0, 12, n, &s1)));
        out.extend(chunk_bytes(CHUNK_MODEL, model_payload(&part.model_name, (lo, hi), &recs)));
    }
    if let Some(r) = rig {
        out.extend(chunk_bytes(CHUNK_RIG, r));
    }
    Ok(out)
}

// ------------------------------------------------------------------------------------------
// textures

pub struct TexIn {
    pub name: String,
    /// 1 = DXT1, 3 = DXT5, 9 = DXN
    pub format: u8,
    pub mips: Vec<Rgba>,
    /// Texture.mAlphaStateUID (models: Illusion.AlphaState.None; UI icons: stock A3833FDE)
    pub alpha_state: u32,
}

fn texture_payload(name: &str, format: u8, w: u16, h: u16, mips: u8, size: u32, pos: u64, tdh: u32, alpha_state: u32) -> Vec<u8> {
    let mut p = vec![0u8; 0x1D0];
    let up = name.to_ascii_uppercase();
    res_header(&mut p, hash32(&up), TYPE_TEXTURE, &up);
    p[0x5C] = format;
    p[0x64..0x66].copy_from_slice(&w.to_le_bytes());
    p[0x66..0x68].copy_from_slice(&h.to_le_bytes());
    p[0x68] = mips;
    p[0x6A..0x6C].copy_from_slice(&1u16.to_le_bytes()); // depth
    w32(&mut p, 0x6C, alpha_state);
    wrel(&mut p, 0x70, 0x180); // TextureUser
    w32(&mut p, 0x78, size);
    w64(&mut p, 0x80, pos);
    w32(&mut p, 0xB0, tdh);
    wrel(&mut p, 0xD0, 0x1C0); // TexturePlat.mTextureUserPlat
    w32(&mut p, 0x1C0, 66); // TextureUserPlat placeholders [N]
    wf(&mut p, 0x1C4, 11.0);
    p
}

/// (perm, temp) bytes of a texture-set file. `temp_path` = game path of the .temp.bin.
pub fn build_texture_set(texs: &[TexIn], temp_path: &str) -> (Vec<u8>, Vec<u8>) {
    let tdh = texture_data_uid(temp_path);
    let mut sorted: Vec<&TexIn> = texs.iter().collect();
    sorted.sort_by_key(|t| hash32(&t.name.to_ascii_uppercase()));
    let mut data = Vec::new();
    let mut perm = Vec::new();
    for t in sorted {
        let pos = 0x10 + data.len();
        let mut img = Vec::new();
        for m in &t.mips {
            img.extend(match t.format {
                1 => bc::encode_bc1(m),
                3 => bc::encode_bc3(m),
                _ => bc::encode_bc5(m),
            });
        }
        let (w, h) = (t.mips[0].w as u16, t.mips[0].h as u16);
        perm.extend(chunk_bytes(CHUNK_TEXTURE, texture_payload(&t.name, t.format, w, h, t.mips.len() as u8, img.len() as u32, pos as u64, tdh, t.alpha_state)));
        data.extend(&img);
        data.resize(align16(data.len()), 0);
    }
    (perm, chunk_bytes(CHUNK_TEXTURE_DATA, data))
}

// ------------------------------------------------------------------------------------------
// rig

/// Copy a stock RigResource payload under a new name and ModelMap (spec sect. 8). Everything
/// else (Havok skeleton, bone guid tables, CollisionMap, inverse bind matrices) is unchanged.
pub fn rig_copy(stock: &[u8], new_name: &str, model_map: &[(u32, u32)]) -> Result<Vec<u8>, String> {
    let hs = r32(stock, 0x5C) as usize;
    let after = sd_data::rig::HAVOK_OFFSET + hs;
    let nmm = r32(stock, 0x80) as usize;
    let ncm = r32(stock, 0x90) as usize;
    for o in [0xA0, 0xB0, 0xD0, 0xE0, 0xF0] {
        if r32(stock, o) != 0 {
            return Err(format!("rig has nonzero count at {o:#x} (skins/morphs/damage markers not supported)"));
        }
    }
    let c = chunk::Chunk { offset: 0, uid: CHUNK_RIG, chunk_size: stock.len() as u32, data_size: stock.len() as u32, data_offset: 0, body: stock };
    let rig = sd_data::rig::Rig::parse(&c)?.ok_or("not a rig")?;
    let nb = rig.skeleton.bones.len();
    let expect = after + nb * 12 + nmm * 8 + ncm * 8 + nb * 64;
    if align16(expect) != stock.len() {
        return Err(format!("rig layout: expected {expect:#x} bytes, payload {:#x}", stock.len()));
    }
    if model_map.iter().any(|&(b, _)| b as usize >= nb) {
        return Err("ModelMap bone index out of range".into());
    }
    let mut p = stock[..after + nb * 12].to_vec();
    w32(&mut p, 0x18, hash32_upper(new_name));
    p[0x34..0x58].fill(0);
    let d = debug_name(new_name);
    p[0x34..0x34 + d.len()].copy_from_slice(d.as_bytes());
    w32(&mut p, 0x80, model_map.len() as u32);
    for &(b, m) in model_map {
        p.extend(b.to_le_bytes());
        p.extend(m.to_le_bytes());
    }
    let tail = after + nb * 12 + nmm * 8;
    p.extend(&stock[tail..tail + ncm * 8 + nb * 64]);
    p.resize(align16(p.len()), 0);
    Ok(p)
}

pub fn read_entry(game: &Path, arc: &str, uid: u32) -> Result<Vec<u8>, String> {
    let b = BigFile::open(game.join(arc)).map_err(|e| format!("{arc}: {e}"))?;
    let e = *b.find(uid).ok_or(format!("{uid:08X} not in {arc}"))?;
    b.read(&e).map_err(|e| e.to_string())
}

pub fn stock_rig(game: &Path, name: &str) -> Result<Vec<u8>, String> {
    let d = read_entry(game, "Characters", STOCK_PROPRIGS)?;
    let cs = chunk::walk(&d).map_err(|e| format!("PropRigs walk: {e:?}"))?;
    cs.iter()
        .find(|c| c.uid == CHUNK_RIG && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name)))
        .map(|c| c.data().to_vec())
        .ok_or(format!("rig {name} not in PropRigs.bin"))
}

// ------------------------------------------------------------------------------------------
// glb -> parts

/// glTF frame (Y up, barrel +Z) -> game prop frame (Z up, barrel -Y): (x, y, z) -> (x, -z, y).
fn rot(p: [f32; 3]) -> [f32; 3] {
    [p[0], -p[2], p[1]]
}

fn bone_index(rig: &sd_data::rig::Rig, name: &str) -> Result<usize, String> {
    rig.skeleton.bones.iter().position(|b| b.eq_ignore_ascii_case(name)).ok_or(format!("bone {name} not in rig {}", rig.name))
}

/// world -> bone-local for a rigid model-space bone matrix (column major)
fn to_bone(m: &[[f32; 4]; 4], p: [f32; 3], dir: bool) -> [f32; 3] {
    let d = if dir { p } else { [p[0] - m[3][0], p[1] - m[3][1], p[2] - m[3][2]] };
    // R^T * d (columns of m are the rotated axes)
    [0, 1, 2].map(|c| m[c][0] * d[0] + m[c][1] * d[1] + m[c][2] * d[2])
}

struct Atlas {
    size: usize,
    /// base image index -> (x0, y0, w, h, padded_cell) in texels
    regions: Vec<(usize, (usize, usize, usize, usize, bool))>,
}

impl Atlas {
    fn region(&self, img: usize) -> (usize, usize, usize, usize, bool) {
        self.regions.iter().find(|(i, _)| *i == img).map(|x| x.1).unwrap_or((0, 0, self.size, self.size, false))
    }
    fn map(&self, img: Option<usize>, uv: [f32; 2]) -> [f32; 2] {
        let (x0, y0, w, h, padded) = match img {
            Some(i) => self.region(i),
            None => (0, 0, self.size, self.size, false),
        };
        // Single full-bleed texture: preserve unclamped UVs so hardware WRAP tiling is 100% seamless.
        if !padded && x0 == 0 && y0 == 0 && w == self.size && h == self.size {
            return uv;
        }
        let s = self.size as f32;
        if padded && w > 2 && h > 2 {
            // Half-texel inset inside the padded cell so bilinear & mip filtering stays inside the wrapped gutter.
            let u = uv[0].clamp(0.0, 1.0);
            let v = uv[1].clamp(0.0, 1.0);
            return [
                (x0 as f32 + 0.5 + u * (w as f32 - 1.0)) / s,
                (y0 as f32 + 0.5 + v * (h as f32 - 1.0)) / s,
            ];
        }
        [(x0 as f32 + uv[0].clamp(0.0, 1.0) * w as f32) / s, (y0 as f32 + uv[1].clamp(0.0, 1.0) * h as f32) / s]
    }
}

pub struct Compiled {
    pub materials: Vec<MaterialIn>,
    pub parts: Vec<PartIn>,
    /// (part index, rig bone index)
    pub binding: Vec<(usize, usize)>,
    pub textures: Vec<TexIn>,
    pub report: Vec<String>,
    muzzle_target: Option<[f32; 3]>,
    alignment: [f32; 3],
}

pub struct Opts {
    pub name: String,
    pub rig_from: String,
    pub size: usize,
    pub grid_atlas: bool,
    pub nm_dx: bool,
    pub muzzle_node: Option<String>,
    pub grip_node: Option<String>,
    pub grip_point: Option<[f32; 3]>,
    pub relocate_muzzle: bool,
    /// "axis-grip" (default), "grip" or "muzzle"
    pub align: String,
    /// pistol-grip cluster of the reference (stock) body model, rig model space
    pub ref_grip: Option<[f32; 3]>,
    /// "auto" (split the cocking-handle island off the body), "none", or a glTF mesh node name
    pub bolt: String,
}

/// Centre of the pistol-grip bottom: points within 4 cm of the lowest Z, in the rear half
/// (Y above the middle of the Y range; barrel points to -Y). Same rule for ours and stock.
pub fn grip_cluster(pts: &[[f32; 3]]) -> Option<[f32; 3]> {
    let zmin = pts.iter().map(|p| p[2]).fold(f32::MAX, f32::min);
    let (ylo, yhi) = pts.iter().fold((f32::MAX, f32::MIN), |a, p| (a.0.min(p[1]), a.1.max(p[1])));
    let mid = (ylo + yhi) / 2.0;
    let g: Vec<&[f32; 3]> = pts.iter().filter(|p| p[2] < zmin + 0.04 && p[1] > mid).collect();
    (!g.is_empty()).then(|| std::array::from_fn(|k| g.iter().map(|p| p[k]).sum::<f32>() / g.len() as f32))
}

/// Grip cluster of a stock body model (e.g. SMG45001_A in Data\Props_New\SMG45001).
pub fn stock_grip(game: &Path, rig_from: &str) -> Result<[f32; 3], String> {
    use sd_data::model::{self, Buffer, Model};
    let d = read_entry(game, "Characters", sd_data::bigfile::path_uid(&format!(r"Data\Props_New\{rig_from}.perm.bin")))?;
    let cs = chunk::walk(&d).map_err(|e| format!("{e:?}"))?;
    let bufs: HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
    let m = cs.iter().filter_map(Model::parse).find(|m| m.name.eq_ignore_ascii_case(&format!("{rig_from}_A"))).ok_or("stock body model not found")?;
    let md = model::extract(&m.meshes[0], |u| bufs.get(&u))?;
    grip_cluster(&md.positions).ok_or("no grip cluster on the stock body".into())
}

pub fn compile(g: &Glb, rig: &sd_data::rig::Rig, o: &Opts) -> Result<Compiled, String> {
    let mut rep = Vec::new();
    let ms = rig.skeleton.model_space();
    let muzzle_bone = bone_index(rig, "Muzzle")?;
    let mz_game = [ms[muzzle_bone][3][0], ms[muzzle_bone][3][1], ms[muzzle_bone][3][2]];

    // part nodes: parent of each mesh node; the one closest to the root is the body
    let mesh_nodes: Vec<usize> = (0..g.nodes.len()).filter(|&i| g.nodes[i].mesh.is_some()).collect();
    if mesh_nodes.is_empty() {
        return Err("glb has no mesh nodes".into());
    }
    let depth = |mut i: usize| {
        let mut d = 0;
        while let Some(p) = g.nodes[i].parent {
            d += 1;
            i = p;
        }
        d
    };
    let body_node = *mesh_nodes.iter().min_by_key(|&&i| depth(i)).unwrap();

    // muzzle helper: named, or the mesh-less leaf with the largest +Z (barrel axis)
    let muzzle = match &o.muzzle_node {
        Some(n) => g.find(n).ok_or(format!("muzzle node {n} not found"))?,
        None => (0..g.nodes.len())
            .filter(|&i| g.nodes[i].mesh.is_none() && g.nodes[i].children.is_empty())
            .max_by(|&a, &b| g.world(a)[3][2].partial_cmp(&g.world(b)[3][2]).unwrap())
            .ok_or("no helper node for the muzzle")?,
    };
    let mw = g.world(muzzle);
    let mz = rot([mw[3][0], mw[3][1], mw[3][2]]);
    // pistol-grip reference point of the body at t = 0 (game axes)
    let bw = g.world(body_node);
    let body_pts: Vec<[f32; 3]> = g.meshes[g.nodes[body_node].mesh.unwrap()]
        .iter()
        .filter(|pr| !pr.material.and_then(|m| g.materials.get(m)).is_some_and(|m| m.alpha == AlphaMode::Blend))
        .flat_map(|pr| pr.indices.iter().map(|&i| rot(glb::xform_point(&bw, pr.positions[i as usize]))))
        .collect();
    let grip0 = if let Some(point) = o.grip_point {
        Some(rot(point))
    } else if let Some(name) = &o.grip_node {
        let node = g.find(name).ok_or_else(|| format!("grip node {name} not found"))?;
        let p = g.world(node)[3];
        Some(rot([p[0], p[1], p[2]]))
    } else {
        grip_cluster(&body_pts)
    };
    if o.align != "muzzle" && grip0.is_none() {
        return Err("no pistol-grip cluster found on the body".into());
    }
    let t_muzzle = [mz_game[0] - mz[0], mz_game[1] - mz[1], mz_game[2] - mz[2]];
    let t = match (o.align.as_str(), o.ref_grip, grip0) {
        ("muzzle", _, _) | (_, None, _) => t_muzzle,
        ("grip", Some(r), Some(grip)) => [r[0] - grip[0], r[1] - grip[1], r[2] - grip[2]],
        // barrel on the reference barrel axis (x, z from the muzzle), grip matched along it (y)
        ("axis-grip", Some(r), Some(grip)) => [t_muzzle[0], r[1] - grip[1], t_muzzle[2]],
        (a, _, _) => return Err(format!("--align {a}: use axis-grip | grip | muzzle")),
    };
    let xf = |p: [f32; 3]| {
        let r = rot(p);
        [r[0] + t[0], r[1] + t[1], r[2] + t[2]]
    };
    let mzr = xf([mw[3][0], mw[3][1], mw[3][2]]);
    rep.push(format!(
        "alignment ({}): game = R * gltf + t, R: (x, y, z) -> (x, -z, y) (glTF Y-up / barrel +Z -> game Z-up / barrel -Y), t = ({:.5}, {:.5}, {:.5})",
        if o.ref_grip.is_none() { "muzzle (no reference grip)" } else { o.align.as_str() },
        t[0], t[1], t[2]
    ));
    rep.push(format!(
        "  muzzle helper '{}' gltf ({:.4}, {:.4}, {:.4}) -> ({:.4}, {:.4}, {:.4}); rig Muzzle ({:.4}, {:.4}, {:.4}); error ({:+.4}, {:+.4}, {:+.4})",
        g.nodes[muzzle].name, mw[3][0], mw[3][1], mw[3][2], mzr[0], mzr[1], mzr[2], mz_game[0], mz_game[1], mz_game[2], mzr[0] - mz_game[0], mzr[1] - mz_game[1], mzr[2] - mz_game[2]
    ));
    if let (Some(r), Some(grip)) = (o.ref_grip, grip0) {
        let gg = [grip[0] + t[0], grip[1] + t[1], grip[2] + t[2]];
        rep.push(format!(
            "  grip reference point: ours ({:.4}, {:.4}, {:.4}), {} body ({:.4}, {:.4}, {:.4}); error ({:+.4}, {:+.4}, {:+.4}) -> hand on 'Grip R Hand' keeps the stock grip-to-hand offset up to that error",
            gg[0], gg[1], gg[2], o.rig_from, r[0], r[1], r[2], gg[0] - r[0], gg[1] - r[1], gg[2] - r[2]
        ));
    }

    // classify every mesh node
    struct P {
        node: usize,
        kind: &'static str,
        bone: usize,
        model: String,
        /// (primitive index, triangle set, include): only / all-but these triangles of that primitive
        filter: Option<(usize, std::collections::HashSet<usize>, bool)>,
    }
    let mut plist: Vec<P> = Vec::new();
    for &mn in &mesh_nodes {
        let w = g.world(mn);
        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
        for pr in &g.meshes[g.nodes[mn].mesh.unwrap()] {
            for &p in &pr.positions {
                let q = glb::xform_point(&w, p);
                for k in 0..3 {
                    lo[k] = lo[k].min(q[k]);
                    hi[k] = hi[k].max(q[k]);
                }
            }
        }
        let (kind, bone_name, model) = if mn == body_node {
            ("body", format!("{}_A", o.rig_from), format!("{}_A", o.name))
        } else if g.nodes[mn].name == o.bolt {
            ("bolt", format!("{}Bolt_A", o.rig_from), format!("{}BOLT_A", o.name))
        } else {
            // magazine: hangs below the receiver, taller (glTF Y) than long (glTF Z)
            let (ey, ez) = (hi[1] - lo[1], hi[2] - lo[2]);
            if ey > 1.5 * ez {
                ("clip", format!("{}Clip_A", o.rig_from), format!("{}CLIP_A", o.name))
            } else {
                ("bolt", format!("{}Bolt_A", o.rig_from), format!("{}BOLT_A", o.name))
            }
        };
        rep.push(format!(
            "part '{}' (parent node '{}'): gltf bbox ({:.3},{:.3},{:.3})..({:.3},{:.3},{:.3}), extent Y {:.3} vs Z {:.3} -> {kind} -> model {model} on bone {bone_name}",
            g.nodes[mn].name,
            g.nodes[mn].parent.map(|p| g.nodes[p].name.as_str()).unwrap_or("-"),
            lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], hi[1] - lo[1], hi[2] - lo[2]
        ));
        if plist.iter().any(|p| p.kind == kind) {
            return Err(format!("two mesh nodes classified as {kind}"));
        }
        plist.push(P { node: mn, kind, bone: bone_index(rig, &bone_name)?, model, filter: None });
    }
    // bolt fused into the body: split the cocking-handle island onto the bolt bone
    if o.bolt == "auto" && !plist.iter().any(|p| p.kind == "bolt") {
        match find_bolt_island(g, body_node, &mut rep) {
            Some((pi, tris)) => {
                let set: std::collections::HashSet<usize> = tris.into_iter().collect();
                if let Some(b) = plist.iter_mut().find(|p| p.kind == "body") {
                    b.filter = Some((pi, set.clone(), false));
                }
                let bone_name = format!("{}Bolt_A", o.rig_from);
                let model = format!("{}BOLT_A", o.name);
                rep.push(format!("  -> model {model} on bone {bone_name} (removed from the body mesh)"));
                plist.push(P { node: body_node, kind: "bolt", bone: bone_index(rig, &bone_name)?, model, filter: Some((pi, set, true)) });
            }
            None => rep.push("bolt: no cocking-handle island found on the body; no bolt model".into()),
        }
    } else if o.bolt == "none" {
        rep.push("bolt: --bolt none, no bolt model".into());
    }
    // stock order: moving parts (bolt, clip) before the body
    plist.sort_by_key(|p| match p.kind {
        "bolt" => 0,
        "clip" => 1,
        _ => 2,
    });

    // materials: opaque class + mask class; blend (decal overlay) primitives are dropped
    let mut used_imgs: Vec<usize> = Vec::new();
    let mut has_mask = false;
    let mut mask_double = false;
    for p in &plist {
        for (pi, pr) in g.meshes[g.nodes[p.node].mesh.unwrap()].iter().enumerate() {
            let m = pr.material.and_then(|m| g.materials.get(m));
            match m.map(|m| &m.alpha) {
                Some(AlphaMode::Blend) => {
                    rep.push(format!("dropped {} primitive {pi} (material '{}' is alpha BLEND: a decal overlay HK_SCENERY cannot draw)", g.nodes[p.node].name, m.unwrap().name));
                    continue;
                }
                Some(AlphaMode::Mask) => {
                    has_mask = true;
                    mask_double |= m.unwrap().double_sided;
                }
                _ => {}
            }
            if let Some(i) = m.and_then(|m| m.base_color_image) {
                if !used_imgs.contains(&i) {
                    used_imgs.push(i);
                }
            }
        }
    }
    let d_uid = hash32(&format!("{}_D", o.name).to_ascii_uppercase());
    let n_uid = hash32(&format!("{}_N", o.name).to_ascii_uppercase());
    let lname = o.name.to_ascii_lowercase();
    let mut materials = vec![MaterialIn { name: format!("{}|0|{}_BODY.{lname}.ufg", o.name, o.name), diffuse: d_uid, bump: n_uid, double_sided: false, matte: false }];
    if has_mask {
        materials.push(MaterialIn { name: format!("{}|1|{}_ALPHA.{lname}.ufg", o.name, o.name), diffuse: d_uid, bump: n_uid, double_sided: mask_double, matte: false });
    }

    // atlas: images by area, largest first; image k gets a column of width size >> (k+1)
    // (the last one the remaining width), height min(size, width * src aspect)
    let mut imgs: Vec<(usize, u32, u32, Vec<u8>)> = Vec::new();
    for &i in &used_imgs {
        let (w, h, px) = glb::load_png(&g.images[i].1)?;
        imgs.push((i, w, h, px));
    }
    imgs.sort_by_key(|x| std::cmp::Reverse(x.1 as u64 * x.2 as u64));
    let s = o.size;
    let mut regions = Vec::new();
    let mut x0 = 0;
    let grid = (imgs.len() as f64).sqrt().ceil() as usize;
    let grid = grid.max(1).next_power_of_two();
    if o.grid_atlas && s / grid < 4 {
        return Err("too many images for the scenery atlas size".into());
    }
    for (k, (i, w, h, _)) in imgs.iter().enumerate() {
        if o.grid_atlas {
            if imgs.len() == 1 {
                // Single texture in a grid-atlas mesh: use full atlas with hardware WRAP tiling (zero cell borders).
                regions.push((*i, (0, 0, s, s, false)));
                rep.push(format!("atlas {s}x{s}: single image '{}' {w}x{h} -> full {s}x{s} wrap", g.images[*i].0));
                continue;
            }
            let cell = s / grid;
            let pad = ((cell / 16) & !3).clamp(4, 16);
            let inner = cell.saturating_sub(pad * 2).max(4);
            let fit = inner as f32 / (*w).max(*h) as f32;
            let cw = ((*w as f32 * fit).round() as usize).clamp(4, inner) & !3;
            let ch = ((*h as f32 * fit).round() as usize).clamp(4, inner) & !3;
            let cx = cell * (k % grid) + pad;
            let cy = cell * (k / grid) + pad;
            regions.push((*i, (cx, cy, cw, ch, true)));
            rep.push(format!("atlas {s}x{s}: image '{}' {w}x{h} -> {cw}x{ch} (pad {pad}px)", g.images[*i].0));
            continue;
        }
        let cw = if k + 1 == imgs.len() { s - x0 } else { s >> (k + 1) };
        let ch = ((cw as f32 * *h as f32 / *w as f32) as usize).clamp(4, s) & !3;
        regions.push((*i, (x0, 0, cw, ch, false)));
        rep.push(format!("atlas {s}x{s}: image '{}' {w}x{h} -> region x {x0}..{} y 0..{ch}", g.images[*i].0, x0 + cw));
        x0 += cw;
    }
    let atlas = Atlas { size: s, regions };

    // geometry
    let mut parts = Vec::new();
    let mut binding = Vec::new();
    for p in &plist {
        let w = g.world(p.node);
        let bm = ms[p.bone];
        let mut verts: Vec<Vtx> = Vec::new();
        let mut meshes: Vec<MeshIn> = Vec::new();
        let mut per_mat: HashMap<usize, Vec<u32>> = HashMap::new();
        for (pi, pr) in g.meshes[g.nodes[p.node].mesh.unwrap()].iter().enumerate() {
            let gm = pr.material.and_then(|m| g.materials.get(m));
            if gm.is_some_and(|m| m.alpha == AlphaMode::Blend) {
                continue;
            }
            let idx: Vec<u32> = match &p.filter {
                Some((fpi, set, include)) if *fpi == pi => pr.indices.chunks_exact(3).enumerate().filter(|(t, _)| set.contains(t) == *include).flat_map(|(_, t)| t.to_vec()).collect(),
                Some((_, _, true)) => continue,
                _ => pr.indices.clone(),
            };
            if idx.is_empty() {
                continue;
            }
            let mat = if gm.is_some_and(|m| m.alpha == AlphaMode::Mask) { 1 } else { 0 };
            let img = gm.and_then(|m| m.base_color_image);
            let nrm = pr.normals.as_ref().ok_or(format!("{}: primitive without normals", g.nodes[p.node].name))?;
            let uv = pr.uv0.as_ref().ok_or(format!("{}: primitive without TEXCOORD_0", g.nodes[p.node].name))?;
            // wrap the primitive's UVs into the [0,1] tile around their centre, then atlas
            let sorted_unique = |ix: &[u32]| {
                let mut v = ix.to_vec();
                v.sort();
                v.dedup();
                v
            };
            let used: Vec<u32> = sorted_unique(&idx);
            // UV tile from the whole primitive, so split parts keep the body's UVs
            let (mut ulo, mut uhi, mut vlo, mut vhi) = (f32::MAX, f32::MIN, f32::MAX, f32::MIN);
            for &i in &sorted_unique(&pr.indices) {
                let q = uv[i as usize];
                ulo = ulo.min(q[0]);
                uhi = uhi.max(q[0]);
                vlo = vlo.min(q[1]);
                vhi = vhi.max(q[1]);
            }
            let (su, sv) = (((ulo + uhi) / 2.0).floor(), ((vlo + vhi) / 2.0).floor());
            let base = verts.len() as u32;
            let mut remap = HashMap::new();
            for &i in &used {
                let q = glb::xform_point(&w, pr.positions[i as usize]);
                let n = glb::xform_dir(&w, nrm[i as usize]);
                let game = xf(q);
                let gn = rot(n);
                let pos = to_bone(&bm, game, false);
                let nn = to_bone(&bm, gn, true);
                let l = (nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]).sqrt().max(1e-8);
                let uvt = atlas.map(img, [uv[i as usize][0] - su, uv[i as usize][1] - sv]);
                remap.insert(i, base + remap.len() as u32);
                verts.push(Vtx { pos, nrm: [nn[0] / l, nn[1] / l, nn[2] / l], uv: uvt, tan: [1.0, 0.0, 0.0, 1.0] });
            }
            // keep index order sorted-by-value mapping consistent with `used`
            let e = per_mat.entry(mat).or_default();
            e.extend(idx.iter().map(|i| remap[i]));
        }
        let all: Vec<u32> = per_mat.values().flatten().copied().collect();
        compute_tangents(&mut verts, &all);
        let mut keys: Vec<usize> = per_mat.keys().copied().collect();
        keys.sort();
        for k in keys {
            meshes.push(MeshIn { material: k, indices: per_mat.remove(&k).unwrap() });
        }
        rep.push(format!(
            "model {} on bone {} ({}): {} vertices, meshes {:?}",
            p.model,
            p.bone,
            rig.skeleton.bones[p.bone],
            verts.len(),
            meshes.iter().map(|m| format!("{}:{} tris", materials[m.material].name, m.indices.len() / 3)).collect::<Vec<_>>()
        ));
        binding.push((parts.len(), p.bone));
        parts.push(PartIn { model_name: p.model.clone(), verts, meshes });
    }

    // textures — initialize background to the mean color of image 0 (never mid-gray 128 on snow!)
    let bg_color = if let Some((_, w0, h0, px0)) = imgs.first() {
        let count = (*w0 as u64 * *h0 as u64).max(1);
        let (mut sr, mut sg, mut sb) = (0u64, 0u64, 0u64);
        for c in px0.chunks_exact(4) {
            sr += c[0] as u64;
            sg += c[1] as u64;
            sb += c[2] as u64;
        }
        [(sr / count) as u8, (sg / count) as u8, (sb / count) as u8, 255]
    } else {
        [128, 128, 128, 255]
    };
    let mut d_img = Rgba::new(s, s, bg_color);
    let mut n_img = Rgba::new(s, s, [128, 128, 255, 255]);
    let cell_sz = if o.grid_atlas && imgs.len() > 1 { s / grid } else { s };
    for (k, (i, w, h, px)) in imgs.iter().enumerate() {
        let (x0, y0, cw, ch, padded) = atlas.region(*i);
        let src = Rgba { w: *w as usize, h: *h as usize, px: px.clone() };
        let dd = src.resized(cw, ch);
        // keep alpha only where a MASK material uses the image (opaque atlases carry other
        // data in alpha, e.g. occumed_main01: 13% < 128)
        let masked = g.materials.iter().any(|m| m.alpha == AlphaMode::Mask && m.base_color_image == Some(*i));
        if padded {
            let cell_x0 = cell_sz * (k % grid);
            let cell_y0 = cell_sz * (k / grid);
            for gy in 0..cell_sz {
                let sy = ((gy as isize - (y0 - cell_y0) as isize).rem_euclid(ch as isize)) as usize;
                for gx in 0..cell_sz {
                    let sx = ((gx as isize - (x0 - cell_x0) as isize).rem_euclid(cw as isize)) as usize;
                    let mut c = dd.get(sx, sy);
                    if !masked {
                        c[3] = 255;
                    }
                    d_img.set(cell_x0 + gx, cell_y0 + gy, c);
                }
            }
        } else {
            for y in 0..ch {
                for x in 0..cw {
                    let mut c = dd.get(x, y);
                    if !masked {
                        c[3] = 255;
                    }
                    d_img.set(x0 + x, y0 + y, c);
                }
            }
        }
        let nm = g.materials.iter().find(|m| m.base_color_image == Some(*i) && m.normal_image.is_some()).and_then(|m| m.normal_image);
        if let Some(ni) = nm {
            let (nw, nh, npx) = glb::load_png(&g.images[ni].1)?;
            let nd = Rgba { w: nw as usize, h: nh as usize, px: npx }.resized(cw, ch);
            if padded {
                let cell_x0 = cell_sz * (k % grid);
                let cell_y0 = cell_sz * (k / grid);
                for gy in 0..cell_sz {
                    let sy = ((gy as isize - (y0 - cell_y0) as isize).rem_euclid(ch as isize)) as usize;
                    for gx in 0..cell_sz {
                        let sx = ((gx as isize - (x0 - cell_x0) as isize).rem_euclid(cw as isize)) as usize;
                        let mut c = nd.get(sx, sy);
                        if !o.nm_dx {
                            c[1] = 255 - c[1];
                        }
                        c[3] = 255;
                        n_img.set(cell_x0 + gx, cell_y0 + gy, c);
                    }
                }
            } else {
                for y in 0..ch {
                    for x in 0..cw {
                        let mut c = nd.get(x, y);
                        if !o.nm_dx {
                            c[1] = 255 - c[1]; // glTF (+Y up) -> game (green = +dP/dv)
                        }
                        c[3] = 255;
                        n_img.set(x0 + x, y0 + y, c);
                    }
                }
            }
            rep.push(format!("normal map '{}' -> same region{}", g.images[ni].0, if o.nm_dx { "" } else { " (green inverted: glTF OpenGL convention -> game)" }));
        }
    }
    let textures = vec![
        TexIn { name: format!("{}_D", o.name).to_ascii_uppercase(), format: 1, mips: bc::colour_mips(&d_img), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{}_N", o.name).to_ascii_uppercase(), format: 9, mips: bc::normal_mips(&n_img), alpha_state: ALPHA_NONE },
    ];
    let muzzle_target = (o.relocate_muzzle || o.grip_node.is_some()).then_some(mzr);
    Ok(Compiled { materials, parts, binding, textures, report: rep, muzzle_target, alignment: t })
}

// ------------------------------------------------------------------------------------------
// command

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

pub fn out_file(out: &Path, game_path: &str) -> PathBuf {
    let mut p = out.to_path_buf();
    for c in game_path.split(['\\', '/']).filter(|c| !c.is_empty()) {
        p.push(c);
    }
    p
}

// Some source meshes split fixed accessories across separate draw nodes. Bake those
// transforms into the weapon body so the donor rig cannot animate the accessories.
fn merge_rigid_parts(g: &mut glb::Glb) {
    let mut body = Vec::new();
    for i in 0..g.nodes.len() {
        let Some(mesh) = g.nodes[i].mesh.take() else { continue };
        let world = g.world(i);
        for part in &g.meshes[mesh] {
            let mut part = part.clone();
            for position in &mut part.positions {
                *position = glb::xform_point(&world, *position);
            }
            if let Some(normals) = &mut part.normals {
                for normal in normals {
                    *normal = glb::xform_dir(&world, *normal);
                }
            }
            body.push(part);
        }
    }
    if body.is_empty() { return; }
    g.nodes.push(glb::Node {
        name: "RigidWeapon".into(),
        parent: None,
        children: Vec::new(),
        mesh: Some(g.meshes.len()),
        local: sd_data::havok::trs([0.0; 3], [0.0, 0.0, 0.0, 1.0], [1.0; 3]),
    });
    g.meshes.push(body);
}

pub fn cmd(args: &[String], game_default: &str) -> Result<(), String> {
    let glb_path = PathBuf::from(args.iter().find(|a| !a.starts_with("--") && args.iter().position(|x| x == *a).is_some_and(|i| i == 0 || !args[i - 1].starts_with("--"))).ok_or("weapon-model: missing <in.glb>")?);
    let name = arg(args, "--name").ok_or("missing --name")?;
    let path = arg(args, "--path").ok_or("missing --path")?;
    let rig_from = arg(args, "--rig-from").unwrap_or_else(|| "SMG45001".into());
    let out = PathBuf::from(arg(args, "--out").ok_or("missing --out")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let size: usize = arg(args, "--size").map(|s| s.parse().map_err(|_| "bad --size")).transpose()?.unwrap_or(1024);
    if !(64..=2048).contains(&size) || !size.is_power_of_two() {
        return Err("--size must be a power of two in 64..2048".into());
    }
    if !path.to_ascii_lowercase().starts_with("data\\mods\\") {
        return Err("--path must be under Data\\Mods\\ (additive rule)".into());
    }
    if name.len() > 20 || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') {
        return Err("--name: up to 20 chars [A-Za-z0-9_]".into());
    }
    let ref_grip = stock_grip(&game, &rig_from).map_err(|e| eprintln!("warning: reference grip: {e}; aligning on the muzzle")).ok();
    let opts = Opts {
        name: name.clone(),
        rig_from: rig_from.clone(),
        size,
        grid_atlas: args.iter().any(|a| a == "--grid-atlas"),
        nm_dx: args.iter().any(|a| a == "--nm-dx"),
        muzzle_node: arg(args, "--muzzle-node"),
        grip_node: arg(args, "--grip-node"),
        grip_point: arg(args, "--grip-point").map(|value| {
            let values = value.split(',').map(str::parse::<f32>).collect::<Result<Vec<_>, _>>()
                .map_err(|_| "invalid --grip-point coordinates")?;
            let point: [f32; 3] = values.try_into().map_err(|_| "--grip-point requires three coordinates")?;
            if point.iter().any(|value| !value.is_finite()) {
                return Err("invalid --grip-point coordinates");
            }
            Ok(point)
        }).transpose()?,
        relocate_muzzle: args.iter().any(|a| a == "--relocate-muzzle"),
        align: arg(args, "--align").unwrap_or_else(|| "axis-grip".into()),
        ref_grip,
        bolt: arg(args, "--bolt").unwrap_or_else(|| "auto".into()),
    };

    let mut g = glb::load(&glb_path)?;
    if args.iter().any(|a| a == "--rigid") {
        merge_rigid_parts(&mut g);
    }
    let (stock_rig_payload, rig) = load_rig(&game, &rig_from)?;
    let mut comp = compile(&g, &rig, &opts)?;
    if args.iter().any(|a| a == "--matte") {
        for material in &mut comp.materials {
            material.matte = true;
        }
    }
    for l in &comp.report {
        println!("{l}");
    }
    if let Some(bp) = comp.parts.iter().position(|p| p.model_name.ends_with("BOLT_A")) {
        let bone = comp.binding.iter().find(|b| b.0 == bp).unwrap().1;
        // stock weapon-object clips (Animation file uids from the port's names index):
        // D0B9E6BA = SMG_Fire_Object / AssaultShoot_Object / ..., 7B2ECCDE = SMG_Reload_Object, SMG30*_Object
        println!("stock animation travel of bone {} ({}):", bone, rig.skeleton.bones[bone]);
        for l in bone_travel(&game, &rig, bone, &[0xD0B9_E6BA, 0x7B2E_CCDE]) {
            println!("  {l}");
        }
        let v = &comp.parts[bp].verts;
        let (lo, hi) = v.iter().fold((f32::MAX, f32::MIN), |a, x| (a.0.min(x.pos[1]), a.1.max(x.pos[1])));
        println!("  our bolt handle spans y {lo:.4}..{hi:.4} in the bolt bone's space ({} vertices)", v.len());
    }
    let gun = assemble(&path, &name, &rig_from, &stock_rig_payload, &rig, &comp)?;

    // optional magazine prop (the clip held / dropped during reload)
    let alignment = comp.alignment;
    let mut sets = vec![(gun, comp, rig_from.clone(), STOCK_GUN)];
    if let Some(mag) = arg(args, "--magazine") {
        let mag_rig_from = arg(args, "--magazine-rig-from").unwrap_or_else(|| "SMG45Clip001".into());
        if mag.len() > 16 || !mag.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') {
            return Err("--magazine: up to 16 chars [A-Za-z0-9_]".into());
        }
        let dir = path.rsplit_once(['\\', '/']).map(|x| x.0).unwrap_or("");
        let mag_path = format!("{dir}\\{mag}");
        let mag_name = format!("{mag}001");
        let (mrig_payload, mrig) = load_rig(&game, &mag_rig_from)?;
        let mcomp = magazine(&sets[0].1, &mrig, &mag_rig_from, &mag_name, &rig_from)?;
        for l in &mcomp.report {
            println!("{l}");
        }
        let m = assemble(&mag_path, &mag_name, &mag_rig_from, &mrig_payload, &mrig, &mcomp)?;
        sets.push((m, mcomp, mag_rig_from, STOCK_MAG));
    }

    let all: Vec<(String, Vec<u8>)> = sets.iter().flat_map(|s| s.0.clone()).collect();
    collision_check(&game, &all)?;
    for (gp, d) in &all {
        let f = out_file(&out, gp);
        std::fs::create_dir_all(f.parent().unwrap()).map_err(|e| e.to_string())?;
        std::fs::write(&f, d).map_err(|e| format!("{}: {e}", f.display()))?;
        println!("wrote {} ({} bytes) uid {:08X}", f.display(), d.len(), sd_data::bigfile::path_uid(gp));
    }
    let mut failed = Vec::new();
    for (files, comp, rf, stock) in &sets {
        println!("verify {}:", files[0].0);
        if let Err(e) = validate(&game, files, comp, rf, stock) {
            failed.push(format!("{}: {e}", files[0].0));
        }
    }
    if failed.is_empty() {
        if let Some(file) = arg(args, "--alignment-out") {
            let [x, y, z] = alignment;
            std::fs::write(&file, format!("{x},{y},{z}\n")).map_err(|e| format!("{file}: {e}"))?;
        }
        println!("WEAPON_MODEL_VERIFY PASSED ({} file sets)", sets.len());
        Ok(())
    } else {
        Err(failed.join("; "))
    }
}

/// Stock structures one output set is compared with.
pub struct StockRef {
    pub model_file: u32,
    pub ts_file: u32,
    /// stock material whose parameter table ours mirrors (in `material_file`)
    pub material_file: u32,
    pub material_prefix: &'static str,
}
pub const STOCK_GUN: StockRef = StockRef { model_file: STOCK_SMG45001_PERM, ts_file: STOCK_SMG45001_TS001_PERM, material_file: STOCK_SMG45001_PERM, material_prefix: "SMG45001|0|" };
/// SMG45Clip001 (Characters 37ECF3E5 / ts B3970DF3); its materials have no texBump, so the
/// material table is compared with the gun body's (ours carries the normal map).
pub const STOCK_MAG: StockRef = StockRef { model_file: 0x37EC_F3E5, ts_file: 0xB397_0DF3, material_file: STOCK_SMG45001_PERM, material_prefix: "SMG45001|0|" };

pub fn load_rig(game: &Path, name: &str) -> Result<(Vec<u8>, sd_data::rig::Rig), String> {
    let p = stock_rig(game, name)?;
    let c = chunk::Chunk { offset: 0, uid: CHUNK_RIG, chunk_size: p.len() as u32, data_size: p.len() as u32, data_offset: 0, body: &p };
    let rig = sd_data::rig::Rig::parse(&c)?.ok_or("bad stock rig")?;
    Ok((p, rig))
}

// Only a leaf may move without affecting an animated part's bind transform.
fn relocate_muzzle(payload: &mut [u8], rig: &sd_data::rig::Rig, target: [f32; 3]) -> Result<(), String> {
    let skeleton = &rig.skeleton;
    let bone = bone_index(rig, "Muzzle")?;
    if skeleton.parents.iter().any(|&parent| parent == bone as i16) {
        return Err("Muzzle has child bones".into());
    }
    let matrices = skeleton.model_space();
    let parent = skeleton.parents[bone];
    let local = if parent >= 0 { to_bone(&matrices[parent as usize], target, false) } else { target };
    let pose = crate::vehicle::refpose_offset(payload)? + bone * 48;
    let tail = sd_data::rig::HAVOK_OFFSET + r32(payload, 0x5C) as usize
        + skeleton.bones.len() * 12 + (r32(payload, 0x80) + r32(payload, 0x90)) as usize * 8;
    let inverse = tail + bone * 64 + 48;
    let inverse_origin = to_bone(&matrices[bone], target, true);
    for axis in 0..3 {
        w32(payload, pose + axis * 4, local[axis].to_bits());
        w32(payload, inverse + axis * 4, (-inverse_origin[axis]).to_bits());
    }
    Ok(())
}

/// The four files of one model set (model perm/temp + texture set perm/temp).
pub fn assemble(path: &str, name: &str, rig_from: &str, stock_rig_payload: &[u8], rig: &sd_data::rig::Rig, comp: &Compiled) -> Result<Vec<(String, Vec<u8>)>, String> {
    let mut mm: Vec<(u32, u32)> = comp.binding.iter().map(|&(pi, b)| (b as u32, hash32_upper(&comp.parts[pi].model_name))).collect();
    mm.sort();
    let mut rig_payload = rig_copy(stock_rig_payload, name, &mm)?;
    if let Some(target) = comp.muzzle_target {
        relocate_muzzle(&mut rig_payload, rig, target)?;
    }
    println!("rig {name}: copy of {rig_from}, ModelMap {:?}", mm.iter().map(|(b, m)| format!("{{{b} {}, {m:08X}}}", rig.skeleton.bones[*b as usize])).collect::<Vec<_>>());
    let perm = build_model_file(&comp.materials, &comp.parts, Some(rig_payload))?;
    let ts_temp_path = format!("{path}_ts001.temp.bin");
    let (ts_perm, ts_temp) = build_texture_set(&comp.textures, &ts_temp_path);
    Ok(vec![(format!("{path}.perm.bin"), perm), (format!("{path}.temp.bin"), Vec::new()), (format!("{path}_ts001.perm.bin"), ts_perm), (ts_temp_path, ts_temp)])
}

/// Magazine prop from the gun's clip part. Stock pairing [N]: SMG45CLIP001_A (prop) has the
/// same geometry bounds as SMG45001CLIP_A (gun part) in its own bone space, i.e. the prop's
/// `<rig>_A` bone space == the gun's clip-bone space, and the prop rig's Grip L Hand / Grip R
/// Hand are authored against that. So our clip vertices are re-expressed from the gun clip bone
/// into the prop's `<rig>_A` bone (identity at the origin for SMG45Clip001), shape unchanged.
/// Own texture set: the gun atlas resampled to 256x256 (same UVs), so a dropped magazine keeps
/// its textures even when the gun's set is unloaded (stock does the same: SMG45Clip001_ts001).
pub fn magazine(gun: &Compiled, mrig: &sd_data::rig::Rig, mag_rig_from: &str, mag_name: &str, gun_rig_from: &str) -> Result<Compiled, String> {
    let ci = gun.parts.iter().position(|p| p.model_name.ends_with("CLIP_A")).ok_or("the gun has no clip part to make a magazine from")?;
    let src = &gun.parts[ci];
    let bone = bone_index(mrig, &format!("{mag_rig_from}_A"))?;
    let bm = mrig.skeleton.model_space()[bone];
    let model = format!("{}_A", mag_name.to_ascii_uppercase());
    let mut verts = src.verts.clone();
    for v in &mut verts {
        v.pos = to_bone(&bm, v.pos, false);
        v.nrm = to_bone(&bm, v.nrm, true);
        let t = to_bone(&bm, [v.tan[0], v.tan[1], v.tan[2]], true);
        v.tan = [t[0], t[1], t[2], v.tan[3]];
    }
    let up = mag_name.to_ascii_uppercase();
    let low = mag_name.to_ascii_lowercase();
    let (d, n) = (hash32(&format!("{up}_D")), hash32(&format!("{up}_N")));
    let materials: Vec<MaterialIn> = gun
        .materials
        .iter()
        .enumerate()
        .map(|(i, m)| MaterialIn { name: format!("{up}|{i}|{up}_{}.{low}.ufg", if i == 0 { "BODY" } else { "ALPHA" }), diffuse: d, bump: n, double_sided: m.double_sided, matte: m.matte })
        .collect();
    let pick = |t: &TexIn| t.mips.iter().find(|m| m.w <= 256).cloned().unwrap_or_else(|| t.mips.last().unwrap().clone());
    let textures = vec![
        TexIn { name: format!("{up}_D"), format: 1, mips: bc::colour_mips(&pick(&gun.textures[0])), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{up}_N"), format: 9, mips: bc::normal_mips(&pick(&gun.textures[1])), alpha_state: ALPHA_NONE },
    ];
    let (lo, hi) = verts.iter().fold(([f32::MAX; 3], [f32::MIN; 3]), |(mut lo, mut hi), v| {
        for k in 0..3 {
            lo[k] = lo[k].min(v.pos[k]);
            hi[k] = hi[k].max(v.pos[k]);
        }
        (lo, hi)
    });
    let report = vec![
        format!(
            "magazine {model}: {} vertices / {} tris = gun part {} (clip-bone space of {gun_rig_from}) re-expressed in bone {} ({}) of {mag_rig_from}; textures {up}_D/_N {}x{} (gun atlas resampled, same UVs)",
            verts.len(),
            src.meshes.iter().map(|m| m.indices.len() / 3).sum::<usize>(),
            src.model_name,
            bone,
            mrig.skeleton.bones[bone],
            textures[0].mips[0].w,
            textures[0].mips[0].h
        ),
        format!("  bounds ({:.4},{:.4},{:.4})..({:.4},{:.4},{:.4})", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]),
    ];
    Ok(Compiled { materials, parts: vec![PartIn { model_name: model, verts, meshes: src.meshes.clone() }], binding: vec![(0, bone)], textures, report, muzzle_target: None, alignment: [0.0; 3] })
}

/// Every archive entry uid and every resource uid we produce must be new.
pub fn collision_check(game: &Path, files: &[(String, Vec<u8>)]) -> Result<(), String> {
    let stock_entries = crate::stock_uids(game);
    if stock_entries.is_empty() {
        return Err("no stock archives found (needed for the additive check)".into());
    }
    let stock = crate::stockres::load(game)?;
    let mut bad = 0;
    let mut n = 0;
    let mut ours: HashMap<(u32, u32), String> = HashMap::new();
    for (gp, d) in files {
        let u = sd_data::bigfile::path_uid(gp);
        n += 1;
        if let Some(a) = stock_entries.get(&u) {
            eprintln!("CLASH archive entry {u:08X} {gp} exists in stock {a}");
            bad += 1;
        }
        for c in chunk::walk(d).map_err(|e| format!("{gp}: {e:?}"))? {
            if c.uid == CHUNK_TEXTURE_DATA {
                continue;
            }
            let uid = c.resource_uid().unwrap_or(0);
            n += 1;
            if let Some(o) = ours.insert((c.uid, uid), gp.clone()) {
                eprintln!("CLASH resource {uid:08X} produced twice ({o} and {gp})");
                bad += 1;
            }
            let (same, any) = stock.check(c.uid, uid);
            if same {
                eprintln!("CLASH resource {uid:08X} '{}' (chunk {:08X}) already exists in stock", c.resource_name().unwrap_or(""), c.uid);
                bad += 1;
            } else if let Some((t, a)) = any {
                eprintln!("note: resource {uid:08X} '{}' equals a stock uid of another type ({t:08X} in {a}); different inventory, allowed", c.resource_name().unwrap_or(""));
            }
            if c.uid == CHUNK_TEXTURE {
                let tdh = r32(c.data(), 0xB0);
                n += 1;
                if stock.check(crate::stockres::TEXTURE_FILE, tdh).0 {
                    eprintln!("CLASH texture file uid {tdh:08X} already used by a stock texture set");
                    bad += 1;
                }
            }
        }
    }
    if bad > 0 {
        return Err(format!("additive check failed: {bad} stock uid clash(es)"));
    }
    println!("collision check: {n} uids ({} archive entries + resources + texture-file uids), none in the stock install, none produced twice", files.len());
    Ok(())
}

// ------------------------------------------------------------------------------------------
// validation: read back with sd-data and compare with the stock SMG45001 structures

fn kinds(d: &[u8]) -> Result<Vec<(u32, Vec<u8>, String)>, String> {
    Ok(chunk::walk(d).map_err(|e| format!("{e:?}"))?.iter().map(|c| (c.uid, c.data().to_vec(), c.resource_name().unwrap_or("").to_string())).collect())
}

fn diff(a: &[u8], b: &[u8]) -> Vec<usize> {
    (0..a.len().min(b.len())).filter(|&i| a[i] != b[i]).collect()
}

/// zero the per-instance fields of a payload so layouts can be compared byte for byte
fn norm(kind: u32, p: &[u8]) -> Vec<u8> {
    let mut q = p.to_vec();
    q[0x18..0x1C].fill(0);
    q[0x34..0x58].fill(0);
    match kind {
        CHUNK_BUFFER => {
            q[0x58] = 0;
            q[0x5C..0x60].fill(0);
            q[0x68..0x70].fill(0);
            q.truncate(0x130);
        }
        CHUNK_MODEL => {
            q[0x58..0x74].fill(0);
            q[0xC0..0xC4].fill(0);
            q[0x150..0x158].fill(0);
            q.truncate(0x160);
        }
        CHUNK_TEXTURE => {
            q[0x5C] = 0;
            q[0x64..0x6A].fill(0);
            q[0x78..0x7C].fill(0);
            q[0x80..0x88].fill(0);
            q[0xB0..0xB4].fill(0);
        }
        _ => {}
    }
    q
}

fn mesh_records(p: &[u8]) -> Vec<Vec<u8>> {
    let n = r32(p, 0xC0) as usize;
    (0..n)
        .map(|i| {
            let slot = 0x160 + 8 * i;
            let at = (slot as i64 + i64::from_le_bytes(p[slot..slot + 8].try_into().unwrap())) as usize;
            let mut m = p[at..at + 0x110].to_vec();
            for h in 0..7 {
                m[h * 0x20 + 0x18..h * 0x20 + 0x1C].fill(0);
            }
            m[0xE4..0xEC].fill(0);
            m
        })
        .collect()
}

pub fn validate(game: &Path, files: &[(String, Vec<u8>)], comp: &Compiled, rig_from: &str, sref: &StockRef) -> Result<(), String> {
    use sd_data::material::Material;
    use sd_data::model::{self, Buffer, Model};
    use sd_data::texture::Texture;
    let mut fails: Vec<String> = Vec::new();
    let mut ok = |cond: bool, what: String| {
        if cond {
            println!("  ok   {what}");
        } else {
            println!("  FAIL {what}");
            fails.push(what);
        }
    };
    let perm = &files[0].1;
    let ts_perm = &files[2].1;
    let ts_temp = &files[3].1;
    ok(files[1].1.is_empty(), "model temp.bin is empty (stock: 0-byte entry)".into());

    // --- read back with the sd-data readers
    let cs = chunk::walk(perm).map_err(|e| format!("our perm: {e:?}"))?;
    ok(cs.iter().all(|c| c.offset % 16 == 0 && c.data_offset == 0 && c.chunk_size % 16 == 0 && c.data_size == c.chunk_size), "perm: chunks 16-aligned, data_offset 0, data_size == chunk_size".into());
    let bufs: HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
    let mats: HashMap<u32, Material> = cs.iter().filter_map(Material::parse).map(|m| (m.name_uid, m)).collect();
    for (pi, part) in comp.parts.iter().enumerate() {
        let m = cs.iter().filter_map(Model::parse).find(|m| m.name == part.model_name);
        ok(m.is_some(), format!("Model::parse finds {}", part.model_name));
        let Some(m) = m else { continue };
        ok(m.name_uid == hash32_upper(&part.model_name), format!("{} uid {:08X} = hash32_upper(name)", m.name, m.name_uid));
        ok(m.meshes.len() == part.meshes.len(), format!("{}: {} meshes", m.name, m.meshes.len()));
        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
        for v in &part.verts {
            for k in 0..3 {
                lo[k] = lo[k].min(v.pos[k]);
                hi[k] = hi[k].max(v.pos[k]);
            }
        }
        ok(m.aabb_min == lo && m.aabb_max == hi, format!("{}: AABB exact ({:?}..{:?})", m.name, m.aabb_min, m.aabb_max));
        let mut tris = 0;
        for (mi, mesh) in m.meshes.iter().enumerate() {
            ok(mesh.vdecl_uid == VDECL_UVNT && mesh.prim_type == 3, format!("{} mesh {mi}: UVNT, triangle list", m.name));
            ok(mats.contains_key(&mesh.material_uid), format!("{} mesh {mi}: material {:08X} present", m.name, mesh.material_uid));
            match model::extract(mesh, |u| bufs.get(&u)) {
                Ok(md) => {
                    let want = &part.meshes[mi].indices;
                    ok(md.indices == *want, format!("{} mesh {mi}: {} indices round-trip", m.name, md.indices.len()));
                    let perr = md.positions.iter().zip(&part.verts).map(|(a, b)| (0..3).map(|k| (a[k] - b.pos[k]).abs()).fold(0f32, f32::max)).fold(0f32, f32::max);
                    ok(md.positions.len() == part.verts.len() && perr == 0.0, format!("{} mesh {mi}: {} positions bit-exact", m.name, md.positions.len()));
                    let nerr = md.normals.as_ref().map(|n| n.iter().zip(&part.verts).map(|(a, b)| (0..3).map(|k| (a[k] - b.nrm[k]).abs()).fold(0f32, f32::max)).fold(0f32, f32::max)).unwrap_or(9.0);
                    ok(nerr < 0.02, format!("{} mesh {mi}: normals within {nerr:.4}", m.name));
                    let uerr = md.uv0.as_ref().map(|n| n.iter().zip(&part.verts).map(|(a, b)| (a[0] - b.uv[0]).abs().max((a[1] - b.uv[1]).abs())).fold(0f32, f32::max)).unwrap_or(9.0);
                    ok(uerr < 1e-3, format!("{} mesh {mi}: uv within {uerr:.5}", m.name));
                    ok(md.tangents.is_some(), format!("{} mesh {mi}: tangents present", m.name));
                }
                Err(e) => ok(false, format!("{} mesh {mi}: extract failed: {e}", m.name)),
            }
            tris += mesh.num_prims;
        }
        ok(m.num_prims == tris, format!("{}: NumPrims {} = sum of meshes", m.name, m.num_prims));
        let _ = pi;
    }
    for (_, m) in &mats {
        ok(m.texture("texDiffuse") == Some(comp.materials[0].diffuse) && m.texture("texBump") == Some(comp.materials[0].bump), format!("material {}: texDiffuse/texBump -> {}_D / _N directly", m.name, comp.textures[0].name.trim_end_matches("_D")));
    }
    // rig
    let rig_c = cs.iter().find(|c| c.uid == CHUNK_RIG);
    ok(rig_c.is_some(), "perm: RigResource chunk present (last)".into());
    let stock_rig_p = stock_rig(game, rig_from)?;
    if let Some(rc) = rig_c {
        match sd_data::rig::Rig::parse(rc) {
            Ok(Some(r)) => {
                let sc = chunk::Chunk { offset: 0, uid: CHUNK_RIG, chunk_size: stock_rig_p.len() as u32, data_size: stock_rig_p.len() as u32, data_offset: 0, body: &stock_rig_p };
                let sr = sd_data::rig::Rig::parse(&sc)?.unwrap();
                if let Some(target) = comp.muzzle_target {
                    let bone = bone_index(&r, "Muzzle")?;
                    let matrices = r.skeleton.model_space();
                    let position = matrices[bone][3];
                    ok((0..3).all(|axis| (position[axis] - target[axis]).abs() < 0.0001),
                        format!("rig muzzle at model barrel tip [{:.3}, {:.3}, {:.3}]", position[0], position[1], position[2]));
                }
                ok(r.skeleton.bones == sr.skeleton.bones && r.skeleton.parents == sr.skeleton.parents && (comp.muzzle_target.is_some() || r.skeleton.ref_pose == sr.skeleton.ref_pose), format!("Rig::parse {}: {} bones, hierarchy matches {rig_from}", r.name, r.skeleton.bones.len()));
                let p = rc.data();
                let after = sd_data::rig::HAVOK_OFFSET + r32(p, 0x5C) as usize;
                let nb = r.skeleton.bones.len();
                let nmm = r32(p, 0x80) as usize;
                let mm_at = after + nb * 12;
                let mm: Vec<(u32, u32)> = (0..nmm).map(|i| (r32(p, mm_at + i * 8), r32(p, mm_at + i * 8 + 4))).collect();
                let models: HashMap<u32, String> = cs.iter().filter_map(Model::parse).map(|m| (m.name_uid, m.name)).collect();
                ok(mm.iter().all(|(_, u)| models.contains_key(u)), format!("ModelMap {:?} -> models in this file", mm.iter().map(|(b, u)| format!("{} -> {}", r.skeleton.bones[*b as usize], models.get(u).cloned().unwrap_or("?".into()))).collect::<Vec<_>>()));
                // byte compare with the stock rig outside name/uid/ModelMap
                let mut stock_rig_p = stock_rig_p;
                if let Some(target) = comp.muzzle_target {
                    relocate_muzzle(&mut stock_rig_p, &sr, target)?;
                }
                let snmm = r32(&stock_rig_p, 0x80) as usize;
                let same_head = diff(&p[..0x80], &stock_rig_p[..0x80]).iter().all(|&i| (0x18..0x1C).contains(&i) || (0x34..0x58).contains(&i));
                let same_mid = p[0x84..mm_at] == stock_rig_p[0x84..mm_at];
                let tail_len = r32(p, 0x90) as usize * 8 + nb * 64;
                let same_tail = p[mm_at + nmm * 8..mm_at + nmm * 8 + tail_len] == stock_rig_p[mm_at + snmm * 8..mm_at + snmm * 8 + tail_len];
                ok(same_head && same_mid && same_tail, format!("rig bytes == stock {rig_from} except uid, debug name, ModelMap count/entries"));
            }
            Ok(None) => ok(false, "rig chunk not parsed".into()),
            Err(e) => ok(false, format!("rig havok parse: {e}")),
        }
    }

    // textures
    let tcs = chunk::walk(ts_perm).map_err(|e| format!("ts perm: {e:?}"))?;
    let texs: Vec<Texture> = tcs.iter().filter_map(Texture::parse).collect();
    ok(texs.len() == comp.textures.len() && texs.windows(2).all(|w| w[0].name_uid < w[1].name_uid), format!("texture set: {} textures sorted by uid", texs.len()));
    let tdc = chunk::walk(ts_temp).map_err(|e| format!("ts temp: {e:?}"))?;
    ok(tdc.len() == 1 && tdc[0].uid == CHUNK_TEXTURE_DATA, "texture temp: one TextureData chunk".into());
    let tdh = texture_data_uid(&files[3].0);
    for t in &texs {
        ok(t.expected_size() == Some(t.image_size as u64) && t.image_pos % 16 == 0, format!("{}: fmt {:?} {}x{} {} mips, size {:#x} = full chain, pos {:#x}", t.name, t.format, t.width, t.height, t.mips, t.image_size, t.image_pos));
        ok(r32(tcs.iter().find(|c| c.resource_uid() == Some(t.name_uid)).unwrap().data(), 0xB0) == tdh, format!("{}: TextureDataHandle uid {tdh:08X}", t.name));
        match t.decode_mips(ts_temp) {
            Ok(m) => ok(m.len() == t.mips as usize, format!("{}: decode_mips {} levels", t.name, m.len())),
            Err(e) => ok(false, format!("{}: decode failed: {e}", t.name)),
        }
    }
    ok(sd_data::texture::temp_span(&texs) == ts_temp.len() as u64, format!("temp size {:#x} = texture span", ts_temp.len()));

    // --- structural comparison with the stock SMG45001 files
    let stock = kinds(&read_entry(game, "Characters", sref.model_file)?)?;
    let stock_mats = kinds(&read_entry(game, "Characters", sref.material_file)?)?;
    let ours = kinds(perm)?;
    let seq = |v: &[(u32, Vec<u8>, String)]| -> String {
        v.iter()
            .map(|(u, _, _)| match *u {
                CHUNK_MATERIAL => 'M',
                CHUNK_BUFFER => 'B',
                CHUNK_MODEL => 'm',
                CHUNK_RIG => 'R',
                _ => '?',
            })
            .collect()
    };
    let (ss, os) = (seq(&stock), seq(&ours));
    let shape = |s: &str| -> bool {
        // M+ then (B B+ m)+ [R]
        let s = s.trim_end_matches('R');
        let m = s.trim_start_matches('M');
        m.len() < s.len() && !m.is_empty() && m.split_inclusive('m').all(|g| g.ends_with('m') && g.len() >= 3 && g[..g.len() - 1].chars().all(|c| c == 'B'))
    };
    ok(shape(&ss) && shape(&os), format!("chunk order: stock {ss}, ours {os} (materials, then IndexBuffer+VertexBuffers+Model per part, rig appended)"));
    let st_buf = stock.iter().find(|c| c.0 == CHUNK_BUFFER && c.2.ends_with(".IndexBuffer")).ok_or("no stock index buffer")?;
    let st_vb = stock.iter().find(|c| c.0 == CHUNK_BUFFER && c.2.ends_with(".1.0")).ok_or("no stock vertex buffer")?;
    for (u, p, n) in &ours {
        match *u {
            CHUNK_BUFFER => {
                let s = if n.ends_with(".IndexBuffer") { st_buf } else { st_vb };
                let d = diff(&norm(*u, p), &norm(*u, &s.1));
                ok(d.is_empty(), format!("buffer {n}: header/plat/user bytes 0x00..0x130 == stock {} {}", s.2, if d.is_empty() { String::new() } else { format!("(differ at {d:x?})") }));
                ok(p.len() == align16(0x130 + r32(p, 0x5C) as usize), format!("buffer {n}: payload = align16(0x130 + DataByteSize)"));
            }
            CHUNK_MODEL => {
                let s = stock.iter().find(|c| c.0 == CHUNK_MODEL).unwrap();
                let d = diff(&norm(*u, p), &norm(*u, &s.1));
                ok(d.is_empty(), format!("model {n}: header 0x00..0x160 == stock {} {}", s.2, if d.is_empty() { String::new() } else { format!("(differ at {d:x?})") }));
                let srec = &mesh_records(&s.1)[0];
                ok(mesh_records(p).iter().all(|r| r == srec), format!("model {n}: every Mesh record (0x110) == stock layout outside uids/IndexStart/NumPrims"));
                let nm = r32(p, 0xC0) as usize;
                ok(p.len() == align16(0x160 + 8 * nm) + 0x110 * nm, format!("model {n}: payload size formula"));
            }
            CHUNK_MATERIAL => {
                let s = stock_mats.iter().find(|c| c.0 == CHUNK_MATERIAL && c.2.starts_with(sref.material_prefix)).ok_or("stock material missing")?;
                let matte = comp.materials.iter().any(|material|
                    material.matte && hash32_upper(&material.name) == r32(p, 0x18));
                let pn = r32(p, 0x70) as usize;
                let same = pn == r32(&s.1, 0x70) as usize
                    && (0..pn).all(|i| {
                        let o = 0x80 + i * 0x38;
                        let param = r32(p, o);
                        let tex = r32(p, o + 4) == hash32("iTexture") &&
                            (param == hash32("texDiffuse") || param == hash32("texBump"));
                        let raster = param == hash32("iRasterState");
                        let expected = if matte && param == hash32("sbSpecularLook") {
                            SPEC_LOOK_DEFAULT
                        } else if matte && param == hash32("texSphericalMap") {
                            hash32("DEFAULTBLACK")
                        } else {
                            r32(&s.1, o + 0x28)
                        };
                        p[o..o + 0x28] == s.1[o..o + 0x28] &&
                            p[o + 0x2C..o + 0x38] == s.1[o + 0x2C..o + 0x38] &&
                            (tex || raster || r32(p, o + 0x28) == expected)
                    })
                    && p[0x58..0x80] == s.1[0x58..0x80]
                    && p[p.len() - 0x10..] == s.1[s.1.len() - 0x10..];
                ok(same, format!("material {n}: stock layout with requested texture, raster and specular parameters"));
            }
            _ => {}
        }
    }
    let st_ts = kinds(&read_entry(game, "Characters", sref.ts_file)?)?;
    for c in &tcs {
        let s = &st_ts[0];
        let d = diff(&norm(CHUNK_TEXTURE, c.data()), &norm(CHUNK_TEXTURE, &s.1));
        ok(d.is_empty() && c.data().len() == s.1.len(), format!("texture {}: descriptor bytes == stock {} outside name/format/size/pos/file-uid {}", c.resource_name().unwrap_or(""), s.2, if d.is_empty() { String::new() } else { format!("(differ at {d:x?})") }));
    }
    if fails.is_empty() {
        println!("  set verified: {}", files[0].0);
        Ok(())
    } else {
        Err(format!("WEAPON_MODEL_VERIFY FAILED ({} checks)", fails.len()))
    }
}

// ------------------------------------------------------------------------------------------
// bolt: split a cocking-handle island out of the body mesh

/// Triangle islands of one primitive (vertices welded by position at 0.1 mm), as triangle
/// index lists (indices into `indices` / 3).
pub fn islands(positions: &[[f32; 3]], indices: &[u32]) -> Vec<Vec<usize>> {
    let key = |i: u32| {
        let p = positions[i as usize];
        [(p[0] * 1e4).round() as i64, (p[1] * 1e4).round() as i64, (p[2] * 1e4).round() as i64]
    };
    let mut id: HashMap<[i64; 3], usize> = HashMap::new();
    let mut parent: Vec<usize> = Vec::new();
    fn find(p: &mut Vec<usize>, mut x: usize) -> usize {
        while p[x] != x {
            p[x] = p[p[x]];
            x = p[x];
        }
        x
    }
    let mut vid = |i: u32, parent: &mut Vec<usize>| {
        let k = key(i);
        *id.entry(k).or_insert_with(|| {
            parent.push(parent.len());
            parent.len() - 1
        })
    };
    let tv: Vec<[usize; 3]> = indices.chunks_exact(3).map(|t| [vid(t[0], &mut parent), vid(t[1], &mut parent), vid(t[2], &mut parent)]).collect();
    for t in &tv {
        let a = find(&mut parent, t[0]);
        for &v in &t[1..] {
            let b = find(&mut parent, v);
            parent[b] = a;
        }
    }
    let mut groups: HashMap<usize, Vec<usize>> = HashMap::new();
    for (ti, t) in tv.iter().enumerate() {
        let r = find(&mut parent, t[0]);
        groups.entry(r).or_default().push(ti);
    }
    let mut v: Vec<Vec<usize>> = groups.into_values().collect();
    v.sort_by_key(|g| (std::cmp::Reverse(g.len()), g[0]));
    v
}

/// Which body triangles form the bolt / cocking handle (per body primitive index -> triangle
/// indices). `auto`: among the islands of the body's opaque primitives, the one that protrudes
/// furthest sideways (|x - receiver centre x|) out of the receiver tube, small (< 3 cm in every
/// axis, >= 8 triangles), on the upper half; `none`: nothing; otherwise a glTF node name whose
/// mesh is used whole (a separate bolt part).
pub fn find_bolt_island(g: &Glb, body_node: usize, rep: &mut Vec<String>) -> Option<(usize, Vec<usize>)> {
    let w = g.world(body_node);
    let prims = &g.meshes[g.nodes[body_node].mesh?];
    // receiver centre x and height from all opaque body geometry
    let mut all: Vec<[f32; 3]> = Vec::new();
    for pr in prims.iter().filter(|p| p.material.and_then(|m| g.materials.get(m)).is_none_or(|m| m.alpha == AlphaMode::Opaque)) {
        all.extend(pr.indices.iter().map(|&i| glb::xform_point(&w, pr.positions[i as usize])));
    }
    if all.is_empty() {
        return None;
    }
    let cx = all.iter().map(|p| p[0]).sum::<f32>() / all.len() as f32;
    let (ylo, yhi) = all.iter().fold((f32::MAX, f32::MIN), |a, p| (a.0.min(p[1]), a.1.max(p[1])));
    let mut best: Option<(f32, usize, Vec<usize>, [f32; 3], [f32; 3])> = None;
    for (pi, pr) in prims.iter().enumerate() {
        if pr.material.and_then(|m| g.materials.get(m)).is_some_and(|m| m.alpha != AlphaMode::Opaque) {
            continue;
        }
        let pos: Vec<[f32; 3]> = pr.positions.iter().map(|&p| glb::xform_point(&w, p)).collect();
        for isl in islands(&pos, &pr.indices) {
            let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
            for &t in &isl {
                for k in 0..3 {
                    let p = pos[pr.indices[t * 3 + k] as usize];
                    for a in 0..3 {
                        lo[a] = lo[a].min(p[a]);
                        hi[a] = hi[a].max(p[a]);
                    }
                }
            }
            let ext = [hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]];
            let side = (hi[0] - cx).abs().max((lo[0] - cx).abs());
            let upper = (lo[1] + hi[1]) / 2.0 > (ylo + yhi) / 2.0;
            if isl.len() >= 8 && ext.iter().all(|&e| e < 0.03) && upper && best.as_ref().is_none_or(|b| side > b.0) {
                best = Some((side, pi, isl, lo, hi));
            }
        }
    }
    let (side, pi, isl, lo, hi) = best?;
    rep.push(format!(
        "bolt: body primitive {pi} island of {} tris, gltf ({:.3},{:.3},{:.3})..({:.3},{:.3},{:.3}), sticks out {:.3} m from the receiver centre x {:.3} ({} side) on the upper half -> cocking handle",
        isl.len(), lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], side, cx, if (hi[0] + lo[0]) / 2.0 > cx { "+X = left" } else { "-X = right" }
    ));
    Some((pi, isl))
}

/// Translation range of a rig bone in the stock weapon object clips (SMG_Fire_Object,
/// SMG_Reload_Object, ...): for each AnimationResource in `files` (Animation archive file uids)
/// bound to `rig.name`, sample at 60 Hz. Returns one line per clip that moves the bone.
pub fn bone_travel(game: &Path, rig: &sd_data::rig::Rig, bone: usize, files: &[u32]) -> Vec<String> {
    use sd_data::spline::{Binding, SplineAnim};
    let mut out = Vec::new();
    let Ok(b) = BigFile::open(game.join("Animation")) else { return vec!["Animation archive not readable".into()] };
    for &f in files {
        let Some(e) = b.find(f) else { continue };
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in &cs {
            let Ok(Some(ar)) = sd_data::anim::AnimRes::parse(c) else { continue };
            let Some(p) = ar.pf.find_objects("hkaSplineCompressedAnimation").next() else { continue };
            let Ok(anim) = SplineAnim::read(&ar.pf, p) else { continue };
            let Some(bind) = ar.pf.find_objects("hkaAnimationBinding").next().map(|x| Binding::read(&ar.pf, x)) else { continue };
            // weapon object clips carry no skeleton name; their tracks are the prop rig's first
            // bones (00, _A, Bolt_A, Clip_A) [N: SMG_Fire_Object, SMG_Reload_Object: 4 tracks -> 0..3]
            let named = bind.skeleton_name.eq_ignore_ascii_case(&rig.name) || bind.skeleton_name.eq_ignore_ascii_case(&rig.skeleton.name);
            if !(named || (bind.skeleton_name.is_empty() && ar.name.ends_with("_Object") && anim.num_tracks <= rig.skeleton.bones.len())) {
                continue;
            }
            let track = (0..anim.num_tracks).find(|&t| (if bind.track_to_bone.is_empty() { t as i16 } else { bind.track_to_bone.get(t).copied().unwrap_or(-1) }) == bone as i16);
            let Some(track) = track else {
                out.push(format!("{} ({:.2} s, skeleton {}): no track for {}", ar.name, anim.duration, bind.skeleton_name, rig.skeleton.bones[bone]));
                continue;
            };
            let present = anim.pos_present().get(track).copied().unwrap_or([false; 3]);
            let refp = rig.skeleton.ref_pose[bone].0;
            let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
            let n = ((anim.duration * 60.0).ceil() as usize).max(1);
            for s in 0..=n {
                let tr = anim.sample(anim.duration * s as f32 / n as f32)[track].0;
                for k in 0..3 {
                    let v = if present[k] { tr[k] } else { refp[k] };
                    lo[k] = lo[k].min(v);
                    hi[k] = hi[k].max(v);
                }
            }
            out.push(format!(
                "{} ({:.2} s, skeleton {}): {} local translation x {:.4}..{:.4} y {:.4}..{:.4} z {:.4}..{:.4} (bind {:.4},{:.4},{:.4}); travel {:.4} m",
                ar.name, anim.duration, bind.skeleton_name, rig.skeleton.bones[bone], lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], refp[0], refp[1], refp[2],
                ((hi[0] - lo[0]).powi(2) + (hi[1] - lo[1]).powi(2) + (hi[2] - lo[2]).powi(2)).sqrt()
            ));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cube(name: &str) -> PartIn {
        let mut verts = Vec::new();
        let mut idx = Vec::new();
        for f in 0..6 {
            let (a, s) = (f / 2, if f % 2 == 0 { 1.0 } else { -1.0 });
            let base = verts.len() as u32;
            for (u, v) in [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)] {
                let mut p = [0.0f32; 3];
                p[a] = s * 0.05;
                p[(a + 1) % 3] = (u - 0.5) * 0.1;
                p[(a + 2) % 3] = (v - 0.5) * 0.1;
                let mut n = [0.0; 3];
                n[a] = s;
                verts.push(Vtx { pos: p, nrm: n, uv: [u * 0.5, v * 0.5], tan: [0.0; 4] });
            }
            idx.extend([base, base + 1, base + 2, base, base + 2, base + 3]);
        }
        compute_tangents(&mut verts, &idx);
        let half = idx.len() / 2;
        PartIn { model_name: name.into(), verts, meshes: vec![MeshIn { material: 0, indices: idx[..half].to_vec() }, MeshIn { material: 1, indices: idx[half..].to_vec() }] }
    }

    #[test]
    fn model_file_round_trips_through_sd_data() {
        use sd_data::model::{self, Buffer, Model};
        let mats = vec![
            MaterialIn { name: "T1|0|T1_BODY.t1.ufg".into(), diffuse: hash32("T1_D"), bump: hash32("T1_N"), double_sided: false, matte: false },
            MaterialIn { name: "T1|1|T1_ALPHA.t1.ufg".into(), diffuse: hash32("T1_D"), bump: hash32("T1_N"), double_sided: true, matte: false },
        ];
        let parts = vec![cube("T1CLIP_A"), cube("T1_A")];
        let f = build_model_file(&mats, &parts, None).unwrap();
        let cs = chunk::walk(&f).unwrap();
        assert_eq!(cs.len(), 2 + 4 * 2);
        assert!(cs.iter().all(|c| c.offset % 16 == 0 && c.data_offset == 0 && c.chunk_size % 16 == 0));
        let bufs: HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
        let models: Vec<Model> = cs.iter().filter_map(Model::parse).collect();
        assert_eq!(models.len(), 2);
        for (m, p) in models.iter().zip(&parts) {
            assert_eq!(m.name, p.model_name);
            assert_eq!(m.aabb_min, [-0.05; 3]);
            assert_eq!(m.aabb_max, [0.05; 3]);
            assert_eq!(m.num_prims, 12);
            for (mi, mesh) in m.meshes.iter().enumerate() {
                let md = model::extract(mesh, |u| bufs.get(&u)).unwrap();
                assert_eq!(md.indices, p.meshes[mi].indices);
                for (a, b) in md.positions.iter().zip(&p.verts) {
                    assert_eq!(*a, b.pos);
                }
                for (a, b) in md.normals.unwrap().iter().zip(&p.verts) {
                    assert!((0..3).all(|k| (a[k] - b.nrm[k]).abs() < 0.01));
                }
                let t = md.tangents.unwrap();
                for (a, b) in t.iter().zip(&p.verts) {
                    assert_eq!(a[3], b.tan[3]);
                }
            }
        }
        let mats_rb: Vec<sd_data::material::Material> = cs.iter().filter_map(sd_data::material::Material::parse).collect();
        assert_eq!(mats_rb[0].texture("texDiffuse"), Some(hash32("T1_D")));
        assert_eq!(mats_rb[1].raster_state(), sd_data::material::RasterState::DoubleSided);
        assert_eq!(mats_rb[0].name_uid, hash32_upper("T1|0|T1_BODY.t1.ufg"));
        // the name is longer than 35 chars -> engine truncation form
        assert_eq!(debug_name("MP40001_A.VertexBuffer.VertexDecl.UVNT.0.0"), "MP40001_A.VertexBuff~xDecl.UVNT.0.0");
        assert_eq!(debug_name("SMG45001_A.VertexBuffer.VertexDecl.UVNT.0.0"), "SMG45001_A.VertexBuf~xDecl.UVNT.0.0");
    }

    #[test]
    fn texture_set_round_trips() {
        let mut img = Rgba::new(64, 32, [0; 4]);
        for y in 0..32 {
            for x in 0..64 {
                img.set(x, y, [(x * 4) as u8, (y * 8) as u8, 200, 255]);
            }
        }
        let texs = vec![
            TexIn { name: "T1_D".into(), format: 1, mips: bc::colour_mips(&img), alpha_state: ALPHA_NONE },
            TexIn { name: "T1_N".into(), format: 9, mips: bc::normal_mips(&img), alpha_state: ALPHA_NONE },
        ];
        let (perm, temp) = build_texture_set(&texs, "Data\\Mods\\T1\\T1_ts001.temp.bin");
        let cs = chunk::walk(&perm).unwrap();
        let t: Vec<sd_data::texture::Texture> = cs.iter().filter_map(sd_data::texture::Texture::parse).collect();
        assert_eq!(t.len(), 2);
        assert!(t[0].name_uid < t[1].name_uid);
        for x in &t {
            assert_eq!(x.mips, 4); // 64x32 -> 32x16 -> 16x8 -> 8x4
            assert_eq!(x.expected_size(), Some(x.image_size as u64));
            let m = x.decode_mips(&temp).unwrap();
            assert_eq!(m.len(), 4);
            assert_eq!((m[0].width, m[0].height), (64, 32));
        }
        assert_eq!(sd_data::texture::temp_span(&t), temp.len() as u64);
    }

    #[test]
    fn texture_file_uid_matches_stock() {
        // stock values [N, spec sect. 7]
        assert_eq!(texture_data_uid("Data\\Props_New\\SMG45001_ts001.temp.bin"), 0xDB1B_3FC7);
        assert_eq!(texture_data_uid("Data\\Props_New\\HandGun002_ts001.temp.bin"), 0x9781_3AA7);
        assert_eq!(texture_data_uid("Data\\UI\\Icons_Weapon_45CAL_TP.temp.bin"), 0xE00C_02C0);
    }

    #[test]
    fn stock_clash_is_detected() {
        // uses the cached stock scan (made by the first `weapon-model` run); skipped otherwise
        let game = Path::new(GAME);
        let cache = std::env::current_exe().unwrap().ancestors().find(|a| a.file_name().is_some_and(|n| n == "target")).map(|d| d.join("stock_resource_uids.v1.bin"));
        if !game.join("Characters.bix").exists() || !cache.is_some_and(|c| c.exists()) {
            eprintln!("skipped: no game install or no stock uid cache");
            return;
        }
        let st = crate::stockres::load(game).unwrap();
        assert!(st.check(CHUNK_MODEL, 0xBF58_051C).0, "SMG45001_A model uid must be known");
        assert!(st.check(CHUNK_TEXTURE, hash32("SMG45001_D")).0);
        assert!(st.check(CHUNK_RIG, hash32_upper("SMG45001")).0);
        assert!(st.check(crate::stockres::TEXTURE_FILE, 0xDB1B_3FC7).0);
        assert!(!st.check(CHUNK_MODEL, hash32_upper("MP40001_A")).0);
        // a file containing a stock model uid must be refused
        let mut bad = cube("SMG45001_A");
        bad.meshes.truncate(1);
        let mats = vec![MaterialIn { name: "T1|0|T1_BODY.t1.ufg".into(), diffuse: 0, bump: 0, double_sided: false, matte: false }];
        let f = build_model_file(&mats, &[bad], None).unwrap();
        assert!(collision_check(game, &[(r"Data\Mods\T1\T1.perm.bin".into(), f)]).is_err());
    }

    #[test]
    fn half_floats() {
        for x in [0.0f32, 0.5, 1.0, 0.25, 0.123, 0.999, 0.0005] {
            let h = f16(x);
            assert!((sd_data::model::half_to_f32(h) - x).abs() < 1e-3, "{x}");
        }
    }

    const GAME: &str = r"D:\Games\Sleeping Dogs Definitive Edition";
    const MP40: &str = r"C:\Users\Matteo\Downloads\SaboteurDecompMod\bevy_saboteur\assets\weapons\mp40.glb";

    #[test]
    fn rig_copy_and_full_glb_round_trip() {
        // needs the (read-only) game install and the sample glb; skipped otherwise
        let (game, glbp) = (Path::new(GAME), Path::new(MP40));
        if !game.join("Characters.bix").exists() || !glbp.exists() {
            eprintln!("skipped: game install or sample glb missing");
            return;
        }
        let stock = stock_rig(game, "SMG45001").unwrap();
        let c = chunk::Chunk { offset: 0, uid: CHUNK_RIG, chunk_size: stock.len() as u32, data_size: stock.len() as u32, data_offset: 0, body: &stock };
        let rig = sd_data::rig::Rig::parse(&c).unwrap().unwrap();
        // identity copy reproduces the stock bytes except uid/name
        let mm: Vec<(u32, u32)> = vec![(1, 0xBF58_051C), (2, 0xDAA1_7776), (3, 0xBD64_B637), (4, 0x24F3_6EEA)];
        let same = rig_copy(&stock, "SMG45001", &mm).unwrap();
        assert_eq!(same, stock);
        let g = glb::load(glbp).unwrap();
        let o = Opts { name: "TST4001".into(), rig_from: "SMG45001".into(), size: 256, grid_atlas: false, nm_dx: false, muzzle_node: None, grip_node: None, grip_point: None, relocate_muzzle: false, align: "axis-grip".into(), ref_grip: Some(stock_grip(game, "SMG45001").unwrap()), bolt: "auto".into() };
        let comp = compile(&g, &rig, &o).unwrap();
        assert_eq!(comp.parts.len(), 3, "bolt, clip, body");
        assert!(comp.parts[0].model_name.ends_with("BOLT_A") && comp.parts[0].meshes.iter().map(|m| m.indices.len() / 3).sum::<usize>() == 56);
        let mmap: Vec<(u32, u32)> = comp.binding.iter().map(|&(pi, b)| (b as u32, hash32_upper(&comp.parts[pi].model_name))).collect();
        let rp = rig_copy(&stock, "TST4001", &mmap).unwrap();
        let perm = build_model_file(&comp.materials, &comp.parts, Some(rp)).unwrap();
        let (tp, tt) = build_texture_set(&comp.textures, "Data\\Mods\\TST4\\TST4_ts001.temp.bin");
        let files = vec![
            ("Data\\Mods\\TST4\\TST4.perm.bin".to_string(), perm),
            ("Data\\Mods\\TST4\\TST4.temp.bin".to_string(), Vec::new()),
            ("Data\\Mods\\TST4\\TST4_ts001.perm.bin".to_string(), tp),
            ("Data\\Mods\\TST4\\TST4_ts001.temp.bin".to_string(), tt),
        ];
        validate(game, &files, &comp, "SMG45001", &STOCK_GUN).unwrap();
        // magazine prop from the clip part
        let (mp, mr) = load_rig(game, "SMG45Clip001").unwrap();
        let mc = magazine(&comp, &mr, "SMG45Clip001", "TST4Clip001", "SMG45001").unwrap();
        let mfiles = assemble(r"Data\Mods\TST4\TST4Clip", "TST4Clip001", "SMG45Clip001", &mp, &mr, &mc).unwrap();
        validate(game, &mfiles, &mc, "SMG45Clip001", &STOCK_MAG).unwrap();
    }
}

#[cfg(test)]
mod anim_probe {
    #[test]
    #[ignore]
    fn list_object_clips() {
        use sd_data::spline::{Binding, SplineAnim};
        let game = std::path::Path::new(r"D:\Games\Sleeping Dogs Definitive Edition");
        let b = sd_data::bigfile::BigFile::open(game.join("Animation")).unwrap();
        for f in [0xD0B9_E6BAu32, 0x7B2E_CCDE] {
            let d = b.read(b.find(f).unwrap()).unwrap();
            for c in sd_data::chunk::walk(&d).unwrap() {
                if let Ok(Some(ar)) = sd_data::anim::AnimRes::parse(&c) {
                    let a = ar.pf.find_objects("hkaSplineCompressedAnimation").next().map(|p| SplineAnim::read(&ar.pf, p).map(|a| (a.num_tracks, a.duration)));
                    let bind = ar.pf.find_objects("hkaAnimationBinding").next().map(|x| Binding::read(&ar.pf, x));
                    println!("{f:08X} {} anim {:?} skeleton {:?} tracks->bones {:?} classes {:?}", ar.name, a, bind.as_ref().map(|b| b.skeleton_name.clone()), bind.as_ref().map(|b| b.track_to_bone.clone()), ar.pf.find_objects("hkaInterleavedUncompressedAnimation").count());
                }
            }
        }
    }
}
