#pragma once

#include <QImage>
#include <QString>

#include <optional>

class QWidget;

namespace mp::ui {

// 截图的默认文件名（不含扩展名），按当前时间生成，如"截图 2026-10-05 14-30-12"
[[nodiscard]] QString screenshot_base_name();

// folder 里一个不重名的完整路径：同名文件已存在时加序号，如"截图 2026-10-05 14-30-12 (2).png"，绝不覆盖已有文件
[[nodiscard]] QString unique_file_path(const QString& folder, const QString& base_name, const QString& extension);

// 按扩展名保存图片：png、bmp 用 Qt 自己的编码器；jpg/jpeg 用系统的 WIC 编码器
// （vcpkg 编的 Qt 没带 jpeg 插件，为一个格式重编 Qt 不划算）。成功返回空字符串，失败返回原因
[[nodiscard]] QString save_image(const QImage& image, const QString& path);

// 读图片文件：Qt 认识的格式（png、bmp、gif、ico）直接读，其它（jpg、tif、webp、heic 等）交给系统的 WIC 解码。
// 手机照片按 EXIF 里的方向转正。读不了返回空图
[[nodiscard]] QImage load_image(const QString& path);
// 同上，但图片数据在内存里（解密后的图片只放在内存里，不写到硬盘上）
[[nodiscard]] QImage load_image_data(const QByteArray& data);

// 把文件移到回收站（还能还原）。成功返回空字符串，失败返回原因。
// 所在位置没有回收站时（U 盘、网络文件夹）拒绝删除：系统在那种地方的"删除"是直接永久删掉
[[nodiscard]] QString move_to_recycle_bin(const QString& path);

// "另存为"对话框 + 保存。返回保存后的路径；用户取消返回空；保存失败时先弹框说明原因再返回空
[[nodiscard]] std::optional<QString> save_image_as(const QImage& image, QWidget* parent, const QString& folder);

// 复制图片到系统剪贴板：同时提供无损 PNG、临时 PNG 文件路径（FileDrop）与标准 DIB 位图，
// 兼容传统程序、办公文档、资源管理器以及微信/企业微信等聊天软件，避免纯 DIB 二次转码发胖或发糊
void copy_image_to_clipboard(const QImage& image);

// 在资源管理器里打开文件所在的文件夹并选中这个文件（截图保存通知、GIF 结果、截图历史共用）
void reveal_in_explorer(const QString& path);

}  // namespace mp::ui
