package com.stplayer.android.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

// 更新清单：签名和电脑版同一种（.NET 的 ECDsa 签出的 r‖s）。测试用的是临时生成的钥匙，不是正式的那把
class UpdateManifestTest {
    // 电脑版 tests/crypto_primitives_test.cpp 里的那组：.NET 签的 {"version":"9.9.9"}
    private val desktopKey = "4075de47852b5ea78319ebe79af188338b25c722631c2ed453990282b6fe3ae1" +
        "834efaecb8aa30383ff99857a6d2e5b437bc6b747f50c309c31d2ceca950e7e0"
    private val desktopSig = "f274a238c357c2da6087c8c8d92a5ba7eb8ee7d6d3a46a133a923bd981cc8bb9" +
        "abc8711e9d7e44e10acb3f6144dba345d8ad35535af350847e43c8cc1865eea2"

    private val testKey = "e16beb13257de7d9094f05e1955de324c89a29b92305d3196ebf48ff6862be41" +
        "c202d628effd1e771d5f25471c6bf55e5a8e7c822dfc524225050bfb4128dc55"
    private val latest = """{"manifest":"{\"version\":\"0.3.0\",\"versionCode\":3,\"file\":\"ST-Player-android-0.3.0.apk\",\"size\":2736459,\"sha256\":\"63d1bc5aebb808a54d94f63d0b0b2d48c9d74e1b13b9e8a6d6b71f8a0e5c4d3e\",\"notes\":\"· 测试\",\"mirrors\":[\"https://mirror.example.com/update/\",\"http://bad.example/\"]}","signature":"223SF5lkrm9WkxuBeChxvPG972gMWF4E+7RbtkUHAu9E2YkkLVi7tGIuZlONjVONhcTN23vCuRMcHZ2qbU7qog=="}"""

    @Test
    fun verifiesDesktopVector() {
        val data = """{"version":"9.9.9"}""".toByteArray()
        assertTrue(UpdateManifest.verify(desktopKey, data, Crypto.unhex(desktopSig)))
        assertFalse(UpdateManifest.verify(desktopKey, """{"version":"9.9.8"}""".toByteArray(), Crypto.unhex(desktopSig)))
        val bad = Crypto.unhex(desktopSig).also { it[10] = (it[10].toInt() xor 1).toByte() }
        assertFalse(UpdateManifest.verify(desktopKey, data, bad))
    }

    @Test
    fun parsesSignedManifest() {
        val update = UpdateManifest.parse(latest, "https://player.example.com/update/android-latest.json", testKey).getOrThrow()
        assertEquals("0.3.0", update.version)
        assertEquals(3L, update.versionCode)
        assertEquals(2736459L, update.size)
        assertEquals("· 测试", update.notes)
        // http 的直连地址跳过；最后是清单所在的目录
        assertEquals(
            listOf(
                "https://mirror.example.com/update/ST-Player-android-0.3.0.apk",
                "https://player.example.com/update/ST-Player-android-0.3.0.apk",
            ),
            update.urls,
        )
    }

    @Test
    fun embeddedKeyMatchesPublisher() {
        // scripts/publish-update.ps1 -Android -DryRun 用正式私钥签出来的清单：程序里带的公钥必须认它，
        // 否则发出去的更新谁也装不上（换钥匙时这个测试会提醒两边一起改）
        val published = """{"manifest":"{\"version\":\"0.2.0\",\"versionCode\":2,\"file\":\"ST-Player-android-0.2.0.apk\",\"size\":2736459,\"sha256\":\"63d1bc5aebb808a54d94df0601f3e0c357cad6750421c5e762ace9401353800c\",\"notes\":\"测试：只生成清单\",\"date\":\"2026-10-06\"}","signature":"bi63wxH3EhOIGm0LXGOGyb7j0ixp7VXa0TO+MwkYF4H0GyjfbSsEV4TCiHql0QK67S8iqQ1IhXN2uJ4c75omJg=="}"""
        val update = UpdateManifest.parse(published, "https://player.example.com/update/android-latest.json").getOrThrow()
        assertEquals(2L, update.versionCode)
        assertEquals(listOf("https://player.example.com/update/ST-Player-android-0.2.0.apk"), update.urls)
    }

    @Test
    fun rejectsTamperedOrForeignKey() {
        val tampered = latest.replace("0.3.0", "0.3.1")
        assertEquals("更新清单的签名对不上（可能被人改过），为了安全不更新",
            UpdateManifest.parse(tampered, "https://x/update/android-latest.json", testKey).exceptionOrNull()?.message)
        // 程序里带的正式公钥不认测试钥匙签的清单
        assertTrue(UpdateManifest.parse(latest, "https://x/update/android-latest.json").isFailure)
    }
}
