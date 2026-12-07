//! AnimationResource (chunk 0x8ACF9964): UFG wrapper around a Havok 2013.2 packfile holding
//! the clip (hkaAnimation subclass) and its binding.
//! Packfile position: found by magic at a 16-aligned payload offset (SDmodding
//! AnimationResource2HKX implies chunk +0x80 = payload +0x70) [checked by `sddump anims`].

use crate::chunk::Chunk;
use crate::havok::{MAGIC, Packfile};

pub const CHUNK_ANIMATION: u32 = 0x8ACF_9964;

/// Payload offset of the embedded packfile, if present.
pub fn packfile_offset(c: &Chunk) -> Option<usize> {
    let p = c.data();
    let m: Vec<u8> = MAGIC.iter().flat_map(|v| v.to_le_bytes()).collect();
    (0x58..p.len().saturating_sub(8)).step_by(4).find(|&o| p[o..o + 8] == m[..])
}

pub struct AnimRes<'a> {
    pub name: String,
    pub name_uid: u32,
    pub offset: usize,
    pub pf: Packfile<'a>,
}

impl<'a> AnimRes<'a> {
    pub fn parse(c: &Chunk<'a>) -> Result<Option<AnimRes<'a>>, String> {
        if c.uid != CHUNK_ANIMATION {
            return Ok(None);
        }
        let off = packfile_offset(c).ok_or("no packfile magic")?;
        let pf = Packfile::parse(&c.data()[off..])?;
        Ok(Some(AnimRes { name: c.resource_name().unwrap_or("").to_string(), name_uid: c.resource_uid().unwrap_or(0), offset: off, pf }))
    }
}
