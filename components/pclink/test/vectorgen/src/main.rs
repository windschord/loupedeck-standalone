//! Deterministic interop vectors for the firmware host tests (see Cargo.toml).
//! Output format: one record per line, TAB separated; JSON never contains a raw TAB.
//!
//!   TOKEN  <b64>
//!   NOW    <unix ms>
//!   REQ    <name> <dev> <id> <ts> <nonce_b64> <cmd> <args json> <canonical hex> <mac b64> <envelope json>
//!   MSG    <group> <agent->device JSON line, in send order>
//!   IMG    <group> <hex of the full image payload the group transfers>
//!   RESP   <name> <JSON line>

use ldp_protocol::envelope::{Envelope, Event};
use ldp_protocol::mac::{b64_encode, decode_token};
use ldp_protocol::ui::{
    build_messages, ImageFormat, ImagePayload, Target, TargetKind, UiClearEvent, UiSpec,
};
use serde_json::{json, Value};

const TOKEN_B64: &str = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=";
const NOW: u64 = 1_800_000_000_000;

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn req(token: &[u8], name: &str, dev: &str, id: &str, nonce: u8, cmd: &str, args: Value) {
    let mut e = Envelope {
        v: 1,
        dev: dev.into(),
        id: id.into(),
        ts: NOW,
        nonce: b64_encode(&[nonce; 16]),
        cmd: cmd.into(),
        args: args.as_object().cloned().unwrap_or_default(),
        mac: None,
    };
    let canon = e.canonical_bytes().unwrap();
    e.sign(token).unwrap();
    println!(
        "REQ\t{name}\t{dev}\t{id}\t{NOW}\t{}\t{cmd}\t{}\t{}\t{}\t{}",
        e.nonce,
        serde_json::to_string(&e.args).unwrap(),
        hex(&canon),
        e.mac.clone().unwrap(),
        serde_json::to_string(&e).unwrap()
    );
}

fn rgb565(n: usize, salt: usize) -> Vec<u8> {
    (0..n).map(|i| ((i * 31 + salt) % 251) as u8).collect()
}

fn group(token: &[u8], name: &str, seq: u32, t: Target, spec: &UiSpec, ts: u64) {
    for m in build_messages(seq, t, spec, ts, token).unwrap() {
        println!("MSG\t{name}\t{m}");
    }
    if let Some(i) = &spec.image {
        println!("IMG\t{name}\t{}", hex(i.bytes));
    }
}

/// `ldp-vectorgen verify < dump.txt`: every line is a message the firmware built and signed (PLINK_DUMP=... in the
/// host test); it must parse and verify with the reference implementation (envelope, MAC; not replay / clock).
fn verify() {
    use std::io::BufRead;
    let token = decode_token(TOKEN_B64).unwrap();
    let mut n = 0;
    for line in std::io::stdin().lock().lines() {
        let line = line.unwrap();
        let e = Envelope::parse(&line).unwrap_or_else(|c| panic!("reference rejects {line}: {c:?}"));
        e.verify(&token).unwrap_or_else(|c| panic!("reference MAC check failed for {line}: {c:?}"));
        ldp_protocol::Command::parse(&e.cmd, &e.args).unwrap_or_else(|c| panic!("reference command parse failed for {line}: {c:?}"));
        n += 1;
    }
    eprintln!("reference accepted {n} device messages");
}

fn main() {
    if std::env::args().nth(1).as_deref() == Some("verify") {
        return verify();
    }
    let token = decode_token(TOKEN_B64).unwrap();
    println!("TOKEN\t{TOKEN_B64}");
    println!("NOW\t{NOW}");

    req(&token, "hotkey", "dev-1", "msg-1", 0xAB, "hotkey", json!({"keys":["ctrl","shift","m"]}));
    req(&token, "ping", "ld-0123456789ab", "p-1", 0x01, "ping", json!({}));
    req(&token, "media", "ld-0123456789ab", "m-2", 0x02, "media", json!({"action":"mute"}));
    req(&token, "run", "ld-0123456789ab", "r-3", 0x03, "run", json!({"id":"lock.screen_1"}));
    req(&token, "launch", "ld-0123456789ab", "l-4", 0x04, "launch", json!({"target":"https://example.com/a?b=c&d=\"e\""}));
    req(
        &token,
        "text_escapes",
        "ld-0123456789ab",
        "t-5",
        0x05,
        "text",
        json!({"s":"quote\" back\\ tab\t nl\n ctl\u{1} uni \u{3042}\u{1F600} end"}),
    );
    req(&token, "ack_ok", "ld-0123456789ab", "a-6", 0x06, "ui_ack", json!({"seq":"4294967295","ok":"1"}));
    req(&token, "ack_err", "ld-0123456789ab", "a-7", 0x07, "ui_ack", json!({"seq":"9","ok":"0","err":"UI_HASH"}));
    // unsigned pair request: the canonical bytes are still printed, the mac is the one for the vector token (unused)
    req(&token, "pair", "ld-0123456789ab", "pair-1", 0x08, "pair", json!({"code":"123456","name":"Loupedeck"}));

    // state events
    for (k, v) in [("mute", "1"), ("mute", "0"), ("other", "x y")] {
        let ev = Event::state(k, v, NOW, &token);
        println!("MSG\tstate_{k}_{v}\t{}", serde_json::to_string(&ev).unwrap());
    }

    let key3 = Target { kind: TargetKind::Key, id: 3 };
    let knob5 = Target { kind: TargetKind::Knob, id: 5 };

    group(
        &token,
        "ui_text",
        1,
        key3,
        &UiSpec { label: Some("MUTED"), fg: Some([255, 255, 255]), bg: Some([0xcc, 0, 0]), image: None },
        NOW,
    );
    group(
        &token,
        "ui_label_only",
        2,
        Target { kind: TargetKind::Key, id: 0 },
        &UiSpec { label: Some("\u{3042}\u{3044} \"q\""), ..Default::default() },
        NOW,
    );
    let key_img = rgb565(90 * 90 * 2, 7);
    group(
        &token,
        "ui_key_image",
        3,
        key3,
        &UiSpec {
            label: Some("IMG"),
            bg: Some([0, 0, 0x80]),
            image: Some(ImagePayload { format: ImageFormat::Rgb565, w: 90, h: 90, bytes: &key_img }),
            ..Default::default()
        },
        NOW,
    );
    let knob_img = rgb565(60 * 90 * 2, 11);
    group(
        &token,
        "ui_knob_image",
        4,
        knob5,
        &UiSpec {
            image: Some(ImagePayload { format: ImageFormat::Rgb565, w: 60, h: 90, bytes: &knob_img }),
            ..Default::default()
        },
        NOW,
    );
    // single-chunk image (exactly one chunk would need <= 2048 bytes, but sizes are fixed by the target: the
    // smallest legal payload is 10800 bytes); a png declaration is built to exercise the "unsupported format" path
    let png = vec![0x89, b'P', b'N', b'G', 1, 2, 3, 4];
    group(
        &token,
        "ui_png",
        5,
        key3,
        &UiSpec {
            image: Some(ImagePayload { format: ImageFormat::Png, w: 90, h: 90, bytes: &png }),
            ..Default::default()
        },
        NOW,
    );
    let c = UiClearEvent::new(key3, NOW, &token);
    println!("MSG\tui_clear_key3\t{}", serde_json::to_string(&c).unwrap());
    let c = UiClearEvent::new(knob5, NOW, &token);
    println!("MSG\tui_clear_knob5\t{}", serde_json::to_string(&c).unwrap());
    // targets outside the legal range, signed correctly (the reference builder refuses them; craft them by hand)
    for (name, kind, id) in [("ui_clear_key12", TargetKind::Key, 12u32), ("ui_clear_knob6", TargetKind::Knob, 6u32)] {
        let c = UiClearEvent::new(Target { kind, id }, NOW, &token);
        println!("MSG\t{name}\t{}", serde_json::to_string(&c).unwrap());
    }

    // responses
    println!("RESP\tok\t{}", json!({"id":"msg-1","ok":true}));
    println!("RESP\terr\t{}", json!({"id":"msg-1","ok":false,"err":"FORBIDDEN"}));
    println!(
        "RESP\tpair\t{}",
        json!({"id":"p1","ok":true,"data":{"token":b64_encode(&[0x5a; 32]),"agent_id":"0123456789abcdef","name":"desk"}})
    );
    println!(
        "RESP\tping\t{}",
        json!({"id":"p-1","ok":true,"data":{"name":"desk","id":"0123456789abcdef","ver":1}})
    );
}
