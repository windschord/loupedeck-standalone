//! Real volume probes: the output volume the device shows beside its knob.
//!
//! Always the default playback device, whatever `[mute] target` says: the
//! volume keys the device sends act on that device.
//!
//! * Windows / macOS: [`ldp_audio`] (the only crate with `unsafe`).
//! * Everywhere else (Linux): `pactl get-sink-volume @DEFAULT_SINK@`, under
//!   the same conditions as the mute state (see [`crate::mute`]).

use crate::mute::Pactl;
use crate::state::VolumeProbe;
use std::sync::Arc;
use std::time::Duration;

/// Polling interval of the volume: `[mute] poll_ms`, but at most 500 ms.
///
/// Someone turning the knob or pressing the volume keys watches the number,
/// so it has to follow within a second (interval + one probe) even when the
/// mute state is polled less often.
pub fn poll_interval(mute_poll: Duration) -> Duration {
    mute_poll.min(Duration::from_millis(500))
}

/// Parse the output of `pactl get-sink-volume`:
///
/// ```text
/// Volume: front-left: 26214 /  40% / -23.88 dB,   front-right: 26214 /  40% / -23.88 dB
///         balance 0.00
/// ```
///
/// Returns the loudest channel (what mixers show when the balance is not
/// centred), at most 100. Only the `<raw> / <n>% /` part of each channel is
/// looked at, so translated words and decimal commas do not matter. `None`
/// when no channel, or a malformed one, is found.
pub fn parse_pactl_volume(out: &str) -> Option<u8> {
    let mut loudest = None;
    let mut before = "";
    for field in out.split('/') {
        if let Some(n) = field.trim().strip_suffix('%') {
            let raw = before.split_whitespace().next_back()?;
            number(raw)?;
            loudest = loudest.max(Some(number(n)?));
        }
        before = field;
    }
    loudest.map(|v| v.min(100) as u8)
}

/// Digits only (`str::parse` alone would accept a sign).
fn number(s: &str) -> Option<u32> {
    s.bytes()
        .all(|b| b.is_ascii_digit())
        .then_some(s)?
        .parse()
        .ok()
}

struct PactlVolume(Pactl);

impl VolumeProbe for PactlVolume {
    fn volume(&self) -> Option<u8> {
        parse_pactl_volume(&self.0.run()?)
    }
}

/// Windows / macOS probe.
struct OsVolume;

impl VolumeProbe for OsVolume {
    fn volume(&self) -> Option<u8> {
        ldp_audio::volume()
    }
}

/// The probe for the running OS.
pub fn make_probe() -> Arc<dyn VolumeProbe> {
    if cfg!(any(windows, target_os = "macos")) {
        Arc::new(OsVolume)
    } else {
        Arc::new(PactlVolume(Pactl::new(
            "volume",
            "get-sink-volume",
            "@DEFAULT_SINK@",
        )))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn slow_mute_polling_does_not_slow_the_volume() {
        let ms = Duration::from_millis;
        assert_eq!(poll_interval(ms(100)), ms(100));
        assert_eq!(poll_interval(ms(500)), ms(500));
        assert_eq!(poll_interval(ms(10_000)), ms(500));
    }

    #[test]
    fn parses_stereo_and_mono() {
        assert_eq!(
            parse_pactl_volume(
                "Volume: front-left: 26214 /  40% / -23.88 dB,   front-right: 26214 /  40% / -23.88 dB\n        balance 0.00\n"
            ),
            Some(40)
        );
        assert_eq!(
            parse_pactl_volume("Volume: mono: 65536 / 100% / 0.00 dB\n        balance 0.00\n"),
            Some(100)
        );
        assert_eq!(
            parse_pactl_volume("Volume: mono: 0 /   0% / -inf dB\r\n"),
            Some(0)
        );
    }

    #[test]
    fn loudest_channel_counts() {
        for (l, r) in [(20, 55), (55, 20)] {
            let out = format!(
                "Volume: front-left: 1 /  {l}% / -9.00 dB,   front-right: 2 /  {r}% / -9.00 dB\n        balance 0.50"
            );
            assert_eq!(parse_pactl_volume(&out), Some(55));
        }
    }

    #[test]
    fn over_amplification_is_clamped() {
        assert_eq!(
            parse_pactl_volume("Volume: mono: 98304 / 150% / 10.57 dB"),
            Some(100)
        );
        // beyond u8
        assert_eq!(
            parse_pactl_volume("Volume: mono: 170000 / 259% / 24.80 dB"),
            Some(100)
        );
    }

    #[test]
    fn words_and_decimal_commas_do_not_matter() {
        assert_eq!(
            parse_pactl_volume(
                "音量: front-left: 26214 /  40% / -23,88 dB,   front-right: 19661 /  30% / -31,37 dB\n        バランス -0,25\n"
            ),
            Some(40)
        );
    }

    #[test]
    fn garbage_is_unknown() {
        for out in [
            "",
            "Connection failure: Connection refused",
            "Mute: no",
            "Volume: mono: 40%",
            "Volume: mono: 65536 / % / 0.00 dB",
            "Volume: mono: 65536 / -5% / 0.00 dB",
            "Volume: mono: 65536 / +5% / 0.00 dB",
            "Volume: mono: 65536 / 4x% / 0.00 dB",
            "Volume: mono: 65536 / 99999999999% / 0.00 dB",
            "Volume: mono: x / 40% / 0.00 dB",
            "/ 40% /",
            // one bad channel makes the whole answer untrustworthy
            "Volume: front-left: 1 / 40% / 0.00 dB, front-right: 1 / ??% / 0.00 dB",
        ] {
            assert_eq!(parse_pactl_volume(out), None, "{out:?}");
        }
    }

    /// Whatever the machine has (CI runners have no `pactl` or no server).
    #[test]
    fn real_probe_does_not_panic() {
        assert!(make_probe().volume().is_none_or(|v| v <= 100));
    }
}
