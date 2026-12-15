package com.stplayer.android.data

import com.stplayer.android.core.Bili
import com.stplayer.android.core.TvboxConfig
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull

// 从 TVBox 配置里拿 ST-Player 用得上的东西（和电脑版 tvbox_import.cpp 同样的规则）：
// sites 里 type 0/1 的站点就是苹果CMS 接口 → 视频源；B 站的插件站点（csp_Bili…）→ B 站视频源（带上它的分类清单）；
// lives 里的直播列表 → 直播源；别的 type 3 爬虫插件（csp_ 开头，要在 TVBox 里运行的 Java 代码）用不了，只数一下
object TvboxImport {
    data class Result(
        val sources: List<VideoSource>,
        val lives: List<LiveSource>,
        val pluginSites: Int,      // 用不了的站点
        val pluginLives: Int,      // 用不了的直播
        val depots: List<String>,  // 多仓配置（一个地址里列着几份配置）：每份一行「名称  地址」；这种配置自己没有站点
        val biliSites: Int = 0,    // sources 里有几个是 B 站的（地址 "bilibili:分类清单地址"）
    )

    // 取配置用的 User-Agent：不少配置站看到 TVBox 用的 okhttp 才给配置，别的（浏览器、不认识的）给网页
    const val CONFIG_USER_AGENT = "okhttp/3.15"

    // 用户填的配置地址：「地址;pk;密钥」后面那截是解密用的，不支持，先去掉试试；只写了域名的补上 http://
    fun normalizeUrl(input: String): String {
        val text = input.trim().substringBefore(';')
        return if ("://" in text) text else "http://$text"
    }

    // base：配置自己的地址（里面 ./ 开头的相对地址按它补全）
    fun parse(raw: ByteArray, base: String): kotlin.Result<Result> = runCatching {
        val text = TvboxConfig.unwrap(raw).getOrThrow()
        val config = try {
            Json.parseToJsonElement(text) as? JsonObject
        } catch (e: Exception) {
            null
        } ?: throw IllegalArgumentException("配置的内容有错，读不懂")
        val baseUrl = base.toHttpUrlOrNull()

        // 多仓：{"urls": [{"name", "url"}]} 或 {"storeHouse": [{"sourceName", "sourceUrl"}]}
        val depots = mutableListOf<String>()
        for (key in listOf("urls", "storeHouse")) {
            for (item in (config[key] as? JsonArray).orEmpty()) {
                val obj = item as? JsonObject ?: continue
                val url = obj.text("url").ifEmpty { obj.text("sourceUrl") }
                val name = obj.text("name").ifEmpty { obj.text("sourceName") }
                if (url.isNotBlank()) depots += "${name.trim()}  ${url.trim()}"
            }
        }

        // 站点：type 0（XML）、1（JSON）是苹果CMS 的采集接口，直接能用
        val sources = mutableListOf<VideoSource>()
        var pluginSites = 0
        var biliSites = 0
        for (item in (config["sites"] as? JsonArray).orEmpty()) {
            val site = item as? JsonObject ?: continue
            val type = site.number("type") ?: -1
            if (type == 3 && site.text("api").trim().startsWith("csp_Bili", ignoreCase = true)) {
                // B 站的爬虫插件（csp_Bili、csp_BiliGuard……）：ST-Player 自己会请求 B 站的公开接口，认成 B 站视频源。
                // ext 里是这个站点的分类清单地址（{"json": "https://…/xx.txt"}，也有直接写地址、写成 JSON 文字的），带过来
                val ext = site["ext"]
                var extObject = ext as? JsonObject
                var list = ""
                val extText = (ext as? JsonPrimitive)?.contentOrNull?.trim().orEmpty()
                if (extText.startsWith("{")) {
                    extObject = runCatching { Json.parseToJsonElement(extText) as? JsonObject }.getOrNull()
                } else {
                    list = extText
                }
                if (list.isEmpty()) list = extObject?.text("json").orEmpty()
                val listUrl = resolve(baseUrl, list)?.toString().orEmpty()
                sources += VideoSource(newSourceId(), site.text("name").trim().ifEmpty { "B 站" }, Bili.SOURCE_PREFIX + listUrl)
                biliSites++
                continue
            }
            val api = resolve(baseUrl, site.text("api"))
            if ((type != 0 && type != 1) || api == null) {
                pluginSites++
                continue
            }
            var url = api.toString()
            if (type == 0) {
                // XML 写法的苹果CMS v10：去掉 /at/xml 就是 JSON。老的苹果CMS 8（/inc/api.php）只有 XML，用不了
                if (!url.contains("/provide/vod", ignoreCase = true)) {
                    pluginSites++
                    continue
                }
                url = url.replace(Regex("/at/xml/?", RegexOption.IGNORE_CASE), "/")
            }
            sources += VideoSource(newSourceId(), site.text("name").trim().ifEmpty { api.host }, url)
        }

        // 直播：新写法 {"name", "type": 0, "url"}；老写法 {"group", "channels": [{"name", "urls": ["proxy://…ext=…"]}]}
        val lives = mutableListOf<LiveSource>()
        var pluginLives = 0
        for (item in (config["lives"] as? JsonArray).orEmpty()) {
            val live = item as? JsonObject ?: continue
            if ("url" in live) {
                val raw = live.text("url")
                val url = (if ((live.number("type") ?: 0) == 0) resolve(baseUrl, raw) else null) ?: fromProxy(baseUrl, raw)
                if (url != null) lives += LiveSource(newSourceId(), live.text("name").trim().ifEmpty { url.host }, url.toString())
                else pluginLives++
                continue
            }
            for (channelItem in (live["channels"] as? JsonArray).orEmpty()) {
                val channel = channelItem as? JsonObject ?: continue
                for (urlItem in (channel["urls"] as? JsonArray).orEmpty()) {
                    val url = fromProxy(baseUrl, (urlItem as? JsonPrimitive)?.contentOrNull.orEmpty())
                    if (url != null) lives += LiveSource(newSourceId(), channel.text("name").trim().ifEmpty { url.host }, url.toString())
                    else pluginLives++
                }
            }
        }
        Result(sources, lives, pluginSites, pluginLives, depots, biliSites)
    }

    private fun JsonObject.text(key: String): String = (this[key] as? JsonPrimitive)?.contentOrNull.orEmpty()

    // 各家配置的数字字段有的写成字符串（"type": "1"）
    private fun JsonObject.number(key: String): Int? {
        val value = this[key] as? JsonPrimitive ?: return null
        return value.intOrNull ?: value.contentOrNull?.trim()?.toIntOrNull()
    }

    // 配置里的地址：绝对地址原样；./ ../ / 开头的按配置自己的地址补全；别的（csp_xxx 这种类名）不是地址，返回 null
    private fun resolve(base: HttpUrl?, text: String): HttpUrl? {
        val trimmed = text.trim()
        if (trimmed.startsWith("./") || trimmed.startsWith("../") || trimmed.startsWith("/")) return base?.resolve(trimmed)
        return trimmed.toHttpUrlOrNull()
    }

    // 老写法的直播：proxy://do=live&type=txt&ext=<base64 的列表地址，或者直接是地址>
    private fun fromProxy(base: HttpUrl?, text: String): HttpUrl? {
        val at = text.indexOf("ext=")
        if (!text.startsWith("proxy://") || at < 0) return null
        // 只解 %xx：URLDecoder 会把 + 当空格，base64 里的 + 就坏了
        val ext = java.net.URLDecoder.decode(text.substring(at + 4).substringBefore('&').replace("+", "%2B"), "UTF-8")
        resolve(base, ext)?.let { return it }
        val decoded = runCatching { String(java.util.Base64.getDecoder().decode(ext), Charsets.UTF_8) }
            .recoverCatching { String(java.util.Base64.getUrlDecoder().decode(ext), Charsets.UTF_8) }.getOrNull() ?: return null
        return resolve(base, decoded)
    }
}
