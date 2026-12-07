//! [audio] Additive Wwise soundbanks for Sleeping Dogs DE (Wwise 2012.x, bank version 88).
//!
//!   sdpack audio-bank <spec.json> --out <file.bnk> [--report <txt>] [--game <dir>]
//!       build a NEW bank (PCM media embedded, HIRC Sound / Random / Layer / Action / Event
//!       objects, cloned attenuations) from a JSON spec, refuse every id that exists in a stock
//!       bank, then read the written file back through sd-data's v88 HIRC parser.
//!   sdpack audio-info event <name|#hex>...   event -> actions -> node tree (bus, props, RTPCs)
//!   sdpack audio-info node <#hex>...         one node and its actor-mixer ancestors
//!   sdpack audio-info clip <ClipName>...     AudioTrackSimple event ids of an animation clip
//!   sdpack audio-info dialog <VOICE> [ACTION] d_tags leaves of a voice
//!   sdpack audio-info ids <name>...          FNV-1 ids of names and whether stock uses them
//!   sdpack audio-info bank <file.bnk>        read back / dump a bank file
//!
//! Format notes, the playback model of every category and the runtime half (loader audio.cc)
//! are in specs/AUDIO.md. Every byte layout here mirrors sd_data::audio::parse_node, which
//! consumes every stock object of both packages exactly.

use sd_data::audio::{fnv1, parse_node, Node, Pck, SoundDb};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::path::{Path, PathBuf};

const NAMES_XML: &str = r"D:\Games\gamesfordecomp\ports\sleepingdogs\cache\xml\Global_2B109C94_data_audio_sd2_audiotag.xml";
const BANKS_XML: &str = r"D:\Games\gamesfordecomp\ports\sleepingdogs\cache\xml\Global_2B109C94_data_audio_sd2_soundbanksinfo.xml";

/// Codec plugin id of PCM media (AKMAKECLASSID(AkPluginTypeCodec 1, company 0, AKCODECID_PCM 1)).
pub const PLUGIN_PCM: u32 = 0x0001_0001;
/// d_tags dialogue event (bank d_tagged_dialogue_voice) [N].
pub const D_TAGS: u32 = 0xFE15_D2F1;

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

fn u16_at(b: &[u8], o: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(o..o + 2)?.try_into().ok()?))
}
fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?))
}
fn f32_at(b: &[u8], o: usize) -> Option<f32> {
    u32_at(b, o).map(f32::from_bits)
}

// ---------------------------------------------------------------------------------------------
// names (data\audio\sd2_audiotag.xml + sd2_soundbanksinfo.xml, extracted by the port)

#[derive(Default)]
pub struct Names {
    pub by_id: HashMap<u32, String>,
}

impl Names {
    pub fn load(extra: Option<&str>) -> Names {
        let mut n = Names::default();
        for p in [Some(NAMES_XML), Some(BANKS_XML), extra].into_iter().flatten() {
            let Ok(t) = std::fs::read_to_string(p) else { continue };
            // name="X" id="N" (audiotag) and <ShortName>/Id pairs are both covered by a scan for
            // quoted names whose FNV-1 matches a nearby id
            let mut rest = t.as_str();
            while let Some(i) = rest.find("name=\"") {
                rest = &rest[i + 6..];
                let Some(j) = rest.find('"') else { break };
                let name = &rest[..j];
                n.by_id.entry(fnv1(name)).or_insert_with(|| name.to_string());
            }
            let mut rest = t.as_str();
            while let Some(i) = rest.find("<ShortName>") {
                rest = &rest[i + 11..];
                let Some(j) = rest.find('<') else { break };
                let name = &rest[..j];
                n.by_id.entry(fnv1(name)).or_insert_with(|| name.to_string());
            }
        }
        n
    }
    pub fn of(&self, id: u32) -> String {
        match self.by_id.get(&id) {
            Some(s) => format!("{id:08X} {s}"),
            None => format!("{id:08X}"),
        }
    }
}

// ---------------------------------------------------------------------------------------------
// stock banks: raw HIRC objects by id

pub struct RawObj {
    pub ty: u8,
    pub body: Vec<u8>,
    pub bank: u32,
}

pub struct Stock {
    pub pcks: Vec<Pck>,
    pub objs: HashMap<u32, RawObj>,
    /// every HIRC id of every bank (duplicates across banks included once)
    pub ids: HashSet<u32>,
    pub banks: HashSet<u32>,
    pub media: HashSet<u32>,
    pub streams: HashSet<u32>,
    /// (bank id, BKHD body) of the first bank, as a header template
    pub bkhd: Vec<u8>,
    /// in-bank media: wem id -> (pck, absolute offset, size, offset inside DATA)
    pub media_loc: HashMap<u32, (usize, u64, u32, u32)>,
}

impl Stock {
    pub fn open(game: &Path) -> Result<Stock, String> {
        let dir = game.join("data").join("Audio").join("SD2");
        let mut st = Stock { pcks: Vec::new(), objs: HashMap::new(), ids: HashSet::new(), banks: HashSet::new(), media: HashSet::new(), streams: HashSet::new(), bkhd: Vec::new(), media_loc: HashMap::new() };
        for n in ["SFX.pck", "English(US).pck"] {
            st.pcks.push(Pck::open(&dir.join(n)).map_err(|e| format!("{n}: {e}"))?);
        }
        for (pi, p) in st.pcks.iter().enumerate() {
            for s in &p.streams {
                st.streams.insert(s.id);
            }
            for e in &p.banks {
                st.banks.insert(e.id);
                let end = e.offset + e.size as u64;
                let mut o = e.offset;
                let mut didx: Vec<u8> = Vec::new();
                while o + 8 <= end {
                    let h = p.read(o, 8).map_err(|x| x.to_string())?;
                    let sz = u32_at(&h, 4).unwrap_or(0);
                    let body = o + 8;
                    match &h[0..4] {
                        b"BKHD" if st.bkhd.is_empty() => st.bkhd = p.read(body, sz).map_err(|x| x.to_string())?,
                        b"DIDX" => didx = p.read(body, sz).map_err(|x| x.to_string())?,
                        b"DATA" => {
                            for k in 0..didx.len() / 12 {
                                let (w, off, size) = (u32_at(&didx, 12 * k).unwrap(), u32_at(&didx, 12 * k + 4).unwrap(), u32_at(&didx, 12 * k + 8).unwrap());
                                st.media.insert(w);
                                st.media_loc.entry(w).or_insert((pi, body + off as u64, size, off));
                            }
                        }
                        b"HIRC" => {
                            let hb = p.read(body, sz).map_err(|x| x.to_string())?;
                            let n = u32_at(&hb, 0).unwrap_or(0) as usize;
                            let mut q = 4;
                            for _ in 0..n {
                                let (Some(&ty), Some(s)) = (hb.get(q), u32_at(&hb, q + 1)) else { break };
                                let b = hb.get(q + 5..q + 5 + s as usize).unwrap_or(&[]).to_vec();
                                q += 5 + s as usize;
                                if let Some(id) = u32_at(&b, 0) {
                                    st.ids.insert(id);
                                    st.objs.entry(id).or_insert(RawObj { ty, body: b, bank: e.id });
                                }
                            }
                        }
                        _ => {}
                    }
                    o = body + sz as u64;
                }
            }
        }
        Ok(st)
    }

    pub fn node(&self, id: u32) -> Option<(u32, Node)> {
        let o = self.objs.get(&id)?;
        parse_node(o.ty, &o.body)
    }

    pub fn wem(&self, id: u32) -> Option<Vec<u8>> {
        let (pi, off, size, _) = *self.media_loc.get(&id)?;
        self.pcks[pi].read(off, size).ok()
    }
}

// ---------------------------------------------------------------------------------------------
// NodeBaseParams v88 section offsets (mirror of sd_data::audio::node_base)

#[derive(Clone, Copy, Debug, Default)]
pub struct Secs {
    pub start: usize,
    pub bus: usize,
    pub parent: usize,
    pub prio: usize,
    pub props: (usize, usize),
    pub pos: (usize, usize),
    pub aux: (usize, usize),
    pub adv: (usize, usize),
    pub states: (usize, usize),
    pub rtpc: (usize, usize),
    pub feedback: usize,
    pub end: usize,
}

pub fn base_secs(b: &[u8], start: usize) -> Option<Secs> {
    let mut s = Secs { start, ..Default::default() };
    let mut p = start;
    let _ovr = *b.get(p)?;
    let nfx = *b.get(p + 1)? as usize;
    p += 2;
    if nfx > 0 {
        p += 1 + 7 * nfx;
    }
    s.bus = p;
    s.parent = p + 4;
    s.prio = p + 8;
    p += 10;
    let ps = p;
    let n = *b.get(p)? as usize;
    p += 1 + n + 4 * n;
    let n = *b.get(p)? as usize;
    p += 1 + n + 8 * n;
    s.props = (ps, p);
    let qs = p;
    let pos = *b.get(p)?;
    p += 1;
    let mut has3d = false;
    if pos & 1 != 0 {
        let has2d = *b.get(p)?;
        has3d = *b.get(p + 1)? != 0;
        p += 2;
        if has2d != 0 {
            p += 1;
        }
    }
    if pos & 1 != 0 && has3d {
        let et = u32_at(b, p)? & 3;
        p += 4 + 4 + 1;
        if et != 1 {
            p += 4 + 1 + 4 + 1;
            let nv = u32_at(b, p)? as usize;
            p += 4 + 16 * nv;
            let npl = u32_at(b, p)? as usize;
            p += 4 + 16 * npl;
        } else {
            p += 1;
        }
    }
    s.pos = (qs, p);
    let a = p;
    let has_aux = *b.get(p + 3)? != 0;
    p += 4 + if has_aux { 16 } else { 0 };
    s.aux = (a, p);
    s.adv = (p, p + 13);
    p += 13;
    let st0 = p;
    let ng = u32_at(b, p)? as usize;
    p += 4;
    for _ in 0..ng {
        p += 5;
        let ns = u16_at(b, p)? as usize;
        p += 2 + 8 * ns;
    }
    s.states = (st0, p);
    let r0 = p;
    let n = u16_at(b, p)? as usize;
    p += 2;
    for _ in 0..n {
        p += 13;
        let np = u16_at(b, p)? as usize;
        p += 2 + 12 * np;
    }
    s.rtpc = (r0, p);
    s.feedback = p;
    p += 4;
    s.end = p;
    if p > b.len() {
        return None;
    }
    Some(s)
}

/// Offset of NodeBaseParams inside an object body (after the id / source data).
pub fn base_start(ty: u8, b: &[u8]) -> Option<usize> {
    match ty {
        2 => {
            let stream = u32_at(b, 8)?;
            let mut p = 4 + 16;
            if stream != 1 {
                p += 8;
            }
            let plugin = u32_at(b, 4)?;
            p += 1;
            if matches!(plugin & 0xF, 2 | 5) {
                p += 4 + u32_at(b, p)? as usize;
            }
            Some(p)
        }
        5 | 6 | 7 | 9 | 10 => Some(4),
        _ => None,
    }
}

/// One RTPC entry as raw bytes (u32 game param, u32 param, u32 curve id, u8 scaling, u16 n, n*12).
fn split_rtpcs(b: &[u8], (s, e): (usize, usize)) -> Vec<Vec<u8>> {
    let mut v = Vec::new();
    let n = u16_at(b, s).unwrap_or(0) as usize;
    let mut p = s + 2;
    for _ in 0..n {
        let np = u16_at(b, p + 13).unwrap_or(0) as usize;
        let len = 15 + 12 * np;
        if p + len > e {
            break;
        }
        v.push(b[p..p + len].to_vec());
        p += len;
    }
    v
}

fn props_map(b: &[u8], (s, _e): (usize, usize)) -> (Vec<(u8, u32)>, Vec<(u8, f32, f32)>) {
    let n = b[s] as usize;
    let ids = &b[s + 1..s + 1 + n];
    let mut pv = Vec::new();
    for (i, &id) in ids.iter().enumerate() {
        pv.push((id, u32_at(b, s + 1 + n + 4 * i).unwrap_or(0)));
    }
    let r = s + 1 + n + 4 * n;
    let nr = b[r] as usize;
    let rids = &b[r + 1..r + 1 + nr];
    let mut rv = Vec::new();
    for (i, &id) in rids.iter().enumerate() {
        let o = r + 1 + nr + 8 * i;
        rv.push((id, f32_at(b, o).unwrap_or(0.0), f32_at(b, o + 4).unwrap_or(0.0)));
    }
    (pv, rv)
}

// ---------------------------------------------------------------------------------------------
// flattened stock template ("like"): what a top-level mod node needs to sound like the stock
// node in its stock hierarchy, without linking to any stock object

#[derive(Clone, Debug, Default)]
pub struct Template {
    pub from: u32,
    pub chain: Vec<u32>,
    pub bus: u32,
    pub volume: f32,
    pub pitch: f32,
    pub lpf: f32,
    pub priority: Option<u32>,
    pub priority_offset: Option<u32>,
    pub pos: Vec<u8>,
    /// attenuation referenced by `pos` (cloned into the mod bank under a new id)
    pub attenuation: u32,
    pub aux: Vec<u8>,
    pub adv: Vec<u8>,
    pub rtpcs: Vec<Vec<u8>>,
    /// RTPC parameter ids left out (effect-slot parameters)
    pub dropped_rtpcs: Vec<u32>,
}

pub fn template(st: &Stock, from: u32) -> Result<Template, String> {
    let mut t = Template { from, ..Default::default() };
    let mut id = from;
    let mut guard = 0;
    let (mut got_pos, mut got_game_aux, mut got_user_aux, mut got_max, mut got_virt) = (false, false, false, false, false);
    let mut aux = vec![1u8, 0, 1, 0];
    let mut adv = vec![0u8; 13];
    while id != 0 && guard < 32 {
        guard += 1;
        let o = st.objs.get(&id).ok_or_else(|| format!("template: node {id:08X} not in any stock bank"))?;
        let Some(bs) = base_start(o.ty, &o.body) else { break };
        let b = &o.body;
        let s = base_secs(b, bs).ok_or_else(|| format!("template: node {id:08X} base params unreadable"))?;
        t.chain.push(id);
        let bus = u32_at(b, s.bus).unwrap_or(0);
        if t.bus == 0 && bus != 0 {
            t.bus = bus;
        }
        let (pv, _) = props_map(b, s.props);
        for (pid, v) in pv {
            match pid {
                0x00 => t.volume += f32::from_bits(v),
                0x02 => t.pitch += f32::from_bits(v),
                0x03 => t.lpf += f32::from_bits(v),
                0x05 if t.priority.is_none() => t.priority = Some(v),
                0x06 if t.priority_offset.is_none() => t.priority_offset = Some(v),
                _ => {}
            }
        }
        if !got_pos && b[s.pos.0] & 1 != 0 {
            got_pos = true;
            t.pos = b[s.pos.0..s.pos.1].to_vec();
        }
        let a = &b[s.aux.0..s.aux.1];
        let parent = u32_at(b, s.parent).unwrap_or(0);
        if !got_game_aux && (a[0] != 0 || parent == 0) {
            got_game_aux = true;
            aux[1] = a[1];
        }
        if !got_user_aux && (a[2] != 0 || parent == 0) {
            got_user_aux = true;
            aux[3] = a[3];
            aux.truncate(4);
            if a[3] != 0 {
                aux.extend_from_slice(&a[4..20]);
            }
        }
        let ad = &b[s.adv.0..s.adv.1];
        if !got_max && (ad[7] != 0 || parent == 0) {
            got_max = true;
            adv[0] = ad[0];
            adv[1] = ad[1];
            adv[3] = ad[3];
            adv[4] = ad[4];
            adv[5] = ad[5];
        }
        if !got_virt && (ad[8] != 0 || parent == 0) {
            got_virt = true;
            adv[2] = ad[2];
            adv[6] = ad[6];
        }
        if guard == 1 {
            adv[9..13].copy_from_slice(&ad[9..13]);
        }
        // RTPCs on parameters >= 20 drive the effect slots (stock: EFFECT_POSSESSED_BYPASS on params
        // 26 / 27 of the dialogue root that owns the FX chain); FX are not copied, so neither are
        // their RTPCs (a bypass RTPC on a node without FX is undefined for the runtime)
        for r in split_rtpcs(b, s.rtpc) {
            if u32_at(&r, 4).unwrap_or(0) >= 20 {
                t.dropped_rtpcs.push(u32_at(&r, 4).unwrap_or(0));
            } else {
                t.rtpcs.push(r);
            }
        }
        id = parent;
    }
    adv[7] = 1;
    adv[8] = 1;
    if t.pos.is_empty() {
        t.pos = vec![0];
    }
    if t.pos[0] & 1 != 0 && t.pos.len() >= 3 && t.pos[2] != 0 {
        let o = 3 + if t.pos[1] != 0 { 1 } else { 0 };
        t.attenuation = u32_at(&t.pos, o + 4).unwrap_or(0);
    }
    aux[0] = 1;
    aux[2] = 1;
    t.aux = aux;
    t.adv = adv;
    Ok(t)
}

/// "event:<name>" -> first Play action's target; "node:#hex" / "#hex" -> that node.
pub fn resolve_like(st: &Stock, like: &str) -> Result<u32, String> {
    let parse_id = |s: &str| -> Result<u32, String> {
        if let Some(h) = s.strip_prefix('#') {
            u32::from_str_radix(h, 16).map_err(|e| format!("{s}: {e}"))
        } else {
            Ok(fnv1(s))
        }
    };
    if let Some(ev) = like.strip_prefix("event:") {
        let id = parse_id(ev)?;
        let Some((_, Node::Event { actions })) = st.node(id) else { return Err(format!("like {like}: no such stock event")) };
        for a in actions {
            if let Some((_, Node::Action { kind, target, .. })) = st.node(a) {
                if kind >> 8 == 4 {
                    return Ok(target);
                }
            }
        }
        return Err(format!("like {like}: event has no Play action"));
    }
    let s = like.strip_prefix("node:").unwrap_or(like);
    parse_id(s)
}

// ---------------------------------------------------------------------------------------------
// writer

#[derive(Default)]
struct W(Vec<u8>);
impl W {
    fn u8(&mut self, v: u8) {
        self.0.push(v);
    }
    fn u16(&mut self, v: u16) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn u32(&mut self, v: u32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn f32(&mut self, v: f32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn bytes(&mut self, b: &[u8]) {
        self.0.extend_from_slice(b);
    }
}

/// Curve point (x, y, interpolation: 4 linear, 9 constant ...).
pub type Pt = (f32, f32, u32);

#[derive(Clone, Debug)]
pub struct RtpcDef {
    pub game_param: u32,
    /// AkRTPC_ParameterID v88: 0 volume, 2 pitch, 3 LPF
    pub param: u32,
    /// 0 none (volume y in dB, pitch y in cents), 2 dB
    pub scaling: u8,
    pub points: Vec<Pt>,
}

fn write_rtpc(w: &mut W, r: &RtpcDef, curve_id: u32) {
    w.u32(r.game_param);
    w.u32(r.param);
    w.u32(curve_id);
    w.u8(r.scaling);
    w.u16(r.points.len() as u16);
    for p in &r.points {
        w.f32(p.0);
        w.f32(p.1);
        w.u32(p.2);
    }
}

#[derive(Clone, Debug, Default)]
pub struct BaseDef {
    pub parent: u32,
    pub volume: f32,
    pub pitch: f32,
    pub lpf: f32,
    /// Some(0) infinite
    pub looping: Option<u32>,
    pub nonpositional: bool,
    pub volume_rand: Option<(f32, f32)>,
    pub pitch_rand: Option<(f32, f32)>,
    pub rtpcs: Vec<RtpcDef>,
    /// top-level nodes: the flattened stock template (bus, positioning, aux, limits, RTPCs)
    pub like: Option<Template>,
    /// attenuation id to write into the positioning block (the cloned one)
    pub attenuation: u32,
}

struct Ctx {
    curve_seed: u32,
}

impl Ctx {
    fn next_curve(&mut self) -> u32 {
        self.curve_seed = self.curve_seed.wrapping_mul(16_777_619) ^ 0x5A;
        self.curve_seed | 1
    }
}

fn write_base(w: &mut W, b: &BaseDef, cx: &mut Ctx) {
    w.u8(0); // bIsOverrideParentFX
    w.u8(0); // no FX
    let t = b.like.as_ref();
    w.u32(if b.parent == 0 { t.map(|t| t.bus).unwrap_or(0) } else { 0 });
    w.u32(b.parent);
    w.u8(if b.parent == 0 { 1 } else { 0 }); // bPriorityOverrideParent
    w.u8(0); // bPriorityApplyDistFactor
    let mut props: Vec<(u8, u32)> = Vec::new();
    let (mut vol, mut pitch, mut lpf) = (b.volume, b.pitch, b.lpf);
    if let Some(t) = t {
        vol += t.volume;
        pitch += t.pitch;
        lpf += t.lpf;
        if let Some(p) = t.priority {
            props.push((0x05, p));
        }
        if let Some(p) = t.priority_offset {
            props.push((0x06, p));
        }
    }
    if vol != 0.0 {
        props.push((0x00, vol.to_bits()));
    }
    if pitch != 0.0 {
        props.push((0x02, pitch.to_bits()));
    }
    if lpf != 0.0 {
        props.push((0x03, lpf.clamp(0.0, 100.0).to_bits()));
    }
    if let Some(l) = b.looping {
        props.push((0x07, l));
    }
    props.sort_by_key(|p| p.0);
    w.u8(props.len() as u8);
    for p in &props {
        w.u8(p.0);
    }
    for p in &props {
        w.u32(p.1);
    }
    let mut ranged: Vec<(u8, f32, f32)> = Vec::new();
    if let Some((lo, hi)) = b.volume_rand {
        ranged.push((0x00, lo, hi));
    }
    if let Some((lo, hi)) = b.pitch_rand {
        ranged.push((0x02, lo, hi));
    }
    w.u8(ranged.len() as u8);
    for r in &ranged {
        w.u8(r.0);
    }
    for r in &ranged {
        w.f32(r.1);
        w.f32(r.2);
    }
    // positioning
    match t {
        Some(t) if b.parent == 0 => {
            let mut pos = t.pos.clone();
            if t.attenuation != 0 {
                let o = 3 + if pos[1] != 0 { 1 } else { 0 } + 4;
                pos[o..o + 4].copy_from_slice(&b.attenuation.to_le_bytes());
            }
            w.bytes(&pos);
        }
        _ => w.u8(0),
    }
    // aux sends
    match t {
        Some(t) if b.parent == 0 => w.bytes(&t.aux),
        _ => w.bytes(&[0, 0, 0, 0]),
    }
    // advanced settings (13 bytes)
    match t {
        Some(t) if b.parent == 0 => w.bytes(&t.adv),
        _ => w.bytes(&[0; 13]),
    }
    w.u32(0); // no state groups
    // RTPCs: own curves + the template's (raw, with fresh curve ids)
    let mut n = b.rtpcs.len();
    if let Some(t) = t {
        if b.parent == 0 {
            n += t.rtpcs.len();
        }
    }
    w.u16(n as u16);
    for r in &b.rtpcs {
        let c = cx.next_curve();
        write_rtpc(w, r, c);
    }
    if let Some(t) = t {
        if b.parent == 0 {
            for raw in &t.rtpcs {
                let mut r = raw.clone();
                let c = cx.next_curve();
                r[8..12].copy_from_slice(&c.to_le_bytes());
                w.bytes(&r);
            }
        }
    }
    w.u32(0); // feedback bus
}

// ---------------------------------------------------------------------------------------------
// media: WAV (PCM 16) -> Wwise PCM wem

pub struct Wav {
    pub channels: u16,
    pub rate: u32,
    pub samples: Vec<i16>,
}

pub fn read_wav(path: &Path) -> Result<Wav, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if d.len() < 12 || &d[0..4] != b"RIFF" || &d[8..12] != b"WAVE" {
        return Err(format!("{}: not a RIFF/WAVE file", path.display()));
    }
    let mut p = 12;
    let (mut ch, mut rate, mut bits, mut tag) = (0u16, 0u32, 0u16, 0u16);
    let mut data: Option<&[u8]> = None;
    while p + 8 <= d.len() {
        let id = &d[p..p + 4];
        let sz = u32_at(&d, p + 4).unwrap() as usize;
        let b = &d[p + 8..(p + 8 + sz).min(d.len())];
        match id {
            b"fmt " => {
                tag = u16_at(b, 0).unwrap_or(0);
                ch = u16_at(b, 2).unwrap_or(0);
                rate = u32_at(b, 4).unwrap_or(0);
                bits = u16_at(b, 14).unwrap_or(0);
            }
            b"data" => data = Some(b),
            _ => {}
        }
        p += 8 + sz + (sz & 1);
    }
    let data = data.ok_or_else(|| format!("{}: no data chunk", path.display()))?;
    if !(tag == 1 || tag == 0xFFFE) || bits != 16 || ch == 0 || ch > 2 {
        return Err(format!("{}: need 16-bit PCM mono/stereo (tag {tag:#x}, {bits} bits, {ch} ch)", path.display()));
    }
    let samples = data.chunks_exact(2).map(|c| i16::from_le_bytes([c[0], c[1]])).collect();
    Ok(Wav { channels: ch, rate, samples })
}

/// Wwise 2012 PCM wem: RIFF/WAVE, fmt = the 0x18-byte WaveFormatExtensible Wwise uses for every
/// codec (tag 0xFFFE, cbSize 6, u16 valid bits, u32 channel mask; the stock Vorbis fmt has the
/// same first 0x18 bytes with tag 0xFFFF), optional sample-0 cue + LIST/adtl/labl marker (matching
/// stock English(US).pck WEM chunk order `fmt ` -> `cue ` -> `LIST` -> `data`), then data.
#[allow(dead_code)]
pub fn pcm_wem(w: &Wav) -> Vec<u8> {
    pcm_wem_with_marker(w, None)
}

pub fn pcm_wem_with_marker(w: &Wav, marker: Option<&str>) -> Vec<u8> {
    let ch = w.channels as u32;
    let data_len = (w.samples.len() * 2) as u32;
    let marker = marker.filter(|s| !s.is_empty());
    let marker_chunks_len: u32 = match marker {
        Some(m) => {
            let cue_total = 8 + 28; // "cue " + sz(28) + u32 numCues(1) + 24-byte cue point
            let labl_sz = (4 + m.len() + 1) as u32; // u32 cueId + ASCII + NUL
            let labl_pad = labl_sz & 1; // RIFF even-byte pad inside LIST
            let list_sz = 4 + 8 + labl_sz + labl_pad; // "adtl" + "labl" + sz + payload + pad
            let list_total = 8 + list_sz;
            cue_total + list_total
        }
        None => 0,
    };
    let mut o = W::default();
    o.bytes(b"RIFF");
    o.u32(4 + 8 + 0x18 + marker_chunks_len + 8 + data_len);
    o.bytes(b"WAVE");
    o.bytes(b"fmt ");
    o.u32(0x18);
    o.u16(0xFFFE);
    o.u16(w.channels);
    o.u32(w.rate);
    o.u32(w.rate * ch * 2);
    o.u16((ch * 2) as u16);
    o.u16(16);
    o.u16(6);
    o.u16(16);
    o.u32(if ch == 1 { 0x4 } else { 0x3 });
    if let Some(m) = marker {
        o.bytes(b"cue ");
        o.u32(28);
        o.u32(1); // numCues
        o.u32(1); // cue id
        o.u32(0); // position (sample 0)
        o.bytes(b"data"); // chunkId
        o.u32(0); // chunkStart
        o.u32(0); // blockStart
        o.u32(0); // sampleOffset
        let labl_sz = (4 + m.len() + 1) as u32;
        let labl_pad = labl_sz & 1;
        let list_sz = 4 + 8 + labl_sz + labl_pad;
        o.bytes(b"LIST");
        o.u32(list_sz);
        o.bytes(b"adtl");
        o.bytes(b"labl");
        o.u32(labl_sz);
        o.u32(1); // cueId
        o.bytes(m.as_bytes());
        o.u8(0); // NUL terminator
        if labl_pad != 0 {
            o.u8(0);
        }
    }
    o.bytes(b"data");
    o.u32(data_len);
    for s in &w.samples {
        o.bytes(&s.to_le_bytes());
    }
    o.0
}

/// Parse a PCM wem back: (channels, rate, frames).
pub fn check_pcm_wem(b: &[u8]) -> Result<(u16, u32, usize), String> {
    if b.len() < 12 || &b[0..4] != b"RIFF" || &b[8..12] != b"WAVE" {
        return Err("not RIFF/WAVE".into());
    }
    if u32_at(b, 4).unwrap() as usize + 8 != b.len() {
        return Err("RIFF size mismatch".into());
    }
    let mut p = 12;
    let mut fmt: Option<(u16, u16, u32, u16, u16)> = None;
    let mut frames = None;
    while p + 8 <= b.len() {
        let sz = u32_at(b, p + 4).unwrap() as usize;
        if p + 8 + sz > b.len() {
            return Err("chunk exceeds RIFF bounds".into());
        }
        match &b[p..p + 4] {
            b"fmt " => {
                let f = &b[p + 8..p + 8 + sz];
                fmt = Some((u16_at(f, 0).unwrap(), u16_at(f, 2).unwrap(), u32_at(f, 4).unwrap(), u16_at(f, 12).unwrap(), u16_at(f, 14).unwrap()));
                if sz != 0x18 || u16_at(f, 16) != Some(6) {
                    return Err(format!("fmt size {sz:#x} / cbSize"));
                }
            }
            b"cue " | b"LIST" => {}
            b"data" => {
                let (_, ch, _, align, _) = fmt.ok_or("data before fmt")?;
                if sz % align as usize != 0 {
                    return Err("data not a whole number of frames".into());
                }
                frames = Some(sz / align as usize);
                let _ = ch;
            }
            _ => {}
        }
        p += 8 + sz + (sz & 1);
    }
    let (tag, ch, rate, align, bits) = fmt.ok_or("no fmt")?;
    if tag != 0xFFFE || bits != 16 || align != ch * 2 {
        return Err(format!("fmt tag {tag:#x} bits {bits} align {align}"));
    }
    Ok((ch, rate, frames.ok_or("no data")?))
}

// ---------------------------------------------------------------------------------------------
// spec

#[derive(Clone, Debug)]
pub enum Obj {
    Sound { name: String, wav: PathBuf, base: BaseDef, like: Option<String> },
    Random { name: String, children: Vec<String>, base: BaseDef, like: Option<String>, sequence: bool, loop_count: u16, avoid_repeat: u16, shuffle: bool, continuous: bool, transition: (u8, f32) },
    Layer { name: String, children: Vec<String>, base: BaseDef, like: Option<String>, layers: Vec<(u32, Vec<RtpcDef>, Vec<(String, Vec<Pt>)>)> },
    Event { name: String, actions: Vec<ActDef> },
}

#[derive(Clone, Debug)]
pub enum ActDef {
    Play { target: String, delay_ms: i32, fade_ms: i32 },
    Stop { target: String, fade_ms: i32 },
}

fn obj_name(o: &Obj) -> &str {
    match o {
        Obj::Sound { name, .. } | Obj::Random { name, .. } | Obj::Layer { name, .. } | Obj::Event { name, .. } => name,
    }
}

fn game_param(v: &serde_json::Value) -> Result<u32, String> {
    let s = v.as_str().ok_or("rtpc game param must be a string")?;
    if let Some(h) = s.strip_prefix('#') {
        return u32::from_str_radix(h, 16).map_err(|e| e.to_string());
    }
    Ok(fnv1(s))
}

fn points(v: &serde_json::Value) -> Result<Vec<Pt>, String> {
    let a = v.as_array().ok_or("points must be an array")?;
    a.iter()
        .map(|p| {
            let q = p.as_array().ok_or("point must be [x, y] or [x, y, interp]")?;
            let x = q.first().and_then(|x| x.as_f64()).ok_or("point x")? as f32;
            let y = q.get(1).and_then(|x| x.as_f64()).ok_or("point y")? as f32;
            let i = q.get(2).and_then(|x| x.as_u64()).unwrap_or(4) as u32;
            Ok((x, y, i))
        })
        .collect()
}

fn rtpcs(v: Option<&serde_json::Value>) -> Result<Vec<RtpcDef>, String> {
    let Some(a) = v.and_then(|v| v.as_array()) else { return Ok(Vec::new()) };
    a.iter()
        .map(|r| {
            let param = match r.get("param").and_then(|x| x.as_str()).unwrap_or("volume") {
                "volume" => 0,
                "pitch" => 2,
                "lpf" => 3,
                p => return Err(format!("rtpc param {p}: use volume / pitch / lpf")),
            };
            Ok(RtpcDef { game_param: game_param(r.get("game").ok_or("rtpc needs game")?)?, param, scaling: 0, points: points(r.get("points").ok_or("rtpc needs points")?)? })
        })
        .collect()
}

fn pair(v: Option<&serde_json::Value>) -> Option<(f32, f32)> {
    let a = v?.as_array()?;
    Some((a.first()?.as_f64()? as f32, a.get(1)?.as_f64()? as f32))
}

fn base_of(o: &serde_json::Value) -> Result<BaseDef, String> {
    let f = |k: &str| o.get(k).and_then(|x| x.as_f64()).unwrap_or(0.0) as f32;
    let looping = match o.get("loop") {
        Some(serde_json::Value::Bool(true)) => Some(0),
        Some(v) if v.is_u64() => Some(v.as_u64().unwrap() as u32),
        _ => None,
    };
    Ok(BaseDef { nonpositional: o.get("nonpositional").and_then(|v| v.as_bool()).unwrap_or(false), volume: f("volume"), pitch: f("pitch"), lpf: f("lpf"), looping, volume_rand: pair(o.get("volume_rand")), pitch_rand: pair(o.get("pitch_rand")), rtpcs: rtpcs(o.get("rtpcs"))?, ..Default::default() })
}

fn strs(v: Option<&serde_json::Value>) -> Vec<String> {
    v.and_then(|x| x.as_array()).map(|a| a.iter().filter_map(|s| s.as_str().map(String::from)).collect()).unwrap_or_default()
}

fn parse_spec(j: &serde_json::Value, dir: &Path) -> Result<(String, Vec<Obj>), String> {
    let bank = j.get("bank").and_then(|x| x.as_str()).ok_or("spec needs \"bank\"")?.to_string();
    let wav_dir = j.get("wav_dir").and_then(|x| x.as_str()).map(|w| dir.join(w)).unwrap_or_else(|| dir.to_path_buf());
    let mut out = Vec::new();
    for o in j.get("objects").and_then(|x| x.as_array()).ok_or("spec needs \"objects\"")? {
        let name = o.get("name").and_then(|x| x.as_str()).ok_or("object needs name")?.to_string();
        let like = o.get("like").and_then(|x| x.as_str()).map(String::from);
        let kind = o.get("kind").and_then(|x| x.as_str()).unwrap_or("");
        let obj = match kind {
            "sound" => {
                let wav = o.get("wav").and_then(|x| x.as_str()).ok_or(format!("{name}: sound needs wav"))?;
                let p = PathBuf::from(wav);
                Obj::Sound { wav: if p.is_absolute() { p } else { wav_dir.join(p) }, base: base_of(o)?, like, name }
            }
            "random" | "sequence" => Obj::Random {
                children: strs(o.get("children")),
                base: base_of(o)?,
                like,
                sequence: kind == "sequence",
                loop_count: o.get("loop_count").and_then(|x| x.as_u64()).unwrap_or(1) as u16,
                avoid_repeat: o.get("avoid_repeat").and_then(|x| x.as_u64()).unwrap_or(1) as u16,
                shuffle: o.get("shuffle").and_then(|x| x.as_bool()).unwrap_or(true),
                continuous: o.get("continuous").and_then(|x| x.as_bool()).unwrap_or(false),
                transition: (o.get("transition_mode").and_then(|x| x.as_u64()).unwrap_or(0) as u8, o.get("transition_ms").and_then(|x| x.as_f64()).unwrap_or(0.0) as f32),
                name,
            },
            "layer" => {
                let mut layers = Vec::new();
                for (li, l) in o.get("layers").and_then(|x| x.as_array()).cloned().unwrap_or_default().iter().enumerate() {
                    let xf = match l.get("xfade") {
                        Some(v) => game_param(v)?,
                        None => 0,
                    };
                    let mut assoc = Vec::new();
                    if let Some(m) = l.get("assoc").and_then(|x| x.as_object()) {
                        for (child, pts) in m {
                            assoc.push((child.clone(), points(pts)?));
                        }
                    }
                    let _ = li;
                    layers.push((xf, rtpcs(l.get("rtpcs"))?, assoc));
                }
                Obj::Layer { children: strs(o.get("children")), base: base_of(o)?, like, layers, name }
            }
            "event" => {
                let mut actions = Vec::new();
                for a in o.get("actions").and_then(|x| x.as_array()).cloned().unwrap_or_default() {
                    if let Some(t) = a.get("play").and_then(|x| x.as_str()) {
                        actions.push(ActDef::Play { target: t.into(), delay_ms: a.get("delay_ms").and_then(|x| x.as_i64()).unwrap_or(0) as i32, fade_ms: a.get("fade_ms").and_then(|x| x.as_i64()).unwrap_or(0) as i32 });
                    } else if let Some(t) = a.get("stop").and_then(|x| x.as_str()) {
                        actions.push(ActDef::Stop { target: t.into(), fade_ms: a.get("fade_ms").and_then(|x| x.as_i64()).unwrap_or(0) as i32 });
                    } else {
                        return Err(format!("{name}: action needs play or stop"));
                    }
                }
                Obj::Event { name, actions }
            }
            k => return Err(format!("{name}: unknown kind {k:?}")),
        };
        out.push(obj);
    }
    Ok((bank, out))
}

// ---------------------------------------------------------------------------------------------
// build

pub struct Built {
    pub bytes: Vec<u8>,
    pub report: Vec<String>,
}

pub fn build(st: &Stock, names: &Names, bank: &str, objs: &[Obj]) -> Result<Built, String> {
    let mut rep = Vec::new();
    let bank_id = fnv1(bank);
    let ids: HashMap<String, u32> = objs.iter().map(|o| (obj_name(o).to_string(), fnv1(obj_name(o)))).collect();
    let id_of = |n: &str| ids.get(n).copied().ok_or_else(|| format!("unknown object {n:?}"));
    // parents of our nodes
    let mut parent: HashMap<String, String> = HashMap::new();
    for o in objs {
        if let Obj::Random { name, children, .. } | Obj::Layer { name, children, .. } = o {
            for c in children {
                if let Some(old) = parent.insert(c.clone(), name.clone()) {
                    return Err(format!("{c} has two parents ({old}, {name})"));
                }
            }
        }
    }
    // ids must be new
    let mut new_ids: Vec<(u32, String)> = vec![(bank_id, format!("bank {bank}"))];
    for o in objs {
        new_ids.push((fnv1(obj_name(o)), obj_name(o).into()));
        if let Obj::Event { name, actions } = o {
            for i in 0..actions.len() {
                new_ids.push((fnv1(&format!("{name}#action{i}")), format!("{name} action {i}")));
            }
        }
        if let Obj::Sound { name, .. } = o {
            new_ids.push((fnv1(&format!("{name}#media")), format!("{name} media")));
        }
        if let Obj::Layer { name, layers, .. } = o {
            for i in 0..layers.len() {
                new_ids.push((fnv1(&format!("{name}#layer{i}")), format!("{name} layer {i}")));
            }
        }
    }
    let mut seen = HashSet::new();
    for (id, what) in &new_ids {
        if !seen.insert(*id) {
            return Err(format!("id {id:08X} ({what}) used twice in this bank"));
        }
        if st.ids.contains(id) || st.banks.contains(id) || st.media.contains(id) || st.streams.contains(id) {
            return Err(format!("id {id:08X} ({what}) already exists in a stock bank / package"));
        }
        if let Some(n) = names.by_id.get(id) {
            if !n.eq_ignore_ascii_case(what.split(' ').next().unwrap_or("")) {
                rep.push(format!("note: id {id:08X} ({what}) equals the stock name {n}"));
            } else {
                return Err(format!("{what}: name is a stock Wwise name"));
            }
        }
    }
    rep.push(format!("bank {bank} = {bank_id:08X}; {} new ids, none in the {} stock HIRC ids / {} banks / {} media / {} streams", new_ids.len(), st.ids.len(), st.banks.len(), st.media.len(), st.streams.len()));

    let mut cx = Ctx { curve_seed: bank_id };
    // templates + cloned attenuations
    let mut atts: BTreeMap<u32, u32> = BTreeMap::new(); // stock attenuation -> mod id
    let mut hirc: Vec<(u8, Vec<u8>)> = Vec::new();
    let mut media: Vec<(u32, Vec<u8>)> = Vec::new();
    let mut prepared: HashMap<String, BaseDef> = HashMap::new();
    for o in objs {
        let (name, base, like) = match o {
            Obj::Sound { name, base, like, .. } | Obj::Random { name, base, like, .. } | Obj::Layer { name, base, like, .. } => (name, base, like),
            Obj::Event { .. } => continue,
        };
        let mut b = base.clone();
        if let Some(p) = parent.get(name) {
            b.parent = id_of(p)?;
            if like.is_some() {
                rep.push(format!("note: {name} has a parent; its \"like\" is ignored"));
            }
        } else {
            let l = like.as_deref().ok_or(format!("{name}: top-level nodes need \"like\" (a stock event or node to take bus / positioning / attenuation from)"))?;
            let from = resolve_like(st, l)?;
            let mut t = template(st, from)?;
            if b.nonpositional {
                t.pos = vec![0];
                t.attenuation = 0;
                t.aux = vec![0; 4];
                t.rtpcs.clear();
            }
            if t.attenuation != 0 {
                let n = atts.len();
                let new = *atts.entry(t.attenuation).or_insert_with(|| fnv1(&format!("{bank}#attenuation{n}")));
                b.attenuation = new;
            }
            rep.push(format!(
                "{name}: like {l} -> {} (chain {}), bus {}, vol {:+.1} dB pitch {:+.0} lpf {:.0}, 3D {}, attenuation {} -> {:08X}, {} template RTPC(s){}",
                names.of(from),
                t.chain.iter().map(|c| format!("{c:08X}")).collect::<Vec<_>>().join(">"),
                names.of(t.bus),
                t.volume,
                t.pitch,
                t.lpf,
                t.pos.first().map(|p| p & 1 != 0).unwrap_or(false) && t.pos.get(2).copied().unwrap_or(0) != 0,
                if t.attenuation != 0 { format!("{:08X}", t.attenuation) } else { "-".into() },
                b.attenuation,
                t.rtpcs.len(),
                if t.dropped_rtpcs.is_empty() { String::new() } else { format!(" (dropped effect-slot RTPC params {:?})", t.dropped_rtpcs) }
            ));
            b.like = Some(t);
        }
        prepared.insert(name.clone(), b);
    }
    for (&stock_att, &new) in &atts {
        if st.ids.contains(&new) {
            return Err(format!("attenuation clone id {new:08X} exists in stock"));
        }
        let o = st.objs.get(&stock_att).ok_or(format!("attenuation {stock_att:08X} not found"))?;
        if o.ty != 14 {
            return Err(format!("{stock_att:08X} is HIRC type {}, not an attenuation (14)", o.ty));
        }
        let mut body = o.body.clone();
        body[0..4].copy_from_slice(&new.to_le_bytes());
        rep.push(format!("attenuation {stock_att:08X} (bank {}) cloned as {new:08X}, {} bytes", names.of(o.bank), body.len()));
        hirc.push((14, body));
    }
    let mut node_out: HashMap<String, (u8, Vec<u8>)> = HashMap::new();
    for o in objs {
        match o {
            Obj::Sound { name, wav, .. } => {
                let w = read_wav(wav)?;
                let mid = fnv1(&format!("{name}#media"));
                let marker = wav.file_stem().and_then(|s| s.to_str()).map(|s| format!("SDMOD:{s}"));
                let wem = pcm_wem_with_marker(&w, marker.as_deref());
                rep.push(format!("{name}: {} ({} ch, {} Hz, {:.2} s) -> wem {mid:08X} {} bytes", wav.display(), w.channels, w.rate, w.samples.len() as f32 / w.channels as f32 / w.rate as f32, wem.len()));
                media.push((mid, wem));
            }
            _ => {}
        }
    }
    // DATA layout (16-aligned offsets)
    let mut data = W::default();
    let mut didx = W::default();
    let mut moff: HashMap<u32, (u32, u32)> = HashMap::new();
    for (id, wem) in &media {
        while data.0.len() % 16 != 0 {
            data.u8(0);
        }
        let off = data.0.len() as u32;
        data.bytes(wem);
        didx.u32(*id);
        didx.u32(off);
        didx.u32(wem.len() as u32);
        moff.insert(*id, (off, wem.len() as u32));
    }
    for o in objs {
        let mut w = W::default();
        match o {
            Obj::Sound { name, .. } => {
                let id = id_of(name)?;
                let mid = fnv1(&format!("{name}#media"));
                let (off, size) = moff[&mid];
                w.u32(id);
                w.u32(PLUGIN_PCM);
                w.u32(0); // stream type 0 = in bank
                w.u32(mid); // source id
                w.u32(bank_id); // file id (= bank id for in-bank media, as in stock)
                w.u32(off); // offset in DATA
                w.u32(size);
                w.u8(0); // source bits
                write_base(&mut w, &prepared[name], &mut cx);
                node_out.insert(name.clone(), (2, w.0));
            }
            Obj::Random { name, children, sequence, loop_count, avoid_repeat, shuffle, continuous, transition, .. } => {
                w.u32(id_of(name)?);
                write_base(&mut w, &prepared[name], &mut cx);
                w.u16(*loop_count);
                w.u16(0);
                w.u16(0);
                w.f32(transition.1);
                w.f32(0.0);
                w.f32(0.0);
                w.u16(*avoid_repeat);
                w.u8(transition.0);
                w.u8(if *shuffle { 1 } else { 0 });
                w.u8(if *sequence { 1 } else { 0 });
                w.u8(0); // using weight
                w.u8(1); // reset playlist at each play
                w.u8(0); // restart backward
                w.u8(if *continuous { 1 } else { 0 });
                w.u8(0); // global
                let mut kids: Vec<u32> = children.iter().map(|c| id_of(c)).collect::<Result<_, _>>()?;
                kids.sort();
                w.u32(kids.len() as u32);
                for k in &kids {
                    w.u32(*k);
                }
                w.u16(children.len() as u16);
                for c in children {
                    w.u32(id_of(c)?);
                    w.u32(50_000);
                }
                node_out.insert(name.clone(), (5, w.0));
            }
            Obj::Layer { name, children, layers, .. } => {
                w.u32(id_of(name)?);
                write_base(&mut w, &prepared[name], &mut cx);
                let mut kids: Vec<u32> = children.iter().map(|c| id_of(c)).collect::<Result<_, _>>()?;
                kids.sort();
                w.u32(kids.len() as u32);
                for k in &kids {
                    w.u32(*k);
                }
                w.u32(layers.len() as u32);
                for (li, (xf, rs, assoc)) in layers.iter().enumerate() {
                    w.u32(fnv1(&format!("{name}#layer{li}")));
                    w.u16(rs.len() as u16);
                    for r in rs {
                        let c = cx.next_curve();
                        write_rtpc(&mut w, r, c);
                    }
                    w.u32(*xf);
                    w.u32(assoc.len() as u32);
                    for (child, pts) in assoc {
                        w.u32(id_of(child)?);
                        w.u32(pts.len() as u32);
                        for p in pts {
                            w.f32(p.0);
                            w.f32(p.1);
                            w.u32(p.2);
                        }
                    }
                }
                node_out.insert(name.clone(), (9, w.0));
            }
            Obj::Event { .. } => {}
        }
    }
    // HIRC order: children before their containers (post-order from the roots), then actions,
    // then events, as in stock banks (a container's child list is linked when the container loads;
    // the first in-game run with containers before children failed every bank with AK_IDNotFound 15).
    {
        let mut kids: HashMap<&str, Vec<&str>> = HashMap::new();
        for o in objs {
            if let Obj::Random { name, children, .. } | Obj::Layer { name, children, .. } = o {
                kids.insert(name.as_str(), children.iter().map(String::as_str).collect());
            }
        }
        fn visit<'a>(n: &'a str, kids: &HashMap<&'a str, Vec<&'a str>>, done: &mut HashSet<&'a str>, out: &mut Vec<&'a str>) {
            if !done.insert(n) {
                return;
            }
            if let Some(k) = kids.get(n) {
                for c in k {
                    visit(c, kids, done, out);
                }
            }
            out.push(n);
        }
        let mut done = HashSet::new();
        let mut seq = Vec::new();
        for o in objs {
            let n = obj_name(o);
            if node_out.contains_key(n) && !parent.contains_key(n) {
                visit(n, &kids, &mut done, &mut seq);
            }
        }
        for n in seq {
            let (ty, b) = node_out.remove(n).ok_or(format!("{n}: ordering"))?;
            hirc.push((ty, b));
        }
        if !node_out.is_empty() {
            return Err(format!("unreachable nodes: {:?}", node_out.keys().collect::<Vec<_>>()));
        }
    }
    for o in objs {
        if let Obj::Event { name, actions } = o {
            let mut ev = W::default();
            ev.u32(id_of(name)?);
            ev.u32(actions.len() as u32);
            for (i, a) in actions.iter().enumerate() {
                let aid = fnv1(&format!("{name}#action{i}"));
                ev.u32(aid);
                let mut w = W::default();
                w.u32(aid);
                match a {
                    ActDef::Play { target, delay_ms, fade_ms } => {
                        w.u16(0x0403);
                        w.u32(id_of(target)?);
                        w.u8(0);
                        // props: 0x0E DelayTime, 0x0F TransitionTime (fade-in), both ms
                        let mut pr: Vec<(u8, u32)> = Vec::new();
                        if *delay_ms != 0 {
                            pr.push((0x0E, *delay_ms as u32));
                        }
                        if *fade_ms != 0 {
                            pr.push((0x0F, *fade_ms as u32));
                        }
                        w.u8(pr.len() as u8);
                        for p in &pr {
                            w.u8(p.0);
                        }
                        for p in &pr {
                            w.u32(p.1);
                        }
                        w.u8(0);
                        w.u8(4); // fade curve: linear
                        w.u32(bank_id);
                    }
                    ActDef::Stop { target, fade_ms } => {
                        w.u16(0x0103); // Stop_E_O
                        w.u32(id_of(target)?);
                        w.u8(0);
                        if *fade_ms != 0 {
                            w.u8(1);
                            w.u8(0x0F); // TransitionTime
                            w.u32(*fade_ms as u32);
                        } else {
                            w.u8(0);
                        }
                        w.u8(0);
                        w.u8(4); // fade curve
                        w.u32(0); // no exceptions
                    }
                }
                hirc.push((3, w.0));
            }
            hirc.push((4, ev.0));
        }
    }
    // file: BKHD (padded so DATA's body is 16-aligned), DIDX, DATA, HIRC
    let mut bk = W::default();
    bk.u32(88);
    bk.u32(bank_id);
    bk.u32(0); // language: SFX
    bk.u32(u32_at(&st.bkhd, 12).unwrap_or(1)); // bFeedbackInBank (1 in every stock bank)
    bk.u32(u32_at(&st.bkhd, 16).unwrap_or(0)); // project id
    // offsets: BKHD hdr 8 + body, DIDX hdr 8 + n*12, DATA hdr 8 -> DATA body
    let didx_len = didx.0.len();
    while (8 + bk.0.len() + 8 + didx_len + 8) % 16 != 0 {
        bk.u32(0);
    }
    let mut f = W::default();
    let chunk = |f: &mut W, tag: &[u8; 4], b: &[u8]| {
        f.bytes(tag);
        f.u32(b.len() as u32);
        f.bytes(b);
    };
    chunk(&mut f, b"BKHD", &bk.0);
    if !media.is_empty() {
        chunk(&mut f, b"DIDX", &didx.0);
        chunk(&mut f, b"DATA", &data.0);
    }
    let mut h = W::default();
    h.u32(hirc.len() as u32);
    for (ty, b) in &hirc {
        h.u8(*ty);
        h.u32(b.len() as u32);
        h.bytes(b);
    }
    chunk(&mut f, b"HIRC", &h.0);
    rep.push(format!("bank size {} bytes: {} HIRC objects, {} media ({} bytes)", f.0.len(), hirc.len(), media.len(), data.0.len()));
    Ok(Built { bytes: f.0, report: rep })
}

// ---------------------------------------------------------------------------------------------
// read-back validation (independent of the writer: chunk walk + sd-data's v88 parser)

pub fn validate(st: Option<&Stock>, b: &[u8], names: &Names) -> Result<Vec<String>, String> {
    let mut rep = Vec::new();
    let mut p = 0;
    let mut bank_id = 0;
    let mut didx: Vec<(u32, u32, u32)> = Vec::new();
    let mut data: Option<(usize, usize)> = None;
    let mut hirc: Option<&[u8]> = None;
    while p + 8 <= b.len() {
        let tag = &b[p..p + 4];
        let sz = u32_at(b, p + 4).unwrap() as usize;
        let body = b.get(p + 8..p + 8 + sz).ok_or("chunk past end of file")?;
        match tag {
            b"BKHD" => {
                if u32_at(body, 0) != Some(88) {
                    return Err("BKHD version != 88".into());
                }
                bank_id = u32_at(body, 4).unwrap();
                if u32_at(body, 12) != Some(1) {
                    return Err("bFeedbackInBank must be 1 (every NodeBase ends with a feedback bus)".into());
                }
            }
            b"DIDX" => {
                for k in 0..sz / 12 {
                    didx.push((u32_at(body, 12 * k).unwrap(), u32_at(body, 12 * k + 4).unwrap(), u32_at(body, 12 * k + 8).unwrap()));
                }
            }
            b"DATA" => {
                if (p + 8) % 16 != 0 {
                    return Err("DATA body not 16-aligned in the file".into());
                }
                data = Some((p + 8, sz));
            }
            b"HIRC" => hirc = Some(body),
            t => rep.push(format!("note: chunk {:?} ignored", String::from_utf8_lossy(t))),
        }
        p += 8 + sz;
    }
    if p != b.len() {
        return Err("trailing bytes after the last chunk".into());
    }
    if bank_id == 0 {
        return Err("no BKHD".into());
    }
    let mut media: HashMap<u32, (u32, u32)> = HashMap::new();
    if let Some((d0, dsz)) = data {
        for (id, off, size) in &didx {
            if off % 16 != 0 || (off + size) as usize > dsz {
                return Err(format!("media {id:08X}: offset {off} size {size} outside DATA / unaligned"));
            }
            let w = &b[d0 + *off as usize..d0 + (*off + *size) as usize];
            let (ch, rate, frames) = check_pcm_wem(w).map_err(|e| format!("media {id:08X}: {e}"))?;
            rep.push(format!("media {id:08X}: PCM {ch} ch {rate} Hz {frames} frames ({:.2} s)", frames as f32 / rate as f32));
            media.insert(*id, (*off, *size));
        }
    } else if !didx.is_empty() {
        return Err("DIDX without DATA".into());
    }
    let h = hirc.ok_or("no HIRC")?;
    let n = u32_at(h, 0).unwrap() as usize;
    let mut q = 4;
    let mut nodes: HashMap<u32, Node> = HashMap::new();
    let mut types: BTreeMap<u8, usize> = BTreeMap::new();
    let mut order: HashMap<u32, usize> = HashMap::new();
    for k in 0..n {
        let ty = h[q];
        let sz = u32_at(h, q + 1).unwrap() as usize;
        let body = h.get(q + 5..q + 5 + sz).ok_or("HIRC object past end")?;
        q += 5 + sz;
        *types.entry(ty).or_default() += 1;
        let id = u32_at(body, 0).unwrap();
        order.insert(id, k);
        if let Some(st) = st {
            if st.ids.contains(&id) {
                return Err(format!("object {id:08X} exists in a stock bank"));
            }
        }
        match ty {
            14 => {
                nodes.insert(id, Node::Other(14));
            }
            3 if u16_at(body, 4).map(|k| k >> 8) == Some(1) => {
                // Stop: u16 type, target, bIsBus, props, ranged, fade curve, u32 exceptions (0)
                let mut r = 4 + 2 + 4 + 1;
                let np = body[r] as usize;
                r += 1 + 5 * np;
                let nr = body[r] as usize;
                r += 1 + 9 * nr;
                r += 1;
                let ne = u32_at(body, r).ok_or("stop action truncated")? as usize;
                r += 4 + 5 * ne;
                if r != body.len() {
                    return Err(format!("stop action {id:08X}: {} bytes, layout ends at {r}", body.len()));
                }
                nodes.insert(id, Node::Action { kind: u16_at(body, 4).unwrap(), target: u32_at(body, 6).unwrap(), bank: 0, props: Default::default() });
            }
            _ => {
                let (pid, node) = parse_node(ty, body).ok_or(format!("object {id:08X} (type {ty}) not consumed exactly by sd_data::audio::parse_node"))?;
                if pid != id {
                    return Err("id mismatch".into());
                }
                if let Node::Sound { plugin, stream, src, .. } = &node {
                    if *plugin != PLUGIN_PCM || *stream != 0 {
                        return Err(format!("sound {id:08X}: plugin {plugin:08X} stream {stream}"));
                    }
                    let (off, size) = media.get(src).ok_or(format!("sound {id:08X}: media {src:08X} not in DIDX"))?;
                    if u32_at(body, 20) != Some(*off) || u32_at(body, 24) != Some(*size) {
                        return Err(format!("sound {id:08X}: offset/size differ from DIDX"));
                    }
                }
                nodes.insert(id, node);
            }
        }
    }
    if q != h.len() {
        return Err("HIRC has trailing bytes".into());
    }
    rep.push(format!("HIRC: {n} objects, types {types:?}, all consumed exactly by sd_data::audio::parse_node (stop actions by the v88 Stop layout)"));
    // references
    for (id, node) in &nodes {
        let refs: Vec<u32> = match node {
            Node::Event { actions } => actions.clone(),
            Node::Action { target, .. } => vec![*target],
            Node::RanSeq { children, playlist, .. } => children.iter().copied().chain(playlist.iter().map(|p| p.0)).collect(),
            Node::Layer { children, layers, .. } => children.iter().copied().chain(layers.iter().flat_map(|l| l.assocs.iter().map(|a| a.0))).collect(),
            _ => vec![],
        };
        for r in refs {
            if !nodes.contains_key(&r) {
                return Err(format!("{id:08X} references {r:08X}, not in this bank"));
            }
            // stock order: children / targets / actions come before what references them
            if order[&r] > order[id] {
                return Err(format!("{id:08X} precedes {r:08X} which it references (load order: AK_IDNotFound)"));
            }
        }
        if let Some(b) = node.base() {
            if b.parent != 0 && !nodes.contains_key(&b.parent) {
                return Err(format!("{id:08X}: parent {:08X} not in this bank", b.parent));
            }
            if b.parent == 0 && b.bus == 0 {
                return Err(format!("{id:08X}: top-level node without an output bus"));
            }
            if let (Some(st), true) = (st, b.parent == 0) {
                if b.attenuation != 0 && !nodes.contains_key(&b.attenuation) && !st.ids.contains(&b.attenuation) {
                    return Err(format!("{id:08X}: attenuation {:08X} missing", b.attenuation));
                }
            }
        }
    }
    // event resolution through sd-data's resolver on a database of this bank alone
    let db = SoundDb { pcks: Vec::new(), nodes, media: HashMap::new(), streams: HashMap::new(), stats: Default::default() };
    let mut evs: Vec<(&u32, &Node)> = db.nodes.iter().filter(|(_, n)| matches!(n, Node::Event { .. })).collect();
    evs.sort_by_key(|(i, _)| **i);
    for (id, n) in evs {
        let Node::Event { actions } = n else { continue };
        let mut rng = 0x1234_5678_9ABC_DEF0u64 ^ *id as u64;
        let v = db.resolve_event(*id, &|_| None, &mut rng);
        let kinds: Vec<String> = actions
            .iter()
            .filter_map(|a| match db.nodes.get(a) {
                Some(Node::Action { kind, target, props, .. }) => Some(format!("{}{} {:08X}{}", if kind >> 8 == 4 { "play" } else { "stop" }, "", target, if props.delay_ms > 0 { format!(" +{}ms", props.delay_ms) } else { String::new() })),
                _ => None,
            })
            .collect();
        let plays = actions.iter().any(|a| matches!(db.nodes.get(a), Some(Node::Action { kind, .. }) if kind >> 8 == 4));
        if plays && v.is_empty() {
            return Err(format!("event {} resolves to no voice", names.of(*id)));
        }
        let srcs: HashSet<u32> = v.iter().map(|x| x.src).collect();
        for s in &srcs {
            if !media.contains_key(s) {
                return Err(format!("event {id:08X}: voice media {s:08X} not in this bank"));
            }
        }
        rep.push(format!(
            "event {}: [{}] -> {} voice(s){}{}",
            names.of(*id),
            kinds.join(", "),
            v.len(),
            if v.iter().any(|x| x.looping) { ", looping" } else { "" },
            if v.iter().any(|x| x.is3d) { ", 3D" } else { "" }
        ));
    }
    rep.insert(0, format!("read back {bank_id:08X}: {} bytes OK", b.len()));
    Ok(rep)
}

// ---------------------------------------------------------------------------------------------
// commands

pub fn cmd_bank(args: &[String], dg: &str) -> Result<(), String> {
    let pos: Vec<&String> = {
        let mut v = Vec::new();
        let mut skip = false;
        for a in args {
            if skip {
                skip = false;
                continue;
            }
            if a.starts_with("--") {
                skip = true;
                continue;
            }
            v.push(a);
        }
        v
    };
    let spec = pos.first().ok_or("usage: sdpack audio-bank <spec.json> --out <file.bnk> [--report <txt>]")?;
    let out = PathBuf::from(arg(args, "--out").ok_or("--out <file.bnk> required")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let text = std::fs::read_to_string(spec.as_str()).map_err(|e| format!("{spec}: {e}"))?;
    let j: serde_json::Value = serde_json::from_str(&text).map_err(|e| format!("{spec}: {e}"))?;
    let dir = Path::new(spec.as_str()).parent().unwrap_or(Path::new(".")).to_path_buf();
    let (bank, objs) = parse_spec(&j, &dir)?;
    let st = Stock::open(&game)?;
    let names = Names::load(None);
    let built = build(&st, &names, &bank, &objs)?;
    let mut names = names;
    for o in &objs {
        names.by_id.insert(fnv1(obj_name(o)), obj_name(o).to_string());
    }
    let mut rep = built.report;
    let v = validate(Some(&st), &built.bytes, &names)?;
    rep.extend(v);
    if let Some(d) = out.parent() {
        std::fs::create_dir_all(d).map_err(|e| e.to_string())?;
    }
    std::fs::write(&out, &built.bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    // second read-back from disk
    let disk = std::fs::read(&out).map_err(|e| e.to_string())?;
    validate(Some(&st), &disk, &names)?;
    rep.push(format!("wrote {} ({} bytes); re-read from disk OK", out.display(), disk.len()));
    rep.push("AUDIOBANK_VERIFY PASSED".into());
    let txt = rep.join("\n");
    println!("{txt}");
    if let Some(r) = arg(args, "--report") {
        std::fs::write(&r, txt + "\n").map_err(|e| format!("{r}: {e}"))?;
    }
    Ok(())
}

fn id_arg(s: &str) -> u32 {
    s.strip_prefix('#').and_then(|h| u32::from_str_radix(h, 16).ok()).unwrap_or_else(|| fnv1(s))
}

fn dump_node(st: &Stock, names: &Names, id: u32, depth: usize, max_depth: usize) {
    let pad = "  ".repeat(depth);
    let Some(o) = st.objs.get(&id) else {
        println!("{pad}{} MISSING", names.of(id));
        return;
    };
    let node = parse_node(o.ty, &o.body);
    let mut line = format!("{pad}[{}] {} bank {}", o.ty, names.of(id), names.of(o.bank));
    if let Some(bs) = base_start(o.ty, &o.body) {
        if let Some(s) = base_secs(&o.body, bs) {
            let b = &o.body;
            let (pv, rv) = props_map(b, s.props);
            let pstr: Vec<String> = pv.iter().map(|(k, v)| if *k == 7 || *k == 5 || *k == 6 { format!("{k:#x}={v}") } else { format!("{k:#x}={:.2}", f32::from_bits(*v)) }).collect();
            let rstr: Vec<String> = rv.iter().map(|(k, a, z)| format!("{k:#x}=[{a:.1},{z:.1}]")).collect();
            let pos = &b[s.pos.0..s.pos.1];
            line += &format!(" bus {} parent {:08X} props {{{}}} rnd {{{}}} pos {:02X?} aux {:02X?} adv {:02X?} states {}B", if u32_at(b, s.bus) == Some(0) { "0".into() } else { names.of(u32_at(b, s.bus).unwrap()) }, u32_at(b, s.parent).unwrap(), pstr.join(" "), rstr.join(" "), &pos[..pos.len().min(16)], &b[s.aux.0..s.aux.1], &b[s.adv.0..s.adv.1], s.states.1 - s.states.0);
            for r in split_rtpcs(b, s.rtpc) {
                let gp = u32_at(&r, 0).unwrap();
                let pts: Vec<String> = (0..u16_at(&r, 13).unwrap() as usize).map(|i| format!("({:.2},{:.2},{})", f32_at(&r, 15 + 12 * i).unwrap(), f32_at(&r, 19 + 12 * i).unwrap(), u32_at(&r, 23 + 12 * i).unwrap())).collect();
                line += &format!("\n{pad}    rtpc {} param {} scaling {} {}", names.of(gp), u32_at(&r, 4).unwrap(), r[12], pts.join(" "));
            }
        }
    }
    println!("{line}");
    let Some((_, node)) = node else {
        println!("{pad}  (not parsed by sd-data: type {})", o.ty);
        return;
    };
    if depth >= max_depth {
        return;
    }
    match node {
        Node::Sound { plugin, stream, src, file, .. } => {
            let extra = match st.wem(src) {
                Some(w) if w.len() >= 0x2C => format!(" fmt tag {:04X} ch {} rate {} fmt size {:#x} [+0x10..0x18] {:02X?}", u16_at(&w, 0x14).unwrap(), u16_at(&w, 0x16).unwrap(), u32_at(&w, 0x18).unwrap(), u32_at(&w, 0x10).unwrap(), &w[0x24..0x2C]),
                _ => String::new(),
            };
            println!("{pad}  source plugin {plugin:08X} stream {stream} src {src:08X} file {file:08X} body[4..28] {:02X?}{extra}", &o.body[4..o.body.len().min(29)]);
        }
        Node::RanSeq { children, playlist, loop_count, random, mode, continuous, .. } => {
            println!("{pad}  ranseq mode {mode} random {random} loop {loop_count} continuous {continuous} playlist {}", playlist.len());
            for c in children {
                dump_node(st, names, c, depth + 1, max_depth);
            }
        }
        Node::Switch { group, default, switches, .. } => {
            println!("{pad}  switch group {} default {}", names.of(group), names.of(default));
            for (s, l) in switches {
                println!("{pad}  case {}:", names.of(s));
                for c in l {
                    dump_node(st, names, c, depth + 2, max_depth);
                }
            }
        }
        Node::Layer { children, layers, .. } => {
            for (i, l) in layers.iter().enumerate() {
                println!("{pad}  layer {i} xfade {} rtpcs {}", names.of(l.xfade_param), l.rtpcs.len());
                for r in &l.rtpcs {
                    println!("{pad}    layer rtpc {} param {} {:?}", names.of(r.game_param), r.param, r.curve);
                }
                for (c, cv) in &l.assocs {
                    println!("{pad}    assoc {c:08X} {:?}", cv);
                }
            }
            for c in children {
                dump_node(st, names, c, depth + 1, max_depth);
            }
        }
        Node::ActorMixer { children, .. } => println!("{pad}  actor-mixer, {} children", children.len()),
        Node::Event { actions } => {
            for a in actions {
                dump_node(st, names, a, depth + 1, max_depth);
            }
        }
        Node::Action { kind, target, bank, props } => {
            println!("{pad}  action {kind:#06x} target {} bank {} delay {} body {:02X?}", names.of(target), names.of(bank), props.delay_ms, &o.body);
            if kind >> 8 == 4 {
                dump_node(st, names, target, depth + 1, max_depth);
            }
        }
        Node::Dialogue { groups, tree, .. } => println!("{pad}  dialogue groups {:?} nodes {}", groups.iter().map(|g| names.of(*g)).collect::<Vec<_>>(), tree.len()),
        _ => {}
    }
}

pub fn cmd_info(args: &[String], dg: &str) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let depth: usize = arg(args, "--depth").and_then(|d| d.parse().ok()).unwrap_or(12);
    let pos: Vec<String> = {
        let mut v = Vec::new();
        let mut skip = false;
        for a in args {
            if skip {
                skip = false;
                continue;
            }
            if a.starts_with("--") {
                skip = true;
                continue;
            }
            v.push(a.clone());
        }
        v
    };
    let what = pos.first().map(String::as_str).unwrap_or("");
    let names = Names::load(None);
    match what {
        "ids" => {
            let st = Stock::open(&game)?;
            for n in &pos[1..] {
                let id = fnv1(n);
                println!("{id:08X} {n}: stock hirc {} bank {} media {} stream {} name {:?}", st.ids.contains(&id), st.banks.contains(&id), st.media.contains(&id), st.streams.contains(&id), names.by_id.get(&id));
            }
        }
        "event" | "node" => {
            let st = Stock::open(&game)?;
            for n in &pos[1..] {
                let id = id_arg(n);
                println!("== {}", names.of(id));
                dump_node(&st, &names, id, 0, depth);
                if what == "node" {
                    let mut p = st.node(id).and_then(|(_, n)| n.base().map(|b| b.parent)).unwrap_or(0);
                    while p != 0 {
                        dump_node(&st, &names, p, 1, 0);
                        p = st.node(p).and_then(|(_, n)| n.base().map(|b| b.parent)).unwrap_or(0);
                    }
                }
            }
        }
        "like" => {
            let st = Stock::open(&game)?;
            for n in &pos[1..] {
                let from = resolve_like(&st, n)?;
                let t = template(&st, from)?;
                println!("{n} -> {} {:?}", names.of(from), t);
            }
        }
        "dialog" => {
            let st = Stock::open(&game)?;
            let voice = pos.get(1).map(|v| fnv1(v)).ok_or("dialog <VOICE> [ACTION]")?;
            let act = pos.get(2).map(|v| fnv1(v));
            let Some((_, Node::Dialogue { groups, tree, .. })) = st.node(D_TAGS) else { return Err("d_tags not found".into()) };
            println!("d_tags groups {:?}", groups.iter().map(|g| names.of(*g)).collect::<Vec<_>>());
            fn walk(tree: &[sd_data::audio::DNode], i: usize, d: usize, depth: usize, path: &mut Vec<u32>, out: &mut Vec<(Vec<u32>, u32, u16)>) {
                if d == depth {
                    out.push((path.clone(), tree[i].value, tree[i].probability));
                    return;
                }
                let n = tree[i];
                let (f, c) = ((n.value & 0xFFFF) as usize, (n.value >> 16) as usize);
                for k in f..f + c {
                    path.push(tree[k].key);
                    walk(tree, k, d + 1, depth, path, out);
                    path.pop();
                }
            }
            let mut out = Vec::new();
            walk(&tree, 0, 0, groups.len(), &mut Vec::new(), &mut out);
            for (path, leaf, prob) in out {
                if path[0] != voice && path[0] != 0 {
                    continue;
                }
                if let Some(a) = act {
                    if path.get(1) != Some(&a) {
                        continue;
                    }
                }
                let p: Vec<String> = path.iter().map(|k| if *k == 0 { "*".into() } else { names.by_id.get(k).cloned().unwrap_or(format!("{k:08X}")) }).collect();
                println!("{} -> {} p{}", p.join("/"), names.of(leaf), prob);
                if act.is_some() {
                    dump_node(&st, &names, leaf, 1, depth);
                }
            }
        }
        "clip" => {
            use sd_data::actiontree::ActionTree;
            use sd_data::bigfile::BigFile;
            let want: Vec<u32> = pos[1..].iter().map(|n| sd_data::hash::hash32_upper(n)).collect();
            let ats = sd_data::hash::hash32("AudioTrackSimple");
            let at = sd_data::hash::hash32("AudioTrack");
            let b = BigFile::open(game.join("Global")).map_err(|e| e.to_string())?;
            for e in &b.entries {
                let Ok(d) = b.read(e) else { continue };
                let Ok(cs) = sd_data::chunk::walk(&d) else { continue };
                for c in &cs {
                    let Ok(Some(t)) = ActionTree::parse(c) else { continue };
                    for (u, off) in t.bank_clips() {
                        let Some(k) = want.iter().position(|w| *w == u) else { continue };
                        println!("{} (file {:08X}) clip {}", t.name, e.uid, pos[1 + k]);
                        for tr in t.clip_tracks(off) {
                            let cl = t.class_of(tr).unwrap_or(0);
                            let tt = t.track_times(tr);
                            if cl == ats || cl == at {
                                let ev = t.rd.u32(tr + 0x3C).unwrap_or(0);
                                println!("  t {:.3} {} event {}", tt.0, if cl == ats { "AudioTrackSimple" } else { "AudioTrack" }, names.of(ev));
                            } else {
                                println!("  t {:.3} class {cl:08X}", tt.0);
                            }
                        }
                    }
                }
            }
        }
        "bank" => {
            let f = pos.get(1).ok_or("bank <file.bnk>")?;
            let b = std::fs::read(f).map_err(|e| e.to_string())?;
            let st = if arg(args, "--nostock").is_some() { None } else { Some(Stock::open(&game)?) };
            for l in validate(st.as_ref(), &b, &names)? {
                println!("{l}");
            }
        }
        _ => return Err("usage: sdpack audio-info event|node|like|dialog|clip|ids|bank ...".into()),
    }
    Ok(())
}
