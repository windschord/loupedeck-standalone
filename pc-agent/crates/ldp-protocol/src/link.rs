//! Per-connection state of the agent-to-device direction
//! (`docs/PC_AGENT_PROTOCOL.md` §8.1).
//!
//! Every `state` / `ui` / `ui_chunk` / `ui_clear` message carries a counter
//! `n` (u64, starting at 1, shared by all four kinds) and is MAC'd together
//! with the connection's `cnonce` (the nonce of the device's authenticating
//! `hello` / `pair_confirm`). The receiver accepts only increasing `n`.

use crate::canonical::put_lp;
use crate::NONCE_BYTES;

/// Sender side counter. One per connection.
#[derive(Debug, Clone)]
pub struct AgentLink {
    cnonce: [u8; NONCE_BYTES],
    next: u64,
}

impl AgentLink {
    pub fn new(cnonce: [u8; NONCE_BYTES]) -> Self {
        Self { cnonce, next: 1 }
    }

    pub fn cnonce(&self) -> &[u8; NONCE_BYTES] {
        &self.cnonce
    }

    /// Allocate the next counter value (1, 2, 3, ...).
    pub fn next_n(&mut self) -> u64 {
        let n = self.next;
        self.next += 1;
        n
    }
}

/// `lp(domain) || cnonce || u64be(n)`: the common prefix of every
/// agent-to-device canonical string.
pub(crate) fn prefix(domain: &str, cnonce: &[u8; NONCE_BYTES], n: u64) -> Vec<u8> {
    let mut out = Vec::with_capacity(96);
    put_lp(&mut out, domain.as_bytes());
    out.extend_from_slice(cnonce);
    out.extend_from_slice(&n.to_be_bytes());
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn counter_starts_at_one_and_increases() {
        let mut l = AgentLink::new([9; 16]);
        assert_eq!((l.next_n(), l.next_n(), l.next_n()), (1, 2, 3));
        assert_eq!(l.cnonce(), &[9; 16]);
    }
}
