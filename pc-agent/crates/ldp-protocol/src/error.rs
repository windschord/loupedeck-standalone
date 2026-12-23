use serde::{Deserialize, Serialize};

/// Error codes returned in `Response.err`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "SCREAMING_SNAKE_CASE")]
pub enum ErrorCode {
    /// Malformed JSON, missing/unknown field, bad argument.
    BadRequest,
    /// `v` is not supported.
    UnsupportedVersion,
    /// Unknown device or MAC mismatch (never says which).
    Unauthenticated,
    /// |ts - now| exceeds the allowed skew.
    StaleTimestamp,
    /// Nonce was already seen inside the replay window.
    Replay,
    /// Too many messages (or replay cache full).
    RateLimited,
    /// Message larger than 4096 bytes.
    MsgTooLarge,
    /// Unknown `cmd`.
    UnknownCmd,
    /// Target not in the allowlist.
    Forbidden,
    /// `run` id is not defined in the agent config.
    NotFound,
    /// Pairing code wrong or expired.
    PairRejected,
    /// Pairing is locked after too many wrong codes.
    PairLocked,
    /// The OS input backend failed.
    InputFailed,
    /// The backend does not support the operation on this platform.
    Unsupported,
    /// Unexpected agent-side failure.
    Internal,
    UiBadTarget,
    UiBadImage,
    UiTooLarge,
    UiSeq,
    UiHash,
}

impl ErrorCode {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::BadRequest => "BAD_REQUEST",
            Self::UnsupportedVersion => "UNSUPPORTED_VERSION",
            Self::Unauthenticated => "UNAUTHENTICATED",
            Self::StaleTimestamp => "STALE_TIMESTAMP",
            Self::Replay => "REPLAY",
            Self::RateLimited => "RATE_LIMITED",
            Self::MsgTooLarge => "MSG_TOO_LARGE",
            Self::UnknownCmd => "UNKNOWN_CMD",
            Self::Forbidden => "FORBIDDEN",
            Self::NotFound => "NOT_FOUND",
            Self::PairRejected => "PAIR_REJECTED",
            Self::PairLocked => "PAIR_LOCKED",
            Self::InputFailed => "INPUT_FAILED",
            Self::Unsupported => "UNSUPPORTED",
            Self::Internal => "INTERNAL",
            Self::UiBadTarget => "UI_BAD_TARGET",
            Self::UiBadImage => "UI_BAD_IMAGE",
            Self::UiTooLarge => "UI_TOO_LARGE",
            Self::UiSeq => "UI_SEQ",
            Self::UiHash => "UI_HASH",
        }
    }
}

impl std::fmt::Display for ErrorCode {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.as_str())
    }
}

impl std::error::Error for ErrorCode {}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn serde_matches_as_str() {
        let all = [
            ErrorCode::BadRequest,
            ErrorCode::UnsupportedVersion,
            ErrorCode::Unauthenticated,
            ErrorCode::StaleTimestamp,
            ErrorCode::Replay,
            ErrorCode::RateLimited,
            ErrorCode::MsgTooLarge,
            ErrorCode::UnknownCmd,
            ErrorCode::Forbidden,
            ErrorCode::NotFound,
            ErrorCode::PairRejected,
            ErrorCode::PairLocked,
            ErrorCode::InputFailed,
            ErrorCode::Unsupported,
            ErrorCode::Internal,
            ErrorCode::UiBadTarget,
            ErrorCode::UiBadImage,
            ErrorCode::UiTooLarge,
            ErrorCode::UiSeq,
            ErrorCode::UiHash,
        ];
        for c in all {
            let j = serde_json::to_string(&c).unwrap();
            assert_eq!(j, format!("\"{}\"", c.as_str()));
            let back: ErrorCode = serde_json::from_str(&j).unwrap();
            assert_eq!(back, c);
        }
    }
}
