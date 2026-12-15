//! 跨平台键鼠捕获、键鼠注入、剪贴板监听与权限探测统一接口

use anyhow::Result;
use lanbridge_proto::{ClipboardKind, Edge, InputEvent};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicU8, Ordering};
use std::sync::Arc;
use tokio::sync::mpsc::UnboundedSender;

#[cfg(target_os = "windows")]
mod windows;
#[cfg(target_os = "macos")]
mod macos;

/// 剪贴板单条最大允许同步字节数（20 MiB，足够覆盖 4K 截图 PNG）
pub const MAX_CLIPBOARD_BYTES: usize = 20 * 1024 * 1024;
/// 平台注入事件的魔数标记（"LANB"），用于在低级钩子/EventTap 里 100% 识别并放行自身注入事件
pub const INJECTED_EXTRA_INFO: usize = 0x4C41_4E42;

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct ScreenGeometry {
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PermissionStatus {
    pub accessibility_granted: bool,
    pub screen_recording_granted: bool,
    pub hint: String,
}

#[derive(Debug, Clone)]
pub struct ClipboardPayload {
    pub kind: ClipboardKind,
    pub sha256: [u8; 32],
    pub data: Vec<u8>,
}

/// 平台捕获线程向核心状态机上报的事件
#[derive(Debug, Clone)]
pub enum PlatformCaptureEvent {
    /// 物理鼠标在本地撞击拼接边缘并超过防误触阈值，请求切往远端
    EdgeHit { edge: Edge, pos_ratio: f32 },
    /// 用户按下切换热键（Ctrl+Alt+S），手动在本地与远端间切换
    HotkeyToggleRemote,
    /// 用户按下紧急逃生热键（Ctrl+Alt+Esc），强制立即释放并回到本地
    EmergencyRelease,
    /// 主控远端状态下捕获到的物理键鼠事件
    RemoteInput(InputEvent),
}

/// 输入注入行为选项（支持运行时动态更新）
#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct InjectionOptions {
    /// 是否互换 Ctrl 与 Win/Command（强烈推荐 Win <-> Mac 互通开启）
    pub swap_ctrl_meta: bool,
    /// 是否反转滚轮垂直方向（抵消 macOS 自然滚动差异）
    pub invert_scroll: bool,
    /// 滚轮速度倍率（默认 1.0）
    pub scroll_scale: f32,
}

impl Default for InjectionOptions {
    fn default() -> Self {
        Self {
            swap_ctrl_meta: true,
            invert_scroll: true,
            scroll_scale: 1.0,
        }
    }
}

/// 捕获线程与状态机之间的无锁共享控制状态
pub struct CaptureControl {
    /// 当前是否正处于主控远端状态（拦截并转发物理键鼠）
    pub capturing_remote: AtomicBool,
    /// 监听的屏幕拼接边缘（0=无, 1=Left, 2=Right, 3=Top, 4=Bottom）
    pub watch_edge: AtomicU8,
    /// 边缘防误触驻留时间（毫秒）
    pub edge_dwell_ms: AtomicU32,
    /// 当前是否允许远程快捷键切屏
    pub peer_connected: AtomicBool,
    /// Windows/macOS 切出时的停靠锚点
    pub anchor_x: AtomicI32,
    pub anchor_y: AtomicI32,
}

impl CaptureControl {
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            capturing_remote: AtomicBool::new(false),
            watch_edge: AtomicU8::new(0),
            edge_dwell_ms: AtomicU32::new(60),
            peer_connected: AtomicBool::new(false),
            anchor_x: AtomicI32::new(0),
            anchor_y: AtomicI32::new(0),
        })
    }

    pub fn set_watch_edge(&self, edge: Option<Edge>) {
        let v = match edge {
            None => 0,
            Some(Edge::Left) => 1,
            Some(Edge::Right) => 2,
            Some(Edge::Top) => 3,
            Some(Edge::Bottom) => 4,
        };
        self.watch_edge.store(v, Ordering::Relaxed);
    }

    pub fn get_watch_edge(&self) -> Option<Edge> {
        match self.watch_edge.load(Ordering::Relaxed) {
            1 => Some(Edge::Left),
            2 => Some(Edge::Right),
            3 => Some(Edge::Top),
            4 => Some(Edge::Bottom),
            _ => None,
        }
    }
}

pub fn sha256_bytes(data: &[u8]) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(data);
    let out = h.finalize();
    let mut arr = [0u8; 32];
    arr.copy_from_slice(&out);
    arr
}

/// 计算从指定边进入/返回时的屏幕物理/逻辑坐标（内缩 margin 像素防边缘反复弹跳）
pub fn edge_to_point(screen: ScreenGeometry, edge: Edge, pos_ratio: f32, margin: i32) -> (i32, i32) {
    let r = pos_ratio.clamp(0.02, 0.98);
    let min_x = screen.x + margin;
    let max_x = (screen.x + screen.width - 1 - margin).max(min_x);
    let min_y = screen.y + margin;
    let max_y = (screen.y + screen.height - 1 - margin).max(min_y);
    match edge {
        Edge::Left => (min_x, screen.y + ((screen.height as f32) * r) as i32),
        Edge::Right => (max_x, screen.y + ((screen.height as f32) * r) as i32),
        Edge::Top => (screen.x + ((screen.width as f32) * r) as i32, min_y),
        Edge::Bottom => (screen.x + ((screen.width as f32) * r) as i32, max_y),
    }
}

/// 平台句柄：统一封装各系统实现
pub struct PlatformBackend {
    #[cfg(target_os = "windows")]
    inner: windows::WindowsBackend,
    #[cfg(target_os = "macos")]
    inner: macos::MacosBackend,
}

impl PlatformBackend {
    pub fn init(
        control: Arc<CaptureControl>,
        capture_tx: UnboundedSender<PlatformCaptureEvent>,
        clipboard_tx: UnboundedSender<ClipboardPayload>,
    ) -> Result<Self> {
        #[cfg(target_os = "windows")]
        {
            Ok(Self {
                inner: windows::WindowsBackend::init(control, capture_tx, clipboard_tx)?,
            })
        }
        #[cfg(target_os = "macos")]
        {
            Ok(Self {
                inner: macos::MacosBackend::init(control, capture_tx, clipboard_tx)?,
            })
        }
    }

    pub fn screen_geometry(&self) -> ScreenGeometry {
        self.inner.screen_geometry()
    }

    pub fn check_permissions(&self) -> PermissionStatus {
        self.inner.check_permissions()
    }

    /// 进入主控远端模式（捕获物理键鼠、停靠本地光标）
    pub fn enter_remote_capture(&self, edge: Edge, pos_ratio: f32) {
        self.inner.enter_remote_capture(edge, pos_ratio);
    }

    /// 退出主控远端模式（释放本地键鼠、光标归位到返回边）
    pub fn leave_remote_capture(&self, return_edge: Edge, pos_ratio: f32) {
        self.inner.leave_remote_capture(return_edge, pos_ratio);
    }

    /// 受控方进入被控状态：初始化远端落点坐标
    pub fn begin_controlled(&self, entry_edge: Edge, pos_ratio: f32) {
        self.inner.begin_controlled(entry_edge, pos_ratio);
    }

    /// 受控方注入单个输入事件；若光标持续推过 `exit_edge` 边界则返回 `Some(pos_ratio)` 表示应回切主控方
    pub fn inject_input(
        &self,
        event: InputEvent,
        exit_edge: Edge,
        opts: InjectionOptions,
    ) -> Option<f32> {
        self.inner.inject_input(event, exit_edge, opts)
    }

    /// 远程桌面窗口模式注入输入事件（不触发边缘回切，支持绝对鼠标定位 MouseMoveAbs）
    pub fn inject_viewer_input(&self, event: InputEvent, opts: InjectionOptions) {
        self.inner.inject_viewer_input(event, opts);
    }

    /// 强制释放本机所有被注入且尚未抬起的按键和鼠标按钮
    pub fn release_all_injected(&self) {
        self.inner.release_all_injected();
    }

    /// 将远端同步过来的文本或 PNG 图片写入本机剪贴板（自动记录哈希防回环）
    pub fn set_clipboard(&self, payload: &ClipboardPayload) -> Result<()> {
        self.inner.set_clipboard(payload)
    }
}
