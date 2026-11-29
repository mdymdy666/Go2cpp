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
//   - 逐轮记录 loadavg，输出中位数 / 样本 CV；
//   - 延迟阶段：写 1 字节等 1 个事件完成，100 次取 P50/P99（微秒）。
//
// 相位锁修复（2026-11-29，方案 A：writer / worker 分核）：
//   旧口径 `taskset -c 2` 把 writer(main) 与 IOManager worker 压在同一核，
//   CFS 在两者间分时，15 轮中 0–2 轮写者只拿到 ~60ms/200ms 核时 → CV 从
//   7.5% 跳到 33–41%。本版用 `sched_setaffinity` 显式分核：
//     - writer（调用线程）→ GO2CPP_BENCH_IO_POLL_WRITER_CPU；
//     - IOManager 启动后创建的所有线程 → GO2CPP_BENCH_IO_POLL_WORKER_CPU；
//   CPU 默认为 -1（不绑，保留旧口径可复现）。逐轮输出写者 CPU 核时占比
//   `writer_pct`（写窗口内写者线程 CPU 时间 / 写窗口墙钟），分核后应 ≈100%；
//   `writer_pct` 是「相位锁是否被剔除」的判据（旧口径饿死轮约 30%）。
//
// 环境变量：
//   GO2CPP_BENCH_IO_POLL_PAIRS        socketpair 对数（默认 16）
//   GO2CPP_BENCH_IO_POLL_WORKERS      Scheduler worker 数（默认 1）
//   GO2CPP_BENCH_IO_POLL_ROUNDS       吞吐轮数（默认 15）
//   GO2CPP_BENCH_IO_POLL_WINDOW_MS    单轮窗口毫秒（默认 200）
//   GO2CPP_BENCH_IO_POLL_LATENCY      延迟采样次数（默认 100，0 跳过）
//   GO2CPP_BENCH_IO_POLL_WRITER_CPU   writer 线程绑核（默认 -1 = 不绑）
//   GO2CPP_BENCH_IO_POLL_WORKER_CPU   worker 线程绑核（默认 -1 = 不绑）

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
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

/// 读整数环境变量；默认 -1 表示「不绑核」。
int env_int(const char* name, int fallback) {
    const char* raw = std::getenv(name);
    if (raw == nullptr || *raw == '\0') return fallback;
    return static_cast<int>(std::strtol(raw, nullptr, 10));
}

long self_tid() { return static_cast<long>(::syscall(SYS_gettid)); }

/// 把 tid（0 = 调用线程）绑到单核；cpu<0 表示不绑（返回 true）。
bool bind_cpu(const char* what, long tid, int cpu) {
    if (cpu < 0) return true;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    const int rc = ::sched_setaffinity(
        tid == 0 ? 0 : static_cast<pid_t>(tid), sizeof(set), &set);
    if (rc != 0) {
        std::printf("io_poll_affinity_failed what=%s tid=%ld cpu=%d errno=%d\n",
                    what, tid, cpu, errno);
        return false;
    }
    return true;
}

/// 统计 /proc/self/task 下的线程数（含调用线程）。
std::size_t thread_count() {
    std::size_t count = 0;
    DIR* dir = ::opendir("/proc/self/task");
    if (dir == nullptr) return 0;
    while (struct dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] >= '0' && entry->d_name[0] <= '9') ++count;
    }
    ::closedir(dir);
    return count;
}

/// 把除调用线程外的所有线程绑到 cpu（IOManager 的 worker / 定时器线程）。
std::size_t bind_other_threads(int cpu) {
    if (cpu < 0) return 0;
    const long self = self_tid();
    std::size_t bound = 0;
    DIR* dir = ::opendir("/proc/self/task");
    if (dir == nullptr) return 0;
    while (struct dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
        const long tid = std::strtol(entry->d_name, nullptr, 10);
        if (tid == self) continue;
        if (bind_cpu("worker", tid, cpu)) ++bound;
    }
    ::closedir(dir);
    return bound;
}

/// 调用线程累计 CPU 时间（秒）。优先 /proc/self/task/<tid>/schedstat 的
/// 纳秒级 runtime（10ms 粒度的 /proc .../stat 无法分辨 200ms 窗口的 90%），
/// 读不到时回退到 stat 的 utime+stime。
double thread_cpu_seconds() {
    const long tid = self_tid();
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%ld/schedstat", tid);
    std::FILE* sched = std::fopen(path, "r");
    if (sched != nullptr) {
        unsigned long long runtime_ns = 0;
        const int matched = std::fscanf(sched, "%llu", &runtime_ns);
        std::fclose(sched);
        if (matched == 1) {
            return static_cast<double>(runtime_ns) / 1e9;
        }
    }
    std::snprintf(path, sizeof(path), "/proc/self/task/%ld/stat", tid);
    std::FILE* file = std::fopen(path, "r");
    if (file == nullptr) return -1.0;
    char buf[1024];
    const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, file);
    std::fclose(file);
    buf[n] = '\0';
    const char* close = std::strrchr(buf, ')');
    if (close == nullptr) return -1.0;
    long long utime = 0;
    long long stime = 0;
    const int matched = std::sscanf(
        close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lld %lld",
        &utime, &stime);
    if (matched != 2) return -1.0;
    const long ticks = ::sysconf(_SC_CLK_TCK);
    return static_cast<double>(utime + stime) /
           static_cast<double>(ticks > 0 ? ticks : 100);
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

struct CpuTotals {
    unsigned long long total{0};
    unsigned long long steal{0};
};

/// 读 /proc/stat 的聚合 cpu 行：total = 前 8 个计数之和（含 steal）。
/// steal 是 vCPU 被 hypervisor 抢占的时间——WSL2 的 loadavg 只反映 guest
/// 内部负载，不含宿主抢占，所以 CV 归因必须同时记录 steal 占比。
CpuTotals read_cpu_totals() {
    CpuTotals totals;
    std::FILE* file = std::fopen("/proc/stat", "r");
    if (file == nullptr) return totals;
    unsigned long long user = 0;
    unsigned long long nice = 0;
    unsigned long long system = 0;
    unsigned long long idle = 0;
    unsigned long long iowait = 0;
    unsigned long long irq = 0;
    unsigned long long softirq = 0;
    unsigned long long steal = 0;
    const int matched = std::fscanf(
        file, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &user, &nice,
        &system, &idle, &iowait, &irq, &softirq, &steal);
    std::fclose(file);
    if (matched < 8) return totals;
    totals.total = user + nice + system + idle + iowait + irq + softirq + steal;
    totals.steal = steal;
    return totals;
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
    const int writer_cpu = env_int("GO2CPP_BENCH_IO_POLL_WRITER_CPU", -1);
    const int worker_cpu = env_int("GO2CPP_BENCH_IO_POLL_WORKER_CPU", -1);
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
    // 方案 A：writer 与 worker 分核。Start 后线程已创建，等待 20ms 让懒创建
    // 的辅助线程就绪，再把除调用线程外的全部线程绑到 worker_cpu，最后绑定
    // writer 自身。绑核失败只打印，不伪造成功。
    if (writer_cpu >= 0 || worker_cpu >= 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const std::size_t threads_bound = bind_other_threads(worker_cpu);
    const std::size_t threads_total = thread_count();
    const bool writer_bound = bind_cpu("writer", 0, writer_cpu);
    std::printf(
        "io_poll_affinity writer_cpu=%d worker_cpu=%d threads=%zu bound=%zu "
        "writer_bound=%d\n",
        writer_cpu, worker_cpu, threads_total, threads_bound,
        writer_bound ? 1 : 0);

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
    std::vector<double> writer_pcts;
    writer_pcts.reserve(rounds);
    std::vector<double> steal_pcts;
    steal_pcts.reserve(rounds);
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
        const double write_cpu_begin = thread_cpu_seconds();
        const CpuTotals stat_begin = read_cpu_totals();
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
        const CpuTotals stat_end = read_cpu_totals();
        // 写者核时占比：写窗口内 writer 线程的 CPU 时间 / 写窗口墙钟。
        // 分核后应接近 100%；旧单核口径的饿死轮约 30%（60ms/200ms）。
        const double write_cpu_s = thread_cpu_seconds() - write_cpu_begin;
        const double write_wall_s =
            std::chrono::duration<double>(end_of_write - begin).count();
        const double writer_pct =
            (write_cpu_s >= 0.0 && write_wall_s > 0.0)
                ? write_cpu_s / write_wall_s * 100.0
                : -1.0;
        if (writer_pct >= 0.0) writer_pcts.push_back(writer_pct);
        const unsigned long long stat_total = stat_end.total - stat_begin.total;
        const double steal_pct =
            stat_total > 0
                ? static_cast<double>(stat_end.steal - stat_begin.steal) /
                      static_cast<double>(stat_total) * 100.0
                : -1.0;
        if (steal_pct >= 0.0) steal_pcts.push_back(steal_pct);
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
            "ops_per_sec=%.0f writer_cpu_ms=%.1f writer_pct=%.1f "
            "steal_pct=%.2f load_before=%.2f\n",
            round + 1, written,
            ctx.consumed.load(std::memory_order_acquire) - start_consumed,
            seconds * 1000.0,
            std::chrono::duration<double, std::milli>(end_of_write - begin)
                .count(),
            drained ? 1 : 0, slice_ops.size(), raw_ops, ops,
            write_cpu_s * 1000.0, writer_pct, steal_pct, load_before);
    }

    const CpuSample cpu_end = cpu_now();
    const double wall_s =
        std::chrono::duration<double>(Clock::now() - wall_begin).count();
    const double cpu_total = cpu_end.total() - cpu_begin.total();
    const double mid = median(throughput);
    std::printf("io_poll_summary rounds=%zu median_ops_per_sec=%.0f cv=%.2f%%\n",
                throughput.size(), mid, cv_percent(throughput));
    std::printf(
        "io_poll_writer writer_rounds=%zu writer_pct_median=%.1f "
        "writer_pct_min=%.1f writer_pct_max=%.1f\n",
        writer_pcts.size(), median(writer_pcts),
        writer_pcts.empty() ? -1.0
                            : *std::min_element(writer_pcts.begin(),
                                                writer_pcts.end()),
        writer_pcts.empty() ? -1.0
                            : *std::max_element(writer_pcts.begin(),
                                                writer_pcts.end()));
    std::printf(
        "io_poll_steal steal_pct_median=%.2f steal_pct_max=%.2f\n",
        median(steal_pcts),
        steal_pcts.empty() ? -1.0
                           : *std::max_element(steal_pcts.begin(),
                                               steal_pcts.end()));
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
