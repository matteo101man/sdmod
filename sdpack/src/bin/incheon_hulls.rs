use sd_data::{bigfile::BigFile, chunk, hash::{hash32, hash32_upper}, havok::{Packfile, Ptr}};
use std::{env, fs, path::Path};

const COLLISION: u32 = 0xbd22_6a08;
const BOX_DONOR: u32 = 0x6796_fd69;
// PhysicsProperties.perm.bin: Terrain_Concrete. The donor box is Prop_BloodPack001.
const TERRAIN_CONCRETE: u64 = 0x8f59_69c9_9eb7_c9db;
const BLOOD_PACK: u64 = 0xf106_f995_d230_015f;

fn word(p: &[u8], offset: usize) -> usize {
    u32::from_le_bytes(p[offset..offset + 4].try_into().unwrap()) as usize
}

fn write_word(p: &mut [u8], offset: usize, value: u32) {
    p[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

fn main() -> Result<(), String> {
    let mut args: Vec<_> = env::args().skip(1).collect();
    let append = args.last().is_some_and(|arg| arg == "--append");
    if append { args.pop(); }
    let [game, model, name, x, y, z] = args.as_slice() else {
        return Err("Usage: incheon_hulls <game> <model perm.bin> <name> <half x> <half y> <half z> [--append]".into());
    };
    if name.len() > 26 || !name.bytes().all(|c| c.is_ascii_alphanumeric()) {
        return Err("Expected a short alphanumeric collision name".into());
    }
    let extent = [x, y, z].map(|value| value.parse::<f32>().ok().filter(|n| n.is_finite() && *n > 0.05));
    let [Some(x), Some(y), Some(z)] = extent else { return Err("Invalid box extents".into()); };
    let archive = BigFile::open(Path::new(game).join("Characters.bix")).map_err(|e| e.to_string())?;
    let bytes = archive.read(archive.find(0x5caf_569d).ok_or("No stock collision library")?).map_err(|e| e.to_string())?;
    let chunks = chunk::walk(&bytes).map_err(|e| format!("{e:?}"))?;
    let donor = chunks.iter().find(|c| c.uid == COLLISION && c.resource_uid() == Some(BOX_DONOR)).ok_or("No stock box")?;
    let mut p = donor.data().to_vec();
    if word(&p, 0x58) != 1 { return Err("Expected one donor body".into()); }
    let pack_start = 0xa0;
    let pack_end = pack_start + word(&p, 0x5c);
    let blob = (pack_end + 15) & !15;
    for offset in [blob + 0x20, blob + 0xf8] {
        let handle = p.get_mut(offset..offset + 8).ok_or("No box material handle")?;
        if handle != BLOOD_PACK.to_le_bytes() {
            return Err("Unexpected material in the stock box".into());
        }
        handle.copy_from_slice(&TERRAIN_CONCRETE.to_le_bytes());
    }
    let file = Packfile::parse(&p[pack_start..pack_end])?;
    let root = file.find_objects("hkpListShape").next().ok_or("No collision list")?;
    let (Some(children), 1) = file.array(Ptr { section: root.section, offset: root.offset + 0x30 }) else {
        return Err("Expected a single shape in the collision list".into());
    };
    let shape = file.deref(children).ok_or("No box shape")?;
    if !file.objects.iter().any(|o| o.0 == shape.section && o.1 == shape.offset && o.2 == "hkpBoxShape") {
        return Err("The donor no longer contains a box".into());
    }
    let offset = |ptr: Ptr| pack_start + file.sections[ptr.section].start + ptr.offset;
    let (shape, root) = (offset(shape), offset(root));
    let mut resource = fs::read(model).map_err(|e| e.to_string())?;
    let existing = chunk::walk(&resource).map_err(|e| format!("{e:?}"))?;
    if existing.iter().any(|c| c.uid == COLLISION && (!append || c.resource_uid() == Some(hash32(name)))) {
        return Err(format!("Collision already exists for {name}"));
    }
    write_word(&mut p, 0x18, hash32(name));
    p[0x34..0x58].fill(0);
    p[0x34..0x34 + name.len()].copy_from_slice(name.as_bytes());
    let body = format!("{name}_P");
    write_word(&mut p, blob + 0x18, hash32_upper(&body));
    p[blob + 0x34..blob + 0x58].fill(0);
    p[blob + 0x34..blob + 0x34 + body.len()].copy_from_slice(body.as_bytes());
    let convex_radius = 0.02f32;
    write_word(&mut p, shape + 0x20, convex_radius.to_bits());
    for (axis, half) in [x, y, z].into_iter().enumerate() {
        write_word(&mut p, shape + 0x30 + 4 * axis, (half - convex_radius).to_bits());
        write_word(&mut p, root + 0x50 + 4 * axis, half.to_bits());
        write_word(&mut p, root + 0x60 + 4 * axis, 0);
    }
    p.resize((p.len() + 15) & !15, 0);
    for value in [COLLISION, p.len() as u32, p.len() as u32, 0] {
        resource.extend(value.to_le_bytes());
    }
    resource.extend(p);
    fs::write(model, resource).map_err(|e| e.to_string())?;
    println!("Collision {body}, half extents [{x:.2}, {y:.2}, {z:.2}] m");
    Ok(())
}
