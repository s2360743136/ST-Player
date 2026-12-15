#include "core/hls_ads.h"

#include <gtest/gtest.h>

#include <vector>

namespace mp {
namespace {

TEST(HlsAdsTest, ResolveUrl) {
    const std::string base = "https://cdn.example.com/2026/abc/index.m3u8?t=1";
    EXPECT_EQ(resolve_url(base, "seg1.ts"), "https://cdn.example.com/2026/abc/seg1.ts");
    EXPECT_EQ(resolve_url(base, "/hls/seg1.ts"), "https://cdn.example.com/hls/seg1.ts");
    EXPECT_EQ(resolve_url(base, "//other.example.com/a.ts"), "https://other.example.com/a.ts");
    EXPECT_EQ(resolve_url(base, "http://x.example.com/a.ts"), "http://x.example.com/a.ts");
    EXPECT_EQ(resolve_url(base, "2000k/hls/index.m3u8"), "https://cdn.example.com/2026/abc/2000k/hls/index.m3u8");
}

TEST(HlsAdsTest, ParseMasterPicksVariants) {
    const auto playlist = parse_hls_playlist(
        "#EXTM3U\n#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=800000,RESOLUTION=1280x720\n720/index.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2000000\n2000k/hls/index.m3u8\n",
        "https://cdn.example.com/a/index.m3u8");
    ASSERT_TRUE(playlist);
    EXPECT_TRUE(playlist->is_master);
    ASSERT_EQ(playlist->variants.size(), 2u);
    EXPECT_EQ(playlist->variants[1].uri, "https://cdn.example.com/a/2000k/hls/index.m3u8");
    EXPECT_EQ(playlist->variants[1].bandwidth, 2000000);
    EXPECT_FALSE(parse_hls_playlist("<html>不是播放列表</html>", "https://x/"));
}

TEST(HlsAdsTest, ParseMediaPlaylist) {
    const auto playlist = parse_hls_playlist(
        "\xEF\xBB\xBF#EXTM3U\r\n#EXT-X-VERSION:3\r\n#EXT-X-TARGETDURATION:4\r\n#EXT-X-MEDIA-SEQUENCE:0\r\n"
        "#EXTINF:3.0,\r\na.ts\r\n#EXT-X-DISCONTINUITY\r\n#EXTINF:2.5,\r\nb.ts\r\n#EXT-X-ENDLIST\r\n",
        "https://cdn.example.com/x/index.m3u8");
    ASSERT_TRUE(playlist);
    EXPECT_FALSE(playlist->is_master);
    EXPECT_TRUE(playlist->endlist);
    EXPECT_FALSE(playlist->encrypted);
    EXPECT_EQ(playlist->header.size(), 4u);  // #EXTM3U、版本、目标时长、序号
    ASSERT_EQ(playlist->segments.size(), 2u);
    EXPECT_EQ(playlist->segments[0].uri, "https://cdn.example.com/x/a.ts");
    EXPECT_DOUBLE_EQ(playlist->segments[1].duration, 2.5);
    EXPECT_TRUE(playlist->segments[1].discontinuity);
    const auto runs = hls_runs(*playlist);
    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(runs[1].first, 1u);
}

TEST(HlsAdsTest, EncryptedKeyUriIsAbsolutized) {
    const auto playlist = parse_hls_playlist(
        "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"key.key\"\n#EXTINF:3,\na.ts\n#EXT-X-ENDLIST\n",
        "https://cdn.example.com/x/index.m3u8");
    ASSERT_TRUE(playlist);
    EXPECT_TRUE(playlist->encrypted);
    EXPECT_EQ(playlist->header[1], "#EXT-X-KEY:METHOD=AES-128,URI=\"https://cdn.example.com/x/key.key\"");
}

// 一个 188 字节的 TS 包，开头一个带 PTS 的视频 PES
std::vector<std::uint8_t> ts_packet_with_pts(double seconds) {
    std::vector<std::uint8_t> packet(188, 0xFF);
    const auto pts = static_cast<std::uint64_t>(seconds * 90000.0);
    packet[0] = 0x47;
    packet[1] = 0x40 | 0x01;  // payload 开头，PID 0x100
    packet[2] = 0x00;
    packet[3] = 0x10;  // 只有数据
    const std::uint8_t pes[] = {0x00, 0x00, 0x01, 0xE0, 0x00, 0x00, 0x80, 0x80, 0x05,
                                static_cast<std::uint8_t>(0x21 | ((pts >> 29) & 0x0E)),
                                static_cast<std::uint8_t>(pts >> 22),
                                static_cast<std::uint8_t>(0x01 | ((pts >> 14) & 0xFE)),
                                static_cast<std::uint8_t>(pts >> 7),
                                static_cast<std::uint8_t>(0x01 | ((pts << 1) & 0xFE))};
    std::copy(std::begin(pes), std::end(pes), packet.begin() + 4);
    return packet;
}

TEST(HlsAdsTest, TsFirstPtsSkipsFakeImageHeader) {
    std::vector<std::uint8_t> data = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};  // 假图片头
    for (int i = 0; i < 3; ++i) {
        const auto packet = ts_packet_with_pts(616.0);
        data.insert(data.end(), packet.begin(), packet.end());
    }
    const auto pts = ts_first_pts(data);
    ASSERT_TRUE(pts);
    EXPECT_NEAR(*pts, 616.0, 0.001);
    EXPECT_FALSE(ts_first_pts(std::vector<std::uint8_t>(1000, 0)));
}

HlsRun run(double pts, double duration) { return {0, 1, duration, pts}; }

TEST(HlsAdsTest, MidRollAndPostRollAdsAreFound) {
    // iKun 资源实测的样子：正片 612 秒（#EXTINF 加起来，真实时间戳到 616），插一段 18 秒广告（时间戳从 1.48 开始），
    // 再接回正片 616 秒，最后片尾又插了同一段广告
    const std::vector<HlsRun> runs = {run(1.48, 612.0), run(1.48, 18.0), run(616.0, 840.0), run(1.48, 18.0)};
    EXPECT_EQ(hls_ad_runs(runs), (std::vector<bool>{false, true, false, true}));
}

TEST(HlsAdsTest, ContinuousMarkersAreNotAds) {
    // 如意资源：每 5 段打一个断点，时间戳是连续的，一个都不能删
    std::vector<HlsRun> runs;
    for (int i = 0; i < 20; ++i) {
        runs.push_back(run(1.48 + i * 20.6, 20.72));
    }
    EXPECT_EQ(hls_ad_runs(runs), std::vector<bool>(20, false));
}

TEST(HlsAdsTest, PreRollAdIsFound) {
    // 片头 15 秒广告，正片从自己的 0 秒开始、后面都接着正片走
    const std::vector<HlsRun> runs = {run(1.4, 15.0), run(0.0, 600.0), run(600.0, 600.0)};
    EXPECT_EQ(hls_ad_runs(runs), (std::vector<bool>{true, false, false}));
}

TEST(HlsAdsTest, LongRestartIsKept) {
    // 合集：第二段从 0 重新开始而且很长、后面也不接回去，不是广告
    const std::vector<HlsRun> runs = {run(0.0, 1500.0), run(0.0, 1500.0)};
    EXPECT_EQ(hls_ad_runs(runs), (std::vector<bool>{false, false}));
}

TEST(HlsAdsTest, UnknownPtsIsKept) {
    const std::vector<HlsRun> runs = {run(0.0, 300.0), {0, 1, 10.0, std::nullopt}, run(310.0, 300.0)};
    EXPECT_EQ(hls_ad_runs(runs), (std::vector<bool>{false, false, false}));
}

TEST(HlsAdsTest, BuildDropsAdsAndTheirMarkers) {
    const auto playlist = parse_hls_playlist(
        "#EXTM3U\n#EXT-X-TARGETDURATION:3\n#EXTINF:3,\na.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:3,\nad.ts\n"
        "#EXT-X-DISCONTINUITY\n#EXTINF:3,\nb.ts\n#EXT-X-ENDLIST\n",
        "https://cdn.example.com/x/index.m3u8");
    ASSERT_TRUE(playlist);
    const auto runs = hls_runs(*playlist);
    ASSERT_EQ(runs.size(), 3u);
    EXPECT_EQ(build_hls_playlist(*playlist, runs, {false, true, false}),
              "#EXTM3U\n#EXT-X-TARGETDURATION:3\n#EXTINF:3,\nhttps://cdn.example.com/x/a.ts\n"
              "#EXTINF:3,\nhttps://cdn.example.com/x/b.ts\n#EXT-X-ENDLIST\n");
    // 不去广告时断点照留
    EXPECT_NE(build_hls_playlist(*playlist, runs, {false, false, false}).find("#EXT-X-DISCONTINUITY"),
              std::string::npos);
}

}  // namespace
}  // namespace mp
