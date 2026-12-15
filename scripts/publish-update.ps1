#Requires -Version 7
<#
.SYNOPSIS
    发布播放器更新：给安装包写一份签过名的更新清单（latest.json），连同安装包传到服务器的 /update/ 目录。
    装好的播放器每天查一次清单，有新版本就提示用户（见 server/README.md 的「发布播放器更新」）。

.DESCRIPTION
    清单内容是版本号、安装包文件名、大小、SHA-256 和更新内容，用本机的私钥（ECDSA P-256）签名；
    播放器里只带对应的公钥（apps/player/updater.cpp 的 kUpdatePublicKey），签名对不上就不装。
    上传顺序：先传安装包，最后才换掉 latest.json（都是先传成临时名再改名），用户不会看到只传了一半的版本。

.EXAMPLE
    ./scripts/build.ps1 -Installer
    $env:ST_PLAYER_UPDATE_SERVER = '<ssh 主机名>'   # 或者每次用 -Server 指定（私有信息，见 server/README.private.md）
    $env:ST_PLAYER_UPDATE_MIRROR = '<直连站点>'     # 可选，或者用 -Mirror 指定
    ./scripts/publish-update.ps1 -Notes "修复了 xxx；新增 yyy"
    ./scripts/publish-update.ps1 -Notes "..." -DryRun   # 只生成清单、自己验一遍签名，不上传
    ./scripts/publish-update.ps1 -NewKey               # 第一次用：生成签名私钥，打印要写进程序的公钥

    # 安卓版（同一把签名钥匙）：android 目录里 ./gradlew assembleRelease 之后
    ./scripts/publish-update.ps1 -Android -Notes "..."

    # macOS 版（同一把签名钥匙）：先跑 ./scripts/deploy-mac.ps1 -PackageDmg 生成 dist/ST-Player-<版本>-macos-arm64.dmg
    ./scripts/publish-update.ps1 -MacOS -Notes "..."
#>
param(
    [string]$Notes,                       # 更新内容，提示新版本时给用户看（多行用 `n 分隔）
    [string]$Installer,                   # 安装包；默认按 CMakeLists.txt 里的版本找 dist/ST-Player-<版本>-setup.exe（或 -MacOS 对应 .dmg）
    [string]$KeyFile = (Join-Path $HOME '.st-player/update-signing.pem'),
    [string]$Server = $env:ST_PLAYER_UPDATE_SERVER,  # 服务器的 ssh 主机名（~/.ssh/config 里配好的）
    [string]$RemoteDir = '/var/lib/st-player/update',
    [string]$PublicUrl = $env:ST_PLAYER_PUBLIC_URL,  # 传完从这里下载清单核对一遍（如 https://player.example.com）
    # 直连下载的站点（不经 Cloudflare，国内快十倍左右），如 https://dl.example.com:8443：写进清单的 mirrors，
    # 播放器先从 <站点>/update/ 下安装包，不行再退回 PublicUrl。默认取环境变量 ST_PLAYER_UPDATE_MIRROR（多个用逗号隔开）
    [string[]]$Mirror = @(($env:ST_PLAYER_UPDATE_MIRROR ?? '') -split '[,;\s]+' | Where-Object { $_ }),
    # 发布安卓版：版本号取 android/app/build.gradle.kts（versionCode 比大小），清单是 android-latest.json，
    # 安装包传成 ST-Player-android-<版本>.apk
    [switch]$Android,
    # 发布 macOS 版：版本号取 CMakeLists.txt，清单是 macos-latest.json，
    # 安装包为 dist/ST-Player-<版本>-macos-arm64.dmg
    [switch]$MacOS,
    [switch]$DryRun,
    [switch]$Force,                       # 服务器上的版本不比这次旧也照样发（一般是要撤回一个有问题的版本）
    [switch]$NewKey
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$curve = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256

# 公钥的 X、Y 坐标连在一起，十六进制
function Get-PublicKeyHex([System.Security.Cryptography.ECDsa]$Key) {
    $point = $Key.ExportParameters($false).Q
    return [Convert]::ToHexString($point.X + $point.Y).ToLowerInvariant()
}

if ($NewKey) {
    if (Test-Path $KeyFile) {
        throw "私钥已经存在，不覆盖：$KeyFile（真要换钥匙就先自己挪走它；换了以后旧版播放器就认不出新签名了）"
    }
    New-Item -ItemType Directory -Force (Split-Path $KeyFile) | Out-Null
    $key = [System.Security.Cryptography.ECDsa]::Create($curve)
    Set-Content -Path $KeyFile -Value $key.ExportPkcs8PrivateKeyPem() -NoNewline -Encoding ascii
    Write-Host "已生成私钥：$KeyFile（另外备份一份，丢了就发不了更新）"
    Write-Host "把下面的公钥写进 apps/player/updater.cpp 的 kUpdatePublicKey："
    $bytes = [Convert]::FromHexString((Get-PublicKeyHex $key))
    for ($i = 0; $i -lt 64; $i += 16) {
        Write-Host ('    ' + (($bytes[$i..($i + 15)] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', ') + ',')
    }
    return
}

if (-not $Notes) {
    throw '要用 -Notes 写这一版的更新内容（提示新版本时给用户看）'
}

if ($Android -and $MacOS) {
    throw '-Android 和 -MacOS 不能同时指定，请分别发布'
}

# ---- 版本号、安装包 ----
if ($Android) {
    # 安卓版：versionName 给人看，versionCode 比大小（手机上靠它判断有没有新版本）
    $gradle = Get-Content (Join-Path $root 'android/app/build.gradle.kts') -Raw
    if ($gradle -notmatch 'versionName\s*=\s*"([0-9]+(?:\.[0-9]+){1,3})"') {
        throw 'android/app/build.gradle.kts 里找不到 versionName = "x.y.z"'
    }
    $version = $Matches[1]
    if ($gradle -notmatch 'versionCode\s*=\s*([0-9]+)') {
        throw 'android/app/build.gradle.kts 里找不到 versionCode'
    }
    $versionCode = [long]$Matches[1]
    if (-not $Installer) {
        $Installer = Join-Path $root 'android/app/build/outputs/apk/release/app-release.apk'
    }
    if (-not (Test-Path $Installer)) {
        throw "找不到安装包：$Installer（先在 android 目录跑 ./gradlew assembleRelease）"
    }
    $file = Get-Item $Installer
    $publishName = "ST-Player-android-$version.apk"  # 服务器上的文件名（编出来的叫 app-release.apk）
    $latestName = 'android-latest.json'
    $keepPattern = 'ST-Player-android-*.apk'
} elseif ($MacOS) {
    $cmake = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
    if ($cmake -notmatch 'project\([^)]*?VERSION\s+([0-9]+(?:\.[0-9]+){1,3})') {
        throw 'CMakeLists.txt 里找不到 project(... VERSION x.y.z)'
    }
    $version = $Matches[1]
    if (-not $Installer) {
        $Installer = Join-Path $root "dist/ST-Player-$version-macos-arm64.dmg"
    }
    if (-not (Test-Path $Installer)) {
        throw "找不到 macOS 安装镜像：$Installer（先跑 ./scripts/deploy-mac.ps1 -PackageDmg）"
    }
    $file = Get-Item $Installer
    if ($file.Name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]*\.dmg$') {
        throw "macOS 安装包文件名只能有字母、数字和 . _ - 且以 .dmg 结尾：$($file.Name)"
    }
    if ($file.Name -notlike "*-$version-*") {
        throw "安装包 $($file.Name) 的版本和 CMakeLists.txt 里的 $version 对不上"
    }
    $publishName = $file.Name
    $latestName = 'macos-latest.json'
    $keepPattern = 'ST-Player-*-macos-*.dmg'
} else {
    $cmake = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
    if ($cmake -notmatch 'project\([^)]*?VERSION\s+([0-9]+(?:\.[0-9]+){1,3})') {
        throw 'CMakeLists.txt 里找不到 project(... VERSION x.y.z)'
    }
    $version = $Matches[1]
    if (-not $Installer) {
        $Installer = Join-Path $root "dist/ST-Player-$version-setup.exe"
    }
    if (-not (Test-Path $Installer)) {
        throw "找不到安装包：$Installer（先跑 ./scripts/build.ps1 -Installer）"
    }
    $file = Get-Item $Installer
    if ($file.Name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]*\.exe$') {
        throw "安装包文件名只能有字母、数字和 . _ -：$($file.Name)"
    }
    if ($file.Name -notlike "*-$version-*") {
        throw "安装包 $($file.Name) 的版本和 CMakeLists.txt 里的 $version 对不上"
    }
    $publishName = $file.Name
    $latestName = 'latest.json'
    $keepPattern = 'ST-Player-*-setup.exe'
}
$sha256 = (Get-FileHash $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()

# ---- 签名 ----
if (-not (Test-Path $KeyFile)) {
    throw "找不到签名私钥：$KeyFile（第一次用先跑 -NewKey）"
}
$key = [System.Security.Cryptography.ECDsa]::Create()
$key.ImportFromPem((Get-Content $KeyFile -Raw))
# 私钥要和程序里的公钥是一对，否则发出去的更新谁也装不上
$source = Get-Content (Join-Path $root 'apps/player/updater.cpp') -Raw
if ($source -notmatch '(?s)kUpdatePublicKey = \{(.*?)\};') {
    throw 'apps/player/updater.cpp 里找不到 kUpdatePublicKey'
}
$embedded = (([regex]::Matches($Matches[1], '0x([0-9a-fA-F]{2})') | ForEach-Object { $_.Groups[1].Value }) -join '').ToLowerInvariant()
if ($embedded -ne (Get-PublicKeyHex $key)) {
    throw "私钥 $KeyFile 和程序里的公钥（updater.cpp 的 kUpdatePublicKey）不是一对"
}
if ($Android) {
    # 安卓版里也带着同一把公钥（UpdateManifest.kt 的 PUBLIC_KEY，两段字符串拼起来）
    $kotlin = Get-Content (Join-Path $root 'android/app/src/main/java/com/stplayer/android/core/UpdateManifest.kt') -Raw
    if ($kotlin -notmatch '(?s)PUBLIC_KEY = "([0-9a-f]+)" \+\s*"([0-9a-f]+)"') {
        throw 'android/.../UpdateManifest.kt 里找不到 PUBLIC_KEY'
    }
    if (($Matches[1] + $Matches[2]) -ne (Get-PublicKeyHex $key)) {
        throw "私钥 $KeyFile 和安卓版里的公钥（UpdateManifest.kt 的 PUBLIC_KEY）不是一对"
    }
}

$mirrorDirs = @($Mirror | ForEach-Object {
        if ($_ -notmatch '^https://[^/?#]+(/[^?#]*)?$') {
            throw "直连站点要以 https:// 开头、不带 ? 和 #：$_"
        }
        $_.TrimEnd('/') + '/update/'
    })
$manifestFields = [ordered]@{
    version = $version
    file    = $publishName
    size    = $file.Length
    sha256  = $sha256
    notes   = $Notes.Trim()
    date    = (Get-Date).ToString('yyyy-MM-dd')
}
if ($Android) {
    $manifestFields.Insert(1, 'versionCode', $versionCode)
}
if ($mirrorDirs.Count -gt 0) {
    $manifestFields.mirrors = $mirrorDirs
}
$manifest = $manifestFields | ConvertTo-Json -Compress
$manifestBytes = [Text.Encoding]::UTF8.GetBytes($manifest)
$signature = $key.SignData($manifestBytes, [System.Security.Cryptography.HashAlgorithmName]::SHA256)  # r‖s，64 字节
if (-not $key.VerifyData($manifestBytes, $signature, [System.Security.Cryptography.HashAlgorithmName]::SHA256)) {
    throw '签完自己验签没通过'
}
$latest = [ordered]@{ manifest = $manifest; signature = [Convert]::ToBase64String($signature) } | ConvertTo-Json -Compress
$latestFile = Join-Path ([IO.Path]::GetTempPath()) "st-player-$latestName"
[IO.File]::WriteAllText($latestFile, $latest, [Text.UTF8Encoding]::new($false))
Write-Host "清单：$manifest"
if ($DryRun) {
    Write-Host "（-DryRun，没有上传）清单在 $latestFile"
    return
}

# ---- 上传 ----
if (-not $Server) {
    throw '要用 -Server 指定服务器的 ssh 主机名（或者设环境变量 ST_PLAYER_UPDATE_SERVER）'
}
if (-not $PublicUrl) {
    throw '要用 -PublicUrl 指定服务器对外地址（如 https://player.example.com，或设环境变量 ST_PLAYER_PUBLIC_URL）'
}
$PublicUrl = $PublicUrl.TrimEnd('/')
function Invoke-Remote([string]$Command) {
    ssh $Server $Command
    if ($LASTEXITCODE -ne 0) {
        throw "服务器上的命令失败（$LASTEXITCODE）：$Command"
    }
}

# 不往回发：服务器上已经是同一个或更新的版本时，用户那边不会提示，多半是忘了改版本号
try {
    $current = Invoke-RestMethod "$PublicUrl/update/$latestName" -Headers @{ 'Cache-Control' = 'no-cache' }
    $currentManifest = $current.manifest | ConvertFrom-Json
    $currentVersion = $currentManifest.version
    $currentCode = $currentManifest.versionCode
} catch {
    $currentVersion = $null  # 第一次发布，服务器上还没有
    $currentCode = $null
}
if ($Android) {
    if ($currentCode -and [long]$currentCode -ge $versionCode -and -not $Force) {
        throw "服务器上已经是 $currentVersion（versionCode $currentCode），这次是 $version（$versionCode）：先改 android/app/build.gradle.kts 里的 versionCode、versionName 重新打包（确实要发就加 -Force）"
    }
} elseif ($currentVersion -and [version]$currentVersion -ge [version]$version -and -not $Force) {
    throw "服务器上已经是 $currentVersion，这次是 $version：先改 CMakeLists.txt 里的版本号重新打包（确实要发就加 -Force）"
}
# 同名安装包内容不一样时不覆盖：Cloudflare 可能还缓存着旧的，用户下到旧文件会核对失败
$remoteHash = (ssh $Server "sha256sum '$RemoteDir/$publishName' 2>/dev/null | cut -d' ' -f1")
if ($remoteHash -and $remoteHash.Trim() -ne $sha256) {
    throw "服务器上已经有一个内容不同的 $publishName：改个版本号重新打包再发"
}

Write-Host "上传 $publishName（$([math]::Round($file.Length / 1MB, 1)) MB）…"
Invoke-Remote "install -d -m 755 '$RemoteDir'"
# 先传成点开头的临时名（服务不提供点开头的文件），传完再改名
scp $file.FullName "${Server}:$RemoteDir/.$publishName.part"
if ($LASTEXITCODE -ne 0) { throw '上传安装包失败' }
Invoke-Remote "chmod 644 '$RemoteDir/.$publishName.part' && mv -f '$RemoteDir/.$publishName.part' '$RemoteDir/$publishName'"
# 换清单之前先从每个直连站点下一遍安装包核对：不通的话播放器虽然会退回 Cloudflare，但就白写了，先报出来
foreach ($dir in $mirrorDirs) {
    $probe = Join-Path ([IO.Path]::GetTempPath()) ("st-player-mirror-check" + [IO.Path]::GetExtension($publishName))
    try {
        Invoke-WebRequest "$dir$publishName" -OutFile $probe -TimeoutSec 120
        $mirrorHash = (Get-FileHash $probe -Algorithm SHA256).Hash.ToLowerInvariant()
    } catch {
        throw "直连站点下载不了安装包（清单还没换，服务器上还是旧版本）：$dir$publishName：$($_.Exception.Message)"
    } finally {
        Remove-Item $probe -ErrorAction SilentlyContinue
    }
    if ($mirrorHash -ne $sha256) {
        throw "直连站点给的安装包和本地的不一样（清单还没换）：$dir$publishName"
    }
    Write-Host "直连站点核对通过：$dir"
}
scp $latestFile "${Server}:$RemoteDir/.$latestName.part"
if ($LASTEXITCODE -ne 0) { throw '上传清单失败' }
Invoke-Remote "chmod 644 '$RemoteDir/.$latestName.part' && mv -f '$RemoteDir/.$latestName.part' '$RemoteDir/$latestName'"
# 只留最近 3 个安装包：正在下载旧清单的用户还能下完，再旧的没用了
Invoke-Remote "cd '$RemoteDir' && ls -t $keepPattern | tail -n +4 | xargs -r rm -f --"

# ---- 核对 ----
$check = Invoke-RestMethod "$PublicUrl/update/$latestName" -Headers @{ 'Cache-Control' = 'no-cache' }
if ($check.manifest -ne $manifest) {
    throw "从 $PublicUrl 下载到的清单和刚传的不一样（缓存？），请检查"
}
Write-Host "已发布 $version：$PublicUrl/update/$latestName"
