/**
 * @file common.hpp
 * @brief demo 06（网络 + 存储，端口 30306）的公共类型、统计与工具。
 *
 * ## 这个 demo 演示什么
 * - **HTTP/1.1 服务端**：`go2cpp::http::Server` + `Router` 提供 UI 与 API；
 * - **HTTP/1.1 客户端**：`go2cpp::http::Client` 对真实目标做并发 1/10/50/100
 *   压测，对比 keep-alive 与 close，并记录请求日志与延迟分布；
 * - **HTTP/2**：`go2cpp::net::http2::Connection` 客户端/服务端在内存
 *   `Transport` 上做协议栈回环，与 `http::Parser` 的 HTTP/1.1 内存回环对比；
 * - **IO 多路复用**：直接使用 `go2cpp::io` 的 epoll 后端（`IOBackend`）注册、
 *   等待真实 fd，统计唤醒延迟；
 * - **SQLite**：`go2cpp::storage::DB` 批量写 1 万条（单事务 vs 逐条）、
 *   分页查询、WAL 大小与页数统计；
 * - **KV**：`go2cpp::storage::KV` 写入/读取/遍历/Flush，读取引擎内部 Stats。
 *
 * ## 文件划分
 * - `common.hpp/.cpp`：本文件——JSON 工具、URL 解析、只读护栏、延迟统计、
 *   全局状态（所有卡片共享）；
 * - `net_bench.hpp/.cpp`：HTTP/1.1 并发矩阵、HTTP/2 回环、epoll 探针、公网探针；
 * - `storage_bench.hpp/.cpp`：SQLite 与 KV 基准；
 * - `handlers.hpp/.cpp`：路由注册与 JSON/HTML 响应；
 * - `webui.hpp`：内嵌暗色 UI（500ms 轮询、相对路径）；
 * - `main.cpp`：进程装配（监听、accept、连接池）。
 *
 * ## 线程模型
 * 一个 accept 线程 + 4 个连接 worker；基准任务在 detach 的后台线程里顺序执行，
 * 任意时刻只允许一个基准（`g_busy` 原子量）。所有跨线程数据由
 * `AppState::mu` 保护；handler 只做「加锁快照 + 序列化」。
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace demo06 {

using Clock = std::chrono::steady_clock;

/// 演示端口（任务分配 30306，禁止改）。
constexpr std::uint16_t kPort = 30306;
/// 日志环上限：UI 只展示最近 100 条。
constexpr std::size_t kMaxLogs = 100;
/// 单轮延迟样本上限：防止极端参数打爆内存。
constexpr std::size_t kMaxSamples = 20000;
/// 单个并发档的请求数上限。
constexpr std::size_t kMaxCount = 1000;
/// 默认压测目标：本机 30080 的只读健康检查。
constexpr const char* kDefaultTarget = "http://127.0.0.1:30080/healthz";
/// 默认公网探针目标（只做 TCP 连通性探测，见 README 的「未做项」）。
constexpr const char* kPublicHost = "8.148.80.173";
constexpr std::uint16_t kPublicPort = 30001;

// ---------------------------------------------------------------------------
// 进程级停止标记
// ---------------------------------------------------------------------------

/// SIGINT/SIGTERM 置位；accept 循环与后台基准据此退出。
extern std::atomic<bool> g_stop;

// ---------------------------------------------------------------------------
// 通用小工具（实现见 common.cpp）
// ---------------------------------------------------------------------------

/// @brief 把任意字节串转义为 JSON 字符串内容（不含两侧引号）。
std::string JsonEscape(std::string_view in);

/// @brief 当前本地时间 `HH:MM:SS.mmm`（日志表用）。
std::string NowStamp();

/// @brief 当前本地时间 `YYYY-MM-DD HH:MM:SS`（导出与 README 用）。
std::string NowDateTime();

/// @brief 返回 `start` 到现在的毫秒数（steady_clock）。
double MsSince(Clock::time_point start);

/// @brief 当前 Unix 毫秒（wall clock）。
std::int64_t UnixMs();

/// @brief 把字节数格式化为 `1.2 MiB` 形式。
std::string FormatBytes(std::uint64_t bytes);

/// @brief 把 double 格式化为固定小数位（precision 夹到 0..6）。
/// @details 返回 std::string，供拼接中文说明用——**不要**把中文和数字一起
///          塞进固定大小的 `snprintf` 缓冲，截断会切出半个 UTF-8 字符，
///          最终让 JSON 非法。
std::string Fixed(double value, int precision);

/// @brief 最近邻分位数（p ∈ [0,1]）；对入参副本排序，不改调用方数据。
double Percentile(std::vector<double> values, double p);

/// @brief 从有序样本取分位数。
double PercentileSorted(const std::vector<double>& sorted, double p);

/// @brief 解析 `a=1&b=2`（可带前导 '?'）；百分号解码失败时保留原文。
std::unordered_map<std::string, std::string> ParseQuery(std::string raw);

/// @brief 解析整数查询参数并夹到 [lo, hi]；缺省/非法返回 fallback。
int QueryInt(const std::unordered_map<std::string, std::string>& query,
             const char* key, int fallback, int lo, int hi);

/// @brief 解析 `1,10,50` 形式的并发档列表；非法项跳过，空结果回落 {1,10,50,100}。
std::vector<int> ParseIntList(const std::string& text, int max_items);

/// @brief 把 `http://host:port/path` 拆开。
struct ParsedUrl {
    bool ok{false};
    std::string error;
    std::string host;
    std::uint16_t port{80};
    std::string path{"/"};
};

/// @brief 解析明文 `http://` URL；格式非法返回 ok=false。
ParsedUrl ParseUrl(const std::string& url);

/// @brief 只读护栏：只允许 GET，禁止写语义路径与本 demo 自身。
bool IsReadOnlyTarget(const ParsedUrl& url, std::string* reason);

// ---------------------------------------------------------------------------
// 延迟统计：一个并发档 / 一个基准步骤共用
// ---------------------------------------------------------------------------

/**
 * @brief 一组延迟样本 + 计数器的线程内累加器。
 * @details 只由执行基准的单线程写入；handler 读取时持有 `AppState::mu`
 *          并整体拷贝，因此这里不需要内部锁。
 */
struct LatencySeries {
    std::size_t total{0};    ///< 计划请求数。
    std::size_t done{0};     ///< 已完成数。
    std::size_t ok{0};       ///< 成功数（2xx/3xx 或基准定义的命中）。
    std::size_t fail{0};     ///< 失败数。
    double sum_ms{0.0};      ///< 延迟总和（算平均用）。
    double elapsed_ms{0.0};  ///< 墙钟耗时。
    std::uint64_t bytes{0};  ///< 真实收发字节数（能统计到时）。
    bool active{false};      ///< 正在跑。
    bool finished{false};    ///< 已结束。
    std::string last_error;  ///< 最近一条错误（UI 直接展示）。
    std::vector<double> samples;  ///< 延迟样本（最多 kMaxSamples）。

    /// @brief 清空并设置计划数。
    void Reset(std::size_t planned);

    /// @brief 记一条样本（线程内调用）。
    void Add(double ms, bool good);

    /// @brief 平均延迟；无样本返回 0。
    double Avg() const;

    /// @brief 吞吐（req/s）；耗时按毫秒计。
    double Throughput() const;

    /// @brief 分位数（p ∈ [0,1]）。
    double P(double p) const;

    /// @brief 生成 `bins` 个固定宽度桶；最后一桶是溢出桶。
    std::vector<int> Histogram(int bins, double bin_ms) const;

    /// @brief 单行摘要（日志/调试用）。
    std::string Summary() const;
};

// ---------------------------------------------------------------------------
// 请求日志（网络请求表）
// ---------------------------------------------------------------------------

/// @brief 一条网络请求日志（UI 表格一行）。
struct RequestLog {
    std::string at;        ///< 时间戳。
    std::string phase;     ///< 所属阶段（http1/keepalive/h2/pub）。
    int status{0};         ///< HTTP 状态码；0 表示传输错误。
    double ms{0.0};        ///< 耗时。
    int attempts{1};       ///< 实际尝试次数（重试后 >1）。
    bool ok{false};        ///< 是否成功。
    std::string error;     ///< 错误文本。
};

/// @brief 把一条日志压入环；调用方必须持有 `AppState::mu`。
void PushLogLocked(std::deque<RequestLog>& logs, RequestLog entry);

// ---------------------------------------------------------------------------
// 各卡片的参数与结果
// ---------------------------------------------------------------------------

/// HTTP/1.1 并发矩阵的一行结果。
struct NetCell {
    int conc{1};
    std::string mode;  ///< keepalive / close
    LatencySeries stats;
};

/// HTTP/1.1 压测参数（启动时快照）。
struct NetConfig {
    std::string url{kDefaultTarget};
    int timeout_ms{3000};
    int retry{0};
    std::size_t count{100};
    std::vector<int> concs{1, 10, 50, 100};
};

/// HTTP/2 回环对比结果。
struct H2Result {
    bool ok{false};
    bool skipped{false};
    std::string note;
    std::size_t requests{0};
    LatencySeries h1;          ///< HTTP/1.1 Parser 内存回环。
    LatencySeries h2;          ///< HTTP/2 客户端/服务端内存回环。
    std::uint64_t h1_bytes{0};  ///< HTTP/1.1 线上字节（请求+响应）。
    std::uint64_t h2_bytes{0};  ///< HTTP/2 线上字节（HEADERS+DATA 帧）。
    double hpack_ratio{0.0};    ///< 未压缩头字节 / 实际 HEADERS 帧字节。
    std::string error;

    // ---- 多路复用 / 队头阻塞子实验 ----
    // 同一个 HTTP/2 连接上开 N 条流（1 条慢流 + N-1 条快流），服务端可以先
    // 完成快流；HTTP/1.1 侧是同一条连接按到达顺序串行，慢请求在前时后续
    // 请求必须等它传完。两侧都跑真实协议栈（内存回环），指标是「快请求平均
    // 完成时刻」与总耗时；参数（流数 / body 大小）可由调用方指定，结果可复算。
    bool mux_ok{false};
    std::string mux_note;
    std::size_t mux_streams{0};   ///< 并发流数（含慢流）。
    std::size_t mux_body_kb{0};   ///< 每条快流的响应体大小（KiB）。
    std::size_t mux_slow_kb{0};   ///< 慢流响应体大小（KiB）。
    std::uint64_t mux_h2_bytes{0};    ///< HTTP/2 侧实际写出的帧字节。
    double mux_h1_total_ms{0.0};      ///< HTTP/1.1 串行总耗时。
    double mux_h2_total_ms{0.0};      ///< HTTP/2 多流总耗时。
    double mux_h1_fast_avg_ms{0.0};   ///< HTTP/1.1 快请求平均完成时刻。
    double mux_h2_fast_avg_ms{0.0};   ///< HTTP/2 快请求平均完成时刻。
    double mux_h1_slow_ms{0.0};       ///< HTTP/1.1 慢请求完成时刻。
    double mux_h2_slow_ms{0.0};       ///< HTTP/2 慢流完成时刻。
    double mux_speedup{0.0};          ///< h1_fast_avg / h2_fast_avg。
    /// 每流明细：[协议, 流号/序号, body KiB, 完成时刻 ms]。
    std::vector<std::vector<std::string>> mux_rows;
};

/// epoll 后端探针结果。
struct IoProbeResult {
    bool ok{false};
    bool skipped{false};
    std::string backend;
    std::string note;
    std::size_t rounds{0};
    std::size_t registered_peak{0};
    std::uint64_t waits{0};
    std::uint64_t ready_events{0};
    std::uint64_t timeouts{0};
    LatencySeries wake;  ///< 从写端 send 到 wait 返回就绪的延迟。
    std::string error;
};

/// SQLite 基准结果。
struct SqliteResult {
    bool ok{false};
    std::string path;
    std::size_t rows{0};
    double tx_ms{0.0};       ///< 单事务批量插入 1 万条。
    double per_row_ms{0.0};  ///< 逐条自动提交插入 1 万条。
    double speedup{0.0};     ///< per_row_ms / tx_ms。
    std::uint64_t wal_bytes{0};
    std::uint64_t db_bytes{0};
    std::int64_t page_count{0};
    std::int64_t page_size{0};
    std::int64_t total_rows{0};
    std::int64_t freelist{0};
    std::string journal_mode;
    std::string synchronous;
    std::string error;

    // 分页查询结果（由 /api/sqlite/page 填充）。
    std::vector<std::vector<std::string>> page;
    std::size_t page_offset{0};
    std::size_t page_limit{20};
    std::size_t page_total{0};
    double page_ms{0.0};
    bool page_ok{false};
    std::string page_error;

    // ---- 索引前后对比（同一查询：EXPLAIN QUERY PLAN + 真实执行）----
    bool index_ok{false};
    std::size_t index_runs{0};       ///< 每种状态执行查询的次数。
    double index_none_ms{0.0};       ///< 无索引平均查询耗时（ms）。
    double index_with_ms{0.0};       ///< 有索引平均查询耗时（ms）。
    double index_none_p50_ms{0.0};   ///< 无索引查询 P50（ms）。
    double index_with_p50_ms{0.0};   ///< 有索引查询 P50（ms）。
    double index_speedup{0.0};       ///< none_ms / with_ms。
    double index_build_ms{0.0};      ///< CREATE INDEX 耗时（ms）。
    std::string explain_none;        ///< 无索引时 EXPLAIN QUERY PLAN 的 detail。
    std::string explain_with;        ///< 有索引时 EXPLAIN QUERY PLAN 的 detail。
    std::string index_error;
};

/// KV 基准的一个阶段快照（用于展示 compaction 触发前后的段数变化）。
struct KvStage {
    std::string name;              ///< write / flush / extra-write / final-flush
    std::uint64_t sstable_count{0};
    std::uint64_t compactions{0};
    std::uint64_t memtable_flushes{0};
    std::uint64_t wal_bytes{0};
    std::uint64_t memtable_bytes{0};
    double elapsed_ms{0.0};        ///< 该阶段本身的耗时（ms）。
};

/// KV 基准结果。
struct KvResult {
    bool ok{false};
    std::string path;
    std::size_t keys{0};
    double put_ms{0.0};
    double get_ms{0.0};
    double scan_ms{0.0};
    double flush_ms{0.0};
    std::size_t written{0};
    std::size_t hits{0};
    std::size_t misses{0};
    std::size_t scanned{0};
    std::uint64_t wal_bytes{0};
    std::uint64_t sstable_count{0};
    std::uint64_t memtable_bytes{0};
    std::uint64_t memtable_flushes{0};
    std::uint64_t compactions{0};
    std::uint64_t gets{0};
    std::uint64_t put_ops{0};
    std::uint64_t bloom_negatives{0};
    std::string error;

    // ---- Compaction 观测 ----
    // 基座 KV 没有公开的 Compact()（合并由内部 MaybeCompactLocked 在写入/
    // 刷盘时自动触发），这里通过多次 GetStats() 如实记录 SSTable 段数与
    // Compaction 计数在「初始写 / Flush / 追加写 / 最终 Flush」四个阶段的变化。
    std::size_t written_extra{0};   ///< 追加写入的键数。
    double extra_put_ms{0.0};       ///< 追加写入耗时（ms）。
    std::uint64_t dir_bytes{0};     ///< KV 目录内所有文件总字节数（SST/WAL 等）。
    std::vector<KvStage> stages;    ///< 阶段快照（至少 4 条）。
};

/// 公网 TCP 探针结果（只做 connect，不发应用层数据）。
struct PublicProbe {
    bool ok{false};
    std::string host;
    std::uint16_t port{0};
    double connect_ms{0.0};
    std::string note;
    std::string error;
    std::string at;

    // ---- TLS 握手探测（connect 后发真实 ClientHello，读 ServerHello 记录头）----
    // 30001 对外是 TLS；基座 http::Client 只有明文 http:// 入口，所以这里
    // 不做 https GET，只用真实字节证明「该端口确实在讲 TLS」，不伪造结果。
    bool tls_ok{false};
    double tls_ms{0.0};            ///< 从 connect 完成到读到 ServerHello 记录头。
    std::string tls_version;       ///< 记录层版本，如 "TLS1.2/TLS1.3 (0x0303)"。
    std::string tls_error;         ///< 失败原因（未发送/超时/非 TLS 响应）。
};

/// 一键全跑的一步记录。
struct StepLog {
    std::string at;
    std::string step;
    bool ok{false};
    double ms{0.0};
    std::string detail;
};

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------

/**
 * @brief 所有卡片共享的进程级状态。
 * @details `mu` 保护全部字段；基准线程在写、HTTP worker 在读。基准线程
 *          **不要**在持锁时做 IO——先算完，再一次性提交结果。
 */
struct AppState {
    std::mutex mu;

    // 全局调度
    std::string stage{"idle"};    ///< idle / net / h2 / io / sqlite / kv / done
    std::string last_error;       ///< 最近一次启动失败原因。
    std::int64_t started_at{0};   ///< 最近一次基准开始的 Unix 毫秒。
    std::uint64_t run_generation{0};  ///< 每次启动 +1，供 UI 判断新一轮。
    std::vector<StepLog> steps;   ///< 一键全跑的步骤时间线（最多 40 条）。

    // 六个卡片
    NetConfig net_config;
    std::vector<NetCell> net_cells;  ///< 并发矩阵（最多 8 行）。
    NetCell net_current;             ///< 正在跑的那一格（仅 conc/mode 有意义）。
    int net_active_index{-1};        ///< 正在跑的 cell 下标；-1 表示无。
    std::size_t net_cells_done{0};
    std::size_t net_cells_total{0};
    bool net_running{false};
    bool net_ran{false};

    H2Result h2;
    IoProbeResult io;
    SqliteResult sqlite;
    KvResult kv;
    PublicProbe pub;

    // 请求日志
    std::deque<RequestLog> logs;
};

/// @brief 返回进程唯一的全局状态。
AppState& State();

/// @brief 全局忙碌标记：任意时刻只允许一个基准线程。
extern std::atomic<bool> g_busy;

/// @brief 尝试独占基准执行权；已被占用返回 false。
bool TryBeginBench(const std::string& stage);

/// @brief 结束基准执行权并写最终 stage。
void EndBench(const std::string& stage, const std::string& error = {});

/// @brief 追加一条步骤记录（内部加锁）。
void AddStep(const std::string& step, bool ok, double ms, const std::string& detail);

/// @brief 读取文件字节数；不存在返回 0。
std::uint64_t FileSize(const std::string& path);

/// @brief 创建目录（含父目录）；已存在返回 true。
bool EnsureDir(const std::string& path);

}  // namespace demo06
