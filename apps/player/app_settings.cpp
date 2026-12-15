#include "app_settings.h"

#if defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>
#else
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSysInfo>
#include "crypto/primitives.h"
#if defined(__APPLE__)
#include "mac_window_util.h"
#endif
#endif

#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <iterator>
#include <span>

#include "core/log.h"

namespace mp::ui {

namespace {

const QString kCloseToTray = QStringLiteral("app/closeToTray");
const QString kAutoUpdate = QStringLiteral("update/auto");
const QString kFolder = QStringLiteral("screenshot/folder");
const QString kMagnifier = QStringLiteral("screenshot/magnifier");
const QString kDetectWindows = QStringLiteral("screenshot/detectWindows");
const QString kDetectElements = QStringLiteral("screenshot/detectElements");
const QString kHistoryEnabled = QStringLiteral("history/enabled");
const QString kHistoryLimit = QStringLiteral("history/limit");
const QString kGifFps = QStringLiteral("gif/fps");
const QString kGifCursor = QStringLiteral("gif/cursor");

constexpr int kMinHistory = 5;     // 历史最少留 5 张，最多 1000 张
constexpr int kMaxHistory = 1000;
constexpr int kMinGifFps = 5;      // GIF 帧率 5~30：再低就一卡一卡的，再高文件大得没法发
constexpr int kMaxGifFps = 30;

#if defined(_WIN32)
// 当前用户的开机启动项；值名用程序名，值是完整命令行。安装程序（packaging/installer.iss）用的是同一个值名
const QString kRunKey = QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
const QString kRunValue = QStringLiteral("mediaplayer");
// 任务管理器「启动应用」页的开关，存在这里、值名和 Run 里的一样：12 字节，
// 第一个字节 02 = 启用、03 = 被用户禁用（后面 8 字节是禁用的时间）。被禁用时 Run 里的命令行还在，但开机不会启动
constexpr wchar_t kStartupApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kStartupApprovedValue[] = L"mediaplayer";
#endif

struct HotkeyInfo {
    HotkeyAction action;
    const char* key;   // 设置里的键名
    const char* name;  // 显示名
};
// 截图、贴图沿用第一版的键名，升级后用户原来改过的快捷键照样生效
constexpr HotkeyInfo kHotkeys[kHotkeyActionCount] = {
    {HotkeyAction::Capture, "screenshot/hotkey", "截图"},
    {HotkeyAction::CaptureScreen, "hotkeys/captureScreen", "截取整个屏幕"},
    {HotkeyAction::CaptureWindow, "hotkeys/captureWindow", "截取当前窗口"},
    {HotkeyAction::Ocr, "hotkeys/ocr", "截图识字"},
    {HotkeyAction::Translate, "hotkeys/translate", "截图翻译"},
    {HotkeyAction::LongCapture, "hotkeys/longCapture", "长截图"},
    {HotkeyAction::RecordGif, "hotkeys/recordGif", "录制 GIF"},
    {HotkeyAction::Pin, "screenshot/pinHotkey", "贴图"},
    {HotkeyAction::History, "hotkeys/history", "截图历史"},
    {HotkeyAction::BossKey, "hotkeys/bossKey", "老板键（隐藏并暂停）"},
    {HotkeyAction::MiniMode, "hotkeys/miniMode", "小屏摸鱼（进入 / 退出）"},
    {HotkeyAction::ClosePlayer, "hotkeys/closePlayer", "关闭摸鱼和小窗播放窗口"},
};

struct ProviderInfo {
    TranslateProvider provider;
    const char* key;   // 设置里存的名字
    const char* name;  // 显示名
};
constexpr ProviderInfo kProviders[] = {
    {TranslateProvider::None, "none", "未设置"},
    {TranslateProvider::Tencent, "tencent", "腾讯云"},
    {TranslateProvider::Baidu, "baidu", "百度翻译"},
    {TranslateProvider::Microsoft, "microsoft", "微软翻译"},
    {TranslateProvider::DeepL, "deepl", "DeepL"},
    {TranslateProvider::OpenAi, "openai", "大模型"},
};

struct OcrProviderInfo {
    OcrProvider provider;
    const char* key;   // 设置里存的名字
    const char* name;  // 显示名
};
constexpr OcrProviderInfo kOcrProviders[] = {
#if defined(__APPLE__)
    {OcrProvider::Windows, "windows", "Apple 离线识字（Vision）"},
#else
    {OcrProvider::Windows, "windows", "Windows 自带识别"},
#endif
    {OcrProvider::Tencent, "tencent", "腾讯云文字识别"},
    {OcrProvider::Baidu, "baidu", "百度文字识别"},
    {OcrProvider::OpenAi, "openai", "大模型识图"},
};

// 快捷键存成 PortableText（如 "Ctrl+Alt+A"），和系统语言无关；存空字符串表示用户清掉了快捷键，
// 和"从没设置过"（键不存在，用默认值）要区分开
QKeySequence read_hotkey(const QSettings& settings, const QString& key, const QKeySequence& fallback) {
    if (!settings.contains(key)) {
        return fallback;
    }
    return QKeySequence::fromString(settings.value(key).toString(), QKeySequence::PortableText);
}

#if defined(_WIN32)
QString autostart_command() {
    return QStringLiteral("\"%1\" --tray").arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()));
}

// 是不是在任务管理器里被禁用了。没有这一项（从没在任务管理器里动过）按启用算；
// 第一个字节是奇数（03，个别系统上是 07）表示禁用
bool disabled_in_task_manager() {
    BYTE data[64]{};
    DWORD size = sizeof(data);
    if (RegGetValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kStartupApprovedValue, RRF_RT_REG_BINARY, nullptr, data,
                     &size) != ERROR_SUCCESS) {
        return false;
    }
    return size > 0 && (data[0] & 1) != 0;
}

// 删掉任务管理器里的启用/禁用记录：开启时去掉"已禁用"，关闭时顺手清掉，任务管理器里不留空壳
void clear_task_manager_state() {
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kStartupApprovedValue);
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
        log_warn("清除任务管理器里的开机启动状态失败（错误码 {}）", status);
    }
}

// ---- 密钥加密（DPAPI） ----
// 加密结果绑定当前 Windows 用户：设置文件被拷到别人电脑上、或者被别的用户读到也解不开。
// 附加的"熵"让别的程序就算以同一个用户身份调 DPAPI，不知道这个值也解不开（防不了有心人，但能挡住顺手的扫描）
constexpr char kEntropy[] = "mediaplayer.translate.v1";
const QString kSecretPrefix = QStringLiteral("dpapi:");

DATA_BLOB entropy_blob() {
    return {static_cast<DWORD>(sizeof(kEntropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy))};
}

QString protect_secret(const QString& plain) {
    if (plain.isEmpty()) {
        return {};
    }
    QByteArray bytes = plain.toUtf8();
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(bytes.data())};
    DATA_BLOB entropy = entropy_blob();
    DATA_BLOB output{};
    if (CryptProtectData(&input, L"mediaplayer", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output) == 0) {
        log_warn("加密保存密钥失败（错误码 {}）", GetLastError());
        return {};
    }
    const QByteArray encrypted(reinterpret_cast<const char*>(output.pbData), static_cast<qsizetype>(output.cbData));
    LocalFree(output.pbData);
    SecureZeroMemory(bytes.data(), static_cast<SIZE_T>(bytes.size()));  // 明文副本用完就抹掉
    return kSecretPrefix + QString::fromLatin1(encrypted.toBase64());
}

// 解开 protect_secret 存的密文，返回原始的 UTF-8 字节。密钥一类的东西用它读：QString 没法在原地清零，字节数组可以
QByteArray unprotect_bytes(const QString& stored) {
    if (!stored.startsWith(kSecretPrefix)) {
        return {};  // 不认识的格式（被手工改过）：当作没填
    }
    QByteArray encrypted = QByteArray::fromBase64(stored.mid(kSecretPrefix.size()).toLatin1());
    DATA_BLOB input{static_cast<DWORD>(encrypted.size()), reinterpret_cast<BYTE*>(encrypted.data())};
    DATA_BLOB entropy = entropy_blob();
    DATA_BLOB output{};
    if (CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output) == 0) {
        // 换了 Windows 用户、重装系统后解不开：当作没填，让用户重新输入
        log_warn("读取加密保存的密钥失败（错误码 {}），需要重新填写", GetLastError());
        return {};
    }
    QByteArray plain(reinterpret_cast<const char*>(output.pbData), static_cast<qsizetype>(output.cbData));
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return plain;
}

QString unprotect_secret(const QString& stored) {
    QByteArray bytes = unprotect_bytes(stored);
    QString plain = QString::fromUtf8(bytes);
    SecureZeroMemory(bytes.data(), static_cast<SIZE_T>(bytes.size()));  // 中间那份字节用完就抹掉
    return plain;
}
#else
const QString kSecretPrefix = QStringLiteral("macseal:");
constexpr std::string_view kMacSecretAad = "mediaplayer.secret.v1";

crypto::Key256 machine_secret_key() {
    QByteArray ikm = QSysInfo::machineUniqueId();
#if defined(__APPLE__)
    const QString uuid = mac_platform_uuid();
    if (!uuid.isEmpty()) {
        ikm = uuid.toUtf8();
    }
#endif
    ikm.append('|');
    ikm.append(QDir::homePath().toUtf8());
    return crypto::hkdf_key(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ikm.constData()),
                                      static_cast<std::size_t>(ikm.size())),
        crypto::as_bytes("st-player-machine-salt-v1"), crypto::as_bytes(kMacSecretAad));
}

QString protect_secret(const QString& plain) {
    if (plain.isEmpty()) {
        return {};
    }
    QByteArray bytes = plain.toUtf8();
    crypto::Key256 key = machine_secret_key();
    const crypto::Bytes sealed = crypto::seal(
        key, crypto::as_bytes(kMacSecretAad),
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.constData()),
                                      static_cast<std::size_t>(bytes.size())));
    crypto::wipe(key);
    crypto::wipe(std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(bytes.data()),
                                         static_cast<std::size_t>(bytes.size())));
    const QByteArray raw(reinterpret_cast<const char*>(sealed.data()), static_cast<qsizetype>(sealed.size()));
    return kSecretPrefix + QString::fromLatin1(raw.toBase64());
}

QByteArray unprotect_bytes(const QString& stored) {
    if (!stored.startsWith(kSecretPrefix)) {
        return {};
    }
    const QByteArray raw = QByteArray::fromBase64(stored.mid(kSecretPrefix.size()).toLatin1());
    crypto::Key256 key = machine_secret_key();
    auto plain = crypto::unseal(
        key, crypto::as_bytes(kMacSecretAad),
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(raw.constData()),
                                      static_cast<std::size_t>(raw.size())));
    crypto::wipe(key);
    if (!plain) {
        return {};
    }
    QByteArray out(reinterpret_cast<const char*>(plain->data()), static_cast<qsizetype>(plain->size()));
    crypto::wipe(*plain);
    return out;
}

QString unprotect_secret(const QString& stored) {
    QByteArray bytes = unprotect_bytes(stored);
    QString plain = QString::fromUtf8(bytes);
    crypto::wipe(std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(bytes.data()),
                                         static_cast<std::size_t>(bytes.size())));
    return plain;
}

#if defined(__APPLE__)
QString launch_agent_plist_path() {
    return QDir(QDir::homePath()).filePath(QStringLiteral("Library/LaunchAgents/local.stplayer.agent.plist"));
}
#endif
#endif

QString read_secret(const QSettings& settings, const QString& key) { return unprotect_secret(settings.value(key).toString()); }

void write_secret(QSettings& settings, const QString& key, const QString& plain) {
    if (plain.isEmpty()) {
        settings.remove(key);
    } else {
        settings.setValue(key, protect_secret(plain));
    }
}

}  // namespace

QString read_protected(const QSettings& settings, const QString& key) { return read_secret(settings, key); }

QByteArray read_protected_bytes(const QSettings& settings, const QString& key) {
    return unprotect_bytes(settings.value(key).toString());
}

void write_protected(QSettings& settings, const QString& key, const QString& plain) {
    write_secret(settings, key, plain);
}

QString hotkey_action_name(HotkeyAction action) {
    return QString::fromUtf8(kHotkeys[static_cast<std::size_t>(action)].name);
}

QString provider_name(TranslateProvider provider) {
    for (const ProviderInfo& info : kProviders) {
        if (info.provider == provider) {
            return QString::fromUtf8(info.name);
        }
    }
    return {};
}

QString ocr_provider_name(OcrProvider provider) {
    for (const OcrProviderInfo& info : kOcrProviders) {
        if (info.provider == provider) {
            return QString::fromUtf8(info.name);
        }
    }
    return {};
}

bool TranslateSettings::ready() const {
    switch (provider) {
        case TranslateProvider::None:
            return false;
        case TranslateProvider::Tencent:
            return !tencent_id.trimmed().isEmpty() && !tencent_key.trimmed().isEmpty();
        case TranslateProvider::Baidu:
            return !baidu_app_id.trimmed().isEmpty() && !baidu_key.trimmed().isEmpty();
        case TranslateProvider::Microsoft:
            return !microsoft_key.trimmed().isEmpty();
        case TranslateProvider::DeepL:
            return !deepl_key.trimmed().isEmpty();
        case TranslateProvider::OpenAi:
            // 本地 Ollama 这类服务不需要 API Key
            return !llm_url.trimmed().isEmpty() && !llm_model.trimmed().isEmpty();
    }
    return false;
}

AppSettings::AppSettings() {
    set_hotkey(HotkeyAction::Capture, QKeySequence(Qt::Key_F1));
    set_hotkey(HotkeyAction::Pin, QKeySequence(Qt::Key_F3));
    set_hotkey(HotkeyAction::BossKey, QKeySequence(QStringLiteral("Ctrl+Alt+B")));
    set_hotkey(HotkeyAction::MiniMode, QKeySequence(QStringLiteral("Ctrl+Alt+M")));
    set_hotkey(HotkeyAction::ClosePlayer, QKeySequence(QStringLiteral("Ctrl+Alt+W")));
}

AppSettings AppSettings::load() {
    const QSettings settings;
    AppSettings result;
    result.close_to_tray = settings.value(kCloseToTray, result.close_to_tray).toBool();
    result.auto_update = settings.value(kAutoUpdate, result.auto_update).toBool();
    for (const HotkeyInfo& info : kHotkeys) {
        result.set_hotkey(info.action, read_hotkey(settings, QString::fromLatin1(info.key), result.hotkey(info.action)));
    }
    result.screenshot_folder = settings.value(kFolder).toString();
    result.show_magnifier = settings.value(kMagnifier, result.show_magnifier).toBool();
    result.detect_windows = settings.value(kDetectWindows, result.detect_windows).toBool();
    result.detect_elements = settings.value(kDetectElements, result.detect_elements).toBool();
    result.history_enabled = settings.value(kHistoryEnabled, result.history_enabled).toBool();
    result.history_limit = std::clamp(settings.value(kHistoryLimit, result.history_limit).toInt(), kMinHistory, kMaxHistory);
    result.gif_fps = std::clamp(settings.value(kGifFps, result.gif_fps).toInt(), kMinGifFps, kMaxGifFps);
    result.gif_cursor = settings.value(kGifCursor, result.gif_cursor).toBool();

    TranslateSettings& t = result.translate;
    const QString provider = settings.value(QStringLiteral("translate/provider")).toString();
    for (const ProviderInfo& info : kProviders) {
        if (provider == QLatin1String(info.key)) {
            t.provider = info.provider;
        }
    }
    t.target = settings.value(QStringLiteral("translate/target"), t.target).toString();
    t.tencent_id = settings.value(QStringLiteral("translate/tencent/secretId")).toString();
    t.tencent_key = read_secret(settings, QStringLiteral("translate/tencent/secretKey"));
    t.tencent_region = settings.value(QStringLiteral("translate/tencent/region"), t.tencent_region).toString();
    t.baidu_app_id = settings.value(QStringLiteral("translate/baidu/appId")).toString();
    t.baidu_key = read_secret(settings, QStringLiteral("translate/baidu/key"));
    t.microsoft_key = read_secret(settings, QStringLiteral("translate/microsoft/key"));
    t.microsoft_region = settings.value(QStringLiteral("translate/microsoft/region")).toString();
    t.deepl_key = read_secret(settings, QStringLiteral("translate/deepl/key"));
    t.llm_url = settings.value(QStringLiteral("translate/llm/url"), t.llm_url).toString();
    t.llm_key = read_secret(settings, QStringLiteral("translate/llm/key"));
    t.llm_model = settings.value(QStringLiteral("translate/llm/model"), t.llm_model).toString();
    t.pin_in_place = settings.value(QStringLiteral("translate/pinInPlace"), t.pin_in_place).toBool();

    OcrSettings& o = result.ocr;
    const QString ocr_provider = settings.value(QStringLiteral("ocr/provider")).toString();
    for (const OcrProviderInfo& info : kOcrProviders) {
        if (ocr_provider == QLatin1String(info.key)) {
            o.provider = info.provider;
        }
    }
    o.windows_language = settings.value(QStringLiteral("ocr/windows/language")).toString();
    o.tencent_accurate = settings.value(QStringLiteral("ocr/tencent/accurate"), o.tencent_accurate).toBool();
    o.baidu_api_key = settings.value(QStringLiteral("ocr/baidu/apiKey")).toString();
    o.baidu_secret_key = read_secret(settings, QStringLiteral("ocr/baidu/secretKey"));
    o.baidu_accurate = settings.value(QStringLiteral("ocr/baidu/accurate"), o.baidu_accurate).toBool();
    o.llm_url = settings.value(QStringLiteral("ocr/llm/url"), o.llm_url).toString();
    o.llm_key = read_secret(settings, QStringLiteral("ocr/llm/key"));
    o.llm_model = settings.value(QStringLiteral("ocr/llm/model"), o.llm_model).toString();
    return result;
}

void AppSettings::save() const {
    QSettings settings;
    settings.setValue(kCloseToTray, close_to_tray);
    settings.setValue(kAutoUpdate, auto_update);
    for (const HotkeyInfo& info : kHotkeys) {
        settings.setValue(QString::fromLatin1(info.key), hotkey(info.action).toString(QKeySequence::PortableText));
    }
    settings.setValue(kFolder, screenshot_folder);
    settings.setValue(kMagnifier, show_magnifier);
    settings.setValue(kDetectWindows, detect_windows);
    settings.setValue(kDetectElements, detect_elements);
    settings.setValue(kHistoryEnabled, history_enabled);
    settings.setValue(kHistoryLimit, history_limit);
    settings.setValue(kGifFps, gif_fps);
    settings.setValue(kGifCursor, gif_cursor);

    const TranslateSettings& t = translate;
    for (const ProviderInfo& info : kProviders) {
        if (info.provider == t.provider) {
            settings.setValue(QStringLiteral("translate/provider"), QString::fromLatin1(info.key));
        }
    }
    settings.setValue(QStringLiteral("translate/target"), t.target);
    settings.setValue(QStringLiteral("translate/tencent/secretId"), t.tencent_id.trimmed());
    write_secret(settings, QStringLiteral("translate/tencent/secretKey"), t.tencent_key.trimmed());
    settings.setValue(QStringLiteral("translate/tencent/region"), t.tencent_region.trimmed());
    settings.setValue(QStringLiteral("translate/baidu/appId"), t.baidu_app_id.trimmed());
    write_secret(settings, QStringLiteral("translate/baidu/key"), t.baidu_key.trimmed());
    write_secret(settings, QStringLiteral("translate/microsoft/key"), t.microsoft_key.trimmed());
    settings.setValue(QStringLiteral("translate/microsoft/region"), t.microsoft_region.trimmed());
    write_secret(settings, QStringLiteral("translate/deepl/key"), t.deepl_key.trimmed());
    settings.setValue(QStringLiteral("translate/llm/url"), t.llm_url.trimmed());
    write_secret(settings, QStringLiteral("translate/llm/key"), t.llm_key.trimmed());
    settings.setValue(QStringLiteral("translate/llm/model"), t.llm_model.trimmed());
    settings.setValue(QStringLiteral("translate/pinInPlace"), t.pin_in_place);

    const OcrSettings& o = ocr;
    for (const OcrProviderInfo& info : kOcrProviders) {
        if (info.provider == o.provider) {
            settings.setValue(QStringLiteral("ocr/provider"), QString::fromLatin1(info.key));
        }
    }
    settings.setValue(QStringLiteral("ocr/windows/language"), o.windows_language);
    settings.setValue(QStringLiteral("ocr/tencent/accurate"), o.tencent_accurate);
    settings.setValue(QStringLiteral("ocr/baidu/apiKey"), o.baidu_api_key.trimmed());
    write_secret(settings, QStringLiteral("ocr/baidu/secretKey"), o.baidu_secret_key.trimmed());
    settings.setValue(QStringLiteral("ocr/baidu/accurate"), o.baidu_accurate);
    settings.setValue(QStringLiteral("ocr/llm/url"), o.llm_url.trimmed());
    write_secret(settings, QStringLiteral("ocr/llm/key"), o.llm_key.trimmed());
    settings.setValue(QStringLiteral("ocr/llm/model"), o.llm_model.trimmed());
}

QString AppSettings::effective_screenshot_folder() const {
    return screenshot_folder.trimmed().isEmpty() ? default_screenshot_folder() : screenshot_folder.trimmed();
}

QString default_screenshot_folder() {
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QDir::toNativeSeparators(folder.isEmpty() ? QDir::homePath() : folder);
}

bool autostart_enabled() {
#if defined(_WIN32)
    const QSettings run(kRunKey, QSettings::NativeFormat);
    return run.value(kRunValue).toString().compare(autostart_command(), Qt::CaseInsensitive) == 0 &&
           !disabled_in_task_manager();
#elif defined(__APPLE__)
    return QFileInfo::exists(launch_agent_plist_path());
#else
    return false;
#endif
}

bool set_autostart(bool enabled) {
#if defined(_WIN32)
    QSettings run(kRunKey, QSettings::NativeFormat);
    if (enabled) {
        run.setValue(kRunValue, autostart_command());
    } else {
        run.remove(kRunValue);
    }
    run.sync();
    clear_task_manager_state();
    return run.status() == QSettings::NoError && autostart_enabled() == enabled;
#elif defined(__APPLE__)
    const QString plist = launch_agent_plist_path();
    if (!enabled) {
        return !QFileInfo::exists(plist) || QFile::remove(plist);
    }
    QDir().mkpath(QFileInfo(plist).absolutePath());
    const QString exe = QCoreApplication::applicationFilePath().toHtmlEscaped();
    const QString content = QStringLiteral(
                                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                                "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                                "<plist version=\"1.0\">\n"
                                "<dict>\n"
                                "  <key>Label</key>\n"
                                "  <string>local.stplayer.agent</string>\n"
                                "  <key>ProgramArguments</key>\n"
                                "  <array>\n"
                                "    <string>%1</string>\n"
                                "    <string>--tray</string>\n"
                                "  </array>\n"
                                "  <key>RunAtLoad</key>\n"
                                "  <true/>\n"
                                "  <key>KeepAlive</key>\n"
                                "  <false/>\n"
                                "</dict>\n"
                                "</plist>\n")
                                .arg(exe);
    QSaveFile file(plist);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    file.write(content.toUtf8());
    return file.commit();
#else
    (void)enabled;
    return false;
#endif
}

}  // namespace mp::ui
