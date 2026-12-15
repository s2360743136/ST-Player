package com.stplayer.android.data

import com.stplayer.android.core.CmsLine
import kotlinx.serialization.Serializable
import java.util.UUID

// 一个视频源（苹果CMS 接口）。id 是本机生成的随机编号，观看记录靠它认源（改名、改地址都不变）。
// 和电脑版同步时就是这四个字段
@Serializable
data class VideoSource(
    val id: String = "",    // 有默认值：同步下来的数据缺字段也能读（缺编号、地址的整条丢掉）
    val name: String = "",
    val url: String = "",
    val enabled: Boolean = true,
)

// 一个直播源：直播列表（m3u 或 txt，一个地址里列着几十上百个频道）的地址。和电脑版同步时就是这四个字段
@Serializable
data class LiveSource(
    val id: String = "",
    val name: String = "",
    val url: String = "",
    val enabled: Boolean = true,
)

// 新视频源的编号：随机 UUID 去掉横线的前 12 位小写十六进制（和电脑版 new_source_id 同样的写法）
fun newSourceId(): String = UUID.randomUUID().toString().replace("-", "").take(12)

// 两个接口地址是不是同一个：忽略首尾空白、大小写、末尾的 /（批量添加去重用）
fun sameSourceUrl(a: String, b: String): Boolean {
    fun normalize(url: String) = url.trim().lowercase().trimEnd('/')
    return normalize(a) == normalize(b)
}

// 接口返回的一部影片
data class CmsVideo(
    val sourceId: String,
    val sourceName: String,
    val id: String,
    val name: String,
    val pic: String = "",
    val remarks: String = "",   // 如"更新至第10集""HD"
    val type: String = "",
    val year: String = "",
    val area: String = "",
    val director: String = "",
    val actor: String = "",
    val content: String = "",   // 简介（去掉了 HTML）
    val time: String = "",      // 更新时间，如 2026-10-06 12:00:00（首页每排按它从新到旧排）
    val lines: List<CmsLine> = emptyList(),
)

// 一页结果。pageCount 为 0 表示接口没说一共几页
data class CmsPage(val videos: List<CmsVideo>, val page: Int, val pageCount: Int)

// 分类：parentId 为空的是大类（电影、连续剧……），片子都挂在小类上
data class CmsCategory(val id: String, val parentId: String, val name: String)
