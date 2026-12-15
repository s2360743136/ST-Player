#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "recorder/recorder.h"

namespace mp {

// 用 WASAPI 采集一路声音：系统声音（对默认播放设备做回环录制）或麦克风（默认录音设备）。
// 不管设备是什么格式，都统一转成 48kHz 立体声 float，连同时间戳交给回调。
class AudioCapture {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;

    // 在采集线程里调用：data 为交错 float，frames 为帧数，
    // qpc_100ns 为第一帧被设备采到的时刻（和 win::qpc_now_100ns() 同一个时钟）
    using DataCallback = std::function<void(const float* data, int frames, std::int64_t qpc_100ns)>;
    // 采集线程出错（如设备被拔掉）时调用一次
    using ErrorCallback = std::function<void(const std::string& message)>;

    // 打开设备，失败抛 std::runtime_error。打开后还不采集，等 start()
    AudioCapture(AudioSource source, DataCallback on_data, ErrorCallback on_error);
    ~AudioCapture();  // 停止采集、关闭设备

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    void start();
    void stop();

    [[nodiscard]] const std::string& device_name() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mp
