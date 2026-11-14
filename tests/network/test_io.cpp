#include "go2cpp/io.hpp"
#include "go2cpp/io_backend.hpp"
#include "go2cpp/fiber.hpp"
#include "test_support.hpp"

#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using go2cpp::IOEvent;
using go2cpp::IOManager;
using go2cpp::IOWaitStatus;

bool wait_until(const std::atomic<bool>& flag,
                std::chrono::milliseconds timeout = 2s) {
#if defined(GO2CPP_TEST_HAS_VALGRIND)
    // Memcheck 会显著放大 Fiber/epoll 调度时间，但 watchdog 仍必须有界。
    if (RUNNING_ON_VALGRIND) {
        timeout *= 10;
    }
#endif
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!flag.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(100us);
    }
    return flag.load(std::memory_order_acquire);
}

/**
 * @brief 创建一对供 IOManager 测试使用的本地 socket。
 * @param fds 输出的两个文件描述符，成功时均为非负值。
 * @return 创建成功返回 true。
 */
bool make_pair(int (&fds)[2]) {
    return ::socketpair(AF_UNIX,
                        SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
                        0, fds) == 0;
}

bool wait_for_task_state(const std::shared_ptr<go2cpp::Task>& task,
                         go2cpp::GState expected,
                         std::chrono::milliseconds timeout = 2s) {
#if defined(GO2CPP_TEST_HAS_VALGRIND)
    if (RUNNING_ON_VALGRIND) {
        timeout *= 10;
    }
#endif
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (task && task->state() != expected &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(100us);
    }
    return task && task->state() == expected;
}

/**
 * @brief 关闭一个测试文件描述符并忽略已关闭错误。
 * @param fd 待关闭的文件描述符。
 * @return 无。
 */
void raw_close(int fd) {
    if (fd >= 0) {
        (void)::syscall(SYS_close, fd);
    }
}

/**
 * @brief 通过 IOManager 注销并关闭一对测试 socket。
 * @param manager 负责注销 FD 事件的 IOManager。
 * @param fds 待关闭的两个文件描述符。
 * @return 无。
 */
void close_pair(IOManager& manager, int (&fds)[2]) {
    // 注册表按 fd 分条：分别锁两个条带即可覆盖 NotifyClose 期间的代际保护。
    go2cpp::io::DescriptorGuard guard_a(fds[0]);
    go2cpp::io::DescriptorGuard guard_b(fds[1]);
    (void)manager.NotifyClose(fds[0]);
    (void)manager.NotifyClose(fds[1]);
    raw_close(fds[0]);
    raw_close(fds[1]);
    fds[0] = -1;
    fds[1] = -1;
}

/**
 * @brief 构造 IO 等待测试使用的单 Worker 配置。
 * @return 适合测试 Fiber 级等待的 SchedulerConfig 值。
 */
go2cpp::SchedulerConfig one_worker_config() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.max_workers = 1;
    return config;
}

/**
 * @brief 验证单 P 下的就绪、超时、取消和关闭结果。
 * @return 无；测试失败由统一断言统计。
 */
void test_single_p_and_wait_results() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());

    int cooperative[2]{-1, -1};
    GO2CPP_CHECK(make_pair(cooperative));
    std::atomic<bool> reader_entered{false};
    std::atomic<bool> reader_done{false};
    std::atomic<bool> writer_ran{false};
    std::atomic<IOWaitStatus> reader_status{IOWaitStatus::kError};

    manager.Go([&] {
        GO2CPP_CHECK(IOManager::Current() == &manager);
        reader_entered.store(true, std::memory_order_release);
        const auto result = manager.WaitFor(cooperative[0], IOEvent::kRead, 1s);
        reader_status.store(result.status, std::memory_order_release);
        if (result.ready()) {
            char byte = 0;
            GO2CPP_CHECK(::syscall(SYS_read, cooperative[0], &byte, 1) == 1);
            GO2CPP_CHECK(byte == 'x');
        }
        reader_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(reader_entered));
    manager.Go([&] {
        const char byte = 'x';
        GO2CPP_CHECK(::syscall(SYS_write, cooperative[1], &byte, 1) == 1);
        writer_ran.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(reader_done));
    GO2CPP_CHECK(writer_ran.load(std::memory_order_acquire));
    GO2CPP_CHECK(reader_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kReady);
    close_pair(manager, cooperative);

    int immediate[2]{-1, -1};
    GO2CPP_CHECK(make_pair(immediate));
    const char immediate_byte = 'i';
    GO2CPP_CHECK(::syscall(SYS_write, immediate[1], &immediate_byte, 1) == 1);
    std::atomic<bool> immediate_done{false};
    std::atomic<IOWaitStatus> immediate_status{IOWaitStatus::kError};
    manager.Go([&] {
        const auto result = manager.WaitFor(immediate[0], IOEvent::kRead, 1s);
        immediate_status.store(result.status, std::memory_order_release);
        immediate_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(immediate_done));
    GO2CPP_CHECK(immediate_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kReady);

    // timeout=0 仍然应先执行一次就绪探测，不应直接丢失已就绪的 FD。
    std::atomic<bool> zero_wait_done{false};
    std::atomic<bool> zero_any_done{false};
    std::atomic<bool> zero_many_done{false};
    std::atomic<IOWaitStatus> zero_wait_status{IOWaitStatus::kError};
    std::atomic<IOWaitStatus> zero_any_status{IOWaitStatus::kError};
    std::atomic<IOWaitStatus> zero_many_status{IOWaitStatus::kError};
    manager.Go([&] {
        zero_wait_status.store(
            manager.WaitFor(immediate[0], IOEvent::kRead,
                            IOManager::Duration::zero())
                .status,
            std::memory_order_release);
        zero_wait_done.store(true, std::memory_order_release);
    });
    manager.Go([&] {
        zero_any_status.store(
            manager.WaitAnyFor(
                         std::vector<go2cpp::IOWaitRequest>{
                             {immediate[0], IOEvent::kRead, {}}},
                         IOManager::Duration::zero())
                .status,
            std::memory_order_release);
        zero_any_done.store(true, std::memory_order_release);
    });
    manager.Go([&] {
        zero_many_status.store(
            manager.WaitManyFor(
                         std::vector<go2cpp::IOWaitRequest>{
                             {immediate[0], IOEvent::kRead, {}}},
                         IOManager::Duration::zero())
                .status,
            std::memory_order_release);
        zero_many_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(zero_wait_done));
    GO2CPP_CHECK(wait_until(zero_any_done));
    GO2CPP_CHECK(wait_until(zero_many_done));
    GO2CPP_CHECK(zero_wait_status.load(std::memory_order_acquire) ==
                 IOWaitStatus::kReady);
    GO2CPP_CHECK(zero_any_status.load(std::memory_order_acquire) ==
                 IOWaitStatus::kReady);
    GO2CPP_CHECK(zero_many_status.load(std::memory_order_acquire) ==
                 IOWaitStatus::kReady);
    close_pair(manager, immediate);

    int timeout_pair[2]{-1, -1};
    GO2CPP_CHECK(make_pair(timeout_pair));
    std::atomic<bool> timeout_done{false};
    std::atomic<IOWaitStatus> timeout_status{IOWaitStatus::kError};
    manager.Go([&] {
        const auto result = manager.WaitFor(timeout_pair[0], IOEvent::kRead,
                                            10ms);
        timeout_status.store(result.status, std::memory_order_release);
        timeout_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(timeout_done));
    GO2CPP_CHECK(timeout_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kTimeout);
    close_pair(manager, timeout_pair);

    int context_pair[2]{-1, -1};
    GO2CPP_CHECK(make_pair(context_pair));
    auto cancellation = go2cpp::WithCancel(go2cpp::Background());
    std::atomic<bool> context_entered{false};
    std::atomic<bool> context_done{false};
    std::atomic<IOWaitStatus> context_status{IOWaitStatus::kError};
    manager.Go([&] {
        context_entered.store(true, std::memory_order_release);
        const auto result = manager.Wait(context_pair[0], IOEvent::kRead,
                                         std::nullopt, cancellation.first);
        context_status.store(result.status, std::memory_order_release);
        context_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(context_entered));
    cancellation.second();
    GO2CPP_CHECK(wait_until(context_done));
    GO2CPP_CHECK(context_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kCancelled);
    close_pair(manager, context_pair);

    int cancelled_pair[2]{-1, -1};
    GO2CPP_CHECK(make_pair(cancelled_pair));
    std::atomic<bool> cancel_entered{false};
    std::atomic<bool> cancel_done{false};
    std::atomic<IOWaitStatus> cancel_status{IOWaitStatus::kError};
    manager.Go([&] {
        cancel_entered.store(true, std::memory_order_release);
        const auto result = manager.Wait(cancelled_pair[0], IOEvent::kRead);
        cancel_status.store(result.status, std::memory_order_release);
        cancel_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(cancel_entered));
    const auto cancel_deadline = std::chrono::steady_clock::now() + 1s;
    while (!manager.Cancel(cancelled_pair[0], IOEvent::kRead) &&
           !cancel_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < cancel_deadline) {
        go2cpp_tests::yield_for_watchdog();
    }
    GO2CPP_CHECK(wait_until(cancel_done));
    GO2CPP_CHECK(cancel_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kCancelled);
    close_pair(manager, cancelled_pair);

    int closed_pair[2]{-1, -1};
    GO2CPP_CHECK(make_pair(closed_pair));
    std::atomic<bool> close_entered{false};
    std::atomic<bool> close_done{false};
    std::atomic<IOWaitStatus> close_status{IOWaitStatus::kError};
    manager.Go([&] {
        close_entered.store(true, std::memory_order_release);
        const auto result = manager.Wait(closed_pair[0], IOEvent::kRead);
        close_status.store(result.status, std::memory_order_release);
        close_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(close_entered));
    const auto close_deadline = std::chrono::steady_clock::now() + 1s;
    while (!manager.NotifyClose(closed_pair[0]) &&
           !close_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < close_deadline) {
        go2cpp_tests::yield_for_watchdog();
    }
    raw_close(closed_pair[0]);
    closed_pair[0] = -1;
    GO2CPP_CHECK(wait_until(close_done));
    GO2CPP_CHECK(close_status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kClosed);
    close_pair(manager, closed_pair);

    manager.Shutdown();
}

/**
 * @brief 验证 IOManager 关闭时能唤醒无限等待的 Fiber。
 * @return 无；测试失败由统一断言统计。
 */
void test_shutdown_wakes_infinite_wait() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));
    std::atomic<bool> entered{false};
    std::atomic<bool> returned{false};
    std::atomic<IOWaitStatus> status{IOWaitStatus::kError};
    manager.Go([&] {
        entered.store(true, std::memory_order_release);
        const auto result = manager.Wait(fds[0], IOEvent::kRead);
        status.store(result.status, std::memory_order_release);
        returned.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(entered));
    std::this_thread::sleep_for(2ms);
    manager.Shutdown();
    GO2CPP_CHECK(returned.load(std::memory_order_acquire));
    GO2CPP_CHECK(status.load(std::memory_order_acquire) ==
                  IOWaitStatus::kCancelled);
    raw_close(fds[0]);
    raw_close(fds[1]);
}

/**
 * @brief 验证嵌套 Fiber 的 IO 超时和唤醒状态能向父级传播。
 * @return 无；测试失败由统一断言统计。
 */
void test_nested_fiber_io_propagation() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));

    std::atomic<int> stage{0};
    std::atomic<bool> parent_done{false};
    auto parent = manager.Go([&] {
        go2cpp::Fiber outer([&] {
            go2cpp::Fiber inner([&] {
                stage.store(1, std::memory_order_release);
                const auto result = manager.WaitFor(fds[0], IOEvent::kRead,
                                                    1s);
                GO2CPP_CHECK(result.status == IOWaitStatus::kReady);
                stage.store(2, std::memory_order_release);
            });
            // inner 的 IO park 必须沿 inner -> outer -> Task Fiber 的父链
            // 传播；唤醒后 inner 先继续，不能跳过 outer 直接结束任务。
            GO2CPP_CHECK(inner.resume());
            GO2CPP_CHECK(stage.load(std::memory_order_acquire) == 2);
            stage.store(3, std::memory_order_release);
        });
        GO2CPP_CHECK(outer.resume());
        GO2CPP_CHECK(stage.load(std::memory_order_acquire) == 3);
        parent_done.store(true, std::memory_order_release);
    });

    GO2CPP_REQUIRE_EVENTUALLY(
        stage.load(std::memory_order_acquire) == 1, 1s);
    const char byte = 'n';
    GO2CPP_CHECK(::syscall(SYS_write, fds[1], &byte, 1) == 1);
    GO2CPP_CHECK(parent->wait_for(1s));
    GO2CPP_CHECK(parent_done.load(std::memory_order_acquire));
    GO2CPP_CHECK(stage.load(std::memory_order_acquire) == 3);

    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证 FD 就绪与超时同时发生时不会丢失或重复唤醒。
 * @return 无；测试失败由统一断言统计。
 */
void test_readiness_timeout_race() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 4;
    config.max_workers = 4;
    IOManager manager(config);
    GO2CPP_CHECK(manager.Start());

    int kRounds = 10000;
    constexpr int kBatch = 32;
#if defined(GO2CPP_TEST_HAS_VALGRIND)
    if (RUNNING_ON_VALGRIND) {
        // Keep the same ready/timeout/cleanup state machine under Memcheck,
        // while avoiding an hours-long run caused only by instrumentation.
        kRounds = 1000;
    }
#endif
    std::atomic<int> ready{0};
    std::atomic<int> timed_out{0};
    std::atomic<int> invalid{0};

    for (int base = 0; base < kRounds; base += kBatch) {
        const int count = std::min(kBatch, kRounds - base);
        std::vector<std::pair<int, int>> pairs;
        pairs.reserve(static_cast<std::size_t>(count));
        std::atomic<int> done{0};
        for (int index = 0; index < count; ++index) {
            int fds[2]{-1, -1};
            GO2CPP_CHECK(make_pair(fds));
            pairs.emplace_back(fds[0], fds[1]);
            const int read_fd = fds[0];
            manager.Go([&, read_fd] {
                auto io_timeout = 2ms;
#if defined(GO2CPP_TEST_HAS_VALGRIND)
                if (RUNNING_ON_VALGRIND) {
                    io_timeout = 20ms;
                }
#endif
                const auto result =
                    manager.WaitFor(read_fd, IOEvent::kRead, io_timeout);
                if (result.status == IOWaitStatus::kReady) {
                    ready.fetch_add(1, std::memory_order_relaxed);
                } else if (result.status == IOWaitStatus::kTimeout) {
                    timed_out.fetch_add(1, std::memory_order_relaxed);
                } else {
                    invalid.fetch_add(1, std::memory_order_relaxed);
                }
                done.fetch_add(1, std::memory_order_release);
            });
        }

        for (int index = 0; index < count; index += 2) {
            const char byte = 'r';
            (void)::syscall(SYS_write, pairs[static_cast<std::size_t>(index)].second,
                            &byte, 1);
        }

        // Memcheck 会显著放大自定义 Fiber 上下文与 epoll 的切换成本；
        // 这里的 watchdog 只用于防止永久挂起，不应把检测器的调度
        // 放大误报为 IO 状态机失败。
        auto watchdog_timeout = 2s;
#if defined(GO2CPP_TEST_HAS_VALGRIND)
        if (RUNNING_ON_VALGRIND) {
            watchdog_timeout *= 20;
        }
#endif
        const auto watchdog = std::chrono::steady_clock::now() +
                              watchdog_timeout;
        while (done.load(std::memory_order_acquire) != count &&
               std::chrono::steady_clock::now() < watchdog) {
            std::this_thread::sleep_for(100us);
        }
        GO2CPP_CHECK(done.load(std::memory_order_acquire) == count);
        for (const auto& pair : pairs) {
            (void)manager.NotifyClose(pair.first);
            (void)manager.NotifyClose(pair.second);
            raw_close(pair.first);
            raw_close(pair.second);
        }
    }

    GO2CPP_CHECK(invalid.load(std::memory_order_acquire) == 0);
    GO2CPP_CHECK(ready.load(std::memory_order_acquire) +
                      timed_out.load(std::memory_order_acquire) ==
                  kRounds);
    manager.Shutdown();
}

/**
 * @brief 验证顺序等待、伪唤醒和代际标记处理。
 * @return 无；测试失败由统一断言统计。
 */
void test_sequential_and_spurious_waits() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));
    const char byte = 's';
    GO2CPP_CHECK(::syscall(SYS_write, fds[1], &byte, 1) == 1);
    std::atomic<bool> second_entered{false};
    auto waiter = manager.Go([&] {
        GO2CPP_CHECK(manager.WaitFor(fds[0], IOEvent::Read, 1s).ready());
        char received = 0;
        GO2CPP_CHECK(::syscall(SYS_read, fds[0], &received, 1) == 1);
        second_entered.store(true, std::memory_order_release);
        GO2CPP_CHECK(manager.WaitFor(fds[0], IOEvent::Read, 20ms).status ==
                     IOWaitStatus::Timeout);
    });
    GO2CPP_CHECK(wait_until(second_entered));
    for (int index = 0; index < 16; ++index) {
        (void)manager.scheduler().wake(waiter);
        std::this_thread::sleep_for(100us);
    }
    GO2CPP_CHECK(waiter->wait_for(1s));
    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证同一 fd 上多个等待者在部分读取后仍能依次被唤醒。
 * @details epoll 使用水平触发时，第一个 Fiber 只消费一个字节后，剩余可读数据仍应使第二个等待者被唤醒。
 * @return 无，失败由测试统计器统一报告。
 */
void test_multiple_waiters_same_fd_level_trigger() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 2;
    config.max_workers = 2;
    IOManager manager(config);
    GO2CPP_CHECK(manager.Start());

    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));
    std::atomic<int> entered{0};
    std::atomic<int> ready_count{0};
    std::atomic<int> read_count{0};

    auto waiter = [&](int index) {
        (void)index;
        entered.fetch_add(1, std::memory_order_release);
        const auto result = manager.WaitFor(fds[0], IOEvent::Read, 1s);
        if (result.status != IOWaitStatus::Ready) {
            return;
        }
        ready_count.fetch_add(1, std::memory_order_relaxed);
        char byte = 0;
        if (::syscall(SYS_read, fds[0], &byte, 1) == 1) {
            read_count.fetch_add(1, std::memory_order_relaxed);
        }
    };
    auto first = manager.Go([&] { waiter(0); });
    auto second = manager.Go([&] { waiter(1); });
    GO2CPP_CHECK(wait_for_task_state(first, go2cpp::GState::Waiting));
    GO2CPP_CHECK(wait_for_task_state(second, go2cpp::GState::Waiting));
    GO2CPP_CHECK(entered.load(std::memory_order_acquire) == 2);

    const char bytes[2] = {'a', 'b'};
    GO2CPP_CHECK(::syscall(SYS_write, fds[1], bytes, sizeof(bytes)) == 2);
    GO2CPP_CHECK(first->wait_for(2s));
    GO2CPP_CHECK(second->wait_for(2s));
    GO2CPP_CHECK(ready_count.load(std::memory_order_acquire) == 2);
    GO2CPP_CHECK(read_count.load(std::memory_order_acquire) == 2);

    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证同一 fd 的读写 interest 收缩不会遗留另一方向的 epoll 注册。
 * @details 先同时注册 READ/WRITE，等待立即就绪的 WRITE 完成，再写入 READ
 *          数据；单 P 单 worker 下必须在有界时间内恢复读 Fiber，不能因旧
 *          interest 未收缩而在 poller 中忙循环。
 */
void test_dual_interest_shrink() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_REQUIRE(make_pair(fds));
    std::atomic<bool> read_entered{false};
    std::atomic<bool> write_done{false};
    std::atomic<bool> read_done{false};
    std::atomic<IOWaitStatus> read_status{IOWaitStatus::kError};
    std::atomic<IOWaitStatus> write_status{IOWaitStatus::kError};
    auto reader = manager.Go([&] {
        read_entered.store(true, std::memory_order_release);
        const auto result = manager.WaitFor(fds[0], IOEvent::kRead, 1s);
        read_status.store(result.status, std::memory_order_release);
        if (result.ready()) {
            char byte = 0;
            GO2CPP_CHECK(::syscall(SYS_read, fds[0], &byte, 1) == 1 && byte == 'r');
        }
        read_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(read_entered));
    auto writer = manager.Go([&] {
        const auto result = manager.WaitFor(fds[0], IOEvent::kWrite, 1s);
        write_status.store(result.status, std::memory_order_release);
        write_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(write_done));
    GO2CPP_CHECK(write_status.load(std::memory_order_acquire) == IOWaitStatus::kReady);
    const char byte = 'r';
    GO2CPP_CHECK(::syscall(SYS_write, fds[1], &byte, 1) == 1);
    GO2CPP_CHECK(wait_until(read_done));
    GO2CPP_CHECK(read_status.load(std::memory_order_acquire) == IOWaitStatus::kReady);
    GO2CPP_CHECK(reader->wait_for(1s));
    GO2CPP_CHECK(writer->wait_for(1s));
    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证零超时仍执行非阻塞就绪探测，而不是无条件返回超时。
 * @return 无，失败由测试统计器统一报告。
 */
void test_immediate_readiness_probe() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));
    const char byte = 'x';
    GO2CPP_CHECK(::syscall(SYS_write, fds[1], &byte, 1) == 1);
    std::atomic<IOWaitStatus> single_status{IOWaitStatus::kError};
    std::atomic<std::size_t> any_index{static_cast<std::size_t>(-1)};
    std::atomic<int> many_count{-1};
    auto single = manager.Go([&] {
        single_status.store(manager.WaitFor(fds[0], IOEvent::Read, 0ms).status,
                            std::memory_order_release);
    });
    GO2CPP_CHECK(single->wait_for(2s));
    GO2CPP_CHECK(single_status.load(std::memory_order_acquire) ==
                 IOWaitStatus::Ready);

    std::vector<go2cpp::IOWaitRequest> requests{
        go2cpp::IOWaitRequest{fds[0], IOEvent::Read, {}},
        go2cpp::IOWaitRequest{fds[1], IOEvent::Write, {}}};
    auto any = manager.Go([&] {
        any_index.store(manager.WaitAnyFor(requests, 0ms).index,
                        std::memory_order_release);
    });
    GO2CPP_CHECK(any->wait_for(2s));
    GO2CPP_CHECK(any_index.load(std::memory_order_acquire) < 2U);

    auto many = manager.Go([&] {
        const auto result = manager.WaitManyFor(requests, 0ms);
        many_count.store(static_cast<int>(result.ready_indices.size()),
                         std::memory_order_release);
    });
    GO2CPP_CHECK(many->wait_for(2s));
    GO2CPP_CHECK(many_count.load(std::memory_order_acquire) == 2);

    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证 FD 代际复用及跨 IOManager 关闭时的隔离。
 * @return 无；测试失败由统一断言统计。
 */
void test_generation_reuse_and_cross_manager_close() {
    IOManager first(one_worker_config());
    IOManager second(one_worker_config());
    GO2CPP_CHECK(first.Start());
    GO2CPP_CHECK(second.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));
    const int target = fds[0];
    const auto old_token = go2cpp::io::DescriptorGuard::Capture(target);
    std::atomic<int> entered{0};
    auto one = first.Go([&] {
        entered.fetch_add(1, std::memory_order_release);
        GO2CPP_CHECK(first.Wait(target, IOEvent::Read).status == IOWaitStatus::Closed);
    });
    auto two = second.Go([&] {
        entered.fetch_add(1, std::memory_order_release);
        GO2CPP_CHECK(second.Wait(target, IOEvent::Read).status == IOWaitStatus::Closed);
    });
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while ((entered.load(std::memory_order_acquire) != 2 ||
            one->state() != go2cpp::GState::Waiting ||
            two->state() != go2cpp::GState::Waiting) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(100us);
    }
    GO2CPP_CHECK(entered.load(std::memory_order_acquire) == 2);
    {
        go2cpp::io::DescriptorGuard guard(target);
        IOManager::NotifyCloseAll(target);
        raw_close(target);
        fds[0] = -1;
    }
    GO2CPP_CHECK(one->wait_for(1s));
    GO2CPP_CHECK(two->wait_for(1s));
    GO2CPP_CHECK(!old_token->valid());
    int replacement[2]{-1, -1};
    GO2CPP_CHECK(make_pair(replacement));
    {
        go2cpp::io::DescriptorGuard guard(target);
        if (replacement[0] != target) {
            IOManager::NotifyCloseAll(target);
            GO2CPP_CHECK(::syscall(SYS_dup2, replacement[0], target) == target);
        }
    }
    auto stale = first.Go([&] {
        const auto result = first.wait(target, IOEvent::Read, std::nullopt,
                                        {}, old_token);
        GO2CPP_CHECK(result.status == IOWaitStatus::Error);
        GO2CPP_CHECK(result.system_error == EBADF);
    });
    GO2CPP_CHECK(stale->wait_for(1s));
    if (replacement[0] != target) {
        IOManager::NotifyCloseAll(target);
        raw_close(target);
    }
    close_pair(first, replacement);
    close_pair(first, fds);
    first.Shutdown();
    second.Shutdown();
}

/**
 * @brief 验证 WaitAnyFor 与 WaitManyFor 的多 FD 结果收集。
 * @return 无；测试失败由统一断言统计。
 */
void test_wait_any_and_wait_many() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());

    int first[2]{-1, -1};
    int second[2]{-1, -1};
    GO2CPP_CHECK(make_pair(first));
    GO2CPP_CHECK(make_pair(second));

    const std::vector<go2cpp::IOWaitRequest> requests{
        {first[0], IOEvent::kRead, {}},
        {second[0], IOEvent::kRead, {}},
    };
    std::atomic<bool> any_done{false};
    go2cpp::IOWaitAnyResult any_result;
    auto any_task = manager.Go([&] {
        any_result = manager.WaitAnyFor(requests, 1s);
        any_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_for_task_state(any_task, go2cpp::GState::Waiting));
    const char one = '1';
    GO2CPP_CHECK(::syscall(SYS_write, second[1], &one, 1) == 1);
    GO2CPP_CHECK(wait_until(any_done));
    GO2CPP_CHECK(any_result.ready());
    GO2CPP_CHECK(any_result.index == 1);
    GO2CPP_CHECK(any_result.fd == second[0]);
    GO2CPP_CHECK(any_result.event == IOEvent::kRead);

    char consumed = 0;
    GO2CPP_CHECK(::syscall(SYS_read, second[0], &consumed, 1) == 1);

    const char first_byte = 'a';
    const char second_byte = 'b';
    // 先把两个 fd 都写满，再启动 WaitMany。
    // 为什么：WaitManyFor 的语义是「任一节点完成就返回当前已就绪的集合」
    // （实现里是 `while (!has_terminal())`），不是「等全部就绪」。如果先启动
    // 等待、再依次写两个 fd，Fiber 可能在第二个 write 之前就被第一个唤醒，
    // 导致 ready_indices 只有 1 个 —— 这是测试自身的竞态，不是实现缺陷。
    // 先写满再等，注册后的零超时 poll 能确定性地看到两个都就绪。
    GO2CPP_CHECK(::syscall(SYS_write, first[1], &first_byte, 1) == 1);
    GO2CPP_CHECK(::syscall(SYS_write, second[1], &second_byte, 1) == 1);
    std::atomic<bool> many_done{false};
    go2cpp::IOWaitManyResult many_result;
    auto many_task = manager.Go([&] {
        many_result = manager.WaitManyFor(requests, 1s);
        many_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(many_done));
    GO2CPP_CHECK(many_result.ready());
    GO2CPP_CHECK(many_result.ready_indices.size() == 2);
    GO2CPP_CHECK(many_result.ready_indices[0] == 0);
    GO2CPP_CHECK(many_result.ready_indices[1] == 1);

    std::atomic<bool> duplicate_done{false};
    manager.Go([&] {
        const std::vector<go2cpp::IOWaitRequest> duplicate{
            {first[0], IOEvent::kRead, {}},
            {first[0], IOEvent::kRead, {}},
        };
        const auto duplicate_result = manager.WaitManyFor(duplicate, 10ms);
        GO2CPP_CHECK(duplicate_result.status == IOWaitStatus::kError);
        GO2CPP_CHECK(duplicate_result.system_error == EINVAL);
        duplicate_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(duplicate_done));

    std::atomic<bool> invalid_done{false};
    manager.Go([&] {
        const std::vector<go2cpp::IOWaitRequest> mixed_invalid{
            {first[0], IOEvent::kRead, {}},
            {-1, IOEvent::kRead, {}},
        };
        const auto invalid_result = manager.WaitManyFor(mixed_invalid, 10ms);
        GO2CPP_CHECK(invalid_result.status == IOWaitStatus::kError);
        GO2CPP_CHECK(invalid_result.system_error == EBADF);
        invalid_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(invalid_done));

    const auto native_result = manager.WaitAnyFor(requests, 1ms);
    GO2CPP_CHECK(native_result.status == IOWaitStatus::kError);
    GO2CPP_CHECK(native_result.system_error == EPERM);

    close_pair(manager, first);
    close_pair(manager, second);
    manager.Shutdown();
}

/**
 * @brief 重复验证多路等待在“注册后立即已有数据”场景不会丢失队头节点。
 * @details 该场景会同时触发 WaitMany 的零超时补采样和 epoll poller，
 *          专门覆盖等待节点操作生命周期与队列摘取顺序的竞态。
 * @return 无；失败由统一断言统计。
 */
void test_wait_many_immediate_ready_race() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    constexpr int kIterations = 1000;
    for (int iteration = 0; iteration < kIterations; ++iteration) {
        int first[2]{-1, -1};
        int second[2]{-1, -1};
        GO2CPP_CHECK(make_pair(first));
        GO2CPP_CHECK(make_pair(second));
        const char first_byte = static_cast<char>('a' + iteration % 26);
        const char second_byte = static_cast<char>('A' + iteration % 26);
        GO2CPP_CHECK(::syscall(SYS_write, first[1], &first_byte, 1) == 1);
        GO2CPP_CHECK(::syscall(SYS_write, second[1], &second_byte, 1) == 1);

        std::atomic<int> ready_count{0};
        auto task = manager.Go([&] {
            const std::vector<go2cpp::IOWaitRequest> requests{
                {first[0], IOEvent::kRead, {}},
                {second[0], IOEvent::kRead, {}},
            };
            const auto result = manager.WaitManyFor(requests, 2s);
            ready_count.store(
                result.ready() ? static_cast<int>(result.ready_indices.size())
                               : -1,
                std::memory_order_release);
            char value = 0;
            if (result.ready()) {
                for (const auto index : result.ready_indices) {
                    (void)::syscall(SYS_read,
                                    index == 0 ? first[0] : second[0], &value,
                                    1);
                }
            }
        });
        GO2CPP_CHECK(task->wait_for(3s));
        GO2CPP_CHECK(ready_count.load(std::memory_order_acquire) == 2);
        close_pair(manager, first);
        close_pair(manager, second);
    }
    manager.Shutdown();
}

/**
 * @brief 验证多路等待对 Context 取消和 FD 关闭的响应。
 * @return 无；测试失败由统一断言统计。
 */
void test_wait_any_cancellation_and_close() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int first[2]{-1, -1};
    int second[2]{-1, -1};
    GO2CPP_CHECK(make_pair(first));
    GO2CPP_CHECK(make_pair(second));
    const std::vector<go2cpp::IOWaitRequest> requests{
        {first[0], IOEvent::kRead, {}},
        {second[0], IOEvent::kRead, {}},
    };

    auto cancellation = go2cpp::WithCancel(go2cpp::Background());
    std::atomic<bool> cancelled_done{false};
    go2cpp::IOWaitAnyResult cancelled_result;
    manager.Go([&] {
        cancelled_result = manager.WaitAny(requests, std::nullopt,
                                            cancellation.first);
        cancelled_done.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(2ms);
    cancellation.second();
    GO2CPP_CHECK(wait_until(cancelled_done));
    GO2CPP_CHECK(cancelled_result.status == IOWaitStatus::kCancelled);

    std::atomic<bool> closed_done{false};
    go2cpp::IOWaitAnyResult closed_result;
    manager.Go([&] {
        closed_result = manager.WaitAnyFor(requests, 1s);
        closed_done.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(2ms);
    GO2CPP_CHECK(manager.NotifyClose(first[0]));
    raw_close(first[0]);
    first[0] = -1;
    GO2CPP_CHECK(wait_until(closed_done));
    GO2CPP_CHECK(closed_result.status == IOWaitStatus::kClosed);
    GO2CPP_CHECK(closed_result.system_error == EBADF);

    std::atomic<bool> timeout_done{false};
    go2cpp::IOWaitManyResult timeout_result;
    manager.Go([&] {
        timeout_result = manager.WaitManyFor(
            std::vector<go2cpp::IOWaitRequest>{
                {second[0], IOEvent::kRead, {}},
            },
            5ms);
        timeout_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(timeout_done));
    GO2CPP_CHECK(timeout_result.status == IOWaitStatus::kTimeout);

    const auto empty = manager.WaitAnyFor({}, 1ms);
    GO2CPP_CHECK(empty.status == IOWaitStatus::kError);
    GO2CPP_CHECK(empty.system_error == EINVAL);

    close_pair(manager, first);
    close_pair(manager, second);
    manager.Shutdown();
}


/**
 * @brief 等待一个谓词在超时内成立（100us 轮询）。
 * @param predicate 待等待的谓词；返回 true 表示成立。
 * @param timeout 最长等待时间。
 * @return 谓词是否在超时内成立。
 */
template <typename Predicate>
bool wait_until_condition(Predicate predicate,
                          std::chrono::milliseconds timeout = 2s) {
#if defined(GO2CPP_TEST_HAS_VALGRIND)
    if (RUNNING_ON_VALGRIND) {
        timeout *= 10;
    }
#endif
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return predicate();
        }
        std::this_thread::sleep_for(100us);
    }
    return true;
}

/**
 * @brief 故障注入后端：按需让 wait() 返回 -EINVAL（A4 P1-1 的回归夹具）。
 * @details 其余调用全部转发给真实后端。注入的失败可以带一段睡眠，用来
 *          模拟「内核返回错误之前已经过去了一段时间」，从而验证错误路径
 *          上的 expire_timers 是否先把到期等待者结算掉。
 */
class FaultyWaitBackend final : public go2cpp::io::IOBackend {
public:
    explicit FaultyWaitBackend(go2cpp::io::IOBackendPtr inner)
        : inner_(std::move(inner)) {}

    bool initialize(int* error) noexcept override {
        return inner_ && inner_->initialize(error);
    }
    // 能力查询必须透传：IOManager 依据零兴趣注册能力决定「保留注册」还是
    // 「DEL 后删除槽位」，漏掉会让夹具走不到 P1-1 的坏 fd 保留下沉路径。
    bool supports_zero_interest() const noexcept override {
        return inner_ && inner_->supports_zero_interest();
    }
    bool supports_one_shot() const noexcept override {
        return inner_ && inner_->supports_one_shot();
    }
    int add_or_modify(SocketHandle fd, std::uint32_t interest,
                      std::uint64_t token, bool modify) noexcept override {
        return inner_ ? inner_->add_or_modify(fd, interest, token, modify)
                      : ENODEV;
    }
    int remove(SocketHandle fd) noexcept override {
        return inner_ ? inner_->remove(fd) : 0;
    }
    int wait(go2cpp::io::BackendEvent* output, std::size_t capacity,
             int timeout_ms) noexcept override {
        if (failures_.load(std::memory_order_acquire) > 0) {
            failures_.fetch_sub(1, std::memory_order_acq_rel);
            if (fail_sleep_ms_ > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(fail_sleep_ms_));
            }
            return -EINVAL;
        }
        return inner_ ? inner_->wait(output, capacity, timeout_ms) : -ENODEV;
    }
    void wake() noexcept override {
        if (inner_) {
            inner_->wake();
        }
    }
    void drain_wake() noexcept override {
        if (inner_) {
            inner_->drain_wake();
        }
    }
    void shutdown() noexcept override {
        if (inner_) {
            inner_->shutdown();
        }
    }

    /// 让接下来的 count 次 wait 返回 -EINVAL；sleep_ms > 0 时先睡再失败。
    void fail_next_wait(int count, int sleep_ms = 0) noexcept {
        fail_sleep_ms_ = sleep_ms;
        failures_.store(count, std::memory_order_release);
    }

private:
    go2cpp::io::IOBackendPtr inner_;
    std::atomic<int> failures_{0};
    int fail_sleep_ms_{0};
};

/**
 * @brief A4 P1-1 回归：后端 wait 失败不能冻结超时，也不能永久停摆。
 * @details 复现步骤：
 *   1. 注册一个 5ms 超时的读等待；
 *   2. raw close 该 fd（绕过 NotifyClose），制造「后端注册表残留已关闭
 *      fd」——Windows 上正是 WSAPoll 返回 WSAEINVAL 的现场；
 *   3. 让下一次 wait 先睡 10ms 再返回 -EINVAL：此时等待者 deadline 已过；
 *   4. 提交空任务唤醒 worker，使其重新进入 poll。
 * 断言：等待者以 kTimeout（错误路径先结算了定时器）完成；此后同一
 * manager 仍能正常等待（坏 fd 被重扫剔除、poller 没有 fail-stop）。
 */
void test_poll_error_recovers_and_expires_timers() {
    auto inner = go2cpp::io::CreateBackend();
    GO2CPP_CHECK(static_cast<bool>(inner));
    if (!inner) {
        return;
    }
    auto faulty = std::make_shared<FaultyWaitBackend>(std::move(inner));
    IOManager manager(one_worker_config(), faulty);
    GO2CPP_CHECK(manager.Start());

    int stale[2]{-1, -1};
    GO2CPP_CHECK(make_pair(stale));
    std::atomic<bool> stale_done{false};
    go2cpp::IOWaitResult stale_result;
    manager.Go([&] {
        stale_result = manager.WaitFor(stale[0], IOEvent::kRead, 5ms);
        stale_done.store(true, std::memory_order_release);
    });
    // 等注册真正落到条带表，确保故障注入发生在 park 之后。
    GO2CPP_CHECK(wait_until_condition(
        [&] { return manager.DebugSnapshot().slots_with_waiters != 0; }));
    // raw close：不经过 NotifyClose，slot.registered 仍为 true。
    raw_close(stale[0]);
    stale[0] = -1;
    // 下一次 wait 睡 10ms 再失败：5ms deadline 必已先过期。
    faulty->fail_next_wait(1, 10);
    manager.Go([] {});  // 唤醒阻塞在后端 wait 里的 worker
    GO2CPP_CHECK(wait_until(stale_done));
    // 修复前：wait 失败直接返回 -1，expire_timers 被跳过 -> 永远等不到
    // 5ms 超时；修复后错误路径先结算定时器，得到 kTimeout。
    GO2CPP_CHECK(stale_result.status == IOWaitStatus::kTimeout);
    // 先等坏 slot 被 prune 剔除，再创建新 socketpair：否则新 fd 可能复用
    // 刚关闭的 fd 号，让 descriptor_is_open 把坏 slot 误判为仍然有效。
    GO2CPP_CHECK(wait_until_condition(
        [&] { return manager.DebugSnapshot().fd_slots == 0; }));
    // 修复前 poller 还会停在「已注册但已关闭」的 fd 上反复失败；修复后
    // 剔除坏 fd 并重试，管理器仍能服务新的等待。
    int fresh[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fresh));
    std::atomic<bool> fresh_done{false};
    go2cpp::IOWaitResult fresh_result;
    manager.Go([&] {
        fresh_result = manager.WaitFor(fresh[0], IOEvent::kRead, 10ms);
        fresh_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(fresh_done));
    GO2CPP_CHECK(fresh_result.status == IOWaitStatus::kTimeout);
    close_pair(manager, fresh);
    if (stale[1] >= 0) {
        raw_close(stale[1]);
        stale[1] = -1;
    }
    manager.Shutdown();
}

/**
 * @brief A4 P1-2 回归：无等待者的 HUP 必须注销注册，不能忙循环。
 * @details 复现步骤：
 *   1. 注册读等待者后取消它——等待队列为空，但 epoll 仍保留 events=0
 *      注册（update_interest_locked 的「保留注册」路径）；
 *   2. 关闭对端（对端 RST/HUP）且不再读该 fd；
 *   3. 断言条带槽位被删到 0：旧实现 slot.interest 停在 READ，HUP 判据
 *      永不命中，槽位与内核注册永久保留并每轮重报；
 *   4. 断言 HUP 后 200ms 内进程 CPU 增量很小（旧实现 poller 100% 忙循环）。
 */
void test_hangup_without_waiter_unregisters() {
    IOManager manager(one_worker_config());
    GO2CPP_CHECK(manager.Start());
    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));

    std::atomic<bool> wait_done{false};
    go2cpp::IOWaitResult wait_result;
    manager.Go([&] {
        wait_result = manager.WaitFor(fds[0], IOEvent::kRead, 5s);
        wait_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until_condition(
        [&] { return manager.DebugSnapshot().slots_with_waiters != 0; }));
    GO2CPP_CHECK(manager.cancel(fds[0], IOEvent::kRead));
    GO2CPP_CHECK(wait_until(wait_done));
    GO2CPP_CHECK(wait_result.status == IOWaitStatus::kCancelled);
    GO2CPP_CHECK(manager.DebugSnapshot().fd_slots == 1);

    // 关闭对端制造 EPOLLHUP/POLLHUP；本地端保持打开且不再读。
    raw_close(fds[1]);
    fds[1] = -1;
    const std::clock_t cpu_begin = std::clock();
    std::this_thread::sleep_for(200ms);
    const std::clock_t cpu_end = std::clock();
    // 修复后：ERR/HUP 判据命中（interest 已归零/队列为空）-> DEL + 删槽。
    GO2CPP_CHECK(wait_until_condition(
        [&] { return manager.DebugSnapshot().fd_slots == 0; }));
    // 200ms 窗口内旧实现跑满一个核（约 200ms CPU），修复后趋近 0。
    // Valgrind 会放大调度开销，只在原生运行时断言。
#if defined(GO2CPP_TEST_HAS_VALGRIND)
    if (!RUNNING_ON_VALGRIND) {
        GO2CPP_CHECK(cpu_end - cpu_begin <
                     static_cast<std::clock_t>(CLOCKS_PER_SEC / 5));
    }
#else
    GO2CPP_CHECK(cpu_end - cpu_begin <
                 static_cast<std::clock_t>(CLOCKS_PER_SEC / 5));
#endif
    (void)manager.NotifyClose(fds[0]);
    raw_close(fds[0]);
    fds[0] = -1;
    manager.Shutdown();
}

/**
 * @brief A4 P1-3 回归：allow_idle_shrink=true 时必须有独立 poller 线程。
 * @details 调度器在该配置下显式禁止 worker 进入 idle poller（见
 *          src/concurrency/scheduler.cpp）；若 IOManager 仍把轮询交给
 *          worker，就没有任何线程驱动 epoll，IO 与超时全停。断言构造期
 *          强制 worker_polling=false，且超时与就绪仍被独立 poller 驱动。
 */
void test_allow_idle_shrink_keeps_poller_thread() {
    go2cpp::SchedulerConfig config = one_worker_config();
    config.allow_idle_shrink = true;
    IOManager manager(config);
    GO2CPP_CHECK(manager.Start());
    GO2CPP_CHECK(!manager.DebugSnapshot().worker_polling);

    int fds[2]{-1, -1};
    GO2CPP_CHECK(make_pair(fds));

    std::atomic<bool> timeout_done{false};
    go2cpp::IOWaitResult timeout_result;
    manager.Go([&] {
        timeout_result = manager.WaitFor(fds[0], IOEvent::kRead, 20ms);
        timeout_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(timeout_done));
    GO2CPP_CHECK(timeout_result.status == IOWaitStatus::kTimeout);

    // 就绪事件同样必须由 poller 线程投递（worker 不会自己进 epoll）。
    GO2CPP_CHECK(::write(fds[1], "x", 1) == 1);
    std::atomic<bool> ready_done{false};
    go2cpp::IOWaitResult ready_result;
    manager.Go([&] {
        ready_result = manager.WaitFor(fds[0], IOEvent::kRead, 1s);
        ready_done.store(true, std::memory_order_release);
    });
    GO2CPP_CHECK(wait_until(ready_done));
    GO2CPP_CHECK(ready_result.status == IOWaitStatus::kReady);

    close_pair(manager, fds);
    manager.Shutdown();
}

/**
 * @brief 验证 IO 后端工厂与默认 epoll 后端的独立生命周期。
 * @details 后端接口不依赖 IOManager，后续可在此替换为其它平台 poller。
 * @return 无；测试失败由统一断言统计。
 */
void test_backend_factory() {
    auto backend = go2cpp::io::CreateBackend();
    GO2CPP_CHECK(static_cast<bool>(backend));
    if (!backend) {
        return;
    }
    int error = 0;
    GO2CPP_CHECK(backend->initialize(&error));
    GO2CPP_CHECK(error == 0);
    backend->shutdown();
    const auto default_name = go2cpp::io::DefaultBackendName();
    if (!default_name.empty()) {
        GO2CPP_CHECK(!go2cpp::io::UnregisterBackend(default_name));
        GO2CPP_CHECK(static_cast<bool>(go2cpp::io::CreateBackend()));
    }
    GO2CPP_CHECK(!go2cpp::io::CreateBackend("unknown-backend"));

    class TestBackend final : public go2cpp::io::IOBackend {
    public:
        bool initialize(int* error) noexcept override {
            if (error) {
                *error = 0;
            }
            return true;
        }
        int add_or_modify(SocketHandle, std::uint32_t, std::uint64_t,
                          bool) noexcept override {
            return 0;
        }
        int remove(SocketHandle) noexcept override { return 0; }
        int wait(go2cpp::io::BackendEvent*, std::size_t,
                 int) noexcept override {
            return 0;
        }
        void wake() noexcept override {}
        void drain_wake() noexcept override {}
        void shutdown() noexcept override {}
    };
    GO2CPP_CHECK(go2cpp::io::RegisterBackend(
        "test-null", [] { return std::make_shared<TestBackend>(); }));
    GO2CPP_CHECK(static_cast<bool>(go2cpp::io::CreateBackend("test-null")));
    GO2CPP_CHECK(go2cpp::io::UnregisterBackend("test-null"));

    // backend 内部拥有 poller 句柄和 token 表，同一实例不得跨 IOManager 共享。
    auto shared_backend = std::make_shared<TestBackend>();
    {
        IOManager first({}, shared_backend);
        GO2CPP_CHECK(first.Start());
        IOManager second({}, shared_backend);
        GO2CPP_CHECK(!second.Start());
        first.Shutdown();
    }
}

/**
 * @brief P2-12：CreateBackend 失败必须留下可诊断原因。
 * @details 旧实现只返回空指针：IOManager 只能写 ENODEV，现场无法区分
 *          「名字打错」与「平台没有内置后端」。现在失败原因由
 *          LastBackendCreateError() 给出，成功创建时清空。
 */
void test_backend_create_error_message() {
    GO2CPP_CHECK(!go2cpp::io::CreateBackend("definitely-not-a-backend"));
    const std::string reason = go2cpp::io::LastBackendCreateError();
    GO2CPP_CHECK(!reason.empty());
    GO2CPP_CHECK(reason.find("definitely-not-a-backend") != std::string::npos);

    auto backend = go2cpp::io::CreateBackend();
    GO2CPP_CHECK(static_cast<bool>(backend));
    if (backend) {
        backend->shutdown();
    }
    GO2CPP_CHECK(go2cpp::io::LastBackendCreateError().empty());
}

/**
 * @brief P2-12：注册槽表耗尽必须返回 ENOSPC（可诊断出口契约）。
 * @details Windows 的 token 高 32 位依赖固定 1<<16 槽表；Linux 不使用槽表
 *          （capacity=0），所以这里验证平台无关的错误出口：返回码恒为
 *          ENOSPC。旧实现裸 `return ENOSPC` 没有诊断，现场无法区分
 *          「槽表耗尽」与其它注册失败；该出口统一打印容量/fd/修复建议。
 */
void test_registration_slot_exhaustion_diagnostic() {
    GO2CPP_CHECK(go2cpp::io::RegistrationSlotExhaustedError(std::size_t{1} << 16, 42) ==
                 ENOSPC);
    GO2CPP_CHECK(go2cpp::io::RegistrationSlotExhaustedError(0, kInvalidSocket) == ENOSPC);
}

/**
 * @brief P2-12：把 supports_zero_interest 能力做成可注入的探针后端。
 * @details 能力位透传给 IOManager，其余调用转发给真实 epoll 后端；记录
 *          remove() 次数用于验证「支持零兴趣 -> 保留注册 / 不支持 ->
 *          删除注册」的契约分支。
 */
class ZeroInterestProbeBackend final : public go2cpp::io::IOBackend {
public:
    ZeroInterestProbeBackend(go2cpp::io::IOBackendPtr inner, bool zero_interest)
        : inner_(std::move(inner)), zero_interest_(zero_interest) {}

    bool initialize(int* error) noexcept override {
        return inner_ && inner_->initialize(error);
    }
    bool supports_zero_interest() const noexcept override { return zero_interest_; }
    bool supports_one_shot() const noexcept override { return false; }
    int add_or_modify(SocketHandle fd, std::uint32_t interest, std::uint64_t token,
                      bool modify) noexcept override {
        return inner_ ? inner_->add_or_modify(fd, interest, token, modify) : ENODEV;
    }
    int remove(SocketHandle fd) noexcept override {
        removes_.fetch_add(1, std::memory_order_acq_rel);
        return inner_ ? inner_->remove(fd) : 0;
    }
    int wait(go2cpp::io::BackendEvent* output, std::size_t capacity,
             int timeout_ms) noexcept override {
        return inner_ ? inner_->wait(output, capacity, timeout_ms) : 0;
    }
    void wake() noexcept override {
        if (inner_) {
            inner_->wake();
        }
    }
    void drain_wake() noexcept override {
        if (inner_) {
            inner_->drain_wake();
        }
    }
    void shutdown() noexcept override {
        if (inner_) {
            inner_->shutdown();
        }
    }

    int removes() const noexcept { return removes_.load(std::memory_order_acquire); }

private:
    go2cpp::io::IOBackendPtr inner_;
    bool zero_interest_{false};
    std::atomic<int> removes_{0};
};

/**
 * @brief P2-12：IOManager 必须按 supports_zero_interest 契约分支。
 * @details 契约（io_backend.hpp）：
 *          - true  -> 等待队列清空（interest 1 -> 0）时保留内核注册，不 remove；
 *          - false -> 必须 remove 删除注册。
 *          旧实现能力位只出现在注释里、同路径查询三次；把分支条件改反
 *          （变异）会让 true 分支出现 remove，本用例即失败。
 */
void test_zero_interest_contract() {
    const bool capacities[] = {true, false};
    for (const bool zero_interest : capacities) {
        auto inner = go2cpp::io::CreateBackend();
        GO2CPP_CHECK(static_cast<bool>(inner));
        if (!inner) {
            continue;
        }
        auto probe = std::make_shared<ZeroInterestProbeBackend>(inner, zero_interest);
        IOManager manager(one_worker_config(), probe);
        GO2CPP_CHECK(manager.Start());
        int fds[2]{-1, -1};
        GO2CPP_CHECK(make_pair(fds));

        std::atomic<bool> wait_done{false};
        go2cpp::IOWaitResult wait_result;
        manager.Go([&] {
            wait_result = manager.WaitFor(fds[0], IOEvent::kRead, 5s);
            wait_done.store(true, std::memory_order_release);
        });
        GO2CPP_CHECK(wait_until_condition(
            [&] { return manager.DebugSnapshot().slots_with_waiters != 0; }));
        const int removes_before = probe->removes();
        GO2CPP_CHECK(manager.cancel(fds[0], IOEvent::kRead));
        GO2CPP_CHECK(wait_until(wait_done));
        GO2CPP_CHECK(wait_result.status == IOWaitStatus::kCancelled);
        if (zero_interest) {
            // 契约条款 2：支持零兴趣 -> 保留注册，取消路径不得 remove。
            GO2CPP_CHECK(probe->removes() == removes_before);
        } else {
            // 契约条款 3：不支持 -> 必须删除注册。
            GO2CPP_CHECK(wait_until_condition(
                [&] { return probe->removes() > removes_before; }));
        }

        close_pair(manager, fds);
        manager.Shutdown();
    }
}

}  // namespace

/**
 * @brief 运行 IOManager、WaitAny/WaitMany 和关闭竞态测试。
 * @return 无；测试失败由统一断言统计。
 */
// io 模块 A2 四类补测（tests/network/test_io_a2.cpp）：由
// GO2CPP_TEST_FILTER=io 一并驱动，保证四类测试挂在同一过滤名下。
void run_io_a2_tests();

void run_io_tests() {
    go2cpp_tests::announce("Linux epoll IO manager and cancellation races");
    // A2 子进程只跑单类 io_a2 用例；旧用例由父进程统一跑一次，
    // 避免 4 个子进程重复执行整份 test_io（时间与噪音都翻倍）。
    if (std::getenv("GO2CPP_IO_A2_CHILD") == nullptr) {
    test_single_p_and_wait_results();
    test_shutdown_wakes_infinite_wait();
    test_nested_fiber_io_propagation();
    test_readiness_timeout_race();
    test_sequential_and_spurious_waits();
    test_multiple_waiters_same_fd_level_trigger();
    test_dual_interest_shrink();
    test_immediate_readiness_probe();
    test_generation_reuse_and_cross_manager_close();
    test_wait_any_and_wait_many();
    test_wait_many_immediate_ready_race();
    test_wait_any_cancellation_and_close();
    test_poll_error_recovers_and_expires_timers();
    test_hangup_without_waiter_unregisters();
    test_allow_idle_shrink_keeps_poller_thread();
    test_backend_factory();
    test_backend_create_error_message();
    test_registration_slot_exhaustion_diagnostic();
    test_zero_interest_contract();
    }  // GO2CPP_IO_A2_CHILD
    run_io_a2_tests();
}
