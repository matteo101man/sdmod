//! `sdpack ui-icon`: PNG -> HUD weapon icon texture pack, byte-modelled on the stock UI entry
//! `Data\UI\Icons_Weapon_SILVERBALLER_PISTOL_TP` (UI perm 333D05C8 / temp DC6005CC) [N]:
//! * perm: one Illusion::Texture chunk, uid = hash32(NAME), debug name NAME, Format 3 (DXT5),
//!   128x64, NumMips 1, AlphaStateUID A3833FDE, ImageDataByteSize 0x2000, ImageDataPosition 0x10,
//!   TextureDataHandle = GenerateResourceFileUID(Texture, temp path) (checked: E512355C for the
//!   stock path), all other bytes as every stock Texture descriptor.
//! * temp: one TextureData chunk of 0x2000 bytes.
//! Format 3 = BC3 [N: the stock blocks are BC4 alpha (ff 00 49 92 24 49 92 24 = all a1 = 0)
//! + BC1 colour (ffff ffff = white); sd-data decodes them with decode_bc3].
//!
//!   sdpack ui-icon <png> --name ICONS_WEAPON_MP40 --path "Data\Mods\MP40\Icons_Weapon_MP40_TP"
//!                  --out <src dir> [--game <dir>] [--preview <dir>] [--style auto|stock|white|keep]

use crate::bc::Rgba;
use crate::weapon::{self, TexIn, CHUNK_TEXTURE, CHUNK_TEXTURE_DATA};
use sd_data::chunk;
use sd_data::hash::hash32;
use sd_data::texture::Texture;
use std::path::{Path, PathBuf};

pub const STOCK_ICON_PERM: u32 = 0x333D_05C8;
pub const ICON_ALPHA_STATE: u32 = 0xA383_3FDE; // stock UI icon alpha state (name unresolved)
pub const W: usize = 128;
pub const H: usize = 64;

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

/// Fit into W x H preserving aspect, centred, padding = transparent white (as the stock icon's
/// empty blocks: colour ffff, alpha 0).
pub fn fit(src: &Rgba) -> Rgba {
    let s = (W as f32 / src.w as f32).min(H as f32 / src.h as f32);
    let (w, h) = (((src.w as f32 * s).round() as usize).clamp(1, W), ((src.h as f32 * s).round() as usize).clamp(1, H));
    let r = if (w, h) == (src.w, src.h) { src.clone() } else { src.resized(w, h) };
    let mut out = Rgba::new(W, H, [255, 255, 255, 0]);
    let (x0, y0) = ((W - w) / 2, (H - h) / 2);
    for y in 0..h {
        for x in 0..w {
            out.set(x0 + x, y0 + y, r.get(x, y));
        }
    }
    out
}

/// Stock icon style: a white silhouette, the shape carried by alpha. Converts any icon to it:
/// rgb = white, alpha kept (premultiplied-looking grey icons keep their coverage).
pub fn to_white(img: &Rgba) -> Rgba {
    let mut o = img.clone();
    for p in o.px.chunks_exact_mut(4) {
        p[0] = 255;
        p[1] = 255;
        p[2] = 255;
    }
    o
}

fn lum(p: &[u8]) -> f32 {
    0.299 * p[0] as f32 + 0.587 * p[1] as f32 + 0.114 * p[2] as f32
}

fn pct(v: &mut [f32], q: f32) -> f32 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() - 1) as f32 * q).round() as usize]
}

/// Stock icon look (measured on the decoded SILVERBALLER icon): a light grey shaded silhouette,
/// shape in alpha. Our visible texels' luminance range (5th..95th percentile) is remapped
/// linearly onto the stock icon's range, output neutral grey; alpha unchanged. Returns the
/// (stock, input) ranges for the log.
pub fn match_tone(img: &Rgba, stock: &Rgba) -> (Rgba, (f32, f32), (f32, f32)) {
    let vis = |r: &Rgba| -> Vec<f32> { r.px.chunks_exact(4).filter(|p| p[3] >= 128).map(lum).collect() };
    let (mut sv, mut iv) = (vis(stock), vis(img));
    if sv.is_empty() || iv.is_empty() {
        return (to_white(img), (255.0, 255.0), (0.0, 0.0));
    }
    let (s0, s1) = (pct(&mut sv, 0.05), pct(&mut sv, 0.95));
    let (i0, i1) = (pct(&mut iv, 0.05), pct(&mut iv, 0.95));
    let mut o = img.clone();
    for p in o.px.chunks_exact_mut(4) {
        let t = ((lum(p) - i0) / (i1 - i0).max(1.0)).clamp(0.0, 1.0);
        let g = (s0 + t * (s1 - s0)).round().clamp(0.0, 255.0) as u8;
        p[0] = g;
        p[1] = g;
        p[2] = g;
    }
    (o, (s0, s1), (i0, i1))
}

/// (mean |rgb - white| over texels with alpha >= 128, fraction of such texels)
pub fn whiteness(img: &Rgba) -> (f32, f32) {
    let mut n = 0usize;
    let mut d = 0f64;
    for p in img.px.chunks_exact(4) {
        if p[3] >= 128 {
            n += 1;
            d += (765 - p[0] as u32 - p[1] as u32 - p[2] as u32) as f64 / 3.0;
        }
    }
    (if n > 0 { (d / n as f64) as f32 } else { 0.0 }, n as f32 / (img.w * img.h) as f32)
}

pub fn build(img: &Rgba, name: &str, temp_path: &str) -> (Vec<u8>, Vec<u8>) {
    let t = TexIn { name: name.to_ascii_uppercase(), format: 3, mips: vec![img.clone()], alpha_state: ICON_ALPHA_STATE };
    weapon::build_texture_set(&[t], temp_path)
}

fn decode(perm: &[u8], temp: &[u8]) -> Result<(Texture, Rgba), String> {
    let cs = chunk::walk(perm).map_err(|e| format!("{e:?}"))?;
    let t = cs.iter().find_map(Texture::parse).ok_or("no texture chunk")?;
    let im = t.decode_mip0(temp)?;
    Ok((t, Rgba { w: im.width as usize, h: im.height as usize, px: im.rgba }))
}

fn save_png(path: &Path, img: &Rgba) -> Result<(), String> {
    let im = sd_data::texture::Image { width: img.w as u32, height: img.h as u32, rgba: img.px.clone() };
    sd_data::texture::write_png(path, &im).map_err(|e| format!("{}: {e}", path.display()))
}

/// Read-back + byte comparison with the stock icon pack. Returns failures.
pub fn validate(perm: &[u8], temp: &[u8], name: &str, temp_path: &str, src: &Rgba, stock_perm: &[u8], stock_temp_len: usize) -> Vec<String> {
    let mut fails = Vec::new();
    let mut ok = |c: bool, w: String| {
        println!("  {} {w}", if c { "ok  " } else { "FAIL" });
        if !c {
            fails.push(w);
        }
    };
    let up = name.to_ascii_uppercase();
    match decode(perm, temp) {
        Ok((t, im)) => {
            ok(t.name == up && t.name_uid == hash32(&up), format!("Texture::parse: {} uid {:08X} = hash32(name)", t.name, t.name_uid));
            ok(t.format_raw == 3 && (t.width, t.height, t.mips) == (128, 64, 1), format!("format {} {}x{} mips {}", t.format_raw, t.width, t.height, t.mips));
            ok(t.alpha_state_uid == ICON_ALPHA_STATE && t.image_pos == 0x10 && t.image_size == 0x2000, format!("alpha state {:08X}, image @{:#x} size {:#x}", t.alpha_state_uid, t.image_pos, t.image_size));
            let cs = chunk::walk(perm).unwrap();
            let tdh = u32::from_le_bytes(cs[0].data()[0xB0..0xB4].try_into().unwrap());
            ok(tdh == weapon::texture_data_uid(temp_path), format!("TextureDataHandle {tdh:08X} = link uid of {temp_path}"));
            let mut amax = 0i32;
            let mut cerr = 0f64;
            let mut n = 0;
            for (a, b) in im.px.chunks_exact(4).zip(src.px.chunks_exact(4)) {
                amax = amax.max((a[3] as i32 - b[3] as i32).abs());
                if b[3] >= 128 {
                    cerr += (0..3).map(|k| (a[k] as i32 - b[k] as i32).abs() as f64).sum::<f64>() / 3.0;
                    n += 1;
                }
            }
            ok(amax <= 20, format!("decode_mip0 (BC3): alpha max error {amax}"));
            ok(n == 0 || cerr / n as f64 <= 12.0, format!("decode_mip0 (BC3): colour mean error {:.2} over {n} visible texels", if n > 0 { cerr / n as f64 } else { 0.0 }));
        }
        Err(e) => ok(false, format!("read-back: {e}")),
    }
    let cs = chunk::walk(perm).map_err(|e| format!("{e:?}")).unwrap_or_default();
    let sc = chunk::walk(stock_perm).map_err(|e| format!("{e:?}")).unwrap_or_default();
    if let (Some(a), Some(b)) = (cs.first(), sc.first()) {
        let d: Vec<usize> = (0..a.data().len().max(b.data().len())).filter(|&i| a.data().get(i) != b.data().get(i)).collect();
        let allowed = |i: usize| (0x18..0x1C).contains(&i) || (0x34..0x58).contains(&i) || (0xB0..0xB4).contains(&i);
        ok(cs.len() == 1 && a.uid == CHUNK_TEXTURE && a.chunk_size == b.chunk_size && a.offset == 0, format!("perm: one Texture chunk of {:#x} bytes like stock", a.chunk_size));
        ok(d.iter().all(|&i| allowed(i)), format!("descriptor == stock SILVERBALLER byte for byte except uid, debug name, TextureDataHandle ({} bytes differ{})", d.len(), if d.iter().all(|&i| allowed(i)) { String::new() } else { format!(": {:x?}", d.iter().filter(|&&i| !allowed(i)).collect::<Vec<_>>()) }));
        ok(perm.len() == stock_perm.len(), format!("perm size {:#x} == stock", perm.len()));
    }
    let tc = chunk::walk(temp).unwrap_or_default();
    ok(tc.len() == 1 && tc[0].uid == CHUNK_TEXTURE_DATA && temp.len() == stock_temp_len, format!("temp: one TextureData chunk, {:#x} bytes (stock {:#x})", temp.len(), stock_temp_len));
    fails
}

pub fn cmd(args: &[String], game_default: &str) -> Result<(), String> {
    let png = PathBuf::from(args.first().filter(|a| !a.starts_with("--")).ok_or("ui-icon: missing <png>")?);
    let name = arg(args, "--name").ok_or("missing --name")?;
    let path = arg(args, "--path").ok_or("missing --path")?;
    let out = PathBuf::from(arg(args, "--out").ok_or("missing --out")?);
    let game = PathBuf::from(arg(args, "--game").unwrap_or_else(|| game_default.into()));
    let style = arg(args, "--style").unwrap_or_else(|| "auto".into());
    if !path.to_ascii_lowercase().starts_with("data\\mods\\") {
        return Err("--path must be under Data\\Mods\\ (additive rule)".into());
    }
    if name.len() > 35 || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') {
        return Err("--name: up to 35 chars [A-Za-z0-9_]".into());
    }
    let stock_perm = weapon::read_entry(&game, "UI", STOCK_ICON_PERM)?;
    let stock_temp = weapon::read_entry(&game, "UI", STOCK_ICON_PERM ^ sd_data::texture::PERM_TEMP_XOR)?;
    let (_, stock_img) = decode(&stock_perm, &stock_temp)?;
    let (sw, scov) = whiteness(&stock_img);
    println!("stock ICONS_WEAPON_SILVERBALLER_PISTOL: visible texels {:.1}%, mean distance from white {sw:.1}/255", scov * 100.0);

    let (w, h, px) = crate::glb::load_png(&png)?;
    let src = Rgba { w: w as usize, h: h as usize, px };
    let mut img = fit(&src);
    let (iw, icov) = whiteness(&img);
    println!("input {}: {w}x{h} -> fitted into {W}x{H}; visible texels {:.1}%, mean distance from white {iw:.1}/255", png.display(), icov * 100.0);
    let style = if style == "auto" { if (iw - sw).abs() > 40.0 { "stock".to_string() } else { "keep".to_string() } } else { style };
    match style.as_str() {
        "stock" => {
            let (o, sr, ir) = match_tone(&img, &stock_img);
            img = o;
            println!("style: converted to the stock look (light grey shaded silhouette): luminance {:.0}..{:.0} -> stock {:.0}..{:.0} (5th..95th pct of visible texels), alpha kept", ir.0, ir.1, sr.0, sr.1);
        }
        "white" => {
            img = to_white(&img);
            println!("style: flat white silhouette, alpha kept");
        }
        "keep" => println!("style: kept as is"),
        s => return Err(format!("--style {s}: auto | stock | white | keep")),
    }

    let temp_path = format!("{path}.temp.bin");
    let (perm, temp) = build(&img, &name, &temp_path);
    let files = vec![(format!("{path}.perm.bin"), perm), (temp_path.clone(), temp)];
    weapon::collision_check(&game, &files)?;
    for (gp, d) in &files {
        let f = weapon::out_file(&out, gp);
        std::fs::create_dir_all(f.parent().unwrap()).map_err(|e| e.to_string())?;
        std::fs::write(&f, d).map_err(|e| format!("{}: {e}", f.display()))?;
        println!("wrote {} ({} bytes) uid {:08X}", f.display(), d.len(), sd_data::bigfile::path_uid(gp));
    }
    if let Some(dir) = arg(args, "--preview") {
        let dir = PathBuf::from(dir);
        std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
        save_png(&dir.join("stock_ICONS_WEAPON_SILVERBALLER_PISTOL.png"), &stock_img)?;
        let (_, ours) = decode(&files[0].1, &files[1].1)?;
        save_png(&dir.join(format!("{}.png", name.to_ascii_uppercase())), &ours)?;
        save_png(&dir.join(format!("{}_input_fitted.png", name.to_ascii_uppercase())), &fit(&src))?;
        println!("previews in {} (decoded from the BC3 data)", dir.display());
    }
    let fails = validate(&files[0].1, &files[1].1, &name, &temp_path, &img, &stock_perm, stock_temp.len());
    if fails.is_empty() {
        println!("UI_ICON_VERIFY PASSED");
        Ok(())
    } else {
        Err(format!("UI_ICON_VERIFY FAILED ({} checks)", fails.len()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const GAME: &str = r"D:\Games\Sleeping Dogs Definitive Edition";

    #[test]
    fn icon_round_trip_and_stock_layout() {
        // synthetic white silhouette on transparent, wider than 2:1 to exercise the fit
        let mut src = Rgba::new(200, 80, [255, 255, 255, 0]);
        for y in 20..60 {
            for x in 10..190 {
                src.set(x, y, [255, 255, 255, 255]);
            }
        }
        let img = fit(&src);
        assert_eq!((img.w, img.h), (128, 64));
        assert_eq!(img.get(0, 0)[3], 0);
        assert_eq!(img.get(64, 32)[3], 255);
        let tp = r"Data\Mods\T1\Icons_Weapon_T1_TP.temp.bin";
        let (perm, temp) = build(&img, "ICONS_WEAPON_T1", tp);
        let (t, im) = decode(&perm, &temp).unwrap();
        assert_eq!((t.width, t.height, t.format_raw, t.mips), (128, 64, 3, 1));
        assert_eq!(im.get(64, 32), [255, 255, 255, 255]);
        assert_eq!(im.get(0, 0)[3], 0);
        let game = Path::new(GAME);
        if !game.join("UI.bix").exists() {
            eprintln!("skipped stock comparison: no game install");
            return;
        }
        let sp = weapon::read_entry(game, "UI", STOCK_ICON_PERM).unwrap();
        let st = weapon::read_entry(game, "UI", STOCK_ICON_PERM ^ sd_data::texture::PERM_TEMP_XOR).unwrap();
        // the stock temp path gives the stock link uid
        assert_eq!(weapon::texture_data_uid(r"Data\UI\Icons_Weapon_SILVERBALLER_PISTOL_TP.temp.bin"), 0xE512_355C);
        let fails = validate(&perm, &temp, "ICONS_WEAPON_T1", tp, &img, &sp, st.len());
        assert!(fails.is_empty(), "{fails:?}");
        // re-encoding the decoded stock icon reproduces a pack of identical layout
        let (_, simg) = decode(&sp, &st).unwrap();
        let (p2, t2) = build(&simg, "ICONS_WEAPON_SILVERBALLER_PISTOL", r"Data\UI\Icons_Weapon_SILVERBALLER_PISTOL_TP.temp.bin");
        assert_eq!(p2, sp, "descriptor must be byte-identical to stock");
        assert_eq!(t2.len(), st.len());
    }
}
