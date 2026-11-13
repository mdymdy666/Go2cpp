/**
 * @file ice_pair.cpp
 * @brief 候选对状态机与热切换决策的实现。
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include "go2cpp/p2p/ice_pair.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace go2cpp::p2p {
namespace {

std::int64_t ToNanos(std::chrono::milliseconds value) noexcept {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(value).count());
}

}  // namespace

const char* IcePairStateName(IcePairState state) noexcept {
    switch (state) {
        case IcePairState::kFrozen:
            return "frozen";
        case IcePairState::kWaiting:
            return "waiting";
        case IcePairState::kInProgress:
            return "in-progress";
        case IcePairState::kSucceeded:
            return "succeeded";
        case IcePairState::kFailed:
            return "failed";
        case IcePairState::kNominated:
            return "nominated";
        case IcePairState::kSelected:
            return "selected";
    }
    return "unknown";
}

const char* IceRoleName(IceRole role) noexcept {
    switch (role) {
        case IceRole::kControlling:
            return "controlling";
        case IceRole::kControlled:
            return "controlled";
    }
    return "unknown";
}

const char* IceNominationModeName(IceNominationMode mode) noexcept {
    switch (mode) {
        case IceNominationMode::kAggressive:
            return "aggressive";
        case IceNominationMode::kRegular:
            return "regular";
    }
    return "unknown";
}

const char* IceRoleConflictActionName(IceRoleConflictAction action) noexcept {
    switch (action) {
        case IceRoleConflictAction::kNone:
            return "none";
        case IceRoleConflictAction::kSwitchToControlled:
            return "switch-to-controlled";
        case IceRoleConflictAction::kSwitchToControlling:
            return "switch-to-controlling";
        case IceRoleConflictAction::kSend487:
            return "send-487";
    }
    return "unknown";
}

const char* IceNominationDecisionName(IceNominationDecision decision) noexcept {
    switch (decision) {
        case IceNominationDecision::kNone:
            return "none";
        case IceNominationDecision::kNominate:
            return "nominate";
        case IceNominationDecision::kAlreadyNominated:
            return "already-nominated";
        case IceNominationDecision::kNotControlling:
            return "not-controlling";
    }
    return "unknown";
}

std::uint64_t ComputePairPriority(std::uint32_t controlling_priority,
                                  std::uint32_t controlled_priority) noexcept {
    // step1: MIN/MAX。把 2^32 乘在小者上，是 RFC 公式「先比 MIN 再比 MAX」的数值化。
    const std::uint64_t lower = std::min(controlling_priority, controlled_priority);
    const std::uint64_t upper = std::max(controlling_priority, controlled_priority);
    // step2: 64 位无符号加法（C++ 明确定义为模 2^64，与 libwebrtc 的 uint64 一致）。
    // 输入是 §5.1.2.1 的候选优先级（≤ 2^31-1）时 2^32*lower + 2*upper + 1
    // 严格小于 2^63，永不回绕；只有调用方传入 > 2^31 的病态值才会截断。
    // step3: tie 位只在 G 严格大于 D 时为 1（G == D 时为 0）。
    const std::uint64_t tie = controlling_priority > controlled_priority ? 1U : 0U;
    return (lower << 32U) + upper * 2U + tie;
}

const char* IceSwitchDecisionName(IceSwitchDecision decision) noexcept {
    switch (decision) {
        case IceSwitchDecision::kNone:
            return "none";
        case IceSwitchDecision::kSwitch:
            return "switch";
        case IceSwitchDecision::kSwitchBack:
            return "switch-back";
        case IceSwitchDecision::kCooldownBlocked:
            return "cooldown-blocked";
        case IceSwitchDecision::kNoCandidate:
            return "no-candidate";
    }
    return "unknown";
}

IcePairController::IcePairController(IceSwitchoverConfig config) : m_config(std::move(config)) {
    // 防御性归一化：负值/0 在语义上有专门含义，但负的冷却期与探测间隔没有，
    // 这里统一夹到 0，避免调用方传 -1 时出现「永不过期」这种反直觉行为。
    if (m_config.switch_cooldown.count() < 0) {
        m_config.switch_cooldown = std::chrono::milliseconds(0);
    }
    if (m_config.probe_interval.count() < 0) {
        m_config.probe_interval = std::chrono::milliseconds(0);
    }
    if (m_config.failed_probe_backoff == 0) {
        m_config.failed_probe_backoff = 1;
    }
    if (m_config.max_pairs == 0) {
        m_config.max_pairs = 1;
    }
    // checklist 的 0 值有专门含义（max_transactions=0 表示不限），但 max_in_progress
    // 为 0 时无意义，统一按 1 处理；负的 pacing 夹到 0。
    if (m_config.checklist.max_in_progress == 0) {
        m_config.checklist.max_in_progress = 1;
    }
    if (m_config.checklist.pacing_interval.count() < 0) {
        m_config.checklist.pacing_interval = std::chrono::milliseconds(0);
    }
    m_role = m_config.role;
    m_tie_breaker = m_config.tie_breaker;
    m_nomination_mode = m_config.nomination_mode;
}

bool IcePairController::AddPair(const Endpoint& local, const Endpoint& remote,
                                std::uint64_t priority) {
    if (!local.valid() || !remote.valid()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const PairRecord& record : m_pairs) {
        if (record.local == local && record.remote == remote) {
            return false;
        }
    }
    if (m_pairs.size() >= m_config.max_pairs) {
        return false;
    }
    PairRecord record;
    record.local = local;
    record.remote = remote;
    record.priority = priority;
    // checklist 启用时新对必须从 Frozen 开始（RFC 8445 §6.1.2.6），由
    // NextChecklistCheck()/ActivateChecklist() 解冻；未启用时保持旧语义。
    record.state = m_config.checklist.enabled ? IcePairState::kFrozen : IcePairState::kWaiting;
    m_pairs.push_back(record);
    return true;
}

bool IcePairController::AddPair(const Endpoint& local, const Endpoint& remote,
                                std::uint32_t local_candidate_priority,
                                std::uint32_t remote_candidate_priority) {
    if (!local.valid() || !remote.valid()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const PairRecord& record : m_pairs) {
        if (record.local == local && record.remote == remote) {
            return false;
        }
    }
    if (m_pairs.size() >= m_config.max_pairs) {
        return false;
    }
    PairRecord record;
    record.local = local;
    record.remote = remote;
    record.local_candidate_priority = local_candidate_priority;
    record.remote_candidate_priority = remote_candidate_priority;
    // 按当前角色确定 G/D：controlling 的本地候选是 G，controlled 的远端是 G。
    const std::uint32_t g = m_role == IceRole::kControlling ? local_candidate_priority
                                                            : remote_candidate_priority;
    const std::uint32_t d = m_role == IceRole::kControlling ? remote_candidate_priority
                                                            : local_candidate_priority;
    record.priority = ComputePairPriority(g, d);
    record.state = m_config.checklist.enabled ? IcePairState::kFrozen : IcePairState::kWaiting;
    m_pairs.push_back(record);
    return true;
}

void IcePairController::Clear() noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pairs.clear();
    m_selected = kNoSelection;
    m_last_switch_ns = 0;
    m_pending_nomination.reset();
    // generation 不重置：它是「本连接内切换过几次」的单调计数，上层用它做
    // 「流没重建」的对照，重置会让观测方误判为重新建链。
}

bool IcePairController::Select(const Endpoint& remote, std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return false;
    }
    // 选定对只能有一条：先降级旧选定对，再提交新状态。
    DemoteSelectedLocked();
    m_pairs[index].selected_since_ns = now_ns;
    m_pairs[index].state = IcePairState::kSelected;
    m_selected = index;
    return true;
}

void IcePairController::OnPacketReceived(const Endpoint& remote, std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return;
    }
    PairRecord& record = m_pairs[index];
    record.last_receive_ns = std::max(record.last_receive_ns, now_ns);
}

void IcePairController::OnCheckSent(const Endpoint& remote, std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return;
    }
    PairRecord& record = m_pairs[index];
    record.last_probe_ns = now_ns;
    record.last_check_ns = now_ns;
    ++record.checks_sent;
    // 只有「还没出结果」的状态才允许转 In-Progress：已成功/已提名/已选定的对
    // 仍会被周期探测刷新 receiving，但不能把状态打回去。
    if (record.state == IcePairState::kFrozen || record.state == IcePairState::kWaiting ||
        record.state == IcePairState::kFailed) {
        record.state = IcePairState::kInProgress;
    }
}

void IcePairController::OnCheckSucceeded(const Endpoint& remote, std::int64_t now_ns,
                                         double rtt_ms) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return;
    }
    PairRecord& record = m_pairs[index];
    record.writable = true;
    ++record.checks_succeeded;
    record.last_receive_ns = std::max(record.last_receive_ns, now_ns);
    if (rtt_ms > 0.0) {
        // 与 P2PChannel 的 rtt_avg 一致：一次响应就是一次样本，用 EWMA 抑制
        // 单次抖动；首个样本直接取原值，避免从 0 慢慢爬上来。
        record.rtt_ms = record.rtt_ms > 0.0 ? record.rtt_ms * 0.8 + rtt_ms * 0.2 : rtt_ms;
    }
    if (record.state == IcePairState::kSelected) {
        // 选定对成功：保持 kSelected；若受控方之前已收到 USE-CANDIDATE，补记提名。
        if (record.use_candidate_received) {
            record.nominated = true;
        }
        return;
    }
    if (record.nominated || record.use_candidate_received) {
        // 提名（本地已提名，或受控方先收到 USE-CANDIDATE）：成功后必须先进 Nominated。
        record.nominated = true;
        record.state = IcePairState::kNominated;
        return;
    }
    record.state = IcePairState::kSucceeded;
}

void IcePairController::OnCheckFailed(const Endpoint& remote, std::int64_t now_ns) {
    (void)now_ns;
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return;
    }
    PairRecord& record = m_pairs[index];
    ++record.checks_failed;
    if (record.writable) {
        // 成功过的对不降级：失败可能只是单个包丢了，判死会让切换阈值失真。
        return;
    }
    if (m_config.max_check_failures > 0 &&
        record.checks_failed >= static_cast<std::uint64_t>(m_config.max_check_failures)) {
        record.state = IcePairState::kFailed;
    } else if (record.state == IcePairState::kInProgress ||
               record.state == IcePairState::kWaiting ||
               record.state == IcePairState::kFrozen) {
        // 未达阈值：回到 Waiting 以便被再次调度（RFC 8445 §6.1.2.6 的重新等待）。
        record.state = IcePairState::kWaiting;
    }
}

IceRole IcePairController::role() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_role;
}

std::uint64_t IcePairController::tie_breaker() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_tie_breaker;
}

void IcePairController::SetRole(IceRole role, std::uint64_t tie_breaker) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_role = role;
    m_tie_breaker = tie_breaker;
    m_config.role = role;
    m_config.tie_breaker = tie_breaker;
    if (m_role == IceRole::kControlled) {
        // 转 controlled 后本端不再提名：清掉本地发起的提名状态（对端已发来的
        // USE-CANDIDATE 提名必须保留，它是 controlled 端的权威提名来源）。
        ClearLocalNominationLocked();
    }
    RecomputePairPrioritiesLocked();
}

IceNominationMode IcePairController::nomination_mode() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_nomination_mode;
}

void IcePairController::SetNominationMode(IceNominationMode mode) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_nomination_mode = mode;
    m_config.nomination_mode = mode;
}

IceRoleConflictAction IcePairController::OnPeerRole(IceRole peer_role,
                                                    std::uint64_t peer_tie_breaker) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step1: 角色互补，没有冲突。
    if (peer_role != m_role) {
        return IceRoleConflictAction::kNone;
    }
    if (peer_role == IceRole::kControlling) {
        // step2: 双方都 controlling，tie-breaker 小者让步。
        if (m_tie_breaker < peer_tie_breaker) {
            m_role = IceRole::kControlled;
            m_config.role = m_role;
            // 让步后不再负责提名：清掉本地发起的提名；对端已发来的提名保留。
            ClearLocalNominationLocked();
            RecomputePairPrioritiesLocked();
            return IceRoleConflictAction::kSwitchToControlled;
        }
        // 自己更大（或相等）：保持 controlling，回 487 让对端切换。
        return IceRoleConflictAction::kSend487;
    }
    // step3: 双方都 controlled，tie-breaker 大者升为 controlling。
    if (m_tie_breaker > peer_tie_breaker) {
        m_role = IceRole::kControlling;
        m_config.role = m_role;
        RecomputePairPrioritiesLocked();
        return IceRoleConflictAction::kSwitchToControlling;
    }
    // 自己更小（或相等）：保持 controlled，回 487 让对端升级。
    return IceRoleConflictAction::kSend487;
}

IceNominationEvent IcePairController::EvaluateNomination(std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EvaluateNominationLocked(now_ns);
}

bool IcePairController::ConfirmNomination(const Endpoint& remote, std::int64_t now_ns) {
    (void)now_ns;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_role != IceRole::kControlling) {
        return false;
    }
    if (!m_pending_nomination.has_value() || !(*m_pending_nomination == remote)) {
        return false;
    }
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        m_pending_nomination.reset();
        return false;
    }
    PairRecord& record = m_pairs[index];
    record.nominated = true;
    record.use_candidate_sent = true;
    if (record.state != IcePairState::kSelected) {
        record.state = IcePairState::kNominated;
    }
    m_pending_nomination.reset();
    return true;
}

bool IcePairController::OnUseCandidate(const Endpoint& remote, std::int64_t now_ns) {
    (void)now_ns;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_role != IceRole::kControlled) {
        return false;
    }
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return false;
    }
    PairRecord& record = m_pairs[index];
    record.use_candidate_received = true;
    switch (record.state) {
        case IcePairState::kSucceeded:
        case IcePairState::kSelected:
            record.nominated = true;
            if (record.state != IcePairState::kSelected) {
                record.state = IcePairState::kNominated;
            }
            break;
        case IcePairState::kFrozen:
        case IcePairState::kWaiting:
        case IcePairState::kInProgress:
        case IcePairState::kFailed:
        case IcePairState::kNominated:
            // 还没成功（或已提名）：只挂标记，由 OnCheckSucceeded() 补转 kNominated。
            break;
    }
    return true;
}

bool IcePairController::IsNominated(const Endpoint& remote) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    return index != kNoSelection && m_pairs[index].nominated;
}

std::optional<Endpoint> IcePairController::NominatedRemote() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::size_t best = kNoSelection;
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        const PairRecord& record = m_pairs[index];
        // 只返回「已成功且已提名/已选定」的对；仅收到 USE-CANDIDATE 还没成功的不算。
        if (!record.nominated) {
            continue;
        }
        if (best == kNoSelection || record.priority > m_pairs[best].priority) {
            best = index;
        }
    }
    if (best == kNoSelection) {
        return std::nullopt;
    }
    return m_pairs[best].remote;
}

void IcePairController::ActivateChecklist() noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (PairRecord& record : m_pairs) {
        if (record.state == IcePairState::kFrozen) {
            record.state = IcePairState::kWaiting;
        }
    }
}

void IcePairController::FreezeChecklist() noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    FreezeChecklistLocked();
}

std::optional<Endpoint> IcePairController::NextChecklistCheck(std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step1: checklist 未启用或没有 pair。
    if (!m_config.checklist.enabled || m_pairs.empty()) {
        return std::nullopt;
    }
    const std::uint32_t max_in_progress =
        std::max<std::uint32_t>(1U, m_config.checklist.max_in_progress);
    const std::uint64_t max_transactions = m_config.checklist.max_transactions;

    // step2: 事务耗尽的在途对转 Failed；其余计入在途数。
    std::size_t in_progress = 0;
    for (PairRecord& record : m_pairs) {
        if (record.state != IcePairState::kInProgress) {
            continue;
        }
        if (max_transactions > 0 && record.checks_sent >= max_transactions && !record.writable) {
            record.state = IcePairState::kFailed;
            continue;
        }
        ++in_progress;
    }
    if (in_progress >= max_in_progress) {
        return std::nullopt;
    }

    // step3: 按 pair priority 降序（stable：同优先级按注册顺序）。
    std::vector<std::size_t> order(m_pairs.size());
    for (std::size_t index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(),
                     [this](std::size_t left, std::size_t right) {
                         return m_pairs[left].priority > m_pairs[right].priority;
                     });

    const std::int64_t pacing_ns = ToNanos(m_config.checklist.pacing_interval);
    // step4/5/6: 顺序推进 + pacing。
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        const std::size_t index = order[rank];
        PairRecord& record = m_pairs[index];
        if (record.state != IcePairState::kFrozen && record.state != IcePairState::kWaiting) {
            continue;
        }
        if (m_config.checklist.prune_lower_priority) {
            bool blocked = false;
            for (std::size_t higher_rank = 0; higher_rank < rank; ++higher_rank) {
                const PairRecord& higher = m_pairs[order[higher_rank]];
                if (higher.state != IcePairState::kWaiting &&
                    higher.state != IcePairState::kInProgress) {
                    continue;
                }
                if (max_transactions > 0 && higher.checks_sent >= max_transactions) {
                    continue;
                }
                blocked = true;
                break;
            }
            if (blocked) {
                // 高优先级还没出结果：本对保持 Frozen（已解冻过的重新冻结）。
                record.state = IcePairState::kFrozen;
                continue;
            }
        }
        if (record.state == IcePairState::kFrozen) {
            record.state = IcePairState::kWaiting;
        }
        if (pacing_ns > 0 && record.last_check_ns != 0 &&
            now_ns - record.last_check_ns < pacing_ns) {
            continue;
        }
        return record.remote;
    }
    return std::nullopt;
}

IceSwitchEvent IcePairController::Evaluate(std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EvaluateLocked(now_ns);
}

std::optional<IcePairSnapshot> IcePairController::Selected(std::int64_t now_ns) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_selected == kNoSelection) {
        return std::nullopt;
    }
    return MakeSnapshotLocked(m_pairs[m_selected], m_selected, now_ns);
}

bool IcePairController::HasPair(const Endpoint& remote) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return FindLocked(remote) != kNoSelection;
}

bool IcePairController::IsWritable(const Endpoint& remote) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    return index != kNoSelection && m_pairs[index].writable;
}

std::optional<IcePairSnapshot> IcePairController::Pair(const Endpoint& remote,
                                                       std::int64_t now_ns) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t index = FindLocked(remote);
    if (index == kNoSelection) {
        return std::nullopt;
    }
    return MakeSnapshotLocked(m_pairs[index], index, now_ns);
}

std::vector<IcePairSnapshot> IcePairController::Snapshot(std::int64_t now_ns) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<IcePairSnapshot> snapshot;
    snapshot.reserve(m_pairs.size());
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        snapshot.push_back(MakeSnapshotLocked(m_pairs[index], index, now_ns));
    }
    std::stable_sort(snapshot.begin(), snapshot.end(),
                     [](const IcePairSnapshot& left, const IcePairSnapshot& right) {
                         return left.priority > right.priority;
                     });
    return snapshot;
}

std::vector<Endpoint> IcePairController::DueProbeTargets(std::int64_t now_ns) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<Endpoint> targets;
    const std::int64_t interval =
        ToNanos(std::max(m_config.probe_interval, std::chrono::milliseconds(1)));
    for (const PairRecord& record : m_pairs) {
        std::int64_t threshold = interval;
        if (record.state == IcePairState::kFailed && !record.writable) {
            threshold = interval * static_cast<std::int64_t>(m_config.failed_probe_backoff);
        }
        // last_probe_ns == 0 表示「从未探测」：立刻放行，连接建立后第一时间
        // 把所有对刷成已知状态，否则要等一个 interval 才可能发现备用路径。
        if (record.last_probe_ns != 0 && now_ns - record.last_probe_ns < threshold) {
            continue;
        }
        targets.push_back(record.remote);
    }
    std::stable_sort(targets.begin(), targets.end(),
                     [this](const Endpoint& left, const Endpoint& right) {
                         const std::size_t left_index = FindLocked(left);
                         const std::size_t right_index = FindLocked(right);
                         if (left_index == kNoSelection || right_index == kNoSelection) {
                             return false;
                         }
                         return m_pairs[left_index].priority > m_pairs[right_index].priority;
                     });
    return targets;
}

std::size_t IcePairController::size() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pairs.size();
}

std::uint64_t IcePairController::generation() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_generation;
}

IceSwitchoverConfig IcePairController::config() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config;
}

std::size_t IcePairController::FindLocked(const Endpoint& remote) const noexcept {
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        if (m_pairs[index].remote == remote) {
            return index;
        }
    }
    return kNoSelection;
}

bool IcePairController::IsReceivingLocked(const PairRecord& record,
                                          std::int64_t now_ns) const noexcept {
    if (m_config.no_receive_timeout.count() <= 0) {
        // 0 表示关闭判定：永远视为在收，即永不因为「没包」而切换。
        return true;
    }
    // 起点取「最近收包」与「被选定」的较大者：刚切换过去的新对还没有收包样本，
    // 用 selected_since 兜底一个宽限期，否则会立刻被判死、来回切换。
    const std::int64_t base = std::max(record.last_receive_ns, record.selected_since_ns);
    if (base <= 0) {
        return false;
    }
    return now_ns - base <= ToNanos(m_config.no_receive_timeout);
}

std::size_t IcePairController::BestWritableLocked(std::size_t exclude, bool require_receiving,
                                                  std::int64_t now_ns) const noexcept {
    std::size_t best = kNoSelection;
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        if (index == exclude) {
            continue;
        }
        const PairRecord& record = m_pairs[index];
        if (!record.writable) {
            continue;
        }
        if (require_receiving && !IsReceivingLocked(record, now_ns)) {
            continue;
        }
        if (best == kNoSelection) {
            best = index;
            continue;
        }
        const PairRecord& incumbent = m_pairs[best];
        if (record.priority > incumbent.priority ||
            (record.priority == incumbent.priority &&
             record.last_receive_ns > incumbent.last_receive_ns)) {
            best = index;
        }
    }
    return best;
}

std::size_t IcePairController::BestSucceededLocked() const noexcept {
    std::size_t best = kNoSelection;
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        const PairRecord& record = m_pairs[index];
        // kSelected 也参与提名：连接建立时先 Select、之后再确认 writable；
        // 若把选定对排除在外，aggressive 提名永远找不到目标，USE-CANDIDATE
        // 一次都发不出去（单对场景尤其明显）。
        if (record.state != IcePairState::kSucceeded &&
            record.state != IcePairState::kSelected) {
            continue;
        }
        // 未通过检查的选定对（建链路径允许直接 Select）不能提名：提名必须
        // 以「该对确实可写」为前提（RFC 8445 §8.1.1）。
        if (!record.writable) {
            continue;
        }
        if (best == kNoSelection || record.priority > m_pairs[best].priority) {
            best = index;
        }
    }
    return best;
}

std::size_t IcePairController::InProgressCountLocked() const noexcept {
    std::size_t count = 0;
    for (const PairRecord& record : m_pairs) {
        if (record.state == IcePairState::kInProgress) {
            ++count;
        }
    }
    return count;
}

void IcePairController::ClearLocalNominationLocked() noexcept {
    m_pending_nomination.reset();
    for (PairRecord& record : m_pairs) {
        record.use_candidate_sent = false;
        // 只清「本端提名」：use_candidate_received 为 true 表示对端已经提名了
        // 这条对，那是 controlled 端的权威状态，不能让角色切换把它抹掉。
        if (record.nominated && !record.use_candidate_received) {
            record.nominated = false;
            if (record.state == IcePairState::kNominated) {
                record.state = IcePairState::kSucceeded;
            }
        }
    }
}

void IcePairController::RecomputePairPrioritiesLocked() noexcept {
    for (PairRecord& record : m_pairs) {
        // 旧接口注册的对不知道两端候选 priority，保持调用方给的组合优先级不变。
        if (record.local_candidate_priority == 0 && record.remote_candidate_priority == 0) {
            continue;
        }
        const std::uint32_t g = m_role == IceRole::kControlling
                                    ? record.local_candidate_priority
                                    : record.remote_candidate_priority;
        const std::uint32_t d = m_role == IceRole::kControlling
                                    ? record.remote_candidate_priority
                                    : record.local_candidate_priority;
        record.priority = ComputePairPriority(g, d);
    }
}

void IcePairController::FreezeChecklistLocked() noexcept {
    for (PairRecord& record : m_pairs) {
        if (record.state == IcePairState::kWaiting ||
            record.state == IcePairState::kInProgress) {
            record.state = IcePairState::kFrozen;
        }
    }
}

void IcePairController::DemoteSelectedLocked() noexcept {
    if (m_selected == kNoSelection) {
        return;
    }
    PairRecord& previous = m_pairs[m_selected];
    if (previous.state != IcePairState::kSelected) {
        return;
    }
    // 降级回「它本来该在的状态」：可写 → Succeeded；失败达阈值 → Failed；否则 Waiting。
    if (previous.writable) {
        previous.state = IcePairState::kSucceeded;
    } else if (m_config.max_check_failures > 0 &&
               previous.checks_failed >= m_config.max_check_failures) {
        previous.state = IcePairState::kFailed;
    } else {
        previous.state = IcePairState::kWaiting;
    }
}

IcePairSnapshot IcePairController::MakeSnapshotLocked(const PairRecord& record, std::size_t index,
                                                      std::int64_t now_ns) const noexcept {
    IcePairSnapshot snapshot;
    snapshot.local = record.local;
    snapshot.remote = record.remote;
    snapshot.priority = record.priority;
    snapshot.local_candidate_priority = record.local_candidate_priority;
    snapshot.remote_candidate_priority = record.remote_candidate_priority;
    snapshot.state = record.state;
    snapshot.writable = record.writable;
    snapshot.receiving = IsReceivingLocked(record, now_ns);
    snapshot.selected = index == m_selected;
    snapshot.nominated = record.nominated;
    snapshot.use_candidate_sent = record.use_candidate_sent;
    snapshot.last_receive_ns = record.last_receive_ns;
    snapshot.selected_since_ns = record.selected_since_ns;
    snapshot.checks_sent = record.checks_sent;
    snapshot.checks_succeeded = record.checks_succeeded;
    snapshot.checks_failed = record.checks_failed;
    snapshot.rtt_ms = record.rtt_ms;
    return snapshot;
}

IceNominationEvent IcePairController::EvaluateNominationLocked(std::int64_t now_ns) {
    (void)now_ns;
    IceNominationEvent event;
    // step1: controlled 不提名；没有 pair 也没有候选。
    if (m_role != IceRole::kControlling) {
        event.decision = IceNominationDecision::kNotControlling;
        event.reason = "controlled-role";
        return event;
    }
    // step2: regular 的提名在途 / aggressive 已提交 → 幂等返回。
    if (m_pending_nomination.has_value()) {
        event.decision = IceNominationDecision::kAlreadyNominated;
        event.pair = *m_pending_nomination;
        event.reason = "regular-nomination-in-flight";
        return event;
    }
    std::size_t nominated = kNoSelection;
    for (std::size_t index = 0; index < m_pairs.size(); ++index) {
        const PairRecord& record = m_pairs[index];
        if (!record.nominated && record.state != IcePairState::kNominated) {
            continue;
        }
        if (nominated == kNoSelection || record.priority > m_pairs[nominated].priority) {
            nominated = index;
        }
    }
    if (nominated != kNoSelection) {
        event.decision = IceNominationDecision::kAlreadyNominated;
        event.pair = m_pairs[nominated].remote;
        event.reason = "already-nominated";
        return event;
    }
    // step3: 按 pair priority 降序取第一条已成功的对。
    const std::size_t best = BestSucceededLocked();
    if (best == kNoSelection) {
        event.decision = IceNominationDecision::kNone;
        event.reason = "no-succeeded-pair";
        return event;
    }
    event.decision = IceNominationDecision::kNominate;
    event.pair = m_pairs[best].remote;
    // step4: aggressive 直接提交 Nominated；regular 只标记 USE-CANDIDATE 已发，
    // 等对端 Success 后由 ConfirmNomination() 转 Nominated。
    m_pairs[best].use_candidate_sent = true;
    if (m_nomination_mode == IceNominationMode::kAggressive) {
        m_pairs[best].nominated = true;
        if (m_pairs[best].state != IcePairState::kSelected) {
            m_pairs[best].state = IcePairState::kNominated;
        }
        event.reason = "aggressive-nomination";
    } else {
        m_pending_nomination = m_pairs[best].remote;
        event.reason = "regular-nomination";
    }
    return event;
}

IceSwitchEvent IcePairController::EvaluateLocked(std::int64_t now_ns) {
    IceSwitchEvent event;
    event.generation = m_generation;

    // step1: 功能关闭或还没有选定对时，一切保持原样。
    if (!m_config.enabled) {
        event.reason = "disabled";
        return event;
    }
    if (m_selected == kNoSelection) {
        event.reason = "no-selected-pair";
        return event;
    }

    const PairRecord& current = m_pairs[m_selected];
    event.from = current.remote;

    // step2: 当前对是否还在收包（selected_since 提供切换后的宽限期）。
    const bool current_receiving = IsReceivingLocked(current, now_ns);
    const std::int64_t cooldown_ns = ToNanos(m_config.switch_cooldown);
    const bool cooldown_ok =
        m_last_switch_ns == 0 || cooldown_ns <= 0 || now_ns - m_last_switch_ns >= cooldown_ns;

    if (current_receiving) {
        // step3: 当前对健康 → 默认不动。只有显式允许回切、且存在「可写 + 在收包 +
        // 优先级严格更高」的旧对时才回切，避免同级对之间来回跳。
        if (!m_config.allow_switch_back) {
            event.reason = "current-receiving";
            return event;
        }
        const std::size_t best = BestWritableLocked(m_selected, true, now_ns);
        if (best == kNoSelection) {
            event.reason = "no-better-pair";
            return event;
        }
        if (m_pairs[best].priority <= current.priority) {
            event.reason = "current-is-best";
            return event;
        }
        if (!cooldown_ok) {
            event.decision = IceSwitchDecision::kCooldownBlocked;
            event.reason = "switch-back-cooldown";
            return event;
        }
        // step6（回切分支）: 与切换共用同一套状态更新。
        DemoteSelectedLocked();
        m_selected = best;
        m_last_switch_ns = now_ns;
        ++m_generation;
        m_pairs[best].selected_since_ns = now_ns;
        m_pairs[best].state = IcePairState::kSelected;
        event.decision = IceSwitchDecision::kSwitchBack;
        event.to = m_pairs[best].remote;
        event.generation = m_generation;
        event.reason = "preferred-pair-recovered";
        return event;
    }

    // step4: 当前对已死（超时没收到任何包）→ 找优先级最高的可写对。
    // 这里**不**要求目标对已经 receiving：网络刚切过去时它只可能「可写」，
    // 强迫它先收包才允许切换等于永远不切换。
    const std::size_t best = BestWritableLocked(m_selected, false, now_ns);
    if (best == kNoSelection) {
        event.decision = IceSwitchDecision::kNoCandidate;
        event.reason = "no-writable-pair";
        return event;
    }
    // step5: 冷却期内只报告、不改选定对——这是防抖动的关键。
    if (!cooldown_ok) {
        event.decision = IceSwitchDecision::kCooldownBlocked;
        event.reason = "switch-cooldown";
        return event;
    }

    // step6: 提交切换（上层流/会话不变，只换远端地址）。
    DemoteSelectedLocked();
    m_selected = best;
    m_last_switch_ns = now_ns;
    ++m_generation;
    m_pairs[best].selected_since_ns = now_ns;
    m_pairs[best].state = IcePairState::kSelected;
    event.decision = IceSwitchDecision::kSwitch;
    event.to = m_pairs[best].remote;
    event.generation = m_generation;
    event.reason = "selected-pair-not-receiving";
    return event;
}

}  // namespace go2cpp::p2p
