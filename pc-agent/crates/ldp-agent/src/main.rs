use anyhow::Result;
use clap::{Parser, Subcommand};
use ldp_agent::actions::{Executor, RealSystem};
use ldp_agent::config::Config;
use ldp_agent::handler::Core;
use ldp_agent::input::{make_backend, BackendKind};
use ldp_agent::state::StatePoller;
use ldp_agent::tokens::LayeredStore;
use ldp_agent::{autostart, ipc, mdns, mute, now_ms, server, volume};
use std::path::PathBuf;
use std::sync::Arc;

#[derive(Parser)]
#[command(name = "ldp-agent", version, about = "Loupedeck PC resident agent")]
struct Cli {
    /// Config file (default: OS config dir / ldp-agent / config.toml)
    #[arg(long, global = true)]
    config: Option<PathBuf>,
    /// Do not show a tray icon (always the case when built without the `tray` feature)
    #[arg(long)]
    headless: bool,
    /// Open the pairing window at startup and print the 6-digit code
    #[arg(long)]
    pair: bool,
    /// Input backend
    #[arg(long, value_enum, default_value = "auto")]
    input: InputArg,
    #[command(subcommand)]
    cmd: Option<Sub>,
}

#[derive(Clone, clap::ValueEnum)]
enum InputArg {
    Auto,
    Enigo,
    Uinput,
}

#[derive(Subcommand)]
enum Sub {
    /// Run the agent (default)
    Run,
    /// Enable/disable start at login
    Autostart {
        #[arg(value_enum)]
        action: AutoAction,
    },
    /// Check for updates; with --apply download, verify the signature and replace this binary
    Update {
        #[arg(long)]
        apply: bool,
    },
    /// List paired devices
    Devices,
    /// Remove a paired device
    Unpair { id: String },
    /// Change what the device shows (issue #35). The running agent signs and
    /// forwards the update to the connected device (local IPC); with
    /// `--dry-run` the signed messages are only printed.
    Ui {
        #[command(subcommand)]
        action: UiAction,
    },
    /// Print the config file path
    ConfigPath,
}

#[derive(Subcommand)]
enum UiAction {
    /// Set label / colors / image of a key (or knob slot)
    Set {
        /// Key number 0-11
        #[arg(long, conflicts_with = "knob")]
        key: Option<u32>,
        /// Knob (side-screen slot) number 0-5
        #[arg(long)]
        knob: Option<u32>,
        #[arg(long)]
        label: Option<String>,
        /// Text color, #rrggbb or #rgb
        #[arg(long)]
        fg: Option<String>,
        /// Background color, #rrggbb or #rgb
        #[arg(long)]
        bg: Option<String>,
        /// PNG file; resized to 90x90 (key) or 60x90 (knob)
        #[arg(long)]
        image: Option<PathBuf>,
        /// Paired device id whose token signs the messages (default: the only paired device)
        #[arg(long)]
        device: Option<String>,
        /// Only build and print the signed messages; do not contact the agent
        #[arg(long)]
        dry_run: bool,
    },
}

#[derive(Clone, clap::ValueEnum)]
enum AutoAction {
    Enable,
    Disable,
    Status,
}

fn main() -> Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "info".into()),
        )
        .init();
    let cli = Cli::parse();
    let path = cli.config.clone().unwrap_or_else(Config::default_path);
    match cli.cmd {
        Some(Sub::Ui { action }) => ui_set(&path, action)?,
        Some(Sub::ConfigPath) => println!("{}", path.display()),
        Some(Sub::Autostart { action }) => match action {
            AutoAction::Enable => autostart::set_enabled(true)?,
            AutoAction::Disable => autostart::set_enabled(false)?,
            AutoAction::Status => println!("{}", autostart::is_enabled()?),
        },
        Some(Sub::Update { apply }) => println!("{}", ldp_agent::updater_cli(apply)?),
        Some(Sub::Devices) => {
            for d in Config::load_or_create(&path)?.devices {
                println!("{}\t{}", d.id, d.name);
            }
        }
        Some(Sub::Unpair { id }) => {
            let cfg = Config::load_or_create(&path)?;
            let core = make_core(cfg, &path, BackendKind::Enigo, false)?;
            println!(
                "{}",
                if core.unpair(&id) {
                    "removed"
                } else {
                    "not found"
                }
            );
        }
        Some(Sub::Run) | None => run(cli, path)?,
    }
    Ok(())
}

fn make_core(
    cfg: Config,
    path: &std::path::Path,
    kind: BackendKind,
    real_input: bool,
) -> Result<Core> {
    let tokens_path = path.with_file_name("tokens.json");
    let input: Box<dyn ldp_agent::input::InputBackend> = if real_input {
        make_backend(kind).map_err(|e| anyhow::anyhow!("{e}"))?
    } else {
        Box::new(NoInput)
    };
    Ok(Core::new(
        cfg,
        Some(path.to_path_buf()),
        Arc::new(LayeredStore::system(tokens_path)),
        Executor::new(input, Box::new(RealSystem)),
    ))
}

/// Used by management subcommands that never inject input.
struct NoInput;
impl ldp_agent::input::InputBackend for NoInput {
    fn hotkey(&self, _: &[ldp_agent::input::KeyName]) -> Result<(), ldp_agent::input::InputError> {
        Err(ldp_agent::input::InputError::unsupported("no input"))
    }
    fn text(&self, _: &str) -> Result<(), ldp_agent::input::InputError> {
        Err(ldp_agent::input::InputError::unsupported("no input"))
    }
    fn media(&self, _: ldp_protocol::MediaAction) -> Result<(), ldp_agent::input::InputError> {
        Err(ldp_agent::input::InputError::unsupported("no input"))
    }
}

fn run(cli: Cli, path: PathBuf) -> Result<()> {
    let cfg = Config::load_or_create(&path)?;
    let kind = match cli.input {
        InputArg::Auto => BackendKind::Auto,
        InputArg::Enigo => BackendKind::Enigo,
        InputArg::Uinput => BackendKind::Uinput,
    };
    let listen = cfg.listen;
    let core = Arc::new(make_core(cfg.clone(), &path, kind, true)?);
    core.warm_rule_images();
    if cli.pair {
        println!("Pairing code: {}", core.open_pairing(now_ms()));
    }

    let rt = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(2)
        .enable_all()
        .build()?;
    let (stop_tx, stop_rx) = tokio::sync::watch::channel(false);
    let listener = rt.block_on(tokio::net::TcpListener::bind(listen))?;
    let port = listener.local_addr()?.port();
    tracing::info!("listening on {}", listener.local_addr()?);
    let _announcer = match mdns::Announcer::start(&cfg, port) {
        Ok(a) => Some(a),
        Err(e) => {
            tracing::warn!("mDNS announcement failed: {e}");
            None
        }
    };
    rt.spawn(server::serve(listener, core.clone(), stop_rx.clone()));
    let poll = std::time::Duration::from_millis(cfg.mute.poll_ms);
    rt.spawn(server::run_state_poller(
        core.clone(),
        StatePoller::new(mute::make_probe(cfg.mute.target)),
        poll,
    ));
    rt.spawn(server::run_state_poller(
        core.clone(),
        StatePoller::volume(volume::make_probe()),
        volume::poll_interval(poll),
    ));

    // local-only IPC for `ldp-agent ui set`
    let ipc_path = ipc::info_path(&path);
    match rt.block_on(ipc::bind()) {
        Ok(l) => {
            let token = ipc::new_token();
            let info = ipc::IpcInfo {
                port: l.local_addr()?.port(),
                token: token.clone(),
            };
            match ipc::write_info(&ipc_path, &info) {
                Ok(()) => {
                    rt.spawn(ipc::serve(l, core.clone(), token, stop_rx.clone()));
                }
                Err(e) => {
                    tracing::warn!("ui IPC disabled: cannot write {}: {e}", ipc_path.display())
                }
            }
        }
        Err(e) => tracing::warn!("ui IPC disabled: {e}"),
    }

    #[cfg(feature = "tray")]
    if !cli.headless {
        let stop = stop_tx.clone();
        // never returns until Quit
        let r = ldp_agent::tray::run(core, move || {
            let _ = stop.send(true);
        });
        let _ = std::fs::remove_file(&ipc_path);
        return r;
    }
    #[cfg(not(feature = "tray"))]
    let _ = cli.headless;

    if !cli.pair {
        tracing::info!("headless: use `--pair` at startup to open a pairing window");
    }
    rt.block_on(async {
        let _ = tokio::signal::ctrl_c().await;
    });
    let _ = stop_tx.send(true);
    let _ = std::fs::remove_file(&ipc_path);
    Ok(())
}

fn ui_set(path: &std::path::Path, action: UiAction) -> Result<()> {
    use ldp_agent::ui_cli::{build_set, parse_cli_color, read_png_file, SetArgs};
    use ldp_protocol::ui::{Target, TargetKind};
    let UiAction::Set {
        key,
        knob,
        label,
        fg,
        bg,
        image,
        device,
        dry_run,
    } = action;
    let target = match (key, knob) {
        (Some(id), None) => Target {
            kind: TargetKind::Key,
            id,
        },
        (None, Some(id)) => Target {
            kind: TargetKind::Knob,
            id,
        },
        _ => anyhow::bail!("specify exactly one of --key N or --knob N"),
    };
    let png = image.as_deref().map(read_png_file).transpose()?;
    let fg = fg.as_deref().map(parse_cli_color).transpose()?;
    let bg = bg.as_deref().map(parse_cli_color).transpose()?;
    if !dry_run {
        use base64::Engine;
        let req = ipc::IpcUiRequest {
            device,
            target,
            label,
            fg: fg.map(ldp_protocol::ui::format_color),
            bg: bg.map(ldp_protocol::ui::format_color),
            image_png_b64: png
                .as_deref()
                .map(|p| base64::engine::general_purpose::STANDARD.encode(p)),
        };
        let n = ipc::send_ui(path, &req)?;
        eprintln!("sent to {n} connected device(s)");
        return Ok(());
    }
    let cfg = Config::load_or_create(path)?;
    let dev = match device {
        Some(d) => d,
        None => match cfg.devices.as_slice() {
            [d] => d.id.clone(),
            [] => anyhow::bail!("no paired device"),
            _ => anyhow::bail!("several paired devices; pass --device"),
        },
    };
    let core = make_core(cfg, path, BackendKind::Enigo, false)?;
    let token = core
        .token_for(&dev)
        .ok_or_else(|| anyhow::anyhow!("device {dev} is not paired"))?;
    let rgb = png
        .as_deref()
        .map(|p| ldp_agent::ui_cli::png_to_rgb565(p, target, bg.unwrap_or([0, 0, 0])))
        .transpose()?;
    let args = SetArgs {
        target,
        label: label.as_deref(),
        fg,
        bg,
        image: rgb.as_deref(),
    };
    // Illustration only: a real connection signs with its own cnonce (§8.1).
    let mut link = ldp_protocol::AgentLink::new([0; 16]);
    for m in build_set(&args, 1, now_ms(), &token, &mut link)? {
        println!("{m}");
    }
    eprintln!("dry run: messages were only printed");
    Ok(())
}
