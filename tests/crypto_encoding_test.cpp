#include "crypto/encoding.h"

#include <gtest/gtest.h>

#include <string>

namespace mp::crypto {
namespace {

// 测试用的固定密钥：0, 1, 2, …, 31
Key256 sample_key() {
    Key256 key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(i);
    }
    return key;
}

TEST(CryptoEncodingTest, Hex) {
    const Bytes data = {0x00, 0x0f, 0xa5, 0xff};
    EXPECT_EQ(to_hex(data), "000fa5ff");
    EXPECT_EQ(to_hex({}), "");
}

TEST(CryptoEncodingTest, Base64MatchesRfc4648) {
    EXPECT_EQ(base64_encode(as_bytes("")), "");
    EXPECT_EQ(base64_encode(as_bytes("f")), "Zg==");
    EXPECT_EQ(base64_encode(as_bytes("fo")), "Zm8=");
    EXPECT_EQ(base64_encode(as_bytes("foo")), "Zm9v");
    EXPECT_EQ(base64_encode(as_bytes("foobar")), "Zm9vYmFy");
    // base64url：+ / 换成 - _，不补 =
    const Bytes bytes = {0xfb, 0xff};
    EXPECT_EQ(base64_encode(bytes), "+/8=");
    EXPECT_EQ(base64_encode(bytes, true), "-_8");
}

TEST(CryptoEncodingTest, Base64DecodeIsStrict) {
    EXPECT_EQ(base64_decode("Zm9vYmFy"), Bytes({'f', 'o', 'o', 'b', 'a', 'r'}));
    EXPECT_EQ(base64_decode("Zg=="), Bytes({'f'}));
    EXPECT_EQ(base64_decode("Zg"), Bytes({'f'}));  // 标准写法末尾的 = 可有可无
    EXPECT_EQ(base64_decode("-_8", true), Bytes({0xfb, 0xff}));
    EXPECT_FALSE(base64_decode("Z"));         // 长度不对
    EXPECT_FALSE(base64_decode("Zh=="));      // 补齐位不是 0：同一段数据只能有一种写法
    EXPECT_FALSE(base64_decode("Zm9v!"));     // 不认识的字符
    EXPECT_FALSE(base64_decode("-_8", false));  // url 字符不能混进标准写法
    EXPECT_FALSE(base64_decode("+/8", true));
}

TEST(CryptoEncodingTest, UserKeyFormatIsElevenGroupsOfFive) {
    const std::string text = format_user_key(sample_key());
    ASSERT_EQ(text.size(), 55u + 10u);  // 55 个字符 + 10 个横线
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i % 6 == 5) {
            EXPECT_EQ(text[i], '-') << i;
        } else {
            EXPECT_NE(std::string_view("0123456789ABCDEFGHJKMNPQRSTVWXYZ").find(text[i]), std::string_view::npos) << i;
        }
    }
}

TEST(CryptoEncodingTest, UserKeyRoundTrips) {
    for (int round = 0; round < 50; ++round) {
        const Key256 key = random_key();
        const auto parsed = parse_user_key(format_user_key(key));
        ASSERT_TRUE(parsed) << parsed.error();
        EXPECT_EQ(*parsed, key);
    }
}

TEST(CryptoEncodingTest, UserKeyParsingIsForgiving) {
    const Key256 key = sample_key();
    std::string text = format_user_key(key);
    // 小写、去掉横线、加空格和换行都行
    std::string relaxed;
    for (const char c : text) {
        if (c == '-') {
            relaxed += "  ";
        } else {
            relaxed.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
        }
    }
    relaxed = "\n " + relaxed + "\r\n";
    auto parsed = parse_user_key(relaxed);
    ASSERT_TRUE(parsed) << parsed.error();
    EXPECT_EQ(*parsed, key);

    // 0 写成 O、1 写成 I 或 L 也认（手抄最容易混的几个）
    std::string confusable = text;
    for (char& c : confusable) {
        if (c == '0') {
            c = 'O';
        } else if (c == '1') {
            c = 'l';
        }
    }
    parsed = parse_user_key(confusable);
    ASSERT_TRUE(parsed) << parsed.error();
    EXPECT_EQ(*parsed, key);
}

TEST(CryptoEncodingTest, UserKeyTyposAreDetected) {
    const std::string text = format_user_key(sample_key());
    constexpr std::string_view kAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    // 每个位置换成字母表里的下一个字符：校验必须发现
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '-') {
            continue;
        }
        std::string typo = text;
        typo[i] = kAlphabet[(kAlphabet.find(text[i]) + 1) % kAlphabet.size()];
        EXPECT_FALSE(parse_user_key(typo)) << "位置 " << i;
    }
    // 相邻两个字符写反
    std::string swapped = text;
    std::swap(swapped[0], swapped[1]);
    if (swapped != text) {
        EXPECT_FALSE(parse_user_key(swapped));
    }
}

TEST(CryptoEncodingTest, UserKeyErrorsAreReadable) {
    EXPECT_EQ(parse_user_key("").error(), "请输入密钥");
    EXPECT_EQ(parse_user_key(" - ").error(), "请输入密钥");
    EXPECT_NE(parse_user_key("ABCDE-FGHJK").error().find("现在是 10 个"), std::string::npos);
    EXPECT_NE(parse_user_key("ABCDE-FGHJK-U").error().find("U"), std::string::npos);  // U 不在字母表里
    EXPECT_NE(parse_user_key("ABCDE，FGHJK").error().find("中文"), std::string::npos);
}

TEST(CryptoEncodingTest, ShareLinkRoundTrips) {
    const Key256 key = sample_key();
    const std::string link = make_share_link("https://player.example.com:8443/s/AbCd_1234-xyZ", key);
    EXPECT_EQ(link.find('#'), std::string("https://player.example.com:8443/s/AbCd_1234-xyZ").size());

    const auto parsed = parse_share_text(link);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->share_id, "AbCd_1234-xyZ");
    EXPECT_EQ(parsed->key, key);
    EXPECT_EQ(parsed->code, "");
}

TEST(CryptoEncodingTest, ShareTextFindsLinkAndCode) {
    const Key256 key = sample_key();
    const std::string link = make_share_link("https://player.example.com/s/Sh4reId_09", key);
    // 网盘通行的写法：中文冒号、英文冒号、带空格，提取码大写也认（统一转小写）
    for (const std::string& text : {"链接：" + link + " 提取码：K3M9", "链接: " + link + "\n提取码: k3m9",
                                    "提取码k3m9 " + link, link + "?pwd=k3m9"}) {
        const auto parsed = parse_share_text(text);
        ASSERT_TRUE(parsed) << text;
        EXPECT_EQ(parsed->share_id, "Sh4reId_09") << text;
        EXPECT_EQ(parsed->key, key) << text;
        EXPECT_EQ(parsed->code, "k3m9") << text;
    }
    // 提取码不是正好 4 位就不认，让用户自己填
    const auto five = parse_share_text(link + " 提取码：abcde");
    ASSERT_TRUE(five);
    EXPECT_EQ(five->code, "");
}

TEST(CryptoEncodingTest, ShareTextRejectsBrokenLinks) {
    EXPECT_FALSE(parse_share_text("随便一段话"));
    EXPECT_FALSE(parse_share_text("https://player.example.com/s/Sh4reId_09"));         // 没有 # 后面的密钥
    EXPECT_FALSE(parse_share_text("https://player.example.com/s/Sh4reId_09#abc"));     // 密钥太短
    EXPECT_FALSE(parse_share_text("https://player.example.com/s/short#" + std::string(43, 'A')));  // 编号太短
    // 复制时漏了最后一个字符
    std::string link = make_share_link("https://player.example.com/s/Sh4reId_09", sample_key());
    link.pop_back();
    EXPECT_FALSE(parse_share_text(link));
}

}  // namespace
}  // namespace mp::crypto
