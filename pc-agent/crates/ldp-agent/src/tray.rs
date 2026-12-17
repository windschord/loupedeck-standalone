//! System tray / menu bar UI (feature `tray`).
//!
//! Must run on the main thread. The network side runs on a Tokio runtime in
//! background threads and is reached only through [`Core`].
//! Not exercised by CI (needs a display); compile-checked on all platforms.

use crate::handler::Core;
use crate::now_ms;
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
    event_loop.run(move |event, _, flow| {
        *flow = ControlFlow::WaitUntil(Instant::now() + Duration::from_millis(250));
        if let Event::NewEvents(_) = event {
            while let Ok(ev) = menu_rx.try_recv() {
                if ev.id == pair_id {
                    let code = core.open_pairing(now_ms());
                    tracing::info!("pairing code: {code}");
                    code_line.set_text(format!("コード / Code: {code}"));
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
            if core.current_pairing_code(now_ms()).is_none() {
                code_line.set_text("(コード未発行 / no active code)");
            }
        }
    });
}
