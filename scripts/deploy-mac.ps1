<#
.SYNOPSIS
    将 ST-Player 源码（含内嵌 LanBridge 与 macOS 原生适配）同步到 Mac，完成编译、单元测试、/Applications/ST-Player.app 部署，
    并可选通过 -PackageDmg 制作自包含（零外部 Homebrew 依赖）的可分发 .dmg 安装镜像拉回本机 dist/ 目录。
.EXAMPLE
    $env:ST_PLAYER_MAC_HOST = "user@mac-host"
    $env:ST_PLAYER_MAC_SSH_KEY = "$env:USERPROFILE\.ssh\id_ed25519"   # 可选，不设则走默认 SSH 配置
    .\scripts\deploy-mac.ps1 -LaunchAfterInstall
    .\scripts\deploy-mac.ps1 -MacHost user@192.168.1.50 -Clean -PackageDmg -LaunchAfterInstall
#>
[CmdletBinding()]
param(
    [string]$MacHost = $env:ST_PLAYER_MAC_HOST,
    [string]$KeyPath = $env:ST_PLAYER_MAC_SSH_KEY,
    [string]$RemoteDir = "~/st-player",
    [string]$StageDir = $(if ($env:ST_PLAYER_STAGE_DIR) { $env:ST_PLAYER_STAGE_DIR } else { [IO.Path]::GetTempPath() }),
    [switch]$Clean,
    [switch]$SkipTests,
    [switch]$PackageDmg,
    [switch]$NoInstall,
    [switch]$LaunchAfterInstall
)

$ErrorActionPreference = "Stop"
if (-not $MacHost) {
    throw "请通过 -MacHost <user@host> 参数或设置环境变量 ST_PLAYER_MAC_HOST 指定目标 macOS 构建主机"
}
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if (-not (Test-Path $StageDir)) {
    New-Item -ItemType Directory -Path $StageDir -Force | Out-Null
}
$TarFile = Join-Path $StageDir "st-player-mac-src.tar.gz"
$TarExe = if ($IsWindows) { "C:\Windows\System32\tar.exe" } else { "tar" }

# 读取 CMakeLists.txt 中的版本号，确保 .dmg 命名与 Windows 安装包完全一致
$cmakeText = Get-Content (Join-Path $RepoRoot "CMakeLists.txt") -Raw
if ($cmakeText -notmatch 'project\([^)]*?VERSION\s+([0-9]+(?:\.[0-9]+){1,3})') {
    throw "CMakeLists.txt 中找不到 project(... VERSION x.y.z)"
}
$AppVersion = $Matches[1]
$DmgName = "ST-Player-$AppVersion-macos-arm64.dmg"

Write-Host "==> 1. 打包 ST-Player 源码（版本 $AppVersion，含 third_party/lanbridge）..." -ForegroundColor Cyan
if (Test-Path $TarFile) { Remove-Item $TarFile -Force }

& $TarExe -czf $TarFile `
    --exclude=".git" `
    --exclude=".vs" `
    --exclude=".idea" `
    --exclude="build" `
    --exclude="dist" `
    --exclude="android" `
    --exclude="cmake-build-*" `
    --exclude="third_party/lanbridge/target" `
    --exclude="packaging/output" `
    -C $RepoRoot .

if ($LASTEXITCODE -ne 0) {
    throw "tar 打包失败，退出码 $LASTEXITCODE"
}
$tarSizeMB = [math]::Round((Get-Item $TarFile).Length / 1MB, 2)
Write-Host "    打包完成：$TarFile ($tarSizeMB MB)" -ForegroundColor Green

$sshBase = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=10")
if ($KeyPath) {
    $sshBase = @("-i", $KeyPath, "-o", "IdentitiesOnly=yes") + $sshBase
}

Write-Host "==> 2. 同步源码至 $MacHost ($RemoteDir)..." -ForegroundColor Cyan
$prepCmd = "mkdir -p $RemoteDir && rm -rf $RemoteDir/apps $RemoteDir/src $RemoteDir/include $RemoteDir/cmake $RemoteDir/tests $RemoteDir/third_party $RemoteDir/CMakeLists.txt && tar -xzf - -C $RemoteDir"
$keyFlag = if ($KeyPath) { "-i `"$KeyPath`" -o IdentitiesOnly=yes " } else { "" }
$cmdLine = "ssh ${keyFlag}-o BatchMode=yes -o ConnectTimeout=10 $MacHost `"$prepCmd`" < `"$TarFile`""
cmd /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    throw "源码上传解压失败，退出码 $LASTEXITCODE"
}
Write-Host "    源码同步完成。" -ForegroundColor Green

Write-Host "==> 3. 远程编译 ST-Player.app（含内嵌 LanBridge、Vision OCR、ScreenCaptureKit）..." -ForegroundColor Cyan
$cleanFlag = if ($Clean) { "1" } else { "0" }
$skipTestsFlag = if ($SkipTests) { "1" } else { "0" }
$packageFlag = if ($PackageDmg) { "1" } else { "0" }
$noInstallFlag = if ($NoInstall) { "1" } else { "0" }
$launchFlag = if ($LaunchAfterInstall) { "1" } else { "0" }

$remoteScript = @'
set -euo pipefail
export PATH="/opt/homebrew/bin:/opt/homebrew/sbin:$HOME/.cargo/bin:$PATH"
export PKG_CONFIG_PATH="/opt/homebrew/opt/ffmpeg/lib/pkgconfig:/opt/homebrew/opt/sdl3/lib/pkgconfig:/opt/homebrew/opt/openssl@3/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
export CMAKE_PREFIX_PATH="/opt/homebrew/opt/qt;/opt/homebrew/opt/openssl@3;/opt/homebrew/opt/sdl3;/opt/homebrew"

cd __REMOTE_DIR__

if [ "__CLEAN__" = "1" ]; then
  rm -rf build
fi

cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMP_ENABLE_LAN_BRIDGE=ON \
  -DMP_ENABLE_VIDEO_SOURCES=ON

cmake --build build --parallel

if [ "__SKIP_TESTS__" != "1" ]; then
  echo "==> 运行 Mac 端单元测试..."
  ctest --test-dir build --output-on-failure
fi

APP_SRC="build/bin/ST-Player.app"
if [ ! -d "$APP_SRC" ]; then
  APP_SRC=$(find build -maxdepth 4 -name "ST-Player.app" -type d | head -n 1)
fi
if [ -z "$APP_SRC" ] || [ ! -d "$APP_SRC" ]; then
  echo "未找到编译产物 ST-Player.app" >&2
  exit 1
fi

echo "==> 生成原生 macOS .icns 图标..."
ICON_PNG="apps/player/resources/player.png"
if [ -f "$ICON_PNG" ] && command -v sips >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
  ICONSET="/tmp/stplayer_$$.iconset"
  rm -rf "$ICONSET"
  mkdir -p "$ICONSET"
  for sz in 16 32 64 128 256; do
    sips -z $sz $sz "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}.png" >/dev/null
    sz2=$((sz * 2))
    if [ $sz2 -le 512 ]; then
      sips -z $sz2 $sz2 "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}@2x.png" >/dev/null
    fi
  done
  iconutil -c icns "$ICONSET" -o "$APP_SRC/Contents/Resources/ST-Player.icns" || true
  rm -rf "$ICONSET"
fi

SIGN_ID=$(security find-identity -v -p codesigning 2>/dev/null | grep -E "ST-Player|Apple Development" | head -n 1 | awk -F'"' '{print $2}' || true)
sign_bundle() {
  local target="$1"
  local id="${SIGN_ID:--}"
  # 由内而外重新签名全部内嵌动态库、框架与插件，最后签主程序包（Apple Silicon 硬性要求）
  if [ -d "$target/Contents/PlugIns" ]; then
    find "$target/Contents/PlugIns" -type f -name "*.dylib" -print0 | xargs -0 -I{} codesign --force --sign "$id" "{}"
  fi
  if [ -d "$target/Contents/Frameworks" ]; then
    find "$target/Contents/Frameworks" -type f -name "*.dylib" -print0 | xargs -0 -I{} codesign --force --sign "$id" "{}"
    find "$target/Contents/Frameworks" -maxdepth 1 -type d -name "*.framework" -print0 | xargs -0 -I{} codesign --force --sign "$id" "{}"
  fi
  codesign --force --deep --sign "$id" "$target"
}

INSTALL_SRC="$APP_SRC"
if [ "__PACKAGE_DMG__" = "1" ]; then
  echo "==> 制作自包含独立运行包（精准内嵌 Qt6 / FFmpeg / SDL3 / OpenSSL 动态库）..."
  PKG_STAGE="/tmp/stplayer_pkg_$$"
  rm -rf "$PKG_STAGE"
  mkdir -p "$PKG_STAGE"
  BUNDLE="$PKG_STAGE/ST-Player.app"
  cp -R "$APP_SRC" "$BUNDLE"

  QT_PLUGINS_DIR=$(/opt/homebrew/opt/qt/bin/qmake -query QT_INSTALL_PLUGINS)
  QT_LIBS_DIR=$(/opt/homebrew/opt/qt/bin/qmake -query QT_INSTALL_LIBS)

  # 精准拷贝 ST-Player 实际所需的 Qt 插件 + 递归收集所有 Qt Framework 与第三方 dylib，彻底零外部依赖
  python3 - "$BUNDLE" "$QT_PLUGINS_DIR" "$QT_LIBS_DIR" <<'PY'
import os
import shutil
import stat
import subprocess
import sys

bundle = os.path.abspath(sys.argv[1])
qt_plugins_dir = sys.argv[2]
qt_libs_dir = sys.argv[3]
frameworks_dir = os.path.join(bundle, "Contents", "Frameworks")
plugins_dir = os.path.join(bundle, "Contents", "PlugIns")
resources_dir = os.path.join(bundle, "Contents", "Resources")
main_bin = os.path.join(bundle, "Contents", "MacOS", "ST-Player")

os.makedirs(frameworks_dir, exist_ok=True)
os.makedirs(plugins_dir, exist_ok=True)
os.makedirs(resources_dir, exist_ok=True)

# 写入 qt.conf，使打包版严格只从本 .app/Contents/PlugIns 加载插件
with open(os.path.join(resources_dir, "qt.conf"), "w", encoding="utf-8") as f:
    f.write("[Paths]\nPlugins = PlugIns\n")

# 精准拷贝所需 Qt 插件（不引入未使用的 Qml/Pdf/Svg/WebEngine/VirtualKeyboard）
REQUIRED_PLUGINS = [
    "platforms/libqcocoa.dylib",
    "styles/libqmacstyle.dylib",
    "tls/libqsecuretransportbackend.dylib",
    "tls/libqopensslbackend.dylib",
    "tls/libqcertonlybackend.dylib",
    "imageformats/libqgif.dylib",
    "imageformats/libqico.dylib",
    "imageformats/libqicns.dylib",
    "imageformats/libqjpeg.dylib",
    "imageformats/libqwebp.dylib",
    "imageformats/libqtiff.dylib",
    "networkinformation/libqapplenetworkinformation.dylib",
]
copied_plugins = 0
for rel in REQUIRED_PLUGINS:
    src = os.path.join(qt_plugins_dir, rel)
    if not os.path.exists(src):
        continue
    dst = os.path.join(plugins_dir, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(os.path.realpath(src), dst)
    copied_plugins += 1

def run(cmd, check=True):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=check)

def is_macho(path):
    if os.path.islink(path) or not os.path.isfile(path):
        return False
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
        return magic in (
            b"\xcf\xfa\xed\xfe",
            b"\xfe\xed\xfa\xcf",
            b"\xca\xfe\xba\xbe",
            b"\xbe\xba\xfe\xca",
        )
    except OSError:
        return False

def otool_entries(path):
    """返回 (self_id_or_none, [dep_paths...])"""
    out = run(["otool", "-L", path]).stdout.splitlines()[1:]
    entries = []
    for line in out:
        line = line.strip()
        if line:
            entries.append(line.split(" (", 1)[0].strip())
    # 对动态库/framework，先用 otool -D 获取自身 install_name（可执行文件 otool -D 只有一行头）
    d_out = [ln.strip() for ln in run(["otool", "-D", path]).stdout.splitlines()[1:] if ln.strip()]
    self_id = d_out[0] if d_out else None
    deps = [e for e in entries if e != self_id]
    return self_id, deps

def otool_rpaths(path):
    out = run(["otool", "-l", path]).stdout.splitlines()
    rpaths = []
    for i, line in enumerate(out):
        if "cmd LC_RPATH" in line:
            for j in range(i + 1, min(i + 6, len(out))):
                if "path " in out[j]:
                    rpaths.append(out[j].strip().split("path ", 1)[1].split(" (", 1)[0].strip())
                    break
    return rpaths

def ensure_writable(path):
    st = os.stat(path)
    if not (st.st_mode & stat.S_IWUSR):
        os.chmod(path, st.st_mode | stat.S_IWUSR)

def add_rpath_if_missing(binary, rpath):
    if rpath not in otool_rpaths(binary):
        ensure_writable(binary)
        run(["install_name_tool", "-add_rpath", rpath, binary], check=False)

def all_machos():
    result = []
    for root, _, files in os.walk(bundle):
        for fn in files:
            p = os.path.join(root, fn)
            if is_macho(p):
                result.append(p)
    return result

SEARCH_LIB_DIRS = [
    qt_libs_dir,
    "/opt/homebrew/opt/qtbase/lib",
    "/opt/homebrew/opt/qt/lib",
    "/opt/homebrew/opt/ffmpeg/lib",
    "/opt/homebrew/opt/sdl3/lib",
    "/opt/homebrew/opt/openssl@3/lib",
    "/opt/homebrew/lib",
]

def resolve_external_path(dep, owner_real_dir=None):
    if dep.startswith(("/opt/homebrew/", "/usr/local/")):
        if os.path.exists(dep):
            return os.path.realpath(dep)
    if dep.startswith("@loader_path/") and owner_real_dir:
        cand = os.path.normpath(os.path.join(owner_real_dir, dep[len("@loader_path/"):]))
        if os.path.exists(cand):
            return os.path.realpath(cand)
    if dep.startswith("@rpath/"):
        rel = dep[len("@rpath/"):]
        for base in SEARCH_LIB_DIRS:
            cand = os.path.join(base, rel)
            if os.path.exists(cand):
                return os.path.realpath(cand)
    return None

def copy_framework_bundle(real_bin_path):
    """把类似 .../QtCore.framework/Versions/A/QtCore 整个最小化框架拷进 Contents/Frameworks/QtCore.framework"""
    marker = ".framework/"
    idx = real_bin_path.index(marker)
    fw_root = real_bin_path[:idx + len(".framework")]
    fw_name = os.path.basename(fw_root)
    rel_inside = real_bin_path[idx + len(marker):]  # Versions/A/QtCore
    dst_fw_root = os.path.join(frameworks_dir, fw_name)
    dst_bin = os.path.join(dst_fw_root, rel_inside)
    new_ref = f"@rpath/{fw_name}/{rel_inside}"
    if not os.path.exists(dst_bin):
        if os.path.exists(dst_fw_root):
            shutil.rmtree(dst_fw_root)
        shutil.copytree(
            fw_root,
            dst_fw_root,
            symlinks=True,
            ignore=shutil.ignore_patterns("Headers", "PrivateHeaders", "*.prl", "*.a", "Headers/*"),
        )
        # 确保内嵌二进制可写并改写自身 ID 为 @rpath/...
        ensure_writable(dst_bin)
        run(["install_name_tool", "-id", new_ref, dst_bin])
        return dst_bin, new_ref, True
    return dst_bin, new_ref, False

def copy_dylib_file(real_path, dep_basename):
    dst = os.path.join(frameworks_dir, dep_basename)
    new_ref = f"@rpath/{dep_basename}"
    if not os.path.exists(dst):
        shutil.copy2(real_path, dst)
        ensure_writable(dst)
        run(["install_name_tool", "-id", new_ref, dst])
        return dst, new_ref, True
    return dst, new_ref, False

# 主程序与插件补齐 rpath
add_rpath_if_missing(main_bin, "@executable_path/../Frameworks")
for root, _, files in os.walk(plugins_dir):
    for fn in files:
        p = os.path.join(root, fn)
        if is_macho(p):
            add_rpath_if_missing(p, "@loader_path/../../Frameworks")
            add_rpath_if_missing(p, "@executable_path/../Frameworks")

# 记录每个已拷贝库原始所在目录，便于解析它自身的 @loader_path 相对依赖
orig_dirs = {}
copied_frameworks = set()
copied_dylibs = set()

for _round in range(24):
    changed = False
    for binary in all_machos():
        self_id, deps = otool_entries(binary)
        # 修复任何残留绝对路径的自身 ID
        if self_id and self_id.startswith(("/opt/homebrew/", "/usr/local/")):
            rel = os.path.relpath(binary, frameworks_dir).replace("\\", "/")
            new_id = f"@rpath/{rel}" if not rel.startswith("..") else f"@rpath/{os.path.basename(binary)}"
            ensure_writable(binary)
            run(["install_name_tool", "-id", new_id, binary])
            changed = True

        to_rewrite = []
        owner_dir = orig_dirs.get(binary)
        for dep in deps:
            if dep.startswith(("/System/", "/usr/lib/", "@executable_path/")):
                continue
            if dep.startswith("@rpath/"):
                rel = dep[len("@rpath/"):]
                if os.path.exists(os.path.join(frameworks_dir, rel)):
                    continue
                real = resolve_external_path(dep, owner_dir)
                if not real:
                    continue
                if ".framework/" in real:
                    dst_bin, new_ref, added = copy_framework_bundle(real)
                    if added:
                        orig_dirs[dst_bin] = os.path.dirname(real)
                        copied_frameworks.add(os.path.basename(real))
                        changed = True
                    if dep != new_ref:
                        to_rewrite.append((dep, new_ref))
                else:
                    dst_name = os.path.basename(rel)
                    dst_bin, new_ref, added = copy_dylib_file(real, dst_name)
                    if added:
                        orig_dirs[dst_bin] = os.path.dirname(real)
                        copied_dylibs.add(dst_name)
                        changed = True
                    if dep != new_ref:
                        to_rewrite.append((dep, new_ref))
                continue

            if dep.startswith("@loader_path/"):
                # 若在 bundle 内已存在则无需处理，否则尝试从源目录拷贝
                local_cand = os.path.normpath(os.path.join(os.path.dirname(binary), dep[len("@loader_path/"):]))
                if os.path.exists(local_cand):
                    continue
                real = resolve_external_path(dep, owner_dir)
                if not real:
                    continue
                dst_name = os.path.basename(dep)
                dst_bin, new_ref, added = copy_dylib_file(real, dst_name)
                if added:
                    orig_dirs[dst_bin] = os.path.dirname(real)
                    copied_dylibs.add(dst_name)
                    changed = True
                to_rewrite.append((dep, new_ref))
                continue

            if dep.startswith(("/opt/homebrew/", "/usr/local/")):
                real = resolve_external_path(dep, owner_dir)
                if not real:
                    raise RuntimeError(f"找不到依赖库: {dep} (被 {binary} 引用)")
                if ".framework/" in real:
                    dst_bin, new_ref, added = copy_framework_bundle(real)
                    if added:
                        orig_dirs[dst_bin] = os.path.dirname(real)
                        copied_frameworks.add(os.path.basename(real))
                        changed = True
                    to_rewrite.append((dep, new_ref))
                else:
                    dst_name = os.path.basename(dep)
                    dst_bin, new_ref, added = copy_dylib_file(real, dst_name)
                    if added:
                        orig_dirs[dst_bin] = os.path.dirname(real)
                        copied_dylibs.add(dst_name)
                        changed = True
                    to_rewrite.append((dep, new_ref))

        if to_rewrite:
            ensure_writable(binary)
            if binary.startswith(frameworks_dir):
                add_rpath_if_missing(binary, "@loader_path")
                add_rpath_if_missing(binary, "@executable_path/../Frameworks")
            for old_dep, new_dep in to_rewrite:
                run(["install_name_tool", "-change", old_dep, new_dep, binary])
            changed = True
    if not changed:
        break

# 清理所有残留 /opt/homebrew 或 /usr/local LC_RPATH，并严格校验 0 条外部依赖泄露
leaks = []
for binary in all_machos():
    for rp in otool_rpaths(binary):
        if rp.startswith(("/opt/homebrew", "/usr/local")):
            ensure_writable(binary)
            run(["install_name_tool", "-delete_rpath", rp, binary], check=False)
    self_id, deps = otool_entries(binary)
    if self_id and self_id.startswith(("/opt/homebrew/", "/usr/local/")):
        leaks.append((binary, f"[ID] {self_id}"))
    for dep in deps:
        if dep.startswith(("/opt/homebrew/", "/usr/local/")):
            leaks.append((binary, dep))
        elif dep.startswith("@rpath/"):
            rel = dep[len("@rpath/"):]
            if not os.path.exists(os.path.join(frameworks_dir, rel)):
                leaks.append((binary, f"[缺失 @rpath] {dep}"))

if leaks:
    for b, d in leaks[:20]:
        print(f"残留或缺失依赖: {b} -> {d}", file=sys.stderr)
    sys.exit(2)

print(
    f"独立打包完成：内嵌 {copied_plugins} 个 Qt 插件、{len(copied_frameworks)} 个 Qt Framework、"
    f"{len(copied_dylibs)} 个第三方动态库，全包零外部依赖且 @rpath 全部闭环。"
)
PY

  echo "==> 递归代码签名并严格校验..."
  sign_bundle "$BUNDLE"
  codesign --verify --deep --strict "$BUNDLE"
  echo "    代码签名校验通过。"

  echo "==> 生成安装镜像 __DMG_NAME__ ..."
  DMG_ROOT="$PKG_STAGE/dmg-root"
  mkdir -p "$DMG_ROOT"
  cp -R "$BUNDLE" "$DMG_ROOT/ST-Player.app"
  ln -s /Applications "$DMG_ROOT/Applications"
  mkdir -p __REMOTE_DIR__/dist
  DMG_OUT="__REMOTE_DIR__/dist/__DMG_NAME__"
  rm -f "$DMG_OUT"
  hdiutil create -volname "ST-Player __VERSION__" -srcfolder "$DMG_ROOT" -ov -format UDZO "$DMG_OUT"
  ls -lh "$DMG_OUT"
  INSTALL_SRC="$BUNDLE"
fi

if [ "__NO_INSTALL__" != "1" ]; then
  echo "==> 安装到 /Applications/ST-Player.app..."
  if [ -x "/Applications/ST-Player.app/Contents/MacOS/ST-Player" ]; then
    "/Applications/ST-Player.app/Contents/MacOS/ST-Player" --quit 2>/dev/null || true
    sleep 1
  fi
  killall -9 lanbridge LanBridge ST-Player 2>/dev/null || true
  sleep 1

  rm -rf /Applications/ST-Player.app
  cp -R "$INSTALL_SRC" /Applications/ST-Player.app
  if [ "__PACKAGE_DMG__" != "1" ]; then
    sign_bundle /Applications/ST-Player.app
  fi

  echo "==> 安装完成：/Applications/ST-Player.app"
  ls -la /Applications/ST-Player.app/Contents/MacOS/

  if [ "__LAUNCH__" = "1" ]; then
    open -a /Applications/ST-Player.app --args --tray
    sleep 2
    pgrep -fl "ST-Player" || true
  fi
else
  echo "==> 已跳过安装到 /Applications（-NoInstall），不影响本机已安装版本。"
fi

if [ -n "${PKG_STAGE:-}" ] && [ -d "${PKG_STAGE:-}" ]; then
  rm -rf "$PKG_STAGE"
fi
'@

$remoteDirEval = $RemoteDir -replace '^~', '$HOME'
$remoteScript = $remoteScript.
    Replace("__CLEAN__", $cleanFlag).
    Replace("__SKIP_TESTS__", $skipTestsFlag).
    Replace("__PACKAGE_DMG__", $packageFlag).
    Replace("__NO_INSTALL__", $noInstallFlag).
    Replace("__LAUNCH__", $launchFlag).
    Replace("__REMOTE_DIR__", $remoteDirEval).
    Replace("__DMG_NAME__", $DmgName).
    Replace("__VERSION__", $AppVersion)
$remoteScriptUnix = $remoteScript -replace "`r`n", "`n"
$b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($remoteScriptUnix))

& ssh @sshBase $MacHost "echo $b64 | base64 -d | bash"
if ($LASTEXITCODE -ne 0) {
    throw "Mac 端编译部署失败，退出码 $LASTEXITCODE"
}

if ($PackageDmg) {
    $LocalDist = Join-Path $RepoRoot "dist"
    if (-not (Test-Path $LocalDist)) {
        New-Item -ItemType Directory -Path $LocalDist -Force | Out-Null
    }
    $LocalDmg = Join-Path $LocalDist $DmgName
    Write-Host "==> 4. 拉取 macOS 安装镜像到 $LocalDmg ..." -ForegroundColor Cyan
    & scp @sshBase "${MacHost}:${RemoteDir}/dist/$DmgName" $LocalDmg
    if ($LASTEXITCODE -ne 0) {
        throw "拉取 .dmg 安装镜像失败，退出码 $LASTEXITCODE"
    }
    $item = Get-Item $LocalDmg
    $hash = (Get-FileHash $LocalDmg -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host ("    拉取完成：{0} ({1:N2} MB, SHA-256: {2})" -f $LocalDmg, ($item.Length / 1MB), $hash) -ForegroundColor Green
}

Write-Host "==> Mac 端编译、测试与部署全部成功！" -ForegroundColor Green
