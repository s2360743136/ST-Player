package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// 和电脑版 tests/live_list_test.cpp 一样的用例
class LiveListTest {
    @Test
    fun parsesM3uWithGroupsLogosAndLines() {
        // 同一个频道写了两行（两条线路）、属性值里带逗号、频道名在引号外面第一个逗号后面
        val groups = LiveList.parse(
            "\uFEFF#EXTM3U x-tvg-url=\"https://epg.example.com/e.xml\"\r\n" +
                "#EXTINF:-1 tvg-name=\"CCTV1\" tvg-logo=\"https://logo.example.com/1.png\" group-title=\"央视频道\",CCTV-1 综合\r\n" +
                "http://a.example.com/cctv1.m3u8\r\n" +
                "#EXTINF:-1 tvg-logo=\"https://logo.example.com/1.png\" group-title=\"央视频道\",CCTV-1 综合\n" +
                "http://b.example.com/cctv1.m3u8\n" +
                "#EXTINF:-1 group-title=\"卫视, 地方\",湖南卫视\n" +
                "#EXTVLCOPT:http-user-agent=Mozilla\n" +
                "https://c.example.com/hunan.flv|User-Agent=Mozilla\n",
        )
        assertEquals(2, groups.size)
        assertEquals("央视频道", groups[0].name)
        assertEquals(1, groups[0].channels.size)
        assertEquals("CCTV-1 综合", groups[0].channels[0].name)
        assertEquals("https://logo.example.com/1.png", groups[0].channels[0].logo)
        assertEquals(listOf("http://a.example.com/cctv1.m3u8", "http://b.example.com/cctv1.m3u8"), groups[0].channels[0].urls)
        assertEquals("卫视, 地方", groups[1].name)
        assertEquals("湖南卫视", groups[1].channels[0].name)
        assertEquals(listOf("https://c.example.com/hunan.flv"), groups[1].channels[0].urls)
    }

    @Test
    fun m3uFallbacks() {
        // 逗号后面没写名字用 tvg-name；没有 group-title 用 #EXTGRP，都没有归"未分组"；只有地址的叫"频道 N"
        val groups = LiveList.parse(
            "#EXTM3U\n" +
                "#EXTINF:-1 tvg-name=\"凤凰中文\",\n" +
                "http://a.example.com/phoenix.m3u8\n" +
                "#EXTGRP:体育\n" +
                "#EXTINF:-1,CCTV5\n" +
                "http://a.example.com/cctv5.m3u8\n" +
                "http://a.example.com/plain.m3u8\n" +
                "#EXTINF:-1,网页\n" +
                "p2p://not-supported\n",
        )
        assertEquals(2, groups.size)
        assertEquals("未分组", groups[0].name)
        assertEquals("凤凰中文", groups[0].channels[0].name)
        assertEquals("体育", groups[1].name)
        assertEquals(listOf("CCTV5", "频道 1"), groups[1].channels.map { it.name })
    }

    @Test
    fun parsesTxtGenres() {
        val groups = LiveList.parse(
            "央视频道,#genre#\n" +
                "CCTV1,http://a.example.com/1.m3u8#http://b.example.com/1.m3u8\n" +
                "CCTV1,http://c.example.com/1.flv\$备用线路\n" +
                "CCTV1,http://a.example.com/1.m3u8\n" +  // 重复的地址只留一个
                "# 注释\n" +
                "\n" +
                "卫视频道,#genre#\n" +
                "湖南卫视,rtmp://d.example.com/live/hunan\n" +
                "坏的,proxy://do=live\n" +
                "没有逗号的行\n",
        )
        assertEquals(2, groups.size)
        assertEquals(
            listOf("http://a.example.com/1.m3u8", "http://b.example.com/1.m3u8", "http://c.example.com/1.flv"),
            groups[0].channels.single().urls,
        )
        assertEquals("卫视频道", groups[1].name)
        assertEquals("湖南卫视", groups[1].channels.single().name)  // "坏的"一条能放的线路都没有，不要
    }

    @Test
    fun txtWithoutGenreIsUngroupedAndHtmlGivesNothing() {
        assertEquals("未分组", LiveList.parse("CCTV1,http://a.example.com/1.m3u8\n").single().name)
        assertTrue(LiveList.parse("").isEmpty())
        assertTrue(LiveList.parse("<!doctype html><html><body>403</body></html>").isEmpty())
    }

    @Test
    fun streamUrls() {
        assertTrue(LiveList.isStreamUrl("http://a/b.m3u8"))
        assertTrue(LiveList.isStreamUrl("HTTPS://a/b"))
        assertTrue(LiveList.isStreamUrl("rtmp://a/live"))
        assertTrue(LiveList.isStreamUrl("rtsp://a/live"))
        assertFalse(LiveList.isStreamUrl("http://"))
        assertFalse(LiveList.isStreamUrl("proxy://do=live"))
        assertFalse(LiveList.isStreamUrl("/local/file.m3u8"))
    }
}
