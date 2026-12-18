//! Local-only IPC between `ldp-agent ui set` and the running agent.
//!
//! * The agent listens on `127.0.0.1:<random port>` (never a routable
//!   address) and additionally drops any peer that is not loopback.
//! * A random per-run bearer token is written, together with the port, to
//!   `ipc.json` next to the config file (mode 0600 on Unix; on Windows the
//!   file inherits the per-user ACL of the profile directory).
//! * Requests without the right `Authorization: Bearer` token, or carrying an
//!   `Origin` header (a browser), are refused. The token is compared in
//!   constant time.
//! * The agent signs the resulting `ui` messages with each device's token;
//!   the CLI never sees device tokens in this mode.
//!
//! Wire format: `POST /v1/ui` with a JSON body ([`IpcUiRequest`]); answer
//! `{"ok":true,"delivered":N}` or `{"ok":false,"error":"..."}`.

use crate::handler::{Core, PushRequest};
use anyhow::{bail, Context, Result};
use base64::Engine;
use ldp_protocol::ui::Target;
use serde::{Deserialize, Serialize};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::watch;

/// Largest accepted request body (a PNG of at most 8 MiB, base64 encoded).
pub const MAX_BODY_BYTES: usize = 12 * 1024 * 1024;
const MAX_HEADER_BYTES: usize = 16 * 1024;
const IO_TIMEOUT: Duration = Duration::from_secs(10);
/// Simultaneous IPC connections; further ones are dropped.
pub const MAX_IPC_CONNECTIONS: usize = 4;

/// JSON body of `POST /v1/ui`.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct IpcUiRequest {
    #[serde(default)]
    pub device: Option<String>,
    pub target: Target,
    #[serde(default)]
    pub label: Option<String>,
    /// `#rrggbb` / `#rgb`
    #[serde(default)]
    pub fg: Option<String>,
    #[serde(default)]
    pub bg: Option<String>,
    /// PNG file contents, base64 (standard alphabet).
    #[serde(default)]
    pub image_png_b64: Option<String>,
}

impl IpcUiRequest {
    fn into_request(self) -> Result<PushRequest> {
        let color =
            |c: Option<String>| c.as_deref().map(crate::ui_cli::parse_cli_color).transpose();
        let image_png = self
            .image_png_b64
            .as_deref()
            .map(|b| base64::engine::general_purpose::STANDARD.decode(b))
            .transpose()
            .context("image_png_b64 is not valid base64")?;
        Ok(PushRequest {
            device: self.device,
            target: self.target,
            label: self.label,
            fg: color(self.fg)?,
            bg: color(self.bg)?,
            image_png,
        })
    }
}

/// Contents of `ipc.json`.
#[derive(Debug, Serialize, Deserialize)]
pub struct IpcInfo {
    pub port: u16,
    pub token: String,
}

/// Location of `ipc.json` for a given config path.
pub fn info_path(config_path: &Path) -> PathBuf {
    config_path.with_file_name("ipc.json")
}

/// Write `ipc.json` atomically with owner-only permissions.
pub fn write_info(path: &Path, info: &IpcInfo) -> Result<()> {
    crate::fsutil::write_private(path, serde_json::to_string(info)?.as_bytes())
}

pub fn new_token() -> String {
    base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(crate::random_bytes::<32>())
}

/// Only loopback peers may talk to the IPC port.
pub fn peer_allowed(ip: IpAddr) -> bool {
    ip.is_loopback()
}

fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

/// Does the `Authorization` header value carry exactly `token`?
pub fn authorized(header: Option<&str>, token: &str) -> bool {
    let Some(h) = header else { return false };
    let Some((scheme, rest)) = h.split_once(' ') else {
        return false;
    };
    scheme.eq_ignore_ascii_case("bearer") && ct_eq(rest.trim().as_bytes(), token.as_bytes())
}

/// Result of parsing one HTTP request head.
struct Head {
    method: String,
    path: String,
    auth: Option<String>,
    origin: bool,
    content_length: usize,
}

fn parse_head(text: &str) -> Option<Head> {
    let mut lines = text.split("\r\n");
    let mut rl = lines.next()?.split(' ');
    let (method, path, ver) = (rl.next()?, rl.next()?, rl.next()?);
    if !ver.starts_with("HTTP/1.") {
        return None;
    }
    let mut h = Head {
        method: method.into(),
        path: path.into(),
        auth: None,
        origin: false,
        content_length: 0,
    };
    for l in lines {
        let Some((k, v)) = l.split_once(':') else {
            continue;
        };
        let v = v.trim();
        match k.trim().to_ascii_lowercase().as_str() {
            "authorization" => h.auth = Some(v.to_owned()),
            "origin" => h.origin = true,
            "content-length" => h.content_length = v.parse().ok()?,
            _ => {}
        }
    }
    Some(h)
}

fn err_json(code: u16, m: &str) -> (u16, String) {
    (
        code,
        serde_json::json!({"ok": false, "error": m}).to_string(),
    )
}

/// Everything that can be decided from the request head alone. This runs
/// *before* the body is read, so an unauthenticated local process cannot make
/// the agent buffer megabytes.
pub fn check_head(
    token: &str,
    method: &str,
    path: &str,
    auth: Option<&str>,
    from_browser: bool,
) -> Result<(), (u16, String)> {
    if !authorized(auth, token) {
        return Err(err_json(401, "missing or wrong token"));
    }
    if from_browser {
        return Err(err_json(403, "browser requests are not allowed"));
    }
    if path != "/v1/ui" {
        return Err(err_json(404, "not found"));
    }
    if method != "POST" {
        return Err(err_json(405, "use POST"));
    }
    Ok(())
}

/// Handle the body of an already checked request. Returns `(status, json)`.
pub fn process_body(core: &Core, body: &[u8]) -> (u16, String) {
    let req: IpcUiRequest = match serde_json::from_slice(body) {
        Ok(r) => r,
        Err(e) => return err_json(400, &format!("bad request: {e}")),
    };
    let req = match req.into_request() {
        Ok(r) => r,
        Err(e) => return err_json(400, &e.to_string()),
    };
    match core.push_ui(req) {
        Ok(n) => (
            200,
            serde_json::json!({"ok": true, "delivered": n}).to_string(),
        ),
        Err(e) => err_json(422, &e),
    }
}

/// Head check followed by body handling (for callers that already hold the body).
pub fn process(
    core: &Core,
    token: &str,
    method: &str,
    path: &str,
    auth: Option<&str>,
    from_browser: bool,
    body: &[u8],
) -> (u16, String) {
    match check_head(token, method, path, auth, from_browser) {
        Ok(()) => process_body(core, body),
        Err(r) => r,
    }
}

/// Read up to the end of the request head. Returns the parsed head and the
/// body bytes that arrived together with it.
async fn read_head(s: &mut TcpStream) -> Option<(Head, Vec<u8>)> {
    let mut buf = Vec::new();
    let mut chunk = [0u8; 4096];
    let end = loop {
        if let Some(i) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
            break i;
        }
        if buf.len() > MAX_HEADER_BYTES {
            return None;
        }
        let n = s.read(&mut chunk).await.ok()?;
        if n == 0 {
            return None;
        }
        buf.extend_from_slice(&chunk[..n]);
    };
    let head = parse_head(std::str::from_utf8(&buf[..end]).ok()?)?;
    Some((head, buf[end + 4..].to_vec()))
}

/// Read the rest of the body (`early` is what came with the head).
async fn read_body(s: &mut TcpStream, mut body: Vec<u8>, len: usize) -> Option<Vec<u8>> {
    let mut chunk = [0u8; 4096];
    while body.len() < len {
        let n = s.read(&mut chunk).await.ok()?;
        if n == 0 {
            return None;
        }
        body.extend_from_slice(&chunk[..n]);
        if body.len() > MAX_BODY_BYTES {
            return None;
        }
    }
    body.truncate(len);
    Some(body)
}

fn reason(status: u16) -> &'static str {
    match status {
        200 => "OK",
        400 => "Bad Request",
        401 => "Unauthorized",
        403 => "Forbidden",
        404 => "Not Found",
        405 => "Method Not Allowed",
        413 => "Payload Too Large",
        503 => "Service Unavailable",
        _ => "Unprocessable Entity",
    }
}

async fn respond(s: &mut TcpStream, status: u16, json: &str) {
    let resp = format!(
        "HTTP/1.1 {status} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{json}",
        reason(status),
        json.len()
    );
    let _ = s.write_all(resp.as_bytes()).await;
    let _ = s.shutdown().await;
}

async fn handle_conn(mut s: TcpStream, core: Arc<Core>, token: Arc<str>) {
    let Ok(Some((head, early))) = tokio::time::timeout(IO_TIMEOUT, read_head(&mut s)).await else {
        respond(&mut s, 400, r#"{"ok":false,"error":"bad request"}"#).await;
        return;
    };
    // authenticate and route before looking at the body
    if let Err((status, json)) = check_head(
        &token,
        &head.method,
        &head.path,
        head.auth.as_deref(),
        head.origin,
    ) {
        respond(&mut s, status, &json).await;
        return;
    }
    if head.content_length > MAX_BODY_BYTES {
        let (status, json) = err_json(413, "request body is too large");
        respond(&mut s, status, &json).await;
        return;
    }
    let Ok(Some(body)) =
        tokio::time::timeout(IO_TIMEOUT, read_body(&mut s, early, head.content_length)).await
    else {
        respond(&mut s, 400, r#"{"ok":false,"error":"bad request"}"#).await;
        return;
    };
    let (status, json) = tokio::task::block_in_place(|| process_body(&core, &body));
    respond(&mut s, status, &json).await;
}

/// Bind the loopback listener (random port).
pub async fn bind() -> std::io::Result<TcpListener> {
    TcpListener::bind(SocketAddr::from((Ipv4Addr::LOCALHOST, 0))).await
}

/// Serve until `shutdown` flips to `true`.
pub async fn serve(
    listener: TcpListener,
    core: Arc<Core>,
    token: String,
    mut shutdown: watch::Receiver<bool>,
) {
    let token: Arc<str> = token.into();
    let permits = Arc::new(tokio::sync::Semaphore::new(MAX_IPC_CONNECTIONS));
    loop {
        tokio::select! {
            _ = shutdown.changed() => break,
            acc = listener.accept() => {
                let Ok((mut stream, peer)) = acc else { continue };
                if !peer_allowed(peer.ip()) {
                    tracing::warn!("ipc: rejected non-loopback peer {peer}");
                    continue;
                }
                let Ok(permit) = permits.clone().try_acquire_owned() else {
                    tracing::warn!("ipc: too many connections; dropping {peer}");
                    tokio::spawn(async move {
                        // read what the client sent first: closing a socket with
                        // unread data makes some systems reset the connection
                        // and the client would never see the 503
                        let _ = tokio::time::timeout(Duration::from_secs(1), async {
                            let mut sink = [0u8; 4096];
                            let _ = stream.read(&mut sink).await;
                            respond(&mut stream, 503, r#"{"ok":false,"error":"busy"}"#).await;
                        })
                        .await;
                    });
                    continue;
                };
                let (core, token) = (core.clone(), token.clone());
                tokio::spawn(async move {
                    handle_conn(stream, core, token).await;
                    drop(permit);
                });
            }
        }
    }
}

/// Client side (used by `ldp-agent ui set`): send the request to the running
/// agent; returns the number of devices it was dispatched to.
pub fn send_ui(config_path: &Path, req: &IpcUiRequest) -> Result<usize> {
    let ip = info_path(config_path);
    let raw = std::fs::read_to_string(&ip).with_context(|| {
        format!(
            "cannot read {} (is `ldp-agent` running? use --dry-run to only print)",
            ip.display()
        )
    })?;
    let info: IpcInfo = serde_json::from_str(&raw).context("ipc.json is corrupt")?;
    let agent: ureq::Agent = ureq::Agent::config_builder()
        .http_status_as_error(false)
        .timeout_global(Some(Duration::from_secs(10)))
        .build()
        .into();
    let mut resp = agent
        .post(format!("http://127.0.0.1:{}/v1/ui", info.port))
        .header("Authorization", format!("Bearer {}", info.token))
        .header("Content-Type", "application/json")
        .send(serde_json::to_string(req)?.as_str())
        .context("cannot reach the agent (is it running?)")?;
    let status = resp.status().as_u16();
    let text = resp.body_mut().read_to_string()?;
    let v: serde_json::Value = serde_json::from_str(&text).unwrap_or_default();
    if status == 200 && v["ok"] == true {
        Ok(v["delivered"].as_u64().unwrap_or(0) as usize)
    } else {
        bail!(
            "agent refused ({status}): {}",
            v["error"].as_str().unwrap_or("unknown error")
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::handler::tests::core;
    use serde_json::json;

    const TOK: &str = "secret-token";

    fn body(v: serde_json::Value) -> Vec<u8> {
        v.to_string().into_bytes()
    }

    #[test]
    fn authorization_header() {
        assert!(authorized(Some("Bearer secret-token"), TOK));
        assert!(authorized(Some("bearer  secret-token "), TOK));
        assert!(!authorized(None, TOK));
        assert!(!authorized(Some("Bearer wrong"), TOK));
        assert!(!authorized(Some("Bearer secret-toke"), TOK));
        assert!(!authorized(Some("Bearer secret-token2"), TOK));
        assert!(!authorized(Some("Basic secret-token"), TOK));
        assert!(!authorized(Some("secret-token"), TOK));
        assert!(!authorized(Some("Bearer "), TOK));
    }

    #[test]
    fn only_loopback_peers() {
        assert!(peer_allowed("127.0.0.1".parse().unwrap()));
        assert!(peer_allowed("::1".parse().unwrap()));
        assert!(!peer_allowed("192.168.1.10".parse().unwrap()));
        assert!(!peer_allowed("10.0.0.1".parse().unwrap()));
        assert!(!peer_allowed("0.0.0.0".parse().unwrap()));
        assert!(!peer_allowed("2001:db8::1".parse().unwrap()));
    }

    #[test]
    fn rejects_missing_or_wrong_token_before_anything_else() {
        let (c, _) = core();
        let b = body(json!({"target":{"kind":"key","id":1}}));
        let (s, _) = process(&c, TOK, "POST", "/v1/ui", None, false, &b);
        assert_eq!(s, 401);
        let (s, _) = process(&c, TOK, "POST", "/v1/ui", Some("Bearer nope"), false, &b);
        assert_eq!(s, 401);
        // wrong token must not reveal path/method errors
        let (s, _) = process(&c, TOK, "GET", "/other", Some("Bearer nope"), false, b"");
        assert_eq!(s, 401);
    }

    #[test]
    fn rejects_browser_requests_and_bad_routes() {
        let (c, _) = core();
        let a = Some("Bearer secret-token");
        let b = body(json!({"target":{"kind":"key","id":1}}));
        assert_eq!(process(&c, TOK, "POST", "/v1/ui", a, true, &b).0, 403);
        assert_eq!(process(&c, TOK, "POST", "/x", a, false, &b).0, 404);
        assert_eq!(process(&c, TOK, "GET", "/v1/ui", a, false, &b).0, 405);
        assert_eq!(process(&c, TOK, "POST", "/v1/ui", a, false, b"{").0, 400);
        let bad_field = body(json!({"target":{"kind":"key","id":1},"x":1}));
        assert_eq!(
            process(&c, TOK, "POST", "/v1/ui", a, false, &bad_field).0,
            400
        );
        let bad_color = body(json!({"target":{"kind":"key","id":1},"bg":"red"}));
        assert_eq!(
            process(&c, TOK, "POST", "/v1/ui", a, false, &bad_color).0,
            400
        );
        let bad_b64 = body(json!({"target":{"kind":"key","id":1},"image_png_b64":"!!"}));
        assert_eq!(
            process(&c, TOK, "POST", "/v1/ui", a, false, &bad_b64).0,
            400
        );
    }

    #[test]
    fn valid_request_needs_a_connected_device_and_validates_input() {
        let (c, _) = core();
        let a = Some("Bearer secret-token");
        let ok = body(json!({"target":{"kind":"key","id":3},"label":"MUTED","bg":"#c00"}));
        // nobody connected
        assert_eq!(process(&c, TOK, "POST", "/v1/ui", a, false, &ok).0, 422);
        c.mark_online("dev-1");
        let mut rx = c.subscribe_ui();
        let (s, j) = process(&c, TOK, "POST", "/v1/ui", a, false, &ok);
        assert_eq!(s, 200, "{j}");
        assert_eq!(
            serde_json::from_str::<serde_json::Value>(&j).unwrap()["delivered"],
            1
        );
        let got = rx.try_recv().unwrap();
        assert_eq!(got.label.as_deref(), Some("MUTED"));
        assert_eq!(got.bg, Some([0xcc, 0, 0]));
        // unknown device
        let other = body(json!({"target":{"kind":"key","id":3},"device":"dev-2"}));
        assert_eq!(process(&c, TOK, "POST", "/v1/ui", a, false, &other).0, 422);
        // out-of-range target and non-PNG image are rejected
        let oob = body(json!({"target":{"kind":"key","id":99}}));
        assert_eq!(process(&c, TOK, "POST", "/v1/ui", a, false, &oob).0, 422);
        let not_png = body(json!({"target":{"kind":"key","id":1},"image_png_b64":"R0lGODlh"}));
        assert_eq!(
            process(&c, TOK, "POST", "/v1/ui", a, false, &not_png).0,
            422
        );
        c.mark_offline("dev-1");
        assert!(c.online_devices().is_empty());
    }

    #[test]
    fn info_file_roundtrip_and_permissions() {
        let dir = tempfile::tempdir().unwrap();
        let cfg = dir.path().join("sub").join("config.toml");
        let p = info_path(&cfg);
        write_info(
            &p,
            &IpcInfo {
                port: 1234,
                token: "t".into(),
            },
        )
        .unwrap();
        let i: IpcInfo = serde_json::from_str(&std::fs::read_to_string(&p).unwrap()).unwrap();
        assert_eq!((i.port, i.token.as_str()), (1234, "t"));
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&p).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
        }
        assert_ne!(new_token(), new_token());
    }

    async fn raw(addr: SocketAddr, req: String) -> String {
        let mut s = TcpStream::connect(addr).await.unwrap();
        s.write_all(req.as_bytes()).await.unwrap();
        let mut out = String::new();
        s.read_to_string(&mut out).await.unwrap();
        out
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn http_end_to_end_on_loopback() {
        let (c, _) = core();
        let core = Arc::new(c);
        let l = bind().await.unwrap();
        let addr = l.local_addr().unwrap();
        assert!(addr.ip().is_loopback());
        let (stop, rx) = watch::channel(false);
        tokio::spawn(serve(l, core.clone(), TOK.into(), rx));
        let b = json!({"target":{"kind":"key","id":3},"label":"X"}).to_string();
        let mk = |auth: &str| {
            format!(
                "POST /v1/ui HTTP/1.1\r\nHost: 127.0.0.1\r\n{auth}Content-Length: {}\r\n\r\n{b}",
                b.len()
            )
        };
        let r = raw(addr, mk("")).await;
        assert!(r.starts_with("HTTP/1.1 401"), "{r}");
        let r = raw(addr, mk("Authorization: Bearer bad\r\n")).await;
        assert!(r.starts_with("HTTP/1.1 401"), "{r}");
        let r = raw(addr, mk("Authorization: Bearer secret-token\r\n")).await;
        assert!(r.starts_with("HTTP/1.1 422"), "{r}"); // authorized, but no device
        core.mark_online("dev-1");
        let r = raw(addr, mk("Authorization: Bearer secret-token\r\n")).await;
        assert!(r.starts_with("HTTP/1.1 200"), "{r}");
        assert!(r.contains("\"delivered\":1"));
        let r = raw(
            addr,
            mk("Authorization: Bearer secret-token\r\nOrigin: http://evil.example\r\n"),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 403"), "{r}");
        let _ = stop.send(true);
    }

    #[test]
    fn head_is_checked_without_a_body() {
        assert_eq!(
            check_head(TOK, "POST", "/v1/ui", None, false)
                .unwrap_err()
                .0,
            401
        );
        let a = Some("Bearer secret-token");
        assert_eq!(
            check_head(TOK, "POST", "/v1/ui", a, true).unwrap_err().0,
            403
        );
        assert_eq!(check_head(TOK, "POST", "/x", a, false).unwrap_err().0, 404);
        assert_eq!(
            check_head(TOK, "GET", "/v1/ui", a, false).unwrap_err().0,
            405
        );
        assert!(check_head(TOK, "POST", "/v1/ui", a, false).is_ok());
    }

    async fn raw_head_only(addr: SocketAddr, head: &str) -> String {
        let mut s = TcpStream::connect(addr).await.unwrap();
        s.write_all(head.as_bytes()).await.unwrap();
        // the body is never sent: the answer must not wait for it
        let mut out = String::new();
        tokio::time::timeout(Duration::from_secs(3), s.read_to_string(&mut out))
            .await
            .expect("agent waited for the body")
            .unwrap();
        out
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn auth_and_limits_are_decided_before_the_body_is_read() {
        let (c, _) = core();
        let l = bind().await.unwrap();
        let addr = l.local_addr().unwrap();
        let (stop, rx) = watch::channel(false);
        tokio::spawn(serve(l, Arc::new(c), TOK.into(), rx));
        let big = MAX_BODY_BYTES;
        // no token: 401 although 12 MB were announced and none sent
        let r = raw_head_only(
            addr,
            &format!("POST /v1/ui HTTP/1.1\r\nHost: x\r\nContent-Length: {big}\r\n\r\n"),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 401"), "{r}");
        // wrong token, browser, wrong path: same
        let r = raw_head_only(
            addr,
            &format!(
                "POST /v1/ui HTTP/1.1\r\nAuthorization: Bearer no\r\nContent-Length: {big}\r\n\r\n"
            ),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 401"), "{r}");
        let r = raw_head_only(
            addr,
            &format!("POST /nope HTTP/1.1\r\nAuthorization: Bearer {TOK}\r\nContent-Length: {big}\r\n\r\n"),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 404"), "{r}");
        // authorized but too large: 413 before any body is accepted
        let r = raw_head_only(
            addr,
            &format!(
                "POST /v1/ui HTTP/1.1\r\nAuthorization: Bearer {TOK}\r\nContent-Length: {}\r\n\r\n",
                big + 1
            ),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 413"), "{r}");
        let _ = stop.send(true);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn concurrent_connections_are_capped() {
        let (c, _) = core();
        let l = bind().await.unwrap();
        let addr = l.local_addr().unwrap();
        let (stop, rx) = watch::channel(false);
        tokio::spawn(serve(l, Arc::new(c), TOK.into(), rx));
        // idle connections occupy the slots (the agent waits for a request head)
        let mut idle = Vec::new();
        for _ in 0..MAX_IPC_CONNECTIONS {
            idle.push(TcpStream::connect(addr).await.unwrap());
        }
        tokio::time::sleep(Duration::from_millis(200)).await;
        let r = raw_head_only(
            addr,
            &format!(
                "POST /v1/ui HTTP/1.1\r\nAuthorization: Bearer {TOK}\r\nContent-Length: 0\r\n\r\n"
            ),
        )
        .await;
        assert!(r.starts_with("HTTP/1.1 503"), "{r}");
        // once a slot is free the agent answers normally again
        drop(idle.pop());
        tokio::time::sleep(Duration::from_millis(200)).await;
        let r = raw_head_only(
            addr,
            &format!("POST /v1/ui HTTP/1.1\r\nAuthorization: Bearer {TOK}\r\nContent-Length: 2\r\n\r\n{{}}"),
        )
        .await;
        assert!(
            r.starts_with("HTTP/1.1 400") || r.starts_with("HTTP/1.1 422"),
            "{r}"
        );
        let _ = stop.send(true);
    }
}
