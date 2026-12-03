# AGENTS.md — Go2Cpp 项目协作规范（多 Agent / 提示词 / 报告）

> 本文件是**项目级**协作契约，优先级高于全局 `~/.dsh/AGENTS.md` 的通用条款；冲突时以本文件为准。
> 适用范围：所有 subagent / subagent_fork / workflow 派发，以及所有交付报告与提交。
> 原则：**不节约 token**——提示词与报告都要「够详细、可复跑、可审计」，宁可长，不可含糊。

---

## 一、提示词规范（Prompt Contract）：每个 subagent prompt 必须包含 10 节

> 缺任何一节，父 agent 视为不合格 prompt；子 agent 可要求补充后再开工。

### 1. 任务标识
- 项目、阶段（如「大任务 4 · 第 3 批」）、模块名、任务类型（验收 / 修复 / 补节 / 基准）。
- 一句话完成定义（Definition of Done）。

### 2. 背景与证据
- 真树绝对路径（`/UserData/CodexWorkSpace/Go2cpp`），并显式写「**不是 E:\CodexWorkspace\Go2Cpp 旧副本**」。
- 分支、HEAD commit。
- 问题来源：报告路径 + 章节/行号（如 `docs/reports/t3/module/relay.md §10-1`）、历史 commit、复现命令。
- **禁止**让子 agent 猜背景；不允许「你应该知道」。

### 3. 目标（可验收）
- 具体产物（文件路径 / 报告章节 / 接口签名）。
- 可验收的完成条件（测试数字 / ctest 结果 / 变异红绿 / 报告节数）。

### 4. 范围与文件所有权
- **可改**：精确路径清单（文件或目录）。
- **只读**：`src/`、`include/` 等。
- **禁止**：他人正在改的文件、`git add -A`、裸 `git commit`。
- 共享文件（`cmake/Go2CppTests.cmake`、`include/go2cpp/error/error.hpp` 等）同一时刻只允许 1 个 agent 改；
  发现冲突**立即上报**，不得「先改我的，他再合并」。

### 5. 环境
- 构建目录：`.build-t4-<module>`（独立，不共用 `.build-p204`）。
- CMake 关键参数（`-DCMAKE_BUILD_TYPE=Release`、`-DGO2CPP_BUILD_TESTS=ON`、`-DGO2CPP_WITH_BENTO=ON` 等）。
- 工具链与限制（WSL2 无 sudo/perf_event、Windows 无 OpenSSL、`/tmp` 会被清理等）。
- 网络限制（如需 apt 下载，写清免 sudo 方案）。

### 6. 方法与步骤
- 先读哪些文件（按顺序）、再改哪些、最后如何验证。
- 复杂改动给「最小可行方案 + 备选方案」。
- 明确「先骨架后证据」还是「先实现后测试」。

### 7. 验收命令（可复跑）
- 完整命令（`cmake … && ninja … && ctest …` 或单文件直编），**写全参数与工作目录**。
- 期望输出（数字/关键字，如 `checks=1540 failures=0`、`100% tests passed`）。
- 多轮性能要求：5 轮中位 + CV + `taskset` 绑核 + 与对照同窗口。

### 8. 变异要求（修复/新增接口必做）
- 「改坏 → 测试红 → 还原 → 测试绿」，记录每步命令与输出摘要。
- 变异点必须对应修复点，不允许无关断言。
- 无法变异时写明原因与替代证据（如 ASan/UBSan 报告）。

### 9. 汇报格式
- 按「二、报告规范」执行；≤15 行，结构化字段齐全。

### 10. 禁止事项（硬约束）
- 不 commit（除非父 agent 明确授权）；不 `git add -A`；不裸 `git commit`。
- 不把失败写成通过；不隐瞒未做项；不「应该没问题」。
- 不改他人文件、不 `git checkout/reset/stash` 他人改动。
- 不跑全量构建/全量测试，除非 prompt 授权（超时风险）。
- 不模仿「时间 XX:XX——执行」「执行。快。省 token」式空转输出。

---

## 二、报告规范（Report Contract，仿 GitHub PR / Issue 模板）

### 2.1 子 agent 汇报（≤15 行，必须含 8 个字段）

```
任务：<module / 阶段> @ <HEAD>
结论：完成 / 部分完成 / 阻塞（三选一，必须明确）
变更：<文件清单 + 行数 + 关键 diff 摘要>
验证：<命令 + 输出数字：checks/failures/耗时/CV>
变异：<改坏点 → 红输出摘要 → 还原绿（无则写理由）>
未做：<清单 + 每条理由（不得省略）>
风险与回滚：<影响面 + 回滚方式/commit 可 revert>
下一步：<一个具体可执行动作>
```

### 2.2 模块报告（8 节模板）
按 `docs/reports/t3/ACCEPTANCE-TEMPLATE.md`：
①代码正确性缺陷清单（P0–P3）②默认配置 ③扩展性 ④性能分析+安全优化
⑤public API 100% 覆盖矩阵（逐 API → 测试 file:line）⑥安全审计 6 项
⑦用法+文档时效 ⑧结论（达标 / 已改进 / 不修理由）。

### 2.3 修复报告（Bug 模板，仿 GitHub Bug Report + PR）
```
Context / Reproduction / Root cause / Fix / Verification（命令+数字）
/ Mutation / Regression risk / Rollback / Follow-ups
```
每条必须带 `file:line`、commit hash、可复跑命令。

### 2.4 commit message（Conventional Commits + GitHub 风格）
- 标题：`type(scope): subject`（type ∈ feat/fix/refactor/test/docs/build/perf/chore）。
- 正文：What（改了什么）/ Why（为什么）/ How（怎么验证）。
- Footer：`Refs: docs/reports/t3/module/<module>.md §N`、`Verified: <命令>`。
- 一个逻辑单元一个 commit；提交必须**指名文件**，禁止裸 commit。

### 2.5 证据标准（强制）
- 每个结论必须有：**file:line** 或 **命令 + 输出数字** 或 **commit hash**。
- 禁止「应该没问题」「大概」「基本可用」；失败必须写成失败。
- 性能数字必须给：环境（WSL2/Windows）、绑核、轮数、中位、CV。

---

## 三、并发与隔离

1. **文件所有权按模块隔离**：每个 agent 一个模块目录（`src/<module>`、`tests/<module>`、`docs/module`）。
2. **独立 build 目录**：`.build-t4-<module>`；子任务间不共用；不碰 `.build-p204`（父 agent 独占）。
3. **共享文件串行**：`cmake/*.cmake`、`include/go2cpp/error/error.hpp` 等同一时刻 1 个 agent 改；
   多个 agent 需要注册测试时，由父 agent 统一改一次，子 agent 只提交测试源文件。
4. **完成信号**：测试通过 + 验收命令可复跑 + 汇报字段齐全；「大概做完」不算完成。
5. **父 agent 验收职责**：跑验收命令 + 抽查证据密度（file:line/数字/变异）+ 打回敷衍/缺证据的报告。

---

## 四、验收清单（Checklist，仿 GitHub PR checklist）

提交前逐项打勾，缺项必须写理由：

- [ ] 编译通过（0 error；warning 数量记录）
- [ ] 测试通过（给数字：checks / failures / ctest 通过率）
- [ ] 变异红/还原绿（或写明替代证据）
- [ ] 报告 8 节齐全（或修复模板齐全）
- [ ] 文档更新（API 变更时）
- [ ] 未做项列明 + 理由
- [ ] 提交指名文件（无 `git add -A`、无裸 commit）
- [ ] 工作区无残留（临时脚本已删、变异已还原）

---

## 五、与全局规则的关系

- 全局 `~/.dsh/AGENTS.md` 的「多 agent 协作规则（强制）」仍然有效；
- 本文件在其基础上补充：**提示词 10 节**、**报告 8 字段**、**修复模板**、**commit 规范**、**checklist**；
- 两者冲突时，以**更严格**的一方为准。

---

## 六、并发原语：强制使用项目内置的 concurrency/sync 原语（硬规则，无例外）

> 背景：Go2Cpp 的 G（Fiber）在 hook 边界会 **park**（让出 M）。`std::mutex` 的等待者
> 是**不可被 park 的 OS 线程**——G 持 `std::mutex` 时发生 park，其他等待同一把锁的 G
> 会阻塞在 OS 线程上，**调度器无法切走、锁永远不会释放 → 死锁**；
> `std::condition_variable::wait` 则会直接**阻塞 M**（不是 park），该 M 上其他 G 全停。
> 这不是风格问题，是正确性问题。

### 6.1 必须用（业务代码）

凡涉及并发的业务代码（`user/**`、`mcp/**` 及应用层），**统一使用项目内置原语**：

| 禁止 | 必须使用 | 头文件 |
|---|---|---|
| `std::mutex` / `std::recursive_mutex` / `std::timed_mutex` | `go2cpp::sync::Mutex` / `go2cpp::concurrency::RecursiveMutex` / `TimedMutex` | `include/go2cpp/sync.hpp`、`include/go2cpp/concurrency/recursive_mutex.hpp` |
| `std::condition_variable` / `_any` | `go2cpp::sync::ConditionVariable`（`Wait(Mutex&)`，G 等待时 park） | `include/go2cpp/sync.hpp` |
| `std::lock_guard` / `std::unique_lock` | `Mutex::Lock/Unlock` + RAII 包装（CV 用 `Wait(Mutex&)`，无需 unique_lock） | 同上 |
| `std::thread` / `std::jthread` / `std::async` | `Scheduler::spawn` / `Scheduler::go`（G） | `include/go2cpp/concurrency/scheduler/scheduler.hpp` |
| `std::future` / `std::promise` | `go2cpp::concurrency::Future` / `Promise` | `include/go2cpp/concurrency/future.hpp` |
| `std::atomic` 与锁/CV 组合 | 优先 `go2cpp::sync` 原子/等待原语；单独用 `std::atomic` 做无阻塞计数可接受 | — |

### 6.2 唯一例外（必须写理由）

只有**绝对不会触发 park** 的底层代码可以保留 std 原语，且**必须在代码注释写明为什么安全**：

1. 基座自身实现：`src/scheduler/**`、`src/io/**`、`src/network/hook.cpp`、`src/debug/**` 等
   （它们本身就是 park/wake 的实现方）；
2. 临界区**纯内存**（无 IO、无基座阻塞调用、无 sleep、无日志 flush），且**绝不在 G 内等待**；
3. 明确不参与 Go2Cpp 调度器的独立工具/测试进程；
4. **依赖方向豁免（重要）**：`src/logging/**`、`src/log/**`、`src/config/**`、`src/hash/**`、
   `src/platform/**`、`src/error/**`、`src/core/**`、`src/debug/**` 是**被 `concurrency` 反向依赖**的基础模块
   （`grep` 实测：`concurrency` 依赖 config/logging/hash/platform/error/core/debug）。
   **这些模块禁止改成 `go2cpp::sync::*`**——否则形成 `concurrency → X → concurrency` 循环依赖、无法编译。
   它们属于**合法豁免**：保留 std 原语不是偷懒，是依赖方向约束。
   同理，任何**被 concurrency 依赖**的模块都不得引入 sync/concurrency 依赖
   （判断方法：`grep -rn '#include "go2cpp/concurrency' src/<module> include/go2cpp/<module>` 为空才可改）。
5. **C 类 runtime 自身实现**：`src/concurrency/`、`src/network/hook.cpp`、`src/debug/`、`src/bento/`（native 线程模型）、
   `src/tunnel/`、`src/relay/`、`src/distributed/` 保留 std 原语属合法豁免——它们就是 park/wake 与线程模型的实现方，
   改成基座 sync 会自引用循环。这些目录/文件头部已加「并发豁免（C 类）」注释，明细见 `docs/reports/concurrency-full-audit-2026-12-03.md`。

任何「我认为短」不等于「不会 park」——**判据是：临界区内是否可能调用 hook 接管点/基座阻塞 API**。

### 6.3 代码评审必查项（PR / 验收 checklist 增加）

- [ ] 新增并发代码没有 `std::mutex`/`std::condition_variable`/`std::thread`（或已按 6.2 注释豁免理由）
- [ ] 持锁区间内没有 IO / 日志 flush / sleep / DB 长事务 / `Scheduler::park`
- [ ] 等待用基座 `ConditionVariable::Wait`，不是 `cv.wait(unique_lock)`
- [ ] 审计命令：`grep -rEn 'std::(mutex|recursive_mutex|timed_mutex|condition_variable|lock_guard|unique_lock|thread|async|future|promise)' user/`
- [ ] 审计报告格式：`docs/reports/concurrency-primitives-audit-*.md`（A 危险 / B 待确认 / C 安全）

### 6.4 已知历史问题（2026-12-03 审计）

`docs/reports/concurrency-primitives-audit-2026-12-03.md` 记录 A 类 8 处（G 内持锁跑 handler、
池空 `cv.wait`、转码持锁 sleep、GET 路径持锁 UPDATE、懒建表、锁内 flush）；修复进度见
`docs/longrun/task-ledger-2026-12-01.md`。
