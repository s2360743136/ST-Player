#include "media/packet_queue.h"

#include <utility>

namespace mp {

void PacketQueue::put(av::PacketPtr packet) {
    {
        std::lock_guard lock(mutex_);
        if (aborted_) {
            return;
        }
        bytes_ += packet ? packet->size : 0;
        // serial 在锁内读取，保证 flush 之后放入的包一定带新 serial
        items_.push_back({std::move(packet), serial_.load(std::memory_order_relaxed)});
    }
    cv_.notify_one();
}

std::optional<PacketItem> PacketQueue::get() {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [this] { return aborted_ || !items_.empty(); });
    if (aborted_) {
        return std::nullopt;
    }
    PacketItem item = std::move(items_.front());
    items_.pop_front();
    bytes_ -= item.packet ? item.packet->size : 0;
    return item;
}

int PacketQueue::flush() {
    std::lock_guard lock(mutex_);
    items_.clear();
    bytes_ = 0;
    return serial_.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void PacketQueue::abort() {
    {
        std::lock_guard lock(mutex_);
        aborted_ = true;
        items_.clear();
        bytes_ = 0;
    }
    cv_.notify_all();
}

std::size_t PacketQueue::count() const {
    std::lock_guard lock(mutex_);
    return items_.size();
}

std::int64_t PacketQueue::bytes() const {
    std::lock_guard lock(mutex_);
    return bytes_;
}

}  // namespace mp
