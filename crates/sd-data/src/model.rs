//! Illusion::Model (0x6DF963B3), Illusion::Buffer (0x7A971479) and the Mesh records inside a
//! model. Offsets relative to the chunk payload. Source: SDmodding FileDocumentation
//! Model.md / Buffer.md / Mesh.md, checked on bytes (GameHD2 8779C72D,
//! `LOL_HOSPWINDOWDESTROYED_A`: 1 mesh, 175 tris, 525 u16 indices, UVN decl, 415 verts,
//! strides 12 + 8). qOffset64 fields are self-relative. qResourceHandle is 0x20 bytes with the
//! target name uid at +0x18.

use crate::chunk::Chunk;

pub const CHUNK_MODEL: u32 = 0x6DF9_63B3;
pub const CHUNK_BUFFER: u32 = 0x7A97_1479;

fn u32a(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn i64a(b: &[u8], o: usize) -> i64 {
    i64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}
fn f32a(b: &[u8], o: usize) -> f32 {
    f32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
/// Follow a self-relative qOffset64 stored at `o`.
fn rel(b: &[u8], o: usize) -> Option<usize> {
    let r = i64a(b, o);
    if r == 0 {
        return None;
    }
    usize::try_from(o as i64 + r).ok().filter(|&x| x < b.len())
}
fn handle_uid(b: &[u8], o: usize) -> u32 {
    u32a(b, o + 0x18)
}

#[derive(Debug, Clone)]
pub struct Buffer<'a> {
    pub name: String,
    pub name_uid: u32,
    /// [I] 1 = index buffer, 0 = vertex buffer (seen on index/vertex named buffers).
    pub kind: u8,
    pub elem_size: u32,
    pub count: u32,
    pub data: &'a [u8],
}

impl<'a> Buffer<'a> {
    pub fn parse(c: &Chunk<'a>) -> Option<Buffer<'a>> {
        if c.uid != CHUNK_BUFFER {
            return None;
        }
        let p = c.data();
        if p.len() < 0x80 {
            return None;
        }
        let size = u32a(p, 0x5C) as usize;
        let start = rel(p, 0x60)?;
        Some(Buffer {
            name: c.resource_name().unwrap_or("").to_string(),
            name_uid: c.resource_uid().unwrap_or(0),
            kind: p[0x58],
            elem_size: u32a(p, 0x68),
            count: u32a(p, 0x6C),
            data: p.get(start..start + size)?,
        })
    }
}

#[derive(Debug, Clone)]
pub struct Mesh {
    pub material_uid: u32,
    pub vdecl_uid: u32,
    pub index_buffer_uid: u32,
    pub vertex_buffer_uids: [u32; 4],
    pub prim_type: i32,
    pub index_start: i32,
    pub num_prims: u32,
}

#[derive(Debug, Clone)]
pub struct Model {
    pub name: String,
    pub name_uid: u32,
    pub aabb_min: [f32; 3],
    pub aabb_max: [f32; 3],
    pub num_prims: u32,
    pub material_table_uid: u32,
    pub bone_palette_uid: u32,
    pub meshes: Vec<Mesh>,
}

impl Model {
    pub fn parse(c: &Chunk) -> Option<Model> {
        if c.uid != CHUNK_MODEL {
            return None;
        }
        let p = c.data();
        if p.len() < 0x128 {
            return None;
        }
        let n = u32a(p, 0xC0) as usize;
        let mut meshes = Vec::with_capacity(n);
        if n > 0 {
            let table = rel(p, 0xB8)?;
            for i in 0..n {
                let slot = table + i * 8;
                let m = rel(p, slot)?;
                if m + 0xEC > p.len() {
                    return None;
                }
                meshes.push(Mesh {
                    material_uid: handle_uid(p, m),
                    vdecl_uid: handle_uid(p, m + 0x20),
                    index_buffer_uid: handle_uid(p, m + 0x40),
                    vertex_buffer_uids: [
                        handle_uid(p, m + 0x60),
                        handle_uid(p, m + 0x80),
                        handle_uid(p, m + 0xA0),
                        handle_uid(p, m + 0xC0),
                    ],
                    prim_type: u32a(p, m + 0xE0) as i32,
                    index_start: u32a(p, m + 0xE4) as i32,
                    num_prims: u32a(p, m + 0xE8),
                });
            }
        }
        Some(Model {
            name: c.resource_name().unwrap_or("").to_string(),
            name_uid: c.resource_uid().unwrap_or(0),
            aabb_min: [f32a(p, 0x58), f32a(p, 0x5C), f32a(p, 0x60)],
            num_prims: u32a(p, 0x64),
            aabb_max: [f32a(p, 0x68), f32a(p, 0x6C), f32a(p, 0x70)],
            material_table_uid: handle_uid(p, 0x78),
            bone_palette_uid: handle_uid(p, 0x98),
            meshes,
        })
    }
}

/// Decoded geometry of one mesh, in game space (Z-up [I]).
#[derive(Debug, Default, Clone)]
pub struct MeshData {
    pub positions: Vec<[f32; 3]>,
    pub normals: Option<Vec<[f32; 3]>>,
    pub uv0: Option<Vec<[f32; 2]>>,
    pub indices: Vec<u32>,
    /// Tangent xyz (unit) + handedness w = +-1, as stored [N: VS decodes `t * 2 - 1`,
    /// binormal = w * cross(N, T)]. Convention measured on NP_Dojo + Jackie_HD (29,586 tris):
    /// T ~ +dP/du (mean cos 0.94), w*cross(N,T) ~ -dP/dv (mean cos -0.91).
    pub tangents: Option<Vec<[f32; 4]>>,
    /// Vertex colour 0 (RGBA 0..1). In scenery it is a MASK for the texDamage layers (DM
    /// permutation), not a tint [N from HK_SCENERY_DR_DM]; do not multiply into albedo.
    pub colors: Option<Vec<[f32; 4]>>,
    /// Second UV set (UV2* decls); no deferred scenery shader reads TEXCOORD1 [N, VS input
    /// signatures], used by road/terrain/vehicle/foliage permutations.
    pub uv1: Option<Vec<[f32; 2]>>,
}

/// Decode one element of a vertex into up to 4 floats.
/// [I] BYTE4N = signed /127; UBYTE4N = unsigned /255 (callers remap to -1..1 for normals).
fn read_el(b: &[u8], ty: crate::vertexdecl::Ty) -> Option<[f32; 4]> {
    use crate::vertexdecl::Ty::*;
    Some(match ty {
        Float3 => [f32a(b, 0), f32a(b, 4), f32a(b, 8), 1.0],
        Float4 => [f32a(b, 0), f32a(b, 4), f32a(b, 8), f32a(b, 12)],
        Half2 => [half_to_f32(u16::from_le_bytes([b[0], b[1]])), half_to_f32(u16::from_le_bytes([b[2], b[3]])), 0.0, 1.0],
        Half4 => {
            let h = |k: usize| half_to_f32(u16::from_le_bytes([b[k], b[k + 1]]));
            [h(0), h(2), h(4), h(6)]
        }
        // [N] "BYTE4N" (TheoryEngine's name) is stored biased-unsigned on PC: b/127.5 - 1.
        // Measured by `sddump normals` (evidence/normal_encoding.txt): mean cos to geometric
        // normals 0.94-0.99 biased vs negative signed, 6.3M vertices, 12 decls.
        Byte4n => {
            let s = |k: usize| b[k] as f32 / 127.5 - 1.0;
            [s(0), s(1), s(2), s(3)]
        }
        Ubyte4n | Color4 | Ubyte4 => [b[0] as f32 / 255.0, b[1] as f32 / 255.0, b[2] as f32 / 255.0, b[3] as f32 / 255.0],
        _ => return None,
    })
}

/// Extract positions/normals/uv0/indices for `mesh`, looking buffers up with `find`.
pub fn extract<'a>(mesh: &Mesh, find: impl Fn(u32) -> Option<&'a Buffer<'a>>) -> Result<MeshData, String> {
    use crate::vertexdecl::{self, Ty, Usage};
    let decl = vertexdecl::by_uid(mesh.vdecl_uid).ok_or("unknown vertex decl")?;
    let ib = find(mesh.index_buffer_uid).ok_or("index buffer missing")?;
    let attr = |usage: Usage| -> Option<(Ty, &'a [u8], usize, usize, u32)> {
        let (i, e) = decl.find(usage)?;
        let vb = find(mesh.vertex_buffer_uids[e.stream as usize])?;
        Some((e.ty, vb.data, vb.elem_size as usize, decl.offset_of(i) as usize, vb.count))
    };
    let (pty, pdata, pstride, poff, n) = attr(Usage::Position).ok_or("no position stream")?;
    let get = |data: &[u8], stride: usize, off: usize, ty: Ty, i: usize| -> Option<[f32; 4]> {
        let o = i * stride + off;
        read_el(data.get(o..o + ty.size() as usize)?, ty)
    };
    let mut md = MeshData::default();
    for i in 0..n as usize {
        let p = get(pdata, pstride, poff, pty, i).ok_or("position read")?;
        md.positions.push([p[0], p[1], p[2]]);
    }
    if let Some((ty, d, s, o, _)) = attr(Usage::Normal) {
        let unsigned = matches!(ty, Ty::Ubyte4n); // Byte4n is already expanded by read_el
        md.normals = (0..n as usize)
            .map(|i| {
                get(d, s, o, ty, i).map(|v| {
                    let v = if unsigned { [v[0] * 2.0 - 1.0, v[1] * 2.0 - 1.0, v[2] * 2.0 - 1.0] } else { [v[0], v[1], v[2]] };
                    let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt().max(1e-6);
                    [v[0] / l, v[1] / l, v[2] / l]
                })
            })
            .collect();
    }
    if let Some((ty, d, s, o, _)) = attr(Usage::Texcoord0) {
        md.uv0 = (0..n as usize).map(|i| get(d, s, o, ty, i).map(|v| [v[0], v[1]])).collect();
    }
    if let Some((ty, d, s, o, _)) = attr(Usage::Texcoord1) {
        md.uv1 = (0..n as usize).map(|i| get(d, s, o, ty, i).map(|v| [v[0], v[1]])).collect();
    }
    if let Some((ty, d, s, o, _)) = attr(Usage::Tangent) {
        md.tangents = (0..n as usize)
            .map(|i| {
                get(d, s, o, ty, i).map(|v| {
                    // Byte4n is already expanded; Ubyte4n (Decal decl) is 0..1; Float3 has no w
                    let v = if matches!(ty, Ty::Ubyte4n) { [v[0] * 2.0 - 1.0, v[1] * 2.0 - 1.0, v[2] * 2.0 - 1.0, v[3] * 2.0 - 1.0] } else { v };
                    let w = if matches!(ty, Ty::Float3) || v[3] >= 0.0 { 1.0 } else { -1.0 };
                    let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt().max(1e-6);
                    [v[0] / l, v[1] / l, v[2] / l, w]
                })
            })
            .collect();
    }
    if let Some((ty, d, s, o, _)) = attr(Usage::Color0) {
        md.colors = (0..n as usize).map(|i| get(d, s, o, ty, i)).collect();
    }
    let isz = ib.elem_size as usize;
    let first = mesh.index_start as usize;
    for k in first..first + mesh.num_prims as usize * 3 {
        let o = k * isz;
        let b = ib.data.get(o..o + isz).ok_or("index read")?;
        md.indices.push(if isz == 2 { u16::from_le_bytes([b[0], b[1]]) as u32 } else { u32::from_le_bytes(b.try_into().unwrap()) });
    }
    Ok(md)
}

/// Per-vertex tangents for meshes whose decl has none (UVN, UV2N, ...), in the GAME's
/// convention (T = dP/du, w chosen so w * cross(N, T) = -dP/dv, see [`MeshData::tangents`])
/// so one normal-map rule serves stored and generated tangents. Area-weighted accumulation of
/// per-triangle UV derivatives, Gram-Schmidt against the normal [I: the game ships no
/// generator; only used where the data has no tangents but a material binds texBump].
pub fn generate_tangents(md: &MeshData) -> Option<Vec<[f32; 4]>> {
    let (Some(nrm), Some(uv)) = (md.normals.as_ref(), md.uv0.as_ref()) else { return None };
    let n = md.positions.len();
    let mut t = vec![[0f32; 3]; n];
    let mut b = vec![[0f32; 3]; n];
    let sub = |a: [f32; 3], c: [f32; 3]| [a[0] - c[0], a[1] - c[1], a[2] - c[2]];
    for tri in md.indices.chunks_exact(3) {
        let (i0, i1, i2) = (tri[0] as usize, tri[1] as usize, tri[2] as usize);
        if i0 >= n || i1 >= n || i2 >= n {
            continue;
        }
        let (p0, p1, p2) = (md.positions[i0], md.positions[i1], md.positions[i2]);
        let (u0, u1, u2) = (uv[i0], uv[i1], uv[i2]);
        let (e1, e2) = (sub(p1, p0), sub(p2, p0));
        let (d1, d2) = ([u1[0] - u0[0], u1[1] - u0[1]], [u2[0] - u0[0], u2[1] - u0[1]]);
        let r = d1[0] * d2[1] - d2[0] * d1[1];
        if r.abs() < 1e-12 {
            continue;
        }
        let f = 1.0 / r;
        let sdir = [(e1[0] * d2[1] - e2[0] * d1[1]) * f, (e1[1] * d2[1] - e2[1] * d1[1]) * f, (e1[2] * d2[1] - e2[2] * d1[1]) * f];
        let tdir = [(e2[0] * d1[0] - e1[0] * d2[0]) * f, (e2[1] * d1[0] - e1[1] * d2[0]) * f, (e2[2] * d1[0] - e1[2] * d2[0]) * f];
        for &i in &[i0, i1, i2] {
            for k in 0..3 {
                t[i][k] += sdir[k];
                b[i][k] += tdir[k];
            }
        }
    }
    let dot = |a: [f32; 3], c: [f32; 3]| a[0] * c[0] + a[1] * c[1] + a[2] * c[2];
    let cross = |a: [f32; 3], c: [f32; 3]| [a[1] * c[2] - a[2] * c[1], a[2] * c[0] - a[0] * c[2], a[0] * c[1] - a[1] * c[0]];
    Some(
        (0..n)
            .map(|i| {
                let nv = nrm[i];
                let d = dot(nv, t[i]);
                let mut tv = [t[i][0] - nv[0] * d, t[i][1] - nv[1] * d, t[i][2] - nv[2] * d];
                let mut l = dot(tv, tv).sqrt();
                if l < 1e-8 {
                    // degenerate UVs: any vector perpendicular to the normal
                    tv = if nv[0].abs() < 0.9 { cross(nv, [1.0, 0.0, 0.0]) } else { cross(nv, [0.0, 1.0, 0.0]) };
                    l = dot(tv, tv).sqrt().max(1e-8);
                }
                let tv = [tv[0] / l, tv[1] / l, tv[2] / l];
                let w = if dot(cross(nv, tv), b[i]) > 0.0 { -1.0 } else { 1.0 };
                [tv[0], tv[1], tv[2], w]
            })
            .collect(),
    )
}

/// Mean cosine between stored normals and area-weighted geometric vertex normals, for the
/// stored bytes read as signed (`b as i8 / 127`) and as biased unsigned (`b / 255 * 2 - 1`).
/// Returns (signed, unsigned, vertices compared). Used to settle the BYTE4N encoding.
pub fn normal_agreement<'a>(mesh: &Mesh, find: impl Fn(u32) -> Option<&'a Buffer<'a>>) -> Option<(f64, f64, usize)> {
    use crate::vertexdecl::{self, Usage};
    let decl = vertexdecl::by_uid(mesh.vdecl_uid)?;
    let md = extract(mesh, &find).ok()?;
    let (ni, ne) = decl.find(Usage::Normal)?;
    let vb = find(mesh.vertex_buffer_uids[ne.stream as usize])?;
    let off = decl.offset_of(ni) as usize;
    let stride = vb.elem_size as usize;
    let mut geo = vec![[0f64; 3]; md.positions.len()];
    for t in md.indices.chunks_exact(3) {
        let p = |i: u32| md.positions[i as usize].map(|v| v as f64);
        let (a, b, c) = (p(t[0]), p(t[1]), p(t[2]));
        let u = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
        let v = [c[0] - a[0], c[1] - a[1], c[2] - a[2]];
        let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
        for &i in t {
            for k in 0..3 {
                geo[i as usize][k] += n[k];
            }
        }
    }
    let norm = |v: [f64; 3]| {
        let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
        (l > 1e-12).then(|| [v[0] / l, v[1] / l, v[2] / l])
    };
    let (mut ss, mut su, mut n) = (0f64, 0f64, 0usize);
    for (i, g) in geo.iter().enumerate() {
        let Some(g) = norm(*g) else { continue };
        let b = vb.data.get(i * stride + off..i * stride + off + 3)?;
        let s = norm([b[0] as i8 as f64, b[1] as i8 as f64, b[2] as i8 as f64]);
        let u = norm([b[0] as f64 / 127.5 - 1.0, b[1] as f64 / 127.5 - 1.0, b[2] as f64 / 127.5 - 1.0]);
        if let (Some(s), Some(u)) = (s, u) {
            ss += s[0] * g[0] + s[1] * g[1] + s[2] * g[2];
            su += u[0] * g[0] + u[1] * g[1] + u[2] * g[2];
            n += 1;
        }
    }
    (n > 0).then(|| (ss / n as f64, su / n as f64, n))
}

/// Per-vertex blend indices (UBYTE4) and weights (UBYTE4N, /255) of a skinned mesh.
pub fn skin<'a>(mesh: &Mesh, find: impl Fn(u32) -> Option<&'a Buffer<'a>>) -> Option<(Vec<[u8; 4]>, Vec<[f32; 4]>)> {
    use crate::vertexdecl::{self, Usage};
    let decl = vertexdecl::by_uid(mesh.vdecl_uid)?;
    let (ii, ie) = decl.find(Usage::Blendindex)?;
    let (wi, we) = decl.find(Usage::Blendweight)?;
    let ib = find(mesh.vertex_buffer_uids[ie.stream as usize])?;
    let wb = find(mesh.vertex_buffer_uids[we.stream as usize])?;
    let (io, wo) = (decl.offset_of(ii) as usize, decl.offset_of(wi) as usize);
    let n = ib.count as usize;
    let mut idx = Vec::with_capacity(n);
    let mut w = Vec::with_capacity(n);
    for v in 0..n {
        let a = ib.data.get(v * ib.elem_size as usize + io..)?.get(..4)?;
        let b = wb.data.get(v * wb.elem_size as usize + wo..)?.get(..4)?;
        idx.push([a[0], a[1], a[2], a[3]]);
        w.push([b[0] as f32 / 255.0, b[1] as f32 / 255.0, b[2] as f32 / 255.0, b[3] as f32 / 255.0]);
    }
    Some((idx, w))
}

/// Read a FLOAT3 position at vertex `i` of a stream.
pub fn read_f32x3(data: &[u8], stride: usize, offset: usize, i: usize) -> Option<[f32; 3]> {
    let o = i * stride + offset;
    let b = data.get(o..o + 12)?;
    Some([f32a(b, 0), f32a(b, 4), f32a(b, 8)])
}

pub fn half_to_f32(h: u16) -> f32 {
    let s = ((h >> 15) & 1) as u32;
    let e = ((h >> 10) & 0x1F) as u32;
    let m = (h & 0x3FF) as u32;
    let bits = match e {
        0 if m == 0 => s << 31,
        0 => {
            // subnormal
            let mut e2 = 127 - 15 + 1;
            let mut m2 = m;
            while m2 & 0x400 == 0 {
                m2 <<= 1;
                e2 -= 1;
            }
            (s << 31) | ((e2 as u32) << 23) | ((m2 & 0x3FF) << 13)
        }
        31 => (s << 31) | (0xFF << 23) | (m << 13),
        _ => (s << 31) | ((e + 127 - 15) << 23) | (m << 13),
    };
    f32::from_bits(bits)
}
