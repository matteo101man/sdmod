//! UFG symbol hash.
//!
//! [N] CRC-32/MPEG-2: polynomial 0x04C11DB7, MSB-first, init 0xFFFFFFFF, no final xor.
//! Evidence (bytes): `Characters.bix` +0x28 = 0x5376E0F8 = hash("Characters");
//! texture chunk +0x28 = 0xFDB47645 = hash("LOL_CEILINGWPOTLIGHTS001_D").
//! Lead (unverified): archive entry uids are the upper-cased variant of the file name.

const fn make_table() -> [u32; 256] {
    let mut t = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = (i as u32) << 24;
        let mut k = 0;
        while k < 8 {
            c = if c & 0x8000_0000 != 0 { (c << 1) ^ 0x04C1_1DB7 } else { c << 1 };
            k += 1;
        }
        t[i] = c;
        i += 1;
    }
    t
}

static TABLE: [u32; 256] = make_table();

pub const SEED: u32 = 0xFFFF_FFFF;

/// Hash bytes continuing from `seed` (chaining is how suffixed symbols are formed).
pub fn hash32_seeded(bytes: &[u8], seed: u32) -> u32 {
    bytes.iter().fold(seed, |h, &c| (h << 8) ^ TABLE[(((h >> 24) ^ c as u32) & 0xFF) as usize])
}

pub fn hash32(s: &str) -> u32 {
    hash32_seeded(s.as_bytes(), SEED)
}

pub fn hash32_upper(s: &str) -> u32 {
    hash32_seeded(s.to_ascii_uppercase().as_bytes(), SEED)
}

/// Undo the last `bytes` of a hash: the CRC state before they were hashed. Exact [N math]:
/// one step is h' = (h << 8) ^ T[(h >> 24) ^ c]; the low byte of h' is the low byte of T[i],
/// and the low bytes of the 256 table entries are all distinct (checked in the test), so i,
/// then h, are recovered.
pub fn hash32_unappend(mut h: u32, bytes: &[u8]) -> u32 {
    for &c in bytes.iter().rev() {
        let i = (0..256usize).find(|&i| TABLE[i] & 0xFF == h & 0xFF).unwrap_or(0);
        h = ((h ^ TABLE[i]) >> 8) | ((((i as u32) ^ c as u32) & 0xFF) << 24);
    }
    h
}

/// Hash of the same string with its suffix `old` replaced by `new`, without knowing the rest:
/// e.g. the archive uid of "X_TS00.PERM.BIN" from the uid of "X.PERM.BIN" (pass upper case for
/// entry uids, which are hash32_upper of the path).
pub fn hash32_replace_suffix(h: u32, old: &str, new: &str) -> u32 {
    hash32_seeded(new.as_bytes(), hash32_unappend(h, old.as_bytes()))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn known_values_from_game_bytes() {
        assert_eq!(hash32("Characters"), 0x5376_E0F8);
        assert_eq!(hash32("LOL_CEILINGWPOTLIGHTS001_D"), 0xFDB4_7645);
    }
    #[test]
    fn replace_suffix() {
        let mut low: Vec<u32> = TABLE.iter().map(|t| t & 0xFF).collect();
        low.sort();
        low.dedup();
        assert_eq!(low.len(), 256);
        // Characters: Wei_Head.perm.bin BE8A62D8 -> Wei_Head_TS00.perm.bin A2834B76 [N archive uids]
        assert_eq!(hash32_replace_suffix(0xBE8A_62D8, ".PERM.BIN", "_TS00.PERM.BIN"), 0xA283_4B76);
        assert_eq!(hash32_replace_suffix(0x41C9_07C9, ".PERM.BIN", "_TS02.PERM.BIN"), 0xAE28_E713);
    }
}
