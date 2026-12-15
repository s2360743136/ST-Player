#pragma once

#include <QDialog>
#include <QStringList>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace mp {
struct MediaInfo;
}

namespace mp::ui {

// "打开 URL"对话框：可编辑下拉框带历史记录，剪贴板里有地址时自动填入
class UrlDialog : public QDialog {
    Q_OBJECT

public:
    explicit UrlDialog(const QStringList& history, QWidget* parent = nullptr);

    [[nodiscard]] QString url() const;

    // 校验通过才关闭对话框，否则在下方显示错误提示
    void accept() override;

protected:
    // 可编辑下拉框会吞掉回车和 Esc，传不到对话框，这里接住
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QComboBox* combo_ = nullptr;
    QLabel* error_ = nullptr;
};

// "媒体信息"对话框：格式、编码、分辨率、码率等，可一键复制
class MediaInfoDialog : public QDialog {
    Q_OBJECT

public:
    explicit MediaInfoDialog(const MediaInfo& info, QWidget* parent = nullptr);
};

// 截图"识别文字"的结果窗口：识别期间显示"正在识别…"，完成后显示文字（可以直接修改），一键复制。
// 不是模态的，可以同时开好几个对照着看
class TextResultDialog : public QDialog {
    Q_OBJECT

public:
    explicit TextResultDialog(QWidget* parent = nullptr);

    // 识别完成（没有文字时传空字符串）。engine：用的哪个识字引擎；notice：云端失败、改用本地识别时的说明
    void set_text(const QString& text, const QString& engine = {}, const QString& notice = {});
    void set_error(const QString& message);   // 识别失败的原因

signals:
    // 点了"翻译"：text 是窗口里当前的文字（用户可能改过）
    void translate_requested(const QString& text);

private:
    QLabel* status_ = nullptr;
    QPlainTextEdit* edit_ = nullptr;
    QPushButton* copy_ = nullptr;
    QPushButton* translate_ = nullptr;
};

}  // namespace mp::ui
