# network 二次滚动（阶段③，2026-11-29 @ `80ab683`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 输入：`network-gap.md` G1–G12 + 阶段①三库源码结论；预算 60 min，只保留「证据可落地 + 回归面可控」的项。
- 方法：对每条候选做「现状核验（file:line）→ 收益估算 → 回归面 → 结论（做/不做/降级）」。

## 1. 三条候选的二次核验

| 候选 | 现状核验 | 收益估算 | 回归面 | 结论 |
|---|---|---|---|---|
| **R1 静态响应序列化零分配**（G3/G10） | `http.cpp:363-370` 每次 `std::string out; reserve(...)`，每请求 1 次 malloc/free（1 KiB 静态路径约 220–260 B）；`serve_connection` 循环外已有持久 `std::array buffer`，却无持久 `wire` | 静态 1 KiB ~8 次 malloc/请求中省 1 次（约 3–6% 分配路径）；N1 比值有望再降 0.5–1% | **低**：新增 `to_string_into(std::string&)`，`to_string()` 改为薄包装，语义/字节输出不变；现有 43 项 HTTP 测试可覆盖 | **做**（阶段④第 1 项） |
| **R2 FdManager 读侧无锁**（G11） | `fd_manager.cpp:16` `get()` 每次 `lock_guard`；但 grep 显示调用点仅 `socket.cpp:799`（Socket 构造）、`:1041/:2202/:2211`（配置），**不在 send/recv 每次循环** | 真实并发争用极低（每连接 1 次 + 每次 set_timeout）；`shared_mutex` 只省读侧互斥，对 N1 无可测收益 | 中：`ContextPtr` 生命周期与 `erase` 竞态（fd 复用 → 旧 context 悬垂），需 RCU/延迟回收 | **不做**：收益不成立，改它是「为架构而架构」；在报告 §10 记录理由，不写代码 |
| **R3 socket 批量 send 合并**（G10） | `http.cpp:2125-2141` 已用 `MSG_MORE` 把响应头与 sendfile 体合并成一个 TCP 段；`Socket::sendv`（`socket.hpp:259`）已存在；内存 body 已在 `to_string` 内拼入同一段 | 再合并只能对「头 + 小文件体」改为「读文件 + writev」，会多一次用户态拷贝（1 KiB），与 sendfile 零拷贝冲突 | 中：改变静态文件发送语义（sendfile → 读+writev），RSS/大文件退化 | **不做**：nginx 同为 writev(头)+sendfile(体)，当前已是同级；G10 降级为「已具备」 |
| **R4 objdump 前后对比**（G4） | WSL2 无 `perf stat`（`perf_event_paranoid=2`）；`objdump -d` 可用 | 指令数可测；改前需旧构建（`.build-net9` 存在，可作改前基线） | 无（只读工具） | **做**（阶段⑤）：`Parser::feed_impl`、`Response::to_string`、`io.cpp poll_once` 三条 |
| **R5 混合场景重放**（G7） | `network.md:530` 明写未重放慢客户端/断连；`serve_connection` 已有 `read_timeout` 预算与 `take_remaining` | 2 条脚本级验证（分片头 3 段发送、半关闭后写） | 无（黑盒） | **做**（阶段⑤） |

## 2. 修正后的本轮范围（1 项开发 + 证据）

1. **开发（1 commit）**：R1「连接级复用响应序列化缓冲」——`Response::to_string_into(std::string&, bool)` + `to_string()` 转调 + `serve_connection` 持久 `wire`。
2. **证据（阶段⑤）**：R4 objdump 三条路径、R5 两场景、L1/L2 `--parse 1000000`、N1 A/B 5 轮、L6 单点变异（改坏 `to_string_into` 的 CRLF → 400 变 200/解析失败）。
3. **不做**：R2/R3（理由如上）、nginx pool、libuv 惰性 socket、HTTP/2 热路径（预算）。

## 3. 风险与回滚

- R1 只新增函数，`to_string()` 保留（Client 路径 `http.cpp:1087/1162` 仍用），可单 commit revert；
- 若 `to_string_into` 与 `to_string` 字节不一致，`test_http_e2e` 与 `test_network_cross` 的字符串断言会红，作为回归门禁；
- 变异验证点在 `to_string_into` 的 `"\r\n"` 收尾（改坏 → 客户端解析 400/超时，红）。
