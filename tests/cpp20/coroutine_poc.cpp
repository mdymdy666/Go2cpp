// C++20 无栈协程试点（单文件，不依赖 go2cpp 头文件）。
// 覆盖：Task<int>、co_await 1ms timer awaiter、co_yield 序列。
// 结论：无栈协程无法直接挂起在阻塞式 Chan::Recv 上，详见
// docs/plans/cpp20-migration-2026-12-02.md。

#include <chrono>
#include <coroutine>
#include <cstdio>
#include <exception>
#include <semaphore>
#include <thread>
#include <utility>

namespace poc {

class Task {
public:
    struct promise_type {
        int value = 0;
        std::binary_semaphore done{0};
        std::thread worker;

        Task get_return_object() noexcept {
            return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }

        struct final_awaiter {
            bool await_ready() noexcept { return false; }
            void await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                h.promise().done.release();
            }
            void await_resume() noexcept {}
        };
        final_awaiter final_suspend() noexcept { return {}; }

        void return_value(int v) noexcept { value = v; }
        std::suspend_always yield_value(int v) noexcept {
            value = v;
            return {};
        }
        void unhandled_exception() { std::terminate(); }
    };

    explicit Task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
    Task(Task&& other) noexcept : h_(std::exchange(other.h_, {})) {}
    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;
    Task& operator=(Task&&) = delete;

    ~Task() {
        if (!h_) return;
        if (h_.promise().worker.joinable()) h_.promise().worker.join();
        h_.destroy();
    }

    void resume() { h_.resume(); }
    bool done() const { return h_.done(); }
    int value() const { return h_.promise().value; }
    void wait() {
        h_.promise().done.acquire();
        if (h_.promise().worker.joinable()) h_.promise().worker.join();
    }

private:
    std::coroutine_handle<promise_type> h_;
};

// 1ms 定时器 awaiter：挂起后在独立线程 sleep，再 resume 协程。
struct TimerAwaiter {
    std::chrono::milliseconds delay;

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<Task::promise_type> h) const {
        h.promise().worker = std::thread([h, d = delay] {
            std::this_thread::sleep_for(d);
            h.resume();
        });
    }
    void await_resume() const noexcept {}
};

Task timer_task(std::chrono::milliseconds delay) {
    const auto started = std::chrono::steady_clock::now();
    co_await TimerAwaiter{delay};
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    std::printf("[timer] resumed after %lld ms (requested %lld ms)\n",
                static_cast<long long>(elapsed.count()),
                static_cast<long long>(delay.count()));
    co_return static_cast<int>(elapsed.count());
}

Task sequence_task() {
    for (int i = 1; i <= 3; ++i) {
        co_yield i * 10;
    }
    co_return 99;
}

}  // namespace poc

int main() {
    std::printf("[main] start\n");

    auto timer = poc::timer_task(std::chrono::milliseconds(1));
    timer.resume();
    timer.wait();
    std::printf("[main] timer task returned %d\n", timer.value());

    auto seq = poc::sequence_task();
    while (!seq.done()) {
        seq.resume();
        if (!seq.done()) {
            std::printf("[yield] %d\n", seq.value());
        }
    }
    std::printf("[main] sequence returned %d\n", seq.value());
    std::printf("[main] done\n");
    return 0;
}
