# network 模块差距矩阵（阶段②，2026-11-29 @ `1a1c39b`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 基准：`docs/reports/t3/module/network.md`（583 行）、`docs/reports/t3/three-piece-why-rest24-2026-11-29.md` §3（network 15 项）。
- 起点事实：N1 静态 1 KiB = **1.0647×**（CV 2.68%/2.58%，5 轮，`network.md:19`）已 ≤1.1×；但 three-piece 记的 8 个未达标格（①❌②🟡③🟡⑤🟡⑥🟡⑦❌⑫🟡⑮🟡）仍未补齐。
- 类型：A=文档/表缺失；B=架构/实现差距；C=环境限制；D=证据缺失。范围=本轮可做（≤60 min）。

## 1. 逐项矩阵

| # | 差距 | 现状证据（file:line / 命令） | 类型 | 本轮动作 | 验收 |
|---|---|---|---|---|---|
| G1 | **无分层图**（应用→HTTP→帧→传输→IO 后端） | `grep -n "分层" network.md` = 0；`network.md:89-91` 只有 Transport 注入点 | A | 阶段⑤「架构 4」出图 + 方向表，写入 `network.md` §10 | 图 + 5 条依赖方向，无反向边 |
| G2 | **无所有权/借用表** | `fd_manager.hpp:18-23` 只写「不拥有 fd」；`network.md:489` 只有 FileBody 生命周期 | A | 阶段⑤补「谁拥有 fd/缓冲/Request/Response」表 | 每个对象有 owner/borrower/释放点 |
| G3 | **HTTP 热路径拷贝未计数** | `network.md` 全文「拷贝」2 处（`:354` CONTINUATION O(n²)、`:489` FileBody） | B/D | `Headers::get` 构造点清零 + 静态响应 wire 拼接次数标注 | 静态 1KB 路径 `string` 构造 ≤2 次（头 + 路径） |
| G4 | **objdump 无本模块前后对比** | 无 `asm-network.md`；`grep -rln objdump docs/reports/t3` 无 network 专属 | D | 阶段⑤对 `Parser::feed_impl` / `io.cpp` 事件出队路径出指令数（本机 + 改前后同目录） | 两条路径给 insn 数 + 改前后差 |
| G5 | **无真 PMU/IPC** | WSL2 `perf_event_paranoid=2`、无 `CAP_PERFMON`；只有 cachegrind L1-sim 4,936 Ir/请求（`l1-evidence-2026-11-28.md`） | C | 阶段⑤标注模拟口径，不伪造 IPC | 报告写「L1-sim，非真 PMU」 |
| G6 | **18 类未建** | 全仓 grep「18 类」仅审计报告自身 | A | 阶段⑤先建前 5 类（HTTP/1 解析、HTTP/2 帧、WS 帧、SSE、Socket 错误） | 5 行表：类/不变量/边界/测试 file:line |
| G7 | **L5 混合场景靠历史记录** | `network.md:516/530` 明写「本轮未重放 2 条历史变异」 | D | 阶段⑤重放 2 条：慢客户端（分片头）、断连（EPIPE/半关闭） | 两场景各 1 条命令 + 期望码 |
| G8 | **第 2 库仅源码调研** | `network.md:581` libuv 只做 `net-industry.md §2` 源码调研 | D | 阶段⑤加 libuv 运行时对照（writev 合并 vs 逐次 write 的 μs/次，同机同缓冲） | 5 维中「批量写」给 2 库数字 |
| G9 | **静态路径仍走 `Header::get()` 构造 string** | `src/network/http.cpp` 内 `get(` 调用点（`If-None-Match`/`Range` 已改 `get_view`，其余待查） | B | 阶段④把剩余热路径改 `get_view` | 静态 1KB 路径 0 次 `std::string` 头值构造 |
| G10 | **静态响应头/体 2 次提交** | `http.cpp:2135 SendAll(wire)` + `:2141 send_file_body`（`sendfile`）；小文件 2 syscall | B | 阶段④头+小 body（≤16 KiB）用 `sendv` 一次 `writev` 提交 | 1 KiB 响应 syscall 从 2→1（`strace -c`） |
| G11 | **`FdManager::get()` 读侧全局 mutex** | `fd_manager.cpp:16-26` 每次 `lock_guard`；`get()` 在 `socket.cpp:799`（构造）、`set_timeout` 路径 | B | 阶段④读侧快照（`shared_mutex` 或原子发布），写侧串行 | 8 线程 `get()` 争用下降（μs/op） |
| G12 | **`Server` 读缓冲固定 8 KiB、无剩余空间语义** | `http.cpp:925/2061 std::array<char,8192>`；nginx `wait_request_handler:377` 用 `b->end - b->last` | B | 阶段④改为「首次 recv 用全缓冲、后续用剩余」并暴露 `buffer_full` 错误 | 8 KiB 头不越界、>8 KiB 头返回 431/400 |

## 2. 本轮不做（附理由）

| 项 | 理由 |
|---|---|
| nginx pool / `ngx_list_t` 移植 | 与 `Headers`（`std::map`）公共 API 冲突，43/43 测试与 100% 覆盖矩阵需重写，收益仅内存碎片 |
| libuv 惰性 socket | 要改 `Socket` 构造即建 fd 的语义与 hook 注册点，回归面 > 收益 |
| HTTP/2/WS 热路径重写 | 本轮预算 60 min，先保 HTTP/1 静态 + IO 事件 |
| 真 PMU（G5） | WSL2 无 `CAP_PERFMON`，容器内不可解；用 cachegrind/llvm-mca 口径并标注 |
| 全量 ctest | `go2cpp_tests` 单体超预算；按目标跑 `a3_network_bench` + 定向单测 |

## 3. 时间盒与落盘节奏

- 0–15 min：①调研（commit `1a1c39b`）+ ②矩阵（本文件）。
- 15–30 min：③二次滚动（3 条架构项：G9/G10/G11 的取舍）+ ④开发第 1 项（G10 sendv 合并）。
- 30–45 min：④第 2 项（G11 读侧快照）+ ⑤ L1/L2 1e6、objdump、L5 重放。
- 45–60 min：⑤ N1 A/B 5 轮 + 架构 4/18 类前 5 + 更新 `network.md` 与矩阵 network 行。
