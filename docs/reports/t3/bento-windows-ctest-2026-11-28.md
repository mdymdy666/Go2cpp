# bento Windows ctest 实测（A 阶段 D9，2026-11-28）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `37ec047`；构建目录 `E:\CodexWorkspace\Go2Cpp\.build-win-bento`（E: 快照）。
> 工具链：MinGW-w64 g++ 13.2（`D:/mingw64-13`）、CMake 4.1.0 + Ninja、Release、`GO2CPP_WITH_BENTO=ON`。

## 1. 构建
- `ninja -j8` 构建 47 个 bento 测试 exe + 依赖库：**46 成功、1 失败**。
- 失败 `bento_test_udp_batch`：`tests/bento/test_udp_batch.cpp:31-156` 的 5 个测试函数在 `_WIN32`
  下未被 `main()` 引用 → `-Werror=unused-function`；`main():172` 直接 SKIP=77，但函数未包
  `#if !defined(_WIN32)`。定性：**Windows 构建缺陷**（测试条件编译不完整），非环境问题。

## 2. ctest 结果
命令：`ctest -R '^bento_' --output-on-failure`（cwd=`E:\...\.build-win-bento`），总耗时 **67.91 s**。

- 测试总数 **47**：**45 passed / 2 failed / 1 skipped**（96% tests passed）。
- skipped（1）：`bento_pmtud` — 设计内 SKIP（Windows 无 PMTUD / 相关 setsockopt）。
- failed（2）：
  1. `bento_udp_batch` — **Not Run 0.00 s**：exe 未生成（见 §1 构建缺陷），非运行期失败；
  2. `bento_bench_weaknet` — **Failed 22.49 s**，`1/49 checks failed`：
     `[FAIL] bulk open: ENOTSUP: platform ability 'udp_batch' unsupported: UdpBatchSocket::Open 需要 Linux recvmmsg/sendmmsg 与 SO_REUSEPORT`。
     定性：**环境性/能力位未对齐**——bench 的 bulk 子项调用 Win 明确不支持的 `UdpBatchSocket`；
     其余 9 个 weaknet 场景 90,000/90,000 帧全部送达（loss 0–20%），核心链路正常。

## 3. 结论
- bento 在 MinGW 下 **45/46 可执行测试 passed（97.8% of runnable）**；2 个失败均可定性，
  不涉及核心协议：1 个测试构建缺陷（udp_batch 条件编译）、1 个平台能力位未对齐（weaknet bench bulk 子项）。
- 与 `.build-win-verify`（269 = 266 passed + 2 failed + 1 skipped）合并口径：bento 从「Windows 0 用例」
  变为「45 passed / 47 注册」。
- 修复建议（不在本任务范围、未改代码）：① `test_udp_batch.cpp` 用 `#if !defined(_WIN32)` 包住测试函数；
  ② `bench_weaknet.cpp` 在 `_WIN32` 下跳过 bulk 子项或把 `PlatformAbilityError` 计为 SKIP。

## 4. 复现
```
cd E:\CodexWorkspace\Go2Cpp\.build-win-bento
ninja -j8 bento_test_*.exe bento_bench_weaknet.exe   # 46/47 成功（udp_batch 预期失败）
ctest -R "^bento_" --output-on-failure                # 45 passed, 2 failed, 1 skipped
```
