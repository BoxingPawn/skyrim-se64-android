//! Error types for Skyrim SE v12 `.ess` parsing, LZ4 decompression, and character extraction.

use thiserror::Error;

/// Errors returned by the panic-free pure-Rust LZ4 block decompressor.
#[derive(Debug, Error, Clone, PartialEq, Eq)]
pub enum Lz4Error {
    #[error("lz4 declared output length {declared} exceeds hard cap {limit}")]
    OutputLimitExceeded { declared: usize, limit: usize },
    #[error("lz4 input truncated during {context}")]
    Truncated { context: &'static str },
    #[error("lz4 length arithmetic overflow")]
    LengthOverflow,
    #[error("lz4 match offset is zero")]
    ZeroOffset,
    #[error("lz4 match offset {offset} exceeds current output length {out_len}")]
    OffsetOutOfBounds { offset: usize, out_len: usize },
    #[error("lz4 output would exceed expected length {expected}")]
    OutputOverflow { expected: usize },
    #[error("lz4 decompressed length mismatch: got {actual}, expected {expected}")]
    OutputLengthMismatch { actual: usize, expected: usize },
}

/// Errors returned by `.ess` parsing, validation, and `CharacterRecord` extraction.
#[derive(Debug, Error, Clone, PartialEq, Eq)]
pub enum EssError {
    #[error("save file size {size} exceeds hard limit {limit}")]
    FileSizeLimit { size: usize, limit: usize },
    #[error("unexpected EOF while reading {context}: needed {needed} bytes, {remaining} remaining")]
    Truncated {
        context: &'static str,
        needed: usize,
        remaining: usize,
    },
    #[error("invalid .ess magic (expected TESV_SAVEGAME)")]
    InvalidMagic,
    #[error("unsupported save version {0} (expected Skyrim SE v12)")]
    UnsupportedVersion(u32),
    #[error("invalid header_size: declared {declared} bytes, parsed {parsed} bytes")]
    InvalidHeaderSize { declared: usize, parsed: usize },
    #[error("screenshot dimensions {width}x{height} overflow RGBA buffer size")]
    ScreenshotOverflow { width: u32, height: u32 },
    #[error("unsupported compression type {0} (supported: 0=raw, 2=lz4)")]
    UnsupportedCompression(u16),
    #[error("decompressed body length {declared} exceeds hard limit {limit}")]
    DecompressedSizeLimit { declared: usize, limit: usize },
    #[error("lz4 decompression failed: {0}")]
    Lz4(#[from] Lz4Error),
    #[error("invalid plugin info: {0}")]
    InvalidPluginInfo(&'static str),
    #[error("invalid file location table: {0}")]
    InvalidFileLocationTable(&'static str),
    #[error("invalid global data table: {0}")]
    InvalidGlobalDataTable(&'static str),
    #[error("invalid change form #{index}: {reason}")]
    InvalidChangeForm { index: usize, reason: &'static str },
    #[error("missing required player changeform ({0})")]
    MissingPlayerCharacter(&'static str),
    #[error("player changeform {form_id:#010x} is zlib-compressed (length2={uncompressed_len}); unsupported for raw extraction")]
    CompressedPlayerChangeForm {
        form_id: u32,
        uncompressed_len: u32,
    },
    #[error("extracted CharacterRecord failed coop-proto validation: {0}")]
    CharacterRecordInvalid(String),
    #[error("plugin_compat_hash mismatch: world={world} character={character}")]
    CompatHashMismatch { world: String, character: String },
    #[error("character transplant failed: {0}")]
    TransplantError(String),
}
