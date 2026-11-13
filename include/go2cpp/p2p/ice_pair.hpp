#pragma once

/**
 * @file ice_pair.hpp
 * @brief ICE 候选对的运行时状态，以及「候选对热切换」（连接迁移）的决策引擎。
 * @details 本模块只做**决策**，不碰 socket：它把「哪条路径可写、哪条路径还在
 *          收包、要不要换路径」抽成可以注入时钟的纯逻辑，因此能被单元测试
 *          以纳秒精度驱动，也不会让 P2PChannel 的收发热路径背上额外耦合。
 *
 *          **为什么需要它**：`P2PChannel` 原本在 `Connect()` 里做完连通性检查
 *          就把 `peer` 锁死在一个地址上；网络切换（WiFi→4G、NAT 重绑定、端口
 *          映射过期）后该地址失效，只能断开重连。WebRTC 的做法是**同一连接内
 *          换候选对**（`p2p/base/basic_ice_controller.cc` 的
 *          `SelectConnection`/`ShouldSwitchConnection`，`p2p/base/connection.h`
 *          的 `writable()`/`receiving()`），上层传输（DTLS/SCTP/媒体流）完全
 *          不感知。本文件实现同样的两个状态与切换判定。
 *
 *          **两个状态的语义**（与 WebRTC `Connection::writable()`/
 *          `Connection::receiving()` 对齐）：
 *
 *          | 状态 | 判定 | 含义 | 用途 |
 *          |------|------|------|------|
 *          | `writable` | 该对**曾收到过**成功的 STUN 检查响应（或对端检查请求） | 发出的包能到达对端 | 有资格被选为切换目标 |
 *          | `receiving` | 最近 `no_receive_timeout` 内收到过该对的任意包 | 对端的包还能回来 | 判定「当前对已死」 |
 *
 *          **切换判定**（`Evaluate()`）：
 *          1. 当前选定对 `receiving == true` → 不动（可选回切，默认关闭）；
 *          2. 当前选定对 `receiving == false` → 切到**优先级最高的 writable 对**；
 *          3. 切换受 `switch_cooldown` 约束，冷却期内只报告 `kCooldownBlocked`，
 *             不改选定对（防止抖动）；
 *          4. 选定对刚被切换时有一个 `no_receive_timeout` 的宽限期
 *             （`selected_since_ns` 参与 receiving 起点计算），否则新对会因为
 *             「切换瞬间还没收到包」立刻又被判死，形成切来切去的振荡。
 *
 *          **G10：提名 + pair priority + checklist + 角色冲突**（RFC 8445）。
 *          本文件原先只有「四态 + 探测调度」，没有 pair 排序、没有提名、没有角色，
 *          与 RFC 8445 的差距见 `important_docs/webRTC/02-ice-stun-turn.md`
 *          §4.3/§5/§7/§8。本轮补齐的是**决策层**（不碰 socket，仍可注入时钟做
 *          纳秒级单测）：
 *
 *          | RFC | 机制 | 本文件的落点 |
 *          |-----|------|--------------|
 *          | §6.1.2.3 | `pair priority = 2^32·MIN(G,D) + 2·MAX(G,D) + (G>D)` | `ComputePairPriority()` + `AddPair(local,remote,local_prio,remote_prio)` |
 *          | §6.1.2.6 | Checklist 五态 Frozen/Waiting/In-Progress/Succeeded/Failed | `IcePairState` + `NextChecklistCheck()` |
 *          | §6.1.2.4 | 顺序推进（低优先级对在高优先级对出结果前保持 Frozen） | `IceChecklistConfig::prune_lower_priority` |
 *          | §8.1.1 | aggressive / regular nomination | `IceNominationMode` + `EvaluateNomination()` / `OnUseCandidate()` |
 *          | §7.3.1.1 | 角色冲突：双方同角色时按 tie-breaker 让一方切换 | `OnPeerRole()` |
 *
 *          状态机（checklist + 提名）：
 *          ```text
 *          Frozen ──激活/轮到──► Waiting ──发检查──► In-Progress
 *                              ▲                     │
 *                              └──失败(<阈值)────────┤
 *                                                    ├──成功──► Succeeded
 *                                                    └──失败(≥阈值)──► Failed
 *          Succeeded ──USE-CANDIDATE──► Nominated ──选定──► Selected
 *          ```
 *          不变量：
 *          - 同一时刻最多一条 `state == kSelected`（切换/选定时旧选定对会被降级）；
 *          - 通过提名路径（`EvaluateNomination()`/`OnUseCandidate()` → `Select()`）
 *            选定的 pair 一定 `writable`；旧 `Select()` 接口允许直接选定尚未成功的对
 *            （`P2PChannel` 的建链路径），此时 `nominated == false`；
 *          - `nominated == true` 蕴含曾成功检查（`writable == true`）；
 *          - `kFrozen` 只由「checklist 启用后的 `AddPair()`」「`FreezeChecklist()`」
 *            「顺序推进挡住的候选」产生；`writable` 的 pair 不会被冻结。
 *
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"

namespace go2cpp::p2p {

/// 候选对状态（RFC 8445 §6.1.2.6 的五态 + 提名的两态）。
enum class IcePairState : std::uint8_t {
    kFrozen = 0,      ///< checklist 中尚未解冻（有更高优先级对未出结果）。
    kWaiting = 1,     ///< 已解冻，尚未发出检查。
    kInProgress = 2,  ///< 已发出检查，等待响应。
    kSucceeded = 3,   ///< 至少一次检查成功（`writable == true`）。
    kFailed = 4,      ///< 连续失败达到阈值且从未成功（降频重试，不永久放弃）。
    kNominated = 5,   ///< 已带 USE-CANDIDATE 提名，等待选中。
    kSelected = 6,    ///< 当前选定对。
};

/// 状态名（日志/测试用）。
const char* IcePairStateName(IcePairState state) noexcept;

/// ICE 角色（RFC 8445 §6.1.1）。
enum class IceRole : std::uint8_t {
    kControlling = 0,  ///< 主动方：负责发起检查与提名。
    kControlled = 1,   ///< 被动方：等对端的 USE-CANDIDATE 后提名。
};

/// 角色名（日志/测试用）。
const char* IceRoleName(IceRole role) noexcept;

/// 提名模式（RFC 8445 §8.1.1）。
enum class IceNominationMode : std::uint8_t {
    kAggressive = 0,  ///< 每次成功检查都可直接提名（检查请求带 USE-CANDIDATE）。
    kRegular = 1,     ///< 先按优先级选候选，再单独发 USE-CANDIDATE 并等确认。
};

/// 提名模式名（日志/测试用）。
const char* IceNominationModeName(IceNominationMode mode) noexcept;

/// 角色冲突处理动作（RFC 8445 §7.3.1.1）。
enum class IceRoleConflictAction : std::uint8_t {
    kNone = 0,                 ///< 无冲突（双方角色不同）。
    kSwitchToControlled = 1,   ///< 自己是 controlling 且 tie-breaker 较小：让步转 controlled。
    kSwitchToControlling = 2,  ///< 自己是 controlled 且 tie-breaker 较大：升为 controlling。
    kSend487 = 3,              ///< 保持原角色，回 487（Role Conflict）让对端让步。
};

/// 角色冲突动作名（日志/测试用）。
const char* IceRoleConflictActionName(IceRoleConflictAction action) noexcept;

/// 提名评估结论（RFC 8445 §8.1.1）。
enum class IceNominationDecision : std::uint8_t {
    kNone = 0,             ///< 没有可提名的、已成功的 pair。
    kNominate = 1,         ///< 提名 `IceNominationEvent::pair`（发出/确认 USE-CANDIDATE）。
    kAlreadyNominated = 2, ///< 已有提名（或 regular 的提名正在进行），等确认/选中。
    kNotControlling = 3,   ///< 本端是 controlled，提名由对端发起。
};

/// 提名结论名（日志/测试用）。
const char* IceNominationDecisionName(IceNominationDecision decision) noexcept;

/// 一次提名评估的结果。
struct IceNominationEvent {
    IceNominationDecision decision = IceNominationDecision::kNone;
    Endpoint pair;               ///< `kNominate`/`kAlreadyNominated` 时是目标 pair 的远端。
    const char* reason = "";     ///< 静态字符串，生命周期 = 程序（不分配）。
};

/**
 * @brief RFC 8445 §6.1.2.3 的 pair priority。
 *
 * @param controlling_priority [in] G：controlling 方候选的 priority
 *        （按 §5.1.2.1 公式算出的 32 位值，典型上限 2^31-1）。
 * @param controlled_priority  [in] D：controlled 方候选的 priority，取值范围同上。
 *
 * @return `2^32 * MIN(G,D) + 2 * MAX(G,D) + (G > D ? 1 : 0)`：
 * - 值越大越优先；调用方**必须**按降序排列 checklist；
 * - 相等时由调用方按注册顺序（稳定排序）打破平局，**不要**再引入别的权重。
 *
 * ## 定位
 * 这是本文件唯一允许的「pair 排序真源」。原先 `p2p_channel.cpp` 的
 * `SortEndpointsByRemotePriority` 只按远端自身 priority 排序，丢掉了 G/D 的
 * 2^32/2 系数与 tie-break 位——双方对同一条路径可能排出相反的优先级，
 * 表现就是「双端各自选中不同 pair」。
 *
 * ## 步骤
 * step1. 取 MIN/MAX（避免 2^32 乘到较大者上）；
 * step2. 64 位无符号运算算 `MIN << 32 + 2*MAX + tie`；
 * step3. tie 位只在 `G > D` 时为 1（严格大于，`G == D` 为 0）。
 *
 * ## 并发/失败语义
 * - 纯函数、`noexcept`、无分配，可在任意线程调用。
 * - 输入是 §5.1.2.1 产生的候选优先级（≤ 2^31-1）时结果 < 2^63，永不回绕；
 *   对 > 2^31 的病态输入按 64 位无符号回绕（与 libwebrtc 的 uint64 加法一致）。
 */
std::uint64_t ComputePairPriority(std::uint32_t controlling_priority,
                                  std::uint32_t controlled_priority) noexcept;

/**
 * @brief Checklist 推进参数（RFC 8445 §6.1.2.6 的 pacing / 顺序推进）。
 *
 * @details 默认 `enabled == false`：旧的 `DueProbeTargets()` 行为与四态语义
 *          完全不变（新增能力必须显式打开，避免回归）。打开后 `AddPair()` 把
 *          新对置为 `kFrozen`，由 `NextChecklistCheck()` 按优先级顺序逐个解冻。
 *
 *          **为什么需要 `max_transactions`**：只按「高优先级没出结果就冻结低优先级」
 *          会让一个黑洞地址把 checklist 永远卡在第一条对（低优先级对永远发不出
 *          检查）。给每对设事务上限后，高优先级对耗尽后转 `kFailed`，低优先级对
 *          必然被轮到——这就是「每对至少一个 transaction」的实现方式。
 */
struct IceChecklistConfig {
    /// 是否启用 checklist 状态机（`NextChecklistCheck()`/`ActivateChecklist()` 生效）。
    bool enabled = false;
    /// 同时允许在途的检查对数；0 按 1 处理。
    std::uint32_t max_in_progress = 1;
    /// 相邻两次检查的最小间隔（pacing）；0 表示不节流。
    std::chrono::milliseconds pacing_interval{50};
    /// 每对最多允许的检查事务数（达到且未成功 → `kFailed`）；0 表示不限制。
    std::uint32_t max_transactions = 6;
    /// 低优先级对顺序推进：高优先级对未出结果前，低优先级对保持 `kFrozen`。
    bool prune_lower_priority = true;
};

/**
 * @brief 热切换参数。
 *
 * @details 默认值按「WebRTC 量级 + 移动网络抖动」取值：WebRTC 用
 *          `Connection::receiving_timeout_`（由 ping 周期推导，量级 1s）判定
 *          receiving；这里默认取 1s，并把回切默认关掉（WebRTC 的
 *          `basic_ice_controller` 也不主动回切到优先级更高的旧对，
 *          否则弱网下会因为「时通时不通」而反复换路径）。
 */
struct IceSwitchoverConfig {
    /// 总开关；关闭时 `Evaluate()` 恒返回 `kNone`，P2PChannel 不发任何探测包。
    bool enabled = true;
    /**
     * @brief 「不接收」阈值：超过这么久没收到该对的任何包就判 `receiving == false`。
     * @details 0 表示禁用该判定（永不因超时切换）；负值按 0 处理。
     */
    std::chrono::milliseconds no_receive_timeout{1000};
    /// 是否允许回切到优先级更高的旧对（原对恢复后）。默认关闭以避免抖动。
    bool allow_switch_back = false;
    /// 切换冷却期：两次切换之间的最小间隔；0 表示不限制。
    std::chrono::milliseconds switch_cooldown{2000};
    /// 主动探测间隔：周期性向所有已注册对发 STUN 检查，用来刷新 writable/receiving。
    std::chrono::milliseconds probe_interval{500};
    /// 连续失败达到该次数且从未成功 → `kFailed`（探测降频）。0 表示不降级。
    std::uint32_t max_check_failures = 3;
    /// 失败对的探测间隔倍数（>=1），避免对黑洞地址持续打满。
    std::uint32_t failed_probe_backoff = 2;
    /// 最多注册的候选对数；超出后 `AddPair()` 返回 false。
    std::size_t max_pairs = 32;
    /// 本端 ICE 角色（RFC 8445 §6.1.1）。默认 controlling 与旧行为一致。
    IceRole role = IceRole::kControlling;
    /// 角色冲突用的 64 位 tie-breaker（RFC 8445 §7.3.1.1）。
    std::uint64_t tie_breaker = 0;
    /// 提名模式（RFC 8445 §8.1.1）。
    IceNominationMode nomination_mode = IceNominationMode::kAggressive;
    /// Checklist 状态机与 pacing 参数。
    IceChecklistConfig checklist;
};

/// 一次评估的结论。
enum class IceSwitchDecision : std::uint8_t {
    kNone = 0,             ///< 无需动作（当前对健康，或功能关闭）。
    kSwitch = 1,           ///< 当前对已死，切到另一条可写对。
    kSwitchBack = 2,       ///< 回切到恢复了的更优旧对（需 `allow_switch_back`）。
    kCooldownBlocked = 3,  ///< 本应切换，但冷却期未过；选定对**未**改变。
    kNoCandidate = 4,      ///< 当前对已死且没有可写的备用对（只能等）。
};

/// 结论名（日志/测试用）。
const char* IceSwitchDecisionName(IceSwitchDecision decision) noexcept;

/// 候选对的只读快照（`receiving` 已按传入的 `now_ns` 求值）。
struct IcePairSnapshot {
    Endpoint local;              ///< 本地端点（候选）。
    Endpoint remote;             ///< 对端端点（候选）。
    std::uint64_t priority = 0;  ///< 组合优先级（RFC 8445 §6.1.2.3 的 pair priority），越大越优。
    /// 本地候选自身的 priority（G 或 D，取决于本端角色；旧注册接口为 0）。
    std::uint32_t local_candidate_priority = 0;
    /// 远端候选自身的 priority（与 `local_candidate_priority` 对称；旧接口为 0）。
    std::uint32_t remote_candidate_priority = 0;
    IcePairState state = IcePairState::kWaiting;
    bool writable = false;   ///< 能发：该对曾成功完成检查。
    bool receiving = false;  ///< 能收：最近 `no_receive_timeout` 内收到过包。
    bool selected = false;   ///< 是否是当前选定对。
    bool nominated = false;  ///< 是否已被 USE-CANDIDATE 提名（含已选定）。
    bool use_candidate_sent = false;  ///< 本端是否已向该对发过 USE-CANDIDATE。
    std::int64_t last_receive_ns = 0;   ///< 最近收包时刻（steady_clock 纳秒；0=从未）。
    std::int64_t selected_since_ns = 0; ///< 被选为当前对的时刻（0=从未被选）。
    std::uint64_t checks_sent = 0;
    std::uint64_t checks_succeeded = 0;
    std::uint64_t checks_failed = 0;
    double rtt_ms = 0.0;  ///< 检查响应 RTT（EWMA；0=无样本）。
};

/// 一次 `Evaluate()` 的结果（同时描述「实际发生了什么」）。
struct IceSwitchEvent {
    IceSwitchDecision decision = IceSwitchDecision::kNone;
    Endpoint from;  ///< 切换前选定对的远端；`kNone`/`kNoCandidate` 时可能无效。
    Endpoint to;    ///< 切换后选定对的远端；仅 `kSwitch`/`kSwitchBack` 有效。
    std::uint64_t generation = 0;  ///< 切换后的代数（每次真正切换 +1）。
    const char* reason = "";       ///< 静态字符串，生命周期 = 程序（不分配）。
};

/**
 * @brief 候选对集合 + 热切换决策器 + checklist/提名/角色状态机。
 *
 * @details 线程模型：所有公开方法线程安全（内部互斥量）。设计上只应由
 *          「接收线程」驱动 `Evaluate()`/`OnXxx()`；`Snapshot()`/`Selected()`
 *          可从任意线程调用。互斥量与数据同处一个 cacheline 组，未竞争时
 *          一次加解锁约 20ns，相对一次 UDP 收发的 ~1μs 可忽略。
 *
 *          状态机不变量：
 *          - `writable == true` 蕴含 `state ∈ {kSucceeded, kNominated, kSelected}`；
 *          - 选定对的 `selected_since_ns != 0` 且 `state == kSelected`；
 *          - `generation()` 只增不减，且只在 `kSwitch`/`kSwitchBack` 时递增；
 *          - `nominated == true` 蕴含曾成功检查（`writable == true`）；
 *          - `kFrozen` 只由 checklist 启用后的 `AddPair()`/`FreezeChecklist()` 产生。
 */
class IcePairController {
public:
    explicit IcePairController(IceSwitchoverConfig config = IceSwitchoverConfig());

    IcePairController(const IcePairController&) = delete;
    IcePairController& operator=(const IcePairController&) = delete;

    /**
     * @brief 注册一条候选对（旧接口：调用方直接给 pair priority）。
     * @param local  [in] 本地端点；必须有效。
     * @param remote [in] 对端端点；必须有效，且是切换时 `peer` 的取值。
     * @param priority [in] 组合优先级（RFC 8445 §6.1.2.3），越大越优。
     * @return true 注册成功；false 端点无效 / 重复 / 超过 `max_pairs`。
     * @note 重复注册（local+remote 相同）是幂等的失败，不改变已有状态。
     *       本接口不知道两端候选自身的 priority，因此 `SetRole()` 不会重算它；
     *       要按角色自动换算请用四参重载。
     */
    bool AddPair(const Endpoint& local, const Endpoint& remote, std::uint64_t priority);

    /**
     * @brief 注册一条候选对（按 RFC 8445 §6.1.2.3 从两端候选 priority 算 pair priority）。
     *
     * @param local  [in] 本地端点；必须有效。
     * @param remote [in] 对端端点；必须有效。
     * @param local_candidate_priority  [in] 本地候选自身的 priority（§5.1.2.1）。
     * @param remote_candidate_priority [in] 远端候选自身的 priority（§5.1.2.1）。
     *
     * @return true 注册成功；false 端点无效 / 重复 / 超过 `max_pairs`。
     *
     * @note 计算用**当前角色**：controlling 时 G=local、D=remote；controlled 时
     *       G=remote、D=local。`SetRole()`/`OnPeerRole()` 切换角色后会对所有
     *       用本重载注册的对**重算**优先级（这正是角色冲突后 checklist 顺序
     *       跟着变的依据）。
     */
    bool AddPair(const Endpoint& local, const Endpoint& remote,
                 std::uint32_t local_candidate_priority,
                 std::uint32_t remote_candidate_priority);

    /// 清空所有候选对与选定状态（重新收集候选时调用）。`generation()` 不变。
    void Clear() noexcept;

    /**
     * @brief 显式选定一条已注册的对（连接建立时调用）。
     * @return true 已选定；false 该对未注册。
     * @note 这是「建链」而非「切换」：不增加 `generation()`，不更新冷却期。
     *       若该对已 `kSucceeded`/`kNominated`，状态转 `kSelected`。
     */
    bool Select(const Endpoint& remote, std::int64_t now_ns);

    /// 记录在该对上收到任意包（数据/检查请求/检查响应）。
    void OnPacketReceived(const Endpoint& remote, std::int64_t now_ns);

    /// 记录向该对发出一次检查（更新探测调度、`checks_sent` 与 checklist 状态）。
    void OnCheckSent(const Endpoint& remote, std::int64_t now_ns);

    /// 记录该对一次检查成功：标记 writable + receiving，更新 RTT 与 checklist 状态。
    void OnCheckSucceeded(const Endpoint& remote, std::int64_t now_ns, double rtt_ms = 0.0);

    /// 记录该对一次检查失败（仅统计；`kFailed` 只在从未成功且连续失败时置位）。
    void OnCheckFailed(const Endpoint& remote, std::int64_t now_ns);

    /// 当前 ICE 角色。
    IceRole role() const;

    /// 当前 tie-breaker（RFC 8445 §7.3.1.1）。
    std::uint64_t tie_breaker() const;

    /**
     * @brief 设置本端角色与 tie-breaker，并按新角色重算已知候选优先级的 pair priority。
     * @param role        [in] controlling / controlled。
     * @param tie_breaker [in] 64 位随机值；冲突时较大者保持 controlling。
     * @note 不改变 pair 的检查状态，只改排序依据。
     */
    void SetRole(IceRole role, std::uint64_t tie_breaker);

    /// 当前提名模式。
    IceNominationMode nomination_mode() const;

    /// 设置提名模式（RFC 8445 §8.1.1）。
    void SetNominationMode(IceNominationMode mode);

    /**
     * @brief 收到对端检查请求携带的角色属性后做冲突修复（RFC 8445 §7.3.1.1）。
     *
     * @param peer_role         [in] 对端声明的角色（ICE-CONTROLLING / ICE-CONTROLLED）。
     * @param peer_tie_breaker  [in] 对端声明的 64 位 tie-breaker。
     *
     * @return
     * - `kSwitchToControlled`：本端已从 controlling 改为 controlled（并已重算 pair
     *   优先级）——调用方**必须**给对端回 487，后续检查按新角色处理；
     * - `kSwitchToControlling`：本端已从 controlled 升为 controlling——调用方
     *   **必须**回 487，并开始承担提名；
     * - `kSend487`：角色冲突但本端 tie-breaker 更大/相等，保持原角色，回 487
     *   让对端切换——调用方**不要**改本端角色；
     * - `kNone`：双方角色互补，没有冲突——调用方按正常请求处理。
     *
     * ## 定位
     * 双方都被配置成 controlling（或都 controlled）时，如果不修复，两端都会
     * 提名、各自选中不同 pair，ICE 永远收敛不到同一条路径。这是「双端都
     * CONTROLLING」场景的唯一修复点。
     *
     * ## 步骤
     * step1. 角色不同 → `kNone`；
     * step2. 双方都 controlling：比较 tie-breaker，小者转 controlled；
     *         大者/相等者保持 controlling 并回 487；
     * step3. 双方都 controlled：比较 tie-breaker，大者升 controlling；
     *         小者/相等者保持 controlled 并回 487；
     * step4. 角色真的变了才重算 pair priority（交换 G/D 后 2^32 项会变）。
     *
     * ## 并发/失败语义
     * - 内部加锁，可从接收线程调用。
     * - 原子性：角色切换与优先级重算在同一临界区完成，不会出现「角色已变但排序还是旧的」。
     * - 不变量：返回 `kSwitchToControlled` 后 `role() == kControlled`；
     *   返回 `kSend487` 后 `role()` 不变。
     */
    IceRoleConflictAction OnPeerRole(IceRole peer_role, std::uint64_t peer_tie_breaker);

    /**
     * @brief 评估是否该提名（RFC 8445 §8.1.1）。
     *
     * @param now_ns [in] 当前 steady_clock 纳秒时间戳。
     *
     * @return 提名事件：
     * - `kNominate`：`pair` 是目标候选；
     *   - aggressive：本函数**已经**把该对置为 `kNominated`（`nominated == true`、
     *     `use_candidate_sent == true`）；若该对已经是选定对则保持 `kSelected` 并
     *     置 `nominated`。调用方只要在下一次检查里带 USE-CANDIDATE；
     *   - regular：**只置 `use_candidate_sent`**，状态仍是 `kSucceeded`；调用方发完
     *     USE-CANDIDATE 并收到该对的 Success 后，必须调 `ConfirmNomination()`；
     * - `kAlreadyNominated`：已有提名/提名在途，`pair` 是那一条；
     * - `kNotControlling`：本端是 controlled，不该由本端提名；
     * - `kNone`：还没有成功的 pair。
     *
     * ## 定位
     * 「双端选中同一条 pair」的起点：aggressive 与 regular 的分叉只在这里。
     * 判错（例如 controlled 也提名）会让两端互相覆盖选中的路径。
     *
     * ## 步骤
     * step1. controlled / 无候选 → 直接返回；
     * step2. 已有提名（或 regular 在途）→ `kAlreadyNominated`；
     * step3. 按 pair priority 降序取第一条可提名的对（`kSucceeded`，或已选定且
     *        `writable` 的 `kSelected`——连接建立时先 Select、后补成功检查）；
     * step4. aggressive 直接提交 `kNominated`；regular 只标记已发 USE-CANDIDATE。
     *
     * ## 并发/失败语义
     * - 内部加锁；由单一决策线程调用。
     * - 原子性：选择与状态更新在同一临界区，重复调用是幂等的。
     * - 不变量：返回 `kNominate` 时 `pair` 的 `writable == true`。
     */
    IceNominationEvent EvaluateNomination(std::int64_t now_ns);

    /**
     * @brief regular 模式：USE-CANDIDATE 的检查收到 Success 后确认提名。
     * @param remote [in] 目标 pair 远端。
     * @param now_ns [in] 时间戳（保留给审计；不参与判定）。
     * @return true 已提名（状态转 `kNominated`）；false 该对不存在 / 未成功 / 不是待确认项。
     * @note aggressive 模式不需要它（`EvaluateNomination()` 已提交）。
     */
    bool ConfirmNomination(const Endpoint& remote, std::int64_t now_ns);

    /**
     * @brief 受控方收到对端检查请求里的 USE-CANDIDATE（RFC 8445 §7.1.2/§7.2.3）。
     *
     * @param remote [in] 携带 USE-CANDIDATE 的检查请求来源。
     * @param now_ns [in] 时间戳（保留给审计；不参与判定）。
     *
     * @return true 已接受并记录（该对为 `kNominated`，或等它成功后再转）；
     *         false 该对未注册 / 本端不是 controlled（角色配错，调用方应先修角色）。
     *
     * @note 受控方可能先收到 USE-CANDIDATE 再完成检查，因此这里允许在
     *       `kWaiting`/`kInProgress` 上挂 `use_candidate_received` 标记，
     *       由 `OnCheckSucceeded()` 补转 `kNominated`——不允许跳过成功态直接选定。
     */
    bool OnUseCandidate(const Endpoint& remote, std::int64_t now_ns);

    /// 指定远端是否已被提名（含已选定）。
    bool IsNominated(const Endpoint& remote) const;

    /// 已提名（含提名后被选定的）的 pair 远端；没有返回 `nullopt`。多条时取优先级最高的。
    /// @note 只收到 USE-CANDIDATE 但尚未成功检查的对**不**算已提名（必须先进 `kNominated`）。
    std::optional<Endpoint> NominatedRemote() const;

    /**
     * @brief 把全部 `kFrozen` 对转 `kWaiting`（checklist 激活，候选集收齐后调用）。
     * @note 只影响 checklist 状态；`kSucceeded`/`kFailed`/提名态保持不变。
     */
    void ActivateChecklist() noexcept;

    /**
     * @brief 把 `kWaiting`/`kInProgress` 对转 `kFrozen`（ICE restart 前冻结旧 checklist）。
     * @note 已成功/已提名/已选定的对不冻结，避免把可用路径误判成不可用。
     */
    void FreezeChecklist() noexcept;

    /**
     * @brief 取下一个该做检查的 pair（RFC 8445 §6.1.2.6 的 checklist 推进）。
     *
     * @param now_ns [in] 当前 steady_clock 纳秒时间戳。
     *
     * @return 下一个应发检查的 pair 远端：
     * - 返回了值：调用方**必须**立刻发检查，并在发出后调 `OnCheckSent(remote, now)`；
     *   漏掉 `OnCheckSent` 会让它在 checklist 里永远 `kFrozen`/`kWaiting`，pacing 失真；
     * - `nullopt`：此刻不该发（在途已满 / pacing 未到 / 没有可推进的对）。
     *
     * ## 定位
     * 这是「探测顺序」的唯一调度点：谁先发、发几条、什么时候轮到低优先级对，
     * 全部由它决定。实现错会导致低优先级对永远饿死（黑洞地址把 checklist 卡死）
     * 或一次打出整张表（突发流量打爆 NAT 映射）。
     *
     * ## 步骤
     * step1. checklist 未启用 / 没有 pair → `nullopt`；
     * step2. 统计在途数（`kInProgress`）；超限 → `nullopt`；事务耗尽的在途对转 `kFailed`；
     * step3. 按 pair priority 降序扫描（稳定，同优先级按注册顺序）；
     * step4. 顺序推进：更高优先级对还在 `kWaiting`/`kInProgress` → 本对保持 `kFrozen`；
     * step5. 解冻候选并检查 pacing（距上次检查不足 `pacing_interval` → 跳过）；
     * step6. 返回该远端（状态留在 `kWaiting`，由 `OnCheckSent()` 转 `kInProgress`）。
     *
     * ## 并发/失败语义
     * - 内部加锁；只能由一个探测线程驱动。
     * - 原子性：判定与 `kFrozen→kWaiting` 解冻在同一临界区，不会重复返回同一对两次
     *   （调用方发检查后必须立刻 `OnCheckSent`，否则同一对可能被再次返回）。
     * - 不变量：返回的 pair 一定不是 `kSucceeded`/`kFailed`/`kNominated`/`kSelected`。
     */
    std::optional<Endpoint> NextChecklistCheck(std::int64_t now_ns);

    /**
     * @brief 评估是否应切换，并在 `kSwitch`/`kSwitchBack` 时更新选定对。
     *
     * @param now_ns [in] 当前 `steady_clock` 纳秒时间戳（调用方取一次时钟）。
     *
     * @return 本次评估的事件：
     * - `kSwitch`/`kSwitchBack`：**已经**改选定对，调用方必须把 `peer` 更新成 `to`；
     * - `kCooldownBlocked`：想切但被冷却期挡住，选定对**未**变——调用方不要改 peer；
     * - `kNoCandidate`：当前对已死但没有可写备用对——调用方应继续等待，不要断链；
     * - `kNone`：无需动作。
     *
     * ## 定位
     * 这是「网络切换不重建连接」的唯一决策点。判错会导致：切换过于灵敏 →
     * 弱网下路径抖振（每包重传都换地址，对端全丢）；过于迟钝 → 网络已换
     * 但流量仍走死路（表现为「假死但 TCP 没断」）。
     *
     * ## 步骤
     * step1. 功能关闭 / 未选定 → `kNone`；
     * step2. 求当前对的有效 receiving（收包时刻与选定时刻取较大者作起点）；
     * step3. 当前对仍在收包：仅在允许回切、存在「可写且在收包且优先级更高」的
     *        旧对、且冷却期已过时回切，否则不动；
     * step4. 当前对已死：找优先级最高的可写对；没有 → `kNoCandidate`；
     * step5. 冷却期未过 → `kCooldownBlocked`（**不**改选定对）；
     * step6. 更新选定对、重置宽限期起点、`generation+1`、记录冷却期起点。
     *
     * ## 并发/失败语义
     * - 调用约束：内部加锁，可从任意线程调用；但由单一接收线程驱动才有时序意义。
     * - 原子性：判定与选定对更新在同一临界区内完成，不会出现「报告切了但没切」。
     * - 失败语义：不抛异常；`noexcept` 语义之外的分配失败由调用方（vector）
     *   自然传播，内部不做兜底。
     * - 不变量：返回 `kSwitch`/`kSwitchBack` 后 `Selected()` 必然等于 `event.to`。
     */
    IceSwitchEvent Evaluate(std::int64_t now_ns);

    /// 当前选定对的快照；未选定返回 `nullopt`。
    std::optional<IcePairSnapshot> Selected(std::int64_t now_ns) const;

    /// 指定远端是否已注册为候选对（不要求可写）；与 `HasPair` 同名语义，
    /// 保留两个名字是让调用点读起来更接近意图（「这是不是已知的路径」）。
    bool IsKnownPair(const Endpoint& remote) const { return HasPair(remote); }

    /// 指定远端是否已注册为候选对（不要求可写）。
    bool HasPair(const Endpoint& remote) const;

    /// 指定远端是否是「可写」的候选对（曾成功完成检查）。
    bool IsWritable(const Endpoint& remote) const;

    /// 某条对的快照（`receiving` 按 `now_ns` 求值）；不存在返回 `nullopt`。
    std::optional<IcePairSnapshot> Pair(const Endpoint& remote, std::int64_t now_ns) const;

    /// 全部候选对快照，按优先级降序（同优先级按注册顺序）。
    std::vector<IcePairSnapshot> Snapshot(std::int64_t now_ns) const;

    /**
     * @brief 现在该探测哪些对（已按优先级降序）。
     * @details 只返回「距上次探测超过 `probe_interval`」的对；失败对按
     *          `failed_probe_backoff` 降频。调用方只管发包，探测调度由这里决定。
     * @note 这是**旧接口**，保持四态语义不变（不应用 checklist 的 pacing）。
     *       要按 RFC 8445 的 checklist 顺序推进，用 `NextChecklistCheck()`。
     */
    std::vector<Endpoint> DueProbeTargets(std::int64_t now_ns);

    /// 已注册的候选对数量。
    std::size_t size() const;

    /// 切换代数（每次真正切换 +1；显式 `Select()` 不增加）。
    std::uint64_t generation() const;

    /// 配置快照（只读）。
    IceSwitchoverConfig config() const;

private:
    struct PairRecord {
        Endpoint local;
        Endpoint remote;
        std::uint64_t priority = 0;
        std::uint32_t local_candidate_priority = 0;
        std::uint32_t remote_candidate_priority = 0;
        IcePairState state = IcePairState::kWaiting;
        bool writable = false;
        bool nominated = false;
        bool use_candidate_received = false;
        bool use_candidate_sent = false;
        std::int64_t last_receive_ns = 0;
        std::int64_t last_probe_ns = 0;
        std::int64_t last_check_ns = 0;
        std::int64_t selected_since_ns = 0;
        std::uint64_t checks_sent = 0;
        std::uint64_t checks_succeeded = 0;
        std::uint64_t checks_failed = 0;
        double rtt_ms = 0.0;
    };

    static constexpr std::size_t kNoSelection = static_cast<std::size_t>(-1);

    // 以下 Locked 版本要求调用方已持锁。
    std::size_t FindLocked(const Endpoint& remote) const noexcept;
    bool IsReceivingLocked(const PairRecord& record, std::int64_t now_ns) const noexcept;
    std::size_t BestWritableLocked(std::size_t exclude, bool require_receiving,
                                   std::int64_t now_ns) const noexcept;
    std::size_t BestSucceededLocked() const noexcept;
    std::size_t InProgressCountLocked() const noexcept;
    IcePairSnapshot MakeSnapshotLocked(const PairRecord& record, std::size_t index,
                                       std::int64_t now_ns) const noexcept;
    IceSwitchEvent EvaluateLocked(std::int64_t now_ns);
    IceNominationEvent EvaluateNominationLocked(std::int64_t now_ns);
    /// 切为 controlled 时清除本端发起的提名状态（保留对端已发来的提名）。
    void ClearLocalNominationLocked() noexcept;
    /// 按当前角色重算所有「两端候选 priority 已知」的对的 pair priority。
    void RecomputePairPrioritiesLocked() noexcept;
    /// 把 `kWaiting`/`kInProgress` 的 pair 标记为冻结（restart/冻结用）。
    void FreezeChecklistLocked() noexcept;
    /// 选定对变更前，把旧选定对从 `kSelected` 降级回 Succeeded/Waiting/Failed。
    void DemoteSelectedLocked() noexcept;

    mutable std::mutex m_mutex;
    IceSwitchoverConfig m_config;
    std::vector<PairRecord> m_pairs;
    std::size_t m_selected = kNoSelection;
    std::int64_t m_last_switch_ns = 0;
    std::uint64_t m_generation = 0;
    IceRole m_role = IceRole::kControlling;
    std::uint64_t m_tie_breaker = 0;
    IceNominationMode m_nomination_mode = IceNominationMode::kAggressive;
    std::optional<Endpoint> m_pending_nomination;
};

}  // namespace go2cpp::p2p
