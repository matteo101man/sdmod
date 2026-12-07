//! Firearms: weapon tuning table, aim pose trees and bone weight sets.
//!
//! Sources (see MODLOG 2026-11-22 "guns"):
//! * Weapon tuning [N values]: PropertySets `object-physical-weapon-firearm-<kind>-<name>`
//!   (parent `object-physical-weapon-firearm`), flattened by `tools/weapons.py` into
//!   `cache/weapons.tsv` (id + key=value columns: Damage, AmmoClipCapacity, AmmoTotalCapacity,
//!   RateOfFire, IsAutomatic, BulletPerShot, AngularInaccuracyMin/Max, AccuracyPenaltyPerShot,
//!   AccuracyRateMultiplier, RangedDistance, ProjectileReaction, AttachBone ("Bip01 R Prop"),
//!   PropBone ("Grip R Hand"), ProjectileSpawnBoneName ("Muzzle"), Rig, Model, ModelFile,
//!   RigFile, simObjectWeaponType, InventoryItem, Tracer, Min/Desired/MaxDisiredDistance...).
//! * Aim poses [N layout]: ChanBlend.btr pose nodes (same object scheme as `blendtree.rs`):
//!   BlendTreeTrack word @+0x40 of the aim nodes names e.g. `Aim_Stand` = BlendDirectionNode
//!   with children LFT/STR/RIT (BlendDirectionNodes), each with MID/HI/LO AnimationNodes
//!   (GUN_Stand_Aim_STR_MID/HI/LO) at directions 0 / +1.05 / -1.225 rad (pitch).
//! * Weight sets [N layout from ChanWeightSets.wst bytes]: `Weightset` object: name id
//!   (hash32_upper) @+0x10, entry count @+0x18 (low 31 bits), qOffset64 @+0x20 -> array of
//!   qOffset64 -> `WeightsetEntry`: qOffset64 @+0x10 -> bone name (C string), f32 weight @+0x18
//!   (0..255). `UpperBody_Shooting` (the aim tracks' second word, B59EC3F4) = 255 on
//!   Bip01 Spine..Head, both arms, fingers, props and face; 0 on root, pelvis and legs.

use crate::actiontree::ActionTree;
use crate::blendtree::DirectionNode;
use std::collections::HashMap;

/// One firearm archetype (`cache/weapons.tsv` row).
#[derive(Debug, Clone)]
pub struct Weapon {
    /// DefaultRangedWeapon symbol form, e.g. `pistol_9mm`
    pub id: String,
    pub kv: HashMap<String, String>,
}

impl Weapon {
    pub fn s(&self, k: &str) -> &str {
        self.kv.get(k).map(|s| s.as_str()).unwrap_or("")
    }
    pub fn f(&self, k: &str, default: f32) -> f32 {
        self.kv.get(k).and_then(|v| v.parse().ok()).unwrap_or(default)
    }
    pub fn b(&self, k: &str) -> bool {
        self.kv.get(k).is_some_and(|v| v == "true")
    }
    /// (archive, file uid) from an `Archive:HEXUID` column (ModelFile, RigFile)
    pub fn file(&self, k: &str) -> Option<(String, u32)> {
        let (a, u) = self.kv.get(k)?.split_once(':')?;
        Some((a.to_string(), u32::from_str_radix(u, 16).ok()?))
    }
    /// usable as a gun: has a clip and a model
    pub fn is_gun(&self) -> bool {
        self.f("AmmoClipCapacity", 0.0) > 0.0 && self.kv.contains_key("ModelFile") && self.f("Damage", 0.0) > 0.0
    }
}

/// Parse `cache/weapons.tsv` text.
pub fn parse_table(text: &str) -> Vec<Weapon> {
    text.lines()
        .filter(|l| !l.trim().is_empty())
        .map(|l| {
            let mut it = l.split('\t');
            let id = it.next().unwrap_or("").to_string();
            let kv = it.filter_map(|x| x.split_once('=')).map(|(k, v)| (k.to_string(), v.to_string())).collect();
            Weapon { id, kv }
        })
        .collect()
}

/// A ChanBlend.btr pose node resolved down to its clips.
#[derive(Debug, Clone)]
pub enum PoseNode {
    /// AnimationNode: id = hash32_upper(clip name) [N]
    Clip(u32),
    /// BlendDirectionNode: (child name id, direction rad in -pi..pi, child)
    Dir(Vec<(u32, f32, PoseNode)>),
    /// any other pose node class (BlendNode, BlendPhaseNode...): children in order [I]
    Other(Vec<PoseNode>),
}

impl PoseNode {
    /// Direction weights of a Dir node (same rule as `DirectionNode::weights`) [I].
    pub fn weights(&self, dir: f32) -> Vec<f32> {
        match self {
            PoseNode::Dir(v) => DirectionNode { id: 0, children: v.iter().map(|c| (c.0, c.1)).collect() }.weights(dir),
            PoseNode::Other(v) => {
                let mut w = vec![0.0; v.len()];
                if let Some(x) = w.first_mut() {
                    *x = 1.0;
                }
                w
            }
            PoseNode::Clip(_) => vec![],
        }
    }
    /// Child by name id (e.g. hash32_upper("STR")).
    pub fn child(&self, id: u32) -> Option<&PoseNode> {
        match self {
            PoseNode::Dir(v) => v.iter().find(|c| c.0 == id).map(|c| &c.2),
            _ => None,
        }
    }
    /// First clip reachable through child 0 (fallback when a node is not a 1-level blend).
    pub fn first_clip(&self) -> Option<u32> {
        match self {
            PoseNode::Clip(c) => Some(*c),
            PoseNode::Dir(v) => v.first().and_then(|c| c.2.first_clip()),
            PoseNode::Other(v) => v.first().and_then(|c| c.first_clip()),
        }
    }
}

fn pose_rec(t: &ActionTree, o: usize, cn: &dyn Fn(u32) -> String, depth: u32) -> Option<PoseNode> {
    let class = t.class_of(o).map(cn).unwrap_or_default();
    if class == "AnimationNode" {
        return Some(PoseNode::Clip(t.rd.u32(o + 0x44)?));
    }
    if depth > 8 || !class.ends_with("Node") {
        return None;
    }
    let cnt = (t.rd.u32(o + 0x60)? & 0x7FFF_FFFF) as usize;
    let arr = t.rd.rel(o + 0x68)?;
    let mut kids = Vec::new();
    for k in 0..cnt.min(64) {
        let Some(c) = t.rd.rel(arr + 8 * k) else { continue };
        let Some(n) = pose_rec(t, c, cn, depth + 1) else { continue };
        let ang = if k == 0 { 0.0 } else { t.rd.f32(o + 0xB0 + 4 * (k - 1)).unwrap_or(0.0) };
        let ang = if ang > std::f32::consts::PI { ang - std::f32::consts::TAU } else { ang };
        kids.push((t.rd.u32(c + 0x44).unwrap_or(0), ang, n));
    }
    if kids.is_empty() {
        return None;
    }
    Some(if class == "BlendDirectionNode" { PoseNode::Dir(kids) } else { PoseNode::Other(kids.into_iter().map(|k| k.2).collect()) })
}

/// Every pose node of a BlendTreeResource by id (first object with that id wins; names such as
/// "STR" repeat under different parents, so look up top-level nodes like `Aim_Stand` only).
pub fn pose_nodes(t: &ActionTree, class_name: &dyn Fn(u32) -> String) -> HashMap<u32, PoseNode> {
    let mut out = HashMap::new();
    for &o in t.objects.keys() {
        let class = t.class_of(o).map(class_name).unwrap_or_default();
        if class == "AnimationNode" || !class.ends_with("Node") {
            continue;
        }
        let Some(id) = t.rd.u32(o + 0x44) else { continue };
        if out.contains_key(&id) {
            continue;
        }
        if let Some(n) = pose_rec(t, o, class_name, 0) {
            out.insert(id, n);
        }
    }
    out
}

/// Weight sets of a `.wst` BlendTreeResource: name id -> (bone name, weight 0..1).
pub fn weight_sets(t: &ActionTree, class_name: &dyn Fn(u32) -> String) -> HashMap<u32, Vec<(String, f32)>> {
    let mut out = HashMap::new();
    for &o in t.objects.keys() {
        if t.class_of(o).map(class_name).as_deref() != Some("Weightset") {
            continue;
        }
        let (Some(id), Some(cnt), Some(arr)) = (t.rd.u32(o + 0x10), t.rd.u32(o + 0x18), t.rd.rel(o + 0x20)) else { continue };
        let mut v = Vec::new();
        for k in 0..((cnt & 0x7FFF_FFFF) as usize).min(512) {
            let Some(e) = t.rd.rel(arr + 8 * k) else { continue };
            let name = t.rd.rel(e + 0x10).and_then(|s| t.rd.cstr(s)).unwrap_or_default();
            let w = t.rd.f32(e + 0x18).unwrap_or(0.0) / 255.0;
            v.push((name, w));
        }
        out.entry(id).or_insert(v);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn table_row() {
        let t = parse_table("pistol_9mm\tDamage=24\tAmmoClipCapacity=15\tIsAutomatic=false\tModelFile=Characters:600DDC86\n");
        assert_eq!(t.len(), 1);
        assert_eq!(t[0].f("Damage", 0.0), 24.0);
        assert!(!t[0].b("IsAutomatic"));
        assert_eq!(t[0].file("ModelFile"), Some(("Characters".into(), 0x600D_DC86)));
        assert!(t[0].is_gun());
    }
}
