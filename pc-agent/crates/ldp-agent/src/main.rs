use anyhow::Result;
use clap::{Parser, Subcommand};
use ldp_agent::actions::{Executor, RealSystem};
use ldp_agent::config::Config;
use ldp_agent::handler::Core;
use ldp_agent::input::{make_backend, BackendKind};
use ldp_agent::state::{StatePoller, StubMuteProbe};
use ldp_agent::tokens::LayeredStore;
use ldp_agent::{autostart, mdns, now_ms, server};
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
    /// Change what the device shows (issue #35). MVP stub: builds and prints
    /// the signed messages; delivery through the running agent is TODO(#35).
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
    rt.spawn(server::serve(listener, core.clone(), stop_rx));
    rt.spawn(server::run_state_poller(
        core.clone(),
        StatePoller::new(Box::new(StubMuteProbe)),
    ));

    #[cfg(feature = "tray")]
    if !cli.headless {
        let stop = stop_tx.clone();
        // never returns until Quit
        return ldp_agent::tray::run(core, move || {
            let _ = stop.send(true);
        });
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
    let png = image.as_deref().map(read_png_file).transpose()?;
    let fg = fg.as_deref().map(parse_cli_color).transpose()?;
    let bg = bg.as_deref().map(parse_cli_color).transpose()?;
    let args = SetArgs {
        target,
        label: label.as_deref(),
        fg,
        bg,
        image_png: png.as_deref(),
    };
    for m in build_set(&args, 1, now_ms(), &token)? {
        println!("{m}");
    }
    eprintln!("note: messages were only printed; sending through the running agent is not implemented yet (TODO #35)");
    Ok(())
}
