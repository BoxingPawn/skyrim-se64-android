//! Token buckets per connection and message class, plus a decaying strike score.

use std::time::Instant;

#[derive(Clone, Debug)]
pub struct Bucket {
    rate: f64,
    burst: f64,
    tokens: f64,
    last: Instant,
}

impl Bucket {
    pub fn new(rate: f64, burst: f64) -> Bucket {
        let burst = burst.max(1.0);
        Bucket { rate, burst, tokens: burst, last: Instant::now() }
    }
    fn refill(&mut self, now: Instant) {
        let dt = now.saturating_duration_since(self.last).as_secs_f64();
        self.tokens = (self.tokens + dt * self.rate).min(self.burst);
        self.last = now;
    }
    pub fn take_at(&mut self, n: f64, now: Instant) -> bool {
        self.refill(now);
        if self.tokens >= n {
            self.tokens -= n;
            true
        } else {
            false
        }
    }
    pub fn take(&mut self, n: f64) -> bool {
        self.take_at(n, Instant::now())
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Class {
    Datagram,
    World,
    Chat,
    Control,
    Bulk,
}

pub struct Limiter {
    pub datagram: Bucket,
    pub world: Bucket,
    pub chat: Bucket,
    pub control: Bucket,
    pub bytes: Bucket,
    pub bulk_bytes: Bucket,
    strikes: f64,
    strike_decay: f64,
    max_strikes: f64,
    last: Instant,
}

impl Limiter {
    pub fn new(l: &crate::config::Limits) -> Limiter {
        Limiter {
            datagram: Bucket::new(l.datagrams_per_s, l.datagram_burst),
            world: Bucket::new(l.world_per_s, l.world_burst),
            chat: Bucket::new(l.chat_per_s, l.chat_burst),
            control: Bucket::new(l.control_per_s, l.control_burst),
            bytes: Bucket::new(l.bytes_per_s, l.bytes_burst),
            bulk_bytes: Bucket::new(l.bulk_bytes_per_s, l.bulk_bytes_burst),
            strikes: 0.0,
            strike_decay: l.strike_decay_per_s,
            max_strikes: l.max_strikes,
            last: Instant::now(),
        }
    }

    /// Admit one message of `class` with `bytes` size.
    pub fn admit(&mut self, class: Class, bytes: usize) -> bool {
        let now = Instant::now();
        let b = bytes as f64;
        match class {
            Class::Bulk => self.bulk_bytes.take_at(b, now),
            _ => {
                let msg_ok = match class {
                    Class::Datagram => self.datagram.take_at(1.0, now),
                    Class::World => self.world.take_at(1.0, now),
                    Class::Chat => self.chat.take_at(1.0, now),
                    Class::Control => self.control.take_at(1.0, now),
                    Class::Bulk => unreachable!(),
                };
                msg_ok && self.bytes.take_at(b, now)
            }
        }
    }

    /// Add strike points; returns true if the connection must be kicked.
    pub fn strike(&mut self, points: f64) -> bool {
        let now = Instant::now();
        let dt = now.saturating_duration_since(self.last).as_secs_f64();
        self.last = now;
        self.strikes = (self.strikes - dt * self.strike_decay).max(0.0) + points;
        self.strikes >= self.max_strikes
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn bucket_burst_and_refill() {
        let t0 = Instant::now();
        let mut b = Bucket::new(10.0, 5.0);
        b.last = t0;
        for _ in 0..5 {
            assert!(b.take_at(1.0, t0));
        }
        assert!(!b.take_at(1.0, t0));
        assert!(b.take_at(1.0, t0 + Duration::from_millis(100)));
        assert!(!b.take_at(1.0, t0 + Duration::from_millis(100)));
        // Refill is capped at the burst.
        let t1 = t0 + Duration::from_secs(100);
        for _ in 0..5 {
            assert!(b.take_at(1.0, t1));
        }
        assert!(!b.take_at(1.0, t1));
    }

    #[test]
    fn flood_is_limited_and_strikes_kick() {
        let mut l = Limiter::new(&crate::config::Limits::default());
        let admitted = (0..1000).filter(|_| l.admit(Class::Chat, 10)).count();
        assert!(admitted <= 6, "chat burst 5 (+refill), got {admitted}");
        let mut kicked = false;
        for _ in 0..100 {
            kicked |= l.strike(1.0);
        }
        assert!(kicked);
    }
}
