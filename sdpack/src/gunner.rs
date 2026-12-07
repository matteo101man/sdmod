#![allow(dead_code)] // helpers copied from anim_retarget.rs
//! `sdpack gunner-pose`: a standing mounted-MG gunner for the armed Sturmwagen, from The Saboteur's
//! Kuebelwagen gunner clips (vehicle_kubel_gun_AIM_LMR_UP / MID / DWN, exported by
//! tools/sab_streamed_clip_export.py) retargeted onto SD's BasicMale skeleton, hands solved onto
//! the MG42 grips by two-bone IK for a range of MG elevations. Output: a small pose table the
//! loader (vehweapon.cc, gunner mode) writes onto the gunner's skeleton every frame, plus the
//! gunner seat-bone transform for mod.ini. Spec: specs/VEHICLE_WEAPONS.md section 6.
//!
//! The math / Saboteur-clip / bone-map helpers are copied from anim_retarget.rs (owned by the
//! animation work; unchanged there).
//!
//!   sdpack gunner-pose --clips <UP.json>,<MID.json>,<DWN.json> --vehicle-glb <kubelwagen_mount.glb>
//!       --scale 0.86 --dx -0.2804 --pivot x,y,z [--pitch-min -12 --pitch-max 40 --step 2]
//!       [--seat-ref Car_Passenger2_Idle] --out <gunner_pose.bin> [--report <log>]
//!
//! Pose file (little endian): "SDGP", u32 version 1, u32 nbones, u32 npitch, f32 pitch_min_deg,
//! f32 pitch_step_deg, u32 bone[nbones] (BasicMale indices), then npitch x nbones x
//! {f32 t[3], f32 q[4]} local transforms.

use crate::anim_res::{arg, basic_male, find_clip};
use sd_data::anim::{AnimRes, CHUNK_ANIMATION};
use sd_data::chunk;
use sd_data::rig::Rig;
use sd_data::spline::{Binding, SplineAnim};
use std::path::{Path, PathBuf};

// ---------------------------------------------------------------------------------------------
// math (quaternions x, y, z, w; rigid transforms)
// ---------------------------------------------------------------------------------------------
type V3 = [f32; 3];
type Q = [f32; 4];

fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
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
    let l = len(a).max(1e-12);
    scl(a, 1.0 / l)
}
fn qmul(a: Q, b: Q) -> Q {
    [
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
    ]
}
fn qconj(a: Q) -> Q {
    [-a[0], -a[1], -a[2], a[3]]
}
fn qnorm(a: Q) -> Q {
    let l = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]).sqrt().max(1e-12);
    a.map(|v| v / l)
}
fn qrot(q: Q, v: V3) -> V3 {
    let u = [q[0], q[1], q[2]];
    let t = scl(cross(u, v), 2.0);
    add(add(v, scl(t, q[3])), cross(u, t))
}
/// Minimal rotation taking direction a onto b.
fn qfrom_to(a: V3, b: V3) -> Q {
    let (a, b) = (norm(a), norm(b));
    let d = dot(a, b);
    if d < -0.999_999 {
        let mut ax = cross([1.0, 0.0, 0.0], a);
        if len(ax) < 1e-6 {
            ax = cross([0.0, 1.0, 0.0], a);
        }
        let ax = norm(ax);
        return [ax[0], ax[1], ax[2], 0.0];
    }
    let c = cross(a, b);
    qnorm([c[0], c[1], c[2], 1.0 + d])
}
fn qangle(a: Q, b: Q) -> f32 {
    let d = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]).abs().min(1.0);
    2.0 * d.acos()
}
/// Rotation from an orthonormal basis given as columns (x, y, z axes).
fn qfrom_basis(x: V3, y: V3, z: V3) -> Q {
    let (m00, m01, m02) = (x[0], y[0], z[0]);
    let (m10, m11, m12) = (x[1], y[1], z[1]);
    let (m20, m21, m22) = (x[2], y[2], z[2]);
    let tr = m00 + m11 + m22;
    let q = if tr > 0.0 {
        let s = (tr + 1.0).sqrt() * 2.0;
        [(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s]
    } else if m00 > m11 && m00 > m22 {
        let s = (1.0 + m00 - m11 - m22).sqrt() * 2.0;
        [0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s]
    } else if m11 > m22 {
        let s = (1.0 + m11 - m00 - m22).sqrt() * 2.0;
        [(m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s]
    } else {
        let s = (1.0 + m22 - m00 - m11).sqrt() * 2.0;
        [(m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s]
    };
    qnorm(q)
}

#[derive(Clone, Copy, Debug)]
struct Xf {
    t: V3,
    r: Q,
}
impl Xf {
    const ID: Xf = Xf { t: [0.0; 3], r: [0.0, 0.0, 0.0, 1.0] };
    fn mul(&self, b: &Xf) -> Xf {
        Xf { t: add(self.t, qrot(self.r, b.t)), r: qnorm(qmul(self.r, b.r)) }
    }
    fn inv(&self) -> Xf {
        let r = qconj(self.r);
        Xf { t: scl(qrot(r, self.t), -1.0), r }
    }
}

/// A skeleton with local transforms (scale ignored: every rig involved has unit scale).
struct Skel {
    names: Vec<String>,
    parents: Vec<i32>,
    rest: Vec<Xf>,
}
impl Skel {
    fn idx(&self, n: &str) -> Option<usize> {
        self.names.iter().position(|x| x == n)
    }
    fn fk(&self, local: &[Xf]) -> Vec<Xf> {
        let mut out: Vec<Xf> = Vec::with_capacity(local.len());
        for i in 0..local.len() {
            let p = self.parents[i];
            let m = if p >= 0 && (p as usize) < i { out[p as usize].mul(&local[i]) } else { local[i] };
            out.push(m);
        }
        out
    }
    fn from_rig(r: &Rig) -> Skel {
        Skel {
            names: r.skeleton.bones.clone(),
            parents: r.skeleton.parents.iter().map(|&p| p as i32).collect(),
            rest: r.skeleton.ref_pose.iter().map(|(t, q, _)| Xf { t: *t, r: qnorm(*q) }).collect(),
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Saboteur source clip (JSON)
// ---------------------------------------------------------------------------------------------
struct SabClip {
    skel: Skel,
    duration: f32,
    frame_duration: f32,
    frames: usize,
    /// per node: per frame local transform (rest where the clip has no track)
    local: Vec<Vec<Xf>>,
    tracked: Vec<bool>,
    events: Vec<(u32, u64)>,
}

fn v3(v: &serde_json::Value) -> V3 {
    [v[0].as_f64().unwrap_or(0.0) as f32, v[1].as_f64().unwrap_or(0.0) as f32, v[2].as_f64().unwrap_or(0.0) as f32]
}
fn q4(v: &serde_json::Value) -> Q {
    qnorm([v[0].as_f64().unwrap_or(0.0) as f32, v[1].as_f64().unwrap_or(0.0) as f32, v[2].as_f64().unwrap_or(0.0) as f32, v[3].as_f64().unwrap_or(1.0) as f32])
}

fn load_sab(path: &Path) -> Result<SabClip, String> {
    let s = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let j: serde_json::Value = serde_json::from_str(&s).map_err(|e| e.to_string())?;
    let sk = j["skeleton"].as_array().ok_or("no skeleton")?;
    let skel = Skel {
        names: sk.iter().map(|b| b["name"].as_str().unwrap_or("").to_string()).collect(),
        parents: sk.iter().map(|b| b["parent"].as_i64().unwrap_or(-1) as i32).collect(),
        rest: sk.iter().map(|b| Xf { t: v3(&b["t"]), r: q4(&b["r"]) }).collect(),
    };
    for (i, &p) in skel.parents.iter().enumerate() {
        if p >= i as i32 {
            return Err(format!("skeleton not parent-first at node {i}"));
        }
    }
    let frames = j["frames"].as_u64().ok_or("frames")? as usize;
    let mut local: Vec<Vec<Xf>> = skel.rest.iter().map(|r| vec![*r; frames]).collect();
    let mut tracked = vec![false; skel.names.len()];
    for (name, tr) in j["tracks"].as_object().ok_or("tracks")? {
        let Some(i) = skel.idx(name) else { return Err(format!("track {name}: no such node in the skeleton")) };
        tracked[i] = true;
        let rs = tr["r"].as_array().ok_or("r")?;
        for f in 0..frames {
            local[i][f].r = q4(&rs[f]);
            if let Some(ts) = tr["t"].as_array() {
                local[i][f].t = v3(&ts[f]);
            }
        }
    }
    let events = j["events"].as_array().map(|a| a.iter().map(|e| (e[0].as_u64().unwrap_or(0) as u32, e[1].as_u64().unwrap_or(0))).collect()).unwrap_or_default();
    Ok(SabClip {
        skel,
        duration: j["duration"].as_f64().ok_or("duration")? as f32,
        frame_duration: j["frame_duration"].as_f64().ok_or("frame_duration")? as f32,
        frames,
        local,
        tracked,
        events,
    })
}

impl SabClip {
    fn pose(&self, f: usize) -> Vec<Xf> {
        let l: Vec<Xf> = self.local.iter().map(|v| v[f]).collect();
        self.skel.fk(&l)
    }
    /// Pose at fractional frame (lerp positions, nlerp rotations of the locals).
    fn pose_at(&self, x: f32) -> Vec<Xf> {
        let x = x.clamp(0.0, (self.frames - 1) as f32);
        let a = x.floor() as usize;
        let b = (a + 1).min(self.frames - 1);
        let k = x - a as f32;
        let l: Vec<Xf> = self
            .local
            .iter()
            .map(|v| {
                let (p, q) = (v[a], v[b]);
                let mut qb = q.r;
                if p.r.iter().zip(qb.iter()).map(|(x, y)| x * y).sum::<f32>() < 0.0 {
                    qb = qb.map(|v| -v);
                }
                Xf { t: add(scl(p.t, 1.0 - k), scl(q.t, k)), r: qnorm([0, 1, 2, 3].map(|i| p.r[i] * (1.0 - k) + qb[i] * k)) }
            })
            .collect();
        self.skel.fk(&l)
    }
}

// ---------------------------------------------------------------------------------------------
// bone map (SD BasicMale <- Saboteur biped). Unlisted SD bones keep their rest local rotation.
// ---------------------------------------------------------------------------------------------
const MAP: &[(&str, &str)] = &[
    ("Bip01", "bone_root"),
    ("Bip01 Spine", "bone_spine1"),
    ("Bip01 Spine1", "bone_bone1"),
    ("Bip01 Spine2", "bone_chest"),
    ("Bip01 Neck", "bone_neck"),
    ("Bip01 Head", "bone_head"),
    ("Bip01 L Thigh", "bone_lthigh"),
    ("Bip01 L Calf", "bone_lshin"),
    ("Bip01 L Foot", "bone_lfootbone1"),
    ("Bip01 L Toe0", "bone_lfootbone2"),
    ("Bip01 R Thigh", "bone_rthigh"),
    ("Bip01 R Calf", "bone_rshin"),
    ("Bip01 R Foot", "bone_rfootbone1"),
    ("Bip01 R Toe0", "bone_rfootbone2"),
    ("Bip01 L Clavicle", "bone_lshoulder"),
    ("Bip01 L UpperArm", "bone_lbicep"),
    ("Bip01 L Forearm", "bone_lforearm"),
    ("Bip01 L Hand", "bone_lhand"),
    ("Bip01 R Clavicle", "bone_rshoulder"),
    ("Bip01 R UpperArm", "bone_rbicep"),
    ("Bip01 R Forearm", "bone_rforearm"),
    ("Bip01 R Hand", "bone_rhand"),
    ("Bip01 L Finger0", "bone_lthumb1"),
    ("Bip01 L Finger01", "bone_lthumb2"),
    ("Bip01 L Finger02", "bone_lthumb3"),
    ("Bip01 L Finger1", "bone_lindex1"),
    ("Bip01 L Finger11", "bone_lindex2"),
    ("Bip01 L Finger12", "bone_lindex3"),
    ("Bip01 L Finger2", "bone_lmiddle1"),
    ("Bip01 L Finger21", "bone_lmiddle2"),
    ("Bip01 L Finger22", "bone_lmiddle3"),
    ("Bip01 L Finger3", "bone_lring1"),
    ("Bip01 L Finger31", "bone_lring2"),
    ("Bip01 L Finger32", "bone_lring3"),
    ("Bip01 L Finger4", "bone_lpinky1"),
    ("Bip01 L Finger41", "bone_lpinky2"),
    ("Bip01 L Finger42", "bone_lpinky3"),
    ("Bip01 R Finger0", "bone_rthumb1"),
    ("Bip01 R Finger01", "bone_rthumb2"),
    ("Bip01 R Finger02", "bone_rthumb3"),
    ("Bip01 R Finger1", "bone_rindex1"),
    ("Bip01 R Finger11", "bone_rindex2"),
    ("Bip01 R Finger12", "bone_rindex3"),
    ("Bip01 R Finger2", "bone_rmiddle1"),
    ("Bip01 R Finger21", "bone_rmiddle2"),
    ("Bip01 R Finger22", "bone_rmiddle3"),
    ("Bip01 R Finger3", "bone_rring1"),
    ("Bip01 R Finger31", "bone_rring2"),
    ("Bip01 R Finger32", "bone_rring3"),
    ("Bip01 R Finger4", "bone_rpinky1"),
    ("Bip01 R Finger41", "bone_rpinky2"),
    ("Bip01 R Finger42", "bone_rpinky3"),
];

const HELPERS: [&str; 4] = ["Direction", "Sync01", "Balance", "CameraSync01"];

// ---------------------------------------------------------------------------------------------
// two-bone IK
// ---------------------------------------------------------------------------------------------
/// Shoulder a, elbow b, wrist c -> (new elbow, new wrist, shortfall): lengths kept, wrist on
/// `target` (clamped to reach), elbow on the side of the old one.
fn two_bone(a: V3, b: V3, c: V3, target: V3) -> (V3, V3, f32) {
    let l1 = len(sub(b, a));
    let l2 = len(sub(c, b));
    let d = sub(target, a);
    let dl = len(d).max(1e-6);
    let reach = (l1 + l2) * 0.9995;
    let short = (dl - reach).max(0.0);
    let dl2 = dl.clamp((l1 - l2).abs() + 1e-4, reach);
    let dir = norm(d);
    let x = (l1 * l1 - l2 * l2 + dl2 * dl2) / (2.0 * dl2);
    let h = (l1 * l1 - x * x).max(0.0).sqrt();
    let pole = sub(sub(b, a), scl(dir, dot(sub(b, a), dir)));
    let pole = if len(pole) < 1e-5 { norm(cross(dir, [0.0, 0.0, 1.0])) } else { norm(pole) };
    let elbow = add(a, add(scl(dir, x), scl(pole, h)));
    let wrist = add(a, scl(dir, dl2));
    (elbow, wrist, short)
}

// ---------------------------------------------------------------------------------------------
// gunner pose
// ---------------------------------------------------------------------------------------------

fn parse_v3(s: &str) -> Result<V3, String> {
    let v: Vec<f32> = s.split(',').map(|x| x.trim().parse::<f32>().map_err(|e| e.to_string())).collect::<Result<_, _>>()?;
    if v.len() != 3 {
        return Err(format!("need x,y,z: {s}"));
    }
    Ok([v[0], v[1], v[2]])
}

struct Stock {
    anim: SplineAnim,
    bind: Binding,
    present: Vec<[bool; 3]>,
}
fn stock_clip(game: &Path, name: &str) -> Result<Stock, String> {
    let f = find_clip(game, "Animation", name, None)?;
    let cs = chunk::walk(&f.data).map_err(|e| format!("{e:?}"))?;
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).ok_or("clip chunk")?;
    let ar = AnimRes::parse(c)?.ok_or("not an animation")?;
    let anim = SplineAnim::read(&ar.pf, ar.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("spline")?)?;
    let bind = Binding::read(&ar.pf, ar.pf.find_objects("hkaAnimationBinding").next().ok_or("binding")?);
    let present = anim.pos_present();
    Ok(Stock { anim, bind, present })
}
fn sample_on(sk: &Skel, a: &SplineAnim, track_to_bone: &[i16], present: &[[bool; 3]], t: f32) -> Vec<Xf> {
    let mut l = sk.rest.clone();
    for (ti, (p, q, _)) in a.sample(t).iter().enumerate() {
        let bi = track_to_bone.get(ti).copied().unwrap_or(ti as i16);
        if bi < 0 || bi as usize >= l.len() {
            continue;
        }
        let bi = bi as usize;
        let mut tt = sk.rest[bi].t;
        for k in 0..3 {
            if present.get(ti).is_some_and(|m| m[k]) {
                tt[k] = p[k];
            }
        }
        l[bi] = Xf { t: tt, r: *q };
    }
    l
}

/// world (glb native frame) transform of a node found by name or saboteurBoneHash
fn glb_node(path: &Path, key: &str) -> Result<Xf, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let jl = u32::from_le_bytes(d[12..16].try_into().unwrap()) as usize;
    let j: serde_json::Value = serde_json::from_slice(&d[20..20 + jl]).map_err(|e| e.to_string())?;
    let nodes = j["nodes"].as_array().ok_or("nodes")?;
    let want = crate::vehicle::pandemic_hash(key);
    let mut parent = vec![-1i64; nodes.len()];
    for (i, n) in nodes.iter().enumerate() {
        for c in n["children"].as_array().cloned().unwrap_or_default() {
            parent[c.as_u64().unwrap() as usize] = i as i64;
        }
    }
    let idx = nodes
        .iter()
        .position(|n| n["name"].as_str() == Some(key) || n["extras"]["saboteurBoneHash"].as_str().and_then(|h| u32::from_str_radix(h, 16).ok()) == Some(want))
        .ok_or(format!("{}: no node {key}", path.display()))?;
    let local = |i: usize| {
        let n = &nodes[i];
        let t = n["translation"].as_array().map(|a| [0, 1, 2].map(|k| a[k].as_f64().unwrap() as f32)).unwrap_or([0.0; 3]);
        let r = n["rotation"].as_array().map(|a| [0, 1, 2, 3].map(|k| a[k].as_f64().unwrap() as f32)).unwrap_or([0.0, 0.0, 0.0, 1.0]);
        Xf { t, r }
    };
    let mut m = local(idx);
    let mut p = parent[idx];
    while p >= 0 {
        m = local(p as usize).mul(&m);
        p = parent[p as usize];
    }
    Ok(m)
}

fn table_to_locals(base: &[Xf], bones: &[usize], row: &[Xf]) -> Vec<Xf> {
    let mut l = base.to_vec();
    for (k, &b) in bones.iter().enumerate() {
        l[b] = row[k];
    }
    l
}

pub fn cmd(args: &[String], dg: &str) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let clips_arg = arg(args, "--clips").ok_or("--clips UP.json,MID.json,DWN.json")?;
    let clip_paths: Vec<PathBuf> = clips_arg.split(',').map(PathBuf::from).collect();
    if clip_paths.len() != 3 {
        return Err("--clips needs UP,MID,DWN".into());
    }
    let veh = PathBuf::from(arg(args, "--vehicle-glb").ok_or("--vehicle-glb")?);
    let scale: f32 = arg(args, "--scale").ok_or("--scale")?.parse().map_err(|_| "bad --scale")?;
    let dx: f32 = arg(args, "--dx").ok_or("--dx")?.parse().map_err(|_| "bad --dx")?;
    let pivot_game = parse_v3(&arg(args, "--pivot").ok_or("--pivot x,y,z (MG pivot, vehicle model space)")?)?;
    let pmin: f32 = arg(args, "--pitch-min").and_then(|s| s.parse().ok()).unwrap_or(-12.0);
    let pmax: f32 = arg(args, "--pitch-max").and_then(|s| s.parse().ok()).unwrap_or(40.0);
    let step: f32 = arg(args, "--step").and_then(|s| s.parse().ok()).unwrap_or(2.0);
    let seat_ref = arg(args, "--seat-ref").unwrap_or("Car_Passenger2_Idle".into());
    let stand_ref = arg(args, "--stand-ref").unwrap_or("RIFLE_Stand_Idle".into());
    let out = PathBuf::from(arg(args, "--out").ok_or("--out <gunner_pose.bin>")?);
    let mut rep: Vec<String> = Vec::new();
    let mut say = |s: String| {
        println!("{s}");
        rep.push(s);
    };

    let sabs: Vec<SabClip> = clip_paths.iter().map(|p| load_sab(p)).collect::<Result<_, _>>()?;
    let bm = basic_male(&game)?;
    let sd = Skel::from_rig(&bm);
    let seat = stock_clip(&game, &seat_ref)?;
    let stand = stock_clip(&game, &stand_ref)?;
    let seat_l0 = sample_on(&sd, &seat.anim, &seat.bind.track_to_bone, &seat.present, 0.0);
    let seat_m0 = sd.fk(&seat_l0);
    let stand_l0 = sample_on(&sd, &stand.anim, &stand.bind.track_to_bone, &stand.present, 0.0);
    let sdi = |n: &str| sd.idx(n).ok_or(format!("BasicMale has no bone {n}"));
    let i_sync = sdi("Sync01")?;
    let i_dir = sdi("Direction")?;
    let i_pelvis = sdi("Bip01 Pelvis")?;
    let s_sync = seat_m0[i_sync];
    say(format!("seat reference {seat_ref} frame 0: Sync01 model t {:?} r {:?}; Bip01 model t {:?}", s_sync.t, s_sync.r, seat_m0[0].t));

    // --- basis C (Saboteur model -> SD character model), as anim_retarget.rs ------------------------
    let sab0 = &sabs[1];
    let sb = |n: &str| sab0.skel.idx(n).ok_or(format!("Saboteur skeleton has no node {n}"));
    let sd_rest = sd.fk(&sd.rest);
    let sab_rest = sab0.skel.fk(&sab0.skel.rest);
    let fwd = |ms: &[Xf], a: usize, b: usize, c: usize, d: usize| norm(add(sub(ms[b].t, ms[a].t), sub(ms[d].t, ms[c].t)));
    let sab_up: V3 = [0.0, 1.0, 0.0];
    let sd_up: V3 = [0.0, 0.0, 1.0];
    let mut sab_f = fwd(&sab_rest, sb("bone_lfootbone1")?, sb("bone_lfootbone2")?, sb("bone_rfootbone1")?, sb("bone_rfootbone2")?);
    let mut sd_f = fwd(&sd_rest, sdi("Bip01 L Foot")?, sdi("Bip01 L Toe0")?, sdi("Bip01 R Foot")?, sdi("Bip01 R Toe0")?);
    sab_f = norm(sub(sab_f, scl(sab_up, dot(sab_f, sab_up))));
    sd_f = norm(sub(sd_f, scl(sd_up, dot(sd_f, sd_up))));
    let c = qnorm(qmul(qfrom_basis(sd_f, sd_up, cross(sd_f, sd_up)), qconj(qfrom_basis(sab_f, sab_up, cross(sab_f, sab_up)))));
    let cmap = |v: V3| qrot(c, v);
    let s_root = sd_rest[0].t[2] / sab_rest[sb("bone_root")?].t[1];
    say(format!("basis C {:?}; Saboteur forward {:?} -> SD forward {:?}; root height ratio {s_root:.3}", c, sab_f, sd_f));
    let mut map: Vec<Option<usize>> = vec![None; sd.names.len()];
    for (a, b) in MAP {
        map[sdi(a)?] = Some(sb(b)?);
    }
    let mut align: Vec<Q> = vec![[0.0, 0.0, 0.0, 1.0]; sd.names.len()];
    for bi in 0..sd.names.len() {
        let Some(si) = map[bi] else { continue };
        if sd.names[bi] == "Bip01" {
            continue;
        }
        let kids: Vec<usize> = (0..sd.names.len()).filter(|&k| sd.parents[k] == bi as i32 && map[k].is_some()).collect();
        let child = kids.iter().copied().find(|&k| !sd.names[k].contains("Thigh") && !sd.names[k].contains("Clavicle") && !sd.names[k].contains("Finger") || sd.names[bi].contains("Finger")).or(kids.first().copied());
        let child = if sd.names[bi].ends_with(" Hand") { kids.iter().copied().find(|&k| sd.names[k].ends_with("Finger2")) } else { child };
        match child {
            Some(k) => {
                let d_sd = sub(sd_rest[k].t, sd_rest[bi].t);
                let d_sab = cmap(sub(sab_rest[map[k].unwrap()].t, sab_rest[si].t));
                if len(d_sd) > 1e-4 && len(d_sab) > 1e-4 {
                    align[bi] = qfrom_to(d_sd, d_sab);
                }
            }
            None => {
                let pp = sd.parents[bi];
                if pp >= 0 {
                    align[bi] = align[pp as usize];
                }
            }
        }
    }
    // retarget one Saboteur pose (model-space list) onto SD locals (unmapped bones from the
    // standing reference, so Pelvis / Spine3 / twist bones are a standing stance)
    let retarget = |sm: &[Xf]| -> Vec<Xf> {
        let mut local = stand_l0.clone();
        let mut m: Vec<Xf> = vec![Xf::ID; sd.names.len()];
        for bi in 0..sd.names.len() {
            let pp = sd.parents[bi];
            let parent_m = if pp >= 0 { m[pp as usize] } else { Xf::ID };
            if let Some(si) = map[bi] {
                let d = qmul(qmul(c, qmul(sm[si].r, qconj(sab_rest[si].r))), qconj(c));
                let r_model = qnorm(qmul(qmul(d, align[bi]), sd_rest[bi].r));
                let t_model = if bi == 0 { add(sd_rest[bi].t, scl(cmap(sub(sm[si].t, sab_rest[si].t)), s_root)) } else { parent_m.mul(&sd.rest[bi]).t };
                local[bi] = parent_m.inv().mul(&Xf { t: t_model, r: r_model });
                if bi != 0 {
                    local[bi].t = sd.rest[bi].t;
                }
            }
            m[bi] = parent_m.mul(&local[bi]);
        }
        local
    };

    // --- vehicle placement ----------------------------------------------------------------------------
    // native vehicle frame (glb: Y up, +Z forward, +X left) -> vehicle model space p = (z, x, y)
    let p_rot: Q = qfrom_basis([0.0, 1.0, 0.0], [0.0, 0.0, 1.0], [1.0, 0.0, 0.0]);
    let native_to_game = |v: V3| -> V3 { [scale * v[2] + dx, scale * v[0], scale * v[1]] };
    let hp_gunner = glb_node(&veh, "hp_mg_gunner")?;
    let hp_mount = glb_node(&veh, "hp_mg_mount")?;
    say(format!("Saboteur hp_mg_gunner native {:?}, hp_mg_mount native {:?} -> game {:?} (pivot given {:?})", hp_gunner.t, hp_mount.t, native_to_game(hp_mount.t), pivot_game));
    // the clip's model space IS the native vehicle frame: its `globalsrt` root track sits on
    // hp_mg_gunner (0, 0.642, -0.02) and bone_attach_rhand on hp_mg_mount [N, exported data]
    let mid_frame = |s: &SabClip| (s.frames / 2) as f32;
    let world_native = |s: &SabClip| -> Vec<Xf> { s.pose_at(mid_frame(s)) };
    let hands = |s: &SabClip| -> Result<(V3, V3), String> {
        let w = world_native(s);
        Ok((w[s.skel.idx("bone_rhand").ok_or("no bone_rhand")?].t, w[s.skel.idx("bone_lhand").ok_or("no bone_lhand")?].t))
    };
    // elevation of the hands' midpoint about the mount (native), per clip
    let elev = |s: &SabClip| -> Result<f32, String> {
        let (r, l) = hands(s)?;
        let m = scl(add(r, l), 0.5);
        let d = sub(m, hp_mount.t);
        Ok(d[1].atan2((d[0] * d[0] + d[2] * d[2]).sqrt()))
    };
    let e = [elev(&sabs[0])?, elev(&sabs[1])?, elev(&sabs[2])?];
    // the hands are BEHIND the pivot: raising the gun by +p lowers the grips, so the gun elevation
    // of a clip = -(change of the hands' elevation about the mount) relative to MID
    let pitch_up = -(e[0] - e[1]);
    let pitch_dn = -(e[2] - e[1]);
    say(format!("clip gun elevation (from the hands about hp_mg_mount): UP {:+.1} deg, MID 0, DWN {:+.1} deg", pitch_up.to_degrees(), pitch_dn.to_degrees()));

    // char -> vehicle: rotation R0 = P * C^-1; Bip01 at the Saboteur root relative to the MG pivot
    // (unscaled: same man), the MG itself is the scaled vehicle MG
    let r0 = qnorm(qmul(p_rot, qconj(c)));
    let mid_l = retarget(&sabs[1].pose_at(mid_frame(&sabs[1])));
    let mid_m = sd.fk(&mid_l);
    let root_native = world_native(&sabs[1])[sb("bone_root")?].t;
    let pelvis_game = add(pivot_game, qrot(p_rot, sub(root_native, hp_mount.t)));
    let f_t = sub(pelvis_game, qrot(r0, mid_m[0].t));
    let v = Xf { t: f_t, r: r0 };
    say(format!("character -> vehicle: origin (feet) at {:?}, Bip01 at {:?}, character forward -> {:?}", v.t, pelvis_game, qrot(r0, sd_f)));
    // grips (wrists) at MID, scaled with the vehicle about the mount, in vehicle space
    let (rh, lh) = hands(&sabs[1])?;
    let grip = |h: V3| add(pivot_game, scl(qrot(p_rot, sub(h, hp_mount.t)), scale));
    let (grip_r, grip_l) = (grip(rh), grip(lh));
    say(format!("grips (vehicle space, MG at 0 deg): right {:?} left {:?}", grip_r, grip_l));

    // --- seat bone transform G = V * S (the passenger's Sync01 attaches to the seat bone) ---------
    let g = v.mul(&s_sync);
    say(format!("gunner seat bone: gunner_pos={:.4},{:.4},{:.4} gunner_rot={:.6},{:.6},{:.6},{:.6}", g.t[0], g.t[1], g.t[2], g.r[0], g.r[1], g.r[2], g.r[3]));

    // bones written by the loader = the bones the stock seated clip animates
    let bones: Vec<usize> = seat.bind.track_to_bone.iter().filter(|&&b| b >= 0).map(|&b| b as usize).collect();
    let npitch = (((pmax - pmin) / step).round() as usize) + 1;
    let mut table: Vec<Vec<Xf>> = Vec::with_capacity(npitch);
    let mut worst = (0f32, 0f32);
    let mut mid_row = 0usize;
    for k in 0..npitch {
        let p = (pmin + step * k as f32).to_radians();
        if (pmin + step * k as f32).abs() < step * 0.5 {
            mid_row = k;
        }
        // body: blend MID with UP / DWN by the gun elevation (nlerp of locals)
        let (other, w) = if p >= 0.0 { (0usize, (p / pitch_up.max(1e-3)).clamp(0.0, 1.0)) } else { (2usize, (p / pitch_dn.min(-1e-3)).clamp(0.0, 1.0)) };
        let ol = retarget(&sabs[other].pose_at(mid_frame(&sabs[other])));
        let mut local: Vec<Xf> = mid_l
            .iter()
            .zip(ol.iter())
            .map(|(a, b)| {
                let mut qb = b.r;
                if a.r[0] * qb[0] + a.r[1] * qb[1] + a.r[2] * qb[2] + a.r[3] * qb[3] < 0.0 {
                    qb = qb.map(|x| -x);
                }
                Xf { t: add(scl(a.t, 1.0 - w), scl(b.t, w)), r: qnorm([0, 1, 2, 3].map(|i| a.r[i] * (1.0 - w) + qb[i] * w)) }
            })
            .collect();
        // hands: the MID grips turned with the MG about its pivot (rotation about +Y by -p)
        let qp: Q = [0.0, (-p * 0.5).sin(), 0.0, (-p * 0.5).cos()];
        let to_char = v.inv();
        let mut m = sd.fk(&local);
        for (side, gv) in [("R", grip_r), ("L", grip_l)] {
            let tgt_v = add(pivot_game, qrot(qp, sub(gv, pivot_game)));
            let tgt = to_char.mul(&Xf { t: tgt_v, r: [0.0, 0.0, 0.0, 1.0] }).t;
            let (iu, iff, ih) = (sdi(&format!("Bip01 {side} UpperArm"))?, sdi(&format!("Bip01 {side} Forearm"))?, sdi(&format!("Bip01 {side} Hand"))?);
            let hand_r = qnorm(qmul(qmul(qconj(r0), qmul(qp, r0)), m[ih].r)); // the hand turns with the gun
            let (elbow, wrist, short) = two_bone(m[iu].t, m[iff].t, m[ih].t, tgt);
            if side == "R" {
                worst.0 = worst.0.max(short);
            } else {
                worst.1 = worst.1.max(short);
            }
            let su = qfrom_to(sub(m[iff].t, m[iu].t), sub(elbow, m[iu].t));
            let pu = sd.parents[iu] as usize;
            local[iu].r = qnorm(qmul(qconj(m[pu].r), qmul(su, m[iu].r)));
            m = sd.fk(&local);
            let sf = qfrom_to(sub(m[ih].t, m[iff].t), sub(wrist, m[iff].t));
            local[iff].r = qnorm(qmul(qconj(m[iu].r), qmul(sf, m[iff].r)));
            m = sd.fk(&local);
            local[ih].r = qnorm(qmul(qconj(m[iff].r), hand_r));
            m = sd.fk(&local);
        }
        // Sync01 (attachment point) stays at the seated clip's model transform S: Direction is
        // solved so FK(Sync01) == S with Sync01's own local from the seat clip
        let pel = m[i_pelvis];
        let dir_m = s_sync.mul(&seat_l0[i_sync].inv());
        local[i_dir] = pel.inv().mul(&dir_m);
        local[i_sync] = seat_l0[i_sync];
        let m2 = sd.fk(&local);
        if len(sub(m2[i_sync].t, s_sync.t)) > 1e-3 {
            return Err("Sync01 not kept".into());
        }
        table.push(bones.iter().map(|&b| local[b]).collect());
    }
    say(format!("IK: right hand short by up to {:.3} m, left by up to {:.3} m (0 = on the grip at every pitch)", worst.0, worst.1));
    let mid_m2 = sd.fk(&table_to_locals(&mid_l, &bones, &table[mid_row]));
    let toe_l = v.mul(&mid_m2[sdi("Bip01 L Toe0")?]).t;
    let toe_r = v.mul(&mid_m2[sdi("Bip01 R Toe0")?]).t;
    let head = v.mul(&mid_m2[sdi("Bip01 Head")?]).t;
    say(format!("MID pose in the vehicle: toes {:?} / {:?}, head {:?}; Saboteur rear floor (hp_mg_gunner) z {:.3}", toe_l, toe_r, head, native_to_game(hp_gunner.t)[2]));

    let mut b = Vec::new();
    b.extend(b"SDGP");
    for x in [1u32, bones.len() as u32, npitch as u32] {
        b.extend(x.to_le_bytes());
    }
    b.extend(pmin.to_le_bytes());
    b.extend(step.to_le_bytes());
    for &bi in &bones {
        b.extend((bi as u32).to_le_bytes());
    }
    for row in &table {
        for x in row {
            for k in 0..3 {
                b.extend(x.t[k].to_le_bytes());
            }
            for k in 0..4 {
                b.extend(x.r[k].to_le_bytes());
            }
        }
    }
    std::fs::create_dir_all(out.parent().unwrap_or(Path::new("."))).map_err(|e| e.to_string())?;
    std::fs::write(&out, &b).map_err(|e| e.to_string())?;
    say(format!("wrote {} ({} bytes: {} bones x {} pitches {}..{} deg step {})", out.display(), b.len(), bones.len(), npitch, pmin, pmax, step));
    let rb = std::fs::read(&out).map_err(|e| e.to_string())?;
    let nb = u32::from_le_bytes(rb[8..12].try_into().unwrap()) as usize;
    let np = u32::from_le_bytes(rb[12..16].try_into().unwrap()) as usize;
    if &rb[0..4] != b"SDGP" || rb.len() != 24 + nb * 4 + np * nb * 28 || nb != bones.len() || np != npitch {
        return Err("GUNNER_POSE_VERIFY FAILED (size)".into());
    }
    if table.iter().flatten().any(|x| x.t.iter().chain(x.r.iter()).any(|v| !v.is_finite())) {
        return Err("GUNNER_POSE_VERIFY FAILED (non-finite)".into());
    }
    say("GUNNER_POSE_VERIFY PASSED".into());
    drop(say);
    if let Some(r) = arg(args, "--report") {
        std::fs::write(&r, rep.join("\n") + "\n").map_err(|e| e.to_string())?;
    }
    Ok(())
}
