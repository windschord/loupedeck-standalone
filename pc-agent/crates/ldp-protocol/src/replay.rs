//! Replay protection: timestamp window and nonce cache.

use crate::{error::ErrorCode, MAX_SKEW_MS, NONCE_WINDOW_MS};
use std::collections::{HashMap, VecDeque};

/// Reject messages whose `ts` is more than 30 s away from `now_ms`.
pub fn check_timestamp(ts: u64, now_ms: u64) -> Result<(), ErrorCode> {
    if ts.abs_diff(now_ms) > MAX_SKEW_MS {
        Err(ErrorCode::StaleTimestamp)
    } else {
        Ok(())
    }
}

/// Remembers `(device, nonce)` pairs for 60 s.
///
/// An entry is kept while `now - first_seen <= NONCE_WINDOW_MS`. Because the
/// timestamp skew is 30 s, a message accepted at the latest possible moment
/// can only be replayed while its `ts` is still inside the skew window, which
/// ends before the nonce entry expires.
#[derive(Debug)]
pub struct ReplayCache {
    seen: HashMap<(String, [u8; 16]), u64>,
    order: VecDeque<(u64, String, [u8; 16])>,
    per_dev: HashMap<String, usize>,
    capacity: usize,
    per_device_capacity: usize,
}

impl ReplayCache {
    /// `capacity` bounds all devices together; at most `per_device_capacity`
    /// entries belong to one device, so a single device cannot starve the others.
    pub fn new(capacity: usize, per_device_capacity: usize) -> Self {
        Self {
            seen: HashMap::new(),
            order: VecDeque::new(),
            per_dev: HashMap::new(),
            capacity,
            per_device_capacity,
        }
    }

    fn prune(&mut self, now_ms: u64) {
        while let Some((t, _, _)) = self.order.front() {
            if now_ms.saturating_sub(*t) > NONCE_WINDOW_MS {
                let (_, d, n) = self.order.pop_front().unwrap();
                self.seen.remove(&(d.clone(), n));
                if let Some(c) = self.per_dev.get_mut(&d) {
                    *c -= 1;
                    if *c == 0 {
                        self.per_dev.remove(&d);
                    }
                }
            } else {
                break;
            }
        }
    }

    /// Record the nonce. Call this only after the MAC has been verified so
    /// that unauthenticated peers cannot fill the cache.
    pub fn check_and_insert(
        &mut self,
        dev: &str,
        nonce: [u8; 16],
        now_ms: u64,
    ) -> Result<(), ErrorCode> {
        self.prune(now_ms);
        let key = (dev.to_string(), nonce);
        if self.seen.contains_key(&key) {
            return Err(ErrorCode::Replay);
        }
        if self.seen.len() >= self.capacity
            || self.per_dev.get(dev).copied().unwrap_or(0) >= self.per_device_capacity
        {
            return Err(ErrorCode::RateLimited);
        }
        *self.per_dev.entry(dev.to_string()).or_insert(0) += 1;
        self.seen.insert(key.clone(), now_ms);
        self.order.push_back((now_ms, key.0, key.1));
        Ok(())
    }

    pub fn len(&self) -> usize {
        self.seen.len()
    }

    pub fn is_empty(&self) -> bool {
        self.seen.is_empty()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn timestamp_window_boundaries() {
        let now = 1_000_000;
        assert!(check_timestamp(now, now).is_ok());
        assert!(check_timestamp(now - 30_000, now).is_ok());
        assert!(check_timestamp(now + 30_000, now).is_ok());
        assert_eq!(
            check_timestamp(now - 30_001, now),
            Err(ErrorCode::StaleTimestamp)
        );
        assert_eq!(
            check_timestamp(now + 30_001, now),
            Err(ErrorCode::StaleTimestamp)
        );
        assert_eq!(check_timestamp(0, u64::MAX), Err(ErrorCode::StaleTimestamp));
    }

    #[test]
    fn duplicate_nonce_is_rejected() {
        let mut c = ReplayCache::new(100, 100);
        assert!(c.check_and_insert("d", [1; 16], 1000).is_ok());
        assert_eq!(
            c.check_and_insert("d", [1; 16], 1001),
            Err(ErrorCode::Replay)
        );
        // different device or nonce is fine
        assert!(c.check_and_insert("e", [1; 16], 1001).is_ok());
        assert!(c.check_and_insert("d", [2; 16], 1001).is_ok());
    }

    #[test]
    fn entries_expire_after_window() {
        let mut c = ReplayCache::new(100, 100);
        c.check_and_insert("d", [1; 16], 0).unwrap();
        // still remembered exactly at the boundary
        assert_eq!(
            c.check_and_insert("d", [1; 16], 60_000),
            Err(ErrorCode::Replay)
        );
        // forgotten right after
        assert!(c.check_and_insert("d", [1; 16], 60_001).is_ok());
    }

    #[test]
    fn replay_at_skew_edge_is_still_caught() {
        // Message with ts = T+30s accepted at T; replay at T+60s has the same
        // ts and is still inside the skew window, so the nonce must be kept.
        let t = 10_000_000u64;
        let ts = t + 30_000;
        let mut c = ReplayCache::new(10, 10);
        check_timestamp(ts, t).unwrap();
        c.check_and_insert("d", [9; 16], t).unwrap();
        let later = t + 60_000;
        assert!(check_timestamp(ts, later).is_ok());
        assert_eq!(
            c.check_and_insert("d", [9; 16], later),
            Err(ErrorCode::Replay)
        );
        assert_eq!(
            check_timestamp(ts, later + 1),
            Err(ErrorCode::StaleTimestamp)
        );
    }

    #[test]
    fn capacity_is_bounded_and_pruning_frees_space() {
        let mut c = ReplayCache::new(2, 2);
        c.check_and_insert("d", [1; 16], 0).unwrap();
        c.check_and_insert("d", [2; 16], 1).unwrap();
        assert_eq!(
            c.check_and_insert("d", [3; 16], 2),
            Err(ErrorCode::RateLimited)
        );
        assert!(c.check_and_insert("d", [3; 16], 70_000).is_ok());
        assert_eq!(c.len(), 1);
        assert!(!c.is_empty());
    }

    #[test]
    fn one_device_cannot_exhaust_the_cache() {
        let mut c = ReplayCache::new(10, 3);
        for i in 0..3u8 {
            c.check_and_insert("a", [i; 16], 0).unwrap();
        }
        assert_eq!(
            c.check_and_insert("a", [9; 16], 0),
            Err(ErrorCode::RateLimited)
        );
        // other devices are unaffected
        for i in 0..3u8 {
            c.check_and_insert("b", [i; 16], 0).unwrap();
        }
        // the per-device count drops again when entries expire
        assert!(c.check_and_insert("a", [9; 16], 61_000).is_ok());
        assert_eq!(c.len(), 1);
    }

    #[test]
    fn global_capacity_still_applies() {
        let mut c = ReplayCache::new(2, 2);
        c.check_and_insert("a", [1; 16], 0).unwrap();
        c.check_and_insert("b", [1; 16], 0).unwrap();
        assert_eq!(
            c.check_and_insert("c", [1; 16], 0),
            Err(ErrorCode::RateLimited)
        );
    }
}
