#include "core/cms_api.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(CmsApiTest, RequestUrlAddsStandardPathWhenOnlyDomainGiven) {
    EXPECT_EQ(cms_request_url("https://media.example.com", CmsAction::List),
              "https://media.example.com/api.php/provide/vod/?ac=videolist");
    EXPECT_EQ(cms_request_url("https://media.example.com/", CmsAction::List, {}, 3),
              "https://media.example.com/api.php/provide/vod/?ac=videolist&pg=3");
}

TEST(CmsApiTest, RequestUrlKeepsGivenApiPath) {
    // 写到 /api.php/provide/vod 的照原样用（末尾带不带斜杠服务器都认，按用户写的来）
    EXPECT_EQ(cms_request_url("https://media.example.com/api.php/provide/vod/", CmsAction::Detail, "1234"),
              "https://media.example.com/api.php/provide/vod/?ac=videolist&ids=1234");
    EXPECT_EQ(cms_request_url("http://10.0.0.2:8080/api.php/provide/vod/at/json", CmsAction::List),
              "http://10.0.0.2:8080/api.php/provide/vod/at/json?ac=videolist");
    // 地址里已经带着参数（访问令牌）：接着用 & 拼
    EXPECT_EQ(cms_request_url(" https://m.example.com/api.php/provide/vod/?token=abc ", CmsAction::List),
              "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist");
}

TEST(CmsApiTest, RequestUrlKeepsNonStandardPhpPath) {
    // 接口不在标准位置的站（路径里有 .php）：不补标准路径，参数直接接在后面
    EXPECT_EQ(cms_request_url("https://api.example.com/inc/apijson.php/", CmsAction::List),
              "https://api.example.com/inc/apijson.php/?ac=videolist");
    EXPECT_EQ(cms_request_url("https://api.example.com/xinlangapi.php/provide/vod", CmsAction::Detail, "7"),
              "https://api.example.com/xinlangapi.php/provide/vod?ac=videolist&ids=7");
}

TEST(CmsApiTest, RequestUrlForCategories) {
    // 分类列表用 ac=list；按分类翻页是 videolist 加 t=分类编号
    EXPECT_EQ(cms_request_url("https://m.example.com", CmsAction::Classes),
              "https://m.example.com/api.php/provide/vod/?ac=list");
    EXPECT_EQ(cms_request_url("https://m.example.com/api.php/provide/vod/?token=abc", CmsAction::Category, "13", 2),
              "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist&t=13&pg=2");
}

TEST(CmsApiTest, RequestUrlPutsPathBeforeQuery) {
    // 只写到域名、却带着访问令牌：标准路径要补在 ? 前面，令牌原样留着
    EXPECT_EQ(cms_request_url("https://m.example.com/?token=abc", CmsAction::List),
              "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist");
    EXPECT_EQ(cms_request_url("https://m.example.com?token=abc&", CmsAction::Search, "x", 2),
              "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist&wd=x&pg=2");
}

TEST(CmsApiTest, SearchKeywordIsPercentEncoded) {
    EXPECT_EQ(cms_request_url("https://m.example.com", CmsAction::Search, " 流浪 地球 ", 2),
              "https://m.example.com/api.php/provide/vod/?ac=videolist"
              "&wd=%E6%B5%81%E6%B5%AA%20%E5%9C%B0%E7%90%83&pg=2");
}

TEST(CmsApiTest, SuggestUrlUsesSiteRoot) {
    // 茅台资源：采集接口地址带着 from/at 这些路径，搜索联想在同一个域名的根目录下
    EXPECT_EQ(cms_suggest_url("https://caiji.maotai999.vip/api.php/provide/vod/from/mtm3u8/at/josn/", " 繁花 ", 50),
              "https://caiji.maotai999.vip/index.php/ajax/suggest?mid=1&wd=%E7%B9%81%E8%8A%B1&limit=50");
    // 端口保留；接口地址里的参数（访问令牌）不带过去
    EXPECT_EQ(cms_suggest_url("http://media.example.com:8080/api.php/provide/vod/?token=abc", "a", 10),
              "http://media.example.com:8080/index.php/ajax/suggest?mid=1&wd=a&limit=10");
    EXPECT_EQ(cms_suggest_url("https://media.example.com", "a", 10),
              "https://media.example.com/index.php/ajax/suggest?mid=1&wd=a&limit=10");
}

TEST(CmsApiTest, SuggestUrlRejectsNonHttp) {
    EXPECT_EQ(cms_suggest_url("ftp://media.example.com/", "a", 10), "");
    EXPECT_EQ(cms_suggest_url("media.example.com", "a", 10), "");
    EXPECT_EQ(cms_suggest_url("https:///api.php", "a", 10), "");
}

TEST(CmsApiTest, PercentEncodeKeepsUnreserved) {
    EXPECT_EQ(percent_encode("Az09-._~"), "Az09-._~");
    EXPECT_EQ(percent_encode("a b/&="), "a%20b%2F%26%3D");
    EXPECT_EQ(percent_encode("中"), "%E4%B8%AD");
}

TEST(CmsApiTest, ParsesLinesAndEpisodes) {
    const auto lines = parse_cms_play_urls(
        "line1$$$line2m3u8",
        "第01集$https://a.example/1.mp4#第02集$https://a.example/2.mp4$$$"
        "第01集$https://b.example/1/index.m3u8#第02集$https://b.example/2/index.m3u8#");
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0].name, "line1");
    ASSERT_EQ(lines[0].episodes.size(), 2u);
    EXPECT_EQ(lines[0].episodes[1].name, "第02集");
    EXPECT_EQ(lines[0].episodes[1].url, "https://a.example/2.mp4");
    EXPECT_EQ(lines[1].episodes.size(), 2u);  // 末尾多出来的 # 不算一集
    EXPECT_EQ(default_cms_line(lines), 1u);   // 带 m3u8 的线路优先
}

TEST(CmsApiTest, FillsMissingNamesAndDropsNonHttp) {
    // 没有线路名、只有地址没有集名、混着网页播放器链接和本地路径
    const auto lines = parse_cms_play_urls(
        "",
        " https://x.example/a.m3u8 #正片$javascript:alert(1)#特别篇$file:///C:/secret.mp4#花絮$ HTTP://x.example/b.mp4 ");
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0].name, "线路1");
    ASSERT_EQ(lines[0].episodes.size(), 2u);
    EXPECT_EQ(lines[0].episodes[0].name, "第1集");
    EXPECT_EQ(lines[0].episodes[0].url, "https://x.example/a.m3u8");
    EXPECT_EQ(lines[0].episodes[1].name, "花絮");
    EXPECT_EQ(lines[0].episodes[1].url, "HTTP://x.example/b.mp4");
    // 一集都没有的线路不要
    EXPECT_TRUE(parse_cms_play_urls("a$$$b", "$$$第1集$ftp://x/1").empty());
    EXPECT_EQ(default_cms_line({}), 0u);
}

TEST(CmsApiTest, StripHtmlKeepsReadableText) {
    EXPECT_EQ(strip_html("<p>第一段</p><p>  第二&nbsp;段 &amp; 更多 </p>"), "第一段\n第二 段 & 更多");
    EXPECT_EQ(strip_html("一<br/>二<br>三"), "一\n二\n三");
    EXPECT_EQ(strip_html("&#20013;&#x6587; &lt;b&gt; &unknown; a&b"), "中文 <b> &unknown; a&b");
    EXPECT_EQ(strip_html("<span class=\"x\">正文</span>后面<没有结束"), "正文后面");
    EXPECT_EQ(strip_html(""), "");
}

TEST(CmsApiTest, TitleKeyIgnoresSpacesPunctuationAndWidth) {
    // 各家写法不一样的同一部片子：空格、全角数字、中英文标点、英文大小写
    EXPECT_EQ(cms_title_key("流浪地球 2"), cms_title_key("流浪地球２"));
    EXPECT_EQ(cms_title_key("Spider-Man：英雄归来"), cms_title_key("spider man 英雄归来"));
    EXPECT_EQ(cms_title_key("《丹道至尊》"), "丹道至尊");
    EXPECT_EQ(cms_title_key("欢迎来龙餐馆"), "欢迎来龙餐馆");
    // 解说、片花这类不是正片：括号去掉了，但里面的字还在，和正片对不上
    EXPECT_NE(cms_title_key("欢迎来龙餐馆[电影解说]"), cms_title_key("欢迎来龙餐馆"));
    EXPECT_EQ(cms_title_key(""), "");
}

TEST(CmsApiTest, EpisodeNumberFromName) {
    EXPECT_EQ(cms_episode_number("第01集"), 1);
    EXPECT_EQ(cms_episode_number("64"), 64);
    EXPECT_EQ(cms_episode_number("EP12"), 12);
    EXPECT_EQ(cms_episode_number("第3期"), 3);
    EXPECT_EQ(cms_episode_number("2026第3期"), 3);  // 有"第"字取它后面的，不取年份
    EXPECT_EQ(cms_episode_number("第一集"), std::nullopt);  // 中文数字不认
    EXPECT_EQ(cms_episode_number("正片"), std::nullopt);
    EXPECT_EQ(cms_episode_number("HD中字"), std::nullopt);
}

TEST(CmsApiTest, MatchEpisodeByNumberThenNameThenPosition) {
    const auto episodes = [](std::initializer_list<const char*> names) {
        std::vector<CmsEpisode> list;
        for (const char* name : names) {
            list.push_back({name, "https://v.example.com/x.m3u8"});
        }
        return list;
    };
    // 集数对上：第64集对 "64"（下标 63 之外也认得，不靠位置）
    auto match = match_cms_episode(episodes({"62", "63", "64", "65"}), "第64集", 70, 80);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->index, 2u);
    EXPECT_TRUE(match->exact);
    // 没有集数：集名一样也算
    match = match_cms_episode(episodes({"预告", "正片"}), "正片", 0, 1);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->index, 1u);
    EXPECT_TRUE(match->exact);
    // 两边都是电影：名字不一样也是同一集
    match = match_cms_episode(episodes({"HD中字"}), "正片", 0, 1);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->index, 0u);
    EXPECT_TRUE(match->exact);
    // 对不上：按位置猜，超出范围取最后一集
    match = match_cms_episode(episodes({"上", "中", "下"}), "第80集", 79, 80);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->index, 2u);
    EXPECT_FALSE(match->exact);
    EXPECT_FALSE(match_cms_episode({}, "第1集", 0, 1));
}

}  // namespace
}  // namespace mp
