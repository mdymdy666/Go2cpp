# P2-09 剩余条目：debug 模块只读复审（2026-11-16）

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
