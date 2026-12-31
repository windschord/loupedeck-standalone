//! Loupedeck PC agent wire protocol.
//!
//! This crate is a pure library (no I/O, no clock access, no randomness) so
//! that it can be unit tested exhaustively and later reused by the firmware
//! host tests. See `docs/PC_AGENT_PROTOCOL.md` for the normative description.

pub mod canonical;
pub mod command;
pub mod envelope;
pub mod error;
pub mod link;
pub mod mac;
pub mod pair;
pub mod replay;
pub mod ui;

pub use command::{Command, MediaAction};
pub use envelope::{valid_ident, Envelope, Event, Response};
pub use error::ErrorCode;
pub use link::AgentLink;

/// Protocol version carried in `v`.
pub const PROTOCOL_VERSION: u32 = 1;
/// Maximum accepted size of one WebSocket text message, in bytes.
pub const MAX_MESSAGE_BYTES: usize = 4096;
/// Maximum accepted |ts - now| in milliseconds.
pub const MAX_SKEW_MS: u64 = 30_000;
/// How long a nonce is remembered, in milliseconds.
pub const NONCE_WINDOW_MS: u64 = 60_000;
/// Default TCP port of the agent.
pub const DEFAULT_PORT: u16 = 47800;
/// mDNS service type.
pub const SERVICE_TYPE: &str = "_ldpagent._tcp.local.";
/// Token length in bytes (before base64).
pub const TOKEN_BYTES: usize = 32;
/// Nonce length in bytes (before base64).
pub const NONCE_BYTES: usize = 16;
