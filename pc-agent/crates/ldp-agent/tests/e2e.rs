//! End-to-end over a real WebSocket on loopback: pairing, signed commands,
//! rejection of forged/replayed messages, state push.

use futures_util::{SinkExt, StreamExt};
use ldp_agent::actions::{Executor, SystemOps};
use ldp_agent::config::Config;
use ldp_agent::handler::Core;
use ldp_agent::input::{InputBackend, InputError, KeyName};
use ldp_agent::server;
use ldp_agent::state::{MuteProbe, StatePoller, VolumeProbe};
use ldp_agent::tokens::MemoryStore;
use ldp_protocol::mac::{b64_decode, b64_encode};
use ldp_protocol::pair;
use ldp_protocol::ui::Reassembler;
use ldp_protocol::{Envelope, Event, MediaAction};
use serde_json::{json, Value};
use std::sync::{Arc, Mutex};
use tokio::sync::watch;
use tokio_tungstenite::tungstenite::client::IntoClientRequest;
use tokio_tungstenite::tungstenite::Message;

#[derive(Default, Clone)]
struct Rec(Arc<Mutex<Vec<String>>>);

impl InputBackend for Rec {
    fn hotkey(&self, k: &[KeyName]) -> Result<(), InputError> {
        self.0.lock().unwrap().push(format!("hotkey {k:?}"));
        Ok(())
    }
    fn text(&self, s: &str) -> Result<(), InputError> {
        self.0.lock().unwrap().push(format!("text {s}"));
        Ok(())
    }
    fn media(&self, a: MediaAction) -> Result<(), InputError> {
        self.0.lock().unwrap().push(format!("media {a:?}"));
        Ok(())
    }
}
impl SystemOps for Rec {
    fn open_url(&self, _: &str) -> Result<(), String> {
        Ok(())
    }
    fn spawn(&self, _: &str, _: &[String]) -> Result<(), String> {
        Ok(())
    }
}

fn now() -> u64 {
    ldp_agent::now_ms()
}

fn msg(token: Option<&[u8]>, id: &str, nonce: u8, cmd: &str, args: Value) -> String {
    let mut e = Envelope {
        v: 1,
        dev: "dev-e2e".into(),
        id: id.into(),
        ts: now(),
        nonce: b64_encode(&[nonce; 16]),
        cmd: cmd.into(),
        args: args.as_object().cloned().unwrap_or_default(),
        mac: None,
    };
    if let Some(t) = token {
        e.sign(t).unwrap();
    }
    serde_json::to_string(&e).unwrap()
}

type Ws =
    tokio_tungstenite::WebSocketStream<tokio_tungstenite::MaybeTlsStream<tokio::net::TcpStream>>;

async fn rpc(ws: &mut Ws, text: String) -> Value {
    ws.send(Message::text(text)).await.unwrap();
    loop {
        let m = tokio::time::timeout(std::time::Duration::from_secs(5), ws.next())
            .await
            .expect("timeout")
            .expect("closed")
            .expect("error");
        if let Message::Text(t) = m {
            let v: Value = serde_json::from_str(t.as_str()).unwrap();
            if v.get("event").is_none() {
                return v;
            }
        }
    }
}

/// Device ephemeral secret of the tests.
const SK_D: [u8; 32] = [0x11; 32];
/// Nonce byte of the `pair_confirm` (= the connection's `cnonce`).
const CONFIRM_NONCE: u8 = 0xE0;

/// Full pairing handshake on `ws`: `pair` -> key confirmation -> `pair_confirm`.
/// Returns the derived token. The connection is authenticated afterwards
/// and its `cnonce` is `[CONFIRM_NONCE; 16]`.
async fn pair_over_ws(ws: &mut Ws, core: &Core, nonce: u8) -> Vec<u8> {
    let code = core.open_pairing(now());
    let r = rpc(
        ws,
        msg(
            None,
            "p",
            nonce,
            "pair",
            json!({"code": code, "name": "Loupedeck", "pk": b64_encode(&pair::public_key(&SK_D))}),
        ),
    )
    .await;
    assert_eq!(r["ok"], true, "{r}");
    assert!(
        r["data"].get("token").is_none(),
        "token must not be on the wire"
    );
    let pk_a = pair::decode_public_key(r["data"]["pk"].as_str().unwrap()).unwrap();
    let (_, d) = pair::device_derive(&SK_D, &pk_a, &code, "dev-e2e").unwrap();
    let conf = b64_decode(r["data"]["confirm"].as_str().unwrap()).unwrap();
    assert!(pair::verify_confirm_agent(&d, &conf));
    let r = rpc(
        ws,
        msg(
            Some(&d.token),
            "pc",
            CONFIRM_NONCE,
            "pair_confirm",
            json!({"confirm": b64_encode(&pair::confirm_device(&d))}),
        ),
    )
    .await;
    assert_eq!(r["ok"], true, "{r}");
    d.token.to_vec()
}

fn test_core(rec: &Rec) -> Arc<Core> {
    Arc::new(Core::new(
        Config {
            id: "e2e".into(),
            ..Config::default()
        },
        None,
        Arc::new(MemoryStore::default()),
        Executor::new(Box::new(rec.clone()), Box::new(rec.clone())),
    ))
}

async fn start(core: &Arc<Core>) -> (String, watch::Sender<bool>) {
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let addr = listener.local_addr().unwrap();
    let (stop, stop_rx) = watch::channel(false);
    tokio::spawn(server::serve(listener, core.clone(), stop_rx));
    (format!("ws://{addr}/"), stop)
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn pair_and_control_over_websocket() {
    let rec = Rec::default();
    let cfg = Config {
        id: "e2e".into(),
        ..Config::default()
    };
    let core = Arc::new(Core::new(
        cfg,
        None,
        Arc::new(MemoryStore::default()),
        Executor::new(Box::new(rec.clone()), Box::new(rec.clone())),
    ));
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let addr = listener.local_addr().unwrap();
    let (stop, stop_rx) = watch::channel(false);
    tokio::spawn(server::serve(listener, core.clone(), stop_rx));
    let url = format!("ws://{addr}/");

    // unpaired: commands are refused
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let r = rpc(
        &mut ws,
        msg(Some(&[1; 32]), "x", 1, "text", json!({"s":"nope"})),
    )
    .await;
    assert_eq!(r["ok"], false);
    assert_eq!(r["err"], "UNAUTHENTICATED");
    assert!(rec.0.lock().unwrap().is_empty());

    // pair (X25519 + confirmation); the connection is authenticated afterwards
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let token = pair_over_ws(&mut ws, &core, 2).await;
    assert_eq!(token.len(), 32);

    // commands
    let r = rpc(
        &mut ws,
        msg(
            Some(&token),
            "h",
            3,
            "hotkey",
            json!({"keys":["ctrl","shift","m"]}),
        ),
    )
    .await;
    assert_eq!(r["ok"], true, "{r}");
    let r = rpc(
        &mut ws,
        msg(Some(&token), "t", 4, "text", json!({"s":"hello"})),
    )
    .await;
    assert_eq!(r["ok"], true);
    let r = rpc(
        &mut ws,
        msg(Some(&token), "m", 5, "media", json!({"action":"vol_up"})),
    )
    .await;
    assert_eq!(r["ok"], true);
    assert_eq!(r["id"], "m");
    assert_eq!(
        rec.0.lock().unwrap().as_slice(),
        [
            "hotkey [Ctrl, Shift, Char('m')]",
            "text hello",
            "media VolUp"
        ]
    );

    // replay of the same signed message
    let replay = msg(Some(&token), "r", 6, "text", json!({"s":"once"}));
    assert_eq!(rpc(&mut ws, replay.clone()).await["ok"], true);
    let r = rpc(&mut ws, replay).await;
    assert_eq!(r["err"], "REPLAY");

    // state push is signed with the device token
    core.publish_state("mute", "1");
    let m = tokio::time::timeout(std::time::Duration::from_secs(5), ws.next())
        .await
        .unwrap()
        .unwrap()
        .unwrap();
    let ev: Event = serde_json::from_str(m.into_text().unwrap().as_str()).unwrap();
    assert_eq!((ev.key.as_str(), ev.value.as_str()), ("mute", "1"));
    // bound to this connection: cnonce = nonce of the pair_confirm, n starts at 1
    let cnonce = [CONFIRM_NONCE; 16];
    assert_eq!(ev.n, 1);
    assert!(ev.verify(&token, &cnonce));
    assert!(!ev.verify(&token, &[0u8; 16]));
    let mut rx = Reassembler::new(cnonce);
    rx.accept_state(&ev, &token, now()).unwrap();
    // recorded and replayed (same connection or not): refused
    assert!(rx.accept_state(&ev, &token, now()).is_err());

    let _ = stop.send(true);
}

/// Probe whose value the test flips: 0 unknown, 1 unmuted, 2 muted.
#[derive(Clone)]
struct FakeProbe(Arc<std::sync::atomic::AtomicU8>);
impl MuteProbe for FakeProbe {
    fn is_muted(&self) -> Option<bool> {
        match self.0.load(std::sync::atomic::Ordering::SeqCst) {
            0 => None,
            1 => Some(false),
            _ => Some(true),
        }
    }
}

/// Probe whose value the test sets; 255 = unknown.
struct FakeVolume(Arc<std::sync::atomic::AtomicU8>);
impl VolumeProbe for FakeVolume {
    fn volume(&self) -> Option<u8> {
        Some(self.0.load(std::sync::atomic::Ordering::SeqCst)).filter(|v| *v != 255)
    }
}

async fn next_event(ws: &mut Ws) -> Value {
    loop {
        let m = tokio::time::timeout(std::time::Duration::from_secs(5), ws.next())
            .await
            .expect("timeout waiting for a message")
            .expect("closed")
            .expect("error");
        if let Message::Text(t) = m {
            let v: Value = serde_json::from_str(t.as_str()).unwrap();
            if v.get("event").is_some() {
                return v;
            }
        }
    }
}

/// Mute probe -> state push -> `[[rules]]` -> `ui` / `ui_clear` on the wire,
/// and `ldp-agent ui set` through the local IPC to the connected device.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn mute_probe_drives_state_rules_and_ipc() {
    let rec = Rec::default();
    let cfg = Config::parse(
        "id = \"e2e\"\n[[rules]]\ntrigger = \"mute\"\ntarget = { kind = \"key\", id = 3 }\nlabel = \"MUTED\"\nbg = \"#cc0000\"\n",
    )
    .unwrap();
    let core = Arc::new(Core::new(
        cfg,
        None,
        Arc::new(MemoryStore::default()),
        Executor::new(Box::new(rec.clone()), Box::new(rec.clone())),
    ));
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let addr = listener.local_addr().unwrap();
    let (stop, stop_rx) = watch::channel(false);
    tokio::spawn(server::serve(listener, core.clone(), stop_rx.clone()));

    let state = Arc::new(std::sync::atomic::AtomicU8::new(2));
    tokio::spawn(server::run_state_poller(
        core.clone(),
        StatePoller::new(Arc::new(FakeProbe(state.clone()))),
        std::time::Duration::from_millis(20),
    ));

    // IPC listener as the agent binary sets it up
    let dir = tempfile::tempdir().unwrap();
    let cfg_path = dir.path().join("config.toml");
    let ipc_listener = ldp_agent::ipc::bind().await.unwrap();
    let token = ldp_agent::ipc::new_token();
    ldp_agent::ipc::write_info(
        &ldp_agent::ipc::info_path(&cfg_path),
        &ldp_agent::ipc::IpcInfo {
            port: ipc_listener.local_addr().unwrap().port(),
            token: token.clone(),
        },
    )
    .unwrap();
    tokio::spawn(ldp_agent::ipc::serve(
        ipc_listener,
        core.clone(),
        token,
        stop_rx,
    ));

    // let the poller publish "muted" before the device connects
    tokio::time::sleep(std::time::Duration::from_millis(200)).await;

    let (mut ws, _) = tokio_tungstenite::connect_async(format!("ws://{addr}/"))
        .await
        .unwrap();
    // the authenticating message (`pair_confirm` here) registers the
    // connection; then the current state and the active rule are sent
    let code = core.open_pairing(now());
    let r = rpc(
        &mut ws,
        msg(
            None,
            "p",
            2,
            "pair",
            json!({"code": code, "name": "Loupedeck", "pk": b64_encode(&pair::public_key(&SK_D))}),
        ),
    )
    .await;
    let pk_a = pair::decode_public_key(r["data"]["pk"].as_str().unwrap()).unwrap();
    let (_, d) = pair::device_derive(&SK_D, &pk_a, &code, "dev-e2e").unwrap();
    let token = d.token.to_vec();
    ws.send(Message::text(msg(
        Some(&token),
        "pc",
        CONFIRM_NONCE,
        "pair_confirm",
        json!({"confirm": b64_encode(&pair::confirm_device(&d))}),
    )))
    .await
    .unwrap();
    let cnonce = [CONFIRM_NONCE; 16];
    let mut rx = Reassembler::new(cnonce);
    let ev = next_event(&mut ws).await;
    assert_eq!(
        (ev["event"].as_str(), ev["value"].as_str(), ev["n"].as_u64()),
        (Some("state"), Some("1"), Some(1))
    );
    rx.accept_state(&serde_json::from_value(ev).unwrap(), &token, now())
        .unwrap();
    let ui: ldp_protocol::ui::UiEvent = serde_json::from_value(next_event(&mut ws).await).unwrap();
    assert_eq!(ui.n, 2);
    assert_eq!(ui.label.as_deref(), Some("MUTED"));
    let first_ui = ui.clone();
    assert!(rx.accept_ui(ui, &token, now()).unwrap().is_some());

    // unmute: state push + ui_clear for the rule's target
    state.store(1, std::sync::atomic::Ordering::SeqCst);
    let ev = next_event(&mut ws).await;
    assert_eq!(
        (ev["event"].as_str(), ev["value"].as_str(), ev["n"].as_u64()),
        (Some("state"), Some("0"), Some(3))
    );
    rx.accept_state(&serde_json::from_value(ev).unwrap(), &token, now())
        .unwrap();
    let clear: ldp_protocol::ui::UiClearEvent =
        serde_json::from_value(next_event(&mut ws).await).unwrap();
    assert_eq!(rx.accept_clear(&clear, &token, now()).unwrap().id, 3);
    // an eavesdropper replays the recorded "MUTED" ui after the unmute:
    // the key must not show MUTED again
    assert_eq!(
        rx.accept_ui(first_ui, &token, now()).err(),
        Some(ldp_protocol::ErrorCode::Replay)
    );

    // `ui set` through the local IPC reaches the authenticated device, signed
    let req = ldp_agent::ipc::IpcUiRequest {
        device: None,
        target: ldp_agent::ui_cli::target_for_key(5),
        label: Some("HELLO".into()),
        fg: None,
        bg: Some("#00ff00".into()),
        image_png_b64: None,
    };
    let p = cfg_path.clone();
    let n = tokio::task::spawn_blocking(move || ldp_agent::ipc::send_ui(&p, &req))
        .await
        .unwrap()
        .unwrap();
    assert_eq!(n, 1);
    let ui: ldp_protocol::ui::UiEvent = serde_json::from_value(next_event(&mut ws).await).unwrap();
    assert!(rx.accept_ui(ui.clone(), &token, now()).unwrap().is_some());
    assert_eq!(ui.label.as_deref(), Some("HELLO"));

    let _ = stop.send(true);
}

/// Browsers cannot connect: any handshake carrying `Origin` is answered 403.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn websocket_handshake_with_origin_is_refused() {
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let mut req = url.as_str().into_client_request().unwrap();
    req.headers_mut()
        .insert("origin", "https://evil.example".parse().unwrap());
    match tokio_tungstenite::connect_async(req).await {
        Err(tokio_tungstenite::tungstenite::Error::Http(resp)) => {
            assert_eq!(resp.status().as_u16(), 403)
        }
        other => panic!("expected an HTTP 403, got {:?}", other.map(|_| "connected")),
    }
    // the same handshake without Origin works, and so does pairing
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    pair_over_ws(&mut ws, &core, 2).await;
    let _ = stop.send(true);
}

/// An unauthenticated connection cannot hold a slot by sending garbage:
/// it is dropped after a few bad messages, or after the authentication
/// deadline at the latest (the deadline is not moved by messages).
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn unauthenticated_connections_do_not_hold_slots() {
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;

    // (a) three bad messages -> closed quickly
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    for _ in 0..3 {
        let _ = ws.send(Message::text("garbage")).await;
    }
    let end = tokio::time::timeout(std::time::Duration::from_secs(3), async {
        let mut answers = 0;
        while let Some(Ok(m)) = ws.next().await {
            if m.is_text() {
                answers += 1;
            }
        }
        answers
    })
    .await;
    assert_eq!(end, Ok(3), "3 answers, then the connection is closed");

    // (b) one bad message, then silence: closed at the 10 s deadline even
    // though a message arrived (old behaviour: extended to 300 s)
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let t0 = std::time::Instant::now();
    assert_eq!(rpc(&mut ws, "garbage".into()).await["err"], "BAD_REQUEST");
    let end = tokio::time::timeout(std::time::Duration::from_secs(14), async {
        while let Some(Ok(_)) = ws.next().await {}
    })
    .await;
    assert!(end.is_ok(), "connection still open after the deadline");
    let held = t0.elapsed();
    assert!(
        held >= std::time::Duration::from_secs(8) && held < std::time::Duration::from_secs(13),
        "closed after {held:?}"
    );
    let _ = stop.send(true);
}

/// One source address may hold at most 4 connections.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn per_ip_connection_cap() {
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let mut held = Vec::new();
    for _ in 0..server::MAX_CONNECTIONS_PER_IP {
        held.push(tokio_tungstenite::connect_async(&url).await.unwrap().0);
    }
    // the next one from the same address is dropped before the handshake
    assert!(tokio_tungstenite::connect_async(&url).await.is_err());
    // a slot frees up when a connection ends
    let mut first = held.remove(0);
    first.close(None).await.unwrap();
    drop(first);
    let mut ok = false;
    for _ in 0..50 {
        if tokio_tungstenite::connect_async(&url).await.is_ok() {
            ok = true;
            break;
        }
        tokio::time::sleep(std::time::Duration::from_millis(50)).await;
    }
    assert!(ok, "slot was not released");
    let _ = stop.send(true);
}

/// A recorded `hello`/`pair_confirm` cannot be replayed to open a connection
/// of the attacker's choosing, and a wrong pairing code never yields a token.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn hello_replay_and_wrong_code() {
    let rec = Rec::default();
    let core = test_core(&rec);
    let (url, stop) = start(&core).await;
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let token = pair_over_ws(&mut ws, &core, 2).await;
    drop(ws);

    let hello = msg(Some(&token), "h", 9, "hello", json!({}));
    let (mut a, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    assert_eq!(rpc(&mut a, hello.clone()).await["ok"], true);
    let (mut b, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    assert_eq!(rpc(&mut b, hello).await["err"], "REPLAY");
    // commands before hello are refused
    let (mut c, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let r = rpc(&mut c, msg(Some(&token), "t", 10, "text", json!({"s":"x"}))).await;
    assert_eq!(r["err"], "UNAUTHENTICATED");
    assert!(rec.0.lock().unwrap().is_empty());

    // wrong code
    let (mut d, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let code = core.open_pairing(now());
    let wrong = if code == "000000" { "000001" } else { "000000" };
    let r = rpc(
        &mut d,
        msg(
            None,
            "p",
            11,
            "pair",
            json!({"code": wrong, "name": "x", "pk": b64_encode(&pair::public_key(&SK_D))}),
        ),
    )
    .await;
    assert_eq!(r["ok"], false);
    assert!(r.get("data").is_none());
    let _ = stop.send(true);
}

/// `state` events as `key=value`, other events by name.
async fn next_event_text(ws: &mut Ws) -> String {
    let e = next_event(ws).await;
    match e["event"].as_str() {
        Some("state") => format!(
            "{}={}",
            e["key"].as_str().unwrap(),
            e["value"].as_str().unwrap()
        ),
        other => other.unwrap().to_owned(),
    }
}

/// The volume reaches connected and late devices next to the mute state, and
/// never touches the `mute` rules.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn volume_follows_the_pc_without_touching_mute_rules() {
    use std::sync::atomic::{AtomicU8, Ordering::SeqCst};
    let rec = Rec::default();
    let cfg = Config::parse(
        "id = \"e2e\"\n[[rules]]\ntrigger = \"mute\"\ntarget = { kind = \"key\", id = 3 }\nlabel = \"MUTED\"\n",
    )
    .unwrap();
    let core = Arc::new(Core::new(
        cfg,
        None,
        Arc::new(MemoryStore::default()),
        Executor::new(Box::new(rec.clone()), Box::new(rec.clone())),
    ));
    let (url, stop) = start(&core).await;
    let mute = Arc::new(AtomicU8::new(2));
    let volume = Arc::new(AtomicU8::new(40));
    for poller in [
        StatePoller::new(Arc::new(FakeProbe(mute.clone()))),
        StatePoller::volume(Arc::new(FakeVolume(volume.clone()))),
    ] {
        tokio::spawn(server::run_state_poller(
            core.clone(),
            poller,
            std::time::Duration::from_millis(20),
        ));
    }
    while core.state_snapshot().len() < 2 {
        tokio::time::sleep(std::time::Duration::from_millis(5)).await;
    }

    // the current state after the authentication
    let (mut a, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let token = pair_over_ws(&mut a, &core, 2).await;
    for want in ["mute=1", "ui", "volume=40"] {
        assert_eq!(next_event_text(&mut a).await, want);
    }
    // changes on the PC: one signed event each and nothing else
    volume.store(41, SeqCst);
    let ev: Event = serde_json::from_value(next_event(&mut a).await).unwrap();
    assert_eq!((ev.key.as_str(), ev.value.as_str()), ("volume", "41"));
    assert_eq!(ev.n, 4);
    assert!(ev.verify(&token, &[CONFIRM_NONCE; 16]));
    // the output device disappears
    volume.store(255, SeqCst);
    assert_eq!(next_event_text(&mut a).await, "volume=");

    // a late connector gets the current values
    let (mut b, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let hello = msg(Some(&token), "h", 9, "hello", json!({}));
    assert_eq!(rpc(&mut b, hello).await["ok"], true);
    for want in ["mute=1", "ui", "volume="] {
        assert_eq!(next_event_text(&mut b).await, want);
    }

    // the device is back with the volume it had; mute and its rule still work
    volume.store(41, SeqCst);
    for ws in [&mut a, &mut b] {
        assert_eq!(next_event_text(ws).await, "volume=41");
    }
    mute.store(1, SeqCst);
    for ws in [&mut a, &mut b] {
        assert_eq!(next_event_text(ws).await, "mute=0");
        assert_eq!(next_event_text(ws).await, "ui_clear");
    }
    let _ = stop.send(true);
}

/// Changes between connecting and authenticating are only in the snapshot.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn volume_changes_before_authentication_are_not_replayed() {
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    // an answer proves that the connection is served (subscribed)
    assert_eq!(rpc(&mut ws, "garbage".into()).await["err"], "BAD_REQUEST");
    for v in ["10", "20", "30"] {
        core.publish_state("volume", v);
    }
    pair_over_ws(&mut ws, &core, 2).await;
    assert_eq!(next_event_text(&mut ws).await, "volume=30");
    core.publish_state("volume", "31");
    assert_eq!(next_event_text(&mut ws).await, "volume=31");
    let _ = stop.send(true);
}

/// A device that cannot keep up with a turning volume knob still learns the
/// latest value of every state.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn mute_change_is_not_lost_in_a_flood_of_volume_changes() {
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    pair_over_ws(&mut ws, &core, 2).await;
    for i in 0..4000 {
        if i == 2000 {
            core.publish_state("mute", "1");
        }
        core.publish_state("volume", &(i % 100).to_string());
    }
    core.publish_state("volume", "100");
    let mut muted = false;
    loop {
        match next_event_text(&mut ws).await.as_str() {
            "mute=1" => muted = true,
            "volume=100" => break,
            _ => {}
        }
    }
    assert!(muted, "the mute change was lost");
    let _ = stop.send(true);
}

/// Catching up after a flood does not repeat the rules of an unchanged state:
/// they would draw over what `ui set` put on the same key meanwhile.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn flood_of_volume_changes_does_not_repeat_mute_rules() {
    let rec = Rec::default();
    let cfg = Config::parse(
        "id = \"e2e\"\n[[rules]]\ntrigger = \"mute\"\ntarget = { kind = \"key\", id = 3 }\nlabel = \"MUTED\"\n",
    )
    .unwrap();
    let core = Arc::new(Core::new(
        cfg,
        None,
        Arc::new(MemoryStore::default()),
        Executor::new(Box::new(rec.clone()), Box::new(rec.clone())),
    ));
    let (url, stop) = start(&core).await;
    core.publish_state("mute", "1");
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    pair_over_ws(&mut ws, &core, 2).await;
    for want in ["mute=1", "ui"] {
        assert_eq!(next_event_text(&mut ws).await, want);
    }
    for i in 0..4000 {
        core.publish_state("volume", &(i % 100).to_string());
    }
    core.publish_state("volume", "100");
    loop {
        let e = next_event_text(&mut ws).await;
        if e == "volume=100" {
            break;
        }
        assert!(e.starts_with("volume="), "{e}");
    }
    let _ = stop.send(true);
}

/// A known volume is taken back when the OS stops answering: the number on the
/// device may be wrong by then.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn volume_is_unknown_while_the_probe_hangs() {
    /// Answers with what the test sends, blocks until then.
    struct Slow(Mutex<std::sync::mpsc::Receiver<u8>>);
    impl VolumeProbe for Slow {
        fn volume(&self) -> Option<u8> {
            self.0.lock().unwrap().recv().ok()
        }
    }
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let (answer, rx) = std::sync::mpsc::channel();
    tokio::spawn(server::run_state_poller(
        core.clone(),
        StatePoller::volume(Arc::new(Slow(Mutex::new(rx)))),
        std::time::Duration::from_millis(20),
    ));
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    pair_over_ws(&mut ws, &core, 2).await;
    answer.send(40).unwrap();
    assert_eq!(next_event_text(&mut ws).await, "volume=40");
    assert_eq!(next_event_text(&mut ws).await, "volume=");
    assert_eq!(core.state_snapshot(), [("volume".into(), "".into())]);
    // it answers after all
    answer.send(40).unwrap();
    assert_eq!(next_event_text(&mut ws).await, "volume=40");
    drop(answer);
    let _ = stop.send(true);
}

/// An OS call that never returns must not stop the mute state or the server.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn hanging_volume_probe_stops_only_the_volume() {
    /// Blocks until the test drops the sender.
    struct Hang(Mutex<std::sync::mpsc::Receiver<()>>);
    impl VolumeProbe for Hang {
        fn volume(&self) -> Option<u8> {
            let _ = self.0.lock().unwrap().recv();
            None
        }
    }
    let core = test_core(&Rec::default());
    let (url, stop) = start(&core).await;
    let mute = Arc::new(std::sync::atomic::AtomicU8::new(1));
    let (release, hang) = std::sync::mpsc::channel();
    for poller in [
        StatePoller::volume(Arc::new(Hang(Mutex::new(hang)))),
        StatePoller::new(Arc::new(FakeProbe(mute.clone()))),
    ] {
        tokio::spawn(server::run_state_poller(
            core.clone(),
            poller,
            std::time::Duration::from_millis(20),
        ));
    }
    while core.state_snapshot().is_empty() {
        tokio::time::sleep(std::time::Duration::from_millis(5)).await;
    }
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let token = pair_over_ws(&mut ws, &core, 2).await;
    assert_eq!(next_event_text(&mut ws).await, "mute=0");
    mute.store(2, std::sync::atomic::Ordering::SeqCst);
    assert_eq!(next_event_text(&mut ws).await, "mute=1");
    let r = rpc(&mut ws, msg(Some(&token), "g", 3, "ping", json!({}))).await;
    assert_eq!(r["ok"], true);
    drop(release);
    let _ = stop.send(true);
}
