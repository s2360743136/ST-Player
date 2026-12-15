#include "core/clock.h"

#include <chrono>
#include <limits>
#include <utility>

namespace mp {

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
}  // namespace

double steady_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

Clock::Clock(TimeSource now) : now_(std::move(now)), pts_(kNaN) {}

void Clock::set(double pts, int serial) {
    std::lock_guard lock(mutex_);
    pts_ = pts;
    last_updated_ = now_();
    serial_ = serial;
}

double Clock::get() const {
    std::lock_guard lock(mutex_);
    return get_locked();
}

double Clock::get(int expected_serial) const {
    std::lock_guard lock(mutex_);
    return serial_ == expected_serial ? get_locked() : kNaN;
}

int Clock::serial() const {
    std::lock_guard lock(mutex_);
    return serial_;
}

void Clock::set_paused(bool paused) {
    std::lock_guard lock(mutex_);
    if (paused == paused_) {
        return;
    }
    // 先把走过的时间折算进 pts_，再切换状态，这样暂停/恢复都不会跳变
    pts_ = get_locked();
    last_updated_ = now_();
    paused_ = paused;
}

bool Clock::paused() const {
    std::lock_guard lock(mutex_);
    return paused_;
}

void Clock::reset() {
    std::lock_guard lock(mutex_);
    pts_ = kNaN;
    serial_ = -1;
}

double Clock::get_locked() const {
    if (paused_) {
        return pts_;
    }
    // NaN 参与运算仍是 NaN，未设置的时钟自然返回 NaN
    return pts_ + (now_() - last_updated_);
}

}  // namespace mp
