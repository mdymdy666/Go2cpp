/**
 * @file bench_tools_parse.cpp
 * @brief tools 模块第三件套：CLI 参数解析的 L2/L3/L4/L5 证据（独立可执行）。
 *
 * 运行：g++ -O2 -std=c++17 -I tools/cli tests/tools/bench_tools_parse.cpp \
 *          tools/cli/args.cpp -o /tmp/tools9/bench_parse -pthread && /tmp/tools9/bench_parse
 */

#include "args.hpp"
#include "cli.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <initializer_list>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using go2cpp::cli::CliError;
using go2cpp::cli::ExitCode;
using go2cpp::cli::OptionSpec;
using go2cpp::cli::ParseArgs;
using go2cpp::cli::ParsedArgs;

ParsedArgs ParseOrNull(const std::vector<std::string>& args, std::initializer_list<OptionSpec> specs,
                       std::size_t pos_min, std::size_t pos_max, bool* ok) {
    try {
        ParsedArgs out = ParseArgs(args, specs, pos_min, pos_max);
        *ok = true;
        return out;
    } catch (const CliError& error) {
        *ok = false;
        return ParsedArgs{};
    }
}

double NsPerOp(std::chrono::steady_clock::duration elapsed, std::size_t iterations) {
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()) /
           static_cast<double>(iterations);
}

}  // namespace

int main() {
    std::size_t failures = 0;

    // ---- L2: 1e6 次同一组参数 ----
    const std::vector<std::string> l2_args = {"--pid", "1234", "--socket", "/tmp/x.sock",
                                              "--timeout", "5000", "--json"};
    {
        constexpr std::size_t kIterations = 1000000;
        bool ok = false;
        for (int warm = 0; warm < 1000; ++warm) {
            (void)ParseOrNull(l2_args,
                              {{"--pid", "PID", "pid", true},
                               {"--socket", "PATH", "socket", false},
                               {"--timeout", "MS", "timeout", false},
                               {"--json", "", "json", false}},
                              0, 0, &ok);
        }
        const auto begin = std::chrono::steady_clock::now();
        std::size_t checks = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            const ParsedArgs parsed = ParseOrNull(
                l2_args,
                {{"--pid", "PID", "pid", true},
                 {"--socket", "PATH", "socket", false},
                 {"--timeout", "MS", "timeout", false},
                 {"--json", "", "json", false}},
                0, 0, &ok);
            checks += parsed.values.size();
        }
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        if (!ok || checks != 4 * kIterations) {
            ++failures;
        }
        std::printf("L2 iterations=%zu ok=%d checks=%zu ns_per_op=%.1f\n", kIterations, ok ? 1 : 0,
                    checks, NsPerOp(elapsed, kIterations));
    }

    // ---- L3: 10 万随机 token，固定种子 ----
    {
        constexpr std::size_t kCases = 100000;
        std::mt19937_64 rng(20261129ULL);
        const char* pool[] = {"--pid",    "1234",   "--socket", "/tmp/a.sock", "--timeout",
                              "5000",     "--json", "--bogus",  "--pid=42",    "extra",
                              "--",       "-h",     "--help",   "0",           "-7"};
        std::size_t rejected = 0;
        for (std::size_t i = 0; i < kCases; ++i) {
            const std::size_t n = 1 + static_cast<std::size_t>(rng() % 6);
            std::vector<std::string> args;
            args.reserve(n);
            for (std::size_t k = 0; k < n; ++k) {
                args.emplace_back(pool[rng() % (sizeof(pool) / sizeof(pool[0]))]);
            }
            bool ok = false;
            const ParsedArgs parsed = ParseOrNull(
                args,
                {{"--pid", "PID", "pid", true},
                 {"--socket", "PATH", "socket", false},
                 {"--timeout", "MS", "timeout", false},
                 {"--json", "", "json", false}},
                0, 1, &ok);
            if (!ok) {
                ++rejected;
            } else if (!parsed.help_requested && parsed.positional.size() > 1) {
                ++failures;
            }
        }
        std::printf("L3 cases=%zu seed=20261129 rejected=%zu failures=%zu\n", kCases, rejected,
                    failures);
    }

    // ---- L4: 3 个真实场景（status / migrate restore / replay record）----
    {
        constexpr std::size_t kIterations = 200000;
        const std::vector<std::string> status_args = {"--pid", "4321", "--json"};
        const std::vector<std::string> migrate_args = {"restore", "/tmp/fiber.mig", "--out",
                                                       "/tmp/f2.mig", "--force"};
        const std::vector<std::string> replay_args = {"record", "/tmp/run.g2cr", "--out",
                                                      "/tmp/rec.g2cr", "--mode", "record"};
        bool ok = false;
        auto bench = [&](const char* name, const std::vector<std::string>& args,
                         std::initializer_list<OptionSpec> specs, std::size_t pos_min,
                         std::size_t pos_max) {
            for (int warm = 0; warm < 500; ++warm) {
                (void)ParseOrNull(args, specs, pos_min, pos_max, &ok);
            }
            const auto begin = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < kIterations; ++i) {
                const ParsedArgs parsed = ParseOrNull(args, specs, pos_min, pos_max, &ok);
                if (!ok || parsed.positional.size() != pos_min) {
                    ++failures;
                }
            }
            const auto elapsed = std::chrono::steady_clock::now() - begin;
            std::printf("L4 scenario=%s iterations=%zu ns_per_op=%.1f\n", name, kIterations,
                        NsPerOp(elapsed, kIterations));
        };
        bench("status", status_args,
              {{"--pid", "PID", "pid", true},
               {"--socket", "PATH", "socket", false},
               {"--timeout", "MS", "timeout", false},
               {"--json", "", "json", false}},
              0, 0);
        bench("migrate-restore", migrate_args,
              {{"--out", "FILE", "out", false},
               {"--force", "", "force", false},
               {"--timeout", "MS", "timeout", false}},
              2, 2);
        bench("replay-record", replay_args,
              {{"--out", "FILE", "out", true},
               {"--mode", "MODE", "mode", false},
               {"--rate", "N", "rate", false},
               {"--verbose", "", "verbose", false}},
              2, 2);
    }

    // ---- L5: 4 线程混合（合法 + 非法），无线程间共享 ----
    {
        constexpr std::size_t kThreads = 4;
        constexpr std::size_t kPerThread = 100000;
        std::atomic<std::size_t> total_errors{0};
        std::atomic<std::size_t> total_ok{0};
        const auto begin = std::chrono::steady_clock::now();
        std::vector<std::thread> threads;
        for (std::size_t t = 0; t < kThreads; ++t) {
            threads.emplace_back([t, &total_errors, &total_ok] {
                std::mt19937_64 rng(20261129ULL + t);
                for (std::size_t i = 0; i < kPerThread; ++i) {
                    const bool valid = (rng() % 100) < 85;
                    std::vector<std::string> args = {"--pid", "77", "--json"};
                    if (!valid) {
                        args.push_back("--bogus");
                    }
                    bool ok = false;
                    (void)ParseOrNull(
                        args,
                        {{"--pid", "PID", "pid", true},
                         {"--socket", "PATH", "socket", false},
                         {"--timeout", "MS", "timeout", false},
                         {"--json", "", "json", false}},
                        0, 0, &ok);
                    if (ok) {
                        total_ok.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        total_errors.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        const std::size_t total = kThreads * kPerThread;
        std::printf("L5 threads=%zu iterations=%zu ok=%zu rejected=%zu ns_per_op=%.1f\n", kThreads,
                    total, total_ok.load(), total_errors.load(), NsPerOp(elapsed, total));
        if (total_ok.load() + total_errors.load() != total || total_errors.load() == 0) {
            ++failures;
        }
    }

    std::printf("failures=%zu\n", failures);
    return failures == 0 ? 0 : 1;
}
