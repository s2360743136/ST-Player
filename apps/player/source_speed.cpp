#include "source_speed.h"

#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <utility>

#include "bilibili.h"
#include "core/bilibili.h"
#include "core/hls_ads.h"
#include "core/log.h"

namespace mp::ui {

namespace {

constexpr qint64 kSampleBytes = 256 << 10;         // 下这么多就够看出快慢了（点了观看历史要等它测完，不能太多）
constexpr qint64 kScoreBytes = 1 << 20;            // 结果折算成下 1 MB 要几秒（显示成 MB/s）
constexpr int kBudgetMs = 3000;                    // 一个源最多测 3 秒：到点按已经下了多少折算
constexpr qint64 kMaxPlaylistBytes = 4 << 20;      // 播放列表最大 4 MB（几千个分片也就几百 KB）
constexpr int kMaxPlaylistDepth = 2;               // 主列表 → 分片列表，最多再跟一层
// 整个下完还不到这么多的不是视频（地址给的是网页播放器、报错页）：算失败，免得几 KB 的网页被当成"最快"。
// 正常的分片少说也有几百 KB
constexpr qint64 kMinVideoBytes = 64 << 10;

// 一次测速：取列表 → 下样本。自己管自己的生命周期（测完 deleteLater）
class ProbeRun : public QObject {
public:
    ProbeRun(QNetworkAccessManager& network, QObject* context, SpeedProbe::Callback callback, QObject* parent)
        : QObject(parent), network_(network), context_(context), callback_(std::move(callback)) {
        deadline_.setSingleShot(true);
        connect(&deadline_, &QTimer::timeout, this, [this] { finish(score()); });
    }

    void start(const QUrl& url) {
        host_ = url.host().toStdString();
        clock_.start();
        deadline_.start(kBudgetMs);
        if (url.path().endsWith(QStringLiteral(".m3u8"), Qt::CaseInsensitive)) {
            fetch_playlist(url, 0);
        } else {
            fetch_sample(url);  // 直接的视频文件（mp4 等）：就下它自己
        }
    }

private:
    void fetch_playlist(const QUrl& url, int depth) {
        reply_ = network_.get(QNetworkRequest(url));
        connect(reply_, &QNetworkReply::finished, this, [this, url, depth] {
            QNetworkReply* reply = reply_;
            reply_ = nullptr;
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) {
                finish(std::nullopt);
                return;
            }
            const QByteArray body = reply->read(kMaxPlaylistBytes);
            // 跳转过的话以最后的地址为准：列表里的相对地址按它来算
            const std::string base = reply->url().toString().toStdString();
            const std::optional<HlsPlaylist> playlist = parse_hls_playlist(body.toStdString(), base);
            if (!playlist) {
                finish(std::nullopt);
                return;
            }
            if (playlist->is_master && !playlist->variants.empty() && depth < kMaxPlaylistDepth) {
                // 主列表：和播放时一样挑码率最高的那档
                const auto best = std::ranges::max_element(playlist->variants, {}, &HlsVariant::bandwidth);
                fetch_playlist(QUrl(QString::fromStdString(best->uri)), depth + 1);
                return;
            }
            if (playlist->segments.empty()) {
                finish(std::nullopt);
                return;
            }
            // 从中间挑一个分片：开头常是插播广告，换了 CDN，量出来不准
            const HlsSegment& segment = playlist->segments[playlist->segments.size() / 2];
            fetch_sample(QUrl(QString::fromStdString(segment.uri)));
        });
    }

    void fetch_sample(const QUrl& url) {
        sample_start_ms_ = clock_.elapsed();  // 取列表用了多久（调试日志里看时间花在哪）
        QNetworkRequest request(url);
        // 只要前 1 MB：服务器不认 Range 也没关系，收够了就断开
        request.setRawHeader("Range", QByteArray("bytes=0-") + QByteArray::number(kSampleBytes - 1));
        reply_ = network_.get(request);
        connect(reply_, &QNetworkReply::readyRead, this, [this] {
            if (first_byte_ms_ < 0) {
                first_byte_ms_ = clock_.elapsed();
                // 回来的是网页（网页播放器、报错页）：不是视频
                if (reply_->header(QNetworkRequest::ContentTypeHeader).toString().startsWith(QStringLiteral("text/html"))) {
                    finish(std::nullopt);
                    return;
                }
            }
            bytes_ += reply_->readAll().size();  // 内容不要，只数字节
            if (bytes_ >= kSampleBytes) {
                finish(score());
            }
        });
        connect(reply_, &QNetworkReply::finished, this, [this] {
            // 分片不到样本大小就下完了：按这些算；一个字节都没有（出错）、或者小得不像视频的算失败
            finish(bytes_ >= kMinVideoBytes ? score() : std::nullopt);
        });
    }

    // 折算成 1 MB 要几秒：第一个字节之前的时间 + 按下载速度算的 1 MB 用时。还没收到字节为空
    [[nodiscard]] std::optional<double> score() const {
        if (bytes_ <= 0 || first_byte_ms_ < 0) {
            return std::nullopt;
        }
        const double setup = static_cast<double>(first_byte_ms_) / 1000.0;
        // 整段一下子就到了（一次 readyRead）时下载时间几乎是 0：按 10 毫秒算，别除出个无穷大
        const double downloading = std::max(static_cast<double>(clock_.elapsed() - first_byte_ms_) / 1000.0, 0.01);
        const double rate = static_cast<double>(bytes_) / downloading;
        return setup + static_cast<double>(kScoreBytes) / rate;
    }

    void finish(std::optional<double> seconds) {
        if (done_) {
            return;
        }
        done_ = true;
        deadline_.stop();
        log_debug("测速 {}：取列表 {} 毫秒，第一个字节 {} 毫秒，下了 {} 字节，共 {} 毫秒 → {}", host_, sample_start_ms_,
                  first_byte_ms_, bytes_, clock_.elapsed(),
                  seconds ? speed_text(*seconds).toStdString() : std::string("失败"));
        if (reply_) {
            reply_->disconnect(this);
            reply_->abort();
            reply_->deleteLater();
        }
        if (context_) {
            callback_(seconds);
        }
        deleteLater();
    }

    QNetworkAccessManager& network_;
    QPointer<QObject> context_;
    SpeedProbe::Callback callback_;
    QElapsedTimer clock_;
    QTimer deadline_;
    QPointer<QNetworkReply> reply_;
    qint64 bytes_ = 0;
    qint64 first_byte_ms_ = -1;  // 收到样本第一个字节时过了多久（毫秒）
    qint64 sample_start_ms_ = -1;  // 开始下样本时过了多久（之前是在取播放列表）
    std::string host_;           // 调试日志用
    bool done_ = false;
};

}  // namespace

SpeedProbe::SpeedProbe(QObject* parent) : QObject(parent) {
    // 不走系统代理：播放时 FFmpeg 是直接连的，测速要和它走同一条路才准（账号那边打开了系统代理，是全局的）
    network_.setProxy(QNetworkProxy::NoProxy);
}

void SpeedProbe::probe(const QString& url, QObject* context, Callback callback) {
    if (const auto ref = parse_bili_episode_url(url.toStdString())) {
        // B 站的一集：先取真正的视频地址（mp4）再测。取地址的时间不算进成绩（每个 B 站源都一样要取）
        QNetworkReply* reply =
            network_.get(bili::api_request(QUrl(QString::fromStdString(bili_play_url(*ref))), bili::visitor_cookie()));
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
        connect(reply, &QNetworkReply::finished, context, [this, reply, context, callback = std::move(callback)]() mutable {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto real = status == 200 ? bili::parse_play(reply->readAll())
                                            : std::expected<QString, QString>(std::unexpected(QString()));
            if (!real) {
                callback(std::nullopt);
                return;
            }
            probe(*real, context, std::move(callback));
        });
        return;
    }
    auto* run = new ProbeRun(network_, context, std::move(callback), this);
    run->start(QUrl(url));
}

QString speed_text(double seconds) {
    const double per_second = static_cast<double>(kScoreBytes) / std::max(seconds, 0.001);  // 字节/秒
    if (per_second >= 1024.0 * 1024.0) {
        return QStringLiteral("%1 MB/s").arg(per_second / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 KB/s").arg(per_second / 1024.0, 0, 'f', 0);
}

}  // namespace mp::ui
