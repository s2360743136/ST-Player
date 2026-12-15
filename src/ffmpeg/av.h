#pragma once

// FFmpeg 是 C 库，统一从这里 include，并提供 RAII 包装和错误处理，
// 其它代码不要直接 include FFmpeg 头文件。

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/aes.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mp::av {

// ---- RAII 删除器：FFmpeg 的释放函数多数要传二级指针，这里统一适配 ----

struct FormatContextDeleter {
    void operator()(AVFormatContext* p) const noexcept { avformat_close_input(&p); }
};
struct CodecContextDeleter {
    void operator()(AVCodecContext* p) const noexcept { avcodec_free_context(&p); }
};
struct FrameDeleter {
    void operator()(AVFrame* p) const noexcept { av_frame_free(&p); }
};
struct PacketDeleter {
    void operator()(AVPacket* p) const noexcept { av_packet_free(&p); }
};
struct SwrContextDeleter {
    void operator()(SwrContext* p) const noexcept { swr_free(&p); }
};
struct SwsContextDeleter {
    void operator()(SwsContext* p) const noexcept { sws_freeContext(p); }
};

using FormatContextPtr = std::unique_ptr<AVFormatContext, FormatContextDeleter>;
using CodecContextPtr = std::unique_ptr<AVCodecContext, CodecContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;
using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;
using SwsContextPtr = std::unique_ptr<SwsContext, SwsContextDeleter>;

// 分配失败抛 std::bad_alloc，调用方不必再判空
[[nodiscard]] FramePtr make_frame();
[[nodiscard]] PacketPtr make_packet();

// FFmpeg 错误码 -> 可读文本（av_err2str 宏用了复合字面量，C++ 里用不了）
[[nodiscard]] std::string error_string(int errnum);

// FFmpeg 调用失败时抛出的异常，保留原始错误码
class Error : public std::runtime_error {
public:
    Error(std::string_view what, int code);
    [[nodiscard]] int code() const noexcept { return code_; }

private:
    int code_;
};

// ret < 0 时抛 Error，what 描述正在做的事，例如 "打开解码器"
inline int check(int ret, std::string_view what) {
    if (ret < 0) {
        throw Error(what, ret);
    }
    return ret;
}

// 时间基换算成秒；AV_NOPTS_VALUE 返回 NaN
[[nodiscard]] double to_seconds(int64_t ts, AVRational time_base);

// 把 FFmpeg 自己的日志接到我们的日志系统
void install_log_callback(bool verbose);

}  // namespace mp::av
