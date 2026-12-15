#include "single_instance.h"

#include <windows.h>

#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QMetaObject>
#include <QThread>

#include "core/log.h"

namespace mp::ui {

namespace {

// "Local\"：在当前登录会话里唯一。快速切换用户、远程桌面的另一个会话各自运行一份，互不影响
constexpr wchar_t kMutexName[] = L"Local\\mediaplayer.single-instance";
constexpr wchar_t kWindowClass[] = L"mediaplayer.SingleInstance";
// WM_COPYDATA 的标记（"MPLY"），别的程序误发过来的数据不会被当成命令行
constexpr ULONG_PTR kCopyDataTag = 0x4D504C59;
// 第一份刚启动、消息窗口还没建好时（比如开机自启和用户双击几乎同时发生）最多等 3 秒
constexpr int kFindRetries = 30;
constexpr int kFindIntervalMs = 100;
// 对方卡死时不能让新进程一直挂着
constexpr UINT kSendTimeoutMs = 5000;

QByteArray encode(const QStringList& arguments) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << arguments;
    return data;
}

QStringList decode(const char* bytes, int size) {
    const QByteArray data = QByteArray::fromRawData(bytes, size);  // 不拷贝，只在本次调用期间有效
    QDataStream stream(data);
    stream.setVersion(QDataStream::Qt_6_0);
    QStringList arguments;
    stream >> arguments;
    return stream.status() == QDataStream::Ok ? arguments : QStringList();
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        // CreateWindowExW 最后一个参数传的是 SingleInstance 对象，存进窗口的用户数据里
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (message == WM_COPYDATA) {
        auto* self = reinterpret_cast<SingleInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        const auto* copy = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (self == nullptr || copy == nullptr || copy->dwData != kCopyDataTag || copy->lpData == nullptr) {
            return FALSE;
        }
        self->deliver(decode(static_cast<const char*>(copy->lpData), static_cast<int>(copy->cbData)));
        return TRUE;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

SingleInstance::SingleInstance(QObject* parent) : QObject(parent) {}

SingleInstance::~SingleInstance() {
    if (window_ != nullptr) {
        DestroyWindow(static_cast<HWND>(window_));
    }
    if (mutex_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(mutex_));
    }
}

bool SingleInstance::running() {
    const HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, kMutexName);
    if (mutex == nullptr) {
        // 没权限打开（对方以管理员身份运行）也说明它在
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    CloseHandle(mutex);
    return true;
}

bool SingleInstance::acquire() {
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (mutex == nullptr) {
        // 建不了互斥量（极少见）：当自己是唯一的一份照常运行，最坏情况是多出一个托盘图标
        log_warn("创建单实例互斥量失败（错误码 {}）", GetLastError());
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return false;
    }
    mutex_ = mutex;

    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &window_proc;
    window_class.hInstance = module;
    window_class.lpszClassName = kWindowClass;
    RegisterClassExW(&window_class);
    const HWND hwnd = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, this);
    if (hwnd == nullptr) {
        log_warn("创建单实例消息窗口失败（错误码 {}），再次启动时无法转交文件", GetLastError());
        return true;
    }
    // 播放器以管理员身份运行时，系统默认拦截普通权限进程发来的 WM_COPYDATA（UIPI），这里放行
    ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    window_ = hwnd;
    return true;
}

bool SingleInstance::forward(const QStringList& arguments) {
    HWND target = nullptr;
    for (int i = 0; i < kFindRetries; ++i) {
        target = FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, nullptr);
        if (target != nullptr) {
            break;
        }
        QThread::msleep(kFindIntervalMs);
    }
    if (target == nullptr) {
        return false;
    }
    // 系统只允许"刚收到用户输入的进程"把窗口切到前台。用户刚双击启动的是这个新进程，
    // 把这个资格让给正在运行的那一份，它弹出主窗口时才不会只在任务栏上闪烁
    DWORD process_id = 0;
    GetWindowThreadProcessId(target, &process_id);
    AllowSetForegroundWindow(process_id);
    owner_process_ = process_id;

    const QByteArray data = encode(arguments);
    COPYDATASTRUCT copy{};
    copy.dwData = kCopyDataTag;
    copy.cbData = static_cast<DWORD>(data.size());
    copy.lpData = const_cast<char*>(data.constData());
    DWORD_PTR reply = 0;
    const LRESULT sent = SendMessageTimeoutW(target, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&copy),
                                             SMTO_ABORTIFHUNG, kSendTimeoutMs, &reply);
    return sent != 0 && reply == TRUE;
}

bool SingleInstance::wait_for_exit(int timeout_ms) {
    if (owner_process_ == 0) {
        return true;
    }
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, owner_process_);
    if (process == nullptr) {
        // 打不开有两种情况：已经退出了（进程号失效，ERROR_INVALID_PARAMETER），
        // 或者对方以管理员身份运行、我们没权限等它：后者不能当成"已经退出"
        return GetLastError() != ERROR_ACCESS_DENIED;
    }
    const DWORD result = WaitForSingleObject(process, static_cast<DWORD>(timeout_ms));
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

void SingleInstance::deliver(const QStringList& arguments) {
    // WM_COPYDATA 是同步发过来的，对方在等回复：排队到事件循环里再处理（可能要弹窗口、打开文件），
    // 这里马上返回，对方进程就能立刻退出
    QMetaObject::invokeMethod(
        this, [this, arguments] { emit arguments_received(arguments); }, Qt::QueuedConnection);
}

}  // namespace mp::ui
