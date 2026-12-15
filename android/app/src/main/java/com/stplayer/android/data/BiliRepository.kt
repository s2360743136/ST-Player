package com.stplayer.android.data

import com.stplayer.android.core.Bili
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.IOException
import java.util.concurrent.ConcurrentHashMap

// B 站视频源（地址 "bilibili:…"，见 core/Bili.kt）：搜索、热门、分类、详情走 B 站的公开接口，不登录。
// CmsRepository 的各个请求在开头分流到这里，界面那边不用分两种源。和电脑版 apps/player/bilibili.cpp 做的事一样。
// fetchBytes：取分类清单用（和取 TVBox 配置一样按域名选直连还是走代理）
class BiliRepository(private val http: OkHttpClient, private val fetchBytes: suspend (String) -> Result<ByteArray>) {
    // 匿名访客标识（"buvid3=…; buvid4=…"）：第一次请求前领一个，这次运行里一直用；被拒（412）了清掉，下次换个新的
    @Volatile private var cookie = ""
    private val categories = ConcurrentHashMap<String, List<CmsCategory>>()  // 分类清单地址 → 分类（这次运行里只取一次）

    private fun request(url: String): Request {
        val builder = Request.Builder().url(url)
            .header("Referer", Bili.REFERER)
            .header("Accept", "application/json, text/plain, */*")
            // B 站接口看到应用自己的 User-Agent 会拒绝搜索（HTTP 412）：和网页一样用浏览器的（见 App 里的拦截器）
            .tag(CmsRepository.UserAgent::class.java, CmsRepository.UserAgent(BROWSER_USER_AGENT))
        if (cookie.isNotEmpty()) builder.header("Cookie", cookie)
        return builder.build()
    }

    // 同步发一个 GET（要在 IO 线程里调）：没领访客标识的先领；200 返回内容，别的转成给人看的错误
    private fun get(url: String): Result<String> = try {
        if (cookie.isEmpty()) {
            http.newCall(request(Bili.SPI_URL)).execute().use { response ->
                if (response.code == 200) cookie = BiliParser.parseVisitorCookie(response.body.string())
            }
        }
        http.newCall(request(url)).execute().use { response ->
            when (response.code) {
                200 -> Result.success(response.body.string())
                else -> {
                    if (response.code == 412) cookie = ""  // 被拦了：下次换个新的访客标识
                    Result.failure(CmsError(BiliParser.httpErrorText(response.code)))
                }
            }
        }
    } catch (e: IllegalArgumentException) {
        Result.failure(CmsError("地址不对：$url"))
    } catch (e: IOException) {
        Result.failure(CmsError(CmsRepository.networkErrorText(e)))
    }

    suspend fun search(source: VideoSource, keyword: String, page: Int, order: String = ""): Result<CmsPage> =
        withContext(Dispatchers.IO) {
            get(Bili.searchUrl(keyword, page, order)).mapCatching { BiliParser.parseSearch(it, source, page).getOrThrow() }
        }

    // B 站的分类编号就是搜索关键词
    suspend fun category(source: VideoSource, typeId: String, page: Int): Result<CmsPage> = search(source, typeId, page)

    // 首页第一排：内置分类的放 B 站热门；从 TVBox 导入的（演唱会、少儿、小学课堂……）热门和它不沾边，
    // 放它第一个分类里播放最多的（按最新发布排试过：多是刚传的伴奏、片段，播放量个位数）
    suspend fun latest(source: VideoSource, page: Int): Result<CmsPage> {
        val first = if (Bili.classListUrl(source.url).isEmpty()) null else categories(source).getOrNull()?.firstOrNull()
        if (first != null) return search(source, first.id, page, "click")
        return withContext(Dispatchers.IO) {
            get(Bili.popularUrl(page)).mapCatching { BiliParser.parsePopular(it, source, page).getOrThrow() }
        }
    }

    // 分类：内置的直接给；导入的从分类清单地址取（取不到退回内置分类，不至于什么都看不了）
    suspend fun categories(source: VideoSource): Result<List<CmsCategory>> {
        val listUrl = Bili.classListUrl(source.url)
        if (listUrl.isEmpty()) return Result.success(BiliParser.defaultCategories())
        categories[listUrl]?.let { return Result.success(it) }
        // 取不到先再试一次：实测偶尔第一次就是取不到（网络抖一下），退回内置分类的话这一整页的分类都不对
        suspend fun fetch() = fetchBytes(listUrl).mapCatching { BiliParser.parseClasses(String(it, Charsets.UTF_8)).getOrThrow() }
        val parsed = fetch().let { if (it.isFailure) fetch() else it }
        parsed.onSuccess { categories[listUrl] = it }
            .onFailure { android.util.Log.w("BiliRepository", "B 站视频源的分类清单取不到（${it.message}），改用内置分类") }
        return Result.success(parsed.getOrElse { BiliParser.defaultCategories() })
    }

    suspend fun detail(source: VideoSource, bvid: String): Result<CmsVideo> = withContext(Dispatchers.IO) {
        get(Bili.viewUrl(bvid)).mapCatching { BiliParser.parseView(it, source).getOrThrow() }
    }

    // 播放用：同步取一集（"bilibili://video/BV号/cid"）的真正视频地址，在播放器的加载线程里调。拿不到抛 IOException（说明是中文）
    fun resolvePlayUrl(episodeUrl: String): String {
        val ref = Bili.parseEpisodeUrl(episodeUrl) ?: throw IOException("B 站视频的地址不对")
        val body = get(Bili.playUrl(ref)).getOrElse { throw IOException(it.message, it) }
        return BiliParser.parsePlay(body).getOrElse { throw IOException(it.message, it) }
    }

    companion object {
        // 和网页一样的浏览器标识（和电脑版用的同一个）
        const val BROWSER_USER_AGENT =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36"
    }
}
