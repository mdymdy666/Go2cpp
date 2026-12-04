/**
 * @file runtime_bench.hpp
 * @brief GMP 版 vs bento 版：**同一套业务端点**的双运行时压测。
 *
 * ## 拓扑（只固定占 30301）
 *
 * - **GMP 侧**：本进程主服务 `127.0.0.1:30301`，`http::Server` 跑在
 *   `io::IOManager` 上，一条连接一个 G；业务函数里的 `sleep_for` 被 hook
 *   成 park，M 被释放，32 个并发请求可以同时「睡」。
 * - **bento 侧**：进程内再起一个 `bento::HttpServer`，监听
 *   `127.0.0.1:0`（内核分配的临时端口，不占固定端口）。它的 handler 在
 *   固定 4 个 worker 线程上执行，`sleep_for` 真阻塞 worker；并发 > 4 时
 *   请求排队。
 * - 两侧 handler 调用**同一个业务函数** `ExecutePayload(ms, work)`，
 *   请求路径都叫 `/bench/payload`，参数语义一致。
 *
 * ## 读数
 *
 * 客户端是自己实现的 `http::Client` 多线程压测器（conc 个线程抢 n 个请求），
 * 每侧独立统计 P50/P99/P999、吞吐与错误率。两侧同时开跑，结果如实展示；
 * 如果 bento 侧反而更快（比如 sleep=0 的纯计算场景），也照实输出，不做
 * 「GMP 一定赢」的预设。
 *
 * ## 局限（README 同步声明）
 *
 * - 两侧共享同一台机器的 CPU/网络栈，客户端线程也占 CPU；
 * - bento 侧是临时端口，端口号每次启动不同，JSON 里给出实际值；
 * - 这是**教学对照**，不是严谨的基准测试（没有绑核、没有 5 轮中位数）。
 */
#pragma once

#include "common.hpp"

#include "go2cpp/bento/net/http_server.hpp"
#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 压测的一侧统计。
struct BenchSide {
    std::string runtime;
    std::uint64_t total{0};
    std::uint64_t done{0};
    std::uint64_t ok{0};
    std::uint64_t fail{0};
    std::uint64_t retries{0};
    double elapsed_ms{0.0};
    double throughput{0.0};
    double error_rate{0.0};
    LatencyStats latency;
    std::string last_error;
};

/// @brief 一次压测的完整结果。
struct BenchRun {
    std::string at;
    std::string kind{"io"};
    std::uint64_t conc{0};
    std::uint64_t n{0};
    std::uint64_t ms{0};
    std::uint64_t work{0};
    bool running{false};
    BenchSide gmp;
    BenchSide bento;

    BenchRun() : gmp{}, bento{} {}
};

/// @brief 双运行时压测台。
class RuntimeBench {
public:
    RuntimeBench(go2cpp::Scheduler& scheduler, std::uint16_t gmp_port);
    ~RuntimeBench();

    RuntimeBench(const RuntimeBench&) = delete;
    RuntimeBench& operator=(const RuntimeBench&) = delete;

    /// @brief 启动进程内 bento 对照服务（127.0.0.1:0）。
    bool StartBentoServer(std::string* error);
    /// @brief 实际监听端口（失败返回 0）。
    std::uint16_t BentoTargetPort() const;

    /// @brief 启动一次压测（后台线程执行，立即返回 JSON）。
    std::string Start(std::uint64_t conc, std::uint64_t n, const std::string& kind,
                      std::uint64_t ms, std::uint64_t work);
    std::string StatusJson();
    void Reset();
    bool Running() const;

    /// @brief 两侧 handler 共用的业务函数：模拟 IO（sleep）+ 计算。
    static void ExecutePayload(std::uint64_t ms, std::uint64_t work);

private:
    struct BenchConfig {
        std::uint64_t conc{8};
        std::uint64_t n{60};
        std::string kind{"io"};
        std::uint64_t ms{20};
        std::uint64_t work{20000};
    };

    void Run(const BenchConfig& config);
    BenchSide BenchOne(const std::string& base, const BenchConfig& config,
                       std::atomic<bool>* stop);

    go2cpp::Scheduler& scheduler_;
    std::uint16_t gmp_port_;
    go2cpp::bento::HttpServer bento_server_;
    std::uint16_t bento_port_{0};
    std::atomic<bool> bento_started_{false};

    std::atomic<bool> running_{false};
    mutable std::mutex mutex_;
    BenchRun current_;
    std::deque<BenchRun> history_;
    std::thread worker_;

    RingBuffer gmp_p50_curve_{kHistoryPoints};
    RingBuffer bento_p50_curve_{kHistoryPoints};
};

}  // namespace demo01
