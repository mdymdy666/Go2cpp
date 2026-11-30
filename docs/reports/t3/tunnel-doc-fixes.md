# tunnel 文档/证据矛盾修正（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；
> 开工/收尾 `git log -1` = `ff54470c20fedc0af565996fd56dff347d47a438`（≥ff54470）。
> **只读 src/include**：核实期间另一 agent 正在工作树实施 P0 修复（`protocol.hpp`/`server.hpp`/`client.hpp`/
> `server.cpp`/`client.cpp`，未提交）。下文「代码 Y」以该工作树快照为准，行号为快照行号、提交后可能漂移。
> 修正 3 个文件 + 本报告；未 commit；未改 src/include/tests；临时脚本已删。

## 逐条核实

| # | 文档说 X | 代码 Y（file:line / 符号） | 处理 |
|---|---|---|---|
| 1 flags（2 vs 4） | `protocol.hpp:36` 注释 `HELLO ... flags(2)`；tunnel.md §3 把 HELLO 位语义写在帧头 flags 行 | HELLO 载荷 `Hello::flags` 是 **U32 / 4 B**（`EncodeHello`/`DecodeHello` 用 `U32`）；12 B 帧头 flags 是 **2 B 保留恒 0**（无位定义） | 已改 tunnel.md：分开两处 flags、写明 4 B U32；`protocol.hpp:36` 属 src（只读）→ 待代码 owner |
| 2 队列（256 vs 512 KiB） | tunnel.md「RelayPipe 有界队列（256 KiB）」 | `PipeConfig::queue_cap = 512 KiB`（server.cpp:1503 / client.cpp:799）；256 KiB 是合并读块 `copy_buf`（server.cpp:1502） | 已改 512 KiB，并注明 256 KiB 是 `copy_buf`、不是队列 |
| 3 90 s 释放 | tunnel.md §7.5「无 Content-Length 的响应会走到 90 s 心跳超时才释放流」 | **不存在流级 90 s 定时器**：`idle_timeout_ms=90000` 是会话级（mux.hpp:124），心跳 15 s（mux.hpp:126）发 PING、PONG 刷新 `m_last_rx_ms`（mux.cpp:1179），`now-last>90s`（mux.cpp:1225-1227）永不成立 | 已改文档为事实；§7.5 保留「P0-1 修复后复核」标注（见待更新） |
| 4 C21 归因 | 任务前提：`mingw-remaining-6.md` 写 C21「88.42 s 提前结束 + >40 min 挂起」 | 该文件无 C21/tunnel/88.42（`grep` 0 命中；`git log -p --all` 0）；C21 现存记录只有「示例挂起、原因未定位」（ISSUES-LEDGER:42/135、task4:182）；88.42 s / >40 min 属 **C1 `relay_lease_90s`**（ISSUES-LEDGER:12、module/relay.md:53/158） | 已在两份报告加更正注记；`tunnel-audit.md` 的「C21 错记」断言未在现存文档复现（该文件只读，未改） |
| 5 max-streams 默认 | tunnel.md 参数表 server 256 / client 128 | 工作树已统一 `kDefaultMaxStreams=1024`（protocol.hpp；server.hpp:81、client.hpp:80）；客户端超限回 503 + `_streams_rejected_total`（client.cpp）；HEAD ff54470 仍 256/128 | 已改参数表 + 状态注；`--help` 仍印旧值（server_main.cpp:97、client_main.cpp:84），代码待同步 |
| 6 quickstart 入口 | tunnel.md 无 quickstart 链接（审查 T-09） | `docs/modules/tunnel-quickstart.md` 自 0891cb9 存在 | 已在 tunnel.md 顶部与 §4.1 链接 |

## 待更新（★）

> **2026-11-22 复核（`6573734`）**：第 1 项（HEAD/304 流泄漏）已由 `ee7117b` 修复并进 HEAD，`ResponseCompletionGuard` 已在 HEAD 的 `src/tunnel/server.cpp`；第 2 项（max-streams 1024）已由 `64c1cd5` 提交、`--help` 由 `aa10aa9` 同步；第 3 项仍属 src（只读），未改。原文保留作历史快照。

1. **90 s / 无长度响应**：P0-1 已落地 HEAD/204/205/304 + `Content-Length: 0` 完成判定（工作树未提交，
   `ResponseCompletionGuard`），但 chunked / 无 Content-Length 仍未加连接级 idle 上限；修复提交后复核 tunnel.md §7.5。
2. **max-streams 1024**：工作树未提交（T-02/P0-2）；提交后把 §4.2/§4.3/§7.3 的「工作树」状态注改为
   「已修复 @<hash>」。`--help` 文本未同步，属代码未完成项。
3. **`protocol.hpp:36`** 的 `flags(2)` 注释错误：src 只读，未改，需代码 owner 修正；
   另 `tunnel-audit.md` T-07 引的是 `protocol.hpp:29`，实际注释在 `:36`（审查行号偏差，该文件只读未改）。

## 证据命令（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
grep -n 'flags' include/go2cpp/tunnel/protocol.hpp
grep -n 'queue_cap' src/tunnel/server.cpp src/tunnel/client.cpp
grep -n 'idle_timeout_ms\|m_last_rx_ms' include/go2cpp/tunnel/mux.hpp src/tunnel/mux.cpp
grep -rn '88.42' docs/reports/t3/    # 只有 C1 relay 条目（及 tunnel-audit 对错记的说明），无 tunnel 计时记录
```

## 修正文件

- `docs/modules/tunnel.md`（+45/-13）
- `docs/reports/t3/mingw-remaining-6.md`（+6）
- `docs/reports/t3/task4-phase3-report.md`（+6）
- `docs/reports/t3/tunnel-doc-fixes.md`（本文件，新增）

未 commit；未改 src/include/tests。
