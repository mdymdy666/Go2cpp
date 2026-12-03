#!/bin/bash
# 服务栈冒烟：本地/公网 关键端点 + 组件进程 + 端口。任一失败返回非零。
set -u
PUB="https://8.148.80.173:30001"
fail=0
chk() { # chk <名称> <期望> <实际>
  if [ "$2" = "$3" ]; then echo "OK   $1 = $3"; else echo "FAIL $1 = $3 (want $2)"; fail=1; fi
}

chk "local healthz"  200 "$(curl -s -o /dev/null -w '%{http_code}' --max-time 5 http://127.0.0.1:30080/healthz)"
chk "local debug"    200 "$(curl -s -o /dev/null -w '%{http_code}' --max-time 5 http://127.0.0.1:39115/debug/scheduler)"
chk "public healthz" 200 "$(curl -sk -o /dev/null -w '%{http_code}' --max-time 10 "$PUB/healthz")"
chk "public index"   200 "$(curl -sk -o /dev/null -w '%{http_code}' --max-time 10 "$PUB/")"
chk "public app.js"  200 "$(curl -sk -o /dev/null -w '%{http_code}' --max-time 10 "$PUB/static/app.js")"
chk "whip route"     405 "$(curl -sk -o /dev/null -w '%{http_code}' --max-time 10 "$PUB/whip/live/demo/whip")"
chk "whep route"     405 "$(curl -sk -o /dev/null -w '%{http_code}' --max-time 10 "$PUB/whep/live/demo/whep")"

for port in 30080 30081 8888 8889 30003 1935; do
  if ss -ltn | grep -q ":$port "; then echo "OK   port $port"; else echo "FAIL port $port"; fail=1; fi
done
for pat in 'douyin.*douyin-pub.ini' 'tls_proxy.py 30081' 'ssh.*30001' 'ssh.*30003'; do
  if pgrep -f "$pat" >/dev/null; then echo "OK   proc $pat"; else echo "FAIL proc $pat"; fail=1; fi
done

if [ "$fail" -eq 0 ]; then echo "STACK OK"; else echo "STACK FAIL"; fi
exit "$fail"
