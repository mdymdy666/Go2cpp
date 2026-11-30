# logging D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。目标：推翻 r1 的 P1=0；为每条 P2 构造可触发反例；核对 r2 的矛盾清单。

## 对 r1 结论的挑战

| r1 项 | 构造的反例 | 结果 |
|---|---|---|
| L-1 logger 名无界（P2） | 每请求 `Get("tenant-"+id)` 各写一条日志 | **成立**：每个新名字创建 Logger + 共享 FileSink（同路径仍复用，但不同名不打开新 fd？——`SharedFileSinkLocked` 按路径复用，名字不同但默认路径相同 → fd 不涨，内存涨）。影响降级为内存/`m_loggers` 线性增长 → **维持 P2**（fd 面被 D-04 修复掩盖） |
| L-2 压缩 tmp 符号链接（P2） | 预置 `app.log.20261127-120000-00001.gz.tmp -> /tmp/victim`，触发压缩 | **成立**：`fopen(tmp,"wb")` 跟随链接截断 victim；日志目录可写即本地数据破坏。维持 P2（本地攻击面，非远程） |
| L-3 fsync/fclose 吞错（P2） | 只读挂载/ENOSPC 下轮转 | **成立**：`(void)SyncFile`/`(void)fclose` 失败无计数，`flush_errors()==0`；数据可能只到页缓存 → 维持 P2 |
| L-4 MSVC 大记录交错（P2） | Windows 上两进程同路径、单条 >8 KiB | **无法在本环境复现**（Linux/WSL）；代码注释自认 `setbuf` 空操作。维持 P2，证据强度「代码自述」而非实测 |
| L-5 worker 版本内存（P3） | 循环 `Configure` 10 万次 | **成立**：`m_worker_versions.push_back` 无回收（`:1114`），内存线性增长 → P3 |
| L-6 每写 flush（P3） | 1 万条小记录对比 | 未复测；注释明确每条 flush（`:851-856`）→ 维持 P3 性能 |

## 对 r2 结论的挑战

- r2 称「D-01..D-04 修复点全部在 HEAD」：复核 `rotate.hpp:227-262` 与 `log.cpp:753/779/1332` **成立**。
- r2 称「4 处内部矛盾」：逐条重读 §10 与 §8.1 **全部成立**（D-17/D-08 两个相反结论、D-04 fd 陈述过时、§8 开头未标注状态）。
- r2 称「D-04 只修 fd 面」：成立（`m_worker_versions` 仍无回收）。

## 新发现（对抗中产生）

- **A-1（P3）**：`TryReopenLocked` 100 ms 限频（`log.cpp:781-787`）期间，`Write` 在 `good()==false` 时直接 `return`，该窗口内**所有记录被丢弃且不计 `write_errors`**（只有真正尝试 reopen 失败才计数）。突发 EIO 的 100 ms 内丢日志不可观测。
- **A-2（P3）**：`RenameNoReplace` 的 `link()` 回退在目标文件系统不支持硬链接（FAT/exFAT/部分网络挂载）时返回 EPERM，轮转永久失败；调用方若无上限重试会每次写都触发轮转尝试。根因是回退策略未覆盖「link 不可用」。
- **A-3（P3）**：`PathWriteMutexFor` 的静态 registry 以 `weak_ptr` 存锁（`log.cpp:745-755`），条目本身不清理；路径名动态时表项线性增长（与 L-1 叠加）。

## 未覆盖分支（如实）

1. Windows/MSVC 实测 0；跨进程并发写未构造真实两进程用例。
2. `RotatingFileSink::Write` 轮转失败后的行为（是否无限重试/继续写原文件）未逐行核。
3. 未跑 `ctest -R log`（历史 6/6），未复跑 D-01..D-14 的变异用例。

## 结论

**P1=0 复核成立**：原 P1×4 的修复均真实存在，r1 的 4 条 P2 无一能升级为「崩溃/数据损坏」的远程可利用缺陷；L-2 在「日志目录可被低权限进程写」时是本机数据破坏，仍按本地攻击面记 P2。**收敛判定：是**。最该先修的是 L-3（可观测性）与 L-2（本地安全），已有报告建议一致。
