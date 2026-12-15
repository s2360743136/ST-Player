#include "ffmpeg/av.h"

#include <array>
#include <cstdarg>
#include <cstdio>
#include <format>
#include <limits>
#include <new>

#include "core/log.h"

namespace mp::av {

FramePtr make_frame() {
    FramePtr frame(av_frame_alloc());
    if (!frame) {
        throw std::bad_alloc();
    }
    return frame;
}

PacketPtr make_packet() {
    PacketPtr packet(av_packet_alloc());
    if (!packet) {
        throw std::bad_alloc();
    }
    return packet;
}

std::string error_string(int errnum) {
    std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
    if (av_strerror(errnum, buffer.data(), buffer.size()) < 0) {
        return std::format("未知错误 {}", errnum);
    }
    return buffer.data();
}

Error::Error(std::string_view what, int code)
    : std::runtime_error(std::format("{}失败：{}", what, error_string(code))), code_(code) {}

double to_seconds(int64_t ts, AVRational time_base) {
    if (ts == AV_NOPTS_VALUE) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return static_cast<double>(ts) * av_q2d(time_base);
}

namespace {

void log_callback(void* avcl, int level, const char* fmt, va_list args) {
    if (level > av_log_get_level()) {
        return;
    }
    // 交给 FFmpeg 自己拼前缀（如 "[h264 @ 0x...]"），print_prefix 跨调用保持状态
    static thread_local int print_prefix = 1;
    std::array<char, 1024> line{};
    av_log_format_line2(avcl, level, fmt, args, line.data(), static_cast<int>(line.size()),
                        &print_prefix);

    std::string_view text(line.data());
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    if (text.empty()) {
        return;
    }

    LogLevel mapped = LogLevel::Debug;
    if (level <= AV_LOG_ERROR) {
        mapped = LogLevel::Error;
    } else if (level <= AV_LOG_WARNING) {
        mapped = LogLevel::Warn;
    } else if (level <= AV_LOG_INFO) {
        mapped = LogLevel::Info;
    }
    if (log_enabled(mapped)) {
        log_message(mapped, std::format("[ffmpeg] {}", text));
    }
}

}  // namespace

void install_log_callback(bool verbose) {
    // 默认只看 FFmpeg 的错误；损坏文件的大量 warning 不刷屏
    av_log_set_level(verbose ? AV_LOG_INFO : AV_LOG_ERROR);
    av_log_set_callback(&log_callback);
}

}  // namespace mp::av
