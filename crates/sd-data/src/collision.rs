//! Collision mesh bundle (chunk 0xBD226A08 = UFG::CollisionMeshBundleInventory, resource type
//! 0x1723EA91). Layout from the exe loader (FUN_140097af0 / FUN_140097ca0, Ghidra) [N]:
//! * payload @0x58 u32 N (bodies), @0x5C u32 packfile size; @0x88 N x u16 = index into the
//!   packfile's contents table per body; then N x 8-byte slots; Havok 2013.2 packfile at the next
//!   16-byte boundary (shapes: hkpExtendedMeshShape + MOPP, convex shapes, list shapes).
//! * after the packfile: N blobs, each 16-aligned, size u32 @+0xDC. A blob is the shape's mesh
//!   data: subpart count u32 @+0x38; self-relative qOffset64s: @+0x98 -> 0x30-byte per-subpart
//!   records (u32 vertex start @+0x20, u32 index start @+0x24), @+0xB8 -> float3 vertices
//!   (12 B), @+0xB0 -> u16 indices. The loader writes vertex base -> subpart +0x28, index base ->
//!   subpart +0x38 of the hkpExtendedMeshShape (subparts 0x90 B, array @+0xF0).
//! * hkpExtendedMeshShape TrianglesSubpart [N]: numTriangles @+0x20, numVertices @+0x30,
//!   vertex stride @+0x40 (12), index striding u32 @+0x48 (0x20006 = INT16, 6 B per triangle),
//!   hkQsTransform @+0x60 (translation, rotation xyzw @+0x70, scale @+0x80). Vertices are
//!   model-local (subpart 0 = LOI_CabinetOld001_A bounds) and placed by that transform.

use crate::chunk::Chunk;
use crate::havok::{Packfile, Ptr};

pub const CHUNK_COLLISION_MESH_BUNDLE: u32 = 0xBD22_6A08;

/// Step height of the character capsule [I]: the controller rule the ground systems already use
/// (ground found up to feet + 0.45 m, `stream::settle_z` eases steps in). No step value exists
/// in the data: default-component-CharacterPhysics has WalkCollisionRadius 0.32 /
/// MaxClimableSlope 65 deg / MaxForce 1000 [N props.txt] = hkpCharacterRigidBodyCinfo-style
/// parameters, where steps are climbed by the capsule, not by a step setting.
pub const STEP_HEIGHT: f32 = 0.45;

#[derive(Debug, Clone, Default)]
pub struct CollisionMesh {
    pub name: String,
    /// world-space triangles (Z up)
    pub triangles: Vec<[[f32; 3]; 3]>,
    pub subparts: usize,
    /// mesh bodies whose mesh data did not resolve (left out)
    pub skipped_blobs: usize,
    /// (body index, its triangles in `triangles`), for the body-paired bundles; bodies placed by
    /// CollisionInstanceResource records are swapped for their placed copies (`remove_bodies`)
    pub bodies: Vec<(usize, std::ops::Range<usize>)>,
}

/// hkpExtendedMeshShape TrianglesSubpart: (triangles, vertices, translation, rotation, scale)
type Sub = (usize, usize, [f32; 3], [f32; 4], [f32; 3]);
type Tri = [[f32; 3]; 3];

fn ems_subparts(pf: &Packfile, o: Ptr) -> Vec<Sub> {
    let (Some(a), cnt) = pf.array(Ptr { section: o.section, offset: o.offset + 0xF0 }) else { return Vec::new() };
    let raw = pf.at(a);
    let mut v = Vec::with_capacity(cnt);
    for k in 0..cnt {
        let r = k * 0x90;
        let f = |o: usize| f32a(raw, r + o).unwrap_or(0.0);
        v.push((
            u32a(raw, r + 0x20).unwrap_or(0) as usize,
            u32a(raw, r + 0x30).unwrap_or(0) as usize,
            [f(0x60), f(0x64), f(0x68)],
            [f(0x70), f(0x74), f(0x78), f(0x7C)],
            [f(0x80), f(0x84), f(0x88)],
        ));
    }
    v
}

/// Triangles of the mesh-data blob at `b` laid out by the subparts `sh` (subpart transforms
/// applied). None unless the blob's subpart count matches and every index resolves.
fn blob_tris(p: &[u8], b: usize, sh: &[Sub]) -> Option<Vec<Tri>> {
    let cnt = u32a(p, b + 0x38)? as usize;
    if cnt == 0 || cnt != sh.len() {
        return None;
    }
    let (recs, verts, inds) = (rel(p, b + 0x98)?, rel(p, b + 0xB8)?, rel(p, b + 0xB0)?);
    let mut tris = Vec::new();
    for (k, &(ntri, nvert, t, q, s)) in sh.iter().enumerate() {
        let r = recs + k * 0x30;
        let (vs, is) = (u32a(p, r + 0x20)? as usize, u32a(p, r + 0x24)? as usize);
        let vert = |i: usize| -> Option<[f32; 3]> {
            if i >= nvert {
                return None;
            }
            let o = verts + (vs + i) * 12;
            let l = [f32a(p, o)? * s[0], f32a(p, o + 4)? * s[1], f32a(p, o + 8)? * s[2]];
            let w = qrot(q, l);
            Some([w[0] + t[0], w[1] + t[1], w[2] + t[2]])
        };
        for tri in 0..ntri {
            let o = inds + (is + tri * 3) * 2;
            let ix = |j: usize| p.get(o + 2 * j..o + 2 * j + 2).map(|x| u16::from_le_bytes([x[0], x[1]]) as usize);
            tris.push([vert(ix(0)?)?, vert(ix(1)?)?, vert(ix(2)?)?]);
        }
    }
    Some(tris)
}

/// A collision bundle's body table [N layout, module docs]: body i = mesh-data blob i (uid
/// @blob+0x18) and shape = child idx[i] of the packfile's root hkpListShape.
struct Bundle<'a> {
    p: &'a [u8],
    pf: Packfile<'a>,
    idx: Vec<usize>,
    blobs: Vec<usize>,
    uids: Vec<u32>,
    /// root hkpListShape children (array data, count)
    children: Option<(Ptr, usize)>,
}

fn open_bundle(p: &[u8]) -> Result<Bundle<'_>, String> {
    let n = u32a(p, 0x58).ok_or("header")? as usize;
    let size = u32a(p, 0x5C).ok_or("header")? as usize;
    let idx: Vec<usize> = (0..n).map(|i| p.get(0x88 + i * 2..0x8A + i * 2).map(|x| u16::from_le_bytes([x[0], x[1]]) as usize).unwrap_or(usize::MAX)).collect();
    let pf_off = (0x88 + n * 2 + n * 8 + 15) & !15;
    let pf = Packfile::parse(p.get(pf_off..pf_off + size).ok_or("packfile out of range")?)?;
    let (mut blobs, mut uids) = (Vec::with_capacity(n), Vec::with_capacity(n));
    let mut b = pf_off + size;
    for _ in 0..n {
        b = (b + 15) & !15;
        blobs.push(b);
        uids.push(u32a(p, b + 0x18).unwrap_or(0));
        b += u32a(p, b + 0xDC).unwrap_or(0) as usize;
    }
    let children = pf.find_objects("hkpListShape").next().and_then(|root| match pf.array(Ptr { section: root.section, offset: root.offset + 0x30 }) {
        (Some(a), c) => Some((a, c)),
        _ => None,
    });
    Ok(Bundle { p, pf, idx, blobs, uids, children })
}

impl Bundle<'_> {
    fn class(&self, s: Ptr) -> &str {
        self.pf.objects.iter().find(|o| o.0 == s.section && o.1 == s.offset).map(|o| o.2.as_str()).unwrap_or("")
    }
    fn body_shape(&self, i: usize) -> Option<Ptr> {
        let (a, nc) = self.children?;
        let k = *self.idx.get(i)?;
        (k < nc).then(|| self.pf.deref(Ptr { section: a.section, offset: a.offset + k * 0x20 })).flatten()
    }
    /// The body's hkpExtendedMeshShape, directly or under its hkpMoppBvTreeShape (child shape
    /// pointer @+0x58 [N: 4/4 Cell_293 MOPPs, 96/96 library MOPPs point at an EMS or list there])
    fn body_ems(&self, i: usize) -> Option<Ptr> {
        let mut s = self.body_shape(i)?;
        if self.class(s) == "hkpMoppBvTreeShape" {
            s = self.pf.deref(Ptr { section: s.section, offset: s.offset + 0x58 })?;
        }
        (self.class(s) == "hkpExtendedMeshShape").then_some(s)
    }
    /// Local triangles of mesh body i (blob i laid out by the body's own EMS subparts).
    fn body_tris(&self, i: usize) -> Option<Vec<Tri>> {
        let e = self.body_ems(i)?;
        blob_tris(self.p, *self.blobs.get(i)?, &ems_subparts(&self.pf, e))
    }
}

/// CollisionInstanceResource (0xA0B2CC13) records naming a body of this bundle: (body, rotation
/// xyzw, translation). A record is 0x70 B [N Cell_293 Instances chunk]: rotation @+0x00 (again
/// @+0x10), translation @+0x20 (again @+0x30, w 1), body uid @+0x60; found by scanning for a
/// body uid with a unit quaternion 0x60 before it (the scan `convex_bodies` always used).
fn instance_records(uids: &[u32], instances: &[&Chunk]) -> Vec<(usize, [f32; 4], [f32; 3])> {
    let mut out = Vec::new();
    for inst in instances {
        let q = inst.data();
        let mut o = 0x60;
        while o + 4 <= q.len() {
            let v = u32a(q, o).unwrap_or(0);
            if let Some(bi) = uids.iter().position(|&u| u == v && u != 0) {
                let g = |k: usize| f32a(q, k).unwrap_or(0.0);
                let rot = [g(o - 0x60), g(o - 0x5C), g(o - 0x58), g(o - 0x54)];
                let tr = [g(o - 0x40), g(o - 0x3C), g(o - 0x38)];
                let ql = rot.iter().map(|x| x * x).sum::<f32>().sqrt();
                if (ql - 1.0).abs() < 0.01 && tr.iter().all(|x| x.is_finite()) {
                    out.push((bi, rot, tr));
                }
            }
            o += 4;
        }
    }
    out
}

/// World triangles of the bundle's mesh bodies (MOPP -> hkpExtendedMeshShape) placed by
/// CollisionInstanceResource records, and the bodies that were placed. [N] Cell_293: the merged
/// static body 10 has one record at identity (Cell_293_MergeMopp); body 26 (a 0.44 m road-centre
/// pad) has 20+ placements and body 18 (a 3.4 x 3 m panel) 6; without placement their local
/// triangles sat at the world origin. The physics library's 96 MOPP bodies are placed the same
/// way when a cell's records name them.
pub fn instanced_meshes(bundle: &Chunk, instances: &[&Chunk]) -> Result<(Vec<[[f32; 3]; 3]>, Vec<usize>), String> {
    let bd = open_bundle(bundle.data())?;
    let mut local: std::collections::HashMap<usize, Option<Vec<Tri>>> = std::collections::HashMap::new();
    let (mut out, mut used) = (Vec::new(), Vec::new());
    for (bi, rot, tr) in instance_records(&bd.uids, instances) {
        let Some(tris) = local.entry(bi).or_insert_with(|| bd.body_tris(bi)).as_ref() else { continue };
        for &t in tris {
            out.push(t.map(|v| {
                let w = qrot(rot, v);
                [w[0] + tr[0], w[1] + tr[1], w[2] + tr[2]]
            }));
        }
        if !used.contains(&bi) {
            used.push(bi);
        }
    }
    Ok((out, used))
}

fn u32a(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}
fn f32a(b: &[u8], o: usize) -> Option<f32> {
    u32a(b, o).map(f32::from_bits)
}
fn rel(b: &[u8], o: usize) -> Option<usize> {
    let v = i64::from_le_bytes(b.get(o..o + 8)?.try_into().unwrap());
    (v != 0).then(|| (o as i64 + v) as usize)
}

fn qrot(q: [f32; 4], v: [f32; 3]) -> [f32; 3] {
    let (x, y, z, w) = (q[0], q[1], q[2], q[3]);
    let t = [2.0 * (y * v[2] - z * v[1]), 2.0 * (z * v[0] - x * v[2]), 2.0 * (x * v[1] - y * v[0])];
    [
        v[0] + w * t[0] + (y * t[2] - z * t[1]),
        v[1] + w * t[1] + (z * t[0] - x * t[2]),
        v[2] + w * t[2] + (x * t[1] - y * t[0]),
    ]
}

impl CollisionMesh {
    pub fn parse(c: &Chunk) -> Result<Option<CollisionMesh>, String> {
        if c.uid != CHUNK_COLLISION_MESH_BUNDLE {
            return Ok(None);
        }
        let p = c.data();
        let n = u32a(p, 0x58).ok_or("header")? as usize;
        let size = u32a(p, 0x5C).ok_or("header")? as usize;
        let pf_off = (0x88 + n * 2 + n * 8 + 15) & !15;
        let mut out = CollisionMesh { name: c.resource_name().unwrap_or("").to_string(), ..Default::default() };
        // Body pairing [N, 2026-11-22 collision2]: blob i is body i's mesh data and body i's shape
        // is root-list child idx[i] (a MOPP over an hkpExtendedMeshShape for mesh bodies). Checked
        // in a scratch parser: every MOPP mesh body's EMS subpart count equals its blob's in
        // Cell_293/276/279/307, NP_Dojo and the physics library (96/96); triangle totals equal
        // the in-order pairing below (Cell_276 17737, Cell_279 9200, Cell_307 10278). The other
        // blobs belong to convex bodies (count 1, no mesh) or the WorldStaticDestructable list
        // body (count = its 164 children): those are `convex_bodies`, not triangles.
        let bd = open_bundle(p)?;
        if bd.children.is_some() {
            for i in 0..n {
                if bd.body_ems(i).is_none() {
                    continue;
                }
                match bd.body_tris(i) {
                    Some(t) => {
                        let s = out.triangles.len();
                        out.triangles.extend(t);
                        out.subparts += bd.body_ems(i).map(|e| ems_subparts(&bd.pf, e).len()).unwrap_or(0);
                        out.bodies.push((i, s..out.triangles.len()));
                    }
                    None => out.skipped_blobs += 1,
                }
            }
            return Ok(Some(out));
        }
        let pf = &bd.pf;
        // no root list (fallback): the extended mesh shapes' subpart tables (in packfile order)
        let shapes: Vec<Vec<Sub>> = pf.find_objects("hkpExtendedMeshShape").map(|o| ems_subparts(pf, o)).collect();
        // walk the mesh-data blobs; pair each with the extended mesh that has its subpart count
        let mut b = pf_off + size;
        // Each blob pairs with one hkpExtendedMeshShape of the same subpart count. Several shapes
        // often share a count (e.g. many 1-subpart meshes): taking the first match for every blob
        // paired them all with the same shape, the vertex counts disagreed and the whole cell
        // failed ("subpart 0: vertex index out of range" on 7 of 9 city cells). Now each shape is
        // used once, in order, and a candidate is taken only if all its triangles resolve [I
        // pairing rule; N layout as above].
        let mut used = vec![false; shapes.len()];
        for _ in 0..n {
            b = (b + 15) & !15;
            let Some(bsize) = u32a(p, b + 0xDC) else { break };
            let cnt = u32a(p, b + 0x38).unwrap_or(0) as usize;
            if let (Some(_), Some(_), Some(_)) = (rel(p, b + 0x98), rel(p, b + 0xB8), rel(p, b + 0xB0)) {
                let mut done = false;
                for (si, sh) in shapes.iter().enumerate() {
                    if used[si] || sh.len() != cnt || cnt == 0 {
                        continue;
                    }
                    if let Some(tris) = blob_tris(p, b, sh) {
                        used[si] = true;
                        out.triangles.extend(tris);
                        out.subparts += cnt;
                        done = true;
                        break;
                    }
                }
                if !done && cnt > 0 {
                    out.skipped_blobs += 1;
                }
            }
            b += bsize as usize;
        }
        Ok(Some(out))
    }
}

fn sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

/// Closest point on triangle `t` to `p` (Ericson, Real-Time Collision Detection 5.1.5).
fn closest_on_tri(p: [f32; 3], t: &[[f32; 3]; 3]) -> [f32; 3] {
    let (a, b, c) = (t[0], t[1], t[2]);
    let (ab, ac, ap) = (sub(b, a), sub(c, a), sub(p, a));
    let (d1, d2) = (dot(ab, ap), dot(ac, ap));
    if d1 <= 0.0 && d2 <= 0.0 {
        return a;
    }
    let bp = sub(p, b);
    let (d3, d4) = (dot(ab, bp), dot(ac, bp));
    if d3 >= 0.0 && d4 <= d3 {
        return b;
    }
    let vc = d1 * d4 - d3 * d2;
    if vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 {
        let v = d1 / (d1 - d3);
        return [a[0] + ab[0] * v, a[1] + ab[1] * v, a[2] + ab[2] * v];
    }
    let cp = sub(p, c);
    let (d5, d6) = (dot(ab, cp), dot(ac, cp));
    if d6 >= 0.0 && d5 <= d6 {
        return c;
    }
    let vb = d5 * d2 - d1 * d6;
    if vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 {
        let w = d2 / (d2 - d6);
        return [a[0] + ac[0] * w, a[1] + ac[1] * w, a[2] + ac[2] * w];
    }
    let va = d3 * d6 - d5 * d4;
    if va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 {
        let w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return [b[0] + (c[0] - b[0]) * w, b[1] + (c[1] - b[1]) * w, b[2] + (c[2] - b[2]) * w];
    }
    let denom = 1.0 / (va + vb + vc);
    let (v, w) = (vb * denom, vc * denom);
    [a[0] + ab[0] * v + ac[0] * w, a[1] + ab[1] * v + ac[1] * w, a[2] + ab[2] * v + ac[2] * w]
}

impl CollisionMesh {
    /// Ground height under (x, y): the highest upward-facing triangle (normal z > 0.5) whose
    /// surface lies at or below `top` (feet + step height). Vertical ray, Moller-Trumbore in 2D.
    pub fn ground(&self, x: f32, y: f32, top: f32) -> Option<f32> {
        ground_of(self.triangles.iter(), x, y, top)
    }

    /// `ground` over a subset of triangles (indices from a `TriGrid` query).
    pub fn ground_in(&self, idx: &[u32], x: f32, y: f32, top: f32) -> Option<f32> {
        ground_of(idx.iter().filter_map(|&i| self.triangles.get(i as usize)), x, y, top)
    }

    /// `push_out` over a subset of triangles (indices from a `TriGrid` query).
    pub fn push_out_in(&self, idx: &[u32], p: [f32; 3], r: f32, heights: &[f32]) -> [f32; 2] {
        push_out_of(idx.iter().filter_map(|&i| self.triangles.get(i as usize)), p, r, heights)
    }

    /// Horizontal push-out of a vertical capsule (feet at `p`, radius `r`, sampled at the given
    /// heights above the feet) from steep triangles (|normal z| < 0.7). Returns the XY correction.
    pub fn push_out(&self, p: [f32; 3], r: f32, heights: &[f32]) -> [f32; 2] {
        push_out_of(self.triangles.iter(), p, r, heights)
    }

    /// Drop the (local-space) triangles of these bodies: they are placed by instance records
    /// instead (`instanced_meshes`). Bodies without an entry in `bodies` are untouched.
    pub fn remove_bodies(&mut self, bodies: &[usize]) {
        if bodies.is_empty() || self.bodies.is_empty() {
            return;
        }
        let mut keep = Vec::with_capacity(self.triangles.len());
        let mut ranges = Vec::new();
        for (b, r) in std::mem::take(&mut self.bodies) {
            if bodies.contains(&b) {
                continue;
            }
            let s = keep.len();
            keep.extend_from_slice(self.triangles.get(r).unwrap_or(&[]));
            ranges.push((b, s..keep.len()));
        }
        self.triangles = keep;
        self.bodies = ranges;
    }

    /// Bounds of all triangles (min, max), if any.
    pub fn bounds(&self) -> Option<([f32; 3], [f32; 3])> {
        let mut lo = [f32::MAX; 3];
        let mut hi = [f32::MIN; 3];
        for t in &self.triangles {
            for v in t {
                for a in 0..3 {
                    lo[a] = lo[a].min(v[a]);
                    hi[a] = hi[a].max(v[a]);
                }
            }
        }
        (lo[0] <= hi[0]).then_some((lo, hi))
    }
}

fn ground_of<'a>(tris: impl Iterator<Item = &'a [[f32; 3]; 3]>, x: f32, y: f32, top: f32) -> Option<f32> {
    let mut best: Option<f32> = None;
    for t in tris {
        let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
        let len = dot(n, n).sqrt();
        if len < 1e-9 || (n[2] / len).abs() < 0.5 {
            continue;
        }
        // barycentric in XY
        let (a, b, c) = (t[0], t[1], t[2]);
        let d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
        if d.abs() < 1e-12 {
            continue;
        }
        let l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
        let l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
        let l3 = 1.0 - l1 - l2;
        if l1 < -1e-4 || l2 < -1e-4 || l3 < -1e-4 {
            continue;
        }
        let z = l1 * a[2] + l2 * b[2] + l3 * c[2];
        if z <= top && best.is_none_or(|bz| z > bz) {
            best = Some(z);
        }
    }
    best
}

fn push_out_of<'a>(tris: impl Iterator<Item = &'a [[f32; 3]; 3]>, p: [f32; 3], r: f32, heights: &[f32]) -> [f32; 2] {
    let mut corr = [0.0f32; 2];
    for t in tris {
        let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
        let len = dot(n, n).sqrt();
        if len < 1e-9 || (n[2] / len).abs() >= 0.7 {
            continue;
        }
        let (zmin, zmax) = (t[0][2].min(t[1][2]).min(t[2][2]), t[0][2].max(t[1][2]).max(t[2][2]));
        // step-up [2026-11-22 collision2]: a face that ends within the step height above the
        // feet (kerb faces: 0.10-0.18 m in Cell_293 [N]) is stepped onto, not a wall; the
        // ground query then lifts the feet onto its top. The 0.4 m sphere (r 0.3) used to touch
        // every face taller than 0.1 m, so 0.18 m kerbs pushed the player back (user report).
        let step_top = p[2] + STEP_HEIGHT;
        if zmax <= step_top {
            continue;
        }
        for &h in heights {
            let q = [p[0] + corr[0], p[1] + corr[1], p[2] + h];
            if q[2] < zmin - r || q[2] > zmax + r {
                continue;
            }
            // only the part of the face above the step blocks: the contact is taken from the
            // sample lifted to the step top (a 0.6 m wall still stops the 0.4 m sphere)
            let c = closest_on_tri([q[0], q[1], q[2].max(step_top)], t);
            if c[2] < step_top - 1e-3 {
                continue;
            }
            let (dx, dy) = (q[0] - c[0], q[1] - c[1]);
            let d = (dx * dx + dy * dy).sqrt();
            if d < r && (q[2] - c[2]).abs() < r {
                // push away from the surface; on the plane itself use the face normal
                let (ux, uy) = if d > 1e-5 {
                    (dx / d, dy / d)
                } else {
                    let h2 = (n[0] * n[0] + n[1] * n[1]).sqrt().max(1e-6);
                    (n[0] / h2, n[1] / h2)
                };
                corr[0] += ux * (r - d);
                corr[1] += uy * (r - d);
            }
        }
    }
    corr
}

/// Uniform 2D bucket grid over a mesh's triangles (XY), for local queries in large cells.
#[derive(Debug, Clone, Default)]
pub struct TriGrid {
    pub origin: [f32; 2],
    pub cell: f32,
    pub w: usize,
    pub h: usize,
    pub buckets: Vec<Vec<u32>>,
}

impl TriGrid {
    /// `cell` = bucket size in metres. Triangles are entered in every bucket their XY bounds
    /// touch; the grid is capped at 256 x 256 buckets (bucket size grows for huge meshes).
    pub fn new(m: &CollisionMesh, cell: f32) -> TriGrid {
        let Some((lo, hi)) = m.bounds() else { return TriGrid::default() };
        let mut cell = cell.max(0.5);
        while ((hi[0] - lo[0]) / cell).ceil() > 256.0 || ((hi[1] - lo[1]) / cell).ceil() > 256.0 {
            cell *= 2.0;
        }
        let w = (((hi[0] - lo[0]) / cell).ceil() as usize).max(1);
        let h = (((hi[1] - lo[1]) / cell).ceil() as usize).max(1);
        let mut g = TriGrid { origin: [lo[0], lo[1]], cell, w, h, buckets: vec![Vec::new(); w * h] };
        for (i, t) in m.triangles.iter().enumerate() {
            let (x0, x1) = (t[0][0].min(t[1][0]).min(t[2][0]), t[0][0].max(t[1][0]).max(t[2][0]));
            let (y0, y1) = (t[0][1].min(t[1][1]).min(t[2][1]), t[0][1].max(t[1][1]).max(t[2][1]));
            let (cx0, cy0) = g.cell_of(x0, y0);
            let (cx1, cy1) = g.cell_of(x1, y1);
            for cy in cy0..=cy1 {
                for cx in cx0..=cx1 {
                    g.buckets[cy * w + cx].push(i as u32);
                }
            }
        }
        g
    }

    fn cell_of(&self, x: f32, y: f32) -> (usize, usize) {
        let cx = ((x - self.origin[0]) / self.cell).floor().clamp(0.0, (self.w - 1) as f32) as usize;
        let cy = ((y - self.origin[1]) / self.cell).floor().clamp(0.0, (self.h - 1) as f32) as usize;
        (cx, cy)
    }

    /// Triangle indices whose buckets overlap the square (x +- r, y +- r), sorted, unique.
    /// Empty when the square lies entirely outside the grid.
    pub fn near(&self, x: f32, y: f32, r: f32) -> Vec<u32> {
        if self.buckets.is_empty() {
            return Vec::new();
        }
        let (gx1, gy1) = (self.origin[0] + self.w as f32 * self.cell, self.origin[1] + self.h as f32 * self.cell);
        if x + r < self.origin[0] || y + r < self.origin[1] || x - r > gx1 || y - r > gy1 {
            return Vec::new();
        }
        let (cx0, cy0) = self.cell_of(x - r, y - r);
        let (cx1, cy1) = self.cell_of(x + r, y + r);
        let mut out = Vec::new();
        for cy in cy0..=cy1 {
            for cx in cx0..=cx1 {
                out.extend_from_slice(&self.buckets[cy * self.w + cx]);
            }
        }
        out.sort_unstable();
        out.dedup();
        out
    }
}

/// Segment (a -> b) against triangles: smallest hit parameter t in [0, 1] (Moller-Trumbore).
pub fn segment_hit<'a>(tris: impl Iterator<Item = &'a [[f32; 3]; 3]>, a: [f32; 3], b: [f32; 3]) -> Option<f32> {
    let d = sub(b, a);
    let mut best: Option<f32> = None;
    for t in tris {
        let (e1, e2) = (sub(t[1], t[0]), sub(t[2], t[0]));
        let pv = cross(d, e2);
        let det = dot(e1, pv);
        if det.abs() < 1e-9 {
            continue;
        }
        let inv = 1.0 / det;
        let tv = sub(a, t[0]);
        let u = dot(tv, pv) * inv;
        if !(0.0..=1.0).contains(&u) {
            continue;
        }
        let qv = cross(tv, e1);
        let v = dot(d, qv) * inv;
        if v < 0.0 || u + v > 1.0 {
            continue;
        }
        let s = dot(e2, qv) * inv;
        if (0.0..=1.0).contains(&s) && best.is_none_or(|b| s < b) {
            best = Some(s);
        }
    }
    best
}

/// A convex prop body in world space: hull vertices + outward planes (n, d) with n.p + d <= 0
/// inside, plus the Havok convex radius.
#[derive(Debug, Clone)]
pub struct ConvexHull {
    pub verts: Vec<[f32; 3]>,
    pub planes: Vec<[f32; 4]>,
    pub radius: f32,
    pub body: usize,
}

fn qmul(a: [f32; 4], b: [f32; 4]) -> [f32; 4] {
    [
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
    ]
}

/// Transform: scale, then rotation q, then translation t.
#[derive(Clone, Copy)]
struct Xf {
    t: [f32; 3],
    q: [f32; 4],
    s: [f32; 3],
}

impl Xf {
    fn apply(&self, v: [f32; 3]) -> [f32; 3] {
        let r = qrot(self.q, [v[0] * self.s[0], v[1] * self.s[1], v[2] * self.s[2]]);
        [r[0] + self.t[0], r[1] + self.t[1], r[2] + self.t[2]]
    }
    /// self * child
    fn then(&self, c: &Xf) -> Xf {
        Xf { t: self.apply(c.t), q: qmul(self.q, c.q), s: [self.s[0] * c.s[0], self.s[1] * c.s[1], self.s[2] * c.s[2]] }
    }
}

/// Outward plane (n, d) with normal `n` through the hull's extreme vertex along `n`.
fn plane_through(n: [f32; 3], verts: &[[f32; 3]]) -> [f32; 4] {
    let m = verts.iter().map(|v| dot(n, *v)).fold(f32::MIN, f32::max);
    [n[0], n[1], n[2], -m]
}

fn hulls_of(pf: &Packfile, shape: Ptr, xf: Xf, body: usize, out: &mut Vec<ConvexHull>, depth: u32) {
    if depth > 8 {
        return;
    }
    let class = pf.objects.iter().find(|o| o.0 == shape.section && o.1 == shape.offset).map(|o| o.2.as_str()).unwrap_or("");
    let raw = pf.at(shape);
    let f = |o: usize| f32a(raw, o).unwrap_or(0.0);
    match class {
        // [N 2026-11-22 collision2] a MOPP's child shape pointer is @+0x58. Each cell's
        // WorldStaticDestructable body is a MOPP over a list of 164 (Cell_293) convex transform
        // shapes placed by one instance record: the parking meters (LOS_ParkingMeter001_A at
        // 909.64,-448.19 = child 16, a 4 cm post + 0.05 radius, 1.3 m tall), the median barriers
        // (LOS_BarrierMetal001_A at 895.33,-429.83 = child 87, 2.0 x 0.12 x 0.9 m), bins, signs.
        // The match had no MOPP arm, so all of them were walk-through. The blob of that body
        // holds 96 B per-child records (model uid, mass 50, ..., child body uid) [N, unused].
        "hkpMoppBvTreeShape" => {
            if let Some(c) = pf.deref(Ptr { section: shape.section, offset: shape.offset + 0x58 }) {
                hulls_of(pf, c, xf, body, out, depth + 1);
            }
        }
        // hkpBoxShape: convex radius @+0x20, half extents @+0x30 [N library box 0.2/0.075/0.45]
        "hkpBoxShape" => {
            let radius = f(0x20);
            let h = [f(0x30), f(0x34), f(0x38)];
            let mut verts = Vec::with_capacity(8);
            for k in 0..8 {
                let s = |b: usize| if k & (1 << b) != 0 { 1.0 } else { -1.0 };
                verts.push(xf.apply([h[0] * s(0), h[1] * s(1), h[2] * s(2)]));
            }
            let axes = [[1.0, 0.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, -1.0, 0.0], [0.0, 0.0, 1.0], [0.0, 0.0, -1.0]];
            let planes = axes.iter().map(|a| plane_through(qrot(xf.q, *a), &verts)).collect();
            out.push(ConvexHull { verts, planes, radius, body });
        }
        // hkpCylinderShape: convex radius @+0x20, cylinder radius @+0x28, vertexA @+0x30,
        // vertexB @+0x40 (w = cylinder + convex radius) [N Cell_293 body 24: r 0.252 + 0.05, A z
        // 0.05, B z 0.926 = the 44 bollards / round bins instanced along the dojo street, e.g. the
        // row at y -450.8]. Approximated by a 12-sided prism whose faces lie on the cylinder.
        "hkpCylinderShape" => {
            let radius = f(0x20);
            let rc = f(0x28).max(0.0);
            let a = xf.apply([f(0x30), f(0x34), f(0x38)]);
            let b = xf.apply([f(0x40), f(0x44), f(0x48)]);
            let ax = sub(b, a);
            let len = dot(ax, ax).sqrt();
            if len < 1e-5 || !rc.is_finite() {
                return;
            }
            let u = [ax[0] / len, ax[1] / len, ax[2] / len];
            // any unit vector perpendicular to the axis, and the third axis
            let t0 = if u[2].abs() < 0.9 { [0.0, 0.0, 1.0] } else { [1.0, 0.0, 0.0] };
            let e1 = {
                let c = cross(u, t0);
                let l = dot(c, c).sqrt().max(1e-9);
                [c[0] / l, c[1] / l, c[2] / l]
            };
            let e2 = cross(u, e1);
            const SIDES: usize = 12;
            let rv = rc / (std::f32::consts::PI / SIDES as f32).cos();
            let mut verts = Vec::with_capacity(SIDES * 2);
            let mut normals = Vec::with_capacity(SIDES + 2);
            for k in 0..SIDES {
                let th = (k as f32 + 0.5) * std::f32::consts::TAU / SIDES as f32;
                let (s, c) = th.sin_cos();
                let d = [e1[0] * c + e2[0] * s, e1[1] * c + e2[1] * s, e1[2] * c + e2[2] * s];
                for e in [a, b] {
                    verts.push([e[0] + d[0] * rv, e[1] + d[1] * rv, e[2] + d[2] * rv]);
                }
                let tn = (k as f32) * std::f32::consts::TAU / SIDES as f32;
                let (s, c) = tn.sin_cos();
                normals.push([e1[0] * c + e2[0] * s, e1[1] * c + e2[1] * s, e1[2] * c + e2[2] * s]);
            }
            normals.push(u);
            normals.push([-u[0], -u[1], -u[2]]);
            let planes = normals.iter().map(|n| plane_through(*n, &verts)).collect();
            out.push(ConvexHull { verts, planes, radius, body });
        }
        "hkpListShape" => {
            let (Some(a), n) = pf.array(Ptr { section: shape.section, offset: shape.offset + 0x30 }) else { return };
            for k in 0..n {
                if let Some(c) = pf.deref(Ptr { section: a.section, offset: a.offset + k * 0x20 }) {
                    hulls_of(pf, c, xf, body, out, depth + 1);
                }
            }
        }
        "hkpConvexTransformShape" => {
            let Some(c) = pf.deref(Ptr { section: shape.section, offset: shape.offset + 0x30 }) else { return };
            let local = Xf { t: [f(0x40), f(0x44), f(0x48)], q: [f(0x50), f(0x54), f(0x58), f(0x5C)], s: [f(0x60), f(0x64), f(0x68)] };
            hulls_of(pf, c, xf.then(&local), body, out, depth + 1);
        }
        "hkpConvexVerticesShape" => {
            let radius = f(0x20);
            let nv = u32a(raw, 0x60).unwrap_or(0) as usize;
            let (Some(va), nb) = pf.array(Ptr { section: shape.section, offset: shape.offset + 0x50 }) else { return };
            let vb = pf.at(va);
            let mut verts = Vec::new();
            for blk in 0..nb {
                for j in 0..4 {
                    if verts.len() >= nv {
                        break;
                    }
                    let g = |c: usize| f32a(vb, blk * 48 + c * 16 + j * 4).unwrap_or(0.0);
                    verts.push(xf.apply([g(0), g(1), g(2)]));
                }
            }
            let (Some(pa), np) = pf.array(Ptr { section: shape.section, offset: shape.offset + 0x68 }) else { return };
            let pb = pf.at(pa);
            let mut planes = Vec::new();
            for k in 0..np {
                let nl = [f32a(pb, k * 16).unwrap_or(0.0), f32a(pb, k * 16 + 4).unwrap_or(0.0), f32a(pb, k * 16 + 8).unwrap_or(0.0)];
                let n = qrot(xf.q, nl);
                // d from the transformed hull (handles scale): plane through the extreme vertex
                let m = verts.iter().map(|v| dot(n, *v)).fold(f32::MIN, f32::max);
                planes.push([n[0], n[1], n[2], -m]);
            }
            out.push(ConvexHull { verts, planes, radius, body });
        }
        _ => {}
    }
}

/// Convex prop bodies of a collision mesh bundle placed by CollisionInstanceResource chunks
/// (0xA0B2CC13): an instance record carries rotation at uid-0x60, translation at uid-0x40 and
/// the body uid (= blob uid at +0x18) [N offsets, dojo instances]. Body i's shape = child
/// idx[i] of the packfile's root hkpListShape [I: 14 children = 14 bodies].
pub fn convex_bodies(bundle: &Chunk, instances: &[&Chunk]) -> Result<Vec<ConvexHull>, String> {
    let bd = open_bundle(bundle.data())?;
    if bd.children.is_none() {
        return Err("no root list shape".into());
    }
    let mut out = Vec::new();
    for (bi, rot, tr) in instance_records(&bd.uids, instances) {
        if let Some(shape) = bd.body_shape(bi) {
            hulls_of(&bd.pf, shape, Xf { t: tr, q: rot, s: [1.0; 3] }, bi, &mut out, 0);
        }
    }
    Ok(out)
}

impl ConvexHull {
    /// Signed distance from `p` to the hull (max plane distance, convex radius included) and
    /// the normal of that plane.
    pub fn distance(&self, p: [f32; 3]) -> (f32, [f32; 3]) {
        let mut best = (f32::MIN, [0.0; 3]);
        for pl in &self.planes {
            let d = pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] + pl[3] - self.radius;
            if d > best.0 {
                best = (d, [pl[0], pl[1], pl[2]]);
            }
        }
        best
    }
}
