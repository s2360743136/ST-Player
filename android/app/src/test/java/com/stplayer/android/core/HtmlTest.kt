package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// 测试数据来自移植规格 7.11（和电脑版 C++ 实测一致）
class HtmlTest {
    @Test
    fun strip() {
        assertEquals("第一段\n第二 段 & 更多", Html.strip("<p>第一段</p><p>  第二&nbsp;段 &amp; 更多 </p>"))
        assertEquals("一\n二\n三", Html.strip("一<br/>二<br>三"))
        assertEquals("中文 <b> &unknown; a&b", Html.strip("&#20013;&#x6587; &lt;b&gt; &unknown; a&b"))
        assertEquals("正文后面", Html.strip("<span class=\"x\">正文</span>后面<没有结束"))
        assertEquals("", Html.strip(""))
    }

    @Test
    fun videoCategories() {
        assertTrue(isVideoCategory("国产剧"))
        assertFalse(isVideoCategory("演员库"))
        assertFalse(isVideoCategory("电影解说"))
    }
}
