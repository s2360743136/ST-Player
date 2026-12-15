#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>

#include <expected>
#include <functional>

namespace mp::ui {

// 钥匙服务器的地址（不含 /api/v1）：编译时通过 CMake 的 MP_VAULT_SERVER_URL 指定（如 https://player.example.com）；
// 设了环境变量 ST_PLAYER_SERVER 就用它（开发时连本机起的测试服务，见 server/README.md）。都没有时为空
[[nodiscard]] QUrl vault_server_url();
// 请求钥匙服务器时按先后试的地址：直连地址（MP_VAULT_DIRECT_URL，国内不经 Cloudflare，快很多）在前，
// 主地址（vault_server_url）兜底。设了 ST_PLAYER_SERVER 时只有它（除非另设了 ST_PLAYER_DIRECT_SERVER）；没配主地址时为空
[[nodiscard]] QList<QUrl> vault_server_urls();
// 这个地址回过钥匙服务器自己的回应（连上了）：之后的请求先试它。直连不通的网络里就不用每次都先等直连超时；
// 改走主地址以后过 10 分钟再从直连试起（网络恢复了、换了网络）。VaultClient、检查更新都用
void remember_vault_server(int index);
// 这次先试 vault_server_urls() 里的第几个（见 remember_vault_server）；count 是地址个数
[[nodiscard]] int first_vault_server(qsizetype count);

// 请求失败：status 是 HTTP 状态码（0 表示网络不通、没收到服务器的回应），
// code 给程序判断（服务器定义的，如 "login_required"、"share_expired"），message 直接给用户看
struct VaultError {
    int status = 0;
    QString code;
    QString message;
};

using VaultResult = std::expected<QJsonObject, VaultError>;
using VaultCallback = std::function<void(const VaultResult& result)>;

// 和钥匙服务器说话：JSON 进、JSON 出，带上登录令牌。请求是异步的，结果回到界面线程
class VaultClient : public QObject {
    Q_OBJECT

public:
    explicit VaultClient(QObject* parent = nullptr);
    ~VaultClient() override;

    VaultClient(const VaultClient&) = delete;
    VaultClient& operator=(const VaultClient&) = delete;

    void set_token(const QString& token) { token_ = token; }
    [[nodiscard]] const QString& token() const noexcept { return token_; }

    // method 是 "GET" / "POST" / "PUT" / "DELETE"，path 是 /api/v1 后面的部分（如 "/auth/login"）。
    // context 销毁以后不再回调（对话框关了，晚到的结果直接丢掉）
    void call(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
              VaultCallback callback);

private:
    // 用 bases[index] 发一次；没收到钥匙服务器的回应、而且还有没试过的地址时换下一个（attempt 从 1 数）
    void send(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
              VaultCallback callback, const QList<QUrl>& bases, int index, int attempt);

    QNetworkAccessManager network_;
    QString token_;
};

}  // namespace mp::ui
