package com.stplayer.android.player

import android.util.Log
import com.stplayer.android.core.HlsAds
import okhttp3.Call
import okhttp3.Callback
import okhttp3.Dispatcher
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import java.io.Closeable
import java.io.IOException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.math.roundToInt

// 一集 m3u8 的去广告 + 预下载（和电脑版 HlsAdFilter::prepare 同一个流程）。播放器第一次要这个 m3u8 时才做（在它的加载线程里）：
// 下载播放列表 → 主列表就选码率最高的那档 → 按断点切段落、读各段开头的时间戳判断广告 → 生成去掉广告的列表交给播放器；
// 同时开始多连接预下载分片。最近 16 集的结果记着，同一集再打开（换集回来、续播）不用再读
class HlsSession(val url: String, private val http: OkHttpClient) : Closeable {
    @Volatile var prefetcher: SegmentPrefetcher? = null
        private set
    @Volatile var notice: String? = null  // "已跳过 N 处插播广告（约 S 秒）"，播放页显示一下
        private set
    private var prepared = false
    private var playlist: ByteArray? = null
    @Volatile private var closed = false

    // 去掉广告后的播放列表（UTF-8）；做不成（下载失败、不是 m3u8）返回 null，播放器就按原地址播
    fun playlistBytes(): ByteArray? = synchronized(this) {
        if (!prepared) {
            prepared = true
            playlist = try {
                prepare()
            } catch (e: Exception) {
                Log.w(TAG, "去广告没做成，按原列表播：${e.message}")
                null
            }
        }
        playlist
    }

    override fun close() {
        closed = true
        prefetcher?.close()
    }

    private fun prepare(): ByteArray? {
        cache[url]?.let { hit ->
            if (hit.segmentUrls.size > 1) prefetcher = SegmentPrefetcher(hit.segmentUrls, http).also { it.open(0) }
            notice = hit.notice
            return hit.text.toByteArray()
        }
        val started = System.currentTimeMillis()
        var base = url
        var parsed = HlsAds.parse(fetchText(base) ?: return null, base) ?: return null
        if (parsed.isMaster && parsed.variants.isNotEmpty()) {
            base = parsed.variants.maxBy { it.bandwidth }.uri  // 码率最高的那档（并列取第一个）
            parsed = HlsAds.parse(fetchText(base) ?: return null, base) ?: return null
        }
        if (parsed.isMaster || parsed.segments.isEmpty()) return null
        // 预下载：没有 BYTERANGE、不止一个分片时；拿到列表就开始下第一段，和下面读时间戳同时进行
        val byteRange = parsed.segments.any { s -> s.tags.any { it.startsWith("#EXT-X-BYTERANGE") } }
        if (!byteRange && parsed.segments.size > 1 && !closed) {
            prefetcher = SegmentPrefetcher(parsed.segments.map { it.uri }, http).also { it.open(0) }
        }
        var runs = HlsAds.runs(parsed)
        var ads = BooleanArray(runs.size)
        if (parsed.endlist && !parsed.encrypted && runs.size >= 2) {
            val pts = probe(runs.map { parsed.segments[it.first].uri })
            runs = runs.mapIndexed { i, r -> r.copy(pts = pts[i]) }
            ads = HlsAds.adRuns(runs)
        }
        val removedCount = ads.count { it }
        val removedSeconds = runs.filterIndexed { i, _ -> ads[i] }.sumOf { it.duration }
        val text = HlsAds.build(parsed, runs, ads)
        // 广告分片不用下
        val segmentSkip = BooleanArray(parsed.segments.size)
        for ((i, r) in runs.withIndex()) if (ads[i]) for (k in r.first until r.first + r.count) segmentSkip[k] = true
        prefetcher?.skip(segmentSkip)
        notice = if (removedCount > 0) "已跳过 $removedCount 处插播广告（约 ${removedSeconds.roundToInt()} 秒）" else null
        Log.d(TAG, "插播广告检查：${runs.size} 个段落，删掉 $removedCount 处，用了 ${System.currentTimeMillis() - started} 毫秒")
        val keptUrls = if (prefetcher != null) parsed.segments.filterIndexed { i, _ -> !segmentSkip[i] }.map { it.uri } else emptyList()
        synchronized(cache) { cache[url] = Cached(text, keptUrls, notice) }
        return text.toByteArray()
    }

    // 下载播放列表：最多 8 MB，10 秒没数据算失败
    private fun fetchText(target: String): String? {
        val client = http.newBuilder().readTimeout(10, TimeUnit.SECONDS).build()
        client.newCall(Request.Builder().url(target).build()).execute().use { response ->
            if (response.code != 200) throw IOException("播放列表 HTTP ${response.code}")
            val body = response.body
            val bytes = body.byteStream().readNBytesCompat(MAX_PLAYLIST_BYTES)
            return String(bytes, Charsets.UTF_8)
        }
    }

    // 并发读每个段落第一个分片的开头 4 KB，取时间戳。总共最多 5 秒：到点没回来的当读不到（按正片处理）。
    // 单个请求 3 秒没数据算卡住；连不上、5xx 时重发（最多 3 次），4xx 不重试
    private fun probe(urls: List<String>): List<Double?> {
        val results = arrayOfNulls<Double>(urls.size)
        val latch = CountDownLatch(urls.size)
        val calls = java.util.Collections.synchronizedList(mutableListOf<Call>())
        val started = System.currentTimeMillis()
        fun send(i: Int, attempt: Int) {
            val call = probeClient.newCall(
                Request.Builder().url(urls[i]).header("Range", "bytes=0-${PROBE_BYTES - 1}").header("Accept", "*/*").build(),
            )
            calls += call
            call.enqueue(object : Callback {
                override fun onResponse(call: Call, response: Response) {
                    response.use {
                        if (it.code == 200 || it.code == 206) {
                            val head = try {
                                it.body.byteStream().readNBytesCompat(PROBE_BYTES)
                            } catch (e: IOException) {
                                ByteArray(0)
                            }
                            results[i] = HlsAds.tsFirstPts(head)
                            latch.countDown()
                        } else if (it.code >= 500 && retry(i, attempt)) {
                            Unit
                        } else {
                            latch.countDown()
                        }
                    }
                }

                override fun onFailure(call: Call, e: IOException) {
                    if (!retry(i, attempt)) latch.countDown()
                }

                fun retry(i: Int, attempt: Int): Boolean {
                    if (closed || attempt >= 3 || System.currentTimeMillis() - started + 3000 >= PROBE_BUDGET_MS) return false
                    send(i, attempt + 1)
                    return true
                }
            })
        }
        for (i in urls.indices) send(i, 1)
        latch.await(PROBE_BUDGET_MS, TimeUnit.MILLISECONDS)
        synchronized(calls) { calls.forEach { it.cancel() } }  // 到点还没回来的不要了
        return results.toList()
    }

    // 读时间戳专用：3 秒没数据算卡住；同一个 CDN 的几十个请求一起发（HTTP/2 下走一条连接）
    private val probeClient: OkHttpClient by lazy {
        http.newBuilder()
            .readTimeout(3, TimeUnit.SECONDS)
            .dispatcher(Dispatcher().apply { maxRequests = 64; maxRequestsPerHost = 64 })
            .build()
    }

    private data class Cached(val text: String, val segmentUrls: List<String>, val notice: String?)

    companion object {
        private const val TAG = "HlsSession"
        private const val MAX_PLAYLIST_BYTES = 8 shl 20
        private const val PROBE_BYTES = 4096
        private const val PROBE_BUDGET_MS = 5000L

        // 最近 16 集的结果（同一个原始 m3u8 地址）
        private val cache = object : LinkedHashMap<String, Cached>(16, 0.75f, false) {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, Cached>?) = size > 16
        }
    }
}

// 读最多 limit 字节（InputStream.readNBytes 要 API 33）
internal fun java.io.InputStream.readNBytesCompat(limit: Int): ByteArray {
    val out = java.io.ByteArrayOutputStream()
    val buffer = ByteArray(16 * 1024)
    while (out.size() < limit) {
        val n = read(buffer, 0, minOf(buffer.size, limit - out.size()))
        if (n < 0) break
        out.write(buffer, 0, n)
    }
    return out.toByteArray()
}
