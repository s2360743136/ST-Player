package com.stplayer.android.data

import com.stplayer.android.core.Html
import com.stplayer.android.core.PlayUrls
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive

// 解析苹果CMS 接口返回的 JSON（和电脑版 parse_cms_page / parse_cms_categories 一致，错误文案也一样）
object CmsParser {
    // 接口关掉了关键词搜索、网站的搜索联想也用不了时给用户看的话（搜索靠它认出要不要改用搜索联想）
    const val SEARCH_FORBIDDEN = "这个源不让搜索关键词，只能按分类看（在「我的 → 视频源」里关掉它，搜索时就不找它了）"

    private val json = Json { ignoreUnknownKeys = true }

    fun parseElement(body: String): JsonElement? = try {
        json.parseToJsonElement(body)
    } catch (e: Exception) {
        null
    }

    // 各家接口的字段类型不统一：编号、年份有的给数字、有的给字符串。数字转成整数的文字（12345.0 → "12345"）
    fun text(obj: JsonObject?, key: String): String {
        val value = obj?.get(key) as? JsonPrimitive ?: return ""
        if (value.isString) return value.content.trim()
        return value.content.toDoubleOrNull()?.toLong()?.toString() ?: ""
    }

    // 页码这类整数：数字或数字字符串都认，认不出为 0
    private fun int(obj: JsonObject, key: String): Int {
        val value = obj[key] as? JsonPrimitive ?: return 0
        return if (value.isString) value.content.trim().toIntOrNull() ?: 0 else value.content.toDoubleOrNull()?.toInt() ?: 0
    }

    fun parsePage(body: String, source: VideoSource): Result<CmsPage> {
        val root = parseElement(body) as? JsonObject
            ?: return Result.failure(CmsError("返回的不是视频源接口的数据：检查一下地址填对没有（接口要返回 JSON）"))
        val list = root["list"]
        if (list !is JsonArray) {
            val message = text(root, "msg")
            // 苹果CMS 后台关掉了接口搜索：{"code":1002,"msg":"Current API forbids keyword search."}
            if (message.contains("forbids keyword search", ignoreCase = true)) {
                return Result.failure(CmsError(SEARCH_FORBIDDEN))
            }
            // code 为 1 是成功，只是这一页没有片子（如页码超过了最后一页，如意回 "list":null）
            if (int(root, "code") == 1) return Result.success(CmsPage(emptyList(), int(root, "page"), int(root, "pagecount")))
            return Result.failure(CmsError(if (message.isEmpty()) "返回的数据里没有影片列表" else "接口返回：$message"))
        }
        val videos = list.mapNotNull { element ->
            val item = element as? JsonObject
            val id = text(item, "vod_id")
            val name = text(item, "vod_name")
            if (id.isEmpty() || name.isEmpty()) return@mapNotNull null
            CmsVideo(
                sourceId = source.id,
                sourceName = source.name,
                id = id,
                name = name,
                pic = text(item, "vod_pic"),
                remarks = text(item, "vod_remarks"),
                type = text(item, "type_name"),
                year = text(item, "vod_year"),
                area = text(item, "vod_area"),
                director = text(item, "vod_director"),
                actor = text(item, "vod_actor"),
                content = Html.strip(text(item, "vod_content")),
                time = text(item, "vod_time"),
                lines = PlayUrls.parse(text(item, "vod_play_from"), text(item, "vod_play_url")),
            )
        }
        return Result.success(CmsPage(videos, int(root, "page"), int(root, "pagecount")))
    }

    fun parseCategories(body: String): Result<List<CmsCategory>> {
        val root = parseElement(body) as? JsonObject ?: return Result.failure(CmsError("返回的不是视频源接口的数据"))
        val classes = root["class"] as? JsonArray ?: return Result.failure(CmsError("这个视频源没有提供分类"))
        return Result.success(classes.mapNotNull { element ->
            val item = element as? JsonObject
            val id = text(item, "type_id")
            val name = text(item, "type_name")
            val parent = text(item, "type_pid").let { if (it == "0") "" else it }  // 大类的上级编号写成 0
            if (id.isEmpty() || name.isEmpty()) null else CmsCategory(id, parent, name)
        })
    }

    // 搜索联想 {"code":1,"list":[{"id":44792,"name":"天网",…}]}：取编号；不是这个样子返回 null
    fun parseSuggestIds(body: String): List<String>? {
        val list = (parseElement(body) as? JsonObject)?.get("list") as? JsonArray ?: return null
        return list.map { text(it as? JsonObject, "id") }.filter { it.isNotEmpty() }
    }
}

// 能直接给用户看的错误（中文）
class CmsError(message: String) : Exception(message)
