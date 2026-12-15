#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace mp {

// 有界阻塞队列：解码线程（生产者）和输出端（消费者）之间传递解码后的帧。
// 容量限制让解码线程不会无限超前，从而控制内存占用。
// close() 之后所有等待立即返回，用于停止播放时唤醒被阻塞的线程。
template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity) : capacity_(capacity) {
        if (capacity_ == 0) {
            throw std::invalid_argument("BoundedQueue 容量必须大于 0");
        }
    }

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;

    // 阻塞直到有空位；队列已关闭时返回 false，value 被丢弃
    bool push(T value) {
        std::unique_lock lock(mutex_);
        not_full_.wait(lock, [this] { return closed_ || items_.size() < capacity_; });
        if (closed_) {
            return false;
        }
        items_.push_back(std::move(value));
        not_empty_.notify_one();
        return true;
    }

    // 不阻塞：有空位就把 value 移进队列并返回 true；队列满或已关闭返回 false，value 原样保留。
    // 用于实时采集：下游跟不上时宁可丢掉这一份，也不能卡住采集线程。
    bool try_push(T& value) {
        std::lock_guard lock(mutex_);
        if (closed_ || items_.size() >= capacity_) {
            return false;
        }
        items_.push_back(std::move(value));
        not_empty_.notify_one();
        return true;
    }

    // 阻塞直到有元素；队列关闭后返回 nullopt（剩余元素不再交付）
    std::optional<T> pop() {
        std::unique_lock lock(mutex_);
        not_empty_.wait(lock, [this] { return closed_ || !items_.empty(); });
        if (closed_) {
            return std::nullopt;
        }
        return take_front_locked();
    }

    // 不阻塞：没有元素或已关闭时返回 nullopt。音频回调线程里只能用这个。
    std::optional<T> try_pop() {
        std::lock_guard lock(mutex_);
        if (closed_ || items_.empty()) {
            return std::nullopt;
        }
        return take_front_locked();
    }

    // 清空现有元素并唤醒等待空位的生产者（不改变关闭状态）
    void clear() {
        std::lock_guard lock(mutex_);
        items_.clear();
        not_full_.notify_all();
    }

    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        not_empty_.notify_all();
        not_full_.notify_all();
    }

    [[nodiscard]] bool closed() const {
        std::lock_guard lock(mutex_);
        return closed_;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lock(mutex_);
        return items_.size();
    }

    [[nodiscard]] bool empty() const { return size() == 0; }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

private:
    // 调用方必须已持有锁且确认非空
    T take_front_locked() {
        T value = std::move(items_.front());
        items_.pop_front();
        not_full_.notify_one();
        return value;
    }

    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;
    std::deque<T> items_;
    bool closed_ = false;
};

}  // namespace mp
