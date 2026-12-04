#pragma once

/**
 * @file demo_types.hpp
 * @brief demo 04 的公共数据模型：卡片状态、结果表、日志与格式化小工具。
 *
 * @details 整个 demo 是「一张卡片一个实验」的结构：
 *
 *          | card id      | 实验内容                         | 真实协议 |
 *          |--------------|----------------------------------|----------|
 *          | `stun`       | Binding 请求 / XOR-MAPPED-ADDRESS | RFC 5389 |
 *          | `candidates` | host / srflx / relay 候选与优先级 | RFC 8445 |
 *          | `punch`      | 双 Peer 互发 ICE 检查，UDP 打洞   | RFC 8445 |
 *          | `turn`       | Allocate / Send / Data 中继兜底   | 简化 TURN |
 *          | `nat`        | 四类 NAT 检测 + 真实打洞成功率     | RFC 3489 |
 *          | `netinfo`    | 本机接口 + 生产 TCP 端口只读探测   | 系统调用 |
 *
 *          HTTP 线程只读 CardData 的快照，worker 线程只通过 CardSink 写入；
 *          两者用 DemoState 的互斥量隔离。卡片函数不直接持有 DemoState。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include <chrono>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace demo04 {

using Clock = std::chrono::steady_clock;

/// 卡片运行状态（字符串直接进 JSON / CSS class）。
inline constexpr const char* kStatusIdle = "idle";
inline constexpr const char* kStatusQueued = "queued";
inline constexpr const char* kStatusRunning = "running";
inline constexpr const char* kStatusDone = "done";
inline constexpr const char* kStatusError = "error";

/**
 * @brief 一张卡的完整可观测状态。
 *
 * @details `rows` 是二维字符串表：所有实验都先归一化成「列名 + 行」，
 *          Web UI 不需要理解任何协议字段，只负责渲染。`metrics` 是有序的
 *          (键, 值) 列表，用于卡片顶部的数字徽章（保持插入顺序，避免
 *          std::map 的字典序把「关键指标」排到后面）。
 */
struct CardData {
    std::string id;        ///< ASCII 标识（API 参数用）。
    std::string title;     ///< 中文标题。
    std::string subtitle;  ///< 一句话说明（UI 副标题）。
    std::string accent;    ///< CSS 强调色（#rrggbb）。
    std::string status = kStatusIdle;
    std::string summary = "尚未运行";
    std::string error;     ///< status=error 时的失败原因。
    std::uint64_t revision = 0;   ///< 每次写入 +1，UI 可据此跳过重绘。
    std::uint64_t run_count = 0;  ///< 已成功/失败完成的次数。
    std::int64_t started_ms = 0;  ///< 本次开始时刻（Unix 毫秒）。
    std::int64_t duration_ms = 0; ///< 本次耗时。
    std::int64_t updated_ms = 0;  ///< 最近一次写入时刻。
    std::vector<std::pair<std::string, std::string>> metrics;
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> logs;
};

/// 卡片静态描述（构造时注册，不由 worker 修改）。
struct CardDescriptor {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string accent;
};

/**
 * @brief 卡片向状态仓库写结果的唯一接口。
 *
 * @details 由 DemoState 的 worker 注入；实现内部加锁，因此卡片代码可以
 *          在任意耗时操作中间逐行 `Log()`，Web UI 500ms 轮询即可看到进度。
 *          所有方法都是线程安全的，但约定只有 worker 线程调用。
 */
class CardSink {
public:
    virtual ~CardSink() = default;

    /// 追加一行带时间戳的日志（实现会裁剪到最近 N 行）。
    virtual void Log(const std::string& line) = 0;
    /// 更新卡片顶部的结论摘要。
    virtual void SetSummary(const std::string& summary) = 0;
    /// 追加一个指标徽章（同键会覆盖）。
    virtual void Metric(const std::string& key, const std::string& value) = 0;
    /// 设置结果表列名（同时清空旧行）。
    virtual void SetColumns(std::vector<std::string> columns) = 0;
    /// 追加一行结果。
    virtual void AddRow(std::vector<std::string> row) = 0;
    /// 清空结果表（保留列名）。
    virtual void ClearRows() = 0;
    /// 标记成功完成。
    virtual void Done(const std::string& summary) = 0;
    /// 标记失败（卡片仍会保留已产生的日志/表格，便于排障）。
    virtual void Fail(const std::string& error) = 0;
};

/// 生产 TCP ICE 端口的只读探测结果（不发送任何应用数据）。
struct PublicProbeResult {
    bool attempted = false;
    bool connected = false;
    std::string target = "8.148.80.173:30003";
    std::string local;
    std::string remote;
    std::string error;
    std::string timestamp;
    double connect_ms = 0.0;
    std::uint64_t bytes_sent = 0;
};

// ---------------------------------------------------------------------------
// 格式化工具（header-only，避免为几行函数单开一个 TU）
// ---------------------------------------------------------------------------

/// 当前 Unix 毫秒。
inline std::int64_t UnixMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// 日志时间戳：`HH:MM:SS.mmm`（本地时区，仅用于人读）。
inline std::string ClockStamp(std::int64_t unix_ms) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &seconds);
#else
    localtime_r(&seconds, &tm);
#endif
    std::ostringstream out;
    out << std::put_time(&tm, "%H:%M:%S") << '.' << std::setw(3) << std::setfill('0')
        << (unix_ms % 1000);
    return out.str();
}

/// 耗时的人类可读形式。
inline std::string FormatDuration(std::int64_t ms) {
    if (ms < 1000) {
        return std::to_string(ms) + " ms";
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << (static_cast<double>(ms) / 1000.0) << " s";
    return out.str();
}

/// 固定小数位浮点。
inline std::string Fmt(double value, int precision = 2) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

/// 字节数的可读形式。
inline std::string FormatBytes(std::uint64_t bytes) {
    static const char* kUnits[] = {"B", "KiB", "MiB", "GiB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(unit == 0 ? 0 : 1) << value << ' ' << kUnits[unit];
    return out.str();
}

/// 8 位十六进制（foundation / 事务 ID 展示用）。
inline std::string Hex8(std::uint32_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

/// 12 字节事务 ID 的缩写（前 4 字节）。
inline std::string TransactionShort(const std::uint8_t* transaction_id) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) {
        out << std::setw(2) << static_cast<unsigned>(transaction_id[i]);
    }
    return out.str();
}

/// 毫秒时间点差值（steady_clock），用于 RTT。
inline double MillisSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

}  // namespace demo04
