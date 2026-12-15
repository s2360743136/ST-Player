package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// 和电脑版 tests/cms_api_test.cpp 里的 TitleKey、EpisodeNumber、MatchEpisode 三组用例一样
class CmsMatchTest {
    @Test
    fun titleKeyIgnoresSpacesPunctuationAndWidth() {
        // 各家写法不一样的同一部片子：空格、全角数字、中英文标点、英文大小写
        assertEquals(CmsMatch.titleKey("流浪地球 2"), CmsMatch.titleKey("流浪地球２"))
        assertEquals(CmsMatch.titleKey("Spider-Man：英雄归来"), CmsMatch.titleKey("spider man 英雄归来"))
        assertEquals("丹道至尊", CmsMatch.titleKey("《丹道至尊》"))
        // 解说、片花这类不是正片：括号去掉了，但里面的字还在，和正片对不上
        assertNotEquals(CmsMatch.titleKey("欢迎来龙餐馆[电影解说]"), CmsMatch.titleKey("欢迎来龙餐馆"))
        assertEquals("", CmsMatch.titleKey(""))
    }

    @Test
    fun episodeNumberFromName() {
        assertEquals(1L, CmsMatch.episodeNumber("第01集"))
        assertEquals(64L, CmsMatch.episodeNumber("64"))
        assertEquals(12L, CmsMatch.episodeNumber("EP12"))
        assertEquals(3L, CmsMatch.episodeNumber("第3期"))
        assertEquals(3L, CmsMatch.episodeNumber("2026第3期"))  // 有"第"字取它后面的，不取年份
        assertNull(CmsMatch.episodeNumber("第一集"))  // 中文数字不认
        assertNull(CmsMatch.episodeNumber("正片"))
        assertNull(CmsMatch.episodeNumber("HD中字"))
    }

    @Test
    fun matchEpisodeByNumberThenNameThenPosition() {
        fun episodes(vararg names: String) = names.map { CmsEpisode(it, "https://v.example.com/x.m3u8") }
        // 集数对上：第64集对 "64"（不靠位置）
        var match = CmsMatch.matchEpisode(episodes("62", "63", "64", "65"), "第64集", 70, 80)!!
        assertEquals(2, match.index)
        assertTrue(match.exact)
        // 没有集数：集名一样也算
        match = CmsMatch.matchEpisode(episodes("预告", "正片"), "正片", 0, 1)!!
        assertEquals(1, match.index)
        assertTrue(match.exact)
        // 两边都是电影：名字不一样也是同一集
        match = CmsMatch.matchEpisode(episodes("HD中字"), "正片", 0, 1)!!
        assertEquals(0, match.index)
        assertTrue(match.exact)
        // 对不上：按位置猜，超出范围取最后一集
        match = CmsMatch.matchEpisode(episodes("上", "中", "下"), "第80集", 79, 80)!!
        assertEquals(2, match.index)
        assertFalse(match.exact)
        assertNull(CmsMatch.matchEpisode(emptyList(), "第1集", 0, 1))
    }
}
