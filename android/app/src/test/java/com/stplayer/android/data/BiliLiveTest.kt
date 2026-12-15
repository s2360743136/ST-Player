package com.stplayer.android.data

import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.runBlocking
import okhttp3.OkHttpClient
import okhttp3.Request
import org.junit.Test
import java.io.File

// 联网核对 B 站视频源（平时跳过）：设了环境变量 ST_LIVE_BILI（输出文件）才跑。
// 走一遍 B 站的真接口：热门、分类、搜索、详情、取播放地址并读视频开头，导入的主题源；结果写到文件里，和电脑版冒烟程序的结果对照
class BiliLiveTest {
    @Test
    fun live() {
        val out = System.getenv("ST_LIVE_BILI")?.let(::File) ?: return
        // 和 App 里一样：请求自己指定了 User-Agent 就用它，否则用应用自己的
        val http = OkHttpClient.Builder().addInterceptor { chain ->
            val agent = chain.request().tag(CmsRepository.UserAgent::class.java)?.value ?: "ST-Player-Android/test"
            chain.proceed(chain.request().newBuilder().header("User-Agent", agent).build())
        }.build()
        val cms = CmsRepository(http)
        val builtin = VideoSource("s1", "B 站", "bilibili:")
        val themed = VideoSource("s2", "演唱会", "bilibili:https://nos.netease.com/ysf/6496356286589c68f52c2f99c0c674c7.txt")
        val report = StringBuilder()
        fun line(text: String) = report.append(text).append('\n')
        fun page(title: String, result: Result<CmsPage>) = result.fold(
            { p -> line("[成功] $title：${p.videos.size} 部，第 ${p.page} / ${p.pageCount} 页；" +
                p.videos.take(2).joinToString("；") { "${it.id} ${it.name.take(20)} ${it.remarks} ${it.type} ${it.area}" }) },
            { line("[失败] $title：${it.message}") },
        )
        runBlocking {
            // 分类清单（网易云存储上的 txt）直接取三次：看取不取得到、取到的是什么
            repeat(3) { i ->
                val raw = cms.fetchBytes(themed.url.removePrefix("bilibili:"))
                line("取分类清单第 ${i + 1} 次：" + raw.fold({ "${it.size} 字节，开头 ${String(it, Charsets.UTF_8).take(40)}" }, { "失败 ${it.message}" }))
            }
            for (source in listOf(builtin, themed)) {
                val categories = cms.categories(source).getOrThrow()
                line("[成功] ${source.name} 的分类 ${categories.size} 个：${categories.take(5).joinToString("、") { "${it.name}=${it.id}" }}")
                page("${source.name} 首页第一排", cms.latest(source, 1))
                page("${source.name} 分类「${categories.first().name}」", cms.category(source, categories.first().id, 1))
            }
            val search = cms.search(builtin, "周杰伦 演唱会", 1)
            page("搜索「周杰伦 演唱会」", search)
            // 首页那样一下子发 7 个：看会不会被拒
            val categories = cms.categories(builtin).getOrThrow()
            val burst = (listOf(async { cms.latest(builtin, 1) }) + categories.take(6).map { async { cms.category(builtin, it.id, 1) } }).awaitAll()
            line("[${if (burst.all { it.isSuccess }) "成功" else "失败"}] 同时发 7 个请求：失败 ${burst.count { it.isFailure }} 个")
            val first = search.getOrThrow().videos.first()
            val detail = cms.detail(builtin, first.id).getOrThrow()
            line("[成功] 详情：${detail.name.take(20)} 线路 ${detail.lines.map { "${it.name}(${it.episodes.size})" }}")
            val episode = detail.lines.first().episodes.first().url
            val real = cms.bili.resolvePlayUrl(episode)
            line("[成功] 取播放地址：$episode → ${real.take(60)}")
            // 和播放器一样用应用自己的 User-Agent、不带 Referer 读视频开头
            http.newCall(Request.Builder().url(real).header("Range", "bytes=0-1023").build()).execute().use { response ->
                line("[${if (response.code == 206) "成功" else "失败"}] 读视频开头：HTTP ${response.code} ${response.header("Content-Range")}")
            }
            line(cms.detail(builtin, "BV1xx411c7xx").fold({ "[失败] 不存在的视频居然有详情" }, { "[成功] 不存在的视频：${it.message}" }))
        }
        out.writeText(report.toString())
    }
}
