#include "core/url.h"

#include <algorithm>
#include <cctype>

namespace mp {

namespace {

constexpr std::string_view kSchemeSeparator = "://";

bool is_scheme_char(char c) {
    const auto uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '+' || c == '-' || c == '.';
}

// 返回协议名（不含 "://"），不是 URL 时返回空
std::string_view scheme_of(std::string_view text) {
    const auto pos = text.find(kSchemeSeparator);
    // 协议名至少 2 个字符，排除 "C://" 这类盘符写法
    if (pos == std::string_view::npos || pos < 2) {
        return {};
    }
    const std::string_view scheme = text.substr(0, pos);
    if (std::isalpha(static_cast<unsigned char>(scheme.front())) == 0 ||
        !std::all_of(scheme.begin(), scheme.end(), is_scheme_char)) {
        return {};
    }
    return scheme;
}

bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

}  // namespace

bool has_url_scheme(std::string_view text) { return !scheme_of(text).empty(); }

bool is_network_url(std::string_view text) {
    const std::string_view scheme = scheme_of(text);
    return !scheme.empty() && !iequals(scheme, "file");
}

std::string display_name(std::string_view path_or_url) {
    const std::string_view scheme = scheme_of(path_or_url);
    if (scheme.empty()) {
        // 本地路径：取最后一个分隔符之后的部分
        const auto pos = path_or_url.find_last_of("/\\");
        return std::string(pos == std::string_view::npos ? path_or_url : path_or_url.substr(pos + 1));
    }

    std::string_view rest = path_or_url.substr(scheme.size() + kSchemeSeparator.size());
    rest = rest.substr(0, rest.find_first_of("?#"));  // 查询参数和锚点对显示没用

    const auto slash = rest.find('/');
    std::string_view host = rest.substr(0, slash);
    if (const auto at = host.rfind('@'); at != std::string_view::npos) {
        host.remove_prefix(at + 1);  // 不显示账号密码
    }
    std::string_view path = slash == std::string_view::npos ? std::string_view() : rest.substr(slash);
    while (!path.empty() && path.back() == '/') {
        path.remove_suffix(1);
    }
    if (path.empty()) {
        return std::string(host);
    }
    return std::string(path.substr(path.rfind('/') + 1));
}

std::string redact_credentials(std::string_view path_or_url) {
    const std::string_view scheme = scheme_of(path_or_url);
    if (scheme.empty()) {
        return std::string(path_or_url);
    }
    const std::size_t authority_begin = scheme.size() + kSchemeSeparator.size();
    const std::size_t authority_end = std::min(path_or_url.find_first_of("/?#", authority_begin), path_or_url.size());
    const std::string_view authority = path_or_url.substr(authority_begin, authority_end - authority_begin);

    const auto at = authority.rfind('@');
    if (at == std::string_view::npos) {
        return std::string(path_or_url);
    }
    const auto colon = authority.find(':');
    if (colon == std::string_view::npos || colon > at) {
        return std::string(path_or_url);  // 只有用户名没有密码，不用隐藏
    }
    std::string result(path_or_url.substr(0, authority_begin + colon + 1));
    result += "***";
    result += path_or_url.substr(authority_begin + at);
    return result;
}

}  // namespace mp
