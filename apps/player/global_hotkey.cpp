#include "global_hotkey.h"

#include <windows.h>

#include <QMetaObject>

#include <map>

#include "core/log.h"

namespace mp::ui {

namespace {

constexpr wchar_t kWindowClass[] = L"mediaplayer.GlobalHotkeys";
// RegisterHotKey 留给应用程序的编号是 0x0000~0xBFFF；从一个少见的值开始，调试时一眼认得出
constexpr int kFirstHotkeyId = 0x4D50;

// 所有全局快捷键共用的隐藏消息窗口（父窗口是 HWND_MESSAGE：不显示、不参与 Z 序，只用来收消息）。
// 第一个 GlobalHotkey 注册时建窗口，最后一个 GlobalHotkey 销毁时删掉
class HotkeyWindow {
public:
    static HotkeyWindow& instance() {
        static HotkeyWindow window;
        return window;
    }

    HWND handle() {
        ensure();
        return hwnd_;
    }
    int add(GlobalHotkey* hotkey) {
        const int id = next_id_++;
        hotkeys_[id] = hotkey;
        return id;
    }
    void remove(int id) {
        hotkeys_.erase(id);
        if (hotkeys_.empty() && hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

private:
    void ensure() {
        if (hwnd_ != nullptr) {
            return;
        }
        const HINSTANCE module = GetModuleHandleW(nullptr);
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = &HotkeyWindow::window_proc;
        window_class.hInstance = module;
        window_class.lpszClassName = kWindowClass;
        RegisterClassExW(&window_class);  // 窗口删了再建时类已经注册过，失败也不要紧
        hwnd_ = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, nullptr);
        if (hwnd_ == nullptr) {
            log_warn("创建全局快捷键窗口失败（错误码 {}）", GetLastError());
        }
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_HOTKEY) {
            const auto& hotkeys = instance().hotkeys_;
            if (const auto it = hotkeys.find(static_cast<int>(wparam)); it != hotkeys.end()) {
                // 排队交给 Qt 的事件循环处理：此刻可能正处在菜单、文件对话框的模态循环里，
                // 直接在这里开截图会嵌套进别人的循环。接收者被删掉时 Qt 会自动丢弃这条调用
                QMetaObject::invokeMethod(it->second, &GlobalHotkey::trigger, Qt::QueuedConnection);
            }
            return 0;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    HWND hwnd_ = nullptr;
    std::map<int, GlobalHotkey*> hotkeys_;
    int next_id_ = kFirstHotkeyId;
};

}  // namespace

GlobalHotkey::GlobalHotkey(QObject* parent) : QObject(parent), id_(HotkeyWindow::instance().add(this)) {}

GlobalHotkey::~GlobalHotkey() {
    unregister_now();
    HotkeyWindow::instance().remove(id_);
}

bool GlobalHotkey::set_shortcut(const QKeySequence& shortcut) {
    unregister_now();
    // 多段组合键（Ctrl+K, Ctrl+C）没法做全局热键，只保留第一段
    shortcut_ = shortcut.isEmpty() ? QKeySequence() : QKeySequence(shortcut[0]);
    if (enabled_) {
        register_now();
    }
    return !failed();
}

void GlobalHotkey::set_enabled(bool enabled) {
    if (enabled == enabled_) {
        return;
    }
    enabled_ = enabled;
    if (enabled_) {
        register_now();
    } else {
        unregister_now();
    }
}

void GlobalHotkey::trigger() {
    // 消息排队期间可能已经注销了（如刚停止录制），这时不再触发
    if (registered_) {
        emit activated();
    }
}

void GlobalHotkey::register_now() {
    if (registered_ || shortcut_.isEmpty()) {
        return;
    }
    unsigned modifiers = 0;
    unsigned key = 0;
    if (!to_native_hotkey(shortcut_, modifiers, key)) {
        log_warn("不支持的全局快捷键：{}", hotkey_text(shortcut_).toStdString());
        return;
    }
    const HWND hwnd = HotkeyWindow::instance().handle();
    // MOD_NOREPEAT：按住不放时不会连续触发
    registered_ = hwnd != nullptr && RegisterHotKey(hwnd, id_, modifiers | MOD_NOREPEAT, key) != 0;
    if (!registered_) {
        log_warn("注册全局快捷键 {} 失败（可能被其它程序占用了）", hotkey_text(shortcut_).toStdString());
    }
}

void GlobalHotkey::unregister_now() {
    if (!registered_) {
        return;
    }
    UnregisterHotKey(HotkeyWindow::instance().handle(), id_);
    registered_ = false;
}

bool to_native_hotkey(const QKeySequence& shortcut, unsigned& modifiers, unsigned& virtual_key) {
    if (shortcut.count() != 1) {
        return false;
    }
    const QKeyCombination combination = shortcut[0];
    const Qt::KeyboardModifiers mods = combination.keyboardModifiers();
    const int key = combination.key();

    modifiers = 0;
    if (mods.testFlag(Qt::ControlModifier)) {
        modifiers |= MOD_CONTROL;
    }
    if (mods.testFlag(Qt::AltModifier)) {
        modifiers |= MOD_ALT;
    }
    if (mods.testFlag(Qt::ShiftModifier)) {
        modifiers |= MOD_SHIFT;
    }
    if (mods.testFlag(Qt::MetaModifier)) {
        modifiers |= MOD_WIN;
    }

    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        virtual_key = 'A' + static_cast<unsigned>(key - Qt::Key_A);
        return true;
    }
    if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        virtual_key = '0' + static_cast<unsigned>(key - Qt::Key_0);
        return true;
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) {
        virtual_key = VK_F1 + static_cast<unsigned>(key - Qt::Key_F1);
        return true;
    }
    struct KeyMapping {
        int qt_key;
        unsigned vk;
    };
    static constexpr KeyMapping kSpecialKeys[] = {
        {Qt::Key_Print, VK_SNAPSHOT},   {Qt::Key_Space, VK_SPACE},     {Qt::Key_Tab, VK_TAB},
        {Qt::Key_Escape, VK_ESCAPE},    {Qt::Key_Return, VK_RETURN},   {Qt::Key_Enter, VK_RETURN},
        {Qt::Key_Backspace, VK_BACK},   {Qt::Key_Insert, VK_INSERT},   {Qt::Key_Delete, VK_DELETE},
        {Qt::Key_Home, VK_HOME},        {Qt::Key_End, VK_END},         {Qt::Key_PageUp, VK_PRIOR},
        {Qt::Key_PageDown, VK_NEXT},    {Qt::Key_Left, VK_LEFT},       {Qt::Key_Right, VK_RIGHT},
        {Qt::Key_Up, VK_UP},            {Qt::Key_Down, VK_DOWN},       {Qt::Key_Pause, VK_PAUSE},
        {Qt::Key_ScrollLock, VK_SCROLL},
    };
    for (const KeyMapping& mapping : kSpecialKeys) {
        if (mapping.qt_key == key) {
            virtual_key = mapping.vk;
            return true;
        }
    }
    // 其余可打印字符（, . / ; ' [ ] \ - = ` 以及 Shift 出来的符号）：Qt 的键码就是 ASCII 码，
    // 按当前键盘布局查出虚拟键码；像"!"这种要按 Shift 才出来的字符，顺带把 Shift 加进修饰键
    if (key >= 0x21 && key <= 0x7E) {
        const SHORT scan = VkKeyScanW(static_cast<wchar_t>(key));
        if (scan != -1) {
            virtual_key = LOBYTE(scan);
            const BYTE shift_state = HIBYTE(scan);
            if ((shift_state & 1) != 0) {
                modifiers |= MOD_SHIFT;
            }
            if ((shift_state & 2) != 0) {
                modifiers |= MOD_CONTROL;
            }
            if ((shift_state & 4) != 0) {
                modifiers |= MOD_ALT;
            }
            return true;
        }
    }
    return false;
}

QString hotkey_text(const QKeySequence& shortcut) {
    return shortcut.isEmpty() ? QStringLiteral("未设置") : shortcut.toString(QKeySequence::NativeText);
}

}  // namespace mp::ui
