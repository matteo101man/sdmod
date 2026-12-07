//! hkaSplineCompressedAnimation decoder (Havok 2013.2, x64).
//!
//! Ported to scalar Rust from PredatorCZ/HavokLib (GPL-3.0; used with the user's approval for
//! this personal project): `source/hka_spline_decompressor.cpp` and the class layout table in
//! `source/packfile/hka_animation_spline.inl` (HK700-HK2015, 8-byte pointers). Correctness is
//! checked against the game data by `sddump animations` (every block consumed inside its
//! bounds, all frames finite, rotation control points unit length).

use crate::havok::{Packfile, Ptr};

fn u16a(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32a(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn f32a(b: &[u8], o: usize) -> f32 {
    f32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Sub {
    Dynamic,
    Static,
    Identity,
}

/// One animated vector channel (position or scale).
#[derive(Debug, Clone)]
pub enum VecTrack {
    Static([f32; 3]),
    Spline { degree: usize, knots: Vec<u8>, comps: [Vec<f32>; 3] },
}

#[derive(Debug, Clone)]
pub enum QuatTrack {
    Static([f32; 4]),
    Spline { degree: usize, knots: Vec<u8>, points: Vec<[f32; 4]> },
}

#[derive(Debug, Clone)]
pub struct TrackBlock {
    /// which position components carry data (static or spline); false = "identity" in Havok
    /// terms. [I] UFG fills those from the target rig's reference pose (see sample docs).
    pub pos_present: [bool; 3],
    pub pos: VecTrack,
    pub rot: QuatTrack,
    pub scale: VecTrack,
}

#[derive(Debug, Clone)]
pub struct SplineAnim {
    pub duration: f32,
    pub num_tracks: usize,
    pub num_float_tracks: usize,
    pub num_frames: u32,
    pub max_frames_per_block: u32,
    pub frame_duration: f32,
    pub block_duration: f32,
    /// blocks[b][track]
    pub blocks: Vec<Vec<TrackBlock>>,
    /// rotation quantization types seen (diagnostics)
    pub rot_quant: Vec<u8>,
}

/// Byte cursor over the data buffer with absolute-alignment padding (buffer start is
/// 16-aligned in Havok, so aligning the offset is equivalent).
struct Cur<'a> {
    b: &'a [u8],
    o: usize,
}

impl Cur<'_> {
    fn need(&self, n: usize) -> Result<(), String> {
        if self.o + n > self.b.len() { Err(format!("read past block at {:#x}+{n}", self.o)) } else { Ok(()) }
    }
    fn u8(&mut self) -> Result<u8, String> {
        self.need(1)?;
        self.o += 1;
        Ok(self.b[self.o - 1])
    }
    fn u16(&mut self) -> Result<u16, String> {
        self.need(2)?;
        self.o += 2;
        Ok(u16a(self.b, self.o - 2))
    }
    fn f32(&mut self) -> Result<f32, String> {
        self.need(4)?;
        self.o += 4;
        Ok(f32a(self.b, self.o - 4))
    }
    fn bytes(&mut self, n: usize) -> Result<&[u8], String> {
        self.need(n)?;
        self.o += n;
        Ok(&self.b[self.o - n..self.o])
    }
    fn align(&mut self, a: usize) {
        self.o = self.o.next_multiple_of(a);
    }
}

fn sub_type(flags: u8, axis: usize) -> Sub {
    if flags & (1 << axis) != 0 {
        Sub::Static
    } else if flags & (1 << (axis + 4)) != 0 {
        Sub::Dynamic
    } else {
        Sub::Identity
    }
}

fn read_quat(q: u8, c: &mut Cur) -> Result<[f32; 4], String> {
    match q {
        2 => {
            // 32-bit polar encoding
            let v = u32::from_le_bytes(c.bytes(4)?.try_into().unwrap());
            let rfrac = 1.0 / 1023.0;
            let mut r = ((v >> 18) & 0x3FF) as f32 * rfrac;
            r = 1.0 - r * r;
            let pt = (v & 0x3FFFF) as f32;
            let mut phi = pt.sqrt().floor();
            let mut theta = 0.0;
            if phi > 0.0 {
                theta = std::f32::consts::FRAC_PI_4 * (pt - phi * phi) / phi;
                phi *= std::f32::consts::FRAC_PI_2 / 511.0;
            }
            let mag = (1.0 - r * r).max(0.0).sqrt();
            let mut out = [phi.sin() * theta.cos() * mag, phi.sin() * theta.sin() * mag, phi.cos() * mag, r];
            for (k, bit) in [0x1000_0000u32, 0x2000_0000, 0x4000_0000, 0x8000_0000].iter().enumerate() {
                if v & bit != 0 {
                    out[k] = -out[k];
                }
            }
            Ok(out)
        }
        3 => {
            // 40-bit: three 12-bit components, 2-bit index of the dropped one, sign bit
            let b = c.bytes(5)?;
            let v = u64::from_le_bytes([b[0], b[1], b[2], b[3], b[4], 0, 0, 0]);
            let f = 0.000_345_436f32;
            let comp = |sh: u32| (((v >> sh) & 0xFFF) as i32 - 2047) as f32 * f;
            let (x, y, z) = (comp(0), comp(12), comp(24));
            let mut w = (1.0 - x * x - y * y - z * z).max(0.0).sqrt();
            if (v >> 38) & 1 != 0 {
                w = -w;
            }
            Ok(place((v >> 36) as u32 & 3, [x, y, z, w]))
        }
        4 => {
            // 48-bit: three 15-bit components
            let b = c.bytes(6)?;
            let (sx, sy, sz) = (u16a(b, 0), u16a(b, 2), u16a(b, 4));
            let f = 0.000_043_161f32;
            let comp = |s: u16| ((s & 0x7FFF) as i32 - 16383) as f32 * f;
            let (x, y, z) = (comp(sx), comp(sy), comp(sz));
            let mut w = (1.0 - x * x - y * y - z * z).max(0.0).sqrt();
            if sz >> 15 != 0 {
                w = -w;
            }
            let shift = ((sy >> 14) & 2) as u32 | ((sx >> 15) & 1) as u32;
            Ok(place(shift, [x, y, z, w]))
        }
        7 => Ok([c.f32()?, c.f32()?, c.f32()?, c.f32()?]),
        other => Err(format!("rotation quantization {other} not implemented")),
    }
}

/// The three stored components fill all lanes except `missing`; the computed one goes there.
fn place(missing: u32, s: [f32; 4]) -> [f32; 4] {
    match missing {
        0 => [s[3], s[0], s[1], s[2]],
        1 => [s[0], s[3], s[1], s[2]],
        2 => [s[0], s[1], s[3], s[2]],
        _ => s,
    }
}

fn read_vec(c: &mut Cur, q: u8, flags: u8, default: f32) -> Result<VecTrack, String> {
    let subs = [sub_type(flags, 0), sub_type(flags, 1), sub_type(flags, 2)];
    if subs.contains(&Sub::Dynamic) {
        let n = c.u16()? as usize;
        let degree = c.u8()? as usize;
        let knots = c.bytes(n + degree + 2)?.to_vec();
        c.align(4);
        let mut comps: [Vec<f32>; 3] = Default::default();
        let mut range = [(0f32, 0f32); 3];
        for k in 0..3 {
            match subs[k] {
                Sub::Dynamic => {
                    range[k] = (c.f32()?, c.f32()?);
                    comps[k] = vec![0.0; n + 1];
                }
                Sub::Static => comps[k] = vec![c.f32()?],
                Sub::Identity => comps[k] = vec![default],
            }
        }
        for t in 0..=n {
            for k in 0..3 {
                if subs[k] == Sub::Dynamic {
                    let d = if q == 0 { c.u8()? as f32 / 255.0 } else { c.u16()? as f32 / 65535.0 };
                    comps[k][t] = range[k].0 + (range[k].1 - range[k].0) * d;
                }
            }
        }
        c.align(4);
        Ok(VecTrack::Spline { degree, knots, comps })
    } else {
        let mut v = [default; 3];
        for k in 0..3 {
            if subs[k] == Sub::Static {
                v[k] = c.f32()?;
            }
        }
        Ok(VecTrack::Static(v))
    }
}

fn read_block(b: &[u8], tracks: usize, floats: usize, rq: &mut Vec<u8>) -> Result<Vec<TrackBlock>, String> {
    let masks = b.get(..tracks * 4).ok_or("masks past block")?;
    let mut c = Cur { b, o: tracks * 4 + floats };
    c.align(4);
    let mut out = Vec::with_capacity(tracks);
    for t in 0..tracks {
        let m = &masks[t * 4..t * 4 + 4];
        let (quant, pos_t, rot_t, scale_t) = (m[0], m[1], m[2], m[3]);
        let pos_present = [0, 1, 2].map(|k| sub_type(pos_t, k) != Sub::Identity);
        let pos = read_vec(&mut c, quant & 3, pos_t, 0.0)?;
        let rq_t = ((quant >> 2) & 0xF) + 2;
        if !rq.contains(&rq_t) {
            rq.push(rq_t);
        }
        let rot = if rot_t & 0xF0 != 0 {
            let n = c.u16()? as usize;
            let degree = c.u8()? as usize;
            let knots = c.bytes(n + degree + 2)?.to_vec();
            match rq_t {
                4 | 6 => c.align(2),
                2 | 7 => c.align(4),
                _ => {}
            }
            let mut points = Vec::with_capacity(n + 1);
            for _ in 0..=n {
                points.push(read_quat(rq_t, &mut c)?);
            }
            QuatTrack::Spline { degree, knots, points }
        } else if rot_t & 0x0F != 0 {
            QuatTrack::Static(read_quat(rq_t, &mut c)?)
        } else {
            QuatTrack::Static([0.0, 0.0, 0.0, 1.0])
        };
        c.align(4);
        let scale = read_vec(&mut c, (quant >> 6) & 3, scale_t, 1.0)?;
        out.push(TrackBlock { pos_present, pos, rot, scale });
    }
    Ok(out)
}

impl SplineAnim {
    pub fn read(pf: &Packfile, obj: Ptr) -> Result<SplineAnim, String> {
        let o = pf.at(obj);
        let at = |off: usize| Ptr { section: obj.section, offset: obj.offset + off };
        if o.len() < 168 {
            return Err("short hkaSplineCompressedAnimation".into());
        }
        // hkaAnimation base: duration 0x14, transform tracks 0x18, float tracks 0x1C
        let duration = f32a(o, 0x14);
        let num_tracks = u32a(o, 0x18) as usize;
        let num_float_tracks = u32a(o, 0x1C) as usize;
        let num_frames = u32a(o, 56);
        let num_blocks = u32a(o, 60) as usize;
        let max_frames_per_block = u32a(o, 64);
        let block_duration = f32a(o, 72);
        let frame_duration = f32a(o, 80);
        let (bo, nbo) = pf.array(at(88));
        let (db, ndb) = pf.array(at(152));
        if nbo != num_blocks {
            return Err(format!("block offsets {nbo} != blocks {num_blocks}"));
        }
        let data = db.map(|p| pf.at(p)).ok_or("no data buffer")?;
        let data = data.get(..ndb).ok_or("data buffer past packfile")?;
        let offs: Vec<usize> = match bo {
            Some(p) => (0..nbo).map(|i| u32a(pf.at(p), i * 4) as usize).collect(),
            None => vec![],
        };
        let mut blocks = Vec::with_capacity(num_blocks);
        let mut rot_quant = Vec::new();
        for (i, &s) in offs.iter().enumerate() {
            let e = offs.get(i + 1).copied().unwrap_or(data.len());
            let b = data.get(s..e).ok_or("block range")?;
            blocks.push(read_block(b, num_tracks, num_float_tracks, &mut rot_quant).map_err(|x| format!("block {i}: {x}"))?);
        }
        Ok(SplineAnim { duration, num_tracks, num_float_tracks, num_frames, max_frames_per_block, frame_duration, block_duration, blocks, rot_quant })
    }

    /// Which position components each track stores (block 0; masks are per block but a
    /// component's presence is the same in every block of a clip [I]).
    pub fn pos_present(&self) -> Vec<[bool; 3]> {
        self.blocks.first().map(|b| b.iter().map(|t| t.pos_present).collect()).unwrap_or_default()
    }

    /// Sample all tracks at `time` seconds: (translation, rotation xyzw normalized, scale).
    /// Identity position components come back as 0 (Havok semantics); callers that follow the
    /// UFG rule replace them with the target rig's reference translation (`pos_present`).
    pub fn sample(&self, time: f32) -> Vec<([f32; 3], [f32; 4], [f32; 3])> {
        let fpb = self.max_frames_per_block.saturating_sub(1).max(1) as f32;
        let frame = (time / self.frame_duration.max(1e-6)).clamp(0.0, (self.num_frames.max(1) - 1) as f32);
        let b = ((frame / fpb) as usize).min(self.blocks.len().saturating_sub(1));
        let local = frame - b as f32 * fpb;
        self.blocks[b]
            .iter()
            .map(|t| {
                let p = eval_vec(&t.pos, local);
                let mut q = eval_quat(&t.rot, local);
                let l = (q.iter().map(|v| v * v).sum::<f32>()).sqrt().max(1e-9);
                q.iter_mut().for_each(|v| *v /= l);
                (p, q, eval_vec(&t.scale, local))
            })
            .collect()
    }
}

fn find_span(degree: usize, x: f32, n: usize, knots: &[u8]) -> usize {
    if x >= knots[n] as f32 {
        return n - 1;
    }
    // NURBS Book A2.1 (as in HavokLib); capped so malformed knots cannot hang.
    let (mut low, mut high) = (degree, n);
    let mut mid = (low + high) / 2;
    let mut guard = 0;
    while (x < knots[mid] as f32 || x >= knots[mid + 1] as f32) && guard < 64 {
        if x < knots[mid] as f32 {
            high = mid;
        } else {
            low = mid;
        }
        mid = (low + high) / 2;
        guard += 1;
    }
    mid
}

fn basis(span: usize, degree: usize, x: f32, knots: &[u8]) -> [f32; 5] {
    let mut n = [0.0f32; 5];
    n[0] = 1.0;
    for i in 1..=degree {
        for j in (0..i).rev() {
            let k0 = knots[span - j] as f32;
            let k1 = knots[span + i - j] as f32;
            let a = if k1 != k0 { (x - k0) / (k1 - k0) } else { 0.0 };
            let tmp = n[j] * a;
            n[j + 1] += n[j] - tmp;
            n[j] = tmp;
        }
    }
    n
}

fn eval_vec(t: &VecTrack, x: f32) -> [f32; 3] {
    match t {
        VecTrack::Static(v) => *v,
        VecTrack::Spline { degree, knots, comps } => {
            let mut out = [0.0; 3];
            for k in 0..3 {
                let c = &comps[k];
                out[k] = if c.len() == 1 {
                    c[0]
                } else {
                    let s = find_span(*degree, x, c.len(), knots);
                    let n = basis(s, *degree, x, knots);
                    (0..=*degree).map(|i| c[s - i] * n[i]).sum()
                };
            }
            out
        }
    }
}

fn eval_quat(t: &QuatTrack, x: f32) -> [f32; 4] {
    match t {
        QuatTrack::Static(q) => *q,
        QuatTrack::Spline { degree, knots, points } => {
            let s = find_span(*degree, x, points.len(), knots);
            let n = basis(s, *degree, x, knots);
            let mut out = [0.0; 4];
            for i in 0..=*degree {
                for k in 0..4 {
                    out[k] += points[s - i][k] * n[i];
                }
            }
            out
        }
    }
}

/// hkaAnimationBinding (2013 x64): skeleton name @0x10, animation ptr @0x18,
/// transformTrackToBoneIndices hkArray<i16> @0x20 [I until checked against rig bone counts].
#[derive(Debug, Clone)]
pub struct Binding {
    pub skeleton_name: String,
    pub track_to_bone: Vec<i16>,
    /// hkaAnimationBinding::blendHint (hkEnum<int8> @0x50, 2013 x64): 0 NORMAL, 1
    /// ADDITIVE_DEPRECATED (delta applied on the left), 2 ADDITIVE (delta on the right) [N Havok
    /// 2013 class layout]
    pub blend_hint: u8,
}

impl Binding {
    pub fn read(pf: &Packfile, obj: Ptr) -> Binding {
        let at = |off: usize| Ptr { section: obj.section, offset: obj.offset + off };
        let skeleton_name = pf.string(at(0x10)).unwrap_or_default();
        let (p, n) = pf.array(at(0x20));
        let track_to_bone = match p {
            Some(p) => (0..n).map(|i| i16::from_le_bytes([pf.at(p)[2 * i], pf.at(p)[2 * i + 1]])).collect(),
            None => vec![],
        };
        let blend_hint = pf.at(obj).get(0x50).copied().filter(|&h| h <= 2).unwrap_or(0);
        Binding { skeleton_name, track_to_bone, blend_hint }
    }
}

/// hkaDefaultAnimatedReferenceFrame (root motion) [I layout, 2013 x64: up @0x20, forward @0x30,
/// duration @0x40, hkArray<hkVector4> samples @0x48 = (x, y, z, yaw) per frame relative to the
/// clip start; checked by `sddump animations` (sample count vs frames, finite values)].
#[derive(Debug, Clone)]
pub struct RootMotion {
    pub up: [f32; 4],
    pub forward: [f32; 4],
    pub duration: f32,
    pub samples: Vec<[f32; 4]>,
}

impl RootMotion {
    pub fn read(pf: &Packfile, obj: Ptr) -> Option<RootMotion> {
        let o = pf.at(obj);
        if o.len() < 0x58 {
            return None;
        }
        let v4 = |off: usize| [f32a(o, off), f32a(o, off + 4), f32a(o, off + 8), f32a(o, off + 12)];
        let (p, n) = pf.array(Ptr { section: obj.section, offset: obj.offset + 0x48 });
        let samples = match p {
            Some(p) => {
                let b = pf.at(p);
                (0..n).map(|i| [f32a(b, i * 16), f32a(b, i * 16 + 4), f32a(b, i * 16 + 8), f32a(b, i * 16 + 12)]).collect()
            }
            None => vec![],
        };
        Some(RootMotion { up: v4(0x20), forward: v4(0x30), duration: f32a(o, 0x40), samples })
    }

    /// Linear interpolation of the (x, y, z, yaw) sample at `time`.
    pub fn at(&self, time: f32) -> [f32; 4] {
        let n = self.samples.len();
        if n == 0 {
            return [0.0; 4];
        }
        if n == 1 || self.duration <= 0.0 {
            return self.samples[0];
        }
        let f = (time / self.duration).clamp(0.0, 1.0) * (n - 1) as f32;
        let i = (f as usize).min(n - 2);
        let k = f - i as f32;
        let (a, b) = (self.samples[i], self.samples[i + 1]);
        [0, 1, 2, 3].map(|c| a[c] + (b[c] - a[c]) * k)
    }
}
