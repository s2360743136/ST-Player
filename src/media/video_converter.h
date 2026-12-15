#pragma once

#include "ffmpeg/av.h"

namespace mp {

// 把解码出的画面统一成 YUV420P，渲染端只需要处理一种纹理格式。
// 绝大多数视频本来就是 YUV420P，这时只增加引用计数、不拷贝像素。
class VideoConverter {
public:
    [[nodiscard]] av::FramePtr to_yuv420p(const AVFrame& src);

private:
    av::SwsContextPtr sws_;
};

}  // namespace mp
