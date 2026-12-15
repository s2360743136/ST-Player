#pragma once

#include <QDialog>
#include <QImage>
#include <QRect>
#include <QStringList>

#include <vector>

#include "ocr_service.h"
#include "translator.h"

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace mp::ui {

// 翻译窗口：左边原文（可以改了再翻），右边译文；能选目标语言、复制译文。
// 截图翻译时还能"贴出译图"：把译文盖回截图上原文的位置（底色、字色取自原图），钉在屏幕上对照着看。
// 不是模态的，可以同时开好几个；Esc 关闭
class TranslateWindow : public QDialog {
    Q_OBJECT

public:
    explicit TranslateWindow(QWidget* parent = nullptr);

    // 截图翻译：先给截图（screen_rect 是它在屏幕上的位置，物理像素；没有时传空矩形），
    // 显示"正在识别文字…"，识别完调 set_blocks
    void set_image(const QImage& image, const QRect& screen_rect);
    // 识别出的段落（box 是在截图里的位置），随即开始翻译。
    // notice：云端识字没成功、改用了本地识别时的说明，显示在状态栏里
    void set_blocks(const std::vector<TextLine>& blocks, const QString& notice = {});
    // 直接翻译一段文字（每行单独翻译），如识别文字结果窗口里点"翻译"
    void set_text(const QString& text);
    // 识别文字失败
    void set_error(const QString& message);
    // 直接盖回原图：先不显示窗口，翻译好了就发 pin_requested 并关掉自己；
    // 盖不回去（没有文字位置、没识别到字、出错）时发 window_needed，由调用方把窗口摆好、显示出来
    void set_pin_in_place(bool on) { pin_in_place_ = on; }

signals:
    // 直接盖回原图的模式下要改成显示窗口了（见 set_pin_in_place）
    void window_needed();
    // 点了"贴出译图"：image 是盖上译文的截图，screen_rect 是原截图的位置（贴在原处正好盖住原文）
    void pin_requested(const QImage& image, const QRect& screen_rect);
    // 点了"设置"：打开设置对话框的翻译页
    void settings_requested();

private:
    void start_translation();
    void on_translated(const QStringList& translations);
    void on_failed(const QString& message);
    void set_status(const QString& text, bool error);
    // 直接盖回原图的模式下还没显示窗口：退回成弹窗口（只做一次）
    void fall_back_to_window();
    void update_buttons();
    // 实际的目标语言："自动"按原文判断
    [[nodiscard]] QString resolved_target() const;
    // 截图 + 盖在原文位置上的译文
    [[nodiscard]] QImage render_translated() const;

    Translator translator_;
    QImage image_;
    QRect screen_rect_;
    std::vector<TextLine> blocks_;  // 原文段落；box 为空表示没有位置（不能贴译图）
    QStringList translations_;      // 和 blocks_ 一一对应
    QString ocr_notice_;            // 识字时的说明（云端失败改用本地识别），翻译完和结果一起显示
    bool engine_boxes_ = true;      // 识字引擎给了文字位置（大模型识图不给，这时不能贴译图）
    bool recognizing_ = false;
    bool pin_in_place_ = false;     // 翻译好直接盖回原图、不弹窗口（退回弹窗口后清掉）

    QComboBox* target_ = nullptr;
    QPlainTextEdit* source_edit_ = nullptr;
    QPlainTextEdit* result_edit_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* pin_button_ = nullptr;
    QPushButton* copy_button_ = nullptr;
    QPushButton* retry_button_ = nullptr;
};

}  // namespace mp::ui
