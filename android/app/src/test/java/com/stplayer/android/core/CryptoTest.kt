package com.stplayer.android.core

import com.stplayer.android.core.Crypto.hex
import com.stplayer.android.core.Crypto.unhex
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

// 测试数据来自移植规格第 7 节：都用电脑版 C++ 实际跑过，安卓版必须算出一模一样的结果才能和电脑同步
class CryptoTest {
    private val key = ByteArray(32) { it.toByte() }  // 0x00..0x1F

    @Test
    fun formatUserKey() {
        assertEquals("000G4-0R40M-30E20-9185G-R38E1-W8124-GK2GA-HC5RR-34D1P-70X3R-FGZMA", UserKey.format(key))
        assertEquals("a00d8d9ec7e24b6c0d50c67a00fafbaa238aedfc28cca89d7359c5d6bb7ffc0f", UserKey.check(key))
    }

    @Test
    fun parseUserKeyVariants() {
        for (text in listOf(
            "000g4-0r40m-30e20-9185g-r38e1-w8124-gk2ga-hc5rr-34d1p-70x3r-fgzma",
            "\n 000g4  0r40m  30e20  9185g  r38e1  w8124  gk2ga  hc5rr  34d1p  70x3r  fgzma\r\n",
            "OOOG4-OR4OM-3OE2O-9l85G-R38El-W8l24-GK2GA-HC5RR-34DlP-7OX3R-FGZMA",
            "oooG4-oR4oM-3oE2o-9I85G-R38EI-W8I24-GK2GA-HC5RR-34DIP-7oX3R-FGZMA",
        )) {
            assertArrayEquals(text, key, UserKey.parse(text).getOrThrow())
        }
    }

    @Test
    fun parseUserKeyErrors() {
        val cases = mapOf(
            "" to "请输入密钥",
            " - " to "请输入密钥",
            "ABCDE-FGHJK" to "密钥应该是 55 个字符（11 组，每组 5 个），现在是 10 个",
            "ABCDE-FGHJK-U" to "密钥里有不该出现的字符「U」：密钥只由数字和字母组成",
            "ABCDE，FGHJK" to "密钥里有中文或全角字符：请切到英文输入法再输入",
            "100G4-0R40M-30E20-9185G-R38E1-W8124-GK2GA-HC5RR-34D1P-70X3R-FGZMA" to "密钥有字符抄错了，请对照保存的密钥逐组核对",
            "000G4-0R40M-30E20-9185G-R38E1-W8124-GK2GA-HC5RR-34D1P-70X3R-FHZMA" to "密钥有字符抄错了，请对照保存的密钥逐组核对",
        )
        for ((text, error) in cases) assertEquals(text, error, UserKey.parse(text).exceptionOrNull()?.message)
    }

    @Test
    fun randomKeysRoundTrip() {
        val random = java.util.Random(42)
        repeat(50) {
            val k = ByteArray(32).also { random.nextBytes(it) }
            assertArrayEquals(k, UserKey.parse(UserKey.format(k)).getOrThrow())
        }
    }

    @Test
    fun primitives() {
        assertEquals("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
            hex(Crypto.hmacSha256(ByteArray(20) { 0x0b }, "Hi There".toByteArray())))
        val ikm = ByteArray(22) { 0x0b }
        assertEquals("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
            hex(Crypto.hkdf(ikm, unhex("000102030405060708090a0b0c"), unhex("f0f1f2f3f4f5f6f7f8f9"), 42)))
        assertEquals("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
            hex(Crypto.hkdf(ikm, ByteArray(0), ByteArray(0), 42)))
        val sealed = Crypto.seal(
            unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308"),
            unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2"),
            unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39"),
            unhex("cafebabefacedbaddecaf888"),
        )
        assertEquals("cafebabefacedbaddecaf888" +
            "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662" +
            "76fc6ece0f4e1768cddf8853bb2d551b", hex(sealed))
        assertEquals("000000000000000000000000530f8afbc74536b9a963b4f1c4cb738b",
            hex(Crypto.seal(ByteArray(32), ByteArray(0), ByteArray(0), ByteArray(12))))
    }

    @Test
    fun syncKeysAndSeal() {
        assertEquals("51154e503331550e946ebfeaa7381fd7cc92feb06be3490f9d31a807ef4e05d9", hex(Crypto.syncKey(key, "history")))
        assertEquals("8a33583980b1ba806ee4e64e29d94d7e319a956d6f4688b4d20ccd7adf54a953", hex(Crypto.syncKey(key, "sources")))
        val sealed = Crypto.sealSync(key, "history", "hello".toByteArray(), unhex("000102030405060708090a0b"))
        assertEquals("AAECAwQFBgcICQoLXemHWUBcvNbiezQ0X4mKbW6DzIR5", java.util.Base64.getEncoder().encodeToString(sealed))
        assertEquals("hello", String(Crypto.openSync(key, "history", sealed)!!))
        assertNull(Crypto.openSync(key, "sources", sealed))  // 换了种类解不开
        val tampered = sealed.copyOf().also { it[14] = (it[14].toInt() xor 1).toByte() }
        assertNull(Crypto.openSync(key, "history", tampered))
    }

    @Test
    fun desktopHistoryBlobOpens() {
        // 电脑版 PUT /sync/history 的 data（固定 nonce）：解开、解压就是这串 JSON
        val data = "AAECAwQFBgcICQoLNYzqKlfLdJTcs+atUonbLYPfhEnIIDGmr1TuokoQliGKzND5aMIqIG/iGqs+X1rrW2jyegJLikTI3fDoqTWmOhFzrh0XQuAj3sQC//IRAdtl26gufxA34QaRVKPO+4miTCk+WrK0oir1S+SMiZLQsW6m36n0o5qjeMlP1VtPyjaTwSYEOkANmK7cQ6pixHcKlWMpvVKxyprfB5paaYqQDjLiD9TRPEMYer++7gYYHOqi3nNCo8mzhOfP7US1PdzB0bJsBwv3WiL7Tdtz6aOncyDGyweQWCc00rasNB1MdNWdMgavbNoqAwmK8TNwRg=="
        val plain = Crypto.openSync(key, "history", java.util.Base64.getDecoder().decode(data))!!
        val json = String(Crypto.qUncompress(plain)!!)
        assertEquals("""{"records":[{"duration":2700.5,"episode":1,"episodeName":"第02集","line":0,"name":"光阴之外","pic":"https://img.example.com/p.jpg","position":1234.25,"source":"a1b2c3d4e5f6","updated":1791273600,"video":"12345"}],"removed":[{"at":1791270000,"source":"a1b2c3d4e5f6","video":"999"}]}""", json)
        assertNull(Crypto.openSync(key, "sources", java.util.Base64.getDecoder().decode(data)))
    }

    @Test
    fun desktopSourcesBlobOpens() {
        val data = "AAAAAAAAAAAAAAAARVAfsJb9x1jllZmHCupYORosfdESTHH+Aa3dTn/zS1v1/qrW76uVH3ZCYh+oraQO/MD2ppP4sUt1YEXGoVMeE0o6KsVWo8rhKrvXXjymHs753oBCW9d+12v1uVUNphTjge9DbY3DoBsEZ/8X5WnMDjnmdrYHkYIB4YH6/5YA1Nz5amp20hHAxkCEkkKtbiTw89Ivx6KRU7WWNCn98ePtwKAdWaY="
        val json = String(Crypto.qUncompress(Crypto.openSync(key, "sources", java.util.Base64.getDecoder().decode(data))!!)!!)
        assertEquals("""{"sources":[{"enabled":true,"id":"a1b2c3d4e5f6","name":"示例源","url":"https://media.example.com/api.php/provide/vod/"}],"updated":1791273600}""", json)
    }

    @Test
    fun qCompressFormat() {
        val json = "x".repeat(287).toByteArray()
        val packed = Crypto.qCompress(json)
        assertEquals("0000011f78da", hex(packed.copyOf(6)))  // 4 字节大端长度 + zlib 头（level 9）
        assertArrayEquals(json, Crypto.qUncompress(packed))
        assertNull(Crypto.qUncompress(byteArrayOf(0, 0, 0, 5, 1, 2, 3)))  // 坏数据当没有
        assertTrue(Crypto.qUncompress(byteArrayOf(0, 0, 0, 0)) == null)
        assertNotEquals(0, packed.size)
    }
}
