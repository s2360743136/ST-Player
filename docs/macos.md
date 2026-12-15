# macOS 原生版构建、打包与系统权限指南

ST-Player 从 `0.2.26` 起在单一源码仓库内原生支持 **macOS（Apple Silicon，推荐 macOS 14 Sonoma 及以上）**，完整移植了音视频播放、影视/直播、截图标注/贴图/双向长截图、Apple Vision 离线识字、ScreenCaptureKit 录屏与系统内录、局域网跨屏键鼠/剪贴板与双向共享屏幕控屏。

---

## 一、原生系统适配特性

- **系统底层后端**：
  - 加密与验签：OpenSSL 3（`src/crypto/primitives_mac.cpp`）与硬件 `IOPlatformUUID` 派生密钥保护本机敏感配置；
  - 离线 OCR：Apple Vision 框架原生中英文识别与精准文本行框（`src/ocr/ocr_mac.mm`）；
  - 截屏与录屏：macOS 14+ `SCScreenshotManager` / `SCStream` 物理像素采集 + `CGWindowListCopyWindowInfo` 窗口识别 + `AXUIElement` 控件探测 + `AVAudioEngine` 麦克风采集 + FFmpeg `h264_videotoolbox` 硬件编码；
  - 全局快捷键：Carbon `RegisterEventHotKey`（截图、贴图、老板键等全局热键无需辅助功能权限即可响应）；
  - 加密防窥：`NSWindowSharingNone` 窗口共享保护。
- **程序坞（Dock）动态后台常驻**：
  - `Info.plist` 默认以 `LSUIElement=true` 启动；
  - 打开任意主窗口/影视窗/设置窗时自动切入普通应用模式并显示程序坞图标；
  - 关闭全部窗口后自动退出程序坞图标，保持顶部菜单栏常驻与局域网互通（`24881` 端口）、全局截图快捷键持续在线；再次从启动台/程序坞或 `open -a ST-Player` 打开即可平滑唤回主窗口。

---

## 二、系统权限检测与快捷开启页

macOS 隐私保护（TCC）对截屏、录屏和跨屏键鼠注入有严格授权要求。ST-Player 内置了专属的 **「系统权限检测与快捷开启」** 引导页，可通过以下任意入口打开：

1. 顶部菜单栏 ST-Player 图标 → **「系统权限检测…」**（缺必需权限时自动标红提示）；
2. **「设置 → 系统权限」** 标签页；
3. **「局域网互通」** 窗口右上角 **「系统权限检测与引导…」** 按钮；
4. 主窗口菜单 **「互通 / 帮助 → 系统权限检测…」**。

页面内置能力：
- **每 1.2 秒实时检测三项权限**：
  - **辅助功能（必需）**：跨屏键鼠、被控输入与窗口元素探测；
  - **屏幕与系统音频录制（必需）**：截图、长截图、录屏与局域网共享屏幕推流；
  - **麦克风（可选）**：录屏叠加人声解说时使用。
- **一键修复覆盖更新后的“假勾选”问题**：
  - 本地临时签名（ad-hoc）应用在重新编译覆盖 `/Applications/ST-Player.app` 后，系统设置中开关看似仍打开，但内核校验新签名哈希不匹配会导致权限失效；
  - 在权限检测页依次点击 **「清理旧授权记录」**（调用系统官方 `tccutil reset`）→ 对两项必需权限分别点击 **「请求授权」** 勾选开启 → 点击 **「重启 ST-Player 使权限生效」** 即可一次解决。

> **开发自用免反复授权建议**：在 macOS「钥匙串访问」创建一张本地自签代码签名证书（名称包含 `ST-Player`，如 `ST-Player Local Dev`），部署脚本 `scripts/deploy-mac.ps1` 会自动检测并优先使用该证书签名，后续覆盖升级不再触发系统权限失效。

---

## 三、本机编译与自包含 `.dmg` 镜像打包

### 1. 安装依赖（Apple Silicon Mac）

```bash
brew install cmake ninja pkg-config qt ffmpeg sdl3 googletest openssl@3 rust
```

### 2. 编译与运行全部 203 项单元测试

```bash
export PATH="/opt/homebrew/bin:/opt/homebrew/sbin:$HOME/.cargo/bin:$PATH"
export PKG_CONFIG_PATH="/opt/homebrew/opt/ffmpeg/lib/pkgconfig:/opt/homebrew/opt/sdl3/lib/pkgconfig:/opt/homebrew/opt/openssl@3/lib/pkgconfig"
export CMAKE_PREFIX_PATH="/opt/homebrew/opt/qt;/opt/homebrew/opt/openssl@3;/opt/homebrew/opt/sdl3;/opt/homebrew"

cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMP_ENABLE_LAN_BRIDGE=ON \
  -DMP_ENABLE_VIDEO_SOURCES=ON
# 如需接入自建钥匙与更新服务，追加：
#   -DMP_VAULT_SERVER_URL="https://player.example.com"

cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### 3. 从 Windows 远程一键构建并生成自包含 `.dmg` 安装镜像

`scripts/deploy-mac.ps1` 支持通过 SSH 将源码同步到局域网 Mac 完成编译、测试、图标生成、自包含动态库打包与 `.dmg` 镜像回传（所有主机与密钥信息均通过参数或环境变量传入，不硬编码）：

```powershell
$env:ST_PLAYER_MAC_HOST = "user@192.168.1.50"
$env:ST_PLAYER_MAC_SSH_KEY = "$env:USERPROFILE\.ssh\id_ed25519"  # 可选，不设则走默认 SSH 配置

# 仅编译测试并部署到目标 Mac 的 /Applications/ST-Player.app
./scripts/deploy-mac.ps1 -LaunchAfterInstall

# 全量清理重编并生成零外部 Homebrew 依赖的可分发镜像 dist/ST-Player-<版本>-macos-arm64.dmg
./scripts/deploy-mac.ps1 -Clean -PackageDmg -LaunchAfterInstall
```

`-PackageDmg` 打包流程会自动完成：
1. 精准拷贝所需的 Qt 6 插件（Cocoa、macStyle、TLS、常见图像格式、网络状态）并生成 `Contents/Resources/qt.conf`；
2. 递归扫描主程序及全部插件的 Mach-O 依赖，将全部 Qt Frameworks 与第三方库（FFmpeg、SDL3、OpenSSL 3 及其传递依赖）打入 `Contents/Frameworks/` 并改写为 `@rpath`；
3. 强制校验全包 **0 条残留 `/opt/homebrew` 或 `/usr/local` 外部依赖**，避免脱离编译机无法启动；
4. 由内而外递归代码签名并通过 `codesign --verify --deep --strict` 校验；
5. 生成带 `Applications` 快捷替身的只读压缩镜像 `ST-Player-<版本>-macos-arm64.dmg`。

---

## 四、发布 macOS 在线更新

生成 `dist/ST-Player-<版本>-macos-arm64.dmg` 后，使用与 Windows / Android 同一把 ECDSA P-256 签名私钥发布到自建更新服务器（详见 [server/README.md](../server/README.md)）：

```powershell
$env:ST_PLAYER_UPDATE_SERVER = "your-server-ssh-alias"
$env:ST_PLAYER_PUBLIC_URL = "https://player.example.com"
./scripts/publish-update.ps1 -MacOS -Notes "本次更新说明"
```

已安装到 `/Applications/ST-Player.app` 的客户端会自动检查 `/update/macos-latest.json`，验签并校验 SHA-256 后下载 `.dmg` 并自动挂载引导拖拽覆盖升级。
