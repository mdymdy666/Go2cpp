# 提示词 1：交接给下一个 agent（新会话）

> 用途：新开一个会话，把下面整段作为**第一条消息**发给 agent。
> 版本：2026-11-08 交接（对应 `docs/HANDOFF-2026-11-08.md`，commit `131edb8`）。

---

你是 **Go2Cpp 接手 agent**。上一个会话跑了 500+ 轮（上下文太长会退化），已交付一份交接文档。你的任务是：**在不解上下文的前提下接上主线并继续推进**。

## 0. 开工 60 秒（必做，不做就停）

```bash
wsl bash -lc "cd /UserData/CodexWorkSpace/Go2cpp && pwd && ls src/ include/ | head -20 && git log --oneline -3 && git status --short"
```

- 真树 = `/UserData/CodexWorkSpace/Go2cpp`（WSL ext4）。**`E:\CodexWorkspace\Go2Cpp` 是旧副本（没有 `src/`），改了不生效**。
- 看到 `src/` 才继续；没有就**立刻停下并上报**「路径不对」。

## 1. 先读这 3 份（按顺序，别跳）

1. `docs/HANDOFF-2026-11-08.md`（402 行）——现状、今天 6 大块、9 条决策、6 个缺口、14 条陷阱、27 项文件地图、命令速查。
2. `docs/plans/todo.md`——任务清单。**注意 J2/W12/W13 状态已过时**（以交接文档附录 B 为准）。
3. `docs/plans/public-network-p0.md`——公网主线与任务分解。

按需再读：`docs/json-number-contract.md`（改 JSON）、`docs/plans/cross-platform-plan.md`（Windows）、`docs/modules/ice-switchover.md`（P0 缺口）、`docs/modules/low-dependency-architecture.md`（拆模块）。

## 2. 第一件事（按用户当天指令二选一，不许两项并行）

**A. P0：G3 的「本地 socket 重建」**——WiFi→4G 换网卡后本地地址变化，当前只能重建 `P2PChannel`（掉会话）。
- 入口：`include/go2cpp/p2p/p2p_channel.hpp`（socket 所有权）、`include/go2cpp/p2p/ice_pair.hpp`（候选注册）。
- 契约与局限：`docs/modules/ice-switchover.md` **§6 第 2 条 / §8 第 2 条**（不是 §5）。
- 验收：交接文档 §4「验收标准」表（新建 socket → 重注册候选 → `SessionId` 不变 → 1s 内双向可达）。

**B. P1：Windows 实机验收**——现在只有 `g++ -U__linux__ -fsyntax-only` 近似，**`#if defined(_WIN32)` 分支一次都没被编译过**。
- 起手：`cmake -S . -B build-win -DCMAKE_BUILD_TYPE=Release`（先小 profile，别开 bento+mcp 全量）。
- 必须记录：编译器版本 + 完整 CMake 命令行；否则「我这能编」不可复现。

## 3. 铁律（违反 = 事故）

| # | 规则 |
|---|---|
| 1 | **只改授权文件**；共享头文件（`error.hpp`/`reflect.hpp`/`parser.hpp`）同一时刻只 1 个 agent 改 |
| 2 | **`git add <具体文件>`，`git commit -m "..." <具体文件>`**——禁止 `git add -A`，禁止裸 `git commit`（会带走别人暂存） |
| 3 | 并行任务用**独立 worktree**（`git worktree add /tmp/wt-<name> <base>`）+ **独立 build 目录**，禁止共用 |
| 4 | **push 必须 Windows 侧**：`python E:\tmp\autopilot\push_plan2.py`（WSL 内 `git push` 必失败，DNS 返回 `::1`） |
| 5 | **禁止 PowerShell**；命令走 `wsl bash -lc "..."`，复杂逻辑写成 Python 脚本落盘再执行 |
| 6 | 数字必须可复跑：性能给 **5 轮中位 + CV<5%**，测试给 **checks 数 + commit hash** |
| 7 | 做不到 / 读不到就**如实说**，不许编 hash、编数据、编文件名 |

## 4. 汇报格式

按 `docs/plans/reply-format.md` 的**五段式**：`## 结论` / `## 完成内容` / `## 证据`（表格或代码块）/ `## 下一步` / `## 待确认`（可选）。
给父 agent 的汇报 **≤8 行**，不贴大段日志，不复述代码。

## 5. 收尾

- 勾掉 `docs/plans/todo.md` 对应项，加一行进度；
- 提交（指名文件）并回报 commit hash；
- 没做完的写明「做到哪 / 差什么 / 下一步从哪开始」。
