//! `sdpack character-model`: skinned glTF character (The Saboteur rig) -> Sleeping Dogs TrueCrowd
//! character parts on the stock `PrimaryBasicMale` (Bip01) skeleton. Spec: specs/CHARACTER.md.
//!
//!   sdpack character-model --name SOLDIER01 --dir "Data\Mods\Soldier" --stem Soldier
//!          --head a.glb[,b.glb...] --body c.glb[,d.glb...] --out <src dir>
//!          [--rig PrimaryBasicMale] [--image <glb image name>=<file.png>]... [--skip-image a,b]
//!          [--nm-dx] [--max-tex 512] [--preview <dir>] [--game <dir>] [--no-face] [--face-donor <stock head path>]
//!
//! Output per part P in {Head, Body} (paths < 48 chars, TrueCrowd request buffer):
//!   <dir>\<stem>P.perm.bin       Materials, BonePalette, IndexBuffer, 3 Skinned vertex streams, Model
//!   <dir>\<stem>P_TS00.perm/.temp  texture descriptors + pixels (direct-texture materials)
//! Model `<NAME>_SKIN_HEAD` / `<NAME>_SKIN_BODY`, one LOD, one model per part (as the stock
//! single-part heads/bodies, e.g. Zodiac_StrikerA_Head / Ace_Body).
//!
//! Skinning: every Saboteur vertex is first re-posed from the Saboteur bind pose onto the stock
//! rig's bind pose (linear blend of one transform per Saboteur bone: the bone's origin goes to the
//! mapped Bip01 bone's origin, its direction (origin -> child joint) is turned onto the Bip01 bone's
//! direction with the minimal rotation, and the part along the bone is stretched to the Bip01 bone
//! length), so the mesh sits on the game skeleton; then its weights are renamed bone-for-bone to
//! Bip01 bones (table `MAP`) and the helper bones the Saboteur rig lacks (Spine3, upper-arm and
//! fore-arm twist) get the share the stock donor body gives them at the same place along the bone
//! (measured from the donor's own skin, `stock_shares`). Rigid (unskinned) glTF meshes (the helmet)
//! are bound 100 % to the bone of their nearest mapped ancestor node.
//!
//! Face rig (default; `--no-face` = old head-only skin): the Saboteur head joint is placed so the
//! Saboteur facial joints (eyes, lip corners, lips, brows) land on SD's `face_ingame_*` bones
//! (`face_head_target`), then the head part gets the stock head's facial weights by closest-point
//! transfer (`face_transfer`): skin from DBS_QUICKA_SKIN_HEAD, eyeballs 100 % on the eye bones,
//! teeth / tongue split head / jaw by the Saboteur mouth joints, the helmet stays rigid on Bip01 Head.

use crate::bc::{self, Rgba};
use crate::weapon::{self, chunk_bytes, debug_name, TexIn};
use sd_data::chunk;
use sd_data::hash::{hash32, hash32_upper};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};

pub const CHUNK_PALETTE: u32 = 0x9824_56DB;
const CHUNK_MATERIAL: u32 = weapon::CHUNK_MATERIAL;
const CHUNK_BUFFER: u32 = weapon::CHUNK_BUFFER;
const CHUNK_MODEL: u32 = weapon::CHUNK_MODEL;
const CHUNK_TEXTURE: u32 = weapon::CHUNK_TEXTURE;
const TYPE_BUFFER: u32 = 0x92CD_EC8F;
const TYPE_MODEL: u32 = 0xA2AD_CD77;
/// [N] Illusion.BonePalette resource type uid (stock DBS_QUICKA_SKIN_*.BonePalette +0x30)
const TYPE_PALETTE: u32 = 0x50A8_19E3;
/// [N] VertexDecl.Skinned: s0 FLOAT4 pos + BYTE4N normal + BYTE4N tangent (24 B),
/// s1 UBYTE4 blend indices + UBYTE4N weights (8 B), s2 HALF2 uv (4 B)
pub const VDECL_SKINNED: u32 = 0x276B_9567;
const ALPHA_NONE: u32 = 0x2782_CCE6;
/// stock rig file (Characters archive) and the donor model files used as templates / reference
const RIGS_FILE: &str = r"Data\Characters_New\CharacterRigs.bin";
pub const DONOR_BODY: &str = r"Data\Characters_New\Dbs_QuickA_Body";
pub const DONOR_HEAD: &str = r"Data\Characters_New\Dbs_QuickA_Head";

type M4 = [[f32; 4]; 4];
type V3 = [f32; 3];

// ------------------------------------------------------------------------------------------
// small math

fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn scl(a: V3, s: f32) -> V3 {
    [a[0] * s, a[1] * s, a[2] * s]
}
fn dot(a: V3, b: V3) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn len(a: V3) -> f32 {
    dot(a, a).sqrt()
}
fn norm(a: V3) -> V3 {
    let l = len(a).max(1e-9);
    scl(a, 1.0 / l)
}
fn mid(a: V3, b: V3) -> V3 {
    scl(add(a, b), 0.5)
}
/// row-major 3x3
type M3 = [[f32; 3]; 3];
const I3: M3 = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];
fn m3v(m: &M3, v: V3) -> V3 {
    [dot(m[0], v), dot(m[1], v), dot(m[2], v)]
}
/// minimal rotation taking unit vector a onto unit vector b (Rodrigues)
fn rot_between(a: V3, b: V3) -> M3 {
    let v = cross(a, b);
    let c = dot(a, b);
    if c < -0.9999 {
        // opposite: 180 deg about any perpendicular axis
        let p = norm(if a[0].abs() < 0.9 { cross(a, [1.0, 0.0, 0.0]) } else { cross(a, [0.0, 1.0, 0.0]) });
        return [[2.0 * p[0] * p[0] - 1.0, 2.0 * p[0] * p[1], 2.0 * p[0] * p[2]], [2.0 * p[1] * p[0], 2.0 * p[1] * p[1] - 1.0, 2.0 * p[1] * p[2]], [2.0 * p[2] * p[0], 2.0 * p[2] * p[1], 2.0 * p[2] * p[2] - 1.0]];
    }
    let k = 1.0 / (1.0 + c);
    let vx: M3 = [[0.0, -v[2], v[1]], [v[2], 0.0, -v[0]], [-v[1], v[0], 0.0]];
    let mut r = I3;
    for i in 0..3 {
        for j in 0..3 {
            let vx2: f32 = (0..3).map(|t| vx[i][t] * vx[t][j]).sum();
            r[i][j] += vx[i][j] + vx2 * k;
        }
    }
    r
}
fn angle_deg(a: V3, b: V3) -> f32 {
    dot(norm(a), norm(b)).clamp(-1.0, 1.0).acos().to_degrees()
}
/// general 4x4 inverse (column-major), Gauss-Jordan
fn inv4(m: &M4) -> Option<M4> {
    let mut a = [[0f64; 8]; 4];
    for r in 0..4 {
        for c in 0..4 {
            a[r][c] = m[c][r] as f64;
        }
        a[r][4 + r] = 1.0;
    }
    for c in 0..4 {
        let p = (c..4).max_by(|&x, &y| a[x][c].abs().partial_cmp(&a[y][c].abs()).unwrap())?;
        if a[p][c].abs() < 1e-12 {
            return None;
        }
        a.swap(c, p);
        let d = a[c][c];
        for k in 0..8 {
            a[c][k] /= d;
        }
        for r in 0..4 {
            if r != c {
                let f = a[r][c];
                for k in 0..8 {
                    a[r][k] -= f * a[c][k];
                }
            }
        }
    }
    let mut o = [[0f32; 4]; 4];
    for r in 0..4 {
        for c in 0..4 {
            o[c][r] = a[r][4 + c] as f32;
        }
    }
    Some(o)
}
fn xpoint(m: &M4, p: V3) -> V3 {
    [0, 1, 2].map(|r| m[0][r] * p[0] + m[1][r] * p[1] + m[2][r] * p[2] + m[3][r])
}
fn xdir(m: &M4, p: V3) -> V3 {
    [0, 1, 2].map(|r| m[0][r] * p[0] + m[1][r] * p[1] + m[2][r] * p[2])
}
/// glTF / Saboteur frame (Y up, character faces +Z, left = +X) -> game model frame (Z up, faces
/// -Y, left = +X) [N: stock rig toes at -Y of the feet, L bones at +X]: (x, y, z) -> (x, -z, y)
fn cv(p: V3) -> V3 {
    [p[0], -p[2], p[1]]
}

// byte helpers
fn w32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}
fn r32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn wf(b: &mut [u8], o: usize, v: f32) {
    w32(b, o, v.to_bits());
}
fn wrel(b: &mut [u8], at: usize, target: usize) {
    b[at..at + 8].copy_from_slice(&((target as i64 - at as i64) as u64).to_le_bytes());
}
fn align16(x: usize) -> usize {
    (x + 15) & !15
}
fn res_header(p: &mut [u8], uid: u32, type_uid: u32, name: &str) {
    p[..0x58].fill(0);
    w32(p, 0x18, uid);
    w32(p, 0x30, type_uid);
    let d = debug_name(name);
    p[0x34..0x34 + d.len()].copy_from_slice(d.as_bytes());
}
fn f16(x: f32) -> u16 {
    // round-to-nearest half (same rule as weapon.rs)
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
        h = h.wrapping_add(1);
    }
    h
}
fn byte4n(v: f32) -> u8 {
    ((v.clamp(-1.0, 1.0) + 1.0) * 127.5).round() as u8
}

// ------------------------------------------------------------------------------------------
// skinned glTF reader (untrusted input: every access bounds-checked)

struct SNode {
    name: String,
    parent: Option<usize>,
    local: M4,
    mesh: Option<usize>,
    skin: Option<usize>,
}
struct SPrim {
    /// (POSITION accessor) - primitives sharing it share vertices
    pos_acc: usize,
    pos: Vec<V3>,
    nrm: Option<Vec<V3>>,
    uv: Option<Vec<[f32; 2]>>,
    joints: Option<Vec<[u16; 4]>>,
    weights: Option<Vec<[f32; 4]>>,
    indices: Vec<u32>,
    material: Option<usize>,
}
struct SMat {
    name: String,
    blend: bool,
    base: Option<usize>,
    normal: Option<usize>,
}
struct SGlb {
    file: String,
    source_biped: bool,
    opg_rage9: bool,
    nodes: Vec<SNode>,
    meshes: Vec<Vec<SPrim>>,
    skins: Vec<(Vec<usize>, Vec<M4>)>,
    mats: Vec<SMat>,
    /// (name, embedded image bytes, mime)
    images: Vec<(String, Option<Vec<u8>>, String)>,
}

struct Acc<'a> {
    j: &'a Value,
    bin: &'a [u8],
}
impl Acc<'_> {
    /// accessor -> rows of f32 (normalized ints mapped to 0..1 when `normalized`)
    fn read(&self, idx: usize) -> Result<(Vec<Vec<f32>>, u64), String> {
        let a = self.j["accessors"].get(idx).ok_or(format!("accessor {idx} missing"))?;
        if a.get("sparse").is_some() {
            return Err(format!("accessor {idx}: sparse not supported"));
        }
        let count = a["count"].as_u64().ok_or("count")? as usize;
        let ct = a["componentType"].as_u64().ok_or("componentType")?;
        let nc = match a["type"].as_str().unwrap_or("") {
            "SCALAR" => 1,
            "VEC2" => 2,
            "VEC3" => 3,
            "VEC4" => 4,
            "MAT4" => 16,
            t => return Err(format!("accessor {idx}: type {t}")),
        };
        let cs = match ct {
            5120 | 5121 => 1,
            5122 | 5123 => 2,
            5125 | 5126 => 4,
            _ => return Err(format!("accessor {idx}: componentType {ct}")),
        };
        let normalized = a["normalized"].as_bool().unwrap_or(false);
        let bvi = a["bufferView"].as_u64().ok_or("accessor without bufferView")? as usize;
        let bv = self.j["bufferViews"].get(bvi).ok_or("bufferView missing")?;
        let off = bv["byteOffset"].as_u64().unwrap_or(0) as usize + a["byteOffset"].as_u64().unwrap_or(0) as usize;
        let elem = cs * nc;
        let stride = bv["byteStride"].as_u64().map(|s| s as usize).unwrap_or(elem);
        let bv_end = bv["byteOffset"].as_u64().unwrap_or(0) as usize + bv["byteLength"].as_u64().ok_or("byteLength")? as usize;
        if count > 0 && (stride < elem || off + (count - 1) * stride + elem > bv_end.min(self.bin.len())) {
            return Err(format!("accessor {idx}: out of bounds"));
        }
        let mut out = Vec::with_capacity(count);
        for i in 0..count {
            let mut row = Vec::with_capacity(nc);
            for k in 0..nc {
                let o = off + i * stride + k * cs;
                let b = &self.bin[o..o + cs];
                let v = match ct {
                    5126 => f32::from_le_bytes(b.try_into().unwrap()),
                    5121 => b[0] as f32 / if normalized { 255.0 } else { 1.0 },
                    5120 => b[0] as i8 as f32 / if normalized { 127.0 } else { 1.0 },
                    5123 => u16::from_le_bytes([b[0], b[1]]) as f32 / if normalized { 65535.0 } else { 1.0 },
                    5122 => i16::from_le_bytes([b[0], b[1]]) as f32 / if normalized { 32767.0 } else { 1.0 },
                    _ => u32::from_le_bytes(b.try_into().unwrap()) as f32,
                };
                if !v.is_finite() {
                    return Err(format!("accessor {idx}: non-finite"));
                }
                row.push(v);
            }
            out.push(row);
        }
        Ok((out, ct))
    }
    fn v3(&self, i: usize) -> Result<Vec<V3>, String> {
        let (r, _) = self.read(i)?;
        r.iter().map(|x| if x.len() == 3 { Ok([x[0], x[1], x[2]]) } else { Err("expected VEC3".to_string()) }).collect()
    }
}

fn node_local(n: &Value) -> M4 {
    let f = |v: &Value| v.as_f64().unwrap_or(0.0) as f32;
    if let Some(m) = n.get("matrix").and_then(|m| m.as_array()).filter(|m| m.len() == 16) {
        let mut o = [[0.0; 4]; 4];
        for c in 0..4 {
            for r in 0..4 {
                o[c][r] = f(&m[c * 4 + r]);
            }
        }
        return o;
    }
    let arr = |k: &str, d: &[f32]| -> Vec<f32> { n.get(k).and_then(|v| v.as_array()).map(|a| a.iter().map(f).collect()).filter(|a: &Vec<f32>| a.len() == d.len()).unwrap_or_else(|| d.to_vec()) };
    let t = arr("translation", &[0.0; 3]);
    let q = arr("rotation", &[0.0, 0.0, 0.0, 1.0]);
    let s = arr("scale", &[1.0; 3]);
    sd_data::havok::trs([t[0], t[1], t[2]], [q[0], q[1], q[2], q[3]], [s[0], s[1], s[2]])
}

fn load_glb(path: &Path) -> Result<SGlb, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if d.len() < 20 || &d[0..4] != b"glTF" {
        return Err(format!("{}: not a .glb", path.display()));
    }
    let jlen = r32(&d, 12) as usize;
    if r32(&d, 16) != 0x4E4F_534A || 20 + jlen > d.len() {
        return Err("bad JSON chunk".into());
    }
    let j: Value = serde_json::from_slice(&d[20..20 + jlen]).map_err(|e| format!("glb JSON: {e}"))?;
    let o = (20 + jlen + 3) & !3;
    let bin: &[u8] = if o + 8 <= d.len() && r32(&d, o + 4) == 0x004E_4942 { d.get(o + 8..o + 8 + r32(&d, o) as usize).ok_or("BIN overruns")? } else { &[] };
    let a = Acc { j: &j, bin };
    let jn = j["nodes"].as_array().cloned().unwrap_or_default();
    let mut nodes: Vec<SNode> = jn
        .iter()
        .map(|n| SNode { name: n["name"].as_str().unwrap_or("").to_string(), parent: None, local: node_local(n), mesh: n["mesh"].as_u64().map(|x| x as usize), skin: n["skin"].as_u64().map(|x| x as usize) })
        .collect();
    for (i, n) in jn.iter().enumerate() {
        for c in n["children"].as_array().cloned().unwrap_or_default().iter().filter_map(|x| x.as_u64()) {
            let c = c as usize;
            if c >= nodes.len() || c == i || nodes[c].parent.is_some() {
                return Err(format!("node tree: bad child {c}"));
            }
            nodes[c].parent = Some(i);
        }
    }
    for i in 0..nodes.len() {
        let (mut p, mut k) = (nodes[i].parent, 0);
        while let Some(x) = p {
            k += 1;
            if k > nodes.len() {
                return Err("node cycle".into());
            }
            p = nodes[x].parent;
        }
    }
    let mut skins = Vec::new();
    for s in j["skins"].as_array().cloned().unwrap_or_default() {
        let joints: Vec<usize> = s["joints"].as_array().cloned().unwrap_or_default().iter().filter_map(|x| x.as_u64()).map(|x| x as usize).collect();
        if joints.iter().any(|&x| x >= nodes.len()) {
            return Err("skin joint out of range".into());
        }
        let ibm = match s["inverseBindMatrices"].as_u64() {
            Some(i) => {
                let (rows, _) = a.read(i as usize)?;
                rows.iter()
                    .map(|r| {
                        let mut m = [[0f32; 4]; 4];
                        for c in 0..4 {
                            for k in 0..4 {
                                m[c][k] = r[c * 4 + k];
                            }
                        }
                        m
                    })
                    .collect::<Vec<_>>()
            }
            None => vec![[[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [0.0, 0.0, 0.0, 1.0]]; joints.len()],
        };
        if ibm.len() != joints.len() {
            return Err("inverseBindMatrices count".into());
        }
        skins.push((joints, ibm));
    }
    let mut meshes = Vec::new();
    for m in j["meshes"].as_array().cloned().unwrap_or_default() {
        let mut prims = Vec::new();
        for p in m["primitives"].as_array().cloned().unwrap_or_default() {
            if p["mode"].as_u64().unwrap_or(4) != 4 {
                return Err("only triangle primitives".into());
            }
            let at = &p["attributes"];
            let pos_acc = at["POSITION"].as_u64().ok_or("primitive without POSITION")? as usize;
            let pos = a.v3(pos_acc)?;
            let nrm = at["NORMAL"].as_u64().map(|i| a.v3(i as usize)).transpose()?;
            let uv = at["TEXCOORD_0"].as_u64().map(|i| a.read(i as usize).map(|(r, _)| r.iter().map(|x| [x[0], *x.get(1).unwrap_or(&0.0)]).collect::<Vec<_>>())).transpose()?;
            let joints = at["JOINTS_0"].as_u64().map(|i| a.read(i as usize).map(|(r, _)| r.iter().map(|x| [0, 1, 2, 3].map(|k| *x.get(k).unwrap_or(&0.0) as u16)).collect::<Vec<_>>())).transpose()?;
            let weights = at["WEIGHTS_0"].as_u64().map(|i| a.read(i as usize).map(|(r, _)| r.iter().map(|x| [0, 1, 2, 3].map(|k| *x.get(k).unwrap_or(&0.0))).collect::<Vec<_>>())).transpose()?;
            let indices: Vec<u32> = match p["indices"].as_u64() {
                Some(i) => a.read(i as usize)?.0.iter().map(|r| r[0] as u32).collect(),
                None => (0..pos.len() as u32).collect(),
            };
            let n = pos.len();
            if indices.len() % 3 != 0 || indices.iter().any(|&i| i as usize >= n) {
                return Err("bad indices".into());
            }
            for l in [nrm.as_ref().map(|v| v.len()), uv.as_ref().map(|v| v.len()), joints.as_ref().map(|v| v.len()), weights.as_ref().map(|v| v.len())].into_iter().flatten() {
                if l != n {
                    return Err("attribute count differs from POSITION".into());
                }
            }
            prims.push(SPrim { pos_acc, pos, nrm, uv, joints, weights, indices, material: p["material"].as_u64().map(|x| x as usize) });
        }
        meshes.push(prims);
    }
    let mut images = Vec::new();
    for im in j["images"].as_array().cloned().unwrap_or_default() {
        let name = im["name"].as_str().unwrap_or("").to_string();
        let mime = im["mimeType"].as_str().unwrap_or("").to_string();
        let data = im["bufferView"].as_u64().and_then(|bvi| {
            let bv = j["bufferViews"].get(bvi as usize)?;
            let o = bv["byteOffset"].as_u64().unwrap_or(0) as usize;
            let l = bv["byteLength"].as_u64()? as usize;
            bin.get(o..o + l).map(|s| s.to_vec())
        });
        images.push((name, data, mime));
    }
    let tex_img = |t: &Value| -> Option<usize> {
        let tex = j["textures"].get(t["index"].as_u64()? as usize)?;
        tex["source"].as_u64().or_else(|| tex["extensions"]["KHR_texture_basisu"]["source"].as_u64()).map(|x| x as usize).filter(|&x| x < images.len())
    };
    let mats = j["materials"]
        .as_array()
        .cloned()
        .unwrap_or_default()
        .iter()
        .map(|m| SMat { name: m["name"].as_str().unwrap_or("").to_string(), blend: m["alphaMode"].as_str() == Some("BLEND"), base: tex_img(&m["pbrMetallicRoughness"]["baseColorTexture"]), normal: tex_img(&m["normalTexture"]) })
        .collect();
    let source_biped = nodes.iter().any(|n| n.name == "ValveBiped.Bip01_Pelvis");
    let opg_rage9 = !source_biped && nodes.iter().any(|n| n.name == "SKEL_Pelvis" || n.name == "SKEL_Spine_Root");
    if source_biped {
        let aliases = source_biped_aliases();
        for node in &mut nodes {
            if let Some(alias) = aliases.get(node.name.as_str()) {
                node.name.clone_from(alias);
            }
        }
    } else if opg_rage9 {
        let aliases = opg_rage9_aliases(&nodes);
        for node in &mut nodes {
            if let Some(alias) = aliases.get(node.name.as_str()) {
                node.name.clone_from(alias);
            }
        }
    }
    Ok(SGlb { file: path.file_name().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default(), source_biped, opg_rage9, nodes, meshes, skins, mats, images })
}

impl SGlb {
    fn game_point(&self, point: V3) -> V3 {
        // SourceIO exports in 0.01905 m Hammer units. The costumes share the
        // normal ValveBiped dimensions and are authored in inches (0.0254 m).
        let scale = if self.source_biped { 4.0 / 3.0 } else { 1.0 };
        scl(cv(point), scale)
    }

    fn world(&self, i: usize) -> M4 {
        let mut m = self.nodes[i].local;
        let mut p = self.nodes[i].parent;
        while let Some(x) = p {
            m = sd_data::havok::mul(&self.nodes[x].local, &m);
            p = self.nodes[x].parent;
        }
        m
    }
}

fn decode_png_bytes(b: &[u8]) -> Result<Rgba, String> {
    let mut dec = png::Decoder::new(std::io::Cursor::new(b));
    dec.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut r = dec.read_info().map_err(|e| format!("png: {e}"))?;
    let (w, h) = (r.info().width as usize, r.info().height as usize);
    if w == 0 || h == 0 || w > 8192 || h > 8192 {
        return Err(format!("png size {w}x{h}"));
    }
    let mut buf = vec![0u8; r.output_buffer_size().ok_or("png size")?];
    let fi = r.next_frame(&mut buf).map_err(|e| format!("png: {e}"))?;
    let px = &buf[..fi.buffer_size()];
    let rgba = match fi.color_type {
        png::ColorType::Rgba => px.to_vec(),
        png::ColorType::Rgb => px.chunks_exact(3).flat_map(|c| [c[0], c[1], c[2], 255]).collect(),
        png::ColorType::GrayscaleAlpha => px.chunks_exact(2).flat_map(|c| [c[0], c[0], c[0], c[1]]).collect(),
        png::ColorType::Grayscale => px.iter().flat_map(|&c| [c, c, c, 255]).collect(),
        o => return Err(format!("png colour type {o:?}")),
    };
    Ok(Rgba { w, h, px: rgba })
}

// ------------------------------------------------------------------------------------------
// bone mapping Saboteur -> Bip01

/// Saboteur bone names that are the pelvis/root (unresolved hash 24C5009C in the skins).
const SAB_ROOTS: &[&str] = &["24C5009C", "bone_root"];

/// (Saboteur bone, Bip01 bone, Some((Saboteur tip joint, Bip01 tip joint)) | None = leaf).
/// `{s}` / `{S}` expand to l/r and L/R. Leaves keep the rotation of `leaf_rot` (or identity).
const MAP: &[(&str, &str, Option<(&str, &str)>, Option<&str>)] = &[
    ("bone_spine1", "Bip01 Spine", Some(("bone_bone1", "Bip01 Spine1")), None),
    ("bone_bone1", "Bip01 Spine1", Some(("bone_chest", "Bip01 Spine2")), None),
    ("bone_chest", "Bip01 Spine2", Some(("bone_neck", "Bip01 Neck")), None),
    ("bone_neck", "Bip01 Neck", Some(("bone_head", "Bip01 Head")), None),
    ("bone_head", "Bip01 Head", None, None),
    ("bone_{s}shoulder", "Bip01 {S} Clavicle", Some(("bone_{s}bicep", "Bip01 {S} UpperArm")), None),
    ("bone_{s}bicep", "Bip01 {S} UpperArm", Some(("bone_{s}forearm", "Bip01 {S} Forearm")), None),
    ("bone_{s}forearm", "Bip01 {S} Forearm", Some(("bone_{s}hand", "Bip01 {S} Hand")), None),
    ("bone_{s}hand", "Bip01 {S} Hand", Some(("bone_{s}middle1", "Bip01 {S} Finger2")), None),
    ("bone_{s}thumb1", "Bip01 {S} Finger0", Some(("bone_{s}thumb2", "Bip01 {S} Finger01")), None),
    ("bone_{s}thumb2", "Bip01 {S} Finger01", Some(("bone_{s}thumb3", "Bip01 {S} Finger02")), None),
    ("bone_{s}thumb3", "Bip01 {S} Finger02", None, Some("bone_{s}thumb2")),
    ("bone_{s}index1", "Bip01 {S} Finger1", Some(("bone_{s}index2", "Bip01 {S} Finger11")), None),
    ("bone_{s}index2", "Bip01 {S} Finger11", Some(("bone_{s}index3", "Bip01 {S} Finger12")), None),
    ("bone_{s}index3", "Bip01 {S} Finger12", None, Some("bone_{s}index2")),
    ("bone_{s}middle1", "Bip01 {S} Finger2", Some(("bone_{s}middle2", "Bip01 {S} Finger21")), None),
    ("bone_{s}middle2", "Bip01 {S} Finger21", Some(("bone_{s}middle3", "Bip01 {S} Finger22")), None),
    ("bone_{s}middle3", "Bip01 {S} Finger22", None, Some("bone_{s}middle2")),
    ("bone_{s}ring1", "Bip01 {S} Finger3", Some(("bone_{s}ring2", "Bip01 {S} Finger31")), None),
    ("bone_{s}ring2", "Bip01 {S} Finger31", Some(("bone_{s}ring3", "Bip01 {S} Finger32")), None),
    ("bone_{s}ring3", "Bip01 {S} Finger32", None, Some("bone_{s}ring2")),
    ("bone_{s}pinky1", "Bip01 {S} Finger4", Some(("bone_{s}pinky2", "Bip01 {S} Finger41")), None),
    ("bone_{s}pinky2", "Bip01 {S} Finger41", Some(("bone_{s}pinky3", "Bip01 {S} Finger42")), None),
    ("bone_{s}pinky3", "Bip01 {S} Finger42", None, Some("bone_{s}pinky2")),
    ("bone_{s}thigh", "Bip01 {S} Thigh", Some(("bone_{s}shin", "Bip01 {S} Calf")), None),
    ("bone_{s}shin", "Bip01 {S} Calf", Some(("bone_{s}footbone1", "Bip01 {S} Foot")), None),
    ("bone_{s}footbone1", "Bip01 {S} Foot", Some(("bone_{s}footbone2", "Bip01 {S} Toe0")), None),
    ("bone_{s}footbone2", "Bip01 {S} Toe0", None, Some("bone_{s}footbone1")),
];
const PELVIS: &str = "Bip01 Pelvis";

fn source_biped_aliases() -> HashMap<String, String> {
    let mut aliases = HashMap::from([
        ("ValveBiped.Bip01_Pelvis".into(), "bone_root".into()),
        ("ValveBiped.Bip01_Spine4".into(), "bone_source_spine4".into()),
    ]);
    for row in map_rows() {
        let source_name = match row.sd.as_str() {
            "Bip01 Neck" => "Bip01_Neck1".into(),
            "Bip01 Head" => "Bip01_Head1".into(),
            _ => row.sd.replace(' ', "_"),
        };
        aliases.insert(format!("ValveBiped.{source_name}"), row.sab);
    }
    aliases
}

/// OPG / RAGE 9 (`SKEL_*`) -> canonical internal bone names. Only one primary joint per SD spine
/// and neck bone is aliased so intermediate `SKEL_Spine*`/`SKEL_Neck*` and helper bones (`RB_*`,
/// `BM_*`, `MH_*`, `PH_*`, `SPR_*`, `FB_*`, `FACIAL_*`, `IK_*`) fold cleanly up the GLB node tree
/// via `resolve_sab` without duplicate bind-position warnings.
fn opg_rage9_aliases(nodes: &[SNode]) -> HashMap<String, String> {
    let has = |name: &str| nodes.iter().any(|n| n.name == name);
    let mut aliases = HashMap::new();
    let pick = |aliases: &mut HashMap<String, String>, candidates: &[&str], target: &str| {
        if let Some(&chosen) = candidates.iter().find(|&&c| has(c)) {
            aliases.insert(chosen.to_string(), target.to_string());
        }
    };
    // Root & pelvis (coincident in OPG)
    aliases.insert("SKEL_ROOT".into(), "bone_root".into());
    aliases.insert("SKEL_Pelvis".into(), "bone_root".into());
    // Spine chain matched to Sleeping Dogs Bip01 Spine..Spine3 proportions:
    //   SKEL_Spine_Root/0/1 -> Bip01 Spine
    //   SKEL_Spine2/3       -> Bip01 Spine1
    //   SKEL_Spine4         -> Bip01 Spine2
    //   SKEL_Spine5/6       -> Bip01 Spine3 (`bone_source_spine4`)
    pick(&mut aliases, &["SKEL_Spine_Root", "SKEL_Spine0", "SKEL_Spine1"], "bone_spine1");
    pick(&mut aliases, &["SKEL_Spine2", "SKEL_Spine3"], "bone_bone1");
    aliases.insert("SKEL_Spine4".into(), "bone_chest".into());
    pick(&mut aliases, &["SKEL_Spine5", "SKEL_Spine6"], "bone_source_spine4");
    // Neck & head: SKEL_Neck0/1/2 -> Bip01 Neck; SKEL_Head (+ BM_Head, FB_*, FACIAL_*) -> Bip01 Head
    pick(&mut aliases, &["SKEL_Neck0", "SKEL_Neck1", "SKEL_Neck2"], "bone_neck");
    aliases.insert("SKEL_Head".into(), "bone_head".into());
    // Limbs & fingers (L / R)
    let four_joint_fingers = has("SKEL_L_Finger13") || has("SKEL_R_Finger13");
    for (s, su) in [("l", "L"), ("r", "R")] {
        aliases.insert(format!("SKEL_{su}_Clavicle"), format!("bone_{s}shoulder"));
        aliases.insert(format!("SKEL_{su}_UpperArm"), format!("bone_{s}bicep"));
        aliases.insert(format!("SKEL_{su}_Forearm"), format!("bone_{s}forearm"));
        aliases.insert(format!("SKEL_{su}_Hand"), format!("bone_{s}hand"));
        aliases.insert(format!("SKEL_{su}_Thigh"), format!("bone_{s}thigh"));
        aliases.insert(format!("SKEL_{su}_Calf"), format!("bone_{s}shin"));
        aliases.insert(format!("SKEL_{su}_Foot"), format!("bone_{s}footbone1"));
        // OPG rigs expose toe weights on SKEL_*_Toe0, BM_*_Toe, or MH_*_Toe (coincident siblings under SKEL_*_Foot)
        aliases.insert(format!("SKEL_{su}_Toe0"), format!("bone_{s}footbone2"));
        aliases.insert(format!("BM_{su}_Toe"), format!("bone_{s}footbone2"));
        aliases.insert(format!("MH_{su}_Toe"), format!("bone_{s}footbone2"));
        // Thumb (00/01/02 -> Finger0/01/02)
        for k in 0..3 {
            aliases.insert(format!("SKEL_{su}_Finger0{k}"), format!("bone_{s}thumb{}", k + 1));
        }
        // Index, Middle, Ring, Pinky: RAGE 9 has metacarpal *0 (folds to Hand) + 3 phalanges *1/*2/*3
        let base = if four_joint_fingers { 1 } else { 0 };
        for (fi, fname) in [(1, "index"), (2, "middle"), (3, "ring"), (4, "pinky")] {
            for k in 0..3 {
                aliases.insert(format!("SKEL_{su}_Finger{fi}{}", base + k), format!("bone_{s}{fname}{}", k + 1));
            }
        }
    }
    aliases
}

/// Defensive fallback for detached OPG helper bones (`RB_*`, `BM_*`, `MH_*`, `PH_*`, `SPR_*`,
/// `FB_*`, `FACIAL_*`, `IK_*`) if a GLB has a flattened skeleton without `SKEL_*` ancestors.
fn opg_fallback_bone(name: &str, by_sab: &HashMap<String, (String, Xf)>) -> Option<&'static str> {
    let pick = |b: &'static str| by_sab.contains_key(b).then_some(b);
    if name.starts_with("FB_") || name.starts_with("FACIAL_") || name.contains("Head") {
        return pick("bone_head");
    }
    if name.contains("Neck") || name.contains("Mastoid") {
        return pick("bone_neck");
    }
    let left = name.contains("_L_");
    let right = name.contains("_R_");
    if left || right {
        let lr = |l: &'static str, r: &'static str| pick(if left { l } else { r });
        if name.contains("ForeArm") || name.contains("Forearm") || name.contains("Wrist") || name.contains("Brachioradialis") || name.contains("ElbowLower") {
            return lr("bone_lforearm", "bone_rforearm");
        }
        if name.contains("ArmRoll") || name.contains("UpperArm") || name.contains("Bicep") || name.contains("Tricep") || name.contains("Shoulder") || name.contains("Elbow") {
            return lr("bone_lbicep", "bone_rbicep");
        }
        if name.contains("Clavicle") || name.contains("Deltoid") || name.contains("Scapula") || name.contains("Trapezius") || name.contains("Armpit") || name.contains("ArmPit") || name.contains("Collarbone") {
            return lr("bone_lshoulder", "bone_rshoulder");
        }
        if name.contains("Hand") || name.contains("Finger") {
            return lr("bone_lhand", "bone_rhand");
        }
        if name.contains("Thigh") || name.contains("Quad") || name.contains("Hamstring") || name.contains("Hip") {
            return lr("bone_lthigh", "bone_rthigh");
        }
        if name.contains("Calf") || name.contains("Knee") || name.contains("Ankle") {
            return lr("bone_lshin", "bone_rshin");
        }
        if name.contains("Toe") {
            return lr("bone_lfootbone2", "bone_rfootbone2");
        }
        if name.contains("Foot") || name.contains("Sole") || name.contains("Metatarsal") || name.contains("Heel") {
            return lr("bone_lfootbone1", "bone_rfootbone1");
        }
    }
    if name.contains("Spine5") || name.contains("Spine6") || name.contains("Pectoralis") || name.contains("Sternum") || name.contains("RibUpper") {
        return pick("bone_source_spine4").or_else(|| pick("bone_chest"));
    }
    if name.contains("Spine4") || name.contains("Breast") || name.contains("Cleavage") || name.contains("RibMid") {
        return pick("bone_chest");
    }
    if name.contains("Spine2") || name.contains("Spine3") || name.contains("RibLo") || name.contains("Latissimus") || name.contains("StomachUpper") {
        return pick("bone_bone1");
    }
    if name.contains("Spine0") || name.contains("Spine1") || name.contains("Stomach") {
        return pick("bone_spine1");
    }
    if name.starts_with("RB_") || name.starts_with("BM_") || name.starts_with("MH_") || name.starts_with("PH_") || name.starts_with("SPR_") || name.starts_with("IK_") || name.starts_with("SEC_") {
        return pick("bone_root");
    }
    None
}

struct MapRow {
    sab: String,
    sd: String,
    tip: Option<(String, String)>,
    leaf_rot: Option<String>,
}
fn map_rows() -> Vec<MapRow> {
    let mut v = Vec::new();
    for (a, b, t, l) in MAP {
        let sides: &[(&str, &str)] = if a.contains("{s}") { &[("l", "L"), ("r", "R")] } else { &[("", "")] };
        for (s, su) in sides {
            let f = |x: &str| x.replace("{s}", s).replace("{S}", su);
            v.push(MapRow { sab: f(a), sd: f(b), tip: t.map(|(x, y)| (f(x), f(y))), leaf_rot: l.map(f) });
        }
    }
    v
}

/// per-Saboteur-bone rebind transform (see module doc)
#[derive(Clone)]
struct Xf {
    o_sab: V3,
    o_sd: V3,
    r: M3,
    u: V3,
    k: f32,
    /// scale of the (game Z) height below the bone origin: feet / toes keep the sole on the
    /// ground when the ankle height differs (SD ankle height / Saboteur ankle height)
    zs: f32,
}
impl Xf {
    fn p(&self, v: V3) -> V3 {
        let d = sub(v, self.o_sab);
        let d = add(d, scl(self.u, (self.k - 1.0) * dot(d, self.u)));
        let mut r = m3v(&self.r, d);
        if r[2] < 0.0 {
            r[2] *= self.zs;
        }
        add(self.o_sd, r)
    }
    fn n(&self, v: V3) -> V3 {
        m3v(&self.r, v)
    }
}

struct Rebind {
    /// Saboteur bone -> (Bip01 bone, transform)
    by_sab: HashMap<String, (String, Xf)>,
    source_torso: Option<Xf>,
    report: Vec<String>,
}

fn build_rebind(sab_pos: &HashMap<String, V3>, sd_pos: &HashMap<String, V3>, opg_rage9: bool) -> Result<Rebind, String> {
    let mut rows = map_rows();
    if sab_pos.contains_key("bone_source_spine4") {
        let chest = rows.iter_mut().find(|row| row.sab == "bone_chest").unwrap();
        chest.tip = Some(("bone_source_spine4".into(), "Bip01 Spine3".into()));
        rows.push(MapRow {
            sab: "bone_source_spine4".into(), sd: "Bip01 Spine3".into(),
            tip: Some(("bone_neck".into(), "Bip01 Neck".into())), leaf_rot: None,
        });
    }
    let mut by_sab: HashMap<String, (String, Xf)> = HashMap::new();
    let mut report = Vec::new();
    let g = |m: &HashMap<String, V3>, n: &str| m.get(n).copied().ok_or(format!("bone {n} not found"));
    // pelvis: hip centre -> hip centre, no rotation
    let hs = mid(g(sab_pos, "bone_lthigh")?, g(sab_pos, "bone_rthigh")?);
    let hd = mid(g(sd_pos, "Bip01 L Thigh")?, g(sd_pos, "Bip01 R Thigh")?);
    let px = Xf { o_sab: hs, o_sd: hd, r: I3, u: [0.0, 0.0, 1.0], k: 1.0, zs: 1.0 };
    for r in SAB_ROOTS {
        by_sab.insert(r.to_string(), (PELVIS.into(), px.clone()));
    }
    let source_torso = if sab_pos.contains_key("bone_source_spine4") {
        let a = sub(g(sab_pos, "bone_neck")?, hs);
        let b = sub(g(sd_pos, "Bip01 Neck")?, hd);
        let u = norm(a);
        let w = norm(b);
        report.push(format!("  Source torso: coherent hips-to-neck fit {:.3} -> {:.3} m", len(a), len(b)));
        Some(Xf { o_sab: hs, o_sd: hd, r: rot_between(u, w), u, k: len(b) / len(a).max(1e-6), zs: 1.0 })
    } else {
        None
    };
    report.push(format!("  {:<18} -> {:<22} hip centre {:?} -> {:?}", "root", PELVIS, rnd(hs), rnd(hd)));
    for row in rows.iter().filter(|r| r.tip.is_some()).chain(rows.iter().filter(|r| r.tip.is_none())) {
        let (os, od) = (g(sab_pos, &row.sab)?, g(sd_pos, &row.sd)?);
        let xf = match &row.tip {
            Some((ts, td)) => {
                let (a, b) = (sub(g(sab_pos, ts)?, os), sub(g(sd_pos, td)?, od));
                let (u, w) = (norm(a), norm(b));
                let k = len(b) / len(a).max(1e-6);
                report.push(format!("  {:<18} -> {:<22} len {:.3} -> {:.3} (x{:.2}) turn {:5.1} deg", row.sab, row.sd, len(a), len(b), k, angle_deg(a, b)));
                Xf { o_sab: os, o_sd: od, r: rot_between(u, w), u, k, zs: 1.0 }
            }
            None => {
                let r = match &row.leaf_rot {
                    Some(p) => by_sab.get(p).map(|x| x.1.r).ok_or(format!("leaf {} before {p}", row.sab))?,
                    None => I3,
                };
                report.push(format!("  {:<18} -> {:<22} leaf, offset {:?}", row.sab, row.sd, rnd(sub(od, os))));
                Xf { o_sab: os, o_sd: od, r, u: [0.0, 0.0, 1.0], k: 1.0, zs: 1.0 }
            }
        };
        by_sab.insert(row.sab.clone(), (row.sd.clone(), xf));
    }
    // soles: scale the height below the ankle so the foot bottom stays at the stock ground level
    for s in ["l", "r"] {
        let f = format!("bone_{s}footbone1");
        let t = format!("bone_{s}footbone2");
        let (oz_sab, oz_sd) = (g(sab_pos, &f)?[2], by_sab[&f].1.o_sd[2]);
        let zs = if oz_sab > 0.01 { oz_sd / oz_sab } else { 1.0 };
        if opg_rage9 {
            // OPG toe joints (SKEL_*_Toe0 / BM_*_Toe / MH_*_Toe) sit mid-toebox (~6 cm high),
            // whereas SD Bip01 Toe0 sits on the sole (~7 mm). Align feet with horizontal yaw only
            // so soles remain flat and level on the ground.
            let (os, od) = (g(sab_pos, &f)?, by_sab[&f].1.o_sd);
            let (ts, td) = (g(sab_pos, &t)?, by_sab[&t].1.o_sd);
            let a_xy = [ts[0] - os[0], ts[1] - os[1], 0.0];
            let b_xy = [td[0] - od[0], td[1] - od[1], 0.0];
            let (u, w) = (norm(a_xy), norm(b_xy));
            let k = len(b_xy) / len(a_xy).max(1e-6);
            let xf = Xf { o_sab: os, o_sd: od, r: rot_between(u, w), u, k, zs };
            let sd_f = by_sab[&f].0.clone();
            let sd_t = by_sab[&t].0.clone();
            by_sab.insert(f.clone(), (sd_f, xf.clone()));
            by_sab.insert(t.clone(), (sd_t, xf));
            report.push(format!("  {f}: OPG flat-sole fit ankle {oz_sab:.3} -> {oz_sd:.3} (zs x{zs:.2}), horiz x{k:.2} yaw {:.1} deg", angle_deg(a_xy, b_xy)));
        } else {
            for b in [f.clone(), t] {
                if let Some(x) = by_sab.get_mut(&b) {
                    x.1.zs = zs;
                }
            }
            report.push(format!("  {f}: ankle height {oz_sab:.3} -> {oz_sd:.3}, sole scale x{zs:.2} (foot, toe)"));
        }
    }
    Ok(Rebind { by_sab, source_torso, report })
}

fn rnd(v: V3) -> [f32; 3] {
    v.map(|x| (x * 1000.0).round() / 1000.0)
}

// ------------------------------------------------------------------------------------------
// helper-bone shares measured on the stock donor body

/// (main bone, helper bone, segment start bone, segment end bone): the helper's share of
/// (main + helper) weight as a function of t along start->end, measured on the donor.
const HELPERS: &[(&str, &str, &str, &str)] = &[
    ("Bip01 Spine2", "Bip01 Spine3", "Bip01 Spine2", "Bip01 Neck"),
    ("Bip01 L UpperArm", "Bip01 LUpArmTwist", "Bip01 L UpperArm", "Bip01 L Forearm"),
    ("Bip01 R UpperArm", "Bip01 RUpArmTwist", "Bip01 R UpperArm", "Bip01 R Forearm"),
    ("Bip01 L Forearm", "Bip01 L ForeTwist", "Bip01 L Forearm", "Bip01 L Hand"),
    ("Bip01 R Forearm", "Bip01 R ForeTwist", "Bip01 R Forearm", "Bip01 R Hand"),
];
const BINS: usize = 10;

struct Share {
    main: String,
    helper: String,
    a: V3,
    b: V3,
    /// helper / (main + helper) per t bin
    bins: [f32; BINS],
}
impl Share {
    fn t(&self, p: V3) -> f32 {
        let d = sub(self.b, self.a);
        (dot(sub(p, self.a), d) / dot(d, d).max(1e-9)).clamp(0.0, 0.9999)
    }
}

/// donor body: decoded vertices (game model space) + per-vertex (bone name, weight) lists
fn donor_skin(game: &Path, path: &str) -> Result<(Vec<V3>, Vec<Vec<(String, f32)>>), String> {
    let d = weapon::read_entry(game, "Characters", sd_data::bigfile::path_uid(&format!("{path}.perm.bin")))?;
    let cs = chunk::walk(&d).map_err(|e| format!("{path}: {e:?}"))?;
    let bufs: Vec<sd_data::model::Buffer> = cs.iter().filter_map(sd_data::model::Buffer::parse).collect();
    let pals: HashMap<u32, sd_data::rig::BonePalette> = cs.iter().filter_map(sd_data::rig::BonePalette::parse).map(|p| (p.name_uid, p)).collect();
    let mut pos = Vec::new();
    let mut wts = Vec::new();
    for m in cs.iter().filter_map(sd_data::model::Model::parse) {
        let pal = pals.get(&m.bone_palette_uid).ok_or("donor palette missing")?;
        // all meshes of a stock model share their vertex buffers: decode once
        let Some(mesh) = m.meshes.first() else { continue };
        let find = |u: u32| bufs.iter().find(|b| b.name_uid == u);
        let md = sd_data::model::extract(mesh, find)?;
        let (idx, w) = sd_data::model::skin(mesh, find).ok_or("donor skin")?;
        for (i, p) in md.positions.iter().enumerate() {
            pos.push(*p);
            wts.push((0..4).filter(|&k| w[i][k] > 0.0).map(|k| (pal.bones.get(idx[i][k] as usize).map(|b| b.0.clone()).unwrap_or_default(), w[i][k])).collect());
        }
    }
    Ok((pos, wts))
}

fn stock_shares(game: &Path, sd_pos: &HashMap<String, V3>, rep: &mut Vec<String>) -> Result<Vec<Share>, String> {
    let (pos, wts) = donor_skin(game, DONOR_BODY)?;
    let mut out = Vec::new();
    for (main, helper, a, b) in HELPERS {
        let mut s = Share { main: main.to_string(), helper: helper.to_string(), a: sd_pos[*a], b: sd_pos[*b], bins: [0.0; BINS] };
        let mut acc = [(0f32, 0f32); BINS];
        for (p, w) in pos.iter().zip(&wts) {
            let wm: f32 = w.iter().filter(|x| x.0 == *main).map(|x| x.1).sum();
            let wh: f32 = w.iter().filter(|x| x.0 == *helper).map(|x| x.1).sum();
            if wm + wh < 0.25 {
                continue;
            }
            let bi = (s.t(*p) * BINS as f32) as usize;
            acc[bi].0 += wh;
            acc[bi].1 += wm + wh;
        }
        // bins with < 0.5 total weight: interpolated from the nearest filled bins
        let filled: Vec<usize> = (0..BINS).filter(|&i| acc[i].1 >= 0.5).collect();
        if filled.is_empty() {
            return Err(format!("donor has no {main}/{helper} weights"));
        }
        for i in 0..BINS {
            s.bins[i] = if acc[i].1 >= 0.5 {
                acc[i].0 / acc[i].1
            } else {
                let lo = filled.iter().rev().find(|&&f| f < i);
                let hi = filled.iter().find(|&&f| f > i);
                let v = |f: usize| acc[f].0 / acc[f].1;
                match (lo, hi) {
                    (Some(&a), Some(&b)) => v(a) + (v(b) - v(a)) * (i - a) as f32 / (b - a) as f32,
                    (Some(&a), None) => v(a),
                    (None, Some(&b)) => v(b),
                    _ => 0.0,
                }
            };
        }
        out.push(s);
    }
    // left / right mirror pairs: average (the donor skin is not exactly symmetric)
    for i in 0..out.len() {
        if let Some(j) = out.iter().position(|o| o.main == out[i].main.replace(" L ", " R ") && out[i].main.contains(" L ")) {
            let avg: [f32; BINS] = std::array::from_fn(|k| (out[i].bins[k] + out[j].bins[k]) * 0.5);
            out[i].bins = avg;
            out[j].bins = avg;
        }
    }
    for s in &out {
        rep.push(format!("  donor share {:<18} of {:<16} (t 0..1 along the bone): {}", s.helper, s.main, s.bins.iter().map(|x| format!("{x:.2}")).collect::<Vec<_>>().join(" ")));
    }
    Ok(out)
}

// ------------------------------------------------------------------------------------------
// face rig: SD heads animate the face with 15 `face_ingame_*` bones (children of Bip01 Head,
// lower lips under the jaw) skinned in the head model; no morph targets (specs/CHARACTER.md 8)

/// the 15 facial bones of PrimaryBasicMale / BasicMale that every stock head palette uses
pub const FACE_BONES: &[&str] = &[
    "face_ingame_jaw",
    "face_ingame_l_upper_lip",
    "face_ingame_r_upper_lip",
    "face_ingame_l_lip",
    "face_ingame_r_lip",
    "face_ingame_l_lower_lip",
    "face_ingame_r_lower_lip",
    "face_ingame_l_upper_eyelid",
    "face_ingame_r_upper_eyelid",
    "face_ingame_l_inner_eyebrow",
    "face_ingame_r_inner_eyebrow",
    "face_ingame_l_outer_eyebrow",
    "face_ingame_r_outer_eyebrow",
    "face_ingame_l_eye",
    "face_ingame_r_eye",
];
const JAW: &str = "face_ingame_jaw";
/// stock head whose facial skin weights are transferred (`--face-donor` overrides). Chosen over
/// the template head Dbs_QuickA_Head (its brows carry no weight) and Zodiac_StrikerA_Head (jaw
/// weight above the mouth line on this face) by the transfer report: all 15 bones used, median
/// 4 mm surface distance, clean lip split.
const FACE_DONOR: &str = r"Data\Characters_New\Dbs_QuickB_Head";

/// Saboteur facial joints (glb node tree; the Saboteur ped heads are not skinned to them) that sit
/// on the same facial features as SD face bones: used to place the Saboteur face on the SD face
/// rig (surface / eye-centre points in both rigs; residuals in the build report).
const FACE_LANDMARKS: &[(&str, &str)] = &[
    ("bone_eye_left", "face_ingame_l_eye"),
    ("bone_eye_right", "face_ingame_r_eye"),
    ("bone_lipcorner_left", "face_ingame_l_lip"),
    ("bone_lipcorner_right", "face_ingame_r_lip"),
    ("bone_upperlip_left", "face_ingame_l_upper_lip"),
    ("bone_upperlip_right", "face_ingame_r_upper_lip"),
    ("bone_lowerlip_left", "face_ingame_l_lower_lip"),
    ("bone_lowerlip_right", "face_ingame_r_lower_lip"),
    ("bone_brow_left", "face_ingame_l_inner_eyebrow"),
    ("bone_brow_right", "face_ingame_r_inner_eyebrow"),
    ("bone_outbrow_left", "face_ingame_l_outer_eyebrow"),
    ("bone_outbrow_right", "face_ingame_r_outer_eyebrow"),
];

/// OPG / RAGE 9 facial landmarks: eyeball centroids (computed from eye primitives) + FB_Jaw.
const OPG_FACE_LANDMARKS: &[(&str, &str)] = &[
    ("opg_eye_left", "face_ingame_l_eye"),
    ("opg_eye_right", "face_ingame_r_eye"),
    ("FB_Jaw", "face_ingame_jaw"),
];

fn is_opg_eye_mat(mat_name: &str, base_name: &str) -> bool {
    let ml = mat_name.to_ascii_lowercase();
    let bl = base_name.to_ascii_lowercase();
    bl.contains("eyes") || ml.contains("eyes") || ml.ends_with("_eye") || ml == "eye"
}

/// Compute left (`x >= 0`) and right (`x < 0`) eyeball centroids in SD world space from OPG head GLBs.
fn opg_eye_centroids(glbs: &[SGlb]) -> Option<(V3, V3)> {
    let mut sum = [[0.0f32; 3]; 2];
    let mut cnt = [0u32; 2];
    for g in glbs {
        if !g.opg_rage9 {
            continue;
        }
        for (ni, node) in g.nodes.iter().enumerate() {
            let Some(mi) = node.mesh else { continue };
            let world = g.world(ni);
            for pr in &g.meshes[mi] {
                let Some(m) = pr.material.and_then(|m| g.mats.get(m)) else { continue };
                let bname = m.base.map(|b| g.images[b].0.as_str()).unwrap_or("");
                if !is_opg_eye_mat(&m.name, bname) {
                    continue;
                }
                let mut seen = vec![false; pr.pos.len()];
                for &k in &pr.indices {
                    let ku = k as usize;
                    if seen[ku] {
                        continue;
                    }
                    seen[ku] = true;
                    let p = g.game_point(xpoint(&world, pr.pos[ku]));
                    let s = if p[0] >= 0.0 { 0 } else { 1 };
                    sum[s] = add(sum[s], p);
                    cnt[s] += 1;
                }
            }
        }
    }
    if cnt[0] > 0 && cnt[1] > 0 {
        Some((scl(sum[0], 1.0 / cnt[0] as f32), scl(sum[1], 1.0 / cnt[1] as f32)))
    } else {
        None
    }
}

/// Where the source head joint must land so the source face sits on the SD face bones:
/// SD Head origin + mean landmark residual of the plain joint-to-joint head mapping (a pure
/// translation: the head leaf keeps its orientation). None when the inputs carry no face joints.
fn face_head_target(sab_pos: &HashMap<String, V3>, sd_pos: &HashMap<String, V3>, rep: &mut Vec<String>) -> Option<V3> {
    let (hs, hd) = (*sab_pos.get("bone_head")?, *sd_pos.get("Bip01 Head")?);
    let sab_pairs: Vec<(&str, &str, V3, V3)> = FACE_LANDMARKS.iter().filter_map(|(a, b)| Some((*a, *b, add(hd, sub(*sab_pos.get(*a)?, hs)), *sd_pos.get(*b)?))).collect();
    let (label, eye_l, eye_r, pairs) = if sab_pairs.len() >= 4 {
        ("Saboteur", "bone_eye_left", "bone_eye_right", sab_pairs)
    } else {
        let opg_pairs: Vec<(&str, &str, V3, V3)> = OPG_FACE_LANDMARKS.iter().filter_map(|(a, b)| Some((*a, *b, add(hd, sub(*sab_pos.get(*a)?, hs)), *sd_pos.get(*b)?))).collect();
        if opg_pairs.is_empty() {
            rep.push(format!("face: only {} face landmarks found, head joint mapped joint-to-joint", sab_pairs.len()));
            return None;
        }
        ("OPG", "opg_eye_left", "opg_eye_right", opg_pairs)
    };
    let mut d = [0.0; 3];
    for (_, _, s, t) in &pairs {
        d = add(d, scl(sub(*t, *s), 1.0 / pairs.len() as f32));
    }
    rep.push(format!("face: {label} face -> SD face rig: head joint target {:?} = Bip01 Head {:?} + {:?} (mean of {} landmarks)", rnd(add(hd, d)), rnd(hd), rnd(d), pairs.len()));
    let mut worst = 0f32;
    for (a, b, s, t) in &pairs {
        let r = len(sub(add(*s, d), *t));
        worst = worst.max(r);
        rep.push(format!("  landmark {a:<22} -> {b:<28} before {:.3} m, after {r:.3} m", len(sub(*s, *t))));
    }
    let eye = |m: &HashMap<String, V3>, l: &str, r: &str| Some(len(sub(*m.get(l)?, *m.get(r)?)));
    if let (Some(a), Some(b)) = (eye(sab_pos, eye_l, eye_r), eye(sd_pos, "face_ingame_l_eye", "face_ingame_r_eye")) {
        rep.push(format!("  eye spacing {label} {a:.4} m, SD {b:.4} m (no scale applied); worst landmark residual {worst:.3} m"));
    }
    Some(add(hd, d))
}

/// the stock skinned head: positions, normals, per-vertex (bone, weight), triangles
struct StockHead {
    pos: Vec<V3>,
    nrm: Vec<V3>,
    w: Vec<Vec<(String, f32)>>,
    tris: Vec<[usize; 3]>,
}

fn stock_head(game: &Path, path: &str) -> Result<StockHead, String> {
    let d = weapon::read_entry(game, "Characters", sd_data::bigfile::path_uid(&format!("{path}.perm.bin")))?;
    let cs = chunk::walk(&d).map_err(|e| format!("{path}: {e:?}"))?;
    let bufs: Vec<sd_data::model::Buffer> = cs.iter().filter_map(sd_data::model::Buffer::parse).collect();
    let pals: HashMap<u32, sd_data::rig::BonePalette> = cs.iter().filter_map(sd_data::rig::BonePalette::parse).map(|p| (p.name_uid, p)).collect();
    let find = |u: u32| bufs.iter().find(|b| b.name_uid == u);
    let mut h = StockHead { pos: Vec::new(), nrm: Vec::new(), w: Vec::new(), tris: Vec::new() };
    // the skinned model only (Dbs_QuickA_Head also holds an unskinned 40-triangle `Object001`)
    for m in cs.iter().filter_map(sd_data::model::Model::parse) {
        let Some(pal) = pals.get(&m.bone_palette_uid) else { continue };
        let base = h.pos.len();
        let Some(m0) = m.meshes.first() else { continue };
        let md = sd_data::model::extract(m0, find)?;
        let (idx, w) = sd_data::model::skin(m0, find).ok_or("stock head skin")?;
        let nrm = md.normals.clone().ok_or("stock head normals")?;
        for i in 0..md.positions.len() {
            h.pos.push(md.positions[i]);
            h.nrm.push(nrm[i]);
            h.w.push((0..4).filter(|&k| w[i][k] > 0.0).map(|k| (pal.bones.get(idx[i][k] as usize).map(|b| b.0.clone()).unwrap_or_default(), w[i][k])).collect());
        }
        for mesh in &m.meshes {
            let md = sd_data::model::extract(mesh, find)?;
            for t in md.indices.chunks_exact(3) {
                h.tris.push([base + t[0] as usize, base + t[1] as usize, base + t[2] as usize]);
            }
        }
    }
    if h.tris.is_empty() {
        return Err(format!("{path}: no skinned head model"));
    }
    Ok(h)
}

/// closest point on triangle abc to p (Ericson, Real-Time Collision Detection 5.1.5), as
/// barycentric weights of a, b, c
fn closest_bary(p: V3, a: V3, b: V3, c: V3) -> [f32; 3] {
    let (ab, ac, ap) = (sub(b, a), sub(c, a), sub(p, a));
    let (d1, d2) = (dot(ab, ap), dot(ac, ap));
    if d1 <= 0.0 && d2 <= 0.0 {
        return [1.0, 0.0, 0.0];
    }
    let bp = sub(p, b);
    let (d3, d4) = (dot(ab, bp), dot(ac, bp));
    if d3 >= 0.0 && d4 <= d3 {
        return [0.0, 1.0, 0.0];
    }
    let vc = d1 * d4 - d3 * d2;
    if vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 {
        let v = d1 / (d1 - d3);
        return [1.0 - v, v, 0.0];
    }
    let cp = sub(p, c);
    let (d5, d6) = (dot(ab, cp), dot(ac, cp));
    if d6 >= 0.0 && d5 <= d6 {
        return [0.0, 0.0, 1.0];
    }
    let vb = d5 * d2 - d1 * d6;
    if vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 {
        let w = d2 / (d2 - d6);
        return [1.0 - w, 0.0, w];
    }
    let va = d3 * d6 - d5 * d4;
    if va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 {
        let w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return [0.0, 1.0 - w, w];
    }
    let den = 1.0 / (va + vb + vc);
    let (v, w) = (vb * den, vc * den);
    [1.0 - v - w, v, w]
}

/// stock weights interpolated at the closest stock surface point whose normal faces the same
/// way as the vertex normal (keeps upper / lower lip and inner / outer lid apart), unless that
/// point is > 1 cm farther than the plain closest point. Returns (weights, distance).
fn sample_stock(h: &StockHead, p: V3, n: V3) -> (Vec<(String, f32)>, f32) {
    let mut best: Option<(f32, usize, [f32; 3])> = None;
    let mut any: Option<(f32, usize, [f32; 3])> = None;
    for (ti, t) in h.tris.iter().enumerate() {
        let (a, b, c) = (h.pos[t[0]], h.pos[t[1]], h.pos[t[2]]);
        let bc = closest_bary(p, a, b, c);
        let q = add(add(scl(a, bc[0]), scl(b, bc[1])), scl(c, bc[2]));
        let d = len(sub(p, q));
        let tn = norm(add(add(scl(h.nrm[t[0]], bc[0]), scl(h.nrm[t[1]], bc[1])), scl(h.nrm[t[2]], bc[2])));
        if any.is_none_or(|x| d < x.0) {
            any = Some((d, ti, bc));
        }
        if dot(tn, n) > 0.3 && best.is_none_or(|x| d < x.0) {
            best = Some((d, ti, bc));
        }
    }
    let (d, ti, bc) = match (best, any) {
        (Some(b), Some(a)) if b.0 <= a.0 + 0.01 => b,
        (_, Some(a)) => a,
        _ => return (Vec::new(), f32::MAX),
    };
    let mut w: Vec<(String, f32)> = Vec::new();
    for k in 0..3 {
        for (bn, x) in &h.w[h.tris[ti][k]] {
            add_w(&mut w, bn, x * bc[k]);
        }
    }
    (w, d)
}

fn add_w(w: &mut Vec<(String, f32)>, b: &str, x: f32) {
    match w.iter_mut().find(|y| y.0 == b) {
        Some(y) => y.1 += x,
        None => w.push((b.to_string(), x)),
    }
}

/// drop tiny weights, keep the 4 largest, renormalise
fn top4(w: &mut Vec<(String, f32)>) {
    w.retain(|x| x.1 > 1e-3);
    w.sort_by(|a, b| b.1.partial_cmp(&a.1).unwrap());
    w.truncate(4);
    let t: f32 = w.iter().map(|x| x.1).sum::<f32>().max(1e-6);
    for x in w.iter_mut() {
        x.1 /= t;
    }
}

/// Put the facial bones into the head part's weights:
/// * skin: the face-bone share F of the stock head at the closest matching surface point
///   replaces F of the vertex's own weights (new = (1 - F) * own + F * stock face bones), so the
///   neck / collar blend of the source skin is kept and the face follows jaw / lips / lids / brows;
///   faded out between 1.5 and 3 cm from the stock surface (back of the skull, ears);
/// * eyeballs: 100 % face_ingame_{l,r}_eye by side;
/// * mouth interior: the nearest Saboteur mouth joint decides (teeth_top -> Bip01 Head,
///   teeth_bottom / tongue_mid -> face_ingame_jaw);
/// * rigid meshes (helmet): untouched (Bip01 Head).
fn face_transfer(part: &mut Part, h: &StockHead, mouth: &[(V3, &str)], sd_pos: &HashMap<String, V3>, dir: Option<&Path>, rep: &mut Vec<String>) -> Result<(), String> {
    let is_face = |b: &str| b.starts_with("face_ingame_");
    let (mut hlo, mut hhi) = ([f32::MAX; 3], [f32::MIN; 3]);
    for p in &h.pos {
        for k in 0..3 {
            hlo[k] = hlo[k].min(p[k] - 0.05);
            hhi[k] = hhi[k].max(p[k] + 0.05);
        }
    }
    let lip_z = (sd_pos["face_ingame_l_lip"][2] + sd_pos["face_ingame_r_lip"][2]) * 0.5;
    let has_opg_jaw = part.verts.iter().any(|v| v.opg_jaw_w > 0.0);
    // Precompute exact eyeball centroids before transferring Region::Skin weights so upper-eyelid
    // weighting aligns strictly to the character's actual eye sockets (never under the eyes).
    let mut eye_c = [([0.0f32; 3], 0f32); 2];
    for v in &part.verts {
        if v.region == Region::Eye {
            let s = if v.pos[0] >= 0.0 { 0 } else { 1 };
            eye_c[s].0 = add(eye_c[s].0, v.pos);
            eye_c[s].1 += 1.0;
        }
    }
    let l_eye_c = if eye_c[0].1 > 0.0 { scl(eye_c[0].0, 1.0 / eye_c[0].1) } else { sd_pos["face_ingame_l_eye"] };
    let r_eye_c = if eye_c[1].1 > 0.0 { scl(eye_c[1].0, 1.0 / eye_c[1].1) } else { sd_pos["face_ingame_r_eye"] };
    let mut n_region: BTreeMap<String, usize> = BTreeMap::new();
    let mut dist = Vec::new();
    let mut tsv = String::from("x\ty\tz\tregion\tface_share\tdominant_face_bone\tweights\n");
    for v in part.verts.iter_mut() {
        *n_region.entry(format!("{:?}", v.region)).or_default() += 1;
        match v.region {
            Region::Rigid => {}
            Region::Eye => {
                let s = if v.pos[0] >= 0.0 { 0 } else { 1 };
                v.w = vec![(if s == 0 { "face_ingame_l_eye" } else { "face_ingame_r_eye" }.to_string(), 1.0)];
            }
            Region::Mouth => {
                if has_opg_jaw {
                    let jw = v.opg_jaw_w.clamp(0.0, 1.0);
                    v.w = if jw >= 0.99 {
                        vec![(JAW.to_string(), 1.0)]
                    } else if jw <= 0.01 {
                        vec![("Bip01 Head".to_string(), 1.0)]
                    } else {
                        vec![(JAW.to_string(), jw), ("Bip01 Head".to_string(), 1.0 - jw)]
                    };
                } else {
                    let b = mouth.iter().min_by(|a, b| len(sub(a.0, v.pos)).partial_cmp(&len(sub(b.0, v.pos))).unwrap()).map(|x| x.1).ok_or("no mouth joints")?;
                    v.w = vec![(b.to_string(), 1.0)];
                }
            }
            Region::Skin => {
                if (0..3).any(|k| v.pos[k] < hlo[k] || v.pos[k] > hhi[k]) {
                    // well outside the stock head AABB (> 5 cm, beyond the 3 cm fadeout)
                } else {
                    let (sw, d) = sample_stock(h, v.pos, v.nrm);
                    dist.push(d);
                    let fade = ((0.03 - d) / 0.015).clamp(0.0, 1.0);
                    let fsum: f32 = sw.iter().filter(|x| is_face(&x.0)).map(|x| x.1).sum();
                    let f = fsum * fade;
                    if f > 1e-3 {
                        let mut nw: Vec<(String, f32)> = v.w.iter().map(|(b, x)| (b.clone(), x * (1.0 - f))).collect();
                        for (b, x) in sw.iter().filter(|x| is_face(&x.0)) {
                            add_w(&mut nw, b, f * x / fsum);
                        }
                        top4(&mut nw);
                        v.w = nw;
                    }
                    if has_opg_jaw {
                        // Inner mouth shell & teeth (UV v >= 0.76 inside mouth box) plus recessed
                        // back-facing inner lip lining stay cleanly on Bip01 Head / face_ingame_jaw
                        // with zero lip-bone distortion.
                        let in_mouth_uv = v.uv[1] >= 0.76
                            && v.pos[0].abs() < 0.038
                            && v.pos[2] > lip_z - 0.036
                            && v.pos[2] < lip_z + 0.032;
                        let in_mouth_cavity = in_mouth_uv
                            || (v.pos[0].abs() < 0.032
                                && v.pos[2] > lip_z - 0.028
                                && v.pos[2] < lip_z + 0.022
                                && (v.pos[1] > -0.092 || (v.pos[1] > -0.105 && v.nrm[1] > 0.2)));
                        let is_jaw_bone = |b: &str| matches!(b, JAW | "face_ingame_l_lower_lip" | "face_ingame_r_lower_lip");
                        if in_mouth_cavity {
                            let jw = v.opg_jaw_w.clamp(0.0, 1.0);
                            v.w = if jw >= 0.99 {
                                vec![(JAW.to_string(), 1.0)]
                            } else if jw <= 0.01 {
                                vec![("Bip01 Head".to_string(), 1.0)]
                            } else {
                                vec![(JAW.to_string(), jw), ("Bip01 Head".to_string(), 1.0 - jw)]
                            };
                        } else if v.opg_jaw_w >= 0.35 {
                            let outer_lower_lip = v.nrm[1] <= 0.2 && v.pos[2] >= lip_z - 0.015 && v.pos[0].abs() < 0.032;
                            let mut nw: Vec<(String, f32)> = Vec::with_capacity(v.w.len() + 2);
                            for (b, x) in &v.w {
                                match b.as_str() {
                                    "face_ingame_l_upper_lip" => {
                                        add_w(&mut nw, if outer_lower_lip { "face_ingame_l_lower_lip" } else { JAW }, *x);
                                    }
                                    "face_ingame_r_upper_lip" => {
                                        add_w(&mut nw, if outer_lower_lip { "face_ingame_r_lower_lip" } else { JAW }, *x);
                                    }
                                    _ => add_w(&mut nw, b, *x),
                                }
                            }
                            let jaw_cur: f32 = nw.iter().filter(|(b, _)| is_jaw_bone(b)).map(|(_, x)| *x).sum();
                            let jaw_min = (v.opg_jaw_w * 0.96).min(1.0);
                            if jaw_cur < jaw_min {
                                let delta = jaw_min - jaw_cur;
                                let rem = 1.0 - jaw_cur;
                                let scale = if rem > 1e-6 { (1.0 - jaw_min) / rem } else { 0.0 };
                                for (b, x) in &mut nw {
                                    if !is_jaw_bone(b) {
                                        *x *= scale;
                                    }
                                }
                                if outer_lower_lip {
                                    let l_frac = ((v.pos[0] / 0.010) * 0.5 + 0.5).clamp(0.0, 1.0);
                                    add_w(&mut nw, JAW, delta * 0.45);
                                    add_w(&mut nw, "face_ingame_l_lower_lip", delta * 0.55 * l_frac);
                                    add_w(&mut nw, "face_ingame_r_lower_lip", delta * 0.55 * (1.0 - l_frac));
                                } else {
                                    add_w(&mut nw, JAW, delta);
                                }
                            }
                            top4(&mut nw);
                            v.w = nw;
                        } else if v.opg_jaw_w <= 0.05 && v.pos[2] > lip_z - 0.008 {
                            if v.w.iter().any(|(b, _)| is_jaw_bone(b)) {
                                let outer_upper_lip = v.nrm[1] <= 0.2 && v.pos[2] < lip_z + 0.016 && v.pos[0].abs() < 0.032;
                                let mut nw: Vec<(String, f32)> = Vec::with_capacity(v.w.len() + 2);
                                for (b, x) in &v.w {
                                    match b.as_str() {
                                        "face_ingame_l_lower_lip" => {
                                            add_w(&mut nw, if outer_upper_lip { "face_ingame_l_upper_lip" } else { "Bip01 Head" }, *x);
                                        }
                                        "face_ingame_r_lower_lip" => {
                                            add_w(&mut nw, if outer_upper_lip { "face_ingame_r_upper_lip" } else { "Bip01 Head" }, *x);
                                        }
                                        JAW => add_w(&mut nw, "Bip01 Head", *x),
                                        _ => add_w(&mut nw, b, *x),
                                    }
                                }
                                top4(&mut nw);
                                v.w = nw;
                            }
                        }

                        // Upper-eyelid sanitization & socket-aligned bell-curve weights:
                        // Strip donor upper_eyelid weights everywhere (prevents blinking lower eyelids /
                        // under-eye skin when eye socket Z differs from Dbs_QuickB_Head) and apply a
                        // smooth upper-lid bell strictly above the eyeball slit (dz >= +0.5 mm).
                        let mut stripped = 0.0f32;
                        let mut base_w: Vec<(String, f32)> = Vec::with_capacity(v.w.len() + 1);
                        for (b, x) in &v.w {
                            if matches!(b.as_str(), "face_ingame_l_upper_eyelid" | "face_ingame_r_upper_eyelid") {
                                stripped += *x;
                            } else {
                                add_w(&mut base_w, b, *x);
                            }
                        }
                        if stripped > 0.0 {
                            add_w(&mut base_w, "Bip01 Head", stripped);
                        }
                        let (ec, lid_bone) = if v.pos[0] >= 0.0 {
                            (l_eye_c, "face_ingame_l_upper_eyelid")
                        } else {
                            (r_eye_c, "face_ingame_r_upper_eyelid")
                        };
                        let dx = v.pos[0] - ec[0];
                        let dy = v.pos[1] - ec[1];
                        let dz = v.pos[2] - ec[2];
                        let mut lid_w = 0.0f32;
                        if !in_mouth_cavity
                            && dz >= 0.0005
                            && dz <= 0.0155
                            && dx.abs() <= 0.018
                            && dy <= 0.002
                            && dy >= -0.019
                        {
                            let smooth = |a: f32, b: f32, x: f32| {
                                let t = ((x - a) / (b - a)).clamp(0.0, 1.0);
                                t * t * (3.0 - 2.0 * t)
                            };
                            let tx = 1.0 - smooth(0.006, 0.0175, dx.abs());
                            let tz = 1.0 - smooth(0.0042, 0.0135, dz);
                            let ty_front = 1.0 - smooth(0.0135, 0.0185, -dy);
                            let ty_back = 1.0 - smooth(-0.0030, 0.0015, dy);
                            lid_w = (tx * tz * ty_front * ty_back).clamp(0.0, 1.0);
                        }
                        if lid_w > 0.01 {
                            let mut nw: Vec<(String, f32)> = base_w.into_iter().map(|(b, x)| (b, x * (1.0 - lid_w))).collect();
                            add_w(&mut nw, lid_bone, lid_w);
                            top4(&mut nw);
                            v.w = nw;
                        } else if stripped > 0.0 {
                            top4(&mut base_w);
                            v.w = base_w;
                        }
                    }
                }
            }
        }
        let fs: f32 = v.w.iter().filter(|x| is_face(&x.0)).map(|x| x.1).sum();
        let dom = v.w.iter().filter(|x| is_face(&x.0)).max_by(|a, b| a.1.partial_cmp(&b.1).unwrap()).map(|x| x.0.as_str()).unwrap_or("-");
        tsv.push_str(&format!("{:.4}\t{:.4}\t{:.4}\t{:?}\t{fs:.3}\t{dom}\t{}\n", v.pos[0], v.pos[1], v.pos[2], v.region, v.w.iter().map(|(b, x)| format!("{b}={x:.2}")).collect::<Vec<_>>().join(" ")));
    }
    rep.push(format!("face transfer onto {}: vertex regions {:?}", part.model, n_region));
    dist.sort_by(|a, b| a.partial_cmp(b).unwrap());
    if !dist.is_empty() {
        let q = |f: f32| dist[((dist.len() - 1) as f32 * f) as usize];
        rep.push(format!("  skin vertices to the stock head surface: median {:.4} m, 90% {:.4} m, max {:.4} m", q(0.5), q(0.9), q(1.0)));
    }
    // per face bone: summed weight and vertices it dominates, vs the stock head
    for b in FACE_BONES {
        let (mut n, mut s) = (0, 0f32);
        for v in &part.verts {
            if let Some(x) = v.w.iter().find(|x| x.0 == *b) {
                s += x.1;
                if x.1 >= 0.5 {
                    n += 1;
                }
            }
        }
        let sn: f32 = h.w.iter().flat_map(|w| w.iter()).filter(|x| x.0 == *b).map(|x| x.1).sum();
        rep.push(format!("  {b:<28} weight sum {s:7.1} ({n:4} vertices >= 0.5)   stock head {sn:7.1}"));
    }
    for (s, side) in [(0, "l"), (1, "r")] {
        if eye_c[s].1 > 0.0 {
            let c = scl(eye_c[s].0, 1.0 / eye_c[s].1);
            let b = sd_pos[&format!("face_ingame_{side}_eye")];
            rep.push(format!("  {side} eyeball centroid {:?} vs face_ingame_{side}_eye {:?}: {:.4} m", rnd(c), rnd(b), len(sub(c, b))));
        }
    }
    // lip split check: skin vertices clearly above / below the mouth line on the wrong group
    let jaw_grp = [JAW, "face_ingame_l_lower_lip", "face_ingame_r_lower_lip"];
    let up_grp = ["face_ingame_l_upper_lip", "face_ingame_r_upper_lip", "face_ingame_l_upper_eyelid", "face_ingame_r_upper_eyelid"];
    let grp = |v: &OutVtx, g: &[&str]| v.w.iter().filter(|x| g.contains(&x.0.as_str())).map(|x| x.1).sum::<f32>();
    let jaw_up = part.verts.iter().filter(|v| v.region == Region::Skin && v.pos[2] > lip_z + 0.012 && grp(v, &jaw_grp) > 0.3).count();
    let up_down = part.verts.iter().filter(|v| v.region == Region::Skin && v.pos[2] < lip_z - 0.012 && grp(v, &up_grp) > 0.3).count();
    rep.push(format!("  mouth line z {lip_z:.4}: skin vertices > 1.2 cm above it with jaw/lower-lip weight > 0.3: {jaw_up}; > 1.2 cm below it with upper-lip/eyelid weight > 0.3: {up_down}"));
    let lid_below = part.verts.iter().filter(|v| {
        if v.region != Region::Skin { return false; }
        let ez = if v.pos[0] >= 0.0 { l_eye_c[2] } else { r_eye_c[2] };
        v.pos[2] < ez + 0.0005 && grp(v, &["face_ingame_l_upper_eyelid", "face_ingame_r_upper_eyelid"]) > 0.01
    }).count();
    rep.push(format!("  eyelid check: skin vertices below eyeball slit (z < ez + 0.5 mm) with upper_eyelid weight > 0.01: {lid_below}"));
    if let Some(d) = dir {
        std::fs::create_dir_all(d).map_err(|e| e.to_string())?;
        std::fs::write(d.join("face_weights.tsv"), tsv).map_err(|e| e.to_string())?;
    }
    Ok(())
}

// ------------------------------------------------------------------------------------------
// compile

#[derive(Clone)]
struct OutVtx {
    pos: V3,
    nrm: V3,
    uv: [f32; 2],
    tan: [f32; 4],
    /// (Bip01 bone, weight), up to 4, weights sum to 1
    w: Vec<(String, f32)>,
    /// what the face-rig transfer does with the vertex (`face_transfer`)
    region: Region,
    /// raw OPG `FB_Jaw` weight before `FB_Jaw` folds up to `Bip01 Head` (0.0 for non-OPG)
    opg_jaw_w: f32,
}

/// source surface class of a vertex (first primitive that uses it wins)
#[derive(Clone, Copy, PartialEq, Debug)]
enum Region {
    /// skinned skin / cloth: face weights transferred from the stock head
    Skin,
    /// eyeball (material image `*eyes*`): 100 % on face_ingame_{l,r}_eye
    Eye,
    /// mouth interior (teeth / tongue, image `*mouth*`): upper -> Bip01 Head, lower -> jaw
    Mouth,
    /// unskinned glTF mesh (helmet): stays rigid on its bone
    Rigid,
}

struct OutMesh {
    mat: usize,
    indices: Vec<u32>,
}

struct OutMat {
    name: String,
    /// base / normal image keys into Part::images
    diffuse: String,
    normal: Option<String>,
    skin: bool,
}

pub struct Part {
    pub label: String,
    pub path: String,
    pub model: String,
    verts: Vec<OutVtx>,
    meshes: Vec<OutMesh>,
    mats: Vec<OutMat>,
    /// texture name -> (image, is normal map)
    images: BTreeMap<String, (Rgba, bool)>,
    pub palette: Vec<String>,
}

struct Ctx<'a> {
    rb: &'a Rebind,
    shares: &'a [Share],
    name: String,
    max_tex: usize,
    nm_dx: bool,
    skip_images: Vec<String>,
    image_files: HashMap<String, PathBuf>,
    rep: Vec<String>,
}

fn pow2_fit(img: &Rgba, max: usize) -> Rgba {
    let p = |x: usize| x.next_power_of_two().min(max).max(4);
    let (w, h) = (p(img.w), p(img.h));
    if (w, h) == (img.w, img.h) { img.clone() } else { img.resized(w, h) }
}

fn tex_key(name: &str, img: &str, kind: &str) -> String {
    // e.g. SOLDIER01_CH_NZ_WM_OFFICER_UB_D (upper case; texture uid = hash32 of it)
    format!("{}_{}_{}", name, img.to_ascii_uppercase().replace(|c: char| !c.is_ascii_alphanumeric(), "_"), kind)
}

impl Ctx<'_> {
    fn image(&mut self, g: &SGlb, idx: usize) -> Result<Rgba, String> {
        let (name, data, mime) = &g.images[idx];
        if let Some(f) = self.image_files.get(&name.to_ascii_lowercase()) {
            let (w, h, px) = crate::glb::load_png(f)?;
            return Ok(Rgba { w: w as usize, h: h as usize, px });
        }
        match data {
            Some(b) if mime == "image/png" || b.starts_with(b"\x89PNG") => decode_png_bytes(b).map_err(|e| format!("{}: image {name}: {e}", g.file)),
            _ => Err(format!("{}: image '{name}' ({mime}) is not an embedded PNG; pass --image {name}=<file.png>", g.file)),
        }
    }

    /// vertices of one glb into `part` (primitives sharing a POSITION accessor share vertices)
    fn add_glb(&mut self, g: &SGlb, part: &mut Part) -> Result<(), String> {
        // joint bind positions are not needed here (rebind already built); per mesh node:
        for (ni, node) in g.nodes.iter().enumerate() {
            let Some(mi) = node.mesh else { continue };
            let skin = node.skin.and_then(|s| g.skins.get(s));
            // rigid mesh: bind to the nearest mapped ancestor
            let rigid_bone: Option<String> = if skin.is_none() {
                let mut p = node.parent;
                let mut found = None;
                while let Some(x) = p {
                    if self.rb.by_sab.contains_key(&g.nodes[x].name) {
                        found = Some(g.nodes[x].name.clone());
                        break;
                    }
                    p = g.nodes[x].parent;
                }
                Some(found.ok_or(format!("{}: rigid mesh node {ni} has no mapped ancestor bone", g.file))?)
            } else {
                None
            };
            let world = g.world(ni);
            let name = node.name.to_ascii_lowercase();
            let shared_face_and_hands = matches!(self.name.as_str(), "QUAYUS" | "QUAYROK" | "QUAYPLAYER")
                && name == "us_veteran_01_adam_01_adam.smd";
            let cap = name == "cap.smd";
            let headwear = g.source_biped && (cap || name.ends_with("_cap.smd") || name.contains("headgear")
                || ["ssh40", "gk80", "ushanka", "type65cap"].iter().any(|stem| name.contains(stem)));
            if headwear {
                self.rep.push(format!("  {}: {} rigid on Bip01 Head", g.file, node.name));
            }
            let mut shared: HashMap<(usize, u32), u32> = HashMap::new();
            for (pi, pr) in g.meshes.get(mi).ok_or("mesh index")?.iter().enumerate() {
                let Some(m) = pr.material.and_then(|m| g.mats.get(m)) else {
                    self.rep.push(format!("  {} prim {pi}: no material, skipped", g.file));
                    continue;
                };
                let base = m.base.map(|b| g.images[b].0.clone());
                if m.blend {
                    self.rep.push(format!("  {} prim {pi} ({}): alpha-blended decal ({}), skipped", g.file, m.name, base.as_deref().unwrap_or("-")));
                    continue;
                }
                let Some(bname) = base else {
                    self.rep.push(format!("  {} prim {pi} ({}): no base colour texture, skipped", g.file, m.name));
                    continue;
                };
                if self.skip_images.iter().any(|s| s.eq_ignore_ascii_case(&bname)) {
                    self.rep.push(format!("  {} prim {pi} ({}): image {bname} skipped (--skip-image)", g.file, m.name));
                    continue;
                }
                // material
                let prefix = if g.opg_rage9 { format!("{}_{}", self.name, part.label.to_ascii_uppercase()) } else { self.name.clone() };
                let dkey = tex_key(&prefix, &bname, "D");
                if !part.images.contains_key(&dkey) {
                    let img = self.image(g, m.base.unwrap())?;
                    part.images.insert(dkey.clone(), (pow2_fit(&img, self.max_tex), false));
                }
                let nkey = match m.normal {
                    Some(ni2) => {
                        let k = tex_key(&prefix, &g.images[ni2].0, "N");
                        if !part.images.contains_key(&k) {
                            let mut img = pow2_fit(&self.image(g, ni2)?, self.max_tex);
                            if !self.nm_dx {
                                // glTF / OpenGL (+Y) -> game / D3D (-Y) green [same rule as weapon-model]
                                for p in img.px.chunks_exact_mut(4) {
                                    p[1] = 255 - p[1];
                                }
                            }
                            part.images.insert(k.clone(), (img, true));
                        }
                        Some(k)
                    }
                    None => None,
                };
                let ml = m.name.to_ascii_lowercase();
                let bl = bname.to_ascii_lowercase();
                let opg_hair = g.opg_rage9 && (ml.contains("hair") || bl.contains("hair"));
                let region = if skin.is_none() || opg_hair {
                    Region::Rigid
                } else if bl.contains("eyes") || (g.opg_rage9 && is_opg_eye_mat(&m.name, &bname)) {
                    Region::Eye
                } else if bl.contains("mouth") || (g.opg_rage9 && (ml.contains("mouth") || ml.contains("teeth") || bl.contains("teeth") || ml.contains("tongue"))) {
                    Region::Mouth
                } else {
                    Region::Skin
                };
                let skin_mat = bl.ends_with("_hd") || bl.contains("eyes") || bl.contains("mouth")
                    || (g.opg_rage9 && (ml.contains("skin") || ml.contains("head") || bl.contains("skin") || bl.contains("face") || opg_hair));
                let mi_out = match part.mats.iter().position(|x| x.diffuse == dkey && x.normal == nkey) {
                    Some(i) => i,
                    None => {
                        part.mats.push(OutMat { name: format!("{}|{}|{}.{}.ufg", prefix, part.mats.len(), bname.to_ascii_uppercase(), self.name.to_ascii_lowercase()), diffuse: dkey, normal: nkey, skin: skin_mat });
                        part.mats.len() - 1
                    }
                };
                // vertices
                let mut map_v = |k: u32| -> Result<u32, String> {
                    if let Some(&o) = shared.get(&(pr.pos_acc, k)) {
                        return Ok(o);
                    }
                    let ku = k as usize;
                    let (p_raw, n_raw) = if skin.is_some() && !g.opg_rage9 { (pr.pos[ku], pr.nrm.as_ref().map(|n| n[ku]).unwrap_or([0.0, 1.0, 0.0])) } else { (xpoint(&world, pr.pos[ku]), xdir(&world, pr.nrm.as_ref().map(|n| n[ku]).unwrap_or([0.0, 1.0, 0.0]))) };
                    let (p, n) = (g.game_point(p_raw), cv(n_raw));
                    // Preserve raw OPG FB_Jaw weight before FB_Jaw folds up to Bip01 Head
                    let opg_jaw_w: f32 = if g.opg_rage9 && !headwear && !opg_hair {
                        match (skin, &pr.joints, &pr.weights) {
                            (Some((joints, _)), Some(js), Some(ws)) => {
                                let (mut jaw_sum, mut tot) = (0.0f32, 0.0f32);
                                for q in 0..4 {
                                    let wq = ws[ku][q];
                                    if wq > 0.0 {
                                        tot += wq;
                                        if let Some(&jn) = joints.get(js[ku][q] as usize) {
                                            if g.nodes[jn].name == "FB_Jaw" {
                                                jaw_sum += wq;
                                            }
                                        }
                                    }
                                }
                                if tot > 1e-6 { jaw_sum / tot } else { 0.0 }
                            }
                            _ => 0.0,
                        }
                    } else {
                        0.0
                    };
                    // Source / OPG / Saboteur influences
                    let infl: Vec<(String, f32)> = if headwear || opg_hair {
                        vec![("bone_head".into(), 1.0)]
                    } else { match (skin, &pr.joints, &pr.weights) {
                        (Some((joints, _)), Some(js), Some(ws)) => (0..4)
                            .filter(|&q| ws[ku][q] > 0.0)
                            .map(|q| {
                                let jn = joints.get(js[ku][q] as usize).ok_or("joint index out of skin")?;
                                Ok((resolve_sab(g, *jn, &self.rb.by_sab)?, ws[ku][q]))
                            })
                            .collect::<Result<Vec<_>, String>>()?,
                        (Some(_), _, _) => return Err(format!("{}: skinned mesh without JOINTS_0/WEIGHTS_0", g.file)),
                        (None, _, _) => vec![(rigid_bone.clone().unwrap(), 1.0)],
                    } };
                    let ws: f32 = infl.iter().map(|x| x.1).sum::<f32>().max(1e-6);
                    let mut np = [0.0; 3];
                    let mut nn = [0.0; 3];
                    let mut sdw: Vec<(String, f32)> = Vec::new();
                    for (b, w) in &infl {
                        let (sd, xf) = &self.rb.by_sab[b];
                        // Source and OPG garments span several curved torso joints. Fit the trunk as a
                        // continuous surface while retaining each vertex's native spine weights.
                        let fit = if (g.source_biped || g.opg_rage9) && matches!(sd.as_str(),
                            "Bip01 Pelvis" | "Bip01 Spine" | "Bip01 Spine1" | "Bip01 Spine2" | "Bip01 Spine3") {
                            self.rb.source_torso.as_ref().unwrap_or(xf)
                        } else {
                            xf
                        };
                        np = add(np, scl(fit.p(p), w / ws));
                        nn = add(nn, scl(fit.n(n), w / ws));
                        match sdw.iter_mut().find(|x| x.0 == *sd) {
                            Some(x) => x.1 += w / ws,
                            None => sdw.push((sd.clone(), w / ws)),
                        }
                    }
                    if headwear {
                        let head = self.rb.by_sab["bone_head"].1.o_sd;
                        let incheon = self.name.starts_with("QUAY") || self.name.starts_with("QCPLA");
                        if incheon {
                            let soft_hat = cap || name.contains("ushanka") || name.ends_with("_cap.smd")
                                || name.contains("type65cap");
                            let fitted_steel = name.contains("ssh40") || name.contains("gk80");
                            let (width, depth, lift, crown) = if self.name == "QUAYROK" {
                                (1.045, 1.036, 0.041, 0.10)
                            } else if cap {
                                (1.005, 1.025, 0.053, 0.19)
                            } else if fitted_steel {
                                (1.025, 1.075, 0.031, 0.08)
                            } else if soft_hat {
                                (1.02, 1.04, 0.035, 0.22)
                            } else {
                                (1.02, 1.035, 0.009, 0.0)
                            };
                            np[0] = head[0] + (np[0] - head[0]) * width;
                            np[1] = head[1] + (np[1] - head[1]) * depth;
                            if fitted_steel { np[1] += 0.033; }
                            else if name.contains("nkorean_cap") { np[1] += 0.023; }
                            else if self.name == "QUAYROK" { np[1] += 0.017; }
                            np[2] += lift + (np[2] - head[2]).max(0.0) * crown;
                        } else {
                            np[0] = head[0] + (np[0] - head[0]) * if cap { 1.10 } else { 1.045 };
                            np[2] += if cap { 0.045 } else { 0.01 };
                        }
                    }
                    if g.source_biped && !headwear &&
                        (self.name.starts_with("QUAY") || self.name.starts_with("QCPLA")) &&
                        (name.contains("dress") || name.contains("sweater") || name.contains("jacket") ||
                            name.contains("reference") || name.contains("riflemen gear")) {
                        let neck = self.rb.by_sab["bone_neck"].1.o_sd;
                        let dx = np[0] - neck[0];
                        let dy = np[1] - neck[1];
                        let dz = np[2] - neck[2];
                        // Recenter only the collar opening around the target skeleton.
                        let collar = (1.0 - dz.abs() / 0.11).max(0.0) *
                            (1.0 - (dx * dx + dy * dy).sqrt() / 0.18).max(0.0);
                        np[0] -= dx * 0.18 * collar;
                        np[1] -= dy * 0.24 * collar;
                    }
                    // helper bones (Spine3, twists): donor share at this point of the bone
                    let mut extra = Vec::new();
                    for s in self.shares {
                        if (g.source_biped || g.opg_rage9) && s.helper == "Bip01 Spine3" && self.rb.by_sab.contains_key("bone_source_spine4") {
                            continue;
                        }
                        if let Some(x) = sdw.iter_mut().find(|x| x.0 == s.main) {
                            let f = s.bins[(s.t(np) * BINS as f32) as usize];
                            let h = x.1 * f;
                            x.1 -= h;
                            extra.push((s.helper.clone(), h));
                        }
                    }
                    for (b, w) in extra {
                        match sdw.iter_mut().find(|x| x.0 == b) {
                            Some(x) => x.1 += w,
                            None => sdw.push((b, w)),
                        }
                    }
                    sdw.retain(|x| x.1 > 1e-4);
                    sdw.sort_by(|a, b| b.1.partial_cmp(&a.1).unwrap());
                    sdw.truncate(4);
                    let t: f32 = sdw.iter().map(|x| x.1).sum();
                    for x in &mut sdw {
                        x.1 /= t;
                    }
                    let uv = pr.uv.as_ref().map(|u| u[ku]).unwrap_or([0.0, 0.0]);
                    part.verts.push(OutVtx { pos: np, nrm: norm(nn), uv, tan: [1.0, 0.0, 0.0, 1.0], w: sdw, region, opg_jaw_w });
                    let o = (part.verts.len() - 1) as u32;
                    shared.insert((pr.pos_acc, k), o);
                    Ok(o)
                };
                let mut idx = Vec::with_capacity(pr.indices.len());
                for face in pr.indices.chunks_exact(3) {
                    if shared_face_and_hands && face.iter().all(|&k| {
                        let source = pr.pos[k as usize];
                        let point = if skin.is_some() { source } else { xpoint(&world, source) };
                        g.game_point(point)[2] > 1.38
                    }) {
                        continue;
                    }
                    for &k in face {
                        idx.push(map_v(k)?);
                    }
                }
                if idx.is_empty() { continue; }
                match part.meshes.iter_mut().find(|x| x.mat == mi_out) {
                    Some(x) => x.indices.extend(idx),
                    None => part.meshes.push(OutMesh { mat: mi_out, indices: idx }),
                }
            }
        }
        Ok(())
    }
}

/// Saboteur / Source / OPG joint node -> mapped bone name (itself, or its nearest mapped ancestor)
fn resolve_sab(g: &SGlb, node: usize, by_sab: &HashMap<String, (String, Xf)>) -> Result<String, String> {
    let mut p = Some(node);
    while let Some(x) = p {
        if by_sab.contains_key(&g.nodes[x].name) {
            return Ok(g.nodes[x].name.clone());
        }
        p = g.nodes[x].parent;
    }
    if g.opg_rage9 {
        if let Some(fb) = opg_fallback_bone(&g.nodes[node].name, by_sab) {
            return Ok(fb.to_string());
        }
    }
    Err(format!("{}: joint '{}' has no mapped bone", g.file, g.nodes[node].name))
}

/// Bind-pose joint positions (game frame) from all glbs: skins first (inverse IBM),
/// then node world transforms for bones only present as nodes.
fn saboteur_joints(glbs: &[SGlb], rep: &mut Vec<String>) -> HashMap<String, V3> {
    let mut m: HashMap<String, V3> = HashMap::new();
    for g in glbs {
        for (si, (joints, ibm)) in g.skins.iter().enumerate() {
            let skin_world = if g.opg_rage9 {
                g.nodes.iter().position(|n| n.skin == Some(si)).map(|ni| g.world(ni))
            } else {
                None
            };
            for (k, &jn) in joints.iter().enumerate() {
                if let Some(w) = inv4(&ibm[k]) {
                    let w = match skin_world {
                        Some(sw) => sd_data::havok::mul(&sw, &w),
                        None => w,
                    };
                    let p = g.game_point([w[3][0], w[3][1], w[3][2]]);
                    let n = &g.nodes[jn].name;
                    match m.get(n) {
                        Some(q) if len(sub(*q, p)) > 0.002 => rep.push(format!("  warning: joint {n} bind differs between files by {:.4} m", len(sub(*q, p)))),
                        Some(_) => {}
                        None => {
                            m.insert(n.clone(), p);
                        }
                    }
                }
            }
        }
    }
    for g in glbs {
        for (i, n) in g.nodes.iter().enumerate() {
            if !m.contains_key(&n.name) && (n.name.starts_with("bone_") || (g.opg_rage9 && (n.name.starts_with("FB_") || n.name.starts_with("FACIAL_")))) {
                let w = g.world(i);
                m.insert(n.name.clone(), g.game_point([w[3][0], w[3][1], w[3][2]]));
            }
        }
    }
    // node-tree bind vs skin bind (rigid meshes use the node tree): report the head
    for g in glbs {
        if g.skins.is_empty() {
            if let Some(i) = g.nodes.iter().position(|n| n.name == "bone_head") {
                let w = g.world(i);
                let p = g.game_point([w[3][0], w[3][1], w[3][2]]);
                if let Some(q) = m.get("bone_head") {
                    rep.push(format!("  {}: node-tree bone_head vs skin bind: {:.4} m", g.file, len(sub(p, *q))));
                }
            }
        }
    }
    m
}

// ------------------------------------------------------------------------------------------
// writers

fn buffer_payload(name: &str, kind: u8, elem: u32, count: u32, data: &[u8]) -> Vec<u8> {
    let mut p = vec![0u8; 0x130 + data.len()];
    res_header(&mut p, hash32(name), TYPE_BUFFER, name);
    p[0x58] = kind;
    w32(&mut p, 0x5C, data.len() as u32);
    wrel(&mut p, 0x60, 0x130);
    w32(&mut p, 0x68, elem);
    w32(&mut p, 0x6C, count);
    wrel(&mut p, 0x70, 0x110);
    wrel(&mut p, 0x90, 0x120);
    w32(&mut p, 0x110, 77);
    wf(&mut p, 0x114, 99.0);
    w32(&mut p, 0x120, 66);
    wf(&mut p, 0x124, 11.0);
    p[0x130..].copy_from_slice(data);
    p
}

/// BonePalette (chunk 982456DB) [N layout from DBS_QUICKA_SKIN_HEAD/BODY.BonePalette]:
/// +0x58 u32 NumPalettes 1, +0x5C u32 n, +0x60/+0x68/+0x70 qOffset64 -> names (char[64] x n),
/// uids (hash32_upper x n), second uid table (same values), +0x80 u8[160] index remap
/// (identity, 0xFF fill), names at 0x120.
pub fn palette_payload(name: &str, bones: &[String]) -> Result<Vec<u8>, String> {
    let n = bones.len();
    if n == 0 || n > 160 {
        return Err(format!("palette {name}: {n} bones (1..160)"));
    }
    let names = 0x120;
    let uids = names + 64 * n;
    let full = uids + 4 * n;
    let mut p = vec![0u8; full + 4 * n];
    res_header(&mut p, hash32(name), TYPE_PALETTE, name);
    w32(&mut p, 0x58, 1);
    w32(&mut p, 0x5C, n as u32);
    wrel(&mut p, 0x60, names);
    wrel(&mut p, 0x68, uids);
    wrel(&mut p, 0x70, full);
    for i in 0..160 {
        p[0x80 + i] = if i < n { i as u8 } else { 0xFF };
    }
    for (i, b) in bones.iter().enumerate() {
        if b.len() >= 64 {
            return Err(format!("bone name {b} too long"));
        }
        p[names + 64 * i..names + 64 * i + b.len()].copy_from_slice(b.as_bytes());
        w32(&mut p, uids + 4 * i, hash32_upper(b));
        w32(&mut p, full + 4 * i, hash32_upper(b));
    }
    Ok(p)
}

struct MeshRec {
    material: u32,
    index_start: u32,
    prims: u32,
}

fn model_payload(name: &str, aabb: (V3, V3), palette: u32, ib: u32, vb: [u32; 3], meshes: &[MeshRec]) -> Vec<u8> {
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
    w32(&mut p, 0x98 + 0x18, palette);
    wrel(&mut p, 0xB8, 0x160);
    w32(&mut p, 0xC0, n as u32);
    wrel(&mut p, 0xC8, 0x150);
    wrel(&mut p, 0x130, 0x140);
    w32(&mut p, 0x140, 66);
    wf(&mut p, 0x144, 11.0);
    wrel(&mut p, 0x150, size);
    for (i, m) in meshes.iter().enumerate() {
        let at = m0 + i * 0x110;
        wrel(&mut p, 0x160 + 8 * i, at);
        w32(&mut p, at + 0x18, m.material);
        w32(&mut p, at + 0x38, VDECL_SKINNED);
        w32(&mut p, at + 0x58, ib);
        w32(&mut p, at + 0x78, vb[0]);
        w32(&mut p, at + 0x98, vb[1]);
        w32(&mut p, at + 0xB8, vb[2]);
        w32(&mut p, at + 0xE0, 3);
        w32(&mut p, at + 0xE4, m.index_start);
        w32(&mut p, at + 0xE8, m.prims);
    }
    p
}

/// Material = byte copy of a stock character material (HK_CHARACTER, sbCharacterLook, detail
/// normal texBump2, texAmbientDiffuseMask, texDamage BLOODSPLATTER, ...) with a new name and the
/// texDiffuse / texSpecular / texBump resources replaced (direct-texture style, no placeholders).
fn material_from(template: &[u8], name: &str, diffuse: u32, spec: u32, bump: Option<u32>) -> Result<Vec<u8>, String> {
    let mut p = template.to_vec();
    let n = r32(&p, 0x70) as usize;
    if 0x80 + n * 0x38 > p.len() {
        return Err("template material: bad param count".into());
    }
    let uid = hash32_upper(name);
    w32(&mut p, 0x18, uid);
    p[0x34..0x58].fill(0);
    let d = debug_name(name);
    p[0x34..0x34 + d.len()].copy_from_slice(d.as_bytes());
    let (td, ts, tb) = (hash32("texDiffuse"), hash32("texSpecular"), hash32("texBump"));
    let mut seen = [false; 3];
    for i in 0..n {
        let o = 0x80 + i * 0x38;
        let pn = r32(&p, o);
        let v = if pn == td {
            seen[0] = true;
            Some(diffuse)
        } else if pn == ts {
            seen[1] = true;
            Some(spec)
        } else if pn == tb {
            seen[2] = true;
            bump
        } else {
            None
        };
        if let Some(v) = v {
            w32(&mut p, o + 0x28, v);
        }
    }
    if !(seen[0] && seen[1] && seen[2]) {
        return Err("template material lacks texDiffuse/texSpecular/texBump".into());
    }
    Ok(p)
}

/// stock material payload by debug-name prefix from a stock model file
fn stock_material(game: &Path, path: &str, idx: usize) -> Result<Vec<u8>, String> {
    let d = weapon::read_entry(game, "Characters", sd_data::bigfile::path_uid(&format!("{path}.perm.bin")))?;
    let cs = chunk::walk(&d).map_err(|e| format!("{path}: {e:?}"))?;
    cs.iter().filter(|c| c.uid == CHUNK_MATERIAL).nth(idx).map(|c| c.data().to_vec()).ok_or(format!("{path}: material {idx} missing"))
}

pub struct Built {
    /// (game path, bytes)
    pub files: Vec<(String, Vec<u8>)>,
}

fn build_part(part: &mut Part, game: &Path, rep: &mut Vec<String>) -> Result<Built, String> {
    if part.verts.len() > 0xFFFF {
        return Err(format!("{}: {} vertices (u16 index limit)", part.model, part.verts.len()));
    }
    // tangents (game convention), per mesh over the shared vertex set
    {
        let mut vt: Vec<weapon::Vtx> = part.verts.iter().map(|v| weapon::Vtx { pos: v.pos, nrm: v.nrm, uv: v.uv, tan: [0.0; 4] }).collect();
        let all: Vec<u32> = part.meshes.iter().flat_map(|m| m.indices.iter().copied()).collect();
        weapon::compute_tangents(&mut vt, &all);
        for (o, v) in part.verts.iter_mut().zip(vt) {
            o.tan = v.tan;
        }
    }
    // palette in first-use order
    let mut pal: Vec<String> = Vec::new();
    for v in &part.verts {
        for (b, _) in &v.w {
            if !pal.contains(b) {
                pal.push(b.clone());
            }
        }
    }
    if pal.len() > 160 {
        return Err(format!("{}: {} palette bones", part.model, pal.len()));
    }
    part.palette = pal.clone();
    let pal_name = format!("{}.BonePalette", part.model);
    let ib_name = format!("{}.IndexBuffer", part.model);
    let vb_names = [0, 1, 2].map(|s| format!("{}.VertexBuffer.VertexDecl.Skinned.{s}.0", part.model));

    // textures: diffuse DXT1, normal DXN, one specular per part
    let spec_name = format!("{}_{}_S", part.model.split('_').next().unwrap_or("X"), part.label.to_ascii_uppercase());
    let mut texs: Vec<TexIn> = Vec::new();
    for (k, (img, normal)) in &part.images {
        texs.push(if *normal { TexIn { name: k.clone(), format: 9, mips: bc::normal_mips(img), alpha_state: ALPHA_NONE } } else {
            let mut o = img.clone();
            for a in o.px.iter_mut().skip(3).step_by(4) {
                *a = 255;
            }
            TexIn { name: k.clone(), format: 1, mips: bc::colour_mips(&o), alpha_state: ALPHA_NONE }
        });
    }
    // [choice] low, neutral specular (stock bodies ship a per-character _S map)
    texs.push(TexIn { name: spec_name.clone(), format: 1, mips: bc::colour_mips(&Rgba::new(32, 32, [56, 56, 56, 255])), alpha_state: ALPHA_NONE });
    let flat_n: Option<String> = if part.mats.iter().any(|m| m.normal.is_none()) {
        let k = format!("{}_FLAT_N", part.model.split('_').next().unwrap_or("X"));
        let k = format!("{}_{}", k, part.label.to_ascii_uppercase());
        texs.push(TexIn { name: k.clone(), format: 9, mips: bc::normal_mips(&Rgba::new(16, 16, [128, 128, 255, 255])), alpha_state: ALPHA_NONE });
        Some(k)
    } else {
        None
    };

    // materials from stock templates (skin: head material; cloth: body material #0)
    let t_skin = stock_material(game, DONOR_HEAD, 0)?;
    // cloth: DBS body material #1 (|3|, detail normal DM_DENIM02_N); #0 is the skin-detail one
    let t_cloth = stock_material(game, DONOR_BODY, 1)?;
    let mut out = Vec::new();
    for m in &part.mats {
        let bump = m.normal.as_ref().or(flat_n.as_ref()).map(|n| hash32(n));
        out.extend(chunk_bytes(CHUNK_MATERIAL, material_from(if m.skin { &t_skin } else { &t_cloth }, &m.name, hash32(&m.diffuse), hash32(&spec_name), bump)?));
    }
    out.extend(chunk_bytes(CHUNK_PALETTE, palette_payload(&pal_name, &pal)?));
    // geometry, meshes sorted by material
    part.meshes.sort_by_key(|m| m.mat);
    let mut idx = Vec::new();
    let mut recs = Vec::new();
    for m in &part.meshes {
        let start = idx.len() / 2;
        for &i in &m.indices {
            idx.extend((i as u16).to_le_bytes());
        }
        recs.push(MeshRec { material: hash32_upper(&part.mats[m.mat].name), index_start: start as u32, prims: (m.indices.len() / 3) as u32 });
    }
    let (mut s0, mut s1, mut s2) = (Vec::new(), Vec::new(), Vec::new());
    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
    for v in &part.verts {
        for k in 0..3 {
            s0.extend(v.pos[k].to_le_bytes());
            lo[k] = lo[k].min(v.pos[k]);
            hi[k] = hi[k].max(v.pos[k]);
        }
        s0.extend(0f32.to_le_bytes()); // FLOAT4 w = 0 as stock [N]
        s0.extend([byte4n(v.nrm[0]), byte4n(v.nrm[1]), byte4n(v.nrm[2]), 0xFF]);
        s0.extend([byte4n(v.tan[0]), byte4n(v.tan[1]), byte4n(v.tan[2]), if v.tan[3] < 0.0 { 0x00 } else { 0xFF }]);
        // weights quantised to sum exactly 255 (largest remainder on the first)
        let mut bi = [0u8; 4];
        let mut bw = [0u8; 4];
        let mut sum = 0i32;
        for (q, (b, w)) in v.w.iter().enumerate() {
            bi[q] = pal.iter().position(|x| x == b).unwrap() as u8;
            bw[q] = (w * 255.0).round().clamp(0.0, 255.0) as u8;
            sum += bw[q] as i32;
        }
        bw[0] = (bw[0] as i32 + 255 - sum).clamp(0, 255) as u8;
        s1.extend(bi);
        s1.extend(bw);
        s2.extend(f16(v.uv[0]).to_le_bytes());
        s2.extend(f16(v.uv[1]).to_le_bytes());
    }
    let n = part.verts.len() as u32;
    out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&ib_name, 1, 2, (idx.len() / 2) as u32, &idx)));
    out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vb_names[0], 0, 24, n, &s0)));
    out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vb_names[1], 0, 8, n, &s1)));
    out.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vb_names[2], 0, 4, n, &s2)));
    out.extend(chunk_bytes(CHUNK_MODEL, model_payload(&part.model, (lo, hi), hash32(&pal_name), hash32(&ib_name), vb_names.clone().map(|s| hash32(&s)), &recs)));
    let ts = format!("{}_TS00", part.path);
    let (tp, tt) = weapon::build_texture_set(&texs, &format!("{ts}.temp.bin"));
    rep.push(format!(
        "  part {}: model {} ({:08X}) {} verts {} tris {} meshes {} materials, palette {} bones, AABB {:?}..{:?}, {} textures",
        part.label,
        part.model,
        hash32_upper(&part.model),
        n,
        idx.len() / 6,
        recs.len(),
        part.mats.len(),
        pal.len(),
        rnd(lo),
        rnd(hi),
        texs.len()
    ));
    for t in &texs {
        rep.push(format!("    texture {} {:08X} {}x{} fmt {} mips {}", t.name, hash32(&t.name.to_ascii_uppercase()), t.mips[0].w, t.mips[0].h, t.format, t.mips.len()));
    }
    Ok(Built { files: vec![(format!("{}.perm.bin", part.path), out), (format!("{ts}.perm.bin"), tp), (format!("{ts}.temp.bin"), tt)] })
}

// ------------------------------------------------------------------------------------------
// stock rig

pub fn load_char_rig(game: &Path, name: &str) -> Result<(Vec<u8>, sd_data::rig::Rig), String> {
    let d = weapon::read_entry(game, "Characters", sd_data::bigfile::path_uid(RIGS_FILE))?;
    let cs = chunk::walk(&d).map_err(|e| format!("CharacterRigs walk: {e:?}"))?;
    let c = cs.iter().find(|c| c.uid == weapon::CHUNK_RIG && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).ok_or(format!("rig {name} not in {RIGS_FILE}"))?;
    let rig = sd_data::rig::Rig::parse(c)?.ok_or("not a rig")?;
    Ok((c.data().to_vec(), rig))
}

/// inverse model-space matrices stored in the rig (row-major, translation row 3), for the check
/// that the Havok reference pose is the skin bind pose
fn rig_inverse(payload: &[u8], nb: usize) -> Option<Vec<[f32; 16]>> {
    let hs = r32(payload, 0x5C) as usize;
    let after = sd_data::rig::HAVOK_OFFSET + hs;
    let nmm = r32(payload, 0x80) as usize;
    let ncm = r32(payload, 0x90) as usize;
    // [N] the matrix table is 16-aligned (PrimaryBasicMale: tables end at 0x396C, matrices at 0x3970)
    let at = align16(after + nb * 12 + nmm * 8 + ncm * 8);
    (0..nb).map(|i| payload.get(at + i * 64..at + i * 64 + 64).map(|b| std::array::from_fn(|k| f32::from_le_bytes(b[k * 4..k * 4 + 4].try_into().unwrap())))).collect()
}

// ------------------------------------------------------------------------------------------
// validation (read back with sd-data, compare with the donor structure)

fn validate(game: &Path, built: &[(String, Vec<u8>)], parts: &[Part], rig: &sd_data::rig::Rig, sd_pos: &HashMap<String, V3>, face: bool, rep: &mut Vec<String>) -> Result<(), String> {
    let mut bad = Vec::new();
    // donor chunk order: Materials..., BonePalette, IndexBuffer, VB0..2, Model (Dbs_QuickA_Body)
    let donor = weapon::read_entry(game, "Characters", sd_data::bigfile::path_uid(&format!("{DONOR_BODY}.perm.bin")))?;
    let dcs = chunk::walk(&donor).map_err(|e| format!("{e:?}"))?;
    let dorder: Vec<u32> = dcs.iter().map(|c| c.uid).filter(|&u| u != CHUNK_MATERIAL).collect();
    let dmodel = dcs.iter().find_map(sd_data::model::Model::parse).ok_or("donor model")?;
    let dmat_names: Vec<u32> = {
        let p = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL).unwrap().data();
        (0..r32(p, 0x70) as usize).map(|i| r32(p, 0x80 + i * 0x38)).collect()
    };
    for part in parts {
        let (_, perm) = built.iter().find(|f| f.0 == format!("{}.perm.bin", part.path)).ok_or("perm missing")?;
        let cs = chunk::walk(perm).map_err(|e| format!("{}: {e:?}", part.path))?;
        let order: Vec<u32> = cs.iter().map(|c| c.uid).filter(|&u| u != CHUNK_MATERIAL).collect();
        if order != dorder {
            bad.push(format!("{}: chunk order {:08X?} differs from donor {:08X?}", part.label, order, dorder));
        }
        if cs.iter().any(|c| c.data_offset != 0 || c.chunk_size % 16 != 0) {
            bad.push(format!("{}: chunk not 16-aligned", part.label));
        }
        let bufs: Vec<sd_data::model::Buffer> = cs.iter().filter_map(sd_data::model::Buffer::parse).collect();
        let pal = cs.iter().find_map(sd_data::rig::BonePalette::parse).ok_or("palette unreadable")?;
        let model = cs.iter().find_map(sd_data::model::Model::parse).ok_or("model unreadable")?;
        if model.name_uid != hash32_upper(&part.model) || model.bone_palette_uid != pal.name_uid {
            bad.push(format!("{}: model uid / palette handle", part.label));
        }
        for m in cs.iter().filter(|c| c.uid == CHUNK_MATERIAL) {
            let p = m.data();
            let names: Vec<u32> = (0..r32(p, 0x70) as usize).map(|i| r32(p, 0x80 + i * 0x38)).collect();
            let ok = names == dmat_names || names.len() == 9; // body (10) or head (9) template
            if !ok {
                bad.push(format!("{}: material {} param table differs from the templates", part.label, m.resource_name().unwrap_or("")));
            }
        }
        // palette bones exist in the rig
        for (b, u) in &pal.bones {
            if !rig.skeleton.bones.iter().any(|x| x == b) || *u != hash32_upper(b) {
                bad.push(format!("{}: palette bone {b} not in rig {}", part.label, rig.name));
            }
        }
        // face rig: the head palette carries all 15 face_ingame_* bones (as every stock head)
        if face && part.label == "Head" {
            let missing: Vec<&str> = FACE_BONES.iter().copied().filter(|b| !pal.bones.iter().any(|x| x.0 == *b)).collect();
            if !missing.is_empty() {
                bad.push(format!("{}: face bones missing from the palette: {}", part.label, missing.join(", ")));
            }
            rep.push(format!("  read-back {}: face rig {}/{} face_ingame bones in the palette", part.label, FACE_BONES.len() - missing.len(), FACE_BONES.len()));
        }
        let find = |u: u32| bufs.iter().find(|b| b.name_uid == u);
        let mut tris = 0;
        let mut centroid: HashMap<String, (V3, f32)> = HashMap::new();
        for mesh in &model.meshes {
            if mesh.vdecl_uid != VDECL_SKINNED || mesh.vdecl_uid != dmodel.meshes[0].vdecl_uid {
                bad.push(format!("{}: vertex decl {:08X}", part.label, mesh.vdecl_uid));
            }
            let md = sd_data::model::extract(mesh, find)?;
            let (ji, jw) = sd_data::model::skin(mesh, find).ok_or("skin streams unreadable")?;
            tris += md.indices.len() / 3;
            for &i in &md.indices {
                let i = i as usize;
                let s: f32 = jw[i].iter().sum();
                if (s - 1.0).abs() > 0.01 {
                    bad.push(format!("{}: vertex {i} weight sum {s}", part.label));
                    break;
                }
                for k in 0..4 {
                    if jw[i][k] > 0.0 && ji[i][k] as usize >= pal.bones.len() {
                        bad.push(format!("{}: vertex {i} blend index {} >= palette {}", part.label, ji[i][k], pal.bones.len()));
                    }
                }
                let k = (0..4).max_by(|&a, &b| jw[i][a].partial_cmp(&jw[i][b]).unwrap()).unwrap();
                let e = centroid.entry(pal.bones[ji[i][k] as usize].0.clone()).or_insert(([0.0; 3], 0.0));
                e.0 = add(e.0, md.positions[i]);
                e.1 += 1.0;
            }
            if let Some(t) = &md.tangents {
                if t.len() != md.positions.len() {
                    bad.push("tangent count".into());
                }
            }
        }
        if tris != part.meshes.iter().map(|m| m.indices.len() / 3).sum::<usize>() {
            bad.push(format!("{}: triangle count read back {tris}", part.label));
        }
        // geometric sanity: vertices dominated by a bone lie near that bone (within 0.35 m)
        let mut worst = (String::new(), 0f32);
        for (b, (s, n)) in &centroid {
            let c = scl(*s, 1.0 / n);
            let bp = sd_pos[b];
            let d = len(sub(c, bp));
            if d > worst.1 {
                worst = (b.clone(), d);
            }
            if d > 0.35 {
                bad.push(format!("{}: centroid of vertices on {b} is {d:.2} m from the bone", part.label));
            }
        }
        rep.push(format!("  read-back {}: {} meshes, {tris} tris, palette {} bones (all in rig), farthest dominant-bone centroid {} {:.3} m", part.label, model.meshes.len(), pal.bones.len(), worst.0, worst.1));
        // texture set read-back
        let (_, tp) = built.iter().find(|f| f.0 == format!("{}_TS00.perm.bin", part.path)).ok_or("ts missing")?;
        let (_, tt) = built.iter().find(|f| f.0 == format!("{}_TS00.temp.bin", part.path)).ok_or("ts temp missing")?;
        let tcs = chunk::walk(tp).map_err(|e| format!("{e:?}"))?;
        let tdh = weapon::texture_data_uid(&format!("{}_TS00.temp.bin", part.path));
        let mut tex_uids = Vec::new();
        for c in tcs.iter().filter(|c| c.uid == CHUNK_TEXTURE) {
            let p = c.data();
            let (pos, size) = (u64::from_le_bytes(p[0x80..0x88].try_into().unwrap()) as usize, r32(p, 0x78) as usize);
            if r32(p, 0xB0) != tdh || pos + size > tt.len() {
                bad.push(format!("{}: texture {} data handle / range", part.label, c.resource_name().unwrap_or("")));
            }
            tex_uids.push(c.resource_uid().unwrap_or(0));
        }
        // every material texture resource resolves to our set, or is a stock shared one
        for m in cs.iter().filter(|c| c.uid == CHUNK_MATERIAL) {
            let p = m.data();
            for i in 0..r32(p, 0x70) as usize {
                let o = 0x80 + i * 0x38;
                let pn = r32(p, o);
                if [hash32("texDiffuse"), hash32("texSpecular"), hash32("texBump")].contains(&pn) && !tex_uids.contains(&r32(p, o + 0x28)) {
                    bad.push(format!("{}: material {} texture {:08X} not in its texture set", part.label, m.resource_name().unwrap_or(""), r32(p, o + 0x28)));
                }
            }
        }
    }
    if bad.is_empty() {
        Ok(())
    } else {
        for b in &bad {
            eprintln!("FAIL {b}");
        }
        Err(format!("CHARACTER_MODEL_VERIFY FAILED ({} problems)", bad.len()))
    }
}

/// Wavefront OBJ of the compiled parts in the game bind pose (for a visual check) + the rig joints
fn preview_obj(dir: &Path, parts: &[Part], sd_pos: &HashMap<String, V3>) -> Result<(), String> {
    std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    let mut s = String::from("# sdpack character-model preview: game model space (Z up, faces -Y)\n");
    let mut base = 1;
    for p in parts {
        s.push_str(&format!("o {}\n", p.model));
        for v in &p.verts {
            s.push_str(&format!("v {} {} {}\nvt {} {}\n", v.pos[0], v.pos[1], v.pos[2], v.uv[0], 1.0 - v.uv[1]));
        }
        for m in &p.meshes {
            for t in m.indices.chunks_exact(3) {
                s.push_str(&format!("f {0}/{0} {1}/{1} {2}/{2}\n", t[0] + base, t[1] + base, t[2] + base));
            }
        }
        base += p.verts.len() as u32;
    }
    std::fs::write(dir.join("character_preview.obj"), s).map_err(|e| e.to_string())?;
    let mut j = String::new();
    let mut names: Vec<_> = sd_pos.keys().collect();
    names.sort();
    for n in names {
        let p = sd_pos[n];
        j.push_str(&format!("{n}\t{:.4}\t{:.4}\t{:.4}\n", p[0], p[1], p[2]));
    }
    std::fs::write(dir.join("rig_joints.tsv"), j).map_err(|e| e.to_string())
}

// ------------------------------------------------------------------------------------------
// command

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}
fn args_all(args: &[String], flag: &str) -> Vec<String> {
    args.iter().enumerate().filter(|(_, a)| *a == flag).filter_map(|(i, _)| args.get(i + 1).cloned()).collect()
}
fn list(s: &str) -> Vec<String> {
    s.split(',').map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).collect()
}

pub fn cmd(args: &[String], game_default: &str) -> Result<(), String> {
    let name = arg(args, "--name").ok_or("missing --name (model name prefix, e.g. SOLDIER01)")?;
    let dir = arg(args, "--dir").ok_or("missing --dir (e.g. Data\\Mods\\Soldier)")?;
    let stem = arg(args, "--stem").ok_or("missing --stem (file stem, e.g. Soldier)")?;
    let out = PathBuf::from(arg(args, "--out").ok_or("missing --out")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let rig_name = arg(args, "--rig").unwrap_or_else(|| "PrimaryBasicMale".into());
    let max_tex: usize = arg(args, "--max-tex").map(|s| s.parse().map_err(|_| "bad --max-tex")).transpose()?.unwrap_or(512);
    if !dir.to_ascii_lowercase().starts_with("data\\mods\\") {
        return Err("--dir must be under Data\\Mods\\ (additive rule)".into());
    }
    if name.len() > 16 || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') {
        return Err("--name: up to 16 chars [A-Za-z0-9_]".into());
    }
    let mut image_files = HashMap::new();
    for kv in args_all(args, "--image") {
        let (k, v) = kv.split_once('=').ok_or("--image <glb image name>=<file.png>")?;
        image_files.insert(k.trim().to_ascii_lowercase(), PathBuf::from(v.trim()));
    }
    let head = arg(args, "--head");
    let mut part_specs = Vec::new();
    if let Some(head) = &head {
        part_specs.push(("Head", head.clone()));
    }
    part_specs.push(("Body", arg(args, "--body").ok_or("missing --body")?));
    let mut rep = Vec::new();

    // inputs
    let mut glbs_by_part: Vec<(String, Vec<SGlb>)> = Vec::new();
    for (label, files) in &part_specs {
        let mut v = Vec::new();
        for f in list(files) {
            v.push(load_glb(Path::new(&f))?);
        }
        glbs_by_part.push((label.to_string(), v));
    }
    let all: Vec<&SGlb> = glbs_by_part.iter().flat_map(|x| x.1.iter()).collect();
    // joints from all inputs (owned copies of the slices for the helper)
    let mut sab_pos = {
        let mut m = HashMap::new();
        for (_, v) in &glbs_by_part {
            for (k, p) in saboteur_joints(v, &mut rep) {
                m.entry(k).or_insert(p);
            }
        }
        m
    };
    if let Some((_, head_glbs)) = glbs_by_part.iter().find(|(label, _)| label == "Head") {
        if let Some((le, re)) = opg_eye_centroids(head_glbs) {
            sab_pos.insert("opg_eye_left".into(), le);
            sab_pos.insert("opg_eye_right".into(), re);
        }
    }
    rep.push(format!("inputs: {}", all.iter().map(|g| g.file.as_str()).collect::<Vec<_>>().join(", ")));
    let (rig_payload, rig) = load_char_rig(&game, &rig_name)?;
    let ms = rig.skeleton.model_space();
    let sd_pos: HashMap<String, V3> = rig.skeleton.bones.iter().zip(&ms).map(|(b, m)| (b.clone(), [m[3][0], m[3][1], m[3][2]])).collect();
    // rig check: stored inverse bind == inverse(reference pose)
    if let Some(inv) = rig_inverse(&rig_payload, rig.skeleton.bones.len()) {
        let mut worst = 0f32;
        let mut off = Vec::new();
        for (i, (m, iv)) in ms.iter().zip(&inv).enumerate() {
            // row-major inverse: p_local = p * Inv (translation row 3) -> bone origin maps to 0
            let o = [m[3][0], m[3][1], m[3][2]];
            let l = [0, 1, 2].map(|c| o[0] * iv[c] + o[1] * iv[4 + c] + o[2] * iv[8 + c] + iv[12 + c]);
            let b = &rig.skeleton.bones[i];
            if len(l) > 0.001 {
                off.push(format!("{b} {:.3}", len(l)));
            }
            if b.starts_with("Bip01") || b.starts_with("face_") {
                worst = worst.max(len(l));
            }
        }
        rep.push(format!("rig {} ({} bones): stored inverse bind vs Havok reference pose, max origin error over Bip01/face bones {worst:.5} m", rig.name, rig.skeleton.bones.len()));
        if !off.is_empty() {
            rep.push(format!("  bones whose stored inverse bind differs from the reference pose: {}", off.join(", ")));
        }
        if worst > 0.001 {
            for l in &rep {
                println!("{l}");
            }
            return Err(format!("rig {}: inverse bind table does not match the reference pose ({worst} m)", rig.name));
        }
    }
    // face rig: place the source face on the SD face bones (moves the head joint target; the
    // neck stretches to it) unless --no-face
    let face = head.is_some() && !args.iter().any(|a| a == "--no-face");
    let mut sd_rb = sd_pos.clone();
    let source_head = glbs_by_part.iter()
        .any(|(label, inputs)| label == "Head" && inputs.iter().any(|g| g.source_biped));
    let opg_head = glbs_by_part.iter()
        .any(|(label, inputs)| label == "Head" && inputs.iter().any(|g| g.opg_rage9));
    let face = face && if source_head {
        rep.push("face: Source head uses the native joint position and donor facial skin weights".into());
        true
    } else if let Some(target) = face_head_target(&sab_pos, &sd_pos, &mut rep) {
        sd_rb.insert("Bip01 Head".into(), target);
        true
    } else if opg_head {
        rep.push("face: OPG head has no eye/jaw landmarks; using native joint position and donor facial skin weights".into());
        true
    } else {
        false
    };
    let any_opg = all.iter().any(|g| g.opg_rage9);
    let rb = build_rebind(&sab_pos, &sd_rb, any_opg)?;
    rep.push("bone map (Saboteur -> Bip01), rebind per bone:".into());
    rep.extend(rb.report.iter().cloned());
    let shares = stock_shares(&game, &sd_pos, &mut rep)?;
    let mut ctx = Ctx { rb: &rb, shares: &shares, name: name.clone(), max_tex, nm_dx: args.iter().any(|a| a == "--nm-dx"), skip_images: arg(args, "--skip-image").map(|s| list(&s)).unwrap_or_default(), image_files, rep: Vec::new() };
    let mut parts = Vec::new();
    for (label, gl) in &glbs_by_part {
        let path = format!("{dir}\\{stem}{label}");
        if path.len() + 5 >= 48 {
            return Err(format!("{path}_TS00: longer than 47 chars (TrueCrowd request buffer)"));
        }
        let mut part = Part { label: label.clone(), path, model: format!("{}_SKIN_{}", name, label.to_ascii_uppercase()), verts: Vec::new(), meshes: Vec::new(), mats: Vec::new(), images: BTreeMap::new(), palette: Vec::new() };
        for g in gl {
            ctx.add_glb(g, &mut part)?;
        }
        if part.verts.is_empty() {
            return Err(format!("part {label}: no geometry"));
        }
        parts.push(part);
    }
    rep.append(&mut ctx.rep);
    if face {
        let hx = &rb.by_sab.get("bone_head").ok_or("bone_head not mapped")?.1;
        let mut mouth = Vec::new();
        if source_head || opg_head {
            let lips = mid(sd_pos["face_ingame_l_lip"], sd_pos["face_ingame_r_lip"]);
            mouth.push((add(lips, [0.0, 0.0, 0.006]), "Bip01 Head"));
            mouth.push((add(lips, [0.0, 0.0, -0.006]), JAW));
        } else {
            for (j, b) in [("bone_teeth_top", "Bip01 Head"), ("bone_teeth_bottom", JAW), ("bone_tongue_mid", JAW)] {
                mouth.push((hx.p(*sab_pos.get(j).ok_or(format!("face: Saboteur joint {j} missing"))?), b));
            }
        }
        let donor = arg(args, "--face-donor").unwrap_or_else(|| FACE_DONOR.into());
        let sh = stock_head(&game, &donor)?;
        rep.push(format!("face donor head: {donor} ({} vertices, {} triangles)", sh.pos.len(), sh.tris.len()));
        let pv = arg(args, "--preview").map(PathBuf::from);
        for p in parts.iter_mut().filter(|p| p.label == "Head") {
            face_transfer(p, &sh, &mouth, &sd_pos, pv.as_deref(), &mut rep)?;
        }
    }
    let mut files = Vec::new();
    for p in &mut parts {
        files.extend(build_part(p, &game, &mut rep)?.files);
    }
    for p in &parts {
        rep.push(format!("  palette {}: {}", p.model, p.palette.join(", ")));
    }
    for l in &rep {
        println!("{l}");
    }
    weapon::collision_check(&game, &files)?;
    for (gp, d) in &files {
        let f = weapon::out_file(&out, gp);
        std::fs::create_dir_all(f.parent().unwrap()).map_err(|e| e.to_string())?;
        std::fs::write(&f, d).map_err(|e| format!("{}: {e}", f.display()))?;
        println!("wrote {} ({} bytes) uid {:08X}", f.display(), d.len(), sd_data::bigfile::path_uid(gp));
    }
    if let Some(pv) = arg(args, "--preview") {
        preview_obj(Path::new(&pv), &parts, &sd_pos)?;
        println!("preview: {}\\character_preview.obj", pv);
    }
    let mut vrep = Vec::new();
    let r = validate(&game, &files, &parts, &rig, &sd_pos, face, &mut vrep);
    for l in &vrep {
        println!("{l}");
    }
    r?;
    for p in &parts {
        println!("truecrowd part {} = {}:1:0  (path {}, texture set {}_TS00)", p.label, p.model, p.path, p.path);
    }
    println!("CHARACTER_MODEL_VERIFY PASSED ({} parts, {} files)", parts.len(), files.len());
    Ok(())
}
