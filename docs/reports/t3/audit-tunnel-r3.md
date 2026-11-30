# tunnel D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：挑战 r1「P1=2」与 r2「P1 不修缺兼容方案」，用真实协议场景构造反例；验证「不修」的理由是否成立。基线 `b622627`。

## 挑战记录

| # | 被挑战的声明 | 反例构造 | 结果 |
|---|---|---|---|
| E1 | 「CLOSE 当 FIN 用，已足够」 | HTTP/1 半关闭：客户端发完请求后 `shutdown(SHUT_WR)` 等响应 → 对端收到 CLOSE 即 `MarkPeerClosed`（`mux.cpp:1119-1127`），本端 `Write` 查 `m_eof` 失败（`mux.hpp:218-219`）→ **响应无法回写**；`EofClosingStream`（`net.cpp:2141-2157`）进一步把 EOF 翻译成全关 | **反例成立：T-1 P1** |
| E2 | 「CLOSE code 无实际影响」 | 构造对端因队列溢出发 CLOSE(code=1) 与正常关闭(code=0)：`DecodeClose` 解出 `close.code` 后只读 `stream_id`（`mux.cpp:1110-1128`），`MuxStream` 无字段保存 → 上层看到同一「peer close」，无法决定是否重试 | **成立：T-2 P1** |
| E3 | 「不修的理由是改动风险高于收益」 | 当前实现收到 CLOSE 已 `erase` 流 + 置 `m_eof`，本质已是「双向断」；引入 `write_closed` 状态不会比现状更危险；报告未量化风险 | **理由不成立**：不修不是「避免升级为双向断」，现状已是双向断 |
| E4 | 「max_streams 上限把内存收到 1024×8 MiB」 | 1024 × 8 MiB = **8 GiB**/会话（非报告 §8.5 #8 写的 2 GiB——该数字按 256 流算）；且 `max_streams` 默认值需以 `mux.hpp`/`server.hpp` 为准 | **成立为 P2 事实修正**：最坏排队内存被低估 4 倍（256→1024 流） |
| E5 | 「#3 已修，Close 后能排空」 | 读 `MuxStream::Read`：先取队列，空才 EOF；Close 后 `m_closed=true` 但队列保留 | **成立**：#3 修复有效 |
| E6 | 「#10 CLOSE 绝不丢」 | 白盒队列满时走同步降级发送；报告有变异红/绿证据 | **成立** |
| E7 | 「splice fd 无 UAF」 | `SplicePipe` 不拥有 fd，三个 `shared_ptr` 存活到 `Run` 返回；但取消路径 `Shutdown` 截断（T-5）不是 UAF | **成立**：无 UAF，T-5 维持 P2 |

## 结论

- T-1/T-2 的反例均成立，且「不修」的理由（避免双向断）与现状矛盾：**当前就是双向断**，不存在「改错才会双向断」。
- T-3 的最坏内存数字应修正为 8 GiB（1024 流 × 8 MiB），报告 §8.5 #8 的 2 GiB 基于 256 流，已过时。
- 最终：**P0=0，P1=2，P2=3，P3=0**；第 3 轮仍有 P1 → tunnel **未收敛 ❌**。原因：mux 无 half-close / CLOSE code 不可观测，报告以「协议扩展成本高」为由不修，但未给兼容方案与规避契约。
