#include "core/live_list.h"

#include <cstddef>
#include <string>
#include <unordered_map>

namespace mp {

namespace {

constexpr std::string_view kUngrouped = "未分组";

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

std::size_t find_icase(std::string_view text, std::string_view needle, std::size_t from) {
    for (std::size_t i = from; i + needle.size() <= text.size(); ++i) {
        if (starts_with_icase(text.substr(i), needle)) {
            return i;
        }
    }
    return std::string_view::npos;
}

// #EXTINF 行里的属性 key="value"（key 不区分大小写）。key 前面要是空白，免得 tvg-name 匹配到 x-tvg-name 这种。没有返回空
std::string attribute(std::string_view line, std::string_view key) {
    std::size_t from = 0;
    while (true) {
        const std::size_t found = find_icase(line, key, from);
        if (found == std::string_view::npos) {
            return {};
        }
        const std::size_t after = found + key.size();
        const bool boundary = found == 0 || line[found - 1] == ' ' || line[found - 1] == '\t';
        if (boundary && after + 1 < line.size() && line[after] == '=' && line[after + 1] == '"') {
            const std::size_t end = line.find('"', after + 2);
            if (end == std::string_view::npos) {
                return {};
            }
            return std::string(trim(line.substr(after + 2, end - after - 2)));
        }
        from = found + 1;
    }
}

// #EXTINF 行逗号后面的频道名。属性值里也可能有逗号：只认引号外面的第一个
std::string_view extinf_name(std::string_view line) {
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"') {
            quoted = !quoted;
        } else if (line[i] == ',' && !quoted) {
            return trim(line.substr(i + 1));
        }
    }
    return {};
}

// 地址后面带的附加写法去掉：txt 里 "地址$线路名"，m3u 里 Kodi 的 "地址|User-Agent=…"
std::string_view clean_url(std::string_view url) {
    url = trim(url);
    if (const std::size_t cut = url.find_first_of("$|"); cut != std::string_view::npos) {
        url = trim(url.substr(0, cut));
    }
    return url;
}

// 按分组、频道名攒起来：同一分组里同名的频道合并，地址当线路（重复的地址只留一个）
class Builder {
public:
    void add(std::string_view group, std::string_view name, std::string_view logo, std::string_view raw_url) {
        const std::string_view url = clean_url(raw_url);
        if (!is_live_stream_url(url)) {
            return;
        }
        group = trim(group);
        if (group.empty()) {
            group = kUngrouped;
        }
        std::string channel_name(trim(name));
        if (channel_name.empty()) {
            channel_name = "频道 " + std::to_string(++unnamed_);  // 只有地址、没写名字（m3u 里没有 #EXTINF 的那种）
        }
        auto [group_it, new_group] = group_index_.try_emplace(std::string(group), groups_.size());
        if (new_group) {
            groups_.push_back(LiveGroup{std::string(group), {}});
        }
        LiveGroup& target = groups_[group_it->second];
        const std::string key = std::string(group) + '\x1f' + channel_name;
        auto [channel_it, new_channel] = channel_index_.try_emplace(key, target.channels.size());
        if (new_channel) {
            target.channels.push_back(LiveChannel{channel_name, std::string(logo), {std::string(url)}});
            return;
        }
        LiveChannel& channel = target.channels[channel_it->second];
        if (channel.logo.empty()) {
            channel.logo = std::string(logo);
        }
        for (const std::string& existing : channel.urls) {
            if (existing == url) {
                return;
            }
        }
        channel.urls.emplace_back(url);
    }

    std::vector<LiveGroup> take() { return std::move(groups_); }

private:
    std::vector<LiveGroup> groups_;
    std::unordered_map<std::string, std::size_t> group_index_;    // 分组名 → groups_ 里的下标
    std::unordered_map<std::string, std::size_t> channel_index_;  // 分组名 \x1f 频道名 → 分组里的下标
    int unnamed_ = 0;
};

std::vector<std::string_view> split_lines(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return lines;
}

std::vector<LiveGroup> parse_m3u(const std::vector<std::string_view>& lines) {
    Builder builder;
    // 上一行 #EXTINF 说的频道：等下一行的地址
    bool pending = false;
    std::string name;
    std::string logo;
    std::string group;
    std::string extgrp;  // #EXTGRP: 写的分组（#EXTINF 里没写 group-title 时用它）
    for (std::string_view raw : lines) {
        const std::string_view line = trim(raw);
        if (line.empty()) {
            continue;
        }
        if (starts_with_icase(line, "#EXTINF:")) {
            pending = true;
            name = std::string(extinf_name(line));
            if (name.empty()) {
                name = attribute(line, "tvg-name");
            }
            logo = attribute(line, "tvg-logo");
            group = attribute(line, "group-title");
            continue;
        }
        if (starts_with_icase(line, "#EXTGRP:")) {
            extgrp = std::string(trim(line.substr(8)));
            continue;
        }
        if (line.front() == '#') {
            continue;  // #EXTM3U、#EXTVLCOPT 之类
        }
        builder.add(group.empty() ? std::string_view(extgrp) : std::string_view(group), pending ? name : std::string(),
                    pending ? logo : std::string(), line);
        pending = false;
        name.clear();
        logo.clear();
        group.clear();
    }
    return builder.take();
}

std::vector<LiveGroup> parse_txt(const std::vector<std::string_view>& lines) {
    Builder builder;
    std::string group;
    for (std::string_view raw : lines) {
        const std::string_view line = trim(raw);
        if (line.empty() || line.front() == '#' || line.starts_with("//")) {
            continue;
        }
        const std::size_t comma = line.find(',');
        if (comma == std::string_view::npos) {
            continue;
        }
        const std::string_view name = trim(line.substr(0, comma));
        const std::string_view rest = trim(line.substr(comma + 1));
        if (starts_with_icase(rest, "#genre#")) {
            group = std::string(name);
            continue;
        }
        // 一行几条线路用 # 隔开
        std::size_t start = 0;
        while (start <= rest.size()) {
            const std::size_t end = rest.find('#', start);
            builder.add(group, name, {}, rest.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
            if (end == std::string_view::npos) {
                break;
            }
            start = end + 1;
        }
    }
    return builder.take();
}

}  // namespace

bool is_live_stream_url(std::string_view url) {
    for (std::string_view scheme : {"http://", "https://", "rtmp://", "rtsp://"}) {
        if (starts_with_icase(url, scheme) && url.size() > scheme.size()) {
            return true;
        }
    }
    return false;
}

std::vector<LiveGroup> parse_live_list(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);  // UTF-8 的 BOM
    }
    const std::vector<std::string_view> lines = split_lines(text);
    // 有 #EXTM3U 或 #EXTINF 就是 m3u，否则按 txt 认
    for (std::string_view raw : lines) {
        const std::string_view line = trim(raw);
        if (starts_with_icase(line, "#EXTM3U") || starts_with_icase(line, "#EXTINF")) {
            return parse_m3u(lines);
        }
    }
    return parse_txt(lines);
}

}  // namespace mp
