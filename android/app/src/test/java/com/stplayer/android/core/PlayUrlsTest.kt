package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// 测试数据来自移植规格 7.11（和电脑版 C++ 实测一致）
class PlayUrlsTest {
    @Test
    fun twoLinesPreferM3u8() {
        val lines = PlayUrls.parse(
            "line1$$\$line2m3u8",
            "第01集\$https://a.example/1.mp4#第02集\$https://a.example/2.mp4$$\$第01集\$https://b.example/1/index.m3u8#第02集\$https://b.example/2/index.m3u8#",
        )
        assertEquals(2, lines.size)
        assertEquals("line1", lines[0].name)
        assertEquals(CmsEpisode("第02集", "https://a.example/2.mp4"), lines[0].episodes[1])
        assertEquals(2, lines[1].episodes.size)
        assertEquals(1, PlayUrls.defaultLine(lines))
    }

    @Test
    fun dropsNonHttpAndNamesByOriginalIndex() {
        val lines = PlayUrls.parse(
            "",
            " https://x.example/a.m3u8 #正片\$javascript:alert(1)#特别篇\$file:///C:/secret.mp4#花絮\$ HTTP://x.example/b.mp4 ",
        )
        assertEquals(1, lines.size)
        assertEquals("线路1", lines[0].name)
        assertEquals(
            listOf(CmsEpisode("第1集", "https://x.example/a.m3u8"), CmsEpisode("花絮", "HTTP://x.example/b.mp4")),
            lines[0].episodes,
        )
    }

    @Test
    fun emptyWhenNothingPlayable() {
        assertTrue(PlayUrls.parse("a$$\$b", "$$\$第1集\$ftp://x/1").isEmpty())
        assertEquals(0, PlayUrls.defaultLine(emptyList()))
    }

    @Test
    fun emptyGroupsKeepNameIndex() {
        val lines = PlayUrls.parse(
            "ffm3u8$$$$$\$ffyun",
            "第1集\$https://a/1.m3u8#第2集\$https://a/2.m3u8$$$$$\$第1集\$https://b/1.html",
        )
        assertEquals(listOf("ffm3u8", "ffyun"), lines.map { it.name })
        assertEquals(CmsEpisode("第1集", "https://b/1.html"), lines[1].episodes[0])
        assertEquals(0, PlayUrls.defaultLine(lines))
    }

    @Test
    fun episodeNamesUseOriginalPosition() {
        val lines = PlayUrls.parse("a", "x#\$https://a/2.mp4#  #第3集\$https://a/3.mp4")
        assertEquals(
            listOf(CmsEpisode("第2集", "https://a/2.mp4"), CmsEpisode("第3集", "https://a/3.mp4")),
            lines[0].episodes,
        )
    }

    @Test
    fun hlsByPath() {
        assertTrue(PlayUrls.isHls("https://a/b/index.M3U8?t=1"))
        assertFalse(PlayUrls.isHls("https://a/b/video.mp4?x=.m3u8"))
    }
}
