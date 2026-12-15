#include "recorder/media_writer.h"

extern "C" {
#include <libavutil/audio_fifo.h>
#include <libavutil/opt.h>
}

#include <atomic>
#include <format>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "core/log.h"
#include "ffmpeg/av.h"

namespace mp {

namespace {

constexpr std::int64_t kAudioBitRate = 192'000;  // AAC / MP3 码率，录人声和音乐都够用
constexpr int kDefaultAudioFrameSize = 1024;     // 编码器不限制帧长时（PCM/FLAC）每次送的采样数

// 输出用的上下文要用 avformat_free_context 释放（av.h 里那个删除器是给输入用的）
struct OutputContextDeleter {
    void operator()(AVFormatContext* p) const noexcept {
        if (p == nullptr) {
            return;
        }
        if (p->pb != nullptr && (p->oformat->flags & AVFMT_NOFILE) == 0) {
            avio_closep(&p->pb);
        }
        avformat_free_context(p);
    }
};
using OutputContextPtr = std::unique_ptr<AVFormatContext, OutputContextDeleter>;

struct AudioFifoDeleter {
    void operator()(AVAudioFifo* p) const noexcept { av_audio_fifo_free(p); }
};

// 编码器支持的像素/采样格式里，挑第一个出现在 preferred 里的
template <typename T>
T pick_format(const AVCodecContext* ctx, const AVCodec* codec, AVCodecConfig config, std::initializer_list<T> preferred,
              T none) {
    const void* list = nullptr;
    int count = 0;
    if (avcodec_get_supported_config(ctx, codec, config, 0, &list, &count) < 0 || list == nullptr) {
        return *preferred.begin();  // 编码器没声明限制
    }
    const auto* formats = static_cast<const T*>(list);
    for (const T candidate : preferred) {
        for (int i = 0; i < count; ++i) {
            if (formats[i] == candidate) {
                return candidate;
            }
        }
    }
    return count > 0 ? formats[0] : none;
}

const AVCodec* audio_encoder(AudioFileFormat format) {
    switch (format) {
        case AudioFileFormat::M4A:
            return avcodec_find_encoder(AV_CODEC_ID_AAC);
        case AudioFileFormat::MP3:
#if defined(_WIN32)
            // FFmpeg 没编 LAME，用 Windows 自带的 Media Foundation MP3 编码器
            return avcodec_find_encoder_by_name("mp3_mf");
#else
            if (const AVCodec* lame = avcodec_find_encoder_by_name("libmp3lame"); lame != nullptr) {
                return lame;
            }
            return avcodec_find_encoder(AV_CODEC_ID_MP3);
#endif
        case AudioFileFormat::WAV:
            return avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
        case AudioFileFormat::FLAC:
            return avcodec_find_encoder(AV_CODEC_ID_FLAC);
    }
    return nullptr;
}

}  // namespace

class MediaWriter::Impl {
public:
    Impl(const std::string& path, const std::optional<VideoEncodeConfig>& video,
         const std::optional<AudioEncodeConfig>& audio) {
        AVFormatContext* raw = nullptr;
        av::check(avformat_alloc_output_context2(&raw, nullptr, nullptr, path.c_str()), "创建输出文件");
        fmt_.reset(raw);

        if (video) {
            open_video(*video);
        }
        if (audio) {
            open_audio(*audio);
        }
        if ((fmt_->oformat->flags & AVFMT_NOFILE) == 0) {
            av::check(avio_open(&fmt_->pb, path.c_str(), AVIO_FLAG_WRITE), "创建输出文件");
        }
        av::check(avformat_write_header(fmt_.get(), nullptr), "写入文件头");
    }

    ~Impl() {
        try {
            finish();
        } catch (const std::exception& e) {
            log_error("关闭录制文件失败：{}", e.what());
        }
    }

    // ---------------------------------------------------------------- 视频
    void open_video(const VideoEncodeConfig& config) {
#if defined(_WIN32)
        // 首选 Windows 自带的 H.264 编码器（LGPL 友好、各种播放器都能放）；
        // Windows N 版等没有媒体组件的系统上打不开，退回 FFmpeg 自带的 MPEG-4
        static constexpr const char* kEncoders[] = {"h264_mf", "mpeg4"};
#elif defined(__APPLE__)
        // macOS 首选 Apple VideoToolbox 硬件 H.264 编码，其次 libx264 / mpeg4
        static constexpr const char* kEncoders[] = {"h264_videotoolbox", "libx264", "mpeg4"};
#else
        static constexpr const char* kEncoders[] = {"libx264", "mpeg4"};
#endif
        for (const char* name : kEncoders) {
            const AVCodec* codec = avcodec_find_encoder_by_name(name);
            if (codec == nullptr) {
                continue;
            }
            try {
                video_ctx_ = create_video_context(codec, config);
                break;
            } catch (const std::exception& e) {
                log_warn("视频编码器 {} 不可用：{}", name, e.what());
            }
        }
        if (!video_ctx_) {
            throw std::runtime_error("没有可用的视频编码器");
        }

        video_stream_ = avformat_new_stream(fmt_.get(), nullptr);
        if (video_stream_ == nullptr) {
            throw std::bad_alloc();
        }
        av::check(avcodec_parameters_from_context(video_stream_->codecpar, video_ctx_.get()), "设置视频流参数");
        video_stream_->time_base = video_ctx_->time_base;
        video_stream_->avg_frame_rate = video_ctx_->framerate;

        video_frame_ = av::make_frame();
        video_frame_->format = video_ctx_->pix_fmt;
        video_frame_->width = video_ctx_->width;
        video_frame_->height = video_ctx_->height;
        av::check(av_frame_get_buffer(video_frame_.get(), 0), "分配视频帧");
        video_packet_ = av::make_packet();
        log_info("视频编码：{} {}x{} {}fps {} kbps", video_ctx_->codec->name, config.width, config.height, config.fps,
                 config.bit_rate / 1000);
    }

    av::CodecContextPtr create_video_context(const AVCodec* codec, const VideoEncodeConfig& config) {
        av::CodecContextPtr ctx(avcodec_alloc_context3(codec));
        if (!ctx) {
            throw std::bad_alloc();
        }
        ctx->width = config.width;
        ctx->height = config.height;
        ctx->time_base = AVRational{1, config.fps};
        ctx->framerate = AVRational{config.fps, 1};
        ctx->bit_rate = config.bit_rate;
        ctx->gop_size = config.fps * 2;  // 2 秒一个关键帧，拖进度条时定位够快
        ctx->max_b_frames = 0;           // 录屏不需要 B 帧，还能避免时间戳乱序
        ctx->pix_fmt = pick_format<AVPixelFormat>(ctx.get(), codec, AV_CODEC_CONFIG_PIX_FORMAT,
                                                  {AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P}, AV_PIX_FMT_NONE);
        if ((fmt_->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;  // MP4 要求 SPS/PPS 放在文件头
        }
        if (std::string_view(codec->name) == "h264_mf") {
            ctx->profile = AV_PROFILE_H264_HIGH;
            // 非约束可变码率：画面静止时省空间，画面变化大时保清晰
            av_opt_set(ctx->priv_data, "rate_control", "u_vbr", 0);
        }
        av::check(avcodec_open2(ctx.get(), codec, nullptr), "打开视频编码器");
        return ctx;
    }

    void write_video(const std::uint8_t* bgra, int width, int height, std::int64_t pts) {
        av::check(av_frame_make_writable(video_frame_.get()), "准备视频帧");
        sws_.reset(sws_getCachedContext(sws_.release(), width, height, AV_PIX_FMT_BGRA, video_ctx_->width,
                                        video_ctx_->height, video_ctx_->pix_fmt, SWS_BILINEAR, nullptr, nullptr,
                                        nullptr));
        if (!sws_) {
            throw std::runtime_error("创建画面格式转换器失败");
        }
        const std::uint8_t* src[] = {bgra};
        const int src_stride[] = {width * 4};
        sws_scale(sws_.get(), src, src_stride, 0, height, video_frame_->data, video_frame_->linesize);
        video_frame_->pts = pts;
        encode(video_ctx_.get(), video_frame_.get(), video_stream_, video_packet_.get());
    }

    // ---------------------------------------------------------------- 音频
    void open_audio(const AudioEncodeConfig& config) {
        const AVCodec* codec = audio_encoder(config.format);
        if (codec == nullptr) {
            throw std::runtime_error("没有可用的音频编码器（MP3 需要 Windows 的媒体组件，可改用 M4A）");
        }
        audio_ctx_.reset(avcodec_alloc_context3(codec));
        if (!audio_ctx_) {
            throw std::bad_alloc();
        }
        audio_ctx_->sample_rate = config.sample_rate;
        av_channel_layout_default(&audio_ctx_->ch_layout, config.channels);
        audio_ctx_->sample_fmt =
            pick_format<AVSampleFormat>(audio_ctx_.get(), codec, AV_CODEC_CONFIG_SAMPLE_FORMAT,
                                        {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S16}, AV_SAMPLE_FMT_NONE);
        audio_ctx_->time_base = AVRational{1, config.sample_rate};
        if (config.format == AudioFileFormat::M4A || config.format == AudioFileFormat::MP3) {
            audio_ctx_->bit_rate = kAudioBitRate;
        }
        if ((fmt_->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            audio_ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        av::check(avcodec_open2(audio_ctx_.get(), codec, nullptr), "打开音频编码器");

        audio_stream_ = avformat_new_stream(fmt_.get(), nullptr);
        if (audio_stream_ == nullptr) {
            throw std::bad_alloc();
        }
        av::check(avcodec_parameters_from_context(audio_stream_->codecpar, audio_ctx_.get()), "设置音频流参数");
        audio_stream_->time_base = audio_ctx_->time_base;

        // 编码器要求固定帧长（AAC 1024、MP3 1152）时按它切；PCM/FLAC 不限制，用默认值
        const bool variable = (codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) != 0;
        audio_frame_size_ = audio_ctx_->frame_size > 0 && !variable ? audio_ctx_->frame_size : kDefaultAudioFrameSize;
        small_last_frame_ = variable || (codec->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME) != 0;

        // 输入固定是 float 交错立体声、同采样率，只需要转采样格式
        AVChannelLayout in_layout{};
        av_channel_layout_default(&in_layout, config.channels);
        SwrContext* swr = nullptr;
        const int ret = swr_alloc_set_opts2(&swr, &audio_ctx_->ch_layout, audio_ctx_->sample_fmt,
                                            audio_ctx_->sample_rate, &in_layout, AV_SAMPLE_FMT_FLT,
                                            config.sample_rate, 0, nullptr);
        av_channel_layout_uninit(&in_layout);
        swr_.reset(swr);
        av::check(ret, "创建音频格式转换器");
        av::check(swr_init(swr_.get()), "初始化音频格式转换器");

        fifo_.reset(av_audio_fifo_alloc(audio_ctx_->sample_fmt, config.channels, audio_frame_size_ * 4));
        if (!fifo_) {
            throw std::bad_alloc();
        }
        audio_frame_ = av::make_frame();
        audio_packet_ = av::make_packet();
        log_info("音频编码：{} {} Hz {} kbps", codec->name, config.sample_rate, audio_ctx_->bit_rate / 1000);
    }

    void write_audio(const float* samples, int frames) {
        if (frames <= 0) {
            return;
        }
        // 先转成编码器的采样格式放进 FIFO，再按编码器要求的帧长取出编码
        av::FramePtr converted = av::make_frame();
        converted->format = audio_ctx_->sample_fmt;
        converted->nb_samples = frames;
        av::check(av_channel_layout_copy(&converted->ch_layout, &audio_ctx_->ch_layout), "复制声道布局");
        av::check(av_frame_get_buffer(converted.get(), 0), "分配音频帧");
        const std::uint8_t* in[] = {reinterpret_cast<const std::uint8_t*>(samples)};
        const int produced = av::check(swr_convert(swr_.get(), converted->data, frames, in, frames), "转换音频格式");
        if (av_audio_fifo_write(fifo_.get(), reinterpret_cast<void**>(converted->data), produced) < produced) {
            throw std::runtime_error("音频缓冲区写入失败");
        }
        while (av_audio_fifo_size(fifo_.get()) >= audio_frame_size_) {
            encode_audio_frame(audio_frame_size_);
        }
    }

    void encode_audio_frame(int samples) {
        av_frame_unref(audio_frame_.get());
        audio_frame_->format = audio_ctx_->sample_fmt;
        audio_frame_->sample_rate = audio_ctx_->sample_rate;
        audio_frame_->nb_samples = samples;
        av::check(av_channel_layout_copy(&audio_frame_->ch_layout, &audio_ctx_->ch_layout), "复制声道布局");
        av::check(av_frame_get_buffer(audio_frame_.get(), 0), "分配音频帧");
        const int got = av_audio_fifo_read(fifo_.get(), reinterpret_cast<void**>(audio_frame_->data), samples);
        if (got < samples) {
            // 最后一帧不够长且编码器不接受短帧：补静音
            av_samples_set_silence(audio_frame_->data, got, samples - got, audio_ctx_->ch_layout.nb_channels,
                                   audio_ctx_->sample_fmt);
        }
        audio_frame_->pts = next_audio_pts_;
        next_audio_pts_ += samples;
        encode(audio_ctx_.get(), audio_frame_.get(), audio_stream_, audio_packet_.get());
    }

    // ---------------------------------------------------------------- 公共
    void encode(AVCodecContext* ctx, AVFrame* frame, AVStream* stream, AVPacket* packet) {
        const int sent = avcodec_send_frame(ctx, frame);
        if (sent < 0 && sent != AVERROR_EOF) {
            av::check(sent, "编码");
        }
        while (true) {
            const int ret = avcodec_receive_packet(ctx, packet);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                return;
            }
            av::check(ret, "编码");
            av_packet_rescale_ts(packet, ctx->time_base, stream->time_base);
            packet->stream_index = stream->index;
            std::lock_guard lock(mux_mutex_);
            // 交错写入：音视频两个线程各自送包，FFmpeg 按时间戳排好顺序再落盘
            av::check(av_interleaved_write_frame(fmt_.get(), packet), "写入文件");
            if (fmt_->pb != nullptr) {
                bytes_ = avio_tell(fmt_->pb);
            }
        }
    }

    void finish() {
        if (finished_ || !fmt_) {
            return;
        }
        finished_ = true;
        if (video_ctx_) {
            encode(video_ctx_.get(), nullptr, video_stream_, video_packet_.get());
        }
        if (audio_ctx_) {
            // FIFO 里剩下不够一帧的尾巴
            while (av_audio_fifo_size(fifo_.get()) > 0) {
                const int remaining = av_audio_fifo_size(fifo_.get());
                encode_audio_frame(small_last_frame_ ? std::min(remaining, audio_frame_size_) : audio_frame_size_);
            }
            encode(audio_ctx_.get(), nullptr, audio_stream_, audio_packet_.get());
        }
        std::lock_guard lock(mux_mutex_);
        av::check(av_write_trailer(fmt_.get()), "写入文件尾");
        if (fmt_->pb != nullptr && (fmt_->oformat->flags & AVFMT_NOFILE) == 0) {
            bytes_ = avio_size(fmt_->pb);
            avio_closep(&fmt_->pb);
        }
    }

    [[nodiscard]] std::int64_t bytes_written() const { return bytes_.load(); }

    [[nodiscard]] std::string video_codec_name() const {
        return video_ctx_ ? std::string(video_ctx_->codec->name) : std::string();
    }

private:
    OutputContextPtr fmt_;
    std::mutex mux_mutex_;
    std::atomic<std::int64_t> bytes_{0};
    bool finished_ = false;

    av::CodecContextPtr video_ctx_;
    AVStream* video_stream_ = nullptr;
    av::FramePtr video_frame_;
    av::PacketPtr video_packet_;
    av::SwsContextPtr sws_;

    av::CodecContextPtr audio_ctx_;
    AVStream* audio_stream_ = nullptr;
    av::FramePtr audio_frame_;
    av::PacketPtr audio_packet_;
    av::SwrContextPtr swr_;
    std::unique_ptr<AVAudioFifo, AudioFifoDeleter> fifo_;
    int audio_frame_size_ = kDefaultAudioFrameSize;
    bool small_last_frame_ = false;
    std::int64_t next_audio_pts_ = 0;
};

MediaWriter::MediaWriter(const std::string& path, const std::optional<VideoEncodeConfig>& video,
                         const std::optional<AudioEncodeConfig>& audio)
    : impl_(std::make_unique<Impl>(path, video, audio)) {}

MediaWriter::~MediaWriter() = default;

void MediaWriter::write_video(const std::uint8_t* bgra, int width, int height, std::int64_t pts) {
    impl_->write_video(bgra, width, height, pts);
}

void MediaWriter::write_audio(const float* samples, int frames) { impl_->write_audio(samples, frames); }

void MediaWriter::finish() { impl_->finish(); }

std::int64_t MediaWriter::bytes_written() const { return impl_->bytes_written(); }

std::string MediaWriter::video_codec_name() const { return impl_->video_codec_name(); }

}  // namespace mp
