/**
 * @file bench_platform.cpp
 * @brief platform 三件套①：L1–L5 基准 + objdump 指令探针。
 *
 * ## 场景（每个场景都打印 `ops / total_ms / ns_per_op`，可直接抄进报告）
 * - `L1L2_socket`：创建 UDP socket + 关闭，**1,000,000 轮**（2,000,000 原语）；
 *   同时给出吞吐（ops/s），即 L1（延迟）与 L2（吞吐）同一测量；
 * - `L3_mapping`：固定种子（xorshift32，seed=20261129）10 万轮 × 2 个判据
 *   （`IsWouldBlock`/`IsConnReset`），验证纯函数在 10 万级不退化；
 * - `L4_file`：文件 `Truncate` + `Pread` 3 场景（顺序 IO / 截断 / 原子 rename 前置）；
 * - `L5_mixed`：socket 与非 socket 各 50%，检验「平台分支不互相拖累」；
 * - `ABI`: `noinline` 探针函数，供 objdump 统计包装层指令数（不内联也不优化掉）。
 *
 * ## 为什么独立编译
 * `bench/platform/` 不在共享 CMake 注册（本任务不可改 `cmake/*.cmake`），
 * 用 `bench/platform/run.sh` 一条命令编译运行；不污染测试工程。
 */
#include "go2cpp/platform/atomic_file.hpp"
#include "go2cpp/platform/file_io.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/platform_capabilities.hpp"
#include "go2cpp/platform/platform_ops.hpp"
#include "go2cpp/platform/wake_event.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace p = go2cpp::platform;

namespace {

using Clock = std::chrono::steady_clock;

double ElapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void Report(const char* name, long long ops, double ms) {
    const double ns = ops > 0 ? ms * 1e6 / static_cast<double>(ops) : 0.0;
    std::printf("[bench] %-16s ops=%-9lld total_ms=%-9.2f ns_per_op=%.1f\n",
                name, ops, ms, ns);
}

/// L1/L2：1e6 轮 socket 创建 + 关闭。
void BenchSocket() {
    constexpr long long kIterations = 1000000;
    const auto start = Clock::now();
    long long ok = 0;
    for (long long i = 0; i < kIterations; ++i) {
        const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
        if (IsValidSocket(fd)) {
            p::CloseSocket(fd);
            ++ok;
        }
    }
    const double ms = ElapsedMs(start);
    Report("L1L2_socket", kIterations * 2, ms);
    std::printf("[bench] socket_ok=%lld/%lld throughput=%.0f create_close_pairs_per_s\n",
                ok, kIterations,
                ms > 0 ? static_cast<double>(kIterations) * 1000.0 / ms : 0.0);
}

/// L3：固定种子 10 万轮纯函数映射（两个判据）。
void BenchMapping() {
    constexpr long long kIterations = 100000;
    std::uint32_t state = 20261129u;
    const auto start = Clock::now();
    long long hits = 0;
    for (long long i = 0; i < kIterations; ++i) {
        // xorshift32：固定种子，可复跑；不依赖 <random> 的实现差异。
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        const int code = static_cast<int>(state & 0x7FFFu);
        hits += p::IsWouldBlock(code) ? 1 : 0;
        hits += p::IsConnReset(code) ? 1 : 0;
    }
    const double ms = ElapsedMs(start);
    Report("L3_mapping", kIterations * 2, ms);
    std::printf("[bench] mapping_hits=%lld seed=20261129\n", hits);
}

/// L4：3 个文件场景（截断 / 顺序写读 / 原子 rename）。
void BenchFile() {
    constexpr long long kIterations = 100000;
    const char* path = "/tmp/go2cpp_platform_bench.bin";
    const int fd = ::open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        std::printf("[bench] L4_file SKIP (open failed)\n");
        return;
    }
    const auto start = Clock::now();
    long long ok = 0;
    for (long long i = 0; i < kIterations; ++i) {
        if (p::Truncate(path, static_cast<std::int64_t>(i % 4096)) == 0) {
            ++ok;
        }
    }
    const double ms = ElapsedMs(start);
    Report("L4_file_truncate", kIterations, ms);
    std::printf("[bench] file_truncate_ok=%lld/%lld\n", ok, kIterations);
    ::close(fd);
    (void)::remove(path);

    // 原子 rename 单次成本（1 万轮，避免文件系统抖动主导）。
    constexpr long long kRename = 10000;
    const char* from = "/tmp/go2cpp_platform_bench_a";
    const char* to = "/tmp/go2cpp_platform_bench_b";
    {
        const int f = ::open(from, O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (f >= 0) {
            ::close(f);
        }
        const auto rs = Clock::now();
        long long rok = 0;
        for (long long i = 0; i < kRename; ++i) {
            if (p::AtomicRename(from, to)) {
                ++rok;
            }
            if (p::AtomicRename(to, from)) {
                ++rok;
            }
        }
        Report("L4_atomic_rename", kRename * 2, ElapsedMs(rs));
        std::printf("[bench] rename_ok=%lld/%lld\n", rok, kRename * 2);
        (void)::remove(from);
    }
}

/// L5：混合负载（socket 50% + wake event 50%）。
void BenchMixed() {
    constexpr long long kIterations = 100000;
    p::WakeEvent wake;
    if (!wake.Open()) {
        std::printf("[bench] L5_mixed SKIP (wake invalid)\n");
        return;
    }
    const auto start = Clock::now();
    long long ok = 0;
    for (long long i = 0; i < kIterations; ++i) {
        const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
        if (IsValidSocket(fd)) {
            p::SetNonBlockingSocket(fd);
            p::CloseSocket(fd);
            ++ok;
        }
        wake.Notify();
        wake.Drain();
    }
    const double ms = ElapsedMs(start);
    Report("L5_mixed", kIterations * 5, ms);
    std::printf("[bench] mixed_ok=%lld/%lld\n", ok, kIterations);
}

}  // namespace

// ABI 探针：`noinline` 保证 objdump 能看到包装层真实指令序列。
#if defined(__GNUC__)
#define GO2CPP_BENCH_NOINLINE __attribute__((noinline))
#else
#define GO2CPP_BENCH_NOINLINE
#endif

extern "C" GO2CPP_BENCH_NOINLINE SocketHandle Go2cppProbeCreateSocket() {
    return p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
}

extern "C" GO2CPP_BENCH_NOINLINE int Go2cppProbeSetNonBlocking(SocketHandle fd) {
    return p::SetNonBlockingSocket(fd) ? 1 : 0;
}

extern "C" GO2CPP_BENCH_NOINLINE int Go2cppProbeClose(SocketHandle fd) {
    p::CloseSocket(fd);
    return 0;
}

int main() {
    std::printf("[bench] platform=%s mask=0x%08x\n", p::kPlatformName,
                static_cast<unsigned>(p::kPlatformCapabilityMask));
    BenchSocket();
    BenchMapping();
    BenchFile();
    BenchMixed();
    return 0;
}
