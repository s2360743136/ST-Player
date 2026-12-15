#include "core/bilibili.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

#include "core/cms_api.h"

namespace mp {

namespace {

constexpr std::string_view kEpisodePrefix = "bilibili://video/";
constexpr std::string_view kApi = "https://api.bilibili.com";
// 封面缩放参数：480×300（B 站封面是 16:10），jpg（webp 在老系统上要靠 WIC 解，jpg 哪都认）
constexpr std::string_view kCoverSuffix = "@480w_300h.jpg";

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool starts_with_icase(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (lower(text[i]) != lower(prefix[i])) {
            return false;
        }
    }
    return true;
}

std::string_view trim(std::string_view text) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!text.empty() && space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// 去掉小数点后多余的 0："70.0" → "70"，"70.2" → "70.2"
std::string one_decimal(double value) {
    std::string text = std::format("{:.1f}", value);
    if (text.ends_with(".0")) {
        text.resize(text.size() - 2);
    }
    return text;
}

}  // namespace

bool is_bili_source(std::string_view url) {
    url = trim(url);
    return starts_with_icase(url, kBiliSourcePrefix) && !starts_with_icase(url, "bilibili://");
}

std::string bili_class_list_url(std::string_view source_url) {
    if (!is_bili_source(source_url)) {
        return {};
    }
    const std::string_view rest = trim(trim(source_url).substr(kBiliSourcePrefix.size()));
    if (starts_with_icase(rest, "http://") || starts_with_icase(rest, "https://")) {
        return std::string(rest);
    }
    return {};
}

std::string bili_episode_url(const BiliEpisodeRef& ref) { return std::format("{}{}/{}", kEpisodePrefix, ref.bvid, ref.cid); }

std::optional<BiliEpisodeRef> parse_bili_episode_url(std::string_view url) {
    url = trim(url);
    if (!starts_with_icase(url, kEpisodePrefix)) {
        return std::nullopt;
    }
    const std::string_view rest = url.substr(kEpisodePrefix.size());
    const std::size_t slash = rest.find('/');
    if (slash == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view bvid = rest.substr(0, slash);
    const std::string_view cid_text = rest.substr(slash + 1);
    long long cid = 0;
    const auto [end, error] = std::from_chars(cid_text.data(), cid_text.data() + cid_text.size(), cid);
    if (!is_bvid(bvid) || error != std::errc() || end != cid_text.data() + cid_text.size() || cid <= 0) {
        return std::nullopt;
    }
    return BiliEpisodeRef{std::string(bvid), cid};
}

bool is_bili_episode_url(std::string_view url) { return parse_bili_episode_url(url).has_value(); }

bool is_bvid(std::string_view text) {
    if (text.size() != 12 || !text.starts_with("BV")) {
        return false;
    }
    for (const char c : text.substr(2)) {
        if (!is_alnum(c)) {
            return false;
        }
    }
    return true;
}

std::string bili_search_url(std::string_view keyword, int page, std::string_view order) {
    std::string url = std::format("{}/x/web-interface/search/type?search_type=video&keyword={}&page={}", kApi,
                                  percent_encode(keyword), std::max(page, 1));
    if (!order.empty()) {
        url += std::format("&order={}", percent_encode(order));
    }
    return url;
}

std::string bili_popular_url(int page) {
    return std::format("{}/x/web-interface/popular?ps=20&pn={}", kApi, std::max(page, 1));
}

std::string bili_view_url(std::string_view bvid) {
    return std::format("{}/x/web-interface/view?bvid={}", kApi, percent_encode(bvid));
}

std::string bili_play_url(const BiliEpisodeRef& ref) {
    // fnval=1：要 mp4（不要分开的音视频）；platform=html5 + high_quality=1：网页 HTML5 播放器那种，
    // 不登录也能给到 720P、下载时不查 Referer（普通的只给 360P，还要带 Referer）
    return std::format("{}/x/player/playurl?bvid={}&cid={}&qn=80&fnval=1&fourk=0&platform=html5&high_quality=1", kApi,
                       percent_encode(ref.bvid), ref.cid);
}

std::string bili_cover_url(std::string_view pic) {
    pic = trim(pic);
    if (pic.empty()) {
        return {};
    }
    std::string url;
    if (pic.starts_with("//")) {
        url = std::format("https:{}", pic);
    } else if (starts_with_icase(pic, "http://")) {
        url = std::format("https://{}", pic.substr(7));
    } else {
        url = std::string(pic);
    }
    // 只给 B 站图床的图加缩放参数；最后一段里已经有 @ 的（带了参数）不动
    const std::size_t host_start = url.find("://");
    const std::size_t host_end = host_start == std::string::npos ? std::string::npos : url.find('/', host_start + 3);
    const std::string_view host = host_end == std::string::npos
                                      ? std::string_view()
                                      : std::string_view(url).substr(host_start + 3, host_end - host_start - 3);
    const std::size_t last_slash = url.rfind('/');
    if (host.ends_with("hdslb.com") && url.find('@', last_slash) == std::string::npos) {
        url += kCoverSuffix;
    }
    return url;
}

std::optional<int> parse_bili_duration(std::string_view text) {
    text = trim(text);
    if (text.empty()) {
        return std::nullopt;
    }
    int total = 0;
    int parts = 0;
    while (!text.empty()) {
        const std::size_t colon = text.find(':');
        const std::string_view part = text.substr(0, colon);
        int value = 0;
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (part.empty() || error != std::errc() || end != part.data() + part.size() || value < 0) {
            return std::nullopt;
        }
        total = total * 60 + value;
        ++parts;
        if (colon == std::string_view::npos) {
            break;
        }
        text.remove_prefix(colon + 1);
        if (text.empty()) {
            return std::nullopt;  // "12:" 这种
        }
    }
    if (parts > 3) {
        return std::nullopt;
    }
    return total;
}

std::string format_bili_count(long long count) {
    if (count < 0) {
        return {};
    }
    if (count < 10'000) {
        return std::to_string(count);
    }
    if (count < 100'000'000) {
        const double wan = static_cast<double>(count) / 10'000.0;
        // 四舍五入；一百万以上不要小数（"1262万" 比 "1262.0万" 好读）
        return (wan < 100.0 ? one_decimal(std::round(wan * 10.0) / 10.0) : std::to_string(std::llround(wan))) + "万";
    }
    return one_decimal(std::round(static_cast<double>(count) / 10'000'000.0) / 10.0) + "亿";
}

const std::vector<BiliCategory>& bili_default_categories() {
    // 照着 TVBox 里常见的 B 站分类挑的，关键词带"超清""4K"的是为了搜出来的多是高清的（同样照抄那边的写法）。
    // 首页只放前几个分类各一排，所以常看的放前面
    static const std::vector<BiliCategory> categories{
        {"纪录片超清", "纪录片"},     {"演唱会超清", "演唱会"},   {"动漫合集", "动漫"},
        {"探索发现超清", "探索发现"}, {"动物世界超清", "动物世界"}, {"美食超清", "美食"},
        {"旅游", "旅游"},             {"风景4K", "风景"},          {"体育超清", "体育"},
        {"相声小品超清", "相声小品"}, {"戏曲", "戏曲"},            {"MV4K", "MV"},
        {"儿童超清", "儿童"},         {"健身", "健身"},            {"广场舞", "广场舞"},
        {"白噪音超清", "白噪音"},
    };
    return categories;
}

bool is_bili_login_category(std::string_view id, std::string_view name) {
    return id == "peizhi" || name.find("登陆") != std::string_view::npos || name.find("登录") != std::string_view::npos;
}

}  // namespace mp
