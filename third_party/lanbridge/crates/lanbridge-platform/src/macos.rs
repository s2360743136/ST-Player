//! macOS 平台实现（基于原生 CoreGraphics + AppKit Objective-C 桥接）：
//! - 捕获：CGEventTap（边缘检测 + CGAssociateMouseAndMouseCursorPosition 无限相对位移）
//! - 注入：CGEventPost（支持左/右/中键拖拽事件区分、双击/三击 clickState、Cmd<->Ctrl 映射、平滑像素滚轮）
//! - 剪贴板：NSPasteboard changeCount 轻量监听 + 文本/PNG/TIFF 自动无损互通

use crate::{
    edge_to_point, sha256_bytes, CaptureControl, ClipboardPayload, InjectionOptions,
    PermissionStatus, PlatformCaptureEvent, ScreenGeometry, MAX_CLIPBOARD_BYTES,
};
use anyhow::{anyhow, Result};
use lanbridge_proto::{ClipboardKind, Edge, InputEvent, LogicalKey, MouseButton};
use std::collections::HashSet;
use std::ptr::null_mut;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};
use std::sync::{Arc, Mutex, RwLock};
use std::time::{Duration, Instant};
use tokio::sync::mpsc::UnboundedSender;
use tracing::{debug, info, warn};

// CGEventFlags 常量定义（来自 CoreGraphics/CGEventTypes.h）
const K_CG_FLAG_ALPHA_SHIFT: u64 = 0x0001_0000;
const K_CG_FLAG_SHIFT: u64 = 0x0002_0000;
const K_CG_FLAG_CONTROL: u64 = 0x0004_0000;
const K_CG_FLAG_ALTERNATE: u64 = 0x0008_0000;
const K_CG_FLAG_COMMAND: u64 = 0x0010_0000;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
struct LbRect {
    x: i32,
    y: i32,
    width: i32,
    height: i32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
struct LbMacEvent {
    kind: i32,
    x: i32,
    y: i32,
    dx: i32,
    dy: i32,
    code: i32,
    down: i32,
    flags: u64,
}

type LbMacEventCallback = extern "C" fn(*const LbMacEvent) -> bool;

unsafe extern "C" {
    fn lb_mac_main_screen_bounds() -> LbRect;
    fn lb_mac_check_accessibility(prompt: bool) -> bool;
    fn lb_mac_check_screen_recording() -> bool;
    fn lb_mac_set_cursor_associated(associated: bool);
    fn lb_mac_warp_cursor(x: i32, y: i32);
    fn lb_mac_inject_mouse_move(x: i32, y: i32, dx: i32, dy: i32, drag_btn: i32);
    fn lb_mac_inject_mouse_button(x: i32, y: i32, button: i32, down: bool, click_state: i32);
    fn lb_mac_inject_scroll(dx_px: i32, dy_px: i32);
    fn lb_mac_inject_key(keycode: u16, down: bool, is_modifier: bool, cg_flags: u64);
    fn lb_mac_run_event_tap(cb: LbMacEventCallback) -> bool;
    fn lb_mac_stop_event_tap();
    fn lb_mac_clipboard_change_count() -> i64;
    fn lb_mac_clipboard_read(out_ptr: *mut *mut u8, out_len: *mut usize) -> i32;
    fn lb_mac_free(ptr: *mut u8);
    fn lb_mac_clipboard_write_text(ptr: *const u8, len: usize) -> i64;
    fn lb_mac_clipboard_write_png(ptr: *const u8, len: usize) -> i64;
}

struct MacHookRuntime {
    control: Arc<CaptureControl>,
    capture_tx: UnboundedSender<PlatformCaptureEvent>,
    edge_state: Mutex<EdgeState>,
    last_flags: Mutex<u64>,
}

#[derive(Default)]
struct EdgeState {
    entered_at: Option<Instant>,
    active_edge: Option<Edge>,
    cooldown_until: Option<Instant>,
    push_accum: i32,
}

static MAC_HOOK_RT: RwLock<Option<Arc<MacHookRuntime>>> = RwLock::new(None);

fn current_mac_hook_rt() -> Option<Arc<MacHookRuntime>> {
    MAC_HOOK_RT.read().ok().and_then(|g| g.clone())
}

struct MacInjectorState {
    cur_x: i32,
    cur_y: i32,
    entered_controlled_at: Option<Instant>,
    pressed_keys: HashSet<LogicalKey>,
    pressed_buttons: HashSet<u8>,
    last_click_time: Option<Instant>,
    last_click_pos: (i32, i32),
    last_click_btn: u8,
    click_count: i32,
}

impl Default for MacInjectorState {
    fn default() -> Self {
        Self {
            cur_x: 100,
            cur_y: 100,
            entered_controlled_at: None,
            pressed_keys: HashSet::new(),
            pressed_buttons: HashSet::new(),
            last_click_time: None,
            last_click_pos: (0, 0),
            last_click_btn: 0,
            click_count: 1,
        }
    }
}

impl MacInjectorState {
    fn current_cg_flags(&self) -> u64 {
        let mut f = 0u64;
        if self.pressed_keys.contains(&LogicalKey::ShiftLeft)
            || self.pressed_keys.contains(&LogicalKey::ShiftRight)
        {
            f |= K_CG_FLAG_SHIFT;
        }
        if self.pressed_keys.contains(&LogicalKey::ControlLeft)
            || self.pressed_keys.contains(&LogicalKey::ControlRight)
        {
            f |= K_CG_FLAG_CONTROL;
        }
        if self.pressed_keys.contains(&LogicalKey::AltLeft)
            || self.pressed_keys.contains(&LogicalKey::AltRight)
        {
            f |= K_CG_FLAG_ALTERNATE;
        }
        if self.pressed_keys.contains(&LogicalKey::MetaLeft)
            || self.pressed_keys.contains(&LogicalKey::MetaRight)
        {
            f |= K_CG_FLAG_COMMAND;
        }
        if self.pressed_keys.contains(&LogicalKey::CapsLock) {
            f |= K_CG_FLAG_ALPHA_SHIFT;
        }
        f
    }

    fn active_drag_button(&self) -> i32 {
        if self.pressed_buttons.contains(&1) {
            1
        } else if self.pressed_buttons.contains(&2) {
            2
        } else if let Some(&b) = self.pressed_buttons.iter().next() {
            b as i32
        } else {
            0
        }
    }
}

pub struct MacosBackend {
    control: Arc<CaptureControl>,
    injector: Mutex<MacInjectorState>,
    last_remote_clip_hash: Arc<Mutex<Option<[u8; 32]>>>,
    last_written_change_count: Arc<AtomicI64>,
    running: Arc<AtomicBool>,
}

impl Drop for MacosBackend {
    fn drop(&mut self) {
        self.control.capturing_remote.store(false, Ordering::SeqCst);
        self.control.set_watch_edge(None);
        self.release_all_injected();
        self.running.store(false, Ordering::SeqCst);
        unsafe {
            lb_mac_set_cursor_associated(true);
            lb_mac_stop_event_tap();
        }
        if let Ok(mut g) = MAC_HOOK_RT.write() {
            *g = None;
        }
    }
}

impl MacosBackend {
    pub fn init(
        control: Arc<CaptureControl>,
        capture_tx: UnboundedSender<PlatformCaptureEvent>,
        clipboard_tx: UnboundedSender<ClipboardPayload>,
    ) -> Result<Self> {
        let rt = Arc::new(MacHookRuntime {
            control: control.clone(),
            capture_tx,
            edge_state: Mutex::new(EdgeState::default()),
            last_flags: Mutex::new(0),
        });
        if let Ok(mut g) = MAC_HOOK_RT.write() {
            *g = Some(rt);
        }
        let running = Arc::new(AtomicBool::new(true));
        let run_tap = running.clone();
        let run_clip = running.clone();

        // 1. 启动 CGEventTap 线程（若尚未授予辅助功能权限，每 3 秒自动重试挂钩，授权后无需重启即刻生效）
        std::thread::Builder::new()
            .name("lanbridge-mac-eventtap".into())
            .spawn(move || {
                while run_tap.load(Ordering::Relaxed) {
                    let ok = unsafe { lb_mac_run_event_tap(mac_event_callback) };
                    if !run_tap.load(Ordering::Relaxed) {
                        break;
                    }
                    if !ok {
                        warn!("macOS CGEventTap 创建失败（请在 系统设置 -> 隐私与安全性 -> 辅助功能 中授权），3 秒后重试");
                        std::thread::sleep(Duration::from_secs(3));
                    } else {
                        break;
                    }
                }
            })?;

        // 2. 启动 NSPasteboard 轻量监听线程（仅轮询整型 changeCount，极低开销）
        let last_remote_clip_hash = Arc::new(Mutex::new(None));
        let last_written_change_count = Arc::new(AtomicI64::new(-1));
        let hash_clone = last_remote_clip_hash.clone();
        let cc_clone = last_written_change_count.clone();

        std::thread::Builder::new()
            .name("lanbridge-mac-clipboard".into())
            .spawn(move || {
                let mut prev_count = unsafe { lb_mac_clipboard_change_count() };
                info!("macOS 剪贴板监听线程已启动（初始 changeCount={prev_count}）");
                while run_clip.load(Ordering::Relaxed) {
                    std::thread::sleep(Duration::from_millis(180));
                    if !run_clip.load(Ordering::Relaxed) {
                        break;
                    }
                    let cur = unsafe { lb_mac_clipboard_change_count() };
                    if cur == prev_count {
                        continue;
                    }
                    prev_count = cur;
                    if cc_clone.load(Ordering::Relaxed) == cur {
                        continue;
                    }
                    if let Some(payload) = read_mac_clipboard() {
                        let is_echo = hash_clone.lock().ok().and_then(|g| *g) == Some(payload.sha256);
                        if !is_echo {
                            let _ = clipboard_tx.send(payload);
                        }
                    }
                }
            })?;

        Ok(Self {
            control,
            injector: Mutex::new(MacInjectorState::default()),
            last_remote_clip_hash,
            last_written_change_count,
            running,
        })
    }

    pub fn screen_geometry(&self) -> ScreenGeometry {
        let r = unsafe { lb_mac_main_screen_bounds() };
        ScreenGeometry {
            x: r.x,
            y: r.y,
            width: r.width.max(1),
            height: r.height.max(1),
        }
    }

    pub fn check_permissions(&self) -> PermissionStatus {
        let acc = unsafe { lb_mac_check_accessibility(false) };
        let scr = unsafe { lb_mac_check_screen_recording() };
        let hint = if !acc && !scr {
            "缺少「辅助功能」与「屏幕与系统音频录制」权限（如更新 ST-Player 后开关仍显示打开，请先选中点「-」移除再点「+」重新添加并重启）".into()
        } else if !acc {
            "缺少「辅助功能」权限（如更新 ST-Player 后失效，请在系统设置→辅助功能中先点「-」移除再点「+」重新添加并重启）".into()
        } else if !scr {
            "缺少「屏幕与系统音频录制」权限（如更新 ST-Player 后失效，请在系统设置→屏幕录制中先点「-」移除再点「+」重新添加并重启）".into()
        } else {
            "macOS 辅助功能与屏幕录制权限均已就绪".into()
        };
        PermissionStatus {
            accessibility_granted: acc,
            screen_recording_granted: scr,
            hint,
        }
    }

    pub fn enter_remote_capture(&self, edge: Edge, pos_ratio: f32) {
        let screen = self.screen_geometry();
        let safe_ratio = if pos_ratio < 0.0 { 0.5 } else { pos_ratio };
        let (ax, ay) = edge_to_point(screen, edge, safe_ratio, 0);
        self.control.anchor_x.store(ax, Ordering::Relaxed);
        self.control.anchor_y.store(ay, Ordering::Relaxed);
        self.control.capturing_remote.store(true, Ordering::SeqCst);
        unsafe {
            lb_mac_warp_cursor(ax, ay);
            lb_mac_set_cursor_associated(false);
        }
        debug!("macOS 进入主控远端模式，停靠锚点=({ax}, {ay})");
    }

    pub fn leave_remote_capture(&self, return_edge: Edge, pos_ratio: f32) {
        self.control.capturing_remote.store(false, Ordering::SeqCst);
        let screen = self.screen_geometry();
        let safe_ratio = if pos_ratio < 0.0 { 0.5 } else { pos_ratio };
        let (rx, ry) = edge_to_point(screen, return_edge, safe_ratio, 24);
        if let Some(rt) = current_mac_hook_rt() {
            if let Ok(mut st) = rt.edge_state.lock() {
                st.entered_at = None;
                st.active_edge = None;
                st.push_accum = 0;
                st.cooldown_until = Some(Instant::now() + Duration::from_millis(360));
            }
        }
        unsafe {
            lb_mac_set_cursor_associated(true);
            lb_mac_warp_cursor(rx, ry);
        }
        debug!("macOS 退出主控远端模式，指针归位=({rx}, {ry})");
    }

    pub fn begin_controlled(&self, entry_edge: Edge, pos_ratio: f32) {
        let screen = self.screen_geometry();
        let (x, y) = if pos_ratio < 0.0 {
            // 手动切换控制权：光标直接置入屏幕中央，避免紧贴边缘微抖立刻弹回
            (screen.x + screen.width / 2, screen.y + screen.height / 2)
        } else {
            // 滑边切入：内缩 28px 防回弹
            edge_to_point(screen, entry_edge, pos_ratio, 28)
        };
        if let Ok(mut st) = self.injector.lock() {
            st.cur_x = x;
            st.cur_y = y;
            st.entered_controlled_at = Some(Instant::now());
        }
        unsafe {
            lb_mac_inject_mouse_move(x, y, 0, 0, 0);
        }
        debug!("macOS 进入被控状态，起始坐标=({x}, {y})");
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
                let drag_btn = st.active_drag_button();
                unsafe {
                    lb_mac_inject_mouse_move(clamped_x, clamped_y, dx, dy, drag_btn);
                }
            }
            InputEvent::MouseMoveAbs { x_ratio, y_ratio } => {
                let x = screen.x + (x_ratio.clamp(0.0, 1.0) * (screen.width - 1).max(1) as f32).round() as i32;
                let y = screen.y + (y_ratio.clamp(0.0, 1.0) * (screen.height - 1).max(1) as f32).round() as i32;
                let dx = x - st.cur_x;
                let dy = y - st.cur_y;
                st.cur_x = x;
                st.cur_y = y;
                let drag_btn = st.active_drag_button();
                unsafe {
                    lb_mac_inject_mouse_move(x, y, dx, dy, drag_btn);
                }
            }
            InputEvent::MouseButton { button, down } => {
                let btn_id = button as u8;
                if down {
                    st.pressed_buttons.insert(btn_id);
                    let now = Instant::now();
                    let same_spot = (st.cur_x - st.last_click_pos.0).abs() <= 6
                        && (st.cur_y - st.last_click_pos.1).abs() <= 6;
                    let within_window = st
                        .last_click_time
                        .map(|t| now.duration_since(t) <= Duration::from_millis(450))
                        .unwrap_or(false);
                    if st.last_click_btn == btn_id && same_spot && within_window {
                        st.click_count = (st.click_count + 1).min(3);
                    } else {
                        st.click_count = 1;
                    }
                    st.last_click_time = Some(now);
                    st.last_click_pos = (st.cur_x, st.cur_y);
                    st.last_click_btn = btn_id;
                } else {
                    st.pressed_buttons.remove(&btn_id);
                }
                let click_state = st.click_count;
                unsafe {
                    lb_mac_inject_mouse_button(st.cur_x, st.cur_y, btn_id as i32, down, click_state);
                }
            }
            InputEvent::MouseWheel { dx, dy } => {
                // Windows 传统滚轮 120 为一格，映射为 macOS 约 36px 平滑滚动；invert_scroll 可抵消自然滚动差异
                let sign = if opts.invert_scroll { -1.0 } else { 1.0 };
                let dy_px = ((dy as f32) * 0.30 * opts.scroll_scale * sign).round() as i32;
                let dx_px = ((dx as f32) * 0.30 * opts.scroll_scale).round() as i32;
                if dy_px != 0 || dx_px != 0 {
                    unsafe {
                        lb_mac_inject_scroll(dx_px, dy_px);
                    }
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
                let flags = st.current_cg_flags();
                if let Some(kc) = logical_to_mac_keycode(mapped) {
                    unsafe {
                        lb_mac_inject_key(kc, down, mapped.is_modifier(), flags);
                    }
                }
            }
            InputEvent::ReleaseAll => {
                release_mac_state_locked(&mut st);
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
                let dx = x - st.cur_x;
                let dy = y - st.cur_y;
                st.cur_x = x;
                st.cur_y = y;
                let drag_btn = st.active_drag_button();
                unsafe {
                    lb_mac_inject_mouse_move(x, y, dx, dy, drag_btn);
                }
            }
            InputEvent::MouseMoveRel { dx, dy } => {
                let x = (st.cur_x + dx).clamp(screen.x, screen.x + screen.width - 1);
                let y = (st.cur_y + dy).clamp(screen.y, screen.y + screen.height - 1);
                st.cur_x = x;
                st.cur_y = y;
                let drag_btn = st.active_drag_button();
                unsafe {
                    lb_mac_inject_mouse_move(x, y, dx, dy, drag_btn);
                }
            }
            InputEvent::MouseButton { button, down } => {
                let btn_id = button as u8;
                if down {
                    st.pressed_buttons.insert(btn_id);
                    let now = Instant::now();
                    let same_spot = (st.cur_x - st.last_click_pos.0).abs() <= 6
                        && (st.cur_y - st.last_click_pos.1).abs() <= 6;
                    let within_window = st
                        .last_click_time
                        .map(|t| now.duration_since(t) <= Duration::from_millis(450))
                        .unwrap_or(false);
                    if st.last_click_btn == btn_id && same_spot && within_window {
                        st.click_count = (st.click_count + 1).min(3);
                    } else {
                        st.click_count = 1;
                    }
                    st.last_click_time = Some(now);
                    st.last_click_pos = (st.cur_x, st.cur_y);
                    st.last_click_btn = btn_id;
                } else {
                    st.pressed_buttons.remove(&btn_id);
                }
                let click_state = st.click_count;
                unsafe {
                    lb_mac_inject_mouse_button(st.cur_x, st.cur_y, btn_id as i32, down, click_state);
                }
            }
            InputEvent::MouseWheel { dx, dy } => {
                let sign = if opts.invert_scroll { -1.0 } else { 1.0 };
                let dy_px = ((dy as f32) * 0.30 * opts.scroll_scale * sign).round() as i32;
                let dx_px = ((dx as f32) * 0.30 * opts.scroll_scale).round() as i32;
                if dy_px != 0 || dx_px != 0 {
                    unsafe {
                        lb_mac_inject_scroll(dx_px, dy_px);
                    }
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
                let flags = st.current_cg_flags();
                if let Some(kc) = logical_to_mac_keycode(mapped) {
                    unsafe {
                        lb_mac_inject_key(kc, down, mapped.is_modifier(), flags);
                    }
                }
            }
            InputEvent::ReleaseAll => {
                release_mac_state_locked(&mut st);
            }
        }
    }

    pub fn release_all_injected(&self) {
        if let Ok(mut st) = self.injector.lock() {
            release_mac_state_locked(&mut st);
        }
    }

    pub fn set_clipboard(&self, payload: &ClipboardPayload) -> Result<()> {
        if payload.data.len() > MAX_CLIPBOARD_BYTES {
            return Err(anyhow!("剪贴板数据超过 20MiB 上限"));
        }
        if let Ok(mut guard) = self.last_remote_clip_hash.lock() {
            *guard = Some(payload.sha256);
        }
        let new_cc = match payload.kind {
            ClipboardKind::Text => unsafe {
                lb_mac_clipboard_write_text(payload.data.as_ptr(), payload.data.len())
            },
            ClipboardKind::PngImage => unsafe {
                lb_mac_clipboard_write_png(payload.data.as_ptr(), payload.data.len())
            },
        };
        if new_cc < 0 {
            return Err(anyhow!("写入 macOS NSPasteboard 失败"));
        }
        self.last_written_change_count
            .store(new_cc, Ordering::Relaxed);
        Ok(())
    }
}

fn release_mac_state_locked(st: &mut MacInjectorState) {
    let keys: Vec<LogicalKey> = st.pressed_keys.drain().collect();
    for k in keys {
        if let Some(kc) = logical_to_mac_keycode(k) {
            unsafe {
                lb_mac_inject_key(kc, false, k.is_modifier(), 0);
            }
        }
    }
    let btns: Vec<u8> = st.pressed_buttons.drain().collect();
    for b in btns {
        unsafe {
            lb_mac_inject_mouse_button(st.cur_x, st.cur_y, b as i32, false, 1);
        }
    }
}

fn read_mac_clipboard() -> Option<ClipboardPayload> {
    let mut ptr: *mut u8 = null_mut();
    let mut len: usize = 0;
    let kind_code = unsafe { lb_mac_clipboard_read(&mut ptr, &mut len) };
    if kind_code == 0 || ptr.is_null() || len == 0 {
        if !ptr.is_null() {
            unsafe { lb_mac_free(ptr) };
        }
        return None;
    }
    let data = unsafe {
        let slice = std::slice::from_raw_parts(ptr, len);
        let v = if len <= MAX_CLIPBOARD_BYTES {
            Some(slice.to_vec())
        } else {
            None
        };
        lb_mac_free(ptr);
        v
    }?;
    let kind = match kind_code {
        1 => ClipboardKind::Text,
        2 => ClipboardKind::PngImage,
        _ => return None,
    };
    Some(ClipboardPayload {
        kind,
        sha256: sha256_bytes(&data),
        data,
    })
}

extern "C" fn mac_event_callback(ev_ptr: *const LbMacEvent) -> bool {
    let Some(rt) = current_mac_hook_rt() else {
        return false;
    };
    let ev = unsafe { *ev_ptr };

    let ctrl_down = (ev.flags & K_CG_FLAG_CONTROL) != 0;
    let alt_down = (ev.flags & K_CG_FLAG_ALTERNATE) != 0;

    // 永远最高优先级：Ctrl + Option + Esc 紧急释放
    if ev.kind == 4 && ev.down != 0 && ctrl_down && alt_down && ev.code == 53 {
        rt.control.capturing_remote.store(false, Ordering::SeqCst);
        unsafe { lb_mac_set_cursor_associated(true) };
        let _ = rt.capture_tx.send(PlatformCaptureEvent::EmergencyRelease);
        return false;
    }

    // 手动跨屏切换热键：Ctrl + Option + S（macOS keycode 1 = S）
    if ev.kind == 4
        && ev.down != 0
        && ctrl_down
        && alt_down
        && ev.code == 1
        && rt.control.peer_connected.load(Ordering::Relaxed)
    {
        let _ = rt.capture_tx.send(PlatformCaptureEvent::HotkeyToggleRemote);
        return true;
    }

    if rt.control.capturing_remote.load(Ordering::Relaxed) {
        match ev.kind {
            1 => {
                if ev.dx != 0 || ev.dy != 0 {
                    let _ = rt
                        .capture_tx
                        .send(PlatformCaptureEvent::RemoteInput(InputEvent::MouseMoveRel {
                            dx: ev.dx,
                            dy: ev.dy,
                        }));
                }
                return true;
            }
            2 => {
                let button = match ev.code {
                    1 => MouseButton::Left,
                    2 => MouseButton::Right,
                    3 => MouseButton::Middle,
                    4 => MouseButton::X1,
                    5 => MouseButton::X2,
                    _ => return true,
                };
                let _ = rt
                    .capture_tx
                    .send(PlatformCaptureEvent::RemoteInput(InputEvent::MouseButton {
                        button,
                        down: ev.down != 0,
                    }));
                return true;
            }
            3 => {
                // macOS pixel delta 转回 Windows 120-unit 基准
                let _ = rt
                    .capture_tx
                    .send(PlatformCaptureEvent::RemoteInput(InputEvent::MouseWheel {
                        dx: ev.dx * 4,
                        dy: ev.dy * 4,
                    }));
                return true;
            }
            4 => {
                if let Some(key) = mac_keycode_to_logical(ev.code as u16) {
                    let _ = rt
                        .capture_tx
                        .send(PlatformCaptureEvent::RemoteInput(InputEvent::Key {
                            key,
                            down: ev.down != 0,
                        }));
                }
                return true;
            }
            5 => {
                // FlagsChanged：对比前后修饰键掩码判断按下还是抬起
                let prev = rt.last_flags.lock().map(|g| *g).unwrap_or(0);
                if let Ok(mut g) = rt.last_flags.lock() {
                    *g = ev.flags;
                }
                if let Some(key) = mac_keycode_to_logical(ev.code as u16) {
                    let mask = match key {
                        LogicalKey::ShiftLeft | LogicalKey::ShiftRight => K_CG_FLAG_SHIFT,
                        LogicalKey::ControlLeft | LogicalKey::ControlRight => K_CG_FLAG_CONTROL,
                        LogicalKey::AltLeft | LogicalKey::AltRight => K_CG_FLAG_ALTERNATE,
                        LogicalKey::MetaLeft | LogicalKey::MetaRight => K_CG_FLAG_COMMAND,
                        LogicalKey::CapsLock => K_CG_FLAG_ALPHA_SHIFT,
                        _ => 0,
                    };
                    if mask != 0 {
                        let was = (prev & mask) != 0;
                        let now = (ev.flags & mask) != 0;
                        if was != now {
                            let _ = rt
                                .capture_tx
                                .send(PlatformCaptureEvent::RemoteInput(InputEvent::Key {
                                    key,
                                    down: now,
                                }));
                        }
                    }
                }
                return true;
            }
            _ => return false,
        }
    }

    // 本地模式下更新 flags 历史 + 检测拼接边缘撞边
    if ev.kind == 5 {
        if let Ok(mut g) = rt.last_flags.lock() {
            *g = ev.flags;
        }
    } else if ev.kind == 1 {
        if let Some(edge) = rt.control.get_watch_edge() {
            let b = unsafe { lb_mac_main_screen_bounds() };
            let on_edge = match edge {
                Edge::Left => ev.x <= b.x + 1,
                Edge::Right => ev.x >= b.x + b.width - 2,
                Edge::Top => ev.y <= b.y + 1,
                Edge::Bottom => ev.y >= b.y + b.height - 2,
            };
            if let Ok(mut st) = rt.edge_state.lock() {
                let now = Instant::now();
                if let Some(until) = st.cooldown_until {
                    if now < until {
                        return false;
                    }
                    st.cooldown_until = None;
                }
                if on_edge {
                    let outward = match edge {
                        Edge::Left => -ev.dx,
                        Edge::Right => ev.dx,
                        Edge::Top => -ev.dy,
                        Edge::Bottom => ev.dy,
                    };
                    if st.active_edge != Some(edge) {
                        st.active_edge = Some(edge);
                        st.entered_at = Some(now);
                        st.push_accum = outward.max(0);
                    } else if outward > 0 {
                        st.push_accum = st.push_accum.saturating_add(outward);
                    }
                    let dwell = rt.control.edge_dwell_ms.load(Ordering::Relaxed) as u64;
                    let dwell_ok = st
                        .entered_at
                        .map(|since| now.duration_since(since) >= Duration::from_millis(dwell))
                        .unwrap_or(false);
                    if st.push_accum >= 14 || dwell_ok {
                        let ratio = match edge {
                            Edge::Left | Edge::Right => {
                                (ev.y - b.y) as f32 / (b.height.max(1) as f32)
                            }
                            Edge::Top | Edge::Bottom => {
                                (ev.x - b.x) as f32 / (b.width.max(1) as f32)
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
                } else {
                    st.entered_at = None;
                    st.active_edge = None;
                    st.push_accum = 0;
                }
            }
        }
    }

    false
}

/// 逻辑键 -> macOS ANSI CGKeyCode（基于 Carbon/HIToolbox Events.h 标准键码）
fn logical_to_mac_keycode(key: LogicalKey) -> Option<u16> {
    use LogicalKey::*;
    Some(match key {
        KeyA => 0x00, KeyS => 0x01, KeyD => 0x02, KeyF => 0x03, KeyH => 0x04,
        KeyG => 0x05, KeyZ => 0x06, KeyX => 0x07, KeyC => 0x08, KeyV => 0x09,
        KeyB => 0x0B, KeyQ => 0x0C, KeyW => 0x0D, KeyE => 0x0E, KeyR => 0x0F,
        KeyY => 0x10, KeyT => 0x11, Digit1 => 0x12, Digit2 => 0x13, Digit3 => 0x14,
        Digit4 => 0x15, Digit6 => 0x16, Digit5 => 0x17, Equal => 0x18, Digit9 => 0x19,
        Digit7 => 0x1A, Minus => 0x1B, Digit8 => 0x1C, Digit0 => 0x1D, BracketRight => 0x1E,
        KeyO => 0x1F, KeyU => 0x20, BracketLeft => 0x21, KeyI => 0x22, KeyP => 0x23,
        Enter => 0x24, KeyL => 0x25, KeyJ => 0x26, Quote => 0x27, KeyK => 0x28,
        Semicolon => 0x29, Backslash => 0x2A, Comma => 0x2B, Slash => 0x2C, KeyN => 0x2D,
        KeyM => 0x2E, Period => 0x2F, Tab => 0x30, Space => 0x31, Backquote => 0x32,
        Backspace => 0x33, Escape => 0x35,
        MetaRight => 0x36, MetaLeft => 0x37, ShiftLeft => 0x38, CapsLock => 0x39,
        AltLeft => 0x3A, ControlLeft => 0x3B, ShiftRight => 0x3C, AltRight => 0x3D,
        ControlRight => 0x3E,
        NumpadDecimal => 0x41, NumpadMultiply => 0x43, NumpadAdd => 0x45, NumLock => 0x47,
        VolumeUp => 0x48, VolumeDown => 0x49, VolumeMute => 0x4A,
        NumpadDivide => 0x4B, NumpadEnter => 0x4C, NumpadSubtract => 0x4E,
        Numpad0 => 0x52, Numpad1 => 0x53, Numpad2 => 0x54, Numpad3 => 0x55,
        Numpad4 => 0x56, Numpad5 => 0x57, Numpad6 => 0x58, Numpad7 => 0x59,
        Numpad8 => 0x5B, Numpad9 => 0x5C,
        F5 => 0x60, F6 => 0x61, F7 => 0x62, F3 => 0x63, F8 => 0x64, F9 => 0x65,
        F11 => 0x67, PrintScreen => 0x69, F10 => 0x6D, F12 => 0x6F,
        Insert => 0x72, Home => 0x73, PageUp => 0x74, Delete => 0x75, F4 => 0x76,
        End => 0x77, F2 => 0x78, PageDown => 0x79, F1 => 0x7A,
        ArrowLeft => 0x7B, ArrowRight => 0x7C, ArrowDown => 0x7D, ArrowUp => 0x7E,
        ContextMenu => 0x6E,
        ScrollLock | Pause => return None,
    })
}

fn mac_keycode_to_logical(kc: u16) -> Option<LogicalKey> {
    use LogicalKey::*;
    Some(match kc {
        0x00 => KeyA, 0x01 => KeyS, 0x02 => KeyD, 0x03 => KeyF, 0x04 => KeyH,
        0x05 => KeyG, 0x06 => KeyZ, 0x07 => KeyX, 0x08 => KeyC, 0x09 => KeyV,
        0x0B => KeyB, 0x0C => KeyQ, 0x0D => KeyW, 0x0E => KeyE, 0x0F => KeyR,
        0x10 => KeyY, 0x11 => KeyT, 0x12 => Digit1, 0x13 => Digit2, 0x14 => Digit3,
        0x15 => Digit4, 0x16 => Digit6, 0x17 => Digit5, 0x18 => Equal, 0x19 => Digit9,
        0x1A => Digit7, 0x1B => Minus, 0x1C => Digit8, 0x1D => Digit0, 0x1E => BracketRight,
        0x1F => KeyO, 0x20 => KeyU, 0x21 => BracketLeft, 0x22 => KeyI, 0x23 => KeyP,
        0x24 => Enter, 0x25 => KeyL, 0x26 => KeyJ, 0x27 => Quote, 0x28 => KeyK,
        0x29 => Semicolon, 0x2A => Backslash, 0x2B => Comma, 0x2C => Slash, 0x2D => KeyN,
        0x2E => KeyM, 0x2F => Period, 0x30 => Tab, 0x31 => Space, 0x32 => Backquote,
        0x33 => Backspace, 0x35 => Escape,
        0x36 => MetaRight, 0x37 => MetaLeft, 0x38 => ShiftLeft, 0x39 => CapsLock,
        0x3A => AltLeft, 0x3B => ControlLeft, 0x3C => ShiftRight, 0x3D => AltRight,
        0x3E => ControlRight,
        0x41 => NumpadDecimal, 0x43 => NumpadMultiply, 0x45 => NumpadAdd, 0x47 => NumLock,
        0x48 => VolumeUp, 0x49 => VolumeDown, 0x4A => VolumeMute,
        0x4B => NumpadDivide, 0x4C => NumpadEnter, 0x4E => NumpadSubtract,
        0x52 => Numpad0, 0x53 => Numpad1, 0x54 => Numpad2, 0x55 => Numpad3,
        0x56 => Numpad4, 0x57 => Numpad5, 0x58 => Numpad6, 0x59 => Numpad7,
        0x5B => Numpad8, 0x5C => Numpad9,
        0x60 => F5, 0x61 => F6, 0x62 => F7, 0x63 => F3, 0x64 => F8, 0x65 => F9,
        0x67 => F11, 0x69 => PrintScreen, 0x6D => F10, 0x6F => F12,
        0x72 => Insert, 0x73 => Home, 0x74 => PageUp, 0x75 => Delete, 0x76 => F4,
        0x77 => End, 0x78 => F2, 0x79 => PageDown, 0x7A => F1,
        0x7B => ArrowLeft, 0x7C => ArrowRight, 0x7D => ArrowDown, 0x7E => ArrowUp,
        0x6E => ContextMenu,
        _ => return None,
    })
}
