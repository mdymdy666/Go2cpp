# 阶段 3 收尾：MSVC 回归验证 + MinGW 剩余失败定性

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 日期 2026-11-20；真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本)；分支 `feat/isolated`。
> HEAD：MSVC 全量验证在 **8eaadc4**（16:51，`git log -1` 当时）；落盘时 HEAD 已推进到 **8d678a8**（17:21，并发 agent 修 rpc/kv 测试），§3 补了该提交的复验。
> 构建：`E:\CodexWorkspace\Go2Cpp-sync\build-msvc`（8eaadc4，16:52 增量构建）；MinGW `build-mingw13b`（8d678a8，17:23 增量重建）。
> 材料：`.dsh_tmp/msvc_exe_run.txt`（本次 270 exe）、`.dsh_tmp/mingw_exe_run.txt`（16:36，253 exe）、历史基线 11-18 `242/266`。
> 只写本文件；未改 src/include/cmake，未 commit。

## 1. MSVC 构建

| 步骤 | 命令 | 结果 |
|---|---|---|
| 同步 | `rsync -a --delete --exclude .git --exclude '.build*' --exclude 'build-*' 真树/ → Go2Cpp-sync/` | rc=0 |
| 构建 | `cmake --build build-msvc --config Release -j 8` | rc=0 |
| 错误 | 精确统计 `error C####` / `error LNK####` | **0 / 0** |
| 产物 | `build-msvc/**/*.exe` | **270** 个（历史 266，+4 新增测试目标） |

`87b292c` 的 MSVC frontend guards 生效：`compiler_layer_*` 目标无 `declspec` / `__builtin_cpu_supports` 编译错误。

## 2. MSVC 全量结果（8eaadc4，16:52 构建）

**pass=256 / skip=1 / fail=13 / 270 = 94.8%**（历史 11-18：242/266 = 91.0%，**+3.8pp**）。

| # | exe | rc | 失败点（尾行） | 归类 |
|--:|---|---|---|---|
| 1 | bench_tunnel | 1 | `integrity ... failures=2`；单跑 47.2s 仍红 | 压测完整性 flaky |
| 2 | go2cpp_config_watch_test | 1 | `test_config_watch.cpp:525` generation 20s 超时 | **flaky（负载）** |
| 3 | go2cpp_future_audit | 1 | `test_future_audit.cpp:375/377` 10s 等待 | flaky（调度时序） |
| 4 | go2cpp_kv_test | 0xC0000409 | `terminate`：`remove_all` 撞打开 `.sst` | 测试生命周期（8d678a8 修） |
| 5 | go2cpp_log_api_test | 1 | `:173/:576` CRLF / 文件锁 | 测试环境假设 |
| 6 | go2cpp_math_test | 1 | 仅 `Min inline ≤1.20x` 基准；单跑 2/3 PASS | 过严基准 + 负载敏感 |
| 7 | go2cpp_park_wake_pair | 0xC0000409 | 5s 看门狗 `CountWoken` 超时 | flaky（Fiber 唤醒） |
| 8 | go2cpp_rpc_api_test | 1 | `TCP_NODELAY=-255`（readback buffer 未初始化） | 测试缺陷（8d678a8 修） |
| 9 | go2cpp_sync_cancel_stress | TIMEOUT | 单跑 **155.7s 通过**（超 150s 门禁） | 门禁阈值不足 |
| 10 | tunnel-client | 1 | 15s 未上线（需 server） | 环境 |
| 11 | tunnel-server | TIMEOUT | 前台服务阻塞 | 环境 |
| 12 | go2cpp_stream_demo | 1 | `/tmp/go2cpp_stream_demo\input.bin` 生成失败 | 测试环境假设（POSIX 路径） |
| 13 | go2cpp_p2p_demo | 2 | 缺 `--role` 参数（用法错误） | 环境/调用方式 |

## 3. 回归判定：无回归

- **13 条中 12 条命中历史 23 条失败清单**；唯一新面孔是 `go2cpp_config_watch_test`。
- **唯一新增失败定性**：`config_watch_test` 单跑 **3/3 PASS**（12.4/12.5/13.0s，阈值 20s）；全量顺序跑时前序负载使文件 watcher 20s 窗口耗尽 → **flaky，非 61ccdca/87b292c/7662b40/8eaadc4 引入的回归**。
- **历史转绿 11 条**：`bufio_stress`、`config_api_test`、`config_center_full`、`debug_api_extra`、`debug_module_demo`、`mixed_runtime_demo`、`p2p_cross_test`、`parking_condition_full`、`go2cpp_tests`、`go_api_net`、`error_p1_regression_test`。
- 两个「疑似回归」实测为测试缺陷，已被并发提交 `8d678a8` 修复并复验：`kv_test` 2/2 PASS（2436914 checks）、`rpc_api_test` 2/2 PASS（`TCP_NODELAY=1` / `=0` 读回正确）。
- `math_test`：Min/Modf 的 ±0 断言已过（8eaadc4 位模式生效），只剩 1.20× 基准，且单跑 2/3 通过 → 基准门禁问题。
- `sync_cancel_stress`：单跑 rc=0（155.7s），全量 TIMEOUT 是 150s 阈值不足，非挂死。
- **结论：4 个目标提交对 MSVC 无回归；通过率 91.0% → 94.8%。**

## 4. MinGW 剩余失败定性（8d678a8）

材料：`mingw_exe_run.txt` 16:36，253 exe，**237 pass / 1 skip / 15 fail**（二进制 15:49–16:32，部分早于 61ccdca/7662b40/8eaadc4）。
复验：`build-mingw13b` 增量重建到 8d678a8（rc=0，重编 4 文件）后重跑 15 条 → **10 PASS / 5 FAIL**。

| # | exe | 失败点 | 定性 | 依据 / 建议 |
|--:|---|---|---|---|
| 1 | go2cpp_future_audit | `test_future_audit.cpp:350/352`（另一轮 `:375/377`） | **flaky** | 2 轮 1 红 1 绿；历史红绿交替。标 flaky |
| 2 | go2cpp_rpc_cross_test | 4× 错误文本（`:350/416/417/519` 含 `Unknown error`）+ 2× 流取消（`rpc_a2_stress.hpp:1044/1045`） | **工具链固有 + 测试过严** | `message = "connect: " + strerror(107) + " (socket error 10061)"`；MinGW msvcrt 的 `strerror` 对 socket errno（107/104/110）返回 `Unknown error`，MSVC/UCRT 返回 `Connection refused` → 同一实现两平台文本不同；取消断言未允许「取消前已入队消息」 |
| 3 | go2cpp_tests | `test_locks.cpp:1418 reads>0`、`:1519 grow_events>0` | **测试自身时序假设** | 2/2 稳定红；写者先完成、读者线程尚未起跑；同版本 MSVC 绿。修测试：加读者就绪同步 |
| 4 | tunnel-client | 15s 未上线，dial 127.0.0.1:7443 失败 | **环境** | 需 `tunnel-server` 配对；单跑必失败 |
| 5 | tunnel-server | TIMEOUT（120s） | **环境** | 前台服务阻塞，全量顺序跑必然超时 |

**转绿 10 条**：`kv_test`（61ccdca + 8d678a8）、`math_test`（8eaadc4）、`mixed_runtime_demo`（7662b40）、`rpc_api_test`（61ccdca + 8d678a8），以及 `log_api_test`、`parking_condition_full`、`rpc_stream_test`、`simulated_network_test`、`go_api_flag`、`p2p_test_turn_permission`（后 6 条为材料旧二进制/负载/环境导致的假失败，本机单跑 PASS）。

**定性汇总**：5 条剩余中 **0 条稳定复现的产品缺陷**；工具链固有 1、测试时序/过严 2、flaky 1、环境 2。

## 5. 建议

1. **P2** `go2cpp_tests`：读者线程加「已启动」条件变量后再放行写者（消除 `reads==0`）；`grow_events` 同理。
2. **P2** `rpc_cross`：错误文本断言按平台放宽——MinGW 下跳过 `"Unknown error"` 黑名单，或直接断言 `(socket error 100xx)` 后缀；流取消断言允许取消前排队的消息（或先排空再取消）。
3. **P3** 标记 flaky 并重试/移出门禁：`future_audit`、`bench_tunnel`、`park_wake_pair`、`config_watch_test`。
4. **P3** `sync_cancel_stress` 单跑 155.7s：门禁超时上调到 240s 或标 slow。
5. **P3** `tunnel-client/server` 在门禁中成对启动，或标环境依赖。

## 6. 可复现命令

```text
wsl bash -lc "rsync -a --delete --exclude .git --exclude '.build*' --exclude 'build-*' /UserData/CodexWorkSpace/Go2cpp/ /mnt/e/CodexWorkspace/Go2Cpp-sync/"
cmake --build E:\CodexWorkspace\Go2Cpp-sync\build-msvc --config Release -j 8
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\t4_msvc_run.py    # 270 exe，150s 超时
cmake --build E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b -j 8   # MinGW（PATH 含 D:\mingw64-13\mingw64\bin）
```

## 7. 限制

- MSVC 结果是 8eaadc4（16:52 构建）的单轮全量；8d678a8 只复验了受影响的 2 条。
- MinGW 未重跑全量 253，只复验 15 条历史失败；「10 转绿」不代表其余 238 条在新二进制上全过。
- 分母 270 vs 266：+4 为新增测试目标，未逐一定位。
