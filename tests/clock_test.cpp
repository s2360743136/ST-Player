#include "core/clock.h"

#include <gtest/gtest.h>

#include <cmath>

namespace mp {
namespace {

// 用可手动拨动的假时间源，测试结果和机器快慢无关
class ClockTest : public ::testing::Test {
protected:
    double now_ = 100.0;
    Clock clock_{[this] { return now_; }};
};

TEST_F(ClockTest, IsNaNBeforeFirstSet) {
    EXPECT_TRUE(std::isnan(clock_.get()));
    EXPECT_EQ(clock_.serial(), -1);
}

TEST_F(ClockTest, AdvancesWithRealTime) {
    clock_.set(5.0, 1);
    EXPECT_DOUBLE_EQ(clock_.get(), 5.0);

    now_ += 1.5;
    EXPECT_DOUBLE_EQ(clock_.get(), 6.5);
}

TEST_F(ClockTest, FreezesWhilePausedAndResumesFromFrozenValue) {
    clock_.set(10.0, 0);
    now_ += 2.0;
    clock_.set_paused(true);
    EXPECT_TRUE(clock_.paused());

    now_ += 30.0;  // 暂停期间时间不走
    EXPECT_DOUBLE_EQ(clock_.get(), 12.0);

    clock_.set_paused(false);
    now_ += 1.0;
    EXPECT_DOUBLE_EQ(clock_.get(), 13.0);
}

TEST_F(ClockTest, RepeatedPauseDoesNotShiftTime) {
    clock_.set(0.0, 0);
    clock_.set_paused(true);
    now_ += 5.0;
    clock_.set_paused(true);  // 重复暂停不应把这 5 秒算进去
    clock_.set_paused(false);
    EXPECT_DOUBLE_EQ(clock_.get(), 0.0);
}

TEST_F(ClockTest, SerialMismatchReturnsNaN) {
    clock_.set(3.0, 7);
    EXPECT_DOUBLE_EQ(clock_.get(7), 3.0);
    EXPECT_TRUE(std::isnan(clock_.get(8)));  // seek 之后旧时钟作废
}

TEST_F(ClockTest, ResetClearsValueAndSerial) {
    clock_.set(3.0, 2);
    clock_.reset();
    EXPECT_TRUE(std::isnan(clock_.get()));
    EXPECT_EQ(clock_.serial(), -1);
}

TEST(SteadySecondsTest, IsMonotonic) {
    const double a = steady_seconds();
    const double b = steady_seconds();
    EXPECT_LE(a, b);
}

}  // namespace
}  // namespace mp
