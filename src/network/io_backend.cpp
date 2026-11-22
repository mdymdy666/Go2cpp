#include "go2cpp/io_backend.hpp"

#include <cerrno>
#include <mutex>
#include <unordered_map>
#include <utility>

#ifdef __linux__
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace go2cpp::io {

#ifdef _WIN32
/// 由 `io_backend_wsa_poll.cpp` 提供：Windows 默认后端的工厂。
/// @note 声明必须放在匿名命名空间之外，否则会得到内部链接符号。
IOBackendFactory WsaPollBackendFactory();
#endif

namespace {

// 线程局部「最近一次失败原因」槽：**平凡指针**（非 std::string 对象）——
// MinGW emutls 析构顺序会让非平凡 thread_local 的析构访问已释放块 →
// 0xC0000374（大任务 4 根因）。懒分配、故意不释放（进程生命周期）。
thread_local std::string* t_last_backend_create_error_slot = nullptr;

namespace {
/// @brief 可写槽（内部使用）：写入点必须拿到引用，否则对返回值赋值会丢失。
std::string& MutableBackendCreateError() noexcept {
    if (t_last_backend_create_error_slot == nullptr) {
        t_last_backend_create_error_slot = new (std::nothrow) std::string();
    }
    static std::string fallback;
    return t_last_backend_create_error_slot != nullptr ? *t_last_backend_create_error_slot
                                                       : fallback;
}
}  // namespace


constexpr std::uint64_t kWakeToken = 0;
constexpr std::uint32_t kRead = 0x01U;
constexpr std::uint32_t kWrite = 0x02U;
constexpr std::uint32_t kError = 0x04U;
constexpr std::uint32_t kHangup = 0x08U;

/// 返回后端注册表的全局互斥量；只保护注册表，不保护具体后端实例。
std::mutex& backend_mutex() {
    static std::mutex mutex;
    return mutex;
}

/// 返回命名后端工厂表；工厂复制到锁外后再执行，避免插件重入死锁。
std::unordered_map<std::string, IOBackendFactory>& backend_factories() {
    static std::unordered_map<std::string, IOBackendFactory> factories;
    return factories;
}

/// 本线程最近一次 CreateBackend 的失败原因（P2-12）。
/// 用 thread_local 而不是全局串：CreateBackend 可能被多线程并发调用，
/// 错误信息必须归属到调用线程，否则会串台；也不需要加锁。

#ifdef __linux__
/**
 * @brief Linux epoll/eventfd 默认后端。
 * @details 只处理平台句柄，不理解 Fiber 和等待节点，故可被其它 poller 替换。
 */
class EpollBackend final : public IOBackend {
public:
    /// 释放 epoll/eventfd 资源；重复析构安全。
    ~EpollBackend() override { shutdown(); }

    /// 创建 epoll 和跨线程唤醒 eventfd，并安装内部唤醒事件。
    bool initialize(int* error) noexcept override {
        if (m_epoll_fd != -1) { if (error) *error = 0; return true; }
        m_epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
        if (m_epoll_fd == -1) { if (error) *error = errno ? errno : EIO; return false; }
        m_wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (m_wake_fd == -1) { const int e = errno ? errno : EIO; close_fds(); if (error) *error = e; return false; }
        epoll_event event{}; event.events = EPOLLIN; event.data.u64 = kWakeToken;
        if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_ADD, m_wake_fd, &event) != 0) {
            const int e = errno ? errno : EIO; close_fds(); if (error) *error = e; return false;
        }
        if (error) *error = 0;
        return true;
    }

    /**
     * @brief 返回 epoll 是否支持保留 fd 注册但暂时不监听读写。
     * @details events=0 可以省掉高频等待场景中的 DEL/ADD，但 EPOLLERR/EPOLLHUP
     *          仍可能返回，因此 IOManager 仍会对关闭和代际切换做显式清理。
     */
    bool supports_zero_interest() const noexcept override { return true; }
    /**
     * @brief 返回 epoll 后端是否支持一次性布防（ONESHOT 语义）。
     * @details 本后端实际注册的是边缘触发（`EPOLLET`），不是一次性布防：
     *          FD 在事件消费后仍保持注册，下一次等待按需 `EPOLL_CTL_MOD`
     *          更新兴趣位。因此返回 false，IOManager 走「消费后不自动 disarm」
     *          的路径；边沿不丢由「单等待者 + 读到 EAGAIN」保证。
     */
    bool supports_one_shot() const noexcept override { return false; }

    /// 将统一读写兴趣转换为 epoll 事件并注册代际 token。
    int add_or_modify(SocketHandle fd, std::uint32_t interest,
                      std::uint64_t token, bool modify) noexcept override {
        if (m_epoll_fd == -1 || !IsValidSocket(fd) || token == kWakeToken) return EINVAL;
        // IOManager 每次只唤醒一个等待者，剩余等待者仍需要收到下一次就绪通知。
        // 边缘触发下不能依赖「状态仍在」重复上报：消费事件的一方必须读到
        // EAGAIN，再由 IOManager 用 EPOLL_CTL_MOD 重新 arm 下一个等待者。
        epoll_event event{};
        // interest==0 是一个有意的“停用注册”：保留 fd 在 epoll 实例中，
        // 但暂时不监听任何普通就绪事件。这样同一个 fd 的等待者频繁
        // 进出时只需 EPOLL_CTL_MOD，不必反复 DEL/ADD；下一次等待重新
        // 发布读写兴趣时仍能复用原来的内核注册。关闭或代际变化仍由
        // remove() 真正删除注册，因而不会影响 fd 生命周期和复用隔离。
        if (interest != 0) {
            event.events = EPOLLERR | EPOLLHUP | EPOLLET;
            if (interest & kRead) event.events |= EPOLLIN | EPOLLRDHUP;
            if (interest & kWrite) event.events |= EPOLLOUT;
        }
        event.data.u64 = token;
        int operation = modify ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;
        // epoll 的 `epfd`/`fd` 参数在 Linux 上就是 int：句柄由 IOManager
        // 以 SocketHandle 承载，进入内核边界时必须经 ToNative 转回 int。
        const int native_fd = ToNative(fd);
        if (::epoll_ctl(m_epoll_fd, operation, native_fd, &event) == 0) return 0;
        const int first = errno ? errno : EIO;
        if (!modify && first == EEXIST) operation = EPOLL_CTL_MOD;
        else if (modify && first == ENOENT) operation = EPOLL_CTL_ADD;
        else return first;
        if (::epoll_ctl(m_epoll_fd, operation, native_fd, &event) == 0) return 0;
        return errno ? errno : EIO;
    }

    /// 删除 fd 的 epoll 注册；fd 已关闭时按幂等删除处理。
    int remove(SocketHandle fd) noexcept override {
        if (m_epoll_fd == -1 || !IsValidSocket(fd)) return EINVAL;
        if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_DEL, ToNative(fd), nullptr) == 0) return 0;
        return errno == ENOENT || errno == EBADF ? 0 : (errno ? errno : EIO);
    }

    /// 阻塞等待 epoll 事件并转换为平台无关的事件位。
    int wait(BackendEvent* output, std::size_t capacity,
             int timeout_ms) noexcept override {
        if (m_epoll_fd == -1 || output == nullptr || capacity == 0) return -EINVAL;
        constexpr std::size_t kMaxEvents = 256;
        const int bounded = static_cast<int>(capacity > kMaxEvents ? kMaxEvents : capacity);
        epoll_event events[kMaxEvents]{};
        int count;
        do { count = ::epoll_wait(m_epoll_fd, events, bounded, timeout_ms); }
        while (count < 0 && errno == EINTR);
        if (count < 0) return -(errno ? errno : EIO);
        for (int index = 0; index < count; ++index) {
            std::uint32_t mask = 0;
            const std::uint32_t value = events[index].events;
            if (value & (EPOLLIN | EPOLLRDHUP)) mask |= kRead;
            if (value & EPOLLOUT) mask |= kWrite;
            if (value & EPOLLERR) mask |= kError;
            if (value & EPOLLHUP) mask |= kHangup;
            output[index] = BackendEvent{events[index].data.u64, mask};
        }
        return count;
    }

    /// 向 eventfd 写入唤醒计数，使 poller 重新计算超时和注册表。
    void wake() noexcept override {
        if (m_wake_fd == -1) return;
        const std::uint64_t value = 1;
        (void)::syscall(SYS_write, m_wake_fd, &value, sizeof(value));
    }
    /// 由 poller 线程排空 eventfd，合并多个待处理唤醒。
    void drain_wake() noexcept override {
        if (m_wake_fd == -1) return;
        std::uint64_t value = 0;
        while (::syscall(SYS_read, m_wake_fd, &value, sizeof(value)) ==
               static_cast<long>(sizeof(value))) {}
    }
    /// 关闭 eventfd 和 epoll；调用后其它操作只返回错误，不再创建资源。
    void shutdown() noexcept override { close_fds(); }

private:
    /// 以原始系统调用关闭描述符，避免被用户 hook 再次拦截。
    void close_fds() noexcept {
        if (m_wake_fd != -1) { (void)::syscall(SYS_close, m_wake_fd); m_wake_fd = -1; }
        if (m_epoll_fd != -1) { (void)::syscall(SYS_close, m_epoll_fd); m_epoll_fd = -1; }
    }
    int m_epoll_fd{-1};
    int m_wake_fd{-1};
};
#endif

/// 延迟注册平台默认后端，保证静态初始化顺序可控。
void ensure_builtin_backend() {
    static const bool registered = [] {
#ifdef __linux__
        std::lock_guard<std::mutex> lock(backend_mutex());
        backend_factories().emplace("epoll", [] { return std::make_shared<EpollBackend>(); });
#elif defined(_WIN32)
        // Windows 的默认后端是 `wsa_poll`（见 io_backend_wsa_poll.cpp）。
        // 此前这个注册点只有 Linux 分支，导致 DefaultBackendName() 返回
        // "wsa_poll" 而注册表里没有它：CreateBackend() 静默返回 nullptr，
        // demo 场景 6/7 因此失败。
        // 这里直接登记工厂，不能走 RegisterBackend：后者内部会再次调用
        // ensure_builtin_backend()，static 局部初始化守卫会造成自锁。
        std::lock_guard<std::mutex> lock(backend_mutex());
        backend_factories().emplace("wsa_poll", WsaPollBackendFactory());
#endif
        return true;
    }();
    (void)registered;
}
}  // namespace

/// 函数功能：发布一个命名 IO 后端工厂。
/// 执行流程：校验名称和工厂，初始化内置后端，再在注册表锁内完成唯一性检查。
/// @param[in] name 后端名称；空名称不允许注册。
/// @param[in] factory 创建后端实例的工厂；不得返回长期依赖注册表锁的对象。
/// @return 首次注册成功返回 true；名称冲突或参数无效返回 false。
/// @note 工厂本身不会在注册表锁内执行。
bool RegisterBackend(std::string name, IOBackendFactory factory) {
    if (name.empty() || !factory) return false;
    ensure_builtin_backend();
    std::lock_guard<std::mutex> lock(backend_mutex());
    return backend_factories().emplace(std::move(name), std::move(factory)).second;
}

/// 函数功能：移除一个命名 IO 后端工厂。
/// @param[in] name 要移除的后端名称。
/// @return 找到并移除返回 true；名称为空或不存在返回 false。
/// @note 已经创建的后端实例不受注销影响，只阻止后续创建。
bool UnregisterBackend(const std::string& name) noexcept {
    if (name.empty()) return false;
    ensure_builtin_backend();
    // 平台默认后端是 IOManager 的启动依赖，不能被运行期插件注销；否则
    // 后续默认构造会静默得到空实例，令整个 IOManager 无法启动。
    if (name == DefaultBackendName()) return false;
    std::lock_guard<std::mutex> lock(backend_mutex());
    return backend_factories().erase(name) != 0;
}

/// 函数功能：按照名称创建独立的 IO 后端实例。
/// @param[in] name 后端名称；为空时使用当前平台默认名称。
/// @return 创建成功返回实例；名称不存在、工厂抛异常或返回空时返回空指针。
/// @note 工厂复制后在注册表锁外执行，允许工厂重入注册其它后端。
IOBackendPtr CreateBackend(const std::string& name) {
    ensure_builtin_backend();
    const std::string requested = name.empty() ? DefaultBackendName() : name;
    if (requested.empty()) {
        // P2-12：非 Linux/Windows 平台没有内置后端。旧实现直接返回空指针，
        // IOManager 只能写 ENODEV，现场无法区分「平台不支持」与「名字打错」。
        MutableBackendCreateError() =
            "当前平台没有内置 IO 后端（仅 Linux/epoll 与 Windows/wsa_poll 已实现）；"
            "请用 RegisterBackend() 注册该平台的后端";
        return {};
    }
    IOBackendFactory factory;
    {
        std::lock_guard<std::mutex> lock(backend_mutex());
        const auto found = backend_factories().find(requested);
        if (found == backend_factories().end()) {
            MutableBackendCreateError() = "未注册的 IO 后端名称: '" + requested + "'";
            return {};
        }
        factory = found->second;
    }
    try {
        IOBackendPtr backend = factory ? factory() : IOBackendPtr{};
        if (!backend) {
            MutableBackendCreateError() = "IO 后端工厂返回空实例: '" + requested + "'";
            return {};
        }
        MutableBackendCreateError().clear();
        return backend;
    } catch (...) {
        MutableBackendCreateError() = "IO 后端工厂抛异常: '" + requested + "'";
        return {};
    }
}

const std::string& LastBackendCreateError() { return MutableBackendCreateError(); }

/// 函数功能：返回当前平台的默认 IO 后端名称。
/// @return Linux 返回 epoll；Windows 返回 wsa_poll；**没有内置平台实现时
///         返回空字符串**（当前只有这两个平台有内置后端，见 CreateBackend()
///         的空名称分支：返回空时给出「平台没有内置 IO 后端」的明确诊断）。
std::string DefaultBackendName() {
#ifdef __linux__
    return "epoll";
#elif defined(_WIN32)
    // Windows：短期用 WSAPoll（语义最接近 poll）；长期替换为 IOCP completion 后端。
    // 见 docs/reports/cross-platform-syscall-audit.md TOP2 / go-cross-platform-study.md §2 Q2
    return "wsa_poll";
#else
    return {};
#endif
}
}  // namespace go2cpp::io
