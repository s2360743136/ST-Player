#pragma once

#include <functional>
#include <mutex>

namespace mp {

// 单调时钟的当前时间（秒），作为 Clock 的默认时间源
[[nodiscard]] double steady_seconds();

// 播放时钟：记录"某一时刻对应的媒体时间戳"，之后按真实时间流逝外推。
// 音频时钟由音频回调更新，外部时钟在没有音频时驱动视频。
// serial 用来识别 seek 前后的数据：seek 之后旧 serial 的时钟值不再可信。
// 所有方法线程安全（音频回调线程和主线程都会访问）。
class Clock {
public:
    using TimeSource = std::function<double()>;

    explicit Clock(TimeSource now = steady_seconds);

    // 设置当前媒体时间（秒）和它所属的 serial
    void set(double pts, int serial);

    // 当前媒体时间；从未设置或 reset 之后返回 NaN
    [[nodiscard]] double get() const;

    // 只有 serial 与期望一致时才返回时间，否则返回 NaN（seek 后旧时钟作废）
    [[nodiscard]] double get(int expected_serial) const;

    [[nodiscard]] int serial() const;

    // 暂停时冻结在当前值，恢复后从冻结值继续走
    void set_paused(bool paused);
    [[nodiscard]] bool paused() const;

    void reset();

private:
    [[nodiscard]] double get_locked() const;

    mutable std::mutex mutex_;
    TimeSource now_;
    double pts_;                 // 最近一次 set 时的媒体时间
    double last_updated_ = 0.0;  // 最近一次 set 时的真实时间
    int serial_ = -1;
    bool paused_ = false;
};

}  // namespace mp
