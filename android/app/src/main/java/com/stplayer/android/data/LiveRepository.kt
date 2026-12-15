package com.stplayer.android.data

import android.content.Context
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.core.LiveList
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.serialization.builtins.ListSerializer
import kotlinx.serialization.json.Json
import java.util.concurrent.ConcurrentHashMap

// 直播源列表：和视频源列表一样加密保存在本机、改了马上存，登录了跟着账号同步（和电脑版同一份）。
// 还管取直播列表：10 分钟内取过的直接给这次运行里缓存的（换台、来回切页面不用每次等）
class LiveRepository(context: Context, private val store: SecureStore, private val cms: CmsRepository) {
    private val prefs = context.getSharedPreferences("lives", Context.MODE_PRIVATE)
    private val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }
    private val _sources = MutableStateFlow(load())
    val sources: StateFlow<List<LiveSource>> = _sources
    private val lists = ConcurrentHashMap<String, Pair<List<LiveGroup>, Long>>()  // 列表地址 → 解析结果、取到的时间

    // 上次看的直播源（直播页只看它）；找不到时用第一个启用的
    var currentId: String
        get() = prefs.getString(KEY_CURRENT, "") ?: ""
        set(value) = prefs.edit().putString(KEY_CURRENT, value).apply()

    // 上次看的分组（名字：列表更新后下标会变）
    var lastGroup: String
        get() = prefs.getString(KEY_GROUP, "") ?: ""
        set(value) = prefs.edit().putString(KEY_GROUP, value).apply()

    val updated: Long get() = prefs.getLong(KEY_UPDATED, 0)

    fun enabled(): List<LiveSource> = _sources.value.filter { it.enabled }

    fun current(): LiveSource? = enabled().let { list -> list.firstOrNull { it.id == currentId } ?: list.firstOrNull() }

    // 整个替换。userEdit：用户改的（没变就不动修改时间，免得同步时把别处新改的盖掉）
    fun save(list: List<LiveSource>, userEdit: Boolean = true, updatedAt: Long = 0) {
        if (userEdit && list == _sources.value) return
        val clean = list.filter { it.id.isNotEmpty() && it.url.isNotEmpty() }
        store.put(KEY_LIST, json.encodeToString(ListSerializer(LiveSource.serializer()), clean))
        prefs.edit().putLong(KEY_UPDATED, if (userEdit) System.currentTimeMillis() / 1000 else updatedAt).apply()
        _sources.value = clean
    }

    // 取直播列表并解析（和视频源接口一样按域名选直连还是走代理）。force：「刷新」时不用缓存
    suspend fun groups(source: LiveSource, force: Boolean = false): Result<List<LiveGroup>> {
        val now = System.currentTimeMillis()
        lists[source.url]?.let { (groups, at) -> if (!force && now - at < CACHE_MS) return Result.success(groups) }
        return cms.fetchBytes(source.url).mapCatching { body ->
            val groups = LiveList.parse(String(body, Charsets.UTF_8))
            // 一个频道都认不出：多半是网页（地址失效、被拦）或者别的格式
            if (groups.isEmpty()) throw CmsError("列表里没有认得出的频道（不是 m3u 或 txt 直播列表，可能地址失效了）")
            lists[source.url] = groups to System.currentTimeMillis()
            groups
        }
    }

    private fun load(): List<LiveSource> {
        val text = store.get(KEY_LIST) ?: return emptyList()
        return try {
            json.decodeFromString(ListSerializer(LiveSource.serializer()), text).filter { it.id.isNotEmpty() && it.url.isNotEmpty() }
        } catch (e: Exception) {
            emptyList()
        }
    }

    private companion object {
        const val KEY_LIST = "liveSources"
        const val KEY_CURRENT = "current"
        const val KEY_GROUP = "lastGroup"
        const val KEY_UPDATED = "updated"
        const val CACHE_MS = 10 * 60 * 1000L
    }
}
