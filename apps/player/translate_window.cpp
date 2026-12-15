#include "translate_window.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "app_settings.h"
#include "core/ocr_text.h"

namespace mp::ui {

namespace {

constexpr int kWindowWidth = 820;
constexpr int kWindowHeight = 460;
constexpr int kMinFontPixels = 9;           // 译文字号最小 9 像素：再小就看不清了
constexpr qreal kFontPerLineHeight = 0.78;  // 字号 ≈ 识别框高度 × 0.78：识别框比字形本身高一些
constexpr int kInkDistance = 120;           // 和底色的差距（RGB 三个分量差的和）超过它才算文字的像素
constexpr int kMinContrast = 200;           // 译文颜色和底色至少差这么多，不够就换成黑或白
constexpr int kMaxInkSamples = 20'000;      // 估算文字颜色时最多看这么多个像素，大段文字隔行隔列取样
const QString kTargetKey = QStringLiteral("translate/target");

int color_distance(const QColor& a, const QColor& b) {
    return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) + std::abs(a.blue() - b.blue());
}

int median(std::vector<int>& values) {
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

// 底色：取 rect 外面紧挨着的一圈像素的中位色（文字外面一般就是底色；取中位数不怕旁边偶尔压到别的东西）
QColor border_color(const QImage& image, const QRect& rect) {
    std::vector<int> red;
    std::vector<int> green;
    std::vector<int> blue;
    auto sample = [&](int x, int y) {
        if (image.rect().contains(x, y)) {
            const QRgb pixel = image.pixel(x, y);
            red.push_back(qRed(pixel));
            green.push_back(qGreen(pixel));
            blue.push_back(qBlue(pixel));
        }
    };
    const QRect ring = rect.adjusted(-2, -2, 2, 2);
    for (int x = ring.left(); x <= ring.right(); ++x) {
        sample(x, ring.top());
        sample(x, ring.bottom());
    }
    for (int y = ring.top() + 1; y < ring.bottom(); ++y) {
        sample(ring.left(), y);
        sample(ring.right(), y);
    }
    if (red.empty()) {
        return Qt::white;
    }
    return QColor(median(red), median(green), median(blue));
}

// 和底色对比足够的颜色：底色亮就用深色字，底色暗就用白字
QColor contrast_color(const QColor& background) {
    return background.lightness() > 140 ? QColor(20, 20, 20) : QColor(Qt::white);
}

// 文字颜色：框里和底色差别明显的像素（就是字的笔画）的中位色。几乎找不到笔画、或者颜色太接近底色时按底色选黑或白
QColor ink_color(const QImage& image, const QRect& rect, const QColor& background) {
    const qint64 area = qint64(rect.width()) * rect.height();
    const int step = std::max(1, static_cast<int>(std::sqrt(static_cast<double>(area) / kMaxInkSamples)));
    std::vector<int> red;
    std::vector<int> green;
    std::vector<int> blue;
    for (int y = rect.top(); y <= rect.bottom(); y += step) {
        for (int x = rect.left(); x <= rect.right(); x += step) {
            const QColor pixel = QColor::fromRgb(image.pixel(x, y));
            if (color_distance(pixel, background) > kInkDistance) {
                red.push_back(pixel.red());
                green.push_back(pixel.green());
                blue.push_back(pixel.blue());
            }
        }
    }
    constexpr std::size_t kMinStrokePixels = 10;  // 少于 10 个"笔画像素"：多半只是噪点，不足以判断颜色
    if (red.size() < kMinStrokePixels) {
        return contrast_color(background);
    }
    const QColor ink(median(red), median(green), median(blue));
    return color_distance(ink, background) < kMinContrast ? contrast_color(background) : ink;
}

// 在 box 里写一段译文：从和原文差不多大的字号开始，放不下就逐步缩小（自动换行），最小 kMinFontPixels
void draw_fitted_text(QPainter& painter, const QRectF& box, const QString& text, const QColor& color, qreal line_height) {
    constexpr int kFlags = Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignVCenter;
    QFont font = QApplication::font();
    int size = std::max(kMinFontPixels, qRound(line_height * kFontPerLineHeight));
    for (; size > kMinFontPixels; --size) {
        font.setPixelSize(size);
        const QRectF needed = QFontMetricsF(font).boundingRect(QRectF(0.0, 0.0, box.width(), 1e6), kFlags, text);
        if (needed.height() <= box.height() + 1.0 && needed.width() <= box.width() + 1.0) {
            break;
        }
    }
    font.setPixelSize(size);
    painter.setFont(font);
    painter.setPen(color);
    painter.drawText(box, kFlags, text);
}

}  // namespace

TranslateWindow::TranslateWindow(QWidget* parent) : QDialog(parent) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QStringLiteral("翻译"));
    // 播放器可能缩在托盘里、没有可见的父窗口，翻译窗口自己置顶，免得被别的窗口挡住找不到
    setWindowFlag(Qt::WindowStaysOnTopHint);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    setMinimumSize(520, 300);
    resize(kWindowWidth, kWindowHeight);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);

    auto* top = new QHBoxLayout();
    top->setSpacing(8);
    top->addWidget(new QLabel(QStringLiteral("译成："), this));
    target_ = new QComboBox(this);
    for (const TranslateLanguage& language : translate_languages()) {
        target_->addItem(QString::fromUtf8(language.name), QString::fromLatin1(language.code));
    }
    const int saved = target_->findData(AppSettings::load().translate.target);
    target_->setCurrentIndex(std::max(0, saved));
    top->addWidget(target_);
    top->addStretch(1);
    auto* settings = new QPushButton(QStringLiteral("翻译服务设置…"), this);
    settings->setAutoDefault(false);
    top->addWidget(settings);
    layout->addLayout(top);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    source_edit_ = new QPlainTextEdit(splitter);
    source_edit_->setObjectName(QStringLiteral("ocrText"));  // 和识别文字结果窗口同一套样式
    source_edit_->setPlaceholderText(QStringLiteral("原文：每行一段，可以改了再点「重新翻译」"));
    result_edit_ = new QPlainTextEdit(splitter);
    result_edit_->setObjectName(QStringLiteral("ocrText"));
    result_edit_->setPlaceholderText(QStringLiteral("译文"));
    splitter->addWidget(source_edit_);
    splitter->addWidget(result_edit_);
    layout->addWidget(splitter, 1);

    status_ = new QLabel(this);
    status_->setProperty("secondary", true);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);  // 出错时方便把错误码复制出来
    layout->addWidget(status_);

    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    pin_button_ = new QPushButton(QStringLiteral("贴出译图"), this);
    pin_button_->setToolTip(QStringLiteral("把译文盖在截图里原文的位置，钉在屏幕上对照着看"));
    retry_button_ = new QPushButton(QStringLiteral("重新翻译"), this);
    retry_button_->setToolTip(QStringLiteral("改了原文、换了翻译服务或目标语言后，重新翻译"));
    copy_button_ = new QPushButton(QStringLiteral("复制译文"), this);
    copy_button_->setProperty("primary", true);  // 先设好属性再显示，样式表才能匹配上
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    for (QPushButton* button : {pin_button_, retry_button_, copy_button_, close}) {
        button->setAutoDefault(false);  // 回车留给输入框换行
    }
    buttons->addWidget(pin_button_);
    buttons->addStretch(1);
    buttons->addWidget(retry_button_);
    buttons->addWidget(copy_button_);
    buttons->addWidget(close);
    layout->addLayout(buttons);

    connect(&translator_, &Translator::finished, this, &TranslateWindow::on_translated);
    connect(&translator_, &Translator::failed, this, &TranslateWindow::on_failed);
    connect(target_, &QComboBox::currentIndexChanged, this, [this] {
        QSettings().setValue(kTargetKey, target_->currentData());  // 记住选择，下次翻译默认还是它
        start_translation();
    });
    connect(retry_button_, &QPushButton::clicked, this, &TranslateWindow::start_translation);
    connect(copy_button_, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(result_edit_->toPlainText());
        copy_button_->setText(QStringLiteral("已复制"));
    });
    connect(pin_button_, &QPushButton::clicked, this, [this] { emit pin_requested(render_translated(), screen_rect_); });
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    connect(settings, &QPushButton::clicked, this, &TranslateWindow::settings_requested);
    pin_button_->hide();  // 只有截图翻译才有"贴出译图"
    update_buttons();
}

void TranslateWindow::set_image(const QImage& image, const QRect& screen_rect) {
    image_ = image;
    screen_rect_ = screen_rect;
    recognizing_ = true;
    setWindowTitle(QStringLiteral("截图翻译"));
    pin_button_->show();
    set_status(QStringLiteral("正在识别文字…"), false);
    update_buttons();
}

void TranslateWindow::set_blocks(const std::vector<TextLine>& blocks, const QString& notice) {
    recognizing_ = false;
    blocks_ = blocks;
    ocr_notice_ = notice;
    engine_boxes_ = blocks_.empty() || std::any_of(blocks_.begin(), blocks_.end(),
                                                   [](const TextLine& block) { return !block.box.isNull(); });
    source_edit_->setPlainText(lines_text(blocks_));
    if (blocks_.empty()) {
        set_status(QStringLiteral("没有识别到文字。图里的字太小或太模糊时，可以把截图区域框得紧一点再试"), false);
        update_buttons();
        fall_back_to_window();
        return;
    }
    start_translation();
}

void TranslateWindow::set_text(const QString& text) {
    blocks_.clear();
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        blocks_.push_back({line, QRectF(), 0.0});
    }
    source_edit_->setPlainText(text);
    start_translation();
}

void TranslateWindow::set_error(const QString& message) {
    recognizing_ = false;
    set_status(message, true);
    update_buttons();
    fall_back_to_window();
}

QString TranslateWindow::resolved_target() const {
    const QString target = target_->currentData().toString();
    if (target != QLatin1String("auto")) {
        return target;
    }
    return QString::fromStdString(auto_target_language(source_edit_->toPlainText().toStdString()));
}

void TranslateWindow::start_translation() {
    if (recognizing_) {
        return;
    }
    // 原文可能被用户改过：每行一段。段数没变就沿用原来的位置（还能贴译图），变了就只翻文字
    const QStringList lines = source_edit_->toPlainText().split(QLatin1Char('\n'));
    const bool same_layout = lines.size() == static_cast<qsizetype>(blocks_.size());
    std::vector<TextLine> blocks;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const TextLine* old = same_layout ? &blocks_[static_cast<std::size_t>(i)] : nullptr;
        blocks.push_back({lines.at(i), old != nullptr ? old->box : QRectF(), old != nullptr ? old->line_height : 0.0});
    }
    blocks_ = std::move(blocks);
    translations_.clear();
    result_edit_->clear();
    copy_button_->setText(QStringLiteral("复制译文"));

    QStringList texts;
    for (const TextLine& block : blocks_) {
        texts << block.text;
    }
    if (texts.join(QString()).trimmed().isEmpty()) {
        set_status(QStringLiteral("没有要翻译的文字"), false);
        update_buttons();
        fall_back_to_window();
        return;
    }
    const TranslateSettings settings = AppSettings::load().translate;
    if (!settings.ready()) {
        translator_.cancel();
        set_status(QStringLiteral("还没有设置翻译服务：点右上角的「翻译服务设置」选一个、填上密钥就能用"
                                  "（推荐百度翻译，或者选「大模型」用免费的智谱 GLM-4-Flash）"),
                   true);
        update_buttons();
        fall_back_to_window();  // 没设置翻译服务：要在窗口里看到提示、点「翻译服务设置」
        return;
    }
    set_status(QStringLiteral("正在用%1翻译…").arg(provider_name(settings.provider)), false);
    translator_.translate(settings, texts, resolved_target());
    update_buttons();
}

void TranslateWindow::on_translated(const QStringList& translations) {
    translations_ = translations;
    result_edit_->setPlainText(translations.join(QLatin1Char('\n')));
    const qsizetype count = std::count_if(blocks_.begin(), blocks_.end(),
                                          [](const TextLine& block) { return !block.text.trimmed().isEmpty(); });
    QString status =
        QStringLiteral("已翻译 %1 段 · %2").arg(count).arg(provider_name(AppSettings::load().translate.provider));
    if (!ocr_notice_.isEmpty()) {
        status += QStringLiteral("\n提示：%1").arg(ocr_notice_);
    }
    set_status(status, false);
    update_buttons();
    if (pin_in_place_) {
        // 能贴译图（有截图、有文字位置、译文和原文一一对应）就直接盖回原处，窗口不用出来了
        if (pin_button_->isEnabled()) {
            pin_in_place_ = false;
            emit pin_requested(render_translated(), screen_rect_);
            close();  // 设了 WA_DeleteOnClose：没显示过的窗口 close 也会删掉自己
            return;
        }
        // 盖不回去：把按钮上的原因（大模型识图不给位置等）写进状态栏，再弹窗口
        set_status(QStringLiteral("%1\n没法直接盖回原图：%2").arg(status, pin_button_->toolTip()), false);
        fall_back_to_window();
    }
}

void TranslateWindow::on_failed(const QString& message) {
    set_status(QStringLiteral("翻译失败：%1").arg(message), true);
    update_buttons();
    fall_back_to_window();
}

void TranslateWindow::fall_back_to_window() {
    if (!pin_in_place_) {
        return;  // 本来就是弹窗口的模式，或者已经退回过了
    }
    pin_in_place_ = false;
    emit window_needed();
}

void TranslateWindow::set_status(const QString& text, bool error) {
    status_->setText(text);
    if (status_->property("error").toBool() != error) {
        status_->setProperty("error", error);
        status_->setProperty("secondary", !error);
        // 动态属性变了要重新套一次样式表，颜色才会变
        status_->style()->unpolish(status_);
        status_->style()->polish(status_);
    }
}

void TranslateWindow::update_buttons() {
    const bool busy = recognizing_ || translator_.busy();
    retry_button_->setEnabled(!busy);
    copy_button_->setEnabled(!translations_.isEmpty());
    // 贴译图要有截图、每段都有位置、译文和原文一一对应
    const bool has_boxes = std::any_of(blocks_.begin(), blocks_.end(),
                                       [](const TextLine& block) { return !block.box.isEmpty(); });
    const bool aligned = translations_.size() == static_cast<qsizetype>(blocks_.size());
    pin_button_->setEnabled(!busy && !image_.isNull() && has_boxes && aligned);
    // 贴不了的两种原因：识字引擎本来就不给位置（大模型识图），或者用户改了原文的段数
    pin_button_->setToolTip(has_boxes || image_.isNull()
                                ? QStringLiteral("把译文盖在截图里原文的位置，钉在屏幕上对照着看")
                                : (!engine_boxes_ ? QStringLiteral("这次识字的结果没有文字位置（大模型识图），没法把译文贴回原图")
                                                  : QStringLiteral("原文的段数改了，对不回截图里的位置了")));
}

QImage TranslateWindow::render_translated() const {
    const QImage source = image_.convertToFormat(QImage::Format_RGB32);
    QImage result = source.copy();
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
        const TextLine& block = blocks_[i];
        const QString text = translations_.value(static_cast<qsizetype>(i)).trimmed();
        if (block.box.isEmpty() || text.isEmpty()) {
            continue;
        }
        // 往外扩 2 像素盖住字的抗锯齿边缘，底色、字色都从原图里取，看起来像原本就印着译文
        const QRect text_rect = block.box.toAlignedRect().intersected(source.rect());
        const QRect cover = text_rect.adjusted(-2, -2, 2, 2).intersected(source.rect());
        if (text_rect.isEmpty()) {
            continue;
        }
        const QColor background = border_color(source, cover);
        const QColor ink = ink_color(source, text_rect, background);
        painter.fillRect(cover, background);
        draw_fitted_text(painter, QRectF(cover).adjusted(1.0, 0.0, -1.0, 0.0), text, ink,
                         block.line_height > 0.0 ? block.line_height : text_rect.height());
    }
    painter.end();
    return result;
}

}  // namespace mp::ui
