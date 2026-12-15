#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace mp {

// GIF 动图编码（GIF89a，无限循环）：一帧一帧地喂 32 位画面，编好的字节通过回调写出去。
// - 每帧单独挑调色板：屏幕画面颜色少（≤ 255 色）时原样保留、不失真；颜色多时用中位切分法挑 255 种
// - 只编码和上一帧不同的矩形区域，没变的像素用透明色，录屏这种大部分不动的画面体积小很多
// - 和上一帧完全一样的帧不单独写，直接延长上一帧的显示时间
class GifEncoder {
public:
    using Writer = std::function<void(std::span<const std::uint8_t>)>;

    // width、height：画面大小（像素）；write：收编码结果的回调（一般写进文件）
    GifEncoder(int width, int height, Writer write);

    // 喂一帧。pixels 每个像素 32 位：0x??RRGGBB（Windows 截屏、Qt 的 ARGB32 都是这个布局，最高字节忽略），
    // stride 是每行的像素数；timestamp_ms 是这一帧截下来的时间（从开始录制算起，毫秒），用来算每帧显示多久
    void add_frame(std::span<const std::uint32_t> pixels, int stride, std::int64_t timestamp_ms);

    // 写出最后一帧和文件尾。end_ms：最后一帧显示到什么时候（一般是停止录制的时间）。之后不能再喂帧
    void finish(std::int64_t end_ms);

    [[nodiscard]] std::int64_t bytes_written() const noexcept { return bytes_; }
    [[nodiscard]] int frames_written() const noexcept { return frames_; }

private:
    void write(std::span<const std::uint8_t> data);
    void write_header();
    void flush_pending(std::int64_t until_ms);
    void encode_frame(const std::vector<std::uint32_t>& frame, int delay_cs);

    int width_;
    int height_;
    Writer writer_;
    std::vector<std::uint32_t> canvas_;   // 播放器此刻显示的画面（最后一次写出的帧），用来找变化区域
    std::vector<std::uint32_t> pending_;  // 暂存的一帧：要等下一帧来了才知道它该显示多久
    bool has_canvas_ = false;
    bool has_pending_ = false;
    std::int64_t written_cs_ = 0;  // 已写出的帧加起来一共显示多少个百分之一秒
    std::int64_t bytes_ = 0;
    int frames_ = 0;
    bool finished_ = false;
};

}  // namespace mp
