#pragma once

// 录制模块内部平台时钟与辅助工具：
// Windows 下使用 QPC + COM；macOS/Linux 下提供同名 steady_clock 100ns 时钟与空 ComScope，零侵入复用 recorder.cpp。

#if defined(_WIN32)
#include <windows.h>
#else
#include <chrono>
#endif

#include <cstdint>
#include <string>
#include <string_view>

namespace mp::win {

#if defined(_WIN32)
// HRESULT 转成可读文字（系统消息 + 十六进制错误码），常见的录制相关错误给出中文说明
[[nodiscard]] std::string hresult_text(HRESULT hr);

// 失败时抛 std::runtime_error("<what>失败：<原因>")
void check(HRESULT hr, std::string_view what);

[[nodiscard]] std::wstring to_wide(std::string_view utf8);
[[nodiscard]] std::string to_utf8(std::wstring_view wide);

// 当前时间，单位 100 纳秒。和 WASAPI 数据包里的 QPC 时间戳是同一个时钟，音频和画面靠它对齐
[[nodiscard]] std::int64_t qpc_now_100ns();

// 在当前线程初始化 COM（多线程套间），析构时反初始化。
class ComScope {
public:
    ComScope();
    ~ComScope();
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool initialized_ = false;
};
#else
[[nodiscard]] inline std::int64_t qpc_now_100ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() / 100;
}

class ComScope {
public:
    ComScope() = default;
    ~ComScope() = default;
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};
#endif

}  // namespace mp::win
