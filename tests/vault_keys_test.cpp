#include "crypto/vault_keys.h"

#include <gtest/gtest.h>

#include <string>

namespace mp::crypto {
namespace {

Bytes secret(std::uint8_t fill) { return Bytes(32, fill); }

TEST(VaultKeysTest, KeyCheckIsStableHexAndDiffersPerKey) {
    const Key256 key = random_key();
    const std::string check = key_check(key);
    EXPECT_EQ(check.size(), 64u);
    EXPECT_EQ(check.find_first_not_of("0123456789abcdef"), std::string::npos);  // 服务器只收小写十六进制
    EXPECT_EQ(key_check(key), check);
    EXPECT_NE(key_check(random_key()), check);
}

TEST(VaultKeysTest, OwnerWrapNeedsUserKeyServerSecretAndFileId) {
    const Key256 user = random_key();
    const Key256 file = random_key();
    const Bytes wrapped = wrap_owner_key(user, secret(1), "file-A", file);
    EXPECT_EQ(wrapped.size(), 32u + kSealOverhead);  // 和服务器约定的长度：60 字节

    const auto unwrapped = unwrap_owner_key(user, secret(1), "file-A", wrapped);
    ASSERT_TRUE(unwrapped);
    EXPECT_EQ(*unwrapped, file);
    // 三样东西缺一样都解不开：别人的密钥、服务器给的不是这个文件的密钥、钥匙被挪到别的文件下
    EXPECT_FALSE(unwrap_owner_key(random_key(), secret(1), "file-A", wrapped));
    EXPECT_FALSE(unwrap_owner_key(user, secret(2), "file-A", wrapped));
    EXPECT_FALSE(unwrap_owner_key(user, secret(1), "file-B", wrapped));
}

TEST(VaultKeysTest, ShareWrapIsSeparateFromOwnerWrap) {
    const Key256 share = random_key();
    const Key256 file = random_key();
    const Bytes wrapped = wrap_share_key(share, secret(3), "share-1", file);
    const auto unwrapped = unwrap_share_key(share, secret(3), "share-1", wrapped);
    ASSERT_TRUE(unwrapped);
    EXPECT_EQ(*unwrapped, file);
    EXPECT_FALSE(unwrap_share_key(share, secret(3), "share-2", wrapped));
    EXPECT_FALSE(unwrap_share_key(share, secret(4), "share-1", wrapped));
    // 用途不同：分享那份不能当主人那份用，反过来也不行
    EXPECT_FALSE(unwrap_owner_key(share, secret(3), "share-1", wrapped));
    EXPECT_FALSE(unwrap_share_key(share, secret(3), "share-1", wrap_owner_key(share, secret(3), "share-1", file)));
}

TEST(VaultKeysTest, NamesRoundTripAndStayPrivate) {
    const Key256 user = random_key();
    const std::string name = "2026 国庆旅行 Vlog.mp4";
    const Bytes sealed = seal_owner_name(user, name);
    EXPECT_EQ(open_owner_name(user, sealed), name);
    EXPECT_FALSE(open_owner_name(random_key(), sealed));
    // 主人的文件名密钥和分享的不通用
    EXPECT_FALSE(open_share_name(user, sealed));
    const Bytes shared = seal_share_name(user, name);
    EXPECT_EQ(open_share_name(user, shared), name);
    EXPECT_FALSE(open_owner_name(user, shared));
    EXPECT_EQ(open_owner_name(user, seal_owner_name(user, "")), "");
}

TEST(VaultKeysTest, SyncDataIsBoundToKind) {
    const Key256 user = random_key();
    const std::string data = R"({"records":[{"name":"光阴之外"}]})";
    const Bytes sealed = seal_sync_data(user, "history", data);
    EXPECT_EQ(open_sync_data(user, "history", sealed), data);
    EXPECT_FALSE(open_sync_data(random_key(), "history", sealed));  // 别人的密钥解不开
    EXPECT_FALSE(open_sync_data(user, "sources", sealed));          // 观看记录的密文冒充成视频源列表也不行
    EXPECT_FALSE(open_owner_name(user, sealed));                    // 和文件名加密互不相通
}

}  // namespace
}  // namespace mp::crypto
