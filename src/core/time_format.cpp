#include "core/time_format.h"

#include <cmath>
#include <format>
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

// 整段解析成非负十进制数（兼容尚未实装浮点 std::from_chars 的旧版 Apple libc++，且不受系统 locale 影响）
std::optional<double> parse_number(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    bool has_digit = false;
    bool has_dot = false;
    double int_part = 0.0;
    double frac_part = 0.0;
    double frac_scale = 0.1;
    for (const char ch : text) {
        if (ch >= '0' && ch <= '9') {
            has_digit = true;
            const auto d = static_cast<double>(ch - '0');
            if (!has_dot) {
                int_part = int_part * 10.0 + d;
            } else {
                frac_part += d * frac_scale;
                frac_scale *= 0.1;
            }
        } else if (ch == '.' && !has_dot) {
            has_dot = true;
        } else {
            return std::nullopt;
        }
    }
    const double value = int_part + frac_part;
    if (!has_digit || !std::isfinite(value) || value < 0.0) {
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
