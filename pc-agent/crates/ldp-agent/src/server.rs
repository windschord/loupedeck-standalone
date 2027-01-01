//! WebSocket server (agent = server, device = client).

use crate::handler::{Core, Session, UiRequest};
use crate::now_ms;
use futures_util::{SinkExt, StreamExt};
use ldp_protocol::{Event, MAX_MESSAGE_BYTES};
use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::{Arc, Mutex};
use std::time::Duration;
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{broadcast, watch, Semaphore};
use tokio::time::Instant;
use tokio_tungstenite::tungstenite::handshake::server::{ErrorResponse, Request, Response};
use tokio_tungstenite::tungstenite::http::StatusCode;
use tokio_tungstenite::tungstenite::protocol::WebSocketConfig;
use tokio_tungstenite::tungstenite::Message;

pub const MAX_CONNECTIONS: usize = 16;
/// Simultaneous connections from one source address.
pub const MAX_CONNECTIONS_PER_IP: usize = 4;
/// A connection must be authenticated (`hello`, or `pair_confirm` after
/// `pair`) within this time of connecting; messages do not extend it.
pub const AUTH_TIMEOUT: Duration = Duration::from_secs(10);
/// After a successful `pair` the deadline moves once to this long from then.
pub const PAIR_CONFIRM_TIMEOUT: Duration = Duration::from_secs(30);
/// Idle limit of an authenticated connection (extended by every message).
pub const IDLE_TIMEOUT: Duration = Duration::from_secs(300);

/// Counts connections per source address; the slot is released on drop.
#[derive(Default)]
pub struct IpLimiter(Mutex<HashMap<IpAddr, usize>>);

pub struct IpSlot {
    limiter: Arc<IpLimiter>,
    ip: IpAddr,
}

impl IpLimiter {
    pub fn try_acquire(self: &Arc<Self>, ip: IpAddr) -> Option<IpSlot> {
        let mut m = self.0.lock().ok()?;
        let n = m.entry(ip).or_insert(0);
        if *n >= MAX_CONNECTIONS_PER_IP {
            return None;
        }
        *n += 1;
        Some(IpSlot {
            limiter: self.clone(),
            ip,
        })
    }
}

impl Drop for IpSlot {
    fn drop(&mut self) {
        if let Ok(mut m) = self.limiter.0.lock() {
            if let Some(n) = m.get_mut(&self.ip) {
                *n -= 1;
                if *n == 0 {
                    m.remove(&self.ip);
                }
            }
        }
    }
}

/// Accept connections until `shutdown` flips to `true`.
pub async fn serve(listener: TcpListener, core: Arc<Core>, mut shutdown: watch::Receiver<bool>) {
    let permits = Arc::new(Semaphore::new(MAX_CONNECTIONS));
    let per_ip = Arc::new(IpLimiter::default());
    loop {
        tokio::select! {
            _ = shutdown.changed() => break,
            acc = listener.accept() => {
                let Ok((stream, peer)) = acc else { continue };
                if !core.is_lan_allowed(peer.ip()) {
                    tracing::warn!("rejected non-LAN peer {peer}");
                    continue;
                }
                let Some(slot) = per_ip.try_acquire(peer.ip()) else {
                    tracing::warn!("too many connections from {}; dropping {peer}", peer.ip());
                    continue;
                };
                let Ok(permit) = permits.clone().try_acquire_owned() else {
                    tracing::warn!("too many connections; dropping {peer}");
                    continue;
                };
                let core = core.clone();
                let mut sd = shutdown.clone();
                tokio::spawn(async move {
                    tokio::select! {
                        _ = connection(stream, peer.ip(), core) => {}
                        _ = sd.changed() => {}
                    }
                    drop(permit);
                    drop(slot);
                });
            }
        }
    }
}

async fn connection(stream: TcpStream, peer: IpAddr, core: Arc<Core>) {
    let mut session = Session::with_peer(now_ms(), peer);
    connection_inner(stream, &core, &mut session).await;
    core.end_session(&mut session);
}

/// Browsers always send `Origin` on WebSocket handshakes; the device never
/// does. Refusing such handshakes keeps web pages away from the agent.
fn reject_browsers(req: &Request, resp: Response) -> Result<Response, ErrorResponse> {
    if req.headers().contains_key("origin") {
        tracing::warn!("rejected WebSocket handshake carrying an Origin header");
        let mut r = ErrorResponse::new(Some("browser connections are not allowed".into()));
        *r.status_mut() = StatusCode::FORBIDDEN;
        return Err(r);
    }
    Ok(resp)
}

async fn connection_inner(stream: TcpStream, core: &Arc<Core>, session: &mut Session) {
    // Transport limit is a bit above the protocol limit so that oversize
    // messages get a proper MSG_TOO_LARGE answer instead of a dropped socket.
    let cfg = WebSocketConfig::default()
        .max_message_size(Some(MAX_MESSAGE_BYTES * 4))
        .max_frame_size(Some(MAX_MESSAGE_BYTES * 4));
    let accept =
        tokio_tungstenite::accept_hdr_async_with_config(stream, reject_browsers, Some(cfg));
    let Ok(Ok(mut ws)) = tokio::time::timeout(Duration::from_secs(10), accept).await else {
        return;
    };
    let mut events = core.subscribe();
    let mut ui_events = core.subscribe_ui();
    // Unauthenticated connections get a fixed deadline that messages do not
    // move; only authentication (and, once, a successful `pair`) does.
    let mut deadline = Instant::now() + AUTH_TIMEOUT;
    let mut pair_extended = false;
    let mut synced = false;
    // What this device was told last, by state key.
    let mut told = HashMap::new();
    loop {
        enum Ev {
            Msg(Option<Result<Message, tokio_tungstenite::tungstenite::Error>>),
            State(Result<(String, String), broadcast::error::RecvError>),
            Ui(Result<Arc<UiRequest>, broadcast::error::RecvError>),
            Timeout,
        }
        let authed = session.device().is_some();
        let ev = tokio::select! {
            m = ws.next() => Ev::Msg(m),
            e = events.recv(), if authed => Ev::State(e),
            u = ui_events.recv(), if authed => Ev::Ui(u),
            _ = tokio::time::sleep_until(deadline) => Ev::Timeout,
        };
        match ev {
            Ev::Timeout => break,
            Ev::Msg(None) | Ev::Msg(Some(Err(_))) => break,
            Ev::Msg(Some(Ok(Message::Close(_)))) => break,
            Ev::Msg(Some(Ok(Message::Text(t)))) => {
                let c = core.clone();
                let text = t.as_str().to_owned();
                // handlers may block briefly (keyboard injection)
                let out = tokio::task::block_in_place(|| c.handle(session, &text, now_ms()));
                if session.device().is_some() {
                    deadline = Instant::now() + IDLE_TIMEOUT;
                } else if out.awaiting_confirm && !pair_extended {
                    pair_extended = true;
                    deadline = Instant::now() + PAIR_CONFIRM_TIMEOUT;
                }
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
                    // authenticated: send the current state (counter starts at
                    // 1). It contains the changes queued until now; they need
                    // not follow it, or old volumes would show up again.
                    events = core.subscribe();
                    if push_snapshot(&mut ws, core, session, &mut told)
                        .await
                        .is_err()
                    {
                        break;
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
                if push_state(&mut ws, core, session, &k, &v).await.is_err() {
                    break; // send failed, or the device was unpaired
                }
                told.insert(k, v);
            }
            Ev::Ui(Ok(req)) => {
                let Some(dev) = session.device().map(str::to_owned) else {
                    continue;
                };
                if req.device.as_deref().is_some_and(|d| d != dev) {
                    continue;
                }
                let Some(tok) = core.token_for(&dev) else {
                    break;
                };
                let Some(link) = session.link_mut() else {
                    continue;
                };
                // the image was converted once by `Core::push_ui`; this only signs
                match crate::ui_cli::build_set(
                    &req.set_args(),
                    core.next_ui_seq(),
                    now_ms(),
                    &tok,
                    link,
                ) {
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
            Ev::State(Err(broadcast::error::RecvError::Lagged(_))) => {
                // The device reads slowly and changes were dropped. All states
                // share the queue: a turning volume knob may have pushed out
                // the last mute change, so send what differs.
                events = core.subscribe();
                if push_snapshot(&mut ws, core, session, &mut told)
                    .await
                    .is_err()
                {
                    break;
                }
            }
            Ev::State(Err(_)) => break,
        }
    }
}

/// Send the current value of every state that differs from what the device was
/// told. An unchanged state is left out: its rules would draw over what
/// `ui set` put on the same key meanwhile.
async fn push_snapshot(
    ws: &mut tokio_tungstenite::WebSocketStream<TcpStream>,
    core: &Arc<Core>,
    session: &mut Session,
    told: &mut HashMap<String, String>,
) -> Result<(), ()> {
    for (k, v) in core.state_snapshot() {
        if told.get(&k) != Some(&v) {
            push_state(ws, core, session, &k, &v).await?;
            told.insert(k, v);
        }
    }
    Ok(())
}

/// Send one `state` event followed by the display messages of the rules it
/// triggers. Counter values are taken in send order. `Err` = stop the
/// connection (send failure, or the device is no longer paired).
async fn push_state(
    ws: &mut tokio_tungstenite::WebSocketStream<TcpStream>,
    core: &Arc<Core>,
    session: &mut Session,
    key: &str,
    value: &str,
) -> Result<(), ()> {
    let Some(dev) = session.device().map(str::to_owned) else {
        return Ok(());
    };
    let Some(tok) = core.token_for(&dev) else {
        return Err(());
    };
    let Some(link) = session.link_mut() else {
        return Ok(());
    };
    let ev = Event::state(key, value, now_ms(), &tok, link);
    let json = serde_json::to_string(&ev).expect("event serializes");
    ws.send(Message::text(json)).await.map_err(|_| ())?;
    // rule images are converted once and cached; a cache miss decodes here
    let msgs = tokio::task::block_in_place(|| core.rule_messages(key, value, &tok, now_ms(), link));
    for m in msgs {
        ws.send(Message::text(m)).await.map_err(|_| ())?;
    }
    Ok(())
}

/// A probe that takes longer has no answer: the state is unknown until it
/// returns.
const PROBE_TIMEOUT: Duration = Duration::from_secs(2);

/// Poll one probe every `interval` and publish changes. The probe runs on a
/// blocking thread (it may spawn a process or call into the OS). Run one
/// poller per state: a probe that hangs then stops only its own state. It is
/// waited for, not started again, so hanging probes do not pile up.
pub async fn run_state_poller(
    core: Arc<Core>,
    mut poller: crate::state::StatePoller,
    interval: Duration,
) {
    let mut tick = tokio::time::interval(interval);
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    loop {
        tick.tick().await;
        let read = poller.reader();
        let mut probe = tokio::task::spawn_blocking(move || read());
        let done = match tokio::time::timeout(PROBE_TIMEOUT, &mut probe).await {
            Ok(done) => done,
            Err(_) => {
                if let Some((k, v)) = poller.observe(None) {
                    core.publish_state(k, &v);
                }
                probe.await
            }
        };
        let Ok(cur) = done else {
            continue;
        };
        if let Some((k, v)) = poller.observe(cur) {
            core.publish_state(k, &v);
        }
    }
}
