#include "player/session_engine.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#include "core/log.h"
#include "core/url.h"
#include "media/audio_resampler.h"
#include "media/decoder.h"
#include "media/demuxer.h"
#include "output/audio_output.h"
#include "output/video_output.h"

namespace mp {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// ---- 缓冲 ----
constexpr std::size_t kAudioChunkQueueSize = 16;  // 一块约 20ms，合计约 0.3 秒
constexpr std::size_t kVideoFrameQueueSize = 4;   // 解码好的画面最多攒 4 帧，高分辨率下也不占太多内存
// 每路至少缓存这么多包才算"够了"，读线程歇一会。
// 网络流多缓存一些（约 3~5 秒）来扛网速波动；本地文件读得快，少缓存省内存。
constexpr std::size_t kMinPacketsPerStream = 25;
constexpr std::size_t kMinPacketsPerStreamNetwork = 150;
constexpr std::int64_t kMaxQueueBytes = 15LL * 1024 * 1024;  // 所有包队列合计上限，防止高码率文件吃内存
constexpr auto kReadIdleWait = std::chrono::milliseconds(10);

// ---- 网络缓冲 ----
// 断档后至少攒够这么多包再继续播：音频约 1 秒（AAC 每包约 23ms），视频约 1 秒（30fps）
constexpr std::size_t kResumeAudioPackets = 45;
constexpr std::size_t kResumeVideoPackets = 30;
constexpr std::int64_t kResumeBytes = 4LL * 1024 * 1024;  // 或者攒够 4MB（高码率流按字节算更快）

// ---- 网络点播的预读 ----
// 网络点播往前预读 2 分钟（或者包队列合计 32 MB）就暂停拉取：既足够扛 CDN 波动、在进度条上显示缓冲进度，
// 又避免和下载层内存缓存（64 MB）双份叠加吃掉几百 MB 内存。直播不预读这么多
constexpr double kNetworkReadAheadSeconds = 120.0;
constexpr std::int64_t kMaxQueueBytesNetwork = 32LL * 1024 * 1024;
// 断档后缓存够多少秒再继续播：刚打开、刚跳转时 1 秒就开始，画面出得快；
// 播放途中卡住的要攒够 3 秒，免得"放一秒、卡一下"来回折腾
constexpr double kStartBufferSeconds = 1.0;
constexpr double kRebufferSeconds = 3.0;

// ---- 同步 ----
constexpr double kMinSyncThreshold = 0.04;  // 落后超过 max(帧时长, 40ms) 才丢帧
constexpr double kNoSyncThreshold = 10.0;   // 差距超过 10 秒多半是时间戳跳变，不做同步，直接显示
constexpr double kMaxWaitSeconds = 0.01;    // 主循环最多睡 10ms，保证按键响应及时

// 把 FFmpeg 帧包装成界面层能用的只读视图（不拷贝像素）
YuvFrameView make_view(const AVFrame& frame) {
    YuvFrameView view;
    for (std::size_t i = 0; i < view.planes.size(); ++i) {
        view.planes[i] = frame.data[i];
        view.strides[i] = frame.linesize[i];
    }
    view.width = frame.width;
    view.height = frame.height;
    // 非方形像素（如 DVD 的 720x480 显示成 16:9）要按采样宽高比修正
    const double sar = frame.sample_aspect_ratio.num > 0 ? av_q2d(frame.sample_aspect_ratio) : 1.0;
    view.display_aspect = frame.height > 0 ? sar * frame.width / frame.height : 0.0;
    view.full_range = frame.color_range == AVCOL_RANGE_JPEG || frame.format == AV_PIX_FMT_YUVJ420P;
    // 没标注色彩矩阵时按惯例：高清用 709，标清用 601
    view.bt709 = frame.colorspace == AVCOL_SPC_BT709 ||
                 (frame.colorspace == AVCOL_SPC_UNSPECIFIED && frame.height >= 720);
    return view;
}

// 编码名转大写显示："h264" -> "H264"
std::string codec_label(AVCodecID id) {
    std::string name = avcodec_get_name(id);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return name;
}

}  // namespace

// ============================================================================
// 打开与关闭
// ============================================================================

SessionEngine::SessionEngine(const std::string& path, const SessionOptions& options)
    : options_(options),
      duration_(kNaN),
      audio_chunks_(kAudioChunkQueueSize),
      video_frames_(kVideoFrameQueueSize),
      next_audio_pts_(kNaN),
      audio_written_end_pts_(kNaN) {
    if (options_.source) {
        demuxer_ = std::make_unique<Demuxer>(options_.source, options_.source_name, options_.cancel);
    } else if (options_.resolve) {
        // 先换成真正的视频地址（B 站的一集）。真地址里带着签名，日志里只记 path
        const std::shared_ptr<const std::atomic<bool>> cancel = options_.cancel;
        const std::string real = options_.resolve(path, [cancel] { return cancel && cancel->load(std::memory_order_relaxed); });
        // 播放中途地址过期：解封装那层拿这个换新地址（"要不要放弃"由它自己判断：停止播放、跳转时为真）
        Demuxer::UrlRefresher refresh = [resolve = options_.resolve, path](const std::function<bool()>& canceled) {
            return resolve(path, canceled);
        };
        demuxer_ = std::make_unique<Demuxer>(real, options_.cancel, std::move(refresh));
    } else {
        demuxer_ = std::make_unique<Demuxer>(path, options_.cancel);
    }
    demuxer_->select_streams(options_.want_audio, options_.want_video);
    if (demuxer_->audio_index() < 0 && demuxer_->video_index() < 0) {
        throw std::runtime_error("没有可播放的音频或视频流");
    }
    log_info("打开 {}\n{}", redact_credentials(path), demuxer_->describe());

    network_ = demuxer_->network();
    start_time_ = demuxer_->start_seconds();
    duration_ = demuxer_->duration_seconds();
    cover_art_ = demuxer_->video_is_cover_art();

    open_audio();
    open_video();
    if (!audio_decoder_ && !video_decoder_) {
        throw std::runtime_error("音频和视频都无法解码");
    }
    fill_info(path);
}

SessionEngine::~SessionEngine() { stop_threads(); }

void SessionEngine::open_audio() {
    const AVStream* stream = demuxer_->stream(demuxer_->audio_index());
    if (stream == nullptr) {
        return;
    }
    try {
        audio_decoder_ = std::make_unique<Decoder>(*stream);
        audio_rate_ = audio_decoder_->context().sample_rate > 0 ? audio_decoder_->context().sample_rate : 48000;
        resampler_ = std::make_unique<AudioResampler>(audio_rate_);
        audio_time_base_ = stream->time_base;
    } catch (const std::exception& e) {
        // 声音出不来不影响看画面
        log_warn("音频不可用，将静音播放：{}", e.what());
        resampler_.reset();
        audio_decoder_.reset();
    }
}

void SessionEngine::open_video() {
    AVStream* stream = demuxer_->stream(demuxer_->video_index());
    if (stream == nullptr) {
        return;
    }
    try {
        video_decoder_ = std::make_unique<Decoder>(*stream);
        video_time_base_ = stream->time_base;
        const AVRational rate = av_guess_frame_rate(nullptr, stream, nullptr);
        if (rate.num > 0 && rate.den > 0) {
            nominal_frame_duration_ = av_q2d(av_inv_q(rate));
        }
    } catch (const std::exception& e) {
        log_warn("视频不可用：{}", e.what());
        video_decoder_.reset();
    }
}

void SessionEngine::fill_info(const std::string& path) {
    info_.source = path;
    info_.title = demuxer_->metadata("title");
    if (info_.title.empty()) {
        info_.title = display_name(options_.source ? options_.source_name : path);  // 加密文件显示原来的文件名
    }
    info_.artist = demuxer_->metadata("artist");
    info_.album = demuxer_->metadata("album");
    info_.format = demuxer_->format_name();
    info_.duration = duration_;
    info_.bit_rate = demuxer_->bit_rate();
    info_.network = network_;
    info_.live = network_ && !std::isfinite(duration_);

    if (AVStream* st = demuxer_->stream(demuxer_->video_index()); st != nullptr && video_decoder_) {
        info_.video_codec = codec_label(st->codecpar->codec_id);
        info_.width = st->codecpar->width;
        info_.height = st->codecpar->height;
        info_.cover_art = cover_art_;
        if (!cover_art_) {
            const AVRational rate = av_guess_frame_rate(nullptr, st, nullptr);
            info_.frame_rate = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 0.0;
        }
    }
    if (const AVStream* st = demuxer_->stream(demuxer_->audio_index()); st != nullptr && audio_decoder_) {
        info_.audio_codec = codec_label(st->codecpar->codec_id);
        info_.sample_rate = st->codecpar->sample_rate;
        info_.channels = st->codecpar->ch_layout.nb_channels;
    }
}

void SessionEngine::start(double start_seconds, float gain) {
    // 声卡在主线程里打开（构造函数可能在工作线程执行）
    if (audio_decoder_) {
        try {
            audio_out_ = std::make_unique<AudioOutput>(audio_rate_, [this](int bytes) { on_audio_needed(bytes); });
        } catch (const std::exception& e) {
            log_warn("音频不可用，将静音播放：{}", e.what());
            resampler_.reset();
            audio_decoder_.reset();
        }
    }
    set_gain(gain);
    if (has_audio()) {
        audio_decoder_->start(
            audio_packets_, [this](AVFrame& f, int serial) { return on_audio_frame(f, serial); }, "音频");
    }
    if (has_video()) {
        video_decoder_->start(
            video_packets_, [this](AVFrame& f, int serial) { return on_video_frame(f, serial); }, "视频");
        push_cover_art();
    }
    if (start_seconds > 0.0) {
        seek_to(start_seconds);
    }
    read_thread_ = std::thread([this] {
        try {
            read_loop();
        } catch (const std::exception& e) {
            log_error("读线程异常退出：{}", e.what());
            eof_ = true;
        }
    });
    threads_started_ = true;
    apply_pause_state();  // 开始出声（网络流随后会因为还没数据进入缓冲状态）
}

void SessionEngine::stop_threads() {
    if (!threads_started_) {
        return;
    }
    threads_started_ = false;

    // 先停读线程（它会通过 has_audio() 访问 audio_out_），再停声音回调（它会访问队列和时钟）
    quit_ = true;
    demuxer_->interrupt();
    read_cv_.notify_all();
    if (read_thread_.joinable()) {
        read_thread_.join();
    }
    audio_out_.reset();

    // 唤醒所有阻塞在队列上的解码线程，再等它们退出
    audio_packets_.abort();
    video_packets_.abort();
    audio_chunks_.close();
    video_frames_.close();
    if (audio_decoder_) {
        audio_decoder_->join();
    }
    if (video_decoder_) {
        video_decoder_->join();
    }
}

// ============================================================================
// 读线程
// ============================================================================

void SessionEngine::read_loop() {
    av::PacketPtr packet = av::make_packet();
    const int audio_index = has_audio() ? demuxer_->audio_index() : -1;
    // 封面图只有 attached_pic 那一个包，读文件时读到的同一路包直接丢弃
    const int video_index = has_video() && !cover_art_ ? demuxer_->video_index() : -1;

    auto idle_wait = [this] {
        std::unique_lock lock(read_mutex_);
        read_cv_.wait_for(lock, kReadIdleWait, [this] { return quit_ || seek_request_.has_value(); });
    };

    while (!quit_) {
        // 1. 处理 seek 请求
        std::optional<SeekRequest> seek;
        {
            std::lock_guard lock(read_mutex_);
            seek.swap(seek_request_);
            if (seek) {
                demuxer_->clear_seek_interrupt();  // 和 seek_to 里设的配对（同一把锁下）：跳转本身和之后的读取照常进行
            }
        }
        if (seek) {
            perform_seek(seek->target, seek->min, seek->max);
        }

        // 2. 缓冲够了或已经读到结尾：歇一会，有 seek/退出请求时立即醒来
        if (eof_ || packet_queues_full()) {
            idle_wait();
            continue;
        }

        // 3. 读一个包并分发
        const int ret = demuxer_->read(packet.get());
        if (ret < 0) {
            if (ret == AVERROR_EXIT) {
                bool seek_pending = false;
                {
                    std::lock_guard lock(read_mutex_);
                    seek_pending = seek_request_.has_value();
                }
                if (!quit_ && seek_pending) {
                    continue;  // 跳转打断了这次读取（见 seek_to）：回到开头去跳转
                }
                break;  // interrupt() 触发的，正在退出
            }
            if (ret != AVERROR_EOF && !demuxer_->io_error()) {
                idle_wait();  // 网络流的暂时性错误（如 EAGAIN），稍等再试，别空转占满 CPU
                continue;
            }
            if (ret != AVERROR_EOF) {
                log_error("读取数据出错：{}", av::error_string(ret));
            }
            // 给每路解码器发"流结束"，让它把缓存的最后几帧吐出来
            if (audio_index >= 0) {
                audio_packets_.put(nullptr);
            }
            if (video_index >= 0) {
                video_packets_.put(nullptr);
            }
            eof_ = true;
            continue;
        }

        // 记下这一路读到哪了（缓存进度、往前读得够不够都看它）。B 帧的时间戳不是递增的，取最大的
        if (packet->pts != AV_NOPTS_VALUE &&
            (packet->stream_index == audio_index || packet->stream_index == video_index)) {
            std::atomic<double>& read_end =
                packet->stream_index == audio_index ? audio_read_end_ : video_read_end_;
            const double end = av::to_seconds(packet->pts + std::max<std::int64_t>(packet->duration, 0),
                                               demuxer_->stream(packet->stream_index)->time_base);
            const double current = read_end.load(std::memory_order_relaxed);
            if (std::isfinite(end) && (std::isnan(current) || end > current)) {
                read_end.store(end, std::memory_order_relaxed);
            }
        }

        auto forward = [&](PacketQueue& queue) {
            av::PacketPtr owned = av::make_packet();
            av_packet_move_ref(owned.get(), packet.get());
            queue.put(std::move(owned));
        };
        if (packet->stream_index == audio_index) {
            forward(audio_packets_);
        } else if (packet->stream_index == video_index) {
            forward(video_packets_);
        } else {
            av_packet_unref(packet.get());
        }
    }
}

void SessionEngine::perform_seek(double target, double min, double max) {
    if (const int ret = demuxer_->seek(target, min, max); ret < 0) {
        log_warn("跳转到 {:.1f} 秒失败：{}", target - start_time_, av::error_string(ret));
        return;
    }
    // 缓存从跳转的位置重新算（旧的包下面就丢了）
    reset_read_end(target);
    seek_floor_.store(target - start_time_, std::memory_order_relaxed);
    // flush 让 serial 加一：已在路上的旧包、旧帧到了下游都会被丢弃
    if (has_audio()) {
        audio_packets_.flush();
        audio_out_->clear();
    }
    if (has_video()) {
        video_packets_.flush();
        push_cover_art();
    }
    eof_ = false;
    log_debug("已跳转到 {:.1f} 秒", target - start_time_);
}

void SessionEngine::push_cover_art() {
    if (!cover_art_) {
        return;
    }
    // 封面 + 流结束标记：解码器解出这一张图后就算"播完"，不会让播放器一直等视频
    video_packets_.put(demuxer_->clone_cover_art());
    video_packets_.put(nullptr);
}

bool SessionEngine::packet_queues_full() const {
    const std::int64_t bytes = audio_packets_.bytes() + video_packets_.bytes();
    if (read_ahead_by_time()) {
        // 兜底：哪一路一个包都没有就肯定不算满（时间万一算错，也不会读线程歇着、播放这边干等）
        if ((has_audio() && audio_packets_.count() == 0) ||
            (has_video() && !cover_art_ && video_packets_.count() == 0)) {
            return false;
        }
        if (bytes > kMaxQueueBytesNetwork) {
            return true;
        }
        if (const double ahead = buffered_ahead(); std::isfinite(ahead)) {
            return ahead >= kNetworkReadAheadSeconds;
        }
        // 还没读到带时间戳的包（刚打开）：先按下面的包数算
    } else if (bytes > kMaxQueueBytes) {
        return true;
    }
    const std::size_t min_packets = network_ ? kMinPacketsPerStreamNetwork : kMinPacketsPerStream;
    const bool audio_enough = !has_audio() || audio_packets_.count() > min_packets;
    const bool video_enough = !has_video() || cover_art_ || video_packets_.count() > min_packets;
    return audio_enough && video_enough;
}

// ============================================================================
// 解码线程回调
// ============================================================================

bool SessionEngine::on_audio_frame(AVFrame& frame, int serial) {
    AudioChunk chunk;
    chunk.samples = resampler_->convert(frame);
    if (chunk.samples.empty()) {
        return true;  // 重采样器刚启动时可能先攒着不出数据
    }
    const auto samples = chunk.samples.size() / AudioResampler::kBytesPerFrame;
    chunk.duration = static_cast<double>(samples) / resampler_->output_rate();

    // 有时间戳用时间戳，没有就接着上一块往后排
    chunk.pts = av::to_seconds(frame.best_effort_timestamp, audio_time_base_);
    if (!std::isfinite(chunk.pts)) {
        chunk.pts = next_audio_pts_serial_ == serial && std::isfinite(next_audio_pts_) ? next_audio_pts_ : 0.0;
    }
    next_audio_pts_ = chunk.pts + chunk.duration;
    next_audio_pts_serial_ = serial;
    chunk.serial = serial;
    return audio_chunks_.push(std::move(chunk));
}

bool SessionEngine::on_video_frame(AVFrame& frame, int serial) {
    VideoFrame out;
    out.frame = converter_.to_yuv420p(frame);
    out.pts = av::to_seconds(frame.best_effort_timestamp, video_time_base_);
    out.duration = frame.duration > 0 ? av::to_seconds(frame.duration, video_time_base_) : nominal_frame_duration_;
    out.serial = serial;
    return video_frames_.push(std::move(out));
}

// ============================================================================
// SDL 音频线程
// ============================================================================

void SessionEngine::on_audio_needed(int bytes_needed) {
    int written = 0;
    while (written < bytes_needed) {
        std::optional<AudioChunk> chunk = audio_chunks_.try_pop();
        if (!chunk) {
            break;  // 解码跟不上（或播完了），SDL 会补静音
        }
        if (chunk->serial != audio_packets_.serial()) {
            continue;  // seek 之前的旧数据
        }
        audio_out_->write(chunk->samples);
        written += static_cast<int>(chunk->samples.size());
        audio_written_end_pts_ = chunk->pts + chunk->duration;
        audio_written_serial_ = chunk->serial;
    }
    if (std::isfinite(audio_written_end_pts_)) {
        // 喇叭里正在响的 = 已写入末尾 - 还在排队/设备缓冲里的部分
        audio_clock_.set(audio_written_end_pts_ - audio_out_->latency_seconds(), audio_written_serial_);
    }
}

// ============================================================================
// 主线程：同步与显示
// ============================================================================

double SessionEngine::master_clock() const {
    if (has_audio()) {
        const double audio = audio_clock_.get(audio_packets_.serial());
        if (std::isfinite(audio)) {
            return audio;
        }
        // 音频还没开始出声（刚启动或刚 seek）：返回 NaN 让视频等一等；
        // 但如果这段音频已经全部解完（音轨比视频短），就改用外部时钟，免得视频永远卡住
        if (!audio_decoder_->finished(audio_packets_.serial())) {
            return kNaN;
        }
    }
    return external_clock_.get(video_packets_.serial());
}

double SessionEngine::position() const {
    const double clock = master_clock();
    return std::isfinite(clock) ? clock - start_time_ : last_position_;
}

VideoRefresh SessionEngine::refresh_video(VideoOutput& output) {
    play_position_.store(position(), std::memory_order_relaxed);  // 给读线程判断往前读得够不够
    update_buffering();
    if (!has_video()) {
        return {kMaxWaitSeconds, false};
    }
    const int serial = video_packets_.serial();

    while (true) {
        if (!pending_frame_) {
            pending_frame_ = video_frames_.try_pop();
            if (!pending_frame_) {
                return {kMaxWaitSeconds, false};
            }
        }
        VideoFrame& frame = *pending_frame_;
        if (frame.serial != serial) {
            pending_frame_.reset();  // seek 之前的旧画面
            continue;
        }

        const bool first_of_serial = displayed_serial_ != serial;
        // 暂停或缓冲时画面不动；但这期间 seek 了，要把新位置的第一帧显示出来
        if (halted() && !first_of_serial) {
            return {kMaxWaitSeconds, false};
        }

        const double master = master_clock();
        if (!first_of_serial && std::isfinite(frame.pts)) {
            if (!std::isfinite(master) && has_audio() && !audio_decoder_->finished(audio_packets_.serial())) {
                return {kMaxWaitSeconds / 2, false};  // 等音频时钟就绪
            }
            if (std::isfinite(master)) {
                const double diff = frame.pts - master;
                if (std::abs(diff) < kNoSyncThreshold) {
                    if (diff > 0) {
                        return {std::min(diff, kMaxWaitSeconds), false};  // 还没到显示时间
                    }
                    sync_diff_sum_ += diff;
                    sync_diff_worst_ = std::abs(diff) > std::abs(sync_diff_worst_) ? diff : sync_diff_worst_;
                    ++sync_samples_;
                    // 落后太多且后面还有帧：跳过这一帧追赶时钟
                    if (-diff > std::max(frame.duration, kMinSyncThreshold) && !video_frames_.empty()) {
                        ++frames_dropped_;
                        pending_frame_.reset();
                        continue;
                    }
                }
            }
        }

        display(frame, serial, output);
        pending_frame_.reset();
        return {0.0, true};  // 马上看看下一帧
    }
}

void SessionEngine::display(VideoFrame& frame, int serial, VideoOutput& output) {
    output.present_frame(make_view(*frame.frame));
    displayed_serial_ = serial;
    // 外部时钟跟着视频走：没有音频时它就是主时钟
    if (std::isfinite(frame.pts) && !std::isfinite(external_clock_.get(serial))) {
        external_clock_.set(frame.pts, serial);
        external_clock_.set_paused(halted());
    }
    if (std::isfinite(frame.pts) && !cover_art_) {
        last_position_ = frame.pts - start_time_;
    }
}

bool SessionEngine::finished() const {
    if (!eof_) {
        return false;
    }
    if (has_audio()) {
        const int serial = audio_packets_.serial();
        if (!audio_decoder_->finished(serial) || !audio_chunks_.empty() || audio_out_->queued_bytes() > 0) {
            return false;
        }
    }
    if (has_video()) {
        const int serial = video_packets_.serial();
        if (!video_decoder_->finished(serial) || !video_frames_.empty() || pending_frame_) {
            return false;
        }
    }
    return true;
}

// ============================================================================
// 主线程：网络缓冲
// ============================================================================

bool SessionEngine::starving() const {
    if (has_audio()) {
        return audio_chunks_.empty() && audio_packets_.count() == 0;
    }
    if (has_video() && !cover_art_) {
        return !pending_frame_ && video_frames_.empty() && video_packets_.count() == 0;
    }
    return false;
}

bool SessionEngine::buffer_ready() const {
    // 读线程认为"够了"会停止读取，这时必须恢复播放，否则两边互相等
    if (packet_queues_full()) {
        return true;
    }
    // 网络点播按缓存了几秒算：刚打开、刚跳转 1 秒，播放途中卡住的 3 秒
    if (read_ahead_by_time()) {
        if (const double ahead = buffered_ahead(); std::isfinite(ahead)) {
            return ahead >= (rebuffering_ ? kRebufferSeconds : kStartBufferSeconds);
        }
    }
    if (audio_packets_.bytes() + video_packets_.bytes() >= kResumeBytes) {
        return true;
    }
    // 只看主时钟依赖的那一路：有音频看音频，纯视频看视频
    if (has_audio()) {
        return audio_packets_.count() >= kResumeAudioPackets;
    }
    return video_packets_.count() >= kResumeVideoPackets;
}

void SessionEngine::update_buffering() {
    // 本地文件读得够快，断档只会是解码跟不上，暂停反而更卡，所以只处理网络流
    if (!network_ || !threads_started_) {
        return;
    }
    if (!stalled_) {
        if (!paused_ && !eof_ && starving()) {
            stalled_ = true;
            // 时钟有效 = 已经在放了，是播放途中卡住；刚打开、刚跳转时时钟还是 NaN
            rebuffering_ = std::isfinite(master_clock());
            apply_pause_state();
            log_debug("网络数据不足，暂停等待缓冲（{}，往前缓存了 {:.1f} 秒，音频包 {} 个）",
                      rebuffering_ ? "播放途中" : "刚打开或刚跳转", buffered_ahead(), audio_packets_.count());
        }
    } else if (eof_ || buffer_ready()) {
        stalled_ = false;
        apply_pause_state();
        log_debug("缓冲完成，继续播放（往前缓存了 {:.1f} 秒，读到结尾 {}，包队列满 {}）", buffered_ahead(),
                  eof_.load(), packet_queues_full());
    }
}

void SessionEngine::apply_pause_state() {
    const bool halt = halted();
    audio_clock_.set_paused(halt);
    external_clock_.set_paused(halt);
    if (audio_out_) {
        halt ? audio_out_->pause() : audio_out_->resume();
    }
}

// ============================================================================
// 主线程：控制
// ============================================================================

void SessionEngine::seek_to(double position_seconds) {
    if (!demuxer_->seekable()) {
        log_warn("当前输入不支持跳转");
        return;
    }
    double target = std::max(0.0, position_seconds);
    if (std::isfinite(duration_)) {
        target = std::min(target, duration_);
    }

    // 限定落点方向：往后跳必须落在当前位置之后，往前跳必须落在之前，
    // 否则关键帧稀疏的视频按"→"可能反而退回去
    const double current = position();
    constexpr double kInf = std::numeric_limits<double>::infinity();
    double min = -kInf;
    double max = kInf;
    if (std::isfinite(current) && target > current) {
        min = start_time_ + current + 0.001;
    } else if (std::isfinite(current) && target < current) {
        max = start_time_ + current - 0.001;
    }

    {
        std::lock_guard lock(read_mutex_);
        seek_request_ = SeekRequest{start_time_ + target, min, max};
        // 读线程可能正卡在等一个下得很慢的分片（实测茅台资源一段要等好几秒）：打断它，好马上去跳转。
        // 不打断的话，要等这一段下完才轮到跳转，点了进度条好几秒没反应
        demuxer_->interrupt_for_seek();
    }
    eof_ = false;  // 防止主循环在读线程处理前又判定"播完了"
    last_position_ = target;
    play_position_.store(target, std::memory_order_relaxed);
    seek_floor_.store(target, std::memory_order_relaxed);
    reset_read_end(start_time_ + target);  // 进度条上的缓存马上从这里重新画
    read_cv_.notify_all();
}

bool SessionEngine::seekable() const { return demuxer_->seekable(); }

double SessionEngine::read_end() const {
    double end = std::numeric_limits<double>::infinity();
    // 只看实际在播的流（封面图那一路不算）。std::min 遇到 NaN 不可靠，NaN 单独判断
    if (has_audio()) {
        const double audio = audio_read_end_.load(std::memory_order_relaxed);
        if (std::isnan(audio)) {
            return kNaN;
        }
        end = std::min(end, audio);
    }
    if (has_video() && !cover_art_) {
        const double video = video_read_end_.load(std::memory_order_relaxed);
        if (std::isnan(video)) {
            return kNaN;
        }
        end = std::min(end, video);
    }
    return std::isfinite(end) ? end : kNaN;
}

void SessionEngine::reset_read_end(double absolute) noexcept {
    audio_read_end_.store(absolute, std::memory_order_relaxed);
    video_read_end_.store(absolute, std::memory_order_relaxed);
}

double SessionEngine::buffered_ahead() const {
    const double end = read_end();
    if (!std::isfinite(end)) {
        return kNaN;
    }
    // 播放位置不低于最近一次跳转的目标（见 seek_floor_ 的说明）
    const double playing =
        std::max(play_position_.load(std::memory_order_relaxed), seek_floor_.load(std::memory_order_relaxed));
    return end - start_time_ - playing;
}

double SessionEngine::buffered_position() const {
    if (!read_ahead_by_time()) {
        return kNaN;
    }
    if (eof_ && std::isfinite(duration_)) {
        return duration_;  // 读到结尾了：全都缓存好了
    }
    const double end = read_end();
    if (!std::isfinite(end)) {
        return kNaN;
    }
    double buffered = end - start_time_;
    if (std::isfinite(duration_)) {
        buffered = std::min(buffered, duration_);
    }
    return std::max(buffered, play_position_.load(std::memory_order_relaxed));
}

void SessionEngine::seek_relative(double delta) { seek_to(position() + delta); }

void SessionEngine::set_paused(bool paused) {
    if (paused == paused_) {
        return;
    }
    paused_ = paused;
    if (paused_ && stalled_) {
        stalled_ = false;  // 用户主动暂停后不再显示"缓冲中"；继续播放时会重新判断
    }
    apply_pause_state();
    log_debug("{}，位置 {:.1f} 秒", paused_ ? "暂停" : "继续", position());
}

void SessionEngine::set_gain(float gain) {
    if (audio_out_) {
        audio_out_->set_gain(gain);
    }
}

void SessionEngine::report_sync_stats(double now) {
    constexpr double kReportInterval = 2.0;
    if (!log_enabled(LogLevel::Debug) || now < sync_report_at_) {
        return;
    }
    sync_report_at_ = now + kReportInterval;
    if (sync_samples_ == 0 && frames_dropped_ == 0) {
        return;
    }
    log_debug("音画同步：{} 帧平均偏差 {:+.1f} ms，最大 {:+.1f} ms，丢帧 {}", sync_samples_,
              sync_samples_ > 0 ? sync_diff_sum_ / sync_samples_ * 1000.0 : 0.0, sync_diff_worst_ * 1000.0,
              frames_dropped_);
    sync_diff_sum_ = 0.0;
    sync_diff_worst_ = 0.0;
    sync_samples_ = 0;
    frames_dropped_ = 0;
}

}  // namespace mp
