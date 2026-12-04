/**
 * @file primitives_lab.cpp
 * @brief 六个并发原语的压测实现（Mutex/RWMutex/CondVar/WaitGroup/Channel/Future）。
 */
#include "primitives_lab.hpp"

#include "go2cpp/channel.hpp"
#include "go2cpp/concurrency/rwmutex.hpp"
#include "go2cpp/future.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <memory>
#include <sstream>
#include <utility>

namespace demo01 {

namespace {

/// 单轮压测的预算（到点后 worker 主动退出）。
constexpr auto kPrimitiveBudget = std::chrono::seconds(5);
/// 加锁/收发的单次等待预算。
constexpr auto kWaitBudget = std::chrono::milliseconds(100);

/// @brief 按并发数把 n 个操作分成 c 份（余数分给前几个 worker）。
std::vector<std::uint64_t> SplitOps(std::uint64_t n, std::uint64_t c) {
    const std::uint64_t safe_c = std::max<std::uint64_t>(c, 1);
    std::vector<std::uint64_t> parts(static_cast<std::size_t>(safe_c), n / safe_c);
    for (std::uint64_t i = 0; i < n % safe_c; ++i) {
        ++parts[static_cast<std::size_t>(i)];
    }
    return parts;
}

bool ShouldStop(std::atomic<bool>* stop) {
    return stop != nullptr && stop->load(std::memory_order_relaxed);
}

/// @brief 统一的计时收尾。
PrimitiveOutcome Finish(const std::chrono::steady_clock::time_point& started,
                        const Clock::time_point& deadline, PrimitiveMetrics& metrics) {
    PrimitiveOutcome outcome;
    outcome.ops = metrics.ops.load(std::memory_order_relaxed);
    outcome.timeouts = metrics.timeouts.load(std::memory_order_relaxed);
    outcome.errors = metrics.errors.load(std::memory_order_relaxed);
    outcome.elapsed_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    outcome.deadline_hit = Clock::now() >= deadline;
    return outcome;
}

// ---------------------------------------------------------------------------
// 6 个负载
// ---------------------------------------------------------------------------

/// @brief 共享计数器互斥压测；同时记录每次 Lock 的等待时间。
PrimitiveOutcome RunMutex(go2cpp::Scheduler& scheduler, std::uint64_t n,
                          std::uint64_t concurrency, Clock::time_point deadline,
                          std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    go2cpp::sync::Mutex mutex;
    std::uint64_t shared = 0;
    const auto parts = SplitOps(n, concurrency);
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();

    for (std::uint64_t index = 0; index < concurrency; ++index) {
        group->Add(1);
        scheduler.spawn([&, index] {
            for (std::uint64_t i = 0; i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                const auto wait_start = Clock::now();
                if (!mutex.LockFor(kWaitBudget)) {
                    metrics.AddTimeout();
                    continue;
                }
                metrics.AddWait(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - wait_start)
                        .count()));
                ++shared;
                mutex.Unlock();
                metrics.AddOp();
            }
            group->Done();
        });
    }
    group->Wait();
    return Finish(started, deadline, metrics);
}

/// @brief 读写锁压测：8:2 的读/写比例。
PrimitiveOutcome RunRwMutex(go2cpp::Scheduler& scheduler, std::uint64_t n,
                            std::uint64_t concurrency, Clock::time_point deadline,
                            std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    go2cpp::sync::RWMutex rwlock;
    std::uint64_t shared = 0;
    const auto parts = SplitOps(n, concurrency);
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();

    for (std::uint64_t index = 0; index < concurrency; ++index) {
        group->Add(1);
        scheduler.spawn([&, index] {
            for (std::uint64_t i = 0; i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                const bool reader = ((i + index) % 10) < 8;
                const auto wait_start = Clock::now();
                if (reader) {
                    if (!rwlock.RLockFor(kWaitBudget)) {
                        metrics.AddTimeout();
                        continue;
                    }
                    metrics.AddWait(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now() - wait_start)
                            .count()));
                    volatile std::uint64_t snapshot = shared;
                    (void)snapshot;
                    rwlock.RUnlock();
                } else {
                    if (!rwlock.LockFor(kWaitBudget)) {
                        metrics.AddTimeout();
                        continue;
                    }
                    metrics.AddWait(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now() - wait_start)
                            .count()));
                    ++shared;
                    rwlock.Unlock();
                }
                metrics.AddOp();
            }
            group->Done();
        });
    }
    group->Wait();
    return Finish(started, deadline, metrics);
}

/// @brief 条件变量压测：1 个生产者 + c-1 个消费者，有界队列。
PrimitiveOutcome RunCondVar(go2cpp::Scheduler& scheduler, std::uint64_t n,
                            std::uint64_t concurrency, Clock::time_point deadline,
                            std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    go2cpp::sync::Mutex mutex;
    go2cpp::sync::ConditionVariable condition;
    std::deque<std::uint64_t> queue;
    bool closed = false;
    const std::uint64_t consumers = std::max<std::uint64_t>(concurrency, 2) - 1;
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();

    group->Add(1);
    scheduler.spawn([&] {
        for (std::uint64_t i = 0; i < n; ++i) {
            if (ShouldStop(stop) || Clock::now() >= deadline) {
                break;
            }
            mutex.Lock();
            queue.push_back(i);
            condition.NotifyOne();
            mutex.Unlock();
            metrics.AddOp();
        }
        mutex.Lock();
        closed = true;
        condition.NotifyAll();
        mutex.Unlock();
        group->Done();
    });

    for (std::uint64_t worker = 0; worker < consumers; ++worker) {
        group->Add(1);
        scheduler.spawn([&] {
            for (;;) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                mutex.Lock();
                if (queue.empty() && !closed) {
                    const auto wait_start = Clock::now();
                    condition.WaitFor(mutex, std::chrono::milliseconds(20));
                    metrics.AddWait(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now() - wait_start)
                            .count()));
                }
                if (queue.empty()) {
                    const bool is_closed = closed;
                    mutex.Unlock();
                    if (is_closed) {
                        break;
                    }
                    metrics.AddTimeout();
                    continue;
                }
                queue.pop_front();
                mutex.Unlock();
                metrics.AddOp();
            }
            group->Done();
        });
    }
    group->Wait();
    return Finish(started, deadline, metrics);
}

/// @brief WaitGroup 压测：c 个 Fiber 各做一份工作，主调用者汇合。
PrimitiveOutcome RunWaitGroup(go2cpp::Scheduler& scheduler, std::uint64_t n,
                              std::uint64_t concurrency, Clock::time_point deadline,
                              std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    go2cpp::sync::WaitGroup group;
    const auto parts = SplitOps(n, concurrency);
    std::atomic<std::uint64_t> completed{0};

    for (std::uint64_t index = 0; index < concurrency; ++index) {
        group.Add(1);
        scheduler.spawn([&, index] {
            std::uint64_t local = 0;
            for (std::uint64_t i = 0; i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                local += i + 1U;
            }
            completed.fetch_add(local, std::memory_order_relaxed);
            metrics.AddOp();
            group.Done();
        });
    }
    if (!group.WaitFor(std::chrono::milliseconds(6000))) {
        metrics.AddTimeout();
    }
    return Finish(started, deadline, metrics);
}

/// @brief Channel 压测：c/2 个生产者写容量 64 的通道，其余消费者读。
PrimitiveOutcome RunChannel(go2cpp::Scheduler& scheduler, std::uint64_t n,
                            std::uint64_t concurrency, Clock::time_point deadline,
                            std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    auto channel = go2cpp::MakeChannel<std::uint64_t>(64);
    const std::uint64_t producers = std::max<std::uint64_t>(concurrency / 2, 1);
    const std::uint64_t consumers = std::max<std::uint64_t>(concurrency - producers, 1);
    const auto parts = SplitOps(n, producers);
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();

    for (std::uint64_t index = 0; index < producers; ++index) {
        group->Add(1);
        scheduler.spawn([&, channel, index] {
            for (std::uint64_t i = 0; i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                const auto wait_start = Clock::now();
                const auto sent = channel->SendFor(i, kWaitBudget);
                metrics.AddWait(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - wait_start)
                        .count()));
                if (!sent.Ok()) {
                    metrics.AddTimeout();
                    break;
                }
                metrics.AddOp();
            }
            group->Done();
        });
    }
    for (std::uint64_t worker = 0; worker < consumers; ++worker) {
        group->Add(1);
        scheduler.spawn([&, channel] {
            for (;;) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                const auto wait_start = Clock::now();
                const auto received = channel->RecvFor(std::chrono::milliseconds(50));
                if (!received.Ok()) {
                    metrics.AddTimeout();
                    if (received.Closed() || Clock::now() >= deadline) {
                        break;
                    }
                    continue;
                }
                metrics.AddWait(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - wait_start)
                        .count()));
                metrics.AddOp();
            }
            group->Done();
        });
    }
    group->Wait();
    channel->Close();
    return Finish(started, deadline, metrics);
}

/// @brief Future 链压测：三级 Promise/Future，后一级依赖前一级。
PrimitiveOutcome RunFuture(go2cpp::Scheduler& scheduler, std::uint64_t n,
                           std::uint64_t concurrency, Clock::time_point deadline,
                           std::atomic<bool>* stop, PrimitiveMetrics& metrics) {
    const auto started = Clock::now();
    const auto parts = SplitOps(n, concurrency);
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();

    for (std::uint64_t index = 0; index < concurrency; ++index) {
        group->Add(1);
        scheduler.spawn([&, index] {
            for (std::uint64_t i = 0; i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (ShouldStop(stop) || Clock::now() >= deadline) {
                    break;
                }
                auto first_pair = go2cpp::MakePromise<int>();
                auto first_promise = std::make_shared<go2cpp::Promise<int>>(
                    std::move(first_pair.first));
                auto first_future = std::move(first_pair.second);

                auto second_pair = go2cpp::MakePromise<int>();
                auto second_promise = std::make_shared<go2cpp::Promise<int>>(
                    std::move(second_pair.first));
                auto second_future = std::move(second_pair.second);

                auto third_pair = go2cpp::MakePromise<int>();
                auto third_promise = std::make_shared<go2cpp::Promise<int>>(
                    std::move(third_pair.first));
                auto third_future = std::move(third_pair.second);

                scheduler.spawn([first_promise, second_promise, third_promise] {
                    (void)first_promise->SetValue(7);
                    (void)second_promise->SetValue(14);
                    (void)third_promise->SetValue(28);
                });

                const auto wait_start = Clock::now();
                const auto first = first_future.GetResultFor(std::chrono::milliseconds(200));
                const auto second = second_future.GetResultFor(std::chrono::milliseconds(200));
                const auto third = third_future.GetResultFor(std::chrono::milliseconds(200));
                metrics.AddWait(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - wait_start)
                        .count()));
                if (first.Ok() && second.Ok() && third.Ok() && *first.value == 7 &&
                    *second.value == 14 && *third.value == 28) {
                    metrics.AddOp();
                } else {
                    metrics.AddTimeout();
                }
            }
            group->Done();
        });
    }
    group->Wait();
    return Finish(started, deadline, metrics);
}

}  // namespace

// ---------------------------------------------------------------------------
// PrimitiveMetrics
// ---------------------------------------------------------------------------

void PrimitiveMetrics::Reset() {
    ops.store(0, std::memory_order_relaxed);
    timeouts.store(0, std::memory_order_relaxed);
    errors.store(0, std::memory_order_relaxed);
    wait_ns.store(0, std::memory_order_relaxed);
    max_wait_ns.store(0, std::memory_order_relaxed);
}

void PrimitiveMetrics::AddOp() { ops.fetch_add(1, std::memory_order_relaxed); }

void PrimitiveMetrics::AddTimeout() {
    timeouts.fetch_add(1, std::memory_order_relaxed);
}

void PrimitiveMetrics::AddError() { errors.fetch_add(1, std::memory_order_relaxed); }

void PrimitiveMetrics::AddWait(std::uint64_t ns) {
    wait_ns.fetch_add(ns, std::memory_order_relaxed);
    std::uint64_t previous = max_wait_ns.load(std::memory_order_relaxed);
    while (ns > previous &&
           !max_wait_ns.compare_exchange_weak(previous, ns,
                                              std::memory_order_relaxed)) {
    }
}

// ---------------------------------------------------------------------------
// PrimitiveLab
// ---------------------------------------------------------------------------

PrimitiveLab::PrimitiveLab(go2cpp::Scheduler& scheduler) : scheduler_(scheduler) {
    states_[0].key = "mutex";
    states_[0].label = "sync::Mutex 互斥";
    states_[1].key = "rwmutex";
    states_[1].label = "sync::RWMutex 读写 8:2";
    states_[2].key = "condvar";
    states_[2].label = "sync::ConditionVariable 生产消费";
    states_[3].key = "waitgroup";
    states_[3].label = "sync::WaitGroup 汇合";
    states_[4].key = "channel";
    states_[4].label = "Channel 有界管道";
    states_[5].key = "future";
    states_[5].label = "Future 三级链";

    preset_[0].name = "Mutex 争用 1000 次";
    preset_[1].name = "RW 读写 8:2";
    preset_[2].name = "CondVar 生产消费者";
    preset_[3].name = "Channel 管道传递";
    preset_[4].name = "Future 链";
    for (auto& state : states_) {
        state.note = "空闲";
    }
}

PrimitiveLab::~PrimitiveLab() { StopSampler(); }

int PrimitiveLab::IndexOf(const std::string& key) const {
    for (int i = 0; i < kPrimitiveCount; ++i) {
        if (states_[static_cast<std::size_t>(i)].key == key) {
            return i;
        }
    }
    return -1;
}

PrimitiveState* PrimitiveLab::Find(const std::string& key) {
    const int index = IndexOf(key);
    return index < 0 ? nullptr : &states_[static_cast<std::size_t>(index)];
}

bool PrimitiveLab::Start(const std::string& key, std::uint64_t n,
                         std::uint64_t concurrency, std::string* message) {
    const int index = IndexOf(key);
    if (index < 0) {
        *message = "未知原语: " + key;
        return false;
    }
    if (n == 0 || n > kMaxPrimitiveOps) {
        *message = "n 必须在 1.." + std::to_string(kMaxPrimitiveOps);
        return false;
    }
    if (concurrency == 0 || concurrency > kMaxPrimitiveConcurrency) {
        *message = "concurrency 必须在 1.." +
                   std::to_string(kMaxPrimitiveConcurrency);
        return false;
    }
    PrimitiveState& state = states_[static_cast<std::size_t>(index)];
    bool expected = false;
    if (!state.running.compare_exchange_strong(expected, true,
                                               std::memory_order_acq_rel)) {
        *message = "该原语正在运行，先停止或等待完成";
        return false;
    }
    state.stop_requested.store(false, std::memory_order_relaxed);
    state.metrics.Reset();
    state.last_run_ms.store(0.0, std::memory_order_relaxed);
    state.rate.Clear();
    state.generation.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state.note = "运行中：n=" + std::to_string(n) +
                     " concurrency=" + std::to_string(concurrency);
    }

    const auto deadline = Clock::now() + kPrimitiveBudget;
    scheduler_.spawn([this, index, n, concurrency, deadline] {
        PrimitiveState& current = states_[static_cast<std::size_t>(index)];
        PrimitiveOutcome outcome;
        switch (index) {
            case 0:
                outcome = RunMutex(scheduler_, n, concurrency, deadline,
                                   &current.stop_requested, current.metrics);
                break;
            case 1:
                outcome = RunRwMutex(scheduler_, n, concurrency, deadline,
                                     &current.stop_requested, current.metrics);
                break;
            case 2:
                outcome = RunCondVar(scheduler_, n, concurrency, deadline,
                                     &current.stop_requested, current.metrics);
                break;
            case 3:
                outcome = RunWaitGroup(scheduler_, n, concurrency, deadline,
                                       &current.stop_requested, current.metrics);
                break;
            case 4:
                outcome = RunChannel(scheduler_, n, concurrency, deadline,
                                     &current.stop_requested, current.metrics);
                break;
            default:
                outcome = RunFuture(scheduler_, n, concurrency, deadline,
                                    &current.stop_requested, current.metrics);
                break;
        }
        current.last_run_ms.store(outcome.elapsed_ms, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mutex_);
        current.note = outcome.deadline_hit
                           ? "到 5s 预算自动停止（deadline）"
                           : "完成：" + std::to_string(outcome.ops) + " ops / " +
                                 Fmt(outcome.elapsed_ms, 1) + " ms";
        if (outcome.timeouts > 0) {
            current.note += "，等待超时 " + std::to_string(outcome.timeouts) +
                            " 次（已计入指标，不算失败）";
        }
        current.running.store(false, std::memory_order_release);
    });
    *message = "已启动 " + key + "：n=" + std::to_string(n) +
               " concurrency=" + std::to_string(concurrency);
    return true;
}

void PrimitiveLab::Stop(const std::string& key) {
    if (PrimitiveState* state = Find(key)) {
        state->stop_requested.store(true, std::memory_order_relaxed);
    }
}

void PrimitiveLab::Reset() {
    for (auto& state : states_) {
        if (!state.running.load(std::memory_order_acquire)) {
            state.metrics.Reset();
            state.rate.Clear();
            state.last_run_ms.store(0.0, std::memory_order_relaxed);
            state.generation.fetch_add(1, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(mutex_);
            state.note = "空闲";
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& state : states_) {
            const auto values = state.rate.Values();
            (void)values;
        }
    }
}

bool PrimitiveLab::StartPreset(std::string* message) {
    bool expected = false;
    if (!preset_running_.compare_exchange_strong(expected, true,
                                                 std::memory_order_acq_rel)) {
        *message = "一键压测已经在跑";
        return false;
    }
    preset_done_.store(0, std::memory_order_relaxed);
    for (auto& item : preset_) {
        item.status.store(0, std::memory_order_relaxed);
        item.ops.store(0, std::memory_order_relaxed);
        item.timeouts.store(0, std::memory_order_relaxed);
        item.elapsed_ms.store(0.0, std::memory_order_relaxed);
    }

    scheduler_.spawn([this] {
        struct Scene {
            int primitive;
            std::uint64_t n;
            std::uint64_t concurrency;
        };
        const Scene scenes[kPresetCount] = {
            {0, 1000, 4}, {1, 1000, 4}, {2, 1000, 4}, {4, 1000, 4}, {5, 1000, 4}};
        for (int i = 0; i < kPresetCount; ++i) {
            PresetItem& item = preset_[static_cast<std::size_t>(i)];
            item.status.store(1, std::memory_order_relaxed);
            PrimitiveMetrics local;
            const auto deadline = Clock::now() + kPrimitiveBudget;
            PrimitiveOutcome outcome;
            switch (scenes[i].primitive) {
                case 0:
                    outcome = RunMutex(scheduler_, scenes[i].n, scenes[i].concurrency,
                                       deadline, nullptr, local);
                    break;
                case 1:
                    outcome = RunRwMutex(scheduler_, scenes[i].n, scenes[i].concurrency,
                                         deadline, nullptr, local);
                    break;
                case 2:
                    outcome = RunCondVar(scheduler_, scenes[i].n, scenes[i].concurrency,
                                         deadline, nullptr, local);
                    break;
                case 4:
                    outcome = RunChannel(scheduler_, scenes[i].n, scenes[i].concurrency,
                                         deadline, nullptr, local);
                    break;
                default:
                    outcome = RunFuture(scheduler_, scenes[i].n, scenes[i].concurrency,
                                        deadline, nullptr, local);
                    break;
            }
            item.ops.store(outcome.ops, std::memory_order_relaxed);
            item.timeouts.store(outcome.timeouts, std::memory_order_relaxed);
            item.elapsed_ms.store(outcome.elapsed_ms, std::memory_order_relaxed);
            item.status.store(2, std::memory_order_relaxed);
            preset_done_.fetch_add(1, std::memory_order_relaxed);
        }
        preset_running_.store(false, std::memory_order_release);
    });
    *message = "一键压测已启动：5 个场景顺序执行，每个预算 5s";
    return true;
}

void PrimitiveLab::StartSampler() {
    if (sampler_started_) {
        return;
    }
    sampler_started_ = true;
    stop_sampler_.store(false, std::memory_order_release);
    sampler_ = std::thread([this] {
        while (!stop_sampler_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(kSampleInterval);
            for (int i = 0; i < kPrimitiveCount; ++i) {
                PrimitiveState& state = states_[static_cast<std::size_t>(i)];
                const std::uint64_t generation =
                    state.generation.load(std::memory_order_relaxed);
                const std::uint64_t current =
                    state.metrics.ops.load(std::memory_order_relaxed);
                if (generation != previous_generation_[static_cast<std::size_t>(i)]) {
                    previous_generation_[static_cast<std::size_t>(i)] = generation;
                    previous_ops_[static_cast<std::size_t>(i)] = 0;
                }
                const std::uint64_t delta =
                    current >= previous_ops_[static_cast<std::size_t>(i)]
                        ? current - previous_ops_[static_cast<std::size_t>(i)]
                        : 0;
                previous_ops_[static_cast<std::size_t>(i)] = current;
                state.rate.Push(static_cast<double>(delta) * 2.0);
            }
        }
    });
}

void PrimitiveLab::StopSampler() {
    if (!sampler_started_) {
        return;
    }
    stop_sampler_.store(true, std::memory_order_release);
    if (sampler_.joinable()) {
        sampler_.join();
    }
    sampler_started_ = false;
}

std::string PrimitiveLab::StatusJson() {
    std::ostringstream out;
    out << "{\"scheduler_threads\":" << kSchedulerThreads
        << ",\"primitive_count\":" << kPrimitiveCount << ",\"items\":[";
    for (int i = 0; i < kPrimitiveCount; ++i) {
        PrimitiveState& state = states_[static_cast<std::size_t>(i)];
        if (i != 0) {
            out << ",";
        }
        const std::uint64_t ops = state.metrics.ops.load(std::memory_order_relaxed);
        const std::uint64_t wait_ns =
            state.metrics.wait_ns.load(std::memory_order_relaxed);
        const double avg_wait_ms =
            ops == 0 ? 0.0
                     : static_cast<double>(wait_ns) / static_cast<double>(ops) / 1e6;
        const double max_wait_ms =
            static_cast<double>(
                state.metrics.max_wait_ns.load(std::memory_order_relaxed)) /
            1e6;
        std::string note;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            note = state.note;
        }
        const auto rate = state.rate.Values();
        out << "{\"key\":\"" << state.key << "\",\"label\":\""
            << JsonEscape(state.label) << "\",\"running\":"
            << (state.running.load(std::memory_order_acquire) ? "true" : "false")
            << ",\"ops\":" << ops
            << ",\"ops_per_sec\":" << Fmt(rate.empty() ? 0.0 : rate.back(), 1)
            << ",\"avg_wait_ms\":" << Fmt(avg_wait_ms, 3)
            << ",\"max_wait_ms\":" << Fmt(max_wait_ms, 3)
            << ",\"timeouts\":"
            << state.metrics.timeouts.load(std::memory_order_relaxed)
            << ",\"last_run_ms\":"
            << Fmt(state.last_run_ms.load(std::memory_order_relaxed), 1)
            << ",\"note\":\"" << JsonEscape(note) << "\",\"rate\":[";
        for (std::size_t k = 0; k < rate.size(); ++k) {
            if (k != 0) {
                out << ",";
            }
            out << Fmt(rate[k], 1);
        }
        out << "]}";
    }
    out << "],\"preset\":{\"running\":"
        << (preset_running_.load(std::memory_order_relaxed) ? "true" : "false")
        << ",\"done\":" << preset_done_.load(std::memory_order_relaxed)
        << ",\"total\":" << kPresetCount << ",\"items\":[";
    for (int i = 0; i < kPresetCount; ++i) {
        const PresetItem& item = preset_[static_cast<std::size_t>(i)];
        if (i != 0) {
            out << ",";
        }
        out << "{\"name\":\"" << JsonEscape(item.name) << "\",\"status\":"
            << item.status.load(std::memory_order_relaxed) << ",\"ops\":"
            << item.ops.load(std::memory_order_relaxed)
            << ",\"timeouts\":" << item.timeouts.load(std::memory_order_relaxed)
            << ",\"elapsed_ms\":"
            << Fmt(item.elapsed_ms.load(std::memory_order_relaxed), 1) << "}";
    }
    out << "]}}";
    return out.str();
}

std::string PrimitiveLab::SummaryJson() {
    std::ostringstream out;
    out << "{\"active\":[";
    bool first = true;
    for (const auto& state : states_) {
        if (!state.running.load(std::memory_order_acquire)) {
            continue;
        }
        if (!first) {
            out << ",";
        }
        first = false;
        out << "\"" << state.key << "\"";
    }
    out << "],\"preset_running\":"
        << (preset_running_.load(std::memory_order_relaxed) ? "true" : "false")
        << ",\"preset_done\":" << preset_done_.load(std::memory_order_relaxed)
        << "}";
    return out.str();
}

// ---------------------------------------------------------------------------
// 独立场景入口（UI 的「单场景复现」按钮）
// ---------------------------------------------------------------------------

PrimitiveOutcome RunPrimitiveScenario(PrimitiveLab& lab, int primitive,
                                       std::uint64_t n, std::uint64_t concurrency) {
    PrimitiveMetrics metrics;
    const auto deadline = Clock::now() + kPrimitiveBudget;
    switch (primitive) {
        case 0:
            return RunMutex(lab.scheduler(), n, concurrency, deadline, nullptr, metrics);
        case 1:
            return RunRwMutex(lab.scheduler(), n, concurrency, deadline, nullptr,
                              metrics);
        case 2:
            return RunCondVar(lab.scheduler(), n, concurrency, deadline, nullptr,
                              metrics);
        case 3:
            return RunWaitGroup(lab.scheduler(), n, concurrency, deadline, nullptr,
                                metrics);
        case 4:
            return RunChannel(lab.scheduler(), n, concurrency, deadline, nullptr,
                              metrics);
        default:
            return RunFuture(lab.scheduler(), n, concurrency, deadline, nullptr,
                             metrics);
    }
}

}  // namespace demo01
