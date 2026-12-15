#include "main_window.h"

#if defined(_WIN32)
#include <windows.h>
#include <malloc.h>
#elif defined(__APPLE__)
#include "mac_window_util.h"
#endif

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCloseEvent>
#include <QCursor>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
#include <QMimeData>
#include <QMouseEvent>
#include <QProgressDialog>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "account_dialogs.h"
#include "app_icon.h"
#include "app_info.h"
#include "app_settings.h"
#include "bilibili.h"
#include "build_config.h"
#include "capture_guard.h"
#include "core/bilibili.h"
#include "core/log.h"
#include "core/media_kind.h"
#include "core/time_format.h"
#include "core/url.h"
#include "crypto/stpenc.h"
#include "dialogs.h"
#include "encrypt_dialog.h"
#include "flat_slider.h"
#include "global_hotkey.h"
#include "icons.h"
#if defined(MP_LAN_BRIDGE)
#include "lan_bridge_controller.h"
#include "lan_bridge_window.h"
#endif
#include "image_io.h"
#include "image_view.h"
#include "mediaplayer/cli.h"
#include "mediaplayer/version.h"
#include "overlays.h"
#include "pages.h"
#include "player/playback_session.h"
#include "recording_bar.h"
#include "recording_controller.h"
#include "screen_snapshot.h"
#include "screenshot_controller.h"
#include "settings_dialog.h"
#include "share_dialogs.h"
#include "theme.h"
#include "tray_icon.h"
#include "vault_task.h"
#include "vault_ui.h"
#include "vault_window.h"
#include "video_widget.h"
#if defined(MP_VIDEO_SOURCES)
#include "library_window.h"
#include "media/hls_ad_filter.h"
#include "media/net_stats.h"
#include "episode_skip_dialog.h"
#include "source_switch_dialog.h"
#endif

namespace mp::ui {

namespace {

const QString kAppTitle = kAppName;  // 窗口标题、托盘提示里的程序名
constexpr double kSeekShortStep = 10.0;
constexpr double kSeekLongStep = 60.0;
constexpr int kVolumeStep = 5;
constexpr int kWheelNotch = 120;            // 普通鼠标滚轮一格的增量
constexpr int kMaxRecent = 15;
constexpr int kHideControlsDelayMs = 2500;  // 全屏时鼠标不动多久后隐藏控制栏
constexpr int kNormalMinWidth = 600;
constexpr int kNormalMinHeight = 400;
constexpr int kMiniMinWidth = 200;          // 小屏摸鱼最小尺寸（16:9 角落窗）
constexpr int kMiniMinHeight = 112;
constexpr int kMiniDefaultWidth = 400;      // 首次进入小屏时的默认宽度
constexpr int kMiniScreenMargin = 24;       // 默认停靠右下角时离屏幕边缘的距离
constexpr int kMiniResizeMargin = 6;        // 小屏四周拖拽缩放的热区宽度（逻辑像素）
constexpr int kMiniTopEdgeZone = 32;        // 鼠标滑到小屏顶部多少像素内唤出顶栏
constexpr int kMiniBottomEdgeZone = 36;     // 鼠标滑到小屏底部多少像素内唤出底栏
constexpr int kMiniTimeMinWidth = 260;      // 小屏窄于该宽度时隐藏时间文字，留足进度条长度
constexpr int kMiniLeaveDebounceMs = 110;   // 鼠标移出防抖：避开擦边抖动或子控件切换误触发
constexpr int kMiniHoverPollMs = 40;        // 摸鱼期间物理坐标轮询间隔：穿透态下划入与贴边唤出响应更跟手
constexpr int kMiniEnterPeekMs = 1200;      // 刚切入全透明小屏时短展示 1.2 秒，便于确认小屏停靠位置
constexpr double kMiniIdleOpacityDefault = 0.0;  // 鼠标移走默认全透明（0%）
constexpr double kMiniIdleOpacityMin = 0.0;
constexpr double kMiniIdleOpacityMax = 0.90;
constexpr int kMiniIdleOpacityVersion = 2;  // v2 起移走默认由 25% 改为 0%（全透明）
constexpr double kMiniActiveOpacityMin = 0.30;
constexpr double kMiniOpacityStep = 0.05;
constexpr double kMiniWheelScaleStep = 1.1;
constexpr double kMaxScreenFraction = 0.7;  // 按视频尺寸调整窗口时，最多占屏幕可用区域的 70%
constexpr int kOsdLongMs = 2500;
constexpr int kRecentMenuTextWidth = 380;   // 最近播放菜单里条目的最大宽度，超出中间省略
// "第一次缩到托盘"的提示只弹一次，记在设置里
const QString kTrayHintShownKey = QStringLiteral("app/trayHintShown");
const QString kEncryptedFilter = QStringLiteral("ST-Player 加密文件 (*.stpenc)");
// 看视频源的剧集时，播放中每 10 秒记一次看到哪了：突然断电、关机最多丢 10 秒，又不至于一直写设置
constexpr qint64 kEpisodeSaveIntervalMs = 10000;
// 同步到账号的时机：登录、改设置、切回影视页时 0.5 秒后；启动后 5 秒；看剧时进度攒 2 分钟同步一次
constexpr int kSyncSoonMs = 500;
constexpr int kAutoHideDelayMs = 800;  // 放完、停下后等这么久还空着，才把播放窗口收起来（下一集、换源中间会空一下）
constexpr int kSyncStartupMs = 5000;
constexpr int kUpdateFirstCheckMs = 30000;           // 启动后过半分钟才检查更新：不和打开文件、同步抢网络
constexpr int kUpdateCheckTimerMs = 60 * 60 * 1000;  // 之后每小时看一眼离上次检查是否满一天
constexpr int kSyncProgressMs = 120000;
constexpr qint64 kMaxInMemoryGifBytes = 64LL * 1024 * 1024;  // 小于 64 MB 的动图读入内存再播，立即释放磁盘文件句柄

// 关闭视频/图片或缩到托盘后，压缩 CRT/系统堆并收缩空闲工作集页，避免内存长期虚高
void trim_process_memory() {
#if defined(_WIN32)
    _heapmin();
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#endif
}

// 文件对话框的类型筛选，如 "*.mp4 *.mkv"（扩展名列表在 core/media_kind.cpp，和文件关联共用）
QString patterns(std::span<const std::string_view> extensions) {
    QStringList list;
    for (const std::string_view ext : extensions) {
        list << QStringLiteral("*.%1").arg(QLatin1StringView(ext.data(), static_cast<qsizetype>(ext.size())));
    }
    return list.join(QLatin1Char(' '));
}

// 文件大小的友好写法：1.5 MB、820 KB
QString size_text(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

QString qstr(const std::string& text) { return QString::fromStdString(text); }
std::filesystem::path fs_path(const QString& path) {
#if defined(_WIN32)
    return {path.toStdWString()};
#else
    return {path.toStdString()};
#endif
}

// 视频源里一集的播放地址；线路、集数越界时为空
QString episode_url(const EpisodePlay& play) {
    const CmsEpisode* item = play.current();
    return item != nullptr ? qstr(item->url) : QString();
}

// 抹掉字节数组里的内容（解密出来的明文用完就清）。数组和别人共用同一块内存时，data() 会先复制一份再抹，原来那块不受影响
void wipe_bytes(QByteArray& data) {
    crypto::wipe(std::span(reinterpret_cast<std::uint8_t*>(data.data()), static_cast<std::size_t>(data.size())));
}

// 播放加密动图时装解密数据的缓冲：动图关掉（看图页清空、换图）时这个对象被销毁，先把明文抹掉再释放
class WipingBuffer : public QBuffer {
public:
    ~WipingBuffer() override {
        close();
        wipe_bytes(buffer());
    }
};
QString time_text(double seconds) { return qstr(format_duration(seconds)); }
QString short_name(const QString& source) { return qstr(display_name(source.toStdString())); }
bool is_network(const QString& source) { return is_network_url(source.toStdString()); }

#if defined(_WIN32)
HWND native_hwnd(const QWidget* widget) { return reinterpret_cast<HWND>(widget->winId()); }
#endif

Qt::CursorShape cursor_for_edges(Qt::Edges edges) {
    const bool left = edges.testFlag(Qt::LeftEdge);
    const bool right = edges.testFlag(Qt::RightEdge);
    const bool top = edges.testFlag(Qt::TopEdge);
    const bool bottom = edges.testFlag(Qt::BottomEdge);
    if ((left && top) || (right && bottom)) {
        return Qt::SizeFDiagCursor;
    }
    if ((right && top) || (left && bottom)) {
        return Qt::SizeBDiagCursor;
    }
    if (left || right) {
        return Qt::SizeHorCursor;
    }
    if (top || bottom) {
        return Qt::SizeVerCursor;
    }
    return Qt::ArrowCursor;
}

// 控制栏按钮：绑定 QAction 后自动同步图标、提示和启用状态
QToolButton* make_button(QAction* action, QWidget* parent, int icon_size = 20) {
    auto* button = new QToolButton(parent);
    button->setDefaultAction(action);
    button->setAutoRaise(true);
    button->setIconSize(QSize(icon_size, icon_size));
    button->setFocusPolicy(Qt::NoFocus);  // 不抢焦点，空格和方向键始终由快捷键处理
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

// 从拖放数据里取出能播放的东西：本地文件路径，或浏览器里拖过来的网络地址
QString source_from_mime(const QMimeData* mime) {
    if (mime->hasUrls()) {
        for (const QUrl& url : mime->urls()) {
            if (url.isLocalFile()) {
                return url.toLocalFile();
            }
            if (is_network(url.toString())) {
                return url.toString();
            }
        }
    }
    if (mime->hasText()) {
        const QString text = mime->text().trimmed();
        if (!text.contains(QLatin1Char('\n')) && is_network(text)) {
            return text;
        }
    }
    return {};
}

}  // namespace

MainWindow::MainWindow(const Options& options, QWidget* parent) : QMainWindow(parent), options_(options) {
    setWindowTitle(kAppTitle);
    setWindowIcon(app_icon());
    setAcceptDrops(true);
    setMinimumSize(kNormalMinWidth, kNormalMinHeight);
    resize(1000, 640);

    QWidget* video_area = create_video_area();  // 先建视频控件，控制器要用它输出画面
    controller_ = new PlayerController(*video_, this);
    controller_->set_stream_filter(options_.disable_audio, options_.disable_video);

    // 常驻托盘：系统有通知区域、又不是 --auto-exit 这种播完就退的脚本运行
    resident_ = !options_.auto_exit && TrayIcon::available();
    if (TrayIcon::available()) {
        tray_ = new TrayIcon(this);
        tray_->set_resident(resident_);  // 不常驻时托盘图标只在录制期间出现（和以前一样）
    }

    recording_bar_ = new RecordingBar(this);
    recording_ = new RecordingController(this, recording_bar_, tray_);
    connect(recording_, &RecordingController::play_requested, this, [this](const QString& path) { open_source(path); });
    // 脚本运行（--auto-exit）不注册全局快捷键：常驻的那一份播放器可能正占着它们
    screenshot_ = new ScreenshotController(tray_, !options_.auto_exit, this);
#if defined(MP_LAN_BRIDGE)
    // 非脚本运行模式下内嵌启动局域网互通引擎（单进程常驻，随 ST-Player 启停）
    lan_bridge_ = new LanBridgeController(!options_.auto_exit, this);
    connect(lan_bridge_, &LanBridgeController::status_changed, this, [this] {
        update_lan_bridge_actions();
        update_tray_tooltip();
    });
#endif
    // GIF 录完点"用播放器打开"；翻译窗口里点"翻译服务设置"
    connect(screenshot_, &ScreenshotController::play_requested, this, [this](const QString& path) {
        show_from_tray();
        open_source(path);
    });
    connect(screenshot_, &ScreenshotController::translate_settings_requested, this,
            [this] { show_settings(SettingsPage::Translate, true); });
    connect(screenshot_, &ScreenshotController::boss_key_triggered, this, &MainWindow::toggle_boss_hide);
    connect(screenshot_, &ScreenshotController::mini_mode_triggered, this, &MainWindow::on_global_mini_mode);
    connect(screenshot_, &ScreenshotController::close_player_triggered, this, &MainWindow::close_mini_and_player);
    vault_ = new Vault(this);
    // 视频源列表、观看记录跟着账号走：登录、输入密钥后马上同步一次；启动后稍等一会儿再同步（不和启动抢网络）
    sync_ = new VideoSync(*vault_, this);
    // 去广告检查读分片开头走 Qt 的网络库（HTTP/2，几十个请求共用一条连接），比 FFmpeg 一个请求一个连接快得多
    HlsAdFilter::set_http_factory(&make_http_batch);
    connect(vault_, &Vault::account_changed, this, [this] {
        update_actions();
        sync_->sync_later(kSyncSoonMs);
    });
    connect(sync_, &VideoSync::synced, this, [this] {
        update_library_action();  // 可能从账号里同步下来了第一个视频源
#if defined(MP_VIDEO_SOURCES)
        if (library_page_ != nullptr) {
            library_page_->reload_sources();
            library_page_->reload_history();
        }
        if (idle() && isVisible() && library_available() && QApplication::activeModalWidget() == nullptr) {
            // 从账号里同步下来了第一个视频源：空着的播放窗口（起始页）收起来，换成影视窗口
            hide();
            show_library();
        }
#endif
    });
#if defined(MP_VIDEO_SOURCES)
    connect(sync_, &VideoSync::status_changed, this, [this] {
        if (library_page_ != nullptr) {
            library_page_->set_sync_status(sync_->status());
        }
    });
#endif
    sync_->sync_later(kSyncStartupMs);

    create_actions();
    create_menus();
    update_library_action();
    show_idle_page();  // 配置了视频源的话，一打开就是影视首页
    if (tray_ != nullptr) {
        create_tray_menu();
    }
    if (!options_.auto_exit) {
        setup_updater();  // 脚本运行（播完就退）不检查更新
    }
    create_mini_overlays();  // 用到了播放、下一集、静音动作，放在 create_actions 之后
    control_bar_ = create_control_bar();

    auto* central = new QWidget(this);
    central_layout_ = new QVBoxLayout(central);
    central_layout_->setContentsMargins(0, 0, 0, 0);
    central_layout_->setSpacing(0);
    central_layout_->addWidget(recording_bar_);
    central_layout_->addWidget(video_area, 1);
    central_layout_->addWidget(control_bar_);
    setCentralWidget(central);
    // 换页（影视页 ↔ 画面、看图、起始页）时换外框：见 update_chrome
    connect(stack_, &QStackedWidget::currentChanged, this, &MainWindow::update_chrome);
    update_chrome();  // 一打开就是影视页时（上面 show_idle_page 已经切过去了，那时还没接上信号）按影视页摆

    hide_controls_timer_.setSingleShot(true);
    hide_controls_timer_.setInterval(kHideControlsDelayMs);
    connect(&hide_controls_timer_, &QTimer::timeout, this, [this] {
        if (borderless_ && !control_bar_->underMouse()) {
            control_bar_->hide();
            video_area_->setCursor(Qt::BlankCursor);
        }
    });

    mini_leave_timer_.setSingleShot(true);
    mini_leave_timer_.setInterval(kMiniLeaveDebounceMs);
    connect(&mini_leave_timer_, &QTimer::timeout, this, [this] {
        if (mini_mode_ && !mini_hover_active()) {
            apply_mini_hover(false);
        }
    });
    mini_hover_poll_timer_.setInterval(kMiniHoverPollMs);
    connect(&mini_hover_poll_timer_, &QTimer::timeout, this, [this] { sync_mini_hover(false); });
    mini_peek_timer_.setSingleShot(true);
    mini_peek_timer_.setInterval(kMiniEnterPeekMs);
    connect(&mini_peek_timer_, &QTimer::timeout, this, [this] {
        if (mini_mode_) {
            sync_mini_hover(true);
        }
    });

    connect(start_page_, &StartPage::open_file_requested, this, &MainWindow::show_open_dialog);
    connect(start_page_, &StartPage::open_url_requested, this, &MainWindow::show_url_dialog);
    connect(start_page_, &StartPage::source_requested, this, [this](const QString& source) { open_source(source); });
    connect(start_page_, &StartPage::record_screen_requested, recording_->record_screen_action(), &QAction::trigger);
    connect(start_page_, &StartPage::record_audio_requested, recording_->record_audio_action(), &QAction::trigger);
    connect(start_page_, &StartPage::screenshot_requested, screenshot_->action(HotkeyAction::Capture),
            &QAction::trigger);

    connect_controller();
    load_settings();
    on_media_closed();  // 初始化成"未打开文件"的界面状态

    // 全局事件过滤：全屏时任何地方动鼠标都要唤出控制栏；画面区的双击、滚轮也在这里统一处理
    qApp->installEventFilter(this);

    if (resident_) {
        // 主窗口藏到托盘后，关掉设置、录制结果这些对话框不能让程序跟着退出
        QApplication::setQuitOnLastWindowClosed(false);
    }
#if defined(__APPLE__)
    // macOS：手动打开主窗口（非 --tray 后台静默启动）时若缺少必需权限，自动弹出一次权限检测引导页
    if (!options_.start_in_tray && !options_.auto_exit) {
        QTimer::singleShot(600, this, [this] {
            const MacPermissionState perms = mac_query_permissions();
            if (!perms.accessibility || !perms.screen_recording) {
                show_settings(SettingsPage::Permissions, true);
                mac_activate_app();
            }
        });
    }
    // macOS：等 QApplication::exec() 完成 QCocoaApplicationDelegate 初始化后再接管 kAEReopenApplication，
    // 否则 Qt 在 applicationDidFinishLaunching 中会覆盖更早注册的 AppleEvent 处理器。
    QTimer::singleShot(200, this, [this] {
        mac_install_reopen_handler([this] {
            QMetaObject::invokeMethod(
                this,
                [this] {
                    show_from_tray();
                    mac_activate_app();
                },
                Qt::QueuedConnection);
        });
    });
    schedule_mac_dock_sync();
#endif
    report_hotkey_problems(screenshot_->apply_settings());  // 注册截图、贴图的全局快捷键
    update_tray_tooltip();
    update_mini_hotkey_hints();
}

MainWindow::~MainWindow() {
#if defined(__APPLE__)
    mac_install_reopen_handler({});
#endif
    qApp->removeEventFilter(this);
#if defined(MP_LAN_BRIDGE)
    // 退出前最先停掉局域网互通，立即释放本地低级键鼠钩子与远端粘滞键
    if (lan_bridge_ != nullptr) {
        lan_bridge_->stop();
    }
#endif
    mini_leave_timer_.stop();
    mini_hover_poll_timer_.stop();
    mini_peek_timer_.stop();
    // 析构前确保起始页回到 stack_，避免摸鱼模式中途退出时 setCurrentWidget 失效
    if (stack_->indexOf(start_page_) < 0) {
        stack_->insertWidget(0, start_page_);
    }
    // 子对象析构顺序不确定，先停掉录制（它会用到状态条），保证文件写完整
    recording_->stop(false);
#if defined(MP_VIDEO_SOURCES)
    // 影视页用着 cms_：先删它，不管子对象的析构顺序。删之前先切到起始页：删掉当前页时 QStackedWidget
    // 会自动切到相邻的一页，可能正好是画面页，关窗口的时候没必要再去初始化 OpenGL
    stack_->setCurrentWidget(start_page_);
    delete library_page_;
#endif
}

// ============================================================================
// 界面搭建
// ============================================================================

QWidget* MainWindow::create_video_area() {
    video_area_ = new QFrame(this);
    video_area_->setObjectName(QStringLiteral("videoArea"));
    video_area_->setFrameShape(QFrame::NoFrame);
    video_area_->setMouseTracking(true);
    video_area_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(video_area_, &QWidget::customContextMenuRequested, this, &MainWindow::show_context_menu);

    stack_ = new QStackedWidget(video_area_);
    stack_->setMouseTracking(true);
    start_page_ = new StartPage(stack_);
    audio_page_ = new AudioPage(stack_);
    video_ = new VideoWidget(stack_);
    image_view_ = new ImageView(stack_);
    stack_->addWidget(start_page_);
    stack_->addWidget(audio_page_);
    stack_->addWidget(video_);
    stack_->addWidget(image_view_);
    connect(image_view_, &ImageView::zoom_changed, this, [this](double zoom, bool by_user) {
        update_image_ui();
        if (by_user) {
            osd_->show_message(QStringLiteral("缩放 %1%").arg(std::lround(zoom * 100.0)));
        }
    });

    osd_ = new OsdLabel(video_area_);
    status_ = new StatusOverlay(video_area_);
    // 网速：每半秒看一次，只在转圈露着时显示（见 update_speed）
    speed_clock_.start();
    speed_timer_ = new QTimer(this);
    speed_timer_->setInterval(500);
    connect(speed_timer_, &QTimer::timeout, this, &MainWindow::update_speed);
    speed_timer_->start();

    // 同一个格子里叠放：画面在底，提示层在上（后创建的控件在上层）
    video_layout_ = new QGridLayout(video_area_);
    video_layout_->setContentsMargins(0, 0, 0, 0);
    video_layout_->setSpacing(0);
    video_layout_->addWidget(stack_, 0, 0);
    video_layout_->addWidget(osd_, 0, 0, Qt::AlignTop | Qt::AlignLeft);
    video_layout_->addWidget(status_, 0, 0, Qt::AlignCenter);
    return video_area_;
}

void MainWindow::create_mini_overlays() {
    // 顶部极简浮条：标题 + 退出小屏 + 老板键隐藏 + 关闭（仅鼠标移到顶部边沿时显示）
    mini_top_bar_ = new QFrame(video_area_);
    mini_top_bar_->setObjectName(QStringLiteral("miniTopBar"));
    mini_top_bar_->setMouseTracking(true);
    mini_top_bar_->setFixedHeight(24);
    auto* top_row = new QHBoxLayout(mini_top_bar_);
    top_row->setContentsMargins(8, 1, 4, 1);
    top_row->setSpacing(2);

    mini_title_label_ = new QLabel(mini_top_bar_);
    mini_title_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mini_title_label_->setMinimumWidth(0);
    top_row->addWidget(mini_title_label_, 1);

    auto make_mini_btn = [](Icon icon, const QString& tip, QWidget* parent, int icon_px = 13, int btn_px = 20) {
        auto* btn = new QToolButton(parent);
        btn->setIcon(make_icon(icon));
        btn->setIconSize(QSize(icon_px, icon_px));
        btn->setFixedSize(btn_px, btn_px);
        btn->setAutoRaise(true);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(tip);
        return btn;
    };
    mini_exit_button_ = make_mini_btn(Icon::ExitMiniMode, QStringLiteral("退出小屏摸鱼 (P / Esc)"), mini_top_bar_);
    connect(mini_exit_button_, &QToolButton::clicked, this, &MainWindow::toggle_mini_mode);
    mini_boss_button_ = make_mini_btn(Icon::EyeOff, QStringLiteral("老板键：隐藏并暂停"), mini_top_bar_);
    connect(mini_boss_button_, &QToolButton::clicked, this, &MainWindow::toggle_boss_hide);
    mini_close_button_ = make_mini_btn(Icon::Close, QStringLiteral("关闭摸鱼和小窗播放窗口"), mini_top_bar_);
    connect(mini_close_button_, &QToolButton::clicked, this, &MainWindow::close_mini_and_player);
    top_row->addWidget(mini_exit_button_);
    top_row->addWidget(mini_boss_button_);
    top_row->addWidget(mini_close_button_);
    mini_top_bar_->hide();

    // 底部单行紧凑浮条：播放/暂停 + 下一集 + 细进度条 + 时间 + 静音（仅鼠标移到底部边沿时显示）
    mini_bottom_bar_ = new QFrame(video_area_);
    mini_bottom_bar_->setObjectName(QStringLiteral("miniBottomBar"));
    mini_bottom_bar_->setMouseTracking(true);
    mini_bottom_bar_->setFixedHeight(28);
    auto* bottom_row = new QHBoxLayout(mini_bottom_bar_);
    bottom_row->setContentsMargins(6, 2, 6, 3);
    bottom_row->setSpacing(4);

    // 扁平浅色播放图标（无厚重圆底），避免在深色渐变底上抢视野
    mini_play_button_ = make_mini_btn(Icon::Play, QStringLiteral("播放 (空格)"), mini_bottom_bar_, 14, 22);
    connect(mini_play_button_, &QToolButton::clicked, this, &MainWindow::toggle_pause);
    bottom_row->addWidget(mini_play_button_);

    mini_next_button_ = make_button(next_episode_action_, mini_bottom_bar_, 14);
    mini_next_button_->setFixedSize(22, 22);
    mini_next_button_->hide();
    bottom_row->addWidget(mini_next_button_);

    mini_seek_slider_ = new FlatSlider(mini_bottom_bar_);
    mini_seek_slider_->set_wheel_enabled(false);
    mini_seek_slider_->set_hover_text([](int value_ms) { return time_text(value_ms / 1000.0); });
    connect(mini_seek_slider_, &FlatSlider::released, this, [this](int value_ms) {
        controller_->seek(value_ms / 1000.0);
        if (mini_mode_) {
            update_mini_edge_bars();
        }
    });
    connect(mini_seek_slider_, &QSlider::valueChanged, this, [this](int value_ms) {
        if (mini_seek_slider_->dragging()) {
            update_time_label(value_ms / 1000.0);
            if (mini_progress_line_ != nullptr && mini_seek_slider_->maximum() > 0) {
                mini_progress_line_->set_progress(static_cast<double>(value_ms) / mini_seek_slider_->maximum());
            }
        }
    });
    bottom_row->addWidget(mini_seek_slider_, 1);

    mini_time_label_ = new QLabel(QStringLiteral("--:-- / --:--"), mini_bottom_bar_);
    mini_time_label_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    mini_time_label_->setCursor(Qt::PointingHandCursor);
    bottom_row->addWidget(mini_time_label_);

    auto* mute_btn = make_button(mute_action_, mini_bottom_bar_, 14);
    mute_btn->setFixedSize(22, 22);
    bottom_row->addWidget(mute_btn);
    mini_bottom_bar_->hide();

    // 底部 2px 极细进度线：底栏收起时贴最底边显示，鼠标滑到底边唤出底栏时无缝切换
    mini_progress_line_ = new MiniProgressLine(video_area_);

    video_layout_->addWidget(mini_top_bar_, 0, 0, Qt::AlignTop);
    video_layout_->addWidget(mini_bottom_bar_, 0, 0, Qt::AlignBottom);
    video_layout_->addWidget(mini_progress_line_, 0, 0, Qt::AlignBottom);
    osd_->raise();
    status_->raise();
}

void MainWindow::create_actions() {
    auto make = [this](const QString& text, const QKeySequence& shortcut, auto slot) {
        auto* action = new QAction(text, this);
        if (!shortcut.isEmpty()) {
            action->setShortcut(shortcut);
        }
        connect(action, &QAction::triggered, this, slot);
        // 同时挂到窗口上：全屏隐藏菜单栏后快捷键照样有效
        addAction(action);
        return action;
    };

    open_file_action_ = make(QStringLiteral("打开文件(&O)…"), QKeySequence::Open, [this] { show_open_dialog(); });
    open_file_action_->setIcon(make_icon(Icon::OpenFile));
    open_file_action_->setToolTip(QStringLiteral("打开文件 (Ctrl+O)"));
    open_url_action_ = make(QStringLiteral("打开 URL(&U)…"), QKeySequence(QStringLiteral("Ctrl+U")),
                            [this] { show_url_dialog(); });
    open_url_action_->setIcon(make_icon(Icon::OpenUrl));
    open_url_action_->setToolTip(QStringLiteral("打开网络地址 (Ctrl+U)"));
    library_action_ = make(QStringLiteral("影视窗口(&V)"), QKeySequence(), [this] { show_library(); });
    library_action_->setIcon(make_icon(Icon::PlayCircle));
    // 控制栏最左边的「影视」：把影视窗口拿到前面接着选（边看边选，正在放的不停）
    back_action_ = make(QStringLiteral("影视"), QKeySequence(), [this] { show_library(); });
    back_action_->setIcon(make_icon(Icon::Episodes));
    back_action_->setToolTip(QStringLiteral("打开影视窗口接着选（正在放的不停）"));
    next_episode_action_ = make(QStringLiteral("下一集"), QKeySequence(), [this] { show_neighbor(1); });
    next_episode_action_->setIcon(make_icon(Icon::NextEpisode));
    next_episode_action_->setToolTip(QStringLiteral("下一集 (PageDown)"));
    episodes_action_ = make(QStringLiteral("选集(&E)…"), QKeySequence(), [this] { show_episode_list(); });
    episodes_action_->setIcon(make_icon(Icon::Episodes));
    episodes_action_->setToolTip(QStringLiteral("选集"));
    switch_source_action_ = make(QStringLiteral("换源(&H)…"), QKeySequence(), [this] {
        if (live_) {
            switch_live_line();  // 直播：换这个频道的下一条线路
        } else if (episode_) {
            show_switch_source(*episode_, episode_position_);  // 集数对上了从现在的位置接着放
        }
    });
    switch_source_action_->setIcon(make_icon(Icon::SwitchSource));
    switch_source_action_->setToolTip(QStringLiteral("换源：换个视频源放这一集（卡、打不开时用）"));
    skip_action_ = make(QStringLiteral("跳过片头片尾(&T)…"), QKeySequence(), [this] { show_skip_settings(); });
    skip_action_->setToolTip(QStringLiteral("这部剧的片头、片尾有多长：以后每集自动跳过（只存在这台电脑上）"));
    close_action_ = make(QStringLiteral("关闭(&C)"), QKeySequence(QStringLiteral("Ctrl+W")), [this] {
        if (image_mode()) {
            close_image();
        } else {
            controller_->close();
        }
    });
    quit_action_ = make(QStringLiteral("退出(&X)"), QKeySequence(QStringLiteral("Ctrl+Q")), [this] { request_quit(); });
    settings_action_ = make(QStringLiteral("设置(&T)…"), QKeySequence(QStringLiteral("Ctrl+,")), [this] { show_settings(); });
    settings_action_->setIcon(make_icon(Icon::Settings));
    // 截图类功能的动作由截图控制器提供；挂到窗口上，全局快捷键被别的程序占用时在播放器里按也有效
    for (int i = 0; i < kHotkeyActionCount; ++i) {
        addAction(screenshot_->action(static_cast<HotkeyAction>(i)));
    }

    play_pause_action_ = make(QStringLiteral("播放"), QKeySequence(Qt::Key_Space), [this] { toggle_pause(); });
    stop_action_ = make(QStringLiteral("停止(&S)"), QKeySequence(QStringLiteral("S")), [this] { stop(); });
    stop_action_->setIcon(make_icon(Icon::Stop));
    stop_action_->setToolTip(QStringLiteral("停止 (S)"));
    back_short_action_ = make(QStringLiteral("后退 10 秒"), QKeySequence(Qt::Key_Left),
                              [this] { seek_by(-kSeekShortStep); });
    back_short_action_->setIcon(make_icon(Icon::SkipBack));
    back_short_action_->setToolTip(QStringLiteral("后退 10 秒 (←)"));
    forward_short_action_ = make(QStringLiteral("前进 10 秒"), QKeySequence(Qt::Key_Right),
                                 [this] { seek_by(kSeekShortStep); });
    forward_short_action_->setIcon(make_icon(Icon::SkipForward));
    forward_short_action_->setToolTip(QStringLiteral("前进 10 秒 (→)"));
    back_long_action_ = make(QStringLiteral("后退 1 分钟"), QKeySequence(QStringLiteral("Ctrl+Left")),
                             [this] { seek_by(-kSeekLongStep); });
    forward_long_action_ = make(QStringLiteral("前进 1 分钟"), QKeySequence(QStringLiteral("Ctrl+Right")),
                                [this] { seek_by(kSeekLongStep); });
    loop_action_ = make(QStringLiteral("循环播放(&L)"), QKeySequence(QStringLiteral("Ctrl+L")),
                        [this](bool on) { toggle_loop(on); });
    loop_action_->setCheckable(true);
    loop_action_->setIcon(make_icon(Icon::Loop));
    loop_action_->setToolTip(QStringLiteral("循环播放 (Ctrl+L)"));

    volume_up_action_ = make(QStringLiteral("音量 +"), QKeySequence(Qt::Key_Up), [this] { change_volume(kVolumeStep); });
    volume_down_action_ = make(QStringLiteral("音量 -"), QKeySequence(Qt::Key_Down),
                               [this] { change_volume(-kVolumeStep); });
    mute_action_ = make(QStringLiteral("静音(&M)"), QKeySequence(QStringLiteral("M")), [this] { toggle_mute(); });
    mute_action_->setCheckable(true);

    fullscreen_action_ = make(QStringLiteral("全屏(&F)"), QKeySequence(), [this] { toggle_fullscreen(); });
    fullscreen_action_->setShortcuts({QKeySequence(Qt::Key_F11), QKeySequence(QStringLiteral("F"))});
    fullscreen_action_->setIcon(make_icon(Icon::Fullscreen));
    fullscreen_action_->setToolTip(QStringLiteral("全屏 (F / 双击画面)"));
    mini_mode_action_ = make(QStringLiteral("小屏摸鱼(&M)"), QKeySequence(QStringLiteral("P")),
                             [this] { toggle_mini_mode(); });
    mini_mode_action_->setCheckable(true);
    mini_mode_action_->setIcon(make_icon(Icon::MiniMode));
    mini_mode_action_->setToolTip(QStringLiteral("小屏摸鱼：置顶、隐藏任务栏，鼠标移入播放、移走全透明暂停 (P)"));
    quality_standard_action_ = make(QStringLiteral("标准原画（双三次放大 + 色度对齐）"), QKeySequence(), [this] {
        set_quality_mode(VideoWidget::QualityMode::Standard);
    });
    quality_standard_action_->setCheckable(true);
    quality_sharp_action_ = make(QStringLiteral("清晰锐化（推荐，CAS 自适应锐化）"), QKeySequence(), [this] {
        set_quality_mode(VideoWidget::QualityMode::Sharp);
    });
    quality_sharp_action_->setCheckable(true);
    quality_vivid_action_ = make(QStringLiteral("超清增强（更强锐化 + 色彩通透）"), QKeySequence(), [this] {
        set_quality_mode(VideoWidget::QualityMode::Vivid);
    });
    quality_vivid_action_->setCheckable(true);
    media_info_action_ = make(QStringLiteral("媒体信息(&I)…"), QKeySequence(QStringLiteral("Ctrl+I")),
                              [this] { image_mode() ? show_image_info() : show_media_info(); });
    media_info_action_->setIcon(make_icon(Icon::Info));

    // ---- 同一文件夹的上一个 / 下一个（视频、音频、图片都算）----
    // 播放时 ←/→ 是快退快进，所以平时只用 PageUp/PageDown；看图时 ←/→ 也用来翻页（见 update_actions）
    prev_item_action_ = make(QStringLiteral("上一个文件"), QKeySequence(Qt::Key_PageUp), [this] { show_neighbor(-1); });
    prev_item_action_->setIcon(make_icon(Icon::Previous));
    next_item_action_ = make(QStringLiteral("下一个文件"), QKeySequence(Qt::Key_PageDown), [this] { show_neighbor(1); });
    next_item_action_->setIcon(make_icon(Icon::Next));
    reveal_action_ = make(QStringLiteral("在文件夹中显示"), QKeySequence(), [this] {
        if (const QString file = current_local_file(); !file.isEmpty()) {
            reveal_in_explorer(file);
        }
    });

    // ---- 看图 ----
    zoom_in_action_ = make(QStringLiteral("放大"), QKeySequence(), [this] { image_view_->zoom_in(); });
    zoom_in_action_->setShortcuts({QKeySequence(Qt::Key_Plus), QKeySequence(Qt::Key_Equal), QKeySequence::ZoomIn});
    zoom_in_action_->setIcon(make_icon(Icon::ZoomIn));
    zoom_in_action_->setToolTip(QStringLiteral("放大 (+ / 滚轮)"));
    zoom_out_action_ = make(QStringLiteral("缩小"), QKeySequence(), [this] { image_view_->zoom_out(); });
    zoom_out_action_->setShortcuts({QKeySequence(Qt::Key_Minus), QKeySequence::ZoomOut});
    zoom_out_action_->setIcon(make_icon(Icon::ZoomOut));
    zoom_out_action_->setToolTip(QStringLiteral("缩小 (- / 滚轮)"));
    zoom_fit_action_ = make(QStringLiteral("适应窗口"), QKeySequence(), [this] { image_view_->fit_to_window(); });
    zoom_fit_action_->setShortcuts({QKeySequence(Qt::Key_0), QKeySequence(QStringLiteral("Ctrl+0"))});
    zoom_fit_action_->setIcon(make_icon(Icon::FitWindow));
    zoom_fit_action_->setToolTip(QStringLiteral("适应窗口 (0)"));
    zoom_actual_action_ = make(QStringLiteral("原始大小 (100%)"), QKeySequence(Qt::Key_1),
                               [this] { image_view_->show_actual_size(); });
    zoom_actual_action_->setIcon(make_icon(Icon::ActualSize));
    zoom_actual_action_->setToolTip(QStringLiteral("原始大小 100% (1)"));
    rotate_left_action_ = make(QStringLiteral("向左旋转"), QKeySequence(QStringLiteral("Shift+R")), [this] {
        image_view_->rotate(-1);
        osd_->show_message(QStringLiteral("向左旋转 90°（只是看，不改文件）"));
    });
    rotate_left_action_->setIcon(make_icon(Icon::RotateLeft));
    rotate_left_action_->setToolTip(QStringLiteral("向左旋转 (Shift+R)"));
    rotate_right_action_ = make(QStringLiteral("向右旋转"), QKeySequence(QStringLiteral("R")), [this] {
        image_view_->rotate(1);
        osd_->show_message(QStringLiteral("向右旋转 90°（只是看，不改文件）"));
    });
    rotate_right_action_->setIcon(make_icon(Icon::RotateRight));
    rotate_right_action_->setToolTip(QStringLiteral("向右旋转 (R)"));
    copy_image_action_ = make(QStringLiteral("复制图片"), QKeySequence::Copy, [this] {
        copy_image_to_clipboard(image_view_->displayed_image());
        osd_->show_message(QStringLiteral("已复制图片"));
    });
    copy_image_action_->setIcon(make_icon(Icon::Copy));
    copy_image_action_->setToolTip(QStringLiteral("复制图片 (Ctrl+C)"));
    // 标注：在截图那套编辑窗口里打开当前看到的图（已按旋转转好），画完可以复制、另存、贴图、识字
    edit_image_action_ = make(QStringLiteral("标注…"), QKeySequence(QStringLiteral("E")), [this] {
        screenshot_->edit_image(image_view_->displayed_image(), image_name_);
    });
    edit_image_action_->setIcon(make_icon(Icon::Pen));
    edit_image_action_->setToolTip(QStringLiteral("标注、识字、贴图 (E)"));
    delete_image_action_ = make(QStringLiteral("删除（移到回收站）"), QKeySequence(QKeySequence::Delete),
                                [this] { delete_current_image(); });
    delete_image_action_->setIcon(make_icon(Icon::Delete));
    delete_image_action_->setToolTip(QStringLiteral("删除，移到回收站 (Delete)"));

    // ---- 加密 ----
    encrypt_files_action_ = make(QStringLiteral("加密文件(&E)…"), QKeySequence(), [this] { show_encrypt_dialog({}); });
    encrypt_files_action_->setIcon(make_icon(Icon::Lock));
    encrypt_current_action_ = make(QStringLiteral("加密当前文件(&C)…"), QKeySequence(), [this] {
        if (const QString file = current_local_file(); !file.isEmpty()) {
            show_encrypt_dialog({file});
        }
    });
    share_current_action_ = make(QStringLiteral("分享当前文件(&S)…"), QKeySequence(), [this] { share_current(); });
    share_current_action_->setIcon(make_icon(Icon::Share));
    decrypt_save_action_ = make(QStringLiteral("解密另存为(&D)…"), QKeySequence(), [this] { decrypt_save_as(); });
    vault_window_action_ = make(QStringLiteral("我的加密文件(&M)…"), QKeySequence(), [this] { show_vault_window(); });
    vault_window_action_->setIcon(make_icon(Icon::Key));
    share_link_action_ = make(QStringLiteral("打开分享链接(&L)…"), QKeySequence(), [this] { show_share_link_dialog(); });
    share_link_action_->setIcon(make_icon(Icon::Link));
    account_action_ = make(QStringLiteral("账号(&A)…"), QKeySequence(), [this] { show_account(); });
    account_action_->setIcon(make_icon(Icon::User));
#if defined(MP_LAN_BRIDGE)
    lan_bridge_window_action_ =
        make(QStringLiteral("局域网互通（键鼠/剪贴板/共享屏幕）…"), QKeySequence(), [this] { show_lan_bridge_window(); });
    lan_bridge_window_action_->setIcon(make_icon(Icon::Link));

    lan_bridge_screen_action_ =
        make(QStringLiteral("查看对方屏幕（远程控屏）…"), QKeySequence(), [this] {
            if (lan_bridge_ != nullptr) {
                lan_bridge_->open_remote_screen(this);
            }
        });
    lan_bridge_screen_action_->setIcon(make_icon(Icon::Screen));

    lan_bridge_enable_action_ = new QAction(QStringLiteral("启用局域网互通"), this);
    lan_bridge_enable_action_->setCheckable(true);
    lan_bridge_enable_action_->setChecked(lan_bridge_ != nullptr && lan_bridge_->enabled());
    connect(lan_bridge_enable_action_, &QAction::triggered, this, [this](bool on) {
        if (lan_bridge_ != nullptr) {
            lan_bridge_->set_enabled(on);
        }
    });

    lan_bridge_toggle_action_ =
        make(QStringLiteral("切换控制权 (Ctrl+Alt+S)"), QKeySequence(), [this] {
            if (lan_bridge_ != nullptr) {
                lan_bridge_->toggle_remote();
            }
        });
    lan_bridge_local_action_ =
        make(QStringLiteral("强制回切本地 (Ctrl+Alt+Esc)"), QKeySequence(), [this] {
            if (lan_bridge_ != nullptr) {
                lan_bridge_->force_local();
            }
        });
    update_lan_bridge_actions();
#endif
#if defined(__APPLE__)
    mac_permissions_action_ =
        make(QStringLiteral("系统权限检测与引导…"), QKeySequence(), [this] {
            show_settings(SettingsPage::Permissions, true);
            mac_activate_app();
        });
    mac_permissions_action_->setIcon(make_icon(Icon::Lock));
    const MacPermissionState init_perms = mac_query_permissions();
    mac_permissions_action_->setText((init_perms.accessibility && init_perms.screen_recording)
                                         ? QStringLiteral("系统权限检测（已全部就绪）…")
                                         : QStringLiteral("系统权限检测（有未授权项！）…"));
#endif
}

void MainWindow::create_menus() {
    QMenu* file_menu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    file_menu->addAction(open_file_action_);
    file_menu->addAction(open_url_action_);
    file_menu->addAction(library_action_);
    recent_menu_ = file_menu->addMenu(QStringLiteral("最近打开(&R)"));
    recent_menu_->setToolTipsVisible(true);
    file_menu->addSeparator();
    file_menu->addAction(reveal_action_);
    file_menu->addAction(delete_image_action_);
    file_menu->addSeparator();
    file_menu->addAction(close_action_);
    file_menu->addSeparator();
    file_menu->addAction(settings_action_);
    file_menu->addSeparator();
    file_menu->addAction(quit_action_);

    QMenu* play_menu = menuBar()->addMenu(QStringLiteral("播放(&P)"));
    play_menu->addAction(play_pause_action_);
    play_menu->addAction(stop_action_);
    play_menu->addSeparator();
    play_menu->addAction(back_short_action_);
    play_menu->addAction(forward_short_action_);
    play_menu->addAction(back_long_action_);
    play_menu->addAction(forward_long_action_);
    play_menu->addSeparator();
    play_menu->addAction(loop_action_);

    QMenu* audio_menu = menuBar()->addMenu(QStringLiteral("音频(&A)"));
    audio_menu->addAction(volume_up_action_);
    audio_menu->addAction(volume_down_action_);
    audio_menu->addAction(mute_action_);

    QMenu* view_menu = menuBar()->addMenu(QStringLiteral("查看(&V)"));
    view_menu->addAction(prev_item_action_);
    view_menu->addAction(next_item_action_);
    view_menu->addAction(episodes_action_);
    view_menu->addAction(switch_source_action_);
    view_menu->addAction(skip_action_);
    view_menu->addSeparator();
    view_menu->addAction(zoom_in_action_);
    view_menu->addAction(zoom_out_action_);
    view_menu->addAction(zoom_fit_action_);
    view_menu->addAction(zoom_actual_action_);
    view_menu->addAction(rotate_left_action_);
    view_menu->addAction(rotate_right_action_);
    view_menu->addSeparator();
    view_menu->addAction(copy_image_action_);
    view_menu->addAction(edit_image_action_);
    view_menu->addSeparator();
    QMenu* quality_menu = view_menu->addMenu(QStringLiteral("画质增强(&Q)"));
    populate_quality_menu(quality_menu);
    view_menu->addAction(mini_mode_action_);
    view_menu->addAction(screenshot_->action(HotkeyAction::ClosePlayer));
    view_menu->addAction(screenshot_->action(HotkeyAction::BossKey));
    view_menu->addAction(fullscreen_action_);
    view_menu->addAction(media_info_action_);

    QMenu* vault_menu = menuBar()->addMenu(QStringLiteral("加密(&E)"));
    vault_menu->addAction(encrypt_files_action_);
    vault_menu->addAction(encrypt_current_action_);
    vault_menu->addAction(share_current_action_);
    vault_menu->addAction(decrypt_save_action_);
    vault_menu->addSeparator();
    vault_menu->addAction(vault_window_action_);
    vault_menu->addAction(share_link_action_);
    vault_menu->addSeparator();
    vault_menu->addAction(account_action_);

    QMenu* record_menu = menuBar()->addMenu(QStringLiteral("录制(&R)"));
    record_menu->addAction(recording_->record_screen_action());
    record_menu->addAction(recording_->record_audio_action());
    record_menu->addSeparator();
    record_menu->addAction(recording_->stop_action());

    QMenu* capture_menu = menuBar()->addMenu(QStringLiteral("截图(&C)"));
    capture_menu->addAction(screenshot_->action(HotkeyAction::Capture));
    capture_menu->addAction(screenshot_->action(HotkeyAction::CaptureScreen));
    capture_menu->addAction(screenshot_->action(HotkeyAction::CaptureWindow));
    capture_menu->addSeparator();
    capture_menu->addAction(screenshot_->action(HotkeyAction::Ocr));
    capture_menu->addAction(screenshot_->action(HotkeyAction::Translate));
    capture_menu->addAction(screenshot_->action(HotkeyAction::LongCapture));
    capture_menu->addAction(screenshot_->action(HotkeyAction::RecordGif));
    capture_menu->addSeparator();
    capture_menu->addAction(screenshot_->action(HotkeyAction::Pin));
    capture_menu->addAction(screenshot_->close_pins_action());
    capture_menu->addAction(screenshot_->action(HotkeyAction::History));
    capture_menu->addSeparator();
    capture_menu->addAction(settings_action_);

#if defined(MP_LAN_BRIDGE)
    QMenu* bridge_menu = menuBar()->addMenu(QStringLiteral("互通(&L)"));
    bridge_menu->addAction(lan_bridge_window_action_);
    bridge_menu->addAction(lan_bridge_screen_action_);
    bridge_menu->addSeparator();
    bridge_menu->addAction(lan_bridge_enable_action_);
    bridge_menu->addAction(lan_bridge_toggle_action_);
    bridge_menu->addAction(lan_bridge_local_action_);
#if defined(__APPLE__)
    bridge_menu->addSeparator();
    bridge_menu->addAction(mac_permissions_action_);
#endif
#endif

    QMenu* help_menu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    QAction* shortcuts = help_menu->addAction(QStringLiteral("快捷键(&K)"), this, &MainWindow::show_shortcuts);
    // F1 默认是全局截图快捷键（和 PixPin、Snipaste 一样），快捷键一览改用 Shift+F1
    shortcuts->setShortcut(QKeySequence(QStringLiteral("Shift+F1")));
#if defined(__APPLE__)
    if (mac_permissions_action_ != nullptr) {
        help_menu->addAction(mac_permissions_action_);
    }
#endif
    update_action_ = help_menu->addAction(QStringLiteral("检查更新(&U)…"), this, &MainWindow::check_for_updates);
    help_menu->addAction(QStringLiteral("关于(&A)"), this, &MainWindow::show_about);
}

void MainWindow::create_tray_menu() {
    auto* menu = new QMenu(this);
    menu->addAction(screenshot_->action(HotkeyAction::Capture));
    menu->addAction(screenshot_->action(HotkeyAction::Ocr));
    menu->addAction(screenshot_->action(HotkeyAction::Translate));
    menu->addAction(screenshot_->action(HotkeyAction::LongCapture));
    menu->addAction(screenshot_->action(HotkeyAction::RecordGif));
    menu->addSeparator();
    menu->addAction(screenshot_->action(HotkeyAction::Pin));
    menu->addAction(screenshot_->close_pins_action());
    menu->addAction(screenshot_->action(HotkeyAction::History));
    menu->addSeparator();
    menu->addAction(recording_->record_screen_action());
    menu->addAction(recording_->record_audio_action());
    menu->addAction(recording_->stop_action());
    menu->addSeparator();
#if defined(MP_LAN_BRIDGE)
    menu->addAction(lan_bridge_window_action_);
    menu->addAction(lan_bridge_screen_action_);
    menu->addAction(lan_bridge_toggle_action_);
    menu->addAction(lan_bridge_enable_action_);
    menu->addSeparator();
#endif
    QAction* show = menu->addAction(app_icon(), QStringLiteral("显示主窗口(&W)"), this, &MainWindow::show_from_tray);
    menu->setDefaultAction(show);  // 加粗显示：单击托盘图标做的就是这个
    menu->addAction(mini_mode_action_);
    menu->addAction(screenshot_->action(HotkeyAction::ClosePlayer));
    menu->addAction(screenshot_->action(HotkeyAction::BossKey));
    menu->addAction(settings_action_);
#if defined(__APPLE__)
    if (mac_permissions_action_ != nullptr) {
        menu->addAction(mac_permissions_action_);
    }
#endif
    menu->addSeparator();
    menu->addAction(quit_action_);
    tray_->set_menu(menu);
    connect(tray_, &TrayIcon::activated, this, &MainWindow::show_from_tray);
}

QFrame* MainWindow::create_control_bar() {
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("controlBar"));
    auto* bar_layout = new QVBoxLayout(bar);
    bar_layout->setContentsMargins(14, 6, 14, 10);
    bar_layout->setSpacing(0);

    // ---- 播放：进度条 + 按钮 ----
    playback_controls_ = new QWidget(bar);
    auto* layout = new QVBoxLayout(playback_controls_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    bar_layout->addWidget(playback_controls_);

    // 进度条：单位毫秒；拖动时只预览时间，松手才跳转
    seek_slider_ = new FlatSlider(bar);
    seek_slider_->set_wheel_enabled(false);
    seek_slider_->set_hover_text([](int value_ms) { return time_text(value_ms / 1000.0); });
    connect(seek_slider_, &FlatSlider::released, this, [this](int value_ms) { controller_->seek(value_ms / 1000.0); });
    connect(seek_slider_, &QSlider::valueChanged, this, [this](int value_ms) {
        if (seek_slider_->dragging()) {
            update_time_label(value_ms / 1000.0);
        }
    });
    layout->addWidget(seek_slider_);

    auto* row = new QHBoxLayout();
    row->setSpacing(4);
    back_button_ = make_button(back_action_, bar);
    back_button_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);  // 图标 + "影视"：只有图标不好认
    back_button_->hide();
    row->addWidget(back_button_);
    play_button_ = make_button(play_pause_action_, bar, 18);
    play_button_->setObjectName(QStringLiteral("playButton"));
    play_button_->setFixedSize(38, 38);
    row->addWidget(play_button_);
    row->addSpacing(6);
    row->addWidget(make_button(back_short_action_, bar));
    row->addWidget(make_button(forward_short_action_, bar));
    row->addWidget(make_button(stop_action_, bar));
    // 看视频源的剧集时控制栏换成视频网站的样子："下一集"挨着播放按钮，"选集""换源"顶替右边的"打开文件""打开网址"
    // （这时用不上它们，菜单和 Ctrl+O 照样能打开）。只比平时多一个按钮宽，窗口缩到最窄时时间也不会被挤掉
    next_episode_button_ = make_button(next_episode_action_, bar);
    next_episode_button_->hide();
    row->addWidget(next_episode_button_);
    row->addSpacing(10);

    time_label_ = new QLabel(bar);
    time_label_->setObjectName(QStringLiteral("timeLabel"));
    time_label_->setCursor(Qt::PointingHandCursor);
    time_label_->setToolTip(QStringLiteral("点击切换：已播放 / 剩余时间"));
    row->addWidget(time_label_);
    row->addStretch(1);

    open_buttons_ = new QWidget(bar);
    auto* open_row = new QHBoxLayout(open_buttons_);
    open_row->setContentsMargins(0, 0, 0, 0);
    open_row->setSpacing(row->spacing());
    open_row->addWidget(make_button(open_file_action_, open_buttons_));
    open_row->addWidget(make_button(open_url_action_, open_buttons_));
    row->addWidget(open_buttons_);
    // 「换源」放在「选集」左边：⇄ 和右边「循环」的箭头长得像，挨着容易点错
    switch_source_button_ = make_button(switch_source_action_, bar);
    switch_source_button_->hide();
    row->addWidget(switch_source_button_);
    episodes_button_ = make_button(episodes_action_, bar);
    episodes_button_->hide();
    row->addWidget(episodes_button_);
    row->addWidget(make_button(loop_action_, bar));
    row->addSpacing(8);
    row->addWidget(make_button(mute_action_, bar));

    volume_slider_ = new FlatSlider(bar);
    volume_slider_->setRange(0, 100);
    // 滚轮一格 = 5%（Qt 每格滚 singleStep×行数，但不超过 pageStep）
    volume_slider_->setSingleStep(kVolumeStep);
    volume_slider_->setPageStep(kVolumeStep);
    volume_slider_->setFixedWidth(100);
    volume_slider_->setToolTip(QStringLiteral("音量 (↑ / ↓ / 滚轮)"));
    connect(volume_slider_, &QSlider::valueChanged, this, [this](int value) {
        volume_override_ = false;  // 界面上调过了，退出时按用户的选择保存（读设置时会重新标记）
        controller_->set_volume(value);
        if (controller_->muted() && value > 0) {
            controller_->set_muted(false);  // 调音量视为取消静音
        }
        update_volume_ui();
    });
    row->addWidget(volume_slider_);
    volume_label_ = new QLabel(bar);
    volume_label_->setObjectName(QStringLiteral("volumeLabel"));
    volume_label_->setMinimumWidth(volume_label_->fontMetrics().horizontalAdvance(QStringLiteral("100%")) + 6);
    row->addWidget(volume_label_);
    row->addSpacing(4);
    row->addWidget(make_button(mini_mode_action_, bar));
    row->addWidget(make_button(fullscreen_action_, bar));
    layout->addLayout(row);

    // ---- 看图：翻页、缩放、旋转、复制、标注、删除 ----
    image_controls_ = new QWidget(bar);
    auto* image_row = new QHBoxLayout(image_controls_);
    image_row->setContentsMargins(0, 4, 0, 0);
    image_row->setSpacing(4);
    const auto add_group = [this, image_row](std::initializer_list<QAction*> actions) {
        for (QAction* action : actions) {
            image_row->addWidget(make_button(action, image_controls_));
        }
        image_row->addSpacing(10);
    };
    add_group({prev_item_action_, next_item_action_});
    add_group({zoom_out_action_, zoom_in_action_, zoom_fit_action_, zoom_actual_action_});
    add_group({rotate_left_action_, rotate_right_action_});
    add_group({copy_image_action_, edit_image_action_, delete_image_action_});
    image_info_label_ = new QLabel(image_controls_);
    image_info_label_->setObjectName(QStringLiteral("timeLabel"));  // 和播放时间同一种样式
    image_row->addWidget(image_info_label_);
    image_row->addStretch(1);
    image_row->addWidget(make_button(open_file_action_, image_controls_));
    image_row->addSpacing(4);
    image_row->addWidget(make_button(mini_mode_action_, image_controls_));
    image_row->addWidget(make_button(fullscreen_action_, image_controls_));
    bar_layout->addWidget(image_controls_);
    image_controls_->hide();
    return bar;
}

void MainWindow::connect_controller() {
    connect(controller_, &PlayerController::opening_started, this, &MainWindow::on_opening_started);
    connect(controller_, &PlayerController::open_failed, this, &MainWindow::on_open_failed);
    connect(controller_, &PlayerController::open_canceled, this, [this] {
        episode_ads_.reset();
        update_status_overlay();
        osd_->show_message(QStringLiteral("已取消打开"));
    });
    connect(controller_, &PlayerController::media_opened, this, &MainWindow::on_media_opened);
    connect(controller_, &PlayerController::media_closed, this, &MainWindow::on_media_closed);
    connect(controller_, &PlayerController::state_changed, this, &MainWindow::on_state_changed);
    connect(controller_, &PlayerController::position_changed, this, &MainWindow::on_position_changed);
    // 缓存进度：网络点播才有（本地文件、直播是 NaN，不画）
    connect(controller_, &PlayerController::buffered_changed, this, [this](double seconds) {
        const int ms = std::isfinite(seconds) ? static_cast<int>(seconds * 1000.0) : -1;
        seek_slider_->set_buffered(ms);
        mini_seek_slider_->set_buffered(ms);
        if (mini_progress_line_ != nullptr) {
            const int range = mini_seek_slider_->maximum();
            mini_progress_line_->set_buffered((ms > 0 && range > 0) ? static_cast<double>(ms) / range : 0.0);
        }
    });
    connect(controller_, &PlayerController::buffering_changed, this, [this] { update_status_overlay(); });
    connect(controller_, &PlayerController::playback_finished, this, [this] {
        if (episode_) {
            // 视频源的剧集放完了：记成"看完了"，有下一集就接着放（循环播放时不会走到这里）
            if (episode_duration_ > 0.0) {
                episode_position_ = episode_duration_;
            }
            save_episode_progress(true);
            if (!options_.auto_exit && play_neighbor_episode(1)) {
                return;
            }
        }
        osd_->show_message(episode_ ? QStringLiteral("已经是最后一集了，按空格从头播放")
                                    : QStringLiteral("播放结束，按空格从头播放"),
                           kOsdLongMs);
        if (options_.auto_exit) {
            QApplication::exit(0);
        }
    });
}

// ============================================================================
// 打开
// ============================================================================

void MainWindow::open_source(const QString& source, double start_seconds) {
    const QString trimmed = source.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    cancel_unlock(false);  // 还在等服务器给钥匙的那个加密文件不要了：以最后一次打开的为准
    episode_ads_.reset();  // 切到普通文件/网址时释放上一集的去广告器与分片预下载引用
    if (!isVisible() || isMinimized()) {
        show_player();
    }
    if (is_bili_episode_url(trimmed.toStdString())) {
        // B 站的一集（"最近打开"里点的）：打开时先换成真正的视频地址
        controller_->open(trimmed, start_seconds, {}, {}, &bili::resolve_play_url);
        return;
    }
    if (has_url_scheme(trimmed.toStdString())) {
        controller_->open(trimmed, start_seconds);  // 网络地址原样交给播放器
        return;
    }
    // 本地路径统一成 Windows 分隔符。图片在看图页里显示，不经过播放引擎
    const QString path = QDir::toNativeSeparators(trimmed);
    switch (media_kind_of(path.toStdString())) {
        case MediaKind::Image:
            open_image(path);
            return;
        case MediaKind::Encrypted:
            open_encrypted(path, start_seconds);
            return;
        default:
            controller_->open(path, start_seconds);
            return;
    }
}

void MainWindow::show_open_dialog() {
    const QString video = patterns(video_extensions());
    const QString audio = patterns(audio_extensions());
    const QString image = patterns(image_extensions());
    const QString filter =
        QStringLiteral("所有支持的文件 (%1 %2 %3 *.stpenc);;视频 (%1);;音频 (%2);;图片 (%3);;%4;;所有文件 (*)")
            .arg(video, audio, image, kEncryptedFilter);
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("打开文件"), last_directory_, filter);
    if (!path.isEmpty()) {
        open_source(path);
    }
}

// ============================================================================
// 视频源
// ============================================================================

void MainWindow::ensure_library_page() {
#if defined(MP_VIDEO_SOURCES)
    if (library_page_ != nullptr) {
        return;
    }
    if (cms_ == nullptr) {
        cms_ = new CmsClient(this);
    }
    // 单独的顶层窗口（没有父窗口：和播放窗口各管各的前后，任务栏上各一个按钮），主窗口析构时删
    library_page_ = new LibraryWindow(*cms_, nullptr);
    library_page_->setWindowTitle(QStringLiteral("%1 影视").arg(kAppName));
    library_page_->setWindowIcon(windowIcon());
    // 点开一集：播放窗口弹到前面放（影视窗口不动，接着选）；再点别的集就在同一个播放窗口里换
    connect(library_page_, &LibraryWindow::play_requested, this, [this](const EpisodePlay& play) {
        show_player();
        play_episode(play);
    });
    // 关掉影视窗口：还在看剧就只是收起来；播放窗口也没开着，就和点播放窗口的关闭一样（进托盘或退出）
    connect(library_page_, &LibraryWindow::closed, this, [this] {
        if (cms_ != nullptr) {
            cms_->clear_memory_cache();
        }
        if (!isVisible() && !(resident_ && AppSettings::load().close_to_tray)) {
            request_quit();
        } else if (!isVisible() && idle()) {
            trim_process_memory();
        }
    });
    connect(library_page_, &LibraryWindow::manage_sources_requested, this,
            [this] { show_settings(SettingsPage::VideoSources); });
    // 点了一个直播频道：和剧集一样，播放窗口弹到前面放
    connect(library_page_, &LibraryWindow::live_requested, this, [this](const LivePlay& play) {
        show_player();
        play_live(play);
    });
    connect(library_page_, &LibraryWindow::manage_lives_requested, this,
            [this] { show_settings(SettingsPage::LiveSources); });
    // 切回影视页时顺便同步一下（另一台电脑上可能刚看过）；太频繁的由 VideoSync 自己合并
    connect(library_page_, &LibraryWindow::refresh_requested, this, [this] { sync_->sync_later(kSyncSoonMs); });
    connect(library_page_, &LibraryWindow::account_requested, this, &MainWindow::show_account);
    library_page_->set_sync_status(sync_->status());
    // 影视页右上角「☰」：菜单栏那几个菜单（同一批，快捷键不变）。逛的时候菜单栏藏着，从这里点
    if (more_menu_ == nullptr) {
        more_menu_ = new QMenu(this);
        for (QAction* menu : menuBar()->actions()) {
            more_menu_->addAction(menu);
        }
    }
    library_page_->set_more_menu(more_menu_);
#endif
}

// 控制栏左边的「影视」跟着有没有视频源走（影视窗口里的菜单在它右上角的「☰」）
void MainWindow::update_chrome() { back_button_->setVisible(library_action_->isVisible()); }

bool MainWindow::library_available() const {
#if defined(MP_VIDEO_SOURCES)
    return std::ranges::any_of(load_video_sources(), &VideoSource::enabled) ||
           std::ranges::any_of(load_live_sources(), &LiveSource::enabled);
#else
    return false;
#endif
}

bool MainWindow::show_initial(bool has_input) {
    if (!has_input && library_available()) {
        show_library();
        return false;
    }
    show();
    return true;
}

void MainWindow::show_player() {
    clear_boss_hidden_state();
    if (mini_mode_) {
        if (isMinimized() || !isVisible()) {
            showNormal();
        }
        apply_window_topmost(true);
        mini_hover_poll_timer_.start();
        sync_mini_hover(true);
        apply_mini_window_overlay_style(true);
        return;
    }
    if (isMinimized()) {
        showNormal();
    } else {
        show();
    }
    raise();
    activateWindow();
}

bool MainWindow::idle() const { return !controller_->has_media() && !image_mode(); }

void MainWindow::show_idle_page() { stack_->setCurrentWidget(start_page_); }

// 把影视窗口拿到前面（藏着、最小化了都要出来）。正在放的不停：边看边选
void MainWindow::show_library() {
#if defined(MP_VIDEO_SOURCES)
    clear_boss_hidden_state();
    ensure_library_page();
    if (library_page_->isMinimized()) {
        library_page_->showNormal();
    } else {
        library_page_->show();
    }
    library_page_->raise();
    library_page_->activateWindow();
#endif
}

void MainWindow::update_library_action() {
#if defined(MP_VIDEO_SOURCES)
    // 没配置视频源、直播源的人看不到这个功能；在设置里加了以后，菜单里的「影视窗口」才出现
    library_action_->setVisible(library_available());
#else
    library_action_->setVisible(false);  // 编译时关掉了视频源功能（MP_ENABLE_VIDEO_SOURCES=OFF）
#endif
    if (back_button_ != nullptr) {
        update_chrome();  // 「返回」跟着视频源有没有走
    }
}

void MainWindow::play_episode(const EpisodePlay& play) {
    const QString url = episode_url(play);
    if (url.isEmpty()) {
        return;
    }
    pending_live_.reset();  // 正在打开的直播频道不要了：以最后点的为准
    // 先记下再打开：打开过程中的提示、打不开时的说明都要用它显示剧名（打开成功后在 on_media_opened 里转正）
    pending_episode_ = play;
#if defined(MP_VIDEO_SOURCES)
    // 跳过片头：从头放（或者从片头里面接着放）时直接从片头结束的地方开始；从中间接着看的不动。没设置就从头放
    const EpisodeSkip skip = load_episode_skip(play.video.name);
    pending_skipped_intro_ = skip.intro > 0.0 && play.start < skip.intro;
    if (pending_skipped_intro_) {
        pending_episode_->start = skip.intro;
    }
#endif
    // B 站的一集：真正的视频地址在打开的工作线程里才去取（两小时后过期，不能提前取好存着），
    // 播放中途过期了播放器自己会换新地址（见 SessionOptions::resolve）
    if (is_bili_episode_url(url.toStdString())) {
        cancel_unlock(false);
        episode_ads_.reset();
        controller_->open(url, pending_episode_->start, {}, {}, &bili::resolve_play_url);
        return;
    }
    // m3u8 剧集先去掉插播广告再交给播放器：广告分片的时间戳从头开始，放广告时进度会变成一两秒，
    // 那时按快进就会从头跳（见 media/hls_ad_filter.h）。列表在打开的工作线程里才下载、判断
    if (QUrl(url).path().endsWith(QStringLiteral(".m3u8"), Qt::CaseInsensitive)) {
        cancel_unlock(false);
        episode_ads_ = std::make_shared<HlsAdFilter>(url.toStdString());
        controller_->open(url, pending_episode_->start, episode_ads_, QStringLiteral("index.m3u8"));
        return;
    }
    episode_ads_.reset();
    open_source(url, pending_episode_->start);
}

void MainWindow::show_episode_list() {
#if defined(MP_VIDEO_SOURCES)
    if (live_) {
        // 直播的「频道」：叫出影视窗口的直播页、选中正在放的这个（边看边换台，正在放的不停）
        show_library();
        library_page_->show_live(*live_);
        return;
    }
    if (!episode_ || cms_ == nullptr) {
        return;
    }
    VideoDetailDialog dialog(*cms_, episode_->source, episode_->video, nullptr, this);
    dialog.mark_playing(episode_->line, episode_->episode);
    connect(&dialog, &VideoDetailDialog::play_requested, this, &MainWindow::play_episode);
    dialog.exec();
#endif
}

void MainWindow::show_skip_settings() {
#if defined(MP_VIDEO_SOURCES)
    if (!episode_) {
        return;
    }
    EpisodeSkipDialog dialog(episode_->video.name, episode_skip_, episode_position_, episode_duration_, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    episode_skip_ = dialog.skip();
    save_episode_skip(episode_->video.name, episode_skip_);
    outro_skipped_ = false;  // 改了片尾：这一集照新的算
    osd_->show_message(episode_skip_.empty()
                           ? QStringLiteral("这部剧不跳片头片尾了")
                           : QStringLiteral("已保存：片头 %1，片尾 %2（这部剧以后每集都跳）")
                                 .arg(qstr(format_duration(episode_skip_.intro)), qstr(format_duration(episode_skip_.outro))),
                       kOsdLongMs);
#endif
}

void MainWindow::maybe_skip_outro(double previous, double now) {
    // 前后两次位置差不到 3 秒才算"正常往前放"（拖进度条一下跳很远，不算）
    constexpr double kMaxStepSeconds = 3.0;
    if (!episode_ || outro_skipped_ || episode_skip_.outro <= 0.0 || episode_duration_ <= 0.0 || options_.auto_exit) {
        return;
    }
    const double line = episode_duration_ - episode_skip_.outro;
    if (!(previous < line && now >= line && now - previous < kMaxStepSeconds)) {
        return;
    }
    EpisodePlay next = *episode_;
    ++next.episode;
    if (next.current() == nullptr) {
        return;  // 最后一集：照常放完
    }
    outro_skipped_ = true;
    // 这一集记成看完了（继续观看从下一集开始），再放下一集（下一集照样跳片头）
    episode_position_ = episode_duration_;
    save_episode_progress(true);
    osd_->show_message(QStringLiteral("已跳过片尾，接着放下一集"), kOsdLongMs);
    play_neighbor_episode(1);
}

void MainWindow::show_switch_source(const EpisodePlay& play, double start) {
#if defined(MP_VIDEO_SOURCES)
    if (cms_ == nullptr) {
        return;
    }
    SwitchTarget target = switch_target_of(play);
    target.start = start;  // 正在放的：从现在的位置接着放；打不开的那一集：从它本来要开始的地方
    QList<VideoSource> enabled;
    for (const VideoSource& source : load_video_sources()) {
        if (source.enabled) {
            enabled << source;
        }
    }
    SourceSwitchDialog dialog(*cms_, enabled, target, this);
    connect(&dialog, &SourceSwitchDialog::play_requested, this, &MainWindow::play_episode);
    dialog.exec();
#else
    (void)play;
    (void)start;
#endif
}

bool MainWindow::play_neighbor_episode(int step) {
    if (!episode_) {
        return false;
    }
    EpisodePlay neighbor = *episode_;
    neighbor.episode += step;
    neighbor.start = 0.0;
    if (neighbor.current() == nullptr) {
        return false;
    }
    play_episode(neighbor);
    return true;
}

void MainWindow::save_episode_progress(bool force) {
    if (!episode_) {
        return;
    }
    if (!force && episode_saved_.isValid() && episode_saved_.elapsed() < kEpisodeSaveIntervalMs) {
        return;
    }
    episode_saved_.start();
    const CmsEpisode* item = episode_->current();
    WatchRecord record;
    record.source_id = episode_->source.id;
    record.video_id = episode_->video.id;
    record.name = episode_->video.name;
    record.pic = episode_->video.pic;
    record.line = episode_->line;
    record.episode = episode_->episode;
    record.episode_name = item != nullptr ? qstr(item->name) : QString();
    record.position = episode_position_;
    record.duration = episode_duration_;
    record_watch(record);
    // 看剧时进度记得很勤：攒一会儿再同步到账号，force（暂停、关掉、换集）时快一点
    sync_->sync_later(force ? kSyncSoonMs * 4 : kSyncProgressMs);
}

QString MainWindow::episode_title(const QString& source) const {
    const std::optional<EpisodePlay> play = episode_for(source);
    return play ? play->title() : QString();
}

std::optional<EpisodePlay> MainWindow::episode_for(const QString& source) const {
    for (const std::optional<EpisodePlay>* play : {&pending_episode_, &episode_}) {
        if (play->has_value() && episode_url(**play) == source) {
            return **play;
        }
    }
    return std::nullopt;
}

// ============================================================================
// 直播
// ============================================================================

void MainWindow::play_live(const LivePlay& play) {
    const QString url = play.url();
    if (url.isEmpty()) {
        return;
    }
    // 双击频道卡片会先来一次单击：同一个频道同一条线路正在放、正在开，就不重开
    if ((live_ && live_->url() == url && controller_->current_source() == url && !controller_->opening()) ||
        (pending_live_ && pending_live_->url() == url && controller_->opening())) {
        return;
    }
    pending_episode_.reset();  // 正在打开的剧集不要了：以最后点的为准
    pending_live_ = play;
    open_source(url);
}

void MainWindow::play_neighbor_channel(int step) {
    if (live_) {
        play_live(live_->neighbor(step));
    }
}

void MainWindow::switch_live_line() {
    if (!live_ || live_->line_count() <= 1) {
        return;
    }
    LivePlay next = *live_;
    next.line = (next.line + 1) % next.line_count();
    osd_->show_message(QStringLiteral("换到第 %1 / %2 条线路…").arg(next.line + 1).arg(next.line_count()));
    play_live(next);
}

QString MainWindow::live_title(const QString& source) const {
    for (const std::optional<LivePlay>* play : {&pending_live_, &live_}) {
        if (play->has_value() && (*play)->url() == source) {
            return (*play)->name();
        }
    }
    return {};
}

// ============================================================================
// 看图
// ============================================================================

void MainWindow::open_image(const QString& path) {
    const QFileInfo info(path);
    if (!info.isFile()) {
        QMessageBox::warning(this, QStringLiteral("无法打开图片"), QStringLiteral("%1\n\n文件不存在").arg(path));
        return;
    }
    // 先把图读出来、读成功了再停掉正在放的东西：读不了时当前内容不受影响（和打开视频失败时一样）。
    // 动图（GIF）一帧一帧地播；只有一帧、或者读不出动画时当静态图显示
    bool shown = false;
    if (is_animated_image_format(path.toStdString())) {
        if (info.size() > 0 && info.size() <= kMaxInMemoryGifBytes) {
            // 小于 64 MB 的动图一次读入内存再播，立刻关闭磁盘文件，避免打开后文件被长期占用删不掉
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                const QByteArray bytes = file.readAll();
                file.close();
                auto buffer = std::make_unique<QBuffer>();
                buffer->setData(bytes);
                if (buffer->open(QIODevice::ReadOnly)) {
                    shown = image_view_->set_animation(std::move(buffer));
                }
            }
        } else {
            auto file = std::make_unique<QFile>(path);
            if (file->open(QIODevice::ReadOnly)) {
                shown = image_view_->set_animation(std::move(file));
            }
        }
    }
    if (!shown) {
        const QImage image = load_image(path);
        if (image.isNull()) {
            QMessageBox::warning(this, QStringLiteral("无法打开图片"),
                                 QStringLiteral("%1\n\n文件损坏，或者是系统不支持的格式。\n"
                                                "WebP、HEIC、AVIF 要系统装了对应的图片扩展（在 Microsoft Store 里搜索）。")
                                     .arg(path));
            return;
        }
        image_view_->set_image(image);
    }
    enter_image_mode(QDir::toNativeSeparators(info.absoluteFilePath()), info.fileName(), std::nullopt);
}

void MainWindow::enter_image_mode(const QString& path, const QString& name, std::optional<OpenedEncrypted> encrypted) {
    controller_->close();  // 正在放的视频、音乐停掉：看图用不到播放引擎
    image_path_ = path;
    image_name_ = name;
    encrypted_ = std::move(encrypted);
    stack_->setCurrentWidget(image_view_);
    playback_controls_->hide();
    image_controls_->show();
    last_directory_ = QFileInfo(path).absolutePath();
    add_recent(image_path_);
    update_image_ui();
    update_actions();
    update_status_overlay();
    update_mini_title();
    if (mini_mode_) {
        sync_mini_stack_pages();
        update_mini_edge_bars();
    }
    const QSize size = image_view_->image_size();
    QString message = QStringLiteral("%1    %2 × %3").arg(name).arg(size.width()).arg(size.height());
    if (encrypted_ && !encrypted_->file.owner) {
        message += QStringLiteral("    %1 分享 · %2 · 已禁止截屏录屏")
                       .arg(encrypted_->file.owner_email, format_expiry(encrypted_->file.expires_at));
    }
    if (!mini_mode_ || mini_hovered_) {
        osd_->show_message(message, kOsdLongMs);
    }
}

void MainWindow::close_image() {
    if (image_path_.isEmpty()) {
        return;
    }
    image_view_->clear();
    image_path_.clear();
    image_name_.clear();
    encrypted_.reset();
    image_controls_->hide();
    playback_controls_->show();
    if (mini_mode_ && !controller_->has_media() && !controller_->opening()) {
        exit_mini_mode(false);
    }
    show_idle_page();
    setWindowTitle(kAppTitle);
    update_mini_title();
    update_actions();
    trim_process_memory();
}

bool MainWindow::image_mode() const { return !image_path_.isEmpty(); }

void MainWindow::update_image_ui() {
    if (!image_mode()) {
        return;
    }
    const QSize size = image_view_->image_size();
    const MediaFolder::Position position = media_folder_.position(image_path_);
    QString text = QStringLiteral("%1 × %2  ·  %3%")
                       .arg(size.width())
                       .arg(size.height())
                       .arg(std::lround(image_view_->zoom() * 100.0));
    const QString& name = image_name_;
    if (position.index > 0) {
        text += QStringLiteral("  ·  %1 / %2").arg(position.index).arg(position.count);
        setWindowTitle(QStringLiteral("%1 (%2/%3) - %4").arg(name).arg(position.index).arg(position.count).arg(kAppTitle));
    } else {
        setWindowTitle(QStringLiteral("%1 - %2").arg(name, kAppTitle));
    }
    image_info_label_->setText(text);
}

void MainWindow::show_image_info() {
    if (!image_mode()) {
        return;
    }
    const QFileInfo info(image_path_);
    const QSize size = image_view_->image_size();
    std::vector<std::pair<QString, QString>> rows = {
        {QStringLiteral("文件名"), image_name_},
        {QStringLiteral("位置"), QDir::toNativeSeparators(info.absolutePath())},
        {QStringLiteral("尺寸"), QStringLiteral("%1 × %2 像素").arg(size.width()).arg(size.height())},
        {QStringLiteral("大小"), size_text(encrypted_ ? encrypted_->file.size : info.size())},
        {QStringLiteral("修改时间"), encrypted_ ? format_time(encrypted_->file.modified)
                                                : QLocale().toString(info.lastModified(), QLocale::ShortFormat)},
        {QStringLiteral("动图"), image_view_->animated() ? QStringLiteral("是") : QStringLiteral("否")},
    };
    if (encrypted_) {
        rows.emplace_back(QStringLiteral("加密"),
                          encrypted_->file.owner
                              ? QStringLiteral("是，你自己加密的（%1）").arg(info.fileName())
                              : QStringLiteral("是，%1 分享的，%2").arg(encrypted_->file.owner_email,
                                                                     format_expiry(encrypted_->file.expires_at)));
    }
    QString html = QStringLiteral("<table cellspacing='6'>");
    for (const auto& [key, value] : rows) {
        html += QStringLiteral("<tr><td style='color:%1; padding-right:18px'>%2</td><td>%3</td></tr>")
                    .arg(theme::kTextSecondary.name(), key, value.toHtmlEscaped());
    }
    html += QStringLiteral("</table>");
    QMessageBox box(QMessageBox::NoIcon, QStringLiteral("图片信息"), html, QMessageBox::Close, this);
    box.setTextFormat(Qt::RichText);
    box.exec();
}

void MainWindow::delete_current_image() {
    if (!image_mode()) {
        return;
    }
    const QString path = image_path_;
    const QString name = QFileInfo(path).fileName();
    QMessageBox box(QMessageBox::Question, QStringLiteral("删除图片"),
                    QStringLiteral("要把「%1」移到回收站吗？\n删了以后还能在回收站里还原。").arg(name),
                    QMessageBox::NoButton, this);
    QAbstractButton* remove = box.addButton(QStringLiteral("移到回收站"), QMessageBox::DestructiveRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != remove) {
        return;
    }
    // 删掉以后显示同一文件夹里的下一张图（没有就上一张）。只找图片：跳到视频上会突然开始播放，吓人一跳
    const auto next_image = [this, &path](int step) {
        for (QString current = path;;) {
            current = media_folder_.neighbor(current, step);
            if (current.isEmpty() || media_kind_of(current.toStdString()) == MediaKind::Image) {
                return current;
            }
        }
    };
    QString next = next_image(1);
    if (next.isEmpty()) {
        next = next_image(-1);
    }
    image_view_->clear();  // 动图是边播边读文件的，先放开文件才删得掉
    if (const QString error = move_to_recycle_bin(path); !error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("没有删除"), QStringLiteral("%1\n\n%2").arg(name, error));
        open_source(path);
        return;
    }
    recent_.removeAll(path);
    rebuild_recent_menu();
    osd_->show_message(QStringLiteral("已移到回收站：%1").arg(name), kOsdLongMs);
    if (next.isEmpty()) {
        close_image();
    } else {
        open_source(next);
    }
}

QString MainWindow::current_local_file() const {
    if (image_mode()) {
        return image_path_;
    }
    const QString source = controller_->current_source();
    return source.isEmpty() || is_network(source) ? QString() : source;
}

void MainWindow::show_neighbor(int step) {
    if (live_) {
        play_neighbor_channel(step);  // 看直播时"上一个 / 下一个"就是换台
        return;
    }
    if (episode_) {
        // 看视频源的剧集时，"上一个 / 下一个"就是上一集 / 下一集
        if (!play_neighbor_episode(step)) {
            osd_->show_message(step > 0 ? QStringLiteral("已经是最后一集了") : QStringLiteral("已经是第一集了"));
        }
        return;
    }
    const QString current = current_local_file();
    if (current.isEmpty()) {
        return;
    }
    const QString target = media_folder_.neighbor(current, step);
    if (target.isEmpty()) {
        osd_->show_message(step > 0 ? QStringLiteral("已经是文件夹里的最后一个了")
                                    : QStringLiteral("已经是文件夹里的第一个了"));
        return;
    }
    open_source(target);
}

void MainWindow::show_url_dialog() {
    QStringList history;
    for (const QString& source : recent_) {
        if (is_network(source)) {
            history << source;
        }
    }
    UrlDialog dialog(history, this);
    if (dialog.exec() == QDialog::Accepted) {
        open_source(dialog.url());
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (!source_from_mime(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QString source = source_from_mime(event->mimeData());
    if (source.isEmpty()) {
        return;
    }
    event->acceptProposedAction();
    activateWindow();
    open_source(source);
}

// ============================================================================
// 播放操作
// ============================================================================

void MainWindow::toggle_pause() {
    if (!controller_->has_media()) {
        return;
    }
    // 用户显式操作播放/暂停：清除“因鼠标移走而自动暂停”的标记，之后移回不会擅自覆盖用户决定
    mini_hover_paused_ = false;
    controller_->toggle_pause();
    const bool playing = controller_->state() == PlayerController::State::Playing;
    osd_->show_message(playing ? QStringLiteral("播放") : QStringLiteral("暂停"));
}

void MainWindow::stop() {
    if (!controller_->has_media()) {
        return;
    }
    mini_hover_paused_ = false;
    controller_->stop();
    osd_->show_message(QStringLiteral("已停止"));
}

void MainWindow::seek_by(double delta_seconds) {
    if (!controller_->has_media()) {
        return;
    }
    if (!controller_->seekable()) {
        osd_->show_message(QStringLiteral("直播不能快进快退"));
        return;
    }
    const double duration = controller_->duration();
    const double upper = std::isfinite(duration) ? duration : std::numeric_limits<double>::max();
    const double target = std::clamp(controller_->position() + delta_seconds, 0.0, upper);
    controller_->seek(target);

    const double step = std::abs(delta_seconds);
    const QString amount = step >= 60.0 ? QStringLiteral("%1 分钟").arg(step / 60.0) : QStringLiteral("%1 秒").arg(step);
    osd_->show_message(QStringLiteral("%1 %2    %3 / %4")
                           .arg(delta_seconds > 0 ? QStringLiteral("快进") : QStringLiteral("快退"), amount,
                                time_text(target), time_text(duration)));
}

void MainWindow::change_volume(int delta) {
    volume_slider_->setValue(volume_slider_->value() + delta);  // 会触发 valueChanged，统一走那条路径
    osd_->show_message(QStringLiteral("音量 %1%").arg(volume_slider_->value()));
}

void MainWindow::toggle_mute() {
    controller_->set_muted(!controller_->muted());
    update_volume_ui();
    osd_->show_message(controller_->muted() ? QStringLiteral("静音") : QStringLiteral("取消静音"));
}

void MainWindow::toggle_loop(bool on) {
    loop_override_ = false;  // 用户在界面上改过了，退出时按用户的选择保存
    controller_->set_loop(on);
    osd_->show_message(on ? QStringLiteral("循环播放：开") : QStringLiteral("循环播放：关"));
}

// ============================================================================
// 全屏
// ============================================================================

void MainWindow::set_control_bar_overlay(bool overlay) {
    // 全屏时控制栏浮在画面上（半透明），显示/隐藏都不会让画面跳动；窗口模式下放回画面下方
    if (overlay) {
        central_layout_->removeWidget(control_bar_);
        video_layout_->addWidget(control_bar_, 0, 0, Qt::AlignBottom);
        control_bar_->raise();
    } else {
        video_layout_->removeWidget(control_bar_);
        central_layout_->addWidget(control_bar_);
    }
    control_bar_->setProperty("overlay", overlay);
    // 动态属性变了要重新套一次样式表
    control_bar_->style()->unpolish(control_bar_);
    control_bar_->style()->polish(control_bar_);
    control_bar_->show();
}

// 全屏用"去掉标题栏和边框、铺满整个屏幕的普通窗口"实现，而不是 showFullScreen()：
// OpenGL 窗口一旦和屏幕完全重合，显卡驱动会把它切成独占全屏，切换时黑屏闪一下，
// 右键菜单、对话框可能被挡在后面，截图/录屏也只能拿到旧画面。
void MainWindow::toggle_fullscreen() {
    if (borderless_) {
        borderless_ = false;
        hide_controls_timer_.stop();
        set_control_bar_overlay(false);
        menuBar()->show();
        video_area_->unsetCursor();
        // 改窗口标志会把窗口隐藏，所以后面要重新 show；先设好还原后的大小再显示
        setWindowFlag(Qt::FramelessWindowHint, false);
        setGeometry(normal_geometry_);
        was_maximized_ ? showMaximized() : showNormal();
        fullscreen_action_->setText(QStringLiteral("全屏(&F)"));
        fullscreen_action_->setIcon(make_icon(Icon::Fullscreen));
        return;
    }

    if (mini_mode_) {
        exit_mini_mode(true);
    }
    borderless_ = true;
    was_maximized_ = isMaximized();
    normal_geometry_ = was_maximized_ ? normalGeometry() : geometry();
    const QRect screen_rect = screen()->geometry();  // 当前所在屏幕的整个区域（含任务栏）

    menuBar()->hide();
    set_control_bar_overlay(true);
    setWindowFlag(Qt::FramelessWindowHint, true);
    showNormal();  // 先脱离最大化状态，否则下面设的大小不生效
    // 比屏幕高 1 像素：多出的一行在屏幕外看不见，但窗口不再和屏幕完全重合，驱动就不会切独占全屏。
    // 窗口仍然盖住整个屏幕，Windows 会把任务栏放到它后面。
    setGeometry(screen_rect.adjusted(0, 0, 0, 1));
    activateWindow();
    fullscreen_action_->setText(QStringLiteral("退出全屏(&F)"));
    fullscreen_action_->setIcon(make_icon(Icon::ExitFullscreen));
    show_controls_temporarily();
}

void MainWindow::show_controls_temporarily() {
    if (!borderless_) {
        return;
    }
    if (control_bar_->isHidden()) {
        control_bar_->show();
    }
    video_area_->unsetCursor();
    hide_controls_timer_.start();
}

// ============================================================================
// 小屏摸鱼模式、老板键与画质增强
// ============================================================================

void MainWindow::apply_window_topmost(bool topmost) {
#if defined(_WIN32)
    SetWindowPos(native_hwnd(this), topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#elif defined(__APPLE__)
    mac_set_window_topmost(*this, topmost);
#else
    setWindowFlag(Qt::WindowStaysOnTopHint, topmost);
    show();
#endif
}

void MainWindow::clear_boss_hidden_state() {
    boss_hidden_ = false;
    boss_paused_ = false;
    boss_player_visible_ = false;
    boss_library_visible_ = false;
}

QRect MainWindow::default_mini_geometry() const {
    QScreen* scr = screen();
    if (scr == nullptr) {
        scr = QGuiApplication::primaryScreen();
    }
    const QRect avail = scr != nullptr ? scr->availableGeometry() : QRect(0, 0, 1920, 1080);
    double aspect = 16.0 / 9.0;
    if (const MediaInfo* info = controller_->info(); info != nullptr && info->width > 0 && info->height > 0) {
        const double raw = static_cast<double>(info->width) / static_cast<double>(info->height);
        if (raw >= 0.4 && raw <= 3.0) {
            aspect = raw;
        }
    } else if (image_mode()) {
        const QSize sz = image_view_->image_size();
        if (sz.width() > 0 && sz.height() > 0) {
            const double raw = static_cast<double>(sz.width()) / static_cast<double>(sz.height());
            if (raw >= 0.4 && raw <= 3.0) {
                aspect = raw;
            }
        }
    }
    const int width = std::clamp(kMiniDefaultWidth, kMiniMinWidth, std::max(kMiniMinWidth, avail.width() / 2));
    const int height = std::clamp(static_cast<int>(std::lround(width / aspect)), kMiniMinHeight,
                                  std::max(kMiniMinHeight, std::min(340, avail.height() / 2)));
    const int x = avail.right() - width - kMiniScreenMargin + 1;
    const int y = avail.bottom() - height - kMiniScreenMargin + 1;
    return {x, y, width, height};
}

QRect MainWindow::ensure_mini_geometry_visible(const QRect& rect) const {
    if (!rect.isValid()) {
        return default_mini_geometry();
    }
    QRect candidate = rect;
    candidate.setWidth(std::max(candidate.width(), kMiniMinWidth));
    candidate.setHeight(std::max(candidate.height(), kMiniMinHeight));
    for (QScreen* scr : QGuiApplication::screens()) {
        const QRect inter = scr->availableGeometry().intersected(candidate);
        if (inter.width() >= 80 && inter.height() >= 60) {
            return candidate;
        }
    }
    return default_mini_geometry();
}

void MainWindow::sync_mini_stack_pages() {
    QWidget* current = stack_->currentWidget();
    if (mini_mode_) {
        // 起始页带固定宽度 480px 的最近列表，留在 QStackedWidget 里会撑大最小尺寸导致小屏缩不小
        if (stack_->indexOf(start_page_) >= 0 && current != start_page_) {
            stack_->removeWidget(start_page_);
            start_page_->hide();
        }
        if (current == audio_page_) {
            if (stack_->indexOf(audio_page_) < 0) {
                stack_->addWidget(audio_page_);
            }
        } else if (stack_->indexOf(audio_page_) >= 0) {
            stack_->removeWidget(audio_page_);
            audio_page_->hide();
        }
    } else {
        if (stack_->indexOf(start_page_) < 0) {
            stack_->insertWidget(0, start_page_);
        }
        if (stack_->indexOf(audio_page_) < 0) {
            stack_->insertWidget(1, audio_page_);
        }
        if (current != nullptr && stack_->indexOf(current) >= 0) {
            stack_->setCurrentWidget(current);
        }
    }
}

void MainWindow::update_mini_title() {
    if (mini_title_label_ == nullptr) {
        return;
    }
    QString title;
    if (image_mode()) {
        title = image_name_;
    } else if (episode_) {
        title = episode_->title();
    } else if (live_) {
        title = live_->name();
    } else if (const MediaInfo* info = controller_->info()) {
        title = qstr(info->title);
    }
    if (title.isEmpty()) {
        title = kAppTitle;
    }
    mini_title_label_->setText(title);
    mini_title_label_->setToolTip(title);
}

bool MainWindow::cursor_in_mini_window() const {
    if (!isVisible() || isMinimized()) {
        return false;
    }
#if defined(_WIN32)
    RECT rect{};
    if (GetWindowRect(native_hwnd(this), &rect) == 0) {
        return false;
    }
    POINT pt{};
    if (GetCursorPos(&pt) == 0) {
        return false;
    }
    return PtInRect(&rect, pt) != 0;
#else
    return frameGeometry().contains(QCursor::pos());
#endif
}

bool MainWindow::mini_hover_active() const {
    if (!mini_mode_ || !isVisible() || boss_hidden_) {
        return false;
    }
    if (mini_dragging_ || mini_resizing_ || mini_menu_open_ || mini_peek_timer_.isActive() ||
        (mini_seek_slider_ != nullptr && mini_seek_slider_->dragging()) || QApplication::activeModalWidget() != nullptr) {
        return true;
    }
    return cursor_in_mini_window();
}

void MainWindow::apply_mini_window_overlay_style(bool force) {
#if defined(_WIN32)
    const HWND hwnd = native_hwnd(this);
    if (hwnd == nullptr) {
        return;
    }
    if (!mini_mode_) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) != 0) {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_TRANSPARENT);
        }
        mini_click_through_ = false;
        mini_applied_alpha_ = -1;
        setWindowOpacity(1.0);
        return;
    }
    const double opacity = mini_hovered_ ? mini_active_opacity_ : std::min(mini_idle_opacity_, mini_active_opacity_);
    const double clamped = std::clamp(opacity, kMiniIdleOpacityMin, 1.0);
    const int alpha = static_cast<int>(std::clamp(std::lround(clamped * 255.0), 0L, 255L));
    // 画面中部看剧时保持鼠标穿透；只有顶栏/底栏唤出或正在拖动、缩放、拖进度条、展开右键菜单时才接管鼠标
    const bool interactive =
        mini_hovered_ &&
        (mini_top_bar_->isVisible() || mini_bottom_bar_->isVisible() || mini_dragging_ || mini_resizing_ ||
         mini_press_pending_ || mini_menu_open_ || (mini_seek_slider_ != nullptr && mini_seek_slider_->dragging()));
    const bool click_through = !interactive;

    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR next_ex = ex | WS_EX_LAYERED;
    if (click_through) {
        next_ex |= WS_EX_TRANSPARENT;
    } else {
        next_ex &= ~WS_EX_TRANSPARENT;
    }
    if (force || next_ex != ex) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next_ex);
    }
    if (force || next_ex != ex || alpha != mini_applied_alpha_) {
        SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
        mini_applied_alpha_ = alpha;
    }
    if (click_through && !mini_click_through_ && !mini_dragging_ && !mini_resizing_) {
        unsetCursor();
    }
    mini_click_through_ = click_through;
#else
    if (!mini_mode_) {
#if defined(__APPLE__)
        mac_set_window_click_through(*this, false);
#endif
        mini_click_through_ = false;
        mini_applied_alpha_ = -1;
        setWindowOpacity(1.0);
        return;
    }
    const double opacity = mini_hovered_ ? mini_active_opacity_ : std::min(mini_idle_opacity_, mini_active_opacity_);
    const double clamped = std::clamp(opacity, kMiniIdleOpacityMin, 1.0);
    const int alpha = static_cast<int>(std::clamp(std::lround(clamped * 255.0), 0L, 255L));
    const bool interactive =
        mini_hovered_ &&
        (mini_top_bar_->isVisible() || mini_bottom_bar_->isVisible() || mini_dragging_ || mini_resizing_ ||
         mini_press_pending_ || mini_menu_open_ || (mini_seek_slider_ != nullptr && mini_seek_slider_->dragging()));
    const bool click_through = !interactive;
    if (force || click_through != mini_click_through_) {
#if defined(__APPLE__)
        mac_set_window_click_through(*this, click_through);
#endif
    }
    if (force || alpha != mini_applied_alpha_) {
        setWindowOpacity(clamped);
        mini_applied_alpha_ = alpha;
    }
    if (click_through && !mini_click_through_ && !mini_dragging_ && !mini_resizing_) {
        unsetCursor();
    }
    mini_click_through_ = click_through;
#endif
}

void MainWindow::update_mini_opacity() { apply_mini_window_overlay_style(false); }

void MainWindow::update_mini_edge_bars() {
    if (!mini_mode_ || !mini_hovered_ || !isVisible() || boss_hidden_) {
        mini_top_bar_->hide();
        mini_bottom_bar_->hide();
        if (mini_progress_line_ != nullptr) {
            mini_progress_line_->hide();
        }
        apply_mini_window_overlay_style(false);
        return;
    }
    bool cursor_in_win = false;
    int local_y = -1;
#if defined(_WIN32)
    RECT rc{};
    POINT pt{};
    if (GetWindowRect(native_hwnd(this), &rc) != 0 && GetCursorPos(&pt) != 0 && PtInRect(&rc, pt) != 0) {
        cursor_in_win = true;
        const int phys_h = std::max(1, static_cast<int>(rc.bottom - rc.top));
        local_y = static_cast<int>(std::lround((pt.y - rc.top) * static_cast<double>(height()) / phys_h));
    }
#else
    const QRect fg = frameGeometry();
    const QPoint gp = QCursor::pos();
    if (fg.contains(gp)) {
        cursor_in_win = true;
        local_y = gp.y() - fg.top();
    }
#endif
    const bool dragging_window = mini_dragging_ || mini_resizing_;
    const bool slider_dragging = mini_seek_slider_ != nullptr && mini_seek_slider_->dragging();
    const int top_zone = std::min(kMiniTopEdgeZone, std::max(1, height() / 3));
    const int bottom_zone = std::min(kMiniBottomEdgeZone, std::max(1, height() / 3));
    const bool show_top = !dragging_window && cursor_in_win && local_y <= top_zone;
    const bool show_bottom =
        !image_mode() && !dragging_window && (slider_dragging || (cursor_in_win && local_y >= height() - bottom_zone));
    const bool show_line =
        !image_mode() && !show_bottom && mini_seek_slider_ != nullptr && mini_seek_slider_->maximum() > 0;

    if (mini_time_label_ != nullptr) {
        mini_time_label_->setVisible(width() >= kMiniTimeMinWidth);
    }
    mini_top_bar_->setVisible(show_top);
    mini_bottom_bar_->setVisible(show_bottom);
    if (mini_progress_line_ != nullptr) {
        mini_progress_line_->setVisible(show_line);
    }
    if (show_top) {
        mini_top_bar_->raise();
    }
    if (show_bottom) {
        mini_bottom_bar_->raise();
    } else if (show_line && mini_progress_line_ != nullptr) {
        mini_progress_line_->raise();
    }
    osd_->raise();
    status_->raise();
    apply_mini_window_overlay_style(false);
}

void MainWindow::apply_mini_hover(bool hovered) {
    mini_hovered_ = hovered;
    if (video_area_->property("miniHover").toBool() != hovered) {
        video_area_->setProperty("miniHover", hovered);
        video_area_->style()->unpolish(video_area_);
        video_area_->style()->polish(video_area_);
    }
    update_mini_opacity();
    update_mini_edge_bars();
    if (hovered) {
        // 严格只恢复"因鼠标移走而被自动暂停"的播放；用户手动暂停或已播完的不擅自恢复
        if (mini_hover_paused_ && controller_->has_media() && controller_->state() == PlayerController::State::Paused) {
            mini_hover_paused_ = false;
            controller_->play();
        }
    } else {
        if (!mini_dragging_ && !mini_resizing_) {
            unsetCursor();
        }
        if (controller_->has_media() && controller_->state() == PlayerController::State::Playing) {
            mini_hover_paused_ = true;
            mini_auto_pausing_ = true;
            controller_->pause();
            mini_auto_pausing_ = false;
        }
    }
}

void MainWindow::sync_mini_hover(bool force) {
    if (!mini_mode_ || !isVisible() || boss_hidden_) {
        return;
    }
    if (mini_peek_timer_.isActive() && cursor_in_mini_window()) {
        // 鼠标已经移进小屏，提前结束入场短展示，交由真实悬停状态接管
        mini_peek_timer_.stop();
    }
    const bool active = mini_hover_active();
    if (active) {
        mini_leave_timer_.stop();
        if (force || !mini_hovered_) {
            apply_mini_hover(true);
        } else {
            // 小屏未激活时 Qt 可能不发 MouseMove，靠 60ms 轮询同步上下边沿控制条唤出与收起
            update_mini_edge_bars();
        }
    } else if (force) {
        mini_leave_timer_.stop();
        apply_mini_hover(false);
    } else if (mini_hovered_ && !mini_leave_timer_.isActive()) {
        mini_leave_timer_.start();
    }
}

void MainWindow::toggle_mini_mode() {
    if (mini_mode_) {
        exit_mini_mode(true);
    } else {
        enter_mini_mode();
    }
}

void MainWindow::on_global_mini_mode() {
    if (boss_hidden_) {
        const bool was_mini = mini_mode_;
        toggle_boss_hide();
        if (was_mini) {
            exit_mini_mode(true, true);
        } else if (!idle() || controller_->opening()) {
            enter_mini_mode();
        }
        return;
    }
    if (mini_mode_) {
        exit_mini_mode(true, true);
        return;
    }
    // 窗口藏在托盘且没在放东西时，按全局摸鱼键不乱弹窗
    if (!isVisible() && idle() && !controller_->opening()) {
        return;
    }
    enter_mini_mode();
}

void MainWindow::close_mini_and_player() {
    if (!isVisible() && !mini_mode_ && !boss_hidden_ && idle() && !controller_->opening() && unlocking_path_.isEmpty()) {
        return;
    }
    const bool keep_background =
        (library_page_ != nullptr && library_page_->isVisible()) || (resident_ && AppSettings::load().close_to_tray);
    if (keep_background) {
        stop_and_hide_player();
    } else {
        // 非常驻模式且未开影视窗口：走正常关闭流程（正在录制时会先弹窗确认）
        close();
    }
}

void MainWindow::update_mini_hotkey_hints() {
    const AppSettings settings = AppSettings::load();
    const QString mini_key = hotkey_text(settings.hotkey(HotkeyAction::MiniMode));
    const QString close_key = hotkey_text(settings.hotkey(HotkeyAction::ClosePlayer));
    const QString boss_key = hotkey_text(settings.hotkey(HotkeyAction::BossKey));

    const QString mini_keys = mini_key.isEmpty() ? QStringLiteral("P") : QStringLiteral("P / %1").arg(mini_key);
    mini_mode_action_->setToolTip(
        QStringLiteral("小屏摸鱼：置顶、隐藏任务栏，鼠标移入播放、移走全透明暂停 (%1)").arg(mini_keys));
    if (mini_exit_button_ != nullptr) {
        mini_exit_button_->setToolTip(
            mini_key.isEmpty() ? QStringLiteral("退出小屏摸鱼 (P / Esc)")
                               : QStringLiteral("退出小屏摸鱼 (P / Esc / %1)").arg(mini_key));
    }
    if (mini_boss_button_ != nullptr) {
        mini_boss_button_->setToolTip(
            boss_key.isEmpty() ? QStringLiteral("老板键：隐藏并暂停")
                               : QStringLiteral("老板键：隐藏并暂停 (%1)").arg(boss_key));
    }
    if (mini_close_button_ != nullptr) {
        mini_close_button_->setToolTip(
            close_key.isEmpty() ? QStringLiteral("关闭摸鱼和小窗播放窗口")
                                : QStringLiteral("关闭摸鱼和小窗播放窗口 (%1)").arg(close_key));
    }
}

void MainWindow::enter_mini_mode() {
    if (mini_mode_) {
        return;
    }
    if (idle() && !controller_->opening()) {
        mini_mode_action_->setChecked(false);
        osd_->show_message(QStringLiteral("先打开视频、音频或图片再进入小屏摸鱼"));
        return;
    }
    clear_boss_hidden_state();
    if (borderless_) {
        toggle_fullscreen();
    }
    mini_was_maximized_ = isMaximized();
    mini_restore_geometry_ = mini_was_maximized_ ? normalGeometry() : geometry();

    mini_mode_ = true;
    mini_hover_paused_ = false;
    mini_press_pending_ = false;
    mini_dragging_ = false;
    mini_resizing_ = false;

    menuBar()->hide();
    control_bar_->hide();
    sync_mini_stack_pages();
    update_mini_title();
    setMinimumSize(kMiniMinWidth, kMiniMinHeight);

    video_area_->setProperty("mini", true);
    video_area_->setProperty("miniHover", false);
    video_area_->style()->unpolish(video_area_);
    video_area_->style()->polish(video_area_);

    // 无边框 + 置顶；常驻托盘模式下额外加 Qt::Tool 从 Windows 任务栏和 Alt+Tab 彻底隐藏
    Qt::WindowFlags flags = Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
    if (resident_) {
        flags |= Qt::Tool;
    }
    const QRect target = ensure_mini_geometry_visible(mini_geometry_);
    setWindowFlags(flags);
    setGeometry(target);
    showNormal();
    apply_window_topmost(true);

    mini_mode_action_->setChecked(true);
    mini_mode_action_->setText(QStringLiteral("退出小屏摸鱼(&M)"));
    mini_mode_action_->setIcon(make_icon(Icon::ExitMiniMode));

    mini_hover_poll_timer_.start();
    mini_peek_timer_.stop();
    const bool cursor_inside = cursor_in_mini_window();
    if (!cursor_inside && mini_idle_opacity_ <= 0.001) {
        // 移走全透明时刚进入先短展示 1.2 秒，让用户看清小屏落点，再自动隐身暂停
        mini_peek_timer_.start();
        const QString close_key = hotkey_text(AppSettings::load().hotkey(HotkeyAction::ClosePlayer));
        const QString hint = close_key.isEmpty()
                                 ? QStringLiteral("小屏摸鱼：移入播放，移开全透明暂停")
                                 : QStringLiteral("小屏摸鱼：移入播放，移开全透明暂停（%1 关闭）").arg(close_key);
        osd_->show_message(hint, kMiniEnterPeekMs);
    }
    // 强制以当前状态初始化悬停态：若无需短展示且鼠标不在小屏内，立即全透明/半透明并自动暂停待悬停恢复
    mini_hovered_ = !mini_hover_active();
    sync_mini_hover(true);
    apply_mini_window_overlay_style(true);
}

void MainWindow::exit_mini_mode(bool restore_auto_pause, bool show_normal) {
    if (!mini_mode_) {
        return;
    }
    mini_leave_timer_.stop();
    mini_hover_poll_timer_.stop();
    mini_peek_timer_.stop();
    mini_geometry_ = geometry();

    const bool resume_after_exit = restore_auto_pause && mini_hover_paused_;
    mini_mode_ = false;
    mini_hovered_ = false;
    mini_hover_paused_ = false;
    mini_auto_pausing_ = false;
    mini_menu_open_ = false;
    mini_press_pending_ = false;
    mini_dragging_ = false;
    mini_resizing_ = false;

    unsetCursor();
    mini_top_bar_->hide();
    mini_bottom_bar_->hide();
    if (mini_progress_line_ != nullptr) {
        mini_progress_line_->hide();
    }
    apply_mini_window_overlay_style(true);

    video_area_->setProperty("mini", false);
    video_area_->setProperty("miniHover", false);
    video_area_->style()->unpolish(video_area_);
    video_area_->style()->polish(video_area_);

    sync_mini_stack_pages();
    setMinimumSize(kNormalMinWidth, kNormalMinHeight);
    menuBar()->show();
    control_bar_->show();

    setWindowFlags(Qt::Window);
    apply_window_topmost(false);
    if (mini_restore_geometry_.isValid()) {
        setGeometry(mini_restore_geometry_);
    }
    if (show_normal) {
        mini_was_maximized_ ? showMaximized() : showNormal();
        activateWindow();
    }

    mini_mode_action_->setChecked(false);
    mini_mode_action_->setText(QStringLiteral("小屏摸鱼(&M)"));
    mini_mode_action_->setIcon(make_icon(Icon::MiniMode));

    if (resume_after_exit && controller_->has_media() && controller_->state() == PlayerController::State::Paused) {
        controller_->play();
    }
}

void MainWindow::toggle_boss_hide() {
    if (boss_hidden_) {
        const bool restore_library = boss_library_visible_;
        const bool restore_player = boss_player_visible_;
        const bool resume_play = boss_paused_;
        clear_boss_hidden_state();
        if (restore_library && library_page_ != nullptr) {
            library_page_->show();
        }
        if (restore_player) {
            if (mini_mode_) {
                showNormal();
                apply_window_topmost(true);
                mini_hover_poll_timer_.start();
                if (resume_play) {
                    // 摸鱼模式恢复后若鼠标不在小屏上，保持半透明暂停等待悬停，避免突然出声
                    mini_hover_paused_ = true;
                }
                mini_hovered_ = !mini_hover_active();
                sync_mini_hover(true);
                apply_mini_window_overlay_style(true);
            } else {
                show_player();
                if (resume_play && controller_->has_media() && controller_->state() == PlayerController::State::Paused) {
                    controller_->play();
                }
            }
        } else if (resume_play && controller_->has_media() && controller_->state() == PlayerController::State::Paused) {
            controller_->play();
        }
        return;
    }

    const bool library_visible = library_page_ != nullptr && library_page_->isVisible();
    const bool player_visible = isVisible();
    const bool playing = controller_->state() == PlayerController::State::Playing;
    if (!player_visible && !library_visible && !playing) {
        return;
    }
    boss_hidden_ = true;
    boss_player_visible_ = player_visible;
    boss_library_visible_ = library_visible;
    boss_paused_ = playing;
    if (playing) {
        controller_->pause();
    }
    if (mini_mode_) {
        mini_leave_timer_.stop();
        mini_hover_poll_timer_.stop();
        mini_peek_timer_.stop();
    }
    if (player_visible) {
        hide();
    }
    if (library_visible) {
        library_page_->hide();
    }
}

void MainWindow::set_mini_idle_opacity(double opacity) {
    mini_idle_opacity_ = std::clamp(opacity, kMiniIdleOpacityMin, kMiniIdleOpacityMax);
    update_mini_opacity();
    const long percent = std::lround(mini_idle_opacity_ * 100.0);
    osd_->show_message(percent == 0 ? QStringLiteral("移走全透明（0%）")
                                    : QStringLiteral("移走不透明度 %1%").arg(percent),
                       1100);
}

void MainWindow::set_mini_active_opacity(double opacity) {
    mini_active_opacity_ = std::clamp(opacity, kMiniActiveOpacityMin, 1.0);
    update_mini_opacity();
    osd_->show_message(QStringLiteral("观看不透明度 %1%").arg(std::lround(mini_active_opacity_ * 100.0)), 1100);
}

void MainWindow::resize_mini_preset(int width) {
    if (!mini_mode_) {
        return;
    }
    double aspect = 16.0 / 9.0;
    if (const MediaInfo* info = controller_->info(); info != nullptr && info->width > 0 && info->height > 0) {
        const double raw = static_cast<double>(info->width) / static_cast<double>(info->height);
        if (raw >= 0.4 && raw <= 3.0) {
            aspect = raw;
        }
    }
    const int target_w = std::max(kMiniMinWidth, width);
    const int target_h = std::max(kMiniMinHeight, static_cast<int>(std::lround(target_w / aspect)));
    // 以右下角为锚点缩放：停在屏幕角落时不会往屏幕外溢
    const QRect cur = geometry();
    QRect next(cur.right() - target_w + 1, cur.bottom() - target_h + 1, target_w, target_h);
    if (QScreen* scr = screen()) {
        const QRect avail = scr->availableGeometry();
        if (next.left() < avail.left()) {
            next.moveLeft(avail.left());
        }
        if (next.top() < avail.top()) {
            next.moveTop(avail.top());
        }
    }
    setGeometry(next);
    mini_geometry_ = geometry();
    update_mini_edge_bars();
    osd_->show_message(QStringLiteral("小屏 %1 × %2").arg(next.width()).arg(next.height()), 1000);
}

void MainWindow::scale_mini_by_wheel(int direction) {
    if (!mini_mode_) {
        return;
    }
    const QScreen* scr = screen() != nullptr ? screen() : QGuiApplication::primaryScreen();
    const QRect avail = scr != nullptr ? scr->availableGeometry() : QRect(0, 0, 1920, 1080);
    const double factor = direction > 0 ? kMiniWheelScaleStep : (1.0 / kMiniWheelScaleStep);
    const int max_w = std::max(kMiniMinWidth, static_cast<int>(avail.width() * 0.65));
    const int max_h = std::max(kMiniMinHeight, static_cast<int>(avail.height() * 0.65));
    const QRect cur = geometry();
    int w = std::clamp(static_cast<int>(std::lround(cur.width() * factor)), kMiniMinWidth, max_w);
    int h = std::clamp(static_cast<int>(std::lround(cur.height() * factor)), kMiniMinHeight, max_h);
    QRect next(0, 0, w, h);
    next.moveCenter(cur.center());
    if (next.right() > avail.right()) {
        next.moveRight(avail.right());
    }
    if (next.bottom() > avail.bottom()) {
        next.moveBottom(avail.bottom());
    }
    if (next.left() < avail.left()) {
        next.moveLeft(avail.left());
    }
    if (next.top() < avail.top()) {
        next.moveTop(avail.top());
    }
    setGeometry(next);
    mini_geometry_ = geometry();
    update_mini_edge_bars();
    osd_->show_message(QStringLiteral("小屏 %1 × %2").arg(next.width()).arg(next.height()), 900);
}

Qt::Edges MainWindow::mini_resize_edges(const QPoint& window_pos) const {
    Qt::Edges edges;
    if (window_pos.x() <= kMiniResizeMargin) {
        edges |= Qt::LeftEdge;
    } else if (window_pos.x() >= width() - kMiniResizeMargin) {
        edges |= Qt::RightEdge;
    }
    if (window_pos.y() <= kMiniResizeMargin) {
        edges |= Qt::TopEdge;
    } else if (window_pos.y() >= height() - kMiniResizeMargin) {
        edges |= Qt::BottomEdge;
    }
    return edges;
}

bool MainWindow::is_mini_interactive_widget(const QWidget* widget) const {
    if (widget == nullptr) {
        return false;
    }
    if (widget == mini_time_label_) {
        return true;
    }
    return qobject_cast<const QAbstractButton*>(widget) != nullptr ||
           qobject_cast<const FlatSlider*>(widget) != nullptr;
}

void MainWindow::set_quality_mode(VideoWidget::QualityMode mode, bool notify) {
    video_->set_quality_mode(mode);
    quality_standard_action_->setChecked(mode == VideoWidget::QualityMode::Standard);
    quality_sharp_action_->setChecked(mode == VideoWidget::QualityMode::Sharp);
    quality_vivid_action_->setChecked(mode == VideoWidget::QualityMode::Vivid);
    if (notify) {
        QString text;
        switch (mode) {
            case VideoWidget::QualityMode::Standard:
                text = QStringLiteral("画质：标准原画");
                break;
            case VideoWidget::QualityMode::Sharp:
                text = QStringLiteral("画质：清晰锐化");
                break;
            case VideoWidget::QualityMode::Vivid:
                text = QStringLiteral("画质：超清增强");
                break;
        }
        osd_->show_message(text);
    }
}

void MainWindow::populate_quality_menu(QMenu* menu) {
    menu->addAction(quality_standard_action_);
    menu->addAction(quality_sharp_action_);
    menu->addAction(quality_vivid_action_);
}

// ============================================================================
// 事件
// ============================================================================

bool MainWindow::in_video_area(const QWidget* widget) const {
    if (widget == nullptr || (widget != video_area_ && !video_area_->isAncestorOf(widget))) {
        return false;
    }
    // 没在放东西时显示的起始页不是画面（影视页是单独的窗口，不在这里）
    if (stack_->currentWidget() == start_page_) {
        return false;
    }
    if ((mini_top_bar_ != nullptr && (widget == mini_top_bar_ || mini_top_bar_->isAncestorOf(widget))) ||
        (mini_bottom_bar_ != nullptr && (widget == mini_bottom_bar_ || mini_bottom_bar_->isAncestorOf(widget)))) {
        return false;
    }
    // 浮在画面上的控制栏、起始页上的按钮不算"画面"
    return widget != control_bar_ && !control_bar_->isAncestorOf(widget) &&
           qobject_cast<const QAbstractButton*>(widget) == nullptr;
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    const auto* widget = qobject_cast<const QWidget*>(watched);
    const bool in_this_window = widget != nullptr && (widget == this || isAncestorOf(widget));

    switch (event->type()) {
#if defined(__APPLE__)
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::Close:
            // 顶层业务窗口显隐变化时同步程序坞图标：有正常窗口则显示，全部关闭/隐藏则退出程序坞但后台常驻
            if (widget != nullptr && widget->isWindow()) {
                schedule_mac_dock_sync();
            }
            break;
#endif
        case QEvent::WinIdChange:
            // 窗口句柄换了（Qt 重建了原生窗口）：截图、录屏保护和置顶属性都挂在旧句柄上，要重新设
            if (watched == this) {
                if (capture_protected_) {
                    set_capture_protection(*this, true);
                }
                if (mini_mode_) {
                    apply_window_topmost(true);
                    apply_mini_window_overlay_style(true);
                }
            }
            break;
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::HoverEnter:
        case QEvent::HoverLeave:
            if (mini_mode_ && in_this_window) {
                sync_mini_hover(false);
            }
            break;
        case QEvent::MouseButtonPress: {
            if (watched == time_label_ || watched == mini_time_label_) {
                show_remaining_ = !show_remaining_;
                update_time_label(controller_->position());
                return true;
            }
            if (mini_mode_ && in_this_window) {
                const auto* mouse = static_cast<QMouseEvent*>(event);
                if (mouse->button() == Qt::LeftButton) {
                    const bool on_control = qobject_cast<const QAbstractButton*>(widget) != nullptr ||
                                            qobject_cast<const FlatSlider*>(widget) != nullptr;
                    const QPoint win_pos = mapFromGlobal(mouse->globalPosition().toPoint());
                    const Qt::Edges edges = mini_resize_edges(win_pos);
                    if (!on_control && edges != Qt::Edges{}) {
                        mini_resizing_ = true;
                        mini_resize_edges_ = edges;
#if defined(_WIN32)
                        mini_drag_cursor_ = cursor_physical_pos();
                        RECT rc{};
                        GetWindowRect(native_hwnd(this), &rc);
                        mini_drag_rect_ = QRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
#else
                        mini_drag_cursor_ = QCursor::pos();
                        mini_drag_rect_ = geometry();
#endif
                        update_mini_edge_bars();
                        return true;
                    }
                    if (!is_mini_interactive_widget(widget)) {
                        const bool on_top_bar =
                            mini_top_bar_ != nullptr && (widget == mini_top_bar_ || mini_top_bar_->isAncestorOf(widget));
                        const bool on_bottom_bar =
                            mini_bottom_bar_ != nullptr &&
                            (widget == mini_bottom_bar_ || mini_bottom_bar_->isAncestorOf(widget));
                        // 顶栏/底栏空白处均可按住拖动小窗位置；视频模式下画面区（非穿透时）也支持拖动
                        if (on_top_bar || on_bottom_bar || !image_mode()) {
                            mini_press_pending_ = true;
#if defined(_WIN32)
                            mini_drag_cursor_ = cursor_physical_pos();
                            RECT rc{};
                            GetWindowRect(native_hwnd(this), &rc);
                            mini_drag_rect_ = QRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
#else
                            mini_drag_cursor_ = QCursor::pos();
                            mini_drag_rect_ = geometry();
#endif
                            apply_mini_window_overlay_style(false);
                        }
                    }
                }
            }
            break;
        }
        case QEvent::MouseMove: {
            if (borderless_) {
                show_controls_temporarily();
            }
            if (mini_mode_ && in_this_window) {
                sync_mini_hover(false);
                if (mini_resizing_) {
#if defined(_WIN32)
                    const QPoint delta = cursor_physical_pos() - mini_drag_cursor_;
                    const qreal dpr = devicePixelRatioF();
                    const int min_w = std::max(1, static_cast<int>(std::lround(kMiniMinWidth * dpr)));
                    const int min_h = std::max(1, static_cast<int>(std::lround(kMiniMinHeight * dpr)));
#else
                    const QPoint delta = QCursor::pos() - mini_drag_cursor_;
                    const int min_w = kMiniMinWidth;
                    const int min_h = kMiniMinHeight;
#endif
                    int left = mini_drag_rect_.left();
                    int top = mini_drag_rect_.top();
                    int right = mini_drag_rect_.right() + 1;
                    int bottom = mini_drag_rect_.bottom() + 1;
                    if (mini_resize_edges_.testFlag(Qt::LeftEdge)) {
                        left = std::min(right - min_w, left + delta.x());
                    }
                    if (mini_resize_edges_.testFlag(Qt::RightEdge)) {
                        right = std::max(left + min_w, right + delta.x());
                    }
                    if (mini_resize_edges_.testFlag(Qt::TopEdge)) {
                        top = std::min(bottom - min_h, top + delta.y());
                    }
                    if (mini_resize_edges_.testFlag(Qt::BottomEdge)) {
                        bottom = std::max(top + min_h, bottom + delta.y());
                    }
#if defined(_WIN32)
                    SetWindowPos(native_hwnd(this), nullptr, left, top, right - left, bottom - top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
#else
                    setGeometry(left, top, right - left, bottom - top);
#endif
                    return true;
                }
                if (mini_press_pending_) {
#if defined(_WIN32)
                    const QPoint delta = cursor_physical_pos() - mini_drag_cursor_;
#else
                    const QPoint delta = QCursor::pos() - mini_drag_cursor_;
#endif
                    if (delta.manhattanLength() >= QApplication::startDragDistance()) {
                        mini_press_pending_ = false;
                        mini_dragging_ = true;
                        setCursor(Qt::SizeAllCursor);
                        update_mini_edge_bars();
                    }
                }
                if (mini_dragging_) {
#if defined(_WIN32)
                    const QPoint target = mini_drag_rect_.topLeft() + (cursor_physical_pos() - mini_drag_cursor_);
                    SetWindowPos(native_hwnd(this), nullptr, target.x(), target.y(), 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
#else
                    move(mini_drag_rect_.topLeft() + (QCursor::pos() - mini_drag_cursor_));
#endif
                    return true;
                }
                const bool on_control = qobject_cast<const QAbstractButton*>(widget) != nullptr ||
                                        qobject_cast<const FlatSlider*>(widget) != nullptr;
                if (!on_control) {
                    const auto* mouse = static_cast<QMouseEvent*>(event);
                    const Qt::Edges edges = mini_resize_edges(mapFromGlobal(mouse->globalPosition().toPoint()));
                    if (edges != Qt::Edges{}) {
                        setCursor(cursor_for_edges(edges));
                    } else {
                        unsetCursor();
                    }
                } else {
                    unsetCursor();
                }
            }
            break;
        }
        case QEvent::MouseButtonRelease: {
            if (mini_mode_ && (mini_resizing_ || mini_dragging_ || mini_press_pending_)) {
                const auto* mouse = static_cast<QMouseEvent*>(event);
                if (mouse->button() == Qt::LeftButton) {
                    const bool consumed = mini_resizing_ || mini_dragging_;
                    mini_resizing_ = false;
                    mini_dragging_ = false;
                    mini_press_pending_ = false;
                    unsetCursor();
                    if (consumed) {
                        mini_geometry_ = geometry();
                        sync_mini_hover(false);
                        return true;
                    }
                    update_mini_edge_bars();
                }
            }
            break;
        }
        case QEvent::MouseButtonDblClick: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const bool mini_bar_dbl =
                mini_mode_ && in_this_window && !is_mini_interactive_widget(widget) &&
                ((mini_top_bar_ != nullptr && (widget == mini_top_bar_ || mini_top_bar_->isAncestorOf(widget))) ||
                 (mini_bottom_bar_ != nullptr && (widget == mini_bottom_bar_ || mini_bottom_bar_->isAncestorOf(widget))));
            if (mouse->button() == Qt::LeftButton && (controller_->has_media() || image_mode()) &&
                (in_video_area(widget) || mini_bar_dbl)) {
                // 摸鱼小屏下双击顶/底栏还原正常大窗，正常/全屏下双击画面切换全屏
                if (mini_mode_) {
                    exit_mini_mode(true);
                } else {
                    toggle_fullscreen();
                }
                return true;
            }
            break;
        }
        case QEvent::Wheel: {
            const auto* wheel = static_cast<QWheelEvent*>(event);
            if (mini_mode_ && in_this_window && wheel->angleDelta().y() != 0) {
                const int dir = wheel->angleDelta().y() > 0 ? 1 : -1;
                if (wheel->modifiers().testFlag(Qt::ControlModifier)) {
                    set_mini_active_opacity(mini_active_opacity_ + dir * kMiniOpacityStep);
                    return true;
                }
                if (wheel->modifiers().testFlag(Qt::AltModifier)) {
                    scale_mini_by_wheel(dir);
                    return true;
                }
            }
            // 在画面上（或摸鱼小屏的顶/底栏非滑块处）滚轮调音量；看图时滚轮留给看图页缩放
            const bool on_mini_bar =
                mini_mode_ && in_this_window && qobject_cast<const FlatSlider*>(widget) == nullptr &&
                ((mini_top_bar_ != nullptr && (widget == mini_top_bar_ || mini_top_bar_->isAncestorOf(widget))) ||
                 (mini_bottom_bar_ != nullptr && (widget == mini_bottom_bar_ || mini_bottom_bar_->isAncestorOf(widget))));
            if (image_mode() || (!in_video_area(widget) && !on_mini_bar)) {
                break;
            }
            wheel_accumulator_ += wheel->angleDelta().y();
            while (std::abs(wheel_accumulator_) >= kWheelNotch) {
                const int direction = wheel_accumulator_ > 0 ? 1 : -1;
                change_volume(direction * kVolumeStep);
                wheel_accumulator_ -= direction * kWheelNotch;
            }
            return true;
        }
        default:
            break;
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        if (!unlocking_path_.isEmpty()) {
            cancel_unlock(true);
            return;
        }
        if (controller_->opening()) {
            controller_->cancel_open();
            return;
        }
        if (borderless_) {
            toggle_fullscreen();
            return;
        }
        if (mini_mode_) {
            exit_mini_mode(true);
            return;
        }
    }
    QMainWindow::keyPressEvent(event);
}

void MainWindow::show_context_menu(const QPoint& pos) {
    const bool in_mini = mini_mode_;
    if (in_mini) {
        mini_menu_open_ = true;
        mini_leave_timer_.stop();
        apply_mini_hover(true);
    }
    auto restore_mini_menu = [this, in_mini] {
        if (in_mini && mini_mode_) {
            mini_menu_open_ = false;
            update_mini_edge_bars();
            sync_mini_hover(false);
        } else {
            mini_menu_open_ = false;
        }
    };

    QMenu menu(this);
    auto add_mini_options = [this, &menu] {
        if (!mini_mode_) {
            return;
        }
        menu.addAction(mini_mode_action_);
        menu.addAction(screenshot_->action(HotkeyAction::ClosePlayer));
        menu.addAction(screenshot_->action(HotkeyAction::BossKey));
        QMenu* idle_menu = menu.addMenu(QStringLiteral("移走时不透明度"));
        for (const int percent : {0, 10, 15, 25, 35, 50, 70}) {
            const QString label = percent == 0 ? QStringLiteral("0%（全透明）") : QStringLiteral("%1%").arg(percent);
            QAction* action = idle_menu->addAction(label, this,
                                                   [this, percent] { set_mini_idle_opacity(percent / 100.0); });
            action->setCheckable(true);
            action->setChecked(std::lround(mini_idle_opacity_ * 100.0) == percent);
        }
        QMenu* active_menu = menu.addMenu(QStringLiteral("观看时不透明度"));
        for (const int percent : {100, 85, 70, 50}) {
            QAction* action = active_menu->addAction(QStringLiteral("%1%").arg(percent), this,
                                                     [this, percent] { set_mini_active_opacity(percent / 100.0); });
            action->setCheckable(true);
            action->setChecked(std::lround(mini_active_opacity_ * 100.0) == percent);
        }
        QMenu* size_menu = menu.addMenu(QStringLiteral("小屏尺寸"));
        for (const int w : {280, 360, 440, 540}) {
            size_menu->addAction(QStringLiteral("宽 %1 px").arg(w), this, [this, w] { resize_mini_preset(w); });
        }
        size_menu->addSeparator();
        size_menu->addAction(QStringLiteral("重置到右下角"), this, [this] {
            mini_geometry_ = default_mini_geometry();
            setGeometry(mini_geometry_);
        });
        menu.addSeparator();
    };

    if (image_mode()) {
        add_mini_options();
        for (QAction* action : {prev_item_action_, next_item_action_, static_cast<QAction*>(nullptr), zoom_in_action_,
                                zoom_out_action_, zoom_fit_action_, zoom_actual_action_, rotate_left_action_,
                                rotate_right_action_, static_cast<QAction*>(nullptr), copy_image_action_,
                                edit_image_action_, reveal_action_, delete_image_action_,
                                static_cast<QAction*>(nullptr), mini_mode_action_, fullscreen_action_, media_info_action_,
                                static_cast<QAction*>(nullptr), open_file_action_}) {
            if (action == nullptr) {
                menu.addSeparator();
            } else if (!(mini_mode_ && action == mini_mode_action_)) {
                menu.addAction(action);
            }
        }
        menu.exec(video_area_->mapToGlobal(pos));
        restore_mini_menu();
        return;
    }

    add_mini_options();
    menu.addAction(open_file_action_);
    menu.addAction(open_url_action_);
    menu.addSeparator();
    menu.addAction(play_pause_action_);
    menu.addAction(stop_action_);
    menu.addAction(loop_action_);
    menu.addSeparator();
    if (episode_) {
        // 看视频源的剧集：上一集、下一集（这两个动作此时的文字就是"上一集""下一集"）、选集、换源
        menu.addAction(prev_item_action_);
        menu.addAction(next_item_action_);
        menu.addAction(episodes_action_);
        menu.addAction(switch_source_action_);
        menu.addAction(skip_action_);
        menu.addSeparator();
    }
    QMenu* quality_menu = menu.addMenu(QStringLiteral("画质增强"));
    populate_quality_menu(quality_menu);
    if (!mini_mode_) {
        menu.addAction(mini_mode_action_);
    }
    menu.addAction(fullscreen_action_);
    menu.addAction(media_info_action_);
    menu.addSeparator();
    if (recording_->recording()) {
        menu.addAction(recording_->stop_action());
    } else {
        menu.addAction(recording_->record_screen_action());
        menu.addAction(recording_->record_audio_action());
    }
    menu.exec(video_area_->mapToGlobal(pos));
    restore_mini_menu();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    // 影视窗口开着时关播放窗口 = 不看了：停下来（看剧的进度在关掉时记下），播放窗口收起来，接着在影视窗口里选
    if (!quitting_ && library_page_ != nullptr && library_page_->isVisible()) {
        event->ignore();
        stop_and_hide_player();
        return;
    }
    // 常驻模式下点关闭按钮：缩到托盘，程序继续在后台运行（截图、贴图、录制照常可用）
    if (!quitting_ && resident_ && AppSettings::load().close_to_tray) {
        event->ignore();
        hide_to_tray();
        return;
    }
    if (recording_->recording()) {
        const auto answer = QMessageBox::question(this, QStringLiteral("正在录制"),
                                                  QStringLiteral("正在录制，要停止录制并退出吗？\n已录制的内容会保存好。"));
        if (answer != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        recording_->stop(false);
    }
    if (borderless_) {
        toggle_fullscreen();  // 退出前恢复窗口状态，保存的几何信息才是正常窗口的
    }
    if (mini_mode_) {
        exit_mini_mode(false, false);
    }
    save_settings();
    controller_->close();
    event->accept();
    if (resident_) {
        // 常驻模式关掉了"最后一个窗口关闭就退出"，这里要明确退出事件循环
        QApplication::quit();
    }
}

// ============================================================================
// 常驻托盘
// ============================================================================

void MainWindow::hide_to_tray() {
    clear_boss_hidden_state();
    if (borderless_) {
        toggle_fullscreen();  // 先退出全屏，下次从托盘打开时是正常窗口
    }
    if (mini_mode_) {
        exit_mini_mode(false, false);
    }
    if (!unlocking_path_.isEmpty()) {
        cancel_unlock(false);
    }
    if (controller_->opening()) {
        controller_->cancel_open();
    }
    if (image_mode()) {
        close_image();
    }
    // 视频/直播缩托盘时直接保存进度并关闭播放会话，释放文件句柄、解码器、缓存和下载线程；
    // 纯音乐（含带专辑封面的音频）保持后台继续播放
    const MediaInfo* info = controller_->info();
    const bool pure_audio = controller_->has_media() && controller_->has_audio() &&
                            (!controller_->has_video() || (info != nullptr && info->cover_art));
    if (controller_->has_media() && !pure_audio) {
        save_episode_progress(true);
        controller_->close();
    }
    if (cms_ != nullptr && (library_page_ == nullptr || !library_page_->isVisible())) {
        cms_->clear_memory_cache();
    }
    save_settings();  // 常驻期间可能被关机、注销直接结束，最近播放等设置先存一份
    hide();
    if (!pure_audio) {
        trim_process_memory();
    }

    // 第一次缩到托盘时说一声，免得用户以为程序已经退出了
    QSettings settings;
    if (tray_ != nullptr && !settings.value(kTrayHintShownKey, false).toBool()) {
        settings.setValue(kTrayHintShownKey, true);
        const AppSettings app = AppSettings::load();
        tray_->show_message(QStringLiteral("%1 还在后台运行").arg(kAppName),
                            QStringLiteral("按 %1 截图、%2 贴图。单击托盘图标打开窗口，右键可以退出")
                                .arg(hotkey_text(app.hotkey(HotkeyAction::Capture)),
                                     hotkey_text(app.hotkey(HotkeyAction::Pin))));
    }
}

void MainWindow::show_from_tray() {
    if (boss_hidden_) {
        toggle_boss_hide();
        return;
    }
    // 处于摸鱼模式（移开可能全透明）时点托盘直接退出摸鱼回到正常大窗，避免点托盘看不见窗口
    if (mini_mode_) {
        exit_mini_mode(true, true);
        return;
    }
    // 没在放东西、配了视频源：打开影视窗口（播放窗口点开一集再出来）；在放就是播放窗口
    if (idle() && library_available()) {
        show_library();
#if defined(__APPLE__)
        schedule_mac_dock_sync();
        mac_activate_app();
#endif
        return;
    }
    show_player();
#if defined(__APPLE__)
    schedule_mac_dock_sync();
    mac_activate_app();
#endif
}

void MainWindow::stop_and_hide_player() {
    clear_boss_hidden_state();
    if (borderless_) {
        toggle_fullscreen();  // 先退出全屏，下次弹出来是正常窗口
    }
    if (mini_mode_) {
        exit_mini_mode(false, false);
    }
    if (!unlocking_path_.isEmpty()) {
        cancel_unlock(false);
    }
    if (controller_->opening()) {
        controller_->cancel_open();
    }
    if (image_mode()) {
        close_image();
    }
    if (controller_->has_media()) {
        controller_->close();
    }
    save_settings();  // 播放窗口的位置大小
    hide();
}

void MainWindow::request_quit() {
    quitting_ = true;
    if (!close()) {
        quitting_ = false;  // 用户在"正在录制，要退出吗"里选了不退出
    }
}

void MainWindow::handle_remote_arguments(const QStringList& arguments) {
    std::vector<std::string> storage;
    for (const QString& argument : arguments) {
        storage.push_back(argument.toStdString());
    }
    const std::vector<std::string_view> views(storage.begin(), storage.end());
    const auto parsed = parse_command_line(views);
    if (parsed && parsed->action == CliAction::Quit) {
        // 安装程序升级、卸载前发来的（player.exe --quit）：走菜单「退出」同一条路，正在录制时照样先问一声
        request_quit();
        return;
    }
    if (!parsed || parsed->action != CliAction::Play) {
        // 参数写错了、或者要看帮助：已经在运行的这份不弹那些对话框，只把窗口叫出来
        show_from_tray();
        return;
    }
    const Options& remote = parsed->options;
    if (remote.start_in_tray && remote.input.empty()) {
        return;  // 又一次开机自启（命令行只有 --tray）：本来就在托盘里待命，什么也不用做
    }
    if (!remote.input.empty()) {
        show_player();
        open_source(QString::fromStdString(remote.input), remote.start_seconds);
    } else {
        show_from_tray();
    }
}

void MainWindow::show_settings(SettingsPage page, bool on_top) {
    if (!settings_dialog_) {
        // 以前用 exec() 弹模态对话框，开着设置时整个播放器都点不了。现在和"我的加密文件"一样是普通窗口
        settings_dialog_ = new SettingsDialog(isVisible() ? this : nullptr, page);  // 缩在托盘里时自己居中显示
        settings_dialog_->setAttribute(Qt::WA_DeleteOnClose);
        // 只在焦点进了快捷键输入框时暂停全局快捷键（否则按下 F1 会直接开始截图，录不进输入框）；
        // 其余时候照常能用，开着设置也能截图
        connect(settings_dialog_, &SettingsDialog::hotkey_editing_changed, screenshot_,
                &ScreenshotController::set_hotkeys_suspended);
        connect(settings_dialog_, &QDialog::finished, screenshot_,
                [this] { screenshot_->set_hotkeys_suspended(false); });
        connect(settings_dialog_, &QDialog::accepted, this, &MainWindow::apply_saved_settings);
    } else {
        settings_dialog_->show_page(page);
    }
    if ((on_top || mini_mode_) && !settings_dialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
        settings_dialog_->setWindowFlag(Qt::WindowStaysOnTopHint);  // 改窗口标志会把窗口藏起来，下面重新 show
    }
    settings_dialog_->show();
    settings_dialog_->raise();
    settings_dialog_->activateWindow();
}

void MainWindow::apply_saved_settings() {
    const QStringList problems = screenshot_->apply_settings();
    update_tray_tooltip();
    update_mini_hotkey_hints();
    update_library_action();  // 可能刚添加了第一个视频源，或者把视频源都删了
    if (library_page_ != nullptr) {
        library_page_->reload_sources();  // 视频源、直播源可能改了（影视窗口开着、没被切到前台时也要跟上）
    }
    if (idle()) {
        show_idle_page();  // 起始页跟着换：加了视频源就是影视页，都删了就回到原来的起始页
    }
    sync_->sync_later(kSyncSoonMs);  // 视频源改了的话同步到账号（没改就只是拉一下）
    if (!problems.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("快捷键没有生效"),
                             QStringLiteral("%1\n\n可以在设置里换一个组合键；菜单和托盘里的截图、贴图照常能用。")
                                 .arg(problems.join(QLatin1Char('\n'))));
    }
}

// ============================================================================
// 检查更新
// ============================================================================

void MainWindow::setup_updater() {
    updater_ = new Updater(this);
    connect(updater_, &Updater::update_available, this, &MainWindow::on_update_available);
    connect(updater_, &Updater::up_to_date, this, [this](bool manual) {
        if (manual) {
            QMessageBox::information(this, QStringLiteral("检查更新"),
                                     QStringLiteral("已经是最新版本（%1）").arg(QLatin1String(kVersion)));
        }
    });
    connect(updater_, &Updater::check_failed, this, [this](const QString& message, bool manual) {
        if (manual) {
            QMessageBox::warning(this, QStringLiteral("检查更新"), message);
        }
    });
    connect(updater_, &Updater::download_progress, this, [this](qint64 received, qint64 total) {
        if (update_progress_ && total > 0) {
            constexpr double kMiB = 1024.0 * 1024.0;
            update_progress_->setValue(static_cast<int>(received * 1000 / total));
            update_progress_->setLabelText(QStringLiteral("正在下载新版本… %1 / %2 MB")
                                               .arg(static_cast<double>(received) / kMiB, 0, 'f', 1)
                                               .arg(static_cast<double>(total) / kMiB, 0, 'f', 1));
        }
    });
    connect(updater_, &Updater::download_failed, this, [this](const QString& message) {
        if (update_progress_) {
            update_progress_->deleteLater();  // 不用 close()：关窗口会发 canceled
        }
        QMessageBox::warning(this, QStringLiteral("更新"), message);
    });
    connect(updater_, &Updater::downloaded, this, [this](const QString& path) {
        if (update_progress_) {
            update_progress_->deleteLater();
        }
        downloaded_installer_ = path;
        if (available_update_) {
            update_action_->setText(QStringLiteral("安装新版本 %1(&U)…").arg(available_update_->version));
        }
        show_install_prompt();
    });

    // 自动检查只对安装版：直接运行编译出来的 exe（开发时）不打扰
    const auto auto_check = [this] {
        if (running_installed_copy() && AppSettings::load().auto_update) {
            updater_->check_if_due();
        }
    };
    QTimer::singleShot(kUpdateFirstCheckMs, this, auto_check);
    auto* timer = new QTimer(this);
    timer->setInterval(kUpdateCheckTimerMs);
    connect(timer, &QTimer::timeout, this, auto_check);
    timer->start();
}

void MainWindow::check_for_updates() {
    if (updater_ == nullptr) {
        return;
    }
    if (!downloaded_installer_.isEmpty() && QFileInfo::exists(downloaded_installer_)) {
        show_install_prompt();
    } else if (available_update_) {
        show_update_prompt(*available_update_, true);
    } else {
        updater_->check(true);
    }
}

void MainWindow::on_update_available(const UpdateInfo& info, bool manual) {
    available_update_ = info;
    update_action_->setText(QStringLiteral("更新到 %1(&U)…").arg(info.version));
    if (!manual && info.version == Updater::skipped_version()) {
        return;  // 用户说过跳过这个版本：不再提醒，菜单里照样能更新
    }
    if (!manual && tray_ != nullptr && (!isVisible() || !idle())) {
        // 正在看视频、或者缩在托盘里：只弹个托盘通知，不打断
        tray_->show_message(QStringLiteral("ST-Player 有新版本 %1").arg(info.version),
                            QStringLiteral("点这里查看更新内容"), [this] {
                                show_from_tray();
                                if (available_update_) {
                                    show_update_prompt(*available_update_, false);
                                }
                            });
        return;
    }
    show_update_prompt(info, manual);
}

void MainWindow::show_update_prompt(const UpdateInfo& info, bool manual) {
    if (update_prompt_) {
        update_prompt_->raise();
        update_prompt_->activateWindow();
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Information, QStringLiteral("发现新版本"),
                                QStringLiteral("ST-Player %1 发布了（你现在用的是 %2）。")
                                    .arg(info.version, QLatin1String(kVersion)),
                                QMessageBox::NoButton, this);
    if (!info.notes.isEmpty()) {
        box->setInformativeText(QStringLiteral("更新内容：\n%1").arg(info.notes));
    }
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);  // 和设置窗口一样：开着提示照样能操作播放器
    QPushButton* update = box->addButton(QStringLiteral("立即更新"), QMessageBox::AcceptRole);
    // 跳过只影响自动检查，所以只在自动弹出的提示里给
    QPushButton* skip = manual ? nullptr : box->addButton(QStringLiteral("跳过这个版本"), QMessageBox::DestructiveRole);
    box->addButton(QStringLiteral("以后再说"), QMessageBox::RejectRole);
    box->setDefaultButton(update);
    connect(box, &QMessageBox::buttonClicked, this, [this, info, update, skip](QAbstractButton* button) {
        if (button == update) {
            start_update_download(info);
        } else if (skip != nullptr && button == skip) {
            Updater::skip_version(info.version);
        }
    });
    update_prompt_ = box;
    box->show();
}

void MainWindow::start_update_download(const UpdateInfo& info) {
    if (!running_installed_copy()) {
        // 安装包会装到安装版的目录去，装完打开的也是那一份：对直接运行的 exe 没意义
        QMessageBox::information(this, QStringLiteral("更新"),
                                 QStringLiteral("现在运行的不是用安装包装的程序（比如直接运行编译出来的 exe），没法自动更新。\n"
                                                "请用 ST-Player %1 的安装包手动安装。")
                                     .arg(info.version));
        return;
    }
    if (updater_->downloading()) {
        if (update_progress_) {
            update_progress_->raise();
        }
        return;
    }
    auto* progress = new QProgressDialog(QStringLiteral("正在下载新版本…"), QStringLiteral("取消"), 0, 1000, this);
    progress->setWindowTitle(QStringLiteral("更新到 %1").arg(info.version));
    progress->setWindowModality(Qt::NonModal);  // 下载时照样能看视频
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    // 点"取消"、关掉窗口都会发 canceled
    connect(progress, &QProgressDialog::canceled, this, [this, progress] {
        updater_->cancel_download();
        progress->deleteLater();
    });
    update_progress_ = progress;
    progress->show();
    updater_->download(info);
}

void MainWindow::show_install_prompt() {
    if (update_prompt_) {
        update_prompt_->close();  // 换成这个提示（同时只开一个）
    }
    const QString version = available_update_ ? available_update_->version : QString();
    auto* box = new QMessageBox(QMessageBox::Question, QStringLiteral("更新"),
                                QStringLiteral("新版本 %1 下载好了，现在安装吗？").arg(version), QMessageBox::NoButton,
                                this);
#if defined(__APPLE__)
    box->setInformativeText(
        QStringLiteral("即将打开安装包镜像（.dmg）并退出当前播放器，请在打开的窗口中将 ST-Player 拖入「应用程序」文件夹完成覆盖升级。"));
#else
    box->setInformativeText(QStringLiteral("安装时播放器会先关闭（正在看的进度会记下），装好后自动重新打开。"));
#endif
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);
    QPushButton* install = box->addButton(QStringLiteral("现在安装"), QMessageBox::AcceptRole);
    box->addButton(QStringLiteral("以后再说"), QMessageBox::RejectRole);
    box->setDefaultButton(install);
    connect(box, &QMessageBox::buttonClicked, this, [this, install](QAbstractButton* button) {
        if (button == install) {
            install_update();
        }
    });
    update_prompt_ = box;
    box->show();
}

void MainWindow::install_update() {
#if defined(__APPLE__)
    if (!QProcess::startDetached(QStringLiteral("/usr/bin/open"), {downloaded_installer_})) {
        QMessageBox::warning(this, QStringLiteral("更新"),
                             QStringLiteral("没能自动打开安装包镜像，可以手动双击安装：\n%1")
                                 .arg(QDir::toNativeSeparators(downloaded_installer_)));
        return;
    }
    log_info("打开 macOS 新版本镜像：{}，播放器退出", downloaded_installer_.toStdString());
    request_quit();
#else
    // /SILENT：只显示安装进度，不问问题；/RELAUNCH=1：装完自动重新打开（安装脚本 installer.iss 里的约定）。
    // 安装程序开始装之前还会用 --quit 让播放器退出，这里先自己退，免得它等
    const QStringList arguments{QStringLiteral("/SILENT"), QStringLiteral("/SUPPRESSMSGBOXES"),
                                QStringLiteral("/NORESTART"), QStringLiteral("/RELAUNCH=1")};
    if (!QProcess::startDetached(downloaded_installer_, arguments)) {
        QMessageBox::warning(this, QStringLiteral("更新"),
                             QStringLiteral("安装程序没能启动。可以手动运行它：\n%1")
                                 .arg(QDir::toNativeSeparators(downloaded_installer_)));
        return;
    }
    log_info("运行新版本的安装程序：{}，播放器退出", downloaded_installer_.toStdString());
    request_quit();
#endif
}

void MainWindow::update_tray_tooltip() {
    if (tray_ == nullptr) {
        return;
    }
    const AppSettings settings = AppSettings::load();
    QString tip = QStringLiteral("%1\n截图 %2 · 贴图 %3")
                      .arg(kAppTitle, hotkey_text(settings.hotkey(HotkeyAction::Capture)),
                           hotkey_text(settings.hotkey(HotkeyAction::Pin)));
#if defined(MP_LAN_BRIDGE)
    if (lan_bridge_ != nullptr && lan_bridge_->status().connected && !lan_bridge_->status().peer_name.isEmpty()) {
        tip += QStringLiteral("\n互通：已连 %1").arg(lan_bridge_->status().peer_name);
    }
#endif
    tray_->set_default_tooltip(tip);
}

void MainWindow::report_hotkey_problems(const QStringList& problems) {
    if (problems.isEmpty()) {
        return;
    }
    for (const QString& problem : problems) {
        log_warn("{}", problem.toStdString());
    }
    if (tray_ != nullptr) {
        tray_->show_message(QStringLiteral("快捷键没有生效"),
                            QStringLiteral("%1\n可以在设置里换一个").arg(problems.join(QLatin1Char('\n'))),
                            [this] { show_settings(SettingsPage::Hotkeys); });
    }
}

// ============================================================================
// 控制器回调
// ============================================================================

void MainWindow::on_opening_started(const QString& source) {
    // 要换着放别的了：正在看的那一集先记下看到哪了（新的打不开时它还接着放，之后照常记）
    save_episode_progress(true);
    opening_source_ = source;
    update_status_overlay();
}

void MainWindow::on_open_failed(const QString& source, const QString& message) {
    // 去掉广告的列表打不开（比如那一刻 CDN 给某个分片回了网页）：不去广告、按原地址再试一次，
    // 最坏也和没有这个功能时一样。只试一次：episode_ads_ 清掉后再失败就照常报错
    if (episode_ads_ && pending_episode_ && episode_url(*pending_episode_) == source) {
        log_warn("去掉广告后打不开（{}），改用原地址再试一次", message.toStdString());
        episode_ads_.reset();
        controller_->open(source, pending_episode_->start);
        return;
    }
    // 直播频道打不开：还有别的线路就自动换下一条（直播源里的地址常有失效的），都试过了才报错
    std::optional<LivePlay> failed_live;
    if (pending_live_ && pending_live_->url() == source) {
        if (pending_live_->line + 1 < pending_live_->line_count()) {
            LivePlay next = *pending_live_;
            ++next.line;
            log_warn("直播线路打不开（{}），换第 {} 条", message.toStdString(), next.line + 1);
            osd_->show_message(QStringLiteral("第 %1 条线路打不开，换第 %2 / %3 条…")
                                   .arg(next.line)
                                   .arg(next.line + 1)
                                   .arg(next.line_count()));
            pending_live_ = next;
            controller_->open(next.url(), 0.0);
            return;
        }
        failed_live = pending_live_;
    }
    pending_live_.reset();
    pending_encrypted_.reset();
    episode_ads_.reset();
    const QString episode = episode_title(source);  // 视频源里的一集：说剧名第几集，不说那串地址
    const std::optional<EpisodePlay> failed_episode = episode_for(source);  // 提示框里能直接换源
    pending_episode_.reset();
    update_status_overlay();
    if (options_.auto_exit) {
        QApplication::exit(1);  // 脚本化使用：不弹框，直接以错误码退出
        return;
    }
    QString text;
    if (failed_live) {
        text = QStringLiteral("直播「%1」\n\n%2\n\n%3直播源里的地址常常失效：换个频道，或者在「设置 → 直播源」里换个列表试试。")
                   .arg(failed_live->name(), message,
                        failed_live->line_count() > 1
                            ? QStringLiteral("这个频道的 %1 条线路都试过了，都打不开。").arg(failed_live->line_count())
                            : QString());
    } else if (!episode.isEmpty()) {
        text = QStringLiteral("%1\n\n%2\n\n这一集现在打不开，可能是视频源的服务器出了问题。"
                              "可以点「换源」换个视频源接着看，或者在「选集」里换一条线路试试。")
                   .arg(episode, message);
    } else {
        text = QStringLiteral("%1\n\n%2").arg(qstr(redact_credentials(source.toStdString())), message);
        if (is_network(source)) {
            text += QStringLiteral("\n\n请确认地址正确、网络通畅，且是直接的媒体地址（不是网页地址）。");
        }
    }
#if defined(MP_VIDEO_SOURCES)
    if (failed_episode) {
        // 视频源里的一集打不开：提示框里带一个「换源…」，点了直接在别的源里找这一集
        QMessageBox box(QMessageBox::Warning, QStringLiteral("无法播放"), text, QMessageBox::Close, this);
        QPushButton* switch_button = box.addButton(QStringLiteral("换源…"), QMessageBox::AcceptRole);
        box.setDefaultButton(switch_button);
        box.exec();
        if (box.clickedButton() == switch_button) {
            show_switch_source(*failed_episode, failed_episode->start);
        }
        return;
    }
#endif
    QMessageBox::warning(this, QStringLiteral("无法播放"), text);
}

void MainWindow::on_media_opened() {
    close_image();  // 看着图时打开了视频、音乐：等它真正打开了再离开看图页（打不开时图片还在）
    // 刚打开的是解锁出来的加密视频/音乐，就记下它的加密信息；普通文件则清掉上一个的
    if (pending_encrypted_ && pending_encrypted_->path == controller_->current_source()) {
        encrypted_ = std::move(pending_encrypted_);
    } else {
        encrypted_.reset();
    }
    pending_encrypted_.reset();
    // 视频源里的一集也一样：打开的正是它就记下（上一集 / 下一集、继续观看要用），打开的是别的就清掉
    bool skipped_intro = false;  // 这一集是跳过片头开始的：下面的提示里说一声
    if (pending_episode_ && episode_url(*pending_episode_) == controller_->current_source()) {
        episode_ = std::move(pending_episode_);
        episode_position_ = episode_->start;
        const double duration = controller_->duration();
        episode_duration_ = std::isfinite(duration) && duration > 0.0 ? duration : 0.0;
        skipped_intro = pending_skipped_intro_;
#if defined(MP_VIDEO_SOURCES)
        episode_skip_ = load_episode_skip(episode_->video.name);
#endif
        outro_skipped_ = false;
    } else {
        episode_.reset();
    }
    pending_episode_.reset();
    // 直播频道也一样：打开的正是它就记下（换台、换线路、「频道」要用）
    if (pending_live_ && pending_live_->url() == controller_->current_source()) {
        live_ = std::move(pending_live_);
    } else {
        live_.reset();
    }
    pending_live_.reset();
    const MediaInfo& info = *controller_->info();
    // 剧集的地址多是 index.m3u8，标题用"剧名 第01集"；直播用频道名
    const QString title = episode_ ? episode_->title() : live_ ? live_->name() : qstr(info.title);
    setWindowTitle(QStringLiteral("%1 - %2").arg(title, kAppTitle));

    if (controller_->has_video()) {
        stack_->setCurrentWidget(video_);
    } else {
        QStringList parts;
        for (const std::string& part : {info.artist, info.album}) {
            if (!part.empty()) {
                parts << qstr(part);
            }
        }
        if (parts.isEmpty() && !info.audio_codec.empty()) {
            parts << QStringLiteral("%1 · %2 Hz").arg(qstr(info.audio_codec)).arg(info.sample_rate);
        }
        audio_page_->set_media(title, parts.join(QStringLiteral(" · ")));
        if (stack_->indexOf(audio_page_) < 0) {
            stack_->addWidget(audio_page_);
        }
        stack_->setCurrentWidget(audio_page_);
    }
    if (mini_mode_) {
        sync_mini_stack_pages();
    }

    const double duration = controller_->duration();
    const bool can_seek = controller_->seekable();
    const int range_max = can_seek ? static_cast<int>(duration * 1000.0) : 0;
    seek_slider_->setEnabled(can_seek);
    seek_slider_->setRange(0, range_max);
    seek_slider_->setValue(0);
    seek_slider_->set_buffered(-1);  // 上一个视频的缓存进度不要留着
    mini_seek_slider_->setEnabled(can_seek);
    mini_seek_slider_->setRange(0, range_max);
    mini_seek_slider_->setValue(0);
    mini_seek_slider_->set_buffered(-1);
    if (mini_progress_line_ != nullptr) {
        mini_progress_line_->set_progress(0.0);
        mini_progress_line_->set_buffered(0.0);
    }
    mini_hover_paused_ = false;
    update_mini_title();
    update_actions();
    update_time_label(0.0);

    const QString source = controller_->current_source();
    if (!is_network(source)) {
        last_directory_ = QFileInfo(source).absolutePath();
    }
    if (episode_) {
        // 剧集不进"最近打开"：地址又长又可能带着访问令牌，看到哪由"继续观看"记着。刚开始放就记一笔
        save_episode_progress(true);
    } else if (!live_) {
        add_recent(source);  // 直播频道也不进：在影视窗口的直播页里找
    }
    fit_window_to_video();
    update_status_overlay();
    if (mini_mode_) {
        // 自动连播下一集或在影视窗口点开新剧时，如果鼠标此刻不在小屏上，立刻静默暂停并等待移入，避免突然出声
        if (!mini_hover_active()) {
            mini_hovered_ = true;
            apply_mini_hover(false);
        } else {
            update_mini_edge_bars();
        }
    }
    QString message = info.live || live_ ? QStringLiteral("直播：%1").arg(title) : title;
    if (live_) {
        message += QStringLiteral("（%1").arg(live_->group_name());
        if (live_->line_count() > 1) {
            message += QStringLiteral(" · 第 %1 / %2 条线路").arg(live_->line + 1).arg(live_->line_count());
        }
        message += QStringLiteral("）    PageUp / PageDown 换台");
    }
    if (skipped_intro) {
        message += QStringLiteral("    已跳过片头 %1").arg(qstr(format_duration(episode_->start)));
    }
    if (episode_ && episode_ads_ && episode_ads_->removed_count() > 0) {
        message += QStringLiteral("    已跳过 %1 处插播广告（约 %2 秒）")
                       .arg(episode_ads_->removed_count())
                       .arg(std::lround(episode_ads_->removed_seconds()));
    }
    // 广告提示已读完：Demuxer 内部已持有所需引用，主窗口立即放手，避免切源/取消时拖住分片预下载线程和缓存
    episode_ads_.reset();
    if (encrypted_ && !encrypted_->file.owner) {
        message += QStringLiteral("    %1 分享 · %2 · 已禁止截屏录屏")
                       .arg(encrypted_->file.owner_email, format_expiry(encrypted_->file.expires_at));
    }
    if (!mini_mode_ || mini_hovered_) {
        osd_->show_message(message, kOsdLongMs);
    }
}

void MainWindow::on_media_closed() {
    // 关掉了正在看的剧集（Ctrl+W、退出、换成看图）：用最后报告的位置记一笔，之后就不算在看剧了
    save_episode_progress(true);
    episode_.reset();
    live_.reset();
    episode_ads_.reset();  // 这一集的去广告列表和分片预下载（几个下载线程、几段缓存）用不着了
    if (!image_mode()) {
        encrypted_.reset();  // 看图时关掉的是后台的播放器，看着的那张加密图片还在
        if (mini_mode_ && !controller_->opening()) {
            exit_mini_mode(false);
        }
    }
    mini_hover_paused_ = false;
    setWindowTitle(kAppTitle);
    update_mini_title();
    show_idle_page();
    // 开着影视窗口时：放完、停下以后播放窗口收起来，回到影视窗口。下一集、换源这种马上又打开的不算（稍等一下再看
    // 是不是还空着）；弹着"打不开"的提示时也不收（提示框跟着播放窗口）
    if (library_page_ != nullptr && library_page_->isVisible()) {
        QTimer::singleShot(kAutoHideDelayMs, this, [this] {
            if (idle() && !controller_->opening() && isVisible() && QApplication::activeModalWidget() == nullptr) {
                stop_and_hide_player();
                show_library();
            }
        });
    }
    seek_slider_->setEnabled(false);
    seek_slider_->setRange(0, 0);
    seek_slider_->set_buffered(-1);
    mini_seek_slider_->setEnabled(false);
    mini_seek_slider_->setRange(0, 0);
    mini_seek_slider_->set_buffered(-1);
    if (mini_progress_line_ != nullptr) {
        mini_progress_line_->set_progress(0.0);
        mini_progress_line_->set_buffered(0.0);
    }
    time_label_->setText(QStringLiteral("--:-- / --:--"));
    mini_time_label_->setText(QStringLiteral("--:-- / --:--"));
    on_state_changed(PlayerController::State::Idle);
    update_actions();
    update_status_overlay();
    if (!controller_->opening()) {
        trim_process_memory();
    }
}

void MainWindow::on_state_changed(PlayerController::State state) {
    const bool playing = state == PlayerController::State::Playing;
    if (playing) {
        mini_hover_paused_ = false;
    }
    // 播放按钮在主题色圆底上，图标固定用深色；小屏扁平按钮在深色渐变底上，用默认浅色图标
    play_pause_action_->setIcon(make_icon(playing ? Icon::Pause : Icon::Play, theme::kOnAccent));  // 主色底上用深色
    play_pause_action_->setText(playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    play_pause_action_->setToolTip(playing ? QStringLiteral("暂停 (空格)") : QStringLiteral("播放 (空格)"));
    if (mini_play_button_ != nullptr) {
        mini_play_button_->setIcon(make_icon(playing ? Icon::Pause : Icon::Play));
        mini_play_button_->setToolTip(playing ? QStringLiteral("暂停 (空格)") : QStringLiteral("播放 (空格)"));
    }
    if (state == PlayerController::State::Paused) {
        // 摸鱼移走自动暂停可能很频繁：沿用 10 秒节流避免频繁写盘和云同步；手动暂停/老板键立即保存
        save_episode_progress(!mini_auto_pausing_);
    }
}

void MainWindow::on_position_changed(double seconds) {
    if (episode_) {
        const double previous = episode_position_;
        episode_position_ = seconds;
        save_episode_progress(false);
        maybe_skip_outro(previous, seconds);
    }
    if (seek_slider_->dragging() || (mini_seek_slider_ != nullptr && mini_seek_slider_->dragging())) {
        return;  // 用户正在拖，别把滑块抢回去
    }
    const int ms = static_cast<int>(seconds * 1000.0);
    {
        const QSignalBlocker blocker(seek_slider_);
        seek_slider_->setValue(ms);
    }
    if (mini_seek_slider_ != nullptr) {
        const QSignalBlocker blocker(mini_seek_slider_);
        mini_seek_slider_->setValue(ms);
        if (mini_progress_line_ != nullptr && mini_seek_slider_->maximum() > 0) {
            mini_progress_line_->set_progress(static_cast<double>(ms) / mini_seek_slider_->maximum());
        }
    }
    update_time_label(seconds);
}

void MainWindow::update_status_overlay() {
    if (!unlocking_path_.isEmpty()) {
        status_->show_status(QStringLiteral("正在验证…"),
                             QStringLiteral("%1  ·  向服务器要钥匙（要联网）  ·  按 Esc 取消")
                                 .arg(QFileInfo(unlocking_path_).fileName()));
    } else if (controller_->opening()) {
        QString name = episode_title(opening_source_);
        if (name.isEmpty()) {
            name = live_title(opening_source_);  // 直播频道：说频道名，不说那串地址
        }
        if (name.isEmpty()) {
            name = short_name(opening_source_);
        }
        status_->show_status(QStringLiteral("正在打开…"), QStringLiteral("%1  ·  按 Esc 取消").arg(name));
    } else if (controller_->buffering()) {
        status_->show_status(QStringLiteral("正在缓冲…"), QStringLiteral("网速跟不上时会自动暂停，缓冲够了继续"));
    } else {
        status_->hide_status();
    }
}

// 网速：每半秒看一次一共收了多少视频数据（分片预下载、直接打开的网络视频都会记，见 media/net_stats.h），
// 算出每秒多少，和上一次的平均一下免得数字乱跳；写在「正在打开 / 正在缓冲」的转圈下面。
// 这次转圈期间一个字节都没记到（比如没走这两条路的直播流、正在验证加密文件）就不显示，免得写个 0
void MainWindow::update_speed() {
    const std::uint64_t bytes = received_bytes();
    const qint64 now = speed_clock_.elapsed();
    const std::uint64_t delta = bytes - speed_bytes_;
    const qint64 elapsed = now - speed_ms_;
    speed_bytes_ = bytes;
    speed_ms_ = now;
    if (!status_->isVisible() || elapsed <= 0) {
        speed_rate_ = -1.0;
        speed_counted_ = false;
        return;
    }
    const double rate = static_cast<double>(delta) * 1000.0 / static_cast<double>(elapsed);
    speed_rate_ = speed_rate_ < 0 ? rate : speed_rate_ * 0.5 + rate * 0.5;
    speed_counted_ = speed_counted_ || delta > 0;
    if (!speed_counted_) {
        return;
    }
    // 不到 1 MB/s 写 KB/s（"856 KB/s"），以上写一位小数（"1.2 MB/s"）
    status_->set_speed(speed_rate_ >= 1024.0 * 1024.0
                           ? QStringLiteral("%1 MB/s").arg(speed_rate_ / (1024.0 * 1024.0), 0, 'f', 1)
                           : QStringLiteral("%1 KB/s").arg(std::lround(speed_rate_ / 1024.0)));
}

void MainWindow::update_time_label(double position) {
    const MediaInfo* info = controller_->info();
    QString text;
    if (info == nullptr) {
        text = QStringLiteral("--:-- / --:--");
    } else if (info->live) {
        text = QStringLiteral("直播  %1").arg(time_text(position));
    } else {
        const double duration = controller_->duration();
        if (show_remaining_ && std::isfinite(duration)) {
            text = QStringLiteral("-%1 / %2").arg(time_text(std::max(0.0, duration - position)), time_text(duration));
        } else {
            text = QStringLiteral("%1 / %2").arg(time_text(position), time_text(duration));
        }
    }
    time_label_->setText(text);
    if (mini_time_label_ != nullptr) {
        mini_time_label_->setText(text);
    }
}

void MainWindow::update_volume_ui() {
    const int volume = controller_->volume();
    const bool muted = controller_->muted();
    Icon icon = Icon::VolumeHigh;
    if (muted || volume == 0) {
        icon = Icon::VolumeOff;
    } else if (volume < 50) {
        icon = Icon::VolumeLow;
    }
    mute_action_->setIcon(make_icon(icon));
    mute_action_->setChecked(muted);
    mute_action_->setToolTip(muted ? QStringLiteral("取消静音 (M)") : QStringLiteral("静音 (M)"));
    volume_label_->setText(QStringLiteral("%1%").arg(volume));
}

void MainWindow::update_actions() {
    const bool has_media = controller_->has_media();
    const bool can_seek = controller_->seekable();
    const bool image = image_mode();
    for (QAction* action : {play_pause_action_, stop_action_}) {
        action->setEnabled(has_media);
    }
    if (mini_play_button_ != nullptr) {
        mini_play_button_->setEnabled(has_media);
    }
    close_action_->setEnabled(has_media || image);
    media_info_action_->setEnabled(has_media || image);
    media_info_action_->setText(image ? QStringLiteral("图片信息(&I)…") : QStringLiteral("媒体信息(&I)…"));
    for (QAction* action : {back_short_action_, forward_short_action_, back_long_action_, forward_long_action_}) {
        action->setEnabled(can_seek);
    }
    for (QAction* action : {zoom_in_action_, zoom_out_action_, zoom_fit_action_, zoom_actual_action_,
                            rotate_left_action_, rotate_right_action_, delete_image_action_}) {
        action->setEnabled(image);
    }
    // 别人分享的图只能看：复制、标注（能另存）都不让用
    const bool shared = showing_shared_content();
    copy_image_action_->setEnabled(image && !shared);
    edit_image_action_->setEnabled(image && !shared);

    // 加密菜单
    const QString current = current_local_file();
    const bool own_encrypted = encrypted_.has_value() && encrypted_->file.owner;
    encrypt_current_action_->setEnabled(!current.isEmpty() &&
                                        media_kind_of(current.toStdString()) != MediaKind::Encrypted);
    share_current_action_->setEnabled(own_encrypted);
    decrypt_save_action_->setEnabled(own_encrypted);
    account_action_->setText(vault_->logged_in() ? QStringLiteral("账号：%1(&A)…").arg(vault_->email())
                                                 : QStringLiteral("登录 / 注册(&A)…"));
    const bool local = !current_local_file().isEmpty();
    const bool episode = episode_.has_value();  // 看视频源的剧集时，"上一个 / 下一个"是上一集 / 下一集
    const bool live = live_.has_value();        // 看直播时是上一个 / 下一个频道（换台）
    const bool lines = live && live_->line_count() > 1;  // 这个频道有好几条线路：「换线路」
    reveal_action_->setEnabled(local);
    prev_item_action_->setEnabled(local || episode || live);
    next_item_action_->setEnabled(local || episode || live);
    prev_item_action_->setText(episode ? QStringLiteral("上一集") : live ? QStringLiteral("上一个频道") : QStringLiteral("上一个文件"));
    next_item_action_->setText(episode ? QStringLiteral("下一集") : live ? QStringLiteral("下一个频道") : QStringLiteral("下一个文件"));
    // 剧集、直播共用控制栏上那一组按钮，文字跟着换
    next_episode_action_->setText(live ? QStringLiteral("下一个频道") : QStringLiteral("下一集"));
    next_episode_action_->setToolTip(live ? QStringLiteral("下一个频道 (PageDown)") : QStringLiteral("下一集 (PageDown)"));
    episodes_action_->setText(live ? QStringLiteral("频道(&E)…") : QStringLiteral("选集(&E)…"));
    episodes_action_->setToolTip(live ? QStringLiteral("频道：在影视窗口的直播页里换台（正在放的不停）") : QStringLiteral("选集"));
    switch_source_action_->setText(live ? QStringLiteral("换线路(&H)") : QStringLiteral("换源(&H)…"));
    switch_source_action_->setToolTip(live ? QStringLiteral("换线路：这个频道换下一条线路（卡、花屏时用）")
                                           : QStringLiteral("换源：换个视频源放这一集（卡、打不开时用）"));
    episodes_action_->setVisible(episode || live);
    switch_source_action_->setVisible(episode || lines);
    skip_action_->setVisible(episode);
    next_episode_button_->setVisible(episode || live);
    if (mini_next_button_ != nullptr) {
        mini_next_button_->setVisible(episode || live);
    }
    episodes_button_->setVisible(episode || live);
    switch_source_button_->setVisible(episode || lines);
    open_buttons_->setVisible(!episode && !live);
    // 看图时 ←/→ 也翻页。播放时 ←/→ 归快退快进；看图时那几个动作是禁用的，同一个按键不会冲突
    prev_item_action_->setShortcuts(image ? QList<QKeySequence>{QKeySequence(Qt::Key_Left), QKeySequence(Qt::Key_PageUp)}
                                          : QList<QKeySequence>{QKeySequence(Qt::Key_PageUp)});
    next_item_action_->setShortcuts(image
                                        ? QList<QKeySequence>{QKeySequence(Qt::Key_Right), QKeySequence(Qt::Key_PageDown)}
                                        : QList<QKeySequence>{QKeySequence(Qt::Key_PageDown)});
    prev_item_action_->setToolTip(image     ? QStringLiteral("上一个 (← / PageUp)")
                                  : episode ? QStringLiteral("上一集 (PageUp)")
                                  : live    ? QStringLiteral("上一个频道 (PageUp)")
                                            : QStringLiteral("上一个文件 (PageUp)"));
    next_item_action_->setToolTip(image     ? QStringLiteral("下一个 (→ / PageDown)")
                                  : episode ? QStringLiteral("下一集 (PageDown)")
                                  : live    ? QStringLiteral("下一个频道 (PageDown)")
                                            : QStringLiteral("下一个文件 (PageDown)"));
    update_capture_protection();
}

void MainWindow::update_capture_protection() {
    const bool protect = showing_shared_content();
    if (protect == capture_protected_) {
        return;
    }
    // 开不成（极少见）就记成没开，下次界面状态变化时再试
    capture_protected_ = set_capture_protection(*this, protect) && protect;
}

void MainWindow::fit_window_to_video() {
    const MediaInfo* info = controller_->info();
    // 纯音频、专辑封面保持当前大小；用户自己最大化/全屏/小屏摸鱼时也不去动
    if (info == nullptr || !controller_->has_video() || info->cover_art || info->width <= 0 || info->height <= 0 ||
        borderless_ || mini_mode_ || isMaximized()) {
        return;
    }
    const QSize video(info->width, info->height);
    const QRect available = screen()->availableGeometry();
    // 画面区域：不超过原始尺寸，也不超过屏幕的一定比例
    const QSize limit(static_cast<int>(available.width() * kMaxScreenFraction),
                      static_cast<int>(available.height() * kMaxScreenFraction));
    const QSize target = video.boundedTo(limit) == video ? video : video.scaled(limit, Qt::KeepAspectRatio);

    // 窗口 = 画面 + 菜单栏、控制栏等固定部分
    const QSize chrome = size() - video_area_->size();
    resize((target + chrome).expandedTo(minimumSize()));

    // 调整后超出屏幕就挪回来
    QRect frame = frameGeometry();
    if (!available.contains(frame)) {
        frame.moveCenter(available.center());
        move(frame.topLeft());
    }
}

// ============================================================================
// 对话框
// ============================================================================

void MainWindow::show_media_info() {
    if (const MediaInfo* info = controller_->info()) {
        MediaInfoDialog dialog(*info, this);
        dialog.exec();
    }
}

void MainWindow::show_shortcuts() {
    const AppSettings settings = AppSettings::load();
    std::vector<std::pair<QString, QString>> rows = {
        {QStringLiteral("空格"), QStringLiteral("播放 / 暂停")},
        {QStringLiteral("S"), QStringLiteral("停止")},
        {QStringLiteral("← / →"), QStringLiteral("后退 / 前进 10 秒")},
        {QStringLiteral("Ctrl+← / Ctrl+→"), QStringLiteral("后退 / 前进 1 分钟")},
        {QStringLiteral("↑ / ↓ / 滚轮"), QStringLiteral("音量 ±5%")},
        {QStringLiteral("M"), QStringLiteral("静音")},
        {QStringLiteral("F / F11 / 双击"), QStringLiteral("全屏，Esc 退出全屏")},
        {QStringLiteral("P"), QStringLiteral("小屏摸鱼（移入清晰且穿透点击、移走全透明暂停；滑到顶/底边沿唤出控制栏与拖动）")},
        {QStringLiteral("小屏顶/底栏 Ctrl+滚轮 / Alt+滚轮"), QStringLiteral("调观看不透明度 / 等比缩放小屏尺寸")},
        {QStringLiteral("PageUp / PageDown"), QStringLiteral("同一文件夹的上一个 / 下一个文件；看视频源的剧集时是上一集 / 下一集")},
        {QStringLiteral("看图时 ← / →"), QStringLiteral("上一张 / 下一张")},
        {QStringLiteral("看图时 + / - / 滚轮"), QStringLiteral("放大 / 缩小，按住拖动查看")},
        {QStringLiteral("看图时 0 / 1"), QStringLiteral("适应窗口 / 原始大小")},
        {QStringLiteral("看图时 R / Shift+R"), QStringLiteral("向右 / 向左旋转")},
        {QStringLiteral("看图时 E / Ctrl+C / Delete"), QStringLiteral("标注 / 复制图片 / 移到回收站")},
        {QStringLiteral("Ctrl+O"), QStringLiteral("打开文件")},
        {QStringLiteral("Ctrl+U"), QStringLiteral("打开 URL")},
        {QStringLiteral("Ctrl+L"), QStringLiteral("循环播放")},
        {QStringLiteral("Ctrl+I"), QStringLiteral("媒体信息")},
        {QStringLiteral("Ctrl+Shift+R"), QStringLiteral("录制屏幕")},
        {QStringLiteral("Ctrl+Shift+A"), QStringLiteral("录制声音")},
        {QStringLiteral("Ctrl+Alt+R"), QStringLiteral("停止录制（在其它程序里也能按）")},
    };
    // 截图类功能：只列出设了全局快捷键的
    for (int i = 0; i < kHotkeyActionCount; ++i) {
        const auto which = static_cast<HotkeyAction>(i);
        if (!settings.hotkey(which).isEmpty()) {
            rows.emplace_back(hotkey_text(settings.hotkey(which)),
                              QStringLiteral("%1（在其它程序里也能按）").arg(hotkey_action_name(which)));
        }
    }
    rows.emplace_back(QStringLiteral("Ctrl+,"), QStringLiteral("设置（截图类功能的快捷键都能改）"));
    rows.emplace_back(QStringLiteral("Ctrl+W / Ctrl+Q"), QStringLiteral("关闭文件 / 退出"));
    QString html = QStringLiteral("<table cellspacing='6'>");
    for (const auto& [keys, meaning] : rows) {
        html += QStringLiteral("<tr><td style='color:%1; padding-right:18px'>%2</td><td>%3</td></tr>")
                    .arg(theme::kTextSecondary.name(), keys, meaning);
    }
    html += QStringLiteral("</table><p style='color:%1'>点击时间可切换显示剩余时间；拖文件或网址到窗口即可播放。<br>"
                           "截图时：单击选窗口或网页里的控件、拖动框选，Enter 复制、Ctrl+S 保存、Ctrl+T 贴图、Esc 取消，"
                           "方向键微调选区，C 复制鼠标处的颜色；画好的标注点一下就能选中再改，Delete 删除。<br>"
                           "工具栏里还有识别文字、翻译、长截图、录制 GIF。</p>")
                .arg(theme::kTextSecondary.name());
    QMessageBox box(QMessageBox::NoIcon, QStringLiteral("快捷键"), html, QMessageBox::Close, this);
    box.setTextFormat(Qt::RichText);
    box.exec();
}

void MainWindow::show_about() {
    // 按 AGPL 发布：注明许可、不提供担保，并告诉拿到程序的人源码在哪（编译时配了 MP_SOURCE_URL 才显示地址）
    const QString source_url = QString::fromUtf8(kSourceUrl);
    QString license = QStringLiteral("<p>Copyright © 2026 ST-Player Contributors。ST-Player 是自由软件，按 GNU AGPL 3.0 发布，"
                                     "不提供任何担保；许可证全文和第三方组件的许可证在安装目录的 licenses 文件夹里。</p>");
    if (!source_url.isEmpty()) {
        license += QStringLiteral("<p>源码：<a href=\"%1\">%1</a></p>").arg(source_url.toHtmlEscaped());
    }
    QMessageBox::about(this, QStringLiteral("关于"),
                       QStringLiteral("<h3>%1 %2</h3>"
                                      "<p>FFmpeg 解码 · SDL3 音频 · Qt %3 界面</p>"
                                      "<p>支持本地文件和 http / HLS / RTMP / RTSP 网络地址。</p>"
                                      "<p>录屏 · 录音 · 截图 · 贴图 · 识别文字，可以常驻托盘随时使用。</p>"
                                      "<p>加密文件（.stpenc）在本机加密，每次打开联网验证，可以带有效期分享给别人。</p>%4")
                           .arg(kAppTitle, QString::fromLatin1(kVersion), QString::fromLatin1(qVersion()), license));
}

// ============================================================================
// 最近播放与设置
// ============================================================================

void MainWindow::add_recent(const QString& source) {
    recent_.removeAll(source);
    recent_.prepend(source);
    while (recent_.size() > kMaxRecent) {
        recent_.removeLast();
    }
    rebuild_recent_menu();
}

void MainWindow::rebuild_recent_menu() {
    recent_menu_->clear();
    if (recent_.isEmpty()) {
        recent_menu_->addAction(QStringLiteral("（无）"))->setEnabled(false);
    } else {
        for (int i = 0; i < recent_.size(); ++i) {
            const QString& source = recent_[i];
            const QString safe = qstr(redact_credentials(source.toStdString()));
            // 网络地址显示整个 URL（省略中间），本地文件只显示文件名
            const QString shown = is_network(source)
                                      ? recent_menu_->fontMetrics().elidedText(safe, Qt::ElideMiddle, kRecentMenuTextWidth)
                                      : QFileInfo(source).fileName();
            // 前 9 项带数字快捷访问键：&1 ~ &9
            const QString prefix = i < 9 ? QStringLiteral("&%1  ").arg(i + 1) : QStringLiteral("    ");
            QAction* action = recent_menu_->addAction(make_icon(source_icon(source)), prefix + shown);
            action->setToolTip(safe);
            connect(action, &QAction::triggered, this, [this, source] { open_source(source); });
        }
        recent_menu_->addSeparator();
        recent_menu_->addAction(QStringLiteral("清空列表"), this, [this] {
            recent_.clear();
            rebuild_recent_menu();
        });
    }
    start_page_->set_recent(recent_);
}

void MainWindow::load_settings() {
    QSettings settings;
    restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray());
    mini_geometry_ = settings.value(QStringLiteral("mini/geometry")).toRect();
    const int idle_ver = settings.value(QStringLiteral("mini/idleOpacityVersion"), 1).toInt();
    double saved_idle = settings.value(QStringLiteral("mini/idleOpacity"), kMiniIdleOpacityDefault).toDouble();
    // 0.2.18 旧默认写入过 0.25：若用户未改过档位，升级到 v2 自动迁为 0%（全透明）
    if (idle_ver < kMiniIdleOpacityVersion && std::abs(saved_idle - 0.25) < 0.001) {
        saved_idle = kMiniIdleOpacityDefault;
    }
    mini_idle_opacity_ = std::clamp(saved_idle, kMiniIdleOpacityMin, kMiniIdleOpacityMax);
    mini_active_opacity_ =
        std::clamp(settings.value(QStringLiteral("mini/activeOpacity"), 1.0).toDouble(), kMiniActiveOpacityMin, 1.0);
    const int saved_quality =
        std::clamp(settings.value(QStringLiteral("video/qualityMode"), static_cast<int>(VideoWidget::QualityMode::Sharp)).toInt(),
                   static_cast<int>(VideoWidget::QualityMode::Standard), static_cast<int>(VideoWidget::QualityMode::Vivid));
    set_quality_mode(static_cast<VideoWidget::QualityMode>(saved_quality), false);
    recent_ = settings.value(QStringLiteral("recentFiles")).toStringList();
    last_directory_ = settings.value(QStringLiteral("lastDirectory")).toString();

    // 命令行给了非默认音量就用命令行的，否则沿用上次的音量
    const int volume = options_.volume != 100 ? options_.volume : settings.value(QStringLiteral("volume"), 100).toInt();
    const bool muted = settings.value(QStringLiteral("muted"), false).toBool();
    // --auto-exit 是给脚本用的：不沿用界面里记住的"循环播放"，否则永远播不完、退不出
    const bool saved_loop = !options_.auto_exit && settings.value(QStringLiteral("loop"), false).toBool();
    const bool loop = options_.loop || saved_loop;
    loop_override_ = options_.loop || options_.auto_exit;

    // 先设音量再恢复静音：音量条的回调会把"调音量"当成取消静音
    volume_slider_->setValue(volume);
    controller_->set_volume(volume);
    controller_->set_muted(muted);
    volume_override_ = options_.volume != 100;  // 放在 setValue 之后：上面那次程序设置不算用户操作
    loop_action_->setChecked(loop);
    controller_->set_loop(loop);
    update_volume_ui();
    rebuild_recent_menu();
}

void MainWindow::save_settings() {
    QSettings settings;
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    if (mini_geometry_.isValid()) {
        settings.setValue(QStringLiteral("mini/geometry"), mini_geometry_);
    }
    settings.setValue(QStringLiteral("mini/idleOpacity"), mini_idle_opacity_);
    settings.setValue(QStringLiteral("mini/idleOpacityVersion"), kMiniIdleOpacityVersion);
    settings.setValue(QStringLiteral("mini/activeOpacity"), mini_active_opacity_);
    settings.setValue(QStringLiteral("video/qualityMode"), static_cast<int>(video_->quality_mode()));
    settings.setValue(QStringLiteral("recentFiles"), recent_);
    settings.setValue(QStringLiteral("lastDirectory"), last_directory_);
    if (!volume_override_) {
        settings.setValue(QStringLiteral("volume"), controller_->volume());
    }
    settings.setValue(QStringLiteral("muted"), controller_->muted());
    if (!loop_override_) {
        settings.setValue(QStringLiteral("loop"), controller_->loop());
    }
}

// ============================================================================
// 加密文件
// ============================================================================

void MainWindow::open_encrypted(const QString& path, double start_seconds) {
    cancel_unlock(false);
    const quint64 generation = ++unlock_generation_;
    unlocking_path_ = path;
    update_status_overlay();
    vault_->unlock(path, this,
                   [this, path, start_seconds, generation](const std::expected<UnlockedFile, UnlockError>& result) {
                       if (generation != unlock_generation_) {
                           return;  // 已经取消，或者又打开了别的
                       }
                       unlocking_path_.clear();
                       update_status_overlay();
                       on_unlocked(path, start_seconds, result);
                   });
}

void MainWindow::cancel_unlock(bool notify) {
    if (unlocking_path_.isEmpty()) {
        return;
    }
    ++unlock_generation_;  // 服务器晚到的回应直接丢掉
    unlocking_path_.clear();
    update_status_overlay();
    if (notify) {
        osd_->show_message(QStringLiteral("已取消打开"));
    }
}

void MainWindow::on_unlocked(const QString& path, double start_seconds,
                             const std::expected<UnlockedFile, UnlockError>& result) {
    if (!result) {
        handle_unlock_error(path, start_seconds, result.error());
        return;
    }
    if (result->owner) {
        vault_->remember_path(result->file_id, path);  // "我的加密文件"里双击就能直接打开它
    }
    if (media_kind_of(result->name.toStdString()) == MediaKind::Image) {
        show_encrypted_image(path, *result);
        return;
    }
    // 视频、音乐交给播放器：边读边解密，明文不落盘。认不出类型的也交给播放器试试
    pending_encrypted_ = OpenedEncrypted{path, *result};
    controller_->open(path, start_seconds, result->reader, result->name);
}

void MainWindow::show_encrypted_image(const QString& path, const UnlockedFile& file) {
    // 图片不大，整个解密到内存里再交给解码器（和普通图片一样支持动图、EXIF 方向）。
    // 解出来的原始文件数据用完就清零：静态图解码成像素以后马上清；动图交给 WipingBuffer，动图关掉时清
    QByteArray content;
    try {
        crypto::Bytes bytes = file.reader->read_all();
        content = QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
        crypto::wipe(bytes);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("无法打开图片"),
                             QStringLiteral("%1\n\n%2").arg(file.name, QString::fromUtf8(e.what())));
        return;
    }
    bool animated = false;
    if (is_animated_image_format(file.name.toStdString())) {
        auto buffer = std::make_unique<WipingBuffer>();
        buffer->setData(content);  // 和 content 共用同一块内存，不复制
        if (buffer->open(QIODevice::ReadOnly)) {
            animated = image_view_->set_animation(std::move(buffer));
        }
    }
    if (animated) {
        content.clear();  // 动图还在读这块数据：这里只放手，由 WipingBuffer 在动图关掉时清零
    } else {
        const QImage image = load_image_data(content);
        wipe_bytes(content);
        if (image.isNull()) {
            QMessageBox::warning(this, QStringLiteral("无法打开图片"),
                                 QStringLiteral("%1\n\n解密成功了，但这种图片格式系统打不开。\n"
                                                "WebP、HEIC、AVIF 要系统装了对应的图片扩展（在 Microsoft Store 里搜索）。")
                                     .arg(file.name));
            return;
        }
        image_view_->set_image(image);
    }
    // 图已经整个解到内存里了，读取器不再留着：它开着文件，留着的话"删除（移到回收站）"会因为文件被占用而失败
    UnlockedFile kept = file;
    kept.reader.reset();
    enter_image_mode(path, file.name, OpenedEncrypted{path, kept});
}

void MainWindow::handle_unlock_error(const QString& path, double start_seconds, const UnlockError& error) {
    if (options_.auto_exit) {
        QApplication::exit(1);  // 脚本化使用：不弹框，直接以错误码退出
        return;
    }
    using Kind = UnlockError::Kind;
    const QString name = QFileInfo(path).fileName();
    switch (error.kind) {
        case Kind::NotLoggedIn:
            if (ensure_vault_ready(*vault_, this, false, error.message)) {
                open_encrypted(path, start_seconds);
            }
            return;
        case Kind::NeedKey: {
            QMessageBox box(QMessageBox::Information, QStringLiteral("需要你的密钥"),
                            QStringLiteral("%1\n\n%2").arg(name, error.message), QMessageBox::NoButton, this);
            QAbstractButton* enter = box.addButton(QStringLiteral("输入密钥…"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == enter && ensure_vault_ready(*vault_, this, true)) {
                open_encrypted(path, start_seconds);
            }
            return;
        }
        case Kind::NeedShare:
        case Kind::ShareKeyMissing: {
            const QString intro =
                error.kind == Kind::NeedShare
                    ? QStringLiteral("「%1」不是你加密的，你还没有领取过它的分享。\n"
                                     "有对方发来的分享链接的话，粘贴到下面领取，领取后马上打开。")
                          .arg(name)
                    : QStringLiteral("「%1」：%2").arg(name, error.message);
            ShareLinkDialog dialog(*vault_, this, intro);
            if (dialog.exec() == QDialog::Accepted && dialog.accepted()) {
                if (vault_window_) {
                    vault_window_->reload();
                }
                open_encrypted(path, start_seconds);
            }
            return;
        }
        case Kind::Denied:
        case Kind::Failed:
            QMessageBox::warning(this, QStringLiteral("打不开加密文件"), QStringLiteral("%1\n\n%2").arg(name, error.message));
            return;
    }
}

bool MainWindow::showing_shared_content() const { return encrypted_.has_value() && !encrypted_->file.owner; }

void MainWindow::show_encrypt_dialog(QStringList files) {
    if (files.isEmpty()) {
        const QString filter = QStringLiteral("视频、音频和图片 (%1 %2 %3);;所有文件 (*)")
                                   .arg(patterns(video_extensions()), patterns(audio_extensions()),
                                        patterns(image_extensions()));
        files = QFileDialog::getOpenFileNames(this, QStringLiteral("选择要加密的文件"), last_directory_, filter);
        if (files.isEmpty()) {
            return;
        }
    }
    if (!ensure_vault_ready(*vault_, this, true, QStringLiteral("加密文件要先登录 ST-Player 账号，并生成自己的密钥。"))) {
        return;
    }
    EncryptDialog dialog(*vault_, files, this);
    connect(&dialog, &EncryptDialog::file_encrypted, this, [this] {
        if (vault_window_) {
            vault_window_->reload();
        }
    });
    dialog.exec();
}

void MainWindow::show_vault_window() {
    if (!vault_window_) {
        vault_window_ = new VaultWindow(*vault_, this);
        vault_window_->setAttribute(Qt::WA_DeleteOnClose);
        connect(vault_window_, &VaultWindow::open_requested, this, [this](const QString& path) {
            show_from_tray();
            open_source(path);
        });
        connect(vault_window_, &VaultWindow::encrypt_requested, this, [this] { show_encrypt_dialog({}); });
        connect(vault_window_, &VaultWindow::share_link_requested, this, &MainWindow::show_share_link_dialog);
    }
    vault_window_->show();
    vault_window_->raise();
    vault_window_->activateWindow();
}

void MainWindow::show_lan_bridge_window() {
#if defined(MP_LAN_BRIDGE)
    if (lan_bridge_ == nullptr) {
        return;
    }
    if (!lan_bridge_window_) {
        lan_bridge_window_ = new LanBridgeWindow(lan_bridge_, this);
        lan_bridge_window_->setAttribute(Qt::WA_DeleteOnClose);
    }
    lan_bridge_window_->show();
    lan_bridge_window_->raise();
    lan_bridge_window_->activateWindow();
#endif
}

void MainWindow::update_lan_bridge_actions() {
#if defined(MP_LAN_BRIDGE)
    if (lan_bridge_ == nullptr || lan_bridge_window_action_ == nullptr) {
        return;
    }
    const LanBridgeStatus& st = lan_bridge_->status();
    lan_bridge_window_action_->setText(lan_bridge_->tray_summary());
    if (lan_bridge_screen_action_ != nullptr) {
        lan_bridge_screen_action_->setEnabled(st.running && st.connected);
    }
    if (lan_bridge_enable_action_ != nullptr) {
        lan_bridge_enable_action_->setChecked(lan_bridge_->enabled());
    }
    if (lan_bridge_toggle_action_ != nullptr) {
        lan_bridge_toggle_action_->setEnabled(st.running && st.connected);
    }
    if (lan_bridge_local_action_ != nullptr) {
        lan_bridge_local_action_->setEnabled(st.running);
    }
#if defined(__APPLE__)
    if (mac_permissions_action_ != nullptr) {
        const MacPermissionState perms = mac_query_permissions();
        const bool all_ok = perms.accessibility && perms.screen_recording;
        mac_permissions_action_->setText(all_ok ? QStringLiteral("系统权限检测（已全部就绪）…")
                                                : QStringLiteral("系统权限检测（有未授权项！）…"));
    }
#endif
#endif
}

#if defined(__APPLE__)
void MainWindow::schedule_mac_dock_sync() {
    if (mac_dock_sync_pending_) {
        return;
    }
    mac_dock_sync_pending_ = true;
    // 防抖 60ms：等关闭/切换窗口动作完整落定后再判定是否退出程序坞，避免窗口间切换时程序坞闪烁
    QTimer::singleShot(60, this, &MainWindow::sync_mac_dock_visibility);
}

void MainWindow::sync_mac_dock_visibility() {
    mac_dock_sync_pending_ = false;
    if (quitting_) {
        return;
    }
    bool any_regular_window = false;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (w == nullptr || !w->isVisible() || w->isHidden()) {
            continue;
        }
        const Qt::WindowFlags flags = w->windowFlags();
        const Qt::WindowType type = w->windowType();
        if (type != Qt::Window && type != Qt::Dialog) {
            continue;
        }
        // 排除菜单、弹窗、提示框以及带 Qt::Tool 的浮层（截图遮罩、贴图、选区框、小屏摸鱼窗、录屏条）
        if (flags.testFlag(Qt::Tool) || flags.testFlag(Qt::Popup) || flags.testFlag(Qt::ToolTip)) {
            continue;
        }
        if (flags.testFlag(Qt::FramelessWindowHint) && w->testAttribute(Qt::WA_ShowWithoutActivating)) {
            continue;
        }
        any_regular_window = true;
        break;
    }
    mac_set_dock_visible(any_regular_window);
}
#endif

void MainWindow::show_share_link_dialog() {
    ShareLinkDialog dialog(*vault_, this);
    if (dialog.exec() != QDialog::Accepted || !dialog.accepted()) {
        return;
    }
    if (vault_window_) {
        vault_window_->reload();
    }
    if (dialog.open_file_requested()) {
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择对方发给你的加密文件"), last_directory_,
                                                          kEncryptedFilter);
        if (!path.isEmpty()) {
            open_source(path);
        }
    }
}

void MainWindow::show_account() {
    if (vault_->logged_in()) {
        AccountDialog dialog(*vault_, this);
        dialog.exec();
        return;
    }
    // 没登录：登录或注册，成功后接着引导生成（或者输入）密钥，取消也没关系，用到时还会再问
    LoginDialog dialog(*vault_, this);
    if (dialog.exec() == QDialog::Accepted && vault_->logged_in() && !vault_->has_key()) {
        ensure_vault_ready(*vault_, this, true);
    }
}

void MainWindow::share_current() {
    if (!encrypted_ || !encrypted_->file.owner) {
        return;
    }
    if (!ensure_vault_ready(*vault_, this, true, QStringLiteral("分享要用到你的账号和密钥。"))) {
        return;
    }
    const UnlockedFile file = encrypted_->file;
    ShareDialog dialog(*vault_, file.file_id, file.name, this);
    dialog.exec();
}

void MainWindow::decrypt_save_as() {
    if (!encrypted_ || !encrypted_->file.owner) {
        return;
    }
    const OpenedEncrypted current = *encrypted_;
    const QString suggested = QDir(QFileInfo(current.path).absolutePath()).filePath(current.file.name);
    const QString target = QFileDialog::getSaveFileName(this, QStringLiteral("解密另存为"), suggested);
    if (target.isEmpty()) {
        return;
    }
    if (QFileInfo(target) == QFileInfo(current.path)) {
        QMessageBox::warning(this, QStringLiteral("解密另存为"), QStringLiteral("不能保存成加密文件本身，请换个名字"));
        return;
    }
    // 另开一个读取器：正在播放的视频还在用原来那个，两边各读各的
    std::shared_ptr<crypto::StpencReader> reader;
    try {
        reader = std::make_shared<crypto::StpencReader>(fs_path(current.path));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("解密另存为"), QString::fromUtf8(e.what()));
        return;
    }
    if (!reader->unlock(current.file.file_key)) {
        QMessageBox::warning(this, QStringLiteral("解密另存为"), QStringLiteral("加密文件被改动过，解不开了"));
        return;
    }

    QProgressDialog progress(QStringLiteral("正在解密「%1」…").arg(current.file.name), QStringLiteral("取消"), 0, 1000, this);
    progress.setWindowTitle(QStringLiteral("解密另存为"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);  // 小文件一眨眼就完，不闪一下进度框
    progress.setValue(0);
    FileTask task;
    QEventLoop loop;
    bool canceled = false;
    QString error;
    connect(&task, &FileTask::progress, &progress, [&progress](qint64 done, qint64 total) {
        progress.setValue(total > 0 ? static_cast<int>(done * 1000 / total) : 1000);
    });
    connect(&progress, &QProgressDialog::canceled, &task, &FileTask::cancel);
    connect(&task, &FileTask::finished, &loop, [&](bool was_canceled, const QString& message) {
        canceled = was_canceled;
        error = message;
        loop.quit();
    });
    task.start([reader, output = fs_path(target)](const crypto::ProgressCallback& report) {
        return reader->decrypt_to_file(output, report);
    });
    loop.exec();
    progress.reset();
    if (!error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("解密另存为"), error);
        return;
    }
    if (canceled) {
        return;
    }
    // 恢复原文件的修改时间：解出来的和加密前的一模一样
    if (current.file.modified > 0) {
        QFile file(target);
        if (file.open(QIODevice::ReadWrite)) {
            file.setFileTime(QDateTime::fromSecsSinceEpoch(current.file.modified), QFileDevice::FileModificationTime);
        }
    }
    osd_->show_message(QStringLiteral("已解密保存：%1").arg(QFileInfo(target).fileName()), kOsdLongMs);
}

}  // namespace mp::ui
