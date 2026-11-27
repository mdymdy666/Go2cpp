# bento Windows ctest 实测（A 阶段 D9，2026-11-28）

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
命令：`ctest -R '^bento_' --output-on-failure`（cwd=`E:\...\.build-win-bento`），修复后总耗时 **61.75 s**。

- 测试总数 **47**：**44 passed / 1 failed / 2 skipped**（98% tests passed）。
- skipped（2）：
  1. `bento_pmtud` — 设计内 SKIP（Windows 无 PMTUD / 相关 setsockopt）；
  2. `bento_udp_batch` — 设计内 SKIP（`main()` 返回 77；C48 修复后由「Not Run」恢复为正常 SKIP）。
- failed（1）：`bento_bench_weaknet` — **Failed 28.53 s**，`1/49 checks failed`：
  `[FAIL] bulk open: ENOTSUP: platform ability 'udp_batch' unsupported: UdpBatchSocket::Open 需要 Linux recvmmsg/sendmmsg 与 SO_REUSEPORT`。
  定性：**环境性/能力位未对齐**——bench 的 bulk 子项调用 Win 明确不支持的 `UdpBatchSocket`；
  其余 9 个 weaknet 场景 90,000/90,000 帧全部送达（loss 0–20%），核心链路正常。与 C48 修复无关。

## 3. 结论
- 构建侧 **47/47 exe 全部生成（0 error）**，`bento_udp_batch` 由构建失败转为设计内 SKIP。
- ctest 侧 **44/45 可执行测试 passed（97.8% of runnable）**；唯一 failed 为平台能力位未对齐
  （weaknet bench bulk 子项），不涉及核心协议，也不是 C48 缺陷。
- 与 `.build-win-verify`（269 = 266 passed + 2 failed + 1 skipped）合并口径：bento 从「Windows 0 用例」
  变为「44 passed / 47 注册」。
- 剩余建议（不在本任务范围、未改代码）：`bench_weaknet.cpp` 在 `_WIN32` 下跳过 bulk 子项或把
  `PlatformAbilityError` 计为 SKIP。

## 4. 复现
```
cd E:\CodexWorkspace\Go2Cpp\.build-win-bento
ninja -j8 bento_test_*.exe bento_bench_weaknet.exe   # 47/47 成功（C48 修复后）
ctest -R "^bento_" --output-on-failure                # 44 passed, 1 failed, 2 skipped
```
