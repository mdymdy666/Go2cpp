# 并发结构重压测正确性验证（用户 10-31 要求）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 时间点：**全部网络（6 协议 + OmniNetServer + Socket→Bufio）和并发（Cond/RW/Context/Select/M 亲和/MainFiber）全部完成并提交后**才执行。


## 最终巨量测试（用户 10-31 追加，最高优先级）

**定义**：不用「每结构分开跑」——**全部混合**（所有并发结构 + 所有真实场景混在一个程序里），
**十亿量级（10^9）× 3 轮**。

**混合内容**（一个压测程序内同时运行）：
- 线程池（N 个 OS 线程）+ Fiber 池（M 个 Fiber，多 P Scheduler）
- 每个 worker 随机执行：Channel send/recv + FastChannel + Mutex + CV + WG + RW + Select
  + Context cancel/timeout + Error 传播 + 网络（socketpair/loopback 收发）+ 嵌套操作 + 关闭竞态
- 场景混合：Context 取消/网络通信/线程 Fiber 混合/关闭竞态/嵌套/超时/错误/批量背压/高负载/随机

**规模**：总操作数 **10^9**，跑 **3 轮**（即 3×10^9）。

**断言（全真实）**：
- 每类操作计数一致（send=recv、add=done、notify=wait 等）
- FIFO / 无丢失 / 无重复 / 无乱序
- 无死锁（watchdog 180s 无进展即失败）
- RSS 稳定（无泄漏）
- Error 状态一致（Fiber 迁移后）
- Context 取消后状态一致（无残留）
- 最终 waiters=0 / 队列排空 / WG 计数归零

**产出**：`docs/reports/2026-10-31-stress-final.md`（3 轮结果 + 每类操作计数 + 失败记录）

---

## 要求

1. **每个并发结构**都要验证（不是只 Channel）：
   - Mutex、ConditionVariable、WaitGroup、RWMutex、SpinMutex
   - Channel、FastChannel（MPMC/SPSC）、Select
   - WaitNode/ParkingCondition、Scheduler park/wake、Fiber 切换
   - Context（取消/超时）、Error（Fiber-local）、Future
2. **每个结构 ≥10 个「很可能出问题的」复杂场景**，包括但不限于：
   - **Context 取消**（操作中途 Deadline/Cancel 打断）
   - **网络通信**（与 Socket/HTTP/Channel 混合）
   - **线程 Fiber 混合高并发**（f2f/f2t/t2f/t2t 四组合 + 多线程多 Fiber）
   - **关闭/析构竞态**（Close 与操作并发、析构与等待并发）
   - **嵌套/重入**（锁嵌套、Channel 嵌套、select 嵌套）
3. **每个场景 10^8 次操作，跑 3 轮**（不是 1 轮）。
4. 断言必须真实（计数/顺序/无丢失/无重复/无死锁/watchdog/RSS 稳定）。

## 场景矩阵（每结构 5 场景）

| # | 场景 | 说明 |
|---|---|---|
| S1 | **Context 取消** | 操作中途 Cancel/Deadline 打断；取消后状态一致（无泄漏/无残留/下次可用） |
| S2 | **网络通信** | 与 Socket/HTTP 混合：Channel 传帧、Mutex 保护连接表、CV 等 IO 事件 |
| S3 | **线程 Fiber 混合高并发** | f2f/f2t/t2f/t2t 各 10^8；多线程 × 多 Fiber；Scheduler 多 P |
| S4 | **关闭/析构竞态** | Close 与 Send/Recv/Wait 并发；析构与等待并发；不崩溃/不挂死/无 UAF |
| S5 | **嵌套/重入** | 锁嵌套（A→B）、Channel 嵌套（channel of channel）、select 嵌套（多层 select） |
| S6 | **超时/饥饿** | WaitFor/LockFor 超时、饥饿模式切换（1ms）、长等待后唤醒一致性 |
| S7 | **错误传播** | Error 类型链/Fiber-local（M1 产生→M2 恢复）/错误码映射 |
| S8 | **批量/背压** | 高吞吐 + 背压（缓冲满/满队列/慢消费者）不丢不挂 |
| S9 | **高负载** | 系统 load > 50 时仍正确（不崩/不死锁/数据一致） |
| S10 | **随机/模糊** | 随机操作序列（1000 万次随机 send/recv/lock/wait/cancel）+ 模型对拍 |

## 执行方式

**第一优先：最终巨量测试（10^9 × 3 轮，全部混合）**

**第二：分结构矩阵（10 场景 × 10^8 × 3 轮/结构）作为补充定位**

- 每个结构：10 场景 × 10^8 × 3 轮；
- 预计总量：~15 结构 × 10 × 3 = 450 组 × 10^8 ≈ 4.5×10^10 次操作；
- 时间：需分批跑（每组 10^8 约几十秒到几分钟）；
- 工具：`taskset` 绑核、记录 loadavg、watchdog（180s 无进展即失败）、RSS 监控；
- 失败即记录（场景/轮次/计数/栈）。

## 产出

- `docs/reports/2026-10-31-stress-matrix.md`（每结构 × 5 场景 × 3 轮的结果表）；
- 失败项进 backlog（含复现命令）。

## 验证工作统一安排（用户 10-31 16:50 定）

- **暂停所有分散的全量验证**（7962f878 已收尾，减轻负载）；
- **性能和正确性验证统一交给一个 agent**（等全部功能完成后开）；
- 该 agent 负责：
  1. 全量 ctest（bento/mcp/tests）+ 失败分类；
  2. 最终巨量测试（10^9 × 3 轮，全部混合）；
  3. 分结构矩阵（10 场景 × 10^8 × 3 轮/结构，作为定位补充）；
  4. 性能基准（低负载、taskset 绑核、多轮 min、Go 同场）；
  5. 产出 docs/reports/2026-10-31-verify-final.md（正确性 + 性能总表）。
- 开这个 agent 的前提：**所有功能 agent 已完成并提交、工作树干净（或明确冻结）**。
