#!/usr/bin/env python3
"""ST-Player 钥匙服务：账号（邮箱验证）、加密文件的"服务端那一半钥匙"、分享。

设计（详见 server/README.md）：
- 文件在用户电脑上加密，服务器从不接触文件内容，单靠服务器也解不开任何文件。
- 每个文件的钥匙由两样东西合起来算出（HKDF）：用户自己的密钥（只在用户电脑上，设置时显示一次）
  + 服务器给的"服务端密钥"。服务端密钥 = HMAC(主密钥, 文件 ID + 随机盐)，数据库里只存盐、不存密钥本身；
  主密钥放在 /etc/st-player/master.key，由 systemd 交给本进程。
- 打开文件必须联网向服务器要服务端密钥：服务器借此检查权限、有效期、是否作废，并记下谁在什么时候打开。
  作废文件 = 删掉它的盐，服务端密钥再也算不出来，谁都打不开了（包括主人自己）。
- 分享（类似网盘的分享链接）：分享人在本机用一把"分享密钥"（只在链接里，从不发给服务器）把文件钥匙
  重新包一层交给服务器保存；对方凭链接 + 提取码 + 自己的账号领取，打开时同样要联网要服务端密钥，
  过期或取消后就要不到了。

只用 Python 标准库，部署时不用装依赖。运行：
  st_player_server.py serve            启动 HTTP 服务（默认 127.0.0.1:8600，前面由 Caddy 提供 HTTPS）
  st_player_server.py users            列出账号
  st_player_server.py disable-user 邮箱 / enable-user 邮箱
  st_player_server.py backup           在线备份数据库（定时任务用）
  st_player_server.py prune            清理过期数据：失效的登录、过期的验证码、一年前的操作记录（定时任务用）
配置都从环境变量读（部署时写在 /etc/st-player/st-player.env），见 server/README.md 的「配置」。
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import html
import json
import logging
import os
import re
import secrets
import shutil
import sqlite3
import string
import sys
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Callable

log = logging.getLogger("st-player")

API_VERSION = 1
MAX_BODY = 64 * 1024                 # 请求体最大 64 KB：接口里没有大字段，防止被灌大包
CODE_TTL = 10 * 60                   # 邮箱验证码 10 分钟有效
CODE_MAX_ATTEMPTS = 5                # 一个验证码最多试 5 次，之后作废，要重新发
CODE_RESEND_INTERVAL = 60            # 同一邮箱 60 秒内只发一封
CODE_DAILY_LIMIT = 10                # 同一邮箱一天最多 10 封
CODE_IP_HOURLY_LIMIT = 10            # 同一 IP 一小时最多发 10 封（换着邮箱刷也不行）
CODE_GLOBAL_DAILY_LIMIT = 200        # 全站一天最多 200 封：护住 Resend 的额度和发信域名的信誉，IP 伪造了也跑不掉
LOGIN_FAIL_WINDOW = 15 * 60          # 15 分钟内同一账号密码错 10 次就先锁 15 分钟
LOGIN_FAIL_LIMIT = 10
SHARE_CODE_FAIL_LIMIT = 10           # 提取码错 10 次，这个分享锁 30 分钟（4 位提取码只有 30 万种可能）
SHARE_LOCK_SECONDS = 30 * 60
SESSION_IDLE_TTL = 180 * 24 * 3600   # 登录状态半年不用就失效
AUDIT_RETENTION = 365 * 24 * 3600    # 操作记录（谁、什么时候、从哪个 IP 打开或分享了什么）只留一年，prune 时删掉更早的
# 跟着账号走的数据：视频源列表、直播源列表、观看记录（客户端用用户密钥加密，服务器看不懂）。
# 不认识的种类回 404 not_found：老服务器没有 lives 时，新客户端靠它知道要跳过直播源、先只存本机
SYNC_KINDS = ("sources", "lives", "history")
SYNC_MAX_BYTES = 40 * 1024           # 每份最多 40 KB（加密前已压缩；base64 后还要装进 64 KB 的请求体）
SHARE_DAYS_ALLOWED = {0, 1, 7, 30}   # 有效期：永久、1 天、7 天、30 天（和网盘一样）
PASSWORD_MIN = 8
SCRYPT_N, SCRYPT_R, SCRYPT_P = 2**14, 8, 1  # 一次约 50ms、16MB 内存：在线猜密码很慢，服务器也扛得住
# 同时最多 4 个请求在算密码哈希，其余排队：一次要 16 MB，不限的话几百个登录同时打进来内存会冲到几 GB
# （本机压测改之前的版本：300 个并发登录，内存峰值 1 GB）
SCRYPT_CONCURRENCY = 4
SCRYPT_WAIT = 10                     # 排队算哈希最多等 10 秒，还轮不到就回 503「服务器正忙」
# 同时处理的连接最多 64 个（一个连接一个线程），再来的排队：标准库的 ThreadingHTTPServer 不设上限，
# 被人猛刷时线程和内存跟着连接数一直涨
MAX_WORKERS = 64
WORKER_WAIT = 5                      # 排队最多等 5 秒，还轮不到就断开这个连接（客户端会重试）；正常一个请求几十毫秒
CLIENT_GONE = (BrokenPipeError, ConnectionResetError, ConnectionAbortedError)  # 客户端在回复之前就断开了
# 提取码字母表：去掉容易看错的 0/o、1/l/i
SHARE_CODE_ALPHABET = "abcdefghjkmnpqrstuvwxyz23456789"
EMAIL_RE = re.compile(r"^[^@\s]{1,64}@[^@\s]{1,190}\.[^@\s]{2,63}$")


# ---------------------------------------------------------------------------
# 配置
# ---------------------------------------------------------------------------


@dataclass
class Config:
    db_path: str
    master_key: bytes
    resend_key: str | None          # 没配置时不能发邮件（注册、找回密码会提示"服务器还没配置发信"）
    mail_from: str                  # 验证码邮件的发件人，如 "ST-Player <no-reply@mail.example.com>"
    public_url: str                 # 客户端访问本服务的地址，分享链接以它开头，如 https://player.example.com
    host: str = "127.0.0.1"
    port: int = 8600
    # 从哪个请求头取用户的真实 IP（只用来限流和记录）。服务只听本机、前面是反向代理，所以请求头可信：
    # 直接对外的 Caddy / Nginx 用 X-Forwarded-For；前面还有 Cloudflare 时用 CF-Connecting-IP
    # （这时 X-Forwarded-For 里是 Cloudflare 节点的地址）
    ip_header: str = "X-Forwarded-For"
    # 本服务源码的地址。本项目按 AGPL-3.0 发布，第 13 条要求：改过的版本通过网络给别人用时，要让用户能拿到对应的源码。
    # 设了就在健康检查和分享说明页上给出来；没改过代码、照原样部署的可以留空
    source_url: str = ""
    # 播放器自动更新用的文件（latest.json 和安装包），由发布者的 scripts/publish-update.ps1 上传，
    # 本服务只原样提供下载（GET /update/{文件名}）。清单是发布者用自己的私钥签过名的，服务器上没有私钥
    update_dir: str = "/var/lib/st-player/update"


def read_secret_file(name: str, env_var: str) -> bytes | None:
    """按优先级找密钥文件：环境变量指定的路径 > systemd 的凭据目录（LoadCredential）。找不到返回 None"""
    path = os.environ.get(env_var)
    if not path and os.environ.get("CREDENTIALS_DIRECTORY"):
        path = os.path.join(os.environ["CREDENTIALS_DIRECTORY"], name)
    if not path or not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return f.read()


def load_config() -> Config:
    master = read_secret_file("master.key", "ST_PLAYER_MASTER_KEY_FILE")
    if master is None or len(master) < 32:
        raise SystemExit("缺少主密钥 master.key（至少 32 字节），见 server/README.md 的部署步骤")
    resend = read_secret_file("resend.key", "ST_PLAYER_RESEND_KEY_FILE")
    resend_key = (resend.decode("utf-8").strip() if resend else "") or None
    # 地址、发件人没有默认值：每个部署都不一样，填错了分享链接、验证码邮件就是坏的，宁可启动时就报出来
    public_url = os.environ.get("ST_PLAYER_PUBLIC_URL", "").strip().rstrip("/")
    if not public_url.startswith(("https://", "http://")):
        raise SystemExit("缺少 ST_PLAYER_PUBLIC_URL（客户端访问本服务的地址，如 https://player.example.com）："
                         "在 /etc/st-player/st-player.env 里设置，见 server/README.md 的「配置」")
    mail_from = os.environ.get("ST_PLAYER_MAIL_FROM", "").strip()
    if resend_key and not mail_from:
        raise SystemExit("配置了 Resend 密钥，但缺少 ST_PLAYER_MAIL_FROM（发件人，如 ST-Player <no-reply@mail.example.com>）")
    return Config(
        db_path=os.environ.get("ST_PLAYER_DB", "/var/lib/st-player/st-player.db"),
        master_key=master,
        resend_key=resend_key,
        mail_from=mail_from,
        public_url=public_url,
        host=os.environ.get("ST_PLAYER_HOST", "127.0.0.1"),
        port=int(os.environ.get("ST_PLAYER_PORT", "8600")),
        ip_header=os.environ.get("ST_PLAYER_IP_HEADER", "X-Forwarded-For").strip() or "X-Forwarded-For",
        source_url=os.environ.get("ST_PLAYER_SOURCE_URL", "").strip(),
        update_dir=os.environ.get("ST_PLAYER_UPDATE_DIR", "").strip() or "/var/lib/st-player/update",
    )


# ---------------------------------------------------------------------------
# 数据库
# ---------------------------------------------------------------------------

SCHEMA = """
CREATE TABLE IF NOT EXISTS users (
    id          INTEGER PRIMARY KEY,
    email       TEXT NOT NULL UNIQUE,
    pw_hash     TEXT NOT NULL,
    key_check   TEXT,                 -- 用户密钥的校验值（HMAC），换电脑输入密钥时用来核对有没有输错
    disabled    INTEGER NOT NULL DEFAULT 0,
    created_at  INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS sessions (
    token_hash  TEXT PRIMARY KEY,     -- 只存令牌的 SHA-256，数据库泄露也冒充不了用户
    user_id     INTEGER NOT NULL REFERENCES users(id),
    device      TEXT NOT NULL,
    created_at  INTEGER NOT NULL,
    last_used   INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS email_codes (
    email       TEXT NOT NULL,
    purpose     TEXT NOT NULL,        -- register / reset
    code_hash   TEXT NOT NULL,
    created_at  INTEGER NOT NULL,
    expires_at  INTEGER NOT NULL,
    attempts    INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (email, purpose)
);
CREATE TABLE IF NOT EXISTS email_sends (   -- 发信记录：按邮箱、IP、全站限制发信频率
    email       TEXT NOT NULL,
    ip          TEXT NOT NULL,
    sent_at     INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS login_failures (
    email       TEXT NOT NULL,
    failed_at   INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS files (
    id          TEXT PRIMARY KEY,
    owner_id    INTEGER NOT NULL REFERENCES users(id),
    salt        BLOB,                 -- NULL = 已作废：服务端密钥再也算不出来
    name_enc    BLOB,                 -- 文件名，用户密钥加密过，服务器看不懂（"我的加密文件"列表要显示）
    size        INTEGER NOT NULL DEFAULT 0,
    wrapped_key BLOB,                 -- 文件钥匙，用"用户密钥 + 服务端密钥"包过；文件头里也有一份，这份让换了文件也能分享
    created_at  INTEGER NOT NULL,
    revoked_at  INTEGER,
    open_count  INTEGER NOT NULL DEFAULT 0,
    last_open   INTEGER
);
CREATE TABLE IF NOT EXISTS shares (
    id          TEXT PRIMARY KEY,
    file_id     TEXT NOT NULL REFERENCES files(id),
    owner_id    INTEGER NOT NULL REFERENCES users(id),
    salt        BLOB,                 -- NULL = 已取消
    code_hash   TEXT NOT NULL,        -- 提取码
    wrapped_key BLOB,                 -- 文件钥匙，用"分享密钥 + 服务端分享密钥"包过；分享密钥只在链接里
    name_enc    BLOB,                 -- 文件名，用分享密钥加密，领取的人能看到是什么文件
    created_at  INTEGER NOT NULL,
    expires_at  INTEGER,              -- NULL = 永久
    cancelled_at INTEGER,
    failed_codes INTEGER NOT NULL DEFAULT 0,
    locked_until INTEGER
);
CREATE TABLE IF NOT EXISTS share_members (
    share_id    TEXT NOT NULL REFERENCES shares(id),
    user_id     INTEGER NOT NULL REFERENCES users(id),
    accepted_at INTEGER NOT NULL,
    open_count  INTEGER NOT NULL DEFAULT 0,
    last_open   INTEGER,
    PRIMARY KEY (share_id, user_id)
);
CREATE TABLE IF NOT EXISTS audit (
    id          INTEGER PRIMARY KEY,
    at          INTEGER NOT NULL,
    user_id     INTEGER,
    action      TEXT NOT NULL,
    target      TEXT,
    ip          TEXT
);
CREATE TABLE IF NOT EXISTS sync_blobs (     -- 跟着账号走的数据，每个账号每种一份。内容是客户端加密好的，服务器只管存
    user_id     INTEGER NOT NULL REFERENCES users(id),
    kind        TEXT NOT NULL,        -- sources / history（见 SYNC_KINDS）
    rev         INTEGER NOT NULL,     -- 版本号，每次写入加一：两台电脑同时改时，后到的那台要先拉下来合并再写
    data        BLOB NOT NULL,
    updated_at  INTEGER NOT NULL,
    PRIMARY KEY (user_id, kind)
);
CREATE INDEX IF NOT EXISTS files_owner ON files(owner_id);
CREATE INDEX IF NOT EXISTS shares_file ON shares(file_id);
CREATE INDEX IF NOT EXISTS email_sends_email ON email_sends(email, sent_at);
CREATE INDEX IF NOT EXISTS email_sends_ip ON email_sends(ip, sent_at);
CREATE INDEX IF NOT EXISTS login_failures_email ON login_failures(email, failed_at);
"""


def connect(db_path: str) -> sqlite3.Connection:
    conn = sqlite3.connect(db_path, timeout=10, isolation_level=None)  # 手动 BEGIN/COMMIT
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON")
    return conn


# 数据库结构的版本，记在 SQLite 的 user_version 里。以后改表结构：版本号加一，在 MIGRATIONS 里写从上一版升级的 SQL
# （加列用 ALTER TABLE；新表、新索引直接写进 SCHEMA，它们都是 IF NOT EXISTS），SCHEMA 本身始终是最新的完整结构。
# 程序发现数据库比自己新（回滚到旧版程序时）就拒绝启动，免得旧程序把新结构的数据写坏
SCHEMA_VERSION = 1
MIGRATIONS: dict[int, str] = {}


def init_db(db_path: str) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(db_path)), exist_ok=True)
    conn = connect(db_path)
    try:
        conn.execute("PRAGMA journal_mode = WAL")  # 读写并发：查询不会被写入挡住
        version = conn.execute("PRAGMA user_version").fetchone()[0]
        if version > SCHEMA_VERSION:
            raise SystemExit(f"数据库是新版本的服务程序建的（结构版本 {version}，这个程序只认到 {SCHEMA_VERSION}），"
                             "请部署新版程序，或者恢复和这个程序配套的数据库备份")
        fresh = conn.execute("SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = 'users'").fetchone()[0] == 0
        if not fresh:
            # 加版本号之前建的库就是第 1 版
            for target in range(max(version, 1) + 1, SCHEMA_VERSION + 1):
                conn.executescript(MIGRATIONS[target])
        conn.executescript(SCHEMA)
        conn.execute(f"PRAGMA user_version = {SCHEMA_VERSION}")
    finally:
        conn.close()


# ---------------------------------------------------------------------------
# 小工具
# ---------------------------------------------------------------------------


def now() -> int:
    return int(time.time())


def b64e(data: bytes | None) -> str | None:
    return None if data is None else base64.b64encode(data).decode("ascii")


def b64d(text: Any, field: str, max_len: int = 4096) -> bytes:
    if not isinstance(text, str) or len(text) > max_len * 2:
        raise ApiError(400, "bad_request", f"{field} 格式不对")
    try:
        return base64.b64decode(text, validate=True)
    except ValueError as exc:
        raise ApiError(400, "bad_request", f"{field} 不是有效的 base64") from exc


def sha256_hex(*parts: str) -> str:
    return hashlib.sha256("\x1f".join(parts).encode("utf-8")).hexdigest()


def new_id(nbytes: int = 16) -> str:
    return secrets.token_urlsafe(nbytes)


# 同时算 scrypt 的名额（见 SCRYPT_CONCURRENCY）
SCRYPT_SLOTS = threading.BoundedSemaphore(SCRYPT_CONCURRENCY)


def scrypt(password: str, salt: bytes, n: int, r: int, p: int, dklen: int) -> bytes:
    """算密码哈希。同时算的满了就排队，等 SCRYPT_WAIT 秒还轮不到回 503：被人猛刷登录时内存不跟着并发数涨"""
    if not SCRYPT_SLOTS.acquire(timeout=SCRYPT_WAIT):
        raise ApiError(503, "busy", "服务器正忙，请稍后再试")
    try:
        return hashlib.scrypt(password.encode("utf-8"), salt=salt, n=n, r=r, p=p, dklen=dklen)
    finally:
        SCRYPT_SLOTS.release()


def hash_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    digest = scrypt(password, salt, SCRYPT_N, SCRYPT_R, SCRYPT_P, 32)
    return f"scrypt${SCRYPT_N}${SCRYPT_R}${SCRYPT_P}${salt.hex()}${digest.hex()}"


def verify_password(password: str, stored: str) -> bool:
    try:
        _, n, r, p, salt_hex, digest_hex = stored.split("$")
        digest = scrypt(password, bytes.fromhex(salt_hex), int(n), int(r), int(p), len(digest_hex) // 2)
    except (ValueError, TypeError):
        return False
    return hmac.compare_digest(digest.hex(), digest_hex)


class ApiError(Exception):
    """返回给客户端的错误：status 是 HTTP 状态码，code 给程序判断，message 直接给用户看（中文）"""

    def __init__(self, status: int, code: str, message: str):
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message


# ---------------------------------------------------------------------------
# 发邮件（Resend）
# ---------------------------------------------------------------------------


class Mailer:
    def __init__(self, config: Config):
        self.config = config

    def send_code(self, email: str, code: str, purpose: str) -> None:
        if not self.config.resend_key:
            raise ApiError(503, "mail_not_configured", "服务器还没配置发信，暂时不能注册和找回密码")
        action = "注册 ST-Player 账号" if purpose == "register" else "重置 ST-Player 的登录密码"
        text = (f"你正在{action}，验证码是：{code}\n\n"
                f"{CODE_TTL // 60} 分钟内有效。如果不是你本人操作，忽略这封邮件即可，你的账号不会有任何变化。\n\n— ST-Player")
        page = (f"<div style='font-family:sans-serif;font-size:15px;color:#222'>"
                f"<p>你正在{html.escape(action)}，验证码是：</p>"
                f"<p style='font-size:28px;font-weight:bold;letter-spacing:6px'>{code}</p>"
                f"<p>{CODE_TTL // 60} 分钟内有效。如果不是你本人操作，忽略这封邮件即可，你的账号不会有任何变化。</p>"
                f"<p style='color:#888'>— ST-Player</p></div>")
        body = json.dumps({"from": self.config.mail_from, "to": [email], "subject": f"ST-Player 验证码 {code}",
                           "text": text, "html": page}).encode("utf-8")
        request = urllib.request.Request("https://api.resend.com/emails", data=body, method="POST", headers={
            "Authorization": f"Bearer {self.config.resend_key}",
            "Content-Type": "application/json",
            "User-Agent": "st-player-server/1",
        })
        try:
            with urllib.request.urlopen(request, timeout=15) as response:
                response.read()
        except urllib.error.HTTPError as exc:
            detail = exc.read()[:300].decode("utf-8", "replace")
            log.error("Resend 返回 %s：%s", exc.code, detail)
            raise ApiError(502, "mail_failed", "验证邮件没发出去，请稍后再试") from exc
        except OSError as exc:  # 连不上、超时、读到一半被断开（URLError、TimeoutError 都是 OSError）
            log.error("连不上 Resend：%s", exc)
            raise ApiError(502, "mail_failed", "验证邮件没发出去，请稍后再试") from exc


# ---------------------------------------------------------------------------
# 业务逻辑
# ---------------------------------------------------------------------------


@dataclass
class Request:
    method: str
    path: str
    body: dict[str, Any]
    token: str | None
    ip: str


class Service:
    def __init__(self, config: Config, mailer: Mailer | None = None, clock: Callable[[], int] = now):
        self.config = config
        self.mailer = mailer or Mailer(config)
        self.clock = clock
        self.routes: list[tuple[str, re.Pattern[str], Callable[..., Any], bool]] = []
        # (方法, 路径, 处理函数, 要不要登录)
        for method, pattern, handler, auth in [
            ("GET", r"/api/v1/health", self.health, False),
            ("POST", r"/api/v1/auth/code", self.send_code, False),
            ("POST", r"/api/v1/auth/register", self.register, False),
            ("POST", r"/api/v1/auth/login", self.login, False),
            ("POST", r"/api/v1/auth/reset", self.reset_password, False),
            ("POST", r"/api/v1/auth/logout", self.logout, True),
            ("GET", r"/api/v1/me", self.me, True),
            ("PUT", r"/api/v1/me/key-check", self.set_key_check, True),
            ("POST", r"/api/v1/files", self.create_file, True),
            ("GET", r"/api/v1/files", self.list_files, True),
            ("PUT", r"/api/v1/files/(?P<fid>[\w-]{8,64})/wrapped-key", self.set_file_key, True),
            ("POST", r"/api/v1/files/(?P<fid>[\w-]{8,64})/open", self.open_file, True),
            ("DELETE", r"/api/v1/files/(?P<fid>[\w-]{8,64})", self.revoke_file, True),
            ("POST", r"/api/v1/files/(?P<fid>[\w-]{8,64})/shares", self.create_share, True),
            ("GET", r"/api/v1/files/(?P<fid>[\w-]{8,64})/shares", self.list_shares, True),
            ("PUT", r"/api/v1/shares/(?P<sid>[\w-]{8,64})/key", self.set_share_key, True),
            ("DELETE", r"/api/v1/shares/(?P<sid>[\w-]{8,64})", self.cancel_share, True),
            ("POST", r"/api/v1/shares/(?P<sid>[\w-]{8,64})/accept", self.accept_share, True),
            ("POST", r"/api/v1/shares/(?P<sid>[\w-]{8,64})/open", self.open_share, True),
            ("GET", r"/api/v1/shares/received", self.received_shares, True),
            ("GET", r"/api/v1/sync/(?P<kind>[a-z]{1,16})", self.get_sync, True),
            ("PUT", r"/api/v1/sync/(?P<kind>[a-z]{1,16})", self.put_sync, True),
        ]:
            self.routes.append((method, re.compile(pattern + r"/?"), handler, auth))

    # ---- 分发 ----

    def dispatch(self, request: Request) -> tuple[int, dict[str, Any]]:
        allowed = False
        for method, pattern, handler, auth in self.routes:
            match = pattern.fullmatch(request.path)
            if not match:
                continue
            allowed = True
            if method != request.method:
                continue
            conn = connect(self.config.db_path)
            try:
                user = self.authenticate(conn, request) if auth else None
                result = handler(conn, request, user, **match.groupdict())
                return 200, result
            finally:
                conn.close()
        if allowed:
            raise ApiError(405, "method_not_allowed", "不支持这种请求方式")
        raise ApiError(404, "not_found", "没有这个接口")

    def authenticate(self, conn: sqlite3.Connection, request: Request) -> sqlite3.Row:
        if not request.token:
            raise ApiError(401, "login_required", "请先登录")
        row = conn.execute(
            "SELECT s.token_hash, s.last_used, u.* FROM sessions s JOIN users u ON u.id = s.user_id "
            "WHERE s.token_hash = ?", (hashlib.sha256(request.token.encode()).hexdigest(),)).fetchone()
        if row is None or row["last_used"] < self.clock() - SESSION_IDLE_TTL:
            raise ApiError(401, "login_required", "登录已失效，请重新登录")
        if row["disabled"]:
            raise ApiError(403, "account_disabled", "这个账号已停用")
        conn.execute("UPDATE sessions SET last_used = ? WHERE token_hash = ?", (self.clock(), row["token_hash"]))
        return row

    def audit(self, conn: sqlite3.Connection, user_id: int | None, action: str, target: str | None, ip: str) -> None:
        conn.execute("INSERT INTO audit (at, user_id, action, target, ip) VALUES (?, ?, ?, ?, ?)",
                     (self.clock(), user_id, action, target, ip))

    # ---- 派生服务端密钥：只在需要时用主密钥算，数据库里没有 ----

    def derive(self, kind: str, object_id: str, salt: bytes) -> bytes:
        return hmac.new(self.config.master_key, f"st-player/v1/{kind}\x1f{object_id}\x1f".encode() + salt,
                        hashlib.sha256).digest()

    # ---- 账号 ----

    def health(self, conn, request, user) -> dict[str, Any]:
        result: dict[str, Any] = {"ok": True, "api": API_VERSION, "mail": bool(self.config.resend_key)}
        if self.config.source_url:
            result["source"] = self.config.source_url  # AGPL 第 13 条：告诉用户源码在哪
        return result

    @staticmethod
    def clean_email(body: dict[str, Any]) -> str:
        email = str(body.get("email", "")).strip().lower()
        if not EMAIL_RE.match(email):
            raise ApiError(400, "bad_email", "邮箱格式不对")
        return email

    @staticmethod
    def clean_password(body: dict[str, Any]) -> str:
        password = body.get("password")
        if not isinstance(password, str) or len(password) < PASSWORD_MIN or len(password) > 200:
            raise ApiError(400, "weak_password", f"密码至少 {PASSWORD_MIN} 位")
        return password

    @staticmethod
    def clean_device(body: dict[str, Any]) -> str:
        return str(body.get("device", "")).strip()[:80] or "未命名设备"

    def send_code(self, conn, request, user) -> dict[str, Any]:
        email = self.clean_email(request.body)
        purpose = request.body.get("purpose")
        if purpose not in ("register", "reset"):
            raise ApiError(400, "bad_request", "purpose 只能是 register 或 reset")
        exists = conn.execute("SELECT 1 FROM users WHERE email = ?", (email,)).fetchone() is not None
        if purpose == "register" and exists:
            raise ApiError(409, "email_taken", "这个邮箱已经注册过了，直接登录就行；忘了密码可以找回")
        if purpose == "reset" and not exists:
            raise ApiError(404, "no_account", "这个邮箱还没注册")
        t = self.clock()
        last = conn.execute("SELECT MAX(sent_at) AS last, COUNT(*) AS n FROM email_sends WHERE email = ? AND sent_at > ?",
                            (email, t - 86400)).fetchone()
        if last["last"] is not None and last["last"] > t - CODE_RESEND_INTERVAL:
            raise ApiError(429, "too_frequent", f"发得太频繁了，{CODE_RESEND_INTERVAL - (t - last['last'])} 秒后再试")
        if last["n"] >= CODE_DAILY_LIMIT:
            raise ApiError(429, "too_many", "这个邮箱今天发的验证码太多了，明天再试")
        by_ip = conn.execute("SELECT COUNT(*) AS n FROM email_sends WHERE ip = ? AND sent_at > ?",
                             (request.ip, t - 3600)).fetchone()["n"]
        total = conn.execute("SELECT COUNT(*) AS n FROM email_sends WHERE sent_at > ?", (t - 86400,)).fetchone()["n"]
        if by_ip >= CODE_IP_HOURLY_LIMIT or total >= CODE_GLOBAL_DAILY_LIMIT:
            raise ApiError(429, "too_many", "现在发验证码的人太多了，请过一会儿再试")
        code = f"{secrets.randbelow(1_000_000):06d}"
        self.mailer.send_code(email, code, purpose)  # 发不出去就报错，不记录
        conn.execute("BEGIN IMMEDIATE")
        conn.execute("INSERT OR REPLACE INTO email_codes (email, purpose, code_hash, created_at, expires_at, attempts) "
                     "VALUES (?, ?, ?, ?, ?, 0)", (email, purpose, sha256_hex(email, purpose, code), t, t + CODE_TTL))
        conn.execute("INSERT INTO email_sends (email, ip, sent_at) VALUES (?, ?, ?)", (email, request.ip, t))
        conn.execute("DELETE FROM email_sends WHERE sent_at < ?", (t - 86400,))
        self.audit(conn, None, f"code.{purpose}", email, request.ip)
        conn.execute("COMMIT")
        return {"ok": True, "expires_in": CODE_TTL}

    def hash_for_code(self, conn: sqlite3.Connection, email: str, purpose: str, password: str) -> str | None:
        """注册、找回密码要存的新密码哈希，在进事务之前先算好：算哈希可能要排队（见 SCRYPT_CONCURRENCY），
        别占着数据库的写锁等，挡住别人的同步、登录。只在这个邮箱有没过期的验证码时才算——
        没有验证码的请求反正会被 check_code 拒掉，不能让谁都能白白触发一次 16 MB 的哈希。
        返回 None 时（这一刻还没有验证码）事务里核对通过后再算"""
        row = conn.execute("SELECT expires_at FROM email_codes WHERE email = ? AND purpose = ?", (email, purpose)).fetchone()
        return hash_password(password) if row is not None and row["expires_at"] >= self.clock() else None

    def check_code(self, conn: sqlite3.Connection, email: str, purpose: str, code: Any) -> None:
        """核对验证码；对了就删掉（只能用一次），错了记一次，错满 5 次作废"""
        row = conn.execute("SELECT * FROM email_codes WHERE email = ? AND purpose = ?", (email, purpose)).fetchone()
        if row is None or row["expires_at"] < self.clock():
            raise ApiError(400, "code_expired", "验证码过期了，请重新发送")
        if not isinstance(code, str) or not hmac.compare_digest(row["code_hash"], sha256_hex(email, purpose, code.strip())):
            if row["attempts"] + 1 >= CODE_MAX_ATTEMPTS:
                conn.execute("DELETE FROM email_codes WHERE email = ? AND purpose = ?", (email, purpose))
                raise ApiError(400, "code_expired", "验证码错的次数太多，已经作废，请重新发送")
            conn.execute("UPDATE email_codes SET attempts = attempts + 1 WHERE email = ? AND purpose = ?",
                         (email, purpose))
            raise ApiError(400, "bad_code", "验证码不对")
        conn.execute("DELETE FROM email_codes WHERE email = ? AND purpose = ?", (email, purpose))

    def new_session(self, conn: sqlite3.Connection, user_id: int, device: str) -> str:
        token = secrets.token_urlsafe(32)
        t = self.clock()
        conn.execute("INSERT INTO sessions (token_hash, user_id, device, created_at, last_used) VALUES (?, ?, ?, ?, ?)",
                     (hashlib.sha256(token.encode()).hexdigest(), user_id, device, t, t))
        return token

    @staticmethod
    def user_json(row: sqlite3.Row) -> dict[str, Any]:
        return {"email": row["email"], "key_check": row["key_check"], "created_at": row["created_at"]}

    def register(self, conn, request, user) -> dict[str, Any]:
        email = self.clean_email(request.body)
        password = self.clean_password(request.body)
        pw_hash = self.hash_for_code(conn, email, "register", password)
        conn.execute("BEGIN IMMEDIATE")
        try:
            self.check_code(conn, email, "register", request.body.get("code"))
            if conn.execute("SELECT 1 FROM users WHERE email = ?", (email,)).fetchone():
                raise ApiError(409, "email_taken", "这个邮箱已经注册过了")
            cursor = conn.execute("INSERT INTO users (email, pw_hash, created_at) VALUES (?, ?, ?)",
                                  (email, pw_hash or hash_password(password), self.clock()))
            token = self.new_session(conn, cursor.lastrowid, self.clean_device(request.body))
            self.audit(conn, cursor.lastrowid, "register", email, request.ip)
            row = conn.execute("SELECT * FROM users WHERE id = ?", (cursor.lastrowid,)).fetchone()
            conn.execute("COMMIT")
        except ApiError:
            conn.execute("COMMIT")  # 验证码错误次数要记下来，所以提交而不是回滚
            raise
        return {"token": token, "user": self.user_json(row)}

    def login(self, conn, request, user) -> dict[str, Any]:
        email = self.clean_email(request.body)
        password = request.body.get("password")
        t = self.clock()
        fails = conn.execute("SELECT COUNT(*) AS n FROM login_failures WHERE email = ? AND failed_at > ?",
                             (email, t - LOGIN_FAIL_WINDOW)).fetchone()["n"]
        if fails >= LOGIN_FAIL_LIMIT:
            raise ApiError(429, "locked", "密码错的次数太多，15 分钟后再试，或者用邮箱找回密码")
        row = conn.execute("SELECT * FROM users WHERE email = ?", (email,)).fetchone()
        if row is None or not isinstance(password, str) or not verify_password(password, row["pw_hash"]):
            conn.execute("INSERT INTO login_failures (email, failed_at) VALUES (?, ?)", (email, t))
            conn.execute("DELETE FROM login_failures WHERE failed_at < ?", (t - LOGIN_FAIL_WINDOW,))
            raise ApiError(401, "bad_login", "邮箱或密码不对")
        if row["disabled"]:
            raise ApiError(403, "account_disabled", "这个账号已停用")
        conn.execute("BEGIN IMMEDIATE")
        token = self.new_session(conn, row["id"], self.clean_device(request.body))
        conn.execute("DELETE FROM login_failures WHERE email = ?", (email,))
        self.audit(conn, row["id"], "login", self.clean_device(request.body), request.ip)
        conn.execute("COMMIT")
        return {"token": token, "user": self.user_json(row)}

    def reset_password(self, conn, request, user) -> dict[str, Any]:
        email = self.clean_email(request.body)
        password = self.clean_password(request.body)
        pw_hash = self.hash_for_code(conn, email, "reset", password)
        conn.execute("BEGIN IMMEDIATE")
        try:
            self.check_code(conn, email, "reset", request.body.get("code"))
            row = conn.execute("SELECT * FROM users WHERE email = ?", (email,)).fetchone()
            if row is None:
                raise ApiError(404, "no_account", "这个邮箱还没注册")
            conn.execute("UPDATE users SET pw_hash = ? WHERE id = ?", (pw_hash or hash_password(password), row["id"]))
            # 改了密码：别的设备上的登录全部作废（可能就是密码泄露了才来改的）
            conn.execute("DELETE FROM sessions WHERE user_id = ?", (row["id"],))
            conn.execute("DELETE FROM login_failures WHERE email = ?", (email,))
            token = self.new_session(conn, row["id"], self.clean_device(request.body))
            self.audit(conn, row["id"], "reset_password", None, request.ip)
            conn.execute("COMMIT")
        except ApiError:
            conn.execute("COMMIT")
            raise
        return {"token": token, "user": self.user_json(row)}

    def logout(self, conn, request, user) -> dict[str, Any]:
        conn.execute("DELETE FROM sessions WHERE token_hash = ?", (user["token_hash"],))
        return {"ok": True}

    def me(self, conn, request, user) -> dict[str, Any]:
        return {"user": self.user_json(user)}

    def set_key_check(self, conn, request, user) -> dict[str, Any]:
        """登记用户密钥的校验值。只能设一次：换密钥会让以前加密的文件全都打不开，不能在客户端随手改"""
        key_check = request.body.get("key_check")
        if not isinstance(key_check, str) or not re.fullmatch(r"[0-9a-f]{64}", key_check):
            raise ApiError(400, "bad_request", "key_check 格式不对")
        if user["key_check"] is not None:
            if hmac.compare_digest(user["key_check"], key_check):
                return {"ok": True}
            raise ApiError(409, "key_already_set", "这个账号已经设置过密钥了")
        conn.execute("UPDATE users SET key_check = ? WHERE id = ? AND key_check IS NULL", (key_check, user["id"]))
        self.audit(conn, user["id"], "set_key", None, request.ip)
        return {"ok": True}

    # ---- 文件 ----

    def require_key(self, user: sqlite3.Row) -> None:
        if user["key_check"] is None:
            raise ApiError(409, "key_not_set", "请先在设置里生成自己的密钥")

    def own_file(self, conn: sqlite3.Connection, user: sqlite3.Row, fid: str) -> sqlite3.Row:
        row = conn.execute("SELECT * FROM files WHERE id = ?", (fid,)).fetchone()
        if row is None or row["owner_id"] != user["id"]:
            raise ApiError(404, "no_file", "没有这个加密文件（或者不是你加密的）")
        return row

    def create_file(self, conn, request, user) -> dict[str, Any]:
        self.require_key(user)
        name_enc = b64d(request.body.get("name_enc", ""), "name_enc", 2048)
        size = request.body.get("size", 0)
        if not isinstance(size, int) or size < 0:
            raise ApiError(400, "bad_request", "size 格式不对")
        fid = new_id()
        salt = secrets.token_bytes(32)
        conn.execute("INSERT INTO files (id, owner_id, salt, name_enc, size, created_at) VALUES (?, ?, ?, ?, ?, ?)",
                     (fid, user["id"], salt, name_enc, size, self.clock()))
        self.audit(conn, user["id"], "file.create", fid, request.ip)
        return {"file_id": fid, "server_secret": b64e(self.derive("file", fid, salt))}

    def set_file_key(self, conn, request, user, fid: str) -> dict[str, Any]:
        row = self.own_file(conn, user, fid)
        wrapped = b64d(request.body.get("wrapped_key"), "wrapped_key", 256)
        if row["wrapped_key"] is not None and row["wrapped_key"] != wrapped:
            raise ApiError(409, "already_set", "这个文件的钥匙已经登记过了")
        conn.execute("UPDATE files SET wrapped_key = ? WHERE id = ?", (wrapped, fid))
        return {"ok": True}

    def list_files(self, conn, request, user) -> dict[str, Any]:
        t = self.clock()
        rows = conn.execute(
            "SELECT f.*, (SELECT COUNT(*) FROM shares s WHERE s.file_id = f.id AND s.salt IS NOT NULL "
            "AND (s.expires_at IS NULL OR s.expires_at > ?)) AS active_shares "
            "FROM files f WHERE f.owner_id = ? ORDER BY f.created_at DESC", (t, user["id"])).fetchall()
        return {"files": [{
            "file_id": r["id"], "name_enc": b64e(r["name_enc"]), "size": r["size"], "created_at": r["created_at"],
            "revoked": r["salt"] is None, "open_count": r["open_count"], "last_open": r["last_open"],
            "active_shares": r["active_shares"], "has_key": r["wrapped_key"] is not None,
        } for r in rows]}

    def open_file(self, conn, request, user, fid: str) -> dict[str, Any]:
        row = self.own_file(conn, user, fid)
        if row["salt"] is None:
            raise ApiError(410, "revoked", "这个文件已经作废，谁都打不开了")
        # 为了分享而取钥匙（purpose=share）不算"打开"：文件列表里的打开次数只记真正的观看
        if request.body.get("purpose") == "share":
            self.audit(conn, user["id"], "file.key_for_share", fid, request.ip)
        else:
            conn.execute("UPDATE files SET open_count = open_count + 1, last_open = ? WHERE id = ?", (self.clock(), fid))
            self.audit(conn, user["id"], "file.open", fid, request.ip)
        return {"server_secret": b64e(self.derive("file", fid, row["salt"])), "wrapped_key": b64e(row["wrapped_key"])}

    def revoke_file(self, conn, request, user, fid: str) -> dict[str, Any]:
        self.own_file(conn, user, fid)
        t = self.clock()
        conn.execute("BEGIN IMMEDIATE")
        # 删掉盐 = 服务端密钥再也算不出来；分享的盐也一起删
        conn.execute("UPDATE files SET salt = NULL, revoked_at = ? WHERE id = ?", (t, fid))
        conn.execute("UPDATE shares SET salt = NULL, cancelled_at = COALESCE(cancelled_at, ?) WHERE file_id = ?", (t, fid))
        self.audit(conn, user["id"], "file.revoke", fid, request.ip)
        conn.execute("COMMIT")
        return {"ok": True}

    # ---- 分享 ----

    def create_share(self, conn, request, user, fid: str) -> dict[str, Any]:
        row = self.own_file(conn, user, fid)
        if row["salt"] is None:
            raise ApiError(410, "revoked", "这个文件已经作废，不能再分享")
        days = request.body.get("days")
        if days not in SHARE_DAYS_ALLOWED:
            raise ApiError(400, "bad_request", "有效期只能是 1、7、30 天或永久")
        sid = new_id(12)
        salt = secrets.token_bytes(32)
        code = "".join(secrets.choice(SHARE_CODE_ALPHABET) for _ in range(4))
        t = self.clock()
        conn.execute("INSERT INTO shares (id, file_id, owner_id, salt, code_hash, created_at, expires_at) "
                     "VALUES (?, ?, ?, ?, ?, ?, ?)",
                     (sid, fid, user["id"], salt, sha256_hex(sid, code), t, t + days * 86400 if days else None))
        self.audit(conn, user["id"], "share.create", sid, request.ip)
        return {"share_id": sid, "share_secret": b64e(self.derive("share", sid, salt)), "code": code,
                "expires_at": t + days * 86400 if days else None,
                "url": f"{self.config.public_url}/s/{sid}"}

    def own_share(self, conn: sqlite3.Connection, user: sqlite3.Row, sid: str) -> sqlite3.Row:
        row = conn.execute("SELECT * FROM shares WHERE id = ?", (sid,)).fetchone()
        if row is None or row["owner_id"] != user["id"]:
            raise ApiError(404, "no_share", "没有这个分享")
        return row

    def set_share_key(self, conn, request, user, sid: str) -> dict[str, Any]:
        row = self.own_share(conn, user, sid)
        wrapped = b64d(request.body.get("wrapped_key"), "wrapped_key", 256)
        name_enc = b64d(request.body.get("name_enc", ""), "name_enc", 2048)
        if row["wrapped_key"] is not None:
            raise ApiError(409, "already_set", "这个分享的钥匙已经登记过了")
        conn.execute("UPDATE shares SET wrapped_key = ?, name_enc = ? WHERE id = ?", (wrapped, name_enc, sid))
        return {"ok": True}

    def list_shares(self, conn, request, user, fid: str) -> dict[str, Any]:
        self.own_file(conn, user, fid)
        result = []
        for s in conn.execute("SELECT * FROM shares WHERE file_id = ? ORDER BY created_at DESC", (fid,)).fetchall():
            members = conn.execute(
                "SELECT u.email, m.accepted_at, m.open_count, m.last_open FROM share_members m "
                "JOIN users u ON u.id = m.user_id WHERE m.share_id = ? ORDER BY m.accepted_at", (s["id"],)).fetchall()
            result.append({
                "share_id": s["id"], "created_at": s["created_at"], "expires_at": s["expires_at"],
                "cancelled": s["salt"] is None, "url": f"{self.config.public_url}/s/{s['id']}",
                "members": [dict(m) for m in members],
            })
        return {"shares": result}

    def cancel_share(self, conn, request, user, sid: str) -> dict[str, Any]:
        self.own_share(conn, user, sid)
        conn.execute("UPDATE shares SET salt = NULL, cancelled_at = COALESCE(cancelled_at, ?) WHERE id = ?",
                     (self.clock(), sid))
        self.audit(conn, user["id"], "share.cancel", sid, request.ip)
        return {"ok": True}

    def usable_share(self, conn: sqlite3.Connection, sid: str) -> sqlite3.Row:
        """分享还能不能用：存在、没取消、没过期、文件没作废、分享人已经登记了钥匙"""
        row = conn.execute(
            "SELECT s.*, f.salt AS file_salt, u.email AS owner_email FROM shares s "
            "JOIN files f ON f.id = s.file_id JOIN users u ON u.id = s.owner_id WHERE s.id = ?", (sid,)).fetchone()
        if row is None:
            raise ApiError(404, "no_share", "分享链接不存在")
        if row["file_salt"] is None:
            raise ApiError(410, "revoked", "文件的主人已经把这个文件作废了，谁都打不开了")
        if row["salt"] is None:
            raise ApiError(410, "share_cancelled", "分享已经取消了")
        if row["expires_at"] is not None and row["expires_at"] <= self.clock():
            raise ApiError(410, "share_expired", "分享已经过期了")
        if row["wrapped_key"] is None:
            raise ApiError(409, "share_incomplete", "这个分享还没准备好，请让分享人重新分享")
        return row

    def accept_share(self, conn, request, user, sid: str) -> dict[str, Any]:
        row = self.usable_share(conn, sid)
        t = self.clock()
        if row["locked_until"] is not None and row["locked_until"] > t:
            raise ApiError(429, "share_locked", "提取码错的次数太多，这个分享暂时锁住了，半小时后再试")
        code = str(request.body.get("code", "")).strip().lower()
        if not hmac.compare_digest(row["code_hash"], sha256_hex(sid, code)):
            failed = row["failed_codes"] + 1
            if failed >= SHARE_CODE_FAIL_LIMIT:
                conn.execute("UPDATE shares SET failed_codes = 0, locked_until = ? WHERE id = ?",
                             (t + SHARE_LOCK_SECONDS, sid))
            else:
                conn.execute("UPDATE shares SET failed_codes = ? WHERE id = ?", (failed, sid))
            self.audit(conn, user["id"], "share.bad_code", sid, request.ip)
            raise ApiError(403, "bad_code", "提取码不对")
        conn.execute("BEGIN IMMEDIATE")
        conn.execute("UPDATE shares SET failed_codes = 0 WHERE id = ?", (sid,))
        conn.execute("INSERT OR IGNORE INTO share_members (share_id, user_id, accepted_at) VALUES (?, ?, ?)",
                     (sid, user["id"], t))
        self.audit(conn, user["id"], "share.accept", sid, request.ip)
        conn.execute("COMMIT")
        return {"file_id": row["file_id"], "owner_email": row["owner_email"], "expires_at": row["expires_at"],
                "name_enc": b64e(row["name_enc"]), "wrapped_key": b64e(row["wrapped_key"]),
                "share_secret": b64e(self.derive("share", sid, row["salt"]))}

    def open_share(self, conn, request, user, sid: str) -> dict[str, Any]:
        row = self.usable_share(conn, sid)
        member = conn.execute("SELECT 1 FROM share_members WHERE share_id = ? AND user_id = ?",
                              (sid, user["id"])).fetchone()
        if member is None:
            raise ApiError(403, "not_member", "请先用提取码领取这个分享")
        conn.execute("UPDATE share_members SET open_count = open_count + 1, last_open = ? "
                     "WHERE share_id = ? AND user_id = ?", (self.clock(), sid, user["id"]))
        self.audit(conn, user["id"], "share.open", sid, request.ip)
        return {"file_id": row["file_id"], "expires_at": row["expires_at"], "wrapped_key": b64e(row["wrapped_key"]),
                "share_secret": b64e(self.derive("share", sid, row["salt"]))}

    def received_shares(self, conn, request, user) -> dict[str, Any]:
        t = self.clock()
        rows = conn.execute(
            "SELECT s.id, s.file_id, s.name_enc, s.expires_at, s.salt, f.salt AS file_salt, u.email AS owner_email, "
            "m.accepted_at, m.open_count FROM share_members m JOIN shares s ON s.id = m.share_id "
            "JOIN files f ON f.id = s.file_id JOIN users u ON u.id = s.owner_id "
            "WHERE m.user_id = ? ORDER BY m.accepted_at DESC", (user["id"],)).fetchall()
        return {"shares": [{
            "share_id": r["id"], "file_id": r["file_id"], "name_enc": b64e(r["name_enc"]),
            "owner_email": r["owner_email"], "expires_at": r["expires_at"], "accepted_at": r["accepted_at"],
            "open_count": r["open_count"],
            "active": r["salt"] is not None and r["file_salt"] is not None and
                      (r["expires_at"] is None or r["expires_at"] > t),
        } for r in rows]}

    # ---- 跟着账号走的数据（视频源列表、观看记录）----

    @staticmethod
    def check_kind(kind: str) -> None:
        if kind not in SYNC_KINDS:
            raise ApiError(404, "not_found", "没有这种同步数据")

    def get_sync(self, conn, request, user, kind: str) -> dict[str, Any]:
        """取一份：从没写过时 rev 为 0、data 为 null"""
        self.check_kind(kind)
        row = conn.execute("SELECT rev, data, updated_at FROM sync_blobs WHERE user_id = ? AND kind = ?",
                           (user["id"], kind)).fetchone()
        if row is None:
            return {"rev": 0, "data": None, "updated_at": None}
        return {"rev": row["rev"], "data": b64e(row["data"]), "updated_at": row["updated_at"]}

    def put_sync(self, conn, request, user, kind: str) -> dict[str, Any]:
        """写一份。base_rev 是客户端上次拿到的版本号：和服务器上的对不上（别的电脑先写了）就回 409，
        客户端拉下来合并后再写，谁的改动都不会被悄悄覆盖掉"""
        self.check_kind(kind)
        base_rev = request.body.get("base_rev")
        if not isinstance(base_rev, int) or isinstance(base_rev, bool) or base_rev < 0:
            raise ApiError(400, "bad_request", "base_rev 格式不对")
        data = b64d(request.body.get("data"), "data", SYNC_MAX_BYTES)
        if not data:
            raise ApiError(400, "bad_request", "data 不能为空")
        if len(data) > SYNC_MAX_BYTES:
            raise ApiError(413, "too_large", "同步的数据太大了")
        conn.execute("BEGIN IMMEDIATE")  # 读版本号和写入之间不让别的请求插进来
        try:
            row = conn.execute("SELECT rev FROM sync_blobs WHERE user_id = ? AND kind = ?",
                               (user["id"], kind)).fetchone()
            current = 0 if row is None else row["rev"]
            if current != base_rev:
                raise ApiError(409, "sync_conflict", "别的电脑刚同步过，请重新同步")
            conn.execute("INSERT INTO sync_blobs (user_id, kind, rev, data, updated_at) VALUES (?, ?, ?, ?, ?) "
                         "ON CONFLICT (user_id, kind) DO UPDATE SET rev = excluded.rev, data = excluded.data, "
                         "updated_at = excluded.updated_at",
                         (user["id"], kind, current + 1, data, self.clock()))
            conn.execute("COMMIT")
        except BaseException:
            conn.execute("ROLLBACK")
            raise
        return {"rev": current + 1}


# ---------------------------------------------------------------------------
# HTTP
# ---------------------------------------------------------------------------

SHARE_PAGE = """<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>ST-Player 分享</title>
<style>body{{font-family:system-ui,sans-serif;background:#18181b;color:#e4e4e7;display:flex;min-height:100vh;
align-items:center;justify-content:center;margin:0}}main{{max-width:520px;padding:32px;line-height:1.7}}
h1{{font-size:22px}}code{{background:#27272a;padding:2px 6px;border-radius:4px}}</style></head>
<body><main><h1>这是一个 ST-Player 加密文件的分享</h1>
<p>分享的文件是加密的，只能用 ST-Player 打开：</p>
<ol><li>把对方发给你的加密文件（<code>.stpenc</code>）存到电脑上；</li>
<li>打开 ST-Player，菜单「加密 → 打开分享链接」，把对方发来的整段话（链接连同 # 后面的部分、提取码）粘贴进去领取；</li>
<li>再双击那个加密文件就能看了（要联网）。</li></ol>
<p style="color:#a1a1aa">分享编号：<code>{sid}</code></p>{footer}</main></body></html>"""


# /update/ 下能下载的文件名：只许字母数字和 . _ -，不能以点开头。没有斜杠就出不了更新目录
UPDATE_FILE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}")

DOWNLOAD_PAGE = """<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>ST-Player 下载中心</title>
<style>
body{{font-family:system-ui,-apple-system,sans-serif;background:#141312;color:#f4f1ec;margin:0;padding:32px 18px}}
main{{max-width:960px;margin:0 auto}}
h1{{font-size:28px;margin:0 0 8px}}
.sub{{color:#a8a29e;margin:0 0 24px;line-height:1.6}}
.grid{{display:grid;grid-template-columns:repeat(auto-fit,minmax(270px,1fr));gap:16px}}
.card{{background:#1f1d1b;border:1px solid #35312c;border-radius:14px;padding:20px;display:flex;flex-direction:column;gap:10px}}
.badge{{display:inline-block;padding:3px 10px;border-radius:999px;background:rgba(245,158,11,.16);color:#fbbf24;font-size:12px;font-weight:600;width:fit-content}}
.card h2{{margin:0;font-size:19px}}
.meta{{color:#a8a29e;font-size:13px}}
.notes{{white-space:pre-wrap;background:#161513;border:1px solid #2b2824;border-radius:8px;padding:10px 12px;font-size:13px;line-height:1.6;color:#e7e5e4;flex:1}}
.hash{{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:11px;color:#78716c;word-break:break-all}}
.btn{{display:inline-block;text-align:center;text-decoration:none;background:linear-gradient(90deg,#f59e0b,#ea580c);color:#141312;font-weight:700;padding:10px 16px;border-radius:10px}}
.btn:hover{{opacity:.92}}
.empty{{color:#a8a29e;padding:24px;background:#1f1d1b;border:1px solid #35312c;border-radius:12px}}
footer{{margin-top:24px;color:#78716c;font-size:13px}}
</style></head>
<body><main>
<h1>ST-Player 客户端下载</h1>
<p class="sub">按平台选择对应安装包下载。桌面端已内置音视频播放、截图标注/贴图/长截图、离线 OCR 识字、录屏与局域网跨屏键鼠/剪贴板/共享屏幕互通。</p>
{cards}
<footer>{footer}</footer>
</main></body></html>"""


def _read_update_manifest(update_dir: str, filename: str) -> dict[str, Any] | None:
    path = os.path.join(update_dir, filename)
    if not os.path.isfile(path):
        return None
    try:
        with open(path, "r", encoding="utf-8") as f:
            outer = json.load(f)
        raw_manifest = outer.get("manifest")
        if not isinstance(raw_manifest, str):
            return None
        info = json.loads(raw_manifest)
        if not isinstance(info, dict):
            return None
        pkg_name = str(info.get("file", ""))
        if not UPDATE_FILE_NAME.fullmatch(pkg_name) or not os.path.isfile(os.path.join(update_dir, pkg_name)):
            return None
        return info
    except Exception:
        return None


def _render_download_page(update_dir: str, source_url: str) -> bytes:
    channels = [
        ("latest.json", "Windows", "Windows 版 (x64)", "安装包（.exe）"),
        ("macos-latest.json", "macOS", "macOS 版 (Apple Silicon)", "磁盘镜像（.dmg）"),
        ("android-latest.json", "Android", "Android 版", "安装包（.apk）"),
    ]
    blocks: list[str] = []
    for manifest_file, tag, title, kind in channels:
        info = _read_update_manifest(update_dir, manifest_file)
        if not info:
            continue
        version = html.escape(str(info.get("version", "")))
        pkg_file = str(info.get("file", ""))
        size_mb = float(info.get("size", 0)) / (1024 * 1024)
        date_str = html.escape(str(info.get("date", "")))
        notes = html.escape(str(info.get("notes", "")).strip() or "常规优化与修复")
        sha256 = html.escape(str(info.get("sha256", "")))
        href = f"/update/{html.escape(pkg_file)}"
        blocks.append(
            f'<section class="card">'
            f'<span class="badge">{html.escape(tag)} · v{version}</span>'
            f'<h2>{html.escape(title)}</h2>'
            f'<div class="meta">{html.escape(kind)} · {size_mb:.1f} MB · 发布日期 {date_str}</div>'
            f'<div class="notes">{notes}</div>'
            f'<a class="btn" href="{href}">下载 {html.escape(pkg_file)}</a>'
            f'<div class="hash">SHA-256: {sha256}</div>'
            f'</section>'
        )
    cards_html = (f'<div class="grid">{"".join(blocks)}</div>' if blocks
                  else '<div class="empty">当前尚未发布客户端安装包。</div>')
    footer = (f'ST-Player（GNU AGPL-3.0）· 源码：<a style="color:#a8a29e" href="{html.escape(source_url)}">'
              f'{html.escape(source_url)}</a>' if source_url else "ST-Player 官方更新与分发源")
    return DOWNLOAD_PAGE.format(cards=cards_html, footer=footer).encode("utf-8")


def make_handler(service: Service) -> type[BaseHTTPRequestHandler]:
    class Handler(BaseHTTPRequestHandler):
        server_version = "st-player"
        sys_version = ""
        timeout = 30  # 秒：慢吞吞地发请求（慢速攻击）的连接到点就断，不能一直占着处理线程

        def log_message(self, fmt: str, *args: Any) -> None:  # 交给 logging（systemd 日志）
            log.info("%s %s", self.client_ip(), fmt % args)

        def client_ip(self) -> str:
            # 只信配置的那一个请求头（见 Config.ip_header）：别的头是用户自己能随便填的，信了就能绕过按 IP 的限流。
            # 只用来记日志和限流；X-Forwarded-For 可能是一串，第一个是最初的来源
            value = self.headers.get(service.config.ip_header, "")
            return (value.split(",")[0].strip() or self.client_address[0])[:64]

        def send_json(self, status: int, payload: dict[str, Any]) -> None:
            data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")  # 接口里有密钥，任何一层都不能缓存
            self.end_headers()
            self.wfile.write(data)

        def send_update_file(self, name: str) -> None:
            """自动更新的文件（见 Config.update_dir）：清单 latest.json 和安装包，原样提供下载"""
            path = os.path.join(service.config.update_dir, name)
            if not UPDATE_FILE_NAME.fullmatch(name) or not os.path.isfile(path):
                self.send_json(404, {"error": "not_found", "message": "没有这个文件"})
                return
            is_manifest = name.endswith(".json")
            # 安卓安装包标成 apk、macOS 镜像标成 dmg，浏览器下载完直接识别对应安装器
            content_type = ("application/json; charset=utf-8" if is_manifest
                            else "application/vnd.android.package-archive" if name.endswith(".apk")
                            else "application/x-apple-diskimage" if name.endswith(".dmg")
                            else "application/octet-stream")
            with open(path, "rb") as f:
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(os.fstat(f.fileno()).st_size))
                if not is_manifest:
                    self.send_header("Content-Disposition", f'attachment; filename="{name}"')
                # 清单每次都要拿最新的（Cloudflare 不缓存）；安装包文件名带版本号、内容不变，可以缓存一会儿
                self.send_header("Cache-Control", "no-cache" if is_manifest else "public, max-age=3600")
                self.end_headers()
                try:
                    shutil.copyfileobj(f, self.wfile, 1 << 20)
                except (BrokenPipeError, ConnectionResetError):
                    log.info("%s 下载 %s 时断开了", self.client_ip(), name)  # 用户取消下载、断网：不算出错

        def handle_any(self) -> None:
            try:
                self.route()
            except CLIENT_GONE:
                # 客户端在回复之前就断开了（App 被切走、退出，网络断了一下）：回复发不出去，不算服务器出错，记一行就好。
                # 改数据的请求在回复之前已经写进数据库，客户端下次同步会拉下来合并
                log.info("%s %s %s：客户端提前断开了", self.client_ip(), self.command, self.path.split("?", 1)[0])
                self.close_connection = True

        def route(self) -> None:
            path = self.path.split("?", 1)[0]
            if self.command == "GET" and path in ("/", "/download", "/download/"):
                page = _render_download_page(service.config.update_dir, service.config.source_url)
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(page)))
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                self.wfile.write(page)
                return
            if self.command == "GET" and path.startswith("/update/"):
                self.send_update_file(path[len("/update/"):])
                return
            if self.command == "GET" and path.startswith("/s/"):
                sid = path[3:].strip("/")
                source = service.config.source_url
                footer = (f'<p style="color:#71717a;font-size:13px">ST-Player 是自由软件（GNU AGPL-3.0），'
                          f'源码：<a style="color:#a1a1aa" href="{html.escape(source)}">{html.escape(source)}</a></p>'
                          if source else "")
                page = SHARE_PAGE.format(sid=html.escape(sid[:64]), footer=footer).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(page)))
                self.end_headers()
                self.wfile.write(page)
                return
            try:
                length = int(self.headers.get("Content-Length") or 0)
                if length > MAX_BODY:
                    raise ApiError(413, "too_large", "请求太大")
                raw = self.rfile.read(length) if length else b""
                try:
                    body = json.loads(raw) if raw else {}
                except json.JSONDecodeError as exc:
                    raise ApiError(400, "bad_json", "请求不是有效的 JSON") from exc
                if not isinstance(body, dict):
                    raise ApiError(400, "bad_json", "请求必须是 JSON 对象")
                auth = self.headers.get("Authorization", "")
                token = auth[7:].strip() if auth.startswith("Bearer ") else None
                status, payload = service.dispatch(Request(self.command, path, body, token, self.client_ip()))
                self.send_json(status, payload)
            except ApiError as exc:
                self.send_json(exc.status, {"error": exc.code, "message": exc.message})
            except CLIENT_GONE:
                raise  # 交给 handle_any：不记成服务器出错，也别再往断开的连接上写 500
            except Exception:  # 不把内部细节返回给客户端，详情在服务器日志里
                log.exception("处理 %s %s 出错", self.command, path)
                self.send_json(500, {"error": "internal", "message": "服务器出错了，请稍后再试"})

        do_GET = do_POST = do_PUT = do_DELETE = handle_any

    return Handler


class BoundedThreadingHTTPServer(ThreadingHTTPServer):
    """一个连接一个线程，但同时最多 max_workers 个：再来的连接在这里排队，最多等 wait 秒，等不到就断开"""
    request_queue_size = 128  # 排队时新连接先在系统的监听队列里等（默认只有 5 个，满了的直接被拒）

    def __init__(self, address: tuple[str, int], handler: type[BaseHTTPRequestHandler],
                 max_workers: int = MAX_WORKERS, wait: float = WORKER_WAIT):
        super().__init__(address, handler)
        self.max_workers = max_workers
        self.slots = threading.BoundedSemaphore(max_workers)
        self.wait = wait

    def process_request(self, request: Any, client_address: Any) -> None:
        if not self.slots.acquire(timeout=self.wait):
            log.warning("同时在处理的连接满了（%d 个），排队 %s 秒还没轮到，断开一个连接", self.max_workers, self.wait)
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)  # 起一个线程处理，线程结束时还名额
        except BaseException:
            self.slots.release()  # 线程没起来
            raise

    def process_request_thread(self, request: Any, client_address: Any) -> None:
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()

    def handle_error(self, request: Any, client_address: Any) -> None:
        # 还在读请求时客户端就断开了（没进到 handle_any）：同样只记一行，不打一大段 Traceback
        if isinstance(sys.exc_info()[1], CLIENT_GONE):
            log.info("读请求时客户端断开了")
            return
        super().handle_error(request, client_address)


def serve(config: Config) -> None:
    init_db(config.db_path)
    service = Service(config)
    httpd = BoundedThreadingHTTPServer((config.host, config.port), make_handler(service))
    log.info("ST-Player 钥匙服务启动：%s:%d，发信%s", config.host, config.port, "已配置" if config.resend_key else "未配置")
    httpd.serve_forever()


def backup(db_path: str, folder: str, keep: int) -> str:
    """在线备份数据库（服务照常运行，SQLite 的 backup 接口保证拷出来的是一致的快照），只留最近 keep 份。
    注意：只有数据库没有主密钥，备份是解不开文件的；主密钥要另外妥善保存"""
    os.makedirs(folder, mode=0o700, exist_ok=True)
    target = os.path.join(folder, time.strftime("st-player-%Y%m%d-%H%M%S.db"))
    source = sqlite3.connect(db_path)
    try:
        destination = sqlite3.connect(target)
        with destination:
            source.backup(destination)
        destination.close()
    finally:
        source.close()
    os.chmod(target, 0o600)
    old = sorted(name for name in os.listdir(folder) if name.startswith("st-player-") and name.endswith(".db"))
    for name in old[:-keep]:
        os.remove(os.path.join(folder, name))
    return target


def prune(db_path: str, now_ts: int | None = None) -> dict[str, int]:
    """清理过期数据，返回每张表删了多少行。删的是：半年没用的登录、过期的验证码、一天前的发信记录、
    过了窗口的登录失败记录、一年前的操作记录。文件、分享、领取记录不删（作废的文件用户在列表里还看得到）"""
    t = now() if now_ts is None else now_ts
    conn = connect(db_path)
    try:
        conn.execute("BEGIN IMMEDIATE")
        counts = {
            "sessions": conn.execute("DELETE FROM sessions WHERE last_used < ?", (t - SESSION_IDLE_TTL,)).rowcount,
            "email_codes": conn.execute("DELETE FROM email_codes WHERE expires_at < ?", (t,)).rowcount,
            "email_sends": conn.execute("DELETE FROM email_sends WHERE sent_at < ?", (t - 86400,)).rowcount,
            "login_failures": conn.execute("DELETE FROM login_failures WHERE failed_at < ?",
                                           (t - LOGIN_FAIL_WINDOW,)).rowcount,
            "audit": conn.execute("DELETE FROM audit WHERE at < ?", (t - AUDIT_RETENTION,)).rowcount,
        }
        conn.execute("COMMIT")
    finally:
        conn.close()
    return counts


def main(argv: list[str] | None = None) -> None:
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(message)s", stream=sys.stdout)
    parser = argparse.ArgumentParser(description="ST-Player 钥匙服务")
    sub = parser.add_subparsers(dest="command")
    sub.add_parser("serve", help="启动 HTTP 服务")
    sub.add_parser("users", help="列出账号")
    for name in ("disable-user", "enable-user"):
        p = sub.add_parser(name)
        p.add_argument("email")
    p = sub.add_parser("backup", help="备份数据库（不需要主密钥，给定时任务用）")
    p.add_argument("--to", default="/var/backups/st-player")
    p.add_argument("--keep", type=int, default=14)
    sub.add_parser("prune", help="清理过期数据（不需要主密钥，给定时任务用）")
    args = parser.parse_args(argv)
    db_path = os.environ.get("ST_PLAYER_DB", "/var/lib/st-player/st-player.db")
    if args.command == "backup":
        print("已备份到", backup(db_path, args.to, args.keep))
        return
    if args.command == "prune":
        print("已清理：" + "，".join(f"{table} {count} 行" for table, count in prune(db_path).items()))
        return
    if args.command in (None, "serve"):
        serve(load_config())
        return
    # 管理命令只碰数据库，用不到主密钥：以服务的用户身份运行即可（runuser -u stplayer -- …），不用 root
    conn = connect(db_path)
    if args.command == "users":
        for row in conn.execute("SELECT u.email, u.created_at, u.disabled, u.key_check IS NOT NULL AS has_key, "
                                "(SELECT COUNT(*) FROM files f WHERE f.owner_id = u.id) AS files FROM users u "
                                "ORDER BY u.created_at"):
            print(f"{row['email']:40} 注册于 {time.strftime('%Y-%m-%d %H:%M', time.localtime(row['created_at']))}  "
                  f"{'已设密钥' if row['has_key'] else '未设密钥'}  文件 {row['files']}  {'已停用' if row['disabled'] else ''}")
    else:
        changed = conn.execute("UPDATE users SET disabled = ? WHERE email = ?",
                               (1 if args.command == "disable-user" else 0, args.email.lower())).rowcount
        print("已更新" if changed else "没有这个账号")


if __name__ == "__main__":
    main()
