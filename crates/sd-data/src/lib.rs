//! Sleeping Dogs: Definitive Edition data formats. No engine dependency.
//!
//! Evidence tags in module docs: [N] proven from game bytes / exe disassembly,
//! [I] inferred, not yet proven.

pub mod actiontree;
pub mod anim;
pub mod audio; // [audio] Wwise packages, banks, HIRC, Wwise-Vorbis decode (feature/audio)
pub mod bigfile;
pub mod cells;
pub mod blendtree;
pub mod chunk;
pub mod collision;
pub mod copsystem; // [police] cop system heat tunables (default-copsystem-heatmeter_tunables)
pub mod gfx;
pub mod hash;
pub mod havok;
pub mod rig;
pub mod scenery;
pub mod sidewalk;
pub mod spline;
pub mod material;
pub mod stateblock;
pub mod model;
pub mod navmesh;
pub mod propset;
pub mod qcmp;
pub mod ragdoll; // [health] RagdollDefinitions.perm.bin: ragdoll skeletons, bodies, joints
pub mod texset;
pub mod road;
pub mod texture;
pub mod vehicle;
pub mod vertexdecl;
pub mod weapon;
pub mod xmlres;
mod vertexdecl_table;
