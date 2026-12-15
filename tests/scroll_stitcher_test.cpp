#include "core/scroll_stitcher.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace mp {
namespace {

// 一张很高的"网页"：每一行的颜色由行号算出来，行行不同（相当于满屏文字）
std::vector<std::uint32_t> make_page(int width, int height) {
    std::vector<std::uint32_t> page(static_cast<std::size_t>(width * height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            std::uint32_t value = static_cast<std::uint32_t>(y) * 2654435761u + static_cast<std::uint32_t>(x / 8) * 40503u;
            page[static_cast<std::size_t>(y * width + x)] = value & 0x00FFFFFFu;
        }
    }
    return page;
}

// 从 page 第 offset 行开始截 rows 行（模拟滚动到 offset 时看到的区域）
std::vector<std::uint32_t> rows_of(const std::vector<std::uint32_t>& page, int width, int offset, int rows) {
    return {page.begin() + static_cast<std::ptrdiff_t>(offset) * width,
            page.begin() + static_cast<std::ptrdiff_t>(offset + rows) * width};
}

std::vector<std::uint32_t> concat(std::initializer_list<std::vector<std::uint32_t>> parts) {
    std::vector<std::uint32_t> all;
    for (const auto& part : parts) {
        all.insert(all.end(), part.begin(), part.end());
    }
    return all;
}

TEST(ScrollStitcherTest, AppendsNewlyRevealedRows) {
    constexpr int kWidth = 64;
    const auto page = make_page(kWidth, 600);
    ScrollStitcher stitcher(kWidth, 100);
    // 依次滚到第 0、30、70、120 行：每次往下接 30、40、50 行，最后正好是网页的前 220 行
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 0, 100), kWidth), ScrollStitcher::Result::First);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 30, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 30);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 70, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 120, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.height(), 220);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 0, 220));
}

TEST(ScrollStitcherTest, KeepsFixedHeaderAndFooterOnce) {
    constexpr int kWidth = 64;
    const auto page = make_page(kWidth, 600);
    // 固定顶栏 10 行、底栏 10 行（颜色和网页内容都不一样），中间 80 行随滚动变化
    const std::vector<std::uint32_t> header(10 * kWidth, 0x112233);
    const std::vector<std::uint32_t> footer(10 * kWidth, 0x445566);
    auto frame_at = [&](int offset) { return concat({header, rows_of(page, kWidth, offset, 80), footer}); };
    ScrollStitcher stitcher(kWidth, 100);
    stitcher.add_frame(frame_at(0), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(25), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.add_frame(frame_at(60), kWidth), ScrollStitcher::Result::Appended);
    // 顶栏 + 网页第 0~139 行 + 底栏：顶栏、底栏都只出现一次
    EXPECT_EQ(stitcher.height(), 10 + 140 + 10);
    EXPECT_EQ(stitcher.pixels(), concat({header, rows_of(page, kWidth, 0, 140), footer}));
}

TEST(ScrollStitcherTest, SameFrameIsNoChange) {
    constexpr int kWidth = 32;
    const auto page = make_page(kWidth, 200);
    ScrollStitcher stitcher(kWidth, 50);
    stitcher.add_frame(rows_of(page, kWidth, 0, 50), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 0, 50), kWidth), ScrollStitcher::Result::NoChange);
    EXPECT_EQ(stitcher.height(), 50);
}

TEST(ScrollStitcherTest, LostWhenScrolledPastOverlapThenRecovers) {
    constexpr int kWidth = 32;
    const auto page = make_page(kWidth, 400);
    ScrollStitcher stitcher(kWidth, 100);
    stitcher.add_frame(rows_of(page, kWidth, 0, 100), kWidth);
    // 一下滚了 150 行，比区域还高，和上一帧完全没有重叠：对不上，这帧不用
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 150, 100), kWidth), ScrollStitcher::Result::Lost);
    EXPECT_EQ(stitcher.height(), 100);
    // 用户往回滚到 60：和"上一次接上的那帧"（第 0 行）比，又能接上
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 60, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 0, 160));
}

TEST(ScrollStitcherTest, SparseDocumentStillFindsShift) {
    constexpr int kWidth = 48;
    // 稀疏的文档：每 37 行才有一行"文字"，其余全是白底。滚了 20 行：空白行在任何位移下都对得上，
    // 只能靠文字行判断，应当认出正好是 20
    std::vector<std::uint32_t> page(static_cast<std::size_t>(kWidth * 400), 0xFFFFFF);
    for (int y = 0; y < 400; y += 37) {
        for (int x = 0; x < kWidth; ++x) {
            page[static_cast<std::size_t>(y * kWidth + x)] = static_cast<std::uint32_t>(y * 977 + x) & 0xFFFFFFu;
        }
    }
    ScrollStitcher stitcher(kWidth, 120);
    stitcher.add_frame(rows_of(page, kWidth, 0, 120), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 20, 120), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 20);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 0, 140));
}

TEST(ScrollStitcherTest, IgnoresMovingScrollbarOnWideRegions) {
    constexpr int kWidth = 400;  // 宽于 320：比较时忽略最右边 32 列
    auto page = make_page(kWidth, 500);
    ScrollStitcher stitcher(kWidth, 100);
    // 最右边 20 列模拟滚动条：滑块（一段深色）的位置随滚动变化，不能妨碍对齐
    auto frame_at = [&](int offset) {
        auto frame = rows_of(page, kWidth, offset, 100);
        for (int y = 0; y < 100; ++y) {
            for (int x = kWidth - 20; x < kWidth; ++x) {
                const bool thumb = y >= offset / 5 && y < offset / 5 + 20;
                frame[static_cast<std::size_t>(y * kWidth + x)] = thumb ? 0x333333u : 0xEEEEEEu;
            }
        }
        return frame;
    };
    stitcher.add_frame(frame_at(0), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(40), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 40);
    EXPECT_EQ(stitcher.height(), 140);
}

// 选区左边带着一条不跟着滚的侧边栏（网页的固定目录、聊天软件的会话列表、多框进去的窗口边）：
// 侧边栏每行不一样，以前整行一起比，滚了以后左边对不上、右边对得上，整行都算对不上 → 一直"没接上"
TEST(ScrollStitcherTest, StaticSidebarStripDoesNotBreakMatching) {
    constexpr int kWidth = 200;
    constexpr int kSidebar = 60;
    const auto page = make_page(kWidth, 600);
    const auto sidebar_page = make_page(kSidebar, 100);  // 侧边栏自己的内容，固定在屏幕上
    auto frame_at = [&](int offset) {
        auto frame = rows_of(page, kWidth, offset, 100);
        for (int y = 0; y < 100; ++y) {
            for (int x = 0; x < kSidebar; ++x) {
                frame[static_cast<std::size_t>(y * kWidth + x)] = sidebar_page[static_cast<std::size_t>(y * kSidebar + x)] ^ 0x5A5A5Au;
            }
        }
        return frame;
    };
    ScrollStitcher stitcher(kWidth, 100);
    stitcher.add_frame(frame_at(0), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(30), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 30);
    EXPECT_EQ(stitcher.add_frame(frame_at(75), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 45);
    EXPECT_EQ(stitcher.height(), 175);
}

// 往下滚时图片才加载出来（网页的懒加载）：上一帧那块还是灰色占位，这一帧已经是图片，而且往上挪了。
// 占位那块对不上不要紧，别的文字行都对得上就是接上了；以后的帧也照常能接
TEST(ScrollStitcherTest, LazyLoadedImageInOverlapStillMatches) {
    constexpr int kWidth = 64;
    auto loaded = make_page(kWidth, 600);
    auto placeholder = loaded;
    // 网页第 60～139 行是一张图片（占了框的一半）：加载前是一片灰
    for (int y = 60; y < 140; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            placeholder[static_cast<std::size_t>(y * kWidth + x)] = 0xCCCCCCu;
        }
    }
    ScrollStitcher stitcher(kWidth, 160);
    stitcher.add_frame(rows_of(placeholder, kWidth, 0, 160), kWidth);  // 图片整个在框里，还是灰的
    EXPECT_EQ(stitcher.add_frame(rows_of(loaded, kWidth, 40, 160), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 40);
    EXPECT_EQ(stitcher.add_frame(rows_of(loaded, kWidth, 90, 160), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 50);
    EXPECT_EQ(stitcher.height(), 250);
}

// 没滚动，只是框里一块画面原地变了（图片刚加载出来、轮播图换了一张）：不算"没接上"，
// 而且拼好的图里那块换成新的（不然长图里留着灰色占位）
TEST(ScrollStitcherTest, InPlaceChangeIsNoChangeAndRefreshesResult) {
    constexpr int kWidth = 64;
    auto loaded = make_page(kWidth, 300);
    auto placeholder = loaded;
    for (int y = 40; y < 100; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            placeholder[static_cast<std::size_t>(y * kWidth + x)] = 0xCCCCCCu;
        }
    }
    ScrollStitcher stitcher(kWidth, 120);
    stitcher.add_frame(rows_of(placeholder, kWidth, 0, 120), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(loaded, kWidth, 0, 120), kWidth), ScrollStitcher::Result::NoChange);
    EXPECT_EQ(stitcher.pixels(), rows_of(loaded, kWidth, 0, 120));
    EXPECT_EQ(stitcher.add_frame(rows_of(loaded, kWidth, 30, 120), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.pixels(), rows_of(loaded, kWidth, 0, 150));
}

// 网页两边是固定的目录（维基百科、MDN 那样），目录里"当前章节"的高亮跟着滚动换到下一项：
// 目录那几列不是一模一样（高亮在变），以前整行一起比，滚了以后整行都对不上 → 一直"没接上"
TEST(ScrollStitcherTest, SidebarWithMovingHighlightStillMatches) {
    constexpr int kWidth = 240;
    constexpr int kSidebar = 60;
    const auto page = make_page(kWidth, 800);
    const auto sidebar = make_page(kSidebar, 160);
    auto frame_at = [&](int offset) {
        auto frame = rows_of(page, kWidth, offset, 160);
        const int highlight = 20 + offset / 4;  // 高亮的那一项跟着滚动往下走
        for (int y = 0; y < 160; ++y) {
            for (int x = 0; x < kSidebar; ++x) {
                const bool lit = y >= highlight && y < highlight + 12;
                frame[static_cast<std::size_t>(y * kWidth + x)] =
                    lit ? 0x3366CCu : sidebar[static_cast<std::size_t>(y * kSidebar + x)] ^ 0x5A5A5Au;
            }
        }
        return frame;
    };
    ScrollStitcher stitcher(kWidth, 160);
    stitcher.add_frame(frame_at(0), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(40), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 40);
    EXPECT_EQ(stitcher.add_frame(frame_at(90), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 50);
}

// 网页顶上的横幅滚走那一下：两边吸顶的侧栏只挪了横幅那么高（12 行），正文挪了 30 行。两个位移各有几条支持，
// 要接的是正文那个（内容多的），不能因为"两个位移都像"就不接
TEST(ScrollStitcherTest, TwoSpeedScrollFollowsMainContent) {
    constexpr int kWidth = 320;
    constexpr int kSidebar = 50;  // 左边一条侧栏，正文占剩下的
    const auto page = make_page(kWidth, 800);
    const auto sidebar = make_page(kSidebar, 400);
    auto frame_at = [&](int content_offset, int sidebar_offset) {
        auto frame = rows_of(page, kWidth, content_offset, 160);
        for (int y = 0; y < 160; ++y) {
            for (int x = 0; x < kSidebar; ++x) {
                frame[static_cast<std::size_t>(y * kWidth + x)] =
                    sidebar[static_cast<std::size_t>((y + sidebar_offset) * kSidebar + x)] ^ 0x5A5A5Au;
            }
        }
        return frame;
    };
    ScrollStitcher stitcher(kWidth, 160);
    stitcher.add_frame(frame_at(0, 0), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(30, 12), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 30);
}

// 滚了几下以后右下角浮出一个「回到顶部」按钮（原地出现的一小块）：算没滚动，而且以后和有按钮的这一帧比。
// 以前当成"没接上"，"上一帧"停在没按钮的那帧，后面一滚就越比越远，再也接不上
TEST(ScrollStitcherTest, SmallFloatingButtonAppearingIsNoChange) {
    constexpr int kWidth = 200;
    const auto page = make_page(kWidth, 800);
    auto frame_at = [&](int offset, bool button) {
        auto frame = rows_of(page, kWidth, offset, 160);
        if (button) {
            for (int y = 120; y < 150; ++y) {
                for (int x = 160; x < 190; ++x) {
                    frame[static_cast<std::size_t>(y * kWidth + x)] = 0x2244AAu;
                }
            }
        }
        return frame;
    };
    ScrollStitcher stitcher(kWidth, 160);
    stitcher.add_frame(frame_at(0, false), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(0, true), kWidth), ScrollStitcher::Result::NoChange);
    EXPECT_EQ(stitcher.add_frame(frame_at(40, true), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 40);
    EXPECT_EQ(stitcher.add_frame(frame_at(85, true), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 45);
}

// 从页面中间开始、往上滚：新露出来的接到上面；再往下滚回去，在拍过的范围里不重复接，滚过原来的末尾才接到下面
TEST(ScrollStitcherTest, ScrollingUpPrependsAboveAndBackDownAppends) {
    constexpr int kWidth = 64;
    const auto page = make_page(kWidth, 600);
    ScrollStitcher stitcher(kWidth, 100);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 200, 100), kWidth), ScrollStitcher::Result::First);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 170, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), -30);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 170, 130));
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 120, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), -50);
    EXPECT_EQ(stitcher.view_top(), 0);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 120, 180));
    // 往下滚回去 40 行：还在拍过的范围里，只是挪了位置
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 160, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 0);
    EXPECT_EQ(stitcher.view_top(), 40);
    EXPECT_EQ(stitcher.height(), 180);
    // 一直滚过原来的末尾（第 300 行）：多出来的 30 行接到下面
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 230, 100), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 30);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 120, 210));
}

// 有固定顶栏、底栏时往上滚：新内容插在顶栏下面，顶栏、底栏都只留一份；之后往下滚过末尾，接在底栏前面
TEST(ScrollStitcherTest, ScrollingUpKeepsFixedHeaderAndFooterOnce) {
    constexpr int kWidth = 64;
    const auto page = make_page(kWidth, 600);
    const std::vector<std::uint32_t> header(10 * kWidth, 0x112233);
    const std::vector<std::uint32_t> footer(10 * kWidth, 0x445566);
    auto frame_at = [&](int offset) { return concat({header, rows_of(page, kWidth, offset, 80), footer}); };
    ScrollStitcher stitcher(kWidth, 100);
    stitcher.add_frame(frame_at(100), kWidth);
    EXPECT_EQ(stitcher.add_frame(frame_at(70), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), -30);
    EXPECT_EQ(stitcher.pixels(), concat({header, rows_of(page, kWidth, 70, 110), footer}));
    EXPECT_EQ(stitcher.add_frame(frame_at(120), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 20);
    EXPECT_EQ(stitcher.pixels(), concat({header, rows_of(page, kWidth, 70, 130), footer}));
}

// 往上滚也受最高高度限制：只插紧挨着已有内容的那几行
TEST(ScrollStitcherTest, ScrollingUpStopsAtMaxHeight) {
    constexpr int kWidth = 32;
    const auto page = make_page(kWidth, 400);
    ScrollStitcher stitcher(kWidth, 100, 120);  // 最高 120 行
    stitcher.add_frame(rows_of(page, kWidth, 200, 100), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 150, 100), kWidth), ScrollStitcher::Result::Full);
    EXPECT_EQ(stitcher.last_shift(), -20);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 180, 120));
}

// 完全不相干的两帧（切到了别的页面）还是对不上
TEST(ScrollStitcherTest, UnrelatedFrameIsLost) {
    constexpr int kWidth = 64;
    const auto page = make_page(kWidth, 300);
    auto other = make_page(kWidth, 300);
    for (auto& pixel : other) {
        pixel = (pixel * 7u + 0x123457u) & 0xFFFFFFu;
    }
    ScrollStitcher stitcher(kWidth, 100);
    stitcher.add_frame(rows_of(page, kWidth, 0, 100), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(other, kWidth, 20, 100), kWidth), ScrollStitcher::Result::Lost);
    EXPECT_EQ(stitcher.height(), 100);
}

TEST(ScrollStitcherTest, StopsAtMaxHeight) {
    constexpr int kWidth = 32;
    const auto page = make_page(kWidth, 400);
    ScrollStitcher stitcher(kWidth, 100, 150);  // 最高 150 行
    stitcher.add_frame(rows_of(page, kWidth, 0, 100), kWidth);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 30, 100), kWidth), ScrollStitcher::Result::Appended);
    // 再滚 50 行会到 180：只接 20 行到 150 就停
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 80, 100), kWidth), ScrollStitcher::Result::Full);
    EXPECT_EQ(stitcher.height(), 150);
    EXPECT_EQ(stitcher.pixels(), rows_of(page, kWidth, 0, 150));
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 120, 100), kWidth), ScrollStitcher::Result::Full);
}

// 固定背景图（如天宫玄金宫殿背景、半透明壁纸/水印网页）：背景一动不动，前景文字和半透明标签在上面滚动并做 alpha 混合。
// 逐像素精确哈希匹配率为 0，但二阶段背景抑制 + 局部高通 NCC 应准确锁定位移（支持往下滚和往上回滚）
TEST(ScrollStitcherTest, FixedBackgroundImageScrollingStillMatches) {
    constexpr int kWidth = 480;
    constexpr int kHeight = 320;
    constexpr int kTotalHeight = 1200;

    // 固定底图：带明暗渐变、云雾起伏与月亮亮斑（模拟宫殿/云雾/月亮背景），位置固定不变
    auto bg_pixel = [](int x, int y) -> std::uint32_t {
        int r = 20 + (x * 40 / kWidth) + (y * 30 / kHeight) + ((x * 3 + y * 5) % 13);
        int g = 24 + ((x + y) * 28 / (kWidth + kHeight)) + ((x * 5 + y * 2) % 11);
        int b = 42 + ((kWidth - x) * 50 / kWidth) + ((x + y * 3) % 15);
        // 右上角固定亮月光晕
        const int dx = x - (kWidth * 3 / 4);
        const int dy = y - (kHeight / 4);
        if (dx * dx + dy * dy < 35 * 35) {
            r += 25;
            g += 25;
            b += 30;
        }
        return (static_cast<std::uint32_t>(std::min(255, r)) << 16) |
               (static_cast<std::uint32_t>(std::min(255, g)) << 8) |
               static_cast<std::uint32_t>(std::min(255, b));
    };
    // 前景文字层：每隔 24 行有一排各不相同的亮色短块（模拟不同文字行与半透明代码标签）
    auto render_frame = [&](int offset) {
        std::vector<std::uint32_t> frame(static_cast<std::size_t>(kWidth * kHeight));
        for (int y = 0; y < kHeight; ++y) {
            const int doc_y = y + offset;
            const int line_id = doc_y / 24;
            const int in_line = doc_y % 24;
            const bool is_text_band = in_line >= 5 && in_line < 17;
            // 每行有不同的水平单词分布与行宽（取高位熵避免低位周期重复）
            const std::uint32_t seed = static_cast<std::uint32_t>(line_id) * 2654435761u + 13579u;
            const int line_end = 140 + static_cast<int>((seed >> 20) % static_cast<std::uint32_t>(kWidth - 188));
            for (int x = 0; x < kWidth; ++x) {
                std::uint32_t bg = bg_pixel(x, y);
                int r = static_cast<int>((bg >> 16) & 0xFFu);
                int g = static_cast<int>((bg >> 8) & 0xFFu);
                int b = static_cast<int>(bg & 0xFFu);
                if (is_text_band && x >= 24 && x < line_end) {
                    const int cell = (x - 24) / 10;
                    const int in_cell = (x - 24) % 10;
                    std::uint32_t h = (seed ^ static_cast<std::uint32_t>(cell * 40503u)) * 2246822519u;
                    h ^= h >> 15;
                    if (((h >> 24) & 3u) != 0 && in_cell < 6) {
                        // 半透明白字叠在固定背景上（alpha = 0.80），每次滚动混合出的 RGB 都与上一帧不同
                        r = (r * 20 + 235 * 80) / 100;
                        g = (g * 20 + 240 * 80) / 100;
                        b = (b * 20 + 248 * 80) / 100;
                    } else if (((h >> 20) & 7u) == 0) {
                        // 半透明代码标签底色
                        r = (r * 65 + 110 * 35) / 100;
                        g = (g * 65 + 95 * 35) / 100;
                        b = (b * 65 + 170 * 35) / 100;
                    }
                }
                frame[static_cast<std::size_t>(y * kWidth + x)] =
                    (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) |
                    static_cast<std::uint32_t>(b);
            }
        }
        return frame;
    };

    ScrollStitcher stitcher(kWidth, kHeight, kTotalHeight);
    EXPECT_EQ(stitcher.add_frame(render_frame(100), kWidth), ScrollStitcher::Result::First);
    EXPECT_EQ(stitcher.add_frame(render_frame(155), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 55);
    EXPECT_EQ(stitcher.add_frame(render_frame(228), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 73);
    EXPECT_EQ(stitcher.height(), kHeight + 55 + 73);
    // 往上滚过原顶部：也应准确认出负位移并前插
    EXPECT_EQ(stitcher.add_frame(render_frame(140), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 0);
    EXPECT_EQ(stitcher.add_frame(render_frame(59), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), -41);
    EXPECT_EQ(stitcher.height(), kHeight + 55 + 73 + 41);
}

// 150% 非整数 DPI 缩放下的 ClearType 亚像素抗锯齿微差：每帧文字边缘有 ±4 灰阶变化导致精确哈希全部失配，
// 二阶段容错匹配应精准找出位移
TEST(ScrollStitcherTest, SubpixelAntialiasingNoiseStillMatches) {
    constexpr int kWidth = 400;
    constexpr int kHeight = 280;
    auto make_text_page = [](int total_h, int noise_phase) {
        std::vector<std::uint32_t> page(static_cast<std::size_t>(kWidth * total_h), 0xFFFFFFu);
        for (int y = 0; y < total_h; ++y) {
            const int line = y / 20;
            const int in_line = y % 20;
            if (in_line < 4 || in_line >= 16) {
                continue;
            }
            const std::uint32_t seed = static_cast<std::uint32_t>(line * 1103515245u + 12345u);
            for (int x = 16; x < kWidth - 40; ++x) {
                const int glyph = (x - 16) / 8;
                const int in_g = (x - 16) % 8;
                const std::uint32_t h = (seed ^ static_cast<std::uint32_t>(glyph * 2654435761u)) >> 8;
                if ((h & 1u) != 0 && in_g < 5) {
                    const int delta = ((x + y + noise_phase) % 3) * 3 - 3;  // ±3 亚像素色差
                    const int r = std::clamp(32 + delta, 0, 255);
                    const int g = std::clamp(36 - delta, 0, 255);
                    const int b = std::clamp(44 + delta, 0, 255);
                    page[static_cast<std::size_t>(y * kWidth + x)] =
                        (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) |
                        static_cast<std::uint32_t>(b);
                }
            }
        }
        return page;
    };

    const auto page_a = make_text_page(800, 0);
    const auto page_b = make_text_page(800, 1);
    const auto page_c = make_text_page(800, 2);
    ScrollStitcher stitcher(kWidth, kHeight);
    EXPECT_EQ(stitcher.add_frame(rows_of(page_a, kWidth, 0, kHeight), kWidth), ScrollStitcher::Result::First);
    EXPECT_EQ(stitcher.add_frame(rows_of(page_b, kWidth, 39, kHeight), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 39);
    EXPECT_EQ(stitcher.add_frame(rows_of(page_c, kWidth, 70, kHeight), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 31);
    EXPECT_EQ(stitcher.height(), kHeight + 70);
}

// 即使在固定背景图上，切换到完全不相干的另一页前景内容时也必须返回 Lost，不可误拼
TEST(ScrollStitcherTest, FixedBackgroundUnrelatedContentStillLost) {
    constexpr int kWidth = 360;
    constexpr int kHeight = 240;
    auto render = [](std::uint32_t page_salt) {
        std::vector<std::uint32_t> frame(static_cast<std::size_t>(kWidth * kHeight));
        for (int y = 0; y < kHeight; ++y) {
            const int line = y / 22;
            const int in_line = y % 22;
            const std::uint32_t seed = static_cast<std::uint32_t>(line * 2654435761u) ^ page_salt;
            for (int x = 0; x < kWidth; ++x) {
                int r = 18 + x * 30 / kWidth;
                int g = 22 + y * 25 / kHeight;
                int b = 40 + (kWidth - x) * 35 / kWidth;
                if (in_line >= 4 && in_line < 16 && x >= 16 && x < kWidth - 36) {
                    const int cell = x / 9;
                    std::uint32_t h = (seed + static_cast<std::uint32_t>(cell * 40503u)) * 2246822519u;
                    h ^= h >> 15;
                    if (((h >> 24) & 3u) == 1 && (x % 9) < 5) {
                        r = 220;
                        g = 225;
                        b = 235;
                    }
                }
                frame[static_cast<std::size_t>(y * kWidth + x)] =
                    (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) |
                    static_cast<std::uint32_t>(b);
            }
        }
        return frame;
    };
    ScrollStitcher stitcher(kWidth, kHeight);
    stitcher.add_frame(render(0x11111111u), kWidth);
    EXPECT_EQ(stitcher.add_frame(render(0x9E3779B9u), kWidth), ScrollStitcher::Result::Lost);
    EXPECT_EQ(stitcher.height(), kHeight);
}

// 大尺寸画面（模拟 2K 屏 1400x900 选区）：验证倒排加速路径精确匹配，不丢帧且位移完全准确
TEST(ScrollStitcherTest, LargeRegionInvertedIndexExactMatch) {
    constexpr int kWidth = 1400;
    constexpr int kHeight = 900;
    const auto page = make_page(kWidth, 1600);
    ScrollStitcher stitcher(kWidth, kHeight);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 0, kHeight), kWidth), ScrollStitcher::Result::First);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 187, kHeight), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 187);
    EXPECT_EQ(stitcher.add_frame(rows_of(page, kWidth, 439, kHeight), kWidth), ScrollStitcher::Result::Appended);
    EXPECT_EQ(stitcher.last_shift(), 252);
    EXPECT_EQ(stitcher.height(), kHeight + 439);
}

}  // namespace
}  // namespace mp
