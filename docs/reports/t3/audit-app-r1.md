# app 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/app/**`（12 cpp，约 9.5k 行）+ `include/go2cpp/app/**`（14 hpp）。
- 方法：线程生命周期、回调重入、队列背压、流表槽位；只读 + 只跑现有测试。

## 发现

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| A1 | **P1 ✅ 已修（C43，2026-11-27）** | `src/app/realtime_room.cpp:94-105`（`Stop` 自线程分支）、`:53`（`~Conn`）、`:265/:268`（文档承诺） | 发送线程内调用 `Stop()` 时**既不 join 也不 detach**，只清队列返回；随后 `shared_ptr<Conn>` 析构 → `~Conn` → `Stop` 再跳过 join → `std::thread` 仍 joinable → `std::terminate`。 | 进程直接终止。文档写明 `Leave`「可在任意线程调用」「返回后发送线程已 join 完毕」，而 `SendFn` 就在发送线程执行，用户在回调里 `Leave` 即命中。 |
| A2 | P2 | `src/app/gateway.cpp:1423-1438`（`Impl::Stop`）、`:713`（`~Impl` 调它）、`:1757-1762`（仅 `Run` 末尾 join） | `Stop()`/`~Impl` 只置 `queue_closed` 和 `stopping`，**不 join workers**；`Gateway::Stop()`（`:1767`）也不 join。 | `Run()` 未返回即析构 → workers 仍 joinable → terminate；头文件未声明该时序约束。 |
| A3 | P3 | `src/app/realtime_room.cpp:140` | `SendLoop` 锁外调用 `m_send`；`Enqueue` 溢出在锁内清队列后，已取出的 `message` 仍会发送一次。 | 仅「最多多送一条」，注释已声明，无内存问题。 |

## 已验证无问题

- `Conn::Start` 幂等：`:58-66` 用 `m_thread.joinable()` 防重复启动。
- `RoomHub::Leave` 非自线程路径锁外 `Stop()`（`:294`），不拖 hub 锁。
- `Enqueue` 溢出锁内清队列并置位，返回 false（`:68-90`）。

## 修复（2026-11-27，C43）

- `Conn::Stop()` 自线程分支改为 `detach()`，新增 `m_thread_id` / `OnSendThread()` 判定；`~Conn` 对残留 joinable 兜底 detach。
- `RoomHub` 新增 `retired` 延迟回收：发送线程内 `Leave/CloseAll` 不 join 自己，等 `exited` 后在 `Broadcast`/`CloseAll`/析构中释放；`~RoomHub` 等待 detached 线程退出。
- 测试：`tests/app/test_realtime_room.cpp` 场景 6（`SendFn` 内 `Leave`×2）与场景 7（`SendFn` 内 `CloseAll`×2），**62 checks / 0 failures**；变异回退旧行为 → `std::terminate`（rc≠0）。

## R1 结论

1 P1（A1，**已修 C43**）+ 1 P2 + 1 P3。
