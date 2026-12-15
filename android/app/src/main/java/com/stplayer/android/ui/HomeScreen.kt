package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.outlined.VideoLibrary
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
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
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import com.stplayer.android.App
import com.stplayer.android.data.CmsCategory
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.data.VideoSource
import kotlinx.coroutines.delay

@Composable
fun HomeScreen(openDetail: (CmsVideo) -> Unit, vm: HomeViewModel = viewModel()) {
    val sources by App.instance.sources.sources.collectAsStateWithLifecycle()
    LaunchedEffect(sources) { vm.reload() }
    val top = vm.tops.getOrNull(vm.topIndex)
    HomeContent(
        sourceName = vm.source?.name,
        sources = App.instance.sources.enabled(),
        onPickSource = vm::selectSource,
        showCategories = vm.source != null && (vm.tops.isNotEmpty() || vm.topIndex == HomeViewModel.LATEST),
        tops = vm.tops,
        topIndex = vm.topIndex,
        onTop = vm::selectTop,
        subs = top?.let { vm.children[it.id] }.orEmpty(),
        subId = vm.subId,
        onSub = vm::selectSub,
    ) {
        when {
            vm.source == null -> Hint(vm.message, icon = Icons.Outlined.VideoLibrary)
            vm.topIndex == HomeViewModel.HOME && vm.rows.isEmpty() && !vm.homeLoading -> Hint(vm.message)
            vm.topIndex == HomeViewModel.HOME ->
                if (vm.homeLoading && vm.rows.isEmpty()) Loading() else HomeFeed(vm.rows, onMore = vm::selectTop, openDetail = openDetail)
            vm.videos.isEmpty() && vm.gridLoading -> Loading()
            vm.videos.isEmpty() -> Hint(vm.message)
            else -> PosterGrid(
                videos = vm.videos,
                subtitle = { "" },  // 更新到第几集已经压在海报上了
                onClick = openDetail,
                loadMore = vm::loadMore,
                footer = if (vm.gridLoading) "正在加载…" else vm.message,
            )
        }
    }
}

// 首页的样子（只管显示，数据从参数来，截图测试也用它）：大标题 + 视频源，大类标签，小类胶囊，下面是 body
@Composable
fun HomeContent(
    sourceName: String?,
    sources: List<VideoSource>,
    onPickSource: (String) -> Unit,
    showCategories: Boolean,
    tops: List<CmsCategory>,
    topIndex: Int,
    onTop: (Int) -> Unit,
    subs: List<CmsCategory>,
    subId: String,
    onSub: (String) -> Unit,
    body: @Composable () -> Unit,
) {
    Column(Modifier.fillMaxSize()) {
        PageHeader("影视") { SourcePicker(sourceName, sources, onPickSource) }
        if (showCategories) {
            LazyRow(
                contentPadding = PaddingValues(horizontal = 10.dp),
                verticalAlignment = Alignment.Bottom,
                modifier = Modifier.padding(top = 2.dp),
            ) {
                item { TextTab("首页", topIndex == HomeViewModel.HOME) { onTop(HomeViewModel.HOME) } }
                items(tops.size) { i -> TextTab(tops[i].name, topIndex == i) { onTop(i) } }
            }
            if (subs.isNotEmpty()) {
                LazyRow(
                    contentPadding = PaddingValues(horizontal = 16.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    modifier = Modifier.padding(top = 8.dp, bottom = 4.dp),
                ) {
                    items(subs) { sub -> Pill(sub.name, subId == sub.id, { onSub(sub.id) }) }
                }
            }
        }
        body()
    }
}

// 右上角的视频源：胶囊，点开选别的源（只有一个源时不能点）
@Composable
private fun SourcePicker(name: String?, sources: List<VideoSource>, onPick: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        Row(
            Modifier.clip(CircleShape).background(Brand.Raised).clickable(enabled = sources.size > 1) { open = true }
                .padding(start = 14.dp, end = if (sources.size > 1) 8.dp else 14.dp, top = 7.dp, bottom = 7.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(name ?: "没有视频源", fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis,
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

// 首页：最上面是轮播（最新更新的前 6 部），下面一排一排（最新更新、各大类），每排右边「更多」进那一类的整页
@Composable
fun HomeFeed(rows: List<HomeViewModel.Row>, onMore: (Int) -> Unit, openDetail: (CmsVideo) -> Unit) {
    LazyColumn(contentPadding = PaddingValues(top = 8.dp, bottom = 24.dp), verticalArrangement = Arrangement.spacedBy(22.dp)) {
        val featured = rows.firstOrNull()?.videos.orEmpty().take(HERO_COUNT)
        if (featured.isNotEmpty()) item(key = "hero") { HeroCarousel(featured, openDetail) }
        items(rows, key = { it.title }) { row ->
            Column {
                RowHeader(row.title) { onMore(row.topIndex) }
                LazyRow(
                    contentPadding = PaddingValues(horizontal = 16.dp),
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                    modifier = Modifier.padding(top = 6.dp),
                ) {
                    items(row.videos, key = { it.id }) { video ->
                        PosterCard(video, width = 112.dp) { openDetail(video) }
                    }
                }
            }
        }
    }
}

private const val HERO_COUNT = 6       // 轮播几部
private const val HERO_INTERVAL_MS = 5_000L  // 自动翻到下一张的间隔

// 轮播：一张一张横着滑，两边露出一点前后两张；每 5 秒自动翻一张（手指在拖的时候不翻；预览、截图里不翻）
@Composable
private fun HeroCarousel(videos: List<CmsVideo>, onClick: (CmsVideo) -> Unit) {
    val pager = rememberPagerState { videos.size }
    if (!LocalInspectionMode.current) {
        LaunchedEffect(pager, videos.size) {
            while (true) {
                delay(HERO_INTERVAL_MS)
                if (!pager.isScrollInProgress) pager.animateScrollToPage((pager.currentPage + 1) % videos.size)
            }
        }
    }
    Column {
        HorizontalPager(pager, contentPadding = PaddingValues(horizontal = 16.dp), pageSpacing = 10.dp) { page ->
            HeroCard(videos[page]) { onClick(videos[page]) }
        }
        // 下面的小圆点：当前这张是一道渐变短线
        Row(Modifier.fillMaxWidth().padding(top = 10.dp), horizontalArrangement = Arrangement.Center) {
            repeat(videos.size) { i ->
                val current = i == pager.currentPage
                Box(
                    Modifier.padding(horizontal = 3.dp).width(if (current) 16.dp else 6.dp).height(6.dp).clip(CircleShape)
                        .background(if (current) Brand.Gradient else Brush.linearGradient(listOf(Color(0x40FFFFFF), Color(0x40FFFFFF)))),
                )
            }
        }
    }
}

// 轮播的一张：背景是同一张海报放大、模糊（安卓 12 起才能模糊，更早的系统上是放大的海报压一层深色），
// 左边清楚的海报，右边片名、更新到哪、简介、「立即观看」
@Composable
private fun HeroCard(video: CmsVideo, onClick: () -> Unit) {
    Box(Modifier.fillMaxWidth().height(200.dp).clip(MaterialTheme.shapes.large).clickable(onClick = onClick)) {
        Poster(video.pic, Modifier.fillMaxSize().blur(28.dp), shape = null)
        Box(Modifier.fillMaxSize().background(Brush.horizontalGradient(listOf(Color(0xEB0B0B10), Color(0xB30B0B10), Color(0x660B0B10)))))
        Row(Modifier.fillMaxSize().padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
            Poster(video.pic, Modifier.width(112.dp).aspectRatio(0.7f), shape = MaterialTheme.shapes.medium)
            Column(Modifier.weight(1f).padding(start = 16.dp)) {
                Text(video.name, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                val meta = listOf(video.year, video.area, video.type).filter(String::isNotEmpty).joinToString(" · ")
                Row(Modifier.padding(top = 4.dp)) {
                    if (video.remarks.isNotEmpty()) {
                        Text(video.remarks, fontSize = 12.sp, fontWeight = FontWeight.SemiBold, color = MaterialTheme.colorScheme.primary,
                            maxLines = 1)
                    }
                    if (meta.isNotEmpty()) {
                        Text((if (video.remarks.isNotEmpty()) " · " else "") + meta, fontSize = 12.sp,
                            color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
                if (video.content.isNotEmpty()) {
                    Text(video.content, style = MaterialTheme.typography.bodySmall, color = Color(0xCCFFFFFF), maxLines = 2,
                        overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(top = 8.dp))
                }
                Spacer(Modifier.height(12.dp))
                Row(
                    Modifier.clip(CircleShape).background(Color.White).padding(start = 10.dp, end = 14.dp, top = 6.dp, bottom = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(Icons.Filled.PlayArrow, null, tint = Color.Black, modifier = Modifier.size(18.dp))
                    Text("立即观看", color = Color.Black, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
                }
            }
        }
    }
}
