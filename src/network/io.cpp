#include "go2cpp/io.hpp"

#include "go2cpp/concurrency/core/futex_mutex.hpp"
#include "go2cpp/debug/debug_event_ring.hpp"
#include "go2cpp/debug/debug_resources.hpp"

#if defined(__linux__)
// Linux：零超时探测走裸 syscall(SYS_poll/SYS_fcntl) 绕过 Hook，
// 需要 SYS_* 常量与 syscall() 声明；Windows 没有这两个头。
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <fcntl.h>
// pollfd/poll 由平台适配头提供（Windows → WSAPOLLFD/WSAPoll）。
#include "go2cpp/platform/net_types.hpp"

// MSVC 的 <cerrno> 没有 Linux 的 ESHUTDOWN/ESTALE（它们不是 Windows
// 错误码）。这两个值只在本项目内部作为「等待注册失败的原因」传递
// （只做相等性比较，再映射成 WaitStatus），不会传给系统调用；借用
// Linux 数值只为让日志与错误码在跨平台下保持稳定。
#ifndef ESHUTDOWN
#define ESHUTDOWN 108
#endif
#ifndef ESTALE
#define ESTALE 116
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <type_traits>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace go2cpp::io {
namespace {


constexpr std::uint64_t kWakeRegistration = 0;
constexpr std::uint32_t kReadMask = 1U;
constexpr std::uint32_t kWriteMask = 2U;

/// @brief 读取布尔环境变量：未设置、空串或以 '0' 开头一律视为关闭。
bool env_flag_enabled(const char* name) noexcept {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

std::mutex& manager_registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<Scheduler*, IOManager*>& manager_registry() {
    static std::unordered_map<Scheduler*, IOManager*> registry;
    return registry;
}

// 后端拥有 poller 和 token 状态，与 IOManager 一对一绑定，禁止跨管理器复用。
std::mutex& backend_owner_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<IOBackend*, const void*>& backend_owners() {
    static std::unordered_map<IOBackend*, const void*> owners;
    return owners;
}

bool descriptor_is_open(SocketHandle fd) noexcept {
    if (!IsValidSocket(fd)) {
        errno = EBADF;
        return false;
    }
    // 只有 F_GETFD 成功才能证明描述符仍然有效。将 EIO/EINTR 等其余
    // 错误误判为“仍打开”会把无效 fd 注册到 epoll，最终造成永久等待。
#if defined(__linux__)
    for (;;) {
#ifdef SYS_fcntl
        const long result = ::syscall(SYS_fcntl, ToNative(fd), F_GETFD);
#else
        const int result = ::fcntl(ToNative(fd), F_GETFD);
#endif
        if (result >= 0) return true;
        if (errno == EINTR) continue;
        return false;
    }
#else
    // Windows：句柄由 SocketHandle 承载（原生 SOCKET），WSAPoll 只接受
    // socket，因此「能被等待的有效描述符」就是有效 socket。用
    // getsockopt(SO_TYPE) 探测：无效句柄返回 WSAENOTSOCK，非 socket 句柄
    // 同样视为不可等待——与 Windows 后端的实际能力一致。
    int socket_type = 0;
    int length = static_cast<int>(sizeof(socket_type));
    if (::getsockopt(ToNative(fd), SOL_SOCKET, SO_TYPE,
                     reinterpret_cast<char*>(&socket_type), &length) == 0) {
        return true;
    }
    errno = EBADF;
    return false;
#endif
}

std::uint32_t event_mask(IOEvent event) noexcept {
    switch (event) {
        case IOEvent::kRead:
            return kReadMask;
        case IOEvent::kWrite:
            return kWriteMask;
    }
    return 0;
}

/// 函数功能：对单个 fd 执行零超时就绪探测。
/// 执行流程：使用原生 poll 系统调用，不进入 Hook，避免零超时路径递归
/// 注册 Fiber 等待；调用方已完成 Context 状态检查。
/// @param[in] fd 待探测的文件描述符。
/// @param[in] event 读或写事件。
/// @param[in] expected_descriptor 可选的 fd 代际令牌。
/// @return 返回 ready、timeout 或错误状态。
WaitResult probe_immediate(SocketHandle fd, IOEvent event,
                           const DescriptorTokenPtr& expected_descriptor) {
    if (event_mask(event) == 0) return {WaitStatus::kError, EINVAL};
    if ((expected_descriptor &&
         (!expected_descriptor->valid() || expected_descriptor->fd() != fd)) ||
        (!expected_descriptor && !descriptor_is_open(fd))) {
        return {WaitStatus::kError, EBADF};
    }
    pollfd descriptor{};
    // pollfd 的 fd 字段是平台原生类型（Linux int / Windows SOCKET），
    // 必须经 ToNative 转换，不能直接窄化。
    descriptor.fd = ToNative(fd);
    descriptor.events = event == IOEvent::kRead
                            ? static_cast<short>(POLLIN | POLLPRI)
                            : POLLOUT;
    const int result = ::PollSocketsOnce(&descriptor, 1);
    if (result < 0) {
        return {WaitStatus::kError, errno == 0 ? EIO : errno};
    }
    if ((descriptor.revents & POLLNVAL) != 0) {
        return {WaitStatus::kError, EBADF};
    }
    const short ready_mask = static_cast<short>(POLLIN | POLLOUT | POLLPRI |
                                                 POLLERR | POLLHUP
#ifdef POLLRDHUP
                                                 | POLLRDHUP
#endif
    );
    if ((descriptor.revents & ready_mask) != 0) {
        return {WaitStatus::kReady, 0};
    }
    return {WaitStatus::kTimeout, ETIMEDOUT};
}

std::uint64_t encode_outcome(WaitStatus status, int system_error) noexcept {
    return static_cast<std::uint64_t>(status) |
           (static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(system_error))
            << 8U);
}

WaitResult decode_outcome(std::uint64_t outcome) noexcept {
    if (outcome == 0) {
        return {WaitStatus::kError, ECANCELED};
    }
    return {static_cast<WaitStatus>(outcome & 0xffU),
            static_cast<int>(static_cast<std::uint32_t>(outcome >> 8U))};
}

/**
 * @brief WaitStatus -> 回放资源事件的 ResourceResult（v5）。
 *
 * 只做稳定枚举映射，不做语义改写：回放端按 ResourceResult 统计 ok /
 * timeout / cancelled / closed / failed 五类 IO 结果。
 */
#if GO2CPP_DEBUG_RESOURCES
::go2cpp::debug::ResourceResult ToResourceResult(WaitStatus status) noexcept {
    using ::go2cpp::debug::ResourceResult;
    switch (status) {
        case WaitStatus::kReady: return ResourceResult::kOk;
        case WaitStatus::kTimeout: return ResourceResult::kTimeout;
        case WaitStatus::kCancelled: return ResourceResult::kCancelled;
        case WaitStatus::kClosed: return ResourceResult::kClosed;
        case WaitStatus::kError: return ResourceResult::kFailed;
    }
    return ResourceResult::kFailed;
}
#endif  // GO2CPP_DEBUG_RESOURCES

}  // namespace

int RegistrationSlotExhaustedError(std::size_t capacity, SocketHandle fd) noexcept {
    // 可诊断 > 裸错误码：容量、fd 与修复方向一次说清。Windows 上这是
    // 「同时注册的 fd 超过 65536」的现场；Linux 不用槽表（capacity=0）。
    std::fprintf(stderr,
                 "[go2cpp::io] registration slot table exhausted: capacity=%zu, fd=%llu; "
                 "close idle sockets or reduce concurrently registered fds "
                 "(Windows token 高 32 位依赖固定槽表)\n",
                 capacity,
                 static_cast<unsigned long long>(
                     static_cast<std::uintptr_t>(fd)));
    return ENOSPC;
}

struct DescriptorRegistryState {
    // 按 fd 分条带。每个条带自带令牌表与代际计数器：同一 fd 永远落在同一
    // 条带，因此 Capture/Invalidate/在途 syscall 的互斥关系不变；不同 fd
    // 走不同条带，Hook 热路径不再被一把全局锁串行化。
    static constexpr std::size_t kStripeCount = 64;
    /// @brief 一个条带：一把递归锁 + 该条带内 fd 的令牌表 + 代际计数器。
    /// @details 用**递归**锁是因为同一线程会对同一 fd 重入：hook 的 close 路径
    ///          在持门期间还会调 `Capture`/`Invalidate`（例如 `dup2` 清理）。
    struct Stripe {
        /// @brief 保护 tokens 与 next_generation；Capture/Invalidate/close hook 竞争它。
        std::recursive_mutex mutex;
        /// @brief fd → 令牌弱引用；`expired()` 的条目在 token 析构时被顺手清理。
        std::unordered_map<SocketHandle, std::weak_ptr<DescriptorToken>> tokens;
        /// @brief 本条带的下一个代际号；fd 复用（close 后同号重开）时递增。
        std::uint64_t next_generation{0};
    };
    Stripe& stripe_for(SocketHandle fd) noexcept {
        // 条带只需低位分布，不要求唯一：按句柄位模式的低位取模。
        return stripes[static_cast<std::size_t>(
                           static_cast<std::uintptr_t>(fd)) &
                       (kStripeCount - 1)];
    }
    /// @brief 64 个条带；`fd & 63` 定位（掩码避免除法），同一 fd 永远落同一条带。
    std::array<Stripe, kStripeCount> stripes;
};

namespace {
std::shared_ptr<DescriptorRegistryState> descriptor_registry() {
    static auto s_registry = std::make_shared<DescriptorRegistryState>();
    return s_registry;
}

using CloseCallback = std::function<void(SocketHandle)>;
std::unordered_map<Scheduler*, CloseCallback>& close_registry() {
    static std::unordered_map<Scheduler*, CloseCallback> s_registry;
    return s_registry;
}
}  // namespace

DescriptorToken::DescriptorToken(
    SocketHandle fd, std::uint64_t generation,
    std::weak_ptr<DescriptorRegistryState> registry)
    : m_fd(fd), m_generation(generation), m_registry(std::move(registry)) {}

DescriptorToken::~DescriptorToken() {
    // 刻意不在这里回写注册表：析构可能发生在 FdSlot 被删除的条带锁内
    // （complete / process_event / notify_close 都可能在持锁时释放
    // slot.descriptor 的最后一个强引用）。若析构再去取注册表条带锁，就与
    // IOManager::notify_close() 的「先持 registry 条带锁、再取 IO 条带锁」
    // 形成 ABBA 死锁。过期弱引用由 Capture() 覆盖同 fd 条目（以及
    // Invalidate() 的显式 erase）清理，表项上限是历史 fd 数。
}

DescriptorGuard::DescriptorGuard(SocketHandle fd)
    : m_state(descriptor_registry()),
      m_lock(m_state->stripe_for(fd).mutex) {}
DescriptorGuard::~DescriptorGuard() = default;

DescriptorTokenPtr DescriptorGuard::Capture(SocketHandle fd) {
    DescriptorGuard guard(fd);
    auto& stripe = guard.m_state->stripe_for(fd);
    if (!descriptor_is_open(fd)) {
        return {};
    }
    const auto found = stripe.tokens.find(fd);
    if (found != stripe.tokens.end()) {
        if (auto token = found->second.lock()) {
            if (token->valid()) {
                return token;
            }
        }
    }
    if (++stripe.next_generation == 0) {
        ++stripe.next_generation;
    }
    auto token = std::shared_ptr<DescriptorToken>(new DescriptorToken(
        fd, stripe.next_generation, guard.m_state));
    stripe.tokens[fd] = token;
    return token;
}

void DescriptorGuard::Invalidate(SocketHandle fd) noexcept {
    DescriptorGuard guard(fd);
    auto& stripe = guard.m_state->stripe_for(fd);
    const auto found = stripe.tokens.find(fd);
    if (found != stripe.tokens.end()) {
        if (const auto token = found->second.lock()) {
            token->m_valid.store(false, std::memory_order_release);
        }
        stripe.tokens.erase(found);
    }
}

/// @brief 当前线程是否正处在 `State::poll_once()` 内部。
/// @details 只用于 `tickle()` 的短路：poll 的调用者处理完事件就会回主循环
///          取本 P 队列，不需要再唤醒别的 M。thread_local 而非成员计数，
///          因为一个线程不可能同时处于两次 poll 内部。
thread_local bool t_inside_poll = false;

/**
 * @brief `IOManager` 的完整实现（PIMPL；`IOManager` 本身只是门面）。
 *
 * ## 组成
 *
 * | 成员 | 角色 |
 * |---|---|
 * | `m_stripes`（64 条带） | fd → `FdSlot`（等待队列 + 内核注册状态） |
 * | `m_deadline`（multimap） | 到期时间 → `TimerRecord`（IO 等待超时） |
 * | `m_registrations` | 注册令牌表（fd + 序号），用于忽略内核队列里的迟到事件 |
 * | `m_backend` | epoll 实例（`EPOLLET` 边缘触发） |
 * | `m_eventfd` | `tickle()` 唤醒 `epoll_wait` 的管道 |
 *
 * ## 与 Scheduler 的关系（没有独立 poller 线程）
 *
 * Scheduler 在 worker 空闲时通过 `set_io_idle_poller` 注入的回调调用 `poll_once`，
 * **事件在 worker 自己身上处理**。这是「事件就绪能被任何空闲 worker 处理」的
 * 关键 —— 专职 poller 线程只能把事件转交给别人，多一次唤醒。
 *
 * ## 锁顺序
 *
 * `m_mutex`（deadline/registrations）→ 条带锁。`expire_timers` 特意分两阶段
 * （定时器锁内摘节点、释放后逐条带处理），就是为了不在持 `m_timer_mutex` 时进条带锁。
 *
 * ## 关键不变式
 *
 * - 一个 fd 的 slot 存在时，其 `generation` 必须与该 fd 的 `DescriptorToken` 一致；
 * - `interest == 0 && registered == true` 是**合法状态**（停用后保留注册）；
 * - `armed` 只在「内核仍在监听」时为真（一次性后端事件返回后会自动 disarm）。
 */
struct IOManager::State : public std::enable_shared_from_this<State> {
    // IOManager 在构造期把 poll_once/tickle 装进 Scheduler；lambda 的访问
    // 权限与所在成员函数相同，因此这里放开给 IOManager。
    friend class IOManager;

    // 事件路由 token：高 32 位承载「fd 定位信息」、低 32 位承载注册序号，
    // 序号用于拒绝已经从内核队列迟到的旧事件。token=0 保留给内部 eventfd。
    //
    // 两平台的定位信息不同：
    // - Linux：fd 必然落在 int 范围，高 32 位直接编码 fd+1（零分配、热路径无锁）；
    // - Windows：SOCKET 是 64 位，无法塞进 32 位。改用固定槽表
    //   m_registration_slots：高 32 位编码槽号+1，槽内保存完整 fd 与序号。
    //   注销时槽序号归零；槽被复用后序号不同，迟到的旧 token 查不到 fd，
    //   事件被安全丢弃（不再静默截断成错误句柄）。
    static constexpr std::uint64_t kRegistrationSequenceMask = 0xffffffffULL;
#if defined(_WIN32)
    static constexpr std::size_t kRegistrationSlotCount = 1U << 16;
    /// @brief 槽被占用但新 fd 尚未写入时的占位序号；find 必须拒绝它。
    static constexpr std::uint32_t kRegistrationSlotPending = 0xFFFFFFFFU;
    struct RegistrationSlot {
        std::atomic<SocketHandle> fd{kInvalidSocket};
        std::atomic<std::uint32_t> sequence{0};
    };
    std::array<RegistrationSlot, kRegistrationSlotCount> m_registration_slots;

    /// @brief 为 fd 占一个注册槽，返回 slot+1；0 表示槽表耗尽。
    /// @note 持条带锁调用；不同条带的 fd 之间用 CAS 竞争同一个槽。
    std::uint32_t acquire_registration_slot(SocketHandle fd) noexcept {
        const auto seed = static_cast<std::size_t>(
            (static_cast<std::uintptr_t>(fd) * 0x9E3779B97F4A7C15ULL) >> 16) &
            (kRegistrationSlotCount - 1);
        for (std::size_t probe = 0; probe < kRegistrationSlotCount; ++probe) {
            const std::size_t index = (seed + probe) & (kRegistrationSlotCount - 1);
            RegistrationSlot& candidate = m_registration_slots[index];
            std::uint32_t expected = 0;
            if (candidate.sequence.compare_exchange_strong(
                    expected, kRegistrationSlotPending,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                candidate.fd.store(fd, std::memory_order_release);
                return static_cast<std::uint32_t>(index) + 1U;
            }
        }
        return 0;
    }
    /// @brief 发布槽的新序号（arm 成功后由调用方在同一临界区调用）。
    void publish_registration_token(std::uint32_t slot_plus_one,
                                    std::uint32_t sequence) noexcept {
        if (slot_plus_one == 0) return;
        m_registration_slots[slot_plus_one - 1U].sequence.store(
            sequence == 0 ? 1U : sequence, std::memory_order_release);
    }
    /// @brief 注销槽：序号归零，随后到达的旧事件查不到 fd。
    void release_registration_slot(std::uint32_t slot_plus_one) noexcept {
        if (slot_plus_one == 0) return;
        m_registration_slots[slot_plus_one - 1U].sequence.store(
            0, std::memory_order_release);
    }
    SocketHandle lookup_event_fd(std::uint64_t token) const noexcept {
        const auto slot_plus_one = static_cast<std::uint32_t>(token >> 32U);
        const auto sequence =
            static_cast<std::uint32_t>(token & kRegistrationSequenceMask);
        if (slot_plus_one == 0 || slot_plus_one > kRegistrationSlotCount ||
            sequence == 0 || sequence == kRegistrationSlotPending) {
            return kInvalidSocket;
        }
        const RegistrationSlot& slot = m_registration_slots[slot_plus_one - 1U];
        if (slot.sequence.load(std::memory_order_acquire) != sequence) {
            return kInvalidSocket;
        }
        return slot.fd.load(std::memory_order_acquire);
    }
    std::uint64_t make_registration_token(SocketHandle,
                                          std::uint32_t slot_plus_one,
                                          std::uint64_t sequence) const noexcept {
        const auto bits = sequence & kRegistrationSequenceMask;
        return (static_cast<std::uint64_t>(slot_plus_one) << 32U) |
               (bits == 0 ? 1U : bits);
    }
#else
    /// Linux 不使用槽表（fd 直接编码进 token 高 32 位）；容量 0 表示不适用，
    /// 仅用于 RegistrationSlotExhaustedError 的诊断输出与跨平台编译。
    static constexpr std::size_t kRegistrationSlotCount = 0;
    static std::uint64_t make_registration_token(SocketHandle fd,
                                                  std::uint32_t,
                                                  std::uint64_t sequence) noexcept {
        const auto fd_bits = static_cast<std::uint64_t>(
            static_cast<std::uint32_t>(fd) + 1U);
        const auto sequence_bits = sequence & kRegistrationSequenceMask;
        return (fd_bits << 32U) | (sequence_bits == 0 ? 1U : sequence_bits);
    }
    static SocketHandle lookup_event_fd(std::uint64_t token) noexcept {
        const auto fd_bits = static_cast<std::uint32_t>(token >> 32U);
        return fd_bits == 0 ? kInvalidSocket
                            : static_cast<SocketHandle>(fd_bits - 1U);
    }
    static std::uint32_t acquire_registration_slot(SocketHandle) noexcept {
        return 1U;
    }
    static void publish_registration_token(std::uint32_t, std::uint32_t) noexcept {}
    static void release_registration_slot(std::uint32_t) noexcept {}
#endif
    /**
     * @brief 一个 fd 等待请求（挂在 `FdSlot::readers` / `writers` 队列里）。
     *
     * ## 定位
     *
     * park 的**第二类等待记录**（第一类是 `sync::Mutex` 的 `m_waiters`）：
     * fd 就绪的等待者挂在这里，由 epoll 事件（`process_event_locked`）或定时器
     * （`expire_timers`）或关闭通知（`notify_close`）通过 `claim()` 认领，
     * 再 `wake()` 唤醒对应 G。
     *
     * ## 生命周期
     *
     * `register_wait` 创建（优先从 `s_node_cache` 取，避免每次分配）；
     * `complete`/`expire_timers` 认领；`recycle_node` 回收进缓存。
     * `outcome == 0` 表示「还没有人被认领」。**同一个节点只能被认领一次**。
     *
     * ## 与 `sync::WaitNode` 的区别（不要混）
     *
     * | | `sync::WaitNode` | 本节点 |
     * |---|---|---|
     * | 等什么 | 锁 / 通知 | fd 就绪 |
     * | 谁唤醒 | `Unlock` / `Notify` | epoll 事件 / 定时器 / close |
     * | 队列 | `Mutex::Impl::m_waiters` | `FdSlot::readers/writers` |
     *
     * 两者都用 CAS 认领（`Finish` / `claim`），但**唤醒源和队列完全不同**，
     * 合并会导致「一方漏唤醒，另一方永远等」。
     */
    struct WaitNode {
        /// @brief 全局单调节点 id；同时作为 `m_deadline_index` 的键。
        std::uint64_t id{0};
        /// @brief 等待的 fd（kInvalidSocket 表示已失效）。
        SocketHandle fd{kInvalidSocket};
        /// @brief 注册时的 fd 代际；与 slot/descriptor 对不上就丢弃事件。
        std::uint64_t generation{0};
        /// @brief 等读还是等写（决定挂 readers 还是 writers 队列）。
        IOEvent event{IOEvent::kRead};
        /// @brief 所属调度器（唤醒时用）；disarm 门保证回收后不会被迟到回调解引用。
        Scheduler* scheduler{nullptr};
        /// @brief 被唤醒的 G；`wake_task_claimed()` 之后所有权转移给调度器。
        std::shared_ptr<Task> task;
        /// @brief 代际令牌；close/dup2 之后用它拒绝旧事件。
        DescriptorTokenPtr descriptor;
        /// @brief 唤醒门（极短临界区）；与 `wake_active` 配合，保证不跨 park 持有调度器指针。
        core::FutexMutex wake_mutex;
        /// @brief 门内标记：false 表示已 disarm，后续 wake 直接返回。
        bool wake_active{true};
        /// @brief 终态（0=未完成）；`claim()` 用 CAS 写，只有第一个源成功。
        std::atomic<std::uint64_t> outcome{0};
        /// @brief 批量唤醒链（侵入式单链表，避免每次 wake 分配容器）。
        std::shared_ptr<WaitNode> wake_next;
        std::mutex callback_mutex;
        std::condition_variable callback_cv;
        // 无 Context 的 IO 等待占绝大多数热路径；此标志允许回收时
        // 跳过两次 callback_mutex 加锁。置位发生在 AddCallback 之前，
        // 因而即使取消回调在注册期间同步执行，回收仍会等待它结束。
        std::atomic<bool> callbacks_registered{false};
        // 只有真正插入过 deadline 的等待节点才需要访问全局定时器表。
        // 绝大多数 IO 等待没有超时；用它把 erase_timer_locked 的全局锁
        // 从热路径（每次 complete）上摘掉。
        mutable std::atomic<bool> timer_armed{false};
        bool callback_active{false};
        bool callbacks_stopped{false};
        // 回收保护使用一个小型无锁状态机，避免每次 epoll 唤醒都争用
        // std::mutex。状态含义：0=空闲，1=有一个唤醒操作，2=停止中，
        // 3=已停止。WaitNode 同一代只允许一个活动操作；回收先把状态
        // 置为停止中，因而不会再有新的操作进入，随后等待当前操作结束。
        std::atomic<std::uint8_t> operation_state{0};

        void wake() noexcept {
            std::lock_guard<core::FutexMutex> lock(wake_mutex);
            if (wake_active && scheduler && task) {
                (void)scheduler->wake_io(task);
            }
        }

        /// 返回当前仍可唤醒的任务快照；不执行调度操作，供批量唤醒路径
        /// 在释放每个节点锁后统一按 P 分桶入队。
        std::shared_ptr<Task> wake_task() noexcept {
            std::lock_guard<core::FutexMutex> lock(wake_mutex);
            return wake_active ? task : std::shared_ptr<Task>{};
        }

        // WakeList 中的节点已经完成 claim 并持有 operation token；回收
        // 线程在该 token 结束前不会执行 disarm/reset。因此批量唤醒可以
        // 直接读取快照，避免每个 readiness 事件再次获取 wake_mutex。
        std::shared_ptr<Task> wake_task_claimed() const noexcept {
            return wake_active ? task : std::shared_ptr<Task>{};
        }

        void disarm() noexcept {
            std::lock_guard<core::FutexMutex> lock(wake_mutex);
            wake_active = false;
            scheduler = nullptr;
        }

        void reset() noexcept {
            id = 0;
            fd = kInvalidSocket;
            generation = 0;
            event = IOEvent::kRead;
            scheduler = nullptr;
            task.reset();
            descriptor.reset();
            wake_active = true;
            outcome.store(0, std::memory_order_relaxed);
            wake_next.reset();
            // reset 只在 stop_callbacks() 返回后执行，因而没有回调仍在
            // 观察业务字段；标志本身仍用同一把锁复位，避免新的
            // begin_callback() 与复用操作发生数据竞争。
            if (callbacks_registered.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(callback_mutex);
                callbacks_stopped = false;
                callback_active = false;
            } else {
                // 本代从未注册 Context 回调，节点尚未对外发布，
                // 不需要为回收路径重新获取 callback_mutex。
                callbacks_stopped = false;
                callback_active = false;
            }
            callbacks_registered.store(false, std::memory_order_release);
            timer_armed.store(false, std::memory_order_release);
            // 节点从 TLS 缓存复用时必须开启新一代操作生命周期；否则
            // 上一代 stop_operations 设置的停止位会让后续就绪事件被丢弃。
            operation_state.store(0, std::memory_order_release);
        }

        bool begin_callback() noexcept {
            std::lock_guard<std::mutex> lock(callback_mutex);
            if (callbacks_stopped) {
                return false;
            }
            callback_active = true;
            return true;
        }

        void end_callback() noexcept {
            {
                std::lock_guard<std::mutex> lock(callback_mutex);
                callback_active = false;
            }
            callback_cv.notify_all();
        }

        void stop_callbacks() noexcept {
            if (!callbacks_registered.load(std::memory_order_acquire)) {
                return;
            }
            std::unique_lock<std::mutex> lock(callback_mutex);
            callbacks_stopped = true;
            callback_cv.wait(lock, [this] { return !callback_active; });
        }

        bool begin_operation() noexcept {
            std::uint8_t expected = 0;
            return operation_state.compare_exchange_strong(
                expected, static_cast<std::uint8_t>(1),
                std::memory_order_acq_rel, std::memory_order_acquire);
        }

        void end_operation() noexcept {
            // 1->0 是正常完成；若回收线程已经把状态改为 2，
            // 则直接发布 3。这里不能无条件 store(0)，否则回收线程
            // 在 2->3 之间可能被新的 begin_operation 插入。
            std::uint8_t expected = 1;
            if (operation_state.compare_exchange_strong(
                    expected, static_cast<std::uint8_t>(0),
                    std::memory_order_release,
                    std::memory_order_acquire)) {
                return;
            }
            if (expected == 2) {
                operation_state.store(3, std::memory_order_release);
            }
        }

        /**
         * @brief 停止接受新的活动操作，并等待所有在途操作结束。
         *
         * ## 四态机（`operation_state`）
         *
         * | 值 | 含义 |
         * |---|---|
         * | 0 | 空闲，没有活动操作 |
         * | 1 | 有活动操作（`begin_operation` 已进入） |
         * | 2 | 正在停止，等最后一个活动操作退出 |
         * | 3 | 已停止，永不再接受操作 |
         *
         * 本函数把 `0 → 3`（无竞争者，立即完成）或 `1 → 2`（有在途操作，等它退出），
         * 已有 `2/3` 则直接返回（幂等）。
         *
         * ## 为什么用 yield 而不是 condition_variable
         *
         * 活动操作的区间只有一次 `Scheduler::wake_io`（通常几十纳秒）。为每个节点
         * 创建一个 cv 比直接 `yield` 自旋更贵，且节点会被缓存复用 —— 不能留下
         * 每节点一个内核对象。
         *
         * ## 为什么必须调用
         *
         * 它是**把节点放回 `s_node_cache` 之前的门**：保证不会有 in-flight 回调
         * 在节点被回收后仍访问它（UAF）。`recycle_node` 依赖这个保证。
         */
        void stop_operations() noexcept {
            for (;;) {
                std::uint8_t expected = 0;
                if (operation_state.compare_exchange_weak(
                        expected, static_cast<std::uint8_t>(3),
                        std::memory_order_acq_rel,
                        std::memory_order_acquire)) {
                    return;
                }
                if (expected == 3) {
                    return;
                }
                if (expected == 1) {
                    std::uint8_t active = 1;
                    (void)operation_state.compare_exchange_strong(
                        active, static_cast<std::uint8_t>(2),
                        std::memory_order_acq_rel,
                        std::memory_order_acquire);
                }
                // 活动操作只包含一次 Scheduler::wake_io，通常很短；
                // 用 yield 避免为每个节点创建 condition_variable。
                while (operation_state.load(std::memory_order_acquire) == 2) {
                    std::this_thread::yield();
                }
            }
        }
    };

    using NodePtr = std::shared_ptr<WaitNode>;
    using Queue = std::deque<NodePtr>;

    // WaitNode 的所有权会随 Fiber 迁移到不同 M；用当前 M 的 TLS 小缓存
    // 避免每轮 wait 都争用 State 总锁。缓存项不持有 State，只带原始键，
    // 因而 State 销毁不会形成反向生命周期。
    //
    // 用「平凡 TLS 指针 + 惰性 new」而不是非平凡 thread_local：MinGW-w64 的
    // emutls 析构顺序（libgcc_s 先释放块、CRT 后跑析构）会让 vector 析构访问
    // 已释放块 → 0xC0000374（大任务 4 根因）。
    inline static thread_local std::vector<std::pair<State*, NodePtr>>* s_node_cache_slot =
        nullptr;

    static std::vector<std::pair<State*, NodePtr>>& s_node_cache() noexcept {
        if (s_node_cache_slot == nullptr) {
            s_node_cache_slot = new (std::nothrow) std::vector<std::pair<State*, NodePtr>>();
        }
        static std::vector<std::pair<State*, NodePtr>> fallback;
        return s_node_cache_slot != nullptr ? *s_node_cache_slot : fallback;
    }

    class WakeList {
    public:
        void push_back(NodePtr node) noexcept {
            node->wake_next.reset();
            if (m_tail) {
                m_tail->wake_next = node;
            } else {
                m_head = node;
            }
            m_tail = std::move(node);
            ++m_size;
        }
        NodePtr pop_front() noexcept {
            auto node = std::move(m_head);
            if (node) {
                m_head = std::move(node->wake_next);
                if (!m_head) {
                    m_tail.reset();
                }
                --m_size;
            }
            return node;
        }
        std::size_t size() const noexcept { return m_size; }
    private:
        NodePtr m_head;
        NodePtr m_tail;
        std::size_t m_size{0};
    };

    /**
     * @brief 单个 fd 的等待状态：谁在这个 fd 上等、内核注册到什么程度。
     *
     * ## 定位
     *
     * `SlotStripe::slots[fd]` 存的就是它。它是 park 的**第二类等待记录**
     * （第一类是 `sync::Mutex` 的 `m_waiters`）：**fd 就绪的等待者挂在这里，
     * 由 epoll 事件唤醒**。两类记录不能合并 —— 合并会让「一方漏唤醒、
     * 另一方永远等」。
     *
     * ## 为什么空闲 slot 不立即删除（s3 优化的核心）
     *
     * `complete()` 消费完最后一个等待者后曾立即删除 slot。对 s3（1 万空闲连接）
     * 这等于每次请求都删/建一次：下一次 wait 要重新 `Capture`（一次
     * `fcntl(F_GETFD)`）并重新 `EPOLL_CTL_ADD`。实测 s3 每请求 **6.13 次 fcntl +
     * 10.75 次 epoll_ctl**（是 s2 的 2~4 倍）。改为保留后这两项降为「命中缓存 +
     * MOD」，**s3 QPS 6,270 → 9,823（+56%）、P50 445ms → 3.4ms**。
     * 真正的关闭仍由 `notify_close` 删除。
     *
     * ## 代际
     *
     * `generation` 与 `DescriptorToken` 的代际号对应：close/dup2 之后迟到的事件
     * 因 `slot.generation != node->generation` 被丢弃，避免把旧 fd 的事件交给新连接。
     *
     * ## 不变式
     *
     * - `readers/writers` 为空且 `registered == false` ⇒ 这个 slot 可以被回收；
     * - 同一 fd 的等待者按 FIFO 消费（同一事件只唤醒队头，剩余靠下一次就绪）；
     * - 所有字段都在所属条带的 `mutex` 内读写。
     */
    struct FdSlot {
        /// @brief 该槽位对应的 fd（kInvalidSocket 表示空）。
        SocketHandle fd{kInvalidSocket};
        /// @brief 代际号；与 `DescriptorToken` 对齐，用于拒绝 close/dup2 后的迟到事件。
        std::uint64_t generation{0};
        // 强引用跨越同一 fd 的多轮等待，避免每次注册重新分配
        // DescriptorToken；slot 删除时自然释放，fd 代际变化时替换。
        /// @brief 强引用令牌（跨多轮等待复用，避免每轮重新分配）。
        DescriptorTokenPtr descriptor;
        /// @brief 读等待队列（FIFO）；`register_wait` 入队、`process_event_locked` 出队。
        Queue readers;
        /// @brief 写等待队列（FIFO）；同上。
        Queue writers;
        /// @brief 内核里是否已存在该 fd 的 epoll 注册 —— 决定下一次用 ADD 还是 MOD。
        bool registered{false};
        // 一次性后端事件返回后，armed 表示内核是否仍在监听。
        /// @brief 一次性后端事件返回后，内核是否仍在监听（ONESHOT 下事件后自动 disarm）。
        bool armed{false};
        /// @brief 当前注册的 interest 位（0 表示「停用注册」但保留 fd 在 epoll 实例中）。
        std::uint32_t interest{0};
        /// @brief 当前注册的 token（编码 fd + 序号）；用于忽略旧注册的迟到事件。
        std::uint64_t registration_id{0};
        /// @brief Windows 事件路由槽（slot+1，0=未分配）；Linux 恒为空操作。
        std::uint32_t registration_slot{0};
        /// @brief EPOLLET 下同一 fd 还有等待者时必须强制 MOD 重新产生边沿。
        bool force_rearm{false};
        /// @brief 最近事件报告了可读但当时没有等待者；下一次 wait 直接消费它。
        bool pending_read{false};
        /// @brief 同上，写方向。
        bool pending_write{false};
        /// @brief 读方向连续「免 MOD/park 快速命中」次数；用于公平性限流。
        std::uint32_t fast_wakes{0};
    };

    using DeadlineOrder = std::multimap<TimePoint, std::uint64_t>;
    /**
     * @brief 一条 deadline 记录：把「到期时间」与「等待节点」绑在一起。
     *
     * ## 定位
     *
     * `DeadlineOrder`（`multimap<time_point, TimerRecord>`）的元素。`register_wait`
     * 在调用方给了 deadline 时插入；`expire_timers` 从队头扫到 `now`，把到期的
     * 节点逐个 `claim(kTimedOut)`。
     *
     * ## 为什么 node 是 weak_ptr
     *
     * 等待节点可能在到期前就被 IO 完成或取消（**正常路径**），此时它已被回收；
     * 强引用会让 deadline 队列把它的生命周期延长到超时为止（内存泄漏式浪费）。
     * weak_ptr 让 `expire_timers` 能跳过已失效的条目。
     *
     * ## 清理
     *
     * `Remove` 用 `order` 迭代器 **O(1)** 从 multimap 删除（multimap 迭代器不失效）；
     * 节点回收时也会顺手清理，避免队列里堆积大量 already-expired 的弱引用。
     */
    struct TimerRecord {
        /// @brief 在 `DeadlineOrder` 里的迭代器；用于 O(1) 删除。
        DeadlineOrder::iterator order;
        /// @brief 目标等待节点；弱引用 —— 已完成/已取消的节点会被跳过。
        std::weak_ptr<WaitNode> node;
    };

    explicit State(Scheduler* scheduler, IOBackendPtr backend)
        : m_scheduler(scheduler), m_backend(std::move(backend)) {
        // 单 poller 模式：poll_once 从「直接 epoll_wait」切换为「从 poller
        // 线程的批量队列取事件」，IOManager 构造期据此决定 worker 是否还
        // 自己 poll。默认关闭，保证存量行为不变。
        m_single_poller = env_flag_enabled("GO2CPP_IO_SINGLE_POLLER");
        if (!m_backend) {
            m_backend = CreateBackend();
        }
        if (m_backend) {
            std::lock_guard<std::mutex> lock(backend_owner_mutex());
            const auto [it, inserted] =
                backend_owners().emplace(m_backend.get(), this);
            if (!inserted && it->second != this) {
                m_init_error.store(EBUSY, std::memory_order_release);
                m_backend.reset();
                return;
            }
            m_backend_owner_registered = true;
        }
        if (!m_backend) {
            // P2-12：CreateBackend() 失败时不能只留一个空指针。把
            // LastBackendCreateError()（含「平台无内置后端」说明）写进诊断，
            // 错误码统一用 ENODEV。
            const std::string reason = LastBackendCreateError();
            m_init_error.store(ENODEV, std::memory_order_release);
            std::fprintf(stderr,
                         "[go2cpp::io] IOManager initialization failed: ENODEV "
                         "(no usable IO backend): %s\n",
                         reason.empty() ? "CreateBackend() returned null" : reason.c_str());
            return;
        }
        int initialize_error = 0;
        if (!m_backend->initialize(&initialize_error)) {
            m_init_error.store(initialize_error == 0 ? ENODEV : initialize_error,
                               std::memory_order_release);
            std::fprintf(stderr,
                         "[go2cpp::io] IOManager initialization failed: backend "
                         "initialize() error=%d\n",
                         initialize_error);
        }
    }

    ~State() {
        shutdown();
        if (m_backend) {
            m_backend->shutdown();
        }
        if (m_backend_owner_registered && m_backend) {
            std::lock_guard<std::mutex> lock(backend_owner_mutex());
            const auto found = backend_owners().find(m_backend.get());
            if (found != backend_owners().end() && found->second == this) {
                backend_owners().erase(found);
            }
        }
    }

    bool start() {
        std::lock_guard<std::mutex> lifecycle_lock(m_lifecycle_mutex);
        {
            if (m_accepting.load(std::memory_order_acquire)) {
                return true;
            }
            if (m_permanently_stopped.load(std::memory_order_acquire) ||
                m_init_error.load(std::memory_order_acquire) != 0) {
                return false;
            }
            m_stop_poller.store(false, std::memory_order_release);
            m_accepting.store(true, std::memory_order_release);
        }

        if (!m_worker_polling) {
            try {
                const auto self = shared_from_this();
                m_poller = std::thread([self] { self->poll_loop(); });
            } catch (...) {
                m_accepting.store(false, std::memory_order_release);
                m_stop_poller.store(true, std::memory_order_release);
                m_init_error.store(EAGAIN, std::memory_order_release);
                return false;
            }
        }
        m_running.store(true, std::memory_order_release);
        return true;
    }

    void shutdown() noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(m_lifecycle_mutex);
        WakeList wake;
        {
            // 先发布「不再接受新等待者」，再逐条带排空。register_wait 在
            // 条带锁内读取 accepting，因此两者之间没有丢唤醒窗口：
            //   - 先入队的节点一定被后续排空看到；
            //   - 后到的注册一定看到 accepting=false 并返回 ESHUTDOWN。
            m_accepting.store(false, std::memory_order_release);
            if (m_permanently_stopped.load(std::memory_order_acquire) &&
                !m_poller.joinable()) {
                return;
            }
            m_permanently_stopped.store(true, std::memory_order_release);
            m_stop_poller.store(true, std::memory_order_release);
            if (m_single_poller) {
                // 叫醒阻塞在批量队列上的 worker；它们看到停止标志后
                // 返回 -1，退回调度器条件变量路径。
                m_queue_cv.notify_all();
            }

            {
                // 先清定时器表，再逐条带排空：drain_queue_locked 会在条带锁
                // 内取定时器锁（顺序 条带 -> 定时器），所以这里必须先释放。
                std::lock_guard<std::mutex> timer_lock(m_timer_mutex);
                m_deadline_index.clear();
                m_deadline_order.clear();
            }
            for (auto& stripe : m_stripes) {
                std::lock_guard<std::mutex> lock(stripe.mutex);
                for (auto& entry : stripe.slots) {
                    FdSlot& slot = *entry.second;
                    invalidate_registration_locked(slot);
                    drain_queue_locked(slot.readers, WaitStatus::kCancelled,
                                       ECANCELED, wake);
                    drain_queue_locked(slot.writers, WaitStatus::kCancelled,
                                       ECANCELED, wake);
                }
                stripe.slots.clear();
            }
        }

        wake_nodes(wake);
        tickle();
        if (m_poller.joinable() &&
            m_poller.get_id() != std::this_thread::get_id()) {
            m_poller.join();
        }
        if (m_single_poller) {
            // 停止后队列里的事件已无意义：所有等待者已在上面的条带排空
            // 中以 kCancelled 完成，丢弃不会留下悬挂 G。
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            m_queue_head = m_queue_tail;
            m_queue_depth.store(0, std::memory_order_release);
        }
        m_running.store(false, std::memory_order_release);
    }

    bool is_running() const noexcept {
        return m_running.load(std::memory_order_acquire);
    }

    /**
     * @brief 在 fd 所属条带锁内校验代际、复用/新建等待节点、（必要时）二次确认 pending 就绪并 arm epoll。
     *
     * @param fd [in] 等待的 fd 编号——无 token 时要求 >=0 且已打开；有 token 时必须与 token 的代际一致。
     * @param event [in] 等待方向——kRead/kWrite；event_mask 为 0 时置 EINVAL 并返回空。
     * @param deadline [in] 绝对截止时刻——nullopt 表示无超时，不创建定时器节点。
     * @param error [out] 失败错误码——成功时写 0；可为 nullptr；失败时写入 errno 风格值，调用方据此映射 WaitStatus。
     * @param expected_descriptor [in] 代际令牌——所有权移交本函数；可为 nullptr，此时先查 FdSlot 缓存再 Capture。
     *
     * @return
     * - 非空 NodePtr：节点已入队，且（若需要）已 arm epoll——调用方**必须**最终经 complete/recycle_node 归还；
     * - nullptr：注册失败，原因见 `*error`——调用方**不要** park，按 ESHUTDOWN/EBADF/EINVAL 直接返回。
     *
     * ## 定位
     * 等待队列的唯一入队点，同时是 fd 代际（close/dup2）与 epoll arm 之间的线性化门。
     * 写错会出现「已入队但未 arm epoll」——该等待永远收不到就绪，表现为永久挂起而非错误。
     *
     * ## 步骤
     * step1. 校验 token 与 fd 的一致性以及事件掩码，失败即回错误码，不触碰任何容器；
     * step2. 取当前 task 与描述符令牌：优先复用 FdSlot 缓存（省一次 F_GETFD 与全局注册锁），否则 Capture；
     * step3. 进入 fd 条带锁并二次校验代际——这是 close/dup2 与入队之间的第二个线性化点，防止旧代际被重新放回队列；
     * step4. 维护 FdSlot 的代际与 descriptor 引用，同代际复用同一控制块，避免每轮 Wait 重新分配 Token；
     * step5. 消耗 pending 就绪提示，并用零超时原生 poll 二次确认，避免把已被业务线程读空的 stale ready 当成就绪；
     * step6. arm epoll；失败则回滚节点、槽位与定时器；仅新增定时器时 tickle，避免空转唤醒。
     *
     * ## 并发/失败语义
     * - 调用约束：必须在 managed Fiber 上调用；内部取条带锁与 m_mutex，调用方不得再持同类锁。
     * - 原子性：入队与 epoll arm 在同一 m_mutex 内完成，对 complete/notify_close 线性化。
     * - 失败语义：不抛异常（新节点分配失败经 error 回 ENOMEM）；失败时节点未入队，容器保持原状。
     * - 不变量：返回非空节点时该节点在对应读写队列中恰好出现一次；返回 nullptr 时队列与 epoll 注册均无变化。
     */
    NodePtr register_wait(SocketHandle fd, IOEvent event,
                          std::optional<TimePoint> deadline, int* error,
                          DescriptorTokenPtr expected_descriptor) {
        // Hook 调用通常已经捕获了代际 token。此路径不再重复取得全局
        // 描述符注册锁，也不重复执行 F_GETFD；token 的有效位就是 close/
        // dup2 交接的线性化结果。未提供 token 的裸 API 仍保留完整校验。
        if (error != nullptr) {
            *error = 0;
        }
        // step1: 校验 token 与 fd 的一致性及事件掩码；失败只回错误码，不触碰任何容器。
        if ((expected_descriptor &&
             (!expected_descriptor->valid() || expected_descriptor->fd() != fd)) ||
            (!IsValidSocket(fd) && !expected_descriptor)) {
            if (error != nullptr) {
                *error = EBADF;
            }
            return {};
        }

        const std::uint32_t mask = event_mask(event);
        if (mask == 0) {
            if (error != nullptr) {
                *error = EINVAL;
            }
            return {};
        }

        auto task = Scheduler::current_task();
        // step2: 取当前 task 与代际令牌——先查 FdSlot 缓存（省 F_GETFD 与全局注册锁），未命中才 Capture。
        DescriptorTokenPtr descriptor = std::move(expected_descriptor);
        if (!descriptor) {
            // 同一 fd 的连续等待通常跨越多个 Fiber 调度轮次，但仍由同一
            // FdSlot 持有有效代际 token。先读本地缓存，避免每轮 F_GETFD
            // 和全局 descriptor registry 锁；首次注册或 close/dup2 后才
            // 回退到 Capture。这里只复制 shared_ptr，不跨锁持有 State。
            SlotStripe& cached_stripe = stripe_for(fd);
            std::lock_guard<std::mutex> lock(cached_stripe.mutex);
            const auto cached = cached_stripe.slots.find(fd);
            if (cached != cached_stripe.slots.end() &&
                cached->second->descriptor &&
                cached->second->descriptor->valid() &&
                cached->second->descriptor->fd() == fd) {
                descriptor = cached->second->descriptor;
            }
        }
        if (!descriptor) {
            descriptor = DescriptorGuard::Capture(fd);
        }
        // Capture 已经在描述符注册表锁内完成 F_GETFD 校验；下面 m_mutex
        // 下的 valid/fd 二次检查仍是 close/dup2 与发布等待节点之间的
        // 线性化门。若缓存 token 在两次加锁之间失效，直接返回 EBADF，
        // 不把旧代际重新放回等待队列。
        if (!descriptor) {
            if (error != nullptr) {
                *error = EBADF;
            }
            return {};
        }
        NodePtr node;
        // 本轮是否新增了「早于已知最近截止」的定时器——只有这种新增才需要
        // 打断可能正按旧截止时间睡眠的 poller；deadline 更晚时它睡醒后会
        // 自己重算，无需 eventfd。
        bool timer_advanced = false;

        // step3: 进入 fd 条带锁并二次校验代际；这是 close/dup2 与入队之间的第二个线性化点，防止旧代际回队列。
        int arm_error = 0;
        {
            // 同一 fd 的注册/完成/关闭/事件处理都落在这一条带上，因此下面
            // 的代际检查与入队仍然线性化；不同 fd 的等待互不串行。
            SlotStripe& stripe = stripe_for(fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            if (!m_accepting.load(std::memory_order_acquire)) {
                if (error != nullptr) {
                    *error = ESHUTDOWN;
                }
                return {};
            }
            // 首次校验与取得 m_mutex 之间可能正好发生 close/dup2。
            // 关闭路径先使 DescriptorToken 失效，再唤醒旧 waiter；如果
            // 这里不在发布节点前再次检查，关闭完成后本次 wait 仍会把
            // 旧 fd 放回队列，既没有新的 epoll 注册者，也没有后续关闭
            // 事件可以唤醒它，最终形成永久挂起。该检查是 fd 代际门的
            // 第二个线性化点；检查后到入队期间的失效仍由同一 m_mutex
            // 下的 notify_close 排空处理。
            if (descriptor &&
                (!descriptor->valid() || descriptor->fd() != fd)) {
                if (error != nullptr) {
                    *error = EBADF;
                }
                return {};
            }

            for (auto it = s_node_cache().begin(); it != s_node_cache().end(); ++it) {
                if (it->first == this) {
                    node = std::move(it->second);
                    s_node_cache().erase(it);
                    node->reset();
                    break;
                }
            }
            if (!node) {
                try {
                    node = std::make_shared<WaitNode>();
                } catch (...) {
                    if (error != nullptr) {
                        *error = ENOMEM;
                    }
                    return {};
                }
            }
            node->fd = fd;
            node->event = event;
            node->scheduler = m_scheduler;
            node->task = std::move(task);
            node->descriptor = std::move(descriptor);

            // step4: 维护 FdSlot 的代际与 descriptor 引用，同代际复用同一控制块，避免每轮 Wait 重新分配 Token。
            auto found = stripe.slots.find(fd);
            if (found == stripe.slots.end()) {
                auto slot = std::make_unique<FdSlot>();
                slot->fd = fd;
                slot->generation = next_generation_locked(stripe);
                found = stripe.slots.emplace(fd, std::move(slot)).first;
            }
            FdSlot& slot = *found->second;
            const auto node_descriptor = node->descriptor;
            if (node_descriptor &&
                slot.generation != node_descriptor->generation()) {
                if (!slot.readers.empty() || !slot.writers.empty()) {
                    if (error != nullptr) {
                        *error = ESTALE;
                    }
                    return {};
                }
                invalidate_registration_locked(slot);
                slot.generation = node_descriptor->generation();
                slot.pending_read = false;
                slot.pending_write = false;
                slot.descriptor = node_descriptor;
            } else if (!slot.descriptor) {
                slot.descriptor = node_descriptor;
            } else if (slot.descriptor->valid() && node_descriptor &&
                       slot.descriptor->generation() ==
                           node_descriptor->generation()) {
                // FdSlot 持有强令牌，后续同 fd 等待复用同一个控制块，
                // 避免每轮 Wait 都重新分配 DescriptorToken。
                node->descriptor = slot.descriptor;
            }
            node->id = next_node_id_locked();
            node->generation = slot.generation;

            try {
                // step5: 消耗 pending 就绪提示，并用零超时 poll 二次确认，避免把已被读空的 stale ready 当成就绪。
                bool consume_pending = event == IOEvent::kRead
                                           ? slot.pending_read
                                           : slot.pending_write;
                // 公平性限流：连续快速命中达到上限后强制一次「入队 + MOD +
                // park」，把 worker 让给其他 fiber。限流路径不做探测，因此
                // 必须 force_rearm：缓冲区若有残留，只有 MOD 会让内核重新
                // 检查并上报，否则 waiter 会永久 park。
                if (consume_pending && event == IOEvent::kRead &&
                    slot.fast_wakes >= kFastWakeLimit) {
                    consume_pending = false;
                    slot.fast_wakes = 0;
                    slot.force_rearm = true;
                }
                bool pending_ready = consume_pending;
                if (consume_pending) {
                    // pending 只是 epoll 的候选提示；FD 可能已被业务线程
                    // 读空。用零超时 poll 做最终确认，避免 stale ready。
                    pollfd probe{};
                    probe.fd = fd;
                    probe.events = event == IOEvent::kRead
                                       ? static_cast<short>(POLLIN | POLLPRI)
                                       : POLLOUT;
                    const int probe_result = ::PollSocketsOnce(&probe, 1);
                    if (probe_result < 0 && errno != EINTR) {
                        pending_ready = false;
                        (void)claim(*node, WaitStatus::kError,
                                    errno == 0 ? EIO : errno);
                    } else if (probe_result <= 0 ||
                               (probe.revents & POLLNVAL) != 0) {
                        pending_ready = false;
                    } else if ((probe.revents &
                                (POLLIN | POLLOUT | POLLPRI | POLLERR |
                                 POLLHUP
#ifdef POLLRDHUP
                                 | POLLRDHUP
#endif
                                 )) == 0) {
                        pending_ready = false;
                    }
                }
                if (consume_pending && pending_ready) {
                    if (event == IOEvent::kRead) {
                        // 粘性 pending：本次探测命中说明缓冲区仍有数据，
                        // 下一次 wait 应继续探测（否则会退回每事件一次 MOD）。
                        slot.pending_read = true;
                        ++slot.fast_wakes;
                    } else {
                        slot.pending_write = false;
                    }
                    (void)claim(*node, WaitStatus::kReady, 0);
                } else if (node->outcome.load(std::memory_order_relaxed) == 0) {
                    if (event == IOEvent::kRead) {
                        slot.pending_read = false;
                    } else {
                        slot.pending_write = false;
                    }
                    queue_for(slot, event).push_back(node);
                }
                if (deadline.has_value() &&
                    node->outcome.load(std::memory_order_relaxed) == 0) {
                    // 锁顺序：条带 -> 定时器。只有带 deadline 的等待走到这里，
                    // 普通 IO 等待不碰定时器锁。
                    std::lock_guard<std::mutex> timer_lock(m_timer_mutex);
                    timer_advanced =
                        m_deadline_order.empty() ||
                        *deadline < m_deadline_order.begin()->first;
                    const auto order = m_deadline_order.emplace(*deadline, node->id);
                    m_timer_count.fetch_add(1, std::memory_order_release);
                    try {
                        m_deadline_index.emplace(
                            node->id, TimerRecord{order, std::weak_ptr<WaitNode>(node)});
                    } catch (...) {
                        m_deadline_order.erase(order);
                        m_timer_count.fetch_sub(1, std::memory_order_release);
                        throw;
                    }
                    node->timer_armed.store(true, std::memory_order_release);
                }
            } catch (...) {
                erase_node_locked(slot, node);
                erase_timer_locked(*node);
                if (slot.readers.empty() && slot.writers.empty() &&
                    !slot.registered) {
                    stripe.slots.erase(found);
                }
                if (error) {
                    *error = ENOMEM;
                }
                return {};
            }

            // step6: arm epoll；失败回滚节点/槽位/定时器。仅新增定时器时才 tickle，避免无谓唤醒。
            arm_error = update_interest_locked(slot);
            if (arm_error != 0) {
                erase_node_locked(slot, node);
                erase_timer_locked(*node);
                (void)claim(*node, WaitStatus::kError, arm_error);
                if (!slot.registered && slot.readers.empty() &&
                    slot.writers.empty()) {
                    stripe.slots.erase(found);
                }
            }
        }

        if (arm_error != 0) {
            if (error != nullptr) {
                *error = arm_error;
            }
            return node;
        }

        // 只有**新增定时器**才需要打断正在 epoll_wait 的 worker：它可能按
        // 旧的最近截止时间睡着，而新 deadline 更早。无 deadline 的注册
        // （s3 的空闲长连接 recv 就是这一类）只需把 fd 交给内核，就绪事件
        // 会正常唤醒 poller；无条件 tickle 只会把全部空闲 worker 踢醒再睡
        // 回去 —— 实测每请求 0.93 次 eventfd 写被放大成 10.9 次 epoll_wait
        // 返回和 10.9 次 eventfd read。
        if (timer_advanced) {
            tickle();
        }
        return node;
    }

    bool complete(const NodePtr& node, WaitStatus status,
                  int system_error) noexcept {
        if (!node || !node->begin_operation()) {
            return false;
        }
        if (!claim(*node, status, system_error)) {
            node->end_operation();
            return false;
        }

        WakeList wake;
        wake.push_back(node);
        {
            SlotStripe& stripe = stripe_for(node->fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            erase_timer_locked(*node);
            const auto found = stripe.slots.find(node->fd);
            if (found != stripe.slots.end() &&
                found->second->generation == node->generation) {
                FdSlot& slot = *found->second;
                erase_node_locked(slot, node);
                const int arm_error = update_interest_locked(slot);
                if (arm_error != 0) {
                    fail_slot_locked(slot, arm_error, wake);
                }
                // 不在这里删除空闲 slot。
                //
                // s3（1 万空闲连接）每次请求完成后都会走到这里：删掉 slot
                // 会让下一次 wait 重新 Capture（一次 F_GETFD = fcntl）并
                // 重新走 EPOLL_CTL_ADD，实测每请求 6.1 次 fcntl + 10.8 次
                // epoll_ctl（s2 只有 1.26 / 2.50）。保留 slot 后这两项都
                // 降为「命中缓存 + MOD」。
                //
                // 回收责任由 fd 真正关闭时的 notify_close/lock 排空与
                // purge_terminal_locked 承担；空闲连接常驻成本约 120B/条。
            }
        }
        wake_nodes(wake);
        tickle();
        return true;
    }

    void recycle_node(NodePtr node) noexcept {
        if (!node) {
            return;
        }
        const bool had_callbacks =
            node->callbacks_registered.load(std::memory_order_acquire);
        node->stop_callbacks();
        node->stop_operations();
        // stop_operations 已经确认没有迟到的完成/唤醒操作。无 Context
        // 的热路径没有外部回调可以再次访问节点，因此不必再取得
        // wake_mutex；带 Context 的节点仍保留 disarm，隔离迟到取消回调。
        if (had_callbacks) {
            node->disarm();
        }
        node->reset();
        try {
            // 常见高并发 IO 会在同一批 Fiber 上反复等待；保留较大的
            // M-local 节点缓存，减少 shared_ptr/WaitNode 的重复分配。
            if (s_node_cache().size() < 4096) {
                s_node_cache().emplace_back(this, std::move(node));
            }
        } catch (...) {
            // 缓存只是性能优化，分配失败不影响等待语义。
        }
    }

    // 仅允许队列头节点由补采样路径完成，保持同一 fd/方向的 FIFO。
    bool complete_if_head(const NodePtr& node, WaitStatus status,
                          int system_error) noexcept {
        if (!node) {
            return false;
        }
        WakeList wake;
        {
            SlotStripe& stripe = stripe_for(node->fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            const auto found = stripe.slots.find(node->fd);
            if (found == stripe.slots.end() ||
                found->second->generation != node->generation) {
                return false;
            }
            FdSlot& slot = *found->second;
            Queue& queue = queue_for(slot, node->event);
            purge_terminal_locked(queue);
            if (queue.empty() || queue.front().get() != node.get()) {
                return false;
            }
            // 在确认仍是队头后再取得操作令牌，和 poller 的
            // take_ready_locked 共用同一条带锁线性化。这样 shutdown 的
            // drain 不会遇到“外部已登记但节点尚未从队列取出”的窗口。
            if (!node->begin_operation()) {
                return false;
            }
            if (!claim(*node, status, system_error)) {
                node->end_operation();
                if (node->outcome.load(std::memory_order_acquire) != 0) {
                    queue.pop_front();
                }
                return false;
            }
            queue.pop_front();
            if (node->event == IOEvent::kRead) {
                slot.pending_read = false;
            } else {
                slot.pending_write = false;
            }
            erase_timer_locked(*node);
            // 补采样完成节点时，poller 可能已经把旧 registration 的
            // 事件放进内核队列。删除 registration 使迟到事件被忽略，
            // 同时只在这个需要消费旧事件的路径付出 DEL/ADD 成本。
            if (slot.readers.empty() && slot.writers.empty() &&
                slot.registered) {
                invalidate_registration_locked(slot);
            }
            const int arm_error = update_interest_locked(slot);
            if (arm_error != 0) {
                fail_slot_locked(slot, arm_error, wake);
            }
            if (slot.readers.empty() && slot.writers.empty() &&
                !slot.registered) {
                stripe.slots.erase(found);
            }
            wake.push_back(node);
        }
        wake_nodes(wake);
        tickle();
        return true;
    }

    bool cancel(SocketHandle fd, IOEvent event) noexcept {
        return finish_fd(fd, event, false, WaitStatus::kCancelled,
                         ECANCELED);
    }

    bool cancel_all(SocketHandle fd) noexcept {
        return finish_fd(fd, IOEvent::kRead, true, WaitStatus::kCancelled,
                         ECANCELED);
    }

    bool notify_close(SocketHandle fd) noexcept {
        WakeList wake;
        bool found_slot = false;
        {
            SlotStripe& stripe = stripe_for(fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            const auto found = stripe.slots.find(fd);
            if (found == stripe.slots.end()) {
                return false;
            }
            found_slot = true;
            FdSlot& slot = *found->second;
            invalidate_registration_locked(slot);
            drain_queue_locked(slot.readers, WaitStatus::kClosed, EBADF, wake);
            drain_queue_locked(slot.writers, WaitStatus::kClosed, EBADF, wake);
            stripe.slots.erase(found);
        }
        wake_nodes(wake);
        tickle();
        return found_slot;
    }

private:
    // 前置声明：SlotStripe 的完整定义放在 FdSlot 之后（它需要 FdSlot 的
    // 完整类型），但引用该类型的成员函数声明出现在类的前部。访问控制必须
    // 与后面的定义一致，因此同样放在 private 区。
    struct SlotStripe;

    /**
     * @brief 把等待节点的终态从「未完成」原子地改成 `(status, system_error)`。
     *
     * ## 为什么必须 CAS（不能用普通赋值 + 锁）
     *
     * 一个节点可能被**两个源**同时完成：epoll 事件（`process_event_locked`）与
     * 定时器到期（`expire_timers`）或 Context 取消回调。`outcome == 0` 表示
     * 「还没有人认领」，CAS 成功者才算真正完成 —— 这同时保证了 IO 完成序
     * （**就绪优先于超时/取消**）不依赖锁的获取顺序。
     *
     * 失败方必须放弃：重复 `wake` 会把同一个 G 放回队列两次，表现为「一个 G
     * 被两个 worker 同时执行」，比丢唤醒更难查。
     *
     * @return true 表示本次调用赢得了节点；false 表示别的源已先完成。
     */
    static bool claim(WaitNode& node, WaitStatus status,
                      int system_error) noexcept {
        std::uint64_t expected = 0;
        return node.outcome.compare_exchange_strong(
            expected, encode_outcome(status, system_error),
            std::memory_order_acq_rel, std::memory_order_acquire);
    }

    static Queue& queue_for(FdSlot& slot, IOEvent event) noexcept {
        return event == IOEvent::kRead ? slot.readers : slot.writers;
    }

    static void erase_node_from_queue(Queue& queue,
                                      const NodePtr& node) noexcept {
        const auto found = std::find(queue.begin(), queue.end(), node);
        if (found != queue.end()) {
            queue.erase(found);
        }
    }

    static void erase_node_locked(FdSlot& slot,
                                  const NodePtr& node) noexcept {
        erase_node_from_queue(queue_for(slot, node->event), node);
    }

    static void purge_terminal_locked(Queue& queue) noexcept {
        queue.erase(std::remove_if(queue.begin(), queue.end(),
                                   [](const NodePtr& node) {
                                       return !node ||
                                              node->outcome.load(
                                                  std::memory_order_acquire) !=
                                                  0;
                                   }),
                    queue.end());
    }

    // 节点 id 只用于定时器索引，全局唯一即可。用原子自增避免为了取一个
    // 数字去拿定时器锁（本函数在 register_wait 的条带锁内调用）。
    std::uint64_t next_node_id_locked() noexcept {
        const auto id =
            m_next_node_id.fetch_add(1, std::memory_order_relaxed) + 1;
        return id == 0
                   ? m_next_node_id.fetch_add(1, std::memory_order_relaxed)
                   : id;
    }

    // 代际计数按条带独立：generation 只与同一个 fd（同一条带）的节点比较，
    // 跨条带没有可比性，因此不需要全局计数器。
    std::uint64_t next_generation_locked(SlotStripe& stripe) noexcept {
        if (++stripe.next_generation == 0) {
            ++stripe.next_generation;
        }
        return stripe.next_generation;
    }

    std::uint64_t next_registration_id_locked() noexcept {
        for (;;) {
            const auto next =
                m_next_registration_id.fetch_add(1, std::memory_order_relaxed) + 1;
            const auto sequence = next & kRegistrationSequenceMask;
            // 0 表示槽空闲/未发布，0xFFFFFFFF 是 Windows 槽表的占位序号：
            // 两者都不能作为真实 token 发布，否则迟到事件可能匹配占位槽。
            if (sequence != 0 && sequence != 0xFFFFFFFFULL) {
                return sequence;
            }
        }
    }

    /// 调用者必须已持有该节点所属 fd 的条带锁（锁顺序：条带 -> 定时器）。
    /// 节点从未挂过 deadline 时完全不加锁：这条快速路径覆盖了所有无超时的
    /// IO 等待，否则每次 complete 都要抢一次全局定时器锁（实测 s2 因此掉 5%）。
    void erase_timer_locked(const WaitNode& node) noexcept {
        if (!node.timer_armed.load(std::memory_order_acquire)) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_timer_mutex);
        node.timer_armed.store(false, std::memory_order_release);
        const auto timer = m_deadline_index.find(node.id);
        if (timer == m_deadline_index.end()) {
            return;
        }
        m_deadline_order.erase(timer->second.order);
        m_deadline_index.erase(timer);
        m_timer_count.fetch_sub(1, std::memory_order_release);
    }

    void invalidate_registration_locked(FdSlot& slot) noexcept {
        if (slot.registered && m_backend) {
            std::unique_lock<std::mutex> lock(m_epoll_mutex,
                                              std::try_to_lock);
            (void)m_backend->remove(slot.fd);
        }
        slot.registered = false;
        slot.armed = false;
        slot.interest = 0;
        release_registration_slot(slot.registration_slot);
        slot.registration_slot = 0;
        slot.registration_id = 0;
        slot.force_rearm = false;
    }

    int update_interest_locked(FdSlot& slot) noexcept {
        purge_terminal_locked(slot.readers);
        purge_terminal_locked(slot.writers);

        std::uint32_t interest = 0;
        if (!slot.readers.empty()) {
            interest |= kReadMask;
        }
        if (!slot.writers.empty()) {
            interest |= kWriteMask;
        }

        const bool one_shot =
            m_backend && m_backend->supports_one_shot();
        // 契约查询收敛为一次（io_backend.hpp 的 supports_zero_interest 契约）。
        // 旧实现同一条路径查询三次，分支条件互相依赖，读起来无法判断到底
        // 哪条契约在生效；现在能力位只取一次，两个分支显式对应契约条款。
        const bool zero_interest =
            m_backend && m_backend->supports_zero_interest();
        if (interest == 0) {
            // 边沿触发后端：等待队列为空也保留注册与上次的兴趣位。事件在
            // 无等待者时由 process_event_locked 记为 pending，下一次
            // register_wait 会消费它；这样稳态下不再需要 epoll_ctl。
            // 只有支持「零兴趣注册」的后端（epoll）才能这么做：wsa_poll 是
            // 水平触发且不支持 events=0，保留会让每轮 WSAPoll 立即返回同一
            // 事件、poller 忙循环（A4 P1-1）。不支持时继续走删除路径。
            if (!one_shot && slot.registered && zero_interest) {
                // A4 P1-2：保留内核注册，但 interest 必须归零。interest 是
                // 等待队列的精确投影；若停留在旧值，process_event_locked 里
                // 「interest==0 且 ERR/HUP」的失效判据永不命中，对端 RST 后
                // 无等待者时 EPOLLHUP 每轮重报，poller 100% CPU 忙循环。
                //
                // 契约条款 2（io_backend.hpp）：返回 true 的后端承诺
                // interest==0 的注册可保留，因此这里不产生任何后端调用。
                slot.interest = 0;
                return 0;
            }
            if (one_shot) {
                // ONESHOT 事件返回后已自动停用；保留内核注册和代际，
                // 下一次 waiter 通过 MOD 重新 arm。取消路径若仍 armed
                // 则必须 DEL，避免无等待者时收到 HUP/ERR。
                if (!slot.registered || !slot.armed) {
                    slot.interest = 0;
                    return 0;
                }
                invalidate_registration_locked(slot);
                return 0;
            }
            // 契约条款 3：不支持零兴趣的后端必须删除注册；尚未注册时无需
            // 任何动作。走到 invalidate 的能力位一定是 false——这是契约 4 的
            // 断言点（Debug 构建失败即后端/分支不一致）。
            if (slot.registered) {
                assert(!zero_interest);
                invalidate_registration_locked(slot);
            }
            slot.interest = 0;
            return 0;
        }

        // interest 必须是当前等待队列的精确投影。旧实现只在“新集合是
        // 旧集合子集”时直接返回，导致 READ|WRITE 收缩为 WRITE 后仍保留
        // READ 注册；水平触发下会持续收到无消费者的 READ 事件并忙循环。
        if (slot.registered && slot.interest == interest &&
            (!one_shot || slot.armed) && !slot.force_rearm) {
            return 0;
        }

        std::uint32_t token_slot = slot.registration_slot;
        if (token_slot == 0) {
            token_slot = acquire_registration_slot(slot.fd);
            if (token_slot == 0) {
                // P2-12：Windows 的 token 高 32 位依赖固定槽表（1<<16）。
                // 旧实现直接返回裸 ENOSPC，现场无法区分「槽表耗尽」与其它
                // 注册失败；统一走可诊断出口（容量 + fd + 修复建议）。
                return RegistrationSlotExhaustedError(kRegistrationSlotCount,
                                                      slot.fd);
            }
            slot.registration_slot = token_slot;
        }
        const std::uint32_t registration_sequence =
            static_cast<std::uint32_t>(next_registration_id_locked());
        const std::uint64_t registration_id = make_registration_token(
            slot.fd, token_slot, registration_sequence);

        int result;
        {
            // 与 invalidate_registration_locked 一致：低并发时串行化避开内核
            // 自旋，高并发时退化直连（try_lock 失败不阻塞）。
            std::unique_lock<std::mutex> lock(m_epoll_mutex,
                                              std::try_to_lock);
            result = m_backend
                         ? m_backend->add_or_modify(
                               slot.fd, interest, registration_id,
                               slot.registered)
                         : ENODEV;
        }
        if (result != 0) {
            const int saved_error = result;
            return saved_error;
        }

        slot.registered = true;
        slot.armed = !one_shot || interest != 0;
        slot.interest = interest;
        slot.registration_id = registration_id;
        publish_registration_token(token_slot, registration_sequence);
        slot.force_rearm = false;
        return 0;
    }

    void drain_queue_locked(Queue& queue, WaitStatus status, int system_error,
                            WakeList& wake) noexcept {
        // 终止性排空（close / 取消 / 超时 / 错误 / 停止）的契约是
        // **唤醒该队列中的每一个等待者**，不是只处理到第一个忙节点。
        //
        // 旧实现从队头逐个 pop，遇到 begin_operation() 失败的队头就
        // break。该队头正被另一条完成路径（典型是 Context 取消回调的
        // complete()，它先在锁外 begin_operation + claim，再取 m_mutex）
        // 处理，于是队列里其余的等待者被留在原地；而 notify_close()
        // 紧接着无条件删除 FdSlot，这些节点既没有 epoll 注册、也不在
        // 任何定时器里（无 deadline 时），最终永久 park。
        //
        // 这里的规则与 take_ready_locked() 不同：就绪事件必须保持同一
        // fd/方向上的 FIFO（不越过队头），而关闭/取消是终止状态，必须
        // 覆盖整个队列。忙节点保留原位，交给它自己的完成路径唤醒；
        // 其余节点在本函数内 claim 并移出。
        for (auto it = queue.begin(); it != queue.end();) {
            NodePtr node = *it;
            if (!node) {
                it = queue.erase(it);
                continue;
            }
            const bool started = node->begin_operation();
            if (!started) {
                // 另一条完成路径正持有该节点的操作令牌：它会在完成后
                // 自行唤醒并移除节点。跳过它，继续处理后面的等待者。
                ++it;
                continue;
            }
            if (claim(*node, status, system_error)) {
                it = queue.erase(it);
                erase_timer_locked(*node);
                // 成功 claim 的节点由 WakeList 的唤醒路径统一
                // end_operation()，这里不能提前结束操作。
                wake.push_back(std::move(node));
                continue;
            }
            // 节点已被另一路径抢先 claim：移除但不再重复唤醒。
            if (node->outcome.load(std::memory_order_acquire) != 0) {
                it = queue.erase(it);
            } else {
                ++it;
            }
            node->end_operation();
        }
    }

    void fail_slot_locked(FdSlot& slot, int system_error,
                          WakeList& wake) noexcept {
        invalidate_registration_locked(slot);
        drain_queue_locked(slot.readers, WaitStatus::kError, system_error,
                           wake);
        drain_queue_locked(slot.writers, WaitStatus::kError, system_error,
                           wake);
    }

    NodePtr take_ready_locked(Queue& queue) noexcept {
        while (!queue.empty()) {
            NodePtr node = queue.front();
            const bool started = node && node->begin_operation();
            if (started && claim(*node, WaitStatus::kReady, 0)) {
                queue.pop_front();
                erase_timer_locked(*node);
                return node;
            } else if (started) {
                if (node->outcome.load(std::memory_order_acquire) != 0) {
                    queue.pop_front();
                }
                node->end_operation();
            } else {
                // 队头正在由取消、超时或零超时补采样路径处理；不能
                // 越过它，否则会破坏同一 fd/方向上的 FIFO。
                return {};
            }
        }
        return {};
    }

    void process_event_locked(std::uint64_t registration_id,
                              std::uint32_t events,
                              WakeList& wake) noexcept {
            const SocketHandle fd = lookup_event_fd(registration_id);
            if (!IsValidSocket(fd)) {
                return;
            }
            SlotStripe& stripe = stripe_for(fd);
            const auto registration = stripe.slots.find(fd);
            if (registration == stripe.slots.end()) {
                return;
            }
            FdSlot& slot = *registration->second;
            if (!slot.registered || slot.registration_id != registration_id) {
                return;
            }
            const bool one_shot =
                m_backend && m_backend->supports_one_shot();
            if (one_shot) {
                // epoll 已消费一次性事件；后续只接受新的代际 token。
                if (!slot.armed) {
                    return;
                }
                slot.armed = false;
            }
            const auto interest = slot.interest;

            // events=0 用于高频等待复用注册，但 Linux 仍会为已关闭 fd
            // 报告 EPOLLERR/EPOLLHUP。此时不能把错误写入 pending 位，
            // 否则 poller 会反复收到同一个 HUP 并忙循环；直接失效该代际
            // 注册，后续若有新 waiter 会重新完成 token/generation 校验。
            // A4 P1-2：除 interest 位外，再用「等待队列为空」兜底——队列
            // 为空就说明该 ERR/HUP 没有消费者，必须走 DEL 注销，不能把
            // 事件留在内核里等下一轮重报。
            if ((interest == 0 ||
                 (slot.readers.empty() && slot.writers.empty())) &&
                (events & (0x04U | 0x08U)) != 0) {
                invalidate_registration_locked(slot);
                if (slot.readers.empty() && slot.writers.empty()) {
                    stripe.slots.erase(fd);
                }
                return;
            }

            const bool error_or_hup = (events & 0x0cU) != 0;
            const bool read_ready = error_or_hup || (events & kReadMask) != 0;
            const bool write_ready = error_or_hup || (events & kWriteMask) != 0;
            if (read_ready && (interest & kReadMask) != 0) {
                if (auto node = take_ready_locked(slot.readers)) {
                    // readiness 已交给具体 waiter，但缓冲区可能仍有残留：ET
                    // 不会为残留再发边沿。保留 pending_read，下一次 wait 先用
                    // 零超时 poll 确认——命中即可免掉一次 MOD + park；未命中
                    // 仍走原来的 MOD 重新 arm（安全路径不变）。
                    slot.pending_read = true;
                    wake.push_back(std::move(node));
                } else {
                    slot.pending_read = true;
                }
            }
            if (write_ready && (interest & kWriteMask) != 0) {
                if (auto node = take_ready_locked(slot.writers)) {
                    slot.pending_write = false;
                    wake.push_back(std::move(node));
                } else {
                    slot.pending_write = true;
                }
            }

            // EPOLLET：本轮边沿已被消费。同一 fd 还有等待者时，必须让内核
            // 重新检查就绪状态并再产生一次边沿，否则后续等待者永远等不到。
            if (!one_shot && (!slot.readers.empty() || !slot.writers.empty())) {
                slot.force_rearm = true;
            }

            const int arm_error = update_interest_locked(slot);
            if (arm_error != 0) {
                fail_slot_locked(slot, arm_error, wake);
            }
            if (slot.readers.empty() && slot.writers.empty() &&
                !slot.registered) {
                stripe.slots.erase(fd);
            }
    }

    void process_event(std::uint64_t registration_id,
                       std::uint32_t events) noexcept {
        WakeList wake;
        {
            const SocketHandle fd = lookup_event_fd(registration_id);
            if (!IsValidSocket(fd)) {
                return;
            }
            SlotStripe& stripe = stripe_for(fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            process_event_locked(registration_id, events, wake);
        }
        wake_nodes(wake);
    }

    // 批量处理一次 epoll_wait 返回的事件。
    //
    // 每个事件只拿自己 fd 所属条带的锁，处理完立即释放——这是万连接场景的
    // 关键。旧实现把整批 256 个事件放在同一把全局锁下处理（锁内还有
    // epoll_ctl），12 个 M 实际只有一个能推进，实测并行度约 1.7 核。现在
    // 不同 fd 的事件可以由不同 M 真正并行处理，同一 fd 仍由同一条带锁串行化。
    //
    // 迟到的 registration token 仍由 locked helper 忽略；所有 Fiber 在释放
    // 条带锁后统一唤醒。
    /**
     * @brief 批量处理一次 `epoll_wait` 返回的事件（IO 事件的主出口）。
     * @param events 后端返回的事件数组；为空或 `count == 0` 时直接返回。
     * @param count 事件个数。
     *
     * ## 定位
     *
     * 由 `poll_once()` 在 `m_backend->wait()` 之后调用，是**所有 IO 就绪**进入
     * 调度器的唯一入口。它把「事件 → fd 槽位 → 等待者」的解析、唤醒收集、
     * 批量投递三件事串起来。
     *
     * ## 步骤
     *
     * step1. 空检查后准备 `WakeList`（本批次所有要唤醒的等待者）；
     * step2. 逐事件：跳过 `kWakeRegistration`（tickle 用的 eventfd，由
     *        `poll_once` 单独排空），按 fd 取所属条带锁，在锁内调
     *        `process_event_locked` —— 它把 fd 事件翻译成等待者的完成状态，
     *        并把等待者追加到 `wake`（**不在锁内唤醒**）；
     * step3. 全部事件处理完、锁释放后一次性 `wake_nodes(wake)`。
     *
     * ## 并发/失败语义
     *
     * - **每事件只持自己 fd 所属条带的锁**（`SlotStripe`，64 分条），处理完
     *   立即释放。旧实现把整批 256 个事件放在同一把全局锁下（锁内还有
     *   `epoll_ctl`），12 个 M 实际只有一个能推进，实测并行度约 1.7 核；
     * - **同一 fd 仍由同一条带锁串行化**，不会有两个 M 同时处理同一 fd；
     * - 迟到的 `registration_token`（fd 已关闭并复用）由 `process_event_locked`
     *   内部忽略，不会误唤醒新连接的等待者；
     * - **唤醒必须在锁外**：`wake_nodes` 会重新入队并可能触发跨 M 通知，
     *   持条带锁做这件事会与 `register_wait` 形成锁序环。
     */
    void process_events_batch(const BackendEvent* events,
                              std::size_t count) noexcept {
        if (events == nullptr || count == 0) {
            return;
        }
        WakeList wake;
        for (std::size_t index = 0; index < count; ++index) {
            if (events[index].token == kWakeRegistration) {
                continue;
            }
            const SocketHandle event_fd = lookup_event_fd(events[index].token);
            if (!IsValidSocket(event_fd)) {
                continue;
            }
            SlotStripe& stripe = stripe_for(event_fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            process_event_locked(events[index].token, events[index].events,
                                 wake);
        }
        wake_nodes(wake);
    }

    // 到期处理分两阶段：先在定时器锁内摘出到期节点，释放之后再按 fd 条带
    // 处理。锁顺序约定是「条带锁 -> m_timer_mutex」，因此这里绝不能持定时器
    // 锁去拿条带锁，否则会与 register_wait/complete 形成环。
    void expire_timers() noexcept {
        // 绝大多数 IO 等待没有 deadline（s2/s3 的空闲 recv 就是这一类）。
        // 没有定时器时不必取全局锁、也不必读时钟。
        if (m_timer_count.load(std::memory_order_acquire) == 0) {
            return;
        }
        WakeList wake;
        for (;;) {
            NodePtr node;
            {
                std::lock_guard<std::mutex> lock(m_timer_mutex);
                const auto now = Clock::now();
                if (m_deadline_order.empty() ||
                    m_deadline_order.begin()->first > now) {
                    break;
                }
                const auto order = m_deadline_order.begin();
                const std::uint64_t node_id = order->second;
                const auto timer = m_deadline_index.find(node_id);
                if (timer != m_deadline_index.end()) {
                    node = timer->second.node.lock();
                    m_deadline_index.erase(timer);
                    if (node) {
                        node->timer_armed.store(false,
                                                std::memory_order_release);
                    }
                }
                m_deadline_order.erase(order);
                m_timer_count.fetch_sub(1, std::memory_order_release);
            }
            // 超时路径也必须先登记活动操作，才能与 WakeList::wake_nodes
            // 中的 end_operation 一一配对。否则使用计数型生命周期时会
            // 出现下溢；当前互斥量实现也需要这一配对来保持复用顺序。
            const bool operation_started = node && node->begin_operation();
            if (!operation_started ||
                !claim(*node, WaitStatus::kTimeout, ETIMEDOUT)) {
                if (operation_started) {
                    node->end_operation();
                }
                continue;
            }
            {
                SlotStripe& stripe = stripe_for(node->fd);
                std::lock_guard<std::mutex> lock(stripe.mutex);
                const auto found = stripe.slots.find(node->fd);
                if (found != stripe.slots.end() &&
                    found->second->generation == node->generation) {
                    FdSlot& slot = *found->second;
                    erase_node_locked(slot, node);
                    const int arm_error = update_interest_locked(slot);
                    if (arm_error != 0) {
                        fail_slot_locked(slot, arm_error, wake);
                    }
                    if (slot.readers.empty() && slot.writers.empty() &&
                        !slot.registered) {
                        stripe.slots.erase(found);
                    }
                }
            }
            wake.push_back(std::move(node));
        }
        wake_nodes(wake);
    }

    /**
     * @brief 重扫全部 fd 条带，剔除「后端仍注册但描述符已关闭」的残留项。
     *
     * @return 剔除的残留注册数；0 表示当前注册表里没有可剔除的坏 fd。
     *
     * ## 定位
     * Windows 的 `WSAPoll` 按 fd 快照轮询：某个 SOCKET 被关闭（关闭前没有
     * 走 `notify_close`）后，下一次 `WSAPoll` 会返回 `WSAEINVAL`。这是
     * **可恢复错误**——把坏 fd 从注册表里清掉即可继续 poll。若不清理，
     * 错误每轮重演，poller 只能 fail-stop（A4 P1-1）。
     *
     * ## 步骤
     * step1. 逐条带持锁扫描：`registered && !descriptor_is_open(fd)` 即坏 fd；
     * step2. 失效其注册（后端 remove + 释放路由槽），下一轮 poll 不再把它
     *        放进 `WSAPoll`/epoll 快照；
     * step3. 该 fd 上若还有等待者，用 EBADF 以错误完成（不能永久 park）；
     * step4. 无等待者的坏 slot 直接从条带表删除；
     * step5. 锁外统一唤醒，不在条带锁内进调度器。
     *
     * ## 并发/失败语义
     * - 调用约束：只在 poller 线程或接管 poll 的 worker 上调用（与
     *   process_events_batch 同一执行流，天然串行）；
     * - noexcept，不分配动态内存（WakeList 为侵入式链表）；
     * - 与 register_wait 的竞争由条带锁串行化：本函数看到的坏 fd 一定已经
     *   close，不会误伤并发注册的新 fd。
     */
    std::size_t prune_stale_registrations() noexcept {
        WakeList wake;
        std::size_t pruned = 0;
        for (auto& stripe : m_stripes) {
            std::lock_guard<std::mutex> lock(stripe.mutex);
            for (auto it = stripe.slots.begin(); it != stripe.slots.end();) {
                FdSlot& slot = *it->second;
                if (!slot.registered || descriptor_is_open(slot.fd)) {
                    ++it;
                    continue;
                }
                invalidate_registration_locked(slot);
                drain_queue_locked(slot.readers, WaitStatus::kError, EBADF,
                                   wake);
                drain_queue_locked(slot.writers, WaitStatus::kError, EBADF,
                                   wake);
                ++pruned;
                if (slot.readers.empty() && slot.writers.empty()) {
                    it = stripe.slots.erase(it);
                } else {
                    ++it;
                }
            }
        }
        wake_nodes(wake);
        return pruned;
    }

    /**
     * @brief 后端 wait 失败后的统一停机路径：拒绝新注册并唤醒全部等待者。
     *
     * @param error_code [in] 触发停机的 errno 风格错误码（正数）。
     * @param rescans [in] 已做过的坏 fd 重扫重试次数，仅用于日志。
     *
     * ## 定位
     * 与 `poll_loop` 旧的失败分支语义一致，但抽出来供 `poll_once`（worker
     * 轮询）复用。写错的后果：等待者既没有事件、也没有超时、也没有错误
     * 唤醒，永久 park——正是 A4 P1-1 的「IO 与超时全停且无日志」。
     *
     * ## 并发/失败语义
     * - noexcept；持条带锁排空队列（锁顺序：条带 -> 定时器，与全局约定一致）；
     * - 先发布 `m_accepting=false` / `m_stop_poller=true`，保证后续注册看到
     *   停机状态而不是挂进一个不再有人驱动的 epoll；
     * - 唤醒在锁外进行，避免在条带锁内调用调度器。
     */
    void fail_stop_all(int error_code, int rescans) noexcept {
        WakeList wake;
        {
            m_init_error.store(error_code, std::memory_order_release);
            m_accepting.store(false, std::memory_order_release);
            m_stop_poller.store(true, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            for (auto& stripe : m_stripes) {
                std::lock_guard<std::mutex> lock(stripe.mutex);
                for (auto& entry : stripe.slots) {
                    FdSlot& slot = *entry.second;
                    invalidate_registration_locked(slot);
                    drain_queue_locked(slot.readers, WaitStatus::kError,
                                       error_code, wake);
                    drain_queue_locked(slot.writers, WaitStatus::kError,
                                       error_code, wake);
                }
            }
        }
        // 明确日志：旧实现静默返回 -1，现场无法判断「IO 全停」的原因。
        std::fprintf(stderr,
                     "[go2cpp::io] poller fail-stop: back-end wait failed "
                     "errno=%d after %d stale-registration rescan(s); "
                     "waking %zu waiter(s)\n",
                     error_code, rescans, wake.size());
        wake_nodes(wake);
    }

    /**
     * @brief 带「坏 fd 重扫」恢复的多路复用等待（poller 与 worker 共用）。
     *
     * @param events [out] 事件输出数组——写入不超过 capacity 项。
     * @param capacity [in] 数组容量，必须大于 0。
     * @param timeout_fn [in] 计算本次 wait 超时的可调用对象；每轮重试重新
     *        求值，保证 expire_timers 改变最近截止时间后不沿用旧超时。
     * @param error_out [out] 失败时写入正的 errno 风格错误码；成功不写。
     * @param rescans [out] 已执行的坏 fd 重扫重试次数；供 fail-stop 日志。
     *
     * @return
     * - >=0：就绪事件数——调用方**必须**继续按事件分发；
     * - <0：后端不可用——调用方**必须**走 `fail_stop_all`，不要只返回 -1
     *   让 worker 退回条件变量等待。
     *
     * ## 定位
     * A4 P1-1 的修复点：旧实现把 `wait()<0` 直接当致命错误，既不结算到期
     * 定时器，也不清理 `WSAPoll`/epoll 注册表里已关闭的 fd，于是同一错误
     * 每轮重演，IO 与超时全停。
     *
     * ## 步骤
     * step1. 计算本轮超时并调用后端 wait，EINTR 无限重试（保持原语义：
     *        只重试 wait，不重试整个函数，避免重复分发事件）；
     * step2. 成功直接返回事件数；
     * step3. 失败**先** `expire_timers()`——后端短暂不可用也不能冻结超时，
     *        否则 `WaitFor` 的 deadline 永远不到点；
     * step4. 仅 EINVAL/EBADF 视为「注册表残留坏 fd」的可恢复错误：重扫剔除
     *        坏 fd，用重算后的超时重试，最多 3 次；
     * step5. 其它错误、重试耗尽或没有可剔除项 → 返回 <0，由调用方 fail-stop。
     *
     * ## 并发/失败语义
     * - 调用约束：单线程进入（poller 线程或接管 poll 的 worker）；
     * - noexcept；错误只通过返回值与 error_out 传出；
     * - 不变量：返回 <0 之前，本轮已到期的定时器一定已经结算。
     */
    template <typename TimeoutFn>
    int wait_with_recovery(BackendEvent* events, std::size_t capacity,
                           TimeoutFn&& timeout_fn, int* error_out,
                           int& rescans) noexcept {
        // 3 次足以覆盖一批注册里同时残留多个已关闭 SOCKET 的常见情形。
        constexpr int kMaxStaleRescans = 3;
        for (;;) {
            const int timeout_ms = timeout_fn();
            int count;
            do {
                count = m_backend
                            ? m_backend->wait(events, capacity, timeout_ms)
                            : -ENODEV;
            } while (count < 0 && -count == EINTR);
            if (count >= 0) {
                return count;
            }
            const int error_code = -count;
            // step3: 错误路径也必须结算超时——否则 WaitFor 永久不到点。
            expire_timers();
            if (error_code != EINVAL && error_code != EBADF) {
                if (error_out != nullptr) {
                    *error_out = error_code;
                }
                return -1;
            }
            if (rescans >= kMaxStaleRescans) {
                if (error_out != nullptr) {
                    *error_out = error_code;
                }
                return -1;
            }
            ++rescans;
            if (error_out != nullptr) {
                *error_out = error_code;
            }
            // step4: EINVAL/EBADF 优先怀疑后端注册表里残留了已关闭 fd。
            // 剔除后本轮重试；没有可剔除项说明错误另有来源，直接停机。
            if (prune_stale_registrations() == 0) {
                return -1;
            }
        }
    }

    int poll_timeout_ms() const noexcept {
        if (m_timer_count.load(std::memory_order_acquire) == 0) {
            return m_stop_poller.load(std::memory_order_acquire) ? 0 : -1;
        }
        std::lock_guard<std::mutex> lock(m_timer_mutex);
        if (m_stop_poller.load(std::memory_order_acquire)) {
            return 0;
        }
        if (m_deadline_order.empty()) {
            return -1;
        }
        const auto now = Clock::now();
        if (m_deadline_order.begin()->first <= now) {
            return 0;
        }
        const auto remaining = m_deadline_order.begin()->first - now;
        // 在从时钟周期转换前先限制范围。max() 截止时间可能比毫秒类型更宽，
        // 直接转换会回绕成负数，导致 epoll_wait 失败而不是进行轮询。
        constexpr auto kMaxPollSeconds =
            std::chrono::seconds(std::numeric_limits<int>::max());
        const auto bounded = std::min(
            remaining,
            std::chrono::duration_cast<Clock::duration>(kMaxPollSeconds));
        const auto milliseconds =
            std::chrono::duration_cast<std::chrono::milliseconds>(bounded);
        std::uint64_t rounded = static_cast<std::uint64_t>(milliseconds.count());
        if (milliseconds < bounded) {
            ++rounded;
        }
        return static_cast<int>(std::min<std::uint64_t>(
            rounded, static_cast<std::uint64_t>(
                         std::numeric_limits<int>::max())));
    }

    void drain_wake_fd() noexcept {
        if (m_backend) {
            m_backend->drain_wake();
        }
    }

    void poll_loop() noexcept {
        constexpr int kEventBatch = 1024;
        BackendEvent events[kEventBatch];
        for (;;) {
            {
                if (m_stop_poller.load(std::memory_order_acquire)) {
                    break;
                }
                // register_wait 在对应 fd 的条带锁内发布 epoll 节点；这里
                // 登记等待者之后，并发发布才需要 eventfd 打断 epoll_wait。
                m_waiters.fetch_add(1, std::memory_order_release);
            }
            int poll_error = 0;
            int rescans = 0;
            const int count = wait_with_recovery(
                events, kEventBatch,
                [this] {
                    // 单 poller 模式下队列仍有积压时用零超时继续搬事件，
                    // 尽快把内核就绪排空到本地批量队列；否则按最近定时器
                    // 截止时间等待。
                    return m_single_poller &&
                                   m_queue_depth.load(
                                       std::memory_order_acquire) != 0
                               ? 0
                               : poll_timeout_ms();
                },
                &poll_error, rescans);
            m_waiters.fetch_sub(1, std::memory_order_release);

            if (count < 0) {
                // wait_with_recovery 已先结算过期定时器，并尝试剔除残留的
                // 坏 fd；仍失败说明后端不可用。fail-stop 会唤醒全部等待者
                // 并打日志，不能静默退出。
                if (!m_stop_poller.load(std::memory_order_acquire)) {
                    fail_stop_all(poll_error != 0 ? poll_error : EIO, rescans);
                }
                break;
            }

            bool saw_wake = false;
            for (int index = 0; index < count; ++index) {
                saw_wake = saw_wake ||
                           events[index].token == kWakeRegistration;
            }
            if (saw_wake) {
                drain_wake_fd();
                m_tickle_pending.exchange(0, std::memory_order_acq_rel);
            }
            if (m_single_poller) {
                // 只登记事件，不在 poller 线程里解析 fd / 唤醒 fiber：
                // 解析与唤醒交给取到批次的 worker，poller 保持单线程最简。
                enqueue_events(events, static_cast<std::size_t>(count));
            } else {
                process_events_batch(events,
                                     static_cast<std::size_t>(count));
            }
            expire_timers();

            if (m_stop_poller.load(std::memory_order_acquire)) {
                break;
            }
        }
        if (m_single_poller) {
            m_queue_cv.notify_all();
        }
        m_running.store(false, std::memory_order_release);
    }

    /**
     * @brief 踢醒一个正在后端等待的线程（poller 或自行轮询的 worker）。
     * @details 无等待者时直接返回，不产生系统调用。有等待者时用 eventfd
     *          合并多次踢醒：一个计数就足以触发一次 epoll 返回，其余注册
     *          会被被踢醒的线程在重新计算超时时合并处理。
     */
    /// @brief 启用「worker 自己轮询」后不再需要独立的 poller 线程。
    /// @details 独立 poller 线程会和 worker 抢同一个 epoll 队列：它抢到事件
    ///          就必须跨线程唤醒 worker，等于把已经消除的 handoff 又加回来。
    ///          因此启用 worker 轮询时只保留 worker 作为等待者；timer 的
    ///          到期处理也由 worker 的 epoll_wait 超时驱动。
    void set_worker_polling(bool enabled) noexcept { m_worker_polling = enabled; }
    /// @brief 是否允许 scheduler worker 进入 poll（false = 只有独立 poller 线程 poll）。
    bool worker_polling() const noexcept { return m_worker_polling; }

    /// @brief 是否启用「单 poller + 批量交付」（构造期读取，之后只读）。
    bool single_poller() const noexcept { return m_single_poller; }
    /// @brief 关闭 single_poller 模式（仅构造期使用，线程启动前）。
    void disable_single_poller() noexcept { m_single_poller = false; }

    void tickle() noexcept {
        if (!m_backend) {
            return;
        }
        // 本线程正在 poll（处理事件或到期定时器）时不必叫醒别人：它处理完
        // 这批事件就回到 worker_loop 从本 P 队列取任务，而 wake_io() 一律把
        // G 投回本 P。s1 每请求因此少掉数次 eventfd 写入 + 对端 epoll_wait
        // 返回 + drain_wake() 的 read 系统调用。
        if (t_inside_poll) {
            return;
        }
        if (m_waiters.load(std::memory_order_acquire) == 0) {
            return;
        }
        // 计数语义：只让 0→1 的那次写 eventfd；drain 侧用 exchange(0)
        // 清零。这样 drain 之后到达的 tickle 必然看到 0 并重新写，
        // 不会出现「布尔合并 + drain 竞态」吞掉最后一次唤醒。
        if (m_tickle_pending.fetch_add(1, std::memory_order_acq_rel) == 0) {
            m_backend->wake();
        }
    }

    // ---- 单 poller 模式的批量交付 ----
    //
    // 生产端：专用 poller 线程（poll_loop）独占 epoll，把就绪事件按批
    // 登记进下面的环形队列；消费端：空闲 worker 调 poll_once ->
    // drain_event_batch，一次取一批再逐个解析 fd/唤醒 fiber。
    //
    // 为什么不是无锁队列：生产端唯一、消费端只在锁内搬指针，临界区是
    // 「memcpy + 两个索引」，远小于每事件取条带锁 + epoll_ctl 的代价；
    // 引入自研 MPSC 反而增加 ABA/内存序风险。m_queue_depth 只做锁外提示。
    //
    // 不丢事件：环形队列满时不丢弃，由 poller 就地处理溢出尾部；
    // shutdown 时残留事件对应的等待者已由 shutdown 统一以 kCancelled 唤醒，
    // 因此丢弃队列内容不会产生悬挂 G。
    /**
     * @brief 把一批后端事件登记进本地批量队列；队列满时就地处理溢出尾部。
     *
     * @param events [in] 后端返回的事件数组——借用，函数返回后失效；count>0 时不可为 nullptr。
     * @param count [in] 事件个数——0 表示无事件，立即返回。
     * @return 无返回值；事件要么入队，要么在本线程被 process_events_batch 处理。
     *
     * ## 定位
     * 单 poller 模式唯一的生产端。写错（丢事件）会让对应 fd 的等待者
     * 永久 park；队列满时直接丢弃是最危险的退化，因此这里改为就地处理。
     *
     * ## 步骤
     * step1. 加队列锁，把能放下的前缀拷进环形缓冲并发布深度；
     * step2. 有入队则唤醒一个等待中的 worker；
     * step3. 剩余放不下的尾部在本线程批量处理，保证不丢事件。
     *
     * ## 并发/失败语义
     * - 调用约束：只允许 poller 线程调用（单生产者）；与消费端通过 m_queue_mutex 互斥；
     * - 原子性：入队与 m_queue_depth 发布在同一临界区完成，消费端看到非零深度必有事件；
     * - 失败语义：noexcept，无动态分配，不会因内存不足丢事件。
     */
    void enqueue_events(const BackendEvent* events,
                        std::size_t count) noexcept {
        if (events == nullptr || count == 0) {
            return;
        }
        std::size_t offset = 0;
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            while (offset < count &&
                   m_queue_tail - m_queue_head < kEventQueueCapacity) {
                m_event_queue[m_queue_tail & (kEventQueueCapacity - 1)] =
                    events[offset];
                ++m_queue_tail;
                ++offset;
            }
            if (offset != 0) {
                m_queue_depth.store(m_queue_tail - m_queue_head,
                                    std::memory_order_release);
            }
        }
        if (offset != 0) {
            m_queue_cv.notify_one();
        }
        if (offset < count) {
            // 队列满（消费端长时间不空闲的极端情况）：poller 就地处理
            // 尾部，宁可在本线程多花时间也不能丢事件。
            m_queue_overflow.fetch_add(1, std::memory_order_relaxed);
            process_events_batch(events + offset, count - offset);
        }
    }

    /**
     * @brief 单 poller 模式下 worker 的等待入口：批量取事件、逐个唤醒、结算定时器。
     *
     * @param timeout_ms [in] 最长等待毫秒——负数按 0 处理；还会被最近定时器截止时间收紧。
     *
     * @return
     * - >=0：本轮取到/处理的事件数（0 表示超时或纯定时器结算）——调用方**必须**继续循环；
     * - -1：IOManager 已停止——调用方**不要**重试，按关停路径退出。
     *
     * ## 定位
     * 单 poller 模式下唯一的「队列 -> 等待节点」出口。一次取最多 256 个
     * 事件后统一交给 process_events_batch（按 fd 条带锁逐个解析），因此
     * 唤醒以批为单位摊薄，而不是每个事件一次跨线程通知。
     *
     * ## 步骤
     * step1. 归一化超时（负数归零、被最近定时器收紧）；
     * step2. 队列空时在条件变量上等到「有事件 / 停止 / 超时」；
     * step3. 锁内搬一批事件到栈上缓冲并同步深度；
     * step4. 批量解析事件（FIFO 顺序、每 fd 条带锁串行）；若仍有积压再叫醒一个 worker；
     * step5. 结算到期定时器；停止且空队列返回 -1。
     *
     * ## 并发/失败语义
     * - 调用约束：只在 scheduler worker 线程（IO 空闲路径）调用；
     * - 原子性：取事件在队列锁内完成，同一事件只会被一个 worker 取走；
     * - 失败语义：noexcept；停止返回 -1，不阻塞、不留状态；
     * - 不变量：返回 >=0 时本轮取到的事件已全部交由 process_events_batch。
     */
    int drain_event_batch(int timeout_ms) noexcept {
        int effective = timeout_ms < 0 ? 0 : timeout_ms;
        const int deadline_timeout = poll_timeout_ms();
        if (deadline_timeout == 0) {
            effective = 0;
        } else if (deadline_timeout > 0 && deadline_timeout < effective) {
            effective = deadline_timeout;
        }
        constexpr std::size_t kConsumerBatch = 1024;
        BackendEvent events[kConsumerBatch];
        std::size_t count = 0;
        {
            std::unique_lock<std::mutex> lock(m_queue_mutex);
            if (m_queue_depth.load(std::memory_order_acquire) == 0 &&
                !m_stop_poller.load(std::memory_order_acquire)) {
                m_queue_cv.wait_for(
                    lock, std::chrono::milliseconds(effective), [this] {
                        return m_queue_depth.load(
                                   std::memory_order_acquire) != 0 ||
                               m_stop_poller.load(
                                   std::memory_order_acquire);
                    });
            }
            while (count < kConsumerBatch &&
                   m_queue_head != m_queue_tail) {
                events[count++] =
                    m_event_queue[m_queue_head & (kEventQueueCapacity - 1)];
                ++m_queue_head;
            }
            m_queue_depth.store(m_queue_tail - m_queue_head,
                                std::memory_order_release);
        }
        if (count != 0) {
            process_events_batch(events, count);
            if (m_queue_depth.load(std::memory_order_acquire) != 0) {
                m_queue_cv.notify_one();
            }
        }
        expire_timers();
        if (count == 0 && m_stop_poller.load(std::memory_order_acquire)) {
            return -1;
        }
        return static_cast<int>(count);
    }

    /**
     * @brief 在调用者线程上完成一次后端轮询（Go runtime.netpoll 模型）。
     *
     * @details
     * worker 无 G 可跑时直接调用本函数：epoll_wait、就绪事件处理、G 入队
     * 全部发生在同一个 M 上，因此不再需要「poller 线程 -> 条件变量 ->
     * worker」的跨线程唤醒。poller 线程仍在运行，两者共用同一个后端；内核
     * 的条带锁 + 单事件队列保证一个就绪事件只会交给其中一个等待者。
     *
     * @param timeout_ms 最长等待毫秒数（>=0）。调用方传入调度器的 idle_wait；
     *                   这里再与最近的定时器截止时间取较小值，保证 sleep/
     *                   超时的精度不被空转等待拖慢。
     * @return >0 表示处理了事件；0 表示正常超时；<0 表示后端不可用（已停止
     *         或出错），调用方应退回条件变量等待，避免忙循环。
     */
    /**
     * @brief 做一次「等待 IO 事件 + 处理 + 处理到期定时器」的完整循环。
     * @param timeout_ms 最长等待毫秒数（>=0）。调用方传入调度器的 `idle_wait`；
     *                   这里再与最近的定时器截止时间取较小值，保证 sleep/超时
     *                   的精度不被空转等待拖慢。
     * @return >0 表示处理了事件；0 表示正常超时；<0 表示后端不可用（已停止或
     *         出错），调用方应退回条件变量等待，避免忙循环。
     *
     * ## 定位
     *
     * `Scheduler` 在 worker 空闲时通过 `set_io_idle_poller` 注入的回调调用本函数。
     * 它是 **IO 与调度器之间的唯一驱动点**：一次调用把「等事件 → 分发事件 →
     * 处理超时」串完，中间不返回调度器。
     *
     * ## 步骤
     *
     * step1. 后端可用性检查：无后端或已请求停止时返回 -1（让调用方退回阻塞
     *        等待，而不是空转）；
     * step2. 计算**有效超时**：取 `timeout_ms` 与 `poll_timeout_ms()`（最近
     *        定时器）的较小值；有定时器已到期时直接取 0（不等待，立刻处理）；
     * step3. 标记「正在 poll」（`m_waiters` / `t_inside_poll`），然后
     *        `m_backend->wait()`；被信号打断（`EINTR`）时重试；
     * step4. 若本批次含 `kWakeRegistration`，排空 eventfd 并清
     *        `m_tickle_pending`——eventfd 是计数语义，谁排空都行；
     * step5. 有事件则 `process_events_batch()`；**无论有无事件**都调
     *        `expire_timers()`（超时处理不能依赖 IO 事件到达）。
     *
     * ## 并发/失败语义
     *
     * - `t_inside_poll` 是本线程的「正在 poll」标记，供 `tickle()` 判断是否
     *   需要写 eventfd 打断（见 `inside_poll()`）；返回前必须复位；
     * - `m_waiters` 是**跨线程**计数：`stop()` 用它判断是否还有 poller 在跑；
     * - `EINTR` 只重试 `wait`，不重试整个函数——否则事件可能被重复处理；
     * - `noexcept`：本函数在 worker 空闲路径上，不能因异常把线程带崩；
     * - 有效超时为 0 时不阻塞，但**仍会**处理已经就绪的事件与到期定时器。
     */
    /**
     * @brief 执行一轮多路复用等待：算超时、等事件、处理就绪、清 eventfd 并触发到期定时器。
     *
     * @param timeout_ms [in] 本轮最长阻塞毫秒——负数按 0 处理（只做非阻塞轮询）；实际取值还会被最近定时器截止时间收紧。
     *
     * @return
     * - >=0：本轮返回的就绪事件数（可能为 0，表示超时）——调用方**必须**继续循环，不要把它当成结束；
     * - -1：后端缺失、poller 已停止或 wait 出错——调用方**不要**重试，按关停路径退出循环。
     *
     * ## 定位
     * 唯一把「内核就绪」转成「节点唤醒」的入口，也是 Worker 空闲时的 epoll 驱动点。
     * 写错会丢事件（节点永远不唤醒）或把 eventfd 唤醒计数吃错（tickle 失效），两者都让事件循环停摆。
     *
     * ## 步骤
     * step1. 校验后端与停止标志；把负超时归零，并用最近定时器截止时间收紧本轮超时；
     * step2. 在栈上开批量事件数组（刻意不写 `{}`，避免每轮无条件清零 4KB），登记本线程正在 poll；
     * step3. 调后端 wait，EINTR 时重试，返回后立即撤销登记；
     * step4. 若批次里出现 wake token，排空 eventfd 并清 pending 标志，保证下一次 tickle 能再次写入；
     * step5. 把就绪事件交给 process_events_batch 批量派发（内部按 fd 条带锁唤醒节点）；
     * step6. 结算到期定时器并清除 t_inside_poll 标记，返回就绪数。
     *
     * ## 并发/失败语义
     * - 调用约束：只能在 poller 线程（或接管 poll 的 M）上调用；不得与其他 poll_once 并发进入。
     * - 原子性：m_waiters 计数用 release/acquire 递增递减，供关闭路径判断「是否有人正在 epoll_wait」。
     * - 失败语义：noexcept；后端出错时返回 -1 并复位 t_inside_poll，不抛出、不残留状态。
     * - 不变量：返回 >=0 时本轮的到期定时器已触发、wake 计数已排空；t_inside_poll 在本函数退出时必为 false。
     */
    int poll_once(int timeout_ms) noexcept {
        if (!m_backend) {
            return -1;
        }
        if (m_stop_poller.load(std::memory_order_acquire)) {
            return -1;
        }
        // 单 poller 模式：worker 不再碰 epoll，只从批量队列取事件。
        if (m_single_poller) {
            return drain_event_batch(timeout_ms);
        }
        int effective = timeout_ms < 0 ? 0 : timeout_ms;
        // step1: 结算本轮超时——负值归零，并被最近定时器截止时间收紧，保证定时器不被 poll 拖过点。
        const int deadline_timeout = poll_timeout_ms();
        if (deadline_timeout == 0) {
            effective = 0;
        } else if (deadline_timeout > 0 && deadline_timeout < effective) {
            effective = deadline_timeout;
        }
        constexpr int kEventBatch = 1024;
        // 不写 `{}`：epoll_wait 只填充 count 个元素，值初始化会无条件
        // 清零 4KB（每次 poll_once 一次，空转时占主导）。
        BackendEvent events[kEventBatch];
        // step2: 登记「有人正在 epoll_wait」，关闭路径据此决定是否需要 eventfd 唤醒。
        m_waiters.fetch_add(1, std::memory_order_release);
        t_inside_poll = true;
        int poll_error = 0;
        int rescans = 0;
        const int count = wait_with_recovery(
            events, kEventBatch, [effective] { return effective; },
            &poll_error, rescans);
        m_waiters.fetch_sub(1, std::memory_order_release);
        if (count < 0) {
            // A4 P1-1：wait 已先结算过期定时器、并做过坏 fd 重扫；仍失败
            // 说明后端不可用。这里必须 fail-stop（唤醒全部等待者 + 日志），
            // 不能只返回 -1 让 worker 退回条件变量等待——那等于停掉 epoll
            // 的唯一驱动者，IO 与超时全部停摆且没有任何日志。
            fail_stop_all(poll_error != 0 ? poll_error : EIO, rescans);
            t_inside_poll = false;
            return -1;
        }
        // step3: 调后端等待；EINTR 重试，失败立即撤销登记并返回 -1。
        bool saw_wake = false;
        for (int index = 0; index < count; ++index) {
            saw_wake = saw_wake || events[index].token == kWakeRegistration;
        }
        // step4: 出现 wake token 时排空 eventfd 并清 pending，保证下一次 tickle 仍能写入。
        if (saw_wake) {
            // 由谁排空都行：eventfd 是计数语义，排空后 tickle 可以再次写入。
            drain_wake_fd();
            m_tickle_pending.exchange(0, std::memory_order_acq_rel);
        }
        if (count > 0) {
            // step5: 批量派发就绪事件，由内部按 fd 条带锁唤醒对应节点。
            process_events_batch(events, static_cast<std::size_t>(count));
        }
        // step6: 结算到期定时器并清除 poll 标记，保证标志在所有出口都被复位。
        expire_timers();
        t_inside_poll = false;
        return count;
    }

    void wake_nodes(WakeList& nodes) noexcept {
        std::vector<NodePtr> pending;
        try {
            pending.reserve(nodes.size());
            while (const auto node = nodes.pop_front()) {
                record_io_wake(node);
                pending.push_back(node);
            }
        } catch (...) {
            // 仅性能辅助容器分配失败时回退原始单节点唤醒，不能丢失
            // 已经从 WakeList 取出的节点。
            for (const auto& node : pending) {
                if (node) {
                    node->wake();
                    node->end_operation();
                }
            }
            while (const auto node = nodes.pop_front()) {
                if (node) {
                    node->wake();
                    node->end_operation();
                }
            }
            return;
        }

        std::vector<std::shared_ptr<Task>> tasks;
        try {
            tasks.reserve(pending.size());
            for (const auto& node : pending) {
                if (node) {
                    if (auto task = node->wake_task_claimed()) {
                        tasks.push_back(std::move(task));
                    }
                }
            }
        } catch (...) {
            for (const auto& node : pending) {
                if (node) {
                    node->wake();
                    node->end_operation();
                }
            }
            return;
        }

        if (tasks.size() > 1) {
            (void)m_scheduler->wake_io_batch(tasks);
        } else {
            for (const auto& node : pending) {
                if (node) {
                    node->wake();
                }
            }
        }
        for (const auto& node : pending) {
            if (node) {
                node->end_operation();
            }
        }
    }

    bool finish_fd(SocketHandle fd, IOEvent event, bool both, WaitStatus status,
                   int system_error) noexcept {
        WakeList wake;
        bool had_waiter = false;
        {
            SlotStripe& stripe = stripe_for(fd);
            std::lock_guard<std::mutex> lock(stripe.mutex);
            const auto found = stripe.slots.find(fd);
            if (found == stripe.slots.end()) {
                return false;
            }
            FdSlot& slot = *found->second;
            const std::size_t old_size = wake.size();
            drain_queue_locked(queue_for(slot, event), status, system_error,
                               wake);
            if (both) {
                drain_queue_locked(slot.writers, status, system_error, wake);
                if (event != IOEvent::kRead) {
                    drain_queue_locked(slot.readers, status, system_error,
                                       wake);
                }
            }
            had_waiter = wake.size() != old_size;
            const int arm_error = update_interest_locked(slot);
            if (arm_error != 0) {
                fail_slot_locked(slot, arm_error, wake);
            }
            if (slot.readers.empty() && slot.writers.empty() &&
                !slot.registered) {
                stripe.slots.erase(found);
            }
        }
        wake_nodes(wake);
        tickle();
        return had_waiter;
    }

    Scheduler* m_scheduler{nullptr};
    IOBackendPtr m_backend;
    bool m_backend_owner_registered{false};
    // poller 线程 + 所有自行轮询的 worker 中，当前正停在后端 wait 里的数量。
    std::atomic<std::size_t> m_waiters{0};
    std::atomic<std::uint32_t> m_tickle_pending{0};
    /// @brief 初始化/永久失败的错误码（0 表示正常）。
    ///
    /// ## 为什么是 atomic（P2-12）
    /// 写点跨线程：构造期（调用方线程）、`start()`（调用方线程）与
    /// `fail_stop_all()`（poller 线程）；读点同样跨线程（`start()` 与
    /// poller 的停机检查）。普通 int 在「poller fail-stop 写 / 调用方
    /// start 读」窗口是 C++ 内存模型下的 data race（UB）。这里用
    /// release/acquire 配对：错误码一旦发布，读方要么看到 0，要么看到
    /// 完整错误码，不存在撕裂。
    std::atomic<int> m_init_error{0};
    // 编译期守卫（P2-12 变异靶）：改回普通 int 会让本断言编译失败。
    static_assert(std::is_same<decltype(m_init_error), std::atomic<int>>::value,
                  "m_init_error 必须保持 std::atomic<int>（跨线程读写）");

    // fd 条带表：m_slots 按 fd 分片，每个条带自带锁与代际计数器。
    //
    // 为什么分片：万连接场景下一次 epoll_wait 会返回一批 256 个就绪事件。
    // 旧实现把整批事件放在同一把 m_mutex 下串行处理，而且每个事件还要在
    // 锁内执行 epoll_ctl。结果是 12 个 M 里只有一个能推进，实测并行度只有
    // 约 1.7 核，s3 的 p50 被拖到 400ms 量级。
    //
    // 为什么安全：分片键是 fd 数值本身，同一个 fd 永远落在同一条带；于是
    // 同一 fd 的 register_wait / complete / notify_close / 就绪事件处理仍由
    // 同一把互斥量串行化，代际与等待队列语义完全不变。不同 fd 走不同条带，
    // 可以真正并行。
    //
    // 锁顺序（全局约定，必须遵守）：条带锁 -> m_timer_mutex。
    // expire_timers() 因此分两阶段：先在 m_timer_mutex 内摘取到期节点，释放
    // 之后再逐条带处理，绝不反向嵌套。
    static constexpr std::size_t kSlotStripeCount = 64;
    // 读方向「免 MOD/park 快速命中」的连续次数上限：达到后强制走一次
    // 「入队 + MOD + park」，保证长期可读的 fd 不会独占 worker。
    static constexpr std::uint32_t kFastWakeLimit = 4;
    // alignas(64) 让每条带独占 cacheline：不带对齐时 SlotStripe 约 112 字节，
    // 相邻条带的锁与 map 会共用 cacheline，一个条带的正常写就会 invalidate
    // 另一个条带正在持有的锁，实测会把每请求 CPU 抬高 2 倍以上。
    /**
     * @brief fd 槽位表的一个条带（按 fd 低 6 位分片，共 64 条）。
     *
     * ## 定位
     *
     * `m_stripes[fd & 63]`。它与 hook 层的 `DescriptorStripe` 是**同一思路的两处实现**：
     * 前者保护「fd → 元数据」（hook 用），后者保护「fd → 等待队列」（IOManager 用）。
     * 两者都要求「同一 fd 永远落同一条带」，从而让同一 fd 的查/改/删天然互斥。
     *
     * ## 为什么分条（实测依据）
     *
     * 早期实现用一把全局 `m_mutex` 保护所有 fd 的槽位，`process_events_batch` 把
     * 整批 256 个事件放在同一把锁内处理（**锁内还有 `epoll_ctl`**），12 个 M 实际
     * 只有一个能推进，实测并行度约 1.7 核。分条后不同 fd 的事件可由不同 M 真并行，
     * 同一 fd 仍由条带锁串行化，FIFO 与代际不变式不变。
     */
    struct alignas(64) SlotStripe {
        /// @brief 保护本条带的 slots 与 next_generation；register_wait/complete/notify_close 竞争它。
        mutable std::mutex mutex;
        /// @brief fd → 等待状态；没有条目表示该 fd 当前没有等待者（或槽位已被回收）。
        std::unordered_map<SocketHandle, std::unique_ptr<FdSlot>> slots;
        /// @brief 本条带的下一个代际号；close/dup2 时递增，用于拒绝迟到事件。
        std::uint64_t next_generation{0};
    };
    /// @brief 取 fd 所属条带（`fd & 63`）；同一 fd 永远落在同一条带，取模用掩码避免除法。
    SlotStripe& stripe_for(SocketHandle fd) noexcept {
        return m_stripes[static_cast<std::size_t>(
                             static_cast<std::uintptr_t>(fd)) &
                         (kSlotStripeCount - 1)];
    }
    std::array<SlotStripe, kSlotStripeCount> m_stripes;

    std::mutex m_lifecycle_mutex;
    std::atomic<bool> m_accepting{false};
    std::atomic<bool> m_stop_poller{false};
    bool m_worker_polling{false};
    /// @brief 单 poller + 批量交付开关（构造期读取，之后只读）。
    bool m_single_poller{false};
    std::atomic<bool> m_permanently_stopped{false};
    std::atomic<bool> m_running{false};
    std::thread m_poller;

    // 单 poller 模式的批量交付队列：poller 单生产者、空闲 worker 多消费者。
    // 容量取 2 的幂以便用掩码取模；8192 × 16B = 128KB，稳态远低于该水位。
    static constexpr std::size_t kEventQueueCapacity = 8192;
    BackendEvent m_event_queue[kEventQueueCapacity];
    std::size_t m_queue_head{0};
    std::size_t m_queue_tail{0};
    std::atomic<std::size_t> m_queue_depth{0};
    std::mutex m_queue_mutex;
    std::condition_variable m_queue_cv;
    std::atomic<std::uint64_t> m_queue_overflow{0};

    // 定时器表是「最近截止时间」这个全局视图，无法按 fd 切开；但它不再是
    // 每个 IO 事件的必经之路，只在注册定时器与到期处理时短暂持有。
    // epoll_ctl 的内核 ep->mtx 在并发调用时会走 optimistic spinning：12 个 M
    // 同时 epoll_ctl 同一个 epoll fd 时内核自旋等锁，CPU 涨但吞吐不涨（实测
    // 低并发场景每请求 CPU 从 404us 涨到 900us，而 context switch 没有增加）。
    //
    // 但内核锁在高并发下比用户态锁更有效（实测万连接场景序列化 epoll_ctl
    // 会掉 24%）。因此这里用 try_lock 做自适应：
    //   - 抢到锁 -> 串行执行，避免内核自旋；
    //   - 抢不到 -> 说明当前并发已高，直接并发调用交给内核，不额外排队。
    // 只覆盖 epoll_ctl，不覆盖 slot 状态操作与 Fiber 唤醒。
    mutable std::mutex m_epoll_mutex;

    mutable std::mutex m_timer_mutex;
    // deadline 表里已登记条目数；0 时 expire_timers/poll_timeout_ms 走无锁快速路径。
    std::atomic<std::size_t> m_timer_count{0};
    DeadlineOrder m_deadline_order;
    std::unordered_map<std::uint64_t, TimerRecord> m_deadline_index;
    std::atomic<std::uint64_t> m_next_node_id{0};
    std::atomic<std::uint64_t> m_next_registration_id{0};

    // ---- v5：回放录制的资源编号（ResourceKind::kIoManager）----
    // 0 = 未注册（GO2CPP_REPLAY/DEBUG_DUMP 都关闭）。IO 事件的 fd 走事件
    // 的 res_fd 字段，资源编号只用来把「同一个 IOManager」分组。
    ::go2cpp::debug::ResourceId debug_resource{0};

    /// 当前 fd/方向上排队等待的 G 数（资源事件的 waiters 字段）。
    /// 只在 GO2CPP_DEBUG_RESOURCES 打开时被事件宏求值；OFF 构建返回 0。
    std::uint32_t waiter_depth(SocketHandle fd, IOEvent event) noexcept {
#if GO2CPP_DEBUG_RESOURCES
        SlotStripe& stripe = stripe_for(fd);
        std::lock_guard<std::mutex> lock(stripe.mutex);
        const auto found = stripe.slots.find(fd);
        if (found == stripe.slots.end()) {
            return 0;
        }
        return static_cast<std::uint32_t>(
            queue_for(*found->second, event).size());
#else
        (void)fd;
        (void)event;
        return 0;
#endif
    }

    /// 记录一次 IO 唤醒（v5）。所有唤醒路径都经过 wake_nodes()，因此
    /// 这里覆盖 epoll 就绪、超时、取消与 close 四种来源。
    void record_io_wake(const NodePtr& node) noexcept {
#if GO2CPP_DEBUG_RESOURCES
        if (!node) {
            return;
        }
        const auto result =
            decode_outcome(node->outcome.load(std::memory_order_acquire));
        GO2CPP_DEBUG_RESOURCE_EVENT_V5(
            kIoWake, debug_resource, 0,
            node->task ? node->task->id() : 0U, 0U,
            ToResourceResult(result.status), 0U, true, 0U,
            static_cast<std::int32_t>(node->fd), 0U, 0U);
#else
        (void)node;
#endif
    }
};

IOManager::IOManager(SchedulerConfig config, IOBackendPtr backend)
    : m_allow_idle_shrink(config.allow_idle_shrink),
      m_scheduler(std::move(config)),
      m_state(std::make_shared<State>(&m_scheduler, std::move(backend))) {
    m_scheduler.set_io_manager(this);
#if GO2CPP_DEBUG_RESOURCES
    if (m_state) {
        m_state->debug_resource =
            GO2CPP_DEBUG_RESOURCE_REGISTER(kIoManager, this, nullptr);
    }
#endif
    std::lock_guard<std::mutex> lock(manager_registry_mutex());
    manager_registry()[&m_scheduler] = this;
    const std::weak_ptr<State> weak_state(m_state);
    close_registry()[&m_scheduler] = [weak_state](SocketHandle fd) {
        if (const auto state = weak_state.lock()) {
            (void)state->notify_close(fd);
        }
    };
    // 让 M 在空闲时自己 epoll_wait：就绪事件由本线程处理，G 直接被投回
    // 本 P，消除 poller -> worker 的跨线程唤醒。必须在 start() 之前安装，
    // 所以放在构造期；State 生命周期短于 Scheduler，回调只用 weak_ptr。
    if (m_state) {
        // 单 poller 模式必须保留独立 poller 线程（worker_polling=false），
        // 否则没人消费 epoll；worker 仍装 idle 回调，用于批量取队列。
        // A4 P1-3：allow_idle_shrink=true 时调度器的 worker 永远不会进入
        // idle poller（src/concurrency/scheduler.cpp 的进入条件显式排除该
        // 配置）。若仍把轮询交给 worker，epoll 就没有任何驱动者，IO 事件
        // 与超时全部停摆。构造期检测该配置，强制保留独立 poller 线程。
        // 组合漏洞（A4 第 5 次复审 P1）：single_poller + allow_idle_shrink=true 时，
        // worker 永远不会进入 idle poller（scheduler.cpp:6524 显式排除该配置），而
        // single 模式的 poll_loop 只把事件入队、唯一消费者 drain_event_batch 无人调用
        // -> 无超时 IO 永久挂。强制关闭 single_poller：poll_loop 回到就地处理事件。
        if (m_state->single_poller() && m_allow_idle_shrink) {
            m_state->disable_single_poller();
        }
        // A4 第 2 次复审新 P1（Windows 专属）：wsa_poll 后端只允许单线程 wait，
        // 且 wait 共享 m_scratch/m_batch_tokens；默认 worker_polling=true 时多 M
        // 可并发进入 poll -> 数据竞争/token 错配。Windows 强制独立 poller。
#if defined(_WIN32)
        m_state->set_worker_polling(false);
#else
        m_state->set_worker_polling(!m_state->single_poller() &&
                                    !m_allow_idle_shrink);
#endif
        (void)m_scheduler.set_io_idle_poller(
            [weak_state](int timeout_ms) {
                const auto state = weak_state.lock();
                // A4 第 3/4 次复审：worker 是**唯一**的事件批量消费端（drain_event_batch）。
                // worker_polling=false 只是「worker 不得进入后端 wait」（Windows 的
                // wsa_poll 只允许单线程 wait 且共享 scratch/tokens），不能连队列消费一起关掉：
                // - single_poller=true 时 poll_once 只 drain 队列、不碰后端 wait -> 必须放行；
                // - 其余 worker_polling=false 的场景（Windows 独立 poller）才返回 -1。
                if (!state) {
                    return -1;
                }
                if (!state->single_poller() && !state->worker_polling()) {
                    return -1;
                }
                return state->poll_once(timeout_ms);
            },
            [weak_state] {
                const auto state = weak_state.lock();
                if (state) {
                    state->tickle();
                }
            });
    }
}

IOManager::~IOManager() {
    shutdown();
#if GO2CPP_DEBUG_RESOURCES
    if (m_state) {
        GO2CPP_DEBUG_RESOURCE_UNREGISTER(m_state->debug_resource);
        m_state->debug_resource = 0;
    }
#endif
    m_scheduler.set_io_manager(nullptr);
    std::lock_guard<std::mutex> lock(manager_registry_mutex());
    const auto found = manager_registry().find(&m_scheduler);
    if (found != manager_registry().end() && found->second == this) {
        manager_registry().erase(found);
    }
    close_registry().erase(&m_scheduler);
}

bool IOManager::start() {
    if (!m_state || !m_state->start()) {
        return false;
    }
    try {
        m_scheduler.start();
    } catch (...) {
        // poller 不能超过失败的 worker 启动过程继续存活，否则重试或销毁管理器
        // 的调用者会看到仍接受注册的 epoll 状态，而 Scheduler 已经回滚。
        m_state->shutdown();
        return false;
    }
    if (!m_scheduler.is_running()) {
        m_state->shutdown();
        return false;
    }
    return true;
}

void IOManager::shutdown() {
    if (m_state) {
        m_state->shutdown();
    }
    m_scheduler.shutdown();
}

bool IOManager::is_running() const noexcept {
    return m_state && m_state->is_running() && m_scheduler.is_running();
}

std::shared_ptr<Task> IOManager::go(Task::Function function) {
    return m_scheduler.go(std::move(function));
}

/**
 * @brief 把一个 fd 的读写就绪等待提交给 IO 多路复用器，并 park 当前 Fiber 直到就绪/超时/取消。
 *
 * @param fd [in] 目标文件描述符——单位：fd 编号；必须已打开；<0 仅在 expected_descriptor 非空时允许（继承式等待）。
 * @param event [in] 等待方向——kRead/kWrite 二选一；event_mask 为 0 视为非法，返回 EINVAL。
 * @param deadline [in] 绝对截止时刻——TimePoint::max() 表示「无超时」，归一化为 nullopt；已过期时改走零拷贝探测，不注册。
 * @param context [in] 可选取消上下文——可为 nullptr；非空时其 Done() 会被挂回调，触发即以 kCancelled/kTimeout 完成节点。
 * @param expected_descriptor [in] 描述符代际令牌——所有权移交给本函数（失败时同样被消费）；可为 nullptr，此时复用 FdSlot 缓存或自行 Capture。
 *
 * @return
 * - WaitResult{kReady}：fd 已就绪——调用方**必须**立刻做真实 syscall，并接受它仍可能返回 EAGAIN；
 * - WaitResult{kTimeout}：超时——调用方**不要**重试同一 deadline，按 POSIX SO_*TIMEO 语义返回 EAGAIN/ETIMEDOUT；
 * - WaitResult{kCancelled|kClosed}：取消或对端关闭——调用方**必须**放弃本次 IO，且不要在同一 fd 代际上再次注册；
 * - WaitResult{kError}：参数/注册/内存错误——调用方**不要** park 重试，直接按 system_error 上抛。
 *
 * ## 定位
 * 这是 network 层唯一的「就绪等待提交点」，socket/stream/hook 的所有 park 都汇聚到这里。
 * 写错会让等待节点滞留在 epoll（永久挂起）或丢唤醒（G 睡死），二者都表现为整条连接卡住而不是报错。
 *
 * ## 步骤
 * step1. 校验调用线程是本 IOManager 的 managed G，并归一化 deadline 与事件掩码——非 managed 线程返回 EPERM，绝不偷偷阻塞线程；
 * step2. 早退路径：已取消上下文、已过期 deadline 分别返回取消或零超时探测结果，避免为注定失败的等待分配定时器节点；
 * step3. register_wait 注册节点（内部完成代际校验、节点复用与 epoll arm），失败以错误码返回而不抛异常；
 * step4. 注册即已满足（pending readiness 抢跑）时不 park，直接回收节点返回结果；
 * step5. 挂取消回调后反复 park_io，直到 outcome 被写成或检测到调度器停止/任务身份变化；
 * step6. 摘除取消回调、解码 outcome、回收节点，返回最终结果。
 *
 * ## 并发/失败语义
 * - 调用约束：必须在该 IOManager 的 managed Fiber 上调用；park 期间执行流会切走，进入前不得持任何用户锁。
 * - 原子性：结果通过 node->outcome 的 acquire/release 一次性发布，同一节点只会被 complete 认领一次。
 * - 失败语义：不抛异常（内部 catch 全部转错误码）；失败后节点已回收，fd 上不留注册残留。
 * - 不变量：返回 kReady 时该 fd 在返回瞬间是就绪的（可能被其它线程抢先消费）；返回后本函数不再持有节点所有权。
 */
WaitResult IOManager::wait(SocketHandle fd, IOEvent event,
                           std::optional<TimePoint> deadline,
                           ContextPtr context,
                           DescriptorTokenPtr expected_descriptor) {
    GO2CPP_DEBUG_EVENT(
        kIoWait, 0,
        IsValidSocket(fd) ? static_cast<std::uint64_t>(fd) : 0);
    // step1: 校验 managed G 身份，并把 deadline/事件掩码归一化；非 managed 线程直接 EPERM，绝不阻塞调用线程。
    GO2CPP_DEBUG_PARK_HINT(kIo);
    if (Scheduler::current_scheduler() != &m_scheduler ||
        !Scheduler::current_task()) {
        return {WaitStatus::kError, EPERM};
    }
    // TimePoint::max() 表示「无超时」。归一化成 nullopt，避免为一个永不
    // 到期的等待分配定时器节点：每条空闲连接一个定时器节点会让
    // poll_timeout_ms() 始终返回极小值，并让 epoll_wait 变成忙轮询。
    if (deadline.has_value() && *deadline == TimePoint::max()) {
        deadline.reset();
    }
    if (event_mask(event) == 0) {
        return {WaitStatus::kError, EINVAL};
    }
    // step2: 早退——已取消上下文与已过期 deadline 不注册节点，避免为注定失败的等待分配定时器。
    if (context && context->IsDone()) {
        const bool timed_out = Is(context->Err(), DeadlineExceededError());
        return {timed_out ? WaitStatus::kTimeout : WaitStatus::kCancelled,
                timed_out ? ETIMEDOUT : ECANCELED};
    }
    if (deadline.has_value() && *deadline <= Clock::now()) {
        return probe_immediate(fd, event, expected_descriptor);
    }

    // step3: 注册等待节点；register_wait 内部完成代际校验与 epoll arm，失败以错误码而非异常返回。
    int registration_error = 0;
    State::NodePtr node;
    try {
        node = m_state->register_wait(fd, event, deadline,
                                     &registration_error,
                                     std::move(expected_descriptor));
    } catch (...) {
        return {WaitStatus::kError, ENOMEM};
    }
    if (!node) {
        return {registration_error == ESHUTDOWN ? WaitStatus::kClosed
                                                : WaitStatus::kError,
                registration_error == 0 ? EIO : registration_error};
    }
    // step4: 注册即已满足（pending readiness 抢跑）时不 park，直接回收节点返回。
    if (node->outcome.load(std::memory_order_acquire) != 0) {
        const auto result = decode_outcome(node->outcome.load(std::memory_order_acquire));
        m_state->recycle_node(std::move(node));
        return result;
    }

    // step5: 挂取消回调后反复 park_io；只有 outcome 被写成或调度器停止/任务身份变化才脱离循环。
    DoneSignal::CallbackId callback_id = 0;
    if (context) {
        const std::weak_ptr<State> weak_state(m_state);
        const std::weak_ptr<State::WaitNode> weak_node(node);
        const std::weak_ptr<Context> weak_context(context);
        node->callbacks_registered.store(true, std::memory_order_release);
        try {
            callback_id = context->Done().AddCallback(
            [weak_state, weak_node, weak_context] {
                const auto state = weak_state.lock();
                const auto current_node = weak_node.lock();
                if (!state || !current_node) {
                    return;
                }
                if (!current_node->begin_callback()) {
                    return;
                }
                struct CallbackGuard final {
                    State::WaitNode* node;
                    ~CallbackGuard() { node->end_callback(); }
                } callback_guard{current_node.get()};
                const auto current_context = weak_context.lock();
                const bool timed_out =
                    current_context &&
                    Is(current_context->Err(), DeadlineExceededError());
                (void)state->complete(
                    current_node,
                    timed_out ? WaitStatus::kTimeout
                              : WaitStatus::kCancelled,
                    timed_out ? ETIMEDOUT : ECANCELED);
            });
        } catch (...) {
            (void)m_state->complete(node, WaitStatus::kError, ENOMEM);
            m_state->recycle_node(std::move(node));
            return {WaitStatus::kError, ENOMEM};
        }
    }

    if (deadline.has_value() && *deadline <= Clock::now()) {
        (void)m_state->complete(node, WaitStatus::kTimeout, ETIMEDOUT);
    }

#if GO2CPP_DEBUG_RESOURCES
    // 进入阻塞前记录等待事件：waiters=该 fd/方向当前的排队深度。
    // 只有真的会 park 的路径才写，因此回放端能看到「请求数 > 等待数」，
    // 差值就是被立即满足的请求。
    if (node->outcome.load(std::memory_order_acquire) == 0) {
        GO2CPP_DEBUG_RESOURCE_EVENT_V5(
            kIoWait, m_state->debug_resource, GO2CPP_DEBUG_BOUND_TASK(), 0,
            static_cast<std::uint64_t>(fd),
            ::go2cpp::debug::ResourceResult::kBlocked,
            m_state->waiter_depth(fd, event), true, 0,
            static_cast<std::int32_t>(fd), 0, 0);
    }
#endif

    // 即使完成事件抢在 park 前到达，也要消耗 pending 交接令牌。无关 permit
    // 和外部唤醒都是伪唤醒，不表示取消。
    for (;;) {
        const bool parked = m_scheduler.park_io(node->task);
        if (node->outcome.load(std::memory_order_acquire) != 0) {
            break;
        }
        // park 失败通常表示消耗了 pending 唤醒但没有挂起。如果 Scheduler 已
        // 停止，或当前 G 身份意外变化，不要让仍 armed 且无法恢复的 IO 节点
        // 无限自旋。
        if (node->task->cancellation_requested() ||
            Scheduler::current_scheduler() != &m_scheduler ||
            Scheduler::current_task().get() != node->task.get() ||
            (!parked && !m_scheduler.is_running())) {
            (void)m_state->complete(node, WaitStatus::kCancelled,
                                    ECANCELED);
            break;
        }
    }

    // step6: 摘除取消回调、解码 outcome、回收节点，返回最终结果。
    if (context && callback_id != 0) {
        context->Done().RemoveCallback(callback_id);
    }
    const auto result = decode_outcome(node->outcome.load(std::memory_order_acquire));
    m_state->recycle_node(std::move(node));
#if GO2CPP_DEBUG_RESOURCES
    // v5：一次 IO 等待请求的最终结果。IOManager 只等就绪、不搬运数据，
    // 因此 bytes 恒为 0（真实字节数由上层 socket/stream 层决定，不在本层）。
    if (event == IOEvent::kRead) {
        GO2CPP_DEBUG_RESOURCE_EVENT_V5(
            kIoRead, m_state->debug_resource, GO2CPP_DEBUG_BOUND_TASK(), 0, 0,
            ToResourceResult(result.status), 0, true, 0,
            static_cast<std::int32_t>(fd), 0, 0);
    } else {
        GO2CPP_DEBUG_RESOURCE_EVENT_V5(
            kIoWrite, m_state->debug_resource, GO2CPP_DEBUG_BOUND_TASK(), 0, 0,
            ToResourceResult(result.status), 0, true, 0,
            static_cast<std::int32_t>(fd), 0, 0);
    }
#endif
    return result;
}

WaitResult IOManager::wait_for(SocketHandle fd, IOEvent event, Duration timeout,
                               ContextPtr context) {
    const auto now = Clock::now();
    const auto remaining = TimePoint::max() - now;
    const auto deadline = timeout <= Duration::zero()
                              ? now
                              : (timeout >= remaining ? TimePoint::max()
                                                      : now + timeout);
    return wait(fd, event, deadline, std::move(context));
}

/**
 * @brief 一次性等待多个 fd/方向的集合，任一成员就绪即返回其下标集合。
 *
 * @param requests [in] 请求集合——每个元素含 fd/event/可选代际令牌；同一 fd+方向不得重复（重复返回 EINVAL）。
 * @param deadline [in] 集合级绝对截止时刻——nullopt 表示无超时；已过期时退化为零超时 poll 探测。
 * @param context [in] 可选取消上下文——可为 nullptr；触发时整个集合按 kCancelled/kTimeout 失败。
 *
 * @return
 * - WaitManyResult{kReady, ready_indices}：至少一个成员就绪——调用方**必须**对每个下标做真实 syscall，且仍可能 EAGAIN；
 * - WaitManyResult{kTimeout}：集合超时——调用方**不要**复用本次节点，按 ETIMEDOUT 处理；
 * - WaitManyResult{kError|kClosed|kCancelled}：校验/注册/取消失败——调用方**不要** park 重试，按 system_error 上抛。
 *
 * ## 定位
 * 多 fd 等待（poll/select 语义）的唯一实现点，hook 的 poll/ppoll/select 都落到这里。
 * 写错会出现「部分成员已注册、部分未注册」的半提交，导致调用方拿到错误的下标集合而漏读数据。
 *
 * ## 步骤
 * step1. 空集合、非 managed 线程、已取消上下文三类早退，直接失败返回；
 * step2. 先整体校验重复项与非法掩码/无效 fd，避免前面的可读 fd 先触发而把后面的非法项静默跳过；
 * step3. deadline 已过期时构造 pollfd 数组做零超时探测，把就绪下标直接返回；
 * step4. 逐个 register_wait 注册节点，任一失败或返回终态错误就 cleanup 取消已注册成员；
 * step5. 挂取消回调后 park，直到至少一个成员完成或整体失败；
 * step6. 汇总就绪下标、回收所有节点并返回。
 *
 * ## 并发/失败语义
 * - 调用约束：必须在 managed Fiber 上调用；普通线程请直接用原生 poll/select，本函数不会阻塞调用方线程。
 * - 原子性：集合不是原子的——任一成员失败会取消其余成员，调用方只能看到全成功或全失败。
 * - 失败语义：不抛异常；失败时 cleanup 保证已注册节点全部取消并回收，不留悬挂注册。
 * - 不变量：返回 kReady 时 ready_indices 中每个下标都对应一个已就绪成员；返回失败时 ready_indices 为空。
 */
WaitManyResult IOManager::wait_many(
    const std::vector<WaitRequest>& requests,
    std::optional<TimePoint> deadline,
    ContextPtr context) {
    WaitManyResult result;
    const auto fail = [&result](WaitStatus status, int error) {
        result.status = status;
        result.system_error = error;
        result.ready_indices.clear();
    };

    // step1: 空集合直接 EINVAL，避免上层拿到空 ready 集合却以为等待成功。
    if (requests.empty()) {
        fail(WaitStatus::kError, EINVAL);
        return result;
    }
    if (Scheduler::current_scheduler() != &m_scheduler ||
        !Scheduler::current_task()) {
        // IOManager 的多 fd 等待必须让出 managed Fiber。普通线程请使用
        // 原生 poll/select；这里不偷偷阻塞调用方线程。
        fail(WaitStatus::kError, EPERM);
        return result;
    }
    if (context && context->IsDone()) {
        const bool timed_out = Is(context->Err(), DeadlineExceededError());
        fail(timed_out ? WaitStatus::kTimeout : WaitStatus::kCancelled,
             timed_out ? ETIMEDOUT : ECANCELED);
        return result;
    }
    // 一个 WaitMany 集合中同一 fd/方向只能出现一次；否则一次 readiness
    // 可能同时消费多个请求，无法给外部 waiter 提供可验证的 FIFO。
    // step2: 先整体校验重复项，保证一次 readiness 不会被两个请求重复消费，维持 FIFO 可验证性。
    for (std::size_t i = 0; i < requests.size(); ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            if (requests[i].fd == requests[j].fd &&
                requests[i].event == requests[j].event) {
                fail(WaitStatus::kError, EINVAL);
                return result;
            }
        }
    }

    // 先验证完整请求集合，再发布任何 epoll 节点。否则前面的可读 FD
    // 可能先触发并让 WaitMany 返回，后面的无效 FD 就会被静默跳过。
    for (const auto& request : requests) {
        if (event_mask(request.event) == 0) {
            fail(WaitStatus::kError, EINVAL);
            return result;
        }
        if ((request.expected_descriptor &&
             (!request.expected_descriptor->valid() ||
               request.expected_descriptor->fd() != request.fd)) ||
            (!request.expected_descriptor && !descriptor_is_open(request.fd))) {
            fail(WaitStatus::kError, EBADF);
            return result;
        }
    }

    // step3: deadline 已过期时用零超时 poll 探测，把就绪下标直接返回，不注册任何节点。
    if (deadline.has_value() && *deadline <= Clock::now()) {
        std::vector<pollfd> probes;
        try {
            probes.reserve(requests.size());
            for (const auto& request : requests) {
                pollfd descriptor{};
                descriptor.fd = request.fd;
                descriptor.events = request.event == IOEvent::kRead
                                        ? static_cast<short>(POLLIN | POLLPRI)
                                        : POLLOUT;
                probes.push_back(descriptor);
            }
        } catch (...) {
            fail(WaitStatus::kError, ENOMEM);
            return result;
        }
        const int poll_result = ::PollSocketsOnce(probes.data(), probes.size());
        if (poll_result < 0) {
            fail(WaitStatus::kError, errno == 0 ? EIO : errno);
            return result;
        }
        const short ready_mask = static_cast<short>(POLLIN | POLLOUT | POLLPRI |
                                                     POLLERR | POLLHUP
#ifdef POLLRDHUP
                                                     | POLLRDHUP
#endif
        );
        for (std::size_t index = 0; index < probes.size(); ++index) {
            const short revents = probes[index].revents;
            if ((revents & POLLNVAL) != 0) {
                fail(WaitStatus::kError, EBADF);
                return result;
            }
            if ((revents & ready_mask) != 0) {
                result.ready_indices.push_back(index);
            }
        }
        if (!result.ready_indices.empty()) {
            result.status = WaitStatus::kReady;
            result.system_error = 0;
        } else {
            fail(WaitStatus::kTimeout, ETIMEDOUT);
        }
        return result;
    }

    std::vector<State::NodePtr> nodes;
    try {
        nodes.reserve(requests.size());
    } catch (...) {
        fail(WaitStatus::kError, ENOMEM);
        return result;
    }

    // step4: 注册失败时的统一清理：未完成的节点先 complete 取消再 disarm，避免半提交。
    const auto cleanup = [&nodes, this] {
        for (const auto& node : nodes) {
            if (!node) {
                continue;
            }
            if (node->outcome.load(std::memory_order_acquire) == 0) {
                (void)m_state->complete(node, WaitStatus::kCancelled,
                                        ECANCELED);
            }
            node->disarm();
        }
    };

    for (const auto& request : requests) {
        if (event_mask(request.event) == 0) {
            cleanup();
            fail(WaitStatus::kError, EINVAL);
            return result;
        }
        int registration_error = 0;
        State::NodePtr node;
        try {
            // step5: 逐成员注册；任一失败或返回终态错误即取消已注册成员，调用方只会看到全成功或全失败。
            node = m_state->register_wait(
                request.fd, request.event, deadline, &registration_error,
                request.expected_descriptor);
        } catch (...) {
            cleanup();
            fail(WaitStatus::kError, ENOMEM);
            return result;
        }
        if (!node) {
            cleanup();
            fail(registration_error == ESHUTDOWN ? WaitStatus::kClosed
                                                 : WaitStatus::kError,
                 registration_error == 0 ? EIO : registration_error);
            return result;
        }
        nodes.push_back(std::move(node));
        const auto& registered = nodes.back();
        if (registered->outcome.load(std::memory_order_acquire) != 0) {
            // 注册期间可能同步消耗 pending readiness。它仍是集合中的成功成员，
            // 不能因此丢弃 ready_indices；只有错误或关闭结果才终止完整请求集合。
            const WaitResult terminal = decode_outcome(
                registered->outcome.load(std::memory_order_acquire));
            if (terminal.status != WaitStatus::kReady) {
                cleanup();
                fail(terminal.status, terminal.system_error);
                return result;
            }
        }
    }

    const auto task = nodes.front()->task;
    DoneSignal::CallbackId callback_id = 0;
    if (context) {
        const std::weak_ptr<State> weak_state(m_state);
        const std::weak_ptr<Context> weak_context(context);
        for (const auto& node : nodes) {
            if (node) {
                node->callbacks_registered.store(true,
                                                   std::memory_order_release);
            }
        }
        // 在该回调中持有节点，防止迟到的取消回调观察到已经销毁的节点。下面
        // 的 RemoveCallback 会先移除回调，再释放这个所有者。
        std::shared_ptr<std::vector<State::NodePtr>> callback_nodes;
        try {
            callback_nodes =
                std::make_shared<std::vector<State::NodePtr>>(nodes);
            callback_id = context->Done().AddCallback(
                [weak_state, weak_context, callback_nodes] {
                    const auto state = weak_state.lock();
                    if (!state) {
                        return;
                    }
                    const auto current_context = weak_context.lock();
                    const bool timed_out =
                        current_context &&
                        Is(current_context->Err(), DeadlineExceededError());
                    for (const auto& node : *callback_nodes) {
                        if (!node || !node->begin_callback()) {
                            continue;
                        }
                        struct CallbackGuard final {
                            State::WaitNode* node;
                            ~CallbackGuard() { node->end_callback(); }
                        } callback_guard{node.get()};
                        (void)state->complete(
                            node,
                            timed_out ? WaitStatus::kTimeout
                                      : WaitStatus::kCancelled,
                            timed_out ? ETIMEDOUT : ECANCELED);
                    }
                });
        } catch (...) {
            cleanup();
            fail(WaitStatus::kError, ENOMEM);
            return result;
        }
    }

    const auto has_terminal = [&nodes] {
        for (const auto& node : nodes) {
            if (node && node->outcome.load(std::memory_order_acquire) != 0) {
                return true;
            }
        }
        return false;
    };

    // 注册与 park 之间截止时间可能到期。挂起前先完成请求集合，避免零长度
    // 竞争让 Fiber 永久睡眠。
    if (deadline.has_value() && *deadline <= Clock::now()) {
        for (const auto& node : nodes) {
            (void)m_state->complete(node, WaitStatus::kTimeout, ETIMEDOUT);
        }
    }

    // 所有请求发布完成后先做一次零超时探测。数据可能在第一个节点
    // 注册后、第二个节点注册前就已经到达；如果直接 park，poller 可能
    // 只先唤醒一个 Fiber，导致另一个已就绪节点依赖后续 eventfd 时序。
    // 这里使用原生 syscall，避免进入 poll Hook 递归等待。
    try {
        std::vector<pollfd> probes;
        std::vector<std::size_t> probe_indices;
        probes.reserve(nodes.size());
        probe_indices.reserve(nodes.size());
        for (std::size_t index = 0; index < nodes.size(); ++index) {
            const auto& node = nodes[index];
            if (!node || node->outcome.load(std::memory_order_acquire) != 0) {
                continue;
            }
            pollfd descriptor{};
            descriptor.fd = node->fd;
            descriptor.events = node->event == IOEvent::kRead
                                    ? static_cast<short>(POLLIN | POLLPRI)
                                    : POLLOUT;
            probes.push_back(descriptor);
            probe_indices.push_back(index);
        }
        if (!probes.empty()) {
            const int poll_result = ::PollSocketsOnce(probes.data(), probes.size());
            if (poll_result > 0) {
                for (std::size_t probe_index = 0;
                     probe_index < probes.size(); ++probe_index) {
                    const short revents = probes[probe_index].revents;
                    if (revents == 0) {
                        continue;
                    }
                    const auto& node = nodes[probe_indices[probe_index]];
                    if (!node) {
                        continue;
                    }
                    if ((revents & POLLNVAL) != 0) {
                        (void)m_state->complete_if_head(
                            node, WaitStatus::kClosed, EBADF);
                    } else if ((revents & (POLLIN | POLLOUT | POLLPRI |
                                           POLLERR | POLLHUP
#ifdef POLLRDHUP
                                           | POLLRDHUP
#endif
                                           )) != 0) {
                        (void)m_state->complete_if_head(
                            node, WaitStatus::kReady, 0);
                    }
                }
            }
        }
    } catch (...) {
        // 预探测只是减少已就绪请求的唤醒延迟，内存不足时保留
        // epoll 主路径，不改变等待结果。
    }

    while (!has_terminal()) {
        const bool parked = m_scheduler.park_io(task);
        if (has_terminal()) {
            break;
        }
        if (task->cancellation_requested() ||
            Scheduler::current_scheduler() != &m_scheduler ||
            Scheduler::current_task().get() != task.get() ||
            (!parked && !m_scheduler.is_running())) {
            for (const auto& node : nodes) {
                (void)m_state->complete(node, WaitStatus::kCancelled,
                                         ECANCELED);
            }
            break;
        }
    }

    if (context && callback_id != 0) {
        try {
            context->Done().RemoveCallback(callback_id);
        } catch (...) {
    // 当前实现的 RemoveCallback 不抛出异常；如果可替换的 Context 后端抛出，
    // 仍保留已经得到的唤醒结果。
        }
    }

    // epoll 的唤醒回调可能在同一个 Fiber 恢复前后分批到达。对仍未
    // claim 的节点做一次零超时 poll，把同一时刻已经就绪的 FD 一并收集，
    // 避免第一个回调先恢复 Fiber 后 cleanup 取消第二个已就绪节点。
    try {
        std::vector<pollfd> probes;
        std::vector<std::size_t> probe_indices;
        probes.reserve(nodes.size());
        probe_indices.reserve(nodes.size());
        for (std::size_t index = 0; index < nodes.size(); ++index) {
            const auto& node = nodes[index];
            if (!node || node->outcome.load(std::memory_order_acquire) != 0) {
                continue;
            }
            pollfd descriptor{};
            descriptor.fd = node->fd;
            descriptor.events = node->event == IOEvent::kRead
                                    ? static_cast<short>(POLLIN | POLLPRI)
                                    : POLLOUT;
            probes.push_back(descriptor);
            probe_indices.push_back(index);
        }
        if (!probes.empty()) {
            // 这里只做零超时的内部补探测，不能经过本项目导出的 poll Hook，
            // 否则 Hook-on 构建会再次进入阻塞封装并可能递归 park 当前 Fiber。
            const int poll_result = ::PollSocketsOnce(probes.data(), probes.size());
            if (poll_result > 0) {
                for (std::size_t probe_index = 0;
                     probe_index < probes.size(); ++probe_index) {
                    const short revents = probes[probe_index].revents;
                    if (revents == 0) {
                        continue;
                    }
                    const auto node_index = probe_indices[probe_index];
                    const auto& node = nodes[node_index];
                    if (!node) {
                        continue;
                    }
                    if ((revents & POLLNVAL) != 0) {
                        (void)m_state->complete_if_head(
                            node, WaitStatus::kClosed, EBADF);
                    } else if ((revents & (POLLIN | POLLOUT | POLLPRI |
                                          POLLERR | POLLHUP
#ifdef POLLRDHUP
                                          | POLLRDHUP
#endif
                                          )) != 0) {
                        (void)m_state->complete_if_head(node,
                                                          WaitStatus::kReady,
                                                          0);
                    }
                }
            }
        }
    } catch (...) {
        // 结果收集是增强路径；epoll 的已 claim 结果仍然有效，分配失败
        // 时保留原有单节点语义。
    }

    // 多个 epoll/timer 回调竞争时，就绪优先于超时或取消。这与 poll/select
    // 的规则一致：已经观察到的就绪事件可以执行。
    WaitStatus terminal_status = WaitStatus::kCancelled;
    int terminal_error = ECANCELED;
    bool have_terminal = false;
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const auto& node = nodes[index];
        if (!node) {
            continue;
        }
        const WaitResult current = decode_outcome(
            node->outcome.load(std::memory_order_acquire));
        if (current.status == WaitStatus::kReady) {
            try {
                result.ready_indices.push_back(index);
            } catch (...) {
                result.ready_indices.clear();
                fail(WaitStatus::kError, ENOMEM);
                cleanup();
                return result;
            }
            continue;
        }
        // 只记录第一个终态；就绪（kReady）已在上面 continue 掉，
        // 因此这里遇到的都是终态，不需要再区分 kError 的优先级。
        if (!have_terminal) {
            terminal_status = current.status;
            terminal_error = current.system_error;
            have_terminal = true;
        }
    }
    if (!result.ready_indices.empty()) {
        result.status = WaitStatus::kReady;
        result.system_error = 0;
    } else if (have_terminal) {
        fail(terminal_status, terminal_error);
    } else {
        fail(WaitStatus::kCancelled, ECANCELED);
    }
    cleanup();
    return result;
}

WaitAnyResult IOManager::wait_any(const std::vector<WaitRequest>& requests,
                                   std::optional<TimePoint> deadline,
                                   ContextPtr context) {
    WaitAnyResult result;
    const WaitManyResult many =
        wait_many(requests, deadline, std::move(context));
    result.status = many.status;
    result.system_error = many.system_error;
    if (many.ready_indices.empty()) {
        return result;
    }
    result.index = many.ready_indices.front();
    if (result.index < requests.size()) {
        result.fd = requests[result.index].fd;
        result.event = requests[result.index].event;
    }
    return result;
}

WaitAnyResult IOManager::wait_any_for(
    const std::vector<WaitRequest>& requests, Duration timeout,
    ContextPtr context) {
    const auto now = Clock::now();
    const auto remaining = TimePoint::max() - now;
    const auto deadline = timeout <= Duration::zero()
                              ? now
                              : (timeout >= remaining ? TimePoint::max()
                                                      : now + timeout);
    return wait_any(requests, deadline, std::move(context));
}

WaitManyResult IOManager::wait_many_for(
    const std::vector<WaitRequest>& requests, Duration timeout,
    ContextPtr context) {
    const auto now = Clock::now();
    const auto remaining = TimePoint::max() - now;
    const auto deadline = timeout <= Duration::zero()
                              ? now
                              : (timeout >= remaining ? TimePoint::max()
                                                      : now + timeout);
    return wait_many(requests, deadline, std::move(context));
}

bool IOManager::cancel(SocketHandle fd, IOEvent event) {
    return event_mask(event) != 0 && m_state && m_state->cancel(fd, event);
}

bool IOManager::cancel_all(SocketHandle fd) {
    return m_state && m_state->cancel_all(fd);
}

bool IOManager::notify_close(SocketHandle fd) {
    DescriptorGuard guard(fd);
    DescriptorGuard::Invalidate(fd);
    return m_state && m_state->notify_close(fd);
}

void IOManager::NotifyCloseAll(SocketHandle fd) noexcept {
    DescriptorGuard guard(fd);
    DescriptorGuard::Invalidate(fd);
    std::vector<CloseCallback> callbacks;
    try {
        std::lock_guard<std::mutex> lock(manager_registry_mutex());
        callbacks.reserve(close_registry().size());
        for (const auto& entry : close_registry()) {
            callbacks.emplace_back(entry.second);
        }
    } catch (...) {
        // 即使内存分配有压力也要保持唤醒进度。这只是最后的兜底路径；正常
        // 交付不会在持有注册表互斥量时调用用户可见回调。
        std::lock_guard<std::mutex> lock(manager_registry_mutex());
        for (const auto& entry : close_registry()) {
            try {
                entry.second(fd);
            } catch (...) {
            }
        }
        return;
    }
    for (const auto& callback : callbacks) {
        try {
            callback(fd);
        } catch (...) {
        }
    }
}

IOManagerDebugSnapshot IOManager::DebugSnapshot() const {
    IOManagerDebugSnapshot snapshot;
    if (!m_state) {
        return snapshot;
    }
    const State& state = *m_state;
    snapshot.running = state.m_running.load(std::memory_order_relaxed);
    snapshot.accepting = state.m_accepting.load(std::memory_order_relaxed);
    // m_worker_polling 只在构造期设置一次，之后只读。
    snapshot.worker_polling = state.m_worker_polling;
    for (const auto& stripe : state.m_stripes) {
        std::lock_guard<std::mutex> lock(stripe.mutex);
        for (const auto& entry : stripe.slots) {
            const auto& slot = *entry.second;
            ++snapshot.fd_slots;
            snapshot.reader_waiters += slot.readers.size();
            snapshot.writer_waiters += slot.writers.size();
            if (slot.readers.empty() && slot.writers.empty()) {
                continue;
            }
            ++snapshot.slots_with_waiters;
            if (slot.registered) {
                ++snapshot.epoll_registered;
            }
            if (slot.pending_read) {
                ++snapshot.pending_read;
            }
            if (slot.pending_write) {
                ++snapshot.pending_write;
            }
        }
    }
    snapshot.timers = state.m_timer_count.load(std::memory_order_relaxed);
    snapshot.scheduler_runnable = m_scheduler.runnable_count();
    snapshot.scheduler_workers = m_scheduler.worker_count();
    return snapshot;
}

IOManager* IOManager::current() noexcept {
    Scheduler* scheduler = Scheduler::current_scheduler();
    if (!scheduler) {
        return nullptr;
    }
    // 直接读 Scheduler 上的绑定指针：hook 的每次 IO 调用都会经过这里，
    // 原实现的全局注册表锁在高并发下是共享热点。
    return static_cast<IOManager*>(scheduler->io_manager());
}

}  // namespace go2cpp::io