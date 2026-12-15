#pragma once

// 文字识别（OCR）的对外接口。用 Windows 10/11 自带的识别引擎（Windows.Media.Ocr）：
// 离线、免费、不用额外装库；能认哪些语言取决于系统装了哪些 OCR 语言包（中文版 Windows 默认带简体中文）。
// 头文件里不含 WinRT 类型，界面层只需要包含这一个文件。

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace mp {

// 32 位 BGRA 图像（每个像素 4 字节，内存里依次是 B、G、R、A），自上而下逐行存放。
// Qt 的 QImage::Format_ARGB32 / Format_RGB32 在小端机器上就是这个布局
struct OcrImage {
    const std::uint8_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;  // 每行字节数，不小于 width * 4
};

// 识别出的一行文字
struct OcrLine {
    std::string text;  // UTF-8，词与词之间的空格已按原文还原（见 join_ocr_words）
    // 这一行在输入图像里的位置（像素）：翻译后把译文盖回原处要用
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
};

struct OcrResult {
    std::vector<OcrLine> lines;

    // 全部文字，各行用 '\n' 连接
    [[nodiscard]] std::string text() const;
};

// 系统装了的一种识别语言：语言标记（如 "zh-Hans-CN"、"en-US"）和给用户看的名字（如"中文(中华人民共和国)"）
struct OcrLanguage {
    std::string tag;
    std::string name;
};

// 系统装了哪些识别语言（设置对话框里让用户选）。查不到时返回空
[[nodiscard]] std::vector<OcrLanguage> available_ocr_languages();

// 识别图像里的文字。会阻塞几百毫秒到一两秒，必须在工作线程里调用：内部要把线程初始化成多线程套间，
// 界面线程（单线程套间）里调用会直接返回错误。
// language：识别语言的标记（如 "en-US"，纯英文时比中文引擎认得准）；空或没装时自动选（优先简体中文）。
// 失败时返回可以直接给用户看的原因，如"系统没有安装文字识别语言包"。
[[nodiscard]] std::expected<OcrResult, std::string> recognize_text(const OcrImage& image, std::string_view language = {});

}  // namespace mp
