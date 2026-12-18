//! Windows Core Audio (WASAPI endpoint) mute probe.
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

fn query(endpoint: Endpoint) -> windows::core::Result<bool> {
    let clsid: GUID = MMDeviceEnumerator;
    unsafe {
        let enumerator: IMMDeviceEnumerator = CoCreateInstance(&clsid, None, CLSCTX_ALL)?;
        let flow = match endpoint {
            Endpoint::Capture => eCapture,
            Endpoint::Render => eRender,
        };
        let device = enumerator.GetDefaultAudioEndpoint(flow, eConsole)?;
        let volume: IAudioEndpointVolume = device.Activate(CLSCTX_ALL, None)?;
        Ok(volume.GetMute()?.as_bool())
    }
}

pub fn is_muted(endpoint: Endpoint) -> Option<bool> {
    let _com = ComGuard::new();
    query(endpoint).ok()
}
