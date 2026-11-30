# config 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/config/**`（5 cpp，约 4.3k 行）+ `include/go2cpp/config/**`（7 hpp，约 4.1k 行）。
- 重点：热更新并发、watch 回调异常、解析边界、线程生命周期。

## 发现

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| K1 | **P1 ✅ 已修（C44，2026-11-27）** | `src/config/config.cpp:894-898`（`stop_watcher_locked` 自线程 `detach`）、`:816-849`（`StartWatcher`） | 监听线程内执行用户监听器时调用 `StopWatcher()`，`m_watcher.get_id()==this_thread::get_id()` 走 `detach` 而非 `join`；随后 `StartWatcher` 把 `m_watching` 重新置 true，已 detach 的旧线程在循环顶 `:840` 重新读到 true，**继续用旧 path/stamp 轮询**，与新线程并存。 | 双监听线程竞争加载；`Config` 析构后旧线程访问 `m_watching/m_watcher_cv` → **use-after-free**。`git log -3 -- src/config` 最新为 `9b56a5e`（JoinPath），**无 detach 修复提交** → 确未修。 |
| K2 | P2 | `src/config/config.cpp:1399-1422`（`SaveToFile`） | 固定临时名 `path + ".tmp"`，无 `O_EXCL`/`O_NOFOLLOW`、无 `fsync`；并发保存会交错，目录可被写时可符号链接覆盖。 | 并发导出损坏；掉电丢内容。 |
| K3 | P2 | `src/config/config.cpp:254`（`ReadFileStamp`）、文件读取路径 | 只 `file_size` 取元数据，**无大小上限**；`ReadFileContents` 整文件入内存，损坏/恶意 GB 级文件可 OOM。 | 监听线程内存暴涨。 |
| K4 | P3 | `src/config/config.cpp:430-435` | `[section] # 注释` 被拒（只查 `clean.back()==']'`），与键值行支持行尾注释不一致。 | 手写 INI 常见写法直接失败。 |

## 历史缺陷状态

- 报告 §8 D-01 = K1（**仍存活**）；D-02..D-16 本轮未逐条复核，报告声明「全部未修」。

## 已验证无问题

- `watch.hpp:1353-1362`、`:1394-1406` 用户回调包 try/catch；`:1293-1315` loader/validator 异常捕获。
- 监听线程 `LoadFromFile` 外层 try/catch（`config.cpp:866-878`），用户监听器异常不会终止线程。
- `m_watcher_cv` 停止时可立即唤醒（`:844-845`），不必等满周期。

## 修复（2026-11-27，C44）

- `config.cpp` 实现层新增 per-Config `WatcherRuntime`（`generation`/`active`/`thread_id`），**不改公开头文件布局**；线程持代际快照，Start/Stop 递增代际使旧线程退出。
- 自线程 Stop 只发停止信号（不 join 自己、不拿生命周期锁）；非自线程 Stop/析构 join 并等 `active==0`；自线程 Start detach 旧线程、由 active 计数兜底。
- 测试：`tests/config/test_config_api.cpp::ScenarioWatcherRestartFromListener`，**79 checks / 0 failures**；变异删除 generation 校验 → 旧线程复活、2 条断言红。

## R1 结论

1 P1（K1，**已修 C44**）+ 2 P2 + 1 P3。测试 79/79 通过。
