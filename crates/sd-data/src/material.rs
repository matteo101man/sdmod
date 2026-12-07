//! Illusion::Material (chunk 0xF5F8516F). Layout from TheoryEngine `illusion/material.hh`
//! checked on bytes (GameHD2 8779C72D `LOL_HOSPITALWINDOW...`): num params u32 @0x70, params
//! from 0x80, 0x38 bytes each = StateParam {name uid, type uid, s16 index, pad} + 4 pad +
//! qGenericResourceHandle (handle name uid @+0x28, handle type uid @+0x30).
//! Texture params have type uid hash("iTexture") and handle type 0x8B43FABF (Texture).
//!
//! Full material model ([`Material::look`] -> [`Look`]): params are iShader (shader template),
//! iAlphaState / iRasterState (engine presets), sb* state blocks (`stateblock.rs`) and
//! iTexture slots (texDiffuse, texBump, texSpecular, texEmission, texDamage, texSphericalMap,
//! texNoise, texDiffuseBlend, texAnimateSI, texLightMap, texBump2, texSpecular2,
//! texAmbientDiffuseMask, ...). Semantics decoded from the compiled D3D11 shaders in
//! `data/shaders/shaders.{perm,temp}.bin` (ShaderTemplate 0x0C46AEEF, ShaderBinary
//! 0x985BE50C = DXBC, disassembled with the system d3dcompiler_47 `D3DDisassemble`).

use crate::chunk::Chunk;
use crate::hash::hash32;

pub const CHUNK_MATERIAL: u32 = 0xF5F8_516F;
pub const RTYPE_TEXTURE: u32 = 0x8B43_FABF;

#[derive(Debug, Clone, Copy)]
pub struct Param {
    pub name_uid: u32,
    pub type_uid: u32,
    pub index: i16,
    pub res_name_uid: u32,
    pub res_type_uid: u32,
}

#[derive(Debug, Clone)]
pub struct Material {
    pub name: String,
    pub name_uid: u32,
    pub params: Vec<Param>,
}

fn u32a(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}

impl Material {
    pub fn parse(c: &Chunk) -> Option<Material> {
        if c.uid != CHUNK_MATERIAL {
            return None;
        }
        let p = c.data();
        let n = u32a(p.get(..0x74)?, 0x70) as usize;
        let mut params = Vec::with_capacity(n);
        for i in 0..n {
            let o = 0x80 + i * 0x38;
            let q = p.get(o..o + 0x38)?;
            params.push(Param {
                name_uid: u32a(q, 0),
                type_uid: u32a(q, 4),
                index: i16::from_le_bytes([q[8], q[9]]),
                res_name_uid: u32a(q, 0x28),
                res_type_uid: u32a(q, 0x30),
            });
        }
        Some(Material { name: c.resource_name().unwrap_or("").to_string(), name_uid: c.resource_uid().unwrap_or(0), params })
    }

    /// Texture uid bound to a sampler param such as "texDiffuse" / "texBump" / "texSpecular".
    /// Texture params are identified by param type hash("iTexture") [N]: the handle's resource
    /// type at +0x30 is 0x8B43FABF in some files (world props) but 0 in others (CharactersHD
    /// WEI_HEAD_MAT), so it is not used.
    pub fn texture(&self, param: &str) -> Option<u32> {
        let h = hash32(param);
        self.textures().find(|p| p.name_uid == h).map(|p| p.res_name_uid)
    }

    pub fn textures(&self) -> impl Iterator<Item = &Param> {
        let it = hash32("iTexture");
        self.params.iter().filter(move |p| p.type_uid == it || p.res_type_uid == RTYPE_TEXTURE)
    }

    /// Resource uid bound to any param by name (iShader, iRasterState, sbSpecularLook, ...).
    /// 0xFFFFFFFF = "none / engine default" (every iAlphaState in the install, most
    /// iRasterState) [N].
    pub fn param_res(&self, param: &str) -> Option<u32> {
        let h = hash32(param);
        self.params.iter().find(|p| p.name_uid == h).map(|p| p.res_name_uid)
    }

    /// Shader template uid (= hash32_upper(template name), e.g. hk_scenery 0x84141A2A) [N].
    pub fn shader_uid(&self) -> Option<u32> {
        self.param_res("iShader")
    }

    /// Engine render-state preset bound as iRasterState [N names from exe strings].
    pub fn raster_state(&self) -> RasterState {
        match self.param_res("iRasterState") {
            Some(RASTER_DOUBLE_SIDED) => RasterState::DoubleSided,
            Some(RASTER_DOUBLE_SIDED_ALPHA) => RasterState::DoubleSidedAlpha,
            Some(RASTER_NORMAL) | Some(NONE) | None => RasterState::Normal,
            Some(u) => RasterState::Other(u),
        }
    }

    /// Full shading description (see [`Look`]). `blocks` resolves state-block uids (all live in
    /// Global C7D123DF, see `stateblock.rs`); missing blocks fall back to the engine defaults.
    pub fn look<'b>(&self, blocks: impl Fn(u32) -> Option<&'b StateBlock>) -> Look {
        let tex = |n: &str| self.texture(n).filter(|&u| u != NONE && u != 0);
        let shader_uid = self.shader_uid().unwrap_or(0);
        let shader = ShaderKind::from_uid(shader_uid);
        let sb = |n: &str| self.param_res(n).filter(|&u| u != NONE).and_then(&blocks);
        let specular_look = sb("sbSpecularLook").and_then(SpecularLook::from_block);
        let anim = sb("sbTextureAnim").and_then(TextureAnim::from_block).filter(|a| !a.is_static());
        let depth_bias = sb("sbDepthBiasSortLayer").map(stateblock::depth_bias).unwrap_or([0.0; 4]);
        let raster = self.raster_state();
        // hk_road [N, HK_ROAD_DR_* PSBINs]: no texDiffuse slot at all. Albedo = texDiffuseBlend
        // (UV0, `discard a < 0.5`) - in WD permutations lerped towards a world-projected
        // texDiffuseWorld by blend.a * vertex alpha; normal = texBump2 / gloss = texSpecular2
        // .g on UV0 (WN permutations); texBump / texSpecular are sampled only with the world
        // projection (WD) and are not used here. Without DB and WD the pixel shader discards
        // everything. F0 is the constant 0.09.
        let road = shader == ShaderKind::Road;
        // WD: texDiffuseWorld / texBump / texSpecular at uv = world.xy * DiffuseEmissionFilter.w
        // (VS o2.xy = world-matrix xy of the vertex, PS r1.yz = v2.xy * cb1[2].w) [N];
        // sbSpecularLook Roads-* blocks: 0.25 / 0.5 (4 m / 2 m tiles)
        let diffuse = if road { tex("texDiffuseBlend") } else { tex("texDiffuse") };
        let diffuse_world = if road { tex("texDiffuseWorld") } else { None };
        let alpha = match (road, diffuse, diffuse_world) {
            (true, Some(_), _) => AlphaMode::Mask(0.5),
            (true, None, Some(_)) => AlphaMode::Opaque,
            (true, None, None) => AlphaMode::Hidden,
            _ => shader.alpha_mode(),
        };
        let (normal, specular) = if road { (tex("texBump2"), tex("texSpecular2")) } else { (tex("texBump"), tex("texSpecular")) };
        Look {
            name: self.name.clone(),
            shader,
            shader_uid,
            diffuse,
            diffuse_world,
            specular_world: if road { tex("texSpecular").filter(|&u| u != TEX_DEFAULT_BLACK) } else { None },
            world_uv_scale: specular_look.unwrap_or(SpecularLook::DEFAULT).emission_filter[3],
            wet: 0.0,
            normal,
            specular: specular.filter(|&u| u != TEX_DEFAULT_BLACK),
            emission: tex("texEmission").filter(|&u| u != TEX_DEFAULT_BLACK),
            damage: tex("texDamage"),
            spherical: tex("texSphericalMap"),
            alpha,
            lit_windows: sb("sbLitWindows").map(|b| [b.f(0), b.f(1), b.f(2), b.f(3)]),
            double_sided: matches!(raster, RasterState::DoubleSided | RasterState::DoubleSidedAlpha),
            raster,
            specular_look,
            anim,
            depth_bias,
        }
    }
}

pub const NONE: u32 = 0xFFFF_FFFF;
pub const RASTER_NORMAL: u32 = 0x2068_8F05; // hash32("Illusion.RasterState.Normal")
pub const RASTER_DOUBLE_SIDED: u32 = 0x940F_B8EC; // "Illusion.RasterState.DoubleSided"
pub const RASTER_DOUBLE_SIDED_ALPHA: u32 = 0x418C_AF43; // "Illusion.RasterState.DoubleSidedAlpha"
/// Global B04A4C10 placeholder textures bound where a slot is unused [N names].
pub const TEX_DEFAULT_BLACK: u32 = 0x3218_EEB7;
pub const TEX_DEFAULT_WHITE: u32 = 0xB113_69EB;

use crate::stateblock::{self, SpecularLook, StateBlock, TextureAnim};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RasterState {
    Normal,
    DoubleSided,
    DoubleSidedAlpha,
    Other(u32),
}

/// Shader template family (the 38 ShaderTemplate chunks of data/shaders/shaders.perm.bin) [N].
/// The template picks a binary permutation from the material's bound params (suffixes:
/// DR deferred, NM texBump, TM texDiffuseBlend, EM texSphericalMap, DM texDamage, SM
/// texSpecular, SI texEmission, AS texAnimateSI, PR texLightMap (binds the planar reflection),
/// LW sbLitWindows, WN sbWindSettings) [N: the template lists its feature params, then the
/// permutation names in binary counting order DR, NM, DR_NM, TM, ... = feature bits 0..10].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ShaderKind {
    Scenery,
    SceneryLod,
    ScenerySkinned,
    SceneryFarGround,
    Character,
    CharacterNis,
    CharacterHair,
    CharacterEye,
    Overlay,
    Road,
    Terrain,
    Vehicle,
    VehicleGlass,
    VehicleDecal,
    VehicleWheel,
    Foliage,
    Water,
    Sky,
    Particle,
    Simple,
    Other,
}

const SHADER_NAMES: &[(&str, ShaderKind)] = &[
    ("hk_scenery", ShaderKind::Scenery),
    ("hk_scenery_skinned", ShaderKind::ScenerySkinned),
    ("hk_scenery_lod", ShaderKind::SceneryLod),
    ("hk_sceneryfarground", ShaderKind::SceneryFarGround),
    ("hk_road", ShaderKind::Road),
    ("hk_terrain", ShaderKind::Terrain),
    ("hk_terrain_lod", ShaderKind::Terrain),
    ("hk_vehicle", ShaderKind::Vehicle),
    ("hk_vehicle_glass", ShaderKind::VehicleGlass),
    ("hk_vehicle_decal", ShaderKind::VehicleDecal),
    ("hk_vehicle_wheel", ShaderKind::VehicleWheel),
    ("hk_character", ShaderKind::Character),
    ("character", ShaderKind::Character),
    ("hk_characternis", ShaderKind::CharacterNis),
    ("hk_charactereye", ShaderKind::CharacterEye),
    ("hk_characterhair", ShaderKind::CharacterHair),
    ("hk_overlay", ShaderKind::Overlay),
    ("hk_foliage", ShaderKind::Foliage),
    ("hk_water", ShaderKind::Water),
    ("hk_skydome", ShaderKind::Sky),
    ("hk_skyceiling", ShaderKind::Sky),
    ("simple", ShaderKind::Simple),
    ("simplepunch", ShaderKind::Simple),
    ("simpleopaque", ShaderKind::Simple),
    ("hk_simple", ShaderKind::Simple),
    ("particlegeo", ShaderKind::Particle),
    ("dr_particlegeo", ShaderKind::Particle),
    ("dr_particleuigeo", ShaderKind::Particle),
];

impl ShaderKind {
    pub fn from_uid(uid: u32) -> ShaderKind {
        SHADER_NAMES.iter().find(|(n, _)| crate::hash::hash32_upper(n) == uid).map(|x| x.1).unwrap_or(ShaderKind::Other)
    }

    /// How the template's deferred pixel shader treats diffuse alpha [N from the DR PSBINs
    /// unless noted]: scenery/foliage/hair `discard if diffuse.a < 0.5`; character, eye, road,
    /// terrain, vehicle have no alpha discard (character/eye/hair use diffuse alpha as the
    /// ColourTint mask); hk_overlay writes 0.5 +- (t - 0.5) / 2 for an Overlay (2 x src x dst)
    /// blend [I blend from the AlphaState name list]; glass/water/particles blend [I].
    pub fn alpha_mode(self) -> AlphaMode {
        use ShaderKind::*;
        match self {
            Scenery | SceneryLod | ScenerySkinned | SceneryFarGround | Foliage | CharacterHair | VehicleDecal => AlphaMode::Mask(0.5),
            Character | CharacterNis | CharacterEye | Road | Terrain | Vehicle | VehicleWheel | Sky => AlphaMode::Opaque,
            Overlay => AlphaMode::Overlay,
            VehicleGlass | Water | Particle => AlphaMode::Blend,
            Simple | Other => AlphaMode::Mask(0.5),
        }
    }

    pub fn is_character(self) -> bool {
        matches!(self, ShaderKind::Character | ShaderKind::CharacterNis | ShaderKind::CharacterHair | ShaderKind::CharacterEye)
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum AlphaMode {
    Opaque,
    Mask(f32),
    Blend,
    /// multiply-2x decal (hk_overlay): dst * (0.5 + t) in gamma-2 gbuffer space
    Overlay,
    /// the permutation discards every pixel (hk_road without texDiffuseBlend/World) [N]
    Hidden,
}

/// Everything the game's shaders take from a material, decoded (Bevy-agnostic).
#[derive(Debug, Clone)]
pub struct Look {
    pub name: String,
    pub shader: ShaderKind,
    pub shader_uid: u32,
    pub diffuse: Option<u32>,
    /// texBump: tangent-space normal map, only .xy used (z rebuilt), green = +dP/dv [N]
    pub normal: Option<u32>,
    /// texSpecular: .g = gloss, .a = specular intensity (scenery); .g = gloss (characters) [N]
    pub specular: Option<u32>,
    /// texEmission (SI permutation)
    pub emission: Option<u32>,
    /// texDamage: dirt/grime layers masked by vertex colour (DM permutation), not used by Bevy
    pub damage: Option<u32>,
    /// texSphericalMap: environment reflection (EM permutation), not used by Bevy
    pub spherical: Option<u32>,
    pub alpha: AlphaMode,
    pub double_sided: bool,
    pub raster: RasterState,
    pub specular_look: Option<SpecularLook>,
    pub anim: Option<TextureAnim>,
    pub depth_bias: [f32; 4],
    /// sbLitWindows.Colour (LW permutation) [N]: texEmission RGB are three window groups
    /// switched on by cbEnvironmentSettings.LitWindowTimeOn.rgb (runtime, time of day), each
    /// texel's per-window noise picks which windows light; emission = 1.5 * (max_c(noise_c *
    /// em_c * TimeOn_c) * Colour.rgb)^2 (HK_SCENERY_DR_SI_LW.PSBIN). The RGB of texEmission is
    /// therefore a mask, never a colour.
    pub lit_windows: Option<[f32; 4]>,
    /// hk_road WD: world-projected albedo (texDiffuseWorld), lerped under texDiffuseBlend by
    /// blend.a * vertex alpha [N HK_ROAD_DR_WD_*]
    pub diffuse_world: Option<u32>,
    /// hk_road WD: world-projected texSpecular (gloss in .g)
    pub specular_world: Option<u32>,
    /// world-projection UV scale (sbSpecularLook DiffuseEmissionFilter.w)
    pub world_uv_scale: f32,
    /// road wetness 0..1 (cbEnvironmentSettings.FogStartStopSky.w at runtime; set by the
    /// viewer), see [`Look::gloss`]
    pub wet: f32,
}

impl Look {
    /// Specular intensity (F0, grey) for a texel alpha (None = no map / unknown) [N formulas]:
    /// scenery-like shaders from sbSpecularLook; the character DR shader writes 0.03, hair
    /// 0.02, eye 0.005 as constants.
    pub fn f0(&self, spec_a: Option<f32>) -> f32 {
        match self.shader {
            ShaderKind::Character | ShaderKind::CharacterNis => 0.03,
            ShaderKind::CharacterHair => 0.02,
            ShaderKind::CharacterEye => 0.005,
            // HK_ROAD_DR_*: o0.w = 0.09 constant [N]
            ShaderKind::Road => 0.09,
            _ => self.specular_look.unwrap_or(SpecularLook::DEFAULT).intensity_at(spec_a.filter(|_| self.specular.is_some())),
        }
    }

    /// Gloss (0..1+) for a texel green (None = no map) [N formulas].
    pub fn gloss(&self, spec_g: Option<f32>) -> f32 {
        let g = spec_g.filter(|_| self.specular.is_some());
        match self.shader {
            ShaderKind::Character | ShaderKind::CharacterNis => g.unwrap_or(0.0),
            ShaderKind::CharacterHair => 0.0,
            ShaderKind::CharacterEye => 0.95,
            // HK_ROAD_DR_*_WN [N]: G = gloss_at(min(g, 0.996)) * noise.g (texNoise at
            // world.xy / 35); gbuffer gloss = 2.5 G + wet * (0.7 noise^2 - 0.75 G). texNoise
            // varies per 35 m; its mean is taken as 0.5 (noise^2 0.3) [I]
            ShaderKind::Road => {
                let n = 0.5;
                let gg = self.specular_look.unwrap_or(SpecularLook::DEFAULT).gloss_at(g.map(|v| v.min(0.996))) * n;
                2.5 * gg + self.wet.clamp(0.0, 1.0) * (0.7 * 0.3 - 0.75 * gg)
            }
            _ => self.specular_look.unwrap_or(SpecularLook::DEFAULT).gloss_at(g),
        }
    }

    /// Every texture uid this look samples (for resolution / reference counting).
    pub fn texture_uids(&self) -> [Option<u32>; 6] {
        [self.diffuse, self.normal, self.specular, self.emission, self.diffuse_world, self.specular_world]
    }

    /// Does the gloss vary per texel (needs a baked roughness texture)?
    pub fn gloss_textured(&self) -> bool {
        if self.specular.is_none() {
            return false;
        }
        match self.shader {
            ShaderKind::Character | ShaderKind::CharacterNis => true,
            ShaderKind::CharacterHair | ShaderKind::CharacterEye => false,
            _ => !self.specular_look.unwrap_or(SpecularLook::DEFAULT).gloss_is_constant(),
        }
    }

    /// Emission multiplier on texEmission (squared = linear) [N: HK_SCENERY_DR_SI writes
    /// 1.5 * (em * SIColourTint.rgb * SIColourTint.w)^2 scaled by the environment's
    /// ScaleAndHeight.z and DisplayDebug.y, runtime constants assumed 1].
    pub const EMISSION_SCALE: f32 = 1.5;

    /// sbDepthBiasSortLayer clip-space constant offset (decal layers 0.0005) [N].
    pub fn depth_offset(&self) -> f32 {
        self.depth_bias[0]
    }
}

/// Game specular model -> GGX roughness. The deferred lights use normalised Blinn-Phong with
/// n = exp(10 * gloss) [N, DRPOINTLIGHTSPEC.PSBIN]; Blinn-Phong n ~ GGX alpha^2 = 2 / (n + 2)
/// [I standard equivalence]; Bevy's perceptual roughness = sqrt(alpha).
pub fn gloss_to_perceptual_roughness(gloss: f32) -> f32 {
    let n = (10.0 * gloss.clamp(0.0, 2.0)).exp();
    let alpha = (2.0 / (n + 2.0)).sqrt();
    alpha.sqrt().clamp(0.089, 1.0)
}

/// Grey F0 -> Bevy `reflectance` (F0 = 0.16 * reflectance^2), clamped to Bevy's 0..1.
/// Game "metal" (intensity exactly 1, F0 = albedo, diffuse kept [N]) has no exact Bevy
/// equivalent; it maps to reflectance 1 (F0 0.16) without metallic [I].
pub fn f0_to_reflectance(f0: f32) -> f32 {
    (f0.max(0.0) / 0.16).sqrt().clamp(0.0, 1.0)
}

/// The game's display transform [N, HK_FINALCOMPOSITE.PSBIN]: scene-linear x (after the
/// 1.04x/(x+0.2) accumulation-buffer decode) -> max(x - 0.004, 0) -> Hejl/Burgess-Dawson filmic
/// curve (gamma baked in, output is display-encoded) -> / Value0.y -> screen-blend bloom ->
/// pow(Value0.w). Value0.y/.w are code constants (not in data): 1 assumed [I].
pub fn display_curve(x: f32) -> f32 {
    let x = (x - 0.004).max(0.0);
    (x * (6.2 * x + 0.5)) / (x * (6.2 * x + 1.7) + 0.06)
}

/// Accumulation-buffer (o2 / HDR target) encoding used by every DR shader [N]:
/// enc(x) = 1.04 x / (x + 0.2), dec(t) = 0.2 t / (1.04 - t).
pub fn hdr_decode(t: f32) -> f32 {
    0.2 * t / (1.04 - t).max(1e-4)
}
