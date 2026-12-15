# 安装与打包：
#   cmake --install 后用 cpack 生成 zip（解压即用）；
#   构建 installer 目标生成安装包（setup.exe，要先装 Inno Setup 6），步骤见 packaging/make_installer.cmake

include(GNUInstallDirs)

if(TARGET player)
  install(TARGETS player RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} BUNDLE DESTINATION .)
  # 安装时把 vcpkg 编出来的 DLL（Qt、FFmpeg、SDL3 和它们的依赖）一并拷过去，否则装出来的程序起不来。
  # 预设打开了 X_VCPKG_APPLOCAL_DEPS_INSTALL，vcpkg 会在上面的 install() 里自动加这一步；
  # CLion 的默认配置、命令行直接 cmake -B 不走预设，这里手动补上
  if(NOT X_VCPKG_APPLOCAL_DEPS_INSTALL AND COMMAND x_vcpkg_install_local_dependencies)
    x_vcpkg_install_local_dependencies(TARGETS player DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
endif()
install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} OPTIONAL)

# 许可证：随程序装到 bin/licenses/（安装包把 bin 整个打进去）。分发 Qt、FFmpeg（LGPL）等的二进制必须附上它们的许可证；
# 每个组件再带一份 vcpkg 生成的 SPDX 清单，记着确切版本和来源（vcpkg 端口的提交），对应的源码照着它就能找到。
# 组件列表要和实际打包的 DLL 对上：换了依赖（vcpkg.json）、多了 DLL 时同步改这里和 THIRD-PARTY-NOTICES.md
if(TARGET player AND DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
  set(_mp_vcpkg_share "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share")
  foreach(_port IN ITEMS qtbase ffmpeg sdl3 dav1d double-conversion libpng md4c pcre2 zlib)
    # vcpkg 的 pcre2 只带了一句"见 LICENCE"，正文用仓库里的（packaging/licenses/pcre2.txt）
    if(NOT _port STREQUAL "pcre2" AND EXISTS "${_mp_vcpkg_share}/${_port}/copyright")
      install(FILES "${_mp_vcpkg_share}/${_port}/copyright" DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses
              RENAME "${_port}.txt")
    endif()
    if(EXISTS "${_mp_vcpkg_share}/${_port}/vcpkg.spdx.json")
      install(FILES "${_mp_vcpkg_share}/${_port}/vcpkg.spdx.json" DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses
              RENAME "${_port}.spdx.json")
    endif()
  endforeach()
  install(FILES packaging/licenses/pcre2.txt THIRD-PARTY-NOTICES.md DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses)
  # 本项目自己的许可证（定了以后放在仓库根目录的 LICENSE）
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_BINDIR}/licenses RENAME ST-Player-LICENSE.txt OPTIONAL)
endif()

# VC++ 运行库（vcruntime140.dll、msvcp140.dll 等）随程序一起装：别人的电脑上不一定装了
# "Visual C++ 可再发行组件"，缺了它双击程序没反应。UCRT（ucrtbase.dll）是 Windows 10 起系统自带的，不用带
if(MSVC)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ${CMAKE_INSTALL_BINDIR})
  set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
  include(InstallRequiredSystemLibraries)
endif()

set(CPACK_PACKAGE_NAME ${PROJECT_NAME})
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY ${PROJECT_DESCRIPTION})
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
include(CPack)

# 安装包：命令行 ./scripts/build.ps1 -Installer；CLion 里切到 Release 配置后构建 installer 目标。
# 不放进默认构建（ALL）：要另装 Inno Setup，而且只有发版时才需要
if(WIN32 AND TARGET player)
  add_custom_target(
    installer
    COMMAND
      ${CMAKE_COMMAND} "-DMP_BUILD_DIR=${PROJECT_BINARY_DIR}" "-DMP_CONFIG=$<CONFIG>"
      "-DMP_SOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DMP_VERSION=${PROJECT_VERSION}"
      "-DMP_PDB=$<TARGET_PDB_FILE:player>" -P "${PROJECT_SOURCE_DIR}/packaging/make_installer.cmake"
    DEPENDS player
    USES_TERMINAL
    VERBATIM)
endif()
