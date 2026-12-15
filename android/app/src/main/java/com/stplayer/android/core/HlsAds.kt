package com.stplayer.android.core

import kotlin.math.abs

// HLS 去插播广告（和电脑版 src/core/hls_ads.cpp 逐条一致：两端判出同样的广告，时间线才一样，同步过去的观看进度才对得上）。
// 采集站常在正片里插一段广告，前后各一个 #EXT-X-DISCONTINUITY，广告分片的时间戳从 1 秒多重新开始。
// 做法：按断点把分片切成段落，读每个段落第一个分片开头的时间戳，接不上正片时间线、后面正片又接回来的段落就是广告，删掉。
// 有的站（如意资源）每 5 段打一个断点但时间戳连续：不能见断点就删
object HlsAds {
    data class Segment(val uri: String, val tags: List<String>, val duration: Double, val discontinuity: Boolean)
    data class Variant(val uri: String, val bandwidth: Long)

    data class Playlist(
        val header: List<String>,
        val segments: List<Segment>,
        val variants: List<Variant>,
        val isMaster: Boolean,
        val endlist: Boolean,
        val encrypted: Boolean,
    )

    // 段落：从第 first 个分片起的 count 个分片，时长是 #EXTINF 之和，pts 是第一个分片开头的时间戳（读不到为 null）
    data class Run(val first: Int, val count: Int, val duration: Double, val pts: Double? = null)

    private const val CONTINUITY_TOLERANCE = 2.5  // 秒：时间戳差这么多以内算接得上
    private const val MAX_AD_SECONDS = 180.0      // 广告最长 3 分钟：更长的"接不上"是换了时间线（合集）

    // 解析 m3u8。不是 m3u8（第一行不是 #EXTM3U）返回 null
    fun parse(text: String, base: String): Playlist? {
        val header = mutableListOf<String>()
        val segments = mutableListOf<Segment>()
        val variants = mutableListOf<Variant>()
        var isMaster = false
        var endlist = false
        var encrypted = false
        var pendingTags = mutableListOf<String>()
        var pendingDuration = 0.0
        var pendingDiscontinuity = false
        var pendingBandwidth: Long? = null
        var first = true
        for (raw in text.split('\n')) {
            val line = raw.trimStart(' ', '\t', '\r', '﻿').trimEnd(' ', '\t', '\r')
            if (line.isEmpty()) continue
            if (first) {
                if (line != "#EXTM3U") return null
                header += line
                first = false
                continue
            }
            when {
                line.startsWith("#EXT-X-STREAM-INF") -> {
                    isMaster = true
                    pendingBandwidth = bandwidthOf(line)
                }
                !line.startsWith("#") -> {
                    val bandwidth = pendingBandwidth
                    if (bandwidth != null) {
                        variants += Variant(resolveUrl(base, line), bandwidth)
                        pendingBandwidth = null
                    } else {
                        segments += Segment(resolveUrl(base, line), pendingTags, pendingDuration, pendingDiscontinuity)
                        pendingTags = mutableListOf()
                        pendingDuration = 0.0
                        pendingDiscontinuity = false
                    }
                }
                line.startsWith("#EXT-X-ENDLIST") -> endlist = true
                line.startsWith("#EXT-X-DISCONTINUITY") && !line.startsWith("#EXT-X-DISCONTINUITY-SEQUENCE") -> pendingDiscontinuity = true
                else -> {
                    var tag = line
                    if (tag.startsWith("#EXT-X-KEY") || tag.startsWith("#EXT-X-MAP")) tag = absolutizeUri(tag, base)
                    if (tag.startsWith("#EXT-X-KEY") && !tag.contains("METHOD=NONE")) encrypted = true
                    if (tag.startsWith("#EXTINF:")) pendingDuration = leadingDouble(tag.substring(8))
                    val segmentTag = tag.startsWith("#EXTINF") || tag.startsWith("#EXT-X-BYTERANGE") || tag.startsWith("#EXT-X-PROGRAM-DATE-TIME")
                    if (segments.isEmpty() && !segmentTag && pendingTags.isEmpty()) header += tag else pendingTags += tag
                }
            }
        }
        if (first) return null
        return Playlist(header, segments, variants, isMaster, endlist, encrypted)
    }

    // 相对地址补成绝对地址（纯字符串处理，不规整 ../，和电脑版 resolve_url 一样）
    fun resolveUrl(base: String, ref: String): String {
        val r = ref.trim(' ', '\t', '\r', '\n')
        val scheme = r.indexOf("://")
        if (scheme >= 0 && !r.substring(0, scheme).contains('/')) return r
        val bs = base.indexOf("://")
        if (r.startsWith("//")) return base.substring(0, bs + 1) + r
        val cut = base.indexOfAny(charArrayOf('?', '#'))
        val path = if (cut >= 0) base.substring(0, cut) else base
        if (r.startsWith("/")) {
            val hostEnd = path.indexOf('/', bs + 3)
            return (if (hostEnd >= 0) path.substring(0, hostEnd) else path) + r
        }
        val slash = path.lastIndexOf('/')
        return if (slash >= 0) path.substring(0, slash + 1) + r else r
    }

    // 按断点切段落（第 0 个分片即使带断点也只是第一个段落的开头）
    fun runs(playlist: Playlist): List<Run> {
        val runs = mutableListOf<Run>()
        for ((i, segment) in playlist.segments.withIndex()) {
            if (i == 0 || segment.discontinuity) {
                runs += Run(i, 1, segment.duration)
            } else {
                val last = runs.removeAt(runs.lastIndex)
                runs += last.copy(count = last.count + 1, duration = last.duration + segment.duration)
            }
        }
        return runs
    }

    // MPEG-TS 开头第一个带时间戳的音视频包的 PTS（秒）。读不出返回 null
    fun tsFirstPts(data: ByteArray): Double? {
        fun u(i: Int) = data[i].toInt() and 0xFF
        var start = -1
        var k = 0
        while (k + 376 < data.size && k < 65536) {
            if (u(k) == 0x47 && u(k + 188) == 0x47 && u(k + 376) == 0x47) {
                start = k
                break
            }
            k++
        }
        if (start < 0) return null
        var at = start
        while (at + 188 <= data.size) {
            val p = at
            at += 188
            if (u(p) != 0x47 || (u(p + 1) and 0x40) == 0) continue  // 不是一个 PES 的开头
            val afc = (u(p + 3) shr 4) and 3
            if (afc == 2) continue  // 只有调整字段
            var off = 4
            if (afc == 3) off += 1 + u(p + 4)
            if (off + 14 > 188) continue
            val pes = p + off
            if (u(pes) != 0 || u(pes + 1) != 0 || u(pes + 2) != 1 || u(pes + 3) !in 0xC0..0xEF || (u(pes + 7) and 0x80) == 0) continue
            val pts = ((u(pes + 9).toLong() shr 1) and 7) shl 30 or (u(pes + 10).toLong() shl 22) or
                ((u(pes + 11).toLong() shr 1) shl 15) or (u(pes + 12).toLong() shl 7) or (u(pes + 13).toLong() shr 1)
            return pts / 90000.0
        }
        return null
    }

    // 哪些段落是广告（和电脑版 hls_ad_runs 一样）
    fun adRuns(runs: List<Run>): BooleanArray {
        val ads = judge(runs)
        val n = runs.size
        // 片头广告：第一段落短、第二段落接不上它，而 judge 把第二段落当成"换了时间线"
        val p0 = runs.getOrNull(0)?.pts
        val p1 = runs.getOrNull(1)?.pts
        if (n >= 3 && p0 != null && p1 != null && runs[0].duration <= MAX_AD_SECONDS &&
            abs(p1 - (p0 + runs[0].duration)) > CONTINUITY_TOLERANCE && !ads[0] && !ads[1]
        ) {
            val rest = judge(runs.subList(1, n))
            ads[0] = true
            for (i in 1 until n) ads[i] = rest[i - 1]
        }
        return ads
    }

    private fun judge(runs: List<Run>): BooleanArray {
        val n = runs.size
        val ads = BooleanArray(n)
        var expected: Double? = null
        var since = 0.0
        fun continues(pts: Double, exp: Double) = abs(pts - exp) <= CONTINUITY_TOLERANCE + since * 0.01  // 误差按推出去的长度放宽 1%
        var i = 0
        while (i < n) {
            val r = runs[i]
            val pts = r.pts
            val exp = expected
            if (pts == null) {
                if (exp != null) {  // 读不到的当正片，时间线照推
                    expected = exp + r.duration
                    since += r.duration
                }
                i++
                continue
            }
            if (exp == null || continues(pts, exp)) {
                expected = pts + r.duration  // 用真实时间戳校准
                since = r.duration
                i++
                continue
            }
            // 接不上：往后找接回原时间线的段落
            var gap = 0.0
            var back = n
            var j = i
            while (j < n && gap <= MAX_AD_SECONDS) {
                val pj = runs[j].pts
                if (j > i && pj != null && continues(pj, exp)) {
                    back = j
                    break
                }
                gap += runs[j].duration
                j++
            }
            if (back < n || gap <= MAX_AD_SECONDS) {  // 接回来了；或者到结尾都没接回但剩下的不长（片尾广告）
                for (k in i until back) ads[k] = true
                i = back
                continue
            }
            expected = pts + r.duration  // 时间线真的换了（合集），以后按新的算
            since = r.duration
            i++
        }
        return ads
    }

    // 输出去掉广告的播放列表：地址都是绝对地址；广告前后的断点去掉，别的断点保留
    fun build(playlist: Playlist, runs: List<Run>, ads: BooleanArray): String {
        val out = StringBuilder()
        for (line in playlist.header) out.append(line).append('\n')
        var emitted = false
        for ((r, run) in runs.withIndex()) {
            if (ads[r]) continue
            for (i in run.first until run.first + run.count) {
                val segment = playlist.segments[i]
                if (emitted && i == run.first && segment.discontinuity && !(r > 0 && ads[r - 1])) out.append("#EXT-X-DISCONTINUITY\n")
                for (tag in segment.tags) out.append(tag).append('\n')
                out.append(segment.uri).append('\n')
                emitted = true
            }
        }
        if (playlist.endlist) out.append("#EXT-X-ENDLIST\n")
        return out.toString()
    }

    private fun bandwidthOf(line: String): Long {
        val at = line.indexOf("BANDWIDTH=")
        if (at < 0) return 0
        return line.substring(at + 10).takeWhile { it.isDigit() }.toLongOrNull() ?: 0
    }

    private fun absolutizeUri(tag: String, base: String): String {
        val start = tag.indexOf("URI=\"")
        if (start < 0) return tag
        val end = tag.indexOf('"', start + 5)
        if (end < 0) return tag
        return tag.substring(0, start + 5) + resolveUrl(base, tag.substring(start + 5, end)) + tag.substring(end)
    }

    private fun leadingDouble(text: String): Double {
        val m = Regex("""^\s*[+-]?(\d+(\.\d*)?|\.\d+)([eE][+-]?\d+)?""").find(text) ?: return 0.0
        return m.value.trim().toDoubleOrNull() ?: 0.0
    }
}
