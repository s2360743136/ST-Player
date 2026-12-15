#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace mp {

// 长截图拼接：同一块屏幕区域、按先后截下来的一串画面（用户在这块区域里上下滚动页面），
// 自动找出每一帧比上一帧挪了多少行：往下滚（内容往上挪）新露出来的接到结果下面，往上滚（内容往下挪）新露出来的
// 接到结果上面（固定顶栏下面）；在已经拍过的范围里来回滚只是挪位置，不重复接。
//
// 区域里不随滚动变化的部分（网页的固定顶栏、底栏）只保留一份：顶栏留在最上面，底栏始终在最下面。
// 比较时忽略最右边一条（宽区域时 32 像素）：滚动条的滑块每次都在动，会让本来对得上的行对不上。
//
// 真实网页常常只有中间一部分在滚：两边固定的目录、侧栏（侧栏里当前章节的高亮还跟着变）、浮在角落的按钮，
// 顶上的横幅滚走那一下吸顶的侧栏和正文挪得还不一样多。所以不整行比，而是把画面竖着分成几条，各条分别找位移、
// 分别看对不对得上，大部分条（按内容多少算）都对得上同一个位移就算接上。判断以上一帧的"特征行"（有内容的行）为准：
// 框里一块原地变了（图片刚加载出来、轮播图换了）只是那几行对不上，不影响
class ScrollStitcher {
public:
    enum class Result {
        First,     // 第一帧
        Appended,  // 接上了新内容
        NoChange,  // 没往下滚（停着、局部动画、一块画面原地变了）
        Lost,      // 和上一帧对不上：滚得太快把重叠部分滚过去了，或者往回滚了。这一帧不用，继续和上一帧比
        Full,      // 拼到上限高度了，不再接
    };

    // width、height：每帧的大小（像素）；max_height：结果最高多少像素，防止无限滚动的页面把内存吃光
    ScrollStitcher(int width, int height, int max_height = 30000);

    // 喂一帧：pixels 是 32 位像素（通道顺序随意，只比较是否相同），stride 是每行的像素数（不是字节数）
    Result add_frame(std::span<const std::uint32_t> pixels, int stride);

    // 最近一次 Appended 新接了多少行：往下滚接在下面是正数，往上滚接在上面是负数，在拍过的范围里来回滚是 0
    [[nodiscard]] int last_shift() const noexcept { return last_shift_; }
    // 框里现在看到的画面，第一行在结果里是第几行（预览显示框所在的那一段用）
    [[nodiscard]] int view_top() const noexcept { return std::max(0, base_); }
    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return result_rows_; }
    // 拼好的结果：逐行存放，宽 width()、高 height()
    [[nodiscard]] const std::vector<std::uint32_t>& pixels() const noexcept { return result_; }

private:
    // 一帧每一行的摘要：只算 columns 里的列（见 moving_columns）
    struct RowInfo {
        std::vector<std::uint64_t> hashes;
        std::vector<char> flat;  // 这一行（参与比较的列）是不是一种颜色：网页懒加载的灰色占位、空白
    };
    // 把动了的列按左右顺序分成几条，每条两帧各一份每行的摘要（见 add_frame 里的分条比）
    struct Bands {
        std::vector<std::vector<std::uint64_t>> before;  // [条][行]：上一帧
        std::vector<std::vector<std::uint64_t>> after;   // [条][行]：这一帧
    };
    // 错开某个位移比的结果：每条里上一帧的特征行有多少、对上了多少
    struct Votes {
        std::vector<int> features;
        std::vector<int> matched;
        int total_matched = 0;
    };

    // 容错匹配（二阶段）：精确哈希受固定背景/半透明/150% DPI 亚像素抗锯齿干扰失效时，
    // 按分条局部水平高通灰度 + 静止背景抑制做由粗到精的归一化互相关（NCC）匹配
    struct FuzzyMatch {
        int shift = 0;
        double score = 0.0;
        double runner_up = 0.0;
        int agreeing_bands = 0;
        int active_bands = 0;
        bool matched = false;
    };

    [[nodiscard]] RowInfo row_info(const std::vector<std::uint32_t>& frame, const std::vector<int>& columns) const;
    // 两帧之间"动了"的列：同一位置上至少有一行不一样（右边的滚动条那一条不算）
    [[nodiscard]] std::vector<int> moving_columns(const std::vector<std::uint32_t>& a,
                                                  const std::vector<std::uint32_t>& b) const;
    [[nodiscard]] Bands make_bands(const std::vector<std::uint32_t>& previous, const std::vector<std::uint32_t>& current,
                                   const std::vector<int>& columns) const;
    // 在第 top 行起的 content 行里错开 shift 行比，各条分别数。shift 为正是往下滚（上一帧第 top+shift+i 行对这一帧第 top+i 行），
    // 为负是往上滚（上一帧第 top+i 行对这一帧第 top-shift+i 行）
    [[nodiscard]] static Votes vote(const Bands& bands, int top, int content, int shift);
    // "同意"这个位移的条（上一帧的特征行大部分对上了）加起来有多少特征行；同意的不到全部的四成（不可信）返回 0
    [[nodiscard]] static int agreement(const Votes& votes);
    // 倒排索引快速收集精确匹配候选位移（大图把 O(H^2) 降到接近 O(H)）
    [[nodiscard]] static std::vector<int> exact_candidates(const Bands& bands, int top, int content, int max_shift);
    // 二阶段容错匹配：抗固定背景图、半透明叠层、150% DPI 亚像素抗锯齿与微弱噪点
    [[nodiscard]] FuzzyMatch match_fuzzy(const std::vector<std::uint32_t>& previous,
                                         const std::vector<std::uint32_t>& current,
                                         const std::vector<int>& columns, int top, int content, int max_shift) const;
    // 按位移 shift 挑出"跟着滚的列"：错开 shift 行比大部分行对得上、而且比原地比更对得上的列（tolerance 允许亚像素微差）
    [[nodiscard]] std::vector<int> scrolling_columns(const std::vector<std::uint32_t>& previous,
                                                     const std::vector<std::uint32_t>& current,
                                                     const std::vector<int>& columns, int shift, int tolerance = 0) const;
    void append_rows(const std::vector<std::uint32_t>& frame, int first_row, int count);
    // 把帧里第 frame_row 行写到结果里上一帧第 previous_row 行的位置（换掉旧版本：占位变成了图片）
    void refresh_row(const std::vector<std::uint32_t>& frame, int frame_row, int previous_row);
    // 原地变了（没滚动）：顶栏、底栏之间和上一帧不一样的行都在结果里换成这一帧的
    void refresh_changed_rows(const std::vector<std::uint32_t>& frame, int top, int bottom);

    int width_;
    int height_;
    int max_height_;
    int hash_width_;  // 参与比较的列数（去掉右边的滚动条）
    std::vector<std::uint32_t> previous_;  // 上一帧（最后一次接上、或者原地刷新过的那帧）
    std::vector<std::uint32_t> result_;
    int result_rows_ = 0;
    int last_shift_ = 0;
    bool lost_reported_ = false;  // 这一串"没接上"已经记过日志了（接上以后清掉）
    // 上一帧第 r 行（顶栏、底栏之间的）在结果里是第 base_ + r 行。往下滚到底时框在结果最下面（base_ + height_ == 结果行数），
    // 往上滚回去以后框在结果中间
    int base_ = 0;
    int header_rows_ = 0;  // 结果最上面这几行是固定顶栏（只留了一份，不对应上一帧的同一行），上次接上时量的
    int footer_rows_ = 0;  // 结果最下面这几行是固定底栏，上次框在结果最下面时量的
};

}  // namespace mp
