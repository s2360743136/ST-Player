"""钥匙服务的测试：起一个真实的 HTTP 服务（本机随机端口、临时数据库），发信换成假的、时间可以拨快。
运行：python -m unittest server/test_st_player_server.py（只用标准库）"""

from __future__ import annotations

import base64
import hashlib
import http.client
import io
import json
import logging
import os
import secrets
import socket
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from unittest import mock

import st_player_server as srv


class FakeMailer:
    """不真的发信，把验证码记下来给测试用"""

    def __init__(self):
        self.codes: dict[tuple[str, str], str] = {}

    def send_code(self, email: str, code: str, purpose: str) -> None:
        self.codes[(email, purpose)] = code


class Clock:
    def __init__(self):
        self.t = 1_800_000_000

    def __call__(self) -> int:
        return self.t


def b64(data: bytes) -> str:
    return base64.b64encode(data).decode()


class ServerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        config = srv.Config(db_path=os.path.join(self.tmp.name, "t.db"), master_key=secrets.token_bytes(32),
                            resend_key="test", mail_from="ST-Player <test@example.com>",
                            public_url="https://example.test:8443", ip_header="CF-Connecting-IP",
                            update_dir=os.path.join(self.tmp.name, "update"))
        srv.init_db(config.db_path)
        self.mailer = FakeMailer()
        self.clock = Clock()
        self.service = srv.Service(config, self.mailer, self.clock)
        self.httpd = srv.BoundedThreadingHTTPServer(("127.0.0.1", 0), srv.make_handler(self.service))  # 和线上同一个
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()
        self.base = f"http://127.0.0.1:{self.httpd.server_address[1]}"
        self.ip_counter = 0

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.tmp.cleanup()

    # ---- 小工具 ----

    def call(self, method: str, path: str, body: dict | None = None, token: str | None = None,
             ip: str | None = None, raw: bytes | None = None) -> tuple[int, dict]:
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        request = urllib.request.Request(self.base + path, data=data, method=method)
        request.add_header("Content-Type", "application/json")
        if token:
            request.add_header("Authorization", f"Bearer {token}")
        # 每次换一个"来源 IP"，免得撞上按 IP 的发信限制（专门测限制的用例自己指定）
        if ip is None:
            self.ip_counter += 1
            ip = f"10.0.0.{self.ip_counter % 250}"
        request.add_header("CF-Connecting-IP", ip)
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                return response.status, json.loads(response.read())
        except urllib.error.HTTPError as exc:
            return exc.code, json.loads(exc.read() or b"{}")

    def register(self, email: str, password: str = "password123") -> str:
        status, _ = self.call("POST", "/api/v1/auth/code", {"email": email, "purpose": "register"})
        self.assertEqual(status, 200)
        code = self.mailer.codes[(email.lower(), "register")]  # 服务端把邮箱统一转成小写
        status, result = self.call("POST", "/api/v1/auth/register",
                                   {"email": email, "code": code, "password": password, "device": "测试机"})
        self.assertEqual(status, 200, result)
        return result["token"]

    def with_key(self, email: str) -> str:
        token = self.register(email)
        status, _ = self.call("PUT", "/api/v1/me/key-check", {"key_check": secrets.token_hex(32)}, token)
        self.assertEqual(status, 200)
        return token

    def new_file(self, token: str) -> dict:
        status, result = self.call("POST", "/api/v1/files", {"name_enc": b64(b"name"), "size": 123}, token)
        self.assertEqual(status, 200, result)
        status, _ = self.call("PUT", f"/api/v1/files/{result['file_id']}/wrapped-key",
                              {"wrapped_key": b64(b"w" * 60)}, token)
        self.assertEqual(status, 200)
        return result

    def new_share(self, token: str, file_id: str, days: int = 7) -> dict:
        status, share = self.call("POST", f"/api/v1/files/{file_id}/shares", {"days": days}, token)
        self.assertEqual(status, 200, share)
        status, _ = self.call("PUT", f"/api/v1/shares/{share['share_id']}/key",
                              {"wrapped_key": b64(b"s" * 60), "name_enc": b64(b"n")}, token)
        self.assertEqual(status, 200)
        return share

    # ---- 账号 ----

    def test_health(self):
        status, result = self.call("GET", "/api/v1/health")
        self.assertEqual((status, result["ok"], result["mail"]), (200, True, True))
        self.assertNotIn("source", result)  # 没配源码地址时不给
        # AGPL 第 13 条：配了源码地址，健康检查和分享说明页上都能看到
        self.service.config.source_url = "https://git.example.com/st-player"
        self.assertEqual(self.call("GET", "/api/v1/health")[1]["source"], "https://git.example.com/st-player")
        with urllib.request.urlopen(self.base + "/s/abcdefgh12", timeout=10) as response:
            self.assertIn("https://git.example.com/st-player", response.read().decode("utf-8"))

    def test_register_login_logout(self):
        token = self.register("A@Example.com")  # 邮箱统一转小写
        status, me = self.call("GET", "/api/v1/me", token=token)
        self.assertEqual((status, me["user"]["email"], me["user"]["key_check"]), (200, "a@example.com", None))
        status, result = self.call("POST", "/api/v1/auth/login", {"email": "a@example.com", "password": "password123"})
        self.assertEqual(status, 200)
        self.assertEqual(self.call("POST", "/api/v1/auth/logout", {}, result["token"])[0], 200)
        self.assertEqual(self.call("GET", "/api/v1/me", token=result["token"])[0], 401)  # 退出后令牌作废
        self.assertEqual(self.call("GET", "/api/v1/me", token=token)[0], 200)            # 别的设备不受影响

    def test_register_rejects_bad_input(self):
        self.assertEqual(self.call("POST", "/api/v1/auth/code", {"email": "bad", "purpose": "register"})[0], 400)
        self.register("b@example.com")
        status, result = self.call("POST", "/api/v1/auth/code", {"email": "b@example.com", "purpose": "register"})
        self.assertEqual((status, result["error"]), (409, "email_taken"))
        self.call("POST", "/api/v1/auth/code", {"email": "c@example.com", "purpose": "register"})
        status, result = self.call("POST", "/api/v1/auth/register",
                                   {"email": "c@example.com", "code": "000000", "password": "short"})
        self.assertEqual((status, result["error"]), (400, "weak_password"))

    def test_code_attempts_and_expiry(self):
        self.call("POST", "/api/v1/auth/code", {"email": "d@example.com", "purpose": "register"})
        right = self.mailer.codes[("d@example.com", "register")]
        wrong = "999999" if right != "999999" else "888888"
        body = {"email": "d@example.com", "code": wrong, "password": "password123"}
        for _ in range(srv.CODE_MAX_ATTEMPTS - 1):
            self.assertEqual(self.call("POST", "/api/v1/auth/register", body)[1]["error"], "bad_code")
        # 第 5 次错了以后验证码作废，正确的也不行了
        self.assertEqual(self.call("POST", "/api/v1/auth/register", body)[1]["error"], "code_expired")
        body["code"] = right
        self.assertEqual(self.call("POST", "/api/v1/auth/register", body)[1]["error"], "code_expired")
        # 重新发一个，过期后不能用
        self.clock.t += srv.CODE_RESEND_INTERVAL
        self.call("POST", "/api/v1/auth/code", {"email": "d@example.com", "purpose": "register"})
        body["code"] = self.mailer.codes[("d@example.com", "register")]
        self.clock.t += srv.CODE_TTL + 1
        self.assertEqual(self.call("POST", "/api/v1/auth/register", body)[1]["error"], "code_expired")

    def test_code_rate_limits(self):
        self.call("POST", "/api/v1/auth/code", {"email": "e@example.com", "purpose": "register"})
        status, result = self.call("POST", "/api/v1/auth/code", {"email": "e@example.com", "purpose": "register"})
        self.assertEqual((status, result["error"]), (429, "too_frequent"))
        # 同一个 IP 换着邮箱刷
        for i in range(srv.CODE_IP_HOURLY_LIMIT):
            self.assertEqual(self.call("POST", "/api/v1/auth/code",
                                       {"email": f"f{i}@example.com", "purpose": "register"}, ip="9.9.9.9")[0], 200)
        status, result = self.call("POST", "/api/v1/auth/code", {"email": "g@example.com", "purpose": "register"},
                                   ip="9.9.9.9")
        self.assertEqual((status, result["error"]), (429, "too_many"))

    def test_login_lockout_and_reset_password(self):
        token = self.register("h@example.com")
        for _ in range(srv.LOGIN_FAIL_LIMIT):
            self.assertEqual(self.call("POST", "/api/v1/auth/login",
                                       {"email": "h@example.com", "password": "wrong-password"})[0], 401)
        status, result = self.call("POST", "/api/v1/auth/login", {"email": "h@example.com", "password": "password123"})
        self.assertEqual((status, result["error"]), (429, "locked"))
        # 找回密码：改完以后旧的登录全部作废，锁也解除
        self.assertEqual(self.call("POST", "/api/v1/auth/code", {"email": "nobody@example.com", "purpose": "reset"})[0],
                         404)
        self.clock.t += srv.CODE_RESEND_INTERVAL  # 同一邮箱 60 秒只发一封（不分注册还是找回）
        self.assertEqual(self.call("POST", "/api/v1/auth/code", {"email": "h@example.com", "purpose": "reset"})[0], 200)
        code = self.mailer.codes[("h@example.com", "reset")]
        status, result = self.call("POST", "/api/v1/auth/reset",
                                   {"email": "h@example.com", "code": code, "password": "new-password"})
        self.assertEqual(status, 200, result)
        self.assertEqual(self.call("GET", "/api/v1/me", token=token)[0], 401)
        self.assertEqual(self.call("POST", "/api/v1/auth/login",
                                   {"email": "h@example.com", "password": "new-password"})[0], 200)

    def test_scrypt_concurrency_limited(self):
        # 同时算密码哈希的最多 SCRYPT_CONCURRENCY 个，其余排队（一次 16 MB，不限的话几百个并发登录能把内存冲到几 GB）
        active = peak = 0
        lock = threading.Lock()

        def slow_scrypt(*args, **kwargs):
            nonlocal active, peak
            with lock:
                active += 1
                peak = max(peak, active)
            time.sleep(0.05)
            with lock:
                active -= 1
            return bytes(kwargs["dklen"])

        with mock.patch.object(hashlib, "scrypt", slow_scrypt):
            threads = [threading.Thread(target=srv.hash_password, args=("password123",)) for _ in range(12)]
            for t in threads:
                t.start()
            for t in threads:
                t.join()
        self.assertLessEqual(peak, srv.SCRYPT_CONCURRENCY)
        self.assertGreater(peak, 1)  # 名额以内是并行算的，不是一个一个来

    def test_scrypt_busy_returns_503(self):
        # 名额全被占着、等不到：回 503「服务器正忙」，不算一次密码错误；空出来以后照常登录
        self.register("busy@example.com")
        body = {"email": "busy@example.com", "password": "password123", "device": "测试机"}
        for _ in range(srv.SCRYPT_CONCURRENCY):
            srv.SCRYPT_SLOTS.acquire()
        try:
            with mock.patch.object(srv, "SCRYPT_WAIT", 0.1):
                status, result = self.call("POST", "/api/v1/auth/login", body)
        finally:
            for _ in range(srv.SCRYPT_CONCURRENCY):
                srv.SCRYPT_SLOTS.release()
        self.assertEqual((status, result["error"]), (503, "busy"))
        conn = srv.connect(self.service.config.db_path)  # 用完要关：Windows 上开着的库文件删不掉临时目录
        try:
            self.assertEqual(conn.execute("SELECT COUNT(*) FROM login_failures").fetchone()[0], 0)
        finally:
            conn.close()
        status, _ = self.call("POST", "/api/v1/auth/login", body)
        self.assertEqual(status, 200)

    def test_register_without_code_skips_hashing(self):
        # 没发过验证码的注册请求直接拒掉，不白算一次哈希（谁都能发这种请求）
        with mock.patch.object(srv, "hash_password", wraps=srv.hash_password) as hashed:
            status, result = self.call("POST", "/api/v1/auth/register",
                                       {"email": "nocode@example.com", "code": "123456", "password": "password123"})
        self.assertEqual((status, result["error"]), (400, "code_expired"))
        hashed.assert_not_called()

    def test_connection_limit_queues_then_drops(self):
        # 同时处理的连接满了：新来的排队，空出名额就接着处理；排队超过 wait 秒的断开
        httpd = srv.BoundedThreadingHTTPServer(("127.0.0.1", 0), srv.make_handler(self.service), max_workers=2, wait=1.0)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        url = f"http://127.0.0.1:{httpd.server_address[1]}/api/v1/health"
        idle = [socket.create_connection(httpd.server_address) for _ in range(2)]  # 只连不发：两个名额都占着
        try:
            time.sleep(0.2)
            threading.Timer(0.3, idle.pop().close).start()  # 0.3 秒后空出一个名额
            with urllib.request.urlopen(url, timeout=10) as response:
                self.assertEqual(response.status, 200)
            idle.append(socket.create_connection(httpd.server_address))  # 再占满，这回一直不空出来
            time.sleep(0.2)
            started = time.monotonic()
            with self.assertRaises((OSError, http.client.HTTPException)):
                urllib.request.urlopen(url, timeout=10).read()
            self.assertLess(time.monotonic() - started, 5)  # 是排队超时被断开，不是等到客户端自己超时
        finally:
            for conn in idle:
                conn.close()
            httpd.shutdown()
            httpd.server_close()

    def test_client_gone_is_not_an_error(self):
        # 客户端在回复之前就断开了：只记一行 INFO，不记成服务器出错（以前日志里是 ERROR 加两段 Traceback）
        handler_cls = srv.make_handler(self.service)
        handler = handler_cls.__new__(handler_cls)  # 不经过真的连接，直接调处理函数

        class Gone(io.RawIOBase):
            def writable(self) -> bool:
                return True

            def write(self, data) -> int:
                raise BrokenPipeError(32, "Broken pipe")

        handler.rfile = io.BytesIO()
        handler.wfile = Gone()
        handler.headers = http.client.parse_headers(io.BytesIO(b"\r\n"))
        handler.command, handler.path = "GET", "/api/v1/health"
        handler.request_version, handler.requestline = "HTTP/1.1", "GET /api/v1/health HTTP/1.1"
        handler.client_address = ("127.0.0.1", 1)
        with self.assertLogs("st-player", level="INFO") as logs:
            handler.handle_any()
            try:
                raise ConnectionResetError(104, "Connection reset by peer")  # 读请求时就断开了：走 handle_error
            except ConnectionResetError:
                self.httpd.handle_error(None, ("127.0.0.1", 1))
        self.assertEqual([r for r in logs.records if r.levelno >= logging.ERROR], [])
        self.assertTrue(any("提前断开" in r.getMessage() for r in logs.records))
        self.assertTrue(any("读请求时客户端断开" in r.getMessage() for r in logs.records))

    def test_key_check_set_once(self):
        token = self.register("i@example.com")
        check = secrets.token_hex(32)
        self.assertEqual(self.call("POST", "/api/v1/files", {"name_enc": "", "size": 1}, token)[1]["error"],
                         "key_not_set")
        self.assertEqual(self.call("PUT", "/api/v1/me/key-check", {"key_check": "xyz"}, token)[0], 400)
        self.assertEqual(self.call("PUT", "/api/v1/me/key-check", {"key_check": check}, token)[0], 200)
        self.assertEqual(self.call("PUT", "/api/v1/me/key-check", {"key_check": check}, token)[0], 200)  # 同样的可以
        status, result = self.call("PUT", "/api/v1/me/key-check", {"key_check": secrets.token_hex(32)}, token)
        self.assertEqual((status, result["error"]), (409, "key_already_set"))
        self.assertEqual(self.call("GET", "/api/v1/me", token=token)[1]["user"]["key_check"], check)

    # ---- 文件 ----

    def test_file_lifecycle(self):
        owner = self.with_key("j@example.com")
        other = self.with_key("k@example.com")
        f = self.new_file(owner)
        secret = base64.b64decode(f["server_secret"])
        self.assertEqual(len(secret), 32)
        status, opened = self.call("POST", f"/api/v1/files/{f['file_id']}/open", {}, owner)
        self.assertEqual(status, 200)
        self.assertEqual(base64.b64decode(opened["server_secret"]), secret)  # 每次算出来都一样
        self.assertEqual(base64.b64decode(opened["wrapped_key"]), b"w" * 60)
        # 别人打不开，也看不到
        self.assertEqual(self.call("POST", f"/api/v1/files/{f['file_id']}/open", {}, other)[0], 404)
        self.assertEqual(self.call("GET", "/api/v1/files", token=other)[1]["files"], [])
        # 分享前取钥匙不算打开次数
        status, for_share = self.call("POST", f"/api/v1/files/{f['file_id']}/open", {"purpose": "share"}, owner)
        self.assertEqual((status, for_share["server_secret"]), (200, f["server_secret"]))
        listed = self.call("GET", "/api/v1/files", token=owner)[1]["files"]
        self.assertEqual((len(listed), listed[0]["open_count"], listed[0]["size"]), (1, 1, 123))
        # 两个文件的服务端密钥不一样
        g = self.new_file(owner)
        self.assertNotEqual(g["server_secret"], f["server_secret"])
        # 作废以后谁都打不开
        self.assertEqual(self.call("DELETE", f"/api/v1/files/{f['file_id']}", token=owner)[0], 200)
        status, result = self.call("POST", f"/api/v1/files/{f['file_id']}/open", {}, owner)
        self.assertEqual((status, result["error"]), (410, "revoked"))
        by_id = {item["file_id"]: item for item in self.call("GET", "/api/v1/files", token=owner)[1]["files"]}
        self.assertTrue(by_id[f["file_id"]]["revoked"])
        self.assertFalse(by_id[g["file_id"]]["revoked"])

    def test_wrapped_key_set_once(self):
        owner = self.with_key("l@example.com")
        f = self.new_file(owner)
        status, result = self.call("PUT", f"/api/v1/files/{f['file_id']}/wrapped-key",
                                   {"wrapped_key": b64(b"x" * 60)}, owner)
        self.assertEqual((status, result["error"]), (409, "already_set"))

    # ---- 分享 ----

    def test_share_accept_open_cancel(self):
        owner = self.with_key("m@example.com")
        friend = self.register("n@example.com")  # 领取分享不需要自己设密钥
        stranger = self.register("o@example.com")
        f = self.new_file(owner)
        share = self.new_share(owner, f["file_id"], days=7)
        self.assertEqual(len(share["code"]), 4)
        self.assertEqual(share["url"], f"https://example.test:8443/s/{share['share_id']}")
        sid = share["share_id"]
        # 没领取不能直接打开
        self.assertEqual(self.call("POST", f"/api/v1/shares/{sid}/open", {}, friend)[1]["error"], "not_member")
        self.assertEqual(self.call("POST", f"/api/v1/shares/{sid}/accept", {"code": "zzzz"}, friend)[1]["error"],
                         "bad_code")
        status, accepted = self.call("POST", f"/api/v1/shares/{sid}/accept", {"code": share["code"].upper()}, friend)
        self.assertEqual(status, 200, accepted)  # 提取码不分大小写
        self.assertEqual(accepted["share_secret"], share["share_secret"])
        self.assertEqual((accepted["owner_email"], accepted["file_id"]), ("m@example.com", f["file_id"]))
        status, opened = self.call("POST", f"/api/v1/shares/{sid}/open", {}, friend)
        self.assertEqual((status, opened["share_secret"]), (200, share["share_secret"]))
        self.assertEqual(self.call("POST", f"/api/v1/shares/{sid}/open", {}, stranger)[1]["error"], "not_member")
        # 分享人能看到谁领了、打开过几次
        shares = self.call("GET", f"/api/v1/files/{f['file_id']}/shares", token=owner)[1]["shares"]
        self.assertEqual(shares[0]["members"][0]["email"], "n@example.com")
        self.assertEqual(shares[0]["members"][0]["open_count"], 1)
        received = self.call("GET", "/api/v1/shares/received", token=friend)[1]["shares"]
        self.assertEqual((len(received), received[0]["active"]), (1, True))
        # 取消以后就打不开了
        self.assertEqual(self.call("DELETE", f"/api/v1/shares/{sid}", token=owner)[0], 200)
        self.assertEqual(self.call("POST", f"/api/v1/shares/{sid}/open", {}, friend)[1]["error"], "share_cancelled")
        self.assertFalse(self.call("GET", "/api/v1/shares/received", token=friend)[1]["shares"][0]["active"])

    def test_share_expiry_and_revoked_file(self):
        owner = self.with_key("p@example.com")
        friend = self.register("q@example.com")
        f = self.new_file(owner)
        day = self.new_share(owner, f["file_id"], days=1)
        forever = self.new_share(owner, f["file_id"], days=0)
        self.assertIsNone(forever["expires_at"])
        for share in (day, forever):
            self.assertEqual(self.call("POST", f"/api/v1/shares/{share['share_id']}/accept",
                                       {"code": share["code"]}, friend)[0], 200)
        self.clock.t += 86400 + 1
        self.assertEqual(self.call("POST", f"/api/v1/shares/{day['share_id']}/open", {}, friend)[1]["error"],
                         "share_expired")
        self.assertEqual(self.call("POST", f"/api/v1/shares/{forever['share_id']}/open", {}, friend)[0], 200)
        # 文件作废：所有分享跟着失效，提示的是"作废"而不是"取消分享"（作废了重新分享也没用）
        self.call("DELETE", f"/api/v1/files/{f['file_id']}", token=owner)
        self.assertEqual(self.call("POST", f"/api/v1/shares/{forever['share_id']}/open", {}, friend)[1]["error"],
                         "revoked")
        self.assertEqual(self.call("POST", f"/api/v1/files/{f['file_id']}/shares", {"days": 7}, owner)[0], 410)

    def test_share_code_lockout(self):
        owner = self.with_key("r@example.com")
        friend = self.register("s@example.com")
        share = self.new_share(owner, self.new_file(owner)["file_id"])
        sid = share["share_id"]
        for _ in range(srv.SHARE_CODE_FAIL_LIMIT):
            self.call("POST", f"/api/v1/shares/{sid}/accept", {"code": "0000"}, friend)
        status, result = self.call("POST", f"/api/v1/shares/{sid}/accept", {"code": share["code"]}, friend)
        self.assertEqual((status, result["error"]), (429, "share_locked"))  # 锁住后正确的也不行
        self.clock.t += srv.SHARE_LOCK_SECONDS + 1
        self.assertEqual(self.call("POST", f"/api/v1/shares/{sid}/accept", {"code": share["code"]}, friend)[0], 200)

    def test_share_without_key_is_not_usable(self):
        owner = self.with_key("t@example.com")
        friend = self.register("u@example.com")
        f = self.new_file(owner)
        status, share = self.call("POST", f"/api/v1/files/{f['file_id']}/shares", {"days": 7}, owner)
        result = self.call("POST", f"/api/v1/shares/{share['share_id']}/accept", {"code": share["code"]}, friend)[1]
        self.assertEqual(result["error"], "share_incomplete")
        self.assertEqual(self.call("POST", f"/api/v1/files/{f['file_id']}/shares", {"days": 3}, owner)[0], 400)

    # ---- HTTP 细节 ----

    def test_http_errors(self):
        self.assertEqual(self.call("GET", "/api/v1/nope")[0], 404)
        self.assertEqual(self.call("DELETE", "/api/v1/health")[0], 405)
        self.assertEqual(self.call("POST", "/api/v1/auth/login", raw=b"{not json")[1]["error"], "bad_json")
        self.assertEqual(self.call("POST", "/api/v1/auth/login", raw=b"x" * (srv.MAX_BODY + 1))[0], 413)
        self.assertEqual(self.call("GET", "/api/v1/me", token="made-up")[0], 401)

    def test_backup_is_consistent_copy(self):
        self.register("v@example.com")
        folder = os.path.join(self.tmp.name, "backups")
        target = srv.backup(self.service.config.db_path, folder, keep=14)
        conn = srv.connect(target)
        try:
            self.assertEqual(conn.execute("SELECT email FROM users").fetchone()["email"], "v@example.com")
        finally:
            conn.close()

    def test_client_ip_only_from_configured_header(self):
        # 配置的是 CF-Connecting-IP：自己塞一个 X-Forwarded-For 换不了身份，照样被同一个 IP 的限流拦住
        for i in range(srv.CODE_IP_HOURLY_LIMIT):
            self.call("POST", "/api/v1/auth/code", {"email": f"ip{i}@example.com", "purpose": "register"}, ip="7.7.7.7")
        request = urllib.request.Request(self.base + "/api/v1/auth/code", method="POST",
                                         data=json.dumps({"email": "ipx@example.com", "purpose": "register"}).encode())
        request.add_header("Content-Type", "application/json")
        request.add_header("CF-Connecting-IP", "7.7.7.7")
        request.add_header("X-Forwarded-For", "1.2.3.4")
        with self.assertRaises(urllib.error.HTTPError) as caught:
            urllib.request.urlopen(request, timeout=10)
        self.assertEqual(caught.exception.code, 429)

    def test_sync_blob_revisions(self):
        token = self.register("sync@example.com")
        other = self.register("sync2@example.com")
        # 从没写过：版本 0、没有数据
        status, result = self.call("GET", "/api/v1/sync/history", token=token)
        self.assertEqual((status, result["rev"], result["data"]), (200, 0, None))
        status, result = self.call("PUT", "/api/v1/sync/history", {"base_rev": 0, "data": b64(b"v1")}, token)
        self.assertEqual((status, result["rev"]), (200, 1))
        # 另一台电脑还拿着旧版本号写：409，要先拉下来合并
        status, result = self.call("PUT", "/api/v1/sync/history", {"base_rev": 0, "data": b64(b"v1b")}, token)
        self.assertEqual((status, result["error"]), (409, "sync_conflict"))
        status, result = self.call("PUT", "/api/v1/sync/history", {"base_rev": 1, "data": b64(b"v2")}, token)
        self.assertEqual((status, result["rev"]), (200, 2))
        status, result = self.call("GET", "/api/v1/sync/history", token=token)
        self.assertEqual((result["rev"], base64.b64decode(result["data"])), (2, b"v2"))
        # 几种数据各算各的版本号；别的账号看不到
        self.assertEqual(self.call("GET", "/api/v1/sync/sources", token=token)[1]["rev"], 0)
        self.assertEqual(self.call("GET", "/api/v1/sync/lives", token=token)[1]["rev"], 0)  # 直播源列表（0.2.14 / 0.4.7 起）
        self.assertEqual(self.call("GET", "/api/v1/sync/history", token=other)[1]["rev"], 0)

    def test_sync_rejects_bad_input(self):
        token = self.register("syncbad@example.com")
        self.assertEqual(self.call("GET", "/api/v1/sync/history")[0], 401)  # 要登录
        self.assertEqual(self.call("GET", "/api/v1/sync/secrets", token=token)[0], 404)
        for body in ({"base_rev": -1, "data": b64(b"x")}, {"base_rev": "0", "data": b64(b"x")},
                     {"base_rev": True, "data": b64(b"x")}, {"base_rev": 0, "data": ""},
                     {"base_rev": 0, "data": "不是base64"}):
            self.assertEqual(self.call("PUT", "/api/v1/sync/history", body, token)[0], 400, body)
        too_big = b64(b"x" * (srv.SYNC_MAX_BYTES + 1))
        self.assertIn(self.call("PUT", "/api/v1/sync/history", {"base_rev": 0, "data": too_big}, token)[0], (400, 413))
        self.assertEqual(self.call("GET", "/api/v1/sync/history", token=token)[1]["rev"], 0)  # 都没写进去

    def test_schema_version(self):
        path = os.path.join(self.tmp.name, "v.db")
        srv.init_db(path)
        conn = srv.connect(path)
        self.assertEqual(conn.execute("PRAGMA user_version").fetchone()[0], srv.SCHEMA_VERSION)
        # 加版本号之前建的库（user_version 为 0）照常打开，并补上版本号
        conn.execute("PRAGMA user_version = 0")
        conn.close()
        srv.init_db(path)
        conn = srv.connect(path)
        self.assertEqual(conn.execute("PRAGMA user_version").fetchone()[0], srv.SCHEMA_VERSION)
        # 比程序新的库：拒绝启动（回滚旧程序时别把新结构写坏）
        conn.execute(f"PRAGMA user_version = {srv.SCHEMA_VERSION + 1}")
        conn.close()
        with self.assertRaises(SystemExit):
            srv.init_db(path)

    def test_prune_removes_only_expired_rows(self):
        token = self.register("prune@example.com")
        db = self.service.config.db_path
        conn = srv.connect(db)
        t = self.clock.t
        conn.execute("INSERT INTO sessions (token_hash, user_id, device, created_at, last_used) VALUES ('old', 1, 'x', 0, 0)")
        conn.execute("INSERT INTO audit (at, user_id, action, target, ip) VALUES (?, 1, 'file.open', 'f', '1.1.1.1')",
                     (t - srv.AUDIT_RETENTION - 1,))
        conn.close()
        counts = srv.prune(db, t)
        self.assertEqual((counts["sessions"], counts["audit"]), (1, 1))
        self.assertEqual(self.call("GET", "/api/v1/me", token=token)[0], 200)  # 还在用的登录不受影响
        self.assertEqual(srv.prune(db, t), dict.fromkeys(counts, 0))           # 再跑一次没有可删的

    def test_config_requires_public_url(self):
        key_file = os.path.join(self.tmp.name, "master.key")
        with open(key_file, "wb") as f:
            f.write(secrets.token_bytes(32))
        env = {"ST_PLAYER_MASTER_KEY_FILE": key_file, "ST_PLAYER_RESEND_KEY_FILE": os.path.join(self.tmp.name, "none")}
        saved = {k: os.environ.get(k) for k in [*env, "ST_PLAYER_PUBLIC_URL", "ST_PLAYER_MAIL_FROM"]}
        try:
            os.environ.update(env)
            os.environ.pop("ST_PLAYER_PUBLIC_URL", None)
            with self.assertRaises(SystemExit):
                srv.load_config()
            os.environ["ST_PLAYER_PUBLIC_URL"] = "https://player.example.com/"
            config = srv.load_config()
            self.assertEqual((config.public_url, config.resend_key, config.ip_header),
                             ("https://player.example.com", None, "X-Forwarded-For"))
        finally:
            for k, v in saved.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

    def test_update_files(self):
        folder = self.service.config.update_dir
        os.makedirs(folder)
        installer = b"MZ" + secrets.token_bytes(3 << 20)  # 比一次拷贝的块（1 MB）大，测分块发送
        with open(os.path.join(folder, "latest.json"), "wb") as f:
            f.write(b'{"manifest": "{}", "signature": ""}')
        with open(os.path.join(folder, "ST-Player-0.2.0-setup.exe"), "wb") as f:
            f.write(installer)
        with open(os.path.join(self.tmp.name, "secret.txt"), "wb") as f:
            f.write(b"secret")  # 更新目录外面的文件
        with urllib.request.urlopen(self.base + "/update/latest.json", timeout=10) as response:
            self.assertEqual(response.headers["Cache-Control"], "no-cache")
            self.assertEqual(json.loads(response.read())["signature"], "")
        with urllib.request.urlopen(self.base + "/update/ST-Player-0.2.0-setup.exe", timeout=10) as response:
            self.assertEqual(response.headers["Content-Length"], str(len(installer)))
            self.assertEqual(response.headers["Content-Type"], "application/octet-stream")
            self.assertEqual(response.read(), installer)
        with open(os.path.join(folder, "ST-Player-android-0.1.0.apk"), "wb") as f:
            f.write(b"PK")
        with urllib.request.urlopen(self.base + "/update/ST-Player-android-0.1.0.apk", timeout=10) as response:
            self.assertEqual(response.headers["Content-Type"], "application/vnd.android.package-archive")
        with open(os.path.join(folder, "ST-Player-0.2.0-macos-arm64.dmg"), "wb") as f:
            f.write(b"DMG!")
        with open(os.path.join(folder, "macos-latest.json"), "wb") as f:
            manifest = json.dumps({
                "version": "0.2.0", "file": "ST-Player-0.2.0-macos-arm64.dmg",
                "size": 4, "sha256": "0" * 64, "notes": "macOS 首发", "date": "2026-12-15",
            })
            f.write(json.dumps({"manifest": manifest, "signature": ""}).encode("utf-8"))
        with urllib.request.urlopen(self.base + "/update/ST-Player-0.2.0-macos-arm64.dmg", timeout=10) as response:
            self.assertEqual(response.headers["Content-Type"], "application/x-apple-diskimage")
            self.assertIn("ST-Player-0.2.0-macos-arm64.dmg", response.headers["Content-Disposition"])
        with urllib.request.urlopen(self.base + "/download", timeout=10) as response:
            html_page = response.read().decode("utf-8")
            self.assertIn("ST-Player-0.2.0-macos-arm64.dmg", html_page)
            self.assertIn("macOS", html_page)
        # 出不了更新目录、不认隐藏文件和子目录、没有的文件
        for bad in ("/update/../secret.txt", "/update/%2e%2e%2fsecret.txt", "/update/..%5csecret.txt",
                    "/update/.hidden", "/update/", "/update/sub/latest.json", "/update/missing.exe"):
            status, result = self.call("GET", bad)
            self.assertEqual(status, 404, bad)

    def test_share_landing_page(self):
        with urllib.request.urlopen(self.base + "/s/abc<script>", timeout=10) as response:
            page = response.read().decode()
        self.assertIn("ST-Player", page)
        self.assertNotIn("<script>", page)  # 编号原样回显前要转义


if __name__ == "__main__":
    unittest.main()
