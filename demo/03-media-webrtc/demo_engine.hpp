/**
 * @file demo_engine.hpp
 * @brief demo 03 的场景引擎：6 个可独立运行的媒体/WebRTC 实验。
 *
 * 每个场景是一个**真实调用 `go2cpp::media`** 的离线实验（RTP/RTCP、SRTP、
 * jitter buffer、NACK/RTX、TWCC/GCC、P2P 媒体通道）。场景在后台线程运行，
 * HTTP 请求只读其快照；运行中的指标/曲线会逐步写入，因此 UI 每 500ms 刷新
 * 能看到中间数字，而不是「点完等 2 秒突然出结果」。
 *
 * 线程模型：
 * - DemoEngine 持有一组 ScenarioSlot；每个槽内部有 mutex，写（场景线程）与读
 *   （HTTP worker）互斥；
 * - 同一个场景同时只允许一个 run；不同场景可并行；
 * - 析构时置 cancel 并 join 全部 worker。
 */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace demo03 {

/// @brief 曲线上的一个点（x 为场景自定义横轴，通常是毫秒/包序号）。
struct SeriesPoint {
    double x = 0.0;
    double y = 0.0;
};

/// @brief 一条曲线。
struct Series {
    std::string name;   ///< 图例名（中文）。
    std::string unit;   ///< 纵轴单位（如 "kbps" / "ms" / "%"）。
    std::string color;  ///< 前端画线颜色（CSS 十六进制）。
    std::vector<SeriesPoint> points;
};

/// @brief 一个数字卡片。
struct Metric {
    std::string key;    ///< 稳定 key（API 用）。
    std::string label;  ///< 展示名。
    std::string value;  ///< 已格式化的值。
    std::string unit;   ///< 单位（可为空）。
    std::string hint;   ///< 可选提示（tooltip）。
};

/// @brief 一条日志。
struct LogLine {
    std::int64_t at_unix_ms = 0;
    std::string level;  ///< info / ok / warn / error。
    std::string text;
};

/// @brief 场景对外的完整状态（HTTP 快照的单元）。
struct ScenarioState {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string status;  ///< idle / running / done / error
    std::string phase;   ///< 当前阶段的人类可读描述
    std::string summary; ///< 完成后的结论
    std::string error;   ///< 失败原因
    std::uint64_t run_id = 0;
    std::int64_t started_at_ms = 0;
    std::int64_t finished_at_ms = 0;
    std::uint64_t duration_ms = 0;
    /// @brief 本次运行实际使用的输入参数（UI 与全跑汇总表展示）。
    std::vector<Metric> inputs;
    std::vector<Metric> metrics;
    std::vector<Series> series;
    std::vector<LogLine> log;
};

/// @brief 一个可调输入参数的定义（UI 用 number 控件渲染）。
struct ParamSpec {
    std::string key;    ///< API/JSON 字段名。
    std::string label;  ///< 展示名。
    std::string unit;   ///< 单位（可为空）。
    std::string hint;   ///< 语义说明（tooltip）。
    double min_value = 0.0;
    double max_value = 0.0;
    double default_value = 0.0;
    double step = 1.0;
};

/// @brief 参数覆盖表：key -> 用户输入值；未知 key 忽略，越界值 clamp。
using ParamMap = std::map<std::string, double>;

/// @brief 场景的参数定义；未知场景返回空表。
const std::vector<ParamSpec>& ParamsFor(std::string_view key);

/// @brief 一个场景槽：加锁的状态容器 + 场景线程用的写接口。
class ScenarioSlot final {
 public:
    ScenarioSlot(std::string id, std::string title, std::string subtitle);

    ScenarioSlot(const ScenarioSlot&) = delete;
    ScenarioSlot& operator=(const ScenarioSlot&) = delete;

    /// @brief 复制一份状态（HTTP 读路径）。
    ScenarioState Snapshot() const;

    /// @brief 场景开始：分配 run_id，记录输入参数，清空旧结果，状态置 running。
    void BeginRun(std::uint64_t run_id, std::vector<Metric> inputs);
    /// @brief 更新阶段文案。
    void SetPhase(std::string phase);
    /// @brief 完成：状态 done，写 summary 与耗时。
    void Finish(std::string summary);
    /// @brief 失败：状态 error，写 error 与耗时。
    void Fail(std::string error);

    /// @brief 写入/覆盖一个指标（按 key 去重）。
    void SetMetric(std::string key, std::string label, std::string value, std::string unit,
                   std::string hint = {});
    /// @brief 整体替换一条曲线。
    void SetSeries(std::string name, std::string unit, std::string color,
                   std::vector<SeriesPoint> points);
    /// @brief 追加一个曲线点（曲线不存在时创建）；点太多时内部做等距降采样。
    void AddSeriesPoint(std::string name, std::string unit, std::string color, double x, double y,
                        std::size_t max_points = 120);
    /// @brief 追加日志（只保留最近 `kMaxLogLines` 条）。
    void Log(std::string level, std::string text);
    /// @brief 清空结果（保留标题）。
    void Reset();

    /// @brief 场景 id。
    const std::string& id() const noexcept { return id_; }
    /// @brief 是否正在运行（锁内读）。
    bool running() const;

 private:
    /// @brief 日志上限：UI 只展示最近几条，但保留稍多便于排查。
    static constexpr std::size_t kMaxLogLines = 20;

    std::string id_;
    std::string title_;
    std::string subtitle_;
    mutable std::mutex mu_;
    ScenarioState state_;
};

/// @brief 一场运行的上下文：场景实现只通过它写状态，不直接接触锁。
struct RunContext {
    ScenarioSlot* slot = nullptr;
    std::atomic<bool>* cancel = nullptr;
    std::int64_t started_ms = 0;
    /// @brief 本次运行的有效参数（已 clamp；缺省值来自 ParamSpec）。
    ParamMap params;

    /// @brief 是否已被要求停止（窗口关闭 / 重置）。
    bool Cancelled() const noexcept;
    /// @brief 设置阶段。
    void Phase(std::string phase) const;
    /// @brief 写指标。
    void Metric(std::string key, std::string label, std::string value, std::string unit = {},
                std::string hint = {}) const;
    /// @brief 整体替换曲线。
    void Series(std::string name, std::string unit, std::string color,
                std::vector<SeriesPoint> points) const;
    /// @brief 追加曲线点。
    void Point(std::string name, std::string unit, std::string color, double x, double y) const;
    /// @brief 写日志。
    void Log(std::string level, std::string text) const;
    /// @brief 读一个参数；不存在时返回 fallback。
    double Param(std::string_view key, double fallback) const;
    /// @brief 距离开始已过毫秒。
    std::uint64_t ElapsedMs() const;
};

/// @brief 场景注册表（顺序即 UI 卡片顺序）。
enum class ScenarioId : std::uint8_t {
    kRtp = 0,
    kSrtp = 1,
    kJitter = 2,
    kNack = 3,
    kTwcc = 4,
    kP2p = 5,
};

/// @brief 场景数量。
inline constexpr std::size_t kScenarioCount = 6;

/// @brief 场景 id 元数据。
struct ScenarioMeta {
    ScenarioId id;
    const char* key;
    const char* title;
    const char* subtitle;
};

/// @brief 全部场景元数据（6 项，顺序固定）。
const std::vector<ScenarioMeta>& ScenarioCatalog();

/// @brief 场景 key -> 下标；未知返回 -1。
int ScenarioIndex(std::string_view key);

/// @brief 场景引擎：启动/停止/快照/JSON。
class DemoEngine final {
 public:
    DemoEngine();
    ~DemoEngine();

    DemoEngine(const DemoEngine&) = delete;
    DemoEngine& operator=(const DemoEngine&) = delete;

    /// @brief 启动一个场景；未知 id 或已在运行返回 false。
    /// @param overrides 用户在 UI 里改过的参数；缺省用 ParamSpec 默认值。
    bool StartRun(const std::string& key, const ParamMap& overrides = {});
    /// @brief 启动全部场景（已在运行的跳过）；返回实际启动数。
    std::size_t StartAll();
    /// @brief 请求全部停止并清空结果（运行中的线程会在检查点退出）。
    void Reset();
    /// @brief 覆盖场景的停止标记（析构/重置共用）。
    void RequestStop();

    /// @brief 全部场景快照（顺序同 catalog）。
    std::vector<ScenarioState> Snapshot() const;
    /// @brief 单个场景快照；未知 id 返回 false。
    bool SnapshotOne(const std::string& key, ScenarioState* out) const;

    /// @brief 是否有场景在运行。
    bool AnyRunning() const;
    /// @brief 进程启动至今毫秒。
    std::uint64_t UptimeMs() const;
    /// @brief 已启动过的总运行次数（含失败）。
    std::uint64_t TotalRuns() const noexcept { return run_seq_.load(std::memory_order_relaxed); }

    /// @brief 全部状态的 JSON（`/api/status`）。
    std::string StatusJson() const;
    /// @brief 单个场景的 JSON；未知 id 返回空串。
    std::string ScenarioJson(const std::string& key) const;
    /// @brief 服务元数据 JSON（`/api/meta`）。
    std::string MetaJson() const;

 private:
    /// @brief 一个场景线程 + 完成标记（用于回收线程对象）。
    struct WorkerRecord {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    /// @brief 场景线程入口。
    void RunWorker(ScenarioId id, std::uint64_t run_id, std::atomic<bool>* cancel, ParamMap params);
    /// @brief 场景分发。
    static void Dispatch(ScenarioId id, RunContext& ctx);

    std::vector<std::unique_ptr<ScenarioSlot>> slots_;
    mutable std::mutex mu_;
    std::vector<WorkerRecord> workers_;
    std::array<std::atomic<bool>, kScenarioCount> cancels_{};
    std::atomic<std::uint64_t> run_seq_{0};
    std::atomic<bool> stop_all_{false};
    std::chrono::steady_clock::time_point started_;
};

}  // namespace demo03
