package com.stplayer.android.data

import com.stplayer.android.core.Bili
import com.stplayer.android.core.CmsApi
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.IOException
import java.net.Proxy
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.util.concurrent.ConcurrentHashMap

// 访问苹果CMS 接口：最新、分类、分类表、搜索（带搜索联想兜底）、详情。接口数据不缓存，每次都要最新的。
// routes 给了就按域名自动选直连还是走代理（见 SourceRoutes）；不给（单元测试）就照系统设置直接发
class CmsRepository(private val http: OkHttpClient, private val routes: SourceRoutes? = null) {
    private val direct by lazy { http.newBuilder().proxy(Proxy.NO_PROXY).build() }  // 直连：明确不走系统代理
    @Volatile private var proxied: Pair<Proxy, OkHttpClient>? = null                  // 走代理的（代理换了就重建）
    private val categories = ConcurrentHashMap<String, List<CmsCategory>>()  // 接口地址 → 分类表（这次运行里只取一次）
    private val searchForbidden = ConcurrentHashMap.newKeySet<String>()      // 关掉了关键词搜索的接口地址
    // B 站视频源（地址 "bilibili:…"）：下面各个请求在开头分流过去。分类清单和 TVBox 配置一样按域名选路取
    val bili = BiliRepository(http) { url -> fetchBytes(url) }

    suspend fun latest(source: VideoSource, page: Int): Result<CmsPage> =
        if (Bili.isSource(source.url)) bili.latest(source, page)
        else fetchPage(source, CmsApi.requestUrl(source.url, CmsApi.Action.List, page = page))

    suspend fun category(source: VideoSource, typeId: String, page: Int): Result<CmsPage> =
        if (Bili.isSource(source.url)) bili.category(source, typeId, page)
        else fetchPage(source, CmsApi.requestUrl(source.url, CmsApi.Action.Category, typeId, page))

    suspend fun categories(source: VideoSource): Result<List<CmsCategory>> {
        if (Bili.isSource(source.url)) return bili.categories(source)
        categories[source.url]?.let { return Result.success(it) }
        val result = get(CmsApi.requestUrl(source.url, CmsApi.Action.Classes)).mapCatching { CmsParser.parseCategories(it).getOrThrow() }
        result.onSuccess { categories[source.url] = it }  // 只缓存成功的：失败的下次再试
        return result
    }

    // 关键词搜索。接口关掉了关键词搜索的源（如茅台资源）改用网站自带的搜索联想：按片名找到编号（最多 50 部），再按编号分页取详情
    suspend fun search(source: VideoSource, keyword: String, page: Int): Result<CmsPage> {
        if (Bili.isSource(source.url)) return bili.search(source, keyword, page)
        if (source.url in searchForbidden) return searchBySuggest(source, keyword, page)
        val result = fetchPage(source, CmsApi.requestUrl(source.url, CmsApi.Action.Search, keyword, page))
        if (result.exceptionOrNull()?.message == CmsParser.SEARCH_FORBIDDEN) {
            searchForbidden += source.url
            return searchBySuggest(source, keyword, page)
        }
        return result
    }

    private suspend fun searchBySuggest(source: VideoSource, keyword: String, page: Int): Result<CmsPage> {
        val url = CmsApi.suggestUrl(source.url, keyword, SUGGEST_LIMIT)
        if (url.isEmpty()) return Result.failure(CmsError(CmsParser.SEARCH_FORBIDDEN))
        val ids = get(url).getOrNull()?.let { CmsParser.parseSuggestIds(it) }
            ?: return Result.failure(CmsError(CmsParser.SEARCH_FORBIDDEN))
        if (ids.isEmpty()) return Result.success(CmsPage(emptyList(), 1, 1))  // 搜索联想正常，就是没有这个名字的片子
        return fetchPage(source, CmsApi.requestUrl(source.url, CmsApi.Action.Detail, ids.joinToString(","), page))
    }

    suspend fun detail(source: VideoSource, videoId: String): Result<CmsVideo> {
        if (Bili.isSource(source.url)) return bili.detail(source, videoId)
        return fetchPage(source, CmsApi.requestUrl(source.url, CmsApi.Action.Detail, videoId)).mapCatching { page ->
            page.videos.firstOrNull { it.id == videoId } ?: throw CmsError("视频源上没找到这部影片（可能已经删掉了）")
        }
    }

    private suspend fun fetchPage(source: VideoSource, url: String): Result<CmsPage> =
        get(url).mapCatching { CmsParser.parsePage(it, source).getOrThrow() }

    // 发一个 GET。按 routes 先走记下的那条路（默认直连），没收到回应（网络错误）或者回 403 就换另一条路再试一次；
    // 两条路都不通时报直连那次的原因（"可能被拦了"比"连不上代理"有用），也不记成要走代理
    private suspend fun get(url: String): Result<String> = routed(url) { client ->
        fetch(url, client, "application/json", null) { it.string() }
    }

    // 取一段原样的字节（直播列表、TVBox 配置：配置可能伪装成图片，不能当文字解码）。和接口一样按域名选路；
    // userAgent 为空用应用自己的（App 里的 OkHttp 统一加的）
    suspend fun fetchBytes(url: String, userAgent: String? = null): Result<ByteArray> = routed(url) { client ->
        fetch(url, client, "*/*", userAgent) { it.bytes() }
    }

    private suspend fun <T> routed(url: String, fetch: (OkHttpClient) -> Outcome<T>): Result<T> = withContext(Dispatchers.IO) {
        val host = url.toHttpUrlOrNull()?.host ?: return@withContext Result.failure(CmsError("地址不对（要以 http:// 或 https:// 开头）：$url"))
        val routes = routes ?: return@withContext fetch(http).result
        var viaProxy = routes.viaProxy(host)
        var directError: String? = null
        for (attempt in 1..2) {
            val client = if (viaProxy) proxiedClient(routes.proxy()) ?: direct else direct
            val outcome = fetch(client)
            if (!outcome.unreachable) {
                if (outcome.result.isSuccess) routes.succeeded(host, viaProxy)
                return@withContext outcome.result
            }
            if (!viaProxy) directError = outcome.result.exceptionOrNull()?.message
            if (attempt == 1 && routes.switchAfterFailure(host, viaProxy)) {
                android.util.Log.i("CmsRepository", "视频源接口 $host ${if (viaProxy) "走代理" else "直连"}不通，改走${if (viaProxy) "直连" else "代理"}再试")
                viaProxy = !viaProxy
                continue
            }
            if (attempt == 2) routes.forget(host)  // 两条路都不通：下次照旧先直连
            return@withContext Result.failure(CmsError(directError ?: outcome.result.exceptionOrNull()?.message ?: "连不上"))
        }
        Result.failure(CmsError("连不上"))
    }

    // 一次请求的结果；unreachable：没收到回应（网络错误）或者 403，换条路可能就通
    private class Outcome<T>(val result: Result<T>, val unreachable: Boolean)

    private fun <T> fetch(url: String, client: OkHttpClient, accept: String, userAgent: String?, read: (okhttp3.ResponseBody) -> T): Outcome<T> = try {
        val builder = Request.Builder().url(url).header("Accept", accept)
        if (userAgent != null) builder.tag(UserAgent::class.java, UserAgent(userAgent))  // 见 App 里的拦截器：有它就用它
        client.newCall(builder.build()).execute().use { response ->
            when (response.code) {
                200 -> Outcome(Result.success(read(response.body)), false)
                403 -> Outcome(Result.failure(CmsError("${who(accept)}返回 HTTP 403")), true)  // 有的站按出口 IP 拒绝
                else -> Outcome(Result.failure(CmsError("${who(accept)}返回 HTTP ${response.code}")), false)
            }
        }
    } catch (e: IllegalArgumentException) {
        Outcome(Result.failure(CmsError("${who(accept)}地址不对：$url")), false)
    } catch (e: IOException) {
        Outcome(Result.failure(CmsError(networkErrorText(e))), true)
    }

    // 出错文字里说是谁（和电脑版一样：视频源接口说"接口返回 HTTP 404"，取直播列表、配置说"服务器返回 HTTP 404"）
    private fun who(accept: String) = if (accept == "application/json") "接口" else "服务器"

    // 指定这个请求的 User-Agent（App 的拦截器统一加 User-Agent 时看到它就用它）
    class UserAgent(val value: String)

    private fun proxiedClient(proxy: Proxy?): OkHttpClient? {
        proxy ?: return null
        proxied?.let { (current, client) -> if (current == proxy) return client }
        return http.newBuilder().proxy(proxy).build().also { proxied = proxy to it }
    }

    companion object {
        private const val SUGGEST_LIMIT = 50  // 茅台实测最多给 50 条，不能翻页

        fun networkErrorText(e: IOException): String = when (e) {
            is UnknownHostException -> "找不到服务器（域名解析失败），检查一下网络或地址"
            is SocketTimeoutException -> "连接超时，服务器没有响应"
            // 连上就被断开（connection reset、unexpected end of stream）：实测是这个接口国内直连被拦了
            // （如意主域名、1080、优质、iKun 的搜索接口都这样，走代理就通），和电脑版 api_error_text 一样说明
            is java.net.SocketException, is java.io.EOFException ->
                "连接被断开：这个接口国内直连可能被拦了，开着代理（VPN）的话让它给这个接口的域名走代理"
            else -> "连不上服务器：${e.message ?: e.javaClass.simpleName}"
        }
    }
}
