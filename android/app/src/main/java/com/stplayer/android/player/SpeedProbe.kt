package com.stplayer.android.player

import android.util.Log
import com.stplayer.android.App
import com.stplayer.android.core.Bili
import com.stplayer.android.core.HlsAds
import com.stplayer.android.core.PlayUrls
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.IOException
import java.util.concurrent.TimeUnit

// 测一集的加载速度（和电脑版 apps/player/source_speed.cpp 一样）：观看历史挑最快的源、换源列表给各个源排快慢用。
// m3u8 先取播放列表（主列表挑码率最高那档），再从中间挑一个分片下前 256 KB（开头常是插播广告，广告的 CDN 和正片不一样）；
// 直接的视频文件就下它自己的前 256 KB。结果是"折算成 1 MB 要几秒"：收到第一个字节之前的时间（取列表、连接、服务器反应）
// 加上按下载速度算的 1 MB 用时，越小越快。最多测 3 秒，到点没下完的按已经下了多少折算；
// 一个字节都没拿到、出错、回来的是网页、整个不到 64 KB（不像视频）的算失败（null）
object SpeedProbe {
    private const val SAMPLE_BYTES = 256 * 1024L
    private const val SCORE_BYTES = 1024 * 1024L
    private const val BUDGET_MS = 3000L
    private const val MIN_VIDEO_BYTES = 64 * 1024L
    private const val MAX_PLAYLIST_BYTES = 4 * 1024 * 1024L
    private const val MAX_PLAYLIST_DEPTH = 2  // 主列表 → 分片列表，最多再跟一层

    suspend fun probe(http: OkHttpClient, url: String): Double? = withContext(Dispatchers.IO) {
        if (Bili.isEpisodeUrl(url)) {
            // B 站的一集：先取真正的视频地址（mp4）再测。取地址的时间不算进成绩（每个 B 站源都一样要取）
            val real = try {
                App.instance.cms.bili.resolvePlayUrl(url)
            } catch (e: IOException) {
                return@withContext null
            }
            return@withContext probe(http, real)
        }
        val started = System.nanoTime()
        fun elapsedMs() = (System.nanoTime() - started) / 1_000_000
        try {
            val sampleUrl = if (PlayUrls.isHls(url)) segmentUrl(http, url) ?: return@withContext null else url
            val remaining = BUDGET_MS - elapsedMs()
            if (remaining <= 0) return@withContext null
            // 整个调用最多再给剩下的时间：到点读取会抛出来，按已经下了多少折算
            val client = http.newBuilder().callTimeout(remaining, TimeUnit.MILLISECONDS).build()
            val request = Request.Builder().url(sampleUrl).header("Range", "bytes=0-${SAMPLE_BYTES - 1}").build()
            client.newCall(request).execute().use { response ->
                if (!response.isSuccessful) return@withContext null
                // 回来的是网页（网页播放器、报错页）：不是视频
                if (response.header("Content-Type")?.startsWith("text/html") == true) return@withContext null
                val input = response.body.byteStream()
                val buffer = ByteArray(16 * 1024)
                var firstByteMs = -1L
                var bytes = 0L
                var ended = false
                while (bytes < SAMPLE_BYTES) {
                    val n = try {
                        input.read(buffer)
                    } catch (e: IOException) {
                        break  // 到点了（或者断了）：按已经下了多少算
                    }
                    if (n < 0) {
                        ended = true
                        break
                    }
                    if (firstByteMs < 0) firstByteMs = elapsedMs()
                    bytes += n
                }
                if (bytes <= 0 || firstByteMs < 0 || (ended && bytes < MIN_VIDEO_BYTES)) return@withContext null
                val setup = firstByteMs / 1000.0
                // 整段一下子就到了时下载时间几乎是 0：按 10 毫秒算，别除出个无穷大
                val downloading = maxOf((elapsedMs() - firstByteMs) / 1000.0, 0.01)
                val seconds = setup + SCORE_BYTES / (bytes / downloading)
                Log.d("SpeedProbe", "测速 ${sampleUrl.toHttpUrlOrNull()?.host}：第一个字节 $firstByteMs 毫秒，" +
                    "下了 $bytes 字节，共 ${elapsedMs()} 毫秒 → ${speedText(seconds)}")
                seconds
            }
        } catch (e: IOException) {
            null
        } catch (e: IllegalArgumentException) {
            null  // 地址不对
        }
    }

    // 取播放列表，返回中间那个分片的地址；主列表跟到码率最高的那档
    private fun segmentUrl(http: OkHttpClient, url: String): String? {
        val client = http.newBuilder().callTimeout(BUDGET_MS, TimeUnit.MILLISECONDS).build()
        var listUrl = url
        for (depth in 0..MAX_PLAYLIST_DEPTH) {
            val (text, base) = client.newCall(Request.Builder().url(listUrl).build()).execute().use { response ->
                if (!response.isSuccessful) return null
                val body = response.body.byteStream().readNBytesCompat(MAX_PLAYLIST_BYTES.toInt())
                String(body, Charsets.UTF_8) to response.request.url.toString()  // 跳转过的话以最后的地址为准
            }
            val playlist = HlsAds.parse(text, base) ?: return null
            if (playlist.isMaster && playlist.variants.isNotEmpty() && depth < MAX_PLAYLIST_DEPTH) {
                listUrl = playlist.variants.maxBy { it.bandwidth }.uri  // 和播放时一样挑码率最高的那档
                continue
            }
            // 从中间挑一个分片：开头常是插播广告，换了 CDN，量出来不准
            return playlist.segments.getOrNull(playlist.segments.size / 2)?.uri
        }
        return null
    }

    private fun java.io.InputStream.readNBytesCompat(limit: Int): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buffer = ByteArray(64 * 1024)
        while (out.size() < limit) {
            val n = read(buffer, 0, minOf(buffer.size, limit - out.size()))
            if (n < 0) break
            out.write(buffer, 0, n)
        }
        return out.toByteArray()
    }
}

// 测速结果给人看的写法："2.3 MB/s"、"640 KB/s"（和电脑版 speed_text 一样）
fun speedText(seconds: Double): String {
    val perSecond = 1024.0 * 1024.0 / maxOf(seconds, 0.001)
    return if (perSecond >= 1024 * 1024) "%.1f MB/s".format(perSecond / (1024 * 1024)) else "%.0f KB/s".format(perSecond / 1024)
}
