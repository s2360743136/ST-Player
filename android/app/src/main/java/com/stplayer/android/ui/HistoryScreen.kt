package com.stplayer.android.ui

import android.content.Context
import android.util.Log
import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.outlined.History
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.stplayer.android.App
import com.stplayer.android.core.CmsMatch
import com.stplayer.android.data.WatchRecord
import com.stplayer.android.player.PlayRequest
import com.stplayer.android.player.SourceSwitchList
import com.stplayer.android.player.SpeedProbe
import com.stplayer.android.player.resumeRequest
import com.stplayer.android.player.speedText
import com.stplayer.android.player.switchTargetOf
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.joinAll
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull

// 继续观看：点一下按编号取一次最新详情（播放地址可能换过），再从上次的位置接着放。
// 同一部片子在几个源里看过的归成一行（按片名比，和电脑版一样），显示看得最远（集数最大）的那个源，点它就接着看它。
// 右边「换源」能点名用哪个源、比一下哪个源快，或者在全部视频源里找
@Composable
fun HistoryScreen() {
    val app = App.instance
    val records by app.history.records.collectAsStateWithLifecycle()
    val sources by app.sources.sources.collectAsStateWithLifecycle()
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    // 源已经删掉的记录不显示（不删除：以后加回来还在）
    val visible = records.filter { record -> sources.any { it.id == record.sourceId } }
    // 按片名归组（片名全是标点、几乎没有的不归组）。records 本来就是最近看的在前，组的先后按最近看的算；
    // 组里看得最远的那个源挪到第一个：这一行显示它，点它就接着看它
    val groups = visible.groupBy { CmsMatch.titleKey(it.name).ifEmpty { "${it.sourceId}/${it.videoId}" } }.values
        .map { group ->
            val furthest = group.maxWithOrNull(progressOrder) ?: group.first()  // 一样远的留最近看的那个
            listOf(furthest) + (group - furthest)
        }
    var switching by remember { mutableStateOf<List<WatchRecord>?>(null) }  // 正在换源的那一组
    var comparing by remember { mutableStateOf<List<WatchRecord>?>(null) }  // 正在比哪个源快的那一组
    HistoryList(
        groups = groups,
        sourceName = { id -> app.sources.find(id)?.name.orEmpty() },
        // 几个源都看过的：接着看得最远的那个源（排在组里第一个）
        onClick = { group -> resume(context, scope, group.first()) },
        onSwitch = { group -> switching = group },
        // 删掉这一部：几个源里的记录一起删
        onRemove = { group -> group.forEach { app.history.remove(it.sourceId, it.videoId) } },
    )
    switching?.let { group ->
        SwitchDialog(group, onDismiss = { switching = null }, onResume = { record ->
            switching = null
            resume(context, scope, record)
        }, onFastest = {
            switching = null
            comparing = group
        })
    }
    comparing?.let { group ->
        // 比的过程中显示一个对话框，可以取消（取消就是把 comparing 清掉，下面的比较跟着停）
        LaunchedEffect(group) {
            val request = fastestRequest(group)
            comparing = null
            if (request != null) startEpisode(context, request)
            else Toast.makeText(context, "「${group.first().name}」在 ${group.size} 个源里都打不开，可以点右边的「换源」找找别的源", Toast.LENGTH_LONG).show()
        }
        AlertDialog(
            onDismissRequest = { comparing = null },
            title = { Text(group.first().name) },
            text = { Text("正在比较 ${group.size} 个源哪个快…") },
            confirmButton = { TextButton(onClick = { comparing = null }) { Text("取消") } },
        )
    }
}

// 一部片子在几个源里看过：各个源取详情、测它自己接着看的那一集的速度，挑最快的那个源、接着它自己的进度放
// （和电脑版 LibraryWindow::resume_fastest 一样）。最多比 4.5 秒，到点就用已经比出来的；都没测出来用能打开的（最近看的优先）
private suspend fun fastestRequest(group: List<WatchRecord>): PlayRequest.Episode? = coroutineScope {
    val app = App.instance
    val requests = arrayOfNulls<PlayRequest.Episode>(group.size)
    val seconds = arrayOfNulls<Double>(group.size)
    // 几个源一起取详情、测速，不互相等（有的源接口慢，取一次详情就要两三秒）
    val jobs = group.mapIndexed { i, record ->
        launch {
            val source = app.sources.find(record.sourceId) ?: return@launch
            val video = app.cms.detail(source, record.videoId).getOrNull() ?: return@launch
            val request = resumeRequest(record, source, video) ?: return@launch
            requests[i] = request
            seconds[i] = SpeedProbe.probe(app.http, request.video.lines[request.line].episodes[request.episode].url)
        }
    }
    withTimeoutOrNull(COMPARE_BUDGET_MS) { jobs.joinAll() }
    jobs.forEach { it.cancel() }  // 到点还没测完的不等了
    val best = group.indices.filter { requests[it] != null && seconds[it] != null }.minByOrNull { seconds[it]!! }
        ?: group.indices.firstOrNull { requests[it] != null }
    Log.i("HistoryScreen", "挑最快的源：" + group.indices.joinToString("，") { i ->
        val name = app.sources.find(group[i].sourceId)?.name.orEmpty()
        "$name ${seconds[i]?.let(::speedText) ?: if (requests[i] != null) "测速失败" else "打不开"}"
    } + " → " + (best?.let { app.sources.find(group[it].sourceId)?.name } ?: "都打不开"))
    best?.let { requests[it] }
}

// 挑最快的源最多比这么久（取详情 + 每个源最多测 3 秒）
private const val COMPARE_BUDGET_MS = 4500L

// 照一条记录接着看：先取一次最新详情（播放地址可能换过）
private fun resume(context: Context, scope: CoroutineScope, record: WatchRecord) {
    val app = App.instance
    val source = app.sources.find(record.sourceId) ?: return
    scope.launch {
        app.cms.detail(source, record.videoId)
            .onSuccess { video ->
                val request = resumeRequest(record, source, video)
                if (request != null) startEpisode(context, request)
                else Toast.makeText(context, "这部影片没有能播放的地址了", Toast.LENGTH_SHORT).show()
            }
            .onFailure { Toast.makeText(context, "「${record.name}」打不开：${it.message}", Toast.LENGTH_LONG).show() }
    }
}

// 比几个源里哪个看得最远：先比集数（集名里的数字，"第71集"→71；没有数字就按第几个），再比那一集看完了没有，最后比看到第几秒
// （和电脑版 progress_key 一样）
private val progressOrder = compareBy<WatchRecord>(
    { CmsMatch.episodeNumber(it.episodeName) ?: (it.episode + 1).toLong() },
    { if (it.finished) 1 else 0 },
    { it.position },
)

private fun progressText(record: WatchRecord): String = when {
    record.finished -> "看完了"
    record.duration > 0 -> "看到 ${clock(record.position)} / ${clock(record.duration)}"
    else -> "看到 ${clock(record.position)}"
}

// 观看历史的样子（只管显示，截图测试也用它）：大标题 + 一部一行；没有记录时一个空状态
@Composable
fun HistoryList(
    groups: List<List<WatchRecord>>,
    sourceName: (String) -> String,
    onClick: (List<WatchRecord>) -> Unit,
    onSwitch: (List<WatchRecord>) -> Unit,
    onRemove: (List<WatchRecord>) -> Unit,
) {
    Column(Modifier.fillMaxSize()) {
        PageHeader("观看历史")
        if (groups.isEmpty()) {
            Hint("还没有看过的剧。点开一部开始看，这里就会记下看到哪了", icon = Icons.Outlined.History)
            return
        }
        LazyColumn(contentPadding = PaddingValues(top = 4.dp, bottom = 16.dp)) {
            items(groups, key = { "${it.first().sourceId}/${it.first().videoId}" }) { group ->
                HistoryItem(group, sourceName, { onClick(group) }, { onSwitch(group) }, { onRemove(group) })
            }
        }
    }
}

// 一部片子一行：左边海报（底部一道细进度条），右边片名、看到哪、来自哪个源；最右边换源、删除
@Composable
private fun HistoryItem(
    group: List<WatchRecord>,
    sourceName: (String) -> String,
    onClick: () -> Unit,
    onSwitch: () -> Unit,
    onRemove: () -> Unit,
) {
    val record = group.first()
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).padding(start = 16.dp, end = 4.dp, top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(Modifier.width(68.dp).aspectRatio(0.7f).clip(MaterialTheme.shapes.small)) {
            Poster(record.pic, Modifier.fillMaxSize(), shape = null)
            if (record.duration > 0) {
                val progress = (record.position / record.duration).toFloat().coerceIn(0f, 1f)
                Box(Modifier.align(Alignment.BottomStart).fillMaxWidth().height(3.dp).background(Color(0x59000000))) {
                    Box(Modifier.fillMaxHeight().fillMaxWidth(progress).background(Brand.Gradient))
                }
            }
        }
        Column(Modifier.weight(1f).padding(start = 14.dp)) {
            Text(record.name, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(listOf(record.episodeName, progressText(record)).filter(String::isNotEmpty).joinToString(" · "),
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(top = 4.dp))
            // 来自哪个源；别的源里也看过的写在后面（如"也在 如意资源（第71集）看过"）
            val others = group.drop(1).joinToString("、") { other ->
                val name = sourceName(other.sourceId)
                if (other.episodeName.isEmpty()) name else "$name（${other.episodeName}）"
            }
            Text(if (others.isEmpty()) sourceName(record.sourceId) else "${sourceName(record.sourceId)} · 也在 $others 看过",
                style = MaterialTheme.typography.bodySmall, color = Brand.Faint,
                maxLines = 2, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(top = 2.dp))
        }
        IconButton(onClick = onSwitch) { Icon(Icons.Filled.SwapHoriz, "换源", tint = Brand.Muted, modifier = Modifier.size(20.dp)) }
        IconButton(onClick = onRemove) { Icon(Icons.Filled.Close, "从历史里删掉", tint = Brand.Faint, modifier = Modifier.size(18.dp)) }
    }
}

// 换源对话框：上面是这一部在哪些源里看过（点名用哪个源，接着那边的进度），下面在全部视频源里找同名的
// （看过的源接着那边的进度，没看过的按最近看的那一集对上集数）
@Composable
private fun SwitchDialog(group: List<WatchRecord>, onDismiss: () -> Unit, onResume: (WatchRecord) -> Unit, onFastest: () -> Unit) {
    val app = App.instance
    val context = LocalContext.current
    val latest = group.first()
    val target = remember(latest) { switchTargetOf(latest) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(if (latest.episodeName.isEmpty()) "换源：${latest.name}" else "换源：${latest.name} ${latest.episodeName}") },
        text = {
            Column {
                // 几个源都看过的：比一下哪个快（用最快的、接着它自己的进度），或者点名用哪个源
                if (group.size > 1) {
                    Text(
                        "比一下 ${group.size} 个源哪个快，用最快的接着看",
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.fillMaxWidth().clickable(onClick = onFastest).padding(vertical = 10.dp),
                    )
                }
                for (other in if (group.size > 1) group else emptyList()) {
                    val name = app.sources.find(other.sourceId)?.name.orEmpty()
                    Text(
                        "用 $name 接着看（${listOf(other.episodeName, progressText(other)).filter(String::isNotEmpty).joinToString(" · ")}）",
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.fillMaxWidth().clickable { onResume(other) }.padding(vertical = 10.dp),
                    )
                }
                if (group.size > 1) HorizontalDivider()
                SourceSwitchList(
                    target,
                    onPlay = { request ->
                        onDismiss()
                        startEpisode(context, request)
                    },
                    modifier = Modifier.heightIn(max = 360.dp),
                    secondary = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        },
        confirmButton = { TextButton(onClick = onDismiss) { Text("关闭") } },
    )
}

// 秒数 → 01:15、1:02:05
fun clock(seconds: Double): String {
    val total = seconds.toLong().coerceAtLeast(0)
    val h = total / 3600
    val m = total % 3600 / 60
    val s = total % 60
    return if (h > 0) "%d:%02d:%02d".format(h, m, s) else "%02d:%02d".format(m, s)
}
