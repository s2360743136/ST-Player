#include "mediaplayer/cli.h"

#include <charconv>
#include <format>
#include <optional>
#include <system_error>

#include "core/time_format.h"

namespace mp {

namespace {

// 把 "--volume=80" 拆成 ("--volume", "80")；没有等号时 value 为空
struct SplitOption {
    std::string_view name;
    std::optional<std::string_view> inline_value;
};

SplitOption split_option(std::string_view arg) {
    if (arg.starts_with("--")) {
        if (const auto eq = arg.find('='); eq != std::string_view::npos) {
            return {arg.substr(0, eq), arg.substr(eq + 1)};
        }
    }
    return {arg, std::nullopt};
}

std::optional<int> parse_int(std::string_view text) {
    int value = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || text.empty()) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

std::expected<CliResult, std::string> parse_command_line(std::span<const std::string_view> args) {
    CliResult result;
    Options& opts = result.options;
    bool options_ended = false;  // 遇到 "--" 后其余参数一律当文件名

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];

        if (options_ended || !arg.starts_with('-') || arg == "-") {
            if (!opts.input.empty()) {
                return std::unexpected(std::format("只能指定一个输入文件，多余的参数：{}", arg));
            }
            opts.input = std::string(arg);
            continue;
        }

        const auto [name, inline_value] = split_option(arg);

        // 取选项的值：既支持 "--volume 80" 也支持 "--volume=80"
        auto take_value = [&]() -> std::expected<std::string_view, std::string> {
            if (inline_value) {
                return *inline_value;
            }
            if (i + 1 >= args.size()) {
                return std::unexpected(std::format("选项 {} 缺少参数值", name));
            }
            return args[++i];
        };

        if (name == "--") {
            options_ended = true;
        } else if (name == "-h" || name == "--help") {
            result.action = CliAction::ShowHelp;
            return result;  // 帮助优先，后面写错了也不报错
        } else if (name == "-V" || name == "--version") {
            result.action = CliAction::ShowVersion;
            return result;
        } else if (name == "--quit") {
            // 和帮助一样立即返回：这是安装程序发的，后面跟了什么都不能让它报错、改成弹窗口
            result.action = CliAction::Quit;
            return result;
        } else if (name == "--volume") {
            auto text = take_value();
            if (!text) {
                return std::unexpected(text.error());
            }
            const auto volume = parse_int(*text);
            if (!volume || *volume < 0 || *volume > 100) {
                return std::unexpected(std::format("音量必须是 0~100 的整数：{}", *text));
            }
            opts.volume = *volume;
        } else if (name == "-s" || name == "--start") {
            auto text = take_value();
            if (!text) {
                return std::unexpected(text.error());
            }
            const auto seconds = parse_time_spec(*text);
            if (!seconds) {
                return std::unexpected(
                    std::format("无法识别的起播时间：{}（示例：90、1:30、01:02:03）", *text));
            }
            opts.start_seconds = *seconds;
        } else if (name == "-l" || name == "--loop") {
            opts.loop = true;
        } else if (name == "--auto-exit") {
            opts.auto_exit = true;
        } else if (name == "--no-audio") {
            opts.disable_audio = true;
        } else if (name == "--no-video") {
            opts.disable_video = true;
        } else if (name == "-f" || name == "--fullscreen") {
            opts.fullscreen = true;
        } else if (name == "-v" || name == "--verbose") {
            opts.verbose = true;
        } else if (name == "--tray") {
            opts.start_in_tray = true;
        } else {
            return std::unexpected(std::format("未知选项：{}", arg));
        }

        // 不带值的开关不允许写成 "--loop=1"
        if (inline_value && name != "--volume" && name != "--start") {
            return std::unexpected(std::format("选项 {} 不接受参数值", name));
        }
    }

    if (opts.disable_audio && opts.disable_video) {
        return std::unexpected(std::string("--no-audio 和 --no-video 不能同时使用"));
    }
    // --auto-exit 是给脚本用的一次性运行，播完就退出，和"常驻托盘"互相矛盾
    if (opts.start_in_tray && opts.auto_exit) {
        return std::unexpected(std::string("--tray 和 --auto-exit 不能同时使用"));
    }
    return result;
}

std::string usage_text(std::string_view program_name) {
    return std::format(
        "用法：{} [选项] [文件或URL]\n"
        "不指定时显示起始页，可从菜单打开本地文件或网络地址（http/https、HLS、RTMP、RTSP）。\n"
        "\n"
        "选项：\n"
        "  -h, --help            显示帮助\n"
        "  -V, --version         显示版本\n"
        "      --volume <0-100>  初始音量（默认沿用上次）\n"
        "  -s, --start <时间>    起播位置，如 90、1:30、01:02:03\n"
        "  -l, --loop            循环播放\n"
        "      --auto-exit       播完或打不开时退出，不弹对话框（脚本用）\n"
        "      --no-audio        不播放声音\n"
        "      --no-video        不显示画面\n"
        "  -f, --fullscreen      全屏启动\n"
        "  -v, --verbose         输出调试日志到 stderr\n"
        "      --tray            启动后只显示托盘图标，不打开窗口（开机自启用）\n"
        "      --quit            让正在运行的播放器退出，等它退干净再返回（安装、卸载时用）\n"
        "\n"
        "播放器已经在运行时，再次启动会把文件交给正在运行的那个播放器打开。\n"
        "快捷键见程序里的「帮助 → 快捷键」（Shift+F1）。\n",
        program_name);
}

}  // namespace mp
