/**
 * @file main.cpp
 * @brief Go2Cpp 基座能力演示服务（H59）：独立于 douyin 的 GMP + DebugServer demo。
 *
 * ## 这个程序证明什么
 *
 * 一个进程里同时存在三层可观测的基座能力，且**不依赖任何业务模块**：
 *
 * 1. **GMP 调度器**：`IOManager` 内部的 `Scheduler` 配置 4 个 P、4 个常驻
 *    worker；HTTP 接入、业务处理、`/spawn` 发出的子 Fiber 全部跑在 G 上；
 * 2. **Hook 协作式阻塞**：`/park` 与 `/hold` 里的 `std::this_thread::sleep_for`
 *    被 hook 拦截为 `nanosleep -> IOManager::WaitFor -> Fiber park`，不占住 M；
 * 3. **DebugServer 只读探针**：`RegisterScheduler` / `RegisterIOManager` /
 *    `RegisterMutex` 把运行中的对象暴露到 `127.0.0.1:<debug 端口>` 的
 *    `/debug/{scheduler,sync,fibers,resources,events,dump}`。
 *
 * ## 端点
 *
 * | 路径 | 作用 |
 * |---|---|
 * | `GET /` | 纯文本自描述（服务名/端点/端口/基座/实时调度器状态） |
 * | `GET /healthz` | 存活探针（JSON，含 pid/uptime/fiber id） |
 * | `GET /work?n=100000` | 当前 Fiber 内做 n 次浮点累加，返回纳秒/毫秒耗时 |
 * | `GET /park?ms=50` | `sleep_for` 触发 hook park/wake，返回实际睡眠与线程迁移 |
 * | `GET /spawn?n=100&work=100000` | 起 n 个 Fiber 各做 work 次累加，WaitGroup 汇合 |
 * | `GET /hold?ms=20&contenders=2` | 持 `sync::Mutex` 睡眠，并让竞争者 park 在锁上 |
 *
 * ## 端口
 *
 * - 业务 HTTP：`0.0.0.0:30200`（常量 `kHttpPort`，可用 `--port` 覆盖）；
 * - Debug HTTP：`DebugServer::DefaultHttpPort()`（默认 39101；启动命令用
 *   `GO2CPP_DEBUG_HTTP_PORT=30201` 显式指定，绝不占用 douyin 的 39115）。
 *
 * ## 生命周期
 *
 * 主线程只做「装路由 + 起 accept Fiber + 等 SIGINT/SIGTERM」；收到信号后
 * 先停 DebugServer、再 `IOManager::Shutdown()`（会取消仍在 park 的 Fiber）。
 */

#include "go2cpp/debug/debug_server.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/io.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <sys/syscall.h>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;

namespace http = go2cpp::http;
namespace debug = go2cpp::debug;

/// 业务 HTTP 端口：与 douyin(30080)、douyin debug(39115) 完全隔离。
constexpr std::uint16_t kHttpPort = 30200;
/// 单次 `/work` 的迭代上限：防止误传 n=1e18 把连接挂死（Release 下 ~20ms/1e6）。
constexpr std::uint64_t kMaxWorkIterations = 20'000'000ULL;
/// `/spawn` 单次可创建的 Fiber 上限（防止把调度器队列打爆）。
constexpr std::uint64_t kMaxSpawnFibers = 10'000ULL;
/// `/spawn` 每个 Fiber 的默认工作量，与 `/work?n=100000` 等量。
constexpr std::uint64_t kSpawnWorkDefault = 100'000ULL;

/// 请求停止标志；信号处理器只做 store（async-signal-safe）。
std::atomic<bool> g_stop{false};
/// 进程启动时刻（steady），用于 uptime。
std::atomic<std::uint64_t> g_started_ns{0};
/// 已处理 HTTP 请求计数（仅展示用，relaxed 足够）。
std::atomic<std::uint64_t> g_requests{0};
/// 全局对象指针：handler 只读访问，生命周期覆盖整个进程。
go2cpp::io::IOManager* g_io = nullptr;
go2cpp::Scheduler* g_scheduler = nullptr;
/// `/hold` 演示用互斥锁；必须活到 DebugServer 停止之后（进程级静态对象）。
go2cpp::sync::Mutex g_hold_mutex;

/// @brief 信号处理器：只置停止位，不做任何可能阻塞/分配的动作。
void OnSignal(int /*signal*/) { g_stop.store(true, std::memory_order_release); }

/// @brief 单调时钟纳秒。
std::uint64_t NowNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/// @brief 当前 G 的 id（不在 Fiber 上返回 0）。
std::uint64_t CurrentGId() {
    const auto task = go2cpp::Scheduler::current_task();
    return task ? static_cast<std::uint64_t>(task->id()) : 0ULL;
}

/// @brief 当前 OS 线程 id（Linux TID）；用于展示 G 是否跨 M 迁移。
long CurrentOsTid() noexcept {
    return static_cast<long>(::syscall(SYS_gettid));
}

/// @brief 从 query 串里取一个无符号参数并夹到 [lo, hi]。
/// @details 只接受纯十进制；缺省/非法/空值都回落到 fallback（同样夹紧）。
///          不引入 URL 解码——本 demo 的参数全部是数字。
std::uint64_t QueryU64(const std::string& query, std::string_view key,
                       std::uint64_t fallback, std::uint64_t lo,
                       std::uint64_t hi) {
    const auto clamp = [lo, hi](std::uint64_t value) {
        return std::min(std::max(value, lo), hi);
    };
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::size_t end = amp == std::string::npos ? query.size() : amp;
        const std::string_view pair(query.data() + pos, end - pos);
        const std::size_t eq = pair.find('=');
        const std::string_view name = pair.substr(0, eq);
        if (name == key && eq != std::string_view::npos) {
            std::uint64_t value = 0;
            std::size_t i = eq + 1;
            bool has_digit = false;
            for (; i < pair.size() && pair[i] >= '0' && pair[i] <= '9'; ++i) {
                // 10^19 以内不会溢出；超长数字直接饱和，避免 UB。
                if (value > (UINT64_MAX - 9ULL) / 10ULL) {
                    value = UINT64_MAX;
                    break;
                }
                value = value * 10ULL + static_cast<std::uint64_t>(pair[i] - '0');
                has_digit = true;
            }
            if (has_digit) {
                return clamp(value);
            }
        }
        if (amp == std::string::npos) {
            break;
        }
        pos = amp + 1;
    }
    return clamp(fallback);
}

/// @brief 构造 JSON 响应（统一 Content-Type / 不缓存）。
http::Response JsonResponse(std::string body,
                            http::Status status = http::Status::OK) {
    http::Response response;
    response.status = status;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

/// @brief 调度器实时摘要（每个响应都带，便于面试时对照 debug 端点）。
std::string SchedulerFields() {
    std::string out = "\"scheduler\":{\"processor_count\":";
    out += std::to_string(g_scheduler != nullptr ? g_scheduler->processor_count() : 0);
    out += ",\"worker_count\":";
    out += std::to_string(g_scheduler != nullptr ? g_scheduler->worker_count() : 0);
    out += ",\"running\":";
    out += (g_scheduler != nullptr && g_scheduler->is_running()) ? "true" : "false";
    out += "}";
    return out;
}

/// @brief 当前请求的 Fiber 身份摘要。
std::string FiberFields() {
    std::string out = "\"fiber_id\":";
    out += std::to_string(CurrentGId());
    out += ",\"os_tid\":";
    out += std::to_string(CurrentOsTid());
    return out;
}

/// @brief CPU 忙循环：n 次依赖链浮点乘加（结果被返回，不会被优化掉）。
/// @details 刻意 noinline：防止编译器把它与 handler 的计时/序列化合并，
///          也保证不同编译单元看到的迭代次数一致。依赖链（每步依赖上一步）
///          使 CPU 无法向量化，适合作为「单 Fiber 的纯 CPU 工作量」标尺。
__attribute__((noinline)) double BusyAccumulate(std::uint64_t iterations) {
    double accumulator = 0.125;
    constexpr double kScale = 1.0000000001;
    constexpr double kBias = 1e-12;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        accumulator = accumulator * kScale + kBias;
    }
    return accumulator;
}

/// @brief `GET /`：纯文本自描述（服务名、端口、端点表、基座实时状态）。
http::Response HandleRoot(const http::Request& /*request*/) {
    const std::uint64_t started = g_started_ns.load(std::memory_order_relaxed);
    const std::uint64_t uptime_ms = started == 0U ? 0ULL : (NowNs() - started) / 1'000'000ULL;
    const auto& server = debug::DebugServer::Instance();
    std::string text;
    text += "Go2Cpp GMP Demo Service (independent, no douyin dependency)\n";
    text += "===========================================================\n";
    text += "service      : gmp-demo\n";
    text += "pid          : " + std::to_string(static_cast<long>(::getpid())) + "\n";
    text += "uptime_ms    : " + std::to_string(uptime_ms) + "\n";
    text += "build        : " __DATE__ " " __TIME__ "\n";
    text += "base         : Go2Cpp runtime (feat/isolated) -- scheduler + hook + debug\n";
    text += "http         : http://0.0.0.0:" + std::to_string(kHttpPort) + "\n";
    text += "debug_http   : http://127.0.0.1:" +
            std::to_string(static_cast<unsigned>(server.http_port())) +
            " (DebugServer::DefaultHttpPort)\n";
    text += "scheduler    : P=" +
            std::to_string(g_scheduler != nullptr ? g_scheduler->processor_count() : 0) +
            ", workers=" +
            std::to_string(g_scheduler != nullptr ? g_scheduler->worker_count() : 0) +
            ", running=" +
            ((g_scheduler != nullptr && g_scheduler->is_running()) ? "true" : "false") +
            "\n";
    text += "hooks        : nanosleep/usleep/clock_nanosleep -> Fiber park\n";
    text += "debug_dump   : " +
            std::string(debug::DebugServer::Instance().running() ? "running" : "stopped") +
            "\n\n";
    text += "Business endpoints\n";
    text += "------------------\n";
    text += "GET /                       this text\n";
    text += "GET /healthz                liveness probe (JSON)\n";
    text += "GET /work?n=100000          CPU-bound float accumulation in current Fiber\n";
    text += "GET /park?ms=50             std::this_thread::sleep_for -> hook park/wake\n";
    text += "GET /spawn?n=100&work=100000  start n Fibers, WaitGroup join, report total\n";
    text += "GET /hold?ms=20&contenders=2  sleep while holding sync::Mutex (contenders park)\n\n";
    text += "Debug endpoints (127.0.0.1:" +
            std::to_string(static_cast<unsigned>(server.http_port())) + ")\n";
    text += "-----------------------------------------------------------\n";
    text += "GET /debug/scheduler        M/P/G snapshot + runqueue + tasks(G list)\n";
    text += "GET /debug/sync             registered sync primitives (primitives>=1)\n";
    text += "GET /debug/fibers           DebugRegistry fibers + scheduler summary\n";
    text += "GET /debug/resources        process/thread/stack/event-ring stats\n";
    text += "GET /debug/events?limit=64  scheduler event ring\n";
    text += "GET /debug/dump             aggregated dump (all components)\n\n";
    text += "Notes\n";
    text += "-----\n";
    text += "* /work and /spawn are CPU-bound inside Fibers: n iterations of a dependent\n";
    text += "  double multiply-add chain (no vectorization, result observed).\n";
    text += "* /park and /hold show hook-based cooperative blocking: the OS thread is\n";
    text += "  released to other Gs while the Fiber is parked (see fiber_id/os_tid).\n";
    text += "* /hold holds a sync::Mutex across a park; contenders wait FIFO on it and\n";
    text += "  are visible through /debug/sync while the request is in flight.\n";
    text += "* This service never touches douyin, MediaMTX, port 30080 or 39115.\n";

    http::Response response;
    response.status = http::Status::OK;
    response.header.set("Content-Type", "text/plain; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(text);
    return response;
}

/// @brief `GET /healthz`：存活探针，返回 pid/uptime/当前 Fiber。
http::Response HandleHealthz(const http::Request& /*request*/) {
    const std::uint64_t started = g_started_ns.load(std::memory_order_relaxed);
    const std::uint64_t uptime_ms =
        started == 0U ? 0ULL : (NowNs() - started) / 1'000'000ULL;
    std::string body = "{\"status\":\"ok\",\"service\":\"gmp-demo\",\"pid\":";
    body += std::to_string(static_cast<long>(::getpid()));
    body += ",\"uptime_ms\":";
    body += std::to_string(uptime_ms);
    body += ",\"requests_total\":";
    body += std::to_string(g_requests.load(std::memory_order_relaxed));
    body += "," + FiberFields();
    body += "," + SchedulerFields();
    body += "}";
    return JsonResponse(std::move(body));
}

/// @brief `GET /work?n=N`：当前 Fiber 内做 N 次浮点累加并报告耗时。
http::Response HandleWork(const http::Request& request) {
    const std::uint64_t n =
        QueryU64(request.query(), "n", 100'000ULL, 0ULL, kMaxWorkIterations);
    const std::uint64_t fiber = CurrentGId();
    const long tid = CurrentOsTid();
    const std::uint64_t t0 = NowNs();
    const double sum = BusyAccumulate(n);
    const std::uint64_t t1 = NowNs();
    const std::uint64_t elapsed_ns = t1 - t0;
    const double elapsed_ms = static_cast<double>(elapsed_ns) / 1'000'000.0;
    const double ns_per_iter =
        n == 0U ? 0.0 : static_cast<double>(elapsed_ns) / static_cast<double>(n);

    char numeric[256];
    std::snprintf(numeric, sizeof(numeric),
                  "\"sum\":%.12g,\"elapsed_ns\":%llu,\"elapsed_ms\":%.3f,"
                  "\"ns_per_iter\":%.3f",
                  sum, static_cast<unsigned long long>(elapsed_ns), elapsed_ms,
                  ns_per_iter);
    std::string body = "{\"endpoint\":\"/work\",\"n\":";
    body += std::to_string(n);
    body += ",\"workload\":\"dependent double mul-add chain (no vectorization)\",";
    body += numeric;
    body += ",\"fiber_id\":" + std::to_string(fiber);
    body += ",\"os_tid\":" + std::to_string(tid);
    body += "," + SchedulerFields();
    body += "}";
    return JsonResponse(std::move(body));
}

/// @brief `GET /park?ms=M`：sleep_for 触发 hook park/wake，报告实际睡眠与线程。
http::Response HandlePark(const http::Request& request) {
    const std::uint64_t ms = QueryU64(request.query(), "ms", 50ULL, 0ULL, 5'000ULL);
    const std::uint64_t fiber = CurrentGId();
    const long tid_before = CurrentOsTid();
    const std::uint64_t t0 = NowNs();
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const std::uint64_t t1 = NowNs();
    const long tid_after = CurrentOsTid();
    const std::uint64_t elapsed_ns = t1 - t0;
    const double actual_ms = static_cast<double>(elapsed_ns) / 1'000'000.0;
    const double drift_ms = actual_ms - static_cast<double>(ms);

    char numeric[256];
    std::snprintf(numeric, sizeof(numeric),
                  "\"actual_ms\":%.3f,\"drift_ms\":%.3f,\"elapsed_ns\":%llu",
                  actual_ms, drift_ms,
                  static_cast<unsigned long long>(elapsed_ns));
    std::string body = "{\"endpoint\":\"/park\",\"requested_ms\":";
    body += std::to_string(ms);
    body += ",\"sleep_call\":\"std::this_thread::sleep_for\",";
    body += "\"hook\":\"nanosleep -> IOManager::WaitFor -> Fiber park (M released)\",";
    body += numeric;
    body += ",\"fiber_id\":" + std::to_string(fiber);
    body += ",\"os_tid_before\":" + std::to_string(tid_before);
    body += ",\"os_tid_after\":" + std::to_string(tid_after);
    body += ",\"migrated\":";
    body += (tid_before != tid_after) ? "true" : "false";
    body += "," + SchedulerFields();
    body += "}";
    return JsonResponse(std::move(body));
}

/// @brief `GET /spawn?n=N&work=W`：起 N 个 Fiber 各做 W 次累加，WaitGroup 等待。
/// @details 这是最直接的 GMP 证据：N 个 G 分布到 4 个 P/worker 上并行跑，
///          调用方 Fiber 在 `WaitGroup::Wait()` 上 park，直到全部完成。
http::Response HandleSpawn(const http::Request& request) {
    const std::uint64_t fibers = QueryU64(request.query(), "n", 100ULL, 1ULL,
                                          kMaxSpawnFibers);
    const std::uint64_t work = QueryU64(request.query(), "work", kSpawnWorkDefault,
                                        0ULL, 1'000'000ULL);
    const std::uint64_t caller_fiber = CurrentGId();
    const long caller_tid = CurrentOsTid();

    go2cpp::sync::WaitGroup wait_group;
    wait_group.Add(static_cast<std::int64_t>(fibers));
    std::atomic<std::uint64_t> completed{0};
    std::atomic<std::uint64_t> checksum{0};
    std::mutex ids_mutex;
    std::vector<std::uint64_t> ids;
    ids.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(fibers, 8ULL)));

    const std::uint64_t t0 = NowNs();
    for (std::uint64_t i = 0; i < fibers; ++i) {
        g_io->Go([&wait_group, &completed, &checksum, &ids_mutex, &ids, work] {
            {
                std::lock_guard<std::mutex> lock(ids_mutex);
                if (ids.size() < 8U) {
                    ids.push_back(CurrentGId());
                }
            }
            const double sum = BusyAccumulate(work);
            // 用 atomic 累加保证结果可见，防止整个任务被优化成空调用。
            completed.fetch_add(1U, std::memory_order_relaxed);
            // 把浮点结果折算进 atomic：防止 noinline 调用的返回值被 DCE 掉，
            // 导致 /spawn 变成「空循环」而耗时失真。
            checksum.fetch_add(static_cast<std::uint64_t>(sum * 1e12),
                               std::memory_order_relaxed);
            wait_group.Done();
        });
    }
    const bool joined = wait_group.Wait();
    const std::uint64_t t1 = NowNs();
    const std::uint64_t elapsed_ns = t1 - t0;
    const double elapsed_ms = static_cast<double>(elapsed_ns) / 1'000'000.0;

    std::string id_list;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0U) {
            id_list += ",";
        }
        id_list += std::to_string(ids[i]);
    }
    char numeric[256];
    std::snprintf(numeric, sizeof(numeric),
                  "\"elapsed_ns\":%llu,\"elapsed_ms\":%.3f,\"fibers_per_sec\":%.1f",
                  static_cast<unsigned long long>(elapsed_ns), elapsed_ms,
                  elapsed_ms > 0.0 ? static_cast<double>(fibers) * 1000.0 / elapsed_ms
                                   : 0.0);

    std::string body = "{\"endpoint\":\"/spawn\",\"fibers\":";
    body += std::to_string(fibers);
    body += ",\"work_per_fiber\":";
    body += std::to_string(work);
    body += ",\"total_iterations\":";
    body += std::to_string(fibers * work);
    body += ",";
    body += numeric;
    body += ",\"wait_group_joined\":";
    body += joined ? "true" : "false";
    body += ",\"completed_fibers\":";
    body += std::to_string(completed.load(std::memory_order_relaxed));
    body += ",\"checksum\":";
    body += std::to_string(checksum.load(std::memory_order_relaxed));
    body += ",\"fiber_ids_sample\":[" + id_list + "]";
    body += ",\"caller_fiber_id\":" + std::to_string(caller_fiber);
    body += ",\"caller_os_tid\":" + std::to_string(caller_tid);
    body += "," + SchedulerFields();
    body += "}";
    return JsonResponse(std::move(body));
}

/// @brief `GET /hold?ms=M&contenders=K`：持 `sync::Mutex` 睡眠，K 个 Fiber 竞争。
/// @details 主 Fiber 先拿锁，再启动 K 个竞争 Fiber（它们会在 `Lock()` 上 park），
///          然后在**持锁**状态下 sleep（hook 又 park 主 Fiber）。解锁时 FIFO
///          交接给等待者。整个过程锁对象注册在 DebugServer，`/debug/sync`
///          的 `primitives` 不再为 0，且能持续看到 `demo-hold` 的 owner/waiters。
http::Response HandleHold(const http::Request& request) {
    const std::uint64_t ms = QueryU64(request.query(), "ms", 20ULL, 0ULL, 2'000ULL);
    const std::uint64_t contenders =
        QueryU64(request.query(), "contenders", 2ULL, 0ULL, 8ULL);
    const std::uint64_t fiber = CurrentGId();

    const std::uint64_t t_lock_start = NowNs();
    g_hold_mutex.Lock();
    const std::uint64_t t_locked = NowNs();

    go2cpp::sync::WaitGroup wait_group;
    wait_group.Add(static_cast<std::int64_t>(contenders));
    std::atomic<std::uint64_t> contenders_started{0};
    for (std::uint64_t i = 0; i < contenders; ++i) {
        g_io->Go([&wait_group, &contenders_started] {
            contenders_started.fetch_add(1U, std::memory_order_relaxed);
            g_hold_mutex.Lock();
            g_hold_mutex.Unlock();
            wait_group.Done();
        });
    }
    // 持锁 park 一次，给竞争者时间进入 Mutex 慢路径（它们会 park 在锁上）。
    std::this_thread::sleep_for(2ms);

    const std::uint64_t t_sleep_start = NowNs();
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const std::uint64_t t_sleep_end = NowNs();
    g_hold_mutex.Unlock();
    const std::uint64_t t_unlocked = NowNs();
    const bool joined = wait_group.Wait();
    const std::uint64_t t_done = NowNs();

    const double hold_ms = static_cast<double>(t_sleep_end - t_locked) / 1'000'000.0;
    const double actual_sleep_ms =
        static_cast<double>(t_sleep_end - t_sleep_start) / 1'000'000.0;
    const double lock_acquire_ms =
        static_cast<double>(t_locked - t_lock_start) / 1'000'000.0;
    const double contenders_drain_ms =
        static_cast<double>(t_done - t_unlocked) / 1'000'000.0;

    char numeric[320];
    std::snprintf(numeric, sizeof(numeric),
                  "\"actual_sleep_ms\":%.3f,\"lock_hold_ms\":%.3f,"
                  "\"lock_acquire_ms\":%.3f,\"contenders_drain_ms\":%.3f",
                  actual_sleep_ms, hold_ms, lock_acquire_ms, contenders_drain_ms);
    std::string body = "{\"endpoint\":\"/hold\",\"requested_ms\":";
    body += std::to_string(ms);
    body += ",\"contenders\":";
    body += std::to_string(contenders);
    body += ",\"contenders_started\":";
    body += std::to_string(contenders_started.load(std::memory_order_relaxed));
    body += ",";
    body += numeric;
    body += ",\"mutex\":\"demo-hold\"";
    body += ",\"mutex_registered\":true";
    body += ",\"wait_group_joined\":";
    body += joined ? "true" : "false";
    body += ",\"fiber_id\":" + std::to_string(fiber);
    body += "," + SchedulerFields();
    body += "}";
    return JsonResponse(std::move(body));
}

/// @brief 404 fallback：返回可用端点清单（保持 JSON 便于脚本判断）。
http::Response HandleNotFound(const http::Request& request) {
    std::string body =
        "{\"ok\":false,\"error\":\"not-found\",\"path\":\"" + request.path() + "\",";
    body += "\"endpoints\":[\"/\",\"/healthz\",\"/work?n=100000\",\"/park?ms=50\","
            "\"/spawn?n=100&work=100000\",\"/hold?ms=20&contenders=2\"]}";
    return JsonResponse(std::move(body), http::Status::NotFound);
}

/// @brief 业务 HTTP 的 listener + Server；listener 必须由 accept Fiber 复用。
struct HttpBundle {
    go2cpp::net::Socket::Ptr listener;
    std::shared_ptr<http::Server> server;
};

/// @brief 起监听 + 注册路由；listener 失败返回空 bundle。
HttpBundle BuildHttpServer(std::uint16_t port) {
    const auto listener = go2cpp::net::ListenTCP("0.0.0.0", port);
    if (!listener) {
        std::fprintf(stderr, "[gmp-demo] ListenTCP(0.0.0.0:%u) failed\n",
                     static_cast<unsigned>(port));
        return {};
    }
    auto server = std::make_shared<http::Server>(listener);
    server->route(http::Method::Get, "/", HandleRoot);
    server->route(http::Method::Get, "/healthz", HandleHealthz);
    server->route(http::Method::Get, "/work", HandleWork);
    server->route(http::Method::Get, "/park", HandlePark);
    server->route(http::Method::Get, "/spawn", HandleSpawn);
    server->route(http::Method::Get, "/hold", HandleHold);
    server->set_fallback(HandleNotFound);
    return HttpBundle{listener, std::move(server)};
}

}  // namespace

int main(int argc, char** argv) {
    using namespace std::chrono_literals;

    std::uint16_t http_port = kHttpPort;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0) {
            const long value = std::strtol(argv[i + 1], nullptr, 10);
            if (value > 0 && value <= 65535) {
                http_port = static_cast<std::uint16_t>(value);
            }
        }
    }

    // SIGINT/SIGTERM：优雅退出；SIGPIPE：客户端断开不应杀进程。
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    std::signal(SIGPIPE, SIG_IGN);
    g_started_ns.store(NowNs(), std::memory_order_relaxed);

    // step1: 起 IOManager（内部 Scheduler + epoll 线程）。P 数 4，常驻 worker 4。
    go2cpp::SchedulerConfig config;
    config.processor_count = 4;
    config.enable_sysmon = true;
    go2cpp::io::IOManager io(config);
    if (!io.Start()) {
        std::fprintf(stderr, "[gmp-demo] IOManager::Start() failed\n");
        return 1;
    }
    g_io = &io;
    g_scheduler = &io.scheduler();
    std::fprintf(stderr,
                 "[gmp-demo] scheduler started: P=%zu workers=%zu\n",
                 g_scheduler->processor_count(), g_scheduler->worker_count());

    // step2: 把运行中的对象挂到 DebugServer（只读 provider，不拥有对象）。
    const bool scheduler_registered =
        debug::RegisterScheduler("demo", io.scheduler());
    const bool io_registered = debug::RegisterIOManager("demo-io", io);
    const bool mutex_registered = debug::RegisterMutex("demo-hold", g_hold_mutex);
    auto& debug_server = debug::DebugServer::Instance();
    const bool debug_started = debug_server.Start();
    const std::uint16_t debug_port = debug_server.http_port();
    std::fprintf(stderr,
                 "[gmp-demo] debug: registered scheduler=%d io=%d mutex=%d; "
                 "socket_started=%d http_port=%u running=%d\n",
                 scheduler_registered ? 1 : 0, io_registered ? 1 : 0,
                 mutex_registered ? 1 : 0, debug_started ? 1 : 0,
                 static_cast<unsigned>(debug_port),
                 debug_server.http_running() ? 1 : 0);
    if (!debug_started) {
        std::fprintf(stderr, "[gmp-demo] debug server not started: %s\n",
                     debug_server.last_error().c_str());
    } else if (debug_port == 39115U) {
        std::fprintf(stderr,
                     "[gmp-demo] FATAL: debug http port collides with douyin 39115\n");
        debug_server.Stop();
        io.Shutdown();
        return 1;
    }

    // step3: 业务 HTTP（30200）。listener 由 accept Fiber 与 Server 共享持有。
    HttpBundle bundle = BuildHttpServer(http_port);
    if (!bundle.server) {
        debug_server.Stop();
        io.Shutdown();
        return 1;
    }

    // step4: accept 循环跑在 Fiber 上；每个连接再开一个 Fiber（一连接一 G）。
    io.Go([&io, listener = bundle.listener, server = bundle.server] {
        while (!g_stop.load(std::memory_order_acquire)) {
            auto connection = listener->accept(std::chrono::milliseconds(200));
            if (!connection) {
                continue;
            }
            io.Go([server, connection = std::move(connection)]() mutable {
                server->serve_connection(std::move(connection), 100);
            });
        }
    });

    std::fprintf(stderr,
                 "[gmp-demo] http listening on 0.0.0.0:%u\n",
                 static_cast<unsigned>(http_port));
    std::fprintf(stderr, "[gmp-demo] ready (pid=%ld)\n",
                 static_cast<long>(::getpid()));
    std::fflush(stderr);

    // step5: 主线程等待信号；业务全部在 Fiber 上运行。
    while (!g_stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(100ms);
    }

    std::fprintf(stderr, "[gmp-demo] shutting down...\n");
    debug_server.Stop();
    io.Shutdown();
    std::fprintf(stderr, "[gmp-demo] stopped\n");
    return 0;
}
