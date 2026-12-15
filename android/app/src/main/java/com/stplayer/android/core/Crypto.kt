package com.stplayer.android.core

import java.io.ByteArrayOutputStream
import java.security.SecureRandom
import java.util.zip.Deflater
import java.util.zip.Inflater
import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

// 和电脑版 src/crypto/primitives.cpp、vault_keys.cpp 一样的加密写法：跟着账号同步的数据（视频源列表、观看记录）
// 在手机上用用户密钥加密后才上传，服务器看不懂。两端必须逐字节一致，测试数据来自电脑版的实测
object Crypto {
    private const val NONCE_SIZE = 12
    private const val TAG_BITS = 128
    private val random = SecureRandom()

    fun hex(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it) }

    fun unhex(text: String): ByteArray = ByteArray(text.length / 2) { text.substring(it * 2, it * 2 + 2).toInt(16).toByte() }

    // HMAC-SHA256。空密钥按 HMAC 的定义等于 32 个 0（Java 的 SecretKeySpec 不收空数组，HKDF 不给盐时就是这种情况）
    fun hmacSha256(key: ByteArray, data: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(if (key.isEmpty()) ByteArray(32) else key, "HmacSHA256"))
        return mac.doFinal(data)
    }

    // HKDF-SHA256（RFC 5869）：从 ikm 派生 length 字节
    fun hkdf(ikm: ByteArray, salt: ByteArray, info: ByteArray, length: Int): ByteArray {
        val prk = hmacSha256(salt, ikm)
        val out = ByteArrayOutputStream()
        var t = ByteArray(0)
        var i = 1
        while (out.size() < length) {
            t = hmacSha256(prk, t + info + byteArrayOf(i.toByte()))
            out.write(t)
            i++
        }
        return out.toByteArray().copyOf(length)
    }

    // AES-256-GCM：结果 = nonce(12) ‖ 密文 ‖ 认证标签(16)。nonce 平时随机，测试时可以固定
    fun seal(key: ByteArray, aad: ByteArray, plain: ByteArray, nonce: ByteArray = ByteArray(NONCE_SIZE).also { random.nextBytes(it) }): ByteArray {
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, SecretKeySpec(key, "AES"), GCMParameterSpec(TAG_BITS, nonce))
        if (aad.isNotEmpty()) cipher.updateAAD(aad)
        return nonce + cipher.doFinal(plain)
    }

    // 解开 seal 的结果：被改过、密钥或认证数据不对都返回 null
    fun unseal(key: ByteArray, aad: ByteArray, sealed: ByteArray): ByteArray? {
        if (sealed.size < NONCE_SIZE + TAG_BITS / 8) return null
        return try {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, SecretKeySpec(key, "AES"), GCMParameterSpec(TAG_BITS, sealed, 0, NONCE_SIZE))
            if (aad.isNotEmpty()) cipher.updateAAD(aad)
            cipher.doFinal(sealed, NONCE_SIZE, sealed.size - NONCE_SIZE)
        } catch (e: AEADBadTagException) {
            null
        }
    }

    // 同步数据用的密钥和认证数据：标签 = "st-player/v1/sync/" + 种类（sources / history），
    // 密钥 = HKDF(用户密钥, 盐为空, info = 标签)，认证数据就是标签本身：一种的密文挪到另一种下面解不开
    private fun syncLabel(kind: String) = "st-player/v1/sync/$kind".toByteArray()

    fun syncKey(userKey: ByteArray, kind: String): ByteArray = hkdf(userKey, ByteArray(0), syncLabel(kind), 32)

    fun sealSync(userKey: ByteArray, kind: String, data: ByteArray, nonce: ByteArray? = null): ByteArray {
        val key = syncKey(userKey, kind)
        return if (nonce == null) seal(key, syncLabel(kind), data) else seal(key, syncLabel(kind), data, nonce)
    }

    fun openSync(userKey: ByteArray, kind: String, sealed: ByteArray): ByteArray? = unseal(syncKey(userKey, kind), syncLabel(kind), sealed)

    // Qt 的 qCompress 格式：4 字节大端的原始长度 + zlib 流（不是裸 deflate、不是 gzip）。电脑版加密前先压一遍
    fun qCompress(data: ByteArray): ByteArray {
        val deflater = Deflater(9)
        deflater.setInput(data)
        deflater.finish()
        val out = ByteArrayOutputStream()
        val n = data.size
        out.write(byteArrayOf((n ushr 24).toByte(), (n ushr 16).toByte(), (n ushr 8).toByte(), n.toByte()))
        val buffer = ByteArray(8192)
        while (!deflater.finished()) out.write(buffer, 0, deflater.deflate(buffer))
        deflater.end()
        return out.toByteArray()
    }

    // 反过来：跳过 4 字节长度头按 zlib 解。解不开返回 null（电脑版这时当作"没有数据"，不报错）
    fun qUncompress(data: ByteArray): ByteArray? {
        if (data.size <= 4) return null
        val inflater = Inflater()
        return try {
            inflater.setInput(data, 4, data.size - 4)
            val out = ByteArrayOutputStream()
            val buffer = ByteArray(8192)
            while (!inflater.finished()) {
                val n = inflater.inflate(buffer)
                if (n == 0 && (inflater.needsInput() || inflater.needsDictionary())) return null  // 数据不完整
                out.write(buffer, 0, n)
            }
            out.toByteArray()
        } catch (e: Exception) {
            null
        } finally {
            inflater.end()
        }
    }
}
