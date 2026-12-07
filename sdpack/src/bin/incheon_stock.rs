//! Extract local stock meshes and full-size diffuse maps for the Incheon scenery build.
use sd_data::{
    bigfile::BigFile, chunk, material::Material,
    model::{self, Buffer, Model}, texture::{self, Texture},
};
use serde_json::json;
use std::{collections::{HashMap, HashSet}, env, fs, path::Path};

fn read(archive: &BigFile, uid: u32) -> Result<Vec<u8>, String> {
    let entry = archive.find(uid).ok_or_else(|| format!("missing archive entry {uid:08X}"))?;
    archive.read(entry).map_err(|err| err.to_string())
}

fn hex(field: &str) -> Option<u32> { u32::from_str_radix(field, 16).ok() }

fn main() -> Result<(), String> {
    let args: Vec<_> = env::args().skip(1).collect();
    let [game, names, textures, output, ..] = args.as_slice() else {
        return Err("Usage: incheon_stock <game> <names.tsv> <texindex.tsv> <out> [archive:entry:model ...]".into());
    };
    let out = Path::new(output);
    fs::create_dir_all(out).map_err(|err| err.to_string())?;
    let names = fs::read_to_string(names).map_err(|err| err.to_string())?;
    let index = fs::read_to_string(textures).map_err(|err| err.to_string())?;
    let mut locations: HashMap<u32, Vec<(usize, &str, u32)>> = HashMap::new();
    for line in index.lines() {
        let row: Vec<_> = line.split('\t').collect();
        let [uid, archive, entry, width, height, ..] = row.as_slice() else { continue };
        let (Some(uid), Some(entry), Ok(w), Ok(h)) =
            (hex(uid), hex(entry), width.parse::<usize>(), height.parse::<usize>()) else { continue };
        locations.entry(uid).or_default().push((w * h, archive, entry));
    }
    for files in locations.values_mut() {
        files.sort_by_key(|(area, archive, entry)| (std::cmp::Reverse(*area), *archive, *entry));
    }
    let mut archives = HashMap::new();
    for name in ["Game", "GameHD", "GameHD2", "Global", "Characters", "CharactersHD"] {
        let path = Path::new(game).join(format!("{name}.bix"));
        archives.insert(name, BigFile::open(&path).map_err(|err| err.to_string())?);
    }
    let mut wanted = HashSet::new();
    for spec in &args[4..] {
        let fields: Vec<_> = spec.split(':').collect();
        let [archive, entry, name] = fields.as_slice() else { return Err(format!("invalid asset {spec}")); };
        let entry = hex(entry).ok_or_else(|| format!("invalid entry {entry}"))?;
        let data = read(archives.get(archive).ok_or_else(|| format!("unknown archive {archive}"))?, entry)?;
        let chunks = chunk::walk(&data).map_err(|err| format!("{err:?}"))?;
        let model = chunks.iter().filter_map(Model::parse).find(|m| m.name.eq_ignore_ascii_case(name))
            .ok_or_else(|| format!("model {name} is missing from {archive}:{entry:08X}"))?;
        let buffers: HashMap<_, _> = chunks.iter().filter_map(Buffer::parse).map(|b| (b.name_uid, b)).collect();
        let materials: HashMap<_, _> = chunks.iter().filter_map(Material::parse).map(|m| (m.name_uid, m)).collect();
        let mut parts = Vec::new();
        for mesh in &model.meshes {
            let fallback;
            let mat = if let Some(m) = materials.get(&mesh.material_uid) {
                m
            } else {
                let key = format!("F5F8516F\t{:08X}\t", mesh.material_uid);
                let row: Vec<_> = names.lines().find_map(|l| l.strip_prefix(&key))
                    .ok_or_else(|| format!("missing material {:08X} for {name}", mesh.material_uid))?.split('\t').collect();
                let (arc, uid) = (archives.get(row[0]).ok_or("material archive unavailable")?, hex(row[1]).ok_or("invalid material entry")?);
                let bytes = read(arc, uid)?;
                fallback = chunk::walk(&bytes).map_err(|err| format!("{err:?}"))?.iter()
                    .filter_map(Material::parse).find(|m| m.name_uid == mesh.material_uid)
                    .ok_or("indexed material not found")?;
                &fallback
            };
            let look = mat.look(|_| None);
            let diffuse = look.diffuse_world.or(look.diffuse);
            let normal = if look.diffuse_world.is_some() { mat.texture("texBump") } else { look.normal };
            println!("{name}: {} diffuse {:?} normal {:?} shader {:?}", mat.name,
                diffuse.map(|id| format!("{id:08X}")), look.normal.map(|id| format!("{id:08X}")), look.shader);
            let data = model::extract(mesh, |uid| buffers.get(&uid))?;
            wanted.extend(diffuse);
            wanted.extend(normal);
            parts.push(json!({
                "material": mat.name, "texture": diffuse.map(|uid| format!("{uid:08X}")),
                "normal_texture": normal.map(|uid| format!("{uid:08X}")),
                "positions": data.positions, "normals": data.normals, "uv": data.uv0, "indices": data.indices,
                "world_uv": look.diffuse_world.is_some(), "overlay": matches!(look.shader, sd_data::material::ShaderKind::Overlay)
            }));
        }
        println!("{name} bounds {:?} .. {:?}", model.aabb_min, model.aabb_max);
        fs::write(out.join(format!("{name}.json")), json!(parts).to_string()).map_err(|err| err.to_string())?;
    }
    for name in ["SRF_GRAVEL001_D", "SRF_GRAVEL001_N", "TRN_ROCKCLIFF010_D", "TRN_ROCKCLIFF010_N", "RDS_ASPHALTROUGHTILE001_D"] {
        wanted.insert(sd_data::hash::hash32(name));
    }
    for uid in wanted {
        let mut decoded = None;
        for &(_, arc, entry) in locations.get(&uid).map(Vec::as_slice).unwrap_or_default() {
            let Some(archive) = archives.get(arc) else { continue };
            let (Ok(perm), Ok(temp)) = (read(archive, entry), read(archive, texture::temp_uid_for_perm(entry))) else { continue };
            let Ok(chunks) = chunk::walk(&perm) else { continue };
            let Some(tex) = chunks.iter().filter_map(Texture::parse).find(|t| t.name_uid == uid) else { continue };
            if let Ok(image) = tex.decode_mip0(&temp) {
                println!("{} {:08X} {}x{}", tex.name, uid, image.width, image.height);
                decoded = Some(image);
                break;
            }
        }
        if let Some(image) = decoded {
            texture::write_png(&out.join(format!("{uid:08X}.png")), &image).map_err(|err| err.to_string())?;
        } else {
            eprintln!("stock texture {uid:08X} could not be decoded");
        }
    }
    Ok(())
}
