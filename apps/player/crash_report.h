#pragma once

#include <QString>

namespace mp::ui {

// 闪退记录：程序崩溃（访问了无效内存等）时，把出错位置和调用栈（带函数名、源码文件和行号）
// 写进 folder 下的「crash-日期-时间.txt」，同时存一份小型转储（.dmp，可以用 Visual Studio / WinDbg 打开），
// 调用栈也同时打到 stderr（CLion 的运行窗口里直接能看到）。
// 文件名、行号要靠 exe 旁边的 .pdb 调试符号，发布版没带 .pdb 时只有模块名加偏移。
// 在 main 里尽早调用一次；folder 不存在会自动创建，只保留最近 kMaxCrashReports 份记录
void install_crash_reporter(const QString& folder);

inline constexpr int kMaxCrashReports = 10;

}  // namespace mp::ui
