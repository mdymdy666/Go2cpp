# fiber cap0 归因（MinGW 3.013×，批 1 后）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`；开工 HEAD `8e31de9`（批 1），落盘时 HEAD `708a7f5`（仅 `docs/longrun/100-context-checkpoint.md` 文档提交，未改源码）。工作树 42 项他人改动未触碰、未提交。
- 输入：cap0 686ns（MinGW）vs 228ns（MSVC），差 **458ns**；门槛 2.0×（≤456ns）。

## 0. 结论

1. **emutls 是最大单项，但只解释 35–79%**：cap0 热路径每 message 约 **18 次**（1 次 park + 1 次 wake；若两个方向都 park 则 36 次），实测 9.5–10.4ns/次 → **180–360ns**。
2. **「跨 DLL 调用」不存在**：Windows 构建全静态（exe 只依赖 `KERNEL32/msvcrt/libwinpthread-1.dll`，无 go2cpp DLL/PLT）。实际是跨 TU 不可内联 call，0.88ns/次，两平台同构，**不是差距来源**。
3. **shared_ptr/原子 12–25ns**（6.2ns/次拷贝+析构），两平台都有，实现差 <10ns。
4. **余项 ~180–280ns 未逐项定位**，指向 MinGW 的 `wake_or_cancel`/队列同步（`std::mutex`/winpthreads、`LocalRunQueue::push`、`notify_worker`）与 `unique_lock`/状态机开销。
5. **批 2 判断：不够，需与 P1 合并做**。切 `t_scheduler/t_task_raw/t_machine_id/t_processor_id`（含 wake 链路 `requeue_from_worker` 的 5 次）可收 **140–280ns → 2.2–2.4×（中性）/ 1.8×（乐观）**；单做批 2 大概率停在 2.2×，仍不过门槛。路线图 `708a7f5` 的 P0-b「-100ns」**低估了 wake 侧 TLS**。

## 1. 证据基础（可复跑）

- **全静态**：`objdump -p go2cpp_fast_channel_bench.exe | grep 'DLL Name'` → 仅 KERNEL32/msvcrt/libwinpthread-1.dll（批 1 构建 17:33）。
- **反汇编**（`objdump -d --no-show-raw-insn`，357710 行，24 203 次 call，222 次 `call __emutls_get_address`）：
  - `Scheduler::current_task_ptr/current_scheduler/current_machine_id/current_processor_id` 每个 = `lea __emutls_v + call __emutls_get_address + mov + ret`（8 条指令/1 次 emutls）；
  - `Fiber::Current` = `TlsGetValue` 间接调用（批 1 的 Win32 slot），`SuspendForScheduler` 仍 1 次 emutls（errno）；
  - `FastChannel<u64,0>::Send` 132 指令/10 calls；`ParkAsSender/ParkAsReceiver` 252/253 指令、32/33 calls、**各 3 次 emutls**（`WaitNodePool::Local()` 的 `static thread_local` 指针×2 + 其他）；
  - `ChannelBindManaged` 96 指令：`current_scheduler()` + `current_task()`（后者 `t_task()` 1 次 emutls + shared_ptr 拷贝）；
  - `park_wait` 67 指令/**2 次 emutls**；`Task::park_for_scheduler` **1 次 emutls**；`wake_or_cancel` 255 指令/**2 次 emutls**；`requeue_from_worker` 212 指令/**5 次 emutls**（`current_scheduler()`+`t_processor_id`+`t_machine_id`+`t_in_idle_poll` 等）；`enqueue` 537 指令/6 次（**冷路径**）。
- **微基准**（MinGW g++ 13.2，`-O3 -DNDEBUG`，绑核 CPU2，5 轮取最小，ns/op）：

| 操作 | 实测 |
|---|---|
| 跨 TU 空调用 | 0.88 |
| 跨 TU 读 `thread_local` 指针（emutls） | **10.43** |
| 跨 TU 返回 shared_ptr（emutls+拷贝） | 12.00 |
| 同进程 shared_ptr 拷贝+析构 | 6.19 |
| Win32 `TlsGetValue` | 1.00 |
| `std::mutex` lock+unlock（winpthreads） | 7.86 |
| `SwitchToFiber` 往返（2 次切换） | **110.75**（55ns/次） |

- **两平台后端相同**：两个 build 的 `GO2CPP_FIBER_BACKEND=native`（Win32 fiber）→ 切换不是差异来源。
- **动态计数受限**：gdb 断点计数在 Win32 fiber 切换下 SIGSEGV（libwinpthread 栈帧），park/wake 次数由静态路径 + 代码语义推断（区间）。

## 2. cap0 每 message 操作清单（1P1M fiber，稳态）

稳态交替 ≈ **1 次 handoff + 1 次 park + 1 次 wake + 1 次切换**（两方向都 park 时各项 ×2，给区间）：

| 操作 | 次数/msg | 单次 ns | 小计 ns | MinGW 特有? |
|---|---|---|---|---|
| emutls（park 侧 11 + wake 侧 7） | 18–36 | 9.5–10.4 | **180–360** | **是**（MSVC gs 偏移 ~1ns） |
| 跨 TU 不可内联 call | 30–60 | 0.88 | 26–53 | 否 |
| shared_ptr 拷贝/析构 | 2–4 | 6.2 | 12–25 | 差 <10 |
| Win32 `TlsGetValue` | 1–2 | 1.0 | 2–4 | 是（仅 MinGW 路径） |
| `FutexMutex` lock/unlock | 2–4 对 | 7.9 | 16–32 | 否 |
| `SwitchToFiber` | 1–2 | 55 | 55–110 | 否 |
| 调度器/同步余项（winpthreads mutex、队列、状态机） | — | — | **180–280** | 是（未定位） |

- **park 侧 11 次**：CanSpinWait×2=2、BindManaged=2、park_wait=2、park_for_scheduler=1、SuspendForScheduler=1、节点池=3。
- **wake 侧 7 次**：wake_or_cancel=2、**requeue_from_worker=5**（批 2 计划未点名，实为最大单点）。

## 3. 对账表（686 vs 228）

| 项 | MinGW | MSVC | 差距 |
|---|---|---|---|
| emutls | 180–360 | 18–36（~1ns/次） | **+162–324** |
| 跨 TU call | 26–53 | 26–53 | ~0 |
| shared_ptr/原子 | 12–25 | 8–20 | +4–5 |
| TlsGetValue | 2–4 | 0 | +2–4 |
| 锁 | 16–32 | 12–24 | +4–8 |
| fiber 切换 | 55–110 | 55–110 | 0 |
| 调度器余项 | 180–280 | 80–120 | +100–160 |
| **合计** | **~686** | **~228** | **+458** |

- emutls 占差距 **35–71%**；余项 +100–160ns（MinGW 特有）未逐项定位。
- 批 1 只 -34ns，与「只消除 3 次 switch/resume TLS × 10ns」吻合；park/wake 链路的 TLS 一行未动 → 批 2 才有杠杆。

## 4. 批 2 预期收益（含 wake 链路）

| 情形 | 消除 emutls/msg | 收益 ns | cap0 | 倍数 |
|---|---|---|---|---|
| 只做批 2（park 7 + wake 7，1 往返） | 14 | 140 | 546 | 2.39× |
| 批 2 + 节点池 TLS 槽 + errno | 18 | 180 | 506 | 2.21× |
| 再加上 shared_ptr→裸指针/intrusive | — | 12–25 | 481–494 | 2.10–2.16× |
| **乐观（2 往返全收 + 上述）** | 36+ | 360–400 | **286–326** | **1.25–1.43×** |

- 中性 2.1–2.4×，不达 2.0×；乐观 1.3–1.4×（需每 message 确实 2 次 park+wake）。
- 与 `708a7f5` 路线图交叉：P0 后 2.37× ≈ 本文「只做批 2」2.39×；P1 后 1.97× 需另收 ~90–140ns，而本文实测「节点池+shared_ptr+同 TU」合计仅 **30–80ns** → **P1 的 1.97× 偏乐观，需先补齐余项**。

## 5. 是否值得继续

- **单做批 2 不值得**（中性 2.2×，改 4 个签名 + 三处热路径，回归风险高）；**批 2 + P1 合并为一轮值得**（目标 2.0–2.1×，边缘），但前提是先补齐余项 100–160ns。
- **建议顺序**：① 补测余项（临时 rdtsc 分阶段采样 `wake_or_cancel`/`requeue_from_worker`/`FutexMutex`，不提交；或 A/B 把 winpthreads `std::mutex` 换 SRWLock）；② 批 2 与 P1（节点池/裸指针/同 TU）一次改完；③ 结构性优化（同 P 直接交接、合并唤醒，省 1 次 55ns 切换）。
- 门槛 2.0× 应视为「批 2+P1 的验收线」；若要稳定 ≤2×，P2（native-TLS 工具链）仍是最终解。

## 6. 复跑命令

```
objdump -d --no-show-raw-insn build-mingw13b/go2cpp_fast_channel_bench.exe > /tmp/x.dis
grep -c 'call.*__emutls_get_address' /tmp/x.dis
# 微基准：.dsh_tmp 下 g++ -O3 -DNDEBUG -static 编译，绑核跑 5 轮取最小
# bench 口径：run_win_bench.py --rounds 5 --benches fast（200000 msg/轮，reps=1）
```
