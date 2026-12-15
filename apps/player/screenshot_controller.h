#pragma once

#include <QImage>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QStringList>

#include <array>
#include <optional>

#include "app_settings.h"
#include "image_editor.h"
#include "snip_session.h"

class QAction;
class QWidget;

namespace mp::ui {

class ElementProbe;
class GifCaptureController;
class GlobalHotkey;
class HistoryStore;
class HistoryWindow;
class OcrService;
class PinWindow;
class ScrollCaptureController;
class TrayIcon;

// 截图、贴图的总控：全局快捷键，开始截图（普通、整屏、当前窗口、识字、翻译、长截图、录 GIF），
// 处理截图结果（复制、保存、贴图、识别文字、翻译），以及贴图、图片编辑、翻译、截图历史这些窗口。
// 主窗口只负责把这里的 QAction 放进菜单和托盘。
class ScreenshotController : public QObject {
    Q_OBJECT

public:
    // tray：用来弹通知，可以为空；
    // global_hotkeys：是否注册全局快捷键（--auto-exit 的脚本运行不注册，免得和常驻的那份抢）
    ScreenshotController(TrayIcon* tray, bool global_hotkeys, QObject* parent = nullptr);
    ~ScreenshotController() override;  // 关掉所有贴图和结果窗口，等后台识别、写历史的线程结束

    ScreenshotController(const ScreenshotController&) = delete;
    ScreenshotController& operator=(const ScreenshotController&) = delete;

    // 各功能的动作（菜单、托盘共用；顺带也是窗口内快捷键：全局快捷键被别的程序占用时，在播放器里按照样能用）
    [[nodiscard]] QAction* action(HotkeyAction which) const { return actions_[static_cast<std::size_t>(which)]; }
    [[nodiscard]] QAction* close_pins_action() const noexcept { return close_pins_action_; }

    // 重新读设置、注册全局快捷键。返回注册失败的说明（如"截图快捷键 F1 被其它程序占用了"），都成功时为空
    QStringList apply_settings();
    // 设置对话框里录新快捷键时暂停全局快捷键，否则按下 F1 会直接开始截图而录不进去
    void set_hotkeys_suspended(bool suspended);

    // 执行某个功能。delay_ms：从菜单触发时等菜单收起再截，否则会把菜单也截进去
    void trigger(HotkeyAction which, int delay_ms = 0);
    // 看图时点"标注"：在图片编辑窗口里打开这张图（和截图同一套标注工具），之后能复制、另存、贴图、识字
    void edit_image(const QImage& image, const QString& title);

signals:
    // GIF 结果窗口里点了"用播放器打开"
    void play_requested(const QString& path);
    // 翻译窗口里点了"翻译服务设置"
    void translate_settings_requested();
    // 老板键：一键隐藏播放器并暂停声音，再按恢复
    void boss_key_triggered();
    // 小屏摸鱼全局切换：进入或退出摸鱼模式
    void mini_mode_triggered();
    // 关闭摸鱼和小窗播放窗口：退出摸鱼、停播并收起/关闭播放窗口
    void close_player_triggered();

private:
    // 一打开截图就选好的区域
    enum class Preselect { None, Screen, Window };

    void start_capture(SnipSession::Mode mode, Preselect preselect, int delay_ms);
    void capture_now(SnipSession::Mode mode, Preselect preselect, std::optional<QRect> window_rect);
    void on_finished(SnipSession::Finish action, const SnipResult& result);
    void record_history(const QImage& image, const AnnotatedImage& document, const QString& kind);
    void remember_copy(const QImage& image, QPoint physical_pos);

    void pin_clipboard();
    // physical_pos：图片左上角放在哪；不给则以鼠标为中心
    void add_pin(const AnnotatedImage& document, std::optional<QPoint> physical_pos);
    void close_all_pins();
    void recognize(const QImage& image, const QRect& near);
    void translate_image(const QImage& image, const QRect& near);
    void translate_text(const QString& text, const QWidget* near);
    void open_editor(const AnnotatedImage& document, const QString& title, ImageEditorWindow::Purpose purpose,
                     QPointer<PinWindow> pin = nullptr);
    void start_long_capture(const QRect& region);
    void start_gif(const QRect& region);
    void show_history();

    void notify(const QString& title, const QString& text);
    void show_toast(const QString& text, QPoint physical_pos);
    void update_action_texts();
    // 结果窗口摆在 near（物理像素）所在屏幕上、尽量居中对着它；near 为空时摆在鼠标所在屏幕的中间
    void place_window(QWidget* window, const QRect& near) const;
    // 显示一个独立的顶层窗口，并记下来：程序退出时统一删掉
    void show_window(QWidget* window);

    TrayIcon* tray_;
    AppSettings settings_;
    std::array<QAction*, kHotkeyActionCount> actions_{};
    std::array<GlobalHotkey*, kHotkeyActionCount> hotkeys_{};  // 不注册全局快捷键时全是空
    QAction* close_pins_action_ = nullptr;

    OcrService* ocr_ = nullptr;
    HistoryStore* history_ = nullptr;
    ElementProbe* probe_ = nullptr;  // 第一次截图时才建（后台线程）

    QPointer<SnipSession> session_;             // 正在进行的截图（同一时间只有一个）
    bool capture_pending_ = false;              // 已经安排了延时截图，还没开始
    QPointer<ScrollCaptureController> scroll_;  // 正在进行的长截图
    QPointer<GifCaptureController> gif_;        // 正在录的 GIF
    QPointer<HistoryWindow> history_window_;
    QList<QPointer<PinWindow>> pins_;           // 贴图窗口是独立的顶层窗口，关闭时自己删除
    QList<QPointer<QWidget>> windows_;          // 编辑、翻译、识别结果、GIF 结果等窗口

    // 最近一次复制到剪贴板的截图：贴图时如果剪贴板里还是它，就贴回截图的原位置（和屏幕内容正好重合）
    QSize last_copy_size_;
    size_t last_copy_hash_ = 0;
    QPoint last_copy_pos_;
};

}  // namespace mp::ui
