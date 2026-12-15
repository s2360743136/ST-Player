package com.stplayer.android.player

import okhttp3.OkHttpClient
import org.junit.Test
import java.io.File

// 联网对照（平时跳过）：设了环境变量 ST_LIVE_HLS（逗号隔开的 m3u8 地址）和 ST_LIVE_OUT（输出目录）才跑。
// 把去广告后的播放列表写成 android-<序号>.m3u8，和电脑版冒烟程序 hls 模式导出的 filtered.m3u8 逐字节比；
// 再从多连接预下载里读前两段，看速度
class HlsSessionLiveTest {
    @Test
    fun live() {
        val urls = System.getenv("ST_LIVE_HLS")?.split(',')?.map { it.trim() }?.filter { it.isNotEmpty() }.orEmpty()
        val out = System.getenv("ST_LIVE_OUT")?.let(::File) ?: return
        if (urls.isEmpty()) return
        out.mkdirs()
        val report = StringBuilder()
        val http = OkHttpClient()
        for ((i, url) in urls.withIndex()) {
            val started = System.currentTimeMillis()
            val session = HlsSession(url, http)
            val bytes = session.playlistBytes()
            val ms = System.currentTimeMillis() - started
            File(out, "android-$i.m3u8").writeBytes(bytes ?: ByteArray(0))
            report.append("[$i] $url\n  去广告：${bytes?.size ?: "失败"} 字节，$ms 毫秒，${session.notice ?: "没有广告"}\n")
            session.prefetcher?.let { prefetcher ->
                val buffer = ByteArray(64 * 1024)
                for (index in 0..1) {
                    val t = System.currentTimeMillis()
                    val segment = prefetcher.open(index)
                    var total = 0L
                    while (true) {
                        val n = segment.read(total, buffer, 0, buffer.size)
                        if (n < 0) break
                        total += n
                    }
                    report.append("  预下载第 $index 段：$total 字节，${System.currentTimeMillis() - t} 毫秒\n")
                }
            }
            session.close()
        }
        File(out, "report.txt").writeText(report.toString())
    }
}
