# config 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 目标：验证 K1 是否真可达、是否有隐藏修复、历史「已修」声称是否成立。

## K1 可达性链

1. 监听线程每轮 `LoadFromFile(path)` → `LoadFromIni` → `NotifyPending`（`src/config/config.cpp:861-878`）。
2. 用户监听器在**监听线程**执行（报告 D-01 亦如此描述）。
3. 监听器内调用 `StopWatcher()` → 取 `m_watcher_lifecycle_mutex` → `stop_watcher_locked()` → `m_watcher.get_id()==this_thread::get_id()` → `detach()`（`:896`）。
4. 返回后监听器再调 `StartWatcher()`：`stop_watcher_locked()` 对新线程无影响（旧已 detach），`m_watching=true`，创建新线程（`:835`）。
5. 旧线程在 `:840` 循环顶重新读到 true，继续用旧 `path/stamp`；两线程并存。
6. `~Config` 后旧线程访问成员 → UAF。
**结论：可达，维持 P1。**

## 是否存在隐藏修复

- `grep -n "generation|m_watcher_id|watcher_thread_id" src/config include/...` → 无命中（仅 `m_watcher`/`m_watching`）。
- `git log -3 -- src/config` → `9b56a5e`、`345a97d`、`bf9e750`，均非 detach 修复。
- 结论：**无修复**。任何「config detach UAF 已修」的声称均与代码矛盾。

## 对报告的攻击

- 报告 §8 明确写「**全部未修**」，与代码一致 → 报告在这些项上是诚实的；问题只在报告未区分「已修/未修」的时效（§B2 ④ 混合场景之后未更新）。
- 报告 §10 安全表把生命周期标为「已记录」而非「已修」，措辞正确。

## 未覆盖分支

- `StopWatcher` 由**非监听线程**调用时 `join` 正常；只有自线程路径有问题。
- `StartWatcher` 在回调外重启（先 Stop 再 Start）时旧线程已 join，无 K1。
- 析构期 `StopWatch`（`directory.cpp:640`）与 `Config` 的 `~Config` 是否都调 `StopWatcher`，本次未逐行确认。

## 收敛判定

**未收敛**：P1（K1）存活。测试 12/12 通过，但测试未覆盖「回调内 Stop→Start」场景（报告 §9.5 残余风险已承认）。
