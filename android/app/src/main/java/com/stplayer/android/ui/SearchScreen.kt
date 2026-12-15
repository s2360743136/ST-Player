package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Search
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.Dp
import com.stplayer.android.App
import com.stplayer.android.core.CmsMatch
import com.stplayer.android.core.LiveChannel
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.data.LiveSource
import com.stplayer.android.player.PlayRequest
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

// 搜索结果里的一个直播频道（混合搜索：频道名对得上的直播频道列一排在影片上面）
data class LiveHit(val source: LiveSource, val groups: List<LiveGroup>, val group: Int, val channel: Int) {
    val item: LiveChannel get() = groups[group].channels[channel]
}

// 搜索：搜全部启用的源，各源同时发，结果按回来的先后追加；出错的源汇总成一句。
// 顺便在启用的直播源里按频道名找（列表 10 分钟内取过的直接用）
class SearchViewModel : ViewModel() {
    private val app = App.instance
    var query by mutableStateOf("")
    var videos by mutableStateOf<List<CmsVideo>>(emptyList())
        private set
    var channels by mutableStateOf<List<LiveHit>>(emptyList())
        private set
    var pending by mutableStateOf(0)
        private set
    var status by mutableStateOf("")
        private set
    private var keyword = ""
    private var page = 0
    private var maxPageCount = 0
    private var lastPageEmpty = false
    private var errors = mutableListOf<String>()
    private val jobs = mutableListOf<Job>()

    fun search() {
        keyword = query.trim()
        jobs.forEach { it.cancel() }
        jobs.clear()
        videos = emptyList()
        channels = emptyList()
        page = 0
        maxPageCount = 0
        status = ""
        if (keyword.isEmpty()) return
        searchLive()
        loadPage(1)
    }

    private fun searchLive() {
        val key = CmsMatch.titleKey(keyword)
        if (key.isEmpty()) return
        for (source in app.lives.enabled()) {
            jobs += viewModelScope.launch {
                val groups = app.lives.groups(source).getOrNull() ?: return@launch
                val hits = mutableListOf<LiveHit>()
                for ((g, group) in groups.withIndex()) {
                    for ((c, channel) in group.channels.withIndex()) {
                        if (channels.size + hits.size >= MAX_LIVE_HITS) break
                        if (CmsMatch.titleKey(channel.name).contains(key)) hits += LiveHit(source, groups, g, c)
                    }
                }
                channels = channels + hits
            }
        }
    }

    fun loadMore() {
        if (pending > 0 || keyword.isEmpty() || page == 0) return
        if (if (maxPageCount > 0) page >= maxPageCount else lastPageEmpty) return
        loadPage(page + 1)
    }

    private fun loadPage(next: Int) {
        val sources = app.sources.enabled()
        if (sources.isEmpty()) {
            status = "还没有启用的视频源：到「我的 → 视频源」里添加"
            return
        }
        page = next
        errors = mutableListOf()
        pending = sources.size
        var gotAny = false
        for (source in sources) {
            jobs += viewModelScope.launch {
                app.cms.search(source, keyword, next).onSuccess { p ->
                    maxPageCount = maxOf(maxPageCount, p.pageCount)
                    val known = videos.map { "${it.sourceId}/${it.id}" }.toSet()
                    val fresh = p.videos.filter { "${it.sourceId}/${it.id}" !in known }
                    if (fresh.isNotEmpty()) gotAny = true
                    videos = videos + fresh
                }.onFailure { errors += "${source.name}：${it.message}" }
                pending--
                if (pending == 0) {
                    lastPageEmpty = !gotAny
                    status = buildString {
                        append(if (videos.isEmpty()) "没搜到“$keyword”" else "共 ${videos.size} 部")
                        if (errors.isNotEmpty()) append("；${errors.size} 个视频源出错：${errors.joinToString("；")}")
                    }
                } else {
                    status = "已有 ${videos.size} 部，还有 $pending 个视频源没回来…"
                }
            }
        }
    }
}

@Composable
fun SearchScreen(openDetail: (CmsVideo) -> Unit, vm: SearchViewModel = viewModel()) {
    val keyboard = LocalSoftwareKeyboardController.current
    val context = LocalContext.current
    val several = App.instance.sources.enabled().size > 1
    val submit = { keyboard?.hide(); vm.search() }
    val openChannel = { hit: LiveHit -> startEpisode(context, PlayRequest.Live(hit.source, hit.groups, hit.group, hit.channel)) }
    // 对得上的直播频道：一排横着滚，放在影片上面（海报墙的表头里不用再留边）
    val liveRow: (@Composable () -> Unit)? = if (vm.channels.isEmpty()) null else {
        { LiveHitsRow(vm.channels, if (vm.videos.isEmpty()) 16.dp else 0.dp, openChannel) }
    }
    Column(Modifier.fillMaxSize()) {
        PageHeader("搜索")
        SearchField(vm.query, { vm.query = it }, onSearch = submit, onClear = { vm.query = "" })
        when {
            vm.videos.isEmpty() && vm.pending > 0 && liveRow == null -> Loading()
            vm.videos.isEmpty() -> Column(Modifier.fillMaxSize()) {
                liveRow?.invoke()
                Hint(
                    if (vm.pending > 0) "影片还在搜…" else vm.status.ifEmpty { "片名、演员都能搜，会同时搜全部启用的视频源；直播频道名也能搜" },
                    icon = Icons.Filled.Search,
                )
            }
            else -> PosterGrid(
                videos = vm.videos,
                // 更新到第几集已经压在海报上了；几个源的结果混在一起时写上来自哪个源
                subtitle = { if (several) it.sourceName else "" },
                onClick = openDetail,
                loadMore = vm::loadMore,
                footer = vm.status,
                header = liveRow,
            )
        }
    }
}

// 搜索结果上面那排直播频道（小字写来自哪个直播源、哪个分组）；截图测试也用它
@Composable
// edge：左右留多宽（放进海报墙的表头时海报墙自己已经留了边，传 0）
internal fun LiveHitsRow(hits: List<LiveHit>, edge: Dp = 16.dp, onClick: (LiveHit) -> Unit) {
    Column(Modifier.fillMaxWidth().padding(bottom = 6.dp)) {
        Text("直播频道（${hits.size}）", style = MaterialTheme.typography.titleSmall, modifier = Modifier.padding(start = edge, bottom = 6.dp))
        LazyRow(contentPadding = PaddingValues(horizontal = edge), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            items(hits) { hit ->
                ChannelCard(hit.item, "${hit.source.name} · ${hit.groups[hit.group].name}", Modifier.width(200.dp)) { onClick(hit) }
            }
        }
    }
}

private const val MAX_LIVE_HITS = 40

// 搜索框：圆角胶囊，左边放大镜，有字时右边一个清除；回车（键盘上的搜索键）就搜
@Composable
fun SearchField(
    query: String,
    onChange: (String) -> Unit,
    onSearch: () -> Unit,
    onClear: () -> Unit,
    placeholder: String = "片名、演员（至少两个字）",
) {
    Row(
        Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp).heightIn(min = 48.dp)
            .clip(CircleShape).background(Brand.Raised).padding(start = 16.dp, end = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(Icons.Filled.Search, null, tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(20.dp))
        Box(Modifier.weight(1f).padding(horizontal = 10.dp)) {
            if (query.isEmpty()) {
                Text(placeholder, color = Brand.Faint, style = MaterialTheme.typography.bodyLarge, maxLines = 1)
            }
            BasicTextField(
                value = query,
                onValueChange = onChange,
                singleLine = true,
                textStyle = MaterialTheme.typography.bodyLarge.copy(color = MaterialTheme.colorScheme.onSurface),
                cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                keyboardActions = KeyboardActions(onSearch = { onSearch() }),
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (query.isNotEmpty()) {
            IconButton(onClick = onClear) {
                Icon(Icons.Filled.Close, "清除", tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(18.dp))
            }
        }
    }
}
