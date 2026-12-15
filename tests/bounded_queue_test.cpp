#include "core/bounded_queue.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

namespace mp {
namespace {

using namespace std::chrono_literals;

TEST(BoundedQueueTest, RejectsZeroCapacity) {
    EXPECT_THROW(BoundedQueue<int>(0), std::invalid_argument);
}

TEST(BoundedQueueTest, PopsInFifoOrder) {
    BoundedQueue<int> queue(4);
    ASSERT_TRUE(queue.push(1));
    ASSERT_TRUE(queue.push(2));
    ASSERT_TRUE(queue.push(3));

    EXPECT_EQ(queue.size(), 3U);
    EXPECT_EQ(queue.pop(), 1);
    EXPECT_EQ(queue.try_pop(), 2);
    EXPECT_EQ(queue.pop(), 3);
    EXPECT_TRUE(queue.empty());
    EXPECT_EQ(queue.try_pop(), std::nullopt);
}

TEST(BoundedQueueTest, SupportsMoveOnlyTypes) {
    // 视频帧用 unique_ptr 管理，队列必须支持只能移动的类型
    BoundedQueue<std::unique_ptr<int>> queue(2);
    ASSERT_TRUE(queue.push(std::make_unique<int>(42)));
    auto value = queue.pop();
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(**value, 42);
}

TEST(BoundedQueueTest, TryPushFailsWhenFullAndKeepsValue) {
    BoundedQueue<std::unique_ptr<int>> queue(1);
    auto first = std::make_unique<int>(1);
    ASSERT_TRUE(queue.try_push(first));
    EXPECT_EQ(first, nullptr);  // 成功时被移走

    auto second = std::make_unique<int>(2);
    EXPECT_FALSE(queue.try_push(second));  // 满了，不阻塞
    ASSERT_NE(second, nullptr);            // 失败时原样保留，调用方可以回收
    EXPECT_EQ(*second, 2);

    queue.close();
    EXPECT_FALSE(queue.try_push(second));
    EXPECT_NE(second, nullptr);
}

TEST(BoundedQueueTest, PushBlocksWhenFullUntilConsumerPops) {
    BoundedQueue<int> queue(1);
    ASSERT_TRUE(queue.push(1));

    std::atomic<bool> pushed{false};
    std::thread producer([&] {
        queue.push(2);  // 队列已满，这里应该阻塞
        pushed = true;
    });

    // 50ms 足够让生产者跑到 push 并进入等待；不能证明"永远阻塞"，但能抓住不阻塞的实现
    std::this_thread::sleep_for(50ms);
    EXPECT_FALSE(pushed);

    EXPECT_EQ(queue.pop(), 1);
    producer.join();
    EXPECT_TRUE(pushed);
    EXPECT_EQ(queue.pop(), 2);
}

TEST(BoundedQueueTest, CloseWakesBlockedConsumerAndProducer) {
    BoundedQueue<int> empty_queue(1);
    std::thread consumer([&] { EXPECT_EQ(empty_queue.pop(), std::nullopt); });

    BoundedQueue<int> full_queue(1);
    ASSERT_TRUE(full_queue.push(1));
    std::thread producer([&] { EXPECT_FALSE(full_queue.push(2)); });

    std::this_thread::sleep_for(20ms);
    empty_queue.close();
    full_queue.close();
    consumer.join();
    producer.join();

    EXPECT_TRUE(full_queue.closed());
    EXPECT_FALSE(full_queue.push(3));
    EXPECT_EQ(full_queue.try_pop(), std::nullopt);
}

TEST(BoundedQueueTest, ClearUnblocksProducer) {
    BoundedQueue<int> queue(1);
    ASSERT_TRUE(queue.push(1));
    std::thread producer([&] { EXPECT_TRUE(queue.push(2)); });

    std::this_thread::sleep_for(20ms);
    queue.clear();
    producer.join();
    EXPECT_EQ(queue.pop(), 2);
}

TEST(BoundedQueueTest, TransfersAllItemsBetweenThreads) {
    constexpr int kCount = 10000;
    BoundedQueue<int> queue(8);

    std::thread producer([&] {
        for (int i = 0; i < kCount; ++i) {
            queue.push(i);
        }
    });

    std::vector<int> received;
    received.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        received.push_back(*queue.pop());
    }
    producer.join();

    for (int i = 0; i < kCount; ++i) {
        ASSERT_EQ(received[static_cast<std::size_t>(i)], i);
    }
}

}  // namespace
}  // namespace mp
