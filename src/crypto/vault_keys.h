#pragma once

// 加密文件的钥匙怎么包、怎么解：客户端和服务器（server/st_player_server.py）约定的那部分。
//
// - 用户密钥 UK：每个账号一把，在用户电脑上生成，只显示一次，服务器只存它的校验值 key_check。
// - 文件钥匙 FK：每个文件随机一把，真正用来加密内容（见 stpenc.h）。
// - 服务端密钥：服务器按文件（或分享）给的 32 字节，打开文件时必须联网要，服务器借此管权限、有效期、作废。
// - 主人的包装密钥 = HKDF(UK + 服务端密钥)：光有 UK 或光有服务器都算不出来，FK 用它包着存在文件头和服务器上。
// - 分享：分享人随机一把分享密钥 SK（只放在链接的 # 后面），包装密钥 = HKDF(SK + 服务端分享密钥)。
//   分享过期、被取消、文件被作废后，服务器不再给服务端分享密钥，拿着链接也解不开。
// - 文件名用 UK（分享时用 SK）派生的密钥加密后交给服务器保存，服务器看不懂。

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "crypto/primitives.h"

namespace mp::crypto {

// 用户密钥的校验值（64 个十六进制字符）：服务器存它，换电脑输入密钥时用它核对有没有输错。
// 是 HMAC 算出来的，从它反推不出密钥
[[nodiscard]] std::string key_check(const Key256& user_key);

// 主人那份：包 / 解文件钥匙。server_secret 是服务器给的 32 字节，file_id 是文件编号
[[nodiscard]] Bytes wrap_owner_key(const Key256& user_key, std::span<const std::uint8_t> server_secret,
                                   std::string_view file_id, const Key256& file_key);
[[nodiscard]] std::optional<Key256> unwrap_owner_key(const Key256& user_key,
                                                     std::span<const std::uint8_t> server_secret,
                                                     std::string_view file_id, std::span<const std::uint8_t> wrapped);

// 分享那份：share_secret 是服务器给这个分享的 32 字节，share_id 是分享编号
[[nodiscard]] Bytes wrap_share_key(const Key256& share_key, std::span<const std::uint8_t> share_secret,
                                   std::string_view share_id, const Key256& file_key);
[[nodiscard]] std::optional<Key256> unwrap_share_key(const Key256& share_key,
                                                     std::span<const std::uint8_t> share_secret,
                                                     std::string_view share_id, std::span<const std::uint8_t> wrapped);

// 文件名加密：主人的文件列表用 UK，分享出去的用 SK（领取的人能看到是什么文件）
[[nodiscard]] Bytes seal_owner_name(const Key256& user_key, std::string_view name);
[[nodiscard]] std::optional<std::string> open_owner_name(const Key256& user_key, std::span<const std::uint8_t> sealed);
[[nodiscard]] Bytes seal_share_name(const Key256& share_key, std::string_view name);
[[nodiscard]] std::optional<std::string> open_share_name(const Key256& share_key, std::span<const std::uint8_t> sealed);

// 跟着账号同步的数据（视频源列表、观看记录）：用 UK 派生的密钥加密后交给服务器保存，服务器看不懂。
// kind 是数据种类（"sources" / "history"），每种派生各自的密钥并当认证数据：一种的密文挪到另一种下面也解不开
[[nodiscard]] Bytes seal_sync_data(const Key256& user_key, std::string_view kind, std::string_view data);
[[nodiscard]] std::optional<std::string> open_sync_data(const Key256& user_key, std::string_view kind,
                                                        std::span<const std::uint8_t> sealed);

}  // namespace mp::crypto
