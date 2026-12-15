#include "core/tvbox_config.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace mp {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

std::string_view trim(std::string_view text) {
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);  // UTF-8 的 BOM
    }
    return text;
}

// base64 解码：标准和 url 两种字母表都认，中间的空白、换行跳过，末尾的 = 可有可无。有别的字符返回空
std::optional<std::string> base64_decode(std::string_view text) {
    std::string out;
    out.reserve(text.size() * 3 / 4);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char c : text) {
        int value = -1;
        if (c >= 'A' && c <= 'Z') {
            value = c - 'A';
        } else if (c >= 'a' && c <= 'z') {
            value = c - 'a' + 26;
        } else if (c >= '0' && c <= '9') {
            value = c - '0' + 52;
        } else if (c == '+' || c == '-') {
            value = 62;
        } else if (c == '/' || c == '_') {
            value = 63;
        } else if (c == '=') {
            break;
        } else if (is_space(c)) {
            continue;
        } else {
            return std::nullopt;
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

bool looks_like_json(std::string_view text) {
    text = trim(text);
    return !text.empty() && (text.front() == '{' || text.front() == '[');
}

constexpr std::string_view kEncrypted = "这份配置是加密的（内容以 2423 开头），暂时不支持，换一个配置地址试试";

}  // namespace

std::string clean_json_text(std::string_view text) {
    // 第一遍去注释，第二遍去多余的逗号（逗号和后面的括号之间可能隔着注释，先去注释才好看出来）
    std::string uncommented;
    uncommented.reserve(text.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (in_string) {
            uncommented.push_back(c);
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
            uncommented.push_back('\n');
            continue;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            const std::size_t end = text.find("*/", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 1;
            continue;
        }
        uncommented.push_back(c);
    }

    std::string out;
    out.reserve(uncommented.size());
    in_string = false;
    escaped = false;
    for (std::size_t i = 0; i < uncommented.size(); ++i) {
        const char c = uncommented[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
        } else if (c == '"') {
            in_string = true;
        } else if (c == ',') {
            std::size_t next = i + 1;
            while (next < uncommented.size() && is_space(uncommented[next])) {
                ++next;
            }
            if (next < uncommented.size() && (uncommented[next] == '}' || uncommented[next] == ']')) {
                continue;  // 最后一项后面多出来的逗号
            }
        }
        out.push_back(c);
    }
    return out;
}

std::expected<std::string, std::string> unwrap_tvbox_config(std::string_view raw) {
    const std::string_view text = trim(raw);
    if (text.empty()) {
        return std::unexpected(std::string("配置地址返回的内容是空的"));
    }
    if (looks_like_json(text)) {
        return clean_json_text(text);
    }
    if (text.starts_with("2423")) {
        return std::unexpected(std::string(kEncrypted));
    }
    // 伪装成图片：找"8 个字母数字 + **"，后面是 base64。图片的二进制里碰巧也可能有这样的几个字节：挨个试，解出来像 JSON 才算
    for (std::size_t i = 8; i + 2 <= raw.size(); ++i) {
        if (raw[i] != '*' || raw[i + 1] != '*') {
            continue;
        }
        bool marker = true;
        for (std::size_t k = i - 8; k < i; ++k) {
            marker = marker && is_alnum(raw[k]);
        }
        if (!marker) {
            continue;
        }
        if (const std::optional<std::string> decoded = base64_decode(trim(raw.substr(i + 2)))) {
            if (looks_like_json(*decoded)) {
                return clean_json_text(trim(*decoded));
            }
            if (trim(*decoded).starts_with("2423")) {
                return std::unexpected(std::string(kEncrypted));
            }
        }
    }
    // 整段 base64
    if (const std::optional<std::string> decoded = base64_decode(text); decoded && looks_like_json(*decoded)) {
        return clean_json_text(trim(*decoded));
    }
    return std::unexpected(std::string("认不出这是 TVBox 配置：不是 JSON，也没找到藏在图片里的配置（可能是网页，或者地址填错了）"));
}

}  // namespace mp
