//! 统一跨平台逻辑键码定义（屏蔽 Windows VK 与 macOS CGKeyCode 差异）
//!
//! 传输层统一发送 `LogicalKey`（基于 USB HID / 标准美式键盘布局的物理逻辑键），
//! 接收端在 `lanbridge-platform` 内映射为本机原生键码，同时支持 Win Ctrl <-> Mac Cmd 智能映射。

use serde::{Deserialize, Serialize};

/// 修饰键状态位掩码
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Modifiers {
    pub ctrl: bool,
    pub alt: bool,
    pub shift: bool,
    /// Windows 上是 Win 键，macOS 上是 Command 键
    pub meta: bool,
    pub caps_lock: bool,
}

/// 跨平台逻辑键码
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[repr(u16)]
pub enum LogicalKey {
    // 字母键 A-Z
    KeyA = 1, KeyB, KeyC, KeyD, KeyE, KeyF, KeyG, KeyH, KeyI, KeyJ,
    KeyK, KeyL, KeyM, KeyN, KeyO, KeyP, KeyQ, KeyR, KeyS, KeyT,
    KeyU, KeyV, KeyW, KeyX, KeyY, KeyZ,

    // 主键盘数字 0-9
    Digit0 = 30, Digit1, Digit2, Digit3, Digit4,
    Digit5, Digit6, Digit7, Digit8, Digit9,

    // 功能键 F1-F12
    F1 = 50, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,

    // 控制与编辑键
    Escape = 70,
    Tab,
    CapsLock,
    Space,
    Enter,
    Backspace,
    Delete,
    Insert,
    Home,
    End,
    PageUp,
    PageDown,

    // 方向键
    ArrowUp = 90,
    ArrowDown,
    ArrowLeft,
    ArrowRight,

    // 标点符号
    Minus = 100,       // - _
    Equal,             // = +
    BracketLeft,       // [ {
    BracketRight,      // ] }
    Backslash,         // \ |
    Semicolon,         // ; :
    Quote,             // ' "
    Backquote,         // ` ~
    Comma,             // , <
    Period,            // . >
    Slash,             // / ?

    // 修饰键（左右区分）
    ControlLeft = 120,
    ControlRight,
    ShiftLeft,
    ShiftRight,
    AltLeft,
    AltRight,
    MetaLeft,          // Win 左 / Mac 左 Cmd
    MetaRight,         // Win 右 / Mac 右 Cmd

    // 小键盘
    Numpad0 = 140, Numpad1, Numpad2, Numpad3, Numpad4,
    Numpad5, Numpad6, Numpad7, Numpad8, Numpad9,
    NumpadDecimal,
    NumpadAdd,
    NumpadSubtract,
    NumpadMultiply,
    NumpadDivide,
    NumpadEnter,
    NumLock,

    // 系统与媒体键
    PrintScreen = 170,
    ScrollLock,
    Pause,
    ContextMenu,
    VolumeUp,
    VolumeDown,
    VolumeMute,
}

impl LogicalKey {
    /// 由标准数值编码还原逻辑键（供 C ABI 远程桌面窗口按枚举值直接透传）
    pub fn from_u16(v: u16) -> Option<Self> {
        use LogicalKey::*;
        Some(match v {
            1 => KeyA, 2 => KeyB, 3 => KeyC, 4 => KeyD, 5 => KeyE, 6 => KeyF, 7 => KeyG, 8 => KeyH,
            9 => KeyI, 10 => KeyJ, 11 => KeyK, 12 => KeyL, 13 => KeyM, 14 => KeyN, 15 => KeyO,
            16 => KeyP, 17 => KeyQ, 18 => KeyR, 19 => KeyS, 20 => KeyT, 21 => KeyU, 22 => KeyV,
            23 => KeyW, 24 => KeyX, 25 => KeyY, 26 => KeyZ,
            30 => Digit0, 31 => Digit1, 32 => Digit2, 33 => Digit3, 34 => Digit4,
            35 => Digit5, 36 => Digit6, 37 => Digit7, 38 => Digit8, 39 => Digit9,
            50 => F1, 51 => F2, 52 => F3, 53 => F4, 54 => F5, 55 => F6,
            56 => F7, 57 => F8, 58 => F9, 59 => F10, 60 => F11, 61 => F12,
            70 => Escape, 71 => Tab, 72 => CapsLock, 73 => Space, 74 => Enter, 75 => Backspace,
            76 => Delete, 77 => Insert, 78 => Home, 79 => End, 80 => PageUp, 81 => PageDown,
            90 => ArrowUp, 91 => ArrowDown, 92 => ArrowLeft, 93 => ArrowRight,
            100 => Minus, 101 => Equal, 102 => BracketLeft, 103 => BracketRight, 104 => Backslash,
            105 => Semicolon, 106 => Quote, 107 => Backquote, 108 => Comma, 109 => Period, 110 => Slash,
            120 => ControlLeft, 121 => ControlRight, 122 => ShiftLeft, 123 => ShiftRight,
            124 => AltLeft, 125 => AltRight, 126 => MetaLeft, 127 => MetaRight,
            140 => Numpad0, 141 => Numpad1, 142 => Numpad2, 143 => Numpad3, 144 => Numpad4,
            145 => Numpad5, 146 => Numpad6, 147 => Numpad7, 148 => Numpad8, 149 => Numpad9,
            150 => NumpadDecimal, 151 => NumpadAdd, 152 => NumpadSubtract, 153 => NumpadMultiply,
            154 => NumpadDivide, 155 => NumpadEnter, 156 => NumLock,
            170 => PrintScreen, 171 => ScrollLock, 172 => Pause, 173 => ContextMenu,
            174 => VolumeUp, 175 => VolumeDown, 176 => VolumeMute,
            _ => return None,
        })
    }

    /// 判断是否为修饰键（macOS 注入修饰键时需走 CGEventType::FlagsChanged）
    pub fn is_modifier(self) -> bool {
        matches!(
            self,
            Self::ControlLeft
                | Self::ControlRight
                | Self::ShiftLeft
                | Self::ShiftRight
                | Self::AltLeft
                | Self::AltRight
                | Self::MetaLeft
                | Self::MetaRight
                | Self::CapsLock
        )
    }

    /// 跨系统 Ctrl <-> Command 互换映射：
    /// 开启后，Windows 的 Ctrl 在 Mac 上表现为主快捷修饰键 Command，
    /// Windows 的 Win 键在 Mac 上表现为 Control；反之亦然。
    pub fn swap_ctrl_meta(self) -> Self {
        match self {
            Self::ControlLeft => Self::MetaLeft,
            Self::ControlRight => Self::MetaRight,
            Self::MetaLeft => Self::ControlLeft,
            Self::MetaRight => Self::ControlRight,
            other => other,
        }
    }
}
