/**
 * @file bench_os.cpp
 * @brief os 模块最小基准：os::File 写读 / os::ReadDir 遍历 / os::Process spawn。
 *
 * 全部走真实文件系统与真实子进程（/tmp 临时目录，进程退出时清理）。
 * 口径：固定迭代，sample 内一次跑完再除 op 数；进程内 samples 轮取
 * median/min/CV，外层 5 进程取跨进程 median/CV。
 * 运行：taskset -c 2 ./go2cpp_bench_os [samples=5] [scale_pct=100]
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>  // getpid：MinGW/MSVC 的 CRT 都导出 POSIX 别名
#else
#include <unistd.h>
#endif

#include "go2cpp/os/dir.hpp"
#include "go2cpp/os/file.hpp"
#include "go2cpp/os/proc.hpp"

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

std::string MakeRoot() {
    static const std::string root = [] {
        std::string path = "/tmp/go2cpp_bench_os_" + std::to_string(::getpid());
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        return path;
    }();
    return root;
}

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[bench_os] %s 失败\n", what);
        std::exit(2);
    }
}

/// 文件写读：同一个 4 KiB 文件反复 Seek(0)→WriteAll→Seek(0)→Read。
double RunFileRw(std::uint64_t iters) {
    const std::string path = MakeRoot() + "/rw.bin";
    go2cpp::os::File file;
    Check(go2cpp::os::File::Create(path, 0644, &file).ok(), "File::Create");
    const std::array<char, 4096> payload = [] {
        std::array<char, 4096> buf{};
        for (std::size_t i = 0; i < buf.size(); ++i) buf[i] = static_cast<char>(i & 0xff);
        return buf;
    }();
    std::array<char, 4096> read_back{};
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        Check(file.Seek(0, SEEK_SET) == 0, "Seek(write)");
        Check(file.WriteAll(payload.data(), payload.size()) == payload.size(), "WriteAll");
        Check(file.Seek(0, SEEK_SET) == 0, "Seek(read)");
        const ssize_t got = file.Read(read_back.data(), read_back.size());
        Check(got == static_cast<ssize_t>(read_back.size()), "Read");
        sink += static_cast<std::uint64_t>(got);
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// 目录遍历：预建 128 个 0 字节文件，每次 ReadDir 全量列出。
double RunReadDir(std::uint64_t iters) {
    const std::string dir = MakeRoot() + "/tree";
    std::filesystem::create_directories(dir);
    for (int i = 0; i < 128; ++i) {
        std::FILE* fp = std::fopen((dir + "/f" + std::to_string(i)).c_str(), "w");
        if (fp != nullptr) std::fclose(fp);
    }
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        std::vector<go2cpp::os::DirEntry> entries;
        Check(go2cpp::os::ReadDir(dir, &entries).ok(), "ReadDir");
        sink += entries.size();
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// 进程 spawn：/bin/true，spawn + Wait 算一次（含 fork/exec/wait4 全链路）。
double RunSpawn(std::uint64_t iters) {
    go2cpp::os::ProcessOptions options;
    options.argv = {"/bin/true"};
    options.stdin_mode = go2cpp::os::StdioMode::kNull;
    options.stdout_mode = go2cpp::os::StdioMode::kNull;
    options.stderr_mode = go2cpp::os::StdioMode::kNull;
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        go2cpp::os::Process process;
        const auto spawn = go2cpp::os::Process::Spawn(options, &process);
        Check(spawn.ok(), "Process::Spawn");
        const auto waited = process.Wait(go2cpp::os::kWaitForever);
        Check(waited.ok(), "Process::Wait");
        sink += 1;
    }
    const auto end = Clock::now();
    g_sink += sink;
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
    const std::string root = MakeRoot();
    const Scenario scenarios[] = {
        {"file_write_read_4k", &RunFileRw, 60000ULL * k / 100},
        {"readdir_128_entries", &RunReadDir, 4000ULL * k / 100},
        {"process_spawn_true", &RunSpawn, 150ULL * k / 100},
    };
    for (const Scenario& scenario : scenarios) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        for (int i = 0; i < samples; ++i) {
            values.push_back(scenario.run(scenario.iters));
        }
        Report("os", scenario, Summarize(values), values);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    std::filesystem::remove_all(root);
    return 0;
}
