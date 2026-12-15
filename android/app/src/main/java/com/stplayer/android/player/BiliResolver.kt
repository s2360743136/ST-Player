package com.stplayer.android.player

import android.net.Uri
import android.os.SystemClock
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.DataSpec
import androidx.media3.datasource.ResolvingDataSource
import com.stplayer.android.core.Bili
import com.stplayer.android.data.BiliRepository
import java.util.concurrent.ConcurrentHashMap

// B 站的一集交给播放器：播放器每次要打开数据（开始播、跳到没缓存的地方重新请求、断线重连）时，
// 把 "bilibili://video/BV号/cid" 换成真正的视频地址（在播放器的加载线程里同步取）。
// B 站给的地址两小时后过期：拿到的地址记着，用到 90 分钟就换个新的；出错重试前 forget() 清掉，下次一定重新取。
// 和电脑版一样（电脑版是解封装那层在请求被拒时换新地址）
@UnstableApi
class BiliResolver(private val bili: BiliRepository) : ResolvingDataSource.Resolver {
    private val cache = ConcurrentHashMap<String, Pair<String, Long>>()  // 一集的地址 → (真正的地址, 取到的时间)

    override fun resolveDataSpec(dataSpec: DataSpec): DataSpec {
        val key = dataSpec.uri.toString()
        if (!Bili.isEpisodeUrl(key)) return dataSpec
        val now = SystemClock.elapsedRealtime()
        val cached = cache[key]
        val real = if (cached != null && now - cached.second < FRESH_MS) {
            cached.first
        } else {
            bili.resolvePlayUrl(key).also { cache[key] = it to now }  // 取不到抛 IOException，播放器报错
        }
        return dataSpec.withUri(Uri.parse(real))
    }

    // 这一集的地址不要了（出错了、要重试）：下次打开重新取
    fun forget(episodeUrl: String) {
        cache.remove(episodeUrl)
    }

    companion object {
        private const val FRESH_MS = 90 * 60 * 1000L  // 地址两小时过期，留半小时余量
    }
}
