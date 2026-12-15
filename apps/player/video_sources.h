#pragma once

#include <QCache>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QSize>
#include <QString>

#include <atomic>
#include <chrono>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/cms_api.h"
#include "media/hls_ad_filter.h"

namespace mp::ui {

// 一个视频源：苹果CMS（v10）接口的地址，用户自己在「设置 → 视频源」里填。程序里不带任何地址
struct VideoSource {
    QString id;    // 本机生成的编号：观看记录靠它找回是哪个源（改名、改地址都不影响）
    QString name;  // 显示的名字
    QString url;   // 接口地址，如 https://media.example.com/api.php/provide/vod/
    bool enabled = true;

    friend bool operator==(const VideoSource&, const VideoSource&) = default;  // 视频源窗口核对列表变了没有
};

// 设置里的视频源列表。地址里可能带着访问令牌，整个列表用 DPAPI 加密保存
[[nodiscard]] QList<VideoSource> load_video_sources();
// user_edit：用户在设置里改的，修改时间记成现在；同步拉下来写回本机时传 false，修改时间用 updated（服务器那份的）。
// 同步时按修改时间判断哪边新
void save_video_sources(const QList<VideoSource>& sources, bool user_edit = true, qint64 updated = 0);
// 视频源列表上次改动的时间（UNIX 秒），从没改过为 0
[[nodiscard]] qint64 video_sources_updated();
[[nodiscard]] QString new_source_id();

// 批量添加：从一段文字里认出的视频源（编号已生成好）
struct ParsedSources {
    QList<VideoSource> sources;
    int skipped = 0;  // 认不出的行 / 条目数（没有 http(s) 地址的）
};
// 认得这些写法（粘贴进来、或者从文件读进来的文字）：
//   每行一个：「名称 地址」「名称,地址」「名称|地址」，或者只有地址（名字取域名）；# 或 // 开头的行当注释
//   代码里抄来的行：{ key: "ffzy", name: "非凡影视", api: "https://…" }（名字取 name 引号里的）
//   JSON 数组 [{name, url}]（OuonnkiTV、LibreTV 一类导出的）；地址字段也认 api、baseUrl
//   JSON 对象：{"sites":[…]}（冬瓜TV 的 db.json、TVBox 配置）、{"videoSources":[…]}（OuonnkiTV 个人配置）、{"sources":[…]}
//   启用状态认 isEnabled / enabled / active，没写就是启用
// 只收 http(s) 地址（TVBox 里 csp_ 开头的爬虫源不是接口地址，算认不出）
[[nodiscard]] ParsedSources parse_source_list(const QString& text);
// 导出视频源列表（设置 → 视频源 →「导出」），导出的文件能用「批量添加」导回来。
// json 为 true 时是 [{name, url, enabled}]（连是否勾选一起）；否则每行「名称 地址」，好读，但不带勾选状态。
// 地址原样写出（带访问令牌的也是明文）
[[nodiscard]] QByteArray format_source_list(const QList<VideoSource>& sources, bool json);
// 两个接口地址是不是同一个（忽略首尾空白、大小写、末尾的 /）：批量添加时去重用
[[nodiscard]] bool same_source_url(const QString& a, const QString& b);

// 去广告检查用的下载器（交给 HlsAdFilter::set_http_factory）：下载播放列表、读各段开头。
// 用 Qt 的网络库：同一个 CDN 的几十个请求走一条 HTTP/2 连接，只握一次手（FFmpeg 的 http 一个请求一个连接，
// 每次都要握手，69 个断点要读五六秒）。在播放器打开文件的工作线程里建、用、删，用的时候临时跑一个事件循环
[[nodiscard]] std::unique_ptr<HttpBatch> make_http_batch();

// 接口返回的一部影片
struct CmsVideo {
    QString source_id;
    QString source_name;
    QString id;        // vod_id
    QString name;
    QString pic;       // 海报地址
    QString remarks;   // 如"更新至第10集"、"HD"
    QString type;
    QString year;
    QString area;
    QString director;
    QString actor;
    QString content;   // 简介（已经去掉 HTML）
    QString time;      // vod_time：更新时间，如 "2026-10-06 12:00:00"（首页一排混着几个小类时按它排新旧）
    std::vector<CmsLine> lines;  // 播放线路和每集的地址：搜索、最新列表的结果里一般已经带着
};

// 一页结果
struct CmsPage {
    QList<CmsVideo> videos;
    int page = 1;
    int page_count = 0;  // 不知道时为 0
};

// 解析接口返回的 JSON（单独拿出来，方便不联网核对）。失败时返回能给用户看的原因
[[nodiscard]] std::expected<CmsPage, QString> parse_cms_page(const QByteArray& body, const VideoSource& source);

// 视频源自己的一个分类（苹果CMS 的 type）。各家的编号、名字都不一样，只在同一个源里有意义。
// 一般两层：大类（电影、电视剧、综艺、动漫……）下面挂小类（动作片、国产剧……），片子都挂在小类上
struct CmsCategory {
    QString id;
    QString parent_id;  // 大类为空
    QString name;

    friend bool operator==(const CmsCategory&, const CmsCategory&) = default;
};
// 解析 ac=list 返回里的 class 数组（顺序照接口给的）。失败时返回能给用户看的原因
[[nodiscard]] std::expected<QList<CmsCategory>, QString> parse_cms_categories(const QByteArray& body);

// 一集要播放的东西（视频源窗口交给主窗口）
struct EpisodePlay {
    VideoSource source;
    CmsVideo video;
    int line = 0;
    int episode = 0;
    double start = 0.0;  // 从第几秒开始（继续观看）

    [[nodiscard]] const CmsEpisode* current() const;
    [[nodiscard]] QString title() const;  // "剧名 第01集"；电影只有一集时就是片名
};

// 观看记录：每部片子一条（同一个源、同一个编号），最近看的在前
struct WatchRecord {
    QString source_id;
    QString video_id;
    QString name;
    QString pic;
    int line = 0;
    int episode = 0;
    QString episode_name;
    double position = 0.0;  // 秒
    double duration = 0.0;  // 秒；不知道时为 0
    qint64 updated = 0;     // UNIX 秒

    friend bool operator==(const WatchRecord&, const WatchRecord&) = default;  // 视频源窗口核对记录变了没有
};
[[nodiscard]] QList<WatchRecord> load_watch_history();
// 整个替换观看记录（同步合并后写回）
void save_watch_history(const QList<WatchRecord>& records);
// 观看记录和 JSON 互转（本机保存、同步上传都用这一种写法）
[[nodiscard]] QJsonObject watch_to_json(const WatchRecord& record);
[[nodiscard]] WatchRecord watch_from_json(const QJsonObject& item);
// 继续观看最多留几条（同步合并完也按它截）
inline constexpr int kMaxWatchHistory = 60;
// 从继续观看里删掉的记录：同步时靠它告诉别的电脑"这条删了"，不然合并时又会被那边的那份带回来
struct WatchRemoval {
    QString source_id;
    QString video_id;
    qint64 at = 0;  // 删的时间（UNIX 秒）：删了以后又看过（记录的更新时间更晚）就不算删

    friend bool operator==(const WatchRemoval&, const WatchRemoval&) = default;
};
[[nodiscard]] QList<WatchRemoval> load_watch_removals();
void save_watch_removals(const QList<WatchRemoval>& removals);
// 记一条（同一部片子覆盖旧的），只留最近的若干条
void record_watch(const WatchRecord& record);
void remove_watch(const QString& source_id, const QString& video_id);
// 这条记录的那一集看完了没有：离结尾不到 1 分钟（短片按总长的 10%）就算看完（片尾字幕一般不看）
[[nodiscard]] bool watched_to_end(const WatchRecord& record);
// 照观看记录接着看：没看完的接着放；看完了的有下一集就从下一集开头放，没有就从头再放。线路、集数照记录的，可能已经对不上
[[nodiscard]] EpisodePlay resume_play(const VideoSource& source, const CmsVideo& video, const WatchRecord& record);
// 同上，线路、集数对不上了（片源更新过）就换默认线路、集数夹到范围里、换了集从头放。还是没有能播放的地址返回空。
// 影视页「接着看」、观看历史挑最快的源、换源换到看过的源（接着那个源自己的进度）都用它
[[nodiscard]] std::optional<EpisodePlay> resume_episode(const VideoSource& source, const CmsVideo& video,
                                                        const WatchRecord& record);

// 跳过片头片尾：按剧存在本机（不跟账号同步）。同一部剧按片名分（cms_title_key，和观看历史归组一样），
// 所有视频源、所有集通用。都是 0（没设置）就不跳：从头放、放到最后
struct EpisodeSkip {
    double intro = 0.0;  // 片头多长（秒）：从头放（或者从片头里面接着放）时直接从这里开始
    double outro = 0.0;  // 片尾多长（秒）：正常往前放到离结尾只剩这么多时放下一集（最后一集照常放完）

    [[nodiscard]] bool empty() const { return intro <= 0.0 && outro <= 0.0; }
};
[[nodiscard]] EpisodeSkip load_episode_skip(const QString& video_name);
// 都是 0 就删掉这部剧的设置
void save_episode_skip(const QString& video_name, const EpisodeSkip& skip);

// 请求视频源接口：结果回到界面线程，context 销毁后不再回调。海报带内存和磁盘缓存
class CmsClient : public QObject {
    Q_OBJECT

public:
    using PageCallback = std::function<void(const std::expected<CmsPage, QString>& result)>;
    using VideoCallback = std::function<void(const std::expected<CmsVideo, QString>& result)>;
    using CategoriesCallback = std::function<void(const std::expected<QList<CmsCategory>, QString>& result)>;

    explicit CmsClient(QObject* parent = nullptr);
    ~CmsClient() override;

    CmsClient(const CmsClient&) = delete;
    CmsClient& operator=(const CmsClient&) = delete;

    // 关键词搜索。接口关掉了关键词搜索的源（如茅台资源）自动改用网站自带的搜索联想：按片名找到编号（最多 50 部），
    // 再按编号分页取详情；搜索联想也用不了才报"不让搜索"
    void search(const VideoSource& source, const QString& keyword, int page, QObject* context,
                PageCallback callback);
    void latest(const VideoSource& source, int page, QObject* context, PageCallback callback);
    // 某个分类（小类编号）的最新更新
    void category(const VideoSource& source, const QString& type_id, int page, QObject* context,
                  PageCallback callback);
    // 分类列表：同一个地址这次运行里只取一次（分类很少变），之后直接给缓存的
    void categories(const VideoSource& source, QObject* context, CategoriesCallback callback);
    void detail(const VideoSource& source, const QString& video_id, QObject* context, VideoCallback callback);
    // 海报：缩放、裁成 size 大小（铺满，居中裁掉多的）。拿不到时不回调，界面保持占位图
    // fit 为 true 时整张缩进 size 里、居中、四周透明（直播的台标：宽窄不一，裁掉会少半个字）
    void poster(const QString& url, const QSize& size, QObject* context,
                std::function<void(const QPixmap&)> callback, bool fit = false);
    // 释放内存中的海报缓存（磁盘缓存保留，下次打开影视窗口仍可快速从本地恢复）
    void clear_memory_cache() { posters_.clear(); }
    // 取一段文字（直播列表、TVBox 配置）：和接口一样按域名选直连还是走代理。user_agent 为空用播放器自己的。
    // 回应不是 2xx 的算失败（原因里带状态码）
    void fetch_text(const QUrl& url, const QByteArray& user_agent, QObject* context,
                    std::function<void(const std::expected<QByteArray, QString>&)> callback);

private:
    void fetch_page(const VideoSource& source, const QString& url, QObject* context, PageCallback callback);
    // 见 search：用网站的搜索联想找编号，再按编号取第 page 页的详情
    void search_by_suggest(const VideoSource& source, const QString& keyword, int page, QObject* context,
                           PageCallback callback);
    // 发一个 GET：按 SourceRoutes 选直连还是走代理；没收到回应（被断开、被拒、超时）或者回 403，就换另一条路再试一次
    // （有的接口国内直连被拦，走代理才通）。done 拿到最后那次的回应（回调结束后自动释放）；context 没了就不回调
    // first_error：换路重试时直连那次的出错原因（先试的是代理时为空），这次也不通就报它
    void get(const QNetworkRequest& request, QObject* context, std::function<void(QNetworkReply*)> done,
             bool retried = false, const QString& first_error = {});

    // B 站视频源（地址 "bilibili:…"，见 core/bilibili.h）：上面几个公开的请求在开头分流到这里，走 B 站的接口。
    // 实现在 bilibili.cpp
    // 请一个 B 站接口：还没领访客标识的先领一个（cookie_tried：已经领过了，领没领到都直接请求）
    void bili_get(const QString& url, QObject* context, std::function<void(QNetworkReply*)> done,
                  bool cookie_tried = false);
    // 一页影片：popular 为真是热门的返回，否则是搜索的
    void bili_page(const VideoSource& source, const QString& url, int page, bool popular, QObject* context,
                   PageCallback callback);
    // 首页第一排：内置分类的放 B 站热门；从 TVBox 导入的放它第一个分类里播放最多的
    void bili_latest(const VideoSource& source, int page, QObject* context, PageCallback callback);
    // 分类：内置的直接给；导入的从分类清单地址取（取不到退回内置分类）
    void bili_categories(const VideoSource& source, QObject* context, CategoriesCallback callback);
    void bili_detail(const VideoSource& source, const QString& video_id, QObject* context, VideoCallback callback);

    QNetworkAccessManager network_;   // 直连
    QNetworkAccessManager proxied_;   // 走备用代理（见 SourceRoutes）
    QCache<QString, QPixmap> posters_;  // 缩好的海报，按"地址|宽x高"存
    QHash<QString, QList<CmsCategory>> categories_;  // 接口地址 → 分类列表
    QSet<QString> search_forbidden_;  // 关掉了关键词搜索的接口地址（这次运行里记着，搜索直接走搜索联想）
};

}  // namespace mp::ui
