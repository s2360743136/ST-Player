package com.stplayer.android.data

import android.content.Context
import com.stplayer.android.core.CmsMatch

// 跳过片头片尾（和电脑版 EpisodeSkip 一样）：intro 是片头多长（秒），从头放（或者从片头里面接着放）时直接从这里开始；
// outro 是片尾多长，正常往前放到离结尾只剩这么多时放下一集（最后一集照常放完）。都是 0 就是没设置：从头放、放到最后
data class EpisodeSkip(val intro: Double = 0.0, val outro: Double = 0.0) {
    val empty: Boolean get() = intro <= 0.0 && outro <= 0.0
}

// 按剧存在这台手机上（不跟账号同步）：同一部剧按片名分（CmsMatch.titleKey，和观看历史归组一样），所有视频源、所有集通用。
// 存成"片头秒数,片尾秒数"
class EpisodeSkips(context: Context) {
    private val prefs = context.getSharedPreferences("episodeSkip", Context.MODE_PRIVATE)

    fun get(videoName: String): EpisodeSkip {
        val parts = prefs.getString(key(videoName), null)?.split(',') ?: return EpisodeSkip()
        if (parts.size != 2) return EpisodeSkip()
        return EpisodeSkip(parts[0].toDoubleOrNull()?.coerceAtLeast(0.0) ?: 0.0, parts[1].toDoubleOrNull()?.coerceAtLeast(0.0) ?: 0.0)
    }

    // 都是 0 就删掉这部剧的设置
    fun set(videoName: String, skip: EpisodeSkip) {
        prefs.edit().apply {
            if (skip.empty) remove(key(videoName)) else putString(key(videoName), "${skip.intro},${skip.outro}")
        }.apply()
    }

    // 片名全是标点（几乎没有）时用原名
    private fun key(videoName: String) = CmsMatch.titleKey(videoName).ifEmpty { videoName }
}
