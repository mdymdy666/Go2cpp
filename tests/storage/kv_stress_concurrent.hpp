// Copyright 2026 Go2Cpp Authors. All rights reserved.
//
// A2 测试增强（大任务 1）项 4：混合真实模拟。
//
// 一个用例内组合以下要素：
//   * 并发写：6 个写线程，每个线程独占 key 前缀（写冲突不可能，便于逐条
//     校验），每 100 条 sleep 2ms，保证 Close 落在写入过程中；
//   * 慢读：2 个读线程每 200us 读一次（一半基线 key、一半写线程 key），
//     命中值做「自洽」校验（value 必须形如 v|<key>|...）；
//   * 中途 Close：主线程在 150ms 后对同一 KV 对象调用 Close()，写线程随后
//     的 Put 必须明确失败（LastError 含 closed），不能假成功；
//   * 重开校验：Close 前所有返回 true 的写都必须在新实例里读到；
//   * 部分失败（磁盘满）：RLIMIT_FSIZE + 忽略 SIGXFSZ 把进程单文件写限制在
//     512KiB，WAL 追加必然 EFBIG；断言 Put 返回 false、LastError 含 wal、
//     已确认数据仍可读；解除限制后引擎可自愈继续写；
//   * 部分失败（只读目录）：非 root 下 chmod 0555 的目录必须 Open 失败；
//     root 下该子项 SKIP（chmod 不阻止 root），不记为失败。
//
// POSIX only：fork/信号/rlimit 在 Windows 上不适用，整个文件由调用方的
// Windows SKIP 分支保护。
#ifndef GO2CPP_TESTS_STORAGE_KV_STRESS_CONCURRENT_HPP_
#define GO2CPP_TESTS_STORAGE_KV_STRESS_CONCURRENT_HPP_

#if !defined(_WIN32)

#include "kv_stress_a2.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace go2cpp_test {
namespace kv_a2 {

// RLIMIT_FSIZE 的 RAII 设置/恢复。「磁盘满」用单文件写上限模拟：内核返回
// EFBIG，与 ENOSPC 走同一条 WAL 失败路径（wal.cpp FlushBuffer 的失败分支）。
class RlimitGuard {
 public:
  RlimitGuard() = default;
  ~RlimitGuard() { Restore(); }
  RlimitGuard(const RlimitGuard&) = delete;
  RlimitGuard& operator=(const RlimitGuard&) = delete;

  // 把软限制压到 soft_limit 字节；失败返回 false，不作任何修改。
  bool Set(rlim_t soft_limit) {
    if (::getrlimit(RLIMIT_FSIZE, &old_) != 0) {
      return false;
    }
    struct rlimit next = old_;
    next.rlim_cur = soft_limit;
    if (next.rlim_max != RLIM_INFINITY && next.rlim_cur > next.rlim_max) {
      next.rlim_cur = next.rlim_max;
    }
    if (::setrlimit(RLIMIT_FSIZE, &next) != 0) {
      return false;
    }
    active_ = true;
    return true;
  }

  void Restore() {
    if (!active_) {
      return;
    }
    ::setrlimit(RLIMIT_FSIZE, &old_);
    active_ = false;
  }

 private:
  struct rlimit old_ {};
  bool active_ = false;
};

// 超过 RLIMIT_FSIZE 时内核默认用 SIGXFSZ 杀进程；忽略后 write() 返回 EFBIG，
// 才能让测试观察到「写失败」而不是整个测试进程被终止。
class SigxfszGuard {
 public:
  SigxfszGuard() = default;
  ~SigxfszGuard() { Restore(); }
  SigxfszGuard(const SigxfszGuard&) = delete;
  SigxfszGuard& operator=(const SigxfszGuard&) = delete;

  bool Ignore() {
    struct sigaction next {};
    next.sa_handler = SIG_IGN;
    sigemptyset(&next.sa_mask);
    next.sa_flags = 0;
    if (::sigaction(SIGXFSZ, &next, &old_) != 0) {
      return false;
    }
    active_ = true;
    return true;
  }

  void Restore() {
    if (!active_) {
      return;
    }
    ::sigaction(SIGXFSZ, &old_, nullptr);
    active_ = false;
  }

 private:
  struct sigaction old_ {};
  bool active_ = false;
};

inline std::string MixedWriteKey(int writer, int i) {
  return "w/" + std::to_string(writer) + "/" + std::to_string(i);
}

inline std::string MixedValueFor(const std::string& key, int gen) {
  return "v|" + key + "|" + std::to_string(gen);
}

inline std::string BaseKey(int i) { return "base/" + std::to_string(i); }

inline std::string BaseValue(int i) { return MixedValueFor(BaseKey(i), i); }

inline Result RunMixedConcurrentAndFaults() {
  Result r;
  r.name = "mixed_conc_reopen_fault";
  const Clock::time_point t0 = Clock::now();
  constexpr int kWriters = 6;
  constexpr int kPerWriter = 8000;
  constexpr int kBase = 2000;
  r.ops = static_cast<std::uint64_t>(kWriters) * kPerWriter + kBase;

  TempDir tmp("a2-mixed");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }
  const std::string path = tmp.path();

  Options opt;
  opt.memtable_size = 256 * 1024;
  opt.write_buffer_size = 32 * 1024;
  opt.max_sstables = 8;

  auto db = KV::Open(path, opt);
  A2_CHECK(r, db != nullptr);
  if (!db) {
    Finish(&r, t0);
    return r;
  }
  for (int i = 0; i < kBase; ++i) {
    A2_CHECK(r, db->Put(BaseKey(i), BaseValue(i)));
  }

  // 每个写线程独占 key 前缀，写成功条目留到重开后逐条校验（无覆盖歧义）。
  std::vector<std::vector<std::pair<std::string, std::string>>> written(
      kWriters);
  std::atomic<int> write_ok{0};
  std::atomic<int> write_other_errors{0};
  std::atomic<bool> readers_stop{false};
  std::atomic<long> read_count{0};
  std::atomic<long> read_hits{0};
  std::atomic<int> read_errors{0};

  std::vector<std::thread> writers;
  writers.reserve(kWriters);
  for (int t = 0; t < kWriters; ++t) {
    writers.emplace_back([&, t] {
      std::vector<std::pair<std::string, std::string>> mine;
      mine.reserve(kPerWriter);
      for (int i = 0; i < kPerWriter; ++i) {
        std::string key = MixedWriteKey(t, i);
        std::string value = MixedValueFor(key, i);
        if (db->Put(key, value)) {
          mine.emplace_back(key, value);
          write_ok.fetch_add(1, std::memory_order_relaxed);
        } else {
          const std::string err = db->LastError();
          if (err.find("closed") == std::string::npos) {
            write_other_errors.fetch_add(1, std::memory_order_relaxed);
          }
          break;
        }
        if (i % 100 == 99) {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      }
      written[t] = std::move(mine);
    });
  }

  std::vector<std::thread> readers;
  readers.reserve(2);
  for (int t = 0; t < 2; ++t) {
    readers.emplace_back([&, t] {
      std::mt19937_64 rng(7000 + t);
      while (!readers_stop.load(std::memory_order_relaxed)) {
        std::string key;
        if ((rng() & 1) != 0) {
          key = BaseKey(static_cast<int>(rng() % kBase));
        } else {
          key = MixedWriteKey(static_cast<int>(rng() % kWriters),
                              static_cast<int>(rng() % kPerWriter));
        }
        std::string got;
        if (db->Get(key, &got)) {
          read_hits.fetch_add(1, std::memory_order_relaxed);
          // 并发覆盖只会把 value 换成同一 key 的另一代，前缀必须自洽；
          // 读到别 key 的值或撕裂内容都算错误。
          const std::string prefix = "v|" + key + "|";
          if (got.rfind(prefix, 0) != 0) {
            read_errors.fetch_add(1, std::memory_order_relaxed);
          }
        }
        read_count.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
    });
  }

  // 让并发窗口稳定覆盖到 Close：150ms 时 6 个写线程仍各剩约 1/3 未写。
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  db->Close();  // 中途关闭：后续 Put 必须失败，读必须返回 false

  readers_stop.store(true, std::memory_order_relaxed);
  for (auto& th : writers) {
    th.join();
  }
  for (auto& th : readers) {
    th.join();
  }

  A2_CHECK(r, write_ok.load() > 0);
  A2_CHECK(r, write_other_errors.load() == 0);
  A2_CHECK(r, read_errors.load() == 0);
  A2_CHECK(r, read_count.load() > 0);
  A2_CHECK(r, read_hits.load() > 0);
  A2_CHECK(r, write_ok.load() <= kWriters * kPerWriter);

  // 重开：Close 前返回 true 的写必须全部持久化；基线也必须完整。
  db.reset();
  db = KV::Open(path, opt);
  A2_CHECK(r, db != nullptr);
  if (db) {
    int base_found = 0;
    for (int i = 0; i < kBase; ++i) {
      std::string got;
      if (db->Get(BaseKey(i), &got) && got == BaseValue(i)) {
        ++base_found;
      }
    }
    A2_CHECK(r, base_found == kBase);

    std::size_t verified = 0;
    for (int t = 0; t < kWriters; ++t) {
      for (const auto& entry : written[t]) {
        std::string got;
        const bool found = db->Get(entry.first, &got);
        A2_CHECK(r, found);
        if (found) {
          A2_CHECK(r, got == entry.second);
          ++verified;
        }
      }
    }
    A2_CHECK(r, verified == static_cast<std::size_t>(write_ok.load()));
  }

  std::printf(
      "[A2] %s detail: write_ok=%d read_ops=%ld hits=%ld read_err=%d "
      "write_err=%d\n",
      r.name, write_ok.load(), read_count.load(), read_hits.load(),
      read_errors.load(), write_other_errors.load());

  // ---- 阶段 E：部分失败之「磁盘满」（单文件写上限，走 WAL 的 EFBIG 分支）----
  db.reset();
  Options fault_opt = opt;
  // 8MiB memtable：保证限额窗口内不会先触发 SST 刷盘（否则失败会变成
  // sstable build failed，测不到 WAL 路径）。
  fault_opt.memtable_size = 8u << 20;
  fault_opt.write_buffer_size = 32 * 1024;
  db = KV::Open(path, fault_opt);
  A2_CHECK(r, db != nullptr);
  if (db) {
    constexpr int kAck = 200;
    for (int i = 0; i < kAck; ++i) {
      A2_CHECK(r, db->Put("ack/" + std::to_string(i), std::string(1024, 'o')));
    }

    RlimitGuard rlimit_guard;
    SigxfszGuard sigxfsz_guard;
    const bool limited = rlimit_guard.Set(512 * 1024) && sigxfsz_guard.Ignore();
    A2_CHECK(r, limited);
    int first_fail = -1;
    if (limited) {
      for (int i = 0; i < 4000; ++i) {
        if (!db->Put("fill/" + std::to_string(i), std::string(4096, 'f'))) {
          first_fail = i;
          break;
        }
      }
    }
    A2_CHECK(r, first_fail >= 0);
    if (first_fail >= 0) {
      const std::string err = db->LastError();
      A2_CHECK(r, err.find("wal") != std::string::npos);
      A2_CHECK(r, !db->ok());
    }
    rlimit_guard.Restore();
    sigxfsz_guard.Restore();

    // 部分失败不能影响已确认数据；解除限制后引擎应能自愈继续写。
    int ack_found = 0;
    for (int i = 0; i < kAck; ++i) {
      std::string got;
      if (db->Get("ack/" + std::to_string(i), &got) && got.size() == 1024) {
        ++ack_found;
      }
    }
    A2_CHECK(r, ack_found == kAck);
    A2_CHECK(r, db->Put("after/limit", "recovered"));

    db->Close();
    db.reset();
    db = KV::Open(path, opt);
    A2_CHECK(r, db != nullptr);
    if (db) {
      int ack_after = 0;
      for (int i = 0; i < kAck; ++i) {
        std::string got;
        if (db->Get("ack/" + std::to_string(i), &got) && got.size() == 1024) {
          ++ack_after;
        }
      }
      A2_CHECK(r, ack_after == kAck);
      std::string got;
      A2_CHECK(r, db->Get("after/limit", &got) && got == "recovered");
    }
  }

  // ---- 阶段 F：部分失败之「只读目录」----
  const std::string ro_dir = path + "/ro-dir";
  const bool ro_created = ::mkdir(ro_dir.c_str(), 0755) == 0;
  A2_CHECK(r, ro_created);
  if (ro_created) {
    ::chmod(ro_dir.c_str(), 0555);
    if (::geteuid() == 0) {
      std::printf("[A2] %s read-only-dir SKIP: root 下 chmod 不阻止写入\n",
                  r.name);
    } else {
      auto blocked = KV::Open(ro_dir + "/db", opt);
      A2_CHECK(r, blocked == nullptr);
      if (blocked) {
        blocked.reset();
      }
    }
    ::chmod(ro_dir.c_str(), 0755);
  }

  db.reset();
  Finish(&r, t0);
  return r;
}

}  // namespace kv_a2
}  // namespace go2cpp_test

#endif  // !defined(_WIN32)

#endif  // GO2CPP_TESTS_STORAGE_KV_STRESS_CONCURRENT_HPP_
