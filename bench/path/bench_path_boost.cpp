/**
 * @file bench_path_boost.cpp
 * @brief path 模块 5 维对照（Boost.Filesystem 1.83 侧）。
 *
 * 语义最接近的 5 个算子：Join→operator/=、Clean→lexically_normal、
 * IsAbs→is_absolute、Base→filename、Dir→parent_path。
 *
 * 用法：g++ -std=c++20 -O2 -Iinclude bench/path/bench_path_boost.cpp \
 *          -lboost_filesystem -o /tmp/bench_path_boost && taskset -c 2 /tmp/bench_path_boost
 */
#include <boost/filesystem.hpp>

#include <chrono>
#include <cstdio>

namespace {

using Clock = std::chrono::steady_clock;
std::size_t g_sink = 0;

template <typename Fn>
double NsPerOp(int iterations, Fn fn) {
    constexpr int kBatch = 100;
    const auto start = Clock::now();
    for (int i = 0; i < iterations; i += kBatch) {
        for (int j = 0; j < kBatch; ++j) {
            g_sink += fn(i + j);
        }
    }
    const auto end = Clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(end - start).count();
    return ns / static_cast<double>(iterations);
}

void Report(const char* op, double ns) {
    std::printf("RESULT impl=boost op=%s ns=%.3f mops=%.2f\n", op, ns,
                1000.0 / ns);
}

}  // namespace

int main() {
    namespace bf = boost::filesystem;
    static const char* const kCleanPaths[] = {
        "/usr/local/share/app.ini",
        "./config/../conf/app.ini",
        "a/b/c/../../d//./e",
        "../a/./b/../../c",
        "目录/文件.txt/../日志.log",
    };
    constexpr int kIterations = 1000000;

    Report("Join", NsPerOp(kIterations, [](int) {
               bf::path p("src/path/module");
               p /= "file.cpp";
               return p.native().size();
           }));
    Report("Clean", NsPerOp(kIterations, [](int i) {
               bf::path p(kCleanPaths[i % 5]);
               return p.lexically_normal().native().size();
           }));
    Report("IsAbs", NsPerOp(kIterations, [](int i) {
               bf::path p(kCleanPaths[i % 5]);
               return p.is_absolute() ? 1u : 0u;
           }));
    Report("Base", NsPerOp(kIterations, [](int i) {
               bf::path p(kCleanPaths[i % 5]);
               return p.filename().native().size();
           }));
    Report("Dir", NsPerOp(kIterations, [](int i) {
               bf::path p(kCleanPaths[i % 5]);
               return p.parent_path().native().size();
           }));
    Report("Rel", NsPerOp(kIterations, [](int) {
               bf::path base("/usr/local/share/app.ini");
               bf::path target("/usr/local/conf/app.ini");
               return base.lexically_relative(target).native().size();
           }));
    std::printf("SINK %zu\n", g_sink);
    return 0;
}
