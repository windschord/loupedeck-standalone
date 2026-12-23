//! Login auto-start (Windows registry Run key, macOS LaunchAgent, Linux XDG autostart).

use auto_launch::{AutoLaunch, AutoLaunchBuilder};

const APP_NAME: &str = "ldp-agent";

fn build() -> anyhow::Result<AutoLaunch> {
    let exe = std::env::current_exe()?;
    let exe = exe
        .to_str()
        .ok_or_else(|| anyhow::anyhow!("executable path is not valid UTF-8"))?;
    Ok(AutoLaunchBuilder::new()
        .set_app_name(APP_NAME)
        .set_app_path(exe)
        .build()?)
}

pub fn is_enabled() -> anyhow::Result<bool> {
    Ok(build()?.is_enabled()?)
}

pub fn set_enabled(on: bool) -> anyhow::Result<()> {
    let al = build()?;
    if on {
        al.enable()?;
    } else {
        al.disable()?;
    }
    Ok(())
}
