#include "core/time_format.h"

#include <gtest/gtest.h>

#include <limits>

namespace mp {
namespace {

TEST(FormatDurationTest, FormatsMinutesAndSeconds) {
    EXPECT_EQ(format_duration(0.0), "00:00");
    EXPECT_EQ(format_duration(75.9), "01:15");  // 向下取整
    EXPECT_EQ(format_duration(3599.0), "59:59");
}

TEST(FormatDurationTest, AddsHoursWhenNeeded) {
    EXPECT_EQ(format_duration(3600.0), "1:00:00");
    EXPECT_EQ(format_duration(3725.0), "1:02:05");
    EXPECT_EQ(format_duration(36000.0), "10:00:00");
}

TEST(FormatDurationTest, UnknownValuesShowPlaceholder) {
    EXPECT_EQ(format_duration(std::numeric_limits<double>::quiet_NaN()), "--:--");
    EXPECT_EQ(format_duration(std::numeric_limits<double>::infinity()), "--:--");
    EXPECT_EQ(format_duration(-1.0), "--:--");
}

TEST(ParseTimeSpecTest, AcceptsPlainSeconds) {
    EXPECT_EQ(parse_time_spec("90"), 90.0);
    EXPECT_EQ(parse_time_spec("1.5"), 1.5);
    EXPECT_EQ(parse_time_spec("0"), 0.0);
}

TEST(ParseTimeSpecTest, AcceptsColonSeparatedForms) {
    EXPECT_EQ(parse_time_spec("1:30"), 90.0);
    EXPECT_EQ(parse_time_spec("01:02:03"), 3723.0);
    EXPECT_EQ(parse_time_spec("90:00"), 5400.0);  // 第一段可以超过 59
    EXPECT_EQ(parse_time_spec("0:00:01.5"), 1.5);
}

TEST(ParseTimeSpecTest, RejectsInvalidInput) {
    EXPECT_EQ(parse_time_spec(""), std::nullopt);
    EXPECT_EQ(parse_time_spec("abc"), std::nullopt);
    EXPECT_EQ(parse_time_spec("-5"), std::nullopt);
    EXPECT_EQ(parse_time_spec("1:60"), std::nullopt);  // 秒段必须 < 60
    EXPECT_EQ(parse_time_spec("1::2"), std::nullopt);
    EXPECT_EQ(parse_time_spec("1:2:3:4"), std::nullopt);
    EXPECT_EQ(parse_time_spec("12s"), std::nullopt);
}

}  // namespace
}  // namespace mp
