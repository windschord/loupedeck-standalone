//! Transport independent request handling.
//!
//! Order of checks for every text message:
//!
//! 1. per-connection rate limit
//! 2. size / JSON / version / field validation ([`Envelope::parse`])
//! 3. `pair` is the only command accepted without a MAC
//! 4. device must be paired and have a stored token
//! 5. HMAC-SHA256 verification (constant time)
//! 6. timestamp window (|ts - now| <= 30 s)
//! 7. nonce replay cache (only after the MAC is known to be valid)
//! 8. command validation and execution

use crate::actions::Executor;
use crate::config::{Config, Device};
use crate::pairing::Pairing;
use crate::ratelimit::RateLimiter;
use crate::tokens::TokenStore;
use ldp_protocol::mac::b64_encode;
use ldp_protocol::replay::{check_timestamp, ReplayCache};
use ldp_protocol::{Command, Envelope, ErrorCode, Response, TOKEN_BYTES};
use serde_json::json;
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, RwLock};
use tokio::sync::broadcast;

/// Messages per connection: burst, then refill per second.
pub const RATE_BURST: u32 = 20;
pub const RATE_PER_SEC: u32 = 10;
/// A connection is closed after this many authentication failures.
pub const MAX_AUTH_FAILURES: u32 = 3;

/// A display update requested through the local IPC (`ldp-agent ui set`);
/// every matching connected device gets it signed with its own token.
#[derive(Debug, Clone)]
pub struct UiRequest {
    /// `None` = all connected devices.
    pub device: Option<String>,
    pub target: ldp_protocol::ui::Target,
    pub label: Option<String>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image_png: Option<Vec<u8>>,
}

pub struct Core {
    pub config: RwLock<Config>,
    config_path: Option<PathBuf>,
    tokens: Arc<dyn TokenStore>,
    replay: Mutex<ReplayCache>,
    pub pairing: Mutex<Pairing>,
    exec: Executor,
    state: Mutex<BTreeMap<String, String>>,
    events: broadcast::Sender<(String, String)>,
    ui_seq: std::sync::atomic::AtomicU32,
    ui_bus: broadcast::Sender<Arc<UiRequest>>,
    online: Mutex<BTreeMap<String, usize>>,
}

/// Per-connection state.
pub struct Session {
    limiter: RateLimiter,
    auth_failures: u32,
    dev: Option<String>,
}

impl Session {
    pub fn new(now_ms: u64) -> Self {
        Self {
            limiter: RateLimiter::new(RATE_BURST, RATE_PER_SEC, now_ms),
            auth_failures: 0,
            dev: None,
        }
    }

    /// Device id once a message has been authenticated.
    pub fn device(&self) -> Option<&str> {
        self.dev.as_deref()
    }
}

pub struct Outcome {
    pub response: Response,
    /// Close the connection after sending the response.
    pub close: bool,
}

impl Core {
    pub fn new(
        config: Config,
        config_path: Option<PathBuf>,
        tokens: Arc<dyn TokenStore>,
        exec: Executor,
    ) -> Self {
        let (events, _) = broadcast::channel(32);
        let (ui_bus, _) = broadcast::channel(16);
        Self {
            config: RwLock::new(config),
            config_path,
            tokens,
            replay: Mutex::new(ReplayCache::new(4096)),
            pairing: Mutex::new(Pairing::default()),
            exec,
            state: Mutex::new(BTreeMap::new()),
            events,
            ui_seq: std::sync::atomic::AtomicU32::new(1),
            ui_bus,
            online: Mutex::new(BTreeMap::new()),
        }
    }

    pub fn token_for(&self, dev: &str) -> Option<Vec<u8>> {
        if !self.config.read().ok()?.is_paired(dev) {
            return None;
        }
        self.tokens.get(dev)
    }

    pub fn subscribe(&self) -> broadcast::Receiver<(String, String)> {
        self.events.subscribe()
    }

    /// Record a state value and notify connections.
    pub fn publish_state(&self, key: &str, value: &str) {
        if let Ok(mut s) = self.state.lock() {
            s.insert(key.into(), value.into());
        }
        let _ = self.events.send((key.into(), value.into()));
    }

    pub fn subscribe_ui(&self) -> broadcast::Receiver<Arc<UiRequest>> {
        self.ui_bus.subscribe()
    }

    pub fn next_ui_seq(&self) -> u32 {
        self.ui_seq
            .fetch_add(1, std::sync::atomic::Ordering::Relaxed)
    }

    /// A connection authenticated as `dev`.
    pub fn mark_online(&self, dev: &str) {
        if let Ok(mut m) = self.online.lock() {
            *m.entry(dev.to_owned()).or_insert(0) += 1;
        }
    }

    pub fn mark_offline(&self, dev: &str) {
        if let Ok(mut m) = self.online.lock() {
            if let Some(n) = m.get_mut(dev) {
                *n -= 1;
                if *n == 0 {
                    m.remove(dev);
                }
            }
        }
    }

    /// Devices with at least one authenticated connection.
    pub fn online_devices(&self) -> Vec<String> {
        self.online
            .lock()
            .map(|m| m.keys().cloned().collect())
            .unwrap_or_default()
    }

    /// Validate `req` and hand it to the connected device(s). Returns the
    /// number of devices it was dispatched to. The image is validated here
    /// so that errors reach the caller instead of being logged per connection.
    pub fn push_ui(&self, req: UiRequest) -> Result<usize, String> {
        let spec = crate::ui_cli::SetArgs {
            target: req.target,
            label: req.label.as_deref(),
            fg: req.fg,
            bg: req.bg,
            image_png: req.image_png.as_deref(),
        };
        // dry run with a throw-away token: surfaces every validation error
        crate::ui_cli::build_set(&spec, 0, crate::now_ms(), &[0u8; TOKEN_BYTES])
            .map_err(|e| e.to_string())?;
        let online = self.online_devices();
        let n = match &req.device {
            Some(d) => usize::from(online.iter().any(|o| o == d)),
            None => online.len(),
        };
        if n == 0 {
            return Err(match &req.device {
                Some(d) => format!("device {d} is not connected"),
                None => "no device is connected".into(),
            });
        }
        let _ = self.ui_bus.send(Arc::new(req));
        Ok(n)
    }

    pub fn state_snapshot(&self) -> Vec<(String, String)> {
        self.state
            .lock()
            .map(|s| s.iter().map(|(k, v)| (k.clone(), v.clone())).collect())
            .unwrap_or_default()
    }

    /// Open the pairing window and return the 6-digit code.
    pub fn open_pairing(&self, now_ms: u64) -> String {
        self.pairing.lock().expect("pairing mutex").open(now_ms)
    }

    pub fn current_pairing_code(&self, now_ms: u64) -> Option<String> {
        self.pairing.lock().ok()?.current(now_ms).map(str::to_owned)
    }

    /// Signed `ui` / `ui_clear` messages for the rules triggered by a state
    /// change (`mute` only; TODO(#35) for further triggers). Active rules set
    /// the display, inactive ones clear it.
    pub fn rule_messages(&self, key: &str, value: &str, token: &[u8], now_ms: u64) -> Vec<String> {
        use ldp_protocol::ui::{parse_color, UiClearEvent};
        let rules: Vec<_> = self
            .config
            .read()
            .map(|c| {
                c.rules
                    .iter()
                    .filter(|r| r.trigger == key)
                    .cloned()
                    .collect()
            })
            .unwrap_or_default();
        let mut out = Vec::new();
        for r in rules {
            if r.value != value {
                let c = UiClearEvent::new(r.target, now_ms, token);
                out.push(serde_json::to_string(&c).expect("serializable"));
                continue;
            }
            let png = match r
                .image
                .as_deref()
                .map(crate::ui_cli::read_png_file)
                .transpose()
            {
                Ok(p) => p,
                Err(e) => {
                    tracing::warn!("rule image: {e}");
                    continue;
                }
            };
            let seq = self.next_ui_seq();
            let args = crate::ui_cli::SetArgs {
                target: r.target,
                label: r.label.as_deref(),
                fg: r.fg.as_deref().and_then(|c| parse_color(c).ok()),
                bg: r.bg.as_deref().and_then(|c| parse_color(c).ok()),
                image_png: png.as_deref(),
            };
            match crate::ui_cli::build_set(&args, seq, now_ms, token) {
                Ok(m) => out.extend(m),
                Err(e) => tracing::warn!("rule ui: {e}"),
            }
        }
        out
    }

    pub fn is_lan_allowed(&self, ip: std::net::IpAddr) -> bool {
        crate::lan::is_lan(ip) || self.config.read().map(|c| c.allow_non_lan).unwrap_or(false)
    }

    /// Remove a paired device and its token.
    pub fn unpair(&self, dev: &str) -> bool {
        let removed = {
            let mut c = self.config.write().expect("config lock");
            let r = c.remove_device(dev);
            if r {
                self.persist(&c);
            }
            r
        };
        self.tokens.delete(dev);
        removed
    }

    fn persist(&self, c: &Config) {
        if let Some(p) = &self.config_path {
            if let Err(e) = c.save(p) {
                tracing::error!("cannot save config: {e}");
            }
        }
    }

    pub fn handle(&self, s: &mut Session, text: &str, now_ms: u64) -> Outcome {
        let id = best_effort_id(text);
        if !s.limiter.allow(now_ms) {
            return fail(&id, ErrorCode::RateLimited, false);
        }
        let env = match Envelope::parse(text) {
            Ok(e) => e,
            Err(code) => return fail(&id, code, false),
        };
        if env.cmd == "pair" {
            return self.handle_pair(&env, now_ms);
        }
        // --- authenticated path ---
        let Some(token) = self.token_for(&env.dev) else {
            return self.auth_failed(s, &env.id);
        };
        if env.verify(&token).is_err() {
            return self.auth_failed(s, &env.id);
        }
        if let Err(code) = check_timestamp(env.ts, now_ms) {
            return fail(&env.id, code, false);
        }
        let nonce = match env.nonce_bytes() {
            Ok(n) => n,
            Err(code) => return fail(&env.id, code, false),
        };
        if let Err(code) = self
            .replay
            .lock()
            .expect("replay mutex")
            .check_and_insert(&env.dev, nonce, now_ms)
        {
            return fail(&env.id, code, false);
        }
        s.dev = Some(env.dev.clone());
        let cmd = match Command::parse(&env.cmd, &env.args) {
            Ok(c) => c,
            Err(code) => return fail(&env.id, code, false),
        };
        let cfg = self.config.read().expect("config lock").clone();
        match self.exec.execute(&cmd, &cfg) {
            Ok(()) => {
                let resp = if cmd == Command::Ping {
                    Response::ok_data(
                        &env.id,
                        json!({"name": cfg.display_name(), "id": cfg.id, "ver": ldp_protocol::PROTOCOL_VERSION}),
                    )
                } else {
                    Response::ok(&env.id)
                };
                Outcome {
                    response: resp,
                    close: false,
                }
            }
            Err(code) => fail(&env.id, code, false),
        }
    }

    fn auth_failed(&self, s: &mut Session, id: &str) -> Outcome {
        s.auth_failures += 1;
        fail(
            id,
            ErrorCode::Unauthenticated,
            s.auth_failures >= MAX_AUTH_FAILURES,
        )
    }

    fn handle_pair(&self, env: &Envelope, now_ms: u64) -> Outcome {
        let (code, name) = match Command::parse(&env.cmd, &env.args) {
            Ok(Command::Pair { code, name }) => (code, name),
            Ok(_) => return fail(&env.id, ErrorCode::Internal, false),
            Err(c) => return fail(&env.id, c, false),
        };
        let res = self
            .pairing
            .lock()
            .expect("pairing mutex")
            .try_code(&code, now_ms);
        if let Err(c) = res {
            // wrong code: drop the connection to slow down guessing
            return fail(&env.id, c, true);
        }
        let token = crate::random_bytes::<TOKEN_BYTES>();
        if let Err(e) = self.tokens.set(&env.dev, &token) {
            tracing::error!("cannot store token: {e}");
            return fail(&env.id, ErrorCode::Internal, true);
        }
        let (agent_id, agent_name) = {
            let mut c = self.config.write().expect("config lock");
            c.upsert_device(Device {
                id: env.dev.clone(),
                name,
                paired_at: now_ms,
            });
            self.persist(&c);
            (c.id.clone(), c.display_name())
        };
        tracing::info!("paired device {}", env.dev);
        Outcome {
            response: Response::ok_data(
                &env.id,
                json!({"token": b64_encode(&token), "agent_id": agent_id, "name": agent_name}),
            ),
            close: false,
        }
    }
}

fn fail(id: &str, code: ErrorCode, close: bool) -> Outcome {
    Outcome {
        response: Response::err(id, code),
        close,
    }
}

fn best_effort_id(text: &str) -> String {
    if text.len() > ldp_protocol::MAX_MESSAGE_BYTES * 4 {
        return String::new();
    }
    serde_json::from_str::<serde_json::Value>(text)
        .ok()
        .and_then(|v| v.get("id").and_then(|i| i.as_str()).map(str::to_owned))
        .filter(|i| i.len() <= 64)
        .unwrap_or_default()
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::actions::testutil::Recorder;
    use crate::config::RunCommand;
    use crate::tokens::MemoryStore;
    use ldp_protocol::mac;
    use serde_json::{Map, Value};

    pub const NOW: u64 = 1_800_000_000_000;

    pub fn core() -> (Core, Recorder) {
        let r = Recorder::default();
        let mut cfg = Config {
            id: "agent1".into(),
            ..Config::default()
        };
        cfg.launch_allowlist.push("firefox".into());
        cfg.run.insert(
            "lock".into(),
            RunCommand {
                program: "lockit".into(),
                args: vec![],
            },
        );
        let exec = Executor::new(Box::new(r.clone()), Box::new(r.clone()));
        (
            Core::new(cfg, None, Arc::new(MemoryStore::default()), exec),
            r,
        )
    }

    pub fn pair_msg(id: &str, dev: &str, code: &str) -> String {
        json!({"v":1,"id":id,"dev":dev,"ts":NOW,"nonce":b64_encode(&[1;16]),"cmd":"pair",
               "args":{"code":code,"name":"Loupedeck"}})
        .to_string()
    }

    pub fn signed(
        token: &[u8],
        id: &str,
        dev: &str,
        ts: u64,
        nonce: u8,
        cmd: &str,
        args: Value,
    ) -> String {
        let mut e = Envelope {
            v: 1,
            dev: dev.into(),
            id: id.into(),
            ts,
            nonce: b64_encode(&[nonce; 16]),
            cmd: cmd.into(),
            args: args.as_object().cloned().unwrap_or_else(Map::new),
            mac: None,
        };
        e.sign(token).unwrap();
        serde_json::to_string(&e).unwrap()
    }

    /// Pair `dev` and return its token.
    pub fn do_pair(c: &Core, s: &mut Session, dev: &str) -> Vec<u8> {
        let code = c.open_pairing(NOW);
        let o = c.handle(s, &pair_msg("p1", dev, &code), NOW);
        assert!(o.response.ok, "{:?}", o.response);
        let t = o.response.data.unwrap()["token"]
            .as_str()
            .unwrap()
            .to_owned();
        let tok = mac::b64_decode(&t).unwrap();
        assert_eq!(tok.len(), 32);
        tok
    }

    #[test]
    fn pairing_then_commands() {
        let (c, rec) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        assert!(c.config.read().unwrap().is_paired("dev-1"));
        let m = signed(
            &tok,
            "a",
            "dev-1",
            NOW,
            1,
            "hotkey",
            json!({"keys":["ctrl","shift","m"]}),
        );
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        let m = signed(&tok, "b", "dev-1", NOW, 2, "text", json!({"s":"hello"}));
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        let m = signed(
            &tok,
            "c",
            "dev-1",
            NOW,
            3,
            "media",
            json!({"action":"play_pause"}),
        );
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        let m = signed(&tok, "d", "dev-1", NOW, 4, "run", json!({"id":"lock"}));
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        let m = signed(&tok, "e", "dev-1", NOW, 5, "ping", json!({}));
        assert!(c.handle(&mut s, &m, NOW).response.data.is_some());
        assert_eq!(rec.log().len(), 4);
        assert_eq!(s.device(), Some("dev-1"));
    }

    #[test]
    fn unpaired_and_forged_are_rejected() {
        let (c, rec) = core();
        let mut s = Session::new(NOW);
        let tok = [5u8; 32];
        // unknown device
        let m = signed(&tok, "a", "ghost", NOW, 1, "text", json!({"s":"x"}));
        let o = c.handle(&mut s, &m, NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        // unsigned message from a paired device
        let real = do_pair(&c, &mut Session::new(NOW), "dev-1");
        let mut e: Envelope = serde_json::from_str(&signed(
            &real,
            "b",
            "dev-1",
            NOW,
            2,
            "text",
            json!({"s":"x"}),
        ))
        .unwrap();
        e.mac = None;
        let o = c.handle(&mut s, &serde_json::to_string(&e).unwrap(), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        // wrong token
        let m = signed(&tok, "c", "dev-1", NOW, 3, "text", json!({"s":"x"}));
        let o = c.handle(&mut s, &m, NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        assert!(o.close, "closes after repeated failures");
        assert!(rec.log().is_empty());
    }

    #[test]
    fn replay_and_stale_are_rejected() {
        let (c, rec) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        let m = signed(&tok, "a", "dev-1", NOW, 9, "text", json!({"s":"x"}));
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        assert_eq!(
            c.handle(&mut s, &m, NOW + 1000).response.err,
            Some(ErrorCode::Replay)
        );
        let old = signed(
            &tok,
            "b",
            "dev-1",
            NOW - 30_001,
            10,
            "text",
            json!({"s":"x"}),
        );
        assert_eq!(
            c.handle(&mut s, &old, NOW).response.err,
            Some(ErrorCode::StaleTimestamp)
        );
        let future = signed(
            &tok,
            "c",
            "dev-1",
            NOW + 30_001,
            11,
            "text",
            json!({"s":"x"}),
        );
        assert_eq!(
            c.handle(&mut s, &future, NOW).response.err,
            Some(ErrorCode::StaleTimestamp)
        );
        let edge = signed(
            &tok,
            "d",
            "dev-1",
            NOW - 30_000,
            12,
            "text",
            json!({"s":"x"}),
        );
        assert!(c.handle(&mut s, &edge, NOW).response.ok);
        // nonce becomes reusable after the 60 s window
        let again = signed(
            &tok,
            "e",
            "dev-1",
            NOW + 61_000,
            9,
            "text",
            json!({"s":"x"}),
        );
        assert!(c.handle(&mut s, &again, NOW + 61_000).response.ok);
        assert_eq!(rec.log().len(), 3);
    }

    #[test]
    fn tampered_args_fail_mac() {
        let (c, rec) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        let m = signed(&tok, "a", "dev-1", NOW, 1, "text", json!({"s":"safe"}));
        let m = m.replace("safe", "evil");
        assert_eq!(
            c.handle(&mut s, &m, NOW).response.err,
            Some(ErrorCode::Unauthenticated)
        );
        assert!(rec.log().is_empty());
    }

    #[test]
    fn pairing_codes() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        // closed window
        let o = c.handle(&mut s, &pair_msg("p", "d", "123456"), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::PairRejected));
        assert!(o.close);
        // wrong then right
        let code = c.open_pairing(NOW);
        let wrong = if code == "000000" { "000001" } else { "000000" };
        let o = c.handle(&mut s, &pair_msg("p", "d", wrong), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::PairRejected));
        assert!(
            c.handle(&mut s, &pair_msg("p", "d", &code), NOW)
                .response
                .ok
        );
        // code is single use
        assert!(
            !c.handle(&mut s, &pair_msg("p", "d2", &code), NOW)
                .response
                .ok
        );
        // lockout
        let code = c.open_pairing(NOW);
        let wrong = if code == "000000" { "000001" } else { "000000" };
        let mut last = None;
        for _ in 0..crate::pairing::MAX_FAILURES {
            last = c
                .handle(&mut s, &pair_msg("p", "d", wrong), NOW)
                .response
                .err;
        }
        assert_eq!(last, Some(ErrorCode::PairLocked));
        assert_eq!(
            c.handle(&mut s, &pair_msg("p", "d", &code), NOW)
                .response
                .err,
            Some(ErrorCode::PairLocked)
        );
    }

    #[test]
    fn malformed_oversized_and_rate_limited() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        assert_eq!(
            c.handle(&mut s, "not json", NOW).response.err,
            Some(ErrorCode::BadRequest)
        );
        let big = format!("{{\"id\":\"x\",\"pad\":\"{}\"}}", "a".repeat(5000));
        let o = c.handle(&mut s, &big, NOW);
        assert_eq!(o.response.err, Some(ErrorCode::MsgTooLarge));
        assert_eq!(o.response.id, "x");
        let bad_v =
            json!({"v":2,"id":"i","dev":"d","ts":1,"nonce":b64_encode(&[0;16]),"cmd":"ping"})
                .to_string();
        assert_eq!(
            c.handle(&mut s, &bad_v, NOW).response.err,
            Some(ErrorCode::UnsupportedVersion)
        );
        let mut s = Session::new(NOW);
        let mut limited = false;
        for _ in 0..(RATE_BURST + 5) {
            if c.handle(&mut s, "x", NOW).response.err == Some(ErrorCode::RateLimited) {
                limited = true;
            }
        }
        assert!(limited);
    }

    #[test]
    fn command_errors_map_to_codes() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        let go = |s: &mut Session, n: u8, cmd: &str, a: Value| {
            c.handle(s, &signed(&tok, "i", "dev-1", NOW, n, cmd, a), NOW)
                .response
                .err
        };
        assert_eq!(
            go(&mut s, 1, "nope", json!({})),
            Some(ErrorCode::UnknownCmd)
        );
        assert_eq!(
            go(&mut s, 2, "launch", json!({"target":"/bin/sh"})),
            Some(ErrorCode::Forbidden)
        );
        assert_eq!(
            go(&mut s, 3, "run", json!({"id":"rm-rf"})),
            Some(ErrorCode::NotFound)
        );
        assert_eq!(
            go(&mut s, 4, "hotkey", json!({"keys":["zzz"]})),
            Some(ErrorCode::BadRequest)
        );
        assert_eq!(
            go(&mut s, 5, "media", json!({"action":"explode"})),
            Some(ErrorCode::BadRequest)
        );
        assert_eq!(
            go(&mut s, 6, "launch", json!({"target":"https://example.com"})),
            None
        );
    }

    #[test]
    fn unpair_revokes() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        assert!(c.unpair("dev-1") && !c.unpair("dev-1"));
        let m = signed(&tok, "a", "dev-1", NOW, 1, "ping", json!({}));
        assert_eq!(
            c.handle(&mut s, &m, NOW).response.err,
            Some(ErrorCode::Unauthenticated)
        );
    }

    #[test]
    fn mute_rule_sets_and_clears() {
        use crate::config::Rule;
        use ldp_protocol::ui::{Target, TargetKind};
        let (c, _) = core();
        c.config.write().unwrap().rules.push(Rule {
            trigger: "mute".into(),
            value: "1".into(),
            target: Target {
                kind: TargetKind::Key,
                id: 3,
            },
            label: Some("MUTED".into()),
            fg: Some("#ffffff".into()),
            bg: Some("#cc0000".into()),
            image: None,
        });
        let tok = [4u8; 32];
        let on = c.rule_messages("mute", "1", &tok, NOW);
        assert_eq!(on.len(), 1);
        let e: ldp_protocol::ui::UiEvent = serde_json::from_str(&on[0]).unwrap();
        assert!(e.verify(&tok));
        assert_eq!(e.label.as_deref(), Some("MUTED"));
        let off = c.rule_messages("mute", "0", &tok, NOW);
        let e: ldp_protocol::ui::UiClearEvent = serde_json::from_str(&off[0]).unwrap();
        assert!(e.verify(&tok) && e.target.id == 3);
        assert!(c.rule_messages("other", "1", &tok, NOW).is_empty());
    }

    #[test]
    fn lan_policy() {
        let (c, _) = core();
        assert!(c.is_lan_allowed("192.168.1.2".parse().unwrap()));
        assert!(!c.is_lan_allowed("8.8.8.8".parse().unwrap()));
        c.config.write().unwrap().allow_non_lan = true;
        assert!(c.is_lan_allowed("8.8.8.8".parse().unwrap()));
    }
}
