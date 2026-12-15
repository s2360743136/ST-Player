#pragma once

#include <QByteArray>
#include <QList>
#include <QNetworkRequest>
#include <QString>
#include <QUrl>

#include <expected>
#include <functional>
#include <string>

#include "video_sources.h"

// B 站视频源（地址写法、接口地址见 core/bilibili.h）的界面层部分：请求头、访客标识、解析接口返回的 JSON、
// 播放前同步取真正的视频地址。视频源窗口那边的请求在 CmsClient 里分流过来（实现也在 bilibili.cpp）
namespace mp::ui::bili {

constexpr int kApiTimeoutMs = 15000;  // 接口 15 秒没回应就当连不上（和苹果CMS 接口一样）

// 请 B 站接口用的请求：带浏览器的 User-Agent 和 Referer（B 站接口看到不认识的程序会拒绝，回 HTTP 412）、
// 访客标识 cookie（为空就不带）
[[nodiscard]] QNetworkRequest api_request(const QUrl& url, const QByteArray& cookie);

// 匿名访客标识：finger/spi 回的 {"code":0,"data":{"b_3":"…","b_4":"…"}} → "buvid3=…; buvid4=…"；认不出返回空
[[nodiscard]] QByteArray parse_visitor_cookie(const QByteArray& body);
// 这次运行里领到的访客标识（视频源窗口、播放器的工作线程共用，带锁）；还没领过为空
[[nodiscard]] QByteArray visitor_cookie();
void set_visitor_cookie(const QByteArray& cookie);

// HTTP 状态不是 200、或者接口回的 code 不是 0 时给人看的原因
[[nodiscard]] QString http_error_text(int status);

// 解析接口返回的 JSON。失败时返回能给用户看的原因
// 搜索（search/type）：一页 20 部，没有播放地址（点开时再取详情）
[[nodiscard]] std::expected<CmsPage, QString> parse_search(const QByteArray& body, const VideoSource& source, int page);
// 热门（popular）
[[nodiscard]] std::expected<CmsPage, QString> parse_popular(const QByteArray& body, const VideoSource& source, int page);
// 视频详情（view）：选集是这个视频的分 P；在合集里的再加一条「合集」线路，列着合集里的每个视频
[[nodiscard]] std::expected<CmsVideo, QString> parse_view(const QByteArray& body, const VideoSource& source);
// 播放地址（playurl）：mp4 的地址
[[nodiscard]] std::expected<QString, QString> parse_play(const QByteArray& body);
// TVBox 的分类清单 {"class":[{"type_name","type_id"}]}：「登陆配置」那项不要
[[nodiscard]] std::expected<QList<CmsCategory>, QString> parse_classes(const QByteArray& body);
// 内置分类（视频源地址只写了 "bilibili:" 时用）
[[nodiscard]] QList<CmsCategory> default_categories();

// 播放时用：在调用线程里（播放器打开的工作线程、读数据的线程）同步取一集的真正视频地址，没领访客标识的先领一个。
// episode_url 是 "bilibili://video/BV号/cid"；canceled 为真时尽快放弃。拿不到抛 std::runtime_error（说明是中文）
[[nodiscard]] std::string resolve_play_url(const std::string& episode_url, const std::function<bool()>& canceled);

}  // namespace mp::ui::bili
