/**
 * @file fiber_lab.cpp
 * @brief Fiber 实验实现：理论串行 vs 实际并发。
 */
#include "fiber_lab.hpp"

#include "go2cpp/sync.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>
#include <thread>
#include <utility>

namespace demo01 {

namespace {

/// 结果保留的历史行数（UI 历史表）。
constexpr std::size_t kFiberHistoryRows = 12;
/// 串行基线采样次数（取中位数，抵消单次抖动）。
constexpr int kSerialSamples = 3;
/// 单次实验的硬上限：超过就标记 deadline_hit（避免 10k 档异常时永远卡住）。
constexpr auto kFiberDeadline = std::chrono::seconds(30);
/// WaitFor 使用的超时（毫秒）。
constexpr auto kJoinTimeout = std::chrono::milliseconds(30'000);

/// @brief 用原子 sink 承接计算结果，防止整段计算被优化掉。
std::atomic<std::uint64_t> g_sink{0};

/// @brief 把 double 折进原子 sink（保留整数位，足够证明计算发生）。
void SinkValue(double value) {
    const std::uint64_t bits =
        static_cast<std::uint64_t>(std::llround(value * 1e9));
    g_sink.fetch_add(bits | 1ULL, std::memory_order_relaxed);
}

}  // namespace

double BusyAccumulate(std::uint64_t iterations) {
    double accumulator = 0.125;
    constexpr double kScale = 1.0000000001;
    constexpr double kBias = 1e-12;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        accumulator = accumulator * kScale + kBias;
    }
    return accumulator;
}

void SimulateIoWork(std::uint64_t sleep_ms, std::uint64_t work_iters) {
    if (sleep_ms > 0) {
        // 在 Fiber 上：hook 把 nanosleep 变成 park（让出 M）；
        // 在普通线程上：真睡眠（bento/线程池语义）。
        std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
    }
    if (work_iters > 0) {
        SinkValue(BusyAccumulate(work_iters));
    }
}

// ---------------------------------------------------------------------------
// FiberLab
// ---------------------------------------------------------------------------

FiberLab::FiberLab(go2cpp::Scheduler& scheduler) : scheduler_(scheduler) {}

FiberLab::~FiberLab() { StopSampler(); }

bool FiberLab::Running() const { return running_.load(std::memory_order_acquire); }

bool FiberLab::Start(std::uint64_t n, const std::string& mode,
                     std::uint64_t sleep_ms, std::uint64_t work_iters,
                     std::string* message) {
    if (n == 0 || n > kMaxFiberSpawn) {
        *message = "fiber 数量必须在 1.." + std::to_string(kMaxFiberSpawn);
        return false;
    }
    if (mode != "io" && mode != "cpu") {
        *message = "mode 只支持 io / cpu";
        return false;
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
        *message = "上一次 Fiber 实验仍在运行，请等它完成";
        return false;
    }

    submitted_.store(0, std::memory_order_relaxed);
    completed_.store(0, std::memory_order_relaxed);
    inflight_.store(0, std::memory_order_relaxed);
    peak_inflight_.store(0, std::memory_order_relaxed);

    FiberRun run;
    run.at = NowStamp();
    run.n = n;
    run.mode = mode;
    run.sleep_ms = sleep_ms;
    run.work_iters = work_iters;

    scheduler_.spawn([this, run]() mutable { RunOnce(std::move(run)); });
    *message = "已启动：" + std::to_string(n) + " 个 Fiber，mode=" + mode;
    return true;
}

void FiberLab::RunOnce(FiberRun run) {
    const auto started = Clock::now();
    const auto deadline = started + kFiberDeadline;

    // ---- step1: 串行基线（3 次样本取中位）----
    // 单次 work 很小时（例如 CPU 模式 work_iters=800 只有 ~1µs），
    // steady_clock 分辨率会把样本压成 0，导致「理论串行」被严重低估、
    // 加速比出现 <1 的假象。这里对低于 0.25ms 的样本按 2 的幂批量重复，
    // 取平均值——仍是真实执行时间，只是把计时噪声摊薄。
    constexpr double kMinSerialSampleMs = 0.25;
    constexpr int kMaxSerialRepeat = 4096;
    std::vector<double> samples;
    samples.reserve(kSerialSamples);
    for (int i = 0; i < kSerialSamples; ++i) {
        const auto measure_once = [&run]() {
            const auto t0 = Clock::now();
            SimulateIoWork(run.sleep_ms, run.work_iters);
            return std::chrono::duration<double, std::milli>(Clock::now() - t0)
                .count();
        };
        double sample = measure_once();
        int repeat = 1;
        while (sample < kMinSerialSampleMs && repeat < kMaxSerialRepeat) {
            repeat *= 2;
            const auto t0 = Clock::now();
            for (int k = 0; k < repeat; ++k) {
                SimulateIoWork(run.sleep_ms, run.work_iters);
            }
            sample = std::chrono::duration<double, std::milli>(Clock::now() - t0)
                         .count() /
                     static_cast<double>(repeat);
        }
        samples.push_back(sample);
    }
    std::sort(samples.begin(), samples.end());
    run.serial_sample_ms = samples[samples.size() / 2];
    run.serial_estimate_ms = run.serial_sample_ms * static_cast<double>(run.n);

    // ---- step2: 并发创建 + 汇合 ----
    auto group = std::make_shared<go2cpp::sync::WaitGroup>();
    group->Add(static_cast<std::int64_t>(run.n));
    std::uint64_t failed_spawn = 0;
    const auto spawn_started = Clock::now();
    for (std::uint64_t i = 0; i < run.n; ++i) {
        const std::uint64_t current =
            inflight_.fetch_add(1, std::memory_order_relaxed) + 1;
        std::uint64_t peak = peak_inflight_.load(std::memory_order_relaxed);
        while (current > peak &&
               !peak_inflight_.compare_exchange_weak(peak, current,
                                                     std::memory_order_relaxed)) {
        }
        try {
            const auto task =
                scheduler_.spawn([this, &group, sleep_ms = run.sleep_ms,
                                  work_iters = run.work_iters] {
                    SimulateIoWork(sleep_ms, work_iters);
                    completed_.fetch_add(1, std::memory_order_relaxed);
                    inflight_.fetch_sub(1, std::memory_order_relaxed);
                    group->Done();
                });
            if (!task) {
                inflight_.fetch_sub(1, std::memory_order_relaxed);
                group->Done();
                ++failed_spawn;
            } else {
                submitted_.fetch_add(1, std::memory_order_relaxed);
            }
        } catch (...) {
            inflight_.fetch_sub(1, std::memory_order_relaxed);
            group->Done();
            ++failed_spawn;
        }
        if ((i & 0x3FFU) == 0 && Clock::now() >= deadline) {
            run.deadline_hit = true;
            const std::uint64_t remaining = run.n - i - 1;
            for (std::uint64_t k = 0; k < remaining; ++k) {
                group->Done();
            }
            break;
        }
    }
    run.spawn_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - spawn_started)
            .count();

    const bool joined = group->WaitFor(kJoinTimeout);
    if (!joined) {
        run.deadline_hit = true;
    }
    run.wall_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - spawn_started)
            .count();
    run.completed = completed_.load(std::memory_order_relaxed);
    run.per_fiber_us =
        run.n == 0 ? 0.0 : run.wall_ms * 1000.0 / static_cast<double>(run.n);
    run.speedup =
        run.wall_ms > 0.0001 ? run.serial_estimate_ms / run.wall_ms : 0.0;

    std::ostringstream note;
    if (failed_spawn > 0) {
        note << "创建失败 " << failed_spawn << " 个（检查栈内存/上限）；";
    }
    note << "串行样本 " << Fmt(run.serial_sample_ms, 2) << "ms × " << run.n
         << " = 理论 " << Fmt(run.serial_estimate_ms, 1) << "ms；实际 "
         << Fmt(run.wall_ms, 1) << "ms，加速 " << Fmt(run.speedup, 1) << "×";
    if (run.mode == "cpu") {
        note << "（CPU 模式受 P=" << kSchedulerThreads << " 限制，加速上限约 "
             << kSchedulerThreads << "×）";
    }
    if (run.deadline_hit) {
        note << "；到 30s 硬上限提前收敛";
    }
    run.note = note.str();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_ = run;
        history_.push_front(run);
        while (history_.size() > kFiberHistoryRows) {
            history_.pop_back();
        }
    }
    running_.store(false, std::memory_order_release);
}

void FiberLab::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    history_.clear();
    last_ = FiberRun{};
    completed_rate_.Clear();
    last_completed_ = 0;
}

void FiberLab::StartSampler() {
    if (sampler_started_) {
        return;
    }
    sampler_started_ = true;
    stop_sampler_.store(false, std::memory_order_release);
    sampler_ = std::thread([this] {
        while (!stop_sampler_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(kSampleInterval);
            const std::uint64_t current =
                completed_.load(std::memory_order_relaxed);
            const std::uint64_t delta =
                current >= last_completed_ ? current - last_completed_ : 0;
            last_completed_ = current;
            completed_rate_.Push(static_cast<double>(delta) * 2.0);
        }
    });
}

void FiberLab::StopSampler() {
    if (!sampler_started_) {
        return;
    }
    stop_sampler_.store(true, std::memory_order_release);
    if (sampler_.joinable()) {
        sampler_.join();
    }
    sampler_started_ = false;
}

std::string FiberLab::StatusJson() {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto write_run = [](const FiberRun& run, std::ostringstream& out) {
        out << "{\"at\":\"" << JsonEscape(run.at) << "\""
            << ",\"n\":" << run.n << ",\"mode\":\"" << JsonEscape(run.mode)
            << "\",\"sleep_ms\":" << run.sleep_ms
            << ",\"work_iters\":" << run.work_iters
            << ",\"serial_sample_ms\":" << Fmt(run.serial_sample_ms, 3)
            << ",\"serial_estimate_ms\":" << Fmt(run.serial_estimate_ms, 2)
            << ",\"spawn_ms\":" << Fmt(run.spawn_ms, 3)
            << ",\"wall_ms\":" << Fmt(run.wall_ms, 2)
            << ",\"speedup\":" << Fmt(run.speedup, 2)
            << ",\"per_fiber_us\":" << Fmt(run.per_fiber_us, 2)
            << ",\"completed\":" << run.completed
            << ",\"deadline_hit\":" << (run.deadline_hit ? "true" : "false")
            << ",\"note\":\"" << JsonEscape(run.note) << "\"}";
    };

    std::ostringstream out;
    out << "{\"running\":"
        << (running_.load(std::memory_order_acquire) ? "true" : "false")
        << ",\"submitted\":" << submitted_.load(std::memory_order_relaxed)
        << ",\"completed\":" << completed_.load(std::memory_order_relaxed)
        << ",\"inflight\":" << inflight_.load(std::memory_order_relaxed)
        << ",\"peak_inflight\":"
        << peak_inflight_.load(std::memory_order_relaxed) << ",\"last\":";
    if (last_.n == 0) {
        out << "null";
    } else {
        write_run(last_, out);
    }
    out << ",\"history\":[";
    bool first = true;
    for (const FiberRun& item : history_) {
        if (!first) {
            out << ",";
        }
        first = false;
        write_run(item, out);
    }
    out << "],\"rate\":[";
    const auto rates = completed_rate_.Values();
    for (std::size_t i = 0; i < rates.size(); ++i) {
        if (i != 0) {
            out << ",";
        }
        out << Fmt(rates[i], 1);
    }
    out << "],\"cpus\":" << CpuCount()
        << ",\"p_count\":" << scheduler_.processor_count() << "}";
    return out.str();
}

}  // namespace demo01
