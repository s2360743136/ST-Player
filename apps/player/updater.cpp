#include "updater.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

#include <array>
#include <cstdint>
#include <span>

#include "cloud_api.h"
#include "core/log.h"
#include "core/version_compare.h"
#include "crypto/encoding.h"
#include "crypto/primitives.h"
#include "mediaplayer/version.h"
#include "vault_client.h"

namespace mp::ui {

namespace {

// 发布者的公钥（ECDSA P-256 的 X、Y 坐标）。私钥只在发布者自己电脑上（%USERPROFILE%\.st-player\update-signing.pem），
// 换了私钥要同时改这里，而且旧版本的程序就认不出新签名了，只能让用户手动装一次
constexpr std::array<std::uint8_t, 64> kUpdatePublicKey = {
    0x46, 0x8e, 0x61, 0xa8, 0x2f, 0x59, 0xb0, 0x60, 0xb1, 0xc6, 0x16, 0xcb, 0x05, 0xbd, 0x7e, 0xea,
    0xbd, 0xcb, 0xc3, 0x19, 0x51, 0xcf, 0x8b, 0xf7, 0x08, 0x1b, 0xc9, 0x59, 0xfc, 0x56, 0x30, 0xa9,
    0x60, 0xd6, 0xad, 0xc6, 0x36, 0xca, 0xd9, 0x5b, 0xd6, 0xdc, 0x53, 0xf4, 0x78, 0x8d, 0xab, 0xab,
    0xba, 0x95, 0xd0, 0xcc, 0xd5, 0xaf, 0xf9, 0x41, 0x0b, 0x85, 0x8e, 0x93, 0x27, 0xbf, 0x3c, 0x3c,
};

constexpr qint64 kMaxManifestBytes = 64 * 1024;                 // 清单就几百字节，再大肯定不对
constexpr qint64 kMaxInstallerBytes = 512LL * 1024 * 1024;      // 安装包现在几十 MB，留足余量
constexpr int kCheckTimeoutMs = 15000;                          // 检查更新：15 秒没数据就算失败
constexpr int kDirectCheckTimeoutMs = 8000;                     // 先试的直连地址 8 秒没数据就换主地址
constexpr int kDownloadStallMs = 30000;                         // 下载安装包：30 秒没新数据就算断了
// 还有别的地址可换时，10 秒没数据就换下一个：直连地址不通（比如换了 IP、证书过期）不用干等半分钟
constexpr int kDownloadStallBeforeFallbackMs = 10000;
constexpr qsizetype kMaxMirrors = 4;                            // 清单里最多认几个直连地址
constexpr qint64 kAutoCheckIntervalSecs = 24 * 60 * 60;         // 自动检查一天一次
const QString kLastCheckKey = QStringLiteral("update/lastCheck");  // 上次自动检查的时间
const QString kSkippedKey = QStringLiteral("update/skipped");      // 用户跳过的版本

QNetworkRequest make_request(const QUrl& url, int timeout_ms) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Player/%1").arg(QLatin1String(kVersion)));
    request.setTransferTimeout(timeout_ms);
    // 清单一定要拿最新的：中间的缓存（Cloudflare、公司代理）给旧的就发现不了新版本
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setRawHeader("Cache-Control", "no-cache");
    return request;
}

// 联网出错时给用户看的话（手动检查、下载失败时显示）
QString network_error_text(QNetworkReply* reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 404) {
        return QStringLiteral("服务器上还没有发布过更新");
    }
    if (status != 0) {
        return QStringLiteral("服务器暂时连不上（HTTP %1），请稍后再试").arg(status);
    }
    if (reply->error() == QNetworkReply::OperationCanceledError) {
        return QStringLiteral("连接服务器超时，请检查网络后再试");
    }
    return QStringLiteral("连不上服务器：%1").arg(reply->errorString());
}

// 下载安装包放在哪：临时文件夹下单独一个目录，每次下载前清空（旧的安装包没用了）
QString download_folder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("ST-Player-update"));
}

QString update_manifest_path() {
#if defined(__APPLE__)
    return QStringLiteral("/update/macos-latest.json");
#else
    return QStringLiteral("/update/latest.json");
#endif
}

}  // namespace

QUrl update_manifest_url() {
    QUrl url = vault_server_url();
    if (url.isEmpty()) {
        return {};
    }
    url.setPath(url.path() + update_manifest_path());
    return url;
}

QList<QUrl> update_manifest_urls() {
    QList<QUrl> urls;
    const QString path = update_manifest_path();
    for (QUrl url : vault_server_urls()) {
        url.setPath(url.path() + path);
        urls << url;
    }
    return urls;
}

std::expected<UpdateInfo, QString> parse_update_manifest(const QByteArray& json, const QUrl& base) {
    const QJsonDocument outer = QJsonDocument::fromJson(json);
    if (!outer.isObject()) {
        return std::unexpected(QStringLiteral("服务器给的更新清单格式不对"));
    }
    const QByteArray manifest = outer.object().value(QStringLiteral("manifest")).toString().toUtf8();
    const std::optional<crypto::Bytes> signature =
        crypto::base64_decode(outer.object().value(QStringLiteral("signature")).toString().toStdString());
    const auto manifest_bytes = std::span(reinterpret_cast<const std::uint8_t*>(manifest.constData()),
                                          static_cast<std::size_t>(manifest.size()));
    if (manifest.isEmpty() || !signature || !crypto::verify_ecdsa_p256(kUpdatePublicKey, manifest_bytes, *signature)) {
        return std::unexpected(QStringLiteral("更新清单的签名对不上（可能被人改过），为了安全不更新"));
    }

    // 签名对了，内容就是发布者写的；下面的检查防的是发布脚本自己出错
    const QJsonObject info = QJsonDocument::fromJson(manifest).object();
    UpdateInfo result;
    result.version = info.value(QStringLiteral("version")).toString();
    const QString file = info.value(QStringLiteral("file")).toString();
    result.size = static_cast<qint64>(info.value(QStringLiteral("size")).toDouble());
    result.sha256 = QByteArray::fromHex(info.value(QStringLiteral("sha256")).toString().toLatin1());
    result.notes = info.value(QStringLiteral("notes")).toString().trimmed();
    // 文件名只许字母数字和 . _ -：安装包必须和清单在同一个目录，不能指到别的网站去
#if defined(__APPLE__)
    static const QRegularExpression kFileName(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*\\.dmg$"));
#else
    static const QRegularExpression kFileName(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*\\.exe$"));
#endif
    if (!is_release_version(result.version.toStdString()) || !kFileName.match(file).hasMatch() || result.size <= 0 ||
        result.size > kMaxInstallerBytes || result.sha256.size() != 32) {
        return std::unexpected(QStringLiteral("服务器给的更新清单内容不完整"));
    }
    // 直连地址（可选）：只认 https 开头、/ 结尾的目录，不对的跳过（不至于因此不能更新）。
    // 地址本身随清单一起签过名，安装包下完照样核对 SHA-256，所以直连这条路并不需要比 Cloudflare 更可信
    for (const QJsonValue& value : info.value(QStringLiteral("mirrors")).toArray()) {
        const QUrl mirror(value.toString(), QUrl::StrictMode);
        if (result.urls.size() < kMaxMirrors && mirror.isValid() && mirror.scheme() == QLatin1String("https") &&
            !mirror.host().isEmpty() && mirror.path().endsWith(QLatin1Char('/')) && !mirror.hasQuery() &&
            !mirror.hasFragment()) {
            result.urls.append(mirror.resolved(QUrl(file)));
        } else {
            log_warn("更新清单里的直连地址不对，跳过：{}", value.toString().toStdString());
        }
    }
    result.urls.append(base.resolved(QUrl(file)));  // 最后退回清单所在的目录（经 Cloudflare，慢但一直在）
    return result;
}

bool running_installed_copy() {
#if defined(__APPLE__)
    const QString app_dir = QCoreApplication::applicationDirPath();
    return app_dir.contains(QStringLiteral(".app/Contents/MacOS")) &&
           (app_dir.startsWith(QStringLiteral("/Applications/")) ||
            app_dir.startsWith(QDir::homePath() + QStringLiteral("/Applications/")));
#else
    return QFileInfo::exists(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("unins000.exe")));
#endif
}

Updater::Updater(QObject* parent) : QObject(parent) {
    use_system_proxy();  // 和别的联网功能一样跟随系统代理
}

Updater::~Updater() {
    // 退出时还在检查、下载：先断开回调再中止，免得回调在析构途中被调用
    if (check_reply_) {
        check_reply_->disconnect(this);
        check_reply_->abort();
    }
    if (download_reply_) {
        download_reply_->disconnect(this);
        download_reply_->abort();
        close_download(false);
    }
}

void Updater::check(bool manual) {
    if (checking()) {
        manual_ = manual_ || manual;  // 自动检查正在进行时用户又点了：结果按手动的来报
        return;
    }
    const QList<QUrl> urls = update_manifest_urls();
    if (urls.isEmpty() || !tls_ready(urls.back())) {
        if (manual) {
            emit check_failed(urls.isEmpty() ? QStringLiteral("这个版本没有配置更新服务器")
                                             : QStringLiteral("程序目录里缺少 TLS 插件（tls 文件夹），连不上服务器"),
                              true);
        }
        return;
    }
    manual_ = manual;
    QSettings().setValue(kLastCheckKey, QDateTime::currentDateTimeUtc());  // 先记下：连不上也别每小时重试
    check_urls_ = urls;
    // 和账号请求一样：上一次连上的是主地址（直连不通）就先试主地址
    check_index_ = first_vault_server(urls.size());
    start_check();
}

void Updater::start_check() {
    const bool last = check_index_ == static_cast<int>(check_urls_.size()) - 1;  // 最后一个地址：多等一会儿
    check_reply_ = network_.get(make_request(check_urls_[check_index_], last ? kCheckTimeoutMs : kDirectCheckTimeoutMs));
    connect(check_reply_, &QNetworkReply::finished, this, &Updater::on_check_finished);
}

void Updater::check_if_due() {
    const QDateTime last = QSettings().value(kLastCheckKey).toDateTime();
    if (last.isValid()) {
        const qint64 elapsed = last.secsTo(QDateTime::currentDateTimeUtc());
        if (elapsed >= 0 && elapsed < kAutoCheckIntervalSecs) {
            return;  // 改过系统时间（elapsed 为负）时照样检查
        }
    }
    check(false);
}

void Updater::on_check_finished() {
    QNetworkReply* reply = check_reply_;
    check_reply_ = nullptr;
    reply->deleteLater();
    const bool manual = manual_;
    // 直连地址先试：连不上、或者拿回来的不是签名对得上的清单（被拦成网页之类），换主地址再拿一次
    const bool more = check_index_ + 1 < static_cast<int>(check_urls_.size());
    if (reply->error() != QNetworkReply::NoError) {
        log_warn("检查更新失败（{}）：{}", check_urls_[check_index_].host().toStdString(), reply->errorString().toStdString());
        if (more) {
            ++check_index_;
            start_check();
            return;
        }
        emit check_failed(network_error_text(reply), manual);
        return;
    }
    const QByteArray body = reply->read(kMaxManifestBytes);
    // 安装包最后退回的下载地址按主地址的清单目录算：清单是从直连拿的也一样，直连不通时还有 Cloudflare 这条路
    const std::expected<UpdateInfo, QString> info = parse_update_manifest(body, check_urls_.back());
    if (!info) {
        log_warn("检查更新（{}）：{}", check_urls_[check_index_].host().toStdString(), info.error().toStdString());
        if (more) {
            ++check_index_;
            start_check();
            return;
        }
        emit check_failed(info.error(), manual);
        return;
    }
    remember_vault_server(check_index_);
    if (compare_versions(info->version.toStdString(), kVersion) <= 0) {
        log_debug("检查更新：已经是最新版（服务器上是 {}）", info->version.toStdString());
        emit up_to_date(manual);
        return;
    }
    log_info("检查更新：有新版本 {}（现在是 {}）", info->version.toStdString(), kVersion);
    emit update_available(*info, manual);
}

void Updater::download(const UpdateInfo& info) {
    if (downloading()) {
        return;
    }
    const QString folder = download_folder();
    QDir(folder).removeRecursively();  // 以前下过的安装包没用了
    if (!QDir().mkpath(folder)) {
        emit download_failed(QStringLiteral("没法在临时文件夹里建目录：%1").arg(QDir::toNativeSeparators(folder)));
        return;
    }
    // 每个地址上的文件名都一样（都是清单里的 file）
    file_ = std::make_unique<QFile>(QDir(folder).filePath(QFileInfo(info.urls.constLast().path()).fileName()));
    if (!file_->open(QIODevice::WriteOnly)) {
        const QString error = file_->errorString();
        file_.reset();
        emit download_failed(QStringLiteral("没法保存安装包：%1").arg(error));
        return;
    }
    download_info_ = info;
    attempt_ = 0;
    start_download_attempt();
}

void Updater::start_download_attempt() {
    file_->resize(0);  // 换地址重下：上一个地址下了一半的不要
    file_->seek(0);
    hash_.reset();
    received_ = 0;
    download_error_.clear();
    const QUrl& url = download_info_.urls.at(attempt_);
    const bool last = attempt_ + 1 == download_info_.urls.size();
    log_info("下载新版本 {} 的安装包：{}", download_info_.version.toStdString(), url.toString().toStdString());
    download_reply_ = network_.get(make_request(url, last ? kDownloadStallMs : kDownloadStallBeforeFallbackMs));
    connect(download_reply_, &QNetworkReply::readyRead, this, &Updater::on_download_ready_read);
    connect(download_reply_, &QNetworkReply::finished, this, &Updater::on_download_finished);
}

void Updater::on_download_ready_read() {
    const QByteArray chunk = download_reply_->readAll();
    received_ += chunk.size();
    if (received_ > download_info_.size) {
        download_error_ = QStringLiteral("下载的安装包比清单里写的大，没有安装");
        download_reply_->abort();
        return;
    }
    if (file_->write(chunk) != chunk.size()) {
        download_error_ = QStringLiteral("保存安装包失败：%1（磁盘满了？）").arg(file_->errorString());
        download_reply_->abort();
        return;
    }
    hash_.addData(chunk);
    emit download_progress(received_, download_info_.size);
}

void Updater::on_download_finished() {
    QNetworkReply* reply = download_reply_;
    if (reply == nullptr) {
        return;  // 已经被取消：cancel_download 收拾过了
    }
    if (reply->bytesAvailable() > 0 && download_error_.isEmpty()) {
        on_download_ready_read();  // 最后一块数据可能和 finished 一起到
    }
    download_reply_ = nullptr;
    reply->deleteLater();
    QString error = download_error_;
    if (error.isEmpty() && reply->error() != QNetworkReply::NoError) {
        error = network_error_text(reply);
    }
    if (error.isEmpty() && (received_ != download_info_.size || hash_.result() != download_info_.sha256)) {
        error = QStringLiteral("下载的安装包和清单对不上（可能下载出错或被人改过），没有安装");
    }
    if (!error.isEmpty() && attempt_ + 1 < download_info_.urls.size()) {
        // 还有别的地址：换下一个从头下（进度条会从 0 重新走）
        log_warn("从 {} 下载更新失败（{}），换下一个地址", reply->url().toString().toStdString(), error.toStdString());
        ++attempt_;
        start_download_attempt();
        return;
    }
    if (!error.isEmpty()) {
        log_warn("下载更新失败：{}", error.toStdString());
        close_download(false);
        emit download_failed(error);
        return;
    }
    const QString path = file_->fileName();
    close_download(true);
    log_info("新版本 {} 的安装包下载好了：{}", download_info_.version.toStdString(), path.toStdString());
    emit downloaded(path);
}

void Updater::cancel_download() {
    if (!download_reply_) {
        return;
    }
    QNetworkReply* reply = download_reply_;
    download_reply_ = nullptr;  // 先清掉：abort 会同步发 finished，那边看到为空就不报错
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
    close_download(false);
}

void Updater::close_download(bool keep) {
    if (!file_) {
        return;
    }
    file_->close();
    if (!keep) {
        file_->remove();
    }
    file_.reset();
}

void Updater::skip_version(const QString& version) { QSettings().setValue(kSkippedKey, version); }

QString Updater::skipped_version() { return QSettings().value(kSkippedKey).toString(); }

}  // namespace mp::ui
