# bento Windows ctest 实测（A 阶段 D9，2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `428d262`；构建目录 `E:\CodexWorkspace\Go2Cpp\.build-win-bento`（E: 快照）。
> 工具链：MinGW-w64 g++ 13.2（`D:/mingw64-13`）、CMake 4.1.0 + Ninja、Release、`GO2CPP_WITH_BENTO=ON`。

## 1. 构建
- `ninja -j8` 构建 46 个 `bento_test_*` + `bento_bench_weaknet`（共 **47 个测试 exe**）+ 依赖库：
  **47/47 成功、0 error**（2026-11-28 C48 修复后复测）。
- 修复前（`37ec047`）：`bento_test_udp_batch` 失败——`tests/bento/test_udp_batch.cpp:31-156` 的
  5 个测试函数在 `_WIN32` 下未被 `main()` 引用 → `-Werror=unused-function`；`main():172` 直接
  SKIP=77，但函数未包 `#if !defined(_WIN32)`。定性：**Windows 构建缺陷**（测试条件编译不完整），非环境问题。
- ✅ **已修（C48，`test_udp_batch.cpp:26-173`）**：`MakePacket` + 5 个测试函数整体包进
  `#if !defined(_WIN32)`（与其在 `main()` 中的调用分支一致；辅助函数一并包入，否则 Windows 下仍 unused）；
  `main()` 的 `_WIN32 → return 77` SKIP 语义不变。
  **证据**：MinGW 重编 **0 error（47/47 exe）**；变异（守卫改 `#if 1`）→ 5 条
  `-Werror=unused-function` 红 → 还原绿；Linux `.build-bentofix` `bento_test_udp_batch`
  **50 checks / 0 failures**、`ctest -R bento_udp_batch` **1/1**。

## 2. ctest 结果
命令：`ctest -R '^bento_' --output-on-failure`（cwd=`E:\...\.build-win-bento`），修复后总耗时 **53.53 s**（C49 复测）。

- 测试总数 **47**：**45 passed / 0 failed / 2 skipped**（100% tests passed，2026-11-28 C49 复测；C48 首测 44/1/2、61.75 s）。
- skipped（2）：
  1. `bento_pmtud` — 设计内 SKIP（Windows 无 PMTUD / 相关 setsockopt）；
  2. `bento_udp_batch` — 设计内 SKIP（`main()` 返回 77；C48 修复后由「Not Run」恢复为正常 SKIP）。
- failed（0）：✅ **已修（C49）**。原 `bento_bench_weaknet` — **Failed 28.53 s**，`1/49 checks failed`：
  `[FAIL] bulk open: ENOTSUP: platform ability 'udp_batch' unsupported: UdpBatchSocket::Open 需要 Linux recvmmsg/sendmmsg 与 SO_REUSEPORT`。
  定性：**环境性/能力位未对齐**——bench 的 bulk 子项调用 Win 明确不支持的 `UdpBatchSocket`；
  其余 9 个 weaknet 场景 90,000/90,000 帧全部送达（loss 0–20%），核心链路正常。与 C48 修复无关。
  **修复（2026-11-28，`tests/bento/bench_weaknet.cpp:41-58`）**：新增 `UdpBatchAvailable()`
  （`#if defined(__linux__)` 平台能力位），`main()` 在调用前检测；不可用则打印
  `[SKIP] bulk: UdpBatchSocket unsupported on this platform (bulk needs Linux recvmmsg/sendmmsg + SO_REUSEPORT)`
  并跳过该子项（不计 check/failure，weak matrix 照常跑）。
  **证据**：MinGW `ctest -R weaknet` **1/1 Passed（26.23 s）**；`--weak-frames=500` 下 49 checks / 0 failures
  且输出 `[SKIP] bulk: ...`；变异（能力位 `return false`→`return true`）→ `[FAIL] bulk open: ENOTSUP` +
  `1/49 checks failed`、ctest Failed（24.92 s）→ 还原 `1/1 Passed`（27.31 s）；
  Windows 全量 `ctest -R '^bento_'` **47/47（45 passed / 0 failed / 2 skipped，53.53 s）**；
  Linux `.build-wnfix` **51 checks / 0 failures**（bulk 1e7 帧 10,000,000/10,000,000、274,093 fps、tx 625,000 批）。

## 3. 结论
- 构建侧 **47/47 exe 全部生成（0 error）**，`bento_udp_batch` 由构建失败转为设计内 SKIP。
- ctest 侧 **45/45 可执行测试 passed（100% of runnable）**；weaknet bench bulk 子项已按平台能力位
  显式 SKIP（C49），不再产生假失败。
- 与 `.build-win-verify`（269 = 266 passed + 2 failed + 1 skipped）合并口径：bento 从「Windows 0 用例」
  变为「45 passed / 47 注册」（2 skipped：pmtud 设计内、udp_batch 设计内）。
- 剩余建议：无（`bench_weaknet.cpp` bulk 子项的平台能力位检测已落地，见 C49）。

## 4. 复现
```
cd E:\CodexWorkspace\Go2Cpp\.build-win-bento
ninja -j8 bento_test_*.exe bento_bench_weaknet.exe   # 47/47 成功（C48 修复后）
ctest -R "^bento_" --output-on-failure                # 45 passed, 0 failed, 2 skipped
bento_bench_weaknet.exe --weak-frames=500            # [SKIP] bulk: ... / [PASS] bench_weaknet (49 checks)
```
