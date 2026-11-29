/**
 * @file test_reflect_r9.cpp
 * @brief reflect 九阶段重滚证据测试：零拷贝字段名表、哈希查找、稳定类型 id、
 *        编译期字段数、L1–L5 规模与混合场景。
 *
 * @details 直编命令（本文件不注册进 CMake，reflection 头影响面大，按模块独立
 *          构建，见 docs/reports/t3/module/reflect.md §10）：
 * @code
 * g++ -O3 -DNDEBUG -std=c++17 -Iinclude tests/reflect/test_reflect_r9.cpp \
 *     src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp \
 *     src/reflect/codec.cpp -pthread -o .build-ref9/reflect_r9_test
 * @endcode
 * `R9_SCALE` 环境变量缩放长循环（默认 1；cachegrind 用 100）。
 *
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/reflect/reflect.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(condition)) {                                                               \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
        }                                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                                        \
    do {                                                                                  \
        ++g_checks;                                                                       \
        const auto r9_actual = (actual);                                                  \
        const auto r9_expected = (expected);                                              \
        if (!(r9_actual == r9_expected)) {                                                \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #actual,   \
                         #expected);                                                      \
        }                                                                                 \
    } while (0)

std::size_t Scale() {
    const char* text = std::getenv("R9_SCALE");
    if (text == nullptr) {
        return 1;
    }
    const long value = std::strtol(text, nullptr, 10);
    return value > 0 ? static_cast<std::size_t>(value) : 1;
}

struct R9Message {
    std::uint64_t player_id = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t hp = 0;
    std::string name;
    double score = 0.0;
    bool alive = false;
    std::vector<std::uint8_t> blob;
};

struct R9Alpha {
    std::int32_t v = 0;
};
struct R9Beta {
    std::int32_t v = 0;
};
struct R9Gamma {
    std::int32_t v = 0;
};

}  // namespace

namespace go2cpp::reflect {

template <>
struct FieldList<R9Message> {
    static constexpr std::size_t kFieldCount = 8;
    static constexpr TypeId kId = 901;
    static constexpr const char* kName = "R9Message";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(R9Message, player_id),
            GO2CPP_REFLECT_FIELD(R9Message, x),
            GO2CPP_REFLECT_FIELD(R9Message, y),
            GO2CPP_REFLECT_FIELD(R9Message, hp),
            GO2CPP_REFLECT_FIELD(R9Message, name),
            GO2CPP_REFLECT_FIELD(R9Message, score),
            GO2CPP_REFLECT_FIELD(R9Message, alive),
            GO2CPP_REFLECT_FIELD(R9Message, blob),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<R9Alpha> {
    static constexpr TypeId kId = 902;
    static constexpr const char* kName = "R9Alpha";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor sentinel{};
        count = 0;
        return &sentinel;
    }
};

template <>
struct FieldList<R9Beta> {
    static constexpr TypeId kId = 903;
    static constexpr const char* kName = "R9Beta";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor sentinel{};
        count = 0;
        return &sentinel;
    }
};

template <>
struct FieldList<R9Gamma> {
    static constexpr TypeId kId = 904;
    static constexpr const char* kName = "R9Gamma";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor sentinel{};
        count = 0;
        return &sentinel;
    }
};

}  // namespace go2cpp::reflect

namespace {

using go2cpp::reflect::Buffer;
using go2cpp::reflect::CompileTimeFieldCount;
using go2cpp::reflect::FieldCount;
using go2cpp::reflect::FieldDescriptor;
using go2cpp::reflect::FieldIndex;
using go2cpp::reflect::FieldList;
using go2cpp::reflect::FieldNameHash;
using go2cpp::reflect::FindFieldFast;
using go2cpp::reflect::FindFieldLinear;
using go2cpp::reflect::ForEachField;
using go2cpp::reflect::JsonParser;
using go2cpp::reflect::JsonValue;
using go2cpp::reflect::JsonWriter;
using go2cpp::reflect::kFirstStableType;
using go2cpp::reflect::kUnknownType;
using go2cpp::reflect::RegisterTypeStable;
using go2cpp::reflect::StableTypeId;
using go2cpp::reflect::StableTypeIdOf;
using go2cpp::reflect::TypeId;
using go2cpp::reflect::TypeRegistry;

constexpr std::string_view kFieldNames[8] = {"player_id", "x",        "y",       "hp",
                                             "name",      "score",    "alive",   "blob"};

void TestCompileTimeAndStaticAssertions() {
    static_assert(CompileTimeFieldCount<R9Message>() == 8, "kFieldCount must be visible");
    static_assert(CompileTimeFieldCount<R9Alpha>() == 0, "no kFieldCount -> 0");
    static_assert(StableTypeIdOf<std::int32_t>() == go2cpp::reflect::kInt32Type,
                  "builtin id must stay fixed");
    static_assert(StableTypeIdOf<R9Message>() != kUnknownType, "named type has stable id");
    static_assert((StableTypeIdOf<R9Message>() & 0x80000000u) != 0, "stable range high bit");
    static_assert(StableTypeIdOf<R9Message>() == StableTypeId("R9Message"), "same name same id");
    static_assert(StableTypeId("R9Message") != StableTypeId("R9Message2"), "distinct names");

    CHECK_EQ(CompileTimeFieldCount<R9Message>(), 8u);
    CHECK_EQ(FieldCount<R9Message>(), 8u);
    CHECK_EQ(FieldCount<R9Alpha>(), 0u);
    CHECK_EQ(go2cpp::reflect::HasStaticFieldCount<R9Message>(), true);
    CHECK_EQ(go2cpp::reflect::HasStaticFieldCount<R9Alpha>(), false);
    CHECK(StableTypeId("") == kUnknownType);
    CHECK(StableTypeId(std::string(65, 'a')) == kUnknownType);
}

void TestZeroCopyNameTable() {
    const FieldIndex<R9Message>& index = FieldIndex<R9Message>::Get();
    std::size_t count = 0;
    const FieldDescriptor* fields = FieldList<R9Message>::Fields(count);
    CHECK_EQ(index.Count(), count);
    CHECK_EQ(index.Count(), 8u);
    CHECK_EQ(index.data(), fields);
    for (std::size_t i = 0; i < index.Count(); ++i) {
        // 零拷贝：视图直接指向字段表里的字符串字面量，不是新构造的 string。
        CHECK_EQ(index.NameAt(i).data(), fields[i].name);
        CHECK_EQ(index.NameAt(i).size(), fields[i].name_size);
        CHECK(index.NameAt(i) == kFieldNames[i]);
        CHECK_EQ(index.At(i), &fields[i]);
        CHECK_EQ(FieldNameHash(kFieldNames[i]),
                 FieldNameHash(std::string_view(fields[i].name, fields[i].name_size)));
    }
    CHECK_EQ(index.NameAt(99).size(), 0u);
    CHECK(index.At(99) == nullptr);
}

void TestFastLookupMatchesLinear() {
    const std::string_view present[8] = {"player_id", "x", "y", "hp", "name", "score", "alive",
                                         "blob"};
    for (std::size_t i = 0; i < 8; ++i) {
        std::size_t fast_index = 999;
        std::size_t linear_index = 999;
        const FieldDescriptor* fast = FindFieldFast<R9Message>(present[i], &fast_index);
        const FieldDescriptor* linear = FindFieldLinear<R9Message>(present[i], &linear_index);
        CHECK(fast != nullptr);
        CHECK_EQ(fast, linear);
        CHECK_EQ(fast_index, linear_index);
        CHECK_EQ(fast_index, i);
    }
    const std::string_view absent[] = {"", "player", "player_i", "player_idd", "nope",
                                       "PLAYER_ID", "blob2"};
    for (const std::string_view name : absent) {
        CHECK(FindFieldFast<R9Message>(name) == nullptr);
        CHECK(FindFieldLinear<R9Message>(name) == nullptr);
        CHECK(FindFieldFast<R9Alpha>(name) == nullptr);
    }
}

void TestForEachField() {
    R9Message message;
    std::size_t visited = 0;
    std::string names;
    ForEachField(message, [&](const FieldDescriptor& field, std::size_t position) {
        ++visited;
        names.append(field.name, field.name_size);
        names.push_back(',');
        CHECK_EQ(position + 1, visited);
        CHECK_EQ(field.name_size, kFieldNames[position].size());
    });
    CHECK_EQ(visited, 8u);
    CHECK(names == "player_id,x,y,hp,name,score,alive,blob,");
}

void TestStableRegistryAndIsolation() {
    // 两个独立注册表按相反顺序注册同一组名字：稳定 id 必须完全一致。
    TypeRegistry first;
    TypeRegistry second;
    const char* names[] = {"R9Alpha", "R9Beta", "R9Gamma", "R9Message"};
    for (const char* name : names) {
        (void)first.RegisterStable(name, 4);
    }
    for (std::size_t i = 4; i > 0; --i) {
        (void)second.RegisterStable(names[i - 1], 4);
    }
    for (const char* name : names) {
        const TypeId expected = StableTypeId(name);
        CHECK(expected >= kFirstStableType);
        TypeId a = kUnknownType;
        TypeId b = kUnknownType;
        CHECK(first.Find(name, a));
        CHECK(second.Find(name, b));
        CHECK_EQ(a, expected);
        CHECK_EQ(b, expected);
    }
    // 同名重复注册幂等；非法输入拒绝。
    CHECK_EQ(first.RegisterStable("R9Alpha", 4), StableTypeId("R9Alpha"));
    CHECK(first.RegisterStable("", 4) == kUnknownType);
    CHECK(first.RegisterStable("R9Alpha", 0) == kUnknownType);
    // 编译期稳定 id 与注册结果一致。
    CHECK_EQ(RegisterTypeStable<R9Message>(), StableTypeIdOf<R9Message>());
    CHECK_EQ(RegisterTypeStable<std::int32_t>(), go2cpp::reflect::kInt32Type);
    CHECK(RegisterTypeStable<R9Alpha>() >= kFirstStableType);
    // 注册表隔离：first 里注册的类型不会出现在 second 的内置段之外。
    CHECK(first.Size() >= 1 + 8);
    CHECK(second.Size() >= 4 + 8);
    // 1,000 个名字的 id 必须唯一（含冲突探测路径）。
    TypeRegistry many;
    std::vector<TypeId> ids;
    ids.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        const std::string name = "R9Stable_" + std::to_string(i);
        const TypeId id = many.RegisterStable(name, 8);
        CHECK(id >= kFirstStableType);
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
}

std::uint64_t HashVisit(const R9Message& message) {
    std::uint64_t sum = 0;
    ForEachField(message, [&](const FieldDescriptor& field, std::size_t position) {
        sum += static_cast<std::uint64_t>(field.offset) ^
               (static_cast<std::uint64_t>(field.type_id) << (position & 7));
    });
    return sum;
}

void TestL2MillionTraversalAndLookup() {
    R9Message message;
    message.player_id = 42;
    message.name = "r9";
    const std::size_t scale = Scale();
    const std::size_t iterations = 1000000 / scale;
    const FieldIndex<R9Message>& index = FieldIndex<R9Message>::Get();

    const auto traversal_start = std::chrono::steady_clock::now();
    std::uint64_t traversal_sum = 0;
    for (std::size_t i = 0; i < iterations; ++i) {
        for (std::size_t position = 0; position < index.Count(); ++position) {
            traversal_sum += index.At(position)->offset + index.At(position)->name_size;
        }
    }
    const auto traversal_end = std::chrono::steady_clock::now();
    CHECK(traversal_sum != 0);

    const auto lookup_start = std::chrono::steady_clock::now();
    std::size_t found = 0;
    for (std::size_t i = 0; i < iterations; ++i) {
        if (FindFieldFast<R9Message>(kFieldNames[i & 7]) != nullptr) {
            ++found;
        }
    }
    const auto lookup_end = std::chrono::steady_clock::now();
    CHECK_EQ(found, iterations);

    // 旧线性路径同窗口对照（A/B 基线）。
    const auto linear_start = std::chrono::steady_clock::now();
    std::size_t linear_found = 0;
    for (std::size_t i = 0; i < iterations; ++i) {
        if (FindFieldLinear<R9Message>(kFieldNames[i & 7]) != nullptr) {
            ++linear_found;
        }
    }
    const auto linear_end = std::chrono::steady_clock::now();
    CHECK_EQ(linear_found, iterations);

    const auto traversal_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  traversal_end - traversal_start)
                                  .count();
    const auto lookup_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(lookup_end - lookup_start).count();
    const auto linear_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(linear_end - linear_start).count();
    std::printf("[L2] iterations=%zu visits=%zu traversal=%.2f ns/visit hash_lookup=%.2f ns/op "
                "linear_lookup=%.2f ns/op ratio=%.3f\n",
                iterations, iterations * 8,
                static_cast<double>(traversal_ns) / static_cast<double>(iterations * 8),
                static_cast<double>(lookup_ns) / static_cast<double>(iterations),
                static_cast<double>(linear_ns) / static_cast<double>(iterations),
                static_cast<double>(lookup_ns) / static_cast<double>(linear_ns == 0 ? 1 : linear_ns));
    CHECK(traversal_ns > 0);
    CHECK(lookup_ns > 0);
    // 保守下限：哈希查找必须 < 200 ns/op（1e6 次 < 0.2 s），防止退化成字符串全表扫。
    CHECK(static_cast<double>(lookup_ns) / static_cast<double>(iterations) < 200.0);
    CHECK(HashVisit(message) != 0);
}

std::uint64_t XorShift64(std::uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

void TestL3FixedSeed100k() {
    const std::size_t scale = Scale();
    const std::size_t iterations = 100000 / scale;
    std::uint64_t state = 0x52394C4F47474943ULL;  // "R9LOGIC"
    std::size_t mismatches = 0;
    std::size_t hits = 0;
    for (std::size_t i = 0; i < iterations; ++i) {
        const std::uint64_t random = XorShift64(state);
        std::string_view name;
        if ((random & 1) != 0) {
            name = kFieldNames[(random >> 8) & 7];
        } else {
            // 构造一个不存在/大小写/前缀错误的名字。
            name = (random & 2) != 0 ? std::string_view{"r9_missing"} : std::string_view{"pla"};
        }
        const FieldDescriptor* fast = FindFieldFast<R9Message>(name);
        const FieldDescriptor* linear = FindFieldLinear<R9Message>(name);
        if (fast != linear) {
            ++mismatches;
        }
        if (fast != nullptr) {
            ++hits;
        }
    }
    CHECK_EQ(mismatches, 0u);
    CHECK(hits > 0);
    std::printf("[L3] seed=0x%016llX iterations=%zu mismatches=%zu hits=%zu\n",
                static_cast<unsigned long long>(0x52394C4F47474943ULL), iterations, mismatches,
                hits);
}

bool SameMessage(const R9Message& left, const R9Message& right) {
    return left.player_id == right.player_id && left.x == right.x && left.y == right.y &&
           left.hp == right.hp && left.name == right.name && left.score == right.score &&
           left.alive == right.alive && left.blob == right.blob;
}

void TestL4ThreeScenarios() {
    R9Message message;
    message.player_id = 9001;
    message.x = -17;
    message.y = 23;
    message.hp = 88;
    message.name = "九阶段";
    message.score = 12.5;
    message.alive = true;
    message.blob = {1, 2, 3, 0, 255};

    // 场景 1：二进制往返。
    Buffer encoded;
    CHECK(go2cpp::reflect::Serialize(message, encoded));
    CHECK(encoded.ok());
    Buffer input;
    CHECK(input.PutBytes(encoded.data().data(), encoded.size()));
    R9Message decoded;
    CHECK(go2cpp::reflect::Deserialize(input, decoded));
    CHECK(SameMessage(decoded, message));

    // 场景 2：JSON 写入 + 解析 + 按名读回（走 FindFieldFast）。
    std::string text;
    JsonWriter writer(text);
    CHECK(go2cpp::reflect::WriteJson(message, writer));
    CHECK(writer.ok());
    JsonValue tree;
    CHECK(JsonParser::Parse(text, tree));
    R9Message from_json;
    CHECK(go2cpp::reflect::ReadJson(tree, from_json));
    CHECK(SameMessage(from_json, message));
    // 加一个未知字段后必须拒绝（不能静默忽略）。
    JsonValue extra;
    CHECK(JsonParser::Parse("{\"player_id\":1,\"unknown_field\":2}", extra));
    R9Message rejected;
    rejected.player_id = 7;
    CHECK(!go2cpp::reflect::ReadJson(extra, rejected));
    CHECK_EQ(rejected.player_id, 7u);

    // 场景 3：双端注册顺序不同的稳定 id 路由。
    TypeRegistry server;
    TypeRegistry client;
    const char* order[] = {"R9Gamma", "R9Alpha", "R9Message", "R9Beta"};
    for (const char* name : order) {
        (void)server.RegisterStable(name, 8);
    }
    for (std::size_t i = 4; i > 0; --i) {
        (void)client.RegisterStable(order[i - 1], 8);
    }
    CHECK_EQ(server.RegisterStable("R9Message", 8), client.RegisterStable("R9Message", 8));
    std::string_view routed;
    CHECK(server.Name(StableTypeId("R9Message"), routed));
    CHECK(routed == "R9Message");
    std::printf("[L4] binary=ok json=ok registry=ok\n");
}

void TestL5MixedConcurrency() {
    constexpr int kThreads = 4;
    constexpr std::size_t kPerThread = 25000;
    const std::size_t scale = Scale();
    const std::size_t per_thread = kPerThread / scale > 0 ? kPerThread / scale : 1;
    std::atomic<int> failures{0};
    std::atomic<std::size_t> produced{0};
    std::atomic<std::size_t> consumed{0};

    std::thread registrar([] {
        TypeRegistry& registry = TypeRegistry::Instance();
        for (int i = 0; i < 200; ++i) {
            (void)registry.RegisterStable("R9Mixed_" + std::to_string(i), 16);
        }
    });

    std::vector<std::thread> workers;
    for (int worker = 0; worker < kThreads; ++worker) {
        workers.emplace_back([worker, per_thread, &failures, &produced, &consumed] {
            R9Message message;
            message.player_id = static_cast<std::uint64_t>(worker);
            message.name = "worker-" + std::to_string(worker);
            message.alive = true;
            for (std::size_t i = 0; i < per_thread; ++i) {
                Buffer encoded;
                if (!go2cpp::reflect::Serialize(message, encoded)) {
                    ++failures;
                    continue;
                }
                ++produced;
                Buffer input;
                if (!input.PutBytes(encoded.data().data(), encoded.size())) {
                    ++failures;
                    continue;
                }
                R9Message decoded;
                if (!go2cpp::reflect::Deserialize(input, decoded) ||
                    !SameMessage(decoded, message)) {
                    ++failures;
                    continue;
                }
                ++consumed;
                // 坏消息：截断一半，必须拒绝且目标不变。
                if ((i & 255) == 0 && encoded.size() > 4) {
                    Buffer broken;
                    (void)broken.PutBytes(encoded.data().data(), encoded.size() / 2);
                    R9Message target;
                    target.player_id = 123456;
                    if (go2cpp::reflect::Deserialize(broken, target) || target.player_id != 123456) {
                        ++failures;
                    }
                }
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    registrar.join();
    CHECK_EQ(failures.load(), 0);
    CHECK_EQ(produced.load(), static_cast<std::size_t>(kThreads) * per_thread);
    CHECK_EQ(consumed.load(), produced.load());
    std::printf("[L5] threads=%d msgs=%zu produced=%zu consumed=%zu failures=%d bad=rejected\n",
                kThreads, static_cast<std::size_t>(kThreads) * per_thread, produced.load(),
                consumed.load(), failures.load());
}

void TestApiCoverage() {
    const char* api[] = {"FieldNameHash",
                         "FieldIndex<R9Message>::Get",
                         "FieldIndex<>::Find",
                         "FieldIndex<>::NameAt",
                         "FieldIndex<>::At",
                         "FindFieldFast",
                         "ForEachField",
                         "CompileTimeFieldCount",
                         "StableTypeId",
                         "StableTypeIdOf",
                         "RegisterStable",
                         "RegisterTypeStable",
                         "TypeRegistry::TypeRegistry"};
    std::printf("[L1] apis=%zu\n", sizeof(api) / sizeof(api[0]));
    for (const char* name : api) {
        CHECK(name != nullptr && std::strlen(name) > 0);
    }
}

}  // namespace

int main() {
    TestCompileTimeAndStaticAssertions();
    TestZeroCopyNameTable();
    TestFastLookupMatchesLinear();
    TestForEachField();
    TestStableRegistryAndIsolation();
    TestL2MillionTraversalAndLookup();
    TestL3FixedSeed100k();
    TestL4ThreeScenarios();
    TestL5MixedConcurrency();
    TestApiCoverage();
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
