//! Agent-to-device state push (MVP: polling stub only).

use ldp_protocol::Event;

/// Source of the current system mute state. The real per-OS implementations
/// (CoreAudio / WASAPI / PulseAudio) are not part of the MVP.
pub trait MuteProbe: Send + Sync {
    /// `Some(true)` when muted, `None` when the state cannot be determined.
    fn is_muted(&self) -> Option<bool>;
}

/// Always reports "unknown".
pub struct StubMuteProbe;

impl MuteProbe for StubMuteProbe {
    fn is_muted(&self) -> Option<bool> {
        None
    }
}

/// Poll the probe and build a `state` event when the value changed.
pub struct StatePoller {
    probe: Box<dyn MuteProbe>,
    last: Option<bool>,
}

impl StatePoller {
    pub fn new(probe: Box<dyn MuteProbe>) -> Self {
        Self { probe, last: None }
    }

    /// `("mute", "0"|"1")` when the value changed since the last call.
    pub fn changed(&mut self) -> Option<(&'static str, &'static str)> {
        let cur = self.probe.is_muted()?;
        if self.last == Some(cur) {
            return None;
        }
        self.last = Some(cur);
        Some(("mute", if cur { "1" } else { "0" }))
    }

    /// Like [`changed`](Self::changed) but returns a signed event.
    pub fn poll(&mut self, token: &[u8], now_ms: u64) -> Option<Event> {
        let (k, v) = self.changed()?;
        Some(Event::state(k, v, now_ms, token))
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
        let mut p = StatePoller::new(Box::new(StubMuteProbe));
        assert!(p.poll(&[0; 32], 1).is_none());
    }

    #[test]
    fn emits_only_on_change() {
        let v = Arc::new(AtomicU8::new(0));
        let mut p = StatePoller::new(Box::new(Fake(v.clone())));
        let tok = [3u8; 32];
        assert!(p.poll(&tok, 1).is_none());
        v.store(1, Ordering::SeqCst);
        let e = p.poll(&tok, 2).unwrap();
        assert_eq!((e.key.as_str(), e.value.as_str()), ("mute", "0"));
        assert!(e.verify(&tok));
        assert!(p.poll(&tok, 3).is_none());
        v.store(2, Ordering::SeqCst);
        assert_eq!(p.poll(&tok, 4).unwrap().value, "1");
    }
}
