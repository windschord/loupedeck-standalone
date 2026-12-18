//! Pairing code state machine.
//!
//! Failed attempts are limited in two tiers so that an unauthenticated
//! neighbour can neither guess the 6-digit code nor cheaply lock the window
//! for the legitimate device: [`MAX_FAILURES_PER_IP`] wrong codes block that
//! source address for the rest of the window, and [`MAX_FAILURES_WINDOW`]
//! wrong codes from anywhere lock the whole window until the code is
//! re-issued. Both are surfaced to the user ([`PairingStatus`]) and logged.

use ldp_protocol::ErrorCode;
use std::collections::HashMap;
use std::net::IpAddr;

pub const CODE_TTL_MS: u64 = 5 * 60 * 1000;
/// Wrong codes from one source address before that address is blocked.
pub const MAX_FAILURES_PER_IP: u32 = 3;
/// Wrong codes from all sources together before the window is locked.
pub const MAX_FAILURES_WINDOW: u32 = 20;

/// What the user interface shows about the pairing window.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PairingStatus {
    /// No code issued, or it expired / was used.
    Closed,
    /// A code is valid. `blocked` lists sources that were blocked in this window.
    Active { code: String, blocked: Vec<IpAddr> },
    /// Too many wrong codes: re-issue the code. `last_source` is the most
    /// recent source of a wrong code.
    Locked { last_source: Option<IpAddr> },
}

#[derive(Debug, Default)]
pub struct Pairing {
    code: Option<String>,
    expires_ms: u64,
    failures: u32,
    per_ip: HashMap<IpAddr, u32>,
    last_source: Option<IpAddr>,
    window_locked: bool,
}

impl Pairing {
    /// Open a pairing window with a fresh 6-digit code.
    pub fn open(&mut self, now_ms: u64) -> String {
        let n = u32::from_le_bytes(crate::random_bytes::<4>()) % 1_000_000;
        self.open_with(format!("{n:06}"), now_ms)
    }

    pub fn open_with(&mut self, code: String, now_ms: u64) -> String {
        self.code = Some(code.clone());
        self.expires_ms = now_ms + CODE_TTL_MS;
        self.failures = 0;
        self.per_ip.clear();
        self.last_source = None;
        self.window_locked = false;
        code
    }

    fn blocked(&self) -> Vec<IpAddr> {
        let mut v: Vec<IpAddr> = self
            .per_ip
            .iter()
            .filter(|(_, n)| **n >= MAX_FAILURES_PER_IP)
            .map(|(ip, _)| *ip)
            .collect();
        v.sort();
        v
    }

    /// Currently usable code, if any (for tray / CLI display).
    pub fn current(&self, now_ms: u64) -> Option<&str> {
        match &self.code {
            Some(c) if now_ms <= self.expires_ms && !self.window_locked => Some(c),
            _ => None,
        }
    }

    pub fn status(&self, now_ms: u64) -> PairingStatus {
        if self.code.is_some() && now_ms <= self.expires_ms {
            if self.window_locked {
                return PairingStatus::Locked {
                    last_source: self.last_source,
                };
            }
            if let Some(c) = &self.code {
                return PairingStatus::Active {
                    code: c.clone(),
                    blocked: self.blocked(),
                };
            }
        }
        PairingStatus::Closed
    }

    pub fn close(&mut self) {
        self.code = None;
    }

    /// Check a code presented by a device at `source`. A correct code is consumed.
    pub fn try_code(&mut self, given: &str, source: IpAddr, now_ms: u64) -> Result<(), ErrorCode> {
        let Some(code) = self.code.as_deref() else {
            return Err(ErrorCode::PairRejected);
        };
        if self.window_locked {
            return Err(ErrorCode::PairLocked);
        }
        if self.per_ip.get(&source).copied().unwrap_or(0) >= MAX_FAILURES_PER_IP {
            return Err(ErrorCode::PairLocked);
        }
        if now_ms > self.expires_ms {
            self.code = None;
            return Err(ErrorCode::PairRejected);
        }
        if ct_eq(code.as_bytes(), given.as_bytes()) {
            self.code = None;
            return Ok(());
        }
        self.failures += 1;
        self.last_source = Some(source);
        let n = {
            let e = self.per_ip.entry(source).or_insert(0);
            *e += 1;
            *e
        };
        if n == MAX_FAILURES_PER_IP {
            tracing::warn!(
                "pairing: {source} sent {n} wrong codes; blocked until the code is re-issued"
            );
        }
        if self.failures >= MAX_FAILURES_WINDOW {
            self.window_locked = true;
            tracing::warn!(
                "pairing: {} wrong codes in this window (last from {source}); window locked, re-issue the code",
                self.failures
            );
        }
        if self.window_locked || n >= MAX_FAILURES_PER_IP {
            Err(ErrorCode::PairLocked)
        } else {
            Err(ErrorCode::PairRejected)
        }
    }
}

fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ip(s: &str) -> IpAddr {
        s.parse().unwrap()
    }
    const A: &str = "192.168.0.10";
    const B: &str = "192.168.0.11";

    #[test]
    fn generated_code_is_six_digits() {
        let mut p = Pairing::default();
        for _ in 0..50 {
            let c = p.open(0);
            assert_eq!(c.len(), 6);
            assert!(c.bytes().all(|b| b.is_ascii_digit()));
        }
    }

    #[test]
    fn success_consumes_code() {
        let mut p = Pairing::default();
        p.open_with("123456".into(), 0);
        assert_eq!(p.current(1), Some("123456"));
        assert!(p.try_code("123456", ip(A), 1).is_ok());
        assert_eq!(p.try_code("123456", ip(A), 2), Err(ErrorCode::PairRejected));
        assert_eq!(p.current(2), None);
        assert_eq!(p.status(2), PairingStatus::Closed);
    }

    #[test]
    fn closed_and_expired_reject() {
        let mut p = Pairing::default();
        assert_eq!(p.try_code("000000", ip(A), 0), Err(ErrorCode::PairRejected));
        p.open_with("123456".into(), 0);
        assert!(p.try_code("123456", ip(A), CODE_TTL_MS + 1).is_err());
        p.open_with("123456".into(), 0);
        assert!(p.try_code("123456", ip(A), CODE_TTL_MS).is_ok());
    }

    #[test]
    fn one_source_is_blocked_after_three_failures_but_others_can_pair() {
        let mut p = Pairing::default();
        p.open_with("123456".into(), 0);
        for _ in 0..MAX_FAILURES_PER_IP - 1 {
            assert_eq!(p.try_code("000000", ip(A), 1), Err(ErrorCode::PairRejected));
        }
        assert_eq!(p.try_code("000000", ip(A), 1), Err(ErrorCode::PairLocked));
        // even the right code is refused for the blocked source ...
        assert_eq!(p.try_code("123456", ip(A), 2), Err(ErrorCode::PairLocked));
        // ... while the window stays usable for everybody else
        assert_eq!(
            p.status(2),
            PairingStatus::Active {
                code: "123456".into(),
                blocked: vec![ip(A)]
            }
        );
        assert!(p.try_code("123456", ip(B), 3).is_ok());
    }

    #[test]
    fn attacker_cannot_lock_out_the_legitimate_device() {
        let mut p = Pairing::default();
        p.open_with("123456".into(), 0);
        // one neighbour hammers the code
        for _ in 0..50 {
            let _ = p.try_code("000000", ip(A), 1);
        }
        assert!(p.try_code("123456", ip(B), 2).is_ok());
    }

    #[test]
    fn window_locks_after_twenty_failures_from_many_sources() {
        let mut p = Pairing::default();
        p.open_with("123456".into(), 0);
        // 7 sources x 3 wrong codes = 21 >= 20
        let mut last = Ok(());
        'outer: for host in 1..=7u8 {
            for _ in 0..MAX_FAILURES_PER_IP {
                last = p.try_code("000000", ip(&format!("10.0.0.{host}")), 1);
                if p.status(1)
                    == (PairingStatus::Locked {
                        last_source: Some(ip(&format!("10.0.0.{host}"))),
                    })
                {
                    break 'outer;
                }
            }
        }
        assert_eq!(last, Err(ErrorCode::PairLocked));
        assert_eq!(p.current(1), None);
        assert!(matches!(
            p.status(1),
            PairingStatus::Locked {
                last_source: Some(_)
            }
        ));
        // a brand-new source with the right code is refused as well
        assert_eq!(
            p.try_code("123456", ip("10.9.9.9"), 2),
            Err(ErrorCode::PairLocked)
        );
        // re-issuing resets both tiers
        p.open_with("654321".into(), 10);
        assert!(p.try_code("654321", ip("10.0.0.1"), 11).is_ok());
    }
}
