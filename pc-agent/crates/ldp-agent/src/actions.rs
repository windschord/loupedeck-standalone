//! Command execution: maps validated [`Command`]s onto the input backend and
//! on the (allow-listed) system operations.

use crate::config::Config;
use crate::input::{parse_keys, InputBackend};
use ldp_protocol::command::is_http_url;
use ldp_protocol::{Command, ErrorCode};
use std::process::{Command as Proc, Stdio};

/// Side effects other than keyboard input. Faked in tests.
pub trait SystemOps: Send + Sync {
    fn open_url(&self, url: &str) -> Result<(), String>;
    /// Spawn without a shell and without waiting.
    fn spawn(&self, program: &str, args: &[String]) -> Result<(), String>;
}

pub struct RealSystem;

impl SystemOps for RealSystem {
    fn open_url(&self, url: &str) -> Result<(), String> {
        open::that_detached(url).map_err(|e| e.to_string())
    }
    fn spawn(&self, program: &str, args: &[String]) -> Result<(), String> {
        let mut child = Proc::new(program)
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| e.to_string())?;
        // reap in the background so we do not leave zombies
        std::thread::spawn(move || {
            let _ = child.wait();
        });
        Ok(())
    }
}

pub struct Executor {
    pub input: Box<dyn InputBackend>,
    pub system: Box<dyn SystemOps>,
}

impl Executor {
    pub fn new(input: Box<dyn InputBackend>, system: Box<dyn SystemOps>) -> Self {
        Self { input, system }
    }

    pub fn execute(&self, cmd: &Command, cfg: &Config) -> Result<(), ErrorCode> {
        match cmd {
            Command::Ping | Command::Hello | Command::Pair { .. } | Command::PairConfirm { .. } => {
                Ok(())
            }
            Command::UiAck { seq, ok, err } => {
                tracing::debug!("ui_ack seq={seq} ok={ok} err={err:?}");
                Ok(())
            }
            Command::Hotkey { keys } => {
                let keys = parse_keys(keys)?;
                self.input.hotkey(&keys).map_err(log_input)
            }
            Command::Text { s } => self.input.text(s).map_err(log_input),
            Command::Media { action } => self.input.media(*action).map_err(log_input),
            Command::Launch { target } => {
                if is_http_url(target) {
                    self.system.open_url(target).map_err(log_sys)
                } else if cfg.launch_allowlist.iter().any(|a| a == target) {
                    self.system.spawn(target, &[]).map_err(log_sys)
                } else {
                    Err(ErrorCode::Forbidden)
                }
            }
            Command::Run { id } => {
                let rc = cfg.run.get(id).ok_or(ErrorCode::NotFound)?;
                self.system.spawn(&rc.program, &rc.args).map_err(log_sys)
            }
        }
    }
}

fn log_input(e: crate::input::InputError) -> ErrorCode {
    tracing::warn!("input failed: {e}");
    e.code
}

fn log_sys(e: String) -> ErrorCode {
    tracing::warn!("system operation failed: {e}");
    ErrorCode::InputFailed
}

#[cfg(test)]
pub mod testutil {
    use super::*;
    use crate::input::{InputError, KeyName};
    use ldp_protocol::MediaAction;
    use std::sync::{Arc, Mutex};

    #[derive(Default, Clone)]
    pub struct Recorder(pub Arc<Mutex<Vec<String>>>);

    impl Recorder {
        pub fn log(&self) -> Vec<String> {
            self.0.lock().unwrap().clone()
        }
    }

    impl InputBackend for Recorder {
        fn hotkey(&self, keys: &[KeyName]) -> Result<(), InputError> {
            self.0.lock().unwrap().push(format!("hotkey {keys:?}"));
            Ok(())
        }
        fn text(&self, s: &str) -> Result<(), InputError> {
            self.0.lock().unwrap().push(format!("text {s}"));
            Ok(())
        }
        fn media(&self, a: MediaAction) -> Result<(), InputError> {
            self.0.lock().unwrap().push(format!("media {a:?}"));
            Ok(())
        }
    }

    impl SystemOps for Recorder {
        fn open_url(&self, url: &str) -> Result<(), String> {
            self.0.lock().unwrap().push(format!("url {url}"));
            Ok(())
        }
        fn spawn(&self, p: &str, a: &[String]) -> Result<(), String> {
            self.0.lock().unwrap().push(format!("spawn {p} {a:?}"));
            Ok(())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::testutil::Recorder;
    use super::*;
    use crate::config::RunCommand;
    use ldp_protocol::MediaAction;

    fn setup() -> (Executor, Recorder, Config) {
        let r = Recorder::default();
        let ex = Executor::new(Box::new(r.clone()), Box::new(r.clone()));
        let mut cfg = Config::default();
        cfg.launch_allowlist.push("firefox".into());
        cfg.run.insert(
            "lock".into(),
            RunCommand {
                program: "lockit".into(),
                args: vec!["--now".into()],
            },
        );
        (ex, r, cfg)
    }

    #[test]
    fn hotkey_text_media() {
        let (ex, r, cfg) = setup();
        ex.execute(
            &Command::Hotkey {
                keys: vec!["ctrl".into(), "m".into()],
            },
            &cfg,
        )
        .unwrap();
        ex.execute(&Command::Text { s: "hi".into() }, &cfg).unwrap();
        ex.execute(
            &Command::Media {
                action: MediaAction::Mute,
            },
            &cfg,
        )
        .unwrap();
        assert_eq!(
            r.log(),
            ["hotkey [Ctrl, Char('m')]", "text hi", "media Mute"]
        );
    }

    #[test]
    fn bad_key_name_does_not_reach_backend() {
        let (ex, r, cfg) = setup();
        let c = Command::Hotkey {
            keys: vec!["ctrl".into(), "nope".into()],
        };
        assert_eq!(ex.execute(&c, &cfg), Err(ErrorCode::BadRequest));
        assert!(r.log().is_empty());
    }

    #[test]
    fn launch_allowlist_and_urls() {
        let (ex, r, cfg) = setup();
        let l = |t: &str| Command::Launch { target: t.into() };
        ex.execute(&l("https://example.com/a"), &cfg).unwrap();
        ex.execute(&l("firefox"), &cfg).unwrap();
        assert_eq!(ex.execute(&l("rm"), &cfg), Err(ErrorCode::Forbidden));
        assert_eq!(
            ex.execute(&l("file:///etc/passwd"), &cfg),
            Err(ErrorCode::Forbidden)
        );
        assert_eq!(
            ex.execute(&l("javascript:alert(1)"), &cfg),
            Err(ErrorCode::Forbidden)
        );
        assert_eq!(r.log().len(), 2);
    }

    #[test]
    fn run_only_configured_ids() {
        let (ex, r, cfg) = setup();
        ex.execute(&Command::Run { id: "lock".into() }, &cfg)
            .unwrap();
        assert_eq!(
            ex.execute(&Command::Run { id: "other".into() }, &cfg),
            Err(ErrorCode::NotFound)
        );
        assert_eq!(r.log(), ["spawn lockit [\"--now\"]"]);
    }
}
