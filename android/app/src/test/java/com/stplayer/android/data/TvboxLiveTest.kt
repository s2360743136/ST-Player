package com.stplayer.android.data

import com.stplayer.android.core.LiveList
import kotlinx.coroutines.runBlocking
import okhttp3.OkHttpClient
import org.junit.Test
import java.io.File

// 联网核对 TVBox 导入（平时跳过）：设了环境变量 ST_LIVE_TVBOX（输出文件）才跑。
// 拿真实的配置地址（饭太硬：图片伪装 + base64）走一遍取配置 → 解析 → 取每个直播列表，结果写到文件里，和电脑版冒烟程序的结果对照
class TvboxLiveTest {
    @Test
    fun live() {
        val out = System.getenv("ST_LIVE_TVBOX")?.let(::File) ?: return
        // 和 App 里一样：请求自己指定了 User-Agent 就用它
        val http = OkHttpClient.Builder().addInterceptor { chain ->
            val agent = chain.request().tag(CmsRepository.UserAgent::class.java)?.value ?: "ST-Player-Android/test"
            chain.proceed(chain.request().newBuilder().header("User-Agent", agent).build())
        }.build()
        val cms = CmsRepository(http)
        val report = StringBuilder()
        runBlocking {
            val url = TvboxImport.normalizeUrl("www.饭太硬.net/tv")
            val body = cms.fetchBytes(url, TvboxImport.CONFIG_USER_AGENT).getOrThrow()
            val result = TvboxImport.parse(body, url).getOrThrow()
            report.append("tvbox: ${body.size} bytes, sources=${result.sources.size} lives=${result.lives.size} ")
                .append("plugin_sites=${result.pluginSites} plugin_lives=${result.pluginLives} depots=${result.depots.size}\n")
            for (live in result.lives) {
                val list = cms.fetchBytes(live.url).map { LiveList.parse(String(it, Charsets.UTF_8)) }
                report.append("  ${live.name}：").append(
                    list.fold({ groups -> "${groups.size} 个分组、${groups.sumOf { it.channels.size }} 个频道" }, { "取不到（${it.message}）" }),
                ).append('\n')
            }
        }
        out.writeText(report.toString())
    }
}
