// debug 端到端 6 场景基准（独立 main，不注册 ctest）：事件写入 / events dump /
// runtime dump / 资源注册 / 资源快照 / 一致性探针。
// 用法：taskset -c 2 <build>/go2cpp_bench_debug_overhead [N] [ROUNDS]
// 默认 N=200000、ROUNDS=5，输出 median/CV；GO2CPP_DEBUG_DUMP=OFF 时
// 事件环为空操作，S1/S2 仅作零对照。
#include "go2cpp/debug/debug_dump.hpp"
#include "go2cpp/debug/debug_event_ring.hpp"
#include "go2cpp/debug/debug_resources.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::debug::DumpPayload;
using go2cpp::debug::EventRing;
using go2cpp::debug::ResourceKind;
using go2cpp::debug::SchedEventCode;

struct Series {
    const char* name;
    const char* unit;
    std::vector<double> samples;  // 每轮一个样本（越小越好，除吞吐）
    double bytes_per_sample;
};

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

// 让事件环里有内容（dump 场景必须先写满一轮）。
void FillEvents(std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        EventRing::Record(SchedEventCode::kParkEnter,
                          static_cast<std::uint64_t>(i % 64), 1);
    }
}

double BenchEventRecord(std::size_t n) {
    const auto begin = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        EventRing::Record(SchedEventCode::kParkEnter,
                          static_cast<std::uint64_t>(i % 64), 1);
    }
    const auto end = Clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(end - begin).count();
    return ns / static_cast<double>(n);
}

double BenchEventsDump(DumpPayload* out, std::size_t iters) {
    const auto begin = Clock::now();
    for (std::size_t i = 0; i < iters; ++i) {
        *out = go2cpp::debug::DumpEvents(0);
    }
    const auto end = Clock::now();
    return std::chrono::duration<double, std::milli>(end - begin).count() /
           static_cast<double>(iters);
}

double BenchRuntimeDump(std::size_t iters) {
    const auto begin = Clock::now();
    std::size_t sink = 0;
    for (std::size_t i = 0; i < iters; ++i) {
        const DumpPayload p = go2cpp::debug::DumpRuntimeInfo();
        sink += p.text.size();
    }
    const auto end = Clock::now();
    if (sink == 0 && iters != 0) std::fprintf(stderr, "warning: empty runtime dump\n");
    return std::chrono::duration<double, std::milli>(end - begin).count() /
           static_cast<double>(iters);
}

double BenchResourceRegister(std::size_t n, std::vector<std::uint64_t>* ids) {
    static char anchors[4096];
    ids->clear();
    ids->reserve(n);
    const auto begin = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        ids->push_back(go2cpp::debug::RegisterResource(
            ResourceKind::kMutex, &anchors[i], "bench-mutex"));
    }
    const auto end = Clock::now();
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(n);
}

double BenchResourceSnapshot(std::size_t iters) {
    const auto begin = Clock::now();
    std::size_t sink = 0;
    for (std::size_t i = 0; i < iters; ++i) {
        const auto rows = go2cpp::debug::SnapshotResources();
        sink += rows.size();
    }
    const auto end = Clock::now();
    static bool printed = false;
    if (!printed) {
        std::fprintf(stderr, "snapshot_rows=%zu\n", sink / iters);
        printed = true;
    }
    return std::chrono::duration<double, std::milli>(end - begin).count() /
           static_cast<double>(iters);
}

double BenchConsistency(std::size_t n) {
    const auto begin = Clock::now();
    std::uint64_t sink = 0;
    for (std::size_t i = 0; i < n; ++i) {
        go2cpp::debug::ConsistencyStamp stamp = go2cpp::debug::BeginConsistency();
        go2cpp::debug::EndConsistency(stamp);
        sink += stamp.seq_end - stamp.seq_start;
    }
    const auto end = Clock::now();
    if (sink != 0) std::fprintf(stderr, "warning: consistency changed %llu\n",
                               static_cast<unsigned long long>(sink));
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(n);
}

void PrintRow(const Series& s) {
    const double med = Median(s.samples);
    const double cv = CV(s.samples);
    if (s.bytes_per_sample > 0.0) {
        const double mbps = med > 0.0 ? (s.bytes_per_sample / 1048576.0) / (med / 1000.0) : 0.0;
        std::printf("| %-20s | %10.3f %-4s | %7.2f%% | %8.2f MB/s |\n",
                    s.name, med, s.unit, cv, mbps);
    } else {
        std::printf("| %-20s | %10.3f %-4s | %7.2f%% | %8s |\n",
                    s.name, med, s.unit, cv, "-");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200000;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;
    const std::size_t kResourceCount = 1000;
    const std::size_t kDumpIters = 20;

    std::printf("# go2cpp_bench_debug_overhead\n\n");
    std::printf("event_ring_enabled=%s n=%zu rounds=%d\n\n",
                EventRing::Enabled() ? "true" : "false", n, rounds);
    std::printf("| scenario | median | CV | extra |\n|---|---:|---:|---:|\n");

    FillEvents(4096);

    Series s1{"event-record", "ns/ev", {}, 0.0};
    Series s2{"events-dump", "ms", {}, 0.0};
    Series s3{"runtime-dump", "ms", {}, 0.0};
    Series s4{"resource-register", "ns", {}, 0.0};
    Series s5{"resource-snapshot", "ms", {}, 0.0};
    Series s6{"consistency-probe", "ns", {}, 0.0};

    for (int r = 0; r < rounds; ++r) {
        s1.samples.push_back(BenchEventRecord(n));
        DumpPayload payload;
        s2.samples.push_back(BenchEventsDump(&payload, kDumpIters));
        s2.bytes_per_sample =
            static_cast<double>(payload.text.size() + payload.json.size());
        s3.samples.push_back(BenchRuntimeDump(kDumpIters));
        std::vector<std::uint64_t> ids;
        s4.samples.push_back(BenchResourceRegister(kResourceCount, &ids));
        s5.samples.push_back(BenchResourceSnapshot(kDumpIters));
        s6.samples.push_back(BenchConsistency(n));
        for (std::uint64_t id : ids) go2cpp::debug::UnregisterResource(id);
    }

    PrintRow(s1);
    PrintRow(s2);
    PrintRow(s3);
    PrintRow(s4);
    PrintRow(s5);
    PrintRow(s6);
    std::printf("\nevent_count=%zu published=%llu\n",
                EventRing::Snapshot(0).size(),
                static_cast<unsigned long long>(EventRing::PublishedEvents()));
    return 0;
}
