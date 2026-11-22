# 阶段 3 收尾回归验证（2026-11-22）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`。
> 快照起点 `a01a442`（15:28:52）已含 P0 `6bbe25c`、安全 `21987e2`、A 类 `47039f2`/`0d4d89f`；全量回归 HEAD `6d5cd7f`（16:32）。
> **补充复测 HEAD `b33c66d`（17:03，含 `090e39c` 的 config 测试修复）**：`090e39c` 加 bounded readers + 20s watchdog（WSL 侧 3×0.3s 133 checks、ctest 13/13）；§3.1 的 MSVC config 结果先在 `090e39c`、再在 `b33c66d` 全量构建上复测（config 源码相同，另含 `directory.hpp` 本地修复）。
> 期间另一子线提交 config 目录功能（`345a97d`/`9b56a5e` 等），MSVC 树含其当时未提交代码（多出 2 个 exe），见 §3。

## 1. Linux 全量 ctest（@a01a442，`.build-p204`）

命令：`cmake --build .build-p204 -j 8`（482/482，0 error，warning 未逐条统计）
`ctest --test-dir .build-p204 --output-on-failure`
结果：**367 项 = 362 passed / 2 failed / 3 skipped，总 690.34 s**

- 失败 #28 `go2cpp_tests`（47.55s）：`tests/network/test_io.cpp:1221/1222` 红——`LastBackendCreateError()` 返回空。
  **既有 P2-12 功能缺陷**：`e6cf397` 起「错误信息」赋值给函数返回的临时 `std::string`（从不落槽），
  `7f9bd23` 改成自递归（崩溃），`6bbe25c` 只修自递归、未修槽写入。**非本轮 P0/P2/A 引入，但 P0 修复不完整**。
- 失败 #365 `rd_net_cross_platform`（0.01s）：`tests/rd_net/test_cross_platform.cpp:408` bind 期望 `kAddrInUse`、实得 `kIoError err=2`；
  **单独重跑 2/2 通过（229 checks / 0 failures）→ flaky（端口 :53940 竞争）**。
- skip：`tools-migration`/`tools-cli`/`tools-replay`（#96-98）；P0 正向：`network_cross`（#209）、`io_backend_demo/basic/full`（#153-155）全 Passed。

## 2. Linux 4 基准（新口径：taskset 绑核 + 5 进程轮 + 1 预热）

```
cd /UserData/CodexWorkSpace/Go2cpp
RELAY_BIN=.build-p204/go2cpp_relay_bench FAST_BIN=.build-p204/go2cpp_fast_channel_bench \
CPU=10 CPU_PAIR=10,11 ROUNDS=5 tests/bench/run_bench_suite.sh
```
（json 用 `.build-p204` HEAD 库 + simdjson-prefix 重编；math 重编；relay/fast 用 `.build-p204` HEAD 二进制；结果 `/tmp/bench-regr-b`）

| bench | 指标 | median | CV% | 历史(0114633Z) median / CV% |
|---|---|---:|---:|---|
| json | go2cpp ns/op | 12894.58 | 12.71 | 9861.41 / 1.32 |
| json | simdjson ns/op | 6382.18 | 12.80 | 5124.59 / 1.61 |
| json | ratio ours/ref | 2.0204 | — | 1.9243 / — |
| math | sqrt ns/op | 2.5231 | 1.80 | 2.4271 / 3.50 |
| math | exp ns/op | 4.4176 | 5.35 | 3.9137 / 2.54 |
| math | log ns/op | 3.9049 | 7.35 | 3.4735 / 1.59 |
| relay | lease renew ns/op | 24.7 | 2.58 | 22.7 / 2.06 |
| relay | lease lateness P50 ms | 13.0 | 6.11 | 6.0 / 8.75 |
| relay | hub R+L+U ns/iter | 85.6 | 10.91 | 84.8 / 0.79 |
| fast | cap0 ns/msg | 271.84 | 8.42 | 712.26 / 8.42 |
| fast | cap64 ns/msg | 84.82 | 73.30 | 10.44 / 53.51 |
| fast | cap1024 ns/msg | 17.28 | 12.73 | 16.76 / 21.08 |
| fast | fiber-cap0 ns/msg | 174.64 | 13.99 | 151.89 / 2.45 |
| fast | try-1T ns/msg | 4.98 | 4.92 | 4.57 / 4.92 |

- 该轮 `rounds.tsv` 全部 valid=1（loadavg 1.2–1.55）。json 单独复跑：11939.74/6069.53 ns、ratio 1.9672，但 r4/r5 loadavg 3.24/5.32 > 门限 2.40 → **valid=0**。
- **环境干扰（必须记录）**：全程有另一 agent 的 `.build-cfgA/go2cpp_config_directory_test` 以 572% CPU 长跑（PID 70379，30+ 分钟，loadavg 峰值 5.5+），抬高 CV；绝对 ns 只作参考，比对历史以量级/ratio 为主。

## 3. MSVC 复测（`E:\CodexWorkspace\Go2Cpp-sync\build-msvc`）

```
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\t4_msvc_sync_build.py   # rsync + build
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\t4_msvc_run.py          # 逐 exe
```
- 构建：**rc=0**（脚本匹配 17 行均为 `warning C4661`/路径含 `go2cpp_error`，**无 error Cxxxx/LNKxxxx**）。
- 运行：**268 pass / 1 skip / 4 fail / 273**；历史（10:53）**266 / 1 / 4 / 271** → 通过 +2，失败数持平。
- 新增 2 个 exe = `go2cpp_config_directory_test`/`_perf`（另一子线 `345a97d` 功能，非本轮改动）。
- 失败清单（逐条定性）：
  1. `tunnel-client` rc=1 / `tunnel-server` TIMEOUT —— 单跑必失败，需 `tests/tunnel/run_pair.py` 配对 → **既有跑法问题**；
  2. `go2cpp_p2p_demo` rc=2 —— 缺 `--role`，带参数即 0 → **既有跑法问题**；
  3. `go2cpp_config_directory_test` TIMEOUT（150s）—— 旧结构 readers 只等 writer `stop`，writer 卡住时 8 线程无界自旋（旧二进制 30+ min / 800% CPU），叠加 WSL 侧同测试长跑；**已在 `090e39c` 修复（bounded readers + 20s watchdog），MSVC 复测见 §3.1**。
- 历史 4 fail 中的 `go2cpp_sync_cancel_stress` 本次 **PASS**（150s 脚本门限内跑完）；CFG：**158 个 `.vcxproj` 含 `/guard:cf`**（`21987e2`）→ 生效。

### 3.1 config_directory 专项复测（@`090e39c` 首测；@`b33c66d` 全量复测）

```
cmake --build E:\CodexWorkspace\Go2Cpp-sync\build-msvc --config Release \
  --target go2cpp_config_directory_test go2cpp_config_directory_perf -j 8
E:\CodexWorkspace\Go2Cpp-sync\build-msvc\Release\go2cpp_config_directory_test.exe
E:\CodexWorkspace\Go2Cpp-sync\build-msvc\Release\go2cpp_config_directory_perf.exe
```
- 构建：**0 error**（首轮增量 4.3s）；`b33c66d` 快照再全量重建
  `cmake --build build-msvc --config Release -j 8` → **rc=0，无 error C/LNK**。
- `go2cpp_config_directory_test`：**rc=0，0.448s（`090e39c`）/ 0.469s（`b33c66d`），checks=133 / failures=0**
  （`atomic: readers=8 target_reads=800000 reads=824799 torn=0 invalid=0`）；前一轮为 TIMEOUT（150s）→ 已消除。
- `go2cpp_config_directory_perf`：**rc=0，3.545s（`090e39c`）/ 3.593s（`b33c66d`），checks=26 / failures=0**；
  `single ratio=0.997 / 0.996`、`8threads ratio=0.977 / 1.005`（limit 1.10，两次均通过）。
- **MSVC 修复项（`include/go2cpp/config/directory.hpp`）**：`/O2 /Ob2` 下 MSVC 仍不内联读热路径
  （obj 反汇编有 19 处真实 `call FlatTable::Find/Hash`），单线程 `Get` 44.0ns vs GCC 15.7ns（ratio 2.55，
  超 1.10 预算，`failures=2`）；加 `GO2CPP_CONFIG_HOT_INLINE`（MSVC `__forceinline` / GCC `always_inline`）
  覆盖 `FlatTable::Find`/`FlatTable::Hash`/`DirectoryTree::Find`/`DirectoryConfig::Get` 后 16.92ns（ratio 0.997）。
- **Linux/GCC 对照**（`.build-p204` 增量 3.7s 编译）：test 0.28s / 133 checks / 0 failures；
  perf ratio 0.889（single 16.62→14.77ns）、26 checks / 0 failures → **跨编译器无回归**。
- 总体：本轮只定向复测 config 2 个 exe，未全量重跑 273 个；按前轮 268 pass 计，config test 由 TIMEOUT
  转 PASS → 推定 **269 pass / 1 skip / 3 fail**（3 条均为既有跑法问题，见上）。

## 4. MinGW 复测：**未做（如实）**

理由：窗口内另一子线正在改 config 目录（源码不稳定，rsync 快照会混入未提交代码）；并发进程占 5.7 核使测试易假失败；MSVC 全量已占满窗口。**不虚报 250/255 通过**。

## 5. 与历史对比 / 结论

- **P0 `6bbe25c`**：自递归/崩溃已消除（`network_cross`、io_backend 3 项、MSVC 无相关崩溃）；但 **P2-12 错误写入仍失效（`test_io.cpp:1221/1222` 红）**，属「修复不完整」而非新回归。
- **安全 P2 `21987e2`**：Linux `build.ninja` 52 处 `-fstack-protector-strong`（18 个解析 TU，source 级属性），`GO2CPP_HARDENING_*` 全 ON；MSVC 158 vcxproj `/guard:cf`；CET 仅 MinGW 目标（Linux 0 处，符合设计）。
- **A 类 `47039f2`/`0d4d89f`**：fast-cap0 712→272 ns（2.62× 改善，方向与 spin budget 64→0 一致）；但 **fast-cap64 双峰**（各轮 9.24/84.82/113.72/124.45/8.90 ns，median 落异常侧，CV 73.3%；历史 10.44/53.5%）、**relay lease P50 6.0→13.0 ms**（2.17×；0d4d89f 在 Linux 亦把 mutex/cv 换成 FutexMutex/condition_variable_any，为候选根因）——两项**不能判为收敛**，需干净环境 A/B（回退头文件）复测。
- 总判定：**无 P0 崩溃回归、无 P2 安全回退**；遗留 1 条既有功能缺陷（P2-12 未完成）、1 条 flaky（rd_net 端口）、2 条性能待确认（fast-cap64 双峰、lease P50）；**config 目录测试 TIMEOUT 已修复**（MSVC 0.448s / 133 checks、perf 3.545s / 26 checks，见 §3.1），无遗留新测试超时。
