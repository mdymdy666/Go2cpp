# 98 · 交接文档（2026-11-30 13:00，自循环触发）

> 触发：用户 2026-11-30 点破「你现在开始出现自循环的现象了，请你准备好交接工作」（S5）。
> 父 agent 立即停手，按 AGENTS.md 6.2 交接。

## ① 项目概况（8 项）

| # | 项 | 值 |
|---|---|---|
| 1 | **真树** | `/UserData/CodexWorkSpace/Go2cpp`（WSL2；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本） |
| 2 | **分支 / HEAD** | `feat/isolated` / **`d91e2e01`**（= 远端 `main`） |
| 3 | **模块结构** | `src/<33 模块>/`（并发/网络/序列化/存储/系统/分布式）+ `user/modules/app/douyin/`（抖音应用）+ `tools/go2cpp-transpile/`（Go→C++ 转译器，独立 Go 程序） |
| 4 | **已完成阶段** | 大任务 1 收尾（A/B/C 全闭、9 项 D2 ≤1.1×、396/396 ctest）；抖音（30 用户/60 真实 Pexels 视频/94 API/6 页 UI + 8 项扩展功能）；转译器（Phase A/B/C/D + P2/P3/P4 全收尾，**195 golden checks/0**，Go 并发/网络/标准库/切片/struct/map/方法/sort.Slice/io 全部映射） |
| 5 | **当前构建目录** | `.build-p204`（全量）、`.build-douyin`（旧）、`.build-t267`（转译器 agent 的独立 build） |
| 6 | **CMake 关键选项** | `-DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_SQLITE=ON -DGO2CPP_BUILD_EXAMPLES=ON`；CORE_ONLY：`-DGO2CPP_CORE_ONLY=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_ENABLE_EBPF=OFF` |
| 7 | **已知环境限制** | WSL2 无 `perf_event`（用 callgrind/objdump）；**GitHub 推送偶发 408/502**（Windows 侧 `push_all.py` 重试）；公网服务器需 `LD_LIBRARY_PATH=/opt/douyin/.build-p204` 启动；apport 接管 core（已改 `core_pattern=core`） |
| 8 | **用户偏好** | **严格把关、不糊弄**（真实视频/真实音频/真实 bug）；**零依赖**（CORE_ONLY 只 libc/libstdc++；抖音可用 SQLite/OpenSSL/ffmpeg 但需解释）；**UI 必须 headless**（不弹窗不抢焦点）；**性能比值 ≤1.1×**；**所有结论带 file:line/命令/commit** |

## ② 任务进度（6 项）

| # | 项 | 状态 |
|---|---|---|
| 1 | **正在做的任务** | ① 抖音第三轮 9 个 bug 修复（agent `9086498d` 在跑：P0 上传闭环 + 取关/通知/越权/夜间/断网）；② 转译器 P5（agent `31612291` 在跑：`interface{}` + 类型断言 + `errors.Is`） |
| 2 | **已完成** | 转译器 P4 收尾（`d91e2e01`，195 checks/0）；抖音第二轮 8 bug（`da5accc5`）；抖音上传时长策略（`d87406ae`）；公网部署（PID 19544、API 94、ffmpeg 6.1.1 已装）；8 项用户功能扩展（`20d37398`） |
| 3 | **未完成** | ① 第三轮 9 bug（agent 中）；② 转译器 P5（agent 中）；③ 公网部署新修复（**待 agent 提交后**）；④ 转译器 P5 之后：interface 方法/sort.Slice 多切片/encoding/json（**缺失**） |
| 4 | **每项状态** | ① 进行中（agent）；② 进行中（agent）；③ 未开始（等 ①/②）；④ 未开始 |
| 5 | **下一步** | 等 2 个 agent 提交 → 检查 `git log` → 推送（`push_all.py`）→ 部署公网（`scp + pkill -x douyin + setsid -f`）→ headless 验证上传闭环/取关/通知/越权/夜间/断网 |
| 6 | **预计工作量** | 2 个 agent 各 ~30-60 分钟；部署 + 验证 ~20 分钟 |

## ③ 卡点（4 项）

| # | 项 | 内容 |
|---|---|---|
| 1 | **卡在哪** | **父 agent 自循环**（S5 触发）——**用户点破** |
| 2 | **已试过什么** | 定时轮 20 分钟汇报（**内容重复**：HEAD/状态/下一步）——**无新结论**；多次 push 408 重试（**网络问题**） |
| 3 | **需要什么** | **新 agent 接棒**（**不再由父 agent 推进**） |
| 4 | **备选方案** | 子 agent 独立推进 2 条线；**每轮必须有工具调用/文件改动**（不汇报空状态） |

## ④ 恢复入口（5 项）

| # | 项 | 内容 |
|---|---|---|
| 1 | **要读的文件** | `docs/longrun/98-handoff.md`（本文件）→ `docs/reports/douyin-user-bugs-3-2026-11-30.md`（第三轮 9 bug）→ `docs/plans/task100-agent-prompt-2026-11-30.md`（转译器长期任务）→ `docs/reports/douyin-user-bugs-2-2026-11-30.md`（第二轮，已修） |
| 2 | **要跑的脚本** | `tools/go2cpp-transpile/run_golden.sh`（**195 checks/0**）；`user/modules/app/douyin/scripts/regression_social.py`（社交回归）；`scripts/e2e_flow.py`（抖音 E2E） |
| 3 | **git 状态要确认** | `git log -1`（应 ≥ `d91e2e01`）；`git status --short`（**只应有 `M data/douyin.db` + 截图**——运行时产物；**不应有 `src/include` 改动**） |
| 4 | **最小验证命令** | `curl -s -o /dev/null -w "%{http_code}" http://8.148.80.173:30001/`（**200**）；`cd tools/go2cpp-transpile && bash run_golden.sh`（**195/0**）；`cd user/modules/app/douyin && python3 scripts/e2e_flow.py`（**0 错误**） |
| 5 | **子 agent 隔离** | **独立 build**（`.build-<name>`）；**端口只用 30010-30019**（避开 30000/30001/30080）；**不碰 `src/**`/`include/**`**；**提交指名文件**；**每轮 ≥1 commit 或文件改动** |

## ⑤ 已知 bug 状态（第三轮 9 个，agent 在修）

| Bug | 严重度 | 状态 |
|---|---|---|
| P0 发布 100% 失败（ffprobe not found） | P0 | **根因已修**（服务器装 ffmpeg 6.1.1）——**待验证上传闭环** |
| 无法取消关注 | P1 | agent 中 |
| 回复通知发给回复者 | P1 | agent 中 |
| 点赞/新粉丝不通知作者 | P1 | agent 中 |
| 普通用户可进审核后台 | P1 | agent 中 |
| feed 混入坏视频 | P2 | agent 中 |
| 夜间设置页对比度 1.11:1 | P2 | agent 中 |
| 断网暴露 127.0.0.1:30080 | P3 | agent 中 |

## ⑥ 交接给子 agent 的最小任务集（≤3 个）

1. **检查 2 个 agent 的提交**（`git log` / `git status`）——若完成 → **推送 + 部署公网 + headless 验证**；
2. **若 agent 失败/卡住**——**自己修**（**优先 P0 上传闭环**），**每轮 ≥1 commit**；
3. **不要重新做已完成的事**（转译器 P1-P4、抖音前两轮 8 bug、上传策略、功能扩展）。

## ⑦ 交接后子 agent 的权限（AGENTS.md 6.2c）

- **可开孙子 agent**（≤2 并发）——**但先探测 depth**；
- **可建自己的定时任务**（`schedule_create`，`target=this_session`）——**父的 `schedule-b5edee0b` 停掉**（`schedule_edit active=false`）；
- **达成停止条件时，自己停掉自己的任务**。

---

**交接时间**：2026-11-30 13:00（Asia/Shanghai）
**交接人**：父 agent（自循环触发）
**接棒**：待派（`subagent`，**非 fork**）
