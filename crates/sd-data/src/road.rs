//! RoadNetworkResource (chunk 0x94132761, resource "RoadNetwork"): the traffic lanes of the
//! city. One chunk in the install, in the region file Game 1B5B5803 (`Data\World\HK\Region`,
//! next to SectionLayout/ZoneLayout/BSP) [N].
//!
//! Layout [N: decoded from the bytes on 2026-11-22, every pointer self-relative qOffset64,
//! offsets relative to the chunk payload; field NAMES are [I]]:
//! * header: @0x70 -> table of road-segment pointers, u32 count @0x78 (561);
//!   @0x80 -> table of intersection pointers, u32 count @0x88 (271). (@0x60/@0x68 = first
//!   object / 841 total, @0x90..@0xB0 further tables: not used.)
//! * segment / intersection record: centre float3 @0x0C; @0x20 -> lane block; bytes @0x28 =
//!   per-record counts (e.g. 4,2,4,4 for a 4-lane road, 6,3,3,3 for a junction) [I meaning].
//! * lane block: u64 lane count, then @+8 -> table of lane pointers.
//! * lane: u32 spline count (always 1 in the install), f32 length, @+8 -> spline table.
//! * spline: u32 node count n, f32 length, @+8 -> 3n float3 = per node (in-handle, position,
//!   out-handle) of a cubic Bezier chain in world space (Z up); node 0's in-handle and the last
//!   node's out-handle are (0,0,0). Checked: the handle polyline length equals the stored length
//!   within 5 % for 1,252 of 1,255 multi-node road lanes; handles sit ~1/3 of the span from
//!   their node (Bezier), and the point order is the travel direction: lanes on the east side of
//!   the North Point road at x=839 run south, the west ones north = left-hand traffic (HK) [N].
//! * 3,056 lanes in all (road + junction); lane connectivity tables of the records are not
//!   decoded: successors are found by matching a lane's end to other lanes' starts (81 % of the
//!   lanes have one within 0.5 m) [I].

use crate::chunk::Chunk;

pub const CHUNK_ROAD_NETWORK: u32 = 0x9413_2761;

#[derive(Debug, Clone)]
pub struct Lane {
    /// sampled centre line (world space, travel direction), >= 2 points
    pub points: Vec<[f32; 3]>,
    /// cumulative distance at each point (points.len() entries, first 0)
    pub dist: Vec<f32>,
    /// stored lane length (f32 in the lane record)
    pub length: f32,
    /// lane of an intersection record (turn connector) rather than of a road segment
    pub junction: bool,
    /// index of the owning record (segment or intersection)
    pub record: usize,
    /// lanes whose start lies within `CONNECT_TOL` of this lane's end [I]
    pub next: Vec<usize>,
}

#[derive(Debug, Clone, Default)]
pub struct RoadNetwork {
    pub lanes: Vec<Lane>,
    pub segments: usize,
    pub intersections: usize,
}

/// End-to-start distance under which two lanes are taken as connected [I].
pub const CONNECT_TOL: f32 = 1.0;

fn rd_u32(p: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(p.get(o..o + 4)?.try_into().ok()?))
}
fn rd_f32(p: &[u8], o: usize) -> Option<f32> {
    rd_u32(p, o).map(f32::from_bits)
}
fn rel(p: &[u8], o: usize) -> Option<usize> {
    let v = i64::from_le_bytes(p.get(o..o + 8)?.try_into().ok()?);
    if v == 0 {
        return None;
    }
    usize::try_from(o as i64 + v).ok().filter(|&x| x < p.len())
}

fn bezier(p0: [f32; 3], p1: [f32; 3], p2: [f32; 3], p3: [f32; 3], t: f32) -> [f32; 3] {
    let u = 1.0 - t;
    let (a, b, c, d) = (u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t);
    [0, 1, 2].map(|k| a * p0[k] + b * p1[k] + c * p2[k] + d * p3[k])
}

fn dist3(a: [f32; 3], b: [f32; 3]) -> f32 {
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
}

/// Sample one spline record (node count @0, float3 x 3n @+8) at ~`step` m.
fn spline_points(p: &[u8], s: usize, step: f32) -> Option<Vec<[f32; 3]>> {
    let n = rd_u32(p, s)? as usize;
    if !(2..=4096).contains(&n) {
        return None;
    }
    let b = rel(p, s + 8)?;
    let v = |j: usize| -> Option<[f32; 3]> { Some([rd_f32(p, b + 12 * j)?, rd_f32(p, b + 12 * j + 4)?, rd_f32(p, b + 12 * j + 8)?]) };
    let mut out = Vec::new();
    for i in 0..n - 1 {
        let (p0, p1, p2, p3) = (v(3 * i + 1)?, v(3 * i + 2)?, v(3 * i + 3)?, v(3 * i + 4)?);
        if ![p0, p1, p2, p3].iter().flatten().all(|x| x.is_finite()) {
            return None;
        }
        let k = ((dist3(p0, p3) / step).ceil() as usize).clamp(1, 64);
        for j in 0..k {
            out.push(bezier(p0, p1, p2, p3, j as f32 / k as f32));
        }
        if i == n - 2 {
            out.push(p3);
        }
    }
    Some(out)
}

impl RoadNetwork {
    /// Parse the RoadNetwork chunk; `step` = sampling distance along the Bezier chains (m).
    pub fn parse(c: &Chunk, step: f32) -> Option<RoadNetwork> {
        if c.uid != CHUNK_ROAD_NETWORK {
            return None;
        }
        let p = c.data();
        let mut net = RoadNetwork::default();
        let tables = [(0x70usize, 0x78usize, false), (0x80, 0x88, true)];
        let mut record = 0usize;
        for (tab_off, cnt_off, junction) in tables {
            let n = rd_u32(p, cnt_off)? as usize;
            let tab = rel(p, tab_off)?;
            if junction {
                net.intersections = n;
            } else {
                net.segments = n;
            }
            for i in 0..n {
                let Some(r) = rel(p, tab + 8 * i) else { continue };
                record += 1;
                let Some(lb) = rel(p, r + 0x20) else { continue };
                let nl = rd_u32(p, lb).unwrap_or(0) as usize;
                let Some(lt) = rel(p, lb + 8) else { continue };
                for li in 0..nl.min(64) {
                    let Some(l) = rel(p, lt + 8 * li) else { continue };
                    let ns = rd_u32(p, l).unwrap_or(0) as usize;
                    let length = rd_f32(p, l + 4).unwrap_or(0.0);
                    let Some(st) = rel(p, l + 8) else { continue };
                    let mut pts: Vec<[f32; 3]> = Vec::new();
                    for k in 0..ns.min(16) {
                        let Some(s) = rel(p, st + 8 * k) else { continue };
                        if let Some(sp) = spline_points(p, s, step) {
                            // consecutive splines share their joint node
                            let skip = usize::from(pts.last().is_some_and(|q| sp.first().is_some_and(|f| dist3(*q, *f) < 0.01)));
                            pts.extend_from_slice(&sp[skip..]);
                        }
                    }
                    if pts.len() < 2 {
                        continue;
                    }
                    let mut dist = Vec::with_capacity(pts.len());
                    let mut acc = 0.0f32;
                    for (j, q) in pts.iter().enumerate() {
                        if j > 0 {
                            acc += dist3(pts[j - 1], *q);
                        }
                        dist.push(acc);
                    }
                    net.lanes.push(Lane { points: pts, dist, length, junction, record: record - 1, next: Vec::new() });
                }
            }
        }
        net.connect(CONNECT_TOL);
        Some(net)
    }

    /// Junction lanes of the same intersection record that cross or merge into lane `i`
    /// (2D polyline intersection, or ends within 1 m), excluding lanes that share `i`'s start
    /// (those queue behind each other) [I: the records' own conflict data is not decoded].
    pub fn conflicts(&self, i: usize) -> Vec<usize> {
        let Some(a) = self.lanes.get(i) else { return vec![] };
        if !a.junction {
            return vec![];
        }
        let d2 = |p: [f32; 3], q: [f32; 3]| ((p[0] - q[0]).powi(2) + (p[1] - q[1]).powi(2)).sqrt();
        let cross = |p: [f32; 3], q: [f32; 3], r: [f32; 3], s: [f32; 3]| -> bool {
            let o = |a: [f32; 3], b: [f32; 3], c: [f32; 3]| (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
            let (d1, d2, d3, d4) = (o(r, s, p), o(r, s, q), o(p, q, r), o(p, q, s));
            d1 * d2 < 0.0 && d3 * d4 < 0.0
        };
        let mut out = Vec::new();
        for (j, b) in self.lanes.iter().enumerate() {
            if j == i || !b.junction || b.record != a.record || d2(a.points[0], b.points[0]) < 1.0 {
                continue;
            }
            let merge = d2(*a.points.last().unwrap(), *b.points.last().unwrap()) < 1.0;
            let hit = merge || a.points.windows(2).any(|p| b.points.windows(2).any(|q| cross(p[0], p[1], q[0], q[1])));
            if hit {
                out.push(j);
            }
        }
        out
    }

    /// Successor lanes by end-to-start proximity (grid hashed, `tol` m) [I].
    pub fn connect(&mut self, tol: f32) {
        let cell = tol.max(0.1) * 2.0;
        let key = |q: [f32; 3]| ((q[0] / cell).floor() as i32, (q[1] / cell).floor() as i32);
        let mut grid: std::collections::HashMap<(i32, i32), Vec<usize>> = std::collections::HashMap::new();
        for (i, l) in self.lanes.iter().enumerate() {
            grid.entry(key(l.points[0])).or_default().push(i);
        }
        let nexts: Vec<Vec<usize>> = self
            .lanes
            .iter()
            .enumerate()
            .map(|(i, l)| {
                let e = *l.points.last().unwrap();
                let (kx, ky) = key(e);
                let mut v = Vec::new();
                for dx in -1..=1 {
                    for dy in -1..=1 {
                        for &j in grid.get(&(kx + dx, ky + dy)).map(Vec::as_slice).unwrap_or(&[]) {
                            if j != i && dist3(e, self.lanes[j].points[0]) < tol {
                                v.push(j);
                            }
                        }
                    }
                }
                v
            })
            .collect();
        for (l, n) in self.lanes.iter_mut().zip(nexts) {
            l.next = n;
        }
    }
}

impl Lane {
    /// Total sampled length.
    pub fn len(&self) -> f32 {
        *self.dist.last().unwrap_or(&0.0)
    }
    pub fn is_empty(&self) -> bool {
        self.points.len() < 2
    }
    /// Position and unit tangent at distance `s` along the lane (clamped).
    pub fn at(&self, s: f32) -> ([f32; 3], [f32; 3]) {
        let s = s.clamp(0.0, self.len());
        let i = match self.dist.binary_search_by(|d| d.partial_cmp(&s).unwrap_or(std::cmp::Ordering::Less)) {
            Ok(i) => i.min(self.points.len() - 2),
            Err(i) => i.saturating_sub(1).min(self.points.len() - 2),
        };
        let (a, b) = (self.points[i], self.points[i + 1]);
        let seg = (self.dist[i + 1] - self.dist[i]).max(1e-4);
        let t = ((s - self.dist[i]) / seg).clamp(0.0, 1.0);
        let pos = [0, 1, 2].map(|k| a[k] + (b[k] - a[k]) * t);
        let d = dist3(a, b).max(1e-4);
        (pos, [0, 1, 2].map(|k| (b[k] - a[k]) / d))
    }
    /// Distance along the lane of the sampled point nearest to (x, y), and that 2D distance.
    pub fn nearest(&self, x: f32, y: f32) -> (f32, f32) {
        let mut best = (0.0f32, f32::MAX);
        for (q, d) in self.points.iter().zip(&self.dist) {
            let e = ((q[0] - x).powi(2) + (q[1] - y).powi(2)).sqrt();
            if e < best.1 {
                best = (*d, e);
            }
        }
        best
    }
    /// Signed heading change (rad) between the tangents at s and s + ahead (curvature probe).
    pub fn turn_ahead(&self, s: f32, ahead: f32) -> f32 {
        let (_, t0) = self.at(s);
        let (_, t1) = self.at(s + ahead);
        let a = t1[1].atan2(t1[0]) - t0[1].atan2(t0[0]);
        (a + std::f32::consts::PI).rem_euclid(std::f32::consts::TAU) - std::f32::consts::PI
    }
}
