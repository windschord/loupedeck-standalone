//! Mute state of the default audio endpoints.
//!
//! * Windows: Core Audio `IAudioEndpointVolume::GetMute` of the default
//!   capture (microphone) or render (speaker) device.
//! * macOS: CoreAudio `kAudioDevicePropertyMute` of the default input or
//!   output device.
//! * other OSes: always `None` (Linux is handled by the agent through
//!   `pactl`, which needs no FFI).
//!
//! The public API is entirely safe. `unsafe` is confined to `windows.rs` and
//! `macos.rs`, each with its own justification.

#![deny(unsafe_code)]

/// Which default endpoint to look at.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Endpoint {
    /// Default capture device (microphone).
    Capture,
    /// Default playback device (speaker).
    Render,
}

#[cfg(windows)]
mod windows;
#[cfg(windows)]
use windows as imp;

#[cfg(target_os = "macos")]
mod macos;
#[cfg(target_os = "macos")]
use macos as imp;

/// `Some(true)` = muted, `Some(false)` = not muted, `None` = unknown (no
/// device, or the device has no mute control, or unsupported OS).
pub fn is_muted(endpoint: Endpoint) -> Option<bool> {
    #[cfg(any(windows, target_os = "macos"))]
    {
        imp::is_muted(endpoint)
    }
    #[cfg(not(any(windows, target_os = "macos")))]
    {
        let _ = endpoint;
        None
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn does_not_panic_without_audio_hardware() {
        // CI runners usually have no audio device; the answer is unknown or a
        // value, but never a panic.
        let _ = super::is_muted(super::Endpoint::Capture);
        let _ = super::is_muted(super::Endpoint::Render);
    }
}
