#include "core/ocr_text.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace mp {
namespace {

// 测试里统一假设字高 30 像素：空格阈值是 30 × 0.25 = 7.5 像素
constexpr double kLineHeight = 30.0;

// 按"文字 + 和前一个词的间隙"造一行词：每个字符宽 30 像素，词从左到右依次排开。
// 例：{{"你", 0}, {"好", 3}} 表示"好"紧挨着"你"、中间空 3 像素
std::vector<OcrWord> layout(const std::vector<std::pair<std::string, double>>& items) {
    std::vector<OcrWord> words;
    double x = 0.0;
    for (const auto& [text, gap] : items) {
        x += gap;
        const double width = 30.0 * static_cast<double>(text.size());
        words.push_back({text, x, x + width});
        x += width;
    }
    return words;
}

std::string join(const std::vector<std::pair<std::string, double>>& items, double line_height = kLineHeight) {
    return join_ocr_words(layout(items), line_height);
}

TEST(OcrTextTest, LatinWordsAlwaysGetSpaces) {
    // 引擎正是在空格处把英文单词分开的，间隙大小无所谓
    EXPECT_EQ(join({{"Hello", 0}, {"World", 2}}), "Hello World");
    EXPECT_EQ(join({{"v1.2", 0}, {"build", 1}, {"345", 1}}), "v1.2 build 345");
}

TEST(OcrTextTest, ChineseCharactersWithSmallGapsAreJoined) {
    // 一个汉字一个词，字间墨迹间隙 3~5 像素：拼回去不能夹空格
    EXPECT_EQ(join({{"你", 0}, {"好", 3}, {"世", 4}, {"界", 5}}), "你好世界");
}

TEST(OcrTextTest, KeepsRealSpacesBetweenChineseAndLatin) {
    // "使用 Qt 6 和 FFmpeg"：中英文之间原文有空格，间隙 11 像素 > 7.5
    EXPECT_EQ(join({{"使", 0}, {"用", 4}, {"Qt", 11}, {"6", 9}, {"和", 11}, {"FFmpeg", 11}}),
              "使用 Qt 6 和 FFmpeg");
    // 原文没空格（"使用Qt"）：间隙只有 3 像素
    EXPECT_EQ(join({{"使", 0}, {"用", 4}, {"Qt", 3}}), "使用Qt");
}

TEST(OcrTextTest, NoSpaceNextToFullWidthPunctuation) {
    // 全角逗号的字形靠左，右边留白很大（这里间隙 16 像素），但不能因此补空格
    EXPECT_EQ(join({{"你", 0}, {"好", 3}, {"，", 3}, {"世", 16}, {"界", 3}}), "你好，世界");
    EXPECT_EQ(join({{"《", 0}, {"三", 14}, {"体", 3}, {"》", 3}}), "《三体》");
    EXPECT_EQ(join({{"（", 0}, {"OK", 15}, {"）", 2}}), "（OK）");
}

TEST(OcrTextTest, KoreanWordsKeepTheirSpaces) {
    // 韩文按词留空格：词内间隙小、词间间隙大
    EXPECT_EQ(join({{"안녕", 0}, {"하세요", 12}}), "안녕 하세요");
    EXPECT_EQ(join({{"こん", 0}, {"にちは", 2}}), "こんにちは");
}

TEST(OcrTextTest, DigitsSplitByTheEngineAreRejoined) {
    // "Line 10"：引擎把 10 拆成 "1" 和 "0"，两者紧挨着（间隙 2 像素）：拼回 10，不能变成 "1 0"
    EXPECT_EQ(join({{"Line", 0}, {"1", 9}, {"0", 2}}), "Line 10");
    // 两个数之间原文真有空格（间隙 10 像素 > 7.5）：保留
    EXPECT_EQ(join({{"12", 0}, {"34", 10}}), "12 34");
    // 不知道字高时没法判断，照拉丁文字的老规矩补空格
    EXPECT_EQ(join({{"1", 0}, {"0", 2}}, 0.0), "1 0");
}

TEST(OcrTextTest, UnknownLineHeightNeverAddsSpacesNextToCjk) {
    EXPECT_EQ(join({{"使", 0}, {"用", 4}, {"Qt", 11}}, 0.0), "使用Qt");
    EXPECT_EQ(join({{"Hello", 0}, {"World", 2}}, 0.0), "Hello World");
}

TEST(OcrTextTest, SkipsEmptyWords) {
    EXPECT_EQ(join({{"", 0}, {"a", 1}, {"", 1}, {"b", 1}, {"", 1}}), "a b");
    EXPECT_EQ(join({}), "");
}

TEST(OcrTextTest, ToleratesBrokenUtf8) {
    // 残缺的 UTF-8（只有首字节 0xE4）不能越界读，按拉丁字符处理
    EXPECT_EQ(join({{"a", 0}, {std::string("\xE4"), 1}, {"b", 1}}), std::string("a \xE4 b"));
}

// ---- 段落 ----

// 正文行：字高 20 像素，行距 30（行间空白 10 像素 = 0.5 倍字高），宽 600 像素（30 倍字高，远超 8 倍的门槛）
OcrLineBox body_line(double top, double width = 600.0, double left = 100.0) {
    return {"line", left, top, width, 20.0};
}

TEST(OcrParagraphTest, MergesWrappedBodyText) {
    // 三行写满的正文 + 段末短行，后面隔了一个空行（空白 40 像素 = 2 倍字高）再起一段
    const std::vector<OcrLineBox> lines = {body_line(0), body_line(30), body_line(60), body_line(90, 200),
                                           body_line(150), body_line(180, 300)};
    const auto paragraphs = group_ocr_paragraphs(lines);
    ASSERT_EQ(paragraphs.size(), 2u);
    EXPECT_EQ(paragraphs[0], (std::vector<std::size_t>{0, 1, 2, 3}));
    EXPECT_EQ(paragraphs[1], (std::vector<std::size_t>{4, 5}));
}

TEST(OcrParagraphTest, KeepsShortUiLabelsApart) {
    // 菜单："打开""保存""另存为"：上下挨着、左边对齐，但每项只有三四倍字高宽
    const std::vector<OcrLineBox> lines = {body_line(0, 60), body_line(30, 60), body_line(60, 90)};
    EXPECT_EQ(group_ocr_paragraphs(lines).size(), 3u);
}

TEST(OcrParagraphTest, AllowsFirstLineIndentOnly) {
    // 首行缩进两个字（40 像素）：能接上
    const std::vector<OcrLineBox> indented = {body_line(0, 560, 140), body_line(30), body_line(60)};
    EXPECT_EQ(group_ocr_paragraphs(indented).size(), 1u);
    // 第二行往右缩进（像列表里的子项），不算同一段
    const std::vector<OcrLineBox> nested = {body_line(0), body_line(30, 560, 140)};
    EXPECT_EQ(group_ocr_paragraphs(nested).size(), 2u);
}

TEST(OcrParagraphTest, SeparatesHeadingsAndFarApartLines) {
    // 标题字高 32、正文 20：高度差太多，即使挨着也不合并
    OcrLineBox heading{"title", 100.0, 0.0, 600.0, 32.0};
    const std::vector<OcrLineBox> lines = {heading, body_line(40), body_line(70)};
    const auto paragraphs = group_ocr_paragraphs(lines);
    ASSERT_EQ(paragraphs.size(), 2u);
    EXPECT_EQ(paragraphs[1], (std::vector<std::size_t>{1, 2}));
    // 同一高度、左右并排的两块（表格的两列）：上下重叠一整行，不合并
    const std::vector<OcrLineBox> columns = {body_line(0, 300, 0), body_line(0, 300, 400)};
    EXPECT_EQ(group_ocr_paragraphs(columns).size(), 2u);
    EXPECT_TRUE(group_ocr_paragraphs({}).empty());
}

TEST(OcrParagraphTest, JoinsLinesBySpacingRules) {
    using Lines = std::vector<std::string>;
    EXPECT_EQ(join_ocr_lines(Lines{"The quick brown", "fox jumps"}), "The quick brown fox jumps");
    EXPECT_EQ(join_ocr_lines(Lines{"这是第一", "行文字"}), "这是第一行文字");
    EXPECT_EQ(join_ocr_lines(Lines{"inter-", "national"}), "international");
    // 连字符后面是大写字母、数字：复合词自带的连字符，保留下来、也不补空格
    EXPECT_EQ(join_ocr_lines(Lines{"Wi-", "Fi"}), "Wi-Fi");
    EXPECT_EQ(join_ocr_lines(Lines{"COVID-", "19"}), "COVID-19");
    // 中文句号、英文逗号、首尾空白、空行
    EXPECT_EQ(join_ocr_lines(Lines{"  第一句。", "", "Second, ", " third"}), "第一句。Second, third");
    EXPECT_EQ(join_ocr_lines(Lines{}), "");
}

TEST(OcrParagraphTest, PicksAutoTargetLanguage) {
    EXPECT_EQ(auto_target_language("Hello world"), "zh");
    EXPECT_EQ(auto_target_language("你好世界"), "en");
    EXPECT_EQ(auto_target_language("使用 Qt 开发"), "en");
    EXPECT_EQ(auto_target_language("こんにちは世界"), "zh");          // 日文
    EXPECT_EQ(auto_target_language("東京都庁で会議が開催された"), "zh");  // 汉字多的日文：假名 5 个、汉字 8 个
    EXPECT_EQ(auto_target_language("안녕하세요"), "zh");               // 韩文
    EXPECT_EQ(auto_target_language("Привет, мир"), "zh");             // 俄文
    EXPECT_EQ(auto_target_language(""), "zh");
    // 英文为主、夹着一个中文名字：19 个字母、2 个汉字（2 × 3 < 19）
    EXPECT_EQ(auto_target_language("Meeting with 张三 tomorrow"), "zh");
}

}  // namespace
}  // namespace mp
