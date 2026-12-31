//! macOS CoreAudio mute probe.
//!
//! SAFETY JUSTIFICATION: `AudioObjectGetPropertyData` / `AudioObjectHasProperty`
//! are C functions that write into caller supplied buffers. Every call passes
//! pointers derived from live stack variables (`NonNull::from(&mut x)`) with
//! the matching size, and the results are only read after a success status.
#![allow(unsafe_code)]

use crate::Endpoint;
use objc2_core_audio::{
    kAudioDevicePropertyMute, kAudioHardwarePropertyDefaultInputDevice,
    kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyElementMain,
    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyScopeInput,
    kAudioObjectPropertyScopeOutput, kAudioObjectSystemObject, AudioObjectGetPropertyData,
    AudioObjectHasProperty, AudioObjectPropertyAddress,
};
use std::ffi::c_void;
use std::mem::size_of;
use std::ptr::NonNull;

fn default_device(endpoint: Endpoint) -> Option<u32> {
    let mut addr = AudioObjectPropertyAddress {
        mSelector: match endpoint {
            Endpoint::Capture => kAudioHardwarePropertyDefaultInputDevice,
            Endpoint::Render => kAudioHardwarePropertyDefaultOutputDevice,
        },
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain,
    };
    let mut id: u32 = 0;
    let mut size = size_of::<u32>() as u32;
    let status = unsafe {
        AudioObjectGetPropertyData(
            kAudioObjectSystemObject as u32,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
            NonNull::from(&mut size),
            NonNull::from(&mut id).cast::<c_void>(),
        )
    };
    (status == 0 && id != 0).then_some(id)
}

/// `Some(muted)` for one element (0 = main, 1.. = channel), `None` when the
/// device has no mute control there.
fn element_muted(device: u32, scope: u32, element: u32) -> Option<bool> {
    let mut addr = AudioObjectPropertyAddress {
        mSelector: kAudioDevicePropertyMute,
        mScope: scope,
        mElement: element,
    };
    if !unsafe { AudioObjectHasProperty(device, NonNull::from(&mut addr)) } {
        return None;
    }
    let mut value: u32 = 0;
    let mut size = size_of::<u32>() as u32;
    let status = unsafe {
        AudioObjectGetPropertyData(
            device,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
            NonNull::from(&mut size),
            NonNull::from(&mut value).cast::<c_void>(),
        )
    };
    (status == 0).then_some(value != 0)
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
