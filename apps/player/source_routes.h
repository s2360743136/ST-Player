#pragma once

#include <QHash>
#include <QNetworkProxy>
#include <QString>

#include <optional>

namespace mp::ui {

// 视频源接口（搜索、详情、分类、海报）该直连还是走代理。
// 有的接口国内直连一连上就被断开（实测如意主域名 cj.rycjapi.com、1080、优质、iKun 的搜索接口），走代理才通；
// 而它们的视频 CDN 又只认国内 IP。所以播放器自己按域名选路：先直连，没收到回应（被断开、被拒、超时、TLS 握手失败）
// 或者回 403 就改走代理再试一次；记住每个域名哪条路通（要走代理的存进设置，过 7 天再先试直连，免得网络变了还一直绕路）。
// 视频本身（FFmpeg、分片预下载、测速）一直直连，不经过这里。只在界面线程里用
class SourceRoutes {
public:
    static SourceRoutes& instance();

    // 这个域名现在该走代理吗：记过要走代理（没过期），而且找得到代理
    [[nodiscard]] bool via_proxy(const QString& host);
    // 这次请求走 via_proxy 那条路收到了回应：记住（走代理的存进设置；直连通了就把以前的代理记录删掉）
    void succeeded(const QString& host, bool via_proxy);
    // 这次请求走 via_proxy 那条路没收到回应：改记成另一条路。另一条路走得通（直连失败时要有代理）返回 true，调用方再试一次
    bool switch_after_failure(const QString& host, bool via_proxy);
    // 备用代理：设置里填的 → 系统代理 → Windows 里记着的代理地址（开 TUN 时系统代理是关的，Clash Verge 会把地址留在那）→
    // 本机常用的代理端口 7897（Clash Verge）、7890（Clash）、10809（v2rayN）。找一次记住；没有为空
    [[nodiscard]] std::optional<QNetworkProxy> proxy();
    // 设置改了、或者代理连不上了：下次重新找
    void reset_proxy();
    // 直连、代理都不通：不记成要走代理（下次照旧先直连）
    void forget(const QString& host);

private:
    SourceRoutes() = default;
    void load();
    void save() const;

    bool loaded_ = false;
    QHash<QString, qint64> proxied_;  // 要走代理的域名 → 最后一次走代理成功的时间（UNIX 秒）
    bool proxy_checked_ = false;
    std::optional<QNetworkProxy> proxy_;
};

// 备用代理平时全自动找（见 SourceRoutes::proxy），界面上没有这一项。设置里 videoSources/fallbackProxy 可以手工指定
// （排查、测试用）："off" = 不用代理、只直连；"主机:端口" = HTTP 代理；"socks5://主机:端口" = SOCKS5 代理
[[nodiscard]] QString fallback_proxy_setting();
void save_fallback_proxy_setting(const QString& value);
// 给人看的：现在用的是哪个代理，如"127.0.0.1:7897"；没有为"没找到"
[[nodiscard]] QString describe_fallback_proxy();

}  // namespace mp::ui
