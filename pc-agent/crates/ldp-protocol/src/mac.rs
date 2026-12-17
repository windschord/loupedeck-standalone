//! HMAC-SHA256 helpers and token encoding.

use crate::TOKEN_BYTES;
use base64::{engine::general_purpose::STANDARD as B64, Engine};
use hmac::{Hmac, KeyInit, Mac};
use sha2::Sha256;

type HmacSha256 = Hmac<Sha256>;

/// Compute HMAC-SHA256(key, msg).
pub fn sign(key: &[u8], msg: &[u8]) -> [u8; 32] {
    let mut m = <HmacSha256 as KeyInit>::new_from_slice(key).expect("HMAC accepts any key length");
    m.update(msg);
    m.finalize().into_bytes().into()
}

/// Constant-time verification of a raw MAC.
pub fn verify(key: &[u8], msg: &[u8], mac: &[u8]) -> bool {
    let mut m = <HmacSha256 as KeyInit>::new_from_slice(key).expect("HMAC accepts any key length");
    m.update(msg);
    m.verify_slice(mac).is_ok()
}

pub fn b64_encode(bytes: &[u8]) -> String {
    B64.encode(bytes)
}

pub fn b64_decode(s: &str) -> Option<Vec<u8>> {
    B64.decode(s).ok()
}

/// Decode a base64 pairing token. Must be exactly 32 bytes.
pub fn decode_token(s: &str) -> Option<[u8; TOKEN_BYTES]> {
    b64_decode(s)?.try_into().ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex(b: &[u8]) -> String {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }

    // RFC 4231 test case 2.
    #[test]
    fn rfc4231_case2() {
        let mac = sign(b"Jefe", b"what do ya want for nothing?");
        assert_eq!(
            hex(&mac),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"
        );
    }

    #[test]
    fn verify_accepts_and_rejects() {
        let mac = sign(b"k", b"m");
        assert!(verify(b"k", b"m", &mac));
        assert!(!verify(b"k2", b"m", &mac));
        assert!(!verify(b"k", b"m2", &mac));
        assert!(!verify(b"k", b"m", &mac[..31]));
        assert!(!verify(b"k", b"m", &[]));
        let mut bad = mac;
        bad[0] ^= 1;
        assert!(!verify(b"k", b"m", &bad));
    }

    #[test]
    fn token_roundtrip() {
        let t = [7u8; 32];
        assert_eq!(decode_token(&b64_encode(&t)), Some(t));
        assert_eq!(decode_token(&b64_encode(&t[..31])), None);
        assert_eq!(decode_token("!!!"), None);
    }
}
