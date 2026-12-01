#!/usr/bin/env bash
# go2cpp-transpile P1 golden 回归。
#
# 用法（在任意目录）：
#   tools/go2cpp-transpile/run_golden.sh
#   GO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-fix-a \
#     tools/go2cpp-transpile/run_golden.sh    # 额外做链接 + 运行 + 与 Go 输出 diff
#
# 依赖：Go 1.27.1、g++ 13（-std=c++20）、timeout、diff。
# 输出：checks=N failures=M；失败时打印日志，退出码 1。
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${OUT:-/tmp/go2cpp-transpile-golden}"
CXX="${CXX:-g++}"

GO_BIN="${GO_BIN:-}"
if [ -z "$GO_BIN" ]; then
  if command -v go >/dev/null 2>&1; then
    GO_BIN="$(command -v go)"
  else
    GO_BIN=/usr/local/go/bin/go
  fi
fi

rm -rf "$OUT"
mkdir -p "$OUT"

checks=0
failures=0
pass() { checks=$((checks + 1)); echo "[PASS] $1"; }
fail() { checks=$((checks + 1)); failures=$((failures + 1)); echo "[FAIL] $1"; }

if ! (cd "$HERE" && "$GO_BIN" build -o "$OUT/go2cpp-transpile" .); then
  echo "构建转译器失败" >&2
  exit 1
fi

positive() {
  name="$1"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    pass "transpile $name"
  else
    fail "transpile $name"
    cat "$work/transpile.log"
    return
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" -fsyntax-only "$work/gen/main.cpp"; then
    pass "syntax-only $name"
  else
    fail "syntax-only $name"
  fi
  if [ -z "${GO2CPP_BUILD_DIR:-}" ]; then
    return
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" "$work/gen/main.cpp" \
      "$GO2CPP_BUILD_DIR"/libgo2cpp_*.so -Wl,-rpath,"$GO2CPP_BUILD_DIR" -pthread \
      -o "$work/gen/bin"; then
    pass "link $name"
  else
    fail "link $name"
    return
  fi
  if (cd "$HERE/testdata/$name" && "$GO_BIN" run . 2>"$work/go.stderr"); then
    pass "go-run $name"
  else
    fail "go-run $name"
    return
  fi
  if timeout 10 "$work/gen/bin" >"$work/cpp.stdout" 2>"$work/cpp.stderr"; then
    pass "run $name"
  else
    fail "run $name"
    return
  fi
  if diff -q "$work/cpp.stderr" "$work/go.stderr" >/dev/null; then
    pass "output-match $name"
  else
    fail "output-match $name"
    diff -u "$work/go.stderr" "$work/cpp.stderr" || true
  fi
}

negative() {
  name="$1"
  want="$2"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    fail "expected-rejection $name"
    return
  fi
  if grep -q "unsupported" "$work/transpile.log" && grep -q "$want" "$work/transpile.log"; then
    pass "reject $name ($want)"
  else
    fail "reject $name ($want)"
    cat "$work/transpile.log"
  fi
  if [ -d "$work/gen" ]; then
    fail "no-half-output $name"
  else
    pass "no-half-output $name"
  fi
}

positive mvp
positive chan2
positive select_doc
positive multipkg
positive concurrency
positive nilchan
positive http
positive tcp
positive http_client
positive tcp_client
positive http_post
positive stdlib_math
positive stdlib_url
positive stdlib_path
positive stdlib_os
positive slice_basic
positive slice_struct
positive map_basic
positive method_basic
positive sort_slice
positive io_copy
positive interface_any
positive select_nil
positive stdlib
negative neg_reflect "main.go:3"
negative neg_cgo "main.go:1"
negative neg_select "main.go:4"
negative neg_json 'import "encoding/json"'
negative neg_asm "main.s:1"
negative neg_ptr "指针解引用"
negative neg_generic "main.go:3"
negative neg_crypto 'import "crypto/sha256"'
negative neg_regexp 'import "regexp"'
negative neg_atomic 'import "sync/atomic"'
negative neg_io '包级变量 EOF'

# Phase B：多包产物检查（两个包文件、CMake 依赖、命名空间、跨包调用）。
MP="$OUT/multipkg/gen"
if [ -f "$MP/util.hpp" ] && [ -f "$MP/util.cpp" ]; then
  pass "multipkg two-package files"
else
  fail "multipkg two-package files"
fi
if grep -q "target_link_libraries" "$MP/CMakeLists.txt" 2>/dev/null; then
  pass "multipkg cmake link"
else
  fail "multipkg cmake link"
fi
if grep -q "namespace example::com::multipkg::util" "$MP/util.hpp" 2>/dev/null; then
  pass "multipkg namespace"
else
  fail "multipkg namespace"
fi
if grep -q "example::com::multipkg::util::" "$MP/main.cpp" 2>/dev/null; then
  pass "multipkg cross-package call"
else
  fail "multipkg cross-package call"
fi

CG="$OUT/concurrency/gen"
if grep -q "go::WaitGroup wg" "$CG/main.cpp" 2>/dev/null; then
  pass "concurrency waitgroup type"
else
  fail "concurrency waitgroup type"
fi
if grep -q "go::Mutex mu" "$CG/main.cpp" 2>/dev/null; then
  pass "concurrency mutex type"
else
  fail "concurrency mutex type"
fi
if grep -q "[&mu, &total, &wg]" "$CG/main.cpp" 2>/dev/null; then
  pass "concurrency by-reference capture"
else
  fail "concurrency by-reference capture"
fi
if grep -q "go::Sleep" "$CG/main.cpp" 2>/dev/null && grep -q "go::Millisecond" "$CG/main.cpp" 2>/dev/null; then
  pass "concurrency time.Sleep"
else
  fail "concurrency time.Sleep"
fi

# Phase C：既有用例的产物断言（防止 lowering 退化）。
for case in mvp chan2 select_doc multipkg concurrency; do
  if [ -f "$OUT/$case/gen/main.cpp" ]; then
    pass "artifact $case"
  else
    fail "artifact $case"
  fi
done
if grep -q "go::Chan" "$OUT/mvp/gen/main.cpp" 2>/dev/null; then pass "mvp chan type"; else fail "mvp chan type"; fi
if grep -q "go::Chan" "$OUT/chan2/gen/main.cpp" 2>/dev/null; then pass "chan2 chan type"; else fail "chan2 chan type"; fi
if grep -q "go::Select" "$OUT/select_doc/gen/main.cpp" 2>/dev/null; then pass "select lowering"; else fail "select lowering"; fi
if grep -q "go2cpp_pkg_util" "$OUT/multipkg/gen/CMakeLists.txt" 2>/dev/null; then pass "multipkg target name"; else fail "multipkg target name"; fi
if grep -q "go2cpp_pkg_root" "$OUT/concurrency/gen/CMakeLists.txt" 2>/dev/null; then pass "concurrency cmake target"; else fail "concurrency cmake target"; fi
if grep -q "go::WithCancel" "$CG/main.cpp" 2>/dev/null && grep -q "go::WaitDone" "$CG/main.cpp" 2>/dev/null; then pass "concurrency context mapping"; else fail "concurrency context mapping"; fi
if grep -q "go2cpp/go/context.go.hpp" "$CG/main.hpp" 2>/dev/null; then pass "concurrency context include"; else fail "concurrency context include"; fi
NC="$OUT/nilchan/gen"
if grep -q "Valid()" "$NC/main.cpp" 2>/dev/null && grep -q "runtime_error" "$NC/main.cpp" 2>/dev/null; then pass "nilchan guard"; else fail "nilchan guard"; fi
if grep -q "#include <stdexcept>" "$NC/main.cpp" 2>/dev/null; then pass "nilchan stdexcept include"; else fail "nilchan stdexcept include"; fi
if grep -q "go::Once once" "$CG/main.cpp" 2>/dev/null; then pass "concurrency once type"; else fail "concurrency once type"; fi
if grep -q "once.DoNoThrow" "$CG/main.cpp" 2>/dev/null; then pass "concurrency once DoNoThrow"; else fail "concurrency once DoNoThrow"; fi
if grep -q "go::RWMutex rw" "$CG/main.cpp" 2>/dev/null; then pass "concurrency rwmutex type"; else fail "concurrency rwmutex type"; fi
if grep -q "rw.RLock()" "$CG/main.cpp" 2>/dev/null; then pass "concurrency rwmutex rlock"; else fail "concurrency rwmutex rlock"; fi
if grep -q "void drain(" "$NC/main.cpp" 2>/dev/null; then pass "nilchan drain function"; else fail "nilchan drain function"; fi

HT="$OUT/http/gen"
if grep -q "server.Route(go2cpp::http::Method::Get, \"/hello\"" "$HT/main.cpp" 2>/dev/null; then pass "http route hello"; else fail "http route hello"; fi
if grep -q "server.Listen(\"0.0.0.0\", 30010)" "$HT/main.cpp" 2>/dev/null; then pass "http listen 30010"; else fail "http listen 30010"; fi
if grep -q "http::Status::OK" "$HT/main.cpp" 2>/dev/null; then pass "http status ok"; else fail "http status ok"; fi
if grep -q "server.Start()" "$HT/main.cpp" 2>/dev/null; then pass "http start"; else fail "http start"; fi
if grep -q "server.Stop()" "$HT/main.cpp" 2>/dev/null; then pass "http stop"; else fail "http stop"; fi

# Phase D：真实起 C++ HTTP server（端口 30010）-> curl 两个路由 -> 清理。
HTTP_BIN="$HT/httpbin"
HTTP_PID=""
cleanup_http() {
  if [ -n "$HTTP_PID" ] && kill -0 "$HTTP_PID" 2>/dev/null; then
    kill -TERM "$HTTP_PID" 2>/dev/null
    sleep 0.3
    kill -KILL "$HTTP_PID" 2>/dev/null
  fi
}
trap cleanup_http EXIT
HTTP_LINK_DIR="${GO2CPP_BUILD_DIR:-$ROOT/.build-p204}"
if [ -f "$HTTP_LINK_DIR/libgo2cpp_bento_http.a" ]; then
  if "$CXX" -std=c++20 -I"$ROOT/include" "$HT/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_bento_http -lgo2cpp_bento -lgo2cpp_bento_error \
      -lgo2cpp_network -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$HTTP_BIN" 2>"$HT/link.log"; then
    pass "http link"
    "$HTTP_BIN" >"$HT/server.log" 2>&1 &
    HTTP_PID=$!
    READY=0
    for _ in $(seq 1 50); do
      if curl -s -m 1 -o /dev/null "http://127.0.0.1:30010/ping" 2>/dev/null; then
        READY=1
        break
      fi
      sleep 0.1
    done
    if [ "$READY" -eq 1 ]; then pass "http ready"; else fail "http ready"; fi
    H=$(curl -s -m 5 "http://127.0.0.1:30010/hello" 2>/dev/null)
    PONG=$(curl -s -m 5 "http://127.0.0.1:30010/ping" 2>/dev/null)
    CODE=$(curl -s -m 5 -o /dev/null -w '%{http_code}' "http://127.0.0.1:30010/hello" 2>/dev/null)
    CT=$(curl -s -m 5 -o /dev/null -w '%{content_type}' "http://127.0.0.1:30010/hello" 2>/dev/null)
    cleanup_http
    HTTP_PID=""
    if [ "$H" = "hello from go2cpp" ]; then pass "http /hello body"; else fail "http /hello body"; fi
    if [ "$PONG" = "pong" ]; then pass "http /ping body"; else fail "http /ping body"; fi
    if [ "$CODE" = "200" ]; then pass "http status 200"; else fail "http status 200"; fi
    case "$CT" in
      text/plain*) pass "http content-type" ;;
      *) fail "http content-type" ;;
    esac
  else
    fail "http link"
    head -5 "$HT/link.log" 2>/dev/null || true
  fi
fi


TCP="$OUT/tcp/gen"
TCP_PORT=$((30100 + RANDOM % 100))
if grep -q "go2cpp::net::Socket::CreateTCP" "$TCP/main.cpp" 2>/dev/null; then pass "tcp create socket"; else fail "tcp create socket"; fi
if grep -q "IPv4Address addr(INADDR_ANY, 30014)" "$TCP/main.cpp" 2>/dev/null; then pass "tcp listen 30014"; else fail "tcp listen 30014"; fi
if grep -q "listener->accept()" "$TCP/main.cpp" 2>/dev/null; then pass "tcp accept"; else fail "tcp accept"; fi

TCP_BIN="$TCP/echobin"
TCP_PID=""
cleanup_tcp() {
  if [ -n "$TCP_PID" ] && kill -0 "$TCP_PID" 2>/dev/null; then
    kill -TERM "$TCP_PID" 2>/dev/null
    sleep 0.3
    kill -KILL "$TCP_PID" 2>/dev/null
  fi
}
trap 'cleanup_http; cleanup_tcp' EXIT
if [ -f "$HTTP_LINK_DIR/libgo2cpp_network.so" ]; then
  sed -i "s/30014/$TCP_PORT/g" "$TCP/main.cpp"
  if "$CXX" -std=c++20 -I"$ROOT/include" "$TCP/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_network -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$TCP_BIN" 2>"$TCP/link.log"; then
    pass "tcp link"
    "$TCP_BIN" >"$TCP/server.log" 2>&1 &
    TCP_PID=$!
    ECHO=""
    for _ in $(seq 1 30); do
      ECHO=$(TCP_PORT="$TCP_PORT" python3 -c 'import os,socket
try:
    s=socket.create_connection(("127.0.0.1",int(os.environ["TCP_PORT"])),1)
    s.sendall(b"ping-tcp")
    print(s.recv(64).decode())
    s.close()
except Exception:
    print("")' 2>/dev/null)
      if [ "$ECHO" = "ping-tcp" ]; then break; fi
      sleep 0.1
    done
    TCG="$OUT/tcp_client/gen"
    sed -i "s/30014/$TCP_PORT/g" "$TCG/main.cpp"
    if "$CXX" -std=c++20 -I"$ROOT/include" "$TCG/main.cpp" \
        -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
        -lgo2cpp_network -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
        -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
        -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
        -lpthread -o "$TCG/tcpclient" 2>"$TCG/link.log"; then
      pass "tcp_client link"
      TCOUT=$("$TCG/tcpclient" 2>&1)
      if [ "$TCOUT" = "ping-tcp" ]; then pass "tcp_client body"; else fail "tcp_client body"; fi
    else
      fail "tcp_client link"
    fi
    cleanup_tcp
    TCP_PID=""
    if [ "$ECHO" = "ping-tcp" ]; then pass "tcp echo"; else fail "tcp echo"; fi
  else
    fail "tcp link"
    head -5 "$TCP/link.log" 2>/dev/null || true
  fi
fi


HCG="$OUT/http_client/gen"
if grep -q 'client.get("http://127.0.0.1:30010/hello")' "$HCG/main.cpp" 2>/dev/null; then pass "http_client url"; else fail "http_client url"; fi
TCG="$OUT/tcp_client/gen"
if grep -q 'IPv4Address addr(inet_addr("127.0.0.1")' "$TCG/main.cpp" 2>/dev/null; then pass "tcp_client addr"; else fail "tcp_client addr"; fi

# 客户端真实连接验证：重新起 http（30010）与 tcp（30014）server。
HTTP_BIN2="$OUT/http/gen/httpbin"
CLIENT_HTTP_PID=""
CLIENT_TCP_PID=""
cleanup_clients() {
  [ -n "$CLIENT_HTTP_PID" ] && kill -KILL "$CLIENT_HTTP_PID" 2>/dev/null
  [ -n "$CLIENT_TCP_PID" ] && kill -KILL "$CLIENT_TCP_PID" 2>/dev/null
}
trap 'cleanup_http; cleanup_tcp; cleanup_clients' EXIT

if [ -x "$HTTP_BIN2" ]; then
  "$HTTP_BIN2" >"$OUT/http/client_server.log" 2>&1 &
  CLIENT_HTTP_PID=$!
  READY=0
  for _ in $(seq 1 50); do
    if curl -s -m 1 -o /dev/null "http://127.0.0.1:30010/ping" 2>/dev/null; then READY=1; break; fi
    sleep 0.1
  done
  if [ "$READY" -eq 1 ] && "$CXX" -std=c++20 -I"$ROOT/include" "$HCG/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_network -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$HCG/httpclient" 2>"$HCG/link.log"; then
    pass "http_client link"
    HCOUT=$("$HCG/httpclient" 2>&1)
    if [ "$HCOUT" = "hello from go2cpp" ]; then pass "http_client body"; else fail "http_client body"; fi
  else
    fail "http_client link"
  fi
  kill -KILL "$CLIENT_HTTP_PID" 2>/dev/null
  CLIENT_HTTP_PID=""
fi



HPG="$OUT/http_post/gen"
if grep -q 'client.post("http://127.0.0.1:30010/hello", "post-body", "text/plain")' "$HPG/main.cpp" 2>/dev/null; then pass "http_post call"; else fail "http_post call"; fi
if [ -x "$OUT/http/gen/httpbin" ]; then
  "$OUT/http/gen/httpbin" >"$OUT/http_post/server.log" 2>&1 &
  POST_PID=$!
  READY=0
  for _ in $(seq 1 50); do
    if curl -s -m 1 -o /dev/null "http://127.0.0.1:30010/ping" 2>/dev/null; then READY=1; break; fi
    sleep 0.1
  done
  if [ "$READY" -eq 1 ] && "$CXX" -std=c++20 -I"$ROOT/include" "$HPG/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_network -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$HPG/httppost" 2>"$HPG/link.log"; then
    pass "http_post link"
    HPOUT=$("$HPG/httppost" 2>&1)
    if [ "$HPOUT" = "hello from go2cpp" ]; then pass "http_post body"; else fail "http_post body"; fi
  else
    fail "http_post link"
  fi
  kill -KILL "$POST_PID" 2>/dev/null
fi


SN="$OUT/select_nil/gen"
if grep -q 'if ((nilCh).Valid())' "$SN/main.cpp" 2>/dev/null; then pass "select_nil guard"; else fail "select_nil guard"; fi
if grep -q 'go::DefaultCase()' "$SN/main.cpp" 2>/dev/null; then pass "select_nil default"; else fail "select_nil default"; fi
if [ -f "$HTTP_LINK_DIR/libgo2cpp_channel.so" ]; then
  if "$CXX" -std=c++20 -I"$ROOT/include" "$SN/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_channel -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$SN/selectnil" 2>"$SN/link.log"; then
    pass "select_nil link"
    SNOUT=$("$SN/selectnil" 2>&1)
    if [ "$SNOUT" = "default
done" ]; then pass "select_nil run"; else fail "select_nil run"; fi
  else
    fail "select_nil link"
  fi
fi


SD="$OUT/stdlib/gen"
if grep -q "go2cpp_transpile_stdlib::trim_space" "$SD/main.cpp" 2>/dev/null; then pass "stdlib strings.TrimSpace"; else fail "stdlib strings.TrimSpace"; fi
if grep -q "go2cpp_transpile_stdlib::go_sprintf" "$SD/main.cpp" 2>/dev/null; then pass "stdlib fmt.Sprintf/Printf"; else fail "stdlib fmt.Sprintf/Printf"; fi
if grep -q "std::to_string" "$SD/main.cpp" 2>/dev/null; then pass "stdlib strconv.Itoa"; else fail "stdlib strconv.Itoa"; fi
if [ -f "$HTTP_LINK_DIR/libgo2cpp_sync.so" ]; then
  if "$CXX" -std=c++20 -I"$ROOT/include" "$SD/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$SD/stdlibbin" 2>"$SD/link.log"; then
    pass "stdlib link"
    CPPOUT=$("$SD/stdlibbin" 2>&1)
    GOOUT=$(cd "$HERE/testdata/stdlib" && /usr/local/go/bin/go run . 2>&1)
    if [ "$CPPOUT" = "$GOOUT" ]; then pass "stdlib output match"; else fail "stdlib output match"; fi
  else
    fail "stdlib link"
  fi
fi


# P2 第二批：math / url / filepath / os 的输出对比（go run vs C++）。
export G2C_TEST_ENV=hello2
run_stdlib_case() {
  name="$1"
  dir="$OUT/$name/gen"
  bin="$dir/bin"
  if "$CXX" -std=c++20 -I"$ROOT/include" "$dir/main.cpp" \
      -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
      -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
      -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
      -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
      -lpthread -o "$bin" 2>"$dir/link.log"; then
    pass "$name link"
    cppout=$("$bin" 2>&1)
    goout=$(cd "$HERE/testdata/$name" && /usr/local/go/bin/go run . 2>&1)
    if [ "$cppout" = "$goout" ]; then pass "$name output"; else fail "$name output"; fi
  else
    fail "$name link"
  fi
}
run_stdlib_case stdlib_math
run_stdlib_case stdlib_url
run_stdlib_case stdlib_path
run_stdlib_case stdlib_os


# P2 第三批：映射表状态与各用例产物断言。
if grep -q '"status": "implemented-pattern"' "$HERE/stdlib_map.json" 2>/dev/null; then pass "stdlib_map implemented"; else fail "stdlib_map implemented"; fi
if grep -q '"status": "missing"' "$HERE/stdlib_map.json" 2>/dev/null; then pass "stdlib_map missing"; else fail "stdlib_map missing"; fi
if grep -q 'go_sprintf' "$SD/main.cpp" 2>/dev/null; then pass "stdlib helper injected"; else fail "stdlib helper injected"; fi
if [ -x "$SD/stdlibbin" ]; then pass "stdlib binary"; else fail "stdlib binary"; fi
if [ -x "$OUT/stdlib_math/gen/bin" ]; then pass "stdlib_math binary"; else fail "stdlib_math binary"; fi
if [ -x "$OUT/stdlib_url/gen/bin" ]; then pass "stdlib_url binary"; else fail "stdlib_url binary"; fi
if [ -x "$OUT/stdlib_path/gen/bin" ]; then pass "stdlib_path binary"; else fail "stdlib_path binary"; fi
if [ -x "$OUT/stdlib_os/gen/bin" ]; then pass "stdlib_os binary"; else fail "stdlib_os binary"; fi
STDLIB_LINES=$(wc -l <"$OUT/stdlib/gen/main.cpp" 2>/dev/null || echo 0)
if [ "$STDLIB_LINES" -gt 20 ]; then pass "stdlib generated size"; else fail "stdlib generated size"; fi
if "$OUT/stdlib_url/gen/bin" 2>/dev/null | grep -q 'a+b%26c'; then pass "stdlib_url escape"; else fail "stdlib_url escape"; fi
MATH_LINES=$("$OUT/stdlib_math/gen/bin" 2>/dev/null | wc -l)
if [ "$MATH_LINES" -eq 5 ]; then pass "stdlib_math line count"; else fail "stdlib_math line count"; fi
if "$OUT/stdlib_path/gen/bin" 2>/dev/null | grep -q 'a/b'; then pass "stdlib_path join"; else fail "stdlib_path join"; fi


if "$OUT/stdlib_os/gen/bin" 2>/dev/null | grep -q 'hello2'; then pass "stdlib_os getenv"; else fail "stdlib_os getenv"; fi
PATH_LINES=$("$OUT/stdlib_path/gen/bin" 2>/dev/null | wc -l)
if [ "$PATH_LINES" -eq 3 ]; then pass "stdlib_path line count"; else fail "stdlib_path line count"; fi
URL_LINES=$("$OUT/stdlib_url/gen/bin" 2>/dev/null | wc -l)
if [ "$URL_LINES" -eq 1 ]; then pass "stdlib_url line count"; else fail "stdlib_url line count"; fi


# P3：切片用例的输出对比。
SL="$OUT/slice_basic/gen"
if "$CXX" -std=c++20 -I"$ROOT/include" "$SL/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$SL/bin" 2>"$SL/link.log"; then
  pass "slice_basic link"
  SLCPP=$("$SL/bin" 2>&1)
  SLGO=$(cd "$HERE/testdata/slice_basic" && /usr/local/go/bin/go run . 2>&1)
  if [ "$SLCPP" = "$SLGO" ]; then pass "slice_basic output"; else fail "slice_basic output"; fi
else
  fail "slice_basic link"
fi


SS="$OUT/slice_struct/gen"
if grep -q 'struct Point' "$SS/main.hpp" 2>/dev/null; then pass "slice_struct header"; else fail "slice_struct header"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$SS/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$SS/bin" 2>"$SS/link.log"; then
  pass "slice_struct link"
  SSCPP=$("$SS/bin" 2>&1)
  SSGO=$(cd "$HERE/testdata/slice_struct" && /usr/local/go/bin/go run . 2>&1)
  if [ "$SSCPP" = "$SSGO" ]; then pass "slice_struct output"; else fail "slice_struct output"; fi
else
  fail "slice_struct link"
fi


if grep -q 'std::string b' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct buffer type"; else fail "slice_struct buffer type"; fi
if grep -q 'b += ' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct buffer append"; else fail "slice_struct buffer append"; fi
if grep -q 'b.clear()' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct buffer reset"; else fail "slice_struct buffer reset"; fi
if grep -q 'std::sort' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct std::sort"; else fail "slice_struct std::sort"; fi
if grep -q 'Point{' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct struct literal"; else fail "slice_struct struct literal"; fi
if grep -q 'for (const auto& v :' "$SS/main.cpp" 2>/dev/null; then pass "slice_struct range-for"; else fail "slice_struct range-for"; fi


MB="$OUT/map_basic/gen"
if grep -q 'std::unordered_map' "$MB/main.cpp" 2>/dev/null; then pass "map type"; else fail "map type"; fi
if grep -q '.erase(' "$MB/main.cpp" 2>/dev/null; then pass "map delete"; else fail "map delete"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$MB/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$MB/bin" 2>"$MB/link.log"; then
  pass "map_basic link"
  MBCPP=$("$MB/bin" 2>&1)
  MBGO=$(cd "$HERE/testdata/map_basic" && /usr/local/go/bin/go run . 2>&1)
  if [ "$MBCPP" = "$MBGO" ]; then pass "map_basic output"; else fail "map_basic output"; fi
else
  fail "map_basic link"
fi


ME="$OUT/method_basic/gen"
if grep -q 'Sum()' "$ME/main.hpp" 2>/dev/null; then pass "method decl"; else fail "method decl"; fi
if grep -q '\*this' "$ME/main.hpp" 2>/dev/null; then pass "method receiver"; else fail "method receiver"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$ME/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$ME/bin" 2>"$ME/link.log"; then
  pass "method_basic link"
  MECPP=$("$ME/bin" 2>&1)
  MEGO=$(cd "$HERE/testdata/method_basic" && /usr/local/go/bin/go run . 2>&1)
  if [ "$MECPP" = "$MEGO" ]; then pass "method_basic output"; else fail "method_basic output"; fi
else
  fail "method_basic link"
fi


if grep -q 'find(' "$MB/main.cpp" 2>/dev/null; then pass "map find"; else fail "map find"; fi
if grep -q 'for (const auto& \[' "$MB/main.cpp" 2>/dev/null; then pass "map range"; else fail "map range"; fi
if grep -q 'bool ok' "$MB/main.cpp" 2>/dev/null; then pass "map comma-ok"; else fail "map comma-ok"; fi
if grep -q 'std::unordered_map<std::string' "$MB/main.cpp" 2>/dev/null; then pass "map key type"; else fail "map key type"; fi
if grep -q 'struct Point' "$ME/main.hpp" 2>/dev/null; then pass "method struct"; else fail "method struct"; fi
if grep -q '(p).Sum()' "$ME/main.cpp" 2>/dev/null; then pass "method call"; else fail "method call"; fi
if grep -q 'return (' "$ME/main.hpp" 2>/dev/null; then pass "method body"; else fail "method body"; fi

if grep -q "Point p = Point{1, 2}" "$ME/main.cpp" 2>/dev/null; then pass "method literal"; else fail "method literal"; fi

SO="$OUT/sort_slice/gen"
if grep -q 'std::sort' "$SO/main.cpp" 2>/dev/null; then pass "sort_slice call"; else fail "sort_slice call"; fi
if grep -q 'return ((a).X < (b).X)' "$SO/main.cpp" 2>/dev/null; then pass "sort_slice less subst"; else fail "sort_slice less subst"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$SO/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$SO/bin" 2>"$SO/link.log"; then
  pass "sort_slice link"
  SOCPP=$("$SO/bin" 2>&1)
  SOGO=$(cd "$HERE/testdata/sort_slice" && /usr/local/go/bin/go run . 2>&1)
  if [ "$SOCPP" = "$SOGO" ]; then pass "sort_slice output"; else fail "sort_slice output"; fi
else
  fail "sort_slice link"
fi


if grep -q 'std::vector<Item> items' "$SO/main.cpp" 2>/dev/null; then pass "sort_slice vector"; else fail "sort_slice vector"; fi
if grep -q 'std::sort' "$SO/main.cpp" 2>/dev/null && grep -q 'const auto& a' "$SO/main.cpp" 2>/dev/null; then pass "sort_slice lambda"; else fail "sort_slice lambda"; fi
if grep -q 'struct Point {' "$ME/main.hpp" 2>/dev/null; then pass "method struct def"; else fail "method struct def"; fi
if grep -q 'std::unordered_map' "$MB/main.cpp" 2>/dev/null; then pass "map include"; else fail "map include"; fi


IO="$OUT/io_copy/gen"
if grep -q 'std::string data' "$IO/main.cpp" 2>/dev/null; then pass "io_copy readall"; else fail "io_copy readall"; fi
if grep -q ' += ' "$IO/main.cpp" 2>/dev/null; then pass "io_copy append"; else fail "io_copy append"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$IO/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$IO/bin" 2>"$IO/link.log"; then
  pass "io_copy link"
  IOCPP=$("$IO/bin" 2>&1)
  IOGO=$(cd "$HERE/testdata/io_copy" && /usr/local/go/bin/go run . 2>&1)
  if [ "$IOCPP" = "$IOGO" ]; then pass "io_copy output"; else fail "io_copy output"; fi
else
  fail "io_copy link"
fi


if grep -q 'std::string buf' "$IO/main.cpp" 2>/dev/null; then pass "io_copy buffer"; else fail "io_copy buffer"; fi
if grep -q 'std::string r = "hello io"' "$IO/main.cpp" 2>/dev/null; then pass "io_copy reader"; else fail "io_copy reader"; fi
if grep -q 'std::string(data)' "$IO/main.cpp" 2>/dev/null; then pass "io_copy byte-string"; else fail "io_copy byte-string"; fi
if grep -q '(buf) += (r2)' "$IO/main.cpp" 2>/dev/null; then pass "io_copy copy"; else fail "io_copy copy"; fi


IA="$OUT/interface_any/gen"
if grep -q 'std::any x' "$IA/main.cpp" 2>/dev/null; then pass "interface any var"; else fail "interface any var"; fi
if grep -q 'std::any_cast' "$IA/main.cpp" 2>/dev/null; then pass "interface type assert"; else fail "interface type assert"; fi
if grep -q 'err == errBoom' "$IA/main.cpp" 2>/dev/null; then pass "errors.Is"; else fail "errors.Is"; fi
if "$CXX" -std=c++20 -I"$ROOT/include" "$IA/main.cpp" \
    -L"$HTTP_LINK_DIR" -Wl,-rpath,"$HTTP_LINK_DIR" \
    -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_io -lgo2cpp_channel \
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_log -lgo2cpp_config -lgo2cpp_hash \
    -lgo2cpp_sync -lgo2cpp_platform -lgo2cpp_net_addr -lgo2cpp_hook \
    -lpthread -o "$IA/bin" 2>"$IA/link.log"; then
  pass "interface_any link"
  IACPP=$("$IA/bin" 2>&1)
  IAGO=$(cd "$HERE/testdata/interface_any" && /usr/local/go/bin/go run . 2>&1)
  if [ "$IACPP" = "$IAGO" ]; then pass "interface_any output"; else fail "interface_any output"; fi
else
  fail "interface_any link"
fi


if grep -q 'any_to_string' "$IA/main.cpp" 2>/dev/null; then pass "interface any print"; else fail "interface any print"; fi
if grep -q 'std::any_cast<std::int64_t>(&x)' "$IA/main.cpp" 2>/dev/null; then pass "interface assert ptr"; else fail "interface assert ptr"; fi
if grep -q '#include <any>' "$IA/main.cpp" 2>/dev/null; then pass "interface any include"; else fail "interface any include"; fi

# GC 所有权模型 PoC（-gc-model）：独立生成 -> 编译 -> 运行 -> 与 go run 逐字节 diff。
# 只依赖标准库与 g++，不依赖 GO2CPP_BUILD_DIR，因此在默认环境下也稳定计数。
gc_positive() {
  name="$1"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" -gc-model "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    pass "gc transpile $name"
  else
    fail "gc transpile $name"
    cat "$work/transpile.log"
    return
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" -fsyntax-only "$work/gen/gc_model.cpp"; then
    pass "gc syntax-only $name"
  else
    fail "gc syntax-only $name"
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" "$work/gen/gc_model.cpp" -o "$work/gen/bin"; then
    pass "gc link $name"
  else
    fail "gc link $name"
    return
  fi
  if (cd "$HERE/testdata/$name" && "$GO_BIN" run . 2>"$work/go.stderr"); then
    pass "gc go-run $name"
  else
    fail "gc go-run $name"
    return
  fi
  if timeout 10 "$work/gen/bin" >"$work/cpp.stdout" 2>"$work/cpp.stderr"; then
    pass "gc run $name"
  else
    fail "gc run $name"
    return
  fi
  if diff -q "$work/cpp.stderr" "$work/go.stderr" >/dev/null; then
    pass "gc output-match $name"
  else
    fail "gc output-match $name"
    diff -u "$work/go.stderr" "$work/cpp.stderr" || true
  fi
}

gc_negative() {
  name="$1"
  want="$2"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" -gc-model "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    fail "gc expected-rejection $name"
    return
  fi
  if grep -q "unsupported" "$work/transpile.log" && grep -q "$want" "$work/transpile.log"; then
    pass "gc reject $name ($want)"
  else
    fail "gc reject $name ($want)"
    cat "$work/transpile.log"
  fi
  if [ -d "$work/gen" ]; then
    fail "gc no-half-output $name"
  else
    pass "gc no-half-output $name"
  fi
}

gc_positive gc_ptrs
gc_negative gc_cycle "循环引用"

# GC 产物断言：指针参数/返回必须走 shared_ptr，分配必须 make_shared，字段访问必须 ->。
GCP="$OUT/gc_ptrs/gen"
if grep -q 'bump(std::shared_ptr<Counter>' "$GCP/gc_model.cpp" 2>/dev/null; then pass "gc ptr param shared_ptr"; else fail "gc ptr param shared_ptr"; fi
if grep -q 'std::make_shared<Counter>' "$GCP/gc_model.cpp" 2>/dev/null; then pass "gc make_shared alloc"; else fail "gc make_shared alloc"; fi
if grep -q 'std::shared_ptr<Counter> newCounter' "$GCP/gc_model.cpp" 2>/dev/null; then pass "gc ptr return shared_ptr"; else fail "gc ptr return shared_ptr"; fi
if grep -q 'return (c)->N' "$GCP/gc_model.cpp" 2>/dev/null; then pass "gc field deref"; else fail "gc field deref"; fi
if grep -q ' new Counter' "$GCP/gc_model.cpp" 2>/dev/null; then fail "gc no raw new"; else pass "gc no raw new"; fi

# ---------- 分类内存模型六类最小场景（M1/M2/M3/M4/M5/M9） ----------
# 每个 mem_* 用例都走「生成 -> 编译 -> 运行 -> 与 go run 逐字节 diff」；
# 再按类断言生成形态（值/shared_ptr/unique_ptr/arena），防止策略被偷换回全量 shared_ptr。
gc_positive mem_m1
gc_positive mem_m2
gc_positive mem_m3
gc_positive mem_m4
gc_positive mem_m5
gc_negative mem_m9 "循环引用 M9"

M1G="$OUT/mem_m1/gen/gc_model.cpp"
if grep -q 'std::int64_t x = 42' "$M1G" 2>/dev/null && ! grep -qE 'make_shared|make_unique|monotonic_buffer_resource arena' "$M1G" 2>/dev/null; then
  pass "gc M1 stack value no alloc"; else fail "gc M1 stack value no alloc"; fi
M2G="$OUT/mem_m2/gen/gc_model.cpp"
if grep -q 'Point p = Point{1, 2}' "$M2G" 2>/dev/null && ! grep -qE 'make_shared|make_unique|monotonic_buffer_resource arena' "$M2G" 2>/dev/null; then
  pass "gc M2 composite value no alloc"; else fail "gc M2 composite value no alloc"; fi
M3G="$OUT/mem_m3/gen/gc_model.cpp"
if grep -q 'std::unique_ptr<Point> p = std::make_unique<Point>' "$M3G" 2>/dev/null; then
  pass "gc M3 unique_ptr local"; else fail "gc M3 unique_ptr local"; fi
if grep -q 'std::unique_ptr<Point> P;' "$M3G" 2>/dev/null && grep -q 'std::move(p)' "$M3G" 2>/dev/null; then
  pass "gc M3 move into field"; else fail "gc M3 move into field"; fi
if grep -q 'std::unique_ptr<Point> mkPoint' "$M3G" 2>/dev/null; then
  pass "gc M3 unique_ptr return"; else fail "gc M3 unique_ptr return"; fi
M4G="$OUT/mem_m4/gen/gc_model.cpp"
if grep -q 'std::make_shared<std::int64_t>(0)' "$M4G" 2>/dev/null; then
  pass "gc M4 write-capture shared"; else fail "gc M4 write-capture shared"; fi
if grep -q 'return \[base\](std::int64_t d)' "$M4G" 2>/dev/null && ! grep -q 'make_shared<std::int64_t>(base)' "$M4G" 2>/dev/null; then
  pass "gc M4 read-capture by value"; else fail "gc M4 read-capture by value"; fi
M5G="$OUT/mem_m5/gen/gc_model.cpp"
if grep -q 'std::pmr::monotonic_buffer_resource arena' "$M5G" 2>/dev/null && grep -q 'polymorphic_allocator<Point>(&arena).new_object<Point>' "$M5G" 2>/dev/null; then
  pass "gc M5 arena batch"; else fail "gc M5 arena batch"; fi
M9L="$OUT/mem_m9/transpile.log"
if grep -q 'unsupported' "$M9L" 2>/dev/null && grep -q '循环引用 M9' "$M9L" 2>/dev/null; then
  pass "gc M9 cycle rejected"; else fail "gc M9 cycle rejected"; fi


# ---------- M4 只读 / 双写捕获回归（线 B·阶段 4） ----------
# 只读捕获（-m: capturing by value, assign=false）必须是值捕获：0 分配、产物无 shared_ptr；
# 两个闭包写同一变量（-m: capturing by ref, assign=true）必须共享同一堆变量：shared_ptr 装箱。
gc_positive mem_m4_ro
gc_positive mem_m4_shared

M4RO="$OUT/mem_m4_ro/gen/gc_model.cpp"
M4SH="$OUT/mem_m4_shared/gen/gc_model.cpp"
RO_ESC="$OUT/mem_m4_ro/escape.txt"
SH_ESC="$OUT/mem_m4_shared/escape.txt"
(cd "$HERE/testdata/mem_m4_ro" && "$GO_BIN" build -gcflags='-m -m -l' -o /dev/null . 2>"$RO_ESC") || true
(cd "$HERE/testdata/mem_m4_shared" && "$GO_BIN" build -gcflags='-m -m -l' -o /dev/null . 2>"$SH_ESC") || true
if grep -q 'capturing by value: base (addr=false assign=false' "$RO_ESC" 2>/dev/null; then
  pass "gc M4-RO go -m capturing by value"; else fail "gc M4-RO go -m capturing by value"; fi
if [ "$(grep -c 'shared_ptr' "$M4RO" 2>/dev/null)" = "0" ]; then
  pass "gc M4-RO no shared_ptr"; else fail "gc M4-RO no shared_ptr"; fi
if grep -q '\[base\](std::int64_t d)' "$M4RO" 2>/dev/null && ! grep -q 'make_shared<std::int64_t>(base)' "$M4RO" 2>/dev/null; then
  pass "gc M4-RO value capture [base]"; else fail "gc M4-RO value capture [base]"; fi
if grep -q 'capturing by ref: x (addr=false assign=true' "$SH_ESC" 2>/dev/null; then
  pass "gc M4-SH go -m capturing by ref"; else fail "gc M4-SH go -m capturing by ref"; fi
if grep -q 'std::shared_ptr<std::int64_t> x = std::make_shared<std::int64_t>(0)' "$M4SH" 2>/dev/null; then
  pass "gc M4-SH boxed shared_ptr"; else fail "gc M4-SH boxed shared_ptr"; fi

# 分配计数（operator new 桩）：只读用例 0；双写用例 4 = 1 次 make_shared + 3 个
# std::function 闭包环境（libstdc++ 对 16B 捕获的 lambda 不满足 SBO，1 次/个）。
RO_CNT="$OUT/mem_m4_ro/gen/bin.cnt"
SH_CNT="$OUT/mem_m4_shared/gen/bin.cnt"
RO_NEW=""
SH_NEW=""
if "$CXX" -std=c++20 -O0 -I"$ROOT/include" "$M4RO" "$HERE/testdata/gc_alloc/new_counter.cpp" -o "$RO_CNT" >"$OUT/mem_m4_ro/gen/cnt.log" 2>&1; then
  RO_NEW=$("$RO_CNT" 2>&1 | sed -n 's/.*\[gc_alloc\] new=\([0-9][0-9]*\).*/\1/p' | head -n1)
fi
if [ "${RO_NEW:-x}" = "0" ]; then
  pass "gc M4-RO zero alloc"; else fail "gc M4-RO zero alloc (new=${RO_NEW:-build-fail})"; fi
if "$CXX" -std=c++20 -O0 -I"$ROOT/include" "$M4SH" "$HERE/testdata/gc_alloc/new_counter.cpp" -o "$SH_CNT" >"$OUT/mem_m4_shared/gen/cnt.log" 2>&1; then
  SH_NEW=$("$SH_CNT" 2>&1 | sed -n 's/.*\[gc_alloc\] new=\([0-9][0-9]*\).*/\1/p' | head -n1)
fi
if [ "${SH_NEW:-x}" = "4" ]; then
  pass "gc M4-SH shared alloc new=4"; else fail "gc M4-SH shared alloc (new=${SH_NEW:-build-fail}, want 4)"; fi

echo "checks=$checks failures=$failures"
if [ "$failures" -ne 0 ]; then
  exit 1
fi
