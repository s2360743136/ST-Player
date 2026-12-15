#pragma once

#include <string_view>

namespace mp {

// 比较两个版本号（检查更新时用）：按点分成几段数字逐段比，缺的段当 0。
//   "0.10.0" 比 "0.9.3" 新；"1.2" 和 "1.2.0" 一样
// 返回负数、0、正数分别表示 a 比 b 旧、一样、新。每段只看开头的数字（"0-beta" 当 0），没有数字的段当 0
[[nodiscard]] int compare_versions(std::string_view a, std::string_view b);

// 是不是发布用的版本号：两到四段纯数字，如 "0.2.0"（更新清单里的版本号要满足这个才认）
[[nodiscard]] bool is_release_version(std::string_view version);

}  // namespace mp
