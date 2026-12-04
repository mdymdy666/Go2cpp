/**
 * @file common.hpp
 * @brief demo01 公共基础设施：时钟、JSON 文本、查询参数、HTTP 响应、分位数。
 *
 * 本文件不持有任何业务状态，只提供**无副作用**的小工具，供调度器探针、
 * Fiber 实验、原语压测、锁对照、运行时对照与 Web UI 共用。所有函数都允许
 * 在 Fiber 上调用：内部最多做一次 `std::string` 分配，不做阻塞 IO。
 *
 * 约定：
 * - 时间统一用 `steady_clock`（单调，不受 NTP 影响）；
 * - 分位数用最近邻（ceil(p*n)-1），与 demo06 的实现一致，便于跨 demo 对照；
 * - JSON 一律手写拼接：字段顺序稳定、无第三方依赖、便于 grep 审计。
 *
 * @copyright MIT License
 */
#pragma once

#include "go2cpp/network/http.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace demo01 {

using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------------------
// 端口与容量常量
// ---------------------------------------------------------------------------

/// 业务 HTTP / Web UI 端口（写死；可用 --port 覆盖，仅用于本机调试）。
constexpr std::uint16_t kDefaultHttpPort = 30301;

/// 调度器 P 数量（4 个 P + 4 个常驻 M，与 demo03/demo06 对齐）。
constexpr std::size_t kSchedulerThreads = 4;
/// UI 采样周期：每 500ms 一次（与前端轮询同频）。
constexpr std::chrono::milliseconds kSampleInterval{500};
/// 每个曲线保留的历史点（500ms × 120 = 60 秒）。
constexpr std::size_t kHistoryPoints = 120;
/// 历史表格最多保留行数。
constexpr std::size_t kMaxHistoryRows = 40;

/// 单次 fiber 实验的并发数上限（100/1000/10000 三档在 UI 上固定）。
constexpr std::uint64_t kMaxFiberSpawn = 20'000;
/// 单次原语压测的操作数上限。
constexpr std::uint64_t kMaxPrimitiveOps = 200'000;
/// 原语压测并发上限。
constexpr std::uint64_t kMaxPrimitiveConcurrency = 32;
/// 锁对照的并发上限（std::mutex 侧可能泄漏线程，不宜过大）。
constexpr std::uint64_t kMaxCompareConcurrency = 16;
/// 运行时对照的并发上限。
constexpr std::uint64_t kMaxBenchConcurrency = 32;
/// 运行时对照的请求数上限。
constexpr std::uint64_t kMaxBenchRequests = 400;
/// 单次演示负载预算（超过就自动收敛并如实标注 deadline）。
constexpr std::chrono::seconds kRunBudget{6};

// ---------------------------------------------------------------------------
// 时间与格式化
// ---------------------------------------------------------------------------

/// @brief 单调时钟纳秒。
std::uint64_t NowNs() noexcept;
/// @brief 单调时钟毫秒。
std::uint64_t NowMs() noexcept;
/// @brief 墙钟字符串 `HH:MM:SS.mmm`（用于历史表）。
std::string NowStamp();
/// @brief 固定小数位文本；非有限值输出 `0`。
std::string Fmt(double value, int precision = 2);
/// @brief 千分位整数文本（1234567 -> 1,234,567）。
std::string Thousands(std::uint64_t value);
/// @brief JSON 字符串内容转义（不含两侧引号）。
std::string JsonEscape(std::string_view text);
/// @brief JSON 字符串字面量（含两侧引号）。
std::string Quote(std::string_view text);

// ---------------------------------------------------------------------------
// 查询参数
// ---------------------------------------------------------------------------

/// @brief 读取无符号参数并夹到 [lo, hi]；缺失/非法回落到 fallback（同样夹紧）。
std::uint64_t QueryU64(const go2cpp::http::QueryValues& params,
                       const std::string& key, std::uint64_t fallback,
                       std::uint64_t lo, std::uint64_t hi);
/// @brief 原始查询串重载（内部 `decode_query`）。
std::uint64_t QueryU64(std::string_view raw_query, const std::string& key,
                       std::uint64_t fallback, std::uint64_t lo,
                       std::uint64_t hi);
/// @brief 读取字符串参数；缺失返回空串。只接受 [A-Za-z0-9_-]（防注入）。
std::string QueryToken(const go2cpp::http::QueryValues& params,
                       const std::string& key);
/// @brief 原始查询串重载（内部 `decode_query`）。
std::string QueryToken(std::string_view raw_query, const std::string& key);

// ---------------------------------------------------------------------------
// HTTP 响应
// ---------------------------------------------------------------------------

/// @brief JSON 响应（统一 no-store）。
go2cpp::http::Response HttpJson(std::string body,
                                go2cpp::http::Status status =
                                    go2cpp::http::Status::OK);
/// @brief HTML 响应。
go2cpp::http::Response HttpHtml(std::string body);
/// @brief 纯文本响应。
go2cpp::http::Response HttpText(std::string body,
                                go2cpp::http::Status status =
                                    go2cpp::http::Status::OK);
/// @brief 错误 JSON：`{"ok":false,"error":...,"detail":...}`。
go2cpp::http::Response HttpError(go2cpp::http::Status status,
                                 std::string_view error,
                                 std::string_view detail = {});

// ---------------------------------------------------------------------------
// 统计
// ---------------------------------------------------------------------------

/// @brief 延迟/耗时分布（单位由调用方决定，demo 内统一用毫秒）。
struct LatencyStats {
    std::size_t count{0};
    double min{0.0};
    double mean{0.0};
    double p50{0.0};
    double p90{0.0};
    double p99{0.0};
    double p999{0.0};
    double max{0.0};
};

/// @brief 计算分位数（会复制并排序输入；空输入返回全 0）。
LatencyStats Summarize(std::vector<double> samples);

/// @brief 把 LatencyStats 序列化成 JSON 对象内容（不含外层花括号）。
std::string LatencyJson(const LatencyStats& stats);

// ---------------------------------------------------------------------------
// 进程/线程环境
// ---------------------------------------------------------------------------

/// @brief 当前 Fiber 的 gid；不在 Fiber 上返回 0。
std::uint64_t CurrentGId();
/// @brief 当前 OS 线程 id（Linux TID）；非 Linux 返回 0。
long CurrentOsTid();
/// @brief 进程常驻内存（KB）；读取失败返回 0。
std::uint64_t ProcessRssKb();
/// @brief 可用 CPU 数（硬件并发）。
std::size_t CpuCount();
/// @brief 线程数（/proc/self/status Threads）。
std::uint64_t ThreadCount();

/// @brief 进程启动以来的毫秒数（以第一次调用为基准）。
std::uint64_t UptimeMs();

// ---------------------------------------------------------------------------
// 固定容量环形历史（UI 曲线 + 历史表共用）
// ---------------------------------------------------------------------------

/// @brief 线程安全的 double 环形缓冲；`Push` 覆盖最旧点。
class RingBuffer {
public:
    explicit RingBuffer(std::size_t capacity = kHistoryPoints);

    void Push(double value);
    void Clear();
    std::size_t Size() const;
    /// @brief 按旧 → 新顺序复制。
    std::vector<double> Values() const;

private:
    mutable std::mutex mutex_;
    std::size_t capacity_;
    std::vector<double> values_;
};

}  // namespace demo01
