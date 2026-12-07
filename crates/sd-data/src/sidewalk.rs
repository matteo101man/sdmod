//! AISidewalkSection (chunk 0x2C81C14B): the pedestrian sidewalk graph of one world section.
//!
//! Layout [N, read off the bytes of Cell_293 (Game C934371E) and checked on 13 non-empty
//! section files out of 31 sampled across the city: 573 nodes, 628 strips, 618 node refs, every
//! qOffset lands inside its table and every local node ref carries the node's own id]:
//! * payload (after the 0x58-byte resource header): u32 section index @0x58 (the section's own
//!   index, also stored in every record; NOT the SectionLayout row), u16 node-ref count @0x5C,
//!   u16 strip-ref count @0x5E, u32 node count @0x60, u32 strip count @0x64, u32 @0x68 (unknown),
//!   qOffset64 node refs @0x70, qOffset64 strips @0x78, qOffset64 strip refs @0x80, nodes from
//!   @0x88.
//! * node (0x28): position f32x3 (world, Z up), u32 id, u32 section, f32 half width (m) [I name:
//!   it equals half the strip's end edge, e.g. 2.25 vs a 4.5 m edge], qOffset64 -> list of
//!   qOffset64 -> strip refs (the strips meeting at this node), u16 count, u16 1, u32 0.
//! * strip (0x50) = one walkable quad between two nodes: qOffset64 -> node ref of end A,
//!   qOffset64 -> node ref of end B, u32 id, u32 section, u32 flags (0x1B / 0x0B seen, meaning
//!   unknown), 4 corners f32x3: corners 0 and 3 lie on end A's edge, 1 and 2 on end B's.
//! * ref (0x30): 0x18 bytes runtime pointers (0), u32 section @0x18, u16 index @0x20 (node or
//!   strip index inside that section), u16 kind @0x22 (0 node, 1 strip), u32 id @0x24. Refs point
//!   into OTHER sections too (strips continue across cell borders).

use crate::chunk::Chunk;

pub const CHUNK_AI_SIDEWALK: u32 = 0x2C81_C14B;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Ref {
    pub section: u32,
    pub index: u16,
}

#[derive(Debug, Clone)]
pub struct Node {
    pub pos: [f32; 3],
    pub id: u32,
    pub half_width: f32,
    /// strips meeting here (possibly in neighbouring sections)
    pub strips: Vec<Ref>,
}

#[derive(Debug, Clone)]
pub struct Strip {
    /// end A / end B nodes (possibly in neighbouring sections)
    pub ends: [Ref; 2],
    pub id: u32,
    pub flags: u32,
    /// corners 0, 3 on end A; 1, 2 on end B
    pub corners: [[f32; 3]; 4],
}

#[derive(Debug, Clone)]
pub struct Sidewalk {
    pub section: u32,
    pub nodes: Vec<Node>,
    pub strips: Vec<Strip>,
}

fn u16a(p: &[u8], o: usize) -> Option<u16> {
    p.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]))
}
fn u32a(p: &[u8], o: usize) -> Option<u32> {
    p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()))
}
fn f32a(p: &[u8], o: usize) -> Option<f32> {
    u32a(p, o).map(f32::from_bits)
}
fn v3(p: &[u8], o: usize) -> Option<[f32; 3]> {
    Some([f32a(p, o)?, f32a(p, o + 4)?, f32a(p, o + 8)?])
}
/// self-relative qOffset64 at `o` (None if 0 or outside the payload)
fn rel(p: &[u8], o: usize) -> Option<usize> {
    let v = i64::from_le_bytes(p.get(o..o + 8)?.try_into().ok()?);
    let t = o as i64 + v;
    (v != 0 && t >= 0 && (t as usize) < p.len()).then_some(t as usize)
}
fn ref_at(p: &[u8], r: usize) -> Option<Ref> {
    Some(Ref { section: u32a(p, r + 0x18)?, index: u16a(p, r + 0x20)? })
}

impl Sidewalk {
    /// Parse an AISidewalkSection chunk. Ok(None) for other chunks; an empty graph (0 nodes) is
    /// common (18 of the 31 sampled section files, e.g. NP_Dojo).
    pub fn parse(c: &Chunk) -> Result<Option<Sidewalk>, String> {
        if c.uid != CHUNK_AI_SIDEWALK {
            return Ok(None);
        }
        let p = c.data();
        let e = |what: &str| format!("sidewalk: {what} out of range");
        let section = u32a(p, 0x58).ok_or_else(|| e("header"))?;
        let nn = u32a(p, 0x60).ok_or_else(|| e("header"))? as usize;
        let ns = u32a(p, 0x64).ok_or_else(|| e("header"))? as usize;
        if nn == 0 {
            return Ok(Some(Sidewalk { section, nodes: vec![], strips: vec![] }));
        }
        if nn > 100_000 || ns > 100_000 {
            return Err(format!("sidewalk: implausible counts {nn} nodes / {ns} strips"));
        }
        let strips_at = rel(p, 0x78).ok_or_else(|| e("strip table"))?;
        let mut nodes = Vec::with_capacity(nn);
        for i in 0..nn {
            let b = 0x88 + i * 0x28;
            let pos = v3(p, b).ok_or_else(|| e("node"))?;
            let n = u16a(p, b + 0x20).ok_or_else(|| e("node"))? as usize;
            let mut strips = Vec::with_capacity(n);
            if let Some(l) = rel(p, b + 0x18) {
                for k in 0..n {
                    let r = rel(p, l + 8 * k).ok_or_else(|| e("node strip list"))?;
                    strips.push(ref_at(p, r).ok_or_else(|| e("strip ref"))?);
                }
            }
            nodes.push(Node { pos, id: u32a(p, b + 0xC).unwrap_or(0), half_width: f32a(p, b + 0x14).unwrap_or(1.0), strips });
        }
        let mut strips = Vec::with_capacity(ns);
        for j in 0..ns {
            let b = strips_at + j * 0x50;
            let a = rel(p, b).and_then(|r| ref_at(p, r)).ok_or_else(|| e("strip end A"))?;
            let z = rel(p, b + 8).and_then(|r| ref_at(p, r)).ok_or_else(|| e("strip end B"))?;
            let mut corners = [[0f32; 3]; 4];
            for (k, cn) in corners.iter_mut().enumerate() {
                *cn = v3(p, b + 0x1C + 12 * k).ok_or_else(|| e("strip corner"))?;
            }
            strips.push(Strip { ends: [a, z], id: u32a(p, b + 0x10).unwrap_or(0), flags: u32a(p, b + 0x18).unwrap_or(0), corners });
        }
        Ok(Some(Sidewalk { section, nodes, strips }))
    }
}
