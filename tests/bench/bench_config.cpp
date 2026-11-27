/**
 * @file tests/bench/bench_config.cpp
 * @brief config 模块最小基准：ConfigVar 热路径读取 + INI 事务加载（B2）。
 *
 * 场景 1：`ConfigVar<int>::GetValue()` N 次（ns/read，原子读 + 值副本）。
 * 场景 2：~20 行 INI 的 Parse + `Config::LoadFromIni`（us/load，交替两份文本）。
 * 口径：每 sample 独立计时，跨 sample 取 median/min，CV = 样本标准差/均值。
 * 运行：taskset -c 2 ./go2cpp_config_bench 100000 5；末尾附 loadavg（>2 不采信）。
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "go2cpp/config/config.hpp"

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

double RunGetValue(go2cpp::config::Config& config, std::uint64_t iters) {
    auto var = config.Lookup<int>("bench.counter", 42, "bench: getvalue 场景");
    if (!var) {
        std::fprintf(stderr, "[bench] Lookup<int>(bench.counter) 失败\n");
        std::exit(2);
    }
    std::uint64_t sum = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        sum += static_cast<std::uint64_t>(var->GetValue());
    }
    const auto end = Clock::now();
    g_sink += sum;
    const double ns =
        std::chrono::duration<double, std::nano>(end - begin).count();
    return ns / static_cast<double>(iters);
}

/// ~20 行 INI 夹具；variant_b 改写数值/字符串，避免 LoadFromIni 相等短路。
std::string BuildIni(bool variant_b) {
    std::string text;
    text.reserve(320);
    text += "# config bench fixture (20 行)\n";
    text += "[bench]\n";
    text += "counter = " + std::string(variant_b ? "43" : "42") + "\n";
    text += "limit = " + std::string(variant_b ? "2048" : "1024") + "\n";
    text += "ratio = " + std::string(variant_b ? "0.875" : "0.750") + "\n";
    text += "enabled = " + std::string(variant_b ? "false" : "true") + "\n";
    text += "label = " + std::string(variant_b ? "beta" : "alpha") + "\n";
    text += "unused_key = ignored\n";
    text += "[service]\n";
    text += "workers = " + std::string(variant_b ? "8" : "4") + "\n";
    text += "name = svc-bench\n";
    text += "note = 未注册键只参与解析\n";
    text += "[timeout]\n";
    text += "ms = 500\n";
    text += "retries = 3\n";
    text += "[log]\n";
    text += "level = info\n";
    text += "file = bench.log\n";
    text += "[cache]\n";
    text += "capacity = 4096\n";
    text += "ttl_s = 60\n";
    return text;
}

void RegisterFixture(go2cpp::config::Config& config) {
    if (!config.Lookup<int>("bench.counter", 0, "bench: int")) std::exit(2);
    if (!config.Lookup<int>("bench.limit", 0, "bench: int")) std::exit(2);
    if (!config.Lookup<double>("bench.ratio", 0.0, "bench: double")) std::exit(2);
    if (!config.Lookup<bool>("bench.enabled", false, "bench: bool")) std::exit(2);
    if (!config.Lookup<std::string>("bench.label", "", "bench: string")) std::exit(2);
    if (!config.Lookup<int>("service.workers", 0, "bench: int")) std::exit(2);
}

double RunIniLoad(go2cpp::config::Config& config, std::uint64_t iters) {
    const std::string text_a = BuildIni(false);
    const std::string text_b = BuildIni(true);
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        go2cpp::config::IniFile ini;
        std::string error;
        if (!ini.Parse((i & 1U) ? text_b : text_a, &error)) {
            std::fprintf(stderr, "[bench] IniFile::Parse 失败: %s\n", error.c_str());
            std::exit(3);
        }
        if (!config.LoadFromIni(ini, &error)) {
            std::fprintf(stderr, "[bench] LoadFromIni 失败: %s\n", error.c_str());
            std::exit(3);
        }
    }
    const auto end = Clock::now();
    const double us =
        std::chrono::duration<double, std::micro>(end - begin).count();
    return us / static_cast<double>(iters);
}

std::string ReadLoadAvg() {
    std::ifstream in("/proc/loadavg");
    if (!in) return "n/a";
    std::string one, five, fifteen;
    in >> one >> five >> fifteen;
    if (one.empty()) return "n/a";
    return one + " " + five + " " + fifteen;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t iters = 100000;
    std::uint64_t samples_count = 5;
    if (argc > 1) iters = std::strtoull(argv[1], nullptr, 10);
    if (argc > 2) samples_count = std::strtoull(argv[2], nullptr, 10);
    if (iters == 0 || samples_count == 0) {
        std::fprintf(stderr, "用法: %s [iters] [samples]（默认 100000 5）\n", argv[0]);
        return 1;
    }

    auto& config = go2cpp::config::Config::Instance();
    RegisterFixture(config);
    auto var = config.Lookup<int>("bench.counter", 42, "bench: getvalue 场景");
    (void)var->GetValue();  // 预热一次，排除首次原子读的冷分支

    std::vector<double> ns_samples;
    std::vector<double> us_samples;
    ns_samples.reserve(static_cast<std::size_t>(samples_count));
    us_samples.reserve(static_cast<std::size_t>(samples_count));
    for (std::uint64_t s = 0; s < samples_count; ++s) {
        ns_samples.push_back(RunGetValue(config, iters));
        us_samples.push_back(RunIniLoad(config, iters));
    }

    const Stats ns = Summarize(ns_samples);
    const Stats us = Summarize(us_samples);
    std::printf("# go2cpp_config_bench iters=%llu samples=%llu\n",
                static_cast<unsigned long long>(iters),
                static_cast<unsigned long long>(samples_count));
    std::printf("scenario=configvar_getvalue unit=ns/read median=%.2f min=%.2f "
                "cv=%.2f%% samples=%llu\n",
                ns.median, ns.min, ns.cv,
                static_cast<unsigned long long>(samples_count));
    std::printf("scenario=ini_parse_load unit=us/load median=%.3f min=%.3f "
                "cv=%.2f%% samples=%llu\n",
                us.median, us.min, us.cv,
                static_cast<unsigned long long>(samples_count));
    std::printf("loadavg=%s\n", ReadLoadAvg().c_str());
    return 0;
}
