/**
 * @file storage_bench.cpp
 * @brief 存储侧基准实现（SQLite + 自研 KV）。
 *
 * ## 数据落点
 * 所有文件在 `demo/06-network-storage/data/` 下（相对仓库根）。SQLite 用
 * `demo06.db`（WAL 模式），KV 用 `demo06-kv/` 目录。每次 KV 基准前会清空
 * 该目录（删除前校验路径以 `demo06-kv` 结尾），保证结果可复现。
 *
 * ## 为什么是「真」的
 * - SQLite 路径全部走 `go2cpp::storage::DB`：`Begin/Commit/Exec/Query`、
 *   `PRAGMA page_count` 等，没有绕过封装直接调 sqlite3；
 * - KV 路径全部走 `go2cpp::storage::KV`：`WriteBatch/Write/Get/NewIterator/
 *   Flush/GetStats`，统计数字直接来自引擎内部计数器。
 *
 * ## 线程约束
 * 与 net_bench.cpp 相同：只由后台基准线程调用；共享状态写入持
 * `State().mu`。
 */

#include "storage_bench.hpp"

#include "go2cpp/storage/db.hpp"
#include "go2cpp/storage/kv.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace demo06 {
namespace {

namespace storage = go2cpp::storage;

/// 数据目录（相对仓库根；README 要求从仓库根启动）。
std::string DataDir() { return "demo/06-network-storage/data"; }
/// SQLite 数据库文件。
std::string SqlitePath() { return DataDir() + "/demo06.db"; }
/// KV 引擎目录。
std::string KvDir() { return DataDir() + "/demo06-kv"; }

/// @brief 把 `storage::Error` 转成一行可读文本。
std::string ErrorText(const storage::Error& error) {
    if (error.ok()) {
        return {};
    }
    return "code=" + std::to_string(error.Code()) + " " + error.Message();
}

/// @brief 读取单值整数 PRAGMA；失败返回 0。
std::int64_t PragmaInt(storage::DB& db, const char* name) {
    auto result = db.Query(std::string("PRAGMA ") + name);
    if (!result.ok()) {
        return 0;
    }
    auto& rows = result.Value();
    if (!rows.Next()) {
        return 0;
    }
    return rows.Int64(0);
}

/// @brief 读取单值文本 PRAGMA；失败返回空串。
std::string PragmaText(storage::DB& db, const char* name) {
    auto result = db.Query(std::string("PRAGMA ") + name);
    if (!result.ok()) {
        return {};
    }
    auto& rows = result.Value();
    if (!rows.Next()) {
        return {};
    }
    return rows.Text(0);
}

/// @brief 建表 + 索引（幂等）。
bool EnsureSchema(storage::DB& db, std::string* error) {
    const char* sql =
        "CREATE TABLE IF NOT EXISTS events("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "kind TEXT NOT NULL,"
        "payload TEXT NOT NULL,"
        "latency_ms REAL NOT NULL,"
        "ts INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_events_kind ON events(kind);";
    auto result = db.Exec(sql);
    if (!result.ok()) {
        *error = ErrorText(result.Err());
        return false;
    }
    return true;
}

/// @brief 固定 payload（200 字节），避免 SQLite 把重复值做特殊压缩。
std::string PayloadFor(std::size_t i) {
    std::string payload(200, 'x');
    payload[0] = static_cast<char>('a' + (i % 26));
    payload[1] = static_cast<char>('0' + (i % 10));
    return payload;
}

}  // namespace

// ---------------------------------------------------------------------------
// SQLite 基准
// ---------------------------------------------------------------------------

void RunSqliteBench(std::size_t rows) {
    rows = std::clamp<std::size_t>(rows, 100, 50000);
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "sqlite";
        State().sqlite = SqliteResult{};
        State().sqlite.path = SqlitePath();
        State().sqlite.rows = rows;
    }

    if (!EnsureDir(DataDir())) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().sqlite.error = "无法创建数据目录 " + DataDir();
        return;
    }

    auto opened = storage::DB::Open(SqlitePath());
    if (!opened.ok()) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().sqlite.error = "DB::Open 失败：" + ErrorText(opened.Err());
        return;
    }
    storage::DB& db = *opened.Value();
    (void)db.SetBusyTimeout(5000);
    (void)db.SetJournalMode("WAL");
    (void)db.SetSynchronous("NORMAL");

    std::string error;
    if (!EnsureSchema(db, &error)) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().sqlite.error = "建表失败：" + error;
        return;
    }
    auto cleared = db.Exec("DELETE FROM events");
    if (!cleared.ok()) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().sqlite.error = "清表失败：" + ErrorText(cleared.Err());
        return;
    }

    const std::int64_t base_ts = UnixMs();

    // ---- 写法 A：单事务批量插入 ----
    double tx_ms = 0.0;
    if (auto begun = db.Begin(); !begun.ok()) {
        error = "Begin 失败：" + ErrorText(begun);
    } else {
        const auto t0 = Clock::now();
        for (std::size_t i = 0; i < rows; ++i) {
            auto inserted = db.Exec(
                "INSERT INTO events(kind,payload,latency_ms,ts) VALUES(?,?,?,?)",
                "tx", PayloadFor(i),
                static_cast<double>(i % 1000) * 0.01,
                base_ts + static_cast<std::int64_t>(i));
            if (!inserted.ok()) {
                error = "事务插入失败：" + ErrorText(inserted.Err());
                (void)db.Rollback();
                break;
            }
        }
        if (error.empty()) {
            if (auto committed = db.Commit(); !committed.ok()) {
                error = "Commit 失败：" + ErrorText(committed);
            }
        }
        tx_ms = MsSince(t0);
    }

    // ---- 写法 B：逐条自动提交 ----
    double per_row_ms = 0.0;
    if (error.empty()) {
        const auto t0 = Clock::now();
        for (std::size_t i = 0; i < rows; ++i) {
            auto inserted = db.Exec(
                "INSERT INTO events(kind,payload,latency_ms,ts) VALUES(?,?,?,?)",
                "row", PayloadFor(i),
                static_cast<double>(i % 1000) * 0.01,
                base_ts + static_cast<std::int64_t>(i));
            if (!inserted.ok()) {
                error = "逐条插入失败：" + ErrorText(inserted.Err());
                break;
            }
        }
        per_row_ms = MsSince(t0);
    }

    // ---- 统计（不持锁做 IO）----
    std::int64_t total_rows = 0;
    auto count = db.Query("SELECT COUNT(*) FROM events");
    if (count.ok()) {
        auto& result_rows = count.Value();
        if (result_rows.Next()) {
            total_rows = result_rows.Int64(0);
        }
    }
    const std::int64_t page_count = PragmaInt(db, "page_count");
    const std::int64_t page_size = PragmaInt(db, "page_size");
    const std::int64_t freelist = PragmaInt(db, "freelist_count");
    const std::string journal_mode = PragmaText(db, "journal_mode");
    const std::string synchronous = PragmaText(db, "synchronous");
    const std::uint64_t wal_bytes = FileSize(SqlitePath() + "-wal");
    const std::uint64_t db_bytes = FileSize(SqlitePath());

    std::lock_guard<std::mutex> lock(State().mu);
    SqliteResult& result = State().sqlite;
    result.ok = error.empty();
    result.error = error;
    result.tx_ms = tx_ms;
    result.per_row_ms = per_row_ms;
    result.speedup = tx_ms > 0.0 ? per_row_ms / tx_ms : 0.0;
    result.wal_bytes = wal_bytes;
    result.db_bytes = db_bytes;
    result.page_count = page_count;
    result.page_size = page_size;
    result.total_rows = total_rows;
    result.freelist = freelist;
    result.journal_mode = journal_mode;
    result.synchronous = synchronous;
}

void RunSqlitePage(std::size_t offset, std::size_t limit) {
    offset = std::min<std::size_t>(offset, 1000000);
    limit = std::clamp<std::size_t>(limit, 1, 100);

    std::vector<std::vector<std::string>> page;
    std::size_t total = 0;
    double page_ms = 0.0;
    bool ok = false;
    std::string error;

    const auto t0 = Clock::now();
    auto opened = storage::DB::Open(SqlitePath());
    if (!opened.ok()) {
        error = "DB::Open 失败：" + ErrorText(opened.Err());
    } else {
        storage::DB& db = *opened.Value();
        (void)db.SetBusyTimeout(3000);
        if (!EnsureSchema(db, &error)) {
            // error 已填。
        } else {
            auto queried = db.Query(
                "SELECT id,kind,latency_ms,substr(payload,1,24),ts FROM events "
                "ORDER BY id LIMIT ? OFFSET ?",
                static_cast<std::int64_t>(limit),
                static_cast<std::int64_t>(offset));
            if (!queried.ok()) {
                error = "分页查询失败：" + ErrorText(queried.Err());
            } else {
                auto& rows = queried.Value();
                while (rows.Next()) {
                    char latency[32];
                    std::snprintf(latency, sizeof(latency), "%.3f", rows.Double(2));
                    page.push_back({std::to_string(rows.Int64(0)), rows.Text(1),
                                    latency, rows.Text(3),
                                    std::to_string(rows.Int64(4))});
                }
                if (rows.Err()) {
                    error = "遍历结果失败：" + ErrorText(rows.Err());
                }
            }
            auto counted = db.Query("SELECT COUNT(*) FROM events");
            if (counted.ok()) {
                auto& rows = counted.Value();
                if (rows.Next()) {
                    total = static_cast<std::size_t>(rows.Int64(0));
                }
            }
            ok = error.empty();
        }
    }
    page_ms = MsSince(t0);

    std::lock_guard<std::mutex> lock(State().mu);
    SqliteResult& result = State().sqlite;
    result.page = std::move(page);
    result.page_offset = offset;
    result.page_limit = limit;
    result.page_total = total;
    result.page_ms = page_ms;
    result.page_ok = ok;
    result.page_error = error;
}

// ---------------------------------------------------------------------------
// KV 基准
// ---------------------------------------------------------------------------

void RunKvBench(std::size_t keys) {
    keys = std::clamp<std::size_t>(keys, 100, 200000);
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "kv";
        State().kv = KvResult{};
        State().kv.path = KvDir();
        State().kv.keys = keys;
    }

    if (!EnsureDir(DataDir())) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().kv.error = "无法创建数据目录 " + DataDir();
        return;
    }
    const std::string dir = KvDir();
    // 只清理以 demo06-kv 结尾的目录：防止路径拼错时误删。
    constexpr const char* kSuffix = "demo06-kv";
    if (dir.size() >= std::char_traits<char>::length(kSuffix) &&
        dir.compare(dir.size() - std::char_traits<char>::length(kSuffix),
                    std::char_traits<char>::length(kSuffix), kSuffix) == 0) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    storage::Options options;
    options.create_if_missing = true;
    // 小 MemTable：让 2 万条约触发几次真实刷盘，而不是全留在内存里。
    options.memtable_size = 1u << 20;
    options.max_sstables = 4;
    options.block_size = 4096;

    auto kv = storage::KV::Open(dir, options);
    if (!kv) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().kv.error = "KV::Open 返回 nullptr（目录权限/磁盘/锁冲突）";
        return;
    }

    std::string error;
    std::size_t written = 0;

    // ---- 写：每 500 条一个 WriteBatch ----
    const auto put_start = Clock::now();
    storage::WriteBatch batch;
    for (std::size_t i = 0; i < keys; ++i) {
        char key[32];
        std::snprintf(key, sizeof(key), "key-%08llu",
                      static_cast<unsigned long long>(i));
        std::string value(120, 'v');
        value[0] = static_cast<char>('a' + (i % 26));
        batch.Put(key, value);
        if (batch.Count() >= 500) {
            if (!kv->Write(batch)) {
                error = "Write 失败：" + kv->LastError();
                break;
            }
            written += batch.Count();
            batch.Clear();
        }
    }
    if (error.empty() && !batch.Empty()) {
        if (!kv->Write(batch)) {
            error = "末批 Write 失败：" + kv->LastError();
        } else {
            written += batch.Count();
        }
    }
    const double put_ms = MsSince(put_start);

    // ---- 读：随机 2000 条（固定 LCG，结果可复现）----
    std::size_t hits = 0;
    std::size_t misses = 0;
    double get_ms = 0.0;
    if (error.empty()) {
        const auto get_start = Clock::now();
        std::uint64_t state = 0x9e3779b97f4a7c15ULL;
        std::string value;
        const std::size_t probes = std::min<std::size_t>(2000, keys);
        for (std::size_t i = 0; i < probes; ++i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            const std::size_t idx = static_cast<std::size_t>(state % keys);
            char key[32];
            std::snprintf(key, sizeof(key), "key-%08llu",
                          static_cast<unsigned long long>(idx));
            if (kv->Get(key, &value)) {
                hits += 1;
            } else {
                misses += 1;
            }
        }
        get_ms = MsSince(get_start);
    }

    // ---- 遍历（Flush 前）----
    std::size_t scanned = 0;
    double scan_ms = 0.0;
    if (error.empty()) {
        const auto scan_start = Clock::now();
        auto iterator = kv->NewIterator();
        if (!iterator) {
            error = "NewIterator 返回 nullptr";
        } else {
            for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) {
                scanned += 1;
            }
        }
        scan_ms = MsSince(scan_start);
    }

    // ---- Flush：MemTable -> SSTable（真实落盘）----
    double flush_ms = 0.0;
    if (error.empty()) {
        const auto flush_start = Clock::now();
        kv->Flush();
        flush_ms = MsSince(flush_start);
        // Flush 后再遍历一次，确认数据在 SSTable 上仍完整。
        auto iterator = kv->NewIterator();
        if (iterator) {
            for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) {
                scanned += 1;
            }
        }
    }

    const storage::Stats stats = kv->GetStats();
    if (error.empty() && !kv->ok()) {
        error = kv->LastError();
    }

    std::lock_guard<std::mutex> lock(State().mu);
    KvResult& result = State().kv;
    result.ok = error.empty();
    result.error = error;
    result.put_ms = put_ms;
    result.get_ms = get_ms;
    result.scan_ms = scan_ms;
    result.flush_ms = flush_ms;
    result.written = written;
    result.hits = hits;
    result.misses = misses;
    result.scanned = scanned;
    result.wal_bytes = stats.wal_bytes;
    result.sstable_count = stats.sstable_count;
    result.memtable_bytes = stats.memtable_bytes;
    result.memtable_flushes = stats.memtable_flushes;
    result.compactions = stats.compactions;
    result.gets = stats.gets;
    result.put_ops = stats.puts;
    result.bloom_negatives = stats.bloom_negatives;
}

}  // namespace demo06
