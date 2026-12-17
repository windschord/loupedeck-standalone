//! End-to-end over a real WebSocket on loopback: pairing, signed commands,
//! rejection of forged/replayed messages, state push.

use futures_util::{SinkExt, StreamExt};
use ldp_agent::actions::{Executor, SystemOps};
use ldp_agent::config::Config;
use ldp_agent::handler::Core;
use ldp_agent::input::{InputBackend, InputError, KeyName};
use ldp_agent::server;
use ldp_agent::tokens::MemoryStore;
use ldp_protocol::mac::{b64_decode, b64_encode};
use ldp_protocol::{Envelope, Event, MediaAction};
use serde_json::{json, Value};
use std::sync::{Arc, Mutex};
use tokio::sync::watch;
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

    // pair
    let (mut ws, _) = tokio_tungstenite::connect_async(&url).await.unwrap();
    let code = core.open_pairing(now());
    let r = rpc(
        &mut ws,
        msg(
            None,
            "p",
            2,
            "pair",
            json!({"code": code, "name": "Loupedeck"}),
        ),
    )
    .await;
    assert_eq!(r["ok"], true, "{r}");
    let token = b64_decode(r["data"]["token"].as_str().unwrap()).unwrap();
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
    assert!(ev.verify(&token));

    let _ = stop.send(true);
}
