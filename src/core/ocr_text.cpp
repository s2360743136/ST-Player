#include "core/ocr_text.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace mp {

namespace {

// 相邻两个字符分别属于哪类，决定中间要不要空格
enum class CharKind {
    Latin,        // 拉丁字母、数字等靠空格分词的文字（也包括认不出的字符）
    Ideograph,    // 汉字、假名、谚文：字与字之间本来就没有空格
    Punctuation,  // 全角标点、中文引号等：字形自带留白，旁边不会再有空格
};

// UTF-8 的续字节（10xxxxxx）
bool is_continuation(unsigned char byte) { return (byte & 0xC0) == 0x80; }

// 解码 text 里从 pos 开始的一个码点；遇到残缺的字节就返回 '?'（当作拉丁字符），不影响拼接。
// length 不为空时写回这个字符占几个字节（残缺时是 1，逐字遍历时跳过坏字节接着往下走）
char32_t decode_at(std::string_view text, std::size_t pos, std::size_t* length_out = nullptr) {
    const auto lead = static_cast<unsigned char>(text[pos]);
    int length = 1;
    char32_t value = lead;
    if (lead >= 0xF0) {
        length = 4;
        value = lead & 0x07;
    } else if (lead >= 0xE0) {
        length = 3;
        value = lead & 0x0F;
    } else if (lead >= 0xC0) {
        length = 2;
        value = lead & 0x1F;
    }
    if (length_out != nullptr) {
        *length_out = 1;
    }
    if (pos + static_cast<std::size_t>(length) > text.size()) {
        return U'?';
    }
    if (length_out != nullptr) {
        *length_out = static_cast<std::size_t>(length);
    }
    for (int i = 1; i < length; ++i) {
        value = (value << 6) | (static_cast<unsigned char>(text[pos + static_cast<std::size_t>(i)]) & 0x3F);
    }
    return value;
}

char32_t first_code_point(std::string_view text) { return decode_at(text, 0); }

char32_t last_code_point(std::string_view text) {
    std::size_t pos = text.size() - 1;
    // 往回跳过续字节，找到最后一个字符的首字节
    while (pos > 0 && is_continuation(static_cast<unsigned char>(text[pos]))) {
        --pos;
    }
    return decode_at(text, pos);
}

CharKind classify(char32_t c) {
    struct Range {
        char32_t first;
        char32_t last;
    };
    static constexpr Range kPunctuation[] = {
        {0x2014, 0x2014},  // 破折号 —
        {0x2018, 0x201F},  // 弯引号 ‘’“”
        {0x2026, 0x2026},  // 省略号 …
        {0x3000, 0x303F},  // 中日韩标点：、。「」《》等
        {0xFE10, 0xFE1F},  // 竖排标点
        {0xFE30, 0xFE4F},  // 兼容形式
        {0xFF00, 0xFFEF},  // 全角字符：，！？（）等
    };
    static constexpr Range kIdeographs[] = {
        {0x1100, 0x11FF},    // 谚文字母
        {0x2E80, 0x2FDF},    // 部首
        {0x3040, 0x30FF},    // 平假名、片假名
        {0x3100, 0x31FF},    // 注音、谚文兼容字母、片假名扩展
        {0x3400, 0x4DBF},    // 扩展 A
        {0x4E00, 0x9FFF},    // 基本汉字
        {0xAC00, 0xD7AF},    // 谚文音节
        {0xF900, 0xFAFF},    // 兼容汉字
        {0x20000, 0x3134F},  // 扩展 B 及以后
    };
    for (const Range& range : kPunctuation) {
        if (c >= range.first && c <= range.last) {
            return CharKind::Punctuation;
        }
    }
    for (const Range& range : kIdeographs) {
        if (c >= range.first && c <= range.last) {
            return CharKind::Ideograph;
        }
    }
    return CharKind::Latin;
}

bool is_digit(char32_t c) { return c >= U'0' && c <= U'9'; }

bool needs_space(const OcrWord& previous, const OcrWord& next, double line_height) {
    const char32_t last = last_code_point(previous.text);
    const char32_t first = first_code_point(next.text);
    const CharKind before = classify(last);
    const CharKind after = classify(first);
    if (before == CharKind::Punctuation || after == CharKind::Punctuation) {
        return false;
    }
    const bool wide_gap = line_height > 0.0 && next.left - previous.right > line_height * kOcrSpaceGapRatio;
    if (before == CharKind::Latin && after == CharKind::Latin) {
        // 数字挨着数字：引擎偶尔把一个数拆成两个词（"10" 认成 "1" 和 "0"），这时按间隙判断；不知道字高时照常补空格
        if (is_digit(last) && is_digit(first) && line_height > 0.0) {
            return wide_gap;
        }
        return true;
    }
    return wide_gap;
}

}  // namespace

std::string join_ocr_words(std::span<const OcrWord> words, double line_height) {
    std::string line;
    const OcrWord* previous = nullptr;
    for (const OcrWord& word : words) {
        if (word.text.empty()) {
            continue;
        }
        if (previous != nullptr && needs_space(*previous, word, line_height)) {
            line += ' ';
        }
        line += word.text;
        previous = &word;
    }
    return line;
}

// ============================================================================
// 段落
// ============================================================================

namespace {

// 上一行 previous 能不能和下一行 next 接成同一段（规则见头文件）。
// paragraph_width：上一行所在段落目前最宽的一行；previous_is_first：上一行是不是这段的第一行（首行可以缩进）
bool continues_paragraph(const OcrLineBox& previous, const OcrLineBox& next, double paragraph_width,
                         bool previous_is_first) {
    const double low = std::min(previous.height, next.height);
    const double high = std::max(previous.height, next.height);
    if (low <= 0.0 || high > low * kParagraphHeightRatio) {
        return false;
    }
    const double h = (previous.height + next.height) / 2.0;
    const double gap = next.top - (previous.top + previous.height);
    if (gap < -kParagraphOverlapRatio * h || gap > kParagraphGapRatio * h) {
        return false;
    }
    const double shift = previous.left - next.left;  // 正数：上一行比下一行靠右（首行缩进）
    const bool aligned = std::abs(shift) <= kParagraphAlignRatio * h ||
                         (previous_is_first && shift > 0.0 && shift <= kParagraphIndentRatio * h);
    if (!aligned) {
        return false;
    }
    const double widest = std::max({paragraph_width, previous.width, next.width});
    return previous.width >= widest * kParagraphFullRatio && previous.width >= kParagraphMinWidthRatio * h;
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

bool is_ascii_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// 一段 Unicode 码点范围（含两端）
struct CodeRange {
    char32_t first;
    char32_t last;
};

bool in_ranges(char32_t c, std::span<const CodeRange> ranges) {
    return std::any_of(ranges.begin(), ranges.end(),
                       [c](const CodeRange& range) { return c >= range.first && c <= range.last; });
}

constexpr CodeRange kHan[] = {{0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xF900, 0xFAFF}, {0x20000, 0x3134F}};
constexpr CodeRange kKanaHangul[] = {{0x3040, 0x30FF}, {0x31F0, 0x31FF}, {0x1100, 0x11FF}, {0x3130, 0x318F},
                                     {0xAC00, 0xD7AF}};
constexpr CodeRange kLetters[] = {{U'A', U'Z'}, {U'a', U'z'}, {0x00C0, 0x024F}, {0x0370, 0x04FF}};

}  // namespace

std::vector<std::vector<std::size_t>> group_ocr_paragraphs(std::span<const OcrLineBox> lines) {
    std::vector<std::vector<std::size_t>> paragraphs;
    double width = 0.0;  // 当前这段最宽的一行
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!paragraphs.empty()) {
            std::vector<std::size_t>& current = paragraphs.back();
            if (continues_paragraph(lines[current.back()], lines[i], width, current.size() == 1)) {
                current.push_back(i);
                width = std::max(width, lines[i].width);
                continue;
            }
        }
        paragraphs.push_back({i});
        width = lines[i].width;
    }
    return paragraphs;
}

std::string join_ocr_lines(std::span<const std::string> lines) {
    std::string joined;
    for (const std::string& raw : lines) {
        const std::string_view line = trim(raw);
        if (line.empty()) {
            continue;
        }
        if (!joined.empty()) {
            const char32_t before = last_code_point(joined);
            const char32_t after = first_code_point(line);
            if (before == U'-' && joined.size() >= 2 && is_ascii_letter(joined[joined.size() - 2])) {
                if (after >= U'a' && after <= U'z') {
                    joined.pop_back();  // 英文单词在行尾断开："inter-" + "national"
                }
                // 后面是大写字母、数字：复合词自带的连字符（"Wi-" + "Fi"、"COVID-" + "19"），原样接上、不补空格
            } else if (classify(before) == CharKind::Latin && classify(after) == CharKind::Latin) {
                joined += ' ';
            }
        }
        joined += line;
    }
    return joined;
}

std::string auto_target_language(std::string_view text) {
    std::size_t han = 0;          // 汉字（中文、日文里的汉字都算）
    std::size_t kana_hangul = 0;  // 假名、谚文：有它们基本就是日文、韩文
    std::size_t letters = 0;      // 拉丁、希腊、西里尔字母
    for (std::size_t pos = 0; pos < text.size();) {
        std::size_t length = 1;
        const char32_t c = decode_at(text, pos, &length);
        pos += length;
        if (in_ranges(c, kHan)) {
            ++han;
        } else if (in_ranges(c, kKanaHangul)) {
            ++kana_hangul;
        } else if (in_ranges(c, kLetters)) {
            ++letters;
        }
    }
    // 假名、谚文占中日韩文字的两成以上：日文、韩文，译成中文
    if (kana_hangul > 0 && kana_hangul * 5 >= han + kana_hangul) {
        return "zh";
    }
    // 一个汉字顶好几个字母的信息量：汉字数不少于字母数的三分之一，就算中文为主
    if (han > 0 && han * 3 >= letters) {
        return "en";
    }
    return "zh";
}

}  // namespace mp
