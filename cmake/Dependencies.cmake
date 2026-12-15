# 第三方依赖统一在这里查找：FFmpeg（解码/编码）、SDL3（音频输出）、Qt 6（界面）、OpenSSL（macOS 加密）
# Windows 下由 vcpkg 清单模式提供；macOS 下由 Homebrew 提供

find_package(SDL3 CONFIG REQUIRED)

if(WIN32)
  # vcpkg 的 FFmpeg 端口提供 FindFFMPEG 包装，给出的是变量而不是导入目标
  find_package(FFMPEG REQUIRED)
  add_library(mp_ffmpeg INTERFACE)
  add_library(mp::ffmpeg ALIAS mp_ffmpeg)
  target_include_directories(mp_ffmpeg SYSTEM INTERFACE ${FFMPEG_INCLUDE_DIRS})
  target_link_directories(mp_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
  target_link_libraries(mp_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswresample libswscale)
  add_library(mp_ffmpeg INTERFACE)
  add_library(mp::ffmpeg ALIAS mp_ffmpeg)
  target_link_libraries(mp_ffmpeg INTERFACE PkgConfig::FFMPEG)
endif()

if(APPLE)
  # Homebrew openssl@3 为 keg-only，自动补全搜索路径
  if(EXISTS "/opt/homebrew/opt/openssl@3")
    list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/openssl@3")
  elseif(EXISTS "/usr/local/opt/openssl@3")
    list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/openssl@3")
  endif()
  find_package(OpenSSL REQUIRED)
endif()

# Network：截图翻译与云同步；OpenGLWidgets：硬件渲染视频画面
find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGLWidgets Network)
qt_standard_project_setup()

if(MP_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)
endif()
