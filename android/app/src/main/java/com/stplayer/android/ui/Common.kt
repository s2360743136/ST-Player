package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyGridState
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.grid.rememberLazyGridState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.BlendMode
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil3.compose.AsyncImage
import com.stplayer.android.data.CmsVideo

// 页面大标题：左边标题，右边放按钮（如首页的「选视频源」）
@Composable
fun PageHeader(title: String, modifier: Modifier = Modifier, actions: @Composable RowScope.() -> Unit = {}) {
    Row(
        modifier.fillMaxWidth().heightIn(min = 56.dp).padding(start = 20.dp, end = 12.dp, top = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(title, style = MaterialTheme.typography.headlineSmall, modifier = Modifier.weight(1f))
        actions()
    }
}

// 一张海报卡片：海报（底部压着"更新至第12集"这类标签）+ 片名 + 副标题（搜索结果里写来自哪个源）
@Composable
fun PosterCard(video: CmsVideo, subtitle: String = "", width: Dp? = null, onClick: () -> Unit) {
    val base = if (width != null) Modifier.width(width) else Modifier.fillMaxWidth()
    Column(base.clip(MaterialTheme.shapes.small).clickable(onClick = onClick)) {
        Box(Modifier.fillMaxWidth().aspectRatio(0.7f).clip(MaterialTheme.shapes.small)) {
            Poster(video.pic, Modifier.fillMaxSize(), shape = null)
            if (video.remarks.isNotEmpty()) PosterBadge(video.remarks, Modifier.align(Alignment.BottomStart))
        }
        Text(video.name, style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.Medium),
            maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(start = 2.dp, end = 2.dp, top = 7.dp))
        if (subtitle.isNotEmpty()) {
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(horizontal = 2.dp))
        }
    }
}

// 压在海报底部的小字：底下一层由透明到黑的渐变垫着，浅色海报上也看得清
@Composable
fun PosterBadge(text: String, modifier: Modifier = Modifier) {
    Box(
        modifier.fillMaxWidth()
            .background(Brush.verticalGradient(listOf(Color.Transparent, Color(0xCC000000))))
            .padding(start = 8.dp, end = 8.dp, top = 20.dp, bottom = 6.dp),
    ) {
        Text(text, style = BadgeText, color = Color.White, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

// 海报：只加载 http(s) 地址（相对地址、协议相对地址显示占位），铺满后居中裁剪。
// shape 为 null 时不裁圆角（外面已经裁过）
@Composable
fun Poster(url: String, modifier: Modifier, shape: Shape? = MaterialTheme.shapes.small) {
    val shaped = (if (shape != null) modifier.clip(shape) else modifier).background(Brand.Raised)
    if (url.contains("hdslb.com/")) {
        // B 站的封面是横的（16:10）：裁成竖的只剩中间三分之一，封面上的字都切没了。改成整张放进去、上下居中，
        // 空出来的地方垫一层放大、模糊、压暗的同一张图（和电脑版一样）。模糊要 Android 12 起才有，更早的只压暗
        Box(shaped) {
            AsyncImage(model = url, contentDescription = null, contentScale = ContentScale.Crop,
                colorFilter = ColorFilter.tint(Color(0x99000000), BlendMode.SrcAtop),
                modifier = Modifier.matchParentSize().blur(20.dp))
            AsyncImage(model = url, contentDescription = null, contentScale = ContentScale.Fit, modifier = Modifier.matchParentSize())
        }
    } else if (url.startsWith("http://", true) || url.startsWith("https://", true)) {
        AsyncImage(model = url, contentDescription = null, contentScale = ContentScale.Crop, modifier = shaped)
    } else {
        Box(shaped)
    }
}

// 海报墙：滚到底附近时调用 loadMore（自动翻页）。header 放在最上面占满一整行
@Composable
fun PosterGrid(
    videos: List<CmsVideo>,
    subtitle: (CmsVideo) -> String,
    onClick: (CmsVideo) -> Unit,
    loadMore: () -> Unit,
    footer: String = "",
    state: LazyGridState = rememberLazyGridState(),
    header: (@Composable () -> Unit)? = null,
) {
    val nearEnd by remember {
        derivedStateOf {
            val last = state.layoutInfo.visibleItemsInfo.lastOrNull()?.index ?: 0
            last >= state.layoutInfo.totalItemsCount - 6
        }
    }
    LaunchedEffect(nearEnd, videos.size) { if (nearEnd && videos.isNotEmpty()) loadMore() }
    LazyVerticalGrid(
        columns = GridCells.Adaptive(104.dp),
        state = state,
        contentPadding = PaddingValues(start = 16.dp, end = 16.dp, top = 8.dp, bottom = 24.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
        modifier = Modifier.fillMaxSize(),
    ) {
        if (header != null) item(span = { GridItemSpan(maxLineSpan) }) { header() }
        items(videos, key = { "${it.sourceId}/${it.id}" }) { video ->
            PosterCard(video, subtitle(video)) { onClick(video) }
        }
        if (footer.isNotEmpty()) {
            item(span = { GridItemSpan(maxLineSpan) }) {
                Text(footer, style = MaterialTheme.typography.bodySmall, color = Brand.Faint, textAlign = TextAlign.Center,
                    modifier = Modifier.fillMaxWidth().padding(8.dp))
            }
        }
    }
}

// 一排的标题：左边标题，右边「更多 ›」
@Composable
fun RowHeader(title: String, onMore: (() -> Unit)? = null) {
    Row(Modifier.fillMaxWidth().heightIn(min = 36.dp).padding(start = 16.dp, end = 8.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(title, style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
        if (onMore != null) {
            Row(Modifier.clip(CircleShape).clickable(onClick = onMore).padding(start = 10.dp, end = 4.dp, top = 6.dp, bottom = 6.dp),
                verticalAlignment = Alignment.CenterVertically) {
                Text("更多", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Icon(Icons.AutoMirrored.Filled.KeyboardArrowRight, null, tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.size(18.dp))
            }
        }
    }
}

// 大类标签（首页的「首页 / 电影 / 连续剧」）：选中的字大、白、底下一道渐变短线；没选中的灰
@Composable
fun TextTab(text: String, selected: Boolean, onClick: () -> Unit) {
    Column(
        Modifier.clip(MaterialTheme.shapes.small).clickable(onClick = onClick).padding(horizontal = 10.dp, vertical = 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text,
            fontSize = if (selected) 17.sp else 15.sp,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            color = if (selected) MaterialTheme.colorScheme.onBackground else MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Box(Modifier.padding(top = 4.dp).width(16.dp).height(3.dp).clip(CircleShape)
            .background(if (selected) Brand.Gradient else SolidColor(Color.Transparent)))
    }
}

// 可选的胶囊（小类、线路）：选中的是渐变底白字，没选中的是浅一层的底、灰字
@Composable
fun Pill(text: String, selected: Boolean, onClick: () -> Unit, modifier: Modifier = Modifier) {
    Box(
        modifier.clip(CircleShape)
            .background(if (selected) Brand.Gradient else SolidColor(Brand.Raised))
            .clickable(onClick = onClick)
            .padding(horizontal = 14.dp, vertical = 7.dp),
    ) {
        Text(text, fontSize = 13.sp, fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
            color = if (selected) Color.White else MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1)
    }
}

// 主按钮：渐变胶囊，白字（播放、继续看）
@Composable
fun GradientButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, icon: ImageVector? = null) {
    Row(
        modifier.heightIn(min = 46.dp).clip(CircleShape).background(Brand.Gradient).clickable(onClick = onClick)
            .padding(horizontal = 22.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.Center,
    ) {
        if (icon != null) Icon(icon, null, tint = Color.White, modifier = Modifier.padding(end = 6.dp).size(22.dp))
        Text(text, color = Color.White, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

// 次要按钮：浅一层底色的胶囊（添加、导出、检查更新……）
@Composable
fun SoftButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, icon: ImageVector? = null, enabled: Boolean = true) {
    Row(
        modifier.heightIn(min = 38.dp).clip(CircleShape).background(Brand.Raised)
            .clickable(enabled = enabled, onClick = onClick).alpha(if (enabled) 1f else 0.4f)
            .padding(horizontal = 16.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.Center,
    ) {
        if (icon != null) Icon(icon, null, modifier = Modifier.padding(end = 6.dp).size(18.dp))
        Text(text, style = MaterialTheme.typography.labelLarge, maxLines = 1)
    }
}

// 分组卡片（「我的」页面）：可选的标题行 + 内容
@Composable
fun SectionCard(
    title: String? = null,
    modifier: Modifier = Modifier,
    trailing: (@Composable () -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    Column(modifier.fillMaxWidth().padding(horizontal = 16.dp).clip(MaterialTheme.shapes.large).background(Brand.Card).padding(vertical = 8.dp)) {
        if (title != null) {
            Row(Modifier.fillMaxWidth().heightIn(min = 36.dp).padding(start = 16.dp, end = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(title, style = MaterialTheme.typography.titleSmall, modifier = Modifier.weight(1f))
                trailing?.invoke()
            }
        }
        content()
    }
}

@Composable
fun Loading(modifier: Modifier = Modifier.fillMaxSize()) {
    Box(modifier, contentAlignment = Alignment.Center) {
        CircularProgressIndicator(strokeWidth = 3.dp, modifier = Modifier.size(34.dp))
    }
}

// 空状态、出错提示：上面一个圆底图标（可选），下面灰字
@Composable
fun Hint(text: String, modifier: Modifier = Modifier.fillMaxSize(), icon: ImageVector? = null) {
    Column(modifier.padding(32.dp), verticalArrangement = Arrangement.Center, horizontalAlignment = Alignment.CenterHorizontally) {
        if (icon != null) {
            Box(Modifier.size(72.dp).clip(CircleShape).background(Brand.Card), contentAlignment = Alignment.Center) {
                Icon(icon, null, tint = Brand.Muted, modifier = Modifier.size(32.dp))
            }
            Spacer(Modifier.height(16.dp))
        }
        Text(text, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium, textAlign = TextAlign.Center)
    }
}
