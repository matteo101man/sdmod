//! RigResource (chunk 0x1418DD74): UFG wrapper around a Havok hkaSkeleton packfile.
//! [N] BasicMale (Characters `Data\Characters_New\CharacterRigs.bin`): property-set symbol
//! @0x58, Havok image size u32 @0x5C, packfile at payload +0x110 (= align16(sizeof(RigResource))
//! per TheoryEngine `GetHavokMemImagedData`). Runtime pointers are null on disk; the UFG tables
//! (bone guids, model/collision maps, inverse model-space matrices) follow the Havok image [I].

use crate::chunk::Chunk;
use crate::havok::{Packfile, Skeleton};

pub const CHUNK_RIG: u32 = 0x1418_DD74;
pub const CHUNK_BONE_PALETTE: u32 = 0x9824_56DB;

/// BonePalette (chunk 0x982456DB): maps a skinned mesh's blend indices to bones by name.
/// [N] bytes (CharactersHD WEI_HEAD_SDHD_SKIN_HEAD.BonePalette): count u32 @0x5C, qOffset64
/// @0x60 -> count x char[64] bone names, qOffset64 @0x68 -> count x u32 uids
/// (= hash32_upper(name), checked: "Bip01 Head" -> 0x22C14F2A), @0x70 a second identical uid
/// table [I: purpose], u8 remap table @0x80 (identity seen).
#[derive(Debug, Clone)]
pub struct BonePalette {
    pub name: String,
    pub name_uid: u32,
    pub bones: Vec<(String, u32)>,
}

impl BonePalette {
    pub fn parse(c: &Chunk) -> Option<BonePalette> {
        if c.uid != CHUNK_BONE_PALETTE {
            return None;
        }
        let p = c.data();
        let r32 = |o: usize| p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()));
        let rel = |o: usize| {
            let v = i64::from_le_bytes(p.get(o..o + 8)?.try_into().unwrap());
            usize::try_from(o as i64 + v).ok()
        };
        let n = r32(0x5C)? as usize;
        let names = rel(0x60)?;
        let uids = rel(0x68)?;
        let mut bones = Vec::with_capacity(n);
        for i in 0..n {
            let raw = p.get(names + i * 64..names + i * 64 + 64)?;
            let e = raw.iter().position(|&b| b == 0).unwrap_or(64);
            bones.push((String::from_utf8_lossy(&raw[..e]).into_owned(), r32(uids + i * 4)?));
        }
        Some(BonePalette { name: c.resource_name().unwrap_or("").to_string(), name_uid: c.resource_uid().unwrap_or(0), bones })
    }
}
pub const HAVOK_OFFSET: usize = 0x110;

#[derive(Debug, Clone)]
pub struct Rig {
    pub name: String,
    pub name_uid: u32,
    pub property_set: u32,
    pub havok_size: u32,
    pub skeleton: Skeleton,
}

impl Rig {
    pub fn parse(c: &Chunk) -> Result<Option<Rig>, String> {
        if c.uid != CHUNK_RIG {
            return Ok(None);
        }
        let p = c.data();
        let ps = u32::from_le_bytes(p.get(0x58..0x5C).ok_or("short rig")?.try_into().unwrap());
        let hs = u32::from_le_bytes(p.get(0x5C..0x60).ok_or("short rig")?.try_into().unwrap());
        let img = p.get(HAVOK_OFFSET..HAVOK_OFFSET + hs as usize).ok_or("havok image past chunk")?;
        let pf = Packfile::parse(img)?;
        let obj = pf.find_objects("hkaSkeleton").next().ok_or("no hkaSkeleton object")?;
        let skeleton = Skeleton::read(&pf, obj)?;
        Ok(Some(Rig {
            name: c.resource_name().unwrap_or("").to_string(),
            name_uid: c.resource_uid().unwrap_or(0),
            property_set: ps,
            havok_size: hs,
            skeleton,
        }))
    }
}
