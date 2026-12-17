//! Keyboard/media input backends.
//!
//! * [`EnigoBackend`]: Windows (SendInput), macOS (CoreGraphics; needs the
//!   Accessibility permission) and Linux **X11** (and XWayland clients only).
//! * Pure Wayland compositors do not allow synthetic input from ordinary
//!   clients; use the `uinput` feature (kernel-level, needs `input` group
//!   access to `/dev/uinput`). In this MVP that backend is a stub that returns
//!   a clear error.

use ldp_protocol::{ErrorCode, MediaAction};
use std::sync::mpsc;

/// Platform independent key names accepted in `hotkey.keys`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum KeyName {
    Ctrl,
    Alt,
    Shift,
    Meta,
    Enter,
    Esc,
    Tab,
    Space,
    Backspace,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,
    Up,
    Down,
    Left,
    Right,
    F(u8),
    Char(char),
}

impl KeyName {
    pub fn is_modifier(self) -> bool {
        matches!(self, Self::Ctrl | Self::Alt | Self::Shift | Self::Meta)
    }

    /// Parse a (case-insensitive) key name.
    pub fn parse(s: &str) -> Option<Self> {
        let l = s.to_lowercase();
        Some(match l.as_str() {
            "ctrl" | "control" => Self::Ctrl,
            "alt" | "option" | "opt" => Self::Alt,
            "shift" => Self::Shift,
            "meta" | "cmd" | "command" | "win" | "super" => Self::Meta,
            "enter" | "return" => Self::Enter,
            "esc" | "escape" => Self::Esc,
            "tab" => Self::Tab,
            "space" => Self::Space,
            "backspace" => Self::Backspace,
            "delete" | "del" => Self::Delete,
            "home" => Self::Home,
            "end" => Self::End,
            "pageup" => Self::PageUp,
            "pagedown" => Self::PageDown,
            "up" => Self::Up,
            "down" => Self::Down,
            "left" => Self::Left,
            "right" => Self::Right,
            _ => {
                if let Some(n) = l.strip_prefix('f').and_then(|n| n.parse::<u8>().ok()) {
                    return (1..=12).contains(&n).then_some(Self::F(n));
                }
                let mut it = l.chars();
                match (it.next(), it.next()) {
                    (Some(c), None) if !c.is_control() => Self::Char(c),
                    _ => return None,
                }
            }
        })
    }
}

/// Validate a list of key names before touching the OS.
pub fn parse_keys(keys: &[String]) -> Result<Vec<KeyName>, ErrorCode> {
    keys.iter()
        .map(|k| KeyName::parse(k).ok_or(ErrorCode::BadRequest))
        .collect()
}

/// Error reported by a backend.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct InputError {
    pub code: ErrorCode,
    pub message: String,
}

impl InputError {
    pub fn failed(msg: impl Into<String>) -> Self {
        Self {
            code: ErrorCode::InputFailed,
            message: msg.into(),
        }
    }
    pub fn unsupported(msg: impl Into<String>) -> Self {
        Self {
            code: ErrorCode::Unsupported,
            message: msg.into(),
        }
    }
}

impl std::fmt::Display for InputError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}: {}", self.code, self.message)
    }
}

pub trait InputBackend: Send + Sync {
    /// Press all keys in order, release in reverse order.
    fn hotkey(&self, keys: &[KeyName]) -> Result<(), InputError>;
    fn text(&self, s: &str) -> Result<(), InputError>;
    fn media(&self, action: MediaAction) -> Result<(), InputError>;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BackendKind {
    Auto,
    Enigo,
    Uinput,
}

/// Build the backend for `kind`.
pub fn make_backend(kind: BackendKind) -> Result<Box<dyn InputBackend>, InputError> {
    match kind {
        BackendKind::Auto | BackendKind::Enigo => Ok(Box::new(EnigoBackend::spawn())),
        BackendKind::Uinput => {
            #[cfg(feature = "uinput")]
            {
                Ok(Box::new(UinputBackend))
            }
            #[cfg(not(feature = "uinput"))]
            {
                Err(InputError::unsupported(
                    "built without the `uinput` feature (Linux Wayland support)",
                ))
            }
        }
    }
}

/// Linux uinput backend (stub). Always returns `Unsupported` with guidance.
#[cfg(feature = "uinput")]
pub struct UinputBackend;

#[cfg(feature = "uinput")]
impl UinputBackend {
    fn err() -> InputError {
        InputError::unsupported(
            "uinput backend is not implemented yet; use an X11 session (enigo) for now",
        )
    }
}

#[cfg(feature = "uinput")]
impl InputBackend for UinputBackend {
    fn hotkey(&self, _: &[KeyName]) -> Result<(), InputError> {
        Err(Self::err())
    }
    fn text(&self, _: &str) -> Result<(), InputError> {
        Err(Self::err())
    }
    fn media(&self, _: MediaAction) -> Result<(), InputError> {
        Err(Self::err())
    }
}

enum Job {
    Hotkey(Vec<KeyName>),
    Text(String),
    Media(MediaAction),
}

type Reply = mpsc::SyncSender<Result<(), InputError>>;

/// `enigo` driver. `Enigo` is not `Send` on every platform, so it lives on a
/// dedicated thread and is created lazily (and re-created after a failure).
pub struct EnigoBackend {
    tx: mpsc::Sender<(Job, Reply)>,
}

impl EnigoBackend {
    pub fn spawn() -> Self {
        let (tx, rx) = mpsc::channel::<(Job, Reply)>();
        std::thread::Builder::new()
            .name("ldp-input".into())
            .spawn(move || {
                let mut enigo: Option<enigo::Enigo> = None;
                for (job, reply) in rx {
                    if enigo.is_none() {
                        match enigo::Enigo::new(&enigo::Settings::default()) {
                            Ok(e) => enigo = Some(e),
                            Err(e) => {
                                let _ = reply.send(Err(InputError::failed(format!(
                                    "cannot initialise input backend: {e} \
                                     (macOS: grant Accessibility; Linux: X11 session or \
                                     uinput required, Wayland is not supported by this backend)"
                                ))));
                                continue;
                            }
                        }
                    }
                    let res = match enigo.as_mut() {
                        Some(e) => run_job(e, job),
                        None => Err(InputError::failed("input backend unavailable")),
                    };
                    let _ = reply.send(res);
                }
            })
            .expect("failed to spawn input thread");
        Self { tx }
    }

    fn call(&self, job: Job) -> Result<(), InputError> {
        let (rtx, rrx) = mpsc::sync_channel(1);
        self.tx
            .send((job, rtx))
            .map_err(|_| InputError::failed("input thread stopped"))?;
        rrx.recv_timeout(std::time::Duration::from_secs(20))
            .map_err(|_| InputError::failed("input thread timed out"))?
    }
}

impl InputBackend for EnigoBackend {
    fn hotkey(&self, keys: &[KeyName]) -> Result<(), InputError> {
        self.call(Job::Hotkey(keys.to_vec()))
    }
    fn text(&self, s: &str) -> Result<(), InputError> {
        self.call(Job::Text(s.to_owned()))
    }
    fn media(&self, action: MediaAction) -> Result<(), InputError> {
        self.call(Job::Media(action))
    }
}

fn to_enigo(k: KeyName) -> enigo::Key {
    use enigo::Key as K;
    match k {
        KeyName::Ctrl => K::Control,
        KeyName::Alt => K::Alt,
        KeyName::Shift => K::Shift,
        KeyName::Meta => K::Meta,
        KeyName::Enter => K::Return,
        KeyName::Esc => K::Escape,
        KeyName::Tab => K::Tab,
        KeyName::Space => K::Space,
        KeyName::Backspace => K::Backspace,
        KeyName::Delete => K::Delete,
        KeyName::Home => K::Home,
        KeyName::End => K::End,
        KeyName::PageUp => K::PageUp,
        KeyName::PageDown => K::PageDown,
        KeyName::Up => K::UpArrow,
        KeyName::Down => K::DownArrow,
        KeyName::Left => K::LeftArrow,
        KeyName::Right => K::RightArrow,
        KeyName::F(n) => match n {
            1 => K::F1,
            2 => K::F2,
            3 => K::F3,
            4 => K::F4,
            5 => K::F5,
            6 => K::F6,
            7 => K::F7,
            8 => K::F8,
            9 => K::F9,
            10 => K::F10,
            11 => K::F11,
            _ => K::F12,
        },
        KeyName::Char(c) => K::Unicode(c),
    }
}

fn run_job(e: &mut enigo::Enigo, job: Job) -> Result<(), InputError> {
    use enigo::{Direction, Key, Keyboard};
    let map = |r: Result<(), enigo::InputError>| r.map_err(|e| InputError::failed(e.to_string()));
    match job {
        Job::Text(s) => map(e.text(&s)),
        Job::Media(a) => {
            let k = match a {
                MediaAction::PlayPause => Key::MediaPlayPause,
                MediaAction::Next => Key::MediaNextTrack,
                MediaAction::Prev => Key::MediaPrevTrack,
                MediaAction::VolUp => Key::VolumeUp,
                MediaAction::VolDown => Key::VolumeDown,
                MediaAction::Mute => Key::VolumeMute,
            };
            map(e.key(k, Direction::Click))
        }
        Job::Hotkey(keys) => {
            let Some((last, held)) = keys.split_last() else {
                return Err(InputError::failed("empty hotkey"));
            };
            let mut pressed = Vec::new();
            let mut result = Ok(());
            for k in held {
                match e.key(to_enigo(*k), Direction::Press) {
                    Ok(()) => pressed.push(*k),
                    Err(err) => {
                        result = Err(InputError::failed(err.to_string()));
                        break;
                    }
                }
            }
            if result.is_ok() {
                result = map(e.key(to_enigo(*last), Direction::Click));
            }
            // always release what was pressed, even on error
            for k in pressed.into_iter().rev() {
                let _ = e.key(to_enigo(k), Direction::Release);
            }
            result
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_names() {
        assert_eq!(KeyName::parse("Ctrl"), Some(KeyName::Ctrl));
        assert_eq!(KeyName::parse("CMD"), Some(KeyName::Meta));
        assert_eq!(KeyName::parse("m"), Some(KeyName::Char('m')));
        assert_eq!(KeyName::parse("F5"), Some(KeyName::F(5)));
        assert_eq!(KeyName::parse("f13"), None);
        assert_eq!(KeyName::parse("f0"), None);
        assert_eq!(KeyName::parse("nonsense"), None);
        assert_eq!(KeyName::parse(""), None);
        assert!(KeyName::Shift.is_modifier() && !KeyName::Char('a').is_modifier());
    }

    #[test]
    fn parse_keys_rejects_unknown() {
        let ok = parse_keys(&["ctrl".into(), "shift".into(), "m".into()]).unwrap();
        assert_eq!(ok.len(), 3);
        assert_eq!(
            parse_keys(&["ctrl".into(), "bogus".into()]),
            Err(ErrorCode::BadRequest)
        );
    }

    #[cfg(not(feature = "uinput"))]
    #[test]
    fn uinput_requires_feature() {
        let e = make_backend(BackendKind::Uinput).err().unwrap();
        assert_eq!(e.code, ErrorCode::Unsupported);
    }
}
