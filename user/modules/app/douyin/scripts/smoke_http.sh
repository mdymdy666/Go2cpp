#!/usr/bin/env bash
# 抖音 HTTP 冒烟测试（不启动/不关闭服务）。
#
# 前置：服务已启动
#   ./.build-douyin-full/user/modules/app/douyin/douyin --serve \
#       --config user/modules/app/douyin/config.ini
# 用法：
#   bash user/modules/app/douyin/scripts/smoke_http.sh
#   BASE=http://127.0.0.1:30080 bash .../smoke_http.sh
set -euo pipefail

BASE="${BASE:-http://127.0.0.1:30080}"
fail=0

status() { curl -s -o /dev/null -w '%{http_code}' "$BASE$1"; }
ctype()  { curl -s -o /dev/null -w '%{content_type}' "$BASE$1"; }

expect_code() {
  local path="$1" want="$2" got
  got="$(status "$path")"
  if [ "$got" = "$want" ]; then
    printf 'PASS %s %s\n' "$got" "$path"
  else
    printf 'FAIL got=%s want=%s %s\n' "$got" "$want" "$path"
    fail=1
  fi
}

expect_type() {
  local path="$1" want="$2" got
  got="$(ctype "$path")"
  case "$got" in
    "$want"*) printf 'PASS %s %s\n' "$got" "$path" ;;
    *) printf 'FAIL content-type=%s want=%s* %s\n' "$got" "$want" "$path"; fail=1 ;;
  esac
}

echo "== 静态与健康检查 =="
expect_code "/" 200
expect_type "/" "text/html"
expect_code "/static/index.html" 200
expect_type "/static/styles.css" "text/css"
expect_type "/static/app.js" "application/javascript"
expect_code "/healthz" 200
expect_code "/readyz" 200

echo "== JSON API =="
expect_code "/api/feed?limit=60" 200
expect_code "/api/videos/1" 200
expect_code "/api/videos/1/comments?limit=5" 200
expect_code "/api/users/1" 200
expect_code "/api/users/1/stats" 200
expect_code "/api/tags?limit=5" 200
expect_code "/api/notifications?user_id=1" 200

feed="$(curl -s "$BASE/api/feed?limit=60")"
printf '%s' "$feed" | python3 -c '
import json, sys
data = json.load(sys.stdin)
assert data["count"] == 60, data["count"]
assert len(data["items"]) == 60, len(data["items"])
print("PASS feed count=60")
'

stats="$(curl -s "$BASE/api/users/1/stats")"
printf '%s' "$stats" | python3 -c '
import json, sys
data = json.load(sys.stdin)
assert data["videos"] >= 1, data
assert data["followers"] >= 0, data
print("PASS user stats videos=%s followers=%s" % (data["videos"], data["followers"]))
'

notifs="$(curl -s "$BASE/api/notifications?user_id=1&limit=5")"
printf '%s' "$notifs" | python3 -c '
import json, sys
data = json.load(sys.stdin)
assert data["count"] == len(data["items"]), data["count"]
assert data["unread"] >= 0, data
print("PASS notifications count=%s unread=%s" % (data["count"], data["unread"]))
'

routes="$(curl -s "$BASE/api/routes")"
printf '%s' "$routes" | python3 -c '
import json, sys
routes = json.load(sys.stdin)["routes"].strip().splitlines()
assert len(routes) == 15, len(routes)
print("PASS routes=%d" % len(routes))
'

echo "== 媒体（sendfile + Range）=="
expect_code "/media/covers/v001.jpg" 200
expect_type "/media/covers/v001.jpg" "image/jpeg"
range_code="$(curl -s -o /dev/null -w '%{http_code}' -H 'Range: bytes=0-99' "$BASE/media/videos/v001.mp4")"
if [ "$range_code" = "206" ]; then
  echo "PASS 206 /media/videos/v001.mp4（Range）"
else
  echo "FAIL Range got=$range_code want=206"
  fail=1
fi

echo "== 幂等写：点赞 =="
like="$(curl -s -X POST "$BASE/api/videos/1/like?user_id=1")"
printf '%s' "$like" | python3 -c '
import json, sys
data = json.load(sys.stdin)
assert data.get("ok") is True, data
print("PASS like ok=true like_count=%s" % data.get("like_count"))
'

if [ "$fail" -ne 0 ]; then
  echo "结果: FAIL"
  exit 1
fi
echo "结果: PASS（15 条路由 / 3 类静态资源 / Range / 幂等点赞）"
