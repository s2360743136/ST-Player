#include "record_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "icons.h"
#include "region_selector.h"
#include "theme.h"

namespace mp::ui {

namespace {

// 帧率选项
constexpr int kFpsChoices[] = {15, 24, 30, 60};
constexpr int kDefaultFps = 30;

// 画质选项：名称 + 码率系数（见 RecordOptions::quality）
struct QualityChoice {
    const char* label;
    double factor;
};
constexpr QualityChoice kQualityChoices[] = {{"较小文件", 0.6}, {"标准", 1.0}, {"高画质", 1.6}};
constexpr int kDefaultQuality = 1;

struct FormatChoice {
    const char* label;
    AudioFileFormat format;
};
constexpr FormatChoice kFormatChoices[] = {
    {"M4A（AAC，体积小，推荐）", AudioFileFormat::M4A},
    {"MP3（兼容性最好）", AudioFileFormat::MP3},
    {"WAV（无损，文件很大）", AudioFileFormat::WAV},
    {"FLAC（无损压缩）", AudioFileFormat::FLAC},
};

QString qstr(const std::string& text) { return QString::fromStdString(text); }

QString screen_label(const ScreenInfo& screen, int index) {
    return QStringLiteral("屏幕 %1：%2×%3%4")
        .arg(index + 1)
        .arg(screen.width)
        .arg(screen.height)
        .arg(screen.primary ? QStringLiteral("（主屏）") : QString());
}

// 默认保存位置：录屏放"视频"，录音放"音乐"
QString default_folder(RecordDialog::Mode mode) {
    const auto location = mode == RecordDialog::Mode::Screen ? QStandardPaths::MoviesLocation
                                                              : QStandardPaths::MusicLocation;
    QString folder = QStandardPaths::writableLocation(location);
    return folder.isEmpty() ? QDir::homePath() : folder;
}

QString settings_key(RecordDialog::Mode mode, const char* name) {
    return QStringLiteral("record/%1/%2")
        .arg(mode == RecordDialog::Mode::Screen ? QStringLiteral("screen") : QStringLiteral("audio"),
             QString::fromLatin1(name));
}

}  // namespace

RecordDialog::RecordDialog(Mode mode, QWidget* parent) : QDialog(parent), mode_(mode) {
    setWindowTitle(mode == Mode::Screen ? QStringLiteral("录制屏幕") : QStringLiteral("录制声音"));
    setMinimumWidth(560);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(10);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

    if (mode_ == Mode::Screen) {
        build_screen_rows(form);
    }

    // 声音来源：显示实际的设备名；没有设备就禁用
    const std::string speaker = default_audio_device_name(AudioSource::System);
    const std::string microphone = default_audio_device_name(AudioSource::Microphone);
    system_check_ = new QCheckBox(this);
    system_check_->setText(speaker.empty() ? QStringLiteral("系统声音（没有找到播放设备）")
                                           : QStringLiteral("系统声音（%1）").arg(qstr(speaker)));
    system_check_->setToolTip(QStringLiteral("电脑正在播放的声音，如视频、音乐、游戏"));
    system_check_->setEnabled(!speaker.empty());
    mic_check_ = new QCheckBox(this);
    mic_check_->setText(microphone.empty() ? QStringLiteral("麦克风（没有找到录音设备）")
                                           : QStringLiteral("麦克风（%1）").arg(qstr(microphone)));
    mic_check_->setEnabled(!microphone.empty());
    auto* sound = new QVBoxLayout();
    sound->setSpacing(6);
    sound->addWidget(system_check_);
    sound->addWidget(mic_check_);
    form->addRow(QStringLiteral("声音："), sound);

    if (mode_ == Mode::Audio) {
        build_audio_rows(form);
    }

    // 保存位置
    folder_edit_ = new QLineEdit(this);
    auto* browse = new QPushButton(QStringLiteral("浏览…"), this);
    browse->setAutoDefault(false);  // 回车始终是"开始"，不能因为焦点在这个按钮上就去选文件夹
    connect(browse, &QPushButton::clicked, this, &RecordDialog::choose_folder);
    auto* folder_row = new QHBoxLayout();
    folder_row->addWidget(folder_edit_, 1);
    folder_row->addWidget(browse);
    form->addRow(QStringLiteral("保存到："), folder_row);
    auto* name_hint = new QLabel(
        QStringLiteral("文件名按开始时间自动生成，如「%1 2026-01-01 12-00-00.%2」")
            .arg(mode_ == Mode::Screen ? QStringLiteral("录屏") : QStringLiteral("录音"),
                 mode_ == Mode::Screen ? QStringLiteral("mp4") : QStringLiteral("m4a")),
        this);
    name_hint->setProperty("secondary", true);
    form->addRow(QString(), name_hint);
    layout->addLayout(form);

    error_ = new QLabel(this);
    error_->setProperty("error", true);
    error_->setWordWrap(true);
    error_->hide();
    layout->addWidget(error_);

    layout->addSpacing(8);
    auto* buttons = new QDialogButtonBox(this);
    auto* start = new QPushButton(make_icon(Icon::Record, Qt::white),
                                  mode_ == Mode::Screen ? QStringLiteral("开始录制") : QStringLiteral("开始录音"), this);
    start->setProperty("primary", true);  // 交给按钮栏之前设好，样式表才能匹配上
    start->setDefault(true);
    buttons->addButton(start, QDialogButtonBox::AcceptRole);
    buttons->addButton(QStringLiteral("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &RecordDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &RecordDialog::reject);
    layout->addWidget(buttons);

    load_settings();
}

void RecordDialog::build_screen_rows(QFormLayout* form) {
    screens_ = list_screens();
    screen_combo_ = new QComboBox(this);
    for (int i = 0; i < static_cast<int>(screens_.size()); ++i) {
        screen_combo_->addItem(make_icon(Icon::Screen), screen_label(screens_[i], i));
    }
    if (screens_.empty()) {
        screen_combo_->addItem(QStringLiteral("没有找到显示器"));
        screen_combo_->setEnabled(false);
    }
    form->addRow(QStringLiteral("屏幕："), screen_combo_);

    // 范围：整个屏幕 / 自定义区域
    full_screen_radio_ = new QRadioButton(QStringLiteral("整个屏幕"), this);
    region_radio_ = new QRadioButton(QStringLiteral("自定义区域"), this);
    full_screen_radio_->setChecked(true);
    auto* choose = new QPushButton(QStringLiteral("框选区域…"), this);
    choose->setAutoDefault(false);  // 框选完按回车应该开始录制，而不是又框选一次
    connect(choose, &QPushButton::clicked, this, &RecordDialog::choose_region);
    region_label_ = new QLabel(this);
    region_label_->setProperty("secondary", true);
    auto* range = new QHBoxLayout();
    range->setSpacing(10);
    range->addWidget(full_screen_radio_);
    range->addWidget(region_radio_);
    range->addWidget(choose);
    range->addWidget(region_label_, 1);
    form->addRow(QStringLiteral("范围："), range);
    // 换了屏幕，之前框的区域就不对了
    connect(screen_combo_, &QComboBox::currentIndexChanged, this, [this] { update_region_label(); });

    fps_combo_ = new QComboBox(this);
    for (const int fps : kFpsChoices) {
        fps_combo_->addItem(QStringLiteral("%1 帧/秒").arg(fps), fps);
    }
    quality_combo_ = new QComboBox(this);
    for (const QualityChoice& choice : kQualityChoices) {
        quality_combo_->addItem(QString::fromUtf8(choice.label), choice.factor);
    }
    auto* video_row = new QHBoxLayout();
    video_row->addWidget(fps_combo_);
    video_row->addSpacing(12);
    video_row->addWidget(new QLabel(QStringLiteral("画质："), this));
    video_row->addWidget(quality_combo_);
    video_row->addStretch(1);
    form->addRow(QStringLiteral("帧率："), video_row);

    cursor_check_ = new QCheckBox(QStringLiteral("录制鼠标指针"), this);
    minimize_check_ = new QCheckBox(QStringLiteral("开始后最小化播放器（停止：Ctrl+Alt+R 或托盘图标）"), this);
    auto* options = new QVBoxLayout();
    options->setSpacing(6);
    options->addWidget(cursor_check_);
    options->addWidget(minimize_check_);
    form->addRow(QStringLiteral("选项："), options);
}

void RecordDialog::build_audio_rows(QFormLayout* form) {
    format_combo_ = new QComboBox(this);
    for (const FormatChoice& choice : kFormatChoices) {
        format_combo_->addItem(QString::fromUtf8(choice.label), static_cast<int>(choice.format));
    }
    form->addRow(QStringLiteral("格式："), format_combo_);
}

QScreen* RecordDialog::selected_qscreen() const {
    const int index = screen_combo_ != nullptr ? screen_combo_->currentIndex() : -1;
    if (index < 0 || index >= static_cast<int>(screens_.size())) {
        return QGuiApplication::primaryScreen();
    }
    // Windows 上 QScreen::name() 就是 DXGI 的设备名（如 \\.\DISPLAY1）
    const QString name = qstr(screens_[static_cast<std::size_t>(index)].device_name);
    for (QScreen* screen : QGuiApplication::screens()) {
        if (screen->name() == name) {
            return screen;
        }
    }
    return screens_[static_cast<std::size_t>(index)].primary ? QGuiApplication::primaryScreen() : nullptr;
}

void RecordDialog::choose_region() {
    QScreen* screen = selected_qscreen();
    if (screen == nullptr) {
        error_->setText(QStringLiteral("找不到这块屏幕，没法框选"));
        error_->show();
        return;
    }
    // 框选时把对话框变透明（不能 hide：模态对话框一隐藏 exec() 就结束了）
    setWindowOpacity(0.0);
    const std::optional<QRect> rect = RegionSelector::select(screen, this);
    setWindowOpacity(1.0);
    activateWindow();
    if (!rect) {
        return;
    }
    // 逻辑坐标 -> 物理像素（DXGI 抓到的画面是物理像素）；宽高取偶数（H.264 的要求），显示的就是实际录制尺寸
    const qreal dpr = screen->devicePixelRatio();
    auto even = [](qreal value) { return static_cast<int>(std::lround(value)) & ~1; };
    region_ = CaptureRegion{static_cast<int>(std::lround(rect->x() * dpr)), static_cast<int>(std::lround(rect->y() * dpr)),
                            even(rect->width() * dpr), even(rect->height() * dpr)};
    region_screen_ = screens_.empty() ? std::string() : screens_[static_cast<std::size_t>(screen_combo_->currentIndex())].device_name;
    region_radio_->setChecked(true);
    update_region_label();
}

void RecordDialog::update_region_label() {
    const int index = screen_combo_->currentIndex();
    const bool valid = region_ && index >= 0 && index < static_cast<int>(screens_.size()) &&
                       screens_[static_cast<std::size_t>(index)].device_name == region_screen_;
    if (!valid) {
        region_label_->setText(QStringLiteral("还没框选"));
        if (region_radio_->isChecked()) {
            full_screen_radio_->setChecked(true);
        }
        return;
    }
    region_label_->setText(
        QStringLiteral("%1×%2，位置 (%3, %4)").arg(region_->width).arg(region_->height).arg(region_->x).arg(region_->y));
}

void RecordDialog::choose_folder() {
    const QString folder = QFileDialog::getExistingDirectory(this, QStringLiteral("选择保存位置"), folder_edit_->text());
    if (!folder.isEmpty()) {
        folder_edit_->setText(QDir::toNativeSeparators(folder));
    }
}

bool RecordDialog::minimize_on_start() const { return minimize_check_ != nullptr && minimize_check_->isChecked(); }

QString RecordDialog::unique_output_path() const {
    const QString prefix = mode_ == Mode::Screen ? QStringLiteral("录屏") : QStringLiteral("录音");
    const QString extension = mode_ == Mode::Screen
                                  ? QStringLiteral("mp4")
                                  : QString::fromLatin1(file_extension(static_cast<AudioFileFormat>(
                                        format_combo_->currentData().toInt())));
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss"));
    const QDir dir(folder_edit_->text().trimmed());
    QString path = dir.filePath(QStringLiteral("%1 %2.%3").arg(prefix, stamp, extension));
    // 同一秒里连录两次（或者文件已存在）就加序号，绝不覆盖已有文件
    for (int n = 2; QFileInfo::exists(path); ++n) {
        path = dir.filePath(QStringLiteral("%1 %2 (%3).%4").arg(prefix, stamp).arg(n).arg(extension));
    }
    return QDir::toNativeSeparators(path);
}

void RecordDialog::accept() {
    QString problem;
    const QString folder = folder_edit_->text().trimmed();
    if (mode_ == Mode::Audio && !system_check_->isChecked() && !mic_check_->isChecked()) {
        problem = QStringLiteral("请至少选择一个声音来源");
    } else if (mode_ == Mode::Screen && screens_.empty()) {
        problem = QStringLiteral("没有找到可以录制的显示器");
    } else if (mode_ == Mode::Screen && region_radio_->isChecked() && !region_) {
        problem = QStringLiteral("请先框选要录制的区域，或者改成录制整个屏幕");
    } else if (folder.isEmpty() || !QDir().mkpath(folder)) {
        problem = QStringLiteral("保存位置无效，或者没有权限在那里创建文件夹");
    }
    if (!problem.isEmpty()) {
        error_->setText(problem);
        error_->show();
        return;
    }

    options_ = RecordOptions{};
    options_.output_path = unique_output_path().toStdString();
    options_.system_audio = system_check_->isChecked();
    options_.microphone = mic_check_->isChecked();
    options_.record_screen = mode_ == Mode::Screen;
    if (mode_ == Mode::Screen) {
        options_.screen_device = screens_[static_cast<std::size_t>(screen_combo_->currentIndex())].device_name;
        if (region_radio_->isChecked()) {
            options_.region = region_;
        }
        options_.fps = fps_combo_->currentData().toInt();
        options_.quality = quality_combo_->currentData().toDouble();
        options_.draw_cursor = cursor_check_->isChecked();
    } else {
        options_.audio_format = static_cast<AudioFileFormat>(format_combo_->currentData().toInt());
    }
    save_settings();
    QDialog::accept();
}

void RecordDialog::load_settings() {
    const QSettings settings;
    folder_edit_->setText(QDir::toNativeSeparators(
        settings.value(settings_key(mode_, "folder"), default_folder(mode_)).toString()));
    // 录屏默认带系统声音；录音默认录麦克风（没有麦克风时录系统声音）
    const bool default_system = mode_ == Mode::Screen || !mic_check_->isEnabled();
    system_check_->setChecked(system_check_->isEnabled() &&
                              settings.value(settings_key(mode_, "system"), default_system).toBool());
    mic_check_->setChecked(mic_check_->isEnabled() &&
                           settings.value(settings_key(mode_, "mic"), mode_ == Mode::Audio).toBool());

    if (mode_ == Mode::Screen) {
        const QString device = settings.value(settings_key(mode_, "device")).toString();
        for (int i = 0; i < static_cast<int>(screens_.size()); ++i) {
            if (qstr(screens_[static_cast<std::size_t>(i)].device_name) == device) {
                screen_combo_->setCurrentIndex(i);
            }
        }
        const int fps_index = fps_combo_->findData(settings.value(settings_key(mode_, "fps"), kDefaultFps).toInt());
        fps_combo_->setCurrentIndex(fps_index >= 0 ? fps_index : fps_combo_->findData(kDefaultFps));
        const int quality_index = settings.value(settings_key(mode_, "quality"), kDefaultQuality).toInt();
        quality_combo_->setCurrentIndex(std::clamp(quality_index, 0, quality_combo_->count() - 1));
        cursor_check_->setChecked(settings.value(settings_key(mode_, "cursor"), true).toBool());
        minimize_check_->setChecked(settings.value(settings_key(mode_, "minimize"), true).toBool());
        update_region_label();
    } else {
        const int format = settings.value(settings_key(mode_, "format"), static_cast<int>(AudioFileFormat::M4A)).toInt();
        const int format_index = format_combo_->findData(format);
        format_combo_->setCurrentIndex(format_index >= 0 ? format_index : 0);
    }
}

void RecordDialog::save_settings() const {
    QSettings settings;
    settings.setValue(settings_key(mode_, "folder"), folder_edit_->text().trimmed());
    settings.setValue(settings_key(mode_, "system"), system_check_->isChecked());
    settings.setValue(settings_key(mode_, "mic"), mic_check_->isChecked());
    if (mode_ == Mode::Screen) {
        settings.setValue(settings_key(mode_, "device"), qstr(options_.screen_device));
        settings.setValue(settings_key(mode_, "fps"), options_.fps);
        settings.setValue(settings_key(mode_, "quality"), quality_combo_->currentIndex());
        settings.setValue(settings_key(mode_, "cursor"), options_.draw_cursor);
        settings.setValue(settings_key(mode_, "minimize"), minimize_check_->isChecked());
    } else {
        settings.setValue(settings_key(mode_, "format"), static_cast<int>(options_.audio_format));
    }
}

}  // namespace mp::ui
