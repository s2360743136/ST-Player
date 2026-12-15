package com.stplayer.android.player

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.stplayer.android.App
import com.stplayer.android.core.CmsMatch
import com.stplayer.android.core.PlayUrls
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.data.VideoSource
import com.stplayer.android.data.WatchRecord
import com.stplayer.android.ui.clock
import kotlinx.coroutines.launch

// 换源要找的那一集（和电脑版 SwitchTarget 一样）：片名、那一集叫什么、在原来线路里是第几个、原来线路一共几集、
// 原来是哪个源的哪一部（列表里标"正在看"）、换过去从第几秒放（集数对上了才用）
data class SwitchTarget(
    val name: String,
    val episodeName: String,
    val episode: Int,
    val episodeCount: Int,
    val sourceId: String,
    val videoId: String,
    val start: Double,
)

// 正在放的那一集
fun switchTargetOf(request: PlayRequest.Episode, episode: Int, start: Double): SwitchTarget {
    val episodes = request.video.lines[request.line].episodes
    return SwitchTarget(request.video.name, episodes.getOrNull(episode)?.name.orEmpty(), episode, episodes.size,
        request.source.id, request.video.id, start)
}

// 一条观看记录。记录里没存那条线路一共几集：集名里没有集数的（"正片""HD中字"）当电影，有集数的当连续剧（几集都行，
// 只要不是 1）。看完了的从头放（和电脑版 switch_target 一样）
fun switchTargetOf(record: WatchRecord): SwitchTarget {
    val numbered = CmsMatch.episodeNumber(record.episodeName) != null
    return SwitchTarget(record.name, record.episodeName, record.episode, if (numbered) maxOf(record.episode + 1, 2) else 1,
        record.sourceId, record.videoId, if (record.finished) 0.0 else record.position)
}

// 没看过的那一部 → 要播的一集：默认线路，集数按 CmsMatch 对上；对上了从 target.start 放，按位置猜的从头放
// （免得跳到别的集的中间）。没有能播放的地址返回 null
fun switchRequest(source: VideoSource, video: CmsVideo, target: SwitchTarget): PlayRequest.Episode? {
    if (video.lines.isEmpty()) return null
    val line = PlayUrls.defaultLine(video.lines)
    val match = CmsMatch.matchEpisode(video.lines[line].episodes, target.episodeName, target.episode, target.episodeCount) ?: return null
    return PlayRequest.Episode(source, video, line, match.index, if (match.exact) target.start else 0.0)
}

// 换到这一部要放的那一集（和电脑版 SourceSwitchDialog::play_for 一样）：在这个源里看过的接着它自己的进度（集数、位置），
// 没看过的按 target 对上集数
fun switchRequestFor(source: VideoSource, video: CmsVideo, target: SwitchTarget): PlayRequest.Episode? {
    App.instance.history.find(source.id, video.id)?.let { record ->
        resumeRequest(record, source, video)?.let { return it }
    }
    return switchRequest(source, video, target)
}

// 一个源的搜索情况
private sealed interface SwitchState {
    data object Searching : SwitchState
    data class Found(val videos: List<CmsVideo>) : SwitchState
    data object Missing : SwitchState
    data class Failed(val message: String) : SwitchState
}

// 一部找到的片子的测速结果
private sealed interface SpeedState {
    data object Measuring : SpeedState
    data class Measured(val seconds: Double) : SpeedState
    data object Failed : SpeedState
}

// 换源列表：在启用的视频源里一起搜片名一样的（哪个源先回来先显示），每个找到的都测一下速度（见 SpeedProbe），
// 按快慢排、最快的标出来。点一个：看过的源接着它自己的进度，没看过的按集数对上，交给 onPlay。
// 播放页的侧边面板、观看历史的换源对话框都用它；secondary 是灰字的颜色（播放页是深底白字，对话框跟着主题）
@Composable
fun SourceSwitchList(target: SwitchTarget, onPlay: (PlayRequest.Episode) -> Unit, modifier: Modifier = Modifier, secondary: Color = Color.Gray) {
    val app = App.instance
    val sources = remember { app.sources.sources.value.filter { it.enabled } }
    val key = remember(target) { CmsMatch.titleKey(target.name) }
    val states = remember(target) { mutableStateMapOf<String, SwitchState>() }
    val speeds = remember(target) { mutableStateMapOf<String, SpeedState>() }   // "源编号/片子编号" → 测速结果
    val details = remember(target) { mutableStateMapOf<String, CmsVideo>() }     // 搜索结果没带播放地址时取的详情
    var status by remember(target) { mutableStateOf<String?>(null) }  // 正在取播放地址、出错
    var busy by remember(target) { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    LaunchedEffect(target) {
        for (source in sources) {
            states[source.id] = SwitchState.Searching
            launch {
                // 每个源只看搜索结果的第一页：同名的一般就在最前面
                app.cms.search(source, target.name, 1)
                    .onSuccess { page ->
                        val matched = page.videos.filter { CmsMatch.titleKey(it.name) == key }
                        states[source.id] = if (matched.isEmpty()) SwitchState.Missing else SwitchState.Found(matched)
                        // 每一部都测一下换过去要放的那一集（搜索结果没带播放地址的先取一次详情）
                        for (video in matched) {
                            val id = "${source.id}/${video.id}"
                            speeds[id] = SpeedState.Measuring
                            launch {
                                val full = if (video.lines.isNotEmpty()) video else app.cms.detail(source, video.id).getOrNull()?.also { details[id] = it }
                                val episode = full?.let { switchRequestFor(source, it, target) }?.let { it.video.lines[it.line].episodes[it.episode] }
                                val seconds = episode?.let { SpeedProbe.probe(app.http, it.url) }
                                speeds[id] = if (seconds != null) SpeedState.Measured(seconds) else SpeedState.Failed
                            }
                        }
                    }
                    .onFailure { states[source.id] = SwitchState.Failed(it.message ?: "出错了") }
            }
        }
    }
    val how = buildString {
        if (target.episodeName.isNotEmpty()) append("按「${target.episodeName}」对上集数，")
        append(if (target.start > 1.0) "从 ${clock(target.start)} 接着放（集数对不上就从头放）" else "从头放")
    }
    // 找到了的按快慢排：测出速度的从快到慢，然后是还在测的，最后是测不了的；同样的按源的顺序
    fun rank(id: String): Pair<Int, Double> = when (val speed = speeds[id]) {
        is SpeedState.Measured -> 0 to speed.seconds
        SpeedState.Failed -> 2 to 0.0
        else -> 1 to 0.0
    }
    val found = sources.flatMap { source -> (states[source.id] as? SwitchState.Found)?.videos.orEmpty().map { source to it } }
        .sortedWith(compareBy({ rank("${it.first.id}/${it.second.id}").first }, { rank("${it.first.id}/${it.second.id}").second }))
    val fastest = found.firstOrNull { (s, v) -> speeds["${s.id}/${v.id}"] is SpeedState.Measured && !(s.id == target.sourceId && v.id == target.videoId) }
    val others = sources.filter { states[it.id] !is SwitchState.Found }
    Column(modifier) {
        Text("在 ${sources.size} 个启用的视频源里找片名一样的「${target.name}」。看过的源接着那个源上次看到的地方放；没看过的$how。" +
            "后面的速度是试下一小段量出来的，越快越不容易卡。",
            style = MaterialTheme.typography.bodySmall, color = secondary, modifier = Modifier.padding(horizontal = 12.dp, vertical = 6.dp))
        status?.let { Text(it, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.error, modifier = Modifier.padding(horizontal = 12.dp)) }
        LazyColumn {
            items(found, key = { (source, video) -> "${source.id}/${video.id}" }) { (source, video) ->
                val id = "${source.id}/${video.id}"
                val current = source.id == target.sourceId && video.id == target.videoId
                val summary = listOf(video.remarks, video.year, video.type).filter(String::isNotEmpty).joinToString(" · ")
                val speed = when (val state = speeds[id]) {
                    is SpeedState.Measured -> speedText(state.seconds)
                    SpeedState.Failed -> "测速失败"
                    else -> "测速中…"
                }
                // 在这个源里看过：写上会接着放哪（换过去就接着这里）
                val last = if (current) null else app.history.find(source.id, video.id)?.let { record ->
                    if (record.finished) "上次看完了 ${record.episodeName}" else "上次看到 ${record.episodeName} ${clock(record.position)}"
                }
                val title = listOfNotNull(
                    if (current) "${source.name}（正在看）" else source.name,
                    speed,
                    if (fastest?.first == source && fastest.second == video) "最快" else null,
                    last,
                ).joinToString(" · ")
                Column(
                    Modifier.fillMaxWidth()
                        .clickable(enabled = !current && !busy) {
                            scope.launch {
                                busy = true
                                status = null
                                // 搜索结果里没带播放地址的接口：单独取一次详情（测速时取过的直接用）
                                val full = when {
                                    video.lines.isNotEmpty() -> Result.success(video)
                                    details[id] != null -> Result.success(details.getValue(id))
                                    else -> {
                                        status = "正在取「${source.name}」的播放地址…"
                                        app.cms.detail(source, video.id)
                                    }
                                }
                                busy = false
                                full.onSuccess { detail ->
                                    val request = switchRequestFor(source, detail, target)
                                    if (request != null) onPlay(request) else status = "「${detail.name}」在 ${source.name} 里没有能播放的地址"
                                }.onFailure { status = "${source.name}：${it.message}" }
                            }
                        }
                        .padding(horizontal = 12.dp, vertical = 10.dp),
                ) {
                    Text(title, color = if (current) secondary else LocalContentColor.current, style = MaterialTheme.typography.titleSmall)
                    Text(if (summary.isEmpty()) video.name else "${video.name} · $summary", color = secondary,
                        style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
            items(others, key = { it.id }) { source ->
                val text = when (val state = states[source.id]) {
                    is SwitchState.Failed -> "${source.name}：搜不了（${state.message}）"
                    SwitchState.Missing -> "${source.name}：没有同名的"
                    else -> "${source.name}：正在搜…"
                }
                Text(text, color = secondary, style = MaterialTheme.typography.bodySmall, maxLines = 2, overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp))
            }
        }
        if (states.size == sources.size && found.none { (s, v) -> !(s.id == target.sourceId && v.id == target.videoId) } &&
            states.values.none { it == SwitchState.Searching } && sources.isNotEmpty()) {
            Text("别的视频源里都没找到「${target.name}」", color = secondary, style = MaterialTheme.typography.bodySmall,
                modifier = Modifier.padding(12.dp))
        }
    }
}
