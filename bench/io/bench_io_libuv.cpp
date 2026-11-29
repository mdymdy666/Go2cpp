// libuv 对照基准：与 bench_io_poll.cpp 完全同事件模型。
//
// 同构点（保证可比）：
//   - 16 对 socketpair（默认），主线程 round-robin 写 1 字节触发可读；
//   - 1 个 loop 线程上 uv_poll 监听读端，回调 read 1 字节并计数；
//   - 吞吐：200ms 窗口、100ms 切片、取切片中位（与 Go2Cpp bench 同口径）；
//   - 延迟：写 1 字节 → 等 consumed 递增，100 次取 P50/P99（微秒）；
//   - 输出吞吐阶段 CPU（getrusage user+sys）、峰值 RSS（VmHWM）、正确性（写=读）。
//
// 相位锁同口径（2026-11-29）：与 bench_io_poll.cpp 一样支持显式分核，
//   GO2CPP_BENCH_IO_POLL_WRITER_CPU 绑 writer(main)，
//   GO2CPP_BENCH_IO_POLL_WORKER_CPU 绑 loop 线程；默认 -1（不绑）。
//   逐轮输出 writer_pct（写窗口内 writer 线程 CPU / 写窗口墙钟），
//   用于证明两库在同样的双线程模型下都不再有 CFS 相位锁。
//
// 构建：g++ -O2 -std=c++20 bench/io/bench_io_libuv.cpp -o /tmp/bench_io_libuv \
//         $(pkg-config --cflags --libs libuv) -pthread

#include <uv.h>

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
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxPairs = 256;

struct Context {
    std::atomic<std::size_t> consumed{0};
    std::atomic<bool> stop{false};
};

struct Slot {
    uv_poll_t handle{};
    int read_fd{-1};
    int write_fd{-1};
    Context* ctx{nullptr};
};

struct LoopState {
    uv_loop_t loop{};
    uv_async_t stop_async{};
    Slot slots[kMaxPairs];
    std::size_t pairs{0};
};

std::size_t env_size(const char* name, std::size_t fallback) {
    const char* raw = std::getenv(name);
    if (raw == nullptr || *raw == '\0') return fallback;
    return static_cast<std::size_t>(std::strtoull(raw, nullptr, 10));
}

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
        std::printf("libuv_affinity_failed what=%s tid=%ld cpu=%d errno=%d\n",
                    what, tid, cpu, errno);
        return false;
    }
    return true;
}

/// 调用线程累计 CPU 时间（秒）；优先 schedstat 的纳秒 runtime。
double thread_cpu_seconds() {
    const long tid = self_tid();
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%ld/schedstat", tid);
    std::FILE* sched = std::fopen(path, "r");
    if (sched != nullptr) {
        unsigned long long runtime_ns = 0;
        const int matched = std::fscanf(sched, "%llu", &runtime_ns);
        std::fclose(sched);
        if (matched == 1) return static_cast<double>(runtime_ns) / 1e9;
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

double read_loadavg() {
    std::FILE* file = std::fopen("/proc/loadavg", "r");
    if (file == nullptr) return -1.0;
    double load = -1.0;
    if (std::fscanf(file, "%lf", &load) != 1) load = -1.0;
    std::fclose(file);
    return load;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    if (values.size() % 2 == 0) return (values[mid - 1] + values[mid]) / 2.0;
    return values[mid];
}

double cv_percent(const std::vector<double>& values) {
    if (values.size() < 2) return 0.0;
    double sum = 0.0;
    for (double v : values) sum += v;
    const double mean = sum / static_cast<double>(values.size());
    if (mean <= 0.0) return 0.0;
    double sq = 0.0;
    for (double v : values) sq += (v - mean) * (v - mean);
    return std::sqrt(sq / static_cast<double>(values.size() - 1)) / mean * 100.0;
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

struct CpuSample {
    double user_s{0.0};
    double sys_s{0.0};
    double total() const { return user_s + sys_s; }
};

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

/// /proc/stat 聚合 cpu 行：total = 前 8 个计数之和；steal = vCPU 被宿主抢占。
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

void on_readable(uv_poll_t* handle, int status, int /*events*/) {
    if (status < 0) return;
    auto* slot = static_cast<Slot*>(handle->data);
    char byte = 0;
    const ssize_t got = ::read(slot->read_fd, &byte, sizeof(byte));
    if (got == 1) {
        slot->ctx->consumed.fetch_add(1, std::memory_order_release);
    } else if (got < 0 && errno != EAGAIN && errno != EINTR) {
        return;
    }
}

void on_stop_async(uv_async_t* handle) {
    auto* state = static_cast<LoopState*>(handle->data);
    uv_stop(&state->loop);
}

/// 唯一 loop 线程：注册 uv_poll → 阻塞 uv_run（等价单线程 epoll_wait）→ 清理。
void loop_thread(LoopState* state, int worker_cpu) {
    (void)bind_cpu("libuv-loop", 0, worker_cpu);
    if (uv_loop_init(&state->loop) != 0) {
        std::printf("libuv_loop_init_failed\n");
        return;
    }
    for (std::size_t i = 0; i < state->pairs; ++i) {
        Slot& slot = state->slots[i];
        if (uv_poll_init(&state->loop, &slot.handle, slot.read_fd) != 0) {
            std::printf("libuv_poll_init_failed index=%zu\n", i);
            return;
        }
        slot.handle.data = &slot;
        if (uv_poll_start(&slot.handle, UV_READABLE, on_readable) != 0) {
            std::printf("libuv_poll_start_failed index=%zu\n", i);
            return;
        }
    }
    state->stop_async.data = state;
    if (uv_async_init(&state->loop, &state->stop_async, on_stop_async) != 0) {
        std::printf("libuv_async_init_failed\n");
        return;
    }
    uv_run(&state->loop, UV_RUN_DEFAULT);
    for (std::size_t i = 0; i < state->pairs; ++i) {
        uv_poll_stop(&state->slots[i].handle);
        uv_close(reinterpret_cast<uv_handle_t*>(&state->slots[i].handle), nullptr);
    }
    uv_close(reinterpret_cast<uv_handle_t*>(&state->stop_async), nullptr);
    uv_run(&state->loop, UV_RUN_DEFAULT);
    (void)uv_loop_close(&state->loop);
}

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
    const std::size_t rounds = env_size("GO2CPP_BENCH_IO_POLL_ROUNDS", 15);
    const std::size_t window_ms =
        env_size("GO2CPP_BENCH_IO_POLL_WINDOW_MS", 200);
    const std::size_t latency_samples =
        env_size("GO2CPP_BENCH_IO_POLL_LATENCY", 100);
    const int writer_cpu = env_int("GO2CPP_BENCH_IO_POLL_WRITER_CPU", -1);
    const int worker_cpu = env_int("GO2CPP_BENCH_IO_POLL_WORKER_CPU", -1);
    if (pairs == 0 || pairs > kMaxPairs || rounds == 0 || window_ms == 0) {
        std::printf("libuv_poll_bad_config\n");
        return 1;
    }

    Context ctx;
    LoopState state;
    state.pairs = pairs;
    for (std::size_t i = 0; i < pairs; ++i) {
        int fds[2]{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
            std::printf("libuv_poll_socketpair_failed errno=%d\n", errno);
            return 1;
        }
        state.slots[i].read_fd = fds[0];
        state.slots[i].write_fd = fds[1];
        state.slots[i].ctx = &ctx;
        const int flags = ::fcntl(fds[1], F_GETFL, 0);
        (void)::fcntl(fds[1], F_SETFL, flags | O_NONBLOCK);
    }

    std::thread looper(loop_thread, &state, worker_cpu);
    // 分核：loop 线程在自身入口绑 worker_cpu；main（writer）在此绑 writer_cpu。
    const bool writer_bound = bind_cpu("writer", 0, writer_cpu);
    std::printf("libuv_affinity writer_cpu=%d worker_cpu=%d writer_bound=%d\n",
                writer_cpu, worker_cpu, writer_bound ? 1 : 0);
    // 预热：每对写 1 字节，等 reader 全部进入 uv_poll 就绪路径。
    {
        std::size_t warm = 0;
        for (std::size_t i = 0; i < pairs; ++i) {
            const char byte = 'w';
            if (::syscall(SYS_write, state.slots[i].write_fd, &byte, 1) == 1) {
                ++warm;
            }
        }
        (void)wait_consumed(ctx, warm, std::chrono::seconds(5));
    }

    std::printf(
        "libuv_poll_config pairs=%zu rounds=%zu window_ms=%zu latency=%zu "
        "loadavg=%.2f libuv=%s\n",
        pairs, rounds, window_ms, latency_samples, read_loadavg(),
        uv_version_string());

    std::vector<double> throughput;
    throughput.reserve(rounds);
    std::vector<double> writer_pcts;
    writer_pcts.reserve(rounds);
    std::vector<double> steal_pcts;
    steal_pcts.reserve(rounds);
    std::size_t total_written = 0;
    const std::size_t throughput_start_consumed =
        ctx.consumed.load(std::memory_order_acquire);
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
            const int fd = state.slots[cursor % pairs].write_fd;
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
                std::chrono::duration<double>(Clock::now() - slice_begin).count();
            if (slice_seconds > 0.0) {
                slice_ops.push_back(static_cast<double>(slice_written) /
                                    slice_seconds);
            }
        }
        const auto end_of_write = Clock::now();
        const CpuTotals stat_end = read_cpu_totals();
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
            wait_consumed(ctx, target, std::chrono::milliseconds(2000));
        const auto end = Clock::now();
        const double seconds = std::chrono::duration<double>(end - begin).count();
        const double raw_ops = static_cast<double>(written) / seconds;
        const double ops = median(slice_ops);
        total_written += written;
        throughput.push_back(ops);
        std::printf(
            "libuv_poll_round round=%zu written=%zu consumed=%zu "
            "elapsed_ms=%.1f write_ms=%.1f drained=%d slices=%zu "
            "raw_ops_per_sec=%.0f ops_per_sec=%.0f writer_cpu_ms=%.1f "
            "writer_pct=%.1f steal_pct=%.2f load_before=%.2f\n",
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

    const double mid = median(throughput);
    std::printf("libuv_poll_summary rounds=%zu median_ops_per_sec=%.0f cv=%.2f%%\n",
                throughput.size(), mid, cv_percent(throughput));
    std::printf(
        "libuv_writer writer_rounds=%zu writer_pct_median=%.1f "
        "writer_pct_min=%.1f writer_pct_max=%.1f\n",
        writer_pcts.size(), median(writer_pcts),
        writer_pcts.empty() ? -1.0
                            : *std::min_element(writer_pcts.begin(),
                                                writer_pcts.end()),
        writer_pcts.empty() ? -1.0
                            : *std::max_element(writer_pcts.begin(),
                                                writer_pcts.end()));
    std::printf(
        "libuv_steal steal_pct_median=%.2f steal_pct_max=%.2f\n",
        median(steal_pcts),
        steal_pcts.empty() ? -1.0
                           : *std::max_element(steal_pcts.begin(),
                                               steal_pcts.end()));

    const std::size_t throughput_end_consumed = ctx.consumed.load(std::memory_order_acquire);
    std::vector<double> latency_us;
    latency_us.reserve(latency_samples);
    for (std::size_t i = 0; i < latency_samples; ++i) {
        const std::size_t before = ctx.consumed.load(std::memory_order_acquire);
        const char byte = 'l';
        const auto t0 = Clock::now();
        if (::syscall(SYS_write, state.slots[i % pairs].write_fd, &byte, 1) != 1) {
            continue;
        }
        if (!wait_consumed(ctx, before + 1, std::chrono::milliseconds(2000))) {
            continue;
        }
        const auto t1 = Clock::now();
        latency_us.push_back(
            std::chrono::duration<double, std::micro>(t1 - t0).count());
    }
    std::printf(
        "libuv_poll_latency samples=%zu p50_us=%.1f p99_us=%.1f max_us=%.1f\n",
        latency_us.size(), percentile(latency_us, 0.50),
        percentile(latency_us, 0.99), percentile(latency_us, 1.0));

    const double cpu_total = cpu_end.total() - cpu_begin.total();
    std::printf(
        "libuv_poll_resources cpu_user_s=%.6f cpu_sys_s=%.6f wall_s=%.3f "
        "events=%zu ns_per_event=%.1f cpu_pct=%.1f maxrss_kb=%ld\n",
        cpu_end.user_s - cpu_begin.user_s, cpu_end.sys_s - cpu_begin.sys_s,
        wall_s, total_written,
        total_written == 0 ? 0.0
                           : cpu_total * 1e9 / static_cast<double>(total_written),
        wall_s > 0.0 ? cpu_total / wall_s * 100.0 : 0.0, maxrss_kb());

    const std::size_t consumed =
        throughput_end_consumed - throughput_start_consumed;
    std::printf(
        "libuv_poll_correctness written=%zu consumed=%zu exact=%d "
        "latency_samples=%zu\n",
        total_written, consumed, total_written == consumed ? 1 : 0,
        latency_us.size());

    uv_async_send(&state.stop_async);
    looper.join();
    for (std::size_t i = 0; i < pairs; ++i) {
        (void)::syscall(SYS_close, state.slots[i].read_fd);
        (void)::syscall(SYS_close, state.slots[i].write_fd);
    }
    return 0;
}
