//! Transport independent request handling.
//!
//! Order of checks for every text message:
//!
//! 1. per-connection rate limit (before any parsing)
//! 2. size / JSON / version / field validation ([`Envelope::parse`])
//! 3. `pair` is the only command accepted without a MAC; `pair_confirm`
//!    is verified with the pending (not yet stored) token
//! 4. device must be paired and have a stored token
//! 5. HMAC-SHA256 verification (constant time)
//! 6. the first authenticated message must be `hello` (it fixes the
//!    connection's `cnonce`); later messages must come from the same device
//! 7. timestamp window (|ts - now| <= 30 s)
//! 8. nonce replay cache (only after the MAC is known to be valid)
//! 9. command validation and execution

use crate::actions::Executor;
use crate::config::{Config, Device};
use crate::pairing::{Pairing, PairingStatus};
use crate::ratelimit::RateLimiter;
use crate::tokens::TokenStore;
use ldp_protocol::mac::b64_encode;
use ldp_protocol::pair::{self, Derived};
use ldp_protocol::replay::{check_timestamp, ReplayCache};
use ldp_protocol::ui::UiClearEvent;
use ldp_protocol::{AgentLink, Command, Envelope, ErrorCode, Response, TOKEN_BYTES};
use serde_json::json;
use std::collections::{BTreeMap, HashMap};
use std::net::{IpAddr, Ipv4Addr};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, RwLock};
use tokio::sync::broadcast;

/// Messages per connection: burst, then refill per second.
pub const RATE_BURST: u32 = 20;
pub const RATE_PER_SEC: u32 = 10;
/// A connection is closed after this many failures in a row: authentication
/// failures at any time, and (before the connection is authenticated) any
/// other error response too.
pub const MAX_FAILURES: u32 = 3;
/// Nonce cache capacity: all devices together, and per device.
pub const NONCE_CACHE_TOTAL: usize = 4096;
pub const NONCE_CACHE_PER_DEVICE: usize = 1024;
/// Authenticated connections per device.
pub const MAX_CONNECTIONS_PER_DEVICE: usize = 2;
/// How long the agent waits for `pair_confirm` after a successful `pair`.
pub const PAIR_CONFIRM_TTL_MS: u64 = 30_000;
const MAX_PENDING_PAIRS: usize = 8;

/// A display update requested through the local IPC (`ldp-agent ui set`);
/// every matching connected device gets it signed with its own token.
/// The image is already converted (once) to RGB565 for the target size.
#[derive(Debug, Clone)]
pub struct UiRequest {
    /// `None` = all connected devices.
    pub device: Option<String>,
    pub target: ldp_protocol::ui::Target,
    pub label: Option<String>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image: Option<Arc<[u8]>>,
}

/// Input of [`Core::push_ui`]: like [`UiRequest`] but with the raw PNG.
#[derive(Debug, Clone)]
pub struct PushRequest {
    pub device: Option<String>,
    pub target: ldp_protocol::ui::Target,
    pub label: Option<String>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image_png: Option<Vec<u8>>,
}

/// A successful `pair` waiting for the device's `pair_confirm`.
struct PendingPair {
    derived: Derived,
    name: String,
    expires_ms: u64,
}

/// Cached RGB565 rule image; the key includes the file's identity so an
/// edited file is picked up.
type RuleImageKey = (
    PathBuf,
    &'static str,
    u32,
    [u8; 3],
    Option<std::time::SystemTime>,
    u64,
);

pub struct Core {
    pub config: RwLock<Config>,
    config_path: Option<PathBuf>,
    tokens: Arc<dyn TokenStore>,
    replay: Mutex<ReplayCache>,
    pub pairing: Mutex<Pairing>,
    pending_pairs: Mutex<HashMap<String, PendingPair>>,
    exec: Executor,
    state: Mutex<BTreeMap<String, String>>,
    events: broadcast::Sender<(String, String)>,
    ui_seq: std::sync::atomic::AtomicU32,
    ui_bus: broadcast::Sender<Arc<UiRequest>>,
    online: Mutex<BTreeMap<String, usize>>,
    rule_images: Mutex<HashMap<RuleImageKey, Arc<[u8]>>>,
}

/// Per-connection state.
pub struct Session {
    limiter: RateLimiter,
    failures: u32,
    peer: IpAddr,
    dev: Option<String>,
    /// Counter and `cnonce` of the agent-to-device direction; set when the
    /// connection is authenticated.
    link: Option<AgentLink>,
    registered: bool,
}

impl Session {
    pub fn new(now_ms: u64) -> Self {
        Self::with_peer(now_ms, IpAddr::V4(Ipv4Addr::LOCALHOST))
    }

    pub fn with_peer(now_ms: u64, peer: IpAddr) -> Self {
        Self {
            limiter: RateLimiter::new(RATE_BURST, RATE_PER_SEC, now_ms),
            failures: 0,
            peer,
            dev: None,
            link: None,
            registered: false,
        }
    }

    /// Device id once the connection has been authenticated (`hello` /
    /// `pair_confirm`).
    pub fn device(&self) -> Option<&str> {
        self.dev.as_deref()
    }

    pub fn is_established(&self) -> bool {
        self.dev.is_some()
    }

    /// Counter state for agent-to-device messages (only when authenticated).
    pub fn link_mut(&mut self) -> Option<&mut AgentLink> {
        self.link.as_mut()
    }
}

pub struct Outcome {
    pub response: Response,
    /// Close the connection after sending the response.
    pub close: bool,
    /// `pair` succeeded: the device must now send `pair_confirm` (the
    /// transport extends the authentication deadline once).
    pub awaiting_confirm: bool,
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
            replay: Mutex::new(ReplayCache::new(NONCE_CACHE_TOTAL, NONCE_CACHE_PER_DEVICE)),
            pairing: Mutex::new(Pairing::default()),
            pending_pairs: Mutex::new(HashMap::new()),
            exec,
            state: Mutex::new(BTreeMap::new()),
            events,
            ui_seq: std::sync::atomic::AtomicU32::new(1),
            ui_bus,
            online: Mutex::new(BTreeMap::new()),
            rule_images: Mutex::new(HashMap::new()),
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

    /// A connection authenticated as `dev` (unconditional; see
    /// [`Core::try_mark_online`] for the per-device limit).
    pub fn mark_online(&self, dev: &str) {
        if let Ok(mut m) = self.online.lock() {
            *m.entry(dev.to_owned()).or_insert(0) += 1;
        }
    }

    /// Like [`Core::mark_online`], but refuses when `dev` already has
    /// [`MAX_CONNECTIONS_PER_DEVICE`] authenticated connections.
    pub fn try_mark_online(&self, dev: &str) -> bool {
        let Ok(mut m) = self.online.lock() else {
            return false;
        };
        let n = m.entry(dev.to_owned()).or_insert(0);
        if *n >= MAX_CONNECTIONS_PER_DEVICE {
            return false;
        }
        *n += 1;
        true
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

    /// Release the connection slot taken when the session was authenticated.
    /// Call exactly once when the connection ends.
    pub fn end_session(&self, s: &mut Session) {
        if s.registered {
            s.registered = false;
            if let Some(d) = &s.dev {
                self.mark_offline(d);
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

    /// Validate `req` and hand it to the connected device(s). The PNG is
    /// decoded and converted to RGB565 exactly once, here; the connections
    /// only sign and chunk the result. Returns the number of devices it was
    /// dispatched to. Errors reach the caller instead of being logged per
    /// connection.
    pub fn push_ui(&self, req: PushRequest) -> Result<usize, String> {
        let image: Option<Arc<[u8]>> = match req.image_png.as_deref() {
            Some(png) => Some(
                crate::ui_cli::png_to_rgb565(png, req.target, req.bg.unwrap_or([0, 0, 0]))
                    .map_err(|e| e.to_string())?
                    .into(),
            ),
            None => None,
        };
        let ui = UiRequest {
            device: req.device,
            target: req.target,
            label: req.label,
            fg: req.fg,
            bg: req.bg,
            image,
        };
        // dry run with a throw-away token: surfaces every validation error
        crate::ui_cli::build_set(
            &ui.set_args(),
            0,
            crate::now_ms(),
            &[0u8; TOKEN_BYTES],
            &mut AgentLink::new([0; 16]),
        )
        .map_err(|e| e.to_string())?;
        let online = self.online_devices();
        let n = match &ui.device {
            Some(d) => usize::from(online.iter().any(|o| o == d)),
            None => online.len(),
        };
        if n == 0 {
            return Err(match &ui.device {
                Some(d) => format!("device {d} is not connected"),
                None => "no device is connected".into(),
            });
        }
        let _ = self.ui_bus.send(Arc::new(ui));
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

    /// For the tray: window state including lock / blocked sources.
    pub fn pairing_status(&self, now_ms: u64) -> PairingStatus {
        self.pairing
            .lock()
            .map(|p| p.status(now_ms))
            .unwrap_or(PairingStatus::Closed)
    }

    /// RGB565 for a rule's image, converted once and cached (the cache key
    /// contains the file's modification time and size).
    fn rule_image(&self, r: &crate::config::Rule) -> Option<Arc<[u8]>> {
        let path = r.image.as_deref()?;
        let bg =
            r.bg.as_deref()
                .and_then(|c| ldp_protocol::ui::parse_color(c).ok())
                .unwrap_or([0, 0, 0]);
        let meta = std::fs::metadata(path).ok();
        let key: RuleImageKey = (
            path.to_path_buf(),
            r.target.kind.as_str(),
            r.target.id,
            bg,
            meta.as_ref().and_then(|m| m.modified().ok()),
            meta.as_ref().map_or(0, |m| m.len()),
        );
        if let Some(hit) = self.rule_images.lock().ok()?.get(&key) {
            return Some(hit.clone());
        }
        let converted = crate::ui_cli::read_png_file(path)
            .and_then(|png| crate::ui_cli::png_to_rgb565(&png, r.target, bg));
        match converted {
            Ok(rgb) => {
                let rgb: Arc<[u8]> = rgb.into();
                let mut cache = self.rule_images.lock().ok()?;
                // drop entries of the same file with an older identity
                cache.retain(|k, _| (&k.0, k.1, k.2) != (&key.0, key.1, key.2));
                cache.insert(key, rgb.clone());
                Some(rgb)
            }
            Err(e) => {
                tracing::warn!("rule image {}: {e}", path.display());
                None
            }
        }
    }

    /// Convert all rule images now (startup), so the first state change does
    /// not pay for the decoding.
    pub fn warm_rule_images(&self) {
        let rules: Vec<_> = self
            .config
            .read()
            .map(|c| c.rules.clone())
            .unwrap_or_default();
        for r in &rules {
            let _ = self.rule_image(r);
        }
    }

    /// Signed `ui` / `ui_clear` messages for the rules triggered by a state
    /// change (`mute` only; TODO(#35) for further triggers). Active rules set
    /// the display, inactive ones clear it. Counter values come from `link`,
    /// in the order of the returned messages (send them in that order).
    pub fn rule_messages(
        &self,
        key: &str,
        value: &str,
        token: &[u8],
        now_ms: u64,
        link: &mut AgentLink,
    ) -> Vec<String> {
        use ldp_protocol::ui::parse_color;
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
                let c = UiClearEvent::new(r.target, now_ms, token, link);
                out.push(serde_json::to_string(&c).expect("serializable"));
                continue;
            }
            let image = if r.image.is_some() {
                match self.rule_image(&r) {
                    Some(i) => Some(i),
                    None => continue,
                }
            } else {
                None
            };
            let seq = self.next_ui_seq();
            let args = crate::ui_cli::SetArgs {
                target: r.target,
                label: r.label.as_deref(),
                fg: r.fg.as_deref().and_then(|c| parse_color(c).ok()),
                bg: r.bg.as_deref().and_then(|c| parse_color(c).ok()),
                image: image.as_deref(),
            };
            match crate::ui_cli::build_set(&args, seq, now_ms, token, link) {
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

    pub fn config_path(&self) -> Option<&Path> {
        self.config_path.as_deref()
    }

    pub fn handle(&self, s: &mut Session, text: &str, now_ms: u64) -> Outcome {
        let mut o = self.handle_inner(s, text, now_ms);
        // Before authentication every error counts; an unauthenticated peer
        // that keeps sending garbage is disconnected (authentication
        // failures were already counted by `auth_failed`).
        if !o.response.ok
            && !s.is_established()
            && o.response.err != Some(ErrorCode::Unauthenticated)
        {
            s.failures += 1;
        }
        if s.failures >= MAX_FAILURES {
            o.close = true;
        }
        o
    }

    fn handle_inner(&self, s: &mut Session, text: &str, now_ms: u64) -> Outcome {
        // Rate limit first: no JSON parsing for messages over the limit.
        if !s.limiter.allow(now_ms) {
            return fail("", ErrorCode::RateLimited, false);
        }
        let env = match Envelope::parse(text) {
            Ok(e) => e,
            Err(code) => return fail(&best_effort_id(text), code, false),
        };
        match env.cmd.as_str() {
            "pair" => return self.handle_pair(s, &env, now_ms),
            "pair_confirm" => return self.handle_pair_confirm(s, &env, now_ms),
            _ => {}
        }
        // --- authenticated path ---
        let Some(token) = self.token_for(&env.dev) else {
            return self.auth_failed(s, &env.id);
        };
        if env.verify(&token).is_err() {
            return self.auth_failed(s, &env.id);
        }
        // a valid MAC: from here on the sender is known to hold the token
        match &s.dev {
            Some(d) if *d != env.dev => return self.auth_failed(s, &env.id),
            None if env.cmd != "hello" => return self.auth_failed(s, &env.id),
            _ => {}
        }
        s.failures = 0;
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
        if !s.is_established() {
            if let Err(o) = self.establish(s, &env, nonce) {
                return o;
            }
        }
        let cmd = match Command::parse(&env.cmd, &env.args) {
            Ok(c) => c,
            Err(code) => return fail(&env.id, code, false),
        };
        let cfg = self.config.read().expect("config lock").clone();
        match self.exec.execute(&cmd, &cfg) {
            Ok(()) => {
                let resp = if matches!(cmd, Command::Ping | Command::Hello) {
                    self.ping_response(&env.id, &cfg)
                } else {
                    Response::ok(&env.id)
                };
                ok(resp)
            }
            Err(code) => fail(&env.id, code, false),
        }
    }

    fn ping_response(&self, id: &str, cfg: &Config) -> Response {
        Response::ok_data(
            id,
            json!({"name": cfg.display_name(), "id": cfg.id, "ver": ldp_protocol::PROTOCOL_VERSION}),
        )
    }

    /// The connection is now authenticated as `env.dev`; `nonce` becomes its
    /// `cnonce`. Fails when the device already has too many connections.
    fn establish(&self, s: &mut Session, env: &Envelope, nonce: [u8; 16]) -> Result<(), Outcome> {
        if !self.try_mark_online(&env.dev) {
            tracing::warn!(
                "too many connections for device {} (from {})",
                env.dev,
                s.peer
            );
            return Err(fail(&env.id, ErrorCode::RateLimited, true));
        }
        s.registered = true;
        s.dev = Some(env.dev.clone());
        s.link = Some(AgentLink::new(nonce));
        Ok(())
    }

    fn auth_failed(&self, s: &mut Session, id: &str) -> Outcome {
        s.failures += 1;
        fail(id, ErrorCode::Unauthenticated, s.failures >= MAX_FAILURES)
    }

    fn handle_pair(&self, s: &mut Session, env: &Envelope, now_ms: u64) -> Outcome {
        if s.is_established() {
            return fail(&env.id, ErrorCode::BadRequest, false);
        }
        let (code, name, pk_d) = match Command::parse(&env.cmd, &env.args) {
            Ok(Command::Pair { code, name, pk }) => (code, name, pk),
            Ok(_) => return fail(&env.id, ErrorCode::Internal, false),
            Err(c) => return fail(&env.id, c, false),
        };
        // Reject unusable public keys before the code is spent or counted.
        let sk_a = crate::random_bytes::<32>();
        let (pk_a, derived) = match pair::agent_derive(&sk_a, &pk_d, &code, &env.dev) {
            Ok(r) => r,
            Err(c) => return fail(&env.id, c, true),
        };
        let res = self
            .pairing
            .lock()
            .expect("pairing mutex")
            .try_code(&code, s.peer, now_ms);
        if let Err(c) = res {
            // wrong code: drop the connection to slow down guessing
            return fail(&env.id, c, true);
        }
        let confirm = b64_encode(&pair::confirm_agent(&derived));
        {
            let mut p = self.pending_pairs.lock().expect("pending mutex");
            p.retain(|_, v| v.expires_ms >= now_ms);
            if p.len() >= MAX_PENDING_PAIRS && !p.contains_key(&env.dev) {
                return fail(&env.id, ErrorCode::RateLimited, true);
            }
            p.insert(
                env.dev.clone(),
                PendingPair {
                    derived,
                    name,
                    expires_ms: now_ms + PAIR_CONFIRM_TTL_MS,
                },
            );
        }
        let (agent_id, agent_name) = {
            let c = self.config.read().expect("config lock");
            (c.id.clone(), c.display_name())
        };
        // The token is derived on both sides and never sent.
        Outcome {
            response: Response::ok_data(
                &env.id,
                json!({"pk": b64_encode(&pk_a), "confirm": confirm,
                       "agent_id": agent_id, "name": agent_name}),
            ),
            close: false,
            awaiting_confirm: true,
        }
    }

    fn handle_pair_confirm(&self, s: &mut Session, env: &Envelope, now_ms: u64) -> Outcome {
        if s.is_established() {
            return fail(&env.id, ErrorCode::BadRequest, false);
        }
        let confirm = match Command::parse(&env.cmd, &env.args) {
            Ok(Command::PairConfirm { confirm }) => confirm,
            Ok(_) => return fail(&env.id, ErrorCode::Internal, false),
            Err(c) => return fail(&env.id, c, false),
        };
        let pending = {
            let p = self.pending_pairs.lock().expect("pending mutex");
            p.get(&env.dev)
                .filter(|v| v.expires_ms >= now_ms)
                .map(|v| (v.derived.clone(), v.name.clone()))
        };
        let Some((derived, name)) = pending else {
            return self.auth_failed(s, &env.id);
        };
        if env.verify(&derived.token).is_err() {
            // do not discard the pending pairing: anybody can send junk
            return self.auth_failed(s, &env.id);
        }
        // The device proved it derived the same token. From here on the
        // pending entry is used up, whatever happens.
        self.pending_pairs
            .lock()
            .expect("pending mutex")
            .remove(&env.dev);
        let nonce = match env.nonce_bytes() {
            Ok(n) => n,
            Err(code) => return fail(&env.id, code, true),
        };
        if let Err(code) = check_timestamp(env.ts, now_ms) {
            return fail(&env.id, code, true);
        }
        if let Err(code) = self
            .replay
            .lock()
            .expect("replay mutex")
            .check_and_insert(&env.dev, nonce, now_ms)
        {
            return fail(&env.id, code, true);
        }
        if !pair::verify_confirm_device(&derived, &confirm) {
            return fail(&env.id, ErrorCode::Unauthenticated, true);
        }
        if let Err(e) = self.tokens.set(&env.dev, &derived.token) {
            tracing::error!("cannot store token: {e}");
            return fail(&env.id, ErrorCode::Internal, true);
        }
        let cfg = {
            let mut c = self.config.write().expect("config lock");
            c.upsert_device(Device {
                id: env.dev.clone(),
                name,
                paired_at: now_ms,
            });
            self.persist(&c);
            c.clone()
        };
        tracing::info!("paired device {} (from {})", env.dev, s.peer);
        s.failures = 0;
        if let Err(o) = self.establish(s, env, nonce) {
            return o;
        }
        ok(self.ping_response(&env.id, &cfg))
    }
}

fn ok(response: Response) -> Outcome {
    Outcome {
        response,
        close: false,
        awaiting_confirm: false,
    }
}

fn fail(id: &str, code: ErrorCode, close: bool) -> Outcome {
    Outcome {
        response: Response::err(id, code),
        close,
        awaiting_confirm: false,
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
    use ldp_protocol::ui::{UiClearEvent, UiEvent};
    use ldp_protocol::{mac, Event};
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

    /// Device ephemeral secret used by the tests.
    pub const SK_D: [u8; 32] = [0x11; 32];

    pub fn pair_msg(id: &str, dev: &str, code: &str) -> String {
        json!({"v":1,"id":id,"dev":dev,"ts":NOW,"nonce":b64_encode(&[1;16]),"cmd":"pair",
               "args":{"code":code,"name":"Loupedeck","pk":b64_encode(&pair::public_key(&SK_D))}})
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

    /// What the device learned from the `pair` response.
    pub struct DevicePairing {
        pub derived: pair::Derived,
        pub response: Value,
    }

    /// Run `pair` for `dev` and derive the token on the device side. The
    /// token must not be part of the response.
    pub fn pair_step(c: &Core, s: &mut Session, dev: &str, code: &str) -> DevicePairing {
        let o = c.handle(s, &pair_msg("p1", dev, code), NOW);
        assert!(o.response.ok, "{:?}", o.response);
        assert!(o.awaiting_confirm);
        let data = o.response.data.unwrap();
        assert!(
            data.get("token").is_none(),
            "the token never goes on the wire"
        );
        let pk_a = pair::decode_public_key(data["pk"].as_str().unwrap()).unwrap();
        let (_, derived) = pair::device_derive(&SK_D, &pk_a, code, dev).unwrap();
        let conf = mac::b64_decode(data["confirm"].as_str().unwrap()).unwrap();
        assert!(
            pair::verify_confirm_agent(&derived, &conf),
            "agent key confirmation"
        );
        DevicePairing {
            derived,
            response: data,
        }
    }

    pub fn confirm_msg(d: &pair::Derived, dev: &str, ts: u64, nonce: u8) -> String {
        let confirm = b64_encode(&pair::confirm_device(d));
        signed(
            &d.token,
            "p2",
            dev,
            ts,
            nonce,
            "pair_confirm",
            json!({ "confirm": confirm }),
        )
    }

    /// Pair `dev` completely (pair + pair_confirm); the session ends up
    /// authenticated. Returns the token.
    pub fn do_pair(c: &Core, s: &mut Session, dev: &str) -> Vec<u8> {
        let code = c.open_pairing(NOW);
        let p = pair_step(c, s, dev, &code);
        let o = c.handle(s, &confirm_msg(&p.derived, dev, NOW, 0xF0), NOW);
        assert!(o.response.ok, "{:?}", o.response);
        assert_eq!(s.device(), Some(dev));
        p.derived.token.to_vec()
    }

    /// Authenticate a fresh session with `hello` (nonce byte `n`).
    pub fn do_hello(c: &Core, s: &mut Session, tok: &[u8], dev: &str, n: u8) -> Outcome {
        c.handle(s, &signed(tok, "h", dev, NOW, n, "hello", json!({})), NOW)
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
        for _ in 0..crate::pairing::MAX_FAILURES_PER_IP {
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
        let mut link = AgentLink::new([9; 16]);
        let on = c.rule_messages("mute", "1", &tok, NOW, &mut link);
        assert_eq!(on.len(), 1);
        let e: UiEvent = serde_json::from_str(&on[0]).unwrap();
        assert!(e.verify(&tok, &[9; 16]));
        assert_eq!((e.label.as_deref(), e.n), (Some("MUTED"), 1));
        let off = c.rule_messages("mute", "0", &tok, NOW, &mut link);
        let e: UiClearEvent = serde_json::from_str(&off[0]).unwrap();
        assert!(e.verify(&tok, &[9; 16]) && e.target.id == 3 && e.n == 2);
        assert!(c
            .rule_messages("other", "1", &tok, NOW, &mut link)
            .is_empty());
    }

    #[test]
    fn lan_policy() {
        let (c, _) = core();
        assert!(c.is_lan_allowed("192.168.1.2".parse().unwrap()));
        assert!(!c.is_lan_allowed("8.8.8.8".parse().unwrap()));
        c.config.write().unwrap().allow_non_lan = true;
        assert!(c.is_lan_allowed("8.8.8.8".parse().unwrap()));
    }

    #[test]
    fn pairing_needs_confirmation_and_derives_the_same_token() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let code = c.open_pairing(NOW);
        let p = pair_step(&c, &mut s, "dev-1", &code);
        // nothing is stored until the device confirms
        assert!(!c.config.read().unwrap().is_paired("dev-1"));
        assert!(c.token_for("dev-1").is_none());
        assert!(!s.is_established());
        let o = c.handle(&mut s, &confirm_msg(&p.derived, "dev-1", NOW, 7), NOW);
        assert!(o.response.ok && !o.close, "{:?}", o.response);
        assert!(c.config.read().unwrap().is_paired("dev-1"));
        assert_eq!(c.token_for("dev-1").unwrap(), p.derived.token.to_vec());
        assert!(s.is_established());
        // the response data does not contain the token or anything derived from it
        let wire = p.response.to_string();
        assert!(!wire.contains(&b64_encode(&p.derived.token)));
    }

    #[test]
    fn wrong_pair_confirm_is_rejected_and_nothing_is_stored() {
        let (c, _) = core();
        // MAC made with a different token (device derived another key)
        let mut s = Session::new(NOW);
        let code = c.open_pairing(NOW);
        let p = pair_step(&c, &mut s, "dev-1", &code);
        let mut other = p.derived.clone();
        other.token = [0x42; 32];
        let o = c.handle(&mut s, &confirm_msg(&other, "dev-1", NOW, 7), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        assert!(!c.config.read().unwrap().is_paired("dev-1"));
        // junk does not destroy the pending pairing: the genuine confirm still works
        let o = c.handle(&mut s, &confirm_msg(&p.derived, "dev-1", NOW, 8), NOW);
        assert!(o.response.ok, "{:?}", o.response);
        assert!(c.config.read().unwrap().is_paired("dev-1"));

        // correct MAC (token matches) but the key confirmation value is wrong
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let code = c.open_pairing(NOW);
        let p = pair_step(&c, &mut s, "dev-1", &code);
        let bad = signed(
            &p.derived.token,
            "p2",
            "dev-1",
            NOW,
            7,
            "pair_confirm",
            json!({"confirm": b64_encode(&[0u8; 32])}),
        );
        let o = c.handle(&mut s, &bad, NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        assert!(o.close);
        assert!(!c.config.read().unwrap().is_paired("dev-1"));
        assert!(c.token_for("dev-1").is_none());
        // the pending entry is used up
        let o = c.handle(&mut s, &confirm_msg(&p.derived, "dev-1", NOW, 8), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        assert!(!c.config.read().unwrap().is_paired("dev-1"));
    }

    #[test]
    fn pair_confirm_without_pair_or_after_timeout_fails() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let d = pair::Derived {
            token: [3; 32],
            transcript: vec![],
        };
        let o = c.handle(&mut s, &confirm_msg(&d, "dev-1", NOW, 7), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        let code = c.open_pairing(NOW);
        let p = pair_step(&c, &mut s, "dev-1", &code);
        let late = NOW + PAIR_CONFIRM_TTL_MS + 1;
        let o = c.handle(&mut s, &confirm_msg(&p.derived, "dev-1", late, 8), late);
        assert_eq!(o.response.err, Some(ErrorCode::Unauthenticated));
        assert!(!c.config.read().unwrap().is_paired("dev-1"));
    }

    #[test]
    fn pair_rejects_bad_public_keys_without_spending_the_code() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let code = c.open_pairing(NOW);
        let zero =
            json!({"v":1,"id":"p","dev":"d","ts":NOW,"nonce":b64_encode(&[1;16]),"cmd":"pair",
            "args":{"code":code,"name":"x","pk":b64_encode(&[0u8;32])}})
            .to_string();
        let o = c.handle(&mut s, &zero, NOW);
        assert_eq!(o.response.err, Some(ErrorCode::BadRequest));
        // the code is still valid
        assert!(c.current_pairing_code(NOW).is_some());
        pair_step(&c, &mut Session::new(NOW), "d", &code);
    }

    #[test]
    fn hello_is_required_and_fixes_the_cnonce() {
        let (c, rec) = core();
        let tok = do_pair(&c, &mut Session::new(NOW), "dev-1");
        let mut s = Session::new(NOW);
        // an authenticated command before hello is refused and not executed
        let m = signed(&tok, "a", "dev-1", NOW, 1, "text", json!({"s":"x"}));
        assert_eq!(
            c.handle(&mut s, &m, NOW).response.err,
            Some(ErrorCode::Unauthenticated)
        );
        assert!(rec.log().is_empty() && s.link_mut().is_none() && !s.is_established());
        // hello authenticates; its nonce is the cnonce
        let o = do_hello(&c, &mut s, &tok, "dev-1", 0x33);
        assert!(o.response.ok);
        assert_eq!(o.response.data.unwrap()["id"], "agent1");
        assert_eq!(s.device(), Some("dev-1"));
        let link = s.link_mut().unwrap();
        assert_eq!(link.cnonce(), &[0x33; 16]);
        // events signed through the session verify with that cnonce only
        let ev = Event::state("mute", "1", NOW, &tok, link);
        assert!(ev.verify(&tok, &[0x33; 16]) && !ev.verify(&tok, &[0x34; 16]));
        // commands now work
        let m = signed(&tok, "b", "dev-1", NOW, 2, "text", json!({"s":"x"}));
        assert!(c.handle(&mut s, &m, NOW).response.ok);
        assert_eq!(rec.log().len(), 1);
    }

    #[test]
    fn recorded_hello_cannot_open_another_connection() {
        let (c, _) = core();
        let tok = do_pair(&c, &mut Session::new(NOW), "dev-1");
        let hello = signed(&tok, "h", "dev-1", NOW, 5, "hello", json!({}));
        let mut s1 = Session::new(NOW);
        assert!(c.handle(&mut s1, &hello, NOW).response.ok);
        // an eavesdropper replays it on a new connection (and thereby would
        // choose the cnonce): refused by the nonce cache
        let mut s2 = Session::new(NOW);
        assert_eq!(
            c.handle(&mut s2, &hello, NOW + 1).response.err,
            Some(ErrorCode::Replay)
        );
        assert!(!s2.is_established() && s2.link_mut().is_none());
    }

    #[test]
    fn established_session_is_bound_to_its_device() {
        let (c, rec) = core();
        let t1 = do_pair(&c, &mut Session::new(NOW), "dev-1");
        let mut s2 = Session::new(NOW);
        let t2 = do_pair(&c, &mut s2, "dev-2");
        assert_ne!(t1, t2);
        // dev-2's connection sends a message that dev-1 signed correctly
        let m = signed(&t1, "a", "dev-1", NOW, 1, "text", json!({"s":"x"}));
        assert_eq!(
            c.handle(&mut s2, &m, NOW).response.err,
            Some(ErrorCode::Unauthenticated)
        );
        assert!(rec.log().is_empty());
        assert_eq!(s2.device(), Some("dev-2"));
    }

    #[test]
    fn at_most_two_connections_per_device() {
        let (c, _) = core();
        let mut pairing = Session::new(NOW);
        let tok = do_pair(&c, &mut pairing, "dev-1");
        c.end_session(&mut pairing); // the pairing connection is gone
        let mut a = Session::new(NOW);
        let mut b = Session::new(NOW);
        let mut d = Session::new(NOW);
        assert!(do_hello(&c, &mut a, &tok, "dev-1", 1).response.ok);
        assert!(do_hello(&c, &mut b, &tok, "dev-1", 2).response.ok);
        let o = do_hello(&c, &mut d, &tok, "dev-1", 3);
        assert_eq!(o.response.err, Some(ErrorCode::RateLimited));
        assert!(o.close && !d.is_established());
        // other devices are unaffected, and ending a session frees a slot
        let mut p2 = Session::new(NOW);
        let t2 = do_pair(&c, &mut p2, "dev-2");
        c.end_session(&mut p2);
        assert!(
            do_hello(&c, &mut Session::new(NOW), &t2, "dev-2", 4)
                .response
                .ok
        );
        c.end_session(&mut a);
        c.end_session(&mut a); // idempotent
        let mut e = Session::new(NOW);
        assert!(do_hello(&c, &mut e, &tok, "dev-1", 5).response.ok);
    }

    #[test]
    fn unauthenticated_connection_is_cut_after_a_few_bad_messages() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let mut closed_at = None;
        for i in 1..=5 {
            if c.handle(&mut s, "garbage", NOW).close && closed_at.is_none() {
                closed_at = Some(i);
            }
        }
        assert_eq!(closed_at, Some(MAX_FAILURES));
        // mixed errors before authentication count the same way
        let mut s = Session::new(NOW);
        let bad_v =
            json!({"v":2,"id":"i","dev":"d","ts":1,"nonce":b64_encode(&[0;16]),"cmd":"ping"})
                .to_string();
        assert!(!c.handle(&mut s, "x", NOW).close);
        assert!(!c.handle(&mut s, &bad_v, NOW).close);
        assert!(c.handle(&mut s, "x", NOW).close);
    }

    #[test]
    fn authenticated_connection_survives_ordinary_errors_and_failures_reset() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let tok = do_pair(&c, &mut s, "dev-1");
        for _ in 0..3 {
            assert!(!c.handle(&mut s, "garbage", NOW).close);
        }
        let bad = |n: u8| signed(&[9; 32], "i", "dev-1", NOW, n, "ping", json!({}));
        // two failures, a success, two failures: never three in a row
        assert!(!c.handle(&mut s, &bad(1), NOW).close);
        assert!(!c.handle(&mut s, &bad(2), NOW).close);
        let good = signed(&tok, "g", "dev-1", NOW, 3, "ping", json!({}));
        assert!(c.handle(&mut s, &good, NOW).response.ok);
        assert!(!c.handle(&mut s, &bad(4), NOW).close);
        assert!(!c.handle(&mut s, &bad(5), NOW).close);
        // a third in a row closes
        assert!(c.handle(&mut s, &bad(6), NOW).close);
    }

    #[test]
    fn rate_limit_answers_before_parsing() {
        let (c, _) = core();
        let mut s = Session::new(NOW);
        let m = json!({"id":"keep-me"}).to_string();
        let mut last = None;
        for _ in 0..(RATE_BURST + 2) {
            last = Some(c.handle(&mut s, &m, NOW));
        }
        let last = last.unwrap();
        assert_eq!(last.response.err, Some(ErrorCode::RateLimited));
        assert_eq!(last.response.id, "", "no JSON work for limited messages");
    }

    #[test]
    fn pairing_is_blocked_per_source_address_only() {
        let (c, _) = core();
        let code = c.open_pairing(NOW);
        let wrong = if code == "000000" { "000001" } else { "000000" };
        let attacker: IpAddr = "192.168.1.66".parse().unwrap();
        let mut sa = Session::with_peer(NOW, attacker);
        let mut last = None;
        for _ in 0..crate::pairing::MAX_FAILURES_PER_IP {
            last = c
                .handle(&mut sa, &pair_msg("p", "d", wrong), NOW)
                .response
                .err;
        }
        assert_eq!(last, Some(ErrorCode::PairLocked));
        // the attacker is refused even with the right code ...
        let o = c.handle(&mut sa, &pair_msg("p", "d", &code), NOW);
        assert_eq!(o.response.err, Some(ErrorCode::PairLocked));
        // ... the legitimate device on another address still pairs
        let mut sb = Session::with_peer(NOW, "192.168.1.20".parse().unwrap());
        pair_step(&c, &mut sb, "dev-1", &code);
        match c.pairing_status(NOW) {
            PairingStatus::Closed => {}
            other => panic!("code is used up: {other:?}"),
        }
    }

    #[test]
    fn pairing_status_reports_blocked_source() {
        let (c, _) = core();
        let code = c.open_pairing(NOW);
        let wrong = if code == "000000" { "000001" } else { "000000" };
        let ip: IpAddr = "10.1.2.3".parse().unwrap();
        let mut s = Session::with_peer(NOW, ip);
        for _ in 0..crate::pairing::MAX_FAILURES_PER_IP {
            c.handle(&mut s, &pair_msg("p", "d", wrong), NOW);
        }
        assert_eq!(
            c.pairing_status(NOW),
            PairingStatus::Active {
                code,
                blocked: vec![ip]
            }
        );
    }

    #[test]
    fn rule_images_are_converted_once_and_cached() {
        use crate::config::Rule;
        use ldp_protocol::ui::{Target, TargetKind};
        let dir = tempfile::tempdir().unwrap();
        let png = dir.path().join("m.png");
        image::RgbaImage::from_pixel(32, 32, image::Rgba([255, 0, 0, 255]))
            .save(&png)
            .unwrap();
        let (c, _) = core();
        c.config.write().unwrap().rules.push(Rule {
            trigger: "mute".into(),
            value: "1".into(),
            target: Target {
                kind: TargetKind::Key,
                id: 2,
            },
            label: None,
            fg: None,
            bg: Some("#000000".into()),
            image: Some(png.clone()),
        });
        let tok = [4u8; 32];
        let mut link = AgentLink::new([1; 16]);
        let a = c.rule_messages("mute", "1", &tok, NOW, &mut link);
        assert!(a.len() > 1, "ui + chunks");
        assert_eq!(c.rule_images.lock().unwrap().len(), 1);
        // the file is no longer needed: a second round is served from the cache
        let cached = c
            .rule_images
            .lock()
            .unwrap()
            .values()
            .next()
            .unwrap()
            .clone();
        let b = c.rule_messages("mute", "1", &tok, NOW, &mut link);
        assert_eq!(a.len(), b.len());
        assert!(Arc::ptr_eq(
            &cached,
            c.rule_images.lock().unwrap().values().next().unwrap()
        ));
        // counters keep increasing across rounds
        let last_a: u64 = serde_json::from_str::<Value>(a.last().unwrap()).unwrap()["n"]
            .as_u64()
            .unwrap();
        let first_b: u64 = serde_json::from_str::<Value>(&b[0]).unwrap()["n"]
            .as_u64()
            .unwrap();
        assert_eq!(first_b, last_a + 1);
    }
}
