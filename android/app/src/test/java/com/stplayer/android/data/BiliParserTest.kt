package com.stplayer.android.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

// B 站接口返回的解析。样例照 2026-10 实测的返回删减而来（字段名、类型和真的一样）
class BiliParserTest {
    private val source = VideoSource("s1", "B 站", "bilibili:")

    @Test
    fun searchKeepsOnlyVideosAndCleansTitles() {
        // 标题带关键词高亮和实体；时长是 "分:秒"（超过一小时也只写分钟）；混着一条课堂（付费课程，没有 BV 号）
        val body = """
            {"code":0,"message":"OK","data":{"page":1,"numPages":3,"result":[
              {"type":"video","bvid":"BV1bE41127s6","title":"【4K60FPS修复】<em class=\"keyword\">周杰伦</em>2004 &amp; 演唱会",
               "pic":"//i1.hdslb.com/bfs/archive/0ad0.jpg","duration":"145:30","play":12619769,"author":"zyl2012_音乐无限",
               "pubdate":1571227805,"description":"转载自我自己修复"},
              {"type":"ketang","bvid":"","title":"付费课程","pic":"//i0.hdslb.com/x.jpg","duration":"10:00"}
            ]}}
        """.trimIndent()
        val page = BiliParser.parseSearch(body, source, 1).getOrThrow()
        assertEquals(3, page.pageCount)
        assertEquals(1, page.videos.size)
        val video = page.videos[0]
        assertEquals("BV1bE41127s6", video.id)
        assertEquals("【4K60FPS修复】周杰伦2004 & 演唱会", video.name)
        assertEquals("https://i1.hdslb.com/bfs/archive/0ad0.jpg@480w_300h.jpg", video.pic)
        assertEquals("2:25:30", video.remarks)
        assertEquals("UP主 zyl2012_音乐无限", video.type)
        assertEquals("2019", video.year)
        assertEquals("播放 1262万", video.area)
        assertEquals("s1", video.sourceId)
        assertTrue(video.lines.isEmpty())  // 搜索结果没有选集：点开时再取详情
    }

    @Test
    fun popularPagesUntilNoMore() {
        val body = """
            {"code":0,"data":{"list":[{"bvid":"BV1kwp765Ec3","title":"中缅边境的集","pic":"http://i0.hdslb.com/bfs/archive/9589.jpg",
              "duration":610,"owner":{"name":"兔兔不会秃秃"},"stat":{"view":702196},"pubdate":1791693265,"desc":"新一期vlog"}],
              "no_more":false}}
        """.trimIndent()
        val page = BiliParser.parsePopular(body, source, 2).getOrThrow()
        assertEquals(3, page.pageCount)  // 还有下一页：总页数报成"再多一页"
        assertEquals("10:10", page.videos[0].remarks)
        assertEquals("播放 70.2万", page.videos[0].area)
        assertEquals("https://i0.hdslb.com/bfs/archive/9589.jpg@480w_300h.jpg", page.videos[0].pic)
        val last = BiliParser.parsePopular("""{"code":0,"data":{"list":[],"no_more":true}}""", source, 5).getOrThrow()
        assertEquals(5, last.pageCount)
    }

    @Test
    fun viewListsOwnPagesThenCollection() {
        // 一 P 的视频在合集里：第一条线路是它自己（叫「正片」），第二条是整个合集
        val body = """
            {"code":0,"data":{"bvid":"BV19UdwYVEHv","title":"粤语金曲合辑","pic":"http://i2.hdslb.com/a.jpg","desc":"",
              "duration":1703,"pubdate":1744188856,"owner":{"name":"迷觅知音"},"stat":{"view":29000},
              "pages":[{"cid":29329721834,"page":1,"part":"粤语金曲合辑","duration":1703}],
              "ugc_season":{"title":"2025年更新-中文DJ合辑","sections":[
                {"episodes":[{"bvid":"BV1GT6qYNEyr","cid":27656586428,"title":"西海情歌DJ版"},
                             {"bvid":"BV19UdwYVEHv","cid":29329721834,"title":"粤语金曲合辑"}]},
                {"episodes":[{"bvid":"bad","cid":1,"title":"BV 号不对的不要"}]}
              ]}}}
        """.trimIndent()
        val video = BiliParser.parseView(body, source).getOrThrow()
        assertEquals(listOf("本视频", "合集"), video.lines.map { it.name })
        assertEquals(listOf("正片" to "bilibili://video/BV19UdwYVEHv/29329721834"), video.lines[0].episodes.map { it.name to it.url })
        assertEquals(
            listOf("西海情歌DJ版" to "bilibili://video/BV1GT6qYNEyr/27656586428", "粤语金曲合辑" to "bilibili://video/BV19UdwYVEHv/29329721834"),
            video.lines[1].episodes.map { it.name to it.url },
        )
        assertEquals("28:23", video.remarks)
    }

    @Test
    fun viewWithSeveralPages() {
        val body = """
            {"code":0,"data":{"bvid":"BV1UXq5YWEoT","title":"幼儿英语","pic":"","duration":20053,"pages":[
              {"cid":27229619554,"page":1,"part":"01.0a_Unit01 Hello"},{"cid":27229686528,"page":2,"part":""}]}}
        """.trimIndent()
        val video = BiliParser.parseView(body, source).getOrThrow()
        assertEquals(listOf("分P"), video.lines.map { it.name })
        assertEquals(listOf("01.0a_Unit01 Hello", "P2"), video.lines[0].episodes.map { it.name })  // 没写名字的叫 P几
    }

    @Test
    fun errorsAreReadable() {
        assertEquals("这个视频不存在或者看不了了（可能被删掉、设成了不公开）",
            BiliParser.parseView("""{"code":-404,"message":"啥都木有"}""", source).exceptionOrNull()?.message)
        assertEquals("B 站拒绝了请求（访问太频繁），过一会儿再试",
            BiliParser.parseSearch("""{"code":-412,"message":"请求被拦截"}""", source, 1).exceptionOrNull()?.message)
        assertEquals("B 站返回：奇怪的错误（12345）",
            BiliParser.parsePlay("""{"code":12345,"message":"奇怪的错误"}""").exceptionOrNull()?.message)
        assertEquals("B 站返回的不是接口数据（可能被拦了），过一会儿再试",
            BiliParser.parsePlay("<!DOCTYPE html><html></html>").exceptionOrNull()?.message)
        assertEquals("B 站拒绝了请求（访问太频繁），过一会儿再试", BiliParser.httpErrorText(412))
        assertEquals("B 站返回 HTTP 500", BiliParser.httpErrorText(500))
    }

    @Test
    fun playAndVisitorCookie() {
        val play = """{"code":0,"data":{"quality":64,"durl":[{"url":"https://cn-zj.bilivideo.com/upgcxcode/1.mp4?e=x&deadline=1","size":1}]}}"""
        assertEquals("https://cn-zj.bilivideo.com/upgcxcode/1.mp4?e=x&deadline=1", BiliParser.parsePlay(play).getOrThrow())
        assertTrue(BiliParser.parsePlay("""{"code":0,"data":{"durl":[]}}""").isFailure)  // 没给地址
        assertEquals("buvid3=AC25-x%7B; buvid4=B4",
            BiliParser.parseVisitorCookie("""{"code":0,"data":{"b_3":"AC25-x{","b_4":"B4"}}"""))
        assertEquals("", BiliParser.parseVisitorCookie("""{"code":-1}"""))
    }

    @Test
    fun classesSkipLogin() {
        val body = """{"class":[{"type_name":"登陆配置","type_id":"peizhi"},{"type_name":"演唱会","type_id":"演唱会超清"},
            {"type_name":"粤语","type_id":"粤语歌曲超清"}],"filters":{}}"""
        assertEquals(
            listOf(CmsCategory("演唱会超清", "", "演唱会"), CmsCategory("粤语歌曲超清", "", "粤语")),
            BiliParser.parseClasses(body).getOrThrow(),
        )
        assertTrue(BiliParser.parseClasses("""{"class":[{"type_name":"登陆配置","type_id":"peizhi"}]}""").isFailure)
        assertEquals("纪录片超清", BiliParser.defaultCategories().first().id)
    }
}
