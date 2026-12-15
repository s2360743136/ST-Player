package com.stplayer.android.data

import org.junit.Assert.assertEquals
import org.junit.Test

// TVBox 配置里挑出能用的：type 0/1 的站点进视频源（XML 写法换成 JSON 地址），lives 进直播源，插件型的只数一下
class TvboxImportTest {
    @Test
    fun picksCmsSitesAndLives() {
        val config = """
            {
              // 插件型的站点（type 3）用不了；type 1、type 0（XML 写法）的是苹果CMS 接口
              "spider": "./jar/spider.jar",
              "sites": [
                {"key": "a", "name": "插件站", "type": 3, "api": "csp_Demo"},
                {"key": "b", "name": "JSON 站", "type": 1, "api": "https://cms.example.com/api.php/provide/vod/"},
                {"key": "c", "name": "XML 站", "type": 0, "api": "https://xml.example.com/api.php/provide/vod/at/xml/"},
                {"key": "d", "name": "老 XML 站", "type": 0, "api": "https://old.example.com/inc/api.php"},
                {"key": "e", "type": "1", "api": "https://noname.example.com/api.php/provide/vod"},
                {"key": "f", "name": "JS 站", "type": 3, "api": "https://js.example.com/a.js"},
              ],
              "lives": [
                {"name": "央视", "type": 0, "url": "./lives/cctv.txt"},
                {"group": "redirect", "channels": [{"name": "老写法", "urls": ["proxy://do=live&type=txt&ext=aHR0cHM6Ly9saXZlLmV4YW1wbGUuY29tL3R2Lm0zdQ=="]}]},
                {"name": "插件直播", "type": 3, "api": "csp_Live", "url": "csp_Live"}
              ]
            }
        """.trimIndent()
        val result = TvboxImport.parse(config.toByteArray(), "http://config.example.com/dir/tv.json").getOrThrow()
        assertEquals(
            listOf(
                "JSON 站" to "https://cms.example.com/api.php/provide/vod/",
                "XML 站" to "https://xml.example.com/api.php/provide/vod/",
                "noname.example.com" to "https://noname.example.com/api.php/provide/vod",
            ),
            result.sources.map { it.name to it.url },
        )
        assertEquals(3, result.pluginSites)
        assertEquals(
            listOf("央视" to "http://config.example.com/dir/lives/cctv.txt", "老写法" to "https://live.example.com/tv.m3u"),
            result.lives.map { it.name to it.url },
        )
        assertEquals(1, result.pluginLives)
    }

    @Test
    fun biliPluginSitesBecomeBiliSources() {
        // B 站的插件站点（csp_Bili、csp_BiliGuard）认成 B 站视频源，ext 里的分类清单地址带过来（对象、地址、JSON 文字三种写法）；
        // 没写分类清单的用内置分类；别的插件照样数成用不了
        val config = """
            {"sites": [
              {"key": "Bili", "name": "🅱哔哔合集┃弹幕", "type": 3, "api": "csp_BiliGuard", "ext": {"json": "https://nos.netease.com/ysf/a.txt"}},
              {"key": "ych", "name": "演唱会", "type": 3, "api": "csp_Bili", "ext": "./json/ych.txt"},
              {"key": "kid", "name": "少儿", "type": "3", "api": "csp_Bili", "ext": "{\"json\": \"https://nos.netease.com/ysf/c.txt\"}"},
              {"key": "plain", "type": 3, "api": "csp_Bili"},
              {"key": "other", "name": "别的插件", "type": 3, "api": "csp_Demo", "ext": {"json": "https://x.example.com/x.txt"}}
            ]}
        """.trimIndent()
        val result = TvboxImport.parse(config.toByteArray(), "http://config.example.com/dir/tv.json").getOrThrow()
        assertEquals(
            listOf(
                "🅱哔哔合集┃弹幕" to "bilibili:https://nos.netease.com/ysf/a.txt",
                "演唱会" to "bilibili:http://config.example.com/dir/json/ych.txt",
                "少儿" to "bilibili:https://nos.netease.com/ysf/c.txt",
                "B 站" to "bilibili:",
            ),
            result.sources.map { it.name to it.url },
        )
        assertEquals(4, result.biliSites)
        assertEquals(1, result.pluginSites)
    }

    @Test
    fun depotsAreListed() {
        val config = """{"urls": [{"name": "一号仓", "url": "http://a.example.com/1.json"}, {"name": "二号仓", "url": "http://a.example.com/2.json"}]}"""
        val result = TvboxImport.parse(config.toByteArray(), "http://a.example.com/").getOrThrow()
        assertEquals(listOf("一号仓  http://a.example.com/1.json", "二号仓  http://a.example.com/2.json"), result.depots)
        assertEquals(0, result.sources.size)
    }

    @Test
    fun normalizesInput() {
        assertEquals("http://www.example.com/tv", TvboxImport.normalizeUrl(" www.example.com/tv "))
        assertEquals("https://a.example.com/x.json", TvboxImport.normalizeUrl("https://a.example.com/x.json;pk;key123"))
    }
}
