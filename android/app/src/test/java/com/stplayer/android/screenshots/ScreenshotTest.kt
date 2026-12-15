package com.stplayer.android.screenshots

import android.app.Application
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ViewList
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.material.icons.filled.AvTimer
import androidx.compose.material.icons.filled.FastForward
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.LiveTv
import androidx.compose.material.icons.filled.Person
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.Speed
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material.icons.outlined.History
import androidx.compose.material.icons.outlined.Home
import androidx.compose.material.icons.outlined.LiveTv
import androidx.compose.material.icons.outlined.Person
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material.icons.outlined.VideoLibrary
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.test.junit4.v2.createComposeRule
import androidx.compose.ui.unit.dp
import com.stplayer.android.core.LiveChannel
import com.stplayer.android.core.LiveGroup
import com.stplayer.android.data.Account
import com.stplayer.android.data.CmsCategory
import com.stplayer.android.data.LiveSource
import com.stplayer.android.data.VideoSource
import com.stplayer.android.data.WatchRecord
import com.stplayer.android.player.ChannelPanel
import com.stplayer.android.player.EpisodeGrid
import com.stplayer.android.player.LiveInfo
import com.stplayer.android.player.GestureBubble
import com.stplayer.android.player.GestureHint
import com.stplayer.android.player.HintPlace
import com.stplayer.android.player.LoadingBubble
import com.stplayer.android.player.PlayInfo
import com.stplayer.android.player.PlayerAction
import com.stplayer.android.player.PlayerPanel
import com.stplayer.android.player.PlayerTopBar
import com.stplayer.android.player.SkipSettings
import com.stplayer.android.ui.AccountCard
import com.stplayer.android.ui.AppBottomBar
import com.stplayer.android.ui.BottomTab
import com.stplayer.android.ui.HistoryList
import com.stplayer.android.ui.Hint
import com.stplayer.android.ui.HomeContent
import com.stplayer.android.ui.HomeFeed
import com.stplayer.android.ui.HomeViewModel
import com.stplayer.android.ui.LiveContent
import com.stplayer.android.ui.LiveHit
import com.stplayer.android.ui.LiveHitsRow
import com.stplayer.android.ui.MineContent
import com.stplayer.android.ui.PageHeader
import com.stplayer.android.ui.PosterGrid
import com.stplayer.android.ui.SearchField
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode

// 界面截图：手机竖屏 393dp × 852dp（2 倍图），播放页全屏的几张是横屏。用普通的 Application：
// 应用自己的 App 启动时要用 AndroidKeyStore，测试环境里没有；截的都是只管显示、数据从参数传进来的部分
@RunWith(RobolectricTestRunner::class)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@Config(sdk = [35], application = Application::class, qualifiers = "w393dp-h852dp-xhdpi")
class ScreenshotTest {
    @get:Rule val rule = createComposeRule()

    private val sources = listOf(
        VideoSource("s1", "如意资源", "https://cj.rytvapi.com/api.php/provide/vod/"),
        VideoSource("s2", "茅台资源", "https://caiji.maotaizy.cc/api.php/provide/vod/?token=abc"),
        VideoSource("s3", "量子资源", "https://cj.lziapi.com/api.php/provide/vod/", enabled = false),
    )
    private val tops = listOf("电影", "连续剧", "综艺", "动漫", "短剧").mapIndexed { i, name -> CmsCategory("t$i", "", name) }
    private val subs = listOf("国产剧", "港台剧", "日韩剧", "欧美剧", "泰剧").mapIndexed { i, name -> CmsCategory("c$i", "t1", name) }
    private val rows = listOf("最新更新" to HomeViewModel.LATEST, "电影" to 0, "连续剧" to 1).mapIndexed { r, (title, index) ->
        HomeViewModel.Row(title, index, (0 until 8).map { Shots.video(r * 10 + it) })
    }

    // 直播：两个直播源，几个分组（有的频道有台标、有的没有，有的两条线路）
    private val liveSources = listOf(
        LiveSource("l1", "综合直播", "http://live.example.com/iptv.m3u"),
        LiveSource("l2", "范明明", "https://live.example.com/fmm.m3u"),
    )
    private val liveGroups = listOf(
        LiveGroup("央视频道", (1..17).map { n ->
            LiveChannel("CCTV$n", if (n % 4 == 0) "" else "https://logo.example/cctv$n.png", List(if (n < 8) 2 else 1) { k -> "http://a$k.example/cctv$n.m3u8" })
        }),
        LiveGroup("卫视频道", listOf("湖南卫视", "浙江卫视", "东方卫视", "江苏卫视", "北京卫视", "广东卫视").map {
            LiveChannel(it, "", listOf("http://b.example/$it.m3u8"))
        }),
        LiveGroup("咪视界", (1..8).map { LiveChannel("咪视界 $it", "", listOf("http://c.example/$it.m3u8")) }),
        LiveGroup("历年春晚", (2015..2024).map { LiveChannel("${it}春晚", "", listOf("http://d.example/$it.mp4")) }),
    )

    // 主界面：页面 + 底部导航（和 MainActivity 一样的五项）
    @Composable
    private fun WithBottomBar(selected: String, content: @Composable () -> Unit) {
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.weight(1f)) { content() }
            AppBottomBar(
                listOf(
                    BottomTab("home", "影视", Icons.Outlined.Home, Icons.Filled.Home),
                    BottomTab("live", "直播", Icons.Outlined.LiveTv, Icons.Filled.LiveTv),
                    BottomTab("search", "搜索", Icons.Outlined.Search, Icons.Filled.Search),
                    BottomTab("history", "历史", Icons.Outlined.History, Icons.Filled.History),
                    BottomTab("mine", "我的", Icons.Outlined.Person, Icons.Filled.Person),
                ),
                selected,
            ) {}
        }
    }

    @Test fun home() = Shots.take(rule, "home") {
        WithBottomBar("home") {
            HomeContent("如意资源", sources, {}, true, tops, HomeViewModel.HOME, {}, emptyList(), "", {}) {
                HomeFeed(rows, onMore = {}, openDetail = {})
            }
        }
    }

    @Test fun homeCategory() = Shots.take(rule, "home_category") {
        WithBottomBar("home") {
            HomeContent("如意资源", sources, {}, true, tops, 1, {}, subs, "c0", {}) {
                PosterGrid((0 until 12).map { Shots.video(it) }, subtitle = { "" }, onClick = {}, loadMore = {}, footer = "正在加载…")
            }
        }
    }

    @Test fun homeNoSource() = Shots.take(rule, "home_empty") {
        WithBottomBar("home") {
            HomeContent(null, emptyList(), {}, false, emptyList(), HomeViewModel.HOME, {}, emptyList(), "", {}) {
                Hint("还没有视频源：到「我的 → 视频源」里添加（苹果CMS 接口地址）", icon = Icons.Outlined.VideoLibrary)
            }
        }
    }

    @Test fun search() = Shots.take(rule, "search") {
        WithBottomBar("search") {
            Column {
                PageHeader("搜索")
                SearchField("繁花", {}, {}, {})
                PosterGrid((0 until 9).map { Shots.video(it) }, subtitle = { if (it.id.last().code % 2 == 0) "如意资源" else "茅台资源" },
                    onClick = {}, loadMore = {}, footer = "共 9 部")
            }
        }
    }

    @Test fun searchEmpty() = Shots.take(rule, "search_empty") {
        WithBottomBar("search") {
            Column {
                PageHeader("搜索")
                SearchField("", {}, {}, {})
                Hint("片名、演员都能搜，会同时搜全部启用的视频源", icon = Icons.Filled.Search)
            }
        }
    }

    @Test fun history() = Shots.take(rule, "history") {
        val records = (0 until 6).map { i ->
            WatchRecord("s${i % 2 + 1}", "v$i", Shots.SAMPLE_NAMES[i], "https://img.example/$i.jpg", 0, i + 2, "第${i + 3}集",
                position = 600.0 + i * 300, duration = 2700.0)
        }
        val groups = records.map { listOf(it) }.toMutableList()
        groups[1] = listOf(records[1], records[1].copy(sourceId = "s1", episodeName = "第2集"))
        WithBottomBar("history") {
            HistoryList(groups, { id -> sources.first { it.id == id }.name }, {}, {}, {})
        }
    }

    @Test fun mine() = Shots.take(rule, "mine") {
        WithBottomBar("mine") {
            MineContent(
                sources = sources,
                version = "0.4.5",
                account = { AccountCard(Account.State("me@example.com", true, true, "abc"), "上次同步：刚刚", {}, {}, {}, {}) },
                onEditSource = {}, onToggleSource = { _, _ -> }, onAdd = {}, onBatch = {}, onExport = {},
                onOpenFile = {}, onOpenLink = {}, onCheckUpdate = {},
                lives = liveSources + LiveSource("l3", "YY轮播", "https://sub.example.com/yylunbo.m3u", enabled = false),
            )
        }
    }

    // 直播页：右上角选直播源，一排分组（带频道数），频道卡片（有台标的、没台标的写名字开头）
    @Test fun live() = Shots.take(rule, "live") {
        WithBottomBar("live") {
            LiveContent(liveSources, liveSources[0], {}, liveGroups, 0, {}, "", {}, false, "", {}) { _, _ -> }
        }
    }

    // 直播页：搜频道（跨分组，小字写在哪个分组）
    @Test fun liveFilter() = Shots.take(rule, "live_filter") {
        WithBottomBar("live") {
            LiveContent(liveSources, liveSources[0], {}, liveGroups, 0, {}, "卫视", {}, false, "", {}) { _, _ -> }
        }
    }

    // 直播页：还没有直播源
    @Test fun liveEmpty() = Shots.take(rule, "live_empty") {
        WithBottomBar("live") {
            LiveContent(emptyList(), null, {}, emptyList(), 0, {}, "", {}, false, "", {}) { _, _ -> }
        }
    }

    // 混合搜索：上面一排对得上的直播频道，下面影片
    @Test fun searchWithLive() = Shots.take(rule, "search_live") {
        val hits = (0 until 4).map { LiveHit(liveSources[0], liveGroups, 0, it) }
        WithBottomBar("search") {
            Column {
                PageHeader("搜索")
                SearchField("CCTV", {}, {}, {})
                PosterGrid((0 until 6).map { Shots.video(it) }, subtitle = { "" }, onClick = {}, loadMore = {}, footer = "共 6 部",
                    header = { LiveHitsRow(hits, 0.dp) {} })
            }
        }
    }

    // 看直播的竖屏：上面小窗，下面频道名、换线路、分组和频道（正在放的高亮）
    @Test fun livePortrait() = Shots.take(rule, "live_portrait") {
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.fillMaxWidth().aspectRatio(16f / 9f)) {
                FakeFrame(Modifier.fillMaxSize())
                PlayerTopBar("CCTV5", onBack = {})
            }
            LiveInfo("综合直播", liveGroups, playingGroup = 0, playingChannel = 4, line = 0, lineCount = 2,
                onChannel = { _, _ -> }, onSwitchLine = {}, modifier = Modifier.weight(1f))
        }
    }

    // 全屏看直播：顶栏的频道、换线路、下一个；右边的频道面板
    @Test
    @Config(qualifiers = "w852dp-h393dp-land-xhdpi")
    fun liveFullscreen() = Shots.take(rule, "live_fullscreen") {
        Box(Modifier.fillMaxSize()) {
            FakeFrame(Modifier.fillMaxSize())
            PlayerTopBar("CCTV5", onBack = {}, clock = "21:35") {
                PlayerAction(Icons.AutoMirrored.Filled.ViewList, "频道") {}
                PlayerAction(Icons.Filled.SwapHoriz, "换线路") {}
                PlayerAction(Icons.Filled.SkipNext, "下一个") {}
            }
            PlayerPanel("频道", {}, side = true, modifier = Modifier.align(Alignment.CenterEnd), width = 340.dp) {
                ChannelPanel(liveGroups, 0, 4) { _, _ -> }
            }
        }
    }

    @Test fun mineLoggedOut() = Shots.take(rule, "mine_logged_out") {
        WithBottomBar("mine") {
            MineContent(
                sources = emptyList(),
                version = "0.4.5",
                account = { AccountCard(Account.State("", false, false, ""), "", {}, {}, {}, {}) },
                onEditSource = {}, onToggleSource = { _, _ -> }, onAdd = {}, onBatch = {}, onExport = {},
                onOpenFile = {}, onOpenLink = {}, onCheckUpdate = {},
            )
        }
    }

    // 假的视频画面：一片傍晚天空似的渐变，看得出提示、顶栏压在画面上的效果
    @Composable
    private fun FakeFrame(modifier: Modifier) {
        Box(modifier.background(Brush.verticalGradient(listOf(Color(0xFF2B4C7E), Color(0xFFE29A6B), Color(0xFF3B2A3F)))))
    }

    // 竖屏播放页：上面 16:9 小窗（露着控制栏的顶栏、长按快放的提示），下面简介和选集
    @Test fun playPortrait() = Shots.take(rule, "play_portrait") {
        val video = Shots.video(0)
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.fillMaxWidth().aspectRatio(16f / 9f)) {
                FakeFrame(Modifier.fillMaxSize())
                PlayerTopBar("繁花似锦 第3集", onBack = {})
                GestureBubble(GestureHint("2.0× 快放中", Icons.Filled.FastForward, place = HintPlace.Top, detail = "上下滑调速"), topInset = 52.dp)
            }
            PlayInfo(video, "如意资源", line = 0, current = 2, onLine = {}, onEpisode = {}, speed = "1.0×", onSpeed = {},
                skipSet = true, onSkip = {}, onSwitchSource = {}, modifier = Modifier.weight(1f))
        }
    }

    // 竖屏播放页：小窗在加载（转圈 + 网速）
    @Test fun playLoading() = Shots.take(rule, "play_loading") {
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.fillMaxWidth().aspectRatio(16f / 9f).background(Color.Black)) { LoadingBubble("1.2 MB/s") }
            PlayInfo(Shots.video(2), "如意资源", line = 0, current = 0, onLine = {}, onEpisode = {}, speed = "1.0×", onSpeed = {},
                skipSet = false, onSkip = {}, onSwitchSource = {}, modifier = Modifier.weight(1f))
        }
    }

    // 竖屏播放页：播放地址还在取（列表里没带地址的）
    @Test fun playPortraitLoading() = Shots.take(rule, "play_portrait_loading") {
        val video = Shots.video(1).copy(lines = emptyList())
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.fillMaxWidth().aspectRatio(16f / 9f).background(Color.Black))
            PlayInfo(video, "茅台资源", line = 0, current = -1, onLine = {}, onEpisode = {}, speed = "1.0×", onSpeed = {},
                skipSet = false, onSkip = {}, onSwitchSource = {}, modifier = Modifier.weight(1f))
        }
    }

    // 全屏：顶栏（渐变底、按钮、手机时间），最上面长按快放的小胶囊
    @Test
    @Config(qualifiers = "w852dp-h393dp-land-xhdpi")
    fun playFullscreen() = Shots.take(rule, "play_fullscreen") {
        Box(Modifier.fillMaxSize()) {
            FakeFrame(Modifier.fillMaxSize())
            PlayerTopBar("繁花似锦 第3集", onBack = {}, clock = "21:35") {
                PlayerAction(Icons.Filled.Speed, "1.0×") {}
                PlayerAction(Icons.Filled.SwapHoriz, "换源") {}
                PlayerAction(Icons.Filled.AvTimer, "片头片尾") {}
                PlayerAction(Icons.AutoMirrored.Filled.ViewList, "选集") {}
                PlayerAction(Icons.Filled.SkipNext, "下一集") {}
            }
            GestureBubble(GestureHint("2.0× 快放中", Icons.Filled.FastForward, place = HintPlace.Top, detail = "上下滑调速"), topInset = 64.dp)
        }
    }

    // 全屏、控制栏藏着：调音量（最上面带进度条）、双击快进（右边）、拖进度（中间）
    @Test
    @Config(qualifiers = "w852dp-h393dp-land-xhdpi")
    fun playHints() = Shots.take(rule, "play_hints") {
        Box(Modifier.fillMaxSize()) {
            FakeFrame(Modifier.fillMaxSize())
            GestureBubble(GestureHint("音量 60%", Icons.AutoMirrored.Filled.VolumeUp, level = 0.6f), topInset = 16.dp)
            GestureBubble(GestureHint("快进 10 秒", Icons.Filled.FastForward, place = HintPlace.End), topInset = 16.dp)
            GestureBubble(GestureHint("12:34 / 45:00", place = HintPlace.Center, detail = "+01:20"), topInset = 16.dp)
        }
    }

    // 全屏的选集面板（右边一栏）
    @Test
    @Config(qualifiers = "w852dp-h393dp-land-xhdpi")
    fun playEpisodes() = Shots.take(rule, "play_episodes") {
        Box(Modifier.fillMaxSize()) {
            FakeFrame(Modifier.fillMaxSize())
            PlayerPanel("选集", {}, side = true, modifier = Modifier.align(Alignment.CenterEnd), width = 300.dp) {
                EpisodeGrid(Shots.video(0).lines[0].episodes, 2) {}
            }
        }
    }

    // 竖屏的片头片尾面板（盖住小窗下面）
    @Test fun playSkipPortrait() = Shots.take(rule, "play_skip") {
        Column(Modifier.fillMaxSize()) {
            FakeFrame(Modifier.fillMaxWidth().aspectRatio(16f / 9f))
            Box(Modifier.weight(1f)) {
                PlayerPanel("跳过片头片尾", {}, side = false) {
                    SkipSettings("繁花似锦", intro = 95.0, outro = 0.0, canSetOutro = true, {}, {}, {}, {})
                }
            }
        }
    }
}
