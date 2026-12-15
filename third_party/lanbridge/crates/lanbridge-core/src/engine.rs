//! LanBridge 核心状态机：
//! - 管理加密连接生命周期（支持被动接收 + 主动连接 + 自动重连 + 心跳 RTT 监控）
//! - 管理跨屏控制状态（Local / ControllingRemote / ControlledByRemote）
//! - 1.5s 心跳超时与断线自动释放键鼠保险（绝不卡死）
//! - 双向剪贴板同步（纯文本 + 无损 PNG 截图）与历史记录

use crate::config::AppConfig;
use crate::discovery::{list_lan_interfaces, DiscoveredPeer, DiscoveryRegistry, LanInterfaceInfo};
use crate::transport::{perform_handshake, EstablishedLink};
use anyhow::{anyhow, Result};
use lanbridge_platform::{
    CaptureControl, ClipboardPayload, PermissionStatus, PlatformBackend, PlatformCaptureEvent,
    ScreenGeometry,
};
use lanbridge_proto::{
    ClipboardKind, Edge, InputEvent, OsKind, PeerInfo, ScreenFrameMeta, ScreenStreamCmd,
    WireMessage,
};
use serde::{Deserialize, Serialize};
use std::collections::VecDeque;
use std::net::SocketAddr;
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex as StdMutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{mpsc, RwLock};
use tracing::{debug, info, warn};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ControlMode {
    /// 各自本地独立操作
    Local,
    /// 本机物理键鼠正在控制对端电脑
    ControllingRemote,
    /// 本机正在被对端电脑遥控
    ControlledByRemote,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ClipboardLogEntry {
    pub time_str: String,
    pub direction: String, // "send" | "recv"
    pub kind: String,      // "text" | "image"
    pub summary: String,
    pub size_bytes: usize,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RuntimeSnapshot {
    pub node_id: String,
    pub device_name: String,
    pub os: OsKind,
    pub local_ips: Vec<String>,
    pub lan_interfaces: Vec<LanInterfaceInfo>,
    pub tcp_port: u16,
    pub screen: ScreenGeometry,
    pub permissions: PermissionStatus,
    pub mode: ControlMode,
    pub connected: bool,
    pub connected_peer: Option<PeerInfo>,
    pub connected_addr: Option<String>,
    pub rtt_ms: Option<u64>,
    pub last_error: Option<String>,
    pub discovered_peers: Vec<DiscoveredPeer>,
    pub clipboard_logs: Vec<ClipboardLogEntry>,
    pub config: AppConfig,
}

#[derive(Debug)]
pub enum EngineCommand {
    ConnectTo(String),
    Disconnect,
    ToggleRemote,
    ForceLocal,
    UpdateConfig(AppConfig),
    RescanDiscovery,
    SyncClipboardNow(ClipboardKind, Vec<u8>),
    SendScreenControl(ScreenStreamCmd),
    SendScreenFrame {
        meta: ScreenFrameMeta,
        payload: Vec<u8>,
    },
    SendViewerInput(InputEvent),
    Shutdown,
}

#[derive(Debug, Clone)]
pub struct IncomingScreenFrame {
    pub meta: ScreenFrameMeta,
    pub payload: Vec<u8>,
}

struct ScreenQueues {
    cmds: StdMutex<VecDeque<ScreenStreamCmd>>,
    frames: StdMutex<VecDeque<IncomingScreenFrame>>,
}

impl ScreenQueues {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            cmds: StdMutex::new(VecDeque::with_capacity(8)),
            frames: StdMutex::new(VecDeque::with_capacity(8)),
        })
    }

    fn push_cmd(&self, cmd: ScreenStreamCmd) {
        if let Ok(mut q) = self.cmds.lock() {
            if q.len() >= 16 {
                q.pop_front();
            }
            q.push_back(cmd);
        }
    }

    fn pop_cmd(&self) -> Option<ScreenStreamCmd> {
        self.cmds.lock().ok().and_then(|mut q| q.pop_front())
    }

    fn push_frame(&self, frame: IncomingScreenFrame) {
        if let Ok(mut q) = self.frames.lock() {
            // 始终保持低延迟：若积压超过 4 帧，遇关键帧直接清旧队列，否则仅丢最旧非关键帧
            if frame.meta.is_keyframe {
                q.clear();
            } else {
                while q.len() >= 4 {
                    q.pop_front();
                }
            }
            q.push_back(frame);
        }
    }

    fn pop_frame(&self) -> Option<IncomingScreenFrame> {
        self.frames.lock().ok().and_then(|mut q| q.pop_front())
    }
}

struct ActiveSession {
    peer: PeerInfo,
    _addr: SocketAddr,
    out_tx: mpsc::UnboundedSender<WireMessage>,
    last_pong: Instant,
    rtt_ms: Option<u64>,
    session_id: u64,
    /// 被控模式下离开本机返回主控端的边缘
    exit_edge_when_controlled: Edge,
}

struct SharedState {
    config: AppConfig,
    mode: ControlMode,
    connected_peer: Option<PeerInfo>,
    connected_addr: Option<String>,
    rtt_ms: Option<u64>,
    last_error: Option<String>,
    clipboard_logs: VecDeque<ClipboardLogEntry>,
}

#[derive(Clone)]
pub struct EngineHandle {
    cmd_tx: mpsc::UnboundedSender<EngineCommand>,
    state: Arc<RwLock<SharedState>>,
    discovery: DiscoveryRegistry,
    platform: Arc<PlatformBackend>,
    screen_queues: Arc<ScreenQueues>,
}

impl EngineHandle {
    pub fn poll_screen_cmd(&self) -> Option<ScreenStreamCmd> {
        self.screen_queues.pop_cmd()
    }

    pub fn poll_screen_frame(&self) -> Option<IncomingScreenFrame> {
        self.screen_queues.pop_frame()
    }
    pub async fn snapshot(&self) -> RuntimeSnapshot {
        let st = self.state.read().await;
        let peers = self.discovery.list().await;
        let lan_interfaces = list_lan_interfaces();
        let local_ips = lan_interfaces.iter().map(|i| i.ip.clone()).collect();
        RuntimeSnapshot {
            node_id: st.config.node_id.clone(),
            device_name: st.config.device_name.clone(),
            os: OsKind::current(),
            local_ips,
            lan_interfaces,
            tcp_port: st.config.tcp_port,
            screen: self.platform.screen_geometry(),
            permissions: self.platform.check_permissions(),
            mode: st.mode,
            connected: st.connected_peer.is_some(),
            connected_peer: st.connected_peer.clone(),
            connected_addr: st.connected_addr.clone(),
            rtt_ms: st.rtt_ms,
            last_error: st.last_error.clone(),
            discovered_peers: peers,
            clipboard_logs: st.clipboard_logs.iter().cloned().collect(),
            config: st.config.clone(),
        }
    }

    pub fn send_cmd(&self, cmd: EngineCommand) -> Result<()> {
        self.cmd_tx
            .send(cmd)
            .map_err(|_| anyhow!("核心引擎通道已关闭"))
    }
}

pub fn start_engine(config: AppConfig) -> Result<EngineHandle> {
    let control = CaptureControl::new();
    control
        .edge_dwell_ms
        .store(config.edge_dwell_ms, Ordering::Relaxed);

    let (capture_tx, capture_rx) = mpsc::unbounded_channel::<PlatformCaptureEvent>();
    let (clipboard_tx, clipboard_rx) = mpsc::unbounded_channel::<ClipboardPayload>();
    let (cmd_tx, cmd_rx) = mpsc::unbounded_channel::<EngineCommand>();

    let platform = Arc::new(PlatformBackend::init(
        control.clone(),
        capture_tx,
        clipboard_tx,
    )?);

    let discovery = DiscoveryRegistry::default();
    let shared_name = Arc::new(RwLock::new(config.device_name.clone()));
    let shared_discovery_iface = Arc::new(RwLock::new(config.discovery_interface.clone()));
    let (rescan_tx, rescan_rx) = mpsc::unbounded_channel::<()>();
    let plat_for_disc = platform.clone();
    crate::discovery::spawn_discovery_task(
        discovery.clone(),
        config.node_id.clone(),
        shared_name.clone(),
        shared_discovery_iface.clone(),
        config.tcp_port,
        Arc::new(move || {
            let g = plat_for_disc.screen_geometry();
            (g.width.max(1) as u32, g.height.max(1) as u32)
        }),
        rescan_rx,
    );

    let state = Arc::new(RwLock::new(SharedState {
        config: config.clone(),
        mode: ControlMode::Local,
        connected_peer: None,
        connected_addr: None,
        rtt_ms: None,
        last_error: None,
        clipboard_logs: VecDeque::with_capacity(24),
    }));

    let screen_queues = ScreenQueues::new();
    let handle = EngineHandle {
        cmd_tx: cmd_tx.clone(),
        state: state.clone(),
        discovery: discovery.clone(),
        platform: platform.clone(),
        screen_queues: screen_queues.clone(),
    };

    tokio::spawn(run_engine_loop(
        config,
        control,
        platform,
        state,
        shared_name,
        shared_discovery_iface,
        rescan_tx,
        screen_queues,
        capture_rx,
        clipboard_rx,
        cmd_rx,
    ));

    Ok(handle)
}

enum NetEvent {
    Connected(EstablishedLink),
    ConnectFailed(String),
    IncomingMsg { session_id: u64, msg: WireMessage },
    Disconnected { session_id: u64, reason: String },
}

#[allow(clippy::too_many_arguments)]
async fn run_engine_loop(
    mut config: AppConfig,
    control: Arc<CaptureControl>,
    platform: Arc<PlatformBackend>,
    state: Arc<RwLock<SharedState>>,
    shared_name: Arc<RwLock<String>>,
    shared_discovery_iface: Arc<RwLock<String>>,
    rescan_tx: mpsc::UnboundedSender<()>,
    screen_queues: Arc<ScreenQueues>,
    mut capture_rx: mpsc::UnboundedReceiver<PlatformCaptureEvent>,
    mut clipboard_rx: mpsc::UnboundedReceiver<ClipboardPayload>,
    mut cmd_rx: mpsc::UnboundedReceiver<EngineCommand>,
) {
    let (net_tx, mut net_rx) = mpsc::unbounded_channel::<NetEvent>();

    // 启动 TCP 监听服务器，等待局域网对端连入
    spawn_tcp_listener(
        config.tcp_port,
        state.clone(),
        platform.clone(),
        net_tx.clone(),
    );

    let mut session: Option<ActiveSession> = None;
    let mut mode = ControlMode::Local;
    let mut next_session_id: u64 = 1;
    let mut ping_seq: u64 = 1;
    let mut heartbeat_tick = tokio::time::interval(Duration::from_millis(400));
    let mut reconnect_tick = tokio::time::interval(Duration::from_secs(3));
    let mut connecting_in_flight = false;

    loop {
        tokio::select! {
            // 1. 来自控制台或内部的控制指令
            Some(cmd) = cmd_rx.recv() => {
                match cmd {
                    EngineCommand::ConnectTo(addr_raw) => {
                        let addr = normalize_addr(&addr_raw, config.tcp_port);
                        if !addr.is_empty() && !connecting_in_flight {
                            connecting_in_flight = true;
                            spawn_dialer(addr, state.clone(), platform.clone(), net_tx.clone());
                        }
                    }
                    EngineCommand::Disconnect => {
                        if let Some(s) = session.take() {
                            let _ = s.out_tx.send(WireMessage::Input(InputEvent::ReleaseAll));
                        }
                        reset_to_local(&mut mode, &control, &platform, &state, None).await;
                    }
                    EngineCommand::ToggleRemote => {
                        handle_toggle_remote(&mut mode, &session, &config, &control, &platform, &state).await;
                    }
                    EngineCommand::ForceLocal => {
                        if let Some(s) = &session {
                            let _ = s.out_tx.send(WireMessage::Input(InputEvent::ReleaseAll));
                        }
                        if mode == ControlMode::ControllingRemote {
                            platform.leave_remote_capture(config.peer_edge, 0.5);
                        } else if mode == ControlMode::ControlledByRemote {
                            platform.release_all_injected();
                        }
                        mode = ControlMode::Local;
                        update_mode_snapshot(&state, mode).await;
                    }
                    EngineCommand::UpdateConfig(new_cfg) => {
                        let secret_changed = new_cfg.secret != config.secret;
                        let iface_changed = new_cfg.discovery_interface != config.discovery_interface;
                        config = new_cfg.clone();
                        let _ = config.save();
                        control.edge_dwell_ms.store(config.edge_dwell_ms, Ordering::Relaxed);
                        apply_watch_edge(&control, &config, session.is_some());
                        *shared_name.write().await = config.device_name.clone();
                        *shared_discovery_iface.write().await = config.discovery_interface.clone();
                        {
                            let mut st = state.write().await;
                            st.config = config.clone();
                        }
                        if iface_changed {
                            info!(
                                "局域网搜索网卡已切换为: {}",
                                if config.discovery_interface.trim().is_empty() {
                                    "自动（全部局域网网卡）"
                                } else {
                                    config.discovery_interface.as_str()
                                }
                            );
                            let _ = rescan_tx.send(());
                        }
                        if secret_changed && session.is_some() {
                            session = None;
                            reset_to_local(&mut mode, &control, &platform, &state, Some("配对码已修改，请重新连接".into())).await;
                        }
                    }
                    EngineCommand::RescanDiscovery => {
                        let _ = rescan_tx.send(());
                    }
                    EngineCommand::SyncClipboardNow(kind, data) => {
                        if let Some(s) = &session {
                            let sha256 = lanbridge_platform::sha256_bytes(&data);
                            let summary = make_clip_summary(kind, &data);
                            let size_bytes = data.len();
                            let _ = s.out_tx.send(WireMessage::Clipboard { kind, sha256, data });
                            push_clip_log(&state, "send", kind, summary, size_bytes).await;
                        }
                    }
                    EngineCommand::SendScreenControl(cmd) => {
                        if let Some(s) = &session {
                            let _ = s.out_tx.send(WireMessage::ScreenControl(cmd));
                        }
                    }
                    EngineCommand::SendScreenFrame { meta, payload } => {
                        if let Some(s) = &session {
                            let _ = s.out_tx.send(WireMessage::ScreenFrame { meta, payload });
                        }
                    }
                    EngineCommand::SendViewerInput(ev) => {
                        if let Some(s) = &session {
                            let _ = s.out_tx.send(WireMessage::ViewerInput(ev));
                        }
                    }
                    EngineCommand::Shutdown => {
                        info!("核心引擎收到关闭指令，正在释放键鼠并退出循环");
                        screen_queues.push_cmd(ScreenStreamCmd::Stop);
                        if let Some(s) = session.take() {
                            let _ = s.out_tx.send(WireMessage::ScreenControl(ScreenStreamCmd::Stop));
                            let _ = s.out_tx.send(WireMessage::Input(InputEvent::ReleaseAll));
                        }
                        reset_to_local(&mut mode, &control, &platform, &state, None).await;
                        break;
                    }
                }
            }

            // 2. 来自平台键鼠捕获线程的高频事件
            Some(ev) = capture_rx.recv() => {
                match ev {
                    PlatformCaptureEvent::EmergencyRelease => {
                        warn!("触发紧急逃生热键 (Ctrl+Alt+Esc)，强制回切本地控制");
                        if let Some(s) = &session {
                            let _ = s.out_tx.send(WireMessage::Input(InputEvent::ReleaseAll));
                        }
                        platform.leave_remote_capture(config.peer_edge, 0.5);
                        platform.release_all_injected();
                        mode = ControlMode::Local;
                        update_mode_snapshot(&state, mode).await;
                    }
                    PlatformCaptureEvent::HotkeyToggleRemote => {
                        handle_toggle_remote(&mut mode, &session, &config, &control, &platform, &state).await;
                    }
                    PlatformCaptureEvent::EdgeHit { edge, pos_ratio } => {
                        if mode == ControlMode::Local && config.edge_switch_enabled {
                            if let Some(s) = &session {
                                info!("鼠标撞击 {:?} 边缘 (ratio={:.2})，切换控制对端 {}", edge, pos_ratio, s.peer.name);
                                mode = ControlMode::ControllingRemote;
                                platform.enter_remote_capture(edge, pos_ratio);
                                let _ = s.out_tx.send(WireMessage::EnterRemote {
                                    entry_edge: edge.opposite(),
                                    pos_ratio,
                                });
                                update_mode_snapshot(&state, mode).await;
                            }
                        }
                    }
                    PlatformCaptureEvent::RemoteInput(input_ev) => {
                        if mode == ControlMode::ControllingRemote {
                            if let Some(s) = &session {
                                let _ = s.out_tx.send(WireMessage::Input(input_ev));
                            }
                        }
                    }
                }
            }

            // 3. 本机剪贴板变更 -> 加密发给对端
            Some(clip) = clipboard_rx.recv() => {
                if config.clipboard_sync_enabled {
                    if let Some(s) = &session {
                        let summary = make_clip_summary(clip.kind, &clip.data);
                        let size_bytes = clip.data.len();
                        info!("推送本地剪贴板至 {}: {:?} ({} bytes)", s.peer.name, clip.kind, size_bytes);
                        let _ = s.out_tx.send(WireMessage::Clipboard {
                            kind: clip.kind,
                            sha256: clip.sha256,
                            data: clip.data,
                        });
                        push_clip_log(&state, "send", clip.kind, summary, size_bytes).await;
                    }
                }
            }

            // 4. 网络事件（连接建立、消息到达、断开）
            Some(nev) = net_rx.recv() => {
                match nev {
                    NetEvent::Connected(link) => {
                        connecting_in_flight = false;
                        // 若之前已有旧连接，先安全释放再替换
                        if session.is_some() {
                            reset_to_local(&mut mode, &control, &platform, &state, None).await;
                        }
                        let sid = next_session_id;
                        next_session_id += 1;
                        let (out_tx, mut out_rx) = mpsc::unbounded_channel::<WireMessage>();
                        let peer = link.remote_peer.clone();
                        let addr = link.remote_addr;

                        // 独立写协程
                        let cipher_w = link.cipher.clone();
                        let mut writer = link.writer;
                        let net_tx_w = net_tx.clone();
                        tokio::spawn(async move {
                            while let Some(msg) = out_rx.recv().await {
                                if let Err(e) = cipher_w.write_message(&mut writer, &msg).await {
                                    let _ = net_tx_w.send(NetEvent::Disconnected {
                                        session_id: sid,
                                        reason: format!("发送失败: {e}"),
                                    });
                                    break;
                                }
                            }
                        });

                        // 独立读协程
                        let cipher_r = link.cipher.clone();
                        let mut reader = link.reader;
                        let net_tx_r = net_tx.clone();
                        tokio::spawn(async move {
                            loop {
                                match cipher_r.read_message(&mut reader).await {
                                    Ok(msg) => {
                                        if net_tx_r.send(NetEvent::IncomingMsg { session_id: sid, msg }).is_err() {
                                            break;
                                        }
                                    }
                                    Err(e) => {
                                        let _ = net_tx_r.send(NetEvent::Disconnected {
                                            session_id: sid,
                                            reason: format!("连接中断: {e}"),
                                        });
                                        break;
                                    }
                                }
                            }
                        });

                        info!("加密连接已建立: {} ({:?}) @ {}", peer.name, peer.os, addr);
                        session = Some(ActiveSession {
                            peer: peer.clone(),
                            _addr: addr,
                            out_tx,
                            last_pong: Instant::now(),
                            rtt_ms: None,
                            session_id: sid,
                            exit_edge_when_controlled: config.peer_edge,
                        });
                        control.peer_connected.store(true, Ordering::Relaxed);
                        apply_watch_edge(&control, &config, true);

                        {
                            let mut st = state.write().await;
                            st.connected_peer = Some(peer);
                            st.connected_addr = Some(addr.to_string());
                            st.last_error = None;
                            st.rtt_ms = None;
                        }
                    }
                    NetEvent::ConnectFailed(err) => {
                        connecting_in_flight = false;
                        debug!("连接对端失败: {err}");
                        let mut st = state.write().await;
                        if st.connected_peer.is_none() {
                            st.last_error = Some(err);
                        }
                    }
                    NetEvent::Disconnected { session_id, reason } => {
                        if session.as_ref().map(|s| s.session_id) == Some(session_id) {
                            warn!("会话 #{session_id} 断开: {reason}");
                            session = None;
                            screen_queues.push_cmd(ScreenStreamCmd::Stop);
                            reset_to_local(&mut mode, &control, &platform, &state, Some(reason)).await;
                        }
                    }
                    NetEvent::IncomingMsg { session_id, msg } => {
                        if session.as_ref().map(|s| s.session_id) != Some(session_id) {
                            continue;
                        }
                        match msg {
                            WireMessage::Ping { seq, sent_ms } => {
                                if let Some(s) = &session {
                                    let _ = s.out_tx.send(WireMessage::Pong { seq, sent_ms });
                                }
                            }
                            WireMessage::Pong { sent_ms, .. } => {
                                let now_ms = now_unix_ms();
                                let rtt = now_ms.saturating_sub(sent_ms);
                                if let Some(s) = &mut session {
                                    s.last_pong = Instant::now();
                                    s.rtt_ms = Some(rtt);
                                }
                                let mut st = state.write().await;
                                st.rtt_ms = Some(rtt);
                            }
                            WireMessage::ScreenInfo { width, height } => {
                                if let Some(s) = &mut session {
                                    s.peer.screen_width = width;
                                    s.peer.screen_height = height;
                                }
                                let mut st = state.write().await;
                                if let Some(p) = &mut st.connected_peer {
                                    p.screen_width = width;
                                    p.screen_height = height;
                                }
                            }
                            WireMessage::EnterRemote { entry_edge, pos_ratio } => {
                                info!("对端切入本机，进入边缘={:?} ratio={:.2}", entry_edge, pos_ratio);
                                if mode == ControlMode::ControllingRemote {
                                    platform.leave_remote_capture(config.peer_edge, pos_ratio);
                                }
                                mode = ControlMode::ControlledByRemote;
                                if let Some(s) = &mut session {
                                    s.exit_edge_when_controlled = entry_edge;
                                }
                                platform.begin_controlled(entry_edge, pos_ratio);
                                update_mode_snapshot(&state, mode).await;
                            }
                            WireMessage::LeaveRemote { return_edge, pos_ratio } => {
                                info!("对端光标回到边缘 {:?} (ratio={:.2})，主控权回到本机", return_edge, pos_ratio);
                                if mode == ControlMode::ControllingRemote {
                                    platform.leave_remote_capture(return_edge, pos_ratio);
                                    mode = ControlMode::Local;
                                    update_mode_snapshot(&state, mode).await;
                                }
                            }
                            WireMessage::Input(input_ev) => {
                                if matches!(input_ev, InputEvent::ReleaseAll) {
                                    platform.release_all_injected();
                                    if mode == ControlMode::ControlledByRemote {
                                        mode = ControlMode::Local;
                                        update_mode_snapshot(&state, mode).await;
                                    }
                                    continue;
                                }
                                if mode == ControlMode::ControlledByRemote {
                                    let exit_edge = session
                                        .as_ref()
                                        .map(|s| s.exit_edge_when_controlled)
                                        .unwrap_or(config.peer_edge);
                                    if let Some(exit_ratio) = platform.inject_input(input_ev, exit_edge, config.injection) {
                                        platform.release_all_injected();
                                        mode = ControlMode::Local;
                                        if let Some(s) = &session {
                                            let _ = s.out_tx.send(WireMessage::LeaveRemote {
                                                return_edge: exit_edge.opposite(),
                                                pos_ratio: exit_ratio,
                                            });
                                        }
                                        update_mode_snapshot(&state, mode).await;
                                    }
                                }
                            }
                            WireMessage::Clipboard { kind, sha256, data } => {
                                if config.clipboard_sync_enabled {
                                    let summary = make_clip_summary(kind, &data);
                                    let size_bytes = data.len();
                                    let payload = ClipboardPayload { kind, sha256, data };
                                    match platform.set_clipboard(&payload) {
                                        Ok(()) => {
                                            info!("已同步对端剪贴板到本地: {:?} ({} bytes)", kind, size_bytes);
                                            push_clip_log(&state, "recv", kind, summary, size_bytes).await;
                                        }
                                        Err(e) => {
                                            warn!("写入对端剪贴板失败: {e}");
                                        }
                                    }
                                }
                            }
                            WireMessage::ViewerInput(ev) => {
                                platform.inject_viewer_input(ev, config.injection);
                            }
                            WireMessage::ScreenControl(cmd) => {
                                info!("收到对端共享屏幕控制指令: {:?}", cmd);
                                screen_queues.push_cmd(cmd);
                            }
                            WireMessage::ScreenFrame { meta, payload } => {
                                screen_queues.push_frame(IncomingScreenFrame { meta, payload });
                            }
                            WireMessage::Hello { .. } | WireMessage::HelloAck { .. } => {}
                        }
                    }
                }
            }

            // 5. 心跳与 1.5s 断线防死锁保险
            _ = heartbeat_tick.tick() => {
                let mut timed_out = false;
                if let Some(s) = &session {
                    if s.last_pong.elapsed() > Duration::from_millis(1600) {
                        timed_out = true;
                    } else {
                        let _ = s.out_tx.send(WireMessage::Ping {
                            seq: ping_seq,
                            sent_ms: now_unix_ms(),
                        });
                        ping_seq += 1;
                    }
                }
                if timed_out {
                    warn!("对端心跳超时 (>1.6s)，强制释放本地控制并断开会话");
                    session = None;
                    screen_queues.push_cmd(ScreenStreamCmd::Stop);
                    reset_to_local(&mut mode, &control, &platform, &state, Some("对端心跳超时，已自动释放键鼠".into())).await;
                }
            }

            // 6. 自动重连已记住的对端地址
            _ = reconnect_tick.tick() => {
                if session.is_none() && !connecting_in_flight && !config.auto_connect_addr.trim().is_empty() {
                    let addr = normalize_addr(&config.auto_connect_addr, config.tcp_port);
                    if !addr.is_empty() {
                        connecting_in_flight = true;
                        spawn_dialer(addr, state.clone(), platform.clone(), net_tx.clone());
                    }
                }
            }
        }
    }
}

async fn handle_toggle_remote(
    mode: &mut ControlMode,
    session: &Option<ActiveSession>,
    config: &AppConfig,
    control: &CaptureControl,
    platform: &PlatformBackend,
    state: &Arc<RwLock<SharedState>>,
) {
    let Some(s) = session else { return };
    match *mode {
        ControlMode::Local => {
            *mode = ControlMode::ControllingRemote;
            platform.enter_remote_capture(config.peer_edge, 0.5);
            // 手动切换控制权时传 pos_ratio = -1.0，指示对端将光标直接置入屏幕中央，避免紧贴返回边微抖立刻弹回
            let _ = s.out_tx.send(WireMessage::EnterRemote {
                entry_edge: config.peer_edge.opposite(),
                pos_ratio: -1.0,
            });
            update_mode_snapshot(state, *mode).await;
        }
        ControlMode::ControllingRemote => {
            let _ = s.out_tx.send(WireMessage::Input(InputEvent::ReleaseAll));
            platform.leave_remote_capture(config.peer_edge, 0.5);
            *mode = ControlMode::Local;
            update_mode_snapshot(state, *mode).await;
        }
        ControlMode::ControlledByRemote => {
            platform.release_all_injected();
            let _ = s.out_tx.send(WireMessage::LeaveRemote {
                return_edge: s.exit_edge_when_controlled.opposite(),
                pos_ratio: 0.5,
            });
            *mode = ControlMode::Local;
            let _ = control;
            update_mode_snapshot(state, *mode).await;
        }
    }
}

async fn reset_to_local(
    mode: &mut ControlMode,
    control: &CaptureControl,
    platform: &PlatformBackend,
    state: &Arc<RwLock<SharedState>>,
    err_msg: Option<String>,
) {
    if *mode == ControlMode::ControllingRemote {
        let edge = state.read().await.config.peer_edge;
        platform.leave_remote_capture(edge, 0.5);
    } else if *mode == ControlMode::ControlledByRemote {
        platform.release_all_injected();
    }
    *mode = ControlMode::Local;
    control.peer_connected.store(false, Ordering::Relaxed);
    control.set_watch_edge(None);

    let mut st = state.write().await;
    st.mode = ControlMode::Local;
    st.connected_peer = None;
    st.connected_addr = None;
    st.rtt_ms = None;
    if let Some(e) = err_msg {
        st.last_error = Some(e);
    }
}

fn apply_watch_edge(control: &CaptureControl, cfg: &AppConfig, connected: bool) {
    if connected && cfg.edge_switch_enabled {
        control.set_watch_edge(Some(cfg.peer_edge));
    } else {
        control.set_watch_edge(None);
    }
}

async fn update_mode_snapshot(state: &Arc<RwLock<SharedState>>, mode: ControlMode) {
    let mut st = state.write().await;
    st.mode = mode;
}

async fn push_clip_log(
    state: &Arc<RwLock<SharedState>>,
    direction: &str,
    kind: ClipboardKind,
    summary: String,
    size_bytes: usize,
) {
    let mut st = state.write().await;
    let secs = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    // 简易本地东八区 HH:MM:SS（仅用于日志展示）
    let cn = (secs + 8 * 3600) % 86400;
    let time_str = format!("{:02}:{:02}:{:02}", cn / 3600, (cn % 3600) / 60, cn % 60);
    st.clipboard_logs.push_front(ClipboardLogEntry {
        time_str,
        direction: direction.into(),
        kind: match kind {
            ClipboardKind::Text => "text".into(),
            ClipboardKind::PngImage => "image".into(),
        },
        summary,
        size_bytes,
    });
    while st.clipboard_logs.len() > 20 {
        st.clipboard_logs.pop_back();
    }
}

fn make_clip_summary(kind: ClipboardKind, data: &[u8]) -> String {
    match kind {
        ClipboardKind::Text => {
            let s = String::from_utf8_lossy(data);
            let single_line = s.replace(['\r', '\n'], " ");
            let mut out = String::new();
            for (idx, ch) in single_line.chars().enumerate() {
                if idx >= 48 {
                    out.push('…');
                    break;
                }
                out.push(ch);
            }
            out
        }
        ClipboardKind::PngImage => format!("PNG 截图 ({:.1} KB)", (data.len() as f64) / 1024.0),
    }
}

fn normalize_addr(raw: &str, default_port: u16) -> String {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return String::new();
    }
    if trimmed.contains(':') {
        trimmed.to_string()
    } else {
        format!("{trimmed}:{default_port}")
    }
}

fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

fn spawn_tcp_listener(
    tcp_port: u16,
    state: Arc<RwLock<SharedState>>,
    platform: Arc<PlatformBackend>,
    net_tx: mpsc::UnboundedSender<NetEvent>,
) {
    tokio::spawn(async move {
        let bind_addr = format!("0.0.0.0:{tcp_port}");
        let listener = match TcpListener::bind(&bind_addr).await {
            Ok(l) => l,
            Err(e) => {
                warn!("TCP 核心监听 {bind_addr} 失败: {e}");
                let mut st = state.write().await;
                st.last_error = Some(format!("监听端口 {tcp_port} 失败: {e}"));
                return;
            }
        };
        info!("LanBridge 加密核心监听已启动: {bind_addr}");

        loop {
            match listener.accept().await {
                Ok((stream, addr)) => {
                    let st = state.clone();
                    let plat = platform.clone();
                    let tx = net_tx.clone();
                    tokio::spawn(async move {
                        let (local_peer, secret) = {
                            let guard = st.read().await;
                            let g = plat.screen_geometry();
                            (
                                PeerInfo {
                                    node_id: guard.config.node_id.clone(),
                                    name: guard.config.device_name.clone(),
                                    os: OsKind::current(),
                                    screen_width: g.width.max(1) as u32,
                                    screen_height: g.height.max(1) as u32,
                                },
                                guard.config.secret.clone(),
                            )
                        };
                        match perform_handshake(stream, addr, local_peer, &secret).await {
                            Ok(link) => {
                                let _ = tx.send(NetEvent::Connected(link));
                            }
                            Err(e) => {
                                warn!("来自 {addr} 的入站握手失败: {e}");
                                let _ = tx.send(NetEvent::ConnectFailed(format!(
                                    "入站握手失败 ({addr}): {e}"
                                )));
                            }
                        }
                    });
                }
                Err(e) => {
                    warn!("TCP accept 异常: {e}");
                    tokio::time::sleep(Duration::from_millis(200)).await;
                }
            }
        }
    });
}

fn spawn_dialer(
    addr_str: String,
    state: Arc<RwLock<SharedState>>,
    platform: Arc<PlatformBackend>,
    net_tx: mpsc::UnboundedSender<NetEvent>,
) {
    tokio::spawn(async move {
        let connect_res = tokio::time::timeout(
            Duration::from_secs(3),
            TcpStream::connect(&addr_str),
        )
        .await;
        let stream = match connect_res {
            Ok(Ok(s)) => s,
            Ok(Err(e)) => {
                let _ = net_tx.send(NetEvent::ConnectFailed(format!("无法连接 {addr_str}: {e}")));
                return;
            }
            Err(_) => {
                let _ = net_tx.send(NetEvent::ConnectFailed(format!("连接 {addr_str} 超时")));
                return;
            }
        };
        let remote_addr = stream
            .peer_addr()
            .unwrap_or_else(|_| "0.0.0.0:0".parse().unwrap());
        let (local_peer, secret) = {
            let guard = state.read().await;
            let g = platform.screen_geometry();
            (
                PeerInfo {
                    node_id: guard.config.node_id.clone(),
                    name: guard.config.device_name.clone(),
                    os: OsKind::current(),
                    screen_width: g.width.max(1) as u32,
                    screen_height: g.height.max(1) as u32,
                },
                guard.config.secret.clone(),
            )
        };
        match perform_handshake(stream, remote_addr, local_peer, &secret).await {
            Ok(link) => {
                let _ = net_tx.send(NetEvent::Connected(link));
            }
            Err(e) => {
                let _ = net_tx.send(NetEvent::ConnectFailed(format!("握手失败 ({addr_str}): {e}")));
            }
        }
    });
}
