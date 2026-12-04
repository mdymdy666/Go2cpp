# 用 MCP 工具监控 GMP（agent 侧最小链路，手把手）

> **一句话**：agent 通过 stdio 启动 `mcp_gmp_server.py`，用 API-key 完成 `initialize`，
> 然后调用 `gmp_status`（真实 GET `127.0.0.1:30201/debug/*`）和 `run_command`
> （真实执行白名单命令）来观察 GMP 调度器。**全程真实数据，没有 mock。**
>
> 本文所有命令都在 WSL 的 `/UserData/CodexWorkSpace/Go2cpp` 下执行。

---

## 0. 30 秒看懂链路

```
┌────────────────────┐   JSON-RPC 2.0 / stdio   ┌──────────────────────┐
│ agent（或本仓库的   │ ───────────────────────> │ scripts/             │
│ mcp_gmp_client.py）│ <─────────────────────── │ mcp_gmp_server.py    │
└────────────────────┘   initialize 带 apiKey    └──────────┬───────────┘
                                                            │ HTTP GET
                                                            ▼
                                                127.0.0.1:30201/debug/*
                                                （scheduler/events/sync/
                                                  resources/fibers）
```

- **传输**：MCP over stdio，一行一条 JSON-RPC 2.0 消息，`protocolVersion=2025-06-18`。
- **认证**：server 启动时读 `MCP_API_KEY`（或 `--api-key`）；没有 key **直接退出码 2**。
  `initialize` 必须带 `params.apiKey`，错误 key 返回 `-32001 unauthorized`。
- **两个工具**：
  | 工具 | 参数 | 行为 |
  |---|---|---|
  | `gmp_status` | `endpoint` ∈ 5 个 debug 端点 | 真 GET 30201，正文原样返回，超 8 KiB 截断并标 `truncated` |
  | `run_command` | `command` | 只允许白名单前缀，`subprocess.run(shell=True, timeout=15)`，返回 `stdout/stderr/exit_code` |

### 为什么 MCP 工具是「agent 监控 GMP」的合适形态

1. **能力自描述**：agent 不用预先知道 GMP 有哪些指标；`tools/list` 返回工具名、描述和
   JSON Schema（endpoint 枚举），agent 一次发现、按 schema 调用，不需要读源码。
2. **零网络暴露**：stdio 子进程即插即用，监控器不需要监听端口、不需要部署服务；
   agent 退出，监控器就退出。
3. **认证边界清晰**：API-key 在 `initialize` 校验一次，之后同一会话复用授权；
   未授权的 `tools/list` / `tools/call` 一律 `-32001`，不会出现「先调工具后补票」。
4. **爆炸半径可控**：`gmp_status` 只读 5 个 debug 端点；`run_command` 只放行
   `curl/cmake --build/ls/cat/ss/pgrep/wc/head/tail` 前缀。agent 再幻觉也改不了 GMP 状态。
5. **上下文友好**：debug JSON 动辄 26 KB（events），8 KiB 截断 + `truncated` 标记
   让 agent 知道「这个端点要换更细的查询」，而不是把上下文撑爆。

---

## 1. 前置：确认被监控的服务在跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp
curl -s http://127.0.0.1:30201/debug/scheduler | python3 -c 'import json,sys; s=json.load(sys.stdin)["scheduler"]; print("pid_ok processor_count=", s["processor_count"], "worker_count=", s["worker_count"])'
```

**预期**（数字以你机器为准，字段必须对）：

```
pid_ok processor_count= 4 worker_count= 4
```

如果失败：

```bash
GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo
```

保持这个窗口不关（它就是被监控对象）。**不要**去动 30080 / 39115 / 生产 DB。

---

## 2. 先跑一键验收（38 项）

```bash
export MCP_API_KEY='h63-demo-key-20261204'      # 仅 demo；真实密钥不要写进仓库
python3 scripts/verify_mcp_gmp.py
```

**预期最后一行**：

```
checks=38 failures=0
```

完整输出见 [§6.1](#61-verify_mcp_gmppy-完整输出)；只要最后一行是 `checks=38 failures=0`，
就说明「无 key 拒绝 / 错 key 拒绝 / 正确 key 成功 / 5 端点真实数据 / 命令真实执行」全部成立。

---

## 3. 录屏主镜头：跑 agent 侧 client

```bash
export MCP_API_KEY='h63-demo-key-20261204'
python3 scripts/mcp_gmp_client.py
```

它会依次做 6 件事，并把 `[mcp]`（server 侧）和 `[mcp-client]`（agent 侧）日志
交错打在同一终端，**正好用来证明「agent ↔ MCP server」是两条真实进程**。

### 3.1 预期输出（节选，数字会随时间增长）

```text
[mcp-client] connecting via stdio: /UserData/CodexWorkSpace/Go2cpp/scripts/mcp_gmp_server.py (api key sha256 前缀不打印)
[mcp-client] PASS initialize authorized
[mcp-client] serverInfo name=go2cpp-gmp-monitor version=1.0 protocolVersion=2025-06-18
[mcp-client] PASS serverInfo.name == go2cpp-gmp-monitor
[mcp-client] PASS serverInfo.version == 1.0
[mcp-client] tools: gmp_status, run_command
[mcp-client] PASS tools/list has exactly 2 tools
[mcp-client] gmp_status /debug/scheduler -> processor_count=4 worker_count=4 runnable_total=0 runqueue={"local_total": 0, "global": 0}
[mcp-client] gmp_status /debug/events -> park_total=9757 wake_total=9756 steal_ok_total=3 (bytes=26049 truncated=True)
[mcp-client] run_command -> 'curl -s http://127.0.0.1:30201/debug/resources' exit_code=0 timed_out=False
[mcp-client] run_command stdout (first 3 lines):
    {"version":1,"pid":39432,"steady_ns":9463138992918,...,"process":{"vm_size_kb":601120,...,"vm_rss_kb":15912,"threads":8,...}}
[mcp-client] negative initialize -> error code=-32001 message=unauthorized: invalid apiKey
[mcp-client] PASS wrong apiKey rejected with -32001
[mcp-client] done: failures=0
```

同时终端里能看到 server 侧日志（真实进程的证据）：

```text
[mcp] starting name=go2cpp-gmp-monitor version=1.0 protocol=2025-06-18
[mcp] debug_base=http://127.0.0.1:30201 api_key_sha256=46b369d7 (key 本身不打印)
[mcp] recv id=1 method=initialize
[mcp] initialize accepted: protocolVersion='2025-06-18' client={"name": "go2cpp-mcp-client", "version": "0.1"}
[mcp] recv id=3 method=tools/call
[mcp] tools/call name='gmp_status' argument_keys=['endpoint']
[mcp] gmp_status endpoint=/debug/scheduler http=200 bytes=3203 truncated=False returned_bytes=3203 elapsed_ms=4.80
[mcp] gmp_status endpoint=/debug/events http=200 bytes=26049 truncated=True returned_bytes=8192 elapsed_ms=0.93
[mcp] run_command exit_code=0 timed_out=False stdout_bytes=483 stderr_bytes=0 elapsed_ms=8.94 command='curl -s http://127.0.0.1:30201/debug/resources'
```

**录制时口述**：「client 是 agent 侧，server 是 MCP 工具进程；`initialize` 带 apiKey，
`tools/call` 触发真实 HTTP GET 和真实 shell 命令。」

---

## 4. 手工观察协议（可选，面试官想看你手敲 JSON 时用）

打开一个终端起 server：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
export MCP_API_KEY='h63-demo-key-20261204'
python3 scripts/mcp_gmp_server.py
```

它不会打印任何提示到 stdout（stdout 只走协议），stderr 会出现 `[mcp] starting ...`。
然后**逐行粘贴**下面三行（每行回车一次）：

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"manual"},"apiKey":"h63-demo-key-20261204"}}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"gmp_status","arguments":{"endpoint":"/debug/fibers"}}}
```

**预期**：每行输入后立即返回一行 JSON：

- `id:1` → `serverInfo.name=go2cpp-gmp-monitor`、`version=1.0`、`protocolVersion=2025-06-18`
- `id:2` → 两个工具 `gmp_status` / `run_command`，`endpoint` 枚举 5 个
- `id:3` → `content[0].text` 是 `/debug/fibers` 的**原始 JSON**（约 3.2 KB），
  `structuredContent.http_status=200`、`truncated=false`

结束：按 `Ctrl+D`（或 `Ctrl+C`），server 打印 `[mcp] stdin closed, exiting 0` 后退出。

---

## 5. 负例：证明「没 key / 错 key 就拒绝」

### 5.1 无 key 启动 → 退出码 2

```bash
cd /UserData/CodexWorkSpace/Go2cpp
env -u MCP_API_KEY python3 scripts/mcp_gmp_server.py; echo "exit=$?"
```

**预期**：

```text
[mcp] ERROR: MCP_API_KEY is not configured (set env MCP_API_KEY=... or pass --api-key)
[mcp] ERROR: refusing to start without an API key
exit=2
```

### 5.2 错误 key 的 `initialize` → `-32001`

```bash
cd /UserData/CodexWorkSpace/Go2cpp
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"manual"},"apiKey":"wrong-key"}}' \
  | MCP_API_KEY='h63-demo-key-20261204' python3 scripts/mcp_gmp_server.py
```

**预期**（stderr 同时有 `initialize rejected: invalid apiKey`）：

```json
{"jsonrpc":"2.0","id":1,"error":{"code":-32001,"message":"unauthorized: invalid apiKey"}}
```

### 5.3 不 initialize、直接 `tools/list` → `-32001`

```bash
cd /UserData/CodexWorkSpace/Go2cpp
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}' \
  | MCP_API_KEY='h63-demo-key-20261204' python3 scripts/mcp_gmp_server.py
```

**预期**：

```json
{"jsonrpc":"2.0","id":1,"error":{"code":-32001,"message":"unauthorized: invalid or missing apiKey"}}
```

### 5.4 白名单外命令 → `-32602`（在 client 会话里测）

```bash
python3 - <<'PY'
import json, os, subprocess, sys
key = os.environ["MCP_API_KEY"]
p = subprocess.Popen([sys.executable, "scripts/mcp_gmp_server.py", "--api-key", key],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
def req(i, method, params):
    p.stdin.write(json.dumps({"jsonrpc":"2.0","id":i,"method":method,"params":params})+"\n"); p.stdin.flush()
    return json.loads(p.stdout.readline())
req(1, "initialize", {"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{}, "apiKey": key})
print(req(2, "tools/call", {"name":"run_command","arguments":{"command":"rm -rf /tmp/should-not-run"}}))
p.stdin.close(); p.wait()
PY
```

**预期**：`{"code":-32602,"message":"command not allowed: prefix must be one of ..."}`，
且 `/tmp/should-not-run` **不存在**（`verify_mcp_gmp.py` 已把这条断言自动化）。

---

## 6. 预期输出逐条对照

### 6.1 `verify_mcp_gmp.py` 完整输出

本机实测（demo `gmp_demo` pid 39432，2026-12-04）：

```text
PASS prereq_debug_service pid=39432
PASS prereq_scheduler processor_count=4
PASS server_no_key_exit2 rc=2
PASS server_no_key_reason stderr=['[mcp] ERROR: MCP_API_KEY is not configured (set env MCP_API_KEY=... or pass --api-key)']
PASS server_empty_key_exit2 rc=2
PASS wrong_key_initialize_-32001 code=-32001 message=unauthorized: invalid apiKey
PASS missing_key_initialize_-32001 code=-32001 message=unauthorized: missing apiKey
PASS unauthorized_tools_list_-32001 code=-32001
PASS unauthorized_tools_call_-32001 code=-32001
PASS initialize_ok
PASS server_info_name name=go2cpp-gmp-monitor
PASS server_info_version version=1.0
PASS protocol_version protocolVersion=2025-06-18
PASS tools_list_count2 count=2
PASS tools_list_names names=['gmp_status', 'run_command']
PASS gmp_status_endpoint_enum5 enum=['/debug/scheduler', '/debug/events', '/debug/sync', '/debug/resources', '/debug/fibers']
PASS scheduler_call_ok http=200
PASS scheduler_real_json processor_count=4 worker_count=4
PASS scheduler_runqueue runnable_total=0 runqueue={"local_total": 0, "global": 0}
PASS scheduler_text_is_raw_json bytes=3203
PASS events_call_ok http=200 park_total=9720 wake_total=9719 steal_ok_total=3
PASS events_truncated_consistent bytes=26051 truncated=True
PASS sync_call_ok total_waiters=0
PASS resources_call_ok threads=8 vm_rss_kb=15912
PASS resources_pid_matches_live mcp_pid=39432 live_pid=39432
PASS fibers_call_ok fiber_count=1 registry_count=0
PASS truncated_consistent[/debug/scheduler] bytes=3203 truncated=False
PASS truncated_consistent[/debug/events] bytes=26051 truncated=True
PASS truncated_consistent[/debug/sync] bytes=529 truncated=False
PASS truncated_consistent[/debug/resources] bytes=483 truncated=False
PASS truncated_consistent[/debug/fibers] bytes=3235 truncated=False
PASS run_command_curl_exec exit_code=0 stdout_bytes=483
PASS run_command_stdout_real_service stdout pid=39432 live pid=39432
PASS run_command_ls_exec exit_code=0
PASS run_command_allowlist_reject code=-32602
PASS run_command_reject_no_side_effect path absent
PASS server_logs_stderr stderr_lines=41
PASS server_hides_key api key not present in logs
checks=38 failures=0
```

### 6.2 每个字段的来源（被问到就指这里）

| 验收项 | 真实来源 |
|---|---|
| `processor_count=4 / worker_count=4` | `GET /debug/scheduler` → `scheduler.processor_count` |
| `runnable_total / runqueue` | 同上 → `scheduler.runnable_total`、`scheduler.runqueue` |
| `park_total / wake_total / steal_ok_total` | `GET /debug/events` → `events.totals.*`；本端点 26 KB，被 8 KiB 截断 |
| `total_waiters=0` | `GET /debug/sync` |
| `threads=8 / vm_rss_kb=15912` | `GET /debug/resources` → `process.*` |
| `fiber_count=1` | `GET /debug/fibers` |
| `run_command` 的 pid | 命令 stdout 的 JSON 的 `pid`，与直连 30201 的 `pid` 一致（39432） |

> 数字会随服务运行时间增长（`park_total` 等是累计计数），**字段名和量级对得上即可**；
> `processor_count` 本机固定 4（`IOManager(SchedulerConfig{processor_count=4})`）。

---

## 7. 安全边界（录屏时口述）

- **密钥**：只从 `MCP_API_KEY` 环境变量或 `--api-key` 读，代码里**没有**默认 key；
  日志只打 `sha256` 前 8 位，明文 key 不落日志（verify 的 `server_hides_key` 断言）。
- **只读**：`gmp_status` 只允许 5 个 debug 端点（枚举校验）；`run_command` 只放行
  白名单前缀，且白名单本身都是读操作。
- **不碰**：30080（douyin 基座）、39115、生产 DB；demo 30200/30201 只读。
- **不 `pkill -x`**：demo 进程由用户自己启停。
- **前缀白名单不是沙箱**：`shell=True` + 前缀校验只防误用，不是安全边界；
  真要给不可信 agent 用，应换成参数数组 + 更细的 schema。本文定位是「最小可演示链路」。

---

## 8. 录屏分段建议（交给用户）

| 段 | 画面 | 时长 | 要拍到 |
|---|---|---|---|
| 1 | 终端：`curl` 看 30201 | ≥15s | `processor_count=4`、`pid=39432` |
| 2 | 终端：`python3 scripts/verify_mcp_gmp.py` | ≥40s | 滚动到 `checks=38 failures=0` |
| 3 | 终端：`python3 scripts/mcp_gmp_client.py` | ≥60s | `serverInfo`、`tools:`、`gmp_status` 两组字段、`run_command` 的 stdout、`-32001` 负例 |
| 4 | 终端：5.1 无 key 退出码 2 | ≥15s | `exit=2` |
| 5 | 终端：5.2 错误 key | ≥15s | `-32001 unauthorized: invalid apiKey` |
| 6 | 终端：5.3 未授权 `tools/list` | ≥15s | `-32001 unauthorized: invalid or missing apiKey` |

**录屏前**：`Ctrl+L` 清屏；每步停 2–3 秒；`MCP_API_KEY` 不要出现在画面里（可以先 `export` 再清屏）。

---

## 9. 一键命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp
export MCP_API_KEY='h63-demo-key-20261204'

# 验收（38 项）
python3 scripts/verify_mcp_gmp.py

# agent 侧演示
python3 scripts/mcp_gmp_client.py

# 无 key 拒绝（退出码 2）
env -u MCP_API_KEY python3 scripts/mcp_gmp_server.py; echo "exit=$?"

# 错误 key 拒绝
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"manual"},"apiKey":"wrong-key"}}' \
  | MCP_API_KEY="$MCP_API_KEY" python3 scripts/mcp_gmp_server.py

# 未授权 tools/list 拒绝
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}' \
  | MCP_API_KEY="$MCP_API_KEY" python3 scripts/mcp_gmp_server.py
```
