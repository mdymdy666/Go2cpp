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
- **A 类 `47039f2`/`0d4d89f`**：fast-cap0 712→272 ns（2.62× 改善，方向与 spin budget 64→0 一致）；但 **fast-cap64 双峰**（各轮 9.24/84.82/113.72/124.45/8.90 ns，median 落异常侧，CV 73.3%；历史 10.44/53.5%）、**relay lease P50 6.0→13.0 ms**（2.17×；0d4d89f 在 Linux 亦把 mutex/cv 换成 FutexMutex/condition_variable_any，为候选根因）——两项**不能判为收敛**，需干净环境 A/B（回退头文件）复测。**→ fast-cap64 已复测（§6）：A/B 等价（剔除后 B/A=0.999），双峰两版随机出现，判定环境干扰，非 cap64 回退；lease P50 仍待复测。**
- 总判定：**无 P0 崩溃回归、无 P2 安全回退**；遗留 1 条既有功能缺陷（P2-12 未完成）、1 条 flaky（rd_net 端口）、1 条性能待确认（lease P50；fast-cap64 双峰已按 §6 复测为环境干扰，非回退）；**config 目录测试 TIMEOUT 已修复**（MSVC 0.448s / 133 checks、perf 3.545s / 26 checks，见 §3.1），无遗留新测试超时。

## 6. fast cap64 A/B 复测（干净环境，2026-11-22 17:0x–17:15）

- **环境**：`ps aux` 无其它 `bench`/`relay`/`go2cpp`/`config_directory` 进程；loadavg 0.16–0.80（<1.5）；`taskset -c 10,11`（SMT 兄弟，nproc=12）。
- **A/B 定义**：A = `0d4d89f^` 的 `fast_channel.hpp`（= `47039f2^`，cap0 预算 64）；B = 测试时 HEAD `b33c66d`（cap0 预算 0；测试结束后 HEAD 被其它子线推进到 `2eccd06`，该提交未改 `fast_channel.hpp`，`git diff b33c66d 2eccd06 -- include/go2cpp/concurrency/fast_channel.hpp` 为空）。两版头文件 diff **仅 3 行**（`kSpinBudget = Cap == 0 ? 64/0 : 2048`），其余源码/库（`.build-p204` 同一组 `.so`）/编译参数（`-O3 -DNDEBUG`）完全相同。
- **测试**：`go2cpp_fast_channel_bench 200000 1`（reps=1，200k 条 × 1P1C），A/B 交替首序、每批 15 轮、共 3 批；每轮独立进程、间隔 0.5 s。

| 批次 | A median / CV / p99 / 慢轮>30ns | B median / CV / p99 / 慢轮>30ns |
|---|---|---|
| 第 1 批 | 10.63 / 21.01% / 16.55 / 0/15 | 11.62 / 104.89% / 102.24 / 5/15 |
| 第 2 批 | 9.53 / 109.57% / 101.72 / 5/15 | 11.81 / 29.58% / 17.93 / 0/15 |
| 第 3 批 | 10.53 / 125.47% / 143.38 / 4/15 | 9.14 / 140.68% / 96.47 / 2/15 |
| **合并 45** | **10.48 / 133.31% / 143.38 / 9/45** | **10.36 / 133.01% / 102.24 / 7/45** |
| **合并剔离群** | **9.57 / 22.89% / 16.55（n=36）** | **9.56 / 27.90% / 17.93（n=38）** |

  离群剔除规则：Tukey 1.5×IQR。**剔除后 B/A = 0.999**（raw 0.989），差异 <0.1%（远小于 10% 阈值）。
- **隔离实验**（只跑 cap64，4 种前置状态 × 各 15 轮，A/B 交替）：慢轮数（>30 ns）A = none 4/15、busy 1/15、warm 3/15、cap0 1/15；B = none 6/15、busy 5/15、warm 0/15、cap0 5/15。**两版都会双峰，与版本无关**，证明慢轮不是 B 特有。
- **对照段**（三轮合并、剔离群）：`fast-cap0` A 654.82 → B 149.05 ns（**B/A=0.228，4.4× 改善**，方向与预算 64→0 一致）；`fast-cap1024` A 15.76 / B 15.75（B/A=0.999，无变化）。A/B 差异确实只落在 cap0 分支。
- **判定**：**双峰不是 `47039f2` 的 cap64 回退**。cap64 预算两版同为 2048（源码等价），慢轮约 90–143 ns 在两版随机出现（A 9/45、B 7/45），且同轮内 spsc/fiber 段正常——符合「环境/系统级周期性干扰（SMT 兄弟核被短暂抢占→FastChannel 等待方进 futex）」而非代码回退。原报告「B CV 73.3%」是单批 5 轮样本落入随机慢轮窗口的假象。
- **修复**：**不需要**改 `include/go2cpp/concurrency/fast_channel.hpp`。现有 `Cap == 0 ? 0 : 2048` 已满足「cap0 用预算 0、cap>0 用原预算 2048」；cap0 的 4.4× 收益保留。要压低该测量噪声应在 bench 协议侧（每段前预热/独立进程/多批次取中位）处理，不在本次可改文件范围。
- **复现命令**：`taskset -c 10,11 <benchA|benchB> 200000 1`，A/B 交替 15 轮取中位；A 头文件用 `git show '0d4d89f^:include/go2cpp/concurrency/fast_channel.hpp'` 替换后与 B 同参数编译。
