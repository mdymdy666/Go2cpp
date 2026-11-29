// debug 资源表 L1-L5 基准（独立 main，不注册 ctest）：
//   g++ -std=c++20 -O2 -Iinclude -DGO2CPP_DEBUG_DUMP=1 \
//       bench/debug/bench_debug_resources.cpp src/debug/debug_event_ring.cpp \
//       -lpthread -o /tmp/bench_dbg_plain
//   对照：追加 -fsanitize=address / -fsanitize=leak 分别编译。
// 用法：/tmp/bench_dbg_plain [N] [ROUNDS] [label]
// 输出每场景 median/CV（ns/op），供报告引用。
#include "go2cpp/debug/debug_resources.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::debug::FindResourceByAddress;
using go2cpp::debug::RegisterResource;
using go2cpp::debug::ResetResourceRegistry;
using go2cpp::debug::ResourceId;
using go2cpp::debug::ResourceInfo;
using go2cpp::debug::ResourceKind;
using go2cpp::debug::ScanLeakedResources;
using go2cpp::debug::SetResourceOwner;
using go2cpp::debug::UnregisterResource;

double Median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return (n % 2 == 1) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

double CV(const std::vector<double>& v) {
    if (v.size() < 2) return 0.0;
    double sum = 0.0;
    for (double x : v) sum += x;
    const double mean = sum / static_cast<double>(v.size());
    if (mean == 0.0) return 0.0;
    double var = 0.0;
    for (double x : v) var += (x - mean) * (x - mean);
    return std::sqrt(var / static_cast<double>(v.size())) / mean * 100.0;
}

volatile std::uint64_t g_sink = 0;

// L1：注册 + 注销循环 N 次（表上限 4096，会触发墓碑批量回收）。
double L1(int n) {
    static int objects[64];
    ResetResourceRegistry();
    const auto t0 = Clock::now();
    for (int i = 0; i < n; ++i) {
        const ResourceId id = RegisterResource(
            ResourceKind::kMutex, &objects[i & 63], "l1");
        UnregisterResource(id);
    }
    const auto t1 = Clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L2：热点地址查找 N 次（TLS 版本缓存命中路径）。
double L2(int n) {
    static int object = 0;
    ResetResourceRegistry();
    const ResourceId id =
        RegisterResource(ResourceKind::kChannel, &object, "l2");
    const auto t0 = Clock::now();
    std::uint64_t sink = 0;
    for (int i = 0; i < n; ++i) {
        sink += FindResourceByAddress(&object);
    }
    const auto t1 = Clock::now();
    g_sink += sink + id;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L3：10 万步固定种子 LCG 混合序列（注册/查找/注销），可复现。
double L3(int n) {
    static int objects[256];
    ResetResourceRegistry();
    ResourceId ids[256] = {};
    std::uint64_t seed = 0x9E3779B97F4A7C15ULL;
    const auto t0 = Clock::now();
    std::uint64_t sink = 0;
    for (int i = 0; i < n; ++i) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        const int slot = static_cast<int>((seed >> 33) & 255);
        switch ((seed >> 61) % 3) {
            case 0:
                ids[slot] = RegisterResource(ResourceKind::kRwMutex,
                                             &objects[slot], "l3");
                break;
            case 1:
                sink += FindResourceByAddress(&objects[slot]);
                break;
            default:
                UnregisterResource(ids[slot]);
                ids[slot] = 0;
                break;
        }
    }
    const auto t1 = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L4a：mutex 生命周期（注册 + owner + 注销）。
double L4a(int n) {
    static int object = 0;
    ResetResourceRegistry();
    const auto t0 = Clock::now();
    for (int i = 0; i < n; ++i) {
        const ResourceId id =
            RegisterResource(ResourceKind::kMutex, &object, "l4a");
        SetResourceOwner(id, static_cast<std::uint64_t>(i & 7));
        UnregisterResource(id);
    }
    const auto t1 = Clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L4b：channel 生命周期 + 查找。
double L4b(int n) {
    static int object = 0;
    ResetResourceRegistry();
    const auto t0 = Clock::now();
    std::uint64_t sink = 0;
    for (int i = 0; i < n; ++i) {
        const ResourceId id =
            RegisterResource(ResourceKind::kChannel, &object, "l4b");
        sink += FindResourceByAddress(&object);
        UnregisterResource(id);
    }
    const auto t1 = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L4c：泄漏扫描（4096 存活，扫描 1000 次）。
double L4c(int n) {
    static int objects[4096];
    ResetResourceRegistry();
    for (int i = 0; i < 4096; ++i) {
        RegisterResource(ResourceKind::kWaitGroup, &objects[i], "l4c");
    }
    std::vector<ResourceInfo> out;
    const auto t0 = Clock::now();
    std::size_t total = 0;
    for (int i = 0; i < n; ++i) {
        out.clear();
        const auto r = ScanLeakedResources(&out, 4096, 0);
        total += r.alive;
    }
    const auto t1 = Clock::now();
    g_sink += total;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
}

// L5：8 线程 × n 次注册/查找/注销（混合争用）。
double L5(int n) {
    ResetResourceRegistry();
    static int objects[8];
    const auto t0 = Clock::now();
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([t, n]() {
            std::uint64_t sink = 0;
            for (int i = 0; i < n; ++i) {
                const ResourceId id = RegisterResource(
                    ResourceKind::kTimedMutex, &objects[t], "l5");
                sink += FindResourceByAddress(&objects[t]);
                UnregisterResource(id);
            }
            g_sink += sink;
        });
    }
    for (auto& th : threads) th.join();
    const auto t1 = Clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / (n * 8.0);
}

void Report(const char* name, int n, int rounds, double (*fn)(int)) {
    std::vector<double> samples;
    std::vector<double> raw;
    for (int r = 0; r < rounds; ++r) {
        const double per_op = fn(n);
        samples.push_back(per_op);
        raw.push_back(per_op);
    }
    std::printf("%-6s n=%d median=%.1f ns/op cv=%.1f%% median_of_med=%.1f\n",
                name, n, Median(samples), CV(samples), Median(raw));
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    const int n = argc > 1 ? std::atoi(argv[1]) : 1000000;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;
    const char* label = argc > 3 ? argv[3] : "plain";
    std::printf("label=%s n=%d rounds=%d\n", label, n, rounds);
    Report("L1", n, rounds, L1);
    Report("L2", n, rounds, L2);
    Report("L3", n > 100000 ? 100000 : n, rounds, L3);
    Report("L4a", n > 100000 ? 100000 : n, rounds, L4a);
    Report("L4b", n > 100000 ? 100000 : n, rounds, L4b);
    Report("L4c", 1000, rounds, L4c);
    Report("L5", n > 100000 ? 100000 : n, rounds, L5);
    return 0;
}
