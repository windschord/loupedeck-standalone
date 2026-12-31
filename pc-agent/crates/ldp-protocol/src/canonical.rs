//! Canonical byte encoding that the MAC is computed over.
//!
//! JSON is never re-serialized for authentication. Instead every field is
//! written in a fixed order with explicit lengths:
//!
//! ```text
//! canonical = lp("ldp-agent/v1")
//!          || u32be(v) || lp(dev) || lp(id) || u64be(ts)
//!          || nonce (16 raw bytes) || lp(cmd) || canon_args
//! lp(x)     = u32be(len(x)) || x            (x = UTF-8 bytes)
//! canon_args = u32be(n) || n * ( lp(key) || value )     keys sorted bytewise
//! value      = 0x01 || lp(string)
//!            | 0x02 || u32be(count) || count * lp(string)
//! ```
//! Only string and array-of-string argument values exist in protocol v1.

use crate::error::ErrorCode;
use serde_json::{Map, Value};

pub const DOMAIN: &str = "ldp-agent/v1";
pub const EVENT_DOMAIN: &str = "ldp-agent/v1/event";

pub(crate) fn put_lp(out: &mut Vec<u8>, bytes: &[u8]) {
    out.extend_from_slice(&(bytes.len() as u32).to_be_bytes());
    out.extend_from_slice(bytes);
}

/// Encode the argument object. Fails with `BadRequest` for any value that is
/// not a string or an array of strings.
pub fn canon_args(args: &Map<String, Value>, out: &mut Vec<u8>) -> Result<(), ErrorCode> {
    let mut keys: Vec<&String> = args.keys().collect();
    keys.sort_by(|a, b| a.as_bytes().cmp(b.as_bytes()));
    out.extend_from_slice(&(keys.len() as u32).to_be_bytes());
    for k in keys {
        put_lp(out, k.as_bytes());
        match &args[k] {
            Value::String(s) => {
                out.push(0x01);
                put_lp(out, s.as_bytes());
            }
            Value::Array(items) => {
                out.push(0x02);
                out.extend_from_slice(&(items.len() as u32).to_be_bytes());
                for it in items {
                    match it {
                        Value::String(s) => put_lp(out, s.as_bytes()),
                        _ => return Err(ErrorCode::BadRequest),
                    }
                }
            }
            _ => return Err(ErrorCode::BadRequest),
        }
    }
    Ok(())
}

/// Canonical bytes of a request envelope (without `mac`).
pub fn request_bytes(
    v: u32,
    dev: &str,
    id: &str,
    ts: u64,
    nonce: &[u8; 16],
    cmd: &str,
    args: &Map<String, Value>,
) -> Result<Vec<u8>, ErrorCode> {
    let mut out = Vec::with_capacity(128);
    put_lp(&mut out, DOMAIN.as_bytes());
    out.extend_from_slice(&v.to_be_bytes());
    put_lp(&mut out, dev.as_bytes());
    put_lp(&mut out, id.as_bytes());
    out.extend_from_slice(&ts.to_be_bytes());
    out.extend_from_slice(nonce);
    put_lp(&mut out, cmd.as_bytes());
    canon_args(args, &mut out)?;
    Ok(out)
}

/// Canonical bytes of an agent-to-device `state` event (without `mac`):
/// `lp(domain) || cnonce || u64be(n) || lp(event) || lp(key) || lp(value) || u64be(ts)`.
pub fn event_bytes(
    event: &str,
    key: &str,
    value: &str,
    ts: u64,
    cnonce: &[u8; 16],
    n: u64,
) -> Vec<u8> {
    let mut out = crate::link::prefix(EVENT_DOMAIN, cnonce, n);
    put_lp(&mut out, event.as_bytes());
    put_lp(&mut out, key.as_bytes());
    put_lp(&mut out, value.as_bytes());
    out.extend_from_slice(&ts.to_be_bytes());
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn args(v: Value) -> Map<String, Value> {
        v.as_object().unwrap().clone()
    }

    #[test]
    fn args_are_sorted_and_tagged() {
        let mut out = Vec::new();
        canon_args(&args(json!({"b": "x", "a": ["p", "q"]})), &mut out).unwrap();
        let mut want = vec![0, 0, 0, 2];
        want.extend([0, 0, 0, 1, b'a', 0x02, 0, 0, 0, 2]);
        want.extend([0, 0, 0, 1, b'p', 0, 0, 0, 1, b'q']);
        want.extend([0, 0, 0, 1, b'b', 0x01, 0, 0, 0, 1, b'x']);
        assert_eq!(out, want);
    }

    #[test]
    fn rejects_non_string_values() {
        for bad in [
            json!({"a": 1}),
            json!({"a": true}),
            json!({"a": null}),
            json!({"a": {"x": "y"}}),
            json!({"a": [1]}),
            json!({"a": [["x"]]}),
        ] {
            let mut out = Vec::new();
            assert_eq!(canon_args(&args(bad), &mut out), Err(ErrorCode::BadRequest));
        }
    }

    #[test]
    fn length_prefix_prevents_ambiguity() {
        // ["ab","c"] must differ from ["a","bc"]
        let mut a = Vec::new();
        let mut b = Vec::new();
        canon_args(&args(json!({"k": ["ab", "c"]})), &mut a).unwrap();
        canon_args(&args(json!({"k": ["a", "bc"]})), &mut b).unwrap();
        assert_ne!(a, b);
        // string vs one-element array differ via the tag
        let mut s = Vec::new();
        let mut arr = Vec::new();
        canon_args(&args(json!({"k": "a"})), &mut s).unwrap();
        canon_args(&args(json!({"k": ["a"]})), &mut arr).unwrap();
        assert_ne!(s, arr);
    }

    #[test]
    fn field_boundaries_do_not_shift() {
        let n = [0u8; 16];
        let e = Map::new();
        let a = request_bytes(1, "ab", "c", 1, &n, "ping", &e).unwrap();
        let b = request_bytes(1, "a", "bc", 1, &n, "ping", &e).unwrap();
        assert_ne!(a, b);
    }

    #[test]
    fn request_bytes_layout() {
        let n: [u8; 16] = core::array::from_fn(|i| i as u8);
        let got = request_bytes(1, "d", "i", 0x0102030405060708, &n, "ping", &Map::new()).unwrap();
        let mut want = Vec::new();
        want.extend([0, 0, 0, 12]);
        want.extend(b"ldp-agent/v1");
        want.extend([0, 0, 0, 1]);
        want.extend([0, 0, 0, 1, b'd']);
        want.extend([0, 0, 0, 1, b'i']);
        want.extend([1, 2, 3, 4, 5, 6, 7, 8]);
        want.extend(n);
        want.extend([0, 0, 0, 4]);
        want.extend(b"ping");
        want.extend([0, 0, 0, 0]);
        assert_eq!(got, want);
    }

    #[test]
    fn event_layout() {
        let got = event_bytes("state", "mute", "1", 5, &[0xee; 16], 9);
        let mut want = Vec::new();
        want.extend([0, 0, 0, 18]);
        want.extend(b"ldp-agent/v1/event");
        want.extend([0xee; 16]);
        want.extend([0, 0, 0, 0, 0, 0, 0, 9]);
        want.extend([0, 0, 0, 5]);
        want.extend(b"state");
        want.extend([0, 0, 0, 4]);
        want.extend(b"mute");
        want.extend([0, 0, 0, 1, b'1']);
        want.extend([0, 0, 0, 0, 0, 0, 0, 5]);
        assert_eq!(got, want);
    }
}
