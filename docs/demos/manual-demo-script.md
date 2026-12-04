# 演示操作手册（你照着敲，我不碰你电脑）

> 用法：`Ctrl+Shift+V` 粘进终端即可；每条命令下面写了**预期输出**，对得上再继续。
> 建议三个窗口：**① 终端（编译/运行）**、**② 终端（curl 看指标/压测）**、**③ 浏览器（douyin）**。
> 录屏时每屏停 **2–3 秒**，单段视频 **≥20 秒**。

---

# 第一部分：douyin（`user/modules/app/douyin`）

## 0. 准备：确认服务在跑
```bash
cd /UserData/CodexWorkSpace/Go2cpp
bash scripts/verify_stack.sh
```
**预期**：最后一行 `STACK OK`，17–18 个 `OK ...`（healthz / 端口 / 进程）。

## 1. 重启（如果前面动过代码）
```bash
bash scripts/restart_stack.sh
```
**预期**：18 个 OK + `STACK OK`。

## 2. 打开浏览器录 douyin
- 本机：`http://127.0.0.1:30080`
- 公网：`https://8.148.80.173:30001`

**三段内容**见 `docs/demos/douyin-3-segments-script.md`（内容消费 / 创作社交 / 直播管理），每段 ≥60 秒。

## 3. 后端能力自证（可选，面试官问「数据真不真」时用）
```bash
curl -s http://127.0.0.1:30080/api/feed?limit=2 | python3 -m json.tool | head -30
```
**预期**：真实视频 JSON（`id/title/author/cover/view_count/like_count`）。

```bash
curl -s http://127.0.0.1:30080/api/videos/170/danmaku | python3 -m json.tool | head -20
```
**预期**：弹幕列表（真实种子弹幕）。

```bash
curl -s http://127.0.0.1:30080/api/users/me/stats -H "Authorization: Bearer <你登录后的token>"
```
**预期**：`summary` + `trend`（7 天）+ `top_videos`。

---

# 第二部分：go2cpp 基座能力（独立 demo，不依赖 douyin）

## 1. 编译（展示「编辑器 + 编译」）
```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-gmp --target gmp_demo -j4
```
**预期**：`[100%] Built target gmp_demo`（如果已编译过会秒完；想看到编译过程就先 `touch examples/gmp_demo/main.cpp` 再跑）。

## 2. 运行 demo（前台）
```bash
GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo
```
**预期**：打印类似
```
business http listening on 0.0.0.0:30200
debug http listening on 127.0.0.1:30201
```
**保持这个窗口不关**（它就是被监控的服务）。

## 3. 看 GMP 实时指标（另开一个终端）
```bash
curl -s http://127.0.0.1:30201/debug/scheduler | python3 -m json.tool | head -40
```
**预期**（关键字段）：
```json
"processor_count": 4,
"worker_count": 4,
"runnable_total": 0,
"runqueue": {"local_total": 0, "global": 0},
"sysmon_passes": 十几万,
"processors": [{"id":0,"state":"kIdle","queued":0}, ...],
"machines": [{"id":1,"state":"kParked","processor":0, ...}, ...],
"tasks": [{"id":1,"state":"kWaiting","last_processor_id":3, ...}, ...]
```

## 4. 制造并发（核心！100 并发打 CPU 忙）
```bash
for i in $(seq 1 100); do curl -s "http://127.0.0.1:30200/work?n=5000000" >/dev/null & done; wait
```
**同时**在另一个终端反复看：
```bash
watch -n 0.5 'curl -s http://127.0.0.1:30201/debug/scheduler | python3 -c "import json,sys; d=json.load(sys.stdin)[\"scheduler\"]; print(\"runnable=\",d[\"runnable_total\"],\"local=\",d[\"runqueue\"][\"local_total\"],\"P=\",[(p[\"id\"],p[\"state\"],p[\"queued\"]) for p in d[\"processors\"]])"'
```
**预期**：并发期间出现
```
runnable= 50+  local= 50+  P= [(0,'kRunning',15),(1,'kRunning',14),(2,'kRunning',14),(3,'kRunning',13)]
```
并发结束后回到 `runnable=0`、`P` 全 `kIdle`。

> **注意**：单条 `/work?n=200000` 只要 2ms，4 个 P 直接吸收，看不出排队；**必须 `n=5000000`** 才看得到。

## 5. 看调度事件（park/wake/steal）
```bash
curl -s http://127.0.0.1:30201/debug/events | python3 -m json.tool | head -30
```
**预期**：`park_total` / `wake_total`（**两者应几乎相等，成对**）/ `steal_ok_total` / `dropped_threads: 0`。
**反复跑**：数字只增不减；并发期间 `park/wake` 增长很快。

## 6. 锁的可监控性
```bash
# 先空载看一次
curl -s http://127.0.0.1:30201/debug/sync | python3 -m json.tool | head -20
# 然后一边制造锁争用
curl -s "http://127.0.0.1:30200/hold?ms=800&contenders=3" &
sleep 0.3
curl -s http://127.0.0.1:30201/debug/sync | python3 -m json.tool | head -25
```
**预期**：`held: true`、`waiters: 3`、**`fiber_waiters: 3`**（而 `native_waiters` 为 0——**锁的等待者是 G 不是线程**）。

## 7. GMP vs bento 对照（同 API 两版二进制）
```bash
# GMP 版（已在跑，30200）
# bento 版：另起一个端口（进程内切线程池，不需要重编）
./.build-gmp/gmp_demo --bento --port 30210 &
sleep 1
```
然后分别压测、记录 P50/P99：
```bash
python3 - <<'PY'
import time, urllib.request, statistics
def bench(port, n=200):
    ts=[]
    for _ in range(n):
        t=time.perf_counter()
        urllib.request.urlopen(f"http://127.0.0.1:{port}/work?n=200000", timeout=10).read()
        ts.append((time.perf_counter()-t)*1000)
    ts.sort()
    print(f"port {port}: n={n} p50={statistics.median(ts):.2f}ms p99={ts[int(n*0.99)]:.2f}ms")
bench(30200)   # GMP
bench(30210)   # bento
PY
```
> 如果 `--bento`/`--port` 参数 demo 不支持，**如实跳过**（不要编数字），在视频里说「本 demo 只编了 GMP 版」。

## 8. 公网网络层（真实连接）
```bash
# 延迟
curl -sk -o /dev/null -w 'ttfb=%{time_starttransfer}s total=%{time_total}s code=%{http_code}\n' https://8.148.80.173:30001/healthz
# 50 并发
for i in $(seq 1 50); do curl -sk -o /dev/null -w '%{http_code} %{time_total}\n' https://8.148.80.173:30001/healthz & done | sort | uniq -c | tail -3
```
**预期**：`code=200`、TTFB 几十毫秒；并发全 200、无失败。

## 9. MCP 监控（agent 通过 MCP 工具监控 GMP，**可录**）
```bash
cd /UserData/CodexWorkSpace/Go2cpp
export MCP_API_KEY='h63-demo-key-20261204'   # 仅 demo，真实密钥不要写进仓库

# ① 一键验收（38 项，最后一行必须是 checks=38 failures=0）
python3 scripts/verify_mcp_gmp.py

# ② agent 侧演示：initialize → tools/list → gmp_status×2 → run_command → 错 key 负例
python3 scripts/mcp_gmp_client.py
```
**预期**：
- `verify` 最后一行 `checks=38 failures=0`；
- client 打印 `serverInfo name=go2cpp-gmp-monitor version=1.0`、
  `tools: gmp_status, run_command`、
  `processor_count=4 worker_count=4 runnable_total=0 runqueue={"local_total": 0, "global": 0}`、
  `park_total≈9千 wake_total≈9千 steal_ok_total=3`（events 26 KB，被 8 KiB 截断）、
  `run_command ... exit_code=0`（stdout 是真实的 `/debug/resources` JSON）、
  最后 `negative initialize -> error code=-32001`。

```bash
# ③ 负例：无 key 启动必须退出码 2
env -u MCP_API_KEY python3 scripts/mcp_gmp_server.py; echo "exit=$?"
```
**预期**：两行 `[mcp] ERROR: ...` + `exit=2`。

> 全程真实数据：`gmp_status` 真 GET `127.0.0.1:30201`，`run_command` 真执行 `curl`。
> 手把手分步（手工 JSON-RPC、错误 key、白名单拒绝、录屏分段）见 `docs/demos/mcp-gmp.md`。

---

# 第三部分：录制建议

| 段 | 窗口 | 时长 | 要点 |
|---|---|---|---|
| 1. douyin 内容消费 | 浏览器 | ≥60s | 游客→登录→点赞→评论→弹幕 |
| 2. douyin 创作/社交 | 浏览器 | ≥60s | 发布/草稿/合集/数据面板/消息 |
| 3. douyin 直播/管理 | 浏览器×2 + admin | ≥60s | 开播→观众 WHEP→断流恢复→后台封禁 |
| 4. go2cpp 编译+运行 | 终端 | ≥40s | `cmake --build` → `gmp_demo` |
| 5. go2cpp GMP 并发 | 终端×2 | ≥60s | 100 并发 + `watch` 实时看 `runnable/queued` |
| 6. go2cpp 锁监控 | 终端×2 | ≥30s | `/hold` + `/debug/sync` 的 `fiber_waiters` |
| 7. go2cpp 公网 | 终端 | ≥30s | 延迟 + 50 并发 |
| 8. MCP 监控 | 终端 | ≥60s | `verify` 38 项 + client 全链路 + 无 key/错 key 拒绝 |

**录屏前**：`Ctrl+L` 清屏，别把历史命令录进去；每步停 2–3 秒；数字要拍到。

---

## 附：所有命令一览（可直接复制）
```bash
cd /UserData/CodexWorkSpace/Go2cpp
bash scripts/verify_stack.sh
bash scripts/restart_stack.sh
cmake --build .build-gmp --target gmp_demo -j4
GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo
curl -s http://127.0.0.1:30201/debug/scheduler | python3 -m json.tool | head -40
for i in $(seq 1 100); do curl -s "http://127.0.0.1:30200/work?n=5000000" >/dev/null & done; wait
curl -s http://127.0.0.1:30201/debug/events | python3 -m json.tool | head -30
curl -s "http://127.0.0.1:30200/hold?ms=800&contenders=3" &
curl -s http://127.0.0.1:30201/debug/sync | python3 -m json.tool | head -25
curl -sk -o /dev/null -w 'ttfb=%{time_starttransfer} total=%{time_total}\n' https://8.148.80.173:30001/healthz
export MCP_API_KEY='h63-demo-key-20261204'
python3 scripts/verify_mcp_gmp.py
python3 scripts/mcp_gmp_client.py
env -u MCP_API_KEY python3 scripts/mcp_gmp_server.py; echo "exit=$?"
```
