//! Illusion::Texture descriptors (chunk 0xCDBFA090, in `.perm.bin`) and their pixel data
//! (chunk 0x5E73CDD7 TextureData, the single chunk of the matching `.temp.bin`).
//!
//! Field offsets are relative to the chunk payload (`Chunk::data()`). Source: SDmodding
//! FileDocumentation `Texture.md` + TheoryEngine `illusion/texture.hh`, checked on bytes:
//! `LOL_CEILINGWPOTLIGHTS001_D` = DXT1 512x512, 8 mips, byte size 0x2AAA8 (= exact DXT1 mip
//! chain), positions 0x10, 0x2AAC0, 0x55570 (16-aligned, just after the temp chunk header).
//! Note: the doc lists ImageDataPosition at 0x78; the bytes put it at 0x80 [N].

use crate::chunk::Chunk;

pub const CHUNK_TEXTURE: u32 = 0xCDBF_A090;
pub const CHUNK_TEXTURE_DATA: u32 = 0x5E73_CDD7;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(u8)]
pub enum Format {
    A8R8G8B8 = 0,
    Dxt1,
    Dxt3,
    Dxt5,
    R5G6B5,
    A1R5G5B5,
    X8,
    X16,
    Cxt1,
    Dxn,
    Bc6hUf16,
    Bc6hSf16,
    Bc7Unorm,
    Bc7UnormSrgb,
    R32F,
    X16FY16FZ16FW16F,
    D24S8,
    D24FS8,
    Shadow,
    DepthCopy,
    A2R10G10B10,
    A2R10G10B10F,
    A16B16G16R16,
}

impl Format {
    pub fn from_u8(v: u8) -> Option<Self> {
        (v <= Format::A16B16G16R16 as u8).then(|| unsafe { std::mem::transmute::<u8, Format>(v) })
    }
    /// (block width/height, bytes per block); uncompressed formats use 1x1 "blocks".
    pub fn block(self) -> Option<(u32, u32)> {
        use Format::*;
        Some(match self {
            Dxt1 | Cxt1 => (4, 8),
            Dxt3 | Dxt5 | Dxn | Bc6hUf16 | Bc6hSf16 | Bc7Unorm | Bc7UnormSrgb => (4, 16),
            A8R8G8B8 | R32F | A2R10G10B10 | A2R10G10B10F | D24S8 | D24FS8 => (1, 4),
            R5G6B5 | A1R5G5B5 | X16 => (1, 2),
            X8 => (1, 1),
            X16FY16FZ16FW16F | A16B16G16R16 => (1, 8),
            Shadow | DepthCopy => return None,
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum TexType {
    D2,
    D3,
    Cube,
    Array2D,
    Other(u8),
}

#[derive(Debug, Clone)]
pub struct Texture {
    pub name: String,
    pub name_uid: u32,
    pub flags: u32,
    pub format_raw: u8,
    pub format: Option<Format>,
    pub kind: TexType,
    pub width: u16,
    pub height: u16,
    pub mips: u8,
    pub depth: u16,
    pub alpha_state_uid: u32,
    pub image_size: u32,
    pub image_pos: u64,
}

fn u16a(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32a(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}

impl Texture {
    pub fn parse(c: &Chunk) -> Option<Texture> {
        if c.uid != CHUNK_TEXTURE {
            return None;
        }
        let p = c.data();
        if p.len() < 0x88 {
            return None;
        }
        Some(Texture {
            name: c.resource_name().unwrap_or("").to_string(),
            name_uid: c.resource_uid().unwrap_or(0),
            flags: u32a(p, 0x58),
            format_raw: p[0x5C],
            format: Format::from_u8(p[0x5C]),
            kind: match p[0x5D] {
                0 => TexType::D2,
                1 => TexType::D3,
                2 => TexType::Cube,
                3 => TexType::Array2D,
                v => TexType::Other(v),
            },
            width: u16a(p, 0x64),
            height: u16a(p, 0x66),
            mips: p[0x68],
            depth: u16a(p, 0x6A),
            alpha_state_uid: u32a(p, 0x6C),
            image_size: u32a(p, 0x78),
            image_pos: u64::from_le_bytes(p[0x80..0x88].try_into().unwrap()),
        })
    }

    /// Bytes the header implies for the full mip chain (faces/slices included), if the format
    /// is a known block layout. Compared against `image_size` by the validator.
    pub fn expected_size(&self) -> Option<u64> {
        let (bw, bb) = self.format?.block()?;
        let layers: u64 = match self.kind {
            TexType::Cube => 6,
            TexType::D3 | TexType::Array2D => self.depth.max(1) as u64,
            _ => 1,
        };
        let mut total = 0u64;
        let (mut w, mut h) = (self.width as u32, self.height as u32);
        for _ in 0..self.mips.max(1) {
            let bx = w.div_ceil(bw).max(1) as u64;
            let by = h.div_ceil(bw).max(1) as u64;
            total += bx * by * bb as u64;
            w = (w / 2).max(1);
            h = (h / 2).max(1);
        }
        Some(total * layers)
    }
}

#[derive(Debug)]
pub struct Image {
    pub width: u32,
    pub height: u32,
    /// RGBA8, row-major, top row first.
    pub rgba: Vec<u8>,
}

impl Texture {
    /// Decode the first mip of the first face/slice. `temp` is the whole paired `.temp.bin`;
    /// `image_pos` is a file offset into it [N] (first texture at 0x10, right after the header).
    /// [I] mip 0 comes first in the chain; A8R8G8B8 is stored B,G,R,A (D3D little-endian).
    /// The visual check of these assumptions is `sddump png` + eyeballing.
    pub fn decode_mip0(&self, temp: &[u8]) -> Result<Image, String> {
        let start = self.image_pos as usize;
        let data = temp.get(start..start + self.image_size as usize).ok_or("image range outside temp file")?;
        let (w, h) = (self.width as usize, self.height as usize);
        let fmt = self.format.ok_or("unknown format")?;
        decode_level(data, w, h, fmt)
    }

    /// Decode the whole mip chain of the first face/slice of a 2D texture (mip 0 first). Levels
    /// are stored back to back from `image_pos` [N: `texture_check` proves image_size == the
    /// summed chain for every texture]. Levels that fail to decode end the chain early.
    pub fn decode_mips(&self, temp: &[u8]) -> Result<Vec<Image>, String> {
        let fmt = self.format.ok_or("unknown format")?;
        let (bw, bb) = fmt.block().ok_or("no block layout")?;
        let start = self.image_pos as usize;
        let all = temp.get(start..start + self.image_size as usize).ok_or("image range outside temp file")?;
        let (mut w, mut h) = (self.width as usize, self.height as usize);
        let mut off = 0usize;
        let mut out = Vec::new();
        for _ in 0..self.mips.max(1) {
            let len = w.div_ceil(bw as usize).max(1) * h.div_ceil(bw as usize).max(1) * bb as usize;
            let Some(level) = all.get(off..off + len) else { break };
            match decode_level(level, w, h, fmt) {
                Ok(img) => out.push(img),
                Err(e) if out.is_empty() => return Err(e),
                Err(_) => break,
            }
            off += len;
            w = (w / 2).max(1);
            h = (h / 2).max(1);
        }
        Ok(out)
    }
}

/// Decode one mip level (`data` = exactly that level's bytes).
fn decode_level(data: &[u8], w: usize, h: usize, fmt: Format) -> Result<Image, String> {
    {
        let mut px = vec![0u32; w * h];
        use texture2ddecoder as t2d;
        let r = match fmt {
            Format::Dxt1 => t2d::decode_bc1a(data, w, h, &mut px),
            Format::Dxt3 => t2d::decode_bc2(data, w, h, &mut px),
            Format::Dxt5 => t2d::decode_bc3(data, w, h, &mut px),
            Format::Dxn => t2d::decode_bc5(data, w, h, &mut px),
            Format::Bc7Unorm | Format::Bc7UnormSrgb => t2d::decode_bc7(data, w, h, &mut px),
            Format::A8R8G8B8 => {
                let mut out = vec![0u8; w * h * 4];
                for (i, c) in data[..w * h * 4].chunks_exact(4).enumerate() {
                    out[i * 4..i * 4 + 4].copy_from_slice(&[c[2], c[1], c[0], c[3]]);
                }
                return Ok(Image { width: w as u32, height: h as u32, rgba: out });
            }
            Format::X8 => {
                let mut out = vec![0u8; w * h * 4];
                for (i, &v) in data[..w * h].iter().enumerate() {
                    out[i * 4..i * 4 + 4].copy_from_slice(&[v, v, v, 255]);
                }
                return Ok(Image { width: w as u32, height: h as u32, rgba: out });
            }
            other => return Err(format!("decode not implemented for {other:?}")),
        };
        r.map_err(|e| e.to_string())?;
        let mut rgba = vec![0u8; w * h * 4];
        for (i, p) in px.iter().enumerate() {
            let [b, g, r, a] = p.to_le_bytes();
            rgba[i * 4..i * 4 + 4].copy_from_slice(&[r, g, b, a]);
        }
        Ok(Image { width: w as u32, height: h as u32, rgba })
    }
}

pub fn write_png(path: &std::path::Path, img: &Image) -> std::io::Result<()> {
    let f = std::io::BufWriter::new(std::fs::File::create(path)?);
    let mut e = png::Encoder::new(f, img.width, img.height);
    e.set_color(png::ColorType::Rgba);
    e.set_depth(png::BitDepth::Eight);
    let mut w = e.write_header().map_err(std::io::Error::other)?;
    w.write_image_data(&img.rgba).map_err(std::io::Error::other)?;
    Ok(())
}

/// `uid("X.perm.bin") ^ uid("X.temp.bin")` for every X [N]: the entry uid is CRC-32/MPEG-2 of
/// the upper-cased path, CRC is linear, and both paths have equal length and differ only in
/// "PERM"/"TEMP" 4 bytes before the end, so the xor is crc_zero_init(P^T,0,R^M,M^P,0,0,0,0).
pub const PERM_TEMP_XOR: u32 = 0xEF5D_0004;

pub fn temp_uid_for_perm(perm_uid: u32) -> u32 {
    perm_uid ^ PERM_TEMP_XOR
}

/// Bytes a temp file must hold for these textures: max(pos + size), rounded up to 16.
pub fn temp_span(texs: &[Texture]) -> u64 {
    texs.iter().map(|t| t.image_pos + t.image_size as u64).max().unwrap_or(0).next_multiple_of(16)
}
