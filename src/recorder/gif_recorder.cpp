#include "recorder/gif_recorder.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include "recorder/screen_capture.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>

#include "core/gif_encoder.h"
#include "core/log.h"

namespace mp {

namespace {

constexpr int kMaxFps = 50;  // GIF 的时间精度是百分之一秒，再高没意义

std::filesystem::path to_path(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

}  // namespace

class GifRecorder::Impl {
public:
    explicit Impl(GifRecordOptions options) : options_(std::move(options)) {
        if (options_.width < 2 || options_.height < 2) {
            throw std::runtime_error("录制区域太小");
        }
        options_.fps = std::clamp(options_.fps, 1, kMaxFps);
        file_.open(to_path(options_.output_path), std::ios::binary | std::ios::trunc);
        if (!file_) {
            throw std::runtime_error("无法创建文件，请检查保存位置是否存在、有没有写入权限");
        }
        encoder_ = std::make_unique<GifEncoder>(options_.width, options_.height,
                                                [this](std::span<const std::uint8_t> data) {
                                                    file_.write(reinterpret_cast<const char*>(data.data()),
                                                                static_cast<std::streamsize>(data.size()));
                                                });
    }

    ~Impl() { stop(); }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void start() {
        if (thread_.joinable()) {
            return;
        }
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        {
            const std::lock_guard lock(mutex_);
            stop_requested_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
        running_ = false;
    }

    [[nodiscard]] bool running() const { return running_; }

    [[nodiscard]] GifRecordStats stats() const {
        const std::lock_guard lock(mutex_);
        return stats_;
    }

    [[nodiscard]] std::string error() const {
        const std::lock_guard lock(mutex_);
        return error_;
    }

    [[nodiscard]] const GifRecordOptions& options() const { return options_; }

private:
    void run();
#if defined(_WIN32)
    void draw_cursor(HDC dc) const;
#endif
    void update_stats(std::int64_t elapsed_ms) {
        const std::lock_guard lock(mutex_);
        stats_ = {static_cast<double>(elapsed_ms) / 1000.0, encoder_->bytes_written(), encoder_->frames_written()};
    }
    void fail(const char* message) {
        const std::lock_guard lock(mutex_);
        if (error_.empty()) {
            error_ = message;
        }
    }

    GifRecordOptions options_;
    std::ofstream file_;
    std::unique_ptr<GifEncoder> encoder_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_requested_ = false;
    std::atomic<bool> running_{false};
    GifRecordStats stats_;
    std::string error_;
};

#if defined(_WIN32)
void GifRecorder::Impl::draw_cursor(HDC dc) const {
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (GetCursorInfo(&cursor) == 0 || (cursor.flags & CURSOR_SHOWING) == 0) {
        return;
    }
    ICONINFO icon{};
    if (GetIconInfo(cursor.hCursor, &icon) == 0) {
        return;
    }
    // 指针位置是热点（箭头尖）所在处，画图标要从左上角画，减掉热点偏移；再换算到录制区域里
    const int x = cursor.ptScreenPos.x - static_cast<int>(icon.xHotspot) - options_.left;
    const int y = cursor.ptScreenPos.y - static_cast<int>(icon.yHotspot) - options_.top;
    DrawIconEx(dc, x, y, cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    if (icon.hbmMask != nullptr) {
        DeleteObject(icon.hbmMask);
    }
    if (icon.hbmColor != nullptr) {
        DeleteObject(icon.hbmColor);
    }
}

void GifRecorder::Impl::run() {
    const int width = options_.width;
    const int height = options_.height;
    const HDC screen = GetDC(nullptr);
    const HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // 自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);

    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto elapsed_ms = [&start] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    };
    if (memory != nullptr && bitmap != nullptr && bits != nullptr) {
        const HGDIOBJ old = SelectObject(memory, bitmap);
        const auto interval = std::chrono::microseconds(1'000'000 / options_.fps);
        auto next = start;
        while (true) {
            BitBlt(memory, 0, 0, width, height, screen, options_.left, options_.top, SRCCOPY | CAPTUREBLT);
            if (options_.draw_cursor) {
                draw_cursor(memory);
            }
            GdiFlush();
            const std::int64_t now_ms = elapsed_ms();
            encoder_->add_frame(
                std::span(static_cast<const std::uint32_t*>(bits), static_cast<std::size_t>(width) * height), width,
                now_ms);
            update_stats(now_ms);
            if (!file_) {
                fail("写入文件失败（磁盘满了？）");
                break;
            }
            if (now_ms >= static_cast<std::int64_t>(options_.max_seconds) * 1000) {
                log_info("GIF 录制到达时长上限 {} 秒，自动停止", options_.max_seconds);
                break;
            }
            // 编码慢了跟不上帧率时不补帧，从现在起往后排：时间戳是真实的，每帧显示时长照样准确
            next = std::max(next + interval, Clock::now());
            std::unique_lock lock(mutex_);
            if (wake_.wait_until(lock, next, [this] { return stop_requested_; })) {
                break;
            }
        }
        SelectObject(memory, old);
    } else {
        fail("创建截屏缓冲失败");
    }
    encoder_->finish(elapsed_ms());
    file_.flush();
    file_.close();
    if (!file_) {
        fail("写入文件失败（磁盘满了？）");
    }
    update_stats(elapsed_ms());
    if (bitmap != nullptr) {
        DeleteObject(bitmap);
    }
    if (memory != nullptr) {
        DeleteDC(memory);
    }
    ReleaseDC(nullptr, screen);
    running_ = false;
}
#else
void GifRecorder::Impl::run() {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto elapsed_ms = [&start] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    };
    try {
        // 找到包含选区左上角的显示器，换算成该显示器相对裁剪区
        std::string screen_dev;
        int rel_x = options_.left;
        int rel_y = options_.top;
        for (const ScreenInfo& s : enumerate_screens()) {
            if (options_.left >= s.left && options_.left < s.left + s.width && options_.top >= s.top &&
                options_.top < s.top + s.height) {
                screen_dev = s.device_name;
                rel_x = options_.left - s.left;
                rel_y = options_.top - s.top;
                break;
            }
        }
        CaptureRegion reg{rel_x, rel_y, options_.width, options_.height};
        ScreenCapture cap(screen_dev, reg, options_.draw_cursor);
        const int cap_w = cap.width();
        const int cap_h = cap.height();
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(cap_w) * cap_h * 4);
        std::vector<std::uint32_t> frame_u32(static_cast<std::size_t>(options_.width) * options_.height, 0xFF000000U);

        const auto interval = std::chrono::microseconds(1'000'000 / options_.fps);
        auto next = start;
        while (true) {
            cap.grab(buf.data());
            const int copy_w = std::min(cap_w, options_.width);
            const int copy_h = std::min(cap_h, options_.height);
            for (int y = 0; y < copy_h; ++y) {
                std::memcpy(frame_u32.data() + static_cast<std::size_t>(y) * options_.width,
                            buf.data() + static_cast<std::size_t>(y) * cap_w * 4,
                            static_cast<std::size_t>(copy_w) * 4);
            }
            const std::int64_t now_ms = elapsed_ms();
            encoder_->add_frame(frame_u32, options_.width, now_ms);
            update_stats(now_ms);
            if (!file_) {
                fail("写入文件失败（磁盘满了？）");
                break;
            }
            if (now_ms >= static_cast<std::int64_t>(options_.max_seconds) * 1000) {
                log_info("GIF 录制到达时长上限 {} 秒，自动停止", options_.max_seconds);
                break;
            }
            next = std::max(next + interval, Clock::now());
            std::unique_lock lock(mutex_);
            if (wake_.wait_until(lock, next, [this] { return stop_requested_; })) {
                break;
            }
        }
    } catch (const std::exception& e) {
        fail(e.what());
    }
    encoder_->finish(elapsed_ms());
    file_.flush();
    file_.close();
    update_stats(elapsed_ms());
    running_ = false;
}
#endif

GifRecorder::GifRecorder(GifRecordOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}

GifRecorder::~GifRecorder() = default;

void GifRecorder::start() { impl_->start(); }

void GifRecorder::stop() { impl_->stop(); }

bool GifRecorder::running() const { return impl_->running(); }

GifRecordStats GifRecorder::stats() const { return impl_->stats(); }

std::string GifRecorder::error() const { return impl_->error(); }

const GifRecordOptions& GifRecorder::options() const { return impl_->options(); }

}  // namespace mp
