/**
 * @file bench_os_syscalls.cpp
 * @brief 独立微基准：`os` spawn / stat / batch vs libuv / Boost.Process。
 *
 * ## 为什么单独一个 main
 *
 * `go2cpp_os_test` 混了 25 个场景，无法隔离单路径；本文件只做计时，手工编译：
 *
 * ```bash
 * g++ -O3 -DNDEBUG -std=c++20 -Iinclude tests/os/bench_os_syscalls.cpp \
 *     -L.build-os9 -lgo2cpp_os -lgo2cpp_config -Wl,-rpath,$PWD/.build-os9 \
 *     -luv -lpthread -o .build-os9/bench_os_syscalls
 * ```
 *
 * 5 轮，每轮输出 ns/op（spawn 为 us/次）；主函数最后打印中位与 CV。
 * 进程启动都用继承 stdio（libuv 默认即继承；`os` 显式设 kInherit）保证同口径。
 */
#include <boost/process.hpp>
#include <uv.h>

#include "go2cpp/os/os.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace os = go2cpp::os;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kSpawnIters = 50;      // 每轮 50 次 spawn（~70ms）
constexpr int kStatIters = 20000;    // 每轮 2 万次 stat（L3 规模 10 万 = 5 轮）
constexpr int kBatchNames = 100;     // 批量 100 项
constexpr int kBatchIters = 200;     // 每轮 2 万项

volatile int g_sink = 0;

template <typename Fn>
double TimeOps(int iters, Fn&& fn) {
    const auto start = Clock::now();
    for (int i = 0; i < iters; ++i) {
        fn(i);
    }
    const auto end = Clock::now();
    return std::chrono::duration<double, std::nano>(end - start).count() /
           static_cast<double>(iters);
}

struct Summary {
    double median{0};
    double cv{0};
};

Summary MedianCv(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    const double median = samples[samples.size() / 2];
    double mean = 0;
    for (double s : samples) {
        mean += s;
    }
    mean /= static_cast<double>(samples.size());
    double var = 0;
    for (double s : samples) {
        var += (s - mean) * (s - mean);
    }
    var /= static_cast<double>(samples.size());
    return {median, std::sqrt(var) / mean * 100.0};
}

// ---- os ----

bool OsSpawnOnce() {
    os::ProcessOptions opts;
    opts.argv = {"/bin/true"};
    opts.stdin_mode = os::StdioMode::kInherit;
    opts.stdout_mode = os::StdioMode::kInherit;
    opts.stderr_mode = os::StdioMode::kInherit;
    // 用 Spawn+Wait 而不是 Run：Run 的 poll 状态机为「排空双流 + 超时阶梯」
    // 设计，每轮有 poll 唤醒延迟（实测 5.96ms vs 1.4ms），不是启动本身成本。
    // libuv/Boost 都是「spawn 后 wait」单路径，这里同口径。
    auto process = os::Spawn(opts);
    if (!process) {
        return false;
    }
    return process->Wait().ok();
}

bool OsStat(const std::string& path) {
    struct stat st {};
    return os::StatPath(path, &st).ok();
}

std::size_t OsBatch(const std::string& dir, const std::vector<std::string>& names) {
    std::vector<os::StatBatchEntry> entries;
    if (!os::StatManyInDir(dir, names, &entries).ok()) {
        return 0;
    }
    std::size_t ok = 0;
    for (const auto& entry : entries) {
        ok += entry.status.ok() ? 1 : 0;
    }
    return ok;
}

// ---- libuv ----

struct UvSpawnState {
    uv_loop_t loop{};
    uv_process_t proc{};
};

void UvExitCb(uv_process_t* proc, int64_t /*status*/, int /*sig*/) {
    uv_close(reinterpret_cast<uv_handle_t*>(proc), nullptr);
}

bool UvSpawnOnce() {
    UvSpawnState state;
    if (uv_loop_init(&state.loop) != 0) {
        return false;
    }
    char* args[] = {const_cast<char*>("/bin/true"), nullptr};
    uv_process_options_t options{};
    options.exit_cb = UvExitCb;
    options.file = "/bin/true";
    options.args = args;
    state.proc.data = &state;
    if (uv_spawn(&state.loop, &state.proc, &options) != 0) {
        uv_loop_close(&state.loop);
        return false;
    }
    while (uv_loop_alive(&state.loop) != 0) {
        uv_run(&state.loop, UV_RUN_ONCE);
    }
    return uv_loop_close(&state.loop) == 0;
}

bool UvStat(const std::string& path) {
    uv_fs_t request;
    const int result = uv_fs_stat(nullptr, &request, path.c_str(), nullptr);
    uv_fs_req_cleanup(&request);
    return result == 0;
}

// ---- Boost.Process v2 ----

bool BoostSpawnOnce() {
    try {
        boost::process::system("/bin/true");
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/os_bench_XXXXXX";
    const char* dir = mkdtemp(tmpl);
    if (dir == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 2;
    }
    std::vector<std::string> names;
    names.reserve(kBatchNames);
    for (int i = 0; i < kBatchNames; ++i) {
        names.push_back("f" + std::to_string(i));
        const std::string path = std::string(dir) + "/" + names.back();
        FILE* file = std::fopen(path.c_str(), "w");
        if (file != nullptr) {
            std::fputc('x', file);
            std::fclose(file);
        }
    }
    const std::string missing = std::string(dir) + "/missing";
    const std::string first = std::string(dir) + "/f0";

    std::vector<double> os_spawn, uv_spawn, boost_spawn, os_stat, uv_stat,
        os_batch, os_loopstat, os_enoent, uv_enoent;
    const int kRounds = 5;
    for (int round = 0; round < kRounds; ++round) {
        const double s_os = TimeOps(kSpawnIters, [](int) { g_sink += OsSpawnOnce(); });
        const double s_uv = TimeOps(kSpawnIters, [](int) { g_sink += UvSpawnOnce(); });
        const double s_boost = TimeOps(kSpawnIters, [](int) { g_sink += BoostSpawnOnce(); });
        const double t_os = TimeOps(kStatIters, [&](int) { g_sink += OsStat(first); });
        const double t_uv = TimeOps(kStatIters, [&](int) { g_sink += UvStat(first); });
        const double t_batch = TimeOps(kBatchIters,
                                       [&](int) { g_sink += static_cast<int>(OsBatch(dir, names)); }) /
                               static_cast<double>(kBatchNames);
        const double t_loop = TimeOps(kBatchIters * kBatchNames, [&](int) {
            g_sink += OsStat(first);
        });
        const double e_os = TimeOps(kStatIters, [&](int) { g_sink += OsStat(missing); });
        const double e_uv = TimeOps(kStatIters, [&](int) { g_sink += UvStat(missing); });

        os_spawn.push_back(s_os / 1000.0);
        uv_spawn.push_back(s_uv / 1000.0);
        boost_spawn.push_back(s_boost / 1000.0);
        os_stat.push_back(t_os);
        uv_stat.push_back(t_uv);
        os_batch.push_back(t_batch);
        os_loopstat.push_back(t_loop);
        os_enoent.push_back(e_os);
        uv_enoent.push_back(e_uv);
        std::printf(
            "[bench] round=%d os_spawn=%.1fus uv_spawn=%.1fus boost_spawn=%.1fus "
            "os_stat=%.1fns uv_stat=%.1fns os_batch=%.1fns/item os_loop=%.1fns "
            "os_enoent=%.1fns uv_enoent=%.1fns\n",
            round + 1, os_spawn.back(), uv_spawn.back(), boost_spawn.back(),
            os_stat.back(), uv_stat.back(), os_batch.back(), os_loopstat.back(),
            os_enoent.back(), uv_enoent.back());
    }

    struct Row {
        const char* name;
        std::vector<double>* samples;
        const char* unit;
    };
    const Row rows[] = {
        {"os_spawn", &os_spawn, "us"},           {"uv_spawn", &uv_spawn, "us"},
        {"boost_spawn", &boost_spawn, "us"},     {"os_stat", &os_stat, "ns"},
        {"uv_stat", &uv_stat, "ns"},             {"os_batch_item", &os_batch, "ns"},
        {"os_loop_stat_item", &os_loopstat, "ns"},
        {"os_enoent", &os_enoent, "ns"},         {"uv_enoent", &uv_enoent, "ns"},
    };
    std::printf("\n[bench][5-round median/cv]\n");
    for (const auto& row : rows) {
        const Summary summary = MedianCv(*row.samples);
        std::printf("%-18s median=%.2f%s cv=%.2f%%\n", row.name, summary.median,
                    row.unit, summary.cv);
    }
    std::printf(
        "\n[bench][ratios] os/uv_spawn=%.2fx os/boost_spawn=%.2fx "
        "os/uv_stat=%.2fx os/uv_enoent=%.2fx batch/loop=%.2fx\n",
        MedianCv(os_spawn).median / MedianCv(uv_spawn).median,
        MedianCv(os_spawn).median / MedianCv(boost_spawn).median,
        MedianCv(os_stat).median / MedianCv(uv_stat).median,
        MedianCv(os_enoent).median / MedianCv(uv_enoent).median,
        MedianCv(os_batch).median / MedianCv(os_loopstat).median);

    for (const auto& name : names) {
        std::remove((std::string(dir) + "/" + name).c_str());
    }
    std::remove(dir);
    std::printf("[bench] sink=%d\n", g_sink);
    return 0;
}
