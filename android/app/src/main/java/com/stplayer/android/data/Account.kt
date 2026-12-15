package com.stplayer.android.data

import android.content.Context
import android.os.Build
import com.stplayer.android.core.Crypto
import com.stplayer.android.core.UserKey
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import java.io.IOException
import java.net.ConnectException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.MessageDigest
import java.util.concurrent.TimeUnit
import javax.net.ssl.SSLException

// 账号（和电脑版的 Vault 同一个钥匙服务器、同一套接口）：登录、退出、输入用户密钥。
// 令牌、用户密钥用系统密钥库加密保存；密钥读出来要和服务器给的校验值对得上才算数
class Account(context: Context, private val store: SecureStore, http: OkHttpClient) {
    // 接口 20 秒没数据就算失败（和电脑版一样）
    private val http = http.newBuilder().readTimeout(20, TimeUnit.SECONDS).writeTimeout(20, TimeUnit.SECONDS).build()
    // 先试的直连地址用短一点的超时：直连不通多半是连都连不上，8 秒就换主地址（见 VaultServers）
    private val directHttp = this.http.newBuilder()
        .connectTimeout(VaultServers.DIRECT_TIMEOUT_SECONDS, TimeUnit.SECONDS)
        .readTimeout(VaultServers.DIRECT_TIMEOUT_SECONDS, TimeUnit.SECONDS)
        .build()
    private val prefs = context.getSharedPreferences("account", Context.MODE_PRIVATE)
    private val json = Json { ignoreUnknownKeys = true }
    private val _state = MutableStateFlow(readState())
    val state: StateFlow<State> = _state

    data class State(val email: String, val loggedIn: Boolean, val hasKey: Boolean, val keyCheck: String) {
        val canSync: Boolean get() = loggedIn && hasKey
    }

    // 服务器报的错：code 给程序判断（如 sync_conflict），message 给人看
    class ApiError(val status: Int, val code: String, message: String) : Exception(message)

    val email: String get() = _state.value.email

    // ---- 登录、退出 ----

    suspend fun login(email: String, password: String) {
        val device = "${Build.MODEL}（Android）"
        val result = call("POST", "/auth/login", buildJsonObject {
            put("email", email.trim())
            put("password", password)
            put("device", device)
        }, authorized = false)
        val token = (result["token"] as? JsonPrimitive)?.contentOrNull ?: throw ApiError(0, "http", "服务器没给登录令牌")
        val user = result["user"] as? JsonObject
        val serverEmail = (user?.get("email") as? JsonPrimitive)?.contentOrNull ?: email.trim().lowercase()
        store.put(KEY_TOKEN, token)
        prefs.edit().putString(KEY_EMAIL, serverEmail).apply()
        saveKeyCheck(serverEmail, (user?.get("key_check") as? JsonPrimitive)?.contentOrNull)
        _state.value = readState()
    }

    // 退出：先告诉服务器作废令牌（失败无所谓），本机删掉令牌。forgetKey：顺便忘掉这台手机上的密钥
    suspend fun logout(forgetKey: Boolean) {
        try {
            call("POST", "/auth/logout", JsonObject(emptyMap()))
        } catch (e: Exception) {
            // 网络不通也照样退出
        }
        if (forgetKey) store.put(keyName(email), null)
        store.put(KEY_TOKEN, null)
        _state.value = readState()
    }

    // 从服务器刷新这个账号的密钥校验值（可能刚在电脑上设置过密钥）
    suspend fun refresh() {
        if (!_state.value.loggedIn) return
        val user = call("GET", "/me")["user"] as? JsonObject ?: return
        saveKeyCheck(email, (user["key_check"] as? JsonPrimitive)?.contentOrNull)
        _state.value = readState()
    }

    // 输入电脑上保存的用户密钥。判断顺序和文案同电脑版 Vault::enter_key
    suspend fun enterKey(text: String) {
        if (!_state.value.loggedIn) throw ApiError(0, "login", "请先登录")
        val key = UserKey.parse(text).getOrElse { throw ApiError(0, "key", it.message ?: "密钥不对") }
        try {
            refresh()  // 拿最新的校验值
        } catch (e: ApiError) {
            if (e.status == 401) throw e
        }
        val check = _state.value.keyCheck
        if (check.isEmpty()) throw ApiError(0, "no_key", "这个账号还没有设置过密钥：请先在电脑版「账号」里生成密钥，再在这里输入")
        if (UserKey.check(key) != check) throw ApiError(0, "wrong_key", "这把密钥不是这个账号的：请确认登录的账号没错，或者检查有没有抄错")
        store.put(keyName(email), UserKey.format(key))
        _state.value = readState()
    }

    // 本机的用户密钥（和校验值对得上才给）
    fun userKey(): ByteArray? {
        val s = _state.value
        if (s.email.isEmpty() || s.keyCheck.isEmpty()) return null
        val key = store.get(keyName(s.email))?.let { UserKey.parse(it).getOrNull() } ?: return null
        return if (UserKey.check(key) == s.keyCheck) key else null
    }

    // ---- 同步接口 ----

    data class Blob(val rev: Long, val data: ByteArray?)

    // 拉一份：没有数据时 data 为 null；解不开报错（密钥不对）；解压不了当没有数据（和电脑版一样）
    suspend fun syncPull(kind: String): Blob {
        val result = call("GET", "/sync/$kind")
        val rev = (result["rev"] as? JsonPrimitive)?.longOrNull ?: 0
        val data = (result["data"] as? JsonPrimitive)?.contentOrNull ?: return Blob(rev, null)
        val key = userKey() ?: throw ApiError(0, "no_key", "这台手机上没有密钥，或者服务器上的数据坏了")
        val sealed = try {
            java.util.Base64.getDecoder().decode(data)
        } catch (e: IllegalArgumentException) {
            throw ApiError(0, "bad_data", "这台手机上没有密钥，或者服务器上的数据坏了")
        }
        val plain = Crypto.openSync(key, kind, sealed) ?: throw ApiError(0, "bad_key", "解不开服务器上的同步数据（密钥对不上）")
        return Blob(rev, Crypto.qUncompress(plain))
    }

    // 写一份（压缩 → 加密 → base64）。别处先写过（版本号对不上）时抛 code = sync_conflict
    suspend fun syncPush(kind: String, baseRev: Long, data: ByteArray): Long {
        val key = userKey() ?: throw ApiError(0, "no_key", "这台手机上没有密钥")
        val sealed = Crypto.sealSync(key, kind, Crypto.qCompress(data))
        val result = call("PUT", "/sync/$kind", buildJsonObject {
            put("base_rev", baseRev)  // 必须是 JSON 整数
            put("data", java.util.Base64.getEncoder().encodeToString(sealed))  // 标准字母表、带 =、不换行
        })
        return (result["rev"] as? JsonPrimitive)?.longOrNull ?: throw ApiError(0, "http", "服务器没给新版本号")
    }

    // ---- 内部 ----

    private fun readState(): State {
        val email = prefs.getString(KEY_EMAIL, "") ?: ""
        val loggedIn = email.isNotEmpty() && store.get(KEY_TOKEN) != null
        val keyCheck = if (email.isEmpty()) "" else prefs.getString(keyCheckName(email), "") ?: ""
        val hasKey = keyCheck.isNotEmpty() && store.get(keyName(email))?.let { text ->
            UserKey.parse(text).getOrNull()?.let { UserKey.check(it) == keyCheck }
        } == true
        return State(email, loggedIn, hasKey, keyCheck)
    }

    private fun saveKeyCheck(email: String, check: String?) {
        prefs.edit().apply { if (check.isNullOrEmpty()) remove(keyCheckName(email)) else putString(keyCheckName(email), check) }.apply()
    }

    // 每个账号一组（和电脑版一样按邮箱的 SHA-256 前 16 位分组）：换个账号登录，密钥不会串
    private fun group(email: String): String =
        Crypto.hex(MessageDigest.getInstance("SHA-256").digest(email.lowercase().toByteArray())).take(16)

    private fun keyName(email: String) = "vault/accounts/${group(email)}/userKey"
    private fun keyCheckName(email: String) = "vault/accounts/${group(email)}/keyCheck"
    fun syncGroup(): String = group(email)

    // 发一个请求，按电脑版 parse_reply 的规则判断结果。已登录时回 401：作废本机令牌（邮箱、密钥都留着）。
    // 地址按 VaultServers 的先后试：没收到钥匙服务器自己的回应（网络不通，或者回来的不是它的 JSON）就换下一个。
    // 请求可能已经到了服务器只是回应丢了：登录、同步重发一次没有坏处（同步按版本号写，重复的会被认出来）
    private suspend fun call(method: String, path: String, body: JsonObject? = null, authorized: Boolean = true): JsonObject =
        withContext(Dispatchers.IO) {
            val bases = VaultServers.bases
            if (bases.isEmpty()) throw ApiError(0, "no_server", "这个版本没有配置钥匙服务器")
            val token = store.get(KEY_TOKEN)
            var index = VaultServers.first()
            var status = 0
            var text = ""
            var obj: JsonObject? = null
            for (attempt in 1..bases.size) {
                val last = attempt == bases.size
                val builder = Request.Builder().url("${bases[index]}/api/v1$path").header("Content-Type", "application/json")
                if (authorized && token != null) builder.header("Authorization", "Bearer $token")
                val payload = (body ?: JsonObject(emptyMap())).toString().toRequestBody("application/json".toMediaType())
                when (method) {
                    "GET" -> builder.get()
                    "DELETE" -> builder.delete()
                    else -> builder.method(method, payload)
                }
                try {
                    (if (last) http else directHttp).newCall(builder.build()).execute().use {
                        status = it.code
                        text = it.body.string()
                    }
                } catch (e: IOException) {
                    if (last) throw ApiError(0, "network", networkText(e))
                    val next = (index + 1) % bases.size
                    VaultServers.logFallback(index, next, networkText(e))
                    index = next
                    continue
                }
                obj = try {
                    json.parseToJsonElement(text) as? JsonObject
                } catch (e: Exception) {
                    null
                }
                // 回来的不是钥匙服务器的 JSON（被拦成网页、路径没转发到）：还有地址就换下一个
                val ours = (status == 200 && obj != null) || obj?.get("error") != null
                if (!ours && !last) {
                    val next = (index + 1) % bases.size
                    VaultServers.logFallback(index, next, "HTTP $status，不是钥匙服务器的回应")
                    index = next
                    continue
                }
                if (ours) VaultServers.remember(index)
                break
            }
            if (status == 200 && obj != null) return@withContext obj
            if (status == 401 && authorized && token != null) {
                store.put(KEY_TOKEN, null)
                _state.value = readState()
            }
            val code = (obj?.get("error") as? JsonPrimitive)?.contentOrNull
            if (code != null) {
                val message = (obj["message"] as? JsonPrimitive)?.contentOrNull.orEmpty()
                throw ApiError(status, code, message.ifEmpty { "出错了（$code）" })
            }
            throw ApiError(status, "http", "服务器暂时连不上（HTTP $status），请稍后再试")
        }

    private fun networkText(e: IOException): String = when (e) {
        is ConnectException -> "服务器拒绝连接，可能正在维护，请稍后再试"
        is SocketTimeoutException -> "连接超时：网络不通，或者服务器一直没有响应"
        is UnknownHostException -> "找不到服务器：检查网络连接"
        is SSLException -> "安全连接失败（TLS 握手出错），可能被代理或防火墙拦截了"
        else -> "网络错误：${e.message ?: e.javaClass.simpleName}"
    }

    private companion object {
        const val KEY_TOKEN = "vault/token"
        const val KEY_EMAIL = "vault/email"
    }
}
