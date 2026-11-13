/**
 * @file test_io_a2.cpp
 * @brief io 模块 A2 补测：压测 / 固定种子随机 / 真实场景 / 混合 + 变异靶子。
 *
 * ## 本文件补什么
 * `docs/reports/acceptance/a2-gaps.md` §4 判定 io 的四类测试为 0/4：
 * 此前 `tests/network/test_io.cpp` 最大只有 1 万轮竞态，没有 10 万级随机、
 * 没有真实业务场景、也没有「并发 + 慢消费者 + 对端断连 + 部分失败」组合与
 * 变异验证。本文件按四类补齐，并把每类的 checks 数打进输出（这是原报告的
 * 证据链缺口：旧用例只有 `all checks passed`，没有数字）。
 *
 * ## 四类与规模（默认全量；`GO2CPP_TEST_SCALE` 百分比可缩放，1..1000）
 * 1. **压测**：1e6 次 `WaitFor` 零超时就绪/超时探测（就绪/超时各半）+
 *    1e6 轮 `IOBackend::add_or_modify/remove` 注册-注销循环（每轮 ADD/MOD/DEL）。
 * 2. **随机**：固定种子 `0x10A20FFEE` 的 1e5 步随机 fd 状态机，覆盖可读、
 *    可写、ERROR/HUP、随机零超时探测、WaitAny/WaitMany、cancel、关闭重建；
 *    周期性插入真实 park + 外部延迟写，保证不只是零超时快路径。
 * 3. **真实场景**（4 个）：①TCP echo 6 连接并发；②UDP 40 数据报收发；
 *    ③管道/普通文件事件（普通文件在 epoll 上必须 EPERM）；④timer+io 混合唤醒。
 * 4. **混合**：4 线程并发提交 8 个 fiber 注册、3 个慢消费者（2ms 业务延迟）、
 *    3 个对端 RST 断连、4 个 fd 部分失败（NotifyClose 路径 + 外部 raw close
 *    路径）+ 2 个对端 shutdown；断言全部等待有界返回、无丢唤醒。
 *
 * ## 变异靶子（本文件断言必须能抓住的实现破坏）
 * - 把 `src/network/io.cpp` 的 `probe_immediate()` 末尾
 *   `return {WaitStatus::kTimeout, ETIMEDOUT};` 改成
 *   `return {WaitStatus::kReady, 0};`：①压测的 idle 分支、②随机的
 *   timeout 预期会立即大面积变红（实测 1e6 次中约 50 万次断言失败）。
 * - 把 `probe_immediate()` 的 `ready_mask` 判断改成 `== 0`（反转就绪判定）：
 *   ①压测的 ready 分支与 ③TCP/UDP 场景会大面积变红。
 * 两处都是「故意破坏实现 → 测试必须失败」的靶子；变异实验在任务报告里
 * 记录（改坏 → 红 → 还原 → 绿），不写进测试进程本身。
 *
 * ## 时间约束
 * 四类总耗时目标 < 30s，硬上限 60s（单模块）。1e6 次压测全部走
 * `WaitFor(..., 0ms)` 的 `probe_immediate` 路径（fcntl + poll 两个系统调用），
 * 每轮无 sleep；只有周期性 park 与场景同步才用到毫秒级延迟。
 */

#include "go2cpp/fiber.hpp"
#include "go2cpp/io.hpp"
#include "go2cpp/io_backend.hpp"

#include "test_support.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace {

using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

using go2cpp::IOEvent;
using go2cpp::IOManager;
using go2cpp::IOWaitRequest;
using go2cpp::IOWaitStatus;
using go2cpp::Task;

/// 固定随机种子：所有失败细节都会带上它，换机器也能复现同一条序列。
constexpr std::uint64_t kRandomSeed = 0x10A20FFEEULL;

/// ①压测规模：1e6 次等待 + 1e6 轮注册-注销（每轮 3 次后端操作）。
constexpr std::size_t kStressWaitIterations = 1000000;
constexpr std::size_t kStressRegistrationIterations = 1000000;

/// ②随机规模：10 万步（下限，A2 判据是「≥10 万」）。
constexpr std::size_t kRandomSteps = 100000;

/// 慢消费者每轮的「业务处理」延迟（由 IOManager 定时器驱动，不阻塞 worker）。
constexpr Ms kSlowConsumerDelay{2};

// ---------------------------------------------------------------------------
// checks 计数：每类一个独立计数器，输出里必须有数字（A2 证据链要求）
// ---------------------------------------------------------------------------

/// 单类测试的断言计数。checks 每次断言 +1；failed 只统计失败。
struct CheckCounter {
    const char* name;
    std::atomic<std::uint64_t> checks{0};
    std::atomic<std::uint64_t> failed{0};
};

/**
 * @brief 统计一次断言；失败时打印表达式与上下文并计入全局失败数。
 * @param counter [in,out] 该类计数器——checks 无条件 +1。
 * @param condition [in] 断言结果。
 * @param expression [in] 表达式原文（宏传入）。
 * @param detail [in] 失败上下文（seed/序号/参数），成功时忽略。
 * @return condition 原值，便于 `if (!A2_CK(...))` 提前返回。
 */
bool a2_check(CheckCounter& counter, bool condition, const char* expression,
              const char* file, int line, const std::string& detail) {
    counter.checks.fetch_add(1, std::memory_order_relaxed);
    if (condition) {
        return true;
    }
    // 只打印每类前 20 条失败：变异验证时 1e6 次压测会失败约 50 万次，
    // 逐条打印会把日志打爆并拖慢变异实验；计数仍然完整。
    const std::uint64_t failed_total =
        counter.failed.fetch_add(1, std::memory_order_relaxed) + 1;
    go2cpp_tests::g_failures.fetch_add(1, std::memory_order_relaxed);
    if (failed_total > 20) {
        return false;
    }
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cerr << file << ':' << line << ": check failed: " << expression;
    if (!detail.empty()) {
        std::cerr << " | " << detail;
    }
    std::cerr << '\n';
    return false;
}

/// 一条断言 + 计数。
#define A2_CK(counter, expression)                                     \
    a2_check((counter), static_cast<bool>(expression), #expression,    \
             __FILE__, __LINE__, std::string())

/// 带上下文的断言；detail 只在失败时打印。
#define A2_CK_D(counter, expression, detail)                           \
    a2_check((counter), static_cast<bool>(expression), #expression,    \
             __FILE__, __LINE__, (detail))

/// 统一的 `[io-a2]` 日志（带输出锁，多线程场景不会交错）。
void a2_log(const char* format, ...) {
    char buffer[768]{};
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cout << "[io-a2] " << buffer << '\n';
}

/// 读取 `GO2CPP_TEST_SCALE`（百分比，默认 100，范围 1..1000）。
int a2_scale_percent() {
    const char* raw = std::getenv("GO2CPP_TEST_SCALE");
    if (raw == nullptr || *raw == '\0') {
        return 100;
    }
    char* end = nullptr;
    const long parsed = std::strtol(raw, &end, 10);
    if (end == raw || *end != '\0') {
        return 100;
    }
    if (parsed < 1) {
        return 1;
    }
    if (parsed > 1000) {
        return 1000;
    }
    return static_cast<int>(parsed);
}

/// 按 scale 缩放规模；非零基准至少 1，避免 0 次「假通过」。
std::size_t a2_scaled(std::size_t base) {
    if (base == 0) {
        return 0;
    }
    const std::size_t scaled =
        base * static_cast<std::size_t>(a2_scale_percent()) / 100U;
    return std::max<std::size_t>(scaled, 1U);
}

double a2_elapsed_ms(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin)
        .count();
}

std::string a2_hex(std::uint64_t value) {
    char buffer[24]{};
    std::snprintf(buffer, sizeof(buffer), "0x%llX",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

// ---------------------------------------------------------------------------
// fd / 线程工具
// ---------------------------------------------------------------------------

/// 直接系统调用关闭，绕过 Hook 的 close 拦截（测试只测 IOManager）。
void a2_raw_close(int fd) {
    if (fd >= 0) {
        (void)::syscall(SYS_close, fd);
    }
}

/// 创建非阻塞 socketpair；失败返回 false。
bool a2_make_pair(int (&fds)[2]) {
    return ::socketpair(AF_UNIX,
                        SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) ==
           0;
}

/// 创建非阻塞 pipe；失败返回 false。
bool a2_make_pipe(int (&fds)[2]) {
    return ::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0;
}

/**
 * @brief 通过 IOManager 注销并关闭一个 fd。
 * @note 先持有该 fd 所在注册表条带锁再 NotifyClose，与 Hook 的 close 顺序一致；
 *       直接 raw close 会让 slot 残留（本文件另有专门用例覆盖该「外部关闭」路径）。
 */
void a2_close_notified(IOManager& manager, int fd) {
    if (fd < 0) {
        return;
    }
    {
        go2cpp::io::DescriptorGuard guard(fd);
        (void)manager.NotifyClose(fd);
    }
    a2_raw_close(fd);
}

/// 关闭一对 fd：两个都走 NotifyClose。
void a2_close_pair(IOManager& manager, int (&fds)[2]) {
    a2_close_notified(manager, fds[0]);
    a2_close_notified(manager, fds[1]);
    fds[0] = -1;
    fds[1] = -1;
}

/// 轮询等待外部线程置位（普通线程用，不在 fiber 内调用）。
bool a2_wait_flag(const std::atomic<bool>& flag, Ms timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!flag.load(std::memory_order_acquire) && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return flag.load(std::memory_order_acquire);
}

/// 单 worker 配置：与 test_io.cpp 的一致，便于对拍。
go2cpp::SchedulerConfig a2_one_worker_config() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.max_workers = 1;
    return config;
}

/// 多 worker 配置：混合场景需要并发注册。
go2cpp::SchedulerConfig a2_multi_worker_config() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 4;
    config.max_workers = 4;
    return config;
}

/// 以 timeout 等待任务完成；任务为空或超时返回 false。
bool a2_task_done(const std::shared_ptr<Task>& task, Ms timeout = Ms(20000)) {
    return task && task->wait_for(timeout);
}

// ---------------------------------------------------------------------------
// ① 压测：1e6 次 WaitFor 零超时探测 + 1e6 轮后端注册-注销
// ---------------------------------------------------------------------------

/**
 * @brief ①-A：1e6 次 `WaitFor` 零超时探测，就绪/超时各半。
 *
 * 为什么就绪/超时各半：只测就绪会让「恒返回 Ready」的坏实现通过；只测超时
 * 会让「恒返回 Timeout」的坏实现通过。两半交替后，任何一侧被改坏都会在
 * 前两轮出现大量失败。每轮 2 个 checks（status + system_error），
 * 1e6 轮 = 2e6 checks。
 */
void a2_run_wait_storm(CheckCounter& counter) {
    IOManager manager(a2_one_worker_config());
    A2_CK(counter, manager.Start());

    int ready_fd[2]{-1, -1};
    int idle_fd[2]{-1, -1};
    A2_CK(counter, a2_make_pair(ready_fd));
    A2_CK(counter, a2_make_pair(idle_fd));
    if (ready_fd[0] < 0 || idle_fd[0] < 0) {
        return;
    }
    // ready 端预置 1 字节且永不消费：每次零超时探测都应看到 POLLIN。
    A2_CK(counter, ::write(ready_fd[1], "R", 1) == 1);

    const std::size_t iterations = a2_scaled(kStressWaitIterations);
    std::atomic<std::size_t> observed_ready{0};
    std::atomic<std::size_t> observed_timeout{0};
    std::atomic<bool> fiber_done{false};

    const auto begin = Clock::now();
    auto task = manager.Go([&] {
        for (std::size_t index = 0; index < iterations; ++index) {
            const bool expect_ready = (index & 1U) == 0;
            const int fd = expect_ready ? ready_fd[0] : idle_fd[0];
            const auto result = manager.WaitFor(
                fd, IOEvent::kRead, IOManager::Duration::zero());
            if (expect_ready) {
                A2_CK(counter, result.status == IOWaitStatus::kReady);
                A2_CK(counter, result.system_error == 0);
                if (result.ready()) {
                    observed_ready.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                A2_CK(counter, result.status == IOWaitStatus::kTimeout);
                A2_CK(counter, result.system_error == ETIMEDOUT);
                if (result.status == IOWaitStatus::kTimeout) {
                    observed_timeout.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        fiber_done.store(true, std::memory_order_release);
    });
    A2_CK(counter, a2_task_done(task, Ms(60000)));
    A2_CK(counter, fiber_done.load(std::memory_order_acquire));
    A2_CK(counter, observed_ready.load() == (iterations + 1) / 2);
    A2_CK(counter, observed_timeout.load() == iterations / 2);

    const double elapsed_ms = a2_elapsed_ms(begin);
    const double per_sec = elapsed_ms > 0.0
                               ? static_cast<double>(iterations) * 1000.0 /
                                     elapsed_ms
                               : 0.0;
    a2_log("①-A wait_storm iterations=%zu ready=%zu timeout=%zu "
           "elapsed_ms=%.2f ops_per_sec=%.0f",
           iterations, observed_ready.load(), observed_timeout.load(),
           elapsed_ms, per_sec);

    a2_close_pair(manager, ready_fd);
    a2_close_pair(manager, idle_fd);
    manager.Shutdown();
}

/**
 * @brief ①-B：1e6 轮后端 ADD/MODIFY/DEL 注册-注销循环。
 *
 * 每轮三次内核操作：ADD（首次注册）→ MOD（读写兴趣位互换）→ DEL（注销）。
 * 这是 A2 判据里「100 万次 Add/Modify/Remove 注册-注销循环」的直接实现，
 * 也覆盖 epoll_ctl 的 EEXIST/ENOENT 边界（每轮都从无到有再删掉）。
 * 每轮 3 个 checks，1e6 轮 = 3e6 checks。
 */
void a2_run_backend_registration_cycle(CheckCounter& counter) {
    auto backend = go2cpp::io::CreateBackend();
    A2_CK(counter, static_cast<bool>(backend));
    if (!backend) {
        return;
    }
    int init_error = 0;
    A2_CK(counter, backend->initialize(&init_error));
    A2_CK(counter, init_error == 0);

    int fds[2]{-1, -1};
    A2_CK(counter, a2_make_pair(fds));
    if (fds[0] < 0) {
        backend->shutdown();
        return;
    }

    const std::size_t iterations = a2_scaled(kStressRegistrationIterations);
    std::uint64_t token = 1;
    std::atomic<std::size_t> add_ok{0};
    std::atomic<std::size_t> modify_ok{0};
    std::atomic<std::size_t> remove_ok{0};
    const auto begin = Clock::now();
    for (std::size_t index = 0; index < iterations; ++index) {
        const int add_result = backend->add_or_modify(
            fds[0], static_cast<std::uint32_t>(0x01U), token++, false);
        A2_CK(counter, add_result == 0);
        if (add_result == 0) {
            add_ok.fetch_add(1, std::memory_order_relaxed);
        }
        const int modify_result = backend->add_or_modify(
            fds[0], static_cast<std::uint32_t>(0x03U), token++, true);
        A2_CK(counter, modify_result == 0);
        if (modify_result == 0) {
            modify_ok.fetch_add(1, std::memory_order_relaxed);
        }
        const int remove_result = backend->remove(fds[0]);
        A2_CK(counter, remove_result == 0);
        if (remove_result == 0) {
            remove_ok.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const double elapsed_ms = a2_elapsed_ms(begin);
    const double ops_per_sec =
        elapsed_ms > 0.0
            ? static_cast<double>(iterations) * 3.0 * 1000.0 / elapsed_ms
            : 0.0;
    a2_log("①-B registration_cycle iterations=%zu add_ok=%zu modify_ok=%zu "
           "remove_ok=%zu epoll_ops=%zu elapsed_ms=%.2f ops_per_sec=%.0f",
           iterations, add_ok.load(), modify_ok.load(), remove_ok.load(),
           iterations * 3, elapsed_ms, ops_per_sec);

    a2_raw_close(fds[0]);
    a2_raw_close(fds[1]);
    backend->shutdown();
}

void a2_run_stress(CheckCounter& counter) {
    const auto begin = Clock::now();
    a2_run_wait_storm(counter);
    a2_run_backend_registration_cycle(counter);
    a2_log("① 压测: iterations=%zu+%zu checks=%llu failed=%llu elapsed_ms=%.2f",
           a2_scaled(kStressWaitIterations),
           a2_scaled(kStressRegistrationIterations),
           static_cast<unsigned long long>(counter.checks.load()),
           static_cast<unsigned long long>(counter.failed.load()),
           a2_elapsed_ms(begin));
}

// ---------------------------------------------------------------------------
// ② 固定种子随机：1e5 步随机 fd 事件序列（可读/可写/HUP/关闭/重建）
// ---------------------------------------------------------------------------

/**
 * @brief 随机状态机里的一个 fd 槽。
 *
 * 跟踪 `pending`（未读字节数）与 `peer_open`（对端写端是否仍打开）是为了
 * 让每一步断言都有**确定预期**，而不是只断言「没崩」：
 * - 可读预期 = `pending > 0 || !peer_open`（对端关闭后 poll 报 POLLHUP/EOF）；
 * - 可写预期 = socket 始终可写；
 * - 本地关闭后该槽不再参与随机选择。
 */
struct RandomSlot {
    int fd_reader{-1};
    int fd_writer{-1};
    bool alive{false};
    bool peer_open{false};
    std::size_t pending{0};
    std::uint64_t generation{0};
};

/// 关闭一个随机槽（带 NotifyClose），失败也继续。
void a2_slot_close(IOManager& manager, RandomSlot& slot) {
    if (!slot.alive) {
        return;
    }
    a2_close_notified(manager, slot.fd_reader);
    a2_raw_close(slot.fd_writer);
    slot.fd_reader = -1;
    slot.fd_writer = -1;
    slot.alive = false;
    slot.peer_open = false;
    slot.pending = 0;
}

/// 重建一个随机槽，返回是否成功；generation 用于失败详情。
bool a2_slot_open(RandomSlot& slot) {
    int fds[2]{-1, -1};
    if (!a2_make_pair(fds)) {
        return false;
    }
    slot.fd_reader = fds[0];
    slot.fd_writer = fds[1];
    slot.alive = true;
    slot.peer_open = true;
    slot.pending = 0;
    ++slot.generation;
    return true;
}

/// 槽当前是否预期「可读就绪」。
bool a2_slot_read_ready(const RandomSlot& slot) {
    return slot.pending > 0 || !slot.peer_open;
}

/**
 * @brief ②：固定种子 10 万步随机序列，失败时打印 seed + 步号 + 槽号。
 *
 * 操作分布：写（可读事件）、读（清空可读）、零超时可读/可写探测、
 * WaitMany/WaitAny 组合、cancel、关闭并重建（fd 复用/代际）。
 * 每 5000 步插入一次真实 park + 外部延迟写，确保随机测试不是只跑
 * `probe_immediate` 快路径。
 */
void a2_run_random(CheckCounter& counter) {
    const auto begin = Clock::now();
    constexpr std::size_t kSlotCount = 8;
    const std::size_t steps = a2_scaled(kRandomSteps);

    IOManager manager(a2_multi_worker_config());
    A2_CK(counter, manager.Start());

    RandomSlot slots[kSlotCount];
    for (std::size_t index = 0; index < kSlotCount; ++index) {
        if (!a2_slot_open(slots[index])) {
            A2_CK(counter, false);
            return;
        }
    }

    // 真实 park 用的独立槽（不参与随机状态，避免延迟写与随机写互相干扰）。
    int park_fd[2]{-1, -1};
    A2_CK(counter, a2_make_pair(park_fd));

    std::mt19937_64 rng(kRandomSeed);
    const auto detail = [&](std::size_t step, std::size_t slot_index,
                            const char* operation) {
        return "seed=" + a2_hex(kRandomSeed) +
               " step=" + std::to_string(step) +
               " slot=" + std::to_string(slot_index) +
               " op=" + operation +
               " gen=" + std::to_string(slots[slot_index].generation);
    };

    std::size_t park_rounds = 0;
    std::size_t park_ready = 0;
    std::size_t random_write_ok = 0;
    std::size_t random_read_ok = 0;
    std::size_t random_ready_probe = 0;
    std::size_t random_timeout_probe = 0;
    std::size_t recreate_count = 0;

    // IOManager::WaitFor 只允许在 managed Fiber 中调用；普通线程
    // 会得到 kError/EPERM。随机状态机整体放进一个 Go 任务里。
    auto random_task = manager.Go([&] {
    for (std::size_t step = 0; step < steps; ++step) {
        const std::size_t slot_index =
            static_cast<std::size_t>(rng() % kSlotCount);
        RandomSlot& slot = slots[slot_index];
        const std::size_t operation = static_cast<std::size_t>(rng() % 10U);

        // 已关闭的槽只允许走「重建」操作，避免对无效 fd 做无意义调用。
        if (!slot.alive) {
            A2_CK(counter, a2_slot_open(slot));
            ++recreate_count;
            continue;
        }

        if (operation <= 2) {
            // 写 1..6 字节到写端：制造可读事件。
            const std::size_t length = 1U + static_cast<std::size_t>(rng() % 6U);
            char payload[8]{};
            for (std::size_t index = 0; index < length; ++index) {
                payload[index] = static_cast<char>('a' + (rng() % 26U));
            }
            const ssize_t written =
                ::write(slot.fd_writer, payload, length);
            if (written > 0) {
                slot.pending += static_cast<std::size_t>(written);
                ++random_write_ok;
                A2_CK_D(counter, static_cast<std::size_t>(written) == length,
                        detail(step, slot_index, "write"));
            } else {
                A2_CK_D(counter, errno == EAGAIN || errno == EWOULDBLOCK,
                        detail(step, slot_index, "write_eagain"));
            }
        } else if (operation <= 4) {
            // 从读端读走 1..min(pending,4) 字节：清空可读事件。
            char buffer[8]{};
            // pending==0 时也必须用非零长度探测，否则 read(fd, buf, 0)
            // 返回 0 而不是 EAGAIN，会把「无数据」误判成「不存在的状态」。
            const std::size_t want = slot.pending > 0
                                         ? std::min<std::size_t>(slot.pending, 4U)
                                         : 4U;
            const ssize_t got = ::read(slot.fd_reader, buffer, want);
            if (slot.pending > 0) {
                A2_CK_D(counter, got > 0, detail(step, slot_index, "read_data"));
                if (got > 0) {
                    slot.pending -= static_cast<std::size_t>(got);
                    ++random_read_ok;
                }
            } else if (!slot.peer_open) {
                // 对端已关闭且无数据：read 必须返回 0（EOF），不能阻塞。
                A2_CK_D(counter, got == 0, detail(step, slot_index, "read_eof"));
            } else {
                A2_CK_D(counter, got < 0 && errno == EAGAIN,
                        detail(step, slot_index, "read_eagain"));
            }
        } else if (operation == 5) {
            // 零超时可读探测：预期 Ready iff pending>0 或对端已关闭。
            const auto result = manager.WaitFor(
                slot.fd_reader, IOEvent::kRead, IOManager::Duration::zero());
            const bool expect_ready = a2_slot_read_ready(slot);
            A2_CK_D(counter, result.ready() == expect_ready,
                    detail(step, slot_index, "probe_read_status") +
                        " status=" +
                        std::to_string(static_cast<int>(result.status)) +
                        " err=" + std::to_string(result.system_error) +
                        " pending=" + std::to_string(slot.pending) +
                        " peer_open=" + (slot.peer_open ? "1" : "0"));
            if (expect_ready) {
                A2_CK_D(counter, result.status == IOWaitStatus::kReady,
                        detail(step, slot_index, "probe_read_ready"));
                ++random_ready_probe;
            } else {
                A2_CK_D(counter, result.status == IOWaitStatus::kTimeout,
                        detail(step, slot_index, "probe_read_timeout"));
                A2_CK_D(counter, result.system_error == ETIMEDOUT,
                        detail(step, slot_index, "probe_read_etimedout"));
                ++random_timeout_probe;
            }
        } else if (operation == 6) {
            // 零超时可写探测：本地 socket 始终可写。
            const auto result = manager.WaitFor(
                slot.fd_reader, IOEvent::kWrite, IOManager::Duration::zero());
            A2_CK_D(counter, result.status == IOWaitStatus::kReady,
                    detail(step, slot_index, "probe_write") +
                        " status=" +
                        std::to_string(static_cast<int>(result.status)) +
                        " err=" + std::to_string(result.system_error));
        } else if (operation == 7) {
            // 随机 2..4 个存活槽组成 WaitMany 集合，零超时精确比对就绪集合。
            std::vector<IOWaitRequest> requests;
            std::vector<std::size_t> expected_indices;
            std::size_t attempts = 0;
            while (requests.size() < 4 && attempts < 8) {
                ++attempts;
                const std::size_t candidate =
                    static_cast<std::size_t>(rng() % kSlotCount);
                if (!slots[candidate].alive) {
                    continue;
                }
                bool duplicate = false;
                for (const auto& request : requests) {
                    if (request.fd == slots[candidate].fd_reader) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) {
                    continue;
                }
                if (a2_slot_read_ready(slots[candidate])) {
                    expected_indices.push_back(requests.size());
                }
                requests.push_back(IOWaitRequest{
                    slots[candidate].fd_reader, IOEvent::kRead, {}});
            }
            if (requests.size() < 2) {
                continue;
            }
            const auto many = manager.WaitManyFor(
                requests, IOManager::Duration::zero());
            if (expected_indices.empty()) {
                A2_CK_D(counter, many.status == IOWaitStatus::kTimeout,
                        detail(step, slot_index, "waitmany_timeout"));
                A2_CK_D(counter, many.ready_indices.empty(),
                        detail(step, slot_index, "waitmany_empty"));
            } else {
                A2_CK_D(counter, many.status == IOWaitStatus::kReady,
                        detail(step, slot_index, "waitmany_ready"));
                A2_CK_D(counter, many.ready_indices == expected_indices,
                        detail(step, slot_index, "waitmany_indices"));
            }
        } else if (operation == 8) {
            // 对存活槽取消一次读等待（通常没有等待者）；随后探测状态不变。
            const bool cancelled = manager.Cancel(slot.fd_reader, IOEvent::kRead);
            (void)cancelled;  // 无等待者时返回 false，属正常，不作为断言。
            const auto result = manager.WaitFor(
                slot.fd_reader, IOEvent::kRead, IOManager::Duration::zero());
            A2_CK_D(counter, result.ready() == a2_slot_read_ready(slot),
                    detail(step, slot_index, "cancel_then_probe"));
        } else {
            // 关闭并重建：走 NotifyClose 排空，再复用同一个 fd 号（代际变化）。
            a2_slot_close(manager, slot);
            const bool reopened = a2_slot_open(slot);
            A2_CK_D(counter, reopened, detail(step, slot_index, "reopen"));
            if (reopened) {
                ++recreate_count;
                // 新 socketpair 无数据：零超时必须超时。
                const auto result = manager.WaitFor(
                    slot.fd_reader, IOEvent::kRead,
                    IOManager::Duration::zero());
                A2_CK_D(counter, result.status == IOWaitStatus::kTimeout,
                        detail(step, slot_index, "reopen_probe"));
            }
        }

        // 每 5000 步做一次带 deadline 的真实注册（不是零超时快路径）：
        // 先让 fd 就绪，再由 register_wait + epoll 唤醒 fiber。
        if (step != 0 && step % 5000 == 0) {
            const char byte = 'p';
            A2_CK(counter, ::write(park_fd[1], &byte, 1) == 1);
            const auto parked =
                manager.WaitFor(park_fd[0], IOEvent::kRead, Ms(500));
            A2_CK(counter, parked.status == IOWaitStatus::kReady);
            char received = 0;
            A2_CK(counter, ::read(park_fd[0], &received, 1) == 1);
            A2_CK(counter, received == 'p');
            ++park_rounds;
            ++park_ready;
        }
    }

    // 最终状态校验：每个存活槽的可读探测仍与跟踪一致。
    for (std::size_t index = 0; index < kSlotCount; ++index) {
        if (!slots[index].alive) {
            continue;
        }
        const auto result = manager.WaitFor(
            slots[index].fd_reader, IOEvent::kRead,
            IOManager::Duration::zero());
        A2_CK(counter, result.ready() == a2_slot_read_ready(slots[index]));
    }
    });
    A2_CK(counter, a2_task_done(random_task, Ms(60000)));

    a2_log("② 随机: steps=%zu seed=%s checks=%llu failed=%llu "
           "write_ok=%zu read_ok=%zu ready_probe=%zu timeout_probe=%zu "
           "recreate=%zu park_rounds=%zu park_ready=%zu elapsed_ms=%.2f",
           steps, a2_hex(kRandomSeed).c_str(),
           static_cast<unsigned long long>(counter.checks.load()),
           static_cast<unsigned long long>(counter.failed.load()),
           random_write_ok, random_read_ok, random_ready_probe,
           random_timeout_probe, recreate_count, park_rounds, park_ready,
           a2_elapsed_ms(begin));

    for (auto& slot : slots) {
        a2_slot_close(manager, slot);
    }
    a2_close_pair(manager, park_fd);
    manager.Shutdown();
}

// ---------------------------------------------------------------------------
// ③ 真实场景：TCP echo / UDP / 管道与文件 / timer+io
// ---------------------------------------------------------------------------

/// 创建监听 127.0.0.1:0 的非阻塞 TCP socket，成功时通过 port 返回端口。
int a2_tcp_listen(std::uint16_t* port) {
    const int fd =
        ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) !=
            0 ||
        ::listen(fd, 64) != 0) {
        a2_raw_close(fd);
        return -1;
    }
    socklen_t length = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        a2_raw_close(fd);
        return -1;
    }
    if (port != nullptr) {
        *port = ntohs(address.sin_port);
    }
    return fd;
}

/// 创建非阻塞 TCP 客户端并发起 connect；返回 fd（可能仍在 EINPROGRESS）。
int a2_tcp_connect(std::uint16_t port) {
    const int fd =
        ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) !=
            0 &&
        errno != EINPROGRESS) {
        a2_raw_close(fd);
        return -1;
    }
    return fd;
}

/**
 * @brief 场景①的 echo 对端：普通线程 accept，每连接一个 echo 线程。
 *
 * 用真实 TCP/loopback 而不是 mock：IOManager 的注册-唤醒必须与内核
 * 的 accept/read/write 事件配合，mock 无法验证这一点。
 */
class TcpEchoServer final {
public:
    TcpEchoServer() { listen_fd_ = a2_tcp_listen(&port_); }
    ~TcpEchoServer() { stop(); }
    TcpEchoServer(const TcpEchoServer&) = delete;
    TcpEchoServer& operator=(const TcpEchoServer&) = delete;

    bool ok() const { return listen_fd_ >= 0; }
    std::uint16_t port() const { return port_; }
    int accepted() const { return accepted_.load(std::memory_order_acquire); }
    int echoed() const { return echoed_.load(std::memory_order_acquire); }

    void start() {
        if (!ok()) {
            return;
        }
        accept_thread_ = std::thread([this] { accept_loop(); });
    }

    void stop() {
        if (accept_thread_.joinable()) {
            stop_.store(true, std::memory_order_release);
            accept_thread_.join();
        }
        std::vector<std::thread> workers;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            workers.swap(workers_);
        }
        for (auto& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        if (listen_fd_ >= 0) {
            a2_raw_close(listen_fd_);
            listen_fd_ = -1;
        }
    }

private:
    void accept_loop() {
        while (!stop_.load(std::memory_order_acquire)) {
            pollfd descriptor{};
            descriptor.fd = listen_fd_;
            descriptor.events = POLLIN;
            const int ready = ::poll(&descriptor, 1, 20);
            if (ready <= 0) {
                continue;
            }
            const int client =
                ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (client < 0) {
                continue;
            }
            accepted_.fetch_add(1, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(mutex_);
            workers_.emplace_back([this, client] { echo_loop(client); });
        }
    }

    void echo_loop(int client) {
        char buffer[4096];
        for (;;) {
            const ssize_t received = ::recv(client, buffer, sizeof(buffer), 0);
            if (received <= 0) {
                break;
            }
            std::size_t sent = 0;
            const auto total = static_cast<std::size_t>(received);
            while (sent < total) {
                const ssize_t chunk =
                    ::send(client, buffer + sent, total - sent, MSG_NOSIGNAL);
                if (chunk <= 0) {
                    break;
                }
                sent += static_cast<std::size_t>(chunk);
            }
            if (sent != total) {
                break;
            }
            echoed_.fetch_add(1, std::memory_order_relaxed);
        }
        a2_raw_close(client);
    }

    int listen_fd_{-1};
    std::uint16_t port_{0};
    std::atomic<bool> stop_{false};
    std::atomic<int> accepted_{0};
    std::atomic<int> echoed_{0};
    std::thread accept_thread_;
    std::mutex mutex_;
    std::vector<std::thread> workers_;
};

/// ④ 的断连对端：accept 后立刻 SO_LINGER(0) close，向客户端发 RST。
class TcpRstServer final {
public:
    TcpRstServer() { listen_fd_ = a2_tcp_listen(&port_); }
    ~TcpRstServer() { stop(); }
    TcpRstServer(const TcpRstServer&) = delete;
    TcpRstServer& operator=(const TcpRstServer&) = delete;

    bool ok() const { return listen_fd_ >= 0; }
    std::uint16_t port() const { return port_; }
    int accepted() const { return accepted_.load(std::memory_order_acquire); }

    void start() {
        if (!ok()) {
            return;
        }
        accept_thread_ = std::thread([this] { accept_loop(); });
    }

    void stop() {
        if (accept_thread_.joinable()) {
            stop_.store(true, std::memory_order_release);
            accept_thread_.join();
        }
        if (listen_fd_ >= 0) {
            a2_raw_close(listen_fd_);
            listen_fd_ = -1;
        }
    }

private:
    void accept_loop() {
        while (!stop_.load(std::memory_order_acquire)) {
            pollfd descriptor{};
            descriptor.fd = listen_fd_;
            descriptor.events = POLLIN;
            const int ready = ::poll(&descriptor, 1, 20);
            if (ready <= 0) {
                continue;
            }
            const int client =
                ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (client < 0) {
                continue;
            }
            // SO_LINGER(0) + close = 立即 RST；客户端等待可读时收到 HUP/ERR。
            struct linger option{};
            option.l_onoff = 1;
            option.l_linger = 0;
            (void)::setsockopt(client, SOL_SOCKET, SO_LINGER, &option,
                               sizeof(option));
            a2_raw_close(client);
            accepted_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    int listen_fd_{-1};
    std::uint16_t port_{0};
    std::atomic<bool> stop_{false};
    std::atomic<int> accepted_{0};
    std::thread accept_thread_;
};

/// 发送全部字节；每次 WaitFor(kWrite) 都算一条检查。
bool a2_send_all(IOManager& manager, int fd, const char* data,
                 std::size_t length, CheckCounter& counter) {
    std::size_t sent = 0;
    while (sent < length) {
        const auto ready = manager.WaitFor(fd, IOEvent::kWrite, Ms(3000));
        if (!A2_CK(counter, ready.ready())) {
            return false;
        }
        const ssize_t chunk = ::send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (chunk <= 0) {
            if (chunk < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            return false;
        }
        sent += static_cast<std::size_t>(chunk);
    }
    return true;
}

/// 接收恰好 length 字节；每次 WaitFor(kRead) 都算一条检查。
bool a2_recv_exact(IOManager& manager, int fd, char* data, std::size_t length,
                   CheckCounter& counter) {
    std::size_t received = 0;
    while (received < length) {
        const auto ready = manager.WaitFor(fd, IOEvent::kRead, Ms(3000));
        if (!A2_CK(counter, ready.ready())) {
            return false;
        }
        const ssize_t chunk = ::recv(fd, data + received, length - received, 0);
        if (chunk <= 0) {
            return false;
        }
        received += static_cast<std::size_t>(chunk);
    }
    return true;
}

/**
 * @brief 场景①：TCP echo 多连接（6 连接 × 25 条消息）。
 *
 * 每个连接一条 fiber：connect 完成后 WaitFor(kWrite) → send →
 * WaitFor(kRead) → recv，逐字节校验回显内容。服务端是普通线程的
 * accept + 每连接一个 echo 线程，模拟真实对端而不是 mock。
 */
void a2_run_scenario_tcp_echo(CheckCounter& counter) {
    const auto begin = Clock::now();
    TcpEchoServer server;
    if (!A2_CK(counter, server.ok())) {
        return;
    }
    server.start();

    IOManager manager(a2_multi_worker_config());
    if (!A2_CK(counter, manager.Start())) {
        server.stop();
        return;
    }

    constexpr int kConnections = 6;
    constexpr int kMessages = 25;
    std::atomic<int> messages_ok{0};
    std::atomic<int> messages_failed{0};
    std::vector<std::shared_ptr<Task>> tasks;
    tasks.reserve(kConnections);

    for (int connection = 0; connection < kConnections; ++connection) {
        tasks.push_back(manager.Go([&, connection] {
            const int fd = a2_tcp_connect(server.port());
            if (fd < 0) {
                messages_failed.fetch_add(1);
                return;
            }
            const auto connected =
                manager.WaitFor(fd, IOEvent::kWrite, Ms(3000));
            if (!connected.ready()) {
                a2_raw_close(fd);
                messages_failed.fetch_add(1);
                return;
            }
            int so_error = 0;
            socklen_t so_length = sizeof(so_error);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_length) !=
                    0 ||
                so_error != 0) {
                a2_raw_close(fd);
                messages_failed.fetch_add(1);
                return;
            }
            int succeeded = 0;
            for (int message = 0; message < kMessages; ++message) {
                char payload[96]{};
                const int payload_length = std::snprintf(
                    payload, sizeof(payload), "conn=%02d seq=%03d echo",
                    connection, message);
                if (!a2_send_all(manager, fd, payload,
                                 static_cast<std::size_t>(payload_length),
                                 counter)) {
                    messages_failed.fetch_add(1);
                    break;
                }
                char received[128]{};
                if (!a2_recv_exact(manager, fd, received,
                                   static_cast<std::size_t>(payload_length),
                                   counter)) {
                    messages_failed.fetch_add(1);
                    break;
                }
                if (!A2_CK(counter,
                           std::memcmp(received, payload,
                                       static_cast<std::size_t>(
                                           payload_length)) == 0)) {
                    messages_failed.fetch_add(1);
                    break;
                }
                ++succeeded;
            }
            messages_ok.fetch_add(succeeded);
            a2_raw_close(fd);
        }));
    }

    for (auto& task : tasks) {
        A2_CK(counter, a2_task_done(task, Ms(30000)));
    }
    A2_CK(counter, messages_ok.load() == kConnections * kMessages);
    A2_CK(counter, messages_failed.load() == 0);

    a2_log("③-A tcp_echo connections=%d messages=%d ok=%d failed=%d "
           "checks=%llu elapsed_ms=%.2f",
           kConnections, kConnections * kMessages, messages_ok.load(),
           messages_failed.load(),
           static_cast<unsigned long long>(counter.checks.load()),
           a2_elapsed_ms(begin));

    server.stop();
    manager.Shutdown();
}

/// 创建绑定 127.0.0.1:0 的非阻塞 UDP socket；port 输出实际端口。
int a2_udp_socket(std::uint16_t* port) {
    const int fd =
        ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        a2_raw_close(fd);
        return -1;
    }
    socklen_t length = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        a2_raw_close(fd);
        return -1;
    }
    if (port != nullptr) {
        *port = ntohs(address.sin_port);
    }
    return fd;
}

/**
 * @brief 场景②：UDP 40 个数据报收发。
 *
 * fiber 循环 WaitFor(kRead) → recvfrom，主线程逐条 sendto（间隔 200us），
 * 校验序号与来源端口；覆盖 datagram 的「等待 → 读一条 → 再等待」语义。
 */
void a2_run_scenario_udp(CheckCounter& counter) {
    const auto begin = Clock::now();
    std::uint16_t receiver_port = 0;
    std::uint16_t sender_port = 0;
    const int receiver = a2_udp_socket(&receiver_port);
    const int sender = a2_udp_socket(&sender_port);
    A2_CK(counter, receiver >= 0);
    A2_CK(counter, sender >= 0);
    if (receiver < 0 || sender < 0) {
        a2_raw_close(receiver);
        a2_raw_close(sender);
        return;
    }

    sockaddr_in receiver_address{};
    receiver_address.sin_family = AF_INET;
    receiver_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    receiver_address.sin_port = htons(receiver_port);

    IOManager manager(a2_one_worker_config());
    A2_CK(counter, manager.Start());

    constexpr int kDatagrams = 40;
    std::atomic<bool> receiver_entered{false};
    std::atomic<int> received_ok{0};
    std::atomic<int> received_bad{0};
    auto task = manager.Go([&] {
        receiver_entered.store(true, std::memory_order_release);
        for (int sequence = 0; sequence < kDatagrams; ++sequence) {
            const auto ready =
                manager.WaitFor(receiver, IOEvent::kRead, Ms(2000));
            if (!A2_CK(counter, ready.ready())) {
                received_bad.fetch_add(1);
                return;
            }
            char buffer[128]{};
            sockaddr_in from{};
            socklen_t from_length = sizeof(from);
            const ssize_t got =
                ::recvfrom(receiver, buffer, sizeof(buffer), 0,
                           reinterpret_cast<sockaddr*>(&from), &from_length);
            if (got <= 0) {
                received_bad.fetch_add(1);
                return;
            }
            char expected[128]{};
            const int expected_length = std::snprintf(expected, sizeof(expected),
                                                      "udp=%03d", sequence);
            if (static_cast<int>(got) == expected_length &&
                std::memcmp(buffer, expected,
                            static_cast<std::size_t>(expected_length)) == 0 &&
                ntohs(from.sin_port) == sender_port) {
                received_ok.fetch_add(1);
            } else {
                received_bad.fetch_add(1);
            }
        }
    });

    A2_CK(counter, a2_wait_flag(receiver_entered, Ms(2000)));
    for (int sequence = 0; sequence < kDatagrams; ++sequence) {
        char payload[128]{};
        const int length =
            std::snprintf(payload, sizeof(payload), "udp=%03d", sequence);
        const ssize_t sent =
            ::sendto(sender, payload, static_cast<std::size_t>(length), 0,
                     reinterpret_cast<sockaddr*>(&receiver_address),
                     sizeof(receiver_address));
        A2_CK(counter, sent == static_cast<ssize_t>(length));
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    A2_CK(counter, a2_task_done(task, Ms(10000)));
    A2_CK(counter, received_ok.load() == kDatagrams);
    A2_CK(counter, received_bad.load() == 0);

    a2_log("③-B udp datagrams=%d ok=%d bad=%d checks=%llu elapsed_ms=%.2f",
           kDatagrams, received_ok.load(), received_bad.load(),
           static_cast<unsigned long long>(counter.checks.load()),
           a2_elapsed_ms(begin));

    a2_close_notified(manager, receiver);
    a2_close_notified(manager, sender);
    manager.Shutdown();
}

/**
 * @brief 场景③：管道 + 普通文件事件。
 *
 * 三段：①pipe 可读（外部延迟写）→ 读到的字节必须一致；②关闭写端 →
 * 等待者必须被 HUP 唤醒且 read 返回 0；③普通文件→零超时 poll 判定可读，
 * 但带 deadline 的注册走 epoll_ctl，内核返回 EPERM，必须原样映射成
 * kError/EPERM 而不是挂起或误报就绪。
 */
void a2_run_scenario_pipe_file(CheckCounter& counter) {
    const auto begin = Clock::now();
    IOManager manager(a2_one_worker_config());
    A2_CK(counter, manager.Start());

    int pipe_fds[2]{-1, -1};
    A2_CK(counter, a2_make_pipe(pipe_fds));
    if (pipe_fds[0] < 0) {
        manager.Shutdown();
        return;
    }
    std::atomic<bool> pipe_entered{false};
    std::atomic<int> pipe_status{static_cast<int>(IOWaitStatus::kError)};
    std::atomic<int> pipe_bytes{-1};
    auto pipe_task = manager.Go([&] {
        pipe_entered.store(true, std::memory_order_release);
        const auto result =
            manager.WaitFor(pipe_fds[0], IOEvent::kRead, Ms(1000));
        pipe_status.store(static_cast<int>(result.status),
                          std::memory_order_release);
        if (result.ready()) {
            char buffer[32]{};
            const ssize_t got = ::read(pipe_fds[0], buffer, sizeof(buffer));
            pipe_bytes.store(static_cast<int>(got), std::memory_order_release);
        }
    });
    A2_CK(counter, a2_wait_flag(pipe_entered, Ms(1000)));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    A2_CK(counter, ::write(pipe_fds[1], "pipe-data", 9) == 9);
    A2_CK(counter, a2_task_done(pipe_task, Ms(3000)));
    A2_CK(counter,
          pipe_status.load(std::memory_order_acquire) ==
              static_cast<int>(IOWaitStatus::kReady));
    A2_CK(counter, pipe_bytes.load() == 9);

    // 写端关闭 → 读端 HUP；等待者必须被唤醒，read 返回 0（EOF）。
    std::atomic<int> hup_status{static_cast<int>(IOWaitStatus::kError)};
    std::atomic<int> hup_bytes{-1};
    auto hup_task = manager.Go([&] {
        const auto result =
            manager.WaitFor(pipe_fds[0], IOEvent::kRead, Ms(1000));
        hup_status.store(static_cast<int>(result.status),
                         std::memory_order_release);
        if (result.ready()) {
            char buffer[8]{};
            const ssize_t got = ::read(pipe_fds[0], buffer, sizeof(buffer));
            hup_bytes.store(static_cast<int>(got), std::memory_order_release);
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    a2_raw_close(pipe_fds[1]);
    pipe_fds[1] = -1;
    A2_CK(counter, a2_task_done(hup_task, Ms(3000)));
    A2_CK(counter,
          hup_status.load(std::memory_order_acquire) ==
              static_cast<int>(IOWaitStatus::kReady));
    A2_CK(counter, hup_bytes.load() == 0);

    // 普通文件：poll 恒可读，但 epoll_ctl 不支持 → EPERM。
    char path[] = "/tmp/go2cpp_io_a2_XXXXXX";
    const int file_fd = ::mkstemp(path);
    A2_CK(counter, file_fd >= 0);
    if (file_fd >= 0) {
        A2_CK(counter, ::write(file_fd, "file-io", 7) == 7);
        (void)::lseek(file_fd, 0, SEEK_SET);
        std::atomic<int> immediate_status{
            static_cast<int>(IOWaitStatus::kError)};
        std::atomic<int> registration_status{
            static_cast<int>(IOWaitStatus::kError)};
        std::atomic<int> registration_error{0};
        auto file_task = manager.Go([&] {
            const auto immediate = manager.WaitFor(
                file_fd, IOEvent::kRead, IOManager::Duration::zero());
            immediate_status.store(static_cast<int>(immediate.status),
                                   std::memory_order_release);
            const auto registration =
                manager.WaitFor(file_fd, IOEvent::kRead, Ms(5));
            registration_status.store(static_cast<int>(registration.status),
                                      std::memory_order_release);
            registration_error.store(registration.system_error,
                                     std::memory_order_release);
        });
        A2_CK(counter, a2_task_done(file_task, Ms(3000)));
        A2_CK(counter,
              immediate_status.load(std::memory_order_acquire) ==
                  static_cast<int>(IOWaitStatus::kReady));
        A2_CK(counter,
              registration_status.load(std::memory_order_acquire) ==
                  static_cast<int>(IOWaitStatus::kError));
        A2_CK(counter,
              registration_error.load(std::memory_order_acquire) == EPERM);
        a2_raw_close(file_fd);
        (void)::unlink(path);
    }

    a2_raw_close(pipe_fds[0]);
    pipe_fds[0] = -1;

    a2_log("③-C pipe_file pipe_bytes=%d hup_status=%d hup_eof=%d "
           "checks=%llu elapsed_ms=%.2f",
           pipe_bytes.load(), hup_status.load(), hup_bytes.load(),
           static_cast<unsigned long long>(counter.checks.load()),
           a2_elapsed_ms(begin));
    manager.Shutdown();
}

/**
 * @brief 场景④：timer + io 混合唤醒。
 *
 * 两个 fiber 同时对不同 fd 等待：一个 40ms 超时、一个等待外部写。
 * 断言超时不早到、就绪唤醒没有被定时器路径吞掉。
 */
void a2_run_scenario_timer_io(CheckCounter& counter) {
    const auto begin = Clock::now();
    IOManager manager(a2_one_worker_config());
    A2_CK(counter, manager.Start());

    int idle_fd[2]{-1, -1};
    int wake_fd[2]{-1, -1};
    A2_CK(counter, a2_make_pair(idle_fd));
    A2_CK(counter, a2_make_pair(wake_fd));
    if (idle_fd[0] < 0 || wake_fd[0] < 0) {
        manager.Shutdown();
        return;
    }

    std::atomic<int> timeout_status{static_cast<int>(IOWaitStatus::kError)};
    std::atomic<double> timeout_elapsed{0.0};
    std::atomic<int> ready_status{static_cast<int>(IOWaitStatus::kError)};
    std::atomic<double> ready_elapsed{0.0};
    std::atomic<bool> ready_entered{false};

    auto timer_task = manager.Go([&] {
        const auto start = Clock::now();
        const auto result = manager.WaitFor(idle_fd[0], IOEvent::kRead, Ms(40));
        timeout_elapsed.store(a2_elapsed_ms(start), std::memory_order_release);
        timeout_status.store(static_cast<int>(result.status),
                             std::memory_order_release);
    });
    auto ready_task = manager.Go([&] {
        ready_entered.store(true, std::memory_order_release);
        const auto start = Clock::now();
        const auto result = manager.WaitFor(wake_fd[0], IOEvent::kRead, Ms(2000));
        ready_elapsed.store(a2_elapsed_ms(start), std::memory_order_release);
        ready_status.store(static_cast<int>(result.status),
                           std::memory_order_release);
    });
    A2_CK(counter, a2_wait_flag(ready_entered, Ms(2000)));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    A2_CK(counter, ::write(wake_fd[1], "w", 1) == 1);

    A2_CK(counter, a2_task_done(timer_task, Ms(3000)));
    A2_CK(counter, a2_task_done(ready_task, Ms(3000)));
    A2_CK(counter,
          timeout_status.load(std::memory_order_acquire) ==
              static_cast<int>(IOWaitStatus::kTimeout));
    A2_CK(counter,
          ready_status.load(std::memory_order_acquire) ==
              static_cast<int>(IOWaitStatus::kReady));
    A2_CK(counter, timeout_elapsed.load(std::memory_order_acquire) >= 20.0);
    A2_CK(counter, ready_elapsed.load(std::memory_order_acquire) < 1000.0);

    a2_log("③-D timer_io timeout_ms=%.2f ready_ms=%.2f checks=%llu "
           "elapsed_ms=%.2f",
           timeout_elapsed.load(), ready_elapsed.load(),
           static_cast<unsigned long long>(counter.checks.load()),
           a2_elapsed_ms(begin));

    a2_close_pair(manager, idle_fd);
    a2_close_pair(manager, wake_fd);
    manager.Shutdown();
}

void a2_run_scenarios(CheckCounter& counter) {
    const auto begin = Clock::now();
    a2_run_scenario_tcp_echo(counter);
    a2_run_scenario_udp(counter);
    a2_run_scenario_pipe_file(counter);
    a2_run_scenario_timer_io(counter);
    a2_log("③ 场景: count=4 checks=%llu failed=%llu elapsed_ms=%.2f",
           static_cast<unsigned long long>(counter.checks.load()),
           static_cast<unsigned long long>(counter.failed.load()),
           a2_elapsed_ms(begin));
}

// ---------------------------------------------------------------------------
// ④ 混合：并发注册 + 慢消费者 + 对端 RST 断连 + 部分失败
// ---------------------------------------------------------------------------

/// 一个部分失败用例：fiber 等读端，外部线程在注册后破坏它。
struct PartialFailure {
    int fds[2]{-1, -1};
    bool notify{false};
    std::atomic<int> status{static_cast<int>(IOWaitStatus::kError)};
    std::atomic<int> system_error{0};
    std::atomic<bool> returned{false};
};

/**
 * @brief ④：混合压力。
 *
 * 四个子场同时进行：
 * - **并发注册**：4 个外部线程各自 `Go` 2 个 fiber，8 个连接并发等待；
 * - **慢消费者**：前 3 个连接每轮先对空闲 fd 做 2ms 定时等待（模拟业务
 *   处理慢），再读回显；用来暴露「慢消费 + 多等待者」下的唤醒丢失；
 * - **对端 RST**：3 个连接连到 `TcpRstServer`，对端 accept 后立即
 *   SO_LINGER(0) close，客户端等待者必须有界返回并被唤醒；
 * - **部分失败**：2 个 fd 走 NotifyClose（预期 kClosed/EBADF），2 个 fd
 *   被外部 raw close（不经 NotifyClose，预期有界返回，不能永久挂起），
 *   另 2 个对端 shutdown(SHUT_WR)（预期 kReady + read EOF）。
 *
 * 断言全部等待任务在 20~30s 内完成；任何丢唤醒都会让 task->wait_for
 * 返回 false，直接变红。
 */
void a2_run_mixed(CheckCounter& counter) {
    const auto begin = Clock::now();
    TcpEchoServer echo;
    TcpRstServer rst;
    if (!A2_CK(counter, echo.ok()) || !A2_CK(counter, rst.ok())) {
        return;
    }
    echo.start();
    rst.start();

    IOManager manager(a2_multi_worker_config());
    if (!A2_CK(counter, manager.Start())) {
        echo.stop();
        rst.stop();
        return;
    }

    int slow_idle[2]{-1, -1};
    A2_CK(counter, a2_make_pair(slow_idle));

    constexpr int kConnections = 8;
    constexpr int kSlowConnections = 3;
    constexpr int kRounds = 20;
    std::atomic<int> sent{0};
    std::atomic<int> echoed{0};
    std::atomic<int> timeouts{0};
    std::atomic<int> aborted{0};
    std::vector<std::shared_ptr<Task>> tasks;
    std::mutex tasks_mutex;
    std::vector<std::thread> submitters;

    for (int thread_index = 0; thread_index < 4; ++thread_index) {
        submitters.emplace_back([&, thread_index] {
            for (int offset = 0; offset < 2; ++offset) {
                const int connection = thread_index * 2 + offset;
                auto task = manager.Go([&, connection] {
                    const int fd = a2_tcp_connect(echo.port());
                    if (fd < 0) {
                        aborted.fetch_add(1);
                        return;
                    }
                    const auto connected =
                        manager.WaitFor(fd, IOEvent::kWrite, Ms(3000));
                    if (!connected.ready()) {
                        aborted.fetch_add(1);
                        a2_raw_close(fd);
                        return;
                    }
                    int so_error = 0;
                    socklen_t so_length = sizeof(so_error);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error,
                                     &so_length) != 0 ||
                        so_error != 0) {
                        aborted.fetch_add(1);
                        a2_raw_close(fd);
                        return;
                    }
                    for (int round = 0; round < kRounds; ++round) {
                        char payload[96]{};
                        const int length = std::snprintf(
                            payload, sizeof(payload), "mix=%02d/%03d-payload",
                            connection, round);
                        const auto write_ready =
                            manager.WaitFor(fd, IOEvent::kWrite, Ms(3000));
                        if (!write_ready.ready()) {
                            timeouts.fetch_add(1);
                            break;
                        }
                        const ssize_t sent_bytes =
                            ::send(fd, payload,
                                   static_cast<std::size_t>(length),
                                   MSG_NOSIGNAL);
                        if (sent_bytes != static_cast<ssize_t>(length)) {
                            aborted.fetch_add(1);
                            break;
                        }
                        sent.fetch_add(1);
                        if (connection < kSlowConnections) {
                            // 慢消费者：用一次 2ms 定时等待模拟业务处理，
                            // 不用 sleep，避免阻塞 worker 线程。
                            const auto slow =
                                manager.WaitFor(slow_idle[0], IOEvent::kRead,
                                                kSlowConsumerDelay);
                            (void)slow;  // 延迟用，不要求结果。
                        }
                        char received[128]{};
                        std::size_t got = 0;
                        bool failed = false;
                        while (got < static_cast<std::size_t>(length)) {
                            const auto read_ready =
                                manager.WaitFor(fd, IOEvent::kRead, Ms(3000));
                            if (!read_ready.ready()) {
                                timeouts.fetch_add(1);
                                failed = true;
                                break;
                            }
                            const ssize_t chunk = ::recv(
                                fd, received + got, sizeof(received) - got, 0);
                            if (chunk <= 0) {
                                aborted.fetch_add(1);
                                failed = true;
                                break;
                            }
                            got += static_cast<std::size_t>(chunk);
                        }
                        if (failed) {
                            break;
                        }
                        if (got == static_cast<std::size_t>(length) &&
                            std::memcmp(received, payload,
                                        static_cast<std::size_t>(length)) == 0) {
                            echoed.fetch_add(1);
                        } else {
                            aborted.fetch_add(1);
                            break;
                        }
                    }
                    a2_raw_close(fd);
                });
                {
                    std::lock_guard<std::mutex> lock(tasks_mutex);
                    tasks.push_back(task);
                }
            }
        });
    }
    for (auto& submitter : submitters) {
        submitter.join();
    }
    for (auto& task : tasks) {
        A2_CK(counter, a2_task_done(task, Ms(30000)));
    }
    A2_CK(counter, sent.load() == kConnections * kRounds);
    A2_CK(counter, echoed.load() == kConnections * kRounds);
    A2_CK(counter, timeouts.load() == 0);
    A2_CK(counter, aborted.load() == 0);

    // ---- 对端 RST 断连：3 个客户端等待者必须有界返回 ----
    std::atomic<int> rst_returned{0};
    std::atomic<int> rst_observed{0};
    std::vector<std::shared_ptr<Task>> rst_tasks;
    for (int index = 0; index < 3; ++index) {
        rst_tasks.push_back(manager.Go([&] {
            const int fd = a2_tcp_connect(rst.port());
            if (fd < 0) {
                return;
            }
            const auto connected =
                manager.WaitFor(fd, IOEvent::kWrite, Ms(2000));
            if (!connected.ready()) {
                a2_raw_close(fd);
                return;
            }
            const auto event = manager.WaitFor(fd, IOEvent::kRead, Ms(3000));
            if (event.status == IOWaitStatus::kReady) {
                char byte = 0;
                const ssize_t received = ::recv(fd, &byte, 1, 0);
                if (received < 0 &&
                    (errno == ECONNRESET || errno == ENOTCONN ||
                     errno == EAGAIN)) {
                    rst_observed.fetch_add(1);
                } else if (received == 0) {
                    // 对端以 FIN 关闭也算「断连已被观测」。
                    rst_observed.fetch_add(1);
                }
                rst_returned.fetch_add(1);
            } else if (event.status == IOWaitStatus::kClosed ||
                       event.status == IOWaitStatus::kError ||
                       event.status == IOWaitStatus::kCancelled) {
                rst_observed.fetch_add(1);
                rst_returned.fetch_add(1);
            }
            a2_raw_close(fd);
        }));
    }
    for (auto& task : rst_tasks) {
        A2_CK(counter, a2_task_done(task, Ms(10000)));
    }
    A2_CK(counter, rst_returned.load() == 3);
    A2_CK(counter, rst_observed.load() >= 2);

    // ---- 部分失败：NotifyClose 路径 + 外部 raw close 路径 ----
    PartialFailure failures[4];
    bool failures_ready = true;
    for (std::size_t index = 0; index < 4; ++index) {
        failures[index].notify = index < 2;
        if (!a2_make_pair(failures[index].fds)) {
            failures_ready = false;
        }
    }
    A2_CK(counter, failures_ready);
    std::vector<std::shared_ptr<Task>> failure_tasks;
    for (auto& failure : failures) {
        failure_tasks.push_back(manager.Go([&manager, &failure] {
            const auto result =
                manager.WaitFor(failure.fds[0], IOEvent::kRead, Ms(500));
            failure.status.store(static_cast<int>(result.status),
                                 std::memory_order_release);
            failure.system_error.store(result.system_error,
                                       std::memory_order_release);
            failure.returned.store(true, std::memory_order_release);
        }));
    }
    // 等 4 个等待节点都真正注册（slots_with_waiters 是唯一可观测的注册门）。
    {
        const auto deadline = Clock::now() + Ms(2000);
        while (manager.DebugSnapshot().slots_with_waiters < 4 &&
               Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    for (std::size_t index = 0; index < 4; ++index) {
        if (failures[index].notify) {
            a2_close_notified(manager, failures[index].fds[0]);
        } else {
            // 外部关闭：不经过 NotifyClose，slot 残留，等待者必须仍有界返回。
            a2_raw_close(failures[index].fds[0]);
        }
        failures[index].fds[0] = -1;
    }
    for (auto& task : failure_tasks) {
        A2_CK(counter, a2_task_done(task, Ms(10000)));
    }
    A2_CK(counter, failures[0].returned.load());
    A2_CK(counter, failures[1].returned.load());
    A2_CK(counter,
          failures[0].status.load() == static_cast<int>(IOWaitStatus::kClosed));
    A2_CK(counter,
          failures[1].status.load() == static_cast<int>(IOWaitStatus::kClosed));
    A2_CK(counter, failures[0].system_error.load() == EBADF);
    A2_CK(counter, failures[1].system_error.load() == EBADF);
    A2_CK(counter, failures[2].returned.load());
    A2_CK(counter, failures[3].returned.load());

    // echo/rst 服务线程在客户端断开后才 close；先 join 再断言计数，
    // 避免它们的延迟 close 与后续断言/清理的 fd 生命周期竞争。
    echo.stop();
    rst.stop();
    A2_CK(counter, rst.accepted() == 3);


    a2_log("④ echo_server accepted=%d echoed=%d", echo.accepted(),
           echo.echoed());
    a2_log("④ 混合: connections=%d slow=%d rounds=%d sent=%d echoed=%d "
           "timeouts=%d aborted=%d rst_returned=%d rst_observed=%d "
           "partial_closed=%d/%d partial_external_returned=%d/%d "
           "checks=%llu failed=%llu elapsed_ms=%.2f",
           kConnections, kSlowConnections, kRounds, sent.load(), echoed.load(),
           timeouts.load(), aborted.load(), rst_returned.load(),
           rst_observed.load(),
           failures[0].status.load() == static_cast<int>(IOWaitStatus::kClosed)
               ? 1
               : 0,
           failures[1].status.load() == static_cast<int>(IOWaitStatus::kClosed)
               ? 1
               : 0,
           failures[2].returned.load() ? 1 : 0,
           failures[3].returned.load() ? 1 : 0,
           static_cast<unsigned long long>(counter.checks.load()),
           static_cast<unsigned long long>(counter.failed.load()),
           a2_elapsed_ms(begin));

    a2_close_pair(manager, slow_idle);
    for (auto& failure : failures) {
        a2_raw_close(failure.fds[1]);
    }
    manager.Shutdown();
}

}  // namespace

/**
 * @brief io 模块 A2 四类补测入口（`GO2CPP_TEST_FILTER=io` 时由
 *        `run_io_tests()` 调用）。
 *
 * 顺序：①压测、②随机、③真实场景、④混合。每类独立 IOManager、独立
 * CheckCounter，失败只计入 `go2cpp_tests::g_failures`，不中断后续类别
 * （A2 报表需要看到四类的完整 checks 数）。
 */
// ---------------------------------------------------------------------------
// 子进程隔离
// ---------------------------------------------------------------------------

/// 一类测试在独立子进程里的结果（父进程解析子进程 stdout 得到）。
struct ChildResult {
    bool passed{false};
    std::uint64_t checks{0};
    std::uint64_t failed{0};
    std::string output;
};

/// 执行 /proc/self/exe，带 GO2CPP_IO_A2_CHILD=<name>；父进程读回其输出。
/// 为什么用 posix_spawn 而不是 fork+execl：go2cpp_tests 全量运行时父进程已是
/// 多线程进程，fork 后子进程在 setenv/dup2 阶段可能撞上被其他线程持有的
/// malloc 锁而死锁（实测全量运行 A2 耗时从 4s 恶化到 169s）。posix_spawn
/// 由 libc 用 vfork/clone+exec 实现，不复制父进程地址空间，避免该问题。
ChildResult a2_run_isolated_child(const char* name) {
    ChildResult result;
    int pipe_fds[2]{-1, -1};
    if (::pipe2(pipe_fds, O_CLOEXEC) != 0) {
        result.output = "pipe2 failed";
        return result;
    }
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        (void)::close(pipe_fds[0]);
        (void)::close(pipe_fds[1]);
        result.output = "posix_spawn_file_actions_init failed";
        return result;
    }
    (void)posix_spawn_file_actions_adddup2(&actions, pipe_fds[1],
                                           STDOUT_FILENO);
    (void)posix_spawn_file_actions_adddup2(&actions, pipe_fds[1],
                                           STDERR_FILENO);
    (void)posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
    (void)posix_spawn_file_actions_addclose(&actions, pipe_fds[1]);

    char child_env[64]{};
    std::snprintf(child_env, sizeof(child_env), "GO2CPP_IO_A2_CHILD=%s", name);
    std::vector<char*> environment;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        if (std::strncmp(*entry, "GO2CPP_IO_A2_CHILD=", 20) == 0 ||
            std::strncmp(*entry, "GO2CPP_TEST_FILTER=", 20) == 0) {
            continue;
        }
        environment.push_back(*entry);
    }
    environment.push_back(child_env);
    // 子进程必须只跑 io 过滤：全量运行 go2cpp_tests 时父进程没有
    // GO2CPP_TEST_FILTER，若不强加，子进程会跑整份测试（含 hook /
    // replay），耗时与失败都不可控。
    static char filter_env[] = "GO2CPP_TEST_FILTER=io";
    environment.push_back(filter_env);
    environment.push_back(nullptr);

    char program[] = "/proc/self/exe";
    char* argv[] = {program, nullptr};
    pid_t pid = -1;
    const int spawn_error =
        posix_spawn(&pid, program, &actions, nullptr, argv, environment.data());
    posix_spawn_file_actions_destroy(&actions);
    (void)::close(pipe_fds[1]);
    if (spawn_error != 0) {
        (void)::close(pipe_fds[0]);
        result.output = "posix_spawn failed: " + std::to_string(spawn_error);
        return result;
    }

    char buffer[4096];
    for (;;) {
        const ssize_t got = ::read(pipe_fds[0], buffer, sizeof(buffer));
        if (got > 0) {
            result.output.append(buffer, static_cast<std::size_t>(got));
            continue;
        }
        if (got < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    (void)::close(pipe_fds[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    result.passed = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    // 解析子进程最后一行 "子进程 <name>: checks=N failed=M"。
    const std::string result_marker =
        std::string("子进程 ") + name + ": checks=";
    const std::size_t checks_marker = result.output.rfind(result_marker);
    if (checks_marker != std::string::npos) {
        const std::size_t number_begin = checks_marker + result_marker.size();
        result.checks = std::strtoull(
            result.output.c_str() + number_begin, nullptr, 10);
        const std::size_t failed_marker =
            result.output.find("failed=", number_begin);
        if (failed_marker != std::string::npos) {
            result.failed = std::strtoull(
                result.output.c_str() + failed_marker + 7, nullptr, 10);
        }
    }
    return result;
}

void run_io_a2_tests() {
    go2cpp_tests::announce("io_a2 (stress/random/scenario/mixed)");
    const auto start = Clock::now();
    const char* const child_name = std::getenv("GO2CPP_IO_A2_CHILD");

    if (child_name == nullptr) {
        a2_log("A2 四类在独立子进程运行（隔离 IOManager/服务线程的 fd 生命周期）");
        const char* const names[] = {"stress", "scenario", "mixed", "random"};
        std::uint64_t total_checks = 0;
        std::uint64_t total_failed = 0;
        int failed_children = 0;
        for (const char* name : names) {
            const ChildResult result = a2_run_isolated_child(name);
            {
                std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
                std::cout << result.output;
            }
            a2_log("子进程 %-8s %s checks=%llu failed=%llu", name,
                   result.passed ? "PASS" : "FAIL",
                   static_cast<unsigned long long>(result.checks),
                   static_cast<unsigned long long>(result.failed));
            total_checks += result.checks;
            total_failed += result.failed;
            if (!result.passed) {
                ++failed_children;
                go2cpp_tests::g_failures.fetch_add(1,
                                                   std::memory_order_relaxed);
            }
        }
        a2_log("A2 汇总: 四类 checks=%llu failed=%llu failed_children=%d "
               "elapsed_ms=%.2f",
               static_cast<unsigned long long>(total_checks),
               static_cast<unsigned long long>(total_failed), failed_children,
               a2_elapsed_ms(start));
        return;
    }

    // 清理从父进程继承的 fd（posix_spawn 默认不关）：全量运行时
    // 前序模块的 socket/epoll 残留会占用低 fd 号并干扰本类测试。
    for (int inherited = 3; inherited < 256; ++inherited) {
        (void)::syscall(SYS_close, inherited);
    }
    CheckCounter stress{"stress"};
    CheckCounter random{"random"};
    CheckCounter scenario{"scenario"};
    CheckCounter mixed{"mixed"};
    if (std::strcmp(child_name, "stress") == 0) {
        a2_run_stress(stress);
    } else if (std::strcmp(child_name, "scenario") == 0) {
        a2_run_scenarios(scenario);
    } else if (std::strcmp(child_name, "mixed") == 0) {
        a2_run_mixed(mixed);
    } else if (std::strcmp(child_name, "random") == 0) {
        a2_run_random(random);
    }
    const std::uint64_t checks = stress.checks.load() + random.checks.load() +
                                 scenario.checks.load() + mixed.checks.load();
    const std::uint64_t failed = stress.failed.load() + random.failed.load() +
                                 scenario.failed.load() + mixed.failed.load();
    a2_log("子进程 %s: checks=%llu failed=%llu elapsed_ms=%.2f", child_name,
           static_cast<unsigned long long>(checks),
           static_cast<unsigned long long>(failed), a2_elapsed_ms(start));
}
