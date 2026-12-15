#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace mp {

// 播放器读数据的另一种来源：不是文件路径或网址，而是程序自己提供字节。
// 现在只有加密文件（.stpenc）用它：边读边解密，明文只在内存里，不落盘。
// 播放器会在打开文件的工作线程、之后的读包线程里先后调用，不会两个线程同时调用。
class ByteSource {
public:
    virtual ~ByteSource() = default;

    // 内容的总字节数（加密文件里明文的长度）
    [[nodiscard]] virtual std::uint64_t size() const = 0;

    // 从 offset 处读最多 buffer.size() 字节，返回实际读到的字节数；offset 到了末尾返回 0。
    // 读不了（文件被删、数据被改过导致解密失败）抛 std::runtime_error，说明是中文
    virtual std::size_t read_at(std::uint64_t offset, std::span<std::uint8_t> buffer) = 0;

    // 真正的内容在网上（如去掉广告后的 m3u8：列表在本机、分片还从网上取）：播放器按网络流缓冲、报"连接失败"
    [[nodiscard]] virtual bool is_network() const { return false; }

protected:
    ByteSource() = default;
    ByteSource(const ByteSource&) = default;
    ByteSource& operator=(const ByteSource&) = default;
};

}  // namespace mp
