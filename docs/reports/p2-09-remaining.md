# P2-09 剩余条目：debug 模块只读复审（2026-11-16）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：只读审查 `src/debug/` + `include/go2cpp/debug/` 全部源码，逐行核对台账
> 记录；探针 `/tmp/follow_probe.cpp` 验证 CLI 行为。已修 2 条不列入（Windows
> rename `0fa2b77`、EventRing shared ownership `59348f3`/`9ae5531`）。
> 共 **7 条仍存在**（P2×3 + P3×4）。

## P2（应修）

| # | 位置 | 问题 | 工作量 |
|---|---|---|---|
| 1 | `debug_cli.hpp:431-455` | `RunDumpCli` 的 `dump events` 无 collector → 静默降级为 scheduler dump；`follow` 分支（350-378）忽略 `--output`；`scheduler` 分支（397-417）忽略 `--follow`。探针：`--follow --output=/tmp/x` 返回 ok 但文件不存在 | S |
| 2 | `debug_event_ring.cpp:2193-2203`、`:2270-2277` | 卸载 replay sink 不等待在途回调 → `Recorder` 析构后仍可能被 sink 调用（UAF） | M |
| 3 | `debug_signal_dump.hpp:104-120` | `Install` 无锁写 `scheduler/output_dir`（`PollOnce:164-168` 并发读）；Windows 失败分支不回滚 `installed=true` | S |

## P3（可选）

| # | 位置 | 问题 | 工作量 |
|---|---|---|---|
| 4 | `debug_event_ring.cpp:878-888`、`:1117-1124` | 采样在计数前 return，`*_total` 与 `changed_during_dump` 只反映降采样后写入数（偏大约 8×） | S |
| 5 | `debug_cli.hpp:287-294` | 固定 `path+".tmp"` 并发写同目标互踩；`fclose` 返回值未检查（假成功） | S |
| 6 | `debug_event_ring.cpp:1847-1855` | `ResetResourceRegistry` 不清 `dead_count` → 满表回收路径误判 | S |
| 7 | `debug_server.cpp:714-744`、`:694` | `Stop` 不等待 detached 订阅线程，Stop→Start 重启与旧订阅线程短暂共存（单例下暂无 UAF） | M |

## 待核（附录）

- critical 全量文档矛盾、`stoull` 尾部、栈 hash 碰撞（审查报告附录）。
- 限制：Windows 信号路径与 ASan/TSan 并发场景本环境无法运行验证。

## 结论

- P2-09 剩余 6 条的**明细已补齐**（实际 7 条：3 P2 + 4 P3）；
- 下一轮按 ROI 修 #3（S，无锁写）→ #1（S，CLI 语义）→ #2（M，UAF）。

## 修复进展（2026-11-16，`0a6f25f`）

| # | 条目 | 状态 |
|---|---|---|
| 1 | RunDumpCli 无 collector / `--follow` 忽略 `--output` / `scheduler --follow` 静默 | ✅ 已修：无 collector 的 `dump events` 返回 1 + 明确报错；`events --follow` 支持 `--output`（文件/append/短写检测）；`scheduler --follow` 返回明确 unsupported；新增带 collector 的 `RunDumpCli` 重载 |
| 2 | replay sink 卸载 UAF | ⬜ 未修（M） |
| 3 | signal dump 无锁写 + 失败不回滚 | ✅ 已修：`State` 新增 mutex 保护 `scheduler/collector/output_dir/installed`；`PollOnce` 锁内快照、锁外 dump；`Install` 失败（含非 POSIX）回滚 `installed` 并清空绑定；新增 `SetSignalInstallerForTest` 注入失败 installer |
| 4–7 | P3×4（采样计数偏大、`.tmp` 并发、`dead_count`、server Stop 订阅线程） | ⬜ 未修 |

**测试**：`debug_cli` all checks passed、`debug_signal_dump` all checks passed；
新增「失败回滚后 Pending 不被消费」+「800 次并发 Install/PollOnce 压力」。
**变异**：m1 删 `installed` 回滚 → 红（`test_debug_signal_dump.cpp:258`）；m2 删 events 报错 →
红（`test_debug_cli.cpp:351/352`）；m3 follow 忽略 output → 红（`:380/382-384`）；m4 scheduler
follow 静默 → 红（`:397-401`）；四者还原后绿。
**未测出**：去掉 4 处互斥锁的并发变异连跑 5 次仍绿（Release 无 TSAN，数据竞争概率性，
未能构造确定性红线）——如实记录。

## #2 修复完成（`f0063a5`，2026-11-16）

**改动**：`src/debug/debug_event_ring.cpp` 卸载路径改为「store sink → 等在途计数归零 →
清 user」；派发先登记在途再二次复核 sink（RAII guard 保活）；`debug_resources.hpp` 仅
加 `@warning` 注释（API 不变）。新增 `tests/debug/test_replay_sink_lifetime.cpp` 与
`tests/debug/run_replay_sink_lifetime.sh`（纯 ASCII）。

**测试**（两构建各重复 2 次全绿）：
- Release（g++ -O2 -g，3.2s）：failures=0 callbacks=5425；
- ASan（-O1 -g -fsanitize=address，10.4s）：failures=0 callbacks=17632；
- 主 build 复核：`GO2CPP_TEST_FILTER=debug_events` all checks passed；脚本 release
  实跑 failures=0 callbacks=4363。

**变异**：注释掉 `WaitResourceReplayDrained` → Release exit=1 failures=3；ASan
`heap-use-after-free`（`FakeRecorder::OnEvent` 读已释放 magic）ABORTING；还原后两构建
均 exit=0。ASan 输出的 UAF 栈证明测试能抓到真实缺陷。

**额外**：REPLAY-only（`-DGO2CPP_REPLAY=1`，无 DEBUG_DUMP）编译运行 exit=0。
**未做**：该测试未接入 CMake 工程（独立脚本 `run_replay_sink_lifetime.sh`），主 build
的 `go2cpp_tests` 不包含它——CI 需手动跑脚本（记录）。

## P2-09 最终状态：**P2 部分全部关闭**

| 条目 | 状态 |
|---|---|
| Windows rename | ✅ `0fa2b77` |
| EventRing shared ownership | ✅ `59348f3`/`9ae5531`（ASan 验证） |
| #1 RunDumpCli 语义 | ✅ `0a6f25f` |
| #3 signal dump 锁/回滚 | ✅ `0a6f25f` |
| **#2 replay sink 卸载 UAF** | ✅ `f0063a5`（ASan UAF 变异证据） |
| P3×4（采样计数、`.tmp` 并发、dead_count、server Stop 订阅线程） | ⬜ 记录未修（P3，非阻塞） |

## P3×4 不修理由（2026-11-16）

| # | 条目 | 不修理由 |
|---|---|---|
| 4 | 采样在计数前 return，`*_total` 只反映降采样后写入数（偏大 ~8×） | 统计口径问题，不影响事件内容与正确性；降采样本身是设计（高频事件防噪声），把「采样前计数」另立字段属 P3 优化 |
| 5 | `debug_cli.hpp:287-294` 固定 `path+".tmp"` 并发写同目标互踩；`fclose` 返回值未检查 | CLI 并发写同一 dump 目标是调用方误用（单进程工具路径）；`fclose` 失败属极端 IO 错误，失败下仍返回 true 的概率低 |
| 6 | `debug_event_ring.cpp:1847-1855` `ResetResourceRegistry` 不清 `dead_count` | 只在「128 槽全满 + 线程回收」极端路径影响回收判定；kv #1 槽位复用修复后该路径进一步收窄 |
| 7 | `debug_server.cpp:714-744` Stop 不等待 detached 订阅线程 | 单例模式下 Stop→Start 窗口短暂，无 UAF；彻底修需把 detached 改成 joinable 线程池（M），收益低于风险 |

以上四条记录在案，**不阻塞 P2 清零**（P3 可选）。
