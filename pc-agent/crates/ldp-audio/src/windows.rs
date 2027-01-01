//! Windows Core Audio (WASAPI endpoint) mute and volume probes.
//!
//! SAFETY JUSTIFICATION: the `windows` crate exposes COM calls as `unsafe fn`
//! because it cannot prove the call preconditions. Every call here is a plain
//! COM method call with valid arguments on interface pointers owned by RAII
//! wrappers (released on drop); no raw pointer is kept, returned or shared.
//! COM is initialised and uninitialised on the calling thread by `ComGuard`.
#![allow(unsafe_code)]

use crate::Endpoint;
use windows::core::GUID;
use windows::Win32::Media::Audio::Endpoints::IAudioEndpointVolume;
use windows::Win32::Media::Audio::{
    eCapture, eConsole, eRender, IMMDeviceEnumerator, MMDeviceEnumerator,
};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoUninitialize, CLSCTX_ALL, COINIT_MULTITHREADED,
};

/// Balances `CoInitializeEx` / `CoUninitialize` on the current thread.
struct ComGuard(bool);

impl ComGuard {
    fn new() -> Self {
        // S_OK and S_FALSE both require a matching CoUninitialize; a failure
        // (e.g. RPC_E_CHANGED_MODE) does not.
        let hr = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
        ComGuard(hr.is_ok())
    }
}

impl Drop for ComGuard {
    fn drop(&mut self) {
        if self.0 {
            unsafe { CoUninitialize() };
        }
    }
}

/// The volume control of a default endpoint. Needs COM on this thread.
fn endpoint_volume(endpoint: Endpoint) -> windows::core::Result<IAudioEndpointVolume> {
    let clsid: GUID = MMDeviceEnumerator;
    unsafe {
        let enumerator: IMMDeviceEnumerator = CoCreateInstance(&clsid, None, CLSCTX_ALL)?;
        let flow = match endpoint {
            Endpoint::Capture => eCapture,
            Endpoint::Render => eRender,
        };
        let device = enumerator.GetDefaultAudioEndpoint(flow, eConsole)?;
        device.Activate(CLSCTX_ALL, None)
    }
}

/// Run `read` on the endpoint's volume control. The control is released
/// before COM is uninitialised.
fn query<T>(
    endpoint: Endpoint,
    read: impl FnOnce(&IAudioEndpointVolume) -> windows::core::Result<T>,
) -> Option<T> {
    let _com = ComGuard::new();
    let volume = endpoint_volume(endpoint).ok()?;
    read(&volume).ok()
}

pub fn is_muted(endpoint: Endpoint) -> Option<bool> {
    query(endpoint, |v| Ok(unsafe { v.GetMute() }?.as_bool()))
}

/// The master volume, the same scale as the volume slider of Windows.
pub fn volume_scalars() -> Option<Vec<f32>> {
    query(Endpoint::Render, |v| {
        Ok(vec![unsafe { v.GetMasterVolumeLevelScalar() }?])
    })
}
