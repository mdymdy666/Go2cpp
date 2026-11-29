/**
 * @file bench_reflect_r9.cpp
 * @brief reflect r9 基准：字段遍历/按名查找/元数据/稳定 id + boost.pfr 五维对照，
 *        并提供 objdump 可定位的线性/哈希查找探针。
 *
 * @details 直编（未注册 CMake，理由见 docs/reports/t3/module/reflect.md §10）：
 * @code
 * g++ -O2 -DNDEBUG -std=c++17 -Iinclude bench/reflect/bench_reflect_r9.cpp \
 *     src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp \
 *     src/reflect/codec.cpp -pthread -o .build-ref9/bench_reflect_r9
 * @endcode
 * 输出：`dim=... median_ns=...`；objdump 用 `nm` 找 `asm_probe_*` 符号后按地址区间统计。
 *
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if __has_include(<boost/pfr.hpp>)
#include <boost/pfr.hpp>
#define R9_HAS_PFR 1
#else
#define R9_HAS_PFR 0
#endif

#include "go2cpp/reflect/reflect.hpp"

namespace benchmsg {

struct PfrFields {
    std::int32_t a = 1;
    std::int32_t b = 2;
    std::int32_t c = 3;
    std::int32_t d = 4;
    std::int32_t e = 5;
    std::int32_t f = 6;
    std::int32_t g = 7;
    std::int32_t h = 8;
};

struct R9Message {
    std::uint64_t player_id = 7;
    std::int32_t x = 1;
    std::int32_t y = 2;
    std::uint32_t hp = 3;
    std::string name = "bench";
    double score = 4.5;
    bool alive = true;
    std::vector<std::uint8_t> blob = {1, 2, 3};
};

}  // namespace benchmsg

namespace go2cpp::reflect {

template <>
struct FieldList<benchmsg::PfrFields> {
    static constexpr std::size_t kFieldCount = 8;
    static constexpr TypeId kId = 911;
    static constexpr const char* kName = "BenchPfrFields";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, a),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, b),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, c),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, d),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, e),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, f),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, g),
            GO2CPP_REFLECT_FIELD(benchmsg::PfrFields, h),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<benchmsg::R9Message> {
    static constexpr std::size_t kFieldCount = 8;
    static constexpr TypeId kId = 912;
    static constexpr const char* kName = "BenchR9Message";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, player_id),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, x),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, y),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, hp),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, name),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, score),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, alive),
            GO2CPP_REFLECT_FIELD(benchmsg::R9Message, blob),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

using go2cpp::reflect::FieldDescriptor;
using go2cpp::reflect::FieldIndex;
using go2cpp::reflect::FindFieldFast;
using go2cpp::reflect::FindFieldLinear;
using go2cpp::reflect::ForEachField;
using go2cpp::reflect::StableTypeId;

constexpr std::size_t kIterations = 1000000;
constexpr std::size_t kPfrPool = 1024;
constexpr std::string_view kNames[8] = {"player_id", "x",     "y",    "hp",
                                        "name",      "score", "alive", "blob"};

volatile std::uint64_t g_sink = 0;

double Median(std::vector<double>& samples) {
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

double CvPercent(const std::vector<double>& samples) {
    double sum = 0;
    for (const double value : samples) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(samples.size());
    double variance = 0;
    for (const double value : samples) {
        variance += (value - mean) * (value - mean);
    }
    variance /= static_cast<double>(samples.size());
    return mean > 0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
}

// objdump 探针：noinline + 循环 16 次，避免尾调用把指令数压成一条 jmp。
#if defined(__GNUC__)
#define R9_NOINLINE __attribute__((noinline, noclone, noipa))
#else
#define R9_NOINLINE
#endif

R9_NOINLINE std::uint64_t asm_probe_linear(std::string_view name) {
    std::uint64_t sum = 0;
    for (int i = 0; i < 16; ++i) {
        const FieldDescriptor* field = FindFieldLinear<benchmsg::R9Message>(name);
        if (field != nullptr) {
            sum += field->offset + field->name_size;
        }
    }
    return sum;
}

R9_NOINLINE std::uint64_t asm_probe_fast(std::string_view name) {
    std::uint64_t sum = 0;
    for (int i = 0; i < 16; ++i) {
        const FieldDescriptor* field = FindFieldFast<benchmsg::R9Message>(name);
        if (field != nullptr) {
            sum += field->offset + field->name_size;
        }
    }
    return sum;
}

R9_NOINLINE std::uint64_t asm_probe_traversal(const benchmsg::R9Message& message) {
    std::uint64_t sum = 0;
    for (int i = 0; i < 16; ++i) {
        ForEachField(message, [&](const FieldDescriptor& field, std::size_t) {
            sum += field.offset + field.name_size + field.type_id;
        });
    }
    return sum;
}

double RunTraversalOurs() {
    benchmsg::R9Message message;
    std::vector<double> samples;
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            ForEachField(message, [&](const FieldDescriptor& field, std::size_t) {
                sum += field.offset + field.name_size + field.type_id;
            });
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                          static_cast<double>(kIterations * 8));
    }
    return Median(samples);
}

double RunLookupOurs(bool fast) {
    std::vector<double> samples;
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            const FieldDescriptor* field =
                fast ? FindFieldFast<benchmsg::R9Message>(kNames[i & 7])
                     : FindFieldLinear<benchmsg::R9Message>(kNames[i & 7]);
            if (field != nullptr) {
                sum += field->offset;
            }
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                          static_cast<double>(kIterations));
    }
    return Median(samples);
}

double RunMetadataRead() {
    const FieldIndex<benchmsg::R9Message>& index = FieldIndex<benchmsg::R9Message>::Get();
    const FieldDescriptor* base = index.data();
    std::vector<double> samples;
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            const FieldDescriptor& field = base[i & 7];
            sum += field.offset + field.name_size + field.type_id;
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                          static_cast<double>(kIterations));
    }
    return Median(samples);
}

double RunStableId() {
    std::vector<double> samples;
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            sum += StableTypeId(kNames[i & 7]);
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                          static_cast<double>(kIterations));
    }
    return Median(samples);
}

double RunPfrTraversal() {
    std::vector<benchmsg::PfrFields> pool(kPfrPool);
    for (std::size_t i = 0; i < pool.size(); ++i) {
        pool[i].a = static_cast<std::int32_t>(i);
        pool[i].b = static_cast<std::int32_t>(i + 1);
        pool[i].c = static_cast<std::int32_t>(i + 2);
        pool[i].d = static_cast<std::int32_t>(i + 3);
        pool[i].e = static_cast<std::int32_t>(i + 4);
        pool[i].f = static_cast<std::int32_t>(i + 5);
        pool[i].g = static_cast<std::int32_t>(i + 6);
        pool[i].h = static_cast<std::int32_t>(i + 7);
    }
    std::vector<double> samples;
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            boost::pfr::for_each_field(pool[i & (kPfrPool - 1)], [&](const auto& field) {
                sum += static_cast<std::uint64_t>(field);
            });
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                          static_cast<double>(kIterations * 8));
    }
    return Median(samples);
}

}  // namespace

int main() {
    const FieldIndex<benchmsg::R9Message>& index = FieldIndex<benchmsg::R9Message>::Get();
    std::printf("[meta] fields=%zu sizeof(FieldDescriptor)=%zu sizeof(R9Message)=%zu\n",
                index.Count(), sizeof(FieldDescriptor), sizeof(benchmsg::R9Message));

    std::vector<double> fast_samples;
    std::vector<double> linear_samples;
    RunLookupOurs(true);
    RunLookupOurs(false);
    for (int round = 0; round < 5; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            const FieldDescriptor* field =
                FindFieldFast<benchmsg::R9Message>(kNames[i & 7]);
            if (field != nullptr) {
                sum += field->offset;
            }
        }
        const auto stop = std::chrono::steady_clock::now();
        g_sink = sum;
        fast_samples.push_back(std::chrono::duration<double, std::nano>(stop - start).count() /
                               static_cast<double>(kIterations));

        const auto start2 = std::chrono::steady_clock::now();
        std::uint64_t sum2 = 0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            const FieldDescriptor* field =
                FindFieldLinear<benchmsg::R9Message>(kNames[i & 7]);
            if (field != nullptr) {
                sum2 += field->offset;
            }
        }
        const auto stop2 = std::chrono::steady_clock::now();
        g_sink = sum2;
        linear_samples.push_back(std::chrono::duration<double, std::nano>(stop2 - start2).count() /
                                 static_cast<double>(kIterations));
    }

    const double traversal_ours = RunTraversalOurs();
    const double lookup_fast = Median(fast_samples);
    const double lookup_linear = Median(linear_samples);
    const double metadata_read = RunMetadataRead();
    const double stable_id = RunStableId();
    const char* runtime_name = std::getenv("R9_NAME");
    const std::string_view probe_name =
        runtime_name != nullptr ? std::string_view(runtime_name) : std::string_view("player_id");
    (void)asm_probe_linear(probe_name);
    (void)asm_probe_fast(probe_name);
    (void)asm_probe_traversal(benchmsg::R9Message{});

    std::printf("[dim1] traversal_metadata_ours=%.3f ns/field\n", traversal_ours);
    std::printf("[dim2] lookup_hash_ours=%.3f ns/op lookup_linear_ours=%.3f ns/op ratio=%.3f\n",
                lookup_fast, lookup_linear, lookup_fast / lookup_linear);
    std::printf("[dim3] metadata_read_ours=%.3f ns/op\n", metadata_read);
    std::printf("[dim4] stable_id_ours=%.3f ns/op\n", stable_id);
    std::printf("[dim5] descriptor_bytes_ours=%zu\n", sizeof(FieldDescriptor));

#if R9_HAS_PFR
    const double pfr_traversal = RunPfrTraversal();
    std::printf("[pfr] traversal_value=%.3f ns/field pfr_traversal_ratio=%.3f\n", pfr_traversal,
                traversal_ours / pfr_traversal);
#else
    std::printf("[pfr] unavailable\n");
#endif

    std::printf("[cv] fast=%.2f%% linear=%.2f%%\n", CvPercent(fast_samples),
                CvPercent(linear_samples));
    return 0;
}
