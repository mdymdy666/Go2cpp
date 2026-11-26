# storage 模块

> 位置：`include/go2cpp/storage/` + `src/storage/`｜目标：`go2cpp_kv`（默认 ON）、`go2cpp_storage`（SQLite，默认 OFF）、
> `go2cpp_leveldb`（默认 OFF）｜模块裁剪：`GO2CPP_MODULE_STORAGE` / `GO2CPP_MODULE_KV` / `GO2CPP_MODULE_LEVELDB`。
> 子文档：[`storage-kv.md`](storage-kv.md)、[`storage-orm.md`](storage-orm.md)、[`storage-sqlite.md`](storage-sqlite.md)、
> [`storage-leveldb.md`](storage-leveldb.md)、[`storage-features.md`](storage-features.md)。

## 1 定位

`storage` 提供从嵌入式 KV 到关系库的多档持久化能力，按依赖拆成三个可选目标：

| 组件 | 头文件 | 目标/开关 | 定位 |
|---|---|---|---|
| 自研 KV 引擎 | `kv.hpp` | `go2cpp_kv` / `GO2CPP_WITH_KV`（默认 ON） | LSM 风格：WAL + MemTable + SSTable + Bloom + 双段合并 |
| 队列 | `queue.hpp` | 同 `go2cpp_kv` | 段日志（seglog）上的持久 FIFO，带消费确认/统计 |
| 变更订阅 | `watch.hpp` | 同 `go2cpp_kv` | 基于 KV 写批的 watch 事件流 |
| 内存缓存 | `memcache.hpp` | 同 `go2cpp_kv` | LRU/TTL 内存缓存，可回填 KV |
| SQLite 关系库 | `db.hpp` | `go2cpp_storage` / `GO2CPP_WITH_SQLITE`（默认 OFF） | `DB/Stmt/Rows/Transaction`，系统 libsqlite3 |
| ORM / Migration | `orm.hpp` | 同 `go2cpp_storage` | `Table/Session/Query`、迁移步骤 |
| LevelDB 适配 | `leveldb_kv.hpp` | `go2cpp_leveldb` / `GO2CPP_WITH_LEVELDB`（默认 OFF） | 把 LevelDB 接到同一 KV 接口 |

## 2 API 概览

- `KV`：`KV::Open(path, Options)`、`Put/Get/Delete/Write(WriteBatch)`、`NewIterator()`（`Valid/key/value/Next/Seek`）、
  `Flush/Close`、`GetStats/StatsString/Files`。
- `Options`：`memtable_size`（8 MiB）、`block_size`（4 KiB）、`max_sstables`（4）、`write_buffer_size`（1 MiB）、
  `bloom_bits_per_key`（10）、`sync_writes`（**默认 false**）、`use_mmap`（true）、`create_if_missing`（true）。
- `Queue`：`QueueOptions`、`QueueMessage`、`Push/Pop/Ack`、`QueueStats`。
- `Watcher`：`WatchOptions`、`WatchEvent`、`WatchStats`；从 KV 写批产生事件。
- `MemCache`：`MemCacheOptions`（容量/TTL）、`MemCacheStats`、`Get/Put/Erase`。
- `DB`：`DB::Open(path)`、`Exec(sql, args...)`、`Query`、`Prepare`、`Begin/Commit/Rollback`；
  `Stmt::Bind/Step`、`Rows::Next`、`Transaction`。
- ORM：`TableDef/Column`、`Session`、`Query`、`Migration/MigrationStep/AppliedMigration`。

## 3 使用示例

```cpp
#include "go2cpp/storage/kv.hpp"

go2cpp::storage::Options options;
options.sync_writes = true;  // 需要「已确认写不丢」时显式打开（吞吐换持久性）

auto kv = go2cpp::storage::KV::Open("/var/lib/app/kv", options);
if (!kv) {
    return 1;
}
kv->Put("user:1", "alice");
std::string value;
if (kv->Get("user:1", &value)) {
    // value == "alice"
}
kv->Close();
```

```cpp
#include "go2cpp/storage/db.hpp"

auto opened = go2cpp::storage::DB::Open("/var/lib/app/app.db");
if (!opened) {
    return 1;
}
go2cpp::storage::DB& db = *opened.Value();
auto exec = db.Exec("CREATE TABLE IF NOT EXISTS t(id INTEGER PRIMARY KEY, name TEXT)");
auto rows = db.Query("SELECT id, name FROM t");
if (rows) {
    while (rows.Value().Next()) {
        const std::int64_t id = rows.Value().ColumnInt64(0);
        const std::string name = rows.Value().ColumnText(1);
        (void)id;
        (void)name;
    }
}
```

## 4 与其他模块的关系

- **error**：所有公开 API 返回 `go2cpp::Error` / `Result<T>`，错误身份与全仓一致。
- **log / platform / os**：WAL/SSTable 的 `fdatasync`、`mmap`、目录创建走平台层；可观测性走 log。
- **reflect**：ORM 的字段映射可选基于 reflect 的列信息。
- **SQLite 依赖**：`GO2CPP_WITH_SQLITE=ON` 需要系统 `libsqlite3`；找不到时配置期直接失败，
  不会静默降级。KV 引擎无第三方依赖。
- storage 相关 cmake 位于 `cmake/Go2CppKv.cmake`、`Go2CppStorage.cmake`、`Go2CppLevelDb.cmake`。

## 5 已知限制

1. **`sync_writes` 默认 false**：每次 Write 返回前不 `fdatasync`，崩溃可能丢最后一段已确认写；
   高可用场景请显式设 `sync_writes=true`（吞吐约降一个数量级），或接受 WAL 回放边界。
2. **SQLite 层默认不构建**（`GO2CPP_WITH_SQLITE=OFF`），且依赖系统库；离线/静态环境需自行提供。
3. **KV 是单版本引擎**：`WriteBatch` 去掉 LevelDB 的 sequence number，无 MVCC/快照隔离。
4. **基准数据待复测**：`tests/bench/results/persistence_20261021-*` 为 2026-10-21 数据，
   本轮审计未在 HEAD 重跑 storage bench；性能结论以子文档为准并需后续复测。
5. **KV 迭代器**：`Iterator` 在写操作/合并后可能失效，长时间遍历请用 `NewIterator()` 的显式生命周期。
6. 子文档中的默认值与 `include/go2cpp/storage/kv.hpp` 的 `Options` 一致；若两者冲突，以头文件为准。

## 6 测试与验证

- `kv_test`：**2,438,133 checks / 0 fail**；`queue_test`：**59,209**；`watch_test`：**111,205**；
  `storage_audit_test`：**62 / 0 fail**（审计报告 §1）。
- 覆盖恢复、并发、跨平台；SQLite 测试（`GO2CPP_WITH_SQLITE=ON` 时）与 ORM/LevelDB 测试按开关构建。
- 当前 HEAD 未在 ASan/UBSan 下复跑 storage 测试（审计 §6.5），后续补做。

## 7 相关文档

- KV 设计/默认值/基准：[`storage-kv.md`](storage-kv.md)
- ORM 与迁移：[`storage-orm.md`](storage-orm.md)
- SQLite 层：[`storage-sqlite.md`](storage-sqlite.md)
- LevelDB 适配：[`storage-leveldb.md`](storage-leveldb.md)
- 功能矩阵：[`storage-features.md`](storage-features.md)
- 审计报告：`docs/reports/t3/module-audit-data.md`
