//! Clean-room pure-Rust invite UX: ISO/IEC 18004 QR encoder (Byte mode, ECC Level L,
//! Versions 1..=14) with UTF-8 half-block terminal renderer, plus ready-to-drop `se64.coop`
//! client configuration snippet generator. Zero external crates required.

use anyhow::Result;

/// Parsed invite payload returned by `POST /invite`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct InvitePayload {
    pub token: String,
    pub uri: String,
    pub world: String,
    pub uses: u32,
    pub ttl_s: u64,
    pub fingerprint: String,
}

impl InvitePayload {
    pub fn from_json(body: &str) -> Result<Self> {
        let v: serde_json::Value = serde_json::from_str(body)?;
        Ok(Self {
            token: v["token"].as_str().unwrap_or_default().to_string(),
            uri: v["uri"].as_str().unwrap_or_default().to_string(),
            world: v["world"].as_str().unwrap_or("default").to_string(),
            uses: v["uses"].as_u64().unwrap_or(1) as u32,
            ttl_s: v["ttl_s"].as_u64().unwrap_or(0),
            fingerprint: v["fingerprint"].as_str().unwrap_or_default().to_string(),
        })
    }
}

/// Render a ready-to-use `se64.coop` configuration snippet compatible with `coop_invite_uri64.h`.
pub fn format_client_config_snippet(inv: &InvitePayload, player_name: &str) -> String {
    let clean_name = if player_name.trim().is_empty() {
        "Player"
    } else {
        player_name.trim()
    };
    format!(
        "# SE64 Co-op Client Configuration (save as se64.coop in your SE64 run directory)\n\
         # World: {world} | Uses: {uses} | TTL: {ttl}s | Cert FP: {fp}\n\
         invite={uri}\n\
         world={world}\n\
         name={clean_name}\n\
         can_be_authority=0\n\
         guest_hz=20\n\
         hud=1\n\
         interp_delay_ms=100\n\
         snap_units=500.0\n",
        world = inv.world,
        uses = inv.uses,
        ttl = inv.ttl_s,
        fp = inv.fingerprint,
        uri = inv.uri,
        clean_name = clean_name,
    )
}

/// Format an operator-friendly invite output combining summary, optional `se64.coop` snippet,
/// and optional scannable UTF-8 QR code.
pub fn format_invite_output(
    inv: &InvitePayload,
    show_qr: bool,
    show_snippet: bool,
    player_name: &str,
) -> Result<String> {
    let mut out = String::new();
    out.push_str(&format!("Invite URI : {}\n", inv.uri));
    out.push_str(&format!(
        "World      : {} (uses={}, ttl={}s)\n",
        inv.world, inv.uses, inv.ttl_s
    ));
    out.push_str(&format!("Cert SHA256: {}\n", inv.fingerprint));

    if show_snippet {
        out.push_str("\n--- se64.coop ---\n");
        out.push_str(&format_client_config_snippet(inv, player_name));
        out.push_str("--- end se64.coop ---\n");
    }

    if show_qr {
        let qr = QrCode::encode_bytes(inv.uri.as_bytes())?;
        out.push_str(&format!(
            "\n--- QR Code (Version {}, {}x{}, ECC-L) ---\n",
            qr.version, qr.size, qr.size
        ));
        out.push_str(&qr.render_utf8_half_blocks(2));
    }

    Ok(out)
}

// -----------------------------------------------------------------------------
// Clean-room ISO/IEC 18004 QR Code Encoder (Byte Mode, ECC Level L, V1..=V14)
// -----------------------------------------------------------------------------

struct QrVersionSpec {
    version: u8,
    ec_per_block: usize,
    g1_blocks: usize,
    g1_data: usize,
    g2_blocks: usize,
    g2_data: usize,
    align: &'static [usize],
}

const QR_SPECS_L: &[QrVersionSpec] = &[
    QrVersionSpec { version: 1,  ec_per_block: 7,  g1_blocks: 1, g1_data: 19,  g2_blocks: 0, g2_data: 0,   align: &[] },
    QrVersionSpec { version: 2,  ec_per_block: 10, g1_blocks: 1, g1_data: 34,  g2_blocks: 0, g2_data: 0,   align: &[6, 18] },
    QrVersionSpec { version: 3,  ec_per_block: 15, g1_blocks: 1, g1_data: 55,  g2_blocks: 0, g2_data: 0,   align: &[6, 22] },
    QrVersionSpec { version: 4,  ec_per_block: 20, g1_blocks: 1, g1_data: 80,  g2_blocks: 0, g2_data: 0,   align: &[6, 26] },
    QrVersionSpec { version: 5,  ec_per_block: 26, g1_blocks: 1, g1_data: 108, g2_blocks: 0, g2_data: 0,   align: &[6, 30] },
    QrVersionSpec { version: 6,  ec_per_block: 18, g1_blocks: 2, g1_data: 68,  g2_blocks: 0, g2_data: 0,   align: &[6, 34] },
    QrVersionSpec { version: 7,  ec_per_block: 20, g1_blocks: 2, g1_data: 78,  g2_blocks: 0, g2_data: 0,   align: &[6, 22, 38] },
    QrVersionSpec { version: 8,  ec_per_block: 24, g1_blocks: 2, g1_data: 97,  g2_blocks: 0, g2_data: 0,   align: &[6, 24, 42] },
    QrVersionSpec { version: 9,  ec_per_block: 30, g1_blocks: 2, g1_data: 116, g2_blocks: 0, g2_data: 0,   align: &[6, 26, 46] },
    QrVersionSpec { version: 10, ec_per_block: 18, g1_blocks: 2, g1_data: 68,  g2_blocks: 2, g2_data: 69,  align: &[6, 28, 50] },
    QrVersionSpec { version: 11, ec_per_block: 20, g1_blocks: 4, g1_data: 81,  g2_blocks: 0, g2_data: 0,   align: &[6, 30, 54] },
    QrVersionSpec { version: 12, ec_per_block: 24, g1_blocks: 2, g1_data: 92,  g2_blocks: 2, g2_data: 93,  align: &[6, 32, 58] },
    QrVersionSpec { version: 13, ec_per_block: 26, g1_blocks: 4, g1_data: 107, g2_blocks: 0, g2_data: 0,   align: &[6, 34, 62] },
    QrVersionSpec { version: 14, ec_per_block: 30, g1_blocks: 3, g1_data: 115, g2_blocks: 1, g2_data: 116, align: &[6, 26, 46, 66] },
];

impl QrVersionSpec {
    fn size(&self) -> usize {
        (self.version as usize) * 4 + 17
    }

    fn total_data_codewords(&self) -> usize {
        self.g1_blocks * self.g1_data + self.g2_blocks * self.g2_data
    }

    fn byte_capacity(&self) -> usize {
        let header_bits = if self.version <= 9 { 4 + 8 } else { 4 + 16 };
        let total_bits = self.total_data_codewords() * 8;
        (total_bits.saturating_sub(header_bits)) / 8
    }
}

/// Encoded QR code matrix (`true` = dark module, `false` = light module).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct QrCode {
    pub version: u8,
    pub size: usize,
    pub mask: u8,
    pub modules: Vec<bool>,
}

impl QrCode {
    /// Encode arbitrary UTF-8 / binary bytes using Byte mode and ECC Level L (Versions 1..=14).
    pub fn encode_bytes(data: &[u8]) -> Result<Self> {
        let spec = QR_SPECS_L
            .iter()
            .find(|s| data.len() <= s.byte_capacity())
            .ok_or_else(|| {
                anyhow::anyhow!(
                    "QR payload ({} B) exceeds Version 14-L capacity (458 B)",
                    data.len()
                )
            })?;

        let data_cws = build_data_codewords(spec, data);
        let interleaved = interleave_with_ecc(spec, &data_cws);
        let size = spec.size();

        let (base_modules, is_func) = build_function_patterns(spec);
        let mut unmasked = base_modules.clone();
        place_data_bits(&mut unmasked, &is_func, size, &interleaved);

        // Select the mask pattern (0..=7) with lowest ISO/IEC 18004 penalty score.
        let mut best_mask = 0u8;
        let mut best_score = u32::MAX;
        let mut best_modules = Vec::new();
        for mask in 0..8u8 {
            let mut candidate = unmasked.clone();
            apply_mask(&mut candidate, &is_func, size, mask);
            draw_format_bits(&mut candidate, size, mask);
            if spec.version >= 7 {
                draw_version_bits(&mut candidate, size, spec.version);
            }
            let score = penalty_score(&candidate, size);
            if score < best_score {
                best_score = score;
                best_mask = mask;
                best_modules = candidate;
            }
        }

        Ok(Self {
            version: spec.version,
            size,
            mask: best_mask,
            modules: best_modules,
        })
    }

    pub fn get(&self, x: usize, y: usize) -> bool {
        self.modules[y * self.size + x]
    }

    /// Render the QR code using compact UTF-8 half-block characters (`▀`, `▄`, `█`, ` `) with a
    /// light quiet zone of `border` modules around all four sides.
    pub fn render_utf8_half_blocks(&self, border: usize) -> String {
        let total = self.size + border * 2;
        let module_at = |x: usize, y: usize| -> bool {
            if x < border || y < border || x >= border + self.size || y >= border + self.size {
                false
            } else {
                self.get(x - border, y - border)
            }
        };

        let mut out = String::with_capacity((total + 1) * (total / 2 + 2) * 3);
        let mut y = 0;
        while y < total {
            for x in 0..total {
                let top = module_at(x, y);
                let bot = if y + 1 < total {
                    module_at(x, y + 1)
                } else {
                    false
                };
                // Invert for dark terminals or standard light-on-dark readability:
                // Using light-module = '█' and dark-module = ' ' guarantees a bright white quiet
                // zone on dark terminals (the standard terminal QR convention).
                let ch = match (top, bot) {
                    (false, false) => '█',
                    (false, true) => '▀',
                    (true, false) => '▄',
                    (true, true) => ' ',
                };
                out.push(ch);
            }
            out.push('\n');
            y += 2;
        }
        out
    }
}

fn push_bits(bits: &mut Vec<bool>, val: u32, count: usize) {
    for i in (0..count).rev() {
        bits.push(((val >> i) & 1) != 0);
    }
}

fn build_data_codewords(spec: &QrVersionSpec, data: &[u8]) -> Vec<u8> {
    let total_cws = spec.total_data_codewords();
    let total_bits = total_cws * 8;
    let mut bits = Vec::with_capacity(total_bits);

    // Byte mode indicator (0100)
    push_bits(&mut bits, 0b0100, 4);
    let count_bits = if spec.version <= 9 { 8 } else { 16 };
    push_bits(&mut bits, data.len() as u32, count_bits);
    for &b in data {
        push_bits(&mut bits, b as u32, 8);
    }

    // Terminator (up to 4 zero bits)
    let term = (total_bits - bits.len()).min(4);
    push_bits(&mut bits, 0, term);

    // Byte alignment
    while bits.len() % 8 != 0 {
        bits.push(false);
    }

    let mut cws = Vec::with_capacity(total_cws);
    for chunk in bits.chunks_exact(8) {
        let mut b = 0u8;
        for &bit in chunk {
            b = (b << 1) | u8::from(bit);
        }
        cws.push(b);
    }

    // Pad codewords alternating 0xEC, 0x11
    let mut pad_toggle = false;
    while cws.len() < total_cws {
        cws.push(if pad_toggle { 0x11 } else { 0xEC });
        pad_toggle = !pad_toggle;
    }
    cws
}

fn gf_mul(mut a: u8, mut b: u8) -> u8 {
    let mut res = 0u8;
    for _ in 0..8 {
        if (b & 1) != 0 {
            res ^= a;
        }
        let hi = (a & 0x80) != 0;
        a <<= 1;
        if hi {
            a ^= 0x1D; // x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
        }
        b >>= 1;
    }
    res
}

fn rs_generator(degree: usize) -> Vec<u8> {
    let mut poly = vec![1u8];
    let mut root = 1u8;
    for _ in 0..degree {
        let mut next = vec![0u8; poly.len() + 1];
        for (i, &c) in poly.iter().enumerate() {
            next[i] ^= c;
            next[i + 1] ^= gf_mul(c, root);
        }
        poly = next;
        root = gf_mul(root, 2);
    }
    poly
}

pub(crate) fn rs_remainder(data: &[u8], ec_len: usize) -> Vec<u8> {
    let gen = rs_generator(ec_len);
    let mut rem = vec![0u8; ec_len];
    for &b in data {
        let factor = b ^ rem[0];
        rem.rotate_left(1);
        rem[ec_len - 1] = 0;
        for i in 0..ec_len {
            rem[i] ^= gf_mul(gen[i + 1], factor);
        }
    }
    rem
}

fn interleave_with_ecc(spec: &QrVersionSpec, data_cws: &[u8]) -> Vec<u8> {
    let mut data_blocks: Vec<&[u8]> = Vec::with_capacity(spec.g1_blocks + spec.g2_blocks);
    let mut ec_blocks: Vec<Vec<u8>> = Vec::with_capacity(spec.g1_blocks + spec.g2_blocks);
    let mut pos = 0usize;

    for _ in 0..spec.g1_blocks {
        let slice = &data_cws[pos..pos + spec.g1_data];
        pos += spec.g1_data;
        ec_blocks.push(rs_remainder(slice, spec.ec_per_block));
        data_blocks.push(slice);
    }
    for _ in 0..spec.g2_blocks {
        let slice = &data_cws[pos..pos + spec.g2_data];
        pos += spec.g2_data;
        ec_blocks.push(rs_remainder(slice, spec.ec_per_block));
        data_blocks.push(slice);
    }

    let max_data = spec.g1_data.max(spec.g2_data);
    let mut out = Vec::with_capacity(
        data_cws.len() + (spec.g1_blocks + spec.g2_blocks) * spec.ec_per_block,
    );
    for i in 0..max_data {
        for blk in &data_blocks {
            if i < blk.len() {
                out.push(blk[i]);
            }
        }
    }
    for i in 0..spec.ec_per_block {
        for ec in &ec_blocks {
            out.push(ec[i]);
        }
    }
    out
}

fn build_function_patterns(spec: &QrVersionSpec) -> (Vec<bool>, Vec<bool>) {
    let size = spec.size();
    let mut mods = vec![false; size * size];
    let mut func = vec![false; size * size];

    let set_fn = |mods: &mut [bool], func: &mut [bool], x: usize, y: usize, dark: bool| {
        let idx = y * size + x;
        mods[idx] = dark;
        func[idx] = true;
    };

    // Timing patterns
    for i in 0..size {
        set_fn(&mut mods, &mut func, 6, i, i % 2 == 0);
        set_fn(&mut mods, &mut func, i, 6, i % 2 == 0);
    }

    // Finder patterns + separators (top-left, top-right, bottom-left)
    for (fx, fy) in [(3isize, 3isize), (size as isize - 4, 3), (3, size as isize - 4)] {
        for dy in -4..=4isize {
            for dx in -4..=4isize {
                let x = fx + dx;
                let y = fy + dy;
                if x >= 0 && y >= 0 && (x as usize) < size && (y as usize) < size {
                    let dist = dx.abs().max(dy.abs());
                    let dark = dist != 2 && dist != 4;
                    set_fn(&mut mods, &mut func, x as usize, y as usize, dark);
                }
            }
        }
    }

    // Alignment patterns
    for &ay in spec.align {
        for &ax in spec.align {
            // Skip overlaps with the three finder patterns
            let in_tl = ax <= 8 && ay <= 8;
            let in_tr = ax >= size - 9 && ay <= 8;
            let in_bl = ax <= 8 && ay >= size - 9;
            if in_tl || in_tr || in_bl {
                continue;
            }
            for dy in -2..=2isize {
                for dx in -2..=2isize {
                    let dist = dx.abs().max(dy.abs());
                    set_fn(
                        &mut mods,
                        &mut func,
                        (ax as isize + dx) as usize,
                        (ay as isize + dy) as usize,
                        dist != 1,
                    );
                }
            }
        }
    }

    // Reserve format information areas (plus dark module at (8, size - 8))
    for i in 0..=8 {
        if i != 6 {
            func[8 * size + i] = true;
            func[i * size + 8] = true;
        }
    }
    for i in 0..8 {
        func[8 * size + (size - 1 - i)] = true;
    }
    for i in 0..7 {
        func[(size - 1 - i) * size + 8] = true;
    }
    set_fn(&mut mods, &mut func, 8, size - 8, true);

    // Reserve version information areas for Version >= 7
    if spec.version >= 7 {
        for i in 0..6 {
            for j in 0..3 {
                func[i * size + (size - 11 + j)] = true;
                func[(size - 11 + j) * size + i] = true;
            }
        }
    }

    (mods, func)
}

fn place_data_bits(mods: &mut [bool], func: &[bool], size: usize, codewords: &[u8]) {
    let mut bit_idx = 0usize;
    let total_bits = codewords.len() * 8;
    let mut upward = true;
    let mut right = size as isize - 1;

    while right >= 1 {
        if right == 6 {
            right -= 1; // Skip vertical timing column
        }
        for vert in 0..size {
            let y = if upward { size - 1 - vert } else { vert };
            for dx in 0..2isize {
                let x = (right - dx) as usize;
                let idx = y * size + x;
                if !func[idx] {
                    let dark = if bit_idx < total_bits {
                        let cw = codewords[bit_idx / 8];
                        ((cw >> (7 - (bit_idx % 8))) & 1) != 0
                    } else {
                        false
                    };
                    mods[idx] = dark;
                    bit_idx += 1;
                }
            }
        }
        upward = !upward;
        right -= 2;
    }
}

fn apply_mask(mods: &mut [bool], func: &[bool], size: usize, mask: u8) {
    for y in 0..size {
        for x in 0..size {
            let idx = y * size + x;
            if func[idx] {
                continue;
            }
            let invert = match mask {
                0 => (x + y) % 2 == 0,
                1 => y % 2 == 0,
                2 => x % 3 == 0,
                3 => (x + y) % 3 == 0,
                4 => (y / 2 + x / 3) % 2 == 0,
                5 => (x * y) % 2 + (x * y) % 3 == 0,
                6 => ((x * y) % 2 + (x * y) % 3) % 2 == 0,
                7 => ((x + y) % 2 + (x * y) % 3) % 2 == 0,
                _ => false,
            };
            if invert {
                mods[idx] = !mods[idx];
            }
        }
    }
}

fn draw_format_bits(mods: &mut [bool], size: usize, mask: u8) {
    // ECC Level L = 01
    let data = (0b01u32 << 3) | (mask as u32 & 0x7);
    let mut rem = data;
    for _ in 0..10 {
        rem = (rem << 1) ^ (if (rem >> 9) != 0 { 0x537 } else { 0 });
    }
    let bits = ((data << 10) | rem) ^ 0x5412;

    // First copy around top-left finder
    for i in 0..=5 {
        mods[i * size + 8] = ((bits >> i) & 1) != 0;
    }
    mods[7 * size + 8] = ((bits >> 6) & 1) != 0;
    mods[8 * size + 8] = ((bits >> 7) & 1) != 0;
    mods[8 * size + 7] = ((bits >> 8) & 1) != 0;
    for i in 9..15 {
        mods[8 * size + (14 - i)] = ((bits >> i) & 1) != 0;
    }

    // Second copy split across top-right and bottom-left
    for i in 0..8 {
        mods[8 * size + (size - 1 - i)] = ((bits >> i) & 1) != 0;
    }
    for i in 8..15 {
        mods[(size - 15 + i) * size + 8] = ((bits >> i) & 1) != 0;
    }
}

fn draw_version_bits(mods: &mut [bool], size: usize, version: u8) {
    let mut rem = version as u32;
    for _ in 0..12 {
        rem = (rem << 1) ^ (if (rem >> 11) != 0 { 0x1F25 } else { 0 });
    }
    let bits = ((version as u32) << 12) | rem;
    for i in 0..18 {
        let dark = ((bits >> i) & 1) != 0;
        let a = size - 11 + (i % 3);
        let b = i / 3;
        mods[b * size + a] = dark;
        mods[a * size + b] = dark;
    }
}

fn penalty_score(mods: &[bool], size: usize) -> u32 {
    let mut score = 0u32;

    // Rule 1: runs of >= 5 identical modules in rows and columns
    for y in 0..size {
        let mut run_col = mods[y * size];
        let mut run_len = 1u32;
        for x in 1..size {
            let c = mods[y * size + x];
            if c == run_col {
                run_len += 1;
            } else {
                if run_len >= 5 {
                    score += 3 + (run_len - 5);
                }
                run_col = c;
                run_len = 1;
            }
        }
        if run_len >= 5 {
            score += 3 + (run_len - 5);
        }
    }
    for x in 0..size {
        let mut run_col = mods[x];
        let mut run_len = 1u32;
        for y in 1..size {
            let c = mods[y * size + x];
            if c == run_col {
                run_len += 1;
            } else {
                if run_len >= 5 {
                    score += 3 + (run_len - 5);
                }
                run_col = c;
                run_len = 1;
            }
        }
        if run_len >= 5 {
            score += 3 + (run_len - 5);
        }
    }

    // Rule 2: 2x2 blocks of same color
    for y in 0..(size - 1) {
        for x in 0..(size - 1) {
            let c = mods[y * size + x];
            if c == mods[y * size + x + 1]
                && c == mods[(y + 1) * size + x]
                && c == mods[(y + 1) * size + x + 1]
            {
                score += 3;
            }
        }
    }

    // Rule 4: dark/light balance
    let dark = mods.iter().filter(|&&b| b).count();
    let total = size * size;
    let pct_diff = ((dark * 200).abs_diff(total * 100)) / (total * 10);
    score += (pct_diff as u32) * 10;

    score
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn qr_rs_syndrome_zero_and_typical_invite_uri_encodes_cleanly() {
        // Verify RS remainder appends to zero syndrome for multiple EC sizes.
        for ec in [7, 10, 18, 24, 30] {
            let data = b"se64coop-reed-solomon-check-1234567890";
            let rem = rs_remainder(data, ec);
            let mut full = data.to_vec();
            full.extend_from_slice(&rem);
            let check = rs_remainder(&full, ec);
            assert!(check.iter().all(|&b| b == 0), "non-zero RS syndrome for ec={ec}");
        }

        // Typical 180-byte invite URI (needs Version 8-L or 9-L)
        let uri = format!(
            "se64coop://skyrim.example.com:27500/{}?fp={}&w=default",
            "a".repeat(64),
            "b".repeat(64)
        );
        let qr = QrCode::encode_bytes(uri.as_bytes()).expect("encode invite URI");
        assert!((7..=10).contains(&qr.version), "unexpected QR version {}", qr.version);
        assert_eq!(qr.size, (qr.version as usize) * 4 + 17);
        // Top-left finder center 3x3 must be dark, ring around it light, outer 7x7 dark.
        assert!(qr.get(0, 0) && qr.get(6, 0) && qr.get(0, 6) && qr.get(3, 3));
        assert!(!qr.get(1, 1) && !qr.get(5, 5));
        // Dark module fixed at (8, size - 8)
        assert!(qr.get(8, qr.size - 8));

        let rendered = qr.render_utf8_half_blocks(2);
        assert!(rendered.lines().count() >= (qr.size + 4) / 2);
        assert!(rendered.contains('█') && rendered.contains(' '));
    }

    #[test]
    fn client_config_snippet_contains_exact_se64_coop_keys() {
        let inv = InvitePayload {
            token: "0123456789abcdef".into(),
            uri: "se64coop://192.168.1.10:27500/0123456789abcdef?fp=deadbeef&w=tamriel".into(),
            world: "tamriel".into(),
            uses: 2,
            ttl_s: 3600,
            fingerprint: "deadbeef".into(),
        };
        let snippet = format_client_config_snippet(&inv, "Dovahkiin");
        assert!(snippet.contains("invite=se64coop://192.168.1.10:27500/0123456789abcdef?fp=deadbeef&w=tamriel\n"));
        assert!(snippet.contains("world=tamriel\n"));
        assert!(snippet.contains("name=Dovahkiin\n"));
        assert!(snippet.contains("can_be_authority=0\n"));
        assert!(snippet.contains("guest_hz=20\n"));

        let combined = format_invite_output(&inv, true, true, "Dovahkiin").unwrap();
        assert!(combined.contains("--- se64.coop ---"));
        assert!(combined.contains("--- QR Code"));
    }
}
