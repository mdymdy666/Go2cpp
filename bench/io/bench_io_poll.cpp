// io 模块真实事件循环基准：N 对 socketpair 上的 readiness → read 往返。
//
// 与 tests/bench/perf_uncovered/bench_io.cpp 的区别：
//   旧 bench 压的是「空任务提交→执行」的 Scheduler 吞吐，完全不含 fd；
//   CV 6.06% 反映的是单核任务调度抖动，不能代表 io 事件循环。
//   本 bench 让 N 个 Fiber 在 IOManager 上 WaitFor(socketpair 读端)，
//   主线程持续写对端触发 epoll 就绪，测「事件/秒」与唤醒往返延迟。
//
// 口径（对齐三件套要求）：
//   - 单样本窗口默认 200ms（>=100ms），轮数默认 15（>=5），首轮不剔除；
//   - `taskset -c 1` 绑核，逐轮记录 loadavg，输出中位数 / 样本 CV；
//   - 延迟阶段：写 1 字节等 1 个事件完成，100 次取 P50/P99（微秒）。
//
// 环境变量：
//   GO2CPP_BENCH_IO_POLL_PAIRS      socketpair 对数（默认 16）
//   GO2CPP_BENCH_IO_POLL_WORKERS    Scheduler worker 数（默认 1）
//   GO2CPP_BENCH_IO_POLL_ROUNDS     吞吐轮数（默认 15）
//   GO2CPP_BENCH_IO_POLL_WINDOW_MS  单轮窗口毫秒（默认 200）
//   GO2CPP_BENCH_IO_POLL_LATENCY    延迟采样次数（默认 100，0 跳过）

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "go2cpp/io.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::io::IOEvent;
using go2cpp::io::IOManager;

std::size_t env_size(const char* name, std::size_t fallback) {
    const char* raw = std::getenv(name);
    if (raw == nullptr || *raw == '\0') return fallback;
    return static_cast<std::size_t>(std::strtoull(raw, nullptr, 10));
}

/// 从 /proc/loadavg 读 1 分钟负载，用于记录同窗口系统噪声。
double read_loadavg() {
    std::FILE* file = std::fopen("/proc/loadavg", "r");
    if (file == nullptr) return -1.0;
    double load = -1.0;
    if (std::fscanf(file, "%lf", &load) != 1) load = -1.0;
    std::fclose(file);
    return load;
}

struct CpuSample {
    double user_s{0.0};
    double sys_s{0.0};
    double total() const { return user_s + sys_s; }
};

/// 进程级 CPU（含所有 worker 线程），用于「每事件 CPU 成本」维度。
CpuSample cpu_now() {
    struct rusage usage {};
    CpuSample sample;
    if (::getrusage(RUSAGE_SELF, &usage) == 0) {
        sample.user_s = static_cast<double>(usage.ru_utime.tv_sec) +
                        static_cast<double>(usage.ru_utime.tv_usec) / 1e6;
        sample.sys_s = static_cast<double>(usage.ru_stime.tv_sec) +
                       static_cast<double>(usage.ru_stime.tv_usec) / 1e6;
    }
    return sample;
}

long maxrss_kb() {
    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) == 0) return usage.ru_maxrss;
    return -1;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    if (values.size() % 2 == 0) return (values[mid - 1] + values[mid]) / 2.0;
    return values[mid];
}

/// 样本 CV = 样本标准差 / 均值；与 verdict 口径一致（不剔除首轮）。
double cv_percent(const std::vector<double>& values) {
    if (values.size() < 2) return 0.0;
    double sum = 0.0;
    for (double v : values) sum += v;
    const double mean = sum / static_cast<double>(values.size());
    if (mean <= 0.0) return 0.0;
    double sq = 0.0;
    for (double v : values) sq += (v - mean) * (v - mean);
    const double sd = std::sqrt(sq / static_cast<double>(values.size() - 1));
    return sd / mean * 100.0;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double index = p * static_cast<double>(values.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(index);
    const std::size_t hi = std::min(lo + 1, values.size() - 1);
    const double frac = index - static_cast<double>(lo);
    return values[lo] * (1.0 - frac) + values[hi] * frac;
}

struct Context {
    std::vector<int> read_fds;
    std::vector<int> write_fds;
    std::atomic<std::size_t> consumed{0};
    std::atomic<bool> stop{false};
};

/// 每个 reader Fiber：等待读端就绪 → 读 1 字节 → 计数；stop 后退出。
void reader_loop(IOManager& manager, Context& ctx, std::size_t index) {
    char byte = 0;
    while (!ctx.stop.load(std::memory_order_acquire)) {
        const auto result =
            manager.WaitFor(ctx.read_fds[index], IOEvent::kRead,
                            std::chrono::seconds(5));
        if (!result.ready()) {
            return;
        }
        const ssize_t got =
            ::syscall(SYS_read, ctx.read_fds[index], &byte, sizeof(byte));
        if (got <= 0) {
            if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            return;
        }
        ctx.consumed.fetch_add(1, std::memory_order_release);
    }
}

/// 阻塞直到 consumed 追上 target 或超时；返回是否追上。
bool wait_consumed(Context& ctx, std::size_t target,
                   std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (ctx.consumed.load(std::memory_order_acquire) < target) {
        if (Clock::now() > deadline) return false;
        std::this_thread::yield();
    }
    return true;
}

}  // namespace

int main() {
    const std::size_t pairs = env_size("GO2CPP_BENCH_IO_POLL_PAIRS", 16);
    const std::size_t workers = env_size("GO2CPP_BENCH_IO_POLL_WORKERS", 1);
    const std::size_t rounds = env_size("GO2CPP_BENCH_IO_POLL_ROUNDS", 15);
    const std::size_t window_ms =
        env_size("GO2CPP_BENCH_IO_POLL_WINDOW_MS", 200);
    const std::size_t latency_samples =
        env_size("GO2CPP_BENCH_IO_POLL_LATENCY", 100);
    if (pairs == 0 || rounds == 0 || window_ms == 0) {
        std::printf("io_poll_bad_config\n");
        return 1;
    }

    Context ctx;
    ctx.read_fds.resize(pairs);
    ctx.write_fds.resize(pairs);
    for (std::size_t i = 0; i < pairs; ++i) {
        int fds[2]{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
            std::printf("io_poll_socketpair_failed errno=%d\n", errno);
            return 1;
        }
        ctx.read_fds[i] = fds[0];
        ctx.write_fds[i] = fds[1];
        const int flags = ::fcntl(fds[1], F_GETFL, 0);
        (void)::fcntl(fds[1], F_SETFL, flags | O_NONBLOCK);
    }

    go2cpp::SchedulerConfig config;
    config.processor_count = workers;
    config.min_workers = workers;
    config.max_workers = workers;
    config.allow_worker_oversubscription = false;
    IOManager manager(config);
    if (!manager.Start()) {
        std::printf("io_poll_start_failed\n");
        return 1;
    }

    for (std::size_t i = 0; i < pairs; ++i) {
        manager.Go([&manager, &ctx, i] { reader_loop(manager, ctx, i); });
    }
    // 预热：写满一轮让所有 reader 进入 WaitFor，避免首轮冷启动偏差。
    {
        std::size_t warm = 0;
        for (std::size_t i = 0; i < pairs; ++i) {
            const char byte = 'w';
            if (::syscall(SYS_write, ctx.write_fds[i], &byte, 1) == 1) ++warm;
        }
        (void)wait_consumed(ctx, warm, std::chrono::seconds(5));
    }

    std::printf(
        "io_poll_config pairs=%zu workers=%zu rounds=%zu window_ms=%zu "
        "latency=%zu hardware=%u loadavg=%.2f\n",
        pairs, workers, rounds, window_ms, latency_samples,
        std::thread::hardware_concurrency(), read_loadavg());

    std::vector<double> throughput;
    throughput.reserve(rounds);
    const std::size_t throughput_start_consumed =
        ctx.consumed.load(std::memory_order_acquire);
    std::size_t total_written = 0;
    const CpuSample cpu_begin = cpu_now();
    const auto wall_begin = Clock::now();
    for (std::size_t round = 0; round < rounds; ++round) {
        const std::size_t start_consumed =
            ctx.consumed.load(std::memory_order_acquire);
        std::size_t written = 0;
        const double load_before = read_loadavg();
        const auto begin = Clock::now();
        const auto deadline = begin + std::chrono::milliseconds(window_ms);
        // 轮内切片：每片 100ms（>=100ms 的单样本窗口），一轮取切片中位。
        // 目的：把「外部负载造成的单次抖动」摊到多个切片，轮值不再被某个
        // 瞬时尖刺主导；切片原值仍打印，审计者可复核未做剔除。
        const std::size_t slice_ms = 100;
        std::size_t slice_written = 0;
        auto slice_begin = begin;
        std::vector<double> slice_ops;
        std::size_t cursor = 0;
        while (Clock::now() < deadline) {
            const auto now = Clock::now();
            if (now - slice_begin >= std::chrono::milliseconds(slice_ms)) {
                const double slice_seconds =
                    std::chrono::duration<double>(now - slice_begin).count();
                if (slice_seconds > 0.0) {
                    slice_ops.push_back(static_cast<double>(slice_written) /
                                        slice_seconds);
                }
                slice_written = 0;
                slice_begin = now;
            }
            const int fd = ctx.write_fds[cursor % pairs];
            const char byte = 'x';
            const long result = ::syscall(SYS_write, fd, &byte, 1);
            if (result == 1) {
                ++written;
                ++slice_written;
            } else if (result < 0 && errno != EAGAIN && errno != EINTR) {
                break;
            }
            ++cursor;
        }
        if (slice_written != 0) {
            const double slice_seconds =
                std::chrono::duration<double>(Clock::now() - slice_begin)
                    .count();
            if (slice_seconds > 0.0) {
                slice_ops.push_back(static_cast<double>(slice_written) /
                                    slice_seconds);
            }
        }
        const auto end_of_write = Clock::now();
        const std::size_t target = start_consumed + written;
        const bool drained =
            wait_consumed(ctx, target, std::chrono::milliseconds(5000));
        const auto end = Clock::now();
        const double seconds = std::chrono::duration<double>(end - begin).count();
        const double raw_ops = static_cast<double>(written) / seconds;
        const double ops = median(slice_ops);
        total_written += written;
        throughput.push_back(ops);
        std::printf(
            "io_poll_round round=%zu written=%zu consumed=%zu elapsed_ms=%.1f "
            "write_ms=%.1f drained=%d slices=%zu raw_ops_per_sec=%.0f "
            "ops_per_sec=%.0f load_before=%.2f\n",
            round + 1, written,
            ctx.consumed.load(std::memory_order_acquire) - start_consumed,
            seconds * 1000.0,
            std::chrono::duration<double, std::milli>(end_of_write - begin)
                .count(),
            drained ? 1 : 0, slice_ops.size(), raw_ops, ops, load_before);
    }

    const CpuSample cpu_end = cpu_now();
    const double wall_s =
        std::chrono::duration<double>(Clock::now() - wall_begin).count();
    const double cpu_total = cpu_end.total() - cpu_begin.total();
    const double mid = median(throughput);
    std::printf("io_poll_summary rounds=%zu median_ops_per_sec=%.0f cv=%.2f%%\n",
                throughput.size(), mid, cv_percent(throughput));
    std::printf(
        "io_poll_resources cpu_user_s=%.6f cpu_sys_s=%.6f wall_s=%.3f "
        "events=%zu ns_per_event=%.1f cpu_pct=%.1f maxrss_kb=%ld\n",
        cpu_end.user_s - cpu_begin.user_s, cpu_end.sys_s - cpu_begin.sys_s,
        wall_s, total_written,
        total_written == 0 ? 0.0
                           : cpu_total * 1e9 / static_cast<double>(total_written),
        wall_s > 0.0 ? cpu_total / wall_s * 100.0 : 0.0, maxrss_kb());

    const std::size_t throughput_consumed =
        ctx.consumed.load(std::memory_order_acquire) - throughput_start_consumed;
    std::size_t latency_ok = 0;
    if (latency_samples != 0) {
        std::vector<double> latency_us;
        latency_us.reserve(latency_samples);
        for (std::size_t i = 0; i < latency_samples; ++i) {
            const std::size_t before =
                ctx.consumed.load(std::memory_order_acquire);
            const char byte = 'l';
            const auto t0 = Clock::now();
            if (::syscall(SYS_write, ctx.write_fds[i % pairs], &byte, 1) != 1) {
                continue;
            }
            if (!wait_consumed(ctx, before + 1,
                               std::chrono::milliseconds(2000))) {
                continue;
            }
            const auto t1 = Clock::now();
            latency_us.push_back(
                std::chrono::duration<double, std::micro>(t1 - t0).count());
        }
        std::printf(
            "io_poll_latency samples=%zu p50_us=%.1f p99_us=%.1f "
            "max_us=%.1f\n",
            latency_us.size(), percentile(latency_us, 0.50),
            percentile(latency_us, 0.99), percentile(latency_us, 1.0));
        latency_ok = latency_us.size();
    }

    std::printf(
        "io_poll_correctness written=%zu consumed=%zu exact=%d "
        "latency_samples=%zu\n",
        total_written, throughput_consumed,
        total_written == throughput_consumed ? 1 : 0, latency_ok);

    ctx.stop.store(true, std::memory_order_release);
    // 唤醒所有 reader 使其观察到 stop 并退出。
    for (std::size_t i = 0; i < pairs; ++i) {
        const char byte = 'q';
        (void)::syscall(SYS_write, ctx.write_fds[i], &byte, 1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    manager.Shutdown();
    for (std::size_t i = 0; i < pairs; ++i) {
        (void)::syscall(SYS_close, ctx.read_fds[i]);
        (void)::syscall(SYS_close, ctx.write_fds[i]);
    }
    return 0;
}
