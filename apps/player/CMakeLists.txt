# 钥匙服务器（加密文件、分享、云同步与自动更新）地址，编进程序里。部署服务端（见 server/README.md）后在配置时指定：
#   cmake --preset msvc-release -DMP_VAULT_SERVER_URL=https://player.example.com
# 留空表示不启用云端钥匙与自动更新。运行时若设置了环境变量 ST_PLAYER_SERVER 则以环境变量为准（便于本地调试）
set(MP_VAULT_SERVER_URL "" CACHE STRING "钥匙服务器地址（加密文件、分享与更新），留空表示不用")
# 钥匙服务器的直连地址（可选）：同一个服务、不经代理的直连域名（见 server/README.md）。留空表示仅用主地址
set(MP_VAULT_DIRECT_URL "" CACHE STRING "钥匙服务器的直连地址（先试它，不通走主地址），留空表示不用")
# 源码仓库的地址，显示在「关于」对话框中（AGPL-3.0 第 13 条要求分发时提供对应源码获取地址）
set(MP_SOURCE_URL "https://github.com/s2360743136/ST-Player" CACHE STRING "源码仓库地址（显示在关于对话框里）")
# 视频源：在用户自己配置的苹果CMS（v10）接口里搜索、选集播放、继续观看。程序里不带任何视频源地址，全靠用户在设置里填。
# 不想带这个功能的版本在配置时关掉：-DMP_ENABLE_VIDEO_SOURCES=OFF（不编译视频源窗口和设置页，菜单里也没有入口）
option(MP_ENABLE_VIDEO_SOURCES "视频源（用户自己配置的苹果CMS 接口）" ON)
# 局域网跨屏键鼠、剪贴板与共享屏幕互通（源码内置于 third_party/lanbridge，构建时自动通过 Cargo 静态编入单进程）
option(MP_ENABLE_LAN_BRIDGE "内嵌局域网跨屏键鼠、剪贴板与共享屏幕互通（LanBridge）" ON)
set(MP_LANBRIDGE_SRC_DIR "${PROJECT_SOURCE_DIR}/third_party/lanbridge" CACHE PATH "内嵌 LanBridge Rust 源码根目录")
if(DEFINED ENV{CARGO_TARGET_DIR} AND NOT "$ENV{CARGO_TARGET_DIR}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{CARGO_TARGET_DIR}" _default_lb_target_dir)
else()
  set(_default_lb_target_dir "${PROJECT_BINARY_DIR}/lanbridge-target")
endif()
set(MP_LANBRIDGE_TARGET_DIR "${_default_lb_target_dir}" CACHE PATH "LanBridge Cargo 编译输出目录")

configure_file(build_config.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/build_config.h" @ONLY)

set(_mp_player_sources
  account_dialogs.cpp
  account_dialogs.h
  annotation.cpp
  annotation.h
  annotation_editor.cpp
  annotation_editor.h
  app_icon.cpp
  app_icon.h
  app_info.h
  app_settings.cpp
  app_settings.h
  capture_guard.cpp
  capture_guard.h
  cloud_api.cpp
  cloud_api.h
  cloud_ocr.cpp
  cloud_ocr.h
  crash_report.cpp
  crash_report.h
  default_apps.cpp
  default_apps.h
  dialogs.cpp
  dialogs.h
  element_probe.h
  encrypt_dialog.cpp
  encrypt_dialog.h
  flat_slider.cpp
  flat_slider.h
  gif_capture.cpp
  gif_capture.h
  global_hotkey.h
  history_store.cpp
  history_store.h
  history_window.cpp
  history_window.h
  icons.cpp
  icons.h
  image_editor.cpp
  image_editor.h
  image_io.cpp
  image_io.h
  image_view.cpp
  image_view.h
  main.cpp
  main_window.cpp
  main_window.h
  media_folder.cpp
  media_folder.h
  ocr_service.cpp
  ocr_service.h
  overlays.cpp
  overlays.h
  pages.cpp
  pages.h
  pin_window.cpp
  pin_window.h
  player_controller.cpp
  player_controller.h
  record_dialog.cpp
  record_dialog.h
  recording_bar.cpp
  recording_bar.h
  recording_controller.cpp
  recording_controller.h
  region_frame.cpp
  region_frame.h
  region_selector.cpp
  region_selector.h
  screen_snapshot.h
  screenshot_controller.cpp
  screenshot_controller.h
  scroll_capture.cpp
  scroll_capture.h
  settings_dialog.cpp
  settings_dialog.h
  share_dialogs.cpp
  share_dialogs.h
  single_instance.h
  snip_overlay.cpp
  snip_overlay.h
  snip_session.cpp
  snip_session.h
  snip_toolbar.cpp
  snip_toolbar.h
  theme.cpp
  theme.h
  translate_window.cpp
  translate_window.h
  translator.cpp
  translator.h
  tray_icon.cpp
  tray_icon.h
  updater.cpp
  updater.h
  vault.cpp
  vault.h
  vault_client.cpp
  vault_client.h
  vault_task.cpp
  vault_task.h
  vault_ui.cpp
  vault_ui.h
  vault_window.cpp
  vault_window.h
  source_routes.cpp
  source_routes.h
  live_sources.cpp
  live_sources.h
  video_sources.cpp
  video_sources.h
  bilibili.cpp
  bilibili.h
  video_sync.cpp
  video_sync.h
  video_widget.cpp
  video_widget.h)

if(WIN32)
  # exe 的 Windows 资源（程序图标 + 版本信息）：版本号从 project() 填进去。
  # 图标是 scripts/make_icon.py 生成的 resources/player.ico
  set(MP_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/player.ico")
  configure_file(player.rc.in "${CMAKE_CURRENT_BINARY_DIR}/player.rc" @ONLY)

  list(APPEND _mp_player_sources
    element_probe.cpp
    global_hotkey.cpp
    screen_snapshot.cpp
    single_instance.cpp
    player.manifest
    "${CMAKE_CURRENT_BINARY_DIR}/player.rc")
  qt_add_executable(player WIN32 ${_mp_player_sources})
  set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/player.rc" PROPERTIES OBJECT_DEPENDS "${MP_APP_ICON}")
elseif(APPLE)
  list(APPEND _mp_player_sources
    element_probe_mac.mm
    global_hotkey_mac.mm
    mac_permissions_widget.cpp
    mac_permissions_widget.h
    mac_window_util.h
    mac_window_util.mm
    screen_snapshot_mac.mm
    single_instance_mac.cpp)
  qt_add_executable(player MACOSX_BUNDLE ${_mp_player_sources})
  set_source_files_properties(
    element_probe_mac.mm
    global_hotkey_mac.mm
    mac_window_util.mm
    screen_snapshot_mac.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc -Wno-deprecated-declarations")
  set_target_properties(
    player
    PROPERTIES OUTPUT_NAME "ST-Player"
               MACOSX_BUNDLE_BUNDLE_NAME "ST-Player"
               MACOSX_BUNDLE_GUI_IDENTIFIER "local.stplayer.app"
               MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
else()
  qt_add_executable(player ${_mp_player_sources})
endif()

# 视频源的窗口和设置页（接口请求、观看记录在 video_sources.*，播放器的上一集 / 下一集也用它，总是编进来）
if(MP_ENABLE_VIDEO_SOURCES)
  target_sources(player PRIVATE library_window.cpp library_window.h poster_delegate.cpp poster_delegate.h
                                spotlight_banner.cpp spotlight_banner.h source_switch_dialog.cpp source_switch_dialog.h
    source_speed.cpp source_speed.h episode_skip_dialog.cpp episode_skip_dialog.h sources_page.cpp sources_page.h
    live_page.cpp live_page.h live_sources_page.cpp live_sources_page.h tvbox_import.cpp tvbox_import.h)
  target_compile_definitions(player PRIVATE MP_VIDEO_SOURCES=1)
endif()

# 内嵌局域网互通（单进程静态链接 lanbridge_ffi，自动调 Cargo 增量构建）
if(MP_ENABLE_LAN_BRIDGE AND EXISTS "${MP_LANBRIDGE_SRC_DIR}/Cargo.toml")
  find_program(
    MP_CARGO_EXECUTABLE
    NAMES cargo cargo.exe
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin" "/opt/homebrew/bin" "/usr/local/bin")
  if(WIN32)
    set(_lb_lib_file "${MP_LANBRIDGE_TARGET_DIR}/release/lanbridge_ffi.lib")
  else()
    set(_lb_lib_file "${MP_LANBRIDGE_TARGET_DIR}/release/liblanbridge_ffi.a")
  endif()
  set(_lb_include_dir "${MP_LANBRIDGE_SRC_DIR}/crates/lanbridge-ffi/include")

  if(MP_CARGO_EXECUTABLE)
    add_custom_target(
      lanbridge_ffi_build
      COMMAND ${MP_CARGO_EXECUTABLE} build --release -p lanbridge-ffi
              --manifest-path "${MP_LANBRIDGE_SRC_DIR}/Cargo.toml"
              --target-dir "${MP_LANBRIDGE_TARGET_DIR}"
      BYPRODUCTS "${_lb_lib_file}"
      WORKING_DIRECTORY "${MP_LANBRIDGE_SRC_DIR}"
      COMMENT "构建内嵌局域网互通引擎 (lanbridge-ffi)"
      VERBATIM)
    add_dependencies(player lanbridge_ffi_build)
  endif()

  if(MP_CARGO_EXECUTABLE OR EXISTS "${_lb_lib_file}")
    target_sources(
      player
      PRIVATE lan_bridge_controller.cpp
              lan_bridge_controller.h
              lan_bridge_window.cpp
              lan_bridge_window.h
              remote_screen_window.cpp
              remote_screen_window.h
              screen_share_engine.cpp
              screen_share_engine.h)
    target_include_directories(player PRIVATE "${_lb_include_dir}")
    target_link_libraries(player PRIVATE "${_lb_lib_file}")
    if(WIN32)
      target_link_libraries(player PRIVATE ws2_32 userenv ntdll bcrypt iphlpapi advapi32)
    elseif(APPLE)
      target_link_libraries(
        player
        PRIVATE "-framework Cocoa"
                "-framework CoreGraphics"
                "-framework ApplicationServices"
                "-framework CoreFoundation"
                "-framework IOKit")
    endif()
    target_compile_definitions(player PRIVATE MP_LAN_BRIDGE=1)
    message(STATUS "已启用内嵌局域网互通与共享屏幕模块（LanBridge）：${_lb_lib_file}")
  else()
    message(WARNING "未找到 cargo 且 ${_lb_lib_file} 不存在，将跳过内嵌 LanBridge 模块")
  endif()
endif()

target_include_directories(player PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")  # build_config.h

target_link_libraries(
  player
  PRIVATE mp::engine
          mp::recorder
          mp::ocr
          mp::crypto
          mp::ffmpeg
          Qt6::Widgets
          Qt6::OpenGLWidgets
          Qt6::Network)

if(WIN32)
  # dwmapi：截图时取窗口的真实边框（不含阴影）；windowscodecs：WIC 编码 JPG、解码各种图片格式；
  # ole32、oleaut32：识别网页控件用的 UI 自动化（COM）；crypt32：翻译密钥、登录令牌、用户密钥用 DPAPI 加密保存；
  # dbghelp：闪退时记录调用栈和小型转储；shlwapi：StrCmpLogicalW，同一文件夹里的文件按资源管理器的顺序排
  target_link_libraries(
    player
    PRIVATE dwmapi
            windowscodecs
            ole32
            oleaut32
            crypt32
            dbghelp
            shlwapi)
elseif(APPLE)
  target_link_libraries(
    player
    PRIVATE "-framework AVFoundation"
            "-framework Cocoa"
            "-framework Carbon"
            "-framework CoreGraphics"
            "-framework ApplicationServices"
            "-framework ScreenCaptureKit"
            "-framework CoreMedia"
            "-framework CoreVideo"
            "-framework IOKit"
            "-framework Foundation")
endif()

mp_set_project_options(player)

if(WIN32)
  # Qt 运行时要从 exe 所在目录的 platforms/、styles/ 等子目录加载插件，缺了 platforms 程序直接起不来。
  # 用 Qt 的导入目标取插件路径，Debug/Release 会自动对应 qwindowsd.dll / qwindows.dll。
  #   tls/qschannelbackend：HTTPS（调翻译接口），用系统自带的 Schannel，不用另带 OpenSSL
  #   imageformats/qgif、qico：GIF 录制结果的动画预览、读剪贴板和文件里的 GIF / ICO
  set(_mp_qt_plugins)
  foreach(
    _entry IN
    ITEMS "Qt6::QWindowsIntegrationPlugin|platforms"
          "Qt6::QModernWindowsStylePlugin|styles"
          "Qt6::QSchannelBackendPlugin|tls"
          "Qt6::QGifPlugin|imageformats"
          "Qt6::QICOPlugin|imageformats")
    string(REPLACE "|" ";" _parts "${_entry}")
    list(GET _parts 0 _plugin)
    if(TARGET ${_plugin})
      list(APPEND _mp_qt_plugins "${_entry}")
    endif()
  endforeach()

  foreach(_entry IN LISTS _mp_qt_plugins)
    string(REPLACE "|" ";" _parts "${_entry}")
    list(GET _parts 0 _plugin)
    list(GET _parts 1 _subdir)
    add_custom_command(
      TARGET player
      POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:player>/${_subdir}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${_plugin}>" "$<TARGET_FILE_DIR:player>/${_subdir}/"
      VERBATIM)
    install(FILES "$<TARGET_FILE:${_plugin}>" DESTINATION "${CMAKE_INSTALL_BINDIR}/${_subdir}")
  endforeach()

  # 调试时工作目录设到 bin，IDE 里直接运行能找到 DLL
  set_target_properties(player PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:player>")
elseif(APPLE)
  # 将应用图标 PNG 拷入 ST-Player.app/Contents/Resources/，若本机有 sips+iconutil 顺手生成原生 .icns
  add_custom_command(
    TARGET player
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:player>/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/resources/player.png"
            "$<TARGET_BUNDLE_CONTENT_DIR:player>/Resources/player.png"
    VERBATIM)
endif()
