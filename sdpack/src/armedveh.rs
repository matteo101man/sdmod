//! `sdpack armed-vehicle-model`: a rigid-part military vehicle glTF from The Saboteur (tank,
//! armed Kuebelwagen/Sturmwagen) -> a NEW Sleeping Dogs drivable vehicle with extra rigid parts
//! (turret, gun, mounted machine gun) on spare donor bones for the loader's turret driver
//! (loader/src/vehweapon.cc). A copy of `vehicle.rs` (the Citroen pipeline, specs/VEHICLE.md)
//! generalised for vehicles without doors / steering wheel / civilian atlas; spec:
//! specs/VEHICLE_WEAPONS.md.
//!
//!   sdpack armed-vehicle-model <body.glb> --name TANKPZ3 --path "Data\Mods\Tank\PanzerIII" --out <src>
//!       [--donor 625MHC01] [--donor-wheel "Data\Vehicles_New\WheelStyle13"] [--scale 0.9] [--game <dir>]
//!       [--part <sabNode>=<SDBone>]...        geometry under that Saboteur node -> SD bone
//!       [--attach <part.glb>@<sabNode>=<SDBone>]...  merge a separate Saboteur mesh at a hardpoint
//!       [--pivot <SDBone>=<sabNode>]...       place a rig bone on a Saboteur node (after the frame map)
//!       [--drop <sabNode>]...                 leave geometry under that node out
//!       [--seat <sabNode>]                    driver seat (C_SeatSync01) at this node (no steering wheel)
//!       [--lhd]                               left-hand drive (specs/VEHICLE.md 7.6)
//!       [--report-bones <b1,b2,..>]           print index / model-space pivot / rotation for mod.ini
//!
//! Differences to vehicle-model: one material + texture triple per Saboteur colour image (no
//! single civilian atlas; Saboteur paint flags are not used: military paint is in the textures),
//! camouflage / detail multiply terms baked into a per-image texture variant, decals dropped,
//! body vertex groups split at 5000 vertices, door / steering / rear-seat bones fall back to the
//! donor's (axis-wise mapped) when the vehicle has no such parts.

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
    for x in [
        "bone_turret", "bone_turret_pristine", "bone_turret_damage", "bone_hatch", "hp_barrel", "hp_mg_front", "hp_mg_mount", "hp_mg_gunner",
        "hp_shelleject", "barrel_pristine", "barrel_damage", "mg_front_pristine", "mg_front_damage", "windshield_pristine", "windshield_damage",
        "sparetire_pristine", "sparetire_damage", "Damage",
    ] {
        n.push(x.to_string());
    }
    n.extend(extra_names().iter().cloned());
    n.into_iter().map(|s| (pandemic_hash(&s), s)).collect()
}

/// names given on the command line (--part / --pivot / --attach / --drop / --seat): resolvable too
static EXTRA_NAMES: std::sync::OnceLock<Vec<String>> = std::sync::OnceLock::new();
fn extra_names() -> &'static Vec<String> {
    EXTRA_NAMES.get_or_init(Vec::new)
}

/// command-line options of armed-vehicle-model
#[derive(Default, Clone)]
struct Opts {
    parts: Vec<(String, String)>,
    attach: Vec<(PathBuf, String, String)>,
    pivots: Vec<(String, String)>,
    drops: Vec<String>,
    seat: Option<String>,
    seat_height_offset: f32,
    report: Vec<String>,
    /// uniform scale of the MOPP (bullet) mesh bodies (default: mean of length / height factors)
    mopp_scale: Option<f32>,
    /// replace the chassis convex hulls (Body_P list) by boxes: lower = body without the upper
    /// part, upper = the geometry of this bone (tank: hull + turret)
    box_upper: Option<String>,
    /// left-hand drive (specs/VEHICLE.md 7.6): steering wheel + driver on the left, door roles
    /// swapped (left front door = M_DoorR01), anchors mirrored, front-door collision renamed
    lhd: bool,
    front_hinged: bool,
    rear_wheel: bool,
    wheel_radius: Option<f32>,
    door_entry_anchor: bool,
    plain_paint: bool,
    matte_body: bool,
}

// ------------------------------------------------------------------------------------------
// glb side

#[allow(dead_code)] // Paint1/Paint2 kept for parity with vehicle.rs (military parts are all Misc)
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
    /// source mesh: 0 = the body glb, k = k-th --attach part
    src: usize,
    /// base colour image name + optional albedo multiply term (image, uv scale)
    img: Option<String>,
    term: Option<(String, [f32; 2])>,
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

fn leak(s: &str) -> &'static str {
    Box::leak(s.to_string().into_boxed_str())
}

fn classify(s: &Sab, rep: &mut Vec<String>, o: &Opts, src: usize, forced: Option<&str>) -> Vec<Prim> {
    let mut out = Vec::new();
    for (ni, n) in s.g.nodes.iter().enumerate() {
        let Some(mi) = n.mesh else { continue };
        let anc = s.ancestors(ni);
        let an: Vec<&str> = anc.iter().map(|&a| s.names[a].as_str()).collect();
        if an.iter().any(|a| a.to_ascii_lowercase().ends_with("_damage") || a.eq_ignore_ascii_case("damage")) {
            continue;
        }
        if an.iter().chain(std::iter::once(&s.names[ni].as_str())).any(|a| o.drops.iter().any(|d| d.eq_ignore_ascii_case(a))) {
            continue;
        }
        // --part override: nearest ancestor named on the command line
        let over: Option<&'static str> = forced.map(leak).or_else(|| an.iter().find_map(|a| o.parts.iter().find(|(k, _)| k.eq_ignore_ascii_case(a)).map(|(_, b)| leak(b))));
        let first = an.iter().find(|a| !a.chars().all(|c| c.is_ascii_hexdigit())).copied().unwrap_or("");
        let (mut bone, mut wheel, mut steer) = (Some("M_Body"), None, false);
        match first {
            // LHD: the driver-door ROLE (M_DoorR01, track 3 of Car_Drive_In/Out_Object) goes on the
            // LEFT front door, the front-passenger role (M_DoorL01) on the right one
            "door_fl_pristine" => bone = Some(if o.lhd { "M_DoorR01" } else { "M_DoorL01" }),
            "door_fr_pristine" => bone = Some(if o.lhd { "M_DoorL01" } else { "M_DoorR01" }),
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
        if let Some(b) = over {
            (bone, wheel, steer) = (Some(b), None, false);
        }
        for (pi, p) in s.g.meshes[mi].iter().enumerate() {
            let Some(m) = p.material else { continue };
            let jm = &s.j["materials"][m]["extras"]["nativeMaterial"];
            if jm.is_null() {
                continue; // depth / shadow passes (no native colour-pass material)
            }
            let _flags = jm["flags"].as_u64().unwrap_or(0);
            let tex0 = jm["textures"][0].as_str().unwrap_or("");
            let gm = &s.g.materials[m];
            if tex0.starts_with("dec") {
                rep.push(format!("skip {} prim {pi}: decal '{tex0}'", s.names[ni]));
                continue;
            }
            let cls = if gm.alpha == AlphaMode::Blend {
                if tex0.contains("windowglass") {
                    Cls::Glass
                } else {
                    rep.push(format!("skip {} prim {pi}: BLEND overlay '{tex0}' (decal / damage layer)", s.names[ni]));
                    continue;
                }
            } else {
                Cls::Misc // military vehicles: colour comes from the texture, not the VehicleLook paint
            };
            let img = gm.base_color_image.map(|i| s.g.images[i].0.clone());
            let ta = &s.j["materials"][m]["extras"]["nativeAlbedoTerm"];
            let term = if ta["kind"].as_str() == Some("multiply") {
                let sc = &ta["uv_scale"];
                Some((ta["texture"].as_str().unwrap_or("").to_string(), [sc[0].as_f64().unwrap_or(1.0) as f32, sc[1].as_f64().unwrap_or(1.0) as f32]))
            } else {
                None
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
            out.push(Prim { node: ni, prim: pi, cls, double_sided: ds && cls != Cls::Glass, bone: b, wheel, steer, src, img, term });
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
pub(crate) struct Affine {
    pub(crate) a: [f32; 3],
    pub(crate) b: [f32; 3],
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

pub(crate) struct RigFit {
    pub(crate) payload: Vec<u8>,
    pub(crate) report: Vec<String>,
}

fn rig_layout(p: &[u8], nb: usize) -> Result<(usize, usize), String> {
    let hs = r32(p, 0x5C) as usize;
    let nmm = r32(p, 0x80) as usize;
    let ncm = r32(p, 0x90) as usize;
    let after = sd_data::rig::HAVOK_OFFSET + hs + nb * 12 + nmm * 8 + ncm * 8;
    Ok((after, align16(after)))
}

/// Ref-pose entry offsets (payload-absolute) of every bone in the rig's Havok image.
fn refpose_offset(p: &[u8]) -> Result<usize, String> {
    let hs = r32(p, 0x5C) as usize;
    let base = sd_data::rig::HAVOK_OFFSET;
    let img = &p[base..base + hs];
    let pf = Packfile::parse(img)?;
    let obj = pf.find_objects("hkaSkeleton").next().ok_or("no hkaSkeleton")?;
    let rp = pf.deref(Ptr { section: obj.section, offset: obj.offset + 0x38 }).ok_or("no ref pose")?;
    Ok(base + pf.sections[rp.section].start + rp.offset)
}

pub(crate) fn fit_rig(rig_chunk: &Chunk, new_name: &str, targets: &BTreeMap<&'static str, [f32; 3]>, local_over: &BTreeMap<&'static str, [f32; 3]>, rot_over: &BTreeMap<&'static str, [f32; 4]>, aff: &Affine) -> Result<RigFit, String> {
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
fn map_bundle(p: &mut Vec<u8>, a: &Affine, uni: &Affine, rename_body: &dyn Fn(u32) -> Option<u32>, boxes: &[([f32; 3], [f32; 3])]) -> Result<Vec<String>, String> {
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
    if !boxes.is_empty() {
        // chassis hulls: hkpConvexTransformShape (translation t, identity rot/scale) -> convex
        // vertices; sorted by height, the lower one becomes boxes[0], the upper one boxes[1].
        // Every vertex slot gets a box corner (cycled), every plane slot one of the 6 face planes,
        // inset by the convex radius, so vertex / plane counts (and the packfile) stay unchanged.
        let mut hulls: Vec<(usize, [f32; 3], f32)> = Vec::new(); // (convex abs offset, t, centre z)
        for (si, off, cls) in pf.objects.iter() {
            if cls != "hkpConvexTransformShape" {
                continue;
            }
            let at = abs(Ptr { section: *si, offset: *off });
            let ch = pf.deref(Ptr { section: *si, offset: off + 0x30 }).ok_or("transform shape without child")?;
            let t = [rf(p, at + 0x40), rf(p, at + 0x44), rf(p, at + 0x48)];
            let ca = abs(ch);
            hulls.push((ca, t, rf(p, ca + 0x48) + t[2]));
        }
        hulls.sort_by(|x, y| x.2.partial_cmp(&y.2).unwrap());
        if hulls.len() != boxes.len() {
            return Err(format!("--box-collision: {} chassis hulls, {} boxes", hulls.len(), boxes.len()));
        }
        for ((ca, t, _), bx) in hulls.iter().zip(boxes) {
            let ch = pf.objects.iter().find(|o| abs(Ptr { section: o.0, offset: o.1 }) == *ca).ok_or("hull object")?;
            let r = rf(p, ca + 0x20);
            let lo = [bx.0[0] - t[0] + r, bx.0[1] - t[1] + r, bx.0[2] - t[2] + r];
            let hi = [bx.1[0] - t[0] - r, bx.1[1] - t[1] - r, bx.1[2] - t[2] - r];
            for k in 0..3 {
                wf(p, ca + 0x30 + 4 * k, 0.5 * (hi[k] - lo[k]));
                wf(p, ca + 0x40 + 4 * k, 0.5 * (hi[k] + lo[k]));
            }
            let nv = r32(p, ca + 0x60) as usize;
            let (rv, nrv) = pf.array(Ptr { section: ch.0, offset: ch.1 + 0x50 });
            let rv = abs(rv.ok_or("hull without vertices")?);
            for v in 0..nrv * 4 {
                let c = v.min(nv.max(1) - 1) % 8; // padding slots repeat the last real vertex
                let corner = [if c & 1 != 0 { hi[0] } else { lo[0] }, if c & 2 != 0 { hi[1] } else { lo[1] }, if c & 4 != 0 { hi[2] } else { lo[2] }];
                let (g, l) = (v / 4, v % 4);
                for k in 0..3 {
                    wf(p, rv + g * 48 + k * 16 + l * 4, corner[k]);
                }
            }
            let (pl, npl) = pf.array(Ptr { section: ch.0, offset: ch.1 + 0x68 });
            let pl = abs(pl.ok_or("hull without planes")?);
            let planes = [[1.0, 0.0, 0.0, -hi[0]], [-1.0, 0.0, 0.0, lo[0]], [0.0, 1.0, 0.0, -hi[1]], [0.0, -1.0, 0.0, lo[1]], [0.0, 0.0, 1.0, -hi[2]], [0.0, 0.0, -1.0, lo[2]]];
            for k in 0..npl {
                for c in 0..4 {
                    wf(p, pl + k * 16 + 4 * c, planes[k % 6][c]);
                }
            }
            notes.push(format!("  chassis hull -> box ({:.2} {:.2} {:.2})..({:.2} {:.2} {:.2}): {nv} vertices, {npl} planes", bx.0[0], bx.0[1], bx.0[2], bx.1[0], bx.1[1], bx.1[2]));
        }
        // every list AABB also encloses the boxes
        for (si, off, cls) in pf.objects.iter() {
            if cls != "hkpListShape" {
                continue;
            }
            let at = abs(Ptr { section: *si, offset: *off });
            let (mut lo, mut hi) = ([0f32; 3], [0f32; 3]);
            for k in 0..3 {
                let c = rf(p, at + 0x60 + 4 * k);
                let h = rf(p, at + 0x50 + 4 * k);
                lo[k] = boxes.iter().map(|b| b.0[k]).fold(c - h, f32::min);
                hi[k] = boxes.iter().map(|b| b.1[k]).fold(c + h, f32::max);
            }
            for k in 0..3 {
                wf(p, at + 0x60 + 4 * k, 0.5 * (lo[k] + hi[k]));
                wf(p, at + 0x50 + 4 * k, 0.5 * (hi[k] - lo[k]));
            }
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
    ntex: usize,
}

fn multi(args: &[String], flag: &str) -> Vec<String> {
    args.windows(2).filter(|w| w[0] == flag).map(|w| w[1].clone()).collect()
}

fn kv(s: &str, sep: char) -> Result<(String, String), String> {
    s.split_once(sep).map(|(a, b)| (a.trim().to_string(), b.trim().to_string())).ok_or(format!("'{s}': expected a{sep}b"))
}

pub fn cmd(args: &[String], game_default: &str) -> Result<(), String> {
    let glb_path = PathBuf::from(args.first().filter(|a| !a.starts_with("--")).ok_or("armed-vehicle-model: missing <body.glb>")?);
    let name = arg(args, "--name").ok_or("missing --name")?.to_ascii_uppercase();
    let mut o = Opts::default();
    for x in multi(args, "--part") {
        o.parts.push(kv(&x, '=')?);
    }
    for x in multi(args, "--pivot") {
        o.pivots.push(kv(&x, '=')?);
    }
    for x in multi(args, "--attach") {
        let (f, rest) = kv(&x, '@')?;
        let (node, bone) = kv(&rest, '=')?;
        o.attach.push((PathBuf::from(f), node, bone));
    }
    o.drops = multi(args, "--drop");
    o.seat = arg(args, "--seat");
    o.seat_height_offset = arg(args, "--seat-height-offset")
        .map(|value| value.parse::<f32>().ok().filter(|v| v.is_finite()).ok_or("invalid --seat-height-offset"))
        .transpose()?.unwrap_or(0.0);
    o.mopp_scale = arg(args, "--mopp-scale").map(|x| x.parse().map_err(|_| "bad --mopp-scale")).transpose()?;
    o.box_upper = arg(args, "--box-collision");
    o.lhd = args.iter().any(|a| a == "--lhd");
    o.front_hinged = args.iter().any(|a| a == "--front-hinged");
    o.rear_wheel = args.iter().any(|a| a == "--rear-wheel");
    o.plain_paint = args.iter().any(|a| a == "--plain-paint");
    o.matte_body = args.iter().any(|a| a == "--matte-body");
    o.door_entry_anchor = args.iter().any(|a| a == "--door-entry-anchor");
    o.wheel_radius = arg(args, "--wheel-radius")
        .map(|value| value.parse::<f32>().ok().filter(|r| (0.1..=1.0).contains(r)).ok_or("invalid --wheel-radius"))
        .transpose()?;
    o.report = arg(args, "--report-bones").map(|r| r.split(',').map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).collect()).unwrap_or_default();
    let mut names: Vec<String> = o.parts.iter().map(|p| p.0.clone()).chain(o.pivots.iter().map(|p| p.1.clone())).chain(o.attach.iter().map(|a| a.1.clone())).chain(o.drops.iter().cloned()).collect();
    names.extend(o.seat.iter().cloned());
    let _ = EXTRA_NAMES.set(names);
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
    let res = build(&glb_path, &name, &path, &donor, scale, args.iter().any(|a| a == "--full-parts"), &o, &mut rep)?;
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
    validate(&res.files, &donor, &name, &path, res.ntex, o.lhd)?;
    println!("ARMED_VEHICLE_MODEL_VERIFY PASSED");
    Ok(())
}

fn build(glb_path: &Path, name: &str, path: &str, donor: &Donor, scale: f32, full_parts: bool, o: &Opts, rep: &mut Vec<String>) -> Result<Out, String> {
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
    let mut prims = classify(&s, rep, o, 0, None);
    // --attach parts: placed in the body's native frame at the host node's world transform
    let mut atts: Vec<(Sab, M4)> = Vec::new();
    for (k, (f, node, bone)) in o.attach.iter().enumerate() {
        let a = Sab::load(f)?;
        let hi = s.node(node).ok_or(format!("--attach: body glb has no node {node}"))?;
        let m = s.g.world(hi);
        let ap = classify(&a, rep, o, k + 1, Some(bone));
        rep.push(format!("attach {} at {node} -> {bone}: {} primitives", f.display(), ap.len()));
        prims.extend(ap);
        atts.push((a, m));
    }
    let sab_of = |src: usize| -> &Sab { if src == 0 { &s } else { &atts[src - 1].0 } };
    let world_prim = |pr: &Prim| -> (Vec<[f32; 3]>, Vec<[f32; 3]>, Vec<[f32; 2]>, Vec<u32>) {
        if pr.src == 0 {
            return s.world_prim(pr.node, pr.prim);
        }
        let (a, m) = &atts[pr.src - 1];
        let (p, n, u, i) = a.world_prim(pr.node, pr.prim);
        (p.iter().map(|&v| glb::xform_point(m, v)).collect(), n.iter().map(|&v| norm(glb::xform_dir(m, v))).collect(), u, i)
    };
    // colour / normal images by name over all sources (external PNGs next to each glb)
    let mut img_path: HashMap<String, PathBuf> = HashMap::new();
    for src in std::iter::once(&s).chain(atts.iter().map(|a| &a.0)) {
        for (nm, p) in &src.g.images {
            if !p.as_os_str().is_empty() {
                img_path.entry(nm.clone()).or_insert_with(|| p.with_extension("png"));
            }
        }
    }
    let mut img_cache: HashMap<String, Rgba> = HashMap::new();
    let mut load_img = |nm: &str| -> Result<Rgba, String> {
        if let Some(r) = img_cache.get(nm) {
            return Ok(r.clone());
        }
        let p = img_path.get(nm).ok_or(format!("image {nm}: no external PNG"))?;
        let (w, h, px) = glb::load_png(p)?;
        let r = Rgba { w: w as usize, h: h as usize, px };
        img_cache.insert(nm.to_string(), r.clone());
        Ok(r)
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
    struct PV {
        cls: Cls,
        ds: bool,
        bone: &'static str,
        verts: Vec<Vtx>,
        tris: Vec<u32>,
        /// texture key (index into `texkeys`)
        tk: u16,
    }
    let mut pvs: Vec<PV> = Vec::new();
    let mut front_wheel = Vec::new();
    let mut rear_wheel = Vec::new();
    // wheel centres = centre of each wheel's own geometry (the Saboteur front wheel bones sit on
    // the tyre's inner face, the rear ones in the middle; one shared SD wheel model needs centres)
    let mut wheel_box: HashMap<&'static str, ([f32; 3], [f32; 3])> = HashMap::new();
    for pr in prims.iter().filter(|p| p.wheel.is_some()) {
        let (pos, _, _, idx) = world_prim(pr);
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
    let mut kept: Vec<usize> = Vec::new(); // prims index of each pvs entry
    for (pi_, pr) in prims.iter().enumerate() {
        let (pos, nrm, uv, idx) = world_prim(pr);
        let (mut pos, mut nrm, mut uv, mut idx) = compact(pos, nrm, uv, idx);
        let sb = sab_of(pr.src);
        let mat_mask = sb.g.nodes[pr.node].mesh.and_then(|m| sb.g.meshes[m][pr.prim].material).is_some_and(|m| sb.g.materials[m].alpha == AlphaMode::Mask);
        if mat_mask && pr.cls != Cls::Glass {
            if let Some(im) = &pr.img {
                let a = load_img(im)?;
                cut_tris += crate::vehicle_cutout::bake_mask(&mut pos, &mut nrm, &mut uv, &mut idx, &a, 0.5);
                (pos, nrm, uv, idx) = compact(pos, nrm, uv, idx);
            }
            if idx.is_empty() {
                continue;
            }
        }
        if tile_shift {
            uv_tile_shift(&mut pos, &mut nrm, &mut uv, &mut idx);
        }
        if let Some(w) = pr.wheel {
            if w != "wheel_fr" && !(o.rear_wheel && w == "wheel_rr") {
                continue;
            }
            // right front wheel = template (right wheels have identity bones, axle along Y)
            let c = wheel_centre(w)?;
            let mut vs: Vec<Vtx> = (0..pos.len()).map(|i| Vtx { pos: sub(fr.p(pos[i]), c), nrm: fr.d(nrm[i]), uv: uv[i], tan: [1.0, 0.0, 0.0, 1.0] }).collect();
            compute_tangents(&mut vs, &idx);
            let triangles = if w == "wheel_fr" { &mut front_wheel } else { &mut rear_wheel };
            triangles.push((vs, idx));
            continue;
        }
        let bone = pr.bone.unwrap();
        let mirror = pr.steer && !o.lhd; // RHD: steering wheel moved to the right (x -> -x native); LHD keeps it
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
        pvs.push(PV { cls: pr.cls, ds: pr.double_sided, bone, verts: vs, tris, tk: 0 });
        kept.push(pi_);
    }
    if front_wheel.is_empty() {
        return Err("no wheel_fr_pristine geometry in the glb".into());
    }
    // one texture key per (colour image, albedo term); normal image of the first material using it
    let mut texkeys: Vec<(String, Option<(String, [f32; 2])>, Option<String>)> = Vec::new();
    let mut attached_texture_keys = std::collections::BTreeSet::new();
    for k in 0..pvs.len() {
        let pr = &prims[kept[k]];
        if pvs[k].cls == Cls::Glass {
            continue;
        }
        let img = pr.img.clone().unwrap_or_else(|| "_white".into());
        let term = if o.plain_paint { None } else { pr.term.clone() };
        let sb = sab_of(pr.src);
        let nimg = sb.g.nodes[pr.node].mesh.and_then(|m| sb.g.meshes[m][pr.prim].material).and_then(|m| sb.g.materials[m].normal_image).map(|i| sb.g.images[i].0.clone());
        let tk = match texkeys.iter().position(|t| t.0 == img && t.1.as_ref().map(|x| (&x.0, x.1)) == term.as_ref().map(|x| (&x.0, x.1))) {
            Some(i) => i,
            None => {
                texkeys.push((img, term, nimg));
                texkeys.len() - 1
            }
        };
        if texkeys[tk].2.is_none() {
            let sb = sab_of(pr.src);
            texkeys[tk].2 = sb.g.nodes[pr.node].mesh.and_then(|m| sb.g.meshes[m][pr.prim].material).and_then(|m| sb.g.materials[m].normal_image).map(|i| sb.g.images[i].0.clone());
        }
        pvs[k].tk = tk as u16;
        if pr.src > 0 {
            attached_texture_keys.insert(tk);
        }
    }
    rep.push(format!("texture keys: {}", texkeys.iter().enumerate().map(|(i, t)| format!("{i}={}{}", t.0, t.1.as_ref().map(|x| format!("*{}({},{})", x.0, x.1[0], x.1[1])).unwrap_or_default())).collect::<Vec<_>>().join(" ")));
    // ---- one texture atlas (in-game crash 2026-11-30, GOG 0x1EBA8): the skinned bullet-decal
    // query (0x1BF20, 'ClipResult') has 8 slots but takes its count from the vehicle model, one
    // per mesh -> a body model needs <= 8 meshes (stock maximum 8, `sdpack vehweapon-meshstats`;
    // the Sturmwagen had 19 = one per material x image x vertex group). All colour images are
    // packed into one atlas (shelf packing, uv per triangle shifted into its tile, then into its
    // cell), every non-glass part uses one double-sided misc material, vertex groups are filled
    // in order up to 5730 vertices -> meshes = vertex groups (+ glass).
    let fit_pow2 = |r: Rgba| -> Rgba {
        let p2 = |x: usize| x.next_power_of_two().min(2048).max(16);
        let (w, h) = (p2(r.w), p2(r.h));
        if (w, h) == (r.w, r.h) { r } else { r.resized(w, h) }
    };
    let mut cells_img: Vec<(Rgba, Rgba)> = Vec::new();
    for (img, term, nimg) in texkeys.iter() {
        let mut d = if img == "_white" { Rgba::new(16, 16, [200, 200, 200, 255]) } else { load_img(img)? };
        if let Some((tn, sc)) = term {
            // bake the Saboteur albedo multiply (albedo.rgb *= T(uv * scale).rgb) into this variant
            let tp = glb_path.parent().unwrap_or(Path::new(".")).join("native_maps").join(format!("{tn}.png"));
            let (tw, th, tpx) = glb::load_png(&tp)?;
            let t = Rgba { w: tw as usize, h: th as usize, px: tpx };
            for y in 0..d.h {
                for x in 0..d.w {
                    let (u, v) = ((x as f32 + 0.5) / d.w as f32 * sc[0], (y as f32 + 0.5) / d.h as f32 * sc[1]);
                    let tc = t.get(((u.rem_euclid(1.0)) * t.w as f32) as usize, ((v.rem_euclid(1.0)) * t.h as f32) as usize);
                    let c = d.get(x, y);
                    d.set(x, y, [(c[0] as u32 * tc[0] as u32 / 255) as u8, (c[1] as u32 * tc[1] as u32 / 255) as u8, (c[2] as u32 * tc[2] as u32 / 255) as u8, c[3]]);
                }
            }
        }
        for a in d.px.iter_mut().skip(3).step_by(4) {
            *a = 255; // opaque (hk_vehicle: alpha = paint tint selector; cut-outs were dropped above)
        }
        let d = fit_pow2(d);
        let n = match nimg {
            Some(nm) => load_img(nm)?.resized(d.w, d.h),
            None => Rgba::new(d.w, d.h, [128, 128, 255, 255]),
        };
        cells_img.push((d, n));
    }
    // shelf packing, tallest first, into an atlas 2048 wide (halving every cell until it fits 2048 x 4096)
    let mut div = 1usize;
    let (atlas_w, atlas_h, cells) = loop {
        let mut order: Vec<usize> = (0..cells_img.len()).collect();
        order.sort_by_key(|&i| std::cmp::Reverse(cells_img[i].0.h));
        let (mut x, mut y, mut shelf) = (0usize, 0usize, 0usize);
        let mut cells = vec![(0usize, 0usize, 0usize, 0usize); cells_img.len()];
        for &i in &order {
            let (w, h) = ((cells_img[i].0.w / div).max(16), (cells_img[i].0.h / div).max(16));
            if x + w > 2048 {
                x = 0;
                y += shelf;
                shelf = 0;
            }
            cells[i] = (x, y, w, h);
            x += w;
            shelf = shelf.max(h);
        }
        let hgt = (y + shelf).next_power_of_two().max(16);
        if hgt <= 4096 {
            break (2048usize, hgt, cells);
        }
        div *= 2;
    };
    let mut atlas = Rgba::new(atlas_w, atlas_h, [128, 128, 128, 255]);
    let mut nmap = Rgba::new(atlas_w, atlas_h, [128, 128, 255, 255]);
    for (i, (d, n)) in cells_img.iter().enumerate() {
        let (cx, cy, cw, ch) = cells[i];
        let (d2, n2) = if (d.w, d.h) == (cw, ch) { (d.clone(), n.clone()) } else { (d.resized(cw, ch), n.resized(cw, ch)) };
        for y in 0..ch {
            for x in 0..cw {
                atlas.set(cx + x, cy + y, d2.get(x, y));
                nmap.set(cx + x, cy + y, n2.get(x, y));
            }
        }
    }
    rep.push(format!("atlas {atlas_w}x{atlas_h} (cells / {div}): {}", cells.iter().enumerate().map(|(i, c)| format!("{i}@{},{} {}x{}", c.0, c.1, c.2, c.3)).collect::<Vec<_>>().join(" ")));
    let (mut clamped, mut split) = (0usize, 0usize);
    for pv in pvs.iter_mut() {
        if pv.cls == Cls::Glass {
            continue;
        }
        let (cx, cy, cw, ch) = cells[pv.tk as usize];
        // inset half a texel so bilinear filtering stays inside the cell
        let (u0, v0) = ((cx as f32 + 0.5) / atlas_w as f32, (cy as f32 + 0.5) / atlas_h as f32);
        let (us, vs) = ((cw as f32 - 1.0) / atlas_w as f32, (ch as f32 - 1.0) / atlas_h as f32);
        let mut map: HashMap<(u32, i32, i32), u32> = HashMap::new();
        let mut verts: Vec<Vtx> = Vec::new();
        let mut tris = Vec::with_capacity(pv.tris.len());
        let to_cell = |v: &Vtx, su: i32, sv: i32| -> Vtx {
            let mut v = *v;
            let (u, w) = ((v.uv[0] - su as f32).clamp(0.0, 1.0), (v.uv[1] - sv as f32).clamp(0.0, 1.0));
            v.uv = [u0 + u * us, v0 + w * vs];
            v
        };
        let lerp = |a: &Vtx, b: &Vtx, t: f32| -> Vtx {
            let l3 = |x: [f32; 3], y: [f32; 3]| [x[0] + (y[0] - x[0]) * t, x[1] + (y[1] - x[1]) * t, x[2] + (y[2] - x[2]) * t];
            let n = l3(a.nrm, b.nrm);
            let nl = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt().max(1e-6);
            let tg = l3([a.tan[0], a.tan[1], a.tan[2]], [b.tan[0], b.tan[1], b.tan[2]]);
            Vtx { pos: l3(a.pos, b.pos), nrm: [n[0] / nl, n[1] / nl, n[2] / nl], uv: [a.uv[0] + (b.uv[0] - a.uv[0]) * t, a.uv[1] + (b.uv[1] - a.uv[1]) * t], tan: [tg[0], tg[1], tg[2], a.tan[3]] }
        };
        // clip a polygon to k <= uv[axis] (keep_ge) or uv[axis] <= k
        let clip = |poly: &[Vtx], axis: usize, k: f32, keep_ge: bool| -> Vec<Vtx> {
            let inside = |v: &Vtx| if keep_ge { v.uv[axis] >= k - 1e-6 } else { v.uv[axis] <= k + 1e-6 };
            let mut out = Vec::new();
            for i in 0..poly.len() {
                let (a, b) = (&poly[i], &poly[(i + 1) % poly.len()]);
                let (ia, ib) = (inside(a), inside(b));
                if ia {
                    out.push(*a);
                }
                if ia != ib {
                    let t = (k - a.uv[axis]) / (b.uv[axis] - a.uv[axis]);
                    out.push(lerp(a, b, t));
                }
            }
            out
        };
        for t in pv.tris.chunks_exact(3) {
            let tv = [pv.verts[t[0] as usize], pv.verts[t[1] as usize], pv.verts[t[2] as usize]];
            let umin = tv.iter().map(|v| v.uv[0]).fold(f32::MAX, f32::min);
            let umax = tv.iter().map(|v| v.uv[0]).fold(f32::MIN, f32::max);
            let vmin = tv.iter().map(|v| v.uv[1]).fold(f32::MAX, f32::min);
            let vmax = tv.iter().map(|v| v.uv[1]).fold(f32::MIN, f32::max);
            let (su, sv) = (umin.floor() as i32, vmin.floor() as i32);
            let (eu, ev) = ((umax - 1e-5).floor() as i32, (vmax - 1e-5).floor() as i32);
            if eu <= su && ev <= sv {
                // within one tile: shared vertices
                for &i in t {
                    let n = *map.entry((i, su, sv)).or_insert_with(|| {
                        verts.push(to_cell(&pv.verts[i as usize], su, sv));
                        (verts.len() - 1) as u32
                    });
                    tris.push(n);
                }
                continue;
            }
            // spans tiles (tiling texture): split the triangle along the integer uv lines so every
            // piece maps into the atlas cell exactly (up to 16 x 16 tiles, else clamped)
            if (eu - su) > 16 || (ev - sv) > 16 {
                clamped += 3;
                for v in &tv {
                    verts.push(to_cell(v, su, sv));
                    tris.push((verts.len() - 1) as u32);
                }
                continue;
            }
            for iu in su..=eu {
                for iv in sv..=ev {
                    let mut poly = tv.to_vec();
                    poly = clip(&poly, 0, iu as f32, true);
                    poly = clip(&poly, 0, iu as f32 + 1.0, false);
                    poly = clip(&poly, 1, iv as f32, true);
                    poly = clip(&poly, 1, iv as f32 + 1.0, false);
                    if poly.len() < 3 {
                        continue;
                    }
                    let base = verts.len() as u32;
                    for v in &poly {
                        verts.push(to_cell(v, iu, iv));
                    }
                    for k in 1..poly.len() as u32 - 1 {
                        tris.extend([base, base + k, base + k + 1]);
                    }
                    split += 1;
                }
            }
        }
        pv.verts = verts;
        pv.tris = tris;
        pv.tk = 0;
        pv.ds = true;
    }
    rep.push(format!("atlas uv: tiling triangles split into {split} per-tile pieces, {clamped} vertices clamped (> 16 tiles)"));
    // unresolved front part (Citroen: node DE3BBC9A, front bumper / grille) -> M_BumpF by position
    let front_axle = fr.p(wfl)[0];
    {
        // regroup: M_Body primitives of a node whose geometry is entirely ahead of the front axle
        // and below 0.75 m belong on M_BumpF
        for k in 0..pvs.len() {
            let pr = &prims[kept[k]];
            let pv = &mut pvs[k];
            if pv.bone != "M_Body" || pr.steer || pr.src != 0 {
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
            let _ = &w;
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
    // collision / bounding box follow the body without the --attach parts (a long gun barrel or
    // a pintle MG would stretch the donor's collision boxes); the render AABB keeps everything
    let model_bounds = bounds;
    let mut cb = ([f32::MAX; 3], [f32::MIN; 3]);
    for (k, pv) in pvs.iter().enumerate() {
        if prims[kept[k]].src != 0 {
            continue;
        }
        for &i in &pv.tris {
            let p = pv.verts[i as usize].pos;
            for c in 0..3 {
                cb.0[c] = cb.0[c].min(p[c]);
                cb.1[c] = cb.1[c].max(p[c]);
            }
        }
    }
    {
        // thin parts (radio antenna) would stretch the collision height: top = 99.7 % quantile
        let mut zs: Vec<f32> = pvs.iter().enumerate().filter(|(k, _)| prims[kept[*k]].src == 0).flat_map(|(_, pv)| pv.tris.iter().map(|&i| pv.verts[i as usize].pos[2]).collect::<Vec<_>>()).collect();
        zs.sort_by(|a, b| a.partial_cmp(b).unwrap());
        if zs.len() > 100 {
            let q = zs[(zs.len() as f32 * 0.997) as usize];
            if q < cb.1[2] {
                rep.push(format!("collision top {:.3} -> {:.3} (99.7 % of the body vertices)", cb.1[2], q));
                cb.1[2] = q;
            }
        }
    }
    let bounds = cb;
    rep.push(format!("render AABB ({:.3} {:.3} {:.3}) .. ({:.3} {:.3} {:.3}); collision/bbox from the body without attached parts", model_bounds.0[0], model_bounds.0[1], model_bounds.0[2], model_bounds.1[0], model_bounds.1[1], model_bounds.1[2]));
    rep.push(format!(
        "body AABB (game frame): ({:.3} {:.3} {:.3}) .. ({:.3} {:.3} {:.3}); donor {dn} body AABB ({:.3} {:.3} {:.3}) .. ({:.3} {:.3} {:.3})",
        bounds.0[0], bounds.0[1], bounds.0[2], bounds.1[0], bounds.1[1], bounds.1[2], daabb.0[0], daabb.0[1], daabb.0[2], daabb.1[0], daabb.1[1], daabb.1[2]
    ));
    let half = |b: &([f32; 3], [f32; 3]), k: usize| b.0[k].abs().max(b.1[k].abs());
    let ax = (bounds.1[0] - bounds.0[0]) / (daabb.1[0] - daabb.0[0]);
    let aff = Affine { a: [ax, half(&bounds, 1) / half(&daabb, 1), bounds.1[2] / daabb.1[2]], b: [bounds.0[0] - ax * daabb.0[0], 0.0, 0.0] };
    rep.push(format!("donor->vehicle map (D_/E_ bones, collision, parkour): x' = {:.4} x + {:.4}, y' = {:.4} y, z' = {:.4} z", aff.a[0], aff.b[0], aff.a[1], aff.a[2]));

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
    // LHD [N Saboteur rig, VH_OP_Kubelwagen_mount: door_fl/fr pivots at z 0.469 = the REAR edge
    // of the front doors (0.47..1.31), rear doors pivoted at their FRONT edge, all on the B
    // pillar]: front doors rear-hinged, so with the role swap the stock right-door clips swing
    // the left front door outward about its real rear hinge (no mirrored object clips needed)
    for d in ["M_DoorL01", "M_DoorL02", "M_DoorR01", "M_DoorR02"] {
        match pb(d) {
            Some(b) => {
                let left_side = 0.5 * (b.0[1] + b.1[1]) > 0.0;
                let y = if left_side { b.1[1] } else { b.0[1] };
                let x = if o.lhd && !o.front_hinged && d.ends_with("01") { b.0[0] } else { b.1[0] };
                tg.insert(d, [x, y, b.0[2] + 0.1]);
            }
            None => {
                tg.insert(d, aff.p(dbone(d)?));
                rep.push(format!("{d}: no door geometry, donor pivot mapped"));
            }
        }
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
    let hp = |n: &str| -> Option<[f32; 3]> { s.node(n).map(|i| fr.p(mtrans(&s.g.world(i)))) };
    let ds = dbone("C_SeatSync01")?;
    let (steer, seat) = match (pb("M_Steer"), o.seat.as_deref().and_then(|n| hp(n))) {
        (Some(b), sn) => {
            let st = [0.5 * (b.0[0] + b.1[0]), 0.5 * (b.0[1] + b.1[1]), 0.5 * (b.0[2] + b.1[2])];
            let mut off_sd = sub(dbone("M_Steer")?, ds);
            if o.lhd {
                off_sd[1] = -off_sd[1]; // mirrored driver pose
            }
            let mut seat = sub(st, off_sd);
            if let Some(h) = sn {
                // the donor wheel-to-seat offset puts the driver too high behind an upright
                // steering column (Kuebelwagen): seat height from the Saboteur seat node instead
                rep.push(format!("seat height from --seat: {:.3} -> {:.3}", seat[2], h[2] + 0.1));
                seat[2] = h[2] + 0.1;
            }
            (st, seat)
        }
        (None, Some(mut st)) => {
            // For a cab without a separate steering mesh, keep the hardpoint on
            // the same side as its entry clips and foot anchor.
            st[1] = st[1].abs().max(0.3) * if o.lhd { 1.0 } else { -1.0 };
            let mut offset = sub(dbone("M_Steer")?, ds);
            if o.lhd {
                offset[1] = -offset[1];
            }
            rep.push(format!("seat from --seat: ({:.3} {:.3} {:.3}); M_Steer kept at the donor offset from the seat", st[0], st[1], st[2]));
            (add(st, offset), st)
        }
        (None, None) => return Err("no steering wheel geometry and no --seat".into()),
    };
    tg.insert("M_Steer", steer);
    let seat = add(seat, [0.0, 0.0, o.seat_height_offset]);
    tg.insert("C_SeatSync01", seat);
    tg.insert("C_SeatSync02", [seat[0], -seat[1], seat[2]]);
    let sab_rear = match (s.pos("hp_passengerseat2"), s.pos("hp_driverseat")) {
        (Ok(a), Ok(b)) => scale * (a[2] - b[2]),
        _ => dbone("C_SeatSync03")?[0] - ds[0],
    };
    let dr3 = dbone("C_SeatSync03")?;
    let dr4 = dbone("C_SeatSync04")?;
    tg.insert("C_SeatSync03", [seat[0] + sab_rear, dr3[1], seat[2] - (ds[2] - dr3[2])]);
    tg.insert("C_SeatSync04", [seat[0] + sab_rear, dr4[1], seat[2] - (ds[2] - dr4[2])]);
    let side_gap = |db: &str| -> Result<f32, String> { Ok(dbone(db)?[1].abs() - half(&daabb, 1)) };
    let hw = half(&bounds, 1);
    let fsign = if o.lhd { 1.0f32 } else { -1.0 };
    for (f, sref, sign) in [("C_FeetSync01", "C_SeatSync01", fsign), ("C_FeetSync02", "C_SeatSync02", -fsign), ("C_FeetSync03", "C_SeatSync03", -1.0), ("C_FeetSync04", "C_SeatSync04", 1.0)] {
        let dfe = dbone(f)?;
        let new_seat = tg[sref];
        let mut x = new_seat[0] + dfe[0] - dbone(sref)?[0];
        if o.door_entry_anchor {
            let door = match f {
                "C_FeetSync01" => Some("M_DoorR01"),
                "C_FeetSync02" => Some("M_DoorL01"),
                _ => None,
            };
            if let Some(b) = door.and_then(pb) {
                x = (b.0[0] + b.1[0]) * 0.5;
            }
        }
        tg.insert(f, [x, sign * (hw + side_gap(f)?), 0.0]);
    }
    for p in ["C_PedalL01", "C_PedalR01", "C_PedalL02", "C_PedalR02"] {
        let dp = dbone(p)?;
        let mut off = sub(dp, ds);
        if o.lhd {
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
        let b = pb("M_DoorR01").unwrap_or((sub(tg["M_DoorR01"], [ddb_len, 0.0, 0.0]), tg["M_DoorR01"]));
        let len = b.1[0] - b.0[0];
        let rel = sub(dh, dd);
        let x = if o.lhd && !o.front_hinged { -rel[0] } else { rel[0] };
        let y = if o.lhd { -rel[1] } else { rel[1] };
        tg.insert("C_DoorR01_Handle", add(tg["M_DoorR01"], [x * len / ddb_len.max(0.1), y, rel[2]]));
    }
    // LHD: driver / front-passenger stand points swap sides and take each other's facing; hand
    // anchors reflected across the wheel's local XZ plane (y -> -y, (x,y,z,w) -> (-x,y,-z,w))
    let mut rot_over: BTreeMap<&'static str, [f32; 4]> = BTreeMap::new();
    if o.lhd {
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
    for (bone, node) in &o.pivots {
        let p = hp(node).ok_or(format!("--pivot {bone}: glb has no node {node}"))?;
        rep.push(format!("pivot {bone} = {node} ({:.3} {:.3} {:.3})", p[0], p[1], p[2]));
        tg.insert(leak(bone), p);
    }
    let fit = fit_rig(rig_chunk, name, &tg, &lo, &rot_over, &aff)?;
    rep.extend(fit.report.iter().cloned());
    {
        // anchors for loader/src/vehweapon.cc ([vehweapon.*] in mod.ini)
        let nb = drig.skeleton.bones.len();
        for b in &o.report {
            let i = drig.skeleton.bones.iter().position(|x| x.eq_ignore_ascii_case(b)).ok_or(format!("--report-bones: rig has no {b}"))?;
            let p = tg.get(b.as_str()).copied().unwrap_or_else(|| aff.p(dbone(b).unwrap_or([0.0; 3])));
            let q = drig.skeleton.ref_pose[i].1;
            rep.push(format!("vehweapon bone {b}: index {i} of {nb}, parent {}, model-space pivot {:.4},{:.4},{:.4}, rest rotation {:.6},{:.6},{:.6},{:.6}", drig.skeleton.parents[i], p[0], p[1], p[2], q[0], q[1], q[2], q[3]));
        }
    }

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
    let mut tris_by_mat: BTreeMap<(u8, Cls, bool, u16), Vec<u32>> = BTreeMap::new();
    // open group per class (0 body, 1 parts); a full group continues in a new id from 3 up
    const G_CAP: usize = 5730;
    let mut open: [u8; 2] = [0, 1];
    let mut next_g: u8 = 3;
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
        let gkey: u8 = if pv.cls == Cls::Glass {
            G_GLASS
        } else {
            let c = 0usize; // one sequence of groups for body and parts (mesh count = group count)
            if groups.get(&open[c]).map_or(0, |g| g.len()) + pv.verts.len() > G_CAP && groups.get(&open[c]).map_or(0, |g| g.len()) > 0 {
                open[c] = next_g;
                next_g += 1;
            }
            open[c]
        };
        let key = if pv.cls == Cls::Glass { (gkey, Cls::Glass, false, 0) } else { (gkey, pv.cls, pv.ds, pv.tk) };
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
    let gids: Vec<u8> = groups.keys().copied().collect();
    let (nveh, ngl) = (gids.iter().filter(|&&g| g != G_GLASS).map(|&g| gl(g)).sum::<usize>(), gl(G_GLASS));
    for &g in &gids {
        if gl(g) > 5730 {
            return Err(format!("vertex group {g}: {} vertices, more than the largest stock car group (5730)", gl(g)));
        }
    }
    rep.push(format!("vertex groups: {}", gids.iter().map(|&g| format!("{g}:{}", gl(g))).collect::<Vec<_>>().join(" ")));

    // ---- materials
    let tex = |s: &str| hash32(&format!("{name}_{s}"));
    let mname = |i: usize, what: &str| format!("{name}|{i}|{what}.{lname}");
    let d_paint = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.contains("|0|V_PAINT01"))).ok_or("donor paint material")?;
    let d_misc = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.starts_with(&format!("{dn}|6|")))).ok_or("donor misc material (|6|)")?;
    let d_glass = dcs.iter().find(|c| c.uid == CHUNK_MATERIAL && c.resource_name().is_some_and(|n| n.contains("|8|V_GLASS01"))).ok_or("donor glass material")?;
    let mut mats: Vec<(String, Vec<u8>)> = Vec::new();
    let _ = d_paint;
    let mat_keys: std::collections::BTreeSet<(Cls, bool, u16)> = tris_by_mat.keys().map(|k| (k.1, k.2, k.3)).collect();
    let mut mat_uid: BTreeMap<(Cls, bool, u16), u32> = BTreeMap::new();
    for (i, key) in mat_keys.iter().enumerate() {
        let (cls, ds, tk) = *key;
        let raster = if ds { Some(RASTER_DOUBLE_SIDED) } else { None };
        let (nm, p) = match cls {
            Cls::Glass => (mname(i, "GLASS01"), material_from(d_glass, "", &[], None)?),
            _ => (
                mname(i, &format!("{}{tk}", if ds { "MISC_DS" } else { "MISC" })),
                {
                    let mut params = vec![("texDiffuse", tex(&format!("D{tk}"))), ("texBump", tex(&format!("N{tk}"))), ("texSpecular", tex("S"))];
                    if o.matte_body {
                        params.push(("texSphericalMap", hash32("DEFAULTBLACK")));
                    }
                    material_from(d_misc, "", &params, raster)?
                },
            ),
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
            material: mat_uid[&(key.1, key.2, key.3)],
            vdecl: if glass { VDECL_GLASS } else { VDECL_VEH },
            ib: hash32(&ib_name),
            vb: [hash32(&vbn(decl, 0, key.0)), hash32(&vbn(decl, 1, key.0)), hash32(&vbn(decl, 2, key.0))],
            index_start: start as u32,
            prims: (tris.len() / 3) as u32,
        });
    }
    if recs.len() > 8 {
        // skinned bullet-decal query 0x1BF20 has 8 slots, indexed per mesh (crash GOG 0x1EBA8)
        return Err(format!("body model has {} meshes; the engine allows 8 per vehicle body", recs.len()));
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
    for &gkey in &gids {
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
    body.extend(chunk_bytes(CHUNK_MODEL, model_payload(&model, model_bounds, hash32(&pal_name), &recs)));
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
        for (k, gkey) in gids.iter().enumerate() {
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
    // LHD: the front-door collision bodies (door physics hinge, looked up as <model>_Door<X>01_P)
    // follow the swapped door ROLES: the donor's left door body is named DoorR01 and vice versa
    let lhd_name = |s: &str| -> String {
        if !o.lhd {
            s.to_string()
        } else if s.starts_with("DoorR01") {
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
    let su = o.mopp_scale.unwrap_or(0.5 * (aff.a[0] + aff.a[2]));
    let mut boxes: Vec<([f32; 3], [f32; 3])> = Vec::new();
    if let Some(up) = &o.box_upper {
        let ub = part_bounds.get(up.as_str()).copied().ok_or(format!("--box-collision: no geometry on {up}"))?;
        let bb = part_bounds.get("M_Body").copied().ok_or("--box-collision: no body geometry")?;
        // lower box: the body from 0.25 m (clearance) to the upper part's base; x/y = collision bounds
        let lower = ([bounds.0[0] + 0.05, -half(&bounds, 1) + 0.05, bb.0[2].max(0.25)], [bounds.1[0] - 0.05, half(&bounds, 1) - 0.05, ub.0[2] + 0.1]);
        let upper = ([ub.0[0], ub.0[1], ub.0[2]], [ub.1[0], ub.1[1], ub.1[2].min(bounds.1[2])]);
        rep.push(format!("box collision: lower ({:.2} {:.2} {:.2})..({:.2} {:.2} {:.2}), upper ({:.2} {:.2} {:.2})..({:.2} {:.2} {:.2})", lower.0[0], lower.0[1], lower.0[2], lower.1[0], lower.1[1], lower.1[2], upper.0[0], upper.0[1], upper.0[2], upper.1[0], upper.1[1], upper.1[2]));
        boxes = vec![lower, upper];
    }
    let uni = Affine { a: [su; 3], b: [0.5 * (bounds.0[0] + bounds.1[0]) - su * 0.5 * (daabb.0[0] + daabb.1[0]), 0.0, 0.0] };
    let notes = map_bundle(&mut bp, &aff, &uni, &|u| ren.get(&u).map(|x| x.0), &boxes)?;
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
    let dwm = wcs.iter().find(|c| c.uid == CHUNK_MATERIAL).ok_or("donor wheel material")?;
    let mut build_wheel = |suffix: &str, tex_group: &str, triangles: &[(Vec<Vtx>, Vec<u32>)]| -> Result<Vec<u8>, String> {
        if triangles.is_empty() { return Err(format!("{name} has no {suffix} geometry")); }
    let mut wv: Vec<Vtx> = Vec::new();
        let mut wi: Vec<u32> = Vec::new();
        for (vs, ix) in triangles {
            let b = wv.len() as u32;
            wv.extend(vs.iter().copied());
            wi.extend(ix.iter().map(|&i| i + b));
        }
        // tyre radius from the vertical extent (the hub cap / tread blocks make the radial max noisy)
        let radius = 0.5 * (wv.iter().map(|v| v.pos[2]).fold(f32::MIN, f32::max) - wv.iter().map(|v| v.pos[2]).fold(f32::MAX, f32::min));
        let radius = if let Some(target) = o.wheel_radius {
            let scale = target / radius;
            for v in &mut wv {
                v.pos[0] *= scale;
                v.pos[2] *= scale;
                v.nrm = norm([v.nrm[0] / scale, v.nrm[1], v.nrm[2] / scale]);
            }
            compute_tangents(&mut wv, &wi);
            target
        } else { radius };
        let wmodel = format!("{name}{suffix}_A");
        let wmat_name = format!("{name}|0|{suffix}.{lname}");
        let mut wmat = material_from(dwm, "", &[("texDiffuse", tex(&format!("{tex_group}_D"))), ("texSpecular", tex(&format!("{tex_group}_S"))), ("texBump", tex(&format!("{tex_group}_N")))], Some(RASTER_DOUBLE_SIDED))?;
        res_header(&mut wmat, hash32_upper(&wmat_name), TYPE_MATERIAL, &wmat_name);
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
        Ok(wheel)
    };
    let wheel = build_wheel("WHEEL", "W", &front_wheel)?;
    let rear = o.rear_wheel.then(|| build_wheel("WHEELREAR", "WR", &rear_wheel)).transpose()?;

    // ---- textures
    // BC1 encodes alpha below 128 as transparent black. Preserve the original
    // nonreflective vehicle finish while adding a low specular value for gun tiles.
    let body_spec = [40, 60, 40, 20];
    let mut spec = Rgba::new(16, 16, body_spec);
    if !attached_texture_keys.is_empty() {
        // Keep the original vehicle specular response outside the mounted weapon tiles.
        let scale = 4;
        spec = Rgba::new(atlas_w / scale, atlas_h / scale, body_spec);
        for key in attached_texture_keys {
            let (x, y, w, h) = cells[key];
            for row in y / scale..(y + h) / scale {
                for col in x / scale..(x + w) / scale {
                    spec.set(col, row, [8, 12, 8, 255]);
                }
            }
        }
    }
    let mut texs = Vec::new();
    texs.push(TexIn { name: format!("{name}_D0"), format: 1, mips: bc::colour_mips(&atlas), alpha_state: ALPHA_NONE });
    texs.push(TexIn { name: format!("{name}_N0"), format: 9, mips: bc::normal_mips(&nmap), alpha_state: ALPHA_NONE });
    texs.push(TexIn { name: format!("{name}_S"), format: 1, mips: bc::colour_mips(&spec), alpha_state: ALPHA_NONE });
    let (w, h) = (atlas.w, atlas.h);
    let ts_path = format!("{path}_ts001");
    let (tperm, ttemp) = weapon::build_texture_set(&texs, &format!("{ts_path}.temp.bin"));
    // the wheel gets its own texture set (like stock WheelStyleNN_ts_001): a TrueCrowd texture-set
    // file shared by two entries is suspected of keeping ORM IsLoaded false [I]
    let wts_path = format!("{path}Wheel_ts_001");
    // the wheel model keeps its own uvs: its texture is the wheel's own Saboteur image, not the atlas
    let (watlas, wnmap) = match prims.iter().find(|p| p.wheel.is_some()).and_then(|p| p.img.clone()) {
        Some(im) => {
            let d = load_img(&im)?;
            let mut d = fit_pow2(d);
            for a in d.px.iter_mut().skip(3).step_by(4) {
                *a = 255;
            }
            let n = texkeys.iter().find(|t| t.0 == im).and_then(|t| t.2.clone()).map(|n| load_img(&n)).transpose()?.unwrap_or_else(|| Rgba::new(16, 16, [128, 128, 255, 255]));
            (d, n)
        }
        None => (atlas.clone(), nmap.clone()),
    };
    // Wheels have independent UVs. Mount specular tiles only line up on the body atlas.
    let wheel_spec = Rgba::new(16, 16, [0, 0, 0, 255]);
    let wheel_texture_set = |group: &str, path: &str| {
        let textures = [
            TexIn { name: format!("{name}_{group}_D"), format: 1, mips: bc::colour_mips(&watlas.resized(512, 512)), alpha_state: ALPHA_NONE },
            TexIn { name: format!("{name}_{group}_N"), format: 9, mips: bc::normal_mips(&wnmap.resized(512, 512)), alpha_state: ALPHA_NONE },
            TexIn { name: format!("{name}_{group}_S"), format: 1, mips: bc::colour_mips(if o.matte_body { &wheel_spec } else { &spec }), alpha_state: ALPHA_NONE },
        ];
        weapon::build_texture_set(&textures, &format!("{path}.temp.bin"))
    };
    let (wperm, wtemp) = wheel_texture_set("W", &wts_path);
    rep.push(format!("texture set {ts_path}: {} textures (atlas {}x{}), texture-data uid {:08X}", texs.len(), w, h, weapon::texture_data_uid(&format!("{ts_path}.temp.bin"))));

    // ---- report: anchors for the PropertySet / loader
    let bbmin = [bounds.0[0], -hw, 0.0];
    let bbmax = [bounds.1[0], hw, bounds.1[2]];
    rep.push(format!("PropertySet: boundingBoxMin ({:.2} {:.2} {:.2}) boundingBoxMAx ({:.2} {:.2} {:.2})", bbmin[0], bbmin[1], bbmin[2], bbmax[0], bbmax[1], bbmax[2]));
    for d in ["M_DoorL01", "M_DoorL02", "M_DoorR01", "M_DoorR02"] {
        if let Some(b) = pb(d) {
            rep.push(format!("  door {d}: length {:.2} m, height {:.2} m (door_phantom_info extentX/door_height)", b.1[0] - b.0[0], b.1[2] - b.0[2]));
        }
    }
    let mut files = vec![
        (format!("{path}.perm.bin"), body),
        (format!("{path}.temp.bin"), Vec::new()),
        (format!("{path}Wheel.perm.bin"), wheel),
        (format!("{path}Wheel.temp.bin"), Vec::new()),
        (format!("{ts_path}.perm.bin"), tperm),
        (format!("{ts_path}.temp.bin"), ttemp),
        (format!("{wts_path}.perm.bin"), wperm),
        (format!("{wts_path}.temp.bin"), wtemp),
    ];
    if let Some(rear) = rear {
        files.push((format!("{path}WheelRear.perm.bin"), rear));
        files.push((format!("{path}WheelRear.temp.bin"), Vec::new()));
        let rear_path = format!("{path}WheelRear_ts_001");
        let (perm, temp) = wheel_texture_set("WR", &rear_path);
        files.push((format!("{rear_path}.perm.bin"), perm));
        files.push((format!("{rear_path}.temp.bin"), temp));
    }
    Ok(Out { files, ntex: 1 })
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
fn validate(files: &[(String, Vec<u8>)], donor: &Donor, name: &str, path: &str, ntex: usize, lhd: bool) -> Result<(), String> {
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
    let mut want: Vec<String> = (0..ntex).flat_map(|k| [format!("D{k}"), format!("N{k}")]).collect();
    want.push("S".into());
    for s in &want {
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
