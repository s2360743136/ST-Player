#include "core/bilibili.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(BilibiliTest, SourceAddresses) {
    // "bilibili:" 是 B 站视频源（后面可以跟分类清单的地址）；"bilibili://" 开头的是一集的地址，不算视频源
    EXPECT_TRUE(is_bili_source("bilibili:"));
    EXPECT_TRUE(is_bili_source("  Bilibili:https://nos.netease.com/ysf/a.txt "));
    EXPECT_FALSE(is_bili_source("bilibili://video/BV1bE41127s6/548367787"));
    EXPECT_FALSE(is_bili_source("https://www.bilibili.com/"));
    EXPECT_EQ(bili_class_list_url("bilibili:"), "");
    EXPECT_EQ(bili_class_list_url("bilibili: https://nos.netease.com/ysf/a.txt"), "https://nos.netease.com/ysf/a.txt");
    EXPECT_EQ(bili_class_list_url("bilibili:./a.txt"), "");  // 不是 http(s) 地址：当成内置分类
    EXPECT_EQ(bili_class_list_url("https://example.com/api.php/provide/vod/"), "");
}

TEST(BilibiliTest, EpisodeAddressRoundTrip) {
    const BiliEpisodeRef ref{"BV1bE41127s6", 548367787};
    const std::string url = bili_episode_url(ref);
    EXPECT_EQ(url, "bilibili://video/BV1bE41127s6/548367787");
    EXPECT_EQ(parse_bili_episode_url(url), ref);
    EXPECT_TRUE(is_bili_episode_url(url));
}

TEST(BilibiliTest, RejectsMalformedEpisodeAddresses) {
    EXPECT_FALSE(parse_bili_episode_url("bilibili://video/BV1bE41127s6"));        // 没有 cid
    EXPECT_FALSE(parse_bili_episode_url("bilibili://video/BV1bE41127s6/"));       // cid 是空的
    EXPECT_FALSE(parse_bili_episode_url("bilibili://video/BV1bE41127s6/12a"));    // cid 不是数字
    EXPECT_FALSE(parse_bili_episode_url("bilibili://video/BV1bE41127s6/0"));      // cid 要是正数
    EXPECT_FALSE(parse_bili_episode_url("bilibili://video/av170001/548367787"));  // 不是 BV 号
    EXPECT_FALSE(parse_bili_episode_url("https://www.bilibili.com/video/BV1bE41127s6/"));
    EXPECT_FALSE(is_bili_episode_url("bilibili:"));
}

TEST(BilibiliTest, Bvid) {
    EXPECT_TRUE(is_bvid("BV1bE41127s6"));
    EXPECT_FALSE(is_bvid("bv1bE41127s6"));   // 开头两个字母要大写
    EXPECT_FALSE(is_bvid("BV1bE41127s"));    // 少一位
    EXPECT_FALSE(is_bvid("BV1bE41127s6x"));  // 多一位
    EXPECT_FALSE(is_bvid("BV1bE4-127s6"));   // 有符号
}

TEST(BilibiliTest, ApiUrls) {
    // 关键词按 UTF-8 百分号编码；页码小于 1 按第 1 页
    EXPECT_EQ(bili_search_url("演唱会 超清", 2),
              "https://api.bilibili.com/x/web-interface/search/type?search_type=video&keyword="
              "%E6%BC%94%E5%94%B1%E4%BC%9A%20%E8%B6%85%E6%B8%85&page=2");
    EXPECT_EQ(bili_search_url("MV", 0, "click"),
              "https://api.bilibili.com/x/web-interface/search/type?search_type=video&keyword=MV&page=1&order=click");
    EXPECT_EQ(bili_popular_url(3), "https://api.bilibili.com/x/web-interface/popular?ps=20&pn=3");
    EXPECT_EQ(bili_view_url("BV1bE41127s6"), "https://api.bilibili.com/x/web-interface/view?bvid=BV1bE41127s6");
    EXPECT_EQ(bili_play_url({"BV1bE41127s6", 548367787}),
              "https://api.bilibili.com/x/player/playurl?bvid=BV1bE41127s6&cid=548367787&qn=80&fnval=1&fourk=0"
              "&platform=html5&high_quality=1");
}

TEST(BilibiliTest, CoverUrls) {
    // 搜索结果给的是 "//i1.hdslb.com/…"，热门给的是 http：都补成 https，B 站图床的加缩放参数
    EXPECT_EQ(bili_cover_url("//i1.hdslb.com/bfs/archive/0ad0.jpg"), "https://i1.hdslb.com/bfs/archive/0ad0.jpg@480w_300h.jpg");
    EXPECT_EQ(bili_cover_url("http://i0.hdslb.com/bfs/archive/9589.jpg"),
              "https://i0.hdslb.com/bfs/archive/9589.jpg@480w_300h.jpg");
    EXPECT_EQ(bili_cover_url("https://i2.hdslb.com/bfs/archive/2c1f.jpg@320w_200h.webp"),
              "https://i2.hdslb.com/bfs/archive/2c1f.jpg@320w_200h.webp");  // 已经带了缩放参数
    EXPECT_EQ(bili_cover_url("https://img.example.com/a.jpg"), "https://img.example.com/a.jpg");  // 别家的图不加
    EXPECT_EQ(bili_cover_url("  "), "");
}

TEST(BilibiliTest, Durations) {
    EXPECT_EQ(parse_bili_duration("145:30"), 145 * 60 + 30);  // 搜索结果里超过一小时也只写分钟
    EXPECT_EQ(parse_bili_duration("1:02:03"), 3723);
    EXPECT_EQ(parse_bili_duration("0:59"), 59);
    EXPECT_FALSE(parse_bili_duration(""));
    EXPECT_FALSE(parse_bili_duration("12:"));
    EXPECT_FALSE(parse_bili_duration("ab:cd"));
    EXPECT_FALSE(parse_bili_duration("1:2:3:4"));
}

TEST(BilibiliTest, Counts) {
    EXPECT_EQ(format_bili_count(950), "950");
    EXPECT_EQ(format_bili_count(10'000), "1万");
    EXPECT_EQ(format_bili_count(702'196), "70.2万");
    EXPECT_EQ(format_bili_count(12'619'769), "1262万");
    EXPECT_EQ(format_bili_count(123'456'789), "1.2亿");
    EXPECT_EQ(format_bili_count(-1), "");
}

TEST(BilibiliTest, Categories) {
    // 内置分类：编号就是搜索关键词，名字不重复
    const auto& categories = bili_default_categories();
    ASSERT_FALSE(categories.empty());
    for (const BiliCategory& category : categories) {
        EXPECT_FALSE(category.id.empty());
        EXPECT_FALSE(category.name.empty());
        EXPECT_FALSE(is_bili_login_category(category.id, category.name));
    }
    // TVBox 分类清单里的第一项是扫码登录 B 站账号用的
    EXPECT_TRUE(is_bili_login_category("peizhi", "登陆配置"));
    EXPECT_TRUE(is_bili_login_category("login", "登录"));
    EXPECT_FALSE(is_bili_login_category("演唱会超清", "演唱会"));
}

}  // namespace
}  // namespace mp
