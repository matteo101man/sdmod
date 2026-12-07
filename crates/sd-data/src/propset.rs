//! qPropertySetResource (chunk 0x5B9BF81E). Layout from TheoryEngine `propertyset/*.hh`
//! (x64), checked by `sddump props` (all sets parse, every value offset inside the value block,
//! names resolve through the symbol dictionary):
//! * resource payload: qResourceData (0x58), flags @0x58, source CRC @0x5C,
//!   qOffset64 name string @0x60, qPropertySet @0x68.
//! * qPropertySet (relative to its start): flags @0, owner @8, qNode @0x10,
//!   qOffset64 parents @0x20 (qPropertySetHandle, 0x20 each, name uid @+0x18),
//!   values @0x28, default bits @0x30, properties @0x38 (8 bytes: u32 offset:24|type:8, u32
//!   name uid), name @0x40, num parents u16 @0x46, schema @0x4C, data bytes u16 @0x54,
//!   num properties u16 @0x56. Size 0x58.
//! * qPropertyList: flags @0, owner @8, values qOffset64 @0x10, type @0x18, element size
//!   @0x1C, weights @0x20, count @0x28, total weight @0x2C.
//! * pointer-typed values (string, list, propertyset) are qOffset64 relative to the value.

use crate::chunk::Chunk;

pub const CHUNK_PROPSET: u32 = 0x5B9B_F81E;

#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Int(i64),
    UInt(u64),
    Bool(bool),
    Float(f32),
    Double(f64),
    Str(String),
    Floats(Vec<f32>),
    Symbol(u32),
    ResHandle { type_uid: u32, name_uid: u32 },
    List { elem_type: u8, items: Vec<Value> },
    Set(Box<PropSet>),
    Raw { ty: u8, bytes: Vec<u8> },
}

#[derive(Debug, Clone, PartialEq)]
pub struct Prop {
    pub name_uid: u32,
    pub ty: u8,
    pub value: Value,
    /// read through the schema's table (nested schema'd set) rather than an own table
    pub via_schema: bool,
    /// default bit for this property index (meaning under test, see MODLOG)
    pub default_bit: bool,
}

/// Property tables of every set that has one, keyed by set name uid: (name uid, type, offset).
pub type Schemas = std::collections::HashMap<u32, Vec<(u32, u8, u32)>>;

#[derive(Debug, Clone, PartialEq, Default)]
pub struct PropSet {
    pub name_uid: u32,
    pub schema_uid: u32,
    pub parents: Vec<u32>,
    pub props: Vec<Prop>,
}

pub const TYPE_NAMES: [&str; 29] = [
    "int8", "int16", "int32", "int64", "int128", "uint8", "uint16", "uint32", "uint64", "bool", "float", "double", "string",
    "rangedFloat", "rangedUint32", "rangedInt32", "weightedList", "qVector2", "qVector3", "qVector4", "qMatrix44", "qResHandle",
    "qSymbol", "qSymbolUC", "WwiseID", "list", "propertyset", "TransRot", "qTransQuat",
];

fn size_of(ty: u8) -> usize {
    match ty {
        0 | 5 | 9 => 1,
        1 | 6 => 2,
        2 | 7 | 10 | 22 | 23 | 24 => 4,
        3 | 8 | 11 | 12 | 16 | 25 | 26 => 8,
        4 => 16,
        13..=15 | 17 => 8,
        18 => 12,
        19 => 16,
        20 | 27 => 64,
        21 => 40,
        28 => 28,
        _ => 0,
    }
}

struct R<'a>(&'a [u8]);

impl<'a> R<'a> {
    fn u16(&self, o: usize) -> Result<u16, String> {
        self.0.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]])).ok_or_else(|| format!("u16 @{o:#x} out of range"))
    }
    fn u32(&self, o: usize) -> Result<u32, String> {
        self.0.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).ok_or_else(|| format!("u32 @{o:#x} out of range"))
    }
    fn f32(&self, o: usize) -> Result<f32, String> {
        Ok(f32::from_bits(self.u32(o)?))
    }
    /// self-relative qOffset64 at `o` (None if 0)
    fn rel(&self, o: usize) -> Result<Option<usize>, String> {
        let b = self.0.get(o..o + 8).ok_or_else(|| format!("offset @{o:#x} out of range"))?;
        let v = i64::from_le_bytes(b.try_into().unwrap());
        if v == 0 {
            return Ok(None);
        }
        let t = o as i64 + v;
        if t < 0 || t as usize >= self.0.len() {
            return Err(format!("offset @{o:#x} -> {t:#x} outside resource"));
        }
        Ok(Some(t as usize))
    }
    fn cstr(&self, o: usize) -> String {
        let s = &self.0[o..];
        let e = s.iter().position(|&c| c == 0).unwrap_or(s.len());
        String::from_utf8_lossy(&s[..e]).into_owned()
    }
}

fn read_value(r: &R, ty: u8, at: usize, depth: u32, sc: &Schemas) -> Result<Value, String> {
    if depth > 32 {
        return Err("nesting too deep".into());
    }
    let b = r.0.get(at..at + size_of(ty).max(1)).ok_or_else(|| format!("value type {ty} @{at:#x} out of range"))?;
    Ok(match ty {
        0 => Value::Int(b[0] as i8 as i64),
        1 => Value::Int(r.u16(at)? as i16 as i64),
        2 => Value::Int(r.u32(at)? as i32 as i64),
        3 => Value::Int(i64::from_le_bytes(b[..8].try_into().unwrap())),
        5 => Value::UInt(b[0] as u64),
        6 => Value::UInt(r.u16(at)? as u64),
        7 => Value::UInt(r.u32(at)? as u64),
        8 => Value::UInt(u64::from_le_bytes(b[..8].try_into().unwrap())),
        9 => Value::Bool(b[0] != 0),
        10 => Value::Float(r.f32(at)?),
        11 => Value::Double(f64::from_le_bytes(b[..8].try_into().unwrap())),
        12 => Value::Str(r.rel(at)?.map(|p| r.cstr(p)).unwrap_or_default()),
        13 | 17 => Value::Floats(vec![r.f32(at)?, r.f32(at + 4)?]),
        18 => Value::Floats((0..3).map(|k| r.f32(at + 4 * k)).collect::<Result<_, _>>()?),
        19 => Value::Floats((0..4).map(|k| r.f32(at + 4 * k)).collect::<Result<_, _>>()?),
        20 | 27 => Value::Floats((0..16).map(|k| r.f32(at + 4 * k)).collect::<Result<_, _>>()?),
        28 => Value::Floats((0..7).map(|k| r.f32(at + 4 * k)).collect::<Result<_, _>>()?),
        // qResHandle: [I] 0x20-byte resource handle (name uid @+0x18) + type uid @+0x20
        21 => Value::ResHandle { name_uid: r.u32(at + 0x18)?, type_uid: r.u32(at + 0x20)? },
        22 | 23 | 24 => Value::Symbol(r.u32(at)?),
        25 => match r.rel(at)? {
            Some(l) => read_list(r, l, depth + 1, sc)?,
            None => Value::List { elem_type: 0, items: vec![] },
        },
        26 => match r.rel(at)? {
            Some(s) => Value::Set(Box::new(read_set(r, s, depth + 1, sc)?)),
            None => Value::Set(Box::default()),
        },
        _ => Value::Raw { ty, bytes: b.to_vec() },
    })
}

fn read_list(r: &R, at: usize, depth: u32, sc: &Schemas) -> Result<Value, String> {
    let ty = r.u32(at + 0x18)? as u8;
    let es = r.u32(at + 0x1C)? as usize;
    let n = r.u32(at + 0x28)? as usize;
    if n > 100_000 {
        return Err(format!("list @{at:#x} claims {n} elements"));
    }
    let mut items = Vec::with_capacity(n);
    if let Some(v) = r.rel(at + 0x10)? {
        for i in 0..n {
            items.push(read_value(r, ty, v + i * es.max(size_of(ty)), depth, sc)?);
        }
    }
    Ok(Value::List { elem_type: ty, items })
}

fn own_table(r: &R, at: usize) -> Result<Vec<(u32, u8, u32)>, String> {
    let nprops = r.u16(at + 0x56)? as usize;
    let mut t = Vec::with_capacity(nprops);
    if let Some(pp) = r.rel(at + 0x38)? {
        for i in 0..nprops {
            let w = r.u32(pp + i * 8)?;
            t.push((r.u32(pp + i * 8 + 4)?, (w >> 24) as u8, w & 0xFF_FFFF));
        }
    }
    Ok(t)
}

fn read_set(r: &R, at: usize, depth: u32, sc: &Schemas) -> Result<PropSet, String> {
    let np = r.u16(at + 0x46)? as usize;
    let ndata = r.u16(at + 0x54)? as usize;
    let schema_uid = r.u32(at + 0x4C)?;
    let mut parents = Vec::with_capacity(np);
    if let Some(p) = r.rel(at + 0x20)? {
        for i in 0..np {
            parents.push(r.u32(p + i * 0x20 + 0x18)?);
        }
    }
    let values = r.rel(at + 0x28)?;
    let defaults = r.rel(at + 0x30)?;
    let own = own_table(r, at)?;
    // [I] no own table + a schema: the values block is laid out by the schema's table.
    let (table, via_schema) = if own.is_empty() && schema_uid != u32::MAX && values.is_some() {
        match sc.get(&schema_uid) {
            Some(t) => (t.clone(), true),
            None => (own, false),
        }
    } else {
        (own, false)
    };
    let mut props = Vec::with_capacity(table.len());
    for (i, &(name_uid, ty, off)) in table.iter().enumerate() {
        let off = off as usize;
        if !via_schema && off + size_of(ty) > ndata {
            return Err(format!("property {name_uid:08X} type {ty} at {off:#x} past {ndata:#x} data bytes"));
        }
        let base = values.ok_or("properties without values")?;
        let default_bit = match defaults {
            Some(d) => r.u32(d + (i / 32) * 4).map(|w| w >> (i % 32) & 1 == 1).unwrap_or(false),
            None => false,
        };
        props.push(Prop { name_uid, ty, value: read_value(r, ty, base + off, depth, sc)?, via_schema, default_bit });
    }
    Ok(PropSet { name_uid: r.u32(at + 0x40)?, schema_uid, parents, props })
}

/// Pass 1: the set name uid and own property table of a resource (for the schema registry).
pub fn schema_entry(c: &Chunk) -> Option<(u32, Vec<(u32, u8, u32)>)> {
    if c.uid != CHUNK_PROPSET {
        return None;
    }
    let r = R(c.data());
    let t = own_table(&r, 0x68).ok()?;
    (!t.is_empty()).then(|| (r.u32(0x68 + 0x40).ok().unwrap_or(0), t))
}

#[derive(Debug, Clone)]
pub struct PropSetResource {
    pub res_name: String,
    pub name_string: String,
    pub set: PropSet,
}

impl PropSetResource {
    pub fn parse(c: &Chunk, sc: &Schemas) -> Result<Option<PropSetResource>, String> {
        if c.uid != CHUNK_PROPSET {
            return Ok(None);
        }
        let p = c.data();
        let r = R(p);
        let name_string = r.rel(0x60)?.map(|o| r.cstr(o)).unwrap_or_default();
        let set = read_set(&r, 0x68, 0, sc)?;
        Ok(Some(PropSetResource { res_name: c.resource_name().unwrap_or("").to_string(), name_string, set }))
    }
}

impl PropSet {
    pub fn get(&self, name_uid: u32) -> Option<&Value> {
        self.props.iter().find(|p| p.name_uid == name_uid).map(|p| &p.value)
    }
}
