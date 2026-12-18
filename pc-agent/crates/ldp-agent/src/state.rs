//! Agent-to-device state push: polls a [`MuteProbe`] and reports changes.

use ldp_protocol::{AgentLink, Event};
use std::sync::Arc;

/// Source of the current system mute state. Real per-OS implementations are
/// in [`crate::mute`].
pub trait MuteProbe: Send + Sync {
    /// `Some(true)` when muted, `None` when the state cannot be determined.
    fn is_muted(&self) -> Option<bool>;
}

/// Always reports "unknown" (placeholder for tests).
pub struct StubMuteProbe;

impl MuteProbe for StubMuteProbe {
    fn is_muted(&self) -> Option<bool> {
        None
    }
}

/// Poll the probe and build a `state` event when the value changed.
pub struct StatePoller {
    probe: Arc<dyn MuteProbe>,
    last: Option<bool>,
}

impl StatePoller {
    pub fn new(probe: Arc<dyn MuteProbe>) -> Self {
        Self { probe, last: None }
    }

    /// Handle to the probe (to run it on a blocking thread).
    pub fn probe(&self) -> Arc<dyn MuteProbe> {
        self.probe.clone()
    }

    /// `("mute", "0"|"1")` when the value changed since the last call.
    pub fn changed(&mut self) -> Option<(&'static str, &'static str)> {
        let cur = self.probe.is_muted();
        self.observe(cur)
    }

    /// Feed a probe result; `None` (unknown) keeps the last known value.
    pub fn observe(&mut self, cur: Option<bool>) -> Option<(&'static str, &'static str)> {
        let cur = cur?;
        if self.last == Some(cur) {
            return None;
        }
        self.last = Some(cur);
        Some(("mute", if cur { "1" } else { "0" }))
    }

    /// Like [`changed`](Self::changed) but returns a signed event.
    pub fn poll(&mut self, token: &[u8], now_ms: u64, link: &mut AgentLink) -> Option<Event> {
        let (k, v) = self.changed()?;
        Some(Event::state(k, v, now_ms, token, link))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU8, Ordering};
    use std::sync::Arc;

    struct Fake(Arc<AtomicU8>);
    impl MuteProbe for Fake {
        fn is_muted(&self) -> Option<bool> {
            match self.0.load(Ordering::SeqCst) {
                0 => None,
                1 => Some(false),
                _ => Some(true),
            }
        }
    }

    #[test]
    fn stub_never_emits() {
        let mut p = StatePoller::new(Arc::new(StubMuteProbe));
        assert!(p.poll(&[0; 32], 1, &mut AgentLink::new([0; 16])).is_none());
    }

    #[test]
    fn unknown_keeps_last_value() {
        let mut p = StatePoller::new(Arc::new(StubMuteProbe));
        assert_eq!(p.observe(Some(true)), Some(("mute", "1")));
        assert_eq!(p.observe(None), None);
        assert_eq!(p.observe(Some(true)), None); // still muted: no duplicate
        assert_eq!(p.observe(Some(false)), Some(("mute", "0")));
    }

    #[test]
    fn emits_only_on_change() {
        let v = Arc::new(AtomicU8::new(0));
        let mut p = StatePoller::new(Arc::new(Fake(v.clone())));
        let tok = [3u8; 32];
        let mut l = AgentLink::new([5; 16]);
        assert!(p.poll(&tok, 1, &mut l).is_none());
        v.store(1, Ordering::SeqCst);
        let e = p.poll(&tok, 2, &mut l).unwrap();
        assert_eq!((e.key.as_str(), e.value.as_str()), ("mute", "0"));
        assert!(e.verify(&tok, &[5; 16]));
        assert!(p.poll(&tok, 3, &mut l).is_none());
        v.store(2, Ordering::SeqCst);
        let e = p.poll(&tok, 4, &mut l).unwrap();
        assert_eq!((e.value.as_str(), e.n), ("1", 2));
    }
}
