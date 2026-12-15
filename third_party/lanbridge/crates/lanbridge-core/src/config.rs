//! LanBridge 配置持久化管理
//!
//! 配置文件默认保存在系统标准用户配置目录：
//! - Windows: %APPDATA%\LanBridge\config.json
//! - macOS:   ~/Library/Application Support/LanBridge/config.json

use anyhow::Result;
use directories::ProjectDirs;
use lanbridge_platform::InjectionOptions;
use lanbridge_proto::Edge;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::PathBuf;
use uuid::Uuid;

pub const DEFAULT_TCP_PORT: u16 = 24881;
pub const DEFAULT_WEB_PORT: u16 = 24880;
pub const DEFAULT_DISCOVERY_PORT: u16 = 24882;

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct AppConfig {
    /// 本机唯一节点 ID
    pub node_id: String,
    /// 本机展示名称（默认取系统主机名）
    pub device_name: String,
    /// 局域网核心通信 TCP 端口
    pub tcp_port: u16,
    /// 本地 Web 控制台端口（仅监听 127.0.0.1）
    pub web_port: u16,
    /// 配对加密口令（两端一致即可建立加密隧道）
    pub secret: String,
    /// 对端电脑摆放在本机屏幕的哪一侧（例如 Windows 在左、Mac 在右，则 Windows 选 Right、Mac 选 Left）
    pub peer_edge: Edge,
    /// 是否启用边缘滑屏跨屏切换
    pub edge_switch_enabled: bool,
    /// 边缘防误触驻留时间（毫秒）
    pub edge_dwell_ms: u32,
    /// 是否启用双向剪贴板同步（文本 + PNG 图片）
    pub clipboard_sync_enabled: bool,
    /// 是否记住并自动连接指定对端地址（如 "192.168.1.50:24881"）
    pub auto_connect_addr: String,
    /// 指定用于局域网设备搜索的网卡标识（空字符串表示自动扫描全部局域网网卡）
    pub discovery_interface: String,
    /// 作为受控方被远端控制时的键位与滚轮适配选项
    pub injection: InjectionOptions,
}

impl Default for AppConfig {
    fn default() -> Self {
        let host = hostname::get()
            .ok()
            .and_then(|s| s.into_string().ok())
            .filter(|s| !s.trim().is_empty())
            .unwrap_or_else(|| "MyComputer".into());

        // 默认 Windows 放在左侧（去右侧控 Mac），macOS 放在右侧（去左侧控 Windows）
        #[cfg(target_os = "macos")]
        let default_edge = Edge::Left;
        #[cfg(not(target_os = "macos"))]
        let default_edge = Edge::Right;

        Self {
            node_id: Uuid::new_v4().to_string(),
            device_name: host,
            tcp_port: DEFAULT_TCP_PORT,
            web_port: DEFAULT_WEB_PORT,
            // 默认演示配对口令，实际使用请在双端「互通偏好与加密设置」中修改为自定义高强度口令
            secret: "change-me-lan-pair".into(),
            peer_edge: default_edge,
            edge_switch_enabled: true,
            edge_dwell_ms: 55,
            clipboard_sync_enabled: true,
            auto_connect_addr: String::new(),
            discovery_interface: String::new(),
            injection: InjectionOptions::default(),
        }
    }
}

impl AppConfig {
    pub fn config_path() -> PathBuf {
        if let Some(proj) = ProjectDirs::from("local", "LanBridge", "LanBridge") {
            let dir = proj.config_dir();
            let _ = fs::create_dir_all(dir);
            return dir.join("config.json");
        }
        PathBuf::from("lanbridge-config.json")
    }

    pub fn load_or_create() -> Self {
        let path = Self::config_path();
        if let Ok(raw) = fs::read_to_string(&path) {
            if let Ok(cfg) = serde_json::from_str::<AppConfig>(&raw) {
                return cfg;
            }
        }
        let cfg = Self::default();
        let _ = cfg.save();
        cfg
    }

    pub fn save(&self) -> Result<()> {
        let path = Self::config_path();
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let json = serde_json::to_string_pretty(self)?;
        fs::write(path, json)?;
        Ok(())
    }
}
