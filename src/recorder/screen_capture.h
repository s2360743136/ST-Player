#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "recorder/recorder.h"

namespace mp {

// 用 DXGI 桌面复制（Desktop Duplication）抓一块显示器的画面。
// 比 GDI 截屏快得多（画面由显卡直接给出），也能抓到视频、游戏等硬件加速的内容。
// 不是线程安全的：同一时间只能有一个线程调用它（录制时只在抓屏线程里用）。
class ScreenCapture {
public:
    // device_name 为空表示主屏；region 为空表示整个屏幕。失败抛 std::runtime_error
    ScreenCapture(const std::string& device_name, const std::optional<CaptureRegion>& region, bool draw_cursor);
    ~ScreenCapture();

    ScreenCapture(const ScreenCapture&) = delete;
    ScreenCapture& operator=(const ScreenCapture&) = delete;

    // 输出画面尺寸（已对齐成偶数，H.264 要求宽高是偶数）
    [[nodiscard]] int width() const;
    [[nodiscard]] int height() const;

    // 抓一帧到 out：BGRA，紧凑排列（每行 width*4 字节），out 至少 width*height*4 字节。
    // 桌面没有变化时给出上一帧的内容，所以总能拿到完整画面。
    void grab(std::uint8_t* out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 枚举显示器（list_screens 的实现也在 screen_capture.cpp）
std::vector<ScreenInfo> enumerate_screens();

}  // namespace mp
