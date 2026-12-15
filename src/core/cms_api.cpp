#include "core/cms_api.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace mp {

namespace {

// 标准的接口路径。用户只填到域名时补上它
constexpr std::string_view kApiPath = "/api.php/provide/vod";

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool contains_icase(std::string_view text, std::string_view needle) {
    if (needle.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i + needle.size() <= text.size(); ++i) {
        bool same = true;
        for (std::size_t j = 0; j < needle.size() && same; ++j) {
            same = ascii_lower(text[i + j]) == ascii_lower(needle[j]);
        }
        if (same) {
            return true;
        }
    }
    return false;
}

bool starts_with_icase(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && contains_icase(text.substr(0, prefix.size()), prefix);
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view trim(std::string_view text) {
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::vector<std::string_view> split(std::string_view text, std::string_view separator) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = text.find(separator, start);
        if (pos == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, pos - start));
        start = pos + separator.size();
    }
}

bool is_http_url(std::string_view url) {
    return starts_with_icase(url, "http://") || starts_with_icase(url, "https://");
}

void append_utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x110000) {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

// 解 "&…;" 实体，entity 不含 & 和 ;。认不出返回 false（原样保留）
bool decode_entity(std::string_view entity, std::string& out) {
    struct Named {
        std::string_view name;
        char value;
    };
    constexpr Named kNamed[] = {{"nbsp", ' '}, {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
    for (const Named& named : kNamed) {
        if (entity == named.name) {
            out.push_back(named.value);
            return true;
        }
    }
    if (entity.size() < 2 || entity.front() != '#') {
        return false;
    }
    const bool hex = entity[1] == 'x' || entity[1] == 'X';
    std::uint32_t code = 0;
    for (const char c : entity.substr(hex ? 2 : 1)) {
        int digit = -1;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (hex && ascii_lower(c) >= 'a' && ascii_lower(c) <= 'f') {
            digit = ascii_lower(c) - 'a' + 10;
        }
        if (digit < 0 || code > 0x10FFFF) {
            return false;
        }
        code = code * (hex ? 16 : 10) + static_cast<std::uint32_t>(digit);
    }
    if (code == 0 || code > 0x10FFFF) {
        return false;
    }
    append_utf8(out, code);
    return true;
}

// 换成换行的标签：<br>、<p>、</p>、<div>、</div>、<li>
bool is_line_break_tag(std::string_view tag) {
    std::string name;
    for (const char c : tag) {
        if (c == ' ' || (c == '/' && !name.empty()) || c == '>') {  // "br/"、"p class=…" 到这里为止
            break;
        }
        if (c != '/') {
            name.push_back(ascii_lower(c));
        }
    }
    return name == "br" || name == "p" || name == "div" || name == "li";
}

}  // namespace

std::string cms_suggest_url(std::string_view base, std::string_view keyword, int limit) {
    const std::string_view address = trim(base);
    const std::size_t scheme_end = address.find("://");
    if (scheme_end == std::string_view::npos) {
        return {};
    }
    std::string scheme(address.substr(0, scheme_end));
    std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (scheme != "http" && scheme != "https") {
        return {};  // 只认 http、https
    }
    // 站点根目录：scheme://域名[:端口]，到第一个 / ? # 为止
    const std::size_t host_end = address.find_first_of("/?#", scheme_end + 3);
    const std::string_view origin = address.substr(0, host_end);
    if (origin.size() <= scheme_end + 3) {
        return {};  // 没有域名
    }
    return std::string(origin) + "/index.php/ajax/suggest?mid=1&wd=" + percent_encode(trim(keyword)) +
           "&limit=" + std::to_string(limit);
}

std::string percent_encode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        const bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string cms_request_url(std::string_view base, CmsAction action, std::string_view value, int page) {
    // 地址里可能带着参数（比如访问令牌 ?token=xxx）：先拆下来，补路径只动 ? 前面那段，参数原样接回去。
    // 不拆的话"https://域名/?token=xxx"会被补成 …?token=xxx/api.php/provide/vod/，请求就错了
    std::string_view address = trim(base);
    std::string_view query;
    if (const std::size_t mark = address.find('?'); mark != std::string_view::npos) {
        query = address.substr(mark + 1);
        address = address.substr(0, mark);
    }
    while (!query.empty() && query.back() == '&') {
        query.remove_suffix(1);
    }
    std::string url(address);
    // 只填到域名（或者别的路径）时补上标准路径；已经写到 /api.php/provide/vod（包括 …/vod/at/json）的照原样用。
    // 路径里带 .php 的也照原样用：有的站接口不在标准位置（如 /inc/apijson.php、/xinlangapi.php/provide/vod），
    // 再补一段就成了 …/apijson.php/api.php/provide/vod/，请求就错了
    if (!contains_icase(url, kApiPath) && !contains_icase(url, ".php")) {
        while (!url.empty() && url.back() == '/') {
            url.pop_back();
        }
        url.append(kApiPath).push_back('/');
    }
    url.push_back('?');
    if (!query.empty()) {
        url.append(query).push_back('&');
    }
    // 分类列表是 ac=list（只要它返回的 class，片子列表不带海报、播放地址，用不上），其余都是 ac=videolist
    url += action == CmsAction::Classes ? "ac=list" : "ac=videolist";
    switch (action) {
        case CmsAction::Category:
            url += "&t=" + percent_encode(trim(value));
            break;
        case CmsAction::Classes:
            break;
        case CmsAction::Search:
            url += "&wd=" + percent_encode(trim(value));
            break;
        case CmsAction::Detail:
            url += "&ids=" + percent_encode(trim(value));
            break;
        case CmsAction::List:
            break;
    }
    if (page > 1) {
        url += "&pg=" + std::to_string(page);
    }
    return url;
}

std::vector<CmsLine> parse_cms_play_urls(std::string_view play_from, std::string_view play_url) {
    std::vector<CmsLine> lines;
    const std::vector<std::string_view> names = split(play_from, "$$$");
    const std::vector<std::string_view> groups = split(play_url, "$$$");
    for (std::size_t g = 0; g < groups.size(); ++g) {
        CmsLine line;
        const std::string_view from = g < names.size() ? trim(names[g]) : std::string_view();
        line.name = from.empty() ? "线路" + std::to_string(g + 1) : std::string(from);
        const std::vector<std::string_view> items = split(groups[g], "#");
        for (std::size_t i = 0; i < items.size(); ++i) {
            const std::string_view item = trim(items[i]);
            if (item.empty()) {
                continue;
            }
            // "名称$地址"；只有地址、没有 $ 的也有人这么写
            const std::size_t dollar = item.find('$');
            const std::string_view name =
                dollar == std::string_view::npos ? std::string_view() : trim(item.substr(0, dollar));
            const std::string_view url = trim(dollar == std::string_view::npos ? item : item.substr(dollar + 1));
            if (!is_http_url(url)) {
                continue;
            }
            line.episodes.push_back(
                {name.empty() ? "第" + std::to_string(i + 1) + "集" : std::string(name), std::string(url)});
        }
        if (!line.episodes.empty()) {
            lines.push_back(std::move(line));
        }
    }
    return lines;
}

std::size_t default_cms_line(const std::vector<CmsLine>& lines) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (contains_icase(lines[i].name, "m3u8") ||
            (!lines[i].episodes.empty() && contains_icase(lines[i].episodes.front().url, ".m3u8"))) {
            return i;
        }
    }
    return 0;
}

std::string strip_html(std::string_view html) {
    // 第一遍：去标签、解实体
    std::string text;
    text.reserve(html.size());
    for (std::size_t i = 0; i < html.size();) {
        const char c = html[i];
        if (c == '<') {
            const std::size_t end = html.find('>', i);
            if (end == std::string_view::npos) {
                break;  // 半截标签：后面的都不要了
            }
            if (is_line_break_tag(html.substr(i + 1, end - i - 1))) {
                text.push_back('\n');
            }
            i = end + 1;
            continue;
        }
        if (c == '&') {
            const std::size_t end = html.find(';', i);
            if (end != std::string_view::npos && end - i <= 10 &&
                decode_entity(html.substr(i + 1, end - i - 1), text)) {
                i = end + 1;
                continue;
            }
        }
        text.push_back(c);
        ++i;
    }

    // 第二遍：每行内连续的空白合成一个空格、去掉行首行尾的空白，空行去掉
    std::string out;
    out.reserve(text.size());
    for (const std::string_view raw_line : split(text, "\n")) {
        const std::string_view line = trim(raw_line);
        if (line.empty()) {
            continue;
        }
        if (!out.empty()) {
            out.push_back('\n');
        }
        bool in_space = false;
        for (const char ch : line) {
            if (ch == ' ' || ch == '\t' || ch == '\r') {
                in_space = true;
                continue;
            }
            if (in_space) {
                out.push_back(' ');
                in_space = false;
            }
            out.push_back(ch);
        }
    }
    return out;
}

namespace {

// 读一个 UTF-8 字符，返回码点并把 pos 往后挪；坏字节当一个字节的 U+FFFD
char32_t next_code_point(std::string_view text, std::size_t& pos) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char first = byte(pos);
    std::size_t length = 1;
    char32_t value = first;
    if (first >= 0xF0 && first < 0xF8) {
        length = 4;
        value = first & 0x07;
    } else if (first >= 0xE0) {
        length = 3;
        value = first & 0x0F;
    } else if (first >= 0xC0) {
        length = 2;
        value = first & 0x1F;
    } else if (first >= 0x80) {
        ++pos;
        return 0xFFFD;  // 落在半个字符中间
    }
    if (pos + length > text.size()) {
        ++pos;
        return 0xFFFD;
    }
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(pos + i) & 0xC0) != 0x80) {
            ++pos;
            return 0xFFFD;
        }
        value = (value << 6) | (byte(pos + i) & 0x3F);
    }
    pos += length;
    return value;
}

void append_utf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// 比对片名时当成空白、标点去掉的字符
bool is_title_separator(char32_t c) {
    if (c < 0x80) {
        return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    }
    return c == 0x00A0 || c == 0x00B7 ||       // 不换行空格、间隔号 ·
           (c >= 0x2000 && c <= 0x206F) ||     // 通用标点：各种空格、— ‘’ “” …
           (c >= 0x3000 && c <= 0x303F) ||     // 中文标点：全角空格、、。《》「」『』【】〔〕
           (c >= 0xFE30 && c <= 0xFE4F) ||     // 竖排、小号标点
           c == 0xFEFF || c == 0xFFFD;
}

}  // namespace

std::string cms_title_key(std::string_view name) {
    std::string key;
    std::size_t pos = 0;
    while (pos < name.size()) {
        char32_t c = next_code_point(name, pos);
        if (c >= 0xFF01 && c <= 0xFF5E) {
            c -= 0xFEE0;  // 全角的字母、数字、括号（ＡＢＣ２（））转半角
        }
        if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
        if (!is_title_separator(c)) {
            append_utf8(key, c);
        }
    }
    return key;
}

std::optional<long long> cms_episode_number(std::string_view name) {
    const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    // 从 from 开始的第一串数字；最多读 18 位（不会溢出）
    const auto digits_from = [&](std::size_t from) -> std::optional<long long> {
        while (from < name.size() && !is_digit(name[from])) {
            ++from;
        }
        if (from >= name.size()) {
            return std::nullopt;
        }
        long long value = 0;
        for (int count = 0; from < name.size() && is_digit(name[from]) && count < 18; ++from, ++count) {
            value = value * 10 + (name[from] - '0');
        }
        return value;
    };
    constexpr std::string_view kDi = "第";
    if (const std::size_t at = name.find(kDi); at != std::string_view::npos) {
        const std::size_t after = at + kDi.size();
        if (after < name.size() && is_digit(name[after])) {
            return digits_from(after);  // "2026第3期"：要的是"第"后面的 3，不是前面的年份
        }
    }
    return digits_from(0);
}

std::optional<CmsEpisodeMatch> match_cms_episode(const std::vector<CmsEpisode>& episodes, std::string_view name,
                                                 std::size_t index, std::size_t source_count) {
    if (episodes.empty()) {
        return std::nullopt;
    }
    if (const std::optional<long long> number = cms_episode_number(name)) {
        for (std::size_t i = 0; i < episodes.size(); ++i) {
            if (cms_episode_number(episodes[i].name) == number) {
                return CmsEpisodeMatch{i, true};
            }
        }
    }
    // 没有集数的（"正片""TC抢先版"）：集名一样也算对上
    if (const std::string key = cms_title_key(name); !key.empty()) {
        for (std::size_t i = 0; i < episodes.size(); ++i) {
            if (cms_title_key(episodes[i].name) == key) {
                return CmsEpisodeMatch{i, true};
            }
        }
    }
    if (episodes.size() == 1) {
        return CmsEpisodeMatch{0, source_count <= 1};  // 电影：这边叫"正片"、那边叫"HD中字"
    }
    return CmsEpisodeMatch{std::min(index, episodes.size() - 1), false};
}

}  // namespace mp
