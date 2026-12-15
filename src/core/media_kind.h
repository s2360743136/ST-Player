#pragma once

// 按扩展名判断文件是视频、音频、图片还是加密文件。
// 打开文件对话框的筛选、同一文件夹里的"上一个 / 下一个"、安装包登记的文件类型（packaging/installer.iss）
// 都按这里的列表来，改的时候三处一起看。

#include <span>
#include <string_view>

namespace mp {

enum class MediaKind {
    Unknown,    // 不认识的扩展名（网络地址、没有扩展名的文件也算这类，交给播放器去试）
    Video,
    Audio,
    Image,
    Encrypted,  // 本程序加密的文件（.stpenc），里面可能是视频、音频或图片
};

// 加密文件的扩展名（不带点）
inline constexpr std::string_view kEncryptedExtension = "stpenc";

// 各类扩展名（小写、不带点）
[[nodiscard]] std::span<const std::string_view> video_extensions();
[[nodiscard]] std::span<const std::string_view> audio_extensions();
[[nodiscard]] std::span<const std::string_view> image_extensions();

// 按扩展名判断类型。path 可以是完整路径、文件名或单独的扩展名（带不带点都行），不区分大小写。
// 例："D:\\视频\\a.MP4" → Video，"photo.jpeg" → Image，".stpenc" → Encrypted，"README" → Unknown
[[nodiscard]] MediaKind media_kind_of(std::string_view path);

// 动图格式（目前只有 GIF）：要一帧一帧播放，不能当成一张静态图显示
[[nodiscard]] bool is_animated_image_format(std::string_view path);

}  // namespace mp
