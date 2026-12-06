//! Configuration: TOML file + `COOP_*` environment overrides, validated at start.
//!
//! Env override: `COOP_<KEY>` sets a top-level key, `COOP_LIMITS__<KEY>` a key in `[limits]`.
//! Values are parsed as TOML literals first (numbers, booleans), otherwise taken as strings.

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use std::net::SocketAddr;
use std::path::{Path, PathBuf};

/// Per-world death handling mode (COOP-PLAN §6.7).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DeathMode {
    #[default]
    Revive,
    VanillaRespawn,
}

impl DeathMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            DeathMode::Revive => "revive",
            DeathMode::VanillaRespawn => "vanilla_respawn",
        }
    }

    pub fn parse(s: &str) -> Result<Self> {
        match s {
            "revive" => Ok(DeathMode::Revive),
            "vanilla_respawn" => Ok(DeathMode::VanillaRespawn),
            other => bail!("invalid death_mode '{other}' (expected 'revive' or 'vanilla_respawn')"),
        }
    }
}

/// Per-world configurable gameplay settings persisted in `world.json` (COOP-PLAN §2.4, §6.7).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct WorldSettings {
    pub death_mode: DeathMode,
    /// Bleedout duration in seconds (default 90, clamped 10..=600).
    pub bleedout_s: u32,
    /// Gold penalty percentage on individual respawn (default 10, range 0..=100; user decision 12).
    pub respawn_gold_penalty_pct: u8,
    /// Soft-leash distance threshold from region lead/anchor in game units (default 12288.0 ≈ 3 exterior cells).
    pub leash_radius_units: f32,
    /// Soft-leash warning countdown before frozen-view in seconds (default 30, range 5..=300).
    pub leash_warn_s: u32,
}

impl Default for WorldSettings {
    fn default() -> Self {
        Self {
            death_mode: DeathMode::Revive,
            bleedout_s: 90,
            respawn_gold_penalty_pct: 10,
            leash_radius_units: 12288.0,
            leash_warn_s: 30,
        }
    }
}

/// Partial live update payload for `POST /worlds/{name}/settings`.
#[derive(Clone, Debug, Default, Deserialize)]
pub struct WorldSettingsPatch {
    pub death_mode: Option<String>,
    pub bleedout_s: Option<u32>,
    pub respawn_gold_penalty_pct: Option<u8>,
    pub leash_radius_units: Option<f32>,
    pub leash_warn_s: Option<u32>,
}

impl WorldSettings {
    /// Clamp / sanitize values loaded from disk so older or edited `world.json` files stay safe.
    pub fn sanitize(&mut self) {
        self.bleedout_s = self.bleedout_s.clamp(10, 600);
        self.respawn_gold_penalty_pct = self.respawn_gold_penalty_pct.min(100);
        if !(self.leash_radius_units.is_finite() && self.leash_radius_units > 0.0) {
            self.leash_radius_units = 12288.0;
        } else {
            self.leash_radius_units = self.leash_radius_units.clamp(256.0, 500_000.0);
        }
        self.leash_warn_s = self.leash_warn_s.clamp(5, 300);
    }

    /// Validate and apply a live admin patch atomically (leaving `self` untouched on error).
    pub fn apply_patch(&mut self, p: &WorldSettingsPatch) -> Result<()> {
        let mut next = self.clone();
        if let Some(ref dm) = p.death_mode {
            next.death_mode = DeathMode::parse(dm)?;
        }
        if let Some(bs) = p.bleedout_s {
            next.bleedout_s = bs.clamp(10, 600);
        }
        if let Some(pct) = p.respawn_gold_penalty_pct {
            if pct > 100 {
                bail!("respawn_gold_penalty_pct must be 0..=100 (got {pct})");
            }
            next.respawn_gold_penalty_pct = pct;
        }
        if let Some(rad) = p.leash_radius_units {
            if !(rad.is_finite() && (256.0..=500_000.0).contains(&rad)) {
                bail!("leash_radius_units must be finite and within 256..=500000 (got {rad})");
            }
            next.leash_radius_units = rad;
        }
        if let Some(ws) = p.leash_warn_s {
            if !(5..=300).contains(&ws) {
                bail!("leash_warn_s must be 5..=300 (got {ws})");
            }
            next.leash_warn_s = ws;
        }
        *self = next;
        Ok(())
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields, default)]
pub struct Limits {
    pub datagrams_per_s: f64,
    pub datagram_burst: f64,
    pub world_per_s: f64,
    pub world_burst: f64,
    pub chat_per_s: f64,
    pub chat_burst: f64,
    pub control_per_s: f64,
    pub control_burst: f64,
    pub bytes_per_s: f64,
    pub bytes_burst: f64,
    /// Separate budget for blob chunks on bulk streams (uploads).
    pub bulk_bytes_per_s: f64,
    pub bulk_bytes_burst: f64,
    /// Kick when the strike score reaches this value.
    pub max_strikes: f64,
    /// Strike score decay per second.
    pub strike_decay_per_s: f64,
    /// Outbound reliable queue per member; a full queue kicks the slow consumer.
    pub send_queue: usize,
}

impl Default for Limits {
    fn default() -> Self {
        Limits {
            datagrams_per_s: 160.0,
            datagram_burst: 300.0,
            world_per_s: 50.0,
            world_burst: 100.0,
            chat_per_s: 2.0,
            chat_burst: 5.0,
            control_per_s: 10.0,
            control_burst: 20.0,
            bytes_per_s: 65536.0,
            bytes_burst: 131072.0,
            bulk_bytes_per_s: 1024.0 * 1024.0,
            bulk_bytes_burst: 2.0 * 1024.0 * 1024.0,
            max_strikes: 50.0,
            strike_decay_per_s: 1.0,
            send_queue: 2048,
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields, default)]
pub struct Config {
    /// UDP address of the QUIC endpoint (the single published port).
    pub listen: String,
    /// Admin HTTP endpoint. Must be loopback.
    pub admin_listen: String,
    /// Address written into invite URIs (what clients dial). Default: listen with 0.0.0.0 -> 127.0.0.1.
    pub public_addr: Option<String>,
    pub data_dir: PathBuf,
    /// Optional second path for backups (S2; not used by S0/S1 code yet).
    pub backup_dir: Option<PathBuf>,
    /// World created on first start if no world exists; Hello.world empty = this world.
    pub default_world: String,
    /// Max players online at the same time in one world (a world-host does not count).
    pub max_players: u32,
    /// Max registered (invited) players on this server.
    pub max_registered_players: u32,
    /// Graceful hand-over deadline: the old authority must send AuthorityReleased within this.
    pub handover_graceful_s: u64,
    /// A non-forced hand-over (better device / world-host) waits while the authority reports a busy scene.
    pub scene_defer_max_s: u64,
    /// Snapshot retention: newest N kept (daily/weekly tiers are S2).
    pub keep_snapshots: u32,
    pub keep_character_revs: u32,
    /// Backup retention: newest N backups kept per world.
    pub keep_backups: u32,
    pub snapshot_max_bytes: u64,
    pub character_max_bytes: u64,
    /// Optional hex prefix every snapshot upload must start with (header magic sanity check).
    pub snapshot_magic_hex: String,
    /// When `true`, reject snapshot uploads that are not valid Skyrim SE `TESV_SAVEGAME` `.ess` files.
    /// When `false` (default), synthetic blobs pass while any `TESV_SAVEGAME`-prefixed upload is
    /// still strictly validated via `coop-ess`.
    pub strict_ess_snapshots: bool,
    /// In-memory + on-disk delta tail limit since the newest snapshot.
    pub max_delta_tail: usize,
    /// Shared-container lease idle timeout.
    pub container_lease_idle_s: u64,
    /// Shared-NPC dialogue lock idle timeout (COOP-PLAN §2.2b).
    pub dialogue_lock_idle_s: u64,
    /// Partial uploads untouched this long are deleted.
    pub upload_expiry_s: u64,
    /// File holding the privileged world-host credential. None = world-hosts disabled.
    pub world_host_token_file: Option<PathBuf>,
    /// QUIC idle timeout = authority crash detection time (plan: authority_timeout_s = 5).
    pub idle_timeout_s: u64,
    pub keep_alive_ms: u64,
    /// Default: <data_dir>/tls/cert.pem (generated self-signed on first start).
    pub tls_cert: Option<PathBuf>,
    pub tls_key: Option<PathBuf>,
    /// File holding the admin bearer token (Docker secret). None = admin write API disabled.
    pub admin_token_file: Option<PathBuf>,
    pub log_level: String,
    /// "json" or "text".
    pub log_format: String,
    pub persist_interval_s: u64,
    /// New (address-validated) connections per source IP per minute.
    pub conn_per_ip_per_min: u32,
    /// QUIC address validation via Retry tokens (anti-amplification).
    pub require_retry: bool,
    pub limits: Limits,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            listen: "0.0.0.0:27500".into(),
            admin_listen: "127.0.0.1:9100".into(),
            public_addr: None,
            data_dir: PathBuf::from("/data"),
            backup_dir: None,
            default_world: "default".into(),
            max_players: 4,
            max_registered_players: 64,
            handover_graceful_s: 10,
            scene_defer_max_s: 60,
            keep_snapshots: 20,
            keep_character_revs: 50,
            keep_backups: 10,
            snapshot_max_bytes: 100 * 1024 * 1024,
            character_max_bytes: 1024 * 1024,
            snapshot_magic_hex: String::new(),
            strict_ess_snapshots: false,
            max_delta_tail: 200_000,
            container_lease_idle_s: 60,
            dialogue_lock_idle_s: 120,
            upload_expiry_s: 86400,
            world_host_token_file: None,
            idle_timeout_s: 20,
            keep_alive_ms: 3000,
            tls_cert: None,
            tls_key: None,
            admin_token_file: None,
            log_level: "info".into(),
            log_format: "json".into(),
            persist_interval_s: 30,
            conn_per_ip_per_min: 12,
            require_retry: true,
            limits: Limits::default(),
        }
    }
}

fn env_value(raw: &str) -> toml::Value {
    // Parse as a TOML literal (number/bool/array); fall back to a plain string.
    match format!("v = {raw}").parse::<toml::Table>() {
        Ok(mut t) => t.remove("v").unwrap_or(toml::Value::String(raw.into())),
        Err(_) => toml::Value::String(raw.into()),
    }
}

impl Config {
    /// Load from `path` (missing file = defaults) and apply `COOP_*` overrides from `env`.
    pub fn load_with_env(path: Option<&Path>, env: impl Iterator<Item = (String, String)>) -> Result<Config> {
        let mut table = toml::Table::new();
        if let Some(p) = path {
            match std::fs::read_to_string(p) {
                Ok(s) => table = s.parse::<toml::Table>().with_context(|| format!("parse {}", p.display()))?,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
                Err(e) => return Err(e).with_context(|| format!("read {}", p.display())),
            }
        }
        for (k, v) in env {
            let Some(rest) = k.strip_prefix("COOP_") else { continue };
            if rest.is_empty() {
                continue;
            }
            let rest = rest.to_ascii_lowercase();
            if let Some(sub) = rest.strip_prefix("limits__") {
                let lim = table
                    .entry("limits")
                    .or_insert_with(|| toml::Value::Table(toml::Table::new()));
                if let toml::Value::Table(t) = lim {
                    t.insert(sub.to_string(), env_value(&v));
                }
            } else {
                // Keys holding strings must stay strings even if they look like numbers.
                let val = match rest.as_str() {
                    "listen" | "admin_listen" | "public_addr" | "data_dir" | "backup_dir" | "default_world" | "snapshot_magic_hex" | "world_host_token_file" | "tls_cert"
                    | "tls_key" | "admin_token_file" | "log_level" | "log_format" => toml::Value::String(v),
                    _ => env_value(&v),
                };
                table.insert(rest, val);
            }
        }
        let cfg: Config = toml::Value::Table(table).try_into().context("config fields")?;
        cfg.validate()?;
        Ok(cfg)
    }

    pub fn load(path: Option<&Path>) -> Result<Config> {
        Self::load_with_env(path, std::env::vars())
    }

    pub fn validate(&self) -> Result<()> {
        let _: SocketAddr = self.listen.parse().context("listen must be ip:port")?;
        let admin: SocketAddr = self.admin_listen.parse().context("admin_listen must be ip:port")?;
        if !admin.ip().is_loopback() {
            bail!("admin_listen must be a loopback address (got {admin})");
        }
        coop_proto::validate::world_name(&self.default_world)
            .map_err(|_| anyhow::anyhow!("default_world: 1-32 chars of a-z 0-9 _ -"))?;
        if self.max_registered_players < self.max_players || self.max_registered_players > 4096 {
            bail!("max_registered_players must be >= max_players and <= 4096");
        }
        if self.keep_snapshots == 0 || self.keep_character_revs == 0 || self.keep_backups == 0 {
            bail!("keep_snapshots / keep_character_revs / keep_backups must be >= 1");
        }
        if self.handover_graceful_s == 0 || self.container_lease_idle_s == 0 || self.dialogue_lock_idle_s == 0 {
            bail!("handover_graceful_s / container_lease_idle_s / dialogue_lock_idle_s must be > 0");
        }
        if hex::decode(&self.snapshot_magic_hex).is_err() {
            bail!("snapshot_magic_hex must be hex");
        }
        if self.max_delta_tail == 0 {
            bail!("max_delta_tail must be > 0");
        }
        if !(1..=4).contains(&self.max_players) {
            bail!("max_players must be 1..=4");
        }
        if self.idle_timeout_s == 0 || self.idle_timeout_s > 60 {
            bail!("idle_timeout_s must be 1..=60");
        }
        if self.keep_alive_ms == 0 || self.keep_alive_ms >= self.idle_timeout_s * 1000 {
            bail!("keep_alive_ms must be > 0 and below the idle timeout");
        }
        if !matches!(self.log_format.as_str(), "json" | "text") {
            bail!("log_format must be json or text");
        }
        if self.persist_interval_s == 0 {
            bail!("persist_interval_s must be > 0");
        }
        let l = &self.limits;
        for (n, v) in [
            ("datagrams_per_s", l.datagrams_per_s),
            ("world_per_s", l.world_per_s),
            ("chat_per_s", l.chat_per_s),
            ("control_per_s", l.control_per_s),
            ("bytes_per_s", l.bytes_per_s),
            ("bulk_bytes_per_s", l.bulk_bytes_per_s),
            ("max_strikes", l.max_strikes),
        ] {
            if !(v.is_finite() && v > 0.0) {
                bail!("limits.{n} must be > 0");
            }
        }
        if l.send_queue < 16 {
            bail!("limits.send_queue must be >= 16");
        }
        Ok(())
    }

    pub fn cert_path(&self) -> PathBuf {
        self.tls_cert.clone().unwrap_or_else(|| self.data_dir.join("tls/cert.pem"))
    }
    pub fn key_path(&self) -> PathBuf {
        self.tls_key.clone().unwrap_or_else(|| self.data_dir.join("tls/key.pem"))
    }
    pub fn public_addr(&self, bound: SocketAddr) -> String {
        if let Some(p) = &self.public_addr {
            return p.clone();
        }
        if bound.ip().is_unspecified() {
            format!("127.0.0.1:{}", bound.port())
        } else {
            bound.to_string()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn env(v: &[(&str, &str)]) -> impl Iterator<Item = (String, String)> {
        v.iter().map(|(a, b)| (a.to_string(), b.to_string())).collect::<Vec<_>>().into_iter()
    }

    #[test]
    fn defaults_valid() {
        Config::default().validate().unwrap();
    }

    #[test]
    fn env_overrides() {
        let c = Config::load_with_env(
            None,
            env(&[
                ("COOP_MAX_PLAYERS", "2"),
                ("COOP_LIMITS__CHAT_PER_S", "4.5"),
                ("COOP_DEFAULT_WORLD", "123"),
                ("COOP_STRICT_ESS_SNAPSHOTS", "true"),
                ("HOME", "/x"),
            ]),
        )
        .unwrap();
        assert_eq!(c.max_players, 2);
        assert_eq!(c.limits.chat_per_s, 4.5);
        assert_eq!(c.default_world, "123");
        assert!(c.strict_ess_snapshots);
        assert!(!Config::default().strict_ess_snapshots);
    }

    #[test]
    fn rejects_bad() {
        assert!(Config::load_with_env(None, env(&[("COOP_ADMIN_LISTEN", "0.0.0.0:9100")])).is_err());
        assert!(Config::load_with_env(None, env(&[("COOP_MAX_PLAYERS", "5")])).is_err());
        assert!(Config::load_with_env(None, env(&[("COOP_BOGUS", "1")])).is_err());
    }

    #[test]
    fn world_settings_defaults_clamp_and_validation() {
        let mut s = WorldSettings::default();
        assert_eq!(s.death_mode, DeathMode::Revive);
        assert_eq!(s.bleedout_s, 90);
        assert_eq!(s.respawn_gold_penalty_pct, 10);
        assert_eq!(s.leash_radius_units, 12288.0);
        assert_eq!(s.leash_warn_s, 30);

        // Bleedout clamps into 10..=600, valid penalty & death mode accepted.
        s.apply_patch(&WorldSettingsPatch {
            death_mode: Some("vanilla_respawn".into()),
            bleedout_s: Some(3),
            respawn_gold_penalty_pct: Some(15),
            leash_radius_units: Some(8192.0),
            leash_warn_s: Some(10),
        })
        .unwrap();
        assert_eq!(s.death_mode, DeathMode::VanillaRespawn);
        assert_eq!(s.bleedout_s, 10);
        assert_eq!(s.respawn_gold_penalty_pct, 15);
        assert_eq!(s.leash_radius_units, 8192.0);
        assert_eq!(s.leash_warn_s, 10);

        s.apply_patch(&WorldSettingsPatch { bleedout_s: Some(9999), ..Default::default() })
            .unwrap();
        assert_eq!(s.bleedout_s, 600);

        // Invalid patches leave state untouched.
        assert!(s
            .apply_patch(&WorldSettingsPatch { death_mode: Some("bogus".into()), ..Default::default() })
            .is_err());
        assert!(s
            .apply_patch(&WorldSettingsPatch { respawn_gold_penalty_pct: Some(101), ..Default::default() })
            .is_err());
        assert!(s
            .apply_patch(&WorldSettingsPatch { leash_warn_s: Some(2), ..Default::default() })
            .is_err());
        assert!(s
            .apply_patch(&WorldSettingsPatch { leash_radius_units: Some(f32::NAN), ..Default::default() })
            .is_err());
        assert_eq!(s.respawn_gold_penalty_pct, 15);
    }

    proptest::proptest! {
        #[test]
        fn config_parser_arbitrary_text_never_panics(s in ".{0,400}") {
            let dir = std::env::temp_dir().join(format!("coopcfg-{}", std::process::id()));
            let _ = std::fs::create_dir_all(&dir);
            let p = dir.join("c.toml");
            std::fs::write(&p, &s).unwrap();
            let _ = Config::load_with_env(Some(&p), std::iter::empty());
        }
    }
}
