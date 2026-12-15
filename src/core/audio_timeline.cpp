#include "core/audio_timeline.h"

#include <algorithm>
#include <stdexcept>

namespace mp {

AudioTimeline::AudioTimeline(int channels, std::int64_t jitter_tolerance)
    : channels_(channels), tolerance_(jitter_tolerance) {
    if (channels_ <= 0) {
        throw std::invalid_argument("声道数必须大于 0");
    }
}

void AudioTimeline::write(std::int64_t index, const float* data, std::int64_t frames) {
    if (frames <= 0) {
        return;
    }
    if (index >= end_ - tolerance_ && index <= end_ + tolerance_) {
        index = end_;  // 时间戳的小抖动：当作连续数据
    } else if (index > end_) {
        // 中间有空档（如回环录制期间电脑没声音）：补静音
        samples_.resize(samples_.size() + static_cast<std::size_t>((index - end_) * channels_), 0.0f);
        end_ = index;
    }

    // 早于已写入末尾的部分是重叠，丢弃（含"已经混过"的部分）
    if (index < end_) {
        const std::int64_t skip = end_ - index;
        if (skip >= frames) {
            return;
        }
        data += skip * channels_;
        frames -= skip;
    }
    samples_.insert(samples_.end(), data, data + frames * channels_);
    end_ += frames;
}

void AudioTimeline::mix_into(std::int64_t from, std::int64_t frames, float* out) const {
    // 只有 [begin_, end_) 有数据，求它和请求区间的交集
    const std::int64_t first = std::max(from, begin_);
    const std::int64_t last = std::min(from + frames, end_);
    if (first >= last) {
        return;
    }
    const float* src = samples_.data() + (first - begin_) * channels_;
    float* dst = out + (first - from) * channels_;
    const std::int64_t count = (last - first) * channels_;
    for (std::int64_t i = 0; i < count; ++i) {
        dst[i] += src[i];
    }
}

void AudioTimeline::discard_before(std::int64_t index) {
    if (index <= begin_) {
        return;
    }
    if (index >= end_) {
        // 全部混完了（或这一路一直没数据）：清空，并把末尾推到 index，之后的写入按 index 对齐
        samples_.clear();
        begin_ = index;
        end_ = index;
        return;
    }
    samples_.erase(samples_.begin(), samples_.begin() + (index - begin_) * channels_);
    begin_ = index;
}

}  // namespace mp
