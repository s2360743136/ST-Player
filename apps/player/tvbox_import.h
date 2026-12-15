#pragma once

#include <QByteArray>
#include <QList>
#include <QStringList>
#include <QUrl>

#include <expected>
#include <optional>

#include "live_sources.h"
#include "video_sources.h"

class QWidget;

namespace mp::ui {

// 从 TVBox 配置里拿得出来、ST-Player 用得上的东西
struct TvboxImport {
    QList<VideoSource> sources;  // sites 里 type 0/1 的站点：就是苹果CMS 接口（type 0 是 XML 写法，换成 JSON 的地址）；
                                 // 还有 B 站的插件站点（csp_Bili…），认成 B 站视频源（地址 "bilibili:分类清单地址"）
    int bili_sites = 0;          // sources 里有几个是 B 站的
    QList<LiveSource> lives;     // lives 里的直播列表（m3u / txt 地址）
    int plugin_sites = 0;        // 用不了的站点：type 3 的爬虫插件（csp_ 开头，要在 TVBox 里运行的 Java 代码）、JS 源等
    int plugin_lives = 0;        // 用不了的直播：插件型的、地址不是 http(s) 的
    QStringList depots;          // 多仓配置（一个地址里列着几份配置）：每份一行「名称  地址」；这种配置自己没有站点
};

// 解析配置地址返回的内容（图片伪装、base64、注释这些包装见 core/tvbox_config.h）。
// base：配置自己的地址，里面 ./ 开头的相对地址按它补全。认不出时返回给人看的原因
[[nodiscard]] std::expected<TvboxImport, QString> parse_tvbox_config(const QByteArray& raw, const QUrl& base);

// 「从 TVBox 配置导入」对话框：填配置地址、取下来解析。取消、出错（对话框里会说原因）返回空
[[nodiscard]] std::optional<TvboxImport> run_tvbox_import_dialog(QWidget* parent);

}  // namespace mp::ui
