package com.stplayer.android.screenshots

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.junit4.ComposeContentTestRule
import androidx.compose.ui.test.onRoot
import coil3.annotation.ExperimentalCoilApi
import coil3.asImage
import coil3.compose.AsyncImagePreviewHandler
import coil3.compose.LocalAsyncImagePreviewHandler
import com.stplayer.android.core.CmsEpisode
import com.stplayer.android.core.CmsLine
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.ui.AppTheme
import java.io.File

// 界面截图的公共部分：套上应用的主题、海报换成按地址生成的渐变色图（测试里不联网），画完存成 PNG。
// 图片存到 app/build/screenshots/（跑法见 app/build.gradle.kts 的 testOptions）
@OptIn(ExperimentalCoilApi::class)  // 预览出图（AsyncImagePreviewHandler）还是实验接口
object Shots {
    private val dir = File(System.getProperty("screenshots.dir") ?: "build/screenshots").apply { mkdirs() }

    // 海报：按地址算两种颜色，竖着渐变；不同的片子颜色不同，看得出排版
    private val posters = AsyncImagePreviewHandler { request ->
        val seed = request.data.toString().hashCode() * -0x61c88647  // 打散：相邻编号的地址颜色也差得开
        val hue = (seed ushr 1) % 360
        val top = android.graphics.Color.HSVToColor(floatArrayOf(hue.toFloat(), 0.55f, 0.75f))
        val bottom = android.graphics.Color.HSVToColor(floatArrayOf(((hue + 40) % 360).toFloat(), 0.7f, 0.35f))
        val bitmap = Bitmap.createBitmap(300, 420, Bitmap.Config.ARGB_8888)
        Canvas(bitmap).drawRect(0f, 0f, 300f, 420f, Paint().apply {
            shader = LinearGradient(0f, 0f, 0f, 420f, top, bottom, Shader.TileMode.CLAMP)
        })
        bitmap.asImage()
    }

    fun take(rule: ComposeContentTestRule, name: String, content: @Composable () -> Unit) {
        rule.setContent {
            // 预览模式：AsyncImage 不发网络请求，用上面的 posters 出图
            CompositionLocalProvider(LocalInspectionMode provides true, LocalAsyncImagePreviewHandler provides posters) {
                AppTheme {
                    // 和应用里一样由 Scaffold 那层给底色、字的颜色
                    Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) { content() }
                }
            }
        }
        rule.waitForIdle()
        val bitmap = rule.onRoot().captureToImage().asAndroidBitmap()
        File(dir, "$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
    }

    // 假数据：一部剧（带 24 集）
    fun video(i: Int, name: String = SAMPLE_NAMES[i % SAMPLE_NAMES.size], remarks: String = SAMPLE_REMARKS[i % SAMPLE_REMARKS.size]) = CmsVideo(
        sourceId = "s1", sourceName = "如意资源", id = "v$i", name = name, pic = "https://img.example/$i.jpg",
        remarks = remarks, type = "国产剧", year = "2026", area = "大陆", director = "张导演", actor = "演员甲,演员乙,演员丙",
        content = "这是一段简介：一个普通人在一座海边小城里遇到了改变命运的事，故事从一个下雨的夜晚开始，牵出了二十年前的一桩旧案。",
        lines = listOf(CmsLine("如意m3u8", (1..24).map { CmsEpisode("第${it}集", "https://v.example/$i/$it.m3u8") })),
    )

    val SAMPLE_NAMES = listOf("繁花似锦", "长夜将明", "山河故人", "星辰大海之约", "城南旧事", "白日焰火", "风起陇西", "人生大事", "漫长的季节")
    val SAMPLE_REMARKS = listOf("更新至第12集", "HD", "全36集", "第08集", "完结", "HD中字")
}
