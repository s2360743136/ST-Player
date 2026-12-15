#Requires -Version 7
<#
.SYNOPSIS
    命令行一键构建：自动进入 VS 开发环境（cl/vcpkg 才在 PATH 上），再按 CMake 预设配置、编译、测试。

.EXAMPLE
    ./scripts/build.ps1                    # Debug 构建并跑测试
    ./scripts/build.ps1 -Preset msvc-release -SkipTests
    ./scripts/build.ps1 -Preset msvc-release -Package   # 额外安装并打 zip 包
    ./scripts/build.ps1 -Installer         # 生成安装包 dist/ST-Player-<版本>-setup.exe（要先装 Inno Setup 6）
#>
param(
    [string]$Preset = 'msvc-debug',
    [switch]$SkipTests,
    [switch]$Clean,
    [switch]$Package,
    [switch]$Installer
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

# 安装包只能用 Release 版打（Debug 版依赖调试版运行库，别的电脑上没有）：没指定预设时自动换成 msvc-release
if ($Installer -and -not $PSBoundParameters.ContainsKey('Preset')) {
    $Preset = 'msvc-release'
}

# 中文 MSVC 在控制台输出代码页为 65001 而系统 ACP 为 936 时，cl /showIncludes 输出 UTF-8，
# 但 CMake 按 ACP 解码后会把 msvc_deps_prefix 写成双重乱码，导致 Ninja 头文件依赖彻底失效、增量编译混链旧 obj 闪退。
# 构建期间临时把控制台输出代码页对齐系统 ACP，构建结束恢复原值。
function Set-ConsoleOutputToAcp {
    if (-not $IsWindows) { return $null }
    if (-not ('MpKernel32Cp' -as [type])) {
        Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
public static class MpKernel32Cp {
    [DllImport("kernel32.dll")] public static extern uint GetACP();
    [DllImport("kernel32.dll")] public static extern uint GetConsoleOutputCP();
    [DllImport("kernel32.dll")] public static extern bool SetConsoleOutputCP(uint wCodePageID);
}
'@
    }
    $acp = [MpKernel32Cp]::GetACP()
    $cur = [MpKernel32Cp]::GetConsoleOutputCP()
    if ($acp -ne 0 -and $cur -ne 0 -and $acp -ne $cur) {
        [void][MpKernel32Cp]::SetConsoleOutputCP($acp)
        return $cur
    }
    return $null
}

function Initialize-DevEnvironment {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) {
        return  # 已经在开发者命令行里
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) {
        throw '找不到 vswhere.exe，请先安装 Visual Studio 或 Build Tools（含"使用 C++ 的桌面开发"）'
    }
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) {
        throw '没有找到带 MSVC 工具链的 Visual Studio 安装'
    }
    # 开发环境脚本内部还会调 vswhere，不在 PATH 上会打印一行"不是内部或外部命令"
    $env:PATH = "$(Split-Path $vswhere);$env:PATH"
    Import-Module (Join-Path $vsPath 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vsPath -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

    # VS 自带的 vcpkg；用户自己装了 vcpkg 并设置了 VCPKG_ROOT 时以用户的为准
    if (-not $env:VCPKG_ROOT) {
        $env:VCPKG_ROOT = Join-Path $vsPath 'VC\vcpkg'
    }
}

Initialize-DevEnvironment
$savedOutputCp = Set-ConsoleOutputToAcp
Push-Location $root
try {
    cmake --preset $Preset
    if ($LASTEXITCODE) { throw "配置失败（$LASTEXITCODE）" }

    # vcpkg install 等子进程会把共享控制台输出代码页改回 65001，编译前必须再对齐一次 ACP，
    # 确保 cl /showIncludes 输出编码与 rules.ninja 中的 msvc_deps_prefix 完全一致
    [void](Set-ConsoleOutputToAcp)
    # 正式打包/发版或显式传 -Clean 时先清本工程目标文件再编译，彻底避免旧 obj 混链
    $buildArgs = @('--build', '--preset', $Preset)
    if ($Clean -or $Package -or $Installer) {
        $buildArgs += '--clean-first'
    }
    cmake @buildArgs
    if ($LASTEXITCODE) { throw "编译失败（$LASTEXITCODE）" }

    if (-not $SkipTests) {
        ctest --preset $Preset
        if ($LASTEXITCODE) { throw "测试失败（$LASTEXITCODE）" }
    }

    if ($Package) {
        cmake --install "build/$Preset"
        if ($LASTEXITCODE) { throw "安装失败（$LASTEXITCODE）" }
        Push-Location "build/$Preset"
        try { cpack } finally { Pop-Location }
    }

    if ($Installer) {
        # 具体步骤（暂存、检查、调 Inno Setup）在 packaging/make_installer.cmake 里，CLion 里构建 installer 目标走的是同一套
        cmake --build --preset $Preset --target installer
        if ($LASTEXITCODE) { throw "生成安装包失败（$LASTEXITCODE）" }
    }
}
finally {
    Pop-Location
    if ($null -ne $savedOutputCp) {
        [void][MpKernel32Cp]::SetConsoleOutputCP($savedOutputCp)
    }
}
