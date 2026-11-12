/**
 * @file tests/distributed/a2_distributed.hpp
 * @brief distributed 模块 A2 测试增强：大数据压测、随机压力、三场景、混合、变异靶子。
 *
 * ## 覆盖（与 A2 任务书一一对应）
 *
 * 1. **大数据压测** `RunBigData`：
 *    - `RunBigDataTrace`：10 万条三跳链路（30 万次 span 传播），走真实的
 *      `TraceContext::CreateRoot/ChildSpan/ToHeader/TryParseHeader` +
 *      `InjectTrace/ExtractTrace`，逐跳校验 trace 不变、parent 指向上游 span；
 *    - `RunBigDataRegistry`：10 万次服务注册/续约/查询/释放（`Coordinator`
 *      直接路径，与 `ServiceRegistry` 共用 ICoordinator 实现），校验幂等续约
 *      租约编号不变、Lookup 不返回过期/重复实例；
 *    - `RunBigDataConsistency`：一致性哈希环 10 万次 `Get`（节点集合合法），
 *      摘除 1/16 节点后同一批 key 再 10 万次，校验迁移只发生在被摘除节点
 *      负责的 key 上，且迁移比例接近 1/N（<15%）。
 * 2. **随机压力** `RunRandom`：固定种子 10 万步随机操作（注册/续约/释放/
 *    查询/抢锁/解锁/加入选举/退出选举/清扫/错误 owner 反例），每 200 步做
 *    一次全量不变量检查，并在 25%/50%/75% 处做一次「确定过期」探测。
 * 3. **三场景**：
 *    ① `ScenarioTracePropagation`：A→B→C 三跳传播 + 4 线程并发布头隔离 +
 *       8 类畸形 header 拒绝；
 *    ② `ScenarioConsistentHashRouting`：服务发现结果构建哈希环，2 万 key
 *       路由、实例下线后重平衡，校验 key 稳定性与迁移比例；
 *    ③ `ScenarioServiceDiscovery`：本地协调者 + TCP 客户端双入口，实例主动
 *       下线/崩溃过期/owner 替换，校验两入口视图一致（consistency）。
 * 4. **混合** `RunMixed`：4 个并发 worker（TCP）+ 慢节点（持锁不续约）+
 *    断连重连（断连不撤销租约）+ 部分失败（指向已停止服务端），校验 fencing
 *    全局唯一、锁互斥、过期回收、失败不崩溃。
 *
 * ## 变异靶子（用于变异测试，改坏实现后这些断言必须变红）
 *
 * - trace 畸形 header 拒绝：`TryParseHeader` 的 span 全 0 校验（trace.hpp）；
 * - fencing 单调：锁授予 token 必须严格递增（coordinator.cpp）；
 * - 服务发现过期剔除：`LookupService` 过滤 TTL 过期实例（coordinator.cpp）。
 *
 * ## 规模控制
 *
 * `GO2CPP_TEST_SCALE` 为整数百分比（默认 100，范围 1..1000），线性缩放
 * 各用例的条数；随机种子默认固定（`GO2CPP_TEST_SEED` 可覆盖，便于复现）。
 *
 * ## 运行
 *
 * 本文件不定义 main：由 `tests/distributed/test_scenarios.cpp` 的 main 调用
 * `RunDistributedA2Tests()`（最小改动挂到已有可执行目标）。单用例目标
 * ≤60s，实测见各用例打印的耗时。
 */

#pragma once

#include "go2cpp/container/consistent_hash.hpp"
#include "go2cpp/distributed/coordinator.hpp"
#include "go2cpp/distributed/election.hpp"
#include "go2cpp/distributed/lock.hpp"
#include "go2cpp/distributed/registry.hpp"
#include "go2cpp/distributed/trace.hpp"
#include "go2cpp/distributed/transport.hpp"

#include "distributed_test_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// ===========================================================================
// 链接适配桩：container::Map 的默认 hash
//
// `container::Map(replicas, hash)` 的构造函数体内有「hash 为空时用
// hash::Crc32::ChecksumIEEE」的分支。即使本测试的每个环都显式注入
// Fnv1a32，该分支仍会在链接期产生对 go2cpp::hash::Crc32::ChecksumIEEE 的
// 未定义引用；而 go2cpp_distributed_scenarios_test 只链接 go2cpp_distributed
// （不链接 go2cpp_hash 目标，见 cmake/Go2CppDistributed.cmake），链接器不会
// 通过间接 DSO 解析该符号，于是报「DSO missing from command line」。
//
// 这里提供 IEEE CRC-32 的正确实现作为兜底：正常路径不会执行它（所有环都
// 注入 Fnv1a32）；若目标链接了 go2cpp_hash，动态库里的同名符号会在运行时
// 覆盖本定义。不改实现、不改 CMake。
// ===========================================================================
namespace go2cpp {
namespace hash {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak))
#endif
std::uint32_t Crc32::ChecksumIEEE(ByteSpan data) noexcept {
    static const std::array<std::uint32_t, 256> kTable = [] {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t index = 0; index < 256; ++index) {
            std::uint32_t value = index;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value & 1U) != 0 ? (0xEDB88320U ^ (value >> 1)) : (value >> 1);
            }
            table[index] = value;
        }
        return table;
    }();
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < data.size(); ++index) {
        crc = kTable[(crc ^ data[index]) & 0xFFU] ^ (crc >> 8);
    }
    return ~crc;
}

}  // namespace hash
}  // namespace go2cpp

namespace go2cpp::distributed::a2 {

using namespace std::chrono_literals;

// ===========================================================================
// 规模 / 种子 / 日志 / 计时
// ===========================================================================

/// 默认随机种子：固定值，失败可复现。
constexpr std::uint64_t kDefaultSeed = 0xA2D15731D15731ULL;
/// 硬约束：单个用例 ≤60 s（本测试实测远低于该值，仅打印耗时供核对）。
constexpr double kCaseBudgetSeconds = 60.0;

/// 读取 `GO2CPP_TEST_SCALE`（整数百分比，默认 100，范围 1..1000）。
inline int ScalePercent() {
    static const int percent = [] {
        const char* raw = std::getenv("GO2CPP_TEST_SCALE");
        if (raw == nullptr || *raw == '\0') {
            return 100;
        }
        char* end = nullptr;
        const long parsed = std::strtol(raw, &end, 10);
        if (end == raw || parsed <= 0) {
            return 100;
        }
        return static_cast<int>(std::min<long>(parsed, 1000));
    }();
    return percent;
}

/// 按 scale 缩放条数；下限 1，避免极小时出现空循环。
inline std::size_t Scaled(std::size_t base) {
    const std::size_t scaled = base * static_cast<std::size_t>(ScalePercent()) / 100;
    return scaled == 0 ? 1 : scaled;
}

/// 读取 `GO2CPP_TEST_SEED`（默认固定种子；非法值按默认）。
inline std::uint64_t TestSeed() {
    static const std::uint64_t seed = [] {
        const char* raw = std::getenv("GO2CPP_TEST_SEED");
        if (raw == nullptr || *raw == '\0') {
            return kDefaultSeed;
        }
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(raw, &end, 0);
        if (end == raw) {
            return kDefaultSeed;
        }
        return static_cast<std::uint64_t>(parsed);
    }();
    return seed;
}

/// A2 专用日志（带 `[A2]` 前缀，便于 CI 过滤）。
inline void A2Log(const std::string& message) {
    std::printf("[A2] %s\n", message.c_str());
    std::fflush(stdout);
}

/// 用例计时器：打印实际耗时，并与 60s 预算比较（超预算只告警，不失败）。
class CaseWatch final {
public:
    CaseWatch() : m_begin(std::chrono::steady_clock::now()) {}

    double Seconds() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_begin)
            .count();
    }

    void Report(const char* name) const {
        const double seconds = Seconds();
        std::printf("[A2] %-28s 耗时 %.3fs%s\n", name, seconds,
                    seconds > kCaseBudgetSeconds ? "（超过 60s 预算！）" : "");
        std::fflush(stdout);
    }

private:
    std::chrono::steady_clock::time_point m_begin;
};

/// 进程级 A2 操作计数（压测项累加，final 汇总打印）。
inline std::atomic<long>& OperationCounter() {
    static std::atomic<long> counter{0};
    return counter;
}

/// 记录失败前是否已出现新失败：返回 true 表示可以继续循环。
inline bool NoNewFailure(int baseline) {
    return go2cpp_tests::g_failures.load(std::memory_order_relaxed) == baseline;
}

// ===========================================================================
// 一致性哈希：测试侧注入 FNV-1a，避免依赖 go2cpp_hash 的链接符号
// ===========================================================================

/// FNV-1a 32 位哈希（`container::Map` 的 Hash 注入点，纯内联无外部依赖）。
struct Fnv1a32 final {
    std::uint32_t operator()(std::string_view text) const noexcept {
        std::uint32_t value = 2166136261U;
        for (const char character : text) {
            value ^= static_cast<std::uint32_t>(
                static_cast<unsigned char>(character));
            value *= 16777619U;
        }
        return value;
    }
};

// ===========================================================================
// 1. 大数据压测
// ===========================================================================

/// trace 真实路径压测：10 万条三跳链路，逐跳经 header map 传播。
void RunBigDataTrace() {
    go2cpp_tests::announce("a2.bigdata.trace");
    CaseWatch watch;
    const std::size_t chains = Scaled(100000);
    const int baseline = go2cpp_tests::g_failures.load();
    std::size_t hops = 0;

    for (std::size_t chain = 0; chain < chains; ++chain) {
        TraceContext root = TraceContext::CreateRoot();
        if (!NoNewFailure(baseline)) {
            break;
        }
        if (!root.IsValid()) {
            GO2CPP_CHECK(root.IsValid());
            break;
        }
        std::map<std::string, std::string> headers;
        TraceContext current = root;
        for (int hop = 0; hop < 3; ++hop) {
            InjectTrace(headers, current);
            const auto it = headers.find(std::string(kTraceHeader));
            if (it == headers.end() || it->second.size() != 72) {
                GO2CPP_CHECK(it != headers.end());
                GO2CPP_CHECK(it != headers.end() && it->second.size() == 72);
                break;
            }
            TraceContext extracted;
            if (!ExtractTrace(headers, &extracted)) {
                GO2CPP_CHECK(ExtractTrace(headers, &extracted));
                break;
            }
            if (!(extracted.trace == current.trace) ||
                !(extracted.span == current.span) ||
                !(extracted.parent == current.parent)) {
                GO2CPP_CHECK(extracted.trace == current.trace);
                GO2CPP_CHECK(extracted.span == current.span);
                GO2CPP_CHECK(extracted.parent == current.parent);
                break;
            }
            const TraceContext child = extracted.ChildSpan();
            if (!(child.trace == root.trace) || !(child.parent == extracted.span) ||
                child.span == extracted.span) {
                GO2CPP_CHECK(child.trace == root.trace);
                GO2CPP_CHECK(child.parent == extracted.span);
                GO2CPP_CHECK(child.span != extracted.span);
                break;
            }
            current = child;
            ++hops;
        }
    }
    OperationCounter().fetch_add(static_cast<long>(hops));
    A2Log("bigdata.trace: 链路=" + std::to_string(chains) +
          " 传播跳数=" + std::to_string(hops));
    watch.Report("bigdata.trace");
}

/// registry 真实路径压测：10 万次注册/续约/查询/释放。
void RunBigDataRegistry() {
    go2cpp_tests::announce("a2.bigdata.registry");
    CaseWatch watch;
    CoordinatorOptions options;
    options.sweep_interval = Duration(1000);
    options.min_ttl = Duration(10);
    options.max_ttl = Duration(60000);
    Coordinator coordinator(options);

    constexpr int kServices = 16;
    constexpr int kInstancesPerService = 4;
    constexpr int kSlots = kServices * kInstancesPerService;

    struct Slot {
        std::string service;
        std::string instance;
        std::string owner;
        LeaseId lease{kInvalidLease};
    };
    std::vector<Slot> slots(kSlots);
    for (int index = 0; index < kSlots; ++index) {
        Slot& slot = slots[static_cast<std::size_t>(index)];
        slot.service = "svc-" + std::to_string(index / kInstancesPerService);
        slot.instance = "inst-" + std::to_string(index);
        slot.owner = slot.instance;
    }

    test::Rng rng(TestSeed() ^ 0x9E3779B97F4A7C15ULL);
    const long operations = static_cast<long>(Scaled(100000));
    const int baseline = go2cpp_tests::g_failures.load();
    long completed = 0;

    for (long step = 0; step < operations; ++step) {
        ++completed;  // 计入本轮（continue 分支也算一次操作）
        Slot& slot = slots[static_cast<std::size_t>(rng.Below(kSlots))];
        const int action = static_cast<int>(rng.Below(5));
        if (action == 0) {
            // 注册：同一 owner 幂等续约，租约编号必须保持不变。
            ServiceRegistration registration;
            registration.service = slot.service;
            registration.instance = slot.instance;
            registration.endpoint = "10.30.0.1:9000";
            registration.owner = slot.owner;
            registration.ttl = Duration(60000);
            const auto result = coordinator.RegisterService(registration);
            if (!result.ok()) {
                GO2CPP_CHECK(result.ok());
                break;
            }
            if (slot.lease != kInvalidLease) {
                GO2CPP_CHECK(result.value.id == slot.lease);
                GO2CPP_CHECK(result.value.kind == LeaseKind::kService);
            } else {
                slot.lease = result.value.id;
                GO2CPP_CHECK(slot.lease != kInvalidLease);
            }
            GO2CPP_CHECK(result.value.remaining > Duration::zero());
        } else if (action == 1) {
            if (slot.lease == kInvalidLease) {
                continue;
            }
            const auto result = coordinator.RenewLease(slot.lease, slot.owner);
            if (!result.ok()) {
                GO2CPP_CHECK(result.ok());
                break;
            }
            GO2CPP_CHECK(result.value.remaining > Duration::zero());
        } else if (action == 2) {
            const auto instances = coordinator.LookupService(slot.service);
            GO2CPP_CHECK(instances.size() <= kInstancesPerService);
            std::set<std::string> seen;
            for (const ServiceInstance& instance : instances) {
                GO2CPP_CHECK(instance.remaining > Duration::zero());
                GO2CPP_CHECK(instance.lease != kInvalidLease);
                GO2CPP_CHECK(seen.insert(instance.instance).second);
                GO2CPP_CHECK(instance.instance.rfind("inst-", 0) == 0);
            }
        } else if (action == 3) {
            if (slot.lease == kInvalidLease) {
                continue;
            }
            const auto outcome = coordinator.ReleaseLease(slot.lease, slot.owner);
            if (!outcome.ok()) {
                GO2CPP_CHECK(outcome.ok());
                break;
            }
            slot.lease = kInvalidLease;
        } else {
            // 清扫必须无异常且不改变未过期租约。
            const std::size_t removed = coordinator.SweepExpired();
            GO2CPP_CHECK(removed == 0);
        }
        if (!NoNewFailure(baseline)) {
            break;
        }
    }
    OperationCounter().fetch_add(completed);
    const CoordinatorStats stats = coordinator.Stats();
    A2Log("bigdata.registry: 操作=" + std::to_string(completed) +
          " services=" + std::to_string(stats.services) +
          " instances=" + std::to_string(stats.instances));
    watch.Report("bigdata.registry");
}

/// consistency 真实路径压测：一致性哈希环 2×10 万次路由 + 节点摘除迁移。
void RunBigDataConsistency() {
    go2cpp_tests::announce("a2.bigdata.consistency");
    CaseWatch watch;
    constexpr std::size_t kNodes = 16;
    constexpr std::size_t kKeys = 20000;
    constexpr std::size_t kReplicas = 50;

    std::vector<std::string> nodes;
    nodes.reserve(kNodes);
    for (std::size_t index = 0; index < kNodes; ++index) {
        nodes.push_back("peer-" + std::to_string(index));
    }
    container::Map ring(kReplicas, Fnv1a32{});
    for (const std::string& node : nodes) {
        ring.Add({node});
    }
    GO2CPP_CHECK(ring.Size() == kNodes * kReplicas);

    // 幂等 Add：重复加入不改变环大小。
    const std::size_t size_before = ring.Size();
    ring.Add({nodes.front()});
    GO2CPP_CHECK(ring.Size() == size_before);

    const std::unordered_set<std::string> node_set(nodes.begin(), nodes.end());
    std::vector<std::uint8_t> owner_of(kKeys, 0xFF);
    std::vector<std::string> keys;
    keys.reserve(kKeys);
    for (std::size_t index = 0; index < kKeys; ++index) {
        keys.push_back("request-key-" + std::to_string(index));
    }

    const std::size_t probes = Scaled(100000);
    std::size_t routed = 0;
    for (std::size_t probe = 0; probe < probes; ++probe) {
        const std::size_t index = probe % kKeys;
        const std::string owner = ring.Get(keys[index]);
        if (node_set.count(owner) != 1) {
            GO2CPP_CHECK(node_set.count(owner) == 1);
            break;
        }
        const std::uint8_t owner_index = static_cast<std::uint8_t>(
            static_cast<std::size_t>(std::stoul(owner.substr(5))));
        if (owner_of[index] == 0xFF) {
            owner_of[index] = owner_index;
        } else if (owner_of[index] != owner_index) {
            // 同一 key 在同一环上必须稳定映射到同一节点。
            GO2CPP_CHECK(owner_of[index] == owner_index);
            break;
        }
        ++routed;
    }
    // 被摘除节点：重建环（groupcache 的成员变更就是整体替换，不原地删）。
    std::vector<std::string> remaining(nodes.begin() + 1, nodes.end());
    container::Map rebalanced(kReplicas, Fnv1a32{});
    for (const std::string& node : remaining) {
        rebalanced.Add({node});
    }
    const std::unordered_set<std::string> remaining_set(remaining.begin(), remaining.end());

    const std::size_t rebalance_probes = Scaled(100000);
    std::size_t changed = 0;
    std::size_t checked = 0;
    for (std::size_t probe = 0; probe < rebalance_probes; ++probe) {
        const std::size_t index = probe % kKeys;
        const std::string owner = rebalanced.Get(keys[index]);
        if (remaining_set.count(owner) != 1) {
            GO2CPP_CHECK(remaining_set.count(owner) == 1);
            break;
        }
        if (owner_of[index] == 0xFF) {
            GO2CPP_CHECK(owner_of[index] != 0xFF);
            break;
        }
        if (owner == nodes.front()) {
            GO2CPP_CHECK(owner != nodes.front());
            break;
        }
        const std::uint8_t owner_index = static_cast<std::uint8_t>(
            static_cast<std::size_t>(std::stoul(owner.substr(5))));
        if (owner_index != owner_of[index]) {
            // 迁移只允许发生在原先由被摘除节点负责的 key 上。
            if (owner_of[index] != 0) {
                GO2CPP_CHECK(owner_of[index] == 0);
                break;
            }
            ++changed;
        }
        ++checked;
    }
    if (checked > 0) {
        const double migrated = static_cast<double>(changed) / static_cast<double>(checked);
        // 理论迁移比例 1/16 = 6.25%；给 2.5 倍余量（避免哈希方差误报）。
        GO2CPP_CHECK(migrated < 0.15);
        A2Log("bigdata.consistency: 路由=" + std::to_string(routed) +
              " 摘除后路由=" + std::to_string(checked) +
              " 迁移比例=" + std::to_string(migrated));
    }
    // 空环：返回空串（调用方据此回退），不崩溃。
    container::Map empty_ring(kReplicas, Fnv1a32{});
    GO2CPP_CHECK(empty_ring.Get("anything").empty());
    GO2CPP_CHECK(empty_ring.Size() == 0);
    OperationCounter().fetch_add(static_cast<long>(routed + checked));
    watch.Report("bigdata.consistency");
}

/// 1. 大数据压测入口（三个真实路径合计 ≥10 万次操作）。
void RunBigData() {
    go2cpp_tests::announce("a2.bigdata");
    const CaseWatch watch;
    RunBigDataTrace();
    RunBigDataRegistry();
    RunBigDataConsistency();
    A2Log("bigdata 合计操作=" + std::to_string(OperationCounter().load()));
    watch.Report("bigdata.total");
}

// ===========================================================================
// 2. 随机压测（固定种子，10 万步）
// ===========================================================================

namespace random_stress {

/// 模型里记录的租约类别与归属（用于契约校验，不参与实现判断）。
struct LeaseRecord {
    LeaseKind kind{LeaseKind::kService};
    std::string name;
    std::string instance;
    std::string owner;
};

/// 服务槽位：固定 (service, instance, owner)，避免随机序列破坏幂等语义。
struct Slot {
    std::string service;
    std::string instance;
    std::string owner;
};

/**
 * @brief 随机操作序列 + 不变量检查。
 *
 * @param steps [in] 随机步数（由 `GO2CPP_TEST_SCALE` 缩放）。
 *
 * ## 定位
 * 属性测试：不验证具体返回值，只验证「任何随机操作序列之后四条全局
 * 不变量仍成立」。实现改动破坏幂等、fencing 单调或过期过滤时这里必红。
 *
 * ## 步骤
 * step1. 构造固定槽位与随机操作池；
 * step2. 每步随机执行 15 类操作之一，并在成功路径更新模型；
 * step3. 每 200 步全量检查服务/锁/选举不变量；
 * step4. 25%/50%/75% 处做一次「确定过期」探测（sleep 超过 TTL）。
 */
void RunRandom(std::size_t steps) {
    go2cpp_tests::announce("a2.random");
    CaseWatch watch;
    CoordinatorOptions options;
    options.sweep_interval = Duration(5);
    options.min_ttl = Duration(2);
    options.max_ttl = Duration(60000);
    Coordinator coordinator(options);
    test::Rng rng(TestSeed());

    constexpr int kServices = 8;
    constexpr int kInstances = 4;
    std::vector<Slot> slots;
    for (int service = 0; service < kServices; ++service) {
        for (int instance = 0; instance < kInstances; ++instance) {
            Slot slot;
            slot.service = "svc-" + std::to_string(service);
            slot.instance = "inst-" + std::to_string(service) + "-" +
                            std::to_string(instance);
            slot.owner = "owner-" + std::to_string(service);
            slots.push_back(std::move(slot));
        }
    }
    std::vector<std::string> lock_keys;
    for (int index = 0; index < 8; ++index) {
        lock_keys.push_back("lock-" + std::to_string(index));
    }
    std::vector<std::string> elections;
    for (int index = 0; index < 4; ++index) {
        elections.push_back("election-" + std::to_string(index));
    }
    std::vector<std::vector<std::string>> candidates(elections.size());
    for (std::size_t index = 0; index < elections.size(); ++index) {
        for (int node = 0; node < 3; ++node) {
            candidates[index].push_back("node-" + std::to_string(node));
        }
    }

    std::unordered_map<LeaseId, LeaseRecord> leases;
    std::vector<LeaseId> service_slot_lease(slots.size(), kInvalidLease);
    std::map<std::string, std::uint64_t> max_fencing;
    std::map<std::string, std::uint64_t> max_epoch;
    const int baseline = go2cpp_tests::g_failures.load();
    std::size_t completed = 0;

    auto random_lease = [&]() -> std::optional<LeaseId> {
        if (leases.empty()) {
            return std::nullopt;
        }
        auto it = leases.begin();
        std::advance(it, static_cast<long>(rng.Below(leases.size())));
        return it->first;
    };

    // 从模型移除租约；服务租约同时清空槽位（重新注册会拿新编号）。
    auto erase_lease = [&](LeaseId lease) {
        const auto record_it = leases.find(lease);
        if (record_it != leases.end() &&
            record_it->second.kind == LeaseKind::kService) {
            for (LeaseId& slot_lease : service_slot_lease) {
                if (slot_lease == lease) {
                    slot_lease = kInvalidLease;
                }
            }
        }
        leases.erase(lease);
    };

    auto check_all_invariants = [&] {
        for (const Slot& slot : slots) {
            const auto instances = coordinator.LookupService(slot.service);
            std::set<std::string> seen;
            for (const ServiceInstance& instance : instances) {
                GO2CPP_CHECK(instance.remaining > Duration::zero());
                GO2CPP_CHECK(instance.lease != kInvalidLease);
                GO2CPP_CHECK(seen.insert(instance.instance).second);
            }
        }
        for (const LockInfo& info : coordinator.ListLocks()) {
            GO2CPP_CHECK(info.remaining > Duration::zero());
            GO2CPP_CHECK(info.fencing > 0);
            GO2CPP_CHECK(info.held);
            const auto it = max_fencing.find(info.key);
            GO2CPP_CHECK(it != max_fencing.end());
            if (it != max_fencing.end()) {
                GO2CPP_CHECK(info.fencing <= it->second);
            }
        }
        for (const std::string& name : coordinator.ListElections()) {
            const ElectionState state = coordinator.QueryElection(name);
            if (!state.leader.empty()) {
                GO2CPP_CHECK(!state.candidates.empty());
                if (!state.candidates.empty()) {
                    GO2CPP_CHECK(state.candidates.front().node == state.leader);
                }
            }
            for (const CandidateInfo& candidate : state.candidates) {
                GO2CPP_CHECK(candidate.remaining > Duration::zero());
            }
        }
    };

    auto probe_expiry = [&](int probe_index) {
        ServiceRegistration registration;
        registration.service = "expiry-probe";
        registration.instance = "probe-" + std::to_string(probe_index);
        registration.endpoint = "10.31.0.1:9000";
        registration.owner = registration.instance;
        registration.ttl = Duration(30);
        const auto result = coordinator.RegisterService(registration);
        GO2CPP_CHECK(result.ok());
        if (!result.ok()) {
            return;
        }
        test::SleepMs(80);
        const auto renewed = coordinator.RenewLease(result.value.id, registration.owner);
        // 过期后必须拒绝（清扫是否已删除记录决定 kExpired 还是 kNotFound）。
        GO2CPP_CHECK(!renewed.ok());
        GO2CPP_CHECK(renewed.status == Status::kExpired ||
                     renewed.status == Status::kNotFound);
        const auto instances = coordinator.LookupService(registration.service);
        for (const ServiceInstance& instance : instances) {
            GO2CPP_CHECK(instance.instance != registration.instance);
        }
        const auto released = coordinator.ReleaseLease(result.value.id, registration.owner);
        GO2CPP_CHECK(released.ok() || released.status == Status::kNotFound);
    };

    for (std::size_t step = 0; step < steps; ++step) {
        ++completed;  // 计入本轮（continue 分支也算一次操作）
        const int action = static_cast<int>(rng.Below(15));
        if (action == 0) {
            // 注册/幂等续约。
            const std::size_t slot_index =
                static_cast<std::size_t>(rng.Below(slots.size()));
            const Slot& slot = slots[slot_index];
            ServiceRegistration registration;
            registration.service = slot.service;
            registration.instance = slot.instance;
            registration.endpoint = "10.32.0.1:9000";
            registration.owner = slot.owner;
            registration.ttl = Duration(5000);
            const auto result = coordinator.RegisterService(registration);
            if (!result.ok()) {
                GO2CPP_CHECK(result.ok());
                break;
            }
            if (service_slot_lease[slot_index] != kInvalidLease) {
                GO2CPP_CHECK(result.value.id == service_slot_lease[slot_index]);
            } else {
                service_slot_lease[slot_index] = result.value.id;
                leases[result.value.id] =
                    LeaseRecord{LeaseKind::kService, slot.service, slot.instance, slot.owner};
            }
            GO2CPP_CHECK(result.value.remaining > Duration::zero());
        } else if (action == 1) {
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto result = coordinator.RenewLease(*lease, record.owner);
            if (result.ok()) {
                GO2CPP_CHECK(result.value.remaining > Duration::zero());
            } else {
                GO2CPP_CHECK(result.status == Status::kExpired ||
                             result.status == Status::kNotFound);
                erase_lease(*lease);
            }
        } else if (action == 2) {
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto outcome = coordinator.ReleaseLease(*lease, record.owner);
            GO2CPP_CHECK(outcome.ok() || outcome.status == Status::kNotFound);
            erase_lease(*lease);
        } else if (action == 3) {
            // 错误 owner：必须拒绝，且不改变状态。
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto outcome = coordinator.ReleaseLease(*lease, record.owner + "-wrong");
            GO2CPP_CHECK(outcome.status == Status::kNotOwner ||
                         outcome.status == Status::kNotFound ||
                         outcome.status == Status::kExpired);
            if (record.kind == LeaseKind::kService) {
                const auto instances = coordinator.LookupService(record.name);
                for (const ServiceInstance& item : instances) {
                    if (item.instance == record.instance) {
                        // 错误 owner 的释放被拒绝：持有关系必须保持原样。
                        GO2CPP_CHECK(item.lease == *lease);
                    }
                }
            }
        } else if (action == 4) {
            const std::string service = "svc-" + std::to_string(rng.Below(kServices));
            const auto instances = coordinator.LookupService(service);
            std::set<std::string> seen;
            for (const ServiceInstance& instance : instances) {
                GO2CPP_CHECK(instance.remaining > Duration::zero());
                GO2CPP_CHECK(instance.instance.rfind("inst-", 0) == 0);
                GO2CPP_CHECK(seen.insert(instance.instance).second);
            }
        } else if (action == 5) {
            const auto services = coordinator.ListServices();
            for (std::size_t index = 0; index < services.size(); ++index) {
                GO2CPP_CHECK(!services[index].empty());
                if (index > 0) {
                    GO2CPP_CHECK(services[index - 1] < services[index]);
                }
            }
        } else if (action == 6) {
            // 抢锁：fencing 必须严格单调。
            const std::string& key =
                lock_keys[static_cast<std::size_t>(rng.Below(lock_keys.size()))];
            const std::string owner = "worker-" + std::to_string(rng.Below(4));
            const auto result = coordinator.AcquireLock(key, owner, Duration(5000));
            if (result.ok()) {
                const std::uint64_t previous = max_fencing.count(key) == 0
                                                   ? 0
                                                   : max_fencing[key];
                GO2CPP_CHECK(result.value.fencing > previous);
                max_fencing[key] = result.value.fencing;
                leases[result.value.id] =
                    LeaseRecord{LeaseKind::kLock, key, "", owner};
            } else {
                GO2CPP_CHECK(result.status == Status::kConflict);
                GO2CPP_CHECK(coordinator.QueryLock(key).has_value());
            }
        } else if (action == 7) {
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto outcome = coordinator.ReleaseLease(*lease, record.owner);
            GO2CPP_CHECK(outcome.ok() || outcome.status == Status::kNotFound);
            erase_lease(*lease);
        } else if (action == 8) {
            const std::string& key =
                lock_keys[static_cast<std::size_t>(rng.Below(lock_keys.size()))];
            const auto info = coordinator.QueryLock(key);
            if (info.has_value()) {
                GO2CPP_CHECK(info->remaining > Duration::zero());
                GO2CPP_CHECK(info->fencing > 0);
                GO2CPP_CHECK(info->fencing <= max_fencing[key]);
            }
        } else if (action == 9) {
            const std::size_t election_index =
                static_cast<std::size_t>(rng.Below(elections.size()));
            const std::string& name = elections[election_index];
            const std::vector<std::string>& pool = candidates[election_index];
            const std::string& node =
                pool[static_cast<std::size_t>(rng.Below(pool.size()))];
            const auto result = coordinator.JoinElection(name, node, Duration(5000));
            GO2CPP_CHECK(result.ok());
            if (result.ok()) {
                GO2CPP_CHECK(result.value.epoch >= max_epoch[name]);
                max_epoch[name] = std::max(max_epoch[name], result.value.epoch);
                leases[result.value.id] =
                    LeaseRecord{LeaseKind::kElection, name, "", node};
            }
        } else if (action == 10) {
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto outcome = coordinator.ReleaseLease(*lease, record.owner);
            GO2CPP_CHECK(outcome.ok() || outcome.status == Status::kNotFound);
            erase_lease(*lease);
        } else if (action == 11) {
            const std::size_t election_index =
                static_cast<std::size_t>(rng.Below(elections.size()));
            const std::string& name = elections[election_index];
            const ElectionState state = coordinator.QueryElection(name);
            GO2CPP_CHECK(state.epoch >= max_epoch[name]);
            max_epoch[name] = std::max(max_epoch[name], state.epoch);
            if (!state.leader.empty()) {
                GO2CPP_CHECK(!state.candidates.empty());
                if (!state.candidates.empty()) {
                    GO2CPP_CHECK(state.candidates.front().node == state.leader);
                    GO2CPP_CHECK(state.candidates.front().leader);
                }
            }
        } else if (action == 12) {
            const std::size_t removed = coordinator.SweepExpired();
            GO2CPP_CHECK(removed <= leases.size() + 16);
        } else if (action == 13) {
            // 错误 owner 续约：kNotOwner / kNotFound / kExpired，状态不变。
            const auto lease = random_lease();
            if (!lease.has_value()) {
                continue;
            }
            const LeaseRecord record = leases[*lease];
            const auto result = coordinator.RenewLease(*lease, record.owner + "-wrong");
            GO2CPP_CHECK(result.status == Status::kNotOwner ||
                         result.status == Status::kNotFound ||
                         result.status == Status::kExpired);
        } else {
            const auto locks = coordinator.ListLocks();
            for (std::size_t index = 0; index < locks.size(); ++index) {
                GO2CPP_CHECK(locks[index].remaining > Duration::zero());
                if (index > 0) {
                    GO2CPP_CHECK(locks[index - 1].key < locks[index].key);
                }
            }
        }

        if (!NoNewFailure(baseline)) {
            break;
        }
        if ((step + 1) % 200 == 0) {
            check_all_invariants();
        }
        const std::size_t quarter = steps / 4;
        if (quarter > 0 &&
            (step + 1 == quarter || step + 1 == quarter * 2 || step + 1 == quarter * 3)) {
            probe_expiry(static_cast<int>((step + 1) / quarter));
        }
    }
    OperationCounter().fetch_add(static_cast<long>(completed));
    const CoordinatorStats stats = coordinator.Stats();
    A2Log("random: 步数=" + std::to_string(completed) +
          " 存活租约=" + std::to_string(leases.size()) +
          " active_leases=" + std::to_string(stats.active_leases) +
          " expired_total=" + std::to_string(stats.expired_total));
    watch.Report("random");
}

} // namespace random_stress

/// 2. 随机压测入口（默认 10 万步，固定种子）。
void RunRandom() { random_stress::RunRandom(Scaled(100000)); }


// ===========================================================================
// 3. 三场景
// ===========================================================================

/// 场景 ①：trace 三跳传播 + 4 线程并发隔离 + 8 类畸形 header 拒绝。
void ScenarioTracePropagation() {
    go2cpp_tests::announce("a2.scenario.trace_propagation");
    CaseWatch watch;

    // ---- 1a. A→B→C 三跳：trace 不变、parent 逐跳指向上一跳 ----
    const TraceContext a = TraceContext::CreateRoot();
    GO2CPP_REQUIRE(a.IsValid());
    std::map<std::string, std::string> wire;
    InjectTrace(wire, a);
    TraceContext at_b;
    GO2CPP_REQUIRE(ExtractTrace(wire, &at_b));
    const TraceContext b = at_b.ChildSpan();
    GO2CPP_CHECK(b.trace == a.trace);
    GO2CPP_CHECK(b.parent == a.span);
    InjectTrace(wire, b);
    TraceContext at_c;
    GO2CPP_REQUIRE(ExtractTrace(wire, &at_c));
    const TraceContext c = at_c.ChildSpan();
    GO2CPP_CHECK(c.trace == a.trace);
    GO2CPP_CHECK(c.parent == b.span);
    GO2CPP_CHECK(c.span != b.span && b.span != a.span);
    // header 是唯一传播载体：必须能在对端还原出同一棵父子树。
    const TraceContext reparsed = TraceContext::ParseHeader(wire[std::string(kTraceHeader)]);
    GO2CPP_CHECK(reparsed.trace == at_c.trace);
    GO2CPP_CHECK(reparsed.span == at_c.span);
    GO2CPP_CHECK(reparsed.parent == at_c.parent);

    // ---- 1b. 4 线程并发：各自 TraceScope 不串线 ----
    constexpr int kThreads = 4;
    const std::size_t chains_per_thread = Scaled(2000);
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> propagated{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int thread_index = 0; thread_index < kThreads; ++thread_index) {
        threads.emplace_back([&, thread_index] {
            ClearCurrentTraceContext();
            bool first = true;
            for (std::size_t chain = 0; chain < chains_per_thread; ++chain) {
                const TraceContext root = TraceContext::CreateRoot();
                {
                    TraceScope scope(root);
                    if (first) {
                        first = false;
                        ready.fetch_add(1, std::memory_order_release);
                        while (!go.load(std::memory_order_acquire)) {
                            std::this_thread::yield();
                        }
                    }
                    if (!(CurrentTraceContext().trace == root.trace)) {
                        GO2CPP_CHECK(CurrentTraceContext().trace == root.trace);
                        return;
                    }
                    TraceContext current = root;
                    for (int hop = 0; hop < 5; ++hop) {
                        std::map<std::string, std::string> headers;
                        InjectTrace(headers, current);
                        TraceContext extracted;
                        if (!ExtractTrace(headers, &extracted)) {
                            GO2CPP_CHECK(ExtractTrace(headers, &extracted));
                            return;
                        }
                        const TraceContext child = extracted.ChildSpan();
                        if (!(child.trace == root.trace) || !(child.parent == extracted.span)) {
                            GO2CPP_CHECK(child.trace == root.trace);
                            GO2CPP_CHECK(child.parent == extracted.span);
                            return;
                        }
                        current = child;
                        propagated.fetch_add(1, std::memory_order_relaxed);
                    }
                    // scope 内不应看到线程号之外的东西：trace 与 root 一致即可。
                    GO2CPP_CHECK(CurrentTraceContext().trace == root.trace);
                }
                // scope 退出：恢复进入前的「无上下文」。
                GO2CPP_CHECK(!CurrentTraceContext().IsValid());
            }
            GO2CPP_CHECK(!CurrentTraceContext().IsValid());
        });
    }
    while (ready.load(std::memory_order_acquire) != kThreads) {
        std::this_thread::yield();
    }
    go.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        GO2CPP_JOIN_WITH_WATCHDOG(thread, 30s);
    }
    GO2CPP_CHECK(propagated.load() ==
                 static_cast<int>(kThreads * chains_per_thread * 5));

    // ---- 1c. 畸形 header 全部拒绝，且出参保持哨兵值 ----
    const TraceContext valid = TraceContext::CreateRoot();
    const std::string header = valid.ToHeader();
    GO2CPP_REQUIRE(header.size() == 72);
    std::size_t rejected = 0;
    auto expect_rejected = [&](const std::string& text) {
        TraceContext out = valid;  // 哨兵：失败时不得被写入
        const bool parsed = TraceContext::TryParseHeader(text, &out);
        GO2CPP_CHECK(!parsed);
        GO2CPP_CHECK(out.trace == valid.trace);
        GO2CPP_CHECK(out.span == valid.span);
        ++rejected;
    };
    expect_rejected(header.substr(0, 71));                  // 长度 71
    expect_rejected(header + "0");                          // 长度 73
    {
        std::string copy = header;
        copy[0] = '1';
        copy[1] = '1';
        expect_rejected(copy);                              // 版本非 00
    }
    {
        std::string copy = header;
        copy[71] = '0';
        expect_rejected(copy);                              // flags 非 01
    }
    {
        std::string copy = header;
        for (std::size_t index = 36; index < 52; ++index) {
            copy[index] = '0';
        }
        expect_rejected(copy);                              // span 全 0
    }
    {
        std::string copy = header;
        for (std::size_t index = 3; index < 35; ++index) {
            copy[index] = '0';
        }
        expect_rejected(copy);                              // trace 全 0
    }
    {
        std::string copy = header;
        copy[36] = 'g';
        expect_rejected(copy);                              // span 非法十六进制
    }
    {
        std::string copy = header;
        copy[53] = 'z';
        expect_rejected(copy);                              // parent 非法十六进制
    }
    {
        std::string copy = header;
        copy[35] = '+';
        expect_rejected(copy);                              // 分隔符错位
    }
    GO2CPP_CHECK(rejected == 9);
    // parent 全 0 是合法的根语义：必须接受。
    {
        std::string copy = header;
        for (std::size_t index = 53; index < 69; ++index) {
            copy[index] = '0';
        }
        TraceContext out;
        GO2CPP_CHECK(TraceContext::TryParseHeader(copy, &out));
        GO2CPP_CHECK(out.trace == valid.trace);
        GO2CPP_CHECK(!out.parent.IsValid());
    }
    A2Log("scenario.trace_propagation: 并发链=" + std::to_string(chains_per_thread) +
          "×" + std::to_string(kThreads) +
          " 传播=" + std::to_string(propagated.load()) +
          " 畸形 header 拒绝=" + std::to_string(rejected));
    watch.Report("scenario.trace_propagation");
}

/// 场景 ②：服务发现结果构建一致性哈希环；实例下线后重平衡。
void ScenarioConsistentHashRouting() {
    go2cpp_tests::announce("a2.scenario.consistency_hash");
    CaseWatch watch;
    Coordinator coordinator(test::MakeOptions());
    ServiceRegistry registry(coordinator);
    constexpr int kInstances = 8;
    std::vector<Registration> registrations;
    registrations.reserve(kInstances);
    for (int index = 0; index < kInstances; ++index) {
        auto result = registry.Register(
            "shard", "shard-" + std::to_string(index),
            "10.40.0." + std::to_string(index + 1) + ":9000", Duration(10000));
        GO2CPP_REQUIRE(result.ok());
        registrations.push_back(std::move(result.value));
    }
    const auto instances = registry.Lookup("shard");
    GO2CPP_REQUIRE(instances.size() == kInstances);
    std::unordered_set<std::string> instance_set;
    for (const ServiceInstance& instance : instances) {
        GO2CPP_CHECK(instance_set.insert(instance.instance).second);
        GO2CPP_CHECK(instance.remaining > Duration::zero());
    }

    container::Map ring(64, Fnv1a32{});
    for (const ServiceInstance& instance : instances) {
        ring.Add({instance.instance});
    }
    GO2CPP_CHECK(ring.Size() == instances.size() * 64);

    // 2 万 key 路由两遍：命中存活实例、同一环上稳定。
    constexpr std::size_t kKeys = 20000;
    std::vector<std::string> keys;
    keys.reserve(kKeys);
    for (std::size_t index = 0; index < kKeys; ++index) {
        keys.push_back("order-" + std::to_string(index));
    }
    std::vector<std::string> first_owner(kKeys);
    std::map<std::string, std::size_t> share;
    for (std::size_t index = 0; index < kKeys; ++index) {
        first_owner[index] = ring.Get(keys[index]);
        GO2CPP_CHECK(instance_set.count(first_owner[index]) == 1);
        share[first_owner[index]] += 1;
    }
    for (std::size_t index = 0; index < kKeys; ++index) {
        GO2CPP_CHECK(ring.Get(keys[index]) == first_owner[index]);
    }
    // 每个实例至少分担 2% 的 key（8 节点理论 12.5%）。
    GO2CPP_CHECK(share.size() == kInstances);
    for (const auto& entry : share) {
        GO2CPP_CHECK(entry.second >= kKeys / 50);
    }

    // 摘除 shard-3（滚动下线）→ 服务发现立即不再返回它，环用剩余实例重建。
    const std::string removed = "shard-3";
    registrations[3].Stop();
    const auto after = registry.Lookup("shard");
    GO2CPP_REQUIRE(after.size() == kInstances - 1);
    for (const ServiceInstance& instance : after) {
        GO2CPP_CHECK(instance.instance != removed);
    }
    container::Map rebalanced(64, Fnv1a32{});
    for (const ServiceInstance& instance : after) {
        rebalanced.Add({instance.instance});
    }
    std::size_t migrated = 0;
    for (std::size_t index = 0; index < kKeys; ++index) {
        const std::string owner = rebalanced.Get(keys[index]);
        GO2CPP_CHECK(owner != removed);
        GO2CPP_CHECK(instance_set.count(owner) == 1);
        if (owner != first_owner[index]) {
            // 迁移只允许来自被摘除实例负责的 key。
            GO2CPP_CHECK(first_owner[index] == removed);
            ++migrated;
        }
    }
    const double migrated_ratio = static_cast<double>(migrated) / static_cast<double>(kKeys);
    // 8 节点理论迁移 12.5%，给 2 倍余量。
    GO2CPP_CHECK(migrated_ratio < 0.25);
    GO2CPP_CHECK(migrated > 0);
    A2Log("scenario.consistency_hash: 实例=" + std::to_string(kInstances) +
          " key=" + std::to_string(kKeys) +
          " 迁移=" + std::to_string(migrated) +
          " 比例=" + std::to_string(migrated_ratio));
    watch.Report("scenario.consistency_hash");
}

/// 场景 ③：服务注册发现（主动下线 / 崩溃过期 / owner 替换 / TCP 双入口一致性）。
void ScenarioServiceDiscovery() {
    go2cpp_tests::announce("a2.scenario.service_discovery");
    CaseWatch watch;
    Coordinator coordinator(test::MakeOptions());
    ServiceRegistry registry(coordinator);
    const std::string service = "payment";
    std::vector<Registration> registrations;
    registrations.reserve(6);
    for (int index = 0; index < 6; ++index) {
        auto result = registry.Register(service, "pod-" + std::to_string(index),
                                        "10.41.0." + std::to_string(index + 1) + ":9000",
                                        Duration(5000));
        GO2CPP_REQUIRE(result.ok());
        registrations.push_back(std::move(result.value));
    }
    // 3a. Lookup 排序 / 去重 / 剩余时间。
    {
        const auto alive = registry.Lookup(service);
        GO2CPP_REQUIRE(alive.size() == 6);
        for (std::size_t index = 0; index < alive.size(); ++index) {
            GO2CPP_CHECK(alive[index].remaining > Duration::zero());
            GO2CPP_CHECK(alive[index].lease != kInvalidLease);
            if (index > 0) {
                GO2CPP_CHECK(alive[index - 1].instance < alive[index].instance);
            }
        }
    }
    // 3b. 主动下线：Lookup 立即不再返回。
    registrations[2].Stop();
    {
        const auto alive = registry.Lookup(service);
        GO2CPP_REQUIRE(alive.size() == 5);
        for (const ServiceInstance& instance : alive) {
            GO2CPP_CHECK(instance.instance != "pod-2");
        }
    }
    // 3c. 崩溃实例：只注册一次、不续约，TTL 到点后消失。
    {
        for (int index = 0; index < 2; ++index) {
            ServiceRegistration crashed;
            crashed.service = service;
            crashed.instance = "crashed-" + std::to_string(index);
            crashed.endpoint = "10.41.9." + std::to_string(index + 1) + ":9000";
            crashed.owner = crashed.instance;
            crashed.ttl = Duration(80);
            GO2CPP_REQUIRE(coordinator.RegisterService(crashed).ok());
        }
        GO2CPP_CHECK(registry.Lookup(service).size() == 7);
        test::SleepMs(250);
        const auto alive = registry.Lookup(service);
        GO2CPP_REQUIRE(alive.size() == 5);
        for (const ServiceInstance& instance : alive) {
            GO2CPP_CHECK(instance.instance.rfind("crashed-", 0) != 0);
        }
    }
    // 3d. owner 替换：同 (service, instance) 不同 owner → 旧租约回收、编号递增。
    {
        const LeaseId old_lease = registrations[0].lease();
        ServiceRegistration replacement;
        replacement.service = service;
        replacement.instance = "pod-0";
        replacement.endpoint = "10.41.8.1:9000";
        replacement.owner = "new-owner";
        replacement.ttl = Duration(5000);
        const auto result = coordinator.RegisterService(replacement);
        GO2CPP_REQUIRE(result.ok());
        GO2CPP_CHECK(result.value.id > old_lease);
        GO2CPP_CHECK(result.value.owner == "new-owner");
        const auto alive = registry.Lookup(service);
        bool found = false;
        for (const ServiceInstance& instance : alive) {
            if (instance.instance == "pod-0") {
                found = true;
                GO2CPP_CHECK(instance.owner == "new-owner");
                GO2CPP_CHECK(instance.lease == result.value.id);
            }
        }
        GO2CPP_CHECK(found);
        // 旧句柄的心跳已无法再续约；Stop() 只是幂等清理。
        registrations[0].Stop();
    }
    // 3e. TCP 双入口：两个客户端看到同一份视图（一致性）。
    {
        CoordinatorServer server(coordinator);
        GO2CPP_REQUIRE(server.Start().ok());
        CoordinatorClient client_a("127.0.0.1", server.port());
        CoordinatorClient client_b("127.0.0.1", server.port());
        const auto view_a = client_a.LookupService(service);
        const auto view_b = client_b.LookupService(service);
        GO2CPP_REQUIRE(view_a.size() == view_b.size());
        for (std::size_t index = 0; index < view_a.size(); ++index) {
            GO2CPP_CHECK(view_a[index].instance == view_b[index].instance);
            GO2CPP_CHECK(view_a[index].endpoint == view_b[index].endpoint);
            GO2CPP_CHECK(view_a[index].owner == view_b[index].owner);
            GO2CPP_CHECK(view_a[index].lease == view_b[index].lease);
        }
        // 断连重连后视图仍一致。
        // 注意：transport.hpp 文档说 Close() 后下一次操作会自动重连，
        // 但实现（src/distributed/transport.cpp 的 Impl::Call 在
        // closed == true 时直接返回 kClosed）不会，必须显式 Connect()。
        client_a.Close();
        GO2CPP_REQUIRE(client_a.Connect().ok());
        const auto view_again = client_a.LookupService(service);
        GO2CPP_REQUIRE(view_again.size() == view_b.size());
        for (std::size_t index = 0; index < view_again.size(); ++index) {
            GO2CPP_CHECK(view_again[index].lease == view_b[index].lease);
        }
        const auto services_local = registry.Services();
        const auto services_remote = client_b.ListServices();
        GO2CPP_CHECK(services_local == services_remote);
    }
    A2Log("scenario.service_discovery: 最终实例=" +
          std::to_string(registry.Lookup(service).size()));
    watch.Report("scenario.service_discovery");
}

/// 3. 三场景入口。
void RunScenarios() {
    go2cpp_tests::announce("a2.scenarios");
    const CaseWatch watch;
    ScenarioTracePropagation();
    ScenarioConsistentHashRouting();
    ScenarioServiceDiscovery();
    watch.Report("scenarios.total");
}

// ===========================================================================
// 4. 混合：并发 + 慢节点 + 断连 + 部分失败
// ===========================================================================

/// 混合场景：TCP 协调者 + 并发 worker + 慢节点 + 断连 + 部分失败。
void RunMixed() {
    go2cpp_tests::announce("a2.mixed");
    CaseWatch watch;
    Coordinator coordinator(test::MakeOptions(Duration(5)));
    CoordinatorServer server(coordinator);
    GO2CPP_REQUIRE(server.Start().ok());
    const std::uint16_t port = server.port();
    CoordinatorClientOptions client_options;
    client_options.connect_timeout = Duration(500);
    client_options.io_timeout = Duration(500);
    const std::string host = "127.0.0.1";

    // ---- 4a. 慢节点：持锁后卡住不续约，TTL 到期必须被回收 ----
    {
        CoordinatorClient slow_client(host, port, client_options);
        DistributedLock slow_locks(slow_client);
        LockOptions manual;
        manual.auto_renew = false;
        auto slow = slow_locks.Acquire("mixed-slow", "slow-node", Duration(120), manual);
        GO2CPP_REQUIRE(slow.ok());
        const std::uint64_t slow_token = slow.value.fencing_token();

        CoordinatorClient observer(host, port, client_options);
        const auto held = observer.QueryLock("mixed-slow");
        GO2CPP_REQUIRE(held.has_value());
        GO2CPP_CHECK(held->owner == "slow-node");
        const auto conflict = observer.AcquireLock("mixed-slow", "observer", Duration(200));
        GO2CPP_CHECK(!conflict.ok());
        GO2CPP_CHECK(conflict.status == Status::kConflict);

        test::SleepMs(180);
        GO2CPP_CHECK(!observer.QueryLock("mixed-slow").has_value());
        GO2CPP_CHECK(!slow.value.Renew().ok());
        const auto takeover = observer.AcquireLock("mixed-slow", "observer", Duration(500));
        GO2CPP_REQUIRE(takeover.ok());
        GO2CPP_CHECK(takeover.value.fencing > slow_token);
        GO2CPP_CHECK(observer.ReleaseLease(takeover.value.id, "observer").ok());
    }

    // ---- 4b. 断连：不立即撤销租约；TTL 内重连可续约，过期后不可复活 ----
    {
        CoordinatorClient node_a(host, port, client_options);
        CoordinatorClient node_b(host, port, client_options);
        auto acquired = node_a.AcquireLock("mixed-partition", "node-a", Duration(1200));
        GO2CPP_REQUIRE(acquired.ok());
        const std::uint64_t token = acquired.value.fencing;
        node_a.Close();
        const auto still = node_b.QueryLock("mixed-partition");
        GO2CPP_REQUIRE(still.has_value());
        GO2CPP_CHECK(still->owner == "node-a");
        GO2CPP_CHECK(still->fencing == token);
        // 重连后原 LeaseId 在 TTL 内仍可续约。
        // Close() 不会自动重连（与 transport.hpp 文档不符，见报告），
        // 因此这里显式 Connect() 模拟调用方重连。
        GO2CPP_REQUIRE(node_a.Connect().ok());
        const auto renewed = node_a.RenewLease(acquired.value.id, "node-a");
        GO2CPP_CHECK(renewed.ok());
        test::SleepMs(1350);
        GO2CPP_CHECK(!node_b.QueryLock("mixed-partition").has_value());
        const auto stale = node_a.RenewLease(acquired.value.id, "node-a");
        GO2CPP_CHECK(!stale.ok());
        const auto fresh = node_b.AcquireLock("mixed-partition", "node-b", Duration(1000));
        GO2CPP_REQUIRE(fresh.ok());
        GO2CPP_CHECK(fresh.value.fencing > token);
        GO2CPP_CHECK(node_b.ReleaseLease(fresh.value.id, "node-b").ok());
    }

    // ---- 4c. 部分失败：指向已停止服务端的操作必须失败而不崩溃 ----
    {
        CoordinatorServer dead_server(coordinator);
        GO2CPP_REQUIRE(dead_server.Start().ok());
        const std::uint16_t dead_port = dead_server.port();
        dead_server.Stop();
        CoordinatorClient dead_client(host, dead_port, client_options);
        for (int attempt = 0; attempt < 3; ++attempt) {
            // 服务端已停止：查询必须失败（空视图）且不抛异常/不挂起。
            const auto lookup = dead_client.LookupService("payment");
            GO2CPP_CHECK(lookup.empty());
        }
        ServiceRegistration registration;
        registration.service = "payment";
        registration.instance = "dead-1";
        registration.owner = "dead-1";
        registration.ttl = Duration(1000);
        const auto failed = dead_client.RegisterService(registration);
        GO2CPP_CHECK(!failed.ok());
        GO2CPP_CHECK(failed.status == Status::kUnavailable ||
                     failed.status == Status::kClosed ||
                     failed.status == Status::kProtocolError);
    }

    // ---- 4d. 并发 worker：抢锁互斥 + fencing 全局唯一 ----
    constexpr int kWorkers = 4;
    const long successes_per_worker = static_cast<long>(Scaled(400));
    std::atomic<long> conflicts{0};
    std::atomic<long> successes{0};
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::vector<std::uint64_t>> tokens(static_cast<std::size_t>(kWorkers));
    std::vector<std::thread> workers;
    workers.reserve(kWorkers);
    for (int worker_index = 0; worker_index < kWorkers; ++worker_index) {
        workers.emplace_back([&, worker_index] {
            CoordinatorClient client(host, port, client_options);
            DistributedLock locks(client);
            LockOptions manual;
            manual.auto_renew = false;
            const std::string owner = "worker-" + std::to_string(worker_index);
            std::vector<std::uint64_t>& own =
                tokens[static_cast<std::size_t>(worker_index)];
            own.reserve(static_cast<std::size_t>(successes_per_worker));
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            long done = 0;
            while (done < successes_per_worker) {
                auto acquired =
                    locks.Acquire("mixed-lock", owner, Duration(1000), manual);
                if (!acquired.ok()) {
                    if (acquired.status != Status::kConflict) {
                        GO2CPP_CHECK(acquired.status == Status::kConflict);
                        return;
                    }
                    conflicts.fetch_add(1, std::memory_order_relaxed);
                    std::this_thread::yield();
                    continue;
                }
                LockHandle handle = std::move(acquired.value);
                const auto holder = client.QueryLock("mixed-lock");
                if (!holder.has_value() || holder->owner != owner) {
                    GO2CPP_CHECK(holder.has_value() && holder->owner == owner);
                    return;
                }
                own.push_back(handle.fencing_token());
                handle.Release();
                ++done;
                successes.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kWorkers) {
        std::this_thread::yield();
    }
    go.store(true, std::memory_order_release);
    for (std::thread& worker : workers) {
        GO2CPP_JOIN_WITH_WATCHDOG(worker, 40s);
    }
    GO2CPP_CHECK(successes.load() ==
                 static_cast<long>(kWorkers) * successes_per_worker);
    std::vector<std::uint64_t> all;
    all.reserve(static_cast<std::size_t>(successes.load()));
    for (const std::vector<std::uint64_t>& own : tokens) {
        all.insert(all.end(), own.begin(), own.end());
    }
    std::sort(all.begin(), all.end());
    GO2CPP_CHECK(all.size() == static_cast<std::size_t>(successes.load()));
    GO2CPP_CHECK(std::adjacent_find(all.begin(), all.end()) == all.end());
    GO2CPP_CHECK(conflicts.load() > 0);
    A2Log("mixed: 成功=" + std::to_string(successes.load()) +
          " 冲突=" + std::to_string(conflicts.load()) +
          " token 范围=[" + std::to_string(all.empty() ? 0 : all.front()) + "," +
          std::to_string(all.empty() ? 0 : all.back()) + "]");
    server.Stop();
    watch.Report("mixed");
}

// ===========================================================================
// 入口
// ===========================================================================

/**
 * @brief distributed A2 增强套件入口（由 test_scenarios.cpp 的 main 调用）。
 *
 * ## 定位
 * 一个可执行目标里跑完四项：大数据压测 / 随机 / 三场景 / 混合。失败经
 * `go2cpp_tests::check` 计入全局失败数，由 main 汇总退出码。
 *
 * ## 步骤
 * step1. 打印规模与种子（复现用）；
 * step2. 依次跑四项；每项打印操作数与耗时（单用例目标 <60s）；
 * step3. 打印累计失败与总耗时。
 */
void RunDistributedA2Tests() {
    go2cpp_tests::announce("distributed.a2");
    A2Log("GO2CPP_TEST_SCALE=" + std::to_string(ScalePercent()) +
          "%  seed=" + std::to_string(TestSeed()) +
          "（默认 100%，单用例目标 <60s）");
    const CaseWatch total;
    RunBigData();
    RunRandom();
    RunScenarios();
    RunMixed();
    A2Log("distributed.a2 完成：累计失败=" +
          std::to_string(go2cpp_tests::g_failures.load()) +
          " 总操作=" + std::to_string(OperationCounter().load()));
    total.Report("a2.total");
}


} // namespace go2cpp::distributed::a2
