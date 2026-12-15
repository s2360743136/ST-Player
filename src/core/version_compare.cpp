#include "core/version_compare.h"

#include <algorithm>
#include <charconv>
#include <cstddef>

namespace mp {

namespace {

// 取出第 index 段开头的数字（没有这一段、开头不是数字都当 0）
unsigned long long segment(std::string_view version, std::size_t index) {
    for (std::size_t i = 0; i < index; ++i) {
        const std::size_t dot = version.find('.');
        if (dot == std::string_view::npos) {
            return 0;
        }
        version.remove_prefix(dot + 1);
    }
    unsigned long long value = 0;
    std::from_chars(version.data(), version.data() + version.size(), value);  // 读不出数字时 value 保持 0
    return value;
}

std::size_t segment_count(std::string_view version) {
    return static_cast<std::size_t>(std::ranges::count(version, '.')) + 1;
}

}  // namespace

int compare_versions(std::string_view a, std::string_view b) {
    const std::size_t count = std::max(segment_count(a), segment_count(b));
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned long long left = segment(a, i);
        const unsigned long long right = segment(b, i);
        if (left != right) {
            return left < right ? -1 : 1;
        }
    }
    return 0;
}

bool is_release_version(std::string_view version) {
    constexpr std::size_t kMaxSegmentDigits = 6;  // 一段最多 6 位数字，足够用，也防止溢出
    std::size_t segments = 0;
    while (true) {
        const std::size_t dot = version.find('.');
        const std::string_view part = version.substr(0, dot);
        if (part.empty() || part.size() > kMaxSegmentDigits ||
            !std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; })) {
            return false;
        }
        ++segments;
        if (dot == std::string_view::npos) {
            break;
        }
        version.remove_prefix(dot + 1);
    }
    return segments >= 2 && segments <= 4;
}

}  // namespace mp
