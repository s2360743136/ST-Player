#pragma once

// ST-Player 的加密文件格式（.stpenc）。
//
// 文件里每 64 KB 明文是一块，各自用 AES-256-GCM 加密并带认证标签：播放视频时 FFmpeg 跳到哪里，
// 就只读、只解那一块，几 GB 的电影也不用先整个解密，明文只在内存里，不落盘。
//
// 布局（整数都是小端）：
//   0     8   "STPENC" 0x00 版本号(1)
//   8     4   文件头总长度 header_size：数据块从这里开始
//   12    1   文件编号长度 n（1~64），后面 n 字节文件编号（ASCII，服务器分配）
//         1   主人那份钥匙的长度 m，后面 m 字节：文件钥匙用"用户密钥 + 服务端密钥"包过（见 vault_keys.h）
//         4   每块明文的字节数 chunk_size
//         8   明文总长度 plain_size
//         2   加密元数据的长度 k（含 16 字节标签），后面 k 字节：元数据（原文件名等，格式由调用方定）
//             用元数据密钥加密，认证数据是文件头里它前面的所有字节
//   header_size 起：第 i 块 = 密文（chunk_size 字节，最后一块是剩下的）+ 16 字节标签；
//             nonce = i（8 字节小端）+ 4 个 0，认证数据 = 整个文件头的 SHA-256
//
// 内容密钥、元数据密钥都由文件钥匙经 HKDF 派生。文件头的任何改动（包括明文长度）都会让每一块校验失败；
// 块的顺序调换也不行（nonce 里有块号）；截掉一部分则长度对不上，打开时就会发现。

#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>

#include "core/byte_source.h"
#include "crypto/primitives.h"

namespace mp::crypto {

inline constexpr std::uint8_t kStpencVersion = 1;
inline constexpr std::uint32_t kDefaultChunkSize = 64 * 1024;
inline constexpr std::size_t kMaxStpencMetaSize = 4096;  // 元数据（明文）最大长度：只放文件名这类小东西

// 文件头里不用钥匙就能读出的内容
struct StpencHeader {
    std::string file_id;                          // 服务器上的文件编号：凭它去要服务端密钥
    Bytes owner_wrapped_key;                      // 主人那份包过的文件钥匙
    std::uint32_t chunk_size = kDefaultChunkSize;
    std::uint64_t plain_size = 0;
    Bytes sealed_meta;                            // 加密的元数据（密文 + 标签）
    std::uint32_t header_size = 0;
    Digest digest{};                              // 整个文件头的 SHA-256
    Bytes raw;                                    // 整个文件头的原始字节（解元数据时，它前面那段是认证数据）

    [[nodiscard]] std::uint64_t chunk_count() const noexcept;
    // 按文件头算出的整个加密文件应有的大小
    [[nodiscard]] std::uint64_t file_size() const noexcept;
};

// 从文件开头的字节解析文件头（bytes 至少要有 header_size 那么长，多了不要紧）。
// 不是加密文件、版本太新、文件头损坏时返回能给用户看的原因
[[nodiscard]] std::expected<StpencHeader, std::string> parse_stpenc_header(std::span<const std::uint8_t> bytes);
// 读文件的文件头，同时核对文件大小（没下载完、没拷贝完的文件在这一步就能发现）
[[nodiscard]] std::expected<StpencHeader, std::string> read_stpenc_header(const std::filesystem::path& path);

// 加密一个文件要用的东西
struct EncryptOptions {
    Key256 file_key{};             // 这个文件的钥匙（随机生成，每个文件一把）
    std::string file_id;           // 服务器分配的文件编号
    Bytes owner_wrapped_key;       // 包过的文件钥匙，写进文件头
    Bytes meta;                    // 和内容一起加密保存的元数据（不超过 kMaxStpencMetaSize）
    std::uint32_t chunk_size = kDefaultChunkSize;
};

// 进度回调：已处理的字节数、总字节数；返回 false 表示用户要取消
using ProgressCallback = std::function<bool(std::uint64_t done, std::uint64_t total)>;

enum class TransformResult { Done, Canceled };

// 把 input 加密成 output。先写到旁边的临时文件（output + ".part"），全部写完再改名：
// 中途出错或取消都不会留下半个文件。output 已存在时会被替换（调用方先挑好不重名的名字）。
// 出错抛 std::runtime_error，说明是中文
TransformResult encrypt_file(const std::filesystem::path& input, const std::filesystem::path& output,
                             const EncryptOptions& options, const ProgressCallback& progress = {});

// 随机读取加密文件里的明文。打开时只读文件头，unlock() 用文件钥匙解开元数据之后才能读内容。
// 同一时间只有一个线程在读（播放器先在打开线程、再在读包线程里用），内部仍然加了锁
class StpencReader final : public ByteSource {
public:
    // 打开加密文件并读出文件头：不是加密文件、文件不完整时抛 std::runtime_error
    explicit StpencReader(const std::filesystem::path& path);
    ~StpencReader() override;

    StpencReader(const StpencReader&) = delete;
    StpencReader& operator=(const StpencReader&) = delete;

    [[nodiscard]] const StpencHeader& header() const noexcept { return header_; }

    // 用文件钥匙解开元数据：钥匙不对、文件头被改过时返回 nullopt。成功后才能读内容
    [[nodiscard]] std::optional<Bytes> unlock(const Key256& file_key);
    [[nodiscard]] bool unlocked() const noexcept { return content_ != nullptr; }

    [[nodiscard]] std::uint64_t size() const override { return header_.plain_size; }
    // 读明文；某一块校验不通过（文件被改过、坏了）时抛 std::runtime_error
    std::size_t read_at(std::uint64_t offset, std::span<std::uint8_t> buffer) override;

    // 整个明文读进内存（看图用：图片不大，一次解完再交给解码器）
    [[nodiscard]] Bytes read_all();
    // 解密另存为：写到 output（同样先写临时文件再改名）
    TransformResult decrypt_to_file(const std::filesystem::path& output, const ProgressCallback& progress = {});

private:
    void load_chunk(std::uint64_t index);  // 调用前已加锁

    std::ifstream file_;
    StpencHeader header_;
    std::unique_ptr<AesGcm> content_;  // 内容密钥；unlock 成功前为空
    std::mutex mutex_;
    std::uint64_t cached_index_ = ~std::uint64_t{0};  // cache_ 里是第几块；~0 表示还没有
    Bytes cache_;   // 解密好的当前块（顺序读的时候一块要被读很多次）
    Bytes cipher_;  // 读密文用的缓冲
};

}  // namespace mp::crypto
