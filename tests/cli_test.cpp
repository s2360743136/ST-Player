#include "mediaplayer/cli.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <vector>

namespace mp {
namespace {

std::expected<CliResult, std::string> parse(std::initializer_list<std::string_view> args) {
    const std::vector<std::string_view> list(args);
    return parse_command_line(list);
}

TEST(CliTest, MinimalInvocationUsesDefaults) {
    const auto result = parse({"movie.mp4"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_EQ(result->action, CliAction::Play);
    EXPECT_EQ(result->options.input, "movie.mp4");
    EXPECT_EQ(result->options.volume, 100);
    EXPECT_DOUBLE_EQ(result->options.start_seconds, 0.0);
    EXPECT_FALSE(result->options.loop);
}

TEST(CliTest, ParsesAllOptions) {
    const auto result =
        parse({"--volume", "30", "--start=1:30", "-l", "--no-video", "-f", "-v", "song.flac"});
    ASSERT_TRUE(result) << result.error();
    const Options& o = result->options;
    EXPECT_EQ(o.input, "song.flac");
    EXPECT_EQ(o.volume, 30);
    EXPECT_DOUBLE_EQ(o.start_seconds, 90.0);
    EXPECT_TRUE(o.loop);
    EXPECT_TRUE(o.disable_video);
    EXPECT_FALSE(o.disable_audio);
    EXPECT_TRUE(o.fullscreen);
    EXPECT_TRUE(o.verbose);
}

TEST(CliTest, KeepsUtf8FileNames) {
    const auto result = parse({"D:\\视频\\演示.mkv"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_EQ(result->options.input, "D:\\视频\\演示.mkv");
}

TEST(CliTest, DoubleDashTreatsRestAsFileName) {
    const auto result = parse({"--", "-weird-name.mp3"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_EQ(result->options.input, "-weird-name.mp3");
}

TEST(CliTest, HelpAndVersionShortCircuit) {
    EXPECT_EQ(parse({"--help"})->action, CliAction::ShowHelp);
    EXPECT_EQ(parse({"-h", "--bogus"})->action, CliAction::ShowHelp);
    EXPECT_EQ(parse({"--version"})->action, CliAction::ShowVersion);
}

TEST(CliTest, InputIsOptional) {
    // 不带文件启动时由播放器弹出文件选择框
    const auto result = parse({"--loop"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_EQ(result->action, CliAction::Play);
    EXPECT_TRUE(result->options.input.empty());
    EXPECT_TRUE(parse({}));
}

TEST(CliTest, ParsesAutoExit) {
    const auto result = parse({"--auto-exit", "a.mp4"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_TRUE(result->options.auto_exit);
    EXPECT_FALSE(parse({"--auto-exit=1", "a.mp4"}));
}

TEST(CliTest, ParsesTray) {
    // 开机自启的命令行：只带 --tray、不带文件
    const auto result = parse({"--tray"});
    ASSERT_TRUE(result) << result.error();
    EXPECT_TRUE(result->options.start_in_tray);
    EXPECT_TRUE(result->options.input.empty());
    EXPECT_FALSE(parse({"--tray=1"}));  // 开关不接受参数值
}

TEST(CliTest, RejectsTrayWithAutoExit) { EXPECT_FALSE(parse({"--tray", "--auto-exit", "a.mp4"})); }

TEST(CliTest, QuitShortCircuits) {
    // 安装程序发的 player.exe --quit：后面跟了别的（哪怕写错了）也照样是"退出"，不能变成参数错误弹窗
    EXPECT_EQ(parse({"--quit"})->action, CliAction::Quit);
    EXPECT_EQ(parse({"--quit", "--bogus"})->action, CliAction::Quit);
    // 写在前面的先生效
    EXPECT_EQ(parse({"--help", "--quit"})->action, CliAction::ShowHelp);
}

TEST(CliTest, RejectsMultipleInputs) { EXPECT_FALSE(parse({"a.mp4", "b.mp4"})); }

TEST(CliTest, RejectsUnknownOption) { EXPECT_FALSE(parse({"--bogus", "a.mp4"})); }

TEST(CliTest, RejectsBadVolume) {
    EXPECT_FALSE(parse({"--volume", "101", "a.mp4"}));
    EXPECT_FALSE(parse({"--volume", "-1", "a.mp4"}));
    EXPECT_FALSE(parse({"--volume", "loud", "a.mp4"}));
    EXPECT_FALSE(parse({"a.mp4", "--volume"}));  // 缺值
}

TEST(CliTest, RejectsBadStartTime) { EXPECT_FALSE(parse({"--start", "1:99", "a.mp4"})); }

TEST(CliTest, RejectsValueOnFlag) { EXPECT_FALSE(parse({"--loop=1", "a.mp4"})); }

TEST(CliTest, RejectsDisablingBothStreams) {
    EXPECT_FALSE(parse({"--no-audio", "--no-video", "a.mp4"}));
}

TEST(CliTest, UsageMentionsProgramName) {
    EXPECT_NE(usage_text("player.exe").find("player.exe"), std::string::npos);
}

}  // namespace
}  // namespace mp
