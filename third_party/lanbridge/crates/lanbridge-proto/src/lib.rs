//! LanBridge 跨平台通信协议、逻辑键码表与加密帧封装
//!
//! 设计原则：
//! 1. 一期覆盖：局域网自动发现、密钥挑战认证、高频低延迟键鼠透传、文本/PNG 剪贴板双向同步、心跳与紧急释放。
//! 2. 二期预留：协议已内建 ScreenStreamControl / ScreenVideoFrame 帧类型，后续叠加 DXGI/ScreenCaptureKit 投屏无需破坏兼容性。
//! 3. 所有跨网数据包走 ChaCha20-Poly1305 AEAD 加密，密钥由用户配对码经域分离 SHA-256 派生，仅限内网互信设备通信。

pub mod crypto;
pub mod keymap;
pub mod message;

pub use crypto::{CipherState, derive_key, handshake_auth_proof};
pub use keymap::{LogicalKey, Modifiers};
pub use message::{
    ClipboardKind, DiscoveryBeacon, Edge, InputEvent, MouseButton, OsKind, PeerInfo,
    ProtocolError, ScreenFrameMeta, ScreenStreamCmd, WireMessage, PROTOCOL_VERSION,
};
