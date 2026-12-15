#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mp {

// 文字识别（OCR）得到的一个"词"：文字（UTF-8）和它在图里的左右边界（像素）
struct OcrWord {
    std::string text;
    double left = 0.0;
    double right = 0.0;
};

// 把一行里识别出的"词"拼回文字（UTF-8）。
//
// Windows 自带的识别引擎按词返回结果：英文一个单词算一个词，中文、日文常常一个字就是一个词。
// 直接用空格连起来，中文会变成"你 好 世 界"；全部直接相连，又会把"使用 Qt 开发"里原有的空格吃掉。
// 规则：
//   - 两边都是拉丁字母、数字这类靠空格分词的文字：一定补空格（引擎正是在空格处把它们分开的）；
//     例外是数字挨着数字：引擎偶尔把一个数拆成两个词（"10" 认成 "1""0"），这时也按下面的间隙规则判断
//   - 挨着全角标点（，。、「」等，自带留白）：不补空格
//   - 其余挨着中日韩文字的情况：看两个词之间的空隙，超过字高的 kOcrSpaceGapRatio 倍才算原文有空格
// line_height 是这一行的字高（像素），传 0 表示不知道，这时挨着中日韩文字一律不补空格。
// 例（字高 30 像素）：
//   {"Hello"}{"World"}                       -> "Hello World"
//   {"你"}{"好"}，间隙 3 像素                 -> "你好"
//   {"使"}{"用"}{"Qt"}，"用"和"Qt"间隙 11 像素 -> "使用 Qt"
// 空词会被跳过。
[[nodiscard]] std::string join_ocr_words(std::span<const OcrWord> words, double line_height);

// 空隙超过字高的这个倍数才算"原文这里有个空格"：
// 30 像素的雅黑里，相邻两个汉字的墨迹间隙约 3~5 像素（0.1~0.17 倍字高），
// 中英文之间的一个空格约 10~12 像素（0.33~0.4 倍），取中间值 0.25
inline constexpr double kOcrSpaceGapRatio = 0.25;

// ---- 识别结果整理成段落（翻译用） ----
// 识别引擎按"视觉上的一行"返回结果。正文折行后一句话被拆在好几行里，逐行翻译会把句子拦腰截断、译得很差；
// 而界面截图里的按钮、菜单项上下挨着，又不能拼成一句。下面的函数按几何位置把真正折行的正文合并成段落。

// 识别出的一行：文字和它在图里的位置（像素）
struct OcrLineBox {
    std::string text;
    double left = 0.0;
    double top = 0.0;
    double width = 0.0;
    double height = 0.0;
};

// 把折行的正文合并成段落，短行（按钮、菜单、标题）各自成段。上一行和下一行合并要同时满足（h 是两行的平均字高）：
//   - 字高相近：大的不超过小的 kParagraphHeightRatio 倍（标题和正文分开）
//   - 上下紧挨：行间空白在 -kParagraphOverlapRatio·h ~ kParagraphGapRatio·h 之间（识别框有误差，略微重叠也算）
//   - 左边对齐：相差不超过 kParagraphAlignRatio·h；段落第一行可以比第二行往右缩进最多 kParagraphIndentRatio·h（首行缩进）
//   - 上一行是"写满了才折下来"的：不短于本段最宽一行的 kParagraphFullRatio，而且至少 kParagraphMinWidthRatio·h 长
// 例：菜单里"打开""保存"上下挨着、左边对齐，但都很短，不会被拼成"打开保存"。
// 返回每段包含的行号；段内、段与段之间都保持原来的顺序
[[nodiscard]] std::vector<std::vector<std::size_t>> group_ocr_paragraphs(std::span<const OcrLineBox> lines);

inline constexpr double kParagraphHeightRatio = 1.3;
inline constexpr double kParagraphOverlapRatio = 0.3;
inline constexpr double kParagraphGapRatio = 0.8;     // 常见的 1.2~1.6 倍行距，行间空白是 0.2~0.6 倍字高
inline constexpr double kParagraphAlignRatio = 1.0;
inline constexpr double kParagraphIndentRatio = 2.5;  // 中文首行缩进两个字
inline constexpr double kParagraphFullRatio = 0.75;
inline constexpr double kParagraphMinWidthRatio = 8.0;  // 约 8 个汉字或 16 个英文字母：再短就像按钮、菜单项

// 把一段里的几行拼成一句：两边都是拉丁字母、数字时补空格；挨着中日韩文字、全角标点时直接相连；
// 英文行尾的连字符：后面接小写字母是断词，去掉连字符直接接上；接大写字母、数字是复合词，保留连字符直接接上。
// 每行两头的空白先去掉，空行跳过。
// 例：{"The quick brown", "fox jumps"} -> "The quick brown fox jumps"；{"这是第一", "行文字"} -> "这是第一行文字"；
//     {"inter-", "national"} -> "international"；{"Wi-", "Fi"} -> "Wi-Fi"
[[nodiscard]] std::string join_ocr_lines(std::span<const std::string> lines);

// 翻译的"自动"目标语言：原文以汉字为主（汉字不少于拉丁字母数的三分之一，且没有成片的假名、谚文）时返回 "en"，
// 否则返回 "zh"（英文、日文、韩文等都译成简体中文）。
// 例："使用 Qt 开发" -> "en"；"Hello world" -> "zh"；"こんにちは世界" -> "zh"；空文字 -> "zh"
[[nodiscard]] std::string auto_target_language(std::string_view text);

}  // namespace mp
