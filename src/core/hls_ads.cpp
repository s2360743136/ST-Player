#include "core/hls_ads.h"

#include <cmath>
#include <cstdlib>

namespace mp {

namespace {

// 段落接得上的误差（秒）：#EXTINF 的时长和真实时间戳总有点出入，一段落几个分片下来差一两秒很正常
constexpr double kContinuityTolerance = 2.5;
// 一次插播广告最长多少秒：再长就当是正片的时间线本来就断开了（比如合集），不去
constexpr double kMaxAdSeconds = 180.0;

constexpr std::size_t kTsPacket = 188;

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\xEF' ||
                             text.front() == '\xBB' || text.front() == '\xBF')) {
        text.remove_prefix(1);  // 顺便去掉开头的 UTF-8 BOM
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

// 标签里 URI="…" 的地址转成绝对地址（#EXT-X-KEY、#EXT-X-MAP）
std::string absolutize_uri_attribute(std::string_view line, std::string_view base) {
    const std::size_t at = line.find("URI=\"");
    if (at == std::string_view::npos) {
        return std::string(line);
    }
    const std::size_t begin = at + 5;
    const std::size_t end = line.find('"', begin);
    if (end == std::string_view::npos) {
        return std::string(line);
    }
    return std::string(line.substr(0, begin)) + resolve_url(base, line.substr(begin, end - begin)) +
           std::string(line.substr(end));
}

// #EXT-X-STREAM-INF 里的 BANDWIDTH
long long bandwidth_of(std::string_view line) {
    const std::size_t at = line.find("BANDWIDTH=");
    if (at == std::string_view::npos) {
        return 0;
    }
    return std::atoll(std::string(line.substr(at + 10)).c_str());
}

// 按"从 start 开始的那个段落当正片"往后判断，见 hls_ad_runs
std::vector<bool> judge(const std::vector<HlsRun>& runs) {
    std::vector<bool> ads(runs.size(), false);
    std::optional<double> expected;  // 正片时间线上，下一段落应该从几秒开始
    double since_calibration = 0.0;  // expected 是按 #EXTINF 往后推了多少秒算出来的
    // #EXTINF 写的时长和真实时间戳有偏差，推得越远差得越多（实测 600 秒差 2.5 秒）：误差按推出去的长度放宽 1%
    auto continues = [&](double pts) {
        return std::abs(pts - *expected) <= kContinuityTolerance + since_calibration * 0.01;
    };
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const HlsRun& run = runs[i];
        if (!run.pts) {
            if (expected) {
                *expected += run.duration;  // 读不到时间戳的当正片，时间线照常往后推
                since_calibration += run.duration;
            }
            continue;
        }
        if (!expected || continues(*run.pts)) {
            expected = *run.pts + run.duration;  // 接得上（或者第一段落）：用真实时间戳校准，免得误差越积越大
            since_calibration = run.duration;
            continue;
        }
        // 接不上：往后找重新接回原来时间线的段落，中间这些（加起来不太长）就是插进来的广告
        double gap = 0.0;
        std::size_t back = runs.size();
        for (std::size_t j = i; j < runs.size() && gap <= kMaxAdSeconds; ++j) {
            if (j > i && runs[j].pts && continues(*runs[j].pts)) {
                back = j;
                break;
            }
            gap += runs[j].duration;
        }
        if (back < runs.size() || gap <= kMaxAdSeconds) {
            // 接回来了；或者一直到结尾都没接回来、但剩下的很短（片尾广告）
            for (std::size_t j = i; j < back; ++j) {
                ads[j] = true;
            }
            i = back - 1;  // 下一轮从接回来的那段落继续（它会和 expected 对上）
            continue;
        }
        expected = *run.pts + run.duration;  // 时间线真的换了（合集之类），以后按新的算
        since_calibration = run.duration;
    }
    return ads;
}

}  // namespace

std::string resolve_url(std::string_view base, std::string_view ref) {
    ref = trim(ref);
    const std::size_t scheme_end = ref.find("://");
    if (scheme_end != std::string_view::npos && ref.substr(0, scheme_end).find('/') == std::string_view::npos) {
        return std::string(ref);  // 已经是绝对地址
    }
    const std::size_t base_scheme = base.find("://");
    if (starts_with(ref, "//")) {
        return std::string(base.substr(0, base_scheme == std::string_view::npos ? 0 : base_scheme + 1)) + std::string(ref);
    }
    std::string_view path = base.substr(0, base.find_first_of("?#"));
    if (starts_with(ref, "/")) {
        // 站点根目录下的地址：协议 + 主机 + ref
        const std::size_t host_start = base_scheme == std::string_view::npos ? 0 : base_scheme + 3;
        const std::size_t host_end = path.find('/', host_start);
        return std::string(path.substr(0, host_end)) + std::string(ref);
    }
    const std::size_t slash = path.rfind('/');
    return std::string(path.substr(0, slash == std::string_view::npos ? 0 : slash + 1)) + std::string(ref);
}

std::optional<HlsPlaylist> parse_hls_playlist(std::string_view text, std::string_view base_url) {
    HlsPlaylist playlist;
    bool seen_header = false;
    std::vector<std::string> pending_tags;  // 下一个分片前面的标签
    bool pending_discontinuity = false;
    double pending_duration = 0.0;
    long long pending_bandwidth = -1;       // 上一行是 #EXT-X-STREAM-INF：下一行是清晰度的地址
    while (!text.empty()) {
        const std::size_t newline = text.find('\n');
        const std::string_view line = trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);
        if (line.empty()) {
            continue;
        }
        if (!seen_header) {
            if (line != "#EXTM3U") {
                return std::nullopt;
            }
            seen_header = true;
            playlist.header.emplace_back(line);
            continue;
        }
        if (starts_with(line, "#EXT-X-STREAM-INF")) {
            playlist.is_master = true;
            pending_bandwidth = bandwidth_of(line);
            continue;
        }
        if (line[0] != '#') {
            if (pending_bandwidth >= 0) {
                playlist.variants.push_back({resolve_url(base_url, line), pending_bandwidth});
                pending_bandwidth = -1;
                continue;
            }
            playlist.segments.push_back({resolve_url(base_url, line), std::move(pending_tags), pending_duration,
                                         pending_discontinuity});
            pending_tags.clear();
            pending_discontinuity = false;
            pending_duration = 0.0;
            continue;
        }
        if (line == "#EXT-X-ENDLIST") {
            playlist.endlist = true;
            continue;
        }
        if (starts_with(line, "#EXT-X-DISCONTINUITY") && !starts_with(line, "#EXT-X-DISCONTINUITY-SEQUENCE")) {
            pending_discontinuity = true;
            continue;
        }
        std::string tag = (starts_with(line, "#EXT-X-KEY") || starts_with(line, "#EXT-X-MAP"))
                              ? absolutize_uri_attribute(line, base_url)
                              : std::string(line);
        if (starts_with(line, "#EXT-X-KEY") && line.find("METHOD=NONE") == std::string_view::npos) {
            playlist.encrypted = true;
        }
        if (starts_with(line, "#EXTINF:")) {
            pending_duration = std::atof(std::string(line.substr(8)).c_str());
        }
        // 第一个分片之前、又不是分片自己的标签，归到文件头
        const bool segment_tag = starts_with(line, "#EXTINF") || starts_with(line, "#EXT-X-BYTERANGE") ||
                                 starts_with(line, "#EXT-X-PROGRAM-DATE-TIME");
        if (playlist.segments.empty() && !segment_tag && pending_tags.empty()) {
            playlist.header.push_back(std::move(tag));
        } else {
            pending_tags.push_back(std::move(tag));
        }
    }
    if (!seen_header) {
        return std::nullopt;
    }
    return playlist;
}

std::optional<double> ts_first_pts(std::span<const std::uint8_t> data) {
    // 找同步字节：连着三个包开头都是 0x47 才算（前面可能塞了假图片头）
    std::size_t start = data.size();
    for (std::size_t k = 0; k + 2 * kTsPacket < data.size() && k < 64 * 1024; ++k) {
        if (data[k] == 0x47 && data[k + kTsPacket] == 0x47 && data[k + 2 * kTsPacket] == 0x47) {
            start = k;
            break;
        }
    }
    for (std::size_t at = start; at + kTsPacket <= data.size(); at += kTsPacket) {
        const std::span<const std::uint8_t> packet = data.subspan(at, kTsPacket);
        if (packet[0] != 0x47 || (packet[1] & 0x40) == 0) {
            continue;  // 不是一个 PES 的开头
        }
        const int adaptation = (packet[3] >> 4) & 0x3;
        if (adaptation == 2) {
            continue;  // 只有调整字段，没有数据
        }
        std::size_t offset = 4;
        if (adaptation == 3) {
            offset += 1 + packet[4];
        }
        if (offset + 14 > kTsPacket) {
            continue;
        }
        const std::span<const std::uint8_t> pes = packet.subspan(offset);
        const std::uint8_t stream_id = pes[3];
        // PES 起始码 00 00 01；只看音视频流（0xC0~0xEF），且带 PTS
        if (pes[0] != 0 || pes[1] != 0 || pes[2] != 1 || stream_id < 0xC0 || stream_id > 0xEF || (pes[7] & 0x80) == 0) {
            continue;
        }
        const std::uint64_t pts = (static_cast<std::uint64_t>((pes[9] >> 1) & 0x07) << 30) |
                                  (static_cast<std::uint64_t>(pes[10]) << 22) |
                                  (static_cast<std::uint64_t>(pes[11] >> 1) << 15) |
                                  (static_cast<std::uint64_t>(pes[12]) << 7) | (static_cast<std::uint64_t>(pes[13]) >> 1);
        return static_cast<double>(pts) / 90000.0;  // TS 的时间单位是 1/90000 秒
    }
    return std::nullopt;
}

std::vector<HlsRun> hls_runs(const HlsPlaylist& playlist) {
    std::vector<HlsRun> runs;
    for (std::size_t i = 0; i < playlist.segments.size(); ++i) {
        const HlsSegment& segment = playlist.segments[i];
        if (runs.empty() || segment.discontinuity) {
            runs.push_back({i, 0, 0.0, std::nullopt});
        }
        ++runs.back().count;
        runs.back().duration += segment.duration;
    }
    return runs;
}

std::vector<bool> hls_ad_runs(const std::vector<HlsRun>& runs) {
    std::vector<bool> ads = judge(runs);
    // 片头广告：第一段落很短，第二段落接不上它、后面却都接着第二段落走。从第二段落起算一遍，
    // 如果第一段落那一种算法在第二段落处"换了时间线"，就把第一段落当广告
    if (runs.size() >= 3 && runs[0].pts && runs[1].pts && runs[0].duration <= kMaxAdSeconds &&
        std::abs(*runs[1].pts - (*runs[0].pts + runs[0].duration)) > kContinuityTolerance && !ads[0] && !ads[1]) {
        const std::vector<HlsRun> rest(runs.begin() + 1, runs.end());
        const std::vector<bool> rest_ads = judge(rest);
        ads[0] = true;
        for (std::size_t i = 1; i < runs.size(); ++i) {
            ads[i] = rest_ads[i - 1];
        }
    }
    return ads;
}

std::string build_hls_playlist(const HlsPlaylist& playlist, const std::vector<HlsRun>& runs,
                               const std::vector<bool>& ads) {
    std::string out;
    for (const std::string& line : playlist.header) {
        out += line;
        out += '\n';
    }
    bool emitted = false;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        if (ads[r]) {
            continue;
        }
        for (std::size_t i = runs[r].first; i < runs[r].first + runs[r].count; ++i) {
            const HlsSegment& segment = playlist.segments[i];
            // 断点标签只在"真的换了时间线"的地方留着：前一段落是被去掉的广告时，正片是接着的，不用断
            if (emitted && i == runs[r].first && segment.discontinuity && !(r > 0 && ads[r - 1])) {
                out += "#EXT-X-DISCONTINUITY\n";
            }
            for (const std::string& tag : segment.tags) {
                out += tag;
                out += '\n';
            }
            out += segment.uri;
            out += '\n';
            emitted = true;
        }
    }
    if (playlist.endlist) {
        out += "#EXT-X-ENDLIST\n";
    }
    return out;
}

}  // namespace mp
