//! Index of every resource uid in the stock archives, for the additive rule on *resources*
//! (sdpack's `stock_uids` covers archive entry uids only). Every entry of every stock archive is
//! read, chunk-walked and each resource chunk contributes (chunk type uid, name uid @+0x18);
//! Texture chunks also contribute their TextureData file uid (@+0xB0) under the pseudo type
//! `TEXTURE_FILE`. The scan takes a few minutes, so it is cached in the target dir, keyed by the
//! sizes + mtimes of the stock .bix/.big files.

use sd_data::bigfile::{BigFile, ARCHIVES};
use sd_data::chunk;
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};

pub const TEXTURE_FILE: u32 = 0xFFFF_0001;
const CHUNK_TEXTURE: u32 = 0xCDBF_A090;
const CHUNK_TEXTURE_DATA: u32 = 0x5E73_CDD7;

pub struct StockResources {
    /// chunk type uid -> set of name uids
    pub by_type: HashMap<u32, HashSet<u32>>,
    /// name uid -> (chunk type, archive) for messages
    pub any: HashMap<u32, (u32, &'static str)>,
}

fn key(game: &Path) -> String {
    let mut k = String::from("sdpack-stockres-v1\n");
    for a in ARCHIVES {
        for ext in ["bix", "big"] {
            let p = game.join(format!("{a}.{ext}"));
            if let Ok(m) = std::fs::metadata(&p) {
                let t = m.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map(|d| d.as_secs()).unwrap_or(0);
                k.push_str(&format!("{a}.{ext} {} {t}\n", m.len()));
            }
        }
    }
    k
}

fn cache_path() -> PathBuf {
    // next to the executable's target dir (D:\...\sdmod\target), never in the game install
    // the cargo target dir (first ancestor named "target"), never the game install
    let exe = std::env::current_exe().unwrap_or_default();
    let dir = exe.ancestors().find(|a| a.file_name().is_some_and(|n| n == "target")).map(Path::to_path_buf).unwrap_or_else(|| exe.parent().unwrap_or(Path::new(".")).to_path_buf());
    dir.join("stock_resource_uids.v1.bin")
}

fn scan_archive(game: &Path, arc: &'static str) -> Vec<(u32, u32)> {
    let Ok(b) = BigFile::open(game.join(arc)) else {
        eprintln!("warning: stock archive {arc} not readable");
        return Vec::new();
    };
    let mut out = Vec::new();
    for e in &b.entries {
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in cs {
            if c.uid == 0 || c.uid == CHUNK_TEXTURE_DATA {
                continue;
            }
            let p = c.data();
            if p.len() < 0x58 {
                continue;
            }
            out.push((c.uid, u32::from_le_bytes(p[0x18..0x1C].try_into().unwrap())));
            if c.uid == CHUNK_TEXTURE && p.len() >= 0xB4 {
                out.push((TEXTURE_FILE, u32::from_le_bytes(p[0xB0..0xB4].try_into().unwrap())));
            }
        }
    }
    out
}

pub fn load(game: &Path) -> Result<StockResources, String> {
    let k = key(game);
    if k.lines().count() < 3 {
        return Err(format!("no stock archives in {}", game.display()));
    }
    let cp = cache_path();
    let mut pairs: Vec<(u32, u32, u8)> = Vec::new();
    let mut ok = false;
    if let Ok(d) = std::fs::read(&cp) {
        if let Some(rest) = d.strip_prefix(k.as_bytes()) {
            for r in rest.chunks_exact(9) {
                pairs.push((u32::from_le_bytes(r[0..4].try_into().unwrap()), u32::from_le_bytes(r[4..8].try_into().unwrap()), r[8]));
            }
            ok = !pairs.is_empty();
        }
    }
    if !ok {
        eprintln!("scanning stock resource uids in {} (one-time, cached in {}) ...", game.display(), cp.display());
        let t0 = std::time::Instant::now();
        let res: Vec<Vec<(u32, u32)>> = std::thread::scope(|s| {
            let hs: Vec<_> = ARCHIVES.iter().map(|&a| s.spawn(move || scan_archive(game, a))).collect();
            hs.into_iter().map(|h| h.join().unwrap_or_default()).collect()
        });
        for (ai, v) in res.into_iter().enumerate() {
            let mut seen = HashSet::new();
            for (t, u) in v {
                if seen.insert((t, u)) {
                    pairs.push((t, u, ai as u8));
                }
            }
        }
        let mut buf = k.into_bytes();
        for (t, u, a) in &pairs {
            buf.extend(t.to_le_bytes());
            buf.extend(u.to_le_bytes());
            buf.push(*a);
        }
        let _ = std::fs::write(&cp, buf);
        eprintln!("  {} resource uids in {:.0?}", pairs.len(), t0.elapsed());
    }
    let mut by_type: HashMap<u32, HashSet<u32>> = HashMap::new();
    let mut any = HashMap::new();
    for (t, u, a) in pairs {
        by_type.entry(t).or_default().insert(u);
        any.entry(u).or_insert((t, ARCHIVES.get(a as usize).copied().unwrap_or("?")));
    }
    Ok(StockResources { by_type, any })
}

impl StockResources {
    /// Clash of a new resource with any stock resource of the same chunk type (hard error)
    /// or of another type (reported separately).
    pub fn check(&self, chunk_type: u32, uid: u32) -> (bool, Option<(u32, &'static str)>) {
        let same = self.by_type.get(&chunk_type).is_some_and(|s| s.contains(&uid));
        (same, self.any.get(&uid).copied())
    }
}
