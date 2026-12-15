//! LanBridge C ABI 静态库接口，供 ST-Player (Windows / macOS C++/Qt6) 直接静态链接，实现真·单进程整合。
//!
//! 内存释放约定：
//! - 所有返回 `char*` 的函数由调用方使用 `lb_free_string()` 释放；
//! - `lb_poll_screen_frame()` 返回的字节缓冲区由调用方使用 `lb_free_bytes()` 释放。

use lanbridge_core::{list_lan_interfaces, start_engine, AppConfig, EngineCommand, EngineHandle};
use lanbridge_proto::{
    ClipboardKind, InputEvent, LogicalKey, MouseButton, ScreenFrameMeta, ScreenStreamCmd,
};
use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::ptr::{copy_nonoverlapping, null_mut};
use std::sync::{Mutex, Once};
use std::time::Duration;
use tokio::runtime::{Builder, Runtime};

struct EmbeddedRuntime {
    rt: Runtime,
    engine: EngineHandle,
}

static EMBEDDED: Mutex<Option<EmbeddedRuntime>> = Mutex::new(None);
static LOG_INIT: Once = Once::new();

fn init_logging_once() {
    LOG_INIT.call_once(|| {
        let _ = tracing_subscriber::fmt()
            .with_env_filter(
                tracing_subscriber::EnvFilter::try_from_default_env()
                    .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("info")),
            )
            .with_target(false)
            .try_init();
    });
}

fn to_c_string(s: String) -> *mut c_char {
    match CString::new(s) {
        Ok(cs) => cs.into_raw(),
        Err(_) => null_mut(),
    }
}

unsafe fn from_c_str(ptr: *const c_char) -> Option<String> {
    if ptr.is_null() {
        return None;
    }
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .ok()
        .map(|s| s.to_string())
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_start() -> i32 {
    init_logging_once();
    let Ok(mut guard) = EMBEDDED.lock() else {
        return -1;
    };
    if guard.is_some() {
        return 0;
    }
    let Ok(rt) = Builder::new_multi_thread()
        .worker_threads(2)
        .thread_name("st-lanbridge-rt")
        .enable_all()
        .build()
    else {
        return -2;
    };

    let cfg = AppConfig::load_or_create();
    let auto_addr = cfg.auto_connect_addr.clone();
    let engine_res = rt.block_on(async { start_engine(cfg) });
    let Ok(engine) = engine_res else {
        rt.shutdown_timeout(Duration::from_millis(200));
        return -3;
    };

    if !auto_addr.trim().is_empty() {
        let _ = engine.send_cmd(EngineCommand::ConnectTo(auto_addr));
    }

    *guard = Some(EmbeddedRuntime { rt, engine });
    0
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_stop() {
    let embedded = {
        let Ok(mut guard) = EMBEDDED.lock() else {
            return;
        };
        guard.take()
    };
    if let Some(EmbeddedRuntime { rt, engine }) = embedded {
        let _ = engine.send_cmd(EngineCommand::Shutdown);
        std::thread::sleep(Duration::from_millis(90));
        drop(engine);
        rt.shutdown_timeout(Duration::from_millis(450));
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_is_running() -> i32 {
    EMBEDDED
        .lock()
        .map(|g| if g.is_some() { 1 } else { 0 })
        .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_get_status_json() -> *mut c_char {
    let Ok(guard) = EMBEDDED.lock() else {
        return null_mut();
    };
    let Some(ref em) = *guard else {
        return null_mut();
    };
    let snap = em.rt.block_on(em.engine.snapshot());
    match serde_json::to_string(&snap) {
        Ok(json) => to_c_string(json),
        Err(_) => null_mut(),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_load_config_json() -> *mut c_char {
    let cfg = AppConfig::load_or_create();
    match serde_json::to_string(&cfg) {
        Ok(json) => to_c_string(json),
        Err(_) => null_mut(),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_list_interfaces_json() -> *mut c_char {
    let ifaces = list_lan_interfaces();
    match serde_json::to_string(&ifaces) {
        Ok(json) => to_c_string(json),
        Err(_) => null_mut(),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_rescan_discovery() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em.engine.send_cmd(EngineCommand::RescanDiscovery).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_update_config_json(cfg_json: *const c_char) -> i32 {
    let Some(raw) = (unsafe { from_c_str(cfg_json) }) else {
        return -1;
    };
    let Ok(cfg) = serde_json::from_str::<AppConfig>(&raw) else {
        return -2;
    };
    let Ok(guard) = EMBEDDED.lock() else {
        return -3;
    };
    if let Some(ref em) = *guard {
        if em.engine.send_cmd(EngineCommand::UpdateConfig(cfg)).is_ok() {
            0
        } else {
            -4
        }
    } else if cfg.save().is_ok() {
        0
    } else {
        -5
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_connect(addr: *const c_char, save_auto_connect: i32) -> i32 {
    let Some(addr_str) = (unsafe { from_c_str(addr) }) else {
        return -1;
    };
    let Ok(guard) = EMBEDDED.lock() else {
        return -2;
    };
    let Some(ref em) = *guard else {
        return -3;
    };
    if save_auto_connect != 0 {
        let mut cfg = em.rt.block_on(em.engine.snapshot()).config;
        cfg.auto_connect_addr = addr_str.trim().to_string();
        let _ = em.engine.send_cmd(EngineCommand::UpdateConfig(cfg));
    }
    if em.engine.send_cmd(EngineCommand::ConnectTo(addr_str)).is_ok() {
        0
    } else {
        -4
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_disconnect() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em.engine.send_cmd(EngineCommand::Disconnect).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_toggle_remote() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em.engine.send_cmd(EngineCommand::ToggleRemote).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_force_local() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em.engine.send_cmd(EngineCommand::ForceLocal).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_send_test_clipboard(text: *const c_char) -> i32 {
    let content = unsafe { from_c_str(text) }
        .filter(|s| !s.trim().is_empty())
        .unwrap_or_else(|| "ST-Player 局域网剪贴板联通测试成功".to_string());
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em
        .engine
        .send_cmd(EngineCommand::SyncClipboardNow(
            ClipboardKind::Text,
            content.into_bytes(),
        ))
        .is_ok()
    {
        0
    } else {
        -3
    }
}

// ===== 局域网共享屏幕 + 远程控屏窗口 C ABI =====

#[unsafe(no_mangle)]
pub extern "C" fn lb_request_screen_start(fps: i32, max_width: i32, bitrate_kbps: i32) -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    let cmd = ScreenStreamCmd::Start {
        fps: fps.clamp(5, 60) as u8,
        max_width: max_width.clamp(640, 3840) as u32,
        bitrate_kbps: bitrate_kbps.clamp(500, 50000) as u32,
    };
    if em.engine.send_cmd(EngineCommand::SendScreenControl(cmd)).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_request_screen_stop() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em
        .engine
        .send_cmd(EngineCommand::SendScreenControl(ScreenStreamCmd::Stop))
        .is_ok()
    {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_request_screen_keyframe() -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em
        .engine
        .send_cmd(EngineCommand::SendScreenControl(
            ScreenStreamCmd::RequestKeyFrame,
        ))
        .is_ok()
    {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_send_screen_frame(
    width: i32,
    height: i32,
    codec: *const c_char,
    is_keyframe: i32,
    timestamp_ms: u64,
    data: *const u8,
    len: u32,
) -> i32 {
    if data.is_null() || len == 0 {
        return -1;
    }
    let codec_str = unsafe { from_c_str(codec) }.unwrap_or_else(|| "h264".into());
    let payload = unsafe { std::slice::from_raw_parts(data, len as usize) }.to_vec();
    let Ok(guard) = EMBEDDED.lock() else {
        return -2;
    };
    let Some(ref em) = *guard else {
        return -3;
    };
    let meta = ScreenFrameMeta {
        width: width.max(1) as u32,
        height: height.max(1) as u32,
        codec: codec_str,
        is_keyframe: is_keyframe != 0,
        timestamp_ms,
    };
    if em
        .engine
        .send_cmd(EngineCommand::SendScreenFrame { meta, payload })
        .is_ok()
    {
        0
    } else {
        -4
    }
}

/// 轮询对端发来的共享屏幕控制指令（有指令返回 JSON 字符串，否则 NULL；需用 lb_free_string 释放）
#[unsafe(no_mangle)]
pub extern "C" fn lb_poll_screen_cmd_json() -> *mut c_char {
    let Ok(guard) = EMBEDDED.lock() else {
        return null_mut();
    };
    let Some(ref em) = *guard else {
        return null_mut();
    };
    let Some(cmd) = em.engine.poll_screen_cmd() else {
        return null_mut();
    };
    match serde_json::to_string(&cmd) {
        Ok(json) => to_c_string(json),
        Err(_) => null_mut(),
    }
}

/// 轮询对端发来的最新视频帧；有帧返回 1 并填充全部输出参数，无帧返回 0。
/// 返回的 `*out_data` 需调用 `lb_free_bytes(*out_data, *out_len)` 释放。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_poll_screen_frame(
    out_w: *mut i32,
    out_h: *mut i32,
    out_codec: *mut c_char,
    codec_cap: i32,
    out_keyframe: *mut i32,
    out_ts: *mut u64,
    out_data: *mut *mut u8,
    out_len: *mut u32,
) -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return 0;
    };
    let Some(ref em) = *guard else {
        return 0;
    };
    let Some(frame) = em.engine.poll_screen_frame() else {
        return 0;
    };
    unsafe {
        if !out_w.is_null() {
            *out_w = frame.meta.width as i32;
        }
        if !out_h.is_null() {
            *out_h = frame.meta.height as i32;
        }
        if !out_codec.is_null() && codec_cap > 1 {
            let bytes = frame.meta.codec.as_bytes();
            let n = bytes.len().min((codec_cap - 1) as usize);
            copy_nonoverlapping(bytes.as_ptr(), out_codec as *mut u8, n);
            *(out_codec.add(n)) = 0;
        }
        if !out_keyframe.is_null() {
            *out_keyframe = if frame.meta.is_keyframe { 1 } else { 0 };
        }
        if !out_ts.is_null() {
            *out_ts = frame.meta.timestamp_ms;
        }
        let mut boxed = frame.payload.into_boxed_slice();
        let len = boxed.len() as u32;
        let ptr = boxed.as_mut_ptr();
        std::mem::forget(boxed);
        if !out_data.is_null() {
            *out_data = ptr;
        }
        if !out_len.is_null() {
            *out_len = len;
        }
    }
    1
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_free_bytes(ptr: *mut u8, len: u32) {
    if !ptr.is_null() && len > 0 {
        unsafe {
            let slice = std::ptr::slice_from_raw_parts_mut(ptr, len as usize);
            let _ = Box::from_raw(slice);
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_viewer_mouse_move_abs(x_ratio: f32, y_ratio: f32) -> i32 {
    send_viewer_ev(InputEvent::MouseMoveAbs { x_ratio, y_ratio })
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_viewer_mouse_button(button: i32, down: i32) -> i32 {
    let btn = match button {
        1 => MouseButton::Left,
        2 => MouseButton::Right,
        3 => MouseButton::Middle,
        4 => MouseButton::X1,
        5 => MouseButton::X2,
        _ => return -1,
    };
    send_viewer_ev(InputEvent::MouseButton {
        button: btn,
        down: down != 0,
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_viewer_mouse_wheel(dx: i32, dy: i32) -> i32 {
    send_viewer_ev(InputEvent::MouseWheel { dx, dy })
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_viewer_key(logical_key_u16: u16, down: i32) -> i32 {
    let Some(key) = LogicalKey::from_u16(logical_key_u16) else {
        return -1;
    };
    send_viewer_ev(InputEvent::Key {
        key,
        down: down != 0,
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn lb_viewer_release_all() -> i32 {
    send_viewer_ev(InputEvent::ReleaseAll)
}

fn send_viewer_ev(ev: InputEvent) -> i32 {
    let Ok(guard) = EMBEDDED.lock() else {
        return -1;
    };
    let Some(ref em) = *guard else {
        return -2;
    };
    if em.engine.send_cmd(EngineCommand::SendViewerInput(ev)).is_ok() {
        0
    } else {
        -3
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lb_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        unsafe {
            let _ = CString::from_raw(ptr);
        }
    }
}
