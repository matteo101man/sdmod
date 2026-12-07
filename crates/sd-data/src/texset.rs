//! Character TextureSets: which real textures stand in for the placeholder slots of a
//! character model's materials (MODLOG 2026-11-22 "graphics fidelity").
//!
//! Findings [N data]:
//! * Character materials bind the Global B04A4C10 placeholders `DEFAULTDIFFUSE00`..`11` and
//!   `DEFAULTSPEC00`..`02` in texDiffuse / texSpecular (e.g. Wei_Head `WEI_HEAD_MAT|0`:
//!   texDiffuse = DEFAULTDIFFUSE00, S_Sleek `S_SLEEK_MAT`: DEFAULTDIFFUSE09). Every one of them
//!   is a 32x32 texture of pure white (255,255,255,255) -> the white faces and shoes.
//! * The character PropertySets name a `TextureSet` per component ("Data\Characters_New\
//!   S_Sleek_TS02"); it is an ordinary file `<Model>_TSnn.perm.bin` (+ temp) in the model's
//!   archive that holds only Texture chunks: the model's whole texture set, the placeholder
//!   fillers included (S_Sleek_TS00 S_SLEEK_A_D, TS01 S_SLEEK_B_D, TS03 S_SLEEK_C_D + a
//!   different spec map; T_JacketBase_TS01 swaps WEI_ARMS_D for WEI_ARMSBRUISED_D).
//! * The file holds no slot table (descriptors carry no alias; chunks are sorted by uid), and
//!   the placeholder index is consistent within a model only (Dbs_GrapplerA_Body: 00 = body,
//!   01 = head + eyes). How the engine pairs them is not decoded.
//!
//! Pairing rule here [I, checked on all 34 roster parts that use placeholders: every pick is
//! the expected texture, e.g. WEI_HEAD_D, S_SLEEK_A_D, H_YAKUZA_D for Wei_HeadGang]: per
//! placeholder, among the set's `_D` (diffuse) or `_S` (spec) textures, score
//! +100 if the candidate's stem equals the stem of a real texture of one of its materials
//! (WEI_HEAD_N -> WEI_HEAD_D), +10 if no material of the model references it already, plus
//! name-token overlap with the material names (`T_UNDERWEAR_MAT|1|AR~` -> WEI_ARMS_D); the
//! placeholders are served best score first, each taking a distinct texture while any is left.

use crate::hash::{hash32, hash32_replace_suffix};
use std::collections::{HashMap, HashSet};
use std::sync::OnceLock;

/// Which slot family a placeholder texture uid stands for: 'D' diffuse, 'S' specular.
pub fn placeholder_kind(uid: u32) -> Option<char> {
    static P: OnceLock<HashMap<u32, char>> = OnceLock::new();
    P.get_or_init(|| {
        let mut m = HashMap::new();
        for i in 0..12 {
            m.insert(hash32(&format!("DEFAULTDIFFUSE{i:02}")), 'D');
        }
        for i in 0..3 {
            m.insert(hash32(&format!("DEFAULTSPEC{i:02}")), 'S');
        }
        m
    })
    .get(&uid)
    .copied()
}

/// Archive uid of `<Model>_TS<nn>.perm.bin` from the uid of `<Model>.perm.bin` [N: entry uid =
/// hash32_upper(path), suffix swap is exact CRC algebra; Wei_Head BE8A62D8 -> TS00 A2834B76].
pub fn texture_set_file(model_perm_uid: u32, index: u32) -> u32 {
    hash32_replace_suffix(model_perm_uid, ".PERM.BIN", &format!("_TS{index:02}.PERM.BIN"))
}

/// One material slot bound to a placeholder.
#[derive(Debug, Clone)]
pub struct SlotUse {
    /// material resource name ("WEI_HEAD_MAT|0|WEI_H~T.wei_head.ufg")
    pub material: String,
    /// placeholder texture uid (DEFAULTDIFFUSEnn / DEFAULTSPECnn)
    pub placeholder: u32,
    /// names of the material's real textures (normal / spec / diffuse maps)
    pub own: Vec<String>,
}

const STOP: &[&str] = &["MAT", "MATL", "TEX", "SHADER", "MATERIAL", "UFG"];

fn tokens(s: &str) -> Vec<String> {
    s.to_ascii_uppercase().split('_').filter(|t| !t.is_empty() && !STOP.contains(t)).map(str::to_string).collect()
}

/// (base-name tokens, sub-material tokens) of "BASE|n|SUB~rest" / "BASE.file".
fn material_tokens(name: &str) -> (Vec<String>, Vec<String>) {
    let cut = |s: &str| s.split(['.', '~']).next().unwrap_or("").to_string();
    let seg: Vec<&str> = name.split('|').collect();
    let base = cut(seg.first().copied().unwrap_or(""));
    let sub = seg.get(2).map(|s| cut(*s)).unwrap_or_default();
    (tokens(&base), tokens(&sub))
}

fn token_score(cand: &[&str], toks: &[String], w: i32) -> i32 {
    let mut s = 0;
    for mt in toks {
        for c in cand {
            if *c == mt.as_str() {
                s += 2 * w;
                break;
            }
            // truncated sub-material names ("AR" for ARMS)
            if mt.len() >= 2 && c.starts_with(mt.as_str()) {
                s += w;
                break;
            }
        }
    }
    s
}

/// Placeholder uid -> texture uid of `set` ((name, uid) of the TextureSet's textures).
/// `referenced` = every real texture uid the model's materials bind.
pub fn assign(uses: &[SlotUse], referenced: &HashSet<u32>, set: &[(String, u32)]) -> HashMap<u32, u32> {
    // group the slots by placeholder (first-seen order)
    let mut order: Vec<u32> = Vec::new();
    let mut groups: HashMap<u32, Vec<&SlotUse>> = HashMap::new();
    for u in uses {
        if placeholder_kind(u.placeholder).is_none() {
            continue;
        }
        if !groups.contains_key(&u.placeholder) {
            order.push(u.placeholder);
        }
        groups.entry(u.placeholder).or_default().push(u);
    }
    // (best score, placeholder, ranked candidates (score, uid))
    let mut ranked: Vec<(i32, u32, Vec<(i32, u32)>)> = Vec::new();
    for ph in order {
        let g = &groups[&ph];
        let suffix = if placeholder_kind(ph) == Some('S') { "_S" } else { "_D" };
        let stems: HashSet<&str> = g
            .iter()
            .flat_map(|u| u.own.iter())
            .filter(|n| !n.starts_with("DEFAULT"))
            .filter_map(|n| n.rsplit_once('_').map(|x| x.0))
            .collect();
        let mut cands: Vec<(i32, u32)> = set
            .iter()
            .filter(|(n, _)| n.len() > 2 && n.ends_with(suffix))
            .map(|(n, uid)| {
                let stem = &n[..n.len() - 2];
                let ct: Vec<&str> = stem.split('_').filter(|t| !t.is_empty()).collect();
                let mut s: i32 = g
                    .iter()
                    .map(|u| {
                        let (b, sub) = material_tokens(&u.material);
                        token_score(&ct, &b, 1) + token_score(&ct, &sub, 2)
                    })
                    .sum();
                if stems.contains(stem) {
                    s += 100;
                }
                if !referenced.contains(uid) {
                    s += 10;
                }
                (s, *uid)
            })
            .collect();
        // best score first, ties -> lowest uid (deterministic)
        cands.sort_by(|a, b| b.0.cmp(&a.0).then(a.1.cmp(&b.1)));
        let best = cands.first().map_or(i32::MIN, |c| c.0);
        ranked.push((best, ph, cands));
    }
    ranked.sort_by(|a, b| b.0.cmp(&a.0));
    let mut used: HashSet<u32> = HashSet::new();
    let mut out = HashMap::new();
    for (_, ph, cands) in ranked {
        let pick = cands.iter().find(|c| !used.contains(&c.1)).or(cands.first());
        if let Some(&(_, uid)) = pick {
            used.insert(uid);
            out.insert(ph, uid);
        }
    }
    out
}

/// Put the TextureSet's textures into a decoded look's diffuse / specular slots. A specular
/// placeholder left unpaired is dropped (white spec = gloss 1 on characters would be a mirror
/// finish the game never shows [I]); an unpaired diffuse placeholder stays (white).
pub fn apply(look: &mut crate::material::Look, subst: &HashMap<u32, u32>) {
    if let Some(r) = look.diffuse.and_then(|d| subst.get(&d)) {
        look.diffuse = Some(*r);
    }
    if let Some(s) = look.specular {
        match subst.get(&s) {
            Some(r) => look.specular = Some(*r),
            None if placeholder_kind(s).is_some() => look.specular = None,
            None => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wei_head_and_headgang() {
        // Wei_Head: WEI_HEAD_D is also bound by the eye material, but its stem matches the
        // head material's own normal map WEI_HEAD_N
        let set: Vec<(String, u32)> =
            ["WEI_TEETH_D", "WEI_HAIR_D", "WEI_HEAD_D", "WEI_EYELASH_D", "WEI_HEAD_S"].iter().map(|n| (n.to_string(), hash32(n))).collect();
        let ph = hash32("DEFAULTDIFFUSE00");
        let uses = vec![SlotUse { material: "WEI_HEAD_MAT|0|WEI_H~T.wei_head.ufg".into(), placeholder: ph, own: vec!["WEI_HEAD_N".into(), "WEI_HEAD_S".into()] }];
        let refd: HashSet<u32> = [hash32("WEI_HEAD_D"), hash32("WEI_EYELASH_D"), hash32("WEI_HEAD_S")].into_iter().collect();
        assert_eq!(assign(&uses, &refd, &set)[&ph], hash32("WEI_HEAD_D"));
        // Wei_HeadGang: the unreferenced tattooed head wins over the eyelash map
        let set: Vec<(String, u32)> = ["H_YAKUZA_D", "WEI_EYELASH_D"].iter().map(|n| (n.to_string(), hash32(n))).collect();
        let uses = vec![
            SlotUse { material: "WEI_HEAD_MAT|2|WEI_E~i_headgang.ufg".into(), placeholder: ph, own: vec!["WEI_HEADGANG_N".into()] },
            SlotUse { material: "WEI_HEAD_MAT|0|WEI_H~i_headgang.ufg".into(), placeholder: ph, own: vec!["WEI_HEADGANG_N".into()] },
        ];
        let refd: HashSet<u32> = [hash32("WEI_EYELASH_D")].into_iter().collect();
        assert_eq!(assign(&uses, &refd, &set)[&ph], hash32("H_YAKUZA_D"));
    }

    #[test]
    fn placeholders_known() {
        assert_eq!(placeholder_kind(0xB459_B07C), Some('D')); // DEFAULTDIFFUSE00 [N]
        assert_eq!(placeholder_kind(0x9690_4073), Some('D')); // DEFAULTDIFFUSE09
        assert_eq!(placeholder_kind(0xB113_69EB), None); // DEFAULTWHITE stays (mask slot)
        assert_eq!(texture_set_file(0xBE8A_62D8, 0), 0xA283_4B76);
    }
}
