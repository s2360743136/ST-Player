#include "video_widget.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/log.h"

namespace mp::ui {

namespace {

// 全屏四边形：位置 (x, y) + 纹理坐标 (s, t)。画面第 0 行在纹理 t=0 处，所以屏幕顶部对应 t=0。
constexpr GLfloat kQuad[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,  //
    1.0f,  -1.0f, 1.0f, 1.0f,  //
    -1.0f, 1.0f,  0.0f, 0.0f,  //
    1.0f,  1.0f,  1.0f, 0.0f,  //
};

// 兼容 OpenGL 2.0 的写法（Qt 在 Windows 上默认给 2.0 兼容上下文）；
// QOpenGLShaderProgram 在桌面 GL 下会自动把 highp/mediump 定义为空
constexpr const char* kVertexShader = R"(
attribute highp vec2 a_position;
attribute highp vec2 a_texcoord;
varying highp vec2 v_texcoord;
void main() {
    gl_Position = vec4(a_position, 0.0, 1.0);
    v_texcoord = a_texcoord;
}
)";

// YUV -> RGB + 高质量放大与清晰度增强：
// 1. 放大（或接近 1:1）时对亮度 Y 平面用 5-tap Catmull-Rom 双三次滤波，比 GL_LINEAR 明显减少发虚；
// 2. U/V 平面补偿 H.264/HEVC 4:2:0 左对齐色度位置偏移（+0.25 纹素），减少动漫轮廓与字幕色边；
// 3. 在亮度域做 AMD FidelityFX CAS（对比度自适应锐化），只收紧模糊细节、自动抑制高反差白边且不放大彩噪；
// 4. 「超清增强」档位额外施加极克制的微对比度与色彩饱和度，改善采集站压制片偏灰发闷的问题。
constexpr const char* kFragmentShader = R"(
varying highp vec2 v_texcoord;
uniform sampler2D tex_y;
uniform sampler2D tex_u;
uniform sampler2D tex_v;
uniform highp vec2 luma_size;
uniform highp vec2 luma_texel;
uniform highp vec2 chroma_texel;
uniform mediump float use_bicubic;
uniform mediump float sharpen_strength;
uniform mediump float contrast_boost;
uniform mediump float saturation_boost;
uniform mediump vec3 offset;   // (Y 偏移, U 偏移, V 偏移)
uniform mediump vec2 scale;    // (Y 系数, UV 系数)
uniform mediump vec4 matrix;   // (R←V, G←U, G←V, B←U)

mediump float sample_luma_bicubic(highp vec2 uv) {
    highp vec2 pos = uv * luma_size;
    highp vec2 tc1 = floor(pos - 0.5) + 0.5;
    highp vec2 f = pos - tc1;
    highp vec2 f2 = f * f;
    highp vec2 f3 = f2 * f;

    highp vec2 w0 = f2 - 0.5 * (f3 + f);
    highp vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    highp vec2 w3 = 0.5 * (f3 - f2);
    highp vec2 w2 = 1.0 - w0 - w1 - w3;

    highp vec2 w12 = w1 + w2;
    highp vec2 tc0 = (tc1 - 1.0) * luma_texel;
    highp vec2 tc12 = (tc1 + w2 / max(w12, vec2(0.0001))) * luma_texel;
    highp vec2 tc3 = (tc1 + 2.0) * luma_texel;

    mediump float wt = w12.x * w0.y;
    mediump float wl = w0.x * w12.y;
    mediump float wc = w12.x * w12.y;
    mediump float wr = w3.x * w12.y;
    mediump float wb = w12.x * w3.y;

    mediump float acc =
        texture2D(tex_y, vec2(tc12.x, tc0.y)).r * wt +
        texture2D(tex_y, vec2(tc0.x, tc12.y)).r * wl +
        texture2D(tex_y, tc12).r * wc +
        texture2D(tex_y, vec2(tc3.x, tc12.y)).r * wr +
        texture2D(tex_y, vec2(tc12.x, tc3.y)).r * wb;
    return clamp(acc / (wt + wl + wc + wr + wb), 0.0, 1.0);
}

void main() {
    mediump float y_raw = use_bicubic > 0.5 ? sample_luma_bicubic(v_texcoord) : texture2D(tex_y, v_texcoord).r;
    if (sharpen_strength > 0.001) {
        mediump float b = texture2D(tex_y, v_texcoord + vec2(0.0, -luma_texel.y)).r;
        mediump float d = texture2D(tex_y, v_texcoord + vec2(-luma_texel.x, 0.0)).r;
        mediump float f = texture2D(tex_y, v_texcoord + vec2(luma_texel.x, 0.0)).r;
        mediump float h = texture2D(tex_y, v_texcoord + vec2(0.0, luma_texel.y)).r;
        mediump float mn = min(min(min(b, d), min(f, h)), y_raw);
        mediump float mx = max(max(max(b, d), max(f, h)), y_raw);
        mediump float amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, 0.0001), 0.0, 1.0));
        mediump float peak = -1.0 / mix(8.0, 5.0, sharpen_strength);
        mediump float w = amp * peak;
        y_raw = clamp((y_raw + w * (b + d + f + h)) / (1.0 + 4.0 * w), 0.0, 1.0);
    }

    // H.264/HEVC 4:2:0 色度水平左对齐补偿
    highp vec2 uv_chroma = clamp(v_texcoord + vec2(0.25 * chroma_texel.x, 0.0), vec2(0.0), vec2(1.0));
    mediump float y = (y_raw - offset.x) * scale.x;
    mediump float u = (texture2D(tex_u, uv_chroma).r - offset.y) * scale.y;
    mediump float v = (texture2D(tex_v, uv_chroma).r - offset.z) * scale.y;

    mediump vec3 rgb = clamp(vec3(y + matrix.x * v,
                                  y - matrix.y * u - matrix.z * v,
                                  y + matrix.w * u),
                             0.0, 1.0);
    if (contrast_boost > 0.001) {
        // 轻微 S 曲线微对比度 + 鲜艳度增强（避免死黑和过曝）
        rgb = clamp((rgb - 0.5) * (1.0 + contrast_boost) + 0.5, 0.0, 1.0);
        mediump float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
        rgb = clamp(mix(vec3(luma), rgb, saturation_boost), 0.0, 1.0);
    }
    gl_FragColor = vec4(rgb, 1.0);
}
)";

}  // namespace

VideoWidget::VideoWidget(QWidget* parent) : QOpenGLWidget(parent) {
    setMouseTracking(true);  // 不按键移动鼠标也要产生事件（主窗口靠它在全屏时唤出控制栏）
    setMinimumSize(160, 90);
}

VideoWidget::~VideoWidget() {
    // 先断开"上下文要销毁"的连接：上下文是在基类 QOpenGLWidget 的析构里才销毁的，那时这个类已经析构完了，
    // 信号再打到 release_gl 就是在用一个死掉的对象（Debug 版直接断言）。这里自己清理一次就够了
    if (QOpenGLContext* gl = context()) {
        disconnect(gl, nullptr, this, nullptr);
    }
    release_gl();
}

void VideoWidget::present_frame(const YuvFrameView& frame) {
    // 拷一份紧凑的像素：frame 里的指针在这次调用返回后就失效了
    const std::array<int, 3> widths{frame.width, (frame.width + 1) / 2, (frame.width + 1) / 2};
    const std::array<int, 3> heights{frame.height, (frame.height + 1) / 2, (frame.height + 1) / 2};
    for (std::size_t i = 0; i < planes_.size(); ++i) {
        Plane& plane = planes_[i];
        plane.width = widths[i];
        plane.height = heights[i];
        plane.pixels.resize(static_cast<std::size_t>(plane.width) * plane.height);
        for (int row = 0; row < plane.height; ++row) {
            std::memcpy(plane.pixels.data() + static_cast<std::size_t>(row) * plane.width,
                        frame.planes[i] + static_cast<std::ptrdiff_t>(row) * frame.strides[i],
                        static_cast<std::size_t>(plane.width));
        }
    }
    display_aspect_ = frame.display_aspect > 0.0 ? frame.display_aspect : 16.0 / 9.0;
    bt709_ = frame.bt709;
    full_range_ = frame.full_range;
    has_frame_ = true;
    dirty_ = true;
    update();
}

void VideoWidget::clear_frame() {
    has_frame_ = false;
    dirty_ = false;
    // 真正释放上一帧 YUV 像素内存与显存纹理，避免关闭文件后仍占用内存
    for (Plane& plane : planes_) {
        std::vector<std::uint8_t>().swap(plane.pixels);
        plane.width = 0;
        plane.height = 0;
    }
    if (gl_ready_ && isValid() && context() != nullptr) {
        makeCurrent();
        for (const GLuint texture : textures_) {
            if (texture != 0) {
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 0, 0, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
            }
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        doneCurrent();
    }
    update();
}

void VideoWidget::set_quality_mode(QualityMode mode) {
    if (quality_mode_ == mode) {
        return;
    }
    quality_mode_ = mode;
    update();  // 暂停画面也能立刻看到清晰度切换效果
}

void VideoWidget::initializeGL() {
    initializeOpenGLFunctions();

    if (!program_.addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader) ||
        !program_.addShaderFromSourceCode(QOpenGLShader::Fragment, kFragmentShader)) {
        log_error("编译视频着色器失败：{}", program_.log().toStdString());
        return;
    }
    program_.bindAttributeLocation("a_position", 0);
    program_.bindAttributeLocation("a_texcoord", 1);
    if (!program_.link()) {
        log_error("链接视频着色器失败：{}", program_.log().toStdString());
        return;
    }

    glGenTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
    for (const GLuint texture : textures_) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    gl_ready_ = true;
    // 上下文可能被重建（如控件换了顶层窗口），重建后要把当前画面重新上传
    dirty_ = has_frame_;

    connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &VideoWidget::release_gl);
}

void VideoWidget::upload_textures() {
    // 只管上传像素；绑到哪个纹理单元由 paintGL 每次画之前统一做
    // 行宽不是 4 的倍数时（色度平面经常这样）必须改成 1 字节对齐，否则画面会斜
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (std::size_t i = 0; i < planes_.size(); ++i) {
        const Plane& plane = planes_[i];
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        glBindTexture(GL_TEXTURE_2D, textures_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, plane.width, plane.height, 0, GL_LUMINANCE,
                     GL_UNSIGNED_BYTE, plane.pixels.data());
    }
    dirty_ = false;
}

void VideoWidget::paintGL() {
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!gl_ready_ || !has_frame_) {
        return;
    }
    if (dirty_) {
        upload_textures();
    }
    // 每次画都把三张纹理重新绑到 0、1、2 号纹理单元：绑定是上下文里的状态，Qt 改窗口大小（切全屏、拖边框）时
    // 重建离屏缓冲，会在当时激活的纹理单元上绑它自己的纹理、再解绑成 0。以前只在上传新画面时绑，激活的又停在 2 号，
    // 于是 V 平面读成全 0、整个画面发绿，暂停时一直绿着（播放中下一帧才恢复）
    for (std::size_t i = 0; i < textures_.size(); ++i) {
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        glBindTexture(GL_TEXTURE_2D, textures_[i]);
    }

    // 等比缩放留黑边：在帧缓冲像素坐标里算出画面区域，用视口裁出来（四舍五入对齐物理像素，避免 125%/150% DPI 少 1px 发虚）
    const qreal dpr = devicePixelRatioF();
    const auto out_w = static_cast<int>(std::lround(width() * dpr));
    const auto out_h = static_cast<int>(std::lround(height() * dpr));
    int w = out_w;
    auto h = static_cast<int>(std::lround(out_w / display_aspect_));
    if (h > out_h) {
        h = out_h;
        w = static_cast<int>(std::lround(out_h * display_aspect_));
    }
    glViewport((out_w - w) / 2, (out_h - h) / 2, w, h);

    const float y_w = static_cast<float>(std::max(1, planes_[0].width));
    const float y_h = static_cast<float>(std::max(1, planes_[0].height));
    const float uv_w = static_cast<float>(std::max(1, planes_[1].width));
    const float uv_h = static_cast<float>(std::max(1, planes_[1].height));
    // 放大或接近原分辨率显示时启用 5-tap Catmull-Rom Bicubic；明显缩小时（如 1080p 缩到角落小屏）退回平滑线性采样
    const bool use_bicubic = static_cast<float>(w) >= y_w * 0.85f || static_cast<float>(h) >= y_h * 0.85f;
    float sharpen_strength = 0.0f;
    float contrast_boost = 0.0f;
    float saturation_boost = 1.0f;
    switch (quality_mode_) {
        case QualityMode::Standard:
            break;
        case QualityMode::Sharp:
            sharpen_strength = 0.55f;
            break;
        case QualityMode::Vivid:
            sharpen_strength = 0.90f;
            contrast_boost = 0.06f;
            saturation_boost = 1.08f;
            break;
    }

    program_.bind();
    program_.setUniformValue("tex_y", 0);
    program_.setUniformValue("tex_u", 1);
    program_.setUniformValue("tex_v", 2);
    program_.setUniformValue("luma_size", y_w, y_h);
    program_.setUniformValue("luma_texel", 1.0f / y_w, 1.0f / y_h);
    program_.setUniformValue("chroma_texel", 1.0f / uv_w, 1.0f / uv_h);
    program_.setUniformValue("use_bicubic", use_bicubic ? 1.0f : 0.0f);
    program_.setUniformValue("sharpen_strength", sharpen_strength);
    program_.setUniformValue("contrast_boost", contrast_boost);
    program_.setUniformValue("saturation_boost", saturation_boost);
    if (full_range_) {
        program_.setUniformValue("offset", 0.0f, 128.0f / 255.0f, 128.0f / 255.0f);
        program_.setUniformValue("scale", 1.0f, 1.0f);
    } else {
        // 有限范围：Y 在 16~235，UV 在 16~240
        program_.setUniformValue("offset", 16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f);
        program_.setUniformValue("scale", 255.0f / 219.0f, 255.0f / 224.0f);
    }
    if (bt709_) {
        program_.setUniformValue("matrix", 1.5748f, 0.187324f, 0.468124f, 1.8556f);
    } else {
        program_.setUniformValue("matrix", 1.402f, 0.344136f, 0.714136f, 1.772f);
    }

    constexpr int kStride = static_cast<int>(4 * sizeof(GLfloat));
    program_.enableAttributeArray(0);
    program_.enableAttributeArray(1);
    program_.setAttributeArray(0, GL_FLOAT, kQuad, 2, kStride);
    program_.setAttributeArray(1, GL_FLOAT, kQuad + 2, 2, kStride);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    program_.disableAttributeArray(0);
    program_.disableAttributeArray(1);
    program_.release();
    // 激活的纹理单元还原成 0 号（Qt 自己的纹理操作默认在 0 号上做，上面每次画都会重新绑，不怕它动）
    glActiveTexture(GL_TEXTURE0);
}

void VideoWidget::release_gl() {
    if (!gl_ready_) {
        return;
    }
    makeCurrent();
    glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
    textures_.fill(0);
    program_.removeAllShaders();
    gl_ready_ = false;
    doneCurrent();
}

}  // namespace mp::ui
