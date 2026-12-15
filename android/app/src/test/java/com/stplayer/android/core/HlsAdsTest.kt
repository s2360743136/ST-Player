package com.stplayer.android.core

import com.stplayer.android.core.HlsAds.Run
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// 测试数据来自移植规格 7.7～7.10（电脑版 C++ 实测）：两端判出的广告必须一样
class HlsAdsTest {
    private fun runs(vararg items: Pair<Double?, Double>) = items.mapIndexed { i, (pts, d) -> Run(i, 1, d, pts) }
    private fun ads(vararg items: Pair<Double?, Double>) = HlsAds.adRuns(runs(*items)).toList()

    @Test
    fun judgeCases() {
        assertEquals(listOf(false, true, false, true), ads(1.48 to 612.0, 1.48 to 18.0, 616.0 to 840.0, 1.48 to 18.0))
        assertEquals(listOf(false, true, true, false), ads(0.0 to 300.0, 1.0 to 10.0, 0.0 to 15.0, 300.5 to 300.0))
        assertEquals(listOf(false, false, false), ads(0.0 to 300.0, 1.0 to 200.0, 301.0 to 300.0))
        assertEquals(listOf(false, false), ads(0.0 to 600.0, 604.0 to 300.0))
        assertEquals(listOf(false, false), ads(0.0 to 100.0, 104.0 to 300.0))
        assertEquals(listOf(true, false, false), ads(1.4 to 15.0, 0.0 to 600.0, 600.0 to 600.0))
        assertEquals(listOf(false, false), ads(1.4 to 15.0, 0.0 to 600.0))
        assertEquals(listOf(false, false, false), ads(0.0 to 300.0, null to 10.0, 310.0 to 300.0))
        assertEquals(listOf(false, false, false), ads(null to 300.0, 1.0 to 10.0, 300.0 to 300.0))
        assertEquals(listOf(false, false, true), ads(0.0 to 300.0, 300.0 to 300.0, 5.0 to 30.0))
        assertEquals(listOf(false, false, false, false), ads(1.48 to 20.72, 22.08 to 20.72, 42.68 to 20.72, 63.28 to 20.72))
        assertEquals(listOf(false, false), ads(0.0 to 1500.0, 0.0 to 1500.0))
    }

    private fun packet(pts: Long, pusi: Boolean = true, streamId: Int = 0xE0): ByteArray {
        val p = ByteArray(188) { 0xFF.toByte() }
        p[0] = 0x47; p[1] = (if (pusi) 0x41 else 0x01).toByte(); p[2] = 0; p[3] = 0x10
        val pes = byteArrayOf(0, 0, 1, streamId.toByte(), 0, 0, 0x80.toByte(), 0x80.toByte(), 5,
            (0x21 or ((pts shr 29).toInt() and 0x0E)).toByte(), (pts shr 22).toByte(),
            (0x01 or ((pts shr 14).toInt() and 0xFE)).toByte(), (pts shr 7).toByte(), (0x01 or ((pts shl 1).toInt() and 0xFE)).toByte())
        pes.copyInto(p, 4)
        return p
    }

    @Test
    fun tsPts() {
        val adapt = Crypto.unhex("47410030" + "07FFFFFFFFFFFFFF" + "000001E0000080800521003777" + "41") + ByteArray(162) { 0xFF.toByte() }
        assertEquals(10.0, HlsAds.tsFirstPts(adapt + adapt + adapt)!!, 1e-9)
        val png = Crypto.unhex("89504E470D0A1A0A")
        assertEquals(616.0, HlsAds.tsFirstPts(png + packet(616L * 90000) + packet(616L * 90000) + packet(616L * 90000))!!, 0.001)
        assertNull(HlsAds.tsFirstPts(ByteArray(1000)))
        assertNull(HlsAds.tsFirstPts(packet(90000) + packet(90000)))  // 只有两个包凑不够三个同步字节
        val audio = (95443.7 * 90000).toLong()
        assertEquals(95443.7, HlsAds.tsFirstPts(packet(0, pusi = false) + packet(audio, streamId = 0xC0) + packet(audio, streamId = 0xC0))!!, 0.001)
    }

    @Test
    fun resolveUrl() {
        val base = "https://cdn.example.com/2026/abc/index.m3u8?t=1"
        val cases = mapOf(
            "seg1.ts" to "https://cdn.example.com/2026/abc/seg1.ts",
            "/hls/seg1.ts" to "https://cdn.example.com/hls/seg1.ts",
            "//other.example.com/a.ts" to "https://other.example.com/a.ts",
            "http://x.example.com/a.ts" to "http://x.example.com/a.ts",
            "2000k/hls/index.m3u8" to "https://cdn.example.com/2026/abc/2000k/hls/index.m3u8",
            "../up.ts" to "https://cdn.example.com/2026/abc/../up.ts",
            "seg.ts?sign=1" to "https://cdn.example.com/2026/abc/seg.ts?sign=1",
            " spaced.ts " to "https://cdn.example.com/2026/abc/spaced.ts",
            "HTTPS://Upper.example.com/a.ts" to "HTTPS://Upper.example.com/a.ts",
        )
        for ((ref, expected) in cases) assertEquals(ref, expected, HlsAds.resolveUrl(base, ref))
        assertEquals("https://a.example.com/p/x.ts", HlsAds.resolveUrl("https://a.example.com/p/q.m3u8#x", "x.ts"))
    }

    private val sample = listOf(
        "#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:6", "#EXT-X-MEDIA-SEQUENCE:0",
        "#EXT-X-KEY:METHOD=AES-128,URI=\"/keys/k1.key\",IV=0x00000000000000000000000000000001",
        "#EXTINF:6.000,", "s0.ts", "#EXTINF:6.000,", "s1.ts",
        "#EXT-X-DISCONTINUITY", "#EXT-X-KEY:METHOD=NONE", "#EXTINF:5.000,", "https://ads.example.net/ad0.ts",
        "#EXT-X-DISCONTINUITY", "#EXT-X-KEY:METHOD=AES-128,URI=\"/keys/k1.key\"", "#EXTINF:6.000,", "s2.ts",
        "#EXT-X-ENDLIST",
    ).joinToString("\r\n", prefix = "﻿")

    @Test
    fun parseAndBuild() {
        val playlist = HlsAds.parse(sample, "https://cdn.example.com/v/index.m3u8")!!
        assertTrue(playlist.encrypted && playlist.endlist)
        assertEquals(5, playlist.header.size)
        assertEquals("#EXT-X-KEY:METHOD=AES-128,URI=\"https://cdn.example.com/keys/k1.key\",IV=0x00000000000000000000000000000001", playlist.header[4])
        assertEquals(4, playlist.segments.size)
        assertEquals(listOf("#EXT-X-KEY:METHOD=NONE", "#EXTINF:5.000,"), playlist.segments[2].tags)
        val runs = HlsAds.runs(playlist)
        assertEquals(3, runs.size)
        assertEquals(
            listOf(
                "#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:6", "#EXT-X-MEDIA-SEQUENCE:0",
                "#EXT-X-KEY:METHOD=AES-128,URI=\"https://cdn.example.com/keys/k1.key\",IV=0x00000000000000000000000000000001",
                "#EXTINF:6.000,", "https://cdn.example.com/v/s0.ts", "#EXTINF:6.000,", "https://cdn.example.com/v/s1.ts",
                "#EXT-X-KEY:METHOD=AES-128,URI=\"https://cdn.example.com/keys/k1.key\"", "#EXTINF:6.000,", "https://cdn.example.com/v/s2.ts",
                "#EXT-X-ENDLIST", "",
            ).joinToString("\n"),
            HlsAds.build(playlist, runs, booleanArrayOf(false, true, false)),
        )
        val kept = HlsAds.build(playlist, runs, booleanArrayOf(false, false, false))
        assertTrue(kept.contains("https://cdn.example.com/v/s1.ts\n#EXT-X-DISCONTINUITY\n#EXT-X-KEY:METHOD=NONE\n#EXTINF:5.000,\nhttps://ads.example.net/ad0.ts\n#EXT-X-DISCONTINUITY\n"))
    }

    @Test
    fun leadingAdAndMiddleAd() {
        val lead = HlsAds.parse("#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXTINF:5,\nad.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:5,\na.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:5,\nb.ts\n#EXT-X-ENDLIST\n", "https://cdn.example.com/v/index.m3u8")!!
        assertEquals("#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXTINF:5,\nhttps://cdn.example.com/v/a.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:5,\nhttps://cdn.example.com/v/b.ts\n#EXT-X-ENDLIST\n",
            HlsAds.build(lead, HlsAds.runs(lead), booleanArrayOf(true, false, false)))
        val middle = HlsAds.parse("#EXTM3U\n#EXT-X-TARGETDURATION:3\n#EXTINF:3,\na.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:3,\nad.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:3,\nb.ts\n#EXT-X-ENDLIST\n", "https://cdn.example.com/x/index.m3u8")!!
        assertEquals("#EXTM3U\n#EXT-X-TARGETDURATION:3\n#EXTINF:3,\nhttps://cdn.example.com/x/a.ts\n#EXTINF:3,\nhttps://cdn.example.com/x/b.ts\n#EXT-X-ENDLIST\n",
            HlsAds.build(middle, HlsAds.runs(middle), booleanArrayOf(false, true, false)))
    }

    @Test
    fun masterPlaylist() {
        val master = HlsAds.parse("#EXTM3U\n#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=800000,RESOLUTION=1280x720\n720/index.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=2000000\n2000k/hls/index.m3u8\n", "https://cdn.example.com/a/index.m3u8")!!
        assertTrue(master.isMaster)
        assertEquals(HlsAds.Variant("https://cdn.example.com/a/2000k/hls/index.m3u8", 2000000), master.variants[1])
        assertNull(HlsAds.parse("<html>", "https://x/"))
        assertArrayEquals(booleanArrayOf(), HlsAds.adRuns(emptyList()))
    }
}
