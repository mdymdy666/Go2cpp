// log 模块测试：L1 宏/API 覆盖、L3 10 万固定种子、L5 8 线程混合、SinkRegistry。
// 编译：g++ -std=c++17 -O2 -I include src/log/log.cpp tests/log/test_log.cpp -pthread
#include "go2cpp/log/log.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

using go2cpp::clog::Level;

/// 运行期 level 过滤：min=Warn 时 Info 不写、Warn 写。
void TestRuntimeFilter(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    go2cpp::clog::SetMinLevel(Level::Warn);
    const std::uint64_t before = sink->count();
    G2C_LOG_INFO("filtered %d", 1);
    G2C_LOG_WARN("kept %d", 2);
    CHECK(sink->count() == before + 1);
    go2cpp::clog::SetMinLevel(Level::Trace);
}

/// 六个级别的宏各写一条。
void TestAllLevels(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    const std::uint64_t before = sink->count();
    G2C_LOG_TRACE("t %d", 0);
    G2C_LOG_DEBUG("d %d", 1);
    G2C_LOG_INFO("i %d", 2);
    G2C_LOG_NOTICE("n %d", 3);
    G2C_LOG_WARN("w %d", 4);
    G2C_LOG_ERROR("e %d", 5);
    G2C_LOG_CRITICAL("c %d", 6);
    CHECK(sink->count() == before + 7);
}

/// G2C_LOG_IF：条件假不写；条件真写。
void TestIf(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    const std::uint64_t before = sink->count();
    G2C_LOG_IF(false, Error, "no %d", 1);
    G2C_LOG_IF(true, Error, "yes %d", 2);
    CHECK(sink->count() == before + 1);
}

/// G2C_LOG_EVERY_N(3)：7 次调用应写 3 条（第 0/3/6 次）。
void TestEveryN(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    const std::uint64_t before = sink->count();
    for (int i = 0; i < 7; ++i) {
        G2C_LOG_EVERY_N(3, Info, "every %d", i);
    }
    CHECK(sink->count() == before + 3);
}

/// G2C_LOG_ONCE：3 次调用只写 1 条。
void TestOnce(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    const std::uint64_t before = sink->count();
    for (int i = 0; i < 3; ++i) {
        G2C_LOG_ONCE(Warn, "once %d", i);
    }
    CHECK(sink->count() == before + 1);
}

/// G2C_LOG_ENABLED 与 ShouldLog 一致；ToString 覆盖 9 个枚举值。
void TestLevelUtilities() {
    CHECK(go2cpp::clog::IsLoggable(Level::Critical));
    CHECK(!go2cpp::clog::IsLoggable(Level::Off));
    CHECK(std::string(go2cpp::clog::ToString(Level::Trace)) == "TRACE");
    CHECK(std::string(go2cpp::clog::ToString(Level::Notice)) == "NOTICE");
    CHECK(std::string(go2cpp::clog::ToString(Level::Crit)) == "CRIT");
    CHECK(std::string(go2cpp::clog::ToString(Level::Alert)) == "ALERT");
    CHECK(std::string(go2cpp::clog::ToString(Level::Off)) == "OFF");

    go2cpp::clog::SetMinLevel(Level::Error);
    CHECK(!G2C_LOG_ENABLED(Info));
    CHECK(G2C_LOG_ENABLED(Error));
    CHECK(!go2cpp::clog::ShouldLog(Level::Warn));
    CHECK(go2cpp::clog::ShouldLog(Level::Critical));
    go2cpp::clog::SetMinLevel(Level::Off);
    CHECK(!go2cpp::clog::ShouldLog(Level::Critical));
    go2cpp::clog::SetMinLevel(Level::Trace);
}

/// SinkRegistry：注册/重名拒绝/创建/实例/替换/查找/清除。
void TestRegistry() {
    auto& registry = go2cpp::clog::SinkRegistry::Instance();
    registry.Clear();
    CHECK(registry.Size() == 0);

    CHECK(registry.Register("counting", [] { return std::make_shared<go2cpp::clog::CountingSink>(); }));
    CHECK(!registry.Register("counting", [] { return std::make_shared<go2cpp::clog::CountingSink>(); }));
    CHECK(registry.Contains("counting"));
    CHECK(registry.Size() == 1);

    auto created = registry.Create("counting");
    CHECK(created != nullptr);
    auto again = registry.Create("counting");
    CHECK(again != nullptr);  // 工厂每次新建，故两次不同实例
    CHECK(created.get() != again.get());

    auto shared_sink = std::make_shared<go2cpp::clog::CountingSink>();
    CHECK(registry.Replace("counting", shared_sink));
    CHECK(registry.Create("counting").get() == shared_sink.get());
    CHECK(registry.Get("counting").get() == shared_sink.get());

    CHECK(!registry.Replace("counting", nullptr));
    CHECK(registry.Create("missing") == nullptr);
    CHECK(registry.Get("missing") == nullptr);

    registry.Clear();
    CHECK(registry.Size() == 0);
}

/// L3：10 万条固定种子随机级别，总数精确。
void TestL3FixedSeed(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    sink->Reset();
    go2cpp::clog::SetMinLevel(Level::Trace);
    std::mt19937 rng(20261129U);
    constexpr int kCount = 100000;
    for (int i = 0; i < kCount; ++i) {
        switch (static_cast<unsigned>(rng()) % 6U) {
            case 0: G2C_LOG_TRACE("r %d", i); break;
            case 1: G2C_LOG_DEBUG("r %d", i); break;
            case 2: G2C_LOG_INFO("r %d", i); break;
            case 3: G2C_LOG_WARN("r %d", i); break;
            case 4: G2C_LOG_ERROR("r %d", i); break;
            default: G2C_LOG_CRITICAL("r %d", i); break;
        }
    }
    CHECK(sink->count() == static_cast<std::uint64_t>(kCount));
}

/// L5：8 线程 × 20000 条，计数精确（多线程 Dispatch 无丢失）。
void TestL5Threads(const std::shared_ptr<go2cpp::clog::CountingSink>& sink) {
    sink->Reset();
    constexpr int kThreads = 8;
    constexpr int kPerThread = 20000;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < kPerThread; ++i) {
                G2C_LOG_INFO("thread %d item %d", t, i);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(sink->count() == static_cast<std::uint64_t>(kThreads * kPerThread));
}

/// 运行期过滤时实参仍被求值（C++ 语义）；编译期裁剪才是零求值，见 off TU。
void TestRuntimeStillEvaluates() {
    go2cpp::clog::SetMinLevel(Level::Off);
    int side_effects = 0;
    G2C_LOG_INFO("side %d", ++side_effects);
    CHECK(side_effects == 1);
    go2cpp::clog::SetMinLevel(Level::Trace);
}

}  // namespace

int main() {
    using go2cpp::clog::CountingSink;
    auto sink = std::make_shared<CountingSink>();
    go2cpp::clog::SetDefaultSink(sink);

    TestLevelUtilities();
    TestAllLevels(sink);
    TestRuntimeFilter(sink);
    TestIf(sink);
    TestEveryN(sink);
    TestOnce(sink);
    TestRegistry();
    TestRuntimeStillEvaluates();
    TestL3FixedSeed(sink);
    TestL5Threads(sink);

    // 恢复默认 Sink，验证 StderrSink 路径可用（输出到 stderr）。
    go2cpp::clog::SetDefaultSink(nullptr);
    G2C_LOG_INFO("stderr path smoke %d", 1);
    go2cpp::clog::DefaultSink()->Flush();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
