package com.stplayer.android.player

import android.text.format.DateFormat
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyGridScope
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.itemsIndexed
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.AvTimer
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Speed
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.layout.ContentScale
import coil3.compose.AsyncImage
import com.stplayer.android.core.CmsEpisode
import com.stplayer.android.core.LiveChannel
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.ui.Brand
import com.stplayer.android.ui.Loading
import com.stplayer.android.ui.Pill
import com.stplayer.android.ui.clock
import kotlinx.coroutines.delay
import java.util.Date

// 播放页里只管显示的部分（数据从参数来，截图测试也用它们）；状态和播放器在 PlayerActivity

// ---- 手势提示 ----

// 手势提示：说什么、配什么图标、亮度音量的进度条（0～1）、显示在哪。detail 是旁边一行淡一些的小字
data class GestureHint(
    val text: String,
    val icon: ImageVector? = null,
    val level: Float? = null,
    val place: HintPlace = HintPlace.Top,
    val detail: String = "",
)

// Top：画面最上面一个小胶囊（长按快放、亮度、音量，不挡画面中间）；Center：拖进度时中间显示跳到哪；
// Start / End：双击快退、快进时在点的那一边
enum class HintPlace { Top, Center, Start, End }

// 手势提示的样子：半透明的小胶囊（以前是一大块深黑底，挡画面）。topInset：控制栏的顶栏露着时往下让开
@Composable
fun BoxScope.GestureBubble(hint: GestureHint, topInset: Dp) {
    val bubble = Color(0x66000000)
    if (hint.place == HintPlace.Center) {
        Column(
            Modifier.align(Alignment.Center).clip(RoundedCornerShape(14.dp)).background(bubble).padding(horizontal = 18.dp, vertical = 10.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            if (hint.icon != null) Icon(hint.icon, null, tint = Color.White, modifier = Modifier.size(28.dp))
            Text(hint.text, color = Color.White, fontSize = 18.sp, fontWeight = FontWeight.SemiBold)
            if (hint.detail.isNotEmpty()) Text(hint.detail, color = Color(0xCCFFFFFF), fontSize = 13.sp)
        }
        return
    }
    val (alignment, padding) = when (hint.place) {
        HintPlace.Start -> Alignment.CenterStart to PaddingValues(start = 56.dp)
        HintPlace.End -> Alignment.CenterEnd to PaddingValues(end = 56.dp)
        else -> Alignment.TopCenter to PaddingValues(top = topInset)
    }
    Row(
        Modifier.align(alignment).padding(padding).clip(CircleShape).background(bubble).padding(horizontal = 12.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (hint.icon != null) Icon(hint.icon, null, tint = Color.White, modifier = Modifier.padding(end = 6.dp).size(16.dp))
        Text(hint.text, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Medium)
        if (hint.detail.isNotEmpty()) Text(" · ${hint.detail}", color = Color(0xB3FFFFFF), fontSize = 12.sp)
        if (hint.level != null) {
            Box(Modifier.padding(start = 8.dp).width(72.dp).height(3.dp).clip(CircleShape).background(Color(0x40FFFFFF))) {
                Box(Modifier.fillMaxHeight().fillMaxWidth(hint.level.coerceIn(0f, 1f)).background(Color.White))
            }
        }
    }
}

// 加载中：画面中间一个转圈，下面一行小字（网速"1.2 MB/s"，或者"正在加载"），垫一块半透明的圆角底
@Composable
fun BoxScope.LoadingBubble(text: String) {
    Column(
        Modifier.align(Alignment.Center).clip(RoundedCornerShape(14.dp)).background(Color(0x59000000))
            .padding(horizontal = 18.dp, vertical = 12.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        CircularProgressIndicator(color = Color.White, strokeWidth = 2.5.dp, modifier = Modifier.size(30.dp))
        Text(text, color = Color(0xE6FFFFFF), fontSize = 12.sp, modifier = Modifier.padding(top = 8.dp))
    }
}

// 网速的写法：不到 1 MB/s 写 KB/s（"856 KB/s"），以上写一位小数（"1.2 MB/s"）
fun rateText(bytesPerSecond: Double): String =
    if (bytesPerSecond >= 1024 * 1024) "%.1f MB/s".format(bytesPerSecond / (1024 * 1024)) else "%.0f KB/s".format(bytesPerSecond / 1024)

// ---- 顶栏 ----

// 播放画面上的顶栏：从上往下由黑渐变到透明（不是一整条黑底），左边返回 + 片名，右边按钮；全屏时最右边是手机现在的时间。
// 竖屏小窗里只有返回和片名（按钮都在下面）
@Composable
fun PlayerTopBar(title: String, onBack: () -> Unit, clock: String? = null, actions: @Composable RowScope.() -> Unit = {}) {
    Row(
        Modifier.fillMaxWidth().background(Brush.verticalGradient(listOf(Color(0xB3000000), Color.Transparent)))
            .windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.Horizontal))  // 横屏时让开刘海、挖孔
            .padding(start = 4.dp, end = 12.dp, top = 6.dp, bottom = 22.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "返回", tint = Color.White) }
        Text(title, color = Color.White, fontSize = 16.sp, fontWeight = FontWeight.SemiBold, maxLines = 1,
            overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
        actions()
        if (clock != null) {
            Text(clock, color = Color(0xE6FFFFFF), fontSize = 14.sp, fontWeight = FontWeight.Medium, modifier = Modifier.padding(start = 6.dp))
        }
    }
}

// 顶栏上的按钮：半透明的小胶囊，图标 + 字（只有图标的话"换源"这类不好认）
@Composable
fun PlayerAction(icon: ImageVector, label: String, onClick: () -> Unit) {
    Row(
        Modifier.clip(CircleShape).background(Color(0x26FFFFFF)).clickable(onClick = onClick).padding(horizontal = 10.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(icon, null, tint = Color.White, modifier = Modifier.size(17.dp))
        Text(label, color = Color.White, fontSize = 13.sp, modifier = Modifier.padding(start = 4.dp))
    }
}

// 手机现在的时间（"21:35"，按系统设置用 24 小时制或 12 小时制），每 10 秒看一次；预览、截图里不刷新
@Composable
fun rememberClockText(): String {
    val context = LocalContext.current
    fun now(): String = DateFormat.format(if (DateFormat.is24HourFormat(context)) "HH:mm" else "h:mm", Date()).toString()
    var text by remember { mutableStateOf(now()) }
    if (!LocalInspectionMode.current) {
        LaunchedEffect(Unit) {
            while (true) {
                delay(10_000)
                text = now()
            }
        }
    }
    return text
}

// ---- 面板 ----

// 面板（选集、换源、片头片尾）的外框：全屏时是右边一栏（左边圆角、半透明深底），竖屏时盖住小窗下面那一片。
// 接住落在面板上的所有触摸：不然没点到按钮的触摸会漏到下面的画面、顶栏上（以前点面板右上角点到了「下一集」）
@Composable
fun PlayerPanel(
    title: String,
    onClose: () -> Unit,
    side: Boolean,
    modifier: Modifier = Modifier,
    width: Dp = 320.dp,
    content: @Composable ColumnScope.() -> Unit,
) {
    val frame = if (side) {
        modifier.fillMaxHeight().width(width).clip(RoundedCornerShape(topStart = 20.dp, bottomStart = 20.dp)).background(Color(0xF014141B))
    } else {
        modifier.fillMaxSize().clip(RoundedCornerShape(topStart = 20.dp, topEnd = 20.dp)).background(Brand.Card)
    }
    Column(
        frame.clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {}
            .windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.End))  // 横屏时让开右边的挖孔
            .padding(bottom = 8.dp),
    ) {
        Row(Modifier.fillMaxWidth().padding(start = 18.dp, end = 4.dp, top = 6.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(title, color = Color.White, style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
            IconButton(onClick = onClose) { Icon(Icons.Filled.Close, "关闭", tint = Color(0xCCFFFFFF)) }
        }
        content()
    }
}

// 一集的格子：正在放的那集是渐变底、白色粗字；其余是浅一层的底
@Composable
fun EpisodeTile(name: String, current: Boolean, onClick: () -> Unit) {
    Box(
        Modifier.fillMaxWidth().clip(MaterialTheme.shapes.small)
            .background(if (current) Brand.Gradient else SolidColor(Brand.Raised))
            .clickable(onClick = onClick).padding(horizontal = 6.dp, vertical = 11.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(name, fontSize = 13.sp, fontWeight = if (current) FontWeight.Bold else FontWeight.Normal,
            color = if (current) Color.White else Color(0xFFE4E4EA), maxLines = 1, overflow = TextOverflow.Ellipsis,
            textAlign = TextAlign.Center)
    }
}

fun LazyGridScope.episodeTiles(episodes: List<CmsEpisode>, current: Int, onPick: (Int) -> Unit) {
    itemsIndexed(episodes) { index, episode -> EpisodeTile(episode.name, index == current) { onPick(index) } }
}

// 全屏时右边的选集面板里的格子
@Composable
fun EpisodeGrid(episodes: List<CmsEpisode>, current: Int, onPick: (Int) -> Unit) {
    LazyVerticalGrid(
        columns = GridCells.Adaptive(76.dp),
        contentPadding = PaddingValues(horizontal = 14.dp, vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) { episodeTiles(episodes, current, onPick) }
}

// 跳过片头片尾的设置：片头、片尾各一行，现在设的是多少 +「设为当前位置」「清除」
@Composable
fun SkipSettings(
    name: String,
    intro: Double,
    outro: Double,
    canSetOutro: Boolean,
    onSetIntro: () -> Unit,
    onClearIntro: () -> Unit,
    onSetOutro: () -> Unit,
    onClearOutro: () -> Unit,
) {
    Column(Modifier.padding(horizontal = 18.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
        Text("「$name」所有视频源、所有集都按这里跳，只存在这台手机上；没设就从头放、放到最后。",
            color = Brand.Muted, style = MaterialTheme.typography.bodySmall)
        SkipRow("片头", if (intro > 0) "${clock(intro)} · 每集从这里开始放" else "不跳", "设为当前位置", onSetIntro,
            onClear = if (intro > 0) onClearIntro else null)
        SkipRow("片尾", if (outro > 0) "最后 ${clock(outro)} · 到这里放下一集" else "不跳", "从当前位置起算",
            onSet = if (canSetOutro) onSetOutro else null, onClear = if (outro > 0) onClearOutro else null)
    }
}

@Composable
private fun SkipRow(label: String, value: String, setText: String, onSet: (() -> Unit)?, onClear: (() -> Unit)?) {
    Column(Modifier.fillMaxWidth().clip(MaterialTheme.shapes.medium).background(Brand.Raised).padding(14.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(label, color = Color.White, fontWeight = FontWeight.SemiBold, modifier = Modifier.padding(end = 10.dp))
            Text(value, color = Brand.Muted, fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        Row(Modifier.padding(top = 10.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (onSet != null) SmallButton(setText, primary = true, onClick = onSet)
            if (onClear != null) SmallButton("清除", primary = false, onClick = onClear)
        }
    }
}

@Composable
private fun SmallButton(text: String, primary: Boolean, onClick: () -> Unit) {
    Box(
        Modifier.clip(CircleShape).background(if (primary) Brand.Gradient else SolidColor(Color(0x1FFFFFFF)))
            .clickable(onClick = onClick).padding(horizontal = 14.dp, vertical = 7.dp),
    ) { Text(text, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Medium) }
}

// ---- 竖屏：小窗下面的简介和选集 ----

// 竖屏时小窗下面的内容：片名、更新到哪、来自哪个源；换源 / 片头片尾 / 倍速；简介（点开看全部）；线路；选集。
// lines 为空表示播放地址还在取（搜索结果没带的要再取一次详情），选集的地方转圈
@Composable
fun PlayInfo(
    video: CmsVideo,
    sourceName: String,
    line: Int,
    current: Int,
    onLine: (Int) -> Unit,
    onEpisode: (Int) -> Unit,
    speed: String,
    onSpeed: () -> Unit,
    skipSet: Boolean,
    onSkip: () -> Unit,
    onSwitchSource: () -> Unit,
    modifier: Modifier = Modifier,
    bottomInset: Dp = 0.dp,
    speedMenu: @Composable () -> Unit = {},
    error: String = "",
) {
    var expanded by remember(video.id) { mutableStateOf(false) }
    val episodes = video.lines.getOrNull(line)?.episodes.orEmpty()
    val full = { span: Int -> GridItemSpan(span) }
    LazyVerticalGrid(
        columns = GridCells.Adaptive(76.dp),
        contentPadding = PaddingValues(start = 16.dp, end = 16.dp, top = 16.dp, bottom = 24.dp + bottomInset),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
        modifier = modifier,
    ) {
        item(span = { full(maxLineSpan) }) {
            Column {
                Text(video.name, style = MaterialTheme.typography.titleLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
                val meta = listOf(video.year, video.area, video.type).filter(String::isNotEmpty).joinToString(" · ")
                Row(Modifier.padding(top = 6.dp)) {
                    if (video.remarks.isNotEmpty()) {
                        Text(video.remarks, fontSize = 13.sp, fontWeight = FontWeight.SemiBold, color = MaterialTheme.colorScheme.primary)
                    }
                    Text(listOf(if (video.remarks.isNotEmpty()) "" else null, meta.ifEmpty { null }, "来自 $sourceName")
                        .filterNotNull().joinToString(" · "), fontSize = 13.sp, color = Brand.Muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
        }
        item(span = { full(maxLineSpan) }) {
            Row(Modifier.padding(top = 6.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                InfoAction(Icons.Filled.SwapHoriz, "换源", onClick = onSwitchSource)
                InfoAction(Icons.Filled.AvTimer, if (skipSet) "片头片尾 · 已设" else "片头片尾", onClick = onSkip)
                Box {
                    InfoAction(Icons.Filled.Speed, "倍速 $speed", onClick = onSpeed)
                    speedMenu()
                }
            }
        }
        if (video.content.isNotEmpty()) {
            item(span = { full(maxLineSpan) }) {
                Column(Modifier.padding(top = 4.dp).clip(MaterialTheme.shapes.medium).clickable { expanded = !expanded }) {
                    Text(video.content, style = MaterialTheme.typography.bodyMedium, color = Color(0xFFC9C9D2),
                        maxLines = if (expanded) Int.MAX_VALUE else 3, overflow = TextOverflow.Ellipsis)
                    Text(if (expanded) "收起" else "展开简介", fontSize = 13.sp, color = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.padding(top = 4.dp))
                }
            }
        }
        val people = listOfNotNull(
            video.director.takeIf(String::isNotEmpty)?.let { "导演 $it" },
            video.actor.takeIf(String::isNotEmpty)?.let { "主演 $it" },
        )
        if (people.isNotEmpty()) {
            item(span = { full(maxLineSpan) }) {
                Text(people.joinToString("　"), fontSize = 12.sp, color = Brand.Faint, maxLines = 2, overflow = TextOverflow.Ellipsis)
            }
        }
        if (video.lines.size > 1) {
            item(span = { full(maxLineSpan) }) {
                LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.padding(top = 8.dp)) {
                    itemsIndexed(video.lines) { i, l -> Pill(l.name, i == line, { onLine(i) }) }
                }
            }
        }
        item(span = { full(maxLineSpan) }) {
            Row(Modifier.padding(top = 12.dp, bottom = 2.dp), verticalAlignment = Alignment.Bottom) {
                Text("选集", style = MaterialTheme.typography.titleMedium)
                if (episodes.isNotEmpty()) {
                    Text("共 ${episodes.size} 集" + (episodes.getOrNull(current)?.let { " · 正在看 ${it.name}" } ?: ""),
                        fontSize = 12.sp, color = Brand.Muted, modifier = Modifier.padding(start = 8.dp, bottom = 2.dp))
                }
            }
        }
        when {
            error.isNotEmpty() -> item(span = { full(maxLineSpan) }) {
                Text(error, color = MaterialTheme.colorScheme.error, fontSize = 13.sp, modifier = Modifier.padding(vertical = 16.dp))
            }
            video.lines.isEmpty() -> item(span = { full(maxLineSpan) }) { Loading(Modifier.fillMaxWidth().heightIn(min = 120.dp)) }
            else -> episodeTiles(episodes, current, onEpisode)
        }
        item(span = { full(maxLineSpan) }) { Spacer(Modifier.height(8.dp)) }
    }
}

// ---- 直播 ----

// 看直播时小窗下面：频道名、哪个分组和直播源、第几条线路，「换线路」，再下面一排分组（胶囊）和这一组的频道。
// 分组只是在这里切着看（点了频道才换台）；一开始停在正在放的那个分组
@Composable
fun LiveInfo(
    sourceName: String,
    groups: List<LiveGroup>,
    playingGroup: Int,
    playingChannel: Int,
    line: Int,
    lineCount: Int,
    onChannel: (Int, Int) -> Unit,
    onSwitchLine: () -> Unit,
    modifier: Modifier = Modifier,
    bottomInset: Dp = 0.dp,
) {
    var shownGroup by remember(groups, playingGroup) { mutableStateOf(playingGroup) }
    val channel = groups.getOrNull(playingGroup)?.channels?.getOrNull(playingChannel)
    val full = { span: Int -> GridItemSpan(span) }
    LazyVerticalGrid(
        columns = GridCells.Adaptive(150.dp),
        contentPadding = PaddingValues(start = 16.dp, end = 16.dp, top = 16.dp, bottom = 24.dp + bottomInset),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
        modifier = modifier,
    ) {
        item(span = { full(maxLineSpan) }) {
            Column {
                Text(channel?.name.orEmpty(), style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                val meta = listOfNotNull(
                    "直播",
                    groups.getOrNull(playingGroup)?.name,
                    "来自 $sourceName",
                    if (lineCount > 1) "第 ${line + 1} / $lineCount 条线路" else null,
                ).joinToString(" · ")
                Text(meta, fontSize = 13.sp, color = Brand.Muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.padding(top = 6.dp))
            }
        }
        if (lineCount > 1) {
            item(span = { full(maxLineSpan) }) {
                Row(Modifier.padding(top = 6.dp)) { InfoAction(Icons.Filled.SwapHoriz, "换线路", onClick = onSwitchLine) }
            }
        }
        if (groups.size > 1) {
            item(span = { full(maxLineSpan) }) {
                LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.padding(top = 8.dp)) {
                    itemsIndexed(groups) { i, group -> Pill(group.name, i == shownGroup, { shownGroup = i }) }
                }
            }
        }
        val channels = groups.getOrNull(shownGroup)?.channels.orEmpty()
        val logos = channels.any(::hasLogo)
        itemsIndexed(channels) { i, item ->
            ChannelTile(item, shownGroup == playingGroup && i == playingChannel, logos) { onChannel(shownGroup, i) }
        }
        item(span = { full(maxLineSpan) }) { Spacer(Modifier.height(8.dp)) }
    }
}

// 全屏时右边的「频道」面板：上面一排分组，下面这一组的频道
@Composable
fun ChannelPanel(groups: List<LiveGroup>, playingGroup: Int, playingChannel: Int, onChannel: (Int, Int) -> Unit) {
    var shownGroup by remember(groups, playingGroup) { mutableStateOf(playingGroup) }
    if (groups.size > 1) {
        LazyRow(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            contentPadding = PaddingValues(horizontal = 14.dp),
            modifier = Modifier.padding(bottom = 8.dp),
        ) {
            itemsIndexed(groups) { i, group -> Pill(group.name, i == shownGroup, { shownGroup = i }) }
        }
    }
    LazyVerticalGrid(
        columns = GridCells.Adaptive(130.dp),
        contentPadding = PaddingValues(horizontal = 14.dp, vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        val channels = groups.getOrNull(shownGroup)?.channels.orEmpty()
        val logos = channels.any(::hasLogo)
        itemsIndexed(channels) { i, item ->
            ChannelTile(item, shownGroup == playingGroup && i == playingChannel, logos) { onChannel(shownGroup, i) }
        }
    }
}

private fun hasLogo(channel: LiveChannel) = channel.logo.startsWith("http", ignoreCase = true)

// 一个频道的格子：左边小台标，右边频道名；正在放的是渐变底、白色粗字。
// logoSpace：这一组里有台标的频道（有的有、有的没有时，没有的也空出那块地方，频道名才对得齐）
@Composable
fun ChannelTile(channel: LiveChannel, current: Boolean, logoSpace: Boolean, onClick: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().clip(MaterialTheme.shapes.small)
            .background(if (current) Brand.Gradient else SolidColor(Brand.Raised))
            .clickable(onClick = onClick).padding(horizontal = 8.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (hasLogo(channel)) {
            AsyncImage(model = channel.logo, contentDescription = null, contentScale = ContentScale.Fit,
                modifier = Modifier.padding(end = 8.dp).width(36.dp).height(22.dp))
        } else if (logoSpace) {
            Spacer(Modifier.padding(end = 8.dp).width(36.dp).height(22.dp))
        }
        Text(channel.name, fontSize = 13.sp, fontWeight = if (current) FontWeight.Bold else FontWeight.Normal,
            color = if (current) Color.White else Color(0xFFE4E4EA), maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

// 小窗下面的按钮：浅底胶囊，图标 + 字
@Composable
private fun InfoAction(icon: ImageVector, label: String, onClick: () -> Unit) {
    Row(
        Modifier.clip(CircleShape).background(Brand.Raised).clickable(onClick = onClick).padding(horizontal = 12.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(icon, null, tint = Color(0xFFE4E4EA), modifier = Modifier.size(17.dp))
        Text(label, fontSize = 13.sp, color = Color(0xFFE4E4EA), modifier = Modifier.padding(start = 5.dp), maxLines = 1)
    }
}
