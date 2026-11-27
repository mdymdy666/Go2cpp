/**
 * @file bench_platform.cpp
 * @brief platform 模块最小基准：WakeEvent（eventfd）通知/排空、Open/Close、
 *        socket 创建/关闭（Linux 原生 syscall 封装）。
 *
 * 口径：固定迭代，sample 内一次跑完再除 op 数；进程内 samples 轮取
 * median/min/CV，外层 5 进程取跨进程 median/CV。
 * 运行：taskset -c 2 ./go2cpp_bench_platform [samples=5] [scale_pct=100]
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "go2cpp/platform/socket_compat.hpp"
#include "go2cpp/platform/wake_event.hpp"

namespace {

using Clock = std::chrono::steady_clock;

volatile std::uint64_t g_sink = 0;

struct Stats {
    double median{0.0};
    double min{0.0};
    double cv{0.0};
};

Stats Summarize(std::vector<double> samples) {
    Stats out;
    if (samples.empty()) return out;
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    out.min = samples.front();
    out.median = (n % 2 == 1) ? samples[n / 2]
                              : (samples[n / 2 - 1] + samples[n / 2]) / 2.0;
    double mean = 0.0;
    for (double v : samples) mean += v;
    mean /= static_cast<double>(n);
    double variance = 0.0;
    for (double v : samples) variance += (v - mean) * (v - mean);
    variance /= static_cast<double>(n);
    out.cv = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
    return out;
}

/// eventfd 通知 + 排空往返。
double RunWakeNotify(std::uint64_t iters) {
    go2cpp::platform::WakeEvent event;
    std::string error;
    if (!event.Open(&error)) {
        std::fprintf(stderr, "[bench_platform] WakeEvent::Open 失败: %s\n", error.c_str());
        std::exit(2);
    }
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        event.Notify();
        event.Drain();
    }
    const auto end = Clock::now();
    g_sink += 1;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// eventfd 创建 + 关闭（Open/Close 全链路）。
double RunWakeOpenClose(std::uint64_t iters) {
    std::string error;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        go2cpp::platform::WakeEvent event;
        if (!event.Open(&error)) {
            std::fprintf(stderr, "[bench_platform] WakeEvent::Open 失败: %s\n",
                         error.c_str());
            std::exit(2);
        }
        event.Close();
    }
    const auto end = Clock::now();
    g_sink += 1;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// TCP socket 创建 + 关闭（不 bind/listen，只测 fd 生命周期）。
double RunSocketCreateClose(std::uint64_t iters) {
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const SocketHandle fd = go2cpp::platform::CreateSocket(AF_INET, SOCK_STREAM, 0);
        if (!IsValidSocket(fd)) {
            std::fprintf(stderr, "[bench_platform] CreateSocket 失败\n");
            std::exit(2);
        }
        go2cpp::platform::CloseSocket(fd);
    }
    const auto end = Clock::now();
    g_sink += 1;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

struct Scenario {
    const char* name;
    double (*run)(std::uint64_t);
    std::uint64_t iters;
};

void Report(const char* bench, const Scenario& scenario, const Stats& stats,
            const std::vector<double>& samples) {
    std::printf("RESULT %s %s iters=%llu median_ns=%.3f min_ns=%.3f cv_pct=%.3f\n",
                bench, scenario.name, static_cast<unsigned long long>(scenario.iters),
                stats.median, stats.min, stats.cv);
    std::printf("SAMPLES %s %s", bench, scenario.name);
    for (double v : samples) std::printf(" %.3f", v);
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    int samples = argc > 1 ? std::atoi(argv[1]) : 5;
    int scale = argc > 2 ? std::atoi(argv[2]) : 100;
    if (samples < 1 || samples > 50 || scale < 1 || scale > 1000) {
        std::fprintf(stderr, "用法: %s [samples=5] [scale_pct=100]\n", argv[0]);
        return 2;
    }
    const std::uint64_t k = static_cast<std::uint64_t>(scale);
    const Scenario scenarios[] = {
        {"wake_notify_drain", &RunWakeNotify, 600000ULL * k / 100},
        {"wake_open_close", &RunWakeOpenClose, 40000ULL * k / 100},
        {"socket_create_close", &RunSocketCreateClose, 20000ULL * k / 100},
    };
    for (const Scenario& scenario : scenarios) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        for (int i = 0; i < samples; ++i) {
            values.push_back(scenario.run(scenario.iters));
        }
        Report("platform", scenario, Summarize(values), values);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
