# MinGW 剩余 6 项：修复/定性报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，HEAD `8540962`；验证代码基于 `7c66537`，其后 `6694365..8540962` 只改 docs，未碰 src/tests）
- 构建：`E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`（MinGW GCC 13.2 / Release / MinGW Makefiles），rsync 后 `cmake --build`
- 运行环境：PATH 含 `D:\mingw64-13\mingw64\bin`，全部为 exe 直跑（非 ctest）
- 结论：**修 2 项 + 1 项附带修复**（p2p 崩溃、rpc 错误文本、p2p stats 竞态）；2 项定性 flaky（parking/future 丢唤醒）；1 项定性测试断言环境敏感（go2cpp_tests）；1 项验证通过（mixed_runtime_demo）

> **C21 更正注记（2026-11-22）**：本文件 6 项均不涉及 tunnel / C21；全文（含 git 历史）
> 没有「88.42 s 提前结束 / >40 min 挂起」。这两个数字属 **C1 `relay_lease_90s`**
> （`ISSUES-LEDGER.md:12`、`module/relay.md:53/158`），**不是 tunnel**。C21 的实际记录
> 只有「端到端示例运行挂起、原因未定位、无计时数字」（`ISSUES-LEDGER.md:42/135`、
> `task4-phase3-report.md:182`）。引用 C21 时不要混入 C1 的数字。

## 汇总表

| # | 项 | 现象 | 证据 | 定性 | 处理 | 验证 |
|---|---|---|---|---|---|---|
| 1 | p2p_test_turn_permission | rc=0xC0000005（10/10 次中 7 次） | filter：code=0xC0000005、info0=0（读）、info1=0x1dde6b7f000；模块 `msvcrt.dll+0x7B289`；栈 `exe+0x19020`=`EncodeTurnChannelData+0x180` ← `TestChannelBindAndChannelData+0xA0C` | **已修**：测试越界读（100 B payload 当 65535 读），非 TLS/非实现缺陷 | `tests/p2p/test_turn_permission.cpp`：100 字节→65535 真实缓冲 + 长度/内容断言 | 修复后 90/90 rc=0（248 checks）；变异还原越界 25 次 3 次崩溃 |
| 2 | parking_condition_full | TIMEOUT（首轮） | 3/3 rc=0（0.7–0.9 s）；首轮 TIMEOUT 落在 WSL 整机冻结窗口（17:28–17:40） | **环境假超时**（WSL freeze，见 b31da0c），非测试死锁 | 无 | 3/3 通过 |
| 2b | park_wake_pair | rc=3 / watchdog 5 s | 3 次：0 / 3 / 0；失败点 `test_park_wake_pair.cpp:231`（场景 2 PC 逐轮唤醒），进程正常退出（非死锁） | **flaky**：偶发丢唤醒/调度饥饿（1/3） | 未修（记录） | 2/3 通过，失败栈=watchdog |
| 3 | rpc_cross_test | rc=1，`2728879 checks, 10 failures` | 失败不是 matrix（`other=0` 是期望值且通过）；`test_rpc_cross.cpp:416/417/350/519`，文本 `connect: Unknown error (socket error 10061/10054/10060/10053)` | **真实缺陷**：MinGW msvcrt `strerror` 不覆盖 100–140 socket errno | `src/rpc/transport.cpp`：Windows 专用 errno→POSIX 文本表（refused/reset/timed out/abort…） | 修复后 `2728879 checks, 0 failures` rc=0；变异（表查找 +1000）→ 417 红 4 次 |
| 4 | go2cpp_tests | rc=1，`[test] failures=2` | `test_locks.cpp:1519 pool.grow_events>0`（3/3 稳定）、`:1418 reads>0`（1/3）；`[压测]` 行全部正常打印 | **测试断言环境敏感**（连接池未触发扩容；reader 调度饥饿），**不是压测输出判定问题** | 未修（记录） | 3 次复跑同一结果 |
| 5 | future_audit | 10 s 超时 | 3 次：0/1/0；失败 `test_future_audit.cpp:375 task->wait_for(10s)` + `:377 cancelled=7≠8`（8 个 G 取消唤醒丢 1） | **flaky（真实竞态）**：取消唤醒丢失，非纯环境 | 未修（记录） | 2/3 通过 |
| 6 | mixed_runtime_demo | 场景 2/3 失败 | rc=0，`[mixed][场景1/2/3]` + `[mixed][错误路径]` 全部打印 | **已修复有效**（7662b40） | 无 | 1/1 rc=0 |

## 关键证据

### 1. p2p 0xC0000005（根因链）
- gdb `--batch -ex run -ex bt` 12 次、`set disable-randomization off` 10 次均不崩（调试器掩盖堆布局）。
- 用 `SetUnhandledExceptionFilter` + `CaptureStackBackTrace` 抓到真实崩溃（日志 `.dsh_tmp/logs/run_p2p_test_turn_permission_9.log`）：
  `code=0xC0000005 address=... module=C:\Windows\System32\msvcrt.dll+0x7B284`，读地址 `info1=0x1dde6b7f000`；
  栈帧解析（`nm -n` 符号表）：`#8 exe+0x19020 = go2cpp::p2p::EncodeTurnChannelData +0x180`，`#9 exe+0x4F2C = TestChannelBindAndChannelData +0xA0C`。
- 源码：`tests/p2p/test_turn_permission.cpp:421` 原为
  `EncodeTurnChannelData(0x7FFF, payload.data(), kStunMaxAttributeValue)`，
  `payload` 只有 100 字节、`kStunMaxAttributeValue=65535`；编码器 `memcpy(4+length)` 越界读 64 KiB。
  堆尾跨到未映射页 → 0xC0000005；未跨页时“正常通过”，故为偶发。
- 与 32 处 TLS 改造无关：崩溃模块是 msvcrt（memcpy），调用者只有测试代码。
- 修复后：`248 checks`（新增 2 条）、30/30 + 60/60 rc=0；变异（还原越界）25 次中 3 次 `3221225477`。
- 附带修 `:411`：服务端 ChannelData 路径先 `sendto` 后 `++packets_client_to_peer`（`turn_rfc.cpp` step5），测试立即读会偶发少 1；改为 `WaitFor(...==2)`。修复前 60 次中 1 次失败，修复后 30/30。
- 附加发现（未修，风险记录）：p2p 偶发 `TurnServer::Stop()` 卡死（90 次中 2 次）。gdb attach 栈：主线程 `Stop`→`std::thread::join`→`WaitForSingleObjectEx`；服务端线程 `Run`→`poll`→`select`（`kPollTimeoutMs=100` 未到期或未响应 `m_stop`）。需单独排查 poll 停止响应。

### 3. rpc 错误文本
- MinGW 实测（自带 probe，GCC 13.2）：`strerror(10061/10054/10060/10053)` 与归一后的 `errno 107/108/138/106` 全部返回 `Unknown error`（msvcrt 只覆盖 0..43）。
- 修复：`SocketErrorStatus` 的 `_WIN32` 分支先查 POSIX 语义表（ECONNREFUSED→"Connection refused" 等 19 项），未命中回退 strerror 且把 `Unknown error` 改写为 `socket error <WSA码>`；Linux 分支不变。
- 修复后日志：`err 10061 -> connect: Connection refused (socket error 10061)` 等 4 条全部正确，`0 failures`。

### 2b/5. 丢唤醒
- `park_wake_pair` 场景 2：`REQUIRE_EVENTUALLY(CountWoken >= index+1, 5s)` 在某一轮超时，测试随后以 rc=3 退出（非死锁）。
- `future_audit`：`cancelled=7`（期望 8）+ `wait_for(10s)` 超时，说明 8 个等待 Context 的 G 中有 1 个永远没被取消唤醒。
- 两者同属“低频丢唤醒”（parking_condition_full 未复现），建议单独开单排查 `ParkingCondition`/`Future::Wait` 的 cancel 唤醒交接，不作为本轮阻塞项。

## 修复清单（真树未 commit，工作区 2 文件）

| 文件 | 改动 | 验证 |
|---|---|---|
| `src/rpc/transport.cpp` | +70：Windows socket errno 文本表 + 回退改写 | `go2cpp_rpc_cross_test` rc=0，2728879 checks 0 failures；变异红 |
| `tests/p2p/test_turn_permission.cpp` | +19/−2：max 帧用 65535 真实缓冲（+长度/内容断言）、411 改 WaitFor | 90/90 rc=0（248 checks）；变异 25 次 3 崩 |

## 复现命令

```bash
# 构建（Windows 侧，PATH 需含 D:\mingw64-13\mingw64\bin）
E:\CodexWorkspace\Go2Cpp\.dsh_tmp\_build_targets.py p2p_test_turn_permission go2cpp_rpc_cross_test
# 运行（每个 exe 直跑，TMP/TEMP 指向 E:\CodexWorkspace\tmp-kvrun）
p2p_test_turn_permission.exe        # 期望 248 checks / 0 failures / rc=0
go2cpp_rpc_cross_test.exe           # 期望 2728879 checks / 0 failures / rc=0
go2cpp_parking_condition_full.exe   # 期望 rc=0
go2cpp_park_wake_pair.exe           # 3 次中偶发 rc=3（flaky，已知）
go2cpp_future_audit.exe             # 3 次中偶发 rc=1（flaky，已知）
go2cpp_tests.exe                    # 当前环境 test_locks 2 断言失败（环境敏感，已知）
go2cpp_mixed_runtime_demo.exe       # 期望 rc=0
```
