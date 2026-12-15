package com.stplayer.android.core

// 苹果CMS（v10）"资源站接口"的字符串处理：拼请求地址、搜索联想地址、百分号编码。
// 和电脑版 src/core/cms_api.cpp 逐字一致（两边拼出的地址一样，采集站那边看到的请求也一样）。
//
// 接口约定：地址一般是 https://域名/api.php/provide/vod/，也有人只给到域名
//   搜索 ?ac=videolist&wd=关键词[&pg=页码]   详情 ?ac=videolist&ids=编号   最新 ?ac=videolist[&pg=页码]
//   分类 ?ac=videolist&t=小类编号             分类表 ?ac=list
object CmsApi {
    enum class Action {
        Search,    // value 是关键词
        Detail,    // value 是影片编号（多个用逗号连起来）
        List,      // 最新更新，不用 value
        Category,  // 某个小类的最新更新，value 是 type_id（按大类查几乎是空的，片子都挂在小类上）
        Classes,   // 分类表（ac=list）
    }

    private const val API_PATH = "/api.php/provide/vod"

    // 只去 ASCII 的空格、制表、回车、换行（和电脑版的 trim 一样，不动全角空格）
    fun trimAscii(text: String): String = text.trim { it == ' ' || it == '\t' || it == '\r' || it == '\n' }

    // 只比 ASCII 字母的大小写
    private fun containsIgnoreAsciiCase(text: String, needle: String): Boolean =
        text.lowercase(java.util.Locale.ROOT).contains(needle.lowercase(java.util.Locale.ROOT))

    // 拼出请求地址。base 是用户填的接口地址；page 从 1 开始，1 时不带页码参数
    fun requestUrl(base: String, action: Action, value: String = "", page: Int = 1): String {
        // 地址里可能带着参数（访问令牌 ?token=xxx）：先拆下来，补路径只动 ? 前面那段，参数原样接回去
        var address = trimAscii(base)
        var query = ""
        val mark = address.indexOf('?')
        if (mark >= 0) {
            query = address.substring(mark + 1)
            address = address.substring(0, mark)
        }
        query = query.trimEnd('&')
        val url = StringBuilder(address)
        // 只填到域名时补上标准路径；已经写到 /api.php/provide/vod（含 …/vod/at/json）或路径里有 .php 的照原样用
        if (!containsIgnoreAsciiCase(url.toString(), API_PATH) && !containsIgnoreAsciiCase(url.toString(), ".php")) {
            while (url.isNotEmpty() && url.last() == '/') url.setLength(url.length - 1)
            url.append(API_PATH).append('/')
        }
        url.append('?')
        if (query.isNotEmpty()) url.append(query).append('&')
        url.append(if (action == Action.Classes) "ac=list" else "ac=videolist")
        when (action) {
            Action.Category -> url.append("&t=").append(percentEncode(trimAscii(value)))
            Action.Search -> url.append("&wd=").append(percentEncode(trimAscii(value)))
            Action.Detail -> url.append("&ids=").append(percentEncode(trimAscii(value)))
            Action.List, Action.Classes -> Unit
        }
        if (page > 1) url.append("&pg=").append(page)
        return url.toString()
    }

    // 苹果CMS 网站自带的搜索联想：站点根目录 + /index.php/ajax/suggest?mid=1&wd=关键词&limit=条数。
    // 有的站关掉了采集接口的关键词搜索（如茅台资源），这个往往还开着：按片名找到编号，再按编号取详情。
    // 站点根目录取 scheme://域名[:端口]，接口地址里的参数（令牌）不带过去。不是 http(s) 地址时返回空
    fun suggestUrl(base: String, keyword: String, limit: Int): String {
        val address = trimAscii(base)
        val schemeEnd = address.indexOf("://")
        if (schemeEnd < 0) return ""
        val scheme = address.substring(0, schemeEnd).lowercase(java.util.Locale.ROOT)
        if (scheme != "http" && scheme != "https") return ""
        var hostEnd = address.indexOfAny(charArrayOf('/', '?', '#'), schemeEnd + 3)
        if (hostEnd < 0) hostEnd = address.length
        if (hostEnd <= schemeEnd + 3) return ""  // 没有域名
        return address.substring(0, hostEnd) + "/index.php/ajax/suggest?mid=1&wd=" +
            percentEncode(trimAscii(keyword)) + "&limit=" + limit
    }

    // URL 查询参数的百分号编码：按 UTF-8 字节，字母、数字和 - . _ ~ 原样保留，其余 %XX（大写）。
    // 空格是 %20：不能用 java.net.URLEncoder（它把空格编成 +、不编码 *）
    fun percentEncode(text: String): String {
        val hex = "0123456789ABCDEF"
        val out = StringBuilder()
        for (byte in text.toByteArray(Charsets.UTF_8)) {
            val c = byte.toInt() and 0xFF
            val unreserved = c in 'a'.code..'z'.code || c in 'A'.code..'Z'.code || c in '0'.code..'9'.code ||
                c == '-'.code || c == '.'.code || c == '_'.code || c == '~'.code
            if (unreserved) {
                out.append(c.toChar())
            } else {
                out.append('%').append(hex[c shr 4]).append(hex[c and 0x0F])
            }
        }
        return out.toString()
    }
}
