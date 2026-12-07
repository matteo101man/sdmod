//! ActionTreeResource (chunk 0x4BCE8537): `.act` trees and `.abk` animation banks.
//! Layout from TheoryEngine `actiontree/*.hh` (x64), checked by `sddump acttree`:
//! * payload @0x58 qOffset64 root node, @0x60 qOffset64 type table.
//! * type table: u32 first fixup offset (/4), u32 entry count, qOffset64 entries; entry =
//!   {u32 class uid, fn ptr} (16 bytes).
//! * every polymorphic object starts with its vtable slot; on disk it holds a fixup record
//!   {bits 0..22: next fixup offset / 4 (from payload start), bits 23..31: type-table index}.
//!   Walking the chain gives (object offset, class uid) for every object.

use crate::chunk::Chunk;

pub const CHUNK_BLEND_TREE: u32 = 0x036C_2E8E;
pub const CHUNK_ACTION_TREE: u32 = 0x4BCE_8537;

pub struct Rd<'a>(pub &'a [u8]);

impl Rd<'_> {
    pub fn u8(&self, o: usize) -> Option<u8> {
        self.0.get(o).copied()
    }
    pub fn u16(&self, o: usize) -> Option<u16> {
        self.0.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]))
    }
    pub fn u32(&self, o: usize) -> Option<u32> {
        self.0.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()))
    }
    pub fn i32(&self, o: usize) -> Option<i32> {
        self.u32(o).map(|v| v as i32)
    }
    pub fn f32(&self, o: usize) -> Option<f32> {
        self.u32(o).map(f32::from_bits)
    }
    /// self-relative qOffset64 (None if 0 or out of range)
    pub fn rel(&self, o: usize) -> Option<usize> {
        let v = i64::from_le_bytes(self.0.get(o..o + 8)?.try_into().unwrap());
        if v == 0 {
            return None;
        }
        let t = o as i64 + v;
        (t >= 0 && (t as usize) < self.0.len()).then_some(t as usize)
    }
    /// BinString: s64 offset relative to itself, low bit = dynamic flag.
    /// NUL-terminated string at offset `o`.
    pub fn cstr(&self, o: usize) -> Option<String> {
        let b = self.0.get(o..)?;
        let e = b.iter().position(|&c| c == 0)?;
        Some(String::from_utf8_lossy(&b[..e]).into_owned())
    }

    pub fn binstr(&self, o: usize) -> Option<String> {
        let v = i64::from_le_bytes(self.0.get(o..o + 8)?.try_into().unwrap()) & !1;
        if v == 0 {
            return Some(String::new());
        }
        let s = self.0.get((o as i64 + v) as usize..)?;
        let e = s.iter().position(|&c| c == 0).unwrap_or(s.len());
        Some(String::from_utf8_lossy(&s[..e]).into_owned())
    }
}

pub struct ActionTree<'a> {
    pub name: String,
    pub rd: Rd<'a>,
    pub root: Option<usize>,
    /// object offset -> class uid
    pub objects: std::collections::BTreeMap<usize, u32>,
    pub type_uids: Vec<u32>,
}

impl<'a> ActionTree<'a> {
    pub fn parse(c: &Chunk<'a>) -> Result<Option<ActionTree<'a>>, String> {
        // BlendTreeResource (.btr/.rig2/.wst, chunk 036C2E8E) uses the same object/fixup scheme [N]
        if c.uid != CHUNK_ACTION_TREE && c.uid != CHUNK_BLEND_TREE {
            return Ok(None);
        }
        let rd = Rd(c.data());
        let root = rd.rel(0x58);
        let tt = rd.rel(0x60).ok_or("no type table")?;
        let first = rd.u32(tt).ok_or("type table")? as usize * 4;
        let n = rd.u32(tt + 4).ok_or("type table")? as usize;
        let ents = rd.rel(tt + 8);
        let mut type_uids = Vec::with_capacity(n);
        if let Some(e) = ents {
            for i in 0..n {
                type_uids.push(rd.u32(e + i * 16).ok_or("type entry")?);
            }
        }
        let mut objects = std::collections::BTreeMap::new();
        let mut off = first;
        let mut guard = 0usize;
        while off != 0 {
            let w = rd.u32(off).ok_or_else(|| format!("fixup chain leaves resource at {off:#x}"))?;
            let idx = (w >> 23) as usize;
            let uid = *type_uids.get(idx).ok_or_else(|| format!("fixup type index {idx} >= {n}"))?;
            if objects.insert(off, uid).is_some() {
                return Err(format!("fixup chain loops at {off:#x}"));
            }
            off = (w & 0x7F_FFFF) as usize * 4;
            guard += 1;
            if guard > 5_000_000 {
                return Err("fixup chain too long".into());
            }
        }
        Ok(Some(ActionTree { name: c.resource_name().unwrap_or("").to_string(), rd, root, objects, type_uids }))
    }

    pub fn class_of(&self, off: usize) -> Option<u32> {
        self.objects.get(&off).copied()
    }

    /// [N, derived from data: `SDDUMP_FIELDS` pointer map of Chan.act] Objects carry an 8-byte
    /// header after the fixup slot that TheoryEngine omits, so its offsets shift by +8:
    /// ActionNode parent @0x10, id @0x28; Implementation conditions @0x38, track group @0x40,
    /// children BinPtrArray count @0x48 (low 31 bits) + array @0x50.
    pub fn children(&self, node: usize) -> Vec<usize> {
        let n = (self.rd.u32(node + 0x48).unwrap_or(0) & 0x7FFF_FFFF) as usize;
        let Some(arr) = self.rd.rel(node + 0x50) else { return vec![] };
        (0..n.min(100_000)).filter_map(|i| self.rd.rel(arr + i * 8)).collect()
    }

    /// ConditionGroup at node +0x38: count @+0x20 (low 31 bits), array @+0x28 [N: field map].
    pub fn conditions(&self, node: usize) -> Vec<usize> {
        let Some(g) = self.rd.rel(node + 0x38) else { return vec![] };
        self.group_items(g)
    }

    /// Items of a ConditionGroup object (nested groups have the same layout).
    pub fn group_items(&self, g: usize) -> Vec<usize> {
        let n = (self.rd.u32(g + 0x20).unwrap_or(0) & 0x7FFF_FFFF) as usize;
        let Some(arr) = self.rd.rel(g + 0x28) else { return vec![] };
        (0..n.min(100_000)).filter_map(|i| self.rd.rel(arr + i * 8)).collect()
    }

    /// ActionRequestCondition: request enum index @+0x18 [I: index into ActionRequestEnum.xml
    /// order, 15 = Attack].
    pub fn request_of(&self, cond: usize) -> u32 {
        self.rd.u32(cond + 0x18).unwrap_or(u32::MAX)
    }

    /// TrackGroup at node +0x40: count @+0x10, array of offsets @+0x18.
    pub fn tracks(&self, node: usize) -> Vec<usize> {
        let Some(g) = self.rd.rel(node + 0x40) else { return vec![] };
        let n = (self.rd.u32(g + 0x10).unwrap_or(0) & 0x7FFF_FFFF) as usize;
        let Some(arr) = self.rd.rel(g + 0x18) else { return vec![] };
        (0..n.min(100_000)).filter_map(|i| self.rd.rel(arr + i * 8)).collect()
    }

    /// ActionNode id (name symbol) at +0x28.
    pub fn node_id(&self, node: usize) -> u32 {
        self.rd.u32(node + 0x28).unwrap_or(0)
    }

    pub fn parent(&self, node: usize) -> Option<usize> {
        self.rd.rel(node + 0x10)
    }

    /// `.abk` banks: root AnimationGroup (name @+0x40, count @+0x78 low 31 bits, array @+0x80)
    /// -> SkeletalAnimation (clip name symbol @+0x40, track group @+0xB0) [N: data-derived].
    pub fn bank_clips(&self) -> Vec<(u32, usize)> {
        let Some(g) = self.root else { return vec![] };
        let n = (self.rd.u32(g + 0x78).unwrap_or(0) & 0x7FFF_FFFF) as usize;
        let Some(arr) = self.rd.rel(g + 0x80) else { return vec![] };
        (0..n.min(100_000)).filter_map(|i| self.rd.rel(arr + i * 8)).map(|c| (self.rd.u32(c + 0x40).unwrap_or(0), c)).collect()
    }

    pub fn bank_name(&self) -> u32 {
        self.root.and_then(|g| self.rd.u32(g + 0x40)).unwrap_or(0)
    }

    /// Event tracks of a SkeletalAnimation (track group @+0xB0).
    pub fn clip_tracks(&self, clip: usize) -> Vec<usize> {
        let Some(g) = self.rd.rel(clip + 0xB0) else { return vec![] };
        let n = (self.rd.u32(g + 0x10).unwrap_or(0) & 0x7FFF_FFFF) as usize;
        let Some(arr) = self.rd.rel(g + 0x18) else { return vec![] };
        (0..n.min(100_000)).filter_map(|i| self.rd.rel(arr + i * 8)).collect()
    }

    /// ITrack: time begin @+0x30, time end @+0x34 (seconds; -1 = end of node) [I].
    pub fn track_times(&self, track: usize) -> (f32, f32) {
        (self.rd.f32(track + 0x30).unwrap_or(0.0), self.rd.f32(track + 0x34).unwrap_or(-1.0))
    }

    /// AnimationTrack: start/end frame @+0x40/+0x44, blend in/out @+0x48/+0x4C, play rate
    /// @+0x50, priority @+0x54, weight set @+0x58, animation name symbol (upper) @+0x5C [I].
    pub fn anim_track(&self, track: usize) -> AnimTrack {
        let r = &self.rd;
        AnimTrack {
            start_frame: r.f32(track + 0x40).unwrap_or(0.0),
            end_frame: r.f32(track + 0x44).unwrap_or(-1.0),
            blend_in: r.f32(track + 0x48).unwrap_or(0.0),
            blend_out: r.f32(track + 0x4C).unwrap_or(0.0),
            play_rate: r.f32(track + 0x50).unwrap_or(1.0),
            priority: r.i32(track + 0x54).unwrap_or(0),
            weight_set: r.u32(track + 0x58).unwrap_or(0),
            anim_uid: r.u32(track + 0x5C).unwrap_or(0),
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub struct AnimTrack {
    pub start_frame: f32,
    pub end_frame: f32,
    pub blend_in: f32,
    pub blend_out: f32,
    pub play_rate: f32,
    pub priority: i32,
    pub weight_set: u32,
    pub anim_uid: u32,
}
