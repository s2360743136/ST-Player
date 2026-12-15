#pragma once

#include <cstdint>
#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

namespace mp {

enum class LogLevel { Debug = 0, Info, Warn, Error };

void set_log_level(LogLevel level);
[[nodiscard]] bool log_enabled(LogLevel level);

// 线程安全地输出一行日志到 stderr，自动加时间和级别前缀；设了日志文件时同时写进文件
void log_message(LogLevel level, std::string_view message);

// 日志同时写进这个文件（追加）。双击启动的程序没有控制台，stderr 的内容就丢了，出了问题只能看文件。
// 文件超过 max_bytes 时改名成 "原名.1"（覆盖旧的）再重新开一个，最多占两份的空间。打不开文件时只写 stderr
void set_log_file(const std::filesystem::path& path, std::uintmax_t max_bytes = 2 * 1024 * 1024);

// 先判断级别再格式化，关掉的级别不付格式化的开销
template <typename... Args>
void log(LogLevel level, std::format_string<Args...> fmt, Args&&... args) {
    if (log_enabled(level)) {
        log_message(level, std::format(fmt, std::forward<Args>(args)...));
    }
}

template <typename... Args>
void log_debug(std::format_string<Args...> fmt, Args&&... args) {
    log(LogLevel::Debug, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void log_info(std::format_string<Args...> fmt, Args&&... args) {
    log(LogLevel::Info, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void log_warn(std::format_string<Args...> fmt, Args&&... args) {
    log(LogLevel::Warn, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void log_error(std::format_string<Args...> fmt, Args&&... args) {
    log(LogLevel::Error, fmt, std::forward<Args>(args)...);
}

}  // namespace mp
