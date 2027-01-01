//! macOS CoreAudio mute and volume probes.
//!
//! SAFETY JUSTIFICATION: `AudioObjectGetPropertyData` / `AudioObjectHasProperty`
//! are C functions that write into caller supplied buffers. Every call passes
//! pointers derived from live stack variables (`NonNull::from(&mut x)`) with
//! the matching size, and the results are only read after a success status.
#![allow(unsafe_code)]

use crate::Endpoint;
use objc2_core_audio::{
    kAudioDevicePropertyMute, kAudioDevicePropertyPreferredChannelsForStereo,
    kAudioDevicePropertyVolumeScalar, kAudioHardwarePropertyDefaultInputDevice,
    kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyElementMain,
    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyScopeInput,
    kAudioObjectPropertyScopeOutput, kAudioObjectSystemObject, AudioObjectGetPropertyData,
    AudioObjectHasProperty, AudioObjectPropertyAddress,
};
use std::ffi::c_void;
use std::mem::size_of;
use std::ptr::NonNull;

/// Plain values CoreAudio writes into a buffer of the caller.
///
/// Implemented only for types that are valid for every bit pattern.
trait PropertyValue: Copy + Default {}
impl PropertyValue for u32 {}
impl PropertyValue for f32 {}
impl PropertyValue for [u32; 2] {}

/// Read one property, `None` when the object does not have it (or the read
/// fails, or the value has another size than `T`).
fn property<T: PropertyValue>(object: u32, selector: u32, scope: u32, element: u32) -> Option<T> {
    let mut addr = AudioObjectPropertyAddress {
        mSelector: selector,
        mScope: scope,
        mElement: element,
    };
    if !unsafe { AudioObjectHasProperty(object, NonNull::from(&mut addr)) } {
        return None;
    }
    let mut value = T::default();
    let mut size = size_of::<T>() as u32;
    let status = unsafe {
        AudioObjectGetPropertyData(
            object,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
            NonNull::from(&mut size),
            NonNull::from(&mut value).cast::<c_void>(),
        )
    };
    (status == 0 && size as usize == size_of::<T>()).then_some(value)
}

fn default_device(endpoint: Endpoint) -> Option<u32> {
    let selector = match endpoint {
        Endpoint::Capture => kAudioHardwarePropertyDefaultInputDevice,
        Endpoint::Render => kAudioHardwarePropertyDefaultOutputDevice,
    };
    property(
        kAudioObjectSystemObject as u32,
        selector,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain,
    )
    .filter(|id: &u32| *id != 0)
}

/// `Some(muted)` for one element (0 = main, 1.. = channel), `None` when the
/// device has no mute control there.
fn element_muted(device: u32, scope: u32, element: u32) -> Option<bool> {
    property::<u32>(device, kAudioDevicePropertyMute, scope, element).map(|v| v != 0)
}

pub fn is_muted(endpoint: Endpoint) -> Option<bool> {
    let device = default_device(endpoint)?;
    let scope = match endpoint {
        Endpoint::Capture => kAudioObjectPropertyScopeInput,
        Endpoint::Render => kAudioObjectPropertyScopeOutput,
    };
    // The main element if present; otherwise the per-channel controls (most
    // USB microphones and built-in devices expose channels 1 and 2 only).
    if let Some(m) = element_muted(device, scope, kAudioObjectPropertyElementMain) {
        return Some(m);
    }
    let ch: Vec<bool> = (1..=2)
        .filter_map(|e| element_muted(device, scope, e))
        .collect();
    (!ch.is_empty()).then(|| ch.iter().all(|m| *m))
}

/// The volume of the main element if present; otherwise that of the channels
/// the device uses for stereo (1 and 2 unless it says otherwise). `None` when
/// the device has no volume control, e.g. HDMI and DisplayPort outputs.
pub fn volume_scalars() -> Option<Vec<f32>> {
    let device = default_device(Endpoint::Render)?;
    let scope = kAudioObjectPropertyScopeOutput;
    let main = kAudioObjectPropertyElementMain;
    let volume = |element| property(device, kAudioDevicePropertyVolumeScalar, scope, element);
    if let Some(v) = volume(main) {
        return Some(vec![v]);
    }
    let channels = property(
        device,
        kAudioDevicePropertyPreferredChannelsForStereo,
        scope,
        main,
    )
    .unwrap_or([1, 2]);
    let ch: Vec<f32> = channels.into_iter().filter_map(volume).collect();
    (!ch.is_empty()).then_some(ch)
}
