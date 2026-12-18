//! System tray / menu bar UI (feature `tray`).
//!
//! Must run on the main thread. The network side runs on a Tokio runtime in
//! background threads and is reached only through [`Core`].
//! Not exercised by CI (needs a display); compile-checked on all platforms.

use crate::handler::Core;
use crate::now_ms;
use crate::pairing::PairingStatus;
use std::sync::Arc;
use std::time::{Duration, Instant};
use tao::event::Event;
use tao::event_loop::{ControlFlow, EventLoopBuilder};
use tray_icon::menu::{CheckMenuItem, Menu, MenuEvent, MenuItem, PredefinedMenuItem};
use tray_icon::{Icon, TrayIconBuilder};

fn icon() -> anyhow::Result<Icon> {
    // 16x16 solid blue square with a lighter centre; avoids bundling assets.
    let mut rgba = Vec::with_capacity(16 * 16 * 4);
    for y in 0..16 {
        for x in 0..16 {
            let inner = (4..12).contains(&x) && (4..12).contains(&y);
            rgba.extend_from_slice(if inner {
                &[0xE8, 0xF0, 0xFF, 0xFF]
            } else {
                &[0x1F, 0x5F, 0xD0, 0xFF]
            });
        }
    }
    Ok(Icon::from_rgba(rgba, 16, 16)?)
}

/// Text of the (disabled) pairing status line. A lock and the source
/// addresses of rejected attempts are shown so that an attack on the
/// pairing window does not go unnoticed.
fn pairing_line(st: &PairingStatus) -> String {
    match st {
        PairingStatus::Closed => "(コード未発行 / no active code)".into(),
        PairingStatus::Active { code, blocked } if blocked.is_empty() => {
            format!("コード / Code: {code}")
        }
        PairingStatus::Active { code, blocked } => {
            let ips: Vec<String> = blocked.iter().map(|i| i.to_string()).collect();
            format!(
                "コード / Code: {code}  (拒否中の接続元 / blocked: {})",
                ips.join(", ")
            )
        }
        PairingStatus::Locked { last_source } => format!(
            "ロック中: 誤ったコードが多すぎます。再発行してください / Locked: re-issue the code (last source: {})",
            last_source.map_or_else(|| "?".into(), |i| i.to_string())
        ),
    }
}

/// Run the tray event loop until "Quit" is chosen. Never returns normally.
pub fn run(core: Arc<Core>, on_quit: impl Fn() + 'static) -> anyhow::Result<()> {
    let event_loop = EventLoopBuilder::new().build();

    let menu = Menu::new();
    let pair = MenuItem::new("ペアリングコードを表示 / Show pairing code", true, None);
    let code_line = MenuItem::new("(コード未発行)", false, None);
    let autostart = CheckMenuItem::new(
        "ログイン時に自動起動 / Start at login",
        true,
        crate::autostart::is_enabled().unwrap_or(false),
        None,
    );
    let update = MenuItem::new("アップデートを確認 / Check for updates", true, None);
    let quit = MenuItem::new("終了 / Quit", true, None);
    menu.append_items(&[
        &pair,
        &code_line,
        &PredefinedMenuItem::separator(),
        &autostart,
        &update,
        &PredefinedMenuItem::separator(),
        &quit,
    ])?;

    let _tray = TrayIconBuilder::new()
        .with_menu(Box::new(menu))
        .with_tooltip("Loupedeck PC Agent")
        .with_icon(icon()?)
        .build()?;

    let (pair_id, auto_id, update_id, quit_id) = (
        pair.id().clone(),
        autostart.id().clone(),
        update.id().clone(),
        quit.id().clone(),
    );
    let menu_rx = MenuEvent::receiver();
    let mut shown = String::new();
    event_loop.run(move |event, _, flow| {
        *flow = ControlFlow::WaitUntil(Instant::now() + Duration::from_millis(250));
        if let Event::NewEvents(_) = event {
            while let Ok(ev) = menu_rx.try_recv() {
                if ev.id == pair_id {
                    let code = core.open_pairing(now_ms());
                    tracing::info!("pairing code: {code}");
                    let text = pairing_line(&core.pairing_status(now_ms()));
                    code_line.set_text(&text);
                    shown = text;
                } else if ev.id == auto_id {
                    if let Err(e) = crate::autostart::set_enabled(autostart.is_checked()) {
                        tracing::error!("autostart: {e}");
                        autostart.set_checked(!autostart.is_checked());
                    }
                } else if ev.id == update_id {
                    std::thread::spawn(|| match crate::updater_cli(false) {
                        Ok(m) => tracing::info!("{m}"),
                        Err(e) => tracing::error!("update check failed: {e}"),
                    });
                } else if ev.id == quit_id {
                    on_quit();
                    *flow = ControlFlow::Exit;
                }
            }
            let text = pairing_line(&core.pairing_status(now_ms()));
            if text != shown {
                code_line.set_text(&text);
                shown = text;
            }
        }
    });
}
