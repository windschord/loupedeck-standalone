//! Mute state and output volume of the default audio endpoints.
//!
//! * Windows: Core Audio `IAudioEndpointVolume`, `GetMute` of the default
//!   capture (microphone) or render (speaker) device and
//!   `GetMasterVolumeLevelScalar` of the default render device.
//! * macOS: CoreAudio `kAudioDevicePropertyMute` of the default input or
//!   output device and `kAudioDevicePropertyVolumeScalar` of the default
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

/// Volume (0-100) of the default playback device, `None` = unknown (no
/// device, or the device has no volume control, or unsupported OS). Muting
/// does not change it.
pub fn volume() -> Option<u8> {
    #[cfg(any(windows, target_os = "macos"))]
    {
        imp::volume_scalars().and_then(|v| mean_percent(&v))
    }
    #[cfg(not(any(windows, target_os = "macos")))]
    {
        None
    }
}

/// Mean of OS volume scalars (0.0-1.0, one per channel) as a rounded
/// percentage. A value that is not a number makes the volume unknown; values
/// outside the range are clamped.
#[cfg(any(windows, target_os = "macos", test))]
fn mean_percent(scalars: &[f32]) -> Option<u8> {
    if scalars.is_empty() || scalars.iter().any(|s| !s.is_finite()) {
        return None;
    }
    let sum: f32 = scalars.iter().map(|s| s.clamp(0.0, 1.0)).sum();
    Some((sum / scalars.len() as f32 * 100.0).round() as u8)
}

#[cfg(test)]
mod tests {
    use super::mean_percent;

    #[test]
    fn scalars_become_rounded_percentages() {
        assert_eq!(mean_percent(&[0.0]), Some(0));
        assert_eq!(mean_percent(&[1.0]), Some(100));
        assert_eq!(mean_percent(&[0.424]), Some(42));
        assert_eq!(mean_percent(&[0.426]), Some(43));
        // every whole percentage survives the trip through f32
        for p in 0..=100u8 {
            assert_eq!(mean_percent(&[f32::from(p) / 100.0]), Some(p));
        }
        // channels are averaged (balance not centred)
        assert_eq!(mean_percent(&[0.2, 0.6]), Some(40));
    }

    #[test]
    fn unusable_scalars_are_unknown_or_clamped() {
        assert_eq!(mean_percent(&[]), None);
        assert_eq!(mean_percent(&[f32::NAN]), None);
        assert_eq!(mean_percent(&[0.5, f32::NAN]), None);
        assert_eq!(mean_percent(&[f32::INFINITY]), None);
        assert_eq!(mean_percent(&[-0.1]), Some(0));
        assert_eq!(mean_percent(&[1.5]), Some(100));
    }

    #[test]
    fn does_not_panic_without_audio_hardware() {
        // CI runners usually have no audio device; the answer is unknown or a
        // value, but never a panic.
        let _ = super::is_muted(super::Endpoint::Capture);
        let _ = super::is_muted(super::Endpoint::Render);
        assert!(super::volume().is_none_or(|v| v <= 100));
    }
}
