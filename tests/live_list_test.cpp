#include "core/live_list.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(LiveListTest, ParsesM3uWithGroupsLogosAndLines) {
    // 同一个频道写了两行（两条线路）、属性值里带逗号、频道名在引号外面第一个逗号后面
    const auto groups = parse_live_list(
        "\xEF\xBB\xBF#EXTM3U x-tvg-url=\"https://epg.example.com/e.xml\"\r\n"
        "#EXTINF:-1 tvg-name=\"CCTV1\" tvg-logo=\"https://logo.example.com/1.png\" group-title=\"央视频道\",CCTV-1 综合\r\n"
        "http://a.example.com/cctv1.m3u8\r\n"
        "#EXTINF:-1 tvg-logo=\"https://logo.example.com/1.png\" group-title=\"央视频道\",CCTV-1 综合\n"
        "http://b.example.com/cctv1.m3u8\n"
        "#EXTINF:-1 group-title=\"卫视, 地方\",湖南卫视\n"
        "#EXTVLCOPT:http-user-agent=Mozilla\n"
        "https://c.example.com/hunan.flv|User-Agent=Mozilla\n");
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_EQ(groups[0].name, "央视频道");
    ASSERT_EQ(groups[0].channels.size(), 1u);
    EXPECT_EQ(groups[0].channels[0].name, "CCTV-1 综合");
    EXPECT_EQ(groups[0].channels[0].logo, "https://logo.example.com/1.png");
    EXPECT_EQ(groups[0].channels[0].urls,
              (std::vector<std::string>{"http://a.example.com/cctv1.m3u8", "http://b.example.com/cctv1.m3u8"}));
    EXPECT_EQ(groups[1].name, "卫视, 地方");
    ASSERT_EQ(groups[1].channels.size(), 1u);
    EXPECT_EQ(groups[1].channels[0].name, "湖南卫视");
    EXPECT_EQ(groups[1].channels[0].urls, (std::vector<std::string>{"https://c.example.com/hunan.flv"}));
}

TEST(LiveListTest, M3uFallbacks) {
    // 逗号后面没写名字用 tvg-name；没有 group-title 用 #EXTGRP，都没有归"未分组"；只有地址的叫"频道 N"
    const auto groups = parse_live_list(
        "#EXTM3U\n"
        "#EXTINF:-1 tvg-name=\"凤凰中文\",\n"
        "http://a.example.com/phoenix.m3u8\n"
        "#EXTGRP:体育\n"
        "#EXTINF:-1,CCTV5\n"
        "http://a.example.com/cctv5.m3u8\n"
        "http://a.example.com/plain.m3u8\n"
        "#EXTINF:-1,网页\n"
        "p2p://not-supported\n");
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_EQ(groups[0].name, "未分组");
    EXPECT_EQ(groups[0].channels[0].name, "凤凰中文");
    EXPECT_EQ(groups[1].name, "体育");
    ASSERT_EQ(groups[1].channels.size(), 2u);
    EXPECT_EQ(groups[1].channels[0].name, "CCTV5");
    EXPECT_EQ(groups[1].channels[1].name, "频道 1");
}

TEST(LiveListTest, ParsesTxtGenres) {
    const auto groups = parse_live_list(
        "央视频道,#genre#\n"
        "CCTV1,http://a.example.com/1.m3u8#http://b.example.com/1.m3u8\n"
        "CCTV1,http://c.example.com/1.flv$备用线路\n"
        "CCTV1,http://a.example.com/1.m3u8\n"  // 重复的地址只留一个
        "# 注释\n"
        "\n"
        "卫视频道,#genre#\n"
        "湖南卫视,rtmp://d.example.com/live/hunan\n"
        "坏的,proxy://do=live\n"
        "没有逗号的行\n");
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_EQ(groups[0].name, "央视频道");
    ASSERT_EQ(groups[0].channels.size(), 1u);
    EXPECT_EQ(groups[0].channels[0].urls,
              (std::vector<std::string>{"http://a.example.com/1.m3u8", "http://b.example.com/1.m3u8",
                                        "http://c.example.com/1.flv"}));
    EXPECT_EQ(groups[1].name, "卫视频道");
    ASSERT_EQ(groups[1].channels.size(), 1u);  // "坏的" 一条能放的线路都没有，不要
    EXPECT_EQ(groups[1].channels[0].name, "湖南卫视");
}

TEST(LiveListTest, TxtWithoutGenreIsUngrouped) {
    const auto groups = parse_live_list("CCTV1,http://a.example.com/1.m3u8\n");
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].name, "未分组");
}

TEST(LiveListTest, EmptyOrHtmlGivesNothing) {
    EXPECT_TRUE(parse_live_list("").empty());
    EXPECT_TRUE(parse_live_list("<!doctype html><html><body>403</body></html>").empty());
}

TEST(LiveListTest, StreamUrls) {
    EXPECT_TRUE(is_live_stream_url("http://a/b.m3u8"));
    EXPECT_TRUE(is_live_stream_url("HTTPS://a/b"));
    EXPECT_TRUE(is_live_stream_url("rtmp://a/live"));
    EXPECT_TRUE(is_live_stream_url("rtsp://a/live"));
    EXPECT_FALSE(is_live_stream_url("http://"));
    EXPECT_FALSE(is_live_stream_url("proxy://do=live"));
    EXPECT_FALSE(is_live_stream_url("/local/file.m3u8"));
}

}  // namespace
}  // namespace mp
