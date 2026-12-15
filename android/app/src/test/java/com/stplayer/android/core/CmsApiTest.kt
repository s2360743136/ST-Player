package com.stplayer.android.core

import com.stplayer.android.core.CmsApi.Action
import org.junit.Assert.assertEquals
import org.junit.Test

// 测试数据和电脑版 tests/cms_api_test.cpp、移植规格 7.11 一致：两边拼出的地址必须一模一样
class CmsApiTest {
    @Test
    fun requestUrls() {
        val cases = listOf(
            Triple("https://media.example.com", Action.List to ("" to 1), "https://media.example.com/api.php/provide/vod/?ac=videolist"),
            Triple("https://media.example.com/", Action.List to ("" to 3), "https://media.example.com/api.php/provide/vod/?ac=videolist&pg=3"),
            Triple("https://media.example.com/api.php/provide/vod/", Action.Detail to ("1234" to 1), "https://media.example.com/api.php/provide/vod/?ac=videolist&ids=1234"),
            Triple("http://10.0.0.2:8080/api.php/provide/vod/at/json", Action.List to ("" to 1), "http://10.0.0.2:8080/api.php/provide/vod/at/json?ac=videolist"),
            Triple(" https://m.example.com/api.php/provide/vod/?token=abc ", Action.List to ("" to 1), "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist"),
            Triple("https://api.example.com/inc/apijson.php/", Action.List to ("" to 1), "https://api.example.com/inc/apijson.php/?ac=videolist"),
            Triple("https://api.example.com/xinlangapi.php/provide/vod", Action.Detail to ("7" to 1), "https://api.example.com/xinlangapi.php/provide/vod?ac=videolist&ids=7"),
            Triple("https://m.example.com", Action.Classes to ("" to 1), "https://m.example.com/api.php/provide/vod/?ac=list"),
            Triple("https://m.example.com/", Action.Classes to ("" to 5), "https://m.example.com/api.php/provide/vod/?ac=list&pg=5"),
            Triple("https://m.example.com/api.php/provide/vod/?token=abc", Action.Category to ("13" to 2), "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist&t=13&pg=2"),
            Triple("https://m.example.com/?token=abc", Action.List to ("" to 1), "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist"),
            Triple("https://m.example.com?token=abc&", Action.Search to ("x" to 2), "https://m.example.com/api.php/provide/vod/?token=abc&ac=videolist&wd=x&pg=2"),
            Triple("https://m.example.com", Action.Search to (" 流浪 地球 " to 2), "https://m.example.com/api.php/provide/vod/?ac=videolist&wd=%E6%B5%81%E6%B5%AA%20%E5%9C%B0%E7%90%83&pg=2"),
            Triple("https://m.example.com/api.php/provide/vod", Action.Detail to ("1,2" to 1), "https://m.example.com/api.php/provide/vod?ac=videolist&ids=1%2C2"),
            Triple("https://m.example.com/API.PHP/provide/vod/", Action.List to ("" to 2), "https://m.example.com/API.PHP/provide/vod/?ac=videolist&pg=2"),
        )
        for ((base, args, expected) in cases) {
            val (action, valuePage) = args
            assertEquals(base, expected, CmsApi.requestUrl(base, action, valuePage.first, valuePage.second))
        }
    }

    @Test
    fun percentEncode() {
        assertEquals("Az09-._~", CmsApi.percentEncode("Az09-._~"))
        assertEquals("a%20b%2F%26%3D", CmsApi.percentEncode("a b/&="))
        assertEquals("%E4%B8%AD", CmsApi.percentEncode("中"))
    }

    @Test
    fun suggestUrl() {
        assertEquals(
            "https://caiji.maotai999.vip/index.php/ajax/suggest?mid=1&wd=%E7%B9%81%E8%8A%B1&limit=50",
            CmsApi.suggestUrl("https://caiji.maotai999.vip/api.php/provide/vod/from/mtm3u8/at/josn/", " 繁花 ", 50),
        )
        assertEquals(
            "http://media.example.com:8080/index.php/ajax/suggest?mid=1&wd=a&limit=10",
            CmsApi.suggestUrl("http://media.example.com:8080/api.php/provide/vod/?token=abc", "a", 10),
        )
        assertEquals("", CmsApi.suggestUrl("ftp://media.example.com/", "a", 10))
        assertEquals("", CmsApi.suggestUrl("media.example.com", "a", 10))
        assertEquals("", CmsApi.suggestUrl("https:///api.php", "a", 10))
    }
}
