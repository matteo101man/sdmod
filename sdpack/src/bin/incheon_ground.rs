//! Build a winter ground overlay from the stock Aberdeen island collision surface.
use sd_data::{bigfile::BigFile, chunk, collision::{CollisionMesh, TriGrid, instanced_meshes}};
use serde_json::{Value, json};
use std::{env, fs, path::Path};

const ORIGIN: [f32; 2] = [-609.588, -693.812];
const STEP: f32 = 1.25;
const HALF: i32 = 40;
const CELL_FILES: [u32; 3] = [0xf14c1d61, 0xea6afc96, 0xdc273f78];

fn island_ground(game: &Path) -> Result<CollisionMesh, String> {
    let archive = BigFile::open(game.join("Game.bix")).map_err(|e| e.to_string())?;
    let mut ground = CollisionMesh::default();
    for uid in CELL_FILES {
        let entry = archive.find(uid).ok_or_else(|| format!("Missing Aberdeen cell {uid:08X}"))?;
        let bytes = archive.read(entry).map_err(|e| e.to_string())?;
        let chunks = chunk::walk(&bytes).map_err(|e| format!("{e:?}"))?;
        let instances: Vec<_> = chunks.iter().filter(|c| c.uid == 0xa0b2_cc13).collect();
        for bundle in chunks.iter().filter(|c| c.uid == 0xbd22_6a08) {
            let mut mesh = CollisionMesh::parse(bundle)?.ok_or("Island collision bundle")?;
            let (placed, used) = instanced_meshes(bundle, &instances)?;
            mesh.remove_bodies(&used);
            ground.triangles.extend(mesh.triangles);
            ground.triangles.extend(placed);
        }
    }
    ground.triangles.retain(|tri| {
        (0..2).all(|axis| {
            tri.iter().any(|v| v[axis] >= ORIGIN[axis] - 55.0) &&
                tri.iter().any(|v| v[axis] <= ORIGIN[axis] + 55.0)
        })
    });
    if ground.triangles.is_empty() { return Err("No island ground triangles".into()); }
    Ok(ground)
}

fn export(game: &Path, output: &Path) -> Result<(), Box<dyn std::error::Error>> {
    let ground = island_ground(game)?;
    let grid = TriGrid::new(&ground, 2.0);
    let height = |dx: f32, dy: f32| {
        let x = ORIGIN[0] + dx;
        let y = ORIGIN[1] + dy;
        ground.ground_in(&grid.near(x, y, 0.0), x, y, 16.0)
    };
    let spawn_ground = height(0.0, 0.0).ok_or("The stock island has no ground beneath the spawn")?;
    println!("Wolmi-do test anchor {:.3},{:.3}, ground {:.3}", ORIGIN[0], ORIGIN[1], spawn_ground);
    let side = (2 * HALF + 1) as usize;
    let mut points = Vec::with_capacity(side * side);
    for j in -HALF..=HALF {
        for i in -HALF..=HALF {
            let dx = i as f32 * STEP;
            let dy = j as f32 * STEP;
            points.push([dx, height(dx, dy).unwrap_or(-10.0) + 0.065, -dy]);
        }
    }
    let mut indices: Vec<u16> = Vec::new();
    for y in 0..side - 1 {
        for x in 0..side - 1 {
            let a = y * side + x;
            let corners = [a, a + 1, a + side + 1, a + side];
            let heights = corners.map(|i| points[i][1]);
            let low = heights.iter().copied().fold(f32::INFINITY, f32::min);
            let high = heights.iter().copied().fold(f32::NEG_INFINITY, f32::max);
            if low < 1.05 || high - low > 0.80 { continue; }
            // The harbor track stays open between the snowbanks.
            let [dx, _, minus_dy] = points[a];
            if (dx * 0.59 - minus_dy * 0.81).abs() < 2.6 { continue; }
            // Reject triangles that bridge steps, curbs, roof edges or gaps in the collision.
            for (a, b, c) in [(corners[0], corners[1], corners[2]), (corners[0], corners[2], corners[3])] {
                let [pa, pb, pc] = [points[a], points[b], points[c]];
                let agrees = |p: [f32; 3], q: [f32; 3]| {
                    height((p[0] + q[0]) * 0.5, -(p[2] + q[2]) * 0.5)
                        .is_some_and(|h| (h + 0.065 - (p[1] + q[1]) * 0.5).abs() < 0.09)
                };
                let center = height((pa[0] + pb[0] + pc[0]) / 3.0, -(pa[2] + pb[2] + pc[2]) / 3.0);
                if agrees(pa, pb) && agrees(pb, pc) && agrees(pc, pa) &&
                    center.is_some_and(|h| (h + 0.065 - (pa[1] + pb[1] + pc[1]) / 3.0).abs() < 0.09) {
                    indices.extend([a as u16, b as u16, c as u16]);
                }
            }
        }
    }
    if indices.is_empty() { return Err("No snow overlay geometry near the island spawn".into()); }

    // Four grid cells per five-metre texture repeat. Duplicate seam vertices so UVs
    // stay in the atlas tile while the snow follows the native collision surface.
    let mut tiled_points = Vec::with_capacity(indices.len());
    let mut uvs = Vec::with_capacity(indices.len());
    for tri in indices.chunks_exact(3) {
        let first = tri[0] as usize;
        let base_x = (first % side) / 4 * 4;
        let base_y = (first / side) / 4 * 4;
        for &index in tri {
            let index = index as usize;
            tiled_points.push(points[index]);
            uvs.push([((index % side) - base_x) as f32 / 4.0,
                      1.0 - ((index / side) - base_y) as f32 / 4.0]);
        }
    }
    let points = tiled_points;
    let indices: Vec<u16> = (0..u16::try_from(points.len())?).collect();

    let mut data = Vec::<u8>::new();
    let mut views = Vec::<Value>::new();
    let mut append = |bytes: &[u8]| {
        views.push(json!({"buffer":0,"byteOffset":data.len(),"byteLength":bytes.len()}));
        data.extend_from_slice(bytes);
        data.resize(data.len().next_multiple_of(4), 0);
    };
    append(&points.iter().flatten().flat_map(|x| x.to_le_bytes()).collect::<Vec<_>>());
    append(&points.iter().flat_map(|_| [0.0f32, 1.0, 0.0]).flat_map(f32::to_le_bytes).collect::<Vec<_>>());
    append(&uvs.iter().flatten().flat_map(|x| x.to_le_bytes()).collect::<Vec<_>>());
    append(&indices.iter().flat_map(|x| x.to_le_bytes()).collect::<Vec<_>>());
    let mut doc = serde_json::to_vec(&json!({
        "asset":{"version":"2.0"}, "scene":0, "scenes":[{"nodes":[0,1]}],
        "nodes":[{"name":"WolmiIslandSnow","mesh":0},{"name":"Alignment","translation":[0,0.0707,0.4831]}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"material":0}]}],
        "materials":[{"name":"WinterShore","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
        "textures":[{"source":0}],"images":[{"uri":"wolmi_snow.png","name":"WolmiSnow"}],
        "buffers":[{"byteLength":data.len()}],"bufferViews":views,
        "accessors":[
            {"bufferView":0,"componentType":5126,"count":points.len(),"type":"VEC3"},
            {"bufferView":1,"componentType":5126,"count":points.len(),"type":"VEC3"},
            {"bufferView":2,"componentType":5126,"count":points.len(),"type":"VEC2"},
            {"bufferView":3,"componentType":5123,"count":indices.len(),"type":"SCALAR"}
        ]
    }))?;
    doc.resize(doc.len().next_multiple_of(4), b' ');
    let mut glb = b"glTF".to_vec();
    glb.extend(2u32.to_le_bytes());
    glb.extend(((28 + doc.len() + data.len()) as u32).to_le_bytes());
    glb.extend((doc.len() as u32).to_le_bytes());
    glb.extend(b"JSON");
    glb.extend(doc);
    glb.extend((data.len() as u32).to_le_bytes());
    glb.extend(b"BIN\0");
    glb.extend(data);
    let dir = output.parent().ok_or("Missing output directory")?;
    fs::create_dir_all(dir)?;
    fs::write(output, glb)?;
    println!("Winter ground overlay: {} triangles from Aberdeen's collision mesh", indices.len() / 3);
    Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = env::args_os().skip(1).collect();
    if args.len() != 2 { return Err("Usage: incheon_ground <game directory> <output.glb>".into()); }
    export(Path::new(&args[0]), Path::new(&args[1]))
}
