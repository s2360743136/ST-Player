#include "screenshot_controller.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QScreen>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <utility>

#include "dialogs.h"
#include "element_probe.h"
#include "gif_capture.h"
#include "global_hotkey.h"
#include "history_store.h"
#include "history_window.h"
#include "icons.h"
#include "image_io.h"
#include "ocr_service.h"
#include "pin_window.h"
#include "screen_snapshot.h"
#include "scroll_capture.h"
#include "translate_window.h"
#include "tray_icon.h"

namespace mp::ui {

namespace {

constexpr int kMenuDelayMs = 200;          // 从菜单、按钮触发截图时，等菜单收起、按钮恢复原样后再截
constexpr int kToastMs = 1600;
constexpr int kMaxTextPinChars = 5000;     // 剪贴板里的文字太长时只贴前面这些
constexpr int kTextPinWidth = 560;         // 文字贴图的最大宽度（逻辑像素），超出自动换行
constexpr int kTextPinFont = 15;           // 文字贴图的字号（逻辑像素）
constexpr int kTextPinPadding = 14;
constexpr int kCascadeOffset = 32;         // 从一个窗口里打开的新窗口错开一点，免得正好盖住原来的

// 各功能的菜单文字和图标
struct ActionInfo {
    HotkeyAction action;
    Icon icon;
    const char* text;
};
constexpr ActionInfo kActions[kHotkeyActionCount] = {
    {HotkeyAction::Capture, Icon::Scissors, "截图(&C)"},
    {HotkeyAction::CaptureScreen, Icon::Screen, "截取整个屏幕"},
    {HotkeyAction::CaptureWindow, Icon::Window, "截取当前窗口"},
    {HotkeyAction::Ocr, Icon::Ocr, "截图识字(&O)"},
    {HotkeyAction::Translate, Icon::Translate, "截图翻译(&T)"},
    {HotkeyAction::LongCapture, Icon::LongCapture, "长截图(&L)"},
    {HotkeyAction::RecordGif, Icon::RecordRegion, "录制 GIF(&G)"},
    {HotkeyAction::Pin, Icon::Pin, "贴图(&P)：把剪贴板内容贴到屏幕上"},
    {HotkeyAction::History, Icon::History, "截图历史(&H)…"},
    {HotkeyAction::BossKey, Icon::EyeOff, "老板键：隐藏并暂停"},
    {HotkeyAction::MiniMode, Icon::MiniMode, "小屏摸鱼：进入 / 退出"},
    {HotkeyAction::ClosePlayer, Icon::Close, "关闭摸鱼和小窗播放窗口"},
};

// 剪贴板里的图片转一圈回来格式可能变了（如变成 ARGB32），先统一格式再算哈希
size_t image_hash(const QImage& image) {
    const QImage normalized = image.convertToFormat(QImage::Format_RGB32);
    return qHashBits(normalized.constBits(), static_cast<size_t>(normalized.sizeInBytes()));
}

// 剪贴板里的文字画成一张"便签"图片：浅黄底、深色字，超宽自动换行
QImage render_text_image(QString text, qreal scale) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (text.size() > kMaxTextPinChars) {
        text = text.left(kMaxTextPinChars) + QStringLiteral("…");
    }
    QFont font = QApplication::font();
    font.setPixelSize(qRound(kTextPinFont * scale));
    const QFontMetrics metrics(font);
    const int padding = qRound(kTextPinPadding * scale);
    constexpr int kFlags = Qt::TextWordWrap | Qt::TextExpandTabs;
    const QRect bounds = metrics.boundingRect(QRect(0, 0, qRound(kTextPinWidth * scale), 1'000'000), kFlags, text);
    QImage image(bounds.width() + 2 * padding, bounds.height() + 2 * padding, QImage::Format_RGB32);
    if (image.isNull()) {
        return {};
    }
    image.fill(QColor(255, 251, 235));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::TextAntialiasing);
    painter.setFont(font);
    painter.setPen(QColor(31, 31, 35));
    painter.drawText(QRect(padding, padding, bounds.width(), bounds.height()), kFlags, text);
    return image;
}

// GIF 的默认文件名，如"动图 2026-10-05 14-30-12"
QString gif_base_name() {
    return QStringLiteral("动图 %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")));
}

}  // namespace

ScreenshotController::ScreenshotController(TrayIcon* tray, bool global_hotkeys, QObject* parent)
    : QObject(parent), tray_(tray), settings_(AppSettings::load()) {
    ocr_ = new OcrService(this);
    history_ = new HistoryStore(this);
    for (const ActionInfo& info : kActions) {
        const auto index = static_cast<std::size_t>(info.action);
        auto* action = new QAction(make_icon(info.icon), QString::fromUtf8(info.text), this);
        // 从菜单、窗口快捷键触发：等菜单收起再截
        connect(action, &QAction::triggered, this, [this, which = info.action] { trigger(which, kMenuDelayMs); });
        actions_[index] = action;
        if (global_hotkeys) {
            auto* hotkey = new GlobalHotkey(this);
            connect(hotkey, &GlobalHotkey::activated, this, [this, which = info.action] { trigger(which); });
            hotkeys_[index] = hotkey;
        }
    }
    actions_[static_cast<std::size_t>(HotkeyAction::CaptureScreen)]->setToolTip(
        QStringLiteral("截下鼠标所在的整块屏幕，直接进入标注"));
    actions_[static_cast<std::size_t>(HotkeyAction::CaptureWindow)]->setToolTip(
        QStringLiteral("截下当前窗口（不含窗口外面的阴影），直接进入标注"));
    close_pins_action_ = new QAction(QStringLiteral("关闭所有贴图"), this);
    connect(close_pins_action_, &QAction::triggered, this, &ScreenshotController::close_all_pins);
    update_action_texts();
}

ScreenshotController::~ScreenshotController() {
    if (gif_) {
        gif_->stop();  // 还在录 GIF：把文件写完整（结果窗口就不弹了，程序正在退出）
    }
    // 这些都是独立的顶层窗口，程序退出时事件循环已经停了，关闭后的延迟删除不会再执行，这里直接删
    for (const QPointer<QWidget>& window : std::as_const(windows_)) {
        delete window.data();
    }
    for (const QPointer<PinWindow>& pin : std::as_const(pins_)) {
        delete pin.data();
    }
    // 识别文字、写历史的后台线程由 ocr_、history_ 析构时等它们结束（它们是本对象的子对象）
}

void ScreenshotController::update_action_texts() {
    for (std::size_t i = 0; i < actions_.size(); ++i) {
        actions_[i]->setShortcut(settings_.hotkeys[i]);  // 菜单里显示全局快捷键
    }
    // 录 GIF 时这一项变成"停止录制 GIF"
    QAction* gif = actions_[static_cast<std::size_t>(HotkeyAction::RecordGif)];
    gif->setText(gif_ ? QStringLiteral("停止录制 GIF(&G)") : QStringLiteral("录制 GIF(&G)"));
}

QStringList ScreenshotController::apply_settings() {
    settings_ = AppSettings::load();
    update_action_texts();
    QStringList problems;
    for (std::size_t i = 0; i < hotkeys_.size(); ++i) {
        GlobalHotkey* hotkey = hotkeys_[i];
        const QKeySequence& sequence = settings_.hotkeys[i];
        if (hotkey != nullptr && !hotkey->set_shortcut(sequence)) {
            const auto which = static_cast<HotkeyAction>(i);
            QString problem = QStringLiteral("%1快捷键 %2 被其它程序占用了").arg(hotkey_action_name(which), hotkey_text(sequence));
            if (which == HotkeyAction::Capture) {
                problem += QStringLiteral("（如 PixPin、Snipaste、QQ、微信）");
            }
            problems << problem;
        }
    }
    return problems;
}

void ScreenshotController::set_hotkeys_suspended(bool suspended) {
    for (GlobalHotkey* hotkey : hotkeys_) {
        if (hotkey != nullptr) {
            hotkey->set_enabled(!suspended);
        }
    }
}

void ScreenshotController::trigger(HotkeyAction which, int delay_ms) {
    switch (which) {
        case HotkeyAction::Capture:
            start_capture(SnipSession::Mode::Normal, Preselect::None, delay_ms);
            break;
        case HotkeyAction::CaptureScreen:
            start_capture(SnipSession::Mode::Normal, Preselect::Screen, delay_ms);
            break;
        case HotkeyAction::CaptureWindow:
            start_capture(SnipSession::Mode::Normal, Preselect::Window, delay_ms);
            break;
        case HotkeyAction::Ocr:
            start_capture(SnipSession::Mode::Ocr, Preselect::None, delay_ms);
            break;
        case HotkeyAction::Translate:
            start_capture(SnipSession::Mode::Translate, Preselect::None, delay_ms);
            break;
        case HotkeyAction::LongCapture:
            start_capture(SnipSession::Mode::LongCapture, Preselect::None, delay_ms);
            break;
        case HotkeyAction::RecordGif:
            if (gif_) {
                gif_->stop();  // 录制中再按一次：停止
            } else {
                start_capture(SnipSession::Mode::RecordGif, Preselect::None, delay_ms);
            }
            break;
        case HotkeyAction::Pin:
            pin_clipboard();
            break;
        case HotkeyAction::History:
            show_history();
            break;
        case HotkeyAction::BossKey:
            emit boss_key_triggered();
            break;
        case HotkeyAction::MiniMode:
            emit mini_mode_triggered();
            break;
        case HotkeyAction::ClosePlayer:
            emit close_player_triggered();
            break;
    }
}

// ============================================================================
// 截图
// ============================================================================

void ScreenshotController::start_capture(SnipSession::Mode mode, Preselect preselect, int delay_ms) {
    if (session_ || capture_pending_) {
        return;  // 已经在截图了
    }
    if (scroll_ || gif_) {
        // 长截图、录 GIF 进行中再开截图，遮罩会挡住正在截的画面
        show_toast(scroll_ ? QStringLiteral("正在长截图，先点「完成」或「取消」")
                           : QStringLiteral("正在录制 GIF，先停止录制"),
                   cursor_physical_pos());
        return;
    }
    if (delay_ms <= 0) {
        // 截取当前窗口：遮罩一出来前台就变成遮罩了，先把前台窗口记下来
        capture_now(mode, preselect, preselect == Preselect::Window ? foreground_window_rect() : std::nullopt);
        return;
    }
    capture_pending_ = true;
    QTimer::singleShot(delay_ms, this, [this, mode, preselect] {
        capture_pending_ = false;
        capture_now(mode, preselect, preselect == Preselect::Window ? foreground_window_rect() : std::nullopt);
    });
}

void ScreenshotController::capture_now(SnipSession::Mode mode, Preselect preselect, std::optional<QRect> window_rect) {
    if (session_) {
        return;
    }
    std::optional<DesktopSnapshot> snapshot = take_desktop_snapshot(settings_.detect_windows);
    if (!snapshot) {
        notify(QStringLiteral("截图失败"), QStringLiteral("没能抓取屏幕画面，可能正处在锁屏或系统安全界面"));
        return;
    }
    std::optional<QRect> initial;
    if (preselect == Preselect::Screen) {
        const QPoint cursor = cursor_physical_pos();
        for (const MonitorShot& monitor : snapshot->monitors) {
            if (monitor.rect.contains(cursor)) {
                initial = monitor.rect;
            }
        }
    } else if (preselect == Preselect::Window && window_rect) {
        initial = window_rect->intersected(snapshot->bounds);
    }
    // 识别网页、新式应用里的控件要跨进程问目标程序，放在后台线程里；第一次用到时才建
    if (settings_.detect_windows && settings_.detect_elements && probe_ == nullptr) {
        probe_ = new ElementProbe(this);
    }
    session_ = new SnipSession(std::move(*snapshot), settings_, mode, settings_.detect_elements ? probe_ : nullptr, this);
    if (initial && !initial->isEmpty()) {
        session_->set_initial_selection(*initial);
    }
    connect(session_, &SnipSession::finished, this, &ScreenshotController::on_finished);
    session_->start();
}

void ScreenshotController::on_finished(SnipSession::Finish action, const SnipResult& result) {
    switch (action) {
        case SnipSession::Finish::Cancel:
            break;
        case SnipSession::Finish::ColorCopied:
            show_toast(QStringLiteral("已复制颜色 %1").arg(result.text), cursor_physical_pos());
            break;
        case SnipSession::Finish::Copy:
            copy_image_to_clipboard(result.image);
            remember_copy(result.image, result.rect.topLeft());
            record_history(result.image, result.document, QStringLiteral("截图"));
            break;
        case SnipSession::Finish::Save: {
            const QString path = result.text;
            if (tray_ != nullptr && tray_->visible()) {
                tray_->show_message(QStringLiteral("截图已保存"),
                                    QStringLiteral("%1\n点这里打开所在文件夹").arg(QDir::toNativeSeparators(path)),
                                    [path] { reveal_in_explorer(path); });
            } else {
                show_toast(QStringLiteral("已保存到 %1").arg(QDir::toNativeSeparators(path)), result.rect.center());
            }
            record_history(result.image, result.document, QStringLiteral("截图"));
            break;
        }
        case SnipSession::Finish::Pin:
            add_pin(result.document, result.rect.topLeft());  // 贴在原位置，和刚才截的屏幕内容正好重合
            record_history(result.image, result.document, QStringLiteral("截图"));
            break;
        case SnipSession::Finish::Ocr:
            recognize(result.image, result.rect);
            record_history(result.image, result.document, QStringLiteral("截图"));
            break;
        case SnipSession::Finish::Translate:
            translate_image(result.image, result.rect);
            record_history(result.image, result.document, QStringLiteral("截图"));
            break;
        case SnipSession::Finish::LongCapture:
            start_long_capture(result.rect);
            break;
        case SnipSession::Finish::RecordGif:
            start_gif(result.rect);
            break;
    }
}

void ScreenshotController::record_history(const QImage& image, const AnnotatedImage& document, const QString& kind) {
    if (settings_.history_enabled && !image.isNull()) {
        history_->add(image, document, kind, settings_.history_limit);
    }
}

void ScreenshotController::remember_copy(const QImage& image, QPoint physical_pos) {
    last_copy_size_ = image.size();
    last_copy_hash_ = image_hash(image);
    last_copy_pos_ = physical_pos;
}

// ============================================================================
// 贴图
// ============================================================================

void ScreenshotController::add_pin(const AnnotatedImage& document, std::optional<QPoint> physical_pos) {
    if (document.empty()) {
        return;
    }
    if (!physical_pos) {
        // 以鼠标为中心贴出来，但不超出鼠标所在的屏幕
        const QPoint cursor = cursor_physical_pos();
        const QRect screen = physical_geometry(screen_at_physical(cursor));
        const QSize size = document.base.size();
        QPoint top_left = cursor - QPoint(size.width() / 2, size.height() / 2);
        top_left.setX(std::max(screen.left(), std::min(top_left.x(), screen.left() + screen.width() - size.width())));
        top_left.setY(std::max(screen.top(), std::min(top_left.y(), screen.top() + screen.height() - size.height())));
        physical_pos = top_left;
    }
    pins_.removeIf([](const QPointer<PinWindow>& pin) { return pin.isNull(); });
    auto* pin = new PinWindow(document, *physical_pos, settings_.effective_screenshot_folder());
    const QPointer<PinWindow> guard(pin);
    connect(pin, &PinWindow::close_all_requested, this, &ScreenshotController::close_all_pins);
    connect(pin, &PinWindow::edit_requested, this, [this, guard] {
        if (guard) {
            open_editor(guard->document(), QStringLiteral("编辑贴图"), ImageEditorWindow::Purpose::EditPin, guard);
        }
    });
    connect(pin, &PinWindow::ocr_requested, this, [this, guard](const QImage& image) {
        recognize(image, guard ? guard->physical_image_rect() : QRect());
    });
    connect(pin, &PinWindow::translate_requested, this, [this, guard](const QImage& image) {
        translate_image(image, guard ? guard->physical_image_rect() : QRect());
    });
    pins_.append(pin);
    pin->show();
    pin->raise();
    pin->activateWindow();
}

void ScreenshotController::close_all_pins() {
    for (const QPointer<PinWindow>& pin : std::as_const(pins_)) {
        if (pin) {
            pin->close();
        }
    }
    pins_.clear();
}

void ScreenshotController::pin_clipboard() {
    if (session_) {
        return;  // 截图界面开着时不贴，免得贴图盖在遮罩上
    }
    const QPoint cursor = cursor_physical_pos();
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    QImage image;
    std::optional<QPoint> position;
    if (mime != nullptr && mime->hasImage()) {
        image = qvariant_cast<QImage>(mime->imageData());
        // 刚用截图复制的图：贴回截图的原位置
        if (!image.isNull() && image.size() == last_copy_size_ && image_hash(image) == last_copy_hash_) {
            position = last_copy_pos_;
        }
    }
    if (image.isNull() && mime != nullptr && mime->hasUrls()) {
        // 资源管理器里复制的图片文件
        for (const QUrl& url : mime->urls()) {
            if (url.isLocalFile()) {
                image = load_image(url.toLocalFile());
                if (!image.isNull()) {
                    break;
                }
            }
        }
    }
    if (image.isNull() && mime != nullptr && mime->hasText() && !mime->text().trimmed().isEmpty()) {
        QScreen* screen = screen_at_physical(cursor);
        image = render_text_image(mime->text(), screen != nullptr ? screen->devicePixelRatio() : 1.0);
    }
    if (image.isNull()) {
        show_toast(QStringLiteral("剪贴板里没有图片或文字"), cursor);
        return;
    }
    add_pin(AnnotatedImage{image, {}, 0}, position);
}

// ============================================================================
// 识别文字、翻译
// ============================================================================

void ScreenshotController::recognize(const QImage& image, const QRect& near) {
    auto* dialog = new TextResultDialog();
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &TextResultDialog::translate_requested, this,
            [this, dialog](const QString& text) { translate_text(text, dialog); });
    place_window(dialog, near);
    show_window(dialog);
    const QPointer<TextResultDialog> target(dialog);
    ocr_->recognize(image, dialog, [target](const OcrService::Result& result) {
        if (!target) {
            return;
        }
        if (result) {
            target->set_text(lines_text(result->lines), result->engine, result->notice);
        } else {
            target->set_error(result.error());
        }
    });
}

void ScreenshotController::translate_image(const QImage& image, const QRect& near) {
    auto* window = new TranslateWindow();
    window->set_image(image, near);
    connect(window, &TranslateWindow::pin_requested, this, [this](const QImage& translated, const QRect& rect) {
        // 有原截图位置就贴回原处，正好盖住原文；没有就以鼠标为中心
        add_pin(AnnotatedImage{translated, {}, 0},
                rect.isEmpty() ? std::nullopt : std::optional<QPoint>(rect.topLeft()));
    });
    connect(window, &TranslateWindow::settings_requested, this, &ScreenshotController::translate_settings_requested);
    // 知道截图在屏幕上的位置、又开着「直接盖在原图上」：先不弹窗口，翻译好了直接贴回原处（哪句对哪句一眼就看出来）；
    // 盖不回去（没有文字位置、出错）时窗口才出来。从历史里翻译的图没有屏幕位置，照旧弹窗口
    if (!near.isEmpty() && AppSettings::load().translate.pin_in_place) {
        window->set_pin_in_place(true);
        connect(window, &TranslateWindow::window_needed, this, [this, window, near] {
            place_window(window, near);
            show_window(window);
        });
        show_toast(QStringLiteral("正在识别、翻译…"), near.center());
    } else {
        place_window(window, near);
        show_window(window);
    }
    const QPointer<TranslateWindow> target(window);
    ocr_->recognize(image, window, [target](const OcrService::Result& result) {
        if (!target) {
            return;
        }
        if (result) {
            // 折行的正文合成段落再翻，译文通顺得多
            target->set_blocks(group_paragraphs(result->lines), result->notice);
        } else {
            target->set_error(result.error());
        }
    });
}

void ScreenshotController::translate_text(const QString& text, const QWidget* near) {
    auto* window = new TranslateWindow();
    connect(window, &TranslateWindow::settings_requested, this, &ScreenshotController::translate_settings_requested);
    if (near != nullptr) {
        window->move(near->pos() + QPoint(kCascadeOffset, kCascadeOffset));
    } else {
        place_window(window, QRect());
    }
    show_window(window);
    window->set_text(text);
}

// ============================================================================
// 编辑、长截图、GIF、历史
// ============================================================================

void ScreenshotController::open_editor(const AnnotatedImage& document, const QString& title,
                                       ImageEditorWindow::Purpose purpose, QPointer<PinWindow> pin) {
    auto* editor = new ImageEditorWindow(document, title, settings_.effective_screenshot_folder(), purpose);
    connect(editor, &ImageEditorWindow::applied, this, [pin](const AnnotatedImage& edited) {
        if (pin) {
            pin->set_document(edited);
        }
    });
    connect(editor, &ImageEditorWindow::pin_requested, this,
            [this](const AnnotatedImage& edited) { add_pin(edited, std::nullopt); });
    connect(editor, &ImageEditorWindow::ocr_requested, this, [this](const QImage& image) { recognize(image, QRect()); });
    connect(editor, &ImageEditorWindow::translate_requested, this,
            [this](const QImage& image) { translate_image(image, QRect()); });
    // 编辑窗口里复制的图没有"原位置"：之后按贴图时以鼠标为中心贴出来（剪贴板里的图和上次截图对不上，自然如此）
    show_window(editor);
}

void ScreenshotController::edit_image(const QImage& image, const QString& title) {
    if (!image.isNull()) {
        open_editor(AnnotatedImage{image, {}, 0}, title, ImageEditorWindow::Purpose::Standalone);
    }
}

void ScreenshotController::start_long_capture(const QRect& region) {
    auto* capture = new ScrollCaptureController(region, this);
    scroll_ = capture;
    connect(capture, &ScrollCaptureController::finished, this, [this](const QImage& image, const QRect& /*rect*/) {
        if (image.isNull()) {
            return;  // 取消了
        }
        const AnnotatedImage document{image, {}, 0};
        record_history(image, document, QStringLiteral("长截图"));
        // 拼好的长图在编辑窗口里打开：可以标注，再复制、保存或贴出来
        open_editor(document, QStringLiteral("长截图"), ImageEditorWindow::Purpose::Standalone);
    });
    capture->start();
}

void ScreenshotController::start_gif(const QRect& region) {
    const QString folder = settings_.effective_screenshot_folder();
    QDir().mkpath(folder);
    auto* gif = new GifCaptureController(region, unique_file_path(folder, gif_base_name(), QStringLiteral("gif")),
                                         settings_.gif_fps, settings_.gif_cursor, this);
    const QString error = gif->start();
    if (!error.isEmpty()) {
        delete gif;
        notify(QStringLiteral("没能开始录制 GIF"), error);
        return;
    }
    gif_ = gif;
    update_action_texts();
    connect(gif, &GifCaptureController::finished, this,
            [this](const QString& path, double seconds, qint64 /*bytes*/, int frames, const QString& failure) {
                gif_ = nullptr;  // 控制器随后自己删除，先把"停止录制 GIF"改回来
                update_action_texts();
                if (path.isEmpty()) {
                    return;  // 取消了
                }
                auto* dialog = new GifResultDialog(path, seconds, frames, failure);
                connect(dialog, &GifResultDialog::play_requested, this, &ScreenshotController::play_requested);
                place_window(dialog, QRect());
                show_window(dialog);
            });
}

void ScreenshotController::show_history() {
    if (!history_window_) {
        auto* window = new HistoryWindow(*history_, settings_.effective_screenshot_folder());
        connect(window, &HistoryWindow::edit_requested, this, [this](const HistoryEntry& entry) {
            open_editor(history_->load_document(entry), QStringLiteral("截图历史"), ImageEditorWindow::Purpose::Standalone);
        });
        connect(window, &HistoryWindow::pin_requested, this,
                [this](const HistoryEntry& entry) { add_pin(history_->load_document(entry), std::nullopt); });
        connect(window, &HistoryWindow::ocr_requested, this, [this](const QImage& image) { recognize(image, QRect()); });
        connect(window, &HistoryWindow::translate_requested, this,
                [this](const QImage& image) { translate_image(image, QRect()); });
        history_window_ = window;
        place_window(window, QRect());
    }
    if (history_window_->isMinimized()) {
        history_window_->showNormal();
    }
    show_window(history_window_);
}

// ============================================================================
// 窗口和提示
// ============================================================================

void ScreenshotController::place_window(QWidget* window, const QRect& near) const {
    const QPoint anchor = near.isEmpty() ? cursor_physical_pos() : near.center();
    QScreen* screen = screen_at_physical(anchor);
    window->setScreen(screen);
    window->adjustSize();
    const QRect available = screen->availableGeometry();
    QRect frame(QPoint(), window->size());
    frame.moveCenter(near.isEmpty() ? available.center() : physical_to_logical(anchor, screen).toPoint());
    frame.moveLeft(std::clamp(frame.left(), available.left(), std::max(available.left(), available.right() - frame.width())));
    frame.moveTop(std::clamp(frame.top(), available.top(), std::max(available.top(), available.bottom() - frame.height())));
    window->move(frame.topLeft());
}

void ScreenshotController::show_window(QWidget* window) {
    windows_.removeIf([](const QPointer<QWidget>& w) { return w.isNull(); });
    if (!windows_.contains(window)) {
        windows_.append(window);
    }
    window->show();
    window->raise();
    window->activateWindow();
}

void ScreenshotController::notify(const QString& title, const QString& text) {
    if (tray_ != nullptr && tray_->visible()) {
        tray_->show_message(title, text);
    } else {
        show_toast(QStringLiteral("%1：%2").arg(title, text), cursor_physical_pos());
    }
}

void ScreenshotController::show_toast(const QString& text, QPoint physical_pos) {
    // 鼠标旁边一闪而过的小提示，不抢焦点
    auto* toast = new QLabel(text);
    toast->setObjectName(QStringLiteral("toast"));
    toast->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    toast->setAttribute(Qt::WA_TranslucentBackground);  // 圆角外面透明
    toast->setAttribute(Qt::WA_ShowWithoutActivating);
    toast->setAttribute(Qt::WA_DeleteOnClose);
    QScreen* screen = screen_at_physical(physical_pos);
    toast->setScreen(screen);
    toast->adjustSize();
    toast->move((physical_to_logical(physical_pos, screen) + QPointF(16.0, 16.0)).toPoint());
    toast->show();
    QTimer::singleShot(kToastMs, toast, &QWidget::close);
}

}  // namespace mp::ui
