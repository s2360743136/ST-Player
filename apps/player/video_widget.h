#pragma once

#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>

#include <array>
#include <cstdint>
#include <vector>

#include "output/video_output.h"

namespace mp::ui {

// 用 OpenGL 显示 YUV420P 画面：三个平面各上传成一张单通道纹理，在片段着色器里转 RGB，
// CPU 不做颜色转换。等比缩放，多余部分留黑边；支持 Bicubic 放大、4:2:0 色度对齐与亮度域 CAS 自适应锐化。
class VideoWidget : public QOpenGLWidget, protected QOpenGLFunctions, public VideoOutput {
    Q_OBJECT

public:
    // 画面清晰度增强档位（主要改善 720p/1080p 低码率网络源在电脑大屏放大后偏糊的问题）
    enum class QualityMode {
        Standard,  // 标准原画：仅做精确 Bicubic 放大与 4:2:0 色度对齐，不做锐化
        Sharp,     // 清晰锐化（默认）：Bicubic 放大 + 适度亮度域 CAS 自适应锐化，去糊不生白边
        Vivid,     // 超清增强：Bicubic 放大 + 更强 CAS 自适应锐化 + 轻微对比度/鲜艳度微调（接近手机通透观感）
    };

    explicit VideoWidget(QWidget* parent = nullptr);
    ~VideoWidget() override;

    VideoWidget(const VideoWidget&) = delete;
    VideoWidget& operator=(const VideoWidget&) = delete;

    // VideoOutput：由 PlayerController 在主线程调用
    void present_frame(const YuvFrameView& frame) override;
    void clear_frame() override;

    void set_quality_mode(QualityMode mode);
    [[nodiscard]] QualityMode quality_mode() const noexcept { return quality_mode_; }

    [[nodiscard]] bool has_frame() const noexcept { return has_frame_; }

protected:
    void initializeGL() override;
    void paintGL() override;

private:
    // 一个平面的像素，按紧凑行宽保存（去掉了 FFmpeg 的行对齐填充）
    struct Plane {
        std::vector<std::uint8_t> pixels;
        int width = 0;
        int height = 0;
    };

    void upload_textures();
    void release_gl();

    std::array<Plane, 3> planes_;
    bool has_frame_ = false;
    bool dirty_ = false;  // 有新像素还没上传到显卡
    double display_aspect_ = 16.0 / 9.0;
    bool bt709_ = false;
    bool full_range_ = false;
    QualityMode quality_mode_ = QualityMode::Sharp;

    QOpenGLShaderProgram program_;
    std::array<GLuint, 3> textures_{};
    bool gl_ready_ = false;
};

}  // namespace mp::ui
