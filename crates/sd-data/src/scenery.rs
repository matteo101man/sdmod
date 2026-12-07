//! SceneryGroup (chunk 0x7480E00B): placed models of a world cell. Derived from data
//! (Game 0586B568 CELL_637), no reference headers exist:
//! * payload @0x58 u16 model-table count (37), u16 node count (251), u16, u16, u32
//! * qOffset64 @0x68 -> node records (96 B each); @0x70 -> node bounds (min.xyz pad max.xyz
//!   pad, 64 B with spare); @0x78 -> trailer; @0x80 -> model table
//! * cell AABB at @0x90 (min xyz, max xyz) [N: equals node-bounds[0]]
//! * node record: u32 uid @0, u16 @4 (0..5, [I] LOD/variant level), u16 @6 (child count [I]),
//!   qOffset64 @0x10 -> its model-table entry (points at entry tag), 4x4 matrix @0x20 (columns:
//!   x axis, y axis, z axis, translation; absolute world space, Z-up) [N]
//! * model-table entry (as seen from the node pointer): model uid @+40, name char[] @+0x50 [N]
//!   208/250 nodes of CELL_637 resolve to models in the install; the rest name
//!   LOF_BushLarge002_A (no such model ships) or the water surface.

use crate::chunk::Chunk;

pub const CHUNK_SCENERY_GROUP: u32 = 0x7480_E00B;

#[derive(Debug, Clone)]
pub struct Node {
    pub uid: u32,
    pub level: u16,
    pub children: u16,
    pub model_uid: u32,
    pub model_name: String,
    /// column-major 4x4 (Z-up world)
    pub matrix: [f32; 16],
}

#[derive(Debug, Clone)]
pub struct SceneryGroup {
    pub name: String,
    pub aabb_min: [f32; 3],
    pub aabb_max: [f32; 3],
    pub nodes: Vec<Node>,
}

impl SceneryGroup {
    pub fn parse(c: &Chunk) -> Option<SceneryGroup> {
        if c.uid != CHUNK_SCENERY_GROUP {
            return None;
        }
        let p = c.data();
        let u16a = |o: usize| p.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]));
        let u32a = |o: usize| p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()));
        let f32a = |o: usize| u32a(o).map(f32::from_bits);
        let rel = |o: usize| -> Option<usize> {
            let v = i64::from_le_bytes(p.get(o..o + 8)?.try_into().unwrap());
            (v != 0).then(|| (o as i64 + v) as usize).filter(|&x| x < p.len())
        };
        let count = u16a(0x5A)? as usize;
        let recs = rel(0x68)?;
        let mut nodes = Vec::with_capacity(count);
        for i in 0..count {
            let r = recs + i * 96;
            if r + 96 > p.len() {
                return None;
            }
            let (model_uid, model_name) = match rel(r + 0x10) {
                Some(t) => {
                    let nm = p.get(t + 0x50..(t + 0x90).min(p.len())).unwrap_or(&[]);
                    let e = nm.iter().position(|&b| b == 0).unwrap_or(nm.len());
                    (u32a(t + 40).unwrap_or(0), String::from_utf8_lossy(&nm[..e]).into_owned())
                }
                None => (0, String::new()),
            };
            let mut m = [0f32; 16];
            for (k, v) in m.iter_mut().enumerate() {
                *v = f32a(r + 0x20 + 4 * k).unwrap_or(0.0);
            }
            nodes.push(Node { uid: u32a(r)?, level: u16a(r + 4)?, children: u16a(r + 6)?, model_uid, model_name, matrix: m });
        }
        Some(SceneryGroup {
            name: c.resource_name().unwrap_or("").to_string(),
            aabb_min: [f32a(0x90)?, f32a(0x94)?, f32a(0x98)?],
            aabb_max: [f32a(0x9C)?, f32a(0xA0)?, f32a(0xA4)?],
            nodes,
        })
    }
}
