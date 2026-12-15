package com.stplayer.android.data

import com.stplayer.android.core.Bili
import com.stplayer.android.core.CmsEpisode
import com.stplayer.android.core.CmsLine
import com.stplayer.android.core.Html
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import java.time.Instant
import java.time.ZoneId

// 解析 B 站接口返回的 JSON（和电脑版 apps/player/bilibili.cpp 的 parse_* 一致，错误文案也一样）。
// B 站的 UP 主、发布年份、播放量、时长放进苹果CMS 的字段里（type / year / area / remarks），
// 海报墙的角标、详情里那一行照常显示，不用另开字段
object BiliParser {
    // 解析成 JSON 对象，接口的 code 不是 0 就返回原因
    private fun root(body: String): Result<JsonObject> {
        val root = CmsParser.parseElement(body) as? JsonObject
            ?: return Result.failure(CmsError("B 站返回的不是接口数据（可能被拦了），过一会儿再试"))
        val code = long(root["code"])
        if (code == 0L) return Result.success(root)
        val message = CmsParser.text(root, "message")
        val reason = when (code) {
            -412L -> "B 站拒绝了请求（访问太频繁），过一会儿再试"
            -404L, 62002L, 62004L -> "这个视频不存在或者看不了了（可能被删掉、设成了不公开）"
            62012L -> "这个视频只有 UP 主自己能看"
            -10403L -> "这个视频要大会员、或者限制了地区，不登录看不了"
            else -> if (message.isEmpty()) "B 站返回错误（$code）" else "B 站返回：$message（$code）"
        }
        return Result.failure(CmsError(reason))
    }

    // 整数字段：数字、数字字符串都认，认不出为 0
    private fun long(value: Any?): Long {
        val primitive = value as? JsonPrimitive ?: return 0
        return primitive.content.trim().toDoubleOrNull()?.toLong() ?: 0
    }

    private fun obj(value: Any?): JsonObject? = value as? JsonObject
    private fun array(value: Any?): JsonArray = value as? JsonArray ?: JsonArray(emptyList())

    // HTTP 状态不是 200 时给人看的原因
    fun httpErrorText(status: Int): String =
        if (status == 412) "B 站拒绝了请求（访问太频繁），过一会儿再试" else "B 站返回 HTTP $status"

    // 匿名访客标识：{"code":0,"data":{"b_3":"…","b_4":"…"}} → "buvid3=…; buvid4=…"；认不出返回空
    fun parseVisitorCookie(body: String): String {
        val data = obj(root(body).getOrNull()?.get("data")) ?: return ""
        val b3 = CmsParser.text(data, "b_3")
        val b4 = CmsParser.text(data, "b_4")
        if (b3.isEmpty()) return ""
        val cookie = "buvid3=${com.stplayer.android.core.CmsApi.percentEncode(b3)}"
        return if (b4.isEmpty()) cookie else "$cookie; buvid4=${com.stplayer.android.core.CmsApi.percentEncode(b4)}"
    }

    // 秒数 → 01:15、1:02:05（和播放页的时间一样的写法）
    private fun clock(seconds: Long): String {
        val h = seconds / 3600
        val m = seconds % 3600 / 60
        val s = seconds % 60
        return if (h > 0) "%d:%02d:%02d".format(h, m, s) else "%02d:%02d".format(m, s)
    }

    // 发布时间（UNIX 秒）→ 年份；没有为空
    private fun yearOf(pubdate: Long): String =
        if (pubdate > 0) Instant.ofEpochSecond(pubdate).atZone(ZoneId.systemDefault()).year.toString() else ""

    private fun video(
        source: VideoSource,
        bvid: String,
        title: String,
        pic: String,
        author: String,
        pubdate: Long,
        views: Long?,
        seconds: Long,
        content: String,
        lines: List<CmsLine> = emptyList(),
    ) = CmsVideo(
        sourceId = source.id,
        sourceName = source.name,
        id = bvid,
        // 搜索结果的标题带关键词高亮（<em class="keyword">）和 &amp; 这类实体
        name = Html.strip(title).replace(Regex("\\s+"), " ").trim(),
        pic = Bili.coverUrl(pic),
        remarks = if (seconds > 0) clock(seconds) else "",
        type = if (author.isEmpty()) "" else "UP主 $author",
        year = yearOf(pubdate),
        area = if (views != null && views >= 0) "播放 ${Bili.formatCount(views)}" else "",
        content = content,
        lines = lines,
    )

    // 搜索（search/type）：一页 20 部，没有播放地址（点开时再取详情）。只要普通视频：偶尔混着课堂（付费课程）这类，没有 BV 号
    fun parseSearch(body: String, source: VideoSource, page: Int): Result<CmsPage> = root(body).mapCatching { root ->
        val data = obj(root["data"])
        val videos = array(data?.get("result")).mapNotNull { element ->
            val item = obj(element) ?: return@mapNotNull null
            val bvid = CmsParser.text(item, "bvid")
            if (CmsParser.text(item, "type") != "video" || !Bili.isBvid(bvid)) return@mapNotNull null
            video(
                source, bvid, CmsParser.text(item, "title"), CmsParser.text(item, "pic"), CmsParser.text(item, "author"),
                long(item["pubdate"]), if (item.containsKey("play")) long(item["play"]) else null,
                Bili.parseDuration(CmsParser.text(item, "duration"))?.toLong() ?: 0,
                Html.strip(CmsParser.text(item, "description")),
            )
        }
        CmsPage(videos, page, long(data?.get("numPages")).toInt())
    }

    // 热门（popular）：不说一共几页，只说还有没有下一页
    fun parsePopular(body: String, source: VideoSource, page: Int): Result<CmsPage> = root(body).mapCatching { root ->
        val data = obj(root["data"])
        val videos = array(data?.get("list")).mapNotNull { element ->
            val item = obj(element) ?: return@mapNotNull null
            val bvid = CmsParser.text(item, "bvid")
            if (!Bili.isBvid(bvid)) return@mapNotNull null
            val stat = obj(item["stat"])
            video(
                source, bvid, CmsParser.text(item, "title"), CmsParser.text(item, "pic"), CmsParser.text(obj(item["owner"]), "name"),
                long(item["pubdate"]), if (stat?.containsKey("view") == true) long(stat["view"]) else null,
                long(item["duration"]), CmsParser.text(item, "desc"),
            )
        }
        val noMore = (data?.get("no_more") as? JsonPrimitive)?.booleanOrNull ?: false
        CmsPage(videos, page, if (noMore) page else page + 1)
    }

    // 视频详情（view）：第一条线路是这个视频自己的分 P（只有一 P 的叫「正片」），点开的就是它；
    // 在合集里的再加一条「合集」，列着合集里的每个视频（每个视频取它的第一 P），能接着往下看
    fun parseView(body: String, source: VideoSource): Result<CmsVideo> = root(body).mapCatching { root ->
        val data = obj(root["data"]) ?: throw CmsError("B 站返回的视频详情不完整")
        val bvid = CmsParser.text(data, "bvid")
        if (!Bili.isBvid(bvid)) throw CmsError("B 站返回的视频详情不完整")
        val pages = array(data["pages"])
        val own = pages.mapNotNull { element ->
            val page = obj(element) ?: return@mapNotNull null
            val cid = long(page["cid"])
            if (cid <= 0) return@mapNotNull null
            val part = CmsParser.text(page, "part")
            val name = when {
                pages.size == 1 -> "正片"
                part.isEmpty() -> "P${long(page["page"])}"
                else -> part
            }
            CmsEpisode(name, Bili.episodeUrl(Bili.EpisodeRef(bvid, cid)))
        }
        val collection = array(obj(data["ugc_season"])?.get("sections")).flatMap { section ->
            array(obj(section)?.get("episodes")).mapNotNull { element ->
                val episode = obj(element) ?: return@mapNotNull null
                val episodeBvid = CmsParser.text(episode, "bvid")
                val cid = long(episode["cid"])
                if (!Bili.isBvid(episodeBvid) || cid <= 0) return@mapNotNull null
                val title = CmsParser.text(episode, "title")
                CmsEpisode(title.ifEmpty { episodeBvid }, Bili.episodeUrl(Bili.EpisodeRef(episodeBvid, cid)))
            }
        }
        val lines = buildList {
            if (own.isNotEmpty()) add(CmsLine(if (pages.size > 1) "分P" else "本视频", own))
            if (collection.size > 1) add(CmsLine("合集", collection))
        }
        if (lines.isEmpty()) throw CmsError("这个视频没有能播放的分 P")
        val stat = obj(data["stat"])
        video(
            source, bvid, CmsParser.text(data, "title"), CmsParser.text(data, "pic"), CmsParser.text(obj(data["owner"]), "name"),
            long(data["pubdate"]), if (stat?.containsKey("view") == true) long(stat["view"]) else null,
            long(data["duration"]), CmsParser.text(data, "desc"), lines,
        )
    }

    // 播放地址（playurl）：mp4 的地址。画质编号 16 是 360P、32 是 480P、64 是 720P、80 是 1080P
    fun parsePlay(body: String): Result<String> = root(body).mapCatching { root ->
        val data = obj(root["data"])
        val url = CmsParser.text(obj(array(data?.get("durl")).firstOrNull()), "url")
        if (!url.startsWith("http")) throw CmsError("B 站没给这个视频的播放地址（可能要登录才能看）")
        url
    }

    // TVBox 的分类清单 {"class":[{"type_name","type_id"}]}：「登陆配置」那项不要。都是大类（只有一层）
    fun parseClasses(body: String): Result<List<CmsCategory>> {
        val root = CmsParser.parseElement(body) as? JsonObject ?: return Result.failure(CmsError("分类清单的内容读不懂"))
        val categories = array(root["class"]).mapNotNull { element ->
            val item = obj(element) ?: return@mapNotNull null
            val id = CmsParser.text(item, "type_id")
            val name = CmsParser.text(item, "type_name")
            if (id.isEmpty() || name.isEmpty() || Bili.isLoginCategory(id, name)) null else CmsCategory(id, "", name)
        }
        return if (categories.isEmpty()) Result.failure(CmsError("分类清单是空的")) else Result.success(categories)
    }

    // 内置分类（视频源地址只写了 "bilibili:" 时用）
    fun defaultCategories(): List<CmsCategory> = Bili.defaultCategories.map { CmsCategory(it.id, "", it.name) }
}
