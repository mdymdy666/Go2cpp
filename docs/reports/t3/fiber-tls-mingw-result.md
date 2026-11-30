# fiber TLS 方案 C — MinGW 侧实测结果（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `115bdb1b`（`git log -1` 复核，含方案 C 提交）；工作树 41 项他人改动未提交、未触碰。
- 环境：Windows 11 26200 / MinGW g++ 13.2（`D:\mingw64-13`）Release；同步树 `E:\CodexWorkspace\Go2Cpp-sync`，构建目录 `build-mingw13b`。
- 口径：`run_win_bench.py --rounds 5 --benches fast`；fast_channel 绑 SMT 对 [30,31]，每轮 200000 msg、reps=1，CPU 利用率门禁 25%，取 median/CV。

## 构建（单 target 增量）

`cmake --build build-mingw13b --target go2cpp_fast_channel_test go2cpp_fast_channel_bench go2cpp_relay_bench -j 4` → rc=0，27.3s，0 error（fiber.cpp / scheduler.cpp 均重编；警告 2 条为既有 MinGW 固定栈提示）。

## 结果（fiber-fast，ns/msg，n=5 median）

| 指标 | 方案 C 前（HEAD~1 同窗口） | 方案 C 后（HEAD） | 变化 | MSVC 同窗口（前/后） | 比值 前→后 |
|---|---|---|---|---|---|
| fiber-fast-cap0 | **712.54**（CV 1.89%） | **787.77**（CV 0.93%；复测 798.96，CV 4.81%） | **+10.6%~+12.1%** | 228.73 / 227.03 | **3.12× → 3.47×（复测 3.53×）** |
| fiber-fast-cap64 | 28.35（CV 1.84%） | 30.71（CV 2.41%） | +8.3% | 13.04 / 13.15 | 2.17× → 2.34× |

- 历史基线复现：11-22 记录 695.31 / 223.36 = 3.11×；本次 A/B「C 前」712.54 / 228.73 = 3.12×，窗口漂移 +2.8%（非 fiber cap0：209.3 vs 203.5）。

## 判定

- **未达预期 1.3–1.5×：cap0 从 3.12× 升到 3.47–3.53×（+10.6%~+12.1%），方案 C 在 MinGW 上不成立，是净回归。**
- 原因（硬证据）：MinGW 的 emutls 变量模块私有，Windows 分支只能退回导出函数 `ThreadContext()`；该函数每次调用仍是 1 次 `__emutls_get_address`（`__emutls_v._ZZN6go2cpp11concurrency6detail13ThreadContextEvE3ctx`）+ 函数局部静态 guard 检查 + 普通 call。fiber/scheduler 只有 20 处显式 `tls` 局部，其余访问点仍是宏 `ThreadContext().field` 逐字段调用，比原来的直接 emutls 更贵；原版 GCC 同一函数内对同一 `thread_local` 的多次访问会 CSE 成一次查找，「60 次 × 8ns = 480ns」归因高估。
- 佐证：`fiber.cpp.obj` / `scheduler.cpp.obj` 的 emutls 调用点已降为 0（方案 C 确实生效），但 exe 仍有 128 个 emutls 调用点（`FastChannel::ParkAsSender/ParkAsReceiver` 各 3 个），cap0 热路径未清零。
- **需要方案 B**（per-worker 缓存 / 显式上下文，零 TLS）；Linux 侧无 emutls，方案 C 的导出 `__thread` 指针形态不受影响（Linux 已持平）。

## 功能回归（MinGW 侧，均 rc=0）

`go2cpp_fast_channel_test`、`go2cpp_fiber_select_test`（failures=0）、`go2cpp_park_wake_pair`（failures=0，0.747s）、`go2cpp_fiber_cross_platform`（PASS）、`go2cpp_relay_bench` 冒烟（hub 897.8 ns/iter、lease renew 21.0 ns/次）。

## 复跑

`cmake --build E:/CodexWorkspace/Go2Cpp-sync/build-mingw13b --target go2cpp_fast_channel_bench -j 4 && python tests/bench/run_win_bench.py --rounds 5 --benches fast --out <dir>`；A/B 用 `git show HEAD~1:src/concurrency/{fiber,scheduler}.cpp` 覆盖 sync 源码后增量重编。
