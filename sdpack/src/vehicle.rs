//! `sdpack vehicle-model`: a rigid-part car glTF (The Saboteur vehicle export) -> a NEW Sleeping
//! Dogs car: body file (materials, BonePalette, skinned body model, collision bundle, parkour /
//! edge records, rig), wheel file and texture set, all under new names/uids, derived from a stock
//! donor car (default `625MHC01`). Spec: specs/VEHICLE.md (formats, alignment, what is [N]/[I]).
//!
//!   sdpack vehicle-model <in.glb> --name CITROEN15 --path "Data\Mods\Citroen\Citroen15"
//!       --out <src dir> [--donor 625MHC01] [--donor-path "Data\Vehicles_New\625MHC01"]
//!       [--donor-wheel "Data\Vehicles_New\WheelStyle13"] [--scale 0.892] [--game <dir>]
//!
//! Writes (under <src dir>, by game path):
//!   <path>.perm.bin          Materials, BonePalette, body model <NAME>_MT00_BODY_A (VehicleUVNTC +
//!                            VehicleGlassUV2NTC, skinned to the rig through the palette),
//!                            collision (E5150CC0 x3, CollisionMeshBundle, BDE53ECA x4), RigResource
//!   <path>Wheel.perm.bin     wheel material + model <NAME>WHEEL_A (UVNTC, tyre mask in COLOR0.a)
//!   <path>_ts001.perm/.temp  textures <NAME>_D / _P1_D / _P2_D / _N / _S
//!   (+ empty .temp.bin for both model files, as stock)
//!
//! Alignment (all [choice], printed in the log): glTF native frame (Y up, +Z forward, +X left)
//! -> game (+X forward, +Y left, Z up): game = s * (z, x, y) + (dx, 0, 0); s = --scale (default
//! 0.892 = SD stock wheel radius 0.33 m / Saboteur tyre radius 0.370 m: SD's cars are built
//! slightly under real size, the Saboteur mesh ~7 % over; length then equals the donor's); dx puts the
//! axle midpoint on the donor's. The steering wheel is mirrored to the right-hand-drive side
//! (stock driver seat / enter animations are RHD). Rig = donor rig, same bones/hierarchy/
//! rotations, translations refitted to the Citroen (wheels, axles, doors, hood, trunk, steering,
//! seats, feet, lights, exhaust); all other root bones and the collision geometry follow an
//! axis-wise affine map donor body AABB -> Citroen body AABB (ground fixed).

use crate::bc::{self, Rgba};
use crate::glb::{self, AlphaMode, Glb};
use crate::weapon::{self, chunk_bytes, compute_tangents, debug_name, read_entry, TexIn, Vtx, CHUNK_BUFFER, CHUNK_MATERIAL, CHUNK_MODEL, CHUNK_RIG, CHUNK_TEXTURE, CHUNK_TEXTURE_DATA};
use sd_data::chunk::{self, Chunk};
use sd_data::hash::{hash32, hash32_upper};
use sd_data::havok::{self, Packfile, Ptr};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};

const CHUNK_BONEPAL: u32 = 0x9824_56DB;
const CHUNK_COLL_BUNDLE: u32 = 0xBD22_6A08;
/// [I] unnamed resource (type E5150EE3) named `<M>_Body_P` / `_DoorX01_P`: footprint records
const CHUNK_EDGES: u32 = 0xE515_0CC0;
/// ParkourContainer (TheoryEngine resource_uid.hh), named `<M>_Body_P` / `_DoorX01_P`
const CHUNK_PARKOUR: u32 = 0xBDE5_3ECA;
const TYPE_BUFFER: u32 = 0x92CD_EC8F;
const TYPE_MODEL: u32 = 0xA2AD_CD77;
const TYPE_MATERIAL: u32 = 0xB4C2_6312;
const VDECL_VEH: u32 = 0xE234_EF7A; // VertexDecl.VehicleUVNTC
const VDECL_GLASS: u32 = 0xD08F_F31A; // VertexDecl.VehicleGlassUV2NTC
const VDECL_UVNTC: u32 = 0x911E_1A51; // VertexDecl.UVNTC (wheels)
const RASTER_DOUBLE_SIDED: u32 = 0x940F_B8EC;
const ALPHA_NONE: u32 = 0x2782_CCE6;

type M4 = [[f32; 4]; 4];

fn r32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn rf(b: &[u8], o: usize) -> f32 {
    f32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn w32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}
fn wf(b: &mut [u8], o: usize, v: f32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}
fn wrel(b: &mut [u8], at: usize, target: usize) {
    b[at..at + 8].copy_from_slice(&((target as i64 - at as i64) as u64).to_le_bytes());
}
fn rel(b: &[u8], o: usize) -> Option<usize> {
    let v = i64::from_le_bytes(b.get(o..o + 8)?.try_into().unwrap());
    if v == 0 {
        return None;
    }
    usize::try_from(o as i64 + v).ok().filter(|&t| t < b.len())
}
fn align16(x: usize) -> usize {
    (x + 15) & !15
}
fn res_header(p: &mut [u8], uid: u32, type_uid: u32, name: &str) {
    w32(p, 0x18, uid);
    w32(p, 0x30, type_uid);
    p[0x34..0x58].fill(0);
    let d = debug_name(name);
    p[0x34..0x34 + d.len()].copy_from_slice(d.as_bytes());
}
/// rename a copied resource payload (uid + debug name)
fn rename(p: &mut [u8], uid: u32, name: &str) {
    let t = r32(p, 0x30);
    res_header(p, uid, t, name);
}
fn f16(x: f32) -> u16 {
    // same rounding as weapon.rs (IEEE half, round half up)
    let b = x.to_bits();
    let sign = ((b >> 16) & 0x8000) as u16;
    let e = ((b >> 23) & 0xFF) as i32;
    let m = b & 0x7F_FFFF;
    if e == 0xFF {
        return sign | 0x7C00;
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
fn sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn add(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn norm(a: [f32; 3]) -> [f32; 3] {
    let l = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt().max(1e-12);
    [a[0] / l, a[1] / l, a[2] / l]
}
fn d2(a: [f32; 3], b: [f32; 3]) -> f32 {
    let d = sub(a, b);
    d[0] * d[0] + d[1] * d[1] + d[2] * d[2]
}
/// rigid inverse of a column-major matrix (rotation + translation; rig bones have unit scale)
fn rigid_inv(m: &M4) -> M4 {
    let mut r = [[0.0; 4]; 4];
    for c in 0..3 {
        for k in 0..3 {
            r[c][k] = m[k][c];
        }
    }
    for k in 0..3 {
        r[3][k] = -(0..3).map(|c| r[c][k] * m[3][c]).sum::<f32>();
    }
    r[3][3] = 1.0;
    r
}
fn mtrans(m: &M4) -> [f32; 3] {
    [m[3][0], m[3][1], m[3][2]]
}

/// The Saboteur name hash (tools/native_assets/formats.py `pandemic_hash`).
pub fn pandemic_hash(s: &str) -> u32 {
    let mut v: u32 = 0x811C_9DC5;
    for c in s.bytes() {
        v = (v ^ (c | 0x20) as u32).wrapping_mul(0x0100_0193);
    }
    (v ^ 0x2A).wrapping_mul(0x0100_0193)
}

fn saboteur_names() -> HashMap<u32, String> {
    let mut n: Vec<String> = [
        "bone_root", "bone_steering", "hp_centerofmass", "hp_buoyancy", "hp_engine", "hp_radiator", "hp_exhaust1", "hp_exhaust2", "hp_driverseat",
        "hp_passengerseat1", "hp_passengerseat2", "hp_passengerseat3", "hp_door_driver", "hp_door_passenger1", "hp_door_passenger2", "hp_door_passenger3",
        "sparetire_pristine", "sparetire_damage", "trunk_pristine", "trunk_damage", "grille_pristine", "grille_damage", "plate_pristine", "plate_damage",
        "window_rear_pristine", "window_rear_damage", "windshield_front_pristine", "windshield_front_damage", "windshield_rear_pristine", "windshield_rear_damage",
        "bumper_f_pristine", "bumper_f_damage", "bumper_r_pristine", "bumper_r_damage", "headlight_l_pristine", "headlight_l_damage", "headlight_r_pristine",
        "headlight_r_damage", "hood_l_pristine", "hood_l_damage", "hood_r_pristine", "hood_r_damage",
    ]
    .iter()
    .map(|s| s.to_string())
    .collect();
    for c in ["fl", "fr", "rl", "rr"] {
        for p in ["wheel_{}", "wheel_{}_pristine", "wheel_{}_damage", "door_{}_pristine", "door_{}_damage", "fender_{}_pristine", "fender_{}_damage"] {
            n.push(p.replace("{}", c));
        }
    }
    n.into_iter().map(|s| (pandemic_hash(&s), s)).collect()
}

// ------------------------------------------------------------------------------------------
// glb side

#[derive(Clone, Copy, PartialEq, Eq, Debug, Hash, PartialOrd, Ord)]
enum Cls {
    Paint1,
    Paint2,
    Misc,
    Glass,
}

struct Prim {
    node: usize,
    prim: usize,
    cls: Cls,
    double_sided: bool,
    /// rig bone name the triangles are skinned to, or None for wheels
    bone: Option<&'static str>,
    wheel: Option<&'static str>,
    steer: bool,
}

struct Sab {
    g: Glb,
    j: Value,
    /// node -> resolved Saboteur name (or the hex hash)
    names: Vec<String>,
}

fn glb_json(path: &Path) -> Result<Value, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let jl = r32(&d, 12) as usize;
    serde_json::from_slice(d.get(20..20 + jl).ok_or("glb json")?).map_err(|e| e.to_string())
}

impl Sab {
    fn load(path: &Path) -> Result<Sab, String> {
        let g = glb::load(path)?;
        let j = glb_json(path)?;
        let known = saboteur_names();
        let names = (0..g.nodes.len())
            .map(|i| {
                let h = j["nodes"][i]["extras"]["saboteurBoneHash"].as_str().and_then(|s| u32::from_str_radix(s, 16).ok());
                match h {
                    Some(h) => known.get(&h).cloned().unwrap_or(format!("{h:08X}")),
                    None => g.nodes[i].name.clone(),
                }
            })
            .collect();
        Ok(Sab { g, j, names })
    }
    fn node(&self, name: &str) -> Option<usize> {
        self.names.iter().position(|n| n.eq_ignore_ascii_case(name))
    }
    fn pos(&self, name: &str) -> Result<[f32; 3], String> {
        let i = self.node(name).ok_or(format!("glb has no node {name}"))?;
        Ok(mtrans(&self.g.world(i)))
    }
    fn ancestors(&self, i: usize) -> Vec<usize> {
        let mut v = Vec::new();
        let mut p = self.g.nodes[i].parent;
        while let Some(x) = p {
            v.push(x);
            p = self.g.nodes[x].parent;
        }
        v
    }
    /// world-space vertices of one primitive (native frame)
    fn world_prim(&self, node: usize, prim: usize) -> (Vec<[f32; 3]>, Vec<[f32; 3]>, Vec<[f32; 2]>, Vec<u32>) {
        let w = self.g.world(node);
        let p = &self.g.meshes[self.g.nodes[node].mesh.unwrap()][prim];
        let pos = p.positions.iter().map(|&v| glb::xform_point(&w, v)).collect();
        let nrm = match &p.normals {
            Some(n) => n.iter().map(|&v| norm(glb::xform_dir(&w, v))).collect(),
            None => vec![[0.0, 1.0, 0.0]; p.positions.len()],
        };
        let uv = p.uv0.clone().unwrap_or_else(|| vec![[0.0; 2]; p.positions.len()]);
        (pos, nrm, uv, p.indices.clone())
    }
}

/// keep only the vertices a primitive's triangles use (Saboteur primitives index a vertex pool
/// shared by several materials)
fn compact(pos: Vec<[f32; 3]>, nrm: Vec<[f32; 3]>, uv: Vec<[f32; 2]>, idx: Vec<u32>) -> (Vec<[f32; 3]>, Vec<[f32; 3]>, Vec<[f32; 2]>, Vec<u32>) {
    let mut map: HashMap<u32, u32> = HashMap::new();
    let (mut p2, mut n2, mut u2) = (Vec::new(), Vec::new(), Vec::new());
    let mut i2 = Vec::with_capacity(idx.len());
    for &i in &idx {
        let k = *map.entry(i).or_insert_with(|| {
            p2.push(pos[i as usize]);
            n2.push(nrm[i as usize]);
            u2.push(uv[i as usize]);
            (p2.len() - 1) as u32
        });
        i2.push(k);
    }
    (p2, n2, u2, i2)
}

/// Shift each triangle's uv by whole tiles so it lies in [0,1] where it fits (same texels under
/// wrap addressing; correct under clamp addressing too). Vertices shared by triangles needing
/// different shifts are duplicated.
fn uv_tile_shift(pos: &mut Vec<[f32; 3]>, nrm: &mut Vec<[f32; 3]>, uv: &mut Vec<[f32; 2]>, idx: &mut [u32]) {
    let mut map: HashMap<(u32, i32, i32), u32> = HashMap::new();
    for t in idx.chunks_exact_mut(3) {
        let su = t.iter().map(|&i| uv[i as usize][0]).fold(f32::MAX, f32::min).floor() as i32;
        let sv = t.iter().map(|&i| uv[i as usize][1]).fold(f32::MAX, f32::min).floor() as i32;
        if su == 0 && sv == 0 {
            continue;
        }
        for k in t.iter_mut() {
            let key = (*k, su, sv);
            let n = *map.entry(key).or_insert_with(|| {
                let o = *k as usize;
                pos.push(pos[o]);
                nrm.push(nrm[o]);
                uv.push([uv[o][0] - su as f32, uv[o][1] - sv as f32]);
                (pos.len() - 1) as u32
            });
            *k = n;
        }
    }
}


fn cov_normal(pts: &[[f32; 3]]) -> [f32; 3] {
    let n = pts.len().max(1) as f32;
    let m = pts.iter().fold([0.0; 3], |a, p| add(a, *p)).map(|x| x / n);
    let mut c = [[0f32; 3]; 3];
    for p in pts {
        let d = sub(*p, m);
        for i in 0..3 {
            for j in 0..3 {
                c[i][j] += d[i] * d[j];
            }
        }
    }
    let mv = |v: [f32; 3]| [0, 1, 2].map(|i| c[i][0] * v[0] + c[i][1] * v[1] + c[i][2] * v[2]);
    let dot = |a: [f32; 3], b: [f32; 3]| a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    let mut e1 = [0.577, 0.577, 0.577];
    for _ in 0..64 {
        e1 = norm(mv(e1));
    }
    let mut e2 = norm([e1[1], -e1[0], 0.3]);
    for _ in 0..64 {
        let v = mv(e2);
        let v = sub(v, e1.map(|x| x * dot(v, e1)));
        e2 = norm(v);
    }
    norm([e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]])
}

/// rotation matrix (rows) taking unit vector a onto unit vector b
fn rot_between(a: [f32; 3], b: [f32; 3]) -> [[f32; 3]; 3] {
    let v = [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    let c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    let k = 1.0 / (1.0 + c).max(1e-6);
    [
        [1.0 - k * (v[1] * v[1] + v[2] * v[2]), k * v[0] * v[1] - v[2], k * v[0] * v[2] + v[1]],
        [k * v[0] * v[1] + v[2], 1.0 - k * (v[0] * v[0] + v[2] * v[2]), k * v[1] * v[2] - v[0]],
        [k * v[0] * v[2] - v[1], k * v[1] * v[2] + v[0], 1.0 - k * (v[0] * v[0] + v[1] * v[1])],
    ]
}

fn classify(s: &Sab, lhd: bool, rep: &mut Vec<String>) -> Vec<Prim> {
    let mut out = Vec::new();
    for (ni, n) in s.g.nodes.iter().enumerate() {
        let Some(mi) = n.mesh else { continue };
        let anc = s.ancestors(ni);
        let an: Vec<&str> = anc.iter().map(|&a| s.names[a].as_str()).collect();
        if an.iter().any(|a| a.ends_with("_damage")) {
            continue;
        }
        let first = an.iter().find(|a| !a.chars().all(|c| c.is_ascii_hexdigit())).copied().unwrap_or("");
        let (mut bone, mut wheel, mut steer) = (Some("M_Body"), None, false);
        match first {
            // LHD: the driver-door ROLE (M_DoorR01, track 3 of Car_Drive_In/Out_Object, the door
            // the driver clips open) goes on the LEFT front door, the front-passenger role
            // (M_DoorL01) on the right one
            "door_fl_pristine" => bone = Some(if lhd { "M_DoorR01" } else { "M_DoorL01" }),
            "door_fr_pristine" => bone = Some(if lhd { "M_DoorL01" } else { "M_DoorR01" }),
            "door_rl_pristine" => bone = Some("M_DoorL02"),
            "door_rr_pristine" => bone = Some("M_DoorR02"),
            "hood_l_pristine" | "hood_r_pristine" => bone = Some("M_Hood"),
            "trunk_pristine" => bone = Some("M_Trunk"),
            "bumper_r_pristine" => bone = Some("M_BumpB"),
            "bumper_f_pristine" => bone = Some("M_BumpF"),
            "windshield_front_pristine" => bone = Some("M_WinF"),
            "window_rear_pristine" | "windshield_rear_pristine" => bone = Some("M_WinB"),
            "bone_steering" => {
                bone = Some("M_Steer");
                steer = true
            }
            "wheel_fl_pristine" => (bone, wheel) = (None, Some("wheel_fl")),
            "wheel_fr_pristine" => (bone, wheel) = (None, Some("wheel_fr")),
            "wheel_rl_pristine" => (bone, wheel) = (None, Some("wheel_rl")),
            "wheel_rr_pristine" => (bone, wheel) = (None, Some("wheel_rr")),
            _ => {}
        }
        for (pi, p) in s.g.meshes[mi].iter().enumerate() {
            let Some(m) = p.material else { continue };
            let jm = &s.j["materials"][m]["extras"]["nativeMaterial"];
            if jm.is_null() {
                continue; // depth / shadow passes (no native colour-pass material)
            }
            let flags = jm["flags"].as_u64().unwrap_or(0);
            let tex0 = jm["textures"][0].as_str().unwrap_or("");
            let gm = &s.g.materials[m];
            let cls = if gm.alpha == AlphaMode::Blend {
                if tex0.contains("windowglass") {
                    Cls::Glass
                } else {
                    rep.push(format!("skip {} prim {pi}: BLEND overlay '{tex0}' (decal / damage layer)", s.names[ni]));
                    continue;
                }
            } else if flags & 0x40 != 0 {
                Cls::Paint1
            } else if flags & 0x80 != 0 {
                Cls::Paint2
            } else {
                Cls::Misc
            };
            let ds = gm.double_sided || gm.alpha == AlphaMode::Mask;
            let mut b = bone;
            if cls == Cls::Glass {
                b = match bone {
                    Some("M_DoorL01") => Some("M_WinL01"),
                    Some("M_DoorR01") => Some("M_WinR01"),
                    Some("M_DoorL02") => Some("M_WinL02"),
                    Some("M_DoorR02") => Some("M_WinR02"),
                    x => x,
                };
            }
            out.push(Prim { node: ni, prim: pi, cls, double_sided: ds && cls != Cls::Glass, bone: b, wheel, steer });
        }
    }
    out
}

// ------------------------------------------------------------------------------------------
// frames

#[derive(Clone, Copy)]
struct Frame {
    s: f32,
    dx: f32,
}
impl Frame {
    fn p(&self, v: [f32; 3]) -> [f32; 3] {
        [self.s * v[2] + self.dx, self.s * v[0], self.s * v[1]]
    }
    fn d(&self, v: [f32; 3]) -> [f32; 3] {
        [v[2], v[0], v[1]]
    }
}

/// donor -> Citroen axis-wise map (x affine, y and z scaled about 0 so the centre line and the
/// ground stay fixed)
#[derive(Clone, Copy, Debug)]
struct Affine {
    a: [f32; 3],
    b: [f32; 3],
}
impl Affine {
    fn p(&self, v: [f32; 3]) -> [f32; 3] {
        [self.a[0] * v[0] + self.b[0], self.a[1] * v[1] + self.b[1], self.a[2] * v[2] + self.b[2]]
    }
    fn lin(&self, v: [f32; 3]) -> [f32; 3] {
        [self.a[0] * v[0], self.a[1] * v[1], self.a[2] * v[2]]
    }
    /// plane (n, d) with n.p + d = 0 -> plane of the mapped points (unit normal)
    fn plane(&self, pl: [f32; 4]) -> [f32; 4] {
        let n = [pl[0] / self.a[0], pl[1] / self.a[1], pl[2] / self.a[2]];
        let d = pl[3] - (n[0] * self.b[0] + n[1] * self.b[1] + n[2] * self.b[2]);
        let l = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt().max(1e-12);
        [n[0] / l, n[1] / l, n[2] / l, d / l]
    }
    /// box (centre, half extents) -> mapped box
    fn bx(&self, c: [f32; 3], h: [f32; 3]) -> ([f32; 3], [f32; 3]) {
        (self.p(c), [h[0] * self.a[0].abs(), h[1] * self.a[1].abs(), h[2] * self.a[2].abs()])
    }
}

// ------------------------------------------------------------------------------------------
// donor

struct Donor {
    name: String,
    body: Vec<u8>,
    wheel: Vec<u8>,
}

fn find<'a>(cs: &'a [Chunk<'a>], uid: u32, name: &str) -> Result<&'a Chunk<'a>, String> {
    cs.iter().find(|c| c.uid == uid && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).ok_or(format!("donor has no {uid:08X} '{name}'"))
}
fn find_uid<'a>(cs: &'a [Chunk<'a>], uid: u32, ruid: u32) -> Option<&'a Chunk<'a>> {
    cs.iter().find(|c| c.uid == uid && c.resource_uid() == Some(ruid))
}

/// donor body vertices of the skinned body model: (position, stream-1 bytes = blend idx/weights)
/// donor body vertices + the matching damage morph-target bytes (MT01 model, mesh k of MT01 uses
/// the morph buffer of MT00 mesh k's vertex group) + both AABBs
struct DonorSkin {
    verts: Vec<([f32; 3], [u8; 8])>,
    morph: Vec<[u8; 8]>,
    aabb: ([f32; 3], [f32; 3]),
    morph_aabb: ([f32; 3], [f32; 3]),
}

fn donor_skin(cs: &[Chunk], model: &str, morph_model: &str) -> Result<DonorSkin, String> {
    let mc = find(cs, CHUNK_MODEL, model)?;
    let m = sd_data::model::Model::parse(mc).ok_or("donor model parse")?;
    let mmc = find(cs, CHUNK_MODEL, morph_model)?;
    let mm = sd_data::model::Model::parse(mmc).ok_or("donor morph model parse")?;
    if mm.meshes.len() != m.meshes.len() {
        return Err("donor MT00/MT01 mesh counts differ".into());
    }
    let q = mmc.data();
    let morph_aabb = ([rf(q, 0x58), rf(q, 0x5C), rf(q, 0x60)], [rf(q, 0x68), rf(q, 0x6C), rf(q, 0x70)]);
    let mut morph = Vec::new();
    let p = mc.data();
    let aabb = ([rf(p, 0x58), rf(p, 0x5C), rf(p, 0x60)], [rf(p, 0x68), rf(p, 0x6C), rf(p, 0x70)]);
    let mut seen = std::collections::HashSet::new();
    let mut out = Vec::new();
    for (k, mesh) in m.meshes.iter().enumerate() {
        if mesh.vdecl_uid != VDECL_VEH && mesh.vdecl_uid != VDECL_GLASS {
            continue;
        }
        if !seen.insert(mesh.vertex_buffer_uids[0]) {
            continue;
        }
        let mb = find_uid(cs, CHUNK_BUFFER, mm.meshes[k].vertex_buffer_uids[0]).ok_or("morph buffer")?.data();
        let b0 = find_uid(cs, CHUNK_BUFFER, mesh.vertex_buffer_uids[0]).ok_or("vb0")?.data();
        let b1 = find_uid(cs, CHUNK_BUFFER, mesh.vertex_buffer_uids[1]).ok_or("vb1")?.data();
        let n = r32(b0, 0x6C) as usize;
        for i in 0..n {
            let o = 0x130 + i * 24;
            let q = 0x130 + i * 8;
            out.push(([rf(b0, o), rf(b0, o + 4), rf(b0, o + 8)], b1[q..q + 8].try_into().unwrap()));
            morph.push(mb.get(q..q + 8).ok_or("morph buffer shorter than its vertex group")?.try_into().unwrap());
        }
    }
    Ok(DonorSkin { verts: out, morph, aabb, morph_aabb })
}

// ------------------------------------------------------------------------------------------
// rig refit

struct RigFit {
    payload: Vec<u8>,
    report: Vec<String>,
}

fn rig_layout(p: &[u8], nb: usize) -> Result<(usize, usize), String> {
    let hs = r32(p, 0x5C) as usize;
    let nmm = r32(p, 0x80) as usize;
    let ncm = r32(p, 0x90) as usize;
    let after = sd_data::rig::HAVOK_OFFSET + hs + nb * 12 + nmm * 8 + ncm * 8;
    Ok((after, align16(after)))
}

/// Ref-pose entry offsets (payload-absolute) of every bone in the rig's Havok image.
pub(crate) fn refpose_offset(p: &[u8]) -> Result<usize, String> {
    let hs = r32(p, 0x5C) as usize;
    let base = sd_data::rig::HAVOK_OFFSET;
    let img = &p[base..base + hs];
    let pf = Packfile::parse(img)?;
    let obj = pf.find_objects("hkaSkeleton").next().ok_or("no hkaSkeleton")?;
    let rp = pf.deref(Ptr { section: obj.section, offset: obj.offset + 0x38 }).ok_or("no ref pose")?;
    Ok(base + pf.sections[rp.section].start + rp.offset)
}

fn fit_rig(rig_chunk: &Chunk, new_name: &str, targets: &BTreeMap<&'static str, [f32; 3]>, local_over: &BTreeMap<&'static str, [f32; 3]>, rot_over: &BTreeMap<&'static str, [f32; 4]>, aff: &Affine) -> Result<RigFit, String> {
    let rig = sd_data::rig::Rig::parse(rig_chunk)?.ok_or("not a rig")?;
    let sk = &rig.skeleton;
    let nb = sk.bones.len();
    let mut p = rig_chunk.data().to_vec();
    let donor_ms = sk.model_space();
    // locate + verify the inverse model-space table against the stock pose
    let (_, inv0) = rig_layout(&p, nb)?;
    let mut worst: f32 = 0.0;
    for i in 0..nb {
        let inv = rigid_inv(&donor_ms[i]);
        for c in 0..4 {
            for r in 0..4 {
                worst = worst.max((rf(&p, inv0 + i * 64 + c * 16 + r * 4) - inv[c][r]).abs());
            }
        }
    }
    if worst > 2e-3 {
        return Err(format!("rig inverse-bind table not where expected (max diff {worst})"));
    }
    let mut report = vec![format!("rig {}: {nb} bones, inverse-bind table @{inv0:#x} matches the stock pose (max diff {worst:.2e})", rig.name)];
    let rp = refpose_offset(&p)?;
    let idx = |n: &str| sk.bones.iter().position(|b| b.eq_ignore_ascii_case(n));
    // new model-space matrices, parents first (Havok order guarantees parent < child)
    let mut ms: Vec<M4> = Vec::with_capacity(nb);
    for i in 0..nb {
        let (t, q, s) = sk.ref_pose[i];
        let par = sk.parents[i];
        let name = sk.bones[i].as_str();
        let pm = if par >= 0 { Some(ms[par as usize]) } else { None };
        let dm = mtrans(&donor_ms[i]);
        let new_t: [f32; 3] = if let Some(&tg) = targets.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v) {
            match pm {
                Some(pm) => {
                    let inv = rigid_inv(&pm);
                    glb::xform_point(&inv, tg)
                }
                None => tg,
            }
        } else if let Some(&l) = local_over.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v) {
            l
        } else if par == 0 && (dm[0].abs() > 1e-4 || dm[1].abs() > 1e-4 || dm[2].abs() > 1e-4) {
            // other bones on the body: follow the body (axis-wise affine donor -> Citroen)
            let pm = pm.unwrap();
            glb::xform_point(&rigid_inv(&pm), aff.p(dm))
        } else {
            t
        };
        let q = rot_over.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| *v).unwrap_or(q);
        if rot_over.keys().any(|k| k.eq_ignore_ascii_case(name)) {
            for k in 0..4 {
                wf(&mut p, rp + i * 48 + 16 + 4 * k, q[k]);
            }
        }
        let local = havok::trs(new_t, q, s);
        let m = match pm {
            Some(pm) => havok::mul(&pm, &local),
            None => local,
        };
        if d2(mtrans(&m), dm) > 1e-8 && (name.starts_with("M_") || name.starts_with("C_")) {
            let n = mtrans(&m);
            report.push(format!("  bone {name:18} model ({:7.3} {:7.3} {:7.3}) -> ({:7.3} {:7.3} {:7.3})", dm[0], dm[1], dm[2], n[0], n[1], n[2]));
        }
        for k in 0..3 {
            wf(&mut p, rp + i * 48 + 4 * k, new_t[k]);
        }
        ms.push(m);
    }
    for k in targets.keys().chain(local_over.keys()) {
        if idx(k).is_none() {
            return Err(format!("rig {} has no bone {k}", rig.name));
        }
    }
    for i in 0..nb {
        let inv = rigid_inv(&ms[i]);
        for c in 0..4 {
            for r in 0..4 {
                wf(&mut p, inv0 + i * 64 + c * 16 + r * 4, inv[c][r]);
            }
        }
    }
    rename(&mut p, hash32(new_name), new_name);
    Ok(RigFit { payload: p, report })
}

// ------------------------------------------------------------------------------------------
// collision (copy of the donor bundle, renamed, geometry mapped with `Affine`)

fn tf_box(img: &mut [u8], at_half: usize, at_c: usize, a: &Affine) {
    let h = [rf(img, at_half), rf(img, at_half + 4), rf(img, at_half + 8)];
    let c = [rf(img, at_c), rf(img, at_c + 4), rf(img, at_c + 8)];
    let (c2, h2) = a.bx(c, h);
    for k in 0..3 {
        wf(img, at_half + 4 * k, h2[k]);
        wf(img, at_c + 4 * k, c2[k]);
    }
}

/// Transform the bundle payload in place. Returns notes.
fn map_bundle(p: &mut Vec<u8>, a: &Affine, uni: &Affine, rename_body: &dyn Fn(u32) -> Option<u32>) -> Result<Vec<String>, String> {
    let mut notes = Vec::new();
    let n = r32(p, 0x58) as usize;
    let size = r32(p, 0x5C) as usize;
    let pfo = align16(0x88 + n * 2 + n * 8);
    let img_copy = p[pfo..pfo + size].to_vec();
    let pf = Packfile::parse(&img_copy)?;
    let abs = |q: Ptr| pfo + pf.sections[q.section].start + q.offset;
    let mut ems_of_body: Vec<Option<Ptr>> = vec![None; n];
    // root list = the object at the lowest offset of class hkpListShape (body i = child i)
    let root = pf.find_objects("hkpListShape").min_by_key(|o| (o.section, o.offset)).ok_or("no root hkpListShape")?;
    let (children, nchild) = pf.array(Ptr { section: root.section, offset: root.offset + 0x30 });
    let children = children.ok_or("root list has no children")?;
    let body_idx: Vec<usize> = (0..n).map(|i| u16::from_le_bytes([p[0x88 + 2 * i], p[0x89 + 2 * i]]) as usize).collect();
    let mut retarget = Vec::new();
    for k in 0..nchild {
        let slot = Ptr { section: children.section, offset: children.offset + k * 0x20 };
        let Some(sh) = pf.deref(slot) else { continue };
        let cls = pf.objects.iter().find(|o| o.0 == sh.section && o.1 == sh.offset).map(|o| o.2.as_str()).unwrap_or("");
        if cls == "hkpMoppBvTreeShape" {
            let ems = pf.deref(Ptr { section: sh.section, offset: sh.offset + 0x58 }).ok_or("mopp without child")?;
            retarget.push((slot, sh, ems));
            if let Some(b) = body_idx.iter().position(|&x| x == k) {
                ems_of_body[b] = Some(ems);
            }
        }
    }
    // shape objects
    for (si, off, cls) in pf.objects.iter() {
        let o = Ptr { section: *si, offset: *off };
        let at = abs(o);
        match cls.as_str() {
            "hkpListShape" => {
                // children are mapped with `a` (convex) or `uni` (mesh bodies): enclose both
                let h = [rf(p, at + 0x50), rf(p, at + 0x54), rf(p, at + 0x58)];
                let c = [rf(p, at + 0x60), rf(p, at + 0x64), rf(p, at + 0x68)];
                let (c1, h1) = a.bx(c, h);
                let (c2, h2) = uni.bx(c, h);
                for k in 0..3 {
                    let lo = (c1[k] - h1[k]).min(c2[k] - h2[k]);
                    let hi = (c1[k] + h1[k]).max(c2[k] + h2[k]);
                    wf(p, at + 0x60 + 4 * k, 0.5 * (lo + hi));
                    wf(p, at + 0x50 + 4 * k, 0.5 * (hi - lo));
                }
            }
            "hkpMoppCode" => {
                // codeInfo: int = (p - offset) * scale; p' = s p + b  ->  offset' = s offset + b, scale' = scale / s
                let o = [rf(p, at + 0x10), rf(p, at + 0x14), rf(p, at + 0x18)];
                let o2 = uni.p(o);
                for k in 0..3 {
                    wf(p, at + 0x10 + 4 * k, o2[k]);
                }
                let sc = rf(p, at + 0x1C);
                wf(p, at + 0x1C, sc / uni.a[0]);
            }
            "hkpConvexVerticesShape" => {
                tf_box(p, at + 0x30, at + 0x40, a);
                let (rv, nrv) = pf.array(Ptr { section: *si, offset: off + 0x50 });
                if let Some(rv) = rv {
                    let b = abs(rv);
                    for g in 0..nrv {
                        let q = b + g * 48;
                        for k in 0..4 {
                            let v = [rf(p, q + 4 * k), rf(p, q + 16 + 4 * k), rf(p, q + 32 + 4 * k)];
                            let v2 = a.p(v);
                            wf(p, q + 4 * k, v2[0]);
                            wf(p, q + 16 + 4 * k, v2[1]);
                            wf(p, q + 32 + 4 * k, v2[2]);
                        }
                    }
                }
                let (pl, npl) = pf.array(Ptr { section: *si, offset: off + 0x68 });
                if let Some(pl) = pl {
                    let b = abs(pl);
                    for k in 0..npl {
                        let q = b + k * 16;
                        let v = a.plane([rf(p, q), rf(p, q + 4), rf(p, q + 8), rf(p, q + 12)]);
                        for c in 0..4 {
                            wf(p, q + 4 * c, v[c]);
                        }
                    }
                }
            }
            "hkpConvexTransformShape" => {
                let q = [rf(p, at + 0x50), rf(p, at + 0x54), rf(p, at + 0x58), rf(p, at + 0x5C)];
                let s = [rf(p, at + 0x60), rf(p, at + 0x64), rf(p, at + 0x68)];
                if (q[3].abs() - 1.0).abs() > 1e-4 || s.iter().any(|x| (x - 1.0).abs() > 1e-4) {
                    return Err(format!("hkpConvexTransformShape @{off:#x}: rotation/scale not identity (not supported)"));
                }
                // child vertices get the full affine map, so the placement only takes the linear part
                let t = a.lin([rf(p, at + 0x40), rf(p, at + 0x44), rf(p, at + 0x48)]);
                for k in 0..3 {
                    wf(p, at + 0x40 + 4 * k, t[k]);
                }
            }
            "hkpExtendedMeshShape" => {
                tf_box(p, at + 0xC0, at + 0xD0, uni);
                let (sp, nsp) = pf.array(Ptr { section: *si, offset: off + 0xF0 });
                if let Some(sp) = sp {
                    for k in 0..nsp {
                        let q = abs(sp) + k * 0x90;
                        let t = [rf(p, q + 0x60), rf(p, q + 0x64), rf(p, q + 0x68)];
                        let qq = [rf(p, q + 0x70), rf(p, q + 0x74), rf(p, q + 0x78), rf(p, q + 0x7C)];
                        if t.iter().any(|x| x.abs() > 1e-5) || (qq[3].abs() - 1.0).abs() > 1e-4 {
                            return Err(format!("EMS @{off:#x} subpart {k}: non-identity transform (not supported)"));
                        }
                    }
                }
            }
            _ => {}
        }
    }
    // The exe's CollisionMeshData ctor (GOG 0x97CA0) dereferences [shape+0x58] (the MOPP child)
    // for every mesh blob, so the hkpMoppBvTreeShape wrappers must stay: mesh bodies are mapped
    // uniformly (`uni`), which keeps the MOPP code valid (codeInfo rescaled above).
    notes.push(format!("collision: {n} bodies; convex shapes axis-wise, {} MOPP mesh bodies uniform (s {:.4}, offset {:.4} 0 0)", retarget.len(), uni.a[0], uni.b[0]));
    // blobs (mesh data per body) after the packfile: vertices mapped, uid renamed
    let mut b = pfo + size;
    for i in 0..n {
        b = align16(b);
        let uid = r32(p, b + 0x18);
        let new = rename_body(uid).ok_or(format!("collision body {i} uid {uid:08X}: name unknown"))?;
        w32(p, b + 0x18, new);
        // DynamicCoverComponent resolves this companion footprint by resource UID.
        let footprint = r32(p, b + 0x54);
        if let Some(replacement) = rename_body(footprint) {
            w32(p, b + 0x54, replacement);
        }
        let bsz = r32(p, b + 0xDC) as usize;
        let nsub = r32(p, b + 0x38) as usize;
        let mut nv_total = 0;
        if let (Some(ems), Some(recs), Some(verts)) = (ems_of_body[i], rel(p, b + 0x98), rel(p, b + 0xB8)) {
            let (sp, nsp) = pf.array(Ptr { section: ems.section, offset: ems.offset + 0xF0 });
            let sp = sp.ok_or("EMS without subparts")?;
            if nsp != nsub {
                return Err(format!("body {i}: blob subparts {nsub} != EMS subparts {nsp}"));
            }
            // subparts may share one vertex pool (BodyBullet: 4 subparts, all starting at 0):
            // map every referenced vertex exactly once
            let mut set = std::collections::BTreeSet::new();
            for k in 0..nsp {
                let nv = r32(p, abs(sp) + k * 0x90 + 0x30) as usize;
                let vs = r32(p, recs + k * 0x30 + 0x20) as usize;
                set.extend(vs..vs + nv);
            }
            for v in set {
                let q = verts + v * 12;
                if q + 12 > b + bsz {
                    return Err(format!("body {i}: vertex {v} past its blob"));
                }
                let x = uni.p([rf(p, q), rf(p, q + 4), rf(p, q + 8)]);
                for c in 0..3 {
                    wf(p, q + 4 * c, x[c]);
                }
                nv_total += 1;
            }
        }
        notes.push(format!("  body {i:2} {uid:08X} -> {new:08X} blob {bsz:#x} subparts {nsub} mesh verts mapped {nv_total}"));
        b += bsz;
    }
    Ok(notes)
}

/// ParkourContainer payload: AABB @0x58/@0x64, vertex count @0x8C, float3 vertices @0xA0
fn map_parkour(p: &mut [u8], a: &Affine) -> Result<(), String> {
    let mn = a.p([rf(p, 0x58), rf(p, 0x5C), rf(p, 0x60)]);
    let mx = a.p([rf(p, 0x64), rf(p, 0x68), rf(p, 0x6C)]);
    for k in 0..3 {
        wf(p, 0x58 + 4 * k, mn[k].min(mx[k]));
        wf(p, 0x64 + 4 * k, mn[k].max(mx[k]));
    }
    let nv = r32(p, 0x8C) as usize;
    if 0xA0 + nv * 12 > p.len() {
        return Err("parkour vertex count out of range".into());
    }
    for v in 0..nv {
        let q = 0xA0 + v * 12;
        let x = a.p([rf(p, q), rf(p, q + 4), rf(p, q + 8)]);
        for c in 0..3 {
            wf(p, q + 4 * c, x[c]);
        }
    }
    Ok(())
}

/// E5150CC0 payload: count @0x58, records @0x70 stride 0x24 {float3 pos, float3 vec, u32, f32, u32}
fn map_edges(p: &mut [u8], a: &Affine) -> Result<(), String> {
    let n = r32(p, 0x58) as usize;
    if 0x70 + n * 0x24 > p.len() {
        return Err("edge record count out of range".into());
    }
    for i in 0..n {
        let q = 0x70 + i * 0x24;
        let x = a.p([rf(p, q), rf(p, q + 4), rf(p, q + 8)]);
        let v = [rf(p, q + 12), rf(p, q + 16), rf(p, q + 20)];
        let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
        let nv = norm([v[0] / a.a[0], v[1] / a.a[1], v[2] / a.a[2]]);
        for c in 0..3 {
            wf(p, q + 4 * c, x[c]);
            wf(p, q + 12 + 4 * c, nv[c] * l);
        }
    }
    Ok(())
}

// ------------------------------------------------------------------------------------------
// model writing

fn buffer_payload(name: &str, kind: u8, elem: u32, count: u32, data: &[u8]) -> Vec<u8> {
    let mut p = vec![0u8; align16(0x130 + data.len())];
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
    p[0x130..0x130 + data.len()].copy_from_slice(data);
    p
}

struct MeshRec {
    material: u32,
    vdecl: u32,
    ib: u32,
    vb: [u32; 3],
    index_start: u32,
    prims: u32,
}

fn model_payload(name: &str, aabb: ([f32; 3], [f32; 3]), palette: u32, meshes: &[MeshRec]) -> Vec<u8> {
    let n = meshes.len();
    let m0 = align16(0x160 + 8 * n);
    let size = m0 + 0x110 * n;
    let mut p = vec![0u8; size];
    res_header(&mut p, hash32(name), TYPE_MODEL, name);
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
        w32(&mut p, at + 0x38, m.vdecl);
        w32(&mut p, at + 0x58, m.ib);
        for k in 0..3 {
            w32(&mut p, at + 0x78 + 0x20 * k, m.vb[k]);
        }
        w32(&mut p, at + 0xE0, 3);
        w32(&mut p, at + 0xE4, m.index_start);
        w32(&mut p, at + 0xE8, m.prims);
    }
    p
}

/// copy of a donor material: new name, some texture params replaced (param name uid -> texture uid)
fn material_from(donor: &Chunk, name: &str, tex: &[(&str, u32)], raster: Option<u32>) -> Result<Vec<u8>, String> {
    let mut p = donor.data().to_vec();
    res_header(&mut p, hash32_upper(name), TYPE_MATERIAL, name);
    let np = r32(&p, 0x70) as usize;
    for (pn, t) in tex {
        let h = hash32(pn);
        let i = (0..np).find(|&i| r32(&p, 0x80 + i * 0x38) == h).ok_or(format!("donor material {} has no param {pn}", donor.resource_name().unwrap_or("")))?;
        w32(&mut p, 0x80 + i * 0x38 + 0x28, *t);
    }
    if let Some(r) = raster {
        let h = hash32("iRasterState");
        if let Some(i) = (0..np).find(|&i| r32(&p, 0x80 + i * 0x38) == h) {
            w32(&mut p, 0x80 + i * 0x38 + 0x28, r);
        }
    }
    Ok(p)
}

#[derive(Clone)]
struct BVert {
    v: Vtx,
    blend: [u8; 8],
    /// damage morph-target bytes (MT01), copied from the nearest donor vertex
    morph: [u8; 8],
    /// glass extra stream: uv0, uv1, colour
    guv: [f32; 2],
}

// ------------------------------------------------------------------------------------------
// command

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

struct Out {
    files: Vec<(String, Vec<u8>)>,
}

pub fn cmd(args: &[String], game_default: &str) -> Result<(), String> {
    let glb_path = PathBuf::from(args.first().filter(|a| !a.starts_with("--")).ok_or("vehicle-model: missing <in.glb>")?);
    let name = arg(args, "--name").unwrap_or_else(|| "CITROEN15".into()).to_ascii_uppercase();
    let path = arg(args, "--path").ok_or("missing --path (e.g. Data\\Mods\\Citroen\\Citroen15)")?;
    let out_dir = PathBuf::from(arg(args, "--out").ok_or("missing --out")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let donor_name = arg(args, "--donor").unwrap_or_else(|| "625MHC01".into());
    let donor_path = arg(args, "--donor-path").unwrap_or_else(|| format!("Data\\Vehicles_New\\{donor_name}"));
    let donor_wheel = arg(args, "--donor-wheel").unwrap_or_else(|| "Data\\Vehicles_New\\WheelStyle13".into());
    let scale: f32 = arg(args, "--scale").map(|s| s.parse().map_err(|_| "bad --scale")).transpose()?.unwrap_or(0.892);
    if name.len() > 14 || !name.bytes().all(|c| c.is_ascii_alphanumeric()) {
        return Err("--name: up to 14 letters/digits (resource names must fit the 35-char debug name)".into());
    }
    let uid = |p: &str| sd_data::bigfile::path_uid(&format!("{p}.perm.bin"));
    let donor = Donor {
        name: donor_name.clone(),
        body: read_entry(&game, "Vehicles", uid(&donor_path))?,
        wheel: read_entry(&game, "Vehicles", uid(&donor_wheel))?,
    };
    let mut rep: Vec<String> = Vec::new();
    let lhd = args.iter().any(|a| a == "--lhd");
    let wheel_radius = arg(args, "--wheel-radius")
        .map(|value| value.parse::<f32>().ok().filter(|r| (0.1..=1.0).contains(r)).ok_or("invalid --wheel-radius"))
        .transpose()?;
    let res = build(&glb_path, &name, &path, &donor, scale, args.iter().any(|a| a == "--full-parts"), lhd, wheel_radius, &mut rep)?;
    for l in &rep {
        println!("{l}");
    }
    for (gp, d) in &res.files {
        let f = weapon::out_file(&out_dir, gp);
        std::fs::create_dir_all(f.parent().unwrap()).map_err(|e| e.to_string())?;
        std::fs::write(&f, d).map_err(|e| format!("{}: {e}", f.display()))?;
        println!("wrote {} ({} bytes)", f.display(), d.len());
    }
    collision_check(&game, &res.files)?;
    validate(&res.files, &donor, &name, &path, lhd)?;
    println!("VEHICLE_MODEL_VERIFY PASSED");
    Ok(())
}

fn build(glb_path: &Path, name: &str, path: &str, donor: &Donor, scale: f32, full_parts: bool, lhd: bool, wheel_radius: Option<f32>, rep: &mut Vec<String>) -> Result<Out, String> {
    let lname = name.to_ascii_lowercase();
    let dcs = chunk::walk(&donor.body).map_err(|e| format!("donor walk: {e:?}"))?;
    let wcs = chunk::walk(&donor.wheel).map_err(|e| format!("donor wheel walk: {e:?}"))?;
    let dn = donor.name.to_ascii_uppercase();
    let rig_chunk = find(&dcs, CHUNK_RIG, &dn)?;
    let drig = sd_data::rig::Rig::parse(rig_chunk)?.ok_or("donor rig")?;
    let dms = drig.skeleton.model_space();
    let dbone = |n: &str| -> Result<[f32; 3], String> {
        let i = drig.skeleton.bones.iter().position(|b| b.eq_ignore_ascii_case(n)).ok_or(format!("donor rig has no {n}"))?;
        Ok(mtrans(&dms[i]))
    };
    let dsk = donor_skin(&dcs, &format!("{dn}_MT00_BODY_A"), &format!("{dn}_MT01_BODY_A"))?;
    let (dskin, daabb) = (dsk.verts.clone(), dsk.aabb);
    let dpal_chunk = find(&dcs, CHUNK_BONEPAL, &format!("{dn}_MT00_BODY_A.BonePalette"))?;
    let dpal = sd_data::rig::BonePalette::parse(dpal_chunk).ok_or("donor palette")?;

    // ---- Saboteur car
    let s = Sab::load(glb_path)?;
    let prims = classify(&s, lhd, rep);
    let alpha_img = {
        let m = s.g.materials.iter().find(|m| m.base_color_image.is_some() && s.g.images[m.base_color_image.unwrap()].0 == "vh_cm_civilian").ok_or("no vh_cm_civilian material")?;
        let (w, h, px) = glb::load_png(&s.g.images[m.base_color_image.unwrap()].1.with_extension("png"))?;
        Rgba { w: w as usize, h: h as usize, px }
    };
    let mut cut_tris = 0usize;
    // per-triangle uv tile shifting duplicates vertices; the engine's vehicle glass/skin task
    // overran with 16727 body vertices (in-game crash round 3), so it is opt-in now
    let tile_shift = false;
    let wfl = s.pos("wheel_fl")?;
    let wrl = s.pos("wheel_rl")?;
    let sab_mid_z = 0.5 * (wfl[2] + wrl[2]);
    let d_mid_x = 0.5 * (dbone("M_AxleL01")?[0] + dbone("M_AxleL02")?[0]);
    let fr = Frame { s: scale, dx: d_mid_x - scale * sab_mid_z };
    rep.push(format!(
        "frame: game = {scale} * (z, x, y) + ({:.4}, 0, 0); Saboteur wheelbase {:.3} m -> {:.3} m (donor {dn} {:.3} m)",
        fr.dx,
        wfl[2] - wrl[2],
        scale * (wfl[2] - wrl[2]),
        dbone("M_AxleL01")?[0] - dbone("M_AxleL02")?[0]
    ));

    // ---- geometry: body groups
    let mut bounds = ([f32::MAX; 3], [f32::MIN; 3]);
    let mut part_bounds: HashMap<&'static str, ([f32; 3], [f32; 3])> = HashMap::new();
    let mut part_centroid: HashMap<&'static str, ([f32; 3], usize)> = HashMap::new();
    #[allow(dead_code)]
    struct PV {
        cls: Cls,
        ds: bool,
        bone: &'static str,
        verts: Vec<Vtx>,
        tris: Vec<u32>,
    }
    let mut pvs: Vec<PV> = Vec::new();
    let mut wheel_tris: Vec<(Vec<Vtx>, Vec<u32>)> = Vec::new();
    // wheel centres = centre of each wheel's own geometry (the Saboteur front wheel bones sit on
    // the tyre's inner face, the rear ones in the middle; one shared SD wheel model needs centres)
    let mut wheel_box: HashMap<&'static str, ([f32; 3], [f32; 3])> = HashMap::new();
    for pr in prims.iter().filter(|p| p.wheel.is_some()) {
        let (pos, _, _, idx) = s.world_prim(pr.node, pr.prim);
        let e = wheel_box.entry(pr.wheel.unwrap()).or_insert(([f32::MAX; 3], [f32::MIN; 3]));
        for &i in &idx {
            let p = fr.p(pos[i as usize]);
            for k in 0..3 {
                e.0[k] = e.0[k].min(p[k]);
                e.1[k] = e.1[k].max(p[k]);
            }
        }
    }
    let wheel_centre = |w: &str| -> Result<[f32; 3], String> {
        let b = wheel_box.get(w).ok_or(format!("no geometry for {w}"))?;
        Ok([0.5 * (b.0[0] + b.1[0]), 0.5 * (b.0[1] + b.1[1]), 0.5 * (b.0[2] + b.1[2])])
    };
    let mut kept = Vec::new();
    for pr in &prims {
        let (pos, nrm, uv, idx) = s.world_prim(pr.node, pr.prim);
        let (mut pos, mut nrm, mut uv, mut idx) = compact(pos, nrm, uv, idx);
        let mat_mask = s.g.nodes[pr.node].mesh.and_then(|m| s.g.meshes[m][pr.prim].material).is_some_and(|m| s.g.materials[m].alpha == AlphaMode::Mask);
        if mat_mask && pr.cls != Cls::Glass {
            cut_tris += crate::vehicle_cutout::bake_mask(&mut pos, &mut nrm, &mut uv, &mut idx, &alpha_img, 0.5);
            (pos, nrm, uv, idx) = compact(pos, nrm, uv, idx);
            if idx.is_empty() {
                continue;
            }
        }
        if tile_shift {
            uv_tile_shift(&mut pos, &mut nrm, &mut uv, &mut idx);
        }
        if let Some(w) = pr.wheel {
            if w != "wheel_fr" {
                continue;
            }
            // right front wheel = template (right wheels have identity bones, axle along Y)
            let c = wheel_centre("wheel_fr")?;
            let mut vs: Vec<Vtx> = (0..pos.len()).map(|i| Vtx { pos: sub(fr.p(pos[i]), c), nrm: fr.d(nrm[i]), uv: uv[i], tan: [1.0, 0.0, 0.0, 1.0] }).collect();
            compute_tangents(&mut vs, &idx);
            wheel_tris.push((vs, idx));
            continue;
        }
        let bone = pr.bone.unwrap();
        let mirror = pr.steer && !lhd; // RHD: steering wheel moved to the right (x -> -x native)
        let mut vs: Vec<Vtx> = (0..pos.len())
            .map(|i| {
                let (mut p, mut n) = (pos[i], nrm[i]);
                if mirror {
                    p[0] = -p[0];
                    n[0] = -n[0];
                }
                Vtx { pos: fr.p(p), nrm: fr.d(n), uv: uv[i], tan: [1.0, 0.0, 0.0, 1.0] }
            })
            .collect();
        let mut tris = idx.clone();
        if mirror {
            for t in tris.chunks_exact_mut(3) {
                t.swap(1, 2);
            }
        }
        compute_tangents(&mut vs, &tris);
        pvs.push(PV { cls: pr.cls, ds: pr.double_sided, bone, verts: vs, tris });
        kept.push(pr);
    }
    if wheel_tris.is_empty() {
        return Err("no wheel_fr_pristine geometry in the glb".into());
    }
    // unresolved front part (Citroen: node DE3BBC9A, front bumper / grille) -> M_BumpF by position
    let front_axle = fr.p(wfl)[0];
    {
        // regroup: M_Body primitives of a node whose geometry is entirely ahead of the front axle
        // and below 0.75 m belong on M_BumpF
        for (pv, pr) in pvs.iter_mut().zip(kept) {
            if pv.bone != "M_Body" || pr.steer {
                continue;
            }
            let anc = s.ancestors(pr.node);
            let first_named = anc.iter().map(|&a| s.names[a].as_str()).find(|a| !a.chars().all(|c| c.is_ascii_hexdigit()));
            if first_named != Some("bone_root") {
                continue; // named part (fender...) stays on the body
            }
            if anc.len() > 3 {
                continue;
            }
            let used: Vec<[f32; 3]> = pv.tris.iter().map(|&i| pv.verts[i as usize].pos).collect();
            let minx = used.iter().map(|p| p[0]).fold(f32::MAX, f32::min);
            let maxz = used.iter().map(|p| p[2]).fold(f32::MIN, f32::max);
            if minx > front_axle && maxz < 1.25 && used.len() > 0 && s.names[anc[1.min(anc.len() - 1)]] != "bone_root" {
                pv.bone = "M_BumpF";
            }
        }
    }
    if !full_parts {
        // [choice] bumpers ride on the body (the donor hangs them from one end when damaged);
        // glass stays on the donor's window bones M_Win* (window break / drive-by roll-down use
        // them; round 2 had moved it to the doors while the car ran without its rig).
        // `--full-parts` keeps the bumper bones too.
        for pv in pvs.iter_mut() {
            pv.bone = match pv.bone {
                "M_BumpF" | "M_BumpB" => "M_Body",
                b => b,
            };
        }
    }
    // steering wheel: turn the (mirrored) Saboteur wheel so its plane matches the donor's steering
    // wheel plane; the stock steering animation spins M_Steer about the donor's column axis, a
    // wheel tilted differently would wobble instead of turning (in-game report d)
    {
        let pal_steer = dpal.bones.iter().position(|b| b.0.eq_ignore_ascii_case("M_Steer")).ok_or("palette has no M_Steer")? as u8;
        let dpts: Vec<[f32; 3]> = dskin.iter().filter(|v| v.1[0] == pal_steer).map(|v| v.0).collect();
        let cpts: Vec<[f32; 3]> = pvs.iter().filter(|p| p.bone == "M_Steer").flat_map(|p| p.tris.iter().map(|&i| p.verts[i as usize].pos)).collect();
        if dpts.len() > 8 && cpts.len() > 8 {
            let fix = |n: [f32; 3]| if n[0] > 0.0 { n.map(|x| -x) } else { n };
            // Citroen column axis = local Y of the Saboteur bone_steering (the mesh includes the
            // column, so its PCA is not the wheel plane); mirroring x does not change it
            let bi = s.node("bone_steering").ok_or("no bone_steering")?;
            let w = s.g.world(bi);
            let nc = fix(norm(fr.d([w[1][0], w[1][1], w[1][2]])));
            let nd = fix(cov_normal(&dpts));
            let r = rot_between(nc, nd);
            let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
            for p in &cpts {
                for k in 0..3 {
                    lo[k] = lo[k].min(p[k]);
                    hi[k] = hi[k].max(p[k]);
                }
            }
            let c = [0.5 * (lo[0] + hi[0]), 0.5 * (lo[1] + hi[1]), 0.5 * (lo[2] + hi[2])];
            let ap = |m: &[[f32; 3]; 3], v: [f32; 3]| [0, 1, 2].map(|i| m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2]);
            for pv in pvs.iter_mut().filter(|p| p.bone == "M_Steer") {
                for v in pv.verts.iter_mut() {
                    v.pos = add(c, ap(&r, sub(v.pos, c)));
                    v.nrm = ap(&r, v.nrm);
                    let t = ap(&r, [v.tan[0], v.tan[1], v.tan[2]]);
                    v.tan = [t[0], t[1], t[2], v.tan[3]];
                }
            }
            let ang = (nc[0] * nd[0] + nc[1] * nd[1] + nc[2] * nd[2]).clamp(-1.0, 1.0).acos().to_degrees();
            rep.push(format!("steering wheel: plane normal ({:.2} {:.2} {:.2}) turned {ang:.1} deg onto the donor's ({:.2} {:.2} {:.2})", nc[0], nc[1], nc[2], nd[0], nd[1], nd[2]));
        }
    }
    rep.push(format!("transparent faces omitted after mask subdivision: {cut_tris}"));
    for pv in &pvs {
        let used: std::collections::HashSet<u32> = pv.tris.iter().copied().collect();
        for &i in &used {
            let p = pv.verts[i as usize].pos;
            let e = part_bounds.entry(pv.bone).or_insert(([f32::MAX; 3], [f32::MIN; 3]));
            let c = part_centroid.entry(pv.bone).or_insert(([0.0; 3], 0));
            c.0 = add(c.0, p);
            c.1 += 1;
            for k in 0..3 {
                e.0[k] = e.0[k].min(p[k]);
                e.1[k] = e.1[k].max(p[k]);
                bounds.0[k] = bounds.0[k].min(p[k]);
                bounds.1[k] = bounds.1[k].max(p[k]);
            }
        }
    }
    rep.push(format!(
        "Citroen body AABB (game frame): ({:.3} {:.3} {:.3}) .. ({:.3} {:.3} {:.3}); donor {dn} body AABB ({:.3} {:.3} {:.3}) .. ({:.3} {:.3} {:.3})",
        bounds.0[0], bounds.0[1], bounds.0[2], bounds.1[0], bounds.1[1], bounds.1[2], daabb.0[0], daabb.0[1], daabb.0[2], daabb.1[0], daabb.1[1], daabb.1[2]
    ));
    let half = |b: &([f32; 3], [f32; 3]), k: usize| b.0[k].abs().max(b.1[k].abs());
    let ax = (bounds.1[0] - bounds.0[0]) / (daabb.1[0] - daabb.0[0]);
    let aff = Affine { a: [ax, half(&bounds, 1) / half(&daabb, 1), bounds.1[2] / daabb.1[2]], b: [bounds.0[0] - ax * daabb.0[0], 0.0, 0.0] };
    rep.push(format!("donor->Citroen map (D_/E_ bones, collision, parkour): x' = {:.4} x + {:.4}, y' = {:.4} y, z' = {:.4} z", aff.a[0], aff.b[0], aff.a[1], aff.a[2]));

    // ---- rig targets
    let mut tg: BTreeMap<&'static str, [f32; 3]> = BTreeMap::new();
    let mut lo: BTreeMap<&'static str, [f32; 3]> = BTreeMap::new();
    for (ax_name, wn) in [("M_AxleL01", "wheel_fl"), ("M_AxleR01", "wheel_fr"), ("M_AxleL02", "wheel_rl"), ("M_AxleR02", "wheel_rr")] {
        tg.insert(ax_name, wheel_centre(wn)?);
    }
    for (w, ax_name) in [("M_WheelL01", "M_AxleL01"), ("M_WheelR01", "M_AxleR01"), ("M_WheelL02", "M_AxleL02"), ("M_WheelR02", "M_AxleR02")] {
        let _ = ax_name;
        lo.insert(w, [0.0; 3]);
    }
    for (t, a) in [("E_TireL01", "M_AxleL01"), ("E_TireR01", "M_AxleR01"), ("E_TireL02", "M_AxleL02"), ("E_TireR02", "M_AxleR02")] {
        lo.insert(t, [0.0, 0.0, -tg[a][2]]);
    }
    let pb = |b: &str| part_bounds.get(b).copied();
    let cen = |b: &str| part_centroid.get(b).map(|c| [c.0[0] / c.1 as f32, c.0[1] / c.1 as f32, c.0[2] / c.1 as f32]);
    // doors: SD door animation swings a front-hinged door (hinge at the door's leading edge);
    // the Traction Avant's front doors are rear-hinged in the Saboteur rig, so every door is
    // pivoted at its leading edge here [choice, documented]
    // LHD [N Saboteur rig]: the front doors are rear-hinged; with the role swap the right-door
    // clips swing the left front door outward about its REAR edge (and the left-door clips the
    // right one), so the real hinge is used
    for d in ["M_DoorL01", "M_DoorL02", "M_DoorR01", "M_DoorR02"] {
        let b = pb(d).ok_or(format!("no geometry for {d}"))?;
        let left_side = 0.5 * (b.0[1] + b.1[1]) > 0.0;
        let y = if left_side { b.1[1] } else { b.0[1] };
        let front = d.ends_with("01");
        let x = if lhd && front { b.0[0] } else { b.1[0] };
        tg.insert(d, [x, y, b.0[2] + 0.1]);
    }
    for (w, d) in [("M_WinL01", "M_DoorL01"), ("M_WinR01", "M_DoorR01"), ("M_WinL02", "M_DoorL02"), ("M_WinR02", "M_DoorR02")] {
        if let Some(c) = cen(w) {
            tg.insert(w, c);
        } else if let Some(b) = pb(d) {
            tg.insert(w, [0.5 * (b.0[0] + b.1[0]), if 0.5 * (b.0[1] + b.1[1]) > 0.0 { b.1[1] } else { b.0[1] }, b.1[2] - 0.3]);
        }
    }
    if let Some(b) = pb("M_Hood") {
        tg.insert("M_Hood", [b.0[0], 0.0, b.1[2]]);
    }
    if let Some(b) = pb("M_Trunk") {
        tg.insert("M_Trunk", [b.1[0], 0.0, b.1[2]]);
    }
    for k in ["M_WinF", "M_WinB"] {
        if let Some(c) = cen(k) {
            tg.insert(k, c);
        }
    }
    // bumper pivots at one end, as the donor's (M_BumpF at its right end, M_BumpB at its left
    // end: a damaged bumper hangs from that end [I])
    if let Some(b) = pb("M_BumpF") {
        tg.insert("M_BumpF", [0.5 * (b.0[0] + b.1[0]), b.0[1], 0.5 * (b.0[2] + b.1[2])]);
    }
    if let Some(b) = pb("M_BumpB") {
        tg.insert("M_BumpB", [0.5 * (b.0[0] + b.1[0]), b.1[1], 0.5 * (b.0[2] + b.1[2])]);
    }
    // steering wheel (mirrored to the right) and the seat that keeps the donor driver pose
    // centre of the steering-wheel geometry (already mirrored to the right); the Saboteur
    // bone_steering sits on the rim's lower edge
    let steer = pb("M_Steer").map(|b| [0.5 * (b.0[0] + b.1[0]), 0.5 * (b.0[1] + b.1[1]), 0.5 * (b.0[2] + b.1[2])]).ok_or("no steering wheel geometry")?;
    tg.insert("M_Steer", steer);
    let ds = dbone("C_SeatSync01")?;
    let mut off_sd = sub(dbone("M_Steer")?, ds);
    if lhd {
        off_sd[1] = -off_sd[1]; // mirrored driver pose
    }
    let seat = sub(steer, off_sd);
    tg.insert("C_SeatSync01", seat);
    tg.insert("C_SeatSync02", [seat[0], -seat[1], seat[2]]);
    let sab_rear = scale * (s.pos("hp_passengerseat2")?[2] - s.pos("hp_driverseat")?[2]);
    let dr3 = dbone("C_SeatSync03")?;
    let dr4 = dbone("C_SeatSync04")?;
    tg.insert("C_SeatSync03", [seat[0] + sab_rear, dr3[1], seat[2] - (ds[2] - dr3[2])]);
    tg.insert("C_SeatSync04", [seat[0] + sab_rear, dr4[1], seat[2] - (ds[2] - dr4[2])]);
    let side_gap = |db: &str| -> Result<f32, String> { Ok(dbone(db)?[1].abs() - half(&daabb, 1)) };
    let hw = half(&bounds, 1);
    let fsign = if lhd { 1.0f32 } else { -1.0 };
    for (f, sref, sign) in [("C_FeetSync01", "C_SeatSync01", fsign), ("C_FeetSync02", "C_SeatSync02", -fsign), ("C_FeetSync03", "C_SeatSync03", -1.0), ("C_FeetSync04", "C_SeatSync04", 1.0)] {
        let dfe = dbone(f)?;
        let new_seat = tg[sref];
        tg.insert(f, [new_seat[0] + (dfe[0] - dbone(sref)?[0]), sign * (hw + side_gap(f)?), 0.0]);
    }
    for p in ["C_PedalL01", "C_PedalR01", "C_PedalL02", "C_PedalR02"] {
        let dp = dbone(p)?;
        let mut off = sub(dp, ds);
        if lhd {
            off[1] = -off[1];
        }
        tg.insert(p, add(seat, off));
    }
    if let Some(&t) = tg.get("M_Trunk") {
        let dt = dbone("M_Trunk")?;
        for b in ["C_FeetSyncTrunk", "C_SeatSyncTrunk"] {
            let d = dbone(b)?;
            let mut v = add(t, sub(d, dt));
            if b == "C_FeetSyncTrunk" {
                v[0] = bounds.0[0] - 0.4;
                v[2] = 0.0;
            }
            tg.insert(b, v);
        }
    }
    tg.insert("C_RoofHijackHand", [aff.p(dbone("C_RoofHijackHand")?)[0], 0.0, bounds.1[2]]);
    // lights / exhaust / engine from the Saboteur hardpoints (native left = +x)
    let hp = |n: &str| -> Option<[f32; 3]> { s.node(n).map(|i| fr.p(mtrans(&s.g.world(i)))) };
    let by_hash = |h: &str| -> Option<[f32; 3]> { s.names.iter().position(|n| n.eq_ignore_ascii_case(h)).map(|i| fr.p(mtrans(&s.g.world(i)))) };
    if let (Some(l), Some(r)) = (by_hash("623BE44E"), by_hash("C2366B40")) {
        let (l, r) = if l[1] > r[1] { (l, r) } else { (r, l) };
        tg.insert("E_HLiteL", l);
        tg.insert("E_HLiteR", r);
        tg.insert("M_HLiteGlassL", l);
        tg.insert("M_HLiteGlassR", r);
    }
    if let (Some(l), Some(r)) = (by_hash("75B97636"), by_hash("55DBD618")) {
        let (l, r) = if l[1] > r[1] { (l, r) } else { (r, l) };
        tg.insert("M_BLiteL", l);
        tg.insert("M_BLiteR", r);
        tg.insert("E_BackLiteL", add(l, [0.0, -0.08, 0.0]));
        tg.insert("E_BackLiteR", add(r, [0.0, 0.08, 0.0]));
    }
    if let (Some(a), Some(b)) = (by_hash("27EE00F1"), by_hash("220A499B")) {
        let (l, r) = if a[1] > b[1] { (a, b) } else { (b, a) };
        tg.insert("E_SignalL01", l);
        tg.insert("E_SignalR01", r);
    }
    if let Some(e) = hp("hp_exhaust1") {
        tg.insert("E_ExhL", e);
    }
    if let Some(e) = hp("hp_engine") {
        tg.insert("E_Engine", e);
    }
    if let Some(e) = hp("hp_radiator") {
        tg.insert("E_Radiator01", e);
    }
    // door handle (child of M_DoorR01): keep its place on the door scaled to the door length
    {
        let dh = dbone("C_DoorR01_Handle")?;
        let dd = dbone("M_DoorR01")?;
        let ddb_len = {
            let pal_r01 = dpal.bones.iter().position(|b| b.0.eq_ignore_ascii_case("M_DoorR01")).unwrap_or(3) as u8;
            let xs: Vec<f32> = dskin.iter().filter(|v| v.1[0] == pal_r01).map(|v| v.0[0]).collect();
            xs.iter().fold(f32::MIN, |a, &b| a.max(b)) - xs.iter().fold(f32::MAX, |a, &b| a.min(b))
        };
        let b = pb("M_DoorR01").unwrap();
        let len = b.1[0] - b.0[0];
        let rel = sub(dh, dd);
        if lhd {
            // rear-hinged left door: the handle sits towards its front edge, outside on the left
            tg.insert("C_DoorR01_Handle", add(tg["M_DoorR01"], [-rel[0] * len / ddb_len.max(0.1), -rel[1], rel[2]]));
        } else {
            tg.insert("C_DoorR01_Handle", add(tg["M_DoorR01"], [rel[0] * len / ddb_len.max(0.1), rel[1], rel[2]]));
        }
    }
    // LHD: driver / front-passenger stand points swap sides, so they take each other's facing
    // (the pre-mirrored clips are mirrored across the sync bones' local XZ plane, which for
    // rotations about Z equals the car's XZ plane with the partner's rotation)
    let mut rot_over: BTreeMap<&'static str, [f32; 4]> = BTreeMap::new();
    if lhd {
        let q = |n: &str| drig.skeleton.bones.iter().position(|b| b == n).map(|i| drig.skeleton.ref_pose[i].1);
        if let (Some(a), Some(b)) = (q("C_FeetSync01"), q("C_FeetSync02")) {
            rot_over.insert("C_FeetSync01", b);
            rot_over.insert("C_FeetSync02", a);
        }
        // Reflect the opposite hand's position and preserve this hand's stock wrist axes.
        for (hand, opposite) in [("C_HandSyncL", "C_HandSyncR"), ("C_HandSyncR", "C_HandSyncL")] {
            if let Some(i) = drig.skeleton.bones.iter().position(|b| b == opposite) {
                let (t, _, _) = drig.skeleton.ref_pose[i];
                lo.insert(hand, [t[0], -t[1], t[2]]);
            }
        }
    }
    let fit = fit_rig(rig_chunk, name, &tg, &lo, &rot_over, &aff)?;
    rep.extend(fit.report.iter().cloned());

    // ---- skin: palette index per bone + damage-marker influences from the nearest donor vertex
    let pal_index = |b: &str| -> Result<u8, String> { dpal.bones.iter().position(|x| x.0.eq_ignore_ascii_case(b)).map(|i| i as u8).ok_or(format!("palette has no {b}")) };
    let dmapped: Vec<([f32; 3], [u8; 8])> = dskin.iter().map(|(p, b)| (aff.p(*p), *b)).collect();
    let mut by_bone: HashMap<u8, Vec<usize>> = HashMap::new();
    for (i, v) in dmapped.iter().enumerate() {
        by_bone.entry(v.1[0]).or_default().push(i);
    }
    let all: Vec<usize> = (0..dmapped.len()).collect();
    // vertex groups (one buffer set each): 0 = body (M_Body) VehicleUVNTC, 1 = moving parts
    // VehicleUVNTC, 2 = glass. Stock cars keep each skinned group <= 5730 vertices and the engine's
    // vehicle skin task crashed (null output) on a 16727-vertex group [in-game round 3]
    const G_GLASS: u8 = 2;
    let mut groups: BTreeMap<u8, Vec<(BVert, u32)>> = BTreeMap::new();
    let mut tris_by_mat: BTreeMap<(u8, Cls, bool), Vec<u32>> = BTreeMap::new();
    let mut transfer_hits = 0usize;
    for pv in &pvs {
        let pidx = pal_index(pv.bone)?;
        let cand = by_bone.get(&pidx).filter(|v| !v.is_empty()).unwrap_or(&all);
        if by_bone.get(&pidx).is_some_and(|v| !v.is_empty()) {
            transfer_hits += 1;
        }
        // glass islands -> planar uv into the left (intact / shatter-mask) half of V_GLASS01_D
        let (gmin, gmax) = {
            let mut a = ([f32::MAX; 3], [f32::MIN; 3]);
            for v in &pv.verts {
                for k in 0..3 {
                    a.0[k] = a.0[k].min(v.pos[k]);
                    a.1[k] = a.1[k].max(v.pos[k]);
                }
            }
            a
        };
        let ext = sub(gmax, gmin);
        let mut axes = [0usize, 1, 2];
        axes.sort_by(|&a, &b| ext[b].partial_cmp(&ext[a]).unwrap());
        let gkey: u8 = if pv.cls == Cls::Glass { G_GLASS } else if pv.bone == "M_Body" { 0 } else { 1 };
        // one material per class (paint 1 / paint 2 / misc), all double-sided: a body model may
        // hold at most 8 meshes (the bullet-decal query has 8 slots; a 9th overwrites memory,
        // crash GOG 0x1EBA8 found on another mod) and every (group, material) pair is a mesh
        let key = if pv.cls == Cls::Glass { (gkey, Cls::Glass, false) } else { (gkey, pv.cls, true) };
        let base = groups.entry(gkey).or_default().len() as u32;
        let grp = groups.get_mut(&gkey).unwrap();
        for v in &pv.verts {
            let mut best = (f32::MAX, 0usize);
            for &i in cand {
                let d = d2(dmapped[i].0, v.pos);
                if d < best.0 {
                    best = (d, i);
                }
            }
            let mut blend = dmapped[best.1].1;
            blend[0] = pidx;
            let gu = [
                0.02 + 0.46 * (v.pos[axes[0]] - gmin[axes[0]]) / ext[axes[0]].max(1e-4),
                0.02 + 0.96 * (v.pos[axes[1]] - gmin[axes[1]]) / ext[axes[1]].max(1e-4),
            ];
            grp.push((BVert { v: *v, blend, morph: dsk.morph[best.1], guv: gu }, 0));
        }
        tris_by_mat.entry(key).or_default().extend(pv.tris.iter().map(|&t| t + base));
    }
    // weld identical vertices (Saboteur primitives of one mesh share vertices at material borders)
    let mut welded = 0usize;
    for (gk, g) in groups.iter_mut() {
        let mut map: HashMap<Vec<u8>, u32> = HashMap::new();
        let mut remap = Vec::with_capacity(g.len());
        let mut out: Vec<(BVert, u32)> = Vec::new();
        for (bv, z) in g.iter() {
            let mut key = Vec::with_capacity(64);
            // positions to 0.1 mm, uv to 1/2048, normals to ~15 deg buckets: merges the Saboteur
            // triangle-soup parts (trunk 1200 verts / 400 tris) without visible change
            for f in bv.v.pos.iter() {
                key.extend(((f * 1e4).round() as i64).to_le_bytes());
            }
            for f in bv.v.uv.iter().chain(bv.guv.iter()) {
                key.extend(((f * 2048.0).round() as i64).to_le_bytes());
            }
            for f in bv.v.nrm.iter() {
                key.extend(((f * 4.0).round() as i64).to_le_bytes());
            }
            key.push(bv.blend[0]);
            key.push(if bv.v.tan[3] < 0.0 { 0 } else { 1 });
            let n = *map.entry(key).or_insert_with(|| {
                out.push((bv.clone(), *z));
                (out.len() - 1) as u32
            });
            remap.push(n);
        }
        welded += g.len() - out.len();
        *g = out;
        for (k, t) in tris_by_mat.iter_mut() {
            if k.0 == *gk {
                for i in t.iter_mut() {
                    *i = remap[*i as usize];
                }
            }
        }
    }
    // tangents again over each welded group (per-primitive tangents differed at shared vertices)
    for (gk, g) in groups.iter_mut() {
        let mut vs: Vec<Vtx> = g.iter().map(|x| x.0.v).collect();
        let all_tris: Vec<u32> = tris_by_mat.iter().filter(|(k, _)| k.0 == *gk).flat_map(|(_, t)| t.iter().copied()).collect();
        compute_tangents(&mut vs, &all_tris);
        for (x, v) in g.iter_mut().zip(vs) {
            x.0.v.tan = v.tan;
        }
    }
    rep.push(format!("welded {welded} duplicate vertices"));
    rep.push(format!("skin: {} parts, {transfer_hits} matched donor vertices of the same palette bone (damage-marker influences copied from the nearest one)", pvs.len()));
    let gl = |g: u8| groups.get(&g).map_or(0, |v| v.len());
    let (nveh, ngl) = (gl(0) + gl(1), gl(G_GLASS));
    for g in [0u8, 1, G_GLASS] {
        if gl(g) > 5730 {
            return Err(format!("vertex group {g}: {} vertices, more than the largest stock car group (5730)", gl(g)));
        }
    }
    rep.push(format!("vertex groups: body {} / parts {} / glass {}", gl(0), gl(1), gl(G_GLASS)));

    // ---- materials
    let tex = |s: &str| hash32(&format!("{name}_{s}"));
    let mname = |i: usize, what: &str| format!("{name}|{i}|{what}.{lname}");
    let d_paint = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.contains("|0|V_PAINT01"))).ok_or("donor paint material")?;
    let d_misc = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.starts_with(&format!("{dn}|6|")))).ok_or("donor misc material (|6|)")?;
    let d_glass = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.contains("|8|V_GLASS01"))).ok_or("donor glass material")?;
    let mut mats: Vec<(String, Vec<u8>)> = Vec::new();
    let mut mat_uid: BTreeMap<(Cls, bool), u32> = BTreeMap::new();
    let no_reflection = ("texSphericalMap", hash32("DEFAULTBLACK"));
    let mat_keys: std::collections::BTreeSet<(Cls, bool)> = tris_by_mat.keys().map(|k| (k.1, k.2)).collect();
    for (i, key) in mat_keys.iter().enumerate() {
        let (cls, ds) = *key;
        let raster = if ds { Some(RASTER_DOUBLE_SIDED) } else { None };
        let (nm, p) = match cls {
            Cls::Paint1 => (mname(i, if ds { "PAINT01_DS" } else { "PAINT01" }), material_from(d_paint, "", &[("texDiffuse", tex("P1_D")), no_reflection], raster)?),
            Cls::Paint2 => (mname(i, if ds { "PAINT02_DS" } else { "PAINT02" }), material_from(d_paint, "", &[("texDiffuse", tex("P2_D")), no_reflection], raster)?),
            Cls::Misc => (
                mname(i, if ds { "MISC01_DS" } else { "MISC01" }),
                material_from(d_misc, "", &[("texDiffuse", tex("D")), ("texBump", tex("N")), ("texSpecular", tex("S")), no_reflection], raster)?,
            ),
            Cls::Glass => (mname(i, "GLASS01"), material_from(d_glass, "", &[], None)?),
        };
        let mut p = p;
        res_header(&mut p, hash32_upper(&nm), TYPE_MATERIAL, &nm);
        mat_uid.insert(*key, hash32_upper(&nm));
        mats.push((nm, p));
    }

    // ---- body model buffers
    let model = format!("{name}_MT00_BODY_A");
    let ib_name = format!("{model}.IndexBuffer");
    let vbn = |decl: &str, s: usize, g: u8| format!("{model}.VertexBuffer.VertexDecl.{decl}.{s}.{}", if g == G_GLASS { 0 } else { g });
    let mut idx: Vec<u8> = Vec::new();
    let mut recs = Vec::new();
    for (key, tris) in &tris_by_mat {
        let glass = key.0 == G_GLASS;
        let decl = if glass { "VehicleGlassUV2NTC" } else { "VehicleUVNTC" };
        let start = idx.len() / 2;
        for &t in tris {
            idx.extend((t as u16).to_le_bytes());
        }
        recs.push(MeshRec {
            material: mat_uid[&(key.1, key.2)],
            vdecl: if glass { VDECL_GLASS } else { VDECL_VEH },
            ib: hash32(&ib_name),
            vb: [hash32(&vbn(decl, 0, key.0)), hash32(&vbn(decl, 1, key.0)), hash32(&vbn(decl, 2, key.0))],
            index_start: start as u32,
            prims: (tris.len() / 3) as u32,
        });
    }
    let mut body: Vec<u8> = Vec::new();
    for (_, p) in &mats {
        body.extend(chunk_bytes(CHUNK_MATERIAL, p.clone()));
    }
    let mut pal = dpal_chunk.data().to_vec();
    let pal_name = format!("{model}.BonePalette");
    rename(&mut pal, hash32(&pal_name), &pal_name);
    body.extend(chunk_bytes(CHUNK_BONEPAL, pal));
    body.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&ib_name, 1, 2, (idx.len() / 2) as u32, &idx)));
    for gkey in [0u8, 1, G_GLASS] {
        let Some(g) = groups.get(&gkey) else { continue };
        let glass = gkey == G_GLASS;
        let decl = if glass { "VehicleGlassUV2NTC" } else { "VehicleUVNTC" };
        let (mut s0, mut s1, mut s2) = (Vec::new(), Vec::new(), Vec::new());
        for (bv, _) in g {
            let v = &bv.v;
            for k in 0..3 {
                s0.extend(v.pos[k].to_le_bytes());
            }
            s0.extend(0f32.to_le_bytes()); // POSITION.w (damage / light state, 0 on disk)
            s0.extend([byte4n(v.nrm[0]), byte4n(v.nrm[1]), byte4n(v.nrm[2]), 0xFF]);
            s0.extend([byte4n(v.tan[0]), byte4n(v.tan[1]), byte4n(v.tan[2]), if v.tan[3] < 0.0 { 0x00 } else { 0xFF }]);
            s1.extend(bv.blend);
            if glass {
                s2.extend(f16(bv.guv[0]).to_le_bytes());
                s2.extend(f16(bv.guv[1]).to_le_bytes());
                s2.extend(f16(bv.guv[0]).to_le_bytes());
                s2.extend(f16(bv.guv[1]).to_le_bytes());
                s2.extend([0x32, 0x32, 0x32, 0xB2]); // donor glass tint / opacity
            } else {
                s2.extend(f16(v.uv[0]).to_le_bytes());
                s2.extend(f16(v.uv[1]).to_le_bytes());
            }
        }
        let n = g.len() as u32;
        body.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vbn(decl, 0, gkey), 0, 24, n, &s0)));
        body.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vbn(decl, 1, gkey), 0, 8, n, &s1)));
        body.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&vbn(decl, 2, gkey), 0, if glass { 12 } else { 4 }, n, &s2)));
    }
    if recs.len() > 8 || groups.len() > 4 {
        return Err(format!("body model has {} meshes / {} vertex groups; stock bodies (and the engine's 8-slot bullet-decal query) allow at most 8 / 4", recs.len(), groups.len()));
    }
    body.extend(chunk_bytes(CHUNK_MODEL, model_payload(&model, bounds, hash32(&pal_name), &recs)));
    // damage morph target <NAME>_MT01_BODY_A, laid out like the donor's: same meshes / materials /
    // index ranges as MT00, one MorphTarget buffer (8 B: biased position delta + normal delta)
    // per vertex group, an index-buffer handle to a buffer that does not exist (donor: same), own
    // BonePalette copy, AABB = the donor morph AABB (the delta range). The engine's skinned /
    // breakable-glass path is driven by TrueCrowd morph type 1 (base) + 2 (target) [I from
    // round 3: with morph type 0 doors/steering did not animate and glass breaking crashed in
    // SkinVehicleGlassBufferTask].
    let mmodel = format!("{name}_MT01_BODY_A");
    let mpal_name = format!("{mmodel}.BonePalette");
    {
        let mpal_donor = find(&dcs, CHUNK_BONEPAL, &format!("{dn}_MT01_BODY_A.BonePalette"))?;
        let mut mp = mpal_donor.data().to_vec();
        rename(&mut mp, hash32(&mpal_name), &mpal_name);
        body.extend(chunk_bytes(CHUNK_BONEPAL, mp));
        let mvb = |k: usize| format!("{mmodel}.VertexBuffer.VertexDecl.MorphTarget.0.0.{k}");
        let mut morph_uid: HashMap<u32, u32> = HashMap::new();
        for (k, gkey) in [0u8, 1, G_GLASS].iter().enumerate() {
            let Some(g) = groups.get(gkey) else { continue };
            let mut d = Vec::with_capacity(g.len() * 8);
            for (bv, _) in g {
                d.extend(bv.morph);
            }
            body.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&mvb(k), 0, 8, g.len() as u32, &d)));
            morph_uid.insert(hash32(&vbn(if *gkey == G_GLASS { "VehicleGlassUV2NTC" } else { "VehicleUVNTC" }, 0, *gkey)), hash32(&mvb(k)));
        }
        let mrecs: Vec<MeshRec> = recs
            .iter()
            .map(|r| MeshRec { material: r.material, vdecl: r.vdecl, ib: hash32(&format!("{mmodel}.IndexBuffer")), vb: [morph_uid[&r.vb[0]], 0, 0], index_start: r.index_start, prims: r.prims })
            .collect();
        body.extend(chunk_bytes(CHUNK_MODEL, model_payload(&mmodel, dsk.morph_aabb, hash32(&mpal_name), &mrecs)));
    }
    rep.push(format!(
        "body model {model}: {} meshes, {} triangles, VehicleUVNTC {nveh} verts, VehicleGlassUV2NTC {ngl} verts",
        recs.len(),
        recs.iter().map(|r| r.prims).sum::<u32>()
    ));

    // ---- collision + parkour / edge records (donor copies, renamed + mapped)
    let suffixes = ["Body_P", "BodyBullet_P", "DoorL01_P", "DoorL01Bullet_P", "DoorL02_P", "DoorL02Bullet_P", "DoorR01_P", "DoorR01Bullet_P", "DoorR02_P", "DoorR02Bullet_P", "Hood_P", "HoodBullet_P", "Trunk_P", "TrunkBullet_P"];
    // LHD: the front-door collision bodies (door physics hinge, VehicleDoorPhysicsTrack / powered
    // hinge, looked up as <modelName>_Door<X>01_P) follow the swapped door ROLES: the donor's left
    // door body (now on our left door = bone M_DoorR01) is named DoorR01, the right one DoorL01.
    // Without it the physics door of M_DoorR01 sat on the right side (in-game: the opposite door
    // swung on entry).
    let lhd_name = |s: &str| -> String {
        if !lhd {
            return s.to_string();
        }
        if s.starts_with("DoorR01") {
            s.replacen("DoorR01", "DoorL01", 1)
        } else if s.starts_with("DoorL01") {
            s.replacen("DoorL01", "DoorR01", 1)
        } else {
            s.to_string()
        }
    };
    let ren: HashMap<u32, (u32, String)> = suffixes
        .iter()
        .map(|s| {
            let n = format!("{name}_{}", lhd_name(s));
            (hash32_upper(&format!("{dn}_{s}")), (hash32_upper(&n), n))
        })
        .collect();
    for c in dcs.iter().filter(|c| c.uid == CHUNK_EDGES) {
        let mut p = c.data().to_vec();
        let (u, n) = ren.get(&c.resource_uid().unwrap()).cloned().ok_or(format!("edge chunk '{}' not renamed", c.resource_name().unwrap_or("")))?;
        rename(&mut p, u, &n);
        map_edges(&mut p, &aff)?;
        body.extend(chunk_bytes(CHUNK_EDGES, p));
    }
    let bc = find(&dcs, CHUNK_COLL_BUNDLE, &dn)?;
    let mut bp = bc.data().to_vec();
    rename(&mut bp, hash32(name), name);
    // uniform map for the MOPP mesh (bullet) bodies: mean of the length / height factors, donor
    // body centre (x) on the Citroen's, ground fixed
    let su = 0.5 * (aff.a[0] + aff.a[2]);
    let uni = Affine { a: [su; 3], b: [0.5 * (bounds.0[0] + bounds.1[0]) - su * 0.5 * (daabb.0[0] + daabb.1[0]), 0.0, 0.0] };
    let notes = map_bundle(&mut bp, &aff, &uni, &|u| ren.get(&u).map(|x| x.0))?;
    rep.extend(notes);
    body.extend(chunk_bytes(CHUNK_COLL_BUNDLE, bp));
    for c in dcs.iter().filter(|c| c.uid == CHUNK_PARKOUR) {
        let mut p = c.data().to_vec();
        let (u, n) = ren.get(&c.resource_uid().unwrap()).cloned().ok_or(format!("parkour chunk '{}' not renamed", c.resource_name().unwrap_or("")))?;
        rename(&mut p, u, &n);
        map_parkour(&mut p, &aff)?;
        body.extend(chunk_bytes(CHUNK_PARKOUR, p));
    }
    body.extend(chunk_bytes(CHUNK_RIG, fit.payload.clone()));

    // ---- wheel file
    let wmodel = format!("{name}WHEEL_A");
    let mut wv: Vec<Vtx> = Vec::new();
    let mut wi: Vec<u32> = Vec::new();
    for (vs, ix) in &wheel_tris {
        let b = wv.len() as u32;
        wv.extend(vs.iter().copied());
        wi.extend(ix.iter().map(|&i| i + b));
    }
    // tyre radius from the vertical extent (the hub cap / tread blocks make the radial max noisy)
    let radius = 0.5 * (wv.iter().map(|v| v.pos[2]).fold(f32::MIN, f32::max) - wv.iter().map(|v| v.pos[2]).fold(f32::MAX, f32::min));
    let radius = if let Some(target) = wheel_radius {
        let scale = target / radius;
        for v in &mut wv {
            v.pos[0] *= scale;
            v.pos[2] *= scale;
            v.nrm = norm([v.nrm[0] / scale, v.nrm[1], v.nrm[2] / scale]);
        }
        compute_tangents(&mut wv, &wi);
        target
    } else { radius };
    let dwm = wcs.iter().find(|c| c.uid == CHUNK_MATERIAL).ok_or("donor wheel material")?;
    let wmat_name = format!("{name}|0|WHEEL01.{lname}");
    let wmat = {
        let mut p = material_from(dwm, "", &[("texDiffuse", tex("W_D")), ("texSpecular", tex("W_S")), ("texBump", tex("W_N"))], Some(RASTER_DOUBLE_SIDED))?;
        res_header(&mut p, hash32_upper(&wmat_name), TYPE_MATERIAL, &wmat_name);
        p
    };
    let mut wheel = chunk_bytes(CHUNK_MATERIAL, wmat);
    {
        let ibn = format!("{wmodel}.IndexBuffer");
        let v0 = format!("{wmodel}.VertexBuffer.VertexDecl.UVNTC.0.0");
        let v1 = format!("{wmodel}.VertexBuffer.VertexDecl.UVNTC.1.0");
        let mut ib = Vec::new();
        for &i in &wi {
            ib.extend((i as u16).to_le_bytes());
        }
        let (mut s0, mut s1) = (Vec::new(), Vec::new());
        let mut wb = ([f32::MAX; 3], [f32::MIN; 3]);
        for v in &wv {
            for k in 0..3 {
                s0.extend(v.pos[k].to_le_bytes());
                wb.0[k] = wb.0[k].min(v.pos[k]);
                wb.1[k] = wb.1[k].max(v.pos[k]);
            }
            s1.extend(f16(v.uv[0]).to_le_bytes());
            s1.extend(f16(v.uv[1]).to_le_bytes());
            s1.extend([byte4n(v.nrm[0]), byte4n(v.nrm[1]), byte4n(v.nrm[2]), 0xFF]);
            s1.extend([byte4n(v.tan[0]), byte4n(v.tan[1]), byte4n(v.tan[2]), if v.tan[3] < 0.0 { 0x00 } else { 0xFF }]);
            let r = (v.pos[0] * v.pos[0] + v.pos[2] * v.pos[2]).sqrt();
            // COLOR0.a = 0 tyre (collapsed when blown), 1 rim [N stock wheels, rule I]
            s1.extend([0xFF, 0xFF, 0xFF, if r > 0.72 * radius { 0x00 } else { 0xFF }]);
        }
        wheel.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&ibn, 1, 2, wi.len() as u32, &ib)));
        wheel.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&v0, 0, 12, wv.len() as u32, &s0)));
        wheel.extend(chunk_bytes(CHUNK_BUFFER, buffer_payload(&v1, 0, 16, wv.len() as u32, &s1)));
        let rec = MeshRec { material: hash32_upper(&wmat_name), vdecl: VDECL_UVNTC, ib: hash32(&ibn), vb: [hash32(&v0), hash32(&v1), 0], index_start: 0, prims: (wi.len() / 3) as u32 };
        wheel.extend(chunk_bytes(CHUNK_MODEL, model_payload(&wmodel, wb, 0, &[rec])));
        rep.push(format!("wheel {wmodel}: {} verts, {} tris, radius {radius:.3} m, width {:.3} m", wv.len(), wi.len() / 3, wb.1[1] - wb.0[1]));
    }

    // ---- textures
    let mat0 = s.g.materials.iter().find(|m| m.base_color_image.is_some() && s.g.images[m.base_color_image.unwrap()].0 == "vh_cm_civilian").ok_or("no vh_cm_civilian material")?;
    let img_png = |i: usize| s.g.images[i].1.with_extension("png");
    let (w, h, px) = glb::load_png(&img_png(mat0.base_color_image.unwrap()))?;
    let atlas = Rgba { w: w as usize, h: h as usize, px };
    let nimg = s.g.materials.iter().find_map(|m| m.normal_image).ok_or("no normal map")?;
    let (nw, nh, npx) = glb::load_png(&img_png(nimg))?;
    let nmap = Rgba { w: nw as usize, h: nh as usize, px: npx };
    let mut p1 = atlas.clone();
    for a in p1.px.iter_mut().skip(3).step_by(4) {
        *a = 255; // alpha 1 = DiffuseTint1 (primary paint of the VehicleLook)
    }
    let mut p2 = atlas.clone();
    for a in p2.px.iter_mut().skip(3).step_by(4) {
        *a = 0; // alpha 0 = DiffuseTint2 (secondary paint)
    }
    let spec = Rgba::new(16, 16, [0, 0, 0, 255]);
    let texs = vec![
        TexIn { name: format!("{name}_D"), format: 1, mips: bc::colour_mips(&atlas), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_P1_D"), format: 1, mips: bc::colour_mips(&p1), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_P2_D"), format: 3, mips: { let mut m = bc::colour_mips(&p2); for l in m.iter_mut() { for a in l.px.iter_mut().skip(3).step_by(4) { *a = 0; } } m }, alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_N"), format: 9, mips: bc::normal_mips(&nmap), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_S"), format: 1, mips: bc::colour_mips(&spec), alpha_state: ALPHA_NONE },
    ];
    let ts_path = format!("{path}_ts001");
    let (tperm, ttemp) = weapon::build_texture_set(&texs, &format!("{ts_path}.temp.bin"));
    // the wheel gets its own texture set (like stock WheelStyleNN_ts_001): a TrueCrowd texture-set
    // file shared by two entries is suspected of keeping ORM IsLoaded false [I]
    let wts_path = format!("{path}Wheel_ts_001");
    let wtexs = vec![
        TexIn { name: format!("{name}_W_D"), format: 1, mips: bc::colour_mips(&atlas.resized(512, 512)), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_W_N"), format: 9, mips: bc::normal_mips(&nmap.resized(512, 512)), alpha_state: ALPHA_NONE },
        TexIn { name: format!("{name}_W_S"), format: 1, mips: bc::colour_mips(&spec), alpha_state: ALPHA_NONE },
    ];
    let (wperm, wtemp) = weapon::build_texture_set(&wtexs, &format!("{wts_path}.temp.bin"));
    rep.push(format!("texture set {ts_path}: {} textures (atlas {}x{}), texture-data uid {:08X}", texs.len(), w, h, weapon::texture_data_uid(&format!("{ts_path}.temp.bin"))));

    // ---- report: anchors for the PropertySet / loader
    let bbmin = [bounds.0[0], -hw, 0.0];
    let bbmax = [bounds.1[0], hw, bounds.1[2]];
    rep.push(format!("PropertySet: boundingBoxMin ({:.2} {:.2} {:.2}) boundingBoxMAx ({:.2} {:.2} {:.2})", bbmin[0], bbmin[1], bbmin[2], bbmax[0], bbmax[1], bbmax[2]));
    for d in ["M_DoorL01", "M_DoorL02", "M_DoorR01", "M_DoorR02"] {
        let b = pb(d).unwrap();
        rep.push(format!("  door {d}: length {:.2} m, height {:.2} m (door_phantom_info extentX/door_height)", b.1[0] - b.0[0], b.1[2] - b.0[2]));
    }
    let files = vec![
        (format!("{path}.perm.bin"), body),
        (format!("{path}.temp.bin"), Vec::new()),
        (format!("{path}Wheel.perm.bin"), wheel),
        (format!("{path}Wheel.temp.bin"), Vec::new()),
        (format!("{ts_path}.perm.bin"), tperm),
        (format!("{ts_path}.temp.bin"), ttemp),
        (format!("{wts_path}.perm.bin"), wperm),
        (format!("{wts_path}.temp.bin"), wtemp),
    ];
    Ok(Out { files })
}

// ------------------------------------------------------------------------------------------
// checks

/// Additive check: archive entry uids and resource uids (per chunk type) vs the stock install.
/// The donor body holds two identical ParkourContainers per name, so duplicates inside one file
/// are allowed; across files they are not.
fn collision_check(game: &Path, files: &[(String, Vec<u8>)]) -> Result<(), String> {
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
        let mut mine = std::collections::HashSet::new();
        for c in chunk::walk(d).map_err(|e| format!("{gp}: {e:?}"))? {
            if c.uid == CHUNK_TEXTURE_DATA {
                continue;
            }
            let uid = c.resource_uid().unwrap_or(0);
            n += 1;
            if mine.insert((c.uid, uid)) {
                if let Some(o) = ours.insert((c.uid, uid), gp.clone()) {
                    eprintln!("CLASH resource {uid:08X} produced in {o} and {gp}");
                    bad += 1;
                }
            }
            let (same, _) = stock.check(c.uid, uid);
            if same {
                eprintln!("CLASH resource {uid:08X} '{}' (chunk {:08X}) already exists in stock", c.resource_name().unwrap_or(""), c.uid);
                bad += 1;
            }
            if c.uid == CHUNK_TEXTURE {
                let tdh = r32(c.data(), 0xB0);
                if stock.check(crate::stockres::TEXTURE_FILE, tdh).0 {
                    eprintln!("CLASH texture file uid {tdh:08X} already used by a stock texture set");
                    bad += 1;
                }
            }
        }
        // collision body uids (registered by the bundle loader)
        for c in chunk::walk(d).unwrap().iter().filter(|c| c.uid == CHUNK_COLL_BUNDLE) {
            let p = c.data();
            let nb = r32(p, 0x58) as usize;
            let mut b = align16(0x88 + nb * 10) + r32(p, 0x5C) as usize;
            for _ in 0..nb {
                b = align16(b);
                let u = r32(p, b + 0x18);
                n += 1;
                if stock.check(CHUNK_EDGES, u).0 || stock.check(CHUNK_PARKOUR, u).0 {
                    eprintln!("CLASH collision body uid {u:08X} is a stock body name");
                    bad += 1;
                }
                b += r32(p, b + 0xDC) as usize;
            }
        }
    }
    if bad > 0 {
        return Err(format!("additive check failed: {bad} stock uid clash(es)"));
    }
    println!("collision check: {n} uids ({} archive entries + resources + texture-file + collision-body uids), none in the stock install, none produced twice", files.len());
    Ok(())
}

/// Read every produced file back with the sd-data readers and compare structure with the donor.
fn validate(files: &[(String, Vec<u8>)], donor: &Donor, name: &str, path: &str, lhd: bool) -> Result<(), String> {
    let get = |gp: &str| files.iter().find(|f| f.0.eq_ignore_ascii_case(gp)).map(|f| f.1.as_slice()).ok_or(format!("missing {gp}"));
    let body = get(&format!("{path}.perm.bin"))?;
    let cs = chunk::walk(body).map_err(|e| format!("body walk: {e:?}"))?;
    let dcs = chunk::walk(&donor.body).unwrap();
    let dn = donor.name.to_ascii_uppercase();
    let mut bad = Vec::new();
    for c in &cs {
        if c.data_offset != 0 || c.chunk_size % 16 != 0 {
            bad.push(format!("chunk {:08X} '{}' not 16-aligned", c.uid, c.resource_name().unwrap_or("")));
        }
    }
    // model + buffers + palette
    let mc = find(&cs, CHUNK_MODEL, &format!("{name}_MT00_BODY_A"))?;
    let m = sd_data::model::Model::parse(mc).ok_or("body model parse")?;
    let pal = find_uid(&cs, CHUNK_BONEPAL, m.bone_palette_uid).and_then(sd_data::rig::BonePalette::parse).ok_or("body palette handle does not resolve")?;
    let dpal = sd_data::rig::BonePalette::parse(find(&dcs, CHUNK_BONEPAL, &format!("{dn}_MT00_BODY_A.BonePalette"))?).unwrap();
    if pal.bones.iter().map(|b| &b.0).ne(dpal.bones.iter().map(|b| &b.0)) {
        bad.push("palette bone list differs from the donor".into());
    }
    let mut tris = 0;
    let bufs: Vec<sd_data::model::Buffer> = cs.iter().filter_map(sd_data::model::Buffer::parse).collect();
    for (i, mesh) in m.meshes.iter().enumerate() {
        if find_uid(&cs, CHUNK_MATERIAL, mesh.material_uid).is_none() {
            bad.push(format!("mesh {i}: material {:08X} not in the file", mesh.material_uid));
        }
        let ib = find_uid(&cs, CHUNK_BUFFER, mesh.index_buffer_uid).ok_or(format!("mesh {i}: index buffer missing"))?.data();
        let nidx = r32(ib, 0x6C) as usize;
        let need = if mesh.vdecl_uid == VDECL_GLASS { [24, 8, 12] } else { [24, 8, 4] };
        let mut nv = usize::MAX;
        for k in 0..3 {
            let b = find_uid(&cs, CHUNK_BUFFER, mesh.vertex_buffer_uids[k]).ok_or(format!("mesh {i}: vb{k} missing"))?.data();
            if r32(b, 0x68) != need[k] || r32(b, 0x5C) != r32(b, 0x68) * r32(b, 0x6C) {
                bad.push(format!("mesh {i} vb{k}: stride {} != {}", r32(b, 0x68), need[k]));
            }
            nv = nv.min(r32(b, 0x6C) as usize);
        }
        let decoded = sd_data::model::extract(mesh, |u| bufs.iter().find(|b| b.name_uid == u));
        if let Ok(md) = decoded {
            tris += md.indices.len() / 3;
            if md.indices.iter().any(|&x| x as usize >= nv) || md.indices.len() / 3 > nidx {
                bad.push(format!("mesh {i}: index out of range"));
            }
        } else {
            bad.push(format!("mesh {i}: sd-data could not decode it (decl {:08X})", mesh.vdecl_uid));
        }
        // material parameter table identical to its donor material (names/types), textures resolvable
        let mp = find_uid(&cs, CHUNK_MATERIAL, mesh.material_uid).unwrap().data();
        let np = r32(mp, 0x70) as usize;
        let sig: Vec<u32> = (0..np).map(|k| r32(mp, 0x80 + k * 0x38)).collect();
        let dmatch = dcs.iter().filter(|c| c.uid == CHUNK_MATERIAL).any(|c| {
            let d = c.data();
            let dn = r32(d, 0x70) as usize;
            dn == np && (0..dn).all(|k| r32(d, 0x80 + k * 0x38) == sig[k])
        });
        if !dmatch {
            bad.push(format!("mesh {i}: material parameter table matches no donor material"));
        }
    }
    // morph target MT01: same mesh table as MT00, one morph buffer per vertex group of equal size
    {
        let mm = sd_data::model::Model::parse(find(&cs, CHUNK_MODEL, &format!("{name}_MT01_BODY_A"))?).ok_or("MT01 parse")?;
        if find_uid(&cs, CHUNK_BONEPAL, mm.bone_palette_uid).is_none() {
            bad.push("MT01 palette handle does not resolve".into());
        }
        if m.meshes.len() > 8 {
            bad.push(format!("body has {} meshes (max 8: bullet-decal query slots)", m.meshes.len()));
        }
        if mm.meshes.len() != m.meshes.len() {
            bad.push("MT01 mesh count differs from MT00".into());
        }
        for (a, b) in m.meshes.iter().zip(mm.meshes.iter()) {
            let n0 = find_uid(&cs, CHUNK_BUFFER, a.vertex_buffer_uids[0]).map(|c| r32(c.data(), 0x6C));
            let n1 = find_uid(&cs, CHUNK_BUFFER, b.vertex_buffer_uids[0]).map(|c| (r32(c.data(), 0x6C), r32(c.data(), 0x68)));
            if n1.map(|x| x.1) != Some(8) || n1.map(|x| x.0) != n0 || a.material_uid != b.material_uid || a.vdecl_uid != b.vdecl_uid {
                bad.push(format!("MT01 mesh does not mirror MT00 ({n0:?} vs {n1:?})"));
            }
        }
    }
    // skin: blend index 0 within the palette, every bone used exists in the rig
    let rig = sd_data::rig::Rig::parse(find(&cs, CHUNK_RIG, name)?)?.ok_or("rig parse")?;
    let drig = sd_data::rig::Rig::parse(find(&dcs, CHUNK_RIG, &dn)?)?.unwrap();
    if rig.skeleton.bones != drig.skeleton.bones || rig.skeleton.parents != drig.skeleton.parents {
        bad.push("rig bones/hierarchy differ from the donor".into());
    }
    for i in 0..rig.skeleton.bones.len() {
        let (a, b) = (rig.skeleton.ref_pose[i].1, drig.skeleton.ref_pose[i].1);
        let swapped = lhd && (rig.skeleton.bones[i].starts_with("C_FeetSync0") || rig.skeleton.bones[i].starts_with("C_HandSync"));
        if !swapped && (0..4).any(|k| (a[k] - b[k]).abs() > 1e-6) {
            bad.push(format!("bone {} rotation changed", rig.skeleton.bones[i]));
        }
    }
    let ms = rig.skeleton.model_space();
    let rp = find(&cs, CHUNK_RIG, name)?.data();
    let (_, inv0) = rig_layout(rp, ms.len())?;
    for (i, mm) in ms.iter().enumerate() {
        let inv = rigid_inv(mm);
        if (0..4).any(|c| (0..4).any(|r| (rf(rp, inv0 + i * 64 + c * 16 + r * 4) - inv[c][r]).abs() > 1e-3)) {
            bad.push(format!("bone {} inverse bind inconsistent", rig.skeleton.bones[i]));
        }
    }
    let bi = |n: &str| rig.skeleton.bones.iter().position(|b| b == n).unwrap();
    let (wl1, wl2, wr1) = (mtrans(&ms[bi("M_WheelL01")]), mtrans(&ms[bi("M_WheelL02")]), mtrans(&ms[bi("M_WheelR01")]));
    println!(
        "rig {}: wheelbase {:.3} m, front track {:.3} m, wheel centre z {:.3}; seat C_SeatSync01 ({:.3} {:.3} {:.3}), M_Steer ({:.3} {:.3} {:.3})",
        rig.name,
        wl1[0] - wl2[0],
        wl1[1] - wr1[1],
        wl1[2],
        mtrans(&ms[bi("C_SeatSync01")])[0],
        mtrans(&ms[bi("C_SeatSync01")])[1],
        mtrans(&ms[bi("C_SeatSync01")])[2],
        mtrans(&ms[bi("M_Steer")])[0],
        mtrans(&ms[bi("M_Steer")])[1],
        mtrans(&ms[bi("M_Steer")])[2]
    );
    // collision: the bundle reads back with the port's collision reader
    let bc = find(&cs, CHUNK_COLL_BUNDLE, name)?;
    match sd_data::collision::CollisionMesh::parse(bc) {
        Ok(Some(cm)) => {
            if let Some((a, b)) = cm.bounds() {
                println!("collision mesh shapes read back: {} triangles, bounds ({:.2} {:.2} {:.2}) .. ({:.2} {:.2} {:.2})", cm.triangles.len(), a[0], a[1], a[2], b[0], b[1], b[2]);
            }
        }
        Ok(None) => bad.push("collision bundle not recognised".into()),
        Err(e) => bad.push(format!("collision bundle: {e}")),
    }
    let names_need = ["Body_P", "BodyBullet_P", "DoorL01_P", "DoorR01_P"];
    let p = bc.data();
    let nb = r32(p, 0x58) as usize;
    let mut b = align16(0x88 + nb * 10) + r32(p, 0x5C) as usize;
    let mut uids = Vec::new();
    for _ in 0..nb {
        b = align16(b);
        uids.push(r32(p, b + 0x18));
        b += r32(p, b + 0xDC) as usize;
    }
    for s in names_need {
        if !uids.contains(&hash32_upper(&format!("{name}_{s}"))) {
            bad.push(format!("collision has no {name}_{s} (looked up by modelName)"));
        }
    }
    // what the exe's CollisionMeshData ctor (GOG 0x97CA0) needs: every body's root-list child has
    // the donor's class, and every MOPP body has an EMS at [mopp+0x58] with the blob's subpart count
    {
        let dbc = find(&dcs, CHUNK_COLL_BUNDLE, &dn)?;
        let classes = |p: &[u8]| -> Result<Vec<String>, String> {
            let nb = r32(p, 0x58) as usize;
            let size = r32(p, 0x5C) as usize;
            let pfo = align16(0x88 + nb * 10);
            let pf = Packfile::parse(&p[pfo..pfo + size])?;
            let root = pf.find_objects("hkpListShape").min_by_key(|o| (o.section, o.offset)).ok_or("no root list")?;
            let (ch, nch) = pf.array(Ptr { section: root.section, offset: root.offset + 0x30 });
            let ch = ch.ok_or("root list empty")?;
            let cls = |q: Ptr| pf.objects.iter().find(|o| o.0 == q.section && o.1 == q.offset).map(|o| o.2.clone()).unwrap_or_default();
            let mut out = Vec::new();
            for k in 0..nch {
                let sh = pf.deref(Ptr { section: ch.section, offset: ch.offset + k * 0x20 }).ok_or("null child")?;
                let mut c = cls(sh);
                if c == "hkpMoppBvTreeShape" {
                    let e = pf.deref(Ptr { section: sh.section, offset: sh.offset + 0x58 }).ok_or("MOPP without child at +0x58")?;
                    let (_, nsp) = pf.array(Ptr { section: e.section, offset: e.offset + 0xF0 });
                    c = format!("{c}>{}[{nsp}]", cls(e));
                }
                out.push(c);
            }
            Ok(out)
        };
        let (mine, theirs) = (classes(bc.data())?, classes(dbc.data())?);
        if mine != theirs {
            bad.push(format!("collision shape tree differs from the donor: {mine:?} vs {theirs:?}"));
        } else {
            println!("collision shape tree = donor's ({} bodies: {})", mine.len(), mine.join(", "));
        }
    }
    // structure vs donor: chunk type counts
    let count = |v: &[Chunk], t: u32| v.iter().filter(|c| c.uid == t).count();
    for (t, what) in [(CHUNK_COLL_BUNDLE, "CollisionMeshBundle"), (CHUNK_EDGES, "E5150CC0"), (CHUNK_PARKOUR, "ParkourContainer"), (CHUNK_RIG, "RigResource")] {
        if count(&cs, t) != count(&dcs, t) {
            bad.push(format!("{what}: {} chunks, donor {}", count(&cs, t), count(&dcs, t)));
        }
    }
    // wheel + texture set
    let wheel = get(&format!("{path}Wheel.perm.bin"))?;
    let wcs = chunk::walk(wheel).map_err(|e| format!("wheel walk: {e:?}"))?;
    let wm = sd_data::model::Model::parse(find(&wcs, CHUNK_MODEL, &format!("{name}WHEEL_A"))?).ok_or("wheel model")?;
    let wbufs: Vec<sd_data::model::Buffer> = wcs.iter().filter_map(sd_data::model::Buffer::parse).collect();
    if wm.meshes.len() != 1 || sd_data::model::extract(&wm.meshes[0], |u| wbufs.iter().find(|b| b.name_uid == u)).is_err() {
        bad.push("wheel model does not decode".into());
    }
    let ts = get(&format!("{path}_ts001.perm.bin"))?;
    let tsc = chunk::walk(ts).map_err(|e| format!("ts walk: {e:?}"))?;
    let tex_uids: Vec<u32> = tsc.iter().filter_map(|c| c.resource_uid()).collect();
    for s in ["D", "P1_D", "P2_D", "N", "S"] {
        if !tex_uids.contains(&hash32(&format!("{name}_{s}"))) {
            bad.push(format!("texture {name}_{s} missing"));
        }
    }
    let wts = chunk::walk(get(&format!("{path}Wheel_ts_001.perm.bin"))?).map_err(|e| format!("wheel ts walk: {e:?}"))?;
    for s in ["_W_D", "_W_N", "_W_S"] {
        if !wts.iter().any(|c| c.resource_uid() == Some(hash32(&format!("{name}{s}")))) {
            bad.push(format!("wheel texture {name}{s} missing"));
        }
    }
    let temp = get(&format!("{path}_ts001.temp.bin"))?;
    for c in &tsc {
        if sd_data::texture::Texture::parse(c).is_none() {
            bad.push(format!("texture chunk {:08X} does not parse", c.resource_uid().unwrap_or(0)));
        }
        let d = c.data();
        let (pos, size) = (u64::from_le_bytes(d[0x80..0x88].try_into().unwrap()) as usize, r32(d, 0x78) as usize);
        if pos + size > temp.len() {
            bad.push(format!("texture {} pixels past the temp file", c.resource_name().unwrap_or("")));
        }
    }
    println!("read-back: body {} chunks ({} meshes, {tris} triangles), wheel {} chunks, texture set {} textures", cs.len(), m.meshes.len(), wcs.len(), tsc.len());
    if !bad.is_empty() {
        for b in &bad {
            eprintln!("VERIFY: {b}");
        }
        return Err(format!("VEHICLE_MODEL_VERIFY FAILED ({} problems)", bad.len()));
    }
    Ok(())
}
