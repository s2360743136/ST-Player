package com.stplayer.android.data

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.core.content.FileProvider
import com.stplayer.android.BuildConfig
import com.stplayer.android.core.AndroidUpdate
import com.stplayer.android.core.Crypto
import com.stplayer.android.core.UpdateManifest
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.concurrent.TimeUnit

// 应用内检查更新（和电脑版同一套：签名清单 + 直连下载 + 核对 SHA-256）。
// 安卓不许应用自己装应用：下好后交给系统的安装界面，用户点"安装"；第一次要在系统设置里允许 ST-Player 安装应用
class AppUpdater(private val context: Context, private val scope: CoroutineScope, http: OkHttpClient) {
    sealed interface State {
        data object Idle : State
        data object Checking : State
        data class Available(val update: AndroidUpdate, val manual: Boolean) : State
        data class Downloading(val update: AndroidUpdate, val received: Long) : State
        data class Ready(val update: AndroidUpdate, val file: File) : State
        data class Message(val text: String) : State  // 检查结果、出错（手动检查时才显示）
    }

    private val prefs = context.getSharedPreferences("update", Context.MODE_PRIVATE)
    private val http = http.newBuilder().readTimeout(30, TimeUnit.SECONDS).build()
    private val _state = MutableStateFlow<State>(State.Idle)
    val state: StateFlow<State> = _state
    private var job: Job? = null

    // 一天自动查一次（打开应用时调）
    fun checkIfDue() {
        val last = prefs.getLong(KEY_LAST_CHECK, 0)
        val now = System.currentTimeMillis() / 1000
        if (now - last in 0 until DAY_SECONDS) return
        check(manual = false)
    }

    // manual：用户点了"检查更新"——没有新版本、出错都要告诉他
    fun check(manual: Boolean) {
        if (job?.isActive == true) return
        prefs.edit().putLong(KEY_LAST_CHECK, System.currentTimeMillis() / 1000).apply()
        if (manual) _state.value = State.Checking
        job = scope.launch {
            val result = withContext(Dispatchers.IO) { fetchManifest() }
            result.onSuccess { update ->
                _state.value = when {
                    update.versionCode <= BuildConfig.VERSION_CODE ->
                        if (manual) State.Message("已经是最新版本（${BuildConfig.VERSION_NAME}）") else State.Idle
                    !manual && update.version == prefs.getString(KEY_SKIPPED, "") -> State.Idle  // 用户说过跳过这个版本
                    else -> State.Available(update, manual)
                }
            }.onFailure {
                _state.value = if (manual) State.Message(it.message ?: "检查更新失败") else State.Idle
            }
        }
    }

    // 拿更新清单：和账号接口一样先试直连地址，连不上、或者拿回来的不是签名对得上的清单（被拦成网页之类）就换主地址。
    // 安装包最后退回的下载地址按主地址的清单目录算：清单是从直连拿的也一样，直连不通时还有 Cloudflare 这条路
    private fun fetchManifest(): Result<AndroidUpdate> {
        val bases = VaultServers.bases
        if (bases.isEmpty()) return Result.failure(IllegalStateException("这个版本没有配置更新服务器"))
        val primary = bases.last() + MANIFEST_PATH
        val direct = http.newBuilder()
            .connectTimeout(VaultServers.DIRECT_TIMEOUT_SECONDS, TimeUnit.SECONDS)
            .readTimeout(VaultServers.DIRECT_TIMEOUT_SECONDS, TimeUnit.SECONDS)
            .build()
        var index = VaultServers.first()
        var result: Result<AndroidUpdate> = Result.failure(IllegalStateException("检查更新失败"))
        for (attempt in 1..bases.size) {
            val last = attempt == bases.size
            result = try {
                val request = Request.Builder().url(bases[index] + MANIFEST_PATH).header("Cache-Control", "no-cache").build()
                (if (last) http else direct).newCall(request).execute().use { response ->
                    when (response.code) {
                        200 -> UpdateManifest.parse(response.body.string(), primary)
                        404 -> Result.failure(IllegalStateException("服务器上还没有发布过安卓版的更新"))
                        else -> Result.failure(IllegalStateException("服务器暂时连不上（HTTP ${response.code}），请稍后再试"))
                    }
                }
            } catch (e: IOException) {
                Result.failure(IllegalStateException(CmsRepository.networkErrorText(e)))
            }
            if (result.isSuccess) {
                VaultServers.remember(index)
                return result
            }
            if (!last) {
                val next = (index + 1) % bases.size
                VaultServers.logFallback(index, next, result.exceptionOrNull()?.message ?: "")
                index = next
            }
        }
        return result
    }

    fun skip(update: AndroidUpdate) {
        prefs.edit().putString(KEY_SKIPPED, update.version).apply()
        _state.value = State.Idle
    }

    fun dismiss() {
        if (_state.value is State.Downloading) job?.cancel()
        _state.value = State.Idle
    }

    // 下载安装包：先直连地址，不行再换下一个；下完核对大小和 SHA-256，对不上不装
    fun download(update: AndroidUpdate) {
        job?.cancel()
        _state.value = State.Downloading(update, 0)
        job = scope.launch {
            val folder = File(context.cacheDir, "updates").apply { deleteRecursively(); mkdirs() }
            val file = File(folder, "ST-Player-${update.version}.apk")
            var error = "下载失败"
            for ((index, url) in update.urls.withIndex()) {
                val last = index == update.urls.lastIndex
                val ok = withContext(Dispatchers.IO) {
                    try {
                        // 还有地址可换时 10 秒没数据就换下一个（直连不通不用干等半分钟）
                        val client = if (last) http else http.newBuilder().readTimeout(10, TimeUnit.SECONDS).build()
                        client.newCall(Request.Builder().url(url).build()).execute().use { response ->
                            if (response.code != 200) throw IOException("HTTP ${response.code}")
                            val digest = MessageDigest.getInstance("SHA-256")
                            var received = 0L
                            file.outputStream().use { out ->
                                val input = response.body.byteStream()
                                val buffer = ByteArray(64 * 1024)
                                while (isActive) {
                                    val n = input.read(buffer)
                                    if (n < 0) break
                                    received += n
                                    if (received > update.size) throw IOException("下载的安装包比清单里写的大")
                                    out.write(buffer, 0, n)
                                    digest.update(buffer, 0, n)
                                    _state.value = State.Downloading(update, received)
                                }
                            }
                            if (received != update.size || Crypto.hex(digest.digest()) != update.sha256) {
                                throw IOException("下载的安装包和清单对不上（可能下载出错或被人改过）")
                            }
                            true
                        }
                    } catch (e: IOException) {
                        error = e.message ?: "下载失败"
                        false
                    }
                }
                if (ok) {
                    _state.value = State.Ready(update, file)
                    return@launch
                }
            }
            file.delete()
            _state.value = State.Message("更新没下好：$error")
        }
    }

    // 能不能装：安卓 8 起要在系统设置里允许本应用"安装未知应用"
    fun canInstall(): Boolean = Build.VERSION.SDK_INT < Build.VERSION_CODES.O || context.packageManager.canRequestPackageInstalls()

    fun openInstallPermissionSettings() {
        context.startActivity(
            Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${context.packageName}"))
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        )
    }

    // 交给系统安装界面（覆盖安装：签名一样，数据都留着）
    fun install(file: File) {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.files", file)
        context.startActivity(
            Intent(Intent.ACTION_VIEW)
                .setDataAndType(uri, "application/vnd.android.package-archive")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK),
        )
    }

    private companion object {
        const val MANIFEST_PATH = "/update/android-latest.json"
        const val KEY_LAST_CHECK = "lastCheck"
        const val KEY_SKIPPED = "skipped"
        const val DAY_SECONDS = 24L * 60 * 60
    }
}
