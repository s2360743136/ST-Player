// macOS 原生离线文字识别（基于 Apple Vision.framework VNRecognizeTextRequest）
// 精度高、支持中英日韩混合识别，同时返回每行在图像中的精确像素边框供截图翻译原地覆盖。

#include "ocr/ocr.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Vision/Vision.h>

#include <algorithm>
#include <cmath>

namespace mp {

std::string OcrResult::text() const {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) {
            out.push_back('\n');
        }
        out += lines[i].text;
    }
    return out;
}

std::vector<OcrLanguage> available_ocr_languages() {
    return {
        {"zh-Hans", "简体中文（Apple Vision 自动中英混排）"},
        {"zh-Hant", "繁體中文（Apple Vision）"},
        {"en-US", "English (Apple Vision)"},
        {"ja-JP", "日本語 (Apple Vision)"},
        {"ko-KR", "한국어 (Apple Vision)"},
    };
}

std::expected<OcrResult, std::string> recognize_text(const OcrImage& image, std::string_view language) {
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0 || image.stride < image.width * 4) {
        return std::unexpected("图像为空或尺寸无效");
    }

    @autoreleasepool {
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        if (cs == nullptr) {
            return std::unexpected("创建色彩空间失败");
        }
        const CGBitmapInfo bitmap_info =
            static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little) | static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst);
        CGDataProviderRef provider =
            CGDataProviderCreateWithData(nullptr, image.pixels, static_cast<size_t>(image.stride) * image.height, nullptr);
        CGImageRef cg_img = CGImageCreate(static_cast<size_t>(image.width), static_cast<size_t>(image.height), 8, 32,
                                          static_cast<size_t>(image.stride), cs, bitmap_info, provider, nullptr, false,
                                          kCGRenderingIntentDefault);
        CGDataProviderRelease(provider);
        CGColorSpaceRelease(cs);

        if (cg_img == nullptr) {
            return std::unexpected("构造 CGImage 失败");
        }

        VNRecognizeTextRequest* request = [[VNRecognizeTextRequest alloc] init];
        request.recognitionLevel = VNRequestTextRecognitionLevelAccurate;
        request.usesLanguageCorrection = YES;

        if (!language.empty()) {
            NSString* lang = [[NSString alloc] initWithBytes:language.data()
                                                      length:language.size()
                                                    encoding:NSUTF8StringEncoding];
            if (lang != nil) {
                request.recognitionLanguages = @[ lang, @"en-US" ];
            }
        } else {
            request.recognitionLanguages = @[ @"zh-Hans", @"en-US", @"zh-Hant", @"ja-JP" ];
        }

        NSError* error = nil;
        VNImageRequestHandler* handler = [[VNImageRequestHandler alloc] initWithCGImage:cg_img options:@{}];
        const BOOL ok = [handler performRequests:@[ request ] error:&error];
        CGImageRelease(cg_img);

        if (!ok) {
            const char* msg = error != nil ? error.localizedDescription.UTF8String : "Apple Vision 识别失败";
            return std::unexpected(msg != nullptr ? std::string(msg) : std::string("Apple Vision 识别失败"));
        }

        OcrResult result;
        NSArray<VNRecognizedTextObservation*>* observations = request.results;
        for (VNRecognizedTextObservation* obs in observations) {
            VNRecognizedText* top = [[obs topCandidates:1] firstObject];
            if (top == nil || top.string.length == 0) {
                continue;
            }
            const char* utf8 = top.string.UTF8String;
            if (utf8 == nullptr) {
                continue;
            }
            // Vision boundingBox 为归一化左下角坐标系，需翻转 Y 到左上角像素坐标
            const CGRect box = obs.boundingBox;
            OcrLine line;
            line.text = utf8;
            line.left = std::clamp(static_cast<int>(std::lround(box.origin.x * image.width)), 0, image.width);
            line.width = std::max(1, static_cast<int>(std::lround(box.size.width * image.width)));
            const double top_y = (1.0 - (box.origin.y + box.size.height)) * image.height;
            line.top = std::clamp(static_cast<int>(std::lround(top_y)), 0, image.height);
            line.height = std::max(1, static_cast<int>(std::lround(box.size.height * image.height)));
            result.lines.push_back(std::move(line));
        }

        // 按从上到下、从左到右排序，确保输出段落自然可读
        std::sort(result.lines.begin(), result.lines.end(), [](const OcrLine& a, const OcrLine& b) {
            if (std::abs(a.top - b.top) > std::max(a.height, b.height) / 2) {
                return a.top < b.top;
            }
            return a.left < b.left;
        });

        return result;
    }
}

}  // namespace mp
