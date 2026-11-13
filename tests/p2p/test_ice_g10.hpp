#pragma once

/**
 * @file test_ice_g10.hpp
 * @brief G10（RFC 8445 提名 + pair priority + checklist + 角色冲突）的决策层测试。
 * @details 本文件不注册独立的 CMake 目标：`cmake/Go2CppP2P.cmake` 不在 G10 的
 *          可改目录范围内，因此用例以头文件形式编入 `p2p_test_ice_switchover`，
 *          checks 计入该测试的 Summary。覆盖：
 *          1. pair priority 公式的 4 组边界值（G=D、G>D、D>G、0）与全 1 输入的截断；
 *          2. 角色切换后 G/D 互换、pair priority 重算；
 *          3. aggressive / regular 提名的状态机（kSucceeded → kNominated → kSelected）；
 *          4. 受控方收到 USE-CANDIDATE（先于/后于检查成功两种时序）；
 *          5. 角色冲突：双方 controlling / 双方 controlled 的 tie-breaker 裁决；
 *          6. checklist 推进：Frozen→Waiting→In-Progress→Succeeded/Failed、
 *             pacing 与「每对至少一个 transaction」；
 *          7. checklist 冻结/激活与失败重试。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "test_support.hpp"

namespace p2p_g10 {

using go2cpp::p2p::ComputePairPriority;
using go2cpp::p2p::IceNominationDecision;
using go2cpp::p2p::IceNominationMode;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IcePairSnapshot;
using go2cpp::p2p::IcePairState;
using go2cpp::p2p::IceRole;
using go2cpp::p2p::IceRoleConflictAction;
using go2cpp::p2p::IceSwitchoverConfig;

/// 1 毫秒对应的纳秒数（与 test_ice_switchover.cpp 保持一致）。
constexpr std::int64_t kMs = 1000 * 1000;
/// 时间轴起点：0 在控制器里是「从未」哨兵，测试必须避开。
constexpr std::int64_t kT0 = 1 * kMs;

inline go2cpp::p2p::Endpoint MakeEndpoint(std::uint16_t port) {
    const auto parsed = go2cpp::p2p::Endpoint::Parse("127.0.0.1:" + std::to_string(port));
    return parsed.has_value() ? *parsed : go2cpp::p2p::Endpoint();
}

/// 某条对的快照；不存在时返回默认快照（让断言自然失败而不是解空 optional）。
inline IcePairSnapshot SnapOf(const IcePairController& ice, const go2cpp::p2p::Endpoint& remote,
                              std::int64_t now_ns) {
    const auto pair = ice.Pair(remote, now_ns);
    return pair.has_value() ? *pair : IcePairSnapshot();
}

/// 场景 1：RFC 8445 §6.1.2.3 公式的边界值。
inline void TestPairPriorityBoundaries() {
    std::printf("[G10] pair priority boundaries\n");
    // G == D：tie 位必须为 0。
    P2P_CHECK(ComputePairPriority(0x1000U, 0x1000U) ==
              ((static_cast<std::uint64_t>(0x1000U) << 32U) + 0x2000ULL));
    // G > D：tie 位 1；2^32 乘在小者 D 上、2*MAX 用大者 G（=1000 → 2000）。
    P2P_CHECK(ComputePairPriority(1000U, 800U) ==
              ((static_cast<std::uint64_t>(800U) << 32U) + 2000ULL + 1ULL));
    // D > G：tie 位 0。
    P2P_CHECK(ComputePairPriority(800U, 1000U) ==
              ((static_cast<std::uint64_t>(800U) << 32U) + 2000ULL));
    // 0 边界：G=D=0 → 0；单边 0 时只剩 2*MAX + tie。
    P2P_CHECK(ComputePairPriority(0U, 0U) == 0ULL);
    P2P_CHECK(ComputePairPriority(0U, 100U) == 200ULL);
    P2P_CHECK(ComputePairPriority(100U, 0U) == 201ULL);
    // 交换 G/D 只差 tie 位（其余项完全相同）。
    P2P_CHECK(ComputePairPriority(1000U, 800U) == ComputePairPriority(800U, 1000U) + 1ULL);
    // MIN 主导：min 更大的 pair 一定更大，即便其 MAX 更小。
    P2P_CHECK(ComputePairPriority(2000U, 1999U) > ComputePairPriority(2000U, 800U));
    // 大值不与低 32 位混淆（0x80000000 vs 0x40000000）。
    P2P_CHECK(ComputePairPriority(0x80000000U, 0x40000000U) ==
              ((static_cast<std::uint64_t>(0x40000000U) << 32U) + 0x100000000ULL + 1ULL));
    // 全 1 输入：64 位无符号回绕后低 64 位固定为 0x1FFFFFFFE 前缀；
    // 这里只断言「与手算的无符号回绕一致」，防止实现偷偷用有符号运算。
    const std::uint64_t all_ones =
        (static_cast<std::uint64_t>(0xFFFFFFFFU) << 32U) + 0x1FFFFFFFEULL;
    P2P_CHECK(ComputePairPriority(0xFFFFFFFFU, 0xFFFFFFFFU) == all_ones);
}

/// 场景 2：角色切换后按新角色重算 pair priority（G/D 互换）。
inline void TestPairPriorityRoleSwap() {
    std::printf("[G10] pair priority role swap\n");
    IceSwitchoverConfig config;
    P2P_CHECK(config.role == IceRole::kControlling);
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto remote = MakeEndpoint(10000);
    P2P_CHECK(ice.AddPair(local, remote, 1000U, 800U));
    P2P_CHECK(!ice.AddPair(local, remote, 1000U, 800U));  // 重复注册是幂等失败
    P2P_CHECK(ice.size() == 1);

    IcePairSnapshot snapshot = SnapOf(ice, remote, kT0);
    P2P_CHECK(snapshot.priority == ComputePairPriority(1000U, 800U));
    P2P_CHECK(snapshot.local_candidate_priority == 1000U);
    P2P_CHECK(snapshot.remote_candidate_priority == 800U);
    P2P_CHECK(snapshot.state == IcePairState::kWaiting);

    // controlled 视角：G 变成对端、D 变成本端 → 优先级按 (800,1000) 重算，且比之前小 1（tie 位）。
    ice.SetRole(IceRole::kControlled, 7);
    snapshot = SnapOf(ice, remote, kT0);
    P2P_CHECK(ice.role() == IceRole::kControlled);
    P2P_CHECK(ice.tie_breaker() == 7);
    P2P_CHECK(snapshot.priority == ComputePairPriority(800U, 1000U));
    P2P_CHECK(snapshot.priority == ComputePairPriority(1000U, 800U) - 1ULL);
    // 重算只改排序依据，不改检查状态。
    P2P_CHECK(snapshot.state == IcePairState::kWaiting);
    P2P_CHECK(ice.config().role == IceRole::kControlled);
}

/// 场景 3：aggressive 提名 —— 直接提交 kNominated，选中后 kSelected。
inline void TestAggressiveNomination() {
    std::printf("[G10] aggressive nomination\n");
    IceSwitchoverConfig config;
    config.role = IceRole::kControlling;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto high = MakeEndpoint(10001);
    const auto low = MakeEndpoint(10002);
    P2P_CHECK(ice.AddPair(local, high, 1200U, 900U));
    P2P_CHECK(ice.AddPair(local, low, 1100U, 800U));
    ice.OnCheckSucceeded(high, kT0);
    ice.OnCheckSucceeded(low, kT0);
    P2P_CHECK(SnapOf(ice, high, kT0).state == IcePairState::kSucceeded);

    const auto event = ice.EvaluateNomination(kT0);
    P2P_CHECK(event.decision == IceNominationDecision::kNominate);
    P2P_CHECK(event.pair == high);  // 优先级更高的对先被提名
    P2P_CHECK(SnapOf(ice, high, kT0).state == IcePairState::kNominated);
    P2P_CHECK(SnapOf(ice, high, kT0).nominated);
    P2P_CHECK(SnapOf(ice, high, kT0).use_candidate_sent);
    P2P_CHECK(!SnapOf(ice, low, kT0).nominated);

    // 重复评估幂等：不再重复提名，也不换对。
    const auto again = ice.EvaluateNomination(kT0 + 10 * kMs);
    P2P_CHECK(again.decision == IceNominationDecision::kAlreadyNominated);
    P2P_CHECK(again.pair == high);

    // 选定：kNominated → kSelected。
    P2P_CHECK(ice.Select(high, kT0 + 20 * kMs));
    P2P_CHECK(SnapOf(ice, high, kT0 + 20 * kMs).state == IcePairState::kSelected);
    P2P_CHECK(SnapOf(ice, high, kT0 + 20 * kMs).selected);
    P2P_CHECK(ice.IsNominated(high));
    P2P_CHECK(ice.NominatedRemote() == high);
    // 选定后的周期检查成功不能把状态打回 Succeeded。
    ice.OnCheckSucceeded(high, kT0 + 30 * kMs);
    P2P_CHECK(SnapOf(ice, high, kT0 + 30 * kMs).state == IcePairState::kSelected);
}

/// 场景 4：regular 提名 —— 先只标记 USE-CANDIDATE，确认后才 kNominated。
inline void TestRegularNomination() {
    std::printf("[G10] regular nomination\n");
    IceSwitchoverConfig config;
    config.nomination_mode = IceNominationMode::kRegular;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto target = MakeEndpoint(10001);
    P2P_CHECK(ice.AddPair(local, target, 1200U, 900U));
    ice.OnCheckSucceeded(target, kT0);

    const auto event = ice.EvaluateNomination(kT0);
    P2P_CHECK(event.decision == IceNominationDecision::kNominate);
    P2P_CHECK(event.pair == target);
    // regular：状态仍是 Succeeded，只有「已发 USE-CANDIDATE」标志。
    P2P_CHECK(SnapOf(ice, target, kT0).state == IcePairState::kSucceeded);
    P2P_CHECK(!SnapOf(ice, target, kT0).nominated);
    P2P_CHECK(SnapOf(ice, target, kT0).use_candidate_sent);
    // 在途期间重复评估幂等。
    P2P_CHECK(ice.EvaluateNomination(kT0 + kMs).decision ==
              IceNominationDecision::kAlreadyNominated);

    // 收到该对的 Success 后确认提名。
    P2P_CHECK(ice.ConfirmNomination(target, kT0 + 2 * kMs));
    P2P_CHECK(SnapOf(ice, target, kT0 + 2 * kMs).state == IcePairState::kNominated);
    P2P_CHECK(SnapOf(ice, target, kT0 + 2 * kMs).nominated);
    P2P_CHECK(!ice.ConfirmNomination(target, kT0 + 3 * kMs));  // 已确认，幂等失败
    // 未提名过的对不能凭空确认。
    P2P_CHECK(!ice.ConfirmNomination(MakeEndpoint(10002), kT0));

    P2P_CHECK(ice.Select(target, kT0 + 4 * kMs));
    P2P_CHECK(SnapOf(ice, target, kT0 + 4 * kMs).state == IcePairState::kSelected);
}

/// 场景 5：受控方收到 USE-CANDIDATE（先于/后于检查成功两种时序）。
inline void TestControlledUseCandidate() {
    std::printf("[G10] controlled USE-CANDIDATE\n");
    IceSwitchoverConfig config;
    config.role = IceRole::kControlled;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto remote = MakeEndpoint(10001);
    P2P_CHECK(ice.AddPair(local, remote, 900U, 1200U));

    // 先收到检查请求（USE-CANDIDATE）再完成检查：只挂标记，不能跳过 Succeeded。
    ice.OnCheckSent(remote, kT0);
    P2P_CHECK(SnapOf(ice, remote, kT0).state == IcePairState::kInProgress);
    P2P_CHECK(ice.OnUseCandidate(remote, kT0 + kMs));
    P2P_CHECK(SnapOf(ice, remote, kT0 + kMs).state == IcePairState::kInProgress);
    P2P_CHECK(!SnapOf(ice, remote, kT0 + kMs).nominated);
    // 检查成功 → 补转 kNominated。
    ice.OnCheckSucceeded(remote, kT0 + 2 * kMs);
    P2P_CHECK(SnapOf(ice, remote, kT0 + 2 * kMs).state == IcePairState::kNominated);
    P2P_CHECK(SnapOf(ice, remote, kT0 + 2 * kMs).nominated);
    P2P_CHECK(ice.IsNominated(remote));

    // 受控方不提名，只等对端。
    P2P_CHECK(ice.EvaluateNomination(kT0).decision == IceNominationDecision::kNotControlling);
    // 选定后变 kSelected。
    P2P_CHECK(ice.Select(remote, kT0 + 3 * kMs));
    P2P_CHECK(SnapOf(ice, remote, kT0 + 3 * kMs).state == IcePairState::kSelected);
    // 未注册的地址不能提名。
    P2P_CHECK(!ice.OnUseCandidate(MakeEndpoint(10999), kT0));

    // 角色配错：controlling 端收到 USE-CANDIDATE 必须拒绝（应由 controlled 处理）。
    IceSwitchoverConfig controlling_config;
    IcePairController controlling(controlling_config);
    P2P_CHECK(controlling.AddPair(local, remote, 900U, 1200U));
    P2P_CHECK(!controlling.OnUseCandidate(remote, kT0));
}

/// 场景 6：角色冲突（RFC 8445 §7.3.1.1）。
inline void TestRoleConflict() {
    std::printf("[G10] role conflict\n");
    // 双方都 controlling：tie-breaker 小者让步。
    IceSwitchoverConfig a_config;
    a_config.role = IceRole::kControlling;
    a_config.tie_breaker = 100;
    IcePairController a(a_config);
    IceSwitchoverConfig b_config;
    b_config.role = IceRole::kControlling;
    b_config.tie_breaker = 200;
    IcePairController b(b_config);
    P2P_CHECK(a.role() == IceRole::kControlling);
    P2P_CHECK(b.role() == IceRole::kControlling);

    // A 收到 B 的 ICE-CONTROLLING(tie=200)：A 的 tie 更小 → 转 controlled。
    P2P_CHECK(a.OnPeerRole(IceRole::kControlling, 200) ==
              IceRoleConflictAction::kSwitchToControlled);
    P2P_CHECK(a.role() == IceRole::kControlled);
    // B 收到 A 的 ICE-CONTROLLING(tie=100)：B 更大 → 保持 controlling 并回 487。
    P2P_CHECK(b.OnPeerRole(IceRole::kControlling, 100) == IceRoleConflictAction::kSend487);
    P2P_CHECK(b.role() == IceRole::kControlling);
    // 冲突修复后双方角色互补，最终一致。
    P2P_CHECK(a.OnPeerRole(IceRole::kControlling, 200) == IceRoleConflictAction::kNone);

    // 双方都 controlled：tie-breaker 大者升为 controlling。
    IceSwitchoverConfig c_config;
    c_config.role = IceRole::kControlled;
    c_config.tie_breaker = 300;
    IcePairController c(c_config);
    IceSwitchoverConfig d_config;
    d_config.role = IceRole::kControlled;
    d_config.tie_breaker = 200;
    IcePairController d(d_config);
    P2P_CHECK(c.OnPeerRole(IceRole::kControlled, 200) ==
              IceRoleConflictAction::kSwitchToControlling);
    P2P_CHECK(c.role() == IceRole::kControlling);
    P2P_CHECK(d.OnPeerRole(IceRole::kControlled, 300) == IceRoleConflictAction::kSend487);
    P2P_CHECK(d.role() == IceRole::kControlled);
    // 相等 tie-breaker：双方都回 487（保持原角色），由上层重试/随机化解决。
    P2P_CHECK(d.OnPeerRole(IceRole::kControlled, 200) == IceRoleConflictAction::kSend487);
    P2P_CHECK(d.role() == IceRole::kControlled);

    // 冲突切换必须重算 pair priority（G/D 互换），否则 checklist 顺序还是旧的。
    IceSwitchoverConfig e_config;
    e_config.role = IceRole::kControlling;
    e_config.tie_breaker = 1;
    IcePairController e(e_config);
    const auto local = MakeEndpoint(9000);
    const auto remote = MakeEndpoint(10001);
    P2P_CHECK(e.AddPair(local, remote, 1000U, 800U));
    P2P_CHECK(SnapOf(e, remote, kT0).priority == ComputePairPriority(1000U, 800U));
    P2P_CHECK(e.OnPeerRole(IceRole::kControlling, 2) ==
              IceRoleConflictAction::kSwitchToControlled);
    P2P_CHECK(e.role() == IceRole::kControlled);
    P2P_CHECK(SnapOf(e, remote, kT0).priority == ComputePairPriority(800U, 1000U));
}

/// 场景 7：checklist 推进 —— 状态机、pacing、每对至少一个 transaction。
inline void TestChecklistProgress() {
    std::printf("[G10] checklist progress\n");
    IceSwitchoverConfig config;
    config.checklist.enabled = true;
    config.checklist.max_in_progress = 1;
    config.checklist.max_transactions = 3;
    config.checklist.pacing_interval = 10 * std::chrono::milliseconds(1);
    config.max_check_failures = 2;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto a = MakeEndpoint(10001);
    const auto b = MakeEndpoint(10002);
    const auto c = MakeEndpoint(10003);
    P2P_CHECK(ice.AddPair(local, a, 900));
    P2P_CHECK(ice.AddPair(local, b, 800));
    P2P_CHECK(ice.AddPair(local, c, 700));
    // checklist 启用后新对全部 Frozen（RFC 8445 §6.1.2.6）。
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kFrozen);
    P2P_CHECK(SnapOf(ice, b, kT0).state == IcePairState::kFrozen);
    P2P_CHECK(SnapOf(ice, c, kT0).state == IcePairState::kFrozen);

    // 第一轮：最高优先级 A 被解冻（Waiting），尚未发送。
    auto next = ice.NextChecklistCheck(kT0);
    P2P_CHECK(next.has_value() && *next == a);
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kWaiting);
    ice.OnCheckSent(a, kT0);
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kInProgress);
    // 在途已满：max_in_progress=1 → 不再给新目标。
    P2P_CHECK(!ice.NextChecklistCheck(kT0).has_value());

    // A 成功；顺序推进到 B。
    ice.OnCheckSucceeded(a, kT0 + 1 * kMs);
    P2P_CHECK(SnapOf(ice, a, kT0 + 1 * kMs).state == IcePairState::kSucceeded);
    next = ice.NextChecklistCheck(kT0 + 11 * kMs);
    P2P_CHECK(next.has_value() && *next == b);
    ice.OnCheckSent(b, kT0 + 11 * kMs);
    // B 失败一次（未达 max_check_failures=2）→ 回到 Waiting 以便重试。
    ice.OnCheckFailed(b, kT0 + 12 * kMs);
    P2P_CHECK(SnapOf(ice, b, kT0 + 12 * kMs).state == IcePairState::kWaiting);
    // pacing：B 的检查在 11ms 发出，14ms 时不足 10ms 间隔 → 本轮没有目标；
    // 同时 C 被 B 顺序推进挡住（B 还在 Waiting 且事务未耗尽）。
    P2P_CHECK(!ice.NextChecklistCheck(kT0 + 14 * kMs).has_value());
    P2P_CHECK(SnapOf(ice, c, kT0 + 14 * kMs).state == IcePairState::kFrozen);
    // pacing 到了才重新放行 B；第二次失败达到阈值 → Failed。
    next = ice.NextChecklistCheck(kT0 + 21 * kMs);
    P2P_CHECK(next.has_value() && *next == b);
    ice.OnCheckSent(b, kT0 + 21 * kMs);
    ice.OnCheckFailed(b, kT0 + 22 * kMs);
    P2P_CHECK(SnapOf(ice, b, kT0 + 22 * kMs).state == IcePairState::kFailed);
    P2P_CHECK(SnapOf(ice, b, kT0 + 22 * kMs).checks_failed == 2);
    P2P_CHECK(!SnapOf(ice, b, kT0 + 22 * kMs).writable);

    // C 被轮到：即使排在最后，也不允许被 A/B 饿死（每对至少一个 transaction）。
    next = ice.NextChecklistCheck(kT0 + 30 * kMs);
    P2P_CHECK(next.has_value() && *next == c);
    ice.OnCheckSent(c, kT0 + 30 * kMs);
    P2P_CHECK(SnapOf(ice, c, kT0 + 30 * kMs).state == IcePairState::kInProgress);
    P2P_CHECK(SnapOf(ice, c, kT0 + 30 * kMs).checks_sent == 1);
    ice.OnCheckSucceeded(c, kT0 + 31 * kMs);
    P2P_CHECK(SnapOf(ice, c, kT0 + 31 * kMs).state == IcePairState::kSucceeded);

    // 三对都至少发过一个 transaction。
    P2P_CHECK(SnapOf(ice, a, kT0 + 31 * kMs).checks_sent >= 1);
    P2P_CHECK(SnapOf(ice, b, kT0 + 31 * kMs).checks_sent >= 1);
    P2P_CHECK(SnapOf(ice, c, kT0 + 31 * kMs).checks_sent >= 1);
    // 没有 Waiting/Frozen 的对 → 本轮没有可推进目标。
    P2P_CHECK(!ice.NextChecklistCheck(kT0 + 40 * kMs).has_value());
    // 已成功的对再失败一次：不降级（否则会把可用路径误判为不可用）。
    ice.OnCheckFailed(c, kT0 + 41 * kMs);
    P2P_CHECK(SnapOf(ice, c, kT0 + 41 * kMs).state == IcePairState::kSucceeded);
    P2P_CHECK(SnapOf(ice, c, kT0 + 41 * kMs).writable);
}

/// 场景 8：checklist 冻结/激活；AddPair 与激活的交互。
inline void TestChecklistFreezeActivate() {
    std::printf("[G10] checklist freeze/activate\n");
    IceSwitchoverConfig config;
    config.checklist.enabled = true;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const auto a = MakeEndpoint(10001);
    const auto b = MakeEndpoint(10002);
    P2P_CHECK(ice.AddPair(local, a, 900));
    P2P_CHECK(ice.AddPair(local, b, 800));
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kFrozen);

    // 激活：全部 Frozen → Waiting（候选集收齐后调用）。
    ice.ActivateChecklist();
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kWaiting);
    P2P_CHECK(SnapOf(ice, b, kT0).state == IcePairState::kWaiting);

    // 冻结：Waiting/In-Progress → Frozen；已成功的对不冻结。
    ice.OnCheckSent(a, kT0);
    ice.OnCheckSucceeded(b, kT0);
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kInProgress);
    ice.FreezeChecklist();
    P2P_CHECK(SnapOf(ice, a, kT0).state == IcePairState::kFrozen);
    P2P_CHECK(SnapOf(ice, b, kT0).state == IcePairState::kSucceeded);

    // checklist 关闭（默认）时旧行为不变：AddPair 直接 Waiting，NextChecklistCheck 不工作。
    IceSwitchoverConfig legacy;
    IcePairController legacy_ice(legacy);
    P2P_CHECK(legacy_ice.AddPair(local, a, 900));
    P2P_CHECK(SnapOf(legacy_ice, a, kT0).state == IcePairState::kWaiting);
    P2P_CHECK(!legacy_ice.NextChecklistCheck(kT0).has_value());
    P2P_CHECK(legacy_ice.DueProbeTargets(kT0).size() == 1);  // 旧接口仍可用
}

/// 场景 9：确定性随机操作序列下的状态机不变量（1000 步压测，无外部依赖）。
inline void TestRandomizedStateMachineInvariants() {
    std::printf("[G10] randomized invariants\n");
    IceSwitchoverConfig config;
    config.checklist.enabled = true;
    config.checklist.max_in_progress = 2;
    config.checklist.pacing_interval = 1 * std::chrono::milliseconds(1);
    config.checklist.max_transactions = 4;
    config.max_check_failures = 2;
    IcePairController ice(config);
    const auto local = MakeEndpoint(9000);
    const go2cpp::p2p::Endpoint remotes[6] = {
        MakeEndpoint(10001), MakeEndpoint(10002), MakeEndpoint(10003),
        MakeEndpoint(10004), MakeEndpoint(10005), MakeEndpoint(10006)};
    // 候选优先级刻意包含相等/大小交错，让 pair priority 的 tie 位被随机覆盖。
    const std::uint32_t candidate_priorities[6] = {0U, 100U, 100U, 0x40000000U, 0x40000000U, 7U};
    for (std::size_t index = 0; index < 6; ++index) {
        P2P_CHECK(ice.AddPair(local, remotes[index], candidate_priorities[index],
                              candidate_priorities[(index + 1) % 6]));
    }

    std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
    auto next = [&rng]() {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        return rng >> 33;
    };
    std::int64_t now = kT0;
    for (int step = 0; step < 1000; ++step) {
        now += static_cast<std::int64_t>(next() % 4) * kMs;
        const go2cpp::p2p::Endpoint& target = remotes[next() % 6];
        switch (next() % 9) {
            case 0:
                ice.OnCheckSent(target, now);
                break;
            case 1:
                ice.OnCheckSucceeded(target, now);
                break;
            case 2:
                ice.OnCheckFailed(target, now);
                break;
            case 3:
                ice.OnUseCandidate(target, now);
                break;
            case 4:
                (void)ice.EvaluateNomination(now);
                break;
            case 5:
                (void)ice.Select(target, now);
                break;
            case 6:
                (void)ice.NextChecklistCheck(now);
                break;
            case 7:
                (void)ice.Evaluate(now);
                break;
            case 8:
                if ((next() & 1U) == 0U) {
                    ice.FreezeChecklist();
                } else {
                    ice.ActivateChecklist();
                }
                break;
        }
        // 每步校验全部快照的全局不变量。
        const std::vector<IcePairSnapshot> snapshot = ice.Snapshot(now);
        int selected_count = 0;
        for (const IcePairSnapshot& pair : snapshot) {
            if (pair.selected) {
                ++selected_count;
                P2P_CHECK(pair.state == IcePairState::kSelected);
            }
            if (pair.nominated) {
                P2P_CHECK(pair.writable);
            }
            if (pair.state == IcePairState::kNominated) {
                P2P_CHECK(pair.writable);
            }
            if (pair.state == IcePairState::kFrozen) {
                P2P_CHECK(!pair.writable);
            }
        }
        P2P_CHECK(selected_count <= 1);
    }
}

/// G10 全部用例入口。
inline void Run() {
    TestPairPriorityBoundaries();
    TestPairPriorityRoleSwap();
    TestAggressiveNomination();
    TestRegularNomination();
    TestControlledUseCandidate();
    TestRoleConflict();
    TestChecklistProgress();
    TestChecklistFreezeActivate();
    TestRandomizedStateMachineInvariants();
}

}  // namespace p2p_g10
