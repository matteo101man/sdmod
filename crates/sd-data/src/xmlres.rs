//! XMLFileResource (chunk 0x24D0C3A0): a QCMP-compressed XML text.
//! [N] payload: u32 uncompressed size @0x58, u32 compressed size @0x5C, QCMP block @0x68
//! (data\global\act\actionrequestenum.xml: 0x4DD9 / 0x116E). Uncompressed resources (no QCMP
//! magic) store the text directly at @0x68.

use crate::chunk::Chunk;
use crate::qcmp;

pub const CHUNK_XML: u32 = 0x24D0_C3A0;

pub fn parse(c: &Chunk) -> Option<Result<(String, String), String>> {
    if c.uid != CHUNK_XML {
        return None;
    }
    let name = c.resource_name().unwrap_or("").to_string();
    let p = c.data();
    let body = p.get(0x68..)?;
    let text = if qcmp::is_qcmp(body) {
        match qcmp::decode(body) {
            Ok((_, out)) => out,
            Err(e) => return Some(Err(format!("{name}: {e}"))),
        }
    } else {
        body.to_vec()
    };
    let end = text.iter().position(|&b| b == 0).unwrap_or(text.len());
    Some(Ok((name, String::from_utf8_lossy(&text[..end]).into_owned())))
}
