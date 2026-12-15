package com.stplayer.android.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.serialization.builtins.ListSerializer
import kotlinx.serialization.json.Json

// 视频源列表：加密保存在本机（地址里可能有令牌），改了马上存。以后登录了还会跟着账号同步（和电脑版同一份）
class SourceRepository(context: Context, private val store: SecureStore) {
    private val prefs = context.getSharedPreferences("sources", Context.MODE_PRIVATE)
    private val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }  // 字段写全：同步时和电脑版互认
    private val _sources = MutableStateFlow(load())
    val sources: StateFlow<List<VideoSource>> = _sources

    // 上次选的主源（逛分类、首页只看它）；找不到时用第一个启用的
    var primaryId: String
        get() = prefs.getString(KEY_PRIMARY, "") ?: ""
        set(value) = prefs.edit().putString(KEY_PRIMARY, value).apply()

    // 列表上次改动的时间（UNIX 秒）：同步时整份比新旧
    val updated: Long get() = prefs.getLong(KEY_UPDATED, 0)

    fun enabled(): List<VideoSource> = _sources.value.filter { it.enabled }

    fun primary(): VideoSource? {
        val enabled = enabled()
        return enabled.firstOrNull { it.id == primaryId } ?: enabled.firstOrNull()
    }

    fun find(id: String): VideoSource? = _sources.value.firstOrNull { it.id == id }

    // 整个替换。userEdit：用户改的（没变就不动修改时间，免得同步时把别处新改的盖掉）
    fun save(list: List<VideoSource>, userEdit: Boolean = true, updatedAt: Long = 0) {
        if (userEdit && list == _sources.value) return
        val clean = list.filter { it.id.isNotEmpty() && it.url.isNotEmpty() }
        store.put(KEY_LIST, json.encodeToString(ListSerializer(VideoSource.serializer()), clean))
        prefs.edit().putLong(KEY_UPDATED, if (userEdit) System.currentTimeMillis() / 1000 else updatedAt).apply()
        _sources.value = clean
    }

    private fun load(): List<VideoSource> {
        val text = store.get(KEY_LIST) ?: return emptyList()
        return try {
            json.decodeFromString(ListSerializer(VideoSource.serializer()), text)
                .filter { it.id.isNotEmpty() && it.url.isNotEmpty() }
        } catch (e: Exception) {
            emptyList()
        }
    }

    private companion object {
        const val KEY_LIST = "videoSources"
        const val KEY_PRIMARY = "primary"
        const val KEY_UPDATED = "updated"
    }
}
