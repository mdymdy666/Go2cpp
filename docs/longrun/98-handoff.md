# Go2Cpp 收尾交接文档（98-handoff）

> 生成时间：2026-11-26 17:25（Asia/Shanghai）
> 原因：父 agent 出现自我循环（S1 伪时间戳流水 + S2 固定短句连发 + S5 用户点破），按 AGENTS.md 6.2 交接。

## ① 项目概况（8 项）

1. **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
2. **git**：分支 `feat/isolated`；HEAD `2816db6`（父 agent 最后一次提交：核心组 P1 修复）；工作树**干净**。
3. **模块结构**：67 个 `go2cpp_*` 库目标；核心依赖链 `runtime`（closure 32）、`network`（16）、`distributed`（18）；
   关键模块：`concurrency`（scheduler/fiber/channel/context/sync/future/io + **新的 select.hpp/channel_base.hpp/fiber_channel.hpp/k_inline_*`）、
   `container`（KInline 9 容器）、`network`/`tunnel`/`rpc`/`p2p`/`relay`/`distributed`/`storage`/`json`/`encoding`/`hash`/`compress`/`math`/`tools`/`metrics`/`debug`。
4. **已完成阶段**：A1–A4 + 大任务 2（G1–G15）+ 大任务 3（T3 验收，有条件通过）+ 大任务 4（收尾）。
5. **Windows 验证**：MinGW 202/10/0（pass/skip/fail）、MSVC 205/12/1（唯一 fail 是 `tunnel-server` 判定误判）；Linux 373=370 通过+3 Skipped。
6. **构建目录**：Linux `.build-p204`（Ninja/Release）；ASan `.build-asan`/`.build-p1core-asan`；MinGW `E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`；MSVC `build-msvc`。
7. **CMake 关键选项**：`GO2CPP_CORE_ONLY`（裁剪预设）、`GO2CPP_MODULE_<X>`（模块开关，数据组 8 模块已修复生效）、`GO2CPP_BUILD_TESTS`、`GO2CPP_WITH_TLS`。
8. **环境限制/用户偏好**：WSL2 无 perf；Windows 沙箱无法创建 CAPI 密钥容器（C1 E2E 需实机）；**用户要求：不把失败写成通过、提交指名文件、每轮 6-8 行汇报、简体中文**。

## ② 任务进度（6 项）

**正在做的任务**：T3 四维巡检后的 P0/P1 修复（已全部完成并提交）。

**已完成（含 commit hash）**：
- T3 四份巡检报告：高可用 `eb34527`、核心组 `b122aef`、数据组 `c06eba8`、网络组 `842bdce`+`5aed867`；
- 数据组 P1/P2 修复：`ff1cf42`（erase 崩溃红→绿、copyable 契约、Migrate 堆、裁剪开关、3 文档）+ `cce914a`（补 erase 测试 242 行）；
- 高可用 P0-1..4 + P1-5：`0a88070`（tunnel Stop UAF 红→绿、rpc Stop 5001ms 预算、accept 退避、distributed max_connections、websocket/sse 默认超时）；
- 核心组 P1-1..4：`2816db6`（fiber 拷贝抛锁死红→绿、Select disarm noexcept、TSan 门禁 7/7 CLEAN、文档符号化）。

**未完成项（按优先级）**：
1. **C1 Windows TLS E2E**（需 Windows 实机）；2. **C3 明文 token**（依赖 C1）；3. **API v1.0.0 冻结**（等用户点头，当前 v0.9.0-rc1）；
4. **B4 模块复用中间层**（拆 runtime → sched/net/dist，2–3 周）；5. **D 全部**（Go API 全量/子线 B，TODO）；
6. **残余风险**：`TSAN_DEBUG_DUMP=ON` 的 9 个既有 race（`sync.cpp:2704`）；`P0-3` 无 EMFILE 注入单测；`relay_stop` flaky（10 次 3 红，已按 B 接受）；
   tunnel 吞吐疑回归（待归因）；其余模块单独 OFF 的 `Tests.cmake` 守卫未加。

**每项状态**：1/2/3 等外部或用户；4 未开始（等点头）；5 TODO；6 记录在案。

**下一步具体动作**：等用户决策（C1 实机 / API 冻结 / B4）；无指示时做「残余风险」中的低风险项（`Tests.cmake` 守卫、tunnel 吞吐归因）。

**预计工作量**：C1 0.5–1 天（需实机）、B4 2–3 周、残余风险清理 1–2 天。

## ③ 卡点（4 项）

1. **卡在哪**：无硬卡点；主要等用户对 C1（实机）/ API 冻结 / B4 的决策。
2. **已试过什么**：relay flaky 修了 5 轮（TurnServer→RelayServer emplace 检查 + fetch_add + 端口诊断），**未根除**（`[srv] ok` 101 vs `size=100` 矛盾未解）；
   已按 B 接受（记录在 04 §9.11）。
3. **需要什么**：Windows 实机（C1 E2E）；用户对 B4 的 go/no-go。
4. **备选方案**：若 B4 不做，模块复用保留 7 个叶子包（`Go2Cpp-modules/base/`）；C1 若长期无实机，文档保持「已实现未验证」的诚实表述。

## ④ 恢复入口（5 项）

1. **要读的文件**：`docs/longrun/10-progress.md`（最新进度）、`docs/reports/t3/acceptance-2026-11-24.md`（§8/§9/§9.8）、
   `docs/reports/t3/{availability-audit,module-audit-core,module-audit-data,module-audit-network}.md`（四份巡检）、
   `important_docs/compiler_diff/MinGW_With_MSVC/{04-VERIFICATION,05-PERF}.md`、`docs/plans/future-plan.md`。
2. **要跑的脚本**：`scripts/run_platform_tests.py`（跨平台跑批）、`tests/concurrency/run_tsan.sh`（TSan 门禁）、
   `scripts/api_surface_scan.py`（API 冻结基线 `symbols_dedup=3978`）。
3. **git status 要确认**：工作树干净；HEAD `2816db6`；`git log --oneline -8` 见上述 commit。
4. **最小验证命令**：`ninja -C .build-p204 go2cpp_tests -j4`（0 error）+ `ctest --test-dir .build-p204 -R 'select|fast_channel|fiber_channel'`（应全绿）。
5. **子 agent 隔离要求**：**同一时刻 ≤3 个 agent**；**文件不冲突**；**每轮 kill 进程（0 残留）**；**禁止 `git add -A`/裸 commit**；
   **write 工具写 `/UserData/...` 会落 `E:\UserData\...`，必须写 `.dsh_tmp` 再 `wsl cp`**。

## ⑤ 定时任务交接（6.2b）

- **旧任务**：`schedule-9b4f5361-5fdf-4f70-8910-08abdc8f193c`，rrule `FREQ=MINUTELY;INTERVAL=15`，target `this_session`（父 session）。
- **处理**：**接棒子 agent** 用 `schedule_create(target="this_session")` 重建（prompt 用本文件的「状态 + 四维方向」）；
  **父 agent 已沉默，旧任务需停掉或让其失效**（子 agent 用 `schedule_edit(active=false)` 停旧任务）。
- **验收**：子 agent `schedule_list` 确认自己的任务 active、旧任务 paused。
