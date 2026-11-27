/**
 * @file bench_encoding.cpp
 * @brief encoding 模块最小基准：hex / base64 / csv 编解码固定工作量（C-4.3 B 组）。
 *
 * 口径：每个场景固定迭代次数，sample 内一次跑完再除以 op 数；进程内跑
 * samples 轮（默认 5），输出 median/min/CV。外层再跑 5 个进程取跨进程
 * median/CV（报告口径，与 c42 一致）。
 * 运行：taskset -c 2 ./go2cpp_bench_encoding [samples=5] [scale_pct=100]
 * 窗口：默认参数下 hex/base64 约 0.2-0.5 s/轮，csv 约 0.2-0.4 s/轮。
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "go2cpp/encoding/base64.hpp"
#include "go2cpp/encoding/csv.hpp"
#include "go2cpp/encoding/hex.hpp"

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

/// 固定 32 字节负载（含非 ASCII，覆盖 hex/base64 全字节域）。
const std::string& Payload32() {
    static const std::string payload = [] {
        std::string s;
        s.reserve(32);
        for (int i = 0; i < 32; ++i) s.push_back(static_cast<char>((i * 37 + 11) & 0xff));
        return s;
    }();
    return payload;
}

double RunHex(std::uint64_t iters) {
    const std::string& payload = Payload32();
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const std::string encoded = go2cpp::encoding::Hex::EncodeToString(payload);
        std::string decoded;
        const auto error = go2cpp::encoding::Hex::Decode(decoded, encoded);
        if (error != nullptr) {
            std::fprintf(stderr, "[bench_encoding] hex decode 失败\n");
            std::exit(2);
        }
        sink += encoded.size() + decoded.size();
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

double RunBase64(std::uint64_t iters) {
    const std::string& payload = Payload32();
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const std::string encoded =
            go2cpp::encoding::StdEncoding.EncodeToString(payload);
        std::string decoded;
        const auto error = go2cpp::encoding::StdEncoding.Decode(decoded, encoded);
        if (error != nullptr) {
            std::fprintf(stderr, "[bench_encoding] base64 decode 失败\n");
            std::exit(2);
        }
        sink += encoded.size() + decoded.size();
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// csv：一条 10 字段记录「Writer 编 + Reader 解」算 1 次，默认 10 万条 = 100 万字段。
double RunCsv(std::uint64_t iters) {
    const std::vector<std::string> record = {"alpha",   "beta",  "gamma", "delta", "epsilon",
                                             "zeta",    "eta",   "theta", "iota",  "kappa"};
    std::uint64_t sink = 0;
    go2cpp::encoding::CsvWriter writer;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        writer.Reset();
        if (writer.Write(record) != nullptr) {
            std::fprintf(stderr, "[bench_encoding] csv write 失败\n");
            std::exit(2);
        }
        go2cpp::encoding::CsvReader reader(writer.Str());
        const auto result = reader.Read();
        if (result.error != nullptr || result.eof) {
            std::fprintf(stderr, "[bench_encoding] csv read 失败\n");
            std::exit(2);
        }
        sink += result.record.size();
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
    const Scenario scenarios[] = {
        {"hex_encode_decode_32b", &RunHex, 1000000ULL * k / 100},
        {"base64_encode_decode_32b", &RunBase64, 2000000ULL * k / 100},
        {"csv_encode_decode_10f", &RunCsv, 400000ULL * k / 100},
    };
    for (const Scenario& scenario : scenarios) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        for (int i = 0; i < samples; ++i) {
            values.push_back(scenario.run(scenario.iters));
        }
        Report("encoding", scenario, Summarize(values), values);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
