#include "core/media_kind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace mp {

namespace {

// 视频：常见容器都交给 FFmpeg，rmvb、rm 这类老格式 FFmpeg 也能解
constexpr std::array<std::string_view, 21> kVideo = {
    "mp4", "mkv", "webm", "mov", "avi", "flv", "f4v", "ts",   "m2ts", "mts",  "wmv",
    "asf", "mpg", "mpeg", "m4v", "3gp", "rmvb", "rm", "ogv", "vob",  "divx"};
// 音频
constexpr std::array<std::string_view, 17> kAudio = {"mp3", "flac", "wav", "aac", "m4a", "m4b", "ogg", "oga", "opus",
                                                     "wma", "ape",  "aiff", "aif", "mka", "ac3", "wv",  "amr"};
// 图片：png、bmp、gif、ico 用 Qt 自己读，其余交给系统的 WIC 解码器
// （webp、heic、avif 要系统装了对应的图片扩展，Windows 11 默认带 webp）
constexpr std::array<std::string_view, 17> kImage = {"jpg", "jpeg", "jpe",  "jfif", "png", "bmp", "dib", "gif", "ico",
                                                     "tif", "tiff", "webp", "heic", "heif", "avif", "jxr", "wdp"};

// 取扩展名并转成小写：最后一个点之后的部分；点在路径分隔符之前（如 "D:\\a.b\\file"）不算扩展名
std::string lower_extension(std::string_view path) {
    const auto slash = path.find_last_of("/\\");
    const auto dot = path.rfind('.');
    std::string_view ext;
    if (dot == std::string_view::npos) {
        ext = path;  // 只给了扩展名（如 "mp4"）
        if (slash != std::string_view::npos) {
            return {};
        }
    } else if (slash != std::string_view::npos && dot < slash) {
        return {};
    } else {
        ext = path.substr(dot + 1);
    }
    std::string lower(ext);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

bool contains(std::span<const std::string_view> list, std::string_view ext) {
    return std::ranges::find(list, ext) != list.end();
}

}  // namespace

std::span<const std::string_view> video_extensions() { return kVideo; }
std::span<const std::string_view> audio_extensions() { return kAudio; }
std::span<const std::string_view> image_extensions() { return kImage; }

MediaKind media_kind_of(std::string_view path) {
    const std::string ext = lower_extension(path);
    if (ext.empty()) {
        return MediaKind::Unknown;
    }
    if (ext == kEncryptedExtension) {
        return MediaKind::Encrypted;
    }
    if (contains(kImage, ext)) {
        return MediaKind::Image;
    }
    if (contains(kVideo, ext)) {
        return MediaKind::Video;
    }
    if (contains(kAudio, ext)) {
        return MediaKind::Audio;
    }
    return MediaKind::Unknown;
}

bool is_animated_image_format(std::string_view path) { return lower_extension(path) == "gif"; }

}  // namespace mp
