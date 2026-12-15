#pragma once

#include <cstdint>
#include <vector>

namespace mp {

// 按时间轴存放一路音频（交错 float），用于把多路实时采集的声音对齐后混音。
//
// 时间轴的单位是"采样帧序号"：录制开始那一刻是 0，采样率 48000 时第 1 秒是 48000。
// 采集线程按每个数据包自带的时间戳算出序号写进来，混音线程按序号取出叠加。
//
// 为什么需要它：系统声音的回环录制在电脑没有声音时根本不给数据，麦克风也可能偶尔断档；
// 如果只是把收到的数据首尾相接，声音会越录越靠前、和画面对不上。按时间戳落位，空档自然就是静音。
// 不是线程安全的，调用方自己加锁。
class AudioTimeline {
public:
    // channels：每帧的声道数；jitter_tolerance：时间戳抖动容差（帧数），
    // 和已有数据末尾相差不超过它就直接接在末尾，避免因为时间戳的微小误差插入静音或丢数据
    AudioTimeline(int channels, std::int64_t jitter_tolerance);

    // 写入从 index 开始的 frames 帧：
    //   - 和末尾相差在容差内：接在末尾
    //   - 比末尾晚太多：中间补静音再写
    //   - 比末尾早（重叠）或早于已混过的位置：重叠部分丢弃
    void write(std::int64_t index, const float* data, std::int64_t frames);

    // 把 [from, from + frames) 的数据叠加到 out（out 里已有其它路的声音），没有数据的部分当作静音
    void mix_into(std::int64_t from, std::int64_t frames, float* out) const;

    // 丢掉 index 之前的数据（已经混过了）；之后写到 index 之前的数据会被丢弃
    void discard_before(std::int64_t index);

    [[nodiscard]] std::int64_t begin() const noexcept { return begin_; }  // 还保存着的第一帧序号
    [[nodiscard]] std::int64_t end() const noexcept { return end_; }      // 已写入数据的末尾序号
    [[nodiscard]] int channels() const noexcept { return channels_; }

private:
    int channels_;
    std::int64_t tolerance_;
    std::int64_t begin_ = 0;
    std::int64_t end_ = 0;
    std::vector<float> samples_;  // [begin_, end_) 的数据，交错存放
};

}  // namespace mp
