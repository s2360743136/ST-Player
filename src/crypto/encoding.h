#pragma once

// 密钥、分享链接这些要给人看、让人抄、在网上传的东西怎么写成文字：
// 十六进制、base64、用户密钥的分组写法（带校验）、分享链接和提取码。都是纯计算，不碰系统接口。

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "crypto/primitives.h"

namespace mp::crypto {

[[nodiscard]] std::string to_hex(std::span<const std::uint8_t> data);  // 小写

// base64：url = false 是标准写法（+ / 和补齐的 =，服务器接口用）；
// url = true 是 base64url（- _，不补 =，放在链接里不用转义）
[[nodiscard]] std::string base64_encode(std::span<const std::uint8_t> data, bool url = false);
// 有不认识的字符、长度不对时返回 nullopt。标准写法末尾的 = 可有可无
[[nodiscard]] std::optional<Bytes> base64_decode(std::string_view text, bool url = false);

// ---- 用户密钥的书写形式 ----
// 32 字节的密钥写成 Crockford Base32（数字和大写字母，去掉了容易看混的 I L O U）：
// 前 52 个字符是密钥本身，后 3 个是校验（CRC-32 的低 15 位），一共 55 个字符分成 11 组，
// 如 "7K3QD-M2XPA-…"。抄错一个字符几乎一定能当场发现，不用等到联网核对
inline constexpr int kUserKeyGroups = 11;
inline constexpr int kUserKeyGroupSize = 5;

[[nodiscard]] std::string format_user_key(const Key256& key);
// 解析用户输入的密钥：不区分大小写，空格和横线随便加；O 当 0、I 和 L 当 1（Crockford 的约定）。
// 失败时返回能直接给用户看的原因
[[nodiscard]] std::expected<Key256, std::string> parse_user_key(std::string_view text);

// ---- 分享链接 ----
// 链接 = 服务器给的地址 + "#" + 分享密钥（base64url）。# 后面的部分浏览器不会发给服务器，
// 所以服务器从来拿不到分享密钥，单靠服务器解不开分享的文件
struct ShareLink {
    std::string share_id;  // 服务器上的分享编号
    Key256 key{};          // 分享密钥
    std::string code;      // 提取码（粘贴的文字里带着的话，已转成小写），没有为空
};

[[nodiscard]] std::string make_share_link(std::string_view share_url, const Key256& key);
// 从用户粘贴的文字里找出分享链接和提取码，例如
// "链接：https://player.example.com/s/AbCd1234#Zx…  提取码：k3m9"。找不到完整的链接返回 nullopt
[[nodiscard]] std::optional<ShareLink> parse_share_text(std::string_view text);

}  // namespace mp::crypto
