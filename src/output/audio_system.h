#pragma once

namespace mp {

// SDL 音频子系统的 RAII 包装。界面由 Qt 负责，SDL 只用来出声音。
// 整个程序只需要一个实例，且要比所有 AudioOutput 活得久。
class AudioSystem {
public:
    AudioSystem();
    ~AudioSystem();

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    // 初始化失败（没有声卡、远程桌面等）时为 false，此时只能静音播放
    [[nodiscard]] bool available() const noexcept { return available_; }

private:
    bool available_ = false;
};

}  // namespace mp
