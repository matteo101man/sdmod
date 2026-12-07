//! Writer for BIG/BIX archive pairs that the game mounts with `BigFileSystem::LoadBigFileIndex`.
//!
//! Layout mirrors the stock indices byte for byte (checked against PrefabData.bix / GameHD2.bix,
//! reader: sd_data::bigfile):
//! * `.bix` = one qChunk, uid 0x2C5C40A8, chunk_size = data_size = payload length, data_offset 0.
//! * payload: +0x18 name uid = hash32(name) (case-sensitive), +0x30 type uid 0x2AE784F9,
//!   +0x34 char[36] resource name, +0x58 s64 sort key = -1, +0x60 u32 entry count,
//!   +0x68 qOffset64 (self-relative) = 0x48 -> entries at +0xB0, +0x7A u16 mount index 0xFFFF,
//!   +0x84 char[32] big file name (opened as `<prefix><name>.big`).
//! * entries: 24 bytes `uid, offset_div_4, load_offset, compressed_size, compressed_extra,
//!   uncompressed_size`, sorted by uid. Stored raw (compressed_size 0) like PrefabData.
//! * `.big`: entries at 0x1000-aligned offsets, file padded to 0x1000 (stock alignment).

use sd_data::{bigfile, hash};
use std::collections::BTreeMap;

pub const BIX_CHUNK_UID: u32 = 0x2C5C_40A8;
pub const BIX_TYPE_UID: u32 = 0x2AE7_84F9;
const HEADER: usize = 0xB0;
const ALIGN: usize = 0x1000;

pub struct Archive {
    /// uid -> (game path, bytes)
    pub files: BTreeMap<u32, (String, Vec<u8>)>,
}

#[derive(Debug)]
pub enum PackError {
    NameTooLong(String),
    UidClash { uid: u32, a: String, b: String },
}

impl Archive {
    pub fn new() -> Self {
        Archive { files: BTreeMap::new() }
    }

    pub fn add(&mut self, game_path: &str, data: Vec<u8>) -> Result<u32, PackError> {
        let uid = bigfile::path_uid(game_path);
        if let Some((other, _)) = self.files.get(&uid) {
            return Err(PackError::UidClash { uid, a: other.clone(), b: game_path.to_string() });
        }
        self.files.insert(uid, (game_path.to_string(), data));
        Ok(uid)
    }

    /// Serialize to (`.bix`, `.big`) bytes. `name` is what the engine opens as `<name>.big`
    /// (relative to the game directory), at most 31 characters.
    pub fn build(&self, name: &str) -> Result<(Vec<u8>, Vec<u8>), PackError> {
        if name.len() > 31 || !name.is_ascii() {
            return Err(PackError::NameTooLong(name.to_string()));
        }
        let mut big = Vec::new();
        let mut entries = Vec::new();
        for (&uid, (_, data)) in &self.files {
            let off = big.len();
            big.extend_from_slice(data);
            big.resize(big.len().div_ceil(ALIGN) * ALIGN, 0);
            entries.push([uid, (off / 4) as u32, 0, 0, 0, data.len() as u32]);
        }
        if big.is_empty() {
            big.resize(ALIGN, 0);
        }
        let mut p = vec![0u8; HEADER + entries.len() * 24];
        let w32 = |p: &mut Vec<u8>, o: usize, v: u32| p[o..o + 4].copy_from_slice(&v.to_le_bytes());
        w32(&mut p, 0x18, hash::hash32(name));
        w32(&mut p, 0x30, BIX_TYPE_UID);
        p[0x34..0x34 + name.len()].copy_from_slice(name.as_bytes());
        p[0x58..0x60].copy_from_slice(&(-1i64).to_le_bytes());
        w32(&mut p, 0x60, entries.len() as u32);
        p[0x68..0x70].copy_from_slice(&((HEADER - 0x68) as i64).to_le_bytes());
        p[0x7A..0x7C].copy_from_slice(&0xFFFFu16.to_le_bytes());
        p[0x84..0x84 + name.len()].copy_from_slice(name.as_bytes());
        for (i, e) in entries.iter().enumerate() {
            for (k, v) in e.iter().enumerate() {
                w32(&mut p, HEADER + i * 24 + k * 4, *v);
            }
        }
        let mut bix = Vec::with_capacity(16 + p.len());
        for v in [BIX_CHUNK_UID, p.len() as u32, p.len() as u32, 0] {
            bix.extend_from_slice(&v.to_le_bytes());
        }
        bix.extend_from_slice(&p);
        Ok((bix, big))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Rebuilding PrefabData from its own entry must reproduce the stock .bix header fields.
    #[test]
    fn header_matches_stock_layout() {
        let mut a = Archive::new();
        a.add("Data\\Mods\\Test\\x.bin", vec![1, 2, 3]).unwrap();
        let (bix, big) = a.build("PrefabData").unwrap();
        let (name, entries) = bigfile::parse_index(&bix).unwrap();
        assert_eq!(name, "PrefabData");
        assert_eq!(entries.len(), 1);
        assert_eq!(entries[0].uncompressed_size, 3);
        assert_eq!(big.len(), 0x1000);
        // name uid as in the stock PrefabData.bix
        assert_eq!(u32::from_le_bytes(bix[0x28..0x2C].try_into().unwrap()), 0xC9BC_6266);
    }
}
