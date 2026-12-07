//! Bake glTF alpha masks into vehicle geometry for the native opaque vehicle shader.

use crate::bc::Rgba;
use std::collections::HashMap;

type Triangle = [u32; 3];

struct MaskMesh<'a> {
    positions: &'a mut Vec<[f32; 3]>,
    normals: &'a mut Vec<[f32; 3]>,
    uv: &'a mut Vec<[f32; 2]>,
    alpha: &'a Rgba,
    cutoff: f32,
    midpoints: HashMap<(u32, u32), u32>,
    output: Vec<u32>,
    discarded: usize,
}

impl MaskMesh<'_> {
    fn sample(&self, uv: [f32; 2]) -> f32 {
        let pixel = |v: f32, size: usize| v.rem_euclid(1.0) * size as f32 - 0.5;
        let (x, y) = (pixel(uv[0], self.alpha.w), pixel(uv[1], self.alpha.h));
        let (x0, y0) = (x.floor() as isize, y.floor() as isize);
        let alpha = |x: isize, y: isize| {
            self.alpha.get(x.rem_euclid(self.alpha.w as isize) as usize,
                y.rem_euclid(self.alpha.h as isize) as usize)[3] as f32 / 255.0
        };
        let lerp = |a: f32, b: f32, t: f32| a + (b - a) * t;
        let (sx, sy) = (x - x0 as f32, y - y0 as f32);
        lerp(lerp(alpha(x0, y0), alpha(x0 + 1, y0), sx),
            lerp(alpha(x0, y0 + 1), alpha(x0 + 1, y0 + 1), sx), sy)
    }

    fn blend<const N: usize>(a: [f32; N], b: [f32; N], t: f32) -> [f32; N] {
        std::array::from_fn(|axis| a[axis] + (b[axis] - a[axis]) * t)
    }

    fn edge_vertex(&mut self, first: u32, second: u32, t: f32) -> u32 {
        let index = self.positions.len() as u32;
        let (a, b) = (first as usize, second as usize);
        self.positions.push(Self::blend(self.positions[a], self.positions[b], t));
        let normal = Self::blend(self.normals[a], self.normals[b], t);
        let length = normal.iter().map(|value| value * value).sum::<f32>().sqrt();
        self.normals.push(if length > f32::EPSILON { normal.map(|value| value / length) } else { self.normals[a] });
        self.uv.push(Self::blend(self.uv[a], self.uv[b], t));
        index
    }

    fn midpoint(&mut self, a: u32, b: u32) -> u32 {
        let key = (a.min(b), a.max(b));
        if let Some(&index) = self.midpoints.get(&key) {
            return index;
        }
        let index = self.edge_vertex(key.0, key.1, 0.5);
        self.midpoints.insert(key, index);
        index
    }

    fn triangle(&mut self, triangle: Triangle, depth: u8) {
        let [a, b, c] = triangle;
        let points = triangle.map(|index| self.uv[index as usize]);
        let vertex_solid = points.map(|uv| self.sample(uv) >= self.cutoff);
        let mut solid = vertex_solid.iter().filter(|&&keep| keep).count();
        for row in 0..5 {
            for column in 0..5 - row {
                let u = (row as f32 + 1.0 / 3.0) / 5.0;
                let v = (column as f32 + 1.0 / 3.0) / 5.0;
                let uv = std::array::from_fn(|axis| points[0][axis] * u + points[1][axis] * v
                    + points[2][axis] * (1.0 - u - v));
                solid += usize::from(self.sample(uv) >= self.cutoff);
            }
        }
        if solid == 18 {
            self.output.extend(triangle);
            return;
        }
        if solid == 0 {
            self.discarded += 1;
            return;
        }
        if depth < 1 {
            let (ab, bc, ca) = (self.midpoint(a, b), self.midpoint(b, c), self.midpoint(c, a));
            for child in [[a, ab, ca], [ab, b, bc], [ca, bc, c], [ab, bc, ca]] {
                self.triangle(child, depth + 1);
            }
            return;
        }
        if vertex_solid.iter().all(|&keep| keep == vertex_solid[0]) {
            if solid >= 9 {
                self.output.extend(triangle);
            } else {
                self.discarded += 1;
            }
            return;
        }
        let mut polygon = [0; 4];
        let mut size = 0;
        for edge in 0..3 {
            let next = (edge + 1) % 3;
            if vertex_solid[edge] {
                polygon[size] = triangle[edge];
                size += 1;
            }
            if vertex_solid[edge] != vertex_solid[next] {
                let (mut left, mut right) = (0.0, 1.0);
                for _ in 0..7 {
                    let middle = (left + right) * 0.5;
                    let uv = Self::blend(points[edge], points[next], middle);
                    if (self.sample(uv) >= self.cutoff) == vertex_solid[edge] {
                        left = middle;
                    } else {
                        right = middle;
                    }
                }
                let inside = if vertex_solid[edge] { left } else { right };
                polygon[size] = self.edge_vertex(triangle[edge], triangle[next], inside);
                size += 1;
            }
        }
        for index in 1..size - 1 {
            self.output.extend([polygon[0], polygon[index], polygon[index + 1]]);
        }
    }
}

pub fn bake_mask(positions: &mut Vec<[f32; 3]>, normals: &mut Vec<[f32; 3]>, uv: &mut Vec<[f32; 2]>,
    indices: &mut Vec<u32>, alpha: &Rgba, cutoff: f32) -> usize
{
    let mut mesh = MaskMesh {
        positions, normals, uv, alpha, cutoff,
        midpoints: HashMap::new(), output: Vec::with_capacity(indices.len()), discarded: 0,
    };
    for triangle in indices.chunks_exact(3) {
        mesh.triangle([triangle[0], triangle[1], triangle[2]], 0);
    }
    *indices = mesh.output;
    mesh.discarded
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clips_the_clear_part_of_a_triangle_without_losing_its_solid_corner() {
        let mut alpha = Rgba::new(2, 2, [0, 0, 0, 0]);
        alpha.set(1, 0, [255; 4]);
        alpha.set(1, 1, [255; 4]);
        let mut uv = vec![[0.15, 0.20], [0.85, 0.20], [0.15, 0.75]];
        let mut positions: Vec<_> = uv.iter().map(|&[u, v]| [u, v, 0.0]).collect();
        let mut normals = vec![[0.0, 0.0, 1.0]; 3];
        let mut indices = vec![0, 1, 2];

        bake_mask(&mut positions, &mut normals, &mut uv, &mut indices, &alpha, 0.5);

        assert!(indices.contains(&1));
        assert!(indices.iter().all(|&index| uv[index as usize][0] >= 0.5));
        let area: f32 = indices.chunks_exact(3).map(|triangle| {
            let [a, b, c] = [triangle[0], triangle[1], triangle[2]].map(|index| uv[index as usize]);
            ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5
        }).sum();
        assert!((area - 0.048125).abs() < 0.001);
    }
}
