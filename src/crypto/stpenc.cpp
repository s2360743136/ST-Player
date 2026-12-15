#include "crypto/stpenc.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace mp::crypto {

namespace {

constexpr std::array<std::uint8_t, 7> kMagic = {'S', 'T', 'P', 'E', 'N', 'C', 0};
constexpr std::size_t kFixedPrefix = 12;                // 标记(7) + 版本(1) + 文件头长度(4)
constexpr std::uint32_t kMaxHeaderSize = 16 * 1024;     // 文件头实际只有几百字节，超过这个数一定是坏了
constexpr std::uint32_t kMinChunkSize = 4 * 1024;
constexpr std::uint32_t kMaxChunkSize = 16 * 1024 * 1024;
constexpr std::size_t kMaxFileIdSize = 64;
constexpr std::uint64_t kMaxPlainSize = std::uint64_t{1} << 56;  // 64 PB：再大算文件大小时会溢出
constexpr std::uint64_t kMaxReadAllSize = std::uint64_t{1} << 30;  // 一次读进内存最多 1 GB（看图用，图片远小于它）

// HKDF 的用途标签：同一把文件钥匙派生出互不相干的内容密钥、元数据密钥
constexpr std::string_view kContentInfo = "st-player/v1/content";
constexpr std::string_view kMetaInfo = "st-player/v1/meta";

const std::string kNotEncrypted = "不是 ST-Player 加密文件";
const std::string kCorruptHeader = "加密文件的文件头损坏了";
const std::string kIncomplete = "加密文件不完整（可能没下载完或没拷贝完）";

Key256 derive(const Key256& file_key, std::string_view info) { return hkdf_key(file_key, {}, as_bytes(info)); }

// 第 index 块的 nonce：块号（8 字节小端）+ 4 个 0。每个文件的钥匙都是随机的，块号在文件内不重复，nonce 就不会重复
std::array<std::uint8_t, kNonceSize> chunk_nonce(std::uint64_t index) {
    std::array<std::uint8_t, kNonceSize> nonce{};
    for (std::size_t i = 0; i < 8; ++i) {
        nonce[i] = static_cast<std::uint8_t>(index >> (8 * i));
    }
    return nonce;
}

// 元数据密钥只加密一次，nonce 用全 0
constexpr std::array<std::uint8_t, kNonceSize> kMetaNonce{};

void put_u16(Bytes& out, std::uint16_t value) {
    for (int i = 0; i < 2; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}
void put_u32(Bytes& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}
void put_u64(Bytes& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

// 按顺序读小端整数和字节串；越界后 ok() 变成 false，后面读到的都是 0
class Cursor {
public:
    explicit Cursor(std::span<const std::uint8_t> data) : data_(data) {}

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::size_t position() const noexcept { return pos_; }

    std::uint64_t integer(std::size_t size) {
        std::uint64_t value = 0;
        const std::span<const std::uint8_t> bytes = take(size);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            value |= std::uint64_t{bytes[i]} << (8 * i);
        }
        return value;
    }
    std::span<const std::uint8_t> take(std::size_t size) {
        if (!ok_ || size > data_.size() - pos_) {
            ok_ = false;
            return {};
        }
        const std::span<const std::uint8_t> bytes = data_.subspan(pos_, size);
        pos_ += size;
        return bytes;
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

bool valid_file_id(std::string_view id) {
    return !id.empty() && id.size() <= kMaxFileIdSize && std::ranges::all_of(id, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    });
}

bool valid_chunk_size(std::uint32_t size) { return size >= kMinChunkSize && size <= kMaxChunkSize; }

std::filesystem::path part_path(const std::filesystem::path& output) {
    std::filesystem::path temp = output;
    temp += L".part";
    return temp;
}

void remove_quietly(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 写完临时文件后改成正式的名字（已有同名文件就替换掉）
void commit(std::ofstream& out, const std::filesystem::path& temp, const std::filesystem::path& output) {
    out.flush();
    const bool written = static_cast<bool>(out);
    out.close();
    if (!written || out.fail()) {
        throw std::runtime_error("写文件失败（磁盘满了？）");
    }
    std::error_code ec;
    std::filesystem::rename(temp, output, ec);
    if (ec) {
        throw std::runtime_error("文件写好了，但改不了名字（同名文件可能正被别的程序占用）");
    }
}

// 从打开的文件里读文件头，并核对文件大小
std::expected<StpencHeader, std::string> read_header(std::ifstream& file, const std::filesystem::path& path) {
    Bytes bytes(kFixedPrefix);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
    if (bytes.size() == kFixedPrefix) {
        const std::uint32_t size = static_cast<std::uint32_t>(Cursor(std::span(bytes).subspan(8)).integer(4));
        if (size > kFixedPrefix && size <= kMaxHeaderSize && std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) {
            bytes.resize(size);
            file.read(reinterpret_cast<char*>(bytes.data() + kFixedPrefix),
                      static_cast<std::streamsize>(size - kFixedPrefix));
            bytes.resize(kFixedPrefix + static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
        }
    }
    auto header = parse_stpenc_header(bytes);
    if (!header) {
        return header;
    }
    std::error_code ec;
    const std::uint64_t actual = std::filesystem::file_size(path, ec);
    if (ec) {
        return std::unexpected(std::string("读不了加密文件的大小"));
    }
    if (actual < header->file_size()) {
        return std::unexpected(kIncomplete);
    }
    if (actual > header->file_size()) {
        return std::unexpected(std::string("加密文件已损坏（比应有的大小多出了一截）"));
    }
    return header;
}

// 拼出整个文件头（含加密的元数据）
Bytes build_header(const EncryptOptions& options, std::uint64_t plain_size) {
    Bytes header(kMagic.begin(), kMagic.end());
    header.push_back(kStpencVersion);
    put_u32(header, 0);  // 文件头总长度，最后回填
    header.push_back(static_cast<std::uint8_t>(options.file_id.size()));
    header.insert(header.end(), options.file_id.begin(), options.file_id.end());
    header.push_back(static_cast<std::uint8_t>(options.owner_wrapped_key.size()));
    header.insert(header.end(), options.owner_wrapped_key.begin(), options.owner_wrapped_key.end());
    put_u32(header, options.chunk_size);
    put_u64(header, plain_size);
    const std::size_t sealed_size = options.meta.size() + kTagSize;
    put_u16(header, static_cast<std::uint16_t>(sealed_size));

    const std::size_t aad_size = header.size();
    const auto total = static_cast<std::uint32_t>(aad_size + sealed_size);
    for (std::size_t i = 0; i < 4; ++i) {
        header[8 + i] = static_cast<std::uint8_t>(total >> (8 * i));
    }
    header.resize(total);
    // 元数据的认证数据是它前面的整个文件头：文件编号、钥匙、长度这些只要改一个字节，元数据就解不开
    Key256 meta_key = derive(options.file_key, kMetaInfo);
    AesGcm gcm(meta_key);
    wipe(meta_key);
    const std::span<std::uint8_t> all(header);
    gcm.encrypt(kMetaNonce, all.first(aad_size), options.meta, all.subspan(aad_size, options.meta.size()),
                all.last<kTagSize>());
    return header;
}

}  // namespace

std::uint64_t StpencHeader::chunk_count() const noexcept {
    return chunk_size == 0 ? 0 : (plain_size + chunk_size - 1) / chunk_size;
}

std::uint64_t StpencHeader::file_size() const noexcept {
    return header_size + plain_size + chunk_count() * kTagSize;
}

std::expected<StpencHeader, std::string> parse_stpenc_header(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < kMagic.size() + 1 || !std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) {
        return std::unexpected(kNotEncrypted);
    }
    const std::uint8_t version = bytes[kMagic.size()];
    if (version > kStpencVersion) {
        return std::unexpected(std::string("这个加密文件是新版 ST-Player 生成的，请先升级 ST-Player"));
    }
    if (version != kStpencVersion || bytes.size() < kFixedPrefix) {
        return std::unexpected(version != kStpencVersion ? kCorruptHeader : kIncomplete);
    }

    StpencHeader header;
    Cursor prefix(bytes.subspan(8, 4));
    header.header_size = static_cast<std::uint32_t>(prefix.integer(4));
    if (header.header_size <= kFixedPrefix || header.header_size > kMaxHeaderSize) {
        return std::unexpected(kCorruptHeader);
    }
    if (header.header_size > bytes.size()) {
        return std::unexpected(kIncomplete);
    }

    const std::span<const std::uint8_t> raw = bytes.first(header.header_size);
    Cursor cursor(raw.subspan(kFixedPrefix));
    const std::span<const std::uint8_t> id = cursor.take(static_cast<std::size_t>(cursor.integer(1)));
    const std::span<const std::uint8_t> wrapped = cursor.take(static_cast<std::size_t>(cursor.integer(1)));
    header.chunk_size = static_cast<std::uint32_t>(cursor.integer(4));
    header.plain_size = cursor.integer(8);
    const std::span<const std::uint8_t> sealed = cursor.take(static_cast<std::size_t>(cursor.integer(2)));
    header.file_id.assign(id.begin(), id.end());
    // 各段的长度加起来必须正好是文件头长度，一个字节都不能多
    if (!cursor.ok() || kFixedPrefix + cursor.position() != header.header_size || !valid_file_id(header.file_id) ||
        !valid_chunk_size(header.chunk_size) || header.plain_size > kMaxPlainSize || sealed.size() < kTagSize) {
        return std::unexpected(kCorruptHeader);
    }
    header.owner_wrapped_key.assign(wrapped.begin(), wrapped.end());
    header.sealed_meta.assign(sealed.begin(), sealed.end());
    header.raw.assign(raw.begin(), raw.end());
    header.digest = sha256(raw);
    return header;
}

std::expected<StpencHeader, std::string> read_stpenc_header(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::unexpected(std::string("打不开文件（可能已被删除，或者正被别的程序占用）"));
    }
    return read_header(file, path);
}

TransformResult encrypt_file(const std::filesystem::path& input, const std::filesystem::path& output,
                             const EncryptOptions& options, const ProgressCallback& progress) {
    if (!valid_file_id(options.file_id) || options.owner_wrapped_key.size() > 255 ||
        options.meta.size() > kMaxStpencMetaSize || !valid_chunk_size(options.chunk_size)) {
        throw std::invalid_argument("加密参数不对");  // 调用方的错，不是用户的
    }
    std::error_code ec;
    const std::uint64_t plain_size = std::filesystem::file_size(input, ec);
    if (ec) {
        throw std::runtime_error("读不了要加密的文件");
    }
    if (plain_size > kMaxPlainSize) {
        throw std::runtime_error("文件太大了");
    }
    std::ifstream in(input, std::ios::binary);
    if (!in) {
        throw std::runtime_error("打不开要加密的文件（可能正被别的程序占用）");
    }
    const std::filesystem::path temp = part_path(output);
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("没法在目标文件夹里写文件（没有权限，或者磁盘满了）");
    }

    try {
        const Bytes header = build_header(options, plain_size);
        const Digest digest = sha256(header);
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));

        Key256 content_key = derive(options.file_key, kContentInfo);
        AesGcm content(content_key);
        wipe(content_key);
        Bytes plain(options.chunk_size);
        Bytes cipher(options.chunk_size + kTagSize);
        std::uint64_t done = 0;
        for (std::uint64_t index = 0; done < plain_size; ++index) {
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(options.chunk_size, plain_size - done));
            in.read(reinterpret_cast<char*>(plain.data()), static_cast<std::streamsize>(length));
            if (in.gcount() != static_cast<std::streamsize>(length)) {
                throw std::runtime_error("要加密的文件在加密过程中变短了（被别的程序改动了？），请稍后再试");
            }
            const std::span<std::uint8_t> block(cipher.data(), length + kTagSize);
            content.encrypt(chunk_nonce(index), digest, std::span(plain).first(length), block.first(length),
                            block.last<kTagSize>());
            out.write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()));
            if (!out) {
                throw std::runtime_error("写加密文件失败（磁盘满了？）");
            }
            done += length;
            if (progress && !progress(done, plain_size)) {
                out.close();
                remove_quietly(temp);
                return TransformResult::Canceled;
            }
        }
        // 文件变长了也不行：多出来的内容没加密进去，结果和用户以为的不一样
        if (in.peek() != std::char_traits<char>::eof()) {
            throw std::runtime_error("要加密的文件在加密过程中变长了（被别的程序改动了？），请稍后再试");
        }
        commit(out, temp, output);
        return TransformResult::Done;
    } catch (...) {
        out.close();
        remove_quietly(temp);
        throw;
    }
}

StpencReader::StpencReader(const std::filesystem::path& path) : file_(path, std::ios::binary) {
    if (!file_) {
        throw std::runtime_error("打不开加密文件（可能已被删除，或者正被别的程序占用）");
    }
    auto header = read_header(file_, path);
    if (!header) {
        throw std::runtime_error(header.error());
    }
    header_ = std::move(*header);
}

StpencReader::~StpencReader() { wipe(cache_); }

std::optional<Bytes> StpencReader::unlock(const Key256& file_key) {
    const std::lock_guard lock(mutex_);
    Key256 meta_key = derive(file_key, kMetaInfo);
    AesGcm meta_gcm(meta_key);
    wipe(meta_key);
    const std::span<const std::uint8_t> sealed(header_.sealed_meta);
    const std::size_t meta_size = sealed.size() - kTagSize;
    const std::span<const std::uint8_t> aad = std::span(header_.raw).first(header_.header_size - sealed.size());
    Bytes meta(meta_size);
    if (!meta_gcm.decrypt(kMetaNonce, aad, sealed.first(meta_size), sealed.last<kTagSize>(), meta)) {
        return std::nullopt;
    }
    Key256 content_key = derive(file_key, kContentInfo);
    content_ = std::make_unique<AesGcm>(content_key);
    wipe(content_key);
    cached_index_ = ~std::uint64_t{0};
    return meta;
}

std::size_t StpencReader::read_at(std::uint64_t offset, std::span<std::uint8_t> buffer) {
    const std::lock_guard lock(mutex_);
    if (!content_) {
        throw std::runtime_error("加密文件还没有解锁");
    }
    std::size_t copied = 0;
    while (copied < buffer.size() && offset < header_.plain_size) {
        const std::uint64_t index = offset / header_.chunk_size;
        const auto within = static_cast<std::size_t>(offset % header_.chunk_size);
        load_chunk(index);
        const std::size_t count = std::min(buffer.size() - copied, cache_.size() - within);
        std::memcpy(buffer.data() + copied, cache_.data() + within, count);
        copied += count;
        offset += count;
    }
    return copied;
}

void StpencReader::load_chunk(std::uint64_t index) {
    if (index == cached_index_) {
        return;
    }
    cached_index_ = ~std::uint64_t{0};  // 中途失败时缓存作废
    const std::uint64_t start = index * header_.chunk_size;
    const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(header_.chunk_size, header_.plain_size - start));
    const std::uint64_t position = header_.header_size + index * (std::uint64_t{header_.chunk_size} + kTagSize);
    cipher_.resize(length + kTagSize);
    cache_.resize(length);
    file_.clear();  // 上次读到末尾留下的状态位要清掉，否则 seekg 不起作用
    file_.seekg(static_cast<std::streamoff>(position));
    file_.read(reinterpret_cast<char*>(cipher_.data()), static_cast<std::streamsize>(cipher_.size()));
    if (file_.gcount() != static_cast<std::streamsize>(cipher_.size())) {
        throw std::runtime_error("读加密文件失败（文件可能被删除或改动了）");
    }
    const std::span<const std::uint8_t> block(cipher_);
    if (!content_->decrypt(chunk_nonce(index), header_.digest, block.first(length), block.last<kTagSize>(), cache_)) {
        throw std::runtime_error(std::format("加密文件已损坏或被改动过（第 {} 块校验不通过）", index + 1));
    }
    cached_index_ = index;
}

Bytes StpencReader::read_all() {
    if (header_.plain_size > kMaxReadAllSize) {
        throw std::runtime_error("文件太大，不能一次读进内存");
    }
    Bytes out(static_cast<std::size_t>(header_.plain_size));
    out.resize(read_at(0, out));
    return out;
}

TransformResult StpencReader::decrypt_to_file(const std::filesystem::path& output, const ProgressCallback& progress) {
    if (!unlocked()) {
        throw std::runtime_error("加密文件还没有解锁");
    }
    const std::filesystem::path temp = part_path(output);
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("没法在目标文件夹里写文件（没有权限，或者磁盘满了）");
    }
    try {
        Bytes buffer(header_.chunk_size);
        std::uint64_t done = 0;
        while (done < header_.plain_size) {
            const std::size_t count = read_at(done, buffer);
            out.write(reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(count));
            if (!out) {
                throw std::runtime_error("写文件失败（磁盘满了？）");
            }
            done += count;
            if (progress && !progress(done, header_.plain_size)) {
                out.close();
                remove_quietly(temp);
                return TransformResult::Canceled;
            }
        }
        commit(out, temp, output);
        return TransformResult::Done;
    } catch (...) {
        out.close();
        remove_quietly(temp);
        throw;
    }
}

}  // namespace mp::crypto
