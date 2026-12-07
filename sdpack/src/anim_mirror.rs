//! `anim-mirror`: left/right mirrored copies of stock clips (left-hand-drive vehicles).
//!
//!   sdanim anim-mirror --list mods\citroen\lhd_clips.txt --suffix _LHD
//!         --file Data\Mods\Citroen\Citroen_LHD_Anims.bin --out mods\citroen\src [--report f]
//!   sdanim anim-mirror --object Car_Drive_In_Object,Car_Drive_Out_Object,... --swap 1:3
//!         --file Data\Mods\Kubel\Kubel_LHD_DoorObjects.bin --out <src> [--suffix _LHD]
//!
//! Mirror plane: the clip frame's XZ plane (y -> -y). Car clips are authored in the sync bone's
//! frame: +X forward, +Y left, Z up [N specs/VEHICLE.md; root-motion forward (1,0,0) in every
//! clip], so y is the lateral axis. Reflection R: t -> (x, -y, z); rotation q -> (-x, y, -z, w).
//!
//! Character clips (BasicMale binding): per frame the stock pose is evaluated in model space
//! (identity position components from the rig reference pose, the UFG rule) and
//!     rot'(b) = R . (M(p) . Rest(p)^-1) . S . Rest(b) = conjR(M(p) . Rest(p)^-1) . Rz(180) . Rest(b)
//! with p = the left/right partner of bone b (itself for centre bones), Rest the model-space
//! reference pose and S: x -> -x the rig's own symmetry (the reference pose faces -Y, so it is
//! symmetric about x = 0, not y = 0): this maps every bone's local axis convention onto its
//! partner's. Positions: t'(b) = R t(p). New locals = parent'^-1 . M'(b);
//! tracks keep the stock binding order (track of b now carries the mirrored partner); position
//! components are written where the bone or its partner had them. Root motion samples:
//! (x, -y, z, -yaw). Mirroring twice gives the input back (checked per clip, see validation).
//! Additive clips (blend hint != 0) are mirrored on their locals (R . q . R, swap) instead.
//!
//! Object clips (car rig, no skeleton name, tracks = car bones 0..7): the two tracks of `--swap
//! a:b` (front doors: 1 = M_DoorL01, 3 = M_DoorR01) exchange their data, each reflected; all other
//! tracks are copied unchanged (their positions are absolute and side-specific).
//!
//! Event tracks (audio, footsteps) live in the bank entry (SkeletalAnimation), not in the
//! AnimationResource; the loader's clip swap reuses the stock entry's events.

use crate::anim_res::{arg, basic_male};
use crate::anim_retarget::{len, make_blocks, qangle, qconj, qmul, qnorm, sample_on, sub, Skel, Xf, Q, V3};
use crate::anim_write::{self, EncClip};
use sd_data::anim::{AnimRes, CHUNK_ANIMATION};
use sd_data::bigfile::{self, BigFile};
use sd_data::chunk;
use sd_data::spline::{Binding, RootMotion, SplineAnim};
use std::collections::HashMap;
use std::path::{Path, PathBuf};

/// Unskinned alignment/helper frames of the biped (seat sync, facing, camera).
const HELPERS: [&str; 4] = ["Direction", "Sync01", "Balance", "CameraSync01"];

fn rq(q: Q) -> Q {
    [-q[0], q[1], -q[2], q[3]]
}
fn rt(t: V3) -> V3 {
    [t[0], -t[1], t[2]]
}
fn rx(x: &Xf) -> Xf {
    Xf { t: rt(x.t), r: rq(x.r) }
}
/// The rig-space reflection S: x -> -x (the reference pose's own symmetry plane).
fn sq(q: Q) -> Q {
    [q[0], -q[1], -q[2], q[3]]
}
fn stv(t: V3) -> V3 {
    [-t[0], t[1], t[2]]
}

/// Left/right partner by name (itself for centre bones).
fn partner_name(n: &str) -> Vec<String> {
    let pairs: [(&str, &str); 9] = [(" L ", " R "), (" LUp", " RUp"), ("_l_", "_r_"), ("_L_", "_R_"), ("Lft", "Rgt"), ("Left", "Right"), (" L", " R"), ("L ", "R "), ("l_", "r_")];
    let mut out = Vec::new();
    for (a, b) in pairs {
        if n.contains(a) {
            out.push(n.replacen(a, b, 1));
        }
        if n.contains(b) {
            out.push(n.replacen(b, a, 1));
        }
    }
    if let Some(rest) = n.strip_prefix("l_") {
        out.push(format!("r_{rest}"));
    }
    if let Some(rest) = n.strip_prefix("r_") {
        out.push(format!("l_{rest}"));
    }
    out
}

fn partners(sk: &Skel) -> Vec<usize> {
    (0..sk.names.len())
        .map(|i| partner_name(&sk.names[i]).iter().find_map(|c| sk.idx(c)).filter(|&j| j != i).unwrap_or(i))
        .collect()
}

/// Stock clip index: clip name (upper) -> (file uid) over Animation + AnimationNIS.
fn index_clips(game: &Path, want: &[String]) -> HashMap<String, (String, u32)> {
    let wanted: std::collections::HashSet<u32> = want.iter().map(|n| sd_data::hash::hash32_upper(n)).collect();
    let mut out = HashMap::new();
    for arc in ["Animation", "AnimationNIS"] {
        let Ok(b) = BigFile::open(game.join(arc)) else { continue };
        for e in &b.entries {
            let Ok(d) = b.read(e) else { continue };
            let Ok(cs) = chunk::walk(&d) else { continue };
            for c in &cs {
                if c.uid == CHUNK_ANIMATION {
                    if let Some(u) = c.resource_uid() {
                        if wanted.contains(&u) {
                            out.entry(format!("{u:08X}")).or_insert((arc.to_string(), e.uid));
                        }
                    }
                }
            }
        }
        if out.len() == wanted.len() {
            break;
        }
    }
    out
}

struct Stock {
    bytes_name: String,
    anim: SplineAnim,
    bind: Binding,
    present: Vec<[bool; 3]>,
    ref_frame: Option<Vec<[f32; 4]>>,
}

fn load_stock(game: &Path, arc: &str, file: u32, uid: u32) -> Result<Stock, String> {
    let b = BigFile::open(game.join(arc)).map_err(|e| e.to_string())?;
    let d = b.read(b.find(file).ok_or("file")?).map_err(|e| e.to_string())?;
    let cs = chunk::walk(&d).map_err(|e| format!("{e:?}"))?;
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_uid() == Some(uid)).ok_or("chunk")?;
    let ar = AnimRes::parse(c)?.ok_or("not an animation")?;
    let o = ar.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("not spline-compressed")?;
    let anim = SplineAnim::read(&ar.pf, o)?;
    let bind = Binding::read(&ar.pf, ar.pf.find_objects("hkaAnimationBinding").next().ok_or("binding")?);
    let ref_frame = ar.pf.find_objects("hkaDefaultAnimatedReferenceFrame").next().and_then(|r| RootMotion::read(&ar.pf, r)).map(|r| r.samples);
    let present = anim.pos_present();
    Ok(Stock { bytes_name: ar.name.clone(), anim, bind, present, ref_frame })
}

/// Mirrored local poses (one Vec<Xf> per frame over the whole skeleton) of a body clip.
/// `rig_plane`: mirror across the rig's x = 0 plane (S) instead of the clip frame's y = 0 (R):
/// used for partial clips that do not animate Bip01 (their unanimated ancestors sit in the
/// reference pose, which faces -Y, so "left/right" is the rig's X axis there).
fn mirror_body(sk: &Skel, part: &[usize], kfix: &[Q], rinv: &[Q], frames: &[Vec<Xf>], additive: bool, rig_plane: bool) -> Vec<Vec<Xf>> {
    let order = sk.order();
    let rest_m = sk.fk(&sk.rest);
    let helper: Vec<bool> = sk.names.iter().map(|n| HELPERS.contains(&n.as_str())).collect();
    frames
        .iter()
        .map(|loc| {
            if additive {
                return (0..sk.names.len()).map(|b| rx(&loc[part[b]])).collect();
            }
            let m = sk.fk(loc);
            let mut mm: Vec<Xf> = vec![Xf { t: [0.0; 3], r: [0.0, 0.0, 0.0, 1.0] }; sk.names.len()];
            let mut out = sk.rest.clone();
            for &b in &order {
                let p = part[b];
                let model = if helper[b] {
                    // alignment frames (no skin): the engine places the character by them
                    // (seat sync), so they get the plain reflected frame R.M.R, which keeps the
                    // character facing the seat frame's +X; the bone-axis correction below
                    // (R..S = Rz(180) . Rest) would turn the placed body 180 deg (in-game bug)
                    if rig_plane { Xf { t: stv(m[p].t), r: sq(m[p].r) } } else { Xf { t: rt(m[p].t), r: rq(m[p].r) } }
                } else if rig_plane {
                    Xf { t: stv(m[p].t), r: qnorm(qmul(sq(qmul(m[p].r, rinv[p])), rest_m[b].r)) }
                } else {
                    Xf { t: rt(m[p].t), r: qnorm(qmul(rq(qmul(m[p].r, rinv[p])), kfix[b])) }
                };
                let pi = sk.parents[b];
                let pm = if pi >= 0 { mm[pi as usize] } else { Xf { t: [0.0; 3], r: [0.0, 0.0, 0.0, 1.0] } };
                out[b] = pm.inv().mul(&model);
                mm[b] = model;
            }
            out
        })
        .collect()
}

fn sample_frames(sk: &Skel, a: &SplineAnim, tb: &[i16], pr: &[[bool; 3]]) -> Vec<Vec<Xf>> {
    (0..a.num_frames).map(|f| sample_on(sk, a, tb, pr, f as f32 * a.frame_duration)).collect()
}

pub fn cmd(args: &[String], dg: &str) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let suffix = arg(args, "--suffix").unwrap_or("_LHD".into());
    let file = arg(args, "--file").ok_or("anim-mirror: --file <game path of the output .bin>")?;
    let out_dir = PathBuf::from(arg(args, "--out").ok_or("anim-mirror: --out <mod src dir>")?);
    let report = arg(args, "--report").map(PathBuf::from);
    let object = arg(args, "--object");
    // Car object clips carry absolute donor positions for the doors, hood, trunk and wheel.
    let object_rig = arg(args, "--object-rig").map(|path| -> Result<_, String> {
        let bytes = std::fs::read(&path).map_err(|e| format!("{path}: {e}"))?;
        let chunks = chunk::walk(&bytes).map_err(|e| format!("{path}: {e:?}"))?;
        for c in &chunks {
            if let Some(rig) = sd_data::rig::Rig::parse(c)? {
                return Ok(rig.skeleton.ref_pose);
            }
        }
        Err(format!("{path}: no vehicle rig"))
    }).transpose()?;
    let mirror_door_swing = args.iter().any(|arg| arg == "--mirror-door-swing");
    let object_clip = object.is_some() || object_rig.is_some();
    let swap: Option<(usize, usize)> = arg(args, "--swap").map(|s| {
        let (a, b) = s.split_once(':').unwrap_or(("1", "3"));
        (a.trim().parse().unwrap_or(1), b.trim().parse().unwrap_or(3))
    });
    let names: Vec<String> = match (&object, arg(args, "--list")) {
        (Some(o), _) => o.split(',').map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).collect(),
        (None, Some(l)) => std::fs::read_to_string(&l).map_err(|e| format!("{l}: {e}"))?.lines().map(|s| s.trim().to_string()).filter(|s| !s.is_empty() && !s.starts_with(';')).collect(),
        _ => return Err("anim-mirror: --list <clips.txt> or --object <clip,clip,..>".into()),
    };
    let mut lines: Vec<String> = Vec::new();
    let mut say = |s: String| {
        println!("{s}");
        lines.push(s);
    };
    let tol_rot = arg(args, "--tol-rot").and_then(|s| s.parse().ok()).unwrap_or(0.01f32);
    let tol_pos = arg(args, "--tol-pos").and_then(|s| s.parse().ok()).unwrap_or(0.003f32);

    let rig = basic_male(&game)?;
    let sk = Skel::from_rig(&rig);
    let part = partners(&sk);
    let rest_m = sk.fk(&sk.rest);
    // The rig's own symmetry is S: x -> -x (reference pose faces -Y), the clip mirror is R: y -> -y.
    // Bone b's frame = S . frame(p) . F (F fixed by the rest pose), so the mirrored pose is
    //   rot'(b) = R . (M(p) . Rest(p)^-1) . S . Rest(b) = conjR(M(p) . Rest(p)^-1) . Rz(180) . Rest(b)
    // (R . S = rotation of 180 deg about Z). kfix(b) = Rz(180) . Rest(b); rinv(p) = Rest(p)^-1.
    let rz180: Q = [0.0, 0.0, 1.0, 0.0];
    let kfix: Vec<Q> = (0..sk.names.len()).map(|b| qnorm(qmul(rz180, rest_m[b].r))).collect();
    let rinv: Vec<Q> = (0..sk.names.len()).map(|b| qconj(rest_m[b].r)).collect();
    let st = |t: V3| [-t[0], t[1], t[2]];
    let asym: Vec<String> = (0..sk.names.len()).filter(|&b| part[b] != b && b < part[b]).filter(|&b| len(sub(st(rest_m[part[b]].t), rest_m[b].t)) > 0.005).map(|b| format!("{}<->{} {:.3} m", sk.names[b], sk.names[part[b]], len(sub(st(rest_m[part[b]].t), rest_m[b].t)))).collect();
    let npairs = (0..sk.names.len()).filter(|&b| part[b] > b).count();
    say(format!("BasicMale: {} bones, {} left/right pairs; reference pose asymmetric (x -> -x) beyond 5 mm: {}", sk.names.len(), npairs, if asym.is_empty() { "none".into() } else { asym.join(", ") }));

    let idx = index_clips(&game, &names);
    let stock = crate::stockres::load(&game)?;
    let mut file_bytes = Vec::new();
    let (mut ok, mut bad) = (0, 0);
    let mut worst = (0f32, 0f32, String::new());
    let mut lateral_warn = 0;
    let mut facing_worst = 0f32;
    for n in &names {
        let uid = sd_data::hash::hash32_upper(n);
        let new_name = format!("{n}{suffix}");
        let new_uid = sd_data::hash::hash32_upper(&new_name);
        let Some((arc, fuid)) = idx.get(&format!("{uid:08X}")).cloned() else {
            say(format!("FAIL {n}: not found in Animation/AnimationNIS"));
            bad += 1;
            continue;
        };
        let (same, _) = stock.check(CHUNK_ANIMATION, new_uid);
        if same {
            say(format!("FAIL {new_name}: uid {new_uid:08X} exists in stock"));
            bad += 1;
            continue;
        }
        let s = match load_stock(&game, &arc, fuid, uid) {
            Ok(s) => s,
            Err(e) => {
                say(format!("FAIL {n}: {e}"));
                bad += 1;
                continue;
            }
        };
        if s.anim.num_float_tracks > 0 {
            say(format!("FAIL {n}: {} float tracks (writer has none)", s.anim.num_float_tracks));
            bad += 1;
            continue;
        }
        let tb = s.bind.track_to_bone.clone();
        let nf = s.anim.num_frames as usize;
        let ntr = tb.len();
        let enc;
        let mut maxr = 0f32;
        let mut maxp = 0f32;
        if object_clip {
            // object clip: raw track samples, swap + reflect one pair
            let (sa, sb) = swap.unwrap_or((1, 3));
            if sa >= ntr || sb >= ntr {
                say(format!("FAIL {n}: swap tracks {sa}:{sb} out of range ({ntr} tracks)"));
                bad += 1;
                continue;
            }
            let samp: Vec<Vec<([f32; 3], [f32; 4], [f32; 3])>> = (0..nf).map(|f| s.anim.sample(f as f32 * s.anim.frame_duration)).collect();
            let mut present = s.present.clone();
            if object_rig.is_none() {
                present[sa] = [0, 1, 2].map(|k| s.present[sa][k] || s.present[sb][k]);
                present[sb] = present[sa];
            } else if tb.iter().any(|&bone| bone as usize >= object_rig.as_ref().unwrap().len()) {
                return Err(format!("{n}: animation binding exceeds vehicle rig"));
            }
            let track = |frame: usize, dest: usize| {
                if let Some(rest) = &object_rig {
                    let (offset, rot, scale) = samp[frame][dest];
                    let pivot = rest[tb[dest] as usize].0;
                    let start = samp[0][dest].0;
                    let mirror_door = mirror_door_swing && (dest == sa || dest == sb);
                    let pos = [0, 1, 2].map(|axis| {
                        if !present[dest][axis] { return 0.0; }
                        let delta = offset[axis] - start[axis];
                        pivot[axis] + if mirror_door && axis == 1 { -delta } else { delta }
                    });
                    (pos, if mirror_door { rq(rot) } else { rot }, scale)
                } else {
                    let src = if dest == sa { sb } else if dest == sb { sa } else { dest };
                    let (pos, rot, scale) = samp[frame][src];
                    if dest == sa || dest == sb { (rt(pos), rq(rot), scale) } else { (pos, rot, scale) }
                }
            };
            let blocks = make_blocks(nf, |f, ti| {
                let (p, q, sc) = track(f, ti);
                (p, q, (sc != [1.0, 1.0, 1.0]).then_some(sc))
            }, &present, ntr);
            enc = EncClip { name: new_name.clone(), duration: s.anim.duration, frame_duration: s.anim.frame_duration, num_frames: s.anim.num_frames, track_to_bone: tb.clone(), blocks, ref_frame: s.ref_frame.as_ref().map(|v| v.iter().map(|x| [x[0], -x[1], x[2], -x[3]]).collect()), skeleton_name: if s.bind.skeleton_name.is_empty() { None } else { Some(s.bind.skeleton_name.clone()) }, blend_hint: s.bind.blend_hint };
            let bytes = anim_write::encode(&enc)?;
            // read-back: our track sa == reflected stock sb and vice versa, others identical
            let cs = chunk::walk(&bytes).map_err(|e| format!("{e:?}"))?;
            let oa = SplineAnim::read(&AnimRes::parse(&cs[0])?.unwrap().pf, AnimRes::parse(&cs[0])?.unwrap().pf.find_objects("hkaSplineCompressedAnimation").next().unwrap())?;
            for f in 0..nf {
                let o = oa.sample(f as f32 * oa.frame_duration);
                for t in 0..ntr {
                    let (ep, eq, _) = track(f, t);
                    maxp = maxp.max(len(sub(o[t].0, ep)));
                    maxr = maxr.max(qangle(o[t].1, eq));
                }
            }
            file_bytes.extend(bytes);
        } else {
            // the clip frame: is y lateral? (character facing from the stock frame-0 pelvis)
            let frames = sample_frames(&sk, &s.anim, &tb, &s.present);
            let additive = s.bind.blend_hint != 0;
            let rig_plane = !tb.iter().any(|&b| sk.names[b as usize] == "Bip01");
            if rig_plane {
                say(format!("note {n}: partial clip without Bip01 ({} tracks): mirrored across the rig's x = 0 plane", tb.len()));
            }
            let mir = mirror_body(&sk, &part, &kfix, &rinv, &frames, additive, rig_plane);
            {
                let m0 = sk.fk(&frames[0]);
                let (l, r) = (sk.idx("Bip01 L Thigh").unwrap(), sk.idx("Bip01 R Thigh").unwrap());
                let hips = sub(m0[l].t, m0[r].t);
                if !additive && !rig_plane && len(hips) > 0.05 && hips[1].abs() / len(hips) < 0.5 {
                    lateral_warn += 1;
                    say(format!("note {n}: hip line {:?} is not along the clip's Y axis (character turned in the clip frame)", hips.map(|v| (v * 100.0).round() / 100.0)));
                }
            }
            // output binding: a track keeps its bone when the partner is also animated (stock
            // layout); a one-sided track (partial clips: one arm, one hand effector) moves to the
            // partner bone, which is where the mirrored motion now lives
            let tb_out: Vec<i16> = tb.iter().map(|&b| {
                let p = part[b as usize];
                if tb.iter().any(|&x| x as usize == p) { b } else { p as i16 }
            }).collect();
            let moved = tb.iter().zip(tb_out.iter()).filter(|(a, b)| a != b).count();
            if moved > 0 {
                say(format!("note {n}: {moved} one-sided track(s) moved to the partner bone"));
            }
            let mut present: Vec<[bool; 3]> = vec![[false; 3]; ntr];
            for (ti, &b) in tb_out.iter().enumerate() {
                let p = part[b as usize];
                let own = tb.iter().position(|&x| x == b);
                let pt = tb.iter().position(|&x| x as usize == p);
                present[ti] = [0, 1, 2].map(|k| own.is_some_and(|j| s.present[j][k]) || pt.is_some_and(|j| s.present[j][k]));
            }
            let blocks = make_blocks(nf, |f, ti| {
                let l = mir[f][tb_out[ti] as usize];
                (l.t, l.r, None)
            }, &present, ntr);
            enc = EncClip {
                name: new_name.clone(),
                duration: s.anim.duration,
                frame_duration: s.anim.frame_duration,
                num_frames: s.anim.num_frames,
                track_to_bone: tb_out.clone(),
                blocks,
                ref_frame: s.ref_frame.as_ref().map(|v| v.iter().map(|x| [x[0], -x[1], x[2], -x[3]]).collect()),
                skeleton_name: if s.bind.skeleton_name.is_empty() { None } else { Some(s.bind.skeleton_name.clone()) },
                blend_hint: s.bind.blend_hint,
            };
            let bytes = anim_write::encode(&enc)?;
            // read-back + symmetry: decode ours, mirror it again, compare with the stock decode
            let cs = chunk::walk(&bytes).map_err(|e| format!("{e:?}"))?;
            let ar = AnimRes::parse(&cs[0])?.ok_or("re-read")?;
            let oa = SplineAnim::read(&ar.pf, ar.pf.find_objects("hkaSplineCompressedAnimation").next().ok_or("re-read")?)?;
            let ob = Binding::read(&ar.pf, ar.pf.find_objects("hkaAnimationBinding").next().ok_or("re-read")?);
            if ob.track_to_bone != tb_out || oa.num_frames != s.anim.num_frames || (oa.duration - s.anim.duration).abs() > 1e-6 || ar.name_uid != new_uid {
                say(format!("FAIL {new_name}: read-back binding/frames/duration/uid differ"));
                bad += 1;
                continue;
            }
            let ours = sample_frames(&sk, &oa, &ob.track_to_bone, &oa.pos_present());
            if !additive && !rig_plane {
                // facing: body forward in the clip (seat) frame from the hip line and the feet,
                // and the pelvis/root local axes mapped to model space, frame 0, stock vs ours
                let face = |loc: &Vec<Xf>| {
                    let m = sk.fk(loc);
                    let g = |n: &str| m[sk.idx(n).unwrap()];
                    let hips = sub(g("Bip01 L Thigh").t, g("Bip01 R Thigh").t);
                    let fwd_h = [hips[1], -hips[0], 0.0]; // (left) x up
                    let toes = sub(crate::anim_retarget::add(g("Bip01 L Toe0").t, g("Bip01 R Toe0").t), crate::anim_retarget::add(g("Bip01 L Foot").t, g("Bip01 R Foot").t));
                    (fwd_h, toes, g("Bip01").r, g("Bip01 Pelvis").r)
                };
                let (fs, ts, rs, ps) = face(&frames[0]);
                let (fo, to, ro, po) = face(&ours[0]);
                let ang = |a: V3, b: V3| { let (la, lb) = (len(a), len(b)); if la < 1e-6 || lb < 1e-6 { 0.0 } else { ((a[0] * b[0] + a[1] * b[1]) / ((a[0] * a[0] + a[1] * a[1]).sqrt() * (b[0] * b[0] + b[1] * b[1]).sqrt()).max(1e-9)).clamp(-1.0, 1.0).acos().to_degrees() } };
                let rot_x = |q: Q| crate::anim_retarget::qrot_pub(q, [1.0, 0.0, 0.0]);
                if std::env::var("SDMIRROR_FACE").is_ok() {
                    say(format!("face {n}: hips-forward stock {:?} ours {:?} ({:.1} deg); toes stock {:?} ours {:?} ({:.1} deg); Bip01 x-axis stock {:?} ours {:?}; Pelvis x-axis stock {:?} ours {:?}", fs, fo, ang(rt(fs), fo), ts, to, ang(rt(ts), to), rot_x(rs), rot_x(ro), rot_x(ps), rot_x(po)));
                }
                // helper frames: every axis of ours == R . stock axis (frame 0)
                let m0s = sk.fk(&frames[0]);
                let m0o = sk.fk(&ours[0]);
                let mut hdev = (0f32, String::new());
                for h in HELPERS {
                    if let Some(i) = sk.idx(h) {
                        if !tb.iter().any(|&x| x as usize == i) { continue; }
                        for ax in [[1.0f32, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]] {
                            let a = rt(crate::anim_retarget::qrot_pub(m0s[i].r, ax));
                            let b = crate::anim_retarget::qrot_pub(m0o[i].r, ax);
                            // a reflected frame is left-handed: its y axis flips sign
                            let a = if ax[1] == 1.0 { [-a[0], -a[1], -a[2]] } else { a };
                            let d = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]).clamp(-1.0, 1.0).acos().to_degrees();
                            if d > hdev.0 { hdev = (d, h.to_string()); }
                        }
                    }
                }
                if std::env::var("SDMIRROR_FACE").is_ok() {
                    for h in HELPERS {
                        if let Some(i) = sk.idx(h) {
                            let oldf = qnorm(qmul(rq(qmul(m0s[i].r, rinv[i])), kfix[i]));
                            say(format!("face {n}: {h}: previous (bone-axis) mirror vs reflected frame: {:.1} deg", qangle(oldf, m0o[i].r).to_degrees()));
                        }
                    }
                }
                let pel = sk.idx("Bip01 Pelvis").unwrap();
                let pdev = {
                    let a = crate::anim_retarget::qrot_pub(m0s[pel].r, [1.0, 0.0, 0.0]);
                    let b = crate::anim_retarget::qrot_pub(m0o[pel].r, [1.0, 0.0, 0.0]);
                    let a = rt(a);
                    (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]).clamp(-1.0, 1.0).acos().to_degrees()
                };
                facing_worst = facing_worst.max(ang(rt(fs), fo)).max(hdev.0);
                let dh = ang(rt(fs), fo);
                if dh > 30.0 || hdev.0 > 2.0 {
                    say(format!("FAIL {new_name}: facing: hip-line forward {dh:.1} deg, helper frame {} {:.1} deg, pelvis axis {pdev:.1} deg", hdev.1, hdev.0));
                    bad += 1;
                    continue;
                }
                if dh > 30.0 {
                    say(format!("FAIL {new_name}: facing (hip line) differs from stock by {dh:.0} deg"));
                    bad += 1;
                    continue;
                }
            }
            let back = mirror_body(&sk, &part, &kfix, &rinv, &ours, additive, rig_plane);
            // forward symmetry: our decoded model positions == reflected stock positions of the partner
            let mut fwd = 0f32;
            for f in 0..nf {
                let (mo, ms) = (sk.fk(&ours[f]), sk.fk(&frames[f]));
                for &b in &tb_out {
                    let b = b as usize;
                    if !additive && !sk.names[b].starts_with("Jiggle") {
                        let want = if rig_plane { stv(ms[part[b]].t) } else { rt(ms[part[b]].t) };
                        fwd = fwd.max(len(sub(mo[b].t, want)));
                    }
                }
            }
            let mut worst_bone = String::new();
            for f in 0..nf {
                let (ma, mb) = if additive { (back[f].clone(), frames[f].clone()) } else { (sk.fk(&back[f]), sk.fk(&frames[f])) };
                for &b in &tb {
                    let b = b as usize;
                    maxr = maxr.max(qangle(ma[b].r, mb[b].r));
                    let e = len(sub(ma[b].t, mb[b].t));
                    if e > maxp {
                        maxp = e;
                        worst_bone = format!("{} f{f}", sk.names[b]);
                    }
                }
            }
            if let (Some(a), Some(b)) = (&s.ref_frame, &enc.ref_frame) {
                for (x, y) in a.iter().zip(b.iter()) {
                    maxp = maxp.max((x[1] + y[1]).abs()).max((x[0] - y[0]).abs());
                }
            }
            file_bytes.extend(bytes);
            if maxp > tol_pos {
                say(format!("     worst position at {worst_bone}"));
            }
            maxp = maxp.max(fwd);
        }
        let pass = maxr <= tol_rot && maxp <= tol_pos;
        if maxr > worst.0 {
            worst = (maxr, maxp.max(worst.1), new_name.clone());
        } else {
            worst.1 = worst.1.max(maxp);
        }
        say(format!("{} {new_name} ({new_uid:08X}, stored '{}'): {} frames, {} tracks, {:.3} s, from {} {:08X} '{}'; {} max rot {:.2e} rad, pos {:.2e} m", if pass { "ok  " } else { "FAIL" }, anim_write::stored_name(&new_name), nf, ntr, s.anim.duration, arc, fuid, s.bytes_name, if object_rig.is_some() { "retargeted vehicle tracks:" } else if object_clip { "swapped tracks vs reflected stock:" } else { "mirror(mirror(ours)) vs stock (model space):" }, maxr, maxp));
        if pass { ok += 1 } else { bad += 1 }
    }
    let fuid = bigfile::path_uid(&file);
    for a in bigfile::ARCHIVES {
        if let Ok(b) = BigFile::open(game.join(a)) {
            if b.find(fuid).is_some() {
                return Err(format!("{file}: uid {fuid:08X} exists in stock {a}"));
            }
        }
    }
    let outp = out_dir.join(file.replace('\\', "/"));
    std::fs::create_dir_all(outp.parent().unwrap()).map_err(|e| e.to_string())?;
    std::fs::write(&outp, &file_bytes).map_err(|e| e.to_string())?;
    let cs = chunk::walk(&file_bytes).map_err(|e| format!("{e:?}"))?;
    say(format!("wrote {} ({} bytes, {} AnimationResource chunks, file uid {fuid:08X} not in stock)", outp.display(), file_bytes.len(), cs.len()));
    say(format!("clips ok {ok}, failed {bad}; worst {:.2e} rad / {:.2e} m ({}); clips whose hip line is not lateral: {lateral_warn}", worst.0, worst.1, worst.2));
    say(format!("facing check (frame 0, seat frame): worst hip-line forward / helper-frame axis deviation from the reflected stock {facing_worst:.1} deg"));
    say(format!("ANIM_MIRROR_VERIFY {}", if bad == 0 { "PASSED" } else { "FAILED" }));
    if let Some(r) = report {
        std::fs::write(&r, lines.join("\n") + "\n").map_err(|e| e.to_string())?;
    }
    if bad == 0 { Ok(()) } else { Err("mirror validation failed".into()) }
}
