//! JSON envelope types and sign / verify helpers.

use crate::{
    canonical, error::ErrorCode, link::AgentLink, mac, MAX_MESSAGE_BYTES, NONCE_BYTES,
    PROTOCOL_VERSION,
};
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};

/// `dev` / `id` syntax: 1..=64 characters of `[A-Za-z0-9_.:-]`.
pub fn valid_ident(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 64
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'.' | b':' | b'-'))
}

/// Request envelope (device -> agent).
///
/// `dev` is a device identifier chosen by the device at pairing time; it lets
/// the agent select the right token. `mac` is absent only for `pair`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Envelope {
    pub v: u32,
    pub dev: String,
    pub id: String,
    pub ts: u64,
    pub nonce: String,
    pub cmd: String,
    #[serde(default)]
    pub args: Map<String, Value>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub mac: Option<String>,
}

impl Envelope {
    /// Parse one wire message. Enforces the size limit and field syntax.
    pub fn parse(text: &str) -> Result<Self, ErrorCode> {
        if text.len() > MAX_MESSAGE_BYTES {
            return Err(ErrorCode::MsgTooLarge);
        }
        let env: Envelope = serde_json::from_str(text).map_err(|_| ErrorCode::BadRequest)?;
        if env.v != PROTOCOL_VERSION {
            return Err(ErrorCode::UnsupportedVersion);
        }
        if !valid_ident(&env.id) || !valid_ident(&env.dev) {
            return Err(ErrorCode::BadRequest);
        }
        env.nonce_bytes()?;
        Ok(env)
    }

    pub fn nonce_bytes(&self) -> Result<[u8; NONCE_BYTES], ErrorCode> {
        mac::b64_decode(&self.nonce)
            .and_then(|b| b.try_into().ok())
            .ok_or(ErrorCode::BadRequest)
    }

    /// Canonical bytes the MAC covers.
    pub fn canonical_bytes(&self) -> Result<Vec<u8>, ErrorCode> {
        canonical::request_bytes(
            self.v,
            &self.dev,
            &self.id,
            self.ts,
            &self.nonce_bytes()?,
            &self.cmd,
            &self.args,
        )
    }

    /// Compute and store the MAC.
    pub fn sign(&mut self, token: &[u8]) -> Result<(), ErrorCode> {
        let m = mac::sign(token, &self.canonical_bytes()?);
        self.mac = Some(mac::b64_encode(&m));
        Ok(())
    }

    /// Verify the MAC. Any failure (missing, malformed, mismatching) is
    /// reported as `Unauthenticated`.
    pub fn verify(&self, token: &[u8]) -> Result<(), ErrorCode> {
        let given = self
            .mac
            .as_deref()
            .and_then(mac::b64_decode)
            .ok_or(ErrorCode::Unauthenticated)?;
        let bytes = self
            .canonical_bytes()
            .map_err(|_| ErrorCode::Unauthenticated)?;
        if mac::verify(token, &bytes, &given) {
            Ok(())
        } else {
            Err(ErrorCode::Unauthenticated)
        }
    }
}

/// Response (agent -> device).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Response {
    pub id: String,
    pub ok: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub err: Option<ErrorCode>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub data: Option<Value>,
}

impl Response {
    pub fn ok(id: impl Into<String>) -> Self {
        Self {
            id: id.into(),
            ok: true,
            err: None,
            data: None,
        }
    }
    pub fn ok_data(id: impl Into<String>, data: Value) -> Self {
        Self {
            id: id.into(),
            ok: true,
            err: None,
            data: Some(data),
        }
    }
    pub fn err(id: impl Into<String>, code: ErrorCode) -> Self {
        Self {
            id: id.into(),
            ok: false,
            err: Some(code),
            data: None,
        }
    }
    pub fn to_json(&self) -> String {
        serde_json::to_string(self).expect("Response is always serializable")
    }
}

/// Agent-to-device state push, e.g. `{event:"state", n:1, key:"mute", value:"1"}`.
/// `n` is the per-connection counter; the MAC also covers the connection's
/// `cnonce` (see [`AgentLink`]).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Event {
    pub event: String,
    pub n: u64,
    pub key: String,
    pub value: String,
    pub ts: u64,
    pub mac: String,
}

impl Event {
    pub fn state(key: &str, value: &str, ts: u64, token: &[u8], link: &mut AgentLink) -> Self {
        let n = link.next_n();
        let bytes = canonical::event_bytes("state", key, value, ts, link.cnonce(), n);
        Self {
            event: "state".into(),
            n,
            key: key.into(),
            value: value.into(),
            ts,
            mac: mac::b64_encode(&mac::sign(token, &bytes)),
        }
    }

    /// MAC check only (no `ts` / `n` check; see `ui::Reassembler::accept_state`).
    pub fn verify(&self, token: &[u8], cnonce: &[u8; NONCE_BYTES]) -> bool {
        let Some(given) = mac::b64_decode(&self.mac) else {
            return false;
        };
        mac::verify(
            token,
            &canonical::event_bytes(&self.event, &self.key, &self.value, self.ts, cnonce, self.n),
            &given,
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    const TOKEN_B64: &str = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=";

    fn token() -> [u8; 32] {
        mac::decode_token(TOKEN_B64).unwrap()
    }

    fn sample() -> Envelope {
        Envelope {
            v: 1,
            dev: "dev-1".into(),
            id: "msg-1".into(),
            ts: 1_700_000_000_000,
            nonce: mac::b64_encode(&[0xAB; 16]),
            cmd: "hotkey".into(),
            args: json!({"keys": ["ctrl", "shift", "m"]})
                .as_object()
                .unwrap()
                .clone(),
            mac: None,
        }
    }

    /// Test vector. The expected values were produced independently with
    /// Python (`hmac`, `struct`) following the spec in
    /// docs/PC_AGENT_PROTOCOL.md; see that document for the same vector.
    #[test]
    fn test_vector_hotkey() {
        let e = sample();
        let canon = e.canonical_bytes().unwrap();
        assert_eq!(hex(&canon), VECTOR_CANON_HEX);
        let mut e = e;
        e.sign(&token()).unwrap();
        assert_eq!(e.mac.as_deref(), Some(VECTOR_MAC_B64));
        e.verify(&token()).unwrap();
    }

    fn hex(b: &[u8]) -> String {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }

    const VECTOR_CANON_HEX: &str = "0000000c6c64702d6167656e742f763100000001000000056465762d31000000056d73672d310000018bcfe56800abababababababababababababababab00000006686f746b657900000001000000046b6579730200000003000000046374726c000000057368696674000000016d";
    const VECTOR_MAC_B64: &str = "nzV0PGPqGxtAsUPmKQuOjZq73kxmuXIblPk+PtkyuCo=";

    #[test]
    fn sign_verify_roundtrip_through_json() {
        let mut e = sample();
        e.sign(&token()).unwrap();
        let wire = serde_json::to_string(&e).unwrap();
        let back = Envelope::parse(&wire).unwrap();
        assert_eq!(back, e);
        back.verify(&token()).unwrap();
    }

    #[test]
    fn json_key_order_and_whitespace_do_not_matter() {
        let mut e = sample();
        e.sign(&token()).unwrap();
        let mac = e.mac.clone().unwrap();
        let wire = format!(
            "{{ \"mac\":\"{mac}\", \"args\": {{\"keys\": [\"ctrl\",\"shift\",\"m\"]}}, \"cmd\":\"hotkey\", \"nonce\":\"{}\", \"ts\":1700000000000, \"id\":\"msg-1\", \"dev\":\"dev-1\", \"v\":1 }}",
            e.nonce
        );
        Envelope::parse(&wire).unwrap().verify(&token()).unwrap();
    }

    #[test]
    fn any_field_change_breaks_mac() {
        let mut base = sample();
        base.sign(&token()).unwrap();
        type Mutation = Box<dyn Fn(&mut Envelope)>;
        let mutations: Vec<Mutation> = vec![
            Box::new(|e| e.dev = "dev-2".into()),
            Box::new(|e| e.id = "msg-2".into()),
            Box::new(|e| e.ts += 1),
            Box::new(|e| e.nonce = mac::b64_encode(&[0xAC; 16])),
            Box::new(|e| e.cmd = "text".into()),
            Box::new(|e| {
                e.args.insert("keys".into(), json!(["ctrl", "shift", "n"]));
            }),
            Box::new(|e| {
                e.args.insert("extra".into(), json!("x"));
            }),
            Box::new(|e| e.v = 2),
        ];
        for m in mutations {
            let mut e = base.clone();
            m(&mut e);
            assert_eq!(e.verify(&token()), Err(ErrorCode::Unauthenticated));
        }
    }

    #[test]
    fn wrong_token_and_missing_mac_fail() {
        let mut e = sample();
        assert_eq!(e.verify(&token()), Err(ErrorCode::Unauthenticated));
        e.sign(&token()).unwrap();
        assert_eq!(e.verify(&[1u8; 32]), Err(ErrorCode::Unauthenticated));
        e.mac = Some("not base64!".into());
        assert_eq!(e.verify(&token()), Err(ErrorCode::Unauthenticated));
    }

    #[test]
    fn parse_errors() {
        assert_eq!(Envelope::parse("{"), Err(ErrorCode::BadRequest));
        assert_eq!(Envelope::parse("[]"), Err(ErrorCode::BadRequest));
        let mut e = sample();
        e.v = 2;
        assert_eq!(
            Envelope::parse(&serde_json::to_string(&e).unwrap()),
            Err(ErrorCode::UnsupportedVersion)
        );
        let mut e = sample();
        e.nonce = mac::b64_encode(&[1; 15]);
        assert_eq!(
            Envelope::parse(&serde_json::to_string(&e).unwrap()),
            Err(ErrorCode::BadRequest)
        );
        let mut e = sample();
        e.id = String::new();
        assert_eq!(
            Envelope::parse(&serde_json::to_string(&e).unwrap()),
            Err(ErrorCode::BadRequest)
        );
        // control characters, whitespace and other punctuation in dev / id
        for bad in [
            "a\u{1b}[31mb\nc",
            "a b",
            "a/b",
            "a\u{0}",
            "日本",
            "a\"b",
            &"x".repeat(65),
        ] {
            let mut e = sample();
            e.dev = bad.into();
            assert_eq!(
                Envelope::parse(&serde_json::to_string(&e).unwrap()),
                Err(ErrorCode::BadRequest),
                "dev {bad:?}"
            );
            let mut e = sample();
            e.id = bad.into();
            assert_eq!(
                Envelope::parse(&serde_json::to_string(&e).unwrap()),
                Err(ErrorCode::BadRequest),
                "id {bad:?}"
            );
        }
        for good in ["ld-1234", "A_b.c:d-9", &"x".repeat(64)] {
            let mut e = sample();
            e.dev = good.into();
            assert!(Envelope::parse(&serde_json::to_string(&e).unwrap()).is_ok());
        }
        // unknown top-level field
        let mut j = serde_json::to_value(sample()).unwrap();
        j["extra"] = json!(1);
        assert_eq!(Envelope::parse(&j.to_string()), Err(ErrorCode::BadRequest));
    }

    #[test]
    fn message_size_limit() {
        let big = "x".repeat(MAX_MESSAGE_BYTES + 1);
        assert_eq!(Envelope::parse(&big), Err(ErrorCode::MsgTooLarge));
        let mut e = sample();
        e.args
            .insert("pad".into(), json!("y".repeat(MAX_MESSAGE_BYTES)));
        assert_eq!(
            Envelope::parse(&serde_json::to_string(&e).unwrap()),
            Err(ErrorCode::MsgTooLarge)
        );
    }

    #[test]
    fn non_string_arg_cannot_be_authenticated() {
        let mut e = sample();
        e.args.insert("n".into(), json!(1));
        assert_eq!(e.sign(&token()), Err(ErrorCode::BadRequest));
    }

    #[test]
    fn response_json_shape() {
        assert_eq!(Response::ok("a").to_json(), r#"{"id":"a","ok":true}"#);
        assert_eq!(
            Response::err("a", ErrorCode::Replay).to_json(),
            r#"{"id":"a","ok":false,"err":"REPLAY"}"#
        );
        assert_eq!(
            Response::ok_data("a", json!({"token": "t"})).to_json(),
            r#"{"id":"a","ok":true,"data":{"token":"t"}}"#
        );
    }

    const CNONCE: [u8; 16] = [0xcd; 16];

    #[test]
    fn state_event_sign_verify() {
        let mut link = AgentLink::new(CNONCE);
        let ev = Event::state("mute", "1", 1_700_000_000_000, &token(), &mut link);
        assert_eq!(ev.n, 1);
        assert!(ev.verify(&token(), &CNONCE));
        let mut bad = ev.clone();
        bad.value = "0".into();
        assert!(!bad.verify(&token(), &CNONCE));
        let mut bad = ev.clone();
        bad.n = 2;
        assert!(!bad.verify(&token(), &CNONCE));
        assert!(!ev.verify(&[0u8; 32], &CNONCE));
        // a message recorded on another connection (other cnonce) is rejected
        assert!(!ev.verify(&token(), &[0xce; 16]));
        let j = serde_json::to_string(&ev).unwrap();
        assert_eq!(serde_json::from_str::<Event>(&j).unwrap(), ev);
        assert_eq!(Event::state("mute", "0", 1, &token(), &mut link).n, 2);
    }

    // Also in docs/PC_AGENT_PROTOCOL.md §8.1 (generated with Python).
    #[test]
    fn test_vector_state() {
        let mut link = AgentLink::new(CNONCE);
        for _ in 0..6 {
            link.next_n();
        }
        let ev = Event::state("mute", "1", 1_700_000_000_000, &token(), &mut link);
        assert_eq!(ev.n, 7);
        let canon = canonical::event_bytes("state", "mute", "1", ev.ts, &CNONCE, 7);
        assert_eq!(
            hex(&canon),
            "000000126c64702d6167656e742f76312f6576656e74cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd0000000000000007000000057374617465000000046d75746500000001310000018bcfe56800"
        );
        assert_eq!(ev.mac, "yZBDgYBJaq7UIDdg0FACp9Ngm/BRpeh1TxEcUa7s/mA=");
    }
}
