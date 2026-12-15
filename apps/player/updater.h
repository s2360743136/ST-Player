#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <expected>
#include <memory>

class QNetworkReply;

namespace mp::ui {

// 服务器上的一个新版本（来自签过名的更新清单 latest.json）
struct UpdateInfo {
    QString version;    // 如 "0.2.0"
    // 安装包的下载地址，按顺序试：先是清单里写的直连地址（mirrors），最后是清单所在的目录。
    // 清单所在的服务器在 Cloudflare 后面，国内下载只有 0.5 MB/s 左右，直连能到 6 MB/s
    QList<QUrl> urls;
    qint64 size = 0;    // 安装包字节数
    QByteArray sha256;  // 安装包的 SHA-256（32 字节）：下载完核对，对不上就不装
    QString notes;      // 更新内容，给用户看的
};

// 更新清单的地址：钥匙服务器（vault_server_url，开发时可以用环境变量 ST_PLAYER_SERVER 换成本机）下的
// /update/latest.json。编译时没配置服务器的为空，这时不检查更新
[[nodiscard]] QUrl update_manifest_url();
// 检查更新时按先后试的清单地址：钥匙服务器的直连地址在前（见 vault_server_urls），主地址兜底。
// 清单是签过名的，从哪条路拿来都一样可信
[[nodiscard]] QList<QUrl> update_manifest_urls();

// 校验并解析更新清单。清单是 {"manifest": "<一段 JSON 文本>", "signature": "<base64>"}：
// 签名是发布者用自己电脑上的私钥（scripts/publish-update.ps1）对 manifest 这段文本的 UTF-8 字节签的
// ECDSA P-256，程序里只带公钥。服务器被人动了手脚、或者有人冒充服务器，换掉的安装包也装不上。
// manifest 里有 version、file（安装包文件名，只许字母数字和 . _ -）、size、sha256（十六进制）、notes，
// 还可以有 mirrors（直连下载的目录，https 开头、/ 结尾）。base 是清单自己的地址，最后一个下载地址按它算
[[nodiscard]] std::expected<UpdateInfo, QString> parse_update_manifest(const QByteArray& json, const QUrl& base);

// 这份程序是不是用安装包装的（目录里有 Inno Setup 的卸载程序）。直接运行编译出来的 exe 时不自动检查更新，
// 点了更新也不装：安装包会装到另一个地方去
[[nodiscard]] bool running_installed_copy();

// 检查、下载更新。只管联网和核对；问不问用户、什么时候装由主窗口决定
class Updater : public QObject {
    Q_OBJECT

public:
    explicit Updater(QObject* parent = nullptr);
    ~Updater() override;

    // 现在就去服务器看有没有新版本。manual：用户点了"检查更新"，没有新版本、出错都要告诉他；
    // 自动检查时这些都不打扰用户。正在检查时什么也不做
    void check(bool manual);
    // 离上次自动检查过了一天才检查（主窗口定时调用：程序一连开几天也能查到新版本）
    void check_if_due();
    [[nodiscard]] bool checking() const { return check_reply_ != nullptr; }

    // 下载安装包到临时文件夹，边下边算 SHA-256，下完核对大小和 SHA-256。info.urls 一个不行换下一个，
    // 都不行才报 download_failed。正在下载时什么也不做
    void download(const UpdateInfo& info);
    // 取消下载（删掉下了一半的文件，不发 download_failed）
    void cancel_download();
    [[nodiscard]] bool downloading() const { return download_reply_ != nullptr; }

    // 用户点了"跳过这个版本"：自动检查不再提醒它（手动检查照样提示）
    static void skip_version(const QString& version);
    [[nodiscard]] static QString skipped_version();

signals:
    void update_available(const mp::ui::UpdateInfo& info, bool manual);
    void up_to_date(bool manual);
    void check_failed(const QString& message, bool manual);
    void download_progress(qint64 received, qint64 total);
    void downloaded(const QString& installer_path);  // 已经核对过大小和 SHA-256
    void download_failed(const QString& message);

private:
    // 用 check_urls_[check_index_] 拿一次清单（见 check）
    void start_check();
    void on_check_finished();
    // 从 download_info_.urls[attempt_] 从头下载（换地址重试时文件清空、SHA-256 重算）
    void start_download_attempt();
    void on_download_ready_read();
    void on_download_finished();
    // 下载结束（成功、失败、取消）后关文件、清状态；keep 为 false 时删掉文件
    void close_download(bool keep);

    QNetworkAccessManager network_;
    QPointer<QNetworkReply> check_reply_;
    QList<QUrl> check_urls_;  // 这次检查要试的清单地址（update_manifest_urls）
    int check_index_ = 0;     // 正在试第几个
    bool manual_ = false;  // 正在进行的这次检查是不是用户点的

    QPointer<QNetworkReply> download_reply_;
    UpdateInfo download_info_;
    qsizetype attempt_ = 0;  // 正在试 download_info_.urls 里的第几个地址
    std::unique_ptr<QFile> file_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    qint64 received_ = 0;
    QString download_error_;  // 下载途中发现的问题（比清单说的大、写不进磁盘），结束时报给用户
};

}  // namespace mp::ui
