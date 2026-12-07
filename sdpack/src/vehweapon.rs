//! Vehicle-mounted weapons (tank, armed Sturmwagen): research dumps + build steps.
//! See specs/VEHICLE_WEAPONS.md.
//!
//!   sdpack vehweapon-act <Name.act>... [--archives Global,Game] [--game <dir>] [--port <port dir>] [--out <txt>] [--dict <txt>]
//!       dumps ActionTree resources (Global archive) with every track's raw fields, qSymbols
//!       resolved against the port's symbol dictionary, its names.tsv, RTTI class names, and the
//!       words in --dict (each line hashed with hash32 and hash32_upper).
//!
//! Read-only on the install.

use sd_data::actiontree::ActionTree;
use sd_data::bigfile::BigFile;
use sd_data::chunk;
use sd_data::hash::{hash32, hash32_upper};
use std::collections::{HashMap, HashSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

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

struct Dict {
    sym: HashMap<u32, String>,
    cls: HashMap<u32, String>,
    req: Vec<String>,
}

fn load_dict(port: &Path, extra: Option<&str>) -> Dict {
    let mut sym = HashMap::new();
    if let Ok(s) = std::fs::read_to_string(port.join("third_party/QSymbolsDictionary/QSymbolsDictionary_list.txt")) {
        for l in s.lines() {
            if let Some((u, n)) = l.split_once(' ') {
                if let Ok(u) = u32::from_str_radix(u.trim_start_matches("0x"), 16) {
                    sym.insert(u, n.trim().to_string());
                }
            }
        }
    }
    if let Ok(s) = std::fs::read_to_string(port.join("cache/names.tsv")) {
        for l in s.lines() {
            let f: Vec<&str> = l.split('\t').collect();
            if f.len() >= 5 {
                if let Ok(u) = u32::from_str_radix(f[1], 16) {
                    sym.entry(u).or_insert_with(|| f[4].to_string());
                }
                sym.entry(hash32_upper(f[4])).or_insert_with(|| f[4].to_string());
            }
        }
    }
    if let Some(p) = extra {
        if let Ok(s) = std::fs::read_to_string(p) {
            for l in s.lines().map(str::trim).filter(|l| !l.is_empty()) {
                sym.entry(hash32(l)).or_insert_with(|| l.to_string());
                sym.entry(hash32_upper(l)).or_insert_with(|| format!("{l} (upper)"));
            }
        }
    }
    let mut cls = HashMap::new();
    if let Ok(s) = std::fs::read_to_string(port.join("cache/rtti_classes.txt")) {
        for n in s.lines() {
            cls.insert(hash32(n), n.to_string());
            cls.entry(hash32_upper(n)).or_insert_with(|| n.to_string());
        }
    }
    let mut req = Vec::new();
    if let Ok(d) = std::fs::read_dir(port.join("cache/xml")) {
        if let Some(p) = d.filter_map(|e| e.ok()).map(|e| e.path()).find(|p| p.to_string_lossy().contains("acti_equestenum")) {
            let s = std::fs::read_to_string(p).unwrap_or_default();
            req = s.split("<ActionRequestEnum name=\"").skip(1).filter_map(|x| x.split('"').next()).map(String::from).collect();
        }
    }
    Dict { sym, cls, req }
}

fn dump_tree(t: &ActionTree, d: &Dict, out: &mut String) {
    let cname = |u: u32| d.cls.get(&u).cloned().unwrap_or_else(|| format!("#{u:08X}"));
    let offs: Vec<usize> = t.objects.keys().copied().collect();
    let obj_end = |o: usize| -> usize {
        let i = offs.partition_point(|&x| x <= o);
        offs.get(i).copied().unwrap_or(o + 0x80).min(o + 0x140)
    };
    let fields = |o: usize, out: &mut String, ind: &str| {
        let end = obj_end(o);
        let mut s = o + 8;
        while s + 8 <= end {
            let lo = t.rd.u32(s).unwrap_or(0);
            let hi = t.rd.u32(s + 4).unwrap_or(0);
            let mut note = String::new();
            for (k, v) in [(0usize, lo), (4, hi)] {
                // small values are counts / indices / enum values, not symbols
                if let Some(n) = d.sym.get(&v).filter(|_| v >= 0x10000) {
                    let _ = write!(note, " [+{:#x} sym {n}]", s - o + k);
                }
                let f = f32::from_bits(v);
                if v != 0 && f.is_finite() && f.abs() > 1e-4 && f.abs() < 1e5 && (f * 1000.0).fract().abs() < 1e-3 {
                    let _ = write!(note, " [+{:#x} f {f}]", s - o + k);
                }
            }
            if let Some(p) = t.rd.rel(s) {
                if let Some(&u) = t.objects.get(&p) {
                    let _ = write!(note, " -> obj {} @{p:#x}", cname(u));
                } else if let Some(st) = t.rd.cstr(p).filter(|x| x.len() >= 3 && x.len() < 120 && x.bytes().all(|c| (32..127).contains(&c))) {
                    let _ = write!(note, " -> str \"{st}\"");
                } else {
                    let _ = write!(note, " -> data @{p:#x}");
                }
            }
            let _ = writeln!(out, "{ind}    +{:#04x} {lo:08x} {hi:08x}{note}", s - o);
            s += 8;
        }
    };
    fn rec(t: &ActionTree, d: &Dict, node: usize, depth: usize, out: &mut String, seen: &mut HashSet<usize>, fields: &dyn Fn(usize, &mut String, &str)) {
        if depth > 60 || !seen.insert(node) {
            return;
        }
        let cname = |u: u32| d.cls.get(&u).cloned().unwrap_or_else(|| format!("#{u:08X}"));
        let id = t.node_id(node);
        let nm = d.sym.get(&id).cloned().unwrap_or_else(|| format!("#{id:08X}"));
        let cl = t.class_of(node).map(cname).unwrap_or_else(|| "?".into());
        let ind = "  ".repeat(depth);
        let _ = writeln!(out, "{ind}{nm} [{cl}] @{node:#x}");
        for c in t.conditions(node) {
            let cn = t.class_of(c).map(cname).unwrap_or_else(|| "?".into());
            let extra = if cn == "ActionRequestCondition" {
                let r = t.request_of(c) as usize;
                format!(" Request({})", d.req.get(r).cloned().unwrap_or_else(|| r.to_string()))
            } else {
                String::new()
            };
            let _ = writeln!(out, "{ind}  ? {cn}{extra} @{c:#x}");
            fields(c, out, &ind);
            if cn == "ConditionGroup" {
                for g in t.group_items(c) {
                    let gn = t.class_of(g).map(cname).unwrap_or_default();
                    let _ = writeln!(out, "{ind}    ?? {gn} @{g:#x}");
                    fields(g, out, &format!("{ind}  "));
                }
            }
        }
        for tr in t.tracks(node) {
            let tc = t.class_of(tr).map(cname).unwrap_or_else(|| "?".into());
            let (tb, te) = t.track_times(tr);
            let _ = writeln!(out, "{ind}  ~ {tc} t[{tb:.2},{te:.2}] @{tr:#x}");
            fields(tr, out, &ind);
        }
        for ch in t.children(node) {
            rec(t, d, ch, depth + 1, out, seen, fields);
        }
        if cl == "ActionNodeFileReference" {
            let path = t.rd.binstr(node + 0x50).unwrap_or_default();
            let _ = writeln!(out, "{ind}  => file {path}");
        }
    }
    if let Some(r) = t.root {
        rec(t, d, r, 0, out, &mut HashSet::new(), &fields);
    }
}

/// `sdpack vehweapon-act`: dump named ActionTree resources from the Global archive.
pub fn cmd_act(args: &[String], game_default: &str) -> Result<(), String> {
    let names = positional(args);
    if names.is_empty() {
        return Err("vehweapon-act: give one or more tree names (e.g. Vehicle.act Turret.act)".into());
    }
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let port = PathBuf::from(arg(args, "--port").unwrap_or_else(|| r"D:\Games\gamesfordecomp\ports\sleepingdogs".into()));
    let d = load_dict(&port, arg(args, "--dict").as_deref());
    let mut out = String::new();
    let mut found = 0;
    let arcs: Vec<String> = arg(args, "--archives").map(|a| a.split(',').map(String::from).collect()).unwrap_or_else(|| vec!["Global".into()]);
    let mut left: HashSet<String> = names.iter().map(|n| n.to_ascii_lowercase()).collect();
    for arc in &arcs {
        if left.is_empty() {
            break;
        }
        let Ok(b) = BigFile::open(game.join(arc)) else { continue };
        for e in &b.entries {
            let Ok(data) = b.read(e) else { continue };
            let Ok(cs) = chunk::walk(&data) else { continue };
            for c in &cs {
                let Ok(Some(t)) = ActionTree::parse(c) else { continue };
                if !names.iter().any(|n| n.eq_ignore_ascii_case(&t.name)) {
                    continue;
                }
                found += 1;
                left.remove(&t.name.to_ascii_lowercase());
                let _ = writeln!(out, "##### {} in {arc} entry {:08X} ({} objects)", t.name, e.uid, t.objects.len());
                dump_tree(&t, &d, &mut out);
            }
        }
    }
    match arg(args, "--out") {
        Some(p) => std::fs::write(&p, &out).map_err(|e| format!("{p}: {e}"))?,
        None => print!("{out}"),
    }
    eprintln!("vehweapon-act: {found} trees dumped");
    if found == 0 {
        return Err("no matching ActionTree resource".into());
    }
    Ok(())
}

/// subcommand dispatch (`sdpack vehweapon-*`)
pub fn cmd(sub: &str, args: &[String], game_default: &str) -> Result<(), String> {
    match sub {
        "vehweapon-act" => cmd_act(args, game_default),
        "vehweapon-meshstats" => cmd_meshstats(args, game_default),
        "vehweapon-gunrig" => cmd_gunrig(args, game_default),
        _ => Err(format!("unknown subcommand {sub} (vehweapon-act)")),
    }
}

/// `sdpack vehweapon-meshstats`: per stock vehicle body model (*_MT00_BODY_A / _MT01_): mesh count
/// and distinct vertex groups (first vertex buffer uid) - limits the engine's per-model tables have.
pub fn cmd_meshstats(args: &[String], game_default: &str) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let b = BigFile::open(game.join("Vehicles")).map_err(|e| e.to_string())?;
    let (mut maxm, mut maxg) = ((0, String::new()), (0, String::new()));
    let mut hist: std::collections::BTreeMap<usize, usize> = Default::default();
    for e in &b.entries {
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in &cs {
            let Some(n) = c.resource_name() else { continue };
            if !n.to_ascii_uppercase().ends_with("_MT00_BODY_A") {
                continue;
            }
            let Some(m) = sd_data::model::Model::parse(c) else { continue };
            let groups: HashSet<u32> = m.meshes.iter().map(|x| x.vertex_buffer_uids[0]).collect();
            *hist.entry(m.meshes.len()).or_default() += 1;
            if m.meshes.len() > maxm.0 {
                maxm = (m.meshes.len(), n.to_string());
            }
            if groups.len() > maxg.0 {
                maxg = (groups.len(), n.to_string());
            }
        }
    }
    println!("mesh count histogram {hist:?}");
    println!("max meshes {} ({}), max vertex groups {} ({})", maxm.0, maxm.1, maxg.0, maxg.1);
    Ok(())
}

/// `sdpack vehweapon-gunrig --base AssaultRifle001 --name TANKGUN001 --muzzle-forward 3.6
///     --path Data\Mods\Tank\TankGunRig --out <src> [--game <dir>]`
/// A copy of a stock weapon rig (Data\Props_New\PropRigs.bin) under a new name whose `Muzzle`
/// bone sits `--muzzle-forward` metres further along the barrel (-Y of the weapon rig). The
/// hidden vehicle-mounted gun rides in the driver's / gunner's hand; its projectiles start at
/// Muzzle (ProjectileSpawnBoneName), i.e. inside the tank hull, where they hit the vehicle's own
/// collision (in-game: sound + ammo, no shell). With the muzzle moved out of the hull they start
/// outside it. Same bones / ModelMap (the stock model parts still bind), inverse binds refitted.
pub fn cmd_gunrig(args: &[String], game_default: &str) -> Result<(), String> {
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let base = arg(args, "--base").unwrap_or_else(|| "AssaultRifle001".into());
    let name = arg(args, "--name").ok_or("--name")?.to_ascii_uppercase();
    let fwd: f32 = arg(args, "--muzzle-forward").ok_or("--muzzle-forward <m>")?.parse().map_err(|_| "bad --muzzle-forward")?;
    let path = arg(args, "--path").ok_or("--path Data\\Mods\\..\\Name")?;
    let out = PathBuf::from(arg(args, "--out").ok_or("--out <src dir>")?);
    let b = BigFile::open(game.join("Characters")).map_err(|e| e.to_string())?;
    let uid = sd_data::bigfile::path_uid("Data\\Props_New\\PropRigs.bin");
    let d = b.read(b.find(uid).ok_or("PropRigs.bin not found")?).map_err(|e| e.to_string())?;
    let cs = chunk::walk(&d).map_err(|e| format!("{e:?}"))?;
    let rc = cs.iter().find(|c| c.uid == crate::weapon::CHUNK_RIG && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(&base))).ok_or(format!("rig {base} not in PropRigs.bin"))?;
    let rig = sd_data::rig::Rig::parse(rc)?.ok_or("rig parse")?;
    let ms = rig.skeleton.model_space();
    let mi = rig.skeleton.bones.iter().position(|n| n == "Muzzle").ok_or("rig has no Muzzle")?;
    let m0 = [ms[mi][3][0], ms[mi][3][1], ms[mi][3][2]];
    let m1 = [m0[0], m0[1] - fwd, m0[2]];
    let mut targets: std::collections::BTreeMap<&'static str, [f32; 3]> = Default::default();
    targets.insert("Muzzle", m1);
    let ident = crate::armedveh::Affine { a: [1.0; 3], b: [0.0; 3] };
    let fit = crate::armedveh::fit_rig(rc, &name, &targets, &Default::default(), &Default::default(), &ident)?;
    for l in &fit.report {
        println!("{l}");
    }
    let file = crate::weapon::chunk_bytes(crate::weapon::CHUNK_RIG, fit.payload.clone());
    // read back: same bones, Muzzle moved, everything else unchanged
    let back = chunk::walk(&file).map_err(|e| format!("{e:?}"))?;
    let r2 = sd_data::rig::Rig::parse(&back[0])?.ok_or("read-back rig")?;
    let ms2 = r2.skeleton.model_space();
    let moved = (0..ms.len()).filter(|&i| (0..3).any(|k| (ms[i][3][k] - ms2[i][3][k]).abs() > 1e-5)).count();
    if r2.skeleton.bones != rig.skeleton.bones || moved != 1 || (ms2[mi][3][1] - m1[1]).abs() > 1e-4 {
        return Err(format!("GUNRIG_VERIFY FAILED ({moved} bones moved)"));
    }
    let stock = crate::stockres::load(&game)?;
    if stock.check(crate::weapon::CHUNK_RIG, sd_data::hash::hash32_upper(&name)).0 || stock.check(crate::weapon::CHUNK_RIG, sd_data::hash::hash32(&name)).0 {
        return Err(format!("rig name {name} exists in stock"));
    }
    let f = crate::weapon::out_file(&out, &format!("{path}.perm.bin"));
    std::fs::create_dir_all(f.parent().unwrap()).map_err(|e| e.to_string())?;
    std::fs::write(&f, &file).map_err(|e| e.to_string())?;
    let tf = crate::weapon::out_file(&out, &format!("{path}.temp.bin"));
    std::fs::write(&tf, []).map_err(|e| e.to_string())?;
    println!("rig {name} (from {base}): Muzzle ({:.3} {:.3} {:.3}) -> ({:.3} {:.3} {:.3}); wrote {} ({} bytes)", m0[0], m0[1], m0[2], m1[0], m1[1], m1[2], f.display(), file.len());
    println!("GUNRIG_VERIFY PASSED");
    Ok(())
}
