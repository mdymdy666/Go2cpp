// log 模块基准：1e6 条编译期开启态 vs 运行期关闭态 vs 编译期关闭态。
// 编译：
//   g++ -O2 -std=c++17 -I include src/log/log.cpp bench/log/bench_log.cpp -o .build-log9b/bench_log
//   g++ -O2 -std=c++17 -DGO2CPP_LOG_COMPILE_LEVEL=9 -I include src/log/log.cpp \
//       bench/log/bench_log.cpp -o .build-log9b/bench_log_off
#include "go2cpp/log/log.hpp"

#include <chrono>
#include <cstdio>
#include <memory>

namespace {

constexpr int kCount = 1000000;

double RunOnce(go2cpp::clog::CountingSink* sink, bool reset) {
    if (reset) {
        sink->Reset();
    }
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kCount; ++i) {
        G2C_LOG_INFO("hello %d %s", i, "world");
    }
    const auto end = std::chrono::steady_clock::now();
    const double total_ns =
        std::chrono::duration_cast<std::chrono::duration<double, std::nano>>(end - start).count();
    return total_ns / kCount;
}

}  // namespace

int main() {
    auto sink = std::make_shared<go2cpp::clog::CountingSink>();
    go2cpp::clog::SetDefaultSink(sink);

    // 编译期开启（若 -DGO2CPP_LOG_COMPILE_LEVEL=9 编入则本段实际无日志）。
    go2cpp::clog::SetMinLevel(go2cpp::clog::Level::Trace);
    const double on_ns = RunOnce(sink.get(), true);
    std::printf("mode=compile_on  n=%d ns_per=%.2f emitted=%llu\n", kCount, on_ns,
                static_cast<unsigned long long>(sink->count()));

    // 运行期关闭：宏仍求值实参，但 Log 在 vsnprintf 前返回。
    go2cpp::clog::SetMinLevel(go2cpp::clog::Level::Off);
    const double off_ns = RunOnce(sink.get(), true);
    std::printf("mode=runtime_off n=%d ns_per=%.2f emitted=%llu\n", kCount, off_ns,
                static_cast<unsigned long long>(sink->count()));

    std::printf("compile_level=%d\n", GO2CPP_LOG_COMPILE_LEVEL);
    return 0;
}
