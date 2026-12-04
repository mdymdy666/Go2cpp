/**
 * @file main.cpp
 * @brief demo05 —— 分布式能力演示（多节点 / 选主 / 租约 / 锁 / 一致性 / 故障注入）。
 *
 * ## 端口
 *
 * | 用途 | 端口 | 说明 |
 * |---|---|---|
 * | Web UI + JSON API | **30305** | 固定；可用 `--port` 覆盖（仅调试用） |
 * | 内部协调者 TCP | 内核分配 | 只监听 127.0.0.1，端口启动时打印，不占用固定端口 |
 *
 * 明确不碰：30080（douyin）、39115（douyin debug）、30200/30201（gmp_demo）、
 * 30301–30304 / 30306（其它 demo）。
 *
 * ## 端点
 *
 * | 路径 | 作用 |
 * |---|---|
 * | `GET /` | 暗色仪表盘（内联 HTML/CSS/JS，无外部依赖） |
 * | `GET /healthz` | 存活探针（含 leader / 节点数） |
 * | `GET /api/snapshot` | 全量快照：节点、租约表、锁表、一致性记录、事件、场景 |
 * | `GET /api/topology` | 只返回拓扑（节点 + leader + term） |
 * | `GET /api/leases` | 租约表 |
 * | `GET /api/locks` | 锁表 + 获得记录 |
 * | `GET /api/consistency` | 一致性读写记录 |
 * | `GET /api/events?limit=80` | 事件日志 |
 * | `GET /api/scenario` | 一键场景进度 |
 * | `POST/GET /api/actions/scenario` | 一键跑全部场景 |
 * | `POST/GET /api/actions/kill-leader` | kill 当前 leader |
 * | `POST/GET /api/actions/restart?node=node-a` | 重启 crashed/partitioned 节点 |
 * | `POST/GET /api/actions/partition?node=node-b&on=1` | 网络分区开/关 |
 * | `POST/GET /api/actions/lease?node=node-b&paused=1` | 暂停/恢复服务租约续约 |
 * | `POST/GET /api/actions/lock?rounds=3` | 跑 N 轮锁竞争 |
 * | `POST/GET /api/actions/write?key=...&value=...` | 向 leader 写并复制 |
 * | `POST/GET /api/actions/read?node=node-b&key=...` | 从指定节点读 |
 * | `POST/GET /api/actions/sync` | 全量同步 + 水位快照传播 |
 * | `POST/GET /api/reset` | 清空记录并重建集群 |
 *
 * ## 相对路径
 *
 * 前端所有请求都从 `location.pathname` 推导根路径（`./api/...`），因此
 * 既能直接访问 `http://host:30305/`，也能被 `/demo/05/` 反向代理托管，
 * 不需要改一行 JS。
 */

#include "cluster.hpp"
#include "dashboard_html.hpp"

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/io.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

using namespace std::chrono_literals;

namespace http = go2cpp::http;
using demo05::Cluster;
using demo05::ClusterSnapshot;
using demo05::ConsistencyRecord;
using demo05::EventRow;
using demo05::LeaseRow;
using demo05::LockRow;
using demo05::NodeView;
using demo05::ScenarioState;

std::atomic<bool> g_stop{false};
std::atomic<std::uint64_t> g_requests{0};

// ---------------------------------------------------------------------------
// JSON 写入器
// ---------------------------------------------------------------------------

/// @brief 一个小型流式 JSON 写入器，避免手拼逗号/转义出错。
///
/// 用法：
/// @code
/// JsonWriter w;
/// w.BeginObject();
/// w.Key("ok"); w.Bool(true);
/// w.Key("nodes"); w.BeginArray(); ... w.EndArray();
/// w.EndObject();
/// return w.Take();
/// @endcode
///
/// 只支持 demo 需要的类型；数字统一走十进制字符串。
class JsonWriter final {
public:
    void BeginObject() {
        PreValue();
        m_out.push_back('{');
        m_first.push_back(true);
    }
    void EndObject() {
        m_out.push_back('}');
        if (!m_first.empty()) {
            m_first.pop_back();
        }
    }
    void BeginArray() {
        PreValue();
        m_out.push_back('[');
        m_first.push_back(true);
    }
    void EndArray() {
        m_out.push_back(']');
        if (!m_first.empty()) {
            m_first.pop_back();
        }
    }
    void Key(std::string_view key) {
        if (!m_first.empty()) {
            if (!m_first.back()) {
                m_out.push_back(',');
            }
            m_first.back() = false;
        }
        AppendEscaped(key);
        m_out.push_back(':');
        m_after_key = true;
    }
    void String(std::string_view value) {
        PreValue();
        AppendEscaped(value);
    }
    void Number(std::int64_t value) {
        PreValue();
        m_out += std::to_string(value);
    }
    void Number(int value) { Number(static_cast<std::int64_t>(value)); }
    void Number(std::uint64_t value) {
        PreValue();
        m_out += std::to_string(value);
    }
    void Number(double value) {
        PreValue();
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.3f", value);
        m_out += buffer;
    }
    void Bool(bool value) {
        PreValue();
        m_out += value ? "true" : "false";
    }
    void Null() {
        PreValue();
        m_out += "null";
    }
    std::string Take() { return std::move(m_out); }

private:
    void PreValue() {
        if (m_after_key) {
            m_after_key = false;
            return;
        }
        if (!m_first.empty()) {
            if (!m_first.back()) {
                m_out.push_back(',');
            }
            m_first.back() = false;
        }
    }

    void AppendEscaped(std::string_view value) {
        m_out.push_back('"');
        for (const char ch : value) {
            switch (ch) {
                case '"': m_out += "\\\""; break;
                case '\\': m_out += "\\\\"; break;
                case '\n': m_out += "\\n"; break;
                case '\r': m_out += "\\r"; break;
                case '\t': m_out += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(ch) < 0x20) {
                        char buffer[8];
                        std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                      static_cast<unsigned>(
                                          static_cast<unsigned char>(ch)));
                        m_out += buffer;
                    } else {
                        m_out.push_back(ch);
                    }
                    break;
            }
        }
        m_out.push_back('"');
    }

    std::string m_out;
    std::vector<bool> m_first;
    bool m_after_key{false};
};

/// @brief URL 解码（%XX 与 +）。
std::string UrlDecode(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '+') {
            out.push_back(' ');
        } else if (ch == '%' && i + 2 < input.size()) {
            const auto hex = [](char value) -> int {
                if (value >= '0' && value <= '9') return value - '0';
                if (value >= 'a' && value <= 'f') return value - 'a' + 10;
                if (value >= 'A' && value <= 'F') return value - 'A' + 10;
                return -1;
            };
            const int high = hex(input[i + 1]);
            const int low = hex(input[i + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                i += 2;
            } else {
                out.push_back(ch);
            }
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

/// @brief 读取 query 参数；缺失返回 fallback。
std::string QueryParam(std::string_view query, std::string_view name,
                       std::string_view fallback = {}) {
    if (query.empty() || name.empty()) {
        return std::string(fallback);
    }
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::string_view pair =
            amp == std::string_view::npos ? query.substr(pos)
                                          : query.substr(pos, amp - pos);
        const std::size_t eq = pair.find('=');
        const std::string_view key = eq == std::string_view::npos
                                         ? pair
                                         : pair.substr(0, eq);
        if (key == name) {
            return eq == std::string_view::npos
                       ? std::string()
                       : UrlDecode(pair.substr(eq + 1));
        }
        if (amp == std::string_view::npos) {
            break;
        }
        pos = amp + 1;
    }
    return std::string(fallback);
}

int QueryInt(std::string_view query, std::string_view name, int fallback,
             int low, int high) {
    const std::string text = QueryParam(query, name, std::to_string(fallback));
    char *end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str()) {
        return fallback;
    }
    if (value < low) return low;
    if (value > high) return high;
    return static_cast<int>(value);
}

bool QueryBool(std::string_view query, std::string_view name, bool fallback) {
    const std::string text = QueryParam(query, name, fallback ? "1" : "0");
    return text == "1" || text == "true" || text == "on" || text == "yes";
}

// ---------------------------------------------------------------------------
// HTTP 响应辅助
// ---------------------------------------------------------------------------

http::Response JsonResponse(std::string body,
                            http::Status status = http::Status::OK) {
    http::Response response;
    response.status = status;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("X-Content-Type-Options", "nosniff");
    response.body = std::move(body);
    return response;
}

http::Response HtmlResponse(std::string body) {
    http::Response response;
    response.status = http::Status::OK;
    response.header.set("Content-Type", "text/html; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

std::string ErrorJson(std::string_view error, std::string_view detail = {}) {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(false);
    writer.Key("error");
    writer.String(error);
    if (!detail.empty()) {
        writer.Key("detail");
        writer.String(detail);
    }
    writer.EndObject();
    return writer.Take();
}

// ---------------------------------------------------------------------------
// JSON 序列化：快照与各子视图
// ---------------------------------------------------------------------------

void WriteNode(JsonWriter &writer, const NodeView &node) {
    writer.BeginObject();
    writer.Key("id");
    writer.String(node.id);
    writer.Key("label");
    writer.String(node.label);
    writer.Key("endpoint");
    writer.String(node.endpoint);
    writer.Key("phase");
    writer.String(demo05::NodePhaseName(node.phase));
    writer.Key("role");
    writer.String(node.role);
    writer.Key("connected");
    writer.Bool(node.connected);
    writer.Key("is_leader");
    writer.Bool(node.is_leader);
    writer.Key("leader");
    writer.String(node.leader_id);
    writer.Key("epoch");
    writer.Number(node.epoch);
    writer.Key("lease");
    writer.Number(node.lease);
    writer.Key("reg_lease");
    writer.Number(node.registration_lease);
    writer.Key("lock_lease");
    writer.Number(node.lock_lease);
    writer.Key("fencing");
    writer.Number(node.lock_fencing);
    writer.Key("renews");
    writer.Number(node.renews);
    writer.Key("lock_wins");
    writer.Number(node.lock_wins);
    writer.Key("lock_waits");
    writer.Number(node.lock_waits);
    writer.Key("restarts");
    writer.Number(node.restarts);
    writer.Key("lease_remaining_ms");
    writer.Number(node.lease_remaining_ms);
    writer.Key("reg_remaining_ms");
    writer.Number(node.registration_remaining_ms);
    writer.Key("lock_remaining_ms");
    writer.Number(node.lock_remaining_ms);
    writer.Key("store_revision");
    writer.Number(node.store_revision);
    writer.Key("snapshot_installs");
    writer.Number(node.snapshot_installs);
    writer.Key("lock_state");
    writer.String(node.lock_state);
    writer.Key("lock_wait_ms");
    writer.Number(node.lock_wait_ms);
    writer.Key("last_error");
    writer.String(node.last_error);
    writer.EndObject();
}

void WriteLease(JsonWriter &writer, const LeaseRow &lease) {
    writer.BeginObject();
    writer.Key("kind");
    writer.String(lease.kind);
    writer.Key("name");
    writer.String(lease.name);
    writer.Key("instance");
    writer.String(lease.instance);
    writer.Key("owner");
    writer.String(lease.owner);
    writer.Key("endpoint");
    writer.String(lease.endpoint);
    writer.Key("lease");
    writer.Number(lease.lease);
    writer.Key("ttl_ms");
    writer.Number(lease.ttl_ms);
    writer.Key("remaining_ms");
    writer.Number(lease.remaining_ms);
    writer.Key("fencing");
    writer.Number(lease.fencing);
    writer.Key("leader");
    writer.Bool(lease.leader);
    writer.Key("epoch");
    writer.Number(lease.epoch);
    writer.EndObject();
}

void WriteLock(JsonWriter &writer, const LockRow &lock) {
    writer.BeginObject();
    writer.Key("key");
    writer.String(lock.key);
    writer.Key("owner");
    writer.String(lock.owner);
    writer.Key("lease");
    writer.Number(lock.lease);
    writer.Key("fencing");
    writer.Number(lock.fencing);
    writer.Key("ttl_ms");
    writer.Number(lock.ttl_ms);
    writer.Key("remaining_ms");
    writer.Number(lock.remaining_ms);
    writer.Key("held");
    writer.Bool(lock.held);
    writer.EndObject();
}

void WriteAcquire(JsonWriter &writer, const demo05::AcquireRecord &record) {
    writer.BeginObject();
    writer.Key("seq");
    writer.Number(record.seq);
    writer.Key("node");
    writer.String(record.node);
    writer.Key("fencing");
    writer.Number(record.fencing);
    writer.Key("waited_ms");
    writer.Number(record.waited_ms);
    writer.Key("at_ms");
    writer.Number(record.at_ms);
    writer.EndObject();
}

void WriteConsistency(JsonWriter &writer, const ConsistencyRecord &record) {
    writer.BeginObject();
    writer.Key("seq");
    writer.Number(record.seq);
    writer.Key("op");
    writer.String(record.op);
    writer.Key("key");
    writer.String(record.key);
    writer.Key("value");
    writer.String(record.value);
    writer.Key("leader");
    writer.String(record.leader);
    writer.Key("node");
    writer.String(record.node);
    writer.Key("revision");
    writer.Number(record.revision);
    writer.Key("epoch");
    writer.Number(record.epoch);
    writer.Key("acked");
    writer.BeginArray();
    for (const std::string &node : record.acked) {
        writer.String(node);
    }
    writer.EndArray();
    writer.Key("read_back");
    writer.Bool(record.read_back);
    writer.Key("read_from");
    writer.String(record.read_from);
    writer.Key("detail");
    writer.String(record.detail);
    writer.Key("elapsed_ms");
    writer.Number(record.elapsed_ms);
    writer.Key("at_ms");
    writer.Number(record.at_ms);
    writer.EndObject();
}

void WriteEvent(JsonWriter &writer, const EventRow &event) {
    writer.BeginObject();
    writer.Key("seq");
    writer.Number(event.seq);
    writer.Key("at_ms");
    writer.Number(event.at_ms);
    writer.Key("level");
    writer.String(event.level);
    writer.Key("category");
    writer.String(event.category);
    writer.Key("message");
    writer.String(event.message);
    writer.EndObject();
}

void WriteScenario(JsonWriter &writer, const ScenarioState &scenario) {
    writer.BeginObject();
    writer.Key("running");
    writer.Bool(scenario.running);
    writer.Key("phase");
    writer.String(scenario.phase);
    writer.Key("step_index");
    writer.Number(scenario.step_index);
    writer.Key("step_total");
    writer.Number(scenario.step_total);
    writer.Key("detail");
    writer.String(scenario.detail);
    writer.Key("started_ms");
    writer.Number(scenario.started_ms);
    writer.Key("finished_ms");
    writer.Number(scenario.finished_ms);
    writer.Key("steps");
    writer.BeginArray();
    for (const auto &step : scenario.steps) {
        writer.BeginObject();
        writer.Key("id");
        writer.String(step.id);
        writer.Key("title");
        writer.String(step.title);
        writer.Key("status");
        writer.String(step.status);
        writer.Key("detail");
        writer.String(step.detail);
        writer.Key("started_ms");
        writer.Number(step.started_ms);
        writer.Key("finished_ms");
        writer.Number(step.finished_ms);
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
}

/// @brief 全量快照 JSON。UI 每 500ms 拉一次。
std::string BuildSnapshotJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("demo");
    writer.String("05-distributed");
    writer.Key("now_ms");
    writer.Number(snapshot.now_ms);
    writer.Key("uptime_ms");
    writer.Number(snapshot.uptime_ms);
    writer.Key("http_port");
    writer.Number(static_cast<std::uint64_t>(snapshot.http_port));
    writer.Key("coordinator_port");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator_port));
    writer.Key("server_requests");
    writer.Number(snapshot.server_requests);
    writer.Key("server_connections");
    writer.Number(static_cast<std::uint64_t>(snapshot.server_connections));
    writer.Key("leader");
    writer.String(snapshot.leader);
    writer.Key("epoch");
    writer.Number(snapshot.epoch);

    writer.Key("nodes");
    writer.BeginArray();
    for (const NodeView &node : snapshot.nodes) {
        WriteNode(writer, node);
    }
    writer.EndArray();

    writer.Key("leases");
    writer.BeginArray();
    for (const LeaseRow &lease : snapshot.leases) {
        WriteLease(writer, lease);
    }
    writer.EndArray();

    writer.Key("locks");
    writer.BeginArray();
    for (const LockRow &lock : snapshot.locks) {
        WriteLock(writer, lock);
    }
    writer.EndArray();

    writer.Key("acquires");
    writer.BeginArray();
    for (const auto &record : snapshot.acquires) {
        WriteAcquire(writer, record);
    }
    writer.EndArray();

    writer.Key("consistency");
    writer.BeginArray();
    for (const ConsistencyRecord &record : snapshot.consistency) {
        WriteConsistency(writer, record);
    }
    writer.EndArray();

    writer.Key("events");
    writer.BeginArray();
    for (const EventRow &event : snapshot.events) {
        WriteEvent(writer, event);
    }
    writer.EndArray();

    writer.Key("scenario");
    WriteScenario(writer, snapshot.scenario);

    writer.Key("coordinator");
    writer.BeginObject();
    writer.Key("active_leases");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.active_leases));
    writer.Key("services");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.services));
    writer.Key("instances");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.instances));
    writer.Key("locks");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.locks));
    writer.Key("held_locks");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.held_locks));
    writer.Key("elections");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.elections));
    writer.Key("candidates");
    writer.Number(static_cast<std::uint64_t>(snapshot.coordinator.candidates));
    writer.Key("expired_total");
    writer.Number(snapshot.coordinator.expired_total);
    writer.Key("sweeps");
    writer.Number(snapshot.coordinator.sweeps);
    writer.EndObject();

    writer.Key("counters");
    writer.BeginObject();
    writer.Key("scenario_runs");
    writer.Number(snapshot.scenario_runs);
    writer.Key("failover_total");
    writer.Number(snapshot.failover_total);
    writer.Key("partition_total");
    writer.Number(snapshot.partition_total);
    writer.Key("lease_expiry_total");
    writer.Number(snapshot.lease_expiry_total);
    writer.Key("last_failover_ms");
    writer.Number(snapshot.last_failover_ms);
    writer.Key("last_partition_recovery_ms");
    writer.Number(snapshot.last_partition_recovery_ms);
    writer.Key("last_lease_expiry_ms");
    writer.Number(snapshot.last_lease_expiry_ms);
    writer.Key("last_read_your_write_ms");
    writer.Number(snapshot.last_read_your_write_ms);
    writer.Key("lock_grants");
    writer.Number(snapshot.lock_grants);
    writer.Key("lock_target");
    writer.Number(snapshot.lock_target);
    writer.Key("lock_conflicts");
    writer.Number(snapshot.lock_conflicts);
    writer.Key("snapshot_installs");
    writer.Number(snapshot.snapshot_installs);
    writer.Key("snapshot_bytes");
    writer.Number(snapshot.snapshot_bytes);
    writer.EndObject();

    writer.EndObject();
    return writer.Take();
}

std::string BuildTopologyJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("leader");
    writer.String(snapshot.leader);
    writer.Key("epoch");
    writer.Number(snapshot.epoch);
    writer.Key("now_ms");
    writer.Number(snapshot.now_ms);
    writer.Key("nodes");
    writer.BeginArray();
    for (const NodeView &node : snapshot.nodes) {
        WriteNode(writer, node);
    }
    writer.EndArray();
    writer.EndObject();
    return writer.Take();
}

std::string BuildLeasesJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("count");
    writer.Number(static_cast<std::uint64_t>(snapshot.leases.size()));
    writer.Key("leases");
    writer.BeginArray();
    for (const LeaseRow &lease : snapshot.leases) {
        WriteLease(writer, lease);
    }
    writer.EndArray();
    writer.EndObject();
    return writer.Take();
}

std::string BuildLocksJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("locks");
    writer.BeginArray();
    for (const LockRow &lock : snapshot.locks) {
        WriteLock(writer, lock);
    }
    writer.EndArray();
    writer.Key("acquires");
    writer.BeginArray();
    for (const auto &record : snapshot.acquires) {
        WriteAcquire(writer, record);
    }
    writer.EndArray();
    writer.Key("conflicts");
    writer.Number(snapshot.lock_conflicts);
    writer.Key("grants");
    writer.Number(snapshot.lock_grants);
    writer.EndObject();
    return writer.Take();
}

std::string BuildConsistencyJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("leader");
    writer.String(snapshot.leader);
    writer.Key("epoch");
    writer.Number(snapshot.epoch);
    writer.Key("records");
    writer.BeginArray();
    for (const ConsistencyRecord &record : snapshot.consistency) {
        WriteConsistency(writer, record);
    }
    writer.EndArray();
    writer.Key("snapshot_installs");
    writer.Number(snapshot.snapshot_installs);
    writer.Key("snapshot_bytes");
    writer.Number(snapshot.snapshot_bytes);
    writer.EndObject();
    return writer.Take();
}

std::string BuildEventsJson(const Cluster &cluster, std::size_t limit) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    const std::size_t begin =
        snapshot.events.size() > limit ? snapshot.events.size() - limit : 0;
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("events");
    writer.BeginArray();
    for (std::size_t i = begin; i < snapshot.events.size(); ++i) {
        WriteEvent(writer, snapshot.events[i]);
    }
    writer.EndArray();
    writer.EndObject();
    return writer.Take();
}

std::string BuildScenarioJson(const Cluster &cluster) {
    const ClusterSnapshot snapshot = cluster.Snapshot();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("scenario");
    WriteScenario(writer, snapshot.scenario);
    writer.Key("runs");
    writer.Number(snapshot.scenario_runs);
    writer.EndObject();
    return writer.Take();
}

/// @brief 取最近一条指定 op 的一致性记录，作为动作的返回值。
const ConsistencyRecord *LastConsistency(const ClusterSnapshot &snapshot,
                                        std::string_view op) {
    for (auto it = snapshot.consistency.rbegin();
         it != snapshot.consistency.rend(); ++it) {
        if (it->op == op) {
            return &*it;
        }
    }
    return nullptr;
}

std::string ActionOkJson(std::string_view action, std::string extra = {}) {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("action");
    writer.String(action);
    if (!extra.empty()) {
        writer.Key("detail");
        writer.String(extra);
    }
    writer.EndObject();
    return writer.Take();
}

// ---------------------------------------------------------------------------
// HTTP handler
// ---------------------------------------------------------------------------

http::Response HandleRoot(const http::Request & /*request*/) {
    return HtmlResponse(std::string(demo05::kDashboardHtml));
}

http::Response HandleHealthz(const http::Request & /*request*/) {
    g_requests.fetch_add(1, std::memory_order_relaxed);
    return JsonResponse(
        "{\"ok\":true,\"demo\":\"05-distributed\",\"port\":30305}");
}

http::Response HandleSnapshot(const http::Request & /*request*/,
                              const Cluster &cluster) {
    g_requests.fetch_add(1, std::memory_order_relaxed);
    return JsonResponse(BuildSnapshotJson(cluster));
}

http::Response HandleTopology(const http::Request & /*request*/,
                              const Cluster &cluster) {
    return JsonResponse(BuildTopologyJson(cluster));
}

http::Response HandleLeases(const http::Request & /*request*/,
                            const Cluster &cluster) {
    return JsonResponse(BuildLeasesJson(cluster));
}

http::Response HandleLocks(const http::Request & /*request*/,
                           const Cluster &cluster) {
    return JsonResponse(BuildLocksJson(cluster));
}

http::Response HandleConsistency(const http::Request & /*request*/,
                                 const Cluster &cluster) {
    return JsonResponse(BuildConsistencyJson(cluster));
}

http::Response HandleEvents(const http::Request &request,
                            const Cluster &cluster) {
    const int limit = QueryInt(request.query(), "limit", 100, 1, 600);
    return JsonResponse(BuildEventsJson(cluster, static_cast<std::size_t>(limit)));
}

http::Response HandleScenarioState(const http::Request & /*request*/,
                                   const Cluster &cluster) {
    return JsonResponse(BuildScenarioJson(cluster));
}

/// @brief 统一处理动作端点：解析公共参数、调用 Cluster、返回 JSON。
http::Response DispatchAction(const http::Request &request, Cluster &cluster,
                              std::string_view action) {
    const std::string node = QueryParam(request.query(), "node");
    const std::string key = QueryParam(request.query(), "key", demo05::kConsistencyKey);
    const std::string value = QueryParam(request.query(), "value");
    std::string error;

    if (action == "scenario") {
        if (!cluster.StartScenario(&error)) {
            return JsonResponse(ErrorJson("scenario-start-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson("scenario", "8 步场景已启动"));
    }
    if (action == "kill-leader") {
        std::string killed;
        if (!cluster.KillLeader(&killed, &error)) {
            return JsonResponse(ErrorJson("kill-leader-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson("kill-leader", "已 kill " + killed));
    }
    if (action == "restart") {
        if (node.empty()) {
            return JsonResponse(ErrorJson("missing-node", "需要 ?node=node-a"),
                                http::Status::BadRequest);
        }
        if (!cluster.RestartNode(node, &error)) {
            return JsonResponse(ErrorJson("restart-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson("restart", node + " 已重启"));
    }
    if (action == "partition") {
        if (node.empty()) {
            return JsonResponse(ErrorJson("missing-node", "需要 ?node=node-a"),
                                http::Status::BadRequest);
        }
        const bool on = QueryBool(request.query(), "on", true);
        if (!cluster.SetPartition(node, on, &error)) {
            return JsonResponse(ErrorJson("partition-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson(
            "partition", node + (on ? " 已断网" : " 已恢复网络")));
    }
    if (action == "lease") {
        if (node.empty()) {
            return JsonResponse(ErrorJson("missing-node", "需要 ?node=node-a"),
                                http::Status::BadRequest);
        }
        const bool paused = QueryBool(request.query(), "paused", true);
        if (!cluster.SetRenewPaused(node, paused, &error)) {
            return JsonResponse(ErrorJson("lease-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson(
            "lease", node + (paused ? " 暂停续约" : " 恢复续约")));
    }
    if (action == "lock") {
        const int rounds = QueryInt(request.query(), "rounds", 3, 1, 20);
        if (!cluster.RunLockRounds(rounds, &error)) {
            return JsonResponse(ErrorJson("lock-failed", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson(
            "lock", std::to_string(rounds) + " 轮锁竞争已启动"));
    }
    if (action == "write") {
        if (key.empty()) {
            return JsonResponse(ErrorJson("missing-key", "需要 ?key=..."),
                                http::Status::BadRequest);
        }
        if (value.empty()) {
            return JsonResponse(ErrorJson("missing-value", "需要 ?value=..."),
                                http::Status::BadRequest);
        }
        if (!cluster.WriteValue(key, value, &error)) {
            return JsonResponse(ErrorJson("write-failed", error),
                                http::Status::Conflict);
        }
        const ClusterSnapshot snapshot = cluster.Snapshot();
        const ConsistencyRecord *record = LastConsistency(snapshot, "write");
        JsonWriter writer;
        writer.BeginObject();
        writer.Key("ok");
        writer.Bool(true);
        writer.Key("action");
        writer.String("write");
        if (record != nullptr) {
            writer.Key("record");
            WriteConsistency(writer, *record);
        }
        writer.EndObject();
        return JsonResponse(writer.Take());
    }
    if (action == "read") {
        if (key.empty()) {
            return JsonResponse(ErrorJson("missing-key", "需要 ?key=..."),
                                http::Status::BadRequest);
        }
        if (!cluster.ReadValue(node, key, &error)) {
            return JsonResponse(ErrorJson("read-failed", error),
                                http::Status::NotFound);
        }
        const ClusterSnapshot snapshot = cluster.Snapshot();
        const ConsistencyRecord *record = LastConsistency(snapshot, "read");
        JsonWriter writer;
        writer.BeginObject();
        writer.Key("ok");
        writer.Bool(true);
        writer.Key("action");
        writer.String("read");
        if (record != nullptr) {
            writer.Key("record");
            WriteConsistency(writer, *record);
        }
        writer.EndObject();
        return JsonResponse(writer.Take());
    }
    if (action == "sync") {
        if (!cluster.SyncConsistency(&error)) {
            return JsonResponse(ErrorJson("sync-failed", error),
                                http::Status::Conflict);
        }
        const ClusterSnapshot snapshot = cluster.Snapshot();
        const ConsistencyRecord *record = LastConsistency(snapshot, "sync");
        JsonWriter writer;
        writer.BeginObject();
        writer.Key("ok");
        writer.Bool(true);
        writer.Key("action");
        writer.String("sync");
        if (record != nullptr) {
            writer.Key("record");
            WriteConsistency(writer, *record);
        }
        writer.EndObject();
        return JsonResponse(writer.Take());
    }
    if (action == "reset") {
        if (!cluster.ResetAsync(&error)) {
            return JsonResponse(ErrorJson("reset-busy", error),
                                http::Status::Conflict);
        }
        return JsonResponse(ActionOkJson("reset", "重置已开始，正在重建集群"));
    }
    return JsonResponse(ErrorJson("unknown-action", std::string(action)),
                        http::Status::NotFound);
}

http::Response HandleNotFound(const http::Request &request) {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("ok");
    writer.Bool(false);
    writer.Key("error");
    writer.String("not-found");
    writer.Key("path");
    writer.String(request.path());
    writer.Key("endpoints");
    writer.BeginArray();
    for (const char *path :
         {"/", "/healthz", "/api/snapshot", "/api/topology", "/api/leases",
          "/api/locks", "/api/consistency", "/api/events", "/api/scenario",
          "/api/actions/scenario", "/api/actions/kill-leader",
          "/api/actions/restart", "/api/actions/partition",
          "/api/actions/lease", "/api/actions/lock", "/api/actions/write",
          "/api/actions/read", "/api/actions/sync", "/api/reset"}) {
        writer.String(path);
    }
    writer.EndArray();
    writer.EndObject();
    return JsonResponse(writer.Take(), http::Status::NotFound);
}

/// @brief 统一异常兜底：任何 handler 抛异常都返回 JSON 500 并记录路径。
/// @details http::Server 自身会把 handler 异常降级成空体 500 并强制关连接，
///          排障时看不到路径/原因；demo 层先兜住，UI 也能显示错误 JSON。
template <typename Fn>
http::Response Guarded(const http::Request &request, Fn &&fn) {
    try {
        return fn();
    } catch (const std::exception &exc) {
        std::fprintf(stderr, "[demo05][http] %.*s exception: %s\n",
                     static_cast<int>(request.path().size()),
                     request.path().data(), exc.what());
        return JsonResponse(ErrorJson("internal-error", exc.what()),
                            http::Status::InternalError);
    } catch (...) {
        std::fprintf(stderr, "[demo05][http] %.*s unknown exception\n",
                     static_cast<int>(request.path().size()),
                     request.path().data());
        return JsonResponse(ErrorJson("internal-error", "unknown"),
                            http::Status::InternalError);
    }
}

/// @brief listener + Server 的持有者；listener 必须活到 accept fiber 退出。
struct HttpBundle {
    go2cpp::net::Socket::Ptr listener;
    std::shared_ptr<http::Server> server;
};

HttpBundle BuildHttpServer(std::uint16_t port, Cluster &cluster) {
    const auto listener = go2cpp::net::ListenTCP("0.0.0.0", port);
    if (!listener) {
        std::fprintf(stderr,
                     "[demo05] ListenTCP(0.0.0.0:%u) 失败：端口被占用或权限不足\n",
                     static_cast<unsigned>(port));
        return {};
    }
    auto server = std::make_shared<http::Server>(listener);
    const auto get = [](const char *path, auto handler) {
        return std::pair<const char *, std::function<http::Response(const http::Request &)>>{
            path, std::move(handler)};
    };
    (void)get;

    server->route(http::Method::Get, "/",
                  [](const http::Request &request) { return HandleRoot(request); });
    server->route(http::Method::Get, "/healthz",
                  [](const http::Request &request) { return HandleHealthz(request); });
    server->route(http::Method::Get, "/api/snapshot",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleSnapshot(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/topology",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleTopology(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/leases",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleLeases(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/locks",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleLocks(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/consistency",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleConsistency(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/events",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleEvents(request, cluster); });
                  });
    server->route(http::Method::Get, "/api/scenario",
                  [&cluster](const http::Request &request) {
                      return Guarded(request, [&] { return HandleScenarioState(request, cluster); });
                  });

    for (const char *action :
         {"scenario", "kill-leader", "restart", "partition", "lease", "lock",
          "write", "read", "sync"}) {
        const std::string action_copy = action;
        const auto handler = [&cluster, action_copy](const http::Request &request) {
            return Guarded(request, [&] { return DispatchAction(request, cluster, action_copy); });
        };
        server->route(http::Method::Post, "/api/actions/" + action_copy, handler);
        server->route(http::Method::Get, "/api/actions/" + action_copy, handler);
    }
    const auto reset_handler = [&cluster](const http::Request &request) {
        return DispatchAction(request, cluster, "reset");
    };
    server->route(http::Method::Post, "/api/reset", reset_handler);
    server->route(http::Method::Get, "/api/reset", reset_handler);

    server->set_fallback(HandleNotFound);
    return HttpBundle{listener, std::move(server)};
}

/// @brief 信号处理器：只置停止位（async-signal-safe）。
void OnSignal(int /*signal*/) {
    g_stop.store(true, std::memory_order_release);
}

void PrintUsage(const char *argv0) {
    std::fprintf(stderr,
                 "用法: %s [--port 30305] [--nodes 5] [--verbose]\n"
                 "  --port    业务 HTTP 端口（默认 30305）\n"
                 "  --nodes   逻辑节点数 3..5（默认 5）\n"
                 "  --verbose 把每个动作打到 stderr\n",
                 argv0);
}

} // namespace

int main(int argc, char **argv) {
    std::uint16_t http_port = demo05::kHttpPort;
    int node_count = demo05::kDefaultNodeCount;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            const long value = std::strtol(argv[++i], nullptr, 10);
            if (value > 0 && value <= 65535) {
                http_port = static_cast<std::uint16_t>(value);
            }
        } else if (std::strcmp(argv[i], "--nodes") == 0 && i + 1 < argc) {
            const long value = std::strtol(argv[++i], nullptr, 10);
            if (value >= 3 && value <= 5) {
                node_count = static_cast<int>(value);
            } else {
                std::fprintf(stderr, "[demo05] --nodes 必须在 [3, 5]\n");
                return 2;
            }
        } else if (std::strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (std::strcmp(argv[i], "--help") == 0 ||
                   std::strcmp(argv[i], "-h") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "[demo05] 未知参数: %s\n", argv[i]);
            PrintUsage(argv[0]);
            return 2;
        }
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    std::signal(SIGPIPE, SIG_IGN);

    demo05::ClusterOptions options;
    options.node_count = node_count;
    options.verbose = verbose;
    Cluster cluster(options);
    std::string error;
    if (!cluster.Start(&error)) {
        std::fprintf(stderr, "[demo05] 集群启动失败: %s\n", error.c_str());
        return 1;
    }
    std::fprintf(stderr,
                 "[demo05] cluster ready: nodes=%d coordinator=127.0.0.1:%u\n",
                 node_count, static_cast<unsigned>(cluster.coordinator_port()));

    // HTTP 服务与节点线程是两套并发模型：
    // - 节点线程是普通 std::thread（有阻塞 socket 调用，不能放进 fiber）；
    // - HTTP 是 IOManager 的 fiber（accept + 每连接一个 G，与 demo01 一致）。
    go2cpp::SchedulerConfig scheduler_config;
    scheduler_config.processor_count = 4;
    scheduler_config.min_workers = 4;
    scheduler_config.max_workers = 8;
    scheduler_config.collect_metrics = false;
    go2cpp::io::IOManager io(scheduler_config);
    if (!io.Start()) {
        std::fprintf(stderr, "[demo05] IOManager::Start 失败\n");
        cluster.Stop();
        return 1;
    }

    HttpBundle bundle = BuildHttpServer(http_port, cluster);
    if (!bundle.server) {
        io.Shutdown();
        cluster.Stop();
        return 1;
    }
    io.Go([&io, listener = bundle.listener, server = bundle.server] {
        while (!g_stop.load(std::memory_order_acquire)) {
            auto connection = listener->accept(std::chrono::milliseconds(200));
            if (!connection) {
                continue;
            }
            io.Go([server, connection = std::move(connection)]() mutable {
                server->serve_connection(std::move(connection), 100);
            });
        }
    });

    std::fprintf(stderr,
                 "[demo05] UI: http://127.0.0.1:%u/  (公网前缀 /demo/05/)\n",
                 static_cast<unsigned>(http_port));
    std::fprintf(stderr, "[demo05] ready (pid=%ld)\n", static_cast<long>(::getpid()));
    std::fflush(stderr);

    while (!g_stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(100ms);
    }
    std::fprintf(stderr, "[demo05] shutting down...\n");
    io.Shutdown();
    cluster.Stop();
    std::fprintf(stderr, "[demo05] stopped\n");
    return 0;
}
