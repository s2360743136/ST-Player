package com.stplayer.android.core

import java.util.Locale

// 一集
data class CmsEpisode(val name: String, val url: String)

// 一条播放线路（同一部片子，不同的线路是不同的服务器或格式）
data class CmsLine(val name: String, val episodes: List<CmsEpisode>)

object PlayUrls {
    // 解析 vod_play_from、vod_play_url（和电脑版 parse_cms_play_urls 一致）：
    // 线路之间用 $$$ 隔开、和 vod_play_from 一一对应，集之间用 #，每集是"名称$地址"。
    // 不是 http(s) 的地址（网页播放器、本地路径）一律丢掉，一集都不剩的线路也不要。
    // 线路、集的下标都是过滤之后的下标：观看记录里存的就是它，两端必须一样
    fun parse(playFrom: String, playUrl: String): List<CmsLine> {
        val names = playFrom.split("$$$")
        val groups = playUrl.split("$$$")
        val lines = mutableListOf<CmsLine>()
        for ((g, group) in groups.withIndex()) {
            val name = if (g < names.size) CmsApi.trimAscii(names[g]) else ""
            val episodes = mutableListOf<CmsEpisode>()
            for ((i, raw) in group.split("#").withIndex()) {
                val item = CmsApi.trimAscii(raw)
                if (item.isEmpty()) continue  // 下标 i 照样往后数："第N集"按原始位置起名
                val dollar = item.indexOf('$')
                val episodeName = if (dollar < 0) "" else CmsApi.trimAscii(item.substring(0, dollar))
                val url = CmsApi.trimAscii(if (dollar < 0) item else item.substring(dollar + 1))
                val lower = url.lowercase(Locale.ROOT)
                if (!lower.startsWith("http://") && !lower.startsWith("https://")) continue
                episodes += CmsEpisode(episodeName.ifEmpty { "第${i + 1}集" }, url)
            }
            if (episodes.isNotEmpty()) lines += CmsLine(name.ifEmpty { "线路${g + 1}" }, episodes)
        }
        return lines
    }

    // 默认线路：名字或第一集地址里带 m3u8 的优先（播放器直接能放，还能去广告），没有就第一条
    fun defaultLine(lines: List<CmsLine>): Int {
        val index = lines.indexOfFirst {
            it.name.lowercase(Locale.ROOT).contains("m3u8") ||
                it.episodes.firstOrNull()?.url?.lowercase(Locale.ROOT)?.contains(".m3u8") == true
        }
        return if (index < 0) 0 else index
    }

    // 地址的路径（不含 ? 后面）以 .m3u8 结尾：按 HLS 播放（去广告也只对它做）
    fun isHls(url: String): Boolean {
        val path = url.substringBefore('?').substringBefore('#')
        return path.lowercase(Locale.ROOT).endsWith(".m3u8")
    }
}
