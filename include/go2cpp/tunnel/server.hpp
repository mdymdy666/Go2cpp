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
#include "go2cpp/platform/socket_compat.hpp"  // platform::Recv / platform::Send
#include "go2cpp/tunnel/mux.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <ucontext.h>
#include <unistd.h>
#endif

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
    /// 内部运维端点（`/__tunnel__/metrics`、`/__tunnel__/status`）的访问令牌。
    ///
    /// @details 空（默认）= 不鉴权：任何能访问公网端口的人都能抓指标/看在线
    ///          隧道清单，适合本机调试；非空则请求必须带
    ///          `X-Tunnel-Metrics-Token: <值>`，缺失或不匹配返回 401。
    ///          端点与租户流量共用公网端口，扫描器很容易命中，因此生产环境
    ///          建议通过 `--metrics-token` 开启。
    std::string metrics_token;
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

// ============================================================================
// 内部（非公开 API）：事件循环 + 有栈协程（T-04）
//
// 背景：改造前「每条公网连接 / 每条数据流」各起 detached 线程，1000 并发时
// server 峰值 4807–5105 线程 / 482–512 MB，容量随线程数线性见顶。这里用一个
// 极小的协作式调度器把「每连接一线程」换成「每连接一协程」：
//
//   - K 条 worker 线程，每条自己 poll 自己分管的 fd；
//   - 每个连接 / 流的每个方向是一个有栈协程（ucontext 切换）；
//   - 唯一阻塞点是 fd 等待与定时等待（WaitFd / Sleep），都会把 CPU 让给同
//     worker 的其它协程，因此 K 条线程可以承载上万连接；
//   - **协程内不得调用会阻塞线程的接口**（TcpConn::Read/WriteAll、SSL_read、
//     condition_variable::wait）——这些会把整条 worker 卡住。隧道的数据面
//     IO 因此统一走下面三个适配器（FiberSocketStream / MuxFiberStream /
//     FiberRelay），TLS 连接不进入该模式（见 TunnelServer 的 m_fiber_mode）。
//
// 该命名空间不是公开 API：仅 server.cpp / client.cpp 使用，签名可能随实现
// 调整；对外承诺只有 TunnelServer / TunnelClient 的既有接口。
// ============================================================================
namespace detail {

#if !defined(_WIN32)

/**
 * @brief 协作式协程调度器（POSIX：ucontext 栈切换）。
 *
 * ## 定位
 * 隧道数据面的**唯一执行器**：每条公网连接 / 数据流在 `Spawn()` 投递的
 * 协程里跑原有的线性代码，阻塞的 socket 等待改写为 `WaitFd()`。
 *
 * ## 并发/失败语义
 * - `Spawn()` 任意线程可调；协程固定在一个 worker 上，不迁移。
 * - 协程体内抛出的异常被就地吞掉（穿越 ucontext 会 std::terminate）。
 * - `Stop()` 幂等：唤醒所有等待者、等协程退出（最多 5 s），join worker。
 * - 不变量：`Stop()` 返回后不再有协程运行；`Spawn()` 在停止后返回 false。
 */
class FiberRuntime final {
public:
    FiberRuntime() = default;
    ~FiberRuntime() { Stop(); }

    FiberRuntime(const FiberRuntime&) = delete;
    FiberRuntime& operator=(const FiberRuntime&) = delete;

    /// @brief 启动 worker 线程。
    /// @param workers worker 数（建议 2–8；每 worker 一条 OS 线程）。
    /// @param stack_bytes 每个协程栈大小（默认 32 KiB）。
    /// @return 成功 true；已启动或线程创建失败 false。
    bool Start(int workers = 4, std::size_t stack_bytes = 32U * 1024U);

    /// @brief 停止并回收（幂等）。
    void Stop();

    /// @brief 是否已启动。
    bool started() const noexcept {
        return m_started.load(std::memory_order_acquire);
    }

    /// @brief 投递一个协程。
    /// @return true 已入队；false 未启动或资源不足（调用方按失败处理）。
    bool Spawn(std::function<void()> fn);

    /// @brief 当前线程是否跑在协程上（决定 IO 走协程等待还是阻塞调用）。
    static bool InFiber() noexcept { return tl_fiber != nullptr; }

    /**
     * @brief 等待 fd 就绪（协程上让出 CPU；普通线程退化为 poll）。
     * @return 0 就绪；ETIMEDOUT 超时；ECANCELED 运行时已停止；其它 errno。
     */
    static int WaitFd(SocketHandle fd, short events, int timeout_ms);

    /// @brief 定时等待（协程上让出；普通线程 sleep_for）。
    static void Sleep(int ms);

private:
    /// 一个协程：独立栈 + 保存的寄存器上下文。
    struct Fiber {
        ucontext_t ctx{};
        char* stack = nullptr;
        std::size_t stack_size = 0;
        std::function<void()> fn;
        FiberRuntime* runtime = nullptr;
        bool finished = false;
        /// WaitFd/Sleep 的唤醒结果（0 / ETIMEDOUT / ECANCELED）。
        int wait_result = 0;
        /// Sleep 到期时刻（毫秒）；-1 表示不在定时队列。
        std::int64_t wake_at_ms = -1;
    };

    struct Waiter {
        Fiber* fiber = nullptr;
        int fd = -1;
        short events = 0;
        std::int64_t deadline_ms = -1;  ///< -1 表示无限等待。
    };

    struct Worker {
        std::thread thread;
        ucontext_t sched{};
        std::deque<Fiber*> ready;
        /// key = (fd << 8) | events，同一 fd 的读/写方向各占一格。
        std::map<std::uint64_t, Waiter> waiters;
        std::vector<Fiber*> sleepers;
        std::vector<char*> free_stacks;
        std::mutex mutex;
        int wake_read = -1;
        int wake_write = -1;
        bool stop = false;
    };

    static void FiberEntry();
    static void WorkerLoop(FiberRuntime* runtime, Worker* worker);
    static std::int64_t NowMs();
    static void WakeWorker(Worker* worker);
    void RecycleFiber(Worker* worker, Fiber* fiber);

    std::vector<std::unique_ptr<Worker>> m_workers;
    std::atomic<bool> m_started{false};
    std::atomic<std::size_t> m_next{0};
    std::atomic<std::size_t> m_active{0};
    std::size_t m_stack_bytes = 32U * 1024U;
    std::mutex m_idle_mutex;
    std::condition_variable m_idle_cv;

    inline static thread_local Worker* tl_worker = nullptr;
    inline static thread_local Fiber* tl_fiber = nullptr;
    inline static thread_local Fiber* tl_launch = nullptr;
};

/// @brief 协程栈上限（超过此数目的空闲栈立即 free，避免压测后 RSS 不回落）。
constexpr std::size_t kFiberStackCache = 32U;

inline std::int64_t FiberRuntime::NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline void FiberRuntime::WakeWorker(Worker* worker) {
    if (worker == nullptr || worker->wake_write < 0) {
        return;
    }
    const char token = 'w';
    // 写阻塞时说明唤醒事件已经排队（pipe 满），无需再写。
    const ssize_t ignored = ::write(worker->wake_write, &token, 1);
    (void)ignored;
}

inline void FiberRuntime::FiberEntry() {
    Fiber* fiber = tl_launch;
    tl_launch = nullptr;
    if (fiber != nullptr) {
        try {
            if (fiber->fn) {
                fiber->fn();
            }
        } catch (...) {
            // 协程体异常必须就地吞掉：异常跨 ucontext 栈会 std::terminate。
        }
        fiber->fn = nullptr;
        fiber->finished = true;
    }
    // 回到调度器栈（uc_link 不可靠：入口是 static 函数，统一显式切回）。
    swapcontext(&fiber->ctx, &tl_worker->sched);
}

inline bool FiberRuntime::Start(int workers, std::size_t stack_bytes) {
    if (m_started.load(std::memory_order_acquire)) {
        return false;
    }
    const int count = std::max(1, workers);
    m_stack_bytes = std::max<std::size_t>(8U * 1024U, stack_bytes);
    m_workers.clear();
    m_workers.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        std::unique_ptr<Worker> worker(new (std::nothrow) Worker());
        if (!worker) {
            return false;
        }
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            return false;
        }
        // 唤醒 pipe 必须非阻塞：worker 不在 poll 时写端不能把 Stop() 卡住。
        for (int fd : fds) {
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
        }
        worker->wake_read = fds[0];
        worker->wake_write = fds[1];
        m_workers.push_back(std::move(worker));
    }
    m_started.store(true, std::memory_order_release);
    for (const auto& worker : m_workers) {
        try {
            worker->thread = std::thread([this, raw = worker.get()] {
                WorkerLoop(this, raw);
            });
        } catch (...) {
            m_started.store(false, std::memory_order_release);
            for (const auto& started : m_workers) {
                if (started->thread.joinable()) {
                    started->thread.join();
                }
            }
            return false;
        }
    }
    return true;
}

inline void FiberRuntime::Stop() {
    if (!m_started.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    for (const auto& worker : m_workers) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->stop = true;
        }
        WakeWorker(worker.get());
    }
    // 等协程退出：正常路径毫秒级（等待者被唤醒后走向 EOF/取消分支）。
    {
        std::unique_lock<std::mutex> lock(m_idle_mutex);
        m_idle_cv.wait_for(lock, std::chrono::seconds(5),
                           [this] { return m_active.load() == 0; });
    }
    for (const auto& worker : m_workers) {
        if (worker->thread.joinable()) {
            worker->thread.join();
        }
        for (char* stack : worker->free_stacks) {
            std::free(stack);
        }
        worker->free_stacks.clear();
        if (worker->wake_read >= 0) {
            ::close(worker->wake_read);
        }
        if (worker->wake_write >= 0) {
            ::close(worker->wake_write);
        }
        worker->wake_read = -1;
        worker->wake_write = -1;
    }
}

inline bool FiberRuntime::Spawn(std::function<void()> fn) {
    if (!m_started.load(std::memory_order_acquire) || m_workers.empty()) {
        return false;
    }
    Worker* worker =
        m_workers[m_next.fetch_add(1, std::memory_order_relaxed) %
                  m_workers.size()]
            .get();
    Fiber* fiber = nullptr;
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        char* stack = nullptr;
        if (!worker->free_stacks.empty()) {
            stack = worker->free_stacks.back();
            worker->free_stacks.pop_back();
        } else {
            stack = static_cast<char*>(std::malloc(m_stack_bytes));
        }
        if (stack == nullptr) {
            return false;
        }
        fiber = new (std::nothrow) Fiber();
        if (fiber == nullptr) {
            std::free(stack);
            return false;
        }
        fiber->stack = stack;
        fiber->stack_size = m_stack_bytes;
        fiber->fn = std::move(fn);
        fiber->runtime = this;
        getcontext(&fiber->ctx);
        fiber->ctx.uc_stack.ss_sp = stack;
        fiber->ctx.uc_stack.ss_size = m_stack_bytes;
        fiber->ctx.uc_link = nullptr;
        makecontext(&fiber->ctx,
                    reinterpret_cast<void (*)()>(&FiberRuntime::FiberEntry), 0);
        worker->ready.push_back(fiber);
        m_active.fetch_add(1, std::memory_order_acq_rel);
    }
    WakeWorker(worker);
    return true;
}

inline void FiberRuntime::RecycleFiber(Worker* worker, Fiber* fiber) {
    if (fiber == nullptr) {
        return;
    }
    char* stack = fiber->stack;
    fiber->stack = nullptr;
    delete fiber;
    if (worker != nullptr && stack != nullptr) {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->free_stacks.size() < kFiberStackCache) {
            worker->free_stacks.push_back(stack);
        } else {
            std::free(stack);
        }
    } else if (stack != nullptr) {
        std::free(stack);
    }
    if (m_active.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lock(m_idle_mutex);
        m_idle_cv.notify_all();
    }
}

inline int FiberRuntime::WaitFd(SocketHandle fd, short events, int timeout_ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
        // 普通线程：退化为一次阻塞 poll。
        ::pollfd entry{};
        entry.fd = static_cast<int>(ToNative(fd));
        entry.events = events;
        const int ready = ::poll(&entry, 1, timeout_ms);
        if (ready == 0) {
            return ETIMEDOUT;
        }
        if (ready < 0) {
            return errno == EINTR ? 0 : errno;
        }
        return 0;
    }
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return ECANCELED;
        }
        Waiter waiter;
        waiter.fiber = fiber;
        waiter.fd = static_cast<int>(ToNative(fd));
        waiter.events = events;
        waiter.deadline_ms =
            timeout_ms < 0 ? -1 : NowMs() + std::max(0, timeout_ms);
        const std::uint64_t key =
            (static_cast<std::uint64_t>(
                 static_cast<std::uint32_t>(waiter.fd)) << 8U) |
            static_cast<std::uint64_t>(static_cast<unsigned short>(events));
        worker->waiters[key] = waiter;
    }
    swapcontext(&fiber->ctx, &worker->sched);
    return fiber->wait_result;
}

inline void FiberRuntime::Sleep(int ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, ms)));
        return;
    }
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return;
        }
        fiber->wake_at_ms = NowMs() + std::max(0, ms);
        worker->sleepers.push_back(fiber);
    }
    swapcontext(&fiber->ctx, &worker->sched);
}

inline void FiberRuntime::WorkerLoop(FiberRuntime* runtime, Worker* worker) {
    tl_worker = worker;
    std::vector<::pollfd> poll_fds;
    std::vector<std::uint64_t> poll_keys;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->stop) {
                break;
            }
        }
        // step1: 跑完本轮 ready（每个协程跑到下一次等待/结束）。
        std::deque<Fiber*> batch;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            batch.swap(worker->ready);
        }
        for (Fiber* fiber : batch) {
            if (fiber == nullptr) {
                continue;
            }
            tl_launch = fiber;
            tl_fiber = fiber;
            swapcontext(&worker->sched, &fiber->ctx);
            tl_fiber = nullptr;
            tl_launch = nullptr;
            if (fiber->finished) {
                runtime->RecycleFiber(worker, fiber);
            }
        }
        // step2: 定时等待到期。
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (auto it = worker->sleepers.begin();
                 it != worker->sleepers.end();) {
                if ((*it)->wake_at_ms <= now) {
                    (*it)->wake_at_ms = -1;
                    worker->ready.push_back(*it);
                    it = worker->sleepers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // step3: 组 poll 集合（唤醒 pipe + 所有 fd 等待者）。
        poll_fds.clear();
        poll_keys.clear();
        ::pollfd wake_entry{};
        wake_entry.fd = worker->wake_read;
        wake_entry.events = POLLIN;
        poll_fds.push_back(wake_entry);
        // 上限 2 ms：空闲 worker 的 poll 超时。20 ms 曾让「请求已就绪但唤醒
        // 依赖下一轮 poll」的路径表现为固定 20 ms 延迟（测试 9 的隧道 p50
        // 22.8 ms）；fd 事件与唤醒 pipe 仍是立即返回，空闲成本只是每 worker
        // 500 次/s 的空 poll，可忽略。
        int timeout = 2;
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (const auto& item : worker->waiters) {
                ::pollfd entry{};
                entry.fd = item.second.fd;
                entry.events = item.second.events;
                poll_fds.push_back(entry);
                poll_keys.push_back(item.first);
                if (item.second.deadline_ms >= 0) {
                    timeout = static_cast<int>(std::min<std::int64_t>(
                        timeout,
                        std::max<std::int64_t>(0,
                                               item.second.deadline_ms - now)));
                }
            }
            for (const Fiber* sleeper : worker->sleepers) {
                timeout = static_cast<int>(std::min<std::int64_t>(
                    timeout,
                    std::max<std::int64_t>(0, sleeper->wake_at_ms - now)));
            }
        }
        const int ready =
            ::poll(poll_fds.data(), poll_fds.size(), std::max(1, timeout));
        if (ready > 0) {
            if ((poll_fds[0].revents & POLLIN) != 0) {
                char sink[64];
                while (::read(worker->wake_read, sink, sizeof(sink)) > 0) {
                }
            }
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (std::size_t index = 0; index < poll_keys.size(); ++index) {
                if (poll_fds[index + 1].revents == 0) {
                    continue;
                }
                auto found = worker->waiters.find(poll_keys[index]);
                if (found == worker->waiters.end()) {
                    continue;
                }
                found->second.fiber->wait_result = 0;
                worker->ready.push_back(found->second.fiber);
                worker->waiters.erase(found);
            }
        }
        // 超时等待者**每轮**都要处理：poll 返回 0（纯超时）时若跳过这一段，
        // 过期等待者永远不会被唤醒——协程永久挂起，栈与连接一起泄漏（实测
        // 6 轮压测 RSS 阶梯上涨、第 5 轮起 503）。
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            const std::int64_t now = NowMs();
            for (auto it = worker->waiters.begin();
                 it != worker->waiters.end();) {
                if (it->second.deadline_ms >= 0 &&
                    it->second.deadline_ms <= now) {
                    it->second.fiber->wait_result = ETIMEDOUT;
                    worker->ready.push_back(it->second.fiber);
                    it = worker->waiters.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    // step4: 退出前取消所有等待者并跑完，保证协程体收尾（shared_ptr 释放）。
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        for (auto& item : worker->waiters) {
            item.second.fiber->wait_result = ECANCELED;
            worker->ready.push_back(item.second.fiber);
        }
        worker->waiters.clear();
        for (Fiber* sleeper : worker->sleepers) {
            sleeper->wake_at_ms = -1;
            sleeper->wait_result = ECANCELED;
            worker->ready.push_back(sleeper);
        }
        worker->sleepers.clear();
    }
    for (;;) {
        std::deque<Fiber*> batch;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->ready.empty()) {
                break;
            }
            batch.swap(worker->ready);
        }
        for (Fiber* fiber : batch) {
            if (fiber == nullptr) {
                continue;
            }
            tl_launch = fiber;
            tl_fiber = fiber;
            swapcontext(&worker->sched, &fiber->ctx);
            tl_fiber = nullptr;
            tl_launch = nullptr;
            if (fiber->finished) {
                runtime->RecycleFiber(worker, fiber);
            }
        }
    }
    tl_worker = nullptr;
}

#else  // _WIN32

/// Windows：退化为「每个任务一条线程」（行为与改造前一致，编译可用）。
class FiberRuntime final {
public:
    FiberRuntime() = default;
    ~FiberRuntime() { Stop(); }
    FiberRuntime(const FiberRuntime&) = delete;
    FiberRuntime& operator=(const FiberRuntime&) = delete;

    bool Start(int /*workers*/ = 4, std::size_t /*stack_bytes*/ = 32768U) {
        if (m_started.exchange(true)) {
            return false;
        }
        m_stopping.store(false);
        return true;
    }
    void Stop() {
        if (!m_started.exchange(false)) {
            return;
        }
        m_stopping.store(true);
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait_for(lock, std::chrono::seconds(5),
                      [this] { return m_active == 0; });
    }
    bool started() const noexcept {
        return m_started.load(std::memory_order_acquire);
    }
    bool Spawn(std::function<void()> fn) {
        if (!started()) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_active;
        }
        try {
            std::thread([this, task = std::move(fn)]() mutable {
                task();
                std::lock_guard<std::mutex> lock(m_mutex);
                --m_active;
                m_cv.notify_all();
            }).detach();
            return true;
        } catch (...) {
            std::lock_guard<std::mutex> lock(m_mutex);
            --m_active;
            m_cv.notify_all();
            return false;
        }
    }
    static bool InFiber() noexcept { return false; }
    static int WaitFd(SocketHandle fd, short events, int timeout_ms) {
        return TcpConn::PollFd(fd, events, timeout_ms);
    }
    static void Sleep(int ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, ms)));
    }

private:
    std::atomic<bool> m_started{false};
    std::atomic<bool> m_stopping{false};
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::size_t m_active = 0;
};

#endif  // _WIN32

/// @brief 隧道数据面的 socket 错误码（跨平台）。
inline int LastSocketError() noexcept {
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

/// @brief 把 `TcpConn` 当作协程感知的 `relay::Stream`（fd 非阻塞 + WaitFd）。
///
/// @details 与 `SocketStream` 的区别只有等待方式：`SocketStream::Read` 走
///          `TcpConn::Read` 内部的阻塞 poll，会把整条 worker 线程卡住；这里
///          直接对 fd 做 recv/send，EAGAIN 时 `WaitFd()` 让出协程。
///
/// @note **TLS 连接不能走这里**（fd 上是密文）；TLS 下调用方保持线程模式。
class FiberSocketStream final : public relay::Stream {
public:
    FiberSocketStream(TcpConn::Ptr conn, int read_timeout_ms)
        : m_conn(std::move(conn)), m_read_timeout_ms(read_timeout_ms) {}

    streams::ReadResult Read(char* data, std::size_t size) override {
        if (!m_conn) {
            return {0, NewError("tunnel: null connection")};
        }
        if (size == 0) {
            return {0, nullptr};
        }
        for (;;) {
            if (m_conn->closed()) {
                return {0, streams::IoEof()};
            }
            const ssize_t received =
                platform::Recv(m_conn->handle(), data, size, 0);
            if (received > 0) {
                return {static_cast<std::size_t>(received), nullptr};
            }
            if (received == 0) {
                return {0, streams::IoEof()};
            }
            const int error = LastSocketError();
            if (error == EINTR) {
                continue;
            }
            if (error == EAGAIN || error == EWOULDBLOCK) {
                const int waited = FiberRuntime::WaitFd(
                    m_conn->handle(), POLLIN, m_read_timeout_ms);
                if (waited == 0 || waited == ETIMEDOUT) {
                    continue;  // 空闲不是失败：keep-alive 常见。
                }
                return {0, streams::IoEof()};  // 运行期停止 / fd 错误
            }
            if (error == ECONNRESET || error == EPIPE) {
                return {0, streams::IoEof()};
            }
            return {0, NewError("tunnel: read: " + std::to_string(error))};
        }
    }

    streams::WriteResult Write(const char* data, std::size_t size) override {
        if (!m_conn) {
            return {0, NewError("tunnel: null connection")};
        }
        std::size_t offset = 0;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(m_write_timeout_ms);
        while (offset < size) {
            if (m_conn->write_closed()) {
                return {offset, NewError("tunnel: write: connection closed")};
            }
            const ssize_t sent = platform::Send(
                m_conn->handle(), data + offset, size - offset, MSG_NOSIGNAL);
            if (sent > 0) {
                offset += static_cast<std::size_t>(sent);
                continue;
            }
            const int error = LastSocketError();
            if (sent < 0 && error == EINTR) {
                continue;
            }
            if (sent < 0 && error != EAGAIN && error != EWOULDBLOCK) {
                return {offset,
                        NewError("tunnel: write: " + std::to_string(error))};
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return {offset, NewError("tunnel: write: timeout")};
            }
            const int wait_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - now)
                    .count());
            const int waited = FiberRuntime::WaitFd(
                m_conn->handle(), POLLOUT, std::max(1, wait_ms));
            if (waited != 0 && waited != ETIMEDOUT) {
                return {offset, NewError("tunnel: write: wait failed")};
            }
        }
        return {size, nullptr};
    }

    ErrorPtr Close() override {
        if (m_conn) {
            m_conn->Shutdown();
        }
        return nullptr;
    }

    int NativeFd() const noexcept override {
        return m_conn ? m_conn->fd() : -1;
    }

    const TcpConn::Ptr& conn() const noexcept { return m_conn; }

private:
    TcpConn::Ptr m_conn;
    int m_read_timeout_ms = 1000;
    int m_write_timeout_ms = 30000;
};

/**
 * @brief 把 `MuxStream` 适配成协程感知的 `relay::Stream`。
 *
 * @details `MuxStream::Read` 用条件变量等数据，协程里调用会卡住整条 worker。
 *          这里改成「先查 `bytes_in()` 计数，没有数据就 `Sleep(2)` 让出」：
 *          `bytes_in` 在 `PushData` 入队时单调递增，`m_consumed` 是本包装器
 *          已读走的字节数，两者之差就是队列里还有没有数据。
 *
 * @note 轮询间隔 `kPollMs` 是延迟与 CPU 的折中：1000 条空闲流约 50 万次/s
 *       的原子读；换来的是不需要改 mux 层（该文件不在本次改动范围内）。
 */
class MuxFiberStream final : public relay::Stream {
public:
    explicit MuxFiberStream(MuxStream::Ptr stream)
        : m_stream(std::move(stream)) {}

    streams::ReadResult Read(char* data, std::size_t size) override {
        for (;;) {
            if (!m_stream) {
                return {0, streams::IoEof()};
            }
            const std::uint64_t received = m_stream->bytes_in();
            if (received > m_consumed) {
                streams::ReadResult result = m_stream->Read(data, size);
                if (result.count != 0) {
                    m_consumed += result.count;
                }
                return result;
            }
            if (m_stream->peer_closed()) {
                // 对端已关：队列可能还有数据，先排空（Read 立即返回）。
                streams::ReadResult result = m_stream->Read(data, size);
                if (result.count != 0) {
                    m_consumed += result.count;
                }
                return result;
            }
            // 本地已 Close（对端还没回 CLOSE 帧）：必须直接返回 EOF。否则
            // 读协程会一直轮询到对端回 CLOSE——对端不会回（它只置位 m_eof
            // 不发帧），fiber 与整条连接一起永久泄漏（实测每轮压测 +73 MB
            // 且第 5 轮起 503）。
            if (m_local_closed.load(std::memory_order_acquire)) {
                return {0, streams::IoEof()};
            }
            FiberRuntime::Sleep(kPollMs);
        }
    }

    streams::WriteResult Write(const char* data, std::size_t size) override {
        if (!m_stream) {
            return {0, NewError("tunnel: null stream")};
        }
        return m_stream->Write(data, size);
    }

    ErrorPtr Close() override {
        m_local_closed.store(true, std::memory_order_release);
        if (m_stream) {
            return m_stream->Close();
        }
        return nullptr;
    }

    int NativeFd() const noexcept override { return -1; }

    /// 轮询间隔（毫秒）。1 ms 是延迟与 CPU 的折中：mux 层没有「数据到达」
    /// 回调（mux.cpp 不在本次改动范围），等待方只能定时轮询 `bytes_in()`。
    static constexpr int kPollMs = 1;

private:
    MuxStream::Ptr m_stream;
    std::uint64_t m_consumed = 0;
    /// 本地是否已 Close（由另一个方向的协程调用，必须原子）。
    std::atomic<bool> m_local_closed{false};
};

#if !defined(_WIN32)

/// @brief 解析 `host:port` 到 sockaddr（IPv4 / IPv6 均可）。
inline bool ResolveEndpoint(const std::string& host, std::uint16_t port,
                            sockaddr_storage* storage, socklen_t* length) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string service = std::to_string(port);
    if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &result) != 0 ||
        result == nullptr) {
        return false;
    }
    std::memcpy(storage, result->ai_addr, result->ai_addrlen);
    *length = static_cast<socklen_t>(result->ai_addrlen);
    ::freeaddrinfo(result);
    return true;
}

/**
 * @brief 协程感知的 `TcpConn::Dial`：非阻塞 connect + `WaitFd()`。
 *
 * @details 为什么不能直接用 `TcpConn::Dial`：它内部 `PollFd(POLLOUT)` 是
 *          **阻塞 poll**。本地服务的 accept 队列（backlog）满时，一次
 *          connect 可能在 worker 上卡数秒；压测中 4 条 worker 全被这种
 *          connect 堵死，1000 并发成功率从 100% 掉到 0.1%（实测）。
 *
 * @note `getaddrinfo` 对域名可能阻塞（IP 字面量不会）；本地目标通常是
 *       回环地址或 IP，可接受。
 */
inline TcpConn::Ptr FiberDial(const std::string& host, std::uint16_t port,
                              int timeout_ms, std::string* err) {
    if (!FiberRuntime::InFiber()) {
        return TcpConn::Dial(host, port, timeout_ms, err);
    }
    sockaddr_storage storage{};
    socklen_t storage_length = 0;
    if (!ResolveEndpoint(host, port, &storage, &storage_length)) {
        if (err != nullptr) {
            *err = "resolve " + host + ":" + std::to_string(port);
        }
        return nullptr;
    }
    const SocketHandle fd =
        platform::CreateSocket(storage.ss_family, SOCK_STREAM, 0);
    if (!IsValidSocket(fd)) {
        if (err != nullptr) {
            *err = "socket: " + std::to_string(errno);
        }
        return nullptr;
    }
    if (!platform::SetNonBlockingSocket(fd)) {
        if (err != nullptr) {
            *err = "nonblocking: " + std::to_string(errno);
        }
        platform::CloseSocket(fd);
        return nullptr;
    }
    const int connect_rc =
        ::connect(ToNative(fd), reinterpret_cast<const sockaddr*>(&storage),
                  storage_length);
    if (connect_rc != 0 && errno != EINPROGRESS && errno != EAGAIN) {
        if (err != nullptr) {
            *err = "connect " + host + ":" + std::to_string(port) + ": " +
                   std::to_string(errno);
        }
        platform::CloseSocket(fd);
        return nullptr;
    }
    if (connect_rc != 0) {
        const int waited = FiberRuntime::WaitFd(fd, POLLOUT, timeout_ms);
        if (waited != 0) {
            if (err != nullptr) {
                *err = waited == ETIMEDOUT
                           ? "connect timeout " + host + ":" +
                                 std::to_string(port)
                           : "connect poll: " + std::to_string(waited);
            }
            platform::CloseSocket(fd);
            return nullptr;
        }
        int pending = 0;
        if (!platform::GetSocketOptionInt(fd, SOL_SOCKET, SO_ERROR, &pending) ||
            pending != 0) {
            if (err != nullptr) {
                *err = "connect " + host + ":" + std::to_string(port) + ": " +
                       std::to_string(pending);
            }
            platform::CloseSocket(fd);
            return nullptr;
        }
    }
    return TcpConn::FromFd(fd);
}

#else  // _WIN32

/// Windows：协程模式不启用（FiberRuntime 退化为线程），直接用阻塞 Dial。
inline TcpConn::Ptr FiberDial(const std::string& host, std::uint16_t port,
                              int timeout_ms, std::string* err) {
    return TcpConn::Dial(host, port, timeout_ms, err);
}

#endif  // _WIN32

/**
 * @brief 协程版双向中继（语义对齐 `relay::RelayPipe` 的 HTTP 子集）。
 *
 * @details 两条协程各跑一个方向：读 → 写；读端 EOF/出错时关闭目的端
 *          （与 `EofClosingStream` 的收尾语义一致，Close 幂等）。主协程跑
 *          反方向，另一条由 `runtime.Spawn()` 投递到别的 worker，避免两条
 *          方向争用同一条线程的 CPU。
 *
 * @return 两个方向都正常 EOF 返回 true；任方向读写失败返回 false。
 */
inline bool FiberRelay(FiberRuntime& runtime, relay::Stream* a,
                       relay::Stream* b, std::size_t copy_buf,
                       int /*write_timeout_ms*/) {
    if (a == nullptr || b == nullptr || !runtime.started()) {
        return false;
    }
    struct State {
        std::atomic<int> pending{2};
        std::atomic<bool> failed{false};
    };
    auto state = std::make_shared<State>();
    std::vector<char> buffer_a(copy_buf);
    std::vector<char> buffer_b(copy_buf);

    const auto pump = [](relay::Stream* src, relay::Stream* dst, char* buffer,
                         std::size_t capacity,
                         const std::shared_ptr<State>& st) {
        for (;;) {
            const streams::ReadResult read = src->Read(buffer, capacity);
            if (read.count == 0) {
                break;
            }
            const streams::WriteResult write = dst->Write(buffer, read.count);
            if (write.count != read.count) {
                st->failed.store(true, std::memory_order_relaxed);
                break;
            }
        }
        (void)dst->Close();
        st->pending.fetch_sub(1, std::memory_order_acq_rel);
    };

    relay::Stream* a_ptr = a;
    relay::Stream* b_ptr = b;
    char* buffer_a_ptr = buffer_a.data();
    char* buffer_b_ptr = buffer_b.data();
    const std::size_t capacity = copy_buf;
    const std::shared_ptr<State> shared = state;
    if (!runtime.Spawn([a_ptr, b_ptr, buffer_a_ptr, capacity, shared, pump] {
            pump(a_ptr, b_ptr, buffer_a_ptr, capacity, shared);
        })) {
        return false;
    }
    pump(b_ptr, a_ptr, buffer_b_ptr, capacity, shared);
    // 等待另一方向收尾：1→16 ms 指数退避。固定 1 ms 轮询会让 1000 条并发
    // 连接每秒产生百万次定时唤醒（4 条 worker 直接跑满），退避后空闲等待
    // 的成本趋近于 0，而典型连接只多等 1–2 轮。
    int wait_ms = 1;
    while (shared->pending.load(std::memory_order_acquire) > 0) {
        if (!runtime.started()) {
            break;
        }
        FiberRuntime::Sleep(wait_ms);
        wait_ms = std::min(16, wait_ms * 2);
    }
    return !shared->failed.load(std::memory_order_relaxed);
}

}  // namespace detail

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

    /// 内部运维端点是否要求 `X-Tunnel-Metrics-Token`（配置了 metrics_token）。
    bool metrics_auth_required() const noexcept {
        return !m_config.metrics_token.empty();
    }

    /// 服务启动至今的毫秒数；未启动返回 0（`/__tunnel__/status` 的 uptime）。
    std::int64_t uptime_ms() const noexcept;

    /// 当前活跃流总数（所有隧道的 mux 流 + raw 流）。
    std::size_t active_streams() const;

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
    /// 生成 `/__tunnel__/metrics` 的 Prometheus 文本（只含 tunnel 指标）。
    std::string BuildMetricsText() const;
    /**
     * @brief 处理 `/__tunnel__` 保留前缀：鉴权 → metrics/status → 404。
     *
     * @param conn   [in] 公网连接；仅借用，响应写完后由本函数 `Shutdown()`。
     * @param method [in] HTTP 方法；只接受 GET/HEAD。
     * @param path   [in] 已去掉查询串的路径。
     * @param token  [in] 请求头 `X-Tunnel-Metrics-Token` 的值（无则为空）。
     *
     * ## 定位
     * 公网端口上唯一不经过租户路由的入口。必须在按路径前缀/子域名分发
     * **之前**调用：否则名为 `__tunnel__` 的租户（若将来放宽字符集）会
     * 劫持运维端点。
     */
    void HandleInternal(const TcpConn::Ptr& conn, const std::string& method,
                        const std::string& path, const std::string& token);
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

    /// 数据面协程调度器（T-04）。
    ///
    /// @details 非 TLS 时 `Start()` 创建固定数量的 worker，公网连接与每条
    ///          流的两个方向都跑协程：线程数不再随并发增长。TLS 连接（fd
    ///          上是密文，`SSL_read` 不能协程化）与 Windows 构建自动退回
    ///          「每连接一线程」的旧模式。
    std::unique_ptr<detail::FiberRuntime> m_fiber_runtime;
    /// 是否启用协程模式（非 TLS 且运行时启动成功）。
    bool m_fiber_mode = false;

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
    /// 启动时刻（steady 时钟毫秒；0 = 未启动）。`status` 的 uptime 来源。
    std::atomic<std::int64_t> m_started_ms{0};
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
    /// 因单隧道并发流上限被拒的流（mux 预检 + raw 原子抢槽，合计）。
    go2cpp::metrics::Counter* m_metric_streams_rejected = nullptr;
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
