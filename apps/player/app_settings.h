#pragma once

#include <QKeySequence>
#include <QString>

class QSettings;

#include <array>

namespace mp::ui {

// 加密保存密钥、登录令牌这类东西（Windows 的 DPAPI）：设置里存的是密文，只有当前 Windows 用户能解开，
// 设置被拷到别的电脑、别的用户身上都解不开。plain 为空时删除这一项；读不出来（被改过、换了用户）返回空
[[nodiscard]] QString read_protected(const QSettings& settings, const QString& key);
void write_protected(QSettings& settings, const QString& key, const QString& plain);
// 同上，但返回原始的 UTF-8 字节：读密钥这类东西时用，调用方用完自己清零（QString 没法在原地清零）
[[nodiscard]] QByteArray read_protected_bytes(const QSettings& settings, const QString& key);

// 可以设全局快捷键的功能（顺序就是设置对话框里的显示顺序）
enum class HotkeyAction {
    Capture,        // 截图
    CaptureScreen,  // 截取整个屏幕（鼠标所在的那块），直接进入标注
    CaptureWindow,  // 截取当前窗口，直接进入标注
    Ocr,            // 截图识字：框选后直接识别文字
    Translate,      // 截图翻译：框选后识别并翻译
    LongCapture,    // 长截图（滚动截图）
    RecordGif,      // 录制 GIF；录制中再按一次停止
    Pin,            // 贴图：把剪贴板里的图片或文字贴到屏幕上
    History,        // 截图历史
    BossKey,        // 老板键：一键隐藏播放器并暂停声音，再按恢复
    MiniMode,       // 小屏摸鱼：任意程序里切换进入或退出摸鱼模式
    ClosePlayer,    // 关闭摸鱼和小窗播放窗口：退出摸鱼、停止播放并关闭/收起播放窗口
};
inline constexpr int kHotkeyActionCount = 12;

// 菜单、设置对话框里显示的名字，如"截图翻译"
[[nodiscard]] QString hotkey_action_name(HotkeyAction action);

// 翻译服务
enum class TranslateProvider {
    None,       // 还没设置
    Tencent,    // 腾讯云机器翻译：2026-10 起停发免费资源包、调用频率逐月下调，2027-10-01 起停用（官方公告）
    Baidu,      // 百度翻译开放平台：标准版每月 5 万字符免费，个人认证后高级版 100 万
    Microsoft,  // 微软 Azure 翻译：免费层每月 200 万字符
    DeepL,      // DeepL API Free：每月 50 万字符
    OpenAi,     // 大模型（OpenAI 兼容接口）：DeepSeek、通义千问、智谱、Kimi、豆包、硅基流动、本地 Ollama 等
};

// 翻译设置。密钥类的字段在设置里加密保存（Windows 的 DPAPI，只有当前 Windows 用户能解开），
// 内存里是明文，只在发请求时用
struct TranslateSettings {
    TranslateProvider provider = TranslateProvider::None;
    // 目标语言的内部代码："auto"（中文译成英文、其它译成中文）、"zh"、"zh-TW"、"en"、"ja"、"ko"、"fr"、"de"、"es"、"ru"
    QString target = QStringLiteral("auto");

    QString tencent_id;                                // SecretId
    QString tencent_key;                               // SecretKey（加密保存）
    QString tencent_region = QStringLiteral("ap-guangzhou");
    QString baidu_app_id;                              // APP ID
    QString baidu_key;                                 // 密钥（加密保存）
    QString microsoft_key;                             // 密钥（加密保存）
    QString microsoft_region;                          // 资源所在区域，如 eastasia；全局资源留空
    QString deepl_key;                                 // Authentication Key（加密保存），以 :fx 结尾的是免费版
    // 接口地址（不含 /chat/completions 也行）。默认智谱：GLM-4-Flash 免费，同一个 Key 识字也能用
    QString llm_url = QStringLiteral("https://open.bigmodel.cn/api/paas/v4");
    QString llm_key;                                   // API Key（加密保存）；本地 Ollama 可以留空
    QString llm_model = QStringLiteral("glm-4-flash");
    // 截图翻译直接把译文盖在原图上（钉在截图的原位置），不弹翻译窗口：这样一眼就知道哪句对哪句。
    // 识字结果没有文字位置（大模型识图）、或者出错时，照样弹窗口
    bool pin_in_place = true;

    // 选中的服务需要的信息都填了没有（如腾讯云要 SecretId 和 SecretKey）
    [[nodiscard]] bool ready() const;
};

// 翻译服务的显示名，如"腾讯云"
[[nodiscard]] QString provider_name(TranslateProvider provider);

// 识别文字（识字）用哪个引擎
enum class OcrProvider {
    Windows,  // Windows 自带：离线、免费、不限次数，准确率一般
    Tencent,  // 腾讯云文字识别：和翻译共用腾讯云密钥；高精度版、通用版每月都有免费调用次数
    Baidu,    // 百度智能云文字识别：要单独建「文字识别」应用拿 API Key / Secret Key
    OpenAi,   // 大模型识图（OpenAI 兼容接口，要选能看图的模型）：智谱 GLM-4V-Flash 免费，认手写、复杂排版最好
};

// 识字设置。腾讯云的 SecretId、SecretKey、地域和翻译共用（存在 TranslateSettings 里），一个账号的密钥两边都能用
struct OcrSettings {
    OcrProvider provider = OcrProvider::Windows;
    QString windows_language;       // Windows 自带识别的语言，如 "en-US"；空表示自动（优先简体中文）
    bool tencent_accurate = true;   // 腾讯云用高精度版（推荐）还是通用版
    QString baidu_api_key;          // 百度智能云文字识别应用的 API Key
    QString baidu_secret_key;       // Secret Key（加密保存）
    bool baidu_accurate = true;     // 百度用高精度含位置版还是标准含位置版
    QString llm_url = QStringLiteral("https://open.bigmodel.cn/api/paas/v4");
    QString llm_key;                // API Key（加密保存）；本地 Ollama 可以留空
    QString llm_model = QStringLiteral("glm-4v-flash");
};

// 识字引擎的显示名，如"腾讯云文字识别"
[[nodiscard]] QString ocr_provider_name(OcrProvider provider);

// 常驻后台、截图相关的设置。和窗口位置、最近播放一样存在 QSettings 里；
// 设置对话框负责修改，主窗口和截图控制器在用到时读取
struct AppSettings {
    bool close_to_tray = true;  // 点窗口的关闭按钮时缩到托盘继续运行，而不是退出
    bool auto_update = true;    // 自动检查更新（一天一次，有新版本时提醒，用户点了才装）
    // 各功能的全局快捷键，下标是 HotkeyAction。默认只设截图 F1（和 PixPin、Snipaste 一样）、贴图 F3，
    // 其余留空由用户自己指定：默认值抢的键越多，越容易和别的软件冲突
    std::array<QKeySequence, kHotkeyActionCount> hotkeys;
    QString screenshot_folder;      // 快速保存截图、GIF 的文件夹；空表示默认的"图片"文件夹
    bool show_magnifier = true;     // 截图时在鼠标旁显示放大镜、坐标和颜色值
    bool detect_windows = true;     // 截图时自动识别鼠标下的窗口和控件，单击即可选中
    bool detect_elements = true;    // 也识别网页、新式应用里的按钮、段落（要问目标程序，结果稍晚一点出来）
    bool history_enabled = true;    // 记录截图历史
    int history_limit = 50;         // 历史最多留多少张，超出删最旧的（全屏截图一张几 MB，留太多占地方）
    int gif_fps = 15;               // 录 GIF 的帧率
    bool gif_cursor = true;         // 录 GIF 时把鼠标指针录进去
    TranslateSettings translate;
    OcrSettings ocr;

    AppSettings();

    [[nodiscard]] const QKeySequence& hotkey(HotkeyAction action) const {
        return hotkeys[static_cast<std::size_t>(action)];
    }
    void set_hotkey(HotkeyAction action, const QKeySequence& sequence) {
        hotkeys[static_cast<std::size_t>(action)] = sequence;
    }

    [[nodiscard]] static AppSettings load();
    void save() const;
    // 实际使用的截图文件夹：screenshot_folder 为空时取默认位置
    [[nodiscard]] QString effective_screenshot_folder() const;
};

// 默认的截图保存位置：用户的"图片"文件夹（和录屏放"视频"、录音放"音乐"一个思路）
[[nodiscard]] QString default_screenshot_folder();

// 开机自动启动：写在当前用户的注册表 Run 项里（不需要管理员权限），
// 命令行带 --tray，开机后只在托盘里待命、不弹窗口。安装包里的「开机自动启动」写的是同一个值（见 packaging/installer.iss）。
// 只有 Run 项指向的正是当前这个 exe、并且没在任务管理器「启动应用」里被禁用，才算开启
// （exe 换了位置需要重新勾选）
[[nodiscard]] bool autostart_enabled();
// 开启 / 关闭开机自启，返回是否成功（被安全软件拦截时会失败）。
// 开启时一并解除任务管理器里的"已禁用"：用户在这里勾上，就是要它生效
bool set_autostart(bool enabled);

}  // namespace mp::ui
