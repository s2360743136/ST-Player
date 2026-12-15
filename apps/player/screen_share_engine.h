#pragma once

#include <QImage>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace mp::ui {

// 局域网共享屏幕推流器（被观看方运行）：
// 仅在收到对端 ScreenStreamCmd::Start 指令后才启动抓屏与实时低延迟硬件编码（空闲时零占用），
// 收到 Stop 或连接断开时立即释放屏幕采集器与编码器。
class ScreenShareSender {
public:
    ScreenShareSender();
    ~ScreenShareSender();

    ScreenShareSender(const ScreenShareSender&) = delete;
    ScreenShareSender& operator=(const ScreenShareSender&) = delete;

    // 启动或按新参数重启共享屏幕推流（fps: 5..60, max_width: 640..3840, bitrate_kbps: 500..30000）
    void start(int fps, int max_width, int bitrate_kbps);
    void stop();
    void request_keyframe();

    [[nodiscard]] bool active() const noexcept { return running_.load(std::memory_order_relaxed); }

    // 推流异常（如 macOS 未授权屏幕录制）时的状态回调
    void set_error_callback(std::function<void(QString)> cb) { on_error_ = std::move(cb); }

private:
    void worker_loop(int fps, int max_width, int bitrate_kbps);

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> force_keyframe_{false};
    std::thread worker_;
    std::function<void(QString)> on_error_;
};

// 局域网共享屏幕低延迟解码器（观看方后台线程持有）：
// 支持 H.264（含硬件编码 Annex-B 码流）与 MJPEG 回退格式，输出 Format_RGB32 供界面直接绘制。
class ScreenShareDecoder {
public:
    ScreenShareDecoder();
    ~ScreenShareDecoder();

    ScreenShareDecoder(const ScreenShareDecoder&) = delete;
    ScreenShareDecoder& operator=(const ScreenShareDecoder&) = delete;

    // 送入一帧压缩视频数据；若成功解出完整画面则返回 true 并填充 out_image
    bool decode(const std::string& codec_name, const std::uint8_t* data, std::uint32_t len, QImage& out_image);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mp::ui
