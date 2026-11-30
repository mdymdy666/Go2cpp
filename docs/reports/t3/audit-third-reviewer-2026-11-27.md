# 第三名独立 reviewer：D-1 严格性补足（5 模块 P1 确认/反驳）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `a956796`（真树 `/UserData/CodexWorkSpace/Go2cpp`，**非** E: 旧副本）。复核期间 HEAD 前进到 `64e3e6a`（仅 `docs/reports/t3` 新增，`src`/`include` 无 diff），代码证据不变。只读审查，未跑测试。
> 方法：不采信前两位结论，逐条回源码复核 `mux.hpp/mux.cpp/protocol.cpp/net.cpp`、`kv.cpp/kv.hpp`、`http2/connection.cpp`、`fast_channel.hpp`、`futex.hpp/atomic_file.cpp/net_types.hpp`。
> **工作区有在途修复**：`mux.hpp/protocol.hpp/mux.cpp/test_mux_session.cpp`（+274/−15，含 `CloseCode/ShutdownWrite/close_code/peer_write_closed`）。本报告只对 HEAD 负责，不评价、不预支该 diff。

## 一、tunnel：P1=2（同意计数，限缩第二条的分级理由）

- **TB-1（无 half-close）确认成立**：`mux.hpp:203-204` 只有 `m_closed`/`m_eof` 两个原子布尔；`MuxStream::Write` 在 `mux.cpp:484-490` 见 `m_eof` 即返回错误；本端 `Close()`（`mux.cpp:507-538`）只发 `CLOSE(code=0)` 并删流；接收侧 `mux.cpp:1109-1127` 解码后仅 `MarkPeerClosed`（`:560-566`）。`server.cpp:3078` 用 `EofClosingStream public_side(&public_guard, tunnel_stream)` 把公网读 EOF 翻成 `tunnel_stream->Close()`（`net.cpp:2141-2157`），故「客户端半关写、等响应」会把反方向在途响应截断。属协议能力缺失，P1 成立。
- **TB-2（CLOSE code 丢弃）确认存在**：`protocol.cpp:431-448` 的 `DecodeClose` 已解出 `code`，但 `mux.cpp:1110-1127` 只用 `stream_id`；`MuxStream` 无 `close_code()/close_reason()`；`FailStream` 发的 `CLOSE(code=1)`（`mux.cpp:966-970`）与正常 `0` 在上层不可区分。
- **我的分级（与盲复核的差异）**：TB-2 单独看只是可观测性缺口（P2）；它之所以按 P1，是因为与 TB-1/队列溢出叠加时，会把「截断/重置」伪装成「正常 EOF」（HTTP/1.0 等 close-delimited 响应可被当完整接收）。因此我仍计 P1×2，但不认同「两条彼此独立的 P1」——只修 code 而不接入 `RelayPipe`/日志，风险不消。
- **行号债**：前两位均引 `mux.hpp:218-219`，但 HEAD 该处是 `MuxSession` 类注释，真实状态位在 `:203-204`；tunnel 代码自 `b622627` 未变（`git log b622627..HEAD -- mux.*` 为空），属引用陈旧，不影响结论。

## 二、storage：P1=0（同意降为 P2，但降级带条件）

- **代码事实**：`a7dea83` 已入 HEAD；默认 `tolerate_corrupt_wal=false`（`kv.hpp:63`），坏批仍 `SetError + Open=false`（`kv.cpp:1105-1115`）；opt-in 时跳过坏批并 `break` 丢弃本文件剩余记录（`kv.cpp:1116-1124`），有 105 行失败注入测试。
- **判断**：批 1 在 `b622627` 提 P1 正确（当时无任何恢复开关）；修复后默认严格失败是**故意 fail-safe**（不静默丢已确认写），且容错是显式 opt-in，故按策略项降 **P2** 合理，与盲复核一致。
- **条件（我的补充）**：`grep -rn tolerate_corrupt_wal --include=*.md` 只命中审计报告，模块/部署文档均未写。降 P2 的前提是把「默认严格 + 何时开启容错 + 容错会丢坏批之后记录」写入手册；否则「单坏批整库打不开」的默认可用性仍应按 P1 对待。

## 三、network：P1=0 成立；盲复核补的 P2 成立、批 1 确实漏了

- **WINDOW_UPDATE 上限缺失成立**：`connection.cpp:1396`（连接级）与 `:1414`（流级）均直接 `+= increment`，无 `≤2^31-1` 校验，违反 RFC 9113 §6.9.1/§6.9.2 的 `FLOW_CONTROL_ERROR` 要求；SETTINGS 路径 `:833-841` 同样无校验（批 1 N-1 只覆盖这一条）。`:1277-1289` 的 2^31-1 饱和只作用于**本端发送** WINDOW_UPDATE，不是接收校验，两回事。
- **分级**：对端虚增的是「本端可发送额度」，不造成本端越界写；后果是协议不合规 + 对端自身窗口语义失配，**P2** 合理。批 1 遗漏该路径属实，这是本轮唯一新增缺陷。
- **N-3 误报确认**：`http.hpp:489` 的 `@note` 明写「不可跨线程/Fiber 并发使用」（`http.hpp:464` 也有），批 1 引用的 `:500` 是成员变量、且「未声明」不成立。批 1 误报 1 条成立（盲复核引 `:490` 也偏一行，实质正确）。
- 我只抽了流控接收路径，未重跑 HTTP/1 解析全量；P1=0 是抽样结论，不是穷尽证明。

## 四、concurrency：P1=0 成立

- **CON-1 属误报（或至多 P3）**：`fast_channel.hpp:313-357` 是 `FastSpscChannel::Send`（`Push(T&)`），根本没有 `ParkAsSender`；`FastChannel::ParkAsSender` 的 closed 分支在 `:1811-1812` 返回 `kClosed`，与 `kOk` 可区分，批 1 的「无法区分已接收/丢弃」不成立。
- **抽查**：`FastSpscChannel`/`Channel` 析构均 `Close()+DestroyBuffered()`（`:275-278`、`:627-630`），`Close()` 用 `exchange` 幂等（`:414-420`）；未发现 P1。批 1「P1=0」可采纳。

## 五、platform：P1=0 成立（抽样）

- `futex.hpp:36-60` 的 Windows 等价语义（用户态先比较、区分 `ERROR_NOT_FOUND/ERROR_TIMEOUT`、无 EINTR 有依据）未见丢唤醒；`atomic_file.cpp:45-58` 用 `MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH` + 10×100 ms 重试，失败错误域归一；`net_types.hpp:893/913/931/950` 的 Send/Recv/SendTo/RecvFrom 四处全部走 `TryNarrowWinsockLength`（`:860`），历史截断 P1 未见回退。仅静态抽查，无 Windows 实机证据。

## 六、D-1 结论与对照表

**D-1 是否满足：满足（3 个不同 agent 已齐）**——批 1（agent A，同 agent 三视角）、盲复核（agent B）、本报告（agent C）。但「满足」仅指独立审查覆盖；不指缺陷闭环：tunnel 两条 P1 在 HEAD 仍未修（模块报告 §8.5 明示「不修」），storage 是降级 + 待补文档。
**独立性自评**：我的 prompt 直接给了前两位结论，独立性弱于盲复核（其只读摘要）；但每条都回源码重验，并纠正了两处行号/机制引用，未按结论抄写。

| 模块 | 批 1 P1 | 盲复核 P1 | 我的 P1 | 最终判定 |
|---|---:|---:|---:|---|
| platform | 0 | 0 | 0 | 收敛（抽样 3 点） |
| network | 0 | 0 | 0 | 收敛（补 P2×1、纠误报×1） |
| concurrency | 0 | 0 | 0 | 收敛（纠误报×1） |
| storage | 1（修前） | 0 | 0 | 降级 P2（附文档条件） |
| tunnel | 2 | 2 | 2 | 计数收敛；P1 未修，处置未闭环 |

- 与前两位的实质差异：① tunnel TB-2 我判为「依赖 TB-1 的条件 P1」，非独立 P1；② storage 降级我加了「部署文档未写则仍按 P1」的硬条件；③ 指出两份前序报告的 `mux.hpp:218-219` 行号漂移（实际 `:203-204`）。其余 P1 计数与两位一致。
- 未做：未跑 5 模块测试；未审 Windows 实机行为；未评价工作区 tunnel 在途修复的完整性（合入后需重审降级语义并重跑 `test_mux_session`）。
