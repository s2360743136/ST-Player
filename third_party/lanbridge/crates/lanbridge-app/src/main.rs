//! LanBridge 主程序入口
//!
//! 常用启动参数：
//!   lanbridge                           # 启动服务并自动打开本地 Web 控制台
//!   lanbridge --no-browser              # 静默启动（适合开机自启或 SSH 远程运行）
//!   lanbridge --connect 192.168.1.50    # 启动后立即连接指定对端并保存为自动重连
//!   lanbridge --edge right              # 预设对端方向 (left/right/top/bottom)

mod web_ui;

use anyhow::Result;
use lanbridge_core::{start_engine, AppConfig, EngineCommand};
use lanbridge_proto::Edge;
use tracing::info;
use tracing_subscriber::EnvFilter;

#[tokio::main]
async fn main() -> Result<()> {
    let filter = EnvFilter::try_from_default_env().unwrap_or_else(|_| EnvFilter::new("info"));
    tracing_subscriber::fmt()
        .with_env_filter(filter)
        .with_target(false)
        .init();

    let args: Vec<String> = std::env::args().collect();
    let mut open_browser = true;
    let mut cli_connect: Option<String> = None;
    let mut cli_edge: Option<Edge> = None;
    let mut cli_secret: Option<String> = None;

    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--no-browser" => open_browser = false,
            "--connect" if i + 1 < args.len() => {
                cli_connect = Some(args[i + 1].clone());
                i += 1;
            }
            "--edge" if i + 1 < args.len() => {
                cli_edge = match args[i + 1].to_lowercase().as_str() {
                    "left" => Some(Edge::Left),
                    "right" => Some(Edge::Right),
                    "top" => Some(Edge::Top),
                    "bottom" => Some(Edge::Bottom),
                    _ => None,
                };
                i += 1;
            }
            "--secret" if i + 1 < args.len() => {
                cli_secret = Some(args[i + 1].clone());
                i += 1;
            }
            _ => {}
        }
        i += 1;
    }

    let mut cfg = AppConfig::load_or_create();
    let mut changed = false;
    if let Some(edge) = cli_edge {
        cfg.peer_edge = edge;
        changed = true;
    }
    if let Some(sec) = cli_secret {
        cfg.secret = sec;
        changed = true;
    }
    if let Some(ref addr) = cli_connect {
        cfg.auto_connect_addr = addr.clone();
        changed = true;
    }
    if changed {
        let _ = cfg.save();
    }

    let web_port = cfg.web_port;
    info!(
        "LanBridge 启动中 | 设备={} | 监听TCP={} | 控制台=http://127.0.0.1:{} | 拼接方向={:?}",
        cfg.device_name, cfg.tcp_port, web_port, cfg.peer_edge
    );

    let engine = start_engine(cfg)?;
    web_ui::spawn_web_ui(web_port, engine.clone());

    if let Some(addr) = cli_connect {
        let _ = engine.send_cmd(EngineCommand::ConnectTo(addr));
    }

    if open_browser {
        let url = format!("http://127.0.0.1:{web_port}");
        tokio::spawn(async move {
            tokio::time::sleep(std::time::Duration::from_millis(450)).await;
            let _ = open::that(url);
        });
    }

    // 优雅等待 Ctrl+C 退出，并在退出前确保释放所有本地/远端键鼠状态
    tokio::signal::ctrl_c().await?;
    info!("收到退出信号，正在释放键鼠控制权并退出…");
    let _ = engine.send_cmd(EngineCommand::ForceLocal);
    let _ = engine.send_cmd(EngineCommand::Disconnect);
    tokio::time::sleep(std::time::Duration::from_millis(120)).await;
    Ok(())
}
