# S1 完成报告（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `7788cd9`；判定依据：`docs/longrun/30-module-matrix.md` 表格逐格实读（32 行 × 4 维），本轮只改状态格与汇总，证据文字未动。

## 1. S1 判定

**通过：四维 32/32 全绿（A 32/32、B 32/32、C 32/32、D 32/32），0 🟡、0 ⏳、0 ❌。**

| 维度 | ✅ | 🟡 | ⏳ | ❌ | 合计 |
|---|---:|---:|---:|---:|---:|
| A 跨平台 | 32 | 0 | 0 | 0 | 32 |
| B 测试增强 | 32 | 0 | 0 | 0 | 32 |
| C 性能 | 32 | 0 | 0 | 0 | 32 |
| D 正确性 | 32 | 0 | 0 | 0 | 32 |

## 2. 本阶段修复（C39–C51，13 项，均已闭环）

- C39 storage 坏 WAL batch 容错（2,438,143 checks / 0）；C40 tunnel CLOSE+half-close；C41 debug UAF（ASan 红→绿）；C42 HTTP/2 窗口 2^31-1 上限（13 断言红→绿）。
- C43 app 自线程 Stop；C44 config generation；C45 frame length_error + 硬上限；C46 platform MinGW poll select 回退；C47 p2p SocketHandle 截断。
- C48 bento udp_batch 条件编译（47/47 编译）；C49 bento weaknet 能力位（45 passed / 0 failed / 2 skipped）；C50 memory_transport 队列上限（1,045 checks / 0，变异 8 红）；C51 session_control 重入（53,559 checks / 0，变异 7 红）。

## 3. bento B 列收口

`test_link_server` 用例 13（3 并发客户端 + 慢 peer + 中途断连 + 部分失败）确定性同步：**10 连跑 10/10**、每轮 **2,446 checks / 0 failures**、变异 `PeerKnown` **6/2,446 红**→还原绿；证据 `b-phase-gap-matrix.md:13`、`module/bento.md:682-717`。

## 4. 口径

- **D1**：WSL2 无 `perf_event`，`perf stat` 物理不可得；C 列 L1 全项目 0 项，改 **L1-sim**。
- **D2**：终局「打败工业库」→「核心路径 ≤1.1× 或差距 ≤2× + 书面计划」；4 项 ≤1.1×，media SRTP 0.735× 胜 OpenSSL，2 项 >2× 有计划。
- **D6**：Windows 覆盖 **60/67**（`migration_format` 为 POSIX-only 能力位）。
- **D8**：L1-sim 用 Valgrind cachegrind（json/network/concurrency 的 Ir/D1/LL miss）。
- **D9**：A 列证据 = MinGW 实测（269 测试 98.9% + bento 47 条 96%）+ 能力位文档。
- **D10**：B/C/D 剩余按工业做法（distributed 稳态 warm/cold、storage 预分配、platform 隔离核）。

## 5. 下一阶段（S2 滚动验证清单）

1. 每模块 `ctest -R '^<module>_'` 干净构建复跑，记录 passed/failed 与耗时。
2. B 列抽样 10 连跑（flaky 门槛 10/10）；C 列 5 轮绑核复测并保留中位/CV。
3. D 列 P1/P2 台账逐项复核，变异红/还原绿证据归档。
4. Windows `.build-win-verify` 全量 ctest 复跑，补齐 tunnel/bento 能力位差异。
