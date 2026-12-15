package com.stplayer.android.core

// TVBox（和它的分支 FongMi、影视仓……）"配置地址"返回的内容拆包装，和电脑版 core/tvbox_config.cpp 同样的规则：
//   - 伪装成图片：一张 JPEG 后面接着"8 个字母数字 + **"，再后面是 base64 的 JSON（饭太硬就是这样）
//   - 整段 base64
//   - 加密的（"2423" 开头的十六进制，AES-CBC）暂不支持，报出来
// 拆完把 TVBox 允许、标准 JSON 不允许的写法（// 和 /* */ 注释、] } 前面多余的逗号）清掉
object TvboxConfig {
    private const val ENCRYPTED = "这份配置是加密的（内容以 2423 开头），暂时不支持，换一个配置地址试试"

    fun unwrap(raw: ByteArray): Result<String> {
        val text = trim(String(raw, Charsets.UTF_8))
        if (text.isEmpty()) return Result.failure(IllegalArgumentException("配置地址返回的内容是空的"))
        if (looksLikeJson(text)) return Result.success(cleanJson(text))
        if (text.startsWith("2423")) return Result.failure(IllegalArgumentException(ENCRYPTED))
        // 伪装成图片：找"8 个字母数字 + **"，后面是 base64。图片的二进制里碰巧也可能有这样的几个字节：挨个试，解出来像 JSON 才算
        for (i in 8 until raw.size - 1) {
            if (raw[i] != '*'.code.toByte() || raw[i + 1] != '*'.code.toByte()) continue
            if (!(i - 8 until i).all { isAlnum(raw[it]) }) continue
            val decoded = base64(String(raw, i + 2, raw.size - i - 2, Charsets.ISO_8859_1)) ?: continue
            val json = trim(String(decoded, Charsets.UTF_8))
            if (looksLikeJson(json)) return Result.success(cleanJson(json))
            if (json.startsWith("2423")) return Result.failure(IllegalArgumentException(ENCRYPTED))
        }
        // 整段 base64
        base64(text)?.let { String(it, Charsets.UTF_8) }?.let(::trim)?.takeIf(::looksLikeJson)?.let { return Result.success(cleanJson(it)) }
        return Result.failure(IllegalArgumentException("认不出这是 TVBox 配置：不是 JSON，也没找到藏在图片里的配置（可能是网页，或者地址填错了）"))
    }

    // 去掉字符串外面的 // 和 /* */ 注释、] 和 } 前面多余的逗号；字符串里的东西（如 "http://…"）原样不动
    fun cleanJson(text: String): String {
        // 第一遍去注释，第二遍去多余的逗号（逗号和后面的括号之间可能隔着注释，先去注释才好看出来）
        val uncommented = StringBuilder(text.length)
        var inString = false
        var escaped = false
        var i = 0
        while (i < text.length) {
            val c = text[i]
            if (inString) {
                uncommented.append(c)
                if (escaped) escaped = false else if (c == '\\') escaped = true else if (c == '"') inString = false
                i++
                continue
            }
            if (c == '/' && i + 1 < text.length && text[i + 1] == '/') {
                while (i < text.length && text[i] != '\n') i++
                uncommented.append('\n')
                i++
                continue
            }
            if (c == '/' && i + 1 < text.length && text[i + 1] == '*') {
                val end = text.indexOf("*/", i + 2)
                i = if (end < 0) text.length else end + 2
                continue
            }
            if (c == '"') inString = true
            uncommented.append(c)
            i++
        }
        val out = StringBuilder(uncommented.length)
        inString = false
        escaped = false
        for ((index, c) in uncommented.withIndex()) {
            if (inString) {
                if (escaped) escaped = false else if (c == '\\') escaped = true else if (c == '"') inString = false
            } else if (c == '"') {
                inString = true
            } else if (c == ',') {
                var next = index + 1
                while (next < uncommented.length && isSpace(uncommented[next])) next++
                if (next < uncommented.length && (uncommented[next] == '}' || uncommented[next] == ']')) continue  // 最后一项后面多出来的逗号
            }
            out.append(c)
        }
        return out.toString()
    }

    private fun isSpace(c: Char) = c == ' ' || c == '\t' || c == '\r' || c == '\n'

    private fun isAlnum(b: Byte): Boolean {
        val c = b.toInt().toChar()
        return c in '0'..'9' || c in 'a'..'z' || c in 'A'..'Z'
    }

    private fun trim(text: String) = text.trim(::isSpace).removePrefix("﻿")

    private fun looksLikeJson(text: String) = text.startsWith("{") || text.startsWith("[")

    // base64 解码：标准和 url 两种字母表都认，中间的空白、换行跳过，末尾的 = 可有可无。有别的字符返回 null
    private fun base64(text: String): ByteArray? {
        val out = java.io.ByteArrayOutputStream(text.length * 3 / 4)
        var buffer = 0
        var bits = 0
        for (c in text) {
            val value = when (c) {
                in 'A'..'Z' -> c - 'A'
                in 'a'..'z' -> c - 'a' + 26
                in '0'..'9' -> c - '0' + 52
                '+', '-' -> 62
                '/', '_' -> 63
                '=' -> break
                else -> if (isSpace(c)) continue else return null
            }
            buffer = (buffer shl 6) or value
            bits += 6
            if (bits >= 8) {
                bits -= 8
                out.write((buffer shr bits) and 0xFF)
            }
        }
        return out.toByteArray()
    }
}
