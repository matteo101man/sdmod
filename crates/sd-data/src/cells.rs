//! World sections ("cells") and their spatial index, for streaming the open city.
//!
//! How the city is organised [N unless tagged]:
//! * Region file Game 1B5B5803 (resource name "World") holds the SectionLayout (chunk
//!   0x3E50F7D5), the ZoneLayout (0x43FF83A9), the BSP (0x4F05B59A), the RoadNetwork and 86
//!   small SceneryGroups. SectionLayout payload: u32 @0x58 = section count (710), qOffset64
//!   @0x60 -> name table (0x30 B each: u32 uid = hash32(name) (Cell_637 -> 11BB4138, same uid as
//!   the cell's LightGroup / SectionEffects resources), u16 @+4, u16 @+6 [I: per-section
//!   counts/indices], u32 @+8 = own index, char[32] name @+0x10); u32 @0x68 = record count (710),
//!   qOffset64 @0x70 -> 0x60-byte records (uid @0, qOffsets to u16 section-index lists [I: the
//!   load/visibility neighbour lists, not decoded]); u32 @0x78 = layer count (9), qOffset64 @0x80
//!   -> layers (0x30 B: index @0, uid = hash32_upper(name) @4, name @0x10: Base, Night,
//!   Festival, NewYear, Ghost, ..., PopStar); u32 @0x88 (14) / qOffset64 @0x90 -> 14 qOffsets;
//!   from @0xA0 2D points + unit normals (x, y, nx, ny) [I: section boundary polygons].
//!   Section names: "HK" (the world root, index 0), 633 Cell_<n>, and 76 interiors / mission
//!   variants (NP_Dojo, CT_Karaoke_01, NP_NightMarket_01__Ghost, ...).
//! * Every section ships as two near-identical self-contained files in Game (1420 files =
//!   710 x 2; e.g. Cell_637 = 0586B568 / C4543FB2), each with SectionEffects (0x89A7BDF7),
//!   LightGroup, CoverCorners, AISidewalk, ImposterGroup, UIMinimapTile and, where present,
//!   SceneryGroup + models, CollisionMeshBundle + instances, hkaiNavMesh, Parkour. The exe
//!   builds section paths as `Data\World\%s\Section\%s\%s\%sSTD|LOD|XXX.perm.bin` [N strings];
//!   which copy is STD vs XXX is not resolved, the larger copy is used [I].
//! * 469 further files carry only a SceneryGroup with the section's name (no SectionEffects):
//!   the LOD file (e.g. 2D0F0D87 = CELL_637 with the merged model "CELL_637" + "CELL_637_CN")
//!   [I: LOD by content].
//! * The SceneryGroup AABB (@0x90) of a section is NOT a footprint: it includes far-reaching
//!   terrain/shoreline chops (CELL_637 spans 870 m). The streaming footprint ("core") is the
//!   10th-90th percentile box of the placement translations padded by 10 m [I], else the
//!   navmesh vertex bounds, else the light positions.
//! * No TerrainData chunk (0xC462DD28) exists anywhere in the install (chunk survey of all
//!   754k chunks): terrain is ordinary model geometry (TRN_*/LTC_*_CHOP) + collision in cells.

use crate::bigfile::BigFile;
use crate::chunk::{self, Chunk};
use crate::scenery::SceneryGroup;
use std::collections::HashMap;
use std::path::Path;

pub const CHUNK_SECTION_LAYOUT: u32 = 0x3E50_F7D5;
pub const CHUNK_ZONE_LAYOUT: u32 = 0x43FF_83A9;
pub const CHUNK_SECTION_EFFECTS: u32 = 0x89A7_BDF7;
pub const CHUNK_LIGHT_GROUP: u32 = 0x7480_E00F;
pub const CHUNK_NAVMESH: u32 = 0xDD3C_7B19;
pub const CHUNK_COLLISION_BUNDLE: u32 = 0xBD22_6A08;

fn u16a(p: &[u8], o: usize) -> Option<u16> {
    p.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]))
}
fn u32a(p: &[u8], o: usize) -> Option<u32> {
    p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()))
}
fn f32a(p: &[u8], o: usize) -> Option<f32> {
    u32a(p, o).map(f32::from_bits)
}
fn rel(p: &[u8], o: usize) -> Option<usize> {
    let v = i64::from_le_bytes(p.get(o..o + 8)?.try_into().unwrap());
    (v != 0).then(|| (o as i64 + v) as usize).filter(|&x| x < p.len())
}
fn cstr(p: &[u8], o: usize, n: usize) -> String {
    let b = p.get(o..(o + n).min(p.len())).unwrap_or(&[]);
    let e = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..e]).into_owned()
}

#[derive(Debug, Clone)]
pub struct SectionEntry {
    pub uid: u32,
    pub a: u16,
    pub b: u16,
    pub index: u32,
    pub name: String,
}

#[derive(Debug, Clone)]
pub struct SectionLayout {
    /// world name (section 0, "HK")
    pub world: String,
    pub sections: Vec<SectionEntry>,
    /// (index, uid, name)
    pub layers: Vec<(u32, u32, String)>,
    pub records: usize,
}

impl SectionLayout {
    pub fn parse(c: &Chunk) -> Option<SectionLayout> {
        if c.uid != CHUNK_SECTION_LAYOUT {
            return None;
        }
        let p = c.data();
        let n = u32a(p, 0x58)? as usize;
        let names = rel(p, 0x60)?;
        let mut sections = Vec::with_capacity(n);
        for i in 0..n {
            let o = names + i * 0x30;
            if o + 0x30 > p.len() {
                return None;
            }
            sections.push(SectionEntry { uid: u32a(p, o)?, a: u16a(p, o + 4)?, b: u16a(p, o + 6)?, index: u32a(p, o + 8)?, name: cstr(p, o + 0x10, 0x20) });
        }
        let mut layers = Vec::new();
        if let (Some(nl), Some(lb)) = (u32a(p, 0x78), rel(p, 0x80)) {
            for i in 0..nl as usize {
                let o = lb + i * 0x30;
                if o + 0x30 > p.len() {
                    break;
                }
                layers.push((u32a(p, o)?, u32a(p, o + 4)?, cstr(p, o + 0x10, 0x20)));
            }
        }
        Some(SectionLayout { world: sections.first().map(|s| s.name.clone()).unwrap_or_default(), sections, layers, records: u32a(p, 0x68)? as usize })
    }
}

/// What one section / LOD file contains (bounds in game space, Z up).
#[derive(Debug, Clone, Default)]
pub struct FileSummary {
    /// SectionEffects resource name (section files only)
    pub section: Option<String>,
    /// SceneryGroups: (name, aabb min, aabb max, placements)
    pub groups: Vec<(String, [f32; 3], [f32; 3], usize)>,
    /// robust placement bounds (10th-90th percentile, padded 10 m in XY)
    pub placements: Option<([f32; 3], [f32; 3])>,
    pub navmesh: Option<([f32; 3], [f32; 3])>,
    pub lights: Vec<[f32; 3]>,
    pub collision: bool,
}

fn robust(pts: &[[f32; 3]], pad: f32) -> Option<([f32; 3], [f32; 3])> {
    if pts.is_empty() {
        return None;
    }
    let mut lo = [0f32; 3];
    let mut hi = [0f32; 3];
    for a in 0..3 {
        let mut v: Vec<f32> = pts.iter().map(|p| p[a]).filter(|x| x.is_finite()).collect();
        if v.is_empty() {
            return None;
        }
        v.sort_by(|x, y| x.partial_cmp(y).unwrap());
        let k = if v.len() >= 10 { v.len() / 10 } else { 0 };
        lo[a] = v[k];
        hi[a] = v[v.len() - 1 - k];
    }
    for a in 0..2 {
        lo[a] -= pad;
        hi[a] += pad;
    }
    Some((lo, hi))
}

/// Light positions of a LightGroup chunk (layout in sd-viewer world.rs / MODLOG).
pub fn light_positions(c: &Chunk) -> Vec<[f32; 3]> {
    let p = c.data();
    let mut out = Vec::new();
    let (Some(n), Some(base)) = (u32a(p, 0x98), p.get(0x58..0x60).map(|b| i64::from_le_bytes(b.try_into().unwrap()))) else { return out };
    if base <= 0 {
        return out;
    }
    let r0 = 0x58 + base as usize;
    for i in 0..n as usize {
        let r = r0 + i * 0xA0;
        if r + 0xA0 > p.len() {
            break;
        }
        let pos = [f32a(p, r + 0x30).unwrap_or(f32::NAN), f32a(p, r + 0x34).unwrap_or(f32::NAN), f32a(p, r + 0x38).unwrap_or(f32::NAN)];
        if pos.iter().all(|x| x.is_finite()) {
            out.push(pos);
        }
    }
    out
}

/// The hkaiNavMesh of a cell chunk (Havok packfile somewhere in the payload), if any.
pub fn navmesh_of(c: &Chunk) -> Option<crate::navmesh::NavMesh> {
    let p = c.data();
    let m = p.windows(4).position(|x| x == [0x57, 0xE0, 0xE0, 0x57])?;
    let pf = crate::havok::Packfile::parse(&p[m..]).ok()?;
    let o = pf.find_objects("hkaiNavMesh").next()?;
    crate::navmesh::NavMesh::read(&pf, o).ok()
}

pub fn summarize(data: &[u8]) -> Result<FileSummary, String> {
    let cs = chunk::walk(data).map_err(|e| format!("chunk walk @{:#x}: {}", e.offset, e.reason))?;
    let mut s = FileSummary::default();
    let mut ts: Vec<[f32; 3]> = Vec::new();
    for c in &cs {
        match c.uid {
            CHUNK_SECTION_EFFECTS => s.section = c.resource_name().map(str::to_string),
            CHUNK_COLLISION_BUNDLE => s.collision = true,
            CHUNK_LIGHT_GROUP => s.lights.extend(light_positions(c)),
            CHUNK_NAVMESH => {
                if let Some(nm) = navmesh_of(c) {
                    let fin: Vec<[f32; 3]> = nm.vertices.iter().copied().filter(|v| v.iter().all(|x| x.is_finite())).collect();
                    if !fin.is_empty() {
                        let mut lo = [f32::MAX; 3];
                        let mut hi = [f32::MIN; 3];
                        for v in &fin {
                            for a in 0..3 {
                                lo[a] = lo[a].min(v[a]);
                                hi[a] = hi[a].max(v[a]);
                            }
                        }
                        s.navmesh = Some(match s.navmesh {
                            Some((l, h)) => ([l[0].min(lo[0]), l[1].min(lo[1]), l[2].min(lo[2])], [h[0].max(hi[0]), h[1].max(hi[1]), h[2].max(hi[2])]),
                            None => (lo, hi),
                        });
                    }
                }
            }
            _ => {
                if let Some(g) = SceneryGroup::parse(c) {
                    let mut n = 0;
                    for nd in g.nodes.iter().skip(1) {
                        if nd.model_uid != 0 {
                            ts.push([nd.matrix[12], nd.matrix[13], nd.matrix[14]]);
                            n += 1;
                        }
                    }
                    s.groups.push((g.name.clone(), g.aabb_min, g.aabb_max, n));
                }
            }
        }
    }
    s.placements = robust(&ts, 10.0);
    Ok(s)
}

/// One row of the cell index.
#[derive(Debug, Clone)]
pub struct CellInfo {
    /// section name as in the SectionLayout (Cell_637, NP_Dojo, HK)
    pub name: String,
    pub uid: u32,
    /// the section file (largest copy) and the LOD file, as (archive, file uid)
    pub std: Option<(String, u32)>,
    pub lod: Option<(String, u32)>,
    /// streaming footprint (game space) and where it came from (placements/navmesh/lights/none)
    pub min: [f32; 3],
    pub max: [f32; 3],
    pub source: String,
    /// authored SceneryGroup AABB union (may reach far beyond the footprint)
    pub aabb_min: [f32; 3],
    pub aabb_max: [f32; 3],
    pub placements: usize,
    pub collision: bool,
    pub navmesh: bool,
    pub lights: usize,
    /// world root section (index 0, "HK": water plane, ocean, far props) [I: always loaded]
    pub global: bool,
}

impl CellInfo {
    pub const HEADER: &'static str = "#name\tuid\tstd\tlod\tmin\tmax\tsource\taabb_min\taabb_max\tplacements\tcollision\tnavmesh\tlights\tglobal";

    pub fn has_bounds(&self) -> bool {
        self.source != "none"
    }

    /// 2D distance from (x, y) to the footprint (0 inside).
    pub fn distance_2d(&self, x: f32, y: f32) -> f32 {
        let dx = (self.min[0] - x).max(0.0).max(x - self.max[0]);
        let dy = (self.min[1] - y).max(0.0).max(y - self.max[1]);
        (dx * dx + dy * dy).sqrt()
    }

    pub fn to_tsv(&self) -> String {
        let loc = |l: &Option<(String, u32)>| l.as_ref().map(|(a, u)| format!("{a}:{u:08X}")).unwrap_or_else(|| "-".into());
        let v = |p: &[f32; 3]| format!("{:.2},{:.2},{:.2}", p[0], p[1], p[2]);
        format!(
            "{}\t{:08X}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
            self.name,
            self.uid,
            loc(&self.std),
            loc(&self.lod),
            v(&self.min),
            v(&self.max),
            self.source,
            v(&self.aabb_min),
            v(&self.aabb_max),
            self.placements,
            self.collision as u8,
            self.navmesh as u8,
            self.lights,
            self.global as u8
        )
    }

    pub fn from_tsv(l: &str) -> Option<CellInfo> {
        if l.starts_with('#') {
            return None;
        }
        let f: Vec<&str> = l.split('\t').collect();
        if f.len() < 14 {
            return None;
        }
        let loc = |s: &str| -> Option<(String, u32)> {
            let (a, u) = s.split_once(':')?;
            Some((a.to_string(), u32::from_str_radix(u, 16).ok()?))
        };
        let v = |s: &str| -> Option<[f32; 3]> {
            let x: Vec<f32> = s.split(',').filter_map(|t| t.parse().ok()).collect();
            (x.len() == 3).then(|| [x[0], x[1], x[2]])
        };
        Some(CellInfo {
            name: f[0].to_string(),
            uid: u32::from_str_radix(f[1], 16).ok()?,
            std: loc(f[2]),
            lod: loc(f[3]),
            min: v(f[4])?,
            max: v(f[5])?,
            source: f[6].to_string(),
            aabb_min: v(f[7])?,
            aabb_max: v(f[8])?,
            placements: f[9].parse().ok()?,
            collision: f[10] == "1",
            navmesh: f[11] == "1",
            lights: f[12].parse().ok()?,
            global: f[13].trim() == "1",
        })
    }
}

pub fn read_index(path: impl AsRef<Path>) -> Option<Vec<CellInfo>> {
    let s = std::fs::read_to_string(path).ok()?;
    let v: Vec<CellInfo> = s.lines().filter_map(CellInfo::from_tsv).collect();
    (!v.is_empty()).then_some(v)
}

pub fn write_index(path: impl AsRef<Path>, cells: &[CellInfo]) -> std::io::Result<()> {
    let mut s = String::from(CellInfo::HEADER);
    s.push('\n');
    for c in cells {
        s.push_str(&c.to_tsv());
        s.push('\n');
    }
    if let Some(p) = path.as_ref().parent() {
        let _ = std::fs::create_dir_all(p);
    }
    std::fs::write(path, s)
}

/// Build the cell index from the install + `cache/names.tsv` (type, uid, archive, file, name).
/// Sections = files of the Game archive with a SectionEffects resource (grouped by its name);
/// LOD files = Game files with a SceneryGroup but no SectionEffects (keyed by group name).
/// Ordered by the SectionLayout when it is found. Summaries run on `threads` workers.
pub fn build_index(game: &Path, names_tsv: &str, threads: usize) -> Result<(Vec<CellInfo>, Option<SectionLayout>), String> {
    const ARC: &str = "Game";
    let big = BigFile::open(game.join(ARC)).map_err(|e| format!("{ARC}: {e:?}"))?;
    let size = |u: u32| big.find(u).map(|e| e.uncompressed_size).unwrap_or(0);
    let mut sec_files: HashMap<String, (String, Vec<u32>)> = HashMap::new();
    let mut scen_files: HashMap<u32, Vec<String>> = HashMap::new();
    let mut layout_file = None;
    for l in names_tsv.lines() {
        let f: Vec<&str> = l.split('\t').collect();
        if f.len() < 5 || f[2] != ARC {
            continue;
        }
        let Ok(file) = u32::from_str_radix(f[3], 16) else { continue };
        match f[0] {
            "89A7BDF7" => {
                let e = sec_files.entry(f[4].to_ascii_uppercase()).or_insert_with(|| (f[4].to_string(), vec![]));
                if !e.1.contains(&file) {
                    e.1.push(file);
                }
            }
            "7480E00B" => scen_files.entry(file).or_default().push(f[4].to_ascii_uppercase()),
            "3E50F7D5" => layout_file = Some(file),
            _ => {}
        }
    }
    let section_set: std::collections::HashSet<u32> = sec_files.values().flat_map(|v| v.1.iter().copied()).collect();
    // LOD files: largest scenery-only file per group name
    let mut lod: HashMap<String, u32> = HashMap::new();
    for (file, names) in &scen_files {
        if section_set.contains(file) {
            continue;
        }
        for n in names {
            let e = lod.entry(n.clone()).or_insert(*file);
            if size(*file) > size(*e) || (size(*file) == size(*e) && *file < *e) {
                *e = *file;
            }
        }
    }
    let layout = layout_file
        .and_then(|f| big.find(f).and_then(|e| big.read(e).ok()))
        .and_then(|d| chunk::walk(&d).ok().and_then(|cs| cs.iter().find_map(SectionLayout::parse)));
    // order: layout first, then any section file not named by it
    let mut order: Vec<(String, String)> = Vec::new(); // (upper key, display name)
    if let Some(l) = &layout {
        for s in &l.sections {
            order.push((s.name.to_ascii_uppercase(), s.name.clone()));
        }
    }
    let mut rest: Vec<(String, String)> = sec_files.iter().filter(|(k, _)| !order.iter().any(|o| &o.0 == *k)).map(|(k, v)| (k.clone(), v.0.clone())).collect();
    rest.sort();
    order.extend(rest);
    // jobs: (row, std file, lod file)
    let jobs: Vec<(usize, Option<u32>, Option<u32>)> = order
        .iter()
        .enumerate()
        .map(|(i, (k, _))| {
            let std = sec_files.get(k).and_then(|v| v.1.iter().copied().max_by_key(|&u| (size(u), std::cmp::Reverse(u))));
            (i, std, lod.get(k).copied())
        })
        .collect();
    let next = std::sync::atomic::AtomicUsize::new(0);
    let out = std::sync::Mutex::new(vec![None; jobs.len()]);
    std::thread::scope(|s| {
        for _ in 0..threads.max(1) {
            s.spawn(|| loop {
                let j = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                if j >= jobs.len() {
                    break;
                }
                let (i, std, lodf) = jobs[j];
                let sum = |u: Option<u32>| u.and_then(|u| big.find(u)).and_then(|e| big.read(e).ok()).and_then(|d| summarize(&d).ok());
                let r = (sum(std), sum(lodf));
                out.lock().unwrap()[i] = Some(r);
            });
        }
    });
    let out = out.into_inner().unwrap();
    let mut cells = Vec::with_capacity(order.len());
    for (i, (_, name)) in order.iter().enumerate() {
        let (std, lodf) = (jobs[i].1, jobs[i].2);
        let (ss, ls) = out[i].clone().unwrap_or((None, None));
        let s = ss.unwrap_or_default();
        let (core, source) = if let Some(b) = s.placements {
            (Some(b), "placements")
        } else if let Some(b) = s.navmesh {
            (Some(b), "navmesh")
        } else if let Some(b) = robust(&s.lights, 10.0) {
            (Some(b), "lights")
        } else if let Some(b) = ls.as_ref().and_then(|l| l.placements) {
            (Some(b), "lod")
        } else {
            (None, "none")
        };
        let (mut amin, mut amax) = ([f32::MAX; 3], [f32::MIN; 3]);
        for g in &s.groups {
            for a in 0..3 {
                amin[a] = amin[a].min(g.1[a]);
                amax[a] = amax[a].max(g.2[a]);
            }
        }
        if s.groups.is_empty() {
            (amin, amax) = ([0.0; 3], [0.0; 3]);
        }
        let (min, max) = core.unwrap_or(([0.0; 3], [0.0; 3]));
        cells.push(CellInfo {
            name: name.clone(),
            uid: crate::hash::hash32(name),
            std: std.map(|u| (ARC.to_string(), u)),
            lod: lodf.map(|u| (ARC.to_string(), u)),
            min,
            max,
            source: source.to_string(),
            aabb_min: amin,
            aabb_max: amax,
            placements: s.groups.iter().map(|g| g.3).sum(),
            collision: s.collision,
            navmesh: s.navmesh.is_some(),
            lights: s.lights.len(),
            global: layout.as_ref().is_some_and(|l| l.world.eq_ignore_ascii_case(name)),
        });
    }
    Ok((cells, layout))
}
