#include "core/gif_encoder.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace mp {

namespace {

constexpr int kTransparent = 255;   // 调色板最后一格留作透明色：没变化的像素用它
constexpr int kMaxColors = 255;     // 真正的颜色最多 255 种
constexpr int kMinCodeSize = 8;     // 256 色调色板对应的 LZW 最小码长
constexpr int kMaxCode = 4095;      // GIF 的 LZW 码最长 12 位
// 一帧至少显示 2 个百分之一秒：浏览器等播放器会把更短的延时当成 10（0.1 秒），动画反而变慢
constexpr std::int64_t kMinDelayCs = 2;

void put_u16(std::vector<std::uint8_t>& out, int value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

// LZW 码按"低位在前"拼成字节流，再切成最长 255 字节的数据子块（GIF 的格式要求）
class BlockWriter {
public:
    explicit BlockWriter(std::vector<std::uint8_t>& out) : out_(out) {}

    void write(int code, int size) {
        bits_ |= static_cast<std::uint32_t>(code) << bit_count_;
        bit_count_ += size;
        while (bit_count_ >= 8) {
            push(static_cast<std::uint8_t>(bits_ & 0xFF));
            bits_ >>= 8;
            bit_count_ -= 8;
        }
    }

    void finish() {
        if (bit_count_ > 0) {
            push(static_cast<std::uint8_t>(bits_ & 0xFF));
            bits_ = 0;
            bit_count_ = 0;
        }
        flush();
        out_.push_back(0);  // 数据子块结束
    }

private:
    void push(std::uint8_t byte) {
        block_[static_cast<std::size_t>(length_++)] = byte;
        if (length_ == 255) {
            flush();
        }
    }
    void flush() {
        if (length_ > 0) {
            out_.push_back(static_cast<std::uint8_t>(length_));
            out_.insert(out_.end(), block_.begin(), block_.begin() + length_);
            length_ = 0;
        }
    }

    std::vector<std::uint8_t>& out_;
    std::uint32_t bits_ = 0;
    int bit_count_ = 0;
    std::array<std::uint8_t, 255> block_{};
    int length_ = 0;
};

// LZW 字典：键是"前缀码 << 8 | 下一个字节"。用开放寻址的哈希表，清空时只把"代号"加一，
// 不用每次把整张表清零（一帧大图要清空上百次）
class LzwDictionary {
public:
    LzwDictionary() : keys_(kSlots), codes_(kSlots), stamps_(kSlots, 0) {}

    void reset() {
        if (++stamp_ == 0) {  // 代号绕回 0 了：真的清一次
            std::fill(stamps_.begin(), stamps_.end(), 0U);
            stamp_ = 1;
        }
    }
    int find(int prefix, int value) const {
        const std::uint32_t key = static_cast<std::uint32_t>(prefix << 8 | value);
        for (std::uint32_t slot = hash(key); stamps_[slot] == stamp_; slot = (slot + 1) & (kSlots - 1)) {
            if (keys_[slot] == key) {
                return codes_[slot];
            }
        }
        return -1;
    }
    void insert(int prefix, int value, int code) {
        const std::uint32_t key = static_cast<std::uint32_t>(prefix << 8 | value);
        std::uint32_t slot = hash(key);
        while (stamps_[slot] == stamp_) {
            slot = (slot + 1) & (kSlots - 1);
        }
        keys_[slot] = key;
        codes_[slot] = static_cast<std::uint16_t>(code);
        stamps_[slot] = stamp_;
    }

private:
    static constexpr std::uint32_t kSlots = 8192;  // 字典最多 4096 项，表开到两倍，探测很短
    static std::uint32_t hash(std::uint32_t key) { return (key * 2654435761U) >> (32 - 13); }

    std::vector<std::uint32_t> keys_;
    std::vector<std::uint16_t> codes_;
    std::vector<std::uint32_t> stamps_;
    std::uint32_t stamp_ = 1;
};

// 标准 GIF LZW 压缩（码长从 9 位涨到 12 位，满了就发清除码重来）
void lzw_encode(const std::vector<std::uint8_t>& indices, std::vector<std::uint8_t>& out) {
    constexpr int kClear = 1 << kMinCodeSize;
    constexpr int kEnd = kClear + 1;
    out.push_back(kMinCodeSize);
    BlockWriter writer(out);
    LzwDictionary dictionary;
    int code_size = kMinCodeSize + 1;
    int last_code = kEnd;  // 最后分配出去的码
    writer.write(kClear, code_size);
    int current = -1;
    for (const std::uint8_t value : indices) {
        if (current < 0) {
            current = value;
            continue;
        }
        const int extended = dictionary.find(current, value);
        if (extended >= 0) {
            current = extended;
            continue;
        }
        writer.write(current, code_size);
        dictionary.insert(current, value, ++last_code);
        // 刚分配的码已经用到当前码长的上限：后面的码要多一位才写得下
        if (last_code >= (1 << code_size)) {
            ++code_size;
        }
        if (last_code == kMaxCode) {
            writer.write(kClear, code_size);
            dictionary.reset();
            code_size = kMinCodeSize + 1;
            last_code = kEnd;
        }
        current = value;
    }
    if (current >= 0) {
        writer.write(current, code_size);
    }
    // 先发清除码再发结束码：清除后码长回到 9 位，结束码按 9 位写，所有解码器都认
    writer.write(kClear, code_size);
    writer.write(kEnd, kMinCodeSize + 1);
    writer.finish();
}

struct Rgb {
    int r;
    int g;
    int b;
};

Rgb rgb_of(std::uint32_t pixel) {
    return {static_cast<int>((pixel >> 16) & 0xFF), static_cast<int>((pixel >> 8) & 0xFF),
            static_cast<int>(pixel & 0xFF)};
}

// 颜色压到 15 位（每通道 5 位）做直方图：颜色超过 255 种时在这个精度上挑调色板
int key15(std::uint32_t pixel) {
    const Rgb c = rgb_of(pixel);
    return ((c.r >> 3) << 10) | ((c.g >> 3) << 5) | (c.b >> 3);
}

int expand5(int value) { return (value << 3) | (value >> 2); }  // 5 位还原到 8 位：0..31 -> 0..255

// 中位切分：反复把"颜色范围最宽"的盒子在像素数的中位处切成两半，直到 255 个盒子；
// 每个盒子取像素数加权的平均色。entries 是 (15 位颜色, 像素数)，返回调色板和每个 15 位颜色对应的下标
struct Quantized {
    std::vector<Rgb> palette;
    std::vector<std::uint8_t> lookup;  // 15 位颜色 -> 调色板下标
};

Quantized median_cut(std::vector<std::pair<int, std::uint32_t>> entries) {
    struct Box {
        std::size_t begin;
        std::size_t end;
    };
    auto channel = [](int key, int c) { return (key >> (10 - 5 * c)) & 31; };  // c: 0 红 1 绿 2 蓝
    auto widest = [&](const Box& box, int& range) {
        int best_channel = 0;
        range = -1;
        for (int c = 0; c < 3; ++c) {
            int low = 31;
            int high = 0;
            for (std::size_t i = box.begin; i < box.end; ++i) {
                low = std::min(low, channel(entries[i].first, c));
                high = std::max(high, channel(entries[i].first, c));
            }
            if (high - low > range) {
                range = high - low;
                best_channel = c;
            }
        }
        return best_channel;
    };
    std::vector<Box> boxes = {{0, entries.size()}};
    while (static_cast<int>(boxes.size()) < kMaxColors) {
        // 挑颜色范围最宽、还能切的盒子
        std::size_t target = boxes.size();
        int target_range = 0;
        int target_channel = 0;
        for (std::size_t b = 0; b < boxes.size(); ++b) {
            if (boxes[b].end - boxes[b].begin < 2) {
                continue;
            }
            int range = 0;
            const int c = widest(boxes[b], range);
            if (range > target_range) {
                target = b;
                target_range = range;
                target_channel = c;
            }
        }
        if (target == boxes.size()) {
            break;  // 每个盒子都只剩一种颜色了
        }
        Box& box = boxes[target];
        const auto first = entries.begin() + static_cast<std::ptrdiff_t>(box.begin);
        const auto last = entries.begin() + static_cast<std::ptrdiff_t>(box.end);
        std::sort(first, last, [&](const auto& a, const auto& b) {
            return channel(a.first, target_channel) < channel(b.first, target_channel);
        });
        // 按像素数找中位：两半的像素数尽量相等，常用色分到的格子更多
        std::uint64_t total = 0;
        for (auto it = first; it != last; ++it) {
            total += it->second;
        }
        std::uint64_t running = 0;
        std::size_t split = box.begin + 1;
        for (std::size_t i = box.begin; i + 1 < box.end; ++i) {
            running += entries[i].second;
            split = i + 1;
            if (running * 2 >= total) {
                break;
            }
        }
        const Box upper{split, box.end};
        box.end = split;
        boxes.push_back(upper);
    }

    Quantized result;
    result.lookup.assign(1 << 15, 0);
    for (std::size_t b = 0; b < boxes.size(); ++b) {
        std::uint64_t weight = 0;
        std::uint64_t sum[3] = {0, 0, 0};
        for (std::size_t i = boxes[b].begin; i < boxes[b].end; ++i) {
            const auto [key, count] = entries[i];
            weight += count;
            for (int c = 0; c < 3; ++c) {
                sum[c] += static_cast<std::uint64_t>(expand5(channel(key, c))) * count;
            }
            result.lookup[static_cast<std::size_t>(key)] = static_cast<std::uint8_t>(b);
        }
        weight = std::max<std::uint64_t>(weight, 1);
        result.palette.push_back({static_cast<int>(sum[0] / weight), static_cast<int>(sum[1] / weight),
                                  static_cast<int>(sum[2] / weight)});
    }
    return result;
}

}  // namespace

GifEncoder::GifEncoder(int width, int height, Writer write)
    : width_(std::max(1, width)), height_(std::max(1, height)), writer_(std::move(write)) {
    write_header();
}

void GifEncoder::write(std::span<const std::uint8_t> data) {
    writer_(data);
    bytes_ += static_cast<std::int64_t>(data.size());
}

void GifEncoder::write_header() {
    std::vector<std::uint8_t> out = {'G', 'I', 'F', '8', '9', 'a'};
    put_u16(out, width_);
    put_u16(out, height_);
    out.push_back(0x70);  // 没有全局调色板（每帧用自己的），颜色分辨率 8 位
    out.push_back(0);     // 背景色下标
    out.push_back(0);     // 像素宽高比：不指定
    // NETSCAPE2.0 扩展：循环次数 0 = 无限循环
    const std::uint8_t loop[] = {0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
                                 0x03, 0x01, 0x00, 0x00, 0x00};
    out.insert(out.end(), std::begin(loop), std::end(loop));
    write(out);
}

void GifEncoder::add_frame(std::span<const std::uint32_t> pixels, int stride, std::int64_t timestamp_ms) {
    if (finished_) {
        return;
    }
    std::vector<std::uint32_t> frame(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    for (int y = 0; y < height_; ++y) {
        const std::uint32_t* source = pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        std::uint32_t* target = frame.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        for (int x = 0; x < width_; ++x) {
            target[x] = source[x] & 0x00FFFFFFu;  // 最高字节不可靠（截屏不填 alpha），统一清零再比较
        }
    }
    if (has_pending_) {
        if (frame == pending_) {
            return;  // 和上一帧一样：不写新帧，让上一帧多显示一会儿
        }
        flush_pending(timestamp_ms);
    }
    pending_ = std::move(frame);
    has_pending_ = true;
}

void GifEncoder::finish(std::int64_t end_ms) {
    if (finished_) {
        return;
    }
    if (has_pending_) {
        flush_pending(end_ms);
    }
    const std::uint8_t trailer[] = {0x3B};
    write(trailer);
    finished_ = true;
}

void GifEncoder::flush_pending(std::int64_t until_ms) {
    // 按"累计显示到第几个百分之一秒"算每帧时长：每帧单独四舍五入的误差不会越积越多
    const std::int64_t end_cs = std::max(written_cs_ + kMinDelayCs, (until_ms + 5) / 10);
    const int delay = static_cast<int>(std::min<std::int64_t>(end_cs - written_cs_, 65535));
    written_cs_ += delay;
    encode_frame(pending_, delay);
    canvas_ = std::move(pending_);
    pending_.clear();
    has_canvas_ = true;
    has_pending_ = false;
}

void GifEncoder::encode_frame(const std::vector<std::uint32_t>& frame, int delay_cs) {
    // 和播放器上显示着的画面比，只编码变了的矩形区域；第一帧整幅编码
    int left = 0;
    int top = 0;
    int right = width_;
    int bottom = height_;
    if (has_canvas_) {
        left = width_;
        top = height_;
        right = 0;
        bottom = 0;
        for (int y = 0; y < height_; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
            for (int x = 0; x < width_; ++x) {
                if (frame[row + static_cast<std::size_t>(x)] != canvas_[row + static_cast<std::size_t>(x)]) {
                    left = std::min(left, x);
                    right = std::max(right, x + 1);
                    top = std::min(top, y);
                    bottom = std::max(bottom, y + 1);
                }
            }
        }
        if (right <= left) {  // 理论上不会（相同的帧在 add_frame 里就合并了），保险起见编一个透明像素
            left = 0;
            top = 0;
            right = 1;
            bottom = 1;
        }
    }
    const int box_width = right - left;
    const int box_height = bottom - top;
    auto changed = [&](std::size_t index) { return !has_canvas_ || frame[index] != canvas_[index]; };

    // 统计变化像素的颜色：不超过 255 种就原样用（截图、界面录屏多数是这种），否则按 15 位颜色做中位切分
    std::unordered_map<std::uint32_t, std::uint8_t> exact;
    bool too_many = false;
    for (int y = top; y < bottom && !too_many; ++y) {
        for (int x = left; x < right; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                      static_cast<std::size_t>(x);
            if (!changed(index) || exact.contains(frame[index])) {
                continue;
            }
            if (static_cast<int>(exact.size()) == kMaxColors) {
                too_many = true;
                break;
            }
            exact.emplace(frame[index], static_cast<std::uint8_t>(exact.size()));
        }
    }
    std::vector<Rgb> palette;
    Quantized quantized;
    if (!too_many) {
        palette.resize(exact.size());
        for (const auto& [color, index] : exact) {
            palette[index] = rgb_of(color);
        }
    } else {
        std::vector<std::uint32_t> histogram(1 << 15, 0);
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                          static_cast<std::size_t>(x);
                if (changed(index)) {
                    ++histogram[static_cast<std::size_t>(key15(frame[index]))];
                }
            }
        }
        std::vector<std::pair<int, std::uint32_t>> entries;
        for (int key = 0; key < (1 << 15); ++key) {
            if (histogram[static_cast<std::size_t>(key)] > 0) {
                entries.emplace_back(key, histogram[static_cast<std::size_t>(key)]);
            }
        }
        quantized = median_cut(std::move(entries));
        palette = quantized.palette;
    }

    // 每个像素换成调色板下标；没变的像素用透明色
    std::vector<std::uint8_t> indices(static_cast<std::size_t>(box_width) * static_cast<std::size_t>(box_height));
    std::size_t out = 0;
    for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                      static_cast<std::size_t>(x);
            if (!changed(index)) {
                indices[out++] = kTransparent;
            } else if (!too_many) {
                indices[out++] = exact.at(frame[index]);
            } else {
                indices[out++] = quantized.lookup[static_cast<std::size_t>(key15(frame[index]))];
            }
        }
    }

    std::vector<std::uint8_t> block;
    // 图形控制扩展：处置方式 1（下一帧画在这一帧上面，不清掉），带透明色，显示时长
    block.insert(block.end(), {0x21, 0xF9, 0x04, static_cast<std::uint8_t>((1 << 2) | 0x01)});
    put_u16(block, delay_cs);
    block.push_back(static_cast<std::uint8_t>(kTransparent));
    block.push_back(0);
    // 图像描述符：位置、大小，带 256 色的局部调色板
    block.push_back(0x2C);
    put_u16(block, left);
    put_u16(block, top);
    put_u16(block, box_width);
    put_u16(block, box_height);
    block.push_back(0x80 | 0x07);
    for (int i = 0; i < 256; ++i) {
        const Rgb color = i < static_cast<int>(palette.size()) ? palette[static_cast<std::size_t>(i)] : Rgb{0, 0, 0};
        block.push_back(static_cast<std::uint8_t>(color.r));
        block.push_back(static_cast<std::uint8_t>(color.g));
        block.push_back(static_cast<std::uint8_t>(color.b));
    }
    lzw_encode(indices, block);
    write(block);
    ++frames_;
}

}  // namespace mp
