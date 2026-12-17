//! Agent-to-device display updates (`ui`, `ui_chunk`, `ui_clear`) and the
//! device-side acknowledgement arguments. See `docs/PC_AGENT_PROTOCOL.md` §10.
//!
//! All three messages are signed events like `state`; their canonical bytes
//! are fixed-order, length-prefixed fields (see the `canon_*` functions).
//! [`Reassembler`] is the reference implementation of the device-side
//! receiver and is what the firmware host tests are meant to mirror.

use crate::canonical::put_lp;
use crate::error::ErrorCode;
use crate::mac::{b64_decode, b64_encode, sign, verify};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

pub const UI_DOMAIN: &str = "ldp-agent/v1/ui";
pub const UI_CHUNK_DOMAIN: &str = "ldp-agent/v1/ui_chunk";
pub const UI_CLEAR_DOMAIN: &str = "ldp-agent/v1/ui_clear";

/// Raw bytes per `ui_chunk` (base64 expands this by 4/3; the JSON stays well below 4 KB).
pub const CHUNK_BYTES: usize = 2048;
/// Upper bound of the image payload.
pub const MAX_IMAGE_BYTES: usize = 32 * 1024;
pub const MAX_LABEL_BYTES: usize = 32;
pub const KEY_COUNT: u32 = 12;
pub const KNOB_COUNT: u32 = 6;
/// A transfer that is not completed within this time is dropped by the device.
pub const TRANSFER_TIMEOUT_MS: u64 = 5_000;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum TargetKind {
    Key,
    Knob,
}

impl TargetKind {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Key => "key",
            Self::Knob => "knob",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Target {
    pub kind: TargetKind,
    pub id: u32,
}

impl Target {
    pub fn validate(&self) -> Result<(), ErrorCode> {
        let max = match self.kind {
            TargetKind::Key => KEY_COUNT,
            TargetKind::Knob => KNOB_COUNT,
        };
        if self.id < max {
            Ok(())
        } else {
            Err(ErrorCode::UiBadTarget)
        }
    }

    /// Required image size (width, height): key 90x90, knob (side-screen slot) 60x90.
    pub fn image_size(&self) -> (u32, u32) {
        match self.kind {
            TargetKind::Key => (90, 90),
            TargetKind::Knob => (60, 90),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ImageFormat {
    /// Little-endian RGB565, row-major, no header; `size == w*h*2`.
    Rgb565,
    /// PNG, already resized by the agent to the exact target size.
    Png,
}

impl ImageFormat {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Rgb565 => "rgb565",
            Self::Png => "png",
        }
    }
}

/// Parse `#rrggbb` (case-insensitive).
pub fn parse_color(s: &str) -> Result<[u8; 3], ErrorCode> {
    let h = s.strip_prefix('#').ok_or(ErrorCode::BadRequest)?;
    if h.len() != 6 || !h.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err(ErrorCode::BadRequest);
    }
    let v = u32::from_str_radix(h, 16).map_err(|_| ErrorCode::BadRequest)?;
    Ok([(v >> 16) as u8, (v >> 8) as u8, v as u8])
}

pub fn format_color(c: [u8; 3]) -> String {
    format!("#{:02x}{:02x}{:02x}", c[0], c[1], c[2])
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn unhex32(s: &str) -> Option<[u8; 32]> {
    if s.len() != 64 {
        return None;
    }
    let mut out = [0u8; 32];
    for (i, o) in out.iter_mut().enumerate() {
        *o = u8::from_str_radix(s.get(i * 2..i * 2 + 2)?, 16).ok()?;
    }
    Some(out)
}

/// Image header carried by `ui`; the bytes follow in `ui_chunk` messages.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ImageMeta {
    pub format: ImageFormat,
    pub w: u32,
    pub h: u32,
    /// Total payload bytes.
    pub size: u32,
    /// Lower-case hex SHA-256 of the whole payload.
    pub sha256: String,
}

/// `ui` message: display override for one target.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UiEvent {
    pub event: String, // "ui"
    pub seq: u32,
    pub target: Target,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub label: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub fg: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub bg: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub image: Option<ImageMeta>,
    pub ts: u64,
    pub mac: String,
}

/// `ui_chunk` message: `data` is base64 of at most [`CHUNK_BYTES`] raw bytes.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UiChunkEvent {
    pub event: String, // "ui_chunk"
    pub seq: u32,
    pub offset: u32,
    pub data: String,
    pub last: bool,
    pub ts: u64,
    pub mac: String,
}

/// `ui_clear` message: drop the override of one target immediately.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UiClearEvent {
    pub event: String, // "ui_clear"
    pub target: Target,
    pub ts: u64,
    pub mac: String,
}

fn opt_lp(out: &mut Vec<u8>, v: &Option<String>) {
    match v {
        Some(s) => {
            out.push(1);
            put_lp(out, s.as_bytes());
        }
        None => out.push(0),
    }
}

fn opt_color(out: &mut Vec<u8>, v: &Option<String>) -> Result<(), ErrorCode> {
    match v {
        Some(s) => {
            out.push(1);
            out.extend_from_slice(&parse_color(s)?);
        }
        None => out.push(0),
    }
    Ok(())
}

fn put_target(out: &mut Vec<u8>, t: &Target) {
    put_lp(out, t.kind.as_str().as_bytes());
    out.extend_from_slice(&t.id.to_be_bytes());
}

/// ```text
/// canon_ui = lp("ldp-agent/v1/ui") || u64be(ts) || u32be(seq)
///          || lp(kind) || u32be(id)
///          || opt(label) || optcolor(fg) || optcolor(bg)
///          || image
/// opt(label)   = 0x00 | 0x01 || lp(label)
/// optcolor(c)  = 0x00 | 0x01 || r || g || b
/// image        = 0x00 | 0x01 || lp(format) || u32be(w) || u32be(h)
///                      || u32be(size) || sha256 (32 raw bytes)
/// ```
pub fn canon_ui(e: &UiEvent) -> Result<Vec<u8>, ErrorCode> {
    let mut out = Vec::with_capacity(96);
    put_lp(&mut out, UI_DOMAIN.as_bytes());
    out.extend_from_slice(&e.ts.to_be_bytes());
    out.extend_from_slice(&e.seq.to_be_bytes());
    put_target(&mut out, &e.target);
    opt_lp(&mut out, &e.label);
    opt_color(&mut out, &e.fg)?;
    opt_color(&mut out, &e.bg)?;
    match &e.image {
        Some(i) => {
            out.push(1);
            put_lp(&mut out, i.format.as_str().as_bytes());
            out.extend_from_slice(&i.w.to_be_bytes());
            out.extend_from_slice(&i.h.to_be_bytes());
            out.extend_from_slice(&i.size.to_be_bytes());
            out.extend_from_slice(&unhex32(&i.sha256).ok_or(ErrorCode::BadRequest)?);
        }
        None => out.push(0),
    }
    Ok(out)
}

/// `canon_ui_chunk = lp("ldp-agent/v1/ui_chunk") || u64be(ts) || u32be(seq)
///                 || u32be(offset) || lp(raw data bytes) || last (0x00|0x01)`
pub fn canon_chunk(e: &UiChunkEvent) -> Result<Vec<u8>, ErrorCode> {
    let data = b64_decode(&e.data).ok_or(ErrorCode::BadRequest)?;
    let mut out = Vec::with_capacity(data.len() + 48);
    put_lp(&mut out, UI_CHUNK_DOMAIN.as_bytes());
    out.extend_from_slice(&e.ts.to_be_bytes());
    out.extend_from_slice(&e.seq.to_be_bytes());
    out.extend_from_slice(&e.offset.to_be_bytes());
    put_lp(&mut out, &data);
    out.push(e.last as u8);
    Ok(out)
}

/// `canon_ui_clear = lp("ldp-agent/v1/ui_clear") || u64be(ts) || lp(kind) || u32be(id)`
pub fn canon_clear(e: &UiClearEvent) -> Vec<u8> {
    let mut out = Vec::with_capacity(48);
    put_lp(&mut out, UI_CLEAR_DOMAIN.as_bytes());
    out.extend_from_slice(&e.ts.to_be_bytes());
    put_target(&mut out, &e.target);
    out
}

impl UiEvent {
    pub fn verify(&self, token: &[u8]) -> bool {
        match (canon_ui(self), b64_decode(&self.mac)) {
            (Ok(b), Some(m)) => verify(token, &b, &m),
            _ => false,
        }
    }
}

impl UiChunkEvent {
    pub fn verify(&self, token: &[u8]) -> bool {
        match (canon_chunk(self), b64_decode(&self.mac)) {
            (Ok(b), Some(m)) => verify(token, &b, &m),
            _ => false,
        }
    }
}

impl UiClearEvent {
    pub fn new(target: Target, ts: u64, token: &[u8]) -> Self {
        let mut e = Self {
            event: "ui_clear".into(),
            target,
            ts,
            mac: String::new(),
        };
        e.mac = b64_encode(&sign(token, &canon_clear(&e)));
        e
    }

    pub fn verify(&self, token: &[u8]) -> bool {
        b64_decode(&self.mac).is_some_and(|m| verify(token, &canon_clear(self), &m))
    }
}

/// Image payload to send.
pub struct ImagePayload<'a> {
    pub format: ImageFormat,
    pub w: u32,
    pub h: u32,
    pub bytes: &'a [u8],
}

/// What to show. All fields are optional; unset fields keep the configured look.
#[derive(Default)]
pub struct UiSpec<'a> {
    pub label: Option<&'a str>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image: Option<ImagePayload<'a>>,
}

fn validate_label(l: &str) -> Result<(), ErrorCode> {
    if l.len() > MAX_LABEL_BYTES || l.chars().any(char::is_control) {
        Err(ErrorCode::BadRequest)
    } else {
        Ok(())
    }
}

fn validate_image_meta(t: &Target, i: &ImageMeta) -> Result<(), ErrorCode> {
    if i.size == 0 || i.size as usize > MAX_IMAGE_BYTES {
        return Err(ErrorCode::UiTooLarge);
    }
    if (i.w, i.h) != t.image_size() {
        return Err(ErrorCode::UiBadImage);
    }
    if i.format == ImageFormat::Rgb565 && i.size != i.w * i.h * 2 {
        return Err(ErrorCode::UiBadImage);
    }
    if unhex32(&i.sha256).is_none() {
        return Err(ErrorCode::UiBadImage);
    }
    Ok(())
}

/// Build the signed JSON messages (`ui` followed by zero or more `ui_chunk`).
/// Validation errors use the same codes the device would answer with.
pub fn build_messages(
    seq: u32,
    target: Target,
    spec: &UiSpec,
    ts: u64,
    token: &[u8],
) -> Result<Vec<String>, ErrorCode> {
    target.validate()?;
    if let Some(l) = spec.label {
        validate_label(l)?;
    }
    let image = match &spec.image {
        Some(p) => {
            let m = ImageMeta {
                format: p.format,
                w: p.w,
                h: p.h,
                size: u32::try_from(p.bytes.len()).map_err(|_| ErrorCode::UiTooLarge)?,
                sha256: hex(&Sha256::digest(p.bytes)),
            };
            validate_image_meta(&target, &m)?;
            Some(m)
        }
        None => None,
    };
    let mut head = UiEvent {
        event: "ui".into(),
        seq,
        target,
        label: spec.label.map(str::to_owned),
        fg: spec.fg.map(format_color),
        bg: spec.bg.map(format_color),
        image,
        ts,
        mac: String::new(),
    };
    head.mac = b64_encode(&sign(token, &canon_ui(&head)?));
    let mut out = vec![serde_json::to_string(&head).map_err(|_| ErrorCode::Internal)?];
    if let Some(p) = &spec.image {
        let n = p.bytes.chunks(CHUNK_BYTES).count();
        for (i, c) in p.bytes.chunks(CHUNK_BYTES).enumerate() {
            let mut ch = UiChunkEvent {
                event: "ui_chunk".into(),
                seq,
                offset: (i * CHUNK_BYTES) as u32,
                data: b64_encode(c),
                last: i + 1 == n,
                ts,
                mac: String::new(),
            };
            ch.mac = b64_encode(&sign(token, &canon_chunk(&ch)?));
            let json = serde_json::to_string(&ch).map_err(|_| ErrorCode::Internal)?;
            debug_assert!(json.len() <= crate::MAX_MESSAGE_BYTES);
            out.push(json);
        }
    }
    Ok(out)
}

/// A fully received and verified display update.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct UiUpdate {
    pub seq: u32,
    pub target: Target,
    pub label: Option<String>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image: Option<(ImageFormat, u32, u32, Vec<u8>)>,
}

struct Pending {
    head: UiEvent,
    meta: ImageMeta,
    buf: Vec<u8>,
    started_ms: u64,
}

/// Device-side receiver (reference implementation). One pending transfer per
/// target; a new `ui` for the same target replaces it.
#[derive(Default)]
pub struct Reassembler {
    pending: Vec<Pending>,
}

impl Reassembler {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn has_pending(&self) -> bool {
        !self.pending.is_empty()
    }

    /// Drop everything (call when the connection is lost).
    pub fn reset(&mut self) {
        self.pending.clear();
    }

    fn expire(&mut self, now_ms: u64) {
        self.pending
            .retain(|p| now_ms.saturating_sub(p.started_ms) <= TRANSFER_TIMEOUT_MS);
    }

    /// Returns `Some(update)` when the message completes an update (text-only
    /// `ui`), `None` when chunks are still expected.
    pub fn accept_ui(
        &mut self,
        e: UiEvent,
        token: &[u8],
        now_ms: u64,
    ) -> Result<Option<UiUpdate>, ErrorCode> {
        self.expire(now_ms);
        if e.event != "ui" || !e.verify(token) {
            return Err(ErrorCode::Unauthenticated);
        }
        crate::replay::check_timestamp(e.ts, now_ms)?;
        e.target.validate()?;
        if let Some(l) = &e.label {
            validate_label(l)?;
        }
        let fg = e.fg.as_deref().map(parse_color).transpose()?;
        let bg = e.bg.as_deref().map(parse_color).transpose()?;
        self.pending.retain(|p| p.head.target != e.target);
        match e.image.clone() {
            None => Ok(Some(UiUpdate {
                seq: e.seq,
                target: e.target,
                label: e.label,
                fg,
                bg,
                image: None,
            })),
            Some(meta) => {
                validate_image_meta(&e.target, &meta)?;
                self.pending.push(Pending {
                    head: e,
                    meta,
                    buf: Vec::new(),
                    started_ms: now_ms,
                });
                Ok(None)
            }
        }
    }

    pub fn accept_chunk(
        &mut self,
        c: UiChunkEvent,
        token: &[u8],
        now_ms: u64,
    ) -> Result<Option<UiUpdate>, ErrorCode> {
        self.expire(now_ms);
        if c.event != "ui_chunk" || !c.verify(token) {
            return Err(ErrorCode::Unauthenticated);
        }
        let idx = self
            .pending
            .iter()
            .position(|p| p.head.seq == c.seq)
            .ok_or(ErrorCode::UiSeq)?;
        let data = b64_decode(&c.data).ok_or(ErrorCode::BadRequest)?;
        let fail = |s: &mut Self, code| {
            s.pending.remove(idx);
            Err(code)
        };
        let p = &mut self.pending[idx];
        if data.is_empty() || data.len() > CHUNK_BYTES || c.offset as usize != p.buf.len() {
            return fail(self, ErrorCode::UiSeq);
        }
        if p.buf.len() + data.len() > p.meta.size as usize {
            return fail(self, ErrorCode::UiTooLarge);
        }
        p.buf.extend_from_slice(&data);
        let complete = p.buf.len() == p.meta.size as usize;
        if c.last != complete {
            return fail(self, ErrorCode::UiSeq);
        }
        if !complete {
            return Ok(None);
        }
        let p = self.pending.remove(idx);
        if hex(&Sha256::digest(&p.buf)) != p.meta.sha256 {
            return Err(ErrorCode::UiHash);
        }
        let fg = p.head.fg.as_deref().map(parse_color).transpose()?;
        let bg = p.head.bg.as_deref().map(parse_color).transpose()?;
        Ok(Some(UiUpdate {
            seq: p.head.seq,
            target: p.head.target,
            label: p.head.label,
            fg,
            bg,
            image: Some((p.meta.format, p.meta.w, p.meta.h, p.buf)),
        }))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const TOKEN: [u8; 32] = [7; 32];
    const NOW: u64 = 1_800_000_000_000;
    const KEY3: Target = Target {
        kind: TargetKind::Key,
        id: 3,
    };

    fn rgb565(n: usize) -> Vec<u8> {
        (0..n).map(|i| (i * 31 % 251) as u8).collect()
    }

    fn feed(r: &mut Reassembler, msgs: &[String], now: u64) -> Result<Option<UiUpdate>, ErrorCode> {
        let mut last = Ok(None);
        for m in msgs {
            let v: serde_json::Value = serde_json::from_str(m).unwrap();
            last = if v["event"] == "ui" {
                r.accept_ui(serde_json::from_str(m).unwrap(), &TOKEN, now)
            } else {
                r.accept_chunk(serde_json::from_str(m).unwrap(), &TOKEN, now)
            };
            last.as_ref().map_err(|e| *e)?;
        }
        last
    }

    #[test]
    fn text_only_update() {
        let spec = UiSpec {
            label: Some("MUTED"),
            fg: Some([255, 255, 255]),
            bg: Some([0xcc, 0, 0]),
            image: None,
        };
        let msgs = build_messages(1, KEY3, &spec, NOW, &TOKEN).unwrap();
        assert_eq!(msgs.len(), 1);
        let u = feed(&mut Reassembler::new(), &msgs, NOW).unwrap().unwrap();
        assert_eq!(u.label.as_deref(), Some("MUTED"));
        assert_eq!(u.bg, Some([0xcc, 0, 0]));
        assert!(u.image.is_none());
    }

    #[test]
    fn chunked_image_roundtrip_and_sizes() {
        let bytes = rgb565(90 * 90 * 2);
        let spec = UiSpec {
            image: Some(ImagePayload {
                format: ImageFormat::Rgb565,
                w: 90,
                h: 90,
                bytes: &bytes,
            }),
            ..Default::default()
        };
        let msgs = build_messages(9, KEY3, &spec, NOW, &TOKEN).unwrap();
        assert_eq!(msgs.len(), 1 + bytes.len().div_ceil(CHUNK_BYTES));
        assert!(msgs.iter().all(|m| m.len() <= crate::MAX_MESSAGE_BYTES));
        let mut r = Reassembler::new();
        let u = feed(&mut r, &msgs, NOW).unwrap().unwrap();
        assert_eq!(u.image.unwrap().3, bytes);
        assert!(!r.has_pending());
    }

    #[test]
    fn knob_slot_size_is_60x90() {
        let t = Target {
            kind: TargetKind::Knob,
            id: 5,
        };
        let bytes = rgb565(60 * 90 * 2);
        let mk = |w, h| {
            build_messages(
                1,
                t,
                &UiSpec {
                    image: Some(ImagePayload {
                        format: ImageFormat::Rgb565,
                        w,
                        h,
                        bytes: &bytes,
                    }),
                    ..Default::default()
                },
                NOW,
                &TOKEN,
            )
        };
        assert!(mk(60, 90).is_ok());
        assert_eq!(mk(90, 90).err(), Some(ErrorCode::UiBadImage));
    }

    #[test]
    fn rejects_bad_inputs() {
        let ok = |t: Target, s: &UiSpec| build_messages(1, t, s, NOW, &TOKEN);
        let big = vec![0u8; MAX_IMAGE_BYTES + 1];
        let png = |b: &'static [u8]| UiSpec {
            image: Some(ImagePayload {
                format: ImageFormat::Png,
                w: 90,
                h: 90,
                bytes: b,
            }),
            ..Default::default()
        };
        assert_eq!(
            ok(
                Target {
                    kind: TargetKind::Key,
                    id: 12
                },
                &UiSpec::default()
            )
            .err(),
            Some(ErrorCode::UiBadTarget)
        );
        assert_eq!(
            ok(
                Target {
                    kind: TargetKind::Knob,
                    id: 6
                },
                &UiSpec::default()
            )
            .err(),
            Some(ErrorCode::UiBadTarget)
        );
        assert_eq!(
            ok(
                KEY3,
                &UiSpec {
                    label: Some("a\nb"),
                    ..Default::default()
                }
            )
            .err(),
            Some(ErrorCode::BadRequest)
        );
        assert_eq!(
            ok(
                KEY3,
                &UiSpec {
                    label: Some(&"x".repeat(33)),
                    ..Default::default()
                }
            )
            .err(),
            Some(ErrorCode::BadRequest)
        );
        let spec = UiSpec {
            image: Some(ImagePayload {
                format: ImageFormat::Png,
                w: 90,
                h: 90,
                bytes: &big,
            }),
            ..Default::default()
        };
        assert_eq!(ok(KEY3, &spec).err(), Some(ErrorCode::UiTooLarge));
        assert_eq!(ok(KEY3, &png(b"")).err(), Some(ErrorCode::UiTooLarge));
        // rgb565 with wrong byte count
        let short = rgb565(100);
        let spec = UiSpec {
            image: Some(ImagePayload {
                format: ImageFormat::Rgb565,
                w: 90,
                h: 90,
                bytes: &short,
            }),
            ..Default::default()
        };
        assert_eq!(ok(KEY3, &spec).err(), Some(ErrorCode::UiBadImage));
    }

    fn image_msgs() -> Vec<String> {
        let bytes = rgb565(90 * 90 * 2);
        build_messages(
            4,
            KEY3,
            &UiSpec {
                image: Some(ImagePayload {
                    format: ImageFormat::Rgb565,
                    w: 90,
                    h: 90,
                    bytes: &bytes,
                }),
                ..Default::default()
            },
            NOW,
            &TOKEN,
        )
        .unwrap()
    }

    #[test]
    fn wrong_token_stale_and_tamper_are_rejected() {
        let msgs = image_msgs();
        let e: UiEvent = serde_json::from_str(&msgs[0]).unwrap();
        assert_eq!(
            Reassembler::new().accept_ui(e.clone(), &[8; 32], NOW).err(),
            Some(ErrorCode::Unauthenticated)
        );
        assert_eq!(
            Reassembler::new()
                .accept_ui(e.clone(), &TOKEN, NOW + 40_000)
                .err(),
            Some(ErrorCode::StaleTimestamp)
        );
        let mut t = e;
        t.label = Some("evil".into());
        assert_eq!(
            Reassembler::new().accept_ui(t, &TOKEN, NOW).err(),
            Some(ErrorCode::Unauthenticated)
        );
        // tampered chunk data
        let mut r = Reassembler::new();
        r.accept_ui(serde_json::from_str(&msgs[0]).unwrap(), &TOKEN, NOW)
            .unwrap();
        let mut c: UiChunkEvent = serde_json::from_str(&msgs[1]).unwrap();
        c.data = b64_encode(&[1, 2, 3]);
        assert_eq!(
            r.accept_chunk(c, &TOKEN, NOW).err(),
            Some(ErrorCode::Unauthenticated)
        );
    }

    #[test]
    fn out_of_order_missing_and_timeout() {
        let msgs = image_msgs();
        // skipping chunk 1
        let mut r = Reassembler::new();
        r.accept_ui(serde_json::from_str(&msgs[0]).unwrap(), &TOKEN, NOW)
            .unwrap();
        let c2: UiChunkEvent = serde_json::from_str(&msgs[2]).unwrap();
        assert_eq!(
            r.accept_chunk(c2, &TOKEN, NOW).err(),
            Some(ErrorCode::UiSeq)
        );
        assert!(!r.has_pending());
        // chunk without header
        let c1: UiChunkEvent = serde_json::from_str(&msgs[1]).unwrap();
        assert_eq!(
            r.accept_chunk(c1.clone(), &TOKEN, NOW).err(),
            Some(ErrorCode::UiSeq)
        );
        // timeout drops the transfer
        r.accept_ui(serde_json::from_str(&msgs[0]).unwrap(), &TOKEN, NOW)
            .unwrap();
        assert_eq!(
            r.accept_chunk(c1, &TOKEN, NOW + TRANSFER_TIMEOUT_MS + 1)
                .err(),
            Some(ErrorCode::UiSeq)
        );
        // reset on disconnect
        r.accept_ui(serde_json::from_str(&msgs[0]).unwrap(), &TOKEN, NOW)
            .unwrap();
        r.reset();
        assert!(!r.has_pending());
    }

    #[test]
    fn hash_mismatch_is_detected() {
        // Correctly signed chunks whose content does not match the announced hash.
        let mut bytes = rgb565(90 * 90 * 2);
        let msgs = image_msgs();
        bytes[0] ^= 0xff;
        let mut head: UiEvent = serde_json::from_str(&msgs[0]).unwrap();
        // header from the genuine image, chunks from the modified one
        head.mac = b64_encode(&sign(&TOKEN, &canon_ui(&head).unwrap()));
        let fake = build_messages(
            4,
            KEY3,
            &UiSpec {
                image: Some(ImagePayload {
                    format: ImageFormat::Rgb565,
                    w: 90,
                    h: 90,
                    bytes: &bytes,
                }),
                ..Default::default()
            },
            NOW,
            &TOKEN,
        )
        .unwrap();
        let mut r = Reassembler::new();
        r.accept_ui(head, &TOKEN, NOW).unwrap();
        let mut res = Ok(None);
        for m in &fake[1..] {
            res = r.accept_chunk(serde_json::from_str(m).unwrap(), &TOKEN, NOW);
        }
        assert_eq!(res.err(), Some(ErrorCode::UiHash));
    }

    #[test]
    fn new_ui_replaces_pending_transfer_for_same_target() {
        let msgs = image_msgs();
        let mut r = Reassembler::new();
        r.accept_ui(serde_json::from_str(&msgs[0]).unwrap(), &TOKEN, NOW)
            .unwrap();
        let text = build_messages(
            5,
            KEY3,
            &UiSpec {
                label: Some("x"),
                ..Default::default()
            },
            NOW,
            &TOKEN,
        )
        .unwrap();
        assert!(r
            .accept_ui(serde_json::from_str(&text[0]).unwrap(), &TOKEN, NOW)
            .unwrap()
            .is_some());
        assert!(!r.has_pending());
    }

    #[test]
    fn clear_sign_verify() {
        let c = UiClearEvent::new(KEY3, NOW, &TOKEN);
        assert!(c.verify(&TOKEN) && !c.verify(&[0; 32]));
        let mut t = c;
        t.target.id = 4;
        assert!(!t.verify(&TOKEN));
    }

    #[test]
    fn colors() {
        assert_eq!(parse_color("#CC0000"), Ok([0xcc, 0, 0]));
        assert!(
            parse_color("cc0000").is_err()
                && parse_color("#cc00").is_err()
                && parse_color("#gg0000").is_err()
        );
        assert_eq!(format_color([1, 2, 255]), "#0102ff");
    }

    // Test vector (also in docs/PC_AGENT_PROTOCOL.md).
    #[test]
    fn test_vector_ui_header() {
        let token =
            crate::mac::decode_token("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=").unwrap();
        let msgs = build_messages(
            1,
            KEY3,
            &UiSpec {
                label: Some("MUTED"),
                fg: Some([0xff, 0xff, 0xff]),
                bg: Some([0xcc, 0, 0]),
                image: None,
            },
            1_700_000_000_000,
            &token,
        )
        .unwrap();
        let e: UiEvent = serde_json::from_str(&msgs[0]).unwrap();
        assert_eq!(hex(&canon_ui(&e).unwrap()), VECTOR_CANON_HEX);
        assert_eq!(e.mac, VECTOR_MAC_B64);
    }

    const VECTOR_CANON_HEX: &str = "0000000f6c64702d6167656e742f76312f75690000018bcfe5680000000001000000036b65790000000301000000054d5554454401ffffff01cc000000";
    const VECTOR_MAC_B64: &str = "8AHzymNirEnYXprmQU7dhArxMjutzmCY780L0FQzGBA=";
}
