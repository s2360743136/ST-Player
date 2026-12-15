#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "ffmpeg/av.h"
#include "media/packet_queue.h"

namespace mp {

// 通用解码线程：从 PacketQueue 取包、送进解码器、把解出的帧交给 sink。
// 音频和视频共用这一套，差别只在 sink（重采样 / 转像素格式后入队）。
class Decoder {
public:
    // 收到一帧解码结果。返回 false 表示下游已关闭，解码线程应退出。
    using FrameSink = std::function<bool(AVFrame& frame, int serial)>;

    // 为 stream 打开解码器，失败抛异常
    explicit Decoder(const AVStream& stream);
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    [[nodiscard]] const AVCodecContext& context() const { return *ctx_; }

    void start(PacketQueue& packets, FrameSink sink, std::string name);

    // 等待线程结束。调用前必须先 abort 对应的 PacketQueue 并关闭下游队列，否则会一直等。
    void join();

    // 某个 serial 的数据已经全部解码完（收到流结束标记并吐完了缓存帧）
    [[nodiscard]] bool finished(int serial) const {
        return failed_.load() || finished_serial_.load() == serial;
    }

private:
    void run(PacketQueue& packets, const FrameSink& sink);

    av::CodecContextPtr ctx_;
    std::thread thread_;
    std::string name_;
    std::atomic<int> finished_serial_{-1};
    std::atomic<bool> failed_{false};  // 线程异常退出，视同"已播完"，避免播放器永远等它
};

}  // namespace mp
