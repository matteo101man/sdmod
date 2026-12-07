//! BIG/BIX archives.
//!
//! The `.bix` file is one qChunk holding a `BIGFileIndex` resource. Layout (offsets from the
//! chunk payload; cross-checked between our byte probes and SDmodding TheoryEngine
//! `streamer/bigfile.hh`):
//! * +0x34  char[36] resource name           [N] bytes
//! * +0x58  s64 sort key                     [I] (runtime-filled, 0xFFFF.. on disk)
//! * +0x60  u32 entry count                  [N] bytes (= (len-0xC0)/24 for all 11 archives)
//! * +0x68  qOffset64 entries (self-relative) [N] bytes (0x78 + 0x48 = 0xC0)
//! * +0x84  char[32] big file name           [N] bytes
//!
//! Entry (24 bytes, sorted by uid for binary search) [N]:
//! `uid, offset_div_4, load_offset, compressed_size, compressed_extra, uncompressed_size`.
//! The data is at `offset_div_4 * 4`. If compressed, a QCMP block starts `load_offset & 0xFFF`
//! bytes further on. `compressed_size == 0` or `== uncompressed_size` means stored raw.
//! The uid is `hash32_upper(path)` with `\` separators (lead from TheoryEngine, see `lookup`).

use crate::{chunk, hash, qcmp};
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Entry {
    pub uid: u32,
    pub offset_div_4: u32,
    pub load_offset: u32,
    pub compressed_size: u32,
    pub compressed_extra: u32,
    pub uncompressed_size: u32,
}

impl Entry {
    pub fn file_offset(&self) -> u64 {
        self.offset_div_4 as u64 * 4
    }
    pub fn is_compressed(&self) -> bool {
        self.compressed_size != 0 && self.compressed_size != self.uncompressed_size
    }
    pub fn data_offset(&self) -> u32 {
        self.load_offset & 0xFFF
    }
}

pub struct BigFile {
    pub name: String,
    pub big_path: PathBuf,
    pub entries: Vec<Entry>,
    file: Mutex<File>,
}

#[derive(Debug)]
pub enum Error {
    Io(io::Error),
    Format(String),
    Qcmp(qcmp::Error),
}
impl From<io::Error> for Error {
    fn from(e: io::Error) -> Self {
        Error::Io(e)
    }
}
impl From<qcmp::Error> for Error {
    fn from(e: qcmp::Error) -> Self {
        Error::Qcmp(e)
    }
}
impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for Error {}

fn rd32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}

/// Parse a `.bix` buffer into (archive name, entries).
pub fn parse_index(bix: &[u8]) -> Result<(String, Vec<Entry>), Error> {
    let chunks = chunk::walk(bix).map_err(|e| Error::Format(format!("bix chunk walk: {e:?}")))?;
    let c = chunks.first().ok_or_else(|| Error::Format("empty bix".into()))?;
    let p = c.body;
    if p.len() < 0xA4 {
        return Err(Error::Format("bix too short".into()));
    }
    let count = rd32(p, 0x60) as usize;
    let rel = i64::from_le_bytes(p[0x68..0x70].try_into().unwrap());
    let start = (0x68i64 + rel) as usize;
    let end = start + count * 24;
    if end > p.len() {
        return Err(Error::Format(format!("entry table {start:#x}+{count}*24 overruns {:#x}", p.len())));
    }
    let raw = &p[0x84..0x84 + 32];
    let name = String::from_utf8_lossy(&raw[..raw.iter().position(|&c| c == 0).unwrap_or(32)]).into_owned();
    let entries = (0..count)
        .map(|i| {
            let o = start + i * 24;
            Entry {
                uid: rd32(p, o),
                offset_div_4: rd32(p, o + 4),
                load_offset: rd32(p, o + 8),
                compressed_size: rd32(p, o + 12),
                compressed_extra: rd32(p, o + 16),
                uncompressed_size: rd32(p, o + 20),
            }
        })
        .collect();
    Ok((name, entries))
}

impl BigFile {
    /// Open `<stem>.bix` + `<stem>.big`. `stem` may be given with either extension or none.
    pub fn open(path: impl AsRef<Path>) -> Result<Self, Error> {
        let stem = path.as_ref().with_extension("");
        let bix = std::fs::read(stem.with_extension("bix"))?;
        let (name, entries) = parse_index(&bix)?;
        let big_path = stem.with_extension("big");
        let file = Mutex::new(File::open(&big_path)?);
        Ok(BigFile { name, big_path, entries, file })
    }

    pub fn find(&self, uid: u32) -> Option<&Entry> {
        self.entries.binary_search_by_key(&uid, |e| e.uid).ok().map(|i| &self.entries[i])
    }

    /// Look up by path the way the game does: strip leading `.`/`/`/`\`, use `\`, hash upper.
    pub fn lookup(&self, path: &str) -> Option<&Entry> {
        self.find(path_uid(path))
    }

    /// Read and (if needed) decompress one entry.
    pub fn read(&self, e: &Entry) -> Result<Vec<u8>, Error> {
        let mut f = self.file.lock().unwrap();
        if e.uncompressed_size == 0 {
            return Ok(Vec::new());
        }
        if !e.is_compressed() {
            let mut buf = vec![0u8; e.uncompressed_size as usize];
            f.seek(SeekFrom::Start(e.file_offset()))?;
            f.read_exact(&mut buf)?;
            return Ok(buf);
        }
        let mut buf = vec![0u8; e.compressed_size as usize];
        f.seek(SeekFrom::Start(e.file_offset() + e.data_offset() as u64))?;
        f.read_exact(&mut buf)?;
        drop(f);
        let (_, out) = qcmp::decode(&buf)?;
        if out.len() != e.uncompressed_size as usize {
            return Err(Error::Format(format!("{:08X}: decoded {} != index {}", e.uid, out.len(), e.uncompressed_size)));
        }
        Ok(out)
    }
}

pub fn path_uid(path: &str) -> u32 {
    let p = path.trim_start_matches(['.', '/', '\\']).replace('/', "\\");
    hash::hash32_upper(&p)
}

/// The archives of a Sleeping Dogs DE install, in the order the exe names them.
pub const ARCHIVES: &[&str] = &[
    "Global", "Game", "GameHD", "GameHD2", "Characters", "CharactersHD", "Animation", "AnimationNIS", "UI",
    "Vehicles", "PrefabData",
];
