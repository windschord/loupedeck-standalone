//! Real mute probes (issue #35, "the key shows the PC's mute state").
//!
//! * Windows / macOS: [`ldp_audio`] (the only crate with `unsafe`).
//! * Everywhere else (Linux): `pactl get-source-mute @DEFAULT_SOURCE@` (or
//!   `get-sink-mute @DEFAULT_SINK@`), which works on PulseAudio and on
//!   PipeWire through `pipewire-pulse`. No `unsafe`. If `pactl` is missing or
//!   fails, the state is unknown.

use crate::config::MuteTarget;
use crate::state::MuteProbe;
use ldp_audio::Endpoint;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

/// Parse the output of `pactl get-{source,sink}-mute`: `Mute: yes` / `Mute: no`.
pub fn parse_pactl_mute(out: &str) -> Option<bool> {
    for line in out.lines() {
        let Some((k, v)) = line.split_once(':') else {
            continue;
        };
        if k.trim().eq_ignore_ascii_case("mute") {
            return match v.trim().to_ascii_lowercase().as_str() {
                "yes" | "true" | "1" => Some(true),
                "no" | "false" | "0" => Some(false),
                _ => None,
            };
        }
    }
    None
}

/// One `pactl` query, repeated by a poller.
pub(crate) struct Pactl {
    /// What the query is for (log message).
    what: &'static str,
    subcommand: &'static str,
    device: &'static str,
    warned: AtomicBool,
}

impl Pactl {
    pub(crate) fn new(what: &'static str, subcommand: &'static str, device: &'static str) -> Self {
        Self {
            what,
            subcommand,
            device,
            warned: AtomicBool::new(false),
        }
    }

    /// The output, `None` when `pactl` fails. A missing `pactl` is logged
    /// once, not at every poll.
    pub(crate) fn run(&self) -> Option<String> {
        let out = Command::new("pactl")
            // parse the English output regardless of the user's locale
            .env("LC_ALL", "C")
            .args([self.subcommand, self.device])
            .stdin(Stdio::null())
            .stderr(Stdio::null())
            .output();
        match out {
            Ok(o) if o.status.success() => Some(String::from_utf8_lossy(&o.stdout).into_owned()),
            Ok(_) => None,
            Err(e) => {
                if !self.warned.swap(true, Ordering::Relaxed) {
                    tracing::warn!("{} state unavailable: cannot run pactl: {e}", self.what);
                }
                None
            }
        }
    }
}

/// `pactl` based probe.
pub struct PactlProbe(Pactl);

impl PactlProbe {
    pub fn new(target: MuteTarget) -> Self {
        let (subcommand, device) = match target {
            MuteTarget::Mic => ("get-source-mute", "@DEFAULT_SOURCE@"),
            MuteTarget::Speaker => ("get-sink-mute", "@DEFAULT_SINK@"),
        };
        Self(Pactl::new("mute", subcommand, device))
    }
}

impl MuteProbe for PactlProbe {
    fn is_muted(&self) -> Option<bool> {
        parse_pactl_mute(&self.0.run()?)
    }
}

/// Windows / macOS probe.
pub struct OsProbe(Endpoint);

impl MuteProbe for OsProbe {
    fn is_muted(&self) -> Option<bool> {
        ldp_audio::is_muted(self.0)
    }
}

/// The probe for the running OS.
pub fn make_probe(target: MuteTarget) -> Arc<dyn MuteProbe> {
    if cfg!(any(windows, target_os = "macos")) {
        Arc::new(OsProbe(match target {
            MuteTarget::Mic => Endpoint::Capture,
            MuteTarget::Speaker => Endpoint::Render,
        }))
    } else {
        Arc::new(PactlProbe::new(target))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_pactl_output() {
        assert_eq!(parse_pactl_mute("Mute: yes\n"), Some(true));
        assert_eq!(parse_pactl_mute("Mute: no\n"), Some(false));
        assert_eq!(parse_pactl_mute("Mute: no"), Some(false));
        assert_eq!(parse_pactl_mute("Mute:   YES  \r\n"), Some(true));
        assert_eq!(parse_pactl_mute("Volume: 1\nMute: yes\n"), Some(true));
    }

    #[test]
    fn unparsable_pactl_output_is_unknown() {
        assert_eq!(parse_pactl_mute(""), None);
        assert_eq!(
            parse_pactl_mute("Connection failure: Connection refused"),
            None
        );
        assert_eq!(parse_pactl_mute("Mute: maybe"), None);
        assert_eq!(parse_pactl_mute("Muted: yes"), None);
    }

    #[test]
    fn pactl_arguments_follow_target() {
        let m = PactlProbe::new(MuteTarget::Mic);
        assert_eq!(
            (m.0.subcommand, m.0.device),
            ("get-source-mute", "@DEFAULT_SOURCE@")
        );
        let s = PactlProbe::new(MuteTarget::Speaker);
        assert_eq!(
            (s.0.subcommand, s.0.device),
            ("get-sink-mute", "@DEFAULT_SINK@")
        );
    }
}
