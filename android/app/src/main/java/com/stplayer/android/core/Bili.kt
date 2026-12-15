package com.stplayer.android.core

import java.util.Locale
import kotlin.math.roundToLong

// B 站（哔哩哔哩）视频源用到的字符串处理：视频源、剧集的地址写法，接口地址，时长、播放量、封面地址的整理，内置分类。
// 和电脑版 src/core/bilibili.cpp 逐条一致（两边存的地址一样，跟账号同步过去对面也认得）。网络请求、JSON 解析在 data/BiliRepository.kt。
//
// 视频源的地址（存在视频源列表里、跟账号同步）：
//   "bilibili:"                     用内置的分类（纪录片、演唱会……，每个分类其实是一个搜索关键词）
//   "bilibili:https://…/xxx.txt"    分类从这个地址取：TVBox 配置里 B 站站点（csp_Bili）的分类清单，
//                                   {"class":[{"type_name":"演唱会","type_id":"演唱会超清"},…]}，type_id 就是搜索关键词
// 一集的地址（存在观看历史里）："bilibili://video/BV1xx411c7mD/123456"（视频的 BV 号、这一 P 的 cid）。
// 这不是能直接播放的地址：播放前才拿它去请求真正的视频地址（B 站给的地址两小时后过期，不能存）
//
// 用的都是 B 站网页自己用的公开接口，不登录：搜索、热门、视频详情、播放地址（网页 HTML5 播放器那种，
// 音视频在一个 mp4 里，不登录一般给到 720P，不用 Referer 就能下）
object Bili {
    const val SOURCE_PREFIX = "bilibili:"
    // 匿名访客标识（buvid3 / buvid4）：网页第一次打开时也要这一个。不带它连着搜几次就会被拒（HTTP 412）
    const val SPI_URL = "https://api.bilibili.com/x/frontend/finger/spi"
    // 请 B 站接口时带的 Referer（和在网页上打开一样）
    const val REFERER = "https://www.bilibili.com/"

    private const val EPISODE_PREFIX = "bilibili://video/"
    private const val API = "https://api.bilibili.com"
    // 封面缩放参数：480×300（B 站封面是 16:10），jpg
    private const val COVER_SUFFIX = "@480w_300h.jpg"

    // 一集：视频的 BV 号 + 分 P 的 cid
    data class EpisodeRef(val bvid: String, val cid: Long)

    // 一个分类：编号就是搜索关键词
    data class Category(val id: String, val name: String)

    private fun String.startsWithIgnoreCase(prefix: String) = regionMatches(0, prefix, 0, prefix.length, ignoreCase = true)

    // 是不是 B 站视频源的地址（"bilibili:" 开头；"bilibili://" 开头的是一集的地址，不算）
    fun isSource(url: String): Boolean {
        val text = CmsApi.trimAscii(url)
        return text.startsWithIgnoreCase(SOURCE_PREFIX) && !text.startsWithIgnoreCase("bilibili://")
    }

    // B 站视频源的分类清单地址（"bilibili:" 后面那段 http(s) 地址）；用内置分类的、不是 B 站视频源的返回空
    fun classListUrl(sourceUrl: String): String {
        if (!isSource(sourceUrl)) return ""
        val rest = CmsApi.trimAscii(CmsApi.trimAscii(sourceUrl).substring(SOURCE_PREFIX.length))
        return if (rest.startsWithIgnoreCase("http://") || rest.startsWithIgnoreCase("https://")) rest else ""
    }

    // "bilibili://video/BV号/cid"
    fun episodeUrl(ref: EpisodeRef): String = "$EPISODE_PREFIX${ref.bvid}/${ref.cid}"

    // 认出一集的地址；不是（或者 BV 号、cid 不对）返回 null
    fun parseEpisodeUrl(url: String): EpisodeRef? {
        val text = CmsApi.trimAscii(url)
        if (!text.startsWithIgnoreCase(EPISODE_PREFIX)) return null
        val rest = text.substring(EPISODE_PREFIX.length)
        val slash = rest.indexOf('/')
        if (slash < 0) return null
        val bvid = rest.substring(0, slash)
        val cidText = rest.substring(slash + 1)
        if (cidText.isEmpty() || !cidText.all { it in '0'..'9' }) return null
        val cid = cidText.toLongOrNull() ?: return null
        if (!isBvid(bvid) || cid <= 0) return null
        return EpisodeRef(bvid, cid)
    }

    fun isEpisodeUrl(url: String): Boolean = parseEpisodeUrl(url) != null

    // BV 号："BV" 加 10 个字母数字（如 BV1xx411c7mD）
    fun isBvid(text: String): Boolean =
        text.length == 12 && text.startsWith("BV") && text.substring(2).all { it in '0'..'9' || it in 'a'..'z' || it in 'A'..'Z' }

    // 搜视频（一页 20 部）。order 为空是综合排序，别的：click 播放多、pubdate 最新、dm 弹幕多、stow 收藏多
    fun searchUrl(keyword: String, page: Int, order: String = ""): String {
        val url = "$API/x/web-interface/search/type?search_type=video&keyword=${CmsApi.percentEncode(keyword)}&page=${maxOf(page, 1)}"
        return if (order.isEmpty()) url else "$url&order=${CmsApi.percentEncode(order)}"
    }

    // 热门（一页 20 部）
    fun popularUrl(page: Int): String = "$API/x/web-interface/popular?ps=20&pn=${maxOf(page, 1)}"

    // 视频详情：标题、简介、UP 主、分 P、所在的合集
    fun viewUrl(bvid: String): String = "$API/x/web-interface/view?bvid=${CmsApi.percentEncode(bvid)}"

    // 播放地址：网页 HTML5 播放器那种（fnval=1 要 mp4；platform=html5 + high_quality=1 不登录也给到 720P、下载时不查 Referer）
    fun playUrl(ref: EpisodeRef): String =
        "$API/x/player/playurl?bvid=${CmsApi.percentEncode(ref.bvid)}&cid=${ref.cid}&qn=80&fnval=1&fourk=0&platform=html5&high_quality=1"

    // 封面地址整理："//i0.hdslb.com/…"、"http://…" 补成 https；B 站图床（hdslb.com）的图加上缩放参数，
    // 要 480×300 的 jpg（原图常有 1～2 MB，海报墙上用不着）。已经带了缩放参数（有 @）的不动
    fun coverUrl(pic: String): String {
        val text = CmsApi.trimAscii(pic)
        if (text.isEmpty()) return ""
        val url = when {
            text.startsWith("//") -> "https:$text"
            text.startsWithIgnoreCase("http://") -> "https://${text.substring(7)}"
            else -> text
        }
        val hostStart = url.indexOf("://")
        val hostEnd = if (hostStart < 0) -1 else url.indexOf('/', hostStart + 3)
        val host = if (hostEnd < 0) "" else url.substring(hostStart + 3, hostEnd)
        val lastSlash = url.lastIndexOf('/')
        return if (host.endsWith("hdslb.com") && url.indexOf('@', lastSlash) < 0) url + COVER_SUFFIX else url
    }

    // 搜索结果里的时长 "145:30"、"1:02:03" → 秒；认不出返回 null
    fun parseDuration(text: String): Int? {
        val trimmed = CmsApi.trimAscii(text)
        if (trimmed.isEmpty()) return null
        val parts = trimmed.split(':')
        if (parts.size > 3) return null
        var total = 0
        for (part in parts) {
            if (part.isEmpty() || !part.all { it in '0'..'9' }) return null
            total = total * 60 + (part.toIntOrNull() ?: return null)
        }
        return total
    }

    // 播放量给人看：950 → "950"，702196 → "70.2万"，12619769 → "1262万"，123456789 → "1.2亿"
    fun formatCount(count: Long): String {
        if (count < 0) return ""
        if (count < 10_000) return count.toString()
        if (count < 100_000_000) {
            val wan = count / 10_000.0
            // 四舍五入；一百万以上不要小数（"1262万" 比 "1262.0万" 好读）
            return (if (wan < 100.0) oneDecimal(Math.round(wan * 10.0) / 10.0) else wan.roundToLong().toString()) + "万"
        }
        return oneDecimal(Math.round(count / 10_000_000.0) / 10.0) + "亿"
    }

    // 去掉小数点后多余的 0："70.0" → "70"
    private fun oneDecimal(value: Double): String = String.format(Locale.ROOT, "%.1f", value).removeSuffix(".0")

    // 内置的分类（视频源地址只写了 "bilibili:" 时用）。照着 TVBox 里常见的 B 站分类挑的，关键词带"超清""4K"的是为了
    // 搜出来的多是高清的。首页只放前几个分类各一排，所以常看的放前面。和电脑版一样
    val defaultCategories: List<Category> = listOf(
        Category("纪录片超清", "纪录片"), Category("演唱会超清", "演唱会"), Category("动漫合集", "动漫"),
        Category("探索发现超清", "探索发现"), Category("动物世界超清", "动物世界"), Category("美食超清", "美食"),
        Category("旅游", "旅游"), Category("风景4K", "风景"), Category("体育超清", "体育"),
        Category("相声小品超清", "相声小品"), Category("戏曲", "戏曲"), Category("MV4K", "MV"),
        Category("儿童超清", "儿童"), Category("健身", "健身"), Category("广场舞", "广场舞"),
        Category("白噪音超清", "白噪音"),
    )

    // 分类清单里的「登陆配置」那一项（TVBox 里扫码登录 B 站账号用的，不是视频分类）：跳过
    fun isLoginCategory(id: String, name: String): Boolean = id == "peizhi" || name.contains("登陆") || name.contains("登录")
}
