//! Engine-built-in vertex declarations (not stored in game data).
//! Table generated from TheoryEngine `render/vertexformat.hh`; element offsets are sequential
//! per stream (TheoryEngine `VertexStreamDescriptor::AddElement`). [I] until `sddump models`
//! shows every referenced decl's per-stream size equals the vertex buffers' element size.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Usage {
    Position,
    Normal,
    Tangent,
    Color0,
    Color1,
    Texcoord0,
    Texcoord1,
    Texcoord2,
    Texcoord3,
    Texcoord4,
    Texcoord5,
    Texcoord6,
    Texcoord7,
    Blendindex,
    Blendweight,
    Binormal,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Ty {
    Float3,
    Float4,
    Half2,
    Ubyte4,
    Color4,
    Ubyte4n,
    T11_11_10N,
    Half4,
    Half3,
    Sint16_2,
    Short4,
    Short4n,
    Short4Fixed4_12,
    Short4Fixed8_8,
    Uint1,
    Ubyte4Delta,
    Byte4n,
}

impl Ty {
    pub fn size(self) -> u32 {
        use Ty::*;
        match self {
            Half2 | Ubyte4 | Color4 | Ubyte4n | T11_11_10N | Sint16_2 | Uint1 | Ubyte4Delta | Byte4n => 4,
            Half3 => 6,
            Half4 | Short4 | Short4n | Short4Fixed4_12 | Short4Fixed8_8 => 8,
            Float3 => 12,
            Float4 => 16,
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub struct El {
    pub usage: Usage,
    pub ty: Ty,
    pub stream: u8,
}

#[derive(Debug)]
pub struct Decl {
    pub name: &'static str,
    pub uid: u32,
    pub index_mult: u32,
    pub index_as_vertex: bool,
    pub runtime_streams: u32,
    pub els: &'static [El],
}

impl Decl {
    pub fn stream_size(&self, stream: u8) -> u32 {
        self.els.iter().filter(|e| e.stream == stream).map(|e| e.ty.size()).sum()
    }
    /// Offset of an element inside its stream.
    pub fn offset_of(&self, idx: usize) -> u32 {
        let s = self.els[idx].stream;
        self.els[..idx].iter().filter(|e| e.stream == s).map(|e| e.ty.size()).sum()
    }
    pub fn find(&self, usage: Usage) -> Option<(usize, &El)> {
        self.els.iter().enumerate().find(|(_, e)| e.usage == usage)
    }
}

pub fn by_uid(uid: u32) -> Option<&'static Decl> {
    crate::vertexdecl_table::DECLS.iter().find(|d| d.uid == uid)
}
