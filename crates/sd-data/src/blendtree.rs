//! BlendTreeResource (chunk 036C2E8E: ChanBlend.btr, *.rig2, *.wst). Same object/fixup scheme
//! as ActionTreeResource (parsed by `ActionTree::parse`). Derived from data (ChanBlend.btr,
//! `SDDUMP_FIELDS` + a walker) [N layouts, I semantics]:
//! * pose nodes (PoseNodeRoot, BlendDirectionNode, BlendNode, BlendPhaseNode, AnimationNode):
//!   parent qOffset @0x38, id = hash32_upper(name) @0x44, child count @0x60 (low 31 bits),
//!   child pointer array @0x68.
//! * AnimationNode id IS the clip name hash (e.g. LOC_Jog_CYC).
//! * BlendDirectionNode: per-child direction (rad) - child 0 at 0, children 1.. as f32 from
//!   @0xB0 (Jog: LeanLeft +0.35, LeanRight -0.35 = 5.9333; Run: +0.175, +0.35, -0.35, -0.175).
//! * Chan.act BlendTreeTrack word @+0x40 names the node (Run/Loco DEFAULT -> "Jog",
//!   Sprinting LocoAnims/Sprint -> "Run").

use crate::actiontree::ActionTree;
use std::collections::HashMap;

#[derive(Debug, Clone)]
pub struct DirectionNode {
    pub id: u32,
    /// (clip name hash, direction rad in -pi..pi)
    pub children: Vec<(u32, f32)>,
}

impl DirectionNode {
    /// Child weights for a direction input (rad, same sign convention as the node angles):
    /// linear between the two neighbouring child directions, clamped to the authored range [I].
    pub fn weights(&self, dir: f32) -> Vec<f32> {
        let mut w = vec![0.0; self.children.len()];
        if self.children.is_empty() {
            return w;
        }
        let mut order: Vec<usize> = (0..self.children.len()).collect();
        order.sort_by(|&a, &b| self.children[a].1.total_cmp(&self.children[b].1));
        let lo = self.children[order[0]].1;
        let hi = self.children[*order.last().unwrap()].1;
        let d = dir.clamp(lo, hi);
        for k in 0..order.len().saturating_sub(1) {
            let (a, b) = (order[k], order[k + 1]);
            let (x0, x1) = (self.children[a].1, self.children[b].1);
            if d >= x0 && d <= x1 {
                let t = if x1 > x0 { (d - x0) / (x1 - x0) } else { 0.0 };
                w[a] = 1.0 - t;
                w[b] = t;
                return w;
            }
        }
        w[order[0]] = 1.0;
        w
    }
}

/// All BlendDirectionNodes whose children are AnimationNodes, by node id.
pub fn direction_nodes(t: &ActionTree, class_name: &dyn Fn(u32) -> String) -> HashMap<u32, DirectionNode> {
    let mut out = HashMap::new();
    for (&o, &cu) in &t.objects {
        if class_name(cu) != "BlendDirectionNode" {
            continue;
        }
        let (Some(id), Some(cnt), Some(arr)) = (t.rd.u32(o + 0x44), t.rd.u32(o + 0x60), t.rd.rel(o + 0x68)) else { continue };
        let n = (cnt & 0x7FFF_FFFF) as usize;
        let mut children = Vec::with_capacity(n);
        let mut ok = true;
        for k in 0..n.min(64) {
            let Some(c) = t.rd.rel(arr + 8 * k) else {
                ok = false;
                break;
            };
            if t.objects.get(&c).map(|&u| class_name(u)).as_deref() != Some("AnimationNode") {
                ok = false;
                break;
            }
            let ang = if k == 0 { 0.0 } else { t.rd.f32(o + 0xB0 + 4 * (k - 1)).unwrap_or(0.0) };
            // stored in 0..2pi; map to -pi..pi
            let ang = if ang > std::f32::consts::PI { ang - std::f32::consts::TAU } else { ang };
            children.push((t.rd.u32(c + 0x44).unwrap_or(0), ang));
        }
        if ok && !children.is_empty() {
            out.insert(id, DirectionNode { id, children });
        }
    }
    out
}
