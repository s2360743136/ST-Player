package com.stplayer.android.core

// 直播列表（电视直播、平台直播的频道表）的解析，和电脑版 core/live_list.cpp 同样的规则。认两种写法：
//   m3u：#EXTINF:-1 tvg-logo="…" group-title="央视频道",CCTV-1 综合  下一行是地址（分组也可以写成 #EXTGRP:央视频道）
//   txt（TVBox、DIYP 用的）：「央视频道,#genre#」开一个分组，「CCTV1,地址1#地址2」一行一个频道（# 隔开几条线路，$ 后面是线路名）
// 同一个分组里同名的频道合并成一个，地址当它的几条线路

data class LiveChannel(
    val name: String,
    val logo: String,        // 台标地址（m3u 的 tvg-logo），没有为空
    val urls: List<String>,  // 线路：第一条打不开换下一条
)

data class LiveGroup(val name: String, val channels: List<LiveChannel>)

object LiveList {
    private const val UNGROUPED = "未分组"

    // 播放器放得了的地址：http(s)、rtmp、rtsp（TVBox 的 proxy://、p2p:// 这些不要）
    fun isStreamUrl(url: String): Boolean =
        listOf("http://", "https://", "rtmp://", "rtsp://").any { url.length > it.length && url.startsWith(it, ignoreCase = true) }

    // 顺序照列表里第一次出现的顺序；没有频道的分组、一条能放的线路都没有的频道不要
    fun parse(text: String): List<LiveGroup> {
        val lines = text.removePrefix("\uFEFF").split('\n')
        val m3u = lines.any { trim(it).let { line -> line.startsWith("#EXTM3U", true) || line.startsWith("#EXTINF", true) } }
        return if (m3u) parseM3u(lines) else parseTxt(lines)
    }

    private fun trim(text: String) = text.trim { it == ' ' || it == '\t' || it == '\r' || it == '\n' }

    private fun parseM3u(lines: List<String>): List<LiveGroup> {
        val builder = Builder()
        var pending = false  // 上一行 #EXTINF 说的频道：等下一行的地址
        var name = ""
        var logo = ""
        var group = ""
        var extgrp = ""      // #EXTGRP: 写的分组（#EXTINF 里没写 group-title 时用它）
        for (raw in lines) {
            val line = trim(raw)
            when {
                line.isEmpty() -> continue
                line.startsWith("#EXTINF:", true) -> {
                    pending = true
                    name = extinfName(line).ifEmpty { attribute(line, "tvg-name") }
                    logo = attribute(line, "tvg-logo")
                    group = attribute(line, "group-title")
                }
                line.startsWith("#EXTGRP:", true) -> extgrp = trim(line.substring(8))
                line.startsWith("#") -> continue  // #EXTM3U、#EXTVLCOPT 之类
                else -> {
                    builder.add(group.ifEmpty { extgrp }, if (pending) name else "", if (pending) logo else "", line)
                    pending = false
                    name = ""
                    logo = ""
                    group = ""
                }
            }
        }
        return builder.build()
    }

    private fun parseTxt(lines: List<String>): List<LiveGroup> {
        val builder = Builder()
        var group = ""
        for (raw in lines) {
            val line = trim(raw)
            if (line.isEmpty() || line.startsWith("#") || line.startsWith("//")) continue
            val comma = line.indexOf(',')
            if (comma < 0) continue
            val name = trim(line.substring(0, comma))
            val rest = trim(line.substring(comma + 1))
            if (rest.startsWith("#genre#", true)) {
                group = name
                continue
            }
            for (url in rest.split('#')) builder.add(group, name, "", url)  // 一行几条线路用 # 隔开
        }
        return builder.build()
    }

    // #EXTINF 行里的属性 key="value"（key 不区分大小写）。key 前面要是空白，免得 tvg-name 匹配到 x-tvg-name。没有返回空
    private fun attribute(line: String, key: String): String {
        var from = 0
        while (true) {
            val found = line.indexOf(key, from, ignoreCase = true)
            if (found < 0) return ""
            val after = found + key.length
            val boundary = found == 0 || line[found - 1] == ' ' || line[found - 1] == '\t'
            if (boundary && after + 1 < line.length && line[after] == '=' && line[after + 1] == '"') {
                val end = line.indexOf('"', after + 2)
                return if (end < 0) "" else trim(line.substring(after + 2, end))
            }
            from = found + 1
        }
    }

    // #EXTINF 行逗号后面的频道名。属性值里也可能有逗号：只认引号外面的第一个
    private fun extinfName(line: String): String {
        var quoted = false
        for (i in line.indices) {
            if (line[i] == '"') quoted = !quoted
            else if (line[i] == ',' && !quoted) return trim(line.substring(i + 1))
        }
        return ""
    }

    // 按分组、频道名攒起来：同一分组里同名的合并，地址当线路（重复的只留一个）
    private class Builder {
        private val groups = LinkedHashMap<String, LinkedHashMap<String, Pair<String, MutableList<String>>>>()
        private var unnamed = 0

        fun add(rawGroup: String, rawName: String, logo: String, rawUrl: String) {
            // 地址后面带的附加写法去掉：txt 里 "地址$线路名"，m3u 里 Kodi 的 "地址|User-Agent=…"
            var url = trim(rawUrl)
            val cut = url.indexOfFirst { it == '$' || it == '|' }
            if (cut >= 0) url = trim(url.substring(0, cut))
            if (!isStreamUrl(url)) return
            val group = trim(rawGroup).ifEmpty { UNGROUPED }
            val name = trim(rawName).ifEmpty { "频道 ${++unnamed}" }  // 只有地址、没写名字的
            val channels = groups.getOrPut(group) { LinkedHashMap() }
            val existing = channels[name]
            if (existing == null) {
                channels[name] = logo to mutableListOf(url)
                return
            }
            if (existing.first.isEmpty() && logo.isNotEmpty()) channels[name] = logo to existing.second
            if (url !in existing.second) existing.second += url
        }

        fun build(): List<LiveGroup> = groups.map { (group, channels) ->
            LiveGroup(group, channels.map { (name, value) -> LiveChannel(name, value.first, value.second.toList()) })
        }
    }
}
