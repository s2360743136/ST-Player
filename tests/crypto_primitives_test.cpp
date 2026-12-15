#include "crypto/primitives.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "crypto/encoding.h"

namespace mp::crypto {
namespace {

// 测试向量都来自公开标准，写成十六进制方便和原文对照
Bytes from_hex(std::string_view hex) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
    }
    return out;
}

TEST(CryptoPrimitivesTest, Sha256MatchesFips180Vectors) {
    EXPECT_EQ(to_hex(sha256(as_bytes("abc"))), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(to_hex(sha256({})), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(CryptoPrimitivesTest, HmacMatchesRfc4231Vectors) {
    // 用例 1：20 个 0x0b 作密钥
    const Bytes key1(20, 0x0b);
    EXPECT_EQ(to_hex(hmac_sha256(key1, as_bytes("Hi There"))),
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    // 用例 2：密钥比分组短
    EXPECT_EQ(to_hex(hmac_sha256(as_bytes("Jefe"), as_bytes("what do ya want for nothing?"))),
              "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST(CryptoPrimitivesTest, HkdfMatchesRfc5869Vectors) {
    // 用例 1：有盐、有 info，输出 42 字节（不是 32 的整数倍，覆盖截断）
    const Bytes ikm(22, 0x0b);
    EXPECT_EQ(to_hex(hkdf_sha256(ikm, from_hex("000102030405060708090a0b0c"), from_hex("f0f1f2f3f4f5f6f7f8f9"), 42)),
              "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    // 用例 3：盐和 info 都为空（盐按标准当作 32 个 0）
    EXPECT_EQ(to_hex(hkdf_sha256(ikm, {}, {}, 42)),
              "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
}

// 这一组是用 .NET 的 ECDsa（P-256）临时生成的一把测试密钥签的：和发布脚本 publish-update.ps1 同一套签名方式
constexpr std::string_view kEcdsaTestPublicKey =
    "4075de47852b5ea78319ebe79af188338b25c722631c2ed453990282b6fe3ae1"
    "834efaecb8aa30383ff99857a6d2e5b437bc6b747f50c309c31d2ceca950e7e0";
constexpr std::string_view kEcdsaTestSignature =
    "f274a238c357c2da6087c8c8d92a5ba7eb8ee7d6d3a46a133a923bd981cc8bb9"
    "abc8711e9d7e44e10acb3f6144dba345d8ad35535af350847e43c8cc1865eea2";
constexpr std::string_view kEcdsaTestMessage = R"({"version":"9.9.9"})";

TEST(CryptoPrimitivesTest, EcdsaP256AcceptsSignatureFromDotNet) {
    EXPECT_TRUE(verify_ecdsa_p256(from_hex(kEcdsaTestPublicKey), as_bytes(kEcdsaTestMessage),
                                  from_hex(kEcdsaTestSignature)));
}

TEST(CryptoPrimitivesTest, EcdsaP256RejectsTamperedData) {
    const Bytes key = from_hex(kEcdsaTestPublicKey);
    Bytes signature = from_hex(kEcdsaTestSignature);
    // 清单里改了一个字（版本号 9.9.9 → 9.9.8），签名就对不上
    EXPECT_FALSE(verify_ecdsa_p256(key, as_bytes(R"({"version":"9.9.8"})"), signature));
    signature[10] ^= 0x01;  // 签名本身改了一位
    EXPECT_FALSE(verify_ecdsa_p256(key, as_bytes(kEcdsaTestMessage), signature));
}

TEST(CryptoPrimitivesTest, EcdsaP256RejectsBadKeysAndLengths) {
    const Bytes key = from_hex(kEcdsaTestPublicKey);
    const Bytes signature = from_hex(kEcdsaTestSignature);
    Bytes off_curve = key;
    off_curve[63] ^= 0x01;  // Y 坐标改一位，这个点就不在曲线上了
    EXPECT_FALSE(verify_ecdsa_p256(off_curve, as_bytes(kEcdsaTestMessage), signature));
    EXPECT_FALSE(verify_ecdsa_p256(Bytes(key.begin(), key.begin() + 32), as_bytes(kEcdsaTestMessage), signature));
    EXPECT_FALSE(verify_ecdsa_p256(key, as_bytes(kEcdsaTestMessage), Bytes(signature.begin(), signature.end() - 1)));
    EXPECT_FALSE(verify_ecdsa_p256(key, as_bytes(kEcdsaTestMessage), {}));
}

TEST(CryptoPrimitivesTest, AesGcmMatchesSpecVectors) {
    // 《The Galois/Counter Mode of Operation》测试用例 16：256 位密钥、96 位 IV、带认证数据、明文不是 16 的整数倍
    const Bytes key = from_hex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308");
    const Bytes iv = from_hex("cafebabefacedbaddecaf888");
    const Bytes aad = from_hex("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const Bytes plain = from_hex(
        "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
        "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39");
    AesGcm gcm(std::span<const std::uint8_t, 32>(key.data(), 32));
    Bytes cipher(plain.size());
    std::array<std::uint8_t, kTagSize> tag{};
    gcm.encrypt(std::span<const std::uint8_t, kNonceSize>(iv.data(), kNonceSize), aad, plain, cipher, tag);
    EXPECT_EQ(to_hex(cipher),
              "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
              "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662");
    EXPECT_EQ(to_hex(tag), "76fc6ece0f4e1768cddf8853bb2d551b");

    Bytes decrypted(cipher.size());
    EXPECT_TRUE(gcm.decrypt(std::span<const std::uint8_t, kNonceSize>(iv.data(), kNonceSize), aad, cipher, tag,
                            decrypted));
    EXPECT_EQ(decrypted, plain);
}

TEST(CryptoPrimitivesTest, AesGcmEmptyPlaintextStillAuthenticates) {
    // 用例 13：全 0 密钥和 IV、空明文，只有标签
    const Key256 key{};
    const std::array<std::uint8_t, kNonceSize> iv{};
    AesGcm gcm(key);
    std::array<std::uint8_t, kTagSize> tag{};
    gcm.encrypt(iv, {}, {}, {}, tag);
    EXPECT_EQ(to_hex(tag), "530f8afbc74536b9a963b4f1c4cb738b");
}

TEST(CryptoPrimitivesTest, AesGcmRejectsTamperedData) {
    const Key256 key = random_key();
    const std::array<std::uint8_t, kNonceSize> iv{1, 2, 3};
    const Bytes plain(100, 0x5a);
    AesGcm gcm(key);
    Bytes cipher(plain.size());
    std::array<std::uint8_t, kTagSize> tag{};
    gcm.encrypt(iv, as_bytes("aad"), plain, cipher, tag);

    Bytes out(cipher.size());
    Bytes changed = cipher;
    changed[50] ^= 0x01;  // 密文改一位
    EXPECT_FALSE(gcm.decrypt(iv, as_bytes("aad"), changed, tag, out));
    EXPECT_FALSE(gcm.decrypt(iv, as_bytes("aaD"), cipher, tag, out));  // 认证数据不一样
    std::array<std::uint8_t, kNonceSize> other_iv = iv;
    other_iv[11] = 9;
    EXPECT_FALSE(gcm.decrypt(other_iv, as_bytes("aad"), cipher, tag, out));
    EXPECT_TRUE(gcm.decrypt(iv, as_bytes("aad"), cipher, tag, out));
}

TEST(CryptoPrimitivesTest, SealRoundTripsAndBindsAad) {
    const Key256 key = random_key();
    const Bytes sealed = seal(key, as_bytes("file-1"), as_bytes("秘密内容"));
    EXPECT_EQ(sealed.size(), std::string_view("秘密内容").size() + kSealOverhead);
    const auto opened = unseal(key, as_bytes("file-1"), sealed);
    ASSERT_TRUE(opened);
    EXPECT_EQ(std::string(opened->begin(), opened->end()), "秘密内容");
    // 挪到别的文件名下、换把钥匙、截短，都解不开
    EXPECT_FALSE(unseal(key, as_bytes("file-2"), sealed));
    EXPECT_FALSE(unseal(random_key(), as_bytes("file-1"), sealed));
    EXPECT_FALSE(unseal(key, as_bytes("file-1"), std::span(sealed).first(kSealOverhead - 1)));
    // 同样的内容每次加密结果都不同（随机 nonce）
    EXPECT_NE(seal(key, {}, as_bytes("x")), seal(key, {}, as_bytes("x")));
}

TEST(CryptoPrimitivesTest, RandomKeysDiffer) {
    EXPECT_NE(random_key(), random_key());
}

TEST(CryptoPrimitivesTest, ConstantTimeCompare) {
    EXPECT_TRUE(equal_constant_time(as_bytes("abc"), as_bytes("abc")));
    EXPECT_FALSE(equal_constant_time(as_bytes("abc"), as_bytes("abd")));
    EXPECT_FALSE(equal_constant_time(as_bytes("abc"), as_bytes("abcd")));
    EXPECT_TRUE(equal_constant_time({}, {}));
}

}  // namespace
}  // namespace mp::crypto
