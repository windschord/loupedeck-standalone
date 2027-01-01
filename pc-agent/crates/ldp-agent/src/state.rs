//! Agent-to-device state push: polls a probe ([`MuteProbe`], [`VolumeProbe`])
//! and reports changes.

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

/// Source of the current output volume. Real per-OS implementations are in
/// [`crate::volume`].
pub trait VolumeProbe: Send + Sync {
    /// 0-100, `None` when the volume cannot be determined.
    fn volume(&self) -> Option<u8>;
}

/// Reads a state in its wire form, `None` = unknown.
pub type ReadState = Arc<dyn Fn() -> Option<String> + Send + Sync>;

/// Poll one probe and build a `state` event when the value changed.
pub struct StatePoller {
    key: &'static str,
    read: ReadState,
    /// Value to report when a known state becomes unknown; `None` = nothing
    /// is reported and the last known value stays valid.
    lost: Option<&'static str>,
    last: Option<String>,
}

impl StatePoller {
    /// `mute`: `"0"` / `"1"`. Unknown keeps the last known value.
    pub fn new(probe: Arc<dyn MuteProbe>) -> Self {
        Self {
            key: "mute",
            read: Arc::new(move || Some(if probe.is_muted()? { "1" } else { "0" }.into())),
            lost: None,
            last: None,
        }
    }

    /// `volume`: `"0"`-`"100"`, `""` when it is no longer known (a number
    /// that may be wrong must not stay on the display).
    pub fn volume(probe: Arc<dyn VolumeProbe>) -> Self {
        Self {
            key: "volume",
            read: Arc::new(move || Some(probe.volume()?.min(100).to_string())),
            lost: Some(""),
            last: None,
        }
    }

    /// The function that reads the state (to run it on a blocking thread).
    pub fn reader(&self) -> ReadState {
        self.read.clone()
    }

    /// `(key, value)` when the value changed since the last call.
    pub fn changed(&mut self) -> Option<(&'static str, String)> {
        let cur = (self.read)();
        self.observe(cur)
    }

    /// Feed a probe result (`None` = unknown).
    pub fn observe(&mut self, cur: Option<String>) -> Option<(&'static str, String)> {
        let cur = match cur {
            Some(v) => v,
            // never known: there is nothing to take back
            None => self.last.as_ref().and(self.lost)?.to_owned(),
        };
        if self.last.as_ref() == Some(&cur) {
            return None;
        }
        self.last = Some(cur.clone());
        Some((self.key, cur))
    }

    /// Like [`changed`](Self::changed) but returns a signed event.
    pub fn poll(&mut self, token: &[u8], now_ms: u64, link: &mut AgentLink) -> Option<Event> {
        let (k, v) = self.changed()?;
        Some(Event::state(k, &v, now_ms, token, link))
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
        let on = || Some("1".to_owned());
        assert_eq!(p.observe(on()), Some(("mute", "1".into())));
        assert_eq!(p.observe(None), None);
        assert_eq!(p.observe(on()), None); // still muted: no duplicate
        assert_eq!(p.observe(Some("0".into())), Some(("mute", "0".into())));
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

    /// 255 = unknown.
    struct FakeVolume(Arc<AtomicU8>);
    impl VolumeProbe for FakeVolume {
        fn volume(&self) -> Option<u8> {
            Some(self.0.load(Ordering::SeqCst)).filter(|v| *v != 255)
        }
    }

    #[test]
    fn volume_is_reported_on_change_and_loss() {
        let v = Arc::new(AtomicU8::new(255));
        let mut p = StatePoller::volume(Arc::new(FakeVolume(v.clone())));
        // (probe value, what is sent)
        for (cur, sent) in [
            (255, None), // never known: nothing to take back
            (255, None),
            (40, Some("40")),
            (40, None),
            (41, Some("41")),
            (0, Some("0")),
            (0, None),
            (100, Some("100")),
            (255, Some("")), // known -> unknown, once
            (255, None),
            (100, Some("100")), // same value as before the loss
            (100, None),
            (250, None), // out of range: clamped to 100
        ] {
            v.store(cur, Ordering::SeqCst);
            let want = sent.map(|s| ("volume", s.to_owned()));
            assert_eq!(p.changed(), want, "probe value {cur}");
        }
    }

    #[test]
    fn lost_volume_is_a_signed_event() {
        let v = Arc::new(AtomicU8::new(7));
        let mut p = StatePoller::volume(Arc::new(FakeVolume(v.clone())));
        let tok = [3u8; 32];
        let mut l = AgentLink::new([5; 16]);
        assert_eq!(p.poll(&tok, 1, &mut l).unwrap().value, "7");
        v.store(255, Ordering::SeqCst);
        let e = p.poll(&tok, 2, &mut l).unwrap();
        assert_eq!((e.key.as_str(), e.value.as_str()), ("volume", ""));
        assert!(e.verify(&tok, &[5; 16]));
    }
}
