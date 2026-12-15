package com.stplayer.android.player

import com.stplayer.android.App
import com.stplayer.android.core.LiveChannel
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.data.LiveSource
import com.stplayer.android.data.VideoSource
import com.stplayer.android.data.WatchRecord
import com.stplayer.android.core.PlayUrls

// 要播的东西。选集列表可能很长，不塞进 Intent，放在内存里交给播放页
sealed interface PlayRequest {
    // 视频源里的一集：会记观看进度、能换集
    data class Episode(
        val source: VideoSource,
        val video: CmsVideo,
        val line: Int,
        val episode: Int,
        val startSeconds: Double = 0.0,
    ) : PlayRequest

    // 一个文件或链接（本机视频、粘贴的网址、别的应用里点开的）：不记进度
    data class Link(val uri: String, val title: String) : PlayRequest

    // 直播源里的一个频道：不记进度；能换台（同一个分组里）、换线路（打不开自动换下一条）
    data class Live(
        val source: LiveSource,
        val groups: List<LiveGroup>,
        val group: Int,
        val channel: Int,
        val line: Int = 0,
    ) : PlayRequest {
        val current: LiveChannel? get() = groups.getOrNull(group)?.channels?.getOrNull(channel)
        val url: String? get() = current?.urls?.getOrNull(line)
        val lineCount: Int get() = current?.urls?.size ?: 0

        // 同一个分组里的上一个（-1）/ 下一个（+1）频道，到头了接着另一头（遥控器换台那样）；从第一条线路放
        fun neighbor(step: Int): Live {
            val count = groups.getOrNull(group)?.channels?.size ?: return this
            if (count == 0) return this
            return copy(channel = ((channel + step) % count + count) % count, line = 0)
        }
    }
}

object PlayQueue {
    @Volatile
    var pending: PlayRequest? = null
}

// 从继续观看接着看（和电脑版 resume_play 一样的规则）：没看完 → 同一集从上次的位置；
// 看完了且有下一集 → 下一集从头；否则同一集从头。线路、集数对不上了（片源更新过）→ 换默认线路、集数夹到范围里、从头
fun resumeRequest(record: WatchRecord, source: VideoSource, video: CmsVideo): PlayRequest.Episode? {
    if (video.lines.isEmpty()) return null
    val lineValid = record.line in video.lines.indices
    val line = if (lineValid) record.line else PlayUrls.defaultLine(video.lines)
    val count = video.lines[line].episodes.size
    val episode = record.episode.coerceIn(0, count - 1)
    if (!lineValid || episode != record.episode) return PlayRequest.Episode(source, video, line, episode, 0.0)
    return when {
        !record.finished -> PlayRequest.Episode(source, video, line, episode, record.position)
        episode + 1 < count -> PlayRequest.Episode(source, video, line, episode + 1, 0.0)
        else -> PlayRequest.Episode(source, video, line, episode, 0.0)
    }
}

// 点开一部片子要放哪：看过的照上面「接着看」的规则，没看过的默认线路第一集从头。没有播放地址返回 null
fun openRequest(source: VideoSource, video: CmsVideo): PlayRequest.Episode? {
    if (video.lines.isEmpty()) return null
    App.instance.history.find(source.id, video.id)?.let { record -> return resumeRequest(record, source, video) }
    return PlayRequest.Episode(source, video, PlayUrls.defaultLine(video.lines), 0)
}
