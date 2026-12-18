//! Pairing key agreement (`docs/PC_AGENT_PROTOCOL.md` §2).
//!
//! The 32-byte token never travels over the wire. Both sides exchange
//! ephemeral X25519 public keys and derive
//!
//! ```text
//! token      = HKDF-SHA256(ikm = shared, salt = code (ASCII),
//!                          info = "ldp-pair-v1" || dev, L = 32)
//! transcript = lp("ldp-pair-v1") || lp(dev) || pk_d || pk_a
//! confirm_agent  = HMAC(token, "confirm-agent"  || transcript)
//! confirm_device = HMAC(token, "confirm-device" || transcript)
//! ```
//!
//! This protects against passive eavesdropping only; an active
//! man-in-the-middle can brute-force the 6-digit code offline (a PAKE would
//! be needed to prevent that). The functions are pure: secret keys are
//! supplied by the caller (the agent and the firmware own the randomness).

use crate::canonical::put_lp;
use crate::error::ErrorCode;
use crate::mac::{b64_decode, sign, verify};
use crate::TOKEN_BYTES;
use hkdf::Hkdf;
use sha2::Sha256;
use x25519_dalek::{x25519, X25519_BASEPOINT_BYTES};

pub const PAIR_LABEL: &str = "ldp-pair-v1";
pub const CONFIRM_AGENT: &[u8] = b"confirm-agent";
pub const CONFIRM_DEVICE: &[u8] = b"confirm-device";
pub const PUBLIC_KEY_BYTES: usize = 32;

/// X25519 public key for a 32-byte secret.
pub fn public_key(secret: &[u8; 32]) -> [u8; 32] {
    x25519(*secret, X25519_BASEPOINT_BYTES)
}

/// Decode a base64 X25519 public key (exactly 32 bytes).
pub fn decode_public_key(s: &str) -> Option<[u8; PUBLIC_KEY_BYTES]> {
    b64_decode(s)?.try_into().ok()
}

/// Result of the key agreement.
#[derive(Clone, PartialEq, Eq)]
pub struct Derived {
    pub token: [u8; TOKEN_BYTES],
    pub transcript: Vec<u8>,
}

impl std::fmt::Debug for Derived {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Derived(..)")
    }
}

pub fn transcript(dev: &str, pk_dev: &[u8; 32], pk_agent: &[u8; 32]) -> Vec<u8> {
    let mut t = Vec::with_capacity(96);
    put_lp(&mut t, PAIR_LABEL.as_bytes());
    put_lp(&mut t, dev.as_bytes());
    t.extend_from_slice(pk_dev);
    t.extend_from_slice(pk_agent);
    t
}

fn derive(
    secret: &[u8; 32],
    peer_pk: &[u8; 32],
    pk_dev: &[u8; 32],
    pk_agent: &[u8; 32],
    code: &str,
    dev: &str,
) -> Result<Derived, ErrorCode> {
    let shared = x25519(*secret, *peer_pk);
    // all-zero output = low-order peer key: no contribution from our secret
    if shared.iter().all(|b| *b == 0) {
        return Err(ErrorCode::BadRequest);
    }
    let mut info = Vec::with_capacity(PAIR_LABEL.len() + dev.len());
    info.extend_from_slice(PAIR_LABEL.as_bytes());
    info.extend_from_slice(dev.as_bytes());
    let hk = Hkdf::<Sha256>::new(Some(code.as_bytes()), &shared);
    let mut token = [0u8; TOKEN_BYTES];
    hk.expand(&info, &mut token)
        .map_err(|_| ErrorCode::Internal)?;
    Ok(Derived {
        token,
        transcript: transcript(dev, pk_dev, pk_agent),
    })
}

/// Agent side: `sk_a` is the agent's ephemeral secret, `pk_d` the device key
/// from `pair`. Returns the agent public key to send back and the derived values.
pub fn agent_derive(
    sk_a: &[u8; 32],
    pk_d: &[u8; 32],
    code: &str,
    dev: &str,
) -> Result<([u8; 32], Derived), ErrorCode> {
    let pk_a = public_key(sk_a);
    let d = derive(sk_a, pk_d, pk_d, &pk_a, code, dev)?;
    Ok((pk_a, d))
}

/// Device side (reference implementation for the firmware host tests).
pub fn device_derive(
    sk_d: &[u8; 32],
    pk_a: &[u8; 32],
    code: &str,
    dev: &str,
) -> Result<([u8; 32], Derived), ErrorCode> {
    let pk_d = public_key(sk_d);
    let d = derive(sk_d, pk_a, &pk_d, pk_a, code, dev)?;
    Ok((pk_d, d))
}

fn confirm_msg(label: &[u8], transcript: &[u8]) -> Vec<u8> {
    let mut m = Vec::with_capacity(label.len() + transcript.len());
    m.extend_from_slice(label);
    m.extend_from_slice(transcript);
    m
}

pub fn confirm_agent(d: &Derived) -> [u8; 32] {
    sign(&d.token, &confirm_msg(CONFIRM_AGENT, &d.transcript))
}

pub fn confirm_device(d: &Derived) -> [u8; 32] {
    sign(&d.token, &confirm_msg(CONFIRM_DEVICE, &d.transcript))
}

/// Constant-time check of the agent's confirmation (device side).
pub fn verify_confirm_agent(d: &Derived, given: &[u8]) -> bool {
    verify(&d.token, &confirm_msg(CONFIRM_AGENT, &d.transcript), given)
}

/// Constant-time check of the device's confirmation (agent side).
pub fn verify_confirm_device(d: &Derived, given: &[u8]) -> bool {
    verify(&d.token, &confirm_msg(CONFIRM_DEVICE, &d.transcript), given)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mac::b64_encode;

    fn hex(b: &[u8]) -> String {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }

    // Values generated independently with Python (`cryptography`, `hmac`);
    // the same vector is in docs/PC_AGENT_PROTOCOL.md §2.2.
    #[test]
    fn test_vector_pairing() {
        let (sk_d, sk_a) = ([0x11u8; 32], [0x22u8; 32]);
        let (pk_a, agent) = agent_derive(&sk_a, &public_key(&sk_d), "123456", "dev-1").unwrap();
        let (pk_d, device) = device_derive(&sk_d, &pk_a, "123456", "dev-1").unwrap();
        assert_eq!(
            b64_encode(&pk_d),
            "e06Qm75//kTEZaIgA31gjuNYl9Me+XLwf3SJLLD3PxM="
        );
        assert_eq!(
            b64_encode(&pk_a),
            "D6poTtKIZ7l/Smot7l34zpdOdrcBjj8iocTPJnhXDyA="
        );
        assert_eq!(agent, device);
        assert_eq!(
            b64_encode(&agent.token),
            "G3LMBFdyLG3p2SaCft3ce+Rf9gDH7jaMmZ2/DCMFjKY="
        );
        assert_eq!(
            hex(&agent.transcript),
            "0000000b6c64702d706169722d7631000000056465762d317b4e909bbe7ffe44c465a220037d608ee35897d31ef972f07f74892cb0f73f130faa684ed28867b97f4a6a2dee5df8ce974e76b7018e3f22a1c4cf2678570f20"
        );
        assert_eq!(
            b64_encode(&confirm_agent(&agent)),
            "ZSVhRRPfvtYGlaYiEvpxlIfsbu50jZaBaeb2JeyXY1c="
        );
        assert_eq!(
            b64_encode(&confirm_device(&device)),
            "BCxSPOGCyJwzKK7w5wxdDbMn6fiJq+frKGN1JvGf478="
        );
        assert!(verify_confirm_agent(&device, &confirm_agent(&agent)));
        assert!(verify_confirm_device(&agent, &confirm_device(&device)));
        // the two confirmations are not interchangeable
        assert!(!verify_confirm_agent(&device, &confirm_device(&device)));
    }

    #[test]
    fn wrong_code_or_dev_changes_everything() {
        let (sk_d, sk_a) = ([0x11u8; 32], [0x22u8; 32]);
        let (pk_a, agent) = agent_derive(&sk_a, &public_key(&sk_d), "123456", "dev-1").unwrap();
        let (_, wrong_code) = device_derive(&sk_d, &pk_a, "123457", "dev-1").unwrap();
        assert_ne!(agent.token, wrong_code.token);
        assert!(!verify_confirm_agent(&wrong_code, &confirm_agent(&agent)));
        let (_, wrong_dev) = device_derive(&sk_d, &pk_a, "123456", "dev-2").unwrap();
        assert_ne!(agent.token, wrong_dev.token);
    }

    #[test]
    fn low_order_public_key_is_rejected() {
        let sk = [0x22u8; 32];
        assert_eq!(
            agent_derive(&sk, &[0u8; 32], "123456", "d").err(),
            Some(ErrorCode::BadRequest)
        );
        let mut one = [0u8; 32];
        one[0] = 1;
        assert!(agent_derive(&sk, &one, "123456", "d").is_err());
    }

    #[test]
    fn public_key_decoding() {
        let pk = public_key(&[3u8; 32]);
        assert_eq!(decode_public_key(&b64_encode(&pk)), Some(pk));
        assert_eq!(decode_public_key(&b64_encode(&pk[..31])), None);
        assert_eq!(decode_public_key("!!"), None);
    }
}
