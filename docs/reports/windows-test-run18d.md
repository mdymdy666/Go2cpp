# Windows 第十八轮 D：platform fastfail 修复验证（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 被测代码：真树 `b44d0b4`（ftruncate 负 fd 守卫、SetCloExec 契约收窄、用例改用
> 有效 fd）。构建：robocopy 同步后 `cmake --build` **rc=0**（18d 脚本首次返回 1
> 但无 `error C`/`error LNK` 行，单独重跑确认 rc=0，仅 LNK4044 警告，判定 MSBuild
> 瞬时失败而非代码错误）。
>
> **结论：7 个目标 exe 全部 PASS。** 其中 `go2cpp_tests` 首次跑出现 `failures=2`
> （已知 flaky 项：debug_scheduler / test_locks / timer_replay），**随后连跑 3 次
> 均 0 failures**，判定 flaky 而非本次改动回归。
>
> 原始结果表保留在下文（首次跑的 go2cpp_tests 行记为 FAIL，复跑结论见本节）。

共 7 个目标 exe，**PASS 6 / FAIL 1**

| exe | 结果 | rc | 耗时 | 末行/失败摘要 |
|---|---|---|---|---|
| go2cpp_platform_test.exe | PASS | 0 | 3.3s | platform: 983953 checks, 0 failures, 0 skips |
| go2cpp_platform_cross_test.exe | PASS | 0 | 0.9s | platform_cross: 275 checks, 0 failures, 0 skips |
| go2cpp_distributed_cross_process_trace_test.exe | PASS | 0 | 1.8s | distributed_cross_process_trace_test: all cases passed |
| go2cpp_storage_cross_test.exe | PASS | 0 | 0.2s | RESULT: PASS |
| p2p_test_stun.exe | PASS | 0 | 2.9s | [test_stun] checks=2303 failures=0 skips=0 |
| p2p_test_p2p.exe | PASS | 0 | 4.7s | [test_p2p] checks=111 failures=0 skips=0 |
| go2cpp_tests.exe | **FAIL** | 1 | 74.9s | [test] failures=2 |
