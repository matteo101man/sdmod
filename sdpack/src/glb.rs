//! Minimal, bounds-checked reader for binary glTF 2.0 (`.glb`) files: node tree with TRS,
//! triangle primitives (POSITION / NORMAL / TEXCOORD_0 / indices), materials (base colour /
//! normal texture, alpha mode) and image URIs. Input is treated as untrusted data: every
//! offset, count and stride is checked against the buffer; nothing is executed or fetched
//! (image URIs must be relative files next to the .glb, no `..`, no schemes).

use serde_json::Value;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone)]
pub struct Node {
    pub name: String,
    pub parent: Option<usize>,
    pub children: Vec<usize>,
    pub mesh: Option<usize>,
    /// local transform, column-major 4x4
    pub local: [[f32; 4]; 4],
}

#[derive(Debug, Clone)]
pub struct Primitive {
    pub positions: Vec<[f32; 3]>,
    pub normals: Option<Vec<[f32; 3]>>,
    pub uv0: Option<Vec<[f32; 2]>>,
    pub indices: Vec<u32>,
    pub material: Option<usize>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AlphaMode {
    Opaque,
    Mask,
    Blend,
}

#[derive(Debug, Clone)]
pub struct Material {
    pub name: String,
    pub base_color_image: Option<usize>,
    pub normal_image: Option<usize>,
    pub alpha: AlphaMode,
    pub double_sided: bool,
}

#[derive(Debug)]
pub struct Glb {
    pub nodes: Vec<Node>,
    /// mesh -> primitives
    pub meshes: Vec<Vec<Primitive>>,
    pub materials: Vec<Material>,
    /// image index -> (name, resolved file path)
    pub images: Vec<(String, PathBuf)>,
}

fn err<T>(m: impl Into<String>) -> Result<T, String> {
    Err(m.into())
}

fn u32le(b: &[u8], o: usize) -> Result<u32, String> {
    b.get(o..o + 4).map(|s| u32::from_le_bytes(s.try_into().unwrap())).ok_or_else(|| format!("read past end at {o:#x}"))
}

fn f(v: &Value) -> f32 {
    v.as_f64().unwrap_or(0.0) as f32
}

fn trs(n: &Value) -> [[f32; 4]; 4] {
    if let Some(m) = n.get("matrix").and_then(|m| m.as_array()).filter(|m| m.len() == 16) {
        let mut out = [[0.0; 4]; 4];
        for c in 0..4 {
            for r in 0..4 {
                out[c][r] = f(&m[c * 4 + r]);
            }
        }
        return out;
    }
    let arr = |k: &str, d: &[f32]| -> Vec<f32> {
        n.get(k).and_then(|v| v.as_array()).map(|a| a.iter().map(f).collect()).filter(|a: &Vec<f32>| a.len() == d.len()).unwrap_or_else(|| d.to_vec())
    };
    let t = arr("translation", &[0.0, 0.0, 0.0]);
    let q = arr("rotation", &[0.0, 0.0, 0.0, 1.0]);
    let s = arr("scale", &[1.0, 1.0, 1.0]);
    sd_data::havok::trs([t[0], t[1], t[2]], [q[0], q[1], q[2], q[3]], [s[0], s[1], s[2]])
}

pub fn mul(a: &[[f32; 4]; 4], b: &[[f32; 4]; 4]) -> [[f32; 4]; 4] {
    sd_data::havok::mul(a, b)
}

pub fn xform_point(m: &[[f32; 4]; 4], p: [f32; 3]) -> [f32; 3] {
    let mut o = [0.0; 3];
    for r in 0..3 {
        o[r] = m[0][r] * p[0] + m[1][r] * p[1] + m[2][r] * p[2] + m[3][r];
    }
    o
}

pub fn xform_dir(m: &[[f32; 4]; 4], p: [f32; 3]) -> [f32; 3] {
    let mut o = [0.0; 3];
    for r in 0..3 {
        o[r] = m[0][r] * p[0] + m[1][r] * p[1] + m[2][r] * p[2];
    }
    o
}

struct Ctx<'a> {
    j: &'a Value,
    bin: &'a [u8],
}

impl Ctx<'_> {
    /// (data slice start, count, component type, components, stride)
    fn accessor(&self, idx: usize) -> Result<(usize, usize, u64, usize, usize), String> {
        let a = self.j["accessors"].get(idx).ok_or(format!("accessor {idx} missing"))?;
        if a.get("sparse").is_some() {
            return err(format!("accessor {idx}: sparse accessors not supported"));
        }
        let count = a["count"].as_u64().ok_or("accessor count")? as usize;
        let ct = a["componentType"].as_u64().ok_or("componentType")?;
        let comps = match a["type"].as_str().unwrap_or("") {
            "SCALAR" => 1,
            "VEC2" => 2,
            "VEC3" => 3,
            "VEC4" => 4,
            t => return err(format!("accessor {idx}: type {t} not supported")),
        };
        let csize = match ct {
            5121 => 1,
            5123 => 2,
            5125 | 5126 => 4,
            _ => return err(format!("accessor {idx}: componentType {ct} not supported")),
        };
        let bvi = a["bufferView"].as_u64().ok_or(format!("accessor {idx} has no bufferView"))? as usize;
        let bv = self.j["bufferViews"].get(bvi).ok_or("bufferView missing")?;
        if bv["buffer"].as_u64().unwrap_or(0) != 0 {
            return err("only buffer 0 (the GLB BIN chunk) is supported");
        }
        let bv_off = bv["byteOffset"].as_u64().unwrap_or(0) as usize;
        let bv_len = bv["byteLength"].as_u64().ok_or("byteLength")? as usize;
        let elem = csize * comps;
        let stride = bv["byteStride"].as_u64().map(|s| s as usize).unwrap_or(elem);
        if stride < elem || stride > 252 {
            return err(format!("accessor {idx}: bad stride {stride}"));
        }
        let start = bv_off.checked_add(a["byteOffset"].as_u64().unwrap_or(0) as usize).ok_or("offset overflow")?;
        let need = if count == 0 { 0 } else { (count - 1) * stride + elem };
        let bv_end = bv_off.checked_add(bv_len).ok_or("overflow")?;
        if bv_end > self.bin.len() || start.checked_add(need).is_none_or(|e| e > bv_end) {
            return err(format!("accessor {idx}: data outside its buffer view / BIN chunk"));
        }
        Ok((start, count, ct, comps, stride))
    }

    fn floats<const N: usize>(&self, idx: usize) -> Result<Vec<[f32; N]>, String> {
        let (start, count, ct, comps, stride) = self.accessor(idx)?;
        if ct != 5126 || comps != N {
            return err(format!("accessor {idx}: expected FLOAT x{N}"));
        }
        let mut v = Vec::with_capacity(count);
        for i in 0..count {
            let mut e = [0.0f32; N];
            for (k, x) in e.iter_mut().enumerate() {
                let o = start + i * stride + k * 4;
                *x = f32::from_le_bytes(self.bin[o..o + 4].try_into().unwrap());
                if !x.is_finite() {
                    return err(format!("accessor {idx}: non-finite value"));
                }
            }
            v.push(e);
        }
        Ok(v)
    }

    fn indices(&self, idx: usize) -> Result<Vec<u32>, String> {
        let (start, count, ct, comps, stride) = self.accessor(idx)?;
        if comps != 1 {
            return err("index accessor must be SCALAR");
        }
        Ok((0..count)
            .map(|i| {
                let o = start + i * stride;
                match ct {
                    5121 => self.bin[o] as u32,
                    5123 => u16::from_le_bytes([self.bin[o], self.bin[o + 1]]) as u32,
                    _ => u32::from_le_bytes(self.bin[o..o + 4].try_into().unwrap()),
                }
            })
            .collect())
    }
}

pub fn load(path: &Path) -> Result<Glb, String> {
    let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if d.len() < 20 || &d[0..4] != b"glTF" || u32le(&d, 4)? != 2 {
        return err("not a glTF 2.0 binary (.glb)");
    }
    let total = (u32le(&d, 8)? as usize).min(d.len());
    let jlen = u32le(&d, 12)? as usize;
    if u32le(&d, 16)? != 0x4E4F_534A || 20 + jlen > total {
        return err("first GLB chunk is not JSON or overruns the file");
    }
    let j: Value = serde_json::from_slice(&d[20..20 + jlen]).map_err(|e| format!("glb JSON: {e}"))?;
    let mut o = 20 + jlen;
    o = (o + 3) & !3;
    let bin: &[u8] = if o + 8 <= total && u32le(&d, o + 4)? == 0x004E_4942 {
        let blen = u32le(&d, o)? as usize;
        d.get(o + 8..o + 8 + blen).ok_or("BIN chunk overruns the file")?
    } else {
        &[]
    };
    let cx = Ctx { j: &j, bin };

    // nodes
    let jn = j["nodes"].as_array().cloned().unwrap_or_default();
    let mut nodes: Vec<Node> = jn
        .iter()
        .map(|n| Node {
            name: n["name"].as_str().unwrap_or("").to_string(),
            parent: None,
            children: n["children"].as_array().map(|c| c.iter().filter_map(|x| x.as_u64()).map(|x| x as usize).collect()).unwrap_or_default(),
            mesh: n["mesh"].as_u64().map(|x| x as usize),
            local: trs(n),
        })
        .collect();
    for i in 0..nodes.len() {
        for c in nodes[i].children.clone() {
            if c >= nodes.len() || nodes[c].parent.is_some() || c == i {
                return err(format!("node tree: bad child {c} of node {i}"));
            }
            nodes[c].parent = Some(i);
        }
    }
    // cycle guard: every chain to the root must end within nodes.len() steps
    for i in 0..nodes.len() {
        let (mut p, mut k) = (nodes[i].parent, 0);
        while let Some(x) = p {
            k += 1;
            if k > nodes.len() {
                return err("node tree has a cycle");
            }
            p = nodes[x].parent;
        }
    }

    // meshes
    let mut meshes = Vec::new();
    for (mi, m) in j["meshes"].as_array().cloned().unwrap_or_default().iter().enumerate() {
        let mut prims = Vec::new();
        for p in m["primitives"].as_array().cloned().unwrap_or_default() {
            let mode = p["mode"].as_u64().unwrap_or(4);
            if mode != 4 {
                return err(format!("mesh {mi}: primitive mode {mode} (only triangles supported)"));
            }
            let at = &p["attributes"];
            let pos_i = at["POSITION"].as_u64().ok_or(format!("mesh {mi}: primitive without POSITION"))? as usize;
            let positions = cx.floats::<3>(pos_i)?;
            let normals = at["NORMAL"].as_u64().map(|i| cx.floats::<3>(i as usize)).transpose()?;
            let uv0 = at["TEXCOORD_0"].as_u64().map(|i| cx.floats::<2>(i as usize)).transpose()?;
            let indices = match p["indices"].as_u64() {
                Some(i) => cx.indices(i as usize)?,
                None => (0..positions.len() as u32).collect(),
            };
            if indices.len() % 3 != 0 || indices.iter().any(|&i| i as usize >= positions.len()) {
                return err(format!("mesh {mi}: bad index data"));
            }
            for (k, l) in [("NORMAL", normals.as_ref().map(|v| v.len())), ("TEXCOORD_0", uv0.as_ref().map(|v| v.len()))] {
                if l.is_some_and(|l| l != positions.len()) {
                    return err(format!("mesh {mi}: {k} count differs from POSITION"));
                }
            }
            prims.push(Primitive { positions, normals, uv0, indices, material: p["material"].as_u64().map(|x| x as usize) });
        }
        meshes.push(prims);
    }

    // images (external files only, next to the glb)
    let dir = path.parent().unwrap_or(Path::new("."));
    let mut images = Vec::new();
    for im in j["images"].as_array().cloned().unwrap_or_default() {
        let name = im["name"].as_str().unwrap_or("").to_string();
        let uri = im["uri"].as_str().unwrap_or("");
        let p = Path::new(uri);
        if uri.is_empty() || uri.contains(':') || p.is_absolute() || p.components().any(|c| matches!(c, std::path::Component::ParentDir)) {
            images.push((name, PathBuf::new())); // embedded / remote / escaping: not used
        } else {
            images.push((name, dir.join(p)));
        }
    }
    let tex_img = |t: &Value| -> Option<usize> {
        let ti = t["index"].as_u64()? as usize;
        j["textures"].get(ti)?["source"].as_u64().map(|x| x as usize).filter(|&x| x < images.len())
    };
    let materials = j["materials"]
        .as_array()
        .cloned()
        .unwrap_or_default()
        .iter()
        .map(|m| Material {
            name: m["name"].as_str().unwrap_or("").to_string(),
            base_color_image: tex_img(&m["pbrMetallicRoughness"]["baseColorTexture"]),
            normal_image: tex_img(&m["normalTexture"]),
            alpha: match m["alphaMode"].as_str() {
                Some("MASK") => AlphaMode::Mask,
                Some("BLEND") => AlphaMode::Blend,
                _ => AlphaMode::Opaque,
            },
            double_sided: m["doubleSided"].as_bool().unwrap_or(false),
        })
        .collect();
    Ok(Glb { nodes, meshes, materials, images })
}

impl Glb {
    /// world (scene) transform of a node
    pub fn world(&self, i: usize) -> [[f32; 4]; 4] {
        let mut m = self.nodes[i].local;
        let mut p = self.nodes[i].parent;
        while let Some(x) = p {
            m = mul(&self.nodes[x].local, &m);
            p = self.nodes[x].parent;
        }
        m
    }
    pub fn find(&self, name: &str) -> Option<usize> {
        self.nodes.iter().position(|n| n.name == name)
    }
}

/// Decode a PNG to RGBA8 (8-bit RGB/RGBA/grey only).
pub fn load_png(path: &Path) -> Result<(u32, u32, Vec<u8>), String> {
    let f = std::fs::File::open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut dec = png::Decoder::new(std::io::BufReader::new(f));
    dec.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut r = dec.read_info().map_err(|e| format!("{}: {e}", path.display()))?;
    let (w, h) = (r.info().width, r.info().height);
    if w == 0 || h == 0 || w > 8192 || h > 8192 {
        return err(format!("{}: unsupported size {w}x{h}", path.display()));
    }
    let mut buf = vec![0u8; r.output_buffer_size().ok_or("png size")?];
    let fi = r.next_frame(&mut buf).map_err(|e| format!("{}: {e}", path.display()))?;
    let px = &buf[..fi.buffer_size()];
    let rgba = match fi.color_type {
        png::ColorType::Rgba => px.to_vec(),
        png::ColorType::Rgb => px.chunks_exact(3).flat_map(|c| [c[0], c[1], c[2], 255]).collect(),
        png::ColorType::GrayscaleAlpha => px.chunks_exact(2).flat_map(|c| [c[0], c[0], c[0], c[1]]).collect(),
        png::ColorType::Grayscale => px.iter().flat_map(|&c| [c, c, c, 255]).collect(),
        other => return err(format!("{}: colour type {other:?} not supported", path.display())),
    };
    Ok((w, h, rgba))
}
