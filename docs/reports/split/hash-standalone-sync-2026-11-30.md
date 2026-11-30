# hash-standalone 同步报告：主仓 hash 九阶段改动

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 主仓：`/UserData/CodexWorkSpace/Go2cpp` @ `feat/isolated` / `dfaf577`；hash 来源 `773946c`（hash 目录无后续 commit）
- 目标：`/UserData/CodexWorkSpace/hash-standalone`（非 git，命名空间 `g2chash`）；任务 TODO A2

## 1. 同步内容

- `include/hash/sha256.hpp`：新增 `DigestMany` 声明 + 五段注释（主仓 +28 行），`go2cpp::hash`→`g2chash`。
- `src/hash/sha256.cpp`：`Digest` 主体抽为匿名命名空间 `DigestBytes`；tail 按 `padded`（64/128）清零；
  `DigestMany` 复用主体 + `i+2` 预取（主仓 +47 行）。
- `bench/bench_sha256_blocks.cpp`：主仓 189 行整文件，include/命名空间归一；CMake 加
  `bench_sha256_blocks` 目标（`HASH_BUILD_BENCH=ON`，不依赖 zlib）。
- `tests/test_hash_vectors.cpp`：新增 `CheckSha256DigestMany`（主仓 773946c 未带测试）：994 条批量 vs
  逐条对拍，覆盖长度 0–200（含 55/56 填充边界）、空批、空消息、越界哨兵。
- **修复切割遗留缺陷**：`ShaNiEnabled()` 把主仓 `!GetEnv(...).has_value()` 误译为
  `getenv(...) != nullptr`，SHA-NI 路径从未启用（旧记录 448 MiB/s 即标量值）；改为 `== nullptr`。

## 2. 验证（可复跑）

```bash
cd /UserData/CodexWorkSpace/hash-standalone
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DHASH_BUILD_TESTS=ON -DHASH_BUILD_EXAMPLES=ON -DHASH_BUILD_BENCH=ON
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```

- 构建 0 error / 0 warning；ctest **1/1 passed**（硬件 1.83 s；`GO2CPP_HASH_DISABLE_SHA_NI=1` 标量 4.31 s 同样全绿）。
- 示例 3/3 rc=0。bench（`taskset -c 4`，5 轮中位+CV）：A 865.02 / B 2155.72 / C **2176.21** / D 829.55 MiB/s，
  CV 0.26–1.52%，`digestmany-vs-digest checks=994 mismatches=0`；C 场景 ≥2000 达标
  （主仓同窗口 2282.66，0.953×；修复后首次增量运行 C 2368.44，波动在机器窗口）。

## 3. 变异（红 → 绿）

- `padded = remainder < 56` → `< 48`：ctest **0% passed / 1 failed**；还原后 **1/1 passed**。
- `ShaNiEnabled` 反向逻辑：修复前 `hardware=0`（C 471.61 MiB/s）→ 修复后 `hardware=1`（C 2176.21）。

## 4. 风险 / 回滚 / 下一步

- 风险：`DigestMany` 纯新增，`Digest` 契约不变；`padded` 只清实际字节，语义等价（硬件/标量双路径全量对拍）。
- 回滚：删 `DigestMany` 与 bench 目标；`DigestBytes` 可并回 `Digest`；SHA-NI 开关单行可退（不建议）。
- 下一步：主仓 hash 再有 commit 时按本流程复跑；`HASH_BUILD_BENCH=ON` 纳入可选性能基线。
