//! 本地内嵌 Web 控制台（仅绑定 127.0.0.1，零外部前端构建依赖）

use lanbridge_core::{AppConfig, EngineCommand, EngineHandle};
use axum::extract::State;
use axum::http::StatusCode;
use axum::response::{Html, IntoResponse};
use axum::routing::{get, post};
use axum::{Json, Router};
use lanbridge_proto::ClipboardKind;
use serde::{Deserialize, Serialize};
use std::net::SocketAddr;
use tracing::{info, warn};

const INDEX_HTML: &str = include_str!("../assets/index.html");

#[derive(Deserialize)]
struct ConnectReq {
    addr: String,
    #[serde(default)]
    save_auto_connect: bool,
}

#[derive(Deserialize)]
struct TestClipReq {
    text: String,
}

#[derive(Serialize)]
struct ApiResp {
    ok: bool,
    message: String,
}

pub fn spawn_web_ui(web_port: u16, engine: EngineHandle) {
    tokio::spawn(async move {
        let app = Router::new()
            .route("/", get(index_handler))
            .route("/api/status", get(status_handler))
            .route("/api/connect", post(connect_handler))
            .route("/api/disconnect", post(disconnect_handler))
            .route("/api/toggle", post(toggle_handler))
            .route("/api/force-local", post(force_local_handler))
            .route("/api/config", post(update_config_handler))
            .route("/api/clipboard/test", post(test_clipboard_handler))
            .with_state(engine);

        let addr = SocketAddr::from(([127, 0, 0, 1], web_port));
        match tokio::net::TcpListener::bind(addr).await {
            Ok(listener) => {
                info!("本地控制台已启动: http://{addr}");
                if let Err(e) = axum::serve(listener, app).await {
                    warn!("Web 控制台服务异常退出: {e}");
                }
            }
            Err(e) => {
                warn!("Web 控制台绑定 {addr} 失败: {e}");
            }
        }
    });
}

async fn index_handler() -> Html<&'static str> {
    Html(INDEX_HTML)
}

async fn status_handler(State(engine): State<EngineHandle>) -> impl IntoResponse {
    let snap = engine.snapshot().await;
    Json(snap)
}

async fn connect_handler(
    State(engine): State<EngineHandle>,
    Json(req): Json<ConnectReq>,
) -> impl IntoResponse {
    if req.save_auto_connect {
        let mut cfg = engine.snapshot().await.config;
        cfg.auto_connect_addr = req.addr.trim().to_string();
        let _ = engine.send_cmd(EngineCommand::UpdateConfig(cfg));
    }
    match engine.send_cmd(EngineCommand::ConnectTo(req.addr)) {
        Ok(()) => (
            StatusCode::OK,
            Json(ApiResp {
                ok: true,
                message: "已发起加密连接".into(),
            }),
        ),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(ApiResp {
                ok: false,
                message: e.to_string(),
            }),
        ),
    }
}

async fn disconnect_handler(State(engine): State<EngineHandle>) -> impl IntoResponse {
    let _ = engine.send_cmd(EngineCommand::Disconnect);
    Json(ApiResp {
        ok: true,
        message: "已断开连接".into(),
    })
}

async fn toggle_handler(State(engine): State<EngineHandle>) -> impl IntoResponse {
    let _ = engine.send_cmd(EngineCommand::ToggleRemote);
    Json(ApiResp {
        ok: true,
        message: "已切换控制权".into(),
    })
}

async fn force_local_handler(State(engine): State<EngineHandle>) -> impl IntoResponse {
    let _ = engine.send_cmd(EngineCommand::ForceLocal);
    Json(ApiResp {
        ok: true,
        message: "已强制切回本地控制".into(),
    })
}

async fn update_config_handler(
    State(engine): State<EngineHandle>,
    Json(new_cfg): Json<AppConfig>,
) -> impl IntoResponse {
    match engine.send_cmd(EngineCommand::UpdateConfig(new_cfg)) {
        Ok(()) => (
            StatusCode::OK,
            Json(ApiResp {
                ok: true,
                message: "配置已保存并即时生效".into(),
            }),
        ),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(ApiResp {
                ok: false,
                message: e.to_string(),
            }),
        ),
    }
}

async fn test_clipboard_handler(
    State(engine): State<EngineHandle>,
    Json(req): Json<TestClipReq>,
) -> impl IntoResponse {
    let text = if req.text.trim().is_empty() {
        "LanBridge 双向剪贴板联通测试成功".to_string()
    } else {
        req.text
    };
    let _ = engine.send_cmd(EngineCommand::SyncClipboardNow(
        ClipboardKind::Text,
        text.into_bytes(),
    ));
    Json(ApiResp {
        ok: true,
        message: "已向对端推送测试剪贴板内容".into(),
    })
}
