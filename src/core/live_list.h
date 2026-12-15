#pragma once

// 直播列表（电视直播、平台直播的频道表）的解析，只做纯计算（下载在界面层）。认两种常见写法：
//
//   m3u（IPTV 播放器通用）：
//     #EXTM3U x-tvg-url="…"
//     #EXTINF:-1 tvg-name="CCTV1" tvg-logo="https://…/CCTV1.png" group-title="央视频道",CCTV-1 综合
//     http://…/cctv1.m3u8
//   （分组也可以写成单独一行 #EXTGRP:央视频道）
//
//   txt（TVBox、DIYP 一类用的）：
//     央视频道,#genre#
//     CCTV1,http://a/1.m3u8#http://b/1.m3u8      ← 一行几条线路用 # 隔开
//     CCTV1,http://c/1.flv$备用                    ← $ 后面是线路的名字，不是地址的一部分
//
// 同一个分组里同名的频道（m3u 里常常一个频道写好几行，每行一个地址）合并成一个，地址当它的几条线路。

#include <string>
#include <string_view>
#include <vector>

namespace mp {

struct LiveChannel {
    std::string name;
    std::string logo;               // 台标地址（m3u 的 tvg-logo），没有为空
    std::vector<std::string> urls;  // 线路：第一条打不开换下一条
};

struct LiveGroup {
    std::string name;  // 分组名（group-title / #genre# 那行）；没写分组的归到"未分组"
    std::vector<LiveChannel> channels;
};

// 解析直播列表。顺序照列表里第一次出现的顺序；没有频道的分组不要。
// 只收播放器放得了的地址：http(s)、rtmp、rtsp（别的写法，如 TVBox 的 proxy://、p2p://，丢掉；一条线路都不剩的频道也丢掉）
[[nodiscard]] std::vector<LiveGroup> parse_live_list(std::string_view text);

// 这个地址是不是播放器放得了的直播地址（见上）
[[nodiscard]] bool is_live_stream_url(std::string_view url);

}  // namespace mp
