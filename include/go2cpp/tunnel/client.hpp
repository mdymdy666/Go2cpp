#pragma once

/**
 * @file client.hpp
 * @brief NAT 后的隧道客户端：一条命令把本地端口发布成公网 URL。
 *
 * @details 客户端只做四件事：
 *
 * 1. 连服务端**控制端口**，发 `HELLO`（子域名 / 本地端口 / token）；
 * 2. 收到 `HELLO_ACK` 后进入在线状态，把 `public_url` 暴露给 main 打印；
 * 3. 收到 `OPEN` 就**新建一条到本地服务的 TCP**，用 `RelayPipe` 双向搬运；
 * 4. 控制连接断开后按指数退避重连（0.5 s → 15 s，带抖动），重连成功时
 *    用同一子域名重新注册。
 *
 * ## 为什么本地每条流新建一条 TCP
 *
 * 隧道流与浏览器连接一一对应，本地也一条一条地连——这样本地服务看到的是
 * 标准的并发连接，不需要任何改造（不要求支持 HTTP/2、不要求长连接复用）。
 * 代价是每个浏览器连接多一次本地 `connect`（回环，几十微秒）。
 *
 * ## 退避
 *
 * `reconnect_min_ms` 起步、每次失败翻倍、封顶 `reconnect_max_ms`，并叠加
 * ±20% 抖动，避免大量客户端在服务端重启后同时重连。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/bento/net/backoff.hpp"
#include "go2cpp/concurrency/context.hpp"
#include "go2cpp/metrics/metrics.hpp"
#include "go2cpp/tunnel/mux.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace go2cpp {
namespace tunnel {

namespace detail {
class FiberRuntime;
}  // namespace detail

/// `TunnelClient` 配置。
struct TunnelClientConfig {
    /// 服务端控制端口主机。
    std::string server_host = "127.0.0.1";
    /// 服务端控制端口。
    std::uint16_t server_port = 7443;
    /// 本地服务监听地址。
    std::string local_host = "127.0.0.1";
    /// 本地服务端口。
    std::uint16_t local_port = 8080;
    /// 期望子域名；空表示由服务端随机分配。
    std::string subdomain;
    /// 鉴权 token（服务端开启时必须一致）。
    std::string token;
    /// 连接服务端超时（毫秒）。
    int dial_timeout_ms = 5000;
    /// 重连最小/最大间隔（毫秒）。
    int reconnect_min_ms = 500;
    int reconnect_max_ms = 15000;
    /// 单流接收队列上限（字节）。
    std::size_t recv_queue_cap = 8U * 1024U * 1024U;
    /// 空闲超时 / 心跳间隔（毫秒）。
    int idle_timeout_ms = 90000;
    int ping_interval_ms = 15000;
    /// 本地并发流上限；默认与服务端共用 `kDefaultMaxStreams`。
    ///
    /// 超出时**回 HTTP 503 并记录原因**，不重置连接（旧实现超过
    /// `128 + 32` 直接 `Close()`，浏览器看到的是 TCP RST）。服务端的
    /// `max_streams_per_tunnel` 必须配成同值，否则小的一侧会先拒绝。
    std::size_t max_local_streams = kDefaultMaxStreams;
    /// 是否启用帧尾 CRC（两端必须一致）。
    bool with_checksum = false;
    /// `HELLO` 等待 `HELLO_ACK` 的超时（毫秒）。
    int hello_timeout_ms = 10000;
    /// 数据连接数（对应 frp 的 work conn / rathole 的 data channel）。
    /// 0 表示所有流都走控制连接；>0 时额外建立 N 条只承载流的连接，
    /// 由服务端轮询分配，避免控制面与数据面争用同一条 TCP。
    int data_conns = 0;
    /// 重连抖动比例（透传给 `bento::Backoff`）。
    double reconnect_jitter = 0.2;
};

/// 客户端运行期统计。
struct TunnelClientStats {
    bool online = false;
    std::uint64_t reconnects = 0;
    std::uint64_t streams_total = 0;
    /// 因本地并发上限被拒绝（回 503）的流数；不计入 `streams_total`。
    std::uint64_t streams_rejected = 0;
    std::uint64_t bytes_in = 0;
    std::uint64_t bytes_out = 0;
    std::string subdomain;
    std::string public_url;
};

/**
 * @brief 隧道客户端。
 *
 * @details 生命周期：`Start()` 后后台线程持续「连接 → 在线 → 重连」；`Stop()`
 *          置停并 join。`Stop()` 返回后不会再有工作线程访问本对象。
 */
class TunnelClient final {
public:
    /// 事件回调（上线 / 下线 / 重连）；在后台线程调用，必须快速返回。
    using EventHandler = std::function<void(const std::string&)>;

    explicit TunnelClient(TunnelClientConfig config);
    ~TunnelClient();

    TunnelClient(const TunnelClient&) = delete;
    TunnelClient& operator=(const TunnelClient&) = delete;

    /**
     * @brief 启动后台连接线程（立即返回）。
     * @param err [out] 失败原因；**可为 `nullptr`（宽松用法，见下）**。
     *            严格用法传 `&err`：失败时写入非空 `ErrorPtr`（已启动 /
     *            线程创建失败）。
     * @return 成功 true；已启动或线程创建失败返回 false。
     *
     * ## ⚠️ Loose API
     * **传 `nullptr` 会吞掉错误**——失败时只返回 `false`，且**不产生任何诊断**
     * （不构造错误对象、不格式化系统错误文本）。
     * `false` 无法区分「已经启动过」与「线程创建失败」，后者意味着客户端根本
     * 不会重连。**允许忽略的场景：无**（仅测试夹具在只断言 false 时可用）；
     * **业务路径必须传有效 `ErrorPtr*`**。
     */
    // TODO(loose-api): 本接口属宽松 API，纳入 docs/modules/loose-api.md §2 清单。
    bool Start(ErrorPtr* err = nullptr);

    /// 停止并等待后台线程与本地转发线程退出。
    void Stop();

    /**
     * @brief 等待首次注册成功。
     * @param timeout_ms 最长等待（毫秒）。
     * @return 成功在线返回 true；超时/被拒绝返回 false。
     */
    bool WaitOnline(int timeout_ms);

    /**
     * @brief 是否已被服务端以**不可重试**原因拒绝。
     * @details `HELLO_ACK.status` 为 `kUnauthorized` / `kBadVersion`，或控制
     *          连接收到 `kRejected`（子域名非法/无法分配）时置位。此后后台
     *          线程不再重连并退出循环（对象仍须 `Stop()` 收尾）；`Start()`
     *          会清除该状态。
     */
    bool fatal() const noexcept {
        return m_fatal.load(std::memory_order_acquire);
    }

    /// @brief 返回 tunnel 是否在线。
    bool online() const noexcept {
        return m_online.load(std::memory_order_acquire);
    }

    /// 当前公网 URL（未上线时为空）。
    std::string public_url() const;

    /// 当前生效的子域名（未上线时为空）。
    std::string subdomain() const;

    /// 运行期统计快照。
    TunnelClientStats Stats() const;

    /// 服务端是否已发出 `GOAWAY`（优雅关闭中；客户端不再重连）。
    bool server_draining() const noexcept {
        return m_server_draining.load(std::memory_order_acquire);
    }

    /// 当前数据连接数。
    int data_connections() const noexcept {
        return m_config.data_conns;
    }

    /// 设置事件回调。
    void set_event_handler(EventHandler handler);

private:
    void RunLoop();
    /// 连接一次并跑到断开；返回是否曾经注册成功。
    bool RunOnce();

    /// 完整的「挑战-应答 → HELLO → HELLO_ACK」握手，成功返回已上线的会话。
    /// @param raw_stream_id 非 0 时走 per-stream 裸 TCP：HELLO 后立刻发
    ///        `kRawBind`，**不** Start MuxSession，返回的会话只持有连接。
    bool ConnectAndRegister(bool data_role, MuxSession::Ptr* session,
                            HelloAck* ack, std::string* err,
                            std::uint32_t raw_stream_id = 0);
    /// per-stream 裸 TCP：拨数据连接 → 绑定 → 本地拨号 → splice。
    void RelayRawStream(std::uint32_t stream_id);
    /// 启动数据连接线程（只启动一次）。
    void StartDataConnections();
    /// 一条数据连接的「连接 → 在线 → 重连」循环。
    void DataLoop();
    /// 读 `bento::Backoff` 配置。
    bento::Backoff MakeBackoff() const;
    /// 处理一条新隧道流（在接收线程里被调用，立即起线程并返回）。
    void HandleOpen(const MuxStream::Ptr& stream);
    /// 在独立线程里把隧道流与本地 TCP 对接。
    void RelayLocal(const MuxStream::Ptr& stream);
    /// 投递一个流 worker：协程模式进协程调度器，否则起 detached 线程。
    /// @return true 已投递；false 资源不足（调用方关流并记日志）。
    bool SpawnTask(std::function<void()> task);
    void Emit(const std::string& message) const;
    void SetState(bool online_now, const std::string& subdomain,
                  const std::string& url);

    /// 空闲回收：连续 `m_idle_trim_ms` 没有在途流时，把 glibc arena 里已
    /// free 的页还给内核。
    ///
    /// @param now_ms [in] 调用方的 `steady_clock` 毫秒时间戳（避免重复取钟）。
    ///
    /// ## 背景（T-08）
    /// 1000 并发短连接后 client RSS 停在 135 MB 不归还。根因不是泄漏：glibc
    /// 的动态 mmap 阈值会把第一个 >128 KiB 的块记账为 mmap，free 时把阈值
    /// 抬到该块大小（上限 32 MiB），此后每流 2×256 KiB 的 `RelayPipe` 读缓冲
    /// 都从**线程 arena** 分配；线程退出后 arena 保留、free chunk 不与 top
    /// 合并，于是 RSS 永久常驻（实测多个 arena 共 66 MB）。
    ///
    /// ## 为什么必须「无流 + 限速」
    /// `malloc_trim(0)` 会遍历并锁定所有 arena；有流在跑时调用只会制造锁竞争，
    /// 且回收不掉正在使用的 chunk。因此只在 `active == 0` 且距上次回收
    /// `m_idle_trim_ms` 时才执行一次（一次几十微秒）。
    void MaybeReleaseIdleHeap(std::int64_t now_ms);

    /// 等待在途转发线程计数归零。
    ///
    /// @param timeout_ms [in] 最长等待毫秒数；0 表示不等待（立即返回）；
    ///        负数按 0 处理。
    ///
    /// @return true 表示所有 worker 已退出——调用方**可以**继续析构；
    ///         false 表示超时，仍有线程可能访问本对象。
    ///
    /// ## 定位
    /// `Stop()` 的唯一收尾等待点。漏等会让对象先析构、detached 线程后
    /// 访问 `this`（TSan 实测的 thread leak / UAF）。
    ///
    /// ## 并发/失败语义
    /// - 调用约束：`Stop()` 已置 `stopping` 后调用；不得在 worker 内自调。
    /// - 原子性：计数递减与 notify 在 worker 的同一把锁内完成。
    bool WaitWorkers(int timeout_ms);

    /// 登记一条在途本地连接；`RelayLocal` / `RelayRawStream` 的 RAII 守卫
    /// 在拨号成功后调用。
    ///
    /// @param conn [in] 连接强引用；为空时为空操作。所有权**不**移交，
    ///        登记表只持副本保证连接在 `Stop()` 快照期间存活。
    void TrackInflight(const TcpConn::Ptr& conn);

    /// 注销一条在途本地连接；`Stop()` 已清空表时为空操作（幂等）。
    ///
    /// @param conn [in] 裸指针仅作 key；可为 nullptr。调用方保证它在
    ///        调用期间仍存活（RAII 守卫保证在本函数之后才析构连接）。
    void UntrackInflight(TcpConn* conn);

    TunnelClientConfig m_config;
    std::atomic<bool> m_running{false};
    /// 服务端明确拒绝（不可重试）→ 停止重连。
    ///
    /// @details 必须与 `m_running` 分离：`Stop()` 用 `m_running` 判「是否需要
    ///          join」。旧实现 fatal 时把 `m_running` 置 false，`Stop()` 直接
    ///          返回、`m_run_thread` 仍 joinable，`TunnelClient` 析构时
    ///          `std::thread` 析构函数触发 `std::terminate`（P1-01 core dump）。
    std::atomic<bool> m_fatal{false};
    std::atomic<bool> m_online{false};
    std::thread m_run_thread;

    mutable std::mutex m_state_mutex;
    std::condition_variable m_state_cv;
    std::string m_subdomain;
    std::string m_public_url;

    mutable std::mutex m_event_mutex;
    EventHandler m_event_handler;

    std::atomic<std::uint64_t> m_reconnects{0};
    std::atomic<std::uint64_t> m_streams_total{0};
    /// 因本地并发上限被拒绝（回 503）的累计流数。
    std::atomic<std::uint64_t> m_streams_rejected{0};
    std::atomic<std::uint64_t> m_bytes_in{0};
    std::atomic<std::uint64_t> m_bytes_out{0};
    /// 控制连接的代际：断开时 +1，数据连接据此主动重连。
    std::atomic<std::uint64_t> m_generation{0};
    std::atomic<bool> m_server_draining{false};
    std::atomic<bool> m_data_started{false};
    std::vector<std::thread> m_data_threads;

    /// 数据面协程调度器（T-04）：非 TLS 时每条流的两个方向都跑协程，线程数
    /// 不再随并发流数增长。TLS / Windows 下退化为线程模式。
    std::unique_ptr<detail::FiberRuntime> m_fiber_runtime;
    /// 是否启用协程模式（非 TLS 且运行时启动成功）。
    bool m_fiber_mode = false;

    /// `Stop()` 的取消信号：所有在途 `RelayPipe::Run` / `SplicePipe::Run`
    /// 都挂在它下面。
    ///
    /// @details 之前传 `Context::Background()`——永不取消，`Run` 只能靠两端
    ///          EOF 自然结束。`Stop()` 断链后若对端不再发数据，`Run` 会永远
    ///          卡在 `done_cv.wait` 等另一个方向，Direction 线程
    ///          finished-not-joined，TSan 报 thread leak。改成可取消上下文后，
    ///          `Stop()` 一次 cancel 就让 `Run` 醒来并 `ForceCloseAll`。
    ContextPtr m_stop_ctx;
    CancelFunc m_stop_cancel;

    /// 在途本地连接登记表：`Stop()` 必须主动 `Shutdown()` 它们，否则
    /// worker 会一直阻塞在本地 `Read` / 写队列上，`WaitWorkers` 必然超时。
    mutable std::mutex m_inflight_mutex;
    std::unordered_map<TcpConn*, TcpConn::Ptr> m_inflight_local;

    /// 鉴权：token -> 32B PSK（与 Bento 的 PSK 派生一致）。
    Psk m_psk{};
    bool m_auth_required = false;

    go2cpp::metrics::Counter* m_metric_reconnects = nullptr;
    go2cpp::metrics::Counter* m_metric_streams = nullptr;
    go2cpp::metrics::Counter* m_metric_rejected = nullptr;
    go2cpp::metrics::Gauge* m_metric_online = nullptr;

    /// 本地转发 / raw 流线程的共享记账块（detached 线程经 `shared_ptr` 持有）。
    ///
    /// @details 与 `TunnelServer::WorkerRegistry` 同型：`Stop()` 带超时等待，
    ///          超时后对象仍会析构；记账块放 `shared_ptr` 里，线程最后一次
    ///          `--active` / `notify_all` 落在存活对象上，不会出现 condvar
    ///          已销毁后仍被 broadcast 的 use-after-destroy。
    struct WorkerRegistry {
        std::mutex mutex;              ///< 保护下面三个字段。
        std::condition_variable cv;    ///< 计数归零时唤醒 `WaitWorkers()`。
        std::size_t active = 0;        ///< 在跑的转发线程数（兼作并发额度）。
        bool stopping = false;         ///< `Stop()` 已开始，拒绝再起线程。
    };

    /// 所有转发线程共享同一个记账块；`shared_ptr` 保证线程退出时它存活。
    std::shared_ptr<WorkerRegistry> m_workers =
        std::make_shared<WorkerRegistry>();

    /// 空闲回收阈值（毫秒）：连续这么久没有在途流后归还空闲堆；0 = 关闭。
    ///
    /// @details 构造时从 `GO2CPP_TUNNEL_TRIM_IDLE_MS` 读取（非法值/缺省 =
    ///          60 s）。压测/定位可设小值（如 1000）让回收行为立即可见。
    std::int64_t m_idle_trim_ms = 60000;
    /// 最后一条 `OPEN` 的时间（`steady_clock` 毫秒）；0 = 从未接过流。
    std::atomic<std::int64_t> m_last_stream_ms{0};
    /// 上次空闲回收的时间（`steady_clock` 毫秒）；0 = 从未回收过。
    std::atomic<std::int64_t> m_last_trim_ms{0};
};

}  // namespace tunnel
}  // namespace go2cpp
