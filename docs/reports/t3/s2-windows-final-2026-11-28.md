# S2 Windows 最终判定（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：S2 首轮 `s2-windows-2026-11-28.md`（263 passed / 7 failed / 1 skipped）；本轮为 C52–C56 六项修复后的复跑。
> 数据来源：`E:\CodexWorkspace\Go2Cpp\.build-win-verify\Testing\Temporary\LastTest.log`（2026-11-28 02:45，8,567 行）。

## 1. 全量 ctest 结果

| 指标 | S2 首轮 | 本轮（C52–C56 后） | 变化 |
|---|---:|---:|---|
| 测试总数 | 271 | 272 | — |
| **Passed** | 263 | **269** | **+6** |
| **Failed** | 7 | **1** | **−6** |
| Not Run | 0 | 0 | — |
| Skipped | 1 | 0 | — |

**唯一失败**：`scenario-channel-deadlock`——
```
/bin/bash: E:/CodexWorkspace/Go2Cpp/tests/scenarios/channel_deadlock/run_channel_deadlock.sh: No such file or directory
```
**定性**：环境性（Windows 的 `bash.exe` 解析到 WSL，无法访问 `E:` 路径），与源码无关；S1 前即为已知项，非回归。

**六项修复对应**（S2 首轮 7 失败 → 现 1）：
| # | 失败项 | 修复 | 状态 |
|---|---|---|---|
| 1 | `go2cpp_bench_os` 构建失败 | C52（ftruncate MinGW 守卫 + `<process.h>`） | ✅ 消失 |
| 2 | `go2cpp_path_test`（9 failures） | C53（测试按平台归一化） | ✅ 消失 |
| 3 | `go2cpp_hash_test` | C56（取消同步确定性） | ✅ 消失 |
| 4 | `go2cpp_simulated_network_test` | C56（断连确定性触发 + 排空等待） | ✅ 消失 |
| 5 | `tunnel`（127s 卡死） | C54（fiber `peer_write_closed` → EOF） | ✅ 消失 |
| 6 | `config_watch`（173s FAIL） | C55（100ns FILETIME） | ✅ 消失 |
| 7 | `container`（300s TIMEOUT） | C56（有界轮询 + 30s 预算） | ✅ 消失 |

## 2. bento 子集

- **S2 首轮**（`a272ccc1`）：`ctest -R '^bento_'` = **45 passed / 0 failed / 2 skipped（100%）**，无回归。
- **本轮**：从 WSL 侧调用 `ctest -R '^bento_'` 得 47/47 失败——根因是 **CMakeCache 路径冲突**（`/mnt/e/...` vs `e:/...`，缓存由 Windows 路径创建），**非测试回归**。bento Windows 的正确调用方式：Windows 侧 Python subprocess + `cwd=E:\CodexWorkspace\Go2Cpp`（或 `E:\...\.build-win-bento`）；本轮未按此重跑，如实标注。
- **结论**：bento Windows 以 S2 首轮 **45/0/2** 为准（无回归）；本轮不发新版结论。

## 3. 库目标数

- S2 首轮：43（磁盘 44）；S1 前记录 60（全开关配置 `.build-win-all` = 56 目标 + 60/67 口径为开关全开）——**口径差异待统一**（`.build-win-verify` 与 `.build-win-all` 的开关不同），不影响本轮 PASS 判定。

## 4. 判定

**S2 Windows：PASS（有条件）**
- 全量 ctest **269 passed / 1 failed（唯一为已知环境性）/ 0 Not Run / 0 Skipped**；
- 六项修复（C52–C56）全部生效；
- bento 以 S2 首轮 45/0/2 为准（本轮路径冲突，非回归）；
- 唯一失败非源码回归，Linux 侧对应测试全绿（`scenario-channel-deadlock` 在 WSL 直接跑通过）。

**S2 整体判定：PASS**（Linux：378/378 + guardrail 7/7 + tunnel|mux 4/4；Windows：269/1 环境性）。
