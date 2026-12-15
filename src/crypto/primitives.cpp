#include "crypto/primitives.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <limits>

namespace mp::crypto {

namespace {

// BCryptDecrypt 校验认证标签失败时的返回值（ntstatus.h 里的 STATUS_AUTH_TAG_MISMATCH。
// 要和 windows.h 一起用 ntstatus.h 得先定义 WIN32_NO_STATUS，为一个常量不值得）
constexpr NTSTATUS kAuthTagMismatch = static_cast<NTSTATUS>(0xC000A002L);

void check(NTSTATUS status, const char* what) {
    if (!BCRYPT_SUCCESS(status)) {
        throw CryptoError(std::format("{}失败（系统加密接口返回 0x{:08X}）", what, static_cast<unsigned long>(status)));
    }
}

ULONG ulong_size(std::size_t size) {
    if (size > std::numeric_limits<ULONG>::max()) {
        throw CryptoError("数据太大，一次处理不了");
    }
    return static_cast<ULONG>(size);
}

// CNG 的输入参数是非 const 指针（只读也一样）。空数据时给一个有效地址：
// 长度为 0 时 CNG 不会去读，但有的系统版本把空指针本身当成参数错误
PUCHAR input_ptr(std::span<const std::uint8_t> data) {
    static const std::uint8_t empty = 0;
    return const_cast<PUCHAR>(data.empty() ? &empty : data.data());
}

BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth_info(std::span<const std::uint8_t, kNonceSize> nonce,
                                                std::span<const std::uint8_t> aad, PUCHAR tag) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info{};
    info.cbSize = sizeof(info);
    info.dwInfoVersion = BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION;
    info.pbNonce = const_cast<PUCHAR>(nonce.data());
    info.cbNonce = static_cast<ULONG>(kNonceSize);
    info.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    info.cbAuthData = ulong_size(aad.size());
    info.pbTag = tag;
    info.cbTag = static_cast<ULONG>(kTagSize);
    return info;
}

}  // namespace

void random_fill(std::span<std::uint8_t> out) {
    if (out.empty()) {
        return;
    }
    check(BCryptGenRandom(nullptr, out.data(), ulong_size(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG), "生成随机数");
}

Key256 random_key() {
    Key256 key{};
    random_fill(key);
    return key;
}

Digest sha256(std::span<const std::uint8_t> data) {
    Digest out{};
    // BCRYPT_SHA256_ALG_HANDLE 是系统预置的算法句柄（Windows 10 起），不用自己打开和关闭
    check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input_ptr(data), ulong_size(data.size()), out.data(),
                     static_cast<ULONG>(out.size())),
          "计算 SHA-256");
    return out;
}

Digest hmac_sha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> data) {
    // 空密钥按 HMAC 的定义等于补零到分组长度的密钥，换成 32 个 0 结果完全一样（HKDF 不给盐时就是这样），
    // 还避开了 CNG 对零长度密钥的不同处理
    static const std::array<std::uint8_t, 32> zero_key{};
    const std::span<const std::uint8_t> effective = key.empty() ? std::span<const std::uint8_t>(zero_key) : key;
    Digest out{};
    check(BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, input_ptr(effective), ulong_size(effective.size()), input_ptr(data),
                     ulong_size(data.size()), out.data(), static_cast<ULONG>(out.size())),
          "计算 HMAC");
    return out;
}

bool verify_ecdsa_p256(std::span<const std::uint8_t> public_key, std::span<const std::uint8_t> data,
                       std::span<const std::uint8_t> signature) {
    constexpr std::size_t kCoordinateSize = 32;  // P-256 的一个坐标、签名里的 r 或 s 都是 32 字节
    if (public_key.size() != 2 * kCoordinateSize || signature.size() != 2 * kCoordinateSize) {
        return false;
    }
    const Digest digest = sha256(data);  // 先算好：后面拿到系统句柄以后就不会再抛异常，不用担心句柄漏掉
    // 公钥摆成 CNG 认的格式：BCRYPT_ECCKEY_BLOB 头（"P-256 公钥"的标记、坐标长度）后面跟 X、Y
    std::array<std::uint8_t, sizeof(BCRYPT_ECCKEY_BLOB) + 2 * kCoordinateSize> blob{};
    const BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, static_cast<ULONG>(kCoordinateSize)};
    std::memcpy(blob.data(), &header, sizeof(header));
    std::ranges::copy(public_key, blob.begin() + sizeof(header));

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    check(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0), "打开 ECDSA 算法");
    BCRYPT_KEY_HANDLE key = nullptr;
    bool valid = false;
    // 坐标不在曲线上之类的坏公钥在导入这一步就失败：当作验签不通过
    if (BCRYPT_SUCCESS(BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob.data(),
                                           static_cast<ULONG>(blob.size()), 0))) {
        valid = BCRYPT_SUCCESS(BCryptVerifySignature(key, nullptr, const_cast<PUCHAR>(digest.data()),
                                                     static_cast<ULONG>(digest.size()), input_ptr(signature),
                                                     static_cast<ULONG>(signature.size()), 0));
        BCryptDestroyKey(key);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return valid;
}

Bytes hkdf_sha256(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                  std::span<const std::uint8_t> info, std::size_t length) {
    constexpr std::size_t kHashSize = 32;
    if (length > 255 * kHashSize) {
        throw CryptoError("HKDF 一次最多派生 8160 字节");
    }
    // 提取：PRK = HMAC(salt, ikm)；扩展：T(i) = HMAC(PRK, T(i-1) | info | i)，依次拼起来取前 length 字节
    Digest prk = hmac_sha256(salt, ikm);
    Bytes out;
    out.reserve(length);
    Bytes block;
    Digest t{};
    for (unsigned i = 1; out.size() < length; ++i) {
        block.clear();
        if (i > 1) {
            block.insert(block.end(), t.begin(), t.end());
        }
        block.insert(block.end(), info.begin(), info.end());
        block.push_back(static_cast<std::uint8_t>(i));
        t = hmac_sha256(prk, block);
        const std::size_t take = std::min(kHashSize, length - out.size());
        out.insert(out.end(), t.begin(), t.begin() + static_cast<std::ptrdiff_t>(take));
    }
    wipe(prk);
    wipe(t);
    wipe(block);
    return out;
}

Key256 hkdf_key(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                std::span<const std::uint8_t> info) {
    Bytes bytes = hkdf_sha256(ikm, salt, info, 32);
    Key256 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    wipe(bytes);
    return key;
}

bool equal_constant_time(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept {
    if (a.size() != b.size()) {
        return false;  // 长度本身不是秘密
    }
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

void wipe(std::span<std::uint8_t> data) noexcept {
    if (!data.empty()) {
        SecureZeroMemory(data.data(), data.size());
    }
}

AesGcm::AesGcm(std::span<const std::uint8_t, 32> key) {
    BCRYPT_KEY_HANDLE handle = nullptr;
    // 预置的 AES-GCM 句柄（Windows 10 起）：链接模式已经是 GCM，密钥对象的内存由系统分配
    check(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &handle, nullptr, 0, const_cast<PUCHAR>(key.data()),
                                     static_cast<ULONG>(key.size()), 0),
          "创建 AES 密钥");
    handle_ = handle;
}

AesGcm::~AesGcm() {
    if (handle_ != nullptr) {
        BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(handle_));
    }
}

void AesGcm::encrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                     std::span<const std::uint8_t> plain, std::span<std::uint8_t> out,
                     std::span<std::uint8_t, kTagSize> tag) {
    if (out.size() != plain.size()) {
        throw CryptoError("加密的输出缓冲区长度不对");
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info = auth_info(nonce, aad, tag.data());
    std::uint8_t empty_out = 0;
    ULONG written = 0;
    check(BCryptEncrypt(static_cast<BCRYPT_KEY_HANDLE>(handle_), input_ptr(plain), ulong_size(plain.size()), &info,
                        nullptr, 0, out.empty() ? &empty_out : out.data(), ulong_size(out.size()), &written, 0),
          "加密");
}

bool AesGcm::decrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                     std::span<const std::uint8_t> cipher, std::span<const std::uint8_t, kTagSize> tag,
                     std::span<std::uint8_t> out) {
    if (out.size() != cipher.size()) {
        throw CryptoError("解密的输出缓冲区长度不对");
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info = auth_info(nonce, aad, const_cast<PUCHAR>(tag.data()));
    std::uint8_t empty_out = 0;
    ULONG written = 0;
    const NTSTATUS status =
        BCryptDecrypt(static_cast<BCRYPT_KEY_HANDLE>(handle_), input_ptr(cipher), ulong_size(cipher.size()), &info,
                      nullptr, 0, out.empty() ? &empty_out : out.data(), ulong_size(out.size()), &written, 0);
    if (status == kAuthTagMismatch) {
        return false;
    }
    check(status, "解密");
    return true;
}

Bytes seal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
           std::span<const std::uint8_t> plain) {
    Bytes out(kNonceSize + plain.size() + kTagSize);
    const std::span<std::uint8_t> all(out);
    // 随机 nonce：同一把密钥最多加密几次（每个文件的钥匙只包一两次），96 位随机数撞上的概率可以忽略
    random_fill(all.first(kNonceSize));
    AesGcm gcm(key);
    gcm.encrypt(all.first<kNonceSize>(), aad, plain, all.subspan(kNonceSize, plain.size()),
                all.last<kTagSize>());
    return out;
}

std::optional<Bytes> unseal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
                            std::span<const std::uint8_t> sealed) {
    if (sealed.size() < kSealOverhead) {
        return std::nullopt;
    }
    const std::size_t size = sealed.size() - kSealOverhead;
    Bytes plain(size);
    AesGcm gcm(key);
    if (!gcm.decrypt(sealed.first<kNonceSize>(), aad, sealed.subspan(kNonceSize, size), sealed.last<kTagSize>(),
                     plain)) {
        wipe(plain);
        return std::nullopt;
    }
    return plain;
}

}  // namespace mp::crypto
