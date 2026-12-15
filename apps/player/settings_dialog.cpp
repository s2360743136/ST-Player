#include "settings_dialog.h"

#if defined(__APPLE__)
#include "mac_permissions_widget.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>

#include "app_info.h"
#include "default_apps.h"
#include "global_hotkey.h"
#include "history_store.h"
#include "ocr/ocr.h"
#include "ocr_service.h"
#include "translator.h"
#if defined(MP_VIDEO_SOURCES)
#include "live_sources_page.h"
#include "sources_page.h"
#include "tvbox_import.h"
#endif

namespace mp::ui {

namespace {

constexpr int kDialogWidth = 640;

// 录制时用来停止录制的全局快捷键（见 RecordingController），截图这些功能不能和它撞
QKeySequence stop_recording_hotkey() { return QKeySequence(QStringLiteral("Ctrl+Alt+R")); }

QLabel* section_title(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    QFont font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}

QLabel* hint_label(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setProperty("secondary", true);
    label->setWordWrap(true);
    // 说明里的链接（申请密钥的网址）点了用浏览器打开
    label->setTextFormat(Qt::RichText);
    label->setOpenExternalLinks(true);
    return label;
}

QFormLayout* make_form() {
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(10);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return form;
}

// 密码样式的输入框：密钥默认不显示明文，旁边的"显示"按钮按住看
QLineEdit* secret_edit(const QString& value, QWidget* parent) {
    auto* edit = new QLineEdit(value, parent);
    edit->setEchoMode(QLineEdit::Password);
    edit->setClearButtonEnabled(true);
    return edit;
}

// 一页设置的外壳：上下留白，内容靠上
QWidget* page_with(QLayout* content) {
    auto* page = new QWidget();
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(18, 16, 18, 12);
    layout->setSpacing(10);
    layout->addLayout(content);
    layout->addStretch(1);
    return page;
}

// 大模型的常用服务：选了就填好接口地址和模型名
struct LlmPreset {
    const char* name;
    const char* url;
    const char* model;
};
constexpr LlmPreset kLlmPresets[] = {
    {"智谱 GLM-4-Flash（免费）", "https://open.bigmodel.cn/api/paas/v4", "glm-4-flash"},
    {"DeepSeek", "https://api.deepseek.com", "deepseek-chat"},
    {"通义千问（阿里云百炼）", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus"},
    {"Kimi（月之暗面）", "https://api.moonshot.cn/v1", "moonshot-v1-8k"},
    {"豆包（火山方舟，模型填接入点 ID）", "https://ark.cn-beijing.volces.com/api/v3", ""},
    {"硅基流动（部分模型免费）", "https://api.siliconflow.cn/v1", "Qwen/Qwen2.5-7B-Instruct"},
    {"本地 Ollama（不需要 Key）", "http://localhost:11434/v1", "qwen2.5:7b"},
};

// 能看图的大模型（识字用）：选了就填好接口地址和模型名
constexpr LlmPreset kVisionPresets[] = {
    {"智谱 GLM-4V-Flash（免费）", "https://open.bigmodel.cn/api/paas/v4", "glm-4v-flash"},
    {"通义千问 VL（阿里云百炼）", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-vl-ocr-latest"},
    {"豆包视觉（火山方舟，模型填接入点 ID）", "https://ark.cn-beijing.volces.com/api/v3", ""},
    {"硅基流动", "https://api.siliconflow.cn/v1", "Qwen/Qwen2.5-VL-72B-Instruct"},
    {"本地 Ollama（不需要 Key）", "http://localhost:11434/v1", "qwen2.5vl:7b"},
};

// 腾讯云的常用地域：选离自己近的，延迟低一点
constexpr const char* kTencentRegions[] = {"ap-guangzhou", "ap-shanghai", "ap-beijing", "ap-chengdu",
                                           "ap-chongqing", "ap-hongkong", "ap-singapore"};

QComboBox* region_combo(const QString& value) {
    auto* combo = new QComboBox();
    combo->setEditable(true);
    for (const char* region : kTencentRegions) {
        combo->addItem(QString::fromLatin1(region));
    }
    combo->setCurrentText(value);
    return combo;
}

// "测试一下"的结果：成功是普通颜色，失败是红色
void show_test_result(QLabel* label, const QString& text, bool error) {
    label->setText(text);
    label->setProperty("error", error);
    // 动态属性变了要重新套一次样式表，颜色才会变
    label->style()->unpolish(label);
    label->style()->polish(label);
}

}  // namespace

SettingsDialog::SettingsDialog(QWidget* parent, SettingsPage page) : QDialog(parent) {
    setWindowTitle(QStringLiteral("设置"));
    setMinimumWidth(kDialogWidth);
    const AppSettings settings = AppSettings::load();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    tabs_ = new QTabWidget(this);
    tabs_->addTab(build_general(settings), QStringLiteral("常规"));
    tabs_->addTab(build_capture(settings), QStringLiteral("截图"));
    tabs_->addTab(build_hotkeys(settings), QStringLiteral("快捷键"));
    tabs_->addTab(build_ocr(settings), QStringLiteral("识字"));
    tabs_->addTab(build_translate(settings), QStringLiteral("翻译"));
#if defined(MP_VIDEO_SOURCES)
    sources_page_ = new SourcesPage(this);
    tabs_->addTab(sources_page_, QStringLiteral("视频源"));
    lives_page_ = new LiveSourcesPage(this);
    tabs_->addTab(lives_page_, QStringLiteral("直播源"));
    connect(sources_page_, &SourcesPage::tvbox_import_requested, this, &SettingsDialog::import_tvbox);
    connect(lives_page_, &LiveSourcesPage::tvbox_import_requested, this, &SettingsDialog::import_tvbox);
#endif
#if defined(__APPLE__)
    permissions_page_ = new MacPermissionsWidget(this);
    tabs_->addTab(permissions_page_, QStringLiteral("系统权限"));
#endif
    link_tencent_fields();
    // 只在录快捷键时暂停全局快捷键。以前是一打开设置就整个停掉，结果开着设置时 F1 截不了图
    // （QKeySequenceEdit 把焦点转给里面的输入框，所以要看"是它或它的子控件"；切到别的程序时 now 为空，也算出框）
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* /*old*/, QWidget* now) {
        const bool editing =
            now != nullptr && std::any_of(hotkeys_.begin(), hotkeys_.end(), [now](const QKeySequenceEdit* edit) {
                return edit != nullptr && (edit == now || edit->isAncestorOf(now));
            });
        if (editing != hotkey_editing_) {
            hotkey_editing_ = editing;
            emit hotkey_editing_changed(editing);
        }
    });
    show_page(page);
    layout->addWidget(tabs_, 1);

    error_ = new QLabel(this);
    error_->setProperty("error", true);
    error_->setWordWrap(true);
    error_->hide();
    layout->addWidget(error_);

    auto* buttons = new QDialogButtonBox(this);
    auto* ok = new QPushButton(QStringLiteral("确定"), this);
    ok->setProperty("primary", true);  // 交给按钮栏之前设好，样式表才能匹配上
    ok->setDefault(true);
    buttons->addButton(ok, QDialogButtonBox::AcceptRole);
    buttons->addButton(QStringLiteral("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &SettingsDialog::reject);
    layout->addWidget(buttons);
}

void SettingsDialog::show_page(SettingsPage page) {
    if (page == SettingsPage::Permissions && permissions_page_ != nullptr) {
        tabs_->setCurrentWidget(permissions_page_);
        return;
    }
    const int idx = static_cast<int>(page);
    if (idx >= 0 && idx < tabs_->count()) {
        tabs_->setCurrentIndex(idx);
    }
}

// ============================================================================
// 各页
// ============================================================================

QWidget* SettingsDialog::build_general(const AppSettings& settings) {
    auto* layout = new QVBoxLayout();
    layout->setSpacing(8);
#if defined(__APPLE__)
    autostart_ = new QCheckBox(QStringLiteral("登录时自动启动（仅在顶部菜单栏常驻待命，不弹出窗口与程序坞图标）"));
#else
    autostart_ = new QCheckBox(QStringLiteral("开机时自动启动（只在任务栏右下角的托盘里待命，不弹出窗口）"));
#endif
    autostart_->setChecked(autostart_enabled());
    close_to_tray_ = new QCheckBox(QStringLiteral("点窗口的关闭按钮时缩小到托盘，程序继续在后台运行（截图快捷键照常可用）"));
    close_to_tray_->setChecked(settings.close_to_tray);
    auto_update_ = new QCheckBox(QStringLiteral("自动检查更新（每天一次；有新版本时提醒，点了「立即更新」才会安装）"));
    auto_update_->setChecked(settings.auto_update);
    layout->addWidget(autostart_);
    layout->addWidget(close_to_tray_);
    layout->addWidget(auto_update_);
    auto* hint = hint_label(QStringLiteral("真正退出：菜单「文件 → 退出」(Ctrl+Q)，或右键托盘图标选「退出」"), nullptr);
    layout->addWidget(hint);

    // 默认程序：Windows 不允许程序自己设成默认，只能带用户去系统设置里点（见 default_apps.h）
    layout->addSpacing(12);
    auto* defaults = new QPushButton(QStringLiteral("设为默认的看图和播放软件…"));
    defaults->setAutoDefault(false);  // 回车始终是"确定"
    connect(defaults, &QPushButton::clicked, this, [this] {
        if (!registered_as_default_app_candidate()) {
            QMessageBox::information(
                this, QStringLiteral("设为默认"),
                QStringLiteral("要先用安装包安装，系统的「默认应用」里才会出现这个程序。\n"
                               "（直接运行编译出来的 exe 时没有在系统里登记过。）"));
            return;
        }
        if (!open_default_apps_settings()) {
            QMessageBox::warning(this, QStringLiteral("设为默认"),
                                 QStringLiteral("打不开系统设置。可以手动打开：设置 → 应用 → 默认应用 → %1").arg(kAppName));
        }
    });
    auto* defaults_row = new QHBoxLayout();
    defaults_row->addWidget(defaults);
    defaults_row->addStretch(1);
    layout->addLayout(defaults_row);
    layout->addWidget(hint_label(QStringLiteral("Windows 不允许软件自己把自己设成默认。点按钮会打开系统设置里本程序的页面，"
                                                "在那里把要用它打开的类型（jpg、png、mp4、mp3……）点选成它就行"),
                                 nullptr));
    return page_with(layout);
}

QWidget* SettingsDialog::build_capture(const AppSettings& settings) {
    auto* form = make_form();

    folder_ = new QLineEdit(settings.screenshot_folder);
    folder_->setPlaceholderText(default_screenshot_folder());
    auto* browse = new QPushButton(QStringLiteral("浏览…"));
    browse->setAutoDefault(false);  // 回车始终是"确定"
    connect(browse, &QPushButton::clicked, this, &SettingsDialog::choose_folder);
    auto* folder_row = new QHBoxLayout();
    folder_row->addWidget(folder_, 1);
    folder_row->addWidget(browse);
    form->addRow(QStringLiteral("保存到："), folder_row);
    form->addRow(QString(), hint_label(QStringLiteral("截图时按 Ctrl+Shift+S 直接存到这里、不弹对话框；录的 GIF 也放这里。"
                                                      "留空表示「图片」文件夹"),
                                       nullptr));

    magnifier_ = new QCheckBox(QStringLiteral("显示放大镜、坐标和颜色值"));
    magnifier_->setChecked(settings.show_magnifier);
    detect_windows_ = new QCheckBox(QStringLiteral("自动识别鼠标下的窗口和控件（单击即可选中）"));
    detect_windows_->setChecked(settings.detect_windows);
    detect_elements_ = new QCheckBox(QStringLiteral("也识别网页、新式应用里的按钮、段落、输入框"));
    detect_elements_->setToolTip(QStringLiteral("鼠标停稳一下后问一下目标程序，所以高亮框会晚一点点出来"));
    detect_elements_->setChecked(settings.detect_elements);
    detect_elements_->setEnabled(settings.detect_windows);
    connect(detect_windows_, &QCheckBox::toggled, detect_elements_, &QWidget::setEnabled);
    auto* options = new QVBoxLayout();
    options->setSpacing(6);
    options->addWidget(magnifier_);
    options->addWidget(detect_windows_);
    auto* nested = new QHBoxLayout();
    nested->addSpacing(22);  // 缩进一格，看得出它从属于上一项
    nested->addWidget(detect_elements_);
    options->addLayout(nested);
    form->addRow(QStringLiteral("截图时："), options);

    history_enabled_ = new QCheckBox(QStringLiteral("记录截图历史，最多保留最近"));
    history_enabled_->setChecked(settings.history_enabled);
    history_limit_ = new QSpinBox();
    history_limit_->setRange(5, 1000);
    history_limit_->setValue(settings.history_limit);
    history_limit_->setSuffix(QStringLiteral(" 张"));
    history_limit_->setEnabled(settings.history_enabled);
    connect(history_enabled_, &QCheckBox::toggled, history_limit_, &QWidget::setEnabled);
    auto* open_history = new QPushButton(QStringLiteral("打开历史文件夹"));
    open_history->setAutoDefault(false);
    connect(open_history, &QPushButton::clicked, this, [] {
        QDir().mkpath(HistoryStore::folder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(HistoryStore::folder()));
    });
    auto* history_row = new QHBoxLayout();
    history_row->addWidget(history_enabled_);
    history_row->addWidget(history_limit_);
    history_row->addStretch(1);
    history_row->addWidget(open_history);
    form->addRow(QStringLiteral("历史："), history_row);
    form->addRow(QString(), hint_label(QStringLiteral("复制、保存、贴图、识字、翻译过的截图和长截图都会存一份，"
                                                      "在「截图历史」里能再编辑（画好的标注还能改）。只存在本机"),
                                       nullptr));

    gif_fps_ = new QSpinBox();
    gif_fps_->setRange(5, 30);
    gif_fps_->setValue(settings.gif_fps);
    gif_fps_->setSuffix(QStringLiteral(" 帧/秒"));
    gif_cursor_ = new QCheckBox(QStringLiteral("录进鼠标指针"));
    gif_cursor_->setChecked(settings.gif_cursor);
    auto* gif_row = new QHBoxLayout();
    gif_row->addWidget(gif_fps_);
    gif_row->addSpacing(12);
    gif_row->addWidget(gif_cursor_);
    gif_row->addStretch(1);
    form->addRow(QStringLiteral("录制 GIF："), gif_row);
    form->addRow(QString(), hint_label(QStringLiteral("10~15 帧就够流畅；帧率越高文件越大。最长录 2 分钟"), nullptr));
    return page_with(form);
}

QWidget* SettingsDialog::build_hotkeys(const AppSettings& settings) {
    auto* form = make_form();
    for (int i = 0; i < kHotkeyActionCount; ++i) {
        const auto which = static_cast<HotkeyAction>(i);
        auto* edit = new QKeySequenceEdit(settings.hotkey(which));
        edit->setMaximumSequenceLength(1);  // 全局快捷键只能是一个组合键，按完一组就结束录入
        edit->setClearButtonEnabled(true);  // 清空 = 这个功能不用全局快捷键
        // 自带的占位提示是英文"Press shortcut"（没装 Qt 的中文翻译），换成中文
        if (auto* line = edit->findChild<QLineEdit*>()) {
            line->setPlaceholderText(QStringLiteral("未设置（点这里，按下想要的组合键）"));
        }
        hotkeys_[static_cast<std::size_t>(i)] = edit;
        form->addRow(QStringLiteral("%1：").arg(hotkey_action_name(which)), edit);
    }
    form->addRow(QString(), hint_label(QStringLiteral(
                                           "在任何程序里都能按。点输入框后直接按下想要的组合键，不用的留空。<br>"
                                           "截图识字、截图翻译：框好区域就直接出结果；录制 GIF：录制中再按一次就是停止。<br>"
                                           "老板键：临时隐藏播放器与影视窗口并暂停声音，再按一次恢复。<br>"
                                           "小屏摸鱼 / 关闭摸鱼和小窗播放窗口：即使小屏移开后全透明隐身，也能在任意程序里一键退出摸鱼或关闭小窗。<br>"
                                           "菜单和托盘里的这些功能不设快捷键也照样能用"),
                                       nullptr));
    return page_with(form);
}

QWidget* SettingsDialog::build_ocr(const AppSettings& settings) {
    const OcrSettings& o = settings.ocr;
    auto* layout = new QVBoxLayout();
    layout->setSpacing(10);

    auto* top = make_form();
    ocr_provider_ = new QComboBox();
    // 顺序和 OcrProvider 一致，下面的说明页也按这个顺序
    ocr_provider_->addItem(QStringLiteral("Windows 自带（离线、免费、不限次数）"), static_cast<int>(OcrProvider::Windows));
    ocr_provider_->addItem(QStringLiteral("腾讯云文字识别（准，带文字位置，能贴出译图）"), static_cast<int>(OcrProvider::Tencent));
    ocr_provider_->addItem(QStringLiteral("百度文字识别"), static_cast<int>(OcrProvider::Baidu));
    ocr_provider_->addItem(QStringLiteral("大模型识图（最准，能认手写；智谱 GLM-4V-Flash 免费）"),
                           static_cast<int>(OcrProvider::OpenAi));
    ocr_provider_->setCurrentIndex(std::max(0, ocr_provider_->findData(static_cast<int>(o.provider))));
    top->addRow(QStringLiteral("识字引擎："), ocr_provider_);
    layout->addLayout(top);

    auto* pages = new QStackedWidget();
    auto add_page = [pages](QFormLayout* form, const QString& hint) {
        auto* page = new QWidget();
        auto* page_layout = new QVBoxLayout(page);
        page_layout->setContentsMargins(0, 4, 0, 0);
        page_layout->setSpacing(8);
        page_layout->addLayout(form);
        page_layout->addWidget(hint_label(hint, nullptr));
        page_layout->addStretch(1);
        pages->addWidget(page);
    };

    auto* windows = make_form();
    ocr_language_ = new QComboBox();
    ocr_language_->addItem(QStringLiteral("自动（优先简体中文，中英混排也认得出）"), QString());
    for (const OcrLanguage& language : available_ocr_languages()) {
        ocr_language_->addItem(QStringLiteral("%1（%2）").arg(QString::fromStdString(language.name),
                                                          QString::fromStdString(language.tag)),
                               QString::fromStdString(language.tag));
    }
    ocr_language_->setCurrentIndex(std::max(0, ocr_language_->findData(o.windows_language)));
    windows->addRow(QStringLiteral("识别语言："), ocr_language_);
    add_page(windows, QStringLiteral("离线、不限次数，但准确率一般：小字、艺术字、手写、复杂背景容易认错。"
                                     "纯英文的截图选 English 会准一些（语言列表是系统装了的识别语言包）。<br>"
                                     "想要更准就换腾讯云或大模型识图；云端识字失败时会自动退回这里。"));

    auto* tencent = make_form();
    ocr_tencent_id_ = new QLineEdit(settings.translate.tencent_id);
    ocr_tencent_id_->setClearButtonEnabled(true);
    ocr_tencent_key_ = secret_edit(settings.translate.tencent_key, nullptr);
    ocr_tencent_region_ = region_combo(settings.translate.tencent_region);
    ocr_tencent_edition_ = new QComboBox();
    ocr_tencent_edition_->addItem(QStringLiteral("高精度版（推荐：中英文、表格、小字都准）"), true);
    ocr_tencent_edition_->addItem(QStringLiteral("通用版（能认日文、韩文等更多语种）"), false);
    ocr_tencent_edition_->setCurrentIndex(o.tencent_accurate ? 0 : 1);
    tencent->addRow(QStringLiteral("SecretId："), ocr_tencent_id_);
    tencent->addRow(QStringLiteral("SecretKey："), ocr_tencent_key_);
    tencent->addRow(QStringLiteral("地域："), ocr_tencent_region_);
    tencent->addRow(QStringLiteral("版本："), ocr_tencent_edition_);
    add_page(tencent, QStringLiteral(
                          "1. 打开 <a href=\"https://console.cloud.tencent.com/ocr/overview\">腾讯云文字识别控制台</a>，"
                          "开通服务（每月有免费调用次数，以控制台为准）；<br>"
                          "2. 密钥和翻译共用（这里改了翻译页也跟着改）：在 "
                          "<a href=\"https://console.cloud.tencent.com/cam/capi\">API 密钥管理</a> 新建。"
                          "用子账号的话要授予 QcloudOCRFullAccess（同时翻译再加 QcloudTMTFullAccess）。"));

    auto* baidu = make_form();
    ocr_baidu_api_key_ = new QLineEdit(o.baidu_api_key);
    ocr_baidu_api_key_->setClearButtonEnabled(true);
    ocr_baidu_secret_key_ = secret_edit(o.baidu_secret_key, nullptr);
    ocr_baidu_edition_ = new QComboBox();
    ocr_baidu_edition_->addItem(QStringLiteral("高精度含位置版（推荐）"), true);
    ocr_baidu_edition_->addItem(QStringLiteral("标准含位置版"), false);
    ocr_baidu_edition_->setCurrentIndex(o.baidu_accurate ? 0 : 1);
    baidu->addRow(QStringLiteral("API Key："), ocr_baidu_api_key_);
    baidu->addRow(QStringLiteral("Secret Key："), ocr_baidu_secret_key_);
    baidu->addRow(QStringLiteral("版本："), ocr_baidu_edition_);
    add_page(baidu, QStringLiteral(
                        "在 <a href=\"https://console.bce.baidu.com/ai/#/ai/ocr/overview/index\">百度智能云 → 文字识别</a> "
                        "里领取免费资源、创建应用，把应用的 API Key、Secret Key 填到这里。<br>"
                        "注意：这和百度翻译开放平台的 APP ID、密钥不是一回事，要分别申请。"));

    auto* llm = make_form();
    ocr_llm_preset_ = new QComboBox();
    ocr_llm_preset_->addItem(QStringLiteral("自定义"));
    for (const LlmPreset& preset : kVisionPresets) {
        ocr_llm_preset_->addItem(QString::fromUtf8(preset.name));
    }
    ocr_llm_url_ = new QLineEdit(o.llm_url);
    ocr_llm_url_->setPlaceholderText(QStringLiteral("如 https://open.bigmodel.cn/api/paas/v4"));
    ocr_llm_key_ = secret_edit(o.llm_key, nullptr);
    ocr_llm_model_ = new QLineEdit(o.llm_model);
    for (std::size_t i = 0; i < std::size(kVisionPresets); ++i) {
        if (o.llm_url.trimmed() == QLatin1String(kVisionPresets[i].url)) {
            ocr_llm_preset_->setCurrentIndex(static_cast<int>(i) + 1);
        }
    }
    connect(ocr_llm_preset_, &QComboBox::activated, this, [this](int index) {
        if (index <= 0) {
            return;
        }
        const LlmPreset& preset = kVisionPresets[static_cast<std::size_t>(index - 1)];
        ocr_llm_url_->setText(QString::fromLatin1(preset.url));
        ocr_llm_model_->setText(QString::fromLatin1(preset.model));
        ocr_llm_model_->setFocus();
    });
    llm->addRow(QStringLiteral("常用服务："), ocr_llm_preset_);
    llm->addRow(QStringLiteral("接口地址："), ocr_llm_url_);
    llm->addRow(QStringLiteral("API Key："), ocr_llm_key_);
    llm->addRow(QStringLiteral("模型："), ocr_llm_model_);
    add_page(llm, QStringLiteral(
                      "要选能看图的模型。大模型识图最准，能认手写、表格和复杂排版；但不给文字位置，"
                      "截图翻译时不能「贴出译图」，识别也慢一些（几秒到十几秒）。<br>"
                      "智谱 GLM-4V-Flash 免费：在 <a href=\"https://open.bigmodel.cn/usercenter/apikeys\">智谱开放平台</a> "
                      "建一个 API Key 就能用。"));

    pages->setCurrentIndex(ocr_provider_->currentIndex());
    connect(ocr_provider_, &QComboBox::currentIndexChanged, pages, &QStackedWidget::setCurrentIndex);
    layout->addWidget(pages);

    auto* test_row = new QHBoxLayout();
    ocr_test_button_ = new QPushButton(QStringLiteral("测试一下"));
    ocr_test_button_->setAutoDefault(false);
    ocr_test_button_->setToolTip(QStringLiteral("用上面的设置认一张写着字的小图，看看能不能用"));
    connect(ocr_test_button_, &QPushButton::clicked, this, &SettingsDialog::test_ocr);
    ocr_test_result_ = new QLabel();
    ocr_test_result_->setWordWrap(true);
    ocr_test_result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    test_row->addWidget(ocr_test_button_, 0, Qt::AlignTop);
    test_row->addWidget(ocr_test_result_, 1);
    layout->addLayout(test_row);
    layout->addWidget(hint_label(QStringLiteral("选了云端识字，截图会上传给对应的服务；密钥加密保存在本机，"
                                                "只有当前这个 Windows 用户能解开。"),
                                 nullptr));
    return page_with(layout);
}

QWidget* SettingsDialog::build_translate(const AppSettings& settings) {
    const TranslateSettings& t = settings.translate;
    auto* layout = new QVBoxLayout();
    layout->setSpacing(10);

    auto* top = make_form();
    provider_ = new QComboBox();
    // 顺序和 TranslateProvider 一致，下面的说明页也按这个顺序
    provider_->addItem(QStringLiteral("未设置"), static_cast<int>(TranslateProvider::None));
    // 腾讯云 2026-09-03 公告：10 月起停发免费资源包、QPS 逐月缩减，2027-10-01 起文本翻译接口停用，不再推荐
    provider_->addItem(QStringLiteral("腾讯云机器翻译（已停发免费额度，2027 年 10 月停用）"),
                       static_cast<int>(TranslateProvider::Tencent));
    provider_->addItem(QStringLiteral("百度翻译（推荐：个人认证后每月 100 万字符免费）"), static_cast<int>(TranslateProvider::Baidu));
    provider_->addItem(QStringLiteral("微软翻译（每月 200 万字符免费，注册要国际信用卡）"),
                       static_cast<int>(TranslateProvider::Microsoft));
    provider_->addItem(QStringLiteral("DeepL（每月 50 万字符免费，注册要国际信用卡）"), static_cast<int>(TranslateProvider::DeepL));
    provider_->addItem(QStringLiteral("大模型（推荐：智谱 GLM-4-Flash 免费，还有 DeepSeek、通义、Kimi、Ollama…）"),
                       static_cast<int>(TranslateProvider::OpenAi));
    provider_->setCurrentIndex(std::max(0, provider_->findData(static_cast<int>(t.provider))));
    top->addRow(QStringLiteral("翻译服务："), provider_);
    target_ = new QComboBox();
    for (const TranslateLanguage& language : translate_languages()) {
        target_->addItem(QString::fromUtf8(language.name), QString::fromLatin1(language.code));
    }
    target_->setCurrentIndex(std::max(0, target_->findData(t.target)));
    top->addRow(QStringLiteral("默认译成："), target_);
    pin_in_place_ = new QCheckBox(QStringLiteral("截图翻译时直接把译文盖在原图上（不弹翻译窗口）"));
    pin_in_place_->setChecked(t.pin_in_place);
    pin_in_place_->setToolTip(QStringLiteral("译文贴在截图原来的位置，哪句对哪句一目了然；关掉贴图就是原文。\n"
                                             "识字引擎选了大模型识图时没有文字位置，还是弹窗口"));
    top->addRow(QString(), pin_in_place_);
    layout->addLayout(top);

    provider_pages_ = new QStackedWidget();
    auto add_page = [this](QFormLayout* form, const QString& hint) {
        auto* page = new QWidget();
        auto* page_layout = new QVBoxLayout(page);
        page_layout->setContentsMargins(0, 4, 0, 0);
        page_layout->setSpacing(8);
        if (form != nullptr) {
            page_layout->addLayout(form);
        }
        page_layout->addWidget(hint_label(hint, nullptr));
        page_layout->addStretch(1);
        provider_pages_->addWidget(page);
    };

    add_page(nullptr, QStringLiteral(
                          "截图翻译要先选一个翻译服务、填上密钥（申请都是免费的）。推荐两个：<br>"
                          "· 百度翻译：传统机器翻译，快；标准版每月 5 万字符免费，个人认证后高级版每月 100 万；<br>"
                          "· 智谱 GLM-4-Flash（选「大模型」）：免费，译得更通顺；同一个 API Key 在「识字」页还能用免费的 GLM-4V-Flash 识图。<br>"
                          "腾讯云机器翻译 2026 年 10 月起不再发放免费额度、2027 年 10 月停用，不建议新接入。"));

    auto* tencent = make_form();
    tencent_id_ = new QLineEdit(t.tencent_id);
    tencent_id_->setClearButtonEnabled(true);
    tencent_key_ = secret_edit(t.tencent_key, nullptr);
    tencent_region_ = region_combo(t.tencent_region);
    tencent->addRow(QStringLiteral("SecretId："), tencent_id_);
    tencent->addRow(QStringLiteral("SecretKey："), tencent_key_);
    tencent->addRow(QStringLiteral("地域："), tencent_region_);
    add_page(tencent, QStringLiteral(
                          "注意：腾讯云 2026-09-03 公告，机器翻译 2026 年 10 月起停发免费资源包、调用频率逐月下调，"
                          "2027 年 10 月 1 日起停用。已经领了免费资源包的可以用到它过期，新接入建议选百度或智谱。<br>"
                          "密钥在 <a href=\"https://console.cloud.tencent.com/cam/capi\">API 密钥管理</a> 里建，"
                          "子账号要授予 QcloudTMTFullAccess。"));

    auto* baidu = make_form();
    baidu_app_id_ = new QLineEdit(t.baidu_app_id);
    baidu_app_id_->setClearButtonEnabled(true);
    baidu_key_ = secret_edit(t.baidu_key, nullptr);
    baidu->addRow(QStringLiteral("APP ID："), baidu_app_id_);
    baidu->addRow(QStringLiteral("密钥："), baidu_key_);
    add_page(baidu, QStringLiteral(
                        "在 <a href=\"https://fanyi-api.baidu.com/manage/developer\">百度翻译开放平台 → 开发者信息</a> "
                        "里能看到 APP ID 和密钥（要先开通「通用文本翻译」）。<br>"
                        "标准版每秒只能翻译一次、每月 5 万字符免费；完成个人认证升级高级版后每月 100 万字符免费"
                        "（企业认证的尊享版 200 万）。开发者信息里的「服务器 IP」留空，否则换了网络就会被拒。"));

    auto* microsoft = make_form();
    microsoft_key_ = secret_edit(t.microsoft_key, nullptr);
    microsoft_region_ = new QLineEdit(t.microsoft_region);
    microsoft_region_->setPlaceholderText(QStringLiteral("如 eastasia；全局资源留空"));
    microsoft->addRow(QStringLiteral("密钥："), microsoft_key_);
    microsoft->addRow(QStringLiteral("区域："), microsoft_region_);
    add_page(microsoft, QStringLiteral(
                            "在 <a href=\"https://portal.azure.com\">Azure 门户</a> 创建「翻译器」资源，定价层选 F0（免费，每月 200 万字符），"
                            "然后在「密钥和终结点」里复制密钥和「位置/区域」。"));

    auto* deepl = make_form();
    deepl_key_ = secret_edit(t.deepl_key, nullptr);
    deepl->addRow(QStringLiteral("Authentication Key："), deepl_key_);
    add_page(deepl, QStringLiteral(
                        "注册 <a href=\"https://www.deepl.com/pro-api\">DeepL API Free</a>（要绑定信用卡验证身份，不扣费），"
                        "每月 50 万字符。免费版的密钥以 :fx 结尾。"));

    auto* llm = make_form();
    llm_preset_ = new QComboBox();
    llm_preset_->addItem(QStringLiteral("自定义"));
    for (const LlmPreset& preset : kLlmPresets) {
        llm_preset_->addItem(QString::fromUtf8(preset.name));
    }
    llm_url_ = new QLineEdit(t.llm_url);
    llm_url_->setPlaceholderText(QStringLiteral("如 https://api.deepseek.com"));
    llm_key_ = secret_edit(t.llm_key, nullptr);
    llm_model_ = new QLineEdit(t.llm_model);
    // 地址和某个常用服务对得上就显示它的名字，否则是"自定义"
    for (std::size_t i = 0; i < std::size(kLlmPresets); ++i) {
        if (t.llm_url.trimmed() == QLatin1String(kLlmPresets[i].url)) {
            llm_preset_->setCurrentIndex(static_cast<int>(i) + 1);
        }
    }
    connect(llm_preset_, &QComboBox::activated, this, [this](int index) {
        if (index <= 0) {
            return;
        }
        const LlmPreset& preset = kLlmPresets[static_cast<std::size_t>(index - 1)];
        llm_url_->setText(QString::fromLatin1(preset.url));
        llm_model_->setText(QString::fromLatin1(preset.model));
        llm_model_->setFocus();
    });
    llm->addRow(QStringLiteral("常用服务："), llm_preset_);
    llm->addRow(QStringLiteral("接口地址："), llm_url_);
    llm->addRow(QStringLiteral("API Key："), llm_key_);
    llm->addRow(QStringLiteral("模型："), llm_model_);
    add_page(llm, QStringLiteral(
                      "任何兼容 OpenAI 接口的服务都能用：填接口地址、API Key 和模型名。大模型译得更通顺，适合长段落；"
                      "按用量计费的服务要留意费用。用本地 Ollama 时 Key 留空。"));

    provider_pages_->setCurrentIndex(provider_->currentIndex());
    connect(provider_, &QComboBox::currentIndexChanged, provider_pages_, &QStackedWidget::setCurrentIndex);
    layout->addWidget(provider_pages_);

    auto* test_row = new QHBoxLayout();
    test_button_ = new QPushButton(QStringLiteral("测试一下"));
    test_button_->setAutoDefault(false);
    test_button_->setToolTip(QStringLiteral("用上面填的设置翻译一句话，看看密钥对不对"));
    connect(test_button_, &QPushButton::clicked, this, &SettingsDialog::test_translation);
    test_result_ = new QLabel();
    test_result_->setWordWrap(true);
    test_result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    test_row->addWidget(test_button_, 0, Qt::AlignTop);
    test_row->addWidget(test_result_, 1);
    layout->addLayout(test_row);
    layout->addWidget(hint_label(QStringLiteral("截图里识别出的文字会发给选中的翻译服务。密钥加密保存在本机，"
                                                "只有当前这个 Windows 用户能解开。"),
                                 nullptr));
    return page_with(layout);
}

// ============================================================================
// 操作
// ============================================================================

void SettingsDialog::choose_folder() {
    const QString current = folder_->text().trimmed();
    const QString folder = QFileDialog::getExistingDirectory(this, QStringLiteral("选择截图保存位置"),
                                                             current.isEmpty() ? default_screenshot_folder() : current);
    if (!folder.isEmpty()) {
        folder_->setText(QDir::toNativeSeparators(folder));
    }
}

TranslateSettings SettingsDialog::translate_settings() const {
    TranslateSettings t;
    t.provider = static_cast<TranslateProvider>(provider_->currentData().toInt());
    t.target = target_->currentData().toString();
    t.tencent_id = tencent_id_->text().trimmed();
    t.tencent_key = tencent_key_->text().trimmed();
    t.tencent_region = tencent_region_->currentText().trimmed();
    t.baidu_app_id = baidu_app_id_->text().trimmed();
    t.baidu_key = baidu_key_->text().trimmed();
    t.microsoft_key = microsoft_key_->text().trimmed();
    t.microsoft_region = microsoft_region_->text().trimmed();
    t.deepl_key = deepl_key_->text().trimmed();
    t.llm_url = llm_url_->text().trimmed();
    t.llm_key = llm_key_->text().trimmed();
    t.llm_model = llm_model_->text().trimmed();
    t.pin_in_place = pin_in_place_->isChecked();
    return t;
}

OcrSettings SettingsDialog::ocr_settings() const {
    OcrSettings o;
    o.provider = static_cast<OcrProvider>(ocr_provider_->currentData().toInt());
    o.windows_language = ocr_language_->currentData().toString();
    o.tencent_accurate = ocr_tencent_edition_->currentData().toBool();
    o.baidu_api_key = ocr_baidu_api_key_->text().trimmed();
    o.baidu_secret_key = ocr_baidu_secret_key_->text().trimmed();
    o.baidu_accurate = ocr_baidu_edition_->currentData().toBool();
    o.llm_url = ocr_llm_url_->text().trimmed();
    o.llm_key = ocr_llm_key_->text().trimmed();
    o.llm_model = ocr_llm_model_->text().trimmed();
    return o;
}

void SettingsDialog::link_tencent_fields() {
    // 两页的腾讯云输入框互相同步：内容不同时才写，免得两边来回触发
    auto link_edits = [this](QLineEdit* a, QLineEdit* b) {
        connect(a, &QLineEdit::textChanged, this, [b](const QString& text) {
            if (b->text() != text) {
                b->setText(text);
            }
        });
        connect(b, &QLineEdit::textChanged, this, [a](const QString& text) {
            if (a->text() != text) {
                a->setText(text);
            }
        });
    };
    link_edits(ocr_tencent_id_, tencent_id_);
    link_edits(ocr_tencent_key_, tencent_key_);
    connect(ocr_tencent_region_, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        if (tencent_region_->currentText() != text) {
            tencent_region_->setCurrentText(text);
        }
    });
    connect(tencent_region_, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        if (ocr_tencent_region_->currentText() != text) {
            ocr_tencent_region_->setCurrentText(text);
        }
    });
}

void SettingsDialog::test_ocr() {
    AppSettings settings = AppSettings::load();
    settings.translate = translate_settings();  // 腾讯云的密钥在这里
    settings.ocr = ocr_settings();
    const bool cloud = settings.ocr.provider != OcrProvider::Windows;
    if (settings.ocr.provider == OcrProvider::Tencent &&
        (settings.translate.tencent_id.isEmpty() || settings.translate.tencent_key.isEmpty())) {
        show_test_result(ocr_test_result_, QStringLiteral("SecretId、SecretKey 还没填全"), true);
        return;
    }
    if (settings.ocr.provider == OcrProvider::Baidu &&
        (settings.ocr.baidu_api_key.isEmpty() || settings.ocr.baidu_secret_key.isEmpty())) {
        show_test_result(ocr_test_result_, QStringLiteral("API Key、Secret Key 还没填全"), true);
        return;
    }
    if (settings.ocr.provider == OcrProvider::OpenAi &&
        (settings.ocr.llm_url.isEmpty() || settings.ocr.llm_model.isEmpty())) {
        show_test_result(ocr_test_result_, QStringLiteral("接口地址、模型还没填"), true);
        return;
    }
    // 一张写着中英文的小图：认出来和写的一样就说明能用
    static const QString kSample = QStringLiteral("识字测试 OCR Test 2026");
    QImage sample(560, 96, QImage::Format_RGB32);
    sample.fill(Qt::white);
    {
        QPainter painter(&sample);
        painter.setRenderHint(QPainter::TextAntialiasing);
        QFont font = QApplication::font();
        font.setPixelSize(30);
        painter.setFont(font);
        painter.setPen(QColor(20, 20, 20));
        painter.drawText(sample.rect(), Qt::AlignCenter, kSample);
    }
    if (ocr_tester_ == nullptr) {
        ocr_tester_ = new OcrService(this);
    }
    ocr_test_button_->setEnabled(false);
    show_test_result(ocr_test_result_,
                     cloud ? QStringLiteral("正在连接%1…").arg(ocr_provider_name(settings.ocr.provider))
                           : QStringLiteral("正在识别…"),
                     false);
    // 测试时云端失败直接报错，不退回本地识别：要看的就是云端能不能用
    ocr_tester_->recognize(sample, settings, false, this, [this](const OcrService::Result& result) {
        ocr_test_button_->setEnabled(true);
        if (!result) {
            show_test_result(ocr_test_result_, result.error(), true);
            return;
        }
        const QString text = lines_text(result->lines).simplified();
        show_test_result(ocr_test_result_,
                         text.isEmpty() ? QStringLiteral("连上了，但没认出字（%1）").arg(result->engine)
                                        : QStringLiteral("成功（%1）：%2").arg(result->engine, text),
                         text.isEmpty());
    });
}

void SettingsDialog::test_translation() {
    const TranslateSettings settings = translate_settings();
    auto show_result = [this](const QString& text, bool error) {
        test_result_->setText(text);
        test_result_->setProperty("error", error);
        // 动态属性变了要重新套一次样式表，颜色才会变
        test_result_->style()->unpolish(test_result_);
        test_result_->style()->polish(test_result_);
    };
    if (!settings.ready()) {
        show_result(settings.provider == TranslateProvider::None ? QStringLiteral("先选一个翻译服务")
                                                                 : QStringLiteral("密钥还没填全"),
                    true);
        return;
    }
    if (tester_ == nullptr) {
        tester_ = new Translator(this);
        connect(tester_, &Translator::finished, this, [this, show_result](const QStringList& translations) {
            test_button_->setEnabled(true);
            show_result(QStringLiteral("成功：%1").arg(translations.value(0)), false);
        });
        connect(tester_, &Translator::failed, this, [this, show_result](const QString& message) {
            test_button_->setEnabled(true);
            show_result(message, true);
        });
    }
    test_button_->setEnabled(false);
    show_result(QStringLiteral("正在连接%1…").arg(provider_name(settings.provider)), false);
    tester_->translate(settings, {QStringLiteral("Screenshot translation works.")}, QStringLiteral("zh"));
}

QString SettingsDialog::check_hotkey(const QKeySequence& sequence, const QString& name) const {
    if (sequence.isEmpty()) {
        return {};  // 不用全局快捷键也可以，菜单和托盘里照样能用
    }
    unsigned modifiers = 0;
    unsigned virtual_key = 0;
    if (!to_native_hotkey(sequence, modifiers, virtual_key)) {
        return QStringLiteral("%1快捷键 %2 不支持，请换一个").arg(name, hotkey_text(sequence));
    }
    // 单独一个字母、数字（或只加 Shift）会让所有程序里都打不出这个字；F1~F24、PrtSc 这类功能键没关系
    const QKeyCombination combination = sequence[0];
    const int key = combination.key();
    const bool function_key = (key >= Qt::Key_F1 && key <= Qt::Key_F24) || key == Qt::Key_Print ||
                              key == Qt::Key_Pause || key == Qt::Key_ScrollLock || key == Qt::Key_Insert;
    const Qt::KeyboardModifiers typing_modifiers = combination.keyboardModifiers() & ~Qt::KeypadModifier;
    if (!function_key && (typing_modifiers == Qt::NoModifier || typing_modifiers == Qt::ShiftModifier)) {
        return QStringLiteral("%1快捷键不能是 %2：在别的程序里就打不出这个字了，请加上 Ctrl 或 Alt")
            .arg(name, hotkey_text(sequence));
    }
    if (sequence.matches(stop_recording_hotkey()) == QKeySequence::ExactMatch) {
        return QStringLiteral("%1快捷键 %2 已经用作「停止录制」，请换一个").arg(name, hotkey_text(sequence));
    }
    return {};
}

void SettingsDialog::show_error(const QString& text, SettingsPage page) {
    error_->setText(text);
    error_->show();
    tabs_->setCurrentIndex(static_cast<int>(page));
}

void SettingsDialog::accept() {
    // ---- 快捷键：各自可用，而且互不重复 ----
    for (int i = 0; i < kHotkeyActionCount; ++i) {
        const auto which = static_cast<HotkeyAction>(i);
        const QKeySequence sequence = hotkeys_[static_cast<std::size_t>(i)]->keySequence();
        if (const QString problem = check_hotkey(sequence, hotkey_action_name(which)); !problem.isEmpty()) {
            show_error(problem, SettingsPage::Hotkeys);
            return;
        }
        for (int j = 0; j < i && !sequence.isEmpty(); ++j) {
            if (hotkeys_[static_cast<std::size_t>(j)]->keySequence() == sequence) {
                show_error(QStringLiteral("「%1」和「%2」用了同一个快捷键 %3")
                               .arg(hotkey_action_name(static_cast<HotkeyAction>(j)), hotkey_action_name(which),
                                    hotkey_text(sequence)),
                           SettingsPage::Hotkeys);
                return;
            }
        }
    }
    const QString folder = folder_->text().trimmed();
    if (!folder.isEmpty() && !QDir().mkpath(folder)) {
        show_error(QStringLiteral("保存位置无效，或者没有权限在那里创建文件夹"), SettingsPage::Capture);
        return;
    }
    if (autostart_->isChecked() != autostart_enabled() && !set_autostart(autostart_->isChecked())) {
        show_error(QStringLiteral("无法修改开机启动设置（可能被安全软件拦截了）"), SettingsPage::General);
        return;
    }

    AppSettings settings = AppSettings::load();
    settings.close_to_tray = close_to_tray_->isChecked();
    settings.auto_update = auto_update_->isChecked();
    for (int i = 0; i < kHotkeyActionCount; ++i) {
        settings.set_hotkey(static_cast<HotkeyAction>(i), hotkeys_[static_cast<std::size_t>(i)]->keySequence());
    }
    settings.screenshot_folder = folder.isEmpty() ? QString() : QDir::toNativeSeparators(folder);
    settings.show_magnifier = magnifier_->isChecked();
    settings.detect_windows = detect_windows_->isChecked();
    settings.detect_elements = detect_elements_->isChecked();
    settings.history_enabled = history_enabled_->isChecked();
    settings.history_limit = history_limit_->value();
    settings.gif_fps = gif_fps_->value();
    settings.gif_cursor = gif_cursor_->isChecked();
    settings.translate = translate_settings();
    settings.ocr = ocr_settings();
    settings.save();
#if defined(MP_VIDEO_SOURCES)
    save_video_sources(sources_page_->sources());
    save_live_sources(lives_page_->sources());
#endif
    QDialog::accept();
}

void SettingsDialog::import_tvbox() {
#if defined(MP_VIDEO_SOURCES)
    const std::optional<TvboxImport> imported = run_tvbox_import_dialog(this);
    if (!imported) {
        return;
    }
    const auto [sources_added, sources_skipped] = sources_page_->add_imported(imported->sources);
    const auto [lives_added, lives_skipped] = lives_page_->add_imported(imported->lives);
    QStringList lines;
    lines << (imported->bili_sites > 0
                  ? QStringLiteral("视频源：加了 %1 个（苹果CMS 接口的站点；B 站的 %2 个站点认成了 B 站视频源，各带各的分类）")
                        .arg(sources_added)
                        .arg(imported->bili_sites)
                  : QStringLiteral("视频源：加了 %1 个（苹果CMS 接口的站点）").arg(sources_added));
    lines << QStringLiteral("直播源：加了 %1 个").arg(lives_added);
    if (sources_skipped + lives_skipped > 0) {
        lines << QStringLiteral("%1 个地址已经有了，跳过").arg(sources_skipped + lives_skipped);
    }
    if (imported->plugin_sites + imported->plugin_lives > 0) {
        lines << QStringLiteral("%1 个是插件型的（要在 TVBox 里运行的程序），ST-Player 用不了")
                     .arg(imported->plugin_sites + imported->plugin_lives);
    }
    lines << QString() << QStringLiteral("新加的正在挨个测试，结果看各页的「状态」一列。点「确定」保存后生效。");
    // 加得多的那一页切到前面
    show_page(lives_added > sources_added ? SettingsPage::LiveSources : SettingsPage::VideoSources);
    QMessageBox::information(this, QStringLiteral("从 TVBox 配置导入"), lines.join(QLatin1Char('\n')));
#endif
}

}  // namespace mp::ui
