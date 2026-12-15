#pragma once

#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "mediaplayer/options.h"

namespace mp {

// 命令行解析后要做的事：正常播放，或只打印帮助/版本后退出。
// Quit：让已经在运行的播放器退出（--quit）。安装程序升级、卸载前用它关掉托盘里的播放器，
// 否则 exe 和 DLL 被占用，既覆盖不了也删不掉
enum class CliAction { Play, ShowHelp, ShowVersion, Quit };

struct CliResult {
    CliAction action = CliAction::Play;
    Options options;
};

// 解析命令行参数（不含 argv[0]）。出错时返回可以直接展示给用户的错误信息。
[[nodiscard]] std::expected<CliResult, std::string> parse_command_line(
    std::span<const std::string_view> args);

// 帮助文本，program_name 一般传 argv[0] 的文件名部分
[[nodiscard]] std::string usage_text(std::string_view program_name);

}  // namespace mp
