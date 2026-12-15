package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.LiveTv
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.ViewModel
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import coil3.compose.AsyncImage
import com.stplayer.android.App
import com.stplayer.android.core.CmsMatch
import com.stplayer.android.core.LiveChannel
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.data.LiveSource
import com.stplayer.android.player.PlayRequest
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

// 直播页的状态：选的直播源、它的分组和频道、选中的分组、搜频道的词
class LiveViewModel : ViewModel() {
    private val app = App.instance
    var sourceId by mutableStateOf(app.lives.current()?.id.orEmpty())
        private set
    var groups by mutableStateOf<List<LiveGroup>>(emptyList())
        private set
    var group by mutableIntStateOf(0)
        private set
    var loading by mutableStateOf(false)
        private set
    var error by mutableStateOf("")
        private set
    var filter by mutableStateOf("")
    private var loadedFor = ""                         // groups 是哪个直播源的
    private var autoPick = app.lives.currentId.isEmpty()  // 直播源是自动选的（还没自己选过）：取不到就自动换下一个
    private var job: Job? = null

    fun current(): LiveSource? = app.lives.enabled().let { list -> list.firstOrNull { it.id == sourceId } ?: list.firstOrNull() }

    // 直播源列表变了（「我的」里加了、删了）或者刚进来：当前的还没取过就取
    fun ensureLoaded() {
        val source = current() ?: return
        if ((loadedFor != source.id || (groups.isEmpty() && error.isEmpty())) && !loading) load(false)
    }

    fun pick(id: String) {
        autoPick = false
        sourceId = id
        app.lives.currentId = id
        filter = ""
        load(false)
    }

    fun refresh() = load(true)

    fun selectGroup(index: Int) {
        group = index
        groups.getOrNull(index)?.let { app.lives.lastGroup = it.name }
        filter = ""
    }

    private fun load(force: Boolean) {
        val source = current() ?: return
        sourceId = source.id
        job?.cancel()
        loading = true
        error = ""
        job = viewModelScope.launch {
            app.lives.groups(source, force).onSuccess { list ->
                if (autoPick) {
                    app.lives.currentId = source.id  // 自动换到的能用：下次直接从它开始
                    autoPick = false
                }
                groups = list
                loadedFor = source.id
                // 上次看的分组（按名字找：列表更新后下标可能变了）
                group = list.indexOfFirst { it.name == app.lives.lastGroup }.coerceAtLeast(0)
                loading = false
            }.onFailure {
                val enabled = app.lives.enabled()
                val index = enabled.indexOfFirst { e -> e.id == source.id }
                if (autoPick && index + 1 < enabled.size) {
                    // 自动选的那个取不到（直播列表常有失效的）：换下一个试试
                    sourceId = enabled[index + 1].id
                    loading = false
                    load(false)
                    return@launch
                }
                groups = emptyList()
                loadedFor = source.id
                error = "「${source.name}」这个直播列表现在取不到（${it.message}）。\n直播列表常有失效的：右上角换一个直播源，或者过一会儿点刷新再试"
                loading = false
            }
        }
    }
}

// 直播：右上角选直播源，下面搜频道、一排分组、这一组的频道（点了进播放页放）
@Composable
fun LiveScreen(vm: LiveViewModel = viewModel()) {
    val app = App.instance
    val context = LocalContext.current
    val sources by app.lives.sources.collectAsStateWithLifecycle()
    LaunchedEffect(sources) { vm.ensureLoaded() }
    val enabled = sources.filter { it.enabled }
    LiveContent(
        sources = enabled,
        current = vm.current(),
        onPick = vm::pick,
        groups = vm.groups,
        group = vm.group,
        onGroup = vm::selectGroup,
        filter = vm.filter,
        onFilter = { vm.filter = it },
        loading = vm.loading,
        error = vm.error,
        onRefresh = vm::refresh,
        onChannel = { g, c ->
            val source = vm.current() ?: return@LiveContent
            startEpisode(context, PlayRequest.Live(source, vm.groups, g, c))
        },
    )
}

// 直播页的样子（只管显示，截图测试也用它）
@Composable
fun LiveContent(
    sources: List<LiveSource>,
    current: LiveSource?,
    onPick: (String) -> Unit,
    groups: List<LiveGroup>,
    group: Int,
    onGroup: (Int) -> Unit,
    filter: String,
    onFilter: (String) -> Unit,
    loading: Boolean,
    error: String,
    onRefresh: () -> Unit,
    onChannel: (Int, Int) -> Unit,
) {
    Column(Modifier.fillMaxSize()) {
        PageHeader("直播") {
            if (sources.isNotEmpty()) {
                LiveSourcePicker(current?.name, sources, onPick)
                IconButton(onClick = onRefresh) { Icon(Icons.Filled.Refresh, "刷新", tint = MaterialTheme.colorScheme.onSurfaceVariant) }
            }
        }
        if (sources.isEmpty()) {
            Hint("还没有直播源。\n到「我的 → 直播源」里添加直播列表的地址（m3u 或 txt），或者从 TVBox 配置导入", icon = Icons.Filled.LiveTv)
            return
        }
        SearchField(filter, onFilter, onSearch = {}, onClear = { onFilter("") }, placeholder = "搜频道（在这个列表的全部分组里找）")
        val keyword = CmsMatch.titleKey(filter)
        if (keyword.isEmpty() && groups.size > 1) {
            LazyRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                contentPadding = PaddingValues(horizontal = 16.dp),
                modifier = Modifier.padding(bottom = 6.dp),
            ) {
                itemsIndexed(groups) { i, g -> Pill("${g.name} ${g.channels.size}", i == group, { onGroup(i) }) }
            }
        }
        when {
            loading && groups.isEmpty() -> Loading()
            error.isNotEmpty() -> Hint(error, icon = Icons.Filled.LiveTv)
            else -> {
                // 搜频道：全部分组里频道名对得上的，小字写在哪个分组；不搜就是选中的这一组
                val shown = if (keyword.isEmpty()) {
                    groups.getOrNull(group)?.channels.orEmpty().mapIndexed { i, c -> Triple(group, i, c) }
                } else {
                    groups.flatMapIndexed { g, grp ->
                        grp.channels.mapIndexedNotNull { i, c -> if (CmsMatch.titleKey(c.name).contains(keyword)) Triple(g, i, c) else null }
                    }.take(MAX_FILTER_HITS)
                }
                LazyVerticalGrid(
                    columns = GridCells.Adaptive(160.dp),
                    contentPadding = PaddingValues(start = 16.dp, end = 16.dp, top = 6.dp, bottom = 24.dp),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                    modifier = Modifier.fillMaxSize(),
                ) {
                    items(shown, key = { (g, i, _) -> "$g/$i" }) { (g, i, channel) ->
                        val subtitle = if (keyword.isEmpty()) lineText(channel) else groups[g].name
                        ChannelCard(channel, subtitle) { onChannel(g, i) }
                    }
                }
            }
        }
    }
}

private const val MAX_FILTER_HITS = 500

// 频道卡片下面那行小字：几条线路（只有一条就不写）
private fun lineText(channel: LiveChannel) = if (channel.urls.size > 1) "${channel.urls.size} 条线路" else ""

// 频道卡片（直播页、搜索结果里那排直播频道）：左边台标（没有台标时渐变底上写频道名的开头），右边频道名和一行小字
@Composable
fun ChannelCard(channel: LiveChannel, subtitle: String, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Row(
        modifier.fillMaxWidth().clip(MaterialTheme.shapes.medium).background(Brand.Card).clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        val hasLogo = channel.logo.startsWith("http", ignoreCase = true)
        Box(
            Modifier.width(56.dp).height(34.dp).clip(MaterialTheme.shapes.small)
                .then(if (hasLogo) Modifier.background(Brand.Raised) else Modifier.background(Brand.Gradient)),
            contentAlignment = Alignment.Center,
        ) {
            if (hasLogo) {
                AsyncImage(model = channel.logo, contentDescription = null, contentScale = ContentScale.Fit,
                    modifier = Modifier.fillMaxSize().padding(3.dp))
            } else {
                // 只写头两个字的话 CCTV1～CCTV17 全是"CC"：放得下几个写几个
                Text(channel.name, fontSize = 11.sp, fontWeight = FontWeight.Bold, color = Color.White, maxLines = 1,
                    softWrap = false, overflow = TextOverflow.Clip, modifier = Modifier.padding(horizontal = 3.dp))
            }
        }
        Column(Modifier.padding(start = 10.dp)) {
            Text(channel.name, style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.Medium),
                maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (subtitle.isNotEmpty()) {
                Text(subtitle, style = MaterialTheme.typography.bodySmall, color = Brand.Faint, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }
    }
}

// 右上角选直播源：胶囊，有几个时点开下拉
@Composable
private fun LiveSourcePicker(name: String?, sources: List<LiveSource>, onPick: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        Row(
            Modifier.clip(CircleShape).background(Brand.Raised).clickable(enabled = sources.size > 1) { open = true }
                .padding(start = 14.dp, end = if (sources.size > 1) 8.dp else 14.dp, top = 7.dp, bottom = 7.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(name ?: "没有直播源", fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.padding(end = 2.dp))
            if (sources.size > 1) Icon(Icons.Filled.KeyboardArrowDown, null, modifier = Modifier.size(18.dp))
        }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            for (source in sources) {
                DropdownMenuItem(text = { Text(source.name) }, onClick = {
                    open = false
                    onPick(source.id)
                })
            }
        }
    }
}
