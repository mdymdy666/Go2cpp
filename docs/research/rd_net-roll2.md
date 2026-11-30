# rd_net 二次滚动（九阶段 · 阶段 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），HEAD `2e4e8c8`。
> 目的：把阶段 2 矩阵里「沿用旧报告」的判断逐条回代码，修误判/过时/缺失。**本文件只写修正，不重复矩阵。**

## 1. 误判与过时（逐条回代码后）

| # | 阶段 2 写法 | 回代码后的事实 | 证据 | 处置 |
|---|---|---|---|---|
| 1 | ⑩ L3 判 🟡「规模未达 10 万、种子未打印」 | **误判**：已是 10 万次 + 固定种子 `20261103`；缺的只是种子没打到 stdout | `tests/rd_net/test_reliability.cpp:226`（`kOps = 100000`）、`:232`（`std::mt19937_64 rng(20261103u)`）、`:300`（`CHECK(push+ack+pop == kOps)`） | ⑩ 改判 **✅**；补 1 行 printf 种子（可观测性，不是规模） |
| 2 | P1-1「协议挂载顺序导致静默失效，未修」 | **已修**：`AttachDatagram` 替换 handler 时回调 `OnAttached`；头文件同步改为「已 AttachDatagram 过的 socket 也可直接调用」 | `src/rd_net/event_loop.cpp:153-168`（含注释）、`:912-930`（Windows 分支同修）、`include/go2cpp/rd_net/protocol.hpp:263-268` | 阶段 2 已写「P1/P2 已修」，此处补全证据 |
| 3 | P1-2「Drain 持 Slot& 悬垂」 | **已修**：每轮重取 `Slot&`，引用不跨用户回调；回调后按 socket 身份重确认 | `event_loop.cpp:595-638`、`:639-690` | 同 G8，不再修 |
| 4 | P2-1「fd 快照错配」 | **已修**：`poll_generation` + `RefreshPollSet` 逐槽核对 `slot.fd == socket.fd()` | `event_loop.cpp:506-536`、`:559-580` | 同 G7 |
| 5 | P2-2「`(remaining_us+999)` 溢出 UB」 | **已修**：`PollTimeoutMsFromMicros` 先除后加 + 钳制 | `event_loop.cpp:547-556`、`:1323` | 同 G6 |
| 6 | P2-3「uint32 选项转 int 溢出」 | **已修**：有界转换（`test_p2_hardening.cpp` 有回归） | `tests/rd_net/test_p2_hardening.cpp` | 不再修 |
| 7 | ③ 判 ❌「无热路径拷贝计数」 | **成立**：收包 0 拷贝（`scratch` → `ByteView` 只传指针/长度，`event_loop.cpp:625-632`）；发包每包 1 次 `Endpoint`（2×`std::string`）+ `sockaddr` 构造 | `socket.cpp:SendTo`（`Endpoint` 值语义）、`event_loop.cpp:617` | 保持 ❌；本轮只量化，不做改造（改 `Endpoint` 为内联地址是 M 级） |
| 8 | ⑭「无独立微基准」 | **过时**：`tests/rd_net/bench_rd_net.cpp` 已存在并有构建产物；但样本仅 200k events ≈ 7.5 ms/轮，仍低于「单样本 ≥100 ms」 | `.build-rdbench/go2cpp_rd_net_bench`，实测 37.39 ns/event、CV 9.8%（5 轮） | 本轮提到 4e6 events ≈ 150 ms/轮，重测 5 轮 |
| 9 | ⑤「无 asm-rd_net」 | **成立**：`docs/reports/rdnet-v3-review.md` 是 11-14 评审，不是 objdump 前后 | `ls docs/reports/*rd*` | 本轮补当前 HEAD 指令数基线 |
| 10 | ⑮「无工业库关键词」 | **成立**：`grep -ci "kcp\|sctp\|libuv\|quiche" docs/reports/t3/module/rd_net.md` = 0 | 本文件 §1 已建 3 库 file:function 对照 | 本轮给 5 维表，不 clone 编译 |

## 2. 补缺（阶段 2 漏掉的机制）

| 机制 | 现状 | 是否缺口 | 处置 |
|---|---|---|---|
| `CongestionController` 无实现 | `reliability.hpp:249-256` 纯虚接口，报告 §3 称「新增算法 1 处」 | 不是缺口（有意留扩展点）；但**无 AIMD 最小实现**，扩展点无法自证可用 | 本轮不做（超范围），标注为阶段 9 example 的候选 |
| `Protocol` 丢包静默 | `protocol.cpp:79` `if (!attached_) return;` 无计数 | 是（P3-3 / G5） | 低优先，本轮不做，理由：需改 `Protocol` 接口，影响 3 个派生类 |
| 定时器最小堆 | `event_loop.cpp` `std::push_heap/pop_heap` + `cancelled` set（惰性删除） | 不是缺口（取消时 O(1) 入 set，弹出时惰性清理，均摊 O(log n)） | — |
| `SocketBatchWriter` 批量 | `socket.cpp:403-410` 有 `ssize_t` 上限校验；`sendmmsg` 路径存在 | 不是缺口 | ⑨/L2 已覆盖 |

## 3. 本轮执行计划（时间盒 60 min，按此顺序）

1. `fix(rd_net)`: G3 RttEstimator 负样本 → 忽略而非截断（含测试 + 变异红绿）。**1 commit**。
2. `test(rd_net)`: 打印 L3 固定种子（1 行）+ bench 参数调到 ≥100 ms/轮（不改被测代码）。**1 commit**。
3. ⑤ 三件套①：编译 7 个 target 跑 L1/L2/L3/L4/L5；`objdump -d` 指令数；L6 变异；5 轮 CV；18 类前 5；5 维对照表。
4. 更新 `docs/reports/t3/module/rd_net.md` + 矩阵 rd_net 行 → **1 commit**。

**不做**：G1（`Poller` 抽象，L）、G4/G5（P3，S 但本轮预算优先 ⑤ 证据）、⑮ 实测对照（需 clone+编译上游）。
