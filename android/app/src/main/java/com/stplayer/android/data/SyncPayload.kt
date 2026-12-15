package com.stplayer.android.data

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json

// 跟着账号同步的两份数据，和电脑版 video_sync.cpp 的载荷、合并规则逐条一致：
// 两端必须算出一模一样的结果，否则每次同步都会互相改写一遍

// 观看记录：记录 + 删除标记
@Serializable
data class HistoryState(
    val records: List<WatchRecord> = emptyList(),
    val removed: List<WatchRemoval> = emptyList(),
)

// 视频源列表：整份比修改时间，新的那份为准
@Serializable
data class SourcesState(
    val updated: Long = 0,
    val sources: List<VideoSource> = emptyList(),
)

// 直播源列表：和视频源列表一样整份比修改时间（{"updated": 秒, "lives": [...]}，和电脑版 lives_payload 一样）
@Serializable
data class LivesState(
    val updated: Long = 0,
    val lives: List<LiveSource> = emptyList(),
)

object SyncPayload {
    const val MAX_RECORDS = WatchHistory.MAX_RECORDS
    const val MAX_REMOVALS = WatchHistory.MAX_REMOVALS

    // 编号、名字这些写成字符串，line、episode、updated、at 写成整数（电脑版读数字字段时 1.5、"5" 都会当成 0）
    private val json = Json {
        ignoreUnknownKeys = true
        encodeDefaults = true
        coerceInputValues = true  // 字段是 null 时用默认值
    }

    fun historyJson(state: HistoryState): ByteArray {
        // 非有限的秒数（NaN、无穷）写不进 JSON：换成 0
        val clean = state.copy(records = state.records.map {
            it.copy(position = it.position.finiteOrZero(), duration = it.duration.finiteOrZero())
        })
        return json.encodeToString(HistoryState.serializer(), clean).toByteArray()
    }

    // 解析失败返回 null（同步时当空数据）；编号为空的记录、删除标记丢掉
    fun parseHistory(data: ByteArray): HistoryState? = try {
        val state = json.decodeFromString(HistoryState.serializer(), data.toString(Charsets.UTF_8))
        HistoryState(
            state.records.filter { it.sourceId.isNotEmpty() && it.videoId.isNotEmpty() },
            state.removed.filter { it.sourceId.isNotEmpty() && it.videoId.isNotEmpty() },
        )
    } catch (e: Exception) {
        null
    }

    fun livesJson(state: LivesState): ByteArray = json.encodeToString(LivesState.serializer(), state).toByteArray()

    fun parseLives(data: ByteArray): LivesState? = try {
        val state = json.decodeFromString(LivesState.serializer(), data.toString(Charsets.UTF_8))
        state.copy(lives = state.lives.filter { it.id.isNotEmpty() && it.url.isNotEmpty() })
    } catch (e: Exception) {
        null
    }

    fun sourcesJson(state: SourcesState): ByteArray = json.encodeToString(SourcesState.serializer(), state).toByteArray()

    fun parseSources(data: ByteArray): SourcesState? = try {
        val state = json.decodeFromString(SourcesState.serializer(), data.toString(Charsets.UTF_8))
        state.copy(sources = state.sources.filter { it.id.isNotEmpty() && it.url.isNotEmpty() })
    } catch (e: Exception) {
        null
    }

    // 合并两份观看记录（a 是本机，平局时 a 优先）：
    // 同一部片子留更新时间晚的；删除时间不早于记录更新时间的算删掉了（删了以后又看过的留着）；
    // 记录按更新时间从新到旧（再按源编号、影片编号），删除标记按时间从新到旧，各自截到上限
    fun mergeHistory(a: HistoryState, b: HistoryState): HistoryState {
        fun key(sourceId: String, videoId: String) = sourceId + '\u001f' + videoId
        val removals = LinkedHashMap<String, WatchRemoval>()
        for (r in a.removed + b.removed) {
            val k = key(r.sourceId, r.videoId)
            val old = removals[k]
            if (old == null || r.at > old.at) removals[k] = r
        }
        val records = LinkedHashMap<String, WatchRecord>()
        for (r in a.records + b.records) {
            val k = key(r.sourceId, r.videoId)
            val old = records[k]
            if (old == null || r.updated > old.updated) records[k] = r
        }
        val kept = records.values.filter { r ->
            val removal = removals[key(r.sourceId, r.videoId)]
            removal == null || removal.at < r.updated
        }
        return HistoryState(
            kept.sortedWith(compareByDescending<WatchRecord> { it.updated }.thenBy { it.sourceId }.thenBy { it.videoId })
                .take(MAX_RECORDS),
            removals.values.sortedWith(compareByDescending<WatchRemoval> { it.at }.thenBy { it.sourceId }.thenBy { it.videoId })
                .take(MAX_REMOVALS),
        )
    }

    private fun Double.finiteOrZero() = if (isFinite()) this else 0.0
}
