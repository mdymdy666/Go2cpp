# demo02 · MCP 监控台（C++ · mcp_core · 端口 30302）

> **一句话**：一个纯 C++ 二进制同时扮演 **MCP server**（stdio JSON-RPC 2.0，协议
> `2025-06-18`）与 **Web 监控台**（暗色，30302），用 5 个工具把 Go2Cpp 的 GMP
> 调试面（`127.0.0.1:30201`）暴露给 agent；**演示链路里没有任何 Python**。

本文所有命令都在 WSL 真树 `/UserData/CodexWorkSpace/Go2cpp` 下执行
（注意：不是 `E:\CodexWorkspace\Go2Cpp` 旧副本；旧副本没有 `src/`，改了不生效）。

---

# A. 如何运行（保姆级）

## A0. 前置检查（30 秒）

| 检查 | 命令 | 期望 |
|---|---|---|
| 真树 | `cd /UserData/CodexWorkSpace/Go2cpp && ls src/ include/` | 两个目录都存在 |
| 分支/HEAD | `git log -1 --oneline && git branch --show-current` | `feat/isolated`，HEAD ≥ `dee7f7ff` |
| `mcp_core` 静态库 | `ls -l .build-gmp/mcp/libmcp_core.a` | 存在（约 7.6 MB） |
| 30201 是否要起 | `curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:30201/debug/scheduler` | `200` = 在线；连不上也能跑 demo（会显示「离线」） |
| 30200 是否要起 | 不用 | demo02 只读 30201 的 `/debug/*`，不碰 30200 |
| 30302 是否空闲 | `ss -ltnp \| grep 30302` | 无输出（有旧实例先停，见 A5） |

`30200` 是 `gmp_demo` 的 HTTP 面，`30201` 是它的 debug 面；demo02 只读
`30201` 的 `/debug/{scheduler,events,sync,resources,fibers}`，**不启动、不停止、不写**
任何 GMP 进程。30201 没起时，`gmp_status` 会返回结构化的 `-32000`，UI 显示红点「离线」，
**不会伪造数字**。

## A1. 编译（0 error / 0 warning）

### A1.1 主构建（推荐，产物 `.build-gmp/demo02_mcp`）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 一次性配置：MCP 框架 + demo 目标都要开（.build-gmp 已配过可跳过）
cmake -S . -B .build-gmp -DGO2CPP_WITH_MCP=ON -DGO2CPP_BUILD_DEMOS=ON

# 只编 demo02（链接 mcp_core + go2cpp_network，几十秒）
cmake --build .build-gmp --target demo02_mcp -j4

ls -l .build-gmp/demo02_mcp     # 应存在且可执行
```

实测：`Built target demo02_mcp`，`grep -ci warning` 为 **0**。

| 现象 | 原因 | 处理 |
|---|---|---|
| `No rule to make target 'demo02_mcp'` | 根 `CMakeLists.txt` 没注册 `02-mcp-monitor`，或 `.build-gmp` 没重新 configure | 重新执行上面的 `cmake -S . -B .build-gmp ...` |
| `找不到 .build-gmp/mcp/libmcp_core.a` | 配了 `GO2CPP_WITH_MCP=ON` 但 `mcp_core` 没编过 | `cmake --build .build-gmp --target mcp_core -j4` |
| 找不到 `nlohmann/json.hpp` | 独立构建没带 `mcp/third_party` | 用 A1.2 的独立构建命令 |

### A1.2 独立构建（不碰 `.build-gmp` 的选项）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S demo/02-mcp-monitor -B .build-demo-mcp -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-gmp
cmake --build .build-demo-mcp --target demo02_mcp -j4
ls -l .build-demo-mcp/demo02_mcp
```

独立构建直接链接 `.build-gmp/mcp/libmcp_core.a` 与 `libgo2cpp_*.so`，**不会修改**
`.build-gmp` 的 cache 选项。

## A2. 启动（必须给 API key）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
export MCP_API_KEY='demo-key-2026'      # 换成你自己的随机串
./.build-gmp/demo02_mcp
```

**没有 key 会拒绝启动**（退出码 2）：

```bash
env -u MCP_API_KEY ./.build-gmp/demo02_mcp
# [demo02] 拒绝启动：没有 API key。
# echo $?  -> 2
```

预期 stderr（密钥只显示指纹，**绝不打印明文**）：

```text
[demo02][info][21:43:47.220] MCP 会话初始化：server=go2cpp-mcp-monitor protocol=2025-06-18 tools=5 key_fingerprint=sha256:e1f678959c40
[demo02] Go2Cpp MCP 监控台 v1.0.0
[demo02] API-key 指纹: sha256:e1f678959c40（明文不打印，日志已脱敏）
[demo02] 工具: gmp_status / run_command / system_info / file_read / http_get
[demo02] GMP 监控目标: http://127.0.0.1:30201（只读 GET，不会替你启动）
[demo02] Web UI: http://127.0.0.1:30302/
[demo02] 模式: serve（30302 HTTP）
[demo02][info][21:43:47.221] HTTP 服务已启动：http://127.0.0.1:30302/（worker=6）
```

- 终端直接运行时 `stdin` 是 TTY，**不会**启动 stdio 线程（避免抢键盘）；
- 被 agent 当子进程（stdin 是管道）启动时，serve 模式会同时处理 stdio；
- 只跑 stdio：`./.build-gmp/demo02_mcp --stdio`（不监听 30302）；
- 跳过 stdio：`--no-stdio`。

## A3. 浏览器打开

| 入口 | 地址 | 说明 |
|---|---|---|
| 本机 | `http://127.0.0.1:30302/` | 直接访问 |
| 公网反代 | `https://8.148.80.173:30001/demo/02/` | 页面所有请求走相对路径 `./api/...`，反代到 `/demo/02/` 即可用；若打不开先查公网反代是否把该前缀转到本机 30302 |

实测首屏 `curl -s localhost:30302/ | wc -c` = **31737** 字节（> 5000）。

## A4. 每个按钮点下去会看到什么

| 操作 | 预期（真实行为） |
|---|---|
| 顶部状态灯 | 服务绿点；`GMP 30201` 在线=绿点「在线」，30201 没起=红点「离线」+ 错误条 |
| 输入 key（password 框）→「连接」 | 显示「已连接：protocol 2025-06-18，key 指纹 sha256:…」；错误 key 显示 `-32001 unauthorized` |
| 「列工具」 | toast：`tools/list 返回 5 个工具：gmp_status, run_command, system_info, file_read, http_get` |
| 「清空历史」 | 历史表清空、分页回到第 1 页，审计日志多一条「调用历史已清空」 |
| 「错误 key → -32001」 | 红色 toast `code=-32001 message=unauthorized: invalid api key`，历史表新增一条 `ui/error/initialize` |
| 「错 key 直连 HTTP → 401 / -32001」 | 红色提示 `HTTP 401 · code=-32001 · {"error":{...}}`（**完整响应原文**）；审计日志多一条 `/api/connect 拒绝` |
| 「未知工具 → -32001」 | `code=-32001 message=unknown tool: not_a_real_tool` |
| 「白名单拒绝 → -32602」 | `code=-32602 message=安全拒绝：命令前缀不在白名单内…` |
| `gmp_status` 卡片 →「调用 gmp_status」 | 30201 在线：返回 5 个端点 JSON（含 P/M/runnable/runqueue 摘要）；离线：红字 `-32000` 结构化错误。**不伪造数据** |
| `run_command` 卡片（默认 `ls demo`） | `exit_code:0` + `stdout`（demo 目录列表），历史表耗时列有真实毫秒数 |
| `system_info` 卡片 | pid/ppid/线程/RSS/CPU 时间/uname/limits |
| `file_read` 卡片（默认 `docs/demos/mcp-gmp.md`） | `bytes/lines/content`；路径越界红字拒绝（路径穿越） |
| `http_get` 卡片（默认 `30201/debug/scheduler`） | 30201 在线：status 200 + JSON；离线：连接错误 |
| 实时 GMP 摘要 | 在线时每 500ms 刷新 P/M/running/runnable/tasks/machines/sync/RSS/threads/runqueue；离线显示错误原因 |
| 调用历史表 | 列：`#/时间/来源/类型/工具/参数/耗时/结果/摘要`；`err -32001`、`err -32602` 可区分 |
| 历史筛选/分页 | 「全部 / 仅工具调用 / 仅错误」筛选；每页 20 条，上一页/下一页；顶部有「工具聚合：gmp_status 1 次/0ms · run_command 1 次/4ms」 |
| 审计日志 | 与 stderr 同款，key 只出现指纹（`sha256:…`） |

## A5. 停止 / 清理

```bash
# 前台：Ctrl+C（SIGINT）→ 优雅退出，释放 30302
# 后台：先找 pid，再 SIGTERM（不要 pkill -x，避免误杀别人的同名进程）
ss -ltnp | grep 30302          # 例：users:(("demo02_mcp",pid=12345,...))
kill <pid>
```

清理构建产物（可选）：

```bash
rm -rf .build-demo-mcp         # 独立构建目录
rm -rf demo/02-mcp-monitor/screenshots   # 验收截图
```

demo02 只占 **30302**；不监听、不启动、不停止 30201；不碰 30080/39115/30200/30301。

## A6. 常见问题（排障）

| 现象 | 原因 / 处理 |
|---|---|
| 启动即 `监听 127.0.0.1:30302 失败` | 30302 被占；`ss -ltnp \| grep 30302` 找到旧实例，`kill <pid>` |
| UI 显示「30201 离线」/ 红点 | `gmp_demo` 没启动；这是**真实状态**，demo 不会替你启动它 |
| `gmp_status` 返回 `-32000` | 同上；30201 起来后重试即可 |
| `gmp_status` 返回 `-32602` | `endpoint` 不在 5 个枚举内（参数错误） |
| `initialize` 返回 `-32001` | key 不匹配；检查 `MCP_API_KEY` 与请求 `params._meta.apiKey` / `X-MCP-Key` |
| 页面 200 但 GMP 区显示 `-` | 还没点「连接」；连接后 500ms 轮询才开始 |
| 公网 `/demo/02/` 白屏 | 检查反代是否转发 `/demo/02/` 到 `127.0.0.1:30302/`，且保留路径前缀；页面本身只用相对路径 |
| `checks=49 failures=1`（端口） | 验收脚本检测到 30302/30304+ 被占，先停旧实例再跑 |

## A7. 一键验收（49 项）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo02.py
# 末行固定为：checks=49 failures=0
```

脚本自己检查 30302/30304–30353 是否被占（**不会杀别人的进程**），然后用随机 key
启动真实二进制，覆盖：

- UI 200 / >5000 字节 / 暗色 / 500ms / 相对路径 / 历史表 / GMP 卡片 / runqueue / 分页与 HTTP 401 按钮；
- 无 key 拒绝启动（exit=2）；
- 正确 key initialize、错误 key → `-32001`（HTTP 401 与 error-demo 两路）；
- 5 个工具：system_info、run_command 成功与白名单拒绝、file_read 成功与穿越拒绝、
  gmp_status（**30201 在线 + 独立离线实例双分支**）、http_get；
- `/api/history` 非空、带 `rpc_code`、`elapsed_ms`、`preview`；
- `/api/logs` 与 stderr **不含明文 key**；
- stdio：正常 initialize/tools/list/tools/call；错误 key → `-32001`；
- SIGTERM 优雅退出（exit=0）且端口释放。

离线分支不依赖 30201 真的挂掉：脚本用 `--gmp-base http://127.0.0.1:39999`
起第二个实例（30304–30353 中挑空闲端口），断言 `gmp_status` 返回
`isError + error_code=-32000`，再优雅退出。

可用参数：`--binary PATH`、`--port 30302`、`--verbose`（保留临时日志）。

## A8. agent 侧客户端 / 手工 stdio

```bash
export MCP_API_KEY='demo-key-2026'
./.build-gmp/demo02_mcp --client          # 纯 C++ 客户端：fork/exec 自己 --stdio
```

预期 6 步：initialize → tools/list → gmp_status → run_command → system_info → file_read，
末行 `[client] 完成：6/6 步骤成功`。key 只通过环境变量传给子进程，
`/proc/<pid>/cmdline` 看不到明文；子进程 stderr 丢弃。

手工 stdio（不经过 Web）：

```bash
export MCP_API_KEY='demo-key-2026'
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"manual"},"_meta":{"apiKey":"demo-key-2026"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"run_command","arguments":{"command":"ls demo"}}}' \
  | ./.build-gmp/demo02_mcp --stdio
```

预期：第一行 `protocolVersion=2025-06-18`；第二行 5 个工具；第三行 `exit_code:0`。
**错误 key 的第一行是 `-32001`。**

## A9. API 速查（30302）

除 `/healthz`、`/api/status`、`/` 外，所有 `/api/*` 都要求 `X-MCP-Key`（也支持
query `?key=...` 或 JSON body `{"apiKey":"..."}`）。

```bash
KEY='demo-key-2026'
BASE=http://127.0.0.1:30302

curl -s "$BASE/" | wc -c                        # 31737（> 5000）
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
| `/api/gmp` | GET | key | GMP 摘要（800ms 缓存） |
| `/api/error-demo` | GET/POST | 部分 | `mode=bad-key` 无需 key；`unknown-tool`/`whitelist`/`bad-params` 需 key |
| `/api/logs` | GET | key | 审计日志（key 已脱敏） |
| `/api/reset` | GET/POST | key | 清空历史 |

---

# B. 讲解意义（给面试官 / 评委）

## B1. 这个 demo 展示什么能力

**一句话**：用项目自带的 `mcp_core` 在 C++ 里实现一个符合 MCP `2025-06-18`
规范的本地 server，并叠加一个可观测 Web 控制台——**协议、鉴权、工具边界、审计、
UI 全部在一个二进制里，没有 Python 胶水**。

具体能力：

1. **协议实现**：JSON-RPC 2.0 的 `initialize` / `tools/list` / `tools/call`，
   `stdout` 只写协议帧、日志走 `stderr`；错误码语义与 MCP 对齐（`-32001` 工具不存在/未授权、
   `-32602` 参数错误、`-32700` 解析错误）。
2. **工具抽象**：5 个工具（`gmp_status` / `run_command` / `system_info` /
   `file_read` / `http_get`）用同一套 `ToolResult`（`content` + `structuredContent` +
   `isError`）返回，既有给模型看的文本，也有给程序用的结构化字段。
3. **安全边界**：启动强制 API key；`initialize` 收口鉴权；错 key 在进入分发前
   返回 `-32001`；日志/历史只保留 `sha256:` 指纹；`run_command` 白名单 + 元字符拒绝；
   `file_read` realpath 前缀校验防穿越。
4. **可观测性**：30302 的 UI 每 500ms 拉真实 GMP 摘要与调用历史；每个工具的耗时、
   返回摘要、错误码都进历史表，可筛选/分页；错误按钮能**一键复现** `-32001`（含 HTTP 401 原文）。
5. **零 Python 链路**：server、agent 客户端（`--client`）、Web UI、GMP 只读监控
   全部由 `./.build-gmp/demo02_mcp` 一个二进制完成。

## B2. 基座调用 file:line 表（协议层 / 传输层 / 分发 / 网络 / 鉴权）

> 行号基于当前 HEAD（`feat/isolated`，2026-12-04）；文件路径相对真树根。

### B2.1 协议层（JSON-RPC 2.0 + MCP 类型）

| 能力 | 基座 file:line | 说明 |
|---|---|---|
| 错误码枚举 | `mcp/include/mcp/protocol/json_rpc.hpp:40` | `RpcError`：`-32700/-32600/-32601/-32602/-32603/-32001` |
| `-32001` 定义 | `mcp/include/mcp/protocol/json_rpc.hpp:47` | `kToolNotFound = -32001`（demo 复用它表示未授权/未知工具） |
| 错误帧构造 | `mcp/include/mcp/protocol/json_rpc.hpp:97` | `MakeError(id, code, message, data)` |
| 请求校验 | `mcp/src/protocol/json_rpc.cpp:25` | `ParseRequest`：`jsonrpc=="2.0"`、`method` 非空、`id` 类型 |
| 错误帧实现 | `mcp/src/protocol/json_rpc.cpp:81` | 生成 `{"jsonrpc":"2.0","id":…,"error":{code,message,data}}` |
| 工具返回类型 | `mcp/include/mcp/protocol/types.hpp:42` | `ToolResult`：`content` / `structuredContent` / `isError` |
| 工具上下文 | `mcp/include/mcp/protocol/types.hpp:76` | `ToolContext`：`arguments`（及扩展字段） |
| 协议版本 | `mcp/include/mcp/server/server.hpp:58` | `protocol_version = "2025-06-18"` |

### B2.2 分发 / 注册（mcp_core 的 Server 与 Registry）

| 能力 | 基座 file:line | 说明 |
|---|---|---|
| Server 类 | `mcp/include/mcp/server/server.hpp:74` | 持有 `Registry`，纯函数式 `HandleMessage` |
| 消息入口 | `mcp/include/mcp/server/server.hpp:97` | `std::optional<std::string> HandleMessage(const std::string&)` |
| 分发实现 | `mcp/src/server/server.cpp:125` | 解析 → 按 method 分发 → 编码 |
| initialize | `mcp/src/server/server.cpp:216` | 返回 `protocolVersion` / `capabilities` / `serverInfo` |
| tools/list | `mcp/src/server/server.cpp:222` | 调 `Registry::ToolList` |
| tools/call | `mcp/src/server/server.cpp:225` | 取 `params.name/arguments`，校验后调用 |
| 工具调用 | `mcp/src/server/server.cpp:317` | `m_registry.InvokeTool(tool_name, context)` |
| Registry 类 | `mcp/include/mcp/server/registry.hpp:54` | 工具表 + 监听器 |
| 调用接口 | `mcp/include/mcp/server/registry.hpp:99` | `std::optional<ToolResult> InvokeTool(...)` |
| 注册实现 | `mcp/src/server/registry.cpp:75` | `RegisterTool`（demo 的 5 个工具在此注册） |
| 调用实现 | `mcp/src/server/registry.cpp:206` | `InvokeTool`：查表 → 执行 handler → 包装错误 |

### B2.3 传输层（stdio）

| 能力 | 基座 file:line | 说明 |
|---|---|---|
| 传输接口 | `mcp/include/mcp/transport/transport.hpp:30` | `ITransport`（读写帧的抽象） |
| 参考实现（私有头） | `mcp/src/transport/stdio_transport.hpp:26` | `StdioTransport`：独立 native 写线程 + 队列 |
| demo 自实现 | `demo/02-mcp-monitor/stdio_transport.cpp` | 因为 `mcp/src/transport/*` 不在公开 include 路径；demo 用 `poll()` + 行协议实现同一 `ITransport`，行为对齐（stdout 只协议帧） |

### B2.4 网络 / HTTP 基座（30302 的 server 与 30201 的 client）

| 能力 | 基座 file:line | 说明 |
|---|---|---|
| TCP 监听 | `include/go2cpp/network/socket.hpp:505` | `net::ListenTCP(host, port)`，demo 在 `http_server.cpp:126` 使用 |
| HTTP 客户端 | `include/go2cpp/network/http.hpp:487` | `http::Client`；demo 用它 GET 30201 |
| 便捷 GET | `include/go2cpp/network/http.hpp:579` | `http::Get(url, timeout)` |
| Server 选项 | `include/go2cpp/network/http.hpp:724` | `read_timeout` / `write_timeout`（demo 设 2s/5s） |
| HTTP Server | `include/go2cpp/network/http.hpp:743` | `http::Server`（路由 + fallback） |
| 路由注册 | `include/go2cpp/network/http.hpp:758` | `Server::route(Method, path, Handler)` |
| 单连接处理 | `include/go2cpp/network/http.hpp:769` | `Server::serve_connection(conn, …)`（一个连接只在一个 worker 内串行） |

### B2.5 JSON / 鉴权 / 工具 / UI（demo 自身）

| 能力 | demo file:line | 说明 |
|---|---|---|
| JSON 类型 | `demo/02-mcp-monitor/common.hpp:26`、`:31` | `#include <nlohmann/json.hpp>`；`using json = nlohmann::json`（与 mcp_core 同一实现） |
| 常量时间比较 | `demo/02-mcp-monitor/mcp_session.cpp:143` | `CheckKey` → `ConstantTimeEqual` |
| initialize 收口 | `demo/02-mcp-monitor/mcp_session.cpp:246`–`:247` | `ExtractKey` + `CheckKey`，失败即 `-32001` |
| 错误帧 | `demo/02-mcp-monitor/mcp_session.cpp:252` | `ErrorFrame(id, kToolNotFound, …)` |
| 历史记录 | `demo/02-mcp-monitor/mcp_session.cpp:393` | `RecordHistory`（kind/source/tool/耗时/preview） |
| GMP 摘要 | `demo/02-mcp-monitor/mcp_session.cpp:470` | `GmpSummary()` 聚合 30201 五个端点（含 runqueue） |
| 历史脱敏 | `demo/02-mcp-monitor/history.cpp:43` | `History::Scrub`（真实 key 兜底替换） |
| 白名单 | `demo/02-mcp-monitor/tools.cpp:46` | `kAllowedPrefixes`（curl/ls/cat/ss/pgrep/head/tail） |
| gmp_status | `demo/02-mcp-monitor/tools.cpp:400` | 5 端点 + 顶层 P/M/runnable/runqueue 摘要 |
| run_command | `demo/02-mcp-monitor/tools.cpp:433` | 前缀 + 元字符校验 → fork/exec → 截断 |
| file_read | `demo/02-mcp-monitor/tools.cpp:546` | `docs/demos/**` + realpath 前缀 |
| http_get | `demo/02-mcp-monitor/tools.cpp:616` | 仅 `http://`、拒 userinfo/云元数据 |
| 路由 | `demo/02-mcp-monitor/http_server.cpp:218` | `/`、`/healthz`、`/api/*` 注册 |
| tools/call API | `demo/02-mcp-monitor/http_server.cpp:417` | 校验 key → 构造 JSON-RPC → 计时 |
| 错误演示 | `demo/02-mcp-monitor/http_server.cpp:501` | `bad-key` / `unknown-tool` / `whitelist` / `bad-params` |
| 无 key 拒绝 | `demo/02-mcp-monitor/main.cpp:263` | 空 key → 退出码 2 |
| key 掩码输入 | `demo/02-mcp-monitor/web_ui.hpp:172` | `<input type="password">` |
| HTTP 401 按钮 | `demo/02-mcp-monitor/web_ui.hpp:185` | 真实 `POST /api/connect`（错误 key） |
| runqueue 显示 | `demo/02-mcp-monitor/web_ui.hpp:216` | GMP 摘要第 11 格 |
| 历史表 | `demo/02-mcp-monitor/web_ui.hpp:277`、`:298` | 筛选/分页/聚合 + 9 列数据 |

## B3. 技术难点与设计取舍

1. **为什么 agent 侧用 stdio，而不是 HTTP？**
   MCP 的本地 server 标准传输就是 stdio：宿主（Claude Desktop 等）直接 fork 子进程，
   一行一个 JSON-RPC 帧，没有端口、没有 CORS、没有网络暴露面；代价是 `stdout`
   必须**只能是协议帧**，所有日志/审计必须走 `stderr`（demo 的 `AuditLog::Add`
   第一出口就是 stderr）。30302 的 HTTP 只服务「人看的 UI / curl 验收」，不是
   MCP 传输本身，两者共用同一 `McpSession`，所以 agent 调用与浏览器调用出现在
   同一份历史里。
2. **API-key 为什么收口在 `initialize`？**
   规范没有定义鉴权，鉴权必须在宿主/传输层做。demo 的选择是：stdio 会话第一次
   `initialize` 校验 `params._meta.apiKey`，通过后才置 `stdio_authorized_`；HTTP
   每个请求校验 `X-MCP-Key`（也支持 body/query）。错误 key 在进入 `mcp_core`
   分发**之前**就返回 `-32001`，所以攻击者连 `tools/list` 都拿不到——避免
   「先列工具再爆破」的信息泄漏。
3. **`run_command` 白名单不是沙箱。**
   它只做前缀匹配（`curl `/`ls `/`cat `/…）+ 拒绝 `; | & \` $ > <` 等元字符，
   目的是演示「最小权限 + 明确拒绝」，不是安全隔离：`cat ` 前缀本身能读任意
   可读文件，`ls` 也能枚举目录。真要隔离需要容器/seccomp/只读挂载；demo 把这条
   边界写进 README（已知边界），不假装它是沙箱。
4. **8 KiB / 64 KiB / 512 KiB 截断是为了保护上下文。**
   `gmp_status` 单端点正文 8 KiB、`http_get` 64 KiB、`file_read` 512 KiB；
   超过就置 `truncated=true`。MCP 的返回会进入模型上下文，无上限会把 context
   打爆，也会让历史表/审计日志膨胀。
5. **800ms 缓存：UI 500ms 轮询不能把 30201 打爆。**
   `gmp_status` 全端点结果缓存 800ms，`/api/gmp` 直接复用它；单端点调用不缓存，
   保证「点某个端点」看到的是即时值。
6. **相对路径 + 内联 UI：单二进制交付。**
   所有请求用 `./api/...`，在 `/` 和 `/demo/02/` 反代下都能工作；UI 是 C++ 里的
   raw string，不引 node_modules，保证「一个二进制 + 一个 README」即可演示。
7. **为什么 demo 自己实现 stdio transport？**
   `mcp/src/transport/stdio_transport.hpp` 是私有头，不在 `mcp/include` 的公开
   安装面；demo 用 `ITransport` 接口 + `poll()` 实现同样语义（行协议、stdout
   只写帧），既复用了 `mcp_core` 的协议/分发，又不依赖私有头。

## B4. 和工业界对标

| 对标物 | 相同点 | 不同点 / 本 demo 的取舍 |
|---|---|---|
| **MCP 2025-06-18 规范** | 同样的 `initialize` → `tools/list` → `tools/call`；JSON-RPC 2.0 错误码；`content` 文本块 + `structuredContent` | 规范本身不定义鉴权，demo 用 API-key；规范的工具发现是 `tools/list`，demo 额外在 HTTP 暴露 `/api/tools` |
| **Claude Desktop 的 MCP** | 同样是「宿主 fork 本地 stdio server」；同样在 `initialize` 交换 `clientInfo`/`serverInfo` | Claude Desktop 由宿主管理 server 进程与权限；demo 自带 server + UI + 自检脚本，便于脱离宿主演示 |
| **LangChain tool calling** | 都是「工具 schema + 模型选择工具 + 结构化结果」 | LangChain 是进程内 Python 抽象，工具与模型同进程；MCP 是**跨进程协议**，工具由 server 自描述、可独立部署、可换语言实现；demo 的 server 是 C++，客户端也可以是任意语言 |
| **OpenAI function calling** | 工具名/参数 JSON Schema/结果回填的思路一致 | function calling 把工具定义放在请求里；MCP 把工具发现做成协议方法（`tools/list`），server 可动态增删工具（`Registry` 的监听器就是为此设计） |

## B5. 可复算的数字（当前环境实测）

| 指标 | 数值 | 复算方式 |
|---|---|---|
| 工具数 | **5** | `curl -H "X-MCP-Key: $KEY" localhost:30302/api/tools` |
| 错误 key | **`-32001`** | `curl -i -X POST localhost:30302/api/connect -d '{"apiKey":"wrong"}'` → HTTP 401 + `{"error":{"code":-32001,...}}` |
| 白名单拒绝 | **`-32602`** + `isError=true` | `curl .../api/call -d '{"tool":"run_command","arguments":{"command":"rm -rf /"}}'` |
| 日志不含 key | **0 次命中** | `grep -c "$MCP_API_KEY" /tmp/demo02.log` → 0；`/api/logs` 同样只含 `sha256:` |
| 验收 | **checks=49 failures=0** | `python3 scripts/verify_demo02.py` |
| UI 首屏 | **31737 字节**（>5000） | `curl -s localhost:30302/ \| wc -c` |
| GMP 真实数字（30201 在线） | **P=4 / M=4 / running=true / runnable=0 / runqueue={local_total:0, global:0}** | `curl -H "X-MCP-Key: $KEY" localhost:30302/api/gmp` 的 `summary` |
| mcp_core 符号 | **187 个 `mcp::` 符号** | `nm -C .build-gmp/demo02_mcp \| grep -c "mcp::"` |
| 编译告警 | **0 warning** | `cmake --build .build-gmp --target demo02_mcp -j4 2>&1 \| grep -ci warning` |

---

## C. 目录结构

```text
demo/02-mcp-monitor/
├── CMakeLists.txt            # 主构建 & 独立构建双入口，目标名 demo02_mcp
├── main.cpp                  # serve / --stdio / --client 三模式入口
├── common.hpp/.cpp           # SHA-256、HTTP GET、/proc、受限 shell、UTF-8 工具
├── history.hpp/.cpp          # 调用历史环形缓冲（脱敏、耗时、preview）
├── tools.hpp/.cpp            # 5 个工具的实现与 schema
├── stdio_transport.hpp/.cpp  # 自实现 ITransport（poll + 行协议）
├── mcp_session.hpp/.cpp      # initialize 鉴权、-32001、审计、GMP 聚合
├── http_server.hpp/.cpp      # 30302 路由 / API / 连接池
├── web_ui.hpp                # 内联暗色 UI（HTML/CSS/JS，含筛选/分页/错误演示）
├── client.hpp/.cpp           # agent 客户端（fork/exec + 双管道）
├── screenshots/              # Playwright 验收截图（ui-dashboard.png / ui-history.png）
└── README.md                 # 本文件
```

## D. 安全边界（为什么日志里看不到 key）

1. **启动**：`MCP_API_KEY` 或 `--api-key` 二选一，空 → 退出码 2；
2. **比较**：`ConstantTimeEqual`（常量时间，避免按字节提前返回）；
3. **日志**：只打印 `Fingerprint(key)`（`sha256:` + 前 12 位）与 `MaskKey`（首 2 + `****` + 末 2）；
4. **历史**：参数经 `RedactJson` 脱敏，`History::Add` 再用真实 key 做一次字符串兜底替换；
5. **错误 key**：`initialize` 在进入 `mcp_core` 分发前就被拦截，返回 `-32001`；
6. **HTTP**：`/api/connect` 错 key 返回 401 + `-32001`；其余 API 401；UI 不把 key 写进 URL。

## E. 与 Python 参考实现的关系

工作区里的 `scripts/mcp_gmp_server.py` 与 `docs/demos/mcp-gmp.md` 只作为
**协议细节参考**（`params.apiKey` 兼容位置、`-32001`、工具边界）。本 demo 的
启动、运行、验收链路**完全不调用 Python**：server、agent 客户端、Web UI、
GMP 监控全部由 `./.build-gmp/demo02_mcp` 一个 C++ 二进制完成。
