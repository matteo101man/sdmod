//! sdpack — additive mod packer for Sleeping Dogs: Definitive Edition.
//!
//!   sdpack pack   <src_dir> --name <archive name> --out <dir> [--game <game dir>] [--mod <id>]
//!   sdpack verify <stem .bix> [--game <game dir>]
//!   sdpack hash   <game path>...
//!   sdpack stats  [--game <game dir>]
//!   sdpack weapon-model <in.glb> --name <Model> --path <Data\Mods\..\Stem> --rig-from <rig> --out <src_dir>
//!                 (glTF -> weapon model + texture set, see src/weapon.rs)
//!   sdpack ui-icon <png> --name ICONS_WEAPON_X --path <DataMods..Icons_Weapon_X_TP> --out <src_dir> [--preview <dir>]
//!   sdpack anim-retarget --src <saboteur clip.json> --out <src_dir> [--gun-perm <MP40.perm.bin>] [--report <log>]
//!                 (Saboteur clip -> SD character + weapon-object clips, see src/anim_retarget.rs, specs/ANIMATION.md)
//!   sdpack anim-mirror --list <clips.txt> --suffix _LHD --file <Data\Mods\..\X.bin> --out <src_dir> [--object a,b --swap 1:3]
//!   sdpack anim-info|anim-banks|anim-roundtrip ...   (AnimationResource inspection / writer check, src/anim_res.rs)
//!
//! `pack` takes a directory laid out by game path (`<src>/Data/Mods/MP40/MP40.perm.bin` is
//! stored as `Data\Mods\MP40\MP40.perm.bin`) and writes `<out>/<file name of name>.bix/.big`.
//! Additive rule: every uid must be absent from all stock archives (and from other packs in the
//! same run); a clash aborts. Paths outside `Data\Mods\<id>\` are refused when `--mod` is given.

mod anim_mirror;
mod anim_res;
mod audiobank; // [audio] Wwise soundbank writer + inspection (specs/AUDIO.md)
mod anim_retarget;
mod anim_write;
mod bc;
mod bigwrite;
mod character;
mod glb;
mod stockres;
mod uiicon;
mod vehicle;
mod vehicle_cutout;
mod armedveh; // armed-vehicle-model: tank / Sturmwagen bodies + turret parts (specs/VEHICLE_WEAPONS.md)
mod gunner; // gunner-pose: standing Sturmwagen MG gunner (specs/VEHICLE_WEAPONS.md)
mod vehweapon; // vehicle-mounted weapons: tank / Sturmwagen (specs/VEHICLE_WEAPONS.md)
mod weapon;

use sd_data::bigfile::{self, BigFile, ARCHIVES};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const DEFAULT_GAME: &str = r"D:\Games\Sleeping Dogs Definitive Edition";

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

fn positional(args: &[String]) -> Vec<String> {
    let mut out = Vec::new();
    let mut skip = false;
    for a in args {
        if skip {
            skip = false;
            continue;
        }
        if a.starts_with("--") {
            skip = true;
            continue;
        }
        out.push(a.clone());
    }
    out
}

/// uid -> archive name for every stock entry.
fn stock_uids(game: &Path) -> HashMap<u32, &'static str> {
    let mut m = HashMap::new();
    for &a in ARCHIVES {
        match BigFile::open(game.join(a)) {
            Ok(b) => {
                for e in &b.entries {
                    m.insert(e.uid, a);
                }
            }
            Err(e) => eprintln!("warning: stock archive {a}: {e}"),
        }
    }
    m
}

fn walk_files(root: &Path, dir: &Path, out: &mut Vec<PathBuf>) -> std::io::Result<()> {
    for e in std::fs::read_dir(dir)? {
        let p = e?.path();
        if p.is_dir() {
            walk_files(root, &p, out)?;
        } else {
            out.push(p);
        }
    }
    Ok(())
}

fn game_path(root: &Path, file: &Path) -> String {
    file.strip_prefix(root).unwrap().components().map(|c| c.as_os_str().to_string_lossy().into_owned()).collect::<Vec<_>>().join("\\")
}

fn cmd_pack(args: &[String]) -> Result<(), String> {
    let pos = positional(args);
    let src = PathBuf::from(pos.first().ok_or("pack: missing <src_dir>")?);
    let name = arg(args, "--name").ok_or("pack: missing --name")?;
    let out = PathBuf::from(arg(args, "--out").ok_or("pack: missing --out")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| DEFAULT_GAME.into()));
    let mod_id = arg(args, "--mod");

    let mut files = Vec::new();
    walk_files(&src, &src, &mut files).map_err(|e| format!("reading {}: {e}", src.display()))?;
    files.sort();
    let mut arc = bigwrite::Archive::new();
    let mut paths: Vec<String> = Vec::new();
    for f in &files {
        let gp = game_path(&src, f);
        if let Some(id) = &mod_id {
            let ns = format!("data\\mods\\{}\\", id.to_ascii_lowercase());
            if !gp.to_ascii_lowercase().starts_with(&ns) {
                return Err(format!("{gp}: outside the mod namespace Data\\Mods\\{id}\\ (additive rule)"));
            }
        }
        let data = std::fs::read(f).map_err(|e| format!("{}: {e}", f.display()))?;
        arc.add(&gp, data).map_err(|e| format!("{e:?}"))?;
        paths.push(gp);
    }
    // perm.bin files need a paired temp.bin (the streamer queries both); add empty ones.
    for gp in paths.clone() {
        if let Some(stem) = gp.strip_suffix(".perm.bin").or_else(|| gp.strip_suffix(".PERM.BIN")) {
            let t = format!("{stem}.temp.bin");
            if !paths.iter().any(|p| p.eq_ignore_ascii_case(&t)) {
                arc.add(&t, Vec::new()).map_err(|e| format!("{e:?}"))?;
                eprintln!("note: added empty {t}");
                paths.push(t);
            }
        }
    }
    let stock = stock_uids(&game);
    if stock.is_empty() {
        return Err(format!("no stock archives found in {} (needed for the additive check)", game.display()));
    }
    let mut clash = false;
    for (uid, (gp, _)) in &arc.files {
        if let Some(a) = stock.get(uid) {
            eprintln!("REFUSED {gp}: uid {uid:08X} already exists in stock {a} (mods may only add)");
            clash = true;
        }
    }
    if clash {
        return Err("additive check failed".into());
    }
    let (bix, big) = arc.build(&name).map_err(|e| format!("{e:?}"))?;
    let stem = name.rsplit(['\\', '/']).next().unwrap();
    std::fs::create_dir_all(&out).map_err(|e| e.to_string())?;
    let bix_p = out.join(format!("{stem}.bix"));
    std::fs::write(&bix_p, &bix).map_err(|e| e.to_string())?;
    std::fs::write(out.join(format!("{stem}.big")), &big).map_err(|e| e.to_string())?;
    println!("packed {} files into {} ({} bytes big) as '{name}'", arc.files.len(), bix_p.display(), big.len());
    for (uid, (gp, d)) in &arc.files {
        println!("  {uid:08X} {:>9} {gp}", d.len());
    }
    verify(&bix_p, &game, &arc.files.iter().map(|(u, (_, d))| (*u, d.clone())).collect())
}

/// Read the pack back through the port's reader and check bytes + additive rule.
fn verify(bix: &Path, game: &Path, expect: &HashMap<u32, Vec<u8>>) -> Result<(), String> {
    let b = BigFile::open(bix).map_err(|e| format!("read-back {}: {e}", bix.display()))?;
    let sorted = b.entries.windows(2).all(|w| w[0].uid < w[1].uid);
    if !sorted {
        return Err("entries not sorted by uid".into());
    }
    let stock = stock_uids(game);
    let mut bad = 0;
    for e in &b.entries {
        if let Some(a) = stock.get(&e.uid) {
            eprintln!("FAIL {:08X} collides with stock {a}", e.uid);
            bad += 1;
        }
        let got = b.read(e).map_err(|x| x.to_string())?;
        if let Some(want) = expect.get(&e.uid) {
            if &got != want {
                eprintln!("FAIL {:08X} bytes differ", e.uid);
                bad += 1;
            }
        }
        if e.file_offset() % 0x1000 != 0 {
            eprintln!("FAIL {:08X} offset {:#x} not 0x1000 aligned", e.uid, e.file_offset());
            bad += 1;
        }
    }
    if bad > 0 {
        return Err(format!("SDPACK_VERIFY FAILED ({bad} problems)"));
    }
    println!("SDPACK_VERIFY PASSED: '{}' {} entries, none in stock archives", b.name, b.entries.len());
    Ok(())
}

fn cmd_verify(args: &[String]) -> Result<(), String> {
    let pos = positional(args);
    let bix = PathBuf::from(pos.first().ok_or("verify: missing <stem.bix>")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| DEFAULT_GAME.into()));
    verify(&bix, &game, &HashMap::new())
}

fn cmd_stats(args: &[String]) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| DEFAULT_GAME.into()));
    for &a in ARCHIVES {
        let b = BigFile::open(game.join(a)).map_err(|e| format!("{a}: {e}"))?;
        let raw = b.entries.iter().filter(|e| !e.is_compressed()).count();
        let lo = b.entries.iter().filter(|e| e.load_offset != 0 && !e.is_compressed()).count();
        let unaligned = b.entries.iter().filter(|e| e.file_offset() % 0x1000 != 0).count();
        println!("{a:14} '{}' entries {:6} raw {:6} raw-with-load_offset {:4} non-0x1000-aligned {}", b.name, b.entries.len(), raw, lo, unaligned);
    }
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let rest = args.get(1..).unwrap_or(&[]).to_vec();
    let r = match args.first().map(String::as_str) {
        Some("pack") => cmd_pack(&rest),
        Some("verify") => cmd_verify(&rest),
        Some("stats") => cmd_stats(&rest),
        Some("weapon-model") => weapon::cmd(&rest, DEFAULT_GAME),
        Some("vehicle-model") => vehicle::cmd(&rest, DEFAULT_GAME),
        Some("armed-vehicle-model") => armedveh::cmd(&rest, DEFAULT_GAME),
        Some("gunner-pose") => gunner::cmd(&rest, DEFAULT_GAME),
        Some(c) if c.starts_with("vehweapon-") => vehweapon::cmd(c, &rest, DEFAULT_GAME),
        Some("character-model") => character::cmd(&rest, DEFAULT_GAME),
        Some("ui-icon") => uiicon::cmd(&rest, DEFAULT_GAME),
        Some("anim-retarget") => anim_retarget::cmd(&rest, DEFAULT_GAME),
        Some("anim-mirror") => anim_mirror::cmd(&rest, DEFAULT_GAME),
        Some("anim-info") => anim_res::cmd_info(&rest, DEFAULT_GAME),
        Some("anim-banks") => anim_res::cmd_banks(&rest, DEFAULT_GAME),
        Some("anim-roundtrip") => anim_res::cmd_roundtrip(&rest, DEFAULT_GAME),
        Some("anim-survey") => anim_res::cmd_survey(&rest, DEFAULT_GAME),
        Some("anim-bankrefs") => anim_res::cmd_bankrefs(&rest, DEFAULT_GAME),
        Some("anim-rawpf") => anim_res::cmd_rawpf(&rest, DEFAULT_GAME),
        Some("anim-object-clips") => anim_retarget::cmd_object(&rest, DEFAULT_GAME),
        Some("audio-bank") => audiobank::cmd_bank(&rest, DEFAULT_GAME),
        Some("audio-info") => audiobank::cmd_info(&rest, DEFAULT_GAME),
        Some("hash") => {
            for p in &rest {
                println!("{:08X}  {p}", bigfile::path_uid(p));
            }
            Ok(())
        }
        _ => Err("usage: sdpack pack|verify|hash|stats|weapon-model|ui-icon ... (see src/main.rs header)".into()),
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("error: {e}");
            ExitCode::FAILURE
        }
    }
}
