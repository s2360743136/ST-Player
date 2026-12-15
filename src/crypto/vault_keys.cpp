#include "crypto/vault_keys.h"

#include <algorithm>

#include "crypto/encoding.h"

namespace mp::crypto {

namespace {

// 各种用途的标签：同一把密钥派生出的东西互不相干，换个用途就算不出来。改了就和已有的文件、服务器上的数据对不上
constexpr std::string_view kKeyCheckLabel = "st-player/v1/key-check";
constexpr std::string_view kOwnerLabel = "st-player/v1/file";
constexpr std::string_view kShareLabel = "st-player/v1/share";
constexpr std::string_view kOwnerNameLabel = "st-player/v1/names";
constexpr std::string_view kShareNameLabel = "st-player/v1/share-name";
constexpr std::string_view kSyncLabelPrefix = "st-player/v1/sync/";  // 后面接数据种类，如 sync/history

// 包装密钥 = HKDF(密钥 + 服务端密钥，盐 = 用途，info = 编号)：两样缺一样都算不出来
Key256 wrapping_key(const Key256& key, std::span<const std::uint8_t> server_secret, std::string_view label,
                    std::string_view id) {
    Bytes ikm(key.begin(), key.end());
    ikm.insert(ikm.end(), server_secret.begin(), server_secret.end());
    Key256 result = hkdf_key(ikm, as_bytes(label), as_bytes(id));
    wipe(ikm);
    return result;
}

// 认证数据 = 用途 + 编号：包好的钥匙被挪到别的文件（或别的分享）下面就解不开
std::string wrap_aad(std::string_view label, std::string_view id) {
    std::string aad(label);
    aad.push_back('\x1f');
    aad.append(id);
    return aad;
}

Bytes wrap(const Key256& key, std::span<const std::uint8_t> server_secret, std::string_view label,
           std::string_view id, const Key256& file_key) {
    Key256 kek = wrapping_key(key, server_secret, label, id);
    Bytes wrapped = seal(kek, as_bytes(wrap_aad(label, id)), file_key);
    wipe(kek);
    return wrapped;
}

std::optional<Key256> unwrap(const Key256& key, std::span<const std::uint8_t> server_secret, std::string_view label,
                             std::string_view id, std::span<const std::uint8_t> wrapped) {
    Key256 kek = wrapping_key(key, server_secret, label, id);
    std::optional<Bytes> plain = unseal(kek, as_bytes(wrap_aad(label, id)), wrapped);
    wipe(kek);
    if (!plain || plain->size() != Key256{}.size()) {
        return std::nullopt;
    }
    Key256 file_key{};
    std::copy(plain->begin(), plain->end(), file_key.begin());
    wipe(*plain);
    return file_key;
}

Bytes seal_name(const Key256& key, std::string_view label, std::string_view name) {
    Key256 name_key = hkdf_key(key, {}, as_bytes(label));
    Bytes sealed = seal(name_key, as_bytes(label), as_bytes(name));
    wipe(name_key);
    return sealed;
}

std::optional<std::string> open_name(const Key256& key, std::string_view label, std::span<const std::uint8_t> sealed) {
    Key256 name_key = hkdf_key(key, {}, as_bytes(label));
    std::optional<Bytes> plain = unseal(name_key, as_bytes(label), sealed);
    wipe(name_key);
    if (!plain) {
        return std::nullopt;
    }
    return std::string(plain->begin(), plain->end());
}

}  // namespace

std::string key_check(const Key256& user_key) { return to_hex(hmac_sha256(user_key, as_bytes(kKeyCheckLabel))); }

Bytes wrap_owner_key(const Key256& user_key, std::span<const std::uint8_t> server_secret, std::string_view file_id,
                     const Key256& file_key) {
    return wrap(user_key, server_secret, kOwnerLabel, file_id, file_key);
}

std::optional<Key256> unwrap_owner_key(const Key256& user_key, std::span<const std::uint8_t> server_secret,
                                       std::string_view file_id, std::span<const std::uint8_t> wrapped) {
    return unwrap(user_key, server_secret, kOwnerLabel, file_id, wrapped);
}

Bytes wrap_share_key(const Key256& share_key, std::span<const std::uint8_t> share_secret, std::string_view share_id,
                     const Key256& file_key) {
    return wrap(share_key, share_secret, kShareLabel, share_id, file_key);
}

std::optional<Key256> unwrap_share_key(const Key256& share_key, std::span<const std::uint8_t> share_secret,
                                       std::string_view share_id, std::span<const std::uint8_t> wrapped) {
    return unwrap(share_key, share_secret, kShareLabel, share_id, wrapped);
}

Bytes seal_owner_name(const Key256& user_key, std::string_view name) {
    return seal_name(user_key, kOwnerNameLabel, name);
}

std::optional<std::string> open_owner_name(const Key256& user_key, std::span<const std::uint8_t> sealed) {
    return open_name(user_key, kOwnerNameLabel, sealed);
}

Bytes seal_share_name(const Key256& share_key, std::string_view name) {
    return seal_name(share_key, kShareNameLabel, name);
}

std::optional<std::string> open_share_name(const Key256& share_key, std::span<const std::uint8_t> sealed) {
    return open_name(share_key, kShareNameLabel, sealed);
}

Bytes seal_sync_data(const Key256& user_key, std::string_view kind, std::string_view data) {
    // 标签 = "st-player/v1/sync/" + 种类：派生密钥和认证数据都按种类分开（和文件名加密同一套写法）
    return seal_name(user_key, std::string(kSyncLabelPrefix) + std::string(kind), data);
}

std::optional<std::string> open_sync_data(const Key256& user_key, std::string_view kind,
                                          std::span<const std::uint8_t> sealed) {
    return open_name(user_key, std::string(kSyncLabelPrefix) + std::string(kind), sealed);
}

}  // namespace mp::crypto
