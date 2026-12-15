//! Windows 平台实现：
//! - 捕获：WH_MOUSE_LL + WH_KEYBOARD_LL + Raw Input (WM_INPUT) 无限相对位移
//! - 注入：SendInput（绝对鼠标坐标 + 扩展键支持 + 防粘滞一键释放）
//! - 剪贴板：AddClipboardFormatListener 监听 + CF_UNICODETEXT / CF_DIB / PNG 双向无损互通

use crate::{
    edge_to_point, sha256_bytes, CaptureControl, ClipboardPayload, InjectionOptions,
    PermissionStatus, PlatformCaptureEvent, ScreenGeometry, INJECTED_EXTRA_INFO,
    MAX_CLIPBOARD_BYTES,
};
use anyhow::{anyhow, Result};
use image::{DynamicImage, ImageFormat};
use lanbridge_proto::{ClipboardKind, Edge, InputEvent, LogicalKey, MouseButton};
use std::collections::HashSet;
use std::ffi::OsStr;
use std::io::Cursor;
use std::mem::{size_of, zeroed};
use std::os::windows::ffi::OsStrExt;
use std::ptr::{copy_nonoverlapping, null, null_mut};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex, RwLock};
use std::time::{Duration, Instant};
use tokio::sync::mpsc::UnboundedSender;
use tracing::{debug, info, warn};
use windows_sys::Win32::Foundation::{HGLOBAL, HWND, LPARAM, LRESULT, POINT, WPARAM};
use windows_sys::Win32::Graphics::Gdi::BI_BITFIELDS;
use windows_sys::Win32::System::DataExchange::{
    AddClipboardFormatListener, CloseClipboard, EmptyClipboard, GetClipboardData,
    IsClipboardFormatAvailable, OpenClipboard, RegisterClipboardFormatW,
    RemoveClipboardFormatListener, SetClipboardData,
};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::Memory::{
    GlobalAlloc, GlobalLock, GlobalSize, GlobalUnlock, GMEM_MOVEABLE,
};
use windows_sys::Win32::System::Threading::GetCurrentThreadId;
use windows_sys::Win32::UI::HiDpi::{
    SetProcessDpiAwarenessContext, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2,
};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, INPUT_MOUSE, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY,
    KEYEVENTF_KEYUP, MOUSEEVENTF_ABSOLUTE, MOUSEEVENTF_HWHEEL, MOUSEEVENTF_LEFTDOWN,
    MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MOVE,
    MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_VIRTUALDESK, MOUSEEVENTF_WHEEL,
    MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, MOUSEINPUT, VK_ADD, VK_APPS, VK_BACK, VK_CAPITAL,
    VK_CONTROL, VK_DECIMAL, VK_DELETE, VK_DIVIDE, VK_DOWN, VK_END, VK_ESCAPE, VK_F1, VK_F10,
    VK_F11, VK_F12, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_HOME, VK_INSERT,
    VK_LCONTROL, VK_LEFT, VK_LMENU, VK_LSHIFT, VK_LWIN, VK_MENU, VK_MULTIPLY, VK_NEXT,
    VK_NUMLOCK, VK_NUMPAD0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4, VK_NUMPAD5,
    VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, VK_OEM_1, VK_OEM_2, VK_OEM_3, VK_OEM_4,
    VK_OEM_5, VK_OEM_6, VK_OEM_7, VK_OEM_COMMA, VK_OEM_MINUS, VK_OEM_PERIOD, VK_OEM_PLUS,
    VK_PAUSE, VK_PRIOR, VK_RCONTROL, VK_RETURN, VK_RIGHT, VK_RMENU, VK_RSHIFT, VK_RWIN, VK_SCROLL,
    VK_SHIFT, VK_SNAPSHOT, VK_SPACE, VK_SUBTRACT, VK_TAB, VK_UP, VK_VOLUME_DOWN, VK_VOLUME_MUTE,
    VK_VOLUME_UP,
};
use windows_sys::Win32::UI::Input::{
    GetRawInputData, RegisterRawInputDevices, HRAWINPUT, MOUSE_MOVE_ABSOLUTE, RAWINPUT,
    RAWINPUTDEVICE, RAWINPUTHEADER, RIDEV_INPUTSINK, RID_INPUT, RIM_TYPEMOUSE,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CallNextHookEx, CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW,
    GetCursorPos, GetMessageW, GetSystemMetrics, PostThreadMessageW, RegisterClassW, SetCursorPos,
    SetWindowsHookExW, TranslateMessage, UnhookWindowsHookEx, HHOOK, HWND_MESSAGE,
    KBDLLHOOKSTRUCT, LLKHF_EXTENDED, MSLLHOOKSTRUCT, MSG, SM_CXSCREEN, SM_CXVIRTUALSCREEN,
    SM_CYSCREEN, SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN, WH_KEYBOARD_LL,
    WH_MOUSE_LL, WM_CLIPBOARDUPDATE, WM_INPUT, WM_KEYDOWN, WM_KEYUP, WM_LBUTTONDOWN, WM_LBUTTONUP,
    WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MOUSEHWHEEL, WM_MOUSEMOVE, WM_MOUSEWHEEL, WM_QUIT,
    WM_RBUTTONDOWN, WM_RBUTTONUP, WM_SYSKEYDOWN, WM_SYSKEYUP, WM_XBUTTONDOWN, WM_XBUTTONUP,
    WNDCLASSW, XBUTTON1, XBUTTON2,
};

const CF_DIB: u32 = 8;
const CF_UNICODETEXT: u32 = 13;
const LLMHF_INJECTED: u32 = 0x0000_0001;

/// 钩子线程全局上下文（Win32 WH_*_LL 回调不允许传递自定义 user_data，需走静态全局槽）
struct HookRuntime {
    control: Arc<CaptureControl>,
    capture_tx: UnboundedSender<PlatformCaptureEvent>,
    clipboard_tx: UnboundedSender<ClipboardPayload>,
    last_remote_clip_hash: Arc<Mutex<Option<[u8; 32]>>>,
    edge_state: Mutex<EdgeDwellState>,
    mod_state: Mutex<PhysicalModState>,
    png_format_id: u32,
}

#[derive(Default)]
struct EdgeDwellState {
    entered_at: Option<Instant>,
    active_edge: Option<Edge>,
    cooldown_until: Option<Instant>,
    push_accum: i32,
}

#[derive(Default)]
struct PhysicalModState {
    ctrl: bool,
    alt: bool,
}

static HOOK_RT: RwLock<Option<Arc<HookRuntime>>> = RwLock::new(None);

fn current_hook_rt() -> Option<Arc<HookRuntime>> {
    HOOK_RT.read().ok().and_then(|g| g.clone())
}

#[derive(Default)]
struct InjectorState {
    cur_x: i32,
    cur_y: i32,
    entered_controlled_at: Option<Instant>,
    pressed_keys: HashSet<LogicalKey>,
    pressed_buttons: HashSet<u8>,
}

pub struct WindowsBackend {
    control: Arc<CaptureControl>,
    last_remote_clip_hash: Arc<Mutex<Option<[u8; 32]>>>,
    injector: Mutex<InjectorState>,
    png_format_id: u32,
    running: Arc<AtomicBool>,
    hook_thread_id: Arc<AtomicU32>,
    hook_thread: Mutex<Option<std::thread::JoinHandle<()>>>,
}

impl Drop for WindowsBackend {
    fn drop(&mut self) {
        self.control.capturing_remote.store(false, Ordering::SeqCst);
        self.control.set_watch_edge(None);
        self.release_all_injected();
        self.running.store(false, Ordering::SeqCst);
        let tid = self.hook_thread_id.load(Ordering::SeqCst);
        if tid != 0 {
            unsafe {
                let _ = PostThreadMessageW(tid, WM_QUIT, 0, 0);
            }
        }
        if let Ok(mut guard) = self.hook_thread.lock() {
            if let Some(handle) = guard.take() {
                let _ = handle.join();
            }
        }
        if let Ok(mut rt_guard) = HOOK_RT.write() {
            *rt_guard = None;
        }
    }
}

impl WindowsBackend {
    pub fn init(
        control: Arc<CaptureControl>,
        capture_tx: UnboundedSender<PlatformCaptureEvent>,
        clipboard_tx: UnboundedSender<ClipboardPayload>,
    ) -> Result<Self> {
        unsafe {
            // 优先启用 Per-Monitor DPI V2，保证多屏和高缩放(如 150%)下坐标全部是真实物理像素
            let _ = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }

        let png_format_id = register_png_clipboard_format();
        let last_remote_clip_hash = Arc::new(Mutex::new(None));
        let rt = Arc::new(HookRuntime {
            control: control.clone(),
            capture_tx,
            clipboard_tx,
            last_remote_clip_hash: last_remote_clip_hash.clone(),
            edge_state: Mutex::new(EdgeDwellState::default()),
            mod_state: Mutex::new(PhysicalModState::default()),
            png_format_id,
        });

        if let Ok(mut rt_guard) = HOOK_RT.write() {
            *rt_guard = Some(rt);
        }
        let running = Arc::new(AtomicBool::new(true));
        let running_clone = running.clone();
        let hook_thread_id = Arc::new(AtomicU32::new(0));
        let tid_clone = hook_thread_id.clone();

        let join_handle = std::thread::Builder::new()
            .name("lanbridge-win-hooks".into())
            .spawn(move || {
                tid_clone.store(unsafe { GetCurrentThreadId() }, Ordering::SeqCst);
                if let Err(e) = run_win32_message_loop(running_clone) {
                    warn!("Windows 输入/剪贴板监听循环异常退出: {e}");
                }
                tid_clone.store(0, Ordering::SeqCst);
            })?;

        Ok(Self {
            control,
            last_remote_clip_hash,
            injector: Mutex::new(InjectorState::default()),
            png_format_id,
            running,
            hook_thread_id,
            hook_thread: Mutex::new(Some(join_handle)),
        })
    }

    pub fn screen_geometry(&self) -> ScreenGeometry {
        query_primary_screen()
    }

    pub fn check_permissions(&self) -> PermissionStatus {
        PermissionStatus {
            accessibility_granted: true,
            screen_recording_granted: true,
            hint: "Windows 端无需额外系统权限（如需控制管理员权限窗口，请以管理员身份运行本程序）"
                .into(),
        }
    }

    pub fn enter_remote_capture(&self, edge: Edge, pos_ratio: f32) {
        let screen = self.screen_geometry();
        let safe_ratio = if pos_ratio < 0.0 { 0.5 } else { pos_ratio };
        // 把物理指针停靠在目标拼接边缘的 1px 处（视觉上仿佛已滑出屏幕），相对位移由 WM_INPUT Raw Input 无限读取
        let (ax, ay) = edge_to_point(screen, edge, safe_ratio, 0);
        self.control.anchor_x.store(ax, Ordering::Relaxed);
        self.control.anchor_y.store(ay, Ordering::Relaxed);
        self.control.capturing_remote.store(true, Ordering::SeqCst);
        unsafe {
            let _ = SetCursorPos(ax, ay);
        }
        debug!("Windows 进入主控远端模式，停靠锚点=({ax}, {ay})");
    }

    pub fn leave_remote_capture(&self, return_edge: Edge, pos_ratio: f32) {
        self.control.capturing_remote.store(false, Ordering::SeqCst);
        let screen = self.screen_geometry();
        let safe_ratio = if pos_ratio < 0.0 { 0.5 } else { pos_ratio };
        let (rx, ry) = edge_to_point(screen, return_edge, safe_ratio, 24);
        if let Some(rt) = current_hook_rt() {
            if let Ok(mut st) = rt.edge_state.lock() {
                st.entered_at = None;
                st.active_edge = None;
                st.push_accum = 0;
                // 360ms 冷却防刚切回本机时惯性滑出再次触发
                st.cooldown_until = Some(Instant::now() + Duration::from_millis(360));
            }
        }
        unsafe {
            let _ = SetCursorPos(rx, ry);
        }
        debug!("Windows 退出主控远端模式，指针归位=({rx}, {ry})");
    }

    pub fn begin_controlled(&self, entry_edge: Edge, pos_ratio: f32) {
        let screen = self.screen_geometry();
        let (x, y) = if pos_ratio < 0.0 {
            // 手动切换控制权：光标直接落到屏幕中央
            (screen.x + screen.width / 2, screen.y + screen.height / 2)
        } else {
            // 滑边切入：内缩 28px 防止刚进入时手微抖立即弹回
            edge_to_point(screen, entry_edge, pos_ratio, 28)
        };
        if let Ok(mut st) = self.injector.lock() {
            st.cur_x = x;
            st.cur_y = y;
            st.entered_controlled_at = Some(Instant::now());
        }
        inject_mouse_move_abs(x, y);
        debug!("Windows 进入被控状态，起始坐标=({x}, {y})");
    }

    pub fn inject_input(
        &self,
        event: InputEvent,
        exit_edge: Edge,
        opts: InjectionOptions,
    ) -> Option<f32> {
        let screen = self.screen_geometry();
        let mut st = self.injector.lock().ok()?;

        match event {
            InputEvent::MouseMoveRel { dx, dy } => {
                let raw_x = st.cur_x + dx;
                let raw_y = st.cur_y + dy;

                // 入场后 350ms 防弹回保护期内不判定退出，且需要持续推过边界 >12px 才返回主控端
                let in_grace = st
                    .entered_controlled_at
                    .map(|t| t.elapsed() < Duration::from_millis(350))
                    .unwrap_or(false);
                let hit_exit = !in_grace
                    && match exit_edge {
                        Edge::Left => raw_x < screen.x - 12 && dx < 0,
                        Edge::Right => raw_x > screen.x + screen.width + 11 && dx > 0,
                        Edge::Top => raw_y < screen.y - 12 && dy < 0,
                        Edge::Bottom => raw_y > screen.y + screen.height + 11 && dy > 0,
                    };
                if hit_exit {
                    let ratio = match exit_edge {
                        Edge::Left | Edge::Right => {
                            (raw_y - screen.y) as f32 / (screen.height.max(1) as f32)
                        }
                        Edge::Top | Edge::Bottom => {
                            (raw_x - screen.x) as f32 / (screen.width.max(1) as f32)
                        }
                    };
                    return Some(ratio.clamp(0.02, 0.98));
                }

                let clamped_x = raw_x.clamp(screen.x, screen.x + screen.width - 1);
                let clamped_y = raw_y.clamp(screen.y, screen.y + screen.height - 1);
                st.cur_x = clamped_x;
                st.cur_y = clamped_y;
                inject_mouse_move_abs(clamped_x, clamped_y);
            }
            InputEvent::MouseMoveAbs { x_ratio, y_ratio } => {
                let x = screen.x + (x_ratio.clamp(0.0, 1.0) * (screen.width - 1).max(1) as f32).round() as i32;
                let y = screen.y + (y_ratio.clamp(0.0, 1.0) * (screen.height - 1).max(1) as f32).round() as i32;
                st.cur_x = x;
                st.cur_y = y;
                inject_mouse_move_abs(x, y);
            }
            InputEvent::MouseButton { button, down } => {
                if down {
                    st.pressed_buttons.insert(button as u8);
                } else {
                    st.pressed_buttons.remove(&(button as u8));
                }
                inject_mouse_button(button, down);
            }
            InputEvent::MouseWheel { dx, dy } => {
                let sign = if opts.invert_scroll { -1.0 } else { 1.0 };
                let scaled_dy = ((dy as f32) * opts.scroll_scale * sign).round() as i32;
                let scaled_dx = ((dx as f32) * opts.scroll_scale).round() as i32;
                if scaled_dy != 0 {
                    inject_mouse_wheel(false, scaled_dy);
                }
                if scaled_dx != 0 {
                    inject_mouse_wheel(true, scaled_dx);
                }
            }
            InputEvent::Key { key, down } => {
                let mapped = if opts.swap_ctrl_meta {
                    key.swap_ctrl_meta()
                } else {
                    key
                };
                if down {
                    st.pressed_keys.insert(mapped);
                } else {
                    st.pressed_keys.remove(&mapped);
                }
                inject_key(mapped, down);
            }
            InputEvent::ReleaseAll => {
                release_state_locked(&mut st);
            }
        }
        None
    }

    pub fn inject_viewer_input(&self, event: InputEvent, opts: InjectionOptions) {
        let screen = self.screen_geometry();
        let Ok(mut st) = self.injector.lock() else {
            return;
        };
        match event {
            InputEvent::MouseMoveAbs { x_ratio, y_ratio } => {
                let x = screen.x + (x_ratio.clamp(0.0, 1.0) * (screen.width - 1).max(1) as f32).round() as i32;
                let y = screen.y + (y_ratio.clamp(0.0, 1.0) * (screen.height - 1).max(1) as f32).round() as i32;
                st.cur_x = x;
                st.cur_y = y;
                inject_mouse_move_abs(x, y);
            }
            InputEvent::MouseMoveRel { dx, dy } => {
                let x = (st.cur_x + dx).clamp(screen.x, screen.x + screen.width - 1);
                let y = (st.cur_y + dy).clamp(screen.y, screen.y + screen.height - 1);
                st.cur_x = x;
                st.cur_y = y;
                inject_mouse_move_abs(x, y);
            }
            InputEvent::MouseButton { button, down } => {
                if down {
                    st.pressed_buttons.insert(button as u8);
                } else {
                    st.pressed_buttons.remove(&(button as u8));
                }
                inject_mouse_button(button, down);
            }
            InputEvent::MouseWheel { dx, dy } => {
                let sign = if opts.invert_scroll { -1.0 } else { 1.0 };
                let scaled_dy = ((dy as f32) * opts.scroll_scale * sign).round() as i32;
                let scaled_dx = ((dx as f32) * opts.scroll_scale).round() as i32;
                if scaled_dy != 0 {
                    inject_mouse_wheel(false, scaled_dy);
                }
                if scaled_dx != 0 {
                    inject_mouse_wheel(true, scaled_dx);
                }
            }
            InputEvent::Key { key, down } => {
                let mapped = if opts.swap_ctrl_meta {
                    key.swap_ctrl_meta()
                } else {
                    key
                };
                if down {
                    st.pressed_keys.insert(mapped);
                } else {
                    st.pressed_keys.remove(&mapped);
                }
                inject_key(mapped, down);
            }
            InputEvent::ReleaseAll => {
                release_state_locked(&mut st);
            }
        }
    }

    pub fn release_all_injected(&self) {
        if let Ok(mut st) = self.injector.lock() {
            release_state_locked(&mut st);
        }
    }

    pub fn set_clipboard(&self, payload: &ClipboardPayload) -> Result<()> {
        if payload.data.len() > MAX_CLIPBOARD_BYTES {
            return Err(anyhow!("剪贴板数据超过 20MiB 上限"));
        }
        if let Ok(mut guard) = self.last_remote_clip_hash.lock() {
            *guard = Some(payload.sha256);
        }

        // 重试最多 6 次打开剪贴板，避开其他程序短时占锁
        let mut opened = false;
        for _ in 0..6 {
            unsafe {
                if OpenClipboard(null_mut()) != 0 {
                    opened = true;
                    break;
                }
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        if !opened {
            return Err(anyhow!("无法打开 Windows 剪贴板（正被其他应用占用）"));
        }

        let write_result = (|| -> Result<()> {
            unsafe {
                EmptyClipboard();
            }
            match payload.kind {
                ClipboardKind::Text => {
                    let text = std::str::from_utf8(&payload.data)
                        .map_err(|e| anyhow!("剪贴板文本 UTF-8 非法: {e}"))?;
                    let mut utf16: Vec<u16> = text.encode_utf16().collect();
                    utf16.push(0);
                    let byte_len = utf16.len() * size_of::<u16>();
                    write_hglobal_to_clipboard(CF_UNICODETEXT, unsafe {
                        std::slice::from_raw_parts(utf16.as_ptr() as *const u8, byte_len)
                    })?;
                }
                ClipboardKind::PngImage => {
                    // 同时写入自定义 "PNG" 格式和传统 CF_DIB（24-bit RGB BMP）格式，新老应用全兼容
                    if self.png_format_id != 0 {
                        let _ = write_hglobal_to_clipboard(self.png_format_id, &payload.data);
                    }
                    if let Ok(img) =
                        image::load_from_memory_with_format(&payload.data, ImageFormat::Png)
                    {
                        let rgb = img.to_rgb8();
                        let mut bmp_bytes = Vec::new();
                        let mut cursor = Cursor::new(&mut bmp_bytes);
                        if DynamicImage::ImageRgb8(rgb)
                            .write_to(&mut cursor, ImageFormat::Bmp)
                            .is_ok()
                            && bmp_bytes.len() > 14
                        {
                            // 去掉 14 字节 BITMAPFILEHEADER 得到标准 CF_DIB
                            write_hglobal_to_clipboard(CF_DIB, &bmp_bytes[14..])?;
                        }
                    }
                }
            }
            Ok(())
        })();

        unsafe {
            CloseClipboard();
        }
        write_result
    }
}

fn release_state_locked(st: &mut InjectorState) {
    let keys: Vec<LogicalKey> = st.pressed_keys.drain().collect();
    for k in keys {
        inject_key(k, false);
    }
    let btns: Vec<u8> = st.pressed_buttons.drain().collect();
    for b in btns {
        let btn = match b {
            1 => MouseButton::Left,
            2 => MouseButton::Right,
            3 => MouseButton::Middle,
            4 => MouseButton::X1,
            5 => MouseButton::X2,
            _ => continue,
        };
        inject_mouse_button(btn, false);
    }
}

fn query_primary_screen() -> ScreenGeometry {
    unsafe {
        let w = GetSystemMetrics(SM_CXSCREEN).max(1);
        let h = GetSystemMetrics(SM_CYSCREEN).max(1);
        ScreenGeometry {
            x: 0,
            y: 0,
            width: w,
            height: h,
        }
    }
}

fn to_wide(s: &str) -> Vec<u16> {
    OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect()
}

fn register_png_clipboard_format() -> u32 {
    let name = to_wide("PNG");
    unsafe { RegisterClipboardFormatW(name.as_ptr()) }
}

fn write_hglobal_to_clipboard(format: u32, bytes: &[u8]) -> Result<()> {
    unsafe {
        let hmem: HGLOBAL = GlobalAlloc(GMEM_MOVEABLE, bytes.len());
        if hmem.is_null() {
            return Err(anyhow!("GlobalAlloc 分配剪贴板内存失败"));
        }
        let ptr = GlobalLock(hmem) as *mut u8;
        if ptr.is_null() {
            return Err(anyhow!("GlobalLock 锁定剪贴板内存失败"));
        }
        copy_nonoverlapping(bytes.as_ptr(), ptr, bytes.len());
        GlobalUnlock(hmem);
        if SetClipboardData(format, hmem).is_null() {
            return Err(anyhow!("SetClipboardData(format={format}) 失败"));
        }
        Ok(())
    }
}

fn run_win32_message_loop(running: Arc<AtomicBool>) -> Result<()> {
    unsafe {
        let hinst = GetModuleHandleW(null());
        let class_name = to_wide("LanBridgeHiddenMsgWnd");
        let wc = WNDCLASSW {
            lpfnWndProc: Some(hidden_wnd_proc),
            hInstance: hinst,
            lpszClassName: class_name.as_ptr(),
            ..zeroed()
        };
        RegisterClassW(&wc);

        let hwnd = CreateWindowExW(
            0,
            class_name.as_ptr(),
            class_name.as_ptr(),
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            null_mut(),
            hinst,
            null(),
        );
        if hwnd.is_null() {
            return Err(anyhow!("创建 Windows 隐藏消息窗口失败"));
        }

        // 注册 Raw Input 鼠标相对位移接收（后台也可收，不受屏幕边缘截断）
        let rid = RAWINPUTDEVICE {
            usUsagePage: 0x01, // Generic Desktop Controls
            usUsage: 0x02,     // Mouse
            dwFlags: RIDEV_INPUTSINK,
            hwndTarget: hwnd,
        };
        if RegisterRawInputDevices(&rid, 1, size_of::<RAWINPUTDEVICE>() as u32) == 0 {
            warn!("RegisterRawInputDevices 注册失败，将仅依赖低级钩子");
        }

        // 注册剪贴板变更监听
        if AddClipboardFormatListener(hwnd) == 0 {
            warn!("AddClipboardFormatListener 注册失败");
        }

        let mouse_hook: HHOOK = SetWindowsHookExW(WH_MOUSE_LL, Some(mouse_ll_proc), hinst, 0);
        let kbd_hook: HHOOK = SetWindowsHookExW(WH_KEYBOARD_LL, Some(keyboard_ll_proc), hinst, 0);
        if mouse_hook.is_null() || kbd_hook.is_null() {
            warn!("低级输入钩子安装失败: mouse={:?}, kbd={:?}", mouse_hook, kbd_hook);
        } else {
            info!("Windows 低级键鼠钩子、Raw Input 与剪贴板监听已启动");
        }

        let mut msg: MSG = zeroed();
        while running.load(Ordering::Relaxed) && GetMessageW(&mut msg, null_mut(), 0, 0) > 0 {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if !mouse_hook.is_null() {
            UnhookWindowsHookEx(mouse_hook);
        }
        if !kbd_hook.is_null() {
            UnhookWindowsHookEx(kbd_hook);
        }
        RemoveClipboardFormatListener(hwnd);
        DestroyWindow(hwnd);
    }
    Ok(())
}

unsafe extern "system" fn hidden_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    match msg {
        WM_INPUT => {
            if let Some(rt) = current_hook_rt() {
                if rt.control.capturing_remote.load(Ordering::Relaxed)
                    || rt.control.get_watch_edge().is_some()
                {
                    unsafe {
                        handle_raw_input(lparam as HRAWINPUT, &rt);
                    }
                }
            }
            0
        }
        WM_CLIPBOARDUPDATE => {
            if let Some(rt) = current_hook_rt() {
                let rt_clone = rt;
                // 异步线程小延时读取，避免阻塞消息循环和鼠标钩子响应
                std::thread::spawn(move || {
                    std::thread::sleep(Duration::from_millis(35));
                    if let Some(payload) = read_windows_clipboard(rt_clone.png_format_id) {
                        let is_echo = {
                            if let Ok(mut guard) = rt_clone.last_remote_clip_hash.lock() {
                                if *guard == Some(payload.sha256) {
                                    true
                                } else {
                                    // 同时记录本次本地哈希，防止系统写入多格式时连续触发两次 WM_CLIPBOARDUPDATE 重复发送
                                    *guard = Some(payload.sha256);
                                    false
                                }
                            } else {
                                false
                            }
                        };
                        if !is_echo {
                            let _ = rt_clone.clipboard_tx.send(payload);
                        }
                    }
                });
            }
            0
        }
        _ => unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) },
    }
}

unsafe fn handle_raw_input(hraw: HRAWINPUT, rt: &HookRuntime) {
    let mut size: u32 = 0;
    let hdr_size = size_of::<RAWINPUTHEADER>() as u32;
    unsafe {
        if GetRawInputData(hraw, RID_INPUT, null_mut(), &mut size, hdr_size) != 0 || size == 0 {
            return;
        }
        let mut buf = vec![0u8; size as usize];
        if GetRawInputData(
            hraw,
            RID_INPUT,
            buf.as_mut_ptr() as *mut _,
            &mut size,
            hdr_size,
        ) != size
        {
            return;
        }
        let raw = &*(buf.as_ptr() as *const RAWINPUT);
        if raw.header.dwType == RIM_TYPEMOUSE {
            let mouse = &raw.data.mouse;
            if (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 {
                let dx = mouse.lLastX;
                let dy = mouse.lLastY;
                if dx != 0 || dy != 0 {
                    if rt.control.capturing_remote.load(Ordering::Relaxed) {
                        let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                            InputEvent::MouseMoveRel { dx, dy },
                        ));
                    } else if let Some(edge) = rt.control.get_watch_edge() {
                        // 本地模式：当物理指针已顶住拼接边缘且用户继续往外推时，用原始位移累计实现丝滑穿屏
                        // （解决 Windows 指针被边界夹住后不再发 WM_MOUSEMOVE 导致边缘卡顿的问题）
                        let mut pt = POINT { x: 0, y: 0 };
                        if GetCursorPos(&mut pt) != 0 {
                            let screen = query_primary_screen();
                            let on_edge = match edge {
                                Edge::Left => pt.x <= screen.x + 1,
                                Edge::Right => pt.x >= screen.x + screen.width - 2,
                                Edge::Top => pt.y <= screen.y + 1,
                                Edge::Bottom => pt.y >= screen.y + screen.height - 2,
                            };
                            let outward = match edge {
                                Edge::Left => -dx,
                                Edge::Right => dx,
                                Edge::Top => -dy,
                                Edge::Bottom => dy,
                            };
                            if let Ok(mut st) = rt.edge_state.lock() {
                                let now = Instant::now();
                                if let Some(until) = st.cooldown_until {
                                    if now < until {
                                        st.push_accum = 0;
                                        return;
                                    }
                                    st.cooldown_until = None;
                                }
                                if on_edge && outward > 0 {
                                    if st.active_edge != Some(edge) {
                                        st.active_edge = Some(edge);
                                        st.entered_at = Some(now);
                                        st.push_accum = outward;
                                    } else {
                                        st.push_accum = st.push_accum.saturating_add(outward);
                                    }
                                    let dwell = rt.control.edge_dwell_ms.load(Ordering::Relaxed) as u64;
                                    let dwell_ok = st
                                        .entered_at
                                        .map(|s| now.duration_since(s) >= Duration::from_millis(dwell))
                                        .unwrap_or(false);
                                    // 顶住边缘后继续往外推满 18 原始计数或超过驻留时间即立刻切入对端
                                    if st.push_accum >= 18 || dwell_ok {
                                        let ratio = match edge {
                                            Edge::Left | Edge::Right => {
                                                (pt.y - screen.y) as f32 / (screen.height.max(1) as f32)
                                            }
                                            Edge::Top | Edge::Bottom => {
                                                (pt.x - screen.x) as f32 / (screen.width.max(1) as f32)
                                            }
                                        };
                                        st.entered_at = None;
                                        st.active_edge = None;
                                        st.push_accum = 0;
                                        st.cooldown_until = Some(now + Duration::from_millis(300));
                                        let _ = rt.capture_tx.send(PlatformCaptureEvent::EdgeHit {
                                            edge,
                                            pos_ratio: ratio.clamp(0.02, 0.98),
                                        });
                                    }
                                } else if !on_edge || outward < 0 {
                                    st.push_accum = 0;
                                    if !on_edge {
                                        st.entered_at = None;
                                        st.active_edge = None;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

unsafe extern "system" fn mouse_ll_proc(code: i32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    if code < 0 {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }
    let Some(rt) = current_hook_rt() else {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    };
    let info = unsafe { &*(lparam as *const MSLLHOOKSTRUCT) };

    // 放行自身注入事件及任意系统注入事件，避免自锁与回环
    if info.dwExtraInfo == INJECTED_EXTRA_INFO || (info.flags & LLMHF_INJECTED) != 0 {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }

    let msg = wparam as u32;
    if rt.control.capturing_remote.load(Ordering::Relaxed) {
        match msg {
            WM_MOUSEMOVE => {
                // 吞掉本地光标移动，实际位移由 WM_INPUT Raw Input 源源不断发送
                return 1;
            }
            WM_LBUTTONDOWN => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Left,
                        down: true,
                    },
                ));
                return 1;
            }
            WM_LBUTTONUP => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Left,
                        down: false,
                    },
                ));
                return 1;
            }
            WM_RBUTTONDOWN => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Right,
                        down: true,
                    },
                ));
                return 1;
            }
            WM_RBUTTONUP => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Right,
                        down: false,
                    },
                ));
                return 1;
            }
            WM_MBUTTONDOWN => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Middle,
                        down: true,
                    },
                ));
                return 1;
            }
            WM_MBUTTONUP => {
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button: MouseButton::Middle,
                        down: false,
                    },
                ));
                return 1;
            }
            WM_XBUTTONDOWN | WM_XBUTTONUP => {
                let hi = ((info.mouseData >> 16) & 0xFFFF) as u16;
                let button = if hi == XBUTTON1 {
                    MouseButton::X1
                } else if hi == XBUTTON2 {
                    MouseButton::X2
                } else {
                    return 1;
                };
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseButton {
                        button,
                        down: msg == WM_XBUTTONDOWN,
                    },
                ));
                return 1;
            }
            WM_MOUSEWHEEL => {
                let delta = ((info.mouseData >> 16) as i16) as i32;
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseWheel { dx: 0, dy: delta },
                ));
                return 1;
            }
            WM_MOUSEHWHEEL => {
                let delta = ((info.mouseData >> 16) as i16) as i32;
                let _ = rt.capture_tx.send(PlatformCaptureEvent::RemoteInput(
                    InputEvent::MouseWheel { dx: delta, dy: 0 },
                ));
                return 1;
            }
            _ => {}
        }
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }

    // 本地模式下仅检测物理光标是否贴边触发跨屏
    if msg == WM_MOUSEMOVE {
        if let Some(edge) = rt.control.get_watch_edge() {
            let screen = query_primary_screen();
            let pt = info.pt;
            let on_edge = match edge {
                Edge::Left => pt.x <= screen.x + 1,
                Edge::Right => pt.x >= screen.x + screen.width - 2,
                Edge::Top => pt.y <= screen.y + 1,
                Edge::Bottom => pt.y >= screen.y + screen.height - 2,
            };
            if let Ok(mut st) = rt.edge_state.lock() {
                let now = Instant::now();
                if let Some(until) = st.cooldown_until {
                    if now < until {
                        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
                    }
                    st.cooldown_until = None;
                }
                if on_edge {
                    if st.active_edge != Some(edge) {
                        st.active_edge = Some(edge);
                        st.entered_at = Some(now);
                    } else if let Some(since) = st.entered_at {
                        let dwell = rt.control.edge_dwell_ms.load(Ordering::Relaxed) as u64;
                        if now.duration_since(since) >= Duration::from_millis(dwell) {
                            let ratio = match edge {
                                Edge::Left | Edge::Right => {
                                    (pt.y - screen.y) as f32 / (screen.height.max(1) as f32)
                                }
                                Edge::Top | Edge::Bottom => {
                                    (pt.x - screen.x) as f32 / (screen.width.max(1) as f32)
                                }
                            };
                            st.entered_at = None;
                            st.active_edge = None;
                            st.push_accum = 0;
                            st.cooldown_until = Some(now + Duration::from_millis(300));
                            let _ = rt.capture_tx.send(PlatformCaptureEvent::EdgeHit {
                                edge,
                                pos_ratio: ratio.clamp(0.02, 0.98),
                            });
                        }
                    }
                } else {
                    st.entered_at = None;
                    st.active_edge = None;
                    st.push_accum = 0;
                }
            }
        }
    }

    unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) }
}

unsafe extern "system" fn keyboard_ll_proc(code: i32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    if code < 0 {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }
    let Some(rt) = current_hook_rt() else {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    };
    let info = unsafe { &*(lparam as *const KBDLLHOOKSTRUCT) };

    if info.dwExtraInfo == INJECTED_EXTRA_INFO {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }

    let msg = wparam as u32;
    let down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    let up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
    if !down && !up {
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }

    let vk = info.vkCode as u16;
    let (ctrl_now, alt_now) = if let Ok(mut mods) = rt.mod_state.lock() {
        match vk {
            VK_CONTROL | VK_LCONTROL | VK_RCONTROL => mods.ctrl = down,
            VK_MENU | VK_LMENU | VK_RMENU => mods.alt = down,
            _ => {}
        }
        (mods.ctrl, mods.alt)
    } else {
        (false, false)
    };

    // 永远最高优先级：Ctrl + Alt + Esc 紧急逃生，立刻释放本地键鼠钩子
    if down && ctrl_now && alt_now && vk == VK_ESCAPE {
        rt.control.capturing_remote.store(false, Ordering::SeqCst);
        let _ = rt.capture_tx.send(PlatformCaptureEvent::EmergencyRelease);
        return unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) };
    }

    // 手动跨屏切回/切出热键：Ctrl + Alt + S（仅在已连接对端时生效）
    if down && ctrl_now && alt_now && vk == b'S' as u16 && rt.control.peer_connected.load(Ordering::Relaxed) {
        let _ = rt.capture_tx.send(PlatformCaptureEvent::HotkeyToggleRemote);
        return 1;
    }

    if rt.control.capturing_remote.load(Ordering::Relaxed) {
        let extended = (info.flags & LLKHF_EXTENDED) != 0;
        if let Some(key) = vk_to_logical(vk, extended) {
            let _ = rt
                .capture_tx
                .send(PlatformCaptureEvent::RemoteInput(InputEvent::Key {
                    key,
                    down,
                }));
        }
        return 1;
    }

    unsafe { CallNextHookEx(null_mut(), code, wparam, lparam) }
}

fn read_windows_clipboard(png_format_id: u32) -> Option<ClipboardPayload> {
    let mut opened = false;
    for _ in 0..5 {
        unsafe {
            if OpenClipboard(null_mut()) != 0 {
                opened = true;
                break;
            }
        }
        std::thread::sleep(Duration::from_millis(25));
    }
    if !opened {
        return None;
    }

    let result = (|| -> Option<ClipboardPayload> {
        unsafe {
            // 1. 优先读原样 PNG 格式
            if png_format_id != 0 && IsClipboardFormatAvailable(png_format_id) != 0 {
                if let Some(bytes) = read_hglobal_bytes(GetClipboardData(png_format_id)) {
                    if !bytes.is_empty() && bytes.len() <= MAX_CLIPBOARD_BYTES {
                        return Some(ClipboardPayload {
                            kind: ClipboardKind::PngImage,
                            sha256: sha256_bytes(&bytes),
                            data: bytes,
                        });
                    }
                }
            }

            // 2. 次选读 CF_DIB 位图（微信/QQ/Win+Shift+S 等截图工具默认写 CF_DIB）
            if IsClipboardFormatAvailable(CF_DIB) != 0 {
                if let Some(dib) = read_hglobal_bytes(GetClipboardData(CF_DIB)) {
                    if let Some(png) = dib_to_png(&dib) {
                        if png.len() <= MAX_CLIPBOARD_BYTES {
                            return Some(ClipboardPayload {
                                kind: ClipboardKind::PngImage,
                                sha256: sha256_bytes(&png),
                                data: png,
                            });
                        }
                    }
                }
            }

            // 3. 文本格式 CF_UNICODETEXT
            if IsClipboardFormatAvailable(CF_UNICODETEXT) != 0 {
                if let Some(raw) = read_hglobal_bytes(GetClipboardData(CF_UNICODETEXT)) {
                    let u16_len = raw.len() / 2;
                    let slice = std::slice::from_raw_parts(raw.as_ptr() as *const u16, u16_len);
                    let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
                    let text = String::from_utf16_lossy(&slice[..end]);
                    if !text.is_empty() && text.len() <= MAX_CLIPBOARD_BYTES {
                        let data = text.into_bytes();
                        return Some(ClipboardPayload {
                            kind: ClipboardKind::Text,
                            sha256: sha256_bytes(&data),
                            data,
                        });
                    }
                }
            }
        }
        None
    })();

    unsafe {
        CloseClipboard();
    }
    result
}

unsafe fn read_hglobal_bytes(handle: *mut core::ffi::c_void) -> Option<Vec<u8>> {
    if handle.is_null() {
        return None;
    }
    unsafe {
        let sz = GlobalSize(handle);
        if sz == 0 || sz > MAX_CLIPBOARD_BYTES * 2 {
            return None;
        }
        let ptr = GlobalLock(handle) as *const u8;
        if ptr.is_null() {
            return None;
        }
        let slice = std::slice::from_raw_parts(ptr, sz);
        let out = slice.to_vec();
        GlobalUnlock(handle);
        Some(out)
    }
}

/// 将 Windows 剪贴板 CF_DIB 内存块无损转换为标准 PNG（处理 BITFIELDS 偏移及全零 Alpha 陷阱）
fn dib_to_png(dib: &[u8]) -> Option<Vec<u8>> {
    if dib.len() < 40 {
        return None;
    }
    let bi_size = u32::from_le_bytes(dib[0..4].try_into().ok()?) as usize;
    let bpp = u16::from_le_bytes(dib[14..16].try_into().ok()?);
    let compression = u32::from_le_bytes(dib[16..20].try_into().ok()?);
    let clr_used = u32::from_le_bytes(dib[32..36].try_into().ok()?) as usize;

    let mut extra_palette = 0usize;
    if bi_size == 40 && compression == BI_BITFIELDS {
        extra_palette = 12;
    } else if bpp <= 8 {
        let colors = if clr_used > 0 { clr_used } else { 1usize << bpp };
        extra_palette = colors * 4;
    }

    let pixel_offset = (14 + bi_size + extra_palette) as u32;
    let total_size = (14 + dib.len()) as u32;

    let mut bmp = Vec::with_capacity(14 + dib.len());
    bmp.extend_from_slice(b"BM");
    bmp.extend_from_slice(&total_size.to_le_bytes());
    bmp.extend_from_slice(&0u32.to_le_bytes());
    bmp.extend_from_slice(&pixel_offset.to_le_bytes());
    bmp.extend_from_slice(dib);

    let img = image::load_from_memory_with_format(&bmp, ImageFormat::Bmp).ok()?;
    let mut rgba = img.to_rgba8();
    // 兼容部分 Windows 截图程序将 32-bit DIB 的 Alpha 字节全填 0 导致 PNG 变全透明的问题
    if rgba.pixels().all(|p| p[3] == 0) {
        for p in rgba.pixels_mut() {
            p[3] = 255;
        }
    }
    let mut png = Vec::new();
    let mut cursor = Cursor::new(&mut png);
    DynamicImage::ImageRgba8(rgba)
        .write_to(&mut cursor, ImageFormat::Png)
        .ok()?;
    Some(png)
}

fn inject_mouse_move_abs(x: i32, y: i32) {
    unsafe {
        let vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        let vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        let vw = GetSystemMetrics(SM_CXVIRTUALSCREEN).max(1);
        let vh = GetSystemMetrics(SM_CYVIRTUALSCREEN).max(1);
        let norm_x = (((x - vx) as f64) * 65535.0 / ((vw - 1).max(1) as f64)).round() as i32;
        let norm_y = (((y - vy) as f64) * 65535.0 / ((vh - 1).max(1) as f64)).round() as i32;

        let input = INPUT {
            r#type: INPUT_MOUSE,
            Anonymous: INPUT_0 {
                mi: MOUSEINPUT {
                    dx: norm_x,
                    dy: norm_y,
                    mouseData: 0,
                    dwFlags: MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                    time: 0,
                    dwExtraInfo: INJECTED_EXTRA_INFO,
                },
            },
        };
        SendInput(1, &input, size_of::<INPUT>() as i32);
    }
}

fn inject_mouse_button(button: MouseButton, down: bool) {
    let (flags, data) = match (button, down) {
        (MouseButton::Left, true) => (MOUSEEVENTF_LEFTDOWN, 0),
        (MouseButton::Left, false) => (MOUSEEVENTF_LEFTUP, 0),
        (MouseButton::Right, true) => (MOUSEEVENTF_RIGHTDOWN, 0),
        (MouseButton::Right, false) => (MOUSEEVENTF_RIGHTUP, 0),
        (MouseButton::Middle, true) => (MOUSEEVENTF_MIDDLEDOWN, 0),
        (MouseButton::Middle, false) => (MOUSEEVENTF_MIDDLEUP, 0),
        (MouseButton::X1, true) => (MOUSEEVENTF_XDOWN, XBUTTON1 as u32),
        (MouseButton::X1, false) => (MOUSEEVENTF_XUP, XBUTTON1 as u32),
        (MouseButton::X2, true) => (MOUSEEVENTF_XDOWN, XBUTTON2 as u32),
        (MouseButton::X2, false) => (MOUSEEVENTF_XUP, XBUTTON2 as u32),
    };
    let input = INPUT {
        r#type: INPUT_MOUSE,
        Anonymous: INPUT_0 {
            mi: MOUSEINPUT {
                dx: 0,
                dy: 0,
                mouseData: data,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: INJECTED_EXTRA_INFO,
            },
        },
    };
    unsafe {
        SendInput(1, &input, size_of::<INPUT>() as i32);
    }
}

fn inject_mouse_wheel(horizontal: bool, delta: i32) {
    let input = INPUT {
        r#type: INPUT_MOUSE,
        Anonymous: INPUT_0 {
            mi: MOUSEINPUT {
                dx: 0,
                dy: 0,
                mouseData: delta as u32,
                dwFlags: if horizontal {
                    MOUSEEVENTF_HWHEEL
                } else {
                    MOUSEEVENTF_WHEEL
                },
                time: 0,
                dwExtraInfo: INJECTED_EXTRA_INFO,
            },
        },
    };
    unsafe {
        SendInput(1, &input, size_of::<INPUT>() as i32);
    }
}

fn inject_key(key: LogicalKey, down: bool) {
    let Some((vk, extended)) = logical_to_vk(key) else {
        return;
    };
    let mut flags = if down { 0 } else { KEYEVENTF_KEYUP };
    if extended {
        flags |= KEYEVENTF_EXTENDEDKEY;
    }
    let input = INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: vk,
                wScan: 0,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: INJECTED_EXTRA_INFO,
            },
        },
    };
    unsafe {
        SendInput(1, &input, size_of::<INPUT>() as i32);
    }
}

#[allow(dead_code)]
fn get_cursor_pos() -> (i32, i32) {
    let mut pt = POINT { x: 0, y: 0 };
    unsafe {
        let _ = GetCursorPos(&mut pt);
    }
    (pt.x, pt.y)
}

fn vk_to_logical(vk: u16, extended: bool) -> Option<LogicalKey> {
    use LogicalKey::*;
    Some(match vk {
        0x41 => KeyA, 0x42 => KeyB, 0x43 => KeyC, 0x44 => KeyD, 0x45 => KeyE,
        0x46 => KeyF, 0x47 => KeyG, 0x48 => KeyH, 0x49 => KeyI, 0x4A => KeyJ,
        0x4B => KeyK, 0x4C => KeyL, 0x4D => KeyM, 0x4E => KeyN, 0x4F => KeyO,
        0x50 => KeyP, 0x51 => KeyQ, 0x52 => KeyR, 0x53 => KeyS, 0x54 => KeyT,
        0x55 => KeyU, 0x56 => KeyV, 0x57 => KeyW, 0x58 => KeyX, 0x59 => KeyY,
        0x5A => KeyZ,

        0x30 => Digit0, 0x31 => Digit1, 0x32 => Digit2, 0x33 => Digit3, 0x34 => Digit4,
        0x35 => Digit5, 0x36 => Digit6, 0x37 => Digit7, 0x38 => Digit8, 0x39 => Digit9,

        VK_F1 => F1, VK_F2 => F2, VK_F3 => F3, VK_F4 => F4, VK_F5 => F5, VK_F6 => F6,
        VK_F7 => F7, VK_F8 => F8, VK_F9 => F9, VK_F10 => F10, VK_F11 => F11, VK_F12 => F12,

        VK_ESCAPE => Escape,
        VK_TAB => Tab,
        VK_CAPITAL => CapsLock,
        VK_SPACE => Space,
        VK_RETURN => if extended { NumpadEnter } else { Enter },
        VK_BACK => Backspace,
        VK_DELETE => Delete,
        VK_INSERT => Insert,
        VK_HOME => Home,
        VK_END => End,
        VK_PRIOR => PageUp,
        VK_NEXT => PageDown,

        VK_UP => ArrowUp,
        VK_DOWN => ArrowDown,
        VK_LEFT => ArrowLeft,
        VK_RIGHT => ArrowRight,

        VK_OEM_MINUS => Minus,
        VK_OEM_PLUS => Equal,
        VK_OEM_4 => BracketLeft,
        VK_OEM_6 => BracketRight,
        VK_OEM_5 => Backslash,
        VK_OEM_1 => Semicolon,
        VK_OEM_7 => Quote,
        VK_OEM_3 => Backquote,
        VK_OEM_COMMA => Comma,
        VK_OEM_PERIOD => Period,
        VK_OEM_2 => Slash,

        VK_LCONTROL | VK_CONTROL => ControlLeft,
        VK_RCONTROL => ControlRight,
        VK_LSHIFT | VK_SHIFT => ShiftLeft,
        VK_RSHIFT => ShiftRight,
        VK_LMENU | VK_MENU => AltLeft,
        VK_RMENU => AltRight,
        VK_LWIN => MetaLeft,
        VK_RWIN => MetaRight,

        VK_NUMPAD0 => Numpad0, VK_NUMPAD1 => Numpad1, VK_NUMPAD2 => Numpad2,
        VK_NUMPAD3 => Numpad3, VK_NUMPAD4 => Numpad4, VK_NUMPAD5 => Numpad5,
        VK_NUMPAD6 => Numpad6, VK_NUMPAD7 => Numpad7, VK_NUMPAD8 => Numpad8,
        VK_NUMPAD9 => Numpad9,
        VK_DECIMAL => NumpadDecimal,
        VK_ADD => NumpadAdd,
        VK_SUBTRACT => NumpadSubtract,
        VK_MULTIPLY => NumpadMultiply,
        VK_DIVIDE => NumpadDivide,
        VK_NUMLOCK => NumLock,

        VK_SNAPSHOT => PrintScreen,
        VK_SCROLL => ScrollLock,
        VK_PAUSE => Pause,
        VK_APPS => ContextMenu,
        VK_VOLUME_UP => VolumeUp,
        VK_VOLUME_DOWN => VolumeDown,
        VK_VOLUME_MUTE => VolumeMute,
        _ => return None,
    })
}

fn logical_to_vk(key: LogicalKey) -> Option<(u16, bool)> {
    use LogicalKey::*;
    Some(match key {
        KeyA => (0x41, false), KeyB => (0x42, false), KeyC => (0x43, false),
        KeyD => (0x44, false), KeyE => (0x45, false), KeyF => (0x46, false),
        KeyG => (0x47, false), KeyH => (0x48, false), KeyI => (0x49, false),
        KeyJ => (0x4A, false), KeyK => (0x4B, false), KeyL => (0x4C, false),
        KeyM => (0x4D, false), KeyN => (0x4E, false), KeyO => (0x4F, false),
        KeyP => (0x50, false), KeyQ => (0x51, false), KeyR => (0x52, false),
        KeyS => (0x53, false), KeyT => (0x54, false), KeyU => (0x55, false),
        KeyV => (0x56, false), KeyW => (0x57, false), KeyX => (0x58, false),
        KeyY => (0x59, false), KeyZ => (0x5A, false),

        Digit0 => (0x30, false), Digit1 => (0x31, false), Digit2 => (0x32, false),
        Digit3 => (0x33, false), Digit4 => (0x34, false), Digit5 => (0x35, false),
        Digit6 => (0x36, false), Digit7 => (0x37, false), Digit8 => (0x38, false),
        Digit9 => (0x39, false),

        F1 => (VK_F1, false), F2 => (VK_F2, false), F3 => (VK_F3, false),
        F4 => (VK_F4, false), F5 => (VK_F5, false), F6 => (VK_F6, false),
        F7 => (VK_F7, false), F8 => (VK_F8, false), F9 => (VK_F9, false),
        F10 => (VK_F10, false), F11 => (VK_F11, false), F12 => (VK_F12, false),

        Escape => (VK_ESCAPE, false),
        Tab => (VK_TAB, false),
        CapsLock => (VK_CAPITAL, false),
        Space => (VK_SPACE, false),
        Enter => (VK_RETURN, false),
        Backspace => (VK_BACK, false),
        Delete => (VK_DELETE, true),
        Insert => (VK_INSERT, true),
        Home => (VK_HOME, true),
        End => (VK_END, true),
        PageUp => (VK_PRIOR, true),
        PageDown => (VK_NEXT, true),

        ArrowUp => (VK_UP, true),
        ArrowDown => (VK_DOWN, true),
        ArrowLeft => (VK_LEFT, true),
        ArrowRight => (VK_RIGHT, true),

        Minus => (VK_OEM_MINUS, false),
        Equal => (VK_OEM_PLUS, false),
        BracketLeft => (VK_OEM_4, false),
        BracketRight => (VK_OEM_6, false),
        Backslash => (VK_OEM_5, false),
        Semicolon => (VK_OEM_1, false),
        Quote => (VK_OEM_7, false),
        Backquote => (VK_OEM_3, false),
        Comma => (VK_OEM_COMMA, false),
        Period => (VK_OEM_PERIOD, false),
        Slash => (VK_OEM_2, false),

        ControlLeft => (VK_LCONTROL, false),
        ControlRight => (VK_RCONTROL, true),
        ShiftLeft => (VK_LSHIFT, false),
        ShiftRight => (VK_RSHIFT, false),
        AltLeft => (VK_LMENU, false),
        AltRight => (VK_RMENU, true),
        MetaLeft => (VK_LWIN, true),
        MetaRight => (VK_RWIN, true),

        Numpad0 => (VK_NUMPAD0, false), Numpad1 => (VK_NUMPAD1, false),
        Numpad2 => (VK_NUMPAD2, false), Numpad3 => (VK_NUMPAD3, false),
        Numpad4 => (VK_NUMPAD4, false), Numpad5 => (VK_NUMPAD5, false),
        Numpad6 => (VK_NUMPAD6, false), Numpad7 => (VK_NUMPAD7, false),
        Numpad8 => (VK_NUMPAD8, false), Numpad9 => (VK_NUMPAD9, false),
        NumpadDecimal => (VK_DECIMAL, false),
        NumpadAdd => (VK_ADD, false),
        NumpadSubtract => (VK_SUBTRACT, false),
        NumpadMultiply => (VK_MULTIPLY, false),
        NumpadDivide => (VK_DIVIDE, true),
        NumpadEnter => (VK_RETURN, true),
        NumLock => (VK_NUMLOCK, true),

        PrintScreen => (VK_SNAPSHOT, true),
        ScrollLock => (VK_SCROLL, false),
        Pause => (VK_PAUSE, false),
        ContextMenu => (VK_APPS, true),
        VolumeUp => (VK_VOLUME_UP, false),
        VolumeDown => (VK_VOLUME_DOWN, false),
        VolumeMute => (VK_VOLUME_MUTE, false),
    })
}
