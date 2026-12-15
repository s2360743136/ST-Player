//! 协议消息定义与紧凑帧编解码
//!
//! 帧格式（加密后写入 TCP 流）：
//! `[4 字节大端密文长度 u32] [12 字节 nonce] [密文 + 16 字节 Poly1305 Tag]`
//!
//! 明文内部结构：
//! `[1 字节帧类型 tag] [负载]`
//! - Tag 0x01: 控制/JSON 消息（握手、心跳、切屏、配置、二期流控制）
//! - Tag 0x02: 极简高频输入事件（紧凑二进制，鼠标移动仅 6 字节，零 JSON 开销）
//! - Tag 0x03: 剪贴板二进制负载（[1B kind][32B sha256][payload...]，避免图片 base64 膨胀）
//! - Tag 0x04: 二期预留视频流帧（[4B meta_len][meta json][h264/hevc nalu bytes]）

use crate::keymap::LogicalKey;
use serde::{Deserialize, Serialize};
use thiserror::Error;

pub const PROTOCOL_VERSION: u16 = 1;
/// 单帧最大限制：32 MiB（足够容纳高清 4K PNG 截图及二期关键帧，同时防止异常包 OOM）
pub const MAX_FRAME_LEN: usize = 32 * 1024 * 1024;

#[derive(Debug, Error)]
pub enum ProtocolError {
    #[error("I/O 错误: {0}")]
    Io(#[from] std::io::Error),
    #[error("加密或校验失败（请检查两端配对码是否一致）")]
    Crypto,
    #[error("帧长度非法或超出上限: {0}")]
    InvalidLength(usize),
    #[error("协议消息反序列化失败: {0}")]
    Decode(String),
    #[error("协议版本不匹配: 本地={local}, 对端={remote}")]
    VersionMismatch { local: u16, remote: u16 },
    #[error("配对认证失败")]
    AuthFailed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum OsKind {
    Windows,
    Macos,
    Linux,
}

impl OsKind {
    pub fn current() -> Self {
        #[cfg(target_os = "windows")]
        {
            Self::Windows
        }
        #[cfg(target_os = "macos")]
        {
            Self::Macos
        }
        #[cfg(not(any(target_os = "windows", target_os = "macos")))]
        {
            Self::Linux
        }
    }
}

/// 对端位于本机屏幕的哪一侧
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Edge {
    Left,
    Right,
    Top,
    Bottom,
}

impl Edge {
    /// 获取相对边缘（例如我从右边缘出去，进入对方屏幕的左边缘）
    pub fn opposite(self) -> Self {
        match self {
            Self::Left => Self::Right,
            Self::Right => Self::Left,
            Self::Top => Self::Bottom,
            Self::Bottom => Self::Top,
        }
    }
}

/// 局域网 UDP 广播发现信标（明文仅含非敏感主机描述，不包含配对码）
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DiscoveryBeacon {
    pub protocol_version: u16,
    pub node_id: String,
    pub name: String,
    pub os: OsKind,
    pub tcp_port: u16,
    pub screen_width: u32,
    pub screen_height: u32,
    /// 为 true 时表示主动探测包，对端收到后应立即向发送方 24882 端口单播回发一次信标（兼容旧版默认 false）
    #[serde(default)]
    pub request_reply: bool,
}

/// 已连接对端的基本信息
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PeerInfo {
    pub node_id: String,
    pub name: String,
    pub os: OsKind,
    pub screen_width: u32,
    pub screen_height: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[repr(u8)]
pub enum MouseButton {
    Left = 1,
    Right = 2,
    Middle = 3,
    X1 = 4,
    X2 = 5,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[repr(u8)]
pub enum ClipboardKind {
    Text = 1,
    PngImage = 2,
}

/// 高频键鼠输入事件
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub enum InputEvent {
    /// 相对鼠标位移（平滑跨屏控制）
    MouseMoveRel { dx: i32, dy: i32 },
    /// 绝对鼠标位置（归一化 [0.0, 1.0]，用于远程桌面查看窗口指哪打哪）
    MouseMoveAbs { x_ratio: f32, y_ratio: f32 },
    /// 鼠标按键按下/抬起
    MouseButton { button: MouseButton, down: bool },
    /// 滚轮滚动（dx 水平，dy 垂直；单位以 Windows 120 为一格或平滑增量）
    MouseWheel { dx: i32, dy: i32 },
    /// 逻辑按键按下/抬起
    Key { key: LogicalKey, down: bool },
    /// 强制释放对端所有按下的键和鼠标按钮（断线/回切防粘滞）
    ReleaseAll,
}

/// 二期预留：屏幕共享流控制信令
#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum ScreenStreamCmd {
    Start { fps: u8, max_width: u32, bitrate_kbps: u32 },
    Stop,
    RequestKeyFrame,
}

/// 二期预留：屏幕视频帧元数据
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ScreenFrameMeta {
    pub width: u32,
    pub height: u32,
    pub codec: String,
    pub is_keyframe: bool,
    pub timestamp_ms: u64,
}

/// 顶层协议消息
#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum WireMessage {
    /// 首次握手问候（包含随机挑战与对端信息）
    Hello {
        protocol_version: u16,
        peer: PeerInfo,
        nonce: [u8; 16],
        auth_proof: [u8; 32],
    },
    /// 握手确认
    HelloAck {
        accepted: bool,
        reason: String,
    },
    /// 心跳保活（用于测量局域网 RTT 及 1.5s 断线防死锁释放）
    Ping { seq: u64, sent_ms: u64 },
    Pong { seq: u64, sent_ms: u64 },
    /// 屏幕分辨率变化同步
    ScreenInfo { width: u32, height: u32 },
    /// 主控方光标跨出边缘，进入对端屏幕
    EnterRemote {
        /// 对端应从哪一条边进入（已是对端视角，如 Left）
        entry_edge: Edge,
        /// 沿边缘的归一化坐标 [0.0, 1.0]
        pos_ratio: f32,
    },
    /// 受控方光标撞回边界，通知主控方收回控制权
    LeaveRemote {
        /// 主控端应从哪一条边回来
        return_edge: Edge,
        /// 沿边缘的归一化坐标 [0.0, 1.0]
        pos_ratio: f32,
    },
    /// 跨屏模式键鼠输入事件
    Input(InputEvent),
    /// 远程桌面窗口模式键鼠输入事件（不抢占本地全局鼠标钩子，独立作用于对端桌面）
    ViewerInput(InputEvent),
    /// 双向剪贴板更新（纯文本 UTF-8 或 PNG 字节流）
    Clipboard {
        kind: ClipboardKind,
        sha256: [u8; 32],
        data: Vec<u8>,
    },
    /// 二期预留：屏幕共享控制
    ScreenControl(ScreenStreamCmd),
    /// 二期预留：屏幕视频帧
    ScreenFrame {
        meta: ScreenFrameMeta,
        payload: Vec<u8>,
    },
}

const TAG_JSON: u8 = 0x01;
const TAG_INPUT: u8 = 0x02;
const TAG_CLIPBOARD: u8 = 0x03;
const TAG_SCREEN_FRAME: u8 = 0x04;
const TAG_VIEWER_INPUT: u8 = 0x05;

fn encode_input_event(tag: u8, ev: &InputEvent) -> Result<Vec<u8>, ProtocolError> {
    let mut buf = Vec::with_capacity(16);
    buf.push(tag);
    match *ev {
        InputEvent::MouseMoveRel { dx, dy } => {
            buf.push(1);
            buf.extend_from_slice(&dx.to_be_bytes());
            buf.extend_from_slice(&dy.to_be_bytes());
        }
        InputEvent::MouseButton { button, down } => {
            buf.push(2);
            buf.push(button as u8);
            buf.push(u8::from(down));
        }
        InputEvent::MouseWheel { dx, dy } => {
            buf.push(3);
            buf.extend_from_slice(&dx.to_be_bytes());
            buf.extend_from_slice(&dy.to_be_bytes());
        }
        InputEvent::Key { key, down } => {
            buf.push(4);
            let code =
                serde_json::to_vec(&key).map_err(|e| ProtocolError::Decode(e.to_string()))?;
            buf.push(u8::from(down));
            buf.extend_from_slice(&(code.len() as u16).to_be_bytes());
            buf.extend_from_slice(&code);
        }
        InputEvent::ReleaseAll => {
            buf.push(5);
        }
        InputEvent::MouseMoveAbs { x_ratio, y_ratio } => {
            buf.push(6);
            buf.extend_from_slice(&x_ratio.to_be_bytes());
            buf.extend_from_slice(&y_ratio.to_be_bytes());
        }
    }
    Ok(buf)
}

fn decode_input_event(rest: &[u8]) -> Result<InputEvent, ProtocolError> {
    let (&kind, body) = rest
        .split_first()
        .ok_or_else(|| ProtocolError::Decode("输入帧缺少子类型".into()))?;
    match kind {
        1 if body.len() == 8 => {
            let dx = i32::from_be_bytes(body[0..4].try_into().unwrap());
            let dy = i32::from_be_bytes(body[4..8].try_into().unwrap());
            Ok(InputEvent::MouseMoveRel { dx, dy })
        }
        2 if body.len() == 2 => {
            let button = match body[0] {
                1 => MouseButton::Left,
                2 => MouseButton::Right,
                3 => MouseButton::Middle,
                4 => MouseButton::X1,
                5 => MouseButton::X2,
                x => return Err(ProtocolError::Decode(format!("未知鼠标键: {x}"))),
            };
            Ok(InputEvent::MouseButton {
                button,
                down: body[1] != 0,
            })
        }
        3 if body.len() == 8 => {
            let dx = i32::from_be_bytes(body[0..4].try_into().unwrap());
            let dy = i32::from_be_bytes(body[4..8].try_into().unwrap());
            Ok(InputEvent::MouseWheel { dx, dy })
        }
        4 if body.len() >= 3 => {
            let down = body[0] != 0;
            let len = u16::from_be_bytes([body[1], body[2]]) as usize;
            if body.len() != 3 + len {
                return Err(ProtocolError::Decode("按键帧长度异常".into()));
            }
            let key: LogicalKey = serde_json::from_slice(&body[3..])
                .map_err(|e| ProtocolError::Decode(e.to_string()))?;
            Ok(InputEvent::Key { key, down })
        }
        5 => Ok(InputEvent::ReleaseAll),
        6 if body.len() == 8 => {
            let x_ratio = f32::from_be_bytes(body[0..4].try_into().unwrap());
            let y_ratio = f32::from_be_bytes(body[4..8].try_into().unwrap());
            Ok(InputEvent::MouseMoveAbs { x_ratio, y_ratio })
        }
        _ => Err(ProtocolError::Decode(format!("非法输入帧子类型: {kind}"))),
    }
}

impl WireMessage {
    /// 编码为紧凑明文字节流（高频输入与大剪贴板图片均走零膨胀二进制路径）
    pub fn encode(&self) -> Result<Vec<u8>, ProtocolError> {
        match self {
            WireMessage::Input(ev) => encode_input_event(TAG_INPUT, ev),
            WireMessage::ViewerInput(ev) => encode_input_event(TAG_VIEWER_INPUT, ev),
            WireMessage::Clipboard { kind, sha256, data } => {
                let mut buf = Vec::with_capacity(1 + 1 + 32 + data.len());
                buf.push(TAG_CLIPBOARD);
                buf.push(*kind as u8);
                buf.extend_from_slice(sha256);
                buf.extend_from_slice(data);
                Ok(buf)
            }
            WireMessage::ScreenFrame { meta, payload } => {
                let meta_bytes =
                    serde_json::to_vec(meta).map_err(|e| ProtocolError::Decode(e.to_string()))?;
                let mut buf = Vec::with_capacity(1 + 4 + meta_bytes.len() + payload.len());
                buf.push(TAG_SCREEN_FRAME);
                buf.extend_from_slice(&(meta_bytes.len() as u32).to_be_bytes());
                buf.extend_from_slice(&meta_bytes);
                buf.extend_from_slice(payload);
                Ok(buf)
            }
            other => {
                let json =
                    serde_json::to_vec(other).map_err(|e| ProtocolError::Decode(e.to_string()))?;
                let mut buf = Vec::with_capacity(1 + json.len());
                buf.push(TAG_JSON);
                buf.extend_from_slice(&json);
                Ok(buf)
            }
        }
    }

    /// 从明文字节流解码
    pub fn decode(bytes: &[u8]) -> Result<Self, ProtocolError> {
        let (&tag, rest) = bytes
            .split_first()
            .ok_or_else(|| ProtocolError::Decode("空帧".into()))?;
        match tag {
            TAG_JSON => serde_json::from_slice(rest)
                .map_err(|e| ProtocolError::Decode(format!("JSON 解析失败: {e}"))),
            TAG_INPUT => Ok(WireMessage::Input(decode_input_event(rest)?)),
            TAG_VIEWER_INPUT => Ok(WireMessage::ViewerInput(decode_input_event(rest)?)),
            TAG_CLIPBOARD => {
                if rest.len() < 33 {
                    return Err(ProtocolError::Decode("剪贴板帧头部不完整".into()));
                }
                let kind = match rest[0] {
                    1 => ClipboardKind::Text,
                    2 => ClipboardKind::PngImage,
                    x => return Err(ProtocolError::Decode(format!("未知剪贴板类型: {x}"))),
                };
                let mut sha256 = [0u8; 32];
                sha256.copy_from_slice(&rest[1..33]);
                let data = rest[33..].to_vec();
                Ok(WireMessage::Clipboard { kind, sha256, data })
            }
            TAG_SCREEN_FRAME => {
                if rest.len() < 4 {
                    return Err(ProtocolError::Decode("视频帧头不完整".into()));
                }
                let meta_len = u32::from_be_bytes(rest[0..4].try_into().unwrap()) as usize;
                if rest.len() < 4 + meta_len {
                    return Err(ProtocolError::Decode("视频帧元数据截断".into()));
                }
                let meta: ScreenFrameMeta = serde_json::from_slice(&rest[4..4 + meta_len])
                    .map_err(|e| ProtocolError::Decode(e.to_string()))?;
                let payload = rest[4 + meta_len..].to_vec();
                Ok(WireMessage::ScreenFrame { meta, payload })
            }
            other => Err(ProtocolError::Decode(format!("未知帧类型: {other:#x}"))),
        }
    }
}
