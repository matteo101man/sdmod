//! QCMP: UFG's LZ container used for BIG entries.
//!
//! [N] Decoder transcribed from sdhdship.exe 0x140183110 (disasm), header layout from the
//! byte-swap routine 0x14016D1B0. Validated by `sddump verify` (every entry decodes to its
//! indexed size).
//!
//! Stream grammar, one control byte `b` at a time:
//! * `b < 0x20`        literal run of `b + 1` bytes.
//! * `b >> 5 == 1`     repeat a cached (length, distance) pair, slot `b & 0x1F`.
//! * `b >> 5 in 2..=6` distance = `(b & 0x1F) << 8 | next`, length = `(b >> 5) + 1`.
//! * `b >> 5 == 7`     as above, but length = `next2 + 1`.
//!   New pairs go into a 32-slot ring cache. Copies are byte-wise, so overlap is allowed.

use std::fmt;

pub const MAGIC: u32 = 0x5143_4D50; // 'QCMP' read little-endian
pub const HEADER_SIZE: usize = 0x40;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Header {
    pub kind: u16,
    pub version: u16,
    pub data_offset: u32,
    pub in_place_extra: u32,
    pub compressed: u64,
    pub uncompressed: u64,
    pub checksum: u64,
}

#[derive(Debug)]
pub enum Error {
    Short,
    BadMagic(u32),
    Corrupt(&'static str),
    SizeMismatch { got: usize, want: u64 },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for Error {}

fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

pub fn header(buf: &[u8]) -> Result<Header, Error> {
    if buf.len() < HEADER_SIZE {
        return Err(Error::Short);
    }
    let magic = u32_at(buf, 0);
    if magic != MAGIC {
        return Err(Error::BadMagic(magic));
    }
    Ok(Header {
        kind: u16_at(buf, 4),
        version: u16_at(buf, 6),
        data_offset: u32_at(buf, 8),
        in_place_extra: u32_at(buf, 0xC),
        compressed: u64_at(buf, 0x10),
        uncompressed: u64_at(buf, 0x18),
        checksum: u64_at(buf, 0x20),
    })
}

pub fn is_qcmp(buf: &[u8]) -> bool {
    buf.len() >= 4 && u32_at(buf, 0) == MAGIC
}

/// Decode one QCMP block. `buf` starts at the header and holds at least `compressed` bytes.
pub fn decode(buf: &[u8]) -> Result<(Header, Vec<u8>), Error> {
    let h = header(buf)?;
    let end = usize::try_from(h.compressed).map_err(|_| Error::Corrupt("size"))?;
    if end > buf.len() || (h.data_offset as usize) > end {
        return Err(Error::Short);
    }
    let mut out = Vec::with_capacity(h.uncompressed as usize);
    let mut src = h.data_offset as usize;
    let mut cache = [0u32; 32];
    let mut slot = 0usize;
    while src < end {
        let b = buf[src];
        src += 1;
        if b < 0x20 {
            let n = b as usize + 1;
            let lit = buf.get(src..src + n).ok_or(Error::Corrupt("literal past end"))?;
            out.extend_from_slice(lit);
            src += n;
            continue;
        }
        let code = (b >> 5) as u32;
        let (dist, len) = if code == 1 {
            let e = cache[(b & 0x1F) as usize];
            ((e & 0xFFFF) as usize, (e >> 16) as usize)
        } else {
            let lo = *buf.get(src).ok_or(Error::Corrupt("distance past end"))?;
            src += 1;
            let dist = (((b & 0x1F) as usize) << 8) | lo as usize;
            let code = if code == 7 {
                let n = *buf.get(src).ok_or(Error::Corrupt("length past end"))?;
                src += 1;
                n as u32
            } else {
                code
            };
            let len = code as usize + 1;
            cache[slot] = ((len as u32) << 16) | (dist as u32 & 0xFFFF);
            slot = (slot + 1) % 32;
            (dist, len)
        };
        if dist == 0 || dist > out.len() {
            return Err(Error::Corrupt("match distance"));
        }
        let start = out.len() - dist;
        for i in 0..len {
            let v = out[start + i];
            out.push(v);
        }
    }
    if out.len() as u64 != h.uncompressed {
        return Err(Error::SizeMismatch { got: out.len(), want: h.uncompressed });
    }
    Ok((h, out))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn block(payload: &[u8], uncompressed: u64) -> Vec<u8> {
        let mut b = vec![0u8; HEADER_SIZE];
        b[0..4].copy_from_slice(&MAGIC.to_le_bytes());
        b[4..6].copy_from_slice(&1u16.to_le_bytes());
        b[6..8].copy_from_slice(&1u16.to_le_bytes());
        b[8..12].copy_from_slice(&(HEADER_SIZE as u32).to_le_bytes());
        b[0x10..0x18].copy_from_slice(&((HEADER_SIZE + payload.len()) as u64).to_le_bytes());
        b[0x18..0x20].copy_from_slice(&uncompressed.to_le_bytes());
        b.extend_from_slice(payload);
        b
    }

    #[test]
    fn literal_match_and_cache() {
        // "ab", match dist 2 len 3 -> "ababa", repeat cache slot 0 -> "ababababa"? len 3 again -> 8 bytes
        let p = [0x01, b'a', b'b', 0x40, 0x02, 0x20];
        let (_, out) = decode(&block(&p, 8)).unwrap();
        assert_eq!(&out, b"abababab");
    }

    #[test]
    fn long_length_code7() {
        // 'x', then dist 1 with explicit length byte 9 -> 10 more 'x'
        let p = [0x00, b'x', 0xE0, 0x01, 0x09];
        let (_, out) = decode(&block(&p, 11)).unwrap();
        assert_eq!(out, vec![b'x'; 11]);
    }
}
