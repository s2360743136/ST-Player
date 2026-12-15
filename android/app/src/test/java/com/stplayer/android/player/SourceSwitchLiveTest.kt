package com.stplayer.android.player

import com.stplayer.android.core.CmsMatch
import com.stplayer.android.data.CmsRepository
import com.stplayer.android.data.VideoSource
import kotlinx.coroutines.runBlocking
import okhttp3.OkHttpClient
import org.junit.Test
import java.io.File

// 联网核对换源（平时跳过）：设了环境变量 ST_LIVE_SWITCH（输出文件）才跑。
// 拿真实的视频源搜同名的片子、按集数对上，结果写到文件里，和电脑版冒烟程序的结果对照
class SourceSwitchLiveTest {
    @Test
    fun live() {
        val out = System.getenv("ST_LIVE_SWITCH")?.let(::File) ?: return
        val sources = listOf(
            VideoSource("mt", "茅台资源", "https://caiji.maotai999.vip/api.php/provide/vod/from/mtm3u8/at/josn/"),
            VideoSource("ry", "如意资源", "https://cj.rytvapi.com/api.php/provide/vod/from/rym3u8/"),
            VideoSource("lz", "量子资源", "https://cj.lziapi.com/api.php/provide/vod"),
        )
        val cms = CmsRepository(OkHttpClient())
        val targets = listOf(
            SwitchTarget("丹道至尊", "第64集", 63, 100, "mt", "", 101.0),   // 连续剧：按集数对
            SwitchTarget("欢迎来龙餐馆", "正片", 0, 1, "mt", "", 33.0),     // 电影：这边叫"正片"，那边叫"HD中字"
        )
        val report = StringBuilder()
        runBlocking {
            for (target in targets) {
                report.append("== ${target.name} ${target.episodeName}\n")
                for (source in sources) {
                    val started = System.currentTimeMillis()
                    val page = cms.search(source, target.name, 1)
                    val ms = System.currentTimeMillis() - started
                    page.onFailure { report.append("  ${source.name}：搜不了（${it.message}），$ms 毫秒\n") }
                    page.onSuccess { result ->
                        val matched = result.videos.filter { CmsMatch.titleKey(it.name) == CmsMatch.titleKey(target.name) }
                        if (matched.isEmpty()) report.append("  ${source.name}：没有同名的，$ms 毫秒\n")
                        for (video in matched) {
                            val full = if (video.lines.isNotEmpty()) video else cms.detail(source, video.id).getOrThrow()
                            val request = switchRequest(source, full, target)
                            val episode = request?.let { it.video.lines[it.line].episodes[it.episode] }
                            // 测一下换过去要放的那一集有多快（和换源列表、观看历史挑源用的是同一个）
                            val probeStarted = System.currentTimeMillis()
                            val seconds = episode?.let { SpeedProbe.probe(OkHttpClient(), it.url) }
                            val speed = seconds?.let(::speedText) ?: "测速失败"
                            report.append("  ${source.name}：${full.name} · ${full.remarks} → 第 ${request?.episode} 个（${episode?.name}）从 ${request?.startSeconds} 秒，" +
                                "$ms 毫秒；测速 $speed（${System.currentTimeMillis() - probeStarted} 毫秒）\n")
                        }
                    }
                }
            }
        }
        out.writeText(report.toString())
    }
}
