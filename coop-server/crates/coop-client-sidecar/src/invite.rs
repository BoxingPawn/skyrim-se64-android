//! Strict `se64coop://` invite URI & `se64.coop` config file parser matching
//! `coop_invite_uri64.h` byte-for-byte in validation rules.

use anyhow::{bail, Context, Result};
use std::path::Path;

pub const URI_SCHEME: &str = "se64coop://";
pub const URI_MAX_LEN: usize = 512;
pub const HOST_MAX: usize = 127;
pub const TOKEN_MAX: usize = 64;
pub const WORLD_MAX: usize = 63;
pub const NAME_MAX: usize = 24;
pub const CONFIG_MAX_BYTES: usize = 4096;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ParsedInvite {
    pub host: String,
    pub port: u16,
    pub is_ipv6: bool,
    pub invite_token: String,
    pub fingerprint: String,
    pub fp_bytes: [u8; 32],
    pub world: String,
    pub has_explicit_world: bool,
}

impl ParsedInvite {
    pub fn addr(&self) -> String {
        if self.is_ipv6 {
            format!("[{}]:{}", self.host, self.port)
        } else {
            format!("{}:{}", self.host, self.port)
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CoopFileConfig {
    pub invite: Option<ParsedInvite>,
    pub world: Option<String>,
    pub name: Option<String>,
    pub socket: Option<String>,
    pub can_be_authority: Option<bool>,
}

fn has_ctrl(s: &str) -> bool {
    s.bytes().any(|b| b < 0x20 || b == 0x7f)
}

fn valid_world(s: &str) -> bool {
    if s.is_empty() || s.len() > WORLD_MAX {
        return false;
    }
    if s.starts_with('.') || s.ends_with('.') {
        return false;
    }
    s.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c, b'_' | b'-' | b'.'))
}

fn valid_token(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= TOKEN_MAX
        && s.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c, b'-' | b'_'))
}

fn valid_host(s: &str, is_ipv6: bool) -> bool {
    if s.is_empty() || s.len() > HOST_MAX {
        return false;
    }
    if is_ipv6 {
        let mut has_colon = false;
        for b in s.bytes() {
            if !(b.is_ascii_hexdigit() || b == b':' || b == b'.') {
                return false;
            }
            if b == b':' {
                has_colon = true;
            }
        }
        return has_colon;
    }
    if s.starts_with('.') || s.starts_with('-') || s.ends_with('.') || s.ends_with('-') {
        return false;
    }
    let bytes = s.as_bytes();
    for (i, &b) in bytes.iter().enumerate() {
        if !(b.is_ascii_alphanumeric() || b == b'.' || b == b'-') {
            return false;
        }
        if b == b'.' && i > 0 && bytes[i - 1] == b'.' {
            return false;
        }
    }
    true
}

fn parse_fp(s: &str) -> Result<([u8; 32], String)> {
    if s.len() != 64 {
        bail!("fingerprint must be 64 hex chars");
    }
    let bytes = hex::decode(s).context("fingerprint must be valid hex")?;
    let arr: [u8; 32] = bytes.try_into().map_err(|_| anyhow::anyhow!("fingerprint must be 32 bytes"))?;
    Ok((arr, hex::encode(arr)))
}

fn parse_port(s: &str) -> Result<u16> {
    if s.is_empty() || s.len() > 5 || s.starts_with('0') || !s.bytes().all(|b| b.is_ascii_digit()) {
        bail!("invalid port '{s}'");
    }
    let p: u16 = s.parse().context("port out of range")?;
    if p == 0 {
        bail!("port 0 not allowed");
    }
    Ok(p)
}

/// Strictly parse:
///   `se64coop://<host>:<port>/<invite_token>?fp=<64-hex>[&w=<world>][#certsha=<64-hex>]`
/// or:
///   `se64coop://<host>:<port>/<invite_token>[?w=<world>]#certsha=<64-hex>`
pub fn parse_invite_uri(raw: &str) -> Result<ParsedInvite> {
    let uri = raw.trim();
    if uri.len() > URI_MAX_LEN {
        bail!("invite URI exceeds {URI_MAX_LEN} bytes");
    }
    if has_ctrl(uri) || uri.contains(' ') {
        bail!("invite URI contains control characters or spaces");
    }
    let rest = uri.strip_prefix(URI_SCHEME).context("invite URI must start with se64coop://")?;
    let (authority, after_slash) = rest.split_once('/').context("invite URI missing '/' before token")?;
    if authority.is_empty() || authority.contains('@') || authority.contains('?') || authority.contains('#') {
        bail!("invalid authority in invite URI");
    }

    let (host, port_str, is_ipv6) = if let Some(inner) = authority.strip_prefix('[') {
        let (h, after_rb) = inner.split_once(']').context("unterminated IPv6 bracket")?;
        let p = after_rb.strip_prefix(':').context("missing ':port' after IPv6 host")?;
        (h, p, true)
    } else {
        let (h, p) = authority.split_once(':').context("missing ':port' in invite URI")?;
        if p.contains(':') {
            bail!("extra ':' in non-bracketed host");
        }
        (h, p, false)
    };

    if !valid_host(host, is_ipv6) {
        bail!("invalid host '{host}'");
    }
    let port = parse_port(port_str)?;

    let (pre_hash, frag_opt) = match after_slash.split_once('#') {
        Some((a, f)) => (a, Some(f)),
        None => (after_slash, None),
    };
    let (token, query_opt) = match pre_hash.split_once('?') {
        Some((t, q)) => (t, Some(q)),
        None => (pre_hash, None),
    };
    if !valid_token(token) {
        bail!("invalid invite token");
    }

    let mut fp_pair: Option<([u8; 32], String)> = None;
    let mut world: Option<String> = None;

    if let Some(q) = query_opt {
        if q.is_empty() {
            bail!("empty query string in invite URI");
        }
        for kv in q.split('&') {
            let (k, v) = kv.split_once('=').context("malformed query parameter")?;
            match k {
                "fp" => {
                    let parsed = parse_fp(v)?;
                    if let Some((prev, _)) = &fp_pair {
                        if *prev != parsed.0 {
                            bail!("conflicting fp values in invite URI");
                        }
                    }
                    fp_pair = Some(parsed);
                }
                "w" => {
                    if !valid_world(v) {
                        bail!("invalid world name '{v}'");
                    }
                    if world.is_some() {
                        bail!("duplicate world parameter");
                    }
                    world = Some(v.to_string());
                }
                _ => bail!("unknown query parameter '{k}'"),
            }
        }
    }

    if let Some(frag) = frag_opt {
        let hex_str = frag.strip_prefix("certsha=").context("fragment must be #certsha=<64-hex>")?;
        let parsed = parse_fp(hex_str)?;
        if let Some((prev, _)) = &fp_pair {
            if *prev != parsed.0 {
                bail!("conflicting ?fp= and #certsha= fingerprints");
            }
        }
        fp_pair = Some(parsed);
    }

    let (fp_bytes, fingerprint) = fp_pair.context("invite URI missing ?fp= or #certsha=")?;
    let has_explicit_world = world.is_some();
    let world = world.unwrap_or_else(|| "default".to_string());

    Ok(ParsedInvite {
        host: host.to_string(),
        port,
        is_ipv6,
        invite_token: token.to_string(),
        fingerprint,
        fp_bytes,
        world,
        has_explicit_world,
    })
}

/// Resolve an invite argument that may be either a literal `se64coop://...` URI or `@<path>`.
pub fn resolve_invite_arg(arg: &str) -> Result<ParsedInvite> {
    let raw = if let Some(path) = arg.strip_prefix('@') {
        std::fs::read_to_string(path).with_context(|| format!("read invite file {path}"))?
    } else {
        arg.to_string()
    };
    parse_invite_uri(&raw)
}

/// Parse a `se64.coop` key=value config file (matching `coop_invite_uri64.h`).
pub fn parse_coop_config_str(buf: &str) -> Result<CoopFileConfig> {
    if buf.len() > CONFIG_MAX_BYTES {
        bail!("se64.coop exceeds {CONFIG_MAX_BYTES} bytes");
    }
    let mut cfg = CoopFileConfig::default();
    let mut explicit_world = false;

    for raw_line in buf.lines() {
        if raw_line.bytes().any(|b| (b < 0x20 && b != b'\t' && b != b'\r') || b == 0x7f) {
            bail!("control character in se64.coop");
        }
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let (k, v) = line.split_once('=').context("expected key=value line in se64.coop")?;
        let k = k.trim();
        let v = v.trim();
        match k {
            "invite" => {
                let inv = parse_invite_uri(v)?;
                if !explicit_world {
                    cfg.world = Some(inv.world.clone());
                }
                cfg.invite = Some(inv);
            }
            "world" => {
                if !valid_world(v) {
                    bail!("invalid world '{v}' in se64.coop");
                }
                cfg.world = Some(v.to_string());
                explicit_world = true;
            }
            "name" => {
                if v.is_empty() || v.len() > NAME_MAX || has_ctrl(v) {
                    bail!("invalid display name in se64.coop");
                }
                cfg.name = Some(v.to_string());
            }
            "socket" => {
                if v.is_empty() || v.len() >= 108 || has_ctrl(v) {
                    bail!("invalid socket path in se64.coop");
                }
                cfg.socket = Some(v.to_string());
            }
            "can_be_authority" => match v {
                "0" => cfg.can_be_authority = Some(false),
                "1" => cfg.can_be_authority = Some(true),
                _ => bail!("can_be_authority must be 0 or 1"),
            },
            // Recognized C-client keys accepted silently by sidecar
            "guest_hz" | "hud" | "retroid_lod" | "interp_delay_ms" | "snap_units" | "active_actors" => {}
            other => {
                tracing::debug!(key = other, "ignoring unrecognized C-client key in se64.coop");
            }
        }
    }
    Ok(cfg)
}

pub fn load_coop_config_file(path: &Path) -> Result<CoopFileConfig> {
    let raw = std::fs::read_to_string(path).with_context(|| format!("read {}", path.display()))?;
    parse_coop_config_str(&raw)
}

#[cfg(test)]
mod tests {
    use super::*;

    const FP: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const FP_UPPER: &str = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";

    #[test]
    fn parses_query_and_fragment_and_ipv6() {
        let u = parse_invite_uri(&format!("se64coop://coop-server:27500/tok_123?fp={FP_UPPER}&w=tamriel")).unwrap();
        assert_eq!(u.addr(), "coop-server:27500");
        assert_eq!(u.invite_token, "tok_123");
        assert_eq!(u.fingerprint, FP);
        assert_eq!(u.world, "tamriel");

        let v6 = parse_invite_uri(&format!("se64coop://[::1]:27500/abc?w=sky#certsha={FP}")).unwrap();
        assert!(v6.is_ipv6);
        assert_eq!(v6.addr(), "[::1]:27500");
        assert_eq!(v6.world, "sky");
        assert_eq!(v6.fingerprint, FP);

        // Matching ?fp and #certsha accepted
        assert!(parse_invite_uri(&format!("se64coop://127.0.0.1:27500/t?fp={FP}#certsha={FP_UPPER}")).is_ok());
    }

    #[test]
    fn rejects_malformed_uris() {
        let bad_fp = "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
        assert!(parse_invite_uri(&format!("https://127.0.0.1:27500/t?fp={FP}")).is_err());
        assert!(parse_invite_uri(&format!("se64coop://127.0.0.1:0/t?fp={FP}")).is_err());
        assert!(parse_invite_uri(&format!("se64coop://127.0.0.1:27500/t?fp={FP}#certsha={bad_fp}")).is_err());
        assert!(parse_invite_uri("se64coop://127.0.0.1:27500/t").is_err());
        assert!(parse_invite_uri(&format!("se64coop://user@127.0.0.1:27500/t?fp={FP}")).is_err());
    }

    #[test]
    fn parses_se64_coop_config() {
        let cfg = parse_coop_config_str(&format!(
            "# comment\ninvite = se64coop://10.0.0.1:27500/abc?fp={FP}&w=tamriel\nname = Nord\nsocket = /tmp/c.sock\nguest_hz = 20\nhud = 1\nactive_actors = 1\nfuture_client_opt = 42\n"
        ))
        .unwrap();
        assert_eq!(cfg.world.as_deref(), Some("tamriel"));
        assert_eq!(cfg.name.as_deref(), Some("Nord"));
        assert_eq!(cfg.socket.as_deref(), Some("/tmp/c.sock"));
        assert_eq!(cfg.invite.unwrap().addr(), "10.0.0.1:27500");
    }
}
