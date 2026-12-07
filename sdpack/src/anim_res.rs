//! AnimationResource (chunk 0x8ACF9964) reader helpers + inspection commands.
//! Format notes: specs/ANIMATION.md.

use sd_data::anim::{AnimRes, CHUNK_ANIMATION};
use sd_data::bigfile::BigFile;
use sd_data::chunk;
use sd_data::havok::Packfile;
use sd_data::rig::Rig;
use sd_data::spline::{Binding, SplineAnim};
use std::path::{Path, PathBuf};

pub fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

pub fn positional(args: &[String]) -> Vec<String> {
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

/// A stock clip located in an archive: (archive name, file uid, whole file bytes, chunk index).
pub struct Found {
    pub archive: String,
    pub file_uid: u32,
    pub data: Vec<u8>,
}

/// Find the file holding AnimationResource `name` (resource uid = hash32_upper(name) [N, checked
/// in `info`]). Scans the archive's entries in parallel; `file_hint` skips the scan.
pub fn find_clip(game: &Path, archive: &str, name: &str, file_hint: Option<u32>) -> Result<Found, String> {
    let b = BigFile::open(game.join(archive)).map_err(|e| format!("{archive}: {e}"))?;
    let want = name.to_ascii_lowercase();
    let has = |d: &[u8]| -> bool {
        chunk::walk(d).map(|cs| cs.iter().any(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(&want)))).unwrap_or(false)
    };
    if let Some(u) = file_hint {
        let e = b.find(u).ok_or(format!("file {u:08X} not in {archive}"))?;
        let d = b.read(e).map_err(|e| e.to_string())?;
        if has(&d) {
            return Ok(Found { archive: archive.into(), file_uid: u, data: d });
        }
    }
    let n = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(8);
    let entries = b.entries.clone();
    let hit: Option<u32> = std::thread::scope(|s| {
        let hs: Vec<_> = (0..n)
            .map(|k| {
                let (b, entries, has) = (&b, &entries, &has);
                s.spawn(move || entries.iter().skip(k).step_by(n).find(|e| b.read(e).map(|d| has(&d)).unwrap_or(false)).map(|e| e.uid))
            })
            .collect();
        hs.into_iter().filter_map(|h| h.join().ok().flatten()).next()
    });
    let u = hit.ok_or(format!("clip {name} not found in {archive}"))?;
    let d = b.read(b.find(u).unwrap()).map_err(|e| e.to_string())?;
    Ok(Found { archive: archive.into(), file_uid: u, data: d })
}

pub fn basic_male(game: &Path) -> Result<Rig, String> {
    rig_named(game, "Characters", 0x3592_CD1B, "BasicMale")
}

pub fn rig_named(game: &Path, archive: &str, file: u32, name: &str) -> Result<Rig, String> {
    let b = BigFile::open(game.join(archive)).map_err(|e| e.to_string())?;
    let d = b.read(b.find(file).ok_or("rig file")?).map_err(|e| e.to_string())?;
    let cs = chunk::walk(&d).map_err(|e| format!("{e:?}"))?;
    cs.iter().filter_map(|c| Rig::parse(c).ok().flatten()).find(|r| r.name.eq_ignore_ascii_case(name)).ok_or(format!("rig {name} not found"))
}

fn hex(b: &[u8], base: usize) {
    for (i, row) in b.chunks(16).enumerate() {
        let h: Vec<String> = row.iter().map(|x| format!("{x:02X}")).collect();
        let a: String = row.iter().map(|&x| if (0x20..0x7F).contains(&x) { x as char } else { '.' }).collect();
        println!("  {:06X}: {:<48} {a}", base + i * 16, h.join(" "));
    }
}

pub fn cmd_info(args: &[String], dg: &str) -> Result<(), String> {
    let pos = positional(args);
    let name = pos.first().ok_or("info: <clip name>")?;
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let archive = arg(args, "--archive").unwrap_or("Animation".into());
    let hint = arg(args, "--file").and_then(|s| u32::from_str_radix(&s, 16).ok());
    let f = find_clip(&game, &archive, name, hint)?;
    let cs = chunk::walk(&f.data).map_err(|e| format!("{e:?}"))?;
    println!("{} file {:08X}: {} bytes, {} chunks", f.archive, f.file_uid, f.data.len(), cs.len());
    let mut kinds = std::collections::BTreeMap::new();
    for c in &cs {
        *kinds.entry(c.uid).or_insert(0) += 1;
    }
    println!("  chunk kinds {kinds:X?}");
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).unwrap();
    println!("chunk @{:#x}: uid {:08X} chunk_size {:#x} data_size {:#x} data_offset {:#x}", c.offset, c.uid, c.chunk_size, c.data_size, c.data_offset);
    println!("  resource uid {:08X}  hash32_upper(name) {:08X}", c.resource_uid().unwrap_or(0), sd_data::hash::hash32_upper(name));
    let ar = AnimRes::parse(c)?.unwrap();
    let p = c.data();
    println!("payload header (0..{:#x}):", ar.offset);
    hex(&p[..ar.offset], 0);
    let pf = &ar.pf;
    println!("packfile @payload+{:#x}: version {} contents '{}' ({} bytes to end of payload)", ar.offset, pf.version, pf.contents_version, p.len() - ar.offset);
    hex(&p[ar.offset..ar.offset + 0x40], 0);
    for (i, s) in pf.sections.iter().enumerate() {
        let sh = 0x40 + i * 0x40;
        let offs: Vec<u32> = (0..6).map(|k| u32::from_le_bytes(pf.bytes[sh + 0x18 + 4 * k..sh + 0x1C + 4 * k].try_into().unwrap())).collect();
        println!("  section {i} '{}' start {:#x} offsets(local,global,virtual,exports,imports,end) {:x?}", s.tag, s.start, offs);
    }
    let cn = &pf.sections[0];
    println!("  __classnames__:");
    hex(&pf.bytes[cn.start..cn.data.end.max(cn.start)], cn.start);
    for (si, off, cls) in &pf.objects {
        println!("  object sec {si} @{off:#x} {cls}");
    }
    let mut fx: Vec<_> = pf.fixups.iter().map(|(k, v)| (k.1, v.section, v.offset)).collect();
    fx.sort();
    println!("  fixups (src -> sec:dst): {:x?}", fx);
    if let Some(o) = pf.find_objects("hkaSplineCompressedAnimation").next() {
        println!("hkaSplineCompressedAnimation object bytes:");
        hex(&pf.at(o)[..0xB0], o.offset);
        let a = SplineAnim::read(pf, o)?;
        println!(
            "  duration {} tracks {} floats {} frames {} blocks {} maxFramesPerBlock {} blockDur {} frameDur {} rotQuant {:?}",
            a.duration,
            a.num_tracks,
            a.num_float_tracks,
            a.num_frames,
            a.blocks.len(),
            a.max_frames_per_block,
            a.block_duration,
            a.frame_duration,
            a.rot_quant
        );
        // per-block mask bytes of block 0
        let (db, _) = pf.array(sd_data::havok::Ptr { section: o.section, offset: o.offset + 152 });
        let data = pf.at(db.unwrap());
        println!("  block0 masks (quant,pos,rot,scale):");
        for t in 0..a.num_tracks {
            print!(" {:02X}{:02X}{:02X}{:02X}", data[t * 4], data[t * 4 + 1], data[t * 4 + 2], data[t * 4 + 3]);
        }
        println!();
    }
    let bm = basic_male(&game).ok();
    if let Some(o) = pf.find_objects("hkaAnimationBinding").next() {
        println!("hkaAnimationBinding object bytes:");
        hex(&pf.at(o)[..0x58], o.offset);
        let b = Binding::read(pf, o);
        println!("  skeleton '{}' blend_hint {} tracks {}", b.skeleton_name, b.blend_hint, b.track_to_bone.len());
        if let Some(r) = &bm {
            let names: Vec<String> = b.track_to_bone.iter().map(|&i| r.skeleton.bones.get(i as usize).cloned().unwrap_or(format!("#{i}"))).collect();
            println!("  bones (BasicMale): {}", names.join(", "));
        }
    }
    if let Some(o) = pf.find_objects("hkaDefaultAnimatedReferenceFrame").next() {
        let rm = sd_data::spline::RootMotion::read(pf, o).unwrap();
        println!("root motion: up {:?} fwd {:?} dur {} samples {} first {:?} last {:?}", rm.up, rm.forward, rm.duration, rm.samples.len(), rm.samples.first(), rm.samples.last());
    }
    if let Some(o) = pf.find_objects("hkaSplineCompressedAnimation").next() {
        let a = SplineAnim::read(pf, o)?;
        let b = pf.find_objects("hkaAnimationBinding").next().map(|x| Binding::read(pf, x));
        let s0 = a.sample(0.0);
        let present = a.pos_present();
        println!("frame 0:");
        for (t, (pp, q, sc)) in s0.iter().enumerate() {
            let bi = b.as_ref().and_then(|b| b.track_to_bone.get(t).copied()).unwrap_or(t as i16);
            let n = bm.as_ref().and_then(|r| r.skeleton.bones.get(bi as usize).cloned()).unwrap_or_default();
            println!("  {t:3} {n:24} t {:?} present {:?} q {:?} s {:?}", pp, present.get(t), q, sc);
        }
    }
    Ok(())
}

pub fn cmd_banks(args: &[String], dg: &str) -> Result<(), String> {
    use sd_data::actiontree::ActionTree;
    let pos = positional(args);
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let names: Vec<u32> = pos.iter().map(|n| sd_data::hash::hash32_upper(n)).collect();
    let b = BigFile::open(game.join("Global")).map_err(|e| e.to_string())?;
    for e in &b.entries {
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in &cs {
            let Ok(Some(t)) = ActionTree::parse(c) else { continue };
            let clips = t.bank_clips();
            for (k, (u, off)) in clips.iter().enumerate() {
                if let Some(i) = names.iter().position(|n| n == u) {
                    println!("{} (file {:08X}) bank root name {:08X}: clip #{k}/{} {} @{off:#x}", t.name, e.uid, t.bank_name(), clips.len(), pos[i]);
                    let g = t.root.unwrap();
                    println!("  AnimationGroup root @{g:#x}:");
                    hex(&c.data()[g..g + 0x90], g);
                    println!("  SkeletalAnimation @{off:#x}:");
                    hex(&c.data()[*off..*off + 0xC0], *off);
                    let names: std::collections::HashMap<u32, String> = std::fs::read_to_string(arg(args, "--classes").unwrap_or("D:/Games/gamesfordecomp/ports/sleepingdogs/cache/rtti_classes.txt".into())).unwrap_or_default().lines().map(|n| (sd_data::hash::hash32(n), n.to_string())).collect();
                    for tr in t.clip_tracks(*off) {
                        let cl = t.class_of(tr).map(|u| names.get(&u).cloned().unwrap_or(format!("{u:08X}"))).unwrap_or_default();
                        println!("    event track {cl} t {:?}", t.track_times(tr));
                    }
                }
            }
        }
    }
    Ok(())
}

pub fn cmd_roundtrip(args: &[String], dg: &str) -> Result<(), String> {
    crate::anim_retarget::roundtrip(args, dg)
}

#[allow(dead_code)]
pub fn packfile_of<'a>(c: &chunk::Chunk<'a>) -> Result<Packfile<'a>, String> {
    Ok(AnimRes::parse(c)?.ok_or("not an AnimationResource")?.pf)
}

/// `sdanim survey`: spline degree / knot / quantization statistics over every stock clip.
pub fn cmd_survey(args: &[String], dg: &str) -> Result<(), String> {
    use sd_data::spline::{QuatTrack, VecTrack};
    use std::collections::BTreeMap;
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let b = BigFile::open(game.join("Animation")).map_err(|e| e.to_string())?;
    let mut deg: BTreeMap<(char, usize), usize> = BTreeMap::new();
    let mut knot_kind: BTreeMap<String, usize> = BTreeMap::new();
    let mut masks: BTreeMap<u8, usize> = BTreeMap::new();
    let mut clips = 0;
    let mut noref = 0;
    let mut fpb: BTreeMap<u32, usize> = BTreeMap::new();
    for e in &b.entries {
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in &cs {
            let Ok(Some(ar)) = AnimRes::parse(c) else { continue };
            let Some(o) = ar.pf.find_objects("hkaSplineCompressedAnimation").next() else { continue };
            let Ok(a) = SplineAnim::read(&ar.pf, o) else { continue };
            clips += 1;
            *fpb.entry(a.max_frames_per_block).or_default() += 1;
            if ar.pf.find_objects("hkaDefaultAnimatedReferenceFrame").next().is_none() {
                noref += 1;
            }
            let (db, _) = ar.pf.array(sd_data::havok::Ptr { section: o.section, offset: o.offset + 152 });
            if let Some(db) = db {
                let data = ar.pf.at(db);
                for t in 0..a.num_tracks {
                    *masks.entry(data.get(t * 4).copied().unwrap_or(0)).or_default() += 1;
                }
            }
            for blk in &a.blocks {
                for t in blk {
                    let mut note = |kind: char, d: usize, knots: &[u8], n: usize| {
                        *deg.entry((kind, d)).or_default() += 1;
                        // clamped uniform?  [0;d+1] 1..n-d [n-d+1 ... ]
                        let uni = knots.windows(2).all(|w| w[1] >= w[0]);
                        let first = knots.iter().take(d + 1).all(|&k| k == knots[0]);
                        let k = format!("{kind} deg{d} {} {}", if first { "clamped" } else { "open" }, if uni { "monotone" } else { "BAD" });
                        *knot_kind.entry(k).or_default() += 1;
                        let _ = n;
                    };
                    if let VecTrack::Spline { degree, knots, comps } = &t.pos {
                        note('p', *degree, knots, comps.iter().map(|c| c.len()).max().unwrap_or(0));
                    }
                    if let QuatTrack::Spline { degree, knots, points } = &t.rot {
                        note('r', *degree, knots, points.len());
                    }
                    if let VecTrack::Spline { degree, knots, comps } = &t.scale {
                        note('s', *degree, knots, comps.iter().map(|c| c.len()).max().unwrap_or(0));
                    }
                }
            }
        }
    }
    println!("clips {clips} (without reference frame {noref}); max frames per block {fpb:?}");
    println!("spline degrees {deg:?}");
    for (k, v) in knot_kind {
        println!("  {k}: {v}");
    }
    println!("quantization bytes {:X?}", masks);
    Ok(())
}

/// `sdanim bankrefs [filter]`: every AnimationBankReferenceTrack (bank name BinString @+0x40)
/// in every ActionTreeResource, with the owning node's name uid.
pub fn cmd_bankrefs(args: &[String], dg: &str) -> Result<(), String> {
    use sd_data::actiontree::ActionTree;
    let pos = positional(args);
    let filt = pos.first().map(|s| s.to_ascii_lowercase());
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let cls = sd_data::hash::hash32("AnimationBankReferenceTrack");
    let b = BigFile::open(game.join("Global")).map_err(|e| e.to_string())?;
    for e in &b.entries {
        let Ok(d) = b.read(e) else { continue };
        let Ok(cs) = chunk::walk(&d) else { continue };
        for c in &cs {
            let Ok(Some(t)) = ActionTree::parse(c) else { continue };
            for (&off, &u) in &t.objects {
                if u != cls {
                    continue;
                }
                let name = (0x30..0x60).step_by(8).filter_map(|k| t.rd.binstr(off + k).filter(|x| x.len() > 2 && x.is_ascii()).map(|x| format!("+{k:#x}:{x}"))).collect::<Vec<_>>().join(" ");
                if filt.as_ref().is_some_and(|f| !name.to_ascii_lowercase().contains(f)) {
                    continue;
                }
                println!("{} @{off:#x}: bank '{}' prio {:?}", t.name, name, t.rd.u8(off + 0x48));
            }
        }
    }
    Ok(())
}

/// `sdanim rawpf <clip> --file X --at off --len n`: hex of the clip's packfile (offsets relative
/// to the packfile start).
pub fn cmd_rawpf(args: &[String], dg: &str) -> Result<(), String> {
    let pos = positional(args);
    let name = pos.first().ok_or("rawpf: <clip>")?;
    let game = PathBuf::from(arg(args, "--game").unwrap_or(dg.into()));
    let hint = arg(args, "--file").and_then(|s| u32::from_str_radix(&s, 16).ok());
    let at = arg(args, "--at").and_then(|s| usize::from_str_radix(s.trim_start_matches("0x"), 16).ok()).unwrap_or(0);
    let len = arg(args, "--len").and_then(|s| usize::from_str_radix(s.trim_start_matches("0x"), 16).ok()).unwrap_or(0x100);
    let f = find_clip(&game, "Animation", name, hint)?;
    let cs = chunk::walk(&f.data).map_err(|e| format!("{e:?}"))?;
    let c = cs.iter().find(|c| c.uid == CHUNK_ANIMATION && c.resource_name().is_some_and(|n| n.eq_ignore_ascii_case(name))).unwrap();
    let ar = AnimRes::parse(c)?.unwrap();
    let pf = &c.data()[ar.offset..];
    hex(&pf[at.min(pf.len())..(at + len).min(pf.len())], at);
    Ok(())
}
