//! Writer: AnimationResource chunk (0x8ACF9964) = qResourceData header + Havok 2013.2 x64
//! packfile holding hkaAnimationBinding + hkaSplineCompressedAnimation
//! (+ hkaDefaultAnimatedReferenceFrame). The layout reproduces the stock clips byte for byte
//! (specs/ANIMATION.md); checked by `sdanim roundtrip` (decode stock -> re-encode -> compare).

use sd_data::anim::CHUNK_ANIMATION;
use sd_data::spline::{Binding, QuatTrack, SplineAnim, VecTrack};

pub const RTYPE_ANIMATION: u32 = 0x53F1_685E;
const PF_OFFSET: usize = 0x70;
pub const MAX_FRAMES_PER_BLOCK: u32 = 256;

/// One vector component of a spline block track.
#[derive(Clone, Debug, PartialEq)]
pub enum Comp {
    Identity,
    Static(f32),
    Dyn(Vec<f32>),
}

#[derive(Clone, Debug)]
pub struct VecChan {
    pub comps: [Comp; 3],
    pub degree: u8,
    pub knots: Vec<u8>,
}

#[derive(Clone, Debug)]
pub enum RotChan {
    Identity,
    Static([f32; 4]),
    Dyn { degree: u8, knots: Vec<u8>, pts: Vec<[f32; 4]> },
}

#[derive(Clone, Debug)]
pub struct EncTrack {
    pub pos: VecChan,
    pub rot: RotChan,
    pub scale: VecChan,
}

/// A clip ready to be written: blocks[b][track].
pub struct EncClip {
    pub name: String,
    pub duration: f32,
    pub frame_duration: f32,
    pub num_frames: u32,
    pub track_to_bone: Vec<i16>,
    pub blocks: Vec<Vec<EncTrack>>,
    /// root motion samples (x, y, z, yaw) per frame; None = no hkaDefaultAnimatedReferenceFrame
    pub ref_frame: Option<Vec<[f32; 4]>>,
    /// hkaAnimationBinding::originalSkeletonName (stock body clips: none; face clips "Bip01")
    pub skeleton_name: Option<String>,
    /// hkaAnimationBinding::blendHint (0 NORMAL, 1 ADDITIVE_DEPRECATED, 2 ADDITIVE)
    pub blend_hint: u8,
}

/// Clamped degree-1 knot vector for `m` control points (m >= 2): 0,0,1,..,m-2,m-1,m-1
/// (control point i = frame i of the block).
pub fn knots_deg1(m: usize) -> Vec<u8> {
    let n = m - 1;
    let mut k = vec![0u8, 0];
    k.extend((1..n).map(|i| i as u8));
    k.extend([n as u8, n as u8]);
    k
}

fn dot4(a: [f32; 4], b: [f32; 4]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]
}
fn qn(q: [f32; 4]) -> [f32; 4] {
    let l = dot4(q, q).sqrt().max(1e-12);
    q.map(|v| v / l)
}

impl VecChan {
    pub fn identity() -> VecChan {
        VecChan { comps: [Comp::Identity, Comp::Identity, Comp::Identity], degree: 1, knots: vec![] }
    }
    /// From per-frame values of one block: constant components become Static, others Dyn
    /// (degree 1, one control point per frame); `present[k] == false` -> Identity.
    pub fn from_frames(v: &[[f32; 3]], present: [bool; 3]) -> VecChan {
        let mut comps = [Comp::Identity, Comp::Identity, Comp::Identity];
        for k in 0..3 {
            if !present[k] {
                continue;
            }
            let first = v[0][k];
            comps[k] = if v.iter().all(|x| (x[k] - first).abs() <= 1e-6) { Comp::Static(first) } else { Comp::Dyn(v.iter().map(|x| x[k]).collect()) };
        }
        let dynamic = comps.iter().any(|c| matches!(c, Comp::Dyn(_)));
        VecChan { comps, degree: 1, knots: if dynamic { knots_deg1(v.len()) } else { vec![] } }
    }
    fn flags(&self) -> u8 {
        let mut f = 0;
        for (k, c) in self.comps.iter().enumerate() {
            match c {
                Comp::Static(_) => f |= 1 << k,
                Comp::Dyn(_) => f |= 1 << (k + 4),
                Comp::Identity => {}
            }
        }
        f
    }
}

impl RotChan {
    pub fn from_frames(q: &[[f32; 4]]) -> RotChan {
        let mut pts: Vec<[f32; 4]> = Vec::with_capacity(q.len());
        for (i, &x) in q.iter().enumerate() {
            let mut x = qn(x);
            if i > 0 && dot4(pts[i - 1], x) < 0.0 {
                x = x.map(|v| -v);
            }
            pts.push(x);
        }
        if pts.iter().all(|x| dot4(*x, pts[0]).abs() > 1.0 - 1e-9) {
            let p = pts[0];
            if (p[3].abs() - 1.0).abs() < 1e-7 {
                return RotChan::Identity;
            }
            return RotChan::Static(p);
        }
        RotChan::Dyn { degree: 1, knots: knots_deg1(pts.len()), pts }
    }
}

/// 40-bit quaternion (rotation quantization 3): three 12-bit components (the largest one is
/// dropped and recomputed by the reader), 2-bit index of the dropped one, its sign.
pub fn quat40(q: [f32; 4]) -> [u8; 5] {
    // no renormalisation: inputs are unit (from_frames normalises), and re-encoding decoded
    // points must reproduce their raw 12-bit values
    let mut mi = 0;
    for k in 1..4 {
        if q[k].abs() >= q[mi].abs() - 2e-6 {
            mi = k;
        }
    }
    let f = 0.000_345_436f32;
    let mut v: u64 = 0;
    for (i, k) in (0..4).filter(|&k| k != mi).enumerate() {
        let raw = ((q[k] / f).round() as i32 + 2047).clamp(0, 4095) as u64;
        v |= raw << (12 * i);
    }
    v |= (mi as u64) << 36;
    if q[mi] < 0.0 {
        v |= 1 << 38;
    }
    let b = v.to_le_bytes();
    [b[0], b[1], b[2], b[3], b[4]]
}

fn pad_to(b: &mut Vec<u8>, a: usize, fill: u8) {
    while b.len() % a != 0 {
        b.push(fill);
    }
}

/// Test hook: when set, quantized vector payload (range floats + 16-bit samples) is written as
/// 0xA5 bytes, so a comparison can tell structure bytes from requantized value bytes.
pub static MASK_VALUES: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn write_vec(out: &mut Vec<u8>, ch: &VecChan) {
    let mask = MASK_VALUES.load(std::sync::atomic::Ordering::Relaxed);
    let n = ch.comps.iter().filter_map(|c| if let Comp::Dyn(v) = c { Some(v.len()) } else { None }).max();
    if let Some(n) = n {
        let n = n - 1;
        out.extend((n as u16).to_le_bytes());
        out.push(ch.degree);
        out.extend(&ch.knots);
        pad_to(out, 4, 0);
        let mut ranges = [(0f32, 0f32); 3];
        for (k, c) in ch.comps.iter().enumerate() {
            match c {
                Comp::Dyn(v) => {
                    let lo = v.iter().cloned().fold(f32::INFINITY, f32::min);
                    let hi = v.iter().cloned().fold(f32::NEG_INFINITY, f32::max);
                    ranges[k] = (lo, hi);
                    if mask {
                        out.extend([0xA5; 8]);
                    } else {
                        out.extend(lo.to_le_bytes());
                        out.extend(hi.to_le_bytes());
                    }
                }
                Comp::Static(s) => out.extend(s.to_le_bytes()),
                Comp::Identity => {}
            }
        }
        for t in 0..=n {
            for (k, c) in ch.comps.iter().enumerate() {
                if let Comp::Dyn(v) = c {
                    let (lo, hi) = ranges[k];
                    let d = if hi > lo { ((v[t] - lo) / (hi - lo) * 65535.0).round().clamp(0.0, 65535.0) as u16 } else { 0 };
                    out.extend(if mask { [0xA5, 0xA5] } else { d.to_le_bytes() });
                }
            }
        }
        pad_to(out, 4, 0);
    } else {
        for c in &ch.comps {
            if let Comp::Static(s) = c {
                out.extend(s.to_le_bytes());
            }
        }
    }
}

/// One block of spline data (masks, then per track position, rotation, scale), unpadded.
pub fn write_block(tracks: &[EncTrack]) -> Vec<u8> {
    let mut out = Vec::new();
    for t in tracks {
        // rotation flags [N, stock masks]: static -> bit k per non-zero component (0x0C = z,w);
        // spline -> bit 4+k per component that varies over the block (0xC0 = z,w vary)
        let rf = match &t.rot {
            RotChan::Identity => 0,
            RotChan::Static(q) => {
                let f = (0..4).filter(|&k| q[k] != 0.0).fold(0u8, |f, k| f | 1 << k);
                if f == 0 { 0x0F } else { f }
            }
            RotChan::Dyn { pts, .. } => {
                let f = (0..4).filter(|&k| pts.iter().any(|p| p[k] != pts[0][k])).fold(0u8, |f, k| f | 1 << (4 + k));
                if f == 0 { 0xF0 } else { f }
            }
        };
        // quantization byte 0x45: position 16-bit, rotation 40-bit ((3 - 2) << 2), scale 16-bit
        out.extend([0x45, t.pos.flags(), rf, t.scale.flags()]);
    }
    pad_to(&mut out, 4, 0);
    for t in tracks {
        write_vec(&mut out, &t.pos);
        match &t.rot {
            RotChan::Identity => {}
            RotChan::Static(q) => out.extend(quat40(*q)),
            RotChan::Dyn { degree, knots, pts } => {
                out.extend(((pts.len() - 1) as u16).to_le_bytes());
                out.push(*degree);
                out.extend(knots);
                for p in pts {
                    out.extend(quat40(*p));
                }
            }
        }
        pad_to(&mut out, 4, 0);
        write_vec(&mut out, &t.scale);
    }
    out
}

fn class_entry(out: &mut Vec<u8>, sig: u32, name: &str) -> usize {
    out.extend(sig.to_le_bytes());
    out.push(0x09);
    let at = out.len();
    out.extend(name.as_bytes());
    out.push(0);
    at
}

/// Name as stored in the 36-byte resource name field.
pub fn stored_name(name: &str) -> String {
    if name.len() <= 35 { name.to_string() } else { format!("{}~{}", &name[..20], &name[name.len() - 14..]) }
}

/// Serialize to a complete qChunk (16-byte chunk header + payload).
pub fn encode(c: &EncClip) -> Result<Vec<u8>, String> {
    if !c.name.is_ascii() || c.name.is_empty() {
        return Err(format!("clip name '{}' is not ASCII", c.name));
    }
    // the resource name field is char[36]; longer names are stored abbreviated like stock
    // ("RIFLE_Trans_1step2Un~g_45R_R_Uprbdy": first 20 + '~' + last 14), the uid is the full name's
    let stored = stored_name(&c.name);
    let ntr = c.track_to_bone.len();
    if c.blocks.iter().any(|b| b.len() != ntr) {
        return Err("block track count != binding".into());
    }
    // __classnames__ (signatures as in every stock clip)
    let mut cn = Vec::new();
    class_entry(&mut cn, 0x33D4_2383, "hkClass");
    class_entry(&mut cn, 0xB0EF_A719, "hkClassMember");
    class_entry(&mut cn, 0x8A36_09CF, "hkClassEnum");
    class_entry(&mut cn, 0xCE6F_8A6C, "hkClassEnumItem");
    let cn_bind = class_entry(&mut cn, 0xA808_529F, "hkaAnimationBinding");
    let cn_spline = class_entry(&mut cn, 0xA57D_6A61, "hkaSplineCompressedAnimation");
    let cn_ref = if c.ref_frame.is_some() { class_entry(&mut cn, 0xB287_B5E8, "hkaDefaultAnimatedReferenceFrame") } else { 0 };
    pad_to(&mut cn, 16, 0xFF);

    // __data__
    let mut d = vec![0u8; 0x58];
    let mut local: Vec<(u32, u32)> = Vec::new();
    let mut global: Vec<(u32, u32)> = Vec::new();
    fn w32(d: &mut [u8], o: usize, v: u32) {
        d[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn wf(d: &mut [u8], o: usize, v: f32) {
        d[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    // hkArray {ptr, size, capacity | DONT_DEALLOCATE}
    fn arr(d: &mut [u8], o: usize, n: u32) {
        w32(d, o + 8, n);
        w32(d, o + 12, n | 0x8000_0000);
    }
    // binding: +0x18 animation (global fixup), +0x20 track->bone i16 array, +0x30 float-track
    // slots and +0x40 partitions empty, +0x50 blend hint 0 (NORMAL)
    arr(&mut d, 0x20, ntr as u32);
    arr(&mut d, 0x30, 0);
    arr(&mut d, 0x40, 0);
    d[0x50] = c.blend_hint;
    pad_to(&mut d, 16, 0);
    if let Some(n) = &c.skeleton_name {
        local.push((0x10, d.len() as u32));
        d.extend(n.as_bytes());
        d.push(0);
        pad_to(&mut d, 16, 0);
    }
    local.push((0x20, d.len() as u32));
    for b in &c.track_to_bone {
        d.extend(b.to_le_bytes());
    }
    pad_to(&mut d, 16, 0);
    let sp = d.len();
    global.push((0x18, sp as u32));
    d.resize(sp + 0xA8, 0);
    let nblocks = c.blocks.len();
    let block_dur = (MAX_FRAMES_PER_BLOCK - 1) as f32 * c.frame_duration;
    w32(&mut d, sp + 0x10, 3); // HK_SPLINE_COMPRESSED_ANIMATION
    wf(&mut d, sp + 0x14, c.duration);
    w32(&mut d, sp + 0x18, ntr as u32);
    w32(&mut d, sp + 0x1C, 0);
    arr(&mut d, sp + 0x28, 0); // annotation tracks
    w32(&mut d, sp + 0x38, c.num_frames);
    w32(&mut d, sp + 0x3C, nblocks as u32);
    w32(&mut d, sp + 0x40, MAX_FRAMES_PER_BLOCK);
    w32(&mut d, sp + 0x44, (ntr * 4) as u32);
    wf(&mut d, sp + 0x48, block_dur);
    wf(&mut d, sp + 0x4C, 1.0 / block_dur);
    wf(&mut d, sp + 0x50, c.frame_duration);
    arr(&mut d, sp + 0x58, nblocks as u32);
    arr(&mut d, sp + 0x68, nblocks as u32);
    arr(&mut d, sp + 0x78, 0);
    arr(&mut d, sp + 0x88, 0);
    let mut data = Vec::new();
    let mut offs = Vec::new();
    let mut float_offs = Vec::new();
    for b in &c.blocks {
        offs.push(data.len() as u32);
        let blk = write_block(b);
        float_offs.push(blk.len() as u32);
        data.extend(blk);
        pad_to(&mut data, 16, 0);
    }
    arr(&mut d, sp + 0x98, data.len() as u32);
    pad_to(&mut d, 16, 0);
    local.push(((sp + 0x58) as u32, d.len() as u32));
    for o in &offs {
        d.extend(o.to_le_bytes());
    }
    pad_to(&mut d, 16, 0);
    local.push(((sp + 0x68) as u32, d.len() as u32));
    for o in &float_offs {
        d.extend(o.to_le_bytes());
    }
    pad_to(&mut d, 16, 0);
    local.push(((sp + 0x98) as u32, d.len() as u32));
    d.extend(&data);
    pad_to(&mut d, 16, 0);
    let mut virt = vec![(0u32, cn_bind as u32), (sp as u32, cn_spline as u32)];
    if let Some(samples) = &c.ref_frame {
        let rf = d.len();
        global.push(((sp + 0x20) as u32, rf as u32));
        d.resize(rf + 0x58, 0);
        for (k, v) in [0f32, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0].iter().enumerate() {
            wf(&mut d, rf + 0x20 + 4 * k, *v); // up (0,0,1,0), forward (1,0,0,0)
        }
        wf(&mut d, rf + 0x40, c.duration);
        arr(&mut d, rf + 0x48, samples.len() as u32);
        pad_to(&mut d, 16, 0);
        local.push(((rf + 0x48) as u32, d.len() as u32));
        for s in samples {
            for v in s {
                d.extend(v.to_le_bytes());
            }
        }
        pad_to(&mut d, 16, 0);
        virt.push((rf as u32, cn_ref as u32));
    }
    local.sort();
    global.sort();
    let o_local = d.len();
    for (s, t) in &local {
        d.extend(s.to_le_bytes());
        d.extend(t.to_le_bytes());
    }
    pad_to(&mut d, 16, 0xFF);
    let o_global = d.len();
    for (s, t) in &global {
        d.extend(s.to_le_bytes());
        d.extend(2u32.to_le_bytes());
        d.extend(t.to_le_bytes());
    }
    pad_to(&mut d, 16, 0xFF);
    let o_virt = d.len();
    for (s, n) in &virt {
        d.extend(s.to_le_bytes());
        d.extend(0u32.to_le_bytes());
        d.extend(n.to_le_bytes());
    }
    pad_to(&mut d, 16, 0xFF);
    let o_end = d.len();

    // packfile header (0x40) + 3 section headers (0x40 each)
    let mut pf = Vec::new();
    for v in [0x57E0_E057u32, 0x10C0_C010, 0, 11] {
        pf.extend(v.to_le_bytes()); // magic, user tag, file version
    }
    pf.extend([8, 1, 0, 1]); // layout: 8-byte pointers, little endian, reuse padding 0, empty base 1
    for v in [3u32, 2, 0, 0, cn_bind as u32] {
        pf.extend(v.to_le_bytes()); // sections, contents section/offset, class-name section/offset
    }
    pf.extend(b"hk_2013.2.0-r1\0\xFF");
    pf.extend(0u32.to_le_bytes()); // flags
    pf.extend([0xFF; 4]); // max predicate -1, predicate array size -1
    let cn_start = 0x100usize;
    let data_start = cn_start + cn.len();
    fn sec(pf: &mut Vec<u8>, tag: &str, start: usize, offs: [usize; 6]) {
        let mut t = tag.as_bytes().to_vec();
        t.resize(19, 0);
        t.push(0xFF);
        pf.extend(t);
        pf.extend((start as u32).to_le_bytes());
        for o in offs {
            pf.extend((o as u32).to_le_bytes());
        }
        pf.extend([0xFF; 16]);
    }
    let l = cn.len();
    sec(&mut pf, "__classnames__", cn_start, [l; 6]);
    sec(&mut pf, "__types__", data_start, [0; 6]);
    sec(&mut pf, "__data__", data_start, [o_local, o_global, o_virt, o_end, o_end, o_end]);
    pf.extend(&cn);
    pf.extend(&d);

    // qResourceData header: name uid @0x18, type uid @0x30, name @0x34, packfile size @0x58
    let mut p = vec![0u8; PF_OFFSET];
    let uid = sd_data::hash::hash32_upper(&c.name);
    p[0x18..0x1C].copy_from_slice(&uid.to_le_bytes());
    p[0x30..0x34].copy_from_slice(&RTYPE_ANIMATION.to_le_bytes());
    p[0x34..0x34 + stored.len()].copy_from_slice(stored.as_bytes());
    p[0x58..0x5C].copy_from_slice(&(pf.len() as u32).to_le_bytes());
    p.extend(pf);
    let mut out = Vec::with_capacity(16 + p.len());
    for v in [CHUNK_ANIMATION, p.len() as u32, p.len() as u32, 0] {
        out.extend(v.to_le_bytes());
    }
    out.extend(p);
    Ok(out)
}

/// Convert a decoded stock clip back into encoder form (same knots / control points), for the
/// byte-level writer check.
pub fn enc_from_stock(a: &SplineAnim, bind: &Binding, name: &str, ref_frame: Option<Vec<[f32; 4]>>) -> EncClip {
    let conv_vec = |v: &VecTrack, present: [bool; 3], default: f32| -> VecChan {
        match v {
            VecTrack::Static(s) => {
                let mut comps = [Comp::Identity, Comp::Identity, Comp::Identity];
                for k in 0..3 {
                    if present[k] {
                        comps[k] = Comp::Static(s[k]);
                    }
                }
                VecChan { comps, degree: 1, knots: vec![] }
            }
            VecTrack::Spline { degree, knots, comps } => {
                let mut out = [Comp::Identity, Comp::Identity, Comp::Identity];
                for k in 0..3 {
                    out[k] = if comps[k].len() > 1 {
                        Comp::Dyn(comps[k].clone())
                    } else if present[k] || comps[k][0] != default {
                        Comp::Static(comps[k][0])
                    } else {
                        Comp::Identity
                    };
                }
                VecChan { comps: out, degree: *degree as u8, knots: knots.clone() }
            }
        }
    };
    let blocks = a
        .blocks
        .iter()
        .map(|b| {
            b.iter()
                .map(|t| {
                    let scale_present = match &t.scale {
                        VecTrack::Static(s) => [s[0] != 1.0, s[1] != 1.0, s[2] != 1.0],
                        VecTrack::Spline { comps, .. } => [0, 1, 2].map(|k| comps[k].len() > 1 || comps[k][0] != 1.0),
                    };
                    EncTrack {
                        pos: conv_vec(&t.pos, t.pos_present, 0.0),
                        rot: match &t.rot {
                            QuatTrack::Static(q) if *q == [0.0, 0.0, 0.0, 1.0] => RotChan::Identity,
                            QuatTrack::Static(q) => RotChan::Static(*q),
                            QuatTrack::Spline { degree, knots, points } => RotChan::Dyn { degree: *degree as u8, knots: knots.clone(), pts: points.clone() },
                        },
                        scale: conv_vec(&t.scale, scale_present, 1.0),
                    }
                })
                .collect()
        })
        .collect();
    EncClip {
        name: name.to_string(),
        duration: a.duration,
        frame_duration: a.frame_duration,
        num_frames: a.num_frames,
        track_to_bone: bind.track_to_bone.clone(),
        blocks,
        ref_frame,
        skeleton_name: if bind.skeleton_name.is_empty() { None } else { Some(bind.skeleton_name.clone()) },
        blend_hint: bind.blend_hint,
    }
}
