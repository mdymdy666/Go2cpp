/**
 * @file bench_reflect.cpp
 * @brief reflect 模块最小基准：6 字段结构体的二进制 / 文本编解码。
 *
 * 复用 tests/reflect/test_reflect_codec.cpp 的 FieldList 特化构造；默认
 * 166666 条 × 6 字段 ≈ 100 万字段/轮。口径：固定迭代，进程内 samples 轮
 * 取 median/min/CV，外层 5 进程取跨进程 median/CV。
 * 运行：taskset -c 2 ./go2cpp_bench_reflect [samples=5] [scale_pct=100]
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "go2cpp/reflect/codec.hpp"
#include "go2cpp/reflect/field.hpp"
#include "go2cpp/reflect/type.hpp"

namespace benchmsg {

struct PlayerState {
    std::uint64_t player_id = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t hp = 0;
    std::string name;
    std::uint32_t flags = 0;
};

}  // namespace benchmsg

namespace go2cpp::reflect {

template <>
struct FieldList<benchmsg::PlayerState> {
    static constexpr TypeId kId = 101;
    static constexpr const char* kName = "PlayerState";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, player_id),
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, x),
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, y),
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, hp),
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, name),
            GO2CPP_REFLECT_FIELD(benchmsg::PlayerState, flags),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::reflect::Compression;
using go2cpp::reflect::Encoding;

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

void EnsureRegistered() {
    const go2cpp::reflect::TypeId id = go2cpp::reflect::TypeRegistry::Instance().RegisterWithId(
        101, "PlayerState", sizeof(benchmsg::PlayerState));
    if (id == go2cpp::reflect::kUnknownType) {
        std::fprintf(stderr, "[bench_reflect] TypeRegistry 注册失败\n");
        std::exit(2);
    }
}

benchmsg::PlayerState MakeValue(std::uint64_t i) {
    benchmsg::PlayerState value;
    value.player_id = 0x100000000ULL + i;
    value.x = static_cast<std::int32_t>(i % 1000);
    value.y = -static_cast<std::int32_t>(i % 997);
    value.hp = static_cast<std::uint32_t>(i % 100);
    value.name = "player-" + std::to_string(i % 1000);
    value.flags = static_cast<std::uint32_t>(i & 0x7f);
    return value;
}

/// Encode + Decode 各一次算 1 条记录；encoding 决定二进制/文本。
double RunCodec(std::uint64_t iters, Encoding encoding) {
    const benchmsg::PlayerState value = MakeValue(12345);
    std::vector<std::uint8_t> bytes;
    benchmsg::PlayerState restored;
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        auto status = go2cpp::reflect::ReflectCodec::Encode(
            value, bytes, encoding, Compression::kNone,
            go2cpp::reflect::WireFormat::kCompact);
        if (status != go2cpp::reflect::CodecStatus::kOk) {
            std::fprintf(stderr, "[bench_reflect] encode 失败 (encoding=%d)\n",
                         static_cast<int>(encoding));
            std::exit(2);
        }
        status = go2cpp::reflect::ReflectCodec::Decode(bytes, restored);
        if (status != go2cpp::reflect::CodecStatus::kOk) {
            std::fprintf(stderr, "[bench_reflect] decode 失败 (encoding=%d)\n",
                         static_cast<int>(encoding));
            std::exit(2);
        }
        sink += restored.player_id;
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

struct Scenario {
    const char* name;
    std::uint64_t iters;
    Encoding encoding;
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
    EnsureRegistered();
    const std::uint64_t k = static_cast<std::uint64_t>(scale);
    const Scenario scenarios[] = {
        {"binary_encode_decode_6f", 833333ULL * k / 100, Encoding::kBinary},
        {"text_encode_decode_6f", 833333ULL * k / 100, Encoding::kText},
    };
    for (const Scenario& scenario : scenarios) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        for (int i = 0; i < samples; ++i) {
            values.push_back(RunCodec(scenario.iters, scenario.encoding));
        }
        Report("reflect", scenario, Summarize(values), values);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
