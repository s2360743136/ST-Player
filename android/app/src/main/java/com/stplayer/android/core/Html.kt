package com.stplayer.android.core

// 简介常常带 HTML：去掉标签，<br>、<p>、<div>、<li> 换成换行，常见的实体还原，多余的空白合并（和电脑版 strip_html 一致）
object Html {
    private val blockTags = setOf("br", "p", "div", "li")

    fun strip(html: String): String {
        val out = StringBuilder()
        var i = 0
        while (i < html.length) {
            val c = html[i]
            if (c == '<') {
                val close = html.indexOf('>', i + 1)
                if (close < 0) break  // 没有结束的 > ：后面全部丢掉
                var start = i + 1
                if (start < close && html[start] == '/') start++
                var end = start
                while (end < close && html[end] != ' ' && html[end] != '/') end++
                if (html.substring(start, end).lowercase() in blockTags) out.append('\n')
                i = close + 1
                continue
            }
            if (c == '&') {
                val semicolon = html.indexOf(';', i + 1)
                if (semicolon in (i + 1)..(i + 10)) {
                    val decoded = entity(html.substring(i + 1, semicolon))
                    if (decoded != null) {
                        out.append(decoded)
                        i = semicolon + 1
                        continue
                    }
                }
            }
            out.append(c)
            i++
        }
        // 每行去掉首尾空白、丢掉空行，行内连续的空白合成一个空格
        return out.split('\n')
            .map { line -> line.trim(' ', '\t', '\r', '\n').replace(Regex("[ \t\r]+"), " ") }
            .filter { it.isNotEmpty() }
            .joinToString("\n")
    }

    private fun entity(name: String): String? = when {
        name == "nbsp" -> " "
        name == "amp" -> "&"
        name == "lt" -> "<"
        name == "gt" -> ">"
        name == "quot" -> "\""
        name == "apos" -> "'"
        name.startsWith("#x") || name.startsWith("#X") -> codePoint(name.substring(2).toIntOrNull(16))
        name.startsWith("#") -> codePoint(name.substring(1).toIntOrNull())
        else -> null
    }

    private fun codePoint(value: Int?): String? =
        if (value != null && value in 1..0x10FFFF) String(Character.toChars(value)) else null
}

// 不是影视的分类（演员库、资讯、解说……）不显示，大类、小类都过滤（和电脑版 is_video_category 一致）
fun isVideoCategory(name: String): Boolean =
    listOf("演员", "明星", "资讯", "新闻", "解说", "公告").none { name.contains(it) }
