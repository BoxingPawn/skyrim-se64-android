//! Panic-free, bounds-checked little-endian binary reader for Skyrim SE `.ess` streams.

use crate::error::EssError;
use crate::types::{RefId, RefIdKind};

pub struct Cursor<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl<'a> Cursor<'a> {
    pub fn new(buf: &'a [u8]) -> Self {
        Self { buf, pos: 0 }
    }

    pub fn pos(&self) -> usize {
        self.pos
    }

    pub fn len(&self) -> usize {
        self.buf.len()
    }

    pub fn remaining(&self) -> usize {
        self.buf.len().saturating_sub(self.pos)
    }

    pub fn seek(&mut self, pos: usize, context: &'static str) -> Result<(), EssError> {
        if pos > self.buf.len() {
            return Err(EssError::Truncated {
                context,
                needed: pos - self.buf.len(),
                remaining: 0,
            });
        }
        self.pos = pos;
        Ok(())
    }

    pub fn skip(&mut self, n: usize, context: &'static str) -> Result<(), EssError> {
        let end = self.pos.checked_add(n).ok_or(EssError::Truncated {
            context,
            needed: n,
            remaining: self.remaining(),
        })?;
        if end > self.buf.len() {
            return Err(EssError::Truncated {
                context,
                needed: n,
                remaining: self.remaining(),
            });
        }
        self.pos = end;
        Ok(())
    }

    pub fn bytes(&mut self, n: usize, context: &'static str) -> Result<&'a [u8], EssError> {
        let end = self.pos.checked_add(n).ok_or(EssError::Truncated {
            context,
            needed: n,
            remaining: self.remaining(),
        })?;
        let slice = self.buf.get(self.pos..end).ok_or(EssError::Truncated {
            context,
            needed: n,
            remaining: self.remaining(),
        })?;
        self.pos = end;
        Ok(slice)
    }

    pub fn u8(&mut self, context: &'static str) -> Result<u8, EssError> {
        Ok(self.bytes(1, context)?[0])
    }

    pub fn u16(&mut self, context: &'static str) -> Result<u16, EssError> {
        let b = self.bytes(2, context)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    pub fn u32(&mut self, context: &'static str) -> Result<u32, EssError> {
        let b = self.bytes(4, context)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    pub fn i32(&mut self, context: &'static str) -> Result<i32, EssError> {
        let b = self.bytes(4, context)?;
        Ok(i32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    pub fn u64(&mut self, context: &'static str) -> Result<u64, EssError> {
        let b = self.bytes(8, context)?;
        Ok(u64::from_le_bytes([
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        ]))
    }

    pub fn f32(&mut self, context: &'static str) -> Result<f32, EssError> {
        let b = self.bytes(4, context)?;
        Ok(f32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// Reads a Skyrim `wstring` (`u16` byte length + bytes), decoding UTF-8 when valid and
    /// falling back to lossless Latin-1 (ISO-8859-1) otherwise.
    pub fn wstring(&mut self, context: &'static str) -> Result<String, EssError> {
        let len = self.u16(context)? as usize;
        let raw = self.bytes(len, context)?;
        Ok(decode_ess_string(raw))
    }

    /// Reads a 3-byte Skyrim `RefID`.
    pub fn ref_id(&mut self, context: &'static str) -> Result<RefId, EssError> {
        let b = self.bytes(3, context)?;
        let kind = match b[0] >> 6 {
            0 => RefIdKind::FormIdArrayIndex,
            1 => RefIdKind::Default,
            2 => RefIdKind::Created,
            _ => RefIdKind::Reserved,
        };
        let value = (((b[0] & 0x3F) as u32) << 16) | ((b[1] as u32) << 8) | (b[2] as u32);
        Ok(RefId {
            raw: [b[0], b[1], b[2]],
            kind,
            value,
        })
    }

    /// Reads a Skyrim `vsval` variable-size unsigned integer (1, 2, or 4 bytes).
    pub fn vsval(&mut self, context: &'static str) -> Result<u32, EssError> {
        let b0 = self.u8(context)?;
        match b0 & 0x03 {
            0 => Ok((b0 >> 2) as u32),
            1 => {
                let b1 = self.u8(context)?;
                let v = u16::from_le_bytes([b0, b1]);
                Ok((v >> 2) as u32)
            }
            2 => {
                let rest = self.bytes(3, context)?;
                let v = u32::from_le_bytes([b0, rest[0], rest[1], rest[2]]);
                Ok(v >> 2)
            }
            _ => Err(EssError::InvalidGlobalDataTable("invalid vsval tag bits (3)")),
        }
    }
}

fn decode_ess_string(raw: &[u8]) -> String {
    match std::str::from_utf8(raw) {
        Ok(s) => s.to_owned(),
        Err(_) => raw.iter().map(|&b| b as char).collect(),
    }
}
