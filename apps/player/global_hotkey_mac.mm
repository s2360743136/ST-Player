#include "global_hotkey.h"

#include <Carbon/Carbon.h>

#include <QMetaObject>

#include <map>

#include "core/log.h"

namespace mp::ui {

namespace {

constexpr OSType kHotkeySignature = 'STPL';
constexpr int kFirstHotkeyId = 1;

// macOS 原生全局热键注册中心（Carbon EventHotKey）：
// 与 CGEventTap 不同，Carbon RegisterEventHotKey 无需「辅助功能」权限即可在应用后台/托盘态响应所有全局热键。
class MacHotkeyCenter {
public:
    static MacHotkeyCenter& instance() {
        static MacHotkeyCenter center;
        return center;
    }

    int add(GlobalHotkey* hotkey) {
        ensure_handler();
        const int id = next_id_++;
        hotkeys_[id] = hotkey;
        return id;
    }

    void remove(int id) {
        unregister_ref(id);
        hotkeys_.erase(id);
    }

    bool register_key(int id, unsigned modifiers, unsigned keycode) {
        ensure_handler();
        unregister_ref(id);
        EventHotKeyID hotkey_id{};
        hotkey_id.signature = kHotkeySignature;
        hotkey_id.id = static_cast<UInt32>(id);
        EventHotKeyRef ref = nullptr;
        const OSStatus status =
            RegisterEventHotKey(keycode, modifiers, hotkey_id, GetApplicationEventTarget(), 0, &ref);
        if (status != noErr || ref == nullptr) {
            return false;
        }
        refs_[id] = ref;
        return true;
    }

    void unregister_ref(int id) {
        const auto it = refs_.find(id);
        if (it != refs_.end()) {
            UnregisterEventHotKey(it->second);
            refs_.erase(it);
        }
    }

private:
    void ensure_handler() {
        if (handler_ref_ != nullptr) {
            return;
        }
        EventTypeSpec spec{};
        spec.eventClass = kEventClassKeyboard;
        spec.eventKind = kEventHotKeyPressed;
        InstallApplicationEventHandler(&MacHotkeyCenter::event_handler, 1, &spec, this, &handler_ref_);
    }

    static OSStatus event_handler(EventHandlerCallRef /*next*/, EventRef event, void* user_data) {
        auto* self = static_cast<MacHotkeyCenter*>(user_data);
        EventHotKeyID hotkey_id{};
        if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(hotkey_id), nullptr,
                              &hotkey_id) != noErr) {
            return eventNotHandledErr;
        }
        if (hotkey_id.signature != kHotkeySignature) {
            return eventNotHandledErr;
        }
        const auto it = self->hotkeys_.find(static_cast<int>(hotkey_id.id));
        if (it == self->hotkeys_.end()) {
            return eventNotHandledErr;
        }
        QMetaObject::invokeMethod(it->second, &GlobalHotkey::trigger, Qt::QueuedConnection);
        return noErr;
    }

    EventHandlerRef handler_ref_ = nullptr;
    std::map<int, GlobalHotkey*> hotkeys_;
    std::map<int, EventHotKeyRef> refs_;
    int next_id_ = kFirstHotkeyId;
};

}  // namespace

GlobalHotkey::GlobalHotkey(QObject* parent) : QObject(parent), id_(MacHotkeyCenter::instance().add(this)) {}

GlobalHotkey::~GlobalHotkey() {
    unregister_now();
    MacHotkeyCenter::instance().remove(id_);
}

bool GlobalHotkey::set_shortcut(const QKeySequence& shortcut) {
    unregister_now();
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
        log_warn("不支持的 macOS 全局快捷键：{}", hotkey_text(shortcut_).toStdString());
        return;
    }
    registered_ = MacHotkeyCenter::instance().register_key(id_, modifiers, key);
    if (!registered_) {
        log_warn("注册 macOS 全局快捷键 {} 失败（可能被系统或其它应用占用）", hotkey_text(shortcut_).toStdString());
    }
}

void GlobalHotkey::unregister_now() {
    if (!registered_) {
        return;
    }
    MacHotkeyCenter::instance().unregister_ref(id_);
    registered_ = false;
}

bool to_native_hotkey(const QKeySequence& shortcut, unsigned& modifiers, unsigned& virtual_key) {
    if (shortcut.count() != 1) {
        return false;
    }
    const QKeyCombination combination = shortcut[0];
    const Qt::KeyboardModifiers mods = combination.keyboardModifiers();
    const int key = combination.key();

    // Qt 在 macOS 上默认把物理 Command 映射为 Qt::ControlModifier，把物理 Control 映射为 Qt::MetaModifier
    modifiers = 0;
    if (mods.testFlag(Qt::ControlModifier)) {
        modifiers |= cmdKey;
    }
    if (mods.testFlag(Qt::MetaModifier)) {
        modifiers |= controlKey;
    }
    if (mods.testFlag(Qt::AltModifier)) {
        modifiers |= optionKey;
    }
    if (mods.testFlag(Qt::ShiftModifier)) {
        modifiers |= shiftKey;
    }

    struct KeyMapping {
        int qt_key;
        unsigned vk;
    };
    static constexpr KeyMapping kKeyMap[] = {
        {Qt::Key_A, kVK_ANSI_A},         {Qt::Key_B, kVK_ANSI_B},         {Qt::Key_C, kVK_ANSI_C},
        {Qt::Key_D, kVK_ANSI_D},         {Qt::Key_E, kVK_ANSI_E},         {Qt::Key_F, kVK_ANSI_F},
        {Qt::Key_G, kVK_ANSI_G},         {Qt::Key_H, kVK_ANSI_H},         {Qt::Key_I, kVK_ANSI_I},
        {Qt::Key_J, kVK_ANSI_J},         {Qt::Key_K, kVK_ANSI_K},         {Qt::Key_L, kVK_ANSI_L},
        {Qt::Key_M, kVK_ANSI_M},         {Qt::Key_N, kVK_ANSI_N},         {Qt::Key_O, kVK_ANSI_O},
        {Qt::Key_P, kVK_ANSI_P},         {Qt::Key_Q, kVK_ANSI_Q},         {Qt::Key_R, kVK_ANSI_R},
        {Qt::Key_S, kVK_ANSI_S},         {Qt::Key_T, kVK_ANSI_T},         {Qt::Key_U, kVK_ANSI_U},
        {Qt::Key_V, kVK_ANSI_V},         {Qt::Key_W, kVK_ANSI_W},         {Qt::Key_X, kVK_ANSI_X},
        {Qt::Key_Y, kVK_ANSI_Y},         {Qt::Key_Z, kVK_ANSI_Z},         {Qt::Key_0, kVK_ANSI_0},
        {Qt::Key_1, kVK_ANSI_1},         {Qt::Key_2, kVK_ANSI_2},         {Qt::Key_3, kVK_ANSI_3},
        {Qt::Key_4, kVK_ANSI_4},         {Qt::Key_5, kVK_ANSI_5},         {Qt::Key_6, kVK_ANSI_6},
        {Qt::Key_7, kVK_ANSI_7},         {Qt::Key_8, kVK_ANSI_8},         {Qt::Key_9, kVK_ANSI_9},
        {Qt::Key_F1, kVK_F1},            {Qt::Key_F2, kVK_F2},            {Qt::Key_F3, kVK_F3},
        {Qt::Key_F4, kVK_F4},            {Qt::Key_F5, kVK_F5},            {Qt::Key_F6, kVK_F6},
        {Qt::Key_F7, kVK_F7},            {Qt::Key_F8, kVK_F8},            {Qt::Key_F9, kVK_F9},
        {Qt::Key_F10, kVK_F10},          {Qt::Key_F11, kVK_F11},          {Qt::Key_F12, kVK_F12},
        {Qt::Key_F13, kVK_F13},          {Qt::Key_F14, kVK_F14},          {Qt::Key_F15, kVK_F15},
        {Qt::Key_F16, kVK_F16},          {Qt::Key_F17, kVK_F17},          {Qt::Key_F18, kVK_F18},
        {Qt::Key_F19, kVK_F19},          {Qt::Key_F20, kVK_F20},          {Qt::Key_Space, kVK_Space},
        {Qt::Key_Tab, kVK_Tab},          {Qt::Key_Escape, kVK_Escape},    {Qt::Key_Return, kVK_Return},
        {Qt::Key_Enter, kVK_ANSI_KeypadEnter},
        {Qt::Key_Backspace, kVK_Delete}, {Qt::Key_Delete, kVK_ForwardDelete},
        {Qt::Key_Home, kVK_Home},        {Qt::Key_End, kVK_End},          {Qt::Key_PageUp, kVK_PageUp},
        {Qt::Key_PageDown, kVK_PageDown},{Qt::Key_Left, kVK_LeftArrow},   {Qt::Key_Right, kVK_RightArrow},
        {Qt::Key_Up, kVK_UpArrow},       {Qt::Key_Down, kVK_DownArrow},   {Qt::Key_Minus, kVK_ANSI_Minus},
        {Qt::Key_Equal, kVK_ANSI_Equal}, {Qt::Key_BracketLeft, kVK_ANSI_LeftBracket},
        {Qt::Key_BracketRight, kVK_ANSI_RightBracket},
        {Qt::Key_Backslash, kVK_ANSI_Backslash},
        {Qt::Key_Semicolon, kVK_ANSI_Semicolon},
        {Qt::Key_Apostrophe, kVK_ANSI_Quote},
        {Qt::Key_Comma, kVK_ANSI_Comma}, {Qt::Key_Period, kVK_ANSI_Period},
        {Qt::Key_Slash, kVK_ANSI_Slash}, {Qt::Key_QuoteLeft, kVK_ANSI_Grave},
    };
    for (const KeyMapping& m : kKeyMap) {
        if (m.qt_key == key) {
            virtual_key = m.vk;
            return true;
        }
    }
    return false;
}

QString hotkey_text(const QKeySequence& shortcut) {
    return shortcut.isEmpty() ? QStringLiteral("未设置") : shortcut.toString(QKeySequence::NativeText);
}

}  // namespace mp::ui
