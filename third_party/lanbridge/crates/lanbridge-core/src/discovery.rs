//! 多网卡局域网 UDP 自动发现服务
//!
//! 专门适配双网卡、热点、虚拟组网与代理共存环境（如同时存在 198.18.0.1 代理 TUN、
//! Wi-Fi 192.168.1.x、热点 192.168.50.1、虚拟组网 10.200.0.x）：
//! - 自动过滤回环、APIPA（169.254.*）及 198.18/19 代理假 IP 网卡；
//! - 支持「自动（全部局域网网卡）」或指定单张网卡进行定向 UDP 广播发包与子网收包过滤；
//! - 支持主动探测（request_reply=true）：切换网卡或点击「重新搜索」时秒级刷新同网段设备。

use crate::config::DEFAULT_DISCOVERY_PORT;
use lanbridge_proto::{DiscoveryBeacon, OsKind, PROTOCOL_VERSION};
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, HashSet};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, SocketAddrV4};
use std::sync::Arc;
use std::time::{Duration, Instant};
use tokio::net::UdpSocket;
use tokio::sync::{mpsc, RwLock};
use tracing::{debug, info, warn};

/// 本机可用于局域网搜索的 IPv4 网卡信息
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LanInterfaceInfo {
    /// 持久化用的稳定唯一标识（单 IP 网卡为系统网卡名，如 "WLAN"/"en0"；同网卡多 IP 时为 "name|ip"）
    pub id: String,
    /// 系统网卡名称（Windows 友好名 / macOS BSD 名）
    pub name: String,
    /// 网卡 IPv4 地址
    pub ip: String,
    /// CIDR 子网前缀长度（如 24）
    pub prefix_len: u8,
    /// 子网定向广播地址（如 192.168.1.255）
    pub broadcast: String,
    /// 是否疑似虚拟/组网/隧道网卡（仅用于排序与界面提示，不限制用户手动选择）
    pub is_virtual: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DiscoveredPeer {
    pub node_id: String,
    pub name: String,
    pub os: OsKind,
    pub ip: String,
    pub tcp_port: u16,
    pub screen_width: u32,
    pub screen_height: u32,
    pub last_seen_secs_ago: u64,
    /// 命中的本机网卡名称（便于多网卡环境下识别来源网段）
    #[serde(default)]
    pub via_interface: String,
}

#[derive(Debug, Clone)]
struct PeerEntry {
    beacon: DiscoveryBeacon,
    ip: Ipv4Addr,
    via_interface: String,
    last_seen: Instant,
}

#[derive(Clone, Default)]
pub struct DiscoveryRegistry {
    peers: Arc<RwLock<HashMap<(String, Ipv4Addr), PeerEntry>>>,
}

impl DiscoveryRegistry {
    pub async fn list(&self) -> Vec<DiscoveredPeer> {
        let now = Instant::now();
        let map = self.peers.read().await;
        let mut out: Vec<DiscoveredPeer> = map
            .values()
            .filter(|e| now.duration_since(e.last_seen) <= Duration::from_secs(12))
            .map(|e| DiscoveredPeer {
                node_id: e.beacon.node_id.clone(),
                name: e.beacon.name.clone(),
                os: e.beacon.os,
                ip: e.ip.to_string(),
                tcp_port: e.beacon.tcp_port,
                screen_width: e.beacon.screen_width,
                screen_height: e.beacon.screen_height,
                last_seen_secs_ago: now.duration_since(e.last_seen).as_secs(),
                via_interface: e.via_interface.clone(),
            })
            .collect();
        out.sort_by(|a, b| a.name.cmp(&b.name).then_with(|| a.ip.cmp(&b.ip)));
        out
    }

    pub async fn clear(&self) {
        self.peers.write().await.clear();
    }

    async fn upsert(&self, ip: Ipv4Addr, via_interface: String, beacon: DiscoveryBeacon) {
        let mut map = self.peers.write().await;
        map.insert(
            (beacon.node_id.clone(), ip),
            PeerEntry {
                beacon,
                ip,
                via_interface,
                last_seen: Instant::now(),
            },
        );
    }
}

fn is_likely_virtual_interface(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    const PREFIXES: &[&str] = &[
        "utun",
        "tun",
        "tap",
        "wg",
        "et_",
        "zt",
        "br-",
        "veth",
        "awdl",
        "llw",
        "anpi",
        "feth",
        "gif",
        "stf",
    ];
    if PREFIXES.iter().any(|p| lower.starts_with(p)) {
        return true;
    }
    const KEYWORDS: &[&str] = &[
        "easytier",
        "tailscale",
        "zerotier",
        "wireguard",
        "vethernet",
        "vmware",
        "virtualbox",
        "vbox",
        "docker",
        "hyper-v",
        "radmin",
        "hamachi",
        "clash",
        "mihomo",
        "npcap",
        "loopback",
        "bridge",
        "vpn",
    ];
    KEYWORDS.iter().any(|k| lower.contains(k))
}

/// 枚举本机所有适合局域网搜索的 IPv4 网卡（排除回环、APIPA 与 198.18/19 代理假 IP 网卡）
pub fn list_lan_interfaces() -> Vec<LanInterfaceInfo> {
    let Ok(ifaces) = if_addrs::get_if_addrs() else {
        return Vec::new();
    };

    struct RawIface {
        name: String,
        ip: Ipv4Addr,
        prefix_len: u8,
        broadcast: Ipv4Addr,
        is_virtual: bool,
    }

    let mut seen_pairs: HashSet<(String, Ipv4Addr)> = HashSet::new();
    let mut name_counts: HashMap<String, usize> = HashMap::new();
    let mut raw_list = Vec::new();

    for iface in ifaces {
        if iface.is_loopback() {
            continue;
        }
        let if_addrs::IfAddr::V4(v4) = iface.addr else {
            continue;
        };
        let ip = v4.ip;
        let oct = ip.octets();
        // 排除 0.0.0.0、127.x、169.254.x（未分配地址的断开网卡）、198.18/19（代理 TUN fake-ip）
        if ip.is_unspecified()
            || oct[0] == 127
            || (oct[0] == 169 && oct[1] == 254)
            || (oct[0] == 198 && (oct[1] == 18 || oct[1] == 19))
        {
            continue;
        }
        if !seen_pairs.insert((iface.name.clone(), ip)) {
            continue;
        }
        let prefix_len = if v4.prefixlen > 0 && v4.prefixlen <= 32 {
            v4.prefixlen
        } else {
            u32::from(v4.netmask).count_ones() as u8
        };
        let broadcast = v4.broadcast.unwrap_or_else(|| {
            let ip_u32 = u32::from(ip);
            let mask_u32 = u32::from(v4.netmask);
            if mask_u32 == 0 {
                Ipv4Addr::BROADCAST
            } else {
                Ipv4Addr::from(ip_u32 | !mask_u32)
            }
        });
        let is_virtual = is_likely_virtual_interface(&iface.name);
        *name_counts.entry(iface.name.clone()).or_insert(0) += 1;
        raw_list.push(RawIface {
            name: iface.name,
            ip,
            prefix_len,
            broadcast,
            is_virtual,
        });
    }

    let mut out: Vec<LanInterfaceInfo> = raw_list
        .into_iter()
        .map(|r| {
            let multi = name_counts.get(&r.name).copied().unwrap_or(1) > 1;
            let id = if multi {
                format!("{}|{}", r.name, r.ip)
            } else {
                r.name.clone()
            };
            LanInterfaceInfo {
                id,
                name: r.name,
                ip: r.ip.to_string(),
                prefix_len: r.prefix_len,
                broadcast: r.broadcast.to_string(),
                is_virtual: r.is_virtual,
            }
        })
        .collect();

    // 真实局域网/热点网卡排在前面，虚拟/组网网卡排在后面，同组按名称和 IP 稳定排序
    out.sort_by(|a, b| {
        a.is_virtual
            .cmp(&b.is_virtual)
            .then_with(|| a.name.cmp(&b.name))
            .then_with(|| a.ip.cmp(&b.ip))
    });
    out
}

/// 兼容旧调用：列出本机全部局域网 IPv4 及定向广播地址
pub fn list_lan_ipv4s() -> Vec<(Ipv4Addr, Ipv4Addr)> {
    list_lan_interfaces()
        .into_iter()
        .filter_map(|iface| {
            let ip = iface.ip.parse::<Ipv4Addr>().ok()?;
            let bcast = iface.broadcast.parse::<Ipv4Addr>().ok()?;
            Some((ip, bcast))
        })
        .collect()
}

/// 按用户选择的网卡标识查找当前在线的网卡（支持 id 精确匹配、网卡名匹配或 IP 兜底）
pub fn match_interface<'a>(
    ifaces: &'a [LanInterfaceInfo],
    selected: &str,
) -> Option<&'a LanInterfaceInfo> {
    let key = selected.trim();
    if key.is_empty() {
        return None;
    }
    if let Some(hit) = ifaces.iter().find(|i| i.id == key) {
        return Some(hit);
    }
    if let Some(hit) = ifaces.iter().find(|i| i.name == key) {
        return Some(hit);
    }
    if let Some(hit) = ifaces.iter().find(|i| i.ip == key) {
        return Some(hit);
    }
    // 兼容 "name|old_ip" 续租换 IP 后的回退匹配
    if let Some((name_part, _)) = key.split_once('|') {
        if let Some(hit) = ifaces.iter().find(|i| i.name == name_part) {
            return Some(hit);
        }
    }
    None
}

/// 判断对端 IP 是否与指定网卡位于同一 IPv4 子网
pub fn same_subnet(peer_ip: Ipv4Addr, iface_ip: Ipv4Addr, prefix_len: u8) -> bool {
    if prefix_len == 0 {
        return true;
    }
    // 对 /31 或 /32 点对点虚拟网卡适当放宽到 /24，避免虚拟组网收不到同段节点
    let effective_prefix = if prefix_len >= 31 { 24 } else { prefix_len };
    let mask: u32 = !0u32 << (32 - effective_prefix);
    (u32::from(peer_ip) & mask) == (u32::from(iface_ip) & mask)
}

/// 判断收到的数据包来源 IP 是否允许被当前网卡配置收录，并返回命中的网卡显示名
fn match_incoming_interface(
    src_ip: Ipv4Addr,
    selected: &str,
    ifaces: &[LanInterfaceInfo],
) -> Option<String> {
    let sel = selected.trim();
    if !sel.is_empty() {
        let iface = match_interface(ifaces, sel)?;
        let iface_ip = iface.ip.parse::<Ipv4Addr>().ok()?;
        if same_subnet(src_ip, iface_ip, iface.prefix_len) {
            return Some(iface.name.clone());
        }
        return None;
    }

    // 自动模式：排除代理假 IP，其余全部收录，并尽量反查所属本机网卡名
    let oct = src_ip.octets();
    if oct[0] == 198 && (oct[1] == 18 || oct[1] == 19) {
        return None;
    }
    for iface in ifaces {
        if let Ok(iface_ip) = iface.ip.parse::<Ipv4Addr>() {
            if same_subnet(src_ip, iface_ip, iface.prefix_len) {
                return Some(iface.name.clone());
            }
        }
    }
    Some(String::new())
}

/// 通过指定网卡逐一绑定源 IP 发送 UDP 发现广播，确保多网卡/热点环境下严格从目标网卡出站
async fn send_beacon_on_interfaces(
    fallback_sock: &UdpSocket,
    targets: &[LanInterfaceInfo],
    bytes: &[u8],
) {
    for iface in targets {
        let Ok(iface_ip) = iface.ip.parse::<Ipv4Addr>() else {
            continue;
        };
        let bcast_ip = iface
            .broadcast
            .parse::<Ipv4Addr>()
            .unwrap_or(Ipv4Addr::BROADCAST);

        // 绑定到该网卡的具体 IP，使操作系统严格走该网卡发送且源 IP 准确对应此网段
        let bound_sock = UdpSocket::bind(SocketAddrV4::new(iface_ip, 0)).await;
        match bound_sock {
            Ok(sock) => {
                let _ = sock.set_broadcast(true);
                let mut sent_bcast = false;
                if bcast_ip != iface_ip && !bcast_ip.is_unspecified() {
                    let dst = SocketAddrV4::new(bcast_ip, DEFAULT_DISCOVERY_PORT);
                    if sock.send_to(bytes, dst).await.is_ok() {
                        sent_bcast = true;
                    }
                }
                if bcast_ip != Ipv4Addr::BROADCAST {
                    let dst_limited = SocketAddrV4::new(Ipv4Addr::BROADCAST, DEFAULT_DISCOVERY_PORT);
                    let _ = sock.send_to(bytes, dst_limited).await;
                } else if !sent_bcast {
                    let dst_limited = SocketAddrV4::new(Ipv4Addr::BROADCAST, DEFAULT_DISCOVERY_PORT);
                    let _ = sock.send_to(bytes, dst_limited).await;
                }
            }
            Err(_) => {
                // 绑定临时源 IP 失败时回退共享监听端口向定向子网广播发送
                if bcast_ip != iface_ip && !bcast_ip.is_unspecified() {
                    let dst = SocketAddrV4::new(bcast_ip, DEFAULT_DISCOVERY_PORT);
                    let _ = fallback_sock.send_to(bytes, dst).await;
                }
            }
        }
    }
}

/// 向主动探测方单播回复本机信标（目标端口固定为 DEFAULT_DISCOVERY_PORT）
async fn send_direct_reply(
    fallback_sock: &UdpSocket,
    src_ip: Ipv4Addr,
    matched_iface: Option<&LanInterfaceInfo>,
    bytes: &[u8],
) {
    let dst = SocketAddrV4::new(src_ip, DEFAULT_DISCOVERY_PORT);
    if let Some(iface) = matched_iface {
        if let Ok(iface_ip) = iface.ip.parse::<Ipv4Addr>() {
            if let Ok(sock) = UdpSocket::bind(SocketAddrV4::new(iface_ip, 0)).await {
                if sock.send_to(bytes, dst).await.is_ok() {
                    return;
                }
            }
        }
    }
    let _ = fallback_sock.send_to(bytes, dst).await;
}

async fn broadcast_once(
    fallback_sock: &UdpSocket,
    node_id: &str,
    device_name: &Arc<RwLock<String>>,
    selected_iface: &Arc<RwLock<String>>,
    tcp_port: u16,
    screen_size_fn: &Arc<dyn Fn() -> (u32, u32) + Send + Sync>,
    request_reply: bool,
) {
    let (w, h) = screen_size_fn();
    let name = device_name.read().await.clone();
    let beacon = DiscoveryBeacon {
        protocol_version: PROTOCOL_VERSION,
        node_id: node_id.to_string(),
        name,
        os: OsKind::current(),
        tcp_port,
        screen_width: w,
        screen_height: h,
        request_reply,
    };
    let Ok(bytes) = serde_json::to_vec(&beacon) else {
        return;
    };

    let all_ifaces = list_lan_interfaces();
    let sel = selected_iface.read().await.clone();
    let targets: Vec<LanInterfaceInfo> = if sel.trim().is_empty() {
        all_ifaces
    } else if let Some(hit) = match_interface(&all_ifaces, &sel) {
        vec![hit.clone()]
    } else {
        // 用户指定了某张网卡但该网卡当前离线/拔出：不越界往其他无关网卡乱发广播
        debug!("指定搜索网卡「{sel}」当前未连接，跳过本轮广播");
        return;
    };

    if targets.is_empty() {
        let _ = fallback_sock
            .send_to(&bytes, SocketAddrV4::new(Ipv4Addr::BROADCAST, DEFAULT_DISCOVERY_PORT))
            .await;
        return;
    }
    send_beacon_on_interfaces(fallback_sock, &targets, &bytes).await;
}

pub fn spawn_discovery_task(
    registry: DiscoveryRegistry,
    node_id: String,
    device_name: Arc<RwLock<String>>,
    selected_iface: Arc<RwLock<String>>,
    tcp_port: u16,
    screen_size_fn: Arc<dyn Fn() -> (u32, u32) + Send + Sync>,
    mut rescan_rx: mpsc::UnboundedReceiver<()>,
) {
    tokio::spawn(async move {
        // 接收端固定绑定 0.0.0.0:24882（macOS/BSD 绑定单播 IP 会收不到广播包，故统一监听 0.0.0.0 再按网卡子网过滤）
        let bind_addr = SocketAddr::from(([0, 0, 0, 0], DEFAULT_DISCOVERY_PORT));
        let socket = match UdpSocket::bind(bind_addr).await {
            Ok(s) => s,
            Err(e) => {
                warn!("UDP 自动发现端口 {DEFAULT_DISCOVERY_PORT} 绑定失败: {e}（仍可手动输入 IP 连接）");
                return;
            }
        };
        if let Err(e) = socket.set_broadcast(true) {
            warn!("启用 UDP 广播标志失败: {e}");
        }
        let socket = Arc::new(socket);
        info!("局域网 UDP 自动发现已启动，端口 {DEFAULT_DISCOVERY_PORT}");

        // 广播发送与即时重搜协程
        let send_sock = socket.clone();
        let my_id = node_id.clone();
        let name_for_send = device_name.clone();
        let iface_for_send = selected_iface.clone();
        let size_for_send = screen_size_fn.clone();
        let reg_for_send = registry.clone();
        tokio::spawn(async move {
            let mut ticker = tokio::time::interval(Duration::from_secs(2));
            // 首次启动先发一次主动探测，尽快发现已有设备
            let mut first_tick = true;
            loop {
                tokio::select! {
                    _ = ticker.tick() => {
                        let req_reply = first_tick;
                        first_tick = false;
                        broadcast_once(
                            &send_sock,
                            &my_id,
                            &name_for_send,
                            &iface_for_send,
                            tcp_port,
                            &size_for_send,
                            req_reply,
                        ).await;
                    }
                    Some(()) = rescan_rx.recv() => {
                        // 合并短时间内连续的多次重搜触发
                        while rescan_rx.try_recv().is_ok() {}
                        reg_for_send.clear().await;
                        broadcast_once(
                            &send_sock,
                            &my_id,
                            &name_for_send,
                            &iface_for_send,
                            tcp_port,
                            &size_for_send,
                            true,
                        ).await;
                        // 250ms 后补发一次，防单包 UDP 偶发丢失
                        tokio::time::sleep(Duration::from_millis(250)).await;
                        broadcast_once(
                            &send_sock,
                            &my_id,
                            &name_for_send,
                            &iface_for_send,
                            tcp_port,
                            &size_for_send,
                            true,
                        ).await;
                    }
                }
            }
        });

        // 广播接收循环
        let mut buf = vec![0u8; 4096];
        loop {
            match socket.recv_from(&mut buf).await {
                Ok((n, src)) => {
                    let IpAddr::V4(ip) = src.ip() else { continue };
                    let Ok(beacon) = serde_json::from_slice::<DiscoveryBeacon>(&buf[..n]) else {
                        continue;
                    };
                    if beacon.node_id == node_id {
                        continue;
                    }
                    let sel = selected_iface.read().await.clone();
                    let ifaces = list_lan_interfaces();
                    let Some(via_name) = match_incoming_interface(ip, &sel, &ifaces) else {
                        continue;
                    };

                    let need_reply = beacon.request_reply;
                    debug!(
                        "发现局域网节点: {} ({:?}) @ {}:{} [网卡={}]",
                        beacon.name, beacon.os, ip, beacon.tcp_port, via_name
                    );
                    registry.upsert(ip, via_name.clone(), beacon).await;

                    if need_reply {
                        let (w, h) = screen_size_fn();
                        let name = device_name.read().await.clone();
                        let reply = DiscoveryBeacon {
                            protocol_version: PROTOCOL_VERSION,
                            node_id: node_id.clone(),
                            name,
                            os: OsKind::current(),
                            tcp_port,
                            screen_width: w,
                            screen_height: h,
                            request_reply: false,
                        };
                        if let Ok(reply_bytes) = serde_json::to_vec(&reply) {
                            let matched = if !via_name.is_empty() {
                                ifaces.iter().find(|i| i.name == via_name)
                            } else {
                                None
                            };
                            send_direct_reply(&socket, ip, matched, &reply_bytes).await;
                        }
                    }
                }
                Err(e) => {
                    warn!("UDP 发现接收异常: {e}");
                    tokio::time::sleep(Duration::from_secs(1)).await;
                }
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample_ifaces() -> Vec<LanInterfaceInfo> {
        vec![
            LanInterfaceInfo {
                id: "WLAN".into(),
                name: "WLAN".into(),
                ip: "192.168.1.20".into(),
                prefix_len: 24,
                broadcast: "192.168.1.255".into(),
                is_virtual: false,
            },
            LanInterfaceInfo {
                id: "Hotspot".into(),
                name: "Hotspot".into(),
                ip: "192.168.50.1".into(),
                prefix_len: 24,
                broadcast: "192.168.50.255".into(),
                is_virtual: false,
            },
            LanInterfaceInfo {
                id: "wg0".into(),
                name: "wg0".into(),
                ip: "10.200.0.9".into(),
                prefix_len: 24,
                broadcast: "10.200.0.255".into(),
                is_virtual: true,
            },
        ]
    }

    #[test]
    fn test_same_subnet() {
        assert!(same_subnet(
            Ipv4Addr::new(192, 168, 50, 55),
            Ipv4Addr::new(192, 168, 50, 1),
            24
        ));
        assert!(!same_subnet(
            Ipv4Addr::new(192, 168, 1, 55),
            Ipv4Addr::new(192, 168, 50, 1),
            24
        ));
        assert!(same_subnet(
            Ipv4Addr::new(10, 200, 0, 12),
            Ipv4Addr::new(10, 200, 0, 9),
            32
        ));
    }

    #[test]
    fn test_match_interface_and_filter() {
        let ifaces = sample_ifaces();
        assert_eq!(
            match_interface(&ifaces, "Hotspot").map(|i| i.ip.as_str()),
            Some("192.168.50.1")
        );
        assert_eq!(
            match_interface(&ifaces, "192.168.1.20").map(|i| i.name.as_str()),
            Some("WLAN")
        );
        assert_eq!(
            match_interface(&ifaces, "Hotspot|192.168.50.99").map(|i| i.name.as_str()),
            Some("Hotspot")
        );

        // 指定热点网卡时，只收录 192.168.50.x，忽略 192.168.1.x 和虚拟组网
        assert_eq!(
            match_incoming_interface(Ipv4Addr::new(192, 168, 50, 55), "Hotspot", &ifaces),
            Some("Hotspot".into())
        );
        assert_eq!(
            match_incoming_interface(Ipv4Addr::new(192, 168, 1, 55), "Hotspot", &ifaces),
            None
        );
        assert_eq!(
            match_incoming_interface(Ipv4Addr::new(10, 200, 0, 6), "Hotspot", &ifaces),
            None
        );

        // 自动模式全部收录并正确归属网卡，仍过滤 198.18.x
        assert_eq!(
            match_incoming_interface(Ipv4Addr::new(10, 200, 0, 6), "", &ifaces),
            Some("wg0".into())
        );
        assert_eq!(
            match_incoming_interface(Ipv4Addr::new(198, 18, 0, 2), "", &ifaces),
            None
        );
    }
}
