# H22：GMP 内存泄漏修复（2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E:\ 旧副本），分支 `feat/isolated`，基线 `ffc3a980`；二进制 `.build-gmp/user/modules/app/douyin/douyin`；隔离 30197 + `/var/tmp/douyin-h22` + debug 39113；未触碰 30080

## 根因（两个独立泄漏源，H20 的 32GB 是二者叠加）

1. **退役 M 的线程级 Fiber 缓存不析构**：`fiber.cpp` 的 `FiberBin`（每 M 缓存已完成 Fiber）与 `StackCache`（逐栈 8MiB reserve）是「平凡 TLS 指针 + 故意不析构」（为规避 MinGW emutls 析构顺序），M 退休时整份缓存永久留在进程里。H20 的 4049 条 8064KB `PROT_NONE` ≈ 4049 × 8MiB = 32.4GB 即此项。
2. **补充 M 的创建/退休风暴**：`enter_blocking()` 在每次 `BlockingRegion` 进入时立即 `maybe_grow()`，而 `maybe_grow()` 把 `blocking_workers` 计入 `extra_ceiling`；一次 DB 查询、一次 socket 读写都补一台 M，阻塞结束立即退休。60s fresh 实测创建 9177~9192 台 M；每台留下约 40KB per-M 资源（glibc 线程堆/arena 分配），RSS 因此 +400MB。
   - 对照证据：`GO2CPP_NO_GROW=1`（不创建补充 M）时 M 创建 4 台、RSS 仅 +9.8MB/30s、吞吐 1937 vs 1975 rps（差 2%）。

## 改动

- `src/concurrency/fiber_thread_cache.hpp`（新增）+ `fiber.cpp`：新增 `detail::ReleaseThreadLocalFiberCaches()`——先析构 `FiberBin`（缓存 Fiber 析构会把栈归还 TLS 栈缓存），再析构 `StackCache`（逐栈 `munmap`）。
- `src/concurrency/scheduler.cpp`
  - `worker_loop` 退出尾部调用 `ReleaseThreadLocalFiberCaches()`（所有 M 的唯一退出点，含主线程 m0）。
  - 补充 M 退休不再「阻塞归零立即唤醒 + 立即退休」：`wait_for` 谓词只在 stopping/runnable 时醒，退休需空闲观察 `kReplacementSpareTime`（100ms）；连续短阻塞波次复用同一批 M。
  - 保留即时补位（`enter_blocking` 的 `maybe_grow`、`blocking` 计入 `extra_ceiling`）：慢写场景下 12 个 SQLite 等待者不能把 4 个常驻 M 全部钉住，healthz 必须仍有 M（verify_concurrency_safety B 场景）。
- `include/go2cpp/concurrency/scheduler/scheduler.hpp`：每 M 的 `fiber_bin_capacity` 128→32（每槽 8MiB 栈预留，128 槽 ≈ 1GiB VA/M）。

## 前后对比（100 并发 fresh 60s，5s 采样；同一脚本、同一端口、同一 DB 副本）

| 版本 | RSS 增幅 | VmSize 增幅 | M 创建 | 吞吐 |
|---|---|---|---|---|
| `ffc3a980`（H20） | +424MB | +32.4GB | 7938 | 1991 rps |
| 本修复 | +20.9MB | +1082MB | 217 | 1911 rps |

- keepalive 60s：RSS +7.7MB（H20 +6.2MB，同量级）、VmSize +929MB（100 连接 × 8MiB）。
- 结束 tasks=1、fd=21、Threads 14–15 稳定；两档 5xx=0、transport=0。

## 变异（红 / 绿各一次，均在最终二进制上复跑）

- 变异 A（`ReleaseThreadLocalFiberCaches` 改回不析构）：VmSize 增幅 +1082 → **+3037MB**（红）、RSS +82.2MB；还原后 +1082MB（绿）。
- 变异 B（恢复「阻塞归零立即唤醒」）：RSS 增幅 +20.9 → **+407.7MB**（红）、M 创建 4515；还原后 +20.9MB（绿）。
- 说明：RSS 主因是 M churn（B 变异），VmSize 主因是 TLS 缓存（A 变异）；A+B 叠加实测 VmSize +28.2GB、RSS +477.9MB，与 H20 同量级。

## 回归（本 HEAD 实测）

- `python3 scripts/verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`
- `python3 scripts/verify_gmp.py` → `checks=19 failures=0`（C3 `gmp=13 < base=14`）
- `python3 user/modules/app/douyin/scripts/verify_live_concurrency.py` → `checks=28 failures=0`
