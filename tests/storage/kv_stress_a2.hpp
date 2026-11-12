// Copyright 2026 Go2Cpp Authors. All rights reserved.
//
// A2 测试增强（大任务 1）：大数据量压测 / 随机数据压力 / 三场景真实形态。
//
// 约束：
//   * 只读实现（src/storage/*.cpp 不可改），本文件只调用公开 KV API。
//   * 规模由 GO2CPP_TEST_SCALE 控制：默认跑满（项 1 = 100 万次混合迭代，
//     项 2 = 10 万次随机操作）；设置正整数则取 min(默认, 该值)，CI 可降到
//     2 万级。非法值/0 视为未设置。
//   * 单用例硬上限 60s：超时本身记为一条失败并打印，不让「跑不完」被当成
//     通过。
//   * 随机用例固定种子（GO2CPP_TEST_SEED 可覆盖），失败行打印种子与
//     文件:行，便于复现。
//
// 用法（由 tests/storage/kv_test.cpp 调用）：
//   auto r = go2cpp_test::kv_a2::RunBigDataMixed();
//   checks_total += r.checks; failures_total += r.failures;
#ifndef GO2CPP_TESTS_STORAGE_KV_STRESS_A2_HPP_
#define GO2CPP_TESTS_STORAGE_KV_STRESS_A2_HPP_

#include "go2cpp/storage/kv.hpp"

// P1-3 需要直接构造 v1/v2 格式段来验证 footer 的 logical_seq（测试不能引用
// sstable.cpp 的匿名命名空间常量，格式细节见该文件:40-44 与:348-357）。
#include "../../src/storage/sstable.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "../common/temp_dir.hpp"

namespace go2cpp_test {
namespace kv_a2 {

using go2cpp::storage::KV;
using go2cpp::storage::Options;
using go2cpp::storage::Stats;

using Clock = std::chrono::steady_clock;

// 环境变量里的正整数；未设置/解析失败/0 时返回 fallback。
inline std::uint64_t EnvU64(const char* name, std::uint64_t fallback) {
  const char* raw = std::getenv(name);
  if (raw == nullptr || raw[0] == '\0') {
    return fallback;
  }
  char* end = nullptr;
  const unsigned long long value = std::strtoull(raw, &end, 10);
  if (end == raw || value == 0) {
    return fallback;
  }
  return static_cast<std::uint64_t>(value);
}

// 默认规模 -> 实际规模：GO2CPP_TEST_SCALE 只降不升，避免 CI 误放大。
inline std::uint64_t Scale(std::uint64_t full) {
  const std::uint64_t cap = EnvU64("GO2CPP_TEST_SCALE", 0);
  return cap == 0 ? full : std::min<std::uint64_t>(full, cap);
}

inline std::uint64_t SeedFromEnv() {
  return EnvU64("GO2CPP_TEST_SEED", 20261112ull);
}

// 单个用例的检查器与结果。失败逐条打印最多 20 条（百万级检查失败时不刷爆
// 日志），但计数始终完整。
struct Result {
  const char* name = "unnamed";
  std::uint64_t ops = 0;
  std::uint64_t seed = 0;
  int checks = 0;
  int failures = 0;
  int printed = 0;
  double elapsed_ms = 0.0;

  void Check(bool ok, const char* expr, const char* file, int line) {
    ++checks;
    if (ok) {
      return;
    }
    ++failures;
    if (printed < 20) {
      std::fprintf(stderr, "FAIL [A2/%s] %s:%d: %s (seed=%llu)\n", name, file,
                   line, expr, static_cast<unsigned long long>(seed));
      ++printed;
    } else if (printed == 20) {
      std::fprintf(stderr,
                   "FAIL [A2/%s] 失败超过 20 条，后续只计数不打印\n", name);
      ++printed;
    }
  }

  void Report() const {
    std::printf(
        "[A2] %-34s ops=%-9llu checks=%-9d fail=%-4d elapsed_ms=%-9.1f",
        name, static_cast<unsigned long long>(ops), checks, failures,
        elapsed_ms);
    if (seed != 0) {
      std::printf(" seed=%llu", static_cast<unsigned long long>(seed));
    }
    std::printf("\n");
    std::fflush(stdout);
  }
};

#define A2_CHECK(r, cond) (r).Check((cond), #cond, __FILE__, __LINE__)

inline void Finish(Result* r, Clock::time_point t0, double limit_ms = 60000.0) {
  r->elapsed_ms =
      std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  // 60s 硬上限：超时算失败并明确打印（任务要求「超时算失败」）。
  A2_CHECK(*r, r->elapsed_ms <= limit_ms);
  r->Report();
}

inline void FillRandomBytes(std::mt19937_64* rng, std::string* out,
                            std::size_t len) {
  out->resize(len);
  std::size_t i = 0;
  while (i + sizeof(std::uint64_t) <= len) {
    const std::uint64_t v = (*rng)();
    std::memcpy(out->data() + i, &v, sizeof(v));
    i += sizeof(v);
  }
  if (i < len) {
    const std::uint64_t v = (*rng)();
    std::memcpy(out->data() + i, &v, len - i);
  }
}

// ---------------------------------------------------------------------------
// 项 1：大数据量压测 —— 100 万次 Put/Get/Delete 混合迭代
//
// 形态：key 空间 = n/2，随机打散访问；每 10 次迭代 = 6 Put + 3 Get + 1
// Delete，本地哈希表做逐条模型比对（Get 必须与最后一次成功写一致）。
// 末尾 Flush + 重开，对全部存活 key 做持久化全量校验。
// ---------------------------------------------------------------------------

inline int FormatBigKey(char* buf, std::uint64_t id) {
  return std::snprintf(buf, 32, "key-%012llu",
                       static_cast<unsigned long long>(id));
}

inline int FormatBigValue(char* buf, std::uint64_t seq) {
  return std::snprintf(buf, 64,
                       "val-%012llu-0123456789abcdef0123456789abcdef",
                       static_cast<unsigned long long>(seq));
}

inline Result RunBigDataMixed() {
  Result r;
  r.name = "bigdata_mixed_1e6";
  const Clock::time_point t0 = Clock::now();
  const std::uint64_t n = Scale(1000000);
  r.ops = n;
  TempDir tmp("a2-big");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }

  Options opt;
  opt.memtable_size = 1u << 20;  // 1MiB：约 60 次刷盘 + compaction
  opt.max_sstables = 4;
  opt.block_size = 4096;

  const std::uint64_t key_space = n / 2 + 1;

  {
    auto db = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db != nullptr);
    if (!db) {
      Finish(&r, t0);
      return r;
    }

    std::unordered_map<std::uint64_t, std::uint64_t> model;
    model.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(key_space, 1u << 20)));

    std::uint64_t mix = 0x9E3779B97F4A7C15ull;
    for (std::uint64_t i = 0; i < n; ++i) {
      mix ^= mix << 13;
      mix ^= mix >> 7;
      mix ^= mix << 17;
      const std::uint64_t id = mix % key_space;
      const std::uint64_t kind = i % 10;
      char key[32];
      char val[64];
      const int klen = FormatBigKey(key, id);
      if (kind < 6) {
        const int vlen = FormatBigValue(val, i);
        const bool ok = db->Put(std::string_view(key, klen),
                                std::string_view(val, vlen));
        A2_CHECK(r, ok);
        if (ok) {
          model[id] = i;
        }
      } else if (kind < 9) {
        std::string got;
        const bool found = db->Get(std::string_view(key, klen), &got);
        const auto it = model.find(id);
        const bool expect = it != model.end();
        A2_CHECK(r, found == expect);
        if (expect) {
          const int vlen = FormatBigValue(val, it->second);
          A2_CHECK(r, std::string_view(got) == std::string_view(val, vlen));
        }
      } else {
        const bool ok = db->Delete(std::string_view(key, klen));
        A2_CHECK(r, ok);
        if (ok) {
          model.erase(id);
        }
      }
    }

    db->Flush();
    A2_CHECK(r, db->GetStats().memtable_flushes >= 1);
    db.reset();

    // 重开：对全部存活 key 做全量持久化校验（不是抽样）。
    auto db2 = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db2 != nullptr);
    if (db2) {
      std::size_t verified = 0;
      for (const auto& entry : model) {
        char key[32];
        char val[64];
        const int klen = FormatBigKey(key, entry.first);
        const int vlen = FormatBigValue(val, entry.second);
        std::string got;
        const bool found = db2->Get(std::string_view(key, klen), &got);
        A2_CHECK(r, found);
        if (found) {
          A2_CHECK(r, std::string_view(got) == std::string_view(val, vlen));
          ++verified;
        }
      }
      A2_CHECK(r, verified == model.size());
      A2_CHECK(r, db2->GetStats().sstable_count >= 1);
      db2.reset();
    }
  }

  Finish(&r, t0);
  return r;
}

// ---------------------------------------------------------------------------
// 项 2：随机数据压力 —— 10 万次随机长度/随机内容/随机操作
//
// key 长度 1..128、value 长度 1..1024，内容全随机字节（含 '\0'，验证二进制
// 安全）；操作序列 50% Put / 30% Get / 20% Delete，每条 Get 都与模型比对；
// 每 1 万次抽样 200 条（模型内 + 随机 key）。固定种子，失败打印种子。
// ---------------------------------------------------------------------------

inline Result RunRandomOperations() {
  Result r;
  r.name = "random_ops_100k";
  const Clock::time_point t0 = Clock::now();
  r.seed = SeedFromEnv();
  std::mt19937_64 rng(r.seed);
  const std::uint64_t n = Scale(100000);
  r.ops = n;
  const std::uint64_t kMaxKey = 128;
  const std::uint64_t kMaxValue = 1024;

  TempDir tmp("a2-rand");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }

  Options opt;
  opt.memtable_size = 256 * 1024;
  opt.block_size = 1024;
  opt.max_sstables = 4;

  auto db = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db != nullptr);
  if (!db) {
    Finish(&r, t0);
    return r;
  }

  std::unordered_map<std::string, std::string> model;
  model.reserve(static_cast<std::size_t>(n));
  std::vector<std::string> live;
  live.reserve(static_cast<std::size_t>(n));

  for (std::uint64_t i = 0; i < n; ++i) {
    const std::uint64_t op = rng() % 100;
    std::string key;
    if (!live.empty() && (rng() % 100) < 70) {
      key = live[static_cast<std::size_t>(rng() % live.size())];
    } else {
      FillRandomBytes(&rng, &key,
                      static_cast<std::size_t>(1 + rng() % kMaxKey));
    }

    if (op < 50) {
      std::string value;
      FillRandomBytes(&rng, &value,
                      static_cast<std::size_t>(1 + rng() % kMaxValue));
      const bool ok = db->Put(key, value);
      A2_CHECK(r, ok);
      if (ok) {
        if (model.find(key) == model.end()) {
          live.push_back(key);
        }
        model[key] = value;
      }
    } else if (op < 80) {
      std::string got;
      const bool found = db->Get(key, &got);
      const auto it = model.find(key);
      const bool expect = it != model.end();
      A2_CHECK(r, found == expect);
      if (expect) {
        A2_CHECK(r, found && got == it->second);
      }
    } else {
      const bool ok = db->Delete(key);
      A2_CHECK(r, ok);
      if (ok) {
        model.erase(key);
      }
    }

    if ((i + 1) % 10000 == 0) {
      // 抽样 A：模型内的 key 必须读回最新值。
      for (int s = 0; s < 100 && !model.empty(); ++s) {
        auto it = model.begin();
        std::advance(it, static_cast<long>(rng() % model.size()));
        std::string got;
        const bool found = db->Get(it->first, &got);
        A2_CHECK(r, found && got == it->second);
      }
      // 抽样 B：随机 key，用模型判断命中/未命中（随机 key 可能恰好存在）。
      for (int s = 0; s < 100; ++s) {
        std::string k;
        FillRandomBytes(&rng, &k, static_cast<std::size_t>(1 + rng() % kMaxKey));
        std::string got;
        const bool found = db->Get(k, &got);
        const auto it = model.find(k);
        A2_CHECK(r, found == (it != model.end()));
        if (it != model.end()) {
          A2_CHECK(r, got == it->second);
        }
      }
      if ((i + 1) % 50000 == 0) {
        db->Flush();  // 覆盖跨 flush/compaction 的随机读写
      }
    }
  }

  db->Flush();
  A2_CHECK(r, db->GetStats().memtable_flushes >= 1);

  // 重开抽查：模型全量的 1/10（至少 1000 条）。
  std::vector<const std::string*> keys;
  keys.reserve(model.size());
  for (const auto& entry : model) {
    keys.push_back(&entry.first);
  }
  const std::size_t sample =
      std::max<std::size_t>(1000, model.size() / 10);
  db.reset();
  auto db2 = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db2 != nullptr);
  if (db2) {
    for (std::size_t s = 0; s < sample && !keys.empty(); ++s) {
      const std::string& k = *keys[static_cast<std::size_t>(rng() % keys.size())];
      const auto it = model.find(k);
      std::string got;
      const bool found = db2->Get(k, &got);
      A2_CHECK(r, found == (it != model.end()));
      if (it != model.end()) {
        A2_CHECK(r, got == it->second);
      }
    }
    db2.reset();
  }

  Finish(&r, t0);
  return r;
}

// ---------------------------------------------------------------------------
// 项 3 场景 ①：嵌入式小 DB（配置/会话状态）——重开 + 掉电恢复
//
// 真实形态：小 value、小 memtable、sync_writes=true（确认即落盘）；每轮由
// 子进程写入后 `_exit`（不走 Close/析构 = 掉电），父进程重开校验全部已确认
// 写；最后再来一轮 SIGKILL。父子进程共享同一目录，不共享内存。
// ---------------------------------------------------------------------------

#if !defined(_WIN32)
inline std::string CfgKey(int round, int i) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "cfg/r%02d/item-%04d", round, i);
  return std::string(buf);
}

inline std::string CfgValue(int round, int i) {
  const std::uint32_t mix = static_cast<std::uint32_t>(
      (static_cast<std::uint32_t>(round) * 131u + static_cast<std::uint32_t>(i)) *
      2654435761u);
  char buf[80];
  std::snprintf(buf, sizeof(buf), "value/r%02d/%04d/%08x", round, i, mix);
  return std::string(buf);
}

inline Result RunEmbeddedSmallDb() {
  Result r;
  r.name = "scenario_embedded_small_db";
  const Clock::time_point t0 = Clock::now();
  const int kRounds = 3;
  const int kPerRound = 100;
  r.ops = static_cast<std::uint64_t>(kRounds * kPerRound) + 50;

  TempDir tmp("a2-embed");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }

  Options opt;
  opt.memtable_size = 16 * 1024;
  opt.max_sstables = 2;
  opt.sync_writes = true;  // 配置写入：返回 true 即已 fsync

  for (int round = 0; round < kRounds; ++round) {
    const pid_t pid = ::fork();
    A2_CHECK(r, pid >= 0);
    if (pid == 0) {
      auto db = KV::Open(tmp.path(), opt);
      if (!db) {
        ::_exit(2);
      }
      for (int i = 0; i < kPerRound; ++i) {
        if (!db->Put(CfgKey(round, i), CfgValue(round, i))) {
          ::_exit(3);
        }
      }
      ::_exit(0);  // 掉电：不 Close、不 Flush、不析构
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    A2_CHECK(r, WIFEXITED(status) && WEXITSTATUS(status) == 0);

    auto db = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db != nullptr);
    if (db) {
      for (int rr = 0; rr <= round; ++rr) {
        for (int i = 0; i < kPerRound; ++i) {
          std::string got;
          const bool found = db->Get(CfgKey(rr, i), &got);
          A2_CHECK(r, found);
          if (found) {
            A2_CHECK(r, got == CfgValue(rr, i));
          }
        }
      }
      db.reset();
    }
  }

  // 最后一轮：写入过程中 SIGKILL（比 _exit 更接近真实断电时序）。
  const pid_t pid = ::fork();
  A2_CHECK(r, pid >= 0);
  if (pid == 0) {
    auto db = KV::Open(tmp.path(), opt);
    if (!db) {
      ::_exit(2);
    }
    for (int i = 0; i < 50; ++i) {
      if (!db->Put(CfgKey(9, i), CfgValue(9, i))) {
        ::_exit(3);
      }
    }
    ::raise(SIGKILL);
    ::_exit(4);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  A2_CHECK(r, WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  {
    auto db = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db != nullptr);
    if (db) {
      int found_count = 0;
      for (int i = 0; i < 50; ++i) {
        std::string got;
        if (db->Get(CfgKey(9, i), &got) && got == CfgValue(9, i)) {
          ++found_count;
        }
      }
      A2_CHECK(r, found_count == 50);
      db.reset();
    }
  }

  Finish(&r, t0);
  return r;
}
#else
inline Result RunEmbeddedSmallDb() {
  Result r;
  r.name = "scenario_embedded_small_db";
  std::printf("[A2] %s SKIP: 需要 POSIX fork/信号（Windows 不适用）\n",
              r.name);
  return r;
}
#endif  // !defined(_WIN32)

// ---------------------------------------------------------------------------
// 项 3 场景 ②：写多读少的日志型（事件流）
//
// 真实形态：append-only 事件日志，key = 单调递增序号；每写 20 条读最近 5 条
// 窗口，每 1000 条随机回读一条旧事件。读:写 ≈ 1:4，验证尾部读与旧记录读；
// Close 重开后校验最后 1000 条 + 500 条随机旧记录。
// ---------------------------------------------------------------------------

inline int FormatLogKey(char* buf, std::uint64_t seq) {
  return std::snprintf(buf, 32, "log/%012llu",
                       static_cast<unsigned long long>(seq));
}

inline std::string LogPayload(std::uint64_t seq) {
  char head[32];
  const int head_len = std::snprintf(head, sizeof(head), "ev-%012llu|",
                                     static_cast<unsigned long long>(seq));
  std::string out(head, static_cast<std::size_t>(head_len));
  out.resize(128);
  std::uint64_t x = seq * 0x9E3779B97F4A7C15ull + 1;
  for (std::size_t i = static_cast<std::size_t>(head_len); i < out.size(); ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    out[i] = static_cast<char>('a' + (x % 26));
  }
  return out;
}

inline Result RunAppendLogScenario() {
  Result r;
  r.name = "scenario_append_log";
  const Clock::time_point t0 = Clock::now();
  const std::uint64_t n = Scale(200000);
  r.ops = n;

  TempDir tmp("a2-log");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }

  Options opt;
  opt.memtable_size = 512 * 1024;
  opt.max_sstables = 8;
  opt.block_size = 4096;

  auto db = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db != nullptr);
  if (!db) {
    Finish(&r, t0);
    return r;
  }

  char kbuf[32];
  std::uint64_t x = 88172645463325252ull;
  std::uint64_t reads = 0;
  for (std::uint64_t seq = 0; seq < n; ++seq) {
    const int klen = FormatLogKey(kbuf, seq);
    A2_CHECK(r, db->Put(std::string_view(kbuf, klen), LogPayload(seq)));
    if (seq >= 4 && seq % 20 == 19) {
      for (std::uint64_t s = seq - 4; s <= seq; ++s) {
        const int kl = FormatLogKey(kbuf, s);
        std::string got;
        const bool found = db->Get(std::string_view(kbuf, kl), &got);
        A2_CHECK(r, found && got == LogPayload(s));
        ++reads;
      }
    }
    if (seq > 1000 && seq % 1000 == 999) {
      x ^= x << 13;
      x ^= x >> 7;
      x ^= x << 17;
      const std::uint64_t old = x % (seq - 1000);
      const int kl = FormatLogKey(kbuf, old);
      std::string got;
      const bool found = db->Get(std::string_view(kbuf, kl), &got);
      A2_CHECK(r, found && got == LogPayload(old));
      ++reads;
    }
  }
  A2_CHECK(r, reads > 0);
  const Stats st = db->GetStats();
  A2_CHECK(r, st.puts == n);
  A2_CHECK(r, st.memtable_flushes >= 1);

  db->Close();
  auto db2 = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db2 != nullptr);
  if (db2) {
    const std::uint64_t tail_start = n >= 1000 ? n - 1000 : 0;
    for (std::uint64_t s = tail_start; s < n; ++s) {
      const int kl = FormatLogKey(kbuf, s);
      std::string got;
      A2_CHECK(r, db2->Get(std::string_view(kbuf, kl), &got) &&
                       got == LogPayload(s));
    }
    for (int t = 0; t < 500; ++t) {
      x ^= x << 13;
      x ^= x >> 7;
      x ^= x << 17;
      const std::uint64_t s = x % n;
      const int kl = FormatLogKey(kbuf, s);
      std::string got;
      A2_CHECK(r, db2->Get(std::string_view(kbuf, kl), &got) &&
                       got == LogPayload(s));
    }
    db2.reset();
  }

  Finish(&r, t0);
  return r;
}

// ---------------------------------------------------------------------------
// 项 3 场景 ③：读多写少的缓存型（命中去重 + Bloom 负数）
//
// 真实形态：90% 读 / 10% 写；热区（key_space/2）预填，20% 读落在从未写过的
// 冷区，以触发 SST 的 Bloom 负判定。校验每次 Get 与模型一致，并断言
// bloom_negatives 增长（说明读路径真的经过 Bloom 过滤）。
// ---------------------------------------------------------------------------

inline int FormatCacheKey(char* buf, std::uint64_t id) {
  return std::snprintf(buf, 32, "cache/%012llu",
                       static_cast<unsigned long long>(id));
}

inline std::string CacheValue(std::uint64_t id, std::uint64_t gen) {
  char buf[96];
  std::snprintf(buf, sizeof(buf),
                "v|%012llu|%llu|0123456789abcdef0123456789abcdef",
                static_cast<unsigned long long>(id),
                static_cast<unsigned long long>(gen));
  return std::string(buf);
}

inline Result RunReadHeavyCacheScenario() {
  Result r;
  r.name = "scenario_read_heavy_cache";
  const Clock::time_point t0 = Clock::now();
  const std::uint64_t key_space = Scale(100000);
  const std::uint64_t hot = std::max<std::uint64_t>(key_space / 2, 1);
  const std::uint64_t n = Scale(100000);
  r.ops = n + hot;

  TempDir tmp("a2-cache");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    Finish(&r, t0);
    return r;
  }

  Options opt;
  opt.memtable_size = 128 * 1024;  // 强制刷盘，让 Bloom 真正参与读路径
  opt.max_sstables = 4;
  opt.block_size = 4096;
  opt.bloom_bits_per_key = 10;

  auto db = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db != nullptr);
  if (!db) {
    Finish(&r, t0);
    return r;
  }

  char kbuf[32];
  std::unordered_map<std::uint64_t, std::uint64_t> gen;
  gen.reserve(static_cast<std::size_t>(hot * 2));

  for (std::uint64_t id = 0; id < hot; ++id) {
    const int klen = FormatCacheKey(kbuf, id);
    A2_CHECK(r, db->Put(std::string_view(kbuf, klen), CacheValue(id, 0)));
    gen[id] = 0;
  }

  // 先做一批冷区未命中读，确保 Bloom 负数统计被触发（冷 key 从未写过）。
  for (std::uint64_t id = hot; id < hot + 2000; ++id) {
    const int klen = FormatCacheKey(kbuf, id);
    std::string got;
    A2_CHECK(r, !db->Get(std::string_view(kbuf, klen), &got));
  }
  const Stats pre = db->GetStats();
  A2_CHECK(r, pre.sstable_count >= 1);
  A2_CHECK(r, pre.bloom_negatives > 0);

  std::uint64_t x = 0x243F6A8885A308D3ull;
  std::uint64_t read_ops = 0;
  std::uint64_t hits = 0;
  for (std::uint64_t i = 0; i < n; ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    const std::uint64_t roll = x % 100;
    const std::uint64_t id = (x ^ (x >> 31)) % key_space;
    const int klen = FormatCacheKey(kbuf, id);
    if (roll < 90) {
      std::string got;
      const bool found = db->Get(std::string_view(kbuf, klen), &got);
      const auto it = gen.find(id);
      const bool expect = it != gen.end();
      A2_CHECK(r, found == expect);
      if (expect) {
        A2_CHECK(r, found && got == CacheValue(id, it->second));
      }
      ++read_ops;
      if (found) {
        ++hits;
      }
    } else {
      const std::uint64_t next = gen.count(id) != 0 ? gen[id] + 1 : 1;
      const bool ok = db->Put(std::string_view(kbuf, klen), CacheValue(id, next));
      A2_CHECK(r, ok);
      if (ok) {
        gen[id] = next;
      }
    }
    if ((i + 1) % 20000 == 0) {
      const Stats st = db->GetStats();
      A2_CHECK(r, st.sstable_count >= 1);
      A2_CHECK(r, st.bloom_negatives > 0);
    }
  }
  A2_CHECK(r, read_ops >= n * 8 / 10);
  A2_CHECK(r, hits > 0);

  // 重开抽查 2000 个模型 key（不重复）。
  std::vector<const std::uint64_t*> ids;
  ids.reserve(gen.size());
  for (const auto& entry : gen) {
    ids.push_back(&entry.first);
  }
  db->Flush();
  db.reset();
  auto db2 = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db2 != nullptr);
  if (db2) {
    for (int t = 0; t < 2000 && !ids.empty(); ++t) {
      x ^= x << 13;
      x ^= x >> 7;
      x ^= x << 17;
      const std::uint64_t id = *ids[static_cast<std::size_t>(x % ids.size())];
      const auto it = gen.find(id);
      const int kl = FormatCacheKey(kbuf, id);
      std::string got;
      const bool found = db2->Get(std::string_view(kbuf, kl), &got);
      A2_CHECK(r, found == (it != gen.end()));
      if (it != gen.end()) {
        A2_CHECK(r, got == CacheValue(id, it->second));
      }
    }
    db2.reset();
  }

  Finish(&r, t0);
  return r;
}

// 串行三项的总入口，返回每个用例的结果（调用方汇总 checks）。
inline std::vector<Result> RunSerialScenarios() {
  std::vector<Result> out;
  out.push_back(RunBigDataMixed());
  out.push_back(RunRandomOperations());
  out.push_back(RunEmbeddedSmallDb());
  out.push_back(RunAppendLogScenario());
  out.push_back(RunReadHeavyCacheScenario());
  return out;
}

// ===========================================================================
// P1-3：logical_seq 零回归（2026-11-12 追加，覆盖 a2ce1ac 的 P0）
//
// 背景：compaction 输出段的文件号最大，但它在逻辑上不一定最新。修复前
// Recover 按文件号降序装载，重开后旧值/墓碑会遮蔽新值（5000 key × 3 版本、
// max_sstables=4 时实测 2713 个旧值）。修复内容：footer v2 追加 logical_seq、
// Flush 分配递增序号、compaction 输出继承 inputs[0] 的序号、Recover 按
// logical_seq 降序（同序号回退文件号）。
//
// 本段直接按 src/storage/sstable.cpp:40-44 的格式手写段文件：
//   v1 footer 48B：magic("GO2OPVK1") index_off index_size bloom_off
//                  bloom_size num_entries
//   v2 footer 56B：v1 之后追加 8B logical_seq，magic("GO2OPVK2")
// 三个用例分别覆盖：v1/v2 混存、compaction 后重开、同 logical_seq 回退文件号。
// GO2CPP_TEST_SCALE 只缩小用例 2 的 key 数（默认满额 5000）；失败逐条打印
// key/期望值/实际值（每用例最多 20 条明细，计数完整）。
// ===========================================================================
namespace p13 {

// 与 src/storage/sstable.cpp:40-44 的匿名命名空间常量逐字节一致。测试无法
// 引用它们，只能复刻；格式一改（magic/尺寸/字段位置）这里会先红，起到哨兵作用。
constexpr std::uint64_t kV1Magic = 0x314B5650324F4F47ull;  // "GO2OPVK1"
constexpr std::uint64_t kV2Magic = 0x324B5650324F4F47ull;  // "GO2OPVK2"
constexpr std::size_t kFooterV1 = 48;
constexpr std::size_t kFooterV2 = 56;

namespace st_internal = go2cpp::storage::internal;
using go2cpp::storage::SSTable;
using go2cpp::storage::SSTableBuilder;

inline std::string Key(std::uint64_t i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "p13-key-%08llu",
                static_cast<unsigned long long>(i));
  return std::string(buf);
}

inline std::string Value(std::uint64_t i, int version) {
  char buf[48];
  std::snprintf(buf, sizeof(buf), "p13-v%d-%08llu", version,
                static_cast<unsigned long long>(i));
  return std::string(buf);
}

// 用生产 builder 写一个 v2 段。调用方保证 key 递增。
inline bool BuildSst(
    const std::string& path, std::uint64_t logical_seq,
    const std::vector<std::pair<std::string, std::string>>& kvs,
    const Options& opt) {
  SSTableBuilder builder(opt, path, logical_seq);
  if (!builder.Open()) {
    return false;
  }
  for (const auto& kv : kvs) {
    if (!builder.Add(kv.first, st_internal::ValueType::kValue, kv.second)) {
      return false;
    }
  }
  return builder.Finish();
}

// 把刚写出的 v2 段降级为合法 v1 段：去掉尾部 8B logical_seq，把 footer 起始
// 的 magic 改回 kMagic。数据/索引/Bloom/其余 footer 字段不动，因此这就是
// 一个「logical_seq 缺省为 0」的旧格式段。
inline bool DowngradeToV1(const std::string& path, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *error = "open";
    return false;
  }
  std::string data((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  in.close();
  if (data.size() < kFooterV2) {
    *error = "file smaller than v2 footer";
    return false;
  }
  if (st_internal::DecodeFixed64(data.data() + data.size() - kFooterV2) !=
      kV2Magic) {
    *error = "v2 magic mismatch";
    return false;
  }
  data.resize(data.size() - 8);
  st_internal::EncodeFixed64(&data[data.size() - kFooterV1], kV1Magic);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    *error = "reopen for write";
    return false;
  }
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
  if (out.fail()) {
    *error = "write";
    return false;
  }
  return true;
}

inline void CheckSeq(Result* r, const char* what, std::uint64_t expected,
                     std::uint64_t actual) {
  ++r->checks;
  if (expected == actual) {
    return;
  }
  ++r->failures;
  if (r->printed < 20) {
    std::fprintf(stderr, "FAIL [P1-3/%s] %s expected=%llu actual=%llu\n",
                 r->name, what, static_cast<unsigned long long>(expected),
                 static_cast<unsigned long long>(actual));
    ++r->printed;
  }
}

// 单 key 比对：失败时打印「key、期望值、实际值」（任务要求的失败可见性）。
inline void CheckVal(Result* r, std::string_view key, std::string_view expected,
                     bool found, std::string_view actual) {
  ++r->checks;
  if (found && actual == expected) {
    return;
  }
  ++r->failures;
  if (r->printed < 20) {
    std::fprintf(stderr,
                 "FAIL [P1-3/%s] key=%.*s expected=%.*s actual=%s%.*s\n",
                 r->name, static_cast<int>(key.size()), key.data(),
                 static_cast<int>(expected.size()), expected.data(),
                 found ? "" : "<missing>", static_cast<int>(actual.size()),
                 actual.data());
    ++r->printed;
  }
}

inline void CheckGet(Result* r, const KV& db, std::string_view key,
                     std::string_view expected) {
  std::string actual;
  const bool found = db.Get(key, &actual);
  CheckVal(r, key, expected, found, actual);
}

inline void FinishP13(Result* r, Clock::time_point t0) {
  r->elapsed_ms =
      std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  ++r->checks;
  if (r->elapsed_ms > 60000.0) {
    ++r->failures;
    std::fprintf(stderr, "FAIL [P1-3/%s] timeout %.1fms > 60000ms\n", r->name,
                 r->elapsed_ms);
  }
  std::printf("[P1-3] %-30s ops=%-8llu checks=%-8d fail=%-3d elapsed_ms=%.1f\n",
              r->name, static_cast<unsigned long long>(r->ops), r->checks,
              r->failures, r->elapsed_ms);
  std::fflush(stdout);
}

// 用例 1：v1/v2 混存。v1 段文件号最大（9）但 logical_seq 缺省 0；v2 段文件号
// 小（2）但 logical_seq=5。恢复必须按 logical_seq 选 v2 的新值；若按文件号
// 排序，会先读到 v1 的旧值（这就是修复前 P0 的机制）。
inline Result RunMixedV1V2() {
  Result r;
  r.name = "mixed_v1v2";
  const Clock::time_point t0 = Clock::now();
  TempDir tmp("p13-mixed");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    FinishP13(&r, t0);
    return r;
  }

  Options opt;
  opt.block_size = 512;

  // 先建库并 Close 一次，模拟「已有库停库 → 手工放入段 → 重开」。
  {
    auto seed = KV::Open(tmp.path(), opt);
    A2_CHECK(r, seed != nullptr);
    if (seed) {
      seed->Close();
    }
  }

  const std::string v1_path = tmp.file("000009.sst");
  const std::string v2_path = tmp.file("000002.sst");
  bool built = BuildSst(v1_path, 777,
                        {{"mix-a", "old-v1-a"}, {"mix-b", "old-v1-b"}}, opt);
  A2_CHECK(r, built);
  if (built) {
    built = BuildSst(v2_path, 5,
                     {{"mix-a", "new-v2-a"}, {"mix-b", "new-v2-b"}}, opt);
  }
  A2_CHECK(r, built);
  std::string downgrade_error;
  if (built) {
    built = DowngradeToV1(v1_path, &downgrade_error);
  }
  A2_CHECK(r, built);
  if (!built) {
    std::fprintf(stderr, "FAIL [P1-3/%s] setup failed: %s\n", r.name,
                 downgrade_error.c_str());
    FinishP13(&r, t0);
    return r;
  }

  // 段格式自检：v1 段必须被识别为 logical_seq=0，v2 段为 5；且 v1 段里确实
  // 是可读的旧值（否则「v2 胜出」可能只是碰巧读不到旧段）。
  auto v1_table = SSTable::Open(v1_path, opt);
  auto v2_table = SSTable::Open(v2_path, opt);
  CheckSeq(&r, "v1_segment_logical_seq", 0,
           v1_table ? v1_table->logical_seq()
                    : ~static_cast<std::uint64_t>(0));
  CheckSeq(&r, "v2_segment_logical_seq", 5,
           v2_table ? v2_table->logical_seq()
                    : ~static_cast<std::uint64_t>(0));
  std::string old_value;
  const bool old_readable =
      v1_table != nullptr &&
      v1_table->Get("mix-a", &old_value) == st_internal::Lookup::kFound &&
      old_value == "old-v1-a";
  A2_CHECK(r, old_readable);

  // Close→Open（重开恢复）。
  auto db = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db != nullptr);
  if (db) {
    CheckGet(&r, *db, "mix-a", "new-v2-a");
    CheckGet(&r, *db, "mix-b", "new-v2-b");
    db->Close();
  }
  db.reset();
  std::printf(
      "[P1-3] mixed_v1v2 段布局: 000009.sst(seq=0,old) vs 000002.sst(seq=5,new); "
      "期望重开读 new\n");
  FinishP13(&r, t0);
  return r;
}

// 用例 2：compaction 后重开。5000 key × 3 版本、max_sstables=4 强制多次
// compaction；Close→Open 后 5000 个 key 必须都等于第 3 版。修复前该场景
// 重开会出现约 2713 个旧值（同进程读却全对，故长期未被发现）。
inline Result RunCompactionReopen() {
  Result r;
  r.name = "compaction_reopen";
  const Clock::time_point t0 = Clock::now();
  TempDir tmp("p13-compact");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    FinishP13(&r, t0);
    return r;
  }

  const std::uint64_t keys = Scale(5000);
  r.ops = keys * 3;
  // 128KB 是 a2ce1ac 的复现参数：5000×3 时产生 7 次 flush / 3 次 compaction，
  // Close 触发的最后一次 compaction 恰好合并旧段，修复前 reopen_bad=2713。
  // 实测 32KB（段太多）时最后一次 compaction 合并的是最新段，反而不复现。
  // 缩小规模时同步收紧 memtable，保证仍有足够段数触发 compaction。
  const std::uint64_t approx_total = keys * 3 * 96;
  std::size_t memtable_size = 128 * 1024;
  while (memtable_size > 4096 && approx_total / memtable_size < 8) {
    memtable_size /= 2;
  }

  Options opt;
  opt.memtable_size = memtable_size;
  opt.block_size = 1024;
  opt.max_sstables = 4;
  opt.sstables_per_compaction = 2;

  std::uint64_t live_bad = 0;
  std::uint64_t reopen_bad = 0;
  std::uint64_t flushes = 0;
  std::uint64_t compactions = 0;
  {
    auto db = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db != nullptr);
    if (!db) {
      FinishP13(&r, t0);
      return r;
    }
    for (int version = 0; version < 3; ++version) {
      for (std::uint64_t i = 0; i < keys; ++i) {
        A2_CHECK(r, db->Put(Key(i), Value(i, version)));
      }
      // 刻意不在每轮末尾显式 Flush：剩余数据交给 Close 刷盘。修复前的 P0
      // 正是「最后一次 compaction 输出文件号最大但逻辑最旧」——每轮显式
      // Flush 会额外产生一个文件号更大的段，把段顺序钉成与文件号一致，
      // 反而掩盖 bug（实测显式 Flush 时清空 logical_seq 也不复现）。
    }
    const Stats stats = db->GetStats();
    flushes = stats.memtable_flushes;
    compactions = stats.compactions;
    A2_CHECK(r, flushes >= 3);
    A2_CHECK(r, compactions >= 1);  // 没有 compaction 本用例就失去意义

    // 同进程读（对照组）：修复前这里全对，bug 只在重开时暴露。
    for (std::uint64_t i = 0; i < keys; ++i) {
      const std::string expected = Value(i, 2);
      std::string actual;
      const bool found = db->Get(Key(i), &actual);
      if (!found || actual != expected) {
        ++live_bad;
      }
      CheckVal(&r, Key(i), expected, found, actual);
    }
    db->Close();
  }
  {
    auto db = KV::Open(tmp.path(), opt);
    A2_CHECK(r, db != nullptr);
    if (!db) {
      FinishP13(&r, t0);
      return r;
    }
    for (std::uint64_t i = 0; i < keys; ++i) {
      const std::string expected = Value(i, 2);
      std::string actual;
      const bool found = db->Get(Key(i), &actual);
      if (!found || actual != expected) {
        ++reopen_bad;
      }
      CheckVal(&r, Key(i), expected, found, actual);
    }
    // 主断言：重开后每个 key 都必须是最新版本。
    A2_CHECK(r, reopen_bad == 0);
    db.reset();
  }
  std::printf(
      "[P1-3] compaction_reopen keys=%llu versions=3 memtable=%llu flushes=%llu "
      "compactions=%llu live_bad=%llu reopen_bad=%llu\n",
      static_cast<unsigned long long>(keys),
      static_cast<unsigned long long>(memtable_size),
      static_cast<unsigned long long>(flushes),
      static_cast<unsigned long long>(compactions),
      static_cast<unsigned long long>(live_bad),
      static_cast<unsigned long long>(reopen_bad));
  FinishP13(&r, t0);
  return r;
}

// 用例 3：残留的同 logical_seq 旧段。两个段 logical_seq 都是 7，文件号 1/2；
// 恢复排序在序号相同时必须回退到「文件号大 = 更新」，取 2 号段的新值。
inline Result RunSameSeqFallback() {
  Result r;
  r.name = "same_seq_file_no_fallback";
  const Clock::time_point t0 = Clock::now();
  TempDir tmp("p13-sameseq");
  if (tmp.empty()) {
    A2_CHECK(r, false);
    FinishP13(&r, t0);
    return r;
  }
  Options opt;
  opt.block_size = 512;
  const std::uint64_t same_seq = 7;
  const std::string old_path = tmp.file("000001.sst");
  const std::string new_path = tmp.file("000002.sst");
  bool built = BuildSst(old_path, same_seq, {{"same-key", "old-seg"}}, opt);
  A2_CHECK(r, built);
  if (built) {
    built = BuildSst(new_path, same_seq, {{"same-key", "new-seg"}}, opt);
  }
  A2_CHECK(r, built);
  if (!built) {
    FinishP13(&r, t0);
    return r;
  }
  auto old_table = SSTable::Open(old_path, opt);
  auto new_table = SSTable::Open(new_path, opt);
  CheckSeq(&r, "old_segment_logical_seq", same_seq,
           old_table ? old_table->logical_seq()
                     : ~static_cast<std::uint64_t>(0));
  CheckSeq(&r, "new_segment_logical_seq", same_seq,
           new_table ? new_table->logical_seq()
                     : ~static_cast<std::uint64_t>(0));
  std::string old_value;
  const bool old_readable =
      old_table != nullptr &&
      old_table->Get("same-key", &old_value) == st_internal::Lookup::kFound &&
      old_value == "old-seg";
  A2_CHECK(r, old_readable);

  auto db = KV::Open(tmp.path(), opt);
  A2_CHECK(r, db != nullptr);
  if (db) {
    // 两段同 seq：按文件号回退，000002.sst（新）必须胜出。
    CheckGet(&r, *db, "same-key", "new-seg");
    db->Close();
  }
  db.reset();
  std::printf(
      "[P1-3] same_seq_fallback 两段 seq=7，文件号 1(old)/2(new)；期望重开读 "
      "new\n");
  FinishP13(&r, t0);
  return r;
}

}  // namespace p13

// 三个用例的串行入口（放在 p13 外，供 kv_test.cpp 像 A2 一样统一汇总 checks）。
inline std::vector<Result> RunLogicalSeqScenarios() {
  std::vector<Result> out;
  out.push_back(p13::RunMixedV1V2());
  out.push_back(p13::RunCompactionReopen());
  out.push_back(p13::RunSameSeqFallback());
  return out;
}

}  // namespace kv_a2
}  // namespace go2cpp_test

#endif  // GO2CPP_TESTS_STORAGE_KV_STRESS_A2_HPP_
