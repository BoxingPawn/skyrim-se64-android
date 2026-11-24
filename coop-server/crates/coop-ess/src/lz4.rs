//! Pure-Rust, panic-free, bounds-checked LZ4 raw block decompressor (and encoder for tests).
//!
//! Designed for untrusted input:
//! - Enforces `expected_len <= max_len` before any allocation.
//! - Reserves at most `INITIAL_RESERVE_CAP` upfront so a small malicious input declaring a huge
//!   `expected_len` cannot trigger an upfront multi-megabyte OOM allocation.
//! - Uses checked arithmetic everywhere and never indexes without bounds verification.

use crate::error::Lz4Error;

/// Maximum upfront capacity reservation before bytes are actually produced.
const INITIAL_RESERVE_CAP: usize = 1024 * 1024; // 1 MiB

/// Decompress a raw LZ4 block (without frame header) into an exact `expected_len` byte buffer.
///
/// Fails cleanly with [`Lz4Error`] on truncated input, bad back-reference offsets, output
/// overflow, or length mismatch; never panics.
pub fn decompress_block(
    src: &[u8],
    expected_len: usize,
    max_len: usize,
) -> Result<Vec<u8>, Lz4Error> {
    if expected_len > max_len {
        return Err(Lz4Error::OutputLimitExceeded {
            declared: expected_len,
            limit: max_len,
        });
    }
    if expected_len == 0 {
        if src.is_empty() {
            return Ok(Vec::new());
        }
        // A single 0x00 token with 0 literals and no match is valid for empty input.
        if src == [0u8] {
            return Ok(Vec::new());
        }
        return Err(Lz4Error::OutputOverflow { expected: 0 });
    }

    let mut out = Vec::with_capacity(expected_len.min(INITIAL_RESERVE_CAP));
    let mut i: usize = 0;

    while i < src.len() {
        let token = src[i];
        i += 1;

        // 1. Literal length
        let mut lit_len = (token >> 4) as usize;
        if lit_len == 15 {
            loop {
                let b = *src
                    .get(i)
                    .ok_or(Lz4Error::Truncated { context: "literal length" })?;
                i += 1;
                lit_len = lit_len
                    .checked_add(b as usize)
                    .ok_or(Lz4Error::LengthOverflow)?;
                if lit_len > expected_len {
                    return Err(Lz4Error::OutputOverflow {
                        expected: expected_len,
                    });
                }
                if b != 255 {
                    break;
                }
            }
        }

        // Copy literals
        let lit_end = i.checked_add(lit_len).ok_or(Lz4Error::LengthOverflow)?;
        let lit_slice = src
            .get(i..lit_end)
            .ok_or(Lz4Error::Truncated { context: "literals" })?;
        let new_len = out
            .len()
            .checked_add(lit_len)
            .ok_or(Lz4Error::LengthOverflow)?;
        if new_len > expected_len {
            return Err(Lz4Error::OutputOverflow {
                expected: expected_len,
            });
        }
        out.extend_from_slice(lit_slice);
        i = lit_end;

        // Last sequence ends right after literals (no match section).
        if i == src.len() {
            break;
        }

        // 2. Match offset (u16 LE)
        let off_end = i.checked_add(2).ok_or(Lz4Error::LengthOverflow)?;
        let off_bytes = src
            .get(i..off_end)
            .ok_or(Lz4Error::Truncated { context: "match offset" })?;
        i = off_end;
        let offset = u16::from_le_bytes([off_bytes[0], off_bytes[1]]) as usize;
        if offset == 0 {
            return Err(Lz4Error::ZeroOffset);
        }
        if offset > out.len() {
            return Err(Lz4Error::OffsetOutOfBounds {
                offset,
                out_len: out.len(),
            });
        }

        // 3. Match length
        let mut match_len = ((token & 0x0F) as usize) + 4;
        if (token & 0x0F) == 15 {
            loop {
                let b = *src
                    .get(i)
                    .ok_or(Lz4Error::Truncated { context: "match length" })?;
                i += 1;
                match_len = match_len
                    .checked_add(b as usize)
                    .ok_or(Lz4Error::LengthOverflow)?;
                if match_len > expected_len {
                    return Err(Lz4Error::OutputOverflow {
                        expected: expected_len,
                    });
                }
                if b != 255 {
                    break;
                }
            }
        }

        let after_match = out
            .len()
            .checked_add(match_len)
            .ok_or(Lz4Error::LengthOverflow)?;
        if after_match > expected_len {
            return Err(Lz4Error::OutputOverflow {
                expected: expected_len,
            });
        }

        let match_start = out.len() - offset;
        if offset >= match_len {
            // Non-overlapping copy: fast bulk copy inside out.
            out.reserve(match_len);
            let old_len = out.len();
            out.resize(old_len + match_len, 0);
            out.copy_within(match_start..match_start + match_len, old_len);
        } else {
            // Overlapping RLE-style back-reference copy.
            out.reserve(match_len);
            for k in 0..match_len {
                let b = out[match_start + k];
                out.push(b);
            }
        }
    }

    if out.len() != expected_len {
        return Err(Lz4Error::OutputLengthMismatch {
            actual: out.len(),
            expected: expected_len,
        });
    }
    Ok(out)
}

/// Simple, valid raw LZ4 block compressor for clean-room tests and fixtures.
///
/// Uses a small 4-byte hash table to emit genuine back-references (including overlapping RLE
/// runs) and standard LZ4 tokens, ensuring roundtrip coverage of both literal and match paths.
pub fn compress_block(src: &[u8]) -> Vec<u8> {
    if src.is_empty() {
        return Vec::new();
    }
    let mut out = Vec::with_capacity(src.len() + src.len() / 255 + 16);
    if src.len() < 13 {
        emit_last_literals(&mut out, src);
        return out;
    }

    const HASH_BITS: usize = 12;
    const HASH_SIZE: usize = 1 << HASH_BITS;
    let mut table = [usize::MAX; HASH_SIZE];

    let hash4 = |p: usize| -> usize {
        let v = u32::from_le_bytes([src[p], src[p + 1], src[p + 2], src[p + 3]]);
        ((v.wrapping_mul(2654435761u32)) >> (32 - HASH_BITS)) as usize
    };

    let mflimit = src.len() - 12;
    let match_limit = src.len() - 5;
    let mut anchor: usize = 0;
    let mut pos: usize = 0;

    while pos <= mflimit {
        let h = hash4(pos);
        let candidate = table[h];
        table[h] = pos;

        if candidate != usize::MAX
            && pos > candidate
            && pos - candidate <= 0xFFFF
            && src[candidate..candidate + 4] == src[pos..pos + 4]
        {
            // Found a >= 4 byte match
            let offset = (pos - candidate) as u16;
            let mut match_len = 4usize;
            while pos + match_len < match_limit
                && src[candidate + match_len] == src[pos + match_len]
            {
                match_len += 1;
            }

            let lit_len = pos - anchor;
            let lit_nibble = lit_len.min(15) as u8;
            let match_nibble = (match_len - 4).min(15) as u8;
            out.push((lit_nibble << 4) | match_nibble);
            if lit_len >= 15 {
                write_ext_len(&mut out, lit_len - 15);
            }
            out.extend_from_slice(&src[anchor..pos]);
            out.extend_from_slice(&offset.to_le_bytes());
            if match_len - 4 >= 15 {
                write_ext_len(&mut out, (match_len - 4) - 15);
            }

            pos += match_len;
            anchor = pos;
        } else {
            pos += 1;
        }
    }

    emit_last_literals(&mut out, &src[anchor..]);
    out
}

fn write_ext_len(out: &mut Vec<u8>, mut rem: usize) {
    while rem >= 255 {
        out.push(255);
        rem -= 255;
    }
    out.push(rem as u8);
}

fn emit_last_literals(out: &mut Vec<u8>, lits: &[u8]) {
    let lit_len = lits.len();
    let token = (lit_len.min(15) as u8) << 4;
    out.push(token);
    if lit_len >= 15 {
        write_ext_len(out, lit_len - 15);
    }
    out.extend_from_slice(lits);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_literal_and_rle_and_long_runs() {
        let mut payload = Vec::new();
        payload.extend_from_slice(b"hello world ");
        payload.extend(std::iter::repeat(b'A').take(600));
        payload.extend_from_slice(b"skyrim-se-v12-coop-test!");
        payload.extend((0u8..=255).cycle().take(4096));

        let comp = compress_block(&payload);
        assert!(comp.len() < payload.len());
        let decomp = decompress_block(&comp, payload.len(), 1024 * 1024).unwrap();
        assert_eq!(decomp, payload);
    }

    #[test]
    fn rejects_oom_bomb_and_corrupt_streams() {
        assert_eq!(
            decompress_block(&[0x10, b'a'], 200 * 1024 * 1024, 128 * 1024 * 1024),
            Err(Lz4Error::OutputLimitExceeded {
                declared: 200 * 1024 * 1024,
                limit: 128 * 1024 * 1024,
            })
        );
        // Zero match offset
        assert_eq!(
            decompress_block(&[0x10, b'x', 0x00, 0x00], 10, 1024),
            Err(Lz4Error::ZeroOffset)
        );
        // Offset out of bounds
        assert_eq!(
            decompress_block(&[0x10, b'x', 0x05, 0x00], 10, 1024),
            Err(Lz4Error::OffsetOutOfBounds {
                offset: 5,
                out_len: 1,
            })
        );
        // Length mismatch
        assert_eq!(
            decompress_block(&[0x30, b'a', b'b', b'c'], 5, 1024),
            Err(Lz4Error::OutputLengthMismatch {
                actual: 3,
                expected: 5,
            })
        );
    }
}
