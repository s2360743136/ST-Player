#pragma once

// B 站（哔哩哔哩）视频源用到的字符串处理：视频源、剧集的地址写法，接口地址，时长、播放量、封面地址的整理，内置分类。
// 只做纯计算，网络请求和 JSON 解析在界面层（电脑版 apps/player/bilibili.cpp，安卓版 data/BiliRepository.kt，两边写法一致）。
//
// 视频源的地址（存在视频源列表里、跟账号同步）：
//   "bilibili:"                       用内置的分类（纪录片、演唱会……，每个分类其实是一个搜索关键词）
//   "bilibili:https://…/xxx.txt"      分类从这个地址取：TVBox 配置里 B 站站点（csp_Bili）的分类清单，
//                                     {"class":[{"type_name":"演唱会","type_id":"演唱会超清"},…]}，type_id 就是搜索关键词
// 一集的地址（存在观看历史里）："bilibili://video/BV1xx411c7mD/123456"（视频的 BV 号、这一 P 的 cid）。
// 这不是能直接播放的地址：播放前才拿它去请求真正的视频地址（B 站给的地址两小时后过期，不能存）
//
// 用的都是 B 站网页自己用的公开接口，不登录：搜索、热门、视频详情、播放地址（网页 HTML5 播放器那种，
// 音视频在一个 mp4 里，不登录一般给到 720P，不用 Referer 就能下）

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mp {

// 视频源地址的开头
inline constexpr std::string_view kBiliSourcePrefix = "bilibili:";
// 匿名访客标识（buvid3 / buvid4）：网页第一次打开时也要这一个。不带它连着搜几次就会被拒（HTTP 412）
inline constexpr std::string_view kBiliSpiUrl = "https://api.bilibili.com/x/frontend/finger/spi";
// 请 B 站接口时带的 Referer（和在网页上打开一样）
inline constexpr std::string_view kBiliReferer = "https://www.bilibili.com/";

// 是不是 B 站视频源的地址（"bilibili:" 开头；"bilibili://" 开头的是一集的地址，不算）
[[nodiscard]] bool is_bili_source(std::string_view url);
// B 站视频源的分类清单地址（"bilibili:" 后面那段 http(s) 地址）；用内置分类的、不是 B 站视频源的返回空
[[nodiscard]] std::string bili_class_list_url(std::string_view source_url);

// 一集：视频的 BV 号 + 分 P 的 cid
struct BiliEpisodeRef {
    std::string bvid;
    long long cid = 0;

    friend bool operator==(const BiliEpisodeRef&, const BiliEpisodeRef&) = default;
};
// "bilibili://video/BV号/cid"
[[nodiscard]] std::string bili_episode_url(const BiliEpisodeRef& ref);
// 认出一集的地址；不是（或者 BV 号、cid 不对）返回空
[[nodiscard]] std::optional<BiliEpisodeRef> parse_bili_episode_url(std::string_view url);
[[nodiscard]] bool is_bili_episode_url(std::string_view url);
// BV 号："BV" 加 10 个字母数字（如 BV1xx411c7mD）
[[nodiscard]] bool is_bvid(std::string_view text);

// 接口地址。page 从 1 开始
// 搜视频（一页 20 部）。order 为空是综合排序，别的：click 播放多、pubdate 最新、dm 弹幕多、stow 收藏多
[[nodiscard]] std::string bili_search_url(std::string_view keyword, int page, std::string_view order = {});
// 热门（一页 20 部）
[[nodiscard]] std::string bili_popular_url(int page);
// 视频详情：标题、简介、UP 主、分 P、所在的合集
[[nodiscard]] std::string bili_view_url(std::string_view bvid);
// 播放地址：网页 HTML5 播放器那种（mp4，qn=80 要 1080P，没有就给能给的最高一档）
[[nodiscard]] std::string bili_play_url(const BiliEpisodeRef& ref);

// 封面地址整理："//i0.hdslb.com/…"、"http://…" 补成 https；B 站图床（hdslb.com）的图加上缩放参数，
// 要 480×300 的 jpg（原图常有 1～2 MB，海报墙上用不着）。已经带了缩放参数（有 @）的不动
[[nodiscard]] std::string bili_cover_url(std::string_view pic);

// 搜索结果里的时长 "145:30"、"1:02:03" → 秒；认不出返回空
[[nodiscard]] std::optional<int> parse_bili_duration(std::string_view text);
// 播放量给人看：950 → "950"，702196 → "70.2万"，12619769 → "1262万"，123456789 → "1.2亿"
[[nodiscard]] std::string format_bili_count(long long count);

// 一个分类：编号就是搜索关键词
struct BiliCategory {
    std::string id;
    std::string name;
};
// 内置的分类（视频源地址只写了 "bilibili:" 时用）
[[nodiscard]] const std::vector<BiliCategory>& bili_default_categories();
// 分类清单里的「登陆配置」那一项（TVBox 里扫码登录 B 站账号用的，不是视频分类）：跳过
[[nodiscard]] bool is_bili_login_category(std::string_view id, std::string_view name);

}  // namespace mp
