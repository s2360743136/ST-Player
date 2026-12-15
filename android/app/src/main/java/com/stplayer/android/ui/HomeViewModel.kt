package com.stplayer.android.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.stplayer.android.App
import com.stplayer.android.core.Bili
import com.stplayer.android.core.isVideoCategory
import com.stplayer.android.data.CmsCategory
import com.stplayer.android.data.CmsPage
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.data.VideoSource
import kotlinx.coroutines.Job
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.launch

// 影视首页（和电脑版的影视页一样）：只看"主源"。"首页"是最新更新 + 每个大类一排；点大类进去默认选第一个小类，海报墙翻页
class HomeViewModel : ViewModel() {
    private val app = App.instance

    data class Row(val title: String, val topIndex: Int, val videos: List<CmsVideo>)

    var source by mutableStateOf<VideoSource?>(null)
        private set
    var tops by mutableStateOf<List<CmsCategory>>(emptyList())   // 大类（过滤掉了演员、资讯这类）
        private set
    var children by mutableStateOf<Map<String, List<CmsCategory>>>(emptyMap())
        private set
    var topIndex by mutableStateOf(HOME)  // HOME = 首页，LATEST = 最新更新整页，其余是 tops 的下标
        private set
    var subId by mutableStateOf("")       // 选中的小类（大类没有小类时是大类自己的编号）
        private set
    var rows by mutableStateOf<List<Row>>(emptyList())
        private set
    var homeLoading by mutableStateOf(false)
        private set
    var videos by mutableStateOf<List<CmsVideo>>(emptyList())
        private set
    var gridLoading by mutableStateOf(false)
        private set
    var message by mutableStateOf("")
        private set
    private var page = 0
    private var pageCount = 0
    private var endReached = false
    private var gridJob: Job? = null

    init {
        reload()
    }

    // 视频源列表改过（在"我的"里加了、关了源）：重新来
    fun reload() {
        val primary = app.sources.primary()
        if (primary?.id == source?.id && primary?.url == source?.url && rows.isNotEmpty()) return
        source = primary
        tops = emptyList()
        children = emptyMap()
        topIndex = HOME
        rows = emptyList()
        videos = emptyList()
        message = if (primary == null) "还没有视频源：到「我的 → 视频源」里添加（苹果CMS 接口地址）" else ""
        if (primary != null) loadHome(primary)
    }

    fun selectSource(id: String) {
        app.sources.primaryId = id
        source = null
        reload()
    }

    fun selectTop(index: Int) {
        topIndex = index
        when (index) {
            HOME -> Unit
            LATEST -> startGrid("")
            else -> {
                val top = tops.getOrNull(index) ?: return
                startGrid(children[top.id]?.firstOrNull()?.id ?: top.id)  // 按大类查几乎是空的：默认选第一个小类
            }
        }
    }

    fun selectSub(id: String) = startGrid(id)

    private fun loadHome(source: VideoSource) {
        homeLoading = true
        viewModelScope.launch {
            val categories = app.cms.categories(source).getOrNull().orEmpty().filter { isVideoCategory(it.name) }
            tops = categories.filter { it.parentId.isEmpty() }
            children = categories.filter { it.parentId.isNotEmpty() }.groupBy { it.parentId }
            // 第 1 排最新更新；之后最多 6 个大类，每排并它前 3 个小类的第 1 页
            val plans = listOf(Triple(latestTitle(source), LATEST, listOf<String>())) +
                tops.take(HOME_TOP_ROWS).mapIndexed { i, top ->
                    val subs = children[top.id].orEmpty().take(HOME_SUB_PER_ROW).map { it.id }
                    Triple(top.name, i, subs.ifEmpty { listOf(top.id) })
                }
            val loaded = plans.map { (title, index, ids) ->
                async {
                    val pages: List<CmsPage?> = if (ids.isEmpty()) {
                        listOf(app.cms.latest(source, 1).getOrNull())
                    } else {
                        ids.map { id -> async { app.cms.category(source, id, 1).getOrNull() } }.awaitAll()
                    }
                    // 并在一起：按更新时间从新到旧，同一部只留一次，最多 24 部
                    val merged = pages.filterNotNull().flatMap { it.videos }
                        .sortedByDescending { it.time }
                        .distinctBy { it.id }
                        .take(HOME_ROW_ITEMS)
                    Row(title, index, merged)
                }
            }.awaitAll().filter { it.videos.isNotEmpty() }
            if (this@HomeViewModel.source?.id == source.id) {
                rows = loaded
                homeLoading = false
                if (loaded.isEmpty()) message = "这个视频源没有返回任何影片：检查一下地址，或者在「我的 → 视频源」里测试连接"
            }
        }
    }

    private fun startGrid(id: String) {
        subId = id
        videos = emptyList()
        page = 0
        pageCount = 0
        endReached = false
        message = ""
        gridJob?.cancel()
        gridJob = null
        loadMore()
    }

    // 下一页（海报墙滚到底附近时调用）
    fun loadMore() {
        val source = source ?: return
        if (gridJob?.isActive == true || endReached || topIndex == HOME) return
        val next = page + 1
        gridLoading = true
        gridJob = viewModelScope.launch {
            val result = if (topIndex == LATEST) app.cms.latest(source, next) else app.cms.category(source, subId, next)
            gridLoading = false
            result.onSuccess { p ->
                page = next
                pageCount = p.pageCount
                val known = videos.map { it.id }.toSet()
                videos = videos + p.videos.filter { it.id !in known }
                endReached = p.videos.isEmpty() || (pageCount > 0 && page >= pageCount)
                if (videos.isEmpty()) message = "这个分类里没有影片"
            }.onFailure {
                endReached = true
                message = it.message ?: "加载失败"
            }
        }
    }

    companion object {
        const val HOME = -1
        const val LATEST = -2

        // 首页第一排叫什么：苹果CMS 是「最新更新」；B 站视频源是「B 站热门」（内置分类的）
        // 或「播放最多」（从 TVBox 导入的，第一个分类里播放最多的）。和电脑版 latest_title 一样
        fun latestTitle(source: VideoSource): String = when {
            !Bili.isSource(source.url) -> "最新更新"
            Bili.classListUrl(source.url).isEmpty() -> "B 站热门"
            else -> "播放最多"
        }
        private const val HOME_TOP_ROWS = 6
        private const val HOME_SUB_PER_ROW = 3
        private const val HOME_ROW_ITEMS = 24
    }
}
