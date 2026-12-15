# 第三方组件

ST-Player 的安装包里带着下面这些第三方库，都是单独的 DLL（动态链接），没有改过它们的源码。
各自的许可证全文随程序装在安装目录的 `licenses\` 里（`<组件>.txt`）；同一个文件夹里的 `<组件>.spdx.json`
是 vcpkg 生成的 SPDX 清单，记着确切版本和来源（vcpkg 端口的提交）。

| 组件 | 用途 | 许可证 | 对应的文件 |
|---|---|---|---|
| Qt 6（qtbase：Core、Gui、Widgets、OpenGL、OpenGLWidgets、Network 和插件） | 界面、网络请求 | LGPL-3.0-only（Qt 另有 GPL、商业许可，这里按 LGPLv3 使用） | `Qt6*.dll`、`platforms\`、`styles\`、`tls\`、`imageformats\` |
| FFmpeg（libavcodec、libavformat、libavutil、libswresample、libswscale） | 解码、编码、封装 | LGPL-2.1-or-later（构建时没有开 `gpl`、`nonfree`） | `avcodec-*.dll`、`avformat-*.dll`、`avutil-*.dll`、`swresample-*.dll`、`swscale-*.dll` |
| dav1d | AV1 视频解码 | BSD-2-Clause | `dav1d.dll` |
| SDL 3 | 声音输出 | Zlib | `SDL3.dll` |
| libpng | PNG 图片（Qt 用） | libpng-2.0 | `libpng16.dll` |
| zlib | 压缩 | Zlib | `z.dll` |
| PCRE2 | 正则表达式（Qt 用） | BSD-3-Clause WITH PCRE2-exception | `pcre2-16.dll` |
| double-conversion | 数字和文字互转（Qt 用） | BSD-3-Clause | `double-conversion.dll` |
| md4c | Markdown 解析（Qt 用） | MIT | `md4c.dll` |
| Microsoft Visual C++ 运行库 | C++ 运行库 | Visual Studio 可再发行组件的许可 | `vcruntime140*.dll`、`msvcp140*.dll`、`concrt140.dll` |

这些许可证都允许和本项目的 AGPL-3.0 代码一起分发：Qt（LGPLv3）、FFmpeg（LGPL 2.1 或以后的版本）可以和 AGPLv3 的程序组合，
其余都是宽松许可。

开发、构建时用到但不随程序分发的：GoogleTest（BSD-3-Clause，单元测试）、vcpkg（MIT）、CMake（BSD-3-Clause）、
Inno Setup（打安装包的工具，个人和非商业使用免费，商用要按它的许可条款购买授权）。
钥匙服务（`server/`）只用 Python 标准库。

## Qt、FFmpeg（LGPL）的要求怎么满足

- **动态链接**：都以单独的 DLL 发布，用户可以换成自己编译的、接口兼容的版本。
- **附上许可证和声明**：许可证全文在 `licenses\qtbase.txt`、`licenses\ffmpeg.txt`，这份文件就是声明。
- **源码**：用的是上游发布版加 vcpkg 端口里的补丁，没有另外修改。确切版本和 vcpkg 提交记在 `licenses\qtbase.spdx.json`、
  `licenses\ffmpeg.spdx.json` 里，照着 vcpkg 仓库那个提交的 `ports/qtbase`、`ports/ffmpeg` 就能拿到同样的源码和构建步骤；
  分发安装包的人也应当在被索取时提供这些源码。
- **不限制反向工程**：用户为了调试自己替换的库，可以修改、反向工程本程序（LGPLv3 第 4 条），本项目的许可证不加限制。

依赖有变化（改了 `vcpkg.json`，或者安装目录里多了新的 DLL）时，同步更新这张表和 `cmake/Packaging.cmake` 里的组件列表。
