#!/usr/bin/env bash
# 部署或更新 ST-Player 钥匙服务。在服务器上以 root 运行（带 systemd 和 python3 3.10+ 的 Linux，如 Debian、Ubuntu）：
#   把 server/st_player_server.py 和 server/deploy/ 传到服务器上同一个目录（如 /tmp/st-player-deploy），然后
#   bash /tmp/st-player-deploy/deploy/install.sh
# 第一次部署时用环境变量给出本服务的地址等配置，脚本写进 /etc/st-player/st-player.env；以后更新就不用再给：
#   ST_PLAYER_PUBLIC_URL=https://player.example.com ST_PLAYER_MAIL_FROM='ST-Player <no-reply@mail.example.com>' \
#     bash /tmp/st-player-deploy/deploy/install.sh
# 不给的话先放一份样例配置然后退出，改好了再运行一次。
# 重复运行是安全的：只更新程序文件、服务和定时任务，已有的配置、主密钥、数据库、Resend 密钥都不动。
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
conf=/etc/st-player/st-player.env

# 专用的系统用户：服务只以它的身份运行，碰不到别的东西
id stplayer &>/dev/null || useradd --system --home-dir /var/lib/st-player --shell /usr/sbin/nologin stplayer

install -d -m 755 /opt/st-player
install -m 644 "$here/../st_player_server.py" /opt/st-player/st_player_server.py
install -d -m 700 -o stplayer -g stplayer /var/lib/st-player
# 播放器自动更新的文件（latest.json、安装包）：发布脚本 scripts/publish-update.ps1 往这里传，服务只读
install -d -m 755 -o stplayer -g stplayer /var/lib/st-player/update
install -d -m 700 /etc/st-player

# 配置：每个部署都不一样（地址、发件人、真实 IP 从哪个请求头取），单独放一个文件，更新程序时不覆盖
if [ ! -s "$conf" ]; then
    if [ -z "${ST_PLAYER_PUBLIC_URL:-}" ]; then
        install -m 600 "$here/st-player.env.example" "$conf"
        echo "已放了一份样例配置 $conf：改好里面的地址（ST_PLAYER_PUBLIC_URL 等）后再运行一次本脚本" >&2
        exit 1
    fi
    (
        umask 077
        cat > "$conf" <<EOF
# ST-Player 钥匙服务的配置，各项的说明见 server/deploy/st-player.env.example。改完 systemctl restart st-player
ST_PLAYER_PUBLIC_URL=${ST_PLAYER_PUBLIC_URL}
ST_PLAYER_MAIL_FROM="${ST_PLAYER_MAIL_FROM:-}"
ST_PLAYER_IP_HEADER=${ST_PLAYER_IP_HEADER:-X-Forwarded-For}
ST_PLAYER_SOURCE_URL=${ST_PLAYER_SOURCE_URL:-}
ST_PLAYER_HOST=127.0.0.1
ST_PLAYER_PORT=${ST_PLAYER_PORT:-8600}
EOF
    )
    echo "已生成配置 $conf"
fi
if grep -q '^ST_PLAYER_PUBLIC_URL=.*example\.com' "$conf"; then
    echo "$conf 里的 ST_PLAYER_PUBLIC_URL 还是样例地址，请改成自己的再运行" >&2
    exit 1
fi

# 主密钥：只在第一次部署时生成。丢了它，所有加密文件都再也打不开 —— 一定要另外备份一份
if [ ! -s /etc/st-player/master.key ]; then
    head -c 32 /dev/urandom > /etc/st-player/master.key
    chmod 600 /etc/st-player/master.key
    echo "已生成主密钥 /etc/st-player/master.key，请马上离线备份（丢了所有加密文件都打不开）"
fi
# Resend 密钥由管理员自己放进来；还没放时先放一个空文件，服务照常启动，只是暂时不能发验证码
[ -e /etc/st-player/resend.key ] || install -m 600 /dev/null /etc/st-player/resend.key

install -m 644 "$here/st-player.service" /etc/systemd/system/st-player.service

# 定时任务：每天 03:17 在线备份数据库到 /var/backups/st-player（留 14 份），再清理过期数据（以服务的用户身份）
cat > /etc/cron.d/st-player <<'EOF'
# ST-Player 钥匙服务的定时任务，由 install.sh 生成（重新运行会覆盖）
17 3 * * * root ST_PLAYER_DB=/var/lib/st-player/st-player.db /usr/bin/python3 /opt/st-player/st_player_server.py backup --to /var/backups/st-player --keep 14 >/dev/null 2>&1; runuser -u stplayer -- env ST_PLAYER_DB=/var/lib/st-player/st-player.db /usr/bin/python3 /opt/st-player/st_player_server.py prune >/dev/null 2>&1
EOF
chmod 644 /etc/cron.d/st-player
rm -f /etc/cron.d/st-player-backup  # 早先版本的脚本建的，只做备份；现在合并进上面那个

systemctl daemon-reload
systemctl enable --quiet st-player
systemctl restart st-player
port="$(sed -n 's/^ST_PLAYER_PORT=//p' "$conf" | tr -d '"' | tail -n 1)"
port="${port:-8600}"
for _ in $(seq 1 20); do
    if curl -fsS "http://127.0.0.1:$port/api/v1/health" >/dev/null 2>&1; then
        break
    fi
    sleep 0.5
done
systemctl --no-pager --lines=8 status st-player || true
echo "健康检查：$(curl -fsS "http://127.0.0.1:$port/api/v1/health")"
