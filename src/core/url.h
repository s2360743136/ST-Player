#pragma once

#include <string>
#include <string_view>

namespace mp {

// 是否带 URL 协议头（如 "http://"、"rtsp://"、"file://"）。
// Windows 路径 "C:\a.mp4"、"\\server\share\a.mp4" 都不算。
[[nodiscard]] bool has_url_scheme(std::string_view text);

// 是否网络地址：带协议头且不是 file://
[[nodiscard]] bool is_network_url(std::string_view text);

// 给界面显示的短名字：
//   "D:\\视频\\a.mp4"                          -> "a.mp4"
//   "https://example.com/live/index.m3u8?t=1"  -> "index.m3u8"   （去掉查询参数）
//   "rtsp://admin:123@192.168.1.10:554/"       -> "192.168.1.10:554"（去掉账号密码）
[[nodiscard]] std::string display_name(std::string_view path_or_url);

// 隐藏 URL 里的密码，用于写日志："rtsp://admin:123@host/x" -> "rtsp://admin:***@host/x"
[[nodiscard]] std::string redact_credentials(std::string_view path_or_url);

}  // namespace mp
