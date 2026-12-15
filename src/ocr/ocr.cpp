#include "ocr/ocr.h"

#include <windows.h>
#include <objbase.h>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <format>
#include <vector>

#include "core/log.h"
#include "core/ocr_text.h"

namespace mp {

namespace {

namespace imaging = winrt::Windows::Graphics::Imaging;
namespace wocr = winrt::Windows::Media::Ocr;
using winrt::Windows::Globalization::Language;

// 本线程的 COM 初始化（多线程套间），析构时配对反初始化。
// 线程已经是单线程套间（如 Qt 界面线程）时初始化失败（RPC_E_CHANGED_MODE），ok() 为 false：
// 单线程套间里同步等待异步操作会卡住界面，C++/WinRT 也会断言，所以这种情况直接报错
class MtaScope {
public:
    MtaScope() : hr_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~MtaScope() {
        if (SUCCEEDED(hr_)) {
            CoUninitialize();  // 已经初始化过时返回 S_FALSE，同样要配对
        }
    }
    MtaScope(const MtaScope&) = delete;
    MtaScope& operator=(const MtaScope&) = delete;

    [[nodiscard]] bool ok() const noexcept { return SUCCEEDED(hr_); }

private:
    HRESULT hr_;
};

// 选识别语言：指定了语言（如 "en-US"）且系统装了就用它；否则优先简体中文（中英混排时英文也认得出来），
// 没装就按用户的语言设置挑，再不行用系统里装了的第一个。一个都没有时返回空
wocr::OcrEngine create_engine(std::string_view preferred) {
    if (!preferred.empty()) {
        const Language language(winrt::to_hstring(preferred));
        if (wocr::OcrEngine::IsLanguageSupported(language)) {
            if (wocr::OcrEngine engine = wocr::OcrEngine::TryCreateFromLanguage(language)) {
                return engine;
            }
        }
        log_warn("文字识别语言 {} 没有安装，改用默认语言", preferred);
    }
    for (const wchar_t* tag : {L"zh-Hans-CN", L"zh-Hans", L"zh-CN"}) {
        const Language language(tag);
        if (wocr::OcrEngine::IsLanguageSupported(language)) {
            if (wocr::OcrEngine engine = wocr::OcrEngine::TryCreateFromLanguage(language)) {
                return engine;
            }
        }
    }
    if (wocr::OcrEngine engine = wocr::OcrEngine::TryCreateFromUserProfileLanguages()) {
        return engine;
    }
    for (const Language& language : wocr::OcrEngine::AvailableRecognizerLanguages()) {
        if (wocr::OcrEngine engine = wocr::OcrEngine::TryCreateFromLanguage(language)) {
            return engine;
        }
    }
    return nullptr;
}

// 逐行拷进一块连续的缓冲：SoftwareBitmap 要求行与行之间没有填充字节
imaging::SoftwareBitmap make_bitmap(const OcrImage& image) {
    const auto row_bytes = static_cast<std::size_t>(image.width) * 4;
    const auto total = static_cast<std::uint32_t>(row_bytes * static_cast<std::size_t>(image.height));
    winrt::Windows::Storage::Streams::Buffer buffer(total);
    for (int y = 0; y < image.height; ++y) {
        std::memcpy(buffer.data() + row_bytes * static_cast<std::size_t>(y),
                    image.pixels + static_cast<std::size_t>(image.stride) * static_cast<std::size_t>(y), row_bytes);
    }
    buffer.Length(total);
    imaging::SoftwareBitmap bitmap(imaging::BitmapPixelFormat::Bgra8, image.width, image.height,
                                   imaging::BitmapAlphaMode::Premultiplied);
    bitmap.CopyFromBuffer(buffer);
    return bitmap;
}

}  // namespace

std::string OcrResult::text() const {
    std::string all;
    for (const OcrLine& line : lines) {
        if (!all.empty()) {
            all += '\n';
        }
        all += line.text;
    }
    return all;
}

std::vector<OcrLanguage> available_ocr_languages() {
    // 在没初始化过 COM 的线程里调用时先初始化成多线程套间；界面线程（单线程套间）里初始化会失败，
    // 但它本来就初始化过了，这种同步的静态查询照样能用
    const MtaScope apartment;
    std::vector<OcrLanguage> languages;
    try {
        for (const Language& language : wocr::OcrEngine::AvailableRecognizerLanguages()) {
            languages.push_back({winrt::to_string(language.LanguageTag()), winrt::to_string(language.DisplayName())});
        }
    } catch (const winrt::hresult_error& e) {
        log_warn("查询文字识别语言失败：{}", winrt::to_string(e.message()));
    }
    return languages;
}

std::expected<OcrResult, std::string> recognize_text(const OcrImage& image, std::string_view language) {
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0 || image.stride < image.width * 4) {
        return std::unexpected(std::string("图像无效"));
    }
    const MtaScope apartment;
    if (!apartment.ok()) {
        return std::unexpected(std::string("文字识别必须在工作线程里进行"));
    }
    try {
        // 引擎能处理的最大边长（本机是 10000）；更大的图界面层会先缩小，这里兜底
        const auto max_side = static_cast<int>(wocr::OcrEngine::MaxImageDimension());
        if (image.width > max_side || image.height > max_side) {
            return std::unexpected(std::format("图片太大（最长边不能超过 {} 像素），请框选小一点的区域", max_side));
        }
        const wocr::OcrEngine engine = create_engine(language);
        if (!engine) {
            return std::unexpected(std::string(
                "系统没有安装文字识别语言包。\n"
                "可以在 Windows 设置 → 时间和语言 → 语言和区域 → 中文（简体）→ 语言选项 里安装「光学字符识别」。"));
        }
        log_debug("文字识别：{}x{}，语言 {}", image.width, image.height,
                  winrt::to_string(engine.RecognizerLanguage().LanguageTag()));

        const wocr::OcrResult result = engine.RecognizeAsync(make_bitmap(image)).get();
        OcrResult recognized;
        for (const wocr::OcrLine& line : result.Lines()) {
            // 带上每个词的左右边界：拼接时按词间空隙判断原文这里有没有空格（见 join_ocr_words）
            std::vector<OcrWord> words;
            double line_height = 0.0;
            double left = 1e9;
            double top = 1e9;
            double right = -1e9;
            double bottom = -1e9;
            for (const wocr::OcrWord& word : line.Words()) {
                const auto box = word.BoundingRect();
                words.push_back({winrt::to_string(word.Text()), box.X, box.X + box.Width});
                line_height = std::max(line_height, static_cast<double>(box.Height));
                left = std::min(left, static_cast<double>(box.X));
                top = std::min(top, static_cast<double>(box.Y));
                right = std::max(right, static_cast<double>(box.X + box.Width));
                bottom = std::max(bottom, static_cast<double>(box.Y + box.Height));
            }
            if (words.empty()) {
                continue;
            }
            // 一行的位置 = 这一行所有词的外接矩形
            recognized.lines.push_back({join_ocr_words(words, line_height), static_cast<int>(left),
                                        static_cast<int>(top), static_cast<int>(right - left + 0.5),
                                        static_cast<int>(bottom - top + 0.5)});
        }
        return recognized;
    } catch (const winrt::hresult_error& e) {
        return std::unexpected(std::format("文字识别失败：{}", winrt::to_string(e.message())));
    } catch (const std::exception& e) {
        return std::unexpected(std::format("文字识别失败：{}", e.what()));
    }
}

}  // namespace mp
