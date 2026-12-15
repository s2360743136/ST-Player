#include "core/scroll_stitcher.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <utility>

#include "core/log.h"

namespace mp {

namespace {

constexpr int kScrollbarMargin = 32;     // 宽区域时比较行内容忽略右边这么多列（滚动条）
constexpr int kMinScrollbarWidth = 320;  // 区域窄于这个宽度时不忽略：可能整块都是内容
constexpr int kBands = 8;                // 把动了的列按左右顺序分成几条，各条分别比（见 add_frame）
// 一条里上一帧的特征行（有内容的行）至少六成对上，这条才算"同意"这个位移。以上一帧为准：
// 上一帧那块还是灰色占位（没特征）、这一帧已经是图片的，不算对不上
constexpr double kMinFeatureMatch = 0.6;
// 同意的条加起来的特征行，至少占全部有内容的条的四成：两边的目录、侧栏、浮着的面板对不上不要紧，正文对上就行
// （侧栏文字密、正文稀疏的页面，正文的特征行可能还不到一半）
constexpr double kMinAgreeing = 0.4;
// 第二好的位移对上的特征行要少于最好的四分之三：两个位移差不多好，说明内容在重复（表格的格线），认不准宁可不接
constexpr double kMaxRunnerUp = 0.75;
// 一条里至少要有这么多特征行才参与投票（全是空白的条说明不了什么），同意的条加起来也至少要对上这么多：
// 大片空白里每一行都一样，任何位移都对得上，只有特征行能分辨真正滚了多少
constexpr int kMinFeatureRows = 2;
constexpr int kMinOverlapRows = 16;      // 重叠至少 16 行，太少了即使对上也不可信
constexpr int kMinScrollingColumns = 8;  // 挑出来跟着滚的列少于这么多就不挑了，照旧用全部动了的列（太少了比不出东西）
constexpr double kMinColumnMatch = 0.6;  // 一列错开位移比，至少六成的行对得上，才算跟着滚的列（见 scrolling_columns）
constexpr double kMaxInPlaceArea = 0.25;  // 变化的范围不到画面的四分之一、又找不到能接上的位移：算原地变了（见 add_frame）
constexpr std::uint32_t kRgbMask = 0x00FFFFFFu;  // 不管 alpha：截屏得到的 alpha 不可靠
// 64 位 FNV-1a 哈希的常数
constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099591628211ULL;

// 倒排加速阈值：高度较小时直接全枚举（<0.1ms），大画面用倒排直方图筛选 Top-K 候选位移，把 O(H^2) 压到接近 O(H)
constexpr int kExactBruteLimit = 180;
constexpr int kMaxExactHashFreq = 24;   // 同一行哈希出现超过这么多次多半是纯空白/重复横线，不参与倒排投票
constexpr int kTopExactCandidates = 32;

// 二阶段容错匹配（抗固定背景图、半透明叠层、150% DPI 亚像素 ClearType 抗锯齿）参数
constexpr int kFuzzyMaxSamples = 160;        // 水平最多采样这么多格（分成 kBands 条，每条约 20 格）
constexpr int kFuzzyHighpassRadius = 3;      // 局部水平高通半径：削平渐变/宫殿等低频固定背景，突出前景文字边缘
constexpr int kFuzzyDeadzone = 4;            // 微弱低频背景残差与压缩噪点死区（|hp| <= 4 归零，不误伤任何文字）
constexpr double kFuzzyBandMinSim = 0.68;    // 单条同意阈值（对称相似系数 2*dot/(ea+eb)，真位移通常 0.85~0.99）
constexpr double kFuzzyMinAgreeEnergy = 0.35;  // 同意条能量占全部有效条的最低比例
constexpr double kFuzzyMinAvgSim = 0.72;     // 同意条加权平均相似度下限
constexpr double kFuzzyShortOverlapSim = 0.84;  // 重叠较短（< 40 行）时收紧相似度门槛，防止误拼
constexpr double kFuzzyMinSimMargin = 0.07;  // 最优峰的相似度必须明显领先远距次优峰（防重复表格/周期纹理误拼）
constexpr double kFuzzyMaxRunnerUpRatio = 0.88;  // 当最优峰分数一般时，远距次优峰也不得超过最优峰的 88%
constexpr int kFuzzyPeakSeparation = 6;      // 非相邻峰的最小行距（跳过正确位移 ±1~6 像素的自然相关峰宽）
constexpr int kFuzzyTopPeaks = 8;
constexpr int kFuzzyColumnTolerance = 18;    // 容错模式下挑跟着滚的列时允许的 RGB 通道差之和

inline int rgb_luma(std::uint32_t pixel) noexcept {
    const int r = static_cast<int>((pixel >> 16) & 0xFFu);
    const int g = static_cast<int>((pixel >> 8) & 0xFFu);
    const int b = static_cast<int>(pixel & 0xFFu);
    return (77 * r + 150 * g + 29 * b) >> 8;
}

inline bool pixel_close(std::uint32_t a, std::uint32_t b, int tolerance) noexcept {
    if (tolerance <= 0) {
        return ((a ^ b) & kRgbMask) == 0;
    }
    const int dr = std::abs(static_cast<int>((a >> 16) & 0xFFu) - static_cast<int>((b >> 16) & 0xFFu));
    const int dg = std::abs(static_cast<int>((a >> 8) & 0xFFu) - static_cast<int>((b >> 8) & 0xFFu));
    const int db = std::abs(static_cast<int>(a & 0xFFu) - static_cast<int>(b & 0xFFu));
    return dr + dg + db <= tolerance;
}

}  // namespace

ScrollStitcher::ScrollStitcher(int width, int height, int max_height)
    : width_(std::max(1, width)),
      height_(std::max(1, height)),
      max_height_(std::max(std::max(1, height), max_height)),
      hash_width_(width >= kMinScrollbarWidth ? width - kScrollbarMargin : std::max(1, width)) {}

std::vector<int> ScrollStitcher::moving_columns(const std::vector<std::uint32_t>& a,
                                                const std::vector<std::uint32_t>& b) const {
    std::vector<char> moving(static_cast<std::size_t>(hash_width_), 0);
    int found = 0;
    for (int y = 0; y < height_ && found < hash_width_; ++y) {
        const std::uint32_t* row_a = a.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        const std::uint32_t* row_b = b.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        for (int x = 0; x < hash_width_; ++x) {
            if (moving[static_cast<std::size_t>(x)] == 0 && ((row_a[x] ^ row_b[x]) & kRgbMask) != 0) {
                moving[static_cast<std::size_t>(x)] = 1;
                ++found;
            }
        }
    }
    std::vector<int> columns;
    columns.reserve(static_cast<std::size_t>(found));
    for (int x = 0; x < hash_width_; ++x) {
        if (moving[static_cast<std::size_t>(x)] != 0) {
            columns.push_back(x);
        }
    }
    return columns;
}

ScrollStitcher::RowInfo ScrollStitcher::row_info(const std::vector<std::uint32_t>& frame,
                                                 const std::vector<int>& columns) const {
    RowInfo info;
    info.hashes.resize(static_cast<std::size_t>(height_));
    info.flat.resize(static_cast<std::size_t>(height_));
    for (int y = 0; y < height_; ++y) {
        const std::uint32_t* row = frame.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        const std::uint32_t first = columns.empty() ? 0 : row[columns.front()] & kRgbMask;
        std::uint64_t hash = kFnvOffset;
        bool flat = true;
        for (const int x : columns) {
            const std::uint32_t pixel = row[x] & kRgbMask;
            hash = (hash ^ pixel) * kFnvPrime;
            flat = flat && pixel == first;
        }
        info.hashes[static_cast<std::size_t>(y)] = hash;
        info.flat[static_cast<std::size_t>(y)] = flat ? 1 : 0;
    }
    return info;
}

ScrollStitcher::Bands ScrollStitcher::make_bands(const std::vector<std::uint32_t>& previous,
                                                 const std::vector<std::uint32_t>& current,
                                                 const std::vector<int>& columns) const {
    const std::size_t count = std::min<std::size_t>(kBands, columns.size());
    Bands bands;
    bands.before.assign(count, std::vector<std::uint64_t>(static_cast<std::size_t>(height_)));
    bands.after.assign(count, std::vector<std::uint64_t>(static_cast<std::size_t>(height_)));
    for (std::size_t band = 0; band < count; ++band) {
        const std::size_t first = columns.size() * band / count;
        const std::size_t last = columns.size() * (band + 1) / count;
        for (int y = 0; y < height_; ++y) {
            const std::size_t offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
            std::uint64_t a = kFnvOffset;
            std::uint64_t b = kFnvOffset;
            for (std::size_t c = first; c < last; ++c) {
                a = (a ^ (previous[offset + static_cast<std::size_t>(columns[c])] & kRgbMask)) * kFnvPrime;
                b = (b ^ (current[offset + static_cast<std::size_t>(columns[c])] & kRgbMask)) * kFnvPrime;
            }
            bands.before[band][static_cast<std::size_t>(y)] = a;
            bands.after[band][static_cast<std::size_t>(y)] = b;
        }
    }
    return bands;
}

ScrollStitcher::Votes ScrollStitcher::vote(const Bands& bands, int top, int content, int shift) {
    Votes votes;
    votes.features.assign(bands.before.size(), 0);
    votes.matched.assign(bands.before.size(), 0);
    const int down = std::max(shift, 0);  // 往下滚：上一帧从第 top+down 行起对这一帧第 top 行起
    const int up = std::max(-shift, 0);   // 往上滚：上一帧第 top 行起对这一帧从第 top+up 行起
    for (std::size_t band = 0; band < bands.before.size(); ++band) {
        const std::vector<std::uint64_t>& before = bands.before[band];
        const std::vector<std::uint64_t>& after = bands.after[band];
        for (int i = 0; i + down + up < content; ++i) {
            const std::size_t j = static_cast<std::size_t>(top + down + i);
            // 特征行：和上一行不一样的行（文字、线条的边缘）。稀疏的文档里大部分是空白行，空白行在任何位移下都对得上
            if (down + i > 0 && before[j] == before[j - 1]) {
                continue;
            }
            ++votes.features[band];
            if (before[j] == after[static_cast<std::size_t>(top + up + i)]) {
                ++votes.matched[band];
            }
        }
        votes.total_matched += votes.matched[band];
    }
    return votes;
}

int ScrollStitcher::agreement(const Votes& votes) {
    int total = 0;
    int agreeing = 0;
    int matched = 0;
    for (std::size_t band = 0; band < votes.features.size(); ++band) {
        const int features = votes.features[band];
        if (features < kMinFeatureRows) {
            continue;
        }
        total += features;
        if (votes.matched[band] >= kMinFeatureMatch * features) {
            agreeing += features;
            matched += votes.matched[band];
        }
    }
    return total > 0 && matched >= kMinFeatureRows && agreeing >= kMinAgreeing * total ? agreeing : 0;
}

std::vector<int> ScrollStitcher::exact_candidates(const Bands& bands, int top, int content, int max_shift) {
    std::vector<int> candidates;
    if (max_shift <= 0) {
        return candidates;
    }
    if (max_shift <= kExactBruteLimit) {
        candidates.reserve(static_cast<std::size_t>(2 * max_shift));
        for (int s = -max_shift; s <= max_shift; ++s) {
            if (s != 0) {
                candidates.push_back(s);
            }
        }
        return candidates;
    }

    // 大画面使用倒排直方图快速定位高票候选位移：把 O(H^2) 降到接近 O(H)
    std::vector<int> hist(static_cast<std::size_t>(2 * max_shift + 1), 0);
    struct HashRow {
        std::uint64_t hash;
        int row;
    };
    std::vector<HashRow> index;
    index.reserve(static_cast<std::size_t>(content));

    for (std::size_t band = 0; band < bands.before.size(); ++band) {
        const auto& before = bands.before[band];
        const auto& after = bands.after[band];
        index.clear();
        for (int i = 0; i < content; ++i) {
            index.push_back({after[static_cast<std::size_t>(top + i)], top + i});
        }
        std::sort(index.begin(), index.end(), [](const HashRow& a, const HashRow& b) {
            return a.hash < b.hash || (a.hash == b.hash && a.row < b.row);
        });

        for (int i = 0; i < content; ++i) {
            const int j = top + i;
            const std::uint64_t h = before[static_cast<std::size_t>(j)];
            if (i > 0 && h == before[static_cast<std::size_t>(j - 1)]) {
                continue;  // 跳过连续重复行（空白/纯色块）
            }
            const auto lo = std::lower_bound(index.begin(), index.end(), h,
                                             [](const HashRow& item, std::uint64_t val) { return item.hash < val; });
            if (lo == index.end() || lo->hash != h) {
                continue;
            }
            auto hi = lo;
            while (hi != index.end() && hi->hash == h) {
                ++hi;
            }
            if (hi - lo > kMaxExactHashFreq) {
                continue;  // 高频行（横线/纯色底）对分辨位移没有帮助
            }
            for (auto it = lo; it != hi; ++it) {
                const int s = j - it->row;
                if (s != 0 && s >= -max_shift && s <= max_shift) {
                    ++hist[static_cast<std::size_t>(s + max_shift)];
                }
            }
        }
    }

    std::vector<std::pair<int, int>> ranked;
    ranked.reserve(128);
    for (int s = -max_shift; s <= max_shift; ++s) {
        if (s == 0) {
            continue;
        }
        const int count = hist[static_cast<std::size_t>(s + max_shift)];
        if (count > 0) {
            ranked.emplace_back(count, s);
        }
    }
    const std::size_t keep = std::min<std::size_t>(ranked.size(), kTopExactCandidates);
    if (keep < ranked.size()) {
        std::nth_element(ranked.begin(), ranked.begin() + static_cast<std::ptrdiff_t>(keep), ranked.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        ranked.resize(keep);
    }
    candidates.reserve(keep + 8);
    for (const auto& item : ranked) {
        candidates.push_back(item.second);
    }
    // 顺手带上极小位移保底，防止微步慢滚特征稀疏时漏掉
    for (int s : {-4, -3, -2, -1, 1, 2, 3, 4}) {
        if (std::abs(s) <= max_shift && std::find(candidates.begin(), candidates.end(), s) == candidates.end()) {
            candidates.push_back(s);
        }
    }
    return candidates;
}

ScrollStitcher::FuzzyMatch ScrollStitcher::match_fuzzy(const std::vector<std::uint32_t>& previous,
                                                       const std::vector<std::uint32_t>& current,
                                                       const std::vector<int>& columns, int top, int content,
                                                       int max_shift) const {
    FuzzyMatch result;
    if (columns.empty() || content < kMinOverlapRows || max_shift <= 0) {
        return result;
    }

    // 1. 将变动列均匀压缩到最多 kFuzzyMaxSamples 格，提取快速灰度
    const int sample_count = static_cast<int>(std::min<std::size_t>(columns.size(), kFuzzyMaxSamples));
    const int band_count = std::min(kBands, std::max(1, sample_count / 4));
    const std::size_t total_cells = static_cast<std::size_t>(content) * static_cast<std::size_t>(sample_count);

    // 预计算每个采样格对应的原始列索引区间（每格最多采样 4 列做平均，兼顾抗混叠与速度）
    std::vector<int> sample_col_begin(static_cast<std::size_t>(sample_count));
    std::vector<int> sample_col_end(static_cast<std::size_t>(sample_count));
    for (int s = 0; s < sample_count; ++s) {
        sample_col_begin[static_cast<std::size_t>(s)] =
            static_cast<int>(columns.size() * static_cast<std::size_t>(s) / static_cast<std::size_t>(sample_count));
        sample_col_end[static_cast<std::size_t>(s)] =
            static_cast<int>(columns.size() * static_cast<std::size_t>(s + 1) / static_cast<std::size_t>(sample_count));
    }

    std::vector<std::uint8_t> prev_luma(total_cells);
    std::vector<std::uint8_t> curr_luma(total_cells);
    for (int r = 0; r < content; ++r) {
        const std::size_t row_off = static_cast<std::size_t>(top + r) * static_cast<std::size_t>(width_);
        const std::size_t dst_off = static_cast<std::size_t>(r) * static_cast<std::size_t>(sample_count);
        for (int s = 0; s < sample_count; ++s) {
            const int c0 = sample_col_begin[static_cast<std::size_t>(s)];
            const int c1 = std::max(c0 + 1, sample_col_end[static_cast<std::size_t>(s)]);
            const int step = std::max(1, (c1 - c0) / 4);
            int sum_a = 0;
            int sum_b = 0;
            int cnt = 0;
            for (int c = c0; c < c1; c += step) {
                const std::size_t idx = row_off + static_cast<std::size_t>(columns[static_cast<std::size_t>(c)]);
                sum_a += rgb_luma(previous[idx]);
                sum_b += rgb_luma(current[idx]);
                ++cnt;
            }
            prev_luma[dst_off + static_cast<std::size_t>(s)] = static_cast<std::uint8_t>(sum_a / cnt);
            curr_luma[dst_off + static_cast<std::size_t>(s)] = static_cast<std::uint8_t>(sum_b / cnt);
        }
    }

    // 2. 局部水平高通滤波（减去半径 3 邻域均值）+ 弱噪点死区：
    // 削平宫殿/云雾/渐变等低频固定背景，完整保留前景文字与元素轮廓（不对重叠文字挖洞）
    std::vector<std::int16_t> hp_prev(total_cells, 0);
    std::vector<std::int16_t> hp_curr(total_cells, 0);
    for (int r = 0; r < content; ++r) {
        const std::size_t ro = static_cast<std::size_t>(r) * static_cast<std::size_t>(sample_count);
        for (int s = 0; s < sample_count; ++s) {
            const int lo = std::max(0, s - kFuzzyHighpassRadius);
            const int hi = std::min(sample_count - 1, s + kFuzzyHighpassRadius);
            int sum_a = 0;
            int sum_b = 0;
            for (int k = lo; k <= hi; ++k) {
                sum_a += prev_luma[ro + static_cast<std::size_t>(k)];
                sum_b += curr_luma[ro + static_cast<std::size_t>(k)];
            }
            const int cnt = hi - lo + 1;
            int a = static_cast<int>(prev_luma[ro + static_cast<std::size_t>(s)]) - sum_a / cnt;
            int b = static_cast<int>(curr_luma[ro + static_cast<std::size_t>(s)]) - sum_b / cnt;
            if (std::abs(a) <= kFuzzyDeadzone) {
                a = 0;
            }
            if (std::abs(b) <= kFuzzyDeadzone) {
                b = 0;
            }
            hp_prev[ro + static_cast<std::size_t>(s)] = static_cast<std::int16_t>(a);
            hp_curr[ro + static_cast<std::size_t>(s)] = static_cast<std::int16_t>(b);
        }
    }

    // 3. 垂直金字塔粗搜：按 coarse_step 垂直平均降采样，既把粗搜压缩到 1ms 内，又保证奇数位移/1px 细线不漏峰
    const int coarse_step = content > 260 ? 4 : (content > 120 ? 2 : 1);
    constexpr double kMinGlobalEnergy = 6000.0;

    std::vector<std::pair<double, int>> coarse_scores;
    if (coarse_step == 1) {
        coarse_scores.reserve(static_cast<std::size_t>(2 * max_shift + 4));
        for (int cand = -max_shift; cand <= max_shift; ++cand) {
            if (cand == 0) {
                continue;
            }
            const int down = std::max(cand, 0);
            const int up = std::max(-cand, 0);
            const int overlap = content - down - up;
            if (overlap < kMinOverlapRows) {
                continue;
            }
            double dot = 0.0;
            double ea = 0.0;
            double eb = 0.0;
            for (int i = 0; i < overlap; ++i) {
                const std::int16_t* pa =
                    hp_prev.data() + static_cast<std::size_t>(down + i) * static_cast<std::size_t>(sample_count);
                const std::int16_t* pb =
                    hp_curr.data() + static_cast<std::size_t>(up + i) * static_cast<std::size_t>(sample_count);
                std::int64_t row_dot = 0;
                std::int64_t row_ea = 0;
                std::int64_t row_eb = 0;
                for (int s = 0; s < sample_count; ++s) {
                    const int va = pa[s];
                    const int vb = pb[s];
                    row_dot += static_cast<std::int64_t>(va) * vb;
                    row_ea += static_cast<std::int64_t>(va) * va;
                    row_eb += static_cast<std::int64_t>(vb) * vb;
                }
                dot += static_cast<double>(row_dot);
                ea += static_cast<double>(row_ea);
                eb += static_cast<double>(row_eb);
            }
            if (ea < kMinGlobalEnergy || eb < kMinGlobalEnergy || dot <= 0.0) {
                continue;
            }
            const double sim = (2.0 * dot) / (ea + eb);
            const double length_factor = std::min(1.0, static_cast<double>(overlap) / std::max(48.0, content * 0.20));
            coarse_scores.emplace_back(sim * (0.4 + 0.6 * length_factor), cand);
        }
    } else {
        const int coarse_rows = content / coarse_step;
        const std::size_t coarse_cells = static_cast<std::size_t>(coarse_rows) * static_cast<std::size_t>(sample_count);
        std::vector<std::int16_t> c_prev(coarse_cells, 0);
        std::vector<std::int16_t> c_curr(coarse_cells, 0);
        for (int cr = 0; cr < coarse_rows; ++cr) {
            const std::size_t dst = static_cast<std::size_t>(cr) * static_cast<std::size_t>(sample_count);
            for (int s = 0; s < sample_count; ++s) {
                int sa = 0;
                int sb = 0;
                for (int k = 0; k < coarse_step; ++k) {
                    const std::size_t src =
                        static_cast<std::size_t>(cr * coarse_step + k) * static_cast<std::size_t>(sample_count) +
                        static_cast<std::size_t>(s);
                    sa += hp_prev[src];
                    sb += hp_curr[src];
                }
                c_prev[dst + static_cast<std::size_t>(s)] = static_cast<std::int16_t>(sa / coarse_step);
                c_curr[dst + static_cast<std::size_t>(s)] = static_cast<std::int16_t>(sb / coarse_step);
            }
        }
        const int min_c_overlap = std::max(4, kMinOverlapRows / coarse_step);
        const int max_c_shift = std::max(0, coarse_rows - min_c_overlap);
        const double min_c_energy = kMinGlobalEnergy / (coarse_step * 2.0);
        coarse_scores.reserve(static_cast<std::size_t>(2 * max_c_shift + 4));
        for (int cs = -max_c_shift; cs <= max_c_shift; ++cs) {
            if (cs == 0) {
                continue;
            }
            const int down = std::max(cs, 0);
            const int up = std::max(-cs, 0);
            const int overlap = coarse_rows - down - up;
            if (overlap < min_c_overlap) {
                continue;
            }
            double dot = 0.0;
            double ea = 0.0;
            double eb = 0.0;
            for (int i = 0; i < overlap; ++i) {
                const std::int16_t* pa =
                    c_prev.data() + static_cast<std::size_t>(down + i) * static_cast<std::size_t>(sample_count);
                const std::int16_t* pb =
                    c_curr.data() + static_cast<std::size_t>(up + i) * static_cast<std::size_t>(sample_count);
                std::int64_t row_dot = 0;
                std::int64_t row_ea = 0;
                std::int64_t row_eb = 0;
                for (int s = 0; s < sample_count; ++s) {
                    const int va = pa[s];
                    const int vb = pb[s];
                    row_dot += static_cast<std::int64_t>(va) * vb;
                    row_ea += static_cast<std::int64_t>(va) * va;
                    row_eb += static_cast<std::int64_t>(vb) * vb;
                }
                dot += static_cast<double>(row_dot);
                ea += static_cast<double>(row_ea);
                eb += static_cast<double>(row_eb);
            }
            if (ea < min_c_energy || eb < min_c_energy || dot <= 0.0) {
                continue;
            }
            const double sim = (2.0 * dot) / (ea + eb);
            const double length_factor =
                std::min(1.0, static_cast<double>(overlap) / std::max(12.0, coarse_rows * 0.20));
            coarse_scores.emplace_back(sim * (0.4 + 0.6 * length_factor), cs * coarse_step);
        }
    }

    std::sort(coarse_scores.begin(), coarse_scores.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });

    // 非极大值抑制挑出 Top-K 独立峰，再在每个峰 ±coarse_step 范围内逐行精搜到 1 像素精度
    std::vector<int> peaks;
    peaks.reserve(kFuzzyTopPeaks);
    const int min_sep = std::max(kFuzzyPeakSeparation, coarse_step * 2);
    for (const auto& [score, cand] : coarse_scores) {
        if (score < 0.18) {
            break;
        }
        const bool near_existing = std::any_of(peaks.begin(), peaks.end(),
                                               [cand, min_sep](int p) { return std::abs(p - cand) < min_sep; });
        if (!near_existing) {
            peaks.push_back(cand);
            if (static_cast<int>(peaks.size()) >= kFuzzyTopPeaks) {
                break;
            }
        }
    }

    std::vector<int> fine_candidates;
    fine_candidates.reserve(peaks.size() * static_cast<std::size_t>(2 * coarse_step + 1) + 8);
    const auto add_fine = [&](int s) {
        if (s != 0 && s >= -max_shift && s <= max_shift &&
            std::find(fine_candidates.begin(), fine_candidates.end(), s) == fine_candidates.end()) {
            fine_candidates.push_back(s);
        }
    };
    for (const int p : peaks) {
        for (int d = -coarse_step; d <= coarse_step; ++d) {
            add_fine(p + d);
        }
    }
    for (int s : {-3, -2, -1, 1, 2, 3}) {
        add_fine(s);
    }

    // 4. 精搜：逐条计算对称相似系数 Sim = 2*dot / (ea + eb)（等价于 1 - 归一化均方误差），
    // 并按同意条的匹配能量 sum(dot_b) 衡量综合得分与次优峰，兼顾侧边栏不动、两速滚动、防短重叠假峰与重复格线误拼
    struct BandEval {
        int shift = 0;
        int overlap = 0;
        int active_bands = 0;
        int agreeing_bands = 0;
        double total_energy = 0.0;
        double agreeing_energy = 0.0;
        double agreeing_dot = 0.0;
        double weighted_sim = 0.0;
        std::vector<double> band_dot;
        std::vector<double> band_sim;
        std::vector<double> band_energy;
        std::vector<char> band_agrees;
    };

    const auto evaluate = [&](int cand) -> BandEval {
        BandEval ev;
        ev.shift = cand;
        ev.band_dot.assign(static_cast<std::size_t>(band_count), 0.0);
        ev.band_sim.assign(static_cast<std::size_t>(band_count), 0.0);
        ev.band_energy.assign(static_cast<std::size_t>(band_count), 0.0);
        ev.band_agrees.assign(static_cast<std::size_t>(band_count), 0);
        const int down = std::max(cand, 0);
        const int up = std::max(-cand, 0);
        ev.overlap = content - down - up;
        if (ev.overlap < kMinOverlapRows) {
            return ev;
        }
        constexpr double kMinBandEnergy = 1500.0;
        constexpr int kMinBandActivePts = 20;

        for (int b = 0; b < band_count; ++b) {
            const int s0 = sample_count * b / band_count;
            const int s1 = sample_count * (b + 1) / band_count;
            double dot = 0.0;
            double ea = 0.0;
            double eb = 0.0;
            int nz = 0;
            for (int i = 0; i < ev.overlap; ++i) {
                const std::int16_t* pa =
                    hp_prev.data() + static_cast<std::size_t>(down + i) * static_cast<std::size_t>(sample_count);
                const std::int16_t* pb =
                    hp_curr.data() + static_cast<std::size_t>(up + i) * static_cast<std::size_t>(sample_count);
                for (int s = s0; s < s1; ++s) {
                    const int va = pa[s];
                    const int vb = pb[s];
                    if (va != 0 || vb != 0) {
                        ++nz;
                    }
                    dot += static_cast<double>(va) * vb;
                    ea += static_cast<double>(va) * va;
                    eb += static_cast<double>(vb) * vb;
                }
            }
            if (ea < kMinBandEnergy || eb < kMinBandEnergy || nz < kMinBandActivePts) {
                continue;
            }
            const double mean_energy = 0.5 * (ea + eb);
            const double sim = dot / mean_energy;
            ev.band_dot[static_cast<std::size_t>(b)] = std::max(0.0, dot);
            ev.band_sim[static_cast<std::size_t>(b)] = sim;
            ev.band_energy[static_cast<std::size_t>(b)] = mean_energy;
            ++ev.active_bands;
            ev.total_energy += mean_energy;
            if (sim >= kFuzzyBandMinSim) {
                ev.band_agrees[static_cast<std::size_t>(b)] = 1;
                ++ev.agreeing_bands;
                ev.agreeing_energy += mean_energy;
                ev.agreeing_dot += std::max(0.0, dot);
            }
        }
        if (ev.agreeing_energy > 0.0) {
            ev.weighted_sim = ev.agreeing_dot / ev.agreeing_energy;
        }
        return ev;
    };

    std::vector<BandEval> evals;
    evals.reserve(fine_candidates.size());
    int best_idx = -1;
    double best_rank = 0.0;
    for (const int cand : fine_candidates) {
        BandEval ev = evaluate(cand);
        const double agree_ratio = ev.total_energy > 0.0 ? ev.agreeing_energy / ev.total_energy : 0.0;
        const bool enough_bands =
            ev.agreeing_bands >= 2 || (ev.agreeing_bands == 1 && (ev.active_bands <= 2 || agree_ratio >= 0.65));
        const double min_sim = ev.overlap < 40 ? kFuzzyShortOverlapSim : kFuzzyMinAvgSim;
        const bool credible = ev.active_bands > 0 && enough_bands && agree_ratio >= kFuzzyMinAgreeEnergy &&
                              ev.weighted_sim >= min_sim;
        if (credible) {
            // 优先选相似度极高且同意能量大的位移：Sim^3 突出真位移（0.98^3 ≈ 0.94 vs 假周期 0.72^3 ≈ 0.37），
            // 同时乘以 agreeing_energy 保证大块正文胜过小侧栏
            const double sim3 = ev.weighted_sim * ev.weighted_sim * ev.weighted_sim;
            const double rank = ev.agreeing_energy * sim3;
            if (rank > best_rank) {
                best_rank = rank;
                best_idx = static_cast<int>(evals.size());
            }
        }
        evals.push_back(std::move(ev));
    }

    if (best_idx < 0) {
        double top_sim = 0.0;
        for (const auto& ev : evals) {
            if (ev.weighted_sim > top_sim) {
                top_sim = ev.weighted_sim;
                result.shift = ev.shift;
                result.score = ev.weighted_sim;
                result.agreeing_bands = ev.agreeing_bands;
                result.active_bands = ev.active_bands;
            }
        }
        return result;
    }

    const BandEval& best = evals[static_cast<std::size_t>(best_idx)];
    // 远距次优峰校验：只看同意 best 的那些条，比较归一化平均相似度（不受重叠行数多少的偏置），
    // 且忽略重叠过短（不足 best 一半）的极短偶然峰，既避免滚幅大时被小位移冤杀，又可靠拦住重复表格线
    const int min_other_overlap = std::max(kMinOverlapRows, best.overlap / 2);
    double runner_up_sim = 0.0;
    for (const BandEval& other : evals) {
        if (std::abs(other.shift - best.shift) <= kFuzzyPeakSeparation || other.overlap < min_other_overlap) {
            continue;
        }
        double sum_dot = 0.0;
        double sum_energy = 0.0;
        for (int b = 0; b < band_count; ++b) {
            if (best.band_agrees[static_cast<std::size_t>(b)] != 0 && other.band_energy[static_cast<std::size_t>(b)] > 0.0) {
                sum_dot += other.band_dot[static_cast<std::size_t>(b)];
                sum_energy += other.band_energy[static_cast<std::size_t>(b)];
            }
        }
        if (sum_energy >= best.agreeing_energy * 0.25) {
            runner_up_sim = std::max(runner_up_sim, sum_dot / sum_energy);
        }
    }

    result.shift = best.shift;
    result.score = best.weighted_sim;
    result.runner_up = runner_up_sim;
    result.agreeing_bands = best.agreeing_bands;
    result.active_bands = best.active_bands;
    // 最优峰必须显著领先远距次优峰：高置信（>= 0.90）要求至少拉开 0.07 差距，常规置信还需满足比例 < 88%
    const bool clear_margin = (best.weighted_sim - runner_up_sim >= kFuzzyMinSimMargin) &&
                              (best.weighted_sim >= 0.90 || runner_up_sim < kFuzzyMaxRunnerUpRatio * best.weighted_sim);
    result.matched = clear_margin;
    return result;
}

std::vector<int> ScrollStitcher::scrolling_columns(const std::vector<std::uint32_t>& previous,
                                                   const std::vector<std::uint32_t>& current,
                                                   const std::vector<int>& columns, int shift, int tolerance) const {
    // 每列数两样：错开 shift 行对上的行数、原地对上的行数，换成比例比（错开时重叠的行少一些）。
    // 这一帧第 y 行对上一帧第 y+shift 行（往上滚时 shift 是负数）
    std::vector<int> at_shift(columns.size(), 0);
    std::vector<int> in_place(columns.size(), 0);
    for (int y = 0; y < height_; ++y) {
        const std::uint32_t* now = current.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        const std::uint32_t* same_row = previous.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        const std::uint32_t* shifted = y + shift >= 0 && y + shift < height_
                                           ? previous.data() + static_cast<std::size_t>(y + shift) * static_cast<std::size_t>(width_)
                                           : nullptr;
        for (std::size_t c = 0; c < columns.size(); ++c) {
            const int x = columns[c];
            in_place[c] += pixel_close(now[x], same_row[x], tolerance) ? 1 : 0;
            if (shifted != nullptr) {
                at_shift[c] += pixel_close(now[x], shifted[x], tolerance) ? 1 : 0;
            }
        }
    }
    // 要错开比时本身大部分对得上（kMinColumnMatch），而且比原地比好。只要求"比原地好"不够：
    // 网页顶上的横幅滚走那一下，两边吸顶的侧栏只挪了横幅那么高、正文挪得更多，侧栏的列错开正文的位移比也对不上，但原地比更差
    std::vector<int> scrolling;
    const double overlap = static_cast<double>(height_ - std::abs(shift));
    for (std::size_t c = 0; c < columns.size(); ++c) {
        const double rate = at_shift[c] / overlap;
        if (rate >= kMinColumnMatch && rate > static_cast<double>(in_place[c]) / height_) {
            scrolling.push_back(columns[c]);
        }
    }
    return scrolling;
}

void ScrollStitcher::append_rows(const std::vector<std::uint32_t>& frame, int first_row, int count) {
    if (count <= 0) {
        return;
    }
    const auto begin = frame.begin() + static_cast<std::ptrdiff_t>(first_row) * width_;
    result_.insert(result_.end(), begin, begin + static_cast<std::ptrdiff_t>(count) * width_);
    result_rows_ += count;
}

void ScrollStitcher::refresh_row(const std::vector<std::uint32_t>& frame, int frame_row, int previous_row) {
    // 上一帧第 r 行在结果里是第 base_ + r 行。结果最上面的固定顶栏、最下面的固定底栏不对应上一帧的同一行，不碰
    const int target = base_ + previous_row;
    if (target < header_rows_ || target >= result_rows_ - footer_rows_) {
        return;
    }
    std::memcpy(result_.data() + static_cast<std::size_t>(target) * static_cast<std::size_t>(width_),
                frame.data() + static_cast<std::size_t>(frame_row) * static_cast<std::size_t>(width_),
                static_cast<std::size_t>(width_) * sizeof(std::uint32_t));
}

void ScrollStitcher::refresh_changed_rows(const std::vector<std::uint32_t>& frame, int top, int bottom) {
    for (int y = top; y < height_ - bottom; ++y) {
        const std::size_t offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        if (std::memcmp(previous_.data() + offset, frame.data() + offset, static_cast<std::size_t>(width_) * sizeof(std::uint32_t)) != 0) {
            refresh_row(frame, y, y);
        }
    }
}

ScrollStitcher::Result ScrollStitcher::add_frame(std::span<const std::uint32_t> pixels, int stride) {
    std::vector<std::uint32_t> frame(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    for (int y = 0; y < height_; ++y) {
        std::memcpy(frame.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_),
                    pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                    static_cast<std::size_t>(width_) * sizeof(std::uint32_t));
    }
    if (result_rows_ == 0) {
        result_ = frame;
        result_rows_ = height_;
        previous_ = std::move(frame);
        return Result::First;
    }
    if (result_rows_ >= max_height_) {
        return Result::Full;
    }

    // 只比两帧之间动了的列：同一位置一模一样的竖条（不跟着滚的侧边栏、框进来的窗口边）不参与比较
    std::vector<int> columns = moving_columns(previous_, frame);
    if (columns.empty()) {
        return Result::NoChange;  // 一模一样（或者只有右边的滚动条在动）
    }
    RowInfo previous;
    RowInfo current;
    int top = 0;
    int bottom = 0;
    int content = 0;  // 中间会随滚动变化的行数
    const auto same = [&](int previous_row, int current_row) {
        return previous.hashes[static_cast<std::size_t>(previous_row)] == current.hashes[static_cast<std::size_t>(current_row)];
    };
    // 按 columns 算两帧每行的摘要，再找上下两头和上一帧一模一样的行：固定的顶栏、底栏，不随滚动变化
    const auto measure = [&] {
        previous = row_info(previous_, columns);
        current = row_info(frame, columns);
        top = 0;
        while (top < height_ && same(top, top)) {
            ++top;
        }
        bottom = 0;
        while (bottom < height_ - top && same(height_ - 1 - bottom, height_ - 1 - bottom)) {
            ++bottom;
        }
        content = height_ - top - bottom;
    };
    measure();
    if (top == height_) {
        return Result::NoChange;
    }
    // 这次变化的范围（左右从第一列动了的到最后一列，上下除去两头没动的行）占画面多大。滚动时整片内容都在动；
    // 只有一小块在变（滚了几下才浮出来的「回到顶部」按钮、角落里的动画），多半是原地变了
    const bool small_change = static_cast<double>(columns.back() - columns.front() + 1) * content <=
                              kMaxInPlaceArea * hash_width_ * height_;

    // 这一帧几乎全是原地未动（例如闪烁光标、角落小图标跳动）：不算滚动，也不更新"上一帧"，
    // 接下来的帧继续和它比。按实际变化行数占比判断，避免固定背景图的空白行把稀疏正文误判成 NoChange
    int changed_rows = 0;
    for (int i = 0; i < content; ++i) {
        if (!same(top + i, top + i)) {
            ++changed_rows;
        }
    }
    if (changed_rows == 0 || (small_change && changed_rows < content / 6)) {
        return Result::NoChange;
    }

    // 一阶段：分条精确哈希比对（纯色背景网页/文档/代码 0 误差、1 毫秒内完成）
    const Bands bands = make_bands(previous_, frame, columns);
    const int min_overlap = std::min(kMinOverlapRows, std::max(1, content / 2));
    const int max_shift = std::max(0, content - min_overlap);
    const std::vector<int> candidates = exact_candidates(bands, top, content, max_shift);
    std::vector<std::pair<int, Votes>> evaluated;
    evaluated.reserve(candidates.size());

    int shift = 0;
    int best_mass = 0;   // 同意 shift 的条加起来的特征行
    int best_total = 0;  // shift 下各条对上的特征行（同意的条最多时用来分高下，日志里也写）
    int best_index = -1;
    for (const int candidate : candidates) {
        Votes votes = vote(bands, top, content, candidate);
        const int mass = agreement(votes);
        const int idx = static_cast<int>(evaluated.size());
        if (mass > best_mass || (mass == best_mass && votes.total_matched > best_total)) {
            best_mass = mass;
            best_total = votes.total_matched;
            shift = candidate;
            best_index = idx;
        }
        if (best_mass == 0 && votes.total_matched > best_total) {
            best_total = votes.total_matched;  // 还没有可信的位移：记下最像的那个，没接上时写进日志
            shift = candidate;
            best_index = idx;
        }
        evaluated.emplace_back(candidate, std::move(votes));
    }
    const Votes best = best_index >= 0 ? evaluated[static_cast<std::size_t>(best_index)].second : Votes{};
    // 认不准：同意 shift 的那几条，换成别的位移也差不多对得上（内容在重复，如表格的格线）。
    // 只在这几条里比：别的条支持别的位移（侧栏挪得少）不算认不准
    int runner_up = 0;
    int agreeing_matched = 0;
    if (best_mass > 0) {
        const auto agrees = [&best](std::size_t band) {
            return best.features[band] >= kMinFeatureRows && best.matched[band] >= kMinFeatureMatch * best.features[band];
        };
        for (std::size_t band = 0; band < best.features.size(); ++band) {
            agreeing_matched += agrees(band) ? best.matched[band] : 0;
        }
        for (const auto& [candidate, other] : evaluated) {
            if (candidate == shift) {
                continue;
            }
            int sum = 0;
            for (std::size_t band = 0; band < best.features.size(); ++band) {
                sum += agrees(band) ? other.matched[band] : 0;
            }
            runner_up = std::max(runner_up, sum);
        }
    }
    bool matched = best_mass > 0 && runner_up < kMaxRunnerUp * agreeing_matched;
    bool fuzzy_used = false;
    FuzzyMatch fuzzy;

    // 二阶段：精确哈希失配时（固定背景图、半透明叠底、水印、150% DPI 亚像素 ClearType 抗锯齿），
    // 自动退回背景抑制高通 NCC 容错匹配
    if (!matched && !small_change) {
        fuzzy = match_fuzzy(previous_, frame, columns, top, content, max_shift);
        if (fuzzy.matched) {
            shift = fuzzy.shift;
            matched = true;
            fuzzy_used = true;
        }
    }

    if (!matched) {
        // 只有零散少量行在动（闪烁光标、单行状态动画）：不算滚过头，也不更新上一帧
        if (changed_rows * 5 < content) {
            return Result::NoChange;
        }
        // 找不到能接上的位移，可上下大半截原地没动（被当成了顶栏、底栏），或者变的只是一小块：是原地变了
        // （图片刚加载出来、轮播图换了、浮出来一个按钮），不是滚过头了。滚过头时整片内容都在变，只剩真正的顶栏、底栏没动。
        // 这一帧当"上一帧"：不然以后每帧都和变之前的那帧比，一滚就对不上，而且越滚越远，再也接不上
        if (top + bottom >= content || small_change) {
            refresh_changed_rows(frame, top, bottom);
            previous_ = std::move(frame);
            lost_reported_ = false;
            return Result::NoChange;
        }
        if (!lost_reported_) {
            // 一串"没接上"只记第一次（高频截帧，全记下来日志就满了）
            lost_reported_ = true;
            std::string bands_text;
            for (std::size_t band = 0; band < best.features.size(); ++band) {
                bands_text += std::format("{}{}/{}", band == 0 ? "" : " ", best.matched[band], best.features[band]);
            }
            log_info("长截图没接上：中间 {} 行在变（顶栏 {}、底栏 {}），{} 列；精确比最优位移 {}（{} 条：{}，"
                     "同意特征行 {}、对上 {}、次优 {}）；容错比最优位移 {}（同意条 {}/{}，相关 {:.2f}，次优 {:.2f}）",
                     content, top, bottom, columns.size(), shift, best.features.size(),
                     bands_text.empty() ? "无精确行匹配" : bands_text, best_mass, agreeing_matched, runner_up,
                     fuzzy.shift, fuzzy.agreeing_bands, fuzzy.active_bands, fuzzy.score, fuzzy.runner_up);
        }
        return Result::Lost;
    }
    lost_reported_ = false;

    // 接上了：按这个位移挑出跟着滚的列重新量一遍（固定顶栏、底栏这时才量得准：两边侧栏里的高亮在变，整行量会把底栏量少），
    // 再看哪些行上一帧是纯色、这一帧有了内容
    if (std::vector<int> scrolling =
            scrolling_columns(previous_, frame, columns, shift, fuzzy_used ? kFuzzyColumnTolerance : 0);
        scrolling.size() >= std::min<std::size_t>(kMinScrollingColumns, columns.size()) && scrolling.size() < columns.size()) {
        columns = std::move(scrolling);
        measure();
        if (top + std::abs(shift) >= height_ - bottom) {
            // 跟着滚的列在重叠部分里一模一样（几乎不可能）：量不出顶栏底栏，按全部动了的列来
            columns = moving_columns(previous_, frame);
            measure();
        }
    }
    const int down = std::max(shift, 0);  // 往下滚了几行（内容往上挪）
    const int up = std::max(-shift, 0);   // 往上滚了几行（内容往下挪）

    // 框在结果最下面（一直往下滚过来的）：结果最后 bottom 行就是这一帧的固定底栏
    if (base_ + height_ == result_rows_) {
        footer_rows_ = bottom;
    }
    header_rows_ = top;

    // 重叠部分里上一帧还是一种颜色（懒加载的灰色占位、没画出来的空白）、这一帧已经有了内容的行：结果里换成新的，
    // 长图里就不会留着一块灰。只换"上一帧是纯色"的行：悬浮按钮这种原地不动的东西对不上的行不换，不然会被一路拖成一串
    for (int i = 0; top + down + up + i < height_ - bottom; ++i) {
        const int previous_row = top + down + i;
        if (previous.flat[static_cast<std::size_t>(previous_row)] != 0 && !same(previous_row, top + up + i)) {
            refresh_row(frame, top + up + i, previous_row);
        }
    }

    int added = 0;
    if (down > 0) {
        // 往下滚：这一帧第 r 行在结果里是第 base_ + down + r 行。超出结果内容末尾（固定底栏之前）的是新露出来的，
        // 去掉底栏、接上新内容、再放回这一帧的底栏。框还在结果中间（往上滚回去过）、没滚到末尾时只是挪位置
        const int content_end = result_rows_ - footer_rows_;
        const int end_row = height_ - bottom;  // 这一帧内容的最后一行之后
        if (base_ + down + end_row >= content_end) {
            const int first_new = std::max(top, content_end - base_ - down);
            const int room = max_height_ - content_end - bottom;  // 到上限前还能接多少行
            added = std::clamp(end_row - first_new, 0, std::max(0, room));
            result_.resize(static_cast<std::size_t>(content_end) * static_cast<std::size_t>(width_));
            result_rows_ = content_end;
            append_rows(frame, first_new, added);
            append_rows(frame, end_row, bottom);
            footer_rows_ = bottom;
        }
        base_ += down;
    } else {
        // 往上滚：这一帧第 r 行在结果里是第 base_ - up + r 行。内容第一行（top）算出来落进了顶栏里，
        // 说明露出了比结果最上面还靠上的内容：插到顶栏下面
        const int position = base_ - up + top;
        if (position < header_rows_) {
            const int count = header_rows_ - position;
            const int insert = std::clamp(max_height_ - result_rows_, 0, count);  // 到上限了只插紧挨着已有内容的那几行
            const int first = top + count - insert;
            const auto begin = frame.begin() + static_cast<std::ptrdiff_t>(first) * width_;
            result_.insert(result_.begin() + static_cast<std::ptrdiff_t>(header_rows_) * width_, begin,
                           begin + static_cast<std::ptrdiff_t>(insert) * width_);
            result_rows_ += insert;
            added = -insert;
            base_ = header_rows_ - first;  // 插进去的第一行（这一帧第 first 行）在结果里是第 header_rows_ 行
        } else {
            base_ -= up;
        }
    }
    last_shift_ = added;
    previous_ = std::move(frame);
    return result_rows_ >= max_height_ ? Result::Full : Result::Appended;
}

}  // namespace mp
