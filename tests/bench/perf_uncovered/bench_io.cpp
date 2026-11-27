// io 模块微基准：IOManager 事件循环吞吐（提交→执行→完成）ops/s。
//
// 口径：IOManager 启动后，主线程批量 mgr.go(空任务)，自旋等待全部完成；
// 一次 op = 一个空任务从提交到执行完毕（含 Scheduler 入队、worker 唤醒、
// Fiber 执行、Task 回收）。这是 IOManager 事件循环的极限吞吐，不含真实
// fd 等待 —— 真实 IO 的吞吐由 fd 就绪频率决定，不在微基准能覆盖的范围。
//
// 固定 worker（C 阶段收口 2026-11-28）：
//   历史 5 轮 CV 34.605%、双峰 1.05–1.15M vs 2.0–2.3M ops/s。根因是默认
//   SchedulerConfig 的 processor_count/min_workers 都归一化为
//   hardware_concurrency()（本机 12），而官方 5 轮脚本用 `taskset -c 1`
//   绑单核 —— 12 个常驻 worker 抢 1 个 CPU，哪些 worker 先被唤醒每轮不同，
//   于是出现「1 个 worker 干活(≈2.1M) / 多个 worker 互相抢占(≈1.1M)」双峰。
//   本文件支持 GO2CPP_BENCH_IO_WORKERS=N 显式固定
//   processor_count=min_workers=max_workers=N（0/未设置 = 保持历史默认，
//   用于复现旧口径），并在计时前先跑 20000 op 预热，消除冷启动。

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#include "bench_common.hpp"
#include "go2cpp/io.hpp"

namespace {

constexpr std::size_t kWarmupOps = 20000;

// 等待 done 追上 n；超时返回 false，避免基准挂死。
bool WaitDone(const std::atomic<std::size_t>& done, std::size_t n) {
    const auto deadline = bench::Clock::now() + std::chrono::seconds(20);
    while (done.load(std::memory_order_relaxed) < n) {
        if (bench::Clock::now() > deadline) {
            std::printf("io_wait_timeout done=%zu n=%zu\n",
                        done.load(std::memory_order_relaxed), n);
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

// 提交 count 个空任务并等待全部完成；用于预热（不计时）。
bool Warmup(go2cpp::io::IOManager& manager, std::size_t count) {
    std::atomic<std::size_t> done{0};
    for (std::size_t i = 0; i < count; ++i) {
        manager.go([&done]() { done.fetch_add(1, std::memory_order_relaxed); });
    }
    return WaitDone(done, count);
}

}  // namespace

int main() {
    // 0（默认）保留历史口径；N>0 显式固定 P/M 数。
    std::size_t workers = 0;
    if (const char* env = std::getenv("GO2CPP_BENCH_IO_WORKERS")) {
        workers = static_cast<std::size_t>(std::strtoull(env, nullptr, 10));
    }

    go2cpp::scheduler::SchedulerConfig config;
    if (workers != 0) {
        config.processor_count = workers;
        config.min_workers = workers;
        config.max_workers = workers;
        config.allow_worker_oversubscription = false;
    }

    go2cpp::io::IOManager manager(config);
    if (!manager.start()) {
        std::printf("io_start_failed=1\n");
        return 1;
    }

    if (!Warmup(manager, kWarmupOps)) {
        manager.shutdown();
        return 1;
    }

    std::printf("io_config requested_workers=%zu hardware_concurrency=%u warmup_ops=%zu\n",
                workers, std::thread::hardware_concurrency(), kWarmupOps);

    std::atomic<std::size_t> done{0};

    bench::RunAdaptive("io_manager_task", 2000, 150.0, [&](std::size_t n) {
        done.store(0, std::memory_order_relaxed);
        for (std::size_t i = 0; i < n; ++i) {
            manager.go([&done]() { done.fetch_add(1, std::memory_order_relaxed); });
        }
        const auto deadline = bench::Clock::now() + std::chrono::seconds(20);
        while (done.load(std::memory_order_relaxed) < n) {
            if (bench::Clock::now() > deadline) {
                std::printf("io_wait_timeout done=%zu n=%zu\n",
                            done.load(std::memory_order_relaxed), n);
                return;
            }
            std::this_thread::yield();
        }
        bench::g_sink = done.load(std::memory_order_relaxed);
    });

    manager.shutdown();
    return 0;
}
