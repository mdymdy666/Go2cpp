# rd_net 差距矩阵（九阶段 · 阶段 2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `ebf9bdd`。
> 口径：✅=0 分 / 🟡=0.5 分 / ❌=1 分（与 `three-piece-audit-2026-11-29.md` 15 项一致）。**每条差距都回读过代码**，未回读标「未核」。
> 模块现状（本轮实测）：`src/rd_net` 3 文件 4,160 行；`include/go2cpp/rd_net` 4 头 1,399 行；`tests/rd_net` 7 个 ctest target + 1 个独立 bench。

## 1. 15 维判定（缺口 8 分 = 5❌ + 6🟡，本报告只对 rd_net 行负责）

| # | 项 | 判定 | 类型 | 证据（file:line / 命令） | 差距（机制级） | 最小实现 |
|---|---|---|---|---|---|---|
| ① | 分层图 | ❌ | A | `grep -n "分层" docs/reports/t3/module/rd_net.md`=0；报告只有「可跑性/扩展性」散段 | 无「应用→Protocol→EventLoop→Socket→syscall」分层图与依赖方向 | 1 张 mermaid 图 + 方向表（S） |
| ② | 所有权 | 🟡 | D | `rd_net.md §6` 只有生命周期审计（fd 关闭/悬垂），无「谁拥有 fd、buffer、Protocol*」契约表 | 用「生命周期」替代「所有权」；Protocol* 是借用指针、socket 由用户持有，未成表 | 所有权/借用表 8 行（S） |
| ③ | 拷贝次数 | ❌ | A | 全文「拷贝」2 处（`rd_net.md:...` 安全审计），无热路径计数 | 收包 `scratch→ByteView→handler` 1 次零拷贝，但**发包** `SendTo` 每包构造 `sockaddr` + `Endpoint`（含 string）；无量化 | 打点 + 单包拷贝次数表（M） |
| ④ | 扩展点 | 🟡 | C | `rd_net.md §3` 新事件后端 **7 处**（Create/Wake/DrainWakeFd/RefreshPollSet/ComputePollTimeoutMs/DispatchReadyEvents/Run） | `EventLoop::Impl` 与 poll 细节硬绑，无 `Poller` 接口 | 抽 `Poller` 接口，poll 后端 1 个实现（L） |
| ⑤ | objdump | 🟡 | B | 无 `asm-rd_net.md`；`docs/reports/rdnet-v3-review.md` 为 11-14 旧档 | 当前 HEAD 无指令数基线与前/后对比 | `objdump -d` 计数 + 热函数反汇编（M） |
| ⑥ | perf/IPC | ❌ | E | `perf stat -e cycles true` → 无 perf 二进制；`/proc/sys/kernel/perf_event_paranoid=2` | WSL2 未装 linux-tools，无 PMU；未用 cachegrind 兜底 | `valgrind --tool=cachegrind` Ir/D1/LL（M） |
| ⑦ | 18 类+物理下限 | ❌ | A | 全项目「18 类」仅命中审计报告自身 | 无逐类对照表、无「离物理下限几倍」 | 18 类表 + syscall 下限（L） |
| ⑧ | L1 单元 | ✅ | — | 7 个 target（socket/event_loop/protocol/reliability/cross_platform/api_coverage/p2_hardening） | 达标 | — |
| ⑨ | L2 1e6 | ✅ | — | `test_reliability.cpp:303` 1e6 次 Push+PopDue | 达标 | — |
| ⑩ | L3 10 万固定种子 | 🟡 | B | `test_reliability.cpp:226` `scenario5_random_model()` 规模未达 10 万、种子未打印 | 随机模型规模/可复现性不足 | 固定种子 + 10 万次 + 打印 seed（S） |
| ⑪ | L4 场景 | ✅ | — | 真实 UDP/TCP/事件循环/跨平台 7 套件 | 达标 | — |
| ⑫ | L5 混合 | ✅ | — | `test_p2_hardening.cpp`（poll 饱和/fd 复用/选项有界）+ `test_cross_platform.cpp` | 达标 | — |
| ⑬ | L6 变异 | ✅ | — | `rd_net.md §…` 有变异记录（历史）；本轮将重放 | 达标（需重放） | 重放 1 处（S） |
| ⑭ | CV+同窗口 | ❌ | C | `rd_net.md §4`：5 轮 `4.1/4.2/5.0/5.8/6.2 ms`，**CV 16.6%** | 套件 5 ms 太短，启动抖动主导；`tests/rd_net/bench_rd_net.cpp` 存在但未产出 5 轮 CV | bench 单样本 ≥100 ms + 5 轮中位（S） |
| ⑮ | 2 库×5 维 | ❌ | A | 报告全文无 KCP/usrsctp/libuv 关键词 | 无工业库对照 | KCP+usrsctp 5 维表（L） |

## 2. 机制 × 现状 × 差距（按代码位置，不是按文档）

| ID | 机制 | 现状（file:line） | 差距 | 严重度 | 最小实现 |
|---|---|---|---|---|---|
| G1 | poll 兴趣集维护 | `event_loop.cpp:506-536` 每 tick `clear()` 后遍历全部 slots 重建 3 个 vector | libuv `uv__io_poll` 用脏队列增量；我们 O(n)+每 tick 分配 | 中（架构债，④ 的直接原因） | 脏标记 + 增删队列（L） |
| G2 | 发包路径拷贝 | `socket.cpp:SendTo` 每包 `Endpoint`（2×`std::string`）+ `sockaddr` 构造；批量路径 `SocketBatchWriter` 已复用缓冲 | 小包 1e6/s 时字符串分配成主导；未量化 | 中 | `Endpoint` 改固定 16B 内联地址（M） |
| G3 | RTT 负样本 | `reliability.hpp:101-113` `OnSample` 未拒负值（注释写「负值非法」）；KCP `ikcp_update_ack` 有过滤 | 时钟回拨 → srtt/rttvar 被整数截断，RTO 偏小 | 中（可触发重传风暴） | 1 行 `if (rtt < 0ms) return;` + 测试（S）→ **本轮开发项** |
| G4 | Close 端点语义 | `socket.cpp:754-764` Close 不重置 `local_/peer_`，`next_token_` 归零；头文件声明「未打开为空端点」 | 文档/行为不一致（P3-1/P3-2） | 低 | Close 重置端点 + token 保留单调（S） |
| G5 | 丢包可观测性 | `protocol.cpp:79` 未挂载时静默 return | 集成期无法定位（P3-3） | 低 | `dropped_` 计数（S） |
| G6 | 定时器下限 | `event_loop.cpp:547-556` 已修 `(remaining_us+999)` 溢出（`PollTimeoutMsFromMicros` 先除后加+钳制） | **已修**，无差距 | — | — |
| G7 | fd 复用防护 | `event_loop.cpp:559-580` generation 校验 + `RefreshPollSet` fd 快照比对 | **已修**，无差距 | — | — |
| G8 | slot 悬垂引用 | `event_loop.cpp:595-638` 每轮重取 `Slot&`，引用不跨回调 | **已修**，无差距 | — | — |

> 结论修正（对 2026-11-18 报告）：P1-2 / P2-1 / P2-2 / P2-3 在 11-28 已修（`test_p2_hardening.cpp` 为其回归），**本轮不得重复修**；剩余可修项是 G3/G4/G5（均 P3）。

## 3. 本轮（阶段 1–4 + ⑤部分）范围与取舍

- **做**：① 调研（已完成）、② 本矩阵、③ 二次滚动、④ 开发 1–2 项（G3 必做；G4 视预算）、⑤ 三件套① 的 ⑤/⑦/⑩/⑭ 证据（objdump + 18 类前 5 + 10 万固定种子 + 5 轮 CV）。
- **不做（写明理由）**：④ 的 G1（`Poller` 抽象，L，需改 3 文件 + 与并行 agent 的 network 无关但风险超 60 min）、⑮ 的实测对照（需 clone+编译 KCP/usrsctp，超时；本轮只给 5 维表与结构性对照）。
- **验收**：每个 commit 单独可编译；L1–L6 数字进 `docs/reports/t3/module/rd_net.md`；矩阵只改 rd_net 行。
