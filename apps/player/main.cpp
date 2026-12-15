// 程序入口：Qt 窗口程序（Windows 下不带控制台）。
// 命令行仍然可用：player.exe [选项] [文件]，也支持把文件拖到 exe 图标上打开。
// 同一时间只运行一份：已经有一份在运行（比如常驻在托盘里）时，把命令行转交给它后直接退出。

#include <QApplication>
#include <QDir>
#include <QMessageBox>
#include <QStandardPaths>
#include <QStringList>
#include <QSurfaceFormat>

#include <string>
#include <string_view>
#include <vector>

#include "app_icon.h"
#include "app_info.h"
#include "core/log.h"
#include "crash_report.h"
#include "main_window.h"
#include "mediaplayer/cli.h"
#include "mediaplayer/version.h"
#include "player/engine.h"
#include "single_instance.h"
#include "theme.h"

namespace {

// --quit 最多等正在运行的那一份退出 30 秒：正在录制时它会先问一声要不要停止，得给用户留出回答的时间；
// 停止录制还要把编码器里剩下的画面写进文件
constexpr int kQuitTimeoutMs = 30000;

// 窗口程序没有控制台，帮助、版本、参数错误都用对话框显示
void show_text(QMessageBox::Icon icon, const QString& title, const QString& text) {
    QMessageBox box(icon, title, text);
    box.setTextFormat(Qt::PlainText);
    box.exec();
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication::setOrganizationName(QStringLiteral("mediaplayer"));
    QApplication::setApplicationName(QStringLiteral("mediaplayer"));
    QApplication::setApplicationVersion(QString::fromLatin1(mp::kVersion));
    // 闪退时把调用栈记到 %LOCALAPPDATA%\mediaplayer\mediaplayer\crash 里（同时打到 stderr），越早装越好
    mp::ui::install_crash_reporter(
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("crash")));
    // 日志也写一份到应用本地数据目录 logs/player.log：双击启动时 stderr 没人看，出问题全靠它
    const QString log_path = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                 .filePath(QStringLiteral("logs/player.log"));
#if defined(_WIN32)
    mp::set_log_file(log_path.toStdWString());
#else
    mp::set_log_file(log_path.toStdString());
#endif

    // 开垂直同步，画面不撕裂
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setSwapInterval(1);
    QSurfaceFormat::setDefaultFormat(format);

    QApplication app(argc, argv);
    mp::ui::theme::apply(app);
    // 所有窗口（包括对话框）默认用 exe 里的程序图标
    QApplication::setWindowIcon(mp::ui::app_icon());

    // QApplication::arguments() 在 Windows 上取自宽字符命令行，中文路径不会乱码
    const QStringList arguments = QApplication::arguments().mid(1);
    std::vector<std::string> storage;
    for (const QString& arg : arguments) {
        storage.push_back(arg.toStdString());
    }
    const std::vector<std::string_view> args(storage.begin(), storage.end());

    const auto parsed = mp::parse_command_line(args);
    if (!parsed) {
        show_text(QMessageBox::Warning, QStringLiteral("参数错误"),
                  QString::fromStdString(parsed.error() + "\n\n" + mp::usage_text("player")));
        return 2;
    }
    switch (parsed->action) {
        case mp::CliAction::ShowHelp:
            show_text(QMessageBox::Information, QStringLiteral("帮助"), QString::fromStdString(mp::usage_text("player")));
            return 0;
        case mp::CliAction::ShowVersion:
            show_text(QMessageBox::Information, QStringLiteral("版本"),
                      QStringLiteral("%1 %2").arg(mp::ui::kAppName, QString::fromLatin1(mp::kVersion)));
            return 0;
        case mp::CliAction::Quit: {
            // 安装程序升级、卸载前发的（见 packaging/installer.iss）：叫正在运行的那一份退出，和托盘菜单里的「退出」一样。
            // 等它整个进程结束再返回，安装程序接着就能覆盖、删除文件。
            // 没有在运行的返回 0；对方没响应、或者没退出（用户选了不停止录制）返回 1，由安装程序提示用户手动退出
            if (!mp::ui::SingleInstance::running()) {
                return 0;
            }
            mp::ui::SingleInstance instance;
            return instance.forward(arguments) && instance.wait_for_exit(kQuitTimeoutMs) ? 0 : 1;
        }
        case mp::CliAction::Play:
            break;
    }

    const mp::Options& options = parsed->options;
    mp::set_log_level(options.verbose ? mp::LogLevel::Debug : mp::LogLevel::Info);

    // 单实例：--auto-exit 是脚本里的一次性运行（要等它播完拿退出码），不参与，照常单独运行
    mp::ui::SingleInstance instance;
    if (!options.auto_exit && !instance.acquire()) {
        if (instance.forward(arguments)) {
            return 0;  // 已经交给正在运行的那一份了
        }
        // 那一份没响应（卡死了）：只好再起一份，最多是多一个托盘图标
        mp::log_warn("已经在运行的播放器没有响应，另外启动一个");
    }

    mp::initialize_engine(options.verbose);

    mp::ui::MainWindow window(options);
    QObject::connect(&instance, &mp::ui::SingleInstance::arguments_received, &window,
                     &mp::ui::MainWindow::handle_remote_arguments);
    // --tray（开机自启）只在托盘里待命；带了要播放的文件、或者系统没有托盘时照常显示窗口
    const bool stay_in_tray = options.start_in_tray && window.resident() && options.input.empty();
    if (!stay_in_tray) {
        // 配了视频源、没带要放的文件：先打开影视窗口（播放窗口点开一集再出来）；否则显示播放窗口
        if (window.show_initial(!options.input.empty()) && options.fullscreen) {
            window.toggle_fullscreen();
        }
    }
    // 打开是异步的：结果在事件循环里回来，--auto-exit 时打不开会以退出码 1 结束事件循环
    if (!options.input.empty()) {
        window.open_source(QString::fromStdString(options.input), options.start_seconds);
    }
    return QApplication::exec();
}
