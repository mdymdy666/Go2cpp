# app 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 目标：挑战 R1/R2 结论、找未覆盖分支、复核历史「已修」声称。

## 挑战 R1-A1（P1 是否成立）

- 可达性：`SendFn` 由 `RoomHub::Join` 的调用方提供（`realtime_room.cpp:235-240`），在发送线程锁外执行（`:140`）；`RoomHub::Leave` 注释明确「可在任意线程调用」（`:265`）。用户在发送回调里 `Leave(id)` 是自然写法 → 自线程分支 → `~Conn` 时 `m_thread.joinable()` 为真 → `~std::thread` 调用 `std::terminate`。**维持 P1**。
- 反证尝试：若 `Leave` 先被另一线程调用并 `join` 成功，则后续自线程 `Stop` 时 `joinable()==false`，不触发。因此只有「回调内直接 Leave」这一条路径，属文档承诺范围内的合法调用。
- 修复方向：自线程分支应 `m_thread.detach()` 并保证 `~Conn` 不再调用 `Stop`；或改用 `config/directory.cpp:1250-1262` 的「先 move 出线程、再在锁外 join」模式（同项目已有正确范例）。

## 未覆盖分支

- `Conn::Stop` 在 `m_stopping` 已为 true 时仍会走 join 分支；若此时线程已 `finished` 但未 join，OK。
- `SendLoop` 的 `m_send` 抛异常路径（`:133-139`）只置 `ok=false` 后走 `m_stopping` 分支返回，不会调用 `Stop`，无 A1。
- `~RoomHub`→`CloseAll`（`:212`）逐连接 `Stop`，全部在 hub 锁外，但若某连接正由自身发送线程 Leave 中，仍有竞态窗口。

## 历史「已修」复核

- app 报告 §11「L6 变异（2026-11-27 补）」：本次未复跑变异，无法确认红绿；标「证据未复核」。
- `src/app/realtime_room.cpp` 最近 3 个 commit 无本文件（`17a43cc` 为 fiber），说明 A1 从未被修。

## 矛盾与收敛

- 矛盾：报告 §7.1 声称线程安全达标，与 A1 冲突；报告 §8 未列 A1。
- 收敛判定：**未收敛**（P1 存活）。

## 测试证据

`ctest --test-dir .build-t4-app -R app` → 11/12 通过；唯一失败为 `tests-error/wrapped_add_error_test` **可执行文件缺失**（Not Run），非断言失败。已知 `app_test_a2` 4/4。
