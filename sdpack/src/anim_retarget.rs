//! `anim-retarget`: The Saboteur clip (JSON from tools/sab_clip_export.py) -> Sleeping Dogs
//! AnimationResource on the BasicMale (Bip01) skeleton, plus MP40 weapon-object clips
//! (reload + fire) on the MP40001 prop rig. `roundtrip`: writer check against stock clips.
//!
//! Retarget method (specs/ANIMATION.md section 5):
//! * basis C: Saboteur model space (Y up) -> SD model space (Z up), found from both rest
//!   skeletons (foot->toe forward, up axis).
//! * per mapped bone b: SD model rotation M_sd(b,t) = D(b,t) * A(b) * R_sd(b), with
//!   D = C * M_sab(b,t) * R_sab(b)^-1 * C^-1 (world-space delta of the Saboteur bone from its
//!   rest) and A(b) the swing that turns the SD rest bone direction onto the (C-mapped)
//!   Saboteur rest bone direction (rest-pose difference, e.g. arm angle).
//! * unmapped bones keep their SD rest local rotation; translations stay identity (SD fills
//!   them from the rig's reference pose, as stock clips do) except Bip01 (root, scaled by the
//!   hip-height ratio) and the helper bones Direction/Sync01/Balance/CameraSync01 (stock
//!   SMG_Stand_Reload frame-0 local transforms; Balance is the parent of Bip01 Spine).
//! * weapon: the gun's world pose is the Saboteur gun's (bone_attach_rhand frame = mp40.glb
//!   frame) mapped through C; its position is taken relative to the right shoulder and scaled by
//!   the arm-length ratio. The SD right hand is solved from it through the MP40001 rig
//!   (Grip R Hand <-> Bip01 R Prop) and reached by two-bone IK. The left hand is placed at its
//!   Saboteur position IN GUN SPACE (same MP40 mesh in both games, metres) by two-bone IK.
//! * timing: optional piecewise-linear warp so the magazine grab / insert land on the stock
//!   SMG45 reload node's SpawnTrack window (hand-held magazine 0.43 .. 0.97 s).

use crate::anim_res::{arg, basic_male, find_clip, positional};
use crate::anim_write::{self, Comp, EncClip, EncTrack, RotChan, VecChan};
use sd_data::anim::{AnimRes, CHUNK_ANIMATION};
use sd_data::bigfile::{self, BigFile};
use sd_data::chunk;
use sd_data::rig::Rig;
use sd_data::spline::{Binding, RootMotion, SplineAnim};
use std::collections::HashMap;
use std::path::{Path, PathBuf};

// ---------------------------------------------------------------------------------------------
// math (quaternions x, y, z, w; rigid transforms)
// ---------------------------------------------------------------------------------------------
pub(crate) type V3 = [f32; 3];
pub(crate) type Q = [f32; 4];

pub(crate) fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
pub(crate) fn sub(a: V3, b: V3) -> V3 {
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
pub(crate) fn len(a: V3) -> f32 {
    dot(a, a).sqrt()
}
fn norm(a: V3) -> V3 {
    let l = len(a).max(1e-12);
    scl(a, 1.0 / l)
}
pub(crate) fn qmul(a: Q, b: Q) -> Q {
    [
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
    ]
}
pub(crate) fn qconj(a: Q) -> Q {
    [-a[0], -a[1], -a[2], a[3]]
}
pub(crate) fn qnorm(a: Q) -> Q {
    let l = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]).sqrt().max(1e-12);
    a.map(|v| v / l)
}
pub(crate) fn qrot_pub(q: Q, v: V3) -> V3 {
    qrot(q, v)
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
pub(crate) fn qangle(a: Q, b: Q) -> f32 {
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
pub(crate) struct Xf {
    pub(crate) t: V3,
    pub(crate) r: Q,
}
impl Xf {
    const ID: Xf = Xf { t: [0.0; 3], r: [0.0, 0.0, 0.0, 1.0] };
    pub(crate) fn mul(&self, b: &Xf) -> Xf {
        Xf { t: add(self.t, qrot(self.r, b.t)), r: qnorm(qmul(self.r, b.r)) }
    }
    pub(crate) fn inv(&self) -> Xf {
        let r = qconj(self.r);
        Xf { t: scl(qrot(r, self.t), -1.0), r }
    }
}

/// A skeleton with local transforms (scale ignored: every rig involved has unit scale).
pub(crate) struct Skel {
    pub(crate) names: Vec<String>,
    pub(crate) parents: Vec<i32>,
    pub(crate) rest: Vec<Xf>,
}
impl Skel {
    pub(crate) fn idx(&self, n: &str) -> Option<usize> {
        self.names.iter().position(|x| x == n)
    }
    pub(crate) fn fk(&self, local: &[Xf]) -> Vec<Xf> {
        let mut out: Vec<Xf> = local.to_vec();
        for &i in &self.order() {
            let p = self.parents[i];
            if p >= 0 && (p as usize) < local.len() {
                out[i] = out[p as usize].mul(&local[i]);
            }
        }
        out
    }
    /// Bone indices parents-first (rigs are not always stored in that order).
    pub(crate) fn order(&self) -> Vec<usize> {
        let n = self.names.len();
        let mut depth = vec![usize::MAX; n];
        fn d(i: usize, par: &[i32], depth: &mut [usize], guard: usize) -> usize {
            if depth[i] != usize::MAX {
                return depth[i];
            }
            let p = par[i];
            let v = if p < 0 || p as usize >= par.len() || guard > 256 { 0 } else { d(p as usize, par, depth, guard + 1) + 1 };
            depth[i] = v;
            v
        }
        for i in 0..n {
            d(i, &self.parents, &mut depth, 0);
        }
        let mut idx: Vec<usize> = (0..n).collect();
        idx.sort_by_key(|&i| (depth[i], i));
        idx
    }
    pub(crate) fn from_rig(r: &Rig) -> Skel {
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
fn two_bone(a: V3, b: V3, c: V3, target: V3, history: Option<&mut Option<V3>>) -> (V3, V3, f32) {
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
    let mut pole = if len(pole) < 1e-5 { norm(cross(dir, [0.0, 0.0, 1.0])) } else { norm(pole) };
    if let Some(history) = history {
        if let Some(last) = *history {
            let projected = sub(last, scl(dir, dot(last, dir)));
            if len(projected) > 1e-4 {
                // Keep the bend plane continuous when a near-straight arm
                // makes the source elbow's projected direction flip.
                let last = norm(projected);
                let angle = dot(cross(last, pole), dir).atan2(dot(last, pole));
                let (sin, cos) = angle.clamp(-0.55, 0.55).sin_cos();
                pole = add(scl(last, cos), scl(cross(dir, last), sin));
            }
        }
        *history = Some(pole);
    }
    let elbow = add(a, add(scl(dir, x), scl(pole, h)));
    let wrist = add(a, scl(dir, dl2));
    (elbow, wrist, short)
}

// ---------------------------------------------------------------------------------------------
// the command
// ---------------------------------------------------------------------------------------------
struct Params {
    pose_only: bool,
    src: PathBuf,
    game: PathBuf,
    out_dir: PathBuf,
    file: String,
    clip_name: String,
    obj_reload_name: String,
    obj_fire_name: String,
    gun_perm: PathBuf,
    gun_rig: String,
    glb_t: V3,
    warp: Option<Vec<(f32, f32)>>,
    mag_out: f32,
    mag_in: f32,
    fire_travel: f32,
    fire_duration: f32,
    yaw: Option<f32>,
    yaw_from: String,
    reference: String,
    anchor_gun: bool,
    weapon_grip: bool,
    source_grip: bool,
    grip_pose: Option<PathBuf>,
    support_lift: f32,
    ready_angle: f32,
    shoulder_stock: Option<V3>,
    staged_kick: bool,
    report: Option<PathBuf>,
}

fn arg_f(v: Option<f32>, default: f32) -> f32 {
    v.map(|d| d.to_radians()).unwrap_or(default)
}

fn parse_v3(s: &str) -> Result<V3, String> {
    let v: Vec<f32> = s.split(',').map(|x| x.trim().parse::<f32>().map_err(|e| e.to_string())).collect::<Result<_, _>>()?;
    if v.len() != 3 {
        return Err(format!("need x,y,z: {s}"));
    }
    Ok([v[0], v[1], v[2]])
}

/// "src:dst,..." keys (seconds), piecewise linear, increasing in both.
fn parse_warp(s: &str) -> Result<Vec<(f32, f32)>, String> {
    let mut v = Vec::new();
    for p in s.split(',') {
        let (a, b) = p.split_once(':').ok_or(format!("warp key '{p}' is not src:dst"))?;
        v.push((a.trim().parse::<f32>().map_err(|e| e.to_string())?, b.trim().parse::<f32>().map_err(|e| e.to_string())?));
    }
    if v.len() < 2 || v.windows(2).any(|w| w[1].0 <= w[0].0 || w[1].1 <= w[0].1) {
        return Err("warp needs >= 2 keys increasing in both source and destination time".into());
    }
    Ok(v)
}

/// output time -> source time
fn unwarp(w: &[(f32, f32)], t: f32) -> f32 {
    if t <= w[0].1 {
        return w[0].0 + (t - w[0].1);
    }
    for k in w.windows(2) {
        if t <= k[1].1 {
            return k[0].0 + (t - k[0].1) / (k[1].1 - k[0].1) * (k[1].0 - k[0].0);
        }
    }
    let l = w[w.len() - 1];
    l.0 + (t - l.1)
}
fn warp_fwd(w: &[(f32, f32)], s: f32) -> f32 {
    for k in w.windows(2) {
        if s <= k[1].0 {
            return k[0].1 + (s - k[0].0) / (k[1].0 - k[0].0) * (k[1].1 - k[0].1);
        }
    }
    let l = w[w.len() - 1];
    l.1 + (s - l.0)
}

fn gun_rig_from_perm(path: &Path, name: &str) -> Result<Rig, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let cs = chunk::walk(&d).map_err(|e| format!("{e:?}"))?;
    cs.iter().filter_map(|c| Rig::parse(c).ok().flatten()).find(|r| r.name.eq_ignore_ascii_case(name)).ok_or(format!("rig {name} not in {}", path.display()))
}

struct StockClip {
    anim: SplineAnim,
    bind: Binding,
    present: Vec<[bool; 3]>,
}

fn stock_clip(game: &Path, name: &str, file: u32) -> Result<StockClip, String> {
    let f = find_clip(game, "Animation", name, Some(file))?;
    let cs = chunk::walk(&f.data).map_err(|e| format!("{e:?}"))?;
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).ok_or("clip chunk")?;
    let ar = AnimRes::parse(c)?.unwrap();
    let anim = SplineAnim::read(&ar.pf, ar.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("spline")?)?;
    let bind = Binding::read(&ar.pf, ar.pf.find_objects("hkaAnimationBinding").next().ok_or("binding")?);
    let present = anim.pos_present();
    Ok(StockClip { anim, bind, present })
}

/// Sample a decoded clip onto a skeleton: local transforms (identity position components and
/// untracked bones from the rig reference pose, the UFG rule).
pub(crate) fn sample_on(sk: &Skel, a: &SplineAnim, track_to_bone: &[i16], present: &[[bool; 3]], t: f32) -> Vec<Xf> {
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

pub fn cmd(args: &[String], dg: &str) -> Result<(), String> {
    let pos = positional(args);
    let here = std::env::current_dir().map_err(|e| e.to_string())?;
    let warp = match arg(args, "--warp") {
        Some(s) if s == "none" => None,
        Some(s) => Some(parse_warp(&s)?),
        // default [choice, from the source timeline in the report]: the Saboteur left hand pulls
        // the old magazine at ~0.07 s, is at the pouch 0.27 .. 0.40 s and inserts the new one at
        // 0.667 s, then holds the foregrip to 1.667 s. Pouch -> 0.43 s and insert -> 0.97 s put
        // the hand-held magazine on the stock SMG45 node's SpawnTrack window (0.43 .. 0.97 s);
        // the 1 s tail is shortened to 0.83 s.
        None if args.iter().any(|a| a == "--pose-only") => None,
        None => Some(parse_warp("0:0,0.2667:0.43,0.6667:0.97,1.6667:1.8")?),
    };
    let (mo, mi) = match &warp {
        Some(w) => (warp_fwd(w, 0.0667), warp_fwd(w, 0.6667)),
        None => (0.0667, 0.6667),
    };
    let p = Params {
        pose_only: args.iter().any(|a| a == "--pose-only"),
        src: PathBuf::from(arg(args, "--src").or(pos.first().cloned()).ok_or("anim-retarget: --src <saboteur clip .json>")?),
        game: PathBuf::from(arg(args, "--game").unwrap_or(dg.into())),
        out_dir: PathBuf::from(arg(args, "--out").ok_or("anim-retarget: --out <mod src dir>")?),
        file: arg(args, "--file").unwrap_or(r"Data\Mods\MP40\MP40_Anims.bin".into()),
        clip_name: arg(args, "--name").unwrap_or("MP40_Stand_Reload".into()),
        obj_reload_name: arg(args, "--object-reload").unwrap_or("MP40_Reload_Object".into()),
        obj_fire_name: arg(args, "--object-fire").unwrap_or("MP40_Fire_Object".into()),
        gun_perm: PathBuf::from(arg(args, "--gun-perm").unwrap_or_else(|| here.join(r"mods\mp40\src\Data\Mods\MP40\MP40.perm.bin").to_string_lossy().into_owned())),
        gun_rig: arg(args, "--gun-rig").unwrap_or("MP40001".into()),
        // sdpack weapon-model alignment of mp40.glb (weapon-model.log): rig = R * glb + t
        glb_t: parse_v3(&arg(args, "--glb-t").unwrap_or("0.01499,0.05648,-0.02849".into()))?,
        mag_out: arg(args, "--mag-out").and_then(|s| s.parse().ok()).unwrap_or(mo),
        mag_in: arg(args, "--mag-in").and_then(|s| s.parse().ok()).unwrap_or(mi),
        warp,
        fire_travel: arg(args, "--fire-travel").and_then(|s| s.parse().ok()).unwrap_or(0.10),
        fire_duration: arg(args, "--fire-duration").and_then(|s| s.parse().ok()).unwrap_or(0.1333),
        yaw: arg(args, "--yaw").and_then(|s| s.parse().ok()),
        yaw_from: arg(args, "--yaw-from").unwrap_or("barrel".into()),
        reference: arg(args, "--reference").unwrap_or_else(|| "SMG_Stand_Reload".into()),
        anchor_gun: args.iter().any(|a| a == "--anchor-gun"),
        weapon_grip: args.iter().any(|a| a == "--weapon-grip"),
        source_grip: args.iter().any(|a| a == "--source-grip"),
        grip_pose: arg(args, "--grip-pose").map(PathBuf::from),
        support_lift: arg(args, "--support-lift").and_then(|s| s.parse().ok()).unwrap_or(0.0),
        ready_angle: arg(args, "--ready-angle").and_then(|s| s.parse::<f32>().ok()).unwrap_or(0.0).to_radians(),
        shoulder_stock: arg(args, "--shoulder-stock").map(|s| parse_v3(&s)).transpose()?,
        staged_kick: args.iter().any(|arg| arg == "--staged-kick"),
        report: arg(args, "--report").map(PathBuf::from),
    };
    run(&p)
}

pub fn cmd_object(args: &[String], dg: &str) -> Result<(), String> {
    // the object clips share the character clip's timing, so one run writes all three
    cmd(args, dg)
}

struct Report {
    lines: Vec<String>,
}
impl Report {
    fn p(&mut self, s: String) {
        println!("{s}");
        self.lines.push(s);
    }
}

fn run(p: &Params) -> Result<(), String> {
    let mut rep = Report { lines: Vec::new() };
    let sab = load_sab(&p.src)?;
    rep.p(format!("source {}: {} frames x {:.5} s = {:.4} s, {} tracked nodes, events (frame, hash) {:?}", p.src.display(), sab.frames, sab.frame_duration, sab.duration, sab.tracked.iter().filter(|&&x| x).count(), sab.events));

    // --- SD skeleton, stock reference clip, gun rig ---------------------------------------------
    let bm_rig = basic_male(&p.game)?;
    let sd = Skel::from_rig(&bm_rig);
    let refc = stock_clip(&p.game, &p.reference, 0xD0B9_E6BA)?;
    let gun_rig = gun_rig_from_perm(&p.gun_perm, &p.gun_rig)?;
    let gun = Skel::from_rig(&gun_rig);
    let gun_ms = gun.fk(&gun.rest);
    let gi = |n: &str| gun.idx(n).ok_or(format!("gun rig has no bone {n}"));
    let g_grip_r = gi("Grip R Hand")?;
    let (g_clip, g_bolt, g_magpos) = if p.pose_only {
        (g_grip_r, g_grip_r, g_grip_r)
    } else {
        let clip = gun.names.iter().position(|n| n.ends_with("Clip_A")).ok_or("gun rig has no *Clip_A")?;
        let bolt = gun.names.iter().position(|n| n.ends_with("Bolt_A")).ok_or("gun rig has no *Bolt_A")?;
        (clip, bolt, gi("Magazine_Pos")?)
    };
    let sdi = |n: &str| sd.idx(n).ok_or(format!("BasicMale has no bone {n}"));
    let sb = |n: &str| sab.skel.idx(n).ok_or(format!("Saboteur skeleton has no node {n}"));
    rep.p(format!("SD rig BasicMale: {} bones; gun rig {} ({} bones, from {})", sd.names.len(), gun_rig.name, gun.names.len(), p.gun_perm.display()));

    // --- basis C from the two rest skeletons ----------------------------------------------------
    let sd_rest = sd.fk(&sd.rest);
    let sab_rest = sab.skel.fk(&sab.skel.rest);
    let fwd = |ms: &[Xf], a: usize, b: usize, c: usize, d: usize| norm(add(sub(ms[b].t, ms[a].t), sub(ms[d].t, ms[c].t)));
    let sab_up: V3 = [0.0, 1.0, 0.0];
    let sd_up: V3 = [0.0, 0.0, 1.0];
    let mut sab_f = fwd(&sab_rest, sb("bone_lfootbone1")?, sb("bone_lfootbone2")?, sb("bone_rfootbone1")?, sb("bone_rfootbone2")?);
    let mut sd_f = fwd(&sd_rest, sdi("Bip01 L Foot")?, sdi("Bip01 L Toe0")?, sdi("Bip01 R Foot")?, sdi("Bip01 R Toe0")?);
    sab_f = norm(sub(sab_f, scl(sab_up, dot(sab_f, sab_up))));
    sd_f = norm(sub(sd_f, scl(sd_up, dot(sd_f, sd_up))));
    let qs = qfrom_basis(sab_f, sab_up, cross(sab_f, sab_up));
    let qt = qfrom_basis(sd_f, sd_up, cross(sd_f, sd_up));
    let c0 = qnorm(qmul(qt, qconj(qs)));
    let r3 = |v: V3| v.map(|x| (x * 1000.0).round() / 1000.0);
    rep.p(format!("basis: Saboteur forward {:?} up +Y -> SD forward {:?} up +Z; C0 = {:?}", r3(sab_f), r3(sd_f), c0.map(|v| (v * 1e4).round() / 1e4)));
    let s_root = sd_rest[sdi("Bip01")?].t[2] / sab_rest[sb("bone_root")?].t[1];
    let arm = |ms: &[Xf], a: usize, b: usize, c: usize| len(sub(ms[b].t, ms[a].t)) + len(sub(ms[c].t, ms[b].t));
    let s_arm = arm(&sd_rest, sdi("Bip01 R UpperArm")?, sdi("Bip01 R Forearm")?, sdi("Bip01 R Hand")?) / arm(&sab_rest, sb("bone_rbicep")?, sb("bone_rforearm")?, sb("bone_rhand")?);
    rep.p(format!("scale: root height {:.3} m (SD BasicMale) / {:.3} m (Saboteur Sean) = {:.3}; arm length ratio {:.3}", sd_rest[sdi("Bip01")?].t[2], sab_rest[sb("bone_root")?].t[1], s_root, s_arm));

    let ref_l0 = sample_on(&sd, &refc.anim, &refc.bind.track_to_bone, &refc.present, 0.0);
    let ref_m0 = sd.fk(&ref_l0);

    // --- gun frames -----------------------------------------------------------------------------
    // rig = R * glb + t, R: (x, y, z) -> (x, -z, y) = +90 deg about X
    let q_r: Q = [std::f32::consts::FRAC_1_SQRT_2, 0.0, 0.0, std::f32::consts::FRAC_1_SQRT_2];
    let glb_to_rig = Xf { t: p.glb_t, r: q_r };
    let rig_to_glb = glb_to_rig.inv();
    let grip_r = gun_ms[g_grip_r];
    let i_rprop = sdi("Bip01 R Prop")?;
    let i_lprop = sdi("Bip01 L Prop")?;
    let rprop_local = if p.anchor_gun || p.weapon_grip { ref_l0[i_rprop] }
        else { Xf { t: sd.rest[i_rprop].t, r: [0.0, 0.0, 0.0, 1.0] } };
    let lprop_local = Xf { t: sd.rest[i_lprop].t, r: [0.0, 0.0, 0.0, 1.0] };
    let s_attach_r = sb("bone_attach_rhand")?;
    let s_attach_l = sb("bone_attach_lhand")?;
    let s_lhand = sb("bone_lhand")?;
    let s_rhand = sb("bone_rhand")?;
    // An aim clip may move only its aim helpers and leave both hands at the
    // same point. Take the actual contact pose from the matching weapon idle.
    let grip_sample = p.grip_pose.as_ref().map(|path| {
        let clip = load_sab(path)?;
        let pose = clip.pose(0);
        let mut by_source_bone = Vec::with_capacity(sab.skel.names.len());
        for name in &sab.skel.names {
            let index = clip.skel.idx(name).ok_or_else(|| format!("grip pose has no bone {name}"))?;
            by_source_bone.push(pose[index]);
        }
        Ok::<_, String>(by_source_bone)
    }).transpose()?;
    if let Some(path) = &p.grip_pose {
        rep.p(format!("wrist and finger contact pose: {}", path.display()));
    }
    let mut palm_frames = [None; 2];
    if p.weapon_grip || p.source_grip {
        // Match the direction and roll of the support palm in the weapon frame.
        // The wrist-to-middle-finger axis alone cannot determine that roll.
        let palm = |ms: &[Xf], wrist: usize, middle: usize, index: usize, pinky: usize| {
            let forward = norm(sub(ms[middle].t, ms[wrist].t));
            let normal = norm(cross(forward, sub(ms[index].t, ms[pinky].t)));
            qmul(qconj(ms[wrist].r), qfrom_basis(forward, cross(normal, forward), normal))
        };
        for (i, (source, target, wrist)) in [("r", "R", s_rhand), ("l", "L", s_lhand)].into_iter().enumerate() {
            let src = palm(&sab_rest, wrist, sb(&format!("bone_{source}middle1"))?,
                sb(&format!("bone_{source}index1"))?, sb(&format!("bone_{source}pinky1"))?);
            let dst = palm(&sd_rest, sdi(&format!("Bip01 {target} Hand"))?,
                sdi(&format!("Bip01 {target} Finger2"))?, sdi(&format!("Bip01 {target} Finger1"))?,
                sdi(&format!("Bip01 {target} Finger4"))?);
            palm_frames[i] = Some((src, qconj(dst)));
        }
    }
    let ready_pitch = Xf { t: [0.0; 3], r: [(p.ready_angle * 0.5).sin(), 0.0, 0.0, (p.ready_angle * 0.5).cos()] };
    let s_rbicep = sb("bone_rbicep")?;
    let well = gun_ms[g_magpos].t;
    // stance yaw [choice]: SD rifle/SMG stances turn the body (stock SMG_Stand_Reload frame 0:
    // Bip01 yawed ~58 deg) while the gun points along the facing; the Saboteur clip faces its
    // gun. Rotate the whole mapping about the up axis so the frame-0 barrel matches the stock
    // reload's frame-0 barrel (horizontal), so blending in/out of the SD stance does not twist.
    let barrel_h = |q: Q| {
        let b = qrot(q, [0.0, -1.0, 0.0]);
        [b[0], b[1], 0.0]
    };
    let stock_gun0 = ref_m0[i_rprop].mul(&grip_r.inv());
    let sab0 = sab.pose(0);
    let ours_gun0 = qmul(qmul(c0, sab0[s_attach_r].r), rig_to_glb.r);
    let (bs, bo) = (norm(barrel_h(stock_gun0.r)), norm(barrel_h(ours_gun0)));
    let yaw_barrel = (bo[0] * bs[1] - bo[1] * bs[0]).atan2(dot(bo, bs));
    // alternative: match the hip line (L Thigh -> R Thigh, horizontal) instead of the barrel
    let hip = |a: V3, b: V3| norm([b[0] - a[0], b[1] - a[1], 0.0]);
    let hs = hip(ref_m0[sdi("Bip01 L Thigh")?].t, ref_m0[sdi("Bip01 R Thigh")?].t);
    let ho = hip(qrot(c0, sab0[sb("bone_lthigh")?].t), qrot(c0, sab0[sb("bone_rthigh")?].t));
    let yaw_hips = (ho[0] * hs[1] - ho[1] * hs[0]).atan2(dot(ho, hs));
    rep.p(format!("stance yaw candidates: barrel {:.1} deg, hips {:.1} deg", yaw_barrel.to_degrees(), yaw_hips.to_degrees()));
    let yaw = match p.yaw_from.as_str() {
        "hips" => yaw_hips,
        "none" => 0.0,
        _ => yaw_barrel,
    };
    let yaw = arg_f(p.yaw, yaw);
    let c = qnorm(qmul([0.0, 0.0, (yaw * 0.5).sin(), (yaw * 0.5).cos()], c0));
    rep.p(format!("stance yaw: {:.1} deg about +Z, reference {}", yaw.to_degrees(), p.reference));
    let cmap = |v: V3| qrot(c, v);
    // --- mapping + rest alignment A(b) ----------------------------------------------------------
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
        // chain child: first mapped SD child that is not a limb root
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
    let bind_vs_stock: Vec<String> = refc.bind.track_to_bone.iter().map(|&b| b as usize).filter(|&b| map[b].is_none() && qangle(ref_l0[b].r, sd.rest[b].r) > 0.2).map(|b| format!("{} {:.0}", sd.names[b], qangle(ref_l0[b].r, sd.rest[b].r).to_degrees())).collect();
    rep.p(format!("unmapped bones taken from the stock reload's frame-0 locals, where that differs from the bind pose by > 11 deg: {}", bind_vs_stock.join(", ")));
    let big: Vec<String> = (0..sd.names.len()).filter(|&b| map[b].is_some() && qangle(align[b], [0.0, 0.0, 0.0, 1.0]) > 0.35).map(|b| format!("{} {:.0}", sd.names[b], qangle(align[b], [0.0, 0.0, 0.0, 1.0]).to_degrees())).collect();
    rep.p(format!("rest-pose alignment > 20 deg (deg): {}", if big.is_empty() { "none".into() } else { big.join(", ") }));


    // --- output timing ----------------------------------------------------------------------------
    let fd = 1.0 / 30.0f32;
    let is_loop_idle = p.clip_name.ends_with("_Idle") || p.clip_name.ends_with("_idle");
    let out_dur = match &p.warp {
        Some(w) => warp_fwd(w, sab.duration),
        None => if is_loop_idle && refc.anim.duration > 0.2 { refc.anim.duration } else { sab.duration },
    };
    let nf = (out_dur / fd).round() as usize + 1;
    let out_dur = (nf - 1) as f32 * fd;
    rep.p(format!("output: {} frames at 30 fps = {:.4} s (loop_idle={}); time warp (source s -> output s) {:?}", nf, out_dur, is_loop_idle, p.warp));

    // --- per output frame: retarget --------------------------------------------------------------
    let tracks = refc.bind.track_to_bone.clone();
    let mut frames_local: Vec<Vec<Xf>> = Vec::with_capacity(nf);
    let mut ik_short = (0f32, 0f32);
    let mut elbow_plane = [None; 2];
    let mut forearm_frame: [Option<(V3, Q)>; 2] = [None; 2];
    let mut gun_world: Vec<Xf> = Vec::with_capacity(nf);
    for f in 0..nf {
        let t_out = f as f32 * fd;
        let t_src = match &p.warp {
            Some(w) => unwarp(w, t_out),
            None => if is_loop_idle && nf > 1 {
                (f as f32 / (nf - 1) as f32) * sab.duration
            } else {
                t_out
            },
        };
        let sm = sab.pose_at(t_src / sab.frame_duration);
        let mut m: Vec<Xf> = vec![Xf::ID; sd.names.len()];
        // unmapped bones (Pelvis, Spine3, twist helpers, ...) start from the stock reload's
        // frame-0 local pose (the SD SMG stance), not the rig's bind pose [N: e.g. stock
        // Pelvis is a constant rotation that differs from the BasicMale reference pose]
        let mut local = ref_l0.clone();
        for bi in 0..sd.names.len() {
            let pp = sd.parents[bi];
            let parent_m = if pp >= 0 { m[pp as usize] } else { Xf::ID };
            let name = sd.names[bi].as_str();
            // Keep the reference stance and shoulder placement for anchored clips.
            // The held weapon's motion drives arm IK below.
            if p.anchor_gun && !name.contains("Finger") {
                if p.shoulder_stock.is_some() && matches!(name, "Bip01 Neck" | "Bip01 Head") {
                    local[bi].r = sd.rest[bi].r;
                }
                m[bi] = parent_m.mul(&local[bi]);
                continue;
            }
            if let Some(si) = map[bi] {
                let r_model = if let Some(grip) = grip_sample.as_ref().filter(|_| name.contains("Finger")) {
                    let left = name.starts_with("Bip01 L ");
                    let source_hand = if left { s_lhand } else { s_rhand };
                    let target_hand = sdi(if left { "Bip01 L Hand" } else { "Bip01 R Hand" })?;
                    let (source_palm, target_palm_inv) = palm_frames[usize::from(left)]
                        .ok_or("grip pose requires palm alignment")?;
                    let wrist_basis = qmul(source_palm, target_palm_inv);
                    let contact = qmul(qconj(grip[source_hand].r), grip[si].r);
                    let source_bind = qmul(qconj(sab_rest[source_hand].r), sab_rest[si].r);
                    let target_bind = qmul(qconj(sd_rest[target_hand].r), sd_rest[bi].r);
                    let delta = qmul(contact, qconj(source_bind));
                    let curl = qmul(qmul(qconj(wrist_basis), delta), wrist_basis);
                    qnorm(qmul(qmul(m[target_hand].r, curl), target_bind))
                } else {
                    let d = qmul(qmul(c, qmul(sm[si].r, qconj(sab_rest[si].r))), qconj(c));
                    qnorm(qmul(qmul(d, align[bi]), sd_rest[bi].r))
                };
                let t_model = if name == "Bip01" { add(sd_rest[bi].t, scl(cmap(sub(sm[si].t, sab_rest[si].t)), s_root)) } else { parent_m.mul(&sd.rest[bi]).t };
                local[bi] = parent_m.inv().mul(&Xf { t: t_model, r: r_model });
                if name != "Bip01" {
                    local[bi].t = sd.rest[bi].t; // bone lengths from the SD rig
                }
            }
            // helpers (Direction, Sync01, Balance -> parent of the spine, CameraSync01) keep the
            // stock frame-0 LOCAL transform, i.e. they ride on our Bip01
            m[bi] = parent_m.mul(&local[bi]);
        }
        let mut m = sd.fk(&local);

        // gun pose from the Saboteur gun frame
        let g_sab = sm[s_attach_r];
        let rb = sdi("Bip01 R UpperArm")?;
        let gun_glb = if p.anchor_gun {
            // Keep the destination rifle's barrel and grip aligned to the game's aiming pose.
            // Apply the Saboteur clip's motion relative to its first frame at that anchor.
            let source_motion = sab0[s_attach_r].inv().mul(&g_sab);
            stock_gun0.mul(&glb_to_rig).mul(&source_motion)
        } else {
            Xf { t: add(m[rb].t, scl(cmap(sub(g_sab.t, sm[s_rbicep].t)), s_arm)), r: qnorm(qmul(c, g_sab.r)) }
        };
        let mut gun_glb = gun_glb.mul(&ready_pitch);
        if let Some(grip) = grip_sample.as_ref().filter(|_| p.anchor_gun) {
            // The native pose supplies the aim angle and shoulder position. Place
            // the imported trigger hand at the native wrist and move the gun as
            // a unit if either arm would be unable to reach its actual grip.
            let in_weapon = grip[s_attach_r].inv();
            let right = in_weapon.mul(&grip[s_rhand]).t;
            let mut left = in_weapon.mul(&grip[s_lhand]).t;
            left[1] += p.support_lift;
            gun_glb = stock_gun0.mul(&glb_to_rig).mul(&ready_pitch);
            gun_glb.t = sub(m[sdi("Bip01 R Hand")?].t, qrot(gun_glb.r, right));
            if let Some(stock) = p.shoulder_stock {
                // The stock reference contributes bearing, but its stand-alone aim
                // track can carry a steep pitch and roll meant for native blending.
                let up = [0.0, 0.0, 1.0];
                let sight = norm([bs[0], bs[1], 0.0]);
                gun_glb.r = qmul(qfrom_basis(cross(up, sight), up, sight), ready_pitch.r);
                // Seat the stock on the right shoulder first, then use the weapon's
                // two grip points to solve the arms. The idle wrist is too low to
                // serve as the position reference for a shouldered rifle.
                let shoulder_r = m[sdi("Bip01 R UpperArm")?].t;
                let shoulder_l = m[sdi("Bip01 L UpperArm")?].t;
                let inward = scl(norm(sub(shoulder_l, shoulder_r)), 0.067);
                let forward = qrot(gun_glb.r, [0.0, 0.0, 0.065]);
                let seat = add(add(add(shoulder_r, inward), forward), [0.0, 0.0, -0.055]);
                gun_glb.t = sub(seat, qrot(gun_glb.r, stock));
            }
            if p.staged_kick {
                let seconds = f as f32 * fd;
                let kick = (seconds / 0.07).clamp(0.0, 1.0) *
                    (1.0 - (seconds - 0.07).max(0.0) / 0.24).clamp(0.0, 1.0);
                gun_glb.t = add(gun_glb.t, qrot(gun_glb.r, [0.0, 0.0, -0.065 * kick]));
                let pitch = -0.047 * kick;
                gun_glb.r = qmul(gun_glb.r, [pitch.sin(), 0.0, 0.0, pitch.cos()]);
            }
            let reach = |side: &str, contact: V3| -> Result<(V3, f32, V3), String> {
                let shoulder = m[sdi(&format!("Bip01 {side} UpperArm"))?].t;
                let elbow = m[sdi(&format!("Bip01 {side} Forearm"))?].t;
                let hand = m[sdi(&format!("Bip01 {side} Hand"))?].t;
                Ok((shoulder, len(sub(elbow, shoulder)) + len(sub(hand, elbow)) - 0.01,
                    qrot(gun_glb.r, contact)))
            };
            let contacts = [reach("L", left)?, reach("R", right)?];
            for _ in 0..12 {
                for (shoulder, radius, contact) in contacts {
                    let delta = sub(add(gun_glb.t, contact), shoulder);
                    let distance = len(delta);
                    if distance > radius {
                        gun_glb.t = sub(gun_glb.t, scl(delta, (distance - radius) / distance));
                    }
                }
            }
            if f == 0 {
                if let Some(stock) = p.shoulder_stock {
                    let seat = m[sdi("Bip01 R UpperArm")?].t;
                    rep.p(format!("shoulder {:?}, stock after reach {:?}, muzzle {:?}",
                        r3(seat), r3(add(gun_glb.t, qrot(gun_glb.r, stock))),
                        r3(add(gun_glb.t, qrot(gun_glb.r, [-0.0186, 0.1016, 0.8646])))));
                }
            }
        }
        let rig_root = gun_glb.mul(&rig_to_glb);
        gun_world.push(rig_root);
        let grip_at = |index: usize, source: usize, lift: f32, fallback| {
            let mut wrist = if let Some(grip) = &grip_sample {
                grip[s_attach_r].inv().mul(&grip[source])
            } else {
                g_sab.inv().mul(&sm[source])
            };
            wrist.t[1] += lift;
            let mut hand = gun_glb.mul(&wrist);
            hand.r = match palm_frames[index] {
                Some((src, dst_inv)) => qnorm(qmul(qmul(hand.r, src), dst_inv)),
                None => fallback,
            };
            hand
        };
        let rhand_w = if p.source_grip { grip_at(0, s_rhand, 0.0, Xf::ID.r) }
            else { rig_root.mul(&grip_r).mul(&rprop_local.inv()) };
        let lhand_w = grip_at(1, s_lhand, p.support_lift, m[sdi("Bip01 L Hand")?].r);

        for (hand, (side, target)) in [("R", rhand_w), ("L", lhand_w)].into_iter().enumerate() {
            let (iu, iff, ih) = (sdi(&format!("Bip01 {side} UpperArm"))?, sdi(&format!("Bip01 {side} Forearm"))?, sdi(&format!("Bip01 {side} Hand"))?);
            let history = if p.weapon_grip { Some(&mut elbow_plane[hand]) } else { None };
            let (elbow, wrist, short) = two_bone(m[iu].t, m[iff].t, m[ih].t, target.t, history);
            if side == "R" {
                ik_short.0 = ik_short.0.max(short);
            } else {
                ik_short.1 = ik_short.1.max(short);
            }
            let su = qfrom_to(sub(m[iff].t, m[iu].t), sub(elbow, m[iu].t));
            let pu = sd.parents[iu] as usize;
            local[iu].r = qnorm(qmul(qconj(m[pu].r), qmul(su, m[iu].r)));
            m = sd.fk(&local);
            let axis = norm(sub(wrist, m[iff].t));
            let sf = qfrom_to(sub(m[ih].t, m[iff].t), axis);
            let mut forearm = qmul(sf, m[iff].r);
            if p.weapon_grip {
                if let Some((prev_axis, prev_rotation)) = forearm_frame[hand] {
                    // Transport the previous wrist-facing roll along this frame's
                    // forearm axis before allowing the source roll to catch up.
                    let carried = qmul(qfrom_to(prev_axis, axis), prev_rotation);
                    let amount = (0.45 / qangle(carried, forearm).max(1e-5)).min(1.0);
                    let dot: f32 = carried.iter().zip(forearm).map(|(a, b)| a * b).sum();
                    let sign = if dot < 0.0 { -1.0 } else { 1.0 };
                    forearm = qnorm(std::array::from_fn(|i| carried[i] * (1.0 - amount) + forearm[i] * sign * amount));
                }
                forearm_frame[hand] = Some((axis, forearm));
            }
            local[iff].r = qnorm(qmul(qconj(m[iu].r), forearm));
            m = sd.fk(&local);
            local[ih].r = qnorm(qmul(qconj(m[iff].r), target.r));
            // twist helpers: upper-arm twist = upper arm (stock: identical locals); fore-arm
            // twist = rest * half of the hand's twist about the forearm axis (local x)
            let iut = sdi(&format!("Bip01 {side}UpArmTwist"))?;
            if sd.parents[iut] == sd.parents[iu] {
                local[iut].r = local[iu].r;
            }
            let it = sdi(&format!("Bip01 {side} ForeTwist"))?;
            if sd.parents[it] == iff as i32 {
                let rel = if p.weapon_grip { qmul(local[ih].r, qconj(sd.rest[ih].r)) } else { local[ih].r };
                let tw = qnorm([rel[0], 0.0, 0.0, rel[3]]);
                let half = qnorm([tw[0], 0.0, 0.0, tw[3] + 1.0]);
                local[it].r = qnorm(qmul(sd.rest[it].r, half));
            }
            m = sd.fk(&local);
        }
        // prop bones: rest translation, identity rotation (every stock body clip does this)
        local[i_rprop] = if p.source_grip {
            let hand = sd.parents[i_rprop] as usize;
            m[hand].inv().mul(&rig_root.mul(&grip_r))
        } else {
            rprop_local
        };
        local[i_lprop] = lprop_local;
        frames_local.push(local);
    }
    if is_loop_idle && nf >= 8 {
        // Close any residual loop seam smoothly over the final 15% of frames so idle loops seamlessly with zero skip.
        let tail = (nf / 6).clamp(4, 12);
        let first = frames_local[0].clone();
        for step in 1..=tail {
            let fi = nf - 1 - (tail - step);
            let u = step as f32 / tail as f32;
            let w = u * u * (3.0 - 2.0 * u); // smoothstep into frame 0
            for bi in 0..first.len() {
                let a = frames_local[fi][bi];
                let b = first[bi];
                let t = [
                    a.t[0] + (b.t[0] - a.t[0]) * w,
                    a.t[1] + (b.t[1] - a.t[1]) * w,
                    a.t[2] + (b.t[2] - a.t[2]) * w,
                ];
                let d: f32 = a.r.iter().zip(b.r).map(|(x, y)| x * y).sum();
                let s = if d < 0.0 { -1.0 } else { 1.0 };
                let r = qnorm([
                    a.r[0] * (1.0 - w) + b.r[0] * s * w,
                    a.r[1] * (1.0 - w) + b.r[1] * s * w,
                    a.r[2] * (1.0 - w) + b.r[2] * s * w,
                    a.r[3] * (1.0 - w) + b.r[3] * s * w,
                ]);
                frames_local[fi][bi] = Xf { t, r };
            }
        }
        frames_local[nf - 1] = first;
    }
    rep.p(format!("IK: right hand short of its target by up to {:.3} m, left by up to {:.3} m (0 = always reached)", ik_short.0, ik_short.1));

    // --- encode character clip --------------------------------------------------------------------
    let present: Vec<[bool; 3]> = tracks.iter().map(|&b| {
        let n = sd.names[b as usize].as_str();
        if n == "Bip01" || HELPERS.contains(&n) || (p.source_grip && b as usize == i_rprop) {
            [true; 3]
        } else {
            [false; 3]
        }
    }).collect();
    let blocks = make_blocks(nf, |f, ti| {
        let l = frames_local[f][tracks[ti] as usize];
        (l.t, l.r, None)
    }, &present, tracks.len());
    let enc = EncClip {
        name: p.clip_name.clone(),
        duration: out_dur,
        frame_duration: fd,
        num_frames: nf as u32,
        track_to_bone: tracks.clone(),
        blocks,
        ref_frame: Some(vec![[0.0; 4]; nf]), // in place, like SMG_Stand_Reload (|motion| < 2e-5 m)
        skeleton_name: None,
        blend_hint: 0,
    };
    let char_chunk = anim_write::encode(&enc)?;

    if p.pose_only {
        let expected = norm(barrel_h(stock_gun0.r));
        let actual = norm(barrel_h(gun_world[0].r));
        rep.p(format!("reference barrel yaw error: {:.2} deg", dot(expected, actual).clamp(-1.0, 1.0).acos().to_degrees()));
        let uid = sd_data::hash::hash32_upper(&p.clip_name);
        let stock = crate::stockres::load(&p.game)?;
        if stock.check(CHUNK_ANIMATION, uid).0 {
            return Err(format!("pose clip {} collides with a stock animation", p.clip_name));
        }
        let file_uid = bigfile::path_uid(&p.file);
        if sd_data::bigfile::ARCHIVES.iter().any(|a|
            BigFile::open(p.game.join(a)).is_ok_and(|b| b.find(file_uid).is_some())) {
            return Err(format!("pose file {} collides with a stock archive entry", p.file));
        }
        let out = p.out_dir.join(p.file.replace('\\', "/"));
        std::fs::create_dir_all(out.parent().unwrap()).map_err(|e| e.to_string())?;
        std::fs::write(&out, &char_chunk).map_err(|e| e.to_string())?;
        let chunks = sd_data::chunk::walk(&char_chunk).map_err(|e| format!("pose readback: {e:?}"))?;
        if chunks.len() != 1 || chunks[0].resource_uid() != Some(uid) {
            return Err(format!("pose clip {} did not survive readback", p.clip_name));
        }
        rep.p(format!("POSE VERIFY PASSED: {} ({} frames)", out.display(), nf));
        if let Some(report) = &p.report {
            std::fs::write(report, rep.lines.join("\n")).map_err(|e| e.to_string())?;
        }
        return Ok(());
    }

    // --- object clips (MP40001 tracks -> bones 0..3 = _00, _A, Bolt_A, Clip_A, as stock) -----------
    if g_bolt != 2 || g_clip != 3 {
        return Err(format!("gun rig bone order differs from SMG45001 (Bolt_A {g_bolt}, Clip_A {g_clip})"));
    }
    let obj_tracks: Vec<i16> = vec![0, 1, 2, 3];
    let bolt_rest = gun.rest[g_bolt].t;
    let clip_rest = gun.rest[g_clip].t;
    let (t_out, t_in) = (p.mag_out, p.mag_in);
    // reload: the magazine slides 12 cm down out of the well over 0.1 s from t_out, is hidden
    // (scale 0.1 inside the receiver, exactly how stock SMG_Reload_Object hides Clip_A 0.17 ..
    // 0.97 s) while the hand-held magazine prop
    // (SpawnTrack) shows, and slides back in over the 0.1 s before t_in. Bolt stays: the
    // Saboteur MP40 reload has no cocking motion.
    let drop = 0.12f32;
    let mut clip_pos = Vec::with_capacity(nf);
    let mut clip_scale = Vec::with_capacity(nf);
    for f in 0..nf {
        let t = f as f32 * fd;
        let (off, vis) = if t < t_out {
            (0.0, 1.0)
        } else if t < t_out + 0.1 {
            ((t - t_out) / 0.1 * drop, 1.0)
        } else if t < t_in - 0.1 {
            (f32::NAN, 0.1)
        } else if t < t_in {
            ((t_in - t) / 0.1 * drop, 1.0)
        } else {
            (0.0, 1.0)
        };
        // hidden like stock SMG_Reload_Object: scale 0.1 parked inside the receiver
        clip_pos.push(if off.is_nan() { [clip_rest[0], -0.121, 0.040] } else { [clip_rest[0], clip_rest[1], clip_rest[2] - off] });
        clip_scale.push([vis; 3]);
    }
    let obj_present = vec![[false; 3], [false; 3], [false; 3], [false, true, true]];
    let obj_blocks = make_blocks(nf, |f, ti| match ti {
        3 => (clip_pos[f], [0.0, 0.0, 0.0, 1.0], Some(clip_scale[f])),
        _ => ([0.0; 3], [0.0, 0.0, 0.0, 1.0], None),
    }, &obj_present, 4);
    let obj_reload = EncClip { name: p.obj_reload_name.clone(), duration: out_dur, frame_duration: fd, num_frames: nf as u32, track_to_bone: obj_tracks.clone(), blocks: obj_blocks, ref_frame: None, skeleton_name: None, blend_hint: 0 };
    // fire: open-bolt cycle, Bolt_A (cocking handle) travels `fire_travel` toward the stock
    // (+Y of the rig; the stock SMG_Fire_Object moves +y too) and returns
    let fire_nf = ((p.fire_duration / fd).round() as usize).max(2) + 1;
    let fire_dur = (fire_nf - 1) as f32 * fd;
    let pk = (((fire_nf - 1) as f32 * 0.35).round() as usize).max(1);
    let bolt_path: Vec<V3> = (0..fire_nf).map(|f| {
        // fast back (to frame pk), slower return
        let k = if f <= pk { f as f32 / pk as f32 } else { 1.0 - (f - pk) as f32 / (fire_nf - 1 - pk) as f32 };
        [bolt_rest[0], bolt_rest[1] + p.fire_travel * k.clamp(0.0, 1.0), bolt_rest[2]]
    }).collect();
    let fire_present = vec![[false; 3], [false; 3], [false, true, false], [false; 3]];
    let fire_blocks = make_blocks(fire_nf, |f, ti| match ti {
        2 => (bolt_path[f], [0.0, 0.0, 0.0, 1.0], None),
        _ => ([0.0; 3], [0.0, 0.0, 0.0, 1.0], None),
    }, &fire_present, 4);
    let obj_fire = EncClip { name: p.obj_fire_name.clone(), duration: fire_dur, frame_duration: fd, num_frames: fire_nf as u32, track_to_bone: obj_tracks, blocks: fire_blocks, ref_frame: None, skeleton_name: None, blend_hint: 0 };
    let reload_chunk = anim_write::encode(&obj_reload)?;
    let fire_chunk = anim_write::encode(&obj_fire)?;

    // --- file + uid checks --------------------------------------------------------------------------
    let mut file = Vec::new();
    for ch in [&char_chunk, &reload_chunk, &fire_chunk] {
        file.extend(ch);
    }
    let file_uid = bigfile::path_uid(&p.file);
    let stock = crate::stockres::load(&p.game)?;
    let mut bad = 0;
    for n in [&p.clip_name, &p.obj_reload_name, &p.obj_fire_name] {
        let u = sd_data::hash::hash32_upper(n);
        let (same, any) = stock.check(CHUNK_ANIMATION, u);
        if same {
            rep.p(format!("REFUSED clip {n}: AnimationResource uid {u:08X} exists in stock"));
            bad += 1;
        } else if let Some((t, a)) = any {
            rep.p(format!("note clip {n} uid {u:08X} equals a stock resource of type {t:08X} in {a} (other type)"));
        } else {
            rep.p(format!("ok   clip {n}: resource uid {u:08X} not in any stock archive"));
        }
    }
    for a in sd_data::bigfile::ARCHIVES {
        if let Ok(b) = BigFile::open(p.game.join(a)) {
            if b.find(file_uid).is_some() {
                rep.p(format!("REFUSED file {}: uid {file_uid:08X} exists in stock {a}", p.file));
                bad += 1;
            }
        }
    }
    if bad > 0 {
        return Err("uid collision with stock (mods may only add)".into());
    }
    rep.p(format!("ok   file {} uid {file_uid:08X} not in any stock archive", p.file));
    let out = p.out_dir.join(p.file.replace('\\', "/"));
    std::fs::create_dir_all(out.parent().unwrap()).map_err(|e| e.to_string())?;
    std::fs::write(&out, &file).map_err(|e| e.to_string())?;
    rep.p(format!("wrote {} ({} bytes = {} + {} + {} byte AnimationResource chunks)", out.display(), file.len(), char_chunk.len(), reload_chunk.len(), fire_chunk.len()));

    // --- validation -------------------------------------------------------------------------------
    // the source's own largest per-output-frame model-space step over the mapped bones
    let mut src_step = (0f32, String::new());
    let st = |f: usize| sab.pose_at(p.warp.as_ref().map(|w| unwarp(w, f as f32 * fd)).unwrap_or(f as f32 * fd) / sab.frame_duration);
    let mut prev = st(0);
    for f in 1..nf {
        let cur = st(f);
        for bi in 0..sd.names.len() {
            if let Some(si) = map[bi] {
                let d = qangle(cur[si].r, prev[si].r);
                if d > src_step.0 {
                    src_step = (d, sab.skel.names[si].clone());
                }
            }
        }
        prev = cur;
    }
    let v = validate(&mut rep, &file, &sd, &refc, &frames_local, &tracks, nf, out_dur, &p.clip_name, &gun, &gun_ms, g_grip_r, i_rprop, i_lprop, &gun_world, well, t_out, t_in, p.fire_travel, src_step);
    // stock reference timeline: SMG_Stand_Reload left hand vs the SMG45001 well, and
    // SMG_Reload_Object Clip_A / Bolt_A (what the SMG45 node plays on character and gun)
    if let Ok(obj) = stock_clip(&p.game, "SMG_Reload_Object", 0x7B2E_CCDE) {
        rep.p("stock timeline (SMG_Stand_Reload Bip01 L Prop to Magazine_Pos; SMG_Reload_Object Clip_A pos/scale, Bolt_A y):".into());
        let mut t = 0.0;
        while t <= refc.anim.duration.max(obj.anim.duration) + 1e-4 {
            let ms = sd.fk(&sample_on(&sd, &refc.anim, &refc.bind.track_to_bone, &refc.present, t.min(refc.anim.duration)));
            let g = ms[i_rprop].mul(&grip_r.inv());
            let d = len(sub(g.inv().mul(&ms[i_lprop]).t, well));
            let o = obj.anim.sample(t.min(obj.anim.duration));
            rep.p(format!("  t {:.2}: lhand to well {:.3} m | Clip_A ({:+.3},{:+.3},{:+.3}) scale {:.2} | Bolt_A y {:+.4}", t, d, o[3].0[0], o[3].0[1], o[3].0[2], o[3].2[0], o[2].0[1]));
            t += 0.0667;
        }
    }
    rep.p("source timeline (Saboteur bone_attach_lhand in MP40001 rig space; Magazine_Pos at the well):".into());
    for f in 0..sab.frames {
        let sm = sab.pose(f);
        let g = sm[s_attach_r];
        let la = glb_to_rig.mul(&g.inv().mul(&sm[s_attach_l])).t;
        let ev: Vec<String> = sab.events.iter().filter(|e| e.0 as usize == f).map(|e| format!("event {:08X}", e.1)).collect();
        let to = p.warp.as_ref().map(|w| warp_fwd(w, f as f32 * sab.frame_duration)).unwrap_or(f as f32 * sab.frame_duration);
        rep.p(format!("  src {:.3} s (out {:.3} s): lhand ({:+.3},{:+.3},{:+.3}) to well {:.3} m {}", f as f32 * sab.frame_duration, to, la[0], la[1], la[2], len(sub(la, well)), ev.join(" ")));
    }
    if let Some(r) = &p.report {
        std::fs::write(r, rep.lines.join("\n") + "\n").map_err(|e| e.to_string())?;
        println!("report -> {}", r.display());
    }
    v
}

/// Spline blocks (<= 256 frames each, consecutive blocks share their boundary frame).
pub(crate) fn make_blocks(nf: usize, val: impl Fn(usize, usize) -> (V3, Q, Option<V3>), present: &[[bool; 3]], ntr: usize) -> Vec<Vec<EncTrack>> {
    let per = (anim_write::MAX_FRAMES_PER_BLOCK - 1) as usize;
    let mut blocks = Vec::new();
    let mut start = 0;
    loop {
        let end = (start + per).min(nf - 1);
        let mut b = Vec::with_capacity(ntr);
        for ti in 0..ntr {
            let vals: Vec<(V3, Q, Option<V3>)> = (start..=end).map(|f| val(f, ti)).collect();
            let pos: Vec<V3> = vals.iter().map(|v| v.0).collect();
            let rot: Vec<Q> = vals.iter().map(|v| v.1).collect();
            let pos_ch = if present[ti].iter().any(|&x| x) { VecChan::from_frames(&pos, present[ti]) } else { VecChan::identity() };
            let scale_ch = match vals[0].2 {
                Some(_) => {
                    let s: Vec<V3> = vals.iter().map(|v| v.2.unwrap()).collect();
                    let mut ch = VecChan::from_frames(&s, [true; 3]);
                    for k in 0..3 {
                        if ch.comps[k] == Comp::Static(1.0) {
                            ch.comps[k] = Comp::Identity;
                        }
                    }
                    if !ch.comps.iter().any(|c| matches!(c, Comp::Dyn(_))) {
                        ch.knots.clear();
                    }
                    ch
                }
                None => VecChan::identity(),
            };
            b.push(EncTrack { pos: pos_ch, rot: RotChan::from_frames(&rot), scale: scale_ch });
        }
        blocks.push(b);
        if end >= nf - 1 {
            break;
        }
        start = end;
    }
    blocks
}

#[allow(clippy::too_many_arguments)]
fn validate(
    rep: &mut Report,
    file: &[u8],
    sd: &Skel,
    refc: &StockClip,
    want: &[Vec<Xf>],
    tracks: &[i16],
    nf: usize,
    dur: f32,
    name: &str,
    gun: &Skel,
    gun_ms: &[Xf],
    g_grip_r: usize,
    i_rprop: usize,
    i_lprop: usize,
    gun_world: &[Xf],
    well: V3,
    t_out: f32,
    t_in: f32,
    fire_travel: f32,
    src_step: (f32, String),
) -> Result<(), String> {
    let cs = chunk::walk(file).map_err(|e| format!("read-back chunk walk: {e:?}"))?;
    let mut ok = true;
    let mut check = |rep: &mut Report, c: bool, s: String| {
        rep.p(format!("{} {s}", if c { "ok  " } else { "FAIL" }));
        ok &= c;
    };
    check(rep, cs.len() == 3 && cs.iter().all(|c| c.offset % 16 == 0), format!("read-back: {} chunks, 16-aligned (want 3 AnimationResources)", cs.len()));
    let mut decoded: HashMap<String, (SplineAnim, Binding, Vec<[bool; 3]>)> = HashMap::new();
    for c in &cs {
        let r = AnimRes::parse(c)?.ok_or("not an AnimationResource")?;
        check(rep, r.name_uid == sd_data::hash::hash32_upper(&r.name) && r.offset == 0x70, format!("{}: resource uid {:08X} = hash32_upper(name), packfile at payload +0x70", r.name, r.name_uid));
        let a = SplineAnim::read(&r.pf, r.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("spline")?)?;
        let b = Binding::read(&r.pf, r.pf.find_objects("hkaAnimationBinding").next().ok_or("binding")?);
        let rm = r.pf.find_objects("hkaDefaultAnimatedReferenceFrame").next().and_then(|o| RootMotion::read(&r.pf, o));
        rep.p(format!("     {}: {:.4} s, {} frames, {} tracks, {} block(s), rotation quantization {:?}, skeleton name '{}', root motion {}", r.name, a.duration, a.num_frames, a.num_tracks, a.blocks.len(), a.rot_quant, b.skeleton_name, rm.map(|m| format!("{} samples", m.samples.len())).unwrap_or("none".into())));
        let pr = a.pos_present();
        decoded.insert(r.name.clone(), (a, b, pr));
    }
    let (a, b, pr) = decoded.get(name).ok_or("character clip missing on read-back")?;
    check(rep, a.num_tracks == refc.anim.num_tracks && b.track_to_bone == refc.bind.track_to_bone, format!("character clip: {} tracks, track->bone binding identical to stock SMG_Stand_Reload", a.num_tracks));
    check(rep, (a.duration - dur).abs() < 1e-5 && a.num_frames as usize == nf, format!("duration {:.4} s / {} frames as written", a.duration, a.num_frames));
    let covered: Vec<&str> = b.track_to_bone.iter().map(|&i| sd.names[i as usize].as_str()).collect();
    let body = ["Bip01 Pelvis", "Bip01 Spine", "Bip01 Head", "Bip01 L Hand", "Bip01 R Hand", "Bip01 L Foot", "Bip01 R Foot", "Bip01 R Prop", "Bip01 L Prop"];
    check(rep, body.iter().all(|n| covered.contains(n)), format!("bone coverage: {} BasicMale bones (all body, finger, twist, prop and helper bones of the stock clip)", covered.len()));
    let (mut ep, mut eq) = (0f32, 0f32);
    for f in 0..nf {
        let l = sample_on(sd, a, &b.track_to_bone, pr, f as f32 * a.frame_duration);
        for &bi in tracks {
            let bi = bi as usize;
            ep = ep.max(len(sub(l[bi].t, want[f][bi].t)));
            eq = eq.max(qangle(l[bi].r, want[f][bi].r));
        }
    }
    check(rep, ep < 1e-3 && eq < 3e-3, format!("decoded (sd-data) vs intended pose, every frame and track: max translation error {:.2e} m, max rotation error {:.2e} rad", ep, eq));
    // continuity: largest model-space rotation step between consecutive frames (flips / IK pops)
    let mut step = (0f32, String::new(), 0f32);
    let mut prev = sd.fk(&sample_on(sd, a, &b.track_to_bone, pr, 0.0));
    for f in 1..nf {
        let cur = sd.fk(&sample_on(sd, a, &b.track_to_bone, pr, f as f32 * a.frame_duration));
        for &bi in tracks {
            let bi = bi as usize;
            let d = qangle(cur[bi].r, prev[bi].r);
            if d > step.0 {
                step = (d, sd.names[bi].clone(), f as f32 * a.frame_duration);
            }
        }
        prev = cur;
    }
    check(rep, step.0 <= src_step.0 + 0.2, format!("continuity: largest per-frame (1/30 s) model-space rotation step {:.1} deg ({} at {:.2} s); the source itself steps {:.1} deg ({}, 15 fps finger snaps)", step.0.to_degrees(), step.1, step.2, src_step.0.to_degrees(), src_step.1));
    let ours0 = sd.fk(&sample_on(sd, a, &b.track_to_bone, pr, 0.0));
    let ref0 = sd.fk(&sample_on(sd, &refc.anim, &refc.bind.track_to_bone, &refc.present, 0.0));
    rep.p("frame-0 pose vs stock SMG_Stand_Reload frame 0 (model space, positions relative to Bip01):".into());
    let (root_o, root_r) = (ours0[0].t, ref0[0].t);
    let mut worst = (String::new(), 0f32);
    for n in ["Bip01 Pelvis", "Bip01 Spine2", "Bip01 Head", "Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 L Hand", "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 R Hand", "Bip01 R Prop", "Bip01 L Prop", "Bip01 L Foot", "Bip01 R Foot"] {
        let i = sd.idx(n).unwrap();
        let dp = len(sub(sub(ours0[i].t, root_o), sub(ref0[i].t, root_r)));
        let da = qangle(ours0[i].r, ref0[i].r).to_degrees();
        if dp > worst.1 && !n.contains("Foot") {
            worst = (n.to_string(), dp);
        }
        let r3 = |v: V3| v.map(|x| (x * 1000.0).round() / 1000.0);
        rep.p(format!("     {n:18} position diff {:.3} m, orientation diff {:5.1} deg  (ours {:?} stock {:?})", dp, da, r3(sub(ours0[i].t, root_o)), r3(sub(ref0[i].t, root_r))));
    }
    let gun_of = |ms: &[Xf]| ms[i_rprop].mul(&gun_ms[g_grip_r].inv());
    let (go, gr) = (gun_of(&ours0), gun_of(&ref0));
    let barrel = |g: &Xf| qrot(g.r, [0.0, -1.0, 0.0]);
    let ang = dot(barrel(&go), barrel(&gr)).clamp(-1.0, 1.0).acos().to_degrees();
    let wsd = |g: &Xf| g.mul(&Xf { t: well, r: [0.0, 0.0, 0.0, 1.0] }).t;
    rep.p(format!("     gun (MP40001 root via R Prop / Grip R Hand): barrel direction diff {:.1} deg, magazine well offset diff {:.3} m; left hand to well: ours {:.3} m, stock {:.3} m", ang, len(sub(sub(wsd(&go), root_o), sub(wsd(&gr), root_r))), len(sub(ours0[i_lprop].t, wsd(&go))), len(sub(ref0[i_lprop].t, wsd(&gr)))));
    // torso/shoulders must agree (catches axis / basis / hierarchy mistakes); the hands are
    // reported only: the Saboteur reload starts from a low-ready hold (gun at the hip), the SD
    // one from the chest-high SMG stance, and the engine's 0.27 s blend-in bridges the two.
    let torso = ["Bip01 Spine2", "Bip01 Head", "Bip01 L UpperArm", "Bip01 R UpperArm"];
    let tw = torso.iter().map(|n| { let i = sd.idx(n).unwrap(); (n, len(sub(sub(ours0[i].t, root_o), sub(ref0[i].t, root_r)))) }).fold(("", 0f32), |a, (n, d)| if d > a.1 { (n, d) } else { a });
    check(rep, ang < 35.0 && tw.1 < 0.25, format!("frame-0 sanity: barrel within 35 deg of the stock SMG reload start ({:.1}), torso and shoulders within 0.25 m (worst {} {:.3} m); hands differ by stance (worst {} {:.3} m, see above)", ang, tw.0, tw.1, worst.0, worst.1));
    let mut grip_err = 0f32;
    let mut lmin = (f32::MAX, 0f32);
    for f in 0..nf {
        let ms = sd.fk(&sample_on(sd, a, &b.track_to_bone, pr, f as f32 * a.frame_duration));
        grip_err = grip_err.max(len(sub(ms[i_rprop].t, gun_world[f].mul(&gun_ms[g_grip_r]).t)));
        let d = len(sub(gun_world[f].inv().mul(&ms[i_lprop]).t, well));
        if d < lmin.0 {
            lmin = (d, f as f32 * a.frame_duration);
        }
    }
    check(rep, grip_err < 0.02, format!("right hand: Bip01 R Prop on the gun's Grip R Hand every frame (max {:.3} m)", grip_err));
    rep.p(format!("     left hand (Bip01 L Prop) closest to Magazine_Pos: {:.3} m at {:.2} s; gun magazine out {:.2} s, hidden {:.2} .. {:.2} s, in {:.2} s", lmin.0, lmin.1, t_out, t_out + 0.1, t_in - 0.1, t_in));
    if let Some((oa, ob, opr)) = decoded.values().find(|v| v.1.track_to_bone.len() == 4 && (v.0.duration - dur).abs() < 1e-4) {
        let (mut zmin, mut hidden) = (f32::MAX, 0);
        for f in 0..oa.num_frames {
            let s = oa.sample(f as f32 * oa.frame_duration);
            zmin = zmin.min(s[3].0[2]);
            if s[3].2[0] < 0.5 && s[3].2[0] > 0.05 {
                hidden += 1;
            }
        }
        check(rep, ob.track_to_bone == vec![0, 1, 2, 3] && ob.skeleton_name.is_empty() && opr[3] == [false, true, true], format!("reload object clip: 4 tracks -> MP40001 bones 0..3, no skeleton name (like stock), {:.3} s, Clip_A z down to {:.3} (bind {:.3}), hidden {} frames", oa.duration, zmin, gun.rest[3].t[2], hidden));
    }
    if let Some((fa, fb, _)) = decoded.values().find(|v| v.1.track_to_bone.len() == 4 && v.0.duration < 0.5) {
        let mut ymax = f32::MIN;
        for f in 0..fa.num_frames {
            ymax = ymax.max(fa.sample(f as f32 * fa.frame_duration)[2].0[1]);
        }
        let travel = ymax - gun.rest[2].t[1];
        check(rep, fb.track_to_bone == vec![0, 1, 2, 3] && (travel - fire_travel).abs() < 0.002, format!("fire object clip: {:.3} s, Bolt_A travel {:.3} m along +Y (bind y {:.4}; stock SMG_Fire_Object 0.068 m)", fa.duration, travel, gun.rest[2].t[1]));
    }
    rep.p(format!("ANIM_RETARGET_VERIFY {}", if ok { "PASSED" } else { "FAILED" }));
    if ok { Ok(()) } else { Err("validation failed".into()) }
}

// ---------------------------------------------------------------------------------------------
// roundtrip (writer check)
// ---------------------------------------------------------------------------------------------
pub static MAX_ERR: std::sync::Mutex<(f32, f32)> = std::sync::Mutex::new((0.0, 0.0));
pub static VALUE_DIFFS: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);

/// Re-encode one stock chunk; returns (identical, first diff offset, diff bytes, len a, len b).
pub fn roundtrip_chunk(c: &chunk::Chunk, stock_bytes: &[u8]) -> Result<(bool, Option<usize>, usize, usize, usize), String> {
    let ar = AnimRes::parse(c)?.ok_or("not an animation")?;
    let pf = &ar.pf;
    let o = pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("no spline")?;
    let a = SplineAnim::read(pf, o)?;
    let b = Binding::read(pf, pf.find_objects("hkaAnimationBinding").next().ok_or("no binding")?);
    let rf = pf.find_objects("hkaDefaultAnimatedReferenceFrame").next().and_then(|r| RootMotion::read(pf, r)).map(|r| r.samples);
    let enc = anim_write::enc_from_stock(&a, &b, &ar.name, rf);
    let ours = anim_write::encode(&enc)?;
    anim_write::MASK_VALUES.store(true, std::sync::atomic::Ordering::Relaxed);
    let masked = anim_write::encode(&enc);
    anim_write::MASK_VALUES.store(false, std::sync::atomic::Ordering::Relaxed);
    let masked = masked?;
    let n = ours.len().min(stock_bytes.len());
    // structure diffs = differences outside the requantized 16-bit vector payload
    let diffs: Vec<usize> = (0..n).filter(|&i| ours[i] != stock_bytes[i] && masked[i] == ours[i]).collect();
    let value_diffs = (0..n).filter(|&i| ours[i] != stock_bytes[i] && masked[i] != ours[i]).count();
    VALUE_DIFFS.fetch_add(value_diffs, std::sync::atomic::Ordering::Relaxed);
    let cs = chunk::walk(&ours).map_err(|e| format!("{e:?}"))?;
    let our = AnimRes::parse(&cs[0])?.ok_or("re-read")?;
    let oa = SplineAnim::read(&our.pf, our.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("re-read spline")?)?;
    let (mut ep, mut eq) = (0f32, 0f32);
    for f in 0..a.num_frames {
        let t = f as f32 * a.frame_duration;
        for (x, y) in a.sample(t).iter().zip(oa.sample(t).iter()) {
            for k in 0..3 {
                ep = ep.max((x.0[k] - y.0[k]).abs()).max((x.2[k] - y.2[k]).abs());
            }
            eq = eq.max(qangle(x.1, y.1));
        }
    }
    {
        let mut m = MAX_ERR.lock().unwrap();
        m.0 = m.0.max(ep);
        m.1 = m.1.max(eq);
    }
    if std::env::var("SDANIM_DIFF").is_ok() {
        for &i in diffs.iter().take(40) {
            println!("  diff @{i:#x}: stock {:02X} ours {:02X}  ctx stock {:02X?} ours {:02X?}", stock_bytes[i], ours[i], &stock_bytes[i.saturating_sub(4)..(i + 6).min(n)], &ours[i.saturating_sub(4)..(i + 6).min(n)]);
        }
    }
    Ok((diffs.is_empty() && ours.len() == stock_bytes.len(), diffs.first().copied(), diffs.len(), stock_bytes.len(), ours.len()))
}

pub fn roundtrip(args: &[String], dg: &str) -> Result<(), String> {
    let pos = positional(args);
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    if args.iter().any(|a| a == "--all") {
        let b = BigFile::open(game.join("Animation")).map_err(|e| e.to_string())?;
        let (mut same, mut total, mut fail, mut same_len) = (0, 0, 0, 0);
        let mut examples = Vec::new();
        let mut hist: std::collections::BTreeMap<&str, usize> = Default::default();
        for e in &b.entries {
            let Ok(d) = b.read(e) else { continue };
            let Ok(cs) = chunk::walk(&d) else { continue };
            for c in &cs {
                if c.uid != CHUNK_ANIMATION {
                    continue;
                }
                let bytes = &d[c.offset..c.offset + 16 + c.chunk_size as usize];
                total += 1;
                match roundtrip_chunk(c, bytes) {
                    Ok((ident, first, nd, la, lb)) => {
                        if la == lb {
                            same_len += 1;
                        }
                        if ident {
                            same += 1;
                        } else {
                            *hist.entry(if la != lb { "length differs" } else if nd <= 2 { "1-2" } else if nd <= 8 { "3-8" } else if nd <= 64 { "9-64" } else { ">64" }).or_insert(0usize) += 1;
                            if examples.len() < 6 && nd > 8 {
                                examples.push(format!("{} (file {:08X}): {nd} structure bytes differ, first @{first:x?}, len stock {la:#x} ours {lb:#x}", c.resource_name().unwrap_or("?"), e.uid));
                            }
                        }
                    }
                    Err(x) => {
                        fail += 1;
                        if examples.len() < 6 {
                            examples.push(format!("{}: {x}", c.resource_name().unwrap_or("?")));
                        }
                    }
                }
            }
        }
        let m = MAX_ERR.lock().unwrap();
        println!("roundtrip: {same}/{total} stock AnimationResource chunks re-encode with every structure byte identical; {same_len}/{total} same length; {fail} not re-encodable");
        println!("  non-identical, by number of differing structure bytes: {hist:?}; requantized 16-bit value bytes differing in total: {}", VALUE_DIFFS.load(std::sync::atomic::Ordering::Relaxed));
        println!("  numeric: max |pos/scale| error {:.3e}, max rotation error {:.3e} rad over every frame of every clip (our bytes decoded vs stock decoded)", m.0, m.1);
        for x in examples {
            println!("  {x}");
        }
        return Ok(());
    }
    let name = pos.first().ok_or("roundtrip: <clip name> | --all")?;
    let hint = arg(args, "--file").and_then(|s| u32::from_str_radix(&s, 16).ok());
    let f = find_clip(&game, "Animation", name, hint)?;
    let cs = chunk::walk(&f.data).map_err(|e| format!("{e:?}"))?;
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).unwrap();
    let bytes = &f.data[c.offset..c.offset + 16 + c.chunk_size as usize];
    let r = roundtrip_chunk(c, bytes)?;
    let m = MAX_ERR.lock().unwrap();
    println!("{name}: structure identical {}, structure diff bytes {} (first {:x?}), length stock {:#x} ours {:#x}", r.0, r.2, r.1, r.3, r.4);
    println!("{name}: requantized 16-bit value bytes differing {}; decoded max pos error {:.3e} m, max rot error {:.3e} rad", VALUE_DIFFS.load(std::sync::atomic::Ordering::Relaxed), m.0, m.1);
    Ok(())
}
