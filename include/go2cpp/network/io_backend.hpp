#pragma once

#include "go2cpp/platform/net_types.hpp"  // SocketHandle / ToNative / IsValidSocket
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace go2cpp::io {
/** @brief 后端统一事件位；token=0 保留给内部唤醒事件。 */
enum class BackendEventFlag : std::uint32_t {
    kReadable = 0x01U,
    kWritable = 0x02U,
    kError = 0x04U,
    kHangup = 0x08U,
};

/** @brief Poller 返回的统一就绪事件；token 由 IOManager 生成并原样回传。 */
struct BackendEvent final { std::uint64_t token{0}; std::uint32_t events{0}; };

/**
 * @brief IOManager 与操作系统多路复用器之间的替换协议。
 * @details 不拥有 Fiber、Task 或 fd 生命周期，只提供 readiness 注册、等待、
 * 唤醒和关闭。实现可替换为 epoll、kqueue、IOCP 或 io_uring，但必须保持
 * token、wait 返回值和 shutdown 后不再唤醒的协议。
 */
class IOBackend {
public:
    virtual ~IOBackend() = default;
    // 一个后端实例只能绑定一个 IOManager，不得跨管理器共享。
    // 后端内部拥有 poller 句柄和 token 状态，应为每个管理器创建独立实例。
    /** @brief 初始化平台资源；error 可选输出 errno 风格错误码。
     * @param error [out] 可为 nullptr；失败时写入 errno 风格错误码，成功时不修改。
     * @return true 表示平台资源初始化成功；false 时调用方不应继续使用该后端。
     */
    virtual bool initialize(int* error = nullptr) noexcept = 0;
    /**
     * @brief 返回后端是否支持 interest=0 的停用注册。
     * @details 支持时 IOManager 可以保留 fd/token 注册，仅通过空 interest
     *          暂停普通就绪事件；不支持时继续使用 remove/add 的兼容路径。
     * @return 支持返回 true；默认后端协议返回 false。
     *
     * ## 契约（MUST；IOManager 按本契约分支并在 Debug 构建断言）
     * 1. **纯查询**：`noexcept`、任意线程、不改变后端状态；同一实例恒返回
     *    同一值（IOManager 会在热路径反复查询）。
     * 2. 返回 `true` 是**承诺**：`add_or_modify(fd, interest=0, token, modify)`
     *    必须被接受（返回 0），不得把 `interest=0` 解释为删除，也不得在
     *    无兴趣期间反复产生普通就绪事件。IOManager 据此在等待队列清空后
     *    **保留**内核注册，只把用户态 interest 归零（epoll 边沿触发依赖
     *    这一点；违反会让 poller 100% 忙循环，见 A4 P1-1/P1-2）。
     * 3. 返回 `false` 表示不支持零兴趣（`WSAPoll` 对 events=0 会立即返回
     *    同一事件）：IOManager 在兴趣归零时调用 `remove()` 删除注册，需要
     *    时再重新 `add_or_modify`。
     * 4. IOManager 的断言：走到删除路径时 `supports_zero_interest()` 必须为
     *    false（Debug 构建 `assert`）；声称支持却让 IOManager 删除注册的
     *    后端违反本契约。Release 构建以能力位为准（真 -> 保留，假 -> 删除）。
     */
    virtual bool supports_zero_interest() const noexcept { return false; }
    /**
     * @brief 返回后端是否采用一次性就绪通知。
     * @details 一次性后端在事件返回后自动停用内核注册；IOManager 会在仍有
     *          等待者时使用 MOD 重新 arm。默认 false 保持第三方后端兼容。
     * @return true 表示后端采用一次性就绪通知（事件返回后自动停用注册）。
     */
    virtual bool supports_one_shot() const noexcept { return false; }
    /**
     * @brief 注册或修改 fd 的 readiness。
     * @param fd 内部 socket 句柄（SocketHandle，传系统调用前用 ToNative）。
     * @param interest 统一读写位（读 0x01、写 0x02）。
     * @param token 一次性代际令牌。 @param modify 是否修改已有注册。
     * @return 成功 0，否则 errno 风格错误码。
     */
    virtual int add_or_modify(SocketHandle fd, std::uint32_t interest,
                              std::uint64_t token, bool modify) noexcept = 0;
    /** @brief 移除 fd 注册（SocketHandle）；目标已不存在时也返回 0。
     * @param fd [in] 已注册的 SocketHandle；目标不存在时也返回 0。
     * @return 0 表示成功（含已不存在）；否则返回 errno 风格错误码。
     */
    virtual int remove(SocketHandle fd) noexcept = 0;
    /**
     * @brief 等待就绪事件。
     * @param output 输出数组（容量必须大于 0）。 @param capacity 数组容量。
     * @param timeout_ms 超时毫秒，负值表示无限等待。
     * @return 就绪数量；超时 0；失败返回负 errno。
     */
    virtual int wait(BackendEvent* output, std::size_t capacity,
                     int timeout_ms) noexcept = 0;
    /** @brief 唤醒 poller 线程；重复唤醒可合并。 */
    virtual void wake() noexcept = 0;
    /** @brief 排空唤醒事件；只应由 poller 线程调用。 */
    virtual void drain_wake() noexcept = 0;
    /** @brief 释放平台资源；可重复调用。 */
    virtual void shutdown() noexcept = 0;
};

using IOBackendPtr = std::shared_ptr<IOBackend>;
using IOBackendFactory = std::function<IOBackendPtr()>;
/** @brief 注册命名后端；同名注册失败，注册表进程级线程安全。
 * @param name [in] 后端名称；不得为空。
 * @param factory [in] 后端工厂；不得为空，所有权移交注册表。
 * @return true 表示注册成功；同名已存在返回 false。
 */
bool RegisterBackend(std::string name, IOBackendFactory factory);
/**
 * @brief 注销后端；只影响后续 CreateBackend。
 * @param name [in] 要注销的后端名称；平台默认后端不可注销。
 * @return 注销成功返回 true。
 * @note **平台默认后端不可注销**：传入 `DefaultBackendName()` 返回的名字一律
 *       返回 false。默认后端是 IOManager 的启动依赖，允许注销会让后续的默认
 *       创建静默拿到空实例。
 */
bool UnregisterBackend(const std::string& name) noexcept;
/** @brief 创建后端实例；空名称使用默认后端。
 * @param name [in] 后端名称；空串表示平台默认后端。
 * @return 后端实例；未知名称、当前平台没有内置后端或工厂返回空时返回空
 *         指针，调用方需判空。
 * @note 失败原因由 `LastBackendCreateError()` 给出（线程局部）。IOManager
 *       构造失败时会把它写进 ENODEV 诊断，避免「平台无后端」与「名字打错」
 *       两种情况都只剩一个空指针。
 */
IOBackendPtr CreateBackend(const std::string& name = {});
/** @brief 返回本线程最近一次 CreateBackend 失败的原因。
 * @return 可读诊断；最近一次创建成功或从未失败时为空串。
 * @note 线程局部，不加锁、不分配全局状态；成功创建时清空旧错误。
 */
/// @brief 返回本线程最近一次 CreateBackend 失败原因（const 引用，无拷贝）。
/// @note 写入由模块内部完成；调用方只读。
const std::string& LastBackendCreateError();
/** @brief 返回默认后端名称；Linux 默认为 epoll。
 * @return 平台默认后端名称（Linux 为 "epoll"）；调用方持有返回值。
 */
std::string DefaultBackendName();
}  // namespace go2cpp::io