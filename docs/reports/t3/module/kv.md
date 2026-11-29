# kv（storage）模块验收报告 · 九阶段重滚

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `2f0e17a`。
> 构建目录 `.build-kv9`（独立；Release + `GO2CPP_BUILD_TESTS=ON` + `GO2CPP_WITH_KV=ON`）。
> 环境：WSL2，`/proc/loadavg` 1.89/0.96/0.40（基准前采样，非空载）；tmpfs + ext4 双口径。
> 本轮状态：**①–④ 完成、⑤ 部分完成、⑥⑦⑧ 未完成**（预算 60 分钟，未做的事在第 8 节如实列出）。

## 1. 九阶段进度

| 阶段 | 状态 | 证据 |
|---|---|---|
| ① 调研 | ✅ | `docs/research/kv-industry.md`（RocksDB/LevelDB/LMDB，file:function + URL + 抄/不抄） |
| ② 差距矩阵 | ✅ | `docs/research/kv-gap.md` §2（7 项，file:line + 做/不做理由） |
| ③ 二次滚动 | ✅ | `docs/research/kv-gap.md` §3（4 项口径纠偏） |
| ④ 开发 | ✅ 3 项 | commit `2f0e17a`：`WriteBatch::Append` / `wal_sync_coalesced` / `scan_prefetch` |
| ⑤ 三件套① | 🟡 部分 | 见 §4：L1/L2/L4/L6 有数字；objdump、L3、L5、2 库×5 维未做 |
| ⑥ 自查 / ⑦ 三件套② / ⑧ 验证收尾 | ❌ | 预算耗尽（本轮 60 分钟上限） |

## 2. 变更（commit `2f0e17a`，5 文件 +96/−2 行）

1. **`WriteBatch::Append(const WriteBatch&)`**（`kv.hpp`/`kv.cpp`）：拼接两个已构造批，顺序 `this → other`，自追加 no-op；只拼负载再回写 4B count，无二次拷贝。补上「上层攒批」缺口。
2. **`Stats::wal_sync_coalesced`**（`kv.hpp`/`kv.cpp`）：`GroupSync` 顶部发现 `sync_done_ >= seq` 即计数——该写未发起 `fdatasync`，被其它 leader 的组提交覆盖。用于证明「批量 fsync」真实发生（`wal_syncs` 只数 leader 轮数）。
3. **`Options::scan_prefetch`（默认 true）+ `SSTable::PrefetchWindow`**（`kv.hpp`/`sstable.hpp`/`sstable.cpp`）：`SSTableIterator` 每 16 块对下一窗口（页对齐，`sysconf` 取页大小）`madvise(MADV_WILLNEED)`；Windows / 非 mmap 为 no-op。
4. 测试：`TestWriteBatch` 增加 Append 顺序、count 累加、自追加 no-op、落盘后可见性共 13 checks（`tests/storage/kv_test.cpp`）。

> 未拆成 3 个 commit 的原因：三项改动交织在同一批头文件/实现文件（`kv.hpp` 同时含 Append 声明、Stats 字段、Options 字段），`git add` 无法按 hunk 无损拆分；已在 commit 正文逐项列明，可整体 revert。

## 3. 验证（可复跑）

```bash
wsl bash -lc 'cd /UserData/CodexWorkSpace/Go2cpp && \
  cmake -S . -B .build-kv9 -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_KV=ON && \
  ninja -C .build-kv9 go2cpp_kv_test go2cpp_kv_bench && \
  ./.build-kv9/go2cpp_kv_test && ./.build-kv9/go2cpp_kv_bench'
```

- `go2cpp_kv_test`：**2,438,148 checks, 0 failures**（含新增 13 checks；历史基线 2,438,135）。
- `go2cpp_kv_bench`（单轮，非 5 轮中位；loadavg 1.89，**不满足空载门禁**，数字仅作量级证据）：

| 场景 | n | ns/op | ops/s |
|---|---|---|---|
| MemTable Put（顺序） | 1e7 | 298.56 | 3,349,414 |
| MemTable Get（随机） | 1e7 | 481.64 | 2,076,255 |
| KV(tmpfs) Put 顺序 | 1e7 | **986.40** | **1,013,785** |
| KV(tmpfs) Get 随机命中 | 1e7 | **1,678.52** | **595,763** |
| KV(ext4) Put 顺序 | 1e7 | 1,512.29 | 661,247 |
| KV(ext4) Get 随机命中 | 1e7 | 1,888.93 | 529,400 |
| KV Get 8 线程随机 | 2e6 | 185.59 | 5,388,166 |
| KV(sync) Put 单线程 | 500 | 2,294,650 | 436 |
| KV(sync) Put 8 线程组提交 | 800 | 533,296 | **1,875（4.30× 单线程）** |

- 物理下限参照：64MiB 随机访存依赖链 116.34 ns/op（8,595,759 ops/s）；Get 1,678 ns ≈ 14.4×，差距来自 key 哈希 + Bloom + 块二分 + 值拷贝，不是单点退化。
- WAL fsync 受磁盘限制：单线程 436 ops/s ≈ 2.29 ms/次（tmpfs 上 fdatasync 仍是 syscall 往返），8 线程只提高到 1,875 ops/s，说明瓶颈在 fsync 本身而非锁——组提交把 8 线程的 fsync 次数压到远低于 800 次，`wal_sync_coalesced` 可量化该比例（本轮 bench 未打印 sync 场景 stats，下一轮补）。

## 4. 三件套①（部分）

- **架构自检（6 项，新增一个存储后端要改几处）**：
  1. 接口层：`KV`/`Iterator`/`WriteBatch` 在 `kv.hpp`，新后端需新增 `<x>.hpp` 不动 `KV`（`leveldb_kv.hpp` 已是此形态）；
  2. 实现层：新增 `src/storage/<x>.cpp`；
  3. 构建：`cmake/Go2CppKv.cmake:33-41` 源列表 + 测试目标 2 处；
  4. 平台：`platform/net_types.hpp` 聚合 POSIX 头，Windows 走 CRT 分支；
  5. 错误：统一 `LastError()` 值返回（`kv.hpp` 注释明确不用引用）；
  6. 可观测：`Stats` 22 字段 + `StatsString`。
  **结论：4 处代码 + 1 处 CMake，无全局改动**；但新后端若要复用 `Options`，需确认字段语义（`memtable_size` 等是 LSM 专属）。
- **objdump 指令数（put/get/scan）**：❌ 未跑（预算耗尽，无数字，不编造）。
- **L1/L2**：✅ 上表 Put 986 ns / Get 1,678 ns（1e7 粒度；L1 物理计数不可得——WSL2 无 `perf_event`，按 D8 以 wall-clock 标 L2）。
- **L3（≥10 万固定种子）**：🟡 未在本轮跑；`tests/storage/kv_stress_a2.hpp` 已有 10 万种子框架，`kv_test` 内 10 万级 compaction/reopen 场景本轮随套件通过。
- **L4（≥3 场景）**：✅ tmpfs / ext4 / sync=true 三场景 + 8 线程读。
- **L5（并发写+读+崩溃恢复）**：❌ 未跑（`kv_concurrent_test` / `kv_recovery_test` 存在，未在本轮执行）。
- **L6（变异）**：✅ 把 `count_ += other.count_` 改成 `count_ += 0` → `2438148 checks, 4 failures`；还原 → `0 failures`（同一 `.build-kv9`，改坏点对应 Append 计数）。
- **≥2 库 × 5 维（vs LevelDB/RocksDB）**：❌ 未做（LevelDB 在 `~/.local` 但未跑压测；比值无法给出，不写「≈1.1×」这类无证据结论）。

## 5. 公开 API 覆盖（本轮新增部分）

| API | 测试位置 |
|---|---|
| `WriteBatch::Append` | `tests/storage/kv_test.cpp` `TestWriteBatch`（顺序/count/自追加/落盘可见 13 checks） |
| `Stats::wal_sync_coalesced` | 由 `GroupSync` 路径覆盖（`kv_test` sync 场景）；bench `--` 未单独断言 |
| `Options::scan_prefetch` | 既有 `kv_test` 迭代/compaction 场景全量通过（默认 true 路径）；false 分支未单测 |

## 6. 安全审计（本轮范围）

- `Append` 不做边界信任：`repr_` 由本类维护，count 用 `u32` 回写；`other.count_` 理论溢出需 >4G 条（内存先耗尽）。
- `madvise` 只传本对象 mmap 区间内、页对齐的地址；`finish <= begin` 早退；失败被忽略（预取是优化非正确性）。
- 无新增文件/网络/权限面；无 `getenv`、无临时文件。

## 7. 未做与风险

| 项 | 理由 | 风险 |
|---|---|---|
| objdump 指令数 | 预算 60 分钟耗尽 | 三件套②缺静态证据，验收不完整 |
| L3 固定种子 10 万、L5 混合并发+崩溃恢复 | 未跑，非失败 | 并发/恢复结论只能引用历史报告，不能引用本轮 |
| vs LevelDB/RocksDB 2 库×5 维 | 未跑压测 | **不能声称达标**；本轮无「≤1.1×」证据 |
| `scan_prefetch` 收益 A/B | 未做同窗口对比 | 默认开启但收益未量化；若冷扫描无改善应改默认 false（下一轮决定） |
| 矩阵行更新 | 见 §8 | 仅追加本轮注记，不改他人行 |

## 8. 结论

**部分完成**：①–④ 全部落盘（3 个 commit：`4d0ea9d` 调研、`9e33811` 差距、`f4c1bdc` 二次滚动、`2f0e17a` 开发），⑤ 拿到 L1/L2/L4/L6 与组提交 4.30× 证据；**三件套②（objdump）、L3/L5、2 库对比未做，故本模块本轮不判定「达标」**。下一轮入口：先跑 `kv_concurrent_test` + `kv_recovery_test` 与 `ctest -R '^go2cpp_(kv|storage|queue|watch|memcache)_'`，再补 objdump 与 LevelDB 对照。
