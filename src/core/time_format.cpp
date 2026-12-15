#include "core/time_format.h"

#include <charconv>
#include <cmath>
#include <format>
#include <system_error>
#include <vector>

namespace mp {

std::string format_duration(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) {
        return "--:--";
    }
    const auto total = static_cast<long long>(seconds);  // 向下取整，进度不会"提前"显示
    const long long hours = total / 3600;
    const long long minutes = (total % 3600) / 60;
    const long long secs = total % 60;
    if (hours > 0) {
        return std::format("{}:{:02}:{:02}", hours, minutes, secs);
    }
    return std::format("{:02}:{:02}", minutes, secs);
}

namespace {

// 整段解析成非负数，有多余字符就算失败
std::optional<double> parse_number(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    double value = 0.0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || !std::isfinite(value) || value < 0.0) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

std::optional<double> parse_time_spec(std::string_view text) {
    std::vector<std::string_view> parts;
    std::size_t begin = 0;
    while (true) {
        const auto colon = text.find(':', begin);
        parts.push_back(text.substr(begin, colon - begin));
        if (colon == std::string_view::npos) {
            break;
        }
        begin = colon + 1;
    }
    if (parts.size() > 3) {
        return std::nullopt;
    }

    double total = 0.0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto value = parse_number(parts[i]);
        if (!value) {
            return std::nullopt;
        }
        // 只有第一段可以超过 59，例如 "90:00" 表示 90 分钟；后面的分、秒段必须 < 60
        if (i > 0 && *value >= 60.0) {
            return std::nullopt;
        }
        total = total * 60.0 + *value;
    }
    return total;
}

}  // namespace mp
