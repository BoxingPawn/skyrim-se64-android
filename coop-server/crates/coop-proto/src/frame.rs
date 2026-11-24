//! Reliable stream framing: `u32 LE length` then a protobuf `Envelope`.

use crate::pb::Envelope;
use crate::MAX_FRAME;
use prost::Message;

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum FrameError {
    #[error("frame length {0} exceeds limit")]
    TooLarge(usize),
    #[error("empty frame")]
    Empty,
    #[error("envelope decode: {0}")]
    Decode(String),
}

/// Encode one envelope as a length-prefixed frame.
pub fn encode_frame(env: &Envelope) -> Vec<u8> {
    let len = env.encoded_len();
    let mut out = Vec::with_capacity(4 + len);
    out.extend_from_slice(&(len as u32).to_le_bytes());
    env.encode(&mut out).expect("vec grows");
    out
}

/// Validate a frame length header.
pub fn check_len(len: u32) -> Result<usize, FrameError> {
    let len = len as usize;
    if len == 0 {
        return Err(FrameError::Empty);
    }
    if len > MAX_FRAME {
        return Err(FrameError::TooLarge(len));
    }
    Ok(len)
}

pub fn decode_envelope(body: &[u8]) -> Result<Envelope, FrameError> {
    Envelope::decode(body).map_err(|e| FrameError::Decode(e.to_string()))
}

/// Incremental decoder for byte streams (used by tests, fuzzing and non-async clients).
#[derive(Default)]
pub struct FrameDecoder {
    buf: Vec<u8>,
}

impl FrameDecoder {
    pub fn new() -> Self {
        Self::default()
    }
    pub fn push(&mut self, data: &[u8]) {
        self.buf.extend_from_slice(data);
    }
    /// Returns the next complete envelope, `Ok(None)` if more bytes are needed.
    /// Any error is fatal for the stream.
    pub fn next_frame(&mut self) -> Result<Option<Envelope>, FrameError> {
        if self.buf.len() < 4 {
            return Ok(None);
        }
        let len = check_len(u32::from_le_bytes(self.buf[..4].try_into().unwrap()))?;
        if self.buf.len() < 4 + len {
            return Ok(None);
        }
        let env = decode_envelope(&self.buf[4..4 + len])?;
        self.buf.drain(..4 + len);
        Ok(Some(env))
    }
}

#[cfg(feature = "tokio")]
mod aio {
    use super::*;
    use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

    #[derive(Debug, thiserror::Error)]
    pub enum ReadError {
        #[error("frame: {0}")]
        Frame(#[from] FrameError),
        #[error("io: {0}")]
        Io(#[from] std::io::Error),
    }

    /// Read one frame. `Ok(None)` on clean end of stream at a frame boundary.
    pub async fn read_frame<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<(Envelope, usize)>, ReadError> {
        let mut hdr = [0u8; 4];
        let mut got = 0;
        while got < 4 {
            let n = r.read(&mut hdr[got..]).await?;
            if n == 0 {
                if got == 0 {
                    return Ok(None);
                }
                return Err(std::io::Error::from(std::io::ErrorKind::UnexpectedEof).into());
            }
            got += n;
        }
        let len = check_len(u32::from_le_bytes(hdr))?;
        let mut body = vec![0u8; len];
        r.read_exact(&mut body).await?;
        Ok(Some((decode_envelope(&body)?, len + 4)))
    }

    pub async fn write_frame<W: AsyncWrite + Unpin>(w: &mut W, env: &Envelope) -> std::io::Result<()> {
        w.write_all(&encode_frame(env)).await
    }
}
#[cfg(feature = "tokio")]
pub use aio::*;
