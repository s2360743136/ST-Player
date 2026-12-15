package com.stplayer.android.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

// 同步载荷和合并规则：和电脑版 merge_history 逐条一致（规格 3.5、7.6）
class SyncPayloadTest {
    private fun rec(s: String, v: String, updated: Long, position: Double = 0.0) =
        WatchRecord(sourceId = s, videoId = v, name = "$s$v", updated = updated, position = position)

    @Test
    fun parsesDesktopHistory() {
        val state = SyncPayload.parseHistory(
            """{"records":[{"duration":2700.5,"episode":1,"episodeName":"第02集","line":0,"name":"光阴之外","pic":"https://img.example.com/p.jpg","position":1234.25,"source":"a1b2c3d4e5f6","updated":1791273600,"video":"12345"},{"source":"","video":"1","updated":5}],"removed":[{"at":1791270000,"source":"a1b2c3d4e5f6","video":"999"}]}""".toByteArray(),
        )!!
        assertEquals(1, state.records.size)  // 编号为空的丢掉
        val r = state.records[0]
        assertEquals(WatchRecord("a1b2c3d4e5f6", "12345", "光阴之外", "https://img.example.com/p.jpg", 0, 1, "第02集", 1234.25, 2700.5, 1791273600), r)
        assertEquals(listOf(WatchRemoval("a1b2c3d4e5f6", "999", 1791270000)), state.removed)
        // 写出去再读回来一样；position 写成整数的也认
        assertEquals(state, SyncPayload.parseHistory(SyncPayload.historyJson(state)))
        assertEquals(120.0, SyncPayload.parseHistory("""{"records":[{"source":"s","video":"v","position":120}]}""".toByteArray())!!.records[0].position, 0.0)
    }

    @Test
    fun writesIntegersAndStrings() {
        val text = String(SyncPayload.historyJson(HistoryState(listOf(rec("a", "1", 100).copy(position = Double.NaN)), emptyList())))
        assertTrue(text, text.contains("\"updated\":100") && text.contains("\"line\":0") && text.contains("\"source\":\"a\"") && text.contains("\"removed\":[]"))
        assertTrue(text, text.contains("\"position\":0.0"))  // NaN 换成 0
        val sources = String(SyncPayload.sourcesJson(SourcesState(1791273600, listOf(VideoSource("a1b2c3d4e5f6", "示例源", "https://media.example.com/api.php/provide/vod/")))))
        assertEquals("""{"updated":1791273600,"sources":[{"id":"a1b2c3d4e5f6","name":"示例源","url":"https://media.example.com/api.php/provide/vod/","enabled":true}]}""", sources)
    }

    @Test
    fun livesPayloadMatchesDesktop() {
        // 和电脑版 lives_payload 同一种写法：{"updated": 秒, "lives": [{id, name, url, enabled}]}
        val state = LivesState(1791273600, listOf(LiveSource("b1c2d3e4f5a6", "央视", "https://live.example.com/tv.m3u", false)))
        val text = String(SyncPayload.livesJson(state))
        assertEquals("""{"updated":1791273600,"lives":[{"id":"b1c2d3e4f5a6","name":"央视","url":"https://live.example.com/tv.m3u","enabled":false}]}""", text)
        assertEquals(state, SyncPayload.parseLives(text.toByteArray()))
        // 编号、地址为空的丢掉；没写 enabled 的算启用
        val parsed = SyncPayload.parseLives("""{"updated":5,"lives":[{"id":"","url":"x"},{"id":"a","name":"n","url":"u"}]}""".toByteArray())!!
        assertEquals(listOf(LiveSource("a", "n", "u", true)), parsed.lives)
    }

    @Test
    fun newerRecordWins() {
        val merged = SyncPayload.mergeHistory(HistoryState(listOf(rec("s1", "v1", 100))), HistoryState(listOf(rec("s1", "v1", 200))))
        assertEquals(listOf(200L), merged.records.map { it.updated })
    }

    @Test
    fun removalAtOrAfterUpdateDeletes() {
        val deleted = SyncPayload.mergeHistory(HistoryState(listOf(rec("s1", "v1", 100))), HistoryState(emptyList(), listOf(WatchRemoval("s1", "v1", 100))))
        assertTrue(deleted.records.isEmpty())
        assertEquals(1, deleted.removed.size)
        val rewatched = SyncPayload.mergeHistory(HistoryState(listOf(rec("s1", "v1", 100))), HistoryState(emptyList(), listOf(WatchRemoval("s1", "v1", 99))))
        assertEquals(1, rewatched.records.size)  // 删了以后又看过
        assertEquals(1, rewatched.removed.size)  // 删除标记也留着
    }

    @Test
    fun orderingAndLimits() {
        val same = SyncPayload.mergeHistory(HistoryState(listOf(rec("b", "9", 5), rec("a", "9", 5), rec("a", "10", 5))), HistoryState())
        assertEquals(listOf("a/10", "a/9", "b/9"), same.records.map { "${it.sourceId}/${it.videoId}" })  // 字符串比较："10" < "9"
        val many = SyncPayload.mergeHistory(HistoryState((1..70).map { rec("s", "v$it", it.toLong()) }, (1..250).map { WatchRemoval("x", "r$it", it.toLong()) }), HistoryState())
        assertEquals(60, many.records.size)
        assertEquals(70L, many.records.first().updated)
        assertEquals(11L, many.records.last().updated)
        assertEquals(200, many.removed.size)
        assertEquals(51L, many.removed.last().at)
    }

    @Test
    fun mergeIsSymmetricWithoutTies() {
        val a = HistoryState(listOf(rec("s", "1", 10), rec("s", "2", 30)), listOf(WatchRemoval("s", "3", 25)))
        val b = HistoryState(listOf(rec("s", "1", 20), rec("s", "3", 15)), listOf(WatchRemoval("s", "2", 5)))
        assertEquals(SyncPayload.mergeHistory(a, b), SyncPayload.mergeHistory(b, a))
    }
}
