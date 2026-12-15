#include "crypto/encoding.h"

#include <algorithm>
#include <format>

namespace mp::crypto {

namespace {

constexpr std::string_view kHexDigits = "0123456789abcdef";
constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::string_view kBase64Url = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
// Crockford Base32：去掉了 I L O U，前三个容易和 1 0 看混，U 避免拼出不雅的英文单词
constexpr std::string_view kCrockford = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

constexpr int kKeyChars = 52;      // 256 位密钥补 4 个 0 位 = 260 位 = 52 个字符
constexpr int kChecksumChars = 3;  // 15 位校验
constexpr int kTotalChars = kKeyChars + kChecksumChars;
static_assert(kTotalChars == kUserKeyGroups * kUserKeyGroupSize);
constexpr std::uint32_t kChecksumMask = (1u << (5 * kChecksumChars)) - 1;

// CRC-32（IEEE 802.3，和 zip 里的一样）。只用来发现抄错，不承担安全作用，逐位算就够了
std::uint32_t crc32(std::span<const std::uint8_t> data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const std::uint8_t byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

int base64_value(char c, bool url) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == (url ? '-' : '+')) {
        return 62;
    }
    if (c == (url ? '_' : '/')) {
        return 63;
    }
    return -1;
}

// Crockford Base32 一个字符的值，认不出返回 -1。按约定 O 当 0，I、L 当 1：手抄时最容易写混的几个
int crockford_value(char c) {
    if (c >= 'a' && c <= 'z') {
        c = static_cast<char>(c - 'a' + 'A');
    }
    if (c == 'O') {
        return 0;
    }
    if (c == 'I' || c == 'L') {
        return 1;
    }
    const std::size_t pos = kCrockford.find(c);
    return pos == std::string_view::npos ? -1 : static_cast<int>(pos);
}

bool is_base64url_char(char c) { return base64_value(c, true) >= 0; }
bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// 在文字里找提取码：认"提取码：xxxx"（网盘分享的通行写法）和链接参数"pwd=xxxx"。
// 提取码是 4 个字母或数字，前后不能紧挨着别的字母数字（免得从长串里截一段）
std::string find_share_code(std::string_view text) {
    // "提取码" 和全角冒号的 UTF-8 写法（源码按 UTF-8 编译，这里直接写中文也行，写成转义更不怕编码出错）
    constexpr std::string_view kMarkers[] = {"\xE6\x8F\x90\xE5\x8F\x96\xE7\xA0\x81", "pwd=", "code="};
    constexpr std::string_view kFullWidthColon = "\xEF\xBC\x9A";
    for (const std::string_view marker : kMarkers) {
        for (std::size_t pos = text.find(marker); pos != std::string_view::npos; pos = text.find(marker, pos + 1)) {
            std::size_t i = pos + marker.size();
            while (i < text.size()) {
                if (text[i] == ' ' || text[i] == ':' || text[i] == '\t') {
                    ++i;
                } else if (text.substr(i).starts_with(kFullWidthColon)) {
                    i += kFullWidthColon.size();
                } else {
                    break;
                }
            }
            std::size_t end = i;
            while (end < text.size() && is_alnum(text[end])) {
                ++end;
            }
            if (end - i == 4) {
                std::string code(text.substr(i, 4));
                for (char& c : code) {
                    if (c >= 'A' && c <= 'Z') {
                        c = static_cast<char>(c - 'A' + 'a');
                    }
                }
                return code;
            }
        }
    }
    return {};
}

}  // namespace

std::string to_hex(std::span<const std::uint8_t> data) {
    std::string out;
    out.reserve(data.size() * 2);
    for (const std::uint8_t byte : data) {
        out.push_back(kHexDigits[byte >> 4]);
        out.push_back(kHexDigits[byte & 0x0F]);
    }
    return out;
}

std::string base64_encode(std::span<const std::uint8_t> data, bool url) {
    const std::string_view alphabet = url ? kBase64Url : kBase64;
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 3 <= data.size(); i += 3) {
        const std::uint32_t n = (std::uint32_t{data[i]} << 16) | (std::uint32_t{data[i + 1]} << 8) | data[i + 2];
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
        out.push_back(alphabet[(n >> 6) & 63]);
        out.push_back(alphabet[n & 63]);
    }
    const std::size_t rest = data.size() - i;
    if (rest == 1) {
        const std::uint32_t n = std::uint32_t{data[i]} << 16;
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
        if (!url) {
            out += "==";
        }
    } else if (rest == 2) {
        const std::uint32_t n = (std::uint32_t{data[i]} << 16) | (std::uint32_t{data[i + 1]} << 8);
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
        out.push_back(alphabet[(n >> 6) & 63]);
        if (!url) {
            out.push_back('=');
        }
    }
    return out;
}

std::optional<Bytes> base64_decode(std::string_view text, bool url) {
    if (!url) {
        while (!text.empty() && text.back() == '=') {
            text.remove_suffix(1);
        }
    }
    if (text.size() % 4 == 1) {
        return std::nullopt;  // 每 4 个字符 3 字节，余 1 个字符凑不出一个字节
    }
    Bytes out;
    out.reserve(text.size() * 3 / 4);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char c : text) {
        const int value = base64_value(c, url);
        if (value < 0) {
            return std::nullopt;
        }
        buffer = ((buffer << 6) | static_cast<std::uint32_t>(value)) & 0xFFFFu;  // 最多攒 13 位，留 16 位足够
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((buffer >> bits) & 0xFFu));
        }
    }
    // 末尾凑不满一个字节的是补齐位，必须全是 0：否则同一段数据会有好几种写法
    if ((buffer & ((1u << bits) - 1u)) != 0) {
        return std::nullopt;
    }
    return out;
}

std::string format_user_key(const Key256& key) {
    std::string symbols;
    symbols.reserve(kTotalChars);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const std::uint8_t byte : key) {
        buffer = ((buffer << 8) | byte) & 0xFFFFu;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            symbols.push_back(kCrockford[(buffer >> bits) & 31u]);
        }
    }
    if (bits > 0) {
        symbols.push_back(kCrockford[(buffer << (5 - bits)) & 31u]);  // 最后 1 位补 4 个 0 凑成一个字符
    }
    const std::uint32_t check = crc32(key) & kChecksumMask;
    for (int i = kChecksumChars - 1; i >= 0; --i) {
        symbols.push_back(kCrockford[(check >> (5 * i)) & 31u]);
    }

    std::string out;
    out.reserve(kTotalChars + kUserKeyGroups - 1);
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        if (i > 0 && i % kUserKeyGroupSize == 0) {
            out.push_back('-');
        }
        out.push_back(symbols[i]);
    }
    return out;
}

std::expected<Key256, std::string> parse_user_key(std::string_view text) {
    std::string values;  // 每个字符的 5 位值
    for (const char c : text) {
        if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        const int value = crockford_value(c);
        if (value < 0) {
            if (static_cast<unsigned char>(c) >= 0x80) {
                return std::unexpected(std::string("密钥里有中文或全角字符：请切到英文输入法再输入"));
            }
            return std::unexpected(std::format("密钥里有不该出现的字符「{}」：密钥只由数字和字母组成", c));
        }
        values.push_back(static_cast<char>(value));
    }
    if (values.empty()) {
        return std::unexpected(std::string("请输入密钥"));
    }
    if (values.size() != kTotalChars) {
        return std::unexpected(std::format("密钥应该是 {} 个字符（{} 组，每组 {} 个），现在是 {} 个", kTotalChars,
                                           kUserKeyGroups, kUserKeyGroupSize, values.size()));
    }

    Key256 key{};
    std::size_t out = 0;
    std::uint32_t buffer = 0;
    int bits = 0;
    for (int i = 0; i < kKeyChars; ++i) {
        buffer = ((buffer << 5) | static_cast<std::uint32_t>(values[static_cast<std::size_t>(i)])) & 0xFFFFu;
        bits += 5;
        if (bits >= 8 && out < key.size()) {
            bits -= 8;
            key[out++] = static_cast<std::uint8_t>((buffer >> bits) & 0xFFu);
        }
    }
    std::uint32_t check = 0;
    for (int i = kKeyChars; i < kTotalChars; ++i) {
        check = (check << 5) | static_cast<std::uint32_t>(values[static_cast<std::size_t>(i)]);
    }
    // 补齐的 4 位必须是 0，校验也要对上：两样有一样不对就是抄错了
    const bool padding_ok = (buffer & ((1u << bits) - 1u)) == 0;
    if (!padding_ok || check != (crc32(key) & kChecksumMask)) {
        wipe(key);
        return std::unexpected(std::string("密钥有字符抄错了，请对照保存的密钥逐组核对"));
    }
    return key;
}

std::string make_share_link(std::string_view share_url, const Key256& key) {
    return std::string(share_url) + "#" + base64_encode(key, true);
}

std::optional<ShareLink> parse_share_text(std::string_view text) {
    constexpr std::string_view kPathMarker = "/s/";
    for (std::size_t pos = text.find(kPathMarker); pos != std::string_view::npos;
         pos = text.find(kPathMarker, pos + 1)) {
        const std::size_t id_start = pos + kPathMarker.size();
        std::size_t i = id_start;
        while (i < text.size() && is_base64url_char(text[i])) {
            ++i;
        }
        const std::size_t id_length = i - id_start;
        if (id_length < 8 || id_length > 64 || i >= text.size() || text[i] != '#') {
            continue;
        }
        const std::size_t key_start = ++i;
        while (i < text.size() && is_base64url_char(text[i])) {
            ++i;
        }
        std::optional<Bytes> key = base64_decode(text.substr(key_start, i - key_start), true);
        if (!key || key->size() != 32) {
            continue;
        }
        ShareLink link;
        link.share_id = std::string(text.substr(id_start, id_length));
        std::copy(key->begin(), key->end(), link.key.begin());
        wipe(*key);
        link.code = find_share_code(text);
        return link;
    }
    return std::nullopt;
}

}  // namespace mp::crypto
