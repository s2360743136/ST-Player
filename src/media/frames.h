#pragma once

#include <cstddef>
#include <vector>

#include "ffmpeg/av.h"

namespace mp {

// 解码并重采样后的一段音频：F32 交错立体声，采样率见 AudioResampler::output_rate()
struct AudioChunk {
    std::vector<std::byte> samples;
    double pts = 0.0;       // 这段数据第一个采样的媒体时间（秒）
    double duration = 0.0;  // 时长（秒）
    int serial = 0;
};

// 解码后的一帧画面，像素格式保证是 YUV420P，渲染端可直接上传纹理
struct VideoFrame {
    av::FramePtr frame;
    double pts = 0.0;       // 显示时间（秒），无时间戳时为 NaN
    double duration = 0.0;  // 估计的帧时长（秒）
    int serial = 0;
};

}  // namespace mp
