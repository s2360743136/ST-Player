//! ChaCha20-Poly1305 对称加密帧传输实现
//!
//! 每次加密自动生成随机 96-bit Nonce（配合配对码派生的 256-bit 密钥），
//! 防止明文窃听与篡改，且跨 Windows/macOS 纯 Rust 编译无任何 OpenSSL 依赖。

use crate::message::{ProtocolError, WireMessage, MAX_FRAME_LEN};
use chacha20poly1305::{
    aead::{Aead, KeyInit},
    ChaCha20Poly1305, Nonce,
};
use rand::RngCore;
use sha2::{Digest, Sha256};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

/// 从用户配对口令派生 32 字节对称加密密钥（带固定域分隔前缀）
pub fn derive_key(secret: &str) -> [u8; 32] {
    let mut hasher = Sha256::new();
    hasher.update(b"LanBridge-v1-AEAD-Key::");
    hasher.update(secret.as_bytes());
    let out = hasher.finalize();
    let mut key = [0u8; 32];
    key.copy_from_slice(&out);
    key
}

/// 计算握手证明：证明自己持有相同的配对码且绑定本端 node_id 与随机 nonce
pub fn handshake_auth_proof(secret: &str, node_id: &str, nonce: &[u8; 16]) -> [u8; 32] {
    let mut hasher = Sha256::new();
    hasher.update(b"LanBridge-v1-AuthProof::");
    hasher.update(secret.as_bytes());
    hasher.update(b"::");
    hasher.update(node_id.as_bytes());
    hasher.update(nonce);
    let out = hasher.finalize();
    let mut proof = [0u8; 32];
    proof.copy_from_slice(&out);
    proof
}

/// 单连接加解密状态
#[derive(Clone)]
pub struct CipherState {
    cipher: ChaCha20Poly1305,
}

impl CipherState {
    pub fn from_secret(secret: &str) -> Self {
        let key = derive_key(secret);
        let cipher = ChaCha20Poly1305::new((&key).into());
        Self { cipher }
    }

    /// 加密并将单条协议消息写入异步流
    pub async fn write_message<W: AsyncWrite + Unpin>(
        &self,
        writer: &mut W,
        msg: &WireMessage,
    ) -> Result<(), ProtocolError> {
        let plaintext = msg.encode()?;
        if plaintext.len() > MAX_FRAME_LEN {
            return Err(ProtocolError::InvalidLength(plaintext.len()));
        }
        let mut nonce_bytes = [0u8; 12];
        rand::thread_rng().fill_bytes(&mut nonce_bytes);
        let nonce = Nonce::from_slice(&nonce_bytes);
        let ciphertext = self
            .cipher
            .encrypt(nonce, plaintext.as_slice())
            .map_err(|_| ProtocolError::Crypto)?;

        let total_len = 12usize + ciphertext.len();
        writer.write_all(&(total_len as u32).to_be_bytes()).await?;
        writer.write_all(&nonce_bytes).await?;
        writer.write_all(&ciphertext).await?;
        writer.flush().await?;
        Ok(())
    }

    /// 从异步流读取并解密单条协议消息
    pub async fn read_message<R: AsyncRead + Unpin>(
        &self,
        reader: &mut R,
    ) -> Result<WireMessage, ProtocolError> {
        let mut len_buf = [0u8; 4];
        reader.read_exact(&mut len_buf).await?;
        let total_len = u32::from_be_bytes(len_buf) as usize;
        if total_len < 12 + 16 || total_len > MAX_FRAME_LEN + 64 {
            return Err(ProtocolError::InvalidLength(total_len));
        }

        let mut payload = vec![0u8; total_len];
        reader.read_exact(&mut payload).await?;
        let (nonce_bytes, ciphertext) = payload.split_at(12);
        let nonce = Nonce::from_slice(nonce_bytes);
        let plaintext = self
            .cipher
            .decrypt(nonce, ciphertext)
            .map_err(|_| ProtocolError::Crypto)?;

        WireMessage::decode(&plaintext)
    }
}
