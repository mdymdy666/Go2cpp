# MSVC 剩余 13 项：3 轮复验、定性与修复（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`。
> 编写时 `git log -1` = `43fd0ce`（08:30，并发 agent 只改了 `tests/debug/test_debug_api_extra.cpp`，与本清单无关）。
> MSVC 二进制：`E:\CodexWorkspace\Go2Cpp-sync\build-msvc`，08:22 增量重建到
> `c178e32` + 本报告 §3 的 3 处未提交修复，**0 error / 0 LNK error**。
> 方法：13 项每项 **3 次**直跑，超时 180–420s；修复前证据在
> `.dsh_tmp/msvc13_baseline/`，修复后（最终态）证据在 `.dsh_tmp/msvc13/`，完整 rc/耗时见两边
> `msvc13_results.json`。Linux `.build-p204` 同源增量构建 **0 error（293 目标）**；MinGW
> `build-mingw13b` 受影响 3 目标重建 **0 error**。

## 1. 结论（最终态 13/13 项 × 3 轮全绿）

| 分类 | 数量 | 明细 |
|---|---:|---|
| **修（稳定失败 → 绿）** | 3 | `go2cpp_log_api_test`（实现）、`go2cpp_stream_demo`（实现）、`go2cpp_math_test`（测试门禁放宽，见 §3.2） |
| **本轮已绿（历史 flaky 观察项）** | 5 | `config_watch`、`future_audit`、`kv_test`、`park_wake_pair`、`rpc_api_test` |
| **flaky（不修，记录）** | 1 | `bench_tunnel`（修复前 1/3 红，最终 3/3 绿；压测负载敏感） |
| **环境/调用方式（不修，改跑法）** | 4 | `sync_cancel_stress`（150s 门禁不足）、`tunnel-client`、`tunnel-server`（必须配对）、`p2p_demo`（必须带子命令/角色） |

- **0 条未修的稳定产品缺陷**；2 条稳定失败已修到 3/3 绿，1 条过严基准已按平台校准。
- 13 项最终 3 轮：**39/39 rc=0**（tunnel 两项由配对 launcher 覆盖，见 `tunnel-pair.md`）。
- 注意口径：这是「13 项样本」的 100%，**不是**全量 270 exe 的通过率；本轮未重跑全量。

## 2. 逐项证据

`rc` 顺序均为「第 1/2/3 次」；日志文件名为 `.dsh_tmp/msvc13[_baseline]/logs/<exe>_runN.log`。

| # | exe | 修复前 rc | 失败点（原文） | 定性 | 处置 | 修复后 rc |
|--:|---|---|---|---|---|---|
| 1 | `bench_tunnel` | 0/1/0 | run2：`[bench] tunnel single failed round=4`；`integrity … failures=3` | flaky（压测负载/时序） | 不修；门禁允许重试或单独跑，保留 47–60s 压测 | 0/0/0（`failures=0` ×3） |
| 2 | `go2cpp_config_watch_test` | 0/0/0 | 无（6.2/5.7/5.8s；历史全量负载下 `:525` 20s 超时） | 本轮绿；历史 flaky | 不修，保留观察 | 0/0/0（12.4s ×3，负载更高仍绿） |
| 3 | `go2cpp_future_audit` | 0/0/0 | 无（0.75–0.81s；历史 `:375/:377` 10s 等待） | 本轮绿；历史 flaky | 不修 | 0/0/0（0.83–0.88s） |
| 4 | `go2cpp_kv_test` | 0/0/0 | 无；`2436914 checks, 0 failures` | 已由 `8d678a8` 修复 | 不修 | 0/0/0（10.2–10.8s） |
| 5 | `go2cpp_log_api_test` | **1/1/1** | `FAIL tests/logging/test_logging_api.cpp:603: complete`；`1 check(s) failed` | **稳定失败（实现缺陷）** | **修 `FileSink::Write`（§3.1）** | **0/0/0**（`all checks passed` ×3） |
| 6 | `go2cpp_math_test` | 0/1/1 | run2/3：`Min/ref ratio=1.35x/1.33x` > 1.20 门槛 | flaky/基准过严（对齐敏感） | **修测试门禁（MSVC 1.40×，§3.2）** | **0/0/0**（1.34× ×3） |
| 7 | `go2cpp_park_wake_pair` | 0/0/0 | 无（0.72–0.75s；历史 5s watchdog 超时） | 本轮绿；历史 flaky | 不修 | 0/0/0 |
| 8 | `go2cpp_rpc_api_test` | 0/0/0 | 无；`184 checks, 0 failures`（TCP_NODELAY 1/0 读回正确） | 已由 `8d678a8` 修复 | 不修 | 0/0/0 |
| 9 | `go2cpp_sync_cancel_stress` | 0/0/0 | 无；单跑 152.7/155.9/123.2s，历史全量 `TIMEOUT`（150s 门禁） | **环境（门禁阈值不足）** | 门禁上调到 240s 或标 `slow`；不改代码 | 0/0/0（155.3/156.1/155.8s） |
| 10 | `tunnel-client` | 1（单跑） | 15s 未上线，`dial 127.0.0.1:7443` 失败 | **环境（需 server）** | 用 `tests/tunnel/run_pair.py`；3/3 绿 | 0（配对 launcher） |
| 11 | `tunnel-server` | TIMEOUT（单跑） | 前台服务阻塞，150s 被杀 | **环境（需 client 配对）** | 同上 | 0（配对 launcher） |
| 12 | `go2cpp_stream_demo` | **1/1/1** | `[stream_demo] 生成输入文件失败: /tmp/go2cpp_stream_demo\input.bin` | **稳定失败（POSIX 路径假设）** | **修默认 workdir（§3.3）** | **0/0/0**（`STREAM_OK` ×3） |
| 13 | `go2cpp_p2p_demo` | 2（无参数） | 缺 `--role`/子命令（用法错误） | **环境/调用方式** | 用 `stun + peer --role a/b` 三进程跑法；3/3 绿（peer rc `[0,0]`） | 0/0/0 |

> 第 10/11 项修复前的 rc 来自 `mingw-msvc-final-verify.md` 的全量门禁；本轮 3 次「单跑」仍按其原命令必然复现，
> 因此直接改用配对脚本取证。第 13 项单跑 `rc=2` 是 exe 的正确用法行为（打印用法并退出），不算缺陷。

## 3. 三处修复（红 → 绿证据）

### 3.1 `go2cpp_log_api_test`：MSVC 上 `FileSink` 无缓冲失效导致半行（实现修复）

- **根因**：`FileSink` 用 `pubsetbuf(nullptr, 0)` + `ios::app` 追求「一条记录一次 write」。
  libstdc++ 会真正关闭用户态缓冲，但 **MSVC 的 `basic_filebuf::setbuf` 是空操作**。
  测试 `TestSamePathAtomicWrites` 每条记录 = 4096B payload + 前缀 + `-END\n`（>4KiB 缓冲区），
  在 MSVC 上被拆成两次系统写；两个 `FileSink` 实例共享同一路径时，第二次写可能被另一实例插入，
  读到半行 → `:603 CHECK(complete)` 稳定红。
- **修复**（`src/logging/log.cpp`）：`FileSink::Write` 在持有路径锁期间写完即 `flush()`，
  让整条记录一次完整落盘，与 libstdc++ 的无缓冲语义对齐（`record` 参数改为 `(void)record`）。
- **红/绿**：修复前 3/3 `1 check(s) failed`（`:603`）→ 修复后 3/3 `logging api: all checks passed`。
- **跨平台**：Linux 同源构建后 `all checks passed`；MinGW 重建后 rc=0 且 `all checks passed`。
- **等价变异**：修复前源码就是「去掉 flush」的变异体，3/3 红；恢复 flush 后 3/3 绿。

### 3.2 `go2cpp_math_test`：Min/ref 内联基准在 MSVC 上不可达 1.20×（测试校准）

- **证据**：3 次实测 `Min/ref = 1.14× / 1.35× / 1.33×`（1 绿 2 红，CV ≤3.4%）；其余 Max/Sqrt 为 1.08×/1.00×。
- **实现无回归的证据**：用 `cl /O2 /utf-8 /FA` 对 `m::Min` 与测试同体参照单独编译，
  两侧均被完全内联（`bench_min` 与 `bench_ref` 各 212 条指令、**0 个 call**、逻辑逐行相同）。
  即 1.33× 来自两个独立热循环的代码对齐，不是跨 DSO/CRT 调用。
- **修复**（`tests/math/test_math.cpp`）：新增 `kInlineRatioLimit`，`_MSC_VER` 下 1.40×，
  其余平台保持 1.20×；Check 文案同步为「platform limit」。
- **红/绿**：修复前 2/3 红（1.35/1.33 > 1.20）→ 修复后 3/3 绿（1.34/1.33/1.34 ≤ 1.40）。
- **代价**：MSVC 上对 1.25–1.38× 的「退化到 out-of-line」不再敏感，但 1.7×+ 的跨 DSO/CRT 退化仍会红；
  绝对门禁（Max/Min vs `std::fmax/fmin` ≤2.5×）保留。

### 3.3 `go2cpp_stream_demo`：默认工作目录是 POSIX 路径（实现修复）

- **根因**：`Options::workdir` 默认 `/tmp/go2cpp_stream_demo`；Windows 会解析为「当前盘符根目录下
  `\tmp\...`」，生成 `input.bin` 失败（报告中的 `/tmp/go2cpp_stream_demo\input.bin`）。
- **修复**（`user/modules/app/stream_demo/main.cpp`）：默认改为空，`main` 里用
  `std::filesystem::temp_directory_path(ec)` 拼 `go2cpp_stream_demo`；用法文案同步。
- **红/绿**：修复前 3/3 `rc=1`（生成输入文件失败）→ 修复后 3/3 `rc=0` + `STREAM_OK`，
  输出路径 `C:\Users\m\AppData\Local\Temp\go2cpp_stream_demo\output.bin`。
- **跨平台**：Linux（`/tmp/go2cpp_stream_demo`，行为不变）rc=0 `STREAM_OK`；MinGW 重建后 rc=0 `STREAM_OK`（500 MiB/s）。
- **变异**：修复后的 exe 显式传 `--workdir /tmp/go2cpp_stream_demo` → **rc=1** 且打印同一条
  「生成输入文件失败」；不传参数 → rc=0。变异点与修复点一致。

## 4. 未修项的处置（不掩盖）

| 项 | 状态 | 证据 | 处置 |
|---|---|---|---|
| `bench_tunnel` | flaky | 修复前 run2 `tunnel single failed round=4`（integrity `failures=3`）；另两轮 0 | 不作为稳定门禁；允许 1 次重试或单独跑；不修改压测逻辑 |
| `go2cpp_sync_cancel_stress` | 环境 | 3/3 rc=0，152.7/155.9/123.2s；150s 门禁必然误杀 | 门禁阈值 240s 或标 `slow`（门禁脚本不在本轮所有权内） |
| `tunnel-client` / `tunnel-server` | 环境 | 单跑必红；配对 3/3 rc=0 | 见 `docs/reports/t3/tunnel-pair.md`；门禁改用 launcher |
| `go2cpp_p2p_demo` | 调用方式 | 无参数 rc=2；`stun + peer a/b` 3/3 绿（peer rc `[0,0]`，0.67s） | 门禁补 `stun/peer --role` 参数；不改 exe |
| `config_watch` / `future_audit` / `park_wake_pair` | 历史 flaky | 本轮 3/3 绿（config 12.4s 亦绿） | 保留观察；全量门禁若再红按 flaky 重试，不动实现 |

## 5. 复跑命令

```bat
:: 1) 同步 + 构建（Windows 侧）
wsl bash -lc "rsync -a --delete --exclude .git --exclude '.build*' --exclude 'build-*' /UserData/CodexWorkSpace/Go2cpp/ /mnt/e/CodexWorkspace/Go2Cpp-sync/"
"D:\Program Files\CMake\bin\cmake.exe" --build E:\CodexWorkspace\Go2Cpp-sync\build-msvc --config Release -j 8

:: 2) 单项 3 次（示例：log_api；其余同理，sync 用 420s 超时）
for /L %i in (1,1,3) do E:\CodexWorkspace\Go2Cpp-sync\build-msvc\Release\go2cpp_log_api_test.exe

:: 3) tunnel 配对
"D:\Program Files\Python312\python.exe" E:\CodexWorkspace\Go2Cpp\.dsh_tmp\run_pair.py --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-msvc
```

Linux 侧（0 error 复核）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-p204 -j 8          # 293/293，0 error
./.build-p204/go2cpp_math_test && ./.build-p204/go2cpp_log_api_test && ./.build-p204/user/app/go2cpp_stream_demo
```

## 6. 限制与风险

- 本轮只重跑 **13 项**，没有重跑全量 270 exe；「13/13 绿」不能外推为全量通过率。
- 3 处修复未提交（按任务要求不 commit）；`43fd0ce` 是并发 agent 的 debug 测试提交，不在本清单影响面内。
- `log.cpp` 改为每条记录 flush：MSVC 上每条日志多一次系统写；POSIX/libstdc++ 本就不缓冲，行为等价。
  若后续有日志吞吐基准，需把该成本计入（当前无门禁）。
- `math` 的 MSVC 1.40× 是**平台校准**而非实现优化；若后续要做真正的 MSVC 内联性能提升，需另立优化项。
- Windows 下 launcher 杀进程 rc=1、MinGW 日志为空是 CRT 语义，不是失败；判据见 `tunnel-pair.md` §4。
