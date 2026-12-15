package com.stplayer.android.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

// 解析接口返回、批量导入：错误文案、各种写法都要和电脑版一样
class ParsersTest {
    private val source = VideoSource("s1", "测试源", "https://m.example.com")

    @Test
    fun pageNumbersAndIdsAsText() {
        val page = CmsParser.parsePage(
            """{"page":"2","pagecount":5,"list":[{"vod_id":12345.0,"vod_name":" 天网 ","vod_play_from":"m3u8","vod_play_url":"正片${'$'}https://a/1.m3u8","vod_content":"<p>简介</p>"},{"vod_id":"","vod_name":"没编号"}]}""",
            source,
        ).getOrThrow()
        assertEquals(2, page.page)
        assertEquals(5, page.pageCount)
        assertEquals(1, page.videos.size)  // 没编号的跳过
        val video = page.videos[0]
        assertEquals("12345", video.id)    // 数字编号转成整数文字
        assertEquals("天网", video.name)
        assertEquals("简介", video.content)
        assertEquals("https://a/1.m3u8", video.lines[0].episodes[0].url)
    }

    @Test
    fun searchForbiddenAndEmptyPage() {
        val forbidden = CmsParser.parsePage("""{"code":1002,"msg":"Current API forbids keyword search."}""", source)
        assertEquals(CmsParser.SEARCH_FORBIDDEN, forbidden.exceptionOrNull()?.message)
        // 如意越过最后一页：code 1、list 为 null，当空页
        val empty = CmsParser.parsePage("""{"code":1,"msg":"数据列表","page":2,"pagecount":1,"list":null}""", source).getOrThrow()
        assertTrue(empty.videos.isEmpty())
        assertEquals("接口返回：数据不存在", CmsParser.parsePage("""{"code":1001,"msg":"数据不存在"}""", source).exceptionOrNull()?.message)
        assertEquals("返回的不是视频源接口的数据：检查一下地址填对没有（接口要返回 JSON）",
            CmsParser.parsePage("<html>", source).exceptionOrNull()?.message)
    }

    @Test
    fun suggestIds() {
        assertEquals(listOf("44792", "22412"), CmsParser.parseSuggestIds("""{"code":1,"list":[{"id":44792,"name":"天网"},{"id":"22412"}]}"""))
        assertEquals(null, CmsParser.parseSuggestIds("""{"code":0}"""))
    }

    @Test
    fun categoriesTopLevelHasEmptyParent() {
        val categories = CmsParser.parseCategories("""{"class":[{"type_id":1,"type_pid":0,"type_name":"电影"},{"type_id":6,"type_pid":1,"type_name":"动作片"}]}""").getOrThrow()
        assertEquals(CmsCategory("1", "", "电影"), categories[0])
        assertEquals(CmsCategory("6", "1", "动作片"), categories[1])
    }

    @Test
    fun importDesktopExportKeepsEnabled() {
        // 电脑版「导出」的 JSON
        val parsed = SourceList.parse(
            """[{"enabled":false,"name":"茅台资源","url":"https://caiji.maotai999.vip/api.php/provide/vod/from/mtm3u8/at/josn/"},
               {"enabled":true,"name":"如意 资源","url":"https://cj.rytvapi.com/api.php/provide/vod/from/rym3u8/"}]""",
        )
        assertEquals(listOf("茅台资源", "如意 资源"), parsed.sources.map { it.name })
        assertEquals(listOf(false, true), parsed.sources.map { it.enabled })
        // 导出再导回来一样
        val again = SourceList.parse(SourceList.format(parsed.sources))
        assertEquals(parsed.sources.map { Triple(it.name, it.url, it.enabled) }, again.sources.map { Triple(it.name, it.url, it.enabled) })
    }

    @Test
    fun importLines() {
        val parsed = SourceList.parse(
            """
            # 注释
            家里的服务器 https://media.example.com/api.php/provide/vod/
            如意,https://cj.rytvapi.com/api.php/provide/vod/
            { key: "ffzy", name: "非凡影视", api: "https://api.ffzyapi.com/api.php/provide/vod" },
            https://only.example.com
            这一行没有地址
            """.trimIndent(),
        )
        assertEquals(listOf("家里的服务器", "如意", "非凡影视", "only.example.com"), parsed.sources.map { it.name })
        assertEquals("https://api.ffzyapi.com/api.php/provide/vod", parsed.sources[2].url)
        assertEquals(1, parsed.skipped)
        assertTrue(sameSourceUrl("https://A.example.com/x/", " https://a.example.com/x"))
    }

    @Test
    fun importBiliSources() {
        // B 站视频源：整段 bilibili:… 是地址（不能只拿后面那个 https 当苹果CMS 接口）；没名字的叫「B 站」；JSON 里的也认
        val parsed = SourceList.parse(
            """
            B 站 bilibili:
            演唱会 bilibili:https://nos.netease.com/ysf/a.txt
            bilibili:
            """.trimIndent(),
        )
        assertEquals(
            listOf("B 站" to "bilibili:", "演唱会" to "bilibili:https://nos.netease.com/ysf/a.txt", "B 站" to "bilibili:"),
            parsed.sources.map { it.name to it.url },
        )
        val json = SourceList.parse("""[{"name":"哔哔","url":"bilibili:","enabled":false}]""")
        assertEquals(listOf(Triple("哔哔", "bilibili:", false)), json.sources.map { Triple(it.name, it.url, it.enabled) })
    }
}
