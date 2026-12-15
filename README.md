<p align="center">
  <img src="docs/images/banner.jpg" alt="ST-Player" width="100%" />
</p>

<h1 align="center">ST-Player</h1>

<p align="center">
  <b>跨平台音视频播放器 · 截图标注贴图与离线 OCR · 端到端加密分享 · 内嵌局域网跨屏键鼠与双向共享屏幕控屏</b>
</p>

<p align="center">
  <a href="https://github.com/s2360743136/ST-Player/releases"><img src="https://img.shields.io/github/v/release/s2360743136/ST-Player?color=f59e0b&label=Release" alt="Release" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0-ea580c" alt="AGPL-3.0" /></a>
  <img src="https://img.shields.io/badge/Platform-Windows%20%7C%20macOS%20%7C%20Android%20%7C%20Linux%20Server-27272a" alt="Platforms" />
</p>

---

- **桌面端（Windows 10/11 x64 · macOS Apple Silicon）**：C++23 + Qt 6 + FFmpeg + SDL3 + OpenGL 着色器（Catmull-Rom 双三次放大 + CAS 自适应锐化），集音视频播放、影视/直播浏览器、小屏摸鱼穿透看剧、看图、录屏录音、截图标注/贴图/长截图/GIF、离线 OCR 与截图翻译、端到端加密文件分享，以及内嵌 Rust 局域网跨屏键鼠/剪贴板/双向共享屏幕控屏于单进程。
- **移动端（Android 8.0+）**：原生 Kotlin + Jetpack Compose + Media3（ExoPlayer），与桌面端共享账号、端到端加密同步（视频源、直播源、观看历史）、去插播广告、换源测速、B 站/TVBox 导入与手势播放。
- **自托管服务端（`server/`）**：单文件零第三方依赖 Python 3.10+ HTTP + SQLite 服务，提供账号认证、加密文件服务端半密钥与分享鉴权、端到端加密云同步，以及 Windows / macOS / Android 分平台签名自动更新与网页下载中心。

---

## 视觉预览

<table>
  <tr>
    <td width="50%" align="center">
      <img src="docs/images/lan-bridge.jpg" alt="局域网跨屏键鼠与双向共享屏幕" />
      <br /><sub><b>Windows ↔ macOS 局域网跨屏键鼠、剪贴板与双向共享屏幕</b></sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/images/features.jpg" alt="核心效率与加密能力" />
      <br /><sub><b>截图标注贴图 · 离线 OCR 翻译 · 穿透小屏摸鱼 · AES-256-GCM 加密</b></sub>
    </td>
  </tr>
</table>

---

## 核心特性矩阵

| 能力模块 | Windows | macOS (Apple Silicon) | Android | Server |
|---|:---:|:---:|:---:|:---:|
| 本地与网络音视频播放（MP4/MKV/HLS/RTMP/RTSP、音画同步、去广告、多连接预下载） | ✅ | ✅ | ✅ | — |
| 影视浏览器（苹果 CMS v10 / B 站 / TVBox 导入 / 直播 m3u & txt / 换源测速 / 跳过片头片尾） | ✅ | ✅ | ✅ | 加密云同步 |
| 桌面画质增强（5-tap Catmull-Rom 双三次放大 + 亮度域 CAS 锐化 + 4:2:0 色度对齐） | ✅ | ✅ | — | — |
| 小屏摸鱼模式（置顶隐藏任务栏、悬停播停、移走全透明、画面中部点击穿透、全局老板键） | ✅ | ✅ | — | — |
| 看图与系统文件关联（JPG/PNG/GIF/WebP/HEIC/AVIF 等、缩放旋转、标注、回收站） | ✅ | ✅ | — | — |
| 截图 / 标注 / 贴图 / 双向长截图 / GIF 录制 / 截图历史（标注可二次编辑） | ✅ | ✅ | — | — |
| 离线 OCR 识字 & 截图翻译（WinRT OCR / Apple Vision / 云端 OCR & OpenAI 兼容大模型） | ✅ | ✅ | — | — |
| 录屏与系统内录（DXGI + WASAPI / ScreenCaptureKit + VideoToolbox + AVAudioEngine） | ✅ | ✅ | — | — |
| 内嵌局域网互通（跨屏键鼠、双向图文剪贴板、双向低延迟共享屏幕控屏、搜索网卡选择） | ✅ | ✅ | — | — |
| 端到端加密文件（`.stpenc` AES-256-GCM 分块校验）与有效期/提取码分享、截屏保护 | ✅ | ✅ | 账号同步 | 服务端半密钥 |
| ECDSA P-256 签名自动更新 & 分平台下载中心（`.exe` / `.dmg` / `.apk`） | ✅ | ✅ | ✅ | ✅ |

---

## 文档导航

| 文档 | 内容说明 |
|---|---|
| [桌面端完整使用手册](docs/desktop-guide.md) | 快捷键、画质增强、小屏摸鱼、加密文件分享、视频源/B 站/直播、录屏录音、截图/长截图/贴图/OCR/翻译、命令行参数 |
| [局域网跨屏键鼠与共享屏幕指南](docs/lan-bridge.md) | 内嵌 LanBridge 架构、ChaCha20-Poly1305 加密、搜索网卡选择与即时探测、滑边穿屏、双向控屏与配置项 |
| [macOS 构建、打包与系统权限指南](docs/macos.md) | Apple Silicon 依赖与构建、自包含 `.dmg` 镜像制作、系统权限检测与一键修复页、程序坞动态常驻 |
| [自托管钥匙与更新分发服务端](server/README.md) | 单文件 Python 服务端架构、REST API、systemd/Caddy 部署、分平台下载页与自动更新发布、备份恢复 |
| [Android 客户端说明](android/README.md) | 安卓端特性、Gradle 服务端配置、编译打包与 Robolectric 截图测试 |
| [内嵌 LanBridge 引擎说明](third_party/lanbridge/README.md) | Rust Workspace 结构、C ABI 静态库嵌入方式与协议设计 |
| [完整更新日志](CHANGELOG.md) | 桌面端 `0.2.0` ～ `0.2.26` 与安卓端 `0.2.0` ～ `0.4.8` 全部变更记录 |
| [安全设计说明](SECURITY.md) | 端到端加密威胁模型、内存与显示保护边界、漏洞私密报告方式 |
| [第三方组件与许可声明](THIRD-PARTY-NOTICES.md) | Qt 6、FFmpeg、SDL3、OpenSSL 3 等组件许可证与 LGPL 合规说明 |

---

## 目录结构

```text
├── CMakeLists.txt              # 桌面端顶层 CMake 配置与版本号
├── CMakePresets.json           # MSVC / CI / Linux 构建预设
├── include/mediaplayer/        # 公共头文件与版本定义
├── src/
│   ├── core/                   # 跨平台基础设施（长截图拼接、HLS 去广告、CMS/B站/直播解析、版本比较等）
│   ├── crypto/                 # AES-256-GCM、HKDF、ECDSA P-256、.stpenc（Win CNG / macOS OpenSSL 3）
│   ├── ffmpeg/                 # FFmpeg RAII 封装与解封装/解码辅助
│   ├── media/                  # 音视频解码、多连接分片预下载、包队列、格式转换
│   ├── ocr/                    # 离线识字后端（Windows WinRT OCR / macOS Apple Vision）
│   ├── output/                 # SDL3 音频输出
│   ├── player/                 # 播放会话引擎与音画同步
│   └── recorder/               # 录屏/录音后端（Win DXGI+WASAPI / macOS ScreenCaptureKit+AVAudioEngine）
├── apps/player/                # Qt 6 桌面界面层（播放、影视、直播、截图贴图、互通与远程控屏、权限引导）
├── third_party/lanbridge/      # 内嵌 Rust 局域网跨屏键鼠、剪贴板与共享屏幕核心库（静态链接）
├── packaging/                  # Windows Inno Setup 脚本与第三方许可证打包
├── scripts/                    # Windows 构建、macOS 远程构建与 .dmg 打包、ECDSA 更新发布脚本
├── server/                     # 自托管钥匙、云同步、分平台下载与自动更新服务端（Python 标准库）
├── android/                    # Android 原生客户端（Kotlin + Jetpack Compose + Media3）
├── tests/                      # 203 项 C++ 单元测试（GoogleTest）
└── docs/                       # 专题使用与开发文档
```

---

## 快速构建

### 1. Windows（10/11 x64）

**环境要求**：Visual Studio 2022 及以上（或 Build Tools，勾选「使用 C++ 的桌面开发」，自带 CMake / Ninja / vcpkg）、Rust 工具链（用于内嵌局域网互通模块；不启用可传 `-DMP_ENABLE_LAN_BRIDGE=OFF`）。

```powershell
# Debug 构建 + 全部单元测试
./scripts/build.ps1

# Release 构建 + 单元测试
./scripts/build.ps1 -Preset msvc-release

# 生成 Windows 安装包 dist/ST-Player-<版本>-setup.exe（需安装 Inno Setup 6）
./scripts/build.ps1 -Installer
```

自建钥匙与更新服务器时，可在 CMake 配置中传入服务端地址（留空则仅使用本地离线功能，不连接任何远端服务）：

```powershell
cmake --preset msvc-release `
  -DMP_VAULT_SERVER_URL="https://player.example.com" `
  -DMP_VAULT_DIRECT_URL="https://dl.example.com"   # 可选直连地址
```

### 2. macOS（Apple Silicon，macOS 14+）

```bash
brew install cmake ninja pkg-config qt ffmpeg sdl3 googletest openssl@3 rust

export PKG_CONFIG_PATH="/opt/homebrew/opt/ffmpeg/lib/pkgconfig:/opt/homebrew/opt/sdl3/lib/pkgconfig:/opt/homebrew/opt/openssl@3/lib/pkgconfig"
export CMAKE_PREFIX_PATH="/opt/homebrew/opt/qt;/opt/homebrew/opt/openssl@3;/opt/homebrew/opt/sdl3;/opt/homebrew"

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DMP_ENABLE_LAN_BRIDGE=ON -DMP_ENABLE_VIDEO_SOURCES=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

从 Windows 一键远程同步编译、测试并制作零外部依赖的自包含 `.dmg` 安装镜像（需在环境变量或参数中提供目标 Mac 主机，详见 [docs/macos.md](docs/macos.md)）：

```powershell
$env:ST_PLAYER_MAC_HOST = "user@mac-host"
./scripts/deploy-mac.ps1 -Clean -PackageDmg -LaunchAfterInstall
```

### 3. 自托管服务端（Linux / 任意 Python 3.10+）

服务端位于 `server/`，纯 Python 标准库实现，零第三方包依赖，自带 28 项单元测试：

```bash
cd server
python3 -m unittest test_st_player_server -v
```

生产一键部署至 Debian / Ubuntu（含 systemd 加固、每日在线数据库备份、自动清理及分平台下载页 `/`、`/download`），详见 [server/README.md](server/README.md)。

### 4. Android 客户端

```bash
cd android
./gradlew assembleDebug testDebugUnitTest
```

配置自建服务端地址与签名打包方式详见 [android/README.md](android/README.md)。

---

## 开发约定

- 代码风格见 `.clang-format`（Google 风格，4 空格缩进，行宽 110），静态检查见 `.clang-tidy`。
- 无平台/界面依赖的基础算法与协议解析放入 `src/core` 并编写 GoogleTest 单元测试；FFmpeg / SDL 逻辑放入 `src/media` / `src/output` / `src/player`；Qt 界面放入 `apps/player`。
- 严禁在源码、脚本或配置文件中硬编码任何私人主机 IP、SSH 密钥路径、个人域名、邮箱或令牌，一律通过命令行参数、环境变量或被 `.gitignore` 忽略的本地配置注入。

---

## 许可协议

Copyright (C) 2026 ST-Player Contributors

ST-Player 客户端（桌面端与移动端）及 `server/` 钥匙与更新服务端均按 [GNU Affero General Public License v3.0 only (AGPL-3.0-only)](LICENSE) 发布：

- 可自由使用、学习、修改与商业使用；
- 分发原版或修改后的程序时须按相同许可证提供对应源码；
- 修改服务端代码并通过网络对外提供服务时，须向网络用户提供修改后的源码（AGPL-3.0 第 13 条，可通过服务端 `ST_PLAYER_SOURCE_URL` 与客户端 `MP_SOURCE_URL` 披露）。

“ST-Player” 名称与程序图标保留品牌标识权（AGPL-3.0 第 7 条）：分发修改版本时请更换名称与图标以避免混淆。第三方组件（Qt 6 LGPLv3、FFmpeg LGPL、SDL3 zlib、OpenSSL 3 Apache-2.0 等）声明见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
