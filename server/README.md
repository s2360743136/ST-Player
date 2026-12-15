# ST-Player 钥匙服务

账号（邮箱验证码注册、找回密码）、加密文件的"服务端那一半钥匙"、分享。
一个文件 `st_player_server.py`，只用 Python 标准库（3.10 及以上），部署时不用装依赖。

- [它管什么、不管什么](#它管什么不管什么) · [接口](#接口) · [配置](#配置) · [自己部署](#自己部署) ·
  [更新与回滚](#更新与回滚) · [备份与恢复](#备份与恢复) · [日常维护](#日常维护) · [存了哪些数据](#存了哪些数据) ·
  [本机开发测试](#本机开发测试) · [许可](#许可) · [改接口、改表结构的规矩](#改接口改表结构的规矩)
- 安全设计、怎么报告漏洞：仓库根目录的 `SECURITY.md`

## 它管什么、不管什么

- 文件在用户电脑上加密，服务器从来拿不到文件内容，也拿不到用户密钥、分享密钥：**单靠服务器解不开任何文件**。
- 服务器存的：账号（密码是 scrypt 哈希）、用户密钥的校验值、每个文件和分享的"盐"、包好的文件钥匙
  （没有用户密钥或分享密钥解不开）、加密过的文件名、提取码的哈希、打开记录。
- 服务端密钥 = HMAC(主密钥, 文件编号 + 盐)，用的时候现算，数据库里没有。
  打开文件必须联网要它：服务器借此检查权限、分享有效期、是否作废，并记下打开次数。
  **作废**就是删掉盐，服务端密钥再也算不出来。
- 客户端怎么用这些（密钥派生、文件格式）见 `src/crypto/vault_keys.h`、`src/crypto/stpenc.h`。

> **主密钥 `/etc/st-player/master.key` 丢了，所有加密文件都再也打不开。** 部署后马上另外备份一份（离线保存，别和数据库备份放一起）。
> 数据库备份没有主密钥是没用的，反过来也一样：两样都要有。

## 接口

`/api/v1` 下，JSON 进出；要登录的带 `Authorization: Bearer <令牌>`。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/health` | 健康检查；`mail` 表示发信配置好了没有 |
| POST | `/auth/code` | 发邮箱验证码 `{email, purpose: register / reset}`：同一邮箱 60 秒一封、一天 10 封，同一 IP 一小时 10 封，全站一天 200 封 |
| POST | `/auth/register` | `{email, code, password, device}` → `{token, user}` |
| POST | `/auth/login` | `{email, password, device}`；15 分钟内错 10 次锁 15 分钟 |
| POST | `/auth/reset` | 找回密码 `{email, code, password, device}`；别的设备上的登录全部作废 |
| POST | `/auth/logout` | 作废当前令牌 |
| GET | `/me` | 账号信息（含 `key_check`） |
| PUT | `/me/key-check` | 登记用户密钥的校验值，只能设一次 |
| POST | `/files` | 登记新文件 `{name_enc, size}` → `{file_id, server_secret}` |
| GET | `/files` | 我的文件：打开次数、分享数、是否作废 |
| PUT | `/files/{id}/wrapped-key` | 存一份包好的文件钥匙（分享时不用带着文件） |
| POST | `/files/{id}/open` | 要服务端密钥；`{purpose: "share"}` 表示为了分享取钥匙，不计打开次数 |
| DELETE | `/files/{id}` | 作废文件（分享一起失效） |
| POST | `/files/{id}/shares` | 新建分享 `{days: 1 / 7 / 30 / 0（永久）}` → 编号、提取码、服务端分享密钥、链接 |
| GET | `/files/{id}/shares` | 分享记录和领取的人 |
| PUT | `/shares/{id}/key` | 存用分享密钥包好的文件钥匙和文件名 |
| DELETE | `/shares/{id}` | 取消分享 |
| POST | `/shares/{id}/accept` | 用提取码领取 `{code}`；错 10 次锁 30 分钟 |
| POST | `/shares/{id}/open` | 领取过的人要服务端分享密钥（过期、取消、文件作废后返回 410） |
| GET | `/shares/received` | 分享给我的 |
| GET | `/sync/{sources / lives / history}` | 跟着账号走的数据（视频源列表、直播源列表、观看记录；不认识的种类回 404，客户端据此跳过）→ `{rev, data, updated_at}`；从没写过时 `rev` 为 0、`data` 为 null |
| PUT | `/sync/{sources / lives / history}` | 写一份 `{base_rev, data}` → `{rev}`；`base_rev` 和服务器上的版本对不上（别的电脑先写了）返回 409 `sync_conflict`，客户端拉下来合并后再写。`data` 是客户端压缩、用用户密钥加密好的，最大 40 KB |
| GET | `/s/{id}`（不在 /api/v1 下） | 分享链接在浏览器里打开时的说明页 |
| GET | `/`、`/download`（不在 /api/v1 下） | 客户端分平台下载中心页：自动读取更新目录中的清单，分卡片展示 Windows / macOS / Android 最新版、更新说明、SHA-256 与一键下载链接 |
| GET | `/update/{文件名}`（不在 /api/v1 下） | 播放器自动更新与安装包下载：签过名的清单（`latest.json`、`macos-latest.json`、`android-latest.json`）与安装包（`.exe`、`.dmg`、`.apk`），原样提供下载 |

出错时返回 `{error, message}`：`error` 给程序判断，`message` 是给用户看的中文。

## 配置

都从环境变量读。部署时写在 `/etc/st-player/st-player.env`（只有 root 能读，systemd 读出来交给服务；样例
`deploy/st-player.env.example`），改完 `systemctl restart st-player`。更新程序不会覆盖它。

| 变量 | 必填 | 说明 |
|---|---|---|
| `ST_PLAYER_PUBLIC_URL` | 是 | 客户端访问本服务的地址，如 `https://player.example.com`。分享链接以它开头；客户端编译时的 `MP_VAULT_SERVER_URL` 也填它 |
| `ST_PLAYER_MAIL_FROM` | 放了 Resend 密钥时必填 | 验证码邮件的发件人，如 `ST-Player <no-reply@mail.example.com>`，域名要在 Resend 里验证过 |
| `ST_PLAYER_IP_HEADER` | 否 | 从哪个请求头取用户的真实 IP（限流和记录用），默认 `X-Forwarded-For`；前面有 Cloudflare 时用 `CF-Connecting-IP`（另配了不经 Cloudflare 的直连地址时，那个站点要让反向代理把真实 IP 填进这个头，见 `deploy/Caddyfile.snippet` 写法三） |
| `ST_PLAYER_SOURCE_URL` | 改过代码再对外部署时必填 | 你部署的这份源码的地址，健康检查和分享说明页上会给出来（AGPL 第 13 条，见下面「许可」） |
| `ST_PLAYER_UPDATE_DIR` | 否 | 自动更新文件放在哪，默认 `/var/lib/st-player/update`（`install.sh` 会建好） |
| `ST_PLAYER_HOST`、`ST_PLAYER_PORT` | 否 | 监听地址，默认 `127.0.0.1:8600`：只听本机，HTTPS 由反向代理提供 |
| `ST_PLAYER_DB` | 否 | 数据库路径，默认 `/var/lib/st-player/st-player.db`（服务文件里已经写好） |

密钥不放在环境变量里：主密钥 `/etc/st-player/master.key`（32 字节随机数，第一次部署时生成）、
Resend 密钥 `/etc/st-player/resend.key`（空文件表示不发信），由 systemd 的 `LoadCredential` 交给进程。
本机调试时也可以用 `ST_PLAYER_MASTER_KEY_FILE`、`ST_PLAYER_RESEND_KEY_FILE` 直接指定文件。

## 自己部署

需要：一台带 systemd 和 Python 3.10+ 的 Linux（Debian、Ubuntu 都行）、一个域名、一个反向代理（下面用 Caddy）、
发验证码用的 [Resend](https://resend.com) 账号（免费额度够个人用）。

1. **反向代理**：把 `deploy/Caddyfile.snippet` 里的站点改成自己的域名，加进 Caddy 的配置后重载。
   里面有三种写法：服务器直接对外（443，自动申请证书）；前面有 Cloudflare、服务器只放行别的端口（如 8443）；
   前面有 Cloudflare 时再加一个国内能直连的地址（可选，见下面「国内直连地址」）。
2. **装服务**（在仓库根目录，`SERVER` 换成你 ssh 登录服务器用的写法）：

   ```bash
   SERVER=root@你的服务器
   ssh $SERVER 'rm -rf /tmp/st-player-deploy && mkdir -p /tmp/st-player-deploy'
   scp -r server/st_player_server.py server/deploy $SERVER:/tmp/st-player-deploy/
   ssh $SERVER "ST_PLAYER_PUBLIC_URL=https://player.example.com ST_PLAYER_MAIL_FROM='ST-Player <no-reply@mail.example.com>' bash /tmp/st-player-deploy/deploy/install.sh"
   ```

   `deploy/install.sh` 做的事：建专用系统用户 `stplayer`；程序装到 `/opt/st-player`；数据库在 `/var/lib/st-player`；
   第一次运行时写好配置文件、生成主密钥；装 systemd 服务（`deploy/st-player.service`：只能写自己的数据目录、
   不能提权）；装定时任务（每天 03:17 在线备份数据库到 `/var/backups/st-player`，留 14 份，再清理过期数据）；最后做健康检查。
   前面有 Cloudflare 时，第一次运行再加上 `ST_PLAYER_IP_HEADER=CF-Connecting-IP`。
3. **发信**：在 Resend 里验证发信域名、建一个 API Key，写到服务器上（Key 只放在这个文件里，不要进仓库、不要写进配置文件）：

   ```bash
   ssh $SERVER "umask 077 && printf '%s' 're_你的Key' > /etc/st-player/resend.key && systemctl restart st-player"
   ```

   `https://你的域名/api/v1/health` 返回 `"mail": true` 就好了。
4. **备份主密钥**（只需一次）：`ssh $SERVER 'base64 /etc/st-player/master.key'`，把输出存到离线的地方（密码管理器、U 盘）。
5. **客户端连你的服务器**：编译桌面端时传入 `-DMP_VAULT_SERVER_URL=https://player.example.com`（配了直连地址再加 `-DMP_VAULT_DIRECT_URL=https://dl.example.com:8443`，没有则留空）；
   安卓版在 `android/gradle.properties` 中设置 `stPlayerServerUrl` / `stPlayerDirectServerUrl`（或通过环境变量 `ST_PLAYER_SERVER` / `ST_PLAYER_DIRECT_SERVER` 注入）。
   开发调试桌面端时也可以运行前设环境变量 `ST_PLAYER_SERVER`、`ST_PLAYER_DIRECT_SERVER`。

加固建议：前面有 Cloudflare 时，源站端口用防火墙只放行 [Cloudflare 的 IP 段](https://www.cloudflare.com/ips/)，
源站地址不要写进公开的地方，否则别人可以绕过 Cloudflare、伪造来源 IP 绕开限流。
自己服务器的地址、登录方式这类私密信息记在 `server/README.private.md`（`.gitignore` 忽略了 `*.private.md`，不会被提交）。

### 国内直连地址（可选）

Cloudflare 免费版在国内没有节点：经它请求一次接口要一秒多，下载安装包只有 0.5 MB/s 左右；直连源站一次请求几十毫秒、
下载 6 MB/s。所以可以再给源站配一个**不经 Cloudflare** 的域名（DNS 直接指向源站、证书要正式的，不能用 `tls internal`），
只转发 `/api/v1/*`（账号、同步）和 `/update/*`（自动更新）。写法见 `deploy/Caddyfile.snippet` 的写法三，要点：

- `/api/v1/*` 的转发要用 `header_up CF-Connecting-IP {remote_host}` 把真实来源 IP 填进去、盖掉客户端自己带的：
  服务按这个头限流（`ST_PLAYER_IP_HEADER=CF-Connecting-IP`），不填的话所有直连用户都算成 127.0.0.1，填了才防得住伪造。
  注意 Cloudflare 那条路上不能自己带这个头（Cloudflare 会直接回 403、错误码 1000）。
- 请求体同样限 1 MB。分享链接（`/s/…`）不从这里出去，仍以 `ST_PLAYER_PUBLIC_URL` 开头。
- 客户端（电脑版 `MP_VAULT_DIRECT_URL`、安卓版 `DIRECT_SERVER_URL`）先试直连地址：没收到钥匙服务器自己的回应
  （连不上、超时、证书过期、被拦成网页）就退回主地址，并记住这次运行里哪条路通，10 分钟后再试直连。
  证书过期、换了 IP 时只是变慢，不会用不了。
- 验证：`curl https://直连地址/api/v1/sync/history` 应该回 401 和 `{"error": "login_required", …}`（说明到了本服务），
  服务日志里记的是你自己的公网 IP。

## 更新与回滚

更新：重新传一遍文件、跑 `install.sh`（不用再给配置）。它只换程序、服务文件和定时任务，配置、密钥、数据库都不动；
重启服务的那一下正在进行的请求会失败，客户端重试即可。

```bash
ssh $SERVER 'rm -rf /tmp/st-player-deploy && mkdir -p /tmp/st-player-deploy'
scp -r server/st_player_server.py server/deploy $SERVER:/tmp/st-player-deploy/
ssh $SERVER 'bash /tmp/st-player-deploy/deploy/install.sh && rm -rf /tmp/st-player-deploy'
```

回滚：从 git 里取出旧版本的 `server/`，同样部署一遍。数据库结构有版本号：新版程序升级过表结构以后，
旧版程序会拒绝启动（提示数据库比程序新），这时要么留在新版，要么连同升级前的数据库备份一起恢复。

## 发布播放器更新（Windows / macOS / Android）

桌面端与移动端分别查询独立渠道的签名清单，均使用同一把发布者私钥（ECDSA P-256，公钥分别编译在 `apps/player/updater.cpp` 与 `android/.../UpdateManifest.kt` 中；首次使用可运行 `./scripts/publish-update.ps1 -NewKey` 生成并替换为自己的密钥对）：

| 平台 | 清单文件 | 安装包文件名格式 | MIME 类型 |
|---|---|---|---|
| Windows (x64) | `/update/latest.json` | `ST-Player-<版本>-setup.exe` | `application/octet-stream` |
| macOS (Apple Silicon) | `/update/macos-latest.json` | `ST-Player-<版本>-macos-arm64.dmg` | `application/x-apple-diskimage` |
| Android | `/update/android-latest.json` | `ST-Player-android-<版本>.apk` | `application/vnd.android.package-archive` |

服务器根路径 `/` 与 `/download` 会自动读取以上三个清单，生成分平台网页下载中心，展示各平台版本号、文件大小、更新日志、SHA-256 与一键下载链接。

**直连下载（可选）**：配了直连域名时，发布时用 `-Mirror https://dl.example.com:8443` 写入清单的 `mirrors`；客户端优先从直连下载安装包，失败自动回退主地址，全程强制校验签名与 SHA-256。

发布新版本步骤：

```powershell
$env:ST_PLAYER_UPDATE_SERVER = "your-server-ssh-alias"
$env:ST_PLAYER_PUBLIC_URL    = "https://player.example.com"

# 1. Windows 版（改 CMakeLists.txt 版本号 → 打包 → 发布）
./scripts/build.ps1 -Installer
./scripts/publish-update.ps1 -Notes "本次更新说明"

# 2. macOS 版（打包零依赖自包含 .dmg → 发布）
$env:ST_PLAYER_MAC_HOST = "user@mac-host"
./scripts/deploy-mac.ps1 -Clean -PackageDmg
./scripts/publish-update.ps1 -MacOS -Notes "本次更新说明"

# 3. Android 版（改 android/app/build.gradle.kts 版本 → 打包 → 发布）
# cd android && ./gradlew assembleRelease
./scripts/publish-update.ps1 -Android -Notes "本次更新说明"
```

加 `-DryRun` 仅本地生成清单并自验签名，不上传。每个渠道自动保留最近 3 个历史安装包便于回退。

私钥默认位于 `%USERPROFILE%\.st-player\update-signing.pem`，**务必单独离线备份且绝不提交进仓库**：丢失后已安装的旧版客户端将无法验证后续更新，只能更换密钥对并让用户手动重装一次。

## 备份与恢复

- 定时任务每天在线备份数据库（`backup` 命令用 SQLite 的备份接口，服务照常运行，拷出来的是一致的快照）。
  要异地保存的话，把 `/var/backups/st-player` 同步到别处。
- 主密钥只在部署时生成一次，要自己离线备份；数据库备份和主密钥缺一样都打不开文件。

恢复到一台新服务器：先按「自己部署」装好（会生成一把新的主密钥），然后换回原来的主密钥和数据库：

```bash
ssh $SERVER 'systemctl stop st-player'
ssh $SERVER "umask 077 && echo '备份的主密钥（base64 那一行）' | base64 -d > /etc/st-player/master.key"
scp st-player-备份时间.db $SERVER:/var/lib/st-player/st-player.db
ssh $SERVER 'chown stplayer:stplayer /var/lib/st-player/st-player.db && chmod 600 /var/lib/st-player/st-player.db && systemctl start st-player'
```

## 日常维护

```bash
curl -s https://你的域名/api/v1/health                            # 健康检查（可以接到监控里）
ssh $SERVER 'systemctl status st-player --no-pager'
ssh $SERVER 'journalctl -u st-player -n 100 --no-pager'             # 日志：请求、发信失败的原因
ssh $SERVER 'runuser -u stplayer -- env ST_PLAYER_DB=/var/lib/st-player/st-player.db python3 /opt/st-player/st_player_server.py users'
```

- 账号管理：把上面的 `users` 换成 `disable-user 邮箱`、`enable-user 邮箱`。管理命令以服务的用户身份运行
  （`runuser -u stplayer`），免得 root 建出服务读不了的数据库文件。
- 清理：定时任务每天跑 `prune`，删掉半年没用的登录、过期的验证码、一天前的发信记录、一年前的操作记录。
- 资源上限：同时处理的连接最多 64 个、同时算密码哈希的最多 4 个（一次要 16 MB），多出来的排队，
  排太久的断开连接或回「服务器正忙」（客户端会重试）。服务文件里另设了 `MemoryMax=256M`（不用交换区）、`TasksMax=256`：
  万一失控只杀这一个服务、3 秒后自动拉起来，不连累同机的其他服务。平时只用几十 MB；本机压测 300 个并发登录
  内存峰值约 110 MB（不限并发时超过 1 GB）。日志里出现「同时在处理的连接满了」说明正在被人刷。

## 存了哪些数据

| 数据 | 内容 | 留多久 |
|---|---|---|
| 账号 | 邮箱、scrypt 密码哈希、密钥校验值 | 一直留（可以停用） |
| 登录 | 令牌的 SHA-256、设备名（电脑名） | 半年没用就清掉 |
| 文件、分享 | 文件编号、盐、包好的钥匙、加密的文件名、大小、打开次数；分享的有效期、提取码哈希、领取的人 | 一直留（作废、取消后盐被删，再也解不开） |
| 验证码、发信记录 | 邮箱、验证码哈希、发信时间和来源 IP | 验证码 10 分钟，发信记录一天 |
| 同步数据 | 视频源列表、观看记录：用户密钥加密过的密文、版本号、写入时间 | 一直留（每个账号每种一份，新的覆盖旧的） |
| 操作记录 | 谁、什么时候、从哪个 IP 注册、登录、打开、分享、作废了什么 | 一年 |
| 服务日志（journald） | 每个请求的来源 IP 和路径 | 按系统的 journald 设置 |

服务器上没有文件内容、文件名原文、用户密钥、分享密钥，也看不到同步的视频源地址和观看记录。

## 本机开发测试

```bash
cd server
python -m unittest test_st_player_server   # 起真实的 HTTP 服务、临时数据库、假发信，时间可以拨快
```

让客户端连本机起的服务：运行前设环境变量 `ST_PLAYER_SERVER=http://127.0.0.1:端口`
（播放器只运行一份：已经开着的话新启动的会把文件交给它，要么先退出托盘里的那一份，要么带 `--auto-exit` 启动）。
本机起服务要给主密钥（`ST_PLAYER_MASTER_KEY_FILE` 指向一个 32 字节以上的文件）和 `ST_PLAYER_PUBLIC_URL`；
不想真发邮件时，像测试里那样换一个把验证码写到文件里的假发信。

## 许可

和整个项目一样按 GNU AGPL-3.0 发布（仓库根目录的 `LICENSE`）。和 GPL 不同的是第 13 条：
**改过本服务的代码、再让别人通过网络使用它**（哪怕不分发程序本身），就必须让这些用户能拿到你改过的那份源码——
部署时把 `ST_PLAYER_SOURCE_URL` 设成那份源码的地址即可。照原样部署、没改代码的，用原仓库的地址或者留空都行。

## 改接口、改表结构的规矩

- 接口只加不改：可以加新接口、给返回加新字段；改了含义、删字段会让装着旧版客户端的人用不了，必须改的话开 `/api/v2`，旧的留着。
- 改表结构：`SCHEMA_VERSION` 加一，在 `MIGRATIONS` 里写从上一版升级的 SQL，`SCHEMA` 里同步成最新的完整结构，
  测试里加一条"旧库能升上来"的用例。
- 改密钥派生、文件格式（客户端 `src/crypto/`）：以前加密的文件必须照样能打开。`.stpenc` 文件头里有格式版本号，
  新格式升版本号，旧版本继续认。
