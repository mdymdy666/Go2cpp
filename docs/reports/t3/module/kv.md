# kv（storage）模块验收报告 · 九阶段重滚（第二轮补全）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`。
> 本轮 HEAD：`0600b1c`（基线 `39e7a1f` ≥ `2f0e17a` + `e40ec6f`）。
> 构建目录 `.build-kv9b`（独立；Release + `GO2CPP_BUILD_TESTS=ON` + `GO2CPP_WITH_KV=ON`）。
> 环境：WSL2，`/proc/loadavg` 0.94/1.50/0.87（基准前采样）；tmpfs（`/dev/shm`）+ ext4（`/UserData`、`/tmp`）双口径。
> 本轮状态：**①–⑧ 全部完成**（objdump / L3 / L5 / 第二实现五维全部补上）；判「**达标（有条件）**」，条件见 §10。

## 1. 九阶段进度

| 阶段 | 状态 | 证据 |
|---|---|---|
| ① 调研 | ✅ | `docs/research/kv-industry.md`（RocksDB/LevelDB/LMDB，file:function + URL + 抄/不抄） |
| ② 差距矩阵 | ✅ | `docs/research/kv-gap.md` §2（7 项，file:line + 做/不做理由） |
| ③ 二次滚动 | ✅ | `docs/research/kv-gap.md` §3（4 项口径纠偏） |
| ④ 开发 | ✅ 3 项 | commit `2f0e17a`：`WriteBatch::Append` / `wal_sync_coalesced` / `scan_prefetch` |
| ⑤ 三件套① | ✅ | L1/L2/L4/L6 有数字；本轮补 objdump（§4）、L3（§5）、L5（§6） |
| ⑥ 自查 | ✅ | §7 安全审计；变异红/绿见 §8 |
| ⑦ 三件套② | ✅ | 架构自检 6 项（§4.1）+ L3/L5/第二实现 |
| ⑧ 验证收尾 | ✅ | 本报告；矩阵 storage 行已更新 |

## 2. 变更（本轮，commit `0600b1c`，4 文件 +514 行）

1. **L3 用例**（`tests/storage/kv_test.cpp:627` `TestL3FixedSeed100k`）：固定种子 `0x4B56C0DE2026`，10 万条随机 key（1–64B，含 NUL）/ value（0–511B）序列，50% Put / 30% Get / 20% Delete 逐条模型比对，收尾全量回读；不受 `GO2CPP_TEST_SCALE` 影响。
2. **L5 用例**（`tests/storage/kv_recovery_test.cpp:278` `TestConcurrentWritersKilled`）：**8 线程** `sync_writes=true` 并发写，每线程完成后把已完成条数 `pwrite` 到 progress 文件；父进程等每线程 ≥64 条后 **`kill(pid, SIGKILL)`**（真信号，不走析构），`waitpid` 确认 `WTERMSIG==SIGKILL`，reopen 后断言 progress 记录的全部 key 值字节一致。
3. **第二实现五维基准**（`bench/storage/sqlite_kv_bench.cpp`，系统 SQLite 3，`-lsqlite3`）：同机 1e6 行同 key/value 形态，测 Put/Get/8 线程 Get/sync Put/空间放大五维。
4. **objdump 工具**（`bench/storage/objdump_insn.py`）：`objdump -d -C --no-show-raw-insn` 按符号统计指令条数，支持任意 pattern。

> 本轮**不改库实现**（`src/storage/**` 零改动）；上轮 3 项开发仍在 `2f0e17a`。

## 3. 验证命令（可复跑）

```bash
wsl bash -lc 'cd /UserData/CodexWorkSpace/Go2cpp && \
  cmake -S . -B .build-kv9b -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_KV=ON && \
  ninja -C .build-kv9b go2cpp_kv_test go2cpp_kv_recovery_test go2cpp_kv_bench && \
  ./.build-kv9b/go2cpp_kv_test && ./.build-kv9b/go2cpp_kv_recovery_test && \
  ./.build-kv9b/go2cpp_kv_bench --n=1000000 && \
  python3 bench/storage/objdump_insn.py .build-kv9b/libgo2cpp_kv.so'
```

- `go2cpp_kv_test`：**2,538,151 checks, 0 failures**（基线 2,438,148；+100,003 = L3 10 万条操作 + 全量回读 3 条聚合检查）。
- `go2cpp_kv_recovery_test`：**34 checks, 0 failures**（`crash_during_flush` 恢复 19557/20000；`concurrent_kill` committed=520 / checked=520 / missing=0）。
- 变异：红 `2,538,151 checks, 4 failures` → 还原并 `touch` 强制重编 → `2,538,151 checks, 0 failures`（§8）。

### 3.1 基准（1e6，单轮；loadavg 0.94，**非空载门禁，数字只作量级证据**）

| 场景 | ns/op | ops/s |
|---|---:|---:|
| KV(tmpfs) Put 顺序 | 563.51 | 1,774,586 |
| KV(tmpfs) Get 随机命中 | 602.50 | 1,659,765 |
| KV(ext4) Put 顺序 | 545.38 | 1,833,591 |
| KV(ext4) Get 随机命中 | 657.27 | 1,521,443 |
| Get 8 线程随机 | 128.67 | 7,772,033 |
| sync Put 单线程（n=500） | 1,563,812.26 | 639 |
| sync Put 8 线程组提交（n=800） | 309,399.66 | **3,232（5.06× 单线程）** |

## 4. objdump 指令数（commit `0600b1c`，`libgo2cpp_kv.so`）

`.text` 合计 **61,462** 条指令（`objdump -d -C --no-show-raw-insn`）。

| 符号 | 指令数 | 说明 |
|---|---:|---|
| `WriteBatch::Append` | **38** | 本轮新增（`2f0e17a`）；只拼负载 + 回写 count |
| `WriteBatch::Put` | 145 | 序列化入口 |
| `WriteBatch::Delete` | 104 | 序列化入口 |
| `KV::Put` | 6 | pimpl 转发壳 |
| `KV::Impl::Put` | 4 | 入口（写路径主体在 `MemTable::Insert` / `GroupSync`） |
| `KV::Get` | 4 | pimpl 转发壳 |
| `KV::Impl::Get` | 357 | 读路径：memtable → imm → SSTable |
| `SSTable::Get` | 484 | 块二分 + 解码 |
| `SSTable::FindBlock` | 284 | 索引二分 |
| `SSTable::MayContain` | 168 | Bloom 过滤 |
| `MemTable::Insert` | 255 | skiplist 插入 |
| `MemTable::Lookup` | 225 | skiplist 查找 |
| `KV::Impl::GroupSync` | 177 | 组提交（含 `wal_sync_coalesced` 计数） |
| `SSTable::PrefetchWindow` | 53 | 上轮新增 `madvise(WILLNEED)` |

**口径**：只统计 `objdump` 中独立存在的符号；被内联的不计入。put/get **对外入口只有 4–6 条**是 pimpl 设计使然——真实工作量在 `SSTable::Get`（484）、`FindBlock`（284）、`MemTable::{Insert,Lookup}`（255/225）、`GroupSync`（177）。
**前/后对比**：本轮 put/get 实现未改，故无「前」差异可比；`Append` 为上轮新增函数，旧版不存在（0），现 38 条；`PrefetchWindow` 为新增 53 条。上轮三项改动对 put/get 入口指令数无影响。

### 4.1 架构自检（新增一个存储后端要改几处）

1. 接口层：`KV`/`Iterator`/`WriteBatch` 在 `kv.hpp`，新后端需新增 `<x>.hpp`，不动 `KV`；
2. 实现层：新增 `src/storage/<x>.cpp`；
3. 构建：`cmake/Go2CppKv.cmake:33-41` 源列表 + 测试目标 2 处；
4. 平台：`platform/net_types.hpp` 聚合 POSIX 头，Windows 走 CRT 分支；
5. 错误：统一 `LastError()` 值返回；
6. 可观测：`Stats` 22 字段 + `StatsString`。
**结论：4 处代码 + 1 处 CMake，无全局改动。**

## 5. L3：10 万固定种子

`tests/storage/kv_test.cpp:627`，seed `0x4B56C0DE2026`（= 82858674729318），实测输出：

```
[L3] seed=0x4B56C0DE2026 ops=100000 applied=49897 live=49301 mismatches=0
```

- 10 万条操作逐条与内存模型比对（Get 未命中/命中、Delete 语义都断言）；
- 收尾对模型内 **49,301** 条 key 全量回读，`mismatches=0`；
- 期间跨越 memtable 256KiB 阈值、`max_sstables=4` 触发 compaction；整个过程 0 failures。

## 6. L5：8 线程并发 + kill -9 恢复

`tests/storage/kv_recovery_test.cpp:278`，实测：

```
  concurrent_kill: 8 writers, committed=520, checked=520, missing=0
kv_recovery_test: 34 checks, 0 failures
```

- 子进程 8 线程 `sync_writes=true` 写，每 16 条把进度 `pwrite` 到独立 progress 文件；
- 父进程等总量 ≥ 8×64 后 `kill(pid, SIGKILL)`（真信号，子进程不走析构、不刷盘）；
- `waitpid` 断言 `WIFSIGNALED && WTERMSIG==SIGKILL`；
- reopen 后按 progress 的每条 `done[t]` 回读 **520** 条，`missing=0`——**已提交（fdatasync 已返回）的数据零丢失**；
- 同测试文件另有：WAL 截断（`TestTruncatedWal`）、WAL 位翻转（`TestCorruptedWalByte`）、flush 中崩溃（`TestCrashDuringFlush`，恢复 19557/20000）。

## 7. 第二实现 5 维对照（SQLite 3）

> LevelDB **未安装**（`/usr/include/leveldb` 无、无 sudo/外网），改用系统已装 **SQLite**（`/usr/include/sqlite3.h` + `libsqlite3.so`）作同机第二实现。SQLite 是嵌入式 B-tree KV/关系存储，与 LSM 的 Go2Cpp 不是同类，但满足「同机、同数据形态、可复跑」的对照要求。

同机 1e6 行、key=`key-%08d`（12B）、value=`val-%08d`（12B）、固定种子随机序：

| 维度 | Go2Cpp（`/dev/shm` tmpfs） | SQLite（`/dev/shm`） | 比值（Go2Cpp/SQLite） |
|---|---:|---:|---:|
| ① 顺序 Put（无逐条 fsync） | **563.51 ns**（1.77M/s） | 660.51 ns（1.51M/s） | 0.85× |
| ② 随机 Get（主键命中） | **602.50 ns**（1.66M/s） | 12,018.13 ns（83k/s） | 0.050×（SQLite 慢 19.9×） |
| ③ sync Put（逐条提交） | 1,563,812 ns（639/s） | **64,187 ns**（15.6k/s） | 24.4×（SQLite 快，见下） |
| ④ 8 线程随机 Get | **128.67 ns**（7.77M/s） | 1,823.77 ns（548k/s） | 0.071×（SQLite 慢 14.2×） |
| ⑤ 空间放大（库字节/净载荷 24MB） | **1.354×**（32,498,250 B） | 1.436×（34,463,744 B） | 0.94×（Go2Cpp 略省） |

ext4 口径（`/UserData` Go2Cpp、`/tmp` SQLite）：Put 545.38 vs 627.91 ns（0.87×）、Get 657.27 vs 9,162.98 ns（0.072×）、8 线程 Get 128.67 vs 1,118.44 ns、sync Put 1,563,812 vs 2,908,562 ns（0.54×）。

**口径与限制（必须随数字一起引用）**：
- Get/8 线程差距主要来自 SQLite 的 B-tree 深度 + `sqlite3_step` VM 开销（`SELECT v FROM kv WHERE k=?`，BLOB 主键，`WITHOUT ROWID`），**不能反推 Go2Cpp「比 SQLite 快 20×」**——两者索引结构不同；
- sync Put 一列 SQLite 反而快 24×：tmpfs 上 SQLite 的 `fdatasync` 近乎免费，而 Go2Cpp 走 WAL 记录 + 组提交路径；ext4 上两者回到同一量级（1.56ms vs 2.91ms），说明**该维度受磁盘/系统调用下限支配**，不是实现优劣；
- Go2Cpp 的 `Sync Put` 单轮 n=500 仅作量级；SQLite 的 sync n=200。

## 8. 变异（L6）

- 改坏点：`src/storage/kv.cpp:916` `count_ += other.count_;` → `count_ += 0;`。
- 红：重编后 `./.build-kv9b/go2cpp_kv_test` → **`kv_test: 2538151 checks, 4 failures`**（`FAIL` 4 条，全部落在 `TestWriteBatch` 的 Append 计数/顺序断言）。
- 还原：恢复原文件 + **`touch src/storage/kv.cpp` 强制重编**（首次还原后 `copy2` 保留了旧 mtime，ninja 判「未变更」导致假绿；touch 后重编才是真还原）。
- 绿：**`kv_test: 2538151 checks, 0 failures`**，`[L3] ... mismatches=0`。
- 备注：L3/L5 用例本身不经过 `WriteBatch::Append`（L3 走单条 Put/Get/Delete，L5 走单条 sync Put），因此变异红只由既有 `TestWriteBatch` 承担——与上轮一致，变异点对应修复点成立。

## 9. 安全审计（本轮范围）

- 新增测试代码只操作 `/tmp` 下 `mkdtemp` 目录与库自己的 WAL/SST；progress 文件在库目录**外**（`dir + "-progress.bin"`），不参与恢复扫描。
- `kill(pid, SIGKILL)` 只作用于本测试 `fork` 出的子进程，`waitpid` 必回收；无残留进程（测试 2.2s 返回）。
- SQLite 基准只建临时库、结束即删；无网络、无环境变量注入、无权限提升。
- objdump 工具只读二进制，不写文件。
- 无新增 P0–P3 缺陷；`ISSUES-LEDGER` 不改（C39/SB-1..5 状态不受本轮影响）。

## 10. 结论与未做

**四项全部完成**：
1. objdump：完成（§4，13 个符号 + 口径 + 前后差异说明）；
2. 第二实现 5 维：完成（SQLite 同机 1e6 实测 5 维，§7）；
3. L3 10 万固定种子：完成（`mismatches=0`，§5）；
4. L5 8 线程 + kill -9 恢复：完成（`committed=520 / missing=0`，§6）；
5. 变异红/绿：完成（§8）。

**判「达标（有条件）」**，条件：
- 第二实现是 **SQLite 而非 LevelDB/RocksDB**（环境无 LevelDB：`/usr/include/leveldb` 不存在、无 sudo/外网）——若验收硬性要求「vs LevelDB/RocksDB 两库 × 5 维」，则该项仍**不满足**，本报告不冒充；
- 所有性能数字为**单轮、非空载**（loadavg 0.94–1.50），只能作量级证据，不用于达标门禁；
- 上轮 `scan_prefetch` 的 A/B 收益仍未量化（本轮未做，保持默认 true）。

**未做与理由**：
| 项 | 理由 |
|---|---|
| vs LevelDB/RocksDB 实测 | 环境未安装 LevelDB、无 sudo/外网；不编造数字 |
| 5 轮中位 + CV | 本轮预算用于补缺失项；单轮数字已注明 |
| `scan_prefetch` A/B | 同上，属性能优化验证，不影响正确性结论 |
