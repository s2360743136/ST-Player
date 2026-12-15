package com.stplayer.android.data

import com.stplayer.android.core.Bili
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put

// 批量添加、导出视频源（和电脑版 parse_source_list / format_source_list 认同样的写法，两边的导出文件可以互相导入）
object SourceList {
    data class Parsed(val sources: List<VideoSource>, val skipped: Int)

    private val json = Json { prettyPrint = true }
    private val urlPattern = Regex("""https?://[^\s"'`,，<>]+""", RegexOption.IGNORE_CASE)
    private val quotedName = Regex("""\bname\s*:\s*["']([^"']+)["']""")
    private val separators = Regex("""^[\s,，|:：=\-]+|[\s,，|:：=\-]+$""")
    private val biliPattern = Regex("""\bbilibili:(?!//)[^\s"'`,，<>]*""", RegexOption.IGNORE_CASE)

    // 认得：每行「名称 地址」「名称,地址」「名称|地址」或只有地址；# 或 // 开头的行是注释；
    // 代码里抄来的 { name: "…", api: "…" }；JSON 数组 [{name, url|api|baseUrl, enabled|isEnabled|active}]；
    // JSON 对象 {"sites"|"videoSources"|"sources": [...]} 或单独一条
    fun parse(text: String): Parsed {
        val trimmed = text.trim()
        if (trimmed.startsWith("[") || trimmed.startsWith("{")) {
            val element = try {
                Json.parseToJsonElement(trimmed)
            } catch (e: Exception) {
                null  // 不是合法 JSON（比如代码里抄来的、key 没有引号）：退回按行认
            }
            if (element != null) return parseJson(element)
        }
        val sources = mutableListOf<VideoSource>()
        var skipped = 0
        for (raw in text.split('\n')) {
            val line = raw.trim()
            // 空行、注释、单独的括号（整段抄来时的 [ ] { } 那几行）不算认不出
            if (line.isEmpty() || line.startsWith("#") || line.startsWith("//") || line.length <= 3) continue
            val source = fromLine(line)
            if (source != null) sources += source else skipped++
        }
        return Parsed(sources, skipped)
    }

    private fun parseJson(element: JsonElement): Parsed {
        val items: List<JsonElement> = when (element) {
            is JsonArray -> element
            is JsonObject -> listOf("sites", "videoSources", "sources").firstNotNullOfOrNull { element[it] as? JsonArray }
                ?: listOf(element)
            else -> emptyList()
        }
        val sources = mutableListOf<VideoSource>()
        var skipped = 0
        for (item in items) {
            val obj = item as? JsonObject
            val url = listOf("url", "api", "baseUrl").firstNotNullOfOrNull { (obj?.get(it) as? JsonPrimitive)?.takeIf { p -> p.isString }?.content?.trim() } ?: ""
            val enabled = listOf("isEnabled", "enabled", "active").firstNotNullOfOrNull { (obj?.get(it) as? JsonPrimitive)?.booleanOrNull } ?: true
            val name = (obj?.get("name") as? JsonPrimitive)?.content ?: ""
            val source = make(name, url, enabled)
            if (source != null) sources += source else skipped++
        }
        return Parsed(sources, skipped)
    }

    private fun fromLine(line: String): VideoSource? {
        // B 站视频源（导出的文件里是「B 站 bilibili:」「演唱会 bilibili:https://…」）：整段 bilibili:… 是地址，
        // 不能只拿后面那个 https 当苹果CMS 接口
        biliPattern.find(line)?.let { bili ->
            return make(line.substring(0, bili.range.first).replace(separators, ""), bili.value, true)
        }
        val url = urlPattern.find(line) ?: return null
        val name = quotedName.find(line)?.groupValues?.get(1)
            ?: line.substring(0, url.range.first).replace(separators, "")
        return make(name, url.value, true)
    }

    // 只收 http(s)、带域名的地址（没名字用域名），和 B 站视频源的地址（没名字叫「B 站」）
    private fun make(name: String, url: String, enabled: Boolean): VideoSource? {
        if (Bili.isSource(url)) return VideoSource(newSourceId(), name.trim().ifEmpty { "B 站" }, url.trim(), enabled)
        val uri = try {
            java.net.URI(url)
        } catch (e: Exception) {
            return null
        }
        val scheme = uri.scheme?.lowercase()
        if ((scheme != "http" && scheme != "https") || uri.host.isNullOrEmpty()) return null
        val cleanName = name.trim().ifEmpty { uri.host }
        return VideoSource(newSourceId(), cleanName, url, enabled)
    }

    // 导出成 JSON：[{name, url, enabled}]，用「批量添加」导回来连勾选状态都在（电脑版也认）
    fun format(sources: List<VideoSource>): String = json.encodeToString(
        JsonArray.serializer(),
        buildJsonArray {
            for (source in sources) {
                add(buildJsonObject {
                    put("name", source.name)
                    put("url", source.url)
                    put("enabled", source.enabled)
                })
            }
        },
    )
}
