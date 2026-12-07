//! Illusion::StateBlock (chunk 0xAF015A94): named constant blocks that materials bind through
//! `sb*` params (sbSpecularLook, sbTextureAnim, sbDepthBiasSortLayer, sbHairLook,
//! sbCharacterLook, ...) and that the engine reads for post effects / time of day
//! (`*_VisualTreatment`, `*_EnvironmentCurves`, `*_ExposureMeteringSystem`).
//!
//! Layout [N, TheoryEngine `illusion/stateblock.hh` checked on bytes of Global C7D123DF, the
//! single file that holds all 629 blocks]: resource header (name uid @0x18, name @0x34),
//! qNode, then @0x68 parent uid, @0x6C data byte size, @0x70 value count, @0x74 schema uid;
//! data @0x80; after the data (16-aligned) one {u16 offset, u16 size} header per value.
//!
//! Field meanings come from the shaders' reflection (constant-buffer member names) and from
//! how the disassembled pixel shaders use each member (see MODLOG 2026-11-22 "materials").

use crate::chunk::Chunk;

pub const CHUNK_STATEBLOCK: u32 = 0xAF01_5A94;

#[derive(Debug, Clone)]
pub struct StateBlock {
    pub name: String,
    pub uid: u32,
    pub parent_uid: u32,
    pub schema_uid: u32,
    pub data: Vec<u8>,
    /// (byte offset into `data`, byte size) per value
    pub values: Vec<(u16, u16)>,
}

fn u32a(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?))
}

impl StateBlock {
    pub fn parse(c: &Chunk) -> Option<StateBlock> {
        if c.uid != CHUNK_STATEBLOCK {
            return None;
        }
        let p = c.data();
        let ds = u32a(p, 0x6C)? as usize;
        let nv = u32a(p, 0x70)? as usize;
        let data = p.get(0x80..0x80 + ds)?.to_vec();
        let ho = 0x80 + ds.next_multiple_of(16);
        let mut values = Vec::with_capacity(nv);
        for i in 0..nv {
            let h = p.get(ho + i * 4..ho + i * 4 + 4)?;
            values.push((u16::from_le_bytes([h[0], h[1]]), u16::from_le_bytes([h[2], h[3]])));
        }
        Some(StateBlock {
            name: c.resource_name().unwrap_or("").to_string(),
            uid: c.resource_uid().unwrap_or(0),
            parent_uid: u32a(p, 0x68)?,
            schema_uid: u32a(p, 0x74)?,
            data,
            values,
        })
    }

    /// The data block read as consecutive f32 (most look blocks are plain float4/float).
    pub fn f32s(&self) -> Vec<f32> {
        self.data.chunks_exact(4).map(|b| f32::from_le_bytes(b.try_into().unwrap())).collect()
    }

    /// f32 at element `i` of the data block (0 if out of range).
    pub fn f(&self, i: usize) -> f32 {
        self.data.get(i * 4..i * 4 + 4).map(|b| f32::from_le_bytes(b.try_into().unwrap())).unwrap_or(0.0)
    }

    /// Raw bytes of value `i`.
    pub fn value(&self, i: usize) -> Option<&[u8]> {
        let (o, s) = *self.values.get(i)?;
        self.data.get(o as usize..o as usize + s as usize)
    }

    /// Value `i` read as a time curve (see [`Curve`]).
    pub fn curve(&self, i: usize) -> Option<Curve> {
        Curve::parse(self.value(i)?)
    }

    /// Every value read as a curve (EnvironmentCurves / VisualTreatment blocks).
    pub fn curves(&self) -> Vec<Option<Curve>> {
        (0..self.values.len()).map(|i| self.curve(i)).collect()
    }
}

/// `sbSpecularLook` (cbuffer sbSpecularLook {Values, Values2, DiffuseEmissionFilter, Values3},
/// 14 floats in data). Semantics from HK_SCENERY_DR*.PSBIN [N formulas, names I]:
/// * specular intensity (gbuffer0.w) = lerp(texSpecular.a, Values.x, Values.y) (no spec map:
///   Values.x * Values.y); exactly 1.0 means "metal": the lights use the albedo as F0.
/// * gloss (gbuffer1.w) = lerp(texSpecular.g, Values.z, Values.w) (no map: Values.z * Values.w);
///   lights use Blinn-Phong with exponent `exp(10 * gloss)`, normalised (n - 1) / 8
///   (DRPOINTLIGHTSPEC.PSBIN).
/// * Values2.x scales intensity/gloss for the environment (spherical map) reflection.
/// * Values2.y = texBump UV tiling (bump sampled at uv * Values2.y).
/// * Values2.z / Values2.w + DiffuseEmissionFilter: diffuse-driven emission in the SI variant.
/// * Values3.x = texDamage UV tiling (DM variant).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct SpecularLook {
    pub intensity: f32,
    pub intensity_blend: f32,
    pub gloss: f32,
    pub gloss_blend: f32,
    pub env_scale: f32,
    pub bump_tiling: f32,
    pub emission_scale: f32,
    pub emission_bias: f32,
    pub emission_filter: [f32; 4],
    pub damage_tiling: f32,
}

impl SpecularLook {
    /// `StateBlock.Default_SpecularLook` values [N].
    pub const DEFAULT: SpecularLook = SpecularLook {
        intensity: 0.05,
        intensity_blend: 1.0,
        gloss: 0.1,
        gloss_blend: 1.0,
        env_scale: 1.0,
        bump_tiling: 1.0,
        emission_scale: 0.0,
        emission_bias: 0.0,
        emission_filter: [0.0, 0.0, 0.0, 0.25],
        damage_tiling: 1.0,
    };

    pub fn from_block(b: &StateBlock) -> Option<SpecularLook> {
        if b.data.len() < 13 * 4 {
            return None;
        }
        Some(SpecularLook {
            intensity: b.f(0),
            intensity_blend: b.f(1),
            gloss: b.f(2),
            gloss_blend: b.f(3),
            env_scale: b.f(4),
            bump_tiling: b.f(5),
            emission_scale: b.f(6),
            emission_bias: b.f(7),
            emission_filter: [b.f(8), b.f(9), b.f(10), b.f(11)],
            damage_tiling: b.f(12),
        })
    }

    /// Specular intensity for a texel alpha `spec_a` (None = no texSpecular bound).
    pub fn intensity_at(&self, spec_a: Option<f32>) -> f32 {
        match spec_a {
            Some(a) => a + self.intensity_blend * (self.intensity - a),
            None => self.intensity * self.intensity_blend,
        }
    }

    /// Gloss for a texel green `spec_g` (None = no texSpecular bound).
    pub fn gloss_at(&self, spec_g: Option<f32>) -> f32 {
        match spec_g {
            Some(g) => g + self.gloss_blend * (self.gloss - g),
            None => self.gloss * self.gloss_blend,
        }
    }

    /// True when the gloss does not depend on the texture (blend == 1 or no texture).
    pub fn gloss_is_constant(&self) -> bool {
        self.gloss_blend >= 0.999
    }
}

/// `sbTextureAnim` {UVSpeedAndUVNumPages, Flipbook} [N from HK_SCENERY*.VSBIN]:
/// offset = t * speed (scroll) or floor(t * speed * pages) / pages (flipbook), added to UV0.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TextureAnim {
    pub speed: [f32; 2],
    pub pages: [f32; 2],
    pub flipbook: bool,
}

impl TextureAnim {
    pub fn from_block(b: &StateBlock) -> Option<TextureAnim> {
        if b.data.len() < 5 * 4 {
            return None;
        }
        Some(TextureAnim { speed: [b.f(0), b.f(1)], pages: [b.f(2).max(1.0), b.f(3).max(1.0)], flipbook: b.f(4) > 0.5 })
    }
    pub fn is_static(&self) -> bool {
        self.speed == [0.0, 0.0]
    }
    /// UV offset at simulation time `t` seconds.
    pub fn offset(&self, t: f32) -> [f32; 2] {
        let mut o = [0.0; 2];
        for k in 0..2 {
            let s = t * self.speed[k];
            o[k] = if self.flipbook { (s * self.pages[k]).floor() / self.pages[k] } else { s };
        }
        o
    }
}

/// `sbDepthBiasSortLayer` Values: clip-space depth offset = Values.x + Values.y * w
/// (HK_SCENERY*.VSBIN: `o0.z = z - (cb.y * w + cb.x)`) [N]; .z/.w are sort layer data [I].
pub fn depth_bias(b: &StateBlock) -> [f32; 4] {
    [b.f(0), b.f(1), b.f(2), b.f(3)]
}

/// Piecewise-linear curve over normalised time of day (0..1 = 00:00..24:00 [I: sunrise/sunset
/// edges sit at 0.25/0.75 in NP/HK curves]). Stored [N] as u32 key count + count x (t, v) f32.
#[derive(Debug, Clone, PartialEq)]
pub struct Curve {
    pub keys: Vec<(f32, f32)>,
}

impl Curve {
    pub fn parse(b: &[u8]) -> Option<Curve> {
        let n = u32::from_le_bytes(b.get(0..4)?.try_into().ok()?) as usize;
        if n == 0 || 4 + n * 8 > b.len() {
            return None;
        }
        let f = |o: usize| f32::from_le_bytes(b[o..o + 4].try_into().unwrap());
        Some(Curve { keys: (0..n).map(|k| (f(4 + k * 8), f(8 + k * 8))).collect() })
    }
    pub fn eval(&self, t: f32) -> f32 {
        let k = &self.keys;
        if t <= k[0].0 {
            return k[0].1;
        }
        for w in k.windows(2) {
            let ((t0, v0), (t1, v1)) = (w[0], w[1]);
            if t <= t1 {
                let d = t1 - t0;
                return if d <= 1e-6 { v1 } else { v0 + (v1 - v0) * (t - t0) / d };
            }
        }
        k[k.len() - 1].1
    }
}

/// `StateBlock.<district>_EnvironmentCurves` (NP_/HK_/DB_, 93 curves) [N layout]. The curve
/// NAMES are not in the data or exe strings; the roles below are inferred from shapes and
/// value ranges of NP_EnvironmentCurves [I, unverified]: 0-2 sun colour RGB (zero at night),
/// 3 sun intensity (peaks 16 at noon), 6-8 ambient/sky colour RGB, 9 ambient intensity.
pub struct EnvironmentCurves {
    pub name: String,
    pub curves: Vec<Option<Curve>>,
}

impl EnvironmentCurves {
    pub fn from_block(b: &StateBlock) -> Option<EnvironmentCurves> {
        // resource names are cut to 35 chars with '~' ("StateBlock.NP_Enviro~ironmentCurves")
        b.name.ends_with("ironmentCurves").then(|| EnvironmentCurves { name: b.name.clone(), curves: b.curves() })
    }
    pub fn eval(&self, i: usize, t: f32) -> Option<f32> {
        self.curves.get(i)?.as_ref().map(|c| c.eval(t))
    }
    /// [I] sun colour * intensity at time `t` (curves 0-2, 3).
    pub fn sun(&self, t: f32) -> Option<([f32; 3], f32)> {
        Some(([self.eval(0, t)?, self.eval(1, t)?, self.eval(2, t)?], self.eval(3, t)?))
    }
    /// [I] ambient colour * intensity at time `t` (curves 6-8, 9).
    pub fn ambient(&self, t: f32) -> Option<([f32; 3], f32)> {
        Some(([self.eval(6, t)?, self.eval(7, t)?, self.eval(8, t)?], self.eval(9, t)?))
    }
}

/// All state blocks of a chunk stream, by uid.
pub fn collect(chunks: &[Chunk]) -> std::collections::HashMap<u32, StateBlock> {
    chunks.iter().filter_map(StateBlock::parse).map(|b| (b.uid, b)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn curve_eval_and_parse() {
        // NP_EnvironmentCurves #21 style: 2 keys (0,1) (1,1); plus a ramp
        let mut b = vec![];
        b.extend_from_slice(&3u32.to_le_bytes());
        for (t, v) in [(0.0f32, 0.0f32), (0.5, 2.0), (1.0, 0.0)] {
            b.extend_from_slice(&t.to_le_bytes());
            b.extend_from_slice(&v.to_le_bytes());
        }
        let c = Curve::parse(&b).unwrap();
        assert_eq!(c.eval(0.25), 1.0);
        assert_eq!(c.eval(0.5), 2.0);
        assert_eq!(c.eval(2.0), 0.0);
    }

    #[test]
    fn texture_anim_flipbook() {
        let a = TextureAnim { speed: [2.0, 0.0], pages: [4.0, 1.0], flipbook: true };
        assert_eq!(a.offset(0.3), [0.5, 0.0]); // floor(0.6 * 4) / 4
        let s = TextureAnim { flipbook: false, ..a };
        assert!((s.offset(0.3)[0] - 0.6).abs() < 1e-6);
    }

    #[test]
    fn shader_template_uids_from_data() {
        // ShaderTemplate chunk uids in data/shaders/shaders.perm.bin [N]
        use crate::material::ShaderKind;
        assert_eq!(crate::hash::hash32_upper("hk_scenery"), 0x8414_1A2A);
        assert_eq!(ShaderKind::from_uid(0x3C1D_8CA0), ShaderKind::Character);
        assert_eq!(crate::hash::hash32("sbCharacterLook"), 0xACBC_7A85);
        assert_eq!(crate::hash::hash32("Illusion.RasterState.DoubleSided"), crate::material::RASTER_DOUBLE_SIDED);
    }
}
