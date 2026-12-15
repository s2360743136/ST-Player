#pragma once

#include <array>
#include <cstdint>

namespace mp {

// 一帧 YUV420P 画面的只读视图。界面层通过它拿像素，不需要 include FFmpeg 头文件。
// 指针只在 VideoOutput::present_frame() 调用期间有效，要保留就自己拷贝。
struct YuvFrameView {
    std::array<const std::uint8_t*, 3> planes{};  // Y、U、V 三个平面
    std::array<int, 3> strides{};                  // 每行字节数（可能大于宽度）
    int width = 0;                                 // 亮度平面尺寸；色度平面为 (w+1)/2 x (h+1)/2
    int height = 0;
    double display_aspect = 0.0;                   // 显示宽高比，已考虑非方形像素
    bool bt709 = false;                            // 色彩矩阵：true 为 BT.709（高清），false 为 BT.601（标清）
    bool full_range = false;                       // true 为 0~255 全范围（JPEG），false 为 16~235 有限范围
};

// 画面输出端：由界面层实现（如 Qt 的 OpenGL 控件），在主线程被 PlaybackSession 调用
class VideoOutput {
public:
    virtual ~VideoOutput() = default;

    // 显示一帧新画面
    virtual void present_frame(const YuvFrameView& frame) = 0;

    // 清空画面（换文件、关闭文件时）
    virtual void clear_frame() = 0;
};

}  // namespace mp
