/**
 * @file cluster.cpp
 * @brief demo05 集群编排实现：多节点线程、选主、租约、锁、一致性、故障注入。
 *
 * ## 代码结构
 *
 * 1. 常量与工具（时间、状态名）；
 * 2. `Cluster::Node` / `Cluster::Retired` 的内部定义；
 * 3. 生命周期：`Start` / `Stop` / `Reset`；
 * 4. 节点线程 `NodeLoop`（建连、加入选举、续约、抢锁）；
 * 5. 监控线程 `MonitorLoop`（leader 变化、租约过期、分区恢复）；
 * 6. 快照 `Snapshot`（租约表 / 锁表 / 事件）；
 * 7. 动作：Kill / Restart / Partition / RenewPause / Lock / 一致性；
 * 8. 一键场景 `ScenarioLoop`。
 *
 * ## 与 src/distributed 的边界
 *
 * 本文件不实现任何共识算法：
 * - 谁是 leader 完全由 `Coordinator::QueryElection` / `Candidate` 决定；
 * - 租约过期完全由协调者的 TTL 判定；
 * - 锁的互斥与 fencing 完全由 `DistributedLock` / `AcquireLock` 保证；
 * - KV 的 revision 由 `MetadataStore` 分配。
 *
 * demo 自己只做三件事：**编排节点线程**、**观察与展示**、**注入故障**
 * （关 socket / 停续约 / 保留已崩溃句柄不释放）。
 */

#include "cluster.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <utility>

namespace demo05 {

namespace {

/// 事件日志上限：UI 只展示最近 80 条，保留 600 条便于事后排查。
constexpr std::size_t kMaxEvents = 600;
/// 一致性记录上限。
constexpr std::size_t kMaxConsistency = 80;
/// 锁授予记录上限。
constexpr std::size_t kMaxAcquires = 60;
/// 节点数允许范围。
constexpr int kMinNodes = 3;
constexpr int kMaxNodes = 5;

/// @brief 把毫秒数限制在 [0, 正无穷)，避免 steady_clock 未初始化时的负数。
std::int64_t NonNegative(std::int64_t value) { return value > 0 ? value : 0; }

/// @brief 一个节点 id 的显示字母：node-a → A，node-b → B。
std::string NodeLabel(const std::string &id) {
    if (id.size() >= 2) {
        return std::string(1, static_cast<char>(std::toupper(
                                  static_cast<unsigned char>(id.back()))));
    }
    return id;
}

} // namespace

// ---------------------------------------------------------------------------
// 时间与状态名
// ---------------------------------------------------------------------------

std::int64_t NowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t NowSteadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               Clock::now().time_since_epoch())
        .count();
}

const char *NodePhaseName(NodePhase phase) noexcept {
    switch (phase) {
        case NodePhase::kStarting: return "starting";
        case NodePhase::kRunning: return "running";
        case NodePhase::kPartitioned: return "partitioned";
        case NodePhase::kCrashed: return "crashed";
        case NodePhase::kStopped: return "stopped";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// 内部结构
// ---------------------------------------------------------------------------

/**
 * @brief 一个逻辑节点的全部可变状态。
 *
 * 线程归属：
 * - `client` / `election` / `registry` / `lock` / `lock_handle` 只由节点线程
 *   创建与使用；节点线程退出后由 `RestartLocked` 或 `StopLocked` 清理。
 * - `store` / `ledger` 由主控（HTTP 动作）使用；`MetadataStore` 自身线程安全。
 * - 视图字段（`role` / `last_error`）由 `view_mutex` 保护，Snapshot 只读拷贝。
 */
struct Cluster::Node {
    NodeSpec spec;
    std::thread thread;

    /// 控制位：Stop 与 Kill/Partition 是不同语义，必须分开。
    std::atomic<bool> stop{false};
    std::atomic<bool> crashed{false};
    std::atomic<bool> partitioned{false};
    std::atomic<bool> renew_paused{false};

    /// 观测位（Snapshot 读）。
    std::atomic<bool> connected{false};
    std::atomic<bool> is_leader{false};
    std::atomic<std::uint64_t> epoch{0};
    std::atomic<std::uint64_t> renews{0};
    std::atomic<std::uint64_t> restarts{0};
    std::atomic<std::uint64_t> lock_wins{0};
    std::atomic<std::uint64_t> lock_waits{0};
    std::atomic<std::uint64_t> snapshot_installs{0};
    std::atomic<LeaseId> lease{0};
    std::atomic<LeaseId> registration_lease{0};
    std::atomic<LeaseId> lock_lease{0};
    std::atomic<std::uint64_t> lock_fencing{0};
    std::atomic<std::int64_t> lease_remaining_ms{0};
    std::atomic<std::int64_t> registration_remaining_ms{0};
    std::atomic<std::int64_t> lock_remaining_ms{0};
    std::atomic<std::int64_t> lock_wait_start_ms{0};
    std::atomic<std::int64_t> lock_wait_ms{0};
    /// 0 idle / 1 waiting / 2 holding。
    std::atomic<int> lock_state{0};
    std::atomic<std::uint64_t> applied_leader_rev{0};

    mutable std::mutex view_mutex;
    NodePhase phase{NodePhase::kStarting};
    std::string role{"starting"};
    std::string leader_id;
    std::string last_error;

    // ---- 仅节点线程访问 ----
    std::unique_ptr<CoordinatorClient> client;
    std::unique_ptr<Candidate> candidate;
    std::unique_ptr<Registration> registration;
    std::unique_ptr<DistributedLock> lock;
    std::unique_ptr<LockHandle> lock_handle;
    std::unique_ptr<go2cpp::distributed::LeaderElection> election;
    std::unique_ptr<ServiceRegistry> registry;
    std::int64_t lock_hold_until_ms{0};

    // ---- 主控访问（线程安全对象） ----
    std::unique_ptr<MetadataStore> store;
    std::unique_ptr<Coordinator> ledger;
};

/// @brief 已崩溃节点留下的租约句柄坟墓。
///
/// 关键：**不析构** Candidate/Registration/LockHandle。它们的析构函数会主动
/// `Leave()` / `Stop()` / `Release()`，导致租约立刻释放；保留在坟墓里、不续约，
/// 协调者才会等 TTL 到期后剔除——这正是要演示的「过期」路径。
struct Cluster::Retired {
    std::unique_ptr<CoordinatorClient> client;
    std::unique_ptr<Candidate> candidate;
    std::unique_ptr<Registration> registration;
    std::unique_ptr<LockHandle> lock;
};

// ---------------------------------------------------------------------------
// 构造 / 析构
// ---------------------------------------------------------------------------

Cluster::Cluster(ClusterOptions options) : m_options(options) {
    if (m_options.node_count < kMinNodes) {
        m_options.node_count = kMinNodes;
    }
    if (m_options.node_count > kMaxNodes) {
        m_options.node_count = kMaxNodes;
    }
    m_scenario.step_total = 0;
}

Cluster::~Cluster() { Stop(); }

// ---------------------------------------------------------------------------
// 生命周期
// ---------------------------------------------------------------------------

bool Cluster::Start(std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    std::unique_lock<std::shared_mutex> life(m_life_mutex);
    return StartLocked(error);
}

void Cluster::Stop() {
    // 先等后台重置线程收尾：它内部要拿 m_lifecycle_mutex，反过来 join 会死锁。
    if (m_reset_thread.joinable()) {
        m_reset_thread.join();
    }
    // 生命周期串行化：Reset 与 Stop 可能同时从 HTTP 动作线程进来。
    std::lock_guard<std::mutex> lifecycle(m_lifecycle_mutex);
    // 场景线程可能正在某个公开动作里等 m_action_mutex；因此先取消并 join，
    // 再拿 action/life。反过来会死锁（见 cluster.hpp 的锁顺序说明）。
    m_scenario_cancel.store(true, std::memory_order_release);
    if (m_scenario_thread.joinable()) {
        m_scenario_thread.join();
    }
    std::lock_guard<std::mutex> action(m_action_mutex);
    std::unique_lock<std::shared_mutex> life(m_life_mutex);
    StopLocked();
}

bool Cluster::started() const {
    std::shared_lock<std::shared_mutex> life(m_life_mutex);
    return m_started.load(std::memory_order_acquire);
}

bool Cluster::StartLocked(std::string *error) {
    if (m_started.load(std::memory_order_acquire)) {
        return true;
    }

    const std::int64_t start_profile = NowSteadyMs();
    const auto mark = [this, start_profile](const char *stage) {
        if (!m_options.verbose) {
            return;
        }
        std::fprintf(stderr, "[demo05][start] %s +%lldms\n", stage,
                     static_cast<long long>(NowSteadyMs() - start_profile));
    };
    mark("begin");

    // step1: 权威协调者。sweep 10ms 一轮，不做快照持久化（demo 不落水位文件，
    // 避免多个 demo 实例互相覆盖）；租约判定完全在内存里。
    CoordinatorOptions coordinator_options;
    coordinator_options.sweep_interval = Ms(10);
    coordinator_options.start_sweeper = true;
    coordinator_options.snapshot_path.clear();
    m_coordinator = std::make_unique<Coordinator>(coordinator_options);
    if (!m_coordinator->healthy()) {
        if (error != nullptr) {
            *error = "coordinator snapshot load failed: " + m_coordinator->load_error();
        }
        m_coordinator.reset();
        return false;
    }
    mark("step1-coordinator");

    // step2: TCP 服务端。port=0 让内核分配：对外只暴露 30305，内部协调端口
    // 不占用固定端口，README 里会展示实际值。
    CoordinatorServerOptions server_options;
    server_options.host = "127.0.0.1";
    server_options.port = 0;
    server_options.backlog = 64;
    server_options.accept_poll = Ms(50);
    server_options.io_timeout = Ms(1500);
    m_server = std::make_unique<CoordinatorServer>(*m_coordinator, server_options);
    const Outcome started = m_server->Start();
    if (!started.ok()) {
        if (error != nullptr) {
            *error = "CoordinatorServer::Start failed: " + started.message;
        }
        m_server.reset();
        m_coordinator.reset();
        return false;
    }
    mark("step2-server");

    // step3: 节点 + 每节点本地状态机。
    m_nodes.clear();
    m_retired.clear();
    auto add_event = [this](const char *level, const char *category,
                            std::string message) {
        AddEvent(level, category, std::move(message));
    };

    for (int i = 0; i < m_options.node_count; ++i) {
        char id_buf[16];
        std::snprintf(id_buf, sizeof(id_buf), "node-%c", static_cast<char>('a' + i));
        auto node = std::make_unique<Node>();
        node->spec.id = id_buf;
        node->spec.label = NodeLabel(node->spec.id);
        node->spec.endpoint = "10.0.0." + std::to_string(i + 1) + ":9000";
        node->phase = NodePhase::kStarting;

        // 一致性状态机：每个节点一份独立 KV，revision 各自单调。
        auto store = MetadataStore::OpenMemory();
        if (!store.ok()) {
            if (error != nullptr) {
                *error = "MetadataStore::OpenMemory failed: " + store.message;
            }
            StopLocked();
            return false;
        }
        node->store = std::move(store.value);

        // 本地水位账本：只用于接收 leader 的 ExportSnapshot（InstallSnapshot），
        // 不参与选主；关闭清扫线程，避免每节点多一个线程。
        CoordinatorOptions ledger_options;
        ledger_options.start_sweeper = false;
        ledger_options.sweep_interval = Ms(0);
        ledger_options.snapshot_path.clear();
        node->ledger = std::make_unique<Coordinator>(ledger_options);

        Node *raw = node.get();
        m_nodes.push_back(std::move(node));
        raw->thread = std::thread(&Cluster::NodeLoop, this, raw);
    }

    mark("step3-nodes");

    // step4: 监控线程。100ms 一次，负责 leader 变化 / 租约过期 / 分区恢复。
    m_monitor_stop.store(false, std::memory_order_release);
    m_monitor = std::thread(&Cluster::MonitorLoop, this);

    m_started.store(true, std::memory_order_release);
    m_started_ms = NowSteadyMs();
    mark("step4-monitor");

    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "集群启动：%d 个逻辑节点，协调者 127.0.0.1:%u（内核分配），"
                  "对外 HTTP 端口 %u",
                  m_options.node_count, static_cast<unsigned>(m_server->port()),
                  static_cast<unsigned>(kHttpPort));
    add_event("ok", "cluster", buf);
    return true;
}

void Cluster::StopLocked() {
    const std::int64_t profile_start = NowSteadyMs();
    const auto mark = [this, profile_start](const char *stage) {
        if (!m_options.verbose) {
            return;
        }
        std::fprintf(stderr, "[demo05][stop] %s +%lldms\n", stage,
                     static_cast<long long>(NowSteadyMs() - profile_start));
    };
    mark("begin");
    m_scenario_cancel.store(true, std::memory_order_release);
    m_monitor_stop.store(true, std::memory_order_release);

    // 先让节点线程退出，再关服务端；否则节点线程的 Leave/Release 会撞上
    // 已停止的 server（虽能快速失败，但会多打一轮错误日志）。
    for (const auto &node : m_nodes) {
        node->stop.store(true, std::memory_order_release);
    }
    mark("nodes-stop-signalled");
    for (const auto &node : m_nodes) {
        if (node->thread.joinable()) {
            node->thread.join();
        }
    }
    mark("nodes-joined");
    if (m_monitor.joinable()) {
        m_monitor.join();
    }
    mark("monitor-joined");

    // 先清坟墓：Retired 里的 Candidate/Registration/LockHandle 析构时会做
    // 一次网络 ReleaseLease。必须在 CoordinatorServer 还活着时完成，否则
    // 每次连接都会等 connect_timeout（实测 5 节点 × 3 句柄 ≈ 15s，Reset 会
    // 看起来「卡死」）。此时节点线程已 join，不会再碰这些句柄。
    m_retired.clear();
    mark("retired-cleared");

    if (m_server != nullptr) {
        m_server->Stop();
    }
    mark("server-stopped");
    m_nodes.clear();
    mark("nodes-cleared");
    m_server.reset();
    m_coordinator.reset();
    mark("resources-reset");
    m_started.store(false, std::memory_order_release);
}

void Cluster::Reset() {
    // 生命周期串行化：与 Stop 互斥，保证「停旧 + 清账 + 起新」原子完成。
    std::lock_guard<std::mutex> lifecycle(m_lifecycle_mutex);
    const std::int64_t reset_start = NowSteadyMs();

    // 场景线程可能正在某个公开动作里等 m_action_mutex；先取消并 join，
    // 再进临界区（与 Stop 的顺序一致，反序会死锁）。
    m_scenario_cancel.store(true, std::memory_order_release);
    if (m_scenario_thread.joinable()) {
        m_scenario_thread.join();
    }

    // 单次持锁完成整段重置。此前实现是「Stop() 释放 life → 再取 life」，
    // 两步之间存在窗口：并发的 Snapshot 读请求会拿到 shared_lock，Reset 的
    // unique_lock 被持续压制（H84 实测 reset 按钮卡死 60s+，verify 超时）。
    // 现在 StopLocked()/StartLocked() 都在同一把 life 独占锁下调用。
    std::lock_guard<std::mutex> action(m_action_mutex);
    std::unique_lock<std::shared_mutex> life(m_life_mutex);
    StopLocked();

    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        m_events.clear();
        m_acquires.clear();
        m_consistency.clear();
        m_event_seq = 0;
        m_consistency_seq = 0;
        m_acquire_seq = 0;
        m_scenario = ScenarioState{};
        m_failover = FailoverProbe{};
        m_lease_probe = LeaseProbe{};
        m_partition_probe = PartitionProbe{};
        m_leader.clear();
        m_epoch = 0;
        m_scenario_runs.store(0, std::memory_order_relaxed);
        m_failover_total.store(0, std::memory_order_relaxed);
        m_partition_total.store(0, std::memory_order_relaxed);
        m_lease_expiry_total.store(0, std::memory_order_relaxed);
        m_last_failover_ms.store(0, std::memory_order_relaxed);
        m_last_partition_recovery_ms.store(0, std::memory_order_relaxed);
        m_last_lease_expiry_ms.store(0, std::memory_order_relaxed);
        m_last_read_your_write_ms.store(0, std::memory_order_relaxed);
        m_lock_grants.store(0, std::memory_order_relaxed);
        m_lock_target.store(0, std::memory_order_relaxed);
        m_lock_deadline_ms.store(0, std::memory_order_relaxed);
        m_lock_conflicts.store(0, std::memory_order_relaxed);
        m_snapshot_installs.store(0, std::memory_order_relaxed);
        m_snapshot_bytes.store(0, std::memory_order_relaxed);
    }

    std::string error;
    if (!StartLocked(&error)) {
        AddEvent("error", "cluster", "重置后启动失败: " + error);
    }
    if (m_options.verbose) {
        std::fprintf(stderr, "[demo05][reset] done +%lldms\n",
                     static_cast<long long>(NowSteadyMs() - reset_start));
    }
}

bool Cluster::ResetAsync(std::string *error) {
    bool expected = false;
    if (!m_resetting.compare_exchange_strong(expected, true,
                                             std::memory_order_acq_rel)) {
        if (error != nullptr) {
            *error = "上一轮重置尚未结束";
        }
        return false;
    }
    // 上一轮线程已经结束，回收句柄后再起新线程。
    if (m_reset_thread.joinable()) {
        m_reset_thread.join();
    }
    try {
        m_reset_thread = std::thread([this] {
            Reset();
            m_resetting.store(false, std::memory_order_release);
        });
    } catch (const std::exception &exc) {
        m_resetting.store(false, std::memory_order_release);
        if (error != nullptr) {
            *error = std::string("创建重置线程失败: ") + exc.what();
        }
        return false;
    }
    return true;
}

std::uint16_t Cluster::coordinator_port() const {
    std::shared_lock<std::shared_mutex> life(m_life_mutex);
    return m_server != nullptr ? m_server->port() : 0;
}

// ---------------------------------------------------------------------------
// 节点线程
// ---------------------------------------------------------------------------

void Cluster::NodeLoop(Node *node) {
    try {
        // step1: 独立 socket。每个节点一条 TCP 连接，断开/重连是真实网络动作。
        CoordinatorClientOptions client_options;
        client_options.connect_timeout = Ms(1000);
        client_options.io_timeout = Ms(1200);
        node->client = std::make_unique<CoordinatorClient>(
            "127.0.0.1", m_server->port(), client_options);
        node->connected.store(node->client->Connect().ok(), std::memory_order_release);

        // step2: 选举与注册中心。两者都关闭 auto_renew：续约必须发生在节点
        // 线程的 tick 里，这样「分区时停止续约」才是真的停止，而不是被后台
        // 心跳偷偷续上。
        node->election =
            std::make_unique<go2cpp::distributed::LeaderElection>(*node->client);
        node->registry = std::make_unique<ServiceRegistry>(
            *node->client, ServiceRegistryOptions{kLeaseTtl, false, Ms(0)});
        node->lock = std::make_unique<DistributedLock>(*node->client);

        if (node->connected.load(std::memory_order_acquire)) {
            auto joined = node->election->Join(kElectionName, node->spec.id, kNodeTtl,
                                               CandidateOptions{false, Ms(0)});
            if (joined.ok()) {
                node->candidate =
                    std::make_unique<Candidate>(std::move(joined.value));
                node->lease.store(node->candidate->lease(), std::memory_order_release);
            } else {
                SetNodeError(node, "join election: " + joined.message);
            }
            auto reg = node->registry->Register(kServiceName, node->spec.id,
                                                node->spec.endpoint, kLeaseTtl);
            if (reg.ok()) {
                node->registration =
                    std::make_unique<Registration>(std::move(reg.value));
                node->registration_lease.store(node->registration->lease(),
                                               std::memory_order_release);
            } else {
                SetNodeError(node, "register service: " + reg.message);
            }
        }

        SetNodePhase(node, NodePhase::kRunning, "running");
        AddEvent("info", "cluster",
                 node->spec.id + " 启动：socket 独立，加入选举与服务租约");

        std::int64_t next_renew_ms = NowSteadyMs();
        std::int64_t next_view_ms = 0;

        // step3: 主循环。50ms 一个 tick，续约每 300ms 一次。
        while (!node->stop.load(std::memory_order_acquire)) {
            if (node->crashed.load(std::memory_order_acquire)) {
                break;
            }
            const std::int64_t now = NowSteadyMs();
            const bool partitioned = node->partitioned.load(std::memory_order_acquire);

            if (partitioned) {
                // 真实分区：断开 socket、停止续约。协调者只能等 TTL 到期。
                if (node->client != nullptr && node->client->connected()) {
                    node->client->Close();
                }
                node->connected.store(false, std::memory_order_release);
                SetNodePhase(node, NodePhase::kPartitioned, "partitioned");
            } else {
                if (node->client != nullptr && !node->client->connected()) {
                    const Outcome reconnected = node->client->Connect();
                    node->connected.store(reconnected.ok(), std::memory_order_release);
                    if (reconnected.ok()) {
                        AddEvent("ok", "fault", node->spec.id + " 网络恢复，socket 重连");
                    }
                }
                if (node->connected.load(std::memory_order_acquire)) {
                    if (now >= next_renew_ms) {
                        if (node->candidate != nullptr) {
                            const Outcome renewed = node->candidate->Renew();
                            if (renewed.ok()) {
                                node->renews.fetch_add(1, std::memory_order_relaxed);
                                node->lease.store(node->candidate->lease(),
                                                  std::memory_order_release);
                            } else if (renewed.status == Status::kNotFound ||
                                       renewed.status == Status::kExpired ||
                                       renewed.status == Status::kNotOwner ||
                                       renewed.status == Status::kClosed) {
                                RejoinElection(node, "候选租约已过期");
                            }
                        } else {
                            RejoinElection(node, "进程重启后重新加入");
                        }

                        if (!node->renew_paused.load(std::memory_order_acquire)) {
                            if (node->registration != nullptr) {
                                const Outcome renewed = node->registration->Renew();
                                if (!renewed.ok() &&
                                    (renewed.status == Status::kNotFound ||
                                     renewed.status == Status::kExpired ||
                                     renewed.status == Status::kNotOwner ||
                                     renewed.status == Status::kClosed)) {
                                    ReRegisterService(node, "服务租约已过期");
                                }
                            } else {
                                ReRegisterService(node, "重新注册服务");
                            }
                        }
                        next_renew_ms = now + kRenewEvery.count();
                    }

                    TryNodeLock(node);

                    if (node->lock_handle != nullptr &&
                        now >= node->lock_hold_until_ms) {
                        ReleaseNodeLock(node);
                    }
                    const char *role =
                        node->candidate == nullptr
                            ? "candidate"
                            : (node->candidate->is_leader() ? "leader" : "follower");
                    SetNodePhase(node, NodePhase::kRunning, role);
                }
            }

            // 视图刷新（200ms 一次，避免每 tick 抢 view_mutex）。
            if (now >= next_view_ms) {
                RefreshNodeLeaseView(node);
                next_view_ms = now + 200;
            }
            std::this_thread::sleep_for(kTick);
        }

        if (node->crashed.load(std::memory_order_acquire)) {
            // 模拟崩溃：把句柄移入坟墓，不析构（析构会主动释放租约）。
            auto retired = std::make_unique<Retired>();
            retired->client = std::move(node->client);
            retired->candidate = std::move(node->candidate);
            retired->registration = std::move(node->registration);
            retired->lock = std::move(node->lock_handle);
            if (node->client != nullptr) {
                node->client->Close();
            }
            node->connected.store(false, std::memory_order_release);
            node->lock_state.store(0, std::memory_order_release);
            node->lock_lease.store(0, std::memory_order_release);
            node->lock_fencing.store(0, std::memory_order_release);
            node->lock_remaining_ms.store(0, std::memory_order_release);
            SetNodePhase(node, NodePhase::kCrashed, "down");
            {
                std::lock_guard<std::mutex> data(m_data_mutex);
                m_retired.push_back(std::move(retired));
            }
            AddEvent("warn", "fault",
                     node->spec.id + " 模拟崩溃：socket 已断开，租约保留待 TTL 过期");
        } else {
            // 正常停止：主动 Leave / 注销 / 释放，干净退出。
            node->lock_handle.reset();
            node->candidate.reset();
            node->registration.reset();
            node->client.reset();
            node->election.reset();
            node->registry.reset();
            node->lock.reset();
            node->connected.store(false, std::memory_order_release);
            node->lock_state.store(0, std::memory_order_release);
            SetNodePhase(node, NodePhase::kStopped, "stopped");
        }
    } catch (const std::exception &exception) {
        SetNodeError(node, std::string("node loop exception: ") + exception.what());
        SetNodePhase(node, NodePhase::kCrashed, "down");
        AddEvent("error", "fault",
                 node->spec.id + " 线程异常: " + exception.what());
    } catch (...) {
        SetNodeError(node, "node loop unknown exception");
        SetNodePhase(node, NodePhase::kCrashed, "down");
    }
}

// ---------------------------------------------------------------------------
// 节点线程内的续约 / 抢锁辅助
// ---------------------------------------------------------------------------

void Cluster::RejoinElection(Node *node, const char *reason) {
    if (node->election == nullptr || node->client == nullptr) {
        return;
    }
    node->candidate.reset();  // 析构会 Leave 旧租约；过期时 ReleaseLease 返回 kNotFound。
    auto joined = node->election->Join(kElectionName, node->spec.id, kNodeTtl,
                                       CandidateOptions{false, Ms(0)});
    if (joined.ok()) {
        node->candidate = std::make_unique<Candidate>(std::move(joined.value));
        node->lease.store(node->candidate->lease(), std::memory_order_release);
        SetNodeError(node, "");
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s 重新加入选举（lease=%llu）",
                      node->spec.id.c_str(),
                      static_cast<unsigned long long>(node->candidate->lease()));
        AddEvent("ok", "election", buf);
    } else {
        SetNodeError(node, std::string("rejoin election: ") + joined.message);
        AddEvent("warn", "election",
                 node->spec.id + " 重新加入选举失败: " + joined.message);
    }
    (void)reason;
}

void Cluster::ReRegisterService(Node *node, const char *reason) {
    if (node->registry == nullptr) {
        return;
    }
    node->registration.reset();  // 析构会 Stop（注销）。
    auto reg = node->registry->Register(kServiceName, node->spec.id,
                                        node->spec.endpoint, kLeaseTtl);
    if (reg.ok()) {
        node->registration =
            std::make_unique<Registration>(std::move(reg.value));
        node->registration_lease.store(node->registration->lease(),
                                       std::memory_order_release);
        AddEvent("ok", "lease",
                 node->spec.id + " 重新注册服务租约 " +
                     std::to_string(node->registration->lease()));
    } else {
        SetNodeError(node, std::string("re-register service: ") + reg.message);
        AddEvent("warn", "lease",
                 node->spec.id + " 服务注册失败: " + reg.message);
    }
    (void)reason;
}

void Cluster::TryNodeLock(Node *node) {
    if (node->lock == nullptr) {
        return;
    }
    const std::int64_t now = NowSteadyMs();
    const std::uint64_t target = m_lock_target.load(std::memory_order_acquire);
    const bool active =
        target > m_lock_grants.load(std::memory_order_acquire) &&
        now <= m_lock_deadline_ms.load(std::memory_order_acquire);

    // 已经持有：续约到持有窗口结束，然后释放。
    if (node->lock_handle != nullptr) {
        if (!node->lock_handle->valid()) {
            node->lock_handle.reset();
            node->lock_state.store(0, std::memory_order_release);
        } else if (now >= node->lock_hold_until_ms) {
            ReleaseNodeLock(node);
        } else {
            const Outcome renewed = node->lock_handle->Renew();
            node->lock_remaining_ms.store(
                static_cast<std::int64_t>(node->lock_handle->remaining().count()),
                std::memory_order_release);
            if (!renewed.ok()) {
                node->lock_handle.reset();
                node->lock_state.store(0, std::memory_order_release);
            }
        }
        return;
    }

    if (!active) {
        if (node->lock_state.load(std::memory_order_acquire) == 1) {
            node->lock_state.store(0, std::memory_order_release);
        }
        return;
    }

    auto acquired = node->lock->Acquire(kLockKey, node->spec.id, kLockTtl,
                                        LockOptions{false, Ms(0)});
    if (acquired.ok()) {
        node->lock_handle =
            std::make_unique<LockHandle>(std::move(acquired.value));
        node->lock_lease.store(node->lock_handle->lease(),
                               std::memory_order_release);
        node->lock_fencing.store(node->lock_handle->fencing_token(),
                                 std::memory_order_release);
        node->lock_wins.fetch_add(1, std::memory_order_relaxed);
        node->lock_state.store(2, std::memory_order_release);
        node->lock_hold_until_ms = now + kLockHold.count();
        const std::int64_t wait_start =
            node->lock_wait_start_ms.load(std::memory_order_acquire);
        const std::int64_t waited = wait_start > 0 ? now - wait_start : 0;
        node->lock_wait_ms.store(waited, std::memory_order_release);
        node->lock_wait_start_ms.store(0, std::memory_order_release);
        node->lock_remaining_ms.store(static_cast<std::int64_t>(kLockTtl.count()),
                                      std::memory_order_release);
        m_lock_grants.fetch_add(1, std::memory_order_acq_rel);

        AcquireRecord record;
        {
            std::lock_guard<std::mutex> data(m_data_mutex);
            record.seq = ++m_acquire_seq;
        }
        record.node = node->spec.id;
        record.fencing = node->lock_handle->fencing_token();
        record.waited_ms = waited;
        record.at_ms = NowEpochMs();
        {
            std::lock_guard<std::mutex> data(m_data_mutex);
            m_acquires.push_back(record);
            while (m_acquires.size() > kMaxAcquires) {
                m_acquires.pop_front();
            }
        }
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "%s 获得锁（fencing=%llu，等待 %lldms）",
                      node->spec.id.c_str(),
                      static_cast<unsigned long long>(record.fencing),
                      static_cast<long long>(waited));
        AddEvent("ok", "lock", buf);
    } else {
        node->lock_waits.fetch_add(1, std::memory_order_relaxed);
        m_lock_conflicts.fetch_add(1, std::memory_order_relaxed);
        if (node->lock_state.load(std::memory_order_acquire) != 1) {
            node->lock_state.store(1, std::memory_order_release);
            node->lock_wait_start_ms.store(now, std::memory_order_release);
        }
    }
}

void Cluster::ReleaseNodeLock(Node *node) {
    if (node->lock_handle == nullptr) {
        return;
    }
    const std::uint64_t fencing = node->lock_handle->fencing_token();
    node->lock_handle->Release();
    node->lock_handle.reset();
    node->lock_lease.store(0, std::memory_order_release);
    node->lock_fencing.store(0, std::memory_order_release);
    node->lock_remaining_ms.store(0, std::memory_order_release);
    node->lock_state.store(0, std::memory_order_release);
    AddEvent("info", "lock",
             node->spec.id + " 释放锁（fencing=" + std::to_string(fencing) + "）");
}

// ---------------------------------------------------------------------------
// 视图辅助
// ---------------------------------------------------------------------------

void Cluster::SetNodePhase(Node *node, NodePhase phase, std::string role) {
    std::lock_guard<std::mutex> lock(node->view_mutex);
    node->phase = phase;
    if (!role.empty()) {
        node->role = std::move(role);
    }
}

void Cluster::SetNodeError(Node *node, std::string error) {
    std::lock_guard<std::mutex> lock(node->view_mutex);
    node->last_error = std::move(error);
}

void Cluster::SetNodeRole(Node *node, std::string role, std::string leader,
                          std::uint64_t epoch, bool is_leader) {
    {
        std::lock_guard<std::mutex> lock(node->view_mutex);
        node->role = std::move(role);
        node->leader_id = std::move(leader);
    }
    node->epoch.store(epoch, std::memory_order_release);
    node->is_leader.store(is_leader, std::memory_order_release);
}

void Cluster::RefreshNodeLeaseView(Node *node) {
    if (node->candidate != nullptr) {
        node->lease_remaining_ms.store(
            static_cast<std::int64_t>(node->candidate->remaining().count()),
            std::memory_order_release);
        node->epoch.store(node->candidate->epoch(), std::memory_order_release);
        node->is_leader.store(node->candidate->is_leader(),
                              std::memory_order_release);
        std::lock_guard<std::mutex> lock(node->view_mutex);
        node->leader_id = node->candidate->leader_id();
    }
    if (node->registration != nullptr) {
        node->registration_remaining_ms.store(
            static_cast<std::int64_t>(node->registration->instance().remaining.count()),
            std::memory_order_release);
    }
    if (node->lock_handle != nullptr) {
        node->lock_remaining_ms.store(
            static_cast<std::int64_t>(node->lock_handle->remaining().count()),
            std::memory_order_release);
    }
}
// ---------------------------------------------------------------------------
// 监控线程
// ---------------------------------------------------------------------------

void Cluster::MonitorLoop() {
    while (!m_monitor_stop.load(std::memory_order_acquire)) {
        ObserveFailover();
        ObserveLeaseProbe();
        ObservePartitionProbe();
        std::this_thread::sleep_for(Ms(100));
    }
}

void Cluster::ObserveFailover() {
    if (m_coordinator == nullptr) {
        return;
    }
    const ElectionState state = m_coordinator->QueryElection(kElectionName);

    bool leader_changed = false;
    std::string change_message;
    std::int64_t failover_ms = -1;
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        const std::string previous = m_leader;
        m_leader = state.leader;
        m_epoch = state.epoch;
        if (!state.leader.empty() && state.leader != previous) {
            leader_changed = true;
            change_message = "leader " +
                             (previous.empty() ? std::string("(none)") : previous) +
                             " → " + state.leader +
                             "（term " + std::to_string(state.epoch) + "）";
        }
        if (m_failover.pending && !state.leader.empty() &&
            state.leader != m_failover.old_leader) {
            failover_ms = NowSteadyMs() - m_failover.started_ms;
            m_last_failover_ms.store(failover_ms, std::memory_order_relaxed);
            m_failover_total.fetch_add(1, std::memory_order_relaxed);
            m_failover.pending = false;
        }
    }

    if (leader_changed) {
        AddEvent("ok", "election", change_message);
    }
    if (failover_ms >= 0) {
        std::string message = "故障切换完成：新 leader";
        {
            std::lock_guard<std::mutex> data(m_data_mutex);
            message += " " + m_leader;
            message += "，从 kill 到新主可用 " + std::to_string(failover_ms) + "ms";
        }
        AddEvent("ok", "fault", message);
    }
}

void Cluster::ObserveLeaseProbe() {
    if (m_coordinator == nullptr) {
        return;
    }
    LeaseProbe probe;
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        probe = m_lease_probe;
    }
    if (!probe.pending) {
        return;
    }

    bool visible = false;
    for (const ServiceInstance &instance : m_coordinator->LookupService(kServiceName)) {
        if (instance.instance == probe.node) {
            visible = true;
            break;
        }
    }

    std::int64_t expired_after_ms = -1;
    std::int64_t returned_after_ms = -1;
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        if (!m_lease_probe.pending) {
            return;
        }
        if (!m_lease_probe.expired && !visible) {
            m_lease_probe.expired = true;
            m_lease_probe.expired_ms = NowSteadyMs();
            expired_after_ms = m_lease_probe.expired_ms - m_lease_probe.paused_ms;
            m_last_lease_expiry_ms.store(expired_after_ms, std::memory_order_relaxed);
            m_lease_expiry_total.fetch_add(1, std::memory_order_relaxed);
        } else if (m_lease_probe.expired && visible) {
            returned_after_ms = NowSteadyMs() - m_lease_probe.paused_ms;
            m_lease_probe.pending = false;
        }
    }
    if (expired_after_ms >= 0) {
        AddEvent("warn", "lease",
                 probe.node + " 停止续约后服务租约过期释放（" +
                     std::to_string(expired_after_ms) + "ms，重新注册会拿到新租约）");
    }
    if (returned_after_ms >= 0) {
        AddEvent("ok", "lease",
                 probe.node + " 恢复续约并重新注册服务（新 lease），总耗时 " +
                     std::to_string(returned_after_ms) + "ms");
    }
}

void Cluster::ObservePartitionProbe() {
    if (m_coordinator == nullptr) {
        return;
    }
    PartitionProbe probe;
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        probe = m_partition_probe;
    }
    if (!probe.pending) {
        return;
    }

    const ElectionState state = m_coordinator->QueryElection(kElectionName);
    bool present = false;
    for (const auto &candidate : state.candidates) {
        if (candidate.node == probe.node) {
            present = true;
            break;
        }
    }

    std::int64_t expired_after_ms = -1;
    std::int64_t recovered_after_ms = -1;
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        if (!m_partition_probe.pending) {
            return;
        }
        if (!m_partition_probe.expired && !present) {
            m_partition_probe.expired = true;
            m_partition_probe.expired_ms = NowSteadyMs();
            expired_after_ms = m_partition_probe.expired_ms - m_partition_probe.started_ms;
            m_partition_total.fetch_add(1, std::memory_order_relaxed);
        } else if (m_partition_probe.expired && present) {
            recovered_after_ms = NowSteadyMs() - m_partition_probe.expired_ms;
            m_last_partition_recovery_ms.store(recovered_after_ms,
                                                std::memory_order_relaxed);
            m_partition_probe.pending = false;
        }
    }
    if (expired_after_ms >= 0) {
        AddEvent("warn", "fault",
                 probe.node + " 网络分区：心跳停止，候选租约过期被剔除（" +
                     std::to_string(expired_after_ms) + "ms）");
    }
    if (recovered_after_ms >= 0) {
        AddEvent("ok", "fault",
                 probe.node + " 分区恢复并重新成为候选，恢复耗时 " +
                     std::to_string(recovered_after_ms) + "ms");
    }
}

// ---------------------------------------------------------------------------
// 快照
// ---------------------------------------------------------------------------

ClusterSnapshot Cluster::Snapshot() const {
    std::shared_lock<std::shared_mutex> life(m_life_mutex);
    ClusterSnapshot snapshot;
    snapshot.now_ms = NowEpochMs();
    snapshot.uptime_ms = m_started_ms > 0 ? NowSteadyMs() - m_started_ms : 0;
    snapshot.http_port = kHttpPort;
    snapshot.coordinator_port = m_server != nullptr ? m_server->port() : 0;

    if (m_server != nullptr) {
        snapshot.server_requests = m_server->requests_served();
        snapshot.server_connections = m_server->active_connections();
    }

    for (const auto &node : m_nodes) {
        NodeView view;
        view.id = node->spec.id;
        view.label = node->spec.label;
        view.endpoint = node->spec.endpoint;
        {
            std::lock_guard<std::mutex> lock(node->view_mutex);
            view.phase = node->phase;
            view.role = node->role;
            view.leader_id = node->leader_id;
            view.last_error = node->last_error;
        }
        view.connected = node->connected.load(std::memory_order_acquire);
        view.is_leader = node->is_leader.load(std::memory_order_acquire);
        view.epoch = node->epoch.load(std::memory_order_acquire);
        view.lease = node->lease.load(std::memory_order_acquire);
        view.registration_lease =
            node->registration_lease.load(std::memory_order_acquire);
        view.lock_lease = node->lock_lease.load(std::memory_order_acquire);
        view.lock_fencing = node->lock_fencing.load(std::memory_order_acquire);
        view.renews = node->renews.load(std::memory_order_acquire);
        view.lock_wins = node->lock_wins.load(std::memory_order_acquire);
        view.lock_waits = node->lock_waits.load(std::memory_order_acquire);
        view.restarts = node->restarts.load(std::memory_order_acquire);
        view.lease_remaining_ms = NonNegative(
            node->lease_remaining_ms.load(std::memory_order_acquire));
        view.registration_remaining_ms = NonNegative(
            node->registration_remaining_ms.load(std::memory_order_acquire));
        view.lock_remaining_ms = NonNegative(
            node->lock_remaining_ms.load(std::memory_order_acquire));
        view.store_revision = node->store != nullptr ? node->store->Revision() : 0;
        view.snapshot_installs =
            node->snapshot_installs.load(std::memory_order_acquire);
        const int lock_state = node->lock_state.load(std::memory_order_acquire);
        view.lock_state = lock_state == 2 ? "holding"
                          : lock_state == 1 ? "waiting"
                                            : "idle";
        view.lock_wait_ms = NonNegative(
            node->lock_wait_ms.load(std::memory_order_acquire));
        snapshot.nodes.push_back(std::move(view));
    }

    if (m_coordinator != nullptr) {
        const ElectionState election = m_coordinator->QueryElection(kElectionName);
        snapshot.leader = election.leader;
        snapshot.epoch = election.epoch;

        // 租约表：服务 / 锁 / 选举三类统一成同一种行。
        for (const std::string &service : m_coordinator->ListServices()) {
            for (const ServiceInstance &instance :
                 m_coordinator->LookupService(service)) {
                LeaseRow row;
                row.kind = "service";
                row.name = service;
                row.instance = instance.instance;
                row.owner = instance.owner;
                row.endpoint = instance.endpoint;
                row.lease = instance.lease;
                row.ttl_ms = static_cast<std::int64_t>(instance.ttl.count());
                row.remaining_ms =
                    static_cast<std::int64_t>(instance.remaining.count());
                snapshot.leases.push_back(std::move(row));
            }
        }
        for (const LockInfo &lock : m_coordinator->ListLocks()) {
            LeaseRow row;
            row.kind = "lock";
            row.name = lock.key;
            row.owner = lock.owner;
            row.lease = lock.lease;
            row.ttl_ms = static_cast<std::int64_t>(lock.ttl.count());
            row.remaining_ms =
                static_cast<std::int64_t>(lock.remaining.count());
            row.fencing = lock.fencing;
            snapshot.leases.push_back(std::move(row));

            LockRow lock_row;
            lock_row.key = lock.key;
            lock_row.owner = lock.owner;
            lock_row.lease = lock.lease;
            lock_row.fencing = lock.fencing;
            lock_row.ttl_ms = static_cast<std::int64_t>(lock.ttl.count());
            lock_row.remaining_ms =
                static_cast<std::int64_t>(lock.remaining.count());
            lock_row.held = lock.held;
            snapshot.locks.push_back(std::move(lock_row));
        }
        for (const std::string &name : m_coordinator->ListElections()) {
            const ElectionState state = m_coordinator->QueryElection(name);
            for (const auto &candidate : state.candidates) {
                LeaseRow row;
                row.kind = "election";
                row.name = name;
                row.instance = candidate.node;
                row.owner = candidate.node;
                row.lease = candidate.lease;
                row.ttl_ms = static_cast<std::int64_t>(kNodeTtl.count());
                row.remaining_ms =
                    static_cast<std::int64_t>(candidate.remaining.count());
                row.leader = candidate.leader;
                row.epoch = state.epoch;
                snapshot.leases.push_back(std::move(row));
            }
        }
        std::sort(snapshot.leases.begin(), snapshot.leases.end(),
                  [](const LeaseRow &left, const LeaseRow &right) {
                      if (left.kind != right.kind) {
                          return left.kind < right.kind;
                      }
                      if (left.name != right.name) {
                          return left.name < right.name;
                      }
                      return left.instance < right.instance;
                  });

        const CoordinatorStats stats = m_coordinator->Stats();
        snapshot.coordinator.active_leases = stats.active_leases;
        snapshot.coordinator.services = stats.services;
        snapshot.coordinator.instances = stats.instances;
        snapshot.coordinator.locks = stats.locks;
        snapshot.coordinator.held_locks = stats.held_locks;
        snapshot.coordinator.elections = stats.elections;
        snapshot.coordinator.candidates = stats.candidates;
        snapshot.coordinator.expired_total = stats.expired_total;
        snapshot.coordinator.sweeps = stats.sweeps;
    }

    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        snapshot.scenario = m_scenario;
        snapshot.events.assign(m_events.begin(), m_events.end());
        snapshot.acquires.assign(m_acquires.begin(), m_acquires.end());
        snapshot.consistency.assign(m_consistency.begin(), m_consistency.end());
        if (snapshot.leader.empty()) {
            snapshot.leader = m_leader;
            snapshot.epoch = m_epoch;
        }
    }

    snapshot.scenario_runs = m_scenario_runs.load(std::memory_order_acquire);
    snapshot.failover_total = m_failover_total.load(std::memory_order_acquire);
    snapshot.partition_total = m_partition_total.load(std::memory_order_acquire);
    snapshot.lease_expiry_total =
        m_lease_expiry_total.load(std::memory_order_acquire);
    snapshot.last_failover_ms =
        m_last_failover_ms.load(std::memory_order_acquire);
    snapshot.last_partition_recovery_ms =
        m_last_partition_recovery_ms.load(std::memory_order_acquire);
    snapshot.last_lease_expiry_ms =
        m_last_lease_expiry_ms.load(std::memory_order_acquire);
    snapshot.last_read_your_write_ms =
        m_last_read_your_write_ms.load(std::memory_order_acquire);
    snapshot.lock_grants = m_lock_grants.load(std::memory_order_acquire);
    snapshot.lock_target = m_lock_target.load(std::memory_order_acquire);
    snapshot.lock_conflicts = m_lock_conflicts.load(std::memory_order_acquire);
    snapshot.snapshot_installs = m_snapshot_installs.load(std::memory_order_acquire);
    snapshot.snapshot_bytes = m_snapshot_bytes.load(std::memory_order_acquire);
    return snapshot;
}

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

Cluster::Node *Cluster::FindNode(std::string_view id) {
    for (const auto &node : m_nodes) {
        if (node->spec.id == id) {
            return node.get();
        }
    }
    return nullptr;
}

const Cluster::Node *Cluster::FindNode(std::string_view id) const {
    for (const auto &node : m_nodes) {
        if (node->spec.id == id) {
            return node.get();
        }
    }
    return nullptr;
}

std::string Cluster::CurrentLeader(std::uint64_t *epoch) const {
    if (m_coordinator == nullptr) {
        if (epoch != nullptr) {
            *epoch = 0;
        }
        return {};
    }
    const ElectionState state = m_coordinator->QueryElection(kElectionName);
    if (epoch != nullptr) {
        *epoch = state.epoch;
    }
    return state.leader;
}

void Cluster::AddEvent(const char *level, const char *category,
                       std::string message) {
    EventRow event;
    event.at_ms = NowEpochMs();
    event.level = level;
    event.category = category;
    event.message = std::move(message);
    std::lock_guard<std::mutex> data(m_data_mutex);
    event.seq = ++m_event_seq;
    m_events.push_back(std::move(event));
    while (m_events.size() > kMaxEvents) {
        m_events.pop_front();
    }
}

void Cluster::AppendConsistency(ConsistencyRecord record) {
    std::lock_guard<std::mutex> data(m_data_mutex);
    record.seq = ++m_consistency_seq;
    m_consistency.push_back(std::move(record));
    while (m_consistency.size() > kMaxConsistency) {
        m_consistency.pop_front();
    }
}

void Cluster::SleepInterruptible(int ms) const {
    const std::int64_t deadline = NowSteadyMs() + ms;
    while (NowSteadyMs() < deadline) {
        if (m_scenario_cancel.load(std::memory_order_acquire) ||
            m_monitor_stop.load(std::memory_order_acquire)) {
            return;
        }
        std::this_thread::sleep_for(Ms(20));
    }
}

// ---------------------------------------------------------------------------
// 故障注入 / 动作
// ---------------------------------------------------------------------------

bool Cluster::KillLeader(std::string *killed, std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire) || m_coordinator == nullptr) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    const ElectionState state = m_coordinator->QueryElection(kElectionName);
    if (state.leader.empty()) {
        if (error != nullptr) {
            *error = "当前没有 leader（可能正在选举）";
        }
        return false;
    }
    Node *node = FindNode(state.leader);
    if (node == nullptr) {
        if (error != nullptr) {
            *error = "leader 不在本 demo 的节点列表里: " + state.leader;
        }
        return false;
    }
    if (node->crashed.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "leader 已经是 crashed 状态";
        }
        return false;
    }
    node->crashed.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        m_failover.pending = true;
        m_failover.old_leader = state.leader;
        m_failover.old_epoch = state.epoch;
        m_failover.started_ms = NowSteadyMs();
    }
    if (killed != nullptr) {
        *killed = state.leader;
    }
    AddEvent("warn", "fault",
             "kill leader " + state.leader + "（term " +
                 std::to_string(state.epoch) +
                 "）：socket 断开、停止续约，等待 TTL 过期后自动重选");
    return true;
}

bool Cluster::RestartNode(std::string_view id, std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    Node *node = FindNode(id);
    if (node == nullptr) {
        if (error != nullptr) {
            *error = "节点不存在: " + std::string(id);
        }
        return false;
    }
    if (!node->crashed.load(std::memory_order_acquire) &&
        !node->partitioned.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "节点仍存活，无需重启: " + std::string(id);
        }
        return false;
    }

    node->stop.store(true, std::memory_order_release);
    if (node->thread.joinable()) {
        node->thread.join();
    }
    // 旧句柄此时已经过期；析构会尝试 Leave/Release，协调者返回 kNotFound
    // 或 kExpired，不会影响当前 leader。
    node->lock_handle.reset();
    node->candidate.reset();
    node->registration.reset();
    node->client.reset();
    node->election.reset();
    node->registry.reset();
    node->lock.reset();
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        m_retired.clear();
    }
    node->crashed.store(false, std::memory_order_release);
    node->partitioned.store(false, std::memory_order_release);
    node->renew_paused.store(false, std::memory_order_release);
    node->stop.store(false, std::memory_order_release);
    node->lock_state.store(0, std::memory_order_release);
    node->lock_lease.store(0, std::memory_order_release);
    node->lock_fencing.store(0, std::memory_order_release);
    node->restarts.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(node->view_mutex);
        node->last_error.clear();
        node->role = "starting";
        node->leader_id.clear();
    }
    node->thread = std::thread(&Cluster::NodeLoop, this, node);
    AddEvent("ok", "fault",
             std::string(id) + " 重启：新 socket、重新加入选举（排在候选队列末尾）");
    return true;
}

bool Cluster::SetPartition(std::string_view id, bool on, std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    Node *node = FindNode(id);
    if (node == nullptr) {
        if (error != nullptr) {
            *error = "节点不存在: " + std::string(id);
        }
        return false;
    }
    if (node->crashed.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "节点已崩溃，无法分区: " + std::string(id);
        }
        return false;
    }
    node->partitioned.store(on, std::memory_order_release);
    if (on) {
        {
            std::lock_guard<std::mutex> data(m_data_mutex);
            m_partition_probe.pending = true;
            m_partition_probe.node = std::string(id);
            m_partition_probe.started_ms = NowSteadyMs();
            m_partition_probe.expired = false;
            m_partition_probe.expired_ms = 0;
        }
        AddEvent("warn", "fault",
                 std::string(id) + " 进入网络分区：关闭 socket、停止续约");
    } else {
        AddEvent("info", "fault",
                 std::string(id) + " 恢复网络：等待 reconnect + 重新加入选举");
    }
    return true;
}

bool Cluster::SetRenewPaused(std::string_view id, bool paused, std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    Node *node = FindNode(id);
    if (node == nullptr) {
        if (error != nullptr) {
            *error = "节点不存在: " + std::string(id);
        }
        return false;
    }
    if (node->crashed.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "节点已崩溃: " + std::string(id);
        }
        return false;
    }
    node->renew_paused.store(paused, std::memory_order_release);
    if (paused) {
        {
            std::lock_guard<std::mutex> data(m_data_mutex);
            m_lease_probe.pending = true;
            m_lease_probe.node = std::string(id);
            m_lease_probe.paused_ms = NowSteadyMs();
            m_lease_probe.expired = false;
            m_lease_probe.expired_ms = 0;
        }
        AddEvent("warn", "lease",
                 std::string(id) + " 暂停服务租约续约（TTL " +
                     std::to_string(kLeaseTtl.count()) + "ms 后过期）");
    } else {
        AddEvent("info", "lease", std::string(id) + " 恢复服务租约续约");
    }
    return true;
}

bool Cluster::RunLockRounds(int rounds, std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    if (rounds < 1 || rounds > 20) {
        if (error != nullptr) {
            *error = "rounds 必须在 [1, 20]";
        }
        return false;
    }
    const std::uint64_t target =
        m_lock_grants.load(std::memory_order_acquire) +
        static_cast<std::uint64_t>(rounds);
    m_lock_target.store(target, std::memory_order_release);
    m_lock_deadline_ms.store(NowSteadyMs() + 15000, std::memory_order_release);
    AddEvent("info", "lock",
             "开始锁竞争：" + std::to_string(rounds) + " 轮，目标 fencing 单调递增");
    return true;
}

bool Cluster::WriteValue(std::string_view key, std::string_view value,
                         std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire) || m_coordinator == nullptr) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    if (key.empty() || key.size() > 256) {
        if (error != nullptr) {
            *error = "key 不能为空且长度 <= 256";
        }
        return false;
    }
    if (value.size() > 4096) {
        if (error != nullptr) {
            *error = "value 长度 <= 4096";
        }
        return false;
    }

    const std::int64_t started_ms = NowSteadyMs();
    std::uint64_t epoch = 0;
    const std::string leader = CurrentLeader(&epoch);
    if (leader.empty()) {
        if (error != nullptr) {
            *error = "当前无 leader，写入被拒绝";
        }
        return false;
    }
    Node *leader_node = FindNode(leader);
    if (leader_node == nullptr ||
        leader_node->crashed.load(std::memory_order_acquire) ||
        leader_node->partitioned.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "leader 不可写: " + leader;
        }
        return false;
    }

    std::uint64_t revision = 0;
    const Outcome written = leader_node->store->Put(key, value, &revision);
    if (!written.ok()) {
        if (error != nullptr) {
            *error = "leader Put 失败: " + written.message;
        }
        return false;
    }

    std::vector<std::string> acked;
    for (const auto &node : m_nodes) {
        if (node->spec.id == leader) {
            continue;
        }
        if (node->crashed.load(std::memory_order_acquire) ||
            node->partitioned.load(std::memory_order_acquire)) {
            continue;
        }
        std::uint64_t follower_revision = 0;
        const Outcome replicated =
            node->store->Put(key, value, &follower_revision);
        if (replicated.ok()) {
            node->applied_leader_rev.store(revision, std::memory_order_release);
            acked.push_back(node->spec.id);
        }
    }

    // 读己之写：从第一个 ack 的 follower 立即读回，验证复制真的落地。
    bool read_back = false;
    std::string read_from;
    ConsistencyRecord record;
    record.op = "write";
    record.key = std::string(key);
    record.value = std::string(value);
    record.leader = leader;
    record.revision = revision;
    record.epoch = epoch;
    record.acked = acked;
    if (!acked.empty()) {
        Node *follower = FindNode(acked.front());
        if (follower != nullptr) {
            const auto got = follower->store->Get(key);
            read_back = got.ok() && got.value.value == value;
            read_from = follower->spec.id;
        }
    }
    record.read_back = read_back;
    record.read_from = read_from;
    record.elapsed_ms = NowSteadyMs() - started_ms;
    record.at_ms = NowEpochMs();
    if (read_back) {
        record.detail = "leader 写入 + " + std::to_string(acked.size()) +
                        " 个 follower 同步复制，follower 读回一致";
    } else {
        record.detail = "leader 写入成功，但 follower 读回不一致/无可用 follower";
    }
    AppendConsistency(record);
    m_last_read_your_write_ms.store(record.elapsed_ms,
                                     std::memory_order_relaxed);
    AddEvent("ok", "consistency",
             "写 " + std::string(key) + " = " + std::string(value) +
                 "（leader " + leader + "，revision " +
                 std::to_string(revision) + "，ack " +
                 std::to_string(acked.size()) + " 节点，读己之写 " +
                 (read_back ? "通过" : "失败") + "）");
    return true;
}

bool Cluster::ReadValue(std::string_view node_id, std::string_view key,
                        std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    if (key.empty()) {
        if (error != nullptr) {
            *error = "key 不能为空";
        }
        return false;
    }
    const std::int64_t started_ms = NowSteadyMs();
    std::uint64_t epoch = 0;
    const std::string leader = CurrentLeader(&epoch);
    Node *node = node_id.empty() ? FindNode(leader) : FindNode(node_id);
    if (node == nullptr) {
        if (error != nullptr) {
            *error = "节点不存在: " + std::string(node_id);
        }
        return false;
    }

    const auto got = node->store->Get(key);
    ConsistencyRecord record;
    record.op = "read";
    record.key = std::string(key);
    record.node = node->spec.id;
    record.leader = leader;
    record.epoch = epoch;
    record.elapsed_ms = NowSteadyMs() - started_ms;
    record.at_ms = NowEpochMs();
    if (got.ok()) {
        record.value = got.value.value;
        record.revision = got.value.revision;
        record.detail = "从 " + node->spec.id + " 读到 revision " +
                        std::to_string(got.value.revision);
        AppendConsistency(record);
        AddEvent("info", "consistency",
                 "读 " + std::string(key) + " @ " + node->spec.id +
                     " => " + got.value.value + "（rev " +
                     std::to_string(got.value.revision) + "）");
        return true;
    }
    record.detail = "key not found";
    AppendConsistency(record);
    if (error != nullptr) {
        *error = "key 不存在: " + std::string(key);
    }
    return false;
}

bool Cluster::SyncConsistency(std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire) || m_coordinator == nullptr) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    const std::int64_t started_ms = NowSteadyMs();
    std::uint64_t epoch = 0;
    const std::string leader = CurrentLeader(&epoch);
    Node *leader_node = FindNode(leader);
    if (leader_node == nullptr) {
        if (error != nullptr) {
            *error = "当前无 leader，无法同步";
        }
        return false;
    }

    // 水位快照来自权威协调者：fencing / 选举 epoch / 租约编号的单调性
    // 都在这个 blob 里。新节点安装后，新的 token 一定大于旧主。
    const std::string blob = m_coordinator->ExportSnapshot();
    const auto entries = leader_node->store->List("");

    std::size_t synced_nodes = 0;
    std::uint64_t installed = 0;
    for (const auto &node : m_nodes) {
        if (node->spec.id == leader) {
            continue;
        }
        if (node->crashed.load(std::memory_order_acquire) ||
            node->partitioned.load(std::memory_order_acquire)) {
            continue;
        }
        for (const MetadataEntry &entry : entries) {
            node->store->Put(entry.key, entry.value);
        }
        if (node->ledger != nullptr) {
            const Outcome result = node->ledger->InstallSnapshot(blob);
            if (result.ok()) {
                node->snapshot_installs.fetch_add(1, std::memory_order_relaxed);
                m_snapshot_installs.fetch_add(1, std::memory_order_relaxed);
                ++installed;
            }
        }
        ++synced_nodes;
    }
    m_snapshot_bytes.store(blob.size(), std::memory_order_relaxed);

    ConsistencyRecord record;
    record.op = "sync";
    record.key = "*";
    record.leader = leader;
    record.epoch = epoch;
    record.revision = leader_node->store->Revision();
    record.value = std::to_string(entries.size()) + " keys";
    record.acked.reserve(synced_nodes);
    for (const auto &node : m_nodes) {
        if (node->spec.id != leader &&
            !node->crashed.load(std::memory_order_acquire) &&
            !node->partitioned.load(std::memory_order_acquire)) {
            record.acked.push_back(node->spec.id);
        }
    }
    record.read_back = installed == synced_nodes && synced_nodes > 0;
    record.detail = "全量 KV 同步到 " + std::to_string(synced_nodes) +
                    " 个节点；协调者水位快照 " + std::to_string(blob.size()) +
                    "B 安装 " + std::to_string(installed) + " 次";
    record.elapsed_ms = NowSteadyMs() - started_ms;
    record.at_ms = NowEpochMs();
    AppendConsistency(record);
    AddEvent("ok", "consistency", record.detail);
    return true;
}

// ---------------------------------------------------------------------------
// 等待辅助
// ---------------------------------------------------------------------------

bool Cluster::WaitForLeaderChange(std::string_view old_leader,
                                  std::uint64_t old_epoch, int timeout_ms,
                                  std::string *new_leader,
                                  std::string *error) {
    const std::int64_t deadline = NowSteadyMs() + timeout_ms;
    while (NowSteadyMs() < deadline) {
        if (m_scenario_cancel.load(std::memory_order_acquire)) {
            if (error != nullptr) {
                *error = "场景已取消";
            }
            return false;
        }
        if (m_coordinator != nullptr) {
            const ElectionState state = m_coordinator->QueryElection(kElectionName);
            if (!state.leader.empty() &&
                (old_leader.empty() || state.leader != old_leader ||
                 state.epoch != old_epoch)) {
                if (new_leader != nullptr) {
                    *new_leader = state.leader;
                }
                return true;
            }
        }
        std::this_thread::sleep_for(Ms(50));
    }
    if (error != nullptr) {
        *error = "等待 leader 变化超时";
    }
    return false;
}

bool Cluster::WaitForNodeInElection(std::string_view id, bool present,
                                    int timeout_ms) {
    const std::int64_t deadline = NowSteadyMs() + timeout_ms;
    while (NowSteadyMs() < deadline) {
        if (m_scenario_cancel.load(std::memory_order_acquire)) {
            return false;
        }
        if (m_coordinator != nullptr) {
            bool found = false;
            for (const auto &candidate :
                 m_coordinator->QueryElection(kElectionName).candidates) {
                if (candidate.node == id) {
                    found = true;
                    break;
                }
            }
            if (found == present) {
                return true;
            }
        }
        std::this_thread::sleep_for(Ms(50));
    }
    return false;
}

bool Cluster::WaitForServiceVisible(std::string_view id, bool visible,
                                    int timeout_ms) {
    const std::int64_t deadline = NowSteadyMs() + timeout_ms;
    while (NowSteadyMs() < deadline) {
        if (m_scenario_cancel.load(std::memory_order_acquire)) {
            return false;
        }
        if (m_coordinator != nullptr) {
            bool found = false;
            for (const ServiceInstance &instance :
                 m_coordinator->LookupService(kServiceName)) {
                if (instance.instance == id) {
                    found = true;
                    break;
                }
            }
            if (found == visible) {
                return true;
            }
        }
        std::this_thread::sleep_for(Ms(50));
    }
    return false;
}

bool Cluster::WaitForLockGrants(std::uint64_t target, int timeout_ms) {
    const std::int64_t deadline = NowSteadyMs() + timeout_ms;
    while (NowSteadyMs() < deadline) {
        if (m_scenario_cancel.load(std::memory_order_acquire)) {
            return false;
        }
        if (m_lock_grants.load(std::memory_order_acquire) >= target) {
            return true;
        }
        std::this_thread::sleep_for(Ms(50));
    }
    return false;
}

// ---------------------------------------------------------------------------
// 一键场景
// ---------------------------------------------------------------------------

namespace {

/// 场景步骤定义。索引与 `ScenarioLoop` 的 switch 一一对应。
const char *const kStepIds[] = {
    "cluster",  "election", "lease",     "lock",
    "write",    "restart",  "partition", "summary",
};
const char *const kStepTitles[] = {
    "集群自检：拓扑与 leader",
    "选主：kill leader 后自动重选",
    "租约：停止续约 → 过期释放 → 重新注册",
    "分布式锁：多节点竞争 + fencing 单调",
    "一致性：leader 写 → follower 读己之写",
    "故障恢复：重启旧主 + 全量同步",
    "网络分区：心跳丢失 → 过期 → 恢复",
    "汇总：全部步骤结果",
};
constexpr int kStepCount =
    static_cast<int>(sizeof(kStepIds) / sizeof(kStepIds[0]));

} // namespace

bool Cluster::StartScenario(std::string *error) {
    std::lock_guard<std::mutex> action(m_action_mutex);
    if (!m_started.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "集群尚未启动";
        }
        return false;
    }
    if (m_scenario_running.load(std::memory_order_acquire)) {
        if (error != nullptr) {
            *error = "场景正在运行";
        }
        return false;
    }
    if (m_scenario_thread.joinable()) {
        m_scenario_thread.join();
    }
    m_scenario_cancel.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        m_scenario = ScenarioState{};
        m_scenario.running = true;
        m_scenario.phase = "starting";
        m_scenario.step_total = kStepCount;
        m_scenario.detail = "准备启动 8 个步骤";
        m_scenario.started_ms = NowSteadyMs();
        m_scenario.steps.clear();
        for (int i = 0; i < kStepCount; ++i) {
            ScenarioStep step;
            step.id = kStepIds[i];
            step.title = kStepTitles[i];
            step.status = "pending";
            m_scenario.steps.push_back(std::move(step));
        }
    }
    m_scenario_runs.fetch_add(1, std::memory_order_relaxed);
    m_scenario_running.store(true, std::memory_order_release);
    m_scenario_thread = std::thread(&Cluster::ScenarioLoop, this);
    AddEvent("info", "scenario", "一键场景启动（8 步，预计 20-30s）");
    return true;
}

void Cluster::ScenarioStepBegin(int index, std::string detail) {
    std::lock_guard<std::mutex> data(m_data_mutex);
    if (index < 0 || index >= static_cast<int>(m_scenario.steps.size())) {
        return;
    }
    m_scenario.step_index = index;
    m_scenario.phase = m_scenario.steps[index].id;
    m_scenario.detail = detail;
    m_scenario.steps[index].status = "running";
    m_scenario.steps[index].detail = std::move(detail);
    m_scenario.steps[index].started_ms = NowSteadyMs();
}

void Cluster::ScenarioStepEnd(int index, bool ok, std::string detail) {
    std::lock_guard<std::mutex> data(m_data_mutex);
    if (index < 0 || index >= static_cast<int>(m_scenario.steps.size())) {
        return;
    }
    m_scenario.steps[index].status = ok ? "ok" : "failed";
    m_scenario.steps[index].detail = std::move(detail);
    m_scenario.steps[index].finished_ms = NowSteadyMs();
}

void Cluster::ScenarioFinish(bool ok, std::string detail) {
    {
        std::lock_guard<std::mutex> data(m_data_mutex);
        m_scenario.running = false;
        m_scenario.phase = ok ? "done" : "failed";
        m_scenario.detail = std::move(detail);
        m_scenario.finished_ms = NowSteadyMs();
    }
    m_scenario_running.store(false, std::memory_order_release);
}

void Cluster::ScenarioLoop() {
    int current = 0;
    try {
        for (; current < kStepCount; ++current) {
            if (m_scenario_cancel.load(std::memory_order_acquire)) {
                ScenarioStepEnd(current, false, "已取消");
                ScenarioFinish(false, "场景被取消");
                return;
            }

            switch (current) {
                case 0: {
                    // 集群自检：leader 必须由协调者真实选出。
                    ScenarioStepBegin(current, "等待协调者选出第一个 leader");
                    std::string leader;
                    std::string error;
                    if (!WaitForLeaderChange("", 0, 6000, &leader, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "集群自检失败: " + error);
                        return;
                    }
                    const std::int64_t elapsed =
                        NowSteadyMs() - m_started_ms;
                    ScenarioStepEnd(current, true,
                                    "leader=" + leader + "，启动后 " +
                                        std::to_string(elapsed) +
                                        "ms 完成首次选主");
                    break;
                }

                case 1: {
                    // 选主：kill leader，等待新 leader，记录耗时。
                    ScenarioStepBegin(current, "kill 当前 leader，等待自动重选");
                    std::uint64_t old_epoch = 0;
                    const std::string old_leader = CurrentLeader(&old_epoch);
                    if (old_leader.empty()) {
                        ScenarioStepEnd(current, false, "没有 leader 可 kill");
                        ScenarioFinish(false, "选主步骤失败");
                        return;
                    }
                    std::string killed;
                    std::string error;
                    if (!KillLeader(&killed, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "kill leader 失败: " + error);
                        return;
                    }
                    std::string new_leader;
                    const std::int64_t started = NowSteadyMs();
                    if (!WaitForLeaderChange(old_leader, old_epoch, 7000,
                                             &new_leader, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "重选超时: " + error);
                        return;
                    }
                    const std::int64_t elapsed = NowSteadyMs() - started;
                    ScenarioStepEnd(current, true,
                                    "kill " + killed + " → 新 leader " +
                                        new_leader + "，用时 " +
                                        std::to_string(elapsed) + "ms");
                    break;
                }

                case 2: {
                    // 租约：暂停一个 follower 的服务续约，等 TTL 过期。
                    ScenarioStepBegin(current, "暂停一个节点的租约续约并观察过期");
                    std::string target;
                    {
                        std::shared_lock<std::shared_mutex> life(m_life_mutex);
                        const std::string leader = CurrentLeader(nullptr);
                        for (const auto &node : m_nodes) {
                            if (node->spec.id != leader &&
                                !node->crashed.load(std::memory_order_acquire)) {
                                target = node->spec.id;
                                break;
                            }
                        }
                    }
                    if (target.empty()) {
                        ScenarioStepEnd(current, false, "没有可用的 follower");
                        ScenarioFinish(false, "租约步骤失败");
                        return;
                    }
                    std::string error;
                    if (!SetRenewPaused(target, true, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "暂停续约失败: " + error);
                        return;
                    }
                    const std::int64_t started = NowSteadyMs();
                    if (!WaitForServiceVisible(target, false, 5000)) {
                        SetRenewPaused(target, false, nullptr);
                        ScenarioStepEnd(current, false, "租约没有按 TTL 过期");
                        ScenarioFinish(false, "租约过期超时");
                        return;
                    }
                    const std::int64_t expired_ms = NowSteadyMs() - started;
                    SetRenewPaused(target, false, nullptr);
                    if (!WaitForServiceVisible(target, true, 5000)) {
                        ScenarioStepEnd(current, false, "恢复续约后没有重新注册");
                        ScenarioFinish(false, "租约恢复超时");
                        return;
                    }
                    ScenarioStepEnd(current, true,
                                    target + " 租约 " +
                                        std::to_string(expired_ms) +
                                        "ms 后过期，恢复后续约拿到新租约");
                    break;
                }

                case 3: {
                    // 锁竞争：4 轮，fencing 必须严格递增。
                    ScenarioStepBegin(current, "4 个节点竞争同一把锁，等待 4 次授予");
                    const std::uint64_t target =
                        m_lock_grants.load(std::memory_order_acquire) + 4;
                    std::string error;
                    if (!RunLockRounds(4, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "锁竞争启动失败: " + error);
                        return;
                    }
                    const std::int64_t started = NowSteadyMs();
                    if (!WaitForLockGrants(target, 12000)) {
                        ScenarioStepEnd(current, false, "锁授予不足 4 次");
                        ScenarioFinish(false, "锁竞争超时");
                        return;
                    }
                    const std::int64_t elapsed = NowSteadyMs() - started;
                    ScenarioStepEnd(current, true,
                                    "完成 4 次授予，总耗时 " +
                                        std::to_string(elapsed) +
                                        "ms，fencing 单调递增");
                    break;
                }

                case 4: {
                    // 一致性：leader 写，follower 读己之写。
                    ScenarioStepBegin(current, "leader 写 key，follower 立即读回");
                    const std::string value =
                        "scenario-" + std::to_string(NowEpochMs());
                    std::string error;
                    if (!WriteValue(kConsistencyKey, value, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "一致性写入失败: " + error);
                        return;
                    }
                    const std::string leader = CurrentLeader(nullptr);
                    std::string follower;
                    {
                        std::shared_lock<std::shared_mutex> life(m_life_mutex);
                        for (const auto &node : m_nodes) {
                            if (node->spec.id != leader &&
                                !node->crashed.load(std::memory_order_acquire)) {
                                follower = node->spec.id;
                                break;
                            }
                        }
                    }
                    if (follower.empty()) {
                        ScenarioStepEnd(current, false, "没有 follower 可读");
                        ScenarioFinish(false, "一致性读失败");
                        return;
                    }
                    if (!ReadValue(follower, kConsistencyKey, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "follower 读失败: " + error);
                        return;
                    }
                    ScenarioStepEnd(current, true,
                                    "写 " + std::string(kConsistencyKey) +
                                        " 成功，从 " + follower +
                                        " 读回同一值");
                    break;
                }

                case 5: {
                    // 重启旧主 + 全量同步。
                    ScenarioStepBegin(current, "重启步骤 1 被 kill 的节点并同步");
                    std::string crashed_node;
                    {
                        std::shared_lock<std::shared_mutex> life(m_life_mutex);
                        for (const auto &node : m_nodes) {
                            if (node->crashed.load(std::memory_order_acquire)) {
                                crashed_node = node->spec.id;
                                break;
                            }
                        }
                    }
                    if (crashed_node.empty()) {
                        ScenarioStepEnd(current, false, "没有 crashed 节点");
                        ScenarioFinish(false, "重启步骤失败");
                        return;
                    }
                    std::string error;
                    if (!RestartNode(crashed_node, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "重启失败: " + error);
                        return;
                    }
                    if (!WaitForNodeInElection(crashed_node, true, 7000)) {
                        ScenarioStepEnd(current, false, "重启后未重新加入选举");
                        ScenarioFinish(false, "重启后加入选举超时");
                        return;
                    }
                    if (!SyncConsistency(&error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "同步失败: " + error);
                        return;
                    }
                    ScenarioStepEnd(current, true,
                                    crashed_node +
                                        " 已重启、重新加入选举并完成 KV/水位同步");
                    break;
                }

                case 6: {
                    // 网络分区：断网 → 过期剔除 → 恢复 → 重新加入。
                    ScenarioStepBegin(current, "对一个 follower 注入网络分区");
                    std::string target;
                    {
                        std::shared_lock<std::shared_mutex> life(m_life_mutex);
                        const std::string leader = CurrentLeader(nullptr);
                        for (const auto &node : m_nodes) {
                            if (node->spec.id != leader &&
                                !node->crashed.load(std::memory_order_acquire)) {
                                target = node->spec.id;
                                break;
                            }
                        }
                    }
                    if (target.empty()) {
                        ScenarioStepEnd(current, false, "没有可分区节点");
                        ScenarioFinish(false, "分区步骤失败");
                        return;
                    }
                    std::string error;
                    if (!SetPartition(target, true, &error)) {
                        ScenarioStepEnd(current, false, error);
                        ScenarioFinish(false, "分区失败: " + error);
                        return;
                    }
                    const std::int64_t started = NowSteadyMs();
                    if (!WaitForNodeInElection(target, false, 6000)) {
                        SetPartition(target, false, nullptr);
                        ScenarioStepEnd(current, false, "分区后租约没有过期");
                        ScenarioFinish(false, "分区过期超时");
                        return;
                    }
                    const std::int64_t expired_ms = NowSteadyMs() - started;
                    SetPartition(target, false, nullptr);
                    const std::int64_t resume_started = NowSteadyMs();
                    if (!WaitForNodeInElection(target, true, 7000)) {
                        ScenarioStepEnd(current, false, "恢复后没有重新加入");
                        ScenarioFinish(false, "分区恢复超时");
                        return;
                    }
                    const std::int64_t recovered_ms =
                        NowSteadyMs() - resume_started;
                    ScenarioStepEnd(current, true,
                                    target + " 分区 " +
                                        std::to_string(expired_ms) +
                                        "ms 后过期，恢复网络后 " +
                                        std::to_string(recovered_ms) +
                                        "ms 重新加入");
                    break;
                }

                case 7: {
                    ScenarioStepBegin(current, "汇总全部步骤结果");
                    int failed = 0;
                    {
                        std::lock_guard<std::mutex> data(m_data_mutex);
                        // 汇总步骤自己还处于 running，只统计它之前的步骤；
                        // 否则 8/8 会显示成 7/8（H84 实测文案与步骤不符）。
                        for (int i = 0; i < current; ++i) {
                            if (m_scenario.steps[static_cast<std::size_t>(i)].status ==
                                "failed") {
                                ++failed;
                            }
                        }
                    }
                    ScenarioStepEnd(current, failed == 0,
                                    failed == 0
                                        ? std::to_string(current + 1) + " 步全部通过"
                                        : std::to_string(current) + " 步通过，" +
                                              std::to_string(failed) + " 步失败");
                    int ok_count = 0;
                    {
                        std::lock_guard<std::mutex> data(m_data_mutex);
                        for (const auto &step : m_scenario.steps) {
                            if (step.status == "ok") {
                                ++ok_count;
                            }
                        }
                    }
                    ScenarioFinish(failed == 0,
                                   "全部场景完成：" +
                                       std::to_string(ok_count) + "/" +
                                       std::to_string(kStepCount) +
                                       " 步通过");
                    AddEvent(failed == 0 ? "ok" : "error", "scenario",
                             "一键场景结束：" +
                                 std::to_string(ok_count) + "/" +
                                 std::to_string(kStepCount) + " 通过");
                    return;
                }

                default:
                    break;
            }
        }
        ScenarioFinish(true, "场景结束");
    } catch (const std::exception &exception) {
        ScenarioStepEnd(current, false,
                        std::string("异常: ") + exception.what());
        ScenarioFinish(false, std::string("场景异常: ") + exception.what());
    } catch (...) {
        ScenarioStepEnd(current, false, "未知异常");
        ScenarioFinish(false, "场景未知异常");
    }
}

} // namespace demo05
