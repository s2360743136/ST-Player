package com.stplayer.android.data

import android.os.SystemClock
import android.util.Log
import com.stplayer.android.BuildConfig

// 钥匙服务器（账号、同步、检查更新）按先后试的地址，和电脑版 vault_server_urls 一样：
// 直连地址（DIRECT_SERVER_URL，国内不经 Cloudflare，快很多）在前，主地址（SERVER_URL，经 Cloudflare）兜底。
// 没收到钥匙服务器自己的回应（连不上、超时、证书过期、回来的是别人的网页）才换下一个
object VaultServers {
    val bases: List<String> = listOf(BuildConfig.DIRECT_SERVER_URL, BuildConfig.SERVER_URL)
        .map { it.trim().trimEnd('/') }
        .filter { it.isNotEmpty() }
        .distinct()

    // 先试的直连地址 8 秒没动静就换主地址：直连不通多半是连都连不上（端口被封、证书过期），不用等满 20 秒
    const val DIRECT_TIMEOUT_SECONDS = 8L

    // 改走主地址以后，过这么久再从直连试起（网络恢复了、换了网络）
    private const val RETRY_DIRECT_AFTER_MS = 10 * 60 * 1000L

    @Volatile private var preferred = 0
    @Volatile private var preferredSince = 0L

    // 这次先试第几个：上一次连上的那个（直连不通的网络里不用每次都先等直连超时）
    fun first(): Int {
        if (preferred != 0 && SystemClock.elapsedRealtime() - preferredSince > RETRY_DIRECT_AFTER_MS) preferred = 0
        return preferred.coerceIn(0, (bases.size - 1).coerceAtLeast(0))
    }

    // 这个地址回过钥匙服务器自己的回应：之后先试它
    fun remember(index: Int) {
        if (index != preferred) {
            preferred = index
            preferredSince = SystemClock.elapsedRealtime()
        }
    }

    fun logFallback(from: Int, to: Int, why: String) {
        Log.i("VaultServers", "钥匙服务器 ${bases[from]} 连不上（$why），改走 ${bases[to]}")
    }
}
