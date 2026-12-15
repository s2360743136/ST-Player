#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace mp {

// 把秒数格式化成播放器常见的显示形式：
//   75.4  -> "01:15"
//   3725  -> "1:02:05"
//   NaN / 负数 -> "--:--"
[[nodiscard]] std::string format_duration(double seconds);

// 解析命令行里的时间：支持 "90"、"1.5"、"1:30"、"01:02:03"，非法输入返回 nullopt
[[nodiscard]] std::optional<double> parse_time_spec(std::string_view text);

}  // namespace mp
