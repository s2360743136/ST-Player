#include "core/tvbox_config.h"

#include <gtest/gtest.h>

#include <string>

namespace mp {
namespace {

using namespace std::string_literals;  // 带 \x00 的字节串要用 ""s，不然到第一个 0 就截断了

// base64 的 {"sites":[{"key":"a","type":1}]}\n
constexpr std::string_view kSitesBase64 = "eyJzaXRlcyI6W3sia2V5IjoiYSIsInR5cGUiOjF9XX0K";
constexpr std::string_view kSitesJson = R"({"sites":[{"key":"a","type":1}]})";

TEST(TvboxConfigTest, PlainJsonIsCleaned) {
    const auto json = unwrap_tvbox_config(
        "\n{\n"
        "  // 整行注释\n"
        "  \"spider\": \"https://a.example.com/x.jar\", /* 块注释 */\n"
        "  \"sites\": [{\"name\": \"a // 不是注释\"},],\n"
        "}\n");
    ASSERT_TRUE(json.has_value());
    EXPECT_EQ(*json,
              "{\n  \n  \"spider\": \"https://a.example.com/x.jar\", \n"
              "  \"sites\": [{\"name\": \"a // 不是注释\"}]\n}");
}

TEST(TvboxConfigTest, ImageWithBase64Tail) {
    // 一张"图片"（JPEG 开头的几个字节，中间碰巧也有 ** 但前面不是 8 个字母数字），后面接"8 个字母数字 + **" + base64
    std::string raw = "\xFF\xD8\xFF\xE0\x00\x10JFIF\x00**\x01\x02junk"s;
    raw += "Abc12345**";
    raw += kSitesBase64;
    raw += "\n";
    const auto json = unwrap_tvbox_config(raw);
    ASSERT_TRUE(json.has_value()) << json.error();
    EXPECT_EQ(*json, kSitesJson);
}

TEST(TvboxConfigTest, WholeBase64) {
    const auto json = unwrap_tvbox_config(kSitesBase64);
    ASSERT_TRUE(json.has_value());
    EXPECT_EQ(*json, kSitesJson);
}

TEST(TvboxConfigTest, EncryptedAndUnknownAreReported) {
    const auto encrypted = unwrap_tvbox_config("2423abcdef0123");
    ASSERT_FALSE(encrypted.has_value());
    EXPECT_NE(encrypted.error().find("2423"), std::string::npos);
    // 图片里藏的是加密的那种（base64 解出来是 2423…）
    const auto hidden = unwrap_tvbox_config("\xFF\xD8xyzABCDEFGH**MjQyM2FiY2RlZg==");
    ASSERT_FALSE(hidden.has_value());
    EXPECT_NE(hidden.error().find("2423"), std::string::npos);
    EXPECT_FALSE(unwrap_tvbox_config("<!doctype html><html></html>").has_value());
    EXPECT_FALSE(unwrap_tvbox_config("  ").has_value());
}

TEST(TvboxConfigTest, CleanKeepsStringsIntact) {
    EXPECT_EQ(clean_json_text(R"(["a,]", "b\"//c", 1,])"), R"(["a,]", "b\"//c", 1])");
    EXPECT_EQ(clean_json_text("{\"a\": 1, // x\n}"), "{\"a\": 1 \n}");  // 逗号去掉，后面的空格留着
}

}  // namespace
}  // namespace mp
