#include "screen_share_engine.h"

#include "lanbridge_ffi.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <optional>
#include <vector>

#include "core/log.h"
#include "recorder/screen_capture.h"

namespace mp::ui {

namespace {

// 检查 Annex-B 比特流开头是否已经包含 SPS NAL 单元（type == 7）
bool annexb_has_sps(const std::uint8_t* data, std::size_t len) {
    for (std::size_t i = 0; i + 4 < len && i < 64; ++i) {
        if (data[i] == 0 && data[i + 1] == 0) {
            std::size_t nal_pos = 0;
            if (data[i + 2] == 1) {
                nal_pos = i + 3;
            } else if (data[i + 2] == 0 && data[i + 3] == 1) {
                nal_pos = i + 4;
            }
            if (nal_pos > 0 && nal_pos < len) {
                const std::uint8_t nal_type = data[nal_pos] & 0x1Fu;
                if (nal_type == 7) {
                    return true;
                }
            }
        }
    }
    return false;
}

// 将 AVCC（avcC）或 Annex-B extradata 统一转换为 Annex-B SPS/PPS 字节序列
std::vector<std::uint8_t> extract_annexb_headers(const std::uint8_t* extra, int extra_size) {
    std::vector<std::uint8_t> out;
    if (extra == nullptr || extra_size < 4) {
        return out;
    }
    // 已是 Annex-B 起始码
    if ((extra[0] == 0 && extra[1] == 0 && extra[2] == 1) ||
        (extra[0] == 0 && extra[1] == 0 && extra[2] == 0 && extra[3] == 1)) {
        out.assign(extra, extra + extra_size);
        return out;
    }
    // AVCDecoderConfigurationRecord (avcC): version == 1
    if (extra[0] == 1 && extra_size >= 7) {
        std::size_t pos = 5;
        const int num_sps = extra[pos++] & 0x1F;
        for (int i = 0; i < num_sps && pos + 2 <= static_cast<std::size_t>(extra_size); ++i) {
            const std::size_t nlen = (static_cast<std::size_t>(extra[pos]) << 8) | extra[pos + 1];
            pos += 2;
            if (pos + nlen > static_cast<std::size_t>(extra_size)) {
                return out;
            }
            out.insert(out.end(), {0, 0, 0, 1});
            out.insert(out.end(), extra + pos, extra + pos + nlen);
            pos += nlen;
        }
        if (pos < static_cast<std::size_t>(extra_size)) {
            const int num_pps = extra[pos++];
            for (int i = 0; i < num_pps && pos + 2 <= static_cast<std::size_t>(extra_size); ++i) {
                const std::size_t nlen = (static_cast<std::size_t>(extra[pos]) << 8) | extra[pos + 1];
                pos += 2;
                if (pos + nlen > static_cast<std::size_t>(extra_size)) {
                    return out;
                }
                out.insert(out.end(), {0, 0, 0, 1});
                out.insert(out.end(), extra + pos, extra + pos + nlen);
                pos += nlen;
            }
        }
    }
    return out;
}

struct OpenedEncoder {
    AVCodecContext* ctx = nullptr;
    std::string wire_codec;
    AVPixelFormat pix_fmt = AV_PIX_FMT_NONE;
    std::vector<std::uint8_t> annexb_headers;

    ~OpenedEncoder() {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

// 按平台优先级打开低延迟编码器（硬件 H.264 优先，其次软件 libx264，最后 MJPEG 保底）
bool open_low_latency_encoder(int width, int height, int fps, int bitrate_kbps, OpenedEncoder& out) {
    struct Candidate {
        const char* ff_name;
        const char* wire_name;
        AVPixelFormat fmt;
    };
#if defined(__APPLE__)
    static constexpr Candidate kCandidates[] = {
        {"h264_videotoolbox", "h264", AV_PIX_FMT_NV12},
        {"libx264", "h264", AV_PIX_FMT_YUV420P},
        {"mjpeg", "mjpeg", AV_PIX_FMT_YUVJ420P},
    };
#elif defined(_WIN32)
    static constexpr Candidate kCandidates[] = {
        {"h264_mf", "h264", AV_PIX_FMT_NV12},
        {"libx264", "h264", AV_PIX_FMT_YUV420P},
        {"mjpeg", "mjpeg", AV_PIX_FMT_YUVJ420P},
    };
#else
    static constexpr Candidate kCandidates[] = {
        {"libx264", "h264", AV_PIX_FMT_YUV420P},
        {"mjpeg", "mjpeg", AV_PIX_FMT_YUVJ420P},
    };
#endif

    for (const Candidate& cand : kCandidates) {
        const AVCodec* codec = avcodec_find_encoder_by_name(cand.ff_name);
        if (codec == nullptr) {
            continue;
        }
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        if (ctx == nullptr) {
            continue;
        }
        ctx->width = width;
        ctx->height = height;
        ctx->pix_fmt = cand.fmt;
        ctx->time_base = AVRational{1, std::max(1, fps)};
        ctx->framerate = AVRational{std::max(1, fps), 1};
        ctx->bit_rate = static_cast<int64_t>(bitrate_kbps) * 1000LL;
        ctx->rc_max_rate = ctx->bit_rate * 3 / 2;
        ctx->rc_buffer_size = static_cast<int>(ctx->bit_rate);
        ctx->gop_size = std::max(15, fps * 2);
        ctx->max_b_frames = 0;
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->flags &= ~AV_CODEC_FLAG_GLOBAL_HEADER;  // 输出 Annex-B，关键帧自带 SPS/PPS

        AVDictionary* opts = nullptr;
        if (std::strcmp(cand.ff_name, "h264_videotoolbox") == 0) {
            av_dict_set(&opts, "realtime", "1", 0);
            av_dict_set(&opts, "allow_frame_reordering", "0", 0);
            av_dict_set(&opts, "prio_speed", "1", 0);
        } else if (std::strcmp(cand.ff_name, "h264_mf") == 0) {
            av_dict_set(&opts, "scenario", "display_remoting", 0);
            av_dict_set(&opts, "rate_control", "cbr", 0);
            av_dict_set(&opts, "quality", "70", 0);
        } else if (std::strcmp(cand.ff_name, "libx264") == 0) {
            av_dict_set(&opts, "preset", "ultrafast", 0);
            av_dict_set(&opts, "tune", "zerolatency", 0);
            av_dict_set(&opts, "x264-params", "repeat-headers=1:bframes=0", 0);
        } else if (std::strcmp(cand.ff_name, "mjpeg") == 0) {
            ctx->flags |= AV_CODEC_FLAG_QSCALE;
            ctx->global_quality = 5 * FF_QP2LAMBDA;
        }

        const int ret = avcodec_open2(ctx, codec, &opts);
        av_dict_free(&opts);
        if (ret == 0) {
            out.ctx = ctx;
            out.wire_codec = cand.wire_name;
            out.pix_fmt = cand.fmt;
            out.annexb_headers = extract_annexb_headers(ctx->extradata, ctx->extradata_size);
            log_info("共享屏幕推流编码器已启动：{} ({}x{} @ {}fps, {}kbps)", cand.ff_name, width, height, fps,
                     bitrate_kbps);
            return true;
        }
        avcodec_free_context(&ctx);
    }
    return false;
}

}  // namespace

ScreenShareSender::ScreenShareSender() = default;

ScreenShareSender::~ScreenShareSender() { stop(); }

void ScreenShareSender::start(int fps, int max_width, int bitrate_kbps) {
    stop();
    const int clamped_fps = std::clamp(fps, 5, 60);
    const int clamped_w = std::clamp(max_width, 640, 3840);
    const int clamped_br = std::clamp(bitrate_kbps, 500, 30000);
    stop_requested_.store(false, std::memory_order_release);
    force_keyframe_.store(true, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&ScreenShareSender::worker_loop, this, clamped_fps, clamped_w, clamped_br);
}

void ScreenShareSender::stop() {
    stop_requested_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
}

void ScreenShareSender::request_keyframe() { force_keyframe_.store(true, std::memory_order_release); }

void ScreenShareSender::worker_loop(int fps, int max_width, int bitrate_kbps) {
    auto finish_guard = [this] { running_.store(false, std::memory_order_release); };
    try {
        // 抓取主屏并包含鼠标指针，方便远程看屏时清晰看到远端光标位置
        auto capture = std::make_unique<mp::ScreenCapture>("", std::nullopt, true);
        const int src_w = capture->width();
        const int src_h = capture->height();
        if (src_w < 2 || src_h < 2) {
            if (on_error_) {
                on_error_(QStringLiteral("获取本机屏幕分辨率失败"));
            }
            finish_guard();
            return;
        }

        int out_w = src_w;
        int out_h = src_h;
        if (out_w > max_width) {
            out_h = static_cast<int>((static_cast<double>(src_h) * max_width) / src_w);
            out_w = max_width;
        }
        out_w = std::max(2, out_w & ~1);
        out_h = std::max(2, out_h & ~1);

        OpenedEncoder enc;
        if (!open_low_latency_encoder(out_w, out_h, fps, bitrate_kbps, enc)) {
            log_warn("无法打开共享屏幕视频编码器（h264_mf/h264_videotoolbox/libx264/mjpeg 均不可用）");
            if (on_error_) {
                on_error_(QStringLiteral("无法初始化视频编码器"));
            }
            finish_guard();
            return;
        }

        SwsContext* sws = sws_getContext(src_w, src_h, AV_PIX_FMT_BGRA, out_w, out_h, enc.pix_fmt,
                                         SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        AVFrame* frame = av_frame_alloc();
        AVPacket* pkt = av_packet_alloc();
        if (sws == nullptr || frame == nullptr || pkt == nullptr) {
            if (sws != nullptr) sws_freeContext(sws);
            if (frame != nullptr) av_frame_free(&frame);
            if (pkt != nullptr) av_packet_free(&pkt);
            finish_guard();
            return;
        }
        frame->format = enc.pix_fmt;
        frame->width = out_w;
        frame->height = out_h;
        if (av_frame_get_buffer(frame, 32) < 0) {
            sws_freeContext(sws);
            av_frame_free(&frame);
            av_packet_free(&pkt);
            finish_guard();
            return;
        }

        std::vector<std::uint8_t> bgra(static_cast<std::size_t>(src_w) * static_cast<std::size_t>(src_h) * 4);
        std::vector<std::uint8_t> merged_keyframe;
        const auto frame_interval = std::chrono::microseconds(1'000'000 / std::max(1, fps));
        const auto start_tp = std::chrono::steady_clock::now();
        int64_t pts = 0;

        while (!stop_requested_.load(std::memory_order_acquire)) {
            const auto tick_begin = std::chrono::steady_clock::now();

            capture->grab(bgra.data());
            if (av_frame_make_writable(frame) < 0) {
                break;
            }
            const std::uint8_t* src_slices[1] = {bgra.data()};
            const int src_strides[1] = {src_w * 4};
            sws_scale(sws, src_slices, src_strides, 0, src_h, frame->data, frame->linesize);

            frame->pts = pts++;
            if (force_keyframe_.exchange(false, std::memory_order_acq_rel)) {
                frame->pict_type = AV_PICTURE_TYPE_I;
                frame->flags |= AV_FRAME_FLAG_KEY;
            } else {
                frame->pict_type = AV_PICTURE_TYPE_NONE;
                frame->flags &= ~AV_FRAME_FLAG_KEY;
            }

            if (avcodec_send_frame(enc.ctx, frame) >= 0) {
                while (avcodec_receive_packet(enc.ctx, pkt) == 0) {
                    const bool is_key =
                        (pkt->flags & AV_PKT_FLAG_KEY) != 0 || enc.wire_codec == "mjpeg";
                    const auto ts_ms = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start_tp)
                            .count());

                    const std::uint8_t* send_ptr = pkt->data;
                    std::uint32_t send_len = static_cast<std::uint32_t>(pkt->size);
                    if (is_key && enc.wire_codec == "h264" && !enc.annexb_headers.empty() &&
                        !annexb_has_sps(pkt->data, static_cast<std::size_t>(pkt->size))) {
                        merged_keyframe.clear();
                        merged_keyframe.reserve(enc.annexb_headers.size() + static_cast<std::size_t>(pkt->size));
                        merged_keyframe.insert(merged_keyframe.end(), enc.annexb_headers.begin(),
                                               enc.annexb_headers.end());
                        merged_keyframe.insert(merged_keyframe.end(), pkt->data, pkt->data + pkt->size);
                        send_ptr = merged_keyframe.data();
                        send_len = static_cast<std::uint32_t>(merged_keyframe.size());
                    }

                    lb_send_screen_frame(out_w, out_h, enc.wire_codec.c_str(), is_key ? 1 : 0, ts_ms, send_ptr,
                                         send_len);
                    av_packet_unref(pkt);
                }
            }

            const auto elapsed = std::chrono::steady_clock::now() - tick_begin;
            if (elapsed < frame_interval) {
                const auto remain = frame_interval - elapsed;
                // 分段短睡以便收到 Stop 时在 5ms 内响应退出
                const auto deadline = std::chrono::steady_clock::now() + remain;
                while (!stop_requested_.load(std::memory_order_acquire) &&
                       std::chrono::steady_clock::now() < deadline) {
                    const auto left = deadline - std::chrono::steady_clock::now();
                    std::this_thread::sleep_for(
                        std::min<std::chrono::microseconds>(
                            std::chrono::duration_cast<std::chrono::microseconds>(left),
                            std::chrono::microseconds(5000)));
                }
            }
        }

        sws_freeContext(sws);
        av_frame_free(&frame);
        av_packet_free(&pkt);
    } catch (const std::exception& e) {
        log_warn("共享屏幕推流异常：{}", e.what());
        if (on_error_) {
            on_error_(QString::fromUtf8(e.what()));
        }
    }
    finish_guard();
    log_info("共享屏幕推流已停止");
}

// ============================================================================
// 解码端（观看方）
// ============================================================================

struct ScreenShareDecoder::Impl {
    std::string current_codec;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    SwsContext* sws = nullptr;
    int sws_w = 0;
    int sws_h = 0;
    AVPixelFormat sws_fmt = AV_PIX_FMT_NONE;

    ~Impl() { reset(); }

    void reset() {
        if (sws != nullptr) {
            sws_freeContext(sws);
            sws = nullptr;
        }
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
        current_codec.clear();
        sws_w = 0;
        sws_h = 0;
        sws_fmt = AV_PIX_FMT_NONE;
    }

    bool ensure_open(const std::string& codec_name) {
        if (ctx != nullptr && current_codec == codec_name) {
            return true;
        }
        reset();
        const AVCodecID id = (codec_name == "mjpeg") ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_H264;
        const AVCodec* codec = avcodec_find_decoder(id);
        if (codec == nullptr) {
            return false;
        }
        ctx = avcodec_alloc_context3(codec);
        frame = av_frame_alloc();
        pkt = av_packet_alloc();
        if (ctx == nullptr || frame == nullptr || pkt == nullptr) {
            reset();
            return false;
        }
        // 单线程 + LOW_DELAY 零帧缓冲输出，彻底消除多线程帧重排导致的 2~4 帧延迟
        ctx->thread_count = 1;
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            reset();
            return false;
        }
        current_codec = codec_name;
        return true;
    }
};

ScreenShareDecoder::ScreenShareDecoder() : impl_(std::make_unique<Impl>()) {}

ScreenShareDecoder::~ScreenShareDecoder() = default;

void ScreenShareDecoder::reset() { impl_->reset(); }

bool ScreenShareDecoder::decode(const std::string& codec_name, const std::uint8_t* data, std::uint32_t len,
                                QImage& out_image) {
    if (data == nullptr || len == 0 || !impl_->ensure_open(codec_name)) {
        return false;
    }
    av_packet_unref(impl_->pkt);
    if (av_new_packet(impl_->pkt, static_cast<int>(len)) < 0) {
        return false;
    }
    std::memcpy(impl_->pkt->data, data, len);

    if (avcodec_send_packet(impl_->ctx, impl_->pkt) < 0) {
        return false;
    }

    bool got_frame = false;
    while (avcodec_receive_frame(impl_->ctx, impl_->frame) == 0) {
        const int w = impl_->frame->width;
        const int h = impl_->frame->height;
        const auto fmt = static_cast<AVPixelFormat>(impl_->frame->format);
        if (w <= 0 || h <= 0) {
            continue;
        }
        if (impl_->sws == nullptr || impl_->sws_w != w || impl_->sws_h != h || impl_->sws_fmt != fmt) {
            if (impl_->sws != nullptr) {
                sws_freeContext(impl_->sws);
            }
            impl_->sws = sws_getContext(w, h, fmt, w, h, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
            impl_->sws_w = w;
            impl_->sws_h = h;
            impl_->sws_fmt = fmt;
        }
        if (impl_->sws == nullptr) {
            continue;
        }
        QImage img(w, h, QImage::Format_RGB32);
        if (img.isNull()) {
            continue;
        }
        std::uint8_t* dst_slices[1] = {img.bits()};
        const int dst_strides[1] = {static_cast<int>(img.bytesPerLine())};
        sws_scale(impl_->sws, impl_->frame->data, impl_->frame->linesize, 0, h, dst_slices, dst_strides);
        out_image = std::move(img);
        got_frame = true;
    }
    return got_frame;
}

}  // namespace mp::ui
