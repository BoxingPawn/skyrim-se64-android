//! Counters, gauges and a relay-latency histogram, rendered as Prometheus text.

use std::fmt::Write;
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};

/// Upper bounds (microseconds) of the server-added latency histogram.
pub const LAT_BUCKETS_US: [u64; 11] = [25, 50, 100, 200, 400, 800, 1600, 3200, 5000, 10000, u64::MAX];

macro_rules! counters {
    ($($name:ident),* $(,)?) => {
        #[derive(Default)]
        pub struct Metrics {
            $(pub $name: AtomicU64,)*
            pub relay_latency: [AtomicU64; 11],
            pub relay_latency_sum_us: AtomicU64,
        }
        impl Metrics {
            fn counters(&self) -> Vec<(&'static str, u64)> {
                vec![$((stringify!($name), self.$name.load(Relaxed))),*]
            }
        }
    };
}

counters! {
    connections_total, connections_refused_ip_limit, rejects_total, joins_total, resumes_total,
    disconnects_total, kicks_total, datagrams_in, datagrams_out, datagrams_dropped_interest,
    datagrams_invalid, reliable_in, reliable_out, rate_limited_drops, authority_rejects,
    protocol_errors, clock_pongs, authority_changes, blob_commits, blob_bytes_in, blob_bytes_out,
    deltas_stored, snapshots_persisted, members_online, reliable_dropped,
    grants_enqueued, grants_acked, backups_created, rollbacks_total,
    ess_snapshots_verified, ess_snapshots_rejected,
    character_swap_rejects,
    party_wipes_total, leash_warnings_total, dialogue_locks_granted, system_chats_sent,
    bg3_dialogue_sessions_started, bg3_dialogue_lines_relayed, bg3_dialogue_votes_cast,
}

impl Metrics {
    pub fn inc(c: &AtomicU64) {
        c.fetch_add(1, Relaxed);
    }
    pub fn add(c: &AtomicU64, n: u64) {
        c.fetch_add(n, Relaxed);
    }
    pub fn observe_relay_us(&self, us: u64) {
        let i = LAT_BUCKETS_US.iter().position(|&b| us <= b).unwrap_or(LAT_BUCKETS_US.len() - 1);
        self.relay_latency[i].fetch_add(1, Relaxed);
        self.relay_latency_sum_us.fetch_add(us, Relaxed);
    }
    /// Upper bound (us) of the bucket holding the given quantile.
    pub fn relay_quantile_us(&self, q: f64) -> Option<u64> {
        let counts: Vec<u64> = self.relay_latency.iter().map(|c| c.load(Relaxed)).collect();
        let total: u64 = counts.iter().sum();
        if total == 0 {
            return None;
        }
        let target = (q * total as f64).ceil() as u64;
        let mut acc = 0;
        for (i, c) in counts.iter().enumerate() {
            acc += c;
            if acc >= target {
                return Some(LAT_BUCKETS_US[i]);
            }
        }
        None
    }
    pub fn relay_count(&self) -> u64 {
        self.relay_latency.iter().map(|c| c.load(Relaxed)).sum()
    }
    /// Share of relayed datagrams that took more than `us`.
    pub fn relay_share_above(&self, us: u64) -> f64 {
        let total = self.relay_count();
        if total == 0 {
            return 0.0;
        }
        let above: u64 = LAT_BUCKETS_US
            .iter()
            .zip(self.relay_latency.iter())
            .filter(|(b, _)| **b > us)
            .map(|(_, c)| c.load(Relaxed))
            .sum();
        above as f64 / total as f64
    }

    pub fn render(&self, extra: &[(&str, u64)]) -> String {
        let mut s = String::new();
        for (n, v) in self.counters().into_iter().chain(extra.iter().copied()) {
            let kind = if n == "members_online" || n.starts_with("worlds") { "gauge" } else { "counter" };
            let _ = writeln!(s, "# TYPE se64coop_{n} {kind}\nse64coop_{n} {v}");
        }
        let _ = writeln!(s, "# TYPE se64coop_relay_latency_us histogram");
        let mut acc = 0;
        for (i, b) in LAT_BUCKETS_US.iter().enumerate() {
            acc += self.relay_latency[i].load(Relaxed);
            let le = if *b == u64::MAX { "+Inf".to_string() } else { b.to_string() };
            let _ = writeln!(s, "se64coop_relay_latency_us_bucket{{le=\"{le}\"}} {acc}");
        }
        let _ = writeln!(s, "se64coop_relay_latency_us_sum {}", self.relay_latency_sum_us.load(Relaxed));
        let _ = writeln!(s, "se64coop_relay_latency_us_count {acc}");
        s
    }
}
