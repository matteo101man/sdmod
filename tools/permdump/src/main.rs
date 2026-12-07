//! permdump: byte-level dump of a Sleeping Dogs: Definitive Edition chunk file pair
//! (`X.perm.bin` + `X.temp.bin`), for writing new model / texture-set files that the game loads.
//!
//!   permdump file <game_dir> <Archive> <uid-hex | Data\path\Name> [--hex] [--names <tsv>] [--dict <txt>]
//!   permdump rig  <game_dir> <Archive> <uid-hex | Data\path\Name> <RigName> [--hex]
//!   permdump find <game_dir> <uid-hex>...            which archives hold these entry uids
//!   permdump hash <string>... [--names <tsv>]          hash32 / hash32_upper / temp entry uid; flags uids already used
//!   permdump tdh  <temp path>...                      Texture.mTextureDataHandle uid for a .temp.bin path
//!
//! A path argument is hashed like the game does: hash32_upper(path + ".perm.bin") (the
//! extension is added when missing); the temp file is that uid ^ 0xEF5D0004.
//! `--names` takes the port's `cache/names.tsv` (type, uid, archive, file uid, name) to resolve
//! uids; `--dict` a text file of strings to hash (one per line, both hash variants are tried).
//! `--hex` adds a full hexdump of every chunk payload.
//!
//! Read-only: opens the game's .bix/.big for reading only.

use sd_data::bigfile::{BigFile, Entry, ARCHIVES};
use sd_data::chunk::{self, Chunk};
use sd_data::hash::{hash32, hash32_upper};
use sd_data::texture::PERM_TEMP_XOR;
use std::collections::HashMap;
use std::path::Path;

const T_MODEL: u32 = 0x6DF9_63B3;
const T_BUFFER: u32 = 0x7A97_1479;
const T_MATERIAL: u32 = 0xF5F8_516F;
const T_TEXTURE: u32 = 0xCDBF_A090;
const T_TEXDATA: u32 = 0x5E73_CDD7;
const T_RIG: u32 = 0x1418_DD74;
const T_BONEPAL: u32 = 0x9824_56DB;

fn r8(b: &[u8], o: usize) -> u8 {
    b.get(o).copied().unwrap_or(0)
}
fn r16(b: &[u8], o: usize) -> u16 {
    b.get(o..o + 2).map(|s| u16::from_le_bytes(s.try_into().unwrap())).unwrap_or(0)
}
fn r32(b: &[u8], o: usize) -> u32 {
    b.get(o..o + 4).map(|s| u32::from_le_bytes(s.try_into().unwrap())).unwrap_or(0)
}
fn r64(b: &[u8], o: usize) -> u64 {
    b.get(o..o + 8).map(|s| u64::from_le_bytes(s.try_into().unwrap())).unwrap_or(0)
}
fn f32a(b: &[u8], o: usize) -> f32 {
    f32::from_bits(r32(b, o))
}
/// self-relative qOffset64 at `o` -> absolute payload offset (None when 0)
fn rel(b: &[u8], o: usize) -> Option<usize> {
    let v = r64(b, o) as i64;
    (v != 0).then(|| (o as i64 + v) as usize)
}
fn cstr(b: &[u8], o: usize, max: usize) -> String {
    let s = b.get(o..(o + max).min(b.len())).unwrap_or(&[]);
    let e = s.iter().position(|&c| c == 0).unwrap_or(s.len());
    String::from_utf8_lossy(&s[..e]).into_owned()
}

fn hexdump(b: &[u8], base: usize, indent: &str) {
    for (i, row) in b.chunks(16).enumerate() {
        let hex: Vec<String> = row.iter().map(|c| format!("{c:02x}")).collect();
        let asc: String = row.iter().map(|&c| if (0x20..0x7f).contains(&c) { c as char } else { '.' }).collect();
        println!("{indent}{:06x}: {:<47}  {asc}", base + i * 16, hex.join(" "));
    }
}

struct Names {
    map: HashMap<u32, String>,
}

impl Names {
    fn new() -> Names {
        let mut n = Names { map: HashMap::new() };
        for s in BUILTIN {
            n.add(s);
        }
        for i in 0..12 {
            n.add(&format!("DEFAULTDIFFUSE{i:02}"));
        }
        for i in 0..3 {
            n.add(&format!("DEFAULTSPEC{i:02}"));
        }
        for d in VDECLS.iter().copied() {
            n.add(d);
        }
        n
    }
    fn add(&mut self, s: &str) {
        self.map.entry(hash32(s)).or_insert_with(|| s.to_string());
        self.map.entry(hash32_upper(s)).or_insert_with(|| format!("{s} (upper)"));
    }
    fn load_tsv(&mut self, path: &str) {
        let Ok(t) = std::fs::read_to_string(path) else {
            eprintln!("warning: cannot read {path}");
            return;
        };
        for l in t.lines() {
            let f: Vec<&str> = l.split('\t').collect();
            if f.len() >= 5 {
                if let Ok(u) = u32::from_str_radix(f[1], 16) {
                    self.map.entry(u).or_insert_with(|| format!("{} [{}:{}]", f[4], f[2], f[3]));
                }
            }
        }
    }
    fn load_dict(&mut self, path: &str) {
        let Ok(t) = std::fs::read_to_string(path) else {
            eprintln!("warning: cannot read {path}");
            return;
        };
        for l in t.lines().map(str::trim).filter(|l| !l.is_empty()) {
            self.add(l);
        }
    }
    fn get(&self, u: u32) -> String {
        match u {
            0 => "0".into(),
            0xFFFF_FFFF => "-1 (none/default)".into(),
            _ => self.map.get(&u).cloned().unwrap_or_else(|| "?".into()),
        }
    }
}

/// strings the materials / models of props are known to use
const BUILTIN: &[&str] = &[
    "iTexture", "iShader", "iAlphaState", "iRasterState", "Illusion.Texture", "Illusion.Shader",
    "Illusion.AlphaState", "Illusion.RasterState", "Illusion.StateBlock", "Illusion.RasterState.Normal",
    "Illusion.RasterState.DoubleSided", "Illusion.RasterState.DoubleSidedAlpha", "sbDepthBiasSortLayer",
    "sbSpecularLook", "sbTextureAnim", "sbCharacterLook", "sbLitWindows", "sbColourTint", "sbEnvironmentCurves",
    "StateBlock.Default_DepthBiasSortLayer", "StateBlock.Default_SpecularLook", "StateBlock.Default_TextureAnim",
    "texDiffuse", "texBump", "texSpecular", "texEmission", "texEmissive", "texDamage", "texSphericalMap", "texNoise",
    "texDiffuseBlend", "texAnimateSI", "texLightMap", "texBump2", "texSpecular2", "texAmbientDiffuseMask",
    "texNormal", "texReflection", "texAmbient", "texDiffuse2", "texDetail", "texEnvMap", "texOcclusion",
    "DEFAULTGREY", "DEFAULTWHITE", "DEFAULTBLACK", "DEFAULTNORMAL", "DEFAULTBUMP", "DEFAULTSPEC", "COLOURCUBEBLEND",
    "HK_SCENERY", "HK_CHARACTER", "HK_SKIN", "HK_PROP", "HK_WEAPON", "HK_SCENERY_DR", "HK_SCENERY_DR_DM",
    "Illusion.Model", "Illusion.Buffer", "Illusion.Material", "Illusion.MaterialTable", "Illusion.BonePalette",
    "Illusion.MorphTargets", "Illusion.Locators", "Illusion.VertexDecl", "Illusion.TextureData",
    "RigResource", "Illusion.Mesh",
];

/// engine-built-in vertex declaration names (sd-data vertexdecl_table, from TheoryEngine)
const VDECLS: &[&str] = &["VertexDecl.CloudWisp","VertexDecl.Decal","VertexDecl.Dynamic","VertexDecl.FBX","VertexDecl.FBX2","VertexDecl.GeoParticle","VertexDecl.LightCard","VertexDecl.Lightning","VertexDecl.MorphTarget","VertexDecl.MultiMorphTarget","VertexDecl.NC","VertexDecl.Particle","VertexDecl.Rain","VertexDecl.ScreenParticle","VertexDecl.Skinned","VertexDecl.SkinnedDecal","VertexDecl.SkinnedUVNT","VertexDecl.Slim","VertexDecl.SlimUV","VertexDecl.UV2","VertexDecl.UV2C","VertexDecl.UV2N","VertexDecl.UV2NC","VertexDecl.UV2NT","VertexDecl.UV2NTC","VertexDecl.UVC","VertexDecl.UVCNPacked","VertexDecl.UVN","VertexDecl.UVNPacked","VertexDecl.UVNT","VertexDecl.UVNTC","VertexDecl.VehicleGlassUV2NTC","VertexDecl.VehicleUV2NTC","VertexDecl.VehicleUVNTC","VertexDecl.WaterSurface",];

// ---------------------------------------------------------------------------------------------

/// Texture.mTextureDataHandle uid [N: exe GenerateResourceFileUID (Steam 0x16EE60, GOG 0x16EEB0),
/// checked on 4 files in Characters + UI]: take the path from the first "data\" or "data/"
/// (case-insensitive), drop every '\' and '/', upper-case, CRC-32/MPEG-2 seeded with the
/// per-content-type seed (Texture = 0x02791787). Example:
/// Data\Props_New\SMG45001_ts001.temp.bin -> "DATAPROPS_NEWSMG45001_TS001.TEMP.BIN" -> DB1B3FC7.
const TEXTURE_FILE_SEED: u32 = 0x0279_1787;
fn texture_data_uid(path: &str) -> u32 {
    let low = path.to_ascii_lowercase();
    let start = low.find("data\\").or_else(|| low.find("data/")).unwrap_or(0);
    let s: String = path[start..].chars().filter(|&c| c != '\\' && c != '/').collect();
    sd_data::hash::hash32_seeded(s.to_ascii_uppercase().as_bytes(), TEXTURE_FILE_SEED)
}

fn open(game: &str, arc: &str) -> BigFile {
    BigFile::open(Path::new(game).join(arc)).unwrap_or_else(|e| panic!("open {arc}: {e}"))
}

/// uid from hex or from a game path (hash32_upper(path + ".perm.bin"))
fn file_uid(s: &str) -> u32 {
    if s.contains('\\') || s.contains('/') {
        let mut p = s.trim_start_matches(['.', '/', '\\']).replace('/', "\\");
        if !p.to_ascii_lowercase().ends_with(".bin") {
            p.push_str(".perm.bin");
        }
        hash32_upper(&p)
    } else {
        u32::from_str_radix(s.trim_start_matches("0x"), 16).expect("uid must be hex or a path")
    }
}

fn entry_line(tag: &str, e: Option<&Entry>, uid: u32) {
    match e {
        Some(e) => println!(
            "{tag} entry {uid:08X}: bigoffset {:#x} uncompressed {} (0x{:x}) compressed {} extra {} {}",
            e.file_offset(),
            e.uncompressed_size,
            e.uncompressed_size,
            e.compressed_size,
            e.compressed_extra,
            if e.is_compressed() { "QCMP" } else { "raw" }
        ),
        None => println!("{tag} entry {uid:08X}: NOT IN ARCHIVE"),
    }
}

/// guess the full name of a resource from its (maybe '~'-truncated) debug name and check it
/// against the node uid with both hash variants
fn name_check(uid: u32, dbg: &str, full_guess: Option<&str>) -> String {
    let cands: Vec<String> = match full_guess {
        Some(f) => vec![f.to_string()],
        None if !dbg.contains('~') => vec![dbg.to_string()],
        None => vec![],
    };
    for c in &cands {
        if hash32(c) == uid {
            return format!("uid = hash32(\"{c}\")");
        }
        if hash32_upper(c) == uid {
            return format!("uid = hash32_upper(\"{c}\")");
        }
    }
    if cands.is_empty() { "name truncated, full name unknown".into() } else { format!("uid matches neither hash of {:?}", cands) }
}

/// Rebuild the full name of a truncated buffer debug name: "<model>.VertexBuffer.VertexDecl.<D>.<s>.<i>"
fn buffer_full_names(dbg: &str, models: &[String]) -> Vec<String> {
    let mut v = Vec::new();
    for m in models {
        v.push(format!("{m}.IndexBuffer"));
        for d in VDECLS.iter().copied() {
            for s in 0..4 {
                v.push(format!("{m}.VertexBuffer.{d}.{s}.0"));
            }
        }
    }
    let _ = dbg;
    v
}

/// The engine truncates debug names longer than 35 chars to first 20 + '~' + last 14 [measured].
fn truncate_like_engine(s: &str) -> String {
    if s.len() <= 35 { s.to_string() } else { format!("{}~{}", &s[..20], &s[s.len() - 14..]) }
}

fn resource_header(p: &[u8], names: &Names) {
    println!("    qResourceData @0x00..0x58:");
    println!(
        "      +0x00 qNodeRB parent {:#018x} child0 {:#018x} child1 {:#018x} (runtime, 0 on disk)",
        r64(p, 0),
        r64(p, 8),
        r64(p, 0x10)
    );
    println!("      +0x18 node uid (name uid) {:08X}  +0x1C {:08X}", r32(p, 0x18), r32(p, 0x1C));
    println!("      +0x20 qList<qResourceHandle> mResourceHandles prev {:#x} next {:#x} (runtime)", r64(p, 0x20), r64(p, 0x28));
    println!("      +0x30 type uid {:08X} ({})", r32(p, 0x30), names.get(r32(p, 0x30)));
    println!("      +0x34 debug name \"{}\" (char[36])", cstr(p, 0x34, 36));
}

fn handle(p: &[u8], o: usize, names: &Names) -> String {
    let u = r32(p, o + 0x18);
    let rt = (r64(p, o) | r64(p, o + 8) | r64(p, o + 0x10)) != 0;
    format!(
        "handle@{o:#05x} name uid {u:08X} ({}){}{}",
        names.get(u),
        if r32(p, o + 0x1C) != 0 { format!(" tail {:08X}", r32(p, o + 0x1C)) } else { String::new() },
        if rt { " [nonzero runtime ptrs!]" } else { "" }
    )
}

fn dump_model(p: &[u8], names: &Names) {
    println!("    Model @0x58:");
    println!(
        "      +0x58 AABBMin ({:.5}, {:.5}, {:.5})  +0x64 NumPrims {}",
        f32a(p, 0x58),
        f32a(p, 0x5C),
        f32a(p, 0x60),
        r32(p, 0x64)
    );
    println!("      +0x68 AABBMax ({:.5}, {:.5}, {:.5})  +0x74 pad {:08X}", f32a(p, 0x68), f32a(p, 0x6C), f32a(p, 0x70), r32(p, 0x74));
    println!("      +0x78 MaterialTable {}", handle(p, 0x78, names));
    println!("      +0x98 BonePalette   {}", handle(p, 0x98, names));
    let n = r32(p, 0xC0) as usize;
    println!(
        "      +0xB8 MeshOffsetTable rel {:#x} -> {:?}  +0xC0 NumMeshes {}  +0xC4 {:08X}",
        r64(p, 0xB8),
        rel(p, 0xB8).map(|x| format!("{x:#x}")),
        n,
        r32(p, 0xC4)
    );
    println!(
        "      +0xC8 ModelUser rel {:#x} -> {:?}  +0xD0 pad1 {:08X}  +0xD4 LastUsedFrameNum {}  +0xD8 pad2 {:08X}  +0xE0 MemoryPool {:#x}",
        r64(p, 0xC8),
        rel(p, 0xC8).map(|x| format!("{x:#x}")),
        r32(p, 0xD0),
        r32(p, 0xD4),
        r32(p, 0xD8),
        r64(p, 0xE0)
    );
    println!("      +0xE8 MorphTargets {}", handle(p, 0xE8, names));
    println!("      +0x108 Locators    {}", handle(p, 0x108, names));
    if let Some(mu) = rel(p, 0xC8) {
        println!("      ModelUser @{mu:#x}: SoftbodyData rel {:#x} HasSoftbodyInfo {}", r64(p, mu), r32(p, mu + 8));
    }
    let Some(t) = rel(p, 0xB8) else { return };
    for i in 0..n {
        let Some(m) = rel(p, t + i * 8) else { continue };
        println!("      mesh[{i}] table slot @{:#x} -> Mesh @{m:#x}:", t + i * 8);
        println!("        +0x00 Material     {}", handle(p, m, names));
        println!("        +0x20 VertexDecl   {}", handle(p, m + 0x20, names));
        println!("        +0x40 IndexBuffer  {}", handle(p, m + 0x40, names));
        for s in 0..4 {
            println!("        +{:#04x} VertexBuf{s}   {}", 0x60 + s * 0x20, handle(p, m + 0x60 + s * 0x20, names));
        }
        println!(
            "        +0xE0 PrimType {}  +0xE4 IndexStart {}  +0xE8 NumPrims {}  +0xEC pad {:08X}  +0xF0 Description ptr {:#x}",
            r32(p, m + 0xE0) as i32,
            r32(p, m + 0xE4) as i32,
            r32(p, m + 0xE8),
            r32(p, m + 0xEC),
            r64(p, m + 0xF0)
        );
    }
    let end = rel(p, t).unwrap_or(t) + n * 0xF8;
    if end < p.len() {
        println!("      bytes after the last mesh record (@{end:#x}..{:#x}): {} (nonzero {})", p.len(), p.len() - end, p[end..].iter().filter(|&&c| c != 0).count());
    }
}

fn dump_buffer(p: &[u8], show_elems: usize) {
    let size = r32(p, 0x5C) as usize;
    let data = rel(p, 0x60);
    println!(
        "    Buffer @0x58: +0x58 BufferType {} ({})  +0x59 RunTimeCreated {}  +0x5A Flags {:#06x}  +0x5C DataByteSize {:#x}",
        r8(p, 0x58),
        ["VERTEX", "INDEX", "INSTANCE"].get(r8(p, 0x58) as usize).unwrap_or(&"?"),
        r8(p, 0x59),
        r16(p, 0x5A),
        size
    );
    println!(
        "      +0x60 Data rel {:#x} -> {:?}  +0x68 ElementByteSize {}  +0x6C NumElements {}  (elem*num = {:#x})",
        r64(p, 0x60),
        data.map(|x| format!("{x:#x}")),
        r32(p, 0x68),
        r32(p, 0x6C),
        r32(p, 0x68) as u64 * r32(p, 0x6C) as u64
    );
    println!(
        "      +0x70 BufferUser rel {:#x}  +0x78 LastUsedFrameNum {}  +0x7C pad0 {:08X}  +0x80 MemoryPool {:#x}  +0x88 pad1 {:08X} pad2 {:08X}",
        r64(p, 0x70),
        r32(p, 0x78),
        r32(p, 0x7C),
        r64(p, 0x80),
        r32(p, 0x88),
        r32(p, 0x8C)
    );
    if let Some(d) = data {
        let plat = &p[0x90.min(p.len())..d.min(p.len())];
        println!(
            "      BufferPlat / pad bytes @0x90..{d:#x}: {} bytes, nonzero {}",
            plat.len(),
            plat.iter().filter(|&&c| c != 0).count()
        );
        let tail = d + size;
        if tail <= p.len() {
            println!("      data @{d:#x}..{tail:#x}; trailing pad {} bytes (nonzero {})", p.len() - tail, p[tail..].iter().filter(|&&c| c != 0).count());
        }
        let es = r32(p, 0x68) as usize;
        for i in 0..show_elems.min(r32(p, 0x6C) as usize) {
            let o = d + i * es;
            if let Some(b) = p.get(o..o + es) {
                let hex: Vec<String> = b.iter().map(|c| format!("{c:02x}")).collect();
                println!("      elem[{i}] {}", hex.join(" "));
            }
        }
    }
}

fn dump_material(p: &[u8], names: &Names) {
    let n = r32(p, 0x70) as usize;
    let mask: Vec<String> = (0..4).map(|k| format!("{:08X}", r32(p, 0x60 + 4 * k))).collect();
    println!("    Material @0x58: +0x58 {:016x} (pad to align16)", r64(p, 0x58));
    println!("      +0x60 StateBlockMask (BitFlags128) {}", mask.join(" "));
    println!("      +0x70 NumParams {n}  +0x74 {:08X}  +0x78 MaterialUser rel {:#x} -> {:?}", r32(p, 0x74), r64(p, 0x78), rel(p, 0x78).map(|x| format!("{x:#x}")));
    for i in 0..n {
        let o = 0x80 + i * 0x38;
        println!(
            "      param[{i:2}] @{o:#05x}: name {:08X} {:<28} type {:08X} {:<14} idx {:4} pad {:04X}/{:08X} | res name {:08X} {:<34} res type {:08X} {}{}",
            r32(p, o),
            names.get(r32(p, o)),
            r32(p, o + 4),
            names.get(r32(p, o + 4)),
            r16(p, o + 8) as i16,
            r16(p, o + 0xA),
            r32(p, o + 0xC),
            r32(p, o + 0x28),
            names.get(r32(p, o + 0x28)),
            r32(p, o + 0x30),
            names.get(r32(p, o + 0x30)),
            if (r64(p, o + 0x10) | r64(p, o + 0x18) | r64(p, o + 0x20)) != 0 { " [nonzero runtime ptrs]" } else { "" }
        );
    }
    let end = 0x80 + n * 0x38;
    if let Some(mu) = rel(p, 0x78) {
        println!("      MaterialUser @{mu:#x}: {} bytes to chunk end", p.len().saturating_sub(mu));
        if let Some(b) = p.get(mu..p.len().min(mu + 0x40)) {
            hexdump(b, mu, "        ");
        }
    }
    if end < p.len() {
        println!("      bytes after params @{end:#x}..{:#x}: nonzero {}", p.len(), p[end..].iter().filter(|&&c| c != 0).count());
    }
}

fn dump_texture(p: &[u8], names: &Names) {
    println!(
        "    Texture @0x58: +0x58 Flags {:#x}  +0x5C Format {}  +0x5D Type {}  +0x5E Aniso {}  +0x5F MipMapBiasPreset {}  +0x60 MipMapBias {:#x}",
        r32(p, 0x58),
        r8(p, 0x5C),
        r8(p, 0x5D),
        r8(p, 0x5E),
        r8(p, 0x5F),
        r32(p, 0x60)
    );
    println!(
        "      +0x64 Width {}  +0x66 Height {}  +0x68 NumMips {}  +0x69 Filter {}  +0x6A Depth {}  +0x6C AlphaStateUID {:08X} ({})",
        r16(p, 0x64),
        r16(p, 0x66),
        r8(p, 0x68),
        r8(p, 0x69),
        r16(p, 0x6A),
        r32(p, 0x6C),
        names.get(r32(p, 0x6C))
    );
    println!(
        "      +0x70 TextureUser rel {:#x}  +0x78 ImageDataByteSize {:#x}  +0x7C LastUsedFrameNum {}  +0x80 ImageDataPosition {:#x}",
        r64(p, 0x70),
        r32(p, 0x78),
        r32(p, 0x7C),
        r64(p, 0x80)
    );
    println!(
        "      +0x88 VRAMPool {:#x}  +0x90 MemoryPool {:#x}  +0x98 TextureDataHandle (qResourceFileHandle) name uid {:08X} cb {:#x} cbdata {:#x}",
        r64(p, 0x88),
        r64(p, 0x90),
        r32(p, 0x98 + 0x18),
        r64(p, 0x98 + 0x20),
        r64(p, 0x98 + 0x28)
    );
    let tail = 0xC8;
    if tail < p.len() {
        println!("      TexturePlat @{tail:#x}..{:#x}: nonzero {}", p.len(), p[tail..].iter().filter(|&&c| c != 0).count());
    }
}

fn dump_bonepalette(p: &[u8]) {
    let n = r32(p, 0x5C) as usize;
    println!("    BonePalette: +0x58 NumPalettes {}  +0x5C NumBones {n}", r32(p, 0x58));
    let (nt, ut, ft) = (rel(p, 0x60), rel(p, 0x68), rel(p, 0x70));
    println!("      names {:?} uids {:?} fulluids {:?}", nt, ut, ft);
    for i in 0..n {
        let name = nt.map(|o| cstr(p, o + i * 64, 64)).unwrap_or_default();
        println!(
            "      [{i:3}] {:<32} uid {:08X} full {:08X} (hash32_upper {:08X})",
            name,
            ut.map(|o| r32(p, o + i * 4)).unwrap_or(0),
            ft.map(|o| r32(p, o + i * 4)).unwrap_or(0),
            hash32_upper(&name)
        );
    }
}

fn dump_rig(c: &Chunk, names: &Names, hex: bool) {
    let p = c.data();
    println!("    RigResource @0x58: +0x58 PropertySetName {:08X} ({})  +0x5C HavokMemImagedDataSize {:#x}", r32(p, 0x58), names.get(r32(p, 0x58)), r32(p, 0x5C));
    let f = [
        (0x60, "mSkeleton*"),
        (0x68, "mStreamingFixups/mLoadedData"),
        (0x70, "mBoneNameGuids*"),
        (0x78, "mBoneNameToIndexLookup*"),
        (0x80, "mNumModelMap(u32)"),
        (0x88, "mModelMap*"),
        (0x90, "mNumCollisionMap(u32)"),
        (0x98, "mCollisionMap*"),
        (0xA0, "mNumSkins(u32)"),
        (0xA8, "mSkinGuids*"),
        (0xB0, "mNumSkinMorphs(u32)"),
        (0xB8, "mSkinMorphGuids*"),
        (0xC0, "mSkinMorphBaseSkinID*"),
        (0xC8, "mInverseModelSpace*"),
        (0xD0, "mNumDamageMarkers(u32)"),
        (0xD8, "mDamageMarkers*"),
        (0xE0, "mNumTriggerDamageMarkers"),
        (0xE8, "mTriggerDamageMarkers*"),
        (0xF0, "mNumBaseDamageMarkers"),
        (0xF8, "mBaseDamageMarkers*"),
        (0x100, "mBaseDamageMarkerCounts*"),
        (0x108, "mUFGSkeleton*"),
    ];
    for (o, n) in f {
        println!("      +{o:#05x} {n:<28} {:#018x}", r64(p, o));
    }
    match sd_data::rig::Rig::parse(c) {
        Ok(Some(rig)) => {
            let sk = &rig.skeleton;
            let ms = sk.model_space();
            println!("      havok hkaSkeleton \"{}\": {} bones", sk.name, sk.bones.len());
            for (i, b) in sk.bones.iter().enumerate() {
                let (t, q, s) = sk.ref_pose[i];
                let m = ms[i];
                println!(
                    "      bone[{i:2}] {:<22} parent {:3} uid {:08X} local t ({:8.5} {:8.5} {:8.5}) q ({:8.5} {:8.5} {:8.5} {:8.5}) s ({:.3} {:.3} {:.3}) | model t ({:8.5} {:8.5} {:8.5})",
                    b,
                    sk.parents[i],
                    hash32_upper(b),
                    t[0], t[1], t[2], q[0], q[1], q[2], q[3], s[0], s[1], s[2],
                    m[3][0], m[3][1], m[3][2]
                );
            }
            // UFG tables after the Havok image, in RigResource member order [N: SMG45001/SMG30001]
            let after = sd_data::rig::HAVOK_OFFSET + rig.havok_size as usize;
            let nb = sk.bones.len();
            let (nmm, ncm) = (r32(p, 0x80) as usize, r32(p, 0x90) as usize);
            let mut o = after;
            println!("      @{o:#x} mBoneNameGuids[{nb}] (hash32_upper(bone name))");
            o += nb * 4;
            println!("      @{o:#x} mBoneNameToIndexLookup[{nb}] {{guid, index}} sorted by guid:");
            for i in 0..nb {
                println!("        {{{:08X}, {}}}", r32(p, o + i * 8), r32(p, o + i * 8 + 4));
            }
            o += nb * 8;
            println!("      @{o:#x} mModelMap[{nmm}] {{boneIndex, modelGuid}}:");
            for i in 0..nmm {
                let (bi, g) = (r32(p, o + i * 8), r32(p, o + i * 8 + 4));
                println!("        {{{bi}, {g:08X}}}  bone {:?}  model {}", sk.bones.get(bi as usize), names.get(g));
            }
            o += nmm * 8;
            println!("      @{o:#x} mCollisionMap[{ncm}] {{boneIndex, collisionGuid}}:");
            for i in 0..ncm {
                println!("        {{{}, {:08X}}}  ({})", r32(p, o + i * 8), r32(p, o + i * 8 + 4), names.get(r32(p, o + i * 8 + 4)));
            }
            o += ncm * 8;
            println!("      @{o:#x} mInverseModelSpace[{nb}] qMatrix44 (row-major, translation in row 3) -> ends @{:#x} (payload {:#x})", o + nb * 64, p.len());
            for i in 0..nb {
                let m: Vec<String> = (0..16).map(|k| format!("{:8.5}", f32a(p, o + i * 64 + k * 4))).collect();
                println!("        [{i:2}] {}", m.join(" "));
            }
            println!("      bytes after the havok image: @{after:#x}..{:#x} ({} bytes)", p.len(), p.len().saturating_sub(after));
            if let Some(b) = p.get(after..) {
                hexdump(b, after, "        ");
                // try to find bone-uid runs and model-map pairs
                let uids: HashMap<u32, &str> = sk.bones.iter().map(|b| (hash32_upper(b), b.as_str())).collect();
                for o in (0..b.len().saturating_sub(3)).step_by(4) {
                    let v = r32(b, o);
                    if let Some(n) = uids.get(&v) {
                        println!("        @{:#x}: bone uid {v:08X} {n}", after + o);
                    } else if v > 0xFFFF && v != 0xFFFF_FFFF && names.map.contains_key(&v) {
                        println!("        @{:#x}: uid {v:08X} {}", after + o, names.get(v));
                    }
                }
            }
        }
        Ok(None) => {}
        Err(e) => println!("      havok parse error: {e}"),
    }
    if hex {
        hexdump(&p[..sd_data::rig::HAVOK_OFFSET.min(p.len())], 0, "        ");
    }
}

fn dump_chunks(label: &str, data: &[u8], names: &Names, hex: bool, models: &mut Vec<String>) {
    let cs = match chunk::walk(data) {
        Ok(c) => c,
        Err(e) => {
            println!("{label}: chunk walk error at {:#x}: {}", e.offset, e.reason);
            return;
        }
    };
    println!("{label}: {} bytes, {} chunks", data.len(), cs.len());
    for c in &cs {
        if c.uid == T_MODEL {
            if let Some(n) = c.resource_name() {
                models.push(n.to_string());
            }
        }
    }
    for (i, c) in cs.iter().enumerate() {
        let p = c.data();
        let next = c.offset + 16 + c.chunk_size as usize;
        println!(
            "\n  chunk[{i}] @{:#08x} uid {:08X} ({}) chunk_size {:#x} data_size {:#x} data_offset {:#x} -> next @{next:#x}{}",
            c.offset,
            c.uid,
            chunk_type_name(c.uid),
            c.chunk_size,
            c.data_size,
            c.data_offset,
            if c.offset % 16 != 0 { " [chunk not 16-aligned]" } else { "" }
        );
        if c.uid == T_TEXDATA || c.uid == 0 {
            println!("    raw data chunk (no qResourceData header)");
            if hex {
                hexdump(&p[..p.len().min(256)], 0, "      ");
            }
            continue;
        }
        resource_header(p, names);
        let dbg = cstr(p, 0x34, 36);
        let uid = r32(p, 0x18);
        let guess = if dbg.contains('~') && c.uid == T_BUFFER {
            buffer_full_names(&dbg, models).into_iter().find(|f| truncate_like_engine(f) == dbg)
        } else {
            None
        };
        println!("    name/uid: {}", name_check(uid, &dbg, guess.as_deref()));
        if let Some(g) = &guess {
            println!("    full name (reconstructed): {g}");
        }
        match c.uid {
            T_MODEL => dump_model(p, names),
            T_BUFFER => dump_buffer(p, 4),
            T_MATERIAL => dump_material(p, names),
            T_TEXTURE => dump_texture(p, names),
            T_BONEPAL => dump_bonepalette(p),
            T_RIG => dump_rig(c, names, false),
            _ => {}
        }
        if hex {
            let lim = if c.uid == T_BUFFER { 0x100.min(p.len()) } else { p.len() };
            hexdump(&p[..lim], 0, "      ");
            if lim < p.len() {
                println!("      ... ({} more bytes)", p.len() - lim);
            }
        }
    }
}

fn chunk_type_name(u: u32) -> &'static str {
    match u {
        T_MODEL => "Illusion::Model",
        T_BUFFER => "Illusion::Buffer",
        T_MATERIAL => "Illusion::Material",
        T_TEXTURE => "Illusion::Texture",
        T_TEXDATA => "TextureData",
        T_RIG => "RigResource",
        T_BONEPAL => "Illusion::BonePalette",
        0 => "padding",
        _ => "?",
    }
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let flag = |f: &str| a.iter().any(|x| x == f);
    let opt = |f: &str| a.iter().position(|x| x == f).and_then(|i| a.get(i + 1).cloned());
    let mut names = Names::new();
    if let Some(p) = opt("--names") {
        names.load_tsv(&p);
    }
    if let Some(p) = opt("--dict") {
        names.load_dict(&p);
    }
    match a.get(1).map(String::as_str) {
        Some("file") => {
            let (game, arc, what) = (&a[2], &a[3], &a[4]);
            let b = open(game, arc);
            let uid = file_uid(what);
            let tuid = uid ^ PERM_TEMP_XOR;
            println!("# {arc} perm {uid:08X} temp {tuid:08X} (perm ^ {PERM_TEMP_XOR:08X})");
            entry_line("perm", b.find(uid), uid);
            entry_line("temp", b.find(tuid), tuid);
            let mut models = Vec::new();
            if let Some(e) = b.find(uid) {
                let d = b.read(e).expect("read perm");
                dump_chunks("perm", &d, &names, flag("--hex"), &mut models);
            }
            if let Some(e) = b.find(tuid) {
                let d = b.read(e).expect("read temp");
                println!();
                dump_chunks("temp", &d, &names, flag("--hex"), &mut models);
            }
        }
        Some("rig") => {
            let (game, arc, what, name) = (&a[2], &a[3], &a[4], &a[5]);
            let b = open(game, arc);
            let e = b.find(file_uid(what)).expect("rig file not in archive");
            let d = b.read(e).expect("read");
            let cs = chunk::walk(&d).expect("walk");
            let c = cs.iter().find(|c| c.uid == T_RIG && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).expect("rig not found");
            println!("# rig {name} in {arc} {:08X}: chunk @{:#x} size {:#x} data_offset {:#x}", e.uid, c.offset, c.chunk_size, c.data_offset);
            resource_header(c.data(), &names);
            println!("    name/uid: {}", name_check(r32(c.data(), 0x18), name, None));
            dump_rig(c, &names, flag("--hex"));
            if flag("--hex") {
                println!("    full payload:");
                hexdump(c.data(), 0, "      ");
            }
        }
        Some("find") => {
            let game = &a[2];
            let uids: Vec<u32> = a[3..].iter().filter(|s| !s.starts_with("--")).map(|s| file_uid(s)).collect();
            for arc in ARCHIVES {
                let Ok(b) = BigFile::open(Path::new(game).join(arc)) else { continue };
                for &u in &uids {
                    if let Some(e) = b.find(u) {
                        println!("{u:08X} in {arc}: uncompressed {} compressed {}", e.uncompressed_size, e.compressed_size);
                    }
                }
            }
        }
        Some("tdh") => {
            // Texture::mTextureDataHandle name uid = GenerateResourceFileUID(Texture, temp path)
            for s in a[2..].iter().filter(|s| !s.starts_with("--")) {
                println!("{:08X}  {s}", texture_data_uid(s));
            }
        }
        Some("hash") => {
            for s in a[2..].iter().filter(|s| !s.starts_with("--") && !a.iter().any(|f| (f == "--names" || f == "--dict") && a.iter().position(|x| x == f).map(|i| &a[i + 1]) == Some(*s))) {
                let up = hash32_upper(s);
                println!("{:08X} hash32  {up:08X} hash32_upper  {s}", hash32(s));
                for h in [hash32(s), up] {
                    if let Some(n) = names.map.get(&h).filter(|n| n.contains('[')) {
                        println!("         COLLISION: {h:08X} is already used by {n}");
                    }
                }
                if s.to_ascii_lowercase().ends_with(".perm.bin") {
                    println!("         temp entry uid {:08X}", up ^ PERM_TEMP_XOR);
                }
            }
        }
        _ => {
            eprintln!("{}", include_str!("main.rs").lines().take_while(|l| l.starts_with("//!")).map(|l| l.trim_start_matches("//!")).collect::<Vec<_>>().join("\n"));
            std::process::exit(2);
        }
    }
}
