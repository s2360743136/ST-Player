package com.stplayer.android.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable
import kotlinx.serialization.builtins.ListSerializer
import kotlinx.serialization.json.Json

// 一条观看记录（继续观看）。JSON 键和电脑版 watch_to_json 一样：同步时两边直接互认
@Serializable
data class WatchRecord(
    // 字段都有默认值：电脑版传来的记录缺字段也能读（缺了编号的整条丢掉，见 SyncPayload）
    @SerialName("source") val sourceId: String = "",
    @SerialName("video") val videoId: String = "",
    val name: String = "",
    val pic: String = "",
    val line: Int = 0,          // 线路下标（播放地址解析、过滤之后的下标）
    val episode: Int = 0,       // 这条线路里第几集（从 0 起）
    @SerialName("episodeName") val episodeName: String = "",
    val position: Double = 0.0,  // 看到第几秒
    val duration: Double = 0.0,  // 总时长（秒），不知道为 0
    val updated: Long = 0,      // UNIX 秒
) {
    // 看完了：离结尾不到 1 分钟（短片按 10%）
    val finished: Boolean get() = duration > 0 && position >= duration - minOf(60.0, duration * 0.1)
}

// 从继续观看里删掉的记录：同步时靠它告诉别的设备"这条删了"，不然合并时又被那边带回来
@Serializable
data class WatchRemoval(
    @SerialName("source") val sourceId: String = "",
    @SerialName("video") val videoId: String = "",
    val at: Long = 0,
)

class WatchHistory(context: Context) {
    private val prefs = context.getSharedPreferences("history", Context.MODE_PRIVATE)
    private val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }  // 字段写全：同步时和电脑版互认
    private val _records = MutableStateFlow(loadRecords())
    val records: StateFlow<List<WatchRecord>> = _records

    fun find(sourceId: String, videoId: String): WatchRecord? =
        _records.value.firstOrNull { it.sourceId == sourceId && it.videoId == videoId }

    // 记一次进度：同一部片子只留一条，放到最前；超过上限删最旧的
    fun record(record: WatchRecord) {
        val stamped = if (record.updated == 0L) record.copy(updated = now()) else record
        val list = listOf(stamped) + _records.value.filterNot { it.sourceId == record.sourceId && it.videoId == record.videoId }
        saveRecords(list.take(MAX_RECORDS))
    }

    fun remove(sourceId: String, videoId: String) {
        saveRecords(_records.value.filterNot { it.sourceId == sourceId && it.videoId == videoId })
        val removals = listOf(WatchRemoval(sourceId, videoId, now())) +
            loadRemovals().filterNot { it.sourceId == sourceId && it.videoId == videoId }
        prefs.edit().putString(KEY_REMOVALS, json.encodeToString(ListSerializer(WatchRemoval.serializer()), removals.take(MAX_REMOVALS))).apply()
    }

    fun removals(): List<WatchRemoval> = loadRemovals()

    // 整个替换（同步合并后写回）
    fun replace(records: List<WatchRecord>, removals: List<WatchRemoval>) {
        saveRecords(records.take(MAX_RECORDS))
        prefs.edit().putString(KEY_REMOVALS, json.encodeToString(ListSerializer(WatchRemoval.serializer()), removals.take(MAX_REMOVALS))).apply()
    }

    private fun saveRecords(list: List<WatchRecord>) {
        prefs.edit().putString(KEY_RECORDS, json.encodeToString(ListSerializer(WatchRecord.serializer()), list)).apply()
        _records.value = list
    }

    private fun loadRecords(): List<WatchRecord> = try {
        json.decodeFromString(ListSerializer(WatchRecord.serializer()), prefs.getString(KEY_RECORDS, "[]") ?: "[]")
    } catch (e: Exception) {
        emptyList()
    }

    private fun loadRemovals(): List<WatchRemoval> = try {
        json.decodeFromString(ListSerializer(WatchRemoval.serializer()), prefs.getString(KEY_REMOVALS, "[]") ?: "[]")
    } catch (e: Exception) {
        emptyList()
    }

    private fun now() = System.currentTimeMillis() / 1000

    companion object {
        const val MAX_RECORDS = 60   // 继续观看最多留几条（和电脑版一样）
        const val MAX_REMOVALS = 200 // 删除标记只留最近这么多条
        private const val KEY_RECORDS = "records"
        private const val KEY_REMOVALS = "removed"
    }
}
