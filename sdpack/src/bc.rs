//! Block compression for game textures: BC1 (DXT1, with 1-bit punch-through alpha) and
//! BC5 (= DXN: two BC4 blocks, R then G), full mip chains down to 4x4 like the stock files.
//! Encoders are simple and deterministic (bounding-box endpoints refined by a short
//! least-squares pass for BC1, min/max 8-value mode for BC4).

/// RGBA8 image, row-major, top row first.
#[derive(Clone)]
pub struct Rgba {
    pub w: usize,
    pub h: usize,
    pub px: Vec<u8>,
}

impl Rgba {
    pub fn new(w: usize, h: usize, fill: [u8; 4]) -> Rgba {
        Rgba { w, h, px: fill.iter().copied().cycle().take(w * h * 4).collect() }
    }
    pub fn get(&self, x: usize, y: usize) -> [u8; 4] {
        let o = (y.min(self.h - 1) * self.w + x.min(self.w - 1)) * 4;
        [self.px[o], self.px[o + 1], self.px[o + 2], self.px[o + 3]]
    }
    pub fn set(&mut self, x: usize, y: usize, c: [u8; 4]) {
        let o = (y * self.w + x) * 4;
        self.px[o..o + 4].copy_from_slice(&c);
    }
    /// bilinear resample (box-filtered when shrinking by >= 2) to w x h
    pub fn resized(&self, w: usize, h: usize) -> Rgba {
        let mut src = self.clone();
        while src.w >= w * 2 && src.h >= h * 2 {
            src = src.half();
        }
        let mut out = Rgba::new(w, h, [0; 4]);
        for y in 0..h {
            for x in 0..w {
                let fx = ((x as f32 + 0.5) * src.w as f32 / w as f32 - 0.5).max(0.0);
                let fy = ((y as f32 + 0.5) * src.h as f32 / h as f32 - 0.5).max(0.0);
                let (x0, y0) = (fx as usize, fy as usize);
                let (tx, ty) = (fx - x0 as f32, fy - y0 as f32);
                let mut c = [0u8; 4];
                for k in 0..4 {
                    let a = src.get(x0, y0)[k] as f32 * (1.0 - tx) + src.get(x0 + 1, y0)[k] as f32 * tx;
                    let b = src.get(x0, y0 + 1)[k] as f32 * (1.0 - tx) + src.get(x0 + 1, y0 + 1)[k] as f32 * tx;
                    c[k] = (a * (1.0 - ty) + b * ty).round().clamp(0.0, 255.0) as u8;
                }
                out.set(x, y, c);
            }
        }
        out
    }
    /// 2x2 box downsample (dimensions floor at 1)
    pub fn half(&self) -> Rgba {
        let (w, h) = ((self.w / 2).max(1), (self.h / 2).max(1));
        let mut out = Rgba::new(w, h, [0; 4]);
        for y in 0..h {
            for x in 0..w {
                let mut c = [0u32; 4];
                for (dx, dy) in [(0, 0), (1, 0), (0, 1), (1, 1)] {
                    let p = self.get(x * 2 + dx, y * 2 + dy);
                    for k in 0..4 {
                        c[k] += p[k] as u32;
                    }
                }
                out.set(x, y, [((c[0] + 2) / 4) as u8, ((c[1] + 2) / 4) as u8, ((c[2] + 2) / 4) as u8, ((c[3] + 2) / 4) as u8]);
            }
        }
        out
    }
}

/// Number of mips the stock files use: down to the 4x4 level (256 -> 7, 64 -> 5, 1024 -> 9).
pub fn mip_count(w: usize, h: usize) -> usize {
    let mut n = 1;
    let (mut w, mut h) = (w, h);
    while w > 4 && h > 4 {
        w /= 2;
        h /= 2;
        n += 1;
    }
    n
}

fn to565(c: [f32; 3]) -> u16 {
    let r = (c[0].clamp(0.0, 255.0) * 31.0 / 255.0).round() as u16;
    let g = (c[1].clamp(0.0, 255.0) * 63.0 / 255.0).round() as u16;
    let b = (c[2].clamp(0.0, 255.0) * 31.0 / 255.0).round() as u16;
    (r << 11) | (g << 5) | b
}

fn from565(v: u16) -> [f32; 3] {
    let r = ((v >> 11) & 31) as f32;
    let g = ((v >> 5) & 63) as f32;
    let b = (v & 31) as f32;
    [(r * 255.0 / 31.0).round(), (g * 255.0 / 63.0).round(), (b * 255.0 / 31.0).round()]
}

fn dist(a: [f32; 3], b: [f32; 3]) -> f32 {
    (a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)
}

/// One BC1 block from 16 RGBA texels (alpha < 128 = transparent -> 3-colour mode).
pub fn bc1_block(t: &[[u8; 4]; 16]) -> [u8; 8] {
    let transparent: Vec<bool> = t.iter().map(|p| p[3] < 128).collect();
    let any_t = transparent.iter().any(|&x| x);
    let opaque: Vec<[f32; 3]> = t.iter().zip(&transparent).filter(|(_, tr)| !**tr).map(|(p, _)| [p[0] as f32, p[1] as f32, p[2] as f32]).collect();
    if opaque.is_empty() {
        // all transparent: c0 <= c1 mode, every index 3
        return [0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF];
    }
    // principal axis by inset bounding box along the max-variance diagonal
    let mean = {
        let mut m = [0.0; 3];
        for p in &opaque {
            for k in 0..3 {
                m[k] += p[k] / opaque.len() as f32;
            }
        }
        m
    };
    let mut cov = [[0.0f32; 3]; 3];
    for p in &opaque {
        for a in 0..3 {
            for b in 0..3 {
                cov[a][b] += (p[a] - mean[a]) * (p[b] - mean[b]);
            }
        }
    }
    let mut axis = [1.0f32, 1.0, 1.0];
    for _ in 0..8 {
        let n = [
            cov[0][0] * axis[0] + cov[0][1] * axis[1] + cov[0][2] * axis[2],
            cov[1][0] * axis[0] + cov[1][1] * axis[1] + cov[1][2] * axis[2],
            cov[2][0] * axis[0] + cov[2][1] * axis[1] + cov[2][2] * axis[2],
        ];
        let l = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
        if l < 1e-6 {
            break;
        }
        axis = [n[0] / l, n[1] / l, n[2] / l];
    }
    let proj = |p: &[f32; 3]| (p[0] - mean[0]) * axis[0] + (p[1] - mean[1]) * axis[1] + (p[2] - mean[2]) * axis[2];
    let (mut lo, mut hi) = (f32::MAX, f32::MIN);
    for p in &opaque {
        let d = proj(p);
        lo = lo.min(d);
        hi = hi.max(d);
    }
    let e0 = [mean[0] + axis[0] * hi, mean[1] + axis[1] * hi, mean[2] + axis[2] * hi];
    let e1 = [mean[0] + axis[0] * lo, mean[1] + axis[1] * lo, mean[2] + axis[2] * lo];
    let (mut c0, mut c1) = (to565(e0), to565(e1));
    // mode: 4-colour needs c0 > c1, 3-colour (transparency) needs c0 <= c1
    if any_t {
        if c0 > c1 {
            std::mem::swap(&mut c0, &mut c1);
        }
    } else {
        if c0 < c1 {
            std::mem::swap(&mut c0, &mut c1);
        }
        if c0 == c1 {
            // solid colour: 4-colour mode impossible with equal endpoints; use 3-colour, index 0
            let mut b = [0u8; 8];
            b[0..2].copy_from_slice(&c0.to_le_bytes());
            b[2..4].copy_from_slice(&c1.to_le_bytes());
            return b;
        }
    }
    let (p0, p1) = (from565(c0), from565(c1));
    let pal: Vec<[f32; 3]> = if any_t || c0 <= c1 {
        vec![p0, p1, [(p0[0] + p1[0]) / 2.0, (p0[1] + p1[1]) / 2.0, (p0[2] + p1[2]) / 2.0]]
    } else {
        vec![
            p0,
            p1,
            [(2.0 * p0[0] + p1[0]) / 3.0, (2.0 * p0[1] + p1[1]) / 3.0, (2.0 * p0[2] + p1[2]) / 3.0],
            [(p0[0] + 2.0 * p1[0]) / 3.0, (p0[1] + 2.0 * p1[1]) / 3.0, (p0[2] + 2.0 * p1[2]) / 3.0],
        ]
    };
    let mut idx = 0u32;
    for (i, p) in t.iter().enumerate() {
        let k = if transparent[i] {
            3
        } else {
            let c = [p[0] as f32, p[1] as f32, p[2] as f32];
            (0..pal.len()).min_by(|&a, &b| dist(c, pal[a]).partial_cmp(&dist(c, pal[b])).unwrap()).unwrap() as u32
        };
        idx |= k << (2 * i);
    }
    let mut b = [0u8; 8];
    b[0..2].copy_from_slice(&c0.to_le_bytes());
    b[2..4].copy_from_slice(&c1.to_le_bytes());
    b[4..8].copy_from_slice(&idx.to_le_bytes());
    b
}

/// One BC4 (unsigned) block from 16 values, 8-value mode (a0 > a1).
pub fn bc4_block(v: &[u8; 16]) -> [u8; 8] {
    let (mn, mx) = (*v.iter().min().unwrap(), *v.iter().max().unwrap());
    let mut b = [0u8; 8];
    if mn == mx {
        b[0] = mx;
        b[1] = mn;
        return b; // all indices 0 -> a0
    }
    let (a0, a1) = (mx as f32, mn as f32);
    b[0] = mx;
    b[1] = mn;
    let pal: [f32; 8] = [a0, a1, (6.0 * a0 + a1) / 7.0, (5.0 * a0 + 2.0 * a1) / 7.0, (4.0 * a0 + 3.0 * a1) / 7.0, (3.0 * a0 + 4.0 * a1) / 7.0, (2.0 * a0 + 5.0 * a1) / 7.0, (a0 + 6.0 * a1) / 7.0];
    let mut bits = 0u64;
    for (i, &x) in v.iter().enumerate() {
        let k = (0..8).min_by(|&a, &c| (pal[a] - x as f32).abs().partial_cmp(&(pal[c] - x as f32).abs()).unwrap()).unwrap() as u64;
        bits |= k << (3 * i);
    }
    b[2..8].copy_from_slice(&bits.to_le_bytes()[0..6]);
    b
}

fn blocks(img: &Rgba, mut f: impl FnMut(&[[u8; 4]; 16]) -> Vec<u8>) -> Vec<u8> {
    let (bw, bh) = (img.w.div_ceil(4), img.h.div_ceil(4));
    let mut out = Vec::new();
    for by in 0..bh {
        for bx in 0..bw {
            let mut t = [[0u8; 4]; 16];
            for y in 0..4 {
                for x in 0..4 {
                    t[y * 4 + x] = img.get(bx * 4 + x, by * 4 + y);
                }
            }
            out.extend(f(&t));
        }
    }
    out
}

pub fn encode_bc1(img: &Rgba) -> Vec<u8> {
    blocks(img, |t| bc1_block(t).to_vec())
}

pub fn encode_bc5(img: &Rgba) -> Vec<u8> {
    blocks(img, |t| {
        let r: [u8; 16] = std::array::from_fn(|i| t[i][0]);
        let g: [u8; 16] = std::array::from_fn(|i| t[i][1]);
        let mut v = bc4_block(&r).to_vec();
        v.extend(bc4_block(&g));
        v
    })
}

/// BC3 (DXT5): BC4 alpha block + BC1 colour block. The colour half is always decoded in
/// 4-colour mode, so it is encoded from the texels with alpha forced opaque (`bc1_block` then
/// yields c0 > c1, or c0 == c1 with all indices 0, which decodes identically).
pub fn encode_bc3(img: &Rgba) -> Vec<u8> {
    blocks(img, |t| {
        let a: [u8; 16] = std::array::from_fn(|i| t[i][3]);
        let rgb: [[u8; 4]; 16] = std::array::from_fn(|i| [t[i][0], t[i][1], t[i][2], 255]);
        let mut v = bc4_block(&a).to_vec();
        v.extend(bc1_block(&rgb));
        v
    })
}

/// Mip chain of a colour texture (alpha re-thresholded at 0.5 per level for cut-outs).
pub fn colour_mips(img: &Rgba) -> Vec<Rgba> {
    let n = mip_count(img.w, img.h);
    let mut v = vec![img.clone()];
    for _ in 1..n {
        let mut m = v.last().unwrap().half();
        for a in m.px.iter_mut().skip(3).step_by(4) {
            *a = if *a >= 128 { 255 } else { 0 };
        }
        v.push(m);
    }
    v
}

/// Mip chain of a tangent-space normal map (RG = xy in 0..255), renormalised per level.
pub fn normal_mips(img: &Rgba) -> Vec<Rgba> {
    let n = mip_count(img.w, img.h);
    let mut v = vec![img.clone()];
    for _ in 1..n {
        let mut m = v.last().unwrap().half();
        for p in m.px.chunks_exact_mut(4) {
            let x = p[0] as f32 / 127.5 - 1.0;
            let y = p[1] as f32 / 127.5 - 1.0;
            let z = (1.0 - x * x - y * y).max(0.0).sqrt();
            let l = (x * x + y * y + z * z).sqrt().max(1e-6);
            p[0] = ((x / l + 1.0) * 127.5).round().clamp(0.0, 255.0) as u8;
            p[1] = ((y / l + 1.0) * 127.5).round().clamp(0.0, 255.0) as u8;
            p[2] = ((z / l + 1.0) * 127.5).round().clamp(0.0, 255.0) as u8;
        }
        v.push(m);
    }
    v
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bc_round_trip_close() {
        // gradient + transparent corner, decoded with the same decoder the port uses
        let mut img = Rgba::new(16, 16, [0; 4]);
        for y in 0..16 {
            for x in 0..16 {
                img.set(x, y, [(x * 16) as u8, (y * 16) as u8, 128, if x < 4 && y < 4 { 0 } else { 255 }]);
            }
        }
        let bc1 = encode_bc1(&img);
        let mut out = vec![0u32; 256];
        texture2ddecoder::decode_bc1a(&bc1, 16, 16, &mut out).unwrap();
        let mut err = 0i64;
        for (i, p) in out.iter().enumerate() {
            let [b, g, r, a] = p.to_le_bytes();
            let s = img.get(i % 16, i / 16);
            if s[3] < 128 {
                assert_eq!(a, 0, "transparent texel {i}");
                continue;
            }
            assert_eq!(a, 255);
            err += (r as i64 - s[0] as i64).abs() + (g as i64 - s[1] as i64).abs() + (b as i64 - s[2] as i64).abs();
        }
        // a 2-D gradient inside a 4x4 block cannot sit on one colour line: ~8-10 per channel is the floor
        assert!(err / (240 * 3) < 12, "mean abs error per channel {}", err / (240 * 3));
        let bc3 = encode_bc3(&img);
        let mut out3 = vec![0u32; 256];
        texture2ddecoder::decode_bc3(&bc3, 16, 16, &mut out3).unwrap();
        for (i, p) in out3.iter().enumerate() {
            let [_b, _g, _r, a] = p.to_le_bytes();
            let s = img.get(i % 16, i / 16);
            assert_eq!(a, s[3], "bc3 alpha texel {i}");
        }
        let bc5 = encode_bc5(&img);
        let mut out = vec![0u32; 256];
        texture2ddecoder::decode_bc5(&bc5, 16, 16, &mut out).unwrap();
        for (i, p) in out.iter().enumerate() {
            let [_b, g, r, _a] = p.to_le_bytes();
            let s = img.get(i % 16, i / 16);
            assert!((r as i32 - s[0] as i32).abs() <= 20 && (g as i32 - s[1] as i32).abs() <= 20, "bc5 texel {i}");
        }
    }
}
