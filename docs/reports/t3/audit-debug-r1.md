# debug D 阶段审查 r1（缺陷猎手）

> 基线：`feat/isolated` @ `2e1c4b8`。范围：`src/debug/**`（4 文件 11,455 行）+ `include/go2cpp/debug/**`（14 头）。
> 方法：读 `debug_events` 暂存/发布、`debug_signal_dump` 锁序、`debug_breakpoints` waiting、`debug_server` Stop/订阅；grep 复核 §8.4 声称的 8 条修复；未跑测试。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| D-1 | `include/go2cpp/debug/debug_events.hpp:293-299`（`OnEvent` 跨实例切换）+ `:483-490`（`Staging()` 线程局部槽永久持有 `owner`）+ 无析构清理 | **线程暂存槽的 `owner` 是裸指针**：线程 T 在采集器 A 上写 1 条未满批事件 → A 销毁 → 同线程创建 B 并 `OnEvent`，`staging.owner != this` 分支执行 `staging.owner->m_buffer.PushBatch(...)`，解引用已析构的 A | **use-after-free（UB）**，可崩溃；触发条件：同一线程先后使用两个采集器实例，且 A 销毁时暂存非空（默认 batch=32，1 条即可） | **P1** |
| D-2 | `src/debug/debug_server.cpp:1000-1010`、`src/debug/debug_event_ring.cpp:868-925` | 环形覆盖无全局 dropped 计数（原 #4，不修） | 「订阅端少事件」与「本来没发生」不可区分 | **P2** |
| D-3 | `src/debug/debug_server.cpp:905`、`:714-748` + `debug_server.hpp`（`m_detached_threads`） | 原 #2（Stop 等 detach 订阅线程）与 #6（lifecycle mutex）只有代码修复、**无测试/变异证据**（报告 §8.4 自认） | 回归无法防止；ON 构建路径未验证 | **P2（证据缺口）** |
| D-4 | `debug_events.hpp:250-253` vs `:130`/`:194`/`:241` | 类注释仍写「`OnEvent` 只做一次非阻塞 Push（内部无锁）…不加任何互斥」，实现已加 `m_push_mutex` | 文档与实现相反；读者会以为回调不会阻塞 | P3 |
| D-5 | `src/debug/debug_server.cpp:686-688`、`:1806` | HTTP 绑定失败只写 `http_last_error`，`Start()` 仍 true（原 #7，不修） | 调用方误判探针可用 | P3 |
| D-6 | `debug_events.hpp:285` 附近（`OnEvent` 追加 `staging.events.push_back`） | 暂存 vector 无上限：单线程长时间不 Flush（batch 未满不会触发）时无限增长？——实际 batch 默认 32 必触发，仅 `SetFlushBatch(SIZE_MAX)` 的测试用法可无界 | 极端配置下内存增长 | P3 |

## 已核验修复（正面，均在 HEAD）

- **#1 已修**：`Push`/`PushBatch` 加 `std::lock_guard<std::mutex> push_lock(m_push_mutex)`（`debug_events.hpp:130`、`:194`、成员 `:241`），head 的读-算-写被串行化。
- **#3 已修**：`debug_signal_dump.hpp:219` `poll_lock(state.poll_mutex)`；`:369-370` 锁序注释（poll_mutex → mutex），`Uninstall` 等待在途 dump（报告 §8.4 有变异证据）。
- **#5 已修**：`debug_breakpoints.hpp:218` `m_waiting[std::make_pair(id, task_id)]`，多 G 命中不再互相覆盖。
- **#8 已修**：`debug_events.hpp:118-125` `NormalizeCapacity`（0→1，上限 2^18），杜绝 `SIZE_MAX+1` 回绕成 0 后取模除零。

## 结论

**P0=0，P1=1（D-1），P2=2（D-2/D-3），P3=3（D-4/D-5/D-6）**。D-1 是**代码级论证**（未跑 ASan 复现，预算内只读）；若父 agent 派可写 agent，最小复现：同一线程 `DebugEventCollector a; a.OnEvent(e); { DebugEventCollector b; b.OnEvent(e); }`，ASan 应报 heap-use-after-free。
