/**
 * @file bench_f14_ab.cpp
 * @brief F14 / flat_map / std::unordered_map 四档同进程 A/B（顺序 find + 公平 findshuf）。
 *
 * 口径与 container.md 既有专项一致，并针对本实验做了两点强化：
 * - 同一进程、同一时间窗口内**逐个实现**建表→测量→销毁，避免三张大表同时驻留
 *   互相挤占 L3（1M 档三表约 95 MB，会系统性污染后测者）；
 * - 每档 5 轮，每轮前读 /proc/loadavg，1 分钟均值 >= 1.5 时等待重试（最多 6 次）；
 * - `taskset -c 2` 绑核（由 run_f14_ab.sh 施加）；
 * - 每档自适应 reps，使每 case 约 40M 次 find；
 * - 顺序口径按插入序 0..n-1 访问；公平口径用固定种子 mt19937 洗牌后的 key 序。
 *
 * 输出：
 * - `R <round> <n> <mode> <impl> <ns>` 每轮原始值；
 * - `RESULT` 汇总表（5 轮中位 + CV%，ratio = impl/std）；
 * - `SPACE` 空间占用（size/bucket/估算字节/sizeof）。
 */
#include <folly/container/F14Map.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/flat_map.hpp"

namespace {

using K = std::uint64_t;
using V = std::uint64_t;

using F14 = folly::F14FastMap<K, V>;
using Flat = go2cpp::container::flat_map<K, V>;
using Std = std::unordered_map<K, V>;

constexpr int kRounds = 5;
constexpr std::uint32_t kSizes[] = {1'000, 10'000, 100'000, 1'000'000};
constexpr char const* kImpls[] = {"f14", "flat", "std"};
constexpr char const* kModes[] = {"find", "findshuf"};

volatile std::uint64_t g_sink = 0;

int RepsFor(std::uint32_t n) {
  int reps = static_cast<int>(40'000'000u / n);
  return std::max(4, std::min(20'000, reps));
}

template <typename Map>
void Build(Map& m, std::uint32_t n) {
  m.reserve(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    m[static_cast<K>(i)] = static_cast<V>(i) * 2 + 1;
  }
}

template <typename Map>
std::uint64_t Lookup(Map const& m, std::vector<std::uint32_t> const& order, int reps) {
  std::uint64_t sum = 0;
  for (int r = 0; r < reps; ++r) {
    for (std::uint32_t k : order) {
      auto it = m.find(static_cast<K>(k));
      sum += it->second;
    }
  }
  return sum;
}

double NowNs() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double, std::nano>(clock::now().time_since_epoch()).count();
}

double LoadAvg1() {
  double a = 0.0, b = 0.0, c = 0.0;
  if (std::FILE* f = std::fopen("/proc/loadavg", "r")) {
    if (std::fscanf(f, "%lf %lf %lf", &a, &b, &c) != 3) {
      a = 99.0;
    }
    std::fclose(f);
  }
  return a;
}

void WaitForLowLoad() {
  for (int i = 0; i < 6 && LoadAvg1() >= 1.5; ++i) {
    std::fprintf(stderr, "[load] %.2f >= 1.5, sleep 10s\n", LoadAvg1());
    std::this_thread::sleep_for(std::chrono::seconds(10));
  }
}

double Median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

double Cv(std::vector<double> const& v) {
  double mean = std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
  double var = 0.0;
  for (double x : v) {
    var += (x - mean) * (x - mean);
  }
  var /= static_cast<double>(v.size());
  return mean > 0.0 ? std::sqrt(var) / mean * 100.0 : 0.0;
}

struct Sample {
  std::vector<double> ns;
};

void PrintSpace(char const* impl, std::uint32_t n, std::size_t size, std::size_t bucket, std::size_t footprint, std::size_t obj_size) {
  std::printf(
      "SPACE n=%u impl=%s size=%zu bucket=%zu est_bytes=%zu sizeof=%zu\n", n, impl, size, bucket, footprint, obj_size);
  std::fflush(stdout);
}

void PrintSpaceImpl(F14 const& m, std::uint32_t n) {
  PrintSpace("f14", n, m.size(), m.bucket_count(), m.bucket_count() * 17, sizeof(F14));
}

void PrintSpaceImpl(Flat const& m, std::uint32_t n) {
  std::size_t const slots = static_cast<std::size_t>(m.capacity()) * 8 / 7;
  PrintSpace("flat", n, m.size(), slots, slots * 17, sizeof(Flat));
}

void PrintSpaceImpl(Std const& m, std::uint32_t n) {
  PrintSpace("std", n, m.size(), m.bucket_count(), m.bucket_count() * 8 + static_cast<std::size_t>(n) * 48, sizeof(Std));
}

} // namespace

int main() {
  std::printf("CONFIG rounds=%d sizes=1k,10k,100k,1M impls=f14,flat,std\n", kRounds);
  std::fflush(stdout);

  std::vector<Sample> samples(4 * 3 * 2);

  for (int round = 0; round < kRounds; ++round) {
    WaitForLowLoad();
    std::printf("LOAD round=%d avg=%.2f\n", round + 1, LoadAvg1());
    std::fflush(stdout);

    for (int si = 0; si < 4; ++si) {
      std::uint32_t const n = kSizes[si];
      std::vector<std::uint32_t> seq(n);
      std::iota(seq.begin(), seq.end(), 0);
      std::vector<std::uint32_t> shuf = seq;
      std::mt19937 rng(0x5EED1234u + n);
      std::shuffle(shuf.begin(), shuf.end(), rng);
      std::vector<std::uint32_t> const* orders[2] = {&seq, &shuf};
      int const reps = RepsFor(n);

      // 每轮轮转实现顺序（再叠加档位），均摊建表/预热顺序偏置。
      for (int oi = 0; oi < 3; ++oi) {
        int const impl = (oi + round + si) % 3;
        auto measure = [&](auto const& m) {
          for (int mi = 0; mi < 2; ++mi) {
            double const t0 = NowNs();
            std::uint64_t const sum = Lookup(m, *orders[mi], reps);
            double const t1 = NowNs();
            g_sink += sum;
            double const ns = (t1 - t0) / (static_cast<double>(reps) * n);
            samples[(si * 3 + impl) * 2 + mi].ns.push_back(ns);
            std::printf("R %d %u %s %s %.4f\n", round + 1, n, kModes[mi], kImpls[impl], ns);
            std::fflush(stdout);
          }
          PrintSpaceImpl(m, n);
        };
        switch (impl) {
          case 0: {
            F14 m;
            Build(m, n);
            measure(m);
            break;
          }
          case 1: {
            Flat m;
            Build(m, n);
            measure(m);
            break;
          }
          default: {
            Std m;
            Build(m, n);
            measure(m);
            break;
          }
        }
      }
    }
  }

  std::printf("\n=== SUMMARY (median of %d rounds, ns/op) ===\n", kRounds);
  std::printf("| n | mode | f14 | flat | std | f14/std | flat/std | cv_f14%% | cv_flat%% | cv_std%% |\n");
  std::printf("|---|---|---|---|---|---|---|---|---|---|\n");
  for (int si = 0; si < 4; ++si) {
    for (int mi = 0; mi < 2; ++mi) {
      double med[3];
      double cv[3];
      for (int impl = 0; impl < 3; ++impl) {
        auto const& v = samples[(si * 3 + impl) * 2 + mi].ns;
        med[impl] = Median(v);
        cv[impl] = Cv(v);
      }
      std::printf(
          "| %u | %s | %.3f | %.3f | %.3f | %.2f | %.2f | %.1f | %.1f | %.1f |\n", kSizes[si], kModes[mi],
          med[0], med[1], med[2], med[0] / med[2], med[1] / med[2], cv[0], cv[1], cv[2]);
    }
  }

  std::printf(
      "\nF14 = bucket_count*17 B; flat = ceil(cap*8/7)*17 B; std = bucket*8 + n*48 B.\n");
  return g_sink == 0xFFFFFFFFFFFFFFFFull ? 1 : 0;
}
