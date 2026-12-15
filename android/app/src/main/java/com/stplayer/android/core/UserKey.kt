package com.stplayer.android.core

import java.util.zip.CRC32

// 用户密钥的书写形式（和电脑版 src/crypto/encoding.cpp 的 format_user_key / parse_user_key 逐字一致，报错文案也一样）：
// 32 字节写成 Crockford Base32（数字和大写字母，去掉 I L O U）：前 52 个字符是密钥本身（最后补 4 个 0 位），
// 后 3 个是校验（CRC-32 的低 15 位），一共 55 个字符分成 11 组，如 "7K3QD-M2XPA-…"
object UserKey {
    private const val ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
    private const val KEY_CHARS = 52
    private const val TOTAL_CHARS = 55

    fun format(key: ByteArray): String {
        require(key.size == 32)
        val chars = StringBuilder()
        var buffer = 0
        var bits = 0
        for (b in key) {
            buffer = ((buffer shl 8) or (b.toInt() and 0xFF)) and 0xFFFF
            bits += 8
            while (bits >= 5) {
                bits -= 5
                chars.append(ALPHABET[(buffer shr bits) and 31])
            }
        }
        if (bits > 0) chars.append(ALPHABET[(buffer shl (5 - bits)) and 31])  // 最后 1 位数据 + 4 个 0
        val check = checksum(key)
        chars.append(ALPHABET[(check shr 10) and 31]).append(ALPHABET[(check shr 5) and 31]).append(ALPHABET[check and 31])
        val grouped = StringBuilder()
        for ((i, c) in chars.withIndex()) {
            if (i > 0 && i % 5 == 0) grouped.append('-')
            grouped.append(c)
        }
        return grouped.toString()
    }

    // 解析用户输入的密钥：不区分大小写，横线、空格、换行随便加；O 当 0、I 和 L 当 1。失败时给能直接显示的原因
    fun parse(text: String): Result<ByteArray> {
        val values = ArrayList<Int>()
        for (c in text) {
            if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue
            val value = value(c)
            if (value < 0) {
                return Result.failure(IllegalArgumentException(
                    if (c.code >= 0x80) "密钥里有中文或全角字符：请切到英文输入法再输入"
                    else "密钥里有不该出现的字符「$c」：密钥只由数字和字母组成",
                ))
            }
            values += value
        }
        if (values.isEmpty()) return Result.failure(IllegalArgumentException("请输入密钥"))
        if (values.size != TOTAL_CHARS) {
            return Result.failure(IllegalArgumentException("密钥应该是 55 个字符（11 组，每组 5 个），现在是 ${values.size} 个"))
        }
        val key = ByteArray(32)
        var buffer = 0
        var bits = 0
        var count = 0
        for (i in 0 until KEY_CHARS) {
            buffer = ((buffer shl 5) or values[i]) and 0xFFF
            bits += 5
            if (bits >= 8 && count < 32) {
                bits -= 8
                key[count++] = ((buffer shr bits) and 0xFF).toByte()
            }
        }
        val padding = buffer and ((1 shl bits) - 1)  // 剩下的补齐位（应为 4 个 0）
        val check = (values[52] shl 10) or (values[53] shl 5) or values[54]
        if (count != 32 || padding != 0 || check != checksum(key)) {
            return Result.failure(IllegalArgumentException("密钥有字符抄错了，请对照保存的密钥逐组核对"))
        }
        return Result.success(key)
    }

    // 密钥的校验值（服务器存它，用来核对有没有输错）：HMAC-SHA256(密钥, "st-player/v1/key-check") 的小写十六进制
    fun check(key: ByteArray): String = Crypto.hex(Crypto.hmacSha256(key, "st-player/v1/key-check".toByteArray()))

    private fun value(c: Char): Int {
        val upper = if (c in 'a'..'z') c - 32 else c
        return when (upper) {
            'O' -> 0
            'I', 'L' -> 1
            else -> ALPHABET.indexOf(upper)
        }
    }

    private fun checksum(key: ByteArray): Int = (CRC32().apply { update(key) }.value and 0x7FFF).toInt()
}
