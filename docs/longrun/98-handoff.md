# 98 · 上下文交接（2026-11-20 21:00，会话节点）

> 定时任务已**暂停**（`schedule-033a88ba-018b-4b09-adc5-441274ee7b75`，status=paused）——
> 本文件是恢复工作流的唯一入口。**用户要求：永远按最高要求（正确性/性能/可扩展性/代码质量零问题）**，
> 不接受「已解释」口径代替真正达标。

## ① 项目概况（8 项）

| 项 | 内容 |
|---|---|
| 真树 | `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本） |
| 分支/HEAD | `feat/isolated` / `cfda5a5`（恢复时 `git log -1` 复核） |
| 模块结构 | 31 个 `src/` 模块（platform/network/concurrency/storage/logging/json/rpc/p2p/tunnel/relay/...） |
| 已完成阶段 | 大任务 1/2/3（31 模块 × 8 节验收、36 条 ISSUES-LEDGER、Linux 全绿、F7）；大任务 4 阶段 1（3 遍）+ 阶段 2（双平台 0 error） |
| 阶段 3 现状 | **MinGW 249/254（98.0%）** vs **MSVC 256/270（94.8%）**；剩余 4 个 MinGW 与 13 个 MSVC 均有定性 |
| 工具链 | MSVC 14.44（VS 2022 Community）；MinGW **winlibs GCC 13.2.0**（`D:\mingw64-13\mingw64\bin\g++.exe`，msvcrt）；旧 `D:\MinGW_win64` 8.1.0 仅对照 |
| 构建目录 | Linux `.build-p204`；MinGW `E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`；MSVC 同 sync 的 `build-msvc` |
| 环境限制 | WSL2 无 sudo/无 cpufreq；`\\wsl.localhost` 偶发 Errno 22（改用 WSL 内路径）；WSL 卡死已修（`.wslconfig` 12GB/8GB + vmIdleTimeout=60000 + autoMemoryReclaim=gradual，**需 `wsl --shutdown` 生效**） |
| 用户偏好 | 严格把关、禁止把失败写成通过、每轮 ≥1 子 agent、指名提交、禁 `git add -A`/裸 commit |

## ② 任务进度（6 项）

| 任务 | 状态 |
|---|---|
| 大任务 3 收尾（6 项） | ✅ 全绿（C21 tunnel 端到端挂起是唯一历史 ⚠️） |
| 大任务 4 阶段 1（调研 3 遍） | ✅ 00-OVERVIEW + 5 库（152 file:line）+ 02-DIFF-MATRIX + 03-DECISION |
| 大任务 4 阶段 2（代码 2 遍） | ✅ MinGW 0 error（254 exe）、MSVC 0 error（270 exe）、compiler.hpp 落地（18 宏） |
| 大任务 4 阶段 3（验收） | 🔶 **98.0% vs 94.8%**；剩余 4+13 已定性；**未达「MinGW=MSVC 100%」** |
| 性能判据（≤10%） | ❌ **未达标**（22/26 >10%）；P0 Max/Min -64.9%、P1 Lease 3.85× 已完成；exp/log 为 MinGW x87 工具链固有 |
| compiler.hpp 迁移 | 🔶 第一波 3 文件 + 第二波 11 处；**剩余 ~124 处**（第三波进行中） |

## ③ 卡点（4 项）

1. **性能 exp/log 9.4×/6.9×**：MinGW `libmingwex` 的 `__expl_internal`/`__logl_internal` 是 **x87 80 位**实现，MSVC UCRT 是 SSE2。**决策（用户 2026-11-20）：不自研**，直接**移植工业库**（fdlibm/musl/ARM optimized-routines，≤1 ULP），`#if GO2CPP_CC_MINGW` 使用、MSVC 保留 UCRT；已登记到 `docs/reports/t3/TODO-INDUSTRIAL.md`「大任务 4 遗留 TODO」。**禁止 SSE2 近似**（违反 1 ULP 契约）。
2. **tunnel-client/server**：需成对启动的端到端示例；单独跑必失败（connect refused），需写配对 launcher 或标记为集成测试。
3. **go2cpp_tests（test_locks）**：环境敏感断言（:1418 reads、:1519 grow_events），时好时坏。
4. **WSL 卡死**：配置已修但需重启生效；`\\wsl.localhost` 偶发不可用 → 一律用 `wsl bash -lc` + WSL 内路径。

## ④ 恢复入口（5 项）

1. **要读**：本文件 → `important_docs/compiler_diff/MinGW_With_MSVC/04-VERIFICATION.md` → `docs/reports/t3/task4-phase3-report.md` → `docs/reports/t3/mingw-remaining-6.md` → `05-PERF.md`/`05-PERF-ANALYSIS.md`；
2. **要跑**：`git -C /UserData/CodexWorkSpace/Go2cpp log -1`；`git status`；`ninja -C /UserData/CodexWorkSpace/Go2cpp/.build-p204 go2cpp_tests`；MinGW 用 `python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\t4_mingw13_build.py`；
3. **最高要求剩余（按优先级）**：
   a. **性能**：装 UCRT 版 MinGW（如 `D:\mingw64-ucrt`）→ 重配 build-mingw-ucrt → 重跑 254 exe + 4 bench 对比 → 确认 exp/log 是否 ≤10%；
   b. **正确性**：tunnel 配对 launcher、test_locks 环境断言、debug_module_demo 示例语义 → 清零剩余 4；MSVC 13 项逐条修/证明；
   c. **可扩展性**：compiler.hpp 剩余 ~124 处迁移（按模块分批，每批 0 error）；
4. **最小验证**：`ctest --test-dir .build-p204 -R 'rpc_cross|p2p_cross|math|kv|log'`；
5. **子 agent 隔离**：独立 build、文件所有权先声明、≤2 并发、prompt 含中文要求。

## ⑤ 定时任务

- 已**暂停**：`schedule-033a88ba-018b-4b09-adc5-441274ee7b75`（30 分钟/轮，target=this_session）。
- **恢复方式**：下次工作流开始时由用户指示恢复（或重建），本会话不自动重启。
