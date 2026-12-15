package com.stplayer.android.player

import android.util.Log
import okhttp3.Call
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.Closeable
import java.io.IOException
import java.io.InterruptedIOException
import java.net.URI
import java.util.TreeMap
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

// 一个分片的下载内容：后台边下边往里放，播放器边读边等
class SegmentBuffer {
    private val lock = ReentrantLock()
    private val changed = lock.newCondition()
    private var data = ByteArray(256 * 1024)
    var size = 0
        private set
    var done = false
        private set
    var failed = false
        private set
    @Volatile var cancelled = false  // 不需要了（挪出了窗口、关掉了）：下载线程尽快放弃
    @Volatile var call: Call? = null  // 正在下它的请求：取消时顺手掐掉

    fun have(): Int = lock.withLock { size }

    fun append(bytes: ByteArray, n: Int) = lock.withLock {
        if (size + n > data.size) data = data.copyOf(maxOf(data.size * 2, size + n))
        System.arraycopy(bytes, 0, data, size, n)
        size += n
        changed.signalAll()
    }

    fun finish() = lock.withLock { done = true; changed.signalAll() }
    fun fail() = lock.withLock { failed = true; changed.signalAll() }
    fun wake() = lock.withLock { changed.signalAll() }

    // 从 offset 读最多 length 字节；还没下到就等。返回读到的字节数，-1 表示这一段读完了。
    // 下载失败、被挪出窗口时抛 IOException（播放器会重试）；播放器打断（跳转、停止）时抛 InterruptedIOException
    fun read(offset: Long, out: ByteArray, at: Int, length: Int): Int {
        lock.lock()
        try {
            while (true) {
                if (offset < size) {
                    val n = minOf(length.toLong(), size - offset).toInt()
                    System.arraycopy(data, offset.toInt(), out, at, n)
                    return n
                }
                if (done) return -1
                if (failed || cancelled) throw IOException("分片没下好")
                if (Thread.interrupted()) throw InterruptedIOException()
                try {
                    changed.await(50, TimeUnit.MILLISECONDS)  // 每 50 毫秒看一眼要不要放弃
                } catch (e: InterruptedException) {
                    throw InterruptedIOException()
                }
            }
        } finally {
            lock.unlock()
        }
    }
}

// 剧集分片的多连接预下载（和电脑版 src/media/segment_prefetcher.cpp 同一套）：采集站的 CDN 常给每个连接限速
// （实测单连接约 2 Mbps，比不少片子的码率还低），播放器自己一个连接一段一段地下就会卡。
// 这里在播放器要第 N 段时，开几个连接把第 N 段和后面几段同时下进内存；下完的读过以后也留着（拖回去不用重下），超了丢最远的
class SegmentPrefetcher(
    private val urls: List<String>,
    http: OkHttpClient,
    connections: Int = CONNECTIONS,
    private val window: Int = WINDOW,
    private val cacheBytes: Long = CACHE_BYTES,
) : Closeable {
    // 3 秒没新数据就断开重连、从断开的地方接着下：有的 CDN 会让一部分连接卡死，重连往往马上就快了
    private val http = http.newBuilder().readTimeout(3, TimeUnit.SECONDS).connectTimeout(5, TimeUnit.SECONDS).build()
    private val index = HashMap<String, Int>()
    private val lock = ReentrantLock()
    private val work = lock.newCondition()  // 有新的段要下、或者要关了
    private val buffers = TreeMap<Int, SegmentBuffer>()  // 窗口里的分片 + 窗口外下完了留着的缓存
    private val queue = ArrayDeque<Int>()
    private var current = 0
    private var skip = BooleanArray(urls.size)
    @Volatile private var stopping = false
    private val threads: List<Thread>

    init {
        for ((i, url) in urls.withIndex()) {
            index.putIfAbsent(url, i)
            // 播放器解析分片地址时会规整掉 ./ ../：两种写法都认
            normalized(url)?.let { index.putIfAbsent(it, i) }
        }
        threads = List(connections) { Thread(::worker, "prefetch-$it").apply { isDaemon = true; start() } }
    }

    fun indexOf(url: String): Int? = index[url] ?: normalized(url)?.let { index[it] }

    // 播放器要打开第 i 段：返回这一段的内容（下完了的直接给缓存里的，可能还在下），同时把后面几段排上
    fun open(i: Int): SegmentBuffer = lock.withLock {
        current = i
        buffers[i]?.let { if (it.failed) buffers.remove(i) }  // 以前下载失败过：丢掉重下
        refillLocked()
        work.signalAll()
        buffers.getValue(i)
    }

    // 标出不用下的段（插播广告）
    fun skip(flags: BooleanArray) = lock.withLock {
        skip = flags.copyOf(urls.size)
        refillLocked()
        work.signalAll()
    }

    override fun close() {
        lock.withLock {
            stopping = true
            for (buffer in buffers.values) cancel(buffer)
            buffers.clear()
            queue.clear()
            work.signalAll()
        }
    }

    // 窗口：当前这一段 + 往后不跳过的，凑够 window 段。窗口外没下完的停掉（把连接让给窗口里的），下完的留着当缓存
    private fun refillLocked() {
        val wanted = ArrayList<Int>()
        var i = current
        while (i < urls.size && wanted.size < window) {
            if (i == current || !skip[i]) wanted += i
            i++
        }
        val iterator = buffers.entries.iterator()
        while (iterator.hasNext()) {
            val (k, buffer) = iterator.next()
            if (k in wanted) continue
            if (buffer.done && !skip[k]) continue
            cancel(buffer)
            iterator.remove()
        }
        queue.removeAll { it !in buffers }
        for (k in wanted) {
            if (k !in buffers) {
                buffers[k] = SegmentBuffer()
                if (k == current) queue.addFirst(k) else queue.addLast(k)
            }
        }
        evictLocked(wanted)
    }

    // 下完的分片总共超过 cacheBytes 时，从离当前段最远的开始丢（窗口里的不丢）
    private fun evictLocked(wanted: List<Int>) {
        var total = buffers.values.sumOf { it.have().toLong() }
        if (total <= cacheBytes) return
        val candidates = buffers.entries.filter { it.value.done && it.key !in wanted }
            .sortedByDescending { kotlin.math.abs(it.key - current) }
        for ((k, buffer) in candidates) {
            if (total <= cacheBytes) break
            buffers.remove(k)
            total -= buffer.have()
        }
    }

    private fun cancel(buffer: SegmentBuffer) {
        buffer.cancelled = true
        buffer.call?.cancel()
        buffer.wake()
    }

    private fun worker() {
        while (true) {
            val (i, buffer) = lock.withLock {
                while (!stopping && queue.isEmpty()) work.await()
                if (stopping) return
                val i = queue.removeFirst()
                val buffer = buffers[i] ?: return@withLock null
                i to buffer
            } ?: continue
            download(urls[i], buffer)
        }
    }

    private fun download(url: String, buffer: SegmentBuffer) {
        val chunk = ByteArray(64 * 1024)
        repeat(MAX_ATTEMPTS) { attempt ->
            if (buffer.cancelled || stopping) return
            val have = buffer.have()
            val request = Request.Builder().url(url).apply { if (have > 0) header("Range", "bytes=$have-") }.build()
            try {
                val call = http.newCall(request)
                buffer.call = call
                call.execute().use { response ->
                    if (response.code != 200 && response.code != 206) throw IOException("HTTP ${response.code}")
                    val input = response.body.byteStream()
                    // 续传时服务器不认 Range（回了 200 整段）：把已经有的那么多跳过去
                    if (have > 0 && response.code == 200) input.skipNBytesCompat(have.toLong())
                    while (true) {
                        if (buffer.cancelled || stopping) return
                        val n = input.read(chunk)
                        if (n < 0) break
                        buffer.append(chunk, n)
                    }
                }
                buffer.finish()
                return
            } catch (e: IOException) {
                if (buffer.cancelled || stopping) return
                Log.d(TAG, "分片下载第 ${attempt + 1} 次失败（${e.message}）：${url.substringAfterLast('/')}")
            } finally {
                buffer.call = null
            }
        }
        buffer.fail()
    }

    private fun java.io.InputStream.skipNBytesCompat(count: Long) {
        var left = count
        while (left > 0) {
            val skipped = skip(left)
            if (skipped <= 0) {
                if (read() < 0) throw IOException("续传时数据不够")
                left--
            } else {
                left -= skipped
            }
        }
    }

    private fun normalized(url: String): String? = try {
        URI(url).normalize().toString().takeIf { it != url }
    } catch (e: Exception) {
        null
    }

    companion object {
        private const val TAG = "SegmentPrefetcher"
        const val CONNECTIONS = 6       // 同时开 6 个连接（实测 4 个连接比 1 个快近 3 倍；多开几个，卡住的那个重连时别的照常在下）
        const val WINDOW = 8            // 从当前段起最多提前下 8 段
        const val CACHE_BYTES = 64L shl 20  // 下完的最多在内存里留 64 MB（手机内存比电脑紧，电脑版是 256 MB）
        private const val MAX_ATTEMPTS = 10  // 一段最多连 10 次（每次从断开的地方接着下，重连很便宜）
    }
}
