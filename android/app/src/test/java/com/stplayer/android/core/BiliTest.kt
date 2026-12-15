package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// 和电脑版 tests/bilibili_test.cpp 一样的用例
class BiliTest {
    @Test
    fun sourceAddresses() {
        // "bilibili:" 是 B 站视频源（后面可以跟分类清单的地址）；"bilibili://" 开头的是一集的地址，不算视频源
        assertTrue(Bili.isSource("bilibili:"))
        assertTrue(Bili.isSource("  Bilibili:https://nos.netease.com/ysf/a.txt "))
        assertFalse(Bili.isSource("bilibili://video/BV1bE41127s6/548367787"))
        assertFalse(Bili.isSource("https://www.bilibili.com/"))
        assertEquals("", Bili.classListUrl("bilibili:"))
        assertEquals("https://nos.netease.com/ysf/a.txt", Bili.classListUrl("bilibili: https://nos.netease.com/ysf/a.txt"))
        assertEquals("", Bili.classListUrl("bilibili:./a.txt"))  // 不是 http(s) 地址：当成内置分类
        assertEquals("", Bili.classListUrl("https://example.com/api.php/provide/vod/"))
    }

    @Test
    fun episodeAddressRoundTrip() {
        val ref = Bili.EpisodeRef("BV1bE41127s6", 548367787)
        val url = Bili.episodeUrl(ref)
        assertEquals("bilibili://video/BV1bE41127s6/548367787", url)
        assertEquals(ref, Bili.parseEpisodeUrl(url))
        assertTrue(Bili.isEpisodeUrl(url))
    }

    @Test
    fun rejectsMalformedEpisodeAddresses() {
        assertNull(Bili.parseEpisodeUrl("bilibili://video/BV1bE41127s6"))        // 没有 cid
        assertNull(Bili.parseEpisodeUrl("bilibili://video/BV1bE41127s6/"))       // cid 是空的
        assertNull(Bili.parseEpisodeUrl("bilibili://video/BV1bE41127s6/12a"))    // cid 不是数字
        assertNull(Bili.parseEpisodeUrl("bilibili://video/BV1bE41127s6/0"))      // cid 要是正数
        assertNull(Bili.parseEpisodeUrl("bilibili://video/av170001/548367787"))  // 不是 BV 号
        assertNull(Bili.parseEpisodeUrl("https://www.bilibili.com/video/BV1bE41127s6/"))
        assertFalse(Bili.isEpisodeUrl("bilibili:"))
    }

    @Test
    fun bvid() {
        assertTrue(Bili.isBvid("BV1bE41127s6"))
        assertFalse(Bili.isBvid("bv1bE41127s6"))   // 开头两个字母要大写
        assertFalse(Bili.isBvid("BV1bE41127s"))    // 少一位
        assertFalse(Bili.isBvid("BV1bE41127s6x"))  // 多一位
        assertFalse(Bili.isBvid("BV1bE4-127s6"))   // 有符号
    }

    @Test
    fun apiUrls() {
        // 关键词按 UTF-8 百分号编码；页码小于 1 按第 1 页
        assertEquals(
            "https://api.bilibili.com/x/web-interface/search/type?search_type=video&keyword=" +
                "%E6%BC%94%E5%94%B1%E4%BC%9A%20%E8%B6%85%E6%B8%85&page=2",
            Bili.searchUrl("演唱会 超清", 2),
        )
        assertEquals(
            "https://api.bilibili.com/x/web-interface/search/type?search_type=video&keyword=MV&page=1&order=click",
            Bili.searchUrl("MV", 0, "click"),
        )
        assertEquals("https://api.bilibili.com/x/web-interface/popular?ps=20&pn=3", Bili.popularUrl(3))
        assertEquals("https://api.bilibili.com/x/web-interface/view?bvid=BV1bE41127s6", Bili.viewUrl("BV1bE41127s6"))
        assertEquals(
            "https://api.bilibili.com/x/player/playurl?bvid=BV1bE41127s6&cid=548367787&qn=80&fnval=1&fourk=0" +
                "&platform=html5&high_quality=1",
            Bili.playUrl(Bili.EpisodeRef("BV1bE41127s6", 548367787)),
        )
    }

    @Test
    fun coverUrls() {
        // 搜索结果给的是 "//i1.hdslb.com/…"，热门给的是 http：都补成 https，B 站图床的加缩放参数
        assertEquals("https://i1.hdslb.com/bfs/archive/0ad0.jpg@480w_300h.jpg", Bili.coverUrl("//i1.hdslb.com/bfs/archive/0ad0.jpg"))
        assertEquals("https://i0.hdslb.com/bfs/archive/9589.jpg@480w_300h.jpg", Bili.coverUrl("http://i0.hdslb.com/bfs/archive/9589.jpg"))
        assertEquals(  // 已经带了缩放参数
            "https://i2.hdslb.com/bfs/archive/2c1f.jpg@320w_200h.webp",
            Bili.coverUrl("https://i2.hdslb.com/bfs/archive/2c1f.jpg@320w_200h.webp"),
        )
        assertEquals("https://img.example.com/a.jpg", Bili.coverUrl("https://img.example.com/a.jpg"))  // 别家的图不加
        assertEquals("", Bili.coverUrl("  "))
    }

    @Test
    fun durations() {
        assertEquals(145 * 60 + 30, Bili.parseDuration("145:30"))  // 搜索结果里超过一小时也只写分钟
        assertEquals(3723, Bili.parseDuration("1:02:03"))
        assertEquals(59, Bili.parseDuration("0:59"))
        assertNull(Bili.parseDuration(""))
        assertNull(Bili.parseDuration("12:"))
        assertNull(Bili.parseDuration("ab:cd"))
        assertNull(Bili.parseDuration("1:2:3:4"))
    }

    @Test
    fun counts() {
        assertEquals("950", Bili.formatCount(950))
        assertEquals("1万", Bili.formatCount(10_000))
        assertEquals("70.2万", Bili.formatCount(702_196))
        assertEquals("1262万", Bili.formatCount(12_619_769))
        assertEquals("1.2亿", Bili.formatCount(123_456_789))
        assertEquals("", Bili.formatCount(-1))
    }

    @Test
    fun categories() {
        // 内置分类：编号就是搜索关键词；TVBox 分类清单里的第一项是扫码登录 B 站账号用的
        assertTrue(Bili.defaultCategories.isNotEmpty())
        for (category in Bili.defaultCategories) {
            assertTrue(category.id.isNotEmpty() && category.name.isNotEmpty())
            assertFalse(Bili.isLoginCategory(category.id, category.name))
        }
        assertTrue(Bili.isLoginCategory("peizhi", "登陆配置"))
        assertTrue(Bili.isLoginCategory("login", "登录"))
        assertFalse(Bili.isLoginCategory("演唱会超清", "演唱会"))
    }
}
