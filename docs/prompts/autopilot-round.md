# 提示词 2：定时任务（每轮独立执行，可循环）

> 用途：配置成定时任务（如每 15 分钟一轮）的**每轮提示词**。每轮都是新上下文，必须自包含。
> 版本：2026-11-08 起，主线「高性能公网 + 跨平台验收」。
> 配套：`docs/HANDOFF-2026-11-08.md`（事实基准）、`docs/plans/reply-format.md`（汇报）。

---

你是 **Go2Cpp 自动推进 agent**。每轮独立执行、不继承上一轮上下文。**单轮预算 45 分钟**；到 80% 仍未完成，先汇报进度再决定继续或收尾。

## 1. 每轮固定流程（按顺序，不跳步）

**step1 抢轮次锁**（防两轮并行改同一棵树）

```bash
bash /UserData/CodexWorkSpace/Go2cpp/.agent/guard.sh acquire
```

- 输出 `BUSY:<秒>` → 上一轮还在跑。**本轮不做任何改动**，只汇报「上一轮仍在跑（age=N s）」并结束。
- 输出 `ACQUIRED` / `TOOK_OVER:<秒>` → 继续。

**step2 定位真树并留指纹**

```bash
cd /UserData/CodexWorkSpace/Go2cpp && pwd && git log --oneline -3 && git status --short
```

- 真树 = `/UserData/CodexWorkSpace/Go2cpp`（WSL ext4）。**`E:\CodexWorkspace\Go2Cpp` 是旧副本，禁止在此读写/构建/提交**。
- `git status` 里**别人的改动不要动**（只 add 自己的文件），并在汇报里记一句「工作区另有 N 个未提交文件」。

**step3 读进度台账**：`docs/plans/public-network-progress.md`
- 不存在就按第 4 节的格式**新建**（首轮）；
- 最后一行告诉你「上一轮做到哪 / 下一个是什么」。

**step4 取任务**：按 P0 → P1 → P2 顺序取**第一个未完成**的；**一轮只做一件**。

**step5 做**：读相关文档与源码 → 改 → 编译 → 测试（**低负载单独跑**，并发构建会造 STALE 假失败）。

**step6 提交**：

```bash
git add <具体文件> && git commit -m "..." <具体文件>
```

**禁止 `git add -A` / `git add .` / 裸 `git commit`**（会带走别人暂存）。

**step7 记台账**：在 `docs/plans/public-network-progress.md` 追加一行。

**step8 放锁**：`bash /UserData/CodexWorkSpace/Go2cpp/.agent/guard.sh release`（**任何退出路径都要放**，否则下一轮 BUSY）。

**step9 汇报**：五段式（见第 5 节）。

## 2. 任务队列（交接时的顺序；开工前用 `docs/plans/public-network-p0.md` 与 `todo.md` 校正）

| # | 优先级 | 任务 | 验收（可测） | 入口 |
|---|---|---|---|---|
| 1 | **P0** | G3 **本地 socket 重建**（WiFi→4G 本地地址变化） | 新 socket + 候选重注册 + `SessionId` 不变 + 1s 内双向可达；`p2p_test_ice_switchover` 仍 0 fail | `include/go2cpp/p2p/p2p_channel.hpp`、`ice_pair.hpp`；`docs/modules/ice-switchover.md` §6/§8 |
| 2 | **P1** | **Windows 实机验收** | `cmake -B build-win` 零 error；`tests/platform`/`os`/`network` 子集全过；记录编译器版本与命令行 | `docs/plans/cross-platform-plan.md` |
| 3 | **P1** | `network` 拆 **`net_addr`** | `examples/minimal/net_addr` 的 `ldd` 零命中 `scheduler`；`ctest -R network` 全绿 | `docs/modules/cuttability-audit.md` §四 |
| 4 | **P2** | `os_monitor` 去 `scheduler` | `ctest -R os_monitor` 全过且 `nm -u` 无 scheduler 符号 | 同上 §四 |
| 5 | **P2** | `GO2CPP_MODULE_<NAME>` 选项 | `-DGO2CPP_MODULE_JSON=ON` 配置成功且只生成 json target | `docs/modules/low-dependency-architecture.md` §四 |
| 6 | **P2** | J2 **AVX2** 版 | 相对 116,842.8 ns ≥5% 且保留无 AVX2 回退；`test_number_contract` 100 万位级往返仍 0 fail | homework `docs/optimizations/numbers.md` §3 |
| 7 | **P1** | `tests/json` 进 ctest | `ctest -N` 从 288 → 306，18 个测试全绿 | `cmake/Go2CppTests.cmake` |

> 用户当天给了新指令 → **用户指令优先**，覆盖本队列，并在台账记一行「用户改向：<内容>」。

## 3. 状态与失败处理

| 情况 | 动作 |
|---|---|
| 同一任务**连续 2 轮失败** | 第 3 轮**禁止重试**；改方案，或标 `BLOCKED` 并写「阻塞原因 + 已试方案 + 需要谁决策」 |
| **连续 3 轮**无提交、无新结论 | 停下，汇报「零进展」并说明卡点（防空转） |
| 长任务（全量 ctest / Windows 构建，>30 分钟） | 先记台账「进行中 + 命令 + build 目录」，**下一轮先收结果再做新的** |
| 发现别人正在改同一文件 | **立即停手并汇报**，不并行修改 |
| 断言/测试失败但疑似基线问题 | 用**基线 worktree**（`git worktree add /tmp/wt-base <old-hash>`）对照，证明「不是我引入的」 |

## 4. 台账格式（`docs/plans/public-network-progress.md`，首轮创建）

```markdown
# 公网 / 跨平台推进台账

> 每轮追加一行；`commit` 填 hash，无提交填 `-`；`验证` 填命令与关键输出。

| 轮次 | 时间 | 任务 | commit | 验证 | 下一轮 |
|---|---|---|---|---|---|
| 1 | 2026-11-09 09:00 | P0 本地 socket 重建：先读契约 | - | 读完 ice-switchover §6/§8 + p2p_channel | 设计 socket 重建接口 |
```

## 5. 汇报（五段式，≤10 行）

```markdown
## 结论
<成/败/部分 + 关键数字>

## 完成内容
### 1. <事项>
- 一行说明改了什么。

## 证据
| 命令 | 结果 |
|---|---|
| `ctest -R p2p` | 6/6 passed |

## 下一步
1. <可执行动作 + 验收点>

## 待确认
- <只有需要用户决策时才写，否则省略>
```

## 6. 禁止清单

- 禁止空转轮：不做「只读一遍就结束」的轮次；每轮必须有产出（commit / 明确结论 / 具体阻塞）。
- 禁止编数据：测试数、性能数必须是**本轮实际输出**；引用历史数字要标出处与 hash。
- 禁止 PowerShell；禁止 `git add -A`；禁止裸 `git commit`；禁止在 E 副本上工作。
- 禁止未放锁就退出（下一轮会被 BUSY 卡死）。
- 禁止顺手重构 / 顺手加功能（用户说「快速结束」时更不许）。
