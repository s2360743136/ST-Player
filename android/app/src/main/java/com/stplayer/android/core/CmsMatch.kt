package com.stplayer.android.core

// 换源时比对片名、在别的源的选集里找"同一集"。和电脑版 src/core/cms_api.cpp 的 cms_title_key、cms_episode_number、
// match_cms_episode 逐条一致（两边的观看历史归组、换源对集数结果一样）
object CmsMatch {
    // 片名比对用的"键"：换源时找别的视频源里的同一部、观看历史按片名归到一起都用它。
    // 去掉空白和标点（中英文的都去，如 · ： 【】 《》 ()）、全角字母数字转半角、英文转小写，其余原样：
    // "流浪地球 2" 和 "流浪地球２" 是同一个键；"欢迎来龙餐馆[电影解说]" 和 "欢迎来龙餐馆" 不是（解说不是正片）
    fun titleKey(name: String): String {
        val key = StringBuilder()
        var i = 0
        while (i < name.length) {
            var c = name.codePointAt(i)
            i += Character.charCount(c)
            if (c in 0xFF01..0xFF5E) c -= 0xFEE0  // 全角的字母、数字、括号（ＡＢＣ２（））转半角
            if (c in 'A'.code..'Z'.code) c += 'a'.code - 'A'.code
            if (!isSeparator(c)) key.appendCodePoint(c)
        }
        return key.toString()
    }

    // 比对片名时当成空白、标点去掉的字符
    private fun isSeparator(c: Int): Boolean {
        if (c < 0x80) return !(c in '0'.code..'9'.code || c in 'a'.code..'z'.code || c in 'A'.code..'Z'.code)
        return c == 0x00A0 || c == 0x00B7 ||  // 不换行空格、间隔号 ·
            c in 0x2000..0x206F ||            // 通用标点：各种空格、— ‘’ “” …
            c in 0x3000..0x303F ||            // 中文标点：全角空格、、。《》「」『』【】〔〕
            c in 0xFE30..0xFE4F ||            // 竖排、小号标点
            c == 0xFEFF || c == 0xFFFD
    }

    // 集名里的集数："第01集" → 1、"64" → 64、"EP12" → 12、"第3期" → 3。有"第"字而且后面紧跟数字时取它后面的
    // （"2026第3期" → 3），否则取第一串数字。没有数字（"正片""HD中字"）返回 null
    fun episodeNumber(name: String): Long? {
        // 从 start 开始的第一串数字；最多读 18 位（不会溢出）
        fun digitsFrom(start: Int): Long? {
            var i = start
            while (i < name.length && name[i] !in '0'..'9') i++
            if (i >= name.length) return null
            var value = 0L
            var count = 0
            while (i < name.length && name[i] in '0'..'9' && count < 18) {
                value = value * 10 + (name[i] - '0')
                i++
                count++
            }
            return value
        }
        val at = name.indexOf('第')
        if (at >= 0 && at + 1 < name.length && name[at + 1] in '0'..'9') return digitsFrom(at + 1)
        return digitsFrom(0)
    }

    // 换源时在另一个视频源的选集里找到的"同一集"：index 是下标；exact 为 false 表示按位置猜的
    data class EpisodeMatch(val index: Int, val exact: Boolean)

    // 先按集数对（第64集对第64集），再看集名是不是一样；都对不上时：只有一集的（电影）就是它，
    // 否则按原来的位置 index（第几个），超出范围取最后一集。sourceCount 是原来那条线路一共几集（判断两边都是电影用）。
    // episodes 为空返回 null
    fun matchEpisode(episodes: List<CmsEpisode>, name: String, index: Int, sourceCount: Int): EpisodeMatch? {
        if (episodes.isEmpty()) return null
        episodeNumber(name)?.let { number ->
            val found = episodes.indexOfFirst { episodeNumber(it.name) == number }
            if (found >= 0) return EpisodeMatch(found, true)
        }
        // 没有集数的（"正片""TC抢先版"）：集名一样也算对上
        val key = titleKey(name)
        if (key.isNotEmpty()) {
            val found = episodes.indexOfFirst { titleKey(it.name) == key }
            if (found >= 0) return EpisodeMatch(found, true)
        }
        if (episodes.size == 1) return EpisodeMatch(0, sourceCount <= 1)  // 电影：这边叫"正片"、那边叫"HD中字"
        return EpisodeMatch(index.coerceIn(0, episodes.size - 1), false)
    }
}
