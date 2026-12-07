//! Game audio: Audiokinetic Wwise data of Sleeping Dogs DE (`Data\Audio\SD2\*.pck`).
//!
//! Formats (all [N] from the game bytes unless tagged):
//! - File packages `SFX.pck` (2.16 GB) and `English(US).pck` (0.99 GB): magic `AKPK`, u32 header
//!   size, u32 version 1, u32 sizes of the language map / bank LUT / stream LUT, then the three
//!   tables. LUT = u32 count + 24-byte entries {id, block_size, size, pad, start_block, lang_id};
//!   file offset = start_block * block_size (block size is 1 in both files). SFX: 759 banks + 1,842
//!   streamed files; English: 4 banks + 42,884 streamed files (dialogue).
//! - SoundBanks: `BKHD` version 88 (Wwise 2012.x, all 763 banks), `DIDX` {wem id, offset, size}
//!   into `DATA`, `HIRC` objects {u8 type, u32 size, body}. BKHD `bFeedbackInBank` = 1, so every
//!   NodeBaseParams ends with a feedback bus id.
//! - HIRC v88 layouts follow wwiser (bnnm, `wparser.py`, `v <= 89` branches). Validator: the
//!   prototype parser (`tools/proto/wwise/nodes.py`) consumes EXACTLY every byte of all 21,945 sounds,
//!   4,853 actions, 3,552 events, 5,989 random/sequence, 1,771 switch, 1,247 actor-mixer and 904
//!   layer (blend) containers of both packages; Rust code here is a transcription of it.
//! - Media: every wem is RIFF/WAVE, fmt tag 0xFFFF (Wwise Vorbis), fmt size 0x42 with the `vorb`
//!   block inside fmt at +0x18; setup packet uses external codebooks (aoTuV 6.03 packed library
//!   from ww2ogg, BSD, `data/ww2ogg/`), packets carry 2-byte headers (no granule) and are
//!   "modified" (packet-type and window bits stripped). Rebuilt here into standard Vorbis
//!   ident/setup/audio packets (port of hcs64 ww2ogg `wwriff.cpp`, `codebook.cpp`) and decoded
//!   with lewton's packet API. Prototype (`tools/proto/wwise/wem.py`, same algorithm, Ogg-wrapped)
//!   rebuilt 11,643 / 11,643 RIFF wems sampled from both packages (in-bank + 600 streamed; 41
//!   DIDX entries are 0-/1024-byte prefetch stubs, not RIFF) and ffmpeg decoded every checked one
//!   with no errors at the wem's sample count (1/2/3/4/6 channels, 48 kHz).
//! - Names: event / bank / switch ids = FNV-1 32 of the lower-case name (`fnv1`). Exe string
//!   literals name 147 events (e.g. `play_gunshot_single_p`, `loc_footsteps_p`, `play_amb_city_2`,
//!   `play_station_%02u_track_%02u`); PropertySets carry WwiseID values directly (vehicle
//!   `engine_loop`, `skid_event_init`, weapon `AudioWeaponType` = switch value of the gunshot
//!   switch group 0xEAFBB478).
//! - [voices] Dialogue Events (HIRC type 15, 17 objects): `d_tags` (0xFE15D2F1, bank
//!   0x0C319FD4) is the character vocal-reaction tree, 5 levels VOICE_TAGS / ACTION_TYPE /
//!   INTENSITIES / WEAPON_TYPE / VARIATION (names: data\audio\sd2_audiotag.xml +
//!   sd2_soundbanksinfo.xml); 23 voices (MAN_1/2, GIRL_1/2, OLD_MAN, OLD_LADY, THUG_1..4, WEI,
//!   ...), 73 action types, 828 leaves -> random containers of SFX-package wems.
//!   `play_ambient` / `play_combat` / `play_yelling` / police dialogue events (bank 0x73F3D9C4)
//!   are depth-0 trees ending in External Source sounds (plugin 0x00080001): the spoken lines
//!   (English(US).pck streams) are chosen by the game at run time (`ExternalSourceInfo`), the
//!   id table for that is not found yet.

use std::collections::HashMap;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

/// Wwise short-id hash: FNV-1 32-bit over the lower-cased name [N: matches 147 exe event names].
pub fn fnv1(name: &str) -> u32 {
    let mut h: u32 = 2_166_136_261;
    for c in name.bytes() {
        h = h.wrapping_mul(16_777_619);
        h ^= c.to_ascii_lowercase() as u32;
    }
    h
}

fn u16_at(b: &[u8], o: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(o..o + 2)?.try_into().ok()?))
}
fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?))
}

// ---------------------------------------------------------------------------------------------
// AKPK file package

#[derive(Clone, Copy, Debug)]
pub struct PckEntry {
    pub id: u32,
    pub offset: u64,
    pub size: u32,
    pub lang: u32,
}

pub struct Pck {
    pub path: PathBuf,
    pub langs: Vec<(u32, String)>,
    pub banks: Vec<PckEntry>,
    pub streams: Vec<PckEntry>,
    file: Mutex<File>,
}

impl Pck {
    pub fn open(path: &Path) -> io::Result<Pck> {
        let bad = |m: &str| io::Error::new(io::ErrorKind::InvalidData, format!("{}: {m}", path.display()));
        let mut f = File::open(path)?;
        let mut h = [0u8; 8];
        f.read_exact(&mut h)?;
        if &h[0..4] != b"AKPK" {
            return Err(bad("not an AKPK file package"));
        }
        let hs = u32::from_le_bytes(h[4..8].try_into().unwrap()) as usize;
        let mut b = vec![0u8; hs];
        f.read_exact(&mut b)?;
        let (Some(ver), Some(lm), Some(bk), Some(st)) = (u32_at(&b, 0), u32_at(&b, 4), u32_at(&b, 8), u32_at(&b, 12)) else {
            return Err(bad("short header"));
        };
        if ver != 1 {
            return Err(bad("AKPK version != 1"));
        }
        let (lm, bk, st) = (lm as usize, bk as usize, st as usize);
        let mut o = 16;
        let lmb = b.get(o..o + lm).ok_or_else(|| bad("language map"))?;
        let mut langs = Vec::new();
        let n = u32_at(lmb, 0).unwrap_or(0) as usize;
        for i in 0..n {
            let (Some(off), Some(id)) = (u32_at(lmb, 4 + 8 * i), u32_at(lmb, 8 + 8 * i)) else { break };
            let mut s = String::new();
            let mut p = off as usize;
            while let Some(c) = u16_at(lmb, p) {
                if c == 0 {
                    break;
                }
                s.push(char::from_u32(c as u32).unwrap_or('?'));
                p += 2;
            }
            langs.push((id, s));
        }
        o += lm;
        let lut = |t: &[u8]| -> Vec<PckEntry> {
            let n = u32_at(t, 0).unwrap_or(0) as usize;
            (0..n)
                .filter_map(|i| {
                    let e = 4 + 24 * i;
                    let (id, block, size, start, lang) = (u32_at(t, e)?, u32_at(t, e + 4)?, u32_at(t, e + 8)?, u32_at(t, e + 16)?, u32_at(t, e + 20)?);
                    Some(PckEntry { id, offset: start as u64 * block.max(1) as u64, size, lang })
                })
                .collect()
        };
        let banks = lut(b.get(o..o + bk).ok_or_else(|| bad("bank LUT"))?);
        o += bk;
        let streams = lut(b.get(o..o + st).ok_or_else(|| bad("stream LUT"))?);
        Ok(Pck { path: path.to_path_buf(), langs, banks, streams, file: Mutex::new(f) })
    }

    pub fn read(&self, offset: u64, size: u32) -> io::Result<Vec<u8>> {
        let mut f = self.file.lock().map_err(|_| io::Error::other("pck lock poisoned"))?;
        f.seek(SeekFrom::Start(offset))?;
        let mut v = vec![0u8; size as usize];
        f.read_exact(&mut v)?;
        Ok(v)
    }

    /// Bank sections without DATA: (bank id, bank version, HIRC body, DIDX entries as absolute
    /// (wem id, file offset, size)).
    fn scan_bank(&self, e: &PckEntry) -> io::Result<(u32, u32, Vec<u8>, Vec<(u32, u64, u32)>)> {
        let mut f = self.file.lock().map_err(|_| io::Error::other("pck lock poisoned"))?;
        let end = e.offset + e.size as u64;
        let mut p = e.offset;
        let (mut id, mut ver) = (e.id, 0u32);
        let mut hirc = Vec::new();
        let mut didx = Vec::new();
        let mut data_at = None;
        while p + 8 <= end {
            f.seek(SeekFrom::Start(p))?;
            let mut h = [0u8; 8];
            f.read_exact(&mut h)?;
            let sz = u32::from_le_bytes(h[4..8].try_into().unwrap());
            let body = p + 8;
            match &h[0..4] {
                b"BKHD" | b"DIDX" | b"HIRC" => {
                    let mut v = vec![0u8; sz as usize];
                    f.read_exact(&mut v)?;
                    match &h[0..4] {
                        b"BKHD" => {
                            ver = u32_at(&v, 0).unwrap_or(0);
                            id = u32_at(&v, 4).unwrap_or(id);
                        }
                        b"DIDX" => didx = v,
                        _ => hirc = v,
                    }
                }
                b"DATA" => data_at = Some(body),
                _ => {}
            }
            p = body + sz as u64;
        }
        let mut media = Vec::new();
        if let Some(d) = data_at {
            for k in 0..didx.len() / 12 {
                let (Some(w), Some(o), Some(s)) = (u32_at(&didx, 12 * k), u32_at(&didx, 12 * k + 4), u32_at(&didx, 12 * k + 8)) else { break };
                media.push((w, d + o as u64, s));
            }
        }
        Ok((id, ver, hirc, media))
    }
}

// ---------------------------------------------------------------------------------------------
// HIRC (bank version 88)

/// RTPC graph point (x = game parameter value, y = parameter value, interpolation).
pub type Curve = Vec<(f32, f32, u32)>;

/// Piecewise curve evaluation. Interpolation 9 (Constant) holds the left value; every other
/// shape is evaluated linearly [I: shapes Log/Exp/S approximated].
pub fn eval_curve(c: &Curve, x: f32) -> f32 {
    let Some(first) = c.first() else { return 0.0 };
    if x <= first.0 {
        return first.1;
    }
    for w in c.windows(2) {
        let (a, b) = (w[0], w[1]);
        if x <= b.0 {
            if a.2 == 9 || b.0 <= a.0 {
                return a.1;
            }
            let t = (x - a.0) / (b.0 - a.0);
            return a.1 + (b.1 - a.1) * t;
        }
    }
    c.last().map(|l| l.1).unwrap_or(0.0)
}

#[derive(Clone, Debug)]
pub struct Rtpc {
    /// game parameter id (FNV-1 of its name)
    pub game_param: u32,
    /// AkRTPC_ParameterID (v88): 0 Volume, 2 Pitch, 3 LPF ...
    pub param: u32,
    /// AkCurveScaling: 0 none, 2 dB
    pub scaling: u8,
    pub curve: Curve,
}

#[derive(Clone, Debug, Default)]
pub struct Props {
    /// prop 0x00 Volume (dB)
    pub volume: f32,
    /// prop 0x02 Pitch (cents)
    pub pitch: f32,
    /// prop 0x03 LPF (0..100)
    pub lpf: f32,
    /// prop 0x07 Loop: Some(0) = infinite, Some(n) = n plays
    pub looping: Option<i32>,
    /// prop 0x0E DelayTime (ms, actions)
    pub delay_ms: i32,
    /// ranged modifiers (min, max) of volume / pitch
    pub volume_rand: (f32, f32),
    pub pitch_rand: (f32, f32),
}

#[derive(Clone, Debug, Default)]
pub struct NodeBase {
    pub bus: u32,
    pub parent: u32,
    pub props: Props,
    pub rtpcs: Vec<Rtpc>,
    /// positioning overrides parent and enables 3D
    pub is3d: bool,
    pub attenuation: u32,
}

#[derive(Clone, Debug)]
pub struct LayerDef {
    pub rtpcs: Vec<Rtpc>,
    /// crossfade game parameter
    pub xfade_param: u32,
    /// child -> crossfade curve (linear gain 0..1)
    pub assocs: Vec<(u32, Curve)>,
}

#[derive(Clone, Debug)]
pub enum Node {
    Sound { base: NodeBase, plugin: u32, stream: u32, src: u32, file: u32 },
    RanSeq { base: NodeBase, children: Vec<u32>, playlist: Vec<(u32, i32)>, loop_count: u16, random: u8, mode: u8, continuous: bool },
    Switch { base: NodeBase, group: u32, default: u32, switches: Vec<(u32, Vec<u32>)>, children: Vec<u32> },
    Layer { base: NodeBase, children: Vec<u32>, layers: Vec<LayerDef> },
    ActorMixer { base: NodeBase, children: Vec<u32> },
    MusicSegment { base: NodeBase, children: Vec<u32> },
    MusicTrack { plugin: u32, stream: u32, src: u32 },
    Event { actions: Vec<u32> },
    Action { kind: u16, target: u32, bank: u32, props: Props },
    /// [voices] HIRC type 15 Dialogue Event (v88): argument groups (one per tree level) and the
    /// flattened decision tree, node 0 = root.
    Dialogue { groups: Vec<u32>, mode: u8, tree: Vec<DNode> },
    Other(u8),
}

/// [voices] Decision-tree node of a Dialogue Event [N wwiser AkDecisionTree, v88]: `key` = the
/// argument value of this branch (0 = `*` wildcard); inner nodes hold `children_idx` /
/// `children_count` into the flat array, leaves (at tree depth) hold the audio node id.
#[derive(Clone, Copy, Debug)]
pub struct DNode {
    pub key: u32,
    /// leaf: audio node id; inner: u16 first child index | u16 child count << 16
    pub value: u32,
    pub weight: u16,
    pub probability: u16,
}

impl Node {
    pub fn base(&self) -> Option<&NodeBase> {
        match self {
            Node::Sound { base, .. } | Node::RanSeq { base, .. } | Node::Switch { base, .. } | Node::Layer { base, .. } | Node::ActorMixer { base, .. } | Node::MusicSegment { base, .. } => Some(base),
            _ => None,
        }
    }
}

struct R<'a> {
    b: &'a [u8],
    p: usize,
}

impl<'a> R<'a> {
    fn u8(&mut self) -> Option<u8> {
        let v = *self.b.get(self.p)?;
        self.p += 1;
        Some(v)
    }
    fn u16(&mut self) -> Option<u16> {
        let v = u16_at(self.b, self.p)?;
        self.p += 2;
        Some(v)
    }
    fn u32(&mut self) -> Option<u32> {
        let v = u32_at(self.b, self.p)?;
        self.p += 4;
        Some(v)
    }
    fn f32(&mut self) -> Option<f32> {
        self.u32().map(f32::from_bits)
    }
    /// Upper bound for a preallocation of `n` items of at least `min_size` bytes each: a bad
    /// count (misread field) must not allocate past the bytes that are left.
    fn cap(&self, n: usize, min_size: usize) -> usize {
        n.min(self.b.len().saturating_sub(self.p) / min_size.max(1))
    }
    fn skip(&mut self, n: usize) -> Option<()> {
        if self.p + n > self.b.len() {
            return None;
        }
        self.p += n;
        Some(())
    }
    fn curve(&mut self, n: usize) -> Option<Curve> {
        (0..n).map(|_| Some((self.f32()?, self.f32()?, self.u32()?))).collect()
    }
}

fn read_props(r: &mut R, p: &mut Props) -> Option<()> {
    let n = r.u8()? as usize;
    let ids: Vec<u8> = (0..n).map(|_| r.u8()).collect::<Option<_>>()?;
    for id in ids {
        let raw = r.u32()?;
        let f = f32::from_bits(raw);
        match id {
            0x00 => p.volume = f,
            0x02 => p.pitch = f,
            0x03 => p.lpf = f,
            0x07 => p.looping = Some(raw as i32),
            0x0E => p.delay_ms = raw as i32,
            _ => {}
        }
    }
    let n = r.u8()? as usize;
    let ids: Vec<u8> = (0..n).map(|_| r.u8()).collect::<Option<_>>()?;
    for id in ids {
        let (lo, hi) = (r.f32()?, r.f32()?);
        match id {
            0x00 => p.volume_rand = (lo, hi),
            0x02 => p.pitch_rand = (lo, hi),
            _ => {}
        }
    }
    Some(())
}

fn read_rtpcs(r: &mut R) -> Option<Vec<Rtpc>> {
    let n = r.u16()? as usize;
    let mut v = Vec::with_capacity(r.cap(n, 15));
    for _ in 0..n {
        let game_param = r.u32()?;
        let param = r.u32()?;
        let _curve_id = r.u32()?;
        let scaling = r.u8()?;
        let np = r.u16()? as usize;
        let curve = r.curve(np)?;
        v.push(Rtpc { game_param, param, scaling, curve });
    }
    Some(v)
}

/// CAkParameterNodeBase::SetNodeBaseParams, v88 with feedback.
fn node_base(r: &mut R) -> Option<NodeBase> {
    let mut nb = NodeBase::default();
    r.u8()?; // bIsOverrideParentFX
    let nfx = r.u8()? as usize;
    if nfx > 0 {
        r.u8()?; // bitsFXBypass
        r.skip(7 * nfx)?; // {u8 index, u32 fx id, u8 shareset, u8 rendered}
    }
    nb.bus = r.u32()?;
    nb.parent = r.u32()?;
    r.u8()?; // bPriorityOverrideParent
    r.u8()?; // bPriorityApplyDistFactor
    read_props(r, &mut nb.props)?;
    // positioning
    let pos = r.u8()?;
    let mut has3d = false;
    if pos & 1 != 0 {
        let has2d = r.u8()?;
        has3d = r.u8()? != 0;
        if has2d != 0 {
            r.u8()?; // bPositioningEnablePanner
        }
    }
    if pos & 1 != 0 && has3d {
        let etype = r.u32()? & 3;
        nb.attenuation = r.u32()?;
        r.u8()?; // bIsSpatialized
        if etype != 1 {
            // user-defined automation path
            r.u32()?; // ePathMode
            r.u8()?; // bIsLooping
            r.u32()?; // TransitionTime
            r.u8()?; // bFollowOrientation
            let nv = r.u32()? as usize;
            r.skip(16 * nv)?;
            let npl = r.u32()? as usize;
            r.skip(8 * npl)?;
            r.skip(8 * npl)?; // Ak3DAutomationParams {x, y range}
        } else {
            r.u8()?; // bIsDynamic
        }
    }
    nb.is3d = pos & 1 != 0 && has3d;
    // aux sends
    r.u8()?;
    r.u8()?;
    r.u8()?;
    if r.u8()? != 0 {
        r.skip(16)?;
    }
    // AdvSettingsParams (v73..89): 13 bytes [N wwiser: queue u8, kill newest u8, use virtual u8,
    // u16 max instances, global limit u8, below threshold u8, 2 override u8, 4 HDR/loudness u8].
    // Was 12 here (Python prototype had 13): 12,642 objects failed and 21,215 sounds parsed as
    // garbage in the first Rust run; now every fully parsed type must end exactly (see below).
    r.skip(13)?;
    // state chunk
    let ng = r.u32()? as usize;
    for _ in 0..ng {
        r.u32()?;
        r.u8()?;
        let ns = r.u16()? as usize;
        r.skip(8 * ns)?;
    }
    nb.rtpcs = read_rtpcs(r)?;
    r.u32()?; // feedback bus id (bFeedbackInBank = 1 in every SD bank)
    Some(nb)
}

fn children(r: &mut R) -> Option<Vec<u32>> {
    let n = r.u32()? as usize;
    (0..n).map(|_| r.u32()).collect()
}

/// AkBankSourceData v88: (plugin, stream type, source id, file id).
fn source(r: &mut R) -> Option<(u32, u32, u32, u32)> {
    let plugin = r.u32()?;
    let stream = r.u32()?;
    let src = r.u32()?;
    let file = r.u32()?;
    if stream != 1 {
        r.u32()?; // uFileOffset
        r.u32()?; // uInMemoryMediaSize
    }
    r.u8()?; // uSourceBits
    if matches!(plugin & 0xF, 2 | 5) {
        let ps = r.u32()? as usize;
        r.skip(ps)?;
    }
    Some((plugin, stream, src, file))
}

/// Parse one HIRC object body (starting with its id). `None` = truncated / malformed.
pub fn parse_node(ty: u8, b: &[u8]) -> Option<(u32, Node)> {
    let mut r = R { b, p: 0 };
    let id = r.u32()?;
    let n = match ty {
        2 => {
            let (plugin, stream, src, file) = source(&mut r)?;
            let base = node_base(&mut r)?;
            Node::Sound { base, plugin, stream, src, file }
        }
        3 => {
            let kind = r.u16()?;
            let target = r.u32()?;
            r.u8()?; // bIsBus
            let mut props = Props::default();
            read_props(&mut r, &mut props)?;
            let mut bank = 0;
            if kind >> 8 == 4 {
                r.u8()?; // fade curve
                bank = r.u32()?;
            }
            Node::Action { kind, target, bank, props }
        }
        4 => {
            let n = r.u32()? as usize;
            Node::Event { actions: (0..n).map(|_| r.u32()).collect::<Option<_>>()? }
        }
        5 => {
            let base = node_base(&mut r)?;
            let loop_count = r.u16()?;
            r.u16()?; // loop mod min
            r.u16()?; // loop mod max
            r.skip(12)?; // transition time + mods
            r.u16()?; // avoid repeat count
            r.u8()?; // transition mode
            let random = r.u8()?;
            let mode = r.u8()?;
            r.u8()?; // _bIsUsingWeight
            r.u8()?; // bResetPlayListAtEachPlay
            r.u8()?; // bIsRestartBackward
            let continuous = r.u8()? != 0;
            r.u8()?; // bIsGlobal
            let children = children(&mut r)?;
            let n = r.u16()? as usize;
            let playlist: Vec<(u32, i32)> = (0..n).map(|_| Some((r.u32()?, r.u32()? as i32))).collect::<Option<_>>()?;
            Node::RanSeq { base, children, playlist, loop_count, random, mode, continuous }
        }
        6 => {
            let base = node_base(&mut r)?;
            r.u32()?; // eGroupType
            let group = r.u32()?;
            let default = r.u32()?;
            r.u8()?; // bIsContinuousValidation
            let children = children(&mut r)?;
            let n = r.u32()? as usize;
            let mut switches: Vec<(u32, Vec<u32>)> = Vec::with_capacity(r.cap(n, 8));
            for _ in 0..n {
                let s = r.u32()?;
                let k = r.u32()? as usize;
                switches.push((s, (0..k).map(|_| r.u32()).collect::<Option<_>>()?));
            }
            // AkSwitchNodeParams v88: node id, 2 flags, u32 on-switch mode, fade out, fade in
            let np = r.u32()? as usize;
            r.skip(np.checked_mul(18)?)?;
            Node::Switch { base, group, default, switches, children }
        }
        7 => {
            let base = node_base(&mut r)?;
            Node::ActorMixer { base, children: children(&mut r)? }
        }
        9 => {
            let base = node_base(&mut r)?;
            let children = children(&mut r)?;
            let nl = r.u32()? as usize;
            let mut layers = Vec::with_capacity(r.cap(nl, 8));
            for _ in 0..nl {
                r.u32()?; // layer id
                let rtpcs = read_rtpcs(&mut r)?;
                let xfade_param = r.u32()?;
                let na = r.u32()? as usize;
                let mut assocs = Vec::with_capacity(r.cap(na, 4));
                for _ in 0..na {
                    let child = r.u32()?;
                    let np = r.u32()? as usize;
                    assocs.push((child, r.curve(np)?));
                }
                layers.push(LayerDef { rtpcs, xfade_param, assocs });
            }
            Node::Layer { base, children, layers }
        }
        10 => {
            let base = node_base(&mut r)?;
            Node::MusicSegment { base, children: children(&mut r)? }
        }
        11 => {
            let n = r.u32()?;
            if n == 0 {
                return Some((id, Node::Other(ty)));
            }
            let (plugin, stream, src, _file) = source(&mut r)?;
            Node::MusicTrack { plugin, stream, src }
        }
        // [voices] Dialogue Event v88 [N: all 17 objects of both packages consumed exactly by
        // the prototype]: u8 probability, u32 tree depth, depth x u32 argument group, depth x
        // u8 group type, u32 tree data size, u8 mode (0 best match, 1 weighted), then
        // size / 12 nodes {u32 key, u32 audio node | u16 idx + u16 count, u16 weight, u16 prob}
        15 => {
            r.u8()?; // probability
            let depth = r.u32()? as usize;
            let groups: Vec<u32> = (0..r.cap(depth, 5)).map(|_| r.u32()).collect::<Option<_>>()?;
            if groups.len() != depth {
                return None;
            }
            r.skip(depth)?; // group types
            let size = r.u32()? as usize;
            let mode = r.u8()?;
            if size % 12 != 0 {
                return None;
            }
            let n = r.cap(size / 12, 12);
            if n != size / 12 {
                return None;
            }
            let tree: Vec<DNode> = (0..n).map(|_| Some(DNode { key: r.u32()?, value: r.u32()?, weight: r.u16()?, probability: r.u16()? })).collect::<Option<_>>()?;
            Node::Dialogue { groups, mode, tree }
        }
        t => Node::Other(t),
    };
    // Types parsed to their end must consume the object exactly (catches layout drift instead of
    // keeping misaligned garbage). Non-play actions, music segments/tracks stop early by design.
    let full = matches!(ty, 2 | 4 | 5 | 6 | 7 | 9 | 15) || matches!(&n, Node::Action { kind, .. } if kind >> 8 == 4);
    if full && r.p != b.len() {
        return None;
    }
    Some((id, n))
}

// ---------------------------------------------------------------------------------------------
// Sound database + event resolution

#[derive(Clone, Copy, Debug)]
pub struct MediaLoc {
    pub pck: usize,
    pub offset: u64,
    pub size: u32,
}

#[derive(Default, Debug, Clone)]
pub struct DbStats {
    pub banks: usize,
    pub bad_banks: usize,
    pub nodes: usize,
    pub bad_nodes: usize,
    /// unparsed objects per HIRC type
    pub bad_by_type: std::collections::BTreeMap<u8, usize>,
    pub events: usize,
    /// [voices] HIRC type 15 Dialogue Events
    pub dialogues: usize,
    pub media: usize,
    pub streams: usize,
}

pub struct SoundDb {
    pub pcks: Vec<Pck>,
    pub nodes: HashMap<u32, Node>,
    /// in-bank wems (DIDX) by wem id
    pub media: HashMap<u32, MediaLoc>,
    /// streamed wems by id (first package that has it)
    pub streams: HashMap<u32, MediaLoc>,
    pub stats: DbStats,
}

/// One playable sound produced by an event, with everything needed to drive it per frame.
#[derive(Clone, Debug)]
pub struct Voice {
    pub sound: u32,
    pub src: u32,
    /// summed static volume (dB) incl. random modifiers and ancestors
    pub volume_db: f32,
    /// summed static pitch (cents)
    pub pitch_cents: f32,
    pub looping: bool,
    pub delay: f32,
    /// all volume / pitch RTPCs on the path (target ancestors + container chain + sound)
    pub rtpcs: Vec<Rtpc>,
    /// blend-container crossfade curves on the path: (game parameter, curve)
    pub xfade: Vec<(u32, Curve)>,
    pub is3d: bool,
    /// a random/sequence container with infinite loop count on the path: re-resolve it when
    /// this voice finishes (continuous playlists such as ambience beds)
    pub chain: Option<u32>,
}

impl Voice {
    /// (linear gain, playback speed) for the current game parameter values.
    pub fn eval(&self, gp: &dyn Fn(u32) -> Option<f32>) -> (f32, f32) {
        let mut db = self.volume_db;
        let mut gain = 1.0f32;
        let mut cents = self.pitch_cents;
        for r in &self.rtpcs {
            let Some(x) = gp(r.game_param) else { continue };
            let y = eval_curve(&r.curve, x);
            match (r.param, r.scaling) {
                // dB-scaled volume curves are stored normalised in -1..0 (-1 = silent) [I]
                (0, 2) => gain *= (1.0 + y).clamp(0.0, 1.0),
                (0, _) => db += y,
                (2, _) => cents += y,
                _ => {}
            }
        }
        for (p, c) in &self.xfade {
            if let Some(x) = gp(*p) {
                gain *= eval_curve(c, x).clamp(0.0, 1.0);
            }
        }
        (gain * 10f32.powf(db / 20.0), 2f32.powf(cents / 1200.0))
    }
}

struct Acc {
    volume_db: f32,
    pitch_cents: f32,
    rtpcs: Vec<Rtpc>,
    xfade: Vec<(u32, Curve)>,
    looping: bool,
    is3d: bool,
    chain: Option<u32>,
    delay: f32,
}

fn rnd(rng: &mut u64) -> u32 {
    // xorshift64*
    let mut x = *rng | 1;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *rng = x;
    (x.wrapping_mul(0x2545_F491_4F6C_DD1D) >> 32) as u32
}

/// [voices] Best-match descent of a Dialogue Event tree from node `i` at level `d` (root = level
/// 0); `want[d]` is the argument of level d + 1 (0 = unset). Returns the leaf index.
fn dialogue_pick(tree: &[DNode], want: &[u32], i: usize, d: usize) -> Option<usize> {
    if d == want.len() {
        return Some(i);
    }
    let n = tree.get(i)?;
    let (first, count) = ((n.value & 0xFFFF) as usize, (n.value >> 16) as usize);
    let kids = tree.get(first..first + count)?;
    let exact = if want[d] != 0 { kids.iter().position(|c| c.key == want[d]) } else { None };
    let wild = kids.iter().position(|c| c.key == 0);
    for k in [exact, wild].into_iter().flatten() {
        if let Some(leaf) = dialogue_pick(tree, want, first + k, d + 1) {
            return Some(leaf);
        }
    }
    None
}

fn rnd_range(rng: &mut u64, (lo, hi): (f32, f32)) -> f32 {
    if lo == 0.0 && hi == 0.0 {
        return 0.0;
    }
    lo + (hi - lo) * (rnd(rng) as f32 / u32::MAX as f32)
}

impl SoundDb {
    /// Open `<game>\data\Audio\SD2\SFX.pck` + `English(US).pck` and index every bank.
    pub fn open(game: &Path) -> io::Result<SoundDb> {
        let dir = game.join("data").join("Audio").join("SD2");
        let mut pcks = Vec::new();
        for n in ["SFX.pck", "English(US).pck"] {
            match Pck::open(&dir.join(n)) {
                Ok(p) => pcks.push(p),
                Err(e) if n == "SFX.pck" => return Err(e),
                Err(_) => {}
            }
        }
        let mut db = SoundDb { pcks, nodes: HashMap::new(), media: HashMap::new(), streams: HashMap::new(), stats: DbStats::default() };
        for (pi, p) in db.pcks.iter().enumerate() {
            for s in &p.streams {
                db.streams.entry(s.id).or_insert(MediaLoc { pck: pi, offset: s.offset, size: s.size });
            }
            for e in &p.banks {
                let Ok((_id, ver, hirc, media)) = p.scan_bank(e) else {
                    db.stats.bad_banks += 1;
                    continue;
                };
                if ver != 88 {
                    db.stats.bad_banks += 1;
                    continue;
                }
                db.stats.banks += 1;
                for (w, off, size) in media {
                    db.media.entry(w).or_insert(MediaLoc { pck: pi, offset: off, size });
                }
                let n = u32_at(&hirc, 0).unwrap_or(0) as usize;
                let mut o = 4;
                for _ in 0..n {
                    let (Some(&ty), Some(sz)) = (hirc.get(o), u32_at(&hirc, o + 1)) else { break };
                    let body = hirc.get(o + 5..o + 5 + sz as usize).unwrap_or(&[]);
                    o += 5 + sz as usize;
                    match parse_node(ty, body) {
                        Some((id, node)) => {
                            db.stats.nodes += 1;
                            if matches!(node, Node::Event { .. }) {
                                db.stats.events += 1;
                            }
                            if matches!(node, Node::Dialogue { .. }) {
                                db.stats.dialogues += 1;
                            }
                            db.nodes.entry(id).or_insert(node);
                        }
                        None => {
                            db.stats.bad_nodes += 1;
                            *db.stats.bad_by_type.entry(ty).or_default() += 1;
                        }
                    }
                }
            }
        }
        db.stats.media = db.media.len();
        db.stats.streams = db.streams.len();
        Ok(db)
    }

    pub fn has_event(&self, id: u32) -> bool {
        matches!(self.nodes.get(&id), Some(Node::Event { .. }))
    }

    /// Raw wem bytes: in-bank media first, then the streamed file (also for prefetch sounds).
    pub fn wem(&self, src: u32) -> Option<Vec<u8>> {
        for loc in [self.media.get(&src), self.streams.get(&src)].into_iter().flatten() {
            if let Some(p) = self.pcks.get(loc.pck) {
                if let Ok(v) = p.read(loc.offset, loc.size) {
                    if v.starts_with(b"RIFF") {
                        return Some(v);
                    }
                }
            }
        }
        None
    }

    /// Resolve an event's Play actions into voices. `switch(group)` returns the current switch
    /// value of a switch group (None = the container's default switch).
    pub fn resolve_event(&self, event: u32, switch: &dyn Fn(u32) -> Option<u32>, rng: &mut u64) -> Vec<Voice> {
        let mut out = Vec::new();
        let Some(Node::Event { actions }) = self.nodes.get(&event) else { return out };
        for a in actions {
            let Some(Node::Action { kind, target, props, .. }) = self.nodes.get(a) else { continue };
            // 0x04xx = Play (0x0403 Play on E/O) [N wwiser AkActionType]
            if kind >> 8 != 4 {
                continue;
            }
            let mut acc = self.ancestors(*target);
            acc.delay += props.delay_ms.max(0) as f32 / 1000.0;
            self.walk(*target, acc, switch, rng, &mut out, 0);
        }
        out
    }

    /// [voices] A Dialogue Event (HIRC type 15) with this id is loaded.
    pub fn has_dialogue(&self, id: u32) -> bool {
        matches!(self.nodes.get(&id), Some(Node::Dialogue { .. }))
    }

    /// [voices] Resolve a Dialogue Event: `arg(group)` = the argument value for that group
    /// (None / 0 = unset). Best-match walk [I: Wwise "best match" semantics as documented, not
    /// read from the runtime]: at each level the child whose key equals the argument wins, else
    /// the `*` child (key 0); a branch that dead-ends backtracks to the `*` sibling. The leaf's
    /// audio node is then walked like a Play action target (random / switch containers).
    /// Leaves with probability < 100 play with that chance.
    pub fn resolve_dialogue(&self, event: u32, arg: &dyn Fn(u32) -> Option<u32>, switch: &dyn Fn(u32) -> Option<u32>, rng: &mut u64) -> Vec<Voice> {
        let mut out = Vec::new();
        let Some(Node::Dialogue { groups, tree, .. }) = self.nodes.get(&event) else { return out };
        let want: Vec<u32> = groups.iter().map(|g| arg(*g).unwrap_or(0)).collect();
        let Some(leaf) = dialogue_pick(tree, &want, 0, 0) else { return out };
        let node = tree[leaf];
        if node.value == 0 || (node.probability < 100 && rnd(rng) % 100 >= node.probability as u32) {
            return out;
        }
        let acc = self.ancestors(node.value);
        self.walk(node.value, acc, switch, rng, &mut out, 0);
        out
    }

    /// Resolve a container/sound node directly (used to continue `Voice::chain`).
    pub fn resolve_node(&self, node: u32, switch: &dyn Fn(u32) -> Option<u32>, rng: &mut u64) -> Vec<Voice> {
        let mut out = Vec::new();
        let acc = self.ancestors(node);
        self.walk(node, acc, switch, rng, &mut out, 0);
        out
    }

    /// Volume / pitch / RTPCs inherited from the actor-mixer hierarchy above `node`.
    fn ancestors(&self, node: u32) -> Acc {
        let mut acc = Acc { volume_db: 0.0, pitch_cents: 0.0, rtpcs: Vec::new(), xfade: Vec::new(), looping: false, is3d: false, chain: None, delay: 0.0 };
        let mut p = self.nodes.get(&node).and_then(|n| n.base()).map(|b| b.parent).unwrap_or(0);
        let mut guard = 0;
        while p != 0 && guard < 32 {
            guard += 1;
            let Some(b) = self.nodes.get(&p).and_then(|n| n.base()) else { break };
            acc.volume_db += b.props.volume;
            acc.pitch_cents += b.props.pitch;
            acc.is3d |= b.is3d;
            acc.rtpcs.extend(b.rtpcs.iter().filter(|r| matches!(r.param, 0 | 2)).cloned());
            p = b.parent;
        }
        acc
    }

    fn walk(&self, id: u32, mut acc: Acc, switch: &dyn Fn(u32) -> Option<u32>, rng: &mut u64, out: &mut Vec<Voice>, depth: u32) {
        if depth > 24 {
            return;
        }
        let Some(node) = self.nodes.get(&id) else { return };
        if let Some(b) = node.base() {
            acc.volume_db += b.props.volume + rnd_range(rng, b.props.volume_rand);
            acc.pitch_cents += b.props.pitch + rnd_range(rng, b.props.pitch_rand);
            acc.is3d |= b.is3d;
            acc.rtpcs.extend(b.rtpcs.iter().filter(|r| matches!(r.param, 0 | 2)).cloned());
            if b.props.looping == Some(0) {
                acc.looping = true;
            }
        }
        let sub = |acc: &Acc| Acc {
            volume_db: acc.volume_db,
            pitch_cents: acc.pitch_cents,
            rtpcs: acc.rtpcs.clone(),
            xfade: acc.xfade.clone(),
            looping: acc.looping,
            is3d: acc.is3d,
            chain: acc.chain,
            delay: acc.delay,
        };
        match node {
            Node::Sound { plugin, src, .. } => {
                // codec plugins only (type 1); source plugins (silence / tone, 0x00650002 ...)
                // and external sources (0x00080001) have no wem
                if plugin & 0xF != 1 || plugin >> 16 == 0x0008 {
                    return;
                }
                out.push(Voice {
                    sound: id,
                    src: *src,
                    volume_db: acc.volume_db,
                    pitch_cents: acc.pitch_cents,
                    looping: acc.looping,
                    delay: acc.delay,
                    rtpcs: acc.rtpcs,
                    xfade: acc.xfade,
                    is3d: acc.is3d,
                    chain: acc.chain,
                });
            }
            Node::MusicTrack { plugin, src, .. } => {
                if plugin & 0xF != 1 {
                    return;
                }
                out.push(Voice {
                    sound: id,
                    src: *src,
                    volume_db: acc.volume_db,
                    pitch_cents: acc.pitch_cents,
                    looping: acc.looping,
                    delay: acc.delay,
                    rtpcs: acc.rtpcs,
                    xfade: acc.xfade,
                    is3d: acc.is3d,
                    chain: acc.chain,
                });
            }
            Node::RanSeq { children, playlist, loop_count, continuous, mode, .. } => {
                let items: Vec<(u32, i32)> = if playlist.is_empty() { children.iter().map(|&c| (c, 50_000)).collect() } else { playlist.clone() };
                if items.is_empty() {
                    return;
                }
                // eMode 0 = random (weighted), 1 = sequence [I: first item for sequences]
                let pick = if *mode == 0 {
                    let total: i64 = items.iter().map(|x| x.1.max(1) as i64).sum();
                    let mut t = (rnd(rng) as i64) % total.max(1);
                    let mut k = 0;
                    for (i, it) in items.iter().enumerate() {
                        t -= it.1.max(1) as i64;
                        if t < 0 {
                            k = i;
                            break;
                        }
                    }
                    k
                } else {
                    0
                };
                let mut a = sub(&acc);
                if *loop_count == 0 && *continuous && a.chain.is_none() {
                    a.chain = Some(id);
                } else if *loop_count == 0 {
                    a.looping = true;
                }
                self.walk(items[pick].0, a, switch, rng, out, depth + 1);
            }
            Node::Switch { group, default, switches, .. } => {
                let want = switch(*group).unwrap_or(*default);
                let list = switches
                    .iter()
                    .find(|(s, l)| *s == want && !l.is_empty())
                    .or_else(|| switches.iter().find(|(s, l)| *s == *default && !l.is_empty()))
                    .or_else(|| switches.iter().find(|(_, l)| !l.is_empty()));
                if let Some((_, l)) = list {
                    for &c in l {
                        self.walk(c, sub(&acc), switch, rng, out, depth + 1);
                    }
                }
            }
            Node::Layer { children, layers, .. } => {
                for &c in children {
                    let mut a = sub(&acc);
                    for l in layers {
                        if let Some((_, curve)) = l.assocs.iter().find(|(ch, _)| *ch == c) {
                            a.xfade.push((l.xfade_param, curve.clone()));
                            a.rtpcs.extend(l.rtpcs.iter().filter(|r| matches!(r.param, 0 | 2)).cloned());
                        }
                    }
                    self.walk(c, a, switch, rng, out, depth + 1);
                }
            }
            Node::ActorMixer { children, .. } | Node::MusicSegment { children, .. } => {
                for &c in children {
                    self.walk(c, sub(&acc), switch, rng, out, depth + 1);
                }
            }
            _ => {}
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Wwise Vorbis -> PCM

/// ww2ogg's packed aoTuV 6.03 codebook library (BSD-3, hcs64; see data/ww2ogg/COPYING).
static CODEBOOKS: &[u8] = include_bytes!("../data/ww2ogg/packed_codebooks_aoTuV_603.bin");

#[derive(Clone, Debug)]
pub struct Pcm {
    pub channels: u16,
    pub rate: u32,
    /// interleaved
    pub samples: Vec<i16>,
}

impl Pcm {
    /// Down-mix to at most `max` channels (Vorbis order: 3 = L C R, 5.1 = L C R Ls Rs LFE).
    pub fn downmix(&self, max: u16) -> Pcm {
        let ch = self.channels as usize;
        if ch <= max as usize || ch == 0 {
            return self.clone();
        }
        let frames = self.samples.len() / ch;
        let mut out = Vec::with_capacity(frames * max as usize);
        for f in 0..frames {
            let s = &self.samples[f * ch..f * ch + ch];
            let v = |i: usize| s.get(i).copied().unwrap_or(0) as f32;
            let (l, r) = match ch {
                3 => (v(0) + 0.7 * v(1), v(2) + 0.7 * v(1)),
                4 => (v(0) + 0.7 * v(2), v(1) + 0.7 * v(3)),
                5 | 6 => (v(0) + 0.7 * v(1) + 0.7 * v(3), v(2) + 0.7 * v(1) + 0.7 * v(4)),
                _ => (v(0), v(1)),
            };
            if max == 1 {
                out.push(((l + r) * 0.5).clamp(-32768.0, 32767.0) as i16);
            } else {
                out.push((l * 0.7).clamp(-32768.0, 32767.0) as i16);
                out.push((r * 0.7).clamp(-32768.0, 32767.0) as i16);
            }
        }
        Pcm { channels: max.min(2), rate: self.rate, samples: out }
    }

    pub fn duration(&self) -> f32 {
        if self.channels == 0 || self.rate == 0 {
            return 0.0;
        }
        self.samples.len() as f32 / self.channels as f32 / self.rate as f32
    }
}

struct BitR<'a> {
    d: &'a [u8],
    bit: usize,
}

impl BitR<'_> {
    fn r(&mut self, n: u32) -> Result<u32, String> {
        let mut v = 0u32;
        for i in 0..n {
            let byte = *self.d.get(self.bit >> 3).ok_or("bitstream truncated")?;
            if (byte >> (self.bit & 7)) & 1 != 0 {
                v |= 1 << i;
            }
            self.bit += 1;
        }
        Ok(v)
    }
}

#[derive(Default)]
struct BitW {
    out: Vec<u8>,
    bit: usize,
}

impl BitW {
    fn w(&mut self, v: u32, n: u32) {
        for i in 0..n {
            if self.bit & 7 == 0 {
                self.out.push(0);
            }
            if (v >> i) & 1 != 0 {
                if let Some(last) = self.out.last_mut() {
                    *last |= 1 << (self.bit & 7);
                }
            }
            self.bit += 1;
        }
    }
    fn header(&mut self, t: u32) {
        self.w(t, 8);
        for c in b"vorbis" {
            self.w(*c as u32, 8);
        }
    }
    /// copy n bits
    fn c(&mut self, r: &mut BitR, n: u32) -> Result<u32, String> {
        let v = r.r(n)?;
        self.w(v, n);
        Ok(v)
    }
}

fn ilog(mut v: u32) -> u32 {
    let mut r = 0;
    while v != 0 {
        r += 1;
        v >>= 1;
    }
    r
}

fn quantvals(entries: u32, dims: u32) -> u32 {
    if dims == 0 || entries == 0 {
        return 0;
    }
    let bits = ilog(entries);
    let mut vals = entries >> ((bits - 1) * (dims - 1) / dims);
    loop {
        let (mut acc, mut acc1) = (1u64, 1u64);
        for _ in 0..dims {
            acc *= vals as u64;
            acc1 *= vals as u64 + 1;
        }
        if acc <= entries as u64 && acc1 > entries as u64 {
            return vals;
        }
        if acc > entries as u64 {
            vals -= 1;
        } else {
            vals += 1;
        }
    }
}

fn codebook(i: u32) -> Result<&'static [u8], String> {
    let n = CODEBOOKS.len();
    let table = u32_at(CODEBOOKS, n - 4).ok_or("codebook table")? as usize;
    let count = (n - table) / 4;
    if i as usize + 1 >= count {
        return Err(format!("invalid codebook id {i}"));
    }
    let a = u32_at(CODEBOOKS, table + 4 * i as usize).ok_or("codebook offset")? as usize;
    let b = u32_at(CODEBOOKS, table + 4 * (i as usize + 1)).ok_or("codebook offset")? as usize;
    CODEBOOKS.get(a..b).ok_or_else(|| "codebook range".to_string())
}

/// codebook_library::rebuild: packed (4-bit dims, 14-bit entries) -> standard Vorbis codebook.
fn rebuild_codebook(r: &mut BitR, w: &mut BitW) -> Result<(), String> {
    let dims = r.r(4)?;
    let entries = r.r(14)?;
    w.w(0x564342, 24);
    w.w(dims, 16);
    w.w(entries, 24);
    let ordered = w.c(r, 1)?;
    if ordered != 0 {
        w.c(r, 5)?;
        let mut cur = 0;
        while cur < entries {
            let nb = ilog(entries - cur);
            let n = w.c(r, nb)?;
            cur += n;
            if n == 0 && nb == 0 {
                break;
            }
        }
        if cur > entries {
            return Err("codebook entry overflow".into());
        }
    } else {
        let cll = r.r(3)?;
        let sparse = r.r(1)?;
        if cll == 0 || cll > 5 {
            return Err("nonsense codeword length".into());
        }
        w.w(sparse, 1);
        for _ in 0..entries {
            let present = if sparse != 0 { w.c(r, 1)? } else { 1 };
            if present != 0 {
                let l = r.r(cll)?;
                w.w(l, 5);
            }
        }
    }
    let lt = r.r(1)?;
    w.w(lt, 4);
    if lt == 1 {
        w.c(r, 32)?;
        w.c(r, 32)?;
        let vl = w.c(r, 4)?;
        w.c(r, 1)?;
        for _ in 0..quantvals(entries, dims) {
            w.c(r, vl + 1)?;
        }
    }
    Ok(())
}

struct WemInfo<'a> {
    channels: u32,
    rate: u32,
    avg_bps: u32,
    samples: u32,
    mod_packets: bool,
    setup_off: usize,
    audio_off: usize,
    bs0: u32,
    bs1: u32,
    data: &'a [u8],
}

fn parse_wem(w: &[u8]) -> Result<WemInfo<'_>, String> {
    if w.len() < 12 || &w[0..4] != b"RIFF" || &w[8..12] != b"WAVE" {
        return Err("not RIFF/WAVE".into());
    }
    let mut o = 12;
    let (mut fmt, mut data) = (None, None);
    while o + 8 <= w.len() {
        let tag = &w[o..o + 4];
        let sz = u32_at(w, o + 4).unwrap_or(0) as usize;
        let body = (o + 8, sz);
        match tag {
            b"fmt " => fmt = Some(body),
            b"data" => data = Some(body),
            _ => {}
        }
        o += 8 + sz + (sz & 1);
    }
    let (fo, fs) = fmt.ok_or("no fmt chunk")?;
    let (doff, dsz) = data.ok_or("no data chunk")?;
    let tag = u16_at(w, fo).ok_or("fmt")?;
    if tag != 0xFFFF {
        return Err(format!("codec 0x{tag:04X} is not Wwise Vorbis"));
    }
    if fs != 0x42 {
        return Err(format!("unsupported Wwise Vorbis fmt size 0x{fs:X}"));
    }
    let v = fo + 0x18;
    let g = |o: usize| u32_at(w, o).ok_or_else(|| "vorb".to_string());
    let mod_signal = g(v + 4)?;
    let data = w.get(doff..(doff + dsz).min(w.len())).ok_or("data range")?;
    Ok(WemInfo {
        channels: u16_at(w, fo + 2).ok_or("fmt")? as u32,
        rate: g(fo + 4)?,
        avg_bps: g(fo + 8)?,
        samples: g(v)?,
        mod_packets: !matches!(mod_signal, 0x4A | 0x4B | 0x69 | 0x70),
        setup_off: g(v + 0x10)? as usize,
        audio_off: g(v + 0x14)? as usize,
        bs0: *w.get(v + 0x28).ok_or("vorb")? as u32,
        bs1: *w.get(v + 0x29).ok_or("vorb")? as u32,
        data,
    })
}

/// Rebuild (ident, setup, audio packets) of a Wwise Vorbis wem (bank v88 variant).
fn rebuild(info: &WemInfo) -> Result<(Vec<u8>, Vec<u8>, Vec<Vec<u8>>), String> {
    let chn = info.channels;
    let data = info.data;
    // identification
    let mut w = BitW::default();
    w.header(1);
    w.w(0, 32);
    w.w(chn, 8);
    w.w(info.rate, 32);
    w.w(0, 32);
    w.w(info.avg_bps.wrapping_mul(8), 32);
    w.w(0, 32);
    w.w(info.bs0, 4);
    w.w(info.bs1, 4);
    w.w(1, 1);
    let ident = w.out;
    // setup
    let so = info.setup_off;
    let ssz = u16_at(data, so).ok_or("setup header")? as usize;
    let mut r = BitR { d: data, bit: (so + 2) * 8 };
    let mut w = BitW::default();
    w.header(5);
    let ncb = w.c(&mut r, 8)? + 1;
    for _ in 0..ncb {
        let id = r.r(10)?;
        let cb = codebook(id)?;
        rebuild_codebook(&mut BitR { d: cb, bit: 0 }, &mut w)?;
    }
    w.w(0, 6); // time count - 1
    w.w(0, 16); // dummy time value
    let nfl = w.c(&mut r, 6)? + 1;
    for _ in 0..nfl {
        w.w(1, 16); // floor type 1
        let parts = w.c(&mut r, 5)?;
        let mut pcl = Vec::with_capacity(parts as usize);
        for _ in 0..parts {
            pcl.push(w.c(&mut r, 4)?);
        }
        let maxc = pcl.iter().copied().max().unwrap_or(0);
        let mut cdim = Vec::with_capacity(maxc as usize + 1);
        for _ in 0..=maxc {
            cdim.push(w.c(&mut r, 3)? + 1);
            let sub = w.c(&mut r, 2)?;
            if sub != 0 {
                let mb = w.c(&mut r, 8)?;
                if mb >= ncb {
                    return Err("invalid floor1 masterbook".into());
                }
            }
            for _ in 0..(1u32 << sub) {
                w.c(&mut r, 8)?;
            }
        }
        w.c(&mut r, 2)?; // multiplier - 1
        let rb = w.c(&mut r, 4)?;
        for &c in &pcl {
            for _ in 0..cdim[c as usize] {
                w.c(&mut r, rb)?;
            }
        }
    }
    let nres = w.c(&mut r, 6)? + 1;
    for _ in 0..nres {
        let rt = r.r(2)?;
        if rt > 2 {
            return Err("invalid residue type".into());
        }
        w.w(rt, 16);
        w.c(&mut r, 24)?;
        w.c(&mut r, 24)?;
        w.c(&mut r, 24)?;
        let ncls = w.c(&mut r, 6)? + 1;
        let book = w.c(&mut r, 8)?;
        if book >= ncb {
            return Err("invalid residue classbook".into());
        }
        let mut casc = Vec::with_capacity(ncls as usize);
        for _ in 0..ncls {
            let lo = w.c(&mut r, 3)?;
            let hi = if w.c(&mut r, 1)? != 0 { w.c(&mut r, 5)? } else { 0 };
            casc.push(hi * 8 + lo);
        }
        for c in casc {
            for k in 0..8 {
                if c & (1 << k) != 0 {
                    w.c(&mut r, 8)?;
                }
            }
        }
    }
    let nmap = w.c(&mut r, 6)? + 1;
    for _ in 0..nmap {
        w.w(0, 16); // mapping type 0
        let submaps = if w.c(&mut r, 1)? != 0 { w.c(&mut r, 4)? + 1 } else { 1 };
        if w.c(&mut r, 1)? != 0 {
            let steps = w.c(&mut r, 8)? + 1;
            let nb = ilog(chn.saturating_sub(1));
            for _ in 0..steps {
                w.c(&mut r, nb)?;
                w.c(&mut r, nb)?;
            }
        }
        if w.c(&mut r, 2)? != 0 {
            return Err("mapping reserved field nonzero".into());
        }
        if submaps > 1 {
            for _ in 0..chn {
                w.c(&mut r, 4)?;
            }
        }
        for _ in 0..submaps {
            w.c(&mut r, 8)?;
            w.c(&mut r, 8)?;
            w.c(&mut r, 8)?;
        }
    }
    let nmode = w.c(&mut r, 6)? + 1;
    let mut blockflag = Vec::with_capacity(nmode as usize);
    for _ in 0..nmode {
        blockflag.push(w.c(&mut r, 1)? != 0);
        w.w(0, 16); // window type
        w.w(0, 16); // transform type
        w.c(&mut r, 8)?; // mapping
    }
    w.w(1, 1); // framing
    let setup = w.out;
    let used = (r.bit - (so + 2) * 8).div_ceil(8);
    if used != ssz {
        return Err(format!("setup packet size mismatch ({used} != {ssz})"));
    }
    // audio packets
    let mode_bits = ilog(nmode - 1);
    let mut raw: Vec<&[u8]> = Vec::new();
    let mut o = info.audio_off;
    while o + 2 <= data.len() {
        let sz = u16_at(data, o).unwrap_or(0) as usize;
        let end = (o + 2 + sz).min(data.len());
        raw.push(&data[o + 2..end]);
        o += 2 + sz;
    }
    let mut packets = Vec::with_capacity(raw.len());
    let mut prev = false;
    for (i, p) in raw.iter().enumerate() {
        if !info.mod_packets || p.is_empty() {
            packets.push(p.to_vec());
            continue;
        }
        let mut r = BitR { d: p, bit: 0 };
        let mut w = BitW::default();
        w.w(0, 1); // packet type audio
        let mode = r.r(mode_bits)?;
        w.w(mode, mode_bits);
        let rem = r.r(8 - mode_bits)?;
        let long = *blockflag.get(mode as usize).ok_or("invalid mode")?;
        if long {
            let next = raw.get(i + 1).filter(|n| !n.is_empty()).map(|n| BitR { d: n, bit: 0 }.r(mode_bits).ok().and_then(|m| blockflag.get(m as usize).copied()).unwrap_or(false)).unwrap_or(false);
            w.w(prev as u32, 1);
            w.w(next as u32, 1);
        }
        prev = long;
        w.w(rem, 8 - mode_bits);
        for &c in &p[1..] {
            w.w(c as u32, 8);
        }
        packets.push(w.out);
    }
    Ok((ident, setup, packets))
}

/// Decode a Wwise Vorbis wem to 16-bit PCM.
pub fn decode_wem(wem: &[u8]) -> Result<Pcm, String> {
    let info = parse_wem(wem)?;
    let (ident, setup, packets) = rebuild(&info)?;
    let ih = lewton::header::read_header_ident(&ident).map_err(|e| format!("ident: {e:?}"))?;
    let sh = lewton::header::read_header_setup(&setup, ih.audio_channels, (ih.blocksize_0, ih.blocksize_1)).map_err(|e| format!("setup: {e:?}"))?;
    let mut pwr = lewton::audio::PreviousWindowRight::new();
    let ch = info.channels.max(1) as usize;
    let mut out: Vec<i16> = Vec::with_capacity(info.samples as usize * ch);
    for p in &packets {
        if p.is_empty() {
            continue;
        }
        let dec: Vec<Vec<i16>> = match lewton::audio::read_audio_packet(&ih, &sh, p, &mut pwr) {
            Ok(d) => d,
            Err(_) => continue, // a damaged packet only drops its own samples
        };
        let n = dec.first().map(|c| c.len()).unwrap_or(0);
        for k in 0..n {
            for c in 0..ch {
                out.push(dec.get(c).and_then(|v| v.get(k)).copied().unwrap_or(0));
            }
        }
    }
    out.truncate(info.samples as usize * ch);
    Ok(Pcm { channels: ch as u16, rate: info.rate, samples: out })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fnv1_exe_names() {
        // event ids found in SFX.pck HIRC for exe string literals
        assert_eq!(fnv1("play_gunshot_single_p"), 0x5EBE_ED1E);
        assert_eq!(fnv1("loc_footsteps_p"), 0x8447_004C);
        assert_eq!(fnv1("play_amb_city_2"), 0xFEE2_0BBB);
    }

    #[test]
    fn codebook_library() {
        // 599 books + end offset in the aoTuV 6.03 library
        assert!(codebook(0).is_ok());
        assert!(codebook(100_000).is_err());
    }

    #[test]
    fn curves() {
        let c: Curve = vec![(0.0, 1.0, 9), (900.0, 1.0, 2), (1500.0, 0.0, 9)];
        assert_eq!(eval_curve(&c, -5.0), 1.0);
        assert!((eval_curve(&c, 1200.0) - 0.5).abs() < 1e-5);
        assert_eq!(eval_curve(&c, 9000.0), 0.0);
    }
}
