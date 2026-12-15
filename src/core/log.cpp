#include "core/log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <exception>
#include <mutex>

namespace mp {

namespace {

std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_output_mutex;
std::FILE* g_file = nullptr;  // 日志文件（set_log_file 打开），没有为空；受 g_output_mutex 保护

constexpr std::string_view level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "debug";
        case LogLevel::Info: return "info";
        case LogLevel::Warn: return "warn";
        case LogLevel::Error: return "error";
    }
    return "?";
}

}  // namespace

void set_log_level(LogLevel level) { g_level.store(level, std::memory_order_relaxed); }

void set_log_file(const std::filesystem::path& path, std::uintmax_t max_bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (std::filesystem::file_size(path, ec) > max_bytes && !ec) {
        std::filesystem::path old = path;
        old += ".1";
        std::filesystem::rename(path, old, ec);  // 太大了：旧的留一份，重新开始
    }
    std::lock_guard lock(g_output_mutex);
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
#if defined(_WIN32)
    g_file = _wfopen(path.c_str(), L"ab");  // 中文用户名的路径要用宽字符打开
#else
    g_file = std::fopen(path.c_str(), "ab");
#endif
}

bool log_enabled(LogLevel level) { return level >= g_level.load(std::memory_order_relaxed); }

void log_message(LogLevel level, std::string_view message) {
    using namespace std::chrono;
    const auto now = floor<milliseconds>(system_clock::now());
    std::string line;
    std::string date_prefix;
#if defined(_WIN32)
    // 只显示本地时间的时分秒毫秒；拿不到时区数据库时退回 UTC
    milliseconds since_midnight{};
    try {
        const auto local = current_zone()->to_local(now);
        since_midnight = local - floor<days>(local);
    } catch (const std::exception&) {
        since_midnight = now - floor<days>(now);
    }
    line = std::format("[{:%T}] [{}] {}\n", hh_mm_ss{since_midnight}, level_name(level), message);
    date_prefix = std::format("{:%m-%d}", floor<days>(now));
#else
    const auto secs = floor<seconds>(now);
    const auto ms = static_cast<int>((now - secs).count());
    const std::time_t tt = system_clock::to_time_t(secs);
    std::tm tm_local{};
    localtime_r(&tt, &tm_local);
    line = std::format("[{:02d}:{:02d}:{:02d}.{:03d}] [{}] {}\n", tm_local.tm_hour, tm_local.tm_min, tm_local.tm_sec, ms,
                       level_name(level), message);
    date_prefix = std::format("{:02d}-{:02d}", tm_local.tm_mon + 1, tm_local.tm_mday);
#endif

    std::lock_guard lock(g_output_mutex);
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
    if (g_file != nullptr) {
        // 文件里带上日期：控制台一次只看一次运行，文件会跨好几天
        const std::string dated = std::format("{} {}", date_prefix, line);
        std::fwrite(dated.data(), 1, dated.size(), g_file);
        std::fflush(g_file);  // 闪退前写的也要留下
    }
}

}  // namespace mp
