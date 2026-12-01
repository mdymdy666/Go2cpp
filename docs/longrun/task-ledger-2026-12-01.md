# 任务台账（2026-12-01）

> 协调者维护；每轮更新。真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`。
> 基线（2026-12-01 15:35 实测）：run_golden `checks=205 failures=0`；ctest `396 tests / 0 failed / 3 skipped`（exit 0）。

## 任务表

| # | 任务 | 负责 | 文件边界 | 验收命令 | 状态 | commit | 备注 |
|---|---|---|---|---|---|---|---|
| B1 | 转译器 GC 所有权 PoC | 子 agent B | `tools/go2cpp-transpile/**`、`docs/plans/transpiler-*` | `bash run_golden.sh` → `checks>=210 failures=0` | 进行中 | - | 2026-12-01 15:35 派单 |
| A2 | GC 分类表 + 逃逸分析 | 子 agent `9590b1c6` | `docs/plans/gc-memory-model-2026-12-01.md` | `grep -c '^| M'` = 12 + `-gcflags=-m` 对齐 ≥10 变量 | running | - | 2026-12-01 15:50 派单；只读 tools |
| C3 | 项目组织（go.work/internal） | 子 agent `c30af744` | `/tmp/wt-org`（worktree，feat/org） | `bash run_org.sh` + `go vet/test` + 负向退出码≠0 | running | - | 2026-12-01 15:50 派单；主树只读 |
| A1 | 抖音第三轮 8 bug 复核 | 待派 | `user/modules/app/douyin/**` | `python3 scripts/e2e_flow.py` → 0 错误 | 待派 | `4bb301f9`/`98add0bf` | 8 bug 已修并本地+公网验证，差 e2e 基线复核 |
| C1 | 库侧 examples 续（error/container/json） | 待派 | `examples/**`、`examples/README.md` | `g++ ... && ./demo` → rc=0 + 变异红绿 | 暂停 | `207b86a4`/`d70a281e`/`266fb002` | hash/encoding/bufio/compress 已完成，余模块排队 |
| C2 | C++20 升级评估 + 协程试点 | 待派 | `docs/plans/cpp20-*`、`tests/cpp20/**`、`cmake/`（只加选项） | `g++ -std=c++20 -fcoroutines` 编译 + `ctest -R cpp20` | 未开始 | - | 三线文档线 C 任务 B |

## 决策记录

| 日期 | 决策 | 备选 | 理由 | 影响 |
|---|---|---|---|---|
| 2026-12-01 | 本轮先派线 B（GC），A/C 暂缓 | 先派 A 复核 / 先派 C 模块 | GC 是转译器主线阻塞项，205→≥210 可量化验收；A 的 8 bug 已修完，复核成本低于新功能 | 2 核机器上只跑 1 个 agent，避免 build/端口争抢 |
| 2026-12-01 | 子 agent 用 `subagent`（新上下文）而非 fork | `subagent_fork` | 避免继承旧对话与循环输出；新上下文只读文档更干净 | prompt 必须自包含（真树/边界/验收全写死） |
| 2026-12-01 | 授权子 agent 自己 commit（指名文件） | 父 agent 代 commit | 子 agent 产出在自己的 worktree/同一树，代 commit 易扫进别人改动 | 父验收时用 `git show --stat` 查边界 |
| 2026-12-01 | 3 个 agent 并行（B1 主树 tools、A2 主树 docs、C3 独立 worktree） | 串行派 | 用户要求 GC 先行多阶段分析；三者文件集不相交：B1 写 tools+gc 文档，A2 只写 gc-memory-model 文档，C3 在 /tmp/wt-org | 合并时只 cherry-pick C3 的 feat/org；冲突面 = 0（不同文件） |

## 风险登记

| 风险 | 概率 | 影响 | 缓解 |
|---|---|---|---|
| GC PoC 改 `lower.go` 影响现有 205 checks | 中 | golden 大面积红 | prompt 限定「只新增文件 + 独立模型」；验收先跑旧 205 再跑新增 |
| 子 agent 超时/空转 | 中 | 本轮无产出 | 80 分钟/20 次工具调用预算；我盯 status，失败按三击规则改派或自己做 |
| 子 agent 误改 `src/include/user` | 低 | 违反只读约束 | 验收 `git show --stat` 逐文件核对；发现即 revert 对应文件并打回 |
| 子 agent 自建定时任务失败（depth 限制） | 中 | 少一条自动推进 | 汇报里允许跳过；由我下一轮补派 |
| C3 worktree 与主树 HEAD 漂移导致 cherry-pick 冲突 | 中 | 合并返工 | 固定从 e866b95b 建 worktree；合并前先 `git log` 对齐 |
| 三个 agent 同时跑 go build 抢 2 核 | 高 | 耗时翻倍 | A2 不跑构建、C3 不跑 run_golden；B1 独占 run_golden |
