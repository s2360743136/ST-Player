#include "core/url.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(UrlTest, DetectsSchemes) {
    EXPECT_TRUE(has_url_scheme("http://example.com/a.mp4"));
    EXPECT_TRUE(has_url_scheme("rtsp://192.168.1.10/stream"));
    EXPECT_TRUE(has_url_scheme("file:///D:/a.mp4"));
    EXPECT_TRUE(has_url_scheme("rtmp+tls://host/app"));
}

TEST(UrlTest, WindowsPathsAreNotUrls) {
    EXPECT_FALSE(has_url_scheme("C:\\videos\\a.mp4"));
    EXPECT_FALSE(has_url_scheme("C://videos/a.mp4"));  // 单字母"协议"是盘符
    EXPECT_FALSE(has_url_scheme("\\\\server\\share\\a.mp4"));
    EXPECT_FALSE(has_url_scheme("relative/a.mp4"));
    EXPECT_FALSE(has_url_scheme("://missing-scheme"));
    EXPECT_FALSE(has_url_scheme("1http://bad"));  // 协议名必须字母开头
}

TEST(UrlTest, FileUrlsAreNotNetwork) {
    EXPECT_TRUE(is_network_url("https://example.com/a.m3u8"));
    EXPECT_TRUE(is_network_url("HTTP://EXAMPLE.COM/A.MP4"));
    EXPECT_FALSE(is_network_url("file:///D:/a.mp4"));
    EXPECT_FALSE(is_network_url("FILE:///D:/a.mp4"));
    EXPECT_FALSE(is_network_url("D:\\a.mp4"));
}

TEST(UrlTest, DisplayNameForLocalPaths) {
    EXPECT_EQ(display_name("D:\\视频\\演示.mkv"), "演示.mkv");
    EXPECT_EQ(display_name("/home/user/a.mp3"), "a.mp3");
    EXPECT_EQ(display_name("a.mp4"), "a.mp4");
}

TEST(UrlTest, DisplayNameForUrls) {
    EXPECT_EQ(display_name("https://example.com/live/index.m3u8?token=abc"), "index.m3u8");
    EXPECT_EQ(display_name("http://example.com/videos/"), "videos");  // 结尾斜杠忽略
    EXPECT_EQ(display_name("rtsp://admin:123@192.168.1.10:554/"), "192.168.1.10:554");
    EXPECT_EQ(display_name("rtmp://live.example.com"), "live.example.com");
    EXPECT_EQ(display_name("https://example.com/a.mp4#t=10"), "a.mp4");
}

TEST(UrlTest, RedactsPasswords) {
    EXPECT_EQ(redact_credentials("rtsp://admin:123456@192.168.1.10/live"), "rtsp://admin:***@192.168.1.10/live");
    EXPECT_EQ(redact_credentials("rtsp://admin@192.168.1.10/live"), "rtsp://admin@192.168.1.10/live");
    EXPECT_EQ(redact_credentials("https://example.com/a@b.mp4"), "https://example.com/a@b.mp4");  // @ 在路径里不是账号
    EXPECT_EQ(redact_credentials("D:\\a:b@c.mp4"), "D:\\a:b@c.mp4");
}

}  // namespace
}  // namespace mp
