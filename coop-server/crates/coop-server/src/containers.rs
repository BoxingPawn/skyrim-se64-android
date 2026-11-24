//! Shared-container lease table: one holder per container, idle timeout (pure).

use std::collections::HashMap;
use std::time::{Duration, Instant};

pub type Key = (u32, u32); // (plugin_index, form_id)

#[derive(Default)]
pub struct Leases {
    map: HashMap<Key, (u32, Instant)>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Open {
    Granted,
    HeldBy(u32),
}

impl Leases {
    pub fn open(&mut self, k: Key, who: u32, now: Instant, idle: Duration) -> Open {
        match self.map.get(&k) {
            Some(&(h, t)) if h != who && now.saturating_duration_since(t) < idle => Open::HeldBy(h),
            _ => {
                self.map.insert(k, (who, now));
                Open::Granted
            }
        }
    }
    pub fn touch(&mut self, k: Key, who: u32, now: Instant) -> bool {
        match self.map.get_mut(&k) {
            Some((h, t)) if *h == who => {
                *t = now;
                true
            }
            _ => false,
        }
    }
    pub fn close(&mut self, k: Key, who: u32) -> bool {
        if self.map.get(&k).map(|e| e.0) == Some(who) {
            self.map.remove(&k);
            true
        } else {
            false
        }
    }
    pub fn holder(&self, k: Key) -> Option<u32> {
        self.map.get(&k).map(|e| e.0)
    }
    /// Remove all leases of `who` (disconnect). Returns the released keys.
    pub fn release_all(&mut self, who: u32) -> Vec<Key> {
        let ks: Vec<Key> = self.map.iter().filter(|(_, v)| v.0 == who).map(|(k, _)| *k).collect();
        for k in &ks {
            self.map.remove(k);
        }
        ks
    }
    pub fn expire(&mut self, now: Instant, idle: Duration) -> Vec<(Key, u32)> {
        let ks: Vec<(Key, u32)> = self
            .map
            .iter()
            .filter(|(_, v)| now.saturating_duration_since(v.1) >= idle)
            .map(|(k, v)| (*k, v.0))
            .collect();
        for (k, _) in &ks {
            self.map.remove(k);
        }
        ks
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn two_simultaneous_opens_one_grant() {
        let mut l = Leases::default();
        let now = Instant::now();
        let idle = Duration::from_secs(60);
        assert_eq!(l.open((0, 5), 1, now, idle), Open::Granted);
        assert_eq!(l.open((0, 5), 2, now, idle), Open::HeldBy(1));
        assert_eq!(l.open((0, 5), 1, now, idle), Open::Granted, "re-open by holder");
        assert!(!l.close((0, 5), 2));
        assert!(l.close((0, 5), 1));
        assert_eq!(l.open((0, 5), 2, now, idle), Open::Granted);
        // idle expiry
        assert_eq!(l.expire(now + idle, idle), vec![((0, 5), 2)]);
        assert_eq!(l.holder((0, 5)), None);
    }

    proptest::proptest! {
        #[test]
        fn never_two_holders(ops in proptest::collection::vec((0u8..3, 1u32..5, 0u32..3), 0..200)) {
            let mut l = Leases::default();
            let now = Instant::now();
            let idle = Duration::from_secs(60);
            for (op, who, c) in ops {
                let k = (0, c);
                let before = l.holder(k);
                match op {
                    0 => {
                        let r = l.open(k, who, now, idle);
                        if let Some(h) = before { if h != who { proptest::prop_assert_eq!(r, Open::HeldBy(h)); } }
                    }
                    1 => { l.close(k, who); }
                    _ => { l.release_all(who); }
                }
            }
        }
    }
}
