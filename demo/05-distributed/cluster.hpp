#pragma once

/**
 * @file cluster.hpp
 * @brief demo05 的「同进程多逻辑节点」分布式集群：选主、租约、锁、一致性、
 *        故障注入的统一编排层。
 *
 * ## 这个 demo 证明什么
 *
 * `src/distributed/` 里的原语不是纸面 API：本文件在**一个进程内**拉起
 * N 个逻辑节点，每个节点拥有：
 *
 * - 一条独立的 TCP 连接（`CoordinatorClient` → 进程内 `CoordinatorServer`，
 *   监听 127.0.0.1 的内核分配端口），因此「节点掉线」是真实的 socket 断开，
 *   不是把某个 bool 改一下；
 * - 一条独立的 `std::thread` 工作线程，按 50ms tick 续租、选主、抢锁；
 * - 一条独立的 `MetadataStore`（内存 + 可选 WAL）保存一致性演示的 KV 状态；
 * - 一条独立的本地 `Coordinator` 账本（`start_sweeper=false`），用于接收
 *   leader 导出的水位快照（`ExportSnapshot` / `InstallSnapshot`）。
 *
 * 所有选主、租约、锁的**权威状态**都在共享的 `Coordinator` 里；节点只持有
 * 租约句柄与本地缓存。因此：
 *
 * | 演示 | 真实调用的 src/distributed API |
 * |---|---|
 * | 集群拓扑 | `CoordinatorServer` / `CoordinatorClient::Stats` |
 * | 选主 | `LeaderElection::Join` / `Candidate::Renew` / `QueryElection` |
 * | 租约表 | `ServiceRegistry::Register` / `Registration::Renew` / `LookupService` |
 * | 分布式锁 | `DistributedLock::Acquire` / `LockHandle::Renew` / `fencing_token` |
 * | 一致性 | `MetadataStore::Put/Get/List` + `ExportSnapshot`/`InstallSnapshot` |
 * | 故障注入 | 关闭 socket / 停续约 / 销毁句柄 → 协调者按 TTL 判定过期 |
 *
 * ## 为什么不是「自己写 Raft」
 *
 * 题目要求复用项目自己的能力，因此本 demo **不实现共识协议**。选主的唯一
 * 来源是 `src/distributed/election.cpp` 的「候选者租约编号最小者为主」；
 * 一致性演示是**主从复制 + 租约选主 + epoch fencing**，UI 与 README 都明确
 * 标注它是「异步复制，不是线性一致」——不把演示说成它没有的保证。
 *
 * ## 线程模型
 *
 * ```
 * HTTP fiber（30305） ──> Cluster::Snapshot()/Action()  [m_action_mutex]
 *                                │
 *                                ├─ Coordinator（权威租约表，自带 sweep 线程）
 *                                ├─ Node[i] 工作线程（TCP client / 选主 / 锁）
 *                                └─ Monitor 线程（100ms，检测 leader 变化）
 * 场景线程（一键跑全部） ──> 调用同一组公开 Action（逐步骤）
 * ```
 *
 * 锁顺序固定为 **action → life**：所有写动作先拿 `m_action_mutex`，再拿
 * `m_life_mutex` 的共享/独占锁；`Snapshot()` 只拿 life 共享锁。反序会与
 * `Stop()`（action 独占 + life 独占）死锁。
 *
 * ## 失败语义
 *
 * 「节点崩溃」不会析构它的租约句柄：句柄被移动到 `Retired` 槽位，句柄的
 * 后台续约被停止，协调者只能等 TTL 到期后剔除——这正是要演示的「过期」
 * 路径。若崩溃时立刻析构，`Candidate::~Candidate()` 会主动 `Leave()`，
 * 租约立即释放，就看不到选主等待 TTL 的真实耗时了。
 *
 * @author go2cpp contributors
 * @date 2026-12-04
 * @copyright MIT License
 */

#include "go2cpp/distributed/coordinator.hpp"
#include "go2cpp/distributed/election.hpp"
#include "go2cpp/distributed/lock.hpp"
#include "go2cpp/distributed/metadata_store.hpp"
#include "go2cpp/distributed/registry.hpp"
#include "go2cpp/distributed/transport.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace demo05 {

// ---------------------------------------------------------------------------
// 类型别名与常量
// ---------------------------------------------------------------------------

using go2cpp::distributed::Candidate;
using go2cpp::distributed::CandidateOptions;
using go2cpp::distributed::Coordinator;
using go2cpp::distributed::CoordinatorClient;
using go2cpp::distributed::CoordinatorClientOptions;
using go2cpp::distributed::CoordinatorOptions;
using go2cpp::distributed::CoordinatorServer;
using go2cpp::distributed::CoordinatorServerOptions;
using go2cpp::distributed::CoordinatorStats;
using go2cpp::distributed::DistributedLock;
using go2cpp::distributed::Duration;
using go2cpp::distributed::ElectionState;
using go2cpp::distributed::LeaseId;
using go2cpp::distributed::LeaseKind;
using go2cpp::distributed::LeaseView;
using go2cpp::distributed::LockHandle;
using go2cpp::distributed::LockInfo;
using go2cpp::distributed::LockOptions;
using go2cpp::distributed::MetadataEntry;
using go2cpp::distributed::MetadataStore;
using go2cpp::distributed::MetadataStoreOptions;
using go2cpp::distributed::Outcome;
using go2cpp::distributed::Registration;
using go2cpp::distributed::ServiceInstance;
using go2cpp::distributed::ServiceRegistry;
using go2cpp::distributed::ServiceRegistryOptions;
using go2cpp::distributed::Status;

using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

/// 业务 HTTP / Web UI 端口（唯一对外端口；内部协调者用内核分配端口）。
inline constexpr std::uint16_t kHttpPort = 30305;
/// 默认逻辑节点数（题目要求 3 个或 5 个；默认 5，可用 --nodes 3 覆盖）。
inline constexpr int kDefaultNodeCount = 5;
/// 选主名。三个原语共享同一个协调者，但用不同的名字隔离。
inline constexpr char kElectionName[] = "demo05-primary";
/// 分布式锁 key。
inline constexpr char kLockKey[] = "demo05:critical-section";
/// 服务发现名（租约表里的服务租约）。
inline constexpr char kServiceName[] = "demo05-node";
/// 一致性演示的默认 key。
inline constexpr char kConsistencyKey[] = "demo05:checkpoint";

/// 候选者租约 TTL：太短会在 UI 刷新时抖动，太长则故障切换要等很久。
inline constexpr Ms kNodeTtl{1600};
/// 服务租约 TTL。
inline constexpr Ms kLeaseTtl{1800};
/// 锁租约 TTL。
inline constexpr Ms kLockTtl{1200};
/// 续约间隔（约 TTL/5，留出三次重试机会）。
inline constexpr Ms kRenewEvery{300};
/// 节点线程 tick。
inline constexpr Ms kTick{50};
/// 一次锁授予后的持有时间（让其他节点真实排队）。
inline constexpr Ms kLockHold{320};

/// 系统时钟毫秒（事件日志的墙钟时间，前端直接显示）。
std::int64_t NowEpochMs();

/// 单调时钟毫秒（耗时计算）。
std::int64_t NowSteadyMs();

/// 节点阶段。字符串化由 `NodePhaseName()` 提供，JSON 里用稳定的英文枚举名。
enum class NodePhase : std::uint8_t {
    kStarting = 0,   ///< 线程已启动，正在建连/加入选举。
    kRunning = 1,    ///< 正常续约，参与选主与锁竞争。
    kPartitioned = 2,///< 主动断网：socket 关闭、停止续约，等待 TTL 过期。
    kCrashed = 3,    ///< 模拟进程崩溃：线程退出，句柄保留不释放。
    kStopped = 4,    ///< 已正常停止。
};

/// @brief 返回节点阶段的稳定英文名（JSON/日志用，不随 UI 语言变化）。
const char* NodePhaseName(NodePhase phase) noexcept;

/// 节点静态描述。
struct NodeSpec {
    std::string id;        ///< 节点 id（如 node-a）。
    std::string label;     ///< UI 显示名（如 A）。
    std::string endpoint;  ///< 服务发现里公布的逻辑地址（不监听，仅透传）。
};

/// 节点实时视图（Snapshot 拷贝，不在锁外暴露内部指针）。
struct NodeView {
    std::string id;
    std::string label;
    std::string endpoint;
    NodePhase phase{NodePhase::kStarting};
    std::string role{"starting"};   ///< leader / follower / candidate / down / partitioned。
    bool connected{false};          ///< TCP 连接是否建立。
    bool is_leader{false};          ///< 节点本地缓存是否认为自己为主。
    std::string leader_id;          ///< 节点缓存中的 leader。
    std::uint64_t epoch{0};         ///< 节点缓存中的任期。
    LeaseId lease{0};               ///< 选举候选租约。
    LeaseId registration_lease{0};  ///< 服务租约。
    LeaseId lock_lease{0};          ///< 当前锁租约（未持有为 0）。
    std::uint64_t lock_fencing{0};  ///< 当前锁的 fencing token。
    std::uint64_t renews{0};        ///< 选举续约次数。
    std::uint64_t lock_wins{0};     ///< 历史获得锁次数。
    std::uint64_t lock_waits{0};    ///< 历史抢锁失败次数。
    std::uint64_t restarts{0};      ///< 被重启次数。
    std::int64_t lease_remaining_ms{0};   ///< 选举租约剩余。
    std::int64_t registration_remaining_ms{0};
    std::int64_t lock_remaining_ms{0};
    std::uint64_t store_revision{0};///< 本地 KV 的当前 revision。
    std::uint64_t snapshot_installs{0};   ///< 安装过多少次 leader 水位快照。
    std::string lock_state{"idle"}; ///< idle / waiting / holding。
    std::int64_t lock_wait_ms{0};   ///< 最近一次抢锁等待时长。
    std::string last_error;         ///< 最近一次错误（空 = 无错误）。
};

/// 租约表的一行。三类租约（服务 / 锁 / 选举）统一展示。
struct LeaseRow {
    std::string kind;      ///< service / lock / election。
    std::string name;      ///< 服务名 / 锁 key / 选举名。
    std::string instance;  ///< 服务实例 id；锁为空；选举为候选节点 id。
    std::string owner;     ///< 持有者节点 id。
    std::string endpoint;  ///< 服务地址；其它为空。
    LeaseId lease{0};
    std::int64_t ttl_ms{0};
    std::int64_t remaining_ms{0};
    std::uint64_t fencing{0};
    bool leader{false};    ///< 选举行：该候选者是否当前 leader。
    std::uint64_t epoch{0};///< 选举行：当前任期。
};

/// 锁表的一行。
struct LockRow {
    std::string key;
    std::string owner;
    LeaseId lease{0};
    std::uint64_t fencing{0};
    std::int64_t ttl_ms{0};
    std::int64_t remaining_ms{0};
    bool held{false};
};

/// 一次锁授予记录（证明 fencing 单调 + 排队顺序）。
struct AcquireRecord {
    std::uint64_t seq{0};
    std::string node;
    std::uint64_t fencing{0};
    std::int64_t waited_ms{0};
    std::int64_t at_ms{0};
};

/// 一条一致性读写记录。
struct ConsistencyRecord {
    std::uint64_t seq{0};
    std::string op;              ///< write / read / sync。
    std::string key;
    std::string value;
    std::string leader;          ///< 执行写的 leader 节点。
    std::string node;            ///< 读操作的目标节点；写为空。
    std::uint64_t revision{0};   ///< leader 本地 revision。
    std::uint64_t epoch{0};      ///< 写时的 leader 任期。
    std::vector<std::string> acked;  ///< 已确认复制的 follower。
    bool read_back{false};       ///< 写后从 follower 读回是否一致（读己之写）。
    std::string read_from;       ///< 读回的 follower。
    std::string detail;          ///< 失败原因 / 附加说明。
    std::int64_t elapsed_ms{0};
    std::int64_t at_ms{0};
};

/// 事件日志的一行。
struct EventRow {
    std::uint64_t seq{0};
    std::int64_t at_ms{0};
    std::string level;     ///< info / warn / error / ok。
    std::string category;  ///< cluster / election / lease / lock / consistency / fault / scenario。
    std::string message;
};

/// 场景中的一个步骤。
struct ScenarioStep {
    std::string id;
    std::string title;
    std::string status;   ///< pending / running / ok / failed / skipped。
    std::string detail;
    std::int64_t started_ms{0};
    std::int64_t finished_ms{0};
};

/// 一键场景的进度。
struct ScenarioState {
    bool running{false};
    std::string phase{"idle"};
    int step_index{0};
    int step_total{0};
    std::string detail{"等待点击「一键跑全部场景」"};
    std::int64_t started_ms{0};
    std::int64_t finished_ms{0};
    std::vector<ScenarioStep> steps;
};

/// 协调者计数器（`Coordinator::Stats()` 的拷贝 + 演示侧补充）。
struct CoordinatorView {
    std::size_t active_leases{0};
    std::size_t services{0};
    std::size_t instances{0};
    std::size_t locks{0};
    std::size_t held_locks{0};
    std::size_t elections{0};
    std::size_t candidates{0};
    std::uint64_t expired_total{0};
    std::uint64_t sweeps{0};
};

/// 一次集群快照。HTTP 层把它序列化成 JSON，不做二次计算。
struct ClusterSnapshot {
    std::int64_t now_ms{0};
    std::int64_t uptime_ms{0};
    std::uint16_t http_port{kHttpPort};
    std::uint16_t coordinator_port{0};
    std::uint64_t server_requests{0};
    std::size_t server_connections{0};

    std::vector<NodeView> nodes;
    std::string leader;
    std::uint64_t epoch{0};

    std::vector<LeaseRow> leases;
    std::vector<LockRow> locks;
    std::vector<AcquireRecord> acquires;
    std::vector<ConsistencyRecord> consistency;
    std::vector<EventRow> events;
    ScenarioState scenario;
    CoordinatorView coordinator;

    std::uint64_t scenario_runs{0};
    std::uint64_t failover_total{0};
    std::uint64_t partition_total{0};
    std::uint64_t lease_expiry_total{0};
    std::int64_t last_failover_ms{0};
    std::int64_t last_partition_recovery_ms{0};
    std::int64_t last_lease_expiry_ms{0};
    std::int64_t last_read_your_write_ms{0};
    std::uint64_t lock_grants{0};
    std::uint64_t lock_target{0};
    std::uint64_t lock_conflicts{0};
    std::uint64_t snapshot_installs{0};
    std::uint64_t snapshot_bytes{0};
};

/// 集群配置。
struct ClusterOptions {
    int node_count{kDefaultNodeCount};   ///< 3 或 5，范围 [3, 5]。
    bool verbose{false};                 ///< 为 true 时把每个动作打到 stderr。
};

/**
 * @brief 进程内多节点集群编排器。
 *
 * 生命周期：`Start()` → 任意 `Snapshot()` / 动作 → `Stop()`；重复 `Start()`
 * 幂等。析构自动 `Stop()`。所有公开方法线程安全（HTTP fiber 与场景线程会
 * 并发调用）。
 */
class Cluster final {
public:
    explicit Cluster(ClusterOptions options = {});
    ~Cluster();

    Cluster(const Cluster &) = delete;
    Cluster &operator=(const Cluster &) = delete;
    Cluster(Cluster &&) = delete;
    Cluster &operator=(Cluster &&) = delete;

    /**
     * @brief 启动协调者服务端与 N 个逻辑节点。
     * @param error 失败原因（非空）。
     * @return 成功 true；端口/线程/协调者初始化失败 false。
     */
    bool Start(std::string *error);

    /// @brief 停止所有节点、monitor、场景线程、协调者（幂等）。
    void Stop();

    /// @brief 当前是否已启动。
    bool started() const;

    /// @brief 构造完整快照（含租约表、锁表、事件、场景进度）。
    ClusterSnapshot Snapshot() const;

    // ---- 故障注入 / 场景动作（全部返回 false 时写 *err） ----
    /// @brief 随机/指定 kill 当前 leader（默认按 `--kill-target` 或 leader）。
    bool KillLeader(std::string *killed, std::string *error);
    /// @brief 重启一个 crashed/partitioned 节点（重建 socket、重新加入选举）。
    bool RestartNode(std::string_view id, std::string *error);
    /// @brief 开启/关闭某节点的网络分区（关闭 socket + 停止续约）。
    bool SetPartition(std::string_view id, bool on, std::string *error);
    /// @brief 暂停/恢复某节点的服务租约续约（演示租约过期释放）。
    bool SetRenewPaused(std::string_view id, bool paused, std::string *error);
    /// @brief 设定锁竞争轮数（异步，UI 轮询结果）。
    bool RunLockRounds(int rounds, std::string *error);
    /// @brief 向当前 leader 写一个 key，并同步复制到所有存活 follower。
    bool WriteValue(std::string_view key, std::string_view value, std::string *error);
    /// @brief 从指定节点读 key（读己之写 / 新 leader 读旧值）。
    bool ReadValue(std::string_view node, std::string_view key, std::string *error);
    /// @brief 从 leader 全量同步 KV 到所有节点，并传播协调者水位快照。
    bool SyncConsistency(std::string *error);

    /// @brief 启动一键场景（已在跑时返回 false）。
    bool StartScenario(std::string *error);

    /// @brief 停止并重置（清空事件/记录，重新拉起集群）。
    void Reset();

    /// @brief 异步重置：立即返回，后台线程完成「停旧 + 清账 + 起新」。
    /// @details HTTP 的 reset 动作不能在请求 fiber 内持 m_life_mutex 写锁执行：
    ///          StopLocked 关闭 socket / join 线程时会阻塞让出，同一 OS 线程上
    ///          的快照 fiber 再取 shared_lock 会触发 EDEADLK（H84 实测 500）。
    /// @return false 表示已有一轮重置在跑（error 写原因）。
    bool ResetAsync(std::string *error);

    /// @brief 协调者内部端口（内核分配，仅 127.0.0.1）。
    std::uint16_t coordinator_port() const;

    /// @brief 返回副本数（3 或 5）。
    int node_count() const { return m_options.node_count; }

private:
    struct Node;
    struct Retired;

    // ---- 内部生命周期（调用方必须已持有 m_action_mutex） ----
    bool StartLocked(std::string *error);
    void StopLocked();
    void ResetLocked();

    // ---- 线程主体 ----
    void NodeLoop(Node *node);
    void MonitorLoop();
    void ScenarioLoop();

    // ---- 内部工具 ----
    Node *FindNode(std::string_view id);
    const Node *FindNode(std::string_view id) const;
    std::string CurrentLeader(std::uint64_t *epoch) const;
    void AddEvent(const char *level, const char *category, std::string message);
    void SetNodePhase(Node *node, NodePhase phase, std::string role);
    void SetNodeError(Node *node, std::string error);
    void SetNodeRole(Node *node, std::string role, std::string leader,
                     std::uint64_t epoch, bool is_leader);
    void RefreshNodeLeaseView(Node *node);
    void TryNodeLock(Node *node);
    void ReleaseNodeLock(Node *node);
    void RejoinElection(Node *node, const char *reason);
    void ReRegisterService(Node *node, const char *reason);
    void AppendConsistency(ConsistencyRecord record);
    void ObserveFailover();
    void ObserveLeaseProbe();
    void ObservePartitionProbe();
    void RecomputeLeaderView();
    bool WaitForLeaderChange(std::string_view old_leader, std::uint64_t old_epoch,
                             int timeout_ms, std::string *new_leader, std::string *error);
    bool WaitForNodeInElection(std::string_view id, bool present, int timeout_ms);
    bool WaitForServiceVisible(std::string_view id, bool visible, int timeout_ms);
    bool WaitForLockGrants(std::uint64_t target, int timeout_ms);
    void SleepInterruptible(int ms) const;

    // ---- 场景步骤 ----
    void ScenarioStepBegin(int index, std::string detail);
    void ScenarioStepEnd(int index, bool ok, std::string detail);
    void ScenarioFinish(bool ok, std::string detail);

    ClusterOptions m_options;

    /// 生命周期串行化：Stop / Reset 可能同时从 HTTP 动作线程进来；Reset 内部
    /// 需要「停旧 + 起新」原子完成，不能被另一个 Stop 插入。
    mutable std::mutex m_lifecycle_mutex;
    /// 动作串行化：保证「KillLeader 与 Restart 同时来」不会把节点状态机
    /// 撕成两半。所有公开动作先拿它。
    mutable std::mutex m_action_mutex;
    /// 生命周期锁：Snapshot 与 Stop/Start 的竞态保护（shared/exclusive）。
    mutable std::shared_mutex m_life_mutex;
    /// 事件/记录/场景等纯数据锁（不与 life 嵌套）。
    mutable std::mutex m_data_mutex;

    std::unique_ptr<Coordinator> m_coordinator;
    std::unique_ptr<CoordinatorServer> m_server;
    std::vector<std::unique_ptr<Node>> m_nodes;
    std::vector<std::unique_ptr<Retired>> m_retired;
    std::thread m_monitor;
    std::thread m_scenario_thread;
    /// 后台重置线程（ResetAsync 创建；Stop/析构会 join）。
    std::thread m_reset_thread;
    std::atomic<bool> m_resetting{false};
    std::atomic<bool> m_monitor_stop{false};
    std::atomic<bool> m_scenario_running{false};
    std::atomic<bool> m_scenario_cancel{false};
    std::atomic<bool> m_started{false};

    std::int64_t m_started_ms{0};

    // 监控线程维护的权威视图（Snapshot 读取时再向 coordinator 复查一次）。
    std::string m_leader;
    std::uint64_t m_epoch{0};

    struct FailoverProbe {
        bool pending{false};
        std::string old_leader;
        std::uint64_t old_epoch{0};
        std::int64_t started_ms{0};
    };
    FailoverProbe m_failover;

    struct LeaseProbe {
        bool pending{false};
        std::string node;
        std::int64_t paused_ms{0};
        bool expired{false};
        std::int64_t expired_ms{0};
    };
    LeaseProbe m_lease_probe;

    struct PartitionProbe {
        bool pending{false};
        std::string node;
        std::int64_t started_ms{0};
        bool expired{false};
        std::int64_t expired_ms{0};
    };
    PartitionProbe m_partition_probe;

    std::deque<EventRow> m_events;
    std::deque<AcquireRecord> m_acquires;
    std::deque<ConsistencyRecord> m_consistency;
    ScenarioState m_scenario;
    std::uint64_t m_event_seq{0};
    std::uint64_t m_consistency_seq{0};
    std::uint64_t m_acquire_seq{0};

    std::atomic<std::uint64_t> m_scenario_runs{0};
    std::atomic<std::uint64_t> m_failover_total{0};
    std::atomic<std::uint64_t> m_partition_total{0};
    std::atomic<std::uint64_t> m_lease_expiry_total{0};
    std::atomic<std::int64_t> m_last_failover_ms{0};
    std::atomic<std::int64_t> m_last_partition_recovery_ms{0};
    std::atomic<std::int64_t> m_last_lease_expiry_ms{0};
    std::atomic<std::int64_t> m_last_read_your_write_ms{0};

    // 锁竞争：节点线程按 target 轮数参与，主控只改原子量。
    std::atomic<std::uint64_t> m_lock_grants{0};
    std::atomic<std::uint64_t> m_lock_target{0};
    std::atomic<std::int64_t> m_lock_deadline_ms{0};
    std::atomic<std::uint64_t> m_lock_conflicts{0};

    // 快照传播统计。
    std::atomic<std::uint64_t> m_snapshot_installs{0};
    std::atomic<std::uint64_t> m_snapshot_bytes{0};
};

} // namespace demo05
