#include "media/decoder.h"

#include <algorithm>
#include <exception>
#include <format>
#include <stdexcept>
#include <thread>
#include <utility>

#include "core/log.h"

namespace mp {

Decoder::Decoder(const AVStream& stream) {
    const AVCodecParameters* par = stream.codecpar;
    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    if (codec == nullptr) {
        throw std::runtime_error(
            std::format("找不到 {} 的解码器（vcpkg 里的 FFmpeg 可能没开对应功能）",
                        avcodec_get_name(par->codec_id)));
    }

    ctx_.reset(avcodec_alloc_context3(codec));
    if (!ctx_) {
        throw std::bad_alloc();
    }
    av::check(avcodec_parameters_to_context(ctx_.get(), par), "复制解码参数");
    // 告诉解码器包的时间基，best_effort_timestamp 才能算对
    ctx_->pkt_timebase = stream.time_base;
    // 视频软解上限 4 线程：既足以流畅解 1080p/4K，又避免在 16/24 核机器上开十几个解码线程和参考帧池占用大量内存；
    // 音频解码单线程足够
    if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
        const unsigned hw = std::thread::hardware_concurrency();
        ctx_->thread_count = hw > 0 ? static_cast<int>(std::min<unsigned>(hw, 4U)) : 4;
    } else {
        ctx_->thread_count = 1;
    }
    av::check(avcodec_open2(ctx_.get(), codec, nullptr), "打开解码器");
}

Decoder::~Decoder() { join(); }

void Decoder::start(PacketQueue& packets, FrameSink sink, std::string name) {
    name_ = std::move(name);
    thread_ = std::thread([this, &packets, sink = std::move(sink)] {
        try {
            run(packets, sink);
        } catch (const std::exception& e) {
            log_error("{}解码线程异常退出：{}", name_, e.what());
            failed_ = true;
        }
    });
}

void Decoder::join() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Decoder::run(PacketQueue& packets, const FrameSink& sink) {
    av::FramePtr frame = av::make_frame();
    int serial = -1;        // 当前正在解码的数据属于哪一次 seek
    bool draining = false;  // 已经送了"流结束"，正在等解码器吐完最后几帧

    // 这个 serial 的数据全部解完；flush 后解码器又能接收新包（循环播放/封面图要用）
    auto finish = [&] {
        finished_serial_ = serial;
        avcodec_flush_buffers(ctx_.get());
        draining = false;
    };

    while (true) {
        // 1. 先把解码器里能拿的帧都拿完（一个包可能解出多帧，也可能一帧都没有）
        if (serial >= 0) {
            while (true) {
                const int ret = avcodec_receive_frame(ctx_.get(), frame.get());
                if (ret == AVERROR_EOF) {
                    finish();
                    break;
                }
                if (ret < 0 && draining) {
                    // 冲刷阶段出错（或解码器异常地还要数据）：后面不会再有包了，
                    // 必须当作"解完"，否则播放器会一直等这一路结束
                    if (ret != AVERROR(EAGAIN)) {
                        log_warn("{}解码器冲刷出错：{}", name_, av::error_string(ret));
                    }
                    finish();
                    break;
                }
                if (ret == AVERROR(EAGAIN)) {
                    break;  // 需要更多数据
                }
                if (ret < 0) {
                    log_warn("{}解码出错：{}", name_, av::error_string(ret));
                    break;
                }
                const bool keep_going = sink(*frame, serial);
                av_frame_unref(frame.get());
                if (!keep_going) {
                    return;
                }
            }
        }

        // 2. 再取下一个包
        std::optional<PacketItem> item = packets.get();
        if (!item) {
            return;  // 队列被 abort，播放器在退出
        }
        if (item->serial != serial) {
            // seek 过了：丢掉解码器里残留的旧数据（参考帧等）
            avcodec_flush_buffers(ctx_.get());
            serial = item->serial;
            finished_serial_ = -1;
            draining = false;
        }

        // 空包 = 流结束，送 nullptr 让解码器进入冲刷模式
        const bool end_of_stream = !item->packet;
        const int ret = avcodec_send_packet(ctx_.get(), item->packet.get());
        if (end_of_stream) {
            draining = true;
            if (ret < 0 && ret != AVERROR_EOF) {
                log_warn("{}解码器进入冲刷模式失败：{}", name_, av::error_string(ret));
                finish();
            }
        } else if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
            // 单个坏包不致命，跳过即可（常见于损坏文件或从中间开始的流）
            log_debug("{}送包失败：{}", name_, av::error_string(ret));
        }
    }
}

}  // namespace mp
