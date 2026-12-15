#include "core/version_compare.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(CompareVersionsTest, ComparesSegmentsAsNumbers) {
    EXPECT_GT(compare_versions("0.10.0", "0.9.3"), 0);  // 按数字比，不按字符串比
    EXPECT_LT(compare_versions("0.1.0", "0.2.0"), 0);
    EXPECT_LT(compare_versions("1.9.9", "2.0.0"), 0);
    EXPECT_EQ(compare_versions("0.2.0", "0.2.0"), 0);
}

TEST(CompareVersionsTest, MissingSegmentsCountAsZero) {
    EXPECT_EQ(compare_versions("1.2", "1.2.0"), 0);
    EXPECT_GT(compare_versions("1.2.1", "1.2"), 0);
    EXPECT_LT(compare_versions("1", "1.0.1"), 0);
}

TEST(CompareVersionsTest, NonNumericPartsCountAsZero) {
    EXPECT_EQ(compare_versions("1.0-beta", "1.0"), 0);  // 只看每段开头的数字
    EXPECT_EQ(compare_versions("", "0.0"), 0);
    EXPECT_LT(compare_versions("abc", "0.0.1"), 0);
}

TEST(IsReleaseVersionTest, AcceptsTwoToFourNumericSegments) {
    EXPECT_TRUE(is_release_version("0.2"));
    EXPECT_TRUE(is_release_version("0.2.0"));
    EXPECT_TRUE(is_release_version("1.2.3.4"));
}

TEST(IsReleaseVersionTest, RejectsEverythingElse) {
    EXPECT_FALSE(is_release_version(""));
    EXPECT_FALSE(is_release_version("1"));
    EXPECT_FALSE(is_release_version("1.2.3.4.5"));
    EXPECT_FALSE(is_release_version("1..2"));
    EXPECT_FALSE(is_release_version("1.2."));
    EXPECT_FALSE(is_release_version("1.2.0-beta"));
    EXPECT_FALSE(is_release_version("v1.2"));
    EXPECT_FALSE(is_release_version("1.1234567"));  // 一段太长
}

}  // namespace
}  // namespace mp
