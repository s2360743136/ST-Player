package com.stplayer.android.player

import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.media.AudioManager
import android.net.Uri
import android.net.TrafficStats
import android.os.Bundle
import android.os.Process
import android.os.SystemClock
import android.provider.Settings
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.OrientationEventListener
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ViewList
import androidx.compose.material.icons.automirrored.filled.VolumeOff
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.material.icons.filled.AvTimer
import androidx.compose.material.icons.filled.FastForward
import androidx.compose.material.icons.filled.FastRewind
import androidx.compose.material.icons.filled.LightMode
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.Speed
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.lifecycleScope
import androidx.media3.common.AudioAttributes
import androidx.media3.common.C
import androidx.media3.common.MediaItem
import androidx.media3.common.MimeTypes
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.DefaultDataSource
import androidx.media3.datasource.ResolvingDataSource
import androidx.media3.datasource.okhttp.OkHttpDataSource
import androidx.media3.exoplayer.DefaultLoadControl
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.hls.HlsMediaSource
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory
import androidx.media3.exoplayer.source.ProgressiveMediaSource
import androidx.media3.ui.DefaultTimeBar
import androidx.media3.ui.PlayerView
import com.stplayer.android.App
import com.stplayer.android.core.Bili
import com.stplayer.android.core.PlayUrls
import com.stplayer.android.data.EpisodeSkip
import com.stplayer.android.data.WatchRecord
import com.stplayer.android.ui.AppTheme
import com.stplayer.android.ui.Brand
import com.stplayer.android.ui.SoftButton
import com.stplayer.android.ui.clock
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlin.math.abs
import kotlin.math.roundToInt

// 播放页，Media3 播放。视频源里的剧集：竖屏时上面是 16:9 的小窗，下面是简介、选集、换源；点控制栏右下角的全屏按钮
// 或者把手机横过来就全屏（横屏铺满，顶栏有换源、选集和手机现在的时间）。本机文件、网络链接没有简介选集，直接全屏。
// 剧集会记观看进度（每 10 秒、暂停、退出、放完），放完自动接下一集
@androidx.annotation.OptIn(UnstableApi::class)
class PlayerActivity : ComponentActivity() {
    private lateinit var player: ExoPlayer
    private var request by mutableStateOf<PlayRequest?>(null)
    private var loadingVideo by mutableStateOf<PlayRequest.Episode?>(null)  // 播放地址还在取的那部（列表里没带地址的）：先显示简介
    private var loadError by mutableStateOf("")
    private var fullscreen by mutableStateOf(false)             // 横屏铺满（竖屏是上面的小窗）
    private var waitingForDevice = false                        // 按钮切了横竖屏、方向锁着，等手机真转到那个方向再放开（见 setFullscreen）
    private var orientationListener: OrientationEventListener? = null
    private var episodeIndex by mutableIntStateOf(0)
    private var title by mutableStateOf("")
    private var error by mutableStateOf<String?>(null)
    private var controlsVisible by mutableStateOf(true)
    private var showEpisodes by mutableStateOf(false)           // 全屏时右边的选集面板（竖屏时选集就在小窗下面）
    private var showSources by mutableStateOf(false)            // 换源面板
    private var showSkip by mutableStateOf(false)               // 跳过片头片尾面板
    private var skip by mutableStateOf(EpisodeSkip())           // 正在看的这部剧的跳过片头片尾（换集时读一次，改了马上更新）
    private var skippedIntro: String? = null                    // 这一集是跳过片头开始的：开播时提示一下
    private var outroSkipped = false                            // 这一集已经因为片尾放了下一集（别再跳一次）
    private var lastPositionMs = 0L                             // 上次看的播放位置：判断是不是正常往前放过了片尾那条线
    private var playerView: PlayerView? = null                  // 单击手势要显示/隐藏它的控制栏
    private var gestureHint by mutableStateOf<GestureHint?>(null)  // 手势的提示（滑动调进度、长按快放、双击快进……）
    private var hintJob: Job? = null
    private var normalSpeed by mutableFloatStateOf(1f)          // 平时的播放倍速（「倍速」选的）；长按快放松手后回到它
    private var showSpeedMenu by mutableStateOf(false)
    private var longPressSpeed = DEFAULT_LONG_PRESS_SPEED       // 长按快放的倍率：按住上下滑能调，调好的记住（见 TouchGestures）
    private var switchTarget by mutableStateOf<SwitchTarget?>(null)  // 换源要找的那一集（打开面板时记下）
    private var notice by mutableStateOf<String?>(null)  // "已跳过 N 处插播广告"，显示几秒
    private var progressJob: Job? = null
    private var noticeJob: Job? = null
    private var session: HlsSession? = null      // 这一集的去广告 + 预下载（m3u8 剧集才有）
    private var noticeShown = false              // 这一集的提示显示过了
    private var retriedPlain = false             // 去广告后打不开，已经按原地址重试过了
    private var retriedBili = false              // B 站的一集出错后，已经换了新地址重试过了（放起来以后清掉）
    // B 站的一集：播放器要打开时才把 "bilibili://…" 换成真正的视频地址（见 BiliResolver）
    private val biliResolver by lazy { BiliResolver(App.instance.cms.bili) }
    private var buffering by mutableStateOf(false)        // 正在加载（缓冲）：画面中间转圈、显示网速
    private var loadSpeed by mutableStateOf<String?>(null)  // 现在的下载速度（"1.2 MB/s"）；手机不支持统计流量时为空

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val first = requestFrom(intent)
        if (first == null) {
            finish()  // 进程被系统回收后重建：内存里要播的东西没了，回到上一页
            return
        }
        // 画到状态栏、导航栏下面（自己留边），两条栏透明、白色图标：竖屏时状态栏后面是小窗上面那条黑边
        enableEdgeToEdge(SystemBarStyle.dark(android.graphics.Color.TRANSPARENT), SystemBarStyle.dark(android.graphics.Color.TRANSPARENT))
        longPressSpeed = getSharedPreferences(PREFS, MODE_PRIVATE).getFloat(KEY_LONG_PRESS_SPEED, DEFAULT_LONG_PRESS_SPEED)

        val app = App.instance
        // 网络走应用共用的 OkHttp（跟随系统代理、同一个 User-Agent）；本机文件、content:// 由 DefaultDataSource 处理
        val dataSource = DefaultDataSource.Factory(this, OkHttpDataSource.Factory(app.http))
        player = ExoPlayer.Builder(this)
            .setMediaSourceFactory(DefaultMediaSourceFactory(dataSource))
            // 缓冲和电脑版一样：往前最多缓存 10 分钟，码率高的攒到 128 MB 为止（采集站的片子多在 0.5～2 Mbps，10 分钟是 40～150 MB）。
            // 最少、最多都设成 10 分钟：一直补满。Media3 默认为了省电是一阵一阵下的（攒满以后等缓存用到只剩最少那么多才接着下），
            // 进度条上的缓存会忽长忽短。刚打开、刚跳转时攒够 1 秒就播，播放中卡住的要攒够 3 秒再继续（免得放一秒卡一下）
            .setLoadControl(
                DefaultLoadControl.Builder()
                    .setBufferDurationsMs(600_000, 600_000, 1_000, 3_000)
                    .setTargetBufferBytes(128 shl 20)
                    .build(),
            )
            .setAudioAttributes(AudioAttributes.Builder().setUsage(C.USAGE_MEDIA).setContentType(C.AUDIO_CONTENT_TYPE_MOVIE).build(), true)
            .setHandleAudioBecomingNoisy(true)  // 拔耳机自动暂停
            .build()
        player.addListener(object : Player.Listener {
            override fun onPlaybackStateChanged(state: Int) {
                buffering = state == Player.STATE_BUFFERING
                if (state == Player.STATE_ENDED) onEnded()
                if (state == Player.STATE_READY) retriedBili = false  // 重试成功放起来了：再过两小时地址又过期时还能再换
                if (state == Player.STATE_READY && !noticeShown) {
                    noticeShown = true
                    listOfNotNull(skippedIntro, session?.notice).joinToString("，").ifEmpty { null }?.let(::showNotice)
                }
            }

            override fun onPlayerError(e: PlaybackException) {
                (request as? PlayRequest.Live)?.let { live ->
                    if (e.errorCode == PlaybackException.ERROR_CODE_BEHIND_LIVE_WINDOW) {
                        // 卡太久、落到直播窗口后面去了：跳回最新的地方接着放
                        player.seekToDefaultPosition()
                        player.prepare()
                        return
                    }
                    // 直播源里的地址常有失效的：还有别的线路就自动换下一条，都试过了才报错
                    if (live.line + 1 < live.lineCount) {
                        showNotice("第 ${live.line + 1} 条线路打不开，换第 ${live.line + 2} / ${live.lineCount} 条")
                        playLive(live.copy(line = live.line + 1))
                        return
                    }
                    error = "这个频道打不开${if (live.lineCount > 1) "（${live.lineCount} 条线路都试过了）" else ""}：${e.errorCodeName}\n" +
                        "直播源里的地址常有失效的，换个频道试试"
                    return
                }
                val r = request as? PlayRequest.Episode
                val episodeUrl = r?.video?.lines?.getOrNull(r.line)?.episodes?.getOrNull(episodeIndex)?.url
                if (episodeUrl != null && Bili.isEpisodeUrl(episodeUrl) && !retriedBili) {
                    // B 站的一集出错：多半是地址过期了（两小时）、被 CDN 拒了。换个新地址，从现在的位置再试一次
                    retriedBili = true
                    biliResolver.forget(episodeUrl)
                    player.setMediaSource(biliSource(episodeUrl), player.currentPosition)
                    player.prepare()
                    player.play()
                    return
                }
                // 去掉广告的列表打不开（比如那一刻 CDN 给某个分片回了网页）：不去广告、按原地址再试一次（和电脑版一样）
                if (r != null && session != null && !retriedPlain) {
                    retriedPlain = true
                    val at = player.currentPosition
                    session?.close()
                    session = null
                    val url = r.video.lines[r.line].episodes[episodeIndex].url
                    player.setMediaItem(mediaItem(url), at)
                    player.prepare()
                    player.play()
                    return
                }
                error = "播放失败：${e.errorCodeName}${e.cause?.message?.let { "（$it）" } ?: ""}"
            }

            override fun onIsPlayingChanged(isPlaying: Boolean) {
                if (!isPlaying) saveProgress(soon = player.playbackState == Player.STATE_READY)  // 暂停、缓冲、出错时都记一次；暂停的话快点同步
            }
        })

        // 手机转到按钮要的方向了：放开方向锁，之后横过来、竖回去自动进出全屏（见 setFullscreen）
        orientationListener = object : OrientationEventListener(this) {
            override fun onOrientationChanged(degrees: Int) {
                if (!waitingForDevice || degrees == ORIENTATION_UNKNOWN) return
                val wantLandscape = requestedOrientation == ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                val atLandscape = degrees in 60..120 || degrees in 240..300
                val atPortrait = degrees <= 20 || degrees >= 340
                if (if (wantLandscape) atLandscape else atPortrait) {
                    waitingForDevice = false
                    // 系统关了自动旋转就一直锁着（放开的话会被转回系统锁定的竖屏，刚全屏就退出了）
                    val autoRotate = Settings.System.getInt(contentResolver, Settings.System.ACCELEROMETER_ROTATION, 0) == 1
                    if (autoRotate) requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_USER
                }
            }
        }

        open(first)
        startProgressLoop()
        startOutroWatch()
        startSpeedWatch()

        setContent {
            AppTheme { PlayerScreen() }
        }
        updateFullscreen()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        // 播放页开着时又从别处打开一个：换成新的
        val next = requestFrom(intent) ?: return
        saveProgress()
        open(next)
    }

    override fun onResume() {
        super.onResume()
        orientationListener?.takeIf { it.canDetectOrientation() }?.enable()
    }

    override fun onPause() {
        super.onPause()
        orientationListener?.disable()  // 不在前台不用一直读重力感应
    }

    override fun onStop() {
        super.onStop()
        if (::player.isInitialized) {
            player.pause()
            saveProgress(soon = true)
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        progressJob?.cancel()
        if (::player.isInitialized) player.release()
        session?.close()  // 预下载的线程、内存一起放掉
    }

    // 转屏不重建页面（清单里 configChanges），在这里按新的方向摆界面
    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        updateFullscreen()
    }

    private fun requestFrom(intent: Intent): PlayRequest? {
        val data: Uri? = intent.data
        if (intent.action == Intent.ACTION_VIEW && data != null) {
            return PlayRequest.Link(data.toString(), data.lastPathSegment ?: data.toString())
        }
        return PlayQueue.pending.also { PlayQueue.pending = null }
    }

    // 打开要播的东西。剧集：竖屏小窗（之前是全屏放链接的话转回竖屏）；列表里没带播放地址的先取一次详情。链接：直接全屏
    private fun open(next: PlayRequest) {
        val previous = request
        closePanels()
        error = null
        when (next) {
            is PlayRequest.Episode -> {
                if (previous == null || previous is PlayRequest.Link) setFullscreen(false, next)
                if (next.video.lines.isEmpty()) {
                    loadAndPlay(next)
                } else {
                    loadingVideo = null
                    request = next
                    play(next.episode, next.startSeconds)
                }
            }
            is PlayRequest.Link -> {
                loadingVideo = null
                request = next
                title = next.title
                session?.close()
                session = null
                player.setMediaItem(mediaItem(next.uri))
                player.prepare()
                player.play()
                setFullscreen(true, next)
            }
            is PlayRequest.Live -> {
                // 直播和剧集一样竖屏小窗起步（下面是分组和频道），横过来或点全屏铺满
                if (previous == null || previous is PlayRequest.Link) setFullscreen(false, next)
                loadingVideo = null
                playLive(next)
            }
        }
        updateFullscreen()
    }

    // 放直播的一个频道（换台、换线路也走这里）：不去广告、不预下载（直播的列表一直在变），不记进度
    private fun playLive(next: PlayRequest.Live) {
        val url = next.url ?: return
        request = next
        title = next.current?.name.orEmpty()
        error = null
        session?.close()
        session = null
        noticeShown = false
        skippedIntro = null
        player.setMediaItem(mediaItem(url))
        player.prepare()
        player.play()
    }

    // 换台：频道面板、小窗下面的频道里点了一个（正在放的不动）
    private fun pickChannel(group: Int, channel: Int) {
        showEpisodes = false
        val r = request as? PlayRequest.Live ?: return
        if (group == r.group && channel == r.channel && error == null) return
        playLive(r.copy(group = group, channel = channel, line = 0))
    }

    // 「换线路」：这个频道有几条线路时换下一条（卡、花屏时手动换；打不开会自动换）
    private fun switchLiveLine() {
        val r = request as? PlayRequest.Live ?: return
        if (r.lineCount <= 1) return
        val next = r.copy(line = (r.line + 1) % r.lineCount)
        showNotice("换到第 ${next.line + 1} / ${next.lineCount} 条线路")
        playLive(next)
    }

    // 列表、搜索结果里没带播放地址的：先显示简介（转圈），取一次详情再按「接着看」的规则放
    private fun loadAndPlay(placeholder: PlayRequest.Episode) {
        loadingVideo = placeholder
        loadError = ""
        request = null
        title = placeholder.video.name
        player.stop()
        lifecycleScope.launch {
            App.instance.cms.detail(placeholder.source, placeholder.video.id)
                .onSuccess { video ->
                    if (loadingVideo !== placeholder) return@onSuccess  // 等的时候又换了别的
                    val next = openRequest(placeholder.source, video)
                    if (next == null) {
                        loadingVideo = placeholder.copy(video = video)
                        loadError = "这部影片没有能播放的地址，可以点「换源」去别的视频源找"
                    } else {
                        loadingVideo = null
                        request = next
                        play(next.episode, next.startSeconds)
                    }
                }
                .onFailure { if (loadingVideo === placeholder) loadError = "加载失败：${it.message}" }
        }
    }

    // 全屏 = 横屏铺满。按钮、返回键切换时先把方向锁到要的那边；等手机真的转到那个方向（见 orientationListener）
    // 再放开交给重力感应，这样之后横过来、竖回去也能自动进出全屏。链接一直全屏，不放开
    private fun setFullscreen(on: Boolean, target: PlayRequest? = request) {
        requestedOrientation = if (on) ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE else ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        waitingForDevice = target !is PlayRequest.Link
    }

    // 按现在的方向摆界面：横屏铺满、藏起状态栏和导航栏；竖屏是小窗，露出状态栏（黑底白字）
    private fun updateFullscreen() {
        val next = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE || request is PlayRequest.Link
        if (next != fullscreen) closePanels()  // 面板在两种样子里摆的地方不一样，切换时收起来
        fullscreen = next
        WindowInsetsControllerCompat(window, window.decorView).apply {
            if (next) {
                hide(WindowInsetsCompat.Type.systemBars())
                systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            } else {
                show(WindowInsetsCompat.Type.systemBars())
            }
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }
        updateFullscreenButton()
    }

    // 控制栏右下角的全屏按钮：剧集才有（链接一直全屏）；图标跟着现在是不是全屏变
    private fun updateFullscreenButton() {
        val view = playerView ?: return
        if (request is PlayRequest.Link) {
            view.setFullscreenButtonClickListener(null)
        } else {
            // 回调的参数是按钮要切到的状态。只在和现在不一样时才切：下面 setFullscreenButtonState 改图标时
            // Media3 也会回调一次（参数就是现在的状态）。以前不看参数、一律"切换一次"，点返回退出全屏 →
            // 更新图标 → 被当成又点了全屏 → 进全屏 → 再更新图标 → ……来回切个不停
            view.setFullscreenButtonClickListener { wantFullscreen -> if (wantFullscreen != fullscreen) setFullscreen(wantFullscreen) }
            view.setFullscreenButtonState(fullscreen)
        }
    }

    // 顶栏的返回：全屏的剧集、直播先退回竖屏小窗，其余关掉播放页
    private fun onBackButton() {
        if (fullscreen && (request is PlayRequest.Episode || request is PlayRequest.Live)) setFullscreen(false) else finish()
    }

    // B 站的一集：mp4（音视频在一个文件里），真正的地址在打开时由 biliResolver 换
    private fun biliSource(url: String) =
        ProgressiveMediaSource.Factory(ResolvingDataSource.Factory(OkHttpDataSource.Factory(App.instance.http), biliResolver))
            .createMediaSource(MediaItem.Builder().setUri(url).setMimeType(MimeTypes.VIDEO_MP4).build())

    private fun mediaItem(uri: String): MediaItem {
        val builder = MediaItem.Builder().setUri(uri)
        if (PlayUrls.isHls(uri)) builder.setMimeType(MimeTypes.APPLICATION_M3U8)  // 有的 m3u8 服务器给的类型不对
        return builder.build()
    }

    // 视频源里的第 index 集（当前线路）从 startSeconds 起
    private fun play(index: Int, startSeconds: Double) {
        val r = request as? PlayRequest.Episode ?: return
        val episodes = r.video.lines[r.line].episodes
        if (index !in episodes.indices) return
        episodeIndex = index
        title = if (episodes.size <= 1) r.video.name else "${r.video.name} ${episodes[index].name}"
        error = null
        session?.close()
        session = null
        noticeShown = false
        retriedPlain = false
        retriedBili = false
        val url = episodes[index].url
        // 跳过片头：从头放（或者从片头里面接着放）时直接从片头结束的地方开始；从中间接着看的不动。没设置就从头放
        skip = App.instance.skips.get(r.video.name)
        val start = if (skip.intro > 0 && startSeconds < skip.intro) skip.intro else startSeconds
        skippedIntro = if (start != startSeconds) "已跳过片头 ${clock(start)}" else null
        outroSkipped = false
        val startMs = (start * 1000).toLong()
        lastPositionMs = startMs
        if (PlayUrls.isHls(url)) {
            // m3u8 剧集：去插播广告 + 多连接预下载（见 HlsSession、EpisodeDataSource）
            val hls = HlsSession(url, App.instance.http)
            session = hls
            val source = HlsMediaSource.Factory(EpisodeDataSource.Factory(hls, OkHttpDataSource.Factory(App.instance.http)))
                .createMediaSource(MediaItem.fromUri(url))
            player.setMediaSource(source, startMs)
        } else if (Bili.isEpisodeUrl(url)) {
            player.setMediaSource(biliSource(url), startMs)
        } else {
            player.setMediaItem(mediaItem(url), startMs)
        }
        player.prepare()
        player.play()
        saveProgress()  // 开始播就记一条：继续观看里马上能看到
    }

    // 点了某一集：正在放的这集不动，别的集从头放（照样跳片头）
    private fun pickEpisode(index: Int) {
        showEpisodes = false
        if (index == episodeIndex && request is PlayRequest.Episode) return
        saveProgress()
        play(index, 0.0)
    }

    // 换线路：同一集（新线路集数少就夹到最后一集）。还是这一集的话接着现在的位置放（一般是同一个片子换了服务器）
    private fun switchLine(line: Int) {
        val r = request as? PlayRequest.Episode ?: return
        if (line == r.line || line !in r.video.lines.indices) return
        saveProgress()
        val episode = episodeIndex.coerceAtMost(r.video.lines[line].episodes.size - 1)
        val at = if (episode == episodeIndex) player.currentPosition / 1000.0 else 0.0
        request = r.copy(line = line, episode = episode)
        play(episode, at)
    }

    // 关掉面板（选集、换源、片头片尾）
    private fun closePanels() {
        showEpisodes = false
        showSources = false
        showSkip = false
    }

    // 打开换源面板：记下正在放的这一集和放到哪了（集数对上了就从这里接着放）。
    // 播放地址还没取到（或者取不到）时按这部片子找，从头放
    private fun openSourceSwitch() {
        val r = request as? PlayRequest.Episode
        switchTarget = when {
            r != null -> switchTargetOf(r, episodeIndex, player.currentPosition / 1000.0)
            // 不知道几集：当一集的片子找（对上了从头放）
            loadingVideo != null -> loadingVideo?.let { SwitchTarget(it.video.name, "", 0, 1, it.source.id, it.video.id, 0.0) }
            else -> return
        }
        showEpisodes = false
        showSkip = false
        showSources = true
    }

    // 换到别的源的同一集：先把这边的进度记下，再换成新的接着放（之后的进度记在新的源下面）
    private fun switchTo(next: PlayRequest.Episode) {
        showSources = false
        saveProgress()
        loadingVideo = null
        request = next
        play(next.episode, next.startSeconds)
    }

    private fun hasNext(): Boolean {
        val r = request as? PlayRequest.Episode ?: return false
        return episodeIndex + 1 < r.video.lines[r.line].episodes.size
    }

    private fun onEnded() {
        saveProgress(ended = true)
        if (hasNext()) play(episodeIndex + 1, 0.0)
    }

    // 跳过片尾：每半秒看一眼，正常往前放（前后两次差不到 3 秒，拖进度条的不算）跨过"离结尾只剩片尾那么长"这条线时
    // 放下一集；最后一集照常放完
    private fun startOutroWatch() {
        lifecycleScope.launch {
            while (true) {
                delay(500)
                val now = player.currentPosition
                val previous = lastPositionMs
                lastPositionMs = now
                val duration = player.duration
                if (request !is PlayRequest.Episode || outroSkipped || skip.outro <= 0 || !player.isPlaying ||
                    duration == C.TIME_UNSET || duration <= 0) continue
                val line = duration - (skip.outro * 1000).toLong()
                if (previous < line && now >= line && now - previous < 3_000 && hasNext()) {
                    outroSkipped = true
                    saveProgress(ended = true)  // 这一集记成看完了，继续观看从下一集开始
                    play(episodeIndex + 1, 0.0)  // 下一集照样跳片头
                    showNotice("已跳过片尾，接着放下一集")
                }
            }
        }
    }

    // 网速：每半秒看一次这个应用一共收了多少字节（系统的 TrafficStats 记的，所以预下载的几路连接也算在内），
    // 算出每秒多少，和上一次的平均一下免得数字乱跳。只在加载时显示（见 LoadingBubble）
    private fun startSpeedWatch() {
        lifecycleScope.launch {
            val uid = Process.myUid()
            var lastBytes = TrafficStats.getUidRxBytes(uid)
            var lastTime = SystemClock.elapsedRealtime()
            var smoothed = -1.0
            while (true) {
                delay(500)
                val bytes = TrafficStats.getUidRxBytes(uid)
                val now = SystemClock.elapsedRealtime()
                if (bytes == TrafficStats.UNSUPPORTED.toLong() || lastBytes == TrafficStats.UNSUPPORTED.toLong() || now <= lastTime) {
                    loadSpeed = null  // 有的手机不给统计：只转圈、写「正在加载」
                } else {
                    val rate = (bytes - lastBytes).coerceAtLeast(0) * 1000.0 / (now - lastTime)
                    smoothed = if (smoothed < 0) rate else smoothed * 0.5 + rate * 0.5
                    if (buffering || loadingVideo != null) loadSpeed = rateText(smoothed)
                }
                lastBytes = bytes
                lastTime = now
            }
        }
    }

    // 改了跳过片头片尾：存下来（按剧，只存本机），这一集的片尾照新的算
    private fun saveSkip(next: EpisodeSkip) {
        val r = request as? PlayRequest.Episode ?: return
        skip = next
        outroSkipped = false
        App.instance.skips.set(r.video.name, next)
    }

    private fun startProgressLoop() {
        progressJob = lifecycleScope.launch {
            while (true) {
                delay(10_000)
                if (player.isPlaying) saveProgress()
            }
        }
    }

    // 记观看进度（只记视频源里的剧集）。ended：放完了，进度记成总时长
    private fun saveProgress(ended: Boolean = false, soon: Boolean = false) {
        val r = request as? PlayRequest.Episode ?: return
        if (!::player.isInitialized) return
        val duration = player.duration.takeIf { it != C.TIME_UNSET && it > 0 }?.div(1000.0) ?: 0.0
        val position = if (ended && duration > 0) duration else player.currentPosition / 1000.0
        val episode = r.video.lines[r.line].episodes.getOrNull(episodeIndex) ?: return
        App.instance.history.record(
            WatchRecord(
                sourceId = r.source.id,
                videoId = r.video.id,
                name = r.video.name,
                pic = r.video.pic,
                line = r.line,
                episode = episodeIndex,
                episodeName = episode.name,
                position = position,
                duration = duration,
            ),
        )
        App.instance.sync.syncLater(if (ended || soon) 2_000 else 120_000)
    }

    // 手势提示：showHint 一直显示（滑动、长按的过程中），flashHint 显示一会儿就消失（双击、三击）
    private fun showHint(hint: GestureHint) {
        hintJob?.cancel()
        gestureHint = hint
    }

    private fun flashHint(hint: GestureHint) {
        showHint(hint)
        hintJob = lifecycleScope.launch {
            delay(800)
            gestureHint = null
        }
    }

    private fun hideHint() {
        hintJob?.cancel()
        gestureHint = null
    }

    // 播放画面上的手势（只管画面空白处：控制栏的按钮、进度条先拿到自己的触摸，照常能点能拖）：
    // - 单击：显示/隐藏控制栏；双击：右半边快进 10 秒、左半边快退 10 秒；连点三下：暂停/继续。
    //   单击、双击要等一会儿（系统的双击间隔，约 0.3 秒）看后面还有没有接着点，再动作
    // - 左右滑动：调进度，手指动的时候画面中间显示跳到哪，松手才跳。滑满一屏 = 片长的五分之一（1～5 分钟）
    // - 长按：按"长按倍速"快放（默认 2 倍），按住上下滑调倍率（往上快、往下慢，每 48dp 一档 0.25 倍，1.25～4 倍），
    //   松手回到平时的倍速；调好的倍率记住，下次长按就是它
    // - 上下滑动（只在全屏时）：左半边调亮度、右半边调音量，往上加、往下减，滑满一屏高 = 从最低到最高。
    //   亮度只改这个播放页（离开播放页回到系统亮度），音量改的是系统的媒体音量
    private inner class TouchGestures(view: View) : View.OnTouchListener {
        private val touchSlop = ViewConfiguration.get(view.context).scaledTouchSlop
        private val tapIntervalMs = ViewConfiguration.getDoubleTapTimeout().toLong()
        private val longPressMs = ViewConfiguration.getLongPressTimeout().toLong()
        private val speedStepPx = 48 * view.resources.displayMetrics.density
        private val edgePx = 32 * view.resources.displayMetrics.density  // 从屏幕上下边缘这么宽的地方划进来的不算调亮度音量
        private val audio = view.context.getSystemService(AudioManager::class.java)
        private var levelAtPress = 0f  // 开始上下滑时的亮度（0～1）或音量（第几格）
        private var mode = Mode.None
        private var downX = 0f
        private var downY = 0f
        private var taps = 0          // 这一串连着点了几下
        private var lastTapX = 0f
        private var lastTapWidth = 1
        private var seekFromMs = 0L
        private var seekToMs = 0L
        private var speedAtPress = DEFAULT_LONG_PRESS_SPEED
        private val longPress = Runnable { startSpeed(view) }
        private val tapAction = Runnable { onTaps() }

        override fun onTouch(v: View, e: MotionEvent): Boolean {
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downX = e.x
                    downY = e.y
                    mode = Mode.Pressed
                    v.postDelayed(longPress, longPressMs)
                }
                MotionEvent.ACTION_MOVE -> when (mode) {
                    Mode.Pressed -> {
                        val dx = e.x - downX
                        val dy = e.y - downY
                        if (abs(dx) > touchSlop || abs(dy) > touchSlop) {
                            v.removeCallbacks(longPress)
                            // 横着划调进度；竖着划（全屏时）左半边调亮度、右半边调音量
                            if (abs(dx) > abs(dy)) {
                                if (canSeek()) {
                                    mode = Mode.Seek
                                    seekFromMs = player.currentPosition
                                    updateSeek(v, dx)
                                } else {
                                    mode = Mode.Ignored
                                }
                            } else if (!fullscreen || downY < edgePx || downY > v.height - edgePx) {
                                // 竖屏小窗不调（小窗只有一小块，容易误碰）；从上下边缘划进来的是在拉通知栏、
                                // 上滑回桌面这些系统手势，别顺手改了亮度音量
                                mode = Mode.Ignored
                            } else if (downX < v.width / 2f) {
                                mode = Mode.Brightness
                                levelAtPress = currentBrightness()
                                adjustBrightness(v, e.y)
                            } else {
                                mode = Mode.Volume
                                levelAtPress = audio.getStreamVolume(AudioManager.STREAM_MUSIC).toFloat()
                                adjustVolume(v, e.y)
                            }
                        }
                    }
                    Mode.Seek -> updateSeek(v, e.x - downX)
                    Mode.Speed -> adjustSpeed(e.y)
                    Mode.Brightness -> adjustBrightness(v, e.y)
                    Mode.Volume -> adjustVolume(v, e.y)
                    else -> Unit
                }
                MotionEvent.ACTION_UP -> {
                    v.removeCallbacks(longPress)
                    when (mode) {
                        Mode.Pressed -> tapped(v, e.x)
                        Mode.Seek -> {
                            player.seekTo(seekToMs)
                            hideHint()
                        }
                        Mode.Speed -> endSpeed()
                        Mode.Brightness, Mode.Volume -> hideHint()
                        else -> Unit
                    }
                    mode = Mode.None
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.removeCallbacks(longPress)
                    if (mode == Mode.Speed) endSpeed() else if (mode == Mode.Seek || mode == Mode.Brightness || mode == Mode.Volume) hideHint()
                    mode = Mode.None
                }
            }
            return true
        }

        private fun tapped(v: View, x: Float) {
            v.removeCallbacks(tapAction)
            taps++
            lastTapX = x
            lastTapWidth = v.width.coerceAtLeast(1)
            // 三下就够了（没有四击）：马上动作；一下、两下等一会儿看还点不点
            if (taps >= 3) onTaps() else v.postDelayed(tapAction, tapIntervalMs)
        }

        private fun onTaps() {
            val count = taps
            taps = 0
            when (count) {
                1 -> playerView?.let { if (it.isControllerFullyVisible) it.hideController() else it.showController() }
                2 -> if (canSeek()) {
                    val forward = lastTapX > lastTapWidth / 2f
                    val target = (player.currentPosition + if (forward) SEEK_STEP_MS else -SEEK_STEP_MS).coerceIn(0, player.duration)
                    player.seekTo(target)
                    // 在点的那一边显示
                    flashHint(GestureHint(if (forward) "快进 10 秒" else "快退 10 秒",
                        if (forward) Icons.Filled.FastForward else Icons.Filled.FastRewind,
                        place = if (forward) HintPlace.End else HintPlace.Start))
                }
                else -> if (player.isPlaying) {
                    player.pause()
                    flashHint(GestureHint("暂停", Icons.Filled.Pause, place = HintPlace.Center))
                } else {
                    player.play()
                    flashHint(GestureHint("继续播放", Icons.Filled.PlayArrow, place = HintPlace.Center))
                }
            }
        }

        private fun canSeek() = player.isCurrentMediaItemSeekable && player.duration != C.TIME_UNSET && player.duration > 0

        private fun updateSeek(v: View, dx: Float) {
            val duration = player.duration
            val perWidthMs = (duration / 5).coerceIn(60_000L, 300_000L)  // 滑满一屏跳多少
            val delta = (dx / v.width.coerceAtLeast(1) * perWidthMs).toLong()
            seekToMs = (seekFromMs + delta).coerceIn(0, duration)
            val change = seekToMs - seekFromMs
            showHint(GestureHint("${clock(seekToMs / 1000.0)} / ${clock(duration / 1000.0)}", place = HintPlace.Center,
                detail = "${if (change >= 0) "+" else "-"}${clock(abs(change) / 1000.0)}"))
        }

        // 长按快放的提示：画面最上面一个半透明小胶囊（以前是画面正中一大块深黑底，挡画面）
        private fun speedHint(speed: Float) =
            GestureHint("${speedLabel(speed)}× 快放中", Icons.Filled.FastForward, place = HintPlace.Top, detail = "上下滑调速")

        private fun startSpeed(v: View) {
            mode = Mode.Speed
            speedAtPress = longPressSpeed
            v.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
            player.setPlaybackSpeed(longPressSpeed)
            showHint(speedHint(longPressSpeed))
        }

        private fun adjustSpeed(y: Float) {
            val steps = ((downY - y) / speedStepPx).toInt()
            val next = (speedAtPress + steps * 0.25f).coerceIn(MIN_LONG_PRESS_SPEED, MAX_LONG_PRESS_SPEED)
            if (next != longPressSpeed) {
                longPressSpeed = next
                player.setPlaybackSpeed(next)
                showHint(speedHint(next))
            }
        }

        private fun endSpeed() {
            player.setPlaybackSpeed(normalSpeed)
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putFloat(KEY_LONG_PRESS_SPEED, longPressSpeed).apply()
            hideHint()
        }

        // 现在的亮度（0～1）：这个播放页调过就接着调过的，没调过（-1 = 跟随系统）从系统设置里的亮度开始。
        // 系统亮度的满格多数手机是 255，有的（比如部分小米）是 2047、4095，按系统自己的满格换算，
        // 不然一划就从"最亮"开始、屏幕猛地变亮
        private fun currentBrightness(): Float {
            val own = window.attributes.screenBrightness
            if (own >= 0f) return own
            val res = android.content.res.Resources.getSystem()
            val id = res.getIdentifier("config_screenBrightnessSettingMaximum", "integer", "android")
            val max = (if (id != 0) res.getInteger(id) else 255).coerceAtLeast(1)
            val value = runCatching { Settings.System.getInt(contentResolver, Settings.System.SCREEN_BRIGHTNESS) }.getOrDefault(max / 2)
            return (value.toFloat() / max).coerceIn(MIN_BRIGHTNESS, 1f)
        }

        // 亮度：从按下的地方往上划一屏高 = 加 100%
        private fun adjustBrightness(v: View, y: Float) {
            val level = (levelAtPress + (downY - y) / v.height.coerceAtLeast(1)).coerceIn(MIN_BRIGHTNESS, 1f)
            window.attributes = window.attributes.apply { screenBrightness = level }
            showHint(GestureHint("亮度 ${(level * 100).roundToInt()}%", Icons.Filled.LightMode, level = level))
        }

        // 音量：系统媒体音量是一格一格的（多数手机 15 格），往上划一屏高 = 从静音到最大；
        // 不弹系统的音量条（flags = 0），用画面上的提示显示
        private fun adjustVolume(v: View, y: Float) {
            val max = audio.getStreamMaxVolume(AudioManager.STREAM_MUSIC).coerceAtLeast(1)
            val level = (levelAtPress + (downY - y) / v.height.coerceAtLeast(1) * max).roundToInt().coerceIn(0, max)
            if (level != audio.getStreamVolume(AudioManager.STREAM_MUSIC)) audio.setStreamVolume(AudioManager.STREAM_MUSIC, level, 0)
            showHint(GestureHint(if (level == 0) "静音" else "音量 ${level * 100 / max}%",
                if (level == 0) Icons.AutoMirrored.Filled.VolumeOff else Icons.AutoMirrored.Filled.VolumeUp, level = level.toFloat() / max))
        }
    }

    private enum class Mode { None, Pressed, Seek, Speed, Brightness, Volume, Ignored }

    private fun showNotice(text: String) {
        notice = text
        noticeJob?.cancel()
        noticeJob = lifecycleScope.launch {
            delay(4_000)
            notice = null
        }
    }

    @Composable
    private fun PlayerScreen() {
        val full = fullscreen
        val episode = request as? PlayRequest.Episode
        val live = request as? PlayRequest.Live
        val shown = episode ?: loadingVideo  // 竖屏小窗下面显示的那部（地址还在取的时候也先显示简介）
        val panelOpen = showEpisodes || showSources || showSkip
        val clockText = rememberClockText()
        Column(Modifier.fillMaxSize().background(if (full) Color.Black else Brand.Page)) {
            // 画面：全屏时铺满；竖屏时在状态栏下面，宽度占满、16:9。两种样子里都是同一个 PlayerView（转屏不重新加载）
            Box(
                if (full) Modifier.fillMaxSize().background(Color.Black)
                else Modifier.fillMaxWidth().background(Color.Black).statusBarsPadding().aspectRatio(16f / 9f),
            ) {
                AndroidView(
                    factory = { context ->
                        PlayerView(context).apply {
                            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
                            player = this@PlayerActivity.player
                            keepScreenOn = true
                            setShowNextButton(false)
                            setShowPreviousButton(false)
                            setControllerVisibilityListener(PlayerView.ControllerVisibilityListener { visibility ->
                                controlsVisible = visibility == View.VISIBLE
                            })
                            // 控制栏的样子：进度条用主色；控制栏露着时整个画面压暗的那一层淡一些（默认 60% 黑，挡画面）
                            findViewById<DefaultTimeBar>(androidx.media3.ui.R.id.exo_progress)?.apply {
                                setPlayedColor(0xFF4F8BFF.toInt())
                                setScrubberColor(android.graphics.Color.WHITE)
                                setBufferedColor(0x66FFFFFF)
                                setUnplayedColor(0x33FFFFFF)
                            }
                            findViewById<View>(androidx.media3.ui.R.id.exo_controls_background)?.setBackgroundColor(0x4D000000)
                            // 画面上的手势（单击、双击、三击、左右/上下滑动、长按）自己处理；控制栏的按钮、进度条先拿到自己的触摸，照常能用
                            playerView = this
                            setOnTouchListener(TouchGestures(this))
                            updateFullscreenButton()
                        }
                    },
                    modifier = Modifier.fillMaxSize(),
                )
                // 全屏开着面板时不显示顶栏：面板有自己的关闭按钮，两层叠着容易点错（以前点面板右上角点到了顶栏的"下一集"）
                if (controlsVisible && !(full && panelOpen)) {
                    PlayerTopBar(title, onBack = ::onBackButton, clock = if (full) clockText else null) {
                        if (full) FullscreenActions()
                    }
                }
                error?.let { ErrorBox(it, episode != null || loadingVideo != null) }
                // 加载中：转圈 + 网速（出错了就不转了）。播放地址还在取的时候也转
                if (error == null && loadError.isEmpty() && (buffering || loadingVideo != null)) {
                    LoadingBubble(if (loadingVideo != null) "正在取播放地址" else loadSpeed ?: "正在加载")
                }
                gestureHint?.let { GestureBubble(it, topInset = if (controlsVisible) (if (full) 64.dp else 52.dp) else 16.dp) }
                notice?.let {
                    Text(
                        it,
                        color = Color.White,
                        modifier = Modifier.align(Alignment.BottomStart).padding(16.dp).clip(RoundedCornerShape(50))
                            .background(Color(0x80000000)).padding(horizontal = 12.dp, vertical = 6.dp),
                    )
                }
                if (full) {
                    if (panelOpen) {
                        // 面板开着：点面板外面的画面就关掉它；返回键也是先关面板
                        Box(Modifier.fillMaxSize().clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {
                            closePanels()
                        })
                        BackHandler { closePanels() }
                    }
                    val sidePanel = Modifier.align(Alignment.CenterEnd)
                    if (showEpisodes && episode != null) {
                        PlayerPanel("选集", { showEpisodes = false }, side = true, modifier = sidePanel, width = 300.dp) {
                            EpisodeGrid(episode.video.lines[episode.line].episodes, episodeIndex, ::pickEpisode)
                        }
                    }
                    if (showEpisodes && live != null) {
                        PlayerPanel("频道", { showEpisodes = false }, side = true, modifier = sidePanel, width = 340.dp) {
                            ChannelPanel(live.groups, live.group, live.channel, ::pickChannel)
                        }
                    }
                    if (showSources) PlayerPanel("换源", { showSources = false }, side = true, modifier = sidePanel) { SourcePanelContent() }
                    if (showSkip) PlayerPanel("跳过片头片尾", { showSkip = false }, side = true, modifier = sidePanel) { SkipPanelContent() }
                }
            }
            // 竖屏：小窗下面是简介和选集；换源、片头片尾的面板盖住这一片
            if (!full && shown != null) {
                Box(Modifier.weight(1f)) {
                    PlayInfo(
                        video = shown.video,
                        sourceName = shown.source.name,
                        line = shown.line,
                        current = if (episode != null) episodeIndex else -1,
                        onLine = ::switchLine,
                        onEpisode = ::pickEpisode,
                        speed = "${speedLabel(normalSpeed)}×",
                        onSpeed = { showSpeedMenu = true },
                        skipSet = skip.intro > 0 || skip.outro > 0,
                        onSkip = { showSources = false; showSkip = true },
                        onSwitchSource = ::openSourceSwitch,
                        bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding(),
                        speedMenu = { SpeedMenu() },
                        error = loadError,
                        modifier = Modifier.fillMaxSize(),
                    )
                    if (showSources || showSkip) {
                        BackHandler { closePanels() }
                        if (showSources) PlayerPanel("换源", { showSources = false }, side = false) { SourcePanelContent() }
                        if (showSkip) PlayerPanel("跳过片头片尾", { showSkip = false }, side = false) { SkipPanelContent() }
                    }
                }
            }
            // 竖屏看直播：小窗下面是频道名、换线路，分组和频道（点了换台）
            if (!full && live != null) {
                LiveInfo(
                    sourceName = live.source.name,
                    groups = live.groups,
                    playingGroup = live.group,
                    playingChannel = live.channel,
                    line = live.line,
                    lineCount = live.lineCount,
                    onChannel = ::pickChannel,
                    onSwitchLine = ::switchLiveLine,
                    bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding(),
                    modifier = Modifier.weight(1f),
                )
            }
        }
        // 全屏看剧集、直播时返回键先退回竖屏小窗（面板开着时先关面板，见上面）
        BackHandler(enabled = full && (episode != null || live != null) && !panelOpen) { setFullscreen(false) }
    }

    // 全屏顶栏右边的按钮：倍速、换源、片头片尾、选集、下一集；直播是频道、换线路、下一个频道（直播不调倍速）
    @Composable
    private fun RowScope.FullscreenActions() {
        (request as? PlayRequest.Live)?.let { live ->
            PlayerAction(Icons.AutoMirrored.Filled.ViewList, "频道") { showSources = false; showSkip = false; showEpisodes = true }
            if (live.lineCount > 1) PlayerAction(Icons.Filled.SwapHoriz, "换线路", ::switchLiveLine)
            PlayerAction(Icons.Filled.SkipNext, "下一个") { playLive(live.neighbor(1)) }
            return
        }
        Box {
            PlayerAction(Icons.Filled.Speed, "${speedLabel(normalSpeed)}×") { showSpeedMenu = true }
            SpeedMenu()
        }
        val r = request as? PlayRequest.Episode ?: return
        PlayerAction(Icons.Filled.SwapHoriz, "换源", ::openSourceSwitch)  // 这个源卡、打不开时去别的源找同一集
        PlayerAction(Icons.Filled.AvTimer, "片头片尾") { showSources = false; showEpisodes = false; showSkip = true }
        if (r.video.lines[r.line].episodes.size > 1) {
            PlayerAction(Icons.AutoMirrored.Filled.ViewList, "选集") { showSources = false; showSkip = false; showEpisodes = true }
        }
        if (hasNext()) PlayerAction(Icons.Filled.SkipNext, "下一集") { saveProgress(); play(episodeIndex + 1, 0.0) }
    }

    // 平时的播放倍速（长按快放是另一个倍率，按住上下滑调）
    @Composable
    private fun SpeedMenu() {
        DropdownMenu(expanded = showSpeedMenu, onDismissRequest = { showSpeedMenu = false }) {
            for (speed in NORMAL_SPEEDS) {
                DropdownMenuItem(
                    text = { Text(if (speed == normalSpeed) "${speedLabel(speed)}× ✓" else "${speedLabel(speed)}×") },
                    onClick = {
                        showSpeedMenu = false
                        normalSpeed = speed
                        player.setPlaybackSpeed(speed)
                    },
                )
            }
        }
    }

    // 打不开：说原因；视频源里的剧集带一个「换源」，直接去别的源找这一集
    @Composable
    private fun androidx.compose.foundation.layout.BoxScope.ErrorBox(text: String, canSwitch: Boolean) {
        Column(
            Modifier.align(Alignment.Center).padding(16.dp).clip(RoundedCornerShape(16.dp)).background(Color(0xD914141B)).padding(16.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text(text, color = Color.White)
            if (canSwitch) SoftButton("换个视频源试试", ::openSourceSwitch, Modifier.padding(top = 12.dp), icon = Icons.Filled.SwapHoriz)
        }
    }

    // 换源面板的内容：列表见 SourceSwitchList
    @Composable
    private fun SourcePanelContent() {
        val target = switchTarget ?: return
        CompositionLocalProvider(LocalContentColor provides Color.White) {
            SourceSwitchList(target, onPlay = ::switchTo, secondary = Brand.Muted)
        }
    }

    // 跳过片头片尾面板的内容：改了马上存（按剧，只存本机）。播放位置一直在变：点下去的那一刻再取
    @Composable
    private fun SkipPanelContent() {
        val r = request as? PlayRequest.Episode ?: return
        fun position() = player.currentPosition / 1000.0
        val duration = player.duration.takeIf { it != C.TIME_UNSET && it > 0 }?.div(1000.0)
        SkipSettings(
            name = r.video.name,
            intro = skip.intro,
            outro = skip.outro,
            canSetOutro = duration != null,  // 当前位置到结尾那段算片尾；不知道总长时算不出来
            onSetIntro = { saveSkip(skip.copy(intro = position())) },
            onClearIntro = { saveSkip(skip.copy(intro = 0.0)) },
            onSetOutro = { if (duration != null) saveSkip(skip.copy(outro = (duration - position()).coerceAtLeast(0.0))) },
            onClearOutro = { saveSkip(skip.copy(outro = 0.0)) },
        )
    }

    private companion object {
        const val PREFS = "player"
        const val KEY_LONG_PRESS_SPEED = "longPressSpeed"
        const val DEFAULT_LONG_PRESS_SPEED = 2f
        const val MIN_LONG_PRESS_SPEED = 1.25f
        const val MAX_LONG_PRESS_SPEED = 4f
        const val SEEK_STEP_MS = 10_000L  // 双击快进快退一次 10 秒
        const val MIN_BRIGHTNESS = 0.01f  // 亮度最低调到 1%：设成 0 有的手机会直接黑屏
        val NORMAL_SPEEDS = listOf(0.5f, 0.75f, 1f, 1.25f, 1.5f, 2f, 3f)

        // 倍速的写法："2.0"、"1.25"、"0.75"
        fun speedLabel(speed: Float): String {
            val text = "%.2f".format(speed).trimEnd('0')
            return if (text.endsWith('.')) text + "0" else text
        }
    }
}
