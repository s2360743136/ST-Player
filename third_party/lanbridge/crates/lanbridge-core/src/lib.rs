//! LanBridge 核心服务库（供独立可执行程序 lanbridge-app 与嵌入 ST-Player 的 lanbridge-ffi 共同复用）

pub mod config;
pub mod discovery;
pub mod engine;
pub mod transport;

pub use config::AppConfig;
pub use discovery::{list_lan_interfaces, LanInterfaceInfo};
pub use engine::{start_engine, ClipboardLogEntry, ControlMode, EngineCommand, EngineHandle, RuntimeSnapshot};
