//! 加密 TCP 传输与配对握手封装
//!
//! - 启用 TCP_NODELAY 彻底消除 Nagle 缓冲延迟（保障鼠标移动 <1ms）
//! - 握手时双方互发带随机 Nonce 的 SHA-256 配对码证明，且全程走 ChaCha20-Poly1305 AEAD 加密

use lanbridge_proto::{
    handshake_auth_proof, CipherState, PeerInfo, ProtocolError, WireMessage, PROTOCOL_VERSION,
};
use rand::RngCore;
use std::net::SocketAddr;
use std::time::Duration;
use tokio::net::tcp::{OwnedReadHalf, OwnedWriteHalf};
use tokio::net::TcpStream;
use tokio::time::timeout;

pub struct EstablishedLink {
    pub remote_addr: SocketAddr,
    pub remote_peer: PeerInfo,
    pub cipher: CipherState,
    pub reader: OwnedReadHalf,
    pub writer: OwnedWriteHalf,
}

/// 在已建立的 TCP 连接上执行双向加密握手与配对码校验
pub async fn perform_handshake(
    stream: TcpStream,
    remote_addr: SocketAddr,
    local_peer: PeerInfo,
    secret: &str,
) -> Result<EstablishedLink, ProtocolError> {
    let _ = stream.set_nodelay(true);
    let cipher = CipherState::from_secret(secret);
    let (mut reader, mut writer) = stream.into_split();

    let mut my_nonce = [0u8; 16];
    rand::thread_rng().fill_bytes(&mut my_nonce);
    let my_proof = handshake_auth_proof(secret, &local_peer.node_id, &my_nonce);
    let hello = WireMessage::Hello {
        protocol_version: PROTOCOL_VERSION,
        peer: local_peer,
        nonce: my_nonce,
        auth_proof: my_proof,
    };

    // 并发收发 Hello，避免互相等待超时
    let write_fut = cipher.write_message(&mut writer, &hello);
    let read_fut = cipher.read_message(&mut reader);
    let (w_res, r_res) = timeout(Duration::from_secs(5), async {
        tokio::join!(write_fut, read_fut)
    })
    .await
    .map_err(|_| {
        ProtocolError::Io(std::io::Error::new(
            std::io::ErrorKind::TimedOut,
            "握手超时",
        ))
    })?;
    w_res?;
    let peer_msg = r_res?;

    let (remote_ver, remote_peer, remote_nonce, remote_proof) = match peer_msg {
        WireMessage::Hello {
            protocol_version,
            peer,
            nonce,
            auth_proof,
        } => (protocol_version, peer, nonce, auth_proof),
        _ => return Err(ProtocolError::Decode("首包不是 Hello 握手消息".into())),
    };

    if remote_ver != PROTOCOL_VERSION {
        let _ = cipher
            .write_message(
                &mut writer,
                &WireMessage::HelloAck {
                    accepted: false,
                    reason: format!("协议版本不匹配: {remote_ver} != {PROTOCOL_VERSION}"),
                },
            )
            .await;
        return Err(ProtocolError::VersionMismatch {
            local: PROTOCOL_VERSION,
            remote: remote_ver,
        });
    }

    let expected = handshake_auth_proof(secret, &remote_peer.node_id, &remote_nonce);
    if expected != remote_proof {
        let _ = cipher
            .write_message(
                &mut writer,
                &WireMessage::HelloAck {
                    accepted: false,
                    reason: "配对口令校验失败".into(),
                },
            )
            .await;
        return Err(ProtocolError::AuthFailed);
    }

    let ack = WireMessage::HelloAck {
        accepted: true,
        reason: "ok".into(),
    };
    let (w2, r2) = timeout(Duration::from_secs(5), async {
        tokio::join!(
            cipher.write_message(&mut writer, &ack),
            cipher.read_message(&mut reader)
        )
    })
    .await
    .map_err(|_| {
        ProtocolError::Io(std::io::Error::new(
            std::io::ErrorKind::TimedOut,
            "等待握手确认超时",
        ))
    })?;
    w2?;
    match r2? {
        WireMessage::HelloAck { accepted: true, .. } => Ok(EstablishedLink {
            remote_addr,
            remote_peer,
            cipher,
            reader,
            writer,
        }),
        WireMessage::HelloAck {
            accepted: false,
            reason,
        } => Err(ProtocolError::Decode(format!("对端拒绝连接: {reason}"))),
        _ => Err(ProtocolError::Decode("未收到合法的 HelloAck".into())),
    }
}
