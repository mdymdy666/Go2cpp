/**
 * @file baseline_probe.hpp
 * @brief 外部基座实例探针：真实读取 30201 的 `/debug/scheduler` 与 `/debug/events`。
 *
 * ## 为什么需要它
 *
 * 30301 这个 demo 自己就是一个 GMP 进程，光看自己容易变成「自说自话」。
 * 30201 上跑着基座自带的 `gmp_demo`（pid 由运行时实测），它把同一套
 * `Scheduler` 的公开调试面暴露成 HTTP：
 *
 * - `GET http://127.0.0.1:30201/debug/scheduler` —— P/M/G 计数、runqueue、
 *   `metrics.task_runs`、`seq_at_start/seq_at_end`；
 * - `GET http://127.0.0.1:30201/debug/events` —— 事件总线容量、`seq_last`、
 *   `published_events`、`totals.park/wake/enqueue/steal/g_created/...`。
 *
 * 本探针用基座自己的 `go2cpp::http::Client` 发真实 HTTP 请求、用基座的
 * `go2cpp::json::Parser` 解析响应，然后把**逐字段来源**写进 JSON
 * （`provenance`），UI 上每个数字都能回溯到某个 endpoint。
 *
 * ## 错误契约（结构化，不白屏）
 *
 * 30201 不可达 / 非 200 / JSON 解析失败时，`ok=false`，并给出：
 * `error.code`、`error.message`、`error.endpoint`、`error.hint`、`error.at_ms`。
 * 同时 `stale=true` 保留上一次成功样本（页面继续显示旧值并显著标红），
 * 而不是把数字清空或让前端炸掉。
 *
 * ## 线程模型
 *
 * `Start()` 起一条**独立 std::thread**（不是 Fiber）：HTTP Client 是阻塞
 * socket，放在 Fiber 上会长期占用 M。采样周期默认 1.5s；`RefreshNow()` 可在
 * 任意线程/Fiber 调用（内部互斥 + 同步 HTTP），selftest 用它探测坏端点。
 *
 * @copyright MIT License
 */
#pragma once

#include "common.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 一次抓取的结构化错误。
struct BaselineError {
    std::string code;      ///< unreachable / http-status / parse-failed / empty-body
    std::string message;   ///< 底层错误原文（不翻译、不美化）
    std::string endpoint;  ///< 出错的具体 endpoint
    std::string hint;      ///< 下一步怎么查（curl 命令）
    std::uint64_t at_ms{0};
};

/// @brief 30201 单次采样的字段（全部来自真实 JSON）。
struct BaselineSample {
    bool ok{false};
    std::uint64_t fetched_at_ms{0};
    std::uint64_t latency_ms{0};
    int pid{0};
    int processor_count{0};
    int worker_count{0};
    std::uint64_t runnable_total{0};
    std::uint64_t runnable_global{0};
    std::uint64_t task_runs{0};
    std::uint64_t uptime_ms{0};
    std::uint64_t published_events{0};
    std::uint64_t event_seq_last{0};
    std::uint64_t event_count{0};
    std::uint64_t event_capacity{0};
    std::uint64_t park_total{0};
    std::uint64_t park_return_total{0};
    std::uint64_t wake_total{0};
    std::uint64_t enqueue_total{0};
    std::uint64_t steal_ok_total{0};
    std::uint64_t g_created_total{0};
    std::uint64_t g_completed_total{0};
    std::string scheduler_schema;
    std::string events_schema;
    BaselineError error;
};

/// @brief 历史曲线点（UI 画 30201 的 runnable / event seq）。
struct BaselinePoint {
    std::uint64_t at_ms{0};
    bool ok{false};
    int pid{0};
    std::uint64_t runnable{0};
    std::uint64_t event_seq{0};
    std::uint64_t park_total{0};
};

/// @brief 外部基座实例探针。
class BaselineProbe {
public:
    BaselineProbe(std::string host, std::uint16_t port, int local_pid);
    ~BaselineProbe();

    BaselineProbe(const BaselineProbe&) = delete;
    BaselineProbe& operator=(const BaselineProbe&) = delete;

    /// @brief 起采样线程（幂等）；启动时先同步抓一次，失败也立即返回。
    void Start();
    /// @brief 停采样线程（幂等，join）。
    void Stop();

    /// @brief 同步抓一次（任意线程可调）；返回是否成功。
    bool RefreshNow();

    /// @brief `/api/snapshot` 的 `baseline` 段。
    std::string StatusJson();
    /// @brief `/api/baseline`：同 StatusJson + 字段来源 + 历史。
    std::string DetailJson();

    /// @brief 最近一次抓取是否成功。
    bool Ok() const;
    /// @brief 外部 pid（最近一次成功样本）。
    int ExternalPid() const;

    /// @brief 一次探测（不改变本对象状态）；selftest 用坏端点验证结构化错误。
    static BaselineSample ProbeOnce(const std::string& host, std::uint16_t port,
                                    std::chrono::milliseconds timeout);

private:
    void Loop();

    std::string host_;
    std::uint16_t port_;
    int local_pid_;

    std::atomic<bool> stop_{false};
    std::thread sampler_;
    bool started_{false};

    mutable std::mutex mutex_;
    BaselineSample last_;      ///< 最近一次（成功或失败）
    BaselineSample last_ok_;   ///< 最近一次成功（stale 时展示）
    bool ever_ok_{false};
    std::vector<BaselinePoint> history_;
};

}  // namespace demo01
