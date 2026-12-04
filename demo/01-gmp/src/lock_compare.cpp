/**
 * @file lock_compare.cpp
 * @brief sync::Mutex vs std::mutex 对比实现。
 */
#include "lock_compare.hpp"

#include "go2cpp/sync.hpp"

#include <algorithm>
#include <cmath>
#include <future>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

namespace demo01 {

namespace {

/// 单侧对比预算（到点后 worker 主动退出）。
constexpr auto kCompareBudget = std::chrono::seconds(2);
/// 等待 std::mutex 侧线程的上限（超时即判定停摆并 detach）。
constexpr auto kStdJoinBudget = std::chrono::milliseconds(2600);

/// @brief 按并发数把 n 个操作分成 c 份。
std::vector<std::uint64_t> SplitOps(std::uint64_t n, std::uint64_t c) {
    const std::uint64_t safe_c = std::max<std::uint64_t>(c, 1);
    std::vector<std::uint64_t> parts(static_cast<std::size_t>(safe_c), n / safe_c);
    for (std::uint64_t i = 0; i < n % safe_c; ++i) {
        ++parts[static_cast<std::size_t>(i)];
    }
    return parts;
}

/// @brief 把纳秒样本折算成 us 统计。
void FillLatency(const std::vector<std::uint64_t>& samples_ns,
                 CompareSide* side) {
    std::vector<double> samples_ms;
    samples_ms.reserve(samples_ns.size());
    for (const std::uint64_t ns : samples_ns) {
        samples_ms.push_back(static_cast<double>(ns) / 1e6);
    }
    const LatencyStats stats = Summarize(std::move(samples_ms));
    side->p50_us = stats.p50 * 1000.0;
    side->p99_us = stats.p99 * 1000.0;
    side->max_wait_us = stats.max * 1000.0;
}

/// @brief 在指定 Scheduler 上跑互斥负载，每个 worker 记录每次加锁等待。
///
/// `sync::Mutex` 用带超时的 `LockFor`（等待时 park 当前 G）；`std::mutex`
/// 必须用阻塞的 `lock()`——这正是要展示的差异：它阻塞 M，而不是让出 G。
/// 临界区里刻意放一次 `yield_current()`：真实业务在持锁期间常出现调度点。
template <typename MutexT>
void RunCompareLoad(go2cpp::Scheduler& scheduler, MutexT& mutex,
                    std::uint64_t n, std::uint64_t concurrency,
                    Clock::time_point deadline,
                    std::atomic<std::uint64_t>& completed,
                    std::vector<std::uint64_t>* samples) {
    constexpr bool kFiberAware = std::is_same_v<MutexT, go2cpp::sync::Mutex>;
    const auto parts = SplitOps(n, concurrency);
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();
    auto locals = std::make_shared<std::vector<std::vector<std::uint64_t>>>(
        static_cast<std::size_t>(concurrency));
    std::uint64_t critical_counter = 0;

    for (std::uint64_t index = 0; index < concurrency; ++index) {
        group->Add(1);
        scheduler.spawn([&, index, locals] {
            auto& mine = (*locals)[static_cast<std::size_t>(index)];
            mine.reserve(static_cast<std::size_t>(
                parts[static_cast<std::size_t>(index)]));
            for (std::uint64_t i = 0;
                 i < parts[static_cast<std::size_t>(index)]; ++i) {
                if (Clock::now() >= deadline) {
                    break;
                }
                const auto wait_start = Clock::now();
                if constexpr (kFiberAware) {
                    if (!mutex.LockFor(std::chrono::milliseconds(50))) {
                        continue;
                    }
                } else {
                    mutex.lock();  // std::mutex：阻塞 M，不是 park G
                }
                ++critical_counter;
                const bool yielded = scheduler.yield_current();
                (void)yielded;
                const auto waited =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - wait_start)
                        .count();
                if constexpr (kFiberAware) {
                    mutex.Unlock();
                } else {
                    mutex.unlock();
                }
                mine.push_back(static_cast<std::uint64_t>(waited));
                completed.fetch_add(1, std::memory_order_relaxed);
            }
            group->Done();
        });
    }
    group->Wait();
    if (samples != nullptr) {
        for (auto& mine : *locals) {
            samples->insert(samples->end(), mine.begin(), mine.end());
        }
    }
}

}  // namespace

LockCompare::LockCompare(go2cpp::Scheduler& scheduler) : scheduler_(scheduler) {}

LockCompare::~LockCompare() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool LockCompare::Running() const {
    return running_.load(std::memory_order_acquire);
}

std::string LockCompare::Start(std::uint64_t n, std::uint64_t concurrency) {
    if (n == 0 || n > kMaxPrimitiveOps) {
        return "{\"ok\":false,\"error\":\"n 超出范围\"}";
    }
    if (concurrency == 0 || concurrency > kMaxCompareConcurrency) {
        return "{\"ok\":false,\"error\":\"concurrency 必须在 1.." +
               std::to_string(kMaxCompareConcurrency) + "\"}";
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
        return "{\"ok\":false,\"error\":\"上一次对比仍在进行，请稍候\"}";
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    worker_ = std::thread([this, n, concurrency] { Run(n, concurrency); });
    std::ostringstream out;
    out << "{\"ok\":true,\"accepted\":true,\"n\":" << n
        << ",\"concurrency\":" << concurrency
        << ",\"scheduler_threads\":" << kSchedulerThreads
        << ",\"budget_ms\":" << kCompareBudget.count() * 1000
        << ",\"note\":\"对比在后台线程执行，结果见 /api/lockcompare\"}";
    return out.str();
}

void LockCompare::Run(std::uint64_t n, std::uint64_t concurrency) {
    CompareRun run;
    run.at = NowStamp();
    run.n = n;
    run.concurrency = concurrency;
    run.sync_side.runtime = "sync::Mutex (fiber-aware)";
    run.sync_side.requested = n;
    run.std_side.runtime = "std::mutex (thread-blocking)";
    run.std_side.requested = n;

    // ---- 第一步：sync::Mutex（Fiber 感知，等待时 park G）----
    {
        go2cpp::sync::Mutex mutex;
        std::atomic<std::uint64_t> completed{0};
        std::vector<std::uint64_t> samples;
        samples.reserve(static_cast<std::size_t>(n));
        const auto started = Clock::now();
        const auto deadline = started + kCompareBudget;
        RunCompareLoad(scheduler_, mutex, n, concurrency, deadline, completed,
                       &samples);
        run.sync_side.elapsed_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - started)
                .count();
        run.sync_side.completed = completed.load(std::memory_order_relaxed);
        run.sync_side.deadline_hit = Clock::now() >= deadline;
        run.sync_side.ops_per_sec =
            run.sync_side.elapsed_ms > 0.0
                ? static_cast<double>(run.sync_side.completed) * 1000.0 /
                      run.sync_side.elapsed_ms
                : 0.0;
        FillLatency(samples, &run.sync_side);
    }

    // ---- 第二步：std::mutex（不认识 Fiber，竞争时阻塞 M）----
    if (std_leaked_.load(std::memory_order_relaxed)) {
        run.std_side.thread_leaked = true;
        run.std_side.deadline_hit = true;
        run.std_side.completed = 0;
        run.std_side.note = "上一次实验已泄漏线程，本次不再重复堆积；重启服务可清理";
    } else {
        struct Shared {
            std::atomic<std::uint64_t> completed{0};
            std::vector<std::uint64_t> samples;
        };
        auto shared = std::make_shared<Shared>();
        auto task = std::make_shared<std::packaged_task<void()>>([shared, n,
                                                                  concurrency] {
            std::mutex mutex;
            std::atomic<std::uint64_t> completed{0};
            go2cpp::Scheduler scheduler(kSchedulerThreads);
            scheduler.start();
            const auto deadline = Clock::now() + kCompareBudget;
            RunCompareLoad(scheduler, mutex, n, concurrency, deadline, completed,
                           &shared->samples);
            shared->completed.store(completed.load(std::memory_order_relaxed));
            scheduler.shutdown_for(std::chrono::milliseconds(200));
        });
        std::future<void> done = task->get_future();
        std::thread worker([task] { (*task)(); });
        const auto started = Clock::now();
        const bool ready =
            done.wait_for(kStdJoinBudget) == std::future_status::ready;
        run.std_side.elapsed_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - started)
                .count();
        if (ready) {
            worker.join();
            run.std_side.completed = shared->completed.load(std::memory_order_relaxed);
            run.std_side.deadline_hit =
                run.std_side.elapsed_ms >=
                static_cast<double>(kCompareBudget.count()) * 1000.0;
            run.std_side.ops_per_sec =
                run.std_side.elapsed_ms > 0.0
                    ? static_cast<double>(run.std_side.completed) * 1000.0 /
                          run.std_side.elapsed_ms
                    : 0.0;
            FillLatency(shared->samples, &run.std_side);
            run.std_side.note = "std::mutex 侧在预算内完成，本次未测出停摆";
        } else {
            // 线程卡在 std::mutex 上无法退出：记录已完成快照后放弃线程。
            worker.detach();
            std_leaked_.store(true, std::memory_order_relaxed);
            run.std_side.completed = shared->completed.load(std::memory_order_relaxed);
            run.std_side.thread_leaked = true;
            run.std_side.deadline_hit = true;
            run.std_side.ops_per_sec =
                run.std_side.elapsed_ms > 0.0
                    ? static_cast<double>(run.std_side.completed) * 1000.0 /
                          run.std_side.elapsed_ms
                    : 0.0;
            run.std_side.note =
                "线程在 std::mutex::lock() 上停摆，超时后 detach（不阻塞主服务）";
        }
    }

    std::ostringstream verdict;
    if (run.std_side.thread_leaked) {
        verdict << "std::mutex 侧在 " << Fmt(run.std_side.elapsed_ms, 0)
                << "ms 内只完成 " << run.std_side.completed << "/" << n
                << " 次加锁后彻底停摆：持锁 Fiber 在临界区让出后，同一 M 调度到"
                   "等锁 Fiber，后者在 std::mutex::lock() 上把 M 卡死，持锁 "
                   "Fiber 再也排不上队。这不是 bug，是 std::mutex 不认识 Fiber "
                   "的必然结果（重启服务可清掉泄漏线程）。";
    } else if (run.std_side.completed == 0) {
        verdict << "std::mutex 侧完成 0 次，无法对比。";
    } else {
        const double ratio =
            run.std_side.ops_per_sec > 0.0
                ? run.sync_side.ops_per_sec / run.std_side.ops_per_sec
                : 0.0;
        verdict << "同一负载下 sync::Mutex 完成 " << run.sync_side.completed
                << "/" << n << " 次，耗时 " << Fmt(run.sync_side.elapsed_ms, 1)
                << "ms（" << Fmt(run.sync_side.ops_per_sec, 0) << " ops/s，P50 "
                << Fmt(run.sync_side.p50_us, 1) << "us）；std::mutex 完成 "
                << run.std_side.completed << "/" << n << " 次，耗时 "
                << Fmt(run.std_side.elapsed_ms, 1) << "ms（"
                << Fmt(run.std_side.ops_per_sec, 0) << " ops/s，P50 "
                << Fmt(run.std_side.p50_us, 1) << "us）。sync/std = "
                << Fmt(ratio, 2) << "。std::mutex 的等待阻塞的是 M，"
                << (concurrency > kSchedulerThreads
                        ? std::string("并发 Fiber 数大于 M 数（本次 ") +
                              std::to_string(concurrency) + " > " +
                              std::to_string(kSchedulerThreads) +
                              "），持锁 Fiber 一旦让出就可能整机停摆。"
                        : std::string("但本次并发（") +
                              std::to_string(concurrency) +
                              "）没有超过 M 数，差异不显著；把 concurrency "
                              "调到 8 以上可以观察停摆。");
    }
    run.verdict = verdict.str();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_ = run;
        history_.push_back(run);
        if (history_.size() > 12) {
            history_.erase(history_.begin());
        }
    }
    running_.store(false, std::memory_order_release);
}

void LockCompare::Reset() {
    if (Running()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    last_ = CompareRun{};
    history_.clear();
}

std::string LockCompare::StatusJson() {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto write_side = [](const CompareSide& side, std::ostringstream& out) {
        out << "{\"runtime\":\"" << JsonEscape(side.runtime) << "\""
            << ",\"completed\":" << side.completed
            << ",\"requested\":" << side.requested
            << ",\"elapsed_ms\":" << Fmt(side.elapsed_ms, 2)
            << ",\"ops_per_sec\":" << Fmt(side.ops_per_sec, 1)
            << ",\"p50_us\":" << Fmt(side.p50_us, 2)
            << ",\"p99_us\":" << Fmt(side.p99_us, 2)
            << ",\"max_wait_us\":" << Fmt(side.max_wait_us, 2)
            << ",\"deadline_hit\":" << (side.deadline_hit ? "true" : "false")
            << ",\"thread_leaked\":" << (side.thread_leaked ? "true" : "false")
            << ",\"note\":\"" << JsonEscape(side.note) << "\"}";
    };
    const auto write_run = [&write_side](const CompareRun& run,
                                         std::ostringstream& out) {
        out << "{\"at\":\"" << JsonEscape(run.at) << "\""
            << ",\"n\":" << run.n << ",\"concurrency\":" << run.concurrency
            << ",\"sync_mutex\":";
        write_side(run.sync_side, out);
        out << ",\"std_mutex\":";
        write_side(run.std_side, out);
        out << ",\"verdict\":\"" << JsonEscape(run.verdict) << "\"}";
    };

    std::ostringstream out;
    out << "{\"running\":"
        << (running_.load(std::memory_order_acquire) ? "true" : "false")
        << ",\"scheduler_threads\":" << kSchedulerThreads
        << ",\"budget_ms\":" << kCompareBudget.count() * 1000
        << ",\"last\":" << (last_.n == 0 ? "null" : "");
    if (last_.n != 0) {
        std::ostringstream run_out;
        write_run(last_, run_out);
        // 上面的占位需要替换，直接重建整个 JSON 更清晰。
        std::ostringstream full;
        full << "{\"running\":"
             << (running_.load(std::memory_order_acquire) ? "true" : "false")
             << ",\"scheduler_threads\":" << kSchedulerThreads
             << ",\"budget_ms\":" << kCompareBudget.count() * 1000 << ",\"last\":";
        write_run(last_, full);
        full << ",\"history\":[";
        for (std::size_t i = 0; i < history_.size(); ++i) {
            if (i != 0) {
                full << ",";
            }
            write_run(history_[i], full);
        }
        full << "]}";
        return full.str();
    }
    out << ",\"history\":[]}";
    return out.str();
}

}  // namespace demo01
