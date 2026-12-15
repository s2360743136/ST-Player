#include "media/video_converter.h"

#include <stdexcept>

namespace mp {

av::FramePtr VideoConverter::to_yuv420p(const AVFrame& src) {
    av::FramePtr out = av::make_frame();

    // YUVJ420P 只是色彩范围标记不同（全范围），像素排布一样，可以直接用
    if (src.format == AV_PIX_FMT_YUV420P || src.format == AV_PIX_FMT_YUVJ420P) {
        av::check(av_frame_ref(out.get(), &src), "引用视频帧");
        return out;
    }

    // 尺寸或格式没变时 sws_getCachedContext 会复用旧上下文；用双三次 + 精确舍入减少 10-bit/非 420p 转换糊边与色带
    sws_.reset(sws_getCachedContext(sws_.release(), src.width, src.height,
                                    static_cast<AVPixelFormat>(src.format), src.width, src.height,
                                    AV_PIX_FMT_YUV420P, SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr,
                                    nullptr, nullptr));
    if (!sws_) {
        throw std::runtime_error("创建像素格式转换器失败");
    }

    out->format = AV_PIX_FMT_YUV420P;
    out->width = src.width;
    out->height = src.height;
    av::check(av_frame_get_buffer(out.get(), 0), "分配视频帧缓冲");
    sws_scale(sws_.get(), src.data, src.linesize, 0, src.height, out->data, out->linesize);
    av::check(av_frame_copy_props(out.get(), &src), "复制视频帧属性");
    return out;
}

}  // namespace mp
