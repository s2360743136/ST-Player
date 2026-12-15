package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

// 和电脑版 tests/tvbox_config_test.cpp 一样的用例
class TvboxConfigTest {
    private val sitesBase64 = "eyJzaXRlcyI6W3sia2V5IjoiYSIsInR5cGUiOjF9XX0K"  // {"sites":[{"key":"a","type":1}]}\n
    private val sitesJson = """{"sites":[{"key":"a","type":1}]}"""

    @Test
    fun plainJsonIsCleaned() {
        val json = TvboxConfig.unwrap(
            ("\n{\n" +
                "  // 整行注释\n" +
                "  \"spider\": \"https://a.example.com/x.jar\", /* 块注释 */\n" +
                "  \"sites\": [{\"name\": \"a // 不是注释\"},],\n" +
                "}\n").toByteArray(),
        ).getOrThrow()
        assertEquals(
            "{\n  \n  \"spider\": \"https://a.example.com/x.jar\", \n  \"sites\": [{\"name\": \"a // 不是注释\"}]\n}",
            json,
        )
    }

    @Test
    fun imageWithBase64Tail() {
        // 一张"图片"（JPEG 开头的几个字节，中间碰巧也有 ** 但前面不是 8 个字母数字），后面接"8 个字母数字 + **" + base64
        val head = byteArrayOf(0xFF.toByte(), 0xD8.toByte(), 0xFF.toByte(), 0xE0.toByte(), 0, 0x10) +
            "JFIF".toByteArray() + byteArrayOf(0) + "**".toByteArray() + byteArrayOf(1, 2) + "junk".toByteArray()
        val raw = head + "Abc12345**$sitesBase64\n".toByteArray()
        assertEquals(sitesJson, TvboxConfig.unwrap(raw).getOrThrow())
    }

    @Test
    fun wholeBase64() {
        assertEquals(sitesJson, TvboxConfig.unwrap(sitesBase64.toByteArray()).getOrThrow())
    }

    @Test
    fun encryptedAndUnknownAreReported() {
        assertTrue(TvboxConfig.unwrap("2423abcdef0123".toByteArray()).exceptionOrNull()!!.message!!.contains("2423"))
        val hidden = byteArrayOf(0xFF.toByte(), 0xD8.toByte()) + "xyzABCDEFGH**MjQyM2FiY2RlZg==".toByteArray()
        assertTrue(TvboxConfig.unwrap(hidden).exceptionOrNull()!!.message!!.contains("2423"))
        assertTrue(TvboxConfig.unwrap("<!doctype html><html></html>".toByteArray()).isFailure)
        assertTrue(TvboxConfig.unwrap("  ".toByteArray()).isFailure)
    }

    @Test
    fun cleanKeepsStringsIntact() {
        assertEquals("""["a,]", "b\"//c", 1]""", TvboxConfig.cleanJson("""["a,]", "b\"//c", 1,]"""))
        assertEquals("{\"a\": 1 \n}", TvboxConfig.cleanJson("{\"a\": 1, // x\n}"))  // 逗号去掉，后面的空格留着
    }
}
