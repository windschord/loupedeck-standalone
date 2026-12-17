//! WebSocket server (agent = server, device = client).

use crate::handler::{Core, Session, UiRequest};
use crate::now_ms;
use futures_util::{SinkExt, StreamExt};
use ldp_protocol::{Event, MAX_MESSAGE_BYTES};
use std::sync::Arc;
use std::time::Duration;
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{broadcast, watch, Semaphore};
use tokio::time::Instant;
use tokio_tungstenite::tungstenite::protocol::WebSocketConfig;
use tokio_tungstenite::tungstenite::Message;

pub const MAX_CONNECTIONS: usize = 16;
/// An unauthenticated connection must send its first message within this time.
pub const FIRST_MESSAGE_TIMEOUT: Duration = Duration::from_secs(10);
pub const IDLE_TIMEOUT: Duration = Duration::from_secs(300);

/// Accept connections until `shutdown` flips to `true`.
pub async fn serve(listener: TcpListener, core: Arc<Core>, mut shutdown: watch::Receiver<bool>) {
    let permits = Arc::new(Semaphore::new(MAX_CONNECTIONS));
    loop {
        tokio::select! {
            _ = shutdown.changed() => break,
            acc = listener.accept() => {
                let Ok((stream, peer)) = acc else { continue };
                if !core.is_lan_allowed(peer.ip()) {
                    tracing::warn!("rejected non-LAN peer {peer}");
                    continue;
                }
                let Ok(permit) = permits.clone().try_acquire_owned() else {
                    tracing::warn!("too many connections; dropping {peer}");
                    continue;
                };
                let core = core.clone();
                let mut sd = shutdown.clone();
                tokio::spawn(async move {
                    tokio::select! {
                        _ = connection(stream, core) => {}
                        _ = sd.changed() => {}
                    }
                    drop(permit);
                });
            }
        }
    }
}

async fn connection(stream: TcpStream, core: Arc<Core>) {
    let mut online: Option<String> = None;
    connection_inner(stream, &core, &mut online).await;
    if let Some(dev) = online {
        core.mark_offline(&dev);
    }
}

async fn connection_inner(stream: TcpStream, core: &Arc<Core>, online: &mut Option<String>) {
    // Transport limit is a bit above the protocol limit so that oversize
    // messages get a proper MSG_TOO_LARGE answer instead of a dropped socket.
    let cfg = WebSocketConfig::default()
        .max_message_size(Some(MAX_MESSAGE_BYTES * 4))
        .max_frame_size(Some(MAX_MESSAGE_BYTES * 4));
    let accept = tokio_tungstenite::accept_async_with_config(stream, Some(cfg));
    let Ok(Ok(mut ws)) = tokio::time::timeout(Duration::from_secs(10), accept).await else {
        return;
    };
    let mut events = core.subscribe();
    let mut ui_events = core.subscribe_ui();
    let mut session = Session::new(now_ms());
    let mut deadline = Instant::now() + FIRST_MESSAGE_TIMEOUT;
    let mut synced = false;
    loop {
        enum Ev {
            Msg(Option<Result<Message, tokio_tungstenite::tungstenite::Error>>),
            State(Result<(String, String), broadcast::error::RecvError>),
            Ui(Result<Arc<UiRequest>, broadcast::error::RecvError>),
            Timeout,
        }
        let ev = tokio::select! {
            m = ws.next() => Ev::Msg(m),
            e = events.recv(), if session.device().is_some() => Ev::State(e),
            u = ui_events.recv(), if session.device().is_some() => Ev::Ui(u),
            _ = tokio::time::sleep_until(deadline) => Ev::Timeout,
        };
        match ev {
            Ev::Timeout => break,
            Ev::Msg(None) | Ev::Msg(Some(Err(_))) => break,
            Ev::Msg(Some(Ok(Message::Close(_)))) => break,
            Ev::Msg(Some(Ok(Message::Text(t)))) => {
                deadline = Instant::now() + IDLE_TIMEOUT;
                let c = core.clone();
                let text = t.as_str().to_owned();
                // handlers may block briefly (keyboard injection)
                let out = tokio::task::block_in_place(|| c.handle(&mut session, &text, now_ms()));
                if ws
                    .send(Message::text(out.response.to_json()))
                    .await
                    .is_err()
                {
                    break;
                }
                if out.close {
                    let _ = ws.close(None).await;
                    break;
                }
                if !synced && session.device().is_some() {
                    synced = true;
                    if let Some(dev) = session.device() {
                        core.mark_online(dev);
                        *online = Some(dev.to_owned());
                        if let Some(tok) = core.token_for(dev) {
                            for (k, v) in core.state_snapshot() {
                                if send_event(&mut ws, &k, &v, &tok).await.is_err() {
                                    return;
                                }
                                for m in core.rule_messages(&k, &v, &tok, now_ms()) {
                                    if ws.send(Message::text(m)).await.is_err() {
                                        return;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Ev::Msg(Some(Ok(Message::Binary(_)))) => {
                let r = ldp_protocol::Response::err("", ldp_protocol::ErrorCode::BadRequest);
                let _ = ws.send(Message::text(r.to_json())).await;
                let _ = ws.close(None).await;
                break;
            }
            Ev::Msg(Some(Ok(_))) => {} // ping/pong handled by tungstenite
            Ev::State(Ok((k, v))) => {
                let Some(dev) = session.device() else {
                    continue;
                };
                let Some(tok) = core.token_for(dev) else {
                    break; // device was unpaired
                };
                if send_event(&mut ws, &k, &v, &tok).await.is_err() {
                    break;
                }
                let mut failed = false;
                for m in core.rule_messages(&k, &v, &tok, now_ms()) {
                    if ws.send(Message::text(m)).await.is_err() {
                        failed = true;
                        break;
                    }
                }
                if failed {
                    break;
                }
            }
            Ev::Ui(Ok(req)) => {
                let Some(dev) = session.device() else {
                    continue;
                };
                if req.device.as_deref().is_some_and(|d| d != dev) {
                    continue;
                }
                let Some(tok) = core.token_for(dev) else {
                    break;
                };
                let args = crate::ui_cli::SetArgs {
                    target: req.target,
                    label: req.label.as_deref(),
                    fg: req.fg,
                    bg: req.bg,
                    image_png: req.image_png.as_deref(),
                };
                match crate::ui_cli::build_set(&args, core.next_ui_seq(), now_ms(), &tok) {
                    Ok(msgs) => {
                        let mut failed = false;
                        for m in msgs {
                            if ws.send(Message::text(m)).await.is_err() {
                                failed = true;
                                break;
                            }
                        }
                        if failed {
                            break;
                        }
                    }
                    Err(e) => tracing::warn!("ui request: {e}"),
                }
            }
            Ev::Ui(Err(broadcast::error::RecvError::Lagged(_))) => {}
            Ev::Ui(Err(_)) => break,
            Ev::State(Err(broadcast::error::RecvError::Lagged(_))) => {}
            Ev::State(Err(_)) => break,
        }
    }
}

async fn send_event(
    ws: &mut tokio_tungstenite::WebSocketStream<TcpStream>,
    key: &str,
    value: &str,
    token: &[u8],
) -> Result<(), tokio_tungstenite::tungstenite::Error> {
    let ev = Event::state(key, value, now_ms(), token);
    let json = serde_json::to_string(&ev).expect("event serializes");
    ws.send(Message::text(json)).await
}

/// Poll the mute probe every `interval` and publish changes. The probe runs
/// on a blocking thread (it may spawn a process or call into the OS).
pub async fn run_state_poller(
    core: Arc<Core>,
    mut poller: crate::state::StatePoller,
    interval: Duration,
) {
    let mut tick = tokio::time::interval(interval);
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    loop {
        tick.tick().await;
        let probe = poller.probe();
        let Ok(cur) = tokio::task::spawn_blocking(move || probe.is_muted()).await else {
            continue;
        };
        if let Some((k, v)) = poller.observe(cur) {
            core.publish_state(k, v);
        }
    }
}
