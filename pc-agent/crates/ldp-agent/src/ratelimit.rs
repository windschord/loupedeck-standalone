//! Token-bucket rate limiter (pure; the caller supplies the clock).

#[derive(Debug)]
pub struct RateLimiter {
    capacity: f64,
    tokens: f64,
    per_sec: f64,
    last_ms: u64,
}

impl RateLimiter {
    pub fn new(capacity: u32, per_sec: u32, now_ms: u64) -> Self {
        Self {
            capacity: capacity as f64,
            tokens: capacity as f64,
            per_sec: per_sec as f64,
            last_ms: now_ms,
        }
    }

    pub fn allow(&mut self, now_ms: u64) -> bool {
        let dt = now_ms.saturating_sub(self.last_ms) as f64 / 1000.0;
        self.last_ms = self.last_ms.max(now_ms);
        self.tokens = (self.tokens + dt * self.per_sec).min(self.capacity);
        if self.tokens >= 1.0 {
            self.tokens -= 1.0;
            true
        } else {
            false
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn burst_then_refill() {
        let mut r = RateLimiter::new(3, 2, 0);
        assert!(r.allow(0) && r.allow(0) && r.allow(0));
        assert!(!r.allow(0));
        assert!(!r.allow(400));
        assert!(r.allow(500)); // 1 token after 0.5 s at 2/s
        assert!(!r.allow(500));
        assert!(r.allow(10_000));
        // never exceeds capacity
        assert!(r.allow(10_000) && r.allow(10_000));
        assert!(!r.allow(10_000));
    }

    #[test]
    fn clock_going_backwards_is_harmless() {
        let mut r = RateLimiter::new(1, 1, 1000);
        assert!(r.allow(1000));
        assert!(!r.allow(0));
    }
}
