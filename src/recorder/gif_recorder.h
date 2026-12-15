#pragma once

// 录制 GIF 的对外接口。不含 Windows 类型，界面层只需要这个头文件。

#include <cstdint>
#include <memory>
#include <string>

namespace mp {

struct GifRecordOptions {
    std::string output_path;  // 保存路径（UTF-8）
    // 录制区域：物理像素、虚拟桌面坐标（可以跨显示器）
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    int fps = 15;             // GIF 一般 10~20 帧就够流畅，再高文件涨得很快
    bool draw_cursor = true;  // 把鼠标指针画进画面
    int max_seconds = 120;    // 最长录多久，到了自动停：GIF 太长没法发也没法看
};

struct GifRecordStats {
    double seconds = 0.0;     // 已录制时长
    std::int64_t bytes = 0;   // 已写入的字节数
    int frames = 0;           // 已写入的帧数（相同的画面合并成一帧）
};

// 一次 GIF 录制：后台线程按帧率截取选区（GDI，跨显示器也行）、画上鼠标指针、编码写文件。
// 构造时创建输出文件（失败抛异常，异常信息可以直接给用户看），start() 开始，stop() 写完文件尾。
// 到了最长时长或者写文件出错会自己停下，running() 变成 false，error() 说明原因。
class GifRecorder {
public:
    explicit GifRecorder(GifRecordOptions options);
    ~GifRecorder();  // 还在录就先停止

    GifRecorder(const GifRecorder&) = delete;
    GifRecorder& operator=(const GifRecorder&) = delete;

    void start();
    // 停止并写完文件。可以重复调用
    void stop();

    [[nodiscard]] bool running() const;
    [[nodiscard]] GifRecordStats stats() const;
    // 后台出错的原因；没出错时为空。到时长上限自动停止不算出错
    [[nodiscard]] std::string error() const;
    [[nodiscard]] const GifRecordOptions& options() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mp
