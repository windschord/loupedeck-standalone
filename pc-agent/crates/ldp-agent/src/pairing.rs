//! Pairing code state machine.

use ldp_protocol::ErrorCode;

pub const CODE_TTL_MS: u64 = 5 * 60 * 1000;
pub const MAX_FAILURES: u32 = 5;

#[derive(Debug, Default)]
pub struct Pairing {
    code: Option<String>,
    expires_ms: u64,
    failures: u32,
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
        code
    }

    /// Currently valid code, if any (for tray / CLI display).
    pub fn current(&self, now_ms: u64) -> Option<&str> {
        match &self.code {
            Some(c) if now_ms <= self.expires_ms && self.failures < MAX_FAILURES => Some(c),
            _ => None,
        }
    }

    pub fn close(&mut self) {
        self.code = None;
    }

    /// Check a code presented by a device. A correct code is consumed.
    pub fn try_code(&mut self, given: &str, now_ms: u64) -> Result<(), ErrorCode> {
        if self.code.is_some() && self.failures >= MAX_FAILURES {
            return Err(ErrorCode::PairLocked);
        }
        let Some(code) = self.code.as_deref() else {
            return Err(ErrorCode::PairRejected);
        };
        if now_ms > self.expires_ms {
            self.code = None;
            return Err(ErrorCode::PairRejected);
        }
        if ct_eq(code.as_bytes(), given.as_bytes()) {
            self.code = None;
            Ok(())
        } else {
            self.failures += 1;
            if self.failures >= MAX_FAILURES {
                Err(ErrorCode::PairLocked)
            } else {
                Err(ErrorCode::PairRejected)
            }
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
        assert!(p.try_code("123456", 1).is_ok());
        assert_eq!(p.try_code("123456", 2), Err(ErrorCode::PairRejected));
        assert_eq!(p.current(2), None);
    }

    #[test]
    fn closed_and_expired_reject() {
        let mut p = Pairing::default();
        assert_eq!(p.try_code("000000", 0), Err(ErrorCode::PairRejected));
        p.open_with("123456".into(), 0);
        assert!(p.try_code("123456", CODE_TTL_MS + 1).is_err());
        p.open_with("123456".into(), 0);
        assert!(p.try_code("123456", CODE_TTL_MS).is_ok());
    }

    #[test]
    fn locks_after_too_many_failures_even_for_right_code() {
        let mut p = Pairing::default();
        p.open_with("123456".into(), 0);
        for _ in 0..MAX_FAILURES - 1 {
            assert_eq!(p.try_code("000000", 1), Err(ErrorCode::PairRejected));
        }
        assert_eq!(p.try_code("000000", 1), Err(ErrorCode::PairLocked));
        assert_eq!(p.try_code("123456", 1), Err(ErrorCode::PairLocked));
        assert_eq!(p.current(1), None);
        // reopening resets
        p.open_with("654321".into(), 10);
        assert!(p.try_code("654321", 11).is_ok());
    }
}
