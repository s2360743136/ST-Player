// macOS 端加密原语实现（基于 OpenSSL 3 libcrypto），与 Windows CNG 版保持字节级行为一致

#include "crypto/primitives.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace mp::crypto {

namespace {

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};
struct EvpPkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX* p) const noexcept { EVP_PKEY_CTX_free(p); }
};
struct EvpMdCtxDeleter {
    void operator()(EVP_MD_CTX* p) const noexcept { EVP_MD_CTX_free(p); }
};
struct EcdsaSigDeleter {
    void operator()(ECDSA_SIG* p) const noexcept { ECDSA_SIG_free(p); }
};
struct OsslParamBldDeleter {
    void operator()(OSSL_PARAM_BLD* p) const noexcept { OSSL_PARAM_BLD_free(p); }
};
struct OsslParamDeleter {
    void operator()(OSSL_PARAM* p) const noexcept { OSSL_PARAM_free(p); }
};

}  // namespace

void random_fill(std::span<std::uint8_t> out) {
    if (out.empty()) {
        return;
    }
    if (RAND_bytes(out.data(), static_cast<int>(out.size())) != 1) {
        throw CryptoError("OpenSSL 随机数生成失败");
    }
}

Key256 random_key() {
    Key256 key{};
    random_fill(key);
    return key;
}

Digest sha256(std::span<const std::uint8_t> data) {
    Digest out{};
    SHA256(data.data(), data.size(), out.data());
    return out;
}

Digest hmac_sha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> data) {
    Digest out{};
    unsigned int out_len = 0;
    if (HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data.data(), data.size(), out.data(),
             &out_len) == nullptr ||
        out_len != out.size()) {
        throw CryptoError("HMAC-SHA256 计算失败");
    }
    return out;
}

bool verify_ecdsa_p256(std::span<const std::uint8_t> public_key, std::span<const std::uint8_t> data,
                       std::span<const std::uint8_t> signature) {
    if (public_key.size() != 64 || signature.size() != 64) {
        return false;
    }

    // 拼接未压缩 SEC1 公钥：0x04 || X(32) || Y(32)
    std::array<std::uint8_t, 65> uncompressed{};
    uncompressed[0] = 0x04;
    std::memcpy(uncompressed.data() + 1, public_key.data(), 64);

    std::unique_ptr<OSSL_PARAM_BLD, OsslParamBldDeleter> bld(OSSL_PARAM_BLD_new());
    if (!bld) {
        return false;
    }
    if (OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) != 1 ||
        OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, uncompressed.data(),
                                         uncompressed.size()) != 1) {
        return false;
    }
    std::unique_ptr<OSSL_PARAM, OsslParamDeleter> params(OSSL_PARAM_BLD_to_param(bld.get()));
    if (!params) {
        return false;
    }

    std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter> pctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
    if (!pctx || EVP_PKEY_fromdata_init(pctx.get()) <= 0) {
        return false;
    }
    EVP_PKEY* raw_key = nullptr;
    if (EVP_PKEY_fromdata(pctx.get(), &raw_key, EVP_PKEY_PUBLIC_KEY, params.get()) <= 0 || raw_key == nullptr) {
        return false;
    }
    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(raw_key);

    // 校验公钥在合法曲线上
    std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter> chk(EVP_PKEY_CTX_new_from_pkey(nullptr, pkey.get(), nullptr));
    if (!chk || EVP_PKEY_public_check(chk.get()) != 1) {
        return false;
    }

    // IEEE P1363 (r||s) 转 DER 编码供 OpenSSL EVP_DigestVerify 使用
    std::unique_ptr<ECDSA_SIG, EcdsaSigDeleter> sig(ECDSA_SIG_new());
    if (!sig) {
        return false;
    }
    BIGNUM* r = BN_bin2bn(signature.data(), 32, nullptr);
    BIGNUM* s = BN_bin2bn(signature.data() + 32, 32, nullptr);
    if (r == nullptr || s == nullptr || ECDSA_SIG_set0(sig.get(), r, s) != 1) {
        BN_free(r);
        BN_free(s);
        return false;
    }
    const int der_len = i2d_ECDSA_SIG(sig.get(), nullptr);
    if (der_len <= 0) {
        return false;
    }
    std::vector<std::uint8_t> der(static_cast<std::size_t>(der_len));
    unsigned char* p = der.data();
    i2d_ECDSA_SIG(sig.get(), &p);

    std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> mctx(EVP_MD_CTX_new());
    if (!mctx) {
        return false;
    }
    if (EVP_DigestVerifyInit(mctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1) {
        return false;
    }
    return EVP_DigestVerify(mctx.get(), der.data(), der.size(), data.data(), data.size()) == 1;
}

Bytes hkdf_sha256(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                  std::span<const std::uint8_t> info, std::size_t length) {
    if (length == 0) {
        return {};
    }
    if (length > 255 * 32) {
        throw CryptoError("HKDF 派生长度超过 RFC 5869 上限");
    }

    std::array<std::uint8_t, 32> zero_salt{};
    const auto actual_salt = salt.empty() ? std::span<const std::uint8_t>(zero_salt) : salt;
    const Digest prk = hmac_sha256(actual_salt, ikm);

    Bytes out;
    out.reserve(length);
    Digest prev{};
    std::size_t block_idx = 1;
    while (out.size() < length) {
        std::vector<std::uint8_t> msg;
        if (block_idx > 1) {
            msg.insert(msg.end(), prev.begin(), prev.end());
        }
        msg.insert(msg.end(), info.begin(), info.end());
        msg.push_back(static_cast<std::uint8_t>(block_idx));
        prev = hmac_sha256(prk, msg);
        const std::size_t take = std::min(prev.size(), length - out.size());
        out.insert(out.end(), prev.begin(), prev.begin() + static_cast<std::ptrdiff_t>(take));
        ++block_idx;
    }
    return out;
}

Key256 hkdf_key(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                std::span<const std::uint8_t> info) {
    const Bytes derived = hkdf_sha256(ikm, salt, info, 32);
    Key256 key{};
    std::memcpy(key.data(), derived.data(), 32);
    return key;
}

bool equal_constant_time(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    if (a.empty()) {
        return true;
    }
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

void wipe(std::span<std::uint8_t> data) noexcept {
    if (!data.empty()) {
        OPENSSL_cleanse(data.data(), data.size());
    }
}

struct AesGcmState {
    Key256 key{};
    EVP_CIPHER_CTX* ctx = nullptr;

    explicit AesGcmState(std::span<const std::uint8_t, 32> k) {
        std::memcpy(key.data(), k.data(), 32);
        ctx = EVP_CIPHER_CTX_new();
        if (ctx == nullptr) {
            throw CryptoError("分配 EVP_CIPHER_CTX 失败");
        }
    }
    ~AesGcmState() {
        OPENSSL_cleanse(key.data(), key.size());
        if (ctx != nullptr) {
            EVP_CIPHER_CTX_free(ctx);
        }
    }
};

AesGcm::AesGcm(std::span<const std::uint8_t, 32> key) : handle_(new AesGcmState(key)) {}

AesGcm::~AesGcm() { delete static_cast<AesGcmState*>(handle_); }

void AesGcm::encrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                     std::span<const std::uint8_t> plain, std::span<std::uint8_t> out,
                     std::span<std::uint8_t, kTagSize> tag) {
    if (out.size() < plain.size()) {
        throw CryptoError("AES-GCM 加密输出缓冲区不足");
    }
    auto* st = static_cast<AesGcmState*>(handle_);
    if (EVP_EncryptInit_ex(st->ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(st->ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kNonceSize), nullptr) != 1 ||
        EVP_EncryptInit_ex(st->ctx, nullptr, nullptr, st->key.data(), nonce.data()) != 1) {
        throw CryptoError("AES-GCM 初始化失败");
    }
    int len = 0;
    if (!aad.empty() && EVP_EncryptUpdate(st->ctx, nullptr, &len, aad.data(), static_cast<int>(aad.size())) != 1) {
        throw CryptoError("AES-GCM 写入 AAD 失败");
    }
    if (!plain.empty() &&
        EVP_EncryptUpdate(st->ctx, out.data(), &len, plain.data(), static_cast<int>(plain.size())) != 1) {
        throw CryptoError("AES-GCM 加密失败");
    }
    int final_len = 0;
    if (EVP_EncryptFinal_ex(st->ctx, out.data() + len, &final_len) != 1 ||
        EVP_CIPHER_CTX_ctrl(st->ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(kTagSize), tag.data()) != 1) {
        throw CryptoError("AES-GCM 生成认证标签失败");
    }
}

bool AesGcm::decrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                     std::span<const std::uint8_t> cipher, std::span<const std::uint8_t, kTagSize> tag,
                     std::span<std::uint8_t> out) {
    if (out.size() < cipher.size()) {
        return false;
    }
    auto* st = static_cast<AesGcmState*>(handle_);
    if (EVP_DecryptInit_ex(st->ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(st->ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kNonceSize), nullptr) != 1 ||
        EVP_DecryptInit_ex(st->ctx, nullptr, nullptr, st->key.data(), nonce.data()) != 1) {
        return false;
    }
    int len = 0;
    if (!aad.empty() && EVP_DecryptUpdate(st->ctx, nullptr, &len, aad.data(), static_cast<int>(aad.size())) != 1) {
        return false;
    }
    if (!cipher.empty() &&
        EVP_DecryptUpdate(st->ctx, out.data(), &len, cipher.data(), static_cast<int>(cipher.size())) != 1) {
        return false;
    }
    std::array<std::uint8_t, kTagSize> tag_copy{};
    std::memcpy(tag_copy.data(), tag.data(), kTagSize);
    if (EVP_CIPHER_CTX_ctrl(st->ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(kTagSize), tag_copy.data()) != 1) {
        return false;
    }
    int final_len = 0;
    return EVP_DecryptFinal_ex(st->ctx, out.data() + len, &final_len) == 1;
}

Bytes seal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
           std::span<const std::uint8_t> plain) {
    Bytes out(kNonceSize + plain.size() + kTagSize);
    std::span<std::uint8_t, kNonceSize> nonce(out.data(), kNonceSize);
    random_fill(nonce);

    AesGcm gcm(key);
    gcm.encrypt(nonce, aad, plain, std::span<std::uint8_t>(out.data() + kNonceSize, plain.size()),
                std::span<std::uint8_t, kTagSize>(out.data() + kNonceSize + plain.size(), kTagSize));
    return out;
}

std::optional<Bytes> unseal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
                            std::span<const std::uint8_t> sealed) {
    if (sealed.size() < kSealOverhead) {
        return std::nullopt;
    }
    const std::size_t cipher_len = sealed.size() - kSealOverhead;
    Bytes plain(cipher_len);
    AesGcm gcm(key);
    const bool ok = gcm.decrypt(std::span<const std::uint8_t, kNonceSize>(sealed.data(), kNonceSize), aad,
                                sealed.subspan(kNonceSize, cipher_len),
                                std::span<const std::uint8_t, kTagSize>(sealed.data() + kNonceSize + cipher_len, kTagSize),
                                plain);
    if (!ok) {
        return std::nullopt;
    }
    return plain;
}

}  // namespace mp::crypto
