//! qChunk streams: the payload of every BIG entry (and of `.bix`, `reflection.rdb`, ...).
//!
//! [N] Chunk header = `u32 uid, u32 chunk_size, u32 data_size, u32 data_offset`; the next chunk
//! starts `16 + chunk_size` bytes later. Evidence: decoded-entry walks end exactly at the stream
//! end (GameHD2 entry 0x8779C72D: 618 chunks, 0x196030 bytes); `sddump verify` checks all.
//! [I] Resource chunks carry a resource header: name uid at payload +0x18, a 36-byte name at
//! payload +0x34. Seen on texture and index chunks so far.

#[derive(Debug, Clone, Copy)]
pub struct Chunk<'a> {
    pub offset: usize,
    pub uid: u32,
    pub chunk_size: u32,
    pub data_size: u32,
    pub data_offset: u32,
    /// Everything after the 16-byte header, `chunk_size` bytes.
    pub body: &'a [u8],
}

impl<'a> Chunk<'a> {
    /// The resource payload: `body + data_offset` [N] (alignment padding precedes it; matches
    /// TheoryEngine `qChunk::GetData`). uid 0 chunks are padding to 0x1000 boundaries.
    pub fn data(&self) -> &'a [u8] {
        self.body.get(self.data_offset as usize..).unwrap_or(&[])
    }
    pub fn is_padding(&self) -> bool {
        self.uid == 0
    }
    /// Name of a resource chunk, if the payload looks like a resource header.
    pub fn resource_name(&self) -> Option<&'a str> {
        let raw = self.data().get(0x34..0x34 + 36)?;
        let end = raw.iter().position(|&c| c == 0).unwrap_or(raw.len());
        let s = std::str::from_utf8(&raw[..end]).ok()?;
        (!s.is_empty() && s.bytes().all(|c| (0x20..0x7F).contains(&c))).then_some(s)
    }
    pub fn resource_uid(&self) -> Option<u32> {
        self.data().get(0x18..0x1C).map(|b| u32::from_le_bytes(b.try_into().unwrap()))
    }
}

#[derive(Debug)]
pub struct WalkError {
    pub offset: usize,
    pub reason: &'static str,
}

/// Iterate the chunks of a stream. Trailing all-zero padding ends the walk; anything else
/// that does not fit is an error, never silently skipped.
pub fn walk(stream: &[u8]) -> Result<Vec<Chunk<'_>>, WalkError> {
    let mut out = Vec::new();
    let mut o = 0usize;
    while o + 16 <= stream.len() {
        let r = |k: usize| u32::from_le_bytes(stream[o + k..o + k + 4].try_into().unwrap());
        let (uid, chunk_size, data_size, data_offset) = (r(0), r(4), r(8), r(12));
        if uid == 0 && chunk_size == 0 {
            if stream[o..].iter().all(|&c| c == 0) {
                return Ok(out);
            }
            return Err(WalkError { offset: o, reason: "zero header followed by data" });
        }
        // Sanity rule [I], checked over every chunk by `sddump verify`: the payload offset lies
        // inside the chunk and data_size <= chunk_size + 0x10 (padding chunks have exactly
        // +0x10). Rejects text that merely looks like a header (Global DE8DF673).
        // (An earlier rule `data_offset + data_size <= chunk_size` was falsified by 4,270 real
        // chunks: aligned payloads and padding chunks.) Padding chunks (uid 0) are exempt: their
        // data fields are filler (seen: cs 8 / ds 0x18 / do 0x10, and cs 8 / ds,do 0xFFFFFFFF).
        if uid != 0 && (data_offset > chunk_size || data_size as u64 > chunk_size as u64 + 0x10) {
            return Err(WalkError { offset: o, reason: "data range exceeds chunk" });
        }
        let end = o + 16 + chunk_size as usize;
        if end > stream.len() {
            return Err(WalkError { offset: o, reason: "chunk overruns stream" });
        }
        out.push(Chunk { offset: o, uid, chunk_size, data_size, data_offset, body: &stream[o + 16..end] });
        o = end;
    }
    if o < stream.len() && !stream[o..].iter().all(|&c| c == 0) {
        return Err(WalkError { offset: o, reason: "trailing non-zero bytes" });
    }
    Ok(out)
}
