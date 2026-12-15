#include "crash_report.h"

#if defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>
#else
#include <csignal>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace mp::ui {

namespace {

#if defined(_WIN32)
// 崩溃时不能再依赖 Qt、也最好别再大量分配内存（堆可能已经坏了）：路径提前转好存在静态缓冲里
wchar_t g_folder[MAX_PATH] = {};
constexpr int kMaxFrames = 64;  // 调用栈最多记 64 层：再深多半是递归，前面几层已经够定位了

// 一行文字写到文件和 stderr（stderr 在 CLion 的运行窗口里能直接看到）
void write_both(HANDLE file, const char* text) {
    const auto length = static_cast<DWORD>(std::strlen(text));
    DWORD written = 0;
    if (file != INVALID_HANDLE_VALUE) {
        WriteFile(file, text, length, &written, nullptr);
    }
    const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (error != nullptr && error != INVALID_HANDLE_VALUE) {
        WriteFile(error, text, length, &written, nullptr);
    }
}

std::string utf8(const wchar_t* text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(std::max(size, 1)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
    result.resize(std::strlen(result.c_str()));
    return result;
}

const char* exception_name(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
            return "访问了无效内存（ACCESS_VIOLATION）";
        case EXCEPTION_STACK_OVERFLOW:
            return "栈溢出（STACK_OVERFLOW）";
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            return "非法指令（ILLEGAL_INSTRUCTION）";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            return "整数除以零（INT_DIVIDE_BY_ZERO）";
        case 0xC0000409:
            return "检测到缓冲区溢出或 abort（STACK_BUFFER_OVERRUN / FAIL_FAST）";
        default:
            return "未处理的异常";
    }
}

LONG WINAPI on_crash(EXCEPTION_POINTERS* info) {
    // 只处理第一次：处理过程中如果又崩了，别无限套娃
    static std::atomic<bool> entered{false};
    if (entered.exchange(true)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t base[MAX_PATH + 64] = {};
    swprintf_s(base, L"%ls\\crash-%04u%02u%02u-%02u%02u%02u", g_folder, static_cast<unsigned>(now.wYear),
               static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay), static_cast<unsigned>(now.wHour),
               static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond));
    wchar_t dump_path[MAX_PATH + 80] = {};
    wchar_t text_path[MAX_PATH + 80] = {};
    swprintf_s(dump_path, L"%ls.dmp", base);
    swprintf_s(text_path, L"%ls.txt", base);

    // 小型转储：各线程的调用栈和寄存器，体积小（几百 KB），足够事后在调试器里看
    const HANDLE dump = CreateFileW(dump_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dump != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception{GetCurrentThreadId(), info, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dump,
                          static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo), &exception, nullptr,
                          nullptr);
        CloseHandle(dump);
    }

    const HANDLE file = CreateFileW(text_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    char line[2048];
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    sprintf_s(line, "\n==== 程序崩溃：%s，异常代码 0x%08lX，地址 %p ====\n", exception_name(code), code,
              info->ExceptionRecord->ExceptionAddress);
    write_both(file, line);
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2) {
        // 第一个参数：0 读、1 写、8 执行；第二个：出错的内存地址（接近 0 是空指针，0xDDDD… 是已释放的内存）
        sprintf_s(line, "%s地址 0x%016llX\n",
                  info->ExceptionRecord->ExceptionInformation[0] == 1 ? "写入" : "读取",
                  static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]));
        write_both(file, line);
    }

    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
    SymInitializeW(process, nullptr, TRUE);  // 从各模块旁边找 .pdb
    CONTEXT context = *info->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = context.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int depth = 0; depth < kMaxFrames; ++depth) {
        if (StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &context, nullptr,
                        SymFunctionTableAccess64, SymGetModuleBase64, nullptr) == 0 ||
            frame.AddrPC.Offset == 0) {
            break;
        }
        const DWORD64 address = frame.AddrPC.Offset;
        const DWORD64 module_base = SymGetModuleBase64(process, address);
        wchar_t module_path[MAX_PATH] = L"?";
        if (module_base != 0) {
            GetModuleFileNameW(reinterpret_cast<HMODULE>(module_base), module_path, MAX_PATH);
        }
        const wchar_t* module_name = std::wcsrchr(module_path, L'\\');
        module_name = module_name != nullptr ? module_name + 1 : module_path;

        alignas(SYMBOL_INFOW) unsigned char buffer[sizeof(SYMBOL_INFOW) + 512 * sizeof(wchar_t)] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
        symbol->MaxNameLen = 511;
        DWORD64 displacement = 0;
        const bool has_symbol = SymFromAddrW(process, address, &displacement, symbol) != 0;
        IMAGEHLP_LINEW64 source{};
        source.SizeOfStruct = sizeof(source);
        DWORD line_displacement = 0;
        const bool has_line = SymGetLineFromAddrW64(process, address, &line_displacement, &source) != 0;

        sprintf_s(line, "#%02d %s!%s+0x%llX", depth, utf8(module_name).c_str(),
                  has_symbol ? utf8(symbol->Name).c_str() : "?",
                  static_cast<unsigned long long>(has_symbol ? displacement : address - module_base));
        write_both(file, line);
        if (has_line) {
            sprintf_s(line, "  [%s:%lu]", utf8(source.FileName).c_str(), source.LineNumber);
            write_both(file, line);
        }
        write_both(file, "\n");
    }
    SymCleanup(process);
    sprintf_s(line, "==== 记录已保存到 %s ====\n", utf8(text_path).c_str());
    write_both(file, line);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;  // 交回系统照常处理（Windows 错误报告、结束进程）
}
#else
char g_folder_utf8[1024] = {};
constexpr int kMaxFrames = 64;

void write_fd_str(int fd, const char* s) {
    const std::size_t len = std::strlen(s);
    if (fd >= 0) {
        (void)::write(fd, s, len);
    }
    (void)::write(STDERR_FILENO, s, len);
}

void on_posix_signal(int sig) {
    static std::atomic<bool> entered{false};
    if (entered.exchange(true)) {
        std::signal(sig, SIG_DFL);
        std::raise(sig);
        return;
    }
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_r(&now, &tm_now);
    char path[1200] = {};
    std::snprintf(path, sizeof(path), "%s/crash-%04d%02d%02d-%02d%02d%02d.txt", g_folder_utf8, tm_now.tm_year + 1900,
                  tm_now.tm_mon + 1, tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    const int fd = ::open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    char header[256] = {};
    std::snprintf(header, sizeof(header), "\n==== 程序崩溃（POSIX 信号 %d）====\n", sig);
    write_fd_str(fd, header);
    void* frames[kMaxFrames] = {};
    const int count = ::backtrace(frames, kMaxFrames);
    if (fd >= 0) {
        ::backtrace_symbols_fd(frames, count, fd);
    }
    ::backtrace_symbols_fd(frames, count, STDERR_FILENO);
    if (fd >= 0) {
        ::close(fd);
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

// 只留最近的几份记录（.txt 和 .dmp 成对）：文件名带时间，按名字排序就是按时间排序
void prune(const QString& folder) {
    QDir dir(folder);
    const QStringList texts = dir.entryList({QStringLiteral("crash-*.txt")}, QDir::Files, QDir::Name | QDir::Reversed);
    for (qsizetype i = kMaxCrashReports; i < texts.size(); ++i) {
        const QString stem = QFileInfo(texts.at(i)).completeBaseName();
        dir.remove(stem + QStringLiteral(".txt"));
        dir.remove(stem + QStringLiteral(".dmp"));
    }
}

}  // namespace

void install_crash_reporter(const QString& folder) {
    if (!QDir().mkpath(folder)) {
        return;
    }
    prune(folder);
#if defined(_WIN32)
    const std::wstring path = QDir::toNativeSeparators(folder).toStdWString();
    wcsncpy_s(g_folder, path.c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(&on_crash);
#else
    const QByteArray utf8 = QDir::toNativeSeparators(folder).toUtf8();
    const std::size_t copy_len = std::min(static_cast<std::size_t>(utf8.size()), sizeof(g_folder_utf8) - 1);
    std::memcpy(g_folder_utf8, utf8.constData(), copy_len);
    g_folder_utf8[copy_len] = '\0';
    std::signal(SIGSEGV, &on_posix_signal);
    std::signal(SIGABRT, &on_posix_signal);
    std::signal(SIGBUS, &on_posix_signal);
    std::signal(SIGILL, &on_posix_signal);
    std::signal(SIGFPE, &on_posix_signal);
#endif
}

}  // namespace mp::ui
