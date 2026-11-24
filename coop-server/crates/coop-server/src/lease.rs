//! Authority lease election (pure). Order: world-host > pinned preferred authority >
//! device_score > longest online > lowest player id. `can_be_authority=false` never wins.

use std::time::Instant;

#[derive(Clone, Debug)]
pub struct Candidate {
    pub player_id: u32,
    pub world_host: bool,
    pub pinned: bool,
    pub device_score: u32,
    pub can_be_authority: bool,
    pub online_since: Instant,
}

pub fn elect<'a>(cands: impl IntoIterator<Item = &'a Candidate>, exclude: Option<u32>) -> Option<u32> {
    cands
        .into_iter()
        .filter(|c| c.can_be_authority && Some(c.player_id) != exclude)
        .min_by(|a, b| {
            b.world_host
                .cmp(&a.world_host)
                .then(b.pinned.cmp(&a.pinned))
                .then(b.device_score.cmp(&a.device_score))
                .then(a.online_since.cmp(&b.online_since))
                .then(a.player_id.cmp(&b.player_id))
        })
        .map(|c| c.player_id)
}

/// True if `newcomer` should take the lease from `holder` by a graceful hand-over.
/// Device score needs a clear margin so two similar devices do not ping-pong.
pub fn should_preempt(holder: &Candidate, newcomer: &Candidate) -> bool {
    if !newcomer.can_be_authority {
        return false;
    }
    if newcomer.world_host != holder.world_host {
        return newcomer.world_host;
    }
    if newcomer.pinned != holder.pinned {
        return newcomer.pinned;
    }
    newcomer.device_score > holder.device_score.saturating_add(holder.device_score / 4).max(holder.device_score + 50)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    fn c(id: u32, host: bool, pin: bool, score: u32, can: bool, age_s: u64) -> Candidate {
        Candidate {
            player_id: id,
            world_host: host,
            pinned: pin,
            device_score: score,
            can_be_authority: can,
            online_since: Instant::now() - Duration::from_secs(age_s),
        }
    }

    #[test]
    fn election_order() {
        let v = vec![c(1, false, false, 100, true, 50), c(2, false, false, 300, true, 10), c(3, false, true, 50, true, 5)];
        assert_eq!(elect(&v, None), Some(3), "pinned wins");
        let v2 = vec![c(1, false, false, 100, true, 50), c(2, false, false, 300, true, 10)];
        assert_eq!(elect(&v2, None), Some(2), "score");
        let v3 = vec![c(1, false, false, 100, true, 50), c(2, false, false, 100, true, 10)];
        assert_eq!(elect(&v3, None), Some(1), "uptime");
        assert_eq!(elect(&v3, Some(1)), Some(2), "exclude old holder");
        let v4 = vec![c(1, false, false, 999, false, 50), c(9, true, false, 0, true, 0)];
        assert_eq!(elect(&v4, None), Some(9), "world-host first, can_be_authority=false never");
        assert_eq!(elect(&[c(1, false, false, 1, false, 1)], None), None);
    }

    #[test]
    fn preemption_needs_margin() {
        let h = c(1, false, false, 400, true, 10);
        assert!(!should_preempt(&h, &c(2, false, false, 420, true, 0)));
        assert!(should_preempt(&h, &c(2, false, false, 600, true, 0)));
        assert!(should_preempt(&h, &c(2, true, false, 0, true, 0)));
        assert!(!should_preempt(&c(9, true, false, 0, true, 0), &c(2, false, true, 999, true, 0)));
    }
}
