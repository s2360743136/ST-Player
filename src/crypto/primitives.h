#pragma once

// 加解密的基本运算：随机数、SHA-256、HMAC、HKDF、AES-256-GCM。
// 全部用 Windows 自带的 CNG（bcrypt.dll）实现：不用另外带 OpenSSL，AES 走 CPU 的硬件指令，解密视频不占多少 CPU。
// 对外只有标准类型，不暴露 Windows 头文件。

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace mp::crypto {

using Bytes = std::vector<std::uint8_t>;
using Key256 = std::array<std::uint8_t, 32>;  // 256 位密钥
using Digest = std::array<std::uint8_t, 32>;  // SHA-256 / HMAC-SHA256 的结果

inline constexpr std::size_t kNonceSize = 12;  // GCM 的 nonce（IV）长度：96 位是标准推荐值
inline constexpr std::size_t kTagSize = 16;    // GCM 的认证标签长度
// seal() 的结果比明文多出的字节：前面的 nonce + 后面的标签
inline constexpr std::size_t kSealOverhead = kNonceSize + kTagSize;

// 系统的加密接口本身出错（极少见，比如系统组件损坏）。数据被改过、密钥不对不算这个，那些用返回值表示
class CryptoError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// 字符串常量当字节用（HKDF 的 info、认证数据这些都是 ASCII 常量）
[[nodiscard]] inline std::span<const std::uint8_t> as_bytes(std::string_view text) noexcept {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

// 密码学安全的随机数（系统的 RNG）
void random_fill(std::span<std::uint8_t> out);
[[nodiscard]] Key256 random_key();

[[nodiscard]] Digest sha256(std::span<const std::uint8_t> data);
[[nodiscard]] Digest hmac_sha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> data);

// ECDSA P-256 + SHA-256 验签（核对更新清单是不是发布者签的）。public_key 是公钥的 X、Y 坐标连在一起（64 字节）；
// signature 是 r、s 连在一起（64 字节，IEEE P1363 格式，.NET 的 ECDsa.SignData 默认给的就是这种）。
// 签名对得上返回 true；签名不对、长度不对、公钥不在曲线上都返回 false
[[nodiscard]] bool verify_ecdsa_p256(std::span<const std::uint8_t> public_key, std::span<const std::uint8_t> data,
                                     std::span<const std::uint8_t> signature);

// HKDF-SHA256（RFC 5869）：从 ikm 派生 length 字节，length 最多 255 × 32。salt 为空时按标准当作 32 个 0
[[nodiscard]] Bytes hkdf_sha256(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                                std::span<const std::uint8_t> info, std::size_t length);
// 派生一把 256 位密钥（最常用的写法）
[[nodiscard]] Key256 hkdf_key(std::span<const std::uint8_t> ikm, std::span<const std::uint8_t> salt,
                              std::span<const std::uint8_t> info);

// 比较两段数据是否相同，耗时和内容无关：比对认证码时用，免得被人按响应时间一位一位猜出来
[[nodiscard]] bool equal_constant_time(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept;
// 抹掉内存里的密钥（编译器不会把这次写入优化掉）
void wipe(std::span<std::uint8_t> data) noexcept;

// AES-256-GCM：一把密钥加解密很多块数据，每块用不同的 nonce。
// 系统的密钥对象建一次反复用（加密文件时每 64 KB 一块，每块都重建一次要慢好几倍）。
// 同一个对象不能在多个线程里同时用
class AesGcm {
public:
    explicit AesGcm(std::span<const std::uint8_t, 32> key);
    ~AesGcm();

    AesGcm(const AesGcm&) = delete;
    AesGcm& operator=(const AesGcm&) = delete;

    // 加密：out 和 plain 一样长（不要用同一块内存），tag 写入 16 字节的认证标签
    void encrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                 std::span<const std::uint8_t> plain, std::span<std::uint8_t> out,
                 std::span<std::uint8_t, kTagSize> tag);

    // 解密并校验：数据或认证数据被改过、密钥不对时返回 false，这时 out 里的内容不能用
    [[nodiscard]] bool decrypt(std::span<const std::uint8_t, kNonceSize> nonce, std::span<const std::uint8_t> aad,
                               std::span<const std::uint8_t> cipher, std::span<const std::uint8_t, kTagSize> tag,
                               std::span<std::uint8_t> out);

private:
    void* handle_ = nullptr;  // BCRYPT_KEY_HANDLE
};

// 加密一小段数据（包文件钥匙、加密文件名）：结果 = 随机 nonce(12) + 密文 + 标签(16)。
// aad 是不加密但要一起认证的数据（比如文件编号）：解密时必须给一样的，防止把 A 文件的钥匙挪给 B 文件用
[[nodiscard]] Bytes seal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
                         std::span<const std::uint8_t> plain);
// seal 的反操作：密钥不对、数据被改过、aad 不一致时返回 nullopt
[[nodiscard]] std::optional<Bytes> unseal(std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t> aad,
                                          std::span<const std::uint8_t> sealed);

}  // namespace mp::crypto
