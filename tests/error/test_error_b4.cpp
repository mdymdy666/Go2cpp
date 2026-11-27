/**
 * @file test_error_b4.cpp
 * @brief error 模块 B 阶段补测：①1e6 构造/Wrap/展平 ②10 万随机链形状 ③3 场景 ④混合。
 *
 * @details 全部走 `go2cpp::error` 类型链公共 API（header-only + legacy.cpp 之外的
 *          新错误体系），不依赖运行时：
 *
 *          - ① 1,000,000 次 `Wrap(NewError("leaf"), "ctx")` 构造，另构建
 *            1,000 条 × 1,000 层链并 `UnwrapAll(0)` 展平，累计访问 1e6 节点；
 *          - ② 固定种子 `0xB4E7702026` 的 100,000 个随机链形状（深度/分支因子/
 *            叶子类型随机），展平后节点数与构造计数逐项对拍；
 *          - ③ 3 个真实场景：I/O（文件缺失 + 包装路径）、网络（超时 + 不可用
 *            聚合）、配置（格式错误 + 参数错误聚合）；
 *          - ④ 混合：4 线程并发构建/展平 + 慢格式化线程 + 部分失败（空 cause
 *            被 Join 过滤、Wrap(nullptr) 返回空、空 Join 返回空）。
 *
 *          变异靶由 metrics/math 两个模块承担；本文件只提供 error 的四类证据。
 *
 * @note 独立编译：
 *       g++ -O2 -std=c++17 -pthread -Iinclude tests/error/test_error_b4.cpp \
 *           -o .build-b4/error_b4
 *
 * @author go2cpp contributors
 * @date 2026-11-27
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/error.hpp"

namespace {

using go2cpp::error::ArgumentError;
using go2cpp::error::Error;
using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorCodeOf;
using go2cpp::error::ErrorMessage;
using go2cpp::error::ErrorPtr;
using go2cpp::error::FormatError;
using go2cpp::error::IOError;
using go2cpp::error::Join;
using go2cpp::error::MakeError;
using go2cpp::error::TimeoutError;
using go2cpp::error::UnwrapAll;
using go2cpp::error::Wrap;

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};
std::mutex g_fail_mutex;

void Check(bool ok, const char* what, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (ok) {
        return;
    }
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_fail_mutex);
    std::fprintf(stderr, "[FAIL] %s (test_error_b4.cpp:%d)\n", what, line);
}

#define B4_CHECK(cond) Check((cond), #cond, __LINE__)

class Rng {
  public:
    explicit Rng(std::uint64_t seed) : m_state(seed) {}
    std::uint64_t Next() {
        m_state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t v = m_state;
        v = (v ^ (v >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        v = (v ^ (v >> 27U)) * 0x94d049bb133111ebULL;
        return v ^ (v >> 31U);
    }
    std::uint64_t Range(std::uint64_t bound) { return bound == 0 ? 0 : Next() % bound; }

  private:
    std::uint64_t m_state;
};

/// @brief 统计整棵错误图的节点数（含根），用 `UnwrapAll(0)` 展平后 +1。
std::size_t CountNodes(const ErrorPtr& root) {
    return root ? root->UnwrapAll(0).size() + 1 : 0;
}

/// @brief 递归构造随机错误图，返回根与节点数。
ErrorPtr BuildRandomTree(Rng& rng, int depth, std::size_t* nodes) {
    ++*nodes;
    const std::uint64_t kind = rng.Range(10);
    if (depth <= 0 || kind < 4) {
        switch (rng.Range(4)) {
            case 0:
                return MakeError<go2cpp::error::StringError>("leaf-" + std::to_string(rng.Next()));
            case 1:
                return MakeError<IOError>("io", "/tmp/b4", ErrorCode::kIOError);
            case 2:
                return MakeError<ArgumentError>("bad arg");
            default:
                return MakeError<FormatError>("bad json", "json");
        }
    }
    if (kind < 7) {
        const int children = 1 + static_cast<int>(rng.Range(4));
        std::vector<ErrorPtr> causes;
        causes.reserve(children);
        for (int i = 0; i < children; ++i) {
            causes.push_back(BuildRandomTree(rng, depth - 1, nodes));
        }
        return Join(std::move(causes));
    }
    return Wrap(BuildRandomTree(rng, depth - 1, nodes), "ctx-" + std::to_string(depth));
}

ErrorPtr NewLeaf(int i);

/// @brief ① 1e6 构造 + 1e6 节点展平。
void StressMillion() {
    const auto start = std::chrono::steady_clock::now();
    constexpr int kWrapIterations = 1000000;
    std::uint64_t text_bytes = 0;
    for (int i = 0; i < kWrapIterations; ++i) {
        ErrorPtr err = Wrap(NewLeaf(i), "wrap");
        text_bytes += ErrorMessage(err).size();
    }
    const auto mid = std::chrono::steady_clock::now();

    // 1,000 条 × 1,000 层链：总节点 1e6。
    constexpr int kChains = 1000;
    constexpr int kDepth = 1000;
    std::size_t flattened = 0;
    for (int c = 0; c < kChains; ++c) {
        ErrorPtr chain = MakeError<go2cpp::error::StringError>("leaf");
        for (int d = 0; d < kDepth; ++d) {
            chain = Wrap(std::move(chain), "layer");
        }
        flattened += chain->UnwrapAll(0).size();
    }
    const auto end = std::chrono::steady_clock::now();
    B4_CHECK(flattened == static_cast<std::size_t>(kChains) * kDepth);
    B4_CHECK(text_bytes > 0);
    const auto wrap_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(mid - start).count();
    const auto flat_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - mid).count();
    std::printf(
        "[error][b4-1e6] wrap=1000000 (%.2f Mops/s) flatten-nodes=%zu (%.2f Mnodes/s)\n",
        kWrapIterations * 1e3 / static_cast<double>(wrap_ns), flattened,
        static_cast<double>(flattened) * 1e3 / static_cast<double>(flat_ns));
}

ErrorPtr NewLeaf(int i) {
    return MakeError<go2cpp::error::StringError>("leaf-" + std::to_string(i));
}

/// @brief ② 10 万随机链形状（固定种子），逐个对拍节点数。
void RandomShapes() {
    constexpr std::uint64_t kSeed = 0xB4E7702026ULL;
    constexpr int kIterations = 100000;
    Rng rng(kSeed);
    std::size_t total_nodes = 0;
    std::size_t max_nodes = 0;
    int mismatches = 0;
    for (int i = 0; i < kIterations; ++i) {
        std::size_t built = 0;
        const int depth = 1 + static_cast<int>(rng.Range(8));
        ErrorPtr root = BuildRandomTree(rng, depth, &built);
        const std::size_t flattened = CountNodes(root);
        if (flattened != built) {
            ++mismatches;
        }
        total_nodes += built;
        if (built > max_nodes) {
            max_nodes = built;
        }
    }
    B4_CHECK(mismatches == 0);
    B4_CHECK(total_nodes >= static_cast<std::size_t>(kIterations));
    std::printf(
        "[error][b4-random] seed=0x%llX shapes=%d nodes=%zu max-nodes=%zu mismatches=%d\n",
        static_cast<unsigned long long>(kSeed), kIterations, total_nodes, max_nodes, mismatches);
}

/// @brief ③ 3 个真实场景。
void RealScenarios() {
    // 场景 1：I/O —— 配置文件缺失，外层追加载入上下文。
    {
        ErrorPtr cause = MakeError<go2cpp::error::FileNotFoundError>(
            "open failed", "/etc/go2cpp/app.conf");
        ErrorPtr err = Wrap(std::move(cause), "load config");
        B4_CHECK(err != nullptr);
        B4_CHECK(err->Code() == ErrorCode::kWrappedError);
        B4_CHECK(err->IsA("go2cpp.WrappedError"));
        const std::string text = ErrorMessage(err);
        B4_CHECK(text.find("load config") != std::string::npos);
        B4_CHECK(text.find("/etc/go2cpp/app.conf") != std::string::npos);
        B4_CHECK(CountNodes(err) == 2);
    }
    // 场景 2：网络 —— 超时 + 对端不可用，聚合成一个 Join 给上层重试决策。
    {
        ErrorPtr timeout = MakeError<TimeoutError>("read timed out");
        ErrorPtr unavailable =
            MakeError<IOError>("peer unavailable", "", ErrorCode::kUnavailable);
        ErrorPtr joined = Join({timeout, unavailable, nullptr});
        B4_CHECK(joined != nullptr);
        B4_CHECK(joined->IsA("go2cpp.JoinError"));
        B4_CHECK(joined->UnwrapAll().size() == 2U);
        B4_CHECK(ErrorCodeOf(timeout) == ErrorCode::kTimeout);
        B4_CHECK(ErrorCodeOf(unavailable) == ErrorCode::kUnavailable);
        B4_CHECK(ErrorMessage(joined).find("timed out") != std::string::npos);
    }
    // 场景 3：配置 —— JSON 格式错误 + 参数错误一起返回给调用方。
    {
        ErrorPtr format = MakeError<FormatError>("unexpected token", "json");
        ErrorPtr argument = MakeError<ArgumentError>("port out of range");
        ErrorPtr joined = Join({format, argument});
        B4_CHECK(joined != nullptr);
        B4_CHECK(joined->UnwrapAll().size() == 2U);
        const std::string text = ErrorMessage(joined);
        B4_CHECK(text.find("[format=json]") != std::string::npos);
        B4_CHECK(text.find("port out of range") != std::string::npos);
    }
    std::printf("[error][b4-scenarios] io/network/config ok\n");
}

/// @brief ④ 混合：并发构建/展平 + 慢格式化 + 部分失败。
void Mixed() {
    constexpr int kThreads = 4;
    constexpr int kPerThread = 5000;
    std::atomic<std::uint64_t> nodes{0};
    std::atomic<int> partial_failures{0};
    std::atomic<bool> stop{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            Rng rng(0x1000 + t);
            for (int i = 0; i < kPerThread; ++i) {
                std::size_t built = 0;
                ErrorPtr root = BuildRandomTree(rng, 1 + static_cast<int>(rng.Range(6)), &built);
                nodes.fetch_add(CountNodes(root), std::memory_order_relaxed);
                if (root == nullptr) {
                    partial_failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    // 部分失败路径：空 cause 被过滤、Wrap(nullptr) 为空、空 Join 为空。
    workers.emplace_back([&] {
        for (int i = 0; i < 1000; ++i) {
            ErrorPtr joined = Join({nullptr, nullptr});
            ErrorPtr wrapped = Wrap(nullptr, "ctx");
            ErrorPtr empty = Join(std::vector<ErrorPtr>{});
            std::vector<ErrorPtr> null_unwrap = UnwrapAll(nullptr);
            if (joined == nullptr && wrapped == nullptr && empty == nullptr &&
                null_unwrap.empty()) {
                partial_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    // 慢格式化：模拟错误上报线程，每 100 次 sleep 20µs。
    std::thread reporter([&] {
        int iterations = 0;
        std::uint64_t bytes = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            bytes += ErrorMessage(MakeError<IOError>("slow", "/slow")).size();
            if (++iterations % 100 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        }
        B4_CHECK(bytes > 0);
    });
    for (auto& th : workers) {
        th.join();
    }
    stop.store(true, std::memory_order_relaxed);
    reporter.join();

    B4_CHECK(partial_failures.load() == 1000);
    B4_CHECK(nodes.load() > 0);
    std::printf(
        "[error][b4-mixed] threads=%d nodes=%llu partial-failures=%d\n", kThreads + 2,
        static_cast<unsigned long long>(nodes.load()), partial_failures.load());
}

}  // namespace

int main() {
    std::printf("=== error B4 (seed=0x%llX) ===\n",
                static_cast<unsigned long long>(0xB4E7702026ULL));
    StressMillion();
    RandomShapes();
    RealScenarios();
    Mixed();
    std::printf("checks=%d failures=%d\n", g_checks.load(), g_failures.load());
    return g_failures.load() == 0 ? 0 : 1;
}
