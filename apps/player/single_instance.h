#pragma once

#include <QObject>
#include <QStringList>

namespace mp::ui {

// 只让播放器运行一份。常驻托盘以后，用户再双击 exe、或在资源管理器里双击媒体文件，
// 不会再起一个进程（那样会出现两个托盘图标，全局快捷键也会互相抢），
// 而是把命令行转交给已经在运行的那一份，由它显示窗口或打开文件。
//
// 实现：命名互斥量判断"是不是第一份"；第一份再建一个隐藏消息窗口，
// 后来的进程找到这个窗口，用 WM_COPYDATA 把命令行发过去。
class SingleInstance : public QObject {
    Q_OBJECT

public:
    explicit SingleInstance(QObject* parent = nullptr);
    ~SingleInstance() override;

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    // 有没有一份正在运行。只查不抢：--quit 用它，不能把自己变成"第一份"，
    // 否则这时恰好有人双击启动，命令行会转交给马上就要退出的 --quit 进程，白白丢掉
    [[nodiscard]] static bool running();
    // 抢"第一份"的身份：成功返回 true，并开始接收后来者转交的命令行；已经有一份在运行时返回 false
    bool acquire();
    // 把命令行（不含程序名）转交给已经在运行的那一份。对方没响应时返回 false
    bool forward(const QStringList& arguments);
    // 等已经在运行的那一份整个进程结束（--quit 用：安装程序接着就要覆盖、删除它占用的 exe 和 DLL）。
    // 要先 forward() 过才知道是哪个进程。进程已经结束返回 true，超时（比如用户在"正在录制，要退出吗"里选了不退出）返回 false
    bool wait_for_exit(int timeout_ms);

    // 窗口过程收到命令行后调用（内部使用）
    void deliver(const QStringList& arguments);

signals:
    // 后来启动的进程转交过来的命令行（不含程序名），已排队回到界面线程
    void arguments_received(const QStringList& arguments);

private:
    void* mutex_ = nullptr;   // HANDLE；第一份持有到退出
    void* window_ = nullptr;  // HWND；只有第一份才建
    unsigned long owner_process_ = 0;  // forward() 找到的那一份的进程号，wait_for_exit() 等的就是它
};

}  // namespace mp::ui
