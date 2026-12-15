#pragma once

#include <QDialog>

#include <array>

#include "app_settings.h"

class QCheckBox;
class QComboBox;
class QKeySequence;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTabWidget;

namespace mp::ui {

class LiveSourcesPage;
class OcrService;
class SourcesPage;
class Translator;

// 设置对话框的几页（顺序就是标签页的顺序）。视频源、直播源两页只在编译时打开了 MP_ENABLE_VIDEO_SOURCES 才有；
// Permissions 页仅在 macOS 下展示（系统权限实时检测与快捷引导）
enum class SettingsPage { General, Capture, Hotkeys, Ocr, Translate, VideoSources, LiveSources, Permissions };

// 设置对话框：
//   常规：开机自动启动、点关闭按钮时缩到托盘还是退出
//   截图：保存位置、放大镜、自动识别窗口和网页控件、截图历史、GIF 帧率
//   快捷键：截图、截全屏、截窗口、识字、翻译、长截图、录 GIF、贴图、历史，各自的全局快捷键
//   识字：Windows 自带（可选识别语言）、腾讯云、百度、大模型识图，可以当场测试
//   翻译：翻译服务（腾讯云、百度、微软、DeepL、大模型）、密钥、默认目标语言，可以当场测试
//   视频源：用户自己的苹果CMS 接口地址（程序里不带任何地址），可以当场测试连接
//   直播源：直播列表（m3u / txt）的地址，可以当场测试有几个频道；两页都能从 TVBox 配置导入（站点、直播各进各的页）
// 腾讯云的 SecretId、SecretKey、地域在识字页和翻译页各显示一份，两边自动同步（同一个账号的密钥）
// 点"确定"时校验并保存；快捷键由调用方在对话框关闭后重新注册（被占用时提示用户）
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(QWidget* parent = nullptr, SettingsPage page = SettingsPage::General);

    // 校验通过才保存并关闭，否则在下方显示原因
    void accept() override;
    // 切到某一页（窗口已经开着、又从别处点了"设置"时用）
    void show_page(SettingsPage page);

signals:
    // 焦点进、出快捷键输入框。进框时调用方要暂停全局快捷键（否则按 F1 会直接截图，录不进框里），
    // 出框就恢复——开着设置照样能 F1 截图
    void hotkey_editing_changed(bool editing);

private:
    QWidget* build_general(const AppSettings& settings);
    QWidget* build_capture(const AppSettings& settings);
    QWidget* build_hotkeys(const AppSettings& settings);
    QWidget* build_ocr(const AppSettings& settings);
    QWidget* build_translate(const AppSettings& settings);
    // 识字页、翻译页的腾讯云输入框互相同步（要在两页都建好之后调用）
    void link_tencent_fields();
    void choose_folder();
    void test_translation();
    void test_ocr();
    void show_error(const QString& text, SettingsPage page);
    // 快捷键是否可用，不可用时返回原因（name 如"截图"）
    [[nodiscard]] QString check_hotkey(const QKeySequence& sequence, const QString& name) const;
    // 翻译页上当前填的内容
    [[nodiscard]] TranslateSettings translate_settings() const;
    // 识字页上当前填的内容
    [[nodiscard]] OcrSettings ocr_settings() const;
    // 「从 TVBox 导入」（视频源页、直播源页都有这个按钮）：取配置，苹果CMS 站点加进视频源页、直播列表加进直播源页，
    // 弹框说加了多少、跳过多少（点"确定"才保存）
    void import_tvbox();

    QTabWidget* tabs_ = nullptr;
    QLabel* error_ = nullptr;
    SourcesPage* sources_page_ = nullptr;       // 视频源页（没编进来时为空）
    LiveSourcesPage* lives_page_ = nullptr;     // 直播源页（同上）
    QWidget* permissions_page_ = nullptr;       // macOS 系统权限检测页（Windows 下为空）

    QCheckBox* autostart_ = nullptr;
    QCheckBox* close_to_tray_ = nullptr;
    QCheckBox* auto_update_ = nullptr;  // 自动检查更新

    QLineEdit* folder_ = nullptr;
    QCheckBox* magnifier_ = nullptr;
    QCheckBox* detect_windows_ = nullptr;
    QCheckBox* detect_elements_ = nullptr;
    QCheckBox* history_enabled_ = nullptr;
    QSpinBox* history_limit_ = nullptr;
    QSpinBox* gif_fps_ = nullptr;
    QCheckBox* gif_cursor_ = nullptr;

    std::array<QKeySequenceEdit*, kHotkeyActionCount> hotkeys_{};
    bool hotkey_editing_ = false;  // 焦点现在在某个快捷键输入框里（只在变化时发 hotkey_editing_changed）

    QComboBox* ocr_provider_ = nullptr;
    QComboBox* ocr_language_ = nullptr;      // Windows 自带识别的语言
    QLineEdit* ocr_tencent_id_ = nullptr;    // 和翻译页的腾讯云输入框同步
    QLineEdit* ocr_tencent_key_ = nullptr;
    QComboBox* ocr_tencent_region_ = nullptr;
    QComboBox* ocr_tencent_edition_ = nullptr;  // 高精度版 / 通用版
    QLineEdit* ocr_baidu_api_key_ = nullptr;
    QLineEdit* ocr_baidu_secret_key_ = nullptr;
    QComboBox* ocr_baidu_edition_ = nullptr;    // 高精度含位置版 / 标准含位置版
    QComboBox* ocr_llm_preset_ = nullptr;
    QLineEdit* ocr_llm_url_ = nullptr;
    QLineEdit* ocr_llm_key_ = nullptr;
    QLineEdit* ocr_llm_model_ = nullptr;
    QPushButton* ocr_test_button_ = nullptr;
    QLabel* ocr_test_result_ = nullptr;
    OcrService* ocr_tester_ = nullptr;

    QComboBox* provider_ = nullptr;
    QStackedWidget* provider_pages_ = nullptr;
    QComboBox* target_ = nullptr;
    QCheckBox* pin_in_place_ = nullptr;  // 截图翻译直接盖在原图上
    QLineEdit* tencent_id_ = nullptr;
    QLineEdit* tencent_key_ = nullptr;
    QComboBox* tencent_region_ = nullptr;
    QLineEdit* baidu_app_id_ = nullptr;
    QLineEdit* baidu_key_ = nullptr;
    QLineEdit* microsoft_key_ = nullptr;
    QLineEdit* microsoft_region_ = nullptr;
    QLineEdit* deepl_key_ = nullptr;
    QComboBox* llm_preset_ = nullptr;
    QLineEdit* llm_url_ = nullptr;
    QLineEdit* llm_key_ = nullptr;
    QLineEdit* llm_model_ = nullptr;
    QPushButton* test_button_ = nullptr;
    QLabel* test_result_ = nullptr;
    Translator* tester_ = nullptr;
};

}  // namespace mp::ui
