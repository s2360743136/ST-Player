#pragma once

#include <QElapsedTimer>
#include <QMainWindow>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <expected>
#include <optional>

#include "media_folder.h"
#include "mediaplayer/options.h"
#include "player_controller.h"
#include "settings_dialog.h"
#include "live_sources.h"
#include "updater.h"
#include "vault.h"
#include "video_sources.h"
#include "video_sync.h"
#include "video_widget.h"

class QAction;
class QFrame;
class QGridLayout;
class QLabel;
class QMenu;
class QMessageBox;
class QProgressDialog;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;

namespace mp {
class HlsAdFilter;
}

namespace mp::ui {

class AudioPage;
class FlatSlider;
class ImageView;
class LanBridgeController;
class LanBridgeWindow;
class LibraryWindow;
class MiniProgressLine;
class OsdLabel;
class RecordingBar;
class RecordingController;
class ScreenshotController;
class StartPage;
class StatusOverlay;
class TrayIcon;
class VaultWindow;

// 主窗口：菜单栏 + 画面区（起始页 / 音频页 / 视频 / 看图，上面叠着提示层）+ 底部控制栏。
// 播放操作都转给 PlayerController；图片不经过播放引擎，直接在看图页里显示，控制栏换成看图工具。
// 同一个文件夹里的视频、音频、图片可以用"上一个 / 下一个"连着看。
// 常驻模式下（有托盘、不是 --auto-exit）点关闭按钮只是缩到托盘，程序继续在后台提供截图、贴图、录制。
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const Options& options, QWidget* parent = nullptr);
    ~MainWindow() override;

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // 打开文件或网络地址（异步）；start_seconds 只用于命令行的 --start
    void open_source(const QString& source, double start_seconds = 0.0);
    // 进入/退出全屏。用"无边框窗口铺满屏幕"实现，不是系统的独占全屏（见 toggle_fullscreen 的注释）
    void toggle_fullscreen();
    // 进入/退出小屏摸鱼模式：无边框置顶小窗 + 隐藏任务栏 + 鼠标移入清晰恢复播放、移走全透明自动暂停
    void toggle_mini_mode();
    // 全局快捷键触发的小屏摸鱼切换：全透明或老板键隐藏态下也能直接退出或进入摸鱼模式
    void on_global_mini_mode();
    // 关闭摸鱼和小窗播放窗口：退出摸鱼、停播（保留观看进度）并收起/关闭播放窗口
    void close_mini_and_player();
    // 老板键：全局一键隐藏播放窗口与影视窗口并暂停声音，再按一次恢复原状
    void toggle_boss_hide();
    // 启动时显示哪个窗口：配了视频源、没带要放的文件时打开影视窗口，否则显示播放窗口。显示了播放窗口返回 true
    bool show_initial(bool has_input);

    // 是否常驻托盘：关掉窗口后程序继续运行（系统没有通知区域、或 --auto-exit 脚本运行时为 false）
    [[nodiscard]] bool resident() const noexcept { return resident_; }
    // 从托盘里把窗口叫出来（显示、还原最小化、切到前台）
    void show_from_tray();
    // 又启动了一次播放器：新进程把命令行转交过来（见 SingleInstance），按它显示窗口或打开文件
    void handle_remote_arguments(const QStringList& arguments);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    // ---- 搭界面 ----
    void create_actions();
    void create_menus();
    void create_tray_menu();
    QWidget* create_video_area();
    void create_mini_overlays();
    QFrame* create_control_bar();
    void connect_controller();

    // ---- 常驻托盘 ----
    void hide_to_tray();
    // 真正退出（菜单"退出"、托盘"退出"）：常驻模式下点关闭按钮只是缩到托盘，退出要走这里
    void request_quit();
    // 打开设置窗口（page：先显示哪一页，如从翻译窗口点"翻译服务设置"时直接到翻译页）。
    // 不是模态的：开着设置照样能操作播放器；同时只开一个，已经开着就切到那一页、提到前面。
    // on_top：从置顶的翻译窗口、贴图旁边打开时置顶，否则会被它们挡住；平时不置顶，
    // 免得切到浏览器复制密钥时被设置窗口盖住
    void show_settings(SettingsPage page = SettingsPage::General, bool on_top = false);
    // 设置窗口点了"确定"（已经保存）：重新注册快捷键、刷新托盘提示、起始页、同步视频源
    void apply_saved_settings();
    void update_tray_tooltip();
    // 全局快捷键被占用等问题，用托盘通知告诉用户
    void report_hotkey_problems(const QStringList& problems);

    // ---- 看图 ----
    // 当前打开的加密文件：磁盘上的 .stpenc 路径 + 解开后的信息（原文件名、是不是自己的、分享有效期……）
    struct OpenedEncrypted {
        QString path;
        UnlockedFile file;
    };

    // 在看图页显示一张图片（不经过播放引擎）。读不了时弹框说明，当前内容不受影响
    void open_image(const QString& path);
    // 图已经装进看图页（从文件读的，或者加密文件解密出来的）：切到看图页、更新界面。
    // path 是磁盘上的文件，name 是显示的文件名；encrypted 是加密文件的信息，普通图片为空
    void enter_image_mode(const QString& path, const QString& name, std::optional<OpenedEncrypted> encrypted);
    void close_image();
    [[nodiscard]] bool image_mode() const;
    void update_image_ui();
    void show_image_info();
    void delete_current_image();
    // 当前打开的本地文件（看图时是图片，播放时是媒体文件）；网络地址、没打开文件时为空
    [[nodiscard]] QString current_local_file() const;
    // 同一个文件夹里的上一个（-1）/ 下一个（+1）文件，视频、音频、图片都算
    void show_neighbor(int step);

    // ---- 加密文件 ----
    // 打开 .stpenc：先联网要钥匙（异步，可以按 Esc 取消），解开以后按原文件的类型看图或者播放
    void open_encrypted(const QString& path, double start_seconds);
    void on_unlocked(const QString& path, double start_seconds, const std::expected<UnlockedFile, UnlockError>& result);
    // 打不开时按原因引导：登录、输入密钥、领取分享，办完了自动再打开一次
    void handle_unlock_error(const QString& path, double start_seconds, const UnlockError& error);
    void show_encrypted_image(const QString& path, const UnlockedFile& file);
    // 放弃正在进行的解锁（又打开了别的、按了 Esc）；notify：在画面上说一声"已取消"
    void cancel_unlock(bool notify);
    // 加密文件对话框；files 为空时先让用户选
    void show_encrypt_dialog(QStringList files);
    void show_vault_window();
    void show_lan_bridge_window();
    void update_lan_bridge_actions();
#if defined(__APPLE__)
    void schedule_mac_dock_sync();
    void sync_mac_dock_visibility();
#endif
    void show_share_link_dialog();
    void show_account();
    void share_current();
    void decrypt_save_as();
    // 正在看的是别人分享的加密文件：只能看，不能复制图片、标注（标注窗口能另存）
    [[nodiscard]] bool showing_shared_content() const;
    // 看别人分享的内容时打开截图、录屏保护（见 capture_guard.h），换成别的内容就关掉。随 update_actions 一起调
    void update_capture_protection();

    // ---- 视频源（自己配置的苹果CMS 接口；窗口和设置页可以在编译时整个去掉，见 MP_ENABLE_VIDEO_SOURCES）----
    // 回到影视首页：正在放的、正在看的图先关掉
    void show_library();
    // 设置里有没有启用的视频源：没有就不显示"影视首页"菜单（启动时、设置改完后调用）
    void update_library_action();
    // 没在放东西时显示的页面：配置了视频源就是影视页，没有就是原来的起始页（拖文件进来打开）
    void show_idle_page();
    // 影视页第一次要显示时才建（没配置视频源的人用不到它）
    void ensure_library_page();
    // 控制栏左边的「影视」：配了视频源才有（点了把影视窗口拿到前面，正在放的不停）
    void update_chrome();
    // 播放窗口拿到前面来（藏着、最小化了都要出来）
    void show_player();
    // 不看了：停下来（剧集的进度在关掉时记下）、退出全屏、播放窗口收起来
    void stop_and_hide_player();
    // 配了（启用了）视频源：有影视窗口
    [[nodiscard]] bool library_available() const;
    // 现在什么都没在放、也没在看图
    [[nodiscard]] bool idle() const;
    // 播放视频源里的一集（视频源窗口、选集、上一集 / 下一集都走这里）
    void play_episode(const EpisodePlay& play);
    // 正在看的这部剧的选集：播放地址都在手上，不用联网
    void show_episode_list();
    // 跳过片头片尾的设置（按剧，见 EpisodeSkip）：正在看的这部剧
    void show_skip_settings();
    // 片尾：正常往前放、从 previous 跨到 now 时过了"离结尾只剩片尾那么长"这条线，就放下一集
    // （自己拖进片尾的不跳；最后一集照常放完）
    void maybe_skip_outro(double previous, double now);
    // 换源：在全部启用的视频源里找同名的片子，对上 play 这一集接着放（集数对上了从 start 秒放）。
    // 这个源卡、打不开时用：控制栏「换源」按钮、右键菜单、打不开时的提示框
    void show_switch_source(const EpisodePlay& play, double start);
    // 上一集（-1）/ 下一集（+1），只在同一条线路里找；没有了返回 false，由调用的地方决定怎么提示
    bool play_neighbor_episode(int step);
    // 把正在看的这一集看到哪了记进观看记录（"继续观看"用）。force=false 时播放中每 10 秒才真正写一次
    void save_episode_progress(bool force);
    // source 是正在打开或正在放的那一集时，返回"剧名 第01集"（接口给的地址多是 index.m3u8，看不出是什么）；否则为空
    [[nodiscard]] QString episode_title(const QString& source) const;
    // 地址是 source 的那一集（正在打开的或者正在放的），不是视频源里的剧集时为空
    [[nodiscard]] std::optional<EpisodePlay> episode_for(const QString& source) const;

    // ---- 直播（直播源里的频道）----
    // 放一个频道（直播页、搜索结果里的直播频道、换台、换线路都走这里）。同一个频道同一条线路正在放就不重开
    void play_live(const LivePlay& play);
    // 换台：同一个分组里的上一个（-1）/ 下一个（+1）频道，到头了接着另一头
    void play_neighbor_channel(int step);
    // 「换线路」：这个频道有几条线路时换下一条（卡、花屏时手动换；打不开会自动换）
    void switch_live_line();
    // 正在打开或正在放的地址是 source 的频道名，不是直播频道时为空
    [[nodiscard]] QString live_title(const QString& source) const;

    // ---- 用户操作 ----
    void show_open_dialog();
    void show_url_dialog();
    void show_media_info();
    void show_shortcuts();
    void show_about();

    // ---- 检查更新 ----
    // 建好更新器；安装版、设置里开着"自动检查更新"时，启动后稍等一会儿查一次，之后每小时看看离上次是否满一天
    void setup_updater();
    // 菜单「检查更新」：已经下好了就问装不装，已经查到新版本就直接提示，否则现在去查
    void check_for_updates();
    void on_update_available(const UpdateInfo& info, bool manual);
    // "发现新版本"提示（不是模态的）：立即更新、跳过这个版本（只在自动检查时有）、以后再说
    void show_update_prompt(const UpdateInfo& info, bool manual);
    // 下载安装包（带进度、可取消）；下好后问一声再装
    void start_update_download(const UpdateInfo& info);
    // "新版本下载好了，现在安装吗"（不是模态的）
    void show_install_prompt();
    // 运行下载好的安装包（静默安装，装完自动重新打开），然后退出播放器
    void install_update();
    void show_context_menu(const QPoint& pos);
    void toggle_pause();
    void stop();
    void seek_by(double delta_seconds);
    void change_volume(int delta);
    void toggle_mute();
    void toggle_loop(bool on);
    void show_controls_temporarily();  // 全屏时鼠标一动就显示控制栏，几秒后自动隐藏
    void set_control_bar_overlay(bool overlay);

    // ---- 小屏摸鱼模式 ----
    void enter_mini_mode();
    // restore_auto_pause：退出小屏回到大窗时，若刚才仅因鼠标移走而被自动暂停则顺带恢复播放；
    // show_normal：是否把还原后的正常窗口显示出来（关窗口、缩托盘、收起播放窗时传 false，避免闪一下）
    void exit_mini_mode(bool restore_auto_pause = true, bool show_normal = true);
    [[nodiscard]] QRect default_mini_geometry() const;
    [[nodiscard]] QRect ensure_mini_geometry_visible(const QRect& rect) const;
    [[nodiscard]] bool cursor_in_mini_window() const;
    [[nodiscard]] bool mini_hover_active() const;
    // force=true 时跳过离开防抖立即按当前鼠标位置同步（切入小屏、菜单关闭、老板键恢复时调用）
    void sync_mini_hover(bool force = false);
    void apply_mini_hover(bool hovered);
    void update_mini_edge_bars();
    void apply_mini_window_overlay_style(bool force = false);
    void update_mini_opacity();
    void set_mini_idle_opacity(double opacity);
    void set_mini_active_opacity(double opacity);
    void resize_mini_preset(int width);
    void scale_mini_by_wheel(int direction);
    void update_mini_title();
    void update_mini_hotkey_hints();
    void sync_mini_stack_pages();
    [[nodiscard]] Qt::Edges mini_resize_edges(const QPoint& window_pos) const;
    [[nodiscard]] bool is_mini_interactive_widget(const QWidget* widget) const;
    void apply_window_topmost(bool topmost);
    void clear_boss_hidden_state();
    // ---- 画质增强 ----
    void set_quality_mode(VideoWidget::QualityMode mode, bool notify = true);
    void populate_quality_menu(QMenu* menu);

    // ---- 控制器回调 ----
    void on_opening_started(const QString& source);
    void on_open_failed(const QString& source, const QString& message);
    void on_media_opened();
    void on_media_closed();
    void on_state_changed(PlayerController::State state);
    void on_position_changed(double seconds);
    void update_status_overlay();
    void update_speed();  // 每半秒：转圈露着时算一次网速写到它下面
    void update_time_label(double position);
    void update_volume_ui();
    void update_actions();
    void fit_window_to_video();

    // ---- 最近播放与设置 ----
    void add_recent(const QString& source);
    void rebuild_recent_menu();
    void load_settings();
    void save_settings();

    // widget 是不是"画面"上的（滚轮调音量、双击全屏只在画面上生效）。起始页、影视页不算：上面有自己要滚动的列表
    [[nodiscard]] bool in_video_area(const QWidget* widget) const;

    Options options_;
    PlayerController* controller_ = nullptr;

    // 画面区
    QFrame* video_area_ = nullptr;
    QGridLayout* video_layout_ = nullptr;  // 一个格子里叠放画面和各种提示层
    QStackedWidget* stack_ = nullptr;
    StartPage* start_page_ = nullptr;
    AudioPage* audio_page_ = nullptr;
    VideoWidget* video_ = nullptr;
    ImageView* image_view_ = nullptr;
    OsdLabel* osd_ = nullptr;
    StatusOverlay* status_ = nullptr;
    // 小屏摸鱼模式的极简悬浮顶栏与底栏（仅鼠标移入小屏时显示，移走立刻隐藏）
    QFrame* mini_top_bar_ = nullptr;
    QLabel* mini_title_label_ = nullptr;
    QToolButton* mini_exit_button_ = nullptr;
    QToolButton* mini_boss_button_ = nullptr;
    QToolButton* mini_close_button_ = nullptr;
    QFrame* mini_bottom_bar_ = nullptr;
    FlatSlider* mini_seek_slider_ = nullptr;
    QToolButton* mini_play_button_ = nullptr;
    QLabel* mini_time_label_ = nullptr;
    QToolButton* mini_next_button_ = nullptr;
    MiniProgressLine* mini_progress_line_ = nullptr;
    QTimer* speed_timer_ = nullptr;
    QElapsedTimer speed_clock_;
    std::uint64_t speed_bytes_ = 0;  // 上一次看时一共收了多少字节
    qint64 speed_ms_ = 0;            // 上一次看的时刻
    double speed_rate_ = -1.0;       // 平均过的网速（字节/秒），转圈藏起来时清成 -1
    bool speed_counted_ = false;     // 这次转圈期间记到过字节（没记到就不显示速度）
    QString image_path_;       // 看图页上的图片文件（加密的图是 .stpenc 文件）；没在看图时为空
    QString image_name_;       // 看图页上显示的文件名（加密的图显示原来的文件名）
    MediaFolder media_folder_;  // "上一个 / 下一个"用的文件夹文件列表（带缓存）

    // 录制（录屏 / 录音）
    RecordingBar* recording_bar_ = nullptr;
    RecordingController* recording_ = nullptr;

    // 常驻托盘、截图
    TrayIcon* tray_ = nullptr;  // 系统没有通知区域时为空

    // 加密文件、账号、分享
    Vault* vault_ = nullptr;
    QPointer<VaultWindow> vault_window_;            // "我的加密文件"窗口（不是模态的，同时只开一个）
    QPointer<SettingsDialog> settings_dialog_;      // 设置窗口（不是模态的，同时只开一个）

    // 检查更新
    Updater* updater_ = nullptr;                    // 脚本运行（--auto-exit）时为空
    std::optional<UpdateInfo> available_update_;    // 查到的新版本（菜单项随之变成"更新到 x.y.z"）
    QString downloaded_installer_;                  // 下载好、核对过、还没装的安装包
    QPointer<QMessageBox> update_prompt_;           // "发现新版本""下载好了"提示（同时只开一个）
    QPointer<QProgressDialog> update_progress_;     // 下载进度
    QString unlocking_path_;                        // 正在向服务器要钥匙的加密文件；没有为空
    quint64 unlock_generation_ = 0;                 // 每次开始/取消解锁加一，过期的结果直接丢掉
    std::optional<OpenedEncrypted> encrypted_;      // 正在看/放的加密文件
    std::optional<OpenedEncrypted> pending_encrypted_;  // 解锁了、正交给播放器打开的加密视频或音乐
    bool capture_protected_ = false;                // 窗口现在开着截图、录屏保护
    // 视频源
    CmsClient* cms_ = nullptr;                      // 接口请求和海报缓存，第一次打开视频源窗口时才创建
    LibraryWindow* library_page_ = nullptr;         // 影视窗口（单独的顶层窗口，和播放窗口分开）；第一次要用时才建
    VideoSync* sync_ = nullptr;                     // 视频源列表、观看记录跟着账号同步
    std::optional<EpisodePlay> episode_;            // 正在放的视频源剧集；放的是别的东西时为空
    std::optional<EpisodePlay> pending_episode_;    // 正交给播放器打开的那一集
    std::shared_ptr<HlsAdFilter> episode_ads_;      // 这一集（m3u8）去插播广告用的播放列表：打开后看去掉了几处
    std::optional<LivePlay> live_;                  // 正在放的直播频道；放的是别的东西时为空（直播不记观看记录）
    std::optional<LivePlay> pending_live_;          // 正交给播放器打开的那个频道（打不开时按它换下一条线路）
    double episode_position_ = 0.0;                 // 这一集最近报告的播放位置：关掉以后就问不到了，先记着
    double episode_duration_ = 0.0;                 // 这一集的总时长（秒），不知道时为 0
    EpisodeSkip episode_skip_;                      // 正在看的这部剧的跳过片头片尾（打开一集时读一次，改了设置马上更新）
    bool pending_skipped_intro_ = false;            // 正交给播放器打开的那一集是跳过片头开始的（打开后提示一下）
    bool outro_skipped_ = false;                    // 这一集已经因为片尾放了下一集（别再跳一次）
    QElapsedTimer episode_saved_;                   // 上次写观看记录的时间
    ScreenshotController* screenshot_ = nullptr;
    LanBridgeController* lan_bridge_ = nullptr;
    QPointer<LanBridgeWindow> lan_bridge_window_;
    bool resident_ = false;
    bool quitting_ = false;     // 正在真正退出：closeEvent 不再缩到托盘

    // 控制栏：播放时是进度条和播放按钮，看图时换成看图工具（两组按钮放在同一个控制栏里，全屏浮层、自动隐藏都共用）
    QVBoxLayout* central_layout_ = nullptr;
    QFrame* control_bar_ = nullptr;
    QWidget* playback_controls_ = nullptr;
    QWidget* image_controls_ = nullptr;
    // 看视频源的剧集时：显示"下一集""选集""换源"，藏起"打开文件""打开网址"；
    // 看直播时同一组按钮是"下一个频道""频道""换线路"
    QToolButton* next_episode_button_ = nullptr;
    QToolButton* back_button_ = nullptr;    // 控制栏最左边「影视」：把影视窗口拿到前面（配了视频源才有）
    QAction* back_action_ = nullptr;
    QMenu* more_menu_ = nullptr;            // 影视页右上角「☰」的菜单：就是菜单栏那几个菜单
    QToolButton* episodes_button_ = nullptr;
    QToolButton* switch_source_button_ = nullptr;
    QWidget* open_buttons_ = nullptr;
    QLabel* image_info_label_ = nullptr;  // 看图时的"1920 × 1080 · 100% · 3 / 57"
    FlatSlider* seek_slider_ = nullptr;
    QLabel* time_label_ = nullptr;
    QToolButton* play_button_ = nullptr;
    FlatSlider* volume_slider_ = nullptr;
    QLabel* volume_label_ = nullptr;

    // 动作（菜单、按钮、快捷键共用）
    QAction* open_file_action_ = nullptr;
    QAction* open_url_action_ = nullptr;
    QAction* close_action_ = nullptr;
    QAction* quit_action_ = nullptr;
    QAction* play_pause_action_ = nullptr;
    QAction* stop_action_ = nullptr;
    QAction* back_short_action_ = nullptr;
    QAction* forward_short_action_ = nullptr;
    QAction* back_long_action_ = nullptr;
    QAction* forward_long_action_ = nullptr;
    QAction* loop_action_ = nullptr;
    QAction* volume_up_action_ = nullptr;
    QAction* volume_down_action_ = nullptr;
    QAction* mute_action_ = nullptr;
    QAction* fullscreen_action_ = nullptr;
    QAction* mini_mode_action_ = nullptr;   // 小屏摸鱼（无边框置顶 + 隐藏任务栏 + 悬停播停）
    QAction* quality_standard_action_ = nullptr;
    QAction* quality_sharp_action_ = nullptr;
    QAction* quality_vivid_action_ = nullptr;
    QAction* media_info_action_ = nullptr;
    QAction* settings_action_ = nullptr;
    QAction* prev_item_action_ = nullptr;  // 同一文件夹的上一个 / 下一个文件
    QAction* next_item_action_ = nullptr;
    QAction* reveal_action_ = nullptr;     // 在资源管理器里显示当前文件
    // 看图
    QAction* zoom_in_action_ = nullptr;
    QAction* zoom_out_action_ = nullptr;
    QAction* zoom_fit_action_ = nullptr;
    QAction* zoom_actual_action_ = nullptr;
    QAction* rotate_left_action_ = nullptr;
    QAction* rotate_right_action_ = nullptr;
    QAction* copy_image_action_ = nullptr;
    QAction* edit_image_action_ = nullptr;
    QAction* delete_image_action_ = nullptr;
    // 加密
    QAction* encrypt_files_action_ = nullptr;
    QAction* encrypt_current_action_ = nullptr;
    QAction* share_current_action_ = nullptr;
    QAction* decrypt_save_action_ = nullptr;
    QAction* vault_window_action_ = nullptr;
    QAction* update_action_ = nullptr;  // 帮助 → 检查更新
    QAction* share_link_action_ = nullptr;
    QAction* account_action_ = nullptr;
    // 局域网互通（单进程内嵌 LanBridge）
    QAction* lan_bridge_window_action_ = nullptr;
    QAction* lan_bridge_screen_action_ = nullptr;
    QAction* lan_bridge_enable_action_ = nullptr;
    QAction* lan_bridge_toggle_action_ = nullptr;
    QAction* lan_bridge_local_action_ = nullptr;
#if defined(__APPLE__)
    QAction* mac_permissions_action_ = nullptr;
#endif
    // 视频源
    QAction* library_action_ = nullptr;       // 回到影视首页；没有启用的视频源时不显示
    QAction* next_episode_action_ = nullptr;  // 控制栏上的"下一集"（PageDown 走"下一个"那个动作，效果一样）
    QAction* episodes_action_ = nullptr;      // 选集
    QAction* switch_source_action_ = nullptr; // 换源（见 show_switch_source）
    QAction* skip_action_ = nullptr;          // 跳过片头片尾（见 show_skip_settings）
    QMenu* recent_menu_ = nullptr;

    QTimer hide_controls_timer_;
    QStringList recent_;            // 最近播放（文件和 URL），最新的在前
    QString last_directory_;        // 文件对话框上次的目录
    QString opening_source_;        // 正在打开的地址（"正在打开"提示里显示）
    bool show_remaining_ = false;   // 时间显示"剩余时间"而不是"已播放"
    bool borderless_ = false;       // 处于"无边框铺满屏幕"的全屏状态
    bool was_maximized_ = false;    // 进入全屏前是否最大化，退出时恢复
    QRect normal_geometry_;         // 进入全屏前的窗口位置大小（最大化时是还原后的大小）
    // 小屏摸鱼状态
    bool mini_mode_ = false;              // 当前处于小屏摸鱼模式
    bool mini_hovered_ = false;           // 鼠标当前在小屏窗口内（含拖动/缩放/右键菜单期间）
    bool mini_hover_paused_ = false;      // 仅因鼠标移走而被自动暂停；只有为 true 时移回来才自动恢复播放
    bool mini_auto_pausing_ = false;      // 正在执行自动悬停暂停：跳过 on_state_changed 的强制写盘与云同步
    bool mini_menu_open_ = false;         // 小屏右键菜单展开中，期间不触发移走暂停与鼠标穿透
    bool mini_click_through_ = false;     // 当前小屏是否处于鼠标穿透态（WS_EX_LAYERED | WS_EX_TRANSPARENT）
    int mini_applied_alpha_ = -1;         // 最近写入 Win32 分层窗口的 alpha 值（0..255），避免轮询重复调用 API
#if defined(__APPLE__)
    bool mac_dock_sync_pending_ = false;  // 合并同帧多次窗口显隐事件，防抖同步程序坞图标状态
#endif
    bool mini_was_maximized_ = false;     // 进入小屏前是否最大化
    QRect mini_restore_geometry_;         // 进入小屏前的正常窗口位置大小
    QRect mini_geometry_;                 // 记住小屏的位置与大小（持久化到设置）
    double mini_idle_opacity_ = 0.0;      // 鼠标移走时的不透明度（默认 0% 全透明）
    double mini_active_opacity_ = 1.0;    // 鼠标移入观看时的不透明度（默认 100%，Ctrl+滚轮可调）
    QTimer mini_leave_timer_;             // 鼠标移出防抖（避免擦边抖动或子控件切换误暂停）
    QTimer mini_hover_poll_timer_;        // 摸鱼期间轻量轮询物理鼠标位置：无需点击激活小屏也能灵敏触发播/停
    QTimer mini_peek_timer_;              // 刚切入全透明小屏时短展示 1.2 秒，便于看清小屏落点
    bool mini_press_pending_ = false;     // 小屏内按下左键等待确认是否为拖动
    bool mini_dragging_ = false;          // 正在左键拖动小屏移动
    bool mini_resizing_ = false;          // 正在拖动小屏边缘/四角调整尺寸
    Qt::Edges mini_resize_edges_;         // 当前正在拖动的边缘组合
    QPoint mini_drag_cursor_;             // 按下时的物理鼠标坐标
    QRect mini_drag_rect_;                // 按下时的物理窗口矩形
    // 老板键隐藏状态
    bool boss_hidden_ = false;            // 当前正处于老板键隐藏态
    bool boss_paused_ = false;            // 老板键隐藏时自动暂停了播放，恢复时按模式还原
    bool boss_player_visible_ = false;    // 按老板键前播放窗口是否可见
    bool boss_library_visible_ = false;   // 按老板键前影视窗口是否可见
    // 循环播放来自命令行（--loop / --auto-exit）时不写回设置：命令行只影响这一次运行。
    // 用户在界面上切换过循环之后就按用户的选择保存。
    bool loop_override_ = false;
    // 同理：音量来自命令行 --volume 时不写回设置，用户在界面上调过之后才保存
    bool volume_override_ = false;
    int wheel_accumulator_ = 0;     // 触摸板滚动的增量很小，攒够一格再调音量
};

}  // namespace mp::ui
