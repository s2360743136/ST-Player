#pragma once

// 苹果CMS（v10）"资源站接口"的字符串处理：拼请求地址、解析播放地址、整理简介文字。
// 只做纯计算，网络请求和 JSON 解析在界面层（apps/player/video_sources.cpp）。
//
// 接口约定（各家实现大同小异）：
//   地址一般是 https://域名/api.php/provide/vod/，也有人只给到域名
//   搜索  ?ac=videolist&wd=关键词[&pg=页码]      详情  ?ac=videolist&ids=编号      最新  ?ac=videolist[&pg=页码]
//   返回 JSON：{page, pagecount, total, list: [{vod_id, vod_name, vod_pic, vod_play_from, vod_play_url, …}]}
//   vod_play_url：线路之间用 $$$ 隔开（和 vod_play_from 一一对应），集之间用 #，每集是"名称$地址"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mp {

enum class CmsAction {
    Search,  // value 是关键词
    Detail,  // value 是影片编号
    List,    // 最新更新，不用 value
    Category,  // 某个分类的最新更新，value 是分类编号（type_id）。只认这一个编号：大类下面的片子都挂在小类上，
               // 按大类（如"电视剧"）查几乎是空的，要按小类（"国产剧"）查
    Classes,   // 分类列表（ac=list，返回里的 class 数组），不用 value
};

// 拼出请求地址。base 是用户填的接口地址；page 从 1 开始，1 时不带页码参数
[[nodiscard]] std::string cms_request_url(std::string_view base, CmsAction action, std::string_view value = {},
                                          int page = 1);

struct CmsEpisode {
    std::string name;  // 如 "第01集"；接口没给名字时为 "第N集"
    std::string url;   // 只收 http(s) 地址
};

// 一条播放线路（同一部片子，不同的线路是不同的服务器或格式）
struct CmsLine {
    std::string name;  // vod_play_from 里对应的名字；没有时为 "线路N"
    std::vector<CmsEpisode> episodes;
};

// 解析 vod_play_from、vod_play_url。不是 http(s) 的地址（网页播放器链接以外的奇怪写法、本地路径）一律丢掉，
// 一集都没剩的线路也不要
[[nodiscard]] std::vector<CmsLine> parse_cms_play_urls(std::string_view play_from, std::string_view play_url);

// 默认用哪条线路：名字或地址里带 m3u8 的优先（播放器直接能放），没有就第一条。lines 为空时返回 0
[[nodiscard]] std::size_t default_cms_line(const std::vector<CmsLine>& lines);

// 简介常常带 HTML：去掉标签，<br>、</p> 换成换行，常见的实体（&nbsp; &amp; …）还原，多余的空白合并
[[nodiscard]] std::string strip_html(std::string_view html);

// 苹果CMS 网站自带的搜索联想（网页搜索框里打字时出的提示）：站点根目录 + /index.php/ajax/suggest?mid=1&wd=关键词&limit=条数。
// 有的站把采集接口的关键词搜索关掉了（回 "Current API forbids keyword search."，如茅台资源），这个往往还开着：
// 用它按片名找到编号（最多 50 条，不能翻页），再按编号取详情。站点根目录取接口地址的 scheme://域名[:端口]，
// 接口地址里的参数（访问令牌）不带过去。base 不是 http(s) 地址时返回空
[[nodiscard]] std::string cms_suggest_url(std::string_view base, std::string_view keyword, int limit);

// URL 查询参数的百分号编码（UTF-8 字节；字母、数字和 - . _ ~ 原样保留）
[[nodiscard]] std::string percent_encode(std::string_view text);

// 片名比对用的"键"：换源时找别的视频源里的同一部、观看历史按片名归到一起都用它。
// 去掉空白和标点（中英文的都去，如 · ： 【】 《》 ()）、全角字母数字转半角、英文转小写，其余原样：
// "流浪地球 2" 和 "流浪地球２" 是同一个键；"欢迎来龙餐馆[电影解说]" 和 "欢迎来龙餐馆" 不是（解说不是正片）
[[nodiscard]] std::string cms_title_key(std::string_view name);

// 集名里的集数："第01集" → 1、"64" → 64、"EP12" → 12、"第3期" → 3。有"第"字而且后面紧跟数字时取它后面的
// （"2026第3期" → 3），否则取第一串数字。没有数字（"正片""HD中字"）返回空
[[nodiscard]] std::optional<long long> cms_episode_number(std::string_view name);

// 换源时在另一个视频源的选集里找到的"同一集"
struct CmsEpisodeMatch {
    std::size_t index = 0;  // 选集里的下标
    bool exact = false;     // 按集数、集名对上的（两边都只有一集的电影也算）；false 是按位置猜的
};
// 先按集数对（第64集对第64集），再看集名是不是一样；都对不上时：只有一集的（电影）就是它，
// 否则按原来的位置 index（第几个），超出范围取最后一集。source_count 是原来那条线路一共几集（判断两边都是电影用）。
// episodes 为空返回空
[[nodiscard]] std::optional<CmsEpisodeMatch> match_cms_episode(const std::vector<CmsEpisode>& episodes,
                                                               std::string_view name, std::size_t index,
                                                               std::size_t source_count);

}  // namespace mp
