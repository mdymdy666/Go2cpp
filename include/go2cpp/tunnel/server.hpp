#pragma once

/**
 * @file server.hpp
 * @brief 公网侧的隧道服务端：控制端口（客户端连入）+ 公网 HTTP 端口（浏览器访问）。
 *
 * @details 部署形态是**一个跑在公网 VPS 上的独立进程**：
 *
 * ```
 *   浏览器 ──http──▶ :8443（公网端口）──┐
 *                                      ├─ 按 Host / 路径前缀路由
 *   客户端 ──tcp───▶ :7443（控制端口）──┘  每浏览器连接 = 一条 MuxStream
 * ```
 *
 * ## 路由规则（按优先级）
 *
 * 1. **路径前缀**：`GET /shop/a.png` → 隧道 `shop`，转发路径 `/a.png`
 *    （`strip_prefix=false` 时原样转发）。无需任何 DNS 配置，URL 形如
 *    `http://<vps>:8443/shop/`。
 * 2. **子域名**：`Host: shop.tunnel.example.com` → 隧道 `shop`，路径不变。
 *    需要泛域名解析 `*.tunnel.example.com` 指向 VPS；这是生产推荐方式
 *    （keep-alive 完整保留，无路径重写副作用）。
 * 3. 都没命中：`/` 返回隧道目录页，其它路径返回 404。
 *
 * ## 路径重写的代价
 *
 * 路径前缀模式会改写请求行并追加 `Connection: close`——因为服务端只解析
 * **第一个**请求的头，keep-alive 连接上的后续请求无法再按前缀路由。浏览器
 * 因此每个请求新建连接（多一次握手）。子域名模式没有这个问题。
 *
 * ## 生命周期
 *
 * `Start()` 返回后两个端口都在监听；`Stop()` 关闭监听、断开所有隧道与
 * 公网连接，并等待工作线程退出。`TunnelServer` 不拥有任何全局状态，可在
 * 同进程内创建多个实例（测试用，端口传 0 自动分配）。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/concurrency/context.hpp"
#include "go2cpp/metrics/metrics.hpp"
#include "go2cpp/tunnel/mux.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace go2cpp {
namespace tunnel {

/// `TunnelServer` 配置。
struct TunnelServerConfig {
    /// 控制端口监听地址。
    std::string control_host = "0.0.0.0";
    /// 控制端口；`0` 表示内核分配（测试用）。
    std::uint16_t control_port = 7443;
    /// 公网 HTTP 端口监听地址。
    std::string public_host = "0.0.0.0";
    /// 公网 HTTP 端口；`0` 表示内核分配。
    std::uint16_t public_port = 8443;
    /// 公网 URL 里展示的 host（VPS 的公网 IP / 域名）；空表示自动探测。
    std::string display_host;
    /// 泛域名后缀，如 `tunnel.example.com`；为空表示只用路径前缀路由。
    std::string domain;
    /// 鉴权 token；**必填**——为空时 `Start()` 直接失败（`ErrorPtr` 说明原因）。
    ///
    /// @details 旧默认允许空 token：控制面发 16B 全零挑战、客户端回全零 tag，
    ///          校验被整体跳过，任何能连到控制端口的进程都能注册任意子域
    ///          （P0「默认 token 为空」）。没有 token 就没有「谁能注册哪个
    ///          子域」的边界，因此这里改成硬性要求：空 token 不再降级为
    ///          「无鉴权」，而是拒绝启动，把配置错误挡在监听之前。
    std::string token;
    /// 同时存活的 TCP 连接上限（控制连接 + 数据连接 + 公网连接，含握手中）。
    ///
    /// @details 超限时：公网端口直接返回 `503 Service Unavailable`，控制端口
    ///          直接关闭并记日志。准入在 accept 线程里完成（超限连接**不**再
    ///          起 worker 线程），因此恶意建连不会造成 detached 线程爆炸。
    ///          `0` 表示不限制。默认 1000。
    std::size_t max_connections = 1000;
    /// 在线隧道注册数上限；超限的新注册回 `HELLO_ACK(kRejected)`。
    /// `0` 表示不限制。默认 1000。
    std::size_t max_registrations = 1000;
    /// 单隧道并发流上限；默认与客户端共用 `kDefaultMaxStreams`，超出返回 503。
    /// 两端必须配成同值：旧默认（服务端 256 / 客户端 128）不一致，客户端
    /// 会先于服务端拒绝，且旧客户端在硬上限后直接断流（T-02）。
    std::size_t max_streams_per_tunnel = kDefaultMaxStreams;
    /// 单流接收队列上限（字节）。
    std::size_t recv_queue_cap = 8U * 1024U * 1024U;
    /// 无入站帧多久判定客户端死亡（毫秒）。
    int idle_timeout_ms = 90000;
    /// 心跳间隔（毫秒）。
    int ping_interval_ms = 15000;
    /// 路径前缀模式下是否剥掉前缀；默认 true。
    bool strip_prefix = true;
    /// 是否启用帧尾 CRC（两端必须一致）。
    bool with_checksum = false;
    /// `accept()` 等待切片（毫秒），影响 `Stop()` 的响应速度。
    int accept_timeout_ms = 500;
    /// 优雅关闭时等待在途流结束的上限（毫秒）。
    int drain_timeout_ms = 5000;
    /// per-stream 裸 TCP 模式下等待客户端回拨数据连接的上限（毫秒）。
    int raw_bind_timeout_ms = 10000;
};

/// 一条在线隧道的快照（用于目录页 / 状态查询）。
struct TunnelSnapshot {
    std::string subdomain;     ///< 子域名。
    std::string public_url;    ///< 完整公网 URL。
    std::string peer;          ///< 客户端地址 `ip:port`。
    std::string local_target;  ///< 客户端上报的本地目标（`127.0.0.1:8080`）。
    std::string scheme;        ///< `path` 或 `host`。
    std::size_t streams_active = 0;
    std::uint64_t streams_total = 0;
    std::uint64_t bytes_in = 0;   ///< 公网 → 客户端。
    std::uint64_t bytes_out = 0;  ///< 客户端 → 公网。
    std::int64_t online_ms = 0;   ///< 已在线时长（毫秒）。
    std::size_t data_connections = 0;  ///< 该隧道的数据连接数（控制/数据分离）。
    bool draining = false;             ///< 是否正在优雅关闭。
};

/**
 * @brief 公网隧道服务端。
 *
 * @details 线程：2 条 accept 循环 + 每控制连接 1 条等待线程 + 每公网连接
 *          1 条 RelayPipe 线程（外加 MuxSession 自己的 2 条）。线程数随在线
 *          隧道数和并发请求数增长，见文档「限制」。
 */
class TunnelServer final {
public:
    /// 事件回调（上线 / 下线 / 错误）；在任意工作线程里调用，必须快速返回。
    using EventHandler = std::function<void(const std::string& message)>;

    explicit TunnelServer(TunnelServerConfig config);
    ~TunnelServer();

    TunnelServer(const TunnelServer&) = delete;
    TunnelServer& operator=(const TunnelServer&) = delete;

    /**
     * @brief 绑定两个端口并启动 accept 线程。
     * @param err [out] 失败原因；**可为 `nullptr`（宽松用法，见下）**。
     *            严格用法传 `&err`：失败时写入非空 `ErrorPtr`（控制端口监听 /
     *            公网端口监听 / 线程启动各自带系统错误文本）。
     * @return 成功 true；端口占用、权限不足或线程创建失败返回 false。
     *
     * ## ⚠️ Loose API
     * **传 `nullptr` 会吞掉错误**——失败时只返回 `false`，且**不产生任何诊断**
     * （不构造错误对象、不格式化系统错误文本；连 errno 都可能已被覆盖）。
     * **服务启动是本进程唯一的失败出口**：`false` 时运维必须知道是哪个端口、
     * 什么原因（`EADDRINUSE` / `EACCES` / 线程失败），吞掉原因等于不可运维。
     * **允许忽略的场景：无**；**业务路径必须传有效 `ErrorPtr*`**。
     */
    // TODO(loose-api): 本接口属宽松 API，纳入 docs/modules/loose-api.md §2 清单。
    bool Start(ErrorPtr* err = nullptr);

    /// 停止服务：关闭监听、断开所有隧道与公网连接、等待工作线程退出。
    void Stop();

    /// 控制端口实际端口。
    std::uint16_t control_port() const noexcept { return m_control_port; }
    /// 公网端口实际端口。
    std::uint16_t public_port() const noexcept { return m_public_port; }

    /// 展示用 host（`display_host` 为空时为自动探测结果）。
    const std::string& display_host() const noexcept { return m_display_host; }

    /// 当前所有在线隧道快照（按子域名排序）。
    std::vector<TunnelSnapshot> tunnels() const;

    /// 某子域名的公网 URL；不在线时返回空串。
    std::string PublicUrlFor(const std::string& subdomain) const;

    /// 设置事件回调。
    void set_event_handler(EventHandler handler);

    /**
     * @brief 进入优雅关闭：给所有会话发 `GOAWAY`，等待在途流结束。
     * @details 期间不再接受新流；超时后由 `Stop()` 强制断开。
     */
    void BeginDrain();

    /// 是否处于 drain 状态。
    bool draining() const noexcept {
        return m_draining.load(std::memory_order_acquire);
    }

    /// 当前鉴权是否启用（配置了 token）。
    bool auth_required() const noexcept { return m_auth_required; }

    /// 累计公网连接数。
    std::uint64_t connections_total() const noexcept {
        return m_connections_total.load(std::memory_order_relaxed);
    }

    /// 当前占用的连接名额（控制 + 数据 + 公网，含握手中的连接）。
    std::size_t active_connections() const noexcept {
        return m_connection_count->load(std::memory_order_relaxed);
    }

    /// 当前在线隧道注册数（`/__tunnel__/status` 与上限判定同源）。
    std::size_t registration_count() const;

    /// `--public-host` 为空时的自动探测（UDP connect 取源地址，不发包）。
    static std::string DetectLocalAddress();

private:
    /// 一条在线隧道的内部记录。
    ///
    /// @details `session` 是控制连接；`data_sessions` 是可选的数据连接池
    ///          （`HELLO.flags` 带 `kHelloFlagDataConnection` 的会话）。
    ///          开流时优先在数据连接上轮询，把控制面与数据面隔开。
    /// 一条「等待客户端回拨数据连接」的 raw 流槽位。
    struct RawWaiter {
        std::mutex mutex;
        std::condition_variable cv;
        TcpConn::Ptr conn;   ///< 绑定成功后的数据连接。
        bool bound = false;
    };

    struct Entry {
        std::string subdomain;
        /// 注册时由 token + 子域派生的会话身份（32 个 hex 字符）。
        ///
        /// @details 数据连接必须在 `HELLO.token` 回传同值才能绑定到这条控制
        ///          会话；只凭子域名不再足以挂数据连接（P0「子域顶替」的
        ///          配套校验）。
        std::string session_id;
        MuxSession::Ptr session;
        std::string peer;
        std::string local_target;
        std::string scheme;
        std::int64_t started_ms = 0;
        std::mutex mutex;                              ///< 保护下面两个容器。
        std::vector<MuxSession::Ptr> data_sessions;    ///< 数据连接池。
        std::map<std::uint32_t, std::shared_ptr<RawWaiter>> raw_waiters;
        /// raw 流并发数：raw 不建 MuxStream，`session->streams_active()` 不增长，
        /// 必须在此单独计数才能与 mux 流共用 `max_streams_per_tunnel` 上限。
        std::atomic<std::size_t> raw_active{0};
        std::atomic<std::size_t> round_robin{0};       ///< 轮询下标。
        std::atomic<bool> draining{false};             ///< 正在 drain。
    };

    void ControlAcceptLoop();
    void PublicAcceptLoop();
    void HandleControl(TcpConn::Ptr conn);
    void HandlePublic(TcpConn::Ptr conn);
    /// per-stream 裸 TCP：发 `kOpenRaw` → 等客户端回拨数据连接 → 双向 splice。
    void ServeRawStream(const TcpConn::Ptr& conn,
                        const std::shared_ptr<Entry>& entry,
                        std::string prefix);
    /// 客户端数据连接绑定到等待中的 raw 流；找不到等待者则关闭连接。
    void BindRawStream(const std::string& subdomain,
                       std::uint32_t stream_id, const TcpConn::Ptr& conn);
    void Emit(const std::string& message) const;

    std::string BuildPublicUrl(const std::string& subdomain,
                               const std::string& scheme) const;
    /// 查表；不存在返回空。
    std::shared_ptr<Entry> Lookup(const std::string& subdomain) const;
    /**
     * @brief 注册一条控制会话（在线隧道）。
     *
     * @param subdomain     [in] 子域名（调用方已校验合法性）。
     * @param session       [in] 已 `Start()` 的控制会话；仅借用。
     * @param peer          [in] 对端地址文本（展示用）。
     * @param local_target  [in] 客户端上报的本地目标（展示用）。
     * @param scheme        [in] `path` / `host`。
     * @param reject_reason [out] 拒绝原因；成功时清空。可为 `nullptr`。
     * @return 成功返回 entry；失败返回 `nullptr`，调用方**必须**回
     *         `HELLO_ACK(kRejected)`，不能把失败当成功 ACK。
     *
     * ## 定位
     * 子域名的唯一占用判定点。旧实现「同名以最新连接为准」会让任意持有
     * token 的客户端抢走别人的子域（顶替后公网流量被切到新连接，原客户端
     * 仍在转发但已不可达）。现在**同名在线会话直接拒绝**；只有旧会话的
     * `session->alive()` 已为 false（worker 尚未执行 `Unregister` 的短暂
     * 窗口）才允许接管，避免正常重连被误拒。注册总数超过
     * `max_registrations` 时同样拒绝。
     *
     * ## 并发/失败语义
     * - 调用约束：任意线程；同名判定与插入在同一把 `m_tunnels_mutex` 下。
     * - 失败语义：不抛异常；失败不改变已有注册，不产生「半天在线」的条目。
     * - 不变量：成功返回的 entry 已可达（`m_tunnels` 中可见）。
     */
    std::shared_ptr<Entry> Register(const std::string& subdomain,
                                    const MuxSession::Ptr& session,
                                    const std::string& peer,
                                    const std::string& local_target,
                                    const std::string& scheme,
                                    std::string* reject_reason = nullptr);
    void Unregister(const std::string& subdomain, const MuxSession* session);

    /// 选一条会话开流：优先数据连接池，否则回落到控制连接。
    MuxSession::Ptr PickSession(const std::shared_ptr<Entry>& entry);
    /**
     * @brief 为一条 raw 流预留并发额度——raw 流不建 MuxStream，必须单独计数。
     *
     * @param entry [in] 目标隧道记录；可为空（为空时直接失败）。所有权不转移，
     *              调用期间由 shared_ptr 保证存活。
     * @return
     * - true：额度已预留，调用方**必须**在流结束时对 `entry->raw_active`
     *   执行 `fetch_sub(1)`（`ServeRawStream` 用 RAII 租约完成）；
     * - false：已达 `max_streams_per_tunnel`（mux 流 + raw 流合计），调用方
     *   应返回 503，**不要**继续建流。
     *
     * ## 定位
     * raw 流的唯一并发闸门。少了它，raw 路径绕过 `streams_active()`，单隧道
     * 可以无限并发裸 TCP 流，把服务端的 fd 与工作线程打满。
     *
     * ## 并发/失败语义
     * - 调用约束：任意线程；内部用 CAS 循环预留，不需要外部锁。
     * - 原子性：raw 计数精确不超限；与 mux 流数之和是瞬时快照，并发建 mux
     *   流时可能短暂超出 1 条（与原有 `streams_active()` 检查同级）。
     * - 失败语义：不抛异常；返回 false 时计数未改变。
     * - 不变量：返回 true 后 `raw_active` 至少加 1，直到调用方归还。
     */
    bool TryAcquireRawSlot(const std::shared_ptr<Entry>& entry);
    /// 子域名是否在最近 5 分钟内上线过（用于把 404 变成更明确的 502）。
    bool WasRecentlyOffline(const std::string& subdomain) const;
    /// 生成 `/__tunnel__/status` 的 JSON。
    std::string BuildStatusJson() const;
    /// 注册 metrics（进程级 Registry，重复构造同进程不会重复注册）。
    void InitMetrics();

    /// 工作线程记账：`Stop()` 需要等它们全部退出后才能析构。
    /**
     * @brief 起一个 detached 工作线程，并在共享记账块里登记它的存活。
     *
     * @param task [in] 工作体；所有权移交给本函数（成功时由工作线程执行）。
     * @return true：线程已创建（或已停止时被同步执行）；false：线程创建
     *         失败，**调用方必须拒绝连接**（此时 task 已销毁，连接对象
     *         仍由调用方持有，可回 503 / 直接关闭）。
     *
     * ## 并发/失败语义（T-03）
     * - 不抛异常：`std::thread` 构造失败（EAGAIN / ENOMEM）时回滚
     *   `active` 计数、递增 `go2cpp_tunnel_spawn_failures_total`、写
     *   ERROR 日志（含 errno 与资源文案），并返回 false。
     * - **绝不静默丢弃 task**：旧实现 catch(...) 吞掉异常，调用方
     *   以为连接已交给 worker，实际既无日志也无拒绝，客户端只会看到
     *   连接被挂起/关闭。
     */
    bool Spawn(std::function<void()> task);
    bool WaitWorkers(int timeout_ms);

    /// 登记一条在途公网连接；`HandlePublic` 的 RAII 守卫在入口调用。
    void TrackInflight(const TcpConn::Ptr& conn);
    /// 注销在途公网连接；`Stop()` 已清空表时为空操作（幂等）。
    void UntrackInflight(TcpConn* conn);

    /// 登记一条尚未完成控制握手的连接；`HandleControl` 入口的 RAII 守卫调用。
    /// @details 这些 worker 阻塞在 `FrameReader::Next(10000)`：对端只建连、
    ///          不发 HELLO 时，`Stop()` 若不主动 `Shutdown()` 就只能等 10 s
    ///          帧读超时。实测 20 条半开控制连接把 `Stop()` 拖到 10 s+（gdb：
    ///          worker 在 poll→Read→FrameReader::Next→HandleControl，主线程在
    ///          WaitWorkers 的 futex 等待）。
    void TrackHandshake(const TcpConn::Ptr& conn);
    /// 注销握手中的控制连接；`Stop()` 已清空表时为空操作（幂等）。
    void UntrackHandshake(TcpConn* conn);

    /**
     * @brief 会话绑定 id：`sha256(域前缀 \x1f token \x1f subdomain)` 前 16 字节。
     *
     * @param subdomain [in] 最终生效的子域名。
     * @return 32 个 hex 字符；token 为空时返回空串（理论上不会走到，`Start()`
     *         已拒绝空 token）。
     *
     * ## 定位
     * 数据连接的**会话身份**来源。旧实现只看子域名，任何知道子域名的人都能
     * 挂一条数据连接到别人的隧道上截获流量。id 绑定 `token + subdomain`：
     * 没有 token 算不出来，token 相同但子域不同的连接也互不通用。
     */
    std::string MakeSessionId(const std::string& subdomain) const;

    /// 并发连接名额租约：析构即归还名额。
    ///
    /// @details 用 `shared_ptr` 随 `Spawn()` 的 lambda 一起移动：即使
    ///          `Spawn()` 返回 false（线程创建失败，lambda 副本随构造
    ///          失败一同销毁），租约析构仍会归还名额，不会把
    ///          `max_connections` 永久吃掉。
    struct ConnectionLease {
        std::shared_ptr<std::atomic<std::size_t>> counter;
        ~ConnectionLease();
    };

    /// 申请一个并发连接名额；`max_connections == 0` 时只计数不限制。
    /// @return 非空表示名额已占用；`nullptr` 表示超限（调用方负责 503/关闭）。
    std::shared_ptr<ConnectionLease> TryReserveConnection();

    TunnelServerConfig m_config;
    std::string m_display_host;

    TcpListener::Ptr m_control_listener;
    TcpListener::Ptr m_public_listener;
    std::uint16_t m_control_port = 0;
    std::uint16_t m_public_port = 0;

    std::atomic<bool> m_running{false};
    std::thread m_control_thread;
    std::thread m_public_thread;

    /// `Stop()` 的取消信号：所有在途公网请求的 `RelayPipe` 都挂在它下面。
    ///
    /// @details 之前传 `Context::Background()`——永不取消，`RelayPipe::Run` 只能
    ///          靠两端 EOF 自然结束。`Stop()` 关掉监听后，在途连接若对端不再发
    ///          数据，`Run` 会永远卡在 `done_cv.wait` 等另一个方向，两个 Direction
    ///          线程有一个 join 不到、worker 计数不归零，`WaitWorkers` 超时后对象
    ///          析构，TSan 即报 thread leak。改成可取消上下文后，`Stop()` 一次
    ///          cancel 就让 `Run` 醒来并 `ForceCloseAll`。
    ContextPtr m_stop_ctx;
    CancelFunc m_stop_cancel;

    /// 在途公网连接登记表：`Stop()` 必须主动 `Shutdown()` 它们，否则 worker
    /// 会一直阻塞在 `ReadHttpHead` / `Read`，`WaitWorkers` 必然超时。
    mutable std::mutex m_inflight_mutex;
    std::unordered_map<TcpConn*, TcpConn::Ptr> m_inflight_public;

    /// 握手中的控制连接登记表（尚未注册隧道）。
    ///
    /// @details 与 `m_inflight_public` 分开记账：`HandleControl` 注册成功后
    ///          连接由 `m_tunnels` 里的会话管理，重复 shutdown 无害，但把两类
    ///          连接混在一张表会让 `Stop()` 的注释语义（公网连接）失真。
    mutable std::mutex m_handshake_mutex;
    std::unordered_map<TcpConn*, TcpConn::Ptr> m_inflight_handshake;

    mutable std::mutex m_tunnels_mutex;
    std::unordered_map<std::string, std::shared_ptr<Entry>> m_tunnels;
    /// 最近下线墓碑：subdomain -> 下线时刻（毫秒）。让刚掉线的隧道路由
    /// 返回 502（"tunnel offline"）而不是 404。
    mutable std::unordered_map<std::string, std::int64_t> m_offline;

    mutable std::mutex m_event_mutex;
    EventHandler m_event_handler;

    std::atomic<std::uint64_t> m_connections_total{0};
    /// 并发连接计数（`shared_ptr`：`Stop()` 超时后 worker 仍要安全递减）。
    std::shared_ptr<std::atomic<std::size_t>> m_connection_count =
        std::make_shared<std::atomic<std::size_t>>(0);
    std::atomic<bool> m_draining{false};

    /// 鉴权：token -> 32B PSK（复用 Bento 的 PSK 派生）。
    Psk m_psk{};
    bool m_auth_required = false;

    // 可观测：进程级 metrics（go2cpp::metrics::Registry::Default()）。
    go2cpp::metrics::Counter* m_metric_connections = nullptr;
    go2cpp::metrics::Counter* m_metric_streams = nullptr;
    go2cpp::metrics::Counter* m_metric_auth_failures = nullptr;
    /// T-03：工作线程创建失败次数（每个失败连接 +1）。
    go2cpp::metrics::Counter* m_metric_spawn_failures = nullptr;
    go2cpp::metrics::Counter* m_metric_bytes_in = nullptr;
    go2cpp::metrics::Counter* m_metric_bytes_out = nullptr;
    go2cpp::metrics::Gauge* m_metric_online = nullptr;

    /// 工作线程共享记账块（detached 线程只经 `shared_ptr` 持有它）。
    ///
    /// @details 为什么不用裸成员：`Stop()` 的等待是**带超时**的，超时后对象
    ///          仍会被析构。若 worker 退出时直接访问成员 mutex/cv，一旦
    ///          "计数先归零、析构先发生"而线程随后才 `notify_all`，就是
    ///          condvar use-after-destroy（TSan 实测 P1）。把记账块放进
    ///          `shared_ptr` 后，worker 的最后一次访问落在仍存活的对象上，
    ///          与析构彻底解耦。
    struct WorkerRegistry {
        std::mutex mutex;              ///< 保护下面三个字段。
        std::condition_variable cv;    ///< 计数归零时唤醒 `WaitWorkers`。
        std::size_t active = 0;        ///< 尚未退出的 worker 数。
        bool stopping = false;         ///< `Stop()` 已开始，拒绝再起线程。
    };

    /// 所有 worker 共享同一个记账块；`shared_ptr` 保证线程退出时它一定存活。
    std::shared_ptr<WorkerRegistry> m_workers =
        std::make_shared<WorkerRegistry>();
};

}  // namespace tunnel
}  // namespace go2cpp
