// Copyright 2026 Go2Cpp Authors. All rights reserved.
//
// SQLite 对照基准（第二实现 5 维）：同一台机器、同一文件系统、同为 1e6 行
// key/value，量级对齐 Go2Cpp KV 的 tmpfs/ext4 口径。
//
// 维度：①批量 Put（事务，无逐条 fsync）②随机 Get（主键点查）
//       ③sync Put（synchronous=FULL，逐条提交，物理下限参照）
//       ④8 线程随机 Get 扩展 ⑤空间放大（库文件字节 / 净负载字节）
//
// 构建（不注册 CMake，直接链接系统 sqlite3）：
//   g++ -O2 -std=c++17 -pthread bench/storage/sqlite_kv_bench.cpp -lsqlite3 \
//       -o .build-kv9b/sqlite_kv_bench
// 运行：
//   ./.build-kv9b/sqlite_kv_bench /tmp/sqlite-kv.db 1000000
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

void Exec(sqlite3* db, const char* sql) {
  char* err = nullptr;
  if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
    std::fprintf(stderr, "sqlite exec failed: %s (%s)\n", sql,
                 err != nullptr ? err : "?");
    sqlite3_free(err);
    std::exit(2);
  }
}

std::string Key(int i) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "key-%08d", i);
  return std::string(buf);
}

std::string Val(int i) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "val-%08d", i);
  return std::string(buf);
}

sqlite3* OpenDb(const std::string& path) {
  sqlite3* db = nullptr;
  if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
    std::fprintf(stderr, "sqlite open failed: %s\n", path.c_str());
    std::exit(2);
  }
  return db;
}

void Report(const char* name, std::uint64_t n, double ms) {
  const double ns = ms * 1e6 / static_cast<double>(n);
  std::printf("[sqlite] %-18s n=%-8llu ms=%-9.1f ns/op=%-10.2f ops/s=%.0f\n",
              name, static_cast<unsigned long long>(n), ms, ns,
              1e9 / ns);
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  const std::string path = argc > 1 ? argv[1] : "/tmp/go2cpp-sqlite-kv.db";
  const int n = argc > 2 ? std::atoi(argv[2]) : 1000000;
  if (n <= 0) {
    std::fprintf(stderr, "bad n\n");
    return 2;
  }
  std::filesystem::remove(path);
  std::filesystem::remove(path + "-journal");

  // ---- ① 批量 Put：事务每 1000 条提交，synchronous=OFF（对齐「无逐条 fsync」）
  sqlite3* db = OpenDb(path);
  Exec(db, "PRAGMA journal_mode=OFF");
  Exec(db, "PRAGMA synchronous=OFF");
  Exec(db, "PRAGMA cache_size=-65536");
  Exec(db, "CREATE TABLE kv(k BLOB PRIMARY KEY, v BLOB) WITHOUT ROWID");

  sqlite3_stmt* ins = nullptr;
  sqlite3_prepare_v2(db, "INSERT INTO kv(k,v) VALUES(?,?)", -1, &ins, nullptr);
  Clock::time_point t0 = Clock::now();
  Exec(db, "BEGIN");
  for (int i = 0; i < n; ++i) {
    const std::string k = Key(i);
    const std::string v = Val(i);
    sqlite3_bind_blob(ins, 1, k.data(), static_cast<int>(k.size()),
                      SQLITE_TRANSIENT);
    sqlite3_bind_blob(ins, 2, v.data(), static_cast<int>(v.size()),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(ins) != SQLITE_DONE) {
      std::fprintf(stderr, "insert failed at %d\n", i);
      return 3;
    }
    sqlite3_reset(ins);
    if ((i + 1) % 1000 == 0) {
      Exec(db, "COMMIT");
      Exec(db, "BEGIN");
    }
  }
  Exec(db, "COMMIT");
  sqlite3_finalize(ins);
  Report("put(no-fsync)", static_cast<std::uint64_t>(n), MsSince(t0));

  // 固定种子随机序（与 L3 一致的可复现口径）。
  std::vector<int> order(static_cast<std::size_t>(n));
  std::iota(order.begin(), order.end(), 0);
  std::mt19937_64 rng(0x4B56C0DE2026ull);
  std::shuffle(order.begin(), order.end(), rng);

  // ---- ② 随机 Get：单线程按随机序点查
  sqlite3_stmt* sel = nullptr;
  sqlite3_prepare_v2(db, "SELECT v FROM kv WHERE k=?", -1, &sel, nullptr);
  std::size_t sum = 0;
  t0 = Clock::now();
  for (int i = 0; i < n; ++i) {
    const std::string k = Key(order[static_cast<std::size_t>(i)]);
    sqlite3_bind_blob(sel, 1, k.data(), static_cast<int>(k.size()),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(sel) == SQLITE_ROW) {
      sum += static_cast<std::size_t>(
          sqlite3_column_bytes(sel, 0));
    }
    sqlite3_reset(sel);
  }
  Report("get(random)", static_cast<std::uint64_t>(n), MsSince(t0));
  sqlite3_finalize(sel);
  if (sum == 0) {
    std::fprintf(stderr, "get returned no data\n");
    return 4;
  }

  // ---- ⑤ 空间放大（先量库文件：Journal=OFF 无额外文件）
  const std::uintmax_t file_bytes = std::filesystem::file_size(path);
  const double payload = static_cast<double>(n) * 20.0 * 2.0;
  std::printf("[sqlite] space: %llu bytes / payload %.0f bytes = %.3fx\n",
              static_cast<unsigned long long>(file_bytes), payload,
              static_cast<double>(file_bytes) / payload);

  // ---- ④ 8 线程随机 Get：每线程独立只读连接，各读 1/8
  constexpr int kThreads = 8;
  std::vector<std::thread> readers;
  std::vector<std::size_t> sums(kThreads, 0);
  const int per = n / kThreads;
  t0 = Clock::now();
  for (int t = 0; t < kThreads; ++t) {
    readers.emplace_back([&, t] {
      sqlite3* rdb = nullptr;
      sqlite3_open_v2(path.c_str(), &rdb, SQLITE_OPEN_READONLY, nullptr);
      sqlite3_stmt* stmt = nullptr;
      sqlite3_prepare_v2(rdb, "SELECT v FROM kv WHERE k=?", -1, &stmt, nullptr);
      const int begin = t * per;
      const int end = (t == kThreads - 1) ? n : begin + per;
      for (int i = begin; i < end; ++i) {
        const std::string k = Key(order[static_cast<std::size_t>(i)]);
        sqlite3_bind_blob(stmt, 1, k.data(), static_cast<int>(k.size()),
                          SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
          sums[static_cast<std::size_t>(t)] += static_cast<std::size_t>(
              sqlite3_column_bytes(stmt, 0));
        }
        sqlite3_reset(stmt);
      }
      sqlite3_finalize(stmt);
      sqlite3_close(rdb);
    });
  }
  for (auto& r : readers) {
    r.join();
  }
  Report("get(8 threads)", static_cast<std::uint64_t>(n), MsSince(t0));
  sqlite3_close(db);

  // ---- ③ sync Put：synchronous=FULL + 逐条自动提交（物理下限参照）
  const std::string sync_path = path + ".sync";
  std::filesystem::remove(sync_path);
  std::filesystem::remove(sync_path + "-journal");
  sqlite3* sdb = OpenDb(sync_path);
  Exec(sdb, "PRAGMA journal_mode=DELETE");
  Exec(sdb, "PRAGMA synchronous=FULL");
  Exec(sdb, "CREATE TABLE kv(k BLOB PRIMARY KEY, v BLOB)");
  sqlite3_stmt* sins = nullptr;
  sqlite3_prepare_v2(sdb, "INSERT INTO kv(k,v) VALUES(?,?)", -1, &sins, nullptr);
  const int sync_n = 200;
  t0 = Clock::now();
  for (int i = 0; i < sync_n; ++i) {
    const std::string k = Key(i);
    const std::string v = Val(i);
    sqlite3_bind_blob(sins, 1, k.data(), static_cast<int>(k.size()),
                      SQLITE_TRANSIENT);
    sqlite3_bind_blob(sins, 2, v.data(), static_cast<int>(v.size()),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(sins) != SQLITE_DONE) {
      std::fprintf(stderr, "sync insert failed at %d\n", i);
      return 5;
    }
    sqlite3_reset(sins);
  }
  sqlite3_finalize(sins);
  Report("put(sync)", static_cast<std::uint64_t>(sync_n), MsSince(t0));
  sqlite3_close(sdb);
  std::filesystem::remove(sync_path);
  std::filesystem::remove(sync_path + "-journal");
  std::filesystem::remove(path);
  return 0;
}
