#include "core/media_kind.h"

#include <gtest/gtest.h>

namespace mp {
namespace {

TEST(MediaKindTest, ClassifiesByExtension) {
    EXPECT_EQ(media_kind_of("D:\\视频\\演示.mp4"), MediaKind::Video);
    EXPECT_EQ(media_kind_of("song.flac"), MediaKind::Audio);
    EXPECT_EQ(media_kind_of("photo.jpeg"), MediaKind::Image);
    EXPECT_EQ(media_kind_of("secret.stpenc"), MediaKind::Encrypted);
    // 不区分大小写
    EXPECT_EQ(media_kind_of("IMG_0001.JPG"), MediaKind::Image);
    EXPECT_EQ(media_kind_of("CLIP.MKV"), MediaKind::Video);
}

TEST(MediaKindTest, AcceptsBareExtensions) {
    // 只给扩展名，带不带点都行（文件关联、对话框筛选按扩展名查）
    EXPECT_EQ(media_kind_of("mp3"), MediaKind::Audio);
    EXPECT_EQ(media_kind_of(".webp"), MediaKind::Image);
    EXPECT_EQ(media_kind_of("STPENC"), MediaKind::Encrypted);
}

TEST(MediaKindTest, UnknownWhenNoExtension) {
    EXPECT_EQ(media_kind_of("README"), MediaKind::Unknown);
    EXPECT_EQ(media_kind_of(""), MediaKind::Unknown);
    EXPECT_EQ(media_kind_of("notes.txt"), MediaKind::Unknown);
    // 点在文件夹名里，文件本身没有扩展名
    EXPECT_EQ(media_kind_of("D:\\a.mp4\\file"), MediaKind::Unknown);
    EXPECT_EQ(media_kind_of("/home/me/v1.2/clip"), MediaKind::Unknown);
    // 以点结尾
    EXPECT_EQ(media_kind_of("strange."), MediaKind::Unknown);
}

TEST(MediaKindTest, ListsDoNotOverlap) {
    // 一个扩展名只能属于一类，否则 media_kind_of 的判断顺序会悄悄决定结果
    for (const auto ext : video_extensions()) {
        EXPECT_EQ(media_kind_of(ext), MediaKind::Video) << ext;
    }
    for (const auto ext : audio_extensions()) {
        EXPECT_EQ(media_kind_of(ext), MediaKind::Audio) << ext;
    }
    for (const auto ext : image_extensions()) {
        EXPECT_EQ(media_kind_of(ext), MediaKind::Image) << ext;
    }
}

TEST(MediaKindTest, DetectsAnimatedFormats) {
    EXPECT_TRUE(is_animated_image_format("a.GIF"));
    EXPECT_TRUE(is_animated_image_format("gif"));  // 和 media_kind_of 一样，单独的扩展名也认
    EXPECT_FALSE(is_animated_image_format("a.png"));
}

}  // namespace
}  // namespace mp
