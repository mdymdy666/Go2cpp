# logging D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。范围：`src/logging/log.cpp`（1,588 行）+ `include/go2cpp/logging/{log,rotate,redact}.hpp`。
> 方法：读 `FileSink` 写/重开、`RotatingFileSink` 轮转、`RenameNoReplace`、`LoggerManager::Configure`；用 `grep` 复核原 P1×4（D-01..D-04）是否真修；未跑测试。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| L-1 | `src/logging/log.cpp:1174-1193`（`Get` 线性查找 + 无界入表） | logger 名无上限、无名注册上限/LRU（原 D-17） | 若 logger 名来自请求/租户 ID → `m_loggers` 与 FileSink fd 无界增长（资源耗尽） | **P2** |
| L-2 | `include/go2cpp/logging/rotate.hpp:868-876`（`input + ".gz.tmp"` + `fopen("wb")`） | 压缩临时名固定且跟随符号链接（原 D-12，未修） | 并发压缩损坏 `.gz`；日志目录可写时预置符号链接可截断任意文件 | **P2** |
| L-3 | `rotate.hpp:658-660`（`(void)SyncFile`）、`:996-1005`（`(void)fclose`） | `fsync`/`fclose` 失败被忽略，不计 `flush_errors`（原 D-09/D-10，未修） | 归档残缺或末段日志静默丢失，而 `flush_errors()==0` 误报健康 | **P2** |
| L-4 | `src/logging/log.cpp:832-858` | D-02 修复的跨进程行完整性只在 libstdc++ 成立：MSVC `setbuf` 无效，>内部缓冲的记录被拆多次系统写；注释自认（`:832-838`），每写 flush 只缩小窗口 | Windows 上同路径多实例的大记录仍可能行交错（修复不完整） | **P2** |
| L-5 | `src/logging/log.cpp:1114-1115`、`:1136`（`m_worker_versions` 只增） | 每次 `Configure` 生成新 worker 并永久保留旧版本（无锁读者设计） | 内存随热更新次数线性增长；fd 因共享 Sink 不再重复 open（D-04 的 fd 面已修） | P3 |
| L-6 | `src/logging/log.cpp:851`（每写 `flush()`） | D-02 修复代价：每条记录一次系统调用 + flush | 文件 Sink 吞吐下降（历史 118 ns/条已含？本轮未复测） | P3（性能） |

## 已核验修复（正面，均在 HEAD）

- **D-01 已修**：`rotate.hpp:227-262` `RenameNoReplace`——Linux `renameat2(RENAME_NOREPLACE)`，`ENOSYS/EINVAL` 回退 `link()` 占名再 `unlink`；Windows `MoveFileEx` 不带 `MOVEFILE_REPLACE_EXISTING`。目标存在时返回 `file_exists`，调用方可换序号重试。
- **D-02 已修（Linux）**：`log.cpp:753-770` `OpenAppendStream` 用 `pubsetbuf(nullptr,0)` + `ios::app`；`PathWriteMutexFor`（`:745-755`）提供进程级路径锁；`FileSink::Write`（`:841-858`）持实例锁 + 路径锁并每写 flush。
- **D-03 已修**：`TryReopenLocked`（`:779-816`）100 ms 限频重开，失败保留旧流并 `SetLastErrorLocked`（`m_write_errors` 在 `:782`）。
- **D-04 fd 面已修**：`Configure` 走 `SharedFileSinkLocked`（`:1332`），同路径复用同一 `FileSink`，不再每次热更新 open 新 fd。
- **D-05/D-06/D-07/D-11/D-14 已修**：`%010llu` 归档序号；`Redactable("", Kind::kKey)` 默认委托；`NormalizedLine`（`:1404`，三条路径 `:1492`/`:1510`）；`IsArchiveName`（`rotate.hpp:288`/`:1074`）只认可解析归档名；`Level::Off` 过滤。

## 结论

**P0=0，P1=0（原 P1×4 确已修复），P2=4（L-1..L-4），P3=2（L-5/L-6）**。L-4 是「修复声称完整、实际只覆盖 Linux」的边界，按 P2 记；L-1/L-2/L-3 是报告已记录但未修项，非新发现。
