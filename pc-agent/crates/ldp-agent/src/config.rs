//! Agent configuration (TOML).
//!
//! Tokens are *not* stored here; see [`crate::tokens`].

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::net::SocketAddr;
use std::path::{Path, PathBuf};

/// A command that `run` may execute. No shell is involved: `program` is
/// executed directly with `args`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct RunCommand {
    pub program: String,
    #[serde(default)]
    pub args: Vec<String>,
}

/// A paired device (the token itself lives in the token store).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Device {
    pub id: String,
    pub name: String,
    /// Unix milliseconds.
    #[serde(default)]
    pub paired_at: u64,
}

/// Display rule (#35): when the state `trigger` equals `value`, show the
/// given look on `target`; otherwise clear it (device reverts to its
/// configured display). Only the `mute` trigger is implemented; other
/// triggers (foreground app, command output) are TODO(#35).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Rule {
    pub trigger: String,
    /// State value that activates the rule (`"1"` = muted). Default `"1"`.
    #[serde(default = "default_rule_value")]
    pub value: String,
    pub target: ldp_protocol::ui::Target,
    #[serde(default)]
    pub label: Option<String>,
    #[serde(default)]
    pub fg: Option<String>,
    #[serde(default)]
    pub bg: Option<String>,
    /// PNG file (resized by the agent).
    #[serde(default)]
    pub image: Option<PathBuf>,
}

fn default_rule_value() -> String {
    "1".into()
}

/// Which audio endpoint the `mute` state follows.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum MuteTarget {
    /// Default capture device (microphone).
    #[default]
    Mic,
    /// Default playback device (speaker).
    Speaker,
}

/// `[mute]` section.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields, default)]
pub struct MuteConfig {
    pub target: MuteTarget,
    /// Polling interval in milliseconds (100..=10000).
    pub poll_ms: u64,
}

impl Default for MuteConfig {
    fn default() -> Self {
        Self {
            target: MuteTarget::Mic,
            poll_ms: 500,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields, default)]
pub struct Config {
    /// Stable random identifier announced over mDNS (`id` TXT key).
    pub id: String,
    /// Human readable agent name (`name` TXT key). Empty = host name.
    pub name: String,
    /// Listen address. Default `0.0.0.0:47800`.
    pub listen: SocketAddr,
    /// Accept peers outside private/link-local ranges. Default `false`.
    pub allow_non_lan: bool,
    /// Programs/paths that `launch` may start. http(s) URLs are always allowed.
    pub launch_allowlist: Vec<String>,
    /// `run` commands by id.
    pub run: BTreeMap<String, RunCommand>,
    /// Paired devices.
    pub devices: Vec<Device>,
    /// Display rules (#35).
    pub rules: Vec<Rule>,
    /// Mute state source.
    pub mute: MuteConfig,
    /// GitHub repository used by the updater.
    pub update_repo: String,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            id: String::new(),
            name: String::new(),
            listen: SocketAddr::from(([0, 0, 0, 0], ldp_protocol::DEFAULT_PORT)),
            allow_non_lan: false,
            launch_allowlist: Vec::new(),
            run: BTreeMap::new(),
            devices: Vec::new(),
            rules: Vec::new(),
            mute: MuteConfig::default(),
            update_repo: "windschord/loupedeck-standalone".into(),
        }
    }
}

impl Config {
    /// Default configuration file path.
    pub fn default_path() -> PathBuf {
        dirs::config_dir()
            .unwrap_or_else(|| PathBuf::from("."))
            .join("ldp-agent")
            .join("config.toml")
    }

    pub fn parse(text: &str) -> anyhow::Result<Self> {
        let c: Config = toml::from_str(text)?;
        c.validate()?;
        Ok(c)
    }

    pub fn validate(&self) -> anyhow::Result<()> {
        for id in self.run.keys() {
            anyhow::ensure!(
                ldp_protocol::command::valid_run_id(id),
                "invalid run id: {id:?}"
            );
        }
        for (id, rc) in &self.run {
            anyhow::ensure!(!rc.program.is_empty(), "run.{id}.program is empty");
        }
        anyhow::ensure!(
            (100..=10_000).contains(&self.mute.poll_ms),
            "mute.poll_ms must be between 100 and 10000"
        );
        for (i, r) in self.rules.iter().enumerate() {
            anyhow::ensure!(
                r.trigger == "mute",
                "rules[{i}].trigger {:?} is not supported yet (only \"mute\"; others are TODO #35)",
                r.trigger
            );
            r.target
                .validate()
                .map_err(|_| anyhow::anyhow!("rules[{i}].target is out of range"))?;
            for c in [&r.fg, &r.bg].into_iter().flatten() {
                ldp_protocol::ui::parse_color(c)
                    .map_err(|_| anyhow::anyhow!("rules[{i}]: color must be #rrggbb"))?;
            }
            anyhow::ensure!(
                r.label
                    .as_ref()
                    .is_none_or(|l| l.len() <= ldp_protocol::ui::MAX_LABEL_BYTES),
                "rules[{i}].label is too long"
            );
        }
        Ok(())
    }

    /// Load the file, creating it (with a fresh `id`) when it does not exist.
    pub fn load_or_create(path: &Path) -> anyhow::Result<Self> {
        match std::fs::read_to_string(path) {
            Ok(t) => {
                let mut c = Self::parse(&t)?;
                if c.id.is_empty() {
                    c.id = new_agent_id();
                    c.save(path)?;
                }
                Ok(c)
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                let c = Self {
                    id: new_agent_id(),
                    ..Self::default()
                };
                c.save(path)?;
                Ok(c)
            }
            Err(e) => Err(e.into()),
        }
    }

    /// Atomic save (write temp file, rename).
    pub fn save(&self, path: &Path) -> anyhow::Result<()> {
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir)?;
        }
        let tmp = path.with_extension("toml.tmp");
        std::fs::write(&tmp, toml::to_string_pretty(self)?)?;
        std::fs::rename(&tmp, path)?;
        Ok(())
    }

    pub fn display_name(&self) -> String {
        if self.name.is_empty() {
            std::env::var("HOSTNAME")
                .or_else(|_| std::env::var("COMPUTERNAME"))
                .unwrap_or_else(|_| "ldp-agent".into())
        } else {
            self.name.clone()
        }
    }

    pub fn is_paired(&self, dev: &str) -> bool {
        self.devices.iter().any(|d| d.id == dev)
    }

    pub fn upsert_device(&mut self, dev: Device) {
        match self.devices.iter_mut().find(|d| d.id == dev.id) {
            Some(d) => *d = dev,
            None => self.devices.push(dev),
        }
    }

    pub fn remove_device(&mut self, id: &str) -> bool {
        let n = self.devices.len();
        self.devices.retain(|d| d.id != id);
        self.devices.len() != n
    }
}

fn new_agent_id() -> String {
    crate::random_bytes::<8>()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = r#"
id = "abc"
name = "desk"
listen = "127.0.0.1:47800"
launch_allowlist = ["firefox"]

[run.lock]
program = "loginctl"
args = ["lock-session"]

[[devices]]
id = "dev-1"
name = "Loupedeck"
paired_at = 1
"#;

    #[test]
    fn parses_sample() {
        let c = Config::parse(SAMPLE).unwrap();
        assert_eq!(c.listen.port(), 47800);
        assert_eq!(c.run["lock"].args, ["lock-session"]);
        assert!(c.is_paired("dev-1") && !c.is_paired("x"));
        assert!(!c.allow_non_lan);
    }

    #[test]
    fn parses_rules() {
        let c = Config::parse(
            "[[rules]]\ntrigger = \"mute\"\ntarget = { kind = \"key\", id = 3 }\nlabel = \"MUTED\"\nbg = \"#cc0000\"\n",
        )
        .unwrap();
        assert_eq!(c.rules[0].value, "1");
        assert!(
            Config::parse("[[rules]]\ntrigger = \"app\"\ntarget = { kind = \"key\", id = 3 }")
                .is_err()
        );
        assert!(Config::parse(
            "[[rules]]\ntrigger = \"mute\"\ntarget = { kind = \"key\", id = 40 }"
        )
        .is_err());
        assert!(Config::parse(
            "[[rules]]\ntrigger = \"mute\"\nbg = \"red\"\ntarget = { kind = \"key\", id = 1 }"
        )
        .is_err());
    }

    #[test]
    fn mute_section() {
        let c = Config::parse("").unwrap();
        assert_eq!(c.mute.target, MuteTarget::Mic);
        assert_eq!(c.mute.poll_ms, 500);
        let c = Config::parse("[mute]\ntarget = \"speaker\"\npoll_ms = 250").unwrap();
        assert_eq!(c.mute.target, MuteTarget::Speaker);
        assert!(Config::parse("[mute]\ntarget = \"headset\"").is_err());
        assert!(Config::parse("[mute]\npoll_ms = 5").is_err());
        assert!(Config::parse("[mute]\nbogus = 1").is_err());
    }

    #[test]
    fn rejects_unknown_keys_and_bad_ids() {
        assert!(Config::parse("bogus = 1").is_err());
        assert!(Config::parse("[run.\"a b\"]\nprogram = \"x\"").is_err());
        assert!(Config::parse("[run.a]\nprogram = \"\"").is_err());
    }

    #[test]
    fn create_save_reload() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path().join("sub").join("config.toml");
        let mut c = Config::load_or_create(&p).unwrap();
        assert_eq!(c.id.len(), 16);
        c.upsert_device(Device {
            id: "d".into(),
            name: "n".into(),
            paired_at: 5,
        });
        c.save(&p).unwrap();
        let c2 = Config::load_or_create(&p).unwrap();
        assert_eq!(c, c2);
        let mut c3 = c2;
        assert!(c3.remove_device("d") && !c3.remove_device("d"));
    }
}
