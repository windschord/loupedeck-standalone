//! Typed, validated commands parsed from `cmd` + `args`.

use crate::error::ErrorCode;
use serde_json::{Map, Value};

pub const MAX_KEYS: usize = 6;
pub const MAX_KEY_NAME: usize = 32;
pub const MAX_TEXT_BYTES: usize = 2048;
pub const MAX_TARGET_BYTES: usize = 1024;
pub const MAX_ID_BYTES: usize = 64;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MediaAction {
    PlayPause,
    Next,
    Prev,
    VolUp,
    VolDown,
    Mute,
}

impl MediaAction {
    pub fn parse(s: &str) -> Option<Self> {
        Some(match s {
            "play_pause" => Self::PlayPause,
            "next" => Self::Next,
            "prev" => Self::Prev,
            "vol_up" => Self::VolUp,
            "vol_down" => Self::VolDown,
            "mute" => Self::Mute,
            _ => return None,
        })
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Command {
    Ping,
    /// Authenticates a connection (`cnonce` = this message's nonce).
    Hello,
    Pair {
        code: String,
        name: String,
        /// Device's ephemeral X25519 public key.
        pk: [u8; 32],
    },
    /// Final pairing step carrying `confirm_device`.
    PairConfirm {
        confirm: [u8; 32],
    },
    Hotkey {
        keys: Vec<String>,
    },
    Text {
        s: String,
    },
    Launch {
        target: String,
    },
    Media {
        action: MediaAction,
    },
    Run {
        id: String,
    },
    /// Device-to-agent acknowledgement of a `ui` update (`seq` as decimal string).
    UiAck {
        seq: u32,
        ok: bool,
        err: Option<String>,
    },
}

impl Command {
    /// Parse and validate. Unknown `cmd` yields `UnknownCmd`; any shape or
    /// range problem in `args` yields `BadRequest`. Unknown argument names are
    /// rejected.
    pub fn parse(cmd: &str, args: &Map<String, Value>) -> Result<Self, ErrorCode> {
        match cmd {
            "ping" => {
                only(args, &[])?;
                Ok(Self::Ping)
            }
            "hello" => {
                only(args, &[])?;
                Ok(Self::Hello)
            }
            "pair_confirm" => {
                only(args, &["confirm"])?;
                let confirm = crate::mac::b64_decode(&string(args, "confirm")?)
                    .and_then(|b| b.try_into().ok())
                    .ok_or(ErrorCode::BadRequest)?;
                Ok(Self::PairConfirm { confirm })
            }
            "pair" => {
                only(args, &["code", "name", "pk"])?;
                let code = string(args, "code")?;
                if code.len() != 6 || !code.bytes().all(|b| b.is_ascii_digit()) {
                    return Err(ErrorCode::BadRequest);
                }
                let name = string(args, "name")?;
                if name.is_empty() || name.len() > 64 || name.chars().any(char::is_control) {
                    return Err(ErrorCode::BadRequest);
                }
                let pk = crate::pair::decode_public_key(&string(args, "pk")?)
                    .ok_or(ErrorCode::BadRequest)?;
                Ok(Self::Pair { code, name, pk })
            }
            "hotkey" => {
                only(args, &["keys"])?;
                let keys = match args.get("keys") {
                    Some(Value::Array(a)) => a
                        .iter()
                        .map(|v| v.as_str().map(str::to_owned).ok_or(ErrorCode::BadRequest))
                        .collect::<Result<Vec<_>, _>>()?,
                    _ => return Err(ErrorCode::BadRequest),
                };
                if keys.is_empty()
                    || keys.len() > MAX_KEYS
                    || keys.iter().any(|k| {
                        k.is_empty()
                            || k.chars().count() > MAX_KEY_NAME
                            || k.chars().any(char::is_control)
                    })
                {
                    return Err(ErrorCode::BadRequest);
                }
                Ok(Self::Hotkey { keys })
            }
            "text" => {
                only(args, &["s"])?;
                let s = string(args, "s")?;
                if s.is_empty() || s.len() > MAX_TEXT_BYTES {
                    return Err(ErrorCode::BadRequest);
                }
                Ok(Self::Text { s })
            }
            "launch" => {
                only(args, &["target"])?;
                let target = string(args, "target")?;
                if target.is_empty()
                    || target.len() > MAX_TARGET_BYTES
                    || target.chars().any(char::is_control)
                {
                    return Err(ErrorCode::BadRequest);
                }
                Ok(Self::Launch { target })
            }
            "media" => {
                only(args, &["action"])?;
                let a = string(args, "action")?;
                MediaAction::parse(&a)
                    .map(|action| Self::Media { action })
                    .ok_or(ErrorCode::BadRequest)
            }
            "run" => {
                only(args, &["id"])?;
                let id = string(args, "id")?;
                if !valid_run_id(&id) {
                    return Err(ErrorCode::BadRequest);
                }
                Ok(Self::Run { id })
            }
            "ui_ack" => {
                only(args, &["seq", "ok", "err"])?;
                let seq = string(args, "seq")?
                    .parse::<u32>()
                    .map_err(|_| ErrorCode::BadRequest)?;
                let ok = match string(args, "ok")?.as_str() {
                    "1" => true,
                    "0" => false,
                    _ => return Err(ErrorCode::BadRequest),
                };
                let err = match args.get("err") {
                    None => None,
                    Some(_) => {
                        let e = string(args, "err")?;
                        if e.len() > 32 || !e.bytes().all(|b| b.is_ascii_uppercase() || b == b'_') {
                            return Err(ErrorCode::BadRequest);
                        }
                        Some(e)
                    }
                };
                if ok == err.is_some() {
                    return Err(ErrorCode::BadRequest);
                }
                Ok(Self::UiAck { seq, ok, err })
            }
            _ => Err(ErrorCode::UnknownCmd),
        }
    }
}

/// `run` ids: 1..=64 chars of `[A-Za-z0-9_.-]`.
pub fn valid_run_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= MAX_ID_BYTES
        && id
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'.' | b'-'))
}

/// True for `http://` or `https://` URLs without whitespace or control chars.
pub fn is_http_url(s: &str) -> bool {
    let rest = ["http://", "https://"].iter().find_map(|p| {
        s.get(..p.len())
            .filter(|h| h.eq_ignore_ascii_case(p))
            .map(|_| &s[p.len()..])
    });
    match rest {
        Some(r) => !r.is_empty() && !s.chars().any(|c| c.is_whitespace() || c.is_control()),
        None => false,
    }
}

fn only(args: &Map<String, Value>, allowed: &[&str]) -> Result<(), ErrorCode> {
    if args.keys().all(|k| allowed.contains(&k.as_str())) {
        Ok(())
    } else {
        Err(ErrorCode::BadRequest)
    }
}

fn string(args: &Map<String, Value>, key: &str) -> Result<String, ErrorCode> {
    match args.get(key) {
        Some(Value::String(s)) => Ok(s.clone()),
        _ => Err(ErrorCode::BadRequest),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    /// base64 of 32 x 0x07
    const PK: &str = "BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc=";

    fn p(cmd: &str, a: Value) -> Result<Command, ErrorCode> {
        Command::parse(cmd, a.as_object().unwrap())
    }

    #[test]
    fn parses_valid_commands() {
        assert_eq!(p("ping", json!({})).unwrap(), Command::Ping);
        assert_eq!(
            p("hotkey", json!({"keys": ["ctrl", "shift", "m"]})).unwrap(),
            Command::Hotkey {
                keys: vec!["ctrl".into(), "shift".into(), "m".into()]
            }
        );
        assert_eq!(
            p("text", json!({"s": "こんにちは"})).unwrap(),
            Command::Text {
                s: "こんにちは".into()
            }
        );
        assert_eq!(
            p("launch", json!({"target": "https://example.com"})).unwrap(),
            Command::Launch {
                target: "https://example.com".into()
            }
        );
        assert_eq!(
            p("media", json!({"action": "vol_up"})).unwrap(),
            Command::Media {
                action: MediaAction::VolUp
            }
        );
        assert_eq!(
            p("run", json!({"id": "lock-screen_1.v2"})).unwrap(),
            Command::Run {
                id: "lock-screen_1.v2".into()
            }
        );
        assert_eq!(
            p(
                "pair",
                json!({"code": "012345", "name": "Loupedeck", "pk": PK})
            )
            .unwrap(),
            Command::Pair {
                code: "012345".into(),
                name: "Loupedeck".into(),
                pk: [7; 32]
            }
        );
        assert_eq!(p("hello", json!({})).unwrap(), Command::Hello);
        assert_eq!(
            p("pair_confirm", json!({"confirm": PK})).unwrap(),
            Command::PairConfirm { confirm: [7; 32] }
        );
    }

    #[test]
    fn all_media_actions() {
        for (s, a) in [
            ("play_pause", MediaAction::PlayPause),
            ("next", MediaAction::Next),
            ("prev", MediaAction::Prev),
            ("vol_up", MediaAction::VolUp),
            ("vol_down", MediaAction::VolDown),
            ("mute", MediaAction::Mute),
        ] {
            assert_eq!(MediaAction::parse(s), Some(a));
        }
        assert_eq!(MediaAction::parse("stop"), None);
    }

    #[test]
    fn ui_ack() {
        assert_eq!(
            p("ui_ack", json!({"seq": "7", "ok": "1"})).unwrap(),
            Command::UiAck {
                seq: 7,
                ok: true,
                err: None
            }
        );
        assert_eq!(
            p("ui_ack", json!({"seq": "7", "ok": "0", "err": "UI_HASH"})).unwrap(),
            Command::UiAck {
                seq: 7,
                ok: false,
                err: Some("UI_HASH".into())
            }
        );
        for bad in [
            json!({"seq": "x", "ok": "1"}),
            json!({"seq": "1", "ok": "yes"}),
            json!({"seq": "1", "ok": "0"}),
            json!({"seq": "1", "ok": "1", "err": "UI_HASH"}),
            json!({"seq": "1", "ok": "0", "err": "lower"}),
            json!({"seq": 1, "ok": "1"}),
        ] {
            assert_eq!(p("ui_ack", bad), Err(ErrorCode::BadRequest));
        }
    }

    #[test]
    fn rejects_bad_args() {
        assert_eq!(p("nope", json!({})), Err(ErrorCode::UnknownCmd));
        assert_eq!(p("hotkey", json!({"keys": []})), Err(ErrorCode::BadRequest));
        assert_eq!(
            p(
                "hotkey",
                json!({"keys": ["a", "b", "c", "d", "e", "f", "g"]})
            ),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("hotkey", json!({"keys": "ctrl"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("hotkey", json!({"keys": [""]})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("hotkey", json!({"keys": ["a"], "extra": "x"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(p("text", json!({"s": ""})), Err(ErrorCode::BadRequest));
        assert_eq!(
            p("text", json!({"s": "a".repeat(MAX_TEXT_BYTES + 1)})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("launch", json!({"target": "a\nb"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("media", json!({"action": "stop"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(p("run", json!({"id": "a b"})), Err(ErrorCode::BadRequest));
        assert_eq!(p("run", json!({"id": "../x"})), Err(ErrorCode::BadRequest));
        assert_eq!(p("run", json!({"id": ""})), Err(ErrorCode::BadRequest));
        assert_eq!(p("ping", json!({"a": "b"})), Err(ErrorCode::BadRequest));
        assert_eq!(
            p("pair", json!({"code": "12345", "name": "x", "pk": PK})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("pair", json!({"code": "12345a", "name": "x", "pk": PK})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("pair", json!({"code": "123456", "name": "", "pk": PK})),
            Err(ErrorCode::BadRequest)
        );
    }

    #[test]
    fn pair_requires_valid_public_key() {
        for pk in [json!("short"), json!("!!!!"), json!(5)] {
            assert_eq!(
                p("pair", json!({"code": "123456", "name": "x", "pk": pk})),
                Err(ErrorCode::BadRequest)
            );
        }
        assert_eq!(
            p("pair", json!({"code": "123456", "name": "x"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(
            p("pair_confirm", json!({"confirm": "AAAA"})),
            Err(ErrorCode::BadRequest)
        );
        assert_eq!(p("hello", json!({"a": "b"})), Err(ErrorCode::BadRequest));
    }

    #[test]
    fn http_url_detection() {
        assert!(is_http_url("http://a"));
        assert!(is_http_url("HTTPS://example.com/x?y=1"));
        assert!(!is_http_url("ftp://example.com"));
        assert!(!is_http_url("file:///etc/passwd"));
        assert!(!is_http_url("javascript:alert(1)"));
        assert!(!is_http_url("https://"));
        assert!(!is_http_url("https://a b"));
        assert!(!is_http_url("calc.exe"));
        assert!(!is_http_url(""));
    }
}
