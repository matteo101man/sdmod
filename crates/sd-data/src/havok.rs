//! Havok 2013.2 binary packfiles (as embedded in RigResource / AnimationResource chunks).
//!
//! [N] Seen in Characters `Data\Characters_New\CharacterRigs.bin` BasicMale rig at payload
//! +0x110: magic 57E0E057 10C0C010, file version 11, layout rules 08 01 00 01 (8-byte
//! pointers, little endian, empty base class opt), 3 sections (__classnames__, __types__,
//! __data__), contents version "hk_2013.2.0-r1".
//!
//! Layout (public Havok packfile format):
//! * header 0x40: magic[2], user tag, version, layout[4], num sections, contents section
//!   index/offset, class-name section index/offset, version string[16], flags,
//!   max predicate (s16), predicate array size+padding (s16). v11 with maxPredicate != -1
//!   appends the predicate array; handled generically via `pred_pad`.
//! * section headers 0x40 each (v11): tag[19], 0xFF, absolute data start, then six offsets
//!   relative to that start: local fixups, global fixups, virtual fixups, exports, imports,
//!   end; then 16 bytes of 0xFF padding.
//! * local fixups: (src u32, dst u32) pairs, pointer at src -> dst in the same section.
//! * global fixups: (src u32, dst section u32, dst u32) triples.
//! * virtual fixups: (src u32, class-name section u32, class-name offset u32): an object of
//!   that class starts at src.
//!   All fixup tables end at 0xFFFFFFFF padding.

use std::collections::HashMap;

pub const MAGIC: [u32; 2] = [0x57E0_E057, 0x10C0_C010];

#[derive(Debug, Clone)]
pub struct Section {
    pub tag: String,
    pub start: usize,
    pub data: std::ops::Range<usize>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Ptr {
    pub section: usize,
    pub offset: usize,
}

pub struct Packfile<'a> {
    pub bytes: &'a [u8],
    pub version: u32,
    pub contents_version: String,
    pub sections: Vec<Section>,
    /// (section, src offset) -> target
    pub fixups: HashMap<(usize, usize), Ptr>,
    /// objects: (section, offset, class name)
    pub objects: Vec<(usize, usize, String)>,
}

fn u32a(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}

fn cstr(b: &[u8], o: usize) -> String {
    let s = &b[o.min(b.len())..];
    let e = s.iter().position(|&c| c == 0).unwrap_or(s.len());
    String::from_utf8_lossy(&s[..e]).into_owned()
}

impl<'a> Packfile<'a> {
    pub fn parse(bytes: &'a [u8]) -> Result<Packfile<'a>, String> {
        let r = |o: usize| u32a(bytes, o).ok_or_else(|| format!("short packfile at {o:#x}"));
        if [r(0)?, r(4)?] != MAGIC {
            return Err("not a Havok packfile".into());
        }
        let version = r(0xC)?;
        let layout = bytes.get(0x10..0x14).ok_or("short")?;
        if layout[0] != 8 || layout[1] != 1 {
            return Err(format!("unsupported layout {layout:?} (need 8-byte pointers, little endian)"));
        }
        let nsec = r(0x14)? as usize;
        let contents_version = cstr(bytes, 0x28);
        let max_pred = i16::from_le_bytes([bytes[0x3C], bytes[0x3D]]);
        let pred_pad = i16::from_le_bytes([bytes[0x3E], bytes[0x3F]]);
        let mut hdr = 0x40usize;
        if version >= 11 && max_pred != -1 && pred_pad > 0 {
            hdr += pred_pad as usize;
        }
        let sec_size = if version >= 11 { 0x40 } else { 0x30 };
        let mut sections = Vec::new();
        let mut tables = Vec::new();
        for i in 0..nsec {
            let s = hdr + i * sec_size;
            let tag = cstr(bytes, s);
            let start = r(s + 0x14)? as usize;
            let off: Vec<usize> = (0..6).map(|k| r(s + 0x18 + 4 * k).map(|v| v as usize)).collect::<Result<_, _>>()?;
            // off: local, global, virtual, exports, imports, end
            if start + off[5] > bytes.len() {
                return Err(format!("section {tag} past end"));
            }
            sections.push(Section { tag, start, data: start..start + off[0] });
            tables.push((start, off));
        }
        let mut fixups = HashMap::new();
        let mut objects = Vec::new();
        for (si, (start, off)) in tables.iter().enumerate() {
            // local
            let mut o = start + off[0];
            while o + 8 <= start + off[1] {
                let (src, dst) = (r(o)?, r(o + 4)?);
                if src != u32::MAX {
                    fixups.insert((si, src as usize), Ptr { section: si, offset: dst as usize });
                }
                o += 8;
            }
            // global
            let mut o = start + off[1];
            while o + 12 <= start + off[2] {
                let (src, sec, dst) = (r(o)?, r(o + 4)?, r(o + 8)?);
                if src != u32::MAX {
                    fixups.insert((si, src as usize), Ptr { section: sec as usize, offset: dst as usize });
                }
                o += 12;
            }
            // virtual
            let mut o = start + off[2];
            while o + 12 <= start + off[3] {
                let (src, sec, name) = (r(o)?, r(o + 4)?, r(o + 8)?);
                if src != u32::MAX {
                    let ns = sections.get(sec as usize).ok_or("bad class-name section")?;
                    objects.push((si, src as usize, cstr(bytes, ns.start + name as usize)));
                }
                o += 12;
            }
        }
        Ok(Packfile { bytes, version, contents_version, sections, fixups, objects })
    }

    /// Bytes of `section` starting at `offset`.
    pub fn at(&self, p: Ptr) -> &'a [u8] {
        let s = &self.sections[p.section];
        &self.bytes[(s.start + p.offset).min(self.bytes.len())..]
    }

    /// Follow the pointer field stored at `p` (null if no fixup).
    pub fn deref(&self, p: Ptr) -> Option<Ptr> {
        self.fixups.get(&(p.section, p.offset)).copied()
    }

    pub fn find_objects<'s>(&'s self, class: &'s str) -> impl Iterator<Item = Ptr> + 's {
        self.objects.iter().filter(move |o| o.2 == class).map(|o| Ptr { section: o.0, offset: o.1 })
    }

    /// hkArray at `p`: (data pointer, size).
    pub fn array(&self, p: Ptr) -> (Option<Ptr>, usize) {
        let size = u32a(self.at(p), 8).unwrap_or(0) as usize;
        (self.deref(p), size)
    }

    /// hkStringPtr / char* at `p`.
    pub fn string(&self, p: Ptr) -> Option<String> {
        let t = self.deref(p)?;
        Some(cstr(self.at(t), 0))
    }
}

/// hkaSkeleton (2013.2, x64). Offsets [I] from the public 2013 class layout, confirmed when
/// `sddump skeletons` shows parents/bones/pose counts agree and rotations are unit length.
#[derive(Debug, Clone)]
pub struct Skeleton {
    pub name: String,
    pub bones: Vec<String>,
    pub parents: Vec<i16>,
    /// local reference pose per bone: (translation, rotation xyzw, scale)
    pub ref_pose: Vec<([f32; 3], [f32; 4], [f32; 3])>,
}

fn f32s(b: &[u8], o: usize, n: usize) -> Vec<f32> {
    (0..n).map(|i| f32::from_le_bytes(b[o + 4 * i..o + 4 * i + 4].try_into().unwrap())).collect()
}

impl Skeleton {
    pub fn read(pf: &Packfile, obj: Ptr) -> Result<Skeleton, String> {
        let f = |off: usize| Ptr { section: obj.section, offset: obj.offset + off };
        let name = pf.string(f(0x10)).unwrap_or_default();
        let (pp, np) = pf.array(f(0x18));
        let (bp, nb) = pf.array(f(0x28));
        let (rp, nr) = pf.array(f(0x38));
        let mut parents = Vec::with_capacity(np);
        if let Some(pp) = pp {
            let b = pf.at(pp);
            for i in 0..np {
                parents.push(i16::from_le_bytes([b[2 * i], b[2 * i + 1]]));
            }
        }
        let mut bones = Vec::with_capacity(nb);
        if let Some(bp) = bp {
            for i in 0..nb {
                bones.push(pf.string(Ptr { section: bp.section, offset: bp.offset + i * 16 }).unwrap_or_default());
            }
        }
        let mut ref_pose = Vec::with_capacity(nr);
        if let Some(rp) = rp {
            let b = pf.at(rp);
            for i in 0..nr {
                let v = f32s(b, i * 48, 12);
                ref_pose.push(([v[0], v[1], v[2]], [v[4], v[5], v[6], v[7]], [v[8], v[9], v[10]]));
            }
        }
        Ok(Skeleton { name, bones, parents, ref_pose })
    }

    /// Model-space transform of every bone in the reference pose (column-major 4x4).
    pub fn model_space(&self) -> Vec<[[f32; 4]; 4]> {
        let mut out: Vec<[[f32; 4]; 4]> = Vec::with_capacity(self.ref_pose.len());
        for (i, (t, q, s)) in self.ref_pose.iter().enumerate() {
            let local = trs(*t, *q, *s);
            let p = self.parents.get(i).copied().unwrap_or(-1);
            let m = if p >= 0 && (p as usize) < i { mul(&out[p as usize], &local) } else { local };
            out.push(m);
        }
        out
    }
}

pub fn trs(t: [f32; 3], q: [f32; 4], s: [f32; 3]) -> [[f32; 4]; 4] {
    let [x, y, z, w] = q;
    let (xx, yy, zz) = (x * x, y * y, z * z);
    let (xy, xz, yz, wx, wy, wz) = (x * y, x * z, y * z, w * x, w * y, w * z);
    [
        [(1.0 - 2.0 * (yy + zz)) * s[0], (2.0 * (xy + wz)) * s[0], (2.0 * (xz - wy)) * s[0], 0.0],
        [(2.0 * (xy - wz)) * s[1], (1.0 - 2.0 * (xx + zz)) * s[1], (2.0 * (yz + wx)) * s[1], 0.0],
        [(2.0 * (xz + wy)) * s[2], (2.0 * (yz - wx)) * s[2], (1.0 - 2.0 * (xx + yy)) * s[2], 0.0],
        [t[0], t[1], t[2], 1.0],
    ]
}

pub fn mul(a: &[[f32; 4]; 4], b: &[[f32; 4]; 4]) -> [[f32; 4]; 4] {
    let mut r = [[0.0; 4]; 4];
    for c in 0..4 {
        for row in 0..4 {
            r[c][row] = (0..4).map(|k| a[k][row] * b[c][k]).sum();
        }
    }
    r
}
