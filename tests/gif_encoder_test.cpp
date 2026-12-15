#include "core/gif_encoder.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <vector>

namespace mp {
namespace {

// ---------------------------------------------------------------------------
// 测试用的极简 GIF 解码器：按 GIF89a 规范解析，把每一帧合成到画布上，用来逐像素核对编码结果
// ---------------------------------------------------------------------------

struct DecodedFrame {
    std::vector<std::uint32_t> pixels;  // 合成后的整幅画面，0x00RRGGBB
    int delay_cs = 0;
};

struct Decoded {
    int width = 0;
    int height = 0;
    bool loops = false;  // 有 NETSCAPE2.0 循环扩展
    std::vector<DecodedFrame> frames;
};

int u16(const std::vector<std::uint8_t>& data, std::size_t at) { return data[at] | (data[at + 1] << 8); }

std::vector<std::uint8_t> lzw_decode(const std::vector<std::uint8_t>& stream, int min_code_size) {
    const int clear = 1 << min_code_size;
    const int end = clear + 1;
    std::vector<std::vector<std::uint8_t>> table;
    auto reset = [&] {
        table.clear();
        for (int i = 0; i < clear + 2; ++i) {
            table.push_back({static_cast<std::uint8_t>(i)});
        }
    };
    reset();
    int code_size = min_code_size + 1;
    std::size_t bit = 0;
    int previous = -1;
    std::vector<std::uint8_t> out;
    while (bit + static_cast<std::size_t>(code_size) <= stream.size() * 8) {
        int code = 0;
        for (int i = 0; i < code_size; ++i, ++bit) {
            code |= ((stream[bit / 8] >> (bit % 8)) & 1) << i;
        }
        if (code == clear) {
            reset();
            code_size = min_code_size + 1;
            previous = -1;
            continue;
        }
        if (code == end) {
            break;
        }
        std::vector<std::uint8_t> entry;
        if (code < static_cast<int>(table.size())) {
            entry = table[static_cast<std::size_t>(code)];
        } else if (code == static_cast<int>(table.size()) && previous >= 0) {
            entry = table[static_cast<std::size_t>(previous)];
            entry.push_back(entry.front());
        } else {
            ADD_FAILURE() << "非法的 LZW 码 " << code;
            return out;
        }
        out.insert(out.end(), entry.begin(), entry.end());
        if (previous >= 0 && table.size() < 4096) {
            std::vector<std::uint8_t> added = table[static_cast<std::size_t>(previous)];
            added.push_back(entry.front());
            table.push_back(added);
            if (table.size() == (std::size_t{1} << code_size) && code_size < 12) {
                ++code_size;
            }
        }
        previous = code;
    }
    return out;
}

Decoded decode(const std::vector<std::uint8_t>& data) {
    Decoded gif;
    EXPECT_EQ(std::string(data.begin(), data.begin() + 6), "GIF89a");
    gif.width = u16(data, 6);
    gif.height = u16(data, 8);
    std::vector<std::uint32_t> canvas(static_cast<std::size_t>(gif.width * gif.height), 0);
    std::size_t at = 13;  // 没有全局调色板
    int delay = 0;
    int transparent = -1;
    while (at < data.size()) {
        const std::uint8_t kind = data[at++];
        if (kind == 0x3B) {
            break;
        }
        if (kind == 0x21) {
            const std::uint8_t label = data[at++];
            if (label == 0xF9) {
                transparent = (data[at + 1] & 1) != 0 ? data[at + 4] : -1;
                delay = u16(data, at + 2);
            } else if (label == 0xFF) {
                gif.loops = std::string(data.begin() + static_cast<std::ptrdiff_t>(at + 1),
                                        data.begin() + static_cast<std::ptrdiff_t>(at + 12)) == "NETSCAPE2.0";
            }
            while (data[at] != 0) {  // 跳过子块
                at += data[at] + 1u;
            }
            ++at;
            continue;
        }
        EXPECT_EQ(kind, 0x2C) << "未知的块";
        const int left = u16(data, at);
        const int top = u16(data, at + 2);
        const int width = u16(data, at + 4);
        const int height = u16(data, at + 6);
        const std::uint8_t packed = data[at + 8];
        at += 9;
        std::vector<std::uint32_t> palette;
        if ((packed & 0x80) != 0) {
            const int count = 1 << ((packed & 7) + 1);
            for (int i = 0; i < count; ++i, at += 3) {
                palette.push_back((static_cast<std::uint32_t>(data[at]) << 16) |
                                  (static_cast<std::uint32_t>(data[at + 1]) << 8) | data[at + 2]);
            }
        }
        const int min_code_size = data[at++];
        std::vector<std::uint8_t> stream;
        while (data[at] != 0) {
            stream.insert(stream.end(), data.begin() + static_cast<std::ptrdiff_t>(at + 1),
                          data.begin() + static_cast<std::ptrdiff_t>(at + 1 + data[at]));
            at += data[at] + 1u;
        }
        ++at;
        const std::vector<std::uint8_t> indices = lzw_decode(stream, min_code_size);
        EXPECT_EQ(indices.size(), static_cast<std::size_t>(width * height));
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const std::uint8_t index = indices[static_cast<std::size_t>(y * width + x)];
                if (index != transparent) {
                    canvas[static_cast<std::size_t>((top + y) * gif.width + left + x)] = palette[index];
                }
            }
        }
        gif.frames.push_back({canvas, delay});
    }
    return gif;
}

// ---------------------------------------------------------------------------

struct Recorder {
    std::vector<std::uint8_t> bytes;
    GifEncoder::Writer writer() {
        return [this](std::span<const std::uint8_t> data) { bytes.insert(bytes.end(), data.begin(), data.end()); };
    }
};

// 造一帧：width x height，用 color(x, y) 填色（0x00RRGGBB）
template <typename F>
std::vector<std::uint32_t> make_frame(int width, int height, F color) {
    std::vector<std::uint32_t> frame(static_cast<std::size_t>(width * height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            frame[static_cast<std::size_t>(y * width + x)] = color(x, y);
        }
    }
    return frame;
}

TEST(GifEncoderTest, FewColorsRoundTripExactly) {
    constexpr int kWidth = 40;
    constexpr int kHeight = 30;
    // 三帧界面截图式的画面：底色 + 一个移动的色块，总共只有几种颜色，应当逐像素原样还原
    std::vector<std::vector<std::uint32_t>> frames;
    for (int f = 0; f < 3; ++f) {
        frames.push_back(make_frame(kWidth, kHeight, [f](int x, int y) -> std::uint32_t {
            if (x >= 5 + f * 8 && x < 15 + f * 8 && y >= 10 && y < 20) {
                return 0xFF3344;
            }
            return (x + y) % 2 == 0 ? 0x202020 : 0x30A0F0;
        }));
    }
    Recorder out;
    GifEncoder encoder(kWidth, kHeight, out.writer());
    // 时间戳：0、100、250 毫秒，停在 400 毫秒 -> 每帧显示 10、15、15 个百分之一秒
    encoder.add_frame(frames[0], kWidth, 0);
    encoder.add_frame(frames[1], kWidth, 100);
    encoder.add_frame(frames[2], kWidth, 250);
    encoder.finish(400);

    const Decoded gif = decode(out.bytes);
    EXPECT_EQ(gif.width, kWidth);
    EXPECT_EQ(gif.height, kHeight);
    EXPECT_TRUE(gif.loops);
    ASSERT_EQ(gif.frames.size(), 3u);
    EXPECT_EQ(encoder.frames_written(), 3);
    const int delays[] = {10, 15, 15};
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(gif.frames[i].pixels, frames[i]) << "第 " << i << " 帧";
        EXPECT_EQ(gif.frames[i].delay_cs, delays[i]);
    }
    EXPECT_EQ(encoder.bytes_written(), static_cast<std::int64_t>(out.bytes.size()));
}

TEST(GifEncoderTest, IdenticalFramesAreMerged) {
    constexpr int kSize = 16;
    const auto gray = make_frame(kSize, kSize, [](int, int) -> std::uint32_t { return 0x808080; });
    const auto white = make_frame(kSize, kSize, [](int, int) -> std::uint32_t { return 0xFFFFFF; });
    Recorder out;
    GifEncoder encoder(kSize, kSize, out.writer());
    // 0~300 毫秒都是灰的（四帧一样），300 毫秒变白，到 500 毫秒结束：应当只有两帧，30 和 20 个百分之一秒
    encoder.add_frame(gray, kSize, 0);
    encoder.add_frame(gray, kSize, 100);
    encoder.add_frame(gray, kSize, 200);
    encoder.add_frame(white, kSize, 300);
    encoder.finish(500);
    const Decoded gif = decode(out.bytes);
    ASSERT_EQ(gif.frames.size(), 2u);
    EXPECT_EQ(gif.frames[0].delay_cs, 30);
    EXPECT_EQ(gif.frames[1].delay_cs, 20);
    EXPECT_EQ(gif.frames[1].pixels, white);
}

TEST(GifEncoderTest, ManyColorsAreQuantizedClosely) {
    constexpr int kSize = 64;
    // 64x64 的渐变有 4096 种颜色，超过 255：量化后每个通道误差应当不大（15 位精度 + 中位切分）
    const auto gradient = make_frame(kSize, kSize, [](int x, int y) -> std::uint32_t {
        return (static_cast<std::uint32_t>(x * 4) << 16) | (static_cast<std::uint32_t>(y * 4) << 8) | 0x80u;
    });
    Recorder out;
    GifEncoder encoder(kSize, kSize, out.writer());
    encoder.add_frame(gradient, kSize, 0);
    encoder.finish(100);
    const Decoded gif = decode(out.bytes);
    ASSERT_EQ(gif.frames.size(), 1u);
    int worst = 0;
    for (std::size_t i = 0; i < gradient.size(); ++i) {
        for (int shift = 0; shift < 24; shift += 8) {
            const int expected = static_cast<int>((gradient[i] >> shift) & 0xFF);
            const int actual = static_cast<int>((gif.frames[0].pixels[i] >> shift) & 0xFF);
            worst = std::max(worst, std::abs(expected - actual));
        }
    }
    // 4096 种颜色挤进 255 格，平均每格 16 种，最坏误差在 30 以内（实测约 20）
    EXPECT_LE(worst, 30);
}

TEST(GifEncoderTest, LongDataCrossesDictionaryResets) {
    // 256x256 的随机噪声：LZW 字典会满好几次（每满 4096 项清一次），检查清空后的码长切换没出错
    constexpr int kSize = 256;
    std::uint32_t seed = 12345;
    const auto noise = make_frame(kSize, kSize, [&seed](int, int) -> std::uint32_t {
        seed = seed * 1103515245u + 12345u;
        return ((seed >> 16) % 200u) * 0x010101u;  // 200 种灰：不超过 255 色，应当原样还原
    });
    Recorder out;
    GifEncoder encoder(kSize, kSize, out.writer());
    encoder.add_frame(noise, kSize, 0);
    encoder.finish(100);
    const Decoded gif = decode(out.bytes);
    ASSERT_EQ(gif.frames.size(), 1u);
    EXPECT_EQ(gif.frames[0].pixels, noise);
}

TEST(GifEncoderTest, IgnoresAlphaByte) {
    // 截屏得到的最高字节可能是 0 也可能是 FF，不应当被当成"画面变了"
    constexpr int kSize = 8;
    const auto opaque = make_frame(kSize, kSize, [](int, int) -> std::uint32_t { return 0xFF112233; });
    const auto zero = make_frame(kSize, kSize, [](int, int) -> std::uint32_t { return 0x00112233; });
    Recorder out;
    GifEncoder encoder(kSize, kSize, out.writer());
    encoder.add_frame(opaque, kSize, 0);
    encoder.add_frame(zero, kSize, 100);
    encoder.finish(200);
    EXPECT_EQ(encoder.frames_written(), 1);
}

}  // namespace
}  // namespace mp
