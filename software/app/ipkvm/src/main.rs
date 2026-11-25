use clap::Parser;
use kvmd::{router, App};
use std::{io, path::PathBuf};
#[derive(Parser)]
struct Args {
    #[arg(long, hide = true, exclusive = true)]
    serial_update: bool,
    #[arg(long, hide = true, exclusive = true)]
    serial_console_reset: bool,
    #[arg(long, hide = true, exclusive = true)]
    check_system_stc: bool,
    #[arg(
        long,
        exclusive = true,
        help = "Show recorded STC8 firmware comparisons"
    )]
    stc_update_status: bool,
    #[arg(long, hide = true)]
    usb_audio_worker: Option<u32>,
    #[arg(long)]
    sim: bool,
    #[arg(long, hide = true)]
    verify_update: bool,
    #[arg(long, hide = true, conflicts_with = "verify_update")]
    prepare_update: bool,
    #[arg(long)]
    listen: Option<std::net::SocketAddr>,
    #[arg(long)]
    data_dir: Option<PathBuf>,
    #[arg(long)]
    web_dir: Option<PathBuf>,
    #[arg(long, env = "KVMPANEL_PANEL_SOCK")]
    panel: Option<String>,
}
fn main() -> io::Result<()> {
    let args = Args::parse();
    if args.serial_update {
        return kvmd::system::receive_serial_update();
    }
    if args.serial_console_reset {
        return kvmd::system::restore_serial_console();
    }
    if args.check_system_stc {
        return kvmd::system::check_system_stc(std::path::Path::new("/data/kvmd"));
    }
    if args.stc_update_status {
        println!(
            "{}",
            kvmd::system::stc_reports(std::path::Path::new("/data/kvmd"))?
        );
        return Ok(());
    }
    if let Some(parent) = args.usb_audio_worker {
        return kvmd::hardware::usb_audio_worker(parent);
    }
    run(args)
}

#[tokio::main]
async fn run(args: Args) -> io::Result<()> {
    let dir = args.data_dir.unwrap_or_else(|| {
        if args.sim {
            "./kvmd-sim".into()
        } else {
            "/data/kvmd".into()
        }
    });
    if args.prepare_update {
        return kvmd::system::prepare_update(&dir);
    }
    if args.verify_update {
        return kvmd::system::verify_update(
            &dir,
            args.panel.as_deref().unwrap_or("/run/kvmd/panel.sock"),
        )
        .await;
    }
    std::fs::create_dir_all(&dir)?;
    let directory_lock = std::fs::File::open(&dir)?;
    directory_lock
        .try_lock()
        .map_err(|e| io::Error::other(format!("cannot lock {}: {e}", dir.display())))?;
    let app = App::new(&dir, args.sim)?;
    let web = args.web_dir.unwrap_or_else(|| "/usr/share/kvmd/web".into());
    if !app.sim {
        let board = app.clone();
        if let Err(e) = tokio::task::spawn_blocking(move || board.restore_usb())
            .await
            .map_err(io::Error::other)?
        {
            eprintln!("kvmd: cannot restore USB gadget: {e:?}");
        }
    }
    tokio::spawn(kvmd::console::jiggler(app.clone()));
    tokio::spawn(kvmd::mcp_background(app.clone()));
    tokio::spawn(kvmd::keys::run(app.clone()));
    kvmd::system::start_services(app.clone());
    let panel = args.panel.unwrap_or_else(|| {
        if args.sim {
            "127.0.0.1:7701".into()
        } else {
            "/run/kvmd/panel.sock".into()
        }
    });
    // Keep panel and HTTP lifetimes together; report either bind failure to init.
    let routes = router(app.clone(), &web);
    let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())?;
    let stop = async {
        tokio::select! {_=term.recv()=>{}, _=tokio::signal::ctrl_c()=>{}}
        kvmd::mcp_flush_audit(&app);
        app.emit("kvm_restarting");
        tokio::time::sleep(std::time::Duration::from_millis(300)).await;
        Ok(())
    };
    tokio::select! {
        result=stop=>result,
        result = kvmd::panel::serve(app.clone(), &panel) => result,
        result = kvmd::system::listeners::serve(app.clone(), routes, args.listen) => result,
    }
}
