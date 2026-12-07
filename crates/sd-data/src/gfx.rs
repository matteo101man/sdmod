//! Scaleform GFx UI movies (UIScreen resources in `UI.big`): wrapper, SWF tag parser,
//! tessellator and a static display-list renderer that produces engine-independent draw items.
//!
//! Wrapper [N, bytes + SDmodding UIScreenConv]: chunk 0x442A39D9 (`UIScreenChunk`), one per
//! screen; payload = qResourceData header (name uid @0x18, type uid 0x442A39D9 @0x30, name
//! @0x34), buffer size u32 @0x58, self-relative qOffset64 @0x60 -> the movie bytes. 73 screens
//! (67 distinct names) live in UI.big; 90CE6B7A in that archive is UILocalizationChunk (strings),
//! not movies.
//!
//! Movie [N]: plain SWF container with the GFx signature: `CFX` (zlib, 72/73 screens) or `GFX`,
//! version 8/10/17, then the usual RECT / rate / count header and SWF tags. The zlib stream
//! inflates to the header length rounded up to 4 KiB (zero padding) - only `length - 8` bytes
//! count. All UI movies are AS2 (DoAction / DoInitAction, no DoABC).
//!
//! GFx extension tags [N layout from bytes]: 1000 ExporterInfo (u16 version 0x0401, u32 flags,
//! u16 bitmap format 13, u8+prefix, u8+swf name, ...), 1009 DefineExternalImage2 (u32 id, u16
//! format, u16 width, u16 height, u8+export name, u8+file name `X.tga`). No bitmap pixels are
//! embedded anywhere: every image is external and resolves to the Texture resource named after
//! the export name, uid = hash32_upper(name) [N: Backing_9Slice_Slot -> 2EF4A882 in UI.big].
//! Fonts are DefineFont3 vector glyphs (GfxFontLib exports `$TitleFont` = DINCondensedTT,
//! `$BodyFont` = Proxima Nova Lt Cyr, `$PoliceFont` = Magistral Medium, matching
//! `data/UI/Config/FontDefinition.xml`); screens import them with ImportAssets2.
//!
//! Rendering here = the static display list of a chosen frame [I semantics, standard SWF]:
//! shapes (solid/bitmap/gradient fills, strokes), DefineEditText (initial or overridden text,
//! minimal HTML: face/size/color/align, <br>/<p> line breaks), DefineText, nested sprites at
//! frame 0 (or an overridden frame), colour transforms, clip layers clipped exactly to the mask's
//! triangles (2026-11-22, hud branch; was its bounding box - the HUD's health / face meters are
//! rotated masks over a fill), blend mode passed through. Not done: ActionScript (positions,
//! tweens and dynamic content set by scripts), DefineScalingGrid 9-slice scaling, filters,
//! morph shapes, kerning/letterSpacing, focal gradients (drawn radial), stroke joins/caps beyond
//! square segment ends, `add` colour-transform terms on bitmaps (applied to solid colours; on
//! bitmaps only in the exact case of zero rgb multipliers = `Paint::Bitmap::flat`).

use crate::chunk::Chunk;
use std::collections::{BTreeMap, HashMap};

pub const CHUNK_UISCREEN: u32 = 0x442A_39D9;
const TWIPS: f32 = 20.0;

// ------------------------------------------------------------------ wrapper

#[derive(Debug, Clone)]
pub struct Screen<'a> {
    pub name: String,
    pub name_uid: u32,
    pub gfx: &'a [u8],
}

/// The movie bytes of a UIScreen chunk (None for other chunk types).
pub fn screen<'a>(c: &Chunk<'a>) -> Option<Result<Screen<'a>, String>> {
    if c.uid != CHUNK_UISCREEN {
        return None;
    }
    let p = c.data();
    Some((|| -> Result<Screen<'a>, String> {
        let rd = |o: usize| p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).ok_or("UIScreen header truncated");
        let type_uid = rd(0x30)?;
        if type_uid != CHUNK_UISCREEN {
            return Err(format!("UIScreen type uid {type_uid:08X}"));
        }
        let size = rd(0x58)? as usize;
        let rel = p.get(0x60..0x68).map(|b| i64::from_le_bytes(b.try_into().unwrap())).ok_or("UIScreen header truncated")?;
        let start = 0x60i64 + rel;
        if start < 0 || start as usize + size > p.len() {
            return Err(format!("UIScreen buffer {start:#x}+{size:#x} outside payload {:#x}", p.len()));
        }
        Ok(Screen { name: c.resource_name().unwrap_or("").to_string(), name_uid: c.resource_uid().unwrap_or(0), gfx: &p[start as usize..start as usize + size] })
    })())
}

/// UILocalizationChunk (menus branch, 2026-11-22) [N bytes of UI.big 0DD04643 `EN_Front-End`]:
/// qResourceData header (name @0x34), u32 size @0x58, self-relative qOffset64 @0x60 -> table:
/// u32 byte size of the hash array, u32 byte size of the string pool, the sorted u32 key hashes,
/// then the NUL-terminated UTF-8 strings in the same order. Key hash = hash32 of the upper-case
/// key [N: PAUSE_CONTINUE_GAME -> F9E83347 -> "CONTINUE GAME"; the DBG_BLNK_Front-End table
/// holds "DBG-BLK::<KEY>" at the same hashes]. 1,152 front-end strings, one table per language
/// and mission (`EN_Front-End`, `EN_Global`, `EN_BA_3_Chase`, ...).
pub const CHUNK_UILOC: u32 = 0x90CE_6B7A;

pub fn localization(c: &Chunk) -> Option<(String, HashMap<u32, String>)> {
    if c.uid != CHUNK_UILOC {
        return None;
    }
    let p = c.data();
    let u32_at = |o: usize| p.get(o..o + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    let rel = i64::from_le_bytes(p.get(0x60..0x68)?.try_into().ok()?);
    let base = usize::try_from(0x60i64 + rel).ok()?;
    let (hb, pb) = (u32_at(base)? as usize, u32_at(base + 4)? as usize);
    let hs = base + 8;
    let pool = p.get(hs + hb..hs + hb + pb)?;
    let mut strings = pool.split(|&b| b == 0);
    let mut out = HashMap::with_capacity(hb / 4);
    for i in 0..hb / 4 {
        let h = u32_at(hs + i * 4)?;
        let s = strings.next()?;
        out.insert(h, String::from_utf8_lossy(s).into_owned());
    }
    Some((c.resource_name().unwrap_or("").to_string(), out))
}

// ------------------------------------------------------------------ basic types

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Rect {
    pub x0: f32,
    pub x1: f32,
    pub y0: f32,
    pub y1: f32,
}

impl Rect {
    pub fn empty() -> Rect {
        Rect { x0: f32::MAX, x1: f32::MIN, y0: f32::MAX, y1: f32::MIN }
    }
    pub fn is_empty(&self) -> bool {
        self.x0 > self.x1 || self.y0 > self.y1
    }
    pub fn add(&mut self, x: f32, y: f32) {
        self.x0 = self.x0.min(x);
        self.x1 = self.x1.max(x);
        self.y0 = self.y0.min(y);
        self.y1 = self.y1.max(y);
    }
    pub fn intersect(&self, o: &Rect) -> Rect {
        Rect { x0: self.x0.max(o.x0), x1: self.x1.min(o.x1), y0: self.y0.max(o.y0), y1: self.y1.min(o.y1) }
    }
}

/// SWF affine matrix: x' = a x + c y + tx, y' = b x + d y + ty (b = RotateSkew0, c = RotateSkew1).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Matrix {
    pub a: f32,
    pub b: f32,
    pub c: f32,
    pub d: f32,
    pub tx: f32,
    pub ty: f32,
}

impl Default for Matrix {
    fn default() -> Self {
        Matrix::IDENTITY
    }
}

impl Matrix {
    pub const IDENTITY: Matrix = Matrix { a: 1.0, b: 0.0, c: 0.0, d: 1.0, tx: 0.0, ty: 0.0 };
    pub fn translate(tx: f32, ty: f32) -> Matrix {
        Matrix { tx, ty, ..Matrix::IDENTITY }
    }
    pub fn scale(sx: f32, sy: f32) -> Matrix {
        Matrix { a: sx, d: sy, ..Matrix::IDENTITY }
    }
    /// `self` applied after `n`: p -> self(n(p)).
    pub fn mul(&self, n: &Matrix) -> Matrix {
        Matrix {
            a: self.a * n.a + self.c * n.b,
            b: self.b * n.a + self.d * n.b,
            c: self.a * n.c + self.c * n.d,
            d: self.b * n.c + self.d * n.d,
            tx: self.a * n.tx + self.c * n.ty + self.tx,
            ty: self.b * n.tx + self.d * n.ty + self.ty,
        }
    }
    pub fn apply(&self, x: f32, y: f32) -> (f32, f32) {
        (self.a * x + self.c * y + self.tx, self.b * x + self.d * y + self.ty)
    }
    pub fn inverse(&self) -> Option<Matrix> {
        let det = self.a * self.d - self.b * self.c;
        if det.abs() < 1e-12 {
            return None;
        }
        let (a, b, c, d) = (self.d / det, -self.b / det, -self.c / det, self.a / det);
        Some(Matrix { a, b, c, d, tx: -(a * self.tx + c * self.ty), ty: -(b * self.tx + d * self.ty) })
    }
}

/// Colour transform, `mul` as factors (1.0 = 256/256), `add` in 0..255 units.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CxForm {
    pub mul: [f32; 4],
    pub add: [f32; 4],
}

impl Default for CxForm {
    fn default() -> Self {
        CxForm::IDENTITY
    }
}

impl CxForm {
    pub const IDENTITY: CxForm = CxForm { mul: [1.0; 4], add: [0.0; 4] };
    pub fn alpha(a: f32) -> CxForm {
        CxForm { mul: [1.0, 1.0, 1.0, a], add: [0.0; 4] }
    }
    /// `self` (outer) applied after `inner`.
    pub fn then(&self, inner: &CxForm) -> CxForm {
        let mut o = CxForm::IDENTITY;
        for i in 0..4 {
            o.mul[i] = self.mul[i] * inner.mul[i];
            o.add[i] = self.mul[i] * inner.add[i] + self.add[i];
        }
        o
    }
    /// Transformed colour as 0..1 floats (sRGB, straight alpha).
    pub fn apply(&self, c: [u8; 4]) -> [f32; 4] {
        let mut o = [0.0; 4];
        for i in 0..4 {
            o[i] = ((c[i] as f32 * self.mul[i] + self.add[i]) / 255.0).clamp(0.0, 1.0);
        }
        o
    }
    pub fn invisible(&self) -> bool {
        self.mul[3] <= 0.0 && self.add[3] <= 0.0
    }
}

// ------------------------------------------------------------------ bit reader

struct R<'a> {
    b: &'a [u8],
    o: usize,
    bit: u8,
    cur: u8,
}

type Res<T> = Result<T, String>;

impl<'a> R<'a> {
    fn new(b: &'a [u8], o: usize) -> Self {
        R { b, o, bit: 0, cur: 0 }
    }
    fn align(&mut self) {
        self.bit = 0;
    }
    fn eof(&self) -> String {
        format!("read past end at {:#x}", self.o)
    }
    fn ub(&mut self, n: u32) -> Res<u32> {
        let mut v = 0u32;
        for _ in 0..n {
            if self.bit == 0 {
                self.cur = *self.b.get(self.o).ok_or_else(|| self.eof())?;
                self.o += 1;
                self.bit = 8;
            }
            self.bit -= 1;
            v = (v << 1) | ((self.cur >> self.bit) & 1) as u32;
        }
        Ok(v)
    }
    fn sb(&mut self, n: u32) -> Res<i32> {
        if n == 0 {
            return Ok(0);
        }
        let v = self.ub(n)?;
        if n < 32 && v & (1 << (n - 1)) != 0 {
            Ok((v as i64 - (1i64 << n)) as i32)
        } else {
            Ok(v as i32)
        }
    }
    fn fb(&mut self, n: u32) -> Res<f32> {
        Ok(self.sb(n)? as f32 / 65536.0)
    }
    fn bytes(&mut self, n: usize) -> Res<&'a [u8]> {
        self.align();
        let s = self.b.get(self.o..self.o + n).ok_or_else(|| self.eof())?;
        self.o += n;
        Ok(s)
    }
    fn u8(&mut self) -> Res<u8> {
        Ok(self.bytes(1)?[0])
    }
    fn u16(&mut self) -> Res<u16> {
        Ok(u16::from_le_bytes(self.bytes(2)?.try_into().unwrap()))
    }
    fn i16(&mut self) -> Res<i16> {
        Ok(i16::from_le_bytes(self.bytes(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Res<u32> {
        Ok(u32::from_le_bytes(self.bytes(4)?.try_into().unwrap()))
    }
    fn string(&mut self) -> Res<String> {
        self.align();
        let rest = self.b.get(self.o..).ok_or_else(|| self.eof())?;
        let n = rest.iter().position(|&c| c == 0).ok_or("unterminated string")?;
        let s = String::from_utf8_lossy(&rest[..n]).into_owned();
        self.o += n + 1;
        Ok(s)
    }
    /// u8 length + bytes (GFx tags; a trailing NUL inside the length is dropped).
    fn pstring(&mut self) -> Res<String> {
        let n = self.u8()? as usize;
        let s = self.bytes(n)?;
        Ok(String::from_utf8_lossy(s).trim_end_matches('\0').to_string())
    }
    fn rect(&mut self) -> Res<Rect> {
        self.align();
        let n = self.ub(5)?;
        let (x0, x1, y0, y1) = (self.sb(n)?, self.sb(n)?, self.sb(n)?, self.sb(n)?);
        self.align();
        Ok(Rect { x0: x0 as f32, x1: x1 as f32, y0: y0 as f32, y1: y1 as f32 })
    }
    fn matrix(&mut self) -> Res<Matrix> {
        self.align();
        let mut m = Matrix::IDENTITY;
        if self.ub(1)? == 1 {
            let n = self.ub(5)?;
            m.a = self.fb(n)?;
            m.d = self.fb(n)?;
        }
        if self.ub(1)? == 1 {
            let n = self.ub(5)?;
            m.b = self.fb(n)?;
            m.c = self.fb(n)?;
        }
        let n = self.ub(5)?;
        m.tx = self.sb(n)? as f32;
        m.ty = self.sb(n)? as f32;
        self.align();
        Ok(m)
    }
    fn cxform(&mut self, alpha: bool) -> Res<CxForm> {
        self.align();
        let has_add = self.ub(1)? == 1;
        let has_mul = self.ub(1)? == 1;
        let n = self.ub(4)?;
        let k = if alpha { 4 } else { 3 };
        let mut c = CxForm::IDENTITY;
        if has_mul {
            for i in 0..k {
                c.mul[i] = self.sb(n)? as f32 / 256.0;
            }
        }
        if has_add {
            for i in 0..k {
                c.add[i] = self.sb(n)? as f32;
            }
        }
        self.align();
        Ok(c)
    }
    fn rgb(&mut self) -> Res<[u8; 4]> {
        let s = self.bytes(3)?;
        Ok([s[0], s[1], s[2], 255])
    }
    fn rgba(&mut self) -> Res<[u8; 4]> {
        let s = self.bytes(4)?;
        Ok([s[0], s[1], s[2], s[3]])
    }
}

// ------------------------------------------------------------------ characters

#[derive(Debug, Clone)]
pub enum Fill {
    Solid([u8; 4]),
    /// kind 0x10 linear, 0x12 radial, 0x13 focal (drawn as radial)
    Gradient { kind: u8, matrix: Matrix, stops: Vec<(u8, [u8; 4])>, spread: u8, focal: f32 },
    /// bitmap id 0xFFFF = no bitmap (seen in PauseMenu; not drawn)
    Bitmap { id: u16, matrix: Matrix, clipped: bool, smooth: bool },
}

#[derive(Debug, Clone)]
pub struct LineStyle {
    pub width: u16,
    pub color: [u8; 4],
}

/// One edge in shape space (twips). `ctrl` = quadratic control point for curves.
#[derive(Debug, Clone, Copy)]
pub struct Edge {
    pub from: (i32, i32),
    pub ctrl: Option<(i32, i32)>,
    pub to: (i32, i32),
    pub fill0: u16,
    pub fill1: u16,
    pub line: u16,
}

/// Styles + the edges that index them (a StyleChangeRecord with new styles starts a group).
#[derive(Debug, Clone, Default)]
pub struct StyleGroup {
    pub fills: Vec<Fill>,
    pub lines: Vec<LineStyle>,
    pub edges: Vec<Edge>,
}

#[derive(Debug, Clone)]
pub struct Shape {
    pub version: u8,
    pub bounds: Rect,
    pub groups: Vec<StyleGroup>,
}

#[derive(Debug, Clone)]
pub struct Font {
    pub name: String,
    pub flags: u8,
    /// glyph outlines (fill0 = 1)
    pub glyphs: Vec<Vec<Edge>>,
    pub codes: Vec<u16>,
    pub advances: Vec<i16>,
    pub ascent: u16,
    pub descent: u16,
    pub leading: i16,
    /// glyph units per em: 20480 for DefineFont3, 1024 for DefineFont2
    pub em: f32,
}

impl Font {
    pub fn has_layout(&self) -> bool {
        self.flags & 0x80 != 0
    }
    pub fn glyph(&self, ch: char) -> Option<usize> {
        let c = ch as u32;
        if c > 0xFFFF {
            return None;
        }
        self.codes.iter().position(|&x| x as u32 == c)
    }
}

#[derive(Debug, Clone, Default)]
pub struct EditText {
    pub bounds: Rect,
    pub flags: u8,
    pub flags2: u8,
    pub font_id: Option<u16>,
    pub font_class: Option<String>,
    pub height: u16,
    pub color: Option<[u8; 4]>,
    pub max_length: Option<u16>,
    /// 0 left, 1 right, 2 center, 3 justify
    pub align: u8,
    pub left_margin: u16,
    pub right_margin: u16,
    pub indent: u16,
    pub leading: i16,
    pub variable: String,
    pub initial_text: Option<String>,
}

impl EditText {
    pub fn word_wrap(&self) -> bool {
        self.flags & 0x40 != 0
    }
    pub fn multiline(&self) -> bool {
        self.flags & 0x20 != 0
    }
    pub fn html(&self) -> bool {
        self.flags2 & 0x02 != 0
    }
}

#[derive(Debug, Clone)]
pub struct TextRecord {
    pub font_id: Option<u16>,
    pub color: [u8; 4],
    pub x: i16,
    pub y: i16,
    pub height: u16,
    /// (glyph index, advance in twips)
    pub glyphs: Vec<(u32, i32)>,
}

#[derive(Debug, Clone)]
pub struct StaticText {
    pub bounds: Rect,
    pub matrix: Matrix,
    pub records: Vec<TextRecord>,
}

#[derive(Debug, Clone)]
pub struct ExternalImage {
    pub format: u16,
    pub width: u16,
    pub height: u16,
    /// texture resource name (uid = hash32_upper(export_name))
    pub export_name: String,
    pub file_name: String,
}

#[derive(Debug, Clone, Default)]
pub struct Place {
    pub depth: u16,
    pub is_move: bool,
    pub char_id: Option<u16>,
    pub matrix: Option<Matrix>,
    pub cx: Option<CxForm>,
    pub ratio: Option<u16>,
    pub name: Option<String>,
    pub clip_depth: Option<u16>,
    pub class_name: Option<String>,
    /// SWF blend mode (0/1 normal, 3 multiply, 4 screen, 8 add, ...)
    pub blend: Option<u8>,
    pub visible: Option<bool>,
    pub filters: u8,
}

#[derive(Debug, Clone)]
pub enum FrameOp {
    Place(Place),
    Remove(u16),
    Label(String),
}

#[derive(Debug, Clone, Default)]
pub struct Sprite {
    pub frame_count: u16,
    /// display-list operations per frame (ShowFrame-separated)
    pub frames: Vec<Vec<FrameOp>>,
    /// DoAction blocks seen (not executed)
    pub actions: u32,
}

impl Sprite {
    /// Frame index of a label.
    pub fn label(&self, l: &str) -> Option<usize> {
        self.frames.iter().position(|f| f.iter().any(|op| matches!(op, FrameOp::Label(x) if x.eq_ignore_ascii_case(l))))
    }
    /// Last frame of a label's segment (the frame before the next label), i.e. where a
    /// `gotoAndPlay(label)` animation settles [I: script-free approximation].
    pub fn label_end(&self, l: &str) -> Option<usize> {
        let s = self.label(l)?;
        let next = (s + 1..self.frames.len()).find(|&i| self.frames[i].iter().any(|op| matches!(op, FrameOp::Label(_)))).unwrap_or(self.frames.len());
        Some(next.saturating_sub(1).max(s))
    }
}

#[derive(Debug, Clone)]
pub enum Character {
    Shape(Shape),
    Sprite(Sprite),
    EditText(EditText),
    Text(StaticText),
    Font(Font),
    Image(ExternalImage),
}

impl Character {
    pub fn kind(&self) -> &'static str {
        match self {
            Character::Shape(_) => "shape",
            Character::Sprite(_) => "sprite",
            Character::EditText(_) => "edittext",
            Character::Text(_) => "text",
            Character::Font(_) => "font",
            Character::Image(_) => "image",
        }
    }
}

#[derive(Debug, Clone)]
pub struct Movie {
    pub name: String,
    pub signature: [u8; 3],
    pub version: u8,
    pub file_length: u32,
    pub frame_size: Rect,
    pub frame_rate: f32,
    pub background: Option<[u8; 4]>,
    pub exporter_swf: Option<String>,
    pub chars: HashMap<u16, Character>,
    pub exports: HashMap<String, u16>,
    /// id -> (url, export name in that movie)
    pub imports: HashMap<u16, (String, String)>,
    pub scaling_grids: HashMap<u16, Rect>,
    pub timeline: Sprite,
    /// every tag code seen (top level and inside sprites) -> count
    pub tag_counts: BTreeMap<u16, u32>,
    /// tag codes deliberately skipped (ActionScript, metadata, ...) -> count
    pub skipped: BTreeMap<u16, u32>,
}

impl Movie {
    pub fn width_px(&self) -> f32 {
        (self.frame_size.x1 - self.frame_size.x0) / TWIPS
    }
    pub fn height_px(&self) -> f32 {
        (self.frame_size.y1 - self.frame_size.y0) / TWIPS
    }
    pub fn sprite(&self, id: u16) -> Option<&Sprite> {
        match self.chars.get(&id) {
            Some(Character::Sprite(s)) => Some(s),
            _ => None,
        }
    }
    /// Character id of the first placement with this instance name (root timeline, then
    /// sprites in id order).
    pub fn placed(&self, instance: &str) -> Option<u16> {
        let find = |s: &Sprite| {
            s.frames.iter().flatten().find_map(|op| match op {
                FrameOp::Place(p) if p.name.as_deref() == Some(instance) => p.char_id,
                _ => None,
            })
        };
        if let Some(c) = find(&self.timeline) {
            return Some(c);
        }
        let mut ids: Vec<&u16> = self.chars.keys().collect();
        ids.sort();
        ids.into_iter().find_map(|id| self.sprite(*id).and_then(find))
    }
}

fn tags(body: &[u8], mut o: usize, end: usize) -> Res<Vec<(u16, usize, usize)>> {
    let mut out = Vec::new();
    while o + 2 <= end {
        let h = u16::from_le_bytes([body[o], body[o + 1]]);
        o += 2;
        let code = h >> 6;
        let mut l = (h & 63) as usize;
        if l == 63 {
            l = body.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).ok_or("long tag header truncated")? as usize;
            o += 4;
        }
        if o + l > end {
            return Err(format!("tag {code} @{o:#x} len {l:#x} overruns {end:#x}"));
        }
        out.push((code, o, l));
        o += l;
        if code == 0 {
            break;
        }
    }
    Ok(out)
}

fn read_fill(r: &mut R, ver: u8) -> Res<Fill> {
    let t = r.u8()?;
    Ok(match t {
        0x00 => Fill::Solid(if ver >= 3 { r.rgba()? } else { r.rgb()? }),
        0x10 | 0x12 | 0x13 => {
            let matrix = r.matrix()?;
            r.align();
            let spread = r.ub(2)? as u8;
            let _interp = r.ub(2)?;
            let n = r.ub(4)?;
            let mut stops = Vec::new();
            for _ in 0..n {
                let ratio = r.u8()?;
                stops.push((ratio, if ver >= 3 { r.rgba()? } else { r.rgb()? }));
            }
            let focal = if t == 0x13 { r.i16()? as f32 / 256.0 } else { 0.0 };
            Fill::Gradient { kind: t, matrix, stops, spread, focal }
        }
        0x40..=0x43 => {
            let id = r.u16()?;
            let matrix = r.matrix()?;
            Fill::Bitmap { id, matrix, clipped: t & 1 != 0, smooth: t < 0x42 }
        }
        _ => return Err(format!("fill style type {t:#x}")),
    })
}

fn read_styles(r: &mut R, ver: u8) -> Res<(Vec<Fill>, Vec<LineStyle>)> {
    let mut n = r.u8()? as usize;
    if n == 0xFF && ver >= 2 {
        n = r.u16()? as usize;
    }
    let mut fills = Vec::with_capacity(n);
    for _ in 0..n {
        fills.push(read_fill(r, ver)?);
    }
    let mut n = r.u8()? as usize;
    if n == 0xFF {
        n = r.u16()? as usize;
    }
    let mut lines = Vec::with_capacity(n);
    for _ in 0..n {
        let width = r.u16()?;
        if ver >= 4 {
            // LINESTYLE2: caps/join/flags (16 bits), miter limit if join == 2, then colour or fill
            r.align();
            let _start_cap = r.ub(2)?;
            let join = r.ub(2)?;
            let has_fill = r.ub(1)? == 1;
            let _ = r.ub(11)?;
            if join == 2 {
                r.u16()?;
            }
            let color = if has_fill {
                match read_fill(r, ver)? {
                    Fill::Solid(c) => c,
                    _ => [128, 128, 128, 255],
                }
            } else {
                r.rgba()?
            };
            lines.push(LineStyle { width, color });
        } else {
            lines.push(LineStyle { width, color: if ver >= 3 { r.rgba()? } else { r.rgb()? } });
        }
    }
    Ok((fills, lines))
}

/// SHAPEWITHSTYLE (with_styles) or SHAPE (font glyphs: one implicit fill style).
fn read_shape(r: &mut R, ver: u8, with_styles: bool) -> Res<Vec<StyleGroup>> {
    let mut g = StyleGroup::default();
    if with_styles {
        let (f, l) = read_styles(r, ver)?;
        g.fills = f;
        g.lines = l;
    } else {
        g.fills = vec![Fill::Solid([255, 255, 255, 255])];
    }
    r.align();
    let mut nf = r.ub(4)?;
    let mut nl = r.ub(4)?;
    let mut groups = Vec::new();
    let (mut x, mut y) = (0i32, 0i32);
    let (mut f0, mut f1, mut ln) = (0u16, 0u16, 0u16);
    loop {
        if r.ub(1)? == 0 {
            let fl = r.ub(5)?;
            if fl == 0 {
                break;
            }
            if fl & 1 != 0 {
                let n = r.ub(5)?;
                x = r.sb(n)?;
                y = r.sb(n)?;
            }
            if fl & 2 != 0 {
                f0 = r.ub(nf)? as u16;
            }
            if fl & 4 != 0 {
                f1 = r.ub(nf)? as u16;
            }
            if fl & 8 != 0 {
                ln = r.ub(nl)? as u16;
            }
            if fl & 16 != 0 {
                groups.push(std::mem::take(&mut g));
                let (f, l) = read_styles(r, ver)?;
                g.fills = f;
                g.lines = l;
                r.align();
                nf = r.ub(4)?;
                nl = r.ub(4)?;
                f0 = 0;
                f1 = 0;
                ln = 0;
            }
        } else if r.ub(1)? == 1 {
            let n = r.ub(4)? + 2;
            let (dx, dy) = if r.ub(1)? == 1 {
                (r.sb(n)?, r.sb(n)?)
            } else if r.ub(1)? == 1 {
                (0, r.sb(n)?)
            } else {
                (r.sb(n)?, 0)
            };
            g.edges.push(Edge { from: (x, y), ctrl: None, to: (x + dx, y + dy), fill0: f0, fill1: f1, line: ln });
            x += dx;
            y += dy;
        } else {
            let n = r.ub(4)? + 2;
            let (cdx, cdy, adx, ady) = (r.sb(n)?, r.sb(n)?, r.sb(n)?, r.sb(n)?);
            let c = (x + cdx, y + cdy);
            let to = (c.0 + adx, c.1 + ady);
            g.edges.push(Edge { from: (x, y), ctrl: Some(c), to, fill0: f0, fill1: f1, line: ln });
            (x, y) = to;
        }
    }
    groups.push(g);
    Ok(groups)
}

fn skip_filters(r: &mut R) -> Res<u8> {
    let n = r.u8()?;
    for _ in 0..n {
        let id = r.u8()?;
        let len = match id {
            0 => 23,
            1 => 9,
            2 => 15,
            3 => 27,
            4 | 7 => {
                let k = r.u8()? as usize;
                k * 5 + 19
            }
            5 => {
                let (mx, my) = (r.u8()? as usize, r.u8()? as usize);
                8 + mx * my * 4 + 5
            }
            6 => 80,
            _ => return Err(format!("filter id {id}")),
        };
        r.bytes(len)?;
    }
    Ok(n)
}

impl Movie {
    pub fn parse(name: &str, gfx: &[u8]) -> Res<Movie> {
        if gfx.len() < 8 {
            return Err("movie shorter than header".into());
        }
        let sig = [gfx[0], gfx[1], gfx[2]];
        let version = gfx[3];
        let file_length = u32::from_le_bytes(gfx[4..8].try_into().unwrap());
        let mut body = match &sig {
            b"CFX" | b"CWS" => miniz_oxide::inflate::decompress_to_vec_zlib(&gfx[8..]).map_err(|e| format!("zlib: {e:?}"))?,
            b"GFX" | b"FWS" => gfx[8..].to_vec(),
            _ => return Err(format!("signature {:?}", String::from_utf8_lossy(&sig))),
        };
        let want = (file_length as usize).saturating_sub(8);
        if body.len() < want {
            return Err(format!("body {} < header length - 8 = {want}", body.len()));
        }
        body.truncate(want);
        let mut r = R::new(&body, 0);
        let frame_size = r.rect()?;
        let frame_rate = r.u16()? as f32 / 256.0;
        let frame_count = r.u16()?;
        let mut m = Movie {
            name: name.to_string(),
            signature: sig,
            version,
            file_length,
            frame_size,
            frame_rate,
            background: None,
            exporter_swf: None,
            chars: HashMap::new(),
            exports: HashMap::new(),
            imports: HashMap::new(),
            scaling_grids: HashMap::new(),
            timeline: Sprite::default(),
            tag_counts: BTreeMap::new(),
            skipped: BTreeMap::new(),
        };
        let start = r.o;
        let mut tl = m.read_timeline(&body, start, body.len())?;
        tl.frame_count = frame_count;
        m.timeline = tl;
        Ok(m)
    }

    fn read_timeline(&mut self, body: &[u8], o: usize, end: usize) -> Res<Sprite> {
        let mut sp = Sprite::default();
        let mut cur: Vec<FrameOp> = Vec::new();
        for (code, to, l) in tags(body, o, end)? {
            *self.tag_counts.entry(code).or_default() += 1;
            let tb = &body[..to + l];
            let mut r = R::new(tb, to);
            let ctx = |e: String| format!("tag {code} @{to:#x}: {e}");
            match code {
                0 => {}
                1 => sp.frames.push(std::mem::take(&mut cur)),
                2 | 22 | 32 | 83 => {
                    let ver = match code {
                        2 => 1,
                        22 => 2,
                        32 => 3,
                        _ => 4,
                    };
                    let id = r.u16().map_err(ctx)?;
                    let bounds = r.rect().map_err(ctx)?;
                    if ver == 4 {
                        r.rect().map_err(ctx)?;
                        r.u8().map_err(ctx)?;
                    }
                    let groups = read_shape(&mut r, ver, true).map_err(ctx)?;
                    self.chars.insert(id, Character::Shape(Shape { version: ver, bounds, groups }));
                }
                39 => {
                    let id = r.u16().map_err(ctx)?;
                    let n = r.u16().map_err(ctx)?;
                    let mut s = self.read_timeline(body, to + 4, to + l)?;
                    s.frame_count = n;
                    self.chars.insert(id, Character::Sprite(s));
                }
                4 => {
                    let id = r.u16().map_err(ctx)?;
                    let depth = r.u16().map_err(ctx)?;
                    let matrix = Some(r.matrix().map_err(ctx)?);
                    let cx = if r.o < to + l { Some(r.cxform(false).map_err(ctx)?) } else { None };
                    cur.push(FrameOp::Place(Place { depth, char_id: Some(id), matrix, cx, ..Default::default() }));
                }
                26 | 70 => {
                    let fl = r.u8().map_err(ctx)?;
                    let fl2 = if code == 70 { r.u8().map_err(ctx)? } else { 0 };
                    let mut p = Place { depth: r.u16().map_err(ctx)?, is_move: fl & 1 != 0, ..Default::default() };
                    if code == 70 && (fl2 & 0x08 != 0 || (fl2 & 0x10 != 0 && fl & 0x02 != 0)) {
                        p.class_name = Some(r.string().map_err(ctx)?);
                    }
                    if fl & 0x02 != 0 {
                        p.char_id = Some(r.u16().map_err(ctx)?);
                    }
                    if fl & 0x04 != 0 {
                        p.matrix = Some(r.matrix().map_err(ctx)?);
                    }
                    if fl & 0x08 != 0 {
                        p.cx = Some(r.cxform(true).map_err(ctx)?);
                    }
                    if fl & 0x10 != 0 {
                        p.ratio = Some(r.u16().map_err(ctx)?);
                    }
                    if fl & 0x20 != 0 {
                        p.name = Some(r.string().map_err(ctx)?);
                    }
                    if fl & 0x40 != 0 {
                        p.clip_depth = Some(r.u16().map_err(ctx)?);
                    }
                    if code == 70 {
                        if fl2 & 0x01 != 0 {
                            p.filters = skip_filters(&mut r).map_err(ctx)?;
                        }
                        if fl2 & 0x02 != 0 {
                            p.blend = Some(r.u8().map_err(ctx)?);
                        }
                        if fl2 & 0x04 != 0 {
                            r.u8().map_err(ctx)?;
                        }
                        if fl2 & 0x20 != 0 {
                            p.visible = Some(r.u8().map_err(ctx)? != 0);
                        }
                        if fl2 & 0x40 != 0 {
                            r.rgba().map_err(ctx)?;
                        }
                    }
                    // clip actions (AS2 onClipEvent) are not parsed: they come last
                    cur.push(FrameOp::Place(p));
                }
                5 => {
                    r.u16().map_err(ctx)?;
                    cur.push(FrameOp::Remove(r.u16().map_err(ctx)?));
                }
                28 => cur.push(FrameOp::Remove(r.u16().map_err(ctx)?)),
                43 => cur.push(FrameOp::Label(r.string().map_err(ctx)?)),
                9 => self.background = Some(r.rgb().map_err(ctx)?),
                1000 => {
                    let _ver = r.u16().map_err(ctx)?;
                    let _flags = r.u32().map_err(ctx)?;
                    let _fmt = r.u16().map_err(ctx)?;
                    let _prefix = r.pstring().map_err(ctx)?;
                    self.exporter_swf = Some(r.pstring().map_err(ctx)?);
                }
                1001 | 1009 => {
                    let id = if code == 1009 { r.u32().map_err(ctx)? } else { r.u16().map_err(ctx)? as u32 };
                    let format = r.u16().map_err(ctx)?;
                    let width = r.u16().map_err(ctx)?;
                    let height = r.u16().map_err(ctx)?;
                    let (export_name, file_name) = if code == 1009 {
                        (r.pstring().map_err(ctx)?, r.pstring().map_err(ctx)?)
                    } else {
                        let f = r.pstring().map_err(ctx)?;
                        (f.rsplit_once('.').map(|x| x.0.to_string()).unwrap_or(f.clone()), f)
                    };
                    let id = u16::try_from(id).map_err(|_| ctx(format!("external image id {id} > u16")))?;
                    self.chars.insert(id, Character::Image(ExternalImage { format, width, height, export_name, file_name }));
                }
                56 => {
                    let n = r.u16().map_err(ctx)?;
                    for _ in 0..n {
                        let id = r.u16().map_err(ctx)?;
                        let s = r.string().map_err(ctx)?;
                        self.exports.insert(s, id);
                    }
                }
                57 | 71 => {
                    let url = r.string().map_err(ctx)?;
                    if code == 71 {
                        r.u8().map_err(ctx)?;
                        r.u8().map_err(ctx)?;
                    }
                    let n = r.u16().map_err(ctx)?;
                    for _ in 0..n {
                        let id = r.u16().map_err(ctx)?;
                        let s = r.string().map_err(ctx)?;
                        self.imports.insert(id, (url.clone(), s));
                    }
                }
                48 | 75 => {
                    let id = r.u16().map_err(ctx)?;
                    let f = read_font(&mut r, code == 75).map_err(ctx)?;
                    self.chars.insert(id, Character::Font(f));
                }
                37 => {
                    let id = r.u16().map_err(ctx)?;
                    let e = read_edit(&mut r).map_err(ctx)?;
                    self.chars.insert(id, Character::EditText(e));
                }
                11 | 33 => {
                    let id = r.u16().map_err(ctx)?;
                    let t = read_text(&mut r, code == 33).map_err(ctx)?;
                    self.chars.insert(id, Character::Text(t));
                }
                78 => {
                    let id = r.u16().map_err(ctx)?;
                    self.scaling_grids.insert(id, r.rect().map_err(ctx)?);
                }
                12 | 59 => {
                    sp.actions += 1;
                    *self.skipped.entry(code).or_default() += 1;
                }
                _ => *self.skipped.entry(code).or_default() += 1,
            }
        }
        if !cur.is_empty() {
            sp.frames.push(cur);
        }
        Ok(sp)
    }
}

fn read_font(r: &mut R, font3: bool) -> Res<Font> {
    let flags = r.u8()?;
    let _lang = r.u8()?;
    let name = r.pstring()?;
    let n = r.u16()? as usize;
    let wide_offsets = flags & 0x08 != 0;
    let wide_codes = flags & 0x04 != 0;
    let em = if font3 { 20480.0 } else { 1024.0 };
    let mut f = Font { name, flags, glyphs: vec![], codes: vec![], advances: vec![], ascent: 0, descent: 0, leading: 0, em };
    if n == 0 {
        return Ok(f);
    }
    let base = r.o;
    let mut offs = Vec::with_capacity(n);
    for _ in 0..n {
        offs.push(if wide_offsets { r.u32()? as usize } else { r.u16()? as usize });
    }
    let code_off = if wide_offsets { r.u32()? as usize } else { r.u16()? as usize };
    for &o in &offs {
        let mut g = R::new(r.b, base + o);
        let groups = read_shape(&mut g, 1, false)?;
        f.glyphs.push(groups.into_iter().flat_map(|x| x.edges).collect());
    }
    r.o = base + code_off;
    r.align();
    for _ in 0..n {
        f.codes.push(if wide_codes { r.u16()? } else { r.u8()? as u16 });
    }
    if flags & 0x80 != 0 {
        f.ascent = r.u16()?;
        f.descent = r.u16()?;
        f.leading = r.i16()?;
        for _ in 0..n {
            f.advances.push(r.i16()?);
        }
        // bounds table + kerning follow; not needed for layout here
    }
    Ok(f)
}

fn read_edit(r: &mut R) -> Res<EditText> {
    let mut e = EditText { bounds: r.rect()?, ..Default::default() };
    e.flags = r.u8()?;
    e.flags2 = r.u8()?;
    if e.flags & 0x01 != 0 {
        e.font_id = Some(r.u16()?);
    }
    if e.flags2 & 0x80 != 0 {
        e.font_class = Some(r.string()?);
    }
    if e.flags & 0x01 != 0 || e.flags2 & 0x80 != 0 {
        e.height = r.u16()?;
    }
    if e.flags & 0x04 != 0 {
        e.color = Some(r.rgba()?);
    }
    if e.flags & 0x02 != 0 {
        e.max_length = Some(r.u16()?);
    }
    if e.flags2 & 0x20 != 0 {
        e.align = r.u8()?;
        e.left_margin = r.u16()?;
        e.right_margin = r.u16()?;
        e.indent = r.u16()?;
        e.leading = r.i16()?;
    }
    e.variable = r.string()?;
    if e.flags & 0x80 != 0 {
        e.initial_text = Some(r.string()?);
    }
    Ok(e)
}

fn read_text(r: &mut R, alpha: bool) -> Res<StaticText> {
    let bounds = r.rect()?;
    let matrix = r.matrix()?;
    let gbits = r.u8()? as u32;
    let abits = r.u8()? as u32;
    let mut records = Vec::new();
    let (mut font_id, mut color, mut x, mut y, mut height) = (None, [255u8, 255, 255, 255], 0i16, 0i16, 0u16);
    loop {
        let fl = r.u8()?;
        if fl == 0 {
            break;
        }
        if fl & 0x08 != 0 {
            font_id = Some(r.u16()?);
        }
        if fl & 0x04 != 0 {
            color = if alpha { r.rgba()? } else { r.rgb()? };
        }
        if fl & 0x01 != 0 {
            x = r.i16()?;
        }
        if fl & 0x02 != 0 {
            y = r.i16()?;
        }
        if fl & 0x08 != 0 {
            height = r.u16()?;
        }
        let n = r.u8()?;
        let mut glyphs = Vec::with_capacity(n as usize);
        for _ in 0..n {
            glyphs.push((r.ub(gbits)?, r.sb(abits)?));
        }
        r.align();
        let adv: i32 = glyphs.iter().map(|g| g.1).sum();
        records.push(TextRecord { font_id, color, x, y, height, glyphs });
        x = x.wrapping_add(adv as i16);
    }
    Ok(StaticText { bounds, matrix, records })
}

// ------------------------------------------------------------------ tessellation

type P = [f64; 2];

/// Flatten an edge to a polyline (start and end included). Curves: segment count from the
/// second difference, tolerance ~0.5 px (10 twips) [port choice].
pub fn flatten(e: &Edge, out: &mut Vec<P>) {
    let p0 = [e.from.0 as f64, e.from.1 as f64];
    let p1 = [e.to.0 as f64, e.to.1 as f64];
    out.push(p0);
    if let Some(c) = e.ctrl {
        let c = [c.0 as f64, c.1 as f64];
        let dd = (p0[0] - 2.0 * c[0] + p1[0]).abs() + (p0[1] - 2.0 * c[1] + p1[1]).abs();
        let n = ((dd / 10.0).sqrt().ceil() as usize).clamp(1, 64);
        for i in 1..n {
            let t = i as f64 / n as f64;
            let u = 1.0 - t;
            out.push([u * u * p0[0] + 2.0 * u * t * c[0] + t * t * p1[0], u * u * p0[1] + 2.0 * u * t * c[1] + t * t * p1[1]]);
        }
    }
    out.push(p1);
}

/// Oriented segments bounding fill style `style` (1-based), with the fill on the right:
/// fill1 edges forward, fill0 edges reversed (edges with the style on both sides cancel).
pub fn fill_segments(edges: &[Edge], style: u16) -> Vec<(P, P)> {
    let mut segs = Vec::new();
    let mut pts = Vec::new();
    for e in edges {
        if e.fill0 == e.fill1 || (e.fill0 != style && e.fill1 != style) {
            continue;
        }
        pts.clear();
        flatten(e, &mut pts);
        for w in pts.windows(2) {
            if e.fill1 == style {
                segs.push((w[0], w[1]));
            }
            if e.fill0 == style {
                segs.push((w[1], w[0]));
            }
        }
    }
    segs
}

/// Non-zero winding fill of oriented segments by horizontal trapezoid decomposition: band
/// breaks at every vertex and segment crossing, spans with winding != 0 become two triangles.
/// Returns a triangle list. Robust for self-intersecting input; O(n^2) crossing search (UI
/// shapes and glyphs are small; above 4000 segments crossings are not searched).
pub fn tessellate(segs: &[(P, P)]) -> Vec<P> {
    let segs: Vec<(P, P)> = segs.iter().copied().filter(|(a, b)| a[1] != b[1] && a.iter().chain(b.iter()).all(|v| v.is_finite())).collect();
    if segs.is_empty() {
        return Vec::new();
    }
    let mut ys: Vec<f64> = segs.iter().flat_map(|(a, b)| [a[1], b[1]]).collect();
    let n = segs.len();
    if n <= 4000 {
        for i in 0..n {
            let (a, b) = segs[i];
            for &(c, d) in &segs[i + 1..] {
                if a[1].max(b[1]) < c[1].min(d[1]) || c[1].max(d[1]) < a[1].min(b[1]) {
                    continue;
                }
                let den = (b[0] - a[0]) * (d[1] - c[1]) - (b[1] - a[1]) * (d[0] - c[0]);
                if den == 0.0 {
                    continue;
                }
                let t = ((c[0] - a[0]) * (d[1] - c[1]) - (c[1] - a[1]) * (d[0] - c[0])) / den;
                let u = ((c[0] - a[0]) * (b[1] - a[1]) - (c[1] - a[1]) * (b[0] - a[0])) / den;
                if t > 0.0 && t < 1.0 && u > 0.0 && u < 1.0 {
                    ys.push(a[1] + t * (b[1] - a[1]));
                }
            }
        }
    }
    ys.sort_by(|a, b| a.total_cmp(b));
    ys.dedup_by(|a, b| (*a - *b).abs() < 1e-9);
    let xat = |(a, b): &(P, P), y: f64| a[0] + (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]);
    let mut tris = Vec::new();
    let mut act: Vec<(f64, f64, f64, i32)> = Vec::new();
    for k in 0..ys.len().saturating_sub(1) {
        let (y0, y1) = (ys[k], ys[k + 1]);
        if y1 - y0 < 1e-6 {
            continue;
        }
        let ym = 0.5 * (y0 + y1);
        act.clear();
        for s in &segs {
            let (a, b) = s;
            if a[1].min(b[1]) <= ym && ym <= a[1].max(b[1]) {
                act.push((xat(s, ym), xat(s, y0), xat(s, y1), if b[1] > a[1] { 1 } else { -1 }));
            }
        }
        act.sort_by(|p, q| p.0.total_cmp(&q.0));
        let mut w = 0;
        for i in 0..act.len().saturating_sub(1) {
            w += act[i].3;
            if w != 0 {
                let (l, r) = (act[i], act[i + 1]);
                tris.extend_from_slice(&[[l.1, y0], [r.1, y0], [r.2, y1], [l.1, y0], [r.2, y1], [l.2, y1]]);
            }
        }
    }
    tris
}

/// Stroke line style `line` (1-based) as quads per flattened segment, square-extended by half
/// the width so joins close [I: SWF draws round caps/joins by default].
pub fn stroke(edges: &[Edge], line: u16, width: f64) -> Vec<P> {
    let hw = width.max(1.0) * 0.5;
    let mut tris = Vec::new();
    let mut pts = Vec::new();
    for e in edges.iter().filter(|e| e.line == line) {
        pts.clear();
        flatten(e, &mut pts);
        for w in pts.windows(2) {
            let (a, b) = (w[0], w[1]);
            let (dx, dy) = (b[0] - a[0], b[1] - a[1]);
            let len = (dx * dx + dy * dy).sqrt();
            if len == 0.0 {
                continue;
            }
            let (ux, uy) = (dx / len * hw, dy / len * hw);
            let (nx, ny) = (-uy, ux);
            let p = [a[0] - nx - ux, a[1] - ny - uy];
            let q = [a[0] + nx - ux, a[1] + ny - uy];
            let r = [b[0] + nx + ux, b[1] + ny + uy];
            let s = [b[0] - nx + ux, b[1] - ny + uy];
            tris.extend_from_slice(&[p, q, r, p, r, s]);
        }
    }
    tris
}

// ------------------------------------------------------------------ library + static render

/// What a draw item is painted with. Colours are sRGB 0..1 with straight alpha, colour
/// transform already applied (bitmaps: `tint` = multiply terms; add terms dropped).
#[derive(Debug, Clone)]
pub enum Paint {
    Solid([f32; 4]),
    /// external image by texture name; `uvs` index the authored `width` x `height` texel space
    /// normalised to 0..1
    /// `flat`: the colour transform zeroes the rgb multipliers, so the colour is the add term
    /// alone (`tint` rgb) and the texture only supplies alpha [N SWF cxform: c * 0 + add];
    /// e.g. Hud `mc_HealthBar/mc_fill` = HUD_MeterFill (yellow) with add (177, 35, 21) = red.
    Bitmap { image: String, width: u16, height: u16, tint: [f32; 4], repeat: bool, smooth: bool, flat: bool },
    /// 256-entry colour ramp (colour transform applied); `uvs` give (t, 0.5) for linear and a
    /// 0..1 square position for radial (t = 2 * distance from the centre)
    Gradient { ramp: Vec<[u8; 4]>, radial: bool },
}

#[derive(Debug, Clone)]
pub struct DrawItem {
    /// triangle list in stage pixels (y down)
    pub verts: Vec<[f32; 2]>,
    /// per-vertex uv (empty for Solid)
    pub uvs: Vec<[f32; 2]>,
    pub paint: Paint,
    /// SWF blend mode of the nearest placement that set one (0 normal, 8 add, 4 screen, ...)
    pub blend: u8,
}

#[derive(Debug, Clone)]
pub enum FrameSel {
    Index(usize),
    /// the first frame of the label
    Label(String),
    /// the last frame of the label's segment (settled state)
    LabelEnd(String),
}

/// Static-render inputs that stand in for what ActionScript would set at runtime.
#[derive(Debug, Clone, Default)]
pub struct Overrides {
    /// instance name -> text (plain; the field's HTML style is kept)
    pub text: HashMap<String, String>,
    /// instance name -> frame of that sprite
    pub frames: HashMap<String, FrameSel>,
    /// instance names not drawn
    pub hide: Vec<String>,
}

#[derive(Debug, Clone, Copy)]
pub enum Symbol<'a> {
    /// the movie's root timeline
    Root,
    /// an ExportAssets name
    Export(&'a str),
    Id(u16),
    /// the character of the first placement with this instance name
    Instance(&'a str),
}

#[derive(Debug, Default)]
pub struct Library {
    /// key = lower-case screen name
    pub movies: HashMap<String, Movie>,
    /// UILocalization strings by key hash (`localization`); used for `$KEY` texts
    pub strings: HashMap<u32, String>,
}

#[derive(Debug, Default, Clone)]
pub struct RenderStats {
    pub missing_chars: u32,
    pub missing_images: u32,
    pub missing_glyphs: u32,
    pub masks: u32,
}

struct Ctx<'a> {
    lib: &'a Library,
    ov: &'a Overrides,
    out: Vec<DrawItem>,
    stats: RenderStats,
}

fn movie_key(url: &str) -> String {
    let base = url.rsplit(['/', '\\']).next().unwrap_or(url).to_ascii_lowercase();
    base.strip_suffix(".swf").or_else(|| base.strip_suffix(".gfx")).unwrap_or(&base).to_string()
}

fn frame_index(s: &Sprite, f: &FrameSel) -> usize {
    match f {
        FrameSel::Index(i) => *i,
        FrameSel::Label(l) => s.label(l).unwrap_or(0),
        FrameSel::LabelEnd(l) => s.label_end(l).unwrap_or(0),
    }
}

/// Display list after frame `upto` (placements accumulated from frame 0), sorted by depth.
pub fn display_list(s: &Sprite, upto: usize) -> Vec<Place> {
    let mut dl: BTreeMap<u16, Place> = BTreeMap::new();
    for f in s.frames.iter().take(upto + 1) {
        for op in f {
            match op {
                FrameOp::Remove(d) => {
                    dl.remove(d);
                }
                FrameOp::Place(p) => {
                    if p.is_move {
                        if let Some(q) = dl.get_mut(&p.depth) {
                            if p.char_id.is_some() {
                                q.char_id = p.char_id;
                            }
                            if p.matrix.is_some() {
                                q.matrix = p.matrix;
                            }
                            if p.cx.is_some() {
                                q.cx = p.cx;
                            }
                            if p.ratio.is_some() {
                                q.ratio = p.ratio;
                            }
                            if p.name.is_some() {
                                q.name = p.name.clone();
                            }
                            if p.clip_depth.is_some() {
                                q.clip_depth = p.clip_depth;
                            }
                            if p.blend.is_some() {
                                q.blend = p.blend;
                            }
                            if p.visible.is_some() {
                                q.visible = p.visible;
                            }
                            continue;
                        }
                    }
                    if p.char_id.is_some() {
                        dl.insert(p.depth, p.clone());
                    }
                }
                FrameOp::Label(_) => {}
            }
        }
    }
    dl.into_values().collect()
}

/// Minimal Flash-HTML reading: plain text (with line breaks) plus the first face / size /
/// color / align attributes.
#[derive(Debug, Clone, Default)]
pub struct HtmlText {
    pub text: String,
    pub face: Option<String>,
    pub size: Option<f32>,
    pub color: Option<[u8; 4]>,
    pub align: Option<u8>,
}

fn attr(tag: &str, name: &str) -> Option<String> {
    let key = format!(" {name}=\"");
    let i = tag.find(&key)? + key.len();
    let j = tag[i..].find('"')? + i;
    Some(tag[i..j].to_string())
}

pub fn parse_html(s: &str) -> HtmlText {
    let mut h = HtmlText::default();
    let mut rest = s;
    while let Some(i) = rest.find('<') {
        h.text.push_str(&rest[..i]);
        let Some(j) = rest[i..].find('>') else {
            rest = &rest[i..];
            break;
        };
        let tag = &rest[i + 1..i + j];
        let lower = tag.to_ascii_lowercase();
        if lower.starts_with("br") || (lower.starts_with("/p") && !h.text.is_empty()) {
            h.text.push('\n');
        } else if lower.starts_with("font") {
            if h.face.is_none() {
                h.face = attr(tag, "face");
            }
            if h.size.is_none() {
                h.size = attr(tag, "size").and_then(|v| v.parse().ok());
            }
            if h.color.is_none() {
                h.color = attr(tag, "color").and_then(|v| {
                    let v = v.trim_start_matches('#');
                    let n = u32::from_str_radix(v, 16).ok()?;
                    Some([(n >> 16) as u8, (n >> 8) as u8, n as u8, 255])
                });
            }
        } else if lower.starts_with("p") && h.align.is_none() {
            h.align = attr(tag, "align").map(|a| match a.to_ascii_lowercase().as_str() {
                "right" => 1,
                "center" => 2,
                "justify" => 3,
                _ => 0,
            });
        }
        rest = &rest[i + j + 1..];
    }
    h.text.push_str(rest);
    h.text = h.text.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&apos;", "'").replace("&nbsp;", " ").replace("&amp;", "&");
    while h.text.ends_with('\n') {
        h.text.pop();
    }
    h
}

impl Library {
    pub fn new() -> Self {
        Library::default()
    }

    /// Parse every UIScreen chunk of a chunk stream; the first movie of a name wins. Returns
    /// (added names, errors).
    pub fn add_stream(&mut self, stream: &[u8]) -> (Vec<String>, Vec<String>) {
        let (mut added, mut errs) = (vec![], vec![]);
        let cs = match crate::chunk::walk(stream) {
            Ok(c) => c,
            Err(e) => return (added, vec![format!("chunk walk: {e:?}")]),
        };
        for c in &cs {
            match screen(c) {
                None => {}
                Some(Err(e)) => errs.push(e),
                Some(Ok(s)) => {
                    let key = s.name.to_ascii_lowercase();
                    if self.movies.contains_key(&key) {
                        continue;
                    }
                    match Movie::parse(&s.name, s.gfx) {
                        Ok(m) => {
                            self.movies.insert(key, m);
                            added.push(s.name.clone());
                        }
                        Err(e) => errs.push(format!("{}: {e}", s.name)),
                    }
                }
            }
        }
        (added, errs)
    }

    pub fn movie(&self, name: &str) -> Option<&Movie> {
        self.movies.get(&movie_key(name))
    }

    /// Follow ImportAssets to the defining movie.
    pub fn resolve<'a>(&'a self, mv: &'a Movie, id: u16) -> Option<(&'a Movie, &'a Character)> {
        let (mut mv, mut id) = (mv, id);
        for _ in 0..6 {
            if let Some(c) = mv.chars.get(&id) {
                return Some((mv, c));
            }
            let (url, name) = mv.imports.get(&id)?;
            let other = self.movies.get(&movie_key(url))?;
            id = *other.exports.get(name)?;
            mv = other;
        }
        None
    }

    /// A font with this name that has a glyph for `ch` (fallback across movies).
    fn font_with(&self, name: &str, ch: char) -> Option<&Font> {
        let mut keys: Vec<&String> = self.movies.keys().collect();
        keys.sort();
        keys.into_iter().find_map(|k| {
            self.movies[k].chars.values().find_map(|c| match c {
                Character::Font(f) if f.name.eq_ignore_ascii_case(name) && f.glyph(ch).is_some() => Some(f),
                _ => None,
            })
        })
    }

    /// Draw items for a symbol of a movie at a frame, placed by `m` (twips -> stage twips).
    pub fn render(&self, movie: &str, sym: Symbol, frame: FrameSel, m: Matrix, cx: CxForm, ov: &Overrides) -> Result<(Vec<DrawItem>, RenderStats), String> {
        let mv = self.movie(movie).ok_or_else(|| format!("movie {movie} not loaded"))?;
        let mut ctx = Ctx { lib: self, ov, out: Vec::new(), stats: RenderStats::default() };
        match sym {
            Symbol::Root => {
                let f = frame_index(&mv.timeline, &frame);
                ctx.timeline(mv, &mv.timeline, f, &m, &cx, 0, None, 0);
            }
            _ => {
                let id = match sym {
                    Symbol::Export(n) => *mv.exports.get(n).ok_or_else(|| format!("{movie}: no export {n}"))?,
                    Symbol::Instance(n) => mv.placed(n).ok_or_else(|| format!("{movie}: no instance {n}"))?,
                    Symbol::Id(i) => i,
                    Symbol::Root => unreachable!(),
                };
                ctx.character(mv, id, Some(frame), None, &m, &cx, 0, None, 0);
            }
        }
        Ok((ctx.out, ctx.stats))
    }
}

fn to_px(m: &Matrix, p: &[f64; 2]) -> [f32; 2] {
    let (x, y) = m.apply(p[0] as f32, p[1] as f32);
    [x / TWIPS, y / TWIPS]
}

/// Clip a triangle list (with optional uvs) to an axis-aligned rect (Sutherland-Hodgman, fan
/// re-triangulation; uvs interpolated linearly, exact for affine mappings).
fn clip_tris(verts: &[[f32; 2]], uvs: &[[f32; 2]], r: &Rect) -> (Vec<[f32; 2]>, Vec<[f32; 2]>) {
    let has_uv = !uvs.is_empty();
    let (mut ov, mut ou) = (Vec::new(), Vec::new());
    for t in 0..verts.len() / 3 {
        let mut poly: Vec<([f32; 2], [f32; 2])> = (0..3).map(|k| (verts[t * 3 + k], if has_uv { uvs[t * 3 + k] } else { [0.0; 2] })).collect();
        // (axis, bound, keep-greater)
        for (axis, bound, greater) in [(0usize, r.x0, true), (0, r.x1, false), (1, r.y0, true), (1, r.y1, false)] {
            if poly.is_empty() {
                break;
            }
            let inside = |p: &[f32; 2]| if greater { p[axis] >= bound } else { p[axis] <= bound };
            let mut next = Vec::with_capacity(poly.len() + 2);
            for i in 0..poly.len() {
                let (a, b) = (poly[i], poly[(i + 1) % poly.len()]);
                let (ia, ib) = (inside(&a.0), inside(&b.0));
                if ia {
                    next.push(a);
                }
                if ia != ib {
                    let t = (bound - a.0[axis]) / (b.0[axis] - a.0[axis]);
                    let lerp = |p: [f32; 2], q: [f32; 2]| [p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t];
                    next.push((lerp(a.0, b.0), lerp(a.1, b.1)));
                }
            }
            poly = next;
        }
        for i in 1..poly.len().saturating_sub(1) {
            for k in [0, i, i + 1] {
                ov.push(poly[k].0);
                if has_uv {
                    ou.push(poly[k].1);
                }
            }
        }
    }
    (ov, ou)
}

/// Clip a convex polygon of (position, uv) vertices to a convex `window` of either winding
/// (Sutherland-Hodgman; uvs interpolated linearly). Empty when they do not overlap.
pub fn clip_convex(poly: &[([f32; 2], [f32; 2])], window: &[[f32; 2]]) -> Vec<([f32; 2], [f32; 2])> {
    let n = window.len();
    if n < 3 {
        return Vec::new();
    }
    // window orientation (shoelace sign)
    let area: f32 = (0..n).map(|i| window[i][0] * window[(i + 1) % n][1] - window[(i + 1) % n][0] * window[i][1]).sum();
    if area.abs() < 1e-9 {
        return Vec::new();
    }
    let s = area.signum();
    let mut out: Vec<([f32; 2], [f32; 2])> = poly.to_vec();
    for i in 0..n {
        if out.is_empty() {
            break;
        }
        let (a, b) = (window[i], window[(i + 1) % n]);
        let side = |p: &[f32; 2]| ((b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])) * s;
        let mut next = Vec::with_capacity(out.len() + 2);
        for k in 0..out.len() {
            let (p, q) = (out[k], out[(k + 1) % out.len()]);
            let (dp, dq) = (side(&p.0), side(&q.0));
            if dp >= 0.0 {
                next.push(p);
            }
            if (dp >= 0.0) != (dq >= 0.0) {
                let t = dp / (dp - dq);
                let lerp = |u: [f32; 2], v: [f32; 2]| [u[0] + (v[0] - u[0]) * t, u[1] + (v[1] - u[1]) * t];
                next.push((lerp(p.0, q.0), lerp(p.1, q.1)));
            }
        }
        out = next;
    }
    out
}

/// Clip a triangle list to a mask given as a triangle list: each item triangle against each
/// mask triangle (convex clip, fan re-triangulation). Exact for non-overlapping mask
/// triangles (one fill of a shape); overlapping mask fills draw the overlap twice.
fn clip_to_mask(verts: &[[f32; 2]], uvs: &[[f32; 2]], mask: &[[f32; 2]]) -> (Vec<[f32; 2]>, Vec<[f32; 2]>) {
    let has_uv = !uvs.is_empty();
    let (mut ov, mut ou) = (Vec::new(), Vec::new());
    let bbox = |t: &[[f32; 2]]| {
        let mut r = Rect::empty();
        for p in t {
            r.add(p[0], p[1]);
        }
        r
    };
    for t in 0..verts.len() / 3 {
        let tri: Vec<([f32; 2], [f32; 2])> = (0..3).map(|k| (verts[t * 3 + k], if has_uv { uvs[t * 3 + k] } else { [0.0; 2] })).collect();
        let tb = bbox(&verts[t * 3..t * 3 + 3]);
        for m in mask.chunks_exact(3) {
            if tb.intersect(&bbox(m)).is_empty() {
                continue;
            }
            let poly = clip_convex(&tri, m);
            for i in 1..poly.len().saturating_sub(1) {
                for k in [0, i, i + 1] {
                    ov.push(poly[k].0);
                    if has_uv {
                        ou.push(poly[k].1);
                    }
                }
            }
        }
    }
    (ov, ou)
}

/// Active clip of an item: the intersection of the enclosing mask layers' bounding boxes (fast
/// reject) plus each mask's triangles (stage px) [N SWF clip layers: the mask's shape].
#[derive(Debug, Clone)]
struct Clip {
    rect: Rect,
    masks: Vec<std::rc::Rc<Vec<[f32; 2]>>>,
}

impl<'a> Ctx<'a> {
    fn push(&mut self, mut item: DrawItem, clip: Option<&Clip>) {
        if let Some(c) = clip {
            let (mut v, mut u) = clip_tris(&item.verts, &item.uvs, &c.rect);
            for m in &c.masks {
                if v.is_empty() {
                    break;
                }
                (v, u) = clip_to_mask(&v, &u, m);
            }
            item.verts = v;
            item.uvs = u;
        }
        if !item.verts.is_empty() {
            self.out.push(item);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn character(&mut self, mv: &'a Movie, id: u16, frame: Option<FrameSel>, name: Option<&str>, m: &Matrix, cx: &CxForm, blend: u8, clip: Option<Clip>, depth: u32) {
        if depth > 32 {
            return;
        }
        let Some((cmv, ch)) = self.lib.resolve(mv, id) else {
            self.stats.missing_chars += 1;
            return;
        };
        match ch {
            Character::Shape(s) => self.shape(cmv, s, m, cx, blend, clip.as_ref()),
            Character::Sprite(s) => {
                let sel = name.and_then(|n| self.ov.frames.get(n)).cloned().or(frame);
                let f = sel.map(|f| frame_index(s, &f)).unwrap_or(0);
                self.timeline(cmv, s, f, m, cx, blend, clip, depth + 1);
            }
            Character::EditText(e) => self.edit_text(cmv, e, name, m, cx, blend, clip.as_ref()),
            Character::Text(t) => self.static_text(cmv, t, m, cx, blend, clip.as_ref()),
            Character::Font(_) | Character::Image(_) => {}
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn timeline(&mut self, mv: &'a Movie, s: &'a Sprite, frame: usize, m: &Matrix, cx: &CxForm, blend: u8, clip: Option<Clip>, depth: u32) {
        let dl = display_list(s, frame);
        // active clip layers: (clip depth, stage rect, mask triangles)
        let mut masks: Vec<(u16, Rect, std::rc::Rc<Vec<[f32; 2]>>)> = Vec::new();
        for p in &dl {
            masks.retain(|(cd, _, _)| *cd >= p.depth);
            let Some(id) = p.char_id else { continue };
            let pm = m.mul(&p.matrix.unwrap_or(Matrix::IDENTITY));
            if let Some(cd) = p.clip_depth {
                // mask: its triangles (exact shape) and their bounding box
                let saved = std::mem::take(&mut self.out);
                self.character(mv, id, None, p.name.as_deref(), &pm, &CxForm::IDENTITY, 0, None, depth);
                let mask_items = std::mem::replace(&mut self.out, saved);
                let mut r = Rect::empty();
                let mut tris: Vec<[f32; 2]> = Vec::new();
                for it in &mask_items {
                    for v in &it.verts {
                        r.add(v[0], v[1]);
                    }
                    tris.extend_from_slice(&it.verts[..it.verts.len() / 3 * 3]);
                }
                self.stats.masks += 1;
                masks.push((cd, r, std::rc::Rc::new(tris)));
                continue;
            }
            if p.visible == Some(false) || p.name.as_ref().is_some_and(|n| self.ov.hide.iter().any(|h| h == n)) {
                continue;
            }
            let pcx = cx.then(&p.cx.unwrap_or(CxForm::IDENTITY));
            if pcx.invisible() {
                continue;
            }
            let pb = match p.blend {
                Some(b) if b > 1 => b,
                _ => blend,
            };
            let mut c = clip.clone();
            for (_, r, t) in &masks {
                c = Some(match c {
                    Some(mut x) => {
                        x.rect = x.rect.intersect(r);
                        x.masks.push(t.clone());
                        x
                    }
                    None => Clip { rect: *r, masks: vec![t.clone()] },
                });
            }
            self.character(mv, id, None, p.name.as_deref(), &pm, &pcx, pb, c, depth);
        }
    }

    fn shape(&mut self, mv: &'a Movie, s: &Shape, m: &Matrix, cx: &CxForm, blend: u8, clip: Option<&Clip>) {
        for g in &s.groups {
            for (i, f) in g.fills.iter().enumerate() {
                let tris = tessellate(&fill_segments(&g.edges, i as u16 + 1));
                if tris.is_empty() {
                    continue;
                }
                let verts: Vec<[f32; 2]> = tris.iter().map(|p| to_px(m, p)).collect();
                let item = match f {
                    Fill::Solid(c) => DrawItem { verts, uvs: vec![], paint: Paint::Solid(cx.apply(*c)), blend },
                    Fill::Bitmap { id, matrix, clipped, smooth } => {
                        if *id == 0xFFFF {
                            continue;
                        }
                        let img = match self.lib.resolve(mv, *id) {
                            Some((_, Character::Image(img))) => img,
                            _ => {
                                self.stats.missing_images += 1;
                                continue;
                            }
                        };
                        let Some(inv) = matrix.inverse() else { continue };
                        let (w, h) = (img.width.max(1) as f32, img.height.max(1) as f32);
                        let uvs = tris
                            .iter()
                            .map(|p| {
                                let (u, v) = inv.apply(p[0] as f32, p[1] as f32);
                                [u / w, v / h]
                            })
                            .collect();
                        let flat = cx.mul[..3].iter().all(|m| m.abs() < 1.0 / 256.0);
                        let tint = if flat {
                            [(cx.add[0] / 255.0).clamp(0.0, 1.0), (cx.add[1] / 255.0).clamp(0.0, 1.0), (cx.add[2] / 255.0).clamp(0.0, 1.0), cx.mul[3].clamp(0.0, 1.0)]
                        } else {
                            [cx.mul[0].clamp(0.0, 1.0), cx.mul[1].clamp(0.0, 1.0), cx.mul[2].clamp(0.0, 1.0), cx.mul[3].clamp(0.0, 1.0)]
                        };
                        DrawItem {
                            verts,
                            uvs,
                            paint: Paint::Bitmap { image: img.export_name.clone(), width: img.width, height: img.height, tint, repeat: !*clipped, smooth: *smooth, flat },
                            blend,
                        }
                    }
                    Fill::Gradient { kind, matrix, stops, .. } => {
                        let Some(inv) = matrix.inverse() else { continue };
                        let radial = *kind != 0x10;
                        let uvs = tris
                            .iter()
                            .map(|p| {
                                let (gx, gy) = inv.apply(p[0] as f32, p[1] as f32);
                                if radial { [gx / 32768.0 + 0.5, gy / 32768.0 + 0.5] } else { [(gx + 16384.0) / 32768.0, 0.5] }
                            })
                            .collect();
                        DrawItem { verts, uvs, paint: Paint::Gradient { ramp: ramp(stops, cx), radial }, blend }
                    }
                };
                self.push(item, clip);
            }
            for (i, l) in g.lines.iter().enumerate() {
                // keep hairlines >= 1 px after the placement scale
                let scale = (m.a * m.d - m.b * m.c).abs().sqrt().max(1e-6) as f64;
                let w = (l.width as f64).max(TWIPS as f64 / scale);
                let tris = stroke(&g.edges, i as u16 + 1, w);
                if tris.is_empty() {
                    continue;
                }
                let verts = tris.iter().map(|p| to_px(m, p)).collect();
                self.push(DrawItem { verts, uvs: vec![], paint: Paint::Solid(cx.apply(l.color)), blend }, clip);
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn glyph_run(&mut self, font: &'a Font, text: &str, x: f32, y: f32, height: f32, m: &Matrix, verts: &mut Vec<[f32; 2]>) -> f32 {
        let mut x = x;
        for ch in text.chars() {
            let (f, gi) = match font.glyph(ch) {
                Some(g) => (font, g),
                None => match self.lib.font_with(&font.name, ch).and_then(|f| f.glyph(ch).map(|g| (f, g))) {
                    Some(fg) => fg,
                    None => {
                        if ch != ' ' {
                            self.stats.missing_glyphs += 1;
                        }
                        x += height * 0.3;
                        continue;
                    }
                },
            };
            let sc = height / f.em;
            let gm = m.mul(&Matrix { a: sc, d: sc, tx: x, ty: y, ..Matrix::IDENTITY });
            for p in tessellate(&fill_segments(&f.glyphs[gi], 1)) {
                verts.push(to_px(&gm, &p));
            }
            x += if f.has_layout() && gi < f.advances.len() { f.advances[gi] as f32 * sc } else { height * 0.6 };
        }
        x
    }

    fn measure(&self, font: &Font, text: &str, height: f32) -> f32 {
        text.chars()
            .map(|ch| {
                let f = font.glyph(ch).map(|g| (font, g)).or_else(|| self.lib.font_with(&font.name, ch).and_then(|f| f.glyph(ch).map(|g| (f, g))));
                match f {
                    Some((f, g)) if f.has_layout() && g < f.advances.len() => f.advances[g] as f32 * height / f.em,
                    Some(_) => height * 0.6,
                    None => height * 0.3,
                }
            })
            .sum()
    }

    #[allow(clippy::too_many_arguments)]
    fn edit_text(&mut self, mv: &'a Movie, e: &EditText, name: Option<&str>, m: &Matrix, cx: &CxForm, blend: u8, clip: Option<&Clip>) {
        let override_text = name.and_then(|n| self.ov.text.get(n));
        let src = e.initial_text.clone().unwrap_or_default();
        let (mut text, mut height, mut color, mut align) = (src.clone(), e.height as f32, e.color.unwrap_or([0, 0, 0, 255]), e.align);
        if e.html() {
            let h = parse_html(&src);
            text = h.text;
            if let Some(s) = h.size {
                height = s * TWIPS;
            }
            if let Some(c) = h.color {
                color = [c[0], c[1], c[2], e.color.map(|x| x[3]).unwrap_or(255)];
            }
            if let Some(a) = h.align {
                align = a;
            }
        }
        if let Some(t) = override_text {
            text = t.clone();
        }
        // [N] `$KEY` texts are UILocalization keys (e.g. `$SAVELOAD_AUTO_SAVE_SLOT`); resolved
        // when the Library has the string tables (`Library::strings`, menus branch)
        if let Some(k) = text.strip_prefix('$') {
            if let Some(s) = self.lib.strings.get(&crate::hash::hash32_upper(k.trim())) {
                text = s.clone();
            }
        }
        if text.is_empty() {
            return;
        }
        let Some(font) = e.font_id.and_then(|id| match self.lib.resolve(mv, id) {
            Some((_, Character::Font(f))) => Some(f),
            _ => None,
        }) else {
            self.stats.missing_chars += 1;
            return;
        };
        let sc = height / font.em;
        let ascent = if font.has_layout() && font.ascent > 0 { font.ascent as f32 * sc } else { height * 0.8 };
        let descent = if font.has_layout() { font.descent as f32 * sc } else { height * 0.2 };
        let line_h = ascent + descent + e.leading as f32;
        let gutter = 2.0 * TWIPS;
        let width = e.bounds.x1 - e.bounds.x0 - 2.0 * gutter - e.left_margin as f32 - e.right_margin as f32;
        // lines: explicit breaks, then greedy word wrap when the field wraps
        let mut lines: Vec<String> = Vec::new();
        for para in text.split(['\n', '\r']) {
            if !e.word_wrap() {
                lines.push(para.to_string());
                continue;
            }
            let mut cur = String::new();
            for word in para.split(' ') {
                let cand = if cur.is_empty() { word.to_string() } else { format!("{cur} {word}") };
                if !cur.is_empty() && self.measure(font, &cand, height) > width {
                    lines.push(std::mem::take(&mut cur));
                    cur = word.to_string();
                } else {
                    cur = cand;
                }
            }
            lines.push(cur);
        }
        let mut verts = Vec::new();
        let mut y = e.bounds.y0 + gutter + ascent;
        for line in &lines {
            let w = self.measure(font, line, height);
            let left = e.bounds.x0 + gutter + e.left_margin as f32;
            let x = match align {
                1 => e.bounds.x1 - gutter - e.right_margin as f32 - w,
                2 => left + (width - w) * 0.5,
                _ => left,
            };
            self.glyph_run(font, line, x, y, height, m, &mut verts);
            y += line_h;
        }
        if !verts.is_empty() {
            self.push(DrawItem { verts, uvs: vec![], paint: Paint::Solid(cx.apply(color)), blend }, clip);
        }
    }

    fn static_text(&mut self, mv: &'a Movie, t: &StaticText, m: &Matrix, cx: &CxForm, blend: u8, clip: Option<&Clip>) {
        let tm = m.mul(&t.matrix);
        for rec in &t.records {
            let Some(font) = rec.font_id.and_then(|id| match self.lib.resolve(mv, id) {
                Some((_, Character::Font(f))) => Some(f),
                _ => None,
            }) else {
                continue;
            };
            let sc = rec.height as f32 / font.em;
            let mut x = rec.x as f32;
            let mut verts = Vec::new();
            for &(gi, adv) in &rec.glyphs {
                if let Some(g) = font.glyphs.get(gi as usize) {
                    let gm = tm.mul(&Matrix { a: sc, d: sc, tx: x, ty: rec.y as f32, ..Matrix::IDENTITY });
                    for p in tessellate(&fill_segments(g, 1)) {
                        verts.push(to_px(&gm, &p));
                    }
                }
                x += adv as f32;
            }
            if !verts.is_empty() {
                self.push(DrawItem { verts, uvs: vec![], paint: Paint::Solid(cx.apply(rec.color)), blend }, clip);
            }
        }
    }
}

/// 256-entry gradient ramp, colour transform applied.
fn ramp(stops: &[(u8, [u8; 4])], cx: &CxForm) -> Vec<[u8; 4]> {
    (0..256)
        .map(|i| {
            let t = i as f32;
            let c = if stops.is_empty() {
                [0.0; 4]
            } else if t <= stops[0].0 as f32 {
                cx.apply(stops[0].1)
            } else if t >= stops[stops.len() - 1].0 as f32 {
                cx.apply(stops[stops.len() - 1].1)
            } else {
                let k = stops.windows(2).position(|w| t >= w[0].0 as f32 && t <= w[1].0 as f32).unwrap_or(0);
                let (a, b) = (stops[k], stops[k + 1]);
                let span = (b.0 as f32 - a.0 as f32).max(1.0);
                let f = (t - a.0 as f32) / span;
                let (ca, cb) = (cx.apply(a.1), cx.apply(b.1));
                [ca[0] + (cb[0] - ca[0]) * f, ca[1] + (cb[1] - ca[1]) * f, ca[2] + (cb[2] - ca[2]) * f, ca[3] + (cb[3] - ca[3]) * f]
            };
            [(c[0] * 255.0).round() as u8, (c[1] * 255.0).round() as u8, (c[2] * 255.0).round() as u8, (c[3] * 255.0).round() as u8]
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn area(t: &[P]) -> f64 {
        t.chunks(3).map(|c| ((c[1][0] - c[0][0]) * (c[2][1] - c[0][1]) - (c[2][0] - c[0][0]) * (c[1][1] - c[0][1])).abs() * 0.5).sum()
    }

    fn sq(x0: f64, y0: f64, s: f64, ccw: bool) -> Vec<(P, P)> {
        let p = [[x0, y0], [x0 + s, y0], [x0 + s, y0 + s], [x0, y0 + s]];
        let mut v: Vec<(P, P)> = (0..4).map(|i| (p[i], p[(i + 1) % 4])).collect();
        if ccw {
            v = v.into_iter().map(|(a, b)| (b, a)).rev().collect();
        }
        v
    }

    #[test]
    fn bits() {
        let b = [0b1011_0000u8, 0xFF];
        let mut r = R::new(&b, 0);
        assert_eq!(r.ub(1).unwrap(), 1);
        assert_eq!(r.sb(3).unwrap(), 3);
        assert_eq!(r.sb(4).unwrap(), 0);
        assert_eq!(r.sb(8).unwrap(), -1);
    }

    #[test]
    fn square_and_hole() {
        let s = sq(0.0, 0.0, 10.0, false);
        assert!((area(&tessellate(&s)) - 100.0).abs() < 1e-6);
        // hole with opposite orientation -> 100 - 16
        let mut h = s.clone();
        h.extend(sq(3.0, 3.0, 4.0, true));
        assert!((area(&tessellate(&h)) - 84.0).abs() < 1e-6);
        // overlapping same orientation (non-zero) -> union 100 + 100 - 25
        let mut o = s.clone();
        o.extend(sq(5.0, 5.0, 10.0, false));
        assert!((area(&tessellate(&o)) - 175.0).abs() < 1e-6);
    }

    #[test]
    fn fill_sides() {
        // a square whose edges carry the style on fill0 (left side) only
        let e = |a: (i32, i32), b: (i32, i32)| Edge { from: a, ctrl: None, to: b, fill0: 1, fill1: 0, line: 0 };
        let edges = vec![e((0, 0), (0, 10)), e((0, 10), (10, 10)), e((10, 10), (10, 0)), e((10, 0), (0, 0))];
        assert!((area(&tessellate(&fill_segments(&edges, 1))) - 100.0).abs() < 1e-6);
    }

    #[test]
    fn clip() {
        let (v, _) = clip_tris(&[[0.0, 0.0], [10.0, 0.0], [0.0, 10.0]], &[], &Rect { x0: 0.0, x1: 5.0, y0: 0.0, y1: 5.0 });
        let a: f64 = v.chunks(3).map(|c| (((c[1][0] - c[0][0]) * (c[2][1] - c[0][1]) - (c[2][0] - c[0][0]) * (c[1][1] - c[0][1])) as f64).abs() * 0.5).sum();
        assert!((a - 25.0).abs() < 1e-4);
    }

    #[test]
    fn mask_clip() {
        // square 0..10 clipped to a mask triangle (0,0) (10,0) (0,10), both windings: area 50
        let sq = [[0.0, 0.0], [10.0, 0.0], [10.0, 10.0], [0.0, 0.0], [10.0, 10.0], [0.0, 10.0]];
        let area = |v: &[[f32; 2]]| -> f64 { v.chunks(3).map(|c| (((c[1][0] - c[0][0]) * (c[2][1] - c[0][1]) - (c[2][0] - c[0][0]) * (c[1][1] - c[0][1])) as f64).abs() * 0.5).sum() };
        for mask in [[[0.0, 0.0], [10.0, 0.0], [0.0, 10.0]], [[0.0, 0.0], [0.0, 10.0], [10.0, 0.0]]] {
            let (v, _) = clip_to_mask(&sq, &[], &mask);
            assert!((area(&v) - 50.0).abs() < 1e-3);
        }
        // disjoint mask: nothing left
        let (v, _) = clip_to_mask(&sq, &[], &[[20.0, 20.0], [30.0, 20.0], [20.0, 30.0]]);
        assert!(v.is_empty());
    }

    #[test]
    fn html() {
        let h = parse_html("<p align=\"right\"><font face=\"$TitleFont\" size=\"68\" color=\"#fff3a5\" letterSpacing=\"0.000000\" kerning=\"1\">PAUSED</font></p>");
        assert_eq!(h.text, "PAUSED");
        assert_eq!(h.align, Some(1));
        assert_eq!(h.size, Some(68.0));
        assert_eq!(h.color, Some([0xff, 0xf3, 0xa5, 255]));
        assert_eq!(h.face.as_deref(), Some("$TitleFont"));
    }
}
