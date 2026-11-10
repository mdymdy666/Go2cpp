# 全模块验收矩阵（任务 2.3 · 静态骨架）

> **生成**：2026-11-10（阶段二 R1，静态分析，**未编译**）。
> **用途**：确保「整个跨平台处理的模块都经过此轮检验，不能漏掉任何一个」。
> **填表规则**：每行最终必须有 `文档判定` / `代码状态` / `测试覆盖` / `结论` 四项；
> **`结论` 只允许**：`✅ 通过` / `⚠️ 有条件通过（写明条件）` / `❌ 未通过（写明缺口）`。

| # | 模块 | 文件数 | 点数 | 文档判定 | 测试覆盖 | 静态核对 | 结论 |
|---:|---|---:|---:|---|---|---|---|
| 1 | `include/go2cpp` | 64 | 365 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 2 | `tests/bento` | 47 | 297 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 3 | `src/os` | 22 | 269 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 4 | `benchmarks` | 14 | 222 | DONE（L3 分类） | **无 tests 目录** | — | ⏳ 待验 |
| 5 | `tests/network` | 20 | 204 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 6 | `src/network` | 10 | 199 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 7 | `tools` | 27 | 198 | DONE（L3 分类） | 9 cpp / 已接线 | — | ⏳ 待验 |
| 8 | `tests/concurrency` | 29 | 187 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 9 | `tests/os` | 13 | 185 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 10 | `src/concurrency` | 8 | 135 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 11 | `user` | 24 | 122 | DONE（L3 分类） | **无 tests 目录** | — | ⏳ 待验 |
| 12 | `src/bento` | 15 | 119 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 13 | `mcp` | 23 | 78 | DONE（L3 分类） | **无 tests 目录** | — | ⏳ 待验 |
| 14 | `tests/storage` | 10 | 58 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 15 | `src/debug` | 4 | 50 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 16 | `tests/rd_net` | 3 | 48 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 17 | `app` | 8 | 44 | DONE（L3 分类） | 12 cpp / 已接线 | — | ⏳ 待验 |
| 18 | `tests/bench` | 7 | 37 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 19 | `src/path` | 1 | 34 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 20 | `tests/relay` | 3 | 31 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 21 | `src/platform` | 5 | 31 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 22 | `src/storage` | 4 | 29 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 23 | `src/rd_net` | 2 | 27 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 24 | `src/media` | 3 | 27 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 25 | `tests/bufio` | 4 | 26 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 26 | `tests/debug` | 8 | 23 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 27 | `tests/distributed` | 4 | 21 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 28 | `bpf` | 7 | 19 | DONE（不可能等价×19） | **无 tests 目录** | — | ⏳ 待验 |
| 29 | `tests/replay` | 7 | 19 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 30 | `examples` | 4 | 18 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 31 | `tests/p2p` | 2 | 17 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 32 | `tests/config` | 4 | 16 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 33 | `src/p2p` | 2 | 12 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 34 | `tests/app` | 3 | 11 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 35 | `src/relay` | 1 | 11 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 36 | `src/app` | 2 | 11 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 37 | `src/tunnel` | 4 | 9 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 38 | `tests/compress` | 1 | 8 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 39 | `tests/go_api` | 1 | 8 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 40 | `src/distributed` | 2 | 8 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 41 | `tests/error` | 3 | 7 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 42 | `tests/json` | 1 | 7 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 43 | `tests/container` | 2 | 6 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 44 | `tests/rpc` | 2 | 6 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 45 | `collab` | 1 | 5 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 46 | `tests/logging` | 2 | 4 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 47 | `tests/path` | 1 | 4 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 48 | `tests/scenarios` | 4 | 4 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 49 | `src/rpc` | 1 | 4 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 50 | `src/logging` | 1 | 3 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 51 | `src/config` | 2 | 3 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 52 | `tests/encoding` | 1 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 53 | `tests/windows` | 1 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 54 | `tests/frame` | 1 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 55 | `tests/math` | 1 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 56 | `tests/hash` | 1 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 57 | `tests/media` | 2 | 2 | DONE（tests-misc.md） | **无 tests 目录** | — | ⏳ 待验 |
| 58 | `src/encoding` | 1 | 2 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 59 | `src/compress` | 1 | 1 | DONE | **无 tests 目录** | — | ⏳ 待验 |
| 60 | `src/hash` | 1 | 1 | DONE | **无 tests 目录** | — | ⏳ 待验 |

---

**合计 60 行**（INVENTORY 全部模块）。

## 填表计划

| 步骤 | 做什么 | 判据 |
|---|---|---|
| 1 | **静态核对**（本表）：文档是否存在、测试是否存在且接线 | 已生成 |
| 2 | **动态验证**：每个模块跑它的测试，记录通过/失败 | 全绿或写明失败 |
| 3 | **文档-代码对齐**：文档说「已修」的，`grep`/`read` 代码确认 | 一致 |
| 4 | **结论**：三档之一 | 无一遗漏 |
