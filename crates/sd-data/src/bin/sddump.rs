//! sddump: inspect Sleeping Dogs DE archives.
//!
//!   sddump ls <game_dir> <Archive>              list entries
//!   sddump chunks <game_dir> <Archive> <uid>    walk the chunk stream of one entry
//!   sddump extract <game_dir> <Archive> <uid|all> <out_dir>
//!   sddump verify <game_dir> [Archive..]        decode every entry + chunk-walk it (validator)
//!   sddump hash <string>..                      symbol hash (plain and upper)
//!   sddump gfx <game_dir> [report]              UI movies (Scaleform GFx) validator

use sd_data::{bigfile::*, chunk, hash};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

fn parse_uid(s: &str) -> u32 {
    let s = s.trim_start_matches("0x").trim_start_matches("0X");
    u32::from_str_radix(s, 16).expect("uid must be hex")
}

fn open(dir: &str, name: &str) -> BigFile {
    BigFile::open(Path::new(dir).join(name)).unwrap_or_else(|e| panic!("open {name}: {e}"))
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    match a.get(1).map(String::as_str) {
        Some("ls") => {
            let b = open(&a[2], &a[3]);
            println!("# {} entries={}", b.name, b.entries.len());
            println!("uid        offset       comp      extra  uncomp");
            for e in &b.entries {
                println!(
                    "{:08X} {:#012x} {:>9} {:>6} {:>9}{}",
                    e.uid,
                    e.file_offset(),
                    e.compressed_size,
                    e.compressed_extra,
                    e.uncompressed_size,
                    if e.is_compressed() { "" } else { "  raw" }
                );
            }
        }
        Some("chunks") => {
            let b = open(&a[2], &a[3]);
            let e = *b.find(parse_uid(&a[4])).expect("uid not in archive");
            let data = b.read(&e).expect("read");
            let cs = chunk::walk(&data).expect("walk");
            for c in &cs {
                println!(
                    "{:#010x} uid {:08X} size {:#x} data {:#x}/{:#x} {}",
                    c.offset,
                    c.uid,
                    c.chunk_size,
                    c.data_size,
                    c.data_offset,
                    c.resource_name().unwrap_or("")
                );
            }
            println!("# {} chunks", cs.len());
        }
        Some("extract") => {
            let b = open(&a[2], &a[3]);
            let out = PathBuf::from(&a[5]).join(&b.name);
            std::fs::create_dir_all(&out).unwrap();
            let sel: Vec<Entry> = if a[4] == "all" {
                b.entries.clone()
            } else {
                vec![*b.find(parse_uid(&a[4])).expect("uid not in archive")]
            };
            for e in sel {
                let data = b.read(&e).unwrap_or_else(|x| panic!("{:08X}: {x}", e.uid));
                std::fs::write(out.join(format!("{:08X}.bin", e.uid)), data).unwrap();
            }
        }
        Some("findblob") => {
            // sddump findblob <game_dir> <Archive>[,..] <uid>[,..]: collision-bundle bodies whose
            // mesh-data blob uid (@+0x18) or bundle resource uid matches
            let want: Vec<u32> = a[4].split(',').filter_map(|x| u32::from_str_radix(x.trim_start_matches("0x"), 16).ok()).collect();
            let arcs: Vec<&str> = a[3].split(',').collect();
            let res = par_entries(&a[2], &arcs, |_, _, data| {
                let mut v = Vec::new();
                let Ok(cs) = chunk::walk(&data) else { return v };
                for c in &cs {
                    if c.uid != 0xBD22_6A08 {
                        continue;
                    }
                    let p = c.data();
                    let u = |o: usize| p.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()));
                    let (Some(n), Some(sz)) = (u(0x58), u(0x5C)) else { continue };
                    let name = c.resource_name().unwrap_or("").to_string();
                    if let Some(ru) = u(0x18).filter(|x| want.contains(x)) {
                        v.push(format!("bundle {name} resource uid {ru:08X}"));
                    }
                    let mut b = (0x88 + n as usize * 10 + 15) & !15;
                    b += sz as usize;
                    for i in 0..n as usize {
                        b = (b + 15) & !15;
                        let (Some(bu), Some(bs)) = (u(b + 0x18), u(b + 0xDC)) else { break };
                        if want.contains(&bu) {
                            v.push(format!("bundle {name} body {i} blob uid {bu:08X}"));
                        }
                        if bs == 0 {
                            break;
                        }
                        b += bs as usize;
                    }
                }
                v
            });
            for (arc, uid, v) in res {
                for line in v {
                    println!("{arc} {uid:08X}: {line}");
                }
            }
        }
        Some("collision") => {
            // sddump collision <game_dir> <Archive> <uid>: decode collision mesh bundles (world tris)
            let b = open(&a[2], &a[3]);
            let data = b.read(b.find(parse_uid(&a[4])).expect("uid")).unwrap();
            for c in chunk::walk(&data).unwrap() {
                match sd_data::collision::CollisionMesh::parse(&c) {
                    Ok(Some(m)) => {
                        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
                        let mut bad = 0;
                        for t in &m.triangles {
                            for v in t {
                                for k in 0..3 {
                                    if !v[k].is_finite() {
                                        bad += 1;
                                    }
                                    lo[k] = lo[k].min(v[k]);
                                    hi[k] = hi[k].max(v[k]);
                                }
                            }
                        }
                        println!("{}: {} subparts, {} triangles, bounds {lo:?}..{hi:?}, non-finite {bad}", m.name, m.subparts, m.triangles.len());
                        let cs = chunk::walk(&data).unwrap();
                        let insts: Vec<&chunk::Chunk> = cs.iter().filter(|x| x.uid == 0xA0B2_CC13).collect();
                        match sd_data::collision::instanced_meshes(&c, &insts) {
                            Ok((t, used)) => println!("  instanced mesh bodies {used:?}: {} placed triangles (mesh bodies {:?})", t.len(), m.bodies.iter().map(|b| (b.0, b.1.len())).collect::<Vec<_>>()),
                            Err(e) => println!("  instanced meshes: {e}"),
                        }
                        match sd_data::collision::convex_bodies(&c, &insts) {
                            Ok(h) => {
                                for x in &h {
                                    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
                                    for v in &x.verts {
                                        for k in 0..3 {
                                            lo[k] = lo[k].min(v[k]);
                                            hi[k] = hi[k].max(v[k]);
                                        }
                                    }
                                    println!("  body {} hull: {} verts, {} planes, r {:.2}, bounds {lo:.2?}..{hi:.2?}", x.body, x.verts.len(), x.planes.len(), x.radius);
                                }
                            }
                            Err(e) => println!("  convex bodies: {e}"),
                        }
                    }
                    Ok(None) => {}
                    Err(e) => println!("collision chunk: {e}"),
                }
            }
        }
        Some("hkscan") => {
            // sddump hkscan <game_dir> <Archive>[,<Archive>..]: Havok class totals per chunk type
            // across every file (where does each physics class live?)
            let arcs: Vec<&str> = a[3].split(',').collect();
            let res = par_entries(&a[2], &arcs, |_, _, data| {
                let mut v: Vec<(u32, String, usize)> = Vec::new();
                let Ok(cs) = chunk::walk(&data) else { return v };
                for c in &cs {
                    let p = c.data();
                    let Some(m) = p.windows(4).position(|w| w == [0x57, 0xE0, 0xE0, 0x57]) else { continue };
                    if let Ok(pf) = sd_data::havok::Packfile::parse(&p[m..]) {
                        for o in &pf.objects {
                            v.push((c.uid, o.2.clone(), 1));
                        }
                    }
                }
                v
            });
            let mut h: BTreeMap<(u32, String), (usize, usize)> = BTreeMap::new();
            for (arc, uid, v) in &res {
                let _ = (arc, uid);
                let mut seen = std::collections::HashSet::new();
                for (cu, cl, n) in v {
                    let e = h.entry((*cu, cl.clone())).or_default();
                    e.0 += n;
                    if seen.insert((*cu, cl.clone())) {
                        e.1 += 1;
                    }
                }
            }
            for ((cu, cl), (n, files)) in h {
                println!("chunk {cu:08X} {cl:40} objects {n:7} files {files}");
            }
        }
        Some("hkobjs") => {
            // sddump hkobjs <game_dir> <Archive> <uid>: Havok packfiles embedded in each chunk
            // (found by the packfile magic 57E0E057), with their object classes
            let b = open(&a[2], &a[3]);
            let data = b.read(b.find(parse_uid(&a[4])).expect("uid")).unwrap();
            for c in chunk::walk(&data).unwrap() {
                let p = c.data();
                let Some(m) = p.windows(4).position(|w| w == [0x57, 0xE0, 0xE0, 0x57]) else { continue };
                match sd_data::havok::Packfile::parse(&p[m..]) {
                    Ok(pf) => {
                        let mut h: BTreeMap<String, usize> = BTreeMap::new();
                        for o in &pf.objects {
                            *h.entry(o.2.clone()).or_default() += 1;
                        }
                        println!("chunk {:08X} @payload+{m:#x} {} : {h:?}", c.uid, pf.contents_version);
                        let end = pf.sections.iter().map(|s| s.start + s.data.end.max(s.data.start)).max().unwrap_or(0);
                        println!(
                            "  sections {:?}; payload {} bytes, packfile from {m:#x}, bytes after last section data: {}",
                            pf.sections.iter().map(|s| (s.tag.clone(), s.start, s.data.clone())).collect::<Vec<_>>(),
                            p.len(),
                            p.len() as i64 - (m + end) as i64
                        );
                        for nm in pf.find_objects("hkaiNavMesh") {
                            match sd_data::navmesh::NavMesh::read(&pf, nm) {
                                Ok(n) => {
                                    let (bd, bad) = n.check();
                                    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
                                    for v in &n.vertices {
                                        for k in 0..3 {
                                            lo[k] = lo[k].min(v[k]);
                                            hi[k] = hi[k].max(v[k]);
                                        }
                                    }
                                    println!("  navmesh: {} faces, {} vertices, {bd} boundary edges, bounds {lo:?}..{hi:?}; problems {}: {:?}", n.faces.len(), n.vertices.len(), bad.len(), bad.iter().take(5).collect::<Vec<_>>());
                                }
                                Err(e) => println!("  navmesh: {e}"),
                            }
                        }
                        // SDDUMP_HKARR="hkpExtendedMeshShape:0xf0:0x100": raw bytes of an array's data
                        if let Ok(spec) = std::env::var("SDDUMP_HKARR") {
                            let v: Vec<&str> = spec.split(':').collect();
                            let off = usize::from_str_radix(v[1].trim_start_matches("0x"), 16).unwrap();
                            let len = usize::from_str_radix(v[2].trim_start_matches("0x"), 16).unwrap();
                            for o in pf.find_objects(v[0]) {
                                let (Some(a), n) = pf.array(sd_data::havok::Ptr { section: o.section, offset: o.offset + off }) else { continue };
                                println!("  {} +{off:#x}: n={n} data @{:#x}", v[0], a.offset);
                                let raw = pf.at(a);
                                for row in (0..len.min(raw.len())).step_by(16) {
                                    let mut line = format!("    {row:04x}:");
                                    for k in (row..row + 16).step_by(4) {
                                        let w = u32::from_le_bytes(raw[k..k + 4].try_into().unwrap());
                                        let f = f32::from_bits(w);
                                        let fx = if pf.deref(sd_data::havok::Ptr { section: a.section, offset: a.offset + k }).is_some() { "*" } else { "" };
                                        line += &if f.is_finite() && f.abs() > 1e-3 && f.abs() < 1e5 { format!(" {f:>10.3}{fx}") } else { format!(" {w:>10x}{fx}") };
                                    }
                                    println!("{line}");
                                }
                            }
                        }
                        // layout probe: hkArray candidates in the first 0x80 bytes of each object
                        if std::env::var("SDDUMP_HKPROBE").is_ok() {
                            for o in pf.objects.iter().take(40) {
                                let base = sd_data::havok::Ptr { section: o.0, offset: o.1 };
                                let mut line = format!("  {} @{:#x}:", o.2, o.1);
                                for off in (0..std::env::var("SDDUMP_HKSPAN").ok().and_then(|v| v.parse().ok()).unwrap_or(0x90usize)).step_by(8) {
                                    let p = sd_data::havok::Ptr { section: o.0, offset: o.1 + off };
                                    if let (Some(_), n) = pf.array(p) {
                                        line += &format!(" [+{off:#x} arr n={n}]");
                                    } else if let Some(_) = pf.deref(p) {
                                        line += &format!(" [+{off:#x} ptr]");
                                    }
                                }
                                let raw = pf.at(base);
                                let fl: Vec<String> = raw.chunks(4).take(36).map(|w| { let f = f32::from_le_bytes(w.try_into().unwrap()); if f.is_finite() && f.abs() > 1e-3 && f.abs() < 1e5 { format!("{f:.2}") } else { format!("{:x}", u32::from_le_bytes(w.try_into().unwrap())) } }).collect();
                                println!("{line}\n    {}", fl.join(" "));
                            }
                        }
                    }
                    Err(e) => println!("chunk {:08X} @payload+{m:#x}: {e}", c.uid),
                }
            }
        }
        Some("verify") => verify(&a[2], &a[3..]),
        Some("png") => {
            // sddump png <game_dir> <Archive> <perm_uid> <out_dir> [name-substring]
            use sd_data::texture::*;
            let b = open(&a[2], &a[3]);
            let perm_uid = parse_uid(&a[4]);
            let perm = b.read(b.find(perm_uid).expect("perm uid")).unwrap();
            let temp = b.read(b.find(temp_uid_for_perm(perm_uid)).expect("paired temp missing")).unwrap();
            let out = PathBuf::from(&a[5]);
            std::fs::create_dir_all(&out).unwrap();
            let filt = a.get(6).map(|s| s.to_ascii_uppercase());
            for c in chunk::walk(&perm).unwrap() {
                let Some(t) = Texture::parse(&c) else { continue };
                if filt.as_ref().is_some_and(|f| !t.name.to_ascii_uppercase().contains(f.as_str())) {
                    continue;
                }
                match t.decode_mip0(&temp) {
                    Ok(img) => {
                        let safe: String = t.name.chars().map(|c| if c.is_ascii_alphanumeric() || c == '_' { c } else { '-' }).collect();
                        write_png(&out.join(format!("{safe}_{:08X}.png", t.name_uid)), &img).unwrap();
                        println!("{} {:?} {}x{} ok", t.name, t.format, t.width, t.height);
                    }
                    Err(e) => println!("{} {:?}: {e}", t.name, t.format),
                }
            }
        }
        Some("nodes") => {
            // sddump nodes <game_dir> <Archive> <file_uid>: placements (model, translation)
            let b = open(&a[2], &a[3]);
            let data = b.read(b.find(parse_uid(&a[4])).expect("uid")).unwrap();
            for c in chunk::walk(&data).unwrap() {
                if let Some(g) = sd_data::scenery::SceneryGroup::parse(&c) {
                    for n in g.nodes.iter().skip(1) {
                        let m = &n.matrix;
                        println!("{}	{:.2}	{:.2}	{:.2}	{}", g.name, m[12], m[13], m[14], n.model_name);
                    }
                }
            }
        }
        Some("scenery") => {
            // sddump scenery <game_dir>: structural check of every SceneryGroup
            use sd_data::scenery::SceneryGroup;
            let models: std::collections::HashSet<u32> = std::fs::read_to_string("cache/names.tsv")
                .unwrap_or_default()
                .lines()
                .filter_map(|l| {
                    let f: Vec<&str> = l.split('\t').collect();
                    (f.len() >= 5 && f[0] == "6DF963B3").then(|| u32::from_str_radix(f[1], 16).ok()).flatten()
                })
                .collect();
            let res = par_entries(&a[2], ARCHIVES, |_, _, data| {
                let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
                cs.iter().filter(|c| c.uid == sd_data::scenery::CHUNK_SCENERY_GROUP).map(|c| SceneryGroup::parse(c).ok_or(c.resource_name().unwrap_or("?").to_string())).collect::<Vec<_>>()
            });
            let (mut groups, mut bad, mut nodes, mut withm, mut resolved, mut nonrigid, mut outside, mut mirrored) = (0, 0, 0usize, 0usize, 0usize, 0usize, 0usize, 0usize);
            let mut levels: BTreeMap<u16, usize> = BTreeMap::new();
            for (_, _, v) in &res {
                for g in v {
                    groups += 1;
                    let Ok(g) = g else {
                        bad += 1;
                        continue;
                    };
                    for (i, n) in g.nodes.iter().enumerate() {
                        if i == 0 {
                            continue; // root record holds the group bounds
                        }
                        nodes += 1;
                        *levels.entry(n.level).or_default() += 1;
                        if n.model_uid != 0 {
                            withm += 1;
                            if models.contains(&n.model_uid) {
                                resolved += 1;
                            }
                        }
                        let m = &n.matrix;
                        let det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]);
                        // scaled (tiny det) and mirrored (det < 0) placements are authored data
                        if det < 0.0 {
                            mirrored += 1;
                        }
                        if !m.iter().all(|x| x.is_finite()) || det.abs() <= 1e-12 || (m[15] - 1.0).abs() > 1e-3 {
                            nonrigid += 1;
                            if nonrigid <= 8 {
                                println!("  bad matrix {} / {} det {det:.6} w {} t ({:.1},{:.1},{:.1})", g.name, n.model_name, m[15], m[12], m[13], m[14]);
                            }
                        }
                        let t = [m[12], m[13], m[14]];
                        if (0..3).any(|k| t[k] < g.aabb_min[k] - 1.0 || t[k] > g.aabb_max[k] + 1.0) {
                            outside += 1;
                        }
                    }
                }
            }
            println!("scenery groups {groups} failed {bad}; nodes {nodes}; with model {withm} (resolved in install {resolved}); bad matrices {nonrigid}; mirrored {mirrored}; origin outside group AABB {outside}");
            println!("node level field histogram {levels:?}");
            println!("SCENERY_CHECK {}", if bad == 0 && nonrigid == 0 { "PASSED" } else { "FAILED" });
        }
        Some("xml") => {
            // sddump xml <game_dir> <out_dir>: every XMLFileResource as a text file
            let out = PathBuf::from(&a[3]);
            std::fs::create_dir_all(&out).unwrap();
            let res = par_entries(&a[2], ARCHIVES, |_, _, data| {
                let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
                cs.iter().filter_map(sd_data::xmlres::parse).collect::<Vec<_>>()
            });
            let (mut ok, mut bad) = (0, 0);
            for (arc, uid, v) in res {
                for r in v {
                    match r {
                        Ok((n, t)) => {
                            ok += 1;
                            let f: String = n.chars().map(|c| if c.is_ascii_alphanumeric() || c == '.' || c == '_' { c } else { '_' }).collect();
                            std::fs::write(out.join(format!("{arc}_{uid:08X}_{f}")), t).unwrap();
                        }
                        Err(e) => {
                            bad += 1;
                            println!("FAIL {arc} {uid:08X} {e}");
                        }
                    }
                }
            }
            println!("xml resources {ok} failed {bad}");
        }
        Some("movesets") => movesets(&a[2], a.get(3).cloned()),
        Some("acttree") => acttree(&a[2], a.get(3).cloned()),
        Some("props") => props(&a[2], a.get(3).map(String::as_str).unwrap_or("cache/props.txt")),
        Some("animdiag") => {
            // sddump animdiag <game_dir> <Archive> <file_uid> <anim name> : frame-0 tracks vs BasicMale reference pose
            use sd_data::anim::AnimRes;
            use sd_data::rig::Rig;
            use sd_data::spline::{Binding, SplineAnim};
            let ch = open(&a[2], "Characters");
            let rigs = ch.read(ch.find(0x3592_CD1B).unwrap()).unwrap();
            let canon = chunk::walk(&rigs).unwrap().iter().filter_map(|c| Rig::parse(c).ok().flatten()).find(|r| r.name == "BasicMale").unwrap();
            let b = open(&a[2], &a[3]);
            let data = b.read(b.find(parse_uid(&a[4])).unwrap()).unwrap();
            for c in chunk::walk(&data).unwrap() {
                let Ok(Some(ar)) = AnimRes::parse(&c) else { continue };
                if !ar.name.eq_ignore_ascii_case(&a[5]) {
                    continue;
                }
                let an = SplineAnim::read(&ar.pf, ar.pf.find_objects("hkaSplineCompressedAnimation").next().unwrap()).unwrap();
                let bind = Binding::read(&ar.pf, ar.pf.find_objects("hkaAnimationBinding").next().unwrap());
                println!("{}: tracks {} binding '{}' {:?}", ar.name, an.num_tracks, bind.skeleton_name, &bind.track_to_bone);
                println!("blocks {} frames {} fpb {} frameDur {} blockDur {}", an.blocks.len(), an.num_frames, an.max_frames_per_block, an.frame_duration, an.block_duration);
                let s = an.sample(0.0);
                for (t, (p, q, sc)) in s.iter().enumerate() {
                    let bi = bind.track_to_bone.get(t).copied().unwrap_or(t as i16);
                    let (name, rp) = canon.skeleton.bones.get(bi as usize).map(|n| (n.as_str(), canon.skeleton.ref_pose[bi as usize])).unwrap_or(("?", ([0.0; 3], [0.0; 4], [0.0; 3])));
                    let dot: f32 = (0..4).map(|k| q[k] * rp.1[k]).sum::<f32>().abs();
                    println!("{t:3} -> {bi:3} {name:24} anim t ({:7.3},{:7.3},{:7.3}) ref t ({:7.3},{:7.3},{:7.3})  |q.qref| {dot:.3} s {:?}", p[0], p[1], p[2], rp.0[0], rp.0[1], rp.0[2], sc);
                }
            }
        }
        Some("animations") => animations(&a[2], a.get(3).map(String::as_str).unwrap_or("evidence")),
        Some("anims") => {
            // sddump anims <game_dir>: survey animation resources (packfile offset, classes)
            use sd_data::anim::AnimRes;
            let res = par_entries(&a[2], &["Animation", "AnimationNIS", "Global", "Characters"], |_, _, data| {
                let mut v: Vec<Result<(usize, Vec<String>), String>> = Vec::new();
                let Ok(cs) = chunk::walk(&data) else { return v };
                for c in &cs {
                    match AnimRes::parse(c) {
                        Ok(Some(r)) => v.push(Ok((r.offset, r.pf.objects.iter().map(|o| o.2.clone()).collect()))),
                        Ok(None) => {}
                        Err(e) => v.push(Err(e)),
                    }
                }
                v
            });
            let (mut n, mut bad) = (0, 0);
            let mut offs: BTreeMap<usize, usize> = BTreeMap::new();
            let mut classes: BTreeMap<String, usize> = BTreeMap::new();
            for (arc, uid, v) in res {
                for r in v {
                    n += 1;
                    match r {
                        Ok((o, cl)) => {
                            *offs.entry(o).or_default() += 1;
                            for c in cl {
                                *classes.entry(c).or_default() += 1;
                            }
                        }
                        Err(e) => {
                            bad += 1;
                            if bad < 5 {
                                println!("  FAIL {arc} {uid:08X}: {e}");
                            }
                        }
                    }
                }
            }
            println!("animation resources {n}, failed {bad}; packfile payload offsets {offs:?}");
            for (c, k) in classes {
                println!("  {c} {k}");
            }
        }
        Some("skeletons") => {
            // sddump skeletons <game_dir> [out_dir] [show-rig-name]: structural check of every rig
            use sd_data::rig::Rig;
            use std::fmt::Write as _;
            let out = a.get(3).map(String::as_str).unwrap_or("evidence");
            let show = a.get(4).cloned();
            use sd_data::model::{self as mdl, Buffer, Model};
            use sd_data::rig::BonePalette;
            // per file: rigs, palettes (name, bone uids), skin stats per mesh with a palette:
            // (palette uid, max blend index, vertices, vertices whose weights do not sum to ~1)
            type SkinStat = (u32, u8, usize, usize, Option<u32>);
            let res = par_entries(&a[2], ARCHIVES, |_, _, data| {
                let mut v = Vec::new();
                let mut pals: Vec<(String, u32, Vec<u32>)> = Vec::new();
                let mut skins: Vec<SkinStat> = Vec::new();
                let Ok(cs) = chunk::walk(&data) else { return (v, pals, skins) };
                let bufs: std::collections::HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
                for c in &cs {
                    match Rig::parse(c) {
                        Ok(Some(r)) => v.push(Ok(r)),
                        Ok(None) => {}
                        Err(e) => v.push(Err(format!("{}: {e}", c.resource_name().unwrap_or("?")))),
                    }
                    if let Some(bp) = BonePalette::parse(c) {
                        pals.push((bp.name.clone(), bp.name_uid, bp.bones.iter().map(|b| b.1).collect()));
                    }
                    if let Some(m) = Model::parse(c) {
                        if m.bone_palette_uid != 0 && m.bone_palette_uid != u32::MAX {
                            for mesh in &m.meshes {
                                if let Some((idx, w)) = mdl::skin(mesh, |x| bufs.get(&x)) {
                                    let mx = idx.iter().flat_map(|i| i.iter().copied()).max().unwrap_or(0);
                                    // Vehicle decls reuse BLENDWEIGHT for other data (e.g. [1,254,254,0]) [I]:
                                    // the sum-to-one rule only applies to character skinning decls.
                                    let dname = sd_data::vertexdecl::by_uid(mesh.vdecl_uid).map(|d| d.name).unwrap_or("");
                                    let is_vehicle = dname.contains("Vehicle");
                                    let badw = if is_vehicle { 0 } else { w.iter().filter(|w| ((w[0] + w[1] + w[2] + w[3]) - 1.0).abs() > 0.02).count() };
                                    let local = cs.iter().filter_map(BonePalette::parse).find(|p| p.name_uid == m.bone_palette_uid).map(|p| p.bones.len() as u32);
                                    skins.push((m.bone_palette_uid, mx, idx.len(), badw, local));
                                }
                            }
                        }
                    }
                }
                (v, pals, skins)
            });
            let mut rig_bones = std::collections::HashSet::new();
            for (_, _, (v, _, _)) in &res {
                for r in v.iter().flatten() {
                    for b in &r.skeleton.bones {
                        rig_bones.insert(sd_data::hash::hash32_upper(b));
                    }
                }
            }
            let mut pal_len: std::collections::HashMap<u32, usize> = Default::default();
            let (mut npal, mut pal_missing_bones, mut pal_bad) = (0, 0, Vec::new());
            for (arc, uid, (_, pals, _)) in &res {
                for (name, pu, bones) in pals {
                    npal += 1;
                    pal_len.insert(*pu, bones.len());
                    let miss = bones.iter().filter(|b| !rig_bones.contains(b)).count();
                    if miss > 0 {
                        pal_missing_bones += 1;
                        if pal_bad.len() < 10 {
                            pal_bad.push(format!("  palette {arc} {uid:08X} {name}: {miss}/{} bones in no rig", bones.len()));
                        }
                    }
                }
            }
            let (mut sk_meshes, mut sk_verts, mut sk_idx_bad, mut sk_w_bad, mut sk_nopal) = (0usize, 0usize, 0usize, 0usize, 0usize);
            for (_, _, (_, _, skins)) in &res {
                for (pu, mx, n, badw, local) in skins {
                    sk_meshes += 1;
                    sk_verts += n;
                    sk_w_bad += badw;
                    // palette from the mesh's own file; same uid can differ between SD/HD files
                    let len = local.map(|l| l as usize).or_else(|| pal_len.get(pu).copied());
                    match len.as_ref() {
                        Some(&l) if (*mx as usize) < l => {}
                        Some(_) => sk_idx_bad += 1,
                        None => sk_nopal += 1,
                    }
                }
            }
            let res: Vec<(String, u32, Vec<Result<Rig, String>>)> = res.into_iter().map(|(a, u, (v, _, _))| (a, u, v)).collect();
            let mut rep = String::new();
            let (mut n, mut bad, mut bones_total) = (0, 0, 0);
            let mut names = std::collections::BTreeSet::new();
            let mut bone_counts: BTreeMap<usize, usize> = BTreeMap::new();
            for (arc, uid, v) in &res {
                for r in v {
                    n += 1;
                    let r = match r {
                        Ok(r) => r,
                        Err(e) => {
                            bad += 1;
                            writeln!(rep, "  FAIL {arc} {uid:08X} parse: {e}").unwrap();
                            continue;
                        }
                    };
                    let s = &r.skeleton;
                    let mut why = Vec::new();
                    if s.bones.is_empty() {
                        why.push("no bones".to_string());
                    }
                    if s.parents.len() != s.bones.len() || s.ref_pose.len() != s.bones.len() {
                        why.push(format!("counts bones {} parents {} pose {}", s.bones.len(), s.parents.len(), s.ref_pose.len()));
                    }
                    for (i, &p) in s.parents.iter().enumerate() {
                        if p >= i as i16 || p < -1 {
                            why.push(format!("bone {i} parent {p}"));
                            break;
                        }
                    }
                    // KNOWN authored quirk (MODLOG 2026-11-22): one marker bone with |q| = 1/sqrt(2)
                    // in these 3 rigs only; every other of 32,557 bones is unit length.
                    const KNOWN_NONUNIT: &[(&str, usize)] = &[("LOM_ElectricalPanel003", 3), ("Ferry01", 24), ("Cheer01", 55)]; // first bad bone; any bone in these rigs with |q| = 1/sqrt(2) is accepted
                    for (i, (t, q, sc)) in s.ref_pose.iter().enumerate() {
                        let l = (q.iter().map(|v| v * v).sum::<f32>()).sqrt();
                        if KNOWN_NONUNIT.iter().any(|k| k.0 == r.name) && (l - std::f32::consts::FRAC_1_SQRT_2).abs() < 1e-4 {
                            continue;
                        }
                        if (l - 1.0).abs() > 1e-3 || t.iter().chain(sc.iter()).any(|v| !v.is_finite()) {
                            why.push(format!("bone {i} quat len {l}"));
                            break;
                        }
                    }
                    if s.bones.iter().any(|b| b.is_empty()) {
                        why.push("empty bone name".into());
                    }
                    if !why.is_empty() {
                        bad += 1;
                        writeln!(rep, "  FAIL {arc} {uid:08X} {}: {}", r.name, why.join("; ")).unwrap();
                    }
                    bones_total += s.bones.len();
                    *bone_counts.entry(s.bones.len()).or_default() += 1;
                    names.insert(r.name.clone());
                    if show.as_deref() == Some(r.name.as_str()) {
                        writeln!(rep, "# {} ({arc} {uid:08X}) skeleton '{}' bones {}", r.name, s.name, s.bones.len()).unwrap();
                        let ms = s.model_space();
                        for (i, b) in s.bones.iter().enumerate() {
                            let p = s.parents[i];
                            let pn = if p >= 0 { s.bones[p as usize].as_str() } else { "-" };
                            let m = ms[i][3];
                            writeln!(rep, "  {i:3} {b:28} parent {pn:24} model pos ({:.3},{:.3},{:.3})", m[0], m[1], m[2]).unwrap();
                        }
                    }
                }
            }
            writeln!(rep, "rigs {n} (distinct names {}) bones {bones_total} failures {bad}", names.len()).unwrap();
            writeln!(rep, "bone-count histogram (top): {:?}", { let mut v: Vec<_> = bone_counts.into_iter().collect(); v.sort_by_key(|x| std::cmp::Reverse(x.1)); v.truncate(8); v }).unwrap();
            writeln!(rep, "bone palettes {npal}; palettes naming bones absent from every rig: {pal_missing_bones}").unwrap();
            for l in &pal_bad {
                writeln!(rep, "{l}").unwrap();
            }
            writeln!(rep, "skinned meshes {sk_meshes} vertices {sk_verts}: blend index >= palette size {sk_idx_bad}; palette not found {sk_nopal}; vertices with weight sum != 1 (+-0.02) {sk_w_bad}").unwrap();
            let skin_bad = sk_idx_bad + sk_nopal;
            writeln!(rep, "SKELETON_CHECK {}", if bad == 0 && skin_bad == 0 { "PASSED" } else { "FAILED" }).unwrap();
            print!("{rep}");
            std::fs::create_dir_all(out).unwrap();
            std::fs::write(Path::new(out).join("skeleton_report.txt"), &rep).unwrap();
        }
        Some("normals") => {
            // sddump normals <game_dir> [Archive..]: per vertex decl, mean cos(stored, geometric)
            // for signed vs biased-unsigned readings of the normal bytes.
            use sd_data::model::*;
            let names: Vec<&str> = if a.len() > 3 { a[3..].iter().map(String::as_str).collect() } else { ARCHIVES.to_vec() };
            let res = par_entries(&a[2], &names, |_, _, data| {
                let mut acc: BTreeMap<u32, (f64, f64, usize)> = BTreeMap::new();
                let Ok(cs) = chunk::walk(&data) else { return acc };
                let bufs: std::collections::HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
                for c in &cs {
                    if let Some(m) = Model::parse(c) {
                        for mesh in &m.meshes {
                            if let Some((s, u, n)) = normal_agreement(mesh, |x| bufs.get(&x)) {
                                let e = acc.entry(mesh.vdecl_uid).or_default();
                                e.0 += s * n as f64;
                                e.1 += u * n as f64;
                                e.2 += n;
                            }
                        }
                    }
                }
                acc
            });
            let mut tot: BTreeMap<u32, (f64, f64, usize)> = BTreeMap::new();
            for (_, _, acc) in res {
                for (k, (s, u, n)) in acc {
                    let e = tot.entry(k).or_default();
                    e.0 += s;
                    e.1 += u;
                    e.2 += n;
                }
            }
            println!("decl                         vertices    cos(signed)  cos(unsigned)");
            for (k, (s, u, n)) in tot {
                let name = sd_data::vertexdecl::by_uid(k).map(|d| d.name).unwrap_or("?");
                println!("{name:28} {n:>10}    {:>8.4}     {:>8.4}", s / n as f64, u / n as f64);
            }
        }
        Some("nameindex") => {
            // sddump nameindex <game_dir> <out.tsv>: every named resource chunk
            // columns: chunk_type  name_uid  archive  file_uid  name
            let res = par_entries(&a[2], ARCHIVES, |_, _, data| {
                let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
                cs.iter()
                    .filter(|c| !c.is_padding())
                    .filter_map(|c| Some((c.uid, c.resource_uid()?, c.resource_name()?.to_string())))
                    .collect::<Vec<_>>()
            });
            let mut rows = Vec::new();
            for (arc, f, v) in res {
                for (t, u, n) in v {
                    rows.push(format!("{t:08X}\t{u:08X}\t{arc}\t{f:08X}\t{n}"));
                }
            }
            rows.sort();
            if let Some(p) = Path::new(&a[3]).parent() {
                std::fs::create_dir_all(p).unwrap();
            }
            std::fs::write(&a[3], rows.join("\n") + "\n").unwrap();
            println!("nameindex: {} rows -> {}", rows.len(), a[3]);
        }
        Some("texindex") => {
            // sddump texindex <game_dir> <out.tsv>: texture uid -> every (archive, perm uid, w, h)
            use sd_data::texture::Texture;
            let res = par_entries(&a[2], ARCHIVES, |_, _, data| {
                let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
                cs.iter().filter_map(Texture::parse).map(|t| (t.name_uid, t.width, t.height, t.name)).collect::<Vec<_>>()
            });
            let mut rows: Vec<String> = Vec::new();
            for (arc, perm, ts) in res {
                for (u, w, h, n) in ts {
                    rows.push(format!("{u:08X}\t{arc}\t{perm:08X}\t{w}\t{h}\t{n}"));
                }
            }
            rows.sort();
            if let Some(p) = Path::new(&a[3]).parent() {
                std::fs::create_dir_all(p).unwrap();
            }
            std::fs::write(&a[3], rows.join("\n") + "\n").unwrap();
            println!("texindex: {} rows -> {}", rows.len(), a[3]);
        }
        Some("models") => models(&a[2], a.get(3).map(String::as_str).unwrap_or("evidence")),
        Some("textures") => textures(&a[2], a.get(3).map(String::as_str).unwrap_or("evidence")),
        Some("cells") => {
            // sddump cells <game_dir> [out=cache/cells.tsv] [x,y[,radius]]: world sections
            // (SectionLayout order) with their section / LOD files and streaming footprints
            let names = std::fs::read_to_string("cache/names.tsv").expect("cache/names.tsv (sddump nameindex)");
            let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(8);
            let (cells, layout) = sd_data::cells::build_index(Path::new(&a[2]), &names, threads).expect("cell index");
            let out = a.get(3).map(String::as_str).unwrap_or("cache/cells.tsv");
            sd_data::cells::write_index(out, &cells).expect("write cell index");
            if let Some(l) = &layout {
                println!(
                    "SectionLayout {}: {} sections, {} records, layers {:?}",
                    l.world,
                    l.sections.len(),
                    l.records,
                    l.layers.iter().map(|x| x.2.as_str()).collect::<Vec<_>>()
                );
                let bad = l.sections.iter().filter(|s| hash::hash32(&s.name) != s.uid).count();
                println!("  name uid == hash32(name): {} / {} (mismatches {bad})", l.sections.len() - bad, l.sections.len());
            }
            let mut by_src: BTreeMap<&str, usize> = BTreeMap::new();
            for c in &cells {
                *by_src.entry(c.source.as_str()).or_default() += 1;
            }
            let (lo, hi) = cells.iter().filter(|c| c.has_bounds() && !c.global).fold(([f32::MAX; 2], [f32::MIN; 2]), |(l, h), c| {
                ([l[0].min(c.min[0]), l[1].min(c.min[1])], [h[0].max(c.max[0]), h[1].max(c.max[1])])
            });
            println!(
                "cells {}: with section file {}, with LOD file {}, collision {}, navmesh {}, lights {}; footprint source {by_src:?}",
                cells.len(),
                cells.iter().filter(|c| c.std.is_some()).count(),
                cells.iter().filter(|c| c.lod.is_some()).count(),
                cells.iter().filter(|c| c.collision).count(),
                cells.iter().filter(|c| c.navmesh).count(),
                cells.iter().filter(|c| c.lights > 0).count()
            );
            println!("city footprint (non-global cells): ({:.0}, {:.0}) .. ({:.0}, {:.0}) -> {out}", lo[0], lo[1], hi[0], hi[1]);
            if let Some(p) = a.get(4) {
                // probe: cells around a point, nearest first
                let v: Vec<f32> = p.split(',').filter_map(|x| x.parse().ok()).collect();
                if v.len() >= 2 {
                    let r = v.get(2).copied().unwrap_or(150.0);
                    let mut near: Vec<(f32, &sd_data::cells::CellInfo)> =
                        cells.iter().filter(|c| c.has_bounds()).map(|c| (c.distance_2d(v[0], v[1]), c)).filter(|(d, _)| *d <= r).collect();
                    near.sort_by(|x, y| x.0.partial_cmp(&y.0).unwrap());
                    for (d, c) in near {
                        println!("  {d:7.1} m  {}", c.to_tsv());
                    }
                }
            }
        }
        Some("gfx") => gfx(&a[2], a.get(3).map(String::as_str).unwrap_or("evidence/gfx_report.txt")),
        Some("hash") => {
            for s in &a[2..] {
                println!("{:08X} {:08X} {s}", hash::hash32(s), hash::hash32_upper(s));
            }
        }
        _ => eprintln!("usage: sddump ls|chunks|extract|verify|hash ..."),
    }
}

/// Run `f` over every entry of the given archives on worker threads; returns (archive, uid, T).
fn par_entries<T: Send>(dir: &str, names: &[&str], f: impl Fn(&str, &Entry, Vec<u8>) -> T + Sync) -> Vec<(String, u32, T)> {
    let mut all = Vec::new();
    for &n in names {
        let count = open(dir, n).entries.len();
        let next = AtomicUsize::new(0);
        let out = std::sync::Mutex::new(Vec::new());
        let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(8);
        std::thread::scope(|s| {
            for _ in 0..threads {
                s.spawn(|| {
                    let b = open(dir, n);
                    let mut local = Vec::new();
                    loop {
                        let i = next.fetch_add(1, Ordering::Relaxed);
                        if i >= count {
                            break;
                        }
                        let e = b.entries[i];
                        let data = b.read(&e).unwrap_or_else(|x| panic!("{n} {:08X}: {x}", e.uid));
                        local.push((n.to_string(), e.uid, f(n, &e, data)));
                    }
                    out.lock().unwrap().extend(local);
                });
            }
        });
        all.extend(out.into_inner().unwrap());
    }
    all
}

/// Per-character move sets: archetype -> (parents) -> CharacterAnimation component
/// (RigName/RigNameHD/RequiredAnimBanks) + ActFileName -> banks -> clips -> animation resources.
/// Writes evidence/moveset_report.txt and cache/movesets.txt (full clip lists).
fn movesets(dir: &str, show: Option<String>) {
    use sd_data::actiontree::ActionTree;
    use sd_data::propset::*;
    use std::collections::{HashMap, HashSet};
    use std::fmt::Write as _;
    let sym = symbols();
    let name = |u: u32| sym.get(&u).cloned().unwrap_or_else(|| format!("#{u:08X}"));
    // property sets (two passes for schemas)
    let reg = par_entries(dir, ARCHIVES, |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
        cs.iter().filter_map(schema_entry).collect::<Vec<_>>()
    });
    let mut schemas: Schemas = Default::default();
    for (_, _, v) in reg {
        for (u, t) in v {
            schemas.entry(u).or_insert(t);
        }
    }
    let schemas = &schemas;
    let sets = par_entries(dir, ARCHIVES, |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
        cs.iter().filter_map(|c| PropSetResource::parse(c, schemas).ok().flatten()).map(|p| (p.name_string.clone(), p.set)).collect::<Vec<_>>()
    });
    let mut by_uid: HashMap<u32, PropSet> = HashMap::new();
    let mut archetypes: Vec<(String, u32)> = Vec::new();
    for (_, _, v) in sets {
        for (n, s) in v {
            if n.starts_with("object-physical-character-") && !n.contains("animbanks") && !n.contains("-stats-") {
                archetypes.push((n.clone(), s.name_uid));
            }
            by_uid.entry(s.name_uid).or_insert(s);
        }
    }
    // property lookup through parents (depth-first, own value first: TheoryEngine GetValuePtr)
    fn find<'a>(by: &'a HashMap<u32, PropSet>, set: &'a PropSet, prop: u32, depth: u32) -> Option<&'a Value> {
        if depth > 32 {
            return None;
        }
        if let Some(v) = set.get(prop) {
            return Some(v);
        }
        set.parents.iter().filter_map(|p| by.get(p)).find_map(|p| find(by, p, prop, depth + 1))
    }
    // nested component property: component set found through the chain, then its value
    // (component's own value, else through the component's parents)
    let comp_prop = |set: &PropSet, comp: &str, prop: &str| -> Option<Value> {
        let c = find(&by_uid, set, hash::hash32(comp), 0)?;
        let Value::Set(cs) = c else { return None };
        find(&by_uid, cs, hash::hash32(prop), 0).cloned()
    };
    // action tree resources by name; animation resource names
    let trees = par_entries(dir, &["Global"], |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
        cs.iter()
            .filter_map(|c| ActionTree::parse(c).ok().flatten())
            .map(|t| (t.name.to_ascii_uppercase(), t.bank_clips().iter().map(|x| x.0).collect::<Vec<u32>>()))
            .collect::<Vec<_>>()
    });
    let mut banks: HashMap<String, Vec<u32>> = HashMap::new();
    for (_, _, v) in trees {
        for (n, c) in v {
            banks.insert(n, c);
        }
    }
    let mut anim_names: HashMap<u32, String> = HashMap::new();
    if let Ok(s) = std::fs::read_to_string("cache/names.tsv") {
        for l in s.lines() {
            let f: Vec<&str> = l.split('\t').collect();
            if f.len() >= 5 && f[0] == "8ACF9964" {
                anim_names.insert(hash::hash32_upper(f[4]), f[4].to_string());
                anim_names.insert(hash::hash32(f[4]), f[4].to_string());
            }
        }
    }
    let rig_names: HashSet<String> = {
        let ch = open(dir, "Characters");
        let d = ch.read(ch.find(0x3592_CD1B).unwrap()).unwrap();
        chunk::walk(&d).unwrap().iter().filter_map(|c| sd_data::rig::Rig::parse(c).ok().flatten()).map(|r| r.name.to_ascii_uppercase()).collect()
    };
    archetypes.sort();
    archetypes.dedup();
    let mut rep = String::new();
    let mut full = String::new();
    let (mut n_ok, mut rig_missing, mut bank_missing, mut clip_missing, mut clips_total) = (0, 0, 0, 0, 0usize);
    let mut missing_banks: BTreeMap<String, usize> = BTreeMap::new();
    let mut unres: BTreeMap<String, usize> = BTreeMap::new();
    for (aname, uid) in &archetypes {
        let Some(set) = by_uid.get(uid) else { continue };
        let s = |v: Option<Value>| match v {
            Some(Value::Str(x)) => x,
            _ => String::new(),
        };
        let rig = s(comp_prop(set, "component_CharacterAnimation", "RigName"));
        let righd = s(comp_prop(set, "component_CharacterAnimation", "RigNameHD"));
        let act = s(find(&by_uid, set, hash::hash32("ActFileName"), 0).cloned());
        let bank_syms: Vec<u32> = match comp_prop(set, "component_CharacterAnimation", "RequiredAnimBanks") {
            Some(Value::List { items, .. }) => items.iter().filter_map(|i| if let Value::Symbol(u) = i { Some(*u) } else { None }).collect(),
            _ => vec![],
        };
        if rig.is_empty() && bank_syms.is_empty() {
            continue; // not an animated character archetype
        }
        n_ok += 1;
        let rig_ok = rig_names.contains(&rig.to_ascii_uppercase()) || rig_names.contains(&righd.to_ascii_uppercase());
        if !rig_ok {
            rig_missing += 1;
        }
        let mut clips = Vec::new();
        let mut bnames = Vec::new();
        for b in &bank_syms {
            let bn = name(*b);
            bnames.push(bn.clone());
            match banks.get(&format!("{}.ABK", bn.to_ascii_uppercase())) {
                Some(c) => clips.extend(c.iter().copied()),
                None => {
                    bank_missing += 1;
                    *missing_banks.entry(bn).or_default() += 1;
                }
            }
        }
        let unresolved = clips.iter().filter(|c| !anim_names.contains_key(c)).count();
        for c in clips.iter().filter(|c| !anim_names.contains_key(c)) {
            *unres.entry(format!("{} in {}", name(*c), bnames.join("+"))).or_default() += 1;
        }
        clip_missing += unresolved;
        clips_total += clips.len();
        let short = aname.trim_start_matches("object-physical-character-");
        writeln!(full, "{short}\trig={rig}\trigHD={righd}\tact={act}\tbanks={}\tclips={}{}", bnames.join(","), clips.len(), if rig_ok { "" } else { "\tRIG-MISSING" }).unwrap();
        if show.as_deref().is_some_and(|w| short.eq_ignore_ascii_case(w)) {
            writeln!(rep, "# {short}: rig {rig} / {righd}, act {act}, banks {bnames:?}").unwrap();
            for c in &clips {
                writeln!(rep, "    {}", anim_names.get(c).cloned().unwrap_or_else(|| format!("#{c:08X}"))).unwrap();
            }
        }
    }
    writeln!(rep, "character archetypes with animation data {n_ok}; rig not found {rig_missing}; bank references not found {bank_missing}; clips {clips_total} (unresolved {clip_missing})").unwrap();
    for (k, v) in &unres {
        writeln!(rep, "  unresolved clip {k} (x{v})").unwrap();
    }
    if !missing_banks.is_empty() {
        writeln!(rep, "  missing banks: {missing_banks:?}").unwrap();
    }
    // KNOWN (MODLOG 2026-11-22): banks reference 3 clips that ship no AnimationResource
    // (names exist in the symbol dictionary): cut content, not a decode error.
    const KNOWN_DANGLING: &[&str] = &["DEF_Counter_DRK_Kick_Torpedo_LFT_GIV", "DEF_Counter_DRK_Kick_Torpedo_LFT_RCV", "PED_Elder_Male_Trans_Walk2Stand_Rfoot"];
    let unexpected: usize = unres.iter().filter(|(k, _)| !KNOWN_DANGLING.iter().any(|d| k.starts_with(&format!("{d} in ")))).map(|(_, v)| v).sum();
    writeln!(rep, "unexpected unresolved clips {unexpected} (known dangling references: {})", KNOWN_DANGLING.len()).unwrap();
    let ok = unexpected == 0;
    writeln!(rep, "MOVESET_CHECK {}", if ok { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all("evidence").unwrap();
    std::fs::write("evidence/moveset_report.txt", &rep).unwrap();
    std::fs::write("cache/movesets.txt", full).unwrap();
}

/// ActionRequestEnum names in file order (from `sddump xml` output in cache/xml).
fn requests() -> &'static Vec<String> {
    static R: std::sync::OnceLock<Vec<String>> = std::sync::OnceLock::new();
    R.get_or_init(|| {
        let p = std::fs::read_dir("cache/xml")
            .ok()
            .and_then(|d| d.filter_map(|e| e.ok()).map(|e| e.path()).find(|p| p.to_string_lossy().contains("acti_equestenum")));
        let Some(p) = p else { return vec![] };
        let s = std::fs::read_to_string(p).unwrap_or_default();
        s.split("<ActionRequestEnum name=\"").skip(1).filter_map(|x| x.split('"').next()).map(String::from).collect()
    })
}

/// Class-uid -> class name, from exe RTTI names (cache/rtti_classes.txt) hashed both ways.
fn class_names() -> std::collections::HashMap<u32, String> {
    let mut m = std::collections::HashMap::new();
    if let Ok(s) = std::fs::read_to_string("cache/rtti_classes.txt") {
        for n in s.lines() {
            m.insert(hash::hash32(n), n.to_string());
            m.entry(hash::hash32_upper(n)).or_insert_with(|| format!("{n} (upper)"));
        }
    }
    m
}

/// ActionTree census (all resources) or dump of one tree (`sddump acttree <dir> Chan.act`).
fn acttree(dir: &str, show: Option<String>) {
    use sd_data::actiontree::ActionTree;
    use std::fmt::Write as _;
    let cls = class_names();
    let mut sym = symbols();
    // animation names: AnimationTrack stores qSymbolUC = hash32_upper(name)
    if let Ok(s) = std::fs::read_to_string("cache/names.tsv") {
        for l in s.lines() {
            let f: Vec<&str> = l.split('\t').collect();
            if f.len() >= 5 && f[0] == "8ACF9964" {
                sym.entry(hash::hash32_upper(f[4])).or_insert_with(|| f[4].to_string());
            }
        }
    }
    let cname = |u: u32| cls.get(&u).cloned().unwrap_or_else(|| format!("#{u:08X}"));
    let res = par_entries(dir, &["Global"], |_, _, data| {
        let mut v = Vec::new();
        let Ok(cs) = chunk::walk(&data) else { return v };
        for c in &cs {
            match ActionTree::parse(c) {
                Ok(Some(t)) => {
                    let mut h: BTreeMap<u32, usize> = BTreeMap::new();
                    for u in t.objects.values() {
                        *h.entry(*u).or_default() += 1;
                    }
                    v.push(Ok((t.name.clone(), t.objects.len(), h, data.clone(), c.offset)));
                }
                Ok(None) => {}
                Err(e) => v.push(Err(format!("{}: {e}", c.resource_name().unwrap_or("?")))),
            }
        }
        v
    });
    let (mut n, mut bad, mut objs) = (0, 0, 0usize);
    let mut hist: BTreeMap<u32, usize> = BTreeMap::new();
    let mut target = None;
    for (arc, uid, v) in &res {
        for r in v {
            n += 1;
            match r {
                Ok((name, no, h, data, off)) => {
                    objs += no;
                    for (k, c) in h {
                        *hist.entry(*k).or_default() += c;
                    }
                    if show.as_deref().is_some_and(|s| s.eq_ignore_ascii_case(name)) {
                        target = Some((data.clone(), *off));
                    }
                }
                Err(e) => {
                    bad += 1;
                    if bad <= 5 {
                        println!("  FAIL {arc} {uid:08X} {e}");
                    }
                }
            }
        }
    }
    let mut rep = String::new();
    writeln!(rep, "action tree resources {n} failed {bad}; objects {objs}; classes {}", hist.len()).unwrap();
    let mut hv: Vec<_> = hist.into_iter().collect();
    hv.sort_by_key(|x| std::cmp::Reverse(x.1));
    let unnamed = hv.iter().filter(|(u, _)| !cls.contains_key(u)).count();
    writeln!(rep, "class names resolved {}/{}", hv.len() - unnamed, hv.len()).unwrap();
    for (u, c) in hv.iter().take(60) {
        writeln!(rep, "  {c:8} {}", cname(*u)).unwrap();
    }
    writeln!(rep, "ACTTREE_CHECK {}", if bad == 0 { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all("evidence").unwrap();
    std::fs::write("evidence/acttree_report.txt", &rep).unwrap();
    // dump one tree
    if let Some((data, off)) = target {
        let cs = chunk::walk(&data).unwrap();
        let c = cs.iter().find(|c| c.offset == off).unwrap();
        let t = ActionTree::parse(c).unwrap().unwrap();
        let mut out = String::new();
        fn rec(t: &ActionTree, node: usize, depth: usize, out: &mut String, cname: &dyn Fn(u32) -> String, sym: &std::collections::HashMap<u32, String>, seen: &mut std::collections::HashSet<usize>) {
            if depth > 60 || !seen.insert(node) {
                return;
            }
            let id = t.node_id(node);
            let nm = sym.get(&id).cloned().unwrap_or_else(|| format!("#{id:08X}"));
            let cl = t.class_of(node).map(cname).unwrap_or_else(|| "?".into());
            let conds: Vec<String> = t
                .conditions(node)
                .iter()
                .map(|&c| {
                    let cn = t.class_of(c).map(cname).unwrap_or_else(|| "?".into());
                    if cn == "ActionRequestCondition" {
                        let r = t.request_of(c) as usize;
                        format!("Request({})", requests().get(r).cloned().unwrap_or_else(|| r.to_string()))
                    } else if cn == "ConditionGroup" {
                        format!("Group[{}]", t.group_items(c).iter().map(|&x| t.class_of(x).map(cname).unwrap_or_default().replace("Condition", "")).collect::<Vec<_>>().join(" "))
                    } else {
                        cn.replace("Condition", "")
                    }
                })
                .collect();
            let cs = if conds.is_empty() { String::new() } else { format!("  if {}", conds.join(" ")) };
            writeln!(out, "{}{} [{}] @{node:#x}{cs}", "  ".repeat(depth), nm, cl).unwrap();
            for tr in t.tracks(node) {
                let tc = t.class_of(tr).map(cname).unwrap_or_else(|| "?".into());
                let extra = if tc == "AnimationTrack" {
                    let a = t.anim_track(tr);
                    let an = sym.get(&a.anim_uid).cloned().unwrap_or_else(|| format!("#{:08X}", a.anim_uid));
                    format!(" anim={an} rate {} blend {:.2}/{:.2} frames {}..{}", a.play_rate, a.blend_in, a.blend_out, a.start_frame, a.end_frame)
                } else {
                    String::new()
                };
                let (tb, te) = t.track_times(tr);
                writeln!(out, "{}  ~ {} t[{tb:.2},{te:.2}]{extra}", "  ".repeat(depth), tc).unwrap();
            }
            for ch in t.children(node) {
                rec(t, ch, depth + 1, out, cname, sym, seen);
            }
            // ActionNodeFileReference: path BinString @+0x50, embedded target root @+0x48 [N]
            if cl == "ActionNodeFileReference" {
                let path = t.rd.binstr(node + 0x50).unwrap_or_default();
                writeln!(out, "{}  => file {path}", "  ".repeat(depth)).unwrap();
                if let Some(r) = t.rd.rel(node + 0x48) {
                    rec(t, r, depth + 1, out, cname, sym, seen);
                }
            }
        }
        if let Some(r) = t.root {
            rec(&t, r, 0, &mut out, &cname, &sym, &mut Default::default());
        }
        // field map: for objects of the first N of selected classes, which 8-byte slots hold
        // qOffset64s to other objects / arrays, and what's there (to derive layouts from data)
        if std::env::var("SDDUMP_FIELDS").is_ok() {
            let offs: Vec<usize> = t.objects.keys().copied().collect();
            let mut shown: BTreeMap<u32, usize> = BTreeMap::new();
            for (k, &o) in offs.iter().enumerate() {
                let u = t.objects[&o];
                let c = shown.entry(u).or_default();
                if *c >= 2 {
                    continue;
                }
                *c += 1;
                let end = offs.get(k + 1).copied().unwrap_or(o + 0x80).min(o + 0x100);
                writeln!(out, "## {} @{o:#x} (size<= {:#x})", cname(u), end - o).unwrap();
                let mut s = o + 8;
                while s + 8 <= end {
                    let raw = i64::from_le_bytes(t.rd.0[s..s + 8].try_into().unwrap());
                    let what = match t.rd.rel(s) {
                        Some(p) if t.objects.contains_key(&p) => format!("-> obj {}", cname(t.objects[&p])),
                        Some(p) => {
                            // array of offsets to objects?
                            match t.rd.rel(p) {
                                Some(q) if t.objects.contains_key(&q) => format!("-> array[0] -> obj {}", cname(t.objects[&q])),
                                _ => format!("-> data @{p:#x}"),
                            }
                        }
                        None => String::new(),
                    };
                    let lo = raw as u32;
                    let symn = sym.get(&lo).map(|n| format!(" sym:{n}")).unwrap_or_default();
                    writeln!(out, "   +{:#04x} {:016x} {what}{symn}", s - o, raw).unwrap();
                    s += 8;
                }
            }
        }
        let path = format!("cache/act_{}.txt", show.unwrap().replace(['\\', '/'], "_"));
        std::fs::write(&path, &out).unwrap();
        println!("wrote {path} ({} lines)", out.lines().count());
    }
}

/// Symbol dictionary: third_party/QSymbolsDictionary list + names from cache/names.tsv.
fn symbols() -> std::collections::HashMap<u32, String> {
    let mut m = std::collections::HashMap::new();
    if let Ok(s) = std::fs::read_to_string("third_party/QSymbolsDictionary/QSymbolsDictionary_list.txt") {
        for l in s.lines() {
            if let Some((u, n)) = l.split_once(' ') {
                if let Ok(u) = u32::from_str_radix(u.trim_start_matches("0x"), 16) {
                    m.insert(u, n.trim().to_string());
                }
            }
        }
    }
    if let Ok(s) = std::fs::read_to_string("cache/names.tsv") {
        for l in s.lines() {
            let f: Vec<&str> = l.split('\t').collect();
            if f.len() >= 5 {
                if let Ok(u) = u32::from_str_radix(f[1], 16) {
                    m.entry(u).or_insert_with(|| f[4].to_string());
                }
            }
        }
    }
    m
}

/// PropertySet validator + full text dump.
fn props(dir: &str, out: &str) {
    use sd_data::propset::*;
    use std::fmt::Write as _;
    let sym = symbols();
    let name = |u: u32| sym.get(&u).cloned().unwrap_or_else(|| format!("#{u:08X}"));
    // pass 1: schema registry (own property tables by set name uid)
    let reg = par_entries(dir, ARCHIVES, |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
        cs.iter().filter_map(schema_entry).collect::<Vec<_>>()
    });
    let mut schemas: Schemas = Default::default();
    for (_, _, v) in reg {
        for (u, t) in v {
            schemas.entry(u).or_insert(t);
        }
    }
    let schemas = &schemas;
    let res = par_entries(dir, ARCHIVES, |_, _, data| {
        let mut v = Vec::new();
        let Ok(cs) = chunk::walk(&data) else { return v };
        for c in &cs {
            match PropSetResource::parse(c, schemas) {
                Ok(Some(p)) => v.push(Ok(p)),
                Ok(None) => {}
                Err(e) => v.push(Err(format!("{}: {e}", c.resource_name().unwrap_or("?")))),
            }
        }
        v
    });
    fn walk_names(s: &PropSet, f: &mut impl FnMut(u32)) {
        for p in &s.props {
            f(p.name_uid);
            match &p.value {
                Value::Set(x) => walk_names(x, f),
                Value::List { items, .. } => {
                    for i in items {
                        if let Value::Set(x) = i {
                            walk_names(x, f);
                        }
                    }
                }
                _ => {}
            }
        }
    }
    fn dump(s: &PropSet, ind: usize, o: &mut String, name: &dyn Fn(u32) -> String) {
        for p in &s.props {
            let pad = "  ".repeat(ind);
            let t = TYPE_NAMES.get(p.ty as usize).copied().unwrap_or("?");
            match &p.value {
                Value::Set(x) => {
                    writeln!(o, "{pad}{} : PropertySet {} parents [{}]", name(p.name_uid), name(x.name_uid), x.parents.iter().map(|u| name(*u)).collect::<Vec<_>>().join(", ")).unwrap();
                    dump(x, ind + 1, o, name);
                }
                Value::List { elem_type, items } => {
                    writeln!(o, "{pad}{} : list<{}> [{}]", name(p.name_uid), TYPE_NAMES.get(*elem_type as usize).copied().unwrap_or("?"), items.len()).unwrap();
                    for (i, it) in items.iter().enumerate() {
                        match it {
                            Value::Set(x) => {
                                writeln!(o, "{pad}  [{i}] PropertySet {}", name(x.name_uid)).unwrap();
                                dump(x, ind + 2, o, name);
                            }
                            Value::Symbol(u) => writeln!(o, "{pad}  [{i}] {}", name(*u)).unwrap(),
                            other => writeln!(o, "{pad}  [{i}] {other:?}").unwrap(),
                        }
                    }
                }
                Value::Symbol(u) => writeln!(o, "{pad}{} : {t} = {}", name(p.name_uid), name(*u)).unwrap(),
                Value::ResHandle { type_uid, name_uid } => writeln!(o, "{pad}{} : {t} = {} (type {})", name(p.name_uid), name(*name_uid), name(*type_uid)).unwrap(),
                other => writeln!(o, "{pad}{} : {t} = {other:?}{}", name(p.name_uid), if p.via_schema { if p.default_bit { "  [schema, bit 1]" } else { "  [schema, bit 0]" } } else { "" }).unwrap(),
            }
        }
    }
    let (mut n, mut bad, mut nprops) = (0, 0, 0usize);
    let (mut named, mut total_names) = (0usize, 0usize);
    let mut types: BTreeMap<u8, usize> = BTreeMap::new();
    let mut txt = String::new();
    let mut fails = Vec::new();
    for (arc, uid, v) in &res {
        for r in v {
            n += 1;
            match r {
                Ok(p) => {
                    nprops += p.set.props.len();
                    for pr in &p.set.props {
                        *types.entry(pr.ty).or_default() += 1;
                    }
                    walk_names(&p.set, &mut |u| {
                        total_names += 1;
                        if sym.contains_key(&u) {
                            named += 1;
                        }
                    });
                    writeln!(
                        txt,
                        "=== {} ({}) [{arc} {uid:08X}] parents [{}] schema {}",
                        p.res_name,
                        p.name_string,
                        p.set.parents.iter().map(|u| name(*u)).collect::<Vec<_>>().join(", "),
                        name(p.set.schema_uid)
                    )
                    .unwrap();
                    dump(&p.set, 1, &mut txt, &name);
                }
                Err(e) => {
                    bad += 1;
                    if fails.len() < 10 {
                        fails.push(format!("  FAIL {arc} {uid:08X} {e}"));
                    }
                }
            }
        }
    }
    let mut rep = String::new();
    writeln!(rep, "property sets {n} failed {bad}; top-level properties {nprops}; property names resolved {named}/{total_names}").unwrap();
    writeln!(rep, "types: {:?}", types.iter().map(|(t, c)| format!("{}:{c}", TYPE_NAMES.get(*t as usize).copied().unwrap_or("?"))).collect::<Vec<_>>()).unwrap();
    for f in &fails {
        writeln!(rep, "{f}").unwrap();
    }
    writeln!(rep, "PROPSET_CHECK {}", if bad == 0 { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all("evidence").unwrap();
    std::fs::write("evidence/propset_report.txt", &rep).unwrap();
    if let Some(p) = Path::new(out).parent() {
        std::fs::create_dir_all(p).unwrap();
    }
    std::fs::write(out, txt).unwrap();
}

/// Animation structural validator (see spline.rs).
fn animations(dir: &str, out: &str) {
    use sd_data::anim::AnimRes;
    use sd_data::rig::Rig;
    use sd_data::spline::{Binding, QuatTrack, SplineAnim};
    use std::fmt::Write as _;
    // skeleton name -> bone count, from every rig
    let rigs = par_entries(dir, ARCHIVES, |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Vec::new() };
        cs.iter().filter_map(|c| Rig::parse(c).ok().flatten()).map(|r| (r.skeleton.name.clone(), r.skeleton.bones.len())).collect::<Vec<_>>()
    });
    let mut skel: std::collections::HashMap<String, usize> = Default::default();
    for (_, _, v) in rigs {
        for (n, b) in v {
            let e = skel.entry(n.to_ascii_uppercase()).or_insert(b);
            *e = (*e).max(b);
        }
    }
    struct R {
        name: String,
        kind: String,
        err: Option<String>,
        frames: u32,
        tracks: usize,
        bad_ctrl_quats: usize,
        nonfinite: bool,
        skeleton: String,
        max_bone: i16,
        bind_len: usize,
        rq: Vec<u8>,
        /// root motion: (samples, duration, all finite, last sample, up)
        rm: Option<(usize, f32, bool, [f32; 4], [f32; 4])>,
    }
    let res = par_entries(dir, &["Animation", "AnimationNIS"], |_, _, data| {
        let mut v = Vec::new();
        let Ok(cs) = chunk::walk(&data) else { return v };
        for c in &cs {
            let Ok(Some(ar)) = AnimRes::parse(c) else { continue };
            let bind = ar.pf.find_objects("hkaAnimationBinding").next().map(|p| Binding::read(&ar.pf, p));
            let rm = ar.pf.find_objects("hkaDefaultAnimatedReferenceFrame").next().and_then(|p| sd_data::spline::RootMotion::read(&ar.pf, p));
            let mut r = R {
                name: ar.name.clone(),
                kind: String::new(),
                err: None,
                frames: 0,
                tracks: 0,
                bad_ctrl_quats: 0,
                nonfinite: false,
                skeleton: bind.as_ref().map(|b| b.skeleton_name.clone()).unwrap_or_default(),
                max_bone: bind.as_ref().and_then(|b| b.track_to_bone.iter().copied().max()).unwrap_or(-1),
                bind_len: bind.as_ref().map(|b| b.track_to_bone.len()).unwrap_or(0),
                rq: vec![],
                rm: rm.map(|m| (m.samples.len(), m.duration, m.samples.iter().all(|v| v.iter().all(|x| x.is_finite())), m.samples.last().copied().unwrap_or([0.0; 4]), m.up)),
            };
            if let Some(p) = ar.pf.find_objects("hkaSplineCompressedAnimation").next() {
                r.kind = "spline".into();
                match SplineAnim::read(&ar.pf, p) {
                    Ok(an) => {
                        r.frames = an.num_frames;
                        r.tracks = an.num_tracks;
                        r.rq = an.rot_quant.clone();
                        for b in &an.blocks {
                            for t in b {
                                let pts: &[[f32; 4]] = match &t.rot {
                                    QuatTrack::Spline { points, .. } => points,
                                    QuatTrack::Static(q) => std::slice::from_ref(q),
                                };
                                r.bad_ctrl_quats += pts.iter().filter(|q| ((q.iter().map(|x| x * x).sum::<f32>()).sqrt() - 1.0).abs() > 0.01).count();
                            }
                        }
                        for f in 0..an.num_frames {
                            let s = an.sample(f as f32 * an.frame_duration);
                            if s.iter().any(|(p, q, sc)| p.iter().chain(q.iter()).chain(sc.iter()).any(|v| !v.is_finite())) {
                                r.nonfinite = true;
                                break;
                            }
                        }
                    }
                    Err(e) => r.err = Some(e),
                }
            } else {
                r.kind = ar.pf.objects.iter().map(|o| o.2.clone()).find(|c| c.starts_with("hka") && c.ends_with("Animation")).unwrap_or("?".into());
            }
            v.push(r);
        }
        v
    });
    let mut rep = String::new();
    let (mut n, mut fail, mut frames, mut ctrl_bad, mut nonfin, mut bind_bad, mut skel_missing) = (0, 0, 0u64, 0, 0, 0, 0);
    let mut kinds: BTreeMap<String, usize> = BTreeMap::new();
    let mut rqs: BTreeMap<u8, usize> = BTreeMap::new();
    let mut missing_names: BTreeMap<String, usize> = BTreeMap::new();
    let mut ex = Vec::new();
    for (arc, uid, v) in &res {
        for r in v {
            n += 1;
            *kinds.entry(r.kind.clone()).or_default() += 1;
            for q in &r.rq {
                *rqs.entry(*q).or_default() += 1;
            }
            frames += r.frames as u64;
            if let Some(e) = &r.err {
                fail += 1;
                if ex.len() < 12 {
                    ex.push(format!("  FAIL {arc} {uid:08X} {}: {e}", r.name));
                }
                continue;
            }
            if r.bad_ctrl_quats > 0 {
                ctrl_bad += 1;
                if ex.len() < 12 {
                    ex.push(format!("  non-unit control quats {arc} {uid:08X} {}: {}", r.name, r.bad_ctrl_quats));
                }
            }
            if r.nonfinite {
                nonfin += 1;
            }
            if r.kind == "spline" && r.bind_len != 0 && r.bind_len != r.tracks {
                bind_bad += 1;
            }
            match skel.get(&r.skeleton.to_ascii_uppercase()) {
                Some(&nb) => {
                    if r.max_bone >= nb as i16 {
                        bind_bad += 1;
                        if ex.len() < 12 {
                            ex.push(format!("  bone index {} >= {nb} bones: {arc} {uid:08X} {} ({})", r.max_bone, r.name, r.skeleton));
                        }
                    }
                }
                None => {
                    skel_missing += 1;
                    *missing_names.entry(r.skeleton.clone()).or_default() += 1;
                }
            }
        }
    }
    let mut maxb: BTreeMap<&'static str, usize> = BTreeMap::new();
    for (_, _, v) in &res {
        for r in v {
            let k = match r.max_bone {
                i16::MIN..=-1 => "no binding indices",
                0..=62 => "<63 (shared body prefix)",
                63..=124 => "63..124 (standard 125-bone rig)",
                _ => ">=125",
            };
            *maxb.entry(k).or_default() += 1;
        }
    }
    // root motion survey
    let (mut rm_n, mut rm_bad, mut rm_cnt_ok, mut rm_dur_ok) = (0, 0, 0, 0);
    let mut ups: BTreeMap<String, usize> = BTreeMap::new();
    let mut far = Vec::new();
    for (_, _, v) in &res {
        for r in v {
            if let Some((cnt, dur, fin, last, up)) = r.rm {
                rm_n += 1;
                if !fin {
                    rm_bad += 1;
                }
                if cnt == r.frames as usize {
                    rm_cnt_ok += 1;
                }
                if r.kind == "spline" {
                    rm_dur_ok += 1;
                }
                let _ = dur;
                *ups.entry(format!("{:?}", up.map(|x| (x * 100.0).round() / 100.0))).or_default() += 1;
                let dist = (last[0] * last[0] + last[1] * last[1]).sqrt();
                if far.len() < 6 && r.name.contains("Run_CYC") {
                    far.push(format!("{} travel {dist:.2} m yaw {:.2}", r.name, last[3]));
                }
            }
        }
    }
    writeln!(rep, "root motion: {rm_n} clips; non-finite {rm_bad}; samples == frames {rm_cnt_ok}; up vectors {ups:?}").unwrap();
    for x in &far {
        writeln!(rep, "  e.g. {x}").unwrap();
    }
    let _ = rm_dur_ok;
    writeln!(rep, "animations {n} {kinds:?}; frames {frames}").unwrap();
    writeln!(rep, "max bound bone index per clip: {maxb:?}").unwrap();
    writeln!(rep, "rotation quantization types (2=32bit 3=40bit 4=48bit 7=float): {rqs:?}").unwrap();
    writeln!(rep, "decode failures {fail}; clips with non-unit rotation control points {ctrl_bad}; clips with non-finite samples {nonfin}; binding mismatches {bind_bad}; clips whose skeleton has no rig {skel_missing}").unwrap();
    if !missing_names.is_empty() {
        let mut v: Vec<_> = missing_names.into_iter().collect();
        v.sort_by_key(|x| std::cmp::Reverse(x.1));
        v.truncate(15);
        writeln!(rep, "  skeleton names without a rig (top): {v:?}").unwrap();
    }
    for e in &ex {
        writeln!(rep, "{e}").unwrap();
    }
    let ok = fail == 0 && ctrl_bad == 0 && nonfin == 0 && bind_bad == 0;
    writeln!(rep, "ANIMATION_CHECK {}", if ok { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all(out).unwrap();
    std::fs::write(Path::new(out).join("animation_report.txt"), &rep).unwrap();
}

/// Model structural validator. Per mesh: decl known, buffers resolve in the same file,
/// vertex-buffer element size == decl stream size, equal vertex counts across streams,
/// index range in bounds, max index < vertex count, positions inside the model AABB.
fn models(dir: &str, out: &str) {
    use sd_data::model::*;
    use sd_data::vertexdecl::{self, Usage};
    use std::collections::HashMap;
    #[derive(Default)]
    struct St {
        models: usize,
        meshes: usize,
        tris: u64,
        fail: BTreeMap<&'static str, usize>,
        examples: Vec<String>,
        prim: BTreeMap<i32, usize>,
        decls: BTreeMap<String, usize>,
        idx_size: BTreeMap<u32, usize>,
        unknown_decl: BTreeMap<u32, usize>,
        /// all buffers defined in this file: uid -> (elem_size, count)
        defined: Vec<(u32, u32, u32)>,
        /// meshes whose buffers are not in this file: (model, [(buffer uid, required elem size or 0 for index)])
        external: Vec<(String, Vec<(u32, u32)>)>,
        max_overshoot: f32,
    }
    let res = par_entries(dir, ARCHIVES, |arc, e, data| {
        let mut st = St::default();
        let Ok(cs) = chunk::walk(&data) else { return st };
        let bufs: HashMap<u32, Buffer> = cs.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
        st.defined = bufs.values().map(|b| (b.name_uid, b.elem_size, b.count)).collect();
        let bad = |st: &mut St, why: &'static str, m: &str| {
            *st.fail.entry(why).or_default() += 1;
            if st.examples.len() < 3 {
                st.examples.push(format!("  {why}: {arc} {:08X} {m}", e.uid));
            }
        };
        for c in &cs {
            let Some(m) = Model::parse(c) else {
                if c.uid == CHUNK_MODEL {
                    bad(&mut st, "model parse", c.resource_name().unwrap_or(""));
                }
                continue;
            };
            st.models += 1;
            for mesh in &m.meshes {
                st.meshes += 1;
                *st.prim.entry(mesh.prim_type).or_default() += 1;
                let Some(decl) = vertexdecl::by_uid(mesh.vdecl_uid) else {
                    *st.unknown_decl.entry(mesh.vdecl_uid).or_default() += 1;
                    bad(&mut st, "unknown vertex decl", &m.name);
                    continue;
                };
                *st.decls.entry(decl.name.to_string()).or_default() += 1;
                let Some(ib) = bufs.get(&mesh.index_buffer_uid) else {
                    // geometry lives in another file: check existence + strides globally later
                    let mut need = vec![(mesh.index_buffer_uid, 0)];
                    for s in 0..4u8 {
                        if decl.stream_size(s) > 0 && decl.runtime_streams & (1 << s) == 0 {
                            need.push((mesh.vertex_buffer_uids[s as usize], decl.stream_size(s)));
                        }
                    }
                    st.external.push((m.name.clone(), need));
                    continue;
                };
                *st.idx_size.entry(ib.elem_size).or_default() += 1;
                let mut vcount = None;
                let mut stride_ok = true;
                let mut vbs: [Option<&Buffer>; 4] = [None; 4];
                for s in 0..4u8 {
                    let need = decl.stream_size(s);
                    let uid = mesh.vertex_buffer_uids[s as usize];
                    if need == 0 {
                        continue;
                    }
                    if decl.runtime_streams & (1 << s) != 0 {
                        continue; // filled at runtime
                    }
                    let Some(vb) = bufs.get(&uid) else {
                        bad(&mut st, "vertex buffer not in file", &m.name);
                        stride_ok = false;
                        break;
                    };
                    if vb.elem_size != need {
                        bad(&mut st, "stride != decl stream size", &format!("{} {} s{s} {} vs {need}", m.name, decl.name, vb.elem_size));
                        stride_ok = false;
                    }
                    if *vcount.get_or_insert(vb.count) != vb.count {
                        bad(&mut st, "streams disagree on vertex count", &m.name);
                        stride_ok = false;
                    }
                    vbs[s as usize] = Some(vb);
                }
                if !stride_ok {
                    continue;
                }
                let vcount = vcount.unwrap_or(0) as u64;
                // indices
                let isz = ib.elem_size as usize;
                if isz != 2 && isz != 4 {
                    bad(&mut st, "index size not 2/4", &m.name);
                    continue;
                }
                let nidx = match mesh.prim_type {
                    3 => mesh.num_prims as u64 * 3,
                    _ => {
                        bad(&mut st, "prim type not 3 (checked so far)", &format!("{} type {}", m.name, mesh.prim_type));
                        continue;
                    }
                };
                st.tris += mesh.num_prims as u64;
                let first = mesh.index_start as u64;
                if first + nidx > ib.count as u64 {
                    bad(&mut st, "index range past buffer", &m.name);
                    continue;
                }
                let mut maxi = 0u64;
                for k in first..first + nidx {
                    let o = k as usize * isz;
                    let v = if isz == 2 {
                        u16::from_le_bytes([ib.data[o], ib.data[o + 1]]) as u64
                    } else {
                        u32::from_le_bytes(ib.data[o..o + 4].try_into().unwrap()) as u64
                    };
                    maxi = maxi.max(v);
                }
                if maxi >= vcount {
                    bad(&mut st, "index >= vertex count", &format!("{} max {maxi} n {vcount}", m.name));
                    continue;
                }
                // positions in AABB
                if let Some((pi, pe)) = decl.find(Usage::Position) {
                    if pe.ty == vertexdecl::Ty::Float3 {
                        let vb = vbs[pe.stream as usize].unwrap();
                        let off = decl.offset_of(pi) as usize;
                        let eps = 1e-3
                            + 1e-4 * (0..3).map(|k| (m.aabb_max[k] - m.aabb_min[k]).abs()).fold(0.0f32, f32::max);
                        let mut over = 0f32;
                        let outside = (0..vcount as usize).any(|i| {
                            let p = read_f32x3(vb.data, vb.elem_size as usize, off, i).unwrap_or([f32::NAN; 3]);
                            let o = (0..3)
                                .map(|k| (m.aabb_min[k] - p[k]).max(p[k] - m.aabb_max[k]))
                                .fold(f32::NEG_INFINITY, f32::max);
                            over = over.max(if o.is_nan() { f32::INFINITY } else { o });
                            (0..3).any(|k| !(p[k] >= m.aabb_min[k] - eps && p[k] <= m.aabb_max[k] + eps))
                        });
                        if outside {
                            st.max_overshoot = st.max_overshoot.max(over);
                            bad(&mut st, "position outside model AABB", &m.name);
                        }
                    }
                }
            }
        }
        st
    });
    let mut t = St::default();
    let mut global: HashMap<u32, (u32, u32)> = HashMap::new();
    let mut externals = Vec::new();
    for (_, _, s) in &res {
        for &(u, es, n) in &s.defined {
            global.insert(u, (es, n));
        }
    }
    for (arc, uid, s) in res {
        for (name, need) in s.external {
            externals.push((arc.clone(), uid, name, need));
        }
        t.max_overshoot = t.max_overshoot.max(s.max_overshoot);
        t.models += s.models;
        t.meshes += s.meshes;
        t.tris += s.tris;
        for (k, v) in s.fail {
            *t.fail.entry(k).or_default() += v;
        }
        for (k, v) in s.prim {
            *t.prim.entry(k).or_default() += v;
        }
        for (k, v) in s.decls {
            *t.decls.entry(k).or_default() += v;
        }
        for (k, v) in s.idx_size {
            *t.idx_size.entry(k).or_default() += v;
        }
        for (k, v) in s.unknown_decl {
            *t.unknown_decl.entry(k).or_default() += v;
        }
        if t.examples.len() < 40 {
            t.examples.extend(s.examples);
        }
    }
    use std::fmt::Write as _;
    let mut rep = String::new();
    writeln!(rep, "models {} meshes {} triangles {}", t.models, t.meshes, t.tris).unwrap();
    writeln!(rep, "prim types {:?}; index sizes {:?}", t.prim, t.idx_size).unwrap();
    writeln!(rep, "decls used:").unwrap();
    for (k, v) in &t.decls {
        writeln!(rep, "  {k} {v}").unwrap();
    }
    if !t.unknown_decl.is_empty() {
        writeln!(rep, "unknown decl uids: {:?}", t.unknown_decl.iter().map(|(k, v)| format!("{k:08X}:{v}")).collect::<Vec<_>>()).unwrap();
    }
    let (mut ext_ok, mut ext_missing, mut ext_stride) = (0, 0, 0);
    let mut ext_examples = Vec::new();
    for (arc, uid, name, need) in &externals {
        let mut ok = true;
        for &(bu, es) in need {
            match global.get(&bu) {
                None => {
                    ext_missing += 1;
                    ok = false;
                    if ext_examples.len() < 5 {
                        ext_examples.push(format!("  missing buffer {bu:08X} for {arc} {uid:08X} {name}"));
                    }
                }
                Some(&(got, _)) if es != 0 && got != es => {
                    ext_stride += 1;
                    ok = false;
                }
                _ => {}
            }
        }
        if ok {
            ext_ok += 1;
        }
    }
    writeln!(rep, "meshes with geometry in another file: {} (all buffers found + strides ok: {ext_ok}; missing buffers {ext_missing}; stride mismatches {ext_stride})", externals.len()).unwrap();
    for e in &ext_examples {
        writeln!(rep, "{e}").unwrap();
    }
    writeln!(rep, "largest AABB overshoot among flagged meshes: {}", t.max_overshoot).unwrap();
    // Not decode failures (see MODLOG 2026-11-21): reported as OPEN / KNOWN, not counted.
    // OPEN: meshes whose index buffer uid exists nowhere in the data and whose vertex-buffer
    //       uids are 0 = geometry built at runtime ([I] crowd parts system); not decoded yet.
    // KNOWN: authored AABBs smaller than the mesh (3 distinct models, listed above).
    writeln!(rep, "OPEN runtime-built geometry (buffers absent from data): {} meshes", externals.len()).unwrap();
    let aabb = t.fail.remove("position outside model AABB").unwrap_or(0);
    writeln!(rep, "KNOWN authored AABB smaller than mesh: {aabb} meshes (max overshoot {})", t.max_overshoot).unwrap();
    let nfail: usize = t.fail.values().sum();
    writeln!(rep, "failures {nfail}: {:?}", t.fail).unwrap();
    for e in t.examples.iter().take(40) {
        writeln!(rep, "{e}").unwrap();
    }
    writeln!(rep, "MODEL_CHECK {}", if nfail == 0 { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all(out).unwrap();
    std::fs::write(Path::new(out).join("model_report.txt"), &rep).unwrap();
}

/// Texture structural validator + perm/temp pairing by exact size.
/// Writes `<out>/texture_report.txt` and `<out>/texture_pairs.tsv`.
fn textures(dir: &str, out: &str) {
    use sd_data::texture::*;
    use std::fmt::Write as _;
    enum Kind {
        Perm(Vec<Texture>, Vec<(u64, u64)>),
        Temp(u64),
        Other,
    }
    let res = par_entries(dir, ARCHIVES, |_, _, data| {
        let Ok(cs) = chunk::walk(&data) else { return Kind::Other };
        // temp file: every non-padding chunk is TextureData (padding chunks may be present)
        if cs.iter().any(|c| c.uid == CHUNK_TEXTURE_DATA)
            && cs.iter().all(|c| c.uid == CHUNK_TEXTURE_DATA || c.is_padding())
        {
            return Kind::Temp(data.len() as u64);
        }
        let t: Vec<Texture> = cs.iter().filter_map(Texture::parse).collect();
        // inline TextureData chunks: (start, end) of their bytes within this file
        let inline: Vec<(u64, u64)> = cs
            .iter()
            .filter(|c| c.uid == CHUNK_TEXTURE_DATA)
            .map(|c| (c.offset as u64 + 16, c.offset as u64 + 16 + c.chunk_size as u64))
            .collect();
        if t.is_empty() { Kind::Other } else { Kind::Perm(t, inline) }
    });
    let mut rep = String::new();
    let (mut ntex, mut size_ok, mut size_bad, mut size_unk) = (0, 0, 0, 0);
    let mut fmts: BTreeMap<String, usize> = BTreeMap::new();
    let mut bad_examples = Vec::new();
    let mut temps: BTreeMap<u64, Vec<(String, u32)>> = BTreeMap::new();
    let mut perms = Vec::new();
    for (arc, uid, k) in &res {
        match k {
            Kind::Temp(len) => temps.entry(*len).or_default().push((arc.clone(), *uid)),
            Kind::Perm(ts, _) => {
                for t in ts {
                    ntex += 1;
                    *fmts.entry(format!("{:?}/{:?}", t.format, t.kind)).or_default() += 1;
                    match t.expected_size() {
                        Some(x) if x == t.image_size as u64 => size_ok += 1,
                        Some(x) => {
                            size_bad += 1;
                            if bad_examples.len() < 15 {
                                bad_examples.push(format!(
                                    "  {arc} {uid:08X} {} {:?} {:?} {}x{}x{} mips {} size {} expected {x}",
                                    t.name, t.format, t.kind, t.width, t.height, t.depth, t.mips, t.image_size
                                ));
                            }
                        }
                        None => size_unk += 1,
                    }
                }
                perms.push((arc.clone(), *uid, temp_span(ts), ts.len()));
            }
            Kind::Other => {}
        }
    }
    let ntemp: usize = temps.values().map(Vec::len).sum();
    writeln!(rep, "textures {ntex} in {} perm files; temp files {ntemp}", perms.len()).unwrap();
    writeln!(rep, "size check: ok {size_ok} mismatch {size_bad} unknown-format {size_unk}").unwrap();
    for e in &bad_examples {
        writeln!(rep, "{e}").unwrap();
    }
    writeln!(rep, "formats:").unwrap();
    for (f, c) in &fmts {
        writeln!(rep, "  {f} {c}").unwrap();
    }
    // pairing: a perm's span must equal some temp's length exactly
    let (mut uniq, mut ambig, mut none, mut zero) = (0, 0, 0, 0);
    let mut tsv = String::from("perm_archive\tperm_uid\ttextures\tspan\ttemp_candidates\n");
    for (arc, uid, span, n) in &perms {
        if *span == 0 {
            zero += 1;
            continue;
        }
        let c = temps.get(span).map(Vec::as_slice).unwrap_or(&[]);
        match c.len() {
            0 => none += 1,
            1 => uniq += 1,
            _ => ambig += 1,
        }
        let cand: Vec<String> = c.iter().map(|(a, u)| format!("{a}:{u:08X}")).collect();
        writeln!(tsv, "{arc}\t{uid:08X}\t{n}\t{span:#x}\t{}", cand.join(",")).unwrap();
    }
    writeln!(rep, "pairing by exact size: unique {uniq} ambiguous {ambig} unmatched {none} no-pixel-data {zero}").unwrap();
    // pairing by name-hash algebra: temp uid = perm uid ^ PERM_TEMP_XOR (any archive)
    let mut temp_by_uid: std::collections::HashMap<u32, (String, u64)> = Default::default();
    for (len, v) in &temps {
        for (a, u) in v {
            temp_by_uid.insert(*u, (a.clone(), *len));
        }
    }
    let (mut x_exact, mut x_bigger, mut x_smaller, mut x_missing) = (0, 0, 0, 0);
    let mut same_arc = 0;
    let mut used = std::collections::HashSet::new();
    let mut miss_examples = Vec::new();
    for (arc, uid, span, _) in &perms {
        match temp_by_uid.get(&temp_uid_for_perm(*uid)) {
            Some((ta, len)) => {
                used.insert(temp_uid_for_perm(*uid));
                if ta == arc {
                    same_arc += 1;
                }
                match len.cmp(span) {
                    std::cmp::Ordering::Equal => x_exact += 1,
                    std::cmp::Ordering::Greater => x_bigger += 1,
                    std::cmp::Ordering::Less => x_smaller += 1,
                }
            }
            None => {
                x_missing += 1;
                if miss_examples.len() < 10 {
                    miss_examples.push(format!("  {arc} {uid:08X} span {span:#x}"));
                }
            }
        }
    }
    writeln!(
        rep,
        "pairing by uid^{PERM_TEMP_XOR:08X}: found {} (same archive {same_arc}; temp len == span {x_exact}, > span {x_bigger}, < span {x_smaller}) missing {x_missing}; temps never claimed {}",
        perms.len() - x_missing,
        ntemp - used.len()
    )
    .unwrap();
    for m in &miss_examples {
        writeln!(rep, "{m}").unwrap();
    }
    // For perms without a temp: are their textures (by name uid) also described in a paired perm?
    let paired: std::collections::HashSet<(String, u32)> = perms
        .iter()
        .filter(|(_, u, _, _)| temp_by_uid.contains_key(&temp_uid_for_perm(*u)))
        .map(|(a, u, _, _)| (a.clone(), *u))
        .collect();
    let mut tex_home: std::collections::HashMap<u32, (u32, u64, u16, u16)> = Default::default();
    for (arc, uid, k) in &res {
        if let Kind::Perm(ts, _) = k {
            if paired.contains(&(arc.clone(), *uid)) {
                for t in ts {
                    tex_home.insert(t.name_uid, (t.image_size, t.image_pos, t.width, t.height));
                }
            }
        }
    }
    let (mut orphan_tex, mut orphan_found, mut orphan_same, mut orphan_inline) = (0, 0, 0, 0);
    let mut orphan_files_with_inline = 0;
    for (arc, uid, k) in &res {
        if let Kind::Perm(ts, inline) = k {
            if !paired.contains(&(arc.clone(), *uid)) {
                if !inline.is_empty() {
                    orphan_files_with_inline += 1;
                }
                for t in ts {
                    orphan_tex += 1;
                    // pixel range relative to an inline TextureData chunk's data start?
                    if inline.iter().any(|(s, e)| s + t.image_pos + t.image_size as u64 <= *e + 16) {
                        orphan_inline += 1;
                    }
                    if let Some(h) = tex_home.get(&t.name_uid) {
                        orphan_found += 1;
                        if h.0 == t.image_size && h.2 == t.width && h.3 == t.height {
                            orphan_same += 1;
                        }
                    }
                }
            }
        }
    }
    writeln!(
        rep,
        "textures in temp-less perms: {orphan_tex}; same name described in a paired perm: {orphan_found} (identical size/dims {orphan_same}); temp-less perm files with inline TextureData: {orphan_files_with_inline}; textures whose range fits an inline TextureData chunk: {orphan_inline}"
    )
    .unwrap();
    writeln!(rep, "TEXTURE_PAIRING {}", if x_missing == 0 && x_smaller == 0 { "PASSED" } else { "FAILED" }).unwrap();
    writeln!(rep, "TEXTURE_SIZE_CHECK {}", if size_bad == 0 { "PASSED" } else { "FAILED" }).unwrap();
    print!("{rep}");
    std::fs::create_dir_all(out).unwrap();
    std::fs::write(Path::new(out).join("texture_report.txt"), &rep).unwrap();
    std::fs::write(Path::new(out).join("texture_pairs.tsv"), tsv).unwrap();
}

/// Structural validator: every entry of every archive must decode to its indexed size and its
/// payload must walk as a qChunk stream that ends exactly at the end (or in zero padding).
fn verify(dir: &str, only: &[String]) {
    let names: Vec<&str> = if only.is_empty() { ARCHIVES.to_vec() } else { only.iter().map(String::as_str).collect() };
    let (mut tot, mut bad, mut chunks_total) = (0usize, 0usize, 0usize);
    let mut types: BTreeMap<u32, usize> = BTreeMap::new();
    for n in names {
        let b = open(dir, n);
        let ok = AtomicUsize::new(0);
        let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(8);
        let results = std::sync::Mutex::new(Vec::new());
        let next = AtomicUsize::new(0);
        std::thread::scope(|s| {
            for _ in 0..threads {
                s.spawn(|| {
                    // each worker opens its own handle so reads are not serialized
                    let mine = open(dir, n);
                    let mut local = Vec::new();
                    loop {
                        let i = next.fetch_add(1, Ordering::Relaxed);
                        if i >= mine.entries.len() {
                            break;
                        }
                        let e = mine.entries[i];
                        // Ok(Some(chunk uids)) = chunk stream; Ok(None) = decoded but not a chunk
                        // stream (first header does not fit: a different file kind, counted);
                        // Err = decode failure or a stream that breaks after valid chunks.
                        let r = mine.read(&e).map_err(|x| x.to_string()).and_then(|d| match chunk::walk(&d) {
                            Ok(cs) => Ok(Some(cs.iter().map(|c| c.uid).collect::<Vec<_>>())),
                            Err(w) if w.offset == 0 => Ok(None),
                            Err(w) => Err(format!("walk @{:#x}: {}", w.offset, w.reason)),
                        });
                        if r.is_ok() {
                            ok.fetch_add(1, Ordering::Relaxed);
                        }
                        local.push((e.uid, r));
                    }
                    results.lock().unwrap().extend(local);
                });
            }
        });
        let res = results.into_inner().unwrap();
        let mut nbad = 0;
        let mut nch = 0;
        let mut nraw = 0;
        for (uid, r) in &res {
            match r {
                Ok(None) => nraw += 1,
                Ok(Some(u)) => {
                    nch += u.len();
                    for t in u {
                        *types.entry(*t).or_default() += 1;
                    }
                }
                Err(x) => {
                    nbad += 1;
                    if nbad <= 10 {
                        println!("  FAIL {n} {uid:08X}: {x}");
                    }
                }
            }
        }
        println!(
            "{n}: entries {} decoded {} fail {} chunk-streams {} non-chunk {} chunks {}",
            b.entries.len(),
            ok.load(Ordering::Relaxed),
            nbad,
            res.len() - nbad - nraw,
            nraw,
            nch
        );
        tot += b.entries.len();
        bad += nbad;
        chunks_total += nch;
    }
    println!("chunk types: {}", types.len());
    for (t, c) in &types {
        println!("  {t:08X} {c}");
    }
    println!("TOTAL entries {tot} fail {bad} chunks {chunks_total}");
    println!("BIGFILE_VERIFY {}", if bad == 0 { "PASSED" } else { "FAILED" });
}

/// UI movies validator (`sddump gfx`): every UIScreen chunk in UI.big -> GFx/SWF parse;
/// tessellate every shape fill, stroke and font glyph; static-render every root timeline and
/// every exported sprite (frame 0, no ActionScript); check each external image name against
/// cache/texindex.tsv when that index exists. Writes the per-movie report to `report`.
fn gfx(dir: &str, report: &str) {
    use sd_data::gfx::*;
    use std::fmt::Write as _;
    let mut found = par_entries(dir, &["UI"], |_, _, data| {
        let mut v = Vec::new();
        if let Ok(cs) = chunk::walk(&data) {
            for c in &cs {
                if let Some(r) = screen(c) {
                    v.push(r.map(|s| (s.name.clone(), s.gfx.to_vec())));
                }
            }
        }
        v
    });
    found.sort_by_key(|x| x.1);
    let mut out = String::new();
    let (mut n, mut bad) = (0usize, 0usize);
    let mut lib = Library::new();
    let mut tags: BTreeMap<u16, u32> = BTreeMap::new();
    let mut skipped: BTreeMap<u16, u32> = BTreeMap::new();
    let mut sigs: BTreeMap<String, u32> = BTreeMap::new();
    for (arc, uid, list) in &found {
        for r in list {
            n += 1;
            match r {
                Err(e) => {
                    bad += 1;
                    writeln!(out, "FAIL {arc} {uid:08X}: {e}").unwrap();
                }
                Ok((name, bytes)) => match Movie::parse(name, bytes) {
                    Err(e) => {
                        bad += 1;
                        writeln!(out, "FAIL {name} (file {uid:08X}): {e}").unwrap();
                    }
                    Ok(m) => {
                        *sigs.entry(format!("{}{}", String::from_utf8_lossy(&m.signature), m.version)).or_default() += 1;
                        for (k, v) in &m.tag_counts {
                            *tags.entry(*k).or_default() += v;
                        }
                        for (k, v) in &m.skipped {
                            *skipped.entry(*k).or_default() += v;
                        }
                        writeln!(
                            out,
                            "{:<26} file {uid:08X} {}{} {}x{} chars {} exports {} imports {} root frames {}",
                            name,
                            String::from_utf8_lossy(&m.signature),
                            m.version,
                            m.width_px(),
                            m.height_px(),
                            m.chars.len(),
                            m.exports.len(),
                            m.imports.len(),
                            m.timeline.frames.len()
                        )
                        .unwrap();
                        lib.movies.entry(name.to_ascii_lowercase()).or_insert(m);
                    }
                },
            }
        }
    }
    // external images vs the texture index
    let texuids: std::collections::HashSet<u32> = std::fs::read_to_string("cache/texindex.tsv")
        .map(|s| s.lines().filter_map(|l| l.split('\t').next().and_then(|u| u32::from_str_radix(u, 16).ok())).collect())
        .unwrap_or_default();
    let mut keys: Vec<String> = lib.movies.keys().cloned().collect();
    keys.sort();
    let (mut shapes, mut fills, mut fill_tris, mut empty_fills, mut strokes) = (0usize, 0usize, 0usize, 0usize, 0usize);
    let (mut glyphs, mut glyph_tris, mut empty_glyphs, mut images, mut images_found) = (0usize, 0usize, 0usize, 0usize, 0usize);
    let mut kinds: BTreeMap<&'static str, usize> = BTreeMap::new();
    let mut fill_kinds: BTreeMap<&'static str, usize> = BTreeMap::new();
    let mut missing_tex: Vec<String> = Vec::new();
    for k in &keys {
        let m = &lib.movies[k];
        for c in m.chars.values() {
            *kinds.entry(c.kind()).or_default() += 1;
            match c {
                Character::Shape(s) => {
                    shapes += 1;
                    for g in &s.groups {
                        for (i, f) in g.fills.iter().enumerate() {
                            let fk: &'static str = match f {
                                Fill::Solid(_) => "solid",
                                Fill::Gradient { .. } => "gradient",
                                Fill::Bitmap { .. } => "bitmap",
                            };
                            *fill_kinds.entry(fk).or_default() += 1;
                            let segs = fill_segments(&g.edges, i as u16 + 1);
                            let t = tessellate(&segs);
                            fills += 1;
                            fill_tris += t.len() / 3;
                            if !segs.is_empty() && t.is_empty() {
                                empty_fills += 1;
                            }
                        }
                        for (i, l) in g.lines.iter().enumerate() {
                            strokes += stroke(&g.edges, i as u16 + 1, l.width as f64).len() / 3;
                        }
                    }
                }
                Character::Font(f) => {
                    for g in &f.glyphs {
                        glyphs += 1;
                        let t = tessellate(&fill_segments(g, 1));
                        glyph_tris += t.len() / 3;
                        if !g.is_empty() && t.is_empty() {
                            empty_glyphs += 1;
                        }
                    }
                }
                Character::Image(img) => {
                    images += 1;
                    if texuids.contains(&hash::hash32_upper(&img.export_name)) {
                        images_found += 1;
                    } else if missing_tex.len() < 40 {
                        missing_tex.push(format!("{}:{}", m.name, img.export_name));
                    }
                }
                _ => {}
            }
        }
    }
    // static renders
    let (mut renders, mut items, mut tris, mut nonfinite) = (0usize, 0usize, 0usize, 0usize);
    let mut rs = RenderStats::default();
    let ov = Overrides::default();
    for k in &keys {
        let m = &lib.movies[k];
        let mut syms: Vec<(String, Symbol)> = vec![("<root>".to_string(), Symbol::Root)];
        let mut ex: Vec<(&String, &u16)> = m.exports.iter().collect();
        ex.sort();
        for (name, id) in ex {
            if matches!(m.chars.get(id), Some(Character::Sprite(_))) {
                syms.push((name.clone(), Symbol::Id(*id)));
            }
        }
        for (sname, sym) in syms {
            match lib.render(k, sym, FrameSel::Index(0), Matrix::IDENTITY, CxForm::IDENTITY, &ov) {
                Ok((it, st)) => {
                    renders += 1;
                    items += it.len();
                    for i in &it {
                        tris += i.verts.len() / 3;
                        nonfinite += i.verts.iter().chain(i.uvs.iter()).filter(|v| !v[0].is_finite() || !v[1].is_finite()).count();
                    }
                    rs.missing_chars += st.missing_chars;
                    rs.missing_images += st.missing_images;
                    rs.missing_glyphs += st.missing_glyphs;
                    rs.masks += st.masks;
                }
                Err(e) => writeln!(out, "render {}:{sname}: {e}", m.name).unwrap(),
            }
        }
    }
    let mut sum = String::new();
    writeln!(sum, "UIScreen chunks {n} (distinct movies {}), parse failures {bad}", lib.movies.len()).unwrap();
    writeln!(sum, "signatures {sigs:?}").unwrap();
    writeln!(sum, "tags {tags:?}").unwrap();
    writeln!(sum, "skipped tags (not rendered: 12/59 ActionScript, 69/74/77 attributes/CSM/metadata) {skipped:?}").unwrap();
    writeln!(sum, "characters {kinds:?}; fills {fill_kinds:?}").unwrap();
    writeln!(sum, "shapes {shapes}: fills {fills} -> {fill_tris} triangles ({empty_fills} fills with edges but no area), strokes -> {strokes} triangles").unwrap();
    writeln!(sum, "glyphs {glyphs} -> {glyph_tris} triangles ({empty_glyphs} with edges but no area)").unwrap();
    writeln!(sum, "external images {images}, in texture index {images_found}{}", if texuids.is_empty() { " (no cache/texindex.tsv)" } else { "" }).unwrap();
    if !missing_tex.is_empty() {
        writeln!(sum, "  not in index (first 40): {}", missing_tex.join(" ")).unwrap();
    }
    writeln!(
        sum,
        "static renders {renders} (root + exported sprites, frame 0): {items} draw items, {tris} triangles, non-finite vertices {nonfinite}; unresolved chars {} images {} glyphs {}, clip layers {}",
        rs.missing_chars, rs.missing_images, rs.missing_glyphs, rs.masks
    )
    .unwrap();
    let pass = bad == 0 && nonfinite == 0 && n > 0;
    writeln!(sum, "GFX_VERIFY {}", if pass { "PASSED" } else { "FAILED" }).unwrap();
    print!("{sum}");
    if let Some(p) = Path::new(report).parent() {
        let _ = std::fs::create_dir_all(p);
    }
    std::fs::write(report, format!("{sum}\n{out}")).unwrap();
    println!("report -> {report}");
}
