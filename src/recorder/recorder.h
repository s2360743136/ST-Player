#pragma once

// 录屏 / 录音的对外接口。不含任何 Windows 或 FFmpeg 类型，界面层只需要这一个头文件。
//
// 组成：
//   ScreenCapture  DXGI 桌面复制抓屏（含鼠标指针）
//   AudioCapture   WASAPI 采集系统声音（回环）或麦克风
//   AudioTimeline  多路声音按时间戳对齐混音（src/core）
//   MediaWriter    FFmpeg 编码（H.264 / AAC / MP3 / FLAC / PCM）并封装成文件

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mp {

// 一块显示器
struct ScreenInfo {
    std::string device_name;  // 系统设备名，如 "\\.\DISPLAY1"；和 Qt 的 QScreen::name() 一致
    int left = 0;             // 在虚拟桌面上的位置和尺寸（物理像素）
    int top = 0;
    int width = 0;
    int height = 0;
    bool primary = false;
};

// 列出可以录制的显示器（失败时返回空列表）
[[nodiscard]] std::vector<ScreenInfo> list_screens();

enum class AudioSource { System, Microphone };

// 默认音频设备的名称（如"扬声器 (Realtek High Definition Audio)"）；没有设备时返回空
[[nodiscard]] std::string default_audio_device_name(AudioSource source);

// 录音的保存格式；录屏固定为 MP4（H.264 + AAC）
enum class AudioFileFormat { M4A, MP3, WAV, FLAC };

// 文件扩展名（不含点），如 "m4a"
[[nodiscard]] const char* file_extension(AudioFileFormat format);

// 屏幕上要录的区域（物理像素，相对这块屏幕的左上角）
struct CaptureRegion {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct RecordOptions {
    std::string output_path;  // 保存路径（UTF-8）

    // ---- 录屏 ----
    bool record_screen = true;                // false 表示只录声音
    std::string screen_device;                // ScreenInfo::device_name；空表示主屏
    std::optional<CaptureRegion> region;      // 空表示整个屏幕
    int fps = 30;
    double quality = 1.0;                     // 码率系数：0.6 较小文件 / 1.0 标准 / 1.6 高画质
    bool draw_cursor = true;

    // ---- 声音 ----
    bool system_audio = true;                 // 电脑正在播放的声音
    bool microphone = false;
    AudioFileFormat audio_format = AudioFileFormat::M4A;  // 只录声音时使用
};

// 录制过程中的统计信息
struct RecordStats {
    double seconds = 0.0;         // 已录制时长
    std::int64_t bytes = 0;       // 已写入文件的字节数
    std::int64_t frames = 0;      // 已采集的画面帧数
    std::int64_t dropped = 0;     // 因为来不及而丢掉的帧数
    int width = 0;                // 输出画面尺寸（只录声音时为 0）
    int height = 0;
};

// 一次录制。构造时打开屏幕、声卡和输出文件（失败抛异常，异常信息可直接给用户看），
// start() 开始，stop() 结束并写完文件。stop() 之前不要删除输出文件。
//
// 录制在后台线程进行；后台出错（如麦克风被拔掉）时录制自动停止，error() 返回原因。
class Recorder {
public:
    explicit Recorder(RecordOptions options);
    ~Recorder();  // 还在录就先停止

    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    void start();
    // 停止并把文件写完整（会等待编码器把缓存的数据写完，通常不到一秒）。可以重复调用。
    void stop();

    [[nodiscard]] bool running() const;
    [[nodiscard]] RecordStats stats() const;
    // 后台出错的原因；没出错时为空
    [[nodiscard]] std::string error() const;
    [[nodiscard]] const RecordOptions& options() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mp
