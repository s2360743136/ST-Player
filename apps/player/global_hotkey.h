#pragma once

#include <QKeySequence>
#include <QObject>

namespace mp::ui {

// 全局快捷键（Windows 的 RegisterHotKey）：播放器缩在托盘里、焦点在别的程序里时也能触发。
//
// 所有快捷键都注册在同一个专用的隐藏消息窗口上，而不是"线程热键"：
// 弹出菜单、文件对话框、消息框时 Windows 跑的是它们自己的消息循环，
// 发给线程（窗口句柄为空）的 WM_HOTKEY 会被这些循环直接丢掉，发给窗口的则照常分发。
//
// 同一组合键已经被别的程序注册时会注册失败（failed() 为 true），界面上要提示用户换一个。
class GlobalHotkey : public QObject {
    Q_OBJECT

public:
    explicit GlobalHotkey(QObject* parent = nullptr);
    ~GlobalHotkey() override;

    GlobalHotkey(const GlobalHotkey&) = delete;
    GlobalHotkey& operator=(const GlobalHotkey&) = delete;

    // 换成新的组合键（只取第一个组合键），启用状态下立即注册。传空序列表示不用全局快捷键。
    // 返回是否可用：空序列、暂停中都算成功；注册不上（被占用、按键不支持）返回 false
    bool set_shortcut(const QKeySequence& shortcut);
    [[nodiscard]] QKeySequence shortcut() const { return shortcut_; }

    // 暂停 / 恢复，不改组合键。例：录制的"停止"快捷键只在录制中启用；
    // 设置对话框里录新快捷键时先暂停，否则按下 F1 会直接触发截图而录不进去
    void set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    // 设了组合键、也启用了，却没注册上
    [[nodiscard]] bool failed() const noexcept { return enabled_ && !shortcut_.isEmpty() && !registered_; }

    // 隐藏窗口收到 WM_HOTKEY 后调用（内部使用）
    void trigger();

signals:
    void activated();

private:
    void register_now();
    void unregister_now();

    int id_;                   // RegisterHotKey 的编号，进程内唯一
    QKeySequence shortcut_;
    bool enabled_ = true;
    bool registered_ = false;
};

// Qt 的按键组合 -> Windows 的修饰键（MOD_*）+ 虚拟键码。
// 不支持时返回 false：空序列、多段组合键（如 Ctrl+K, Ctrl+C）、只有修饰键等
[[nodiscard]] bool to_native_hotkey(const QKeySequence& shortcut, unsigned& modifiers, unsigned& virtual_key);

// 给用户看的快捷键文字，如"Ctrl+Alt+A"、"F1"；空序列显示"未设置"
[[nodiscard]] QString hotkey_text(const QKeySequence& shortcut);

}  // namespace mp::ui
