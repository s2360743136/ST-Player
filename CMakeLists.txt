cmake_minimum_required(VERSION 3.25)

# 没用 CMakePresets（如 CLion 默认配置、命令行直接 cmake -B）时自动接上 vcpkg，必须写在 project() 之前。
# 优先用 VCPKG_ROOT；没有就找 VS 开发环境里自带的 vcpkg（VSINSTALLDIR 由 vcvars 设置）。
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VCPKG_ROOT})
    set(_mp_vcpkg_root "$ENV{VCPKG_ROOT}")
  elseif(DEFINED ENV{VSINSTALLDIR})
    set(_mp_vcpkg_root "$ENV{VSINSTALLDIR}/VC/vcpkg")
  endif()
  if(DEFINED _mp_vcpkg_root)
    file(TO_CMAKE_PATH "${_mp_vcpkg_root}" _mp_vcpkg_root)  # 统一成正斜杠，VSINSTALLDIR 自带结尾反斜杠
    string(REGEX REPLACE "/+" "/" _mp_vcpkg_root "${_mp_vcpkg_root}")
  endif()
  if(DEFINED _mp_vcpkg_root AND EXISTS "${_mp_vcpkg_root}/scripts/buildsystems/vcpkg.cmake")
    set(CMAKE_TOOLCHAIN_FILE "${_mp_vcpkg_root}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg 工具链")
    # 和预设共用一份已编译的依赖，避免每个构建目录都重编一遍 FFmpeg
    set(VCPKG_INSTALLED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/vcpkg_installed" CACHE PATH "vcpkg 安装目录")
    if(NOT DEFINED VCPKG_MANIFEST_FEATURES AND NOT MP_BUILD_TESTS STREQUAL "OFF")
      set(VCPKG_MANIFEST_FEATURES "tests" CACHE STRING "vcpkg 清单特性")
    endif()
    message(STATUS "未指定工具链，自动使用 vcpkg：${_mp_vcpkg_root}")
  endif()
endif()

project(
  mediaplayer
  VERSION 0.2.26
  DESCRIPTION "基于 FFmpeg + SDL3 的音视频播放器"
  LANGUAGES C CXX)

if(APPLE)
  enable_language(OBJCXX)
endif()

# 只允许在独立目录里构建，避免把产物撒进源码树
if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
  message(FATAL_ERROR "请在单独的构建目录中构建，例如：cmake --preset msvc-debug")
endif()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

option(MP_BUILD_TESTS "构建单元测试" ON)
option(MP_WARNINGS_AS_ERRORS "把编译警告当作错误（CI 中打开）" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 所有可执行文件和 DLL 放同一个目录，Windows 下运行时才能找到依赖
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")

include(GNUInstallDirs)
include(CompilerWarnings)
include(Dependencies)

add_subdirectory(src)
# 界面程序支持 Windows 与 macOS；其它平台只构建引擎和单元测试
if(WIN32 OR APPLE)
  add_subdirectory(apps/player)
endif()

if(MP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(Packaging)
