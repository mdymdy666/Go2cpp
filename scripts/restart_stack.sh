#!/bin/bash
# 一条命令重建/重启 douyin 公网服务栈（WSL 重启或进程丢失后用）。
#
# 用法：bash scripts/restart_stack.sh [--rebuild]
#   --rebuild  先编译 .build-gmp 的 douyin 目标
#
# 组件：MediaMTX(1935/8888/8889/30003) + douyin(30080) + TLS 代理(30081) + 两条 SSH 隧道(30001/30003)
# 配置全部来自仓库（scripts/mediamtx.yml、scripts/douyin-pub.ini），证书来自 /var/tmp/douyin-tls。
#
# 踩过的坑（不要"简化"）：
#   1. 代理的 /whip /whep /hls 前缀必须剥离（scripts/tls_proxy.py 已含）；
#   2. 代理必须强制 Connection: close（keep-alive 复用会串上游）；
#   3. 服务器 30001/30003 可能被旧 sshd 会话占着，先清理再建隧道；
#   4. 证书带 SAN（scripts/gen_public_cert.sh 生成）。
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/.build-gmp/user/modules/app/douyin/douyin"
MTX_BIN="/var/tmp/u17/mediamtx.bin"
CERT_DIR="/var/tmp/douyin-tls"
SERVER="root@8.148.80.173"

if [ "${1:-}" = "--rebuild" ]; then
  cmake --build "$ROOT/.build-gmp" --target douyin -j8 2>&1 | tail -3
fi

mkdir -p /tmp/mediamtx /tmp/douyin-tls
cp -f "$MTX_BIN" /tmp/mediamtx/mediamtx 2>/dev/null && chmod +x /tmp/mediamtx/mediamtx || true
cp -f "$ROOT/scripts/mediamtx.yml" /tmp/mediamtx/mediamtx.yml
cp -f "$ROOT/scripts/douyin-pub.ini" /tmp/douyin-pub.ini
cp -f "$ROOT/scripts/tls_proxy.py" /tmp/douyin-tls/tls_proxy.py
if [ ! -f "$CERT_DIR/cert.pem" ]; then
  bash "$ROOT/scripts/gen_public_cert.sh" 8.148.80.173
fi
cp -f "$CERT_DIR/cert.pem" /tmp/douyin-tls/cert.pem
cp -f "$CERT_DIR/key.pem" /tmp/douyin-tls/key.pem

# 停旧进程（不用 pkill -x）
pgrep -f 'mediamtx /tmp/mediamtx/mediamtx.yml' | xargs -r kill 2>/dev/null || true
pgrep -f 'douyin.*douyin-pub.ini' | xargs -r kill 2>/dev/null || true
pgrep -f 'tls_proxy.py 30081' | xargs -r kill 2>/dev/null || true
sleep 1

setsid nohup /tmp/mediamtx/mediamtx /tmp/mediamtx/mediamtx.yml >/tmp/mediamtx.log 2>&1 </dev/null &
sleep 2
GO2CPP_DEBUG_HTTP_PORT=39115 setsid nohup "$BIN" --serve --config /tmp/douyin-pub.ini \
  >>/tmp/douyin-pub.log 2>&1 </dev/null &
setsid nohup python3 /tmp/douyin-tls/tls_proxy.py 30081 /tmp/douyin-tls/cert.pem \
  /tmp/douyin-tls/key.pem >/tmp/douyin-tls/proxy.log 2>&1 </dev/null &
sleep 4

# 清理服务器残留 sshd 后重建隧道
for port in 30001 30003; do
  holder=$(ssh -o StrictHostKeyChecking=no -o ConnectTimeout=10 "$SERVER" \
    "ss -ltnp | grep ':$port ' | sed -n 's/.*pid=\\([0-9]*\\).*/\\1/p' | head -1" 2>/dev/null \
    | grep -v compressionlevel | tr -d '\r' || true)
  if [ -n "${holder:-}" ]; then
    ssh -o StrictHostKeyChecking=no "$SERVER" "kill -9 $holder 2>/dev/null || true" 2>/dev/null | grep -v compressionlevel || true
  fi
done
pgrep -f 'ssh.*30001' | xargs -r kill 2>/dev/null || true
pgrep -f 'ssh.*30003' | xargs -r kill 2>/dev/null || true
sleep 1
setsid nohup ssh -N -o StrictHostKeyChecking=no -o ExitOnForwardFailure=yes \
  -o ServerAliveInterval=20 -o ServerAliveCountMax=3 \
  -R 0.0.0.0:30001:127.0.0.1:30081 "$SERVER" >/tmp/tunnel-30001.log 2>&1 </dev/null &
setsid nohup ssh -N -o StrictHostKeyChecking=no -o ExitOnForwardFailure=yes \
  -o ServerAliveInterval=20 -o ServerAliveCountMax=3 \
  -R 0.0.0.0:30003:127.0.0.1:30003 "$SERVER" >/tmp/tunnel-30003.log 2>&1 </dev/null &
sleep 4

bash "$ROOT/scripts/verify_stack.sh"
