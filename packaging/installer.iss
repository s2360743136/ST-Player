; ST-Player 的 Windows 安装包脚本（Inno Setup 6）。
; 平时不用直接编译它：构建 installer 目标（./scripts/build.ps1 -Installer）会先把程序和依赖装到暂存目录，
; 再带上 /DStageDir=暂存目录 /DAppVersion=版本号 调 ISCC 编译这里，安装包输出到 dist/。
;
; 装在当前用户名下（%LOCALAPPDATA%\Programs\ST-Player；改名前装在 MediaPlayer 文件夹的，升级时原地覆盖），不弹管理员授权；
; 可选「开机自动启动」，写的注册表值和程序设置里的开关是同一个（apps/player/app_settings.cpp），两边互相看得到。

#ifndef StageDir
  ; 用 Inno Setup 的界面直接打开这个文件编译时，默认找 msvc-release 预设的暂存目录
  #define StageDir AddBackslash(SourcePath) + "..\build\msvc-release\installer-stage\bin"
#endif
#if !FileExists(StageDir + "\player.exe")
  #error 找不到要打包的程序，请先构建 installer 目标（./scripts/build.ps1 -Installer）
#endif
#ifndef AppVersion
  ; 版本号默认取 player.exe 里记的（来自 CMakeLists.txt 的 project(VERSION)）
  #define AppVersion GetFileProductVersion(StageDir + "\player.exe")
#endif
; 文件关联要登记的扩展名（VideoExtensions、AudioExtensions、ImageExtensions，逗号分隔）：
; make_installer.cmake 从 src/core/media_kind.cpp 读出来写进这个文件，程序认什么就登记什么
#ifndef ExtensionsFile
  #define ExtensionsFile AddBackslash(StageDir) + "..\..\installer-extensions.iss"
#endif
#if !FileExists(ExtensionsFile)
  #error 找不到文件类型列表 installer-extensions.iss，请先构建 installer 目标（./scripts/build.ps1 -Installer）
#endif
#include ExtensionsFile

#define AppExe "player.exe"
; 下面这些是这个程序在系统里的"身份"，多数必须和程序里的一致：
;   RunValueName：开机启动项的值名（app_settings.cpp 的 kRunValue）
;   AppMutexName：单实例互斥量（single_instance.cpp 的 kMutexName），用来判断播放器在不在运行
;   RunKeyPath、ApprovedKeyPath：开机启动项、任务管理器启用记录所在的注册表位置（HKEY_CURRENT_USER 下）
;   ProgIdPrefix：每种扩展名一个"文件类型"（如 STPlayer.mp4），登记成"能打开它的程序"之一
;   RegisteredAppName、AppRegKey：系统"默认应用"里的条目（AppRegKey 下的 Capabilities），程序设置里"设为默认"按钮靠它直达
;     （apps/player/default_apps.h 的 kRegisteredAppName）
;   EncryptedExtension：加密文件的扩展名（core/media_kind.h 的 kEncryptedExtension），本程序自己的格式，直接设成用它打开
#ifdef TestBuild
  ; 测试安装脚本用（编译时加 /DTestBuild）：换一整套身份，和真正装着的那份互不相干。
  ; 测试版装了又卸，不会动到正式版的"已安装的应用"条目、快捷方式、文件关联和开机启动项；
  ; 互斥量换成不存在的名字，卸载时也不会把开发机上正开着的播放器关掉
  #define AppIdGuid "{{7C1E4F52-9B3D-4E0A-8F61-2D5A7B9C3E14}"
  #define AppName "ST-Player（安装测试）"
  #define RunValueName "mediaplayer"
  #define AppMutexName "Local\st-player-install-test-no-such-mutex"
  #define RunKeyPath "Software\mediaplayer-smoke\Run"
  #define ApprovedKeyPath "Software\mediaplayer-smoke\StartupApproved\Run"
  #define ProgIdPrefix "STPlayerInstallTest."
  #define RegisteredAppName "STPlayerInstallTest"
  #define AppRegKey "Software\STPlayerInstallTest"
  #define EncryptedExtension "stpenctest"
  #define InstallDirName "MediaPlayerInstallTest"
  #define SettingsKeyPath "Software\mediaplayer-smoke"
  #define DataDirName "mediaplayer-smoke"
#else
  ; AppId 是这个程序在"已安装的应用"里的身份：覆盖安装、升级时靠它找到旧版本。定下来以后不能再改
  #define AppIdGuid "{{0239AA0E-A5DC-48A7-BF8A-5B757AFB9364}"
  #define AppName "ST-Player"
  #define RunValueName "mediaplayer"
  #define AppMutexName "Local\mediaplayer.single-instance"
  #define RunKeyPath "Software\Microsoft\Windows\CurrentVersion\Run"
  #define ApprovedKeyPath "Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"
  #define ProgIdPrefix "STPlayer."
  #define RegisteredAppName "STPlayer"
  #define AppRegKey "Software\STPlayer"
  #define EncryptedExtension "stpenc"
  ; 安装到 %LOCALAPPDATA%\Programs 下的哪个文件夹。改名前（0.1.0）装在 MediaPlayer 文件夹，升级时沿用原来的位置
  #define InstallDirName "ST-Player"
  ; 程序的设置（QSettings 按组织名 mediaplayer 存在注册表里）和数据（截图历史、闪退记录）的位置，卸载时问要不要删
  #define SettingsKeyPath "Software\mediaplayer"
  #define DataDirName "mediaplayer"
#endif
#define CapabilitiesKey AppRegKey + "\Capabilities"
; 改名前的程序名：升级时把旧名字的快捷方式（"媒体播放器.lnk"）换掉
#define OldAppName "媒体播放器"

[Setup]
AppId={#AppIdGuid}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
VersionInfoVersion={#AppVersion}
VersionInfoDescription={#AppName} 安装程序
VersionInfoProductName={#AppName}
; 只给当前用户装：不需要管理员权限，{autopf} 就是 %LOCALAPPDATA%\Programs。
; 开机自启也写在当前用户名下，和程序设置里的开关一致
PrivilegesRequired=lowest
DefaultDirName={autopf}\{#InstallDirName}
; 快捷方式直接放进「开始」菜单，不建程序组文件夹
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Qt 6 最低支持 Windows 10 1809
MinVersion=10.0.17763
SetupIconFile=..\apps\player\resources\player.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
; 跟随系统的浅色 / 深色模式
WizardStyle=modern dynamic
OutputDir=..\dist
OutputBaseFilename=ST-Player-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
; 安装日志写到 %TEMP%\Setup Log *.txt，装不上时好查原因
SetupLogging=yes
; 覆盖安装时旧版多半在托盘里运行：[Code] 里先让它自己退出；没退干净的，
; 再由"重启管理器"列出占用文件的程序、问要不要关。播放器没登记自动重启，装完不用它来重启
CloseApplications=yes
RestartApplications=no
; 改了文件关联：装完、卸完通知资源管理器刷新图标和"打开方式"
ChangesAssociations=yes

[Languages]
; 简体中文翻译在 Inno Setup 官方仓库里维护，6.7 的安装包还没带上：装了就用自带的（和编译器版本配套），
; 没装用这里的 ChineseSimplified.isl（取自 github.com/jrsoftware/issrc 的 Files/Languages，适用 6.5 及以上）
#if FileExists(CompilerPath + "Languages\ChineseSimplified.isl")
Name: "chinesesimplified"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#else
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"
#endif

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
; 默认勾上：截图、贴图的全局快捷键要程序在后台运行才有用。覆盖安装时按现在的实际情况勾选（见 [Code]）
Name: "autostart"; Description: "开机时自动启动（只在任务栏右下角的托盘里待命，不弹出窗口）"; GroupDescription: "开机启动："

[Files]
; 暂存目录里的全部：exe、Qt/FFmpeg/SDL3 的 DLL、Qt 插件（platforms\ 等子目录）、VC++ 运行库
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent
; 播放器里点"立即更新"时带 /SILENT /RELAUNCH=1 运行安装包：静默装完自动重新打开（上一条在静默安装时不会执行）
Filename: "{app}\{#AppExe}"; Flags: nowait; Check: RelaunchRequested

[Code]
const
  RunKey = '{#RunKeyPath}';
  // 任务管理器「启动应用」页的启用/禁用记录，值名和 Run 里的一样：第一个字节 02 = 启用、03 = 禁用
  ApprovedKey = '{#ApprovedKeyPath}';
  SettingsKey = '{#SettingsKeyPath}';

var
  // 「开机自动启动」的勾选只按注册表初始化一次：用户回到这一页自己改过的，不能再被覆盖
  AutostartTaskInitialized: Boolean;
  // 覆盖安装：开始复制文件前，安装目录里已经有 player.exe
  Upgrading: Boolean;

// 开机启动项的命令行，和程序里 autostart_command() 拼出来的一模一样："<exe 路径>" --tray
function AutostartCommand(): String;
begin
  Result := '"' + ExpandConstant('{app}\{#AppExe}') + '" --tray';
end;

// 开机启动项是不是指向这次安装的位置（不管是安装时勾的，还是后来在程序设置里开的）
function AutostartPointsHere(): Boolean;
var
  Command: String;
begin
  Result := False;
  if RegQueryStringValue(HKCU, RunKey, '{#RunValueName}', Command) then
    Result := CompareText(Command, AutostartCommand()) = 0;
end;

// 是不是在任务管理器里被禁用了：第一个字节是奇数（03）表示禁用。没有这一项按启用算
function AutostartDisabledInTaskManager(): Boolean;
var
  Data: AnsiString;
begin
  Result := False;
  if RegQueryBinaryValue(HKCU, ApprovedKey, '{#RunValueName}', Data) then
    if Length(Data) > 0 then
      Result := (Ord(Data[1]) and 1) <> 0;
end;

procedure EnableAutostart();
begin
  RegWriteStringValue(HKCU, RunKey, '{#RunValueName}', AutostartCommand());
  // 以前在任务管理器里禁用过的话，这里勾上了就是要它生效
  RegDeleteValue(HKCU, ApprovedKey, '{#RunValueName}');
end;

// 只删指向这里的：开发时从别处运行的播放器也可能开了开机自启（值名相同），那个不归安装包管
procedure RemoveAutostartIfHere();
begin
  if AutostartPointsHere() then
  begin
    RegDeleteValue(HKCU, RunKey, '{#RunValueName}');
    RegDeleteValue(HKCU, ApprovedKey, '{#RunValueName}');
  end;
end;

// ---- 文件关联 ----
// 把一种扩展名登记成本程序能打开的类型：一个文件类型（ProgID，如 STPlayer.mp4）、"打开方式"列表里的一项、
// 系统"默认应用"设置里的一项。不改用户现在用哪个程序打开：Windows 不允许程序自己改，要用户在系统设置里选
procedure RegisterExtension(const Ext, KindName: String);
var
  ProgId, Exe: String;
begin
  ProgId := '{#ProgIdPrefix}' + Ext;
  Exe := ExpandConstant('{app}\{#AppExe}');
  RegWriteStringValue(HKCU, 'Software\Classes\' + ProgId, '', Uppercase(Ext) + ' ' + KindName);
  RegWriteStringValue(HKCU, 'Software\Classes\' + ProgId + '\DefaultIcon', '', '"' + Exe + '",0');
  RegWriteStringValue(HKCU, 'Software\Classes\' + ProgId + '\shell\open\command', '', '"' + Exe + '" "%1"');
  RegWriteStringValue(HKCU, 'Software\Classes\.' + Ext + '\OpenWithProgids', ProgId, '');
  RegWriteStringValue(HKCU, '{#CapabilitiesKey}\FileAssociations', '.' + Ext, ProgId);
end;

// 只删我们写的：扩展名的键（如 .mp4）是各个程序共用的，里面别的程序的登记原样留着，空了才删
procedure UnregisterExtension(const Ext: String);
begin
  RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\{#ProgIdPrefix}' + Ext);
  RegDeleteValue(HKCU, 'Software\Classes\.' + Ext + '\OpenWithProgids', '{#ProgIdPrefix}' + Ext);
  RegDeleteKeyIfEmpty(HKCU, 'Software\Classes\.' + Ext + '\OpenWithProgids');
  RegDeleteKeyIfEmpty(HKCU, 'Software\Classes\.' + Ext);
end;

// 对逗号分隔的扩展名列表逐个登记（Register 为 True）或取消登记
procedure ForEachExtension(const List, KindName: String; Register: Boolean);
var
  Rest, Ext: String;
  Comma: Integer;
begin
  Rest := List;
  while Rest <> '' do
  begin
    Comma := Pos(',', Rest);
    if Comma = 0 then
    begin
      Ext := Rest;
      Rest := '';
    end
    else
    begin
      Ext := Copy(Rest, 1, Comma - 1);
      Delete(Rest, 1, Comma);
    end;
    if Register then
      RegisterExtension(Ext, KindName)
    else
      UnregisterExtension(Ext);
  end;
end;

procedure RegisterAssociations();
var
  Exe: String;
begin
  Exe := ExpandConstant('{app}\{#AppExe}');
  // 系统设置「默认应用」里的条目：名字、说明、图标，下面挂着它能打开的所有类型
  RegWriteStringValue(HKCU, '{#CapabilitiesKey}', 'ApplicationName', '{#AppName}');
  RegWriteStringValue(HKCU, '{#CapabilitiesKey}', 'ApplicationDescription', '播放视频和音乐、看图片，加密自己的媒体文件');
  RegWriteStringValue(HKCU, '{#CapabilitiesKey}', 'ApplicationIcon', '"' + Exe + '",0');
  RegWriteStringValue(HKCU, 'Software\RegisteredApplications', '{#RegisteredAppName}', '{#CapabilitiesKey}');
  ForEachExtension('{#VideoExtensions}', '视频', True);
  ForEachExtension('{#AudioExtensions}', '音频', True);
  ForEachExtension('{#ImageExtensions}', '图片', True);
  // 加密文件是本程序自己的格式，别的程序打不开：直接设成用它打开，双击就能看
  RegisterExtension('{#EncryptedExtension}', '加密文件');
  RegWriteStringValue(HKCU, 'Software\Classes\{#ProgIdPrefix}{#EncryptedExtension}', '', '加密的媒体文件');
  RegWriteStringValue(HKCU, 'Software\Classes\.{#EncryptedExtension}', '', '{#ProgIdPrefix}{#EncryptedExtension}');
end;

procedure UnregisterAssociations();
var
  Current: String;
begin
  ForEachExtension('{#VideoExtensions}', '', False);
  ForEachExtension('{#AudioExtensions}', '', False);
  ForEachExtension('{#ImageExtensions}', '', False);
  // .stpenc 的默认程序是我们设的才清掉
  if RegQueryStringValue(HKCU, 'Software\Classes\.{#EncryptedExtension}', '', Current) and
     (Current = '{#ProgIdPrefix}{#EncryptedExtension}') then
    RegDeleteValue(HKCU, 'Software\Classes\.{#EncryptedExtension}', '');
  UnregisterExtension('{#EncryptedExtension}');
  RegDeleteValue(HKCU, 'Software\RegisteredApplications', '{#RegisteredAppName}');
  RegDeleteKeyIncludingSubkeys(HKCU, '{#AppRegKey}');
end;

// 命令行里有没有明确指定任务（/TASKS=、/MERGETASKS=）：指定了就照命令行来，不再按注册表现状改勾选
function TasksGivenOnCommandLine(): Boolean;
begin
  Result := (ExpandConstant('{param:TASKS}') <> '') or (ExpandConstant('{param:MERGETASKS}') <> '');
end;

// 让正在运行的播放器退出：player.exe --quit 通知它走「退出」那条路（会先保存设置；正在录制时它会先问一声），
// 并且等它整个进程结束才返回。返回 True 表示现在没有在运行的了
function QuitRunningPlayer(): Boolean;
var
  ExePath: String;
  ResultCode: Integer;
begin
  if CheckForMutexes('{#AppMutexName}') then
  begin
    ExePath := ExpandConstant('{app}\{#AppExe}');
    if FileExists(ExePath) then
      Exec(ExePath, '--quit', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  end;
  Result := not CheckForMutexes('{#AppMutexName}');
end;

// 卸载完问要不要删设置（含加密保存的翻译、识字密钥）和截图历史。默认留着，重装后接着用；用户选「是」才删。
// 只删程序自己的数据，用户保存截图、录屏的文件夹（默认是「图片」「视频」）一律不碰
procedure AskToDeleteUserData();
var
  DataDir: String;
begin
  DataDir := ExpandConstant('{localappdata}\{#DataDirName}');
  if not DirExists(DataDir) and not RegKeyExists(HKCU, SettingsKey) then
    Exit;
  if SuppressibleMsgBox('要同时删除 {#AppName} 的设置和截图历史吗？' + #13#10#13#10 +
                        '设置：快捷键、翻译和识字服务的密钥等' + #13#10 +
                        '截图历史和闪退记录：' + DataDir + #13#10#13#10 +
                        '保存到「图片」等文件夹里的截图、录屏不会删除。' + #13#10 +
                        '选「否」就留着，重新安装后还能接着用。',
                        mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then
  begin
    DelTree(DataDir, True, True, True);
    RegDeleteKeyIncludingSubkeys(HKCU, SettingsKey);
  end;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  // 第一次进入「选择附加任务」页：覆盖安装时按注册表里的实际情况勾选「开机自动启动」，
  // 尊重用户装好以后在程序设置、任务管理器里做的改动；首次安装用 [Tasks] 里的默认值（勾上）。
  // 静默安装虽然不显示界面，也会走到这里：那时要照命令行和上次的选择来（见 CurStepChanged），不能改
  if (CurPageID <> wpSelectTasks) or AutostartTaskInitialized then
    Exit;
  AutostartTaskInitialized := True;
  if WizardSilent() or TasksGivenOnCommandLine() or not FileExists(ExpandConstant('{app}\{#AppExe}')) then
    Exit;
  if AutostartPointsHere() and not AutostartDisabledInTaskManager() then
  begin
    Log('开机自启：覆盖安装，现在是开着的，默认勾上');
    WizardSelectTasks('autostart');
  end
  else
  begin
    Log('开机自启：覆盖安装，现在是关着的，默认不勾');
    WizardSelectTasks('!autostart');
  end;
end;

// 播放器自动更新时带的 /RELAUNCH=1（见程序里的 MainWindow::install_update）：静默安装装完要重新打开播放器
function RelaunchRequested(): Boolean;
begin
  Result := WizardSilent() and (ExpandConstant('{param:RELAUNCH|0}') = '1');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Upgrading := FileExists(ExpandConstant('{app}\{#AppExe}'));
  // 覆盖安装时旧版多半在托盘里运行，exe 和 DLL 被占用换不掉：先让它自己退出。
  // 没退干净（比如用户选了不停止录制）也不在这里拦，后面"重启管理器"会列出占用文件的程序再问一次。
  // 首次安装不管：这时在运行的只可能是别处的播放器（比如开发时从 IDE 启动的），不占用要装的文件
  if Upgrading then
    QuitRunningPlayer();
  Result := '';
end;

// 按「开机自动启动」的勾选写入或删掉开机启动项
procedure ApplyAutostartChoice();
begin
  // 静默升级没有界面可选，[Tasks] 只会沿用上次安装时的勾选：命令行没明确指定任务（/TASKS、/MERGETASKS）时，
  // 开机自启保持原样，别盖掉用户后来在程序设置里的改动
  if WizardSilent() and Upgrading and not TasksGivenOnCommandLine() then
  begin
    Log('开机自启：静默升级、命令行没指定任务，保持原样');
    Exit;
  end;
  if WizardIsTaskSelected('autostart') then
  begin
    Log('开机自启：写入 ' + AutostartCommand());
    EnableAutostart();
  end
  else
  begin
    Log('开机自启：没勾，删掉指向这里的开机启动项（如果有）');
    RemoveAutostartIfHere();
  end;
end;

// 改名前装的快捷方式（"媒体播放器.lnk"）：指向这次安装的程序才删，用户自己建的同名快捷方式不动
procedure RemoveOldShortcut(const Path: String);
var
  Shell, Link: Variant;
begin
  if not FileExists(Path) then
    Exit;
  try
    Shell := CreateOleObject('WScript.Shell');
    Link := Shell.CreateShortcut(Path);
    if CompareText(Link.TargetPath, ExpandConstant('{app}\{#AppExe}')) = 0 then
    begin
      Log('删除改名前的快捷方式：' + Path);
      DeleteFile(Path);
    end;
  except
    Log('读不了快捷方式 ' + Path + '：' + GetExceptionMessage());
  end;
end;

// Windows 把程序名缓存在 MuiCache 里（"打开方式"列表显示的名字），改名后不清掉会一直显示旧名字
procedure ForgetCachedAppName();
var
  Exe: String;
begin
  Exe := ExpandConstant('{app}\{#AppExe}');
  RegDeleteValue(HKCU, 'Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\MuiCache',
                 Exe + '.FriendlyAppName');
  RegDeleteValue(HKCU, 'Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\MuiCache',
                 Exe + '.ApplicationCompany');
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    RegisterAssociations();  // 每次安装都写一遍：覆盖安装时安装目录可能变了
    ApplyAutostartChoice();
    RemoveOldShortcut(ExpandConstant('{autoprograms}\{#OldAppName}.lnk'));
    RemoveOldShortcut(ExpandConstant('{autodesktop}\{#OldAppName}.lnk'));
    ForgetCachedAppName();
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  case CurUninstallStep of
    usAppMutexCheck:
      // 用户已经确认要卸载、还没开始删文件：播放器常驻在托盘里，不先退出的话 exe 和 DLL 删不掉
      while not QuitRunningPlayer() do
        if SuppressibleMsgBox('{#AppName} 还在运行，没法卸载。' + #13#10 +
                              '请在任务栏右下角的托盘图标上点右键 →「退出」，再点「重试」。',
                              mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then
          Abort;  // 这一步里抛出的异常会终止卸载，什么都还没删
    usUninstall:
      begin
        RemoveAutostartIfHere();
        UnregisterAssociations();
      end;
    usPostUninstall:
      AskToDeleteUserData();
  end;
end;
