#pragma once

#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>

#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "output/audio_system.h"

namespace mp {
class ByteSource;
class PlaybackSession;
class VideoOutput;
struct MediaInfo;
}  // namespace mp

namespace mp::ui {

// 播放控制器：把播放引擎（PlaybackSession）接到 Qt 的事件循环上。
// - 打开文件/网络地址放在工作线程里做，界面不会卡住，可以取消
// - 用定时器在主线程驱动画面刷新和音画同步
// - 持有跨文件的状态：音量、静音、循环
// - 通过信号把状态变化通知给界面，界面不直接碰引擎
class PlayerController : public QObject {
    Q_OBJECT

public:
    enum class State { Idle, Playing, Paused, Ended };
    Q_ENUM(State)

    explicit PlayerController(VideoOutput& output, QObject* parent = nullptr);
    ~PlayerController() override;

    PlayerController(const PlayerController&) = delete;
    PlayerController& operator=(const PlayerController&) = delete;

    // 异步打开并播放：马上返回，结果通过 media_opened / open_failed 通知。
    // 打开期间旧文件继续播放；新文件打不开时旧文件不受影响。
    // data 非空时内容从它读（加密文件边读边解密，明文不落盘），source 只用来显示、记"最近打开"，
    // data_name 是原来的文件名（如 "电影.mp4"），FFmpeg 靠扩展名辅助判断格式。
    // resolve 非空时 source 要先换成真正的地址才能打开（B 站的一集，见 SessionOptions::resolve）：
    // 在打开的工作线程里调用，source 照旧用来显示、核对是不是这一集
    using UrlResolver = std::function<std::string(const std::string& source, const std::function<bool()>& canceled)>;
    void open(const QString& source, double start_seconds = 0.0, std::shared_ptr<ByteSource> data = {},
              const QString& data_name = {}, UrlResolver resolve = {});
    // 取消还没完成的打开（没有在打开时什么也不做）
    void cancel_open();
    void close();

    void play();
    void pause();
    void toggle_pause();
    // 停止：暂停并回到开头（不关闭文件，按播放可以从头开始）
    void stop();
    void seek(double seconds);

    void set_volume(int volume);  // 0~100
    void set_muted(bool muted);
    void set_loop(bool loop) { loop_ = loop; }
    // 命令行的 --no-audio / --no-video，对之后打开的文件生效
    void set_stream_filter(bool disable_audio, bool disable_video);

    [[nodiscard]] bool opening() const noexcept { return opening_; }
    [[nodiscard]] bool has_media() const noexcept { return session_ != nullptr; }
    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] double position() const;
    [[nodiscard]] double duration() const;  // 未知时 NaN
    // 网络点播已经缓存到哪了（秒，进度条上画出来）；没在放、本地文件、直播时 NaN
    [[nodiscard]] double buffered_position() const;
    [[nodiscard]] bool seekable() const;
    [[nodiscard]] bool has_video() const;
    [[nodiscard]] bool has_audio() const;
    [[nodiscard]] bool buffering() const noexcept { return buffering_; }
    [[nodiscard]] const MediaInfo* info() const;  // 没有打开文件时为 nullptr
    [[nodiscard]] QString current_source() const { return current_source_; }
    [[nodiscard]] int volume() const noexcept { return volume_; }
    [[nodiscard]] bool muted() const noexcept { return muted_; }
    [[nodiscard]] bool loop() const noexcept { return loop_; }

signals:
    void opening_started(const QString& source);
    void open_failed(const QString& source, const QString& message);
    void open_canceled();
    void media_opened();
    void media_closed();
    void state_changed(mp::ui::PlayerController::State state);
    void position_changed(double seconds);
    // 缓存进度变了（网络点播缓存到第几秒）；NaN 表示没有缓存进度可显示（本地文件、直播、关掉了）。
    // 单独通知：暂停、缓冲中播放位置不动，缓存还在往前走
    void buffered_changed(double seconds);
    void buffering_changed(bool buffering);
    void playback_finished();

private:
    struct OpenResult;
    // 一次后台打开任务。线程结束前都要留着，析构时统一取消并等待
    struct OpenJob {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void finish_open(quint64 generation, const std::shared_ptr<OpenResult>& result);
    void reap_finished_jobs();
    void tick();
    void set_state(State state);
    [[nodiscard]] float gain() const { return muted_ ? 0.0f : static_cast<float>(volume_) / 100.0f; }

    AudioSystem audio_system_;  // 必须先于 session_ 构造、后于它析构
    VideoOutput& output_;
    std::unique_ptr<PlaybackSession> session_;
    QTimer timer_;
    State state_ = State::Idle;
    QString current_source_;

    // 异步打开
    std::vector<OpenJob> jobs_;
    quint64 open_generation_ = 0;  // 每次 open/cancel 加一，过期的结果直接丢弃
    bool opening_ = false;
    QString pending_source_;
    double pending_start_ = 0.0;
    std::shared_ptr<std::atomic<bool>> pending_cancel_;

    int volume_ = 100;
    bool muted_ = false;
    bool loop_ = false;
    bool buffering_ = false;
    bool disable_audio_ = false;
    bool disable_video_ = false;
    double last_reported_position_ = -1.0;
    double last_reported_buffered_ = std::numeric_limits<double>::quiet_NaN();
};

}  // namespace mp::ui
