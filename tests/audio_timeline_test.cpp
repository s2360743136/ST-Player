#include "core/audio_timeline.h"

#include <gtest/gtest.h>

#include <vector>

namespace mp {
namespace {

// 单声道、容差 2 帧，数值好算
constexpr int kChannels = 1;
constexpr std::int64_t kTolerance = 2;

std::vector<float> mixed(const AudioTimeline& timeline, std::int64_t from, std::int64_t frames) {
    std::vector<float> out(static_cast<std::size_t>(frames * kChannels), 0.0f);
    timeline.mix_into(from, frames, out.data());
    return out;
}

TEST(AudioTimelineTest, ContiguousWritesAreConcatenated) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 2, 3};
    const float b[] = {4, 5};
    timeline.write(0, a, 3);
    timeline.write(3, b, 2);
    EXPECT_EQ(timeline.end(), 5);
    EXPECT_EQ(mixed(timeline, 0, 5), (std::vector<float>{1, 2, 3, 4, 5}));
}

TEST(AudioTimelineTest, SmallJitterIsAbsorbed) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 2, 3};
    const float b[] = {4, 5};
    timeline.write(0, a, 3);
    timeline.write(5, b, 2);  // 比末尾晚 2 帧，在容差内：接在末尾，不插静音
    EXPECT_EQ(mixed(timeline, 0, 5), (std::vector<float>{1, 2, 3, 4, 5}));
}

TEST(AudioTimelineTest, LargeGapIsFilledWithSilence) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 2};
    const float b[] = {7, 8};
    timeline.write(0, a, 2);
    timeline.write(6, b, 2);  // 空了 4 帧，超出容差：补静音
    EXPECT_EQ(timeline.end(), 8);
    EXPECT_EQ(mixed(timeline, 0, 8), (std::vector<float>{1, 2, 0, 0, 0, 0, 7, 8}));
}

TEST(AudioTimelineTest, OverlapIsDropped) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 2, 3, 4, 5, 6};
    const float b[] = {9, 9, 9, 9, 7, 8};
    timeline.write(0, a, 6);
    timeline.write(0, b, 6);  // 比末尾早 6 帧：前 6 帧重叠……全部丢弃
    EXPECT_EQ(timeline.end(), 6);
    const float c[] = {9, 9, 10, 11};
    timeline.write(2, c, 4);  // 早 4 帧，超出容差：前 4 帧重叠丢弃 → 只剩 0 帧可写
    EXPECT_EQ(timeline.end(), 6);
    EXPECT_EQ(mixed(timeline, 0, 6), (std::vector<float>{1, 2, 3, 4, 5, 6}));
}

TEST(AudioTimelineTest, DataBeforeRecordingStartIsDropped) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {9, 9, 9, 1, 2};
    timeline.write(-3, a, 5);  // 开始录制前 3 帧的数据不要
    EXPECT_EQ(timeline.end(), 2);
    EXPECT_EQ(mixed(timeline, 0, 2), (std::vector<float>{1, 2}));
}

TEST(AudioTimelineTest, MixAddsOnTopAndTreatsMissingAsSilence) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 1};
    timeline.write(0, a, 2);
    std::vector<float> out{0.5f, 0.5f, 0.5f, 0.5f};
    timeline.mix_into(0, 4, out.data());  // 只有前 2 帧有数据
    EXPECT_EQ(out, (std::vector<float>{1.5f, 1.5f, 0.5f, 0.5f}));
}

TEST(AudioTimelineTest, DiscardAndLateWrites) {
    AudioTimeline timeline(kChannels, kTolerance);
    const float a[] = {1, 2, 3, 4};
    timeline.write(0, a, 4);
    timeline.discard_before(3);
    EXPECT_EQ(timeline.begin(), 3);
    EXPECT_EQ(mixed(timeline, 0, 4), (std::vector<float>{0, 0, 0, 4}));

    // 混音位置已经越过了数据末尾（这一路断了一阵）：清空并对齐到混音位置
    timeline.discard_before(10);
    EXPECT_EQ(timeline.begin(), 10);
    EXPECT_EQ(timeline.end(), 10);
    const float late[] = {5, 6};
    timeline.write(4, late, 2);  // 迟到的数据落在已混过的位置：丢弃
    EXPECT_EQ(timeline.end(), 10);
    const float fresh[] = {7, 8};
    timeline.write(10, fresh, 2);
    EXPECT_EQ(mixed(timeline, 10, 2), (std::vector<float>{7, 8}));
}

TEST(AudioTimelineTest, StereoFramesKeepChannelsTogether) {
    AudioTimeline timeline(2, kTolerance);
    const float a[] = {1, -1, 2, -2};
    timeline.write(0, a, 2);
    const float b[] = {5, -5};
    timeline.write(6, b, 1);  // 补 4 帧静音（8 个采样）
    std::vector<float> out(14, 0.0f);
    timeline.mix_into(0, 7, out.data());
    EXPECT_EQ(out, (std::vector<float>{1, -1, 2, -2, 0, 0, 0, 0, 0, 0, 0, 0, 5, -5}));
}

TEST(AudioTimelineTest, RejectsInvalidChannels) { EXPECT_THROW(AudioTimeline(0, 1), std::invalid_argument); }

}  // namespace
}  // namespace mp
