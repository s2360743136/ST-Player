package com.stplayer.android.data

import android.content.Context
import java.net.InetSocketAddress
import java.net.Proxy
import java.net.ProxySelector
import java.net.Socket
import java.net.URI

// 视频源接口（搜索、详情、分类）该直连还是走代理（和电脑版 apps/player/source_routes 一样）：
// 有的接口国内直连一连上就被断开（实测如意主域名、1080、优质、iKun 的搜索接口），走代理才通；它们的视频 CDN 又只认国内 IP。
// 所以按域名选路：先直连，没收到回应（被断开、超时……）或者回 403 就改走代理再试一次；记住每个域名哪条路通
// （要走代理的存起来，过 7 天再先试直连）。视频本身（播放、预下载、测速）一直直连，不经过这里。
// 代理全自动找：手机的系统代理（Wi-Fi 里设的）→ 本机常用的代理端口 7890（Clash for Android）、7897、10809。
// 开着全局 VPN 时所有流量都由 VPN 按它自己的规则分，这里选不了路，也没关系（照常直连）
class SourceRoutes(context: Context) {
    private val prefs = context.getSharedPreferences("sourceRoutes", Context.MODE_PRIVATE)
    @Volatile private var proxyChecked = false
    @Volatile private var proxy: Proxy? = null

    // 这个域名现在该走代理吗：记过要走代理（没过期），而且找得到代理
    fun viaProxy(host: String): Boolean {
        val since = prefs.getLong(host, 0)
        if (since == 0L || System.currentTimeMillis() / 1000 - since > REMEMBER_SECONDS) return false
        return proxy() != null
    }

    // 这次走 viaProxy 那条路收到了回应：记住（直连通了就把以前的代理记录删掉）
    fun succeeded(host: String, viaProxy: Boolean) {
        if (viaProxy) prefs.edit().putLong(host, System.currentTimeMillis() / 1000).apply()
        else if (prefs.contains(host)) prefs.edit().remove(host).apply()
    }

    // 这次走 viaProxy 那条路没收到回应：改记成另一条路。另一条路走得通（直连失败时要有代理）返回 true，调用方再试一次
    fun switchAfterFailure(host: String, viaProxy: Boolean): Boolean {
        if (viaProxy) {
            forget(host)
            resetProxy()  // 代理可能关了：下次重新找
            return true
        }
        if (proxy() == null) return false
        prefs.edit().putLong(host, System.currentTimeMillis() / 1000).apply()  // 先记上：同一个域名后面的请求直接走代理
        return true
    }

    // 直连、代理都不通：不记成要走代理（下次照旧先直连）
    fun forget(host: String) {
        if (prefs.contains(host)) prefs.edit().remove(host).apply()
    }

    // 备用代理（要在后台线程调：可能要试本机端口）。找一次记住；没有为 null
    fun proxy(): Proxy? {
        if (proxyChecked) return proxy
        val system = ProxySelector.getDefault()?.select(URI("https://www.example.com"))?.firstOrNull { it.type() != Proxy.Type.DIRECT }
        proxy = system ?: COMMON_PORTS.firstOrNull { portOpen(it) }?.let { Proxy(Proxy.Type.HTTP, InetSocketAddress("127.0.0.1", it)) }
        proxyChecked = true
        return proxy
    }

    fun resetProxy() {
        proxyChecked = false
        proxy = null
    }

    private fun portOpen(port: Int): Boolean = try {
        Socket().use { it.connect(InetSocketAddress("127.0.0.1", port), PORT_CHECK_MS) }
        true
    } catch (e: Exception) {
        false
    }

    private companion object {
        const val REMEMBER_SECONDS = 7 * 24 * 3600L
        const val PORT_CHECK_MS = 150
        val COMMON_PORTS = listOf(7890, 7897, 10809)  // Clash for Android、Clash Verge、v2rayNG 的默认 HTTP（混合）端口
    }
}
