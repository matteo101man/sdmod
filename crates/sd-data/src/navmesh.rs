//! hkaiNavMesh (Havok AI 2013.2, x64) embedded in world-cell chunks (e.g. chunk DD3C7B19 in
//! Game 45A5E9A1 = NP_DOJO). Layout derived from the packfile (hkArray probe, `SDDUMP_HKPROBE`)
//! and the public 2013 class order [N: counts/pointers from fixups, I: field names]:
//! * object: m_faces hkArray @0x10, m_edges @0x20, m_vertices @0x30 (hkVector4, world space,
//!   Z up), m_streamingSets @0x40, m_faceData @0x50, m_edgeData @0x60, strides, flags,
//!   aabb (min, max) after.
//! * Face (16 B): i32 startEdgeIndex, i32 startUserEdgeIndex, i16 numEdges, i16 numUserEdges,
//!   i16 clusterIndex, pad.
//! * Edge (20 B): i32 a, i32 b, u32 oppositeEdge, u32 oppositeFace (0xFFFFFFFF = boundary),
//!   u8 flags, pad, hkHalf userEdgeCost.
//! Validated by `check`: every face's edges form a closed vertex loop (edge.b == next.a) and
//! opposite edges point back with reversed vertices.

use crate::havok::{Packfile, Ptr};

#[derive(Debug, Clone)]
pub struct NavMesh {
    pub vertices: Vec<[f32; 3]>,
    /// per face: its vertex loop (edge `a` vertices in order)
    pub faces: Vec<Vec<usize>>,
    /// per face: its edges as (a, b, opposite face or None)
    pub face_edges: Vec<Vec<(usize, usize, Option<usize>)>>,
}

fn u32a(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}

impl NavMesh {
    pub fn read(pf: &Packfile, obj: Ptr) -> Result<NavMesh, String> {
        let arr = |off: usize| {
            let (p, n) = pf.array(Ptr { section: obj.section, offset: obj.offset + off });
            p.map(|p| (pf.at(p), n)).ok_or(format!("array @{off:#x} null"))
        };
        let (fb, nf) = arr(0x10)?;
        let (eb, ne) = arr(0x20)?;
        let (vb, nv) = arr(0x30)?;
        let f32a = |b: &[u8], o: usize| u32a(b, o).map(f32::from_bits).unwrap_or(f32::NAN);
        let vertices: Vec<[f32; 3]> = (0..nv).map(|i| [f32a(vb, i * 16), f32a(vb, i * 16 + 4), f32a(vb, i * 16 + 8)]).collect();
        let edge = |i: usize| -> Option<(usize, usize, Option<usize>)> {
            let o = i * 20;
            let a = u32a(eb, o)? as usize;
            let b = u32a(eb, o + 4)? as usize;
            let of = u32a(eb, o + 12)?;
            // packed key: low 22 bits = face index within the section [I]
            Some((a, b, (of != u32::MAX).then_some((of & 0x3F_FFFF) as usize)))
        };
        let mut faces = Vec::with_capacity(nf);
        let mut face_edges = Vec::with_capacity(nf);
        for f in 0..nf {
            let o = f * 16;
            let start = u32a(fb, o).ok_or("face")? as usize;
            let n = i16::from_le_bytes(fb.get(o + 8..o + 10).ok_or("face")?.try_into().unwrap()) as usize;
            if start + n > ne {
                return Err(format!("face {f}: edges {start}+{n} > {ne}"));
            }
            let es: Vec<_> = (start..start + n).map(|i| edge(i).ok_or("edge")).collect::<Result<_, _>>()?;
            faces.push(es.iter().map(|e| e.0).collect());
            face_edges.push(es);
        }
        Ok(NavMesh { vertices, faces, face_edges })
    }

    /// Structural check; returns (boundary edge count, problems).
    pub fn check(&self) -> (usize, Vec<String>) {
        let mut bad = Vec::new();
        let mut boundary = 0;
        for (f, es) in self.face_edges.iter().enumerate() {
            for (k, e) in es.iter().enumerate() {
                let nx = es[(k + 1) % es.len()];
                if e.1 != nx.0 {
                    bad.push(format!("face {f}: edge {k} b={} != next a={}", e.1, nx.0));
                }
                if e.0 >= self.vertices.len() || e.1 >= self.vertices.len() {
                    bad.push(format!("face {f}: vertex out of range"));
                }
                match e.2 {
                    None => boundary += 1,
                    Some(of) => {
                        let back = self.face_edges.get(of).is_some_and(|oes| oes.iter().any(|o| o.0 == e.1 && o.1 == e.0 && o.2 == Some(f)));
                        if !back {
                            bad.push(format!("face {f}: opposite face {of} has no reverse edge"));
                        }
                    }
                }
            }
        }
        if self.vertices.iter().flatten().any(|v| !v.is_finite()) {
            bad.push("non-finite vertex".into());
        }
        (boundary, bad)
    }

    /// Face containing the ground point (x, y) and the surface height there (faces are convex
    /// polygons; height from a fan triangle). Highest face if several overlap (stairs/levels:
    /// caller picks by `near_z`).
    pub fn locate(&self, x: f32, y: f32, near_z: f32) -> Option<(usize, f32)> {
        let mut best: Option<(usize, f32)> = None;
        for (f, loop_) in self.faces.iter().enumerate() {
            let p = |i: usize| self.vertices[loop_[i]];
            let n = loop_.len();
            for k in 1..n.saturating_sub(1) {
                let (a, b, c) = (p(0), p(k), p(k + 1));
                let d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
                if d.abs() < 1e-9 {
                    continue;
                }
                let l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
                let l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
                let l3 = 1.0 - l1 - l2;
                let eps = -1e-4;
                if l1 >= eps && l2 >= eps && l3 >= eps {
                    let z = l1 * a[2] + l2 * b[2] + l3 * c[2];
                    if best.is_none_or(|(_, bz)| (z - near_z).abs() < (bz - near_z).abs()) {
                        best = Some((f, z));
                    }
                    break;
                }
            }
        }
        best
    }
}
