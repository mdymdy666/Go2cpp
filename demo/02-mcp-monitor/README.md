# demo02 · MCP 监控台（C++ · mcp_core · 端口 30302）

> **一句话**：一个纯 C++ 二进制同时扮演 **MCP server**（stdio JSON-RPC 2.0，协议
> `2025-06-18`）与 **Web 监控台**（暗色，30302），用 5 个工具把 Go2Cpp 的 GMP
> 调试面（`127.0.0.1:30201`）暴露给 agent；**演示链路里没有任何 Python**。
>
> 本文所有命令都在 WSL 的真树 `/UserData/CodexWorkSpace/Go2cpp` 下执行。

---

## 0. 30 秒看懂链路

```
┌──────────────────────────┐   JSON-RPC 2.0 / stdio（一行一条）
│ agent（任意 MCP 客户端）  │ ─────────────────────────────┐
│ 或 ./demo02_mcp --client │ <─────────────────────────────┘
└──────────────────────────┘
                                  ┌────────────────────────────────┐
                                  │ ./.build-gmp/demo02_mcp         │
                                  │  ├─ mcp_core::Server（协议分发） │
                                  │  ├─ 5 个工具（本 demo 实现）     │
                                  │  └─ 30302 HTTP API + Web UI     │
                                  └───────────┬────────────────────┘
                                              │ 只读 GET
                                              ▼
                              127.0.0.1:30201/debug/{scheduler,events,
                                                    sync,resources,fibers}
```

- **server**：`mcp_core`（项目自带 `mcp/` 框架）+ 本 demo 的会话层（鉴权/审计/历史）；
- **传输**：stdio（MCP 规范），`stdout` 只写协议帧，日志全部走 `stderr`；
- **鉴权**：启动必须提供 `MCP_API_KEY`；`initialize` 带错 key 一律 `-32001`；
- **Web UI**：30302，暗色，500ms 自刷新，所有请求走相对路径 `./api/...`。

---

## 1. 编译（0 error）

### 1.1 主构建（推荐，产物在 `.build-gmp/demo02_mcp`）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 一次性配置：MCP 框架 + demo 目标都要开（.build-gmp 若已配过可跳过）
cmake -S . -B .build-gmp -DGO2CPP_WITH_MCP=ON -DGO2CPP_BUILD_DEMOS=ON

# 只编 demo02（链接 mcp_core + go2cpp_network，几十秒）
cmake --build .build-gmp --target demo02_mcp -j4

ls -l .build-gmp/demo02_mcp     # 应存在且可执行
```

常见错误：

| 现象 | 原因 | 处理 |
|---|---|---|
| `No rule to make target 'demo02_mcp'` | 根 `CMakeLists.txt` 没注册 `02-mcp-monitor`，或 `.build-gmp` 没重新 configure | 重新执行上面的 `cmake -S . -B .build-gmp ...` |
| `找不到 .build-gmp/mcp/libmcp_core.a` | 配了 `GO2CPP_WITH_MCP=ON` 但没编 `mcp_core` | `cmake --build .build-gmp --target mcp_core -j4` |
| 头文件 `nlohmann/json.hpp` 找不到 | 独立构建时 include 路径没带 `mcp/third_party` | 用 1.2 的独立构建命令 |

### 1.2 独立构建（不碰 `.build-gmp` 的任何选项）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S demo/02-mcp-monitor -B .build-demo-mcp -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-gmp
cmake --build .build-demo-mcp --target demo02_mcp -j4
ls -l .build-demo-mcp/demo02_mcp
```

> 独立构建直接链接 `.build-gmp` 里已经编好的 `mcp/libmcp_core.a` 与
> `libgo2cpp_*.so`，**不会修改** `.build-gmp` 的 cache 选项。

---

## 2. 运行（保姆级）

### 2.1 设置 API key（没有 key 拒绝启动）

```bash
export MCP_API_KEY='demo-key-2026'      # 换成你自己的随机串
```

验证「没有 key 会拒绝启动」：

```bash
env -u MCP_API_KEY ./.build-gmp/demo02_mcp
# 退出码 2，stderr 打印「拒绝启动：没有 API key」
```

### 2.2 启动

```bash
cd /UserData/CodexWorkSpace/Go2cpp
export MCP_API_KEY='demo-key-2026'
./.build-gmp/demo02_mcp
```

预期 stderr（密钥只显示指纹，**绝不打印明文**）：

```text
[demo02][info][21:28:05.324] MCP 会话初始化：server=go2cpp-mcp-monitor protocol=2025-06-18 tools=5 key_fingerprint=sha256:e1f678959c40
[demo02] Go2Cpp MCP 监控台 v1.0.0
[demo02] API-key 指纹: sha256:e1f678959c40（明文不打印，日志已脱敏）
[demo02] 工具: gmp_status / run_command / system_info / file_read / http_get
[demo02] GMP 监控目标: http://127.0.0.1:30201（只读 GET，不会替你启动）
[demo02] Web UI: http://127.0.0.1:30302/
[demo02] 模式: serve（30302 HTTP）
[demo02] Ctrl+C 停止
[demo02][info][21:28:05.325] HTTP 服务已启动：http://127.0.0.1:30302/（worker=6）
```

- 终端直接运行时，`stdin` 是 TTY，**不会**启动 stdio 线程（避免抢你的键盘）；
- 被 agent 当子进程（stdin 是管道）启动时，serve 模式会同时处理 stdio；
- 只想跑 stdio：`./.build-gmp/demo02_mcp --stdio`（不监听 30302）；
- 想跳过 stdio：`--no-stdio`。

### 2.3 浏览器打开

```text
http://127.0.0.1:30302/
```

公网反代到 `/demo/02/` 也能用：页面里所有请求都是 `./api/...` 相对路径。

### 2.4 页面每个按钮的预期

| 操作 | 预期 |
|---|---|
| 顶部状态灯 | 服务绿点；`GMP 30201` 在 30201 没起时是红点 + 「离线」 |
| 输入 key（password 框）→「连接」 | 显示「已连接：protocol 2025-06-18，key 指纹 sha256:…」；错误 key 显示 `-32001 unauthorized` |
| 「列工具」 | toast 显示 `tools/list 返回 5 个工具：gmp_status, run_command, system_info, file_read, http_get` |
| 「清空历史」 | 历史表清空，审计日志多一条「调用历史已清空」 |
| 「错误 key → -32001」 | 红色 toast `code=-32001 message=unauthorized: invalid api key`，历史表新增一条 error |
| 「未知工具 → -32001」 | `code=-32001 message=unknown tool: not_a_real_tool`，来源 `ui` |
| 「白名单拒绝 → -32602」 | `code=-32602 message=安全拒绝：命令前缀不在白名单内…` |
| `gmp_status` 卡片 →「调用」 | 30201 在线：返回 5 个端点 JSON；离线：卡片红字「五个 debug 端点全部失败…」。**不伪造数据** |
| `run_command` 卡片（默认 `ls demo`） | 返回 `exit_code:0` + `stdout`（demo 目录列表） |
| `system_info` 卡片 | 返回 pid/线程数/RSS/CPU 时间/uname/limits |
| `file_read` 卡片（默认 `docs/demos/mcp-gmp.md`） | 返回 `bytes/lines/content`；路径越界会红字拒绝 |
| `http_get` 卡片（默认 `30201/debug/scheduler`） | 30201 在线：status 200 + JSON；离线：连接错误 |
| 实时 GMP 摘要 | 30201 在线时每 500ms 刷新 P/M/running/runnable/tasks/machines/sync/RSS/threads；离线显示错误原因 |
| 调用历史表 | 每 500ms 刷新，列：`#/时间/来源/类型/工具/参数/耗时/结果/摘要`；`err -32602` 之类可区分 |
| 审计日志 | 与 stderr 同款，key 只出现指纹 |

### 2.5 agent 侧客户端（纯 C++，演示「按 key 连接 → 列工具 → 调 4 个工具」）

```bash
export MCP_API_KEY='demo-key-2026'
./.build-gmp/demo02_mcp --client
```

预期输出（节选）：

```text
[client 1/6] initialize（params._meta.apiKey）
  -> protocolVersion=2025-06-18 server=go2cpp-mcp-monitor
  -> key 指纹: sha256:e1f678959c40（客户端不回显明文）
[client 2/6] tools/list
  -> 5 个工具: gmp_status, run_command, system_info, file_read, http_get
[client 3/6] tools/call gmp_status {endpoint:/debug/scheduler}
  -> [isError] 五个 debug 端点全部失败：http://127.0.0.1:30201 没有响应…
[client 4/6] tools/call run_command {command:ls demo}
  -> { "allowed_prefix": "ls", … "exit_code": 0, … }
[client 5/6] tools/call system_info
  -> { "pid": … }
[client 6/6] tools/call file_read {path:docs/demos/mcp-gmp.md}
  -> path: docs/demos/mcp-gmp.md bytes: 15840 lines: 352
[client] 完成：6/6 步骤成功
```

客户端用 `fork/exec` 启动自己的 `--stdio` 子进程，key 只通过环境变量传递
（`/proc/<pid>/cmdline` 看不到明文），子进程 stderr 重定向到 `/dev/null`。

### 2.6 手工 stdio JSON-RPC（不经过 Web）

```bash
export MCP_API_KEY='demo-key-2026'
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"manual"},"_meta":{"apiKey":"demo-key-2026"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"run_command","arguments":{"command":"ls demo"}}}' \
  | ./.build-gmp/demo02_mcp --stdio
```

预期：第一行 `initialize` 返回 `protocolVersion=2025-06-18`；第二行 5 个工具；
第三行 `tools/call` 返回 `exit_code:0`。**错误 key 的第一行是 `-32001`。**

---

## 3. API 速查（30302）

所有 `/api/*`（除 `/api/status`、`/healthz`、`/`）都要求请求头 `X-MCP-Key`，
也支持 query `?key=...` 或 JSON body `{"apiKey":"..."}`。

```bash
KEY='demo-key-2026'
BASE=http://127.0.0.1:30302

curl -s "$BASE/" | wc -c                        # > 5000（实测 27370）
curl -s "$BASE/healthz"                          # {"ok":true,...}
curl -s -H "X-MCP-Key: $KEY" "$BASE/api/status"  # 状态/指纹/工具数
curl -s -H "X-MCP-Key: $KEY" "$BASE/api/tools"   # tools/list
curl -s -H "X-MCP-Key: $KEY" "$BASE/api/history?limit=50"
curl -s -H "X-MCP-Key: $KEY" "$BASE/api/gmp"
curl -s -H "X-MCP-Key: $KEY" -H 'Content-Type: application/json' \
     -d '{"tool":"run_command","arguments":{"command":"ls demo"}}' \
     "$BASE/api/call"
curl -s -X POST "$BASE/api/error-demo?mode=bad-key"   # -32001（故意错 key）
```

| 端点 | 方法 | 鉴权 | 说明 |
|---|---|---|---|
| `/` | GET | 否 | 暗色 UI |
| `/healthz` | GET | 否 | 存活探针 |
| `/api/status` | GET | 否 | 服务状态（无明文 key） |
| `/api/connect` | GET/POST | key | initialize 握手；错 key → **401 + -32001** |
| `/api/tools` | GET/POST | key | tools/list |
| `/api/call` | GET/POST | key | tools/call（body：`{"tool":…,"arguments":{…}}`） |
| `/api/history` | GET | key | 调用历史（`?limit=`，上限 200） |
| `/api/gmp` | GET | key | GMP 摘要（800ms 缓存，避免打爆 30201） |
| `/api/error-demo` | GET/POST | 部分 | `mode=bad-key` 无需 key；`unknown-tool`/`whitelist`/`bad-params` 需 key |
| `/api/logs` | GET | key | 审计日志（key 已脱敏） |
| `/api/reset` | GET/POST | key | 清空历史 |

---

## 4. 五个工具

| 工具 | 参数 | 行为 / 边界 |
|---|---|---|
| `gmp_status` | `endpoint?`（5 个枚举）、`timeout_ms?` | 只 GET `30201/debug/*`；默认 5 个全取；单端点 1.2s 超时、正文 8 KiB 截断；30201 没起 → `isError` + `-32000` |
| `run_command` | `command` | 只允许前缀 `curl ` / `ls ` / `cat ` / `ss ` / `pgrep ` / `head ` / `tail `；拒绝 `; | & \` $ > <` 等元字符；10s 超时；stdout/stderr 各 32 KiB |
| `system_info` | 无 | 只读 `/proc/self`：pid/ppid/uid/gid、线程、RSS、CPU 时间、上下文切换、uname、内存、fd、ulimit |
| `file_read` | `path` | 只读 `docs/demos/**`；realpath + 前缀校验防穿越；512 KiB 上限；二进制（含 NUL）拒绝 |
| `http_get` | `url`、`timeout_ms?`、`max_bytes?` | 只支持 `http://`；拒绝 userinfo 与云元数据地址（169.254.169.254 等）；5s 超时、64 KiB 上限 |

> **已知边界**：`run_command` 的 `cat` 前缀本身可以读任意可读文件，这是白名单
> 演示的既有限制；需要严格文件边界时请用 `file_read`。`http_get` 不支持 https
> （基座 `http::Client` 只实现 HTTP/1.x 明文）。

---

## 5. 验收（`scripts/verify_demo02.py`）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo02.py
# 末行：checks=39 failures=0
```

脚本自己检查 30302 是否被占用（**不会杀别人的进程**），然后用随机 key
启动真实二进制，覆盖：

- UI 200 / >5000 字节 / 暗色 / 500ms / 相对路径 / 历史表 / GMP 卡片；
- 无 key 拒绝启动（exit=2）；
- 正确 key 的 initialize、错误 key → -32001（HTTP 401 与 error-demo 两路）；
- 5 个工具调用：system_info、run_command 成功与白名单拒绝、file_read 成功与
  路径穿越拒绝、gmp_status（**30201 在线/离线双分支**）、http_get；
- `/api/history` 非空且带 `rpc_code`、`/api/logs` 与 stderr **不含明文 key**；
- stdio：正常 initialize/tools/list/tools/call；错误 key → -32001；
- SIGTERM 优雅退出（exit=0）且端口释放。

可用参数：`--binary PATH`、`--port 30302`、`--verbose`（保留临时日志）。

---

## 6. 停止

```bash
# 前台：Ctrl+C（SIGINT）→ 优雅退出，释放 30302
# 后台/脚本：
pkill -x demo02_mcp
```

只占 **30302**。不监听、不启动、不停止 30201（只读 GET）；不碰
30080 / 39115 / 30200 / 30301。

---

## 7. 安全边界（为什么日志里看不到 key）

1. **启动**：`MCP_API_KEY` 或 `--api-key` 二选一，空 → 退出码 2；
2. **比较**：`ConstantTimeEqual`（常量时间，避免按字节提前返回）；
3. **日志**：只打印 `Fingerprint(key)`（`sha256:` + 前 12 位）与 `MaskKey`（首 2 + `****` + 末 2）；
4. **历史**：参数经 `RedactJson` 脱敏，`History::Add` 再用真实 key 做一次字符串兜底替换；
5. **错误 key**：`initialize` 在进入 `mcp_core` 分发前就被拦截，返回 `-32001`；
6. **HTTP**：`/api/connect` 错 key 返回 401 + `-32001`；其余 API 401；UI 不把 key 写进 URL。

---

## 8. 目录结构

```text
demo/02-mcp-monitor/
├── CMakeLists.txt        # 主构建 & 独立构建双入口，目标名 demo02_mcp
├── main.cpp              # serve / --stdio / --client 三模式入口
├── common.hpp/.cpp       # SHA-256、HTTP GET、/proc、受限 shell、UTF-8 工具
├── history.hpp/.cpp      # 调用历史环形缓冲（脱敏）
├── tools.hpp/.cpp        # 5 个工具的实现与 schema
├── stdio_transport.hpp/.cpp  # 自实现 ITransport（poll + 行协议）
├── mcp_session.hpp/.cpp  # initialize 鉴权、-32001、审计、历史
├── http_server.hpp/.cpp  # 30302 路由 / API / 连接池
├── web_ui.hpp            # 内联暗色 UI（HTML/CSS/JS）
├── client.hpp/.cpp       # agent 客户端（fork/exec + 双管道）
└── README.md             # 本文件
```

---

## 9. 排障

| 现象 | 原因 / 处理 |
|---|---|
| 启动即 `监听 127.0.0.1:30302 失败` | 30302 被占；`ss -ltnp \| grep 30302` 找到旧实例，`pkill -x demo02_mcp` |
| UI 显示「30201 离线」 | `gmp_demo` 没启动；这是**真实状态**，本 demo 不会替你启动它 |
| `gmp_status` 返回 `-32000` | 同上；30201 起来后重试即可 |
| `initialize` 返回 `-32001` | key 不匹配；检查 `MCP_API_KEY` 与请求里的 `params._meta.apiKey` |
| `--client` 卡住 | 子进程启动失败（二进制路径不可执行）；看 `ExecutablePath()` 与权限 |
| `checks=39 failures=1`（端口） | 验收脚本检测到 30302 被占用，先停旧实例再跑 |

---

## 10. 与 Python 参考实现的关系

工作区里的 `scripts/mcp_gmp_server.py` 与 `docs/demos/mcp-gmp.md` 只作为
**协议细节参考**（`params.apiKey` 兼容位置、`-32001`、工具边界）。本 demo 的
启动、运行、验收链路**完全不调用 Python**：server、agent 客户端、Web UI、
GMP 监控全部由 `./.build-gmp/demo02_mcp` 一个 C++ 二进制完成。
