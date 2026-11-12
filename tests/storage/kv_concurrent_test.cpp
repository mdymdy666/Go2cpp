// Windows（#19）：本测试依赖 POSIX 临时目录 / fork / 信号，
// Windows 上整文件 SKIP（打印原因并返回 0），不让它变成「编不过」。
#if defined(_WIN32)
#include <cstdio>
int main() {
    std::printf("[SKIP] storage/kv_concurrent_test.cpp：需要 POSIX（临时目录/fork），Windows 未实现\n");
    return 0;
}
#else

// Copyright 2026 Go2Cpp Authors. All rights reserved.
// 并发测试：多线程写、读写混合、flush/compaction 期间的读一致性。

#include "go2cpp/storage/kv.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "../common/temp_dir.hpp"

// A2 项 4：并发写 + 慢读 + 中途 Close/重开 + 可控失败（磁盘满/只读目录）。
#include "kv_stress_concurrent.hpp"

using go2cpp::storage::KV;
using go2cpp::storage::Options;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                        \
    }                                                                      \
  } while (0)

std::string Key(int i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "key-%08d", i);
  return std::string(buf);
}

std::string Value(int i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "val-%08d", i);
  return std::string(buf);
}

void TestConcurrentWrites() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_w");
  Options opt;
  opt.memtable_size = 256 * 1024;  // 频繁刷盘，压并发路径
  opt.max_sstables = 8;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  constexpr int kThreads = 8;
  constexpr int kPer = 4000;
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kPer; ++i) {
        const int id = t * kPer + i;
        if (!db->Put(Key(id), Value(id))) {
          ++errors;
        }
        if (i % 16 == 0) {
          std::string v;
          if (!db->Get(Key(id), &v) || v != Value(id)) {
            ++errors;
          }
        }
      }
    });
  }
  for (auto& th : threads) {
    th.join();
  }
  CHECK(errors.load() == 0);
  int bad = 0;
  for (int id = 0; id < kThreads * kPer; ++id) {
    std::string v;
    if (!db->Get(Key(id), &v) || v != Value(id)) {
      ++bad;
    }
  }
  CHECK(bad == 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

void TestReadWriteMix() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_rw");
  Options opt;
  opt.memtable_size = 512 * 1024;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  constexpr int kN = 5000;
  for (int i = 0; i < kN; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::atomic<long> reads{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&, t] {
      std::mt19937 rng(1234 + t);
      std::uniform_int_distribution<int> dist(0, kN - 1);
      while (!stop.load(std::memory_order_relaxed)) {
        const int id = dist(rng);
        std::string v;
        if (db->Get(Key(id), &v)) {
          if (v != Value(id) && v != "updated") {
            ++errors;
          }
        } else {
          ++errors;  // 这些 key 不会被删除
        }
        reads.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  for (int round = 0; round < 30; ++round) {
    for (int i = 0; i < kN; ++i) {
      if (!db->Put(Key(i), "updated")) {
        ++errors;
      }
    }
  }
  stop.store(true);
  for (auto& th : readers) {
    th.join();
  }
  CHECK(errors.load() == 0);
  CHECK(reads.load() > 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

void TestConcurrentDeletes() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_d");
  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  constexpr int kN = 3000;
  for (int i = 0; i < kN; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = t; i < kN; i += 4) {
        if (!db->Delete(Key(i))) {
          ++errors;
        }
      }
    });
  }
  for (auto& th : threads) {
    th.join();
  }
  CHECK(errors.load() == 0);
  int alive = 0;
  for (int i = 0; i < kN; ++i) {
    std::string v;
    if (db->Get(Key(i), &v)) {
      ++alive;
    }
  }
  CHECK(alive == 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

void TestIterateWhileWriting() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_iter");
  Options opt;
  opt.memtable_size = 128 * 1024;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  for (int i = 0; i < 2000; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread writer([&] {
    for (int round = 0; round < 50 && !stop.load(); ++round) {
      for (int i = 0; i < 500; ++i) {
        if (!db->Put("w-" + Key(i), Value(i))) {
          ++errors;
        }
      }
    }
  });
  for (int r = 0; r < 10; ++r) {
    auto it = db->NewIterator();
    CHECK(it != nullptr);
    int count = 0;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      const std::string k(it->key());
      if (k.empty()) {
        ++errors;
      }
      ++count;
    }
    CHECK(count >= 2000);
  }
  stop.store(true);
  writer.join();
  CHECK(errors.load() == 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

// P0 回归：Get 的快速路径（mutable 命中）必须与 FlushLocked 的旧表回收
// 互斥。读者只持裸指针、不注册 epoch 时，Flush 末尾的 epoch_.Reclaim 会把
// 「没有活跃读者」当成真的，在 Lookup 进行中 delete 旧 MemTable——ASan
// heap-use-after-free（释放点 kv.cpp FlushLocked 的 epoch_.Reclaim）。
// 64KB key 让 Lookup 的 Hash32+memcmp 跨越数微秒，放大窗口。
void TestGetDuringFlush() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_get_flush");
  Options opt;
  opt.memtable_size = 256 * 1024;
  opt.max_sstables = 8;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  const std::string big_key(64 * 1024, 'K');
  CHECK(db->Put(big_key, std::string(64, 'v')));

  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::atomic<long> reads{0};
  std::thread writer([&] {
    int round = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      for (int i = 0; i < 200; ++i) {
        db->Put("w" + std::to_string((round * 200 + i) % 512),
                std::string(512, 'w'));
      }
      db->Flush();
      ++round;
    }
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      std::string v;
      while (!stop.load(std::memory_order_relaxed)) {
        if (db->Get(big_key, &v) && v.size() != 64) {
          ++errors;
        }
        reads.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  stop.store(true, std::memory_order_relaxed);
  writer.join();
  for (auto& th : readers) th.join();
  CHECK(errors.load() == 0);
  CHECK(reads.load() > 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

// P1 回归：GetStats 读 mutable_（非原子 unique_ptr）与写路径的重新赋值/
// Arena 分配存在 data race（TSAN 实测）。Stats 必须在 mu_ 下取一致视图。
void TestStatsDuringFlush() {
  const std::string dir = go2cpp_test::MakeTempDir("conc_stats");
  Options opt;
  opt.memtable_size = 32 * 1024;  // 频繁 flush
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread writer([&] {
    int i = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      if (!db->Put("k" + std::to_string(i % 64), std::string(300, 'x'))) {
        ++errors;
      }
      ++i;
    }
  });
  std::vector<std::thread> staters;
  for (int t = 0; t < 2; ++t) {
    staters.emplace_back([&] {
      while (!stop.load(std::memory_order_relaxed)) {
        const auto s = db->GetStats();
        if (s.memtable_bytes > (1ull << 30)) {
          ++errors;  // 明显异常的值说明读到了撕裂状态
        }
      }
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  stop.store(true, std::memory_order_relaxed);
  writer.join();
  for (auto& th : staters) th.join();
  CHECK(errors.load() == 0);
  db->Close();
  std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
  TestConcurrentWrites();
  TestReadWriteMix();
  TestConcurrentDeletes();
  TestIterateWhileWriting();
  TestGetDuringFlush();
  TestStatsDuringFlush();
  // A2 项 4：混合真实模拟；结果行由 kv_stress_concurrent.hpp 打印。
  {
    const auto a2 = go2cpp_test::kv_a2::RunMixedConcurrentAndFaults();
    g_checks += a2.checks;
    g_failures += a2.failures;
  }
  std::printf("kv_concurrent_test: %d checks, %d failures\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}

#endif  // !defined(_WIN32)
