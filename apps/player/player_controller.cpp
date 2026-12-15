#include "player_controller.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>

#include "core/clock.h"
#include "core/log.h"
#include "core/url.h"
#include "output/video_output.h"
#include "player/playback_session.h"

namespace mp::ui {

namespace {
constexpr double kPositionReportStep = 0.2;  // 进度变化超过 0.2 秒才通知界面，避免刷新太频繁
constexpr double kBufferedReportStep = 0.5;  // 缓存进度变化超过 0.5 秒才通知
constexpr double kIdleTick = 0.01;           // 暂停/播完时也要刷新（暂停中 seek 要显示新画面）
}  // namespace

// 工作线程打开的结果，回到主线程处理
struct PlayerController::OpenResult {
    std::unique_ptr<PlaybackSession> session;
    QString error;
};

PlayerController::PlayerController(VideoOutput& output, QObject* parent) : QObject(parent), output_(output) {
    // 默认的 CoarseTimer 误差可达 5%，视频刷新需要毫秒级精度
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &PlayerController::tick);
}

PlayerController::~PlayerController() {
    timer_.stop();
    // 取消并等待所有后台打开任务。工作线程会往本对象投递结果，所以必须在本对象销毁前等它们结束；
    // 已投递但还没处理的结果随后由 QObject 析构时丢弃（会话在这里析构，不涉及声卡）
    for (OpenJob& job : jobs_) {
        job.cancel->store(true);
    }
    for (OpenJob& job : jobs_) {
        job.thread.join();
    }
    QCoreApplication::removePostedEvents(this);
    session_.reset();  // 先停播放线程，再释放音频子系统
}

// ============================================================================
// 打开与关闭
// ============================================================================

void PlayerController::open(const QString& source, double start_seconds, std::shared_ptr<ByteSource> data,
                            const QString& data_name, UrlResolver resolve) {
    cancel_open();
    reap_finished_jobs();

    const quint64 generation = ++open_generation_;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto done = std::make_shared<std::atomic<bool>>(false);

    SessionOptions options;
    options.want_audio = !disable_audio_ && audio_system_.available();
    options.want_video = !disable_video_;
    options.cancel = cancel;
    options.source = std::move(data);
    options.source_name = data_name.toStdString();
    options.resolve = std::move(resolve);

    opening_ = true;
    pending_source_ = source;
    pending_start_ = start_seconds;
    pending_cancel_ = cancel;
    emit opening_started(source);

    // 网络地址可能要连好几秒，放到工作线程里；本地文件也走同一条路，逻辑统一
    std::thread worker([this, generation, path = source.toStdString(), options, done] {
        auto result = std::make_shared<OpenResult>();
        try {
            result->session = std::make_unique<PlaybackSession>(path, options);
        } catch (const std::exception& e) {
            result->error = QString::fromStdString(e.what());
        } catch (...) {
            result->error = QStringLiteral("未知错误");  // 不能让异常逃出线程函数，否则整个程序直接终止
        }
        // 析构函数会先等本线程结束，所以这里的 this 一定有效；结果在主线程的事件循环里处理
        QMetaObject::invokeMethod(
            this, [this, generation, result] { finish_open(generation, result); }, Qt::QueuedConnection);
        done->store(true);
    });
    jobs_.push_back({std::move(worker), std::move(cancel), std::move(done)});
}

void PlayerController::cancel_open() {
    if (!opening_) {
        return;
    }
    // 不等待：DNS 解析之类的阻塞调用没法中断，等的话界面会卡住。
    // 增加 generation 让它晚到的结果被丢弃，线程留到析构或下次打开时回收
    pending_cancel_->store(true);
    ++open_generation_;
    opening_ = false;
    log_info("已取消打开 {}", redact_credentials(pending_source_.toStdString()));
    emit open_canceled();
}

void PlayerController::reap_finished_jobs() {
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        if (it->done->load()) {
            it->thread.join();  // 已经跑完，join 立即返回
            it = jobs_.erase(it);
        } else {
            ++it;
        }
    }
}

void PlayerController::finish_open(quint64 generation, const std::shared_ptr<OpenResult>& result) {
    reap_finished_jobs();
    if (generation != open_generation_) {
        return;  // 已被取消或被更新的打开请求取代，结果丢弃（会话随 result 析构）
    }
    opening_ = false;
    if (!result->session) {
        log_error("{}：{}", redact_credentials(pending_source_.toStdString()), result->error.toStdString());
        emit open_failed(pending_source_, result->error);
        return;
    }

    // 先彻底关掉旧的（停线程、关声卡），再启动新的
    timer_.stop();
    session_.reset();
    output_.clear_frame();

    session_ = std::move(result->session);
    current_source_ = pending_source_;
    session_->start(pending_start_, gain());
    last_reported_position_ = -1.0;
    last_reported_buffered_ = std::numeric_limits<double>::quiet_NaN();
    buffering_ = false;
    set_state(State::Playing);
    emit media_opened();
    timer_.start(0);
}

void PlayerController::close() {
    cancel_open();
    reap_finished_jobs();
    if (!session_) {
        return;
    }
    timer_.stop();
    session_.reset();
    current_source_.clear();
    output_.clear_frame();
    if (buffering_) {
        buffering_ = false;
        emit buffering_changed(false);
    }
    set_state(State::Idle);
    emit media_closed();
}

// ============================================================================
// 播放控制
// ============================================================================

void PlayerController::play() {
    if (!session_) {
        return;
    }
    if (state_ == State::Ended) {
        seek(0.0);  // 播完后再播放 = 从头开始（seek 里会恢复播放）
        return;
    }
    session_->set_paused(false);
    set_state(State::Playing);
}

void PlayerController::pause() {
    if (!session_ || state_ != State::Playing) {
        return;
    }
    session_->set_paused(true);
    set_state(State::Paused);
}

void PlayerController::toggle_pause() { state_ == State::Playing ? pause() : play(); }

void PlayerController::stop() {
    if (!session_) {
        return;
    }
    session_->set_paused(true);
    if (session_->seekable()) {
        session_->seek_to(0.0);
    }
    set_state(State::Paused);
    emit position_changed(0.0);
}

void PlayerController::seek(double seconds) {
    if (!session_ || !session_->seekable()) {
        return;
    }
    session_->seek_to(seconds);
    if (state_ == State::Ended) {
        // 播完后拖进度条，就接着播
        session_->set_paused(false);
        set_state(State::Playing);
    }
    emit position_changed(std::max(0.0, seconds));
}

void PlayerController::set_volume(int volume) {
    volume_ = std::clamp(volume, 0, 100);
    if (session_) {
        session_->set_gain(gain());
    }
}

void PlayerController::set_muted(bool muted) {
    muted_ = muted;
    if (session_) {
        session_->set_gain(gain());
    }
}

void PlayerController::set_stream_filter(bool disable_audio, bool disable_video) {
    disable_audio_ = disable_audio;
    disable_video_ = disable_video;
}

double PlayerController::position() const { return session_ ? session_->position() : 0.0; }

double PlayerController::duration() const {
    return session_ ? session_->duration() : std::numeric_limits<double>::quiet_NaN();
}

double PlayerController::buffered_position() const {
    return session_ ? session_->buffered_position() : std::numeric_limits<double>::quiet_NaN();
}

bool PlayerController::seekable() const { return session_ && session_->seekable(); }

bool PlayerController::has_video() const { return session_ && session_->has_video(); }

bool PlayerController::has_audio() const { return session_ && session_->has_audio(); }

const MediaInfo* PlayerController::info() const { return session_ ? &session_->info() : nullptr; }

void PlayerController::set_state(State state) {
    if (state_ != state) {
        state_ = state;
        emit state_changed(state);
    }
}

void PlayerController::tick() {
    if (!session_) {
        return;
    }
    const VideoRefresh refresh = session_->refresh_video(output_);
    const double wait = state_ == State::Playing ? refresh.wait : kIdleTick;

    if (state_ == State::Playing && session_->finished()) {
        if (loop_) {
            session_->seek_to(0.0);
        } else {
            log_info("播放结束");
            session_->set_paused(true);
            set_state(State::Ended);
            emit playback_finished();
        }
    }

    if (session_->buffering() != buffering_) {
        buffering_ = session_->buffering();
        emit buffering_changed(buffering_);
    }

    const double position = session_->position();
    if (std::isfinite(position) && std::abs(position - last_reported_position_) >= kPositionReportStep) {
        last_reported_position_ = position;
        emit position_changed(position);
    }
    // 缓存进度单独报（见 buffered_changed）
    const double buffered = session_->buffered_position();
    const bool known = std::isfinite(buffered);
    if (known != std::isfinite(last_reported_buffered_) ||
        (known && std::abs(buffered - last_reported_buffered_) >= kBufferedReportStep)) {
        last_reported_buffered_ = buffered;
        emit buffered_changed(buffered);
    }
    session_->report_sync_stats(steady_seconds());

    // 单次定时器按引擎建议的时间重新预约；0 表示马上（先让 Qt 处理完排队的事件）
    timer_.start(static_cast<int>(std::lround(std::clamp(wait, 0.0, kIdleTick) * 1000.0)));
}

}  // namespace mp::ui
