//! Ragdoll definitions: `Data\Global\RagdollDefinitions.perm.bin` (Global 37AF7FFC, uid =
//! hash32_upper(path) [N, exe literal]).
//!
//! The file holds, per ragdoll (RagdollDefault, Ragdoll_Jackie, Ragdoll_Calvin,
//! Ragdoll_Wei_JacketBag), a RigResource (0x1418DD74) with the ragdoll skeleton and a collision
//! bundle (0xBD226A08, the CollisionMeshBundle layout of `collision.rs`) with one convex body per
//! ragdoll bone, plus one shared qReflectResource (0x616A903F) "RagdollDefinitions" with the
//! joint constraints. Facts (2026-11-22, Python reads of the extracted file, MODLOG):
//! * skeleton [N]: 21 bones for RagdollDefault, named "Ragdoll_" + the character bone
//!   ("Ragdoll_Bip01 Pelvis", ...); parents/reference pose read by `havok::Skeleton`.
//! * bodies [N layout]: bundle header count @0x58, packfile size @0x5C, body -> list-shape child
//!   index u16 table @0x88; after the packfile, 16-aligned body records of size u32 @+0xDC whose
//!   u32 @+0x18 = hash32_upper(ragdoll bone name) (all 21 found); shape = hkpConvexVerticesShape
//!   in the ragdoll bone's own frame (thigh x 0..0.50, foot y -0.055..0.155 = toes forward).
//!   Record floats [I meanings]: @+0x60..+0x68 centre of mass (thigh 0.25 = half its length),
//!   @+0x6C / +0x7C / +0x8C inertia diagonal (thigh 0.0205 / 0.2176 / 0.2176, a 10 kg rod),
//!   @+0x90 = 10.0 on every body (mass).
//! * joints [N values, I field names]: records found by a (parent, child) pair of
//!   hash32(exact-case ragdoll bone name) words; class word at pair-0x1C: 0x8E9BDA61 = limited
//!   hinge (knees 0..141 deg about (0,0,-1), elbows -125..0 about (0,0,1)), 0x8A97CD1F = ragdoll
//!   (cone) joint. Hinge: axis vec3 @+0x30, min @+0x3C, max @+0x40, friction @+0x44 (deg).
//!   Ragdoll: twist axis (parent frame) @+0x30, plane axis @+0x3C, plane min/max @+0x48/+0x4C,
//!   twist min/max @+0x50/+0x54, cone @+0x58, friction @+0x5C (hip -15..90 / -7..7 / 35 / 20,
//!   spine -10..45 / -18..18 / 15, neck->head -30..60 / -70..70 / 20). Pivot offset vec3 @+0x24
//!   (non-zero only on the bag/chain extras). The joint table is shared by all ragdolls.
//! The default-schema-ragdollbone / -ragdolljoint PropertySets name the same fields (bonemass,
//! half_extents, constraint_type limited_hinge, cone_limit, twist/plane limits, axis,
//! plane_axis_parent, twist_axis_parent) [N names].

use crate::chunk::{self, Chunk};
use crate::havok::{Packfile, Ptr};
use crate::rig::Rig;

pub const RAGDOLL_FILE: &str = "Data\\Global\\RagdollDefinitions.perm.bin";
pub const CHUNK_BUNDLE: u32 = 0xBD22_6A08;
pub const CHUNK_REFLECT: u32 = 0x616A_903F;
const CLASS_HINGE: u32 = 0x8E9B_DA61;
const CLASS_RAGDOLL: u32 = 0x8A97_CD1F;

#[derive(Debug, Clone)]
pub struct RagdollBone {
    /// character bone name ("Bip01 L Thigh"): the ragdoll name without "Ragdoll_"
    pub name: String,
    pub parent: Option<usize>,
    /// body shape in the bone frame: hull bounds (min, max) and the Havok convex radius
    pub lo: [f32; 3],
    pub hi: [f32; 3],
    pub radius: f32,
    pub mass: f32,
    pub com: [f32; 3],
    pub inertia: [f32; 3],
    pub has_body: bool,
    /// reference pose local to the ragdoll parent (translation, rotation xyzw)
    pub ref_t: [f32; 3],
    pub ref_q: [f32; 4],
}

#[derive(Debug, Clone, Copy)]
pub enum JointKind {
    /// limited hinge: axis in the parent frame, angle range (deg)
    Hinge { axis: [f32; 3], min: f32, max: f32 },
    /// ragdoll (cone) joint: twist / plane axes in the parent frame, limits (deg)
    Cone { twist: [f32; 3], plane: [f32; 3], plane_min: f32, plane_max: f32, twist_min: f32, twist_max: f32, cone: f32 },
}

#[derive(Debug, Clone, Copy)]
pub struct RagdollJoint {
    pub parent: usize,
    pub child: usize,
    pub kind: JointKind,
    pub friction: f32,
}

#[derive(Debug, Clone)]
pub struct RagdollDef {
    pub name: String,
    pub bones: Vec<RagdollBone>,
    pub joints: Vec<RagdollJoint>,
}

impl RagdollDef {
    pub fn bone(&self, name: &str) -> Option<usize> {
        self.bones.iter().position(|b| b.name.eq_ignore_ascii_case(name))
    }
}

fn u32a(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}
fn f32a(b: &[u8], o: usize) -> f32 {
    u32a(b, o).map(f32::from_bits).filter(|v| v.is_finite()).unwrap_or(0.0)
}
fn v3(b: &[u8], o: usize) -> [f32; 3] {
    [f32a(b, o), f32a(b, o + 4), f32a(b, o + 8)]
}

/// Hull bounds of the body shape `shape` (hkpConvexVerticesShape; vertices as 4-vertex SoA
/// blocks, layout as `collision::hulls_of`).
fn hull_bounds(pf: &Packfile, shape: Ptr) -> Option<([f32; 3], [f32; 3], f32)> {
    let class = pf.objects.iter().find(|o| o.0 == shape.section && o.1 == shape.offset).map(|o| o.2.as_str())?;
    if class != "hkpConvexVerticesShape" {
        return None;
    }
    let raw = pf.at(shape);
    let radius = f32a(raw, 0x20);
    let nv = u32a(raw, 0x60)? as usize;
    let (Some(va), nb) = pf.array(Ptr { section: shape.section, offset: shape.offset + 0x50 }) else { return None };
    let vb = pf.at(va);
    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
    let mut n = 0;
    for blk in 0..nb {
        for j in 0..4 {
            if n >= nv {
                break;
            }
            for c in 0..3 {
                let v = f32a(vb, blk * 48 + c * 16 + j * 4);
                lo[c] = lo[c].min(v);
                hi[c] = hi[c].max(v);
            }
            n += 1;
        }
    }
    (n > 0).then_some((lo, hi, radius))
}

/// Bodies of one bundle: (bone name hash32_upper, bounds, radius, com, inertia, mass).
#[allow(clippy::type_complexity)]
fn bundle_bodies(c: &Chunk) -> Vec<(u32, [f32; 3], [f32; 3], f32, [f32; 3], [f32; 3], f32)> {
    let p = c.data();
    let mut out = Vec::new();
    let (Some(n), Some(size)) = (u32a(p, 0x58), u32a(p, 0x5C)) else { return out };
    let (n, size) = (n as usize, size as usize);
    let idx: Vec<usize> = (0..n).map(|i| p.get(0x88 + i * 2..0x8A + i * 2).map(|x| u16::from_le_bytes([x[0], x[1]]) as usize).unwrap_or(0)).collect();
    let pf_off = (0x88 + n * 2 + n * 8 + 15) & !15;
    let Some(img) = p.get(pf_off..pf_off + size) else { return out };
    let Ok(pf) = Packfile::parse(img) else { return out };
    let Some(root) = pf.find_objects("hkpListShape").next() else { return out };
    let (Some(children), nchild) = pf.array(Ptr { section: root.section, offset: root.offset + 0x30 }) else { return out };
    let mut b = pf_off + size;
    for i in 0..n {
        b = (b + 15) & !15;
        let Some(bs) = u32a(p, b + 0xDC) else { break };
        let h = u32a(p, b + 0x18).unwrap_or(0);
        if idx[i] < nchild {
            if let Some(shape) = pf.deref(Ptr { section: children.section, offset: children.offset + idx[i] * 0x20 }) {
                if let Some((lo, hi, r)) = hull_bounds(&pf, shape) {
                    let mass = f32a(p, b + 0x90);
                    out.push((h, lo, hi, r, v3(p, b + 0x60), [f32a(p, b + 0x6C), f32a(p, b + 0x7C), f32a(p, b + 0x8C)], if mass > 0.1 && mass < 500.0 { mass } else { 10.0 }));
                }
            }
        }
        if bs == 0 {
            break;
        }
        b += bs as usize;
    }
    out
}

/// Joint records of the RagdollDefinitions reflect chunk for the bones of `names`
/// (exact-case ragdoll names, hashed with hash32).
fn joints_for(p: &[u8], names: &[String], parents: &[i16]) -> Vec<RagdollJoint> {
    let hs: Vec<u32> = names.iter().map(|n| crate::hash::hash32(n)).collect();
    let mut out: Vec<RagdollJoint> = Vec::new();
    let mut k = 0x20;
    while k + 0x60 <= p.len() {
        let (Some(a), Some(b)) = (u32a(p, k), u32a(p, k + 4)) else { break };
        if let (Some(pi), Some(ci)) = (hs.iter().position(|&x| x == a), hs.iter().position(|&x| x == b)) {
            // the pair must be a real parent -> child link of this skeleton
            if parents.get(ci).copied() == Some(pi as i16) && !out.iter().any(|j| j.child == ci) {
                let class = u32a(p, k - 0x1C).unwrap_or(0);
                let kind = match class {
                    CLASS_HINGE => Some(JointKind::Hinge { axis: v3(p, k + 0x30), min: f32a(p, k + 0x3C), max: f32a(p, k + 0x40) }),
                    CLASS_RAGDOLL => Some(JointKind::Cone {
                        twist: v3(p, k + 0x30),
                        plane: v3(p, k + 0x3C),
                        plane_min: f32a(p, k + 0x48),
                        plane_max: f32a(p, k + 0x4C),
                        twist_min: f32a(p, k + 0x50),
                        twist_max: f32a(p, k + 0x54),
                        cone: f32a(p, k + 0x58),
                    }),
                    _ => None,
                };
                if let Some(kind) = kind {
                    let friction = match kind {
                        JointKind::Hinge { .. } => f32a(p, k + 0x44),
                        JointKind::Cone { .. } => f32a(p, k + 0x5C),
                    };
                    out.push(RagdollJoint { parent: pi, child: ci, kind, friction });
                }
            }
        }
        k += 4;
    }
    out
}

/// Parse every ragdoll of the RagdollDefinitions file bytes (one BIG entry, a chunk stream).
pub fn parse(data: &[u8]) -> Result<Vec<RagdollDef>, String> {
    let cs = chunk::walk(data).map_err(|e| format!("ragdoll file: {e:?}"))?;
    let reflect = cs.iter().find(|c| c.uid == CHUNK_REFLECT && c.resource_name() == Some("RagdollDefinitions")).map(|c| c.data()).unwrap_or(&[]);
    let bundles: Vec<_> = cs.iter().filter(|c| c.uid == CHUNK_BUNDLE).map(bundle_bodies).collect();
    let mut out = Vec::new();
    for c in &cs {
        let Ok(Some(rig)) = Rig::parse(c) else { continue };
        let sk = &rig.skeleton;
        let up: Vec<u32> = sk.bones.iter().map(|b| crate::hash::hash32_upper(b)).collect();
        // the bundle whose bodies all name bones of this skeleton (one body per bone)
        let Some(bodies) = bundles.iter().filter(|b| !b.is_empty() && b.iter().all(|x| up.contains(&x.0))).max_by_key(|b| b.len()) else { continue };
        let bones = sk
            .bones
            .iter()
            .enumerate()
            .map(|(i, n)| {
                let body = bodies.iter().find(|x| x.0 == up[i]);
                RagdollBone {
                    name: n.strip_prefix("Ragdoll_").unwrap_or(n).to_string(),
                    parent: sk.parents.get(i).copied().filter(|&p| p >= 0).map(|p| p as usize),
                    lo: body.map_or([0.0; 3], |b| b.1),
                    hi: body.map_or([0.0; 3], |b| b.2),
                    radius: body.map_or(0.0, |b| b.3),
                    com: body.map_or([0.0; 3], |b| b.4),
                    inertia: body.map_or([0.05; 3], |b| b.5),
                    mass: body.map_or(10.0, |b| b.6),
                    has_body: body.is_some(),
                    ref_t: sk.ref_pose.get(i).map_or([0.0; 3], |r| r.0),
                    ref_q: sk.ref_pose.get(i).map_or([0.0, 0.0, 0.0, 1.0], |r| r.1),
                }
            })
            .collect();
        let joints = joints_for(reflect, &sk.bones, &sk.parents);
        out.push(RagdollDef { name: rig.name.clone(), bones, joints });
    }
    if out.is_empty() {
        return Err("no ragdoll rigs in the file".into());
    }
    Ok(out)
}
