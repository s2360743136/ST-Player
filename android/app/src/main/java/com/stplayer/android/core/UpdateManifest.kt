package com.stplayer.android.core

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.longOrNull
import java.math.BigInteger
import java.net.URI
import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec

// 安卓版的更新清单（服务器上的 /update/android-latest.json），和电脑版同一种写法、同一把签名钥匙：
// {"manifest": "<一段 JSON 文本>", "signature": "<base64，ECDSA P-256 的 r‖s>"}。
// 签名是发布者用自己电脑上的私钥（scripts/publish-update.ps1 -Android）签的，程序里只带公钥：
// 服务器被人动了手脚，换掉的安装包也装不上
data class AndroidUpdate(
    val version: String,     // 给人看的版本号，如 0.3.0
    val versionCode: Long,   // 比本机的大才算新版本
    val urls: List<String>,  // 安装包地址，按顺序试：先直连（mirrors），最后清单所在的目录
    val size: Long,
    val sha256: String,      // 小写十六进制：下完核对
    val notes: String,
)

object UpdateManifest {
    // 发布者的公钥（ECDSA P-256 的 X、Y 坐标），和电脑版 apps/player/updater.cpp 的 kUpdatePublicKey 是同一把
    const val PUBLIC_KEY = "468e61a82f59b060b1c616cb05bd7eeabdcbc31951cf8bf7081bc959fc5630a9" +
        "60d6adc636cad95bd6dc53f4788dababba95d0ccd5aff9410b858e9327bf3c3c"
    private const val MAX_SIZE = 200L * 1024 * 1024
    private val fileName = Regex("^[A-Za-z0-9][A-Za-z0-9._-]*\\.apk$")

    // 校验并解析。base 是清单自己的地址（最后一个下载地址按它算）。签名不对、内容不全时给出原因
    fun parse(text: String, base: String, publicKey: String = PUBLIC_KEY): Result<AndroidUpdate> {
        val outer = try {
            Json.parseToJsonElement(text) as? JsonObject
        } catch (e: Exception) {
            null
        } ?: return Result.failure(IllegalStateException("服务器给的更新清单格式不对"))
        val manifest = (outer["manifest"] as? JsonPrimitive)?.contentOrNull.orEmpty()
        val signature = try {
            java.util.Base64.getDecoder().decode((outer["signature"] as? JsonPrimitive)?.contentOrNull.orEmpty())
        } catch (e: IllegalArgumentException) {
            null
        }
        if (manifest.isEmpty() || signature == null || !verify(publicKey, manifest.toByteArray(), signature)) {
            return Result.failure(IllegalStateException("更新清单的签名对不上（可能被人改过），为了安全不更新"))
        }
        // 签名对了，内容就是发布者写的；下面的检查防的是发布脚本自己出错
        val info = try {
            Json.parseToJsonElement(manifest) as? JsonObject
        } catch (e: Exception) {
            null
        }
        val version = (info?.get("version") as? JsonPrimitive)?.contentOrNull.orEmpty()
        val code = (info?.get("versionCode") as? JsonPrimitive)?.longOrNull ?: 0
        val file = (info?.get("file") as? JsonPrimitive)?.contentOrNull.orEmpty()
        val size = (info?.get("size") as? JsonPrimitive)?.longOrNull ?: 0
        val sha256 = (info?.get("sha256") as? JsonPrimitive)?.contentOrNull.orEmpty().lowercase()
        if (version.isEmpty() || code <= 0 || !fileName.matches(file) || size !in 1..MAX_SIZE || !Regex("^[0-9a-f]{64}$").matches(sha256)) {
            return Result.failure(IllegalStateException("服务器给的更新清单内容不完整"))
        }
        // 直连地址只认 https 开头、/ 结尾的目录，不对的跳过
        val mirrors = (info?.get("mirrors") as? JsonArray).orEmpty()
            .mapNotNull { (it as? JsonPrimitive)?.contentOrNull }
            .filter { it.startsWith("https://") && it.endsWith("/") && !it.contains('?') && !it.contains('#') }
            .take(4)
            .map { it + file }
        val notes = (info?.get("notes") as? JsonPrimitive)?.contentOrNull.orEmpty().trim()
        return Result.success(AndroidUpdate(version, code, mirrors + URI(base).resolve(file).toString(), size, sha256, notes))
    }

    // ECDSA P-256 + SHA-256 验签。signature 是 r‖s（各 32 字节，.NET 签出来就是这种），Java 要的是 DER，先换一下
    fun verify(publicKeyHex: String, data: ByteArray, signature: ByteArray): Boolean {
        if (signature.size != 64 || publicKeyHex.length != 128) return false
        return try {
            val params = AlgorithmParameters.getInstance("EC").apply { init(ECGenParameterSpec("secp256r1")) }
                .getParameterSpec(ECParameterSpec::class.java)
            val point = ECPoint(BigInteger(publicKeyHex.substring(0, 64), 16), BigInteger(publicKeyHex.substring(64), 16))
            val key = KeyFactory.getInstance("EC").generatePublic(ECPublicKeySpec(point, params))
            Signature.getInstance("SHA256withECDSA").run {
                initVerify(key)
                update(data)
                verify(toDer(signature))
            }
        } catch (e: Exception) {
            false  // 公钥不在曲线上、签名格式不对
        }
    }

    private fun toDer(signature: ByteArray): ByteArray {
        fun integer(bytes: ByteArray): ByteArray {
            var b = bytes.dropWhile { it == 0.toByte() }.toByteArray()
            if (b.isEmpty()) b = byteArrayOf(0)
            if (b[0] < 0) b = byteArrayOf(0) + b  // 最高位是 1 时前面补 0，免得被当成负数
            return byteArrayOf(0x02, b.size.toByte()) + b
        }
        val r = integer(signature.copyOfRange(0, 32))
        val s = integer(signature.copyOfRange(32, 64))
        return byteArrayOf(0x30, (r.size + s.size).toByte()) + r + s
    }
}
