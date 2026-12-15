package com.stplayer.android

import android.app.Application
import coil3.ImageLoader
import coil3.PlatformContext
import coil3.SingletonImageLoader
import coil3.disk.DiskCache
import coil3.disk.directory
import coil3.network.okhttp.OkHttpNetworkFetcherFactory
import com.stplayer.android.data.Account
import com.stplayer.android.data.AppUpdater
import com.stplayer.android.data.CmsRepository
import com.stplayer.android.data.EpisodeSkips
import com.stplayer.android.data.LiveRepository
import com.stplayer.android.data.SecureStore
import com.stplayer.android.data.SourceRepository
import com.stplayer.android.data.SourceRoutes
import com.stplayer.android.data.SyncEngine
import com.stplayer.android.data.WatchHistory
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import okhttp3.OkHttpClient
import java.util.concurrent.TimeUnit

// 整个应用共用的对象（不用依赖注入框架：东西不多，手写更直白）
class App : Application(), SingletonImageLoader.Factory {
    lateinit var http: OkHttpClient
        private set
    lateinit var sources: SourceRepository
        private set
    lateinit var cms: CmsRepository
        private set
    lateinit var lives: LiveRepository  // 直播源列表、取直播列表
        private set
    lateinit var history: WatchHistory
        private set
    lateinit var skips: EpisodeSkips  // 每部剧的跳过片头片尾（只存本机）
        private set
    lateinit var account: Account
        private set
    lateinit var sync: SyncEngine
        private set
    lateinit var updater: AppUpdater
        private set
    // 跟应用同生命周期的协程（同步在这里跑：切页面、关播放页都不打断）
    val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)

    override fun onCreate() {
        super.onCreate()
        instance = this
        // 接口 15 秒没数据就算连不上（和电脑版一样按"多久没数据"算，不是总时长）
        http = OkHttpClient.Builder()
            .connectTimeout(15, TimeUnit.SECONDS)
            .readTimeout(15, TimeUnit.SECONDS)
            .addInterceptor { chain ->
                // 请求自己指定了 User-Agent（取 TVBox 配置要冒充 okhttp，见 CmsRepository.UserAgent）就用它，否则用应用自己的
                val agent = chain.request().tag(CmsRepository.UserAgent::class.java)?.value ?: USER_AGENT
                chain.proceed(chain.request().newBuilder().header("User-Agent", agent).build())
            }
            .build()
        val store = SecureStore(this)
        sources = SourceRepository(this, store)
        cms = CmsRepository(http, SourceRoutes(this))  // 接口直连不通时自动改走代理（见 SourceRoutes）
        lives = LiveRepository(this, store, cms)
        history = WatchHistory(this)
        skips = EpisodeSkips(this)
        account = Account(this, store, http)
        sync = SyncEngine(this, scope, account, sources, lives, history)
        sync.syncLater(5000)  // 启动后稍等一会儿再同步：不和首页抢网络
        updater = AppUpdater(this, scope, http)
    }

    // 海报：磁盘缓存 200 MB（下次打开直接从本机读），和接口共用一个 OkHttp
    override fun newImageLoader(context: PlatformContext): ImageLoader =
        ImageLoader.Builder(context)
            .components { add(OkHttpNetworkFetcherFactory(callFactory = { http })) }
            .diskCache { DiskCache.Builder().directory(cacheDir.resolve("posters")).maxSizeBytes(200L * 1024 * 1024).build() }
            .build()

    companion object {
        lateinit var instance: App
            private set
        val USER_AGENT = "ST-Player-Android/${BuildConfig.VERSION_NAME}"
    }
}
