// 录制后端的冒烟测试工具（需要真实的显示器和声卡，不注册成 CTest 用例，手动运行）：
//   mp_record_smoke devices
//   mp_record_smoke screen <输出.mp4> <秒数> [system] [mic] [fps=30] [region=x,y,w,h] [nocursor]
//   mp_record_smoke audio  <输出.m4a|.mp3|.wav|.flac> <秒数> [system] [mic]
// 退出码：0 成功，1 录制出错，2 参数错误

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <thread>

#include "core/log.h"
#include "recorder/recorder.h"

namespace {

int usage() {
    std::puts("用法：mp_record_smoke devices | screen <out.mp4> <秒> [system] [mic] [fps=N] [region=x,y,w,h] [nocursor]"
              " | audio <out.m4a|mp3|wav|flac> <秒> [system] [mic]");
    return 2;
}

mp::AudioFileFormat format_from_path(std::string_view path) {
    if (path.ends_with(".mp3")) {
        return mp::AudioFileFormat::MP3;
    }
    if (path.ends_with(".wav")) {
        return mp::AudioFileFormat::WAV;
    }
    if (path.ends_with(".flac")) {
        return mp::AudioFileFormat::FLAC;
    }
    return mp::AudioFileFormat::M4A;
}

int list_devices() {
    for (const mp::ScreenInfo& s : mp::list_screens()) {
        std::printf("屏幕 %s %dx%d @ (%d,%d)%s\n", s.device_name.c_str(), s.width, s.height, s.left, s.top,
                    s.primary ? " 主屏" : "");
    }
    std::printf("系统声音设备：%s\n", mp::default_audio_device_name(mp::AudioSource::System).c_str());
    std::printf("麦克风设备：%s\n", mp::default_audio_device_name(mp::AudioSource::Microphone).c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    mp::set_log_level(mp::LogLevel::Debug);
    if (argc >= 2 && std::string_view(argv[1]) == "devices") {
        return list_devices();
    }
    if (argc < 4) {
        return usage();
    }

    const std::string_view mode = argv[1];
    mp::RecordOptions options;
    options.output_path = argv[2];
    const double seconds = std::stod(argv[3]);
    options.record_screen = mode == "screen";
    options.system_audio = false;
    options.microphone = false;
    options.audio_format = format_from_path(options.output_path);
    for (int i = 4; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "system") {
            options.system_audio = true;
        } else if (arg == "mic") {
            options.microphone = true;
        } else if (arg == "nocursor") {
            options.draw_cursor = false;
        } else if (arg.starts_with("fps=")) {
            options.fps = std::stoi(std::string(arg.substr(4)));
        } else if (arg.starts_with("region=")) {
            mp::CaptureRegion region;
            if (std::sscanf(std::string(arg.substr(7)).c_str(), "%d,%d,%d,%d", &region.x, &region.y, &region.width,
                            &region.height) != 4) {
                return usage();
            }
            options.region = region;
        } else {
            return usage();
        }
    }

    try {
        mp::Recorder recorder(options);
        recorder.start();
        const auto begin = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() < seconds) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            if (!recorder.error().empty()) {
                break;
            }
            const mp::RecordStats stats = recorder.stats();
            std::printf("  %.1f 秒  %lld 字节  %lld 帧  丢 %lld\n", stats.seconds, static_cast<long long>(stats.bytes),
                        static_cast<long long>(stats.frames), static_cast<long long>(stats.dropped));
        }
        recorder.stop();
        const mp::RecordStats stats = recorder.stats();
        std::printf("完成：%.2f 秒，%lld 字节，%lld 帧，丢 %lld，画面 %dx%d\n", stats.seconds,
                    static_cast<long long>(stats.bytes), static_cast<long long>(stats.frames),
                    static_cast<long long>(stats.dropped), stats.width, stats.height);
        if (!recorder.error().empty()) {
            std::printf("错误：%s\n", recorder.error().c_str());
            return 1;
        }
    } catch (const std::exception& e) {
        std::printf("失败：%s\n", e.what());
        return 1;
    }
    return 0;
}
