# 生成 Windows 安装包，由 installer 目标调用（见 cmake/Packaging.cmake）：
#   1. cmake --install 到一个清空过的暂存目录：exe、Qt/FFmpeg/SDL3 的 DLL、Qt 插件、VC++ 运行库
#   2. 检查几个缺了程序就起不来的文件，免得打出一个装上打不开的包
#   3. 从 src/core/media_kind.cpp 读出要登记文件关联的扩展名
#   4. 调 Inno Setup 的 ISCC 编译 packaging/installer.iss，安装包输出到 dist/
#   5. 把 player.pdb 存到安装包旁边：装出去的程序闪退时，闪退记录里只有地址，拿同一次构建的 pdb 才查得出是哪一行
cmake_minimum_required(VERSION 3.25)

foreach(_var IN ITEMS MP_BUILD_DIR MP_SOURCE_DIR MP_VERSION)
  if(NOT DEFINED ${_var})
    message(FATAL_ERROR "缺少参数 ${_var}：请构建 installer 目标，不要直接运行这个脚本")
  endif()
endforeach()

# Debug 版链接的是调试版运行库（ucrtbased.dll、vcruntime140d.dll），别的电脑上没有、也不允许分发，装上打不开
if(NOT MP_CONFIG OR MP_CONFIG STREQUAL "Debug")
  message(
    FATAL_ERROR
      "安装包要用 Release 版打（当前是 \"${MP_CONFIG}\"）。\n"
      "命令行：./scripts/build.ps1 -Installer\n"
      "CLion：设置 → 构建、执行、部署 → CMake，启用 msvc-release（或加一个 Release 配置），切过去再构建 installer")
endif()

# Inno Setup 6 装给所有用户、只装给当前用户时的默认位置
set(_pf86 "ProgramFiles(x86)") # 环境变量名里带括号，不能直接写进 $ENV{}
find_program(
  MP_ISCC ISCC
  HINTS "$ENV{${_pf86}}/Inno Setup 6" "$ENV{ProgramFiles}/Inno Setup 6" "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
  NO_CACHE)
if(NOT MP_ISCC)
  message(FATAL_ERROR "没有找到 Inno Setup 6 的编译器 ISCC.exe，先安装（免费）：winget install JRSoftware.InnoSetup")
endif()

# 1. 暂存。先清空：上次留下的、这次已经不需要的 DLL 不能混进安装包
set(_stage "${MP_BUILD_DIR}/installer-stage")
file(REMOVE_RECURSE "${_stage}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${MP_BUILD_DIR}" --prefix "${_stage}" --config "${MP_CONFIG}"
                COMMAND_ERROR_IS_FATAL ANY)

# 2. 检查：缺了这些，装上以后双击没反应或者一启动就报错
set(_bin "${_stage}/bin")
foreach(
  _pattern IN
  ITEMS player.exe
        Qt6Core.dll
        Qt6Widgets.dll
        platforms/qwindows.dll
        tls/qschannelbackend.dll
        SDL3.dll
        avcodec-*.dll
        vcruntime140.dll
        msvcp140.dll
        # 分发 Qt、FFmpeg（LGPL）的二进制必须附上许可证，少了不能发
        licenses/qtbase.txt
        licenses/ffmpeg.txt
        licenses/THIRD-PARTY-NOTICES.md)
  file(GLOB _found "${_bin}/${_pattern}")
  if(NOT _found)
    message(FATAL_ERROR "暂存目录里缺少 ${_pattern}，装出来的程序会起不来：${_bin}")
  endif()
endforeach()

# 3. 文件关联要登记的扩展名：从 src/core/media_kind.cpp 的 kVideo、kAudio、kImage 数组里读出来，
#    程序认什么、安装包就登记什么，不另外手抄一份
file(READ "${MP_SOURCE_DIR}/src/core/media_kind.cpp" _kinds_source)
set(_extensions_iss "; 由 packaging/make_installer.cmake 从 src/core/media_kind.cpp 生成，不要手改\n")
foreach(_kind IN ITEMS Video Audio Image)
  if(NOT _kinds_source MATCHES "k${_kind} = \\{([^}]*)\\}")
    message(FATAL_ERROR "在 media_kind.cpp 里找不到 k${_kind} 扩展名列表，改过写法的话同步改这里的匹配")
  endif()
  string(REGEX MATCHALL "\"[a-z0-9]+\"" _exts "${CMAKE_MATCH_1}")
  string(REPLACE "\"" "" _exts "${_exts}")
  list(JOIN _exts "," _joined)
  string(APPEND _extensions_iss "#define ${_kind}Extensions \"${_joined}\"\n")
endforeach()
set(_extensions_file "${MP_BUILD_DIR}/installer-extensions.iss")
file(WRITE "${_extensions_file}" "${_extensions_iss}")

# 4. 编译安装包。路径转成反斜杠：ISCC 把参数原样拼进脚本里的路径
set(_dist "${MP_SOURCE_DIR}/dist")
file(TO_NATIVE_PATH "${_bin}" _bin_native)
file(TO_NATIVE_PATH "${_dist}" _dist_native)
file(TO_NATIVE_PATH "${_extensions_file}" _extensions_native)
execute_process(
  COMMAND "${MP_ISCC}" /Q "/DStageDir=${_bin_native}" "/DAppVersion=${MP_VERSION}"
          "/DExtensionsFile=${_extensions_native}" "/O${_dist_native}" "${MP_SOURCE_DIR}/packaging/installer.iss"
          COMMAND_ERROR_IS_FATAL ANY)

# 5. 调试符号：放进带版本号的文件夹，文件名保持 player.pdb（调试器按 exe 里记的这个名字找）。
# 上次留下的先删：和这次的安装包对不上，留着反而误导。
# 只有 RelWithDebInfo 才生成 pdb；Release 构建目录里就算有 player.pdb，也是以前别的配置留下的旧文件
set(_symbols "${_dist}/ST-Player-${MP_VERSION}-symbols")
file(REMOVE_RECURSE "${_symbols}")
if(MP_CONFIG STREQUAL "RelWithDebInfo" AND MP_PDB AND EXISTS "${MP_PDB}")
  file(COPY "${MP_PDB}" DESTINATION "${_symbols}")
endif()

message(STATUS "安装包：${_dist}/ST-Player-${MP_VERSION}-setup.exe")
if(EXISTS "${_symbols}")
  message(STATUS "调试符号：${_symbols}（留着，别随安装包发出去）")
endif()
