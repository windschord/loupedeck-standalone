//! Loupedeck PC resident agent (library part).
//!
//! `unsafe_code = "forbid"` is enforced for this crate through
//! `[workspace.lints.rust]`. The only `unsafe` in the workspace lives in the
//! separate `ldp-audio` crate (OS mute and volume probes), behind a safe API.

pub mod actions;
pub mod autostart;
pub mod config;
pub mod fsutil;
pub mod handler;
pub mod input;
pub mod ipc;
pub mod lan;
pub mod mdns;
pub mod mute;
pub mod pairing;
pub mod ratelimit;
pub mod server;
pub mod state;
pub mod tokens;
pub mod ui_cli;
pub mod updater;
pub mod volume;

#[cfg(feature = "tray")]
pub mod tray;

/// Current time as unix milliseconds.
pub fn now_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Fill a buffer with OS randomness.
pub fn random_bytes<const N: usize>() -> [u8; N] {
    let mut b = [0u8; N];
    getrandom::fill(&mut b).expect("OS random number generator unavailable");
    b
}

/// Check (and optionally apply) an update for the running platform; returns a
/// human readable message. Blocking.
pub fn updater_cli(apply: bool) -> anyhow::Result<String> {
    use updater::UpdateOutcome::*;
    let r = updater::run_update(
        &updater::UreqHttp,
        &updater::SelfReplaceInstaller,
        &updater::UpdateParams {
            repo: updater::UPDATE_REPO,
            current: env!("CARGO_PKG_VERSION"),
            public_key: updater::PUBLIC_KEY,
            os: std::env::consts::OS,
            arch: std::env::consts::ARCH,
            apply,
        },
    )?;
    Ok(match r {
        UpToDate => "up to date".into(),
        Available(t) => format!("update available: {t} (run `ldp-agent update --apply`)"),
        Installed(t) => format!("updated to {t}; restart the agent"),
    })
}
