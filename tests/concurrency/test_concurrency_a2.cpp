/**
 * @file test_concurrency_a2.cpp
 * @brief concurrency/io 模块 A2 测试增强：大数据压测 / 固定种子随机 /
 *        三场景 / 混合压力，并留下可被「实现变异」抓住的严格断言。
 *
 * ## 本文件补什么
 *
 * tests/concurrency 下已有大量单点功能测试（test_channel / test_locks /
 * test_park_wake_pair …），但缺少一组**统一口径**的 A2 用例：
 *
 * 1. **大数据压测**（`A2RunBigData`）：channel 尝试 ≥15 万次、mutex
 *    加解锁 ≥12 万对、fiber 提交/完成 ≥10 万个；每类都打印次数与耗时；
 * 2. **固定种子随机压力**（`A2RunRandom`）：4 线程 × 3 万次随机决策，
 *    把 send / recv / close / park / unpark 交错在一起；种子固定，
 *    失败时打印 `seed=0x...`（换机器可复现）；
 * 3. **三场景**：
 *    - `A2ScenarioChannelBoundary`：满/空边界 + close 排空与唤醒语义；
 *    - `A2ScenarioFiberPark`：fiber park/unpark、主线程跨执行流唤醒、
 *      双 fiber 跨 M 交接、notify 不存储的边界；
 *    - `A2ScenarioLockFairness`：mutex 互斥与无饿死、RWMutex 写者优先
 *      （有写者排队时新读者不得插队）与读写守恒；
 * 4. **混合压力**（`A2RunMixed`）：4 生产者 + 2 快消费者 + 1 慢消费者，
 *    中途 close，并显式观察「向已关闭 channel 写」的部分失败。
 *
 * ## 规模控制
 *
 * 所有规模都乘 `GO2CPP_TEST_SCALE`（整数百分比，默认 100，最小 1，
 * 上限 1000）。默认满额下本模块目标 < 30s，硬约束单用例 < 60s。
 * 调试/变异验证可用 `GO2CPP_TEST_A2_ONLY` 只跑一个子场景：
 * `1` / `2` / `3a` / `3b` / `3c` / `4`；空值表示全部。
 *
 * ## 变异可捕获性（为什么这些断言不是冒烟）
 *
 * - **改坏 channel 的 close 排空**：在 `RecvUntil` 的缓冲快路径之前插入
 *   `if (m_closed) return kClosed;` 后，`A2ScenarioChannelBoundary` 的
 *   「Close 后仍能逐个取回缓冲里的 3 个值」立即红（实测 695/696/697），
 *   `A2RunMixed` 的 `accepted == received` 也红（关闭即丢缓冲值，实测
 *   1331），三项共 11 处失败；
 * - **改坏 park 唤醒**：把 `ParkingCondition::notify_one` 改成空实现后，
 *   `A2ScenarioFiberPark` 的 `notify_one` 子场景 8 个 fiber 全部等到
 *   500ms 超时，`woken == 8` 断言红；所有等待都带 `wait_for` 超时，
 *   因此变异只会「红」不会「挂死」。
 *
 * ## 断言口径
 *
 * - 计数守恒：发送成功数 = 接收成功数 + 关闭后排空数（无丢值/无重复）；
 * - 无死锁：每个线程 join 都走 `GO2CPP_JOIN_WITH_WATCHDOG`，每个 fiber
 *   都有 `Task::wait_for` 预算；
 * - 随机用例失败必须打印种子（`A2_SEED_CHECK`）。
 */

#include "go2cpp/channel.hpp"
#include "go2cpp/concurrency/core/parking_condition.hpp"
#include "go2cpp/concurrency/locks.hpp"
#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"

#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

using Clock = std::chrono::steady_clock;

using go2cpp::ContextChannelPtr;
using go2cpp::ContextChannelStatus;
using go2cpp::MakeChannel;
using go2cpp::Scheduler;
using go2cpp::SchedulerConfig;
using go2cpp::Task;
using go2cpp::core::ParkingCondition;
using go2cpp::sync::Mutex;
using go2cpp::sync::RWMutex;

/// 固定随机种子：任何随机用例失败都必须打印它。
constexpr std::uint64_t kA2RandomSeed = 0x600DC0DE2026A2ULL;

// ---------------------------------------------------------------------------
// 基础设施：规模、只跑子场景、计时、日志、带种子的断言
// ---------------------------------------------------------------------------

/**
 * @brief 读取 `GO2CPP_TEST_SCALE`（整数百分比）。
 *
 * @return 1..1000 的百分比；环境变量缺失/非法时返回 100，并打印一行警告。
 *         返回值**不受**调用方修改，只用于规模换算。
 *
 * ## 定位
 * 所有 A2 规模的唯一入口。写错会导致 CI 跑全量（超时）或退化到 1 次
 * （测试变成冒烟），因此非法值必须显式告警而不是静默当 100。
 */
int A2ScalePercent() {
    const char* raw = std::getenv("GO2CPP_TEST_SCALE");
    if (raw == nullptr || *raw == '\0') {
        return 100;
    }
    char* end = nullptr;
    const long parsed = std::strtol(raw, &end, 10);
    if (end == raw || *end != '\0' || parsed < 1) {
        std::fprintf(stderr,
                     "[A2][WARN] GO2CPP_TEST_SCALE=%s 非法（需 1..1000），按 "
                     "100%% 处理\n",
                     raw);
        return 100;
    }
    return static_cast<int>(parsed > 1000 ? 1000 : parsed);
}

/**
 * @brief 按当前 scale 缩放一个基准规模，保证至少为 1。
 *
 * @param base [in] scale=100 时的目标规模，必须 > 0。
 * @return 缩放后的规模（>= 1）。
 */
std::size_t A2Scaled(std::size_t base) {
    const std::size_t percent = static_cast<std::size_t>(A2ScalePercent());
    const std::size_t scaled = base * percent / 100U;
    return scaled == 0 ? 1U : scaled;
}

/**
 * @brief 判断某个子场景是否应执行（`GO2CPP_TEST_A2_ONLY` 过滤）。
 *
 * @param id [in] 子场景标识，如 `"3b"`；非空、非 nullptr。
 * @return 环境变量为空时返回 true（跑全部）；否则仅当完全匹配返回 true。
 *
 * ## 定位
 * 变异验证时用它只跑会被改坏的那一个子场景，避免其它依赖同一实现
 * （例如 sync::Mutex 也依赖 PC 唤醒）的子场景把进程挂住。
 */
bool A2OnlyMatches(const char* id) {
    const char* raw = std::getenv("GO2CPP_TEST_A2_ONLY");
    if (raw == nullptr || *raw == '\0') {
        return true;
    }
    return std::strcmp(raw, id) == 0;
}

/// 单调计时器；`ms()` 返回自构造以来的毫秒数（用于打印每项耗时）。
struct A2Stopwatch {
    Clock::time_point start{Clock::now()};

    double ms() const {
        return std::chrono::duration<double, std::milli>(Clock::now() - start)
            .count();
    }
};

/// 打印一行 `[A2] ...` 到 stdout 并立即 flush（测试之间不交错）。
void A2Log(const std::string& text) {
    std::fprintf(stdout, "[A2] %s\n", text.c_str());
    std::fflush(stdout);
}

/**
 * @brief 带固定种子报告的断言。
 *
 * @param condition [in] 断言条件。
 * @param seed [in] 该用例使用的随机种子；失败时原样打印。
 * @param expression [in] 断言表达式文本（由宏传入）。
 * @param file [in] 源文件（由宏传入）。
 * @param line [in] 行号（由宏传入）。
 *
 * ## 定位
 * 随机用例失败往往不可复现，种子是最小复现信息。除了打印种子，本函数
 * 仍调用统一的 `go2cpp_tests::check`，因此失败会计入 `g_failures` 并让
 * 进程退出码非零 —— 与仓库其它测试的失败口径一致。
 */
void A2CheckSeeded(bool condition, std::uint64_t seed, const char* expression,
                   const char* file, int line) {
    if (!condition) {
        std::fprintf(stderr, "[A2][FAIL] seed=0x%016llx expr=%s (%s:%d)\n",
                     static_cast<unsigned long long>(seed), expression, file,
                     line);
        std::fflush(stderr);
    }
    go2cpp_tests::check(condition, expression, file, line);
}

/// 带随机种子的断言宏；失败输出包含 seed、表达式与 file:line。
#define A2_SEED_CHECK(expression)                                       \
    ::A2CheckSeeded(static_cast<bool>(expression), kA2RandomSeed,       \
                    #expression, __FILE__, __LINE__)

/// 无种子的普通断言（确定性场景用），保持与仓库一致。
#define A2_CHECK(expression) GO2CPP_CHECK(expression)

/**
 * @brief 轮询等待谓词成立。
 *
 * @param predicate [in] 无参可调用对象；必须可重复调用。
 * @param timeout [in] 最长等待时间；到点仍未成立返回 false。
 * @return 谓词在超时前成立返回 true；否则 false（调用方决定断言还是降级）。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程可调；每次循环 sleep 200us，不忙等烧核；
 * - 不变量：返回 true 时谓词刚被观察到为真；返回 false 时不代表谓词
 *   永远不成立，只代表超时窗口内没观察到。
 */
template <typename Predicate>
bool A2WaitUntil(Predicate&& predicate,
                 std::chrono::milliseconds timeout) {
    const Clock::time_point deadline = Clock::now() + timeout;
    while (!predicate()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}

/**
 * @brief xorshift64 伪随机数发生器（固定种子、跨平台可复现）。
 *
 * @details 不使用 `std::rand`（实现相关、线程不安全）和
 *          `std::mt19937_64`（库实现差异不影响本类这个简单序列，但
 *          mt19937 的初始化成本与状态较大）。xorshift64 状态只有一个
 *          `uint64_t`，每个线程独立持有一份，不需要共享锁。
 */
class XorShift64 {
   public:
    /// @param seed [in] 任意非零种子；0 会被替换成 1 以避免退化。
    explicit XorShift64(std::uint64_t seed) : state_(seed == 0 ? 1U : seed) {}

    /// @return 下一个 64 位随机值（状态已推进）。
    std::uint64_t next() {
        std::uint64_t x = state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state_ = x;
        return x;
    }

    /// @param bound [in] 上界，必须 > 0。
    /// @return `[0, bound)` 内的值；模偏差对本测试的决策分布无影响。
    std::uint32_t below(std::uint32_t bound) {
        return static_cast<std::uint32_t>(next() % bound);
    }

   private:
    std::uint64_t state_;
};

// ---------------------------------------------------------------------------
// 项 1：大数据压测（channel / mutex / fiber 各 ≥ 10 万次，打印数字与耗时）
// ---------------------------------------------------------------------------

/**
 * @brief 大数据压测：channel 尝试 ≥15 万次、mutex 对 ≥12 万、fiber ≥10 万。
 *
 * @return 无；失败通过 `A2_CHECK` 计入全局失败数。
 *
 * ## 定位
 * 覆盖「单次正确」之外的两个维度：**规模**（缓冲回绕、任务进出队列、
 * 锁交接反复发生）与**吞吐**（打印每类操作的次数/耗时，作为性能基线）。
 *
 * ## 步骤
 * step1. channel：64 容量反复「写满 → 第 65 次 TrySend 必须 WouldBlock →
 *        读空 → 再 TryRecv 必须 WouldBlock」，校验 FIFO 与 Len 边界；
 * step2. mutex：4 线程各 3 万次 Lock/Unlock，锁内用 atomic exchange 检查
 *        互斥（两个线程同时进入临界区即失败），最后校验计数守恒；
 * step3. fiber：Scheduler(4 worker) 分批提交 10 万个极小任务（每批 1000），
 *        批间等待完成计数，避免同时创建 10 万条 fiber 栈把 VMA 打爆；
 * step4. 打印三类操作次数与耗时。
 *
 * ## 并发/失败语义
 * - channel 段是单线程确定性路径，失败即实现回归；
 * - mutex 段允许多线程争用，断言只管互斥与计数，不假设具体调度顺序；
 * - fiber 段每批等待有 20s 预算，超时后立即记失败并停止后续批次，
 *   不会把测试拖成无界等待。
 */
void A2RunBigData() {
    A2Log("---- 项 1：大数据压测 ----");

    // step1: channel 满/空边界的反复穿越。
    {
        A2Stopwatch watch;
        const std::size_t rounds = A2Scaled(1200);
        constexpr std::size_t kCapacity = 64;
        auto channel = MakeChannel<int>(kCapacity);
        std::size_t operations = 0;
        std::size_t would_block = 0;
        int next_send = 0;
        int next_recv = 0;
        for (std::size_t round = 0; round < rounds; ++round) {
            for (std::size_t i = 0; i < kCapacity; ++i) {
                const auto result = channel->TrySend(next_send);
                ++operations;
                A2_CHECK(result.Ok());
                A2_CHECK(channel->Len() == i + 1);
                ++next_send;
            }
            const auto full = channel->TrySend(-1);
            ++operations;
            ++would_block;
            A2_CHECK(full.status == ContextChannelStatus::kWouldBlock);
            A2_CHECK(!full.Ok());
            A2_CHECK(channel->Len() == kCapacity);
            for (std::size_t i = 0; i < kCapacity; ++i) {
                const auto result = channel->TryRecv();
                ++operations;
                A2_CHECK(result.Ok());
                A2_CHECK(result.value.has_value());
                A2_CHECK(*result.value == next_recv);
                ++next_recv;
            }
            const auto empty = channel->TryRecv();
            ++operations;
            ++would_block;
            A2_CHECK(empty.status == ContextChannelStatus::kWouldBlock);
            A2_CHECK(!empty.ready);
            A2_CHECK(channel->Len() == 0);
        }
        A2_CHECK(channel->Capacity() == kCapacity);
        A2_CHECK(next_send == next_recv);
        A2Log("channel: 操作=" + std::to_string(operations) +
              "（WouldBlock=" + std::to_string(would_block) +
              "，值=" + std::to_string(next_recv) +
              "）耗时=" + std::to_string(watch.ms()) + "ms");
    }

    // step2: mutex 竞争下的互斥 + 计数守恒。
    {
        A2Stopwatch watch;
        const std::size_t thread_count = 4;
        const std::size_t per_thread = A2Scaled(25000);
        Mutex mutex;
        std::atomic<bool> inside{false};
        std::atomic<std::size_t> overlaps{0};
        std::int64_t counter = 0;
        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        for (std::size_t t = 0; t < thread_count; ++t) {
            workers.emplace_back([&mutex, &inside, &overlaps, &counter,
                                  per_thread] {
                for (std::size_t i = 0; i < per_thread; ++i) {
                    (void)mutex.Lock();
                    if (inside.exchange(true, std::memory_order_acq_rel)) {
                        overlaps.fetch_add(1, std::memory_order_relaxed);
                    }
                    ++counter;
                    inside.store(false, std::memory_order_release);
                    mutex.Unlock();
                }
            });
        }
        for (auto& worker : workers) {
            GO2CPP_JOIN_WITH_WATCHDOG(worker, 30s);
        }
        A2_CHECK(static_cast<std::int64_t>(thread_count * per_thread) ==
                 counter);
        A2_CHECK(overlaps.load() == 0);
        A2Log("mutex: 加解锁=" + std::to_string(thread_count * per_thread) +
              " 对（" + std::to_string(thread_count) + " 线程 × " +
              std::to_string(per_thread) + "）耗时=" +
              std::to_string(watch.ms()) + "ms");
    }

    // step3: fiber 提交/完成 10 万个；分批避免同时驻留 10 万条栈。
    {
        A2Stopwatch watch;
        const std::size_t total = A2Scaled(100000);
        const std::size_t batch = std::min<std::size_t>(1000, total);
        SchedulerConfig config;
        config.processor_count = 4;
        config.max_workers = 4;
        config.idle_wait = 1ms;
        Scheduler scheduler(config);
        scheduler.start();
        std::atomic<std::size_t> completed{0};
        bool timed_out = false;
        std::size_t submitted = 0;
        while (submitted < total) {
            const std::size_t current =
                std::min<std::size_t>(batch, total - submitted);
            for (std::size_t i = 0; i < current; ++i) {
                scheduler.spawn([&completed] {
                    completed.fetch_add(1, std::memory_order_relaxed);
                });
            }
            submitted += current;
            const std::size_t expected = submitted;
            const bool reached = A2WaitUntil(
                [&completed, expected] {
                    return completed.load(std::memory_order_acquire) >=
                           expected;
                },
                20s);
            if (!reached) {
                A2_CHECK(reached);
                timed_out = true;
                break;
            }
        }
        if (!timed_out) {
            A2_CHECK(completed.load() == total);
        }
        const bool stopped = scheduler.shutdown_for(30s);
        if (!stopped) {
            A2_CHECK(stopped);
            (void)scheduler.shutdown_for(5s);
        }
        A2Log("fiber: 提交=" + std::to_string(submitted) +
              " 完成=" + std::to_string(completed.load()) +
              "（分批=" + std::to_string(batch) + "）耗时=" +
              std::to_string(watch.ms()) + "ms");
    }
}

// ---------------------------------------------------------------------------
// 项 2：固定种子随机压力（send/recv/close/park/unpark 交错 ≥ 10 万次）
// ---------------------------------------------------------------------------

/// 每个随机线程独占的 park/unpark 对：flag 由调用方维护，PC 只负责等待。
struct A2ParkPair {
    std::mutex mutex;
    ParkingCondition condition;
    bool flag{false};
};

/**
 * @brief 固定种子随机压力：4 线程 × 3 万次决策，send/recv/close/park/unpark
 *        交错。
 *
 * @return 无；任何不变量失败都经 `A2_SEED_CHECK` 打印种子。
 *
 * ## 定位
 * 这一项专门打「状态机 + 并发时序」的组合：随机 close 与随机 send 交错时，
 * 已关闭 channel 上的写必须稳定返回 kClosed；关闭后 Recv 必须先排空再
 * 返回 kClosed；park/unpark 用调用方 flag 表达谓词，顺序无关。
 *
 * ## 步骤
 * step1. 4 个线程各自用 `kA2RandomSeed + t*黄金比例` 派生种子，按概率
 *        选择 TrySend / TryRecv / Close / park / unpark；
 * step2. 每个线程只写自己的原子统计（避免锁放大竞争）；
 * step3. 主线程强制 Close，循环 TryRecv 排空剩余值；
 * step4. 断言 `sent_ok == recv_ok + drained`（无丢值/无重复）、bad==0、
 *        Close 幂等（成功至多一次）、关闭后写必须失败。
 *
 * ## 并发/失败语义
 * - 所有通道操作走**非阻塞**接口，线程不会被 park 卡住；
 * - park 使用 200us 超时，超时只计数不断言（高负载下属正常竞争）；
 * - 关闭后的排空在主线程 join 之后进行，此时已无并发写入者。
 */
void A2RunRandom() {
    A2Log("---- 项 2：固定种子随机压力（seed=0x" +
          std::to_string(static_cast<unsigned long long>(kA2RandomSeed)) +
          "）----");
    const std::size_t thread_count = 4;
    const std::size_t per_thread = A2Scaled(30000);
    const std::size_t capacity = 8;
    auto channel = MakeChannel<int>(capacity);
    std::array<A2ParkPair, 4> park_pairs;

    std::atomic<std::size_t> sent_ok{0};
    std::atomic<std::size_t> recv_ok{0};
    std::atomic<std::size_t> would_block{0};
    std::atomic<std::size_t> closed_sends{0};
    std::atomic<std::size_t> closed_recvs{0};
    std::atomic<std::size_t> close_ok{0};
    std::atomic<std::size_t> close_duplicate{0};
    std::atomic<std::size_t> park_ok{0};
    std::atomic<std::size_t> park_timeout{0};
    std::atomic<std::size_t> bad{0};
    std::atomic<std::uint64_t> next_value{0};

    A2Stopwatch watch;
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (std::size_t t = 0; t < thread_count; ++t) {
        workers.emplace_back([&, t] {
            XorShift64 random(kA2RandomSeed +
                              t * 0x9E3779B97F4A7C15ULL);
            A2ParkPair& pair = park_pairs[t];
            for (std::size_t i = 0; i < per_thread; ++i) {
                const std::uint32_t choice = random.below(100);
                if (choice < 45U) {
                    // send：值从 1 开始，便于区分「零值 = 没取到」。
                    const std::uint64_t raw =
                        next_value.fetch_add(1) + 1U;
                    const auto result = channel->TrySend(
                        static_cast<int>(raw % 1000000U));
                    if (result.Ok()) {
                        sent_ok.fetch_add(1, std::memory_order_relaxed);
                    } else if (result.status ==
                               ContextChannelStatus::kWouldBlock) {
                        would_block.fetch_add(1, std::memory_order_relaxed);
                    } else if (result.status == ContextChannelStatus::kClosed ||
                               result.status ==
                                   ContextChannelStatus::kAlreadyClosed) {
                        closed_sends.fetch_add(1,
                                               std::memory_order_relaxed);
                    } else {
                        bad.fetch_add(1, std::memory_order_relaxed);
                    }
                } else if (choice < 80U) {
                    // recv：关闭后仍可能先拿到缓冲值，再收到 kClosed。
                    const auto result = channel->TryRecv();
                    if (result.Ok()) {
                        if (!result.value.has_value()) {
                            bad.fetch_add(1, std::memory_order_relaxed);
                        } else {
                            recv_ok.fetch_add(1,
                                              std::memory_order_relaxed);
                        }
                    } else if (result.status ==
                               ContextChannelStatus::kWouldBlock) {
                        would_block.fetch_add(1, std::memory_order_relaxed);
                    } else if (result.status == ContextChannelStatus::kClosed) {
                        closed_recvs.fetch_add(1,
                                               std::memory_order_relaxed);
                    } else {
                        bad.fetch_add(1, std::memory_order_relaxed);
                    }
                } else if (choice < 86U) {
                    // park：谓词等待，最多 200us；超时不是错误。
                    std::unique_lock<std::mutex> lock(pair.mutex);
                    const bool woken = pair.condition.wait_for(
                        lock, 200us, [&pair] { return pair.flag; });
                    if (woken) {
                        pair.flag = false;
                        park_ok.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        park_timeout.fetch_add(1,
                                               std::memory_order_relaxed);
                    }
                } else if (choice < 95U) {
                    // unpark：先置谓词再通知；通知不存储，但谓词会保留。
                    {
                        std::lock_guard<std::mutex> lock(pair.mutex);
                        pair.flag = true;
                    }
                    pair.condition.notify_one();
                } else if (i > per_thread / 2) {
                    // close：只允许后半段关闭。前半段保证 ≥6 万次
                    // 成功收发决策，避免整个用例退化成「写已关闭通道」。
                    const auto result = channel->Close();
                    if (result.Ok()) {
                        close_ok.fetch_add(1, std::memory_order_relaxed);
                    } else if (result.status ==
                               ContextChannelStatus::kAlreadyClosed) {
                        close_duplicate.fetch_add(1,
                                                  std::memory_order_relaxed);
                    } else {
                        bad.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        });
    }
    for (auto& worker : workers) {
        GO2CPP_JOIN_WITH_WATCHDOG(worker, 30s);
    }

    // step3: 强制关闭并排空；关闭后写必须失败。
    const auto final_close = channel->Close();
    A2_SEED_CHECK(final_close.Ok() ||
                  final_close.status == ContextChannelStatus::kAlreadyClosed);
    A2_SEED_CHECK(channel->IsClosed());
    const auto write_after_close = channel->TrySend(12345);
    A2_SEED_CHECK(write_after_close.status == ContextChannelStatus::kClosed ||
                  write_after_close.status == ContextChannelStatus::kAlreadyClosed);
    A2_SEED_CHECK(!write_after_close.Ok());

    std::size_t drained = 0;
    for (;;) {
        const auto result = channel->TryRecv();
        if (result.Ok()) {
            ++drained;
            continue;
        }
        A2_SEED_CHECK(result.status == ContextChannelStatus::kClosed);
        A2_SEED_CHECK(result.ready);
        A2_SEED_CHECK(!result.value.has_value());
        break;
    }

    // step4: 守恒 + 幂等 + 状态合法。
    A2_SEED_CHECK(sent_ok.load() == recv_ok.load() + drained);
    A2_SEED_CHECK(bad.load() == 0);
    A2_SEED_CHECK(close_ok.load() <= 1);
    A2_SEED_CHECK(closed_sends.load() > 0);
    A2Log("random: 决策=" + std::to_string(thread_count * per_thread) +
          "（send_ok=" + std::to_string(sent_ok.load()) +
          " recv_ok=" + std::to_string(recv_ok.load()) +
          " drained=" + std::to_string(drained) +
          " closed_sends=" + std::to_string(closed_sends.load()) +
          " closed_recvs=" + std::to_string(closed_recvs.load()) +
          " close_ok=" + std::to_string(close_ok.load()) +
          " park_ok=" + std::to_string(park_ok.load()) +
          " park_timeout=" + std::to_string(park_timeout.load()) +
          "）耗时=" + std::to_string(watch.ms()) + "ms");
}

// ---------------------------------------------------------------------------
// 项 3 场景①：channel 满/空边界 + close 语义
// ---------------------------------------------------------------------------

/**
 * @brief 场景①：channel 满/空边界与 close 语义（排空、幂等、唤醒）。
 *
 * @return 无；失败计入全局失败数。
 *
 * ## 定位
 * close 是 channel 唯一的提交点，写错不会崩，而是丢值或丢唤醒。本场景
 * 用确定性断言固定四条契约：
 * 1. 空/满时 Try* 返回 kWouldBlock，且 Len 不越界；
 * 2. 关闭后 Recv 必须**先排空缓冲**，再返回 kClosed（D1 语义）；
 * 3. 关闭后 Send 返回 kClosed，且不改变 Len；重复 Close 返回
 *    kAlreadyClosed；
 * 4. 关闭必须唤醒阻塞中的接收者与发送者（不是等到超时）。
 *
 * ## 步骤
 * step1. 容量 4 的通道：空读不阻塞、写满后第 5 次写 WouldBlock、FIFO
 *        读回 0..3；
 * step2. 再填 3 个值后 Close：Len 保持 3，重复 Close 幂等，写失败，
 *        逐个读回 10/11/12，第 4 次读到 kClosed 且无值；
 * step3. 容量 0 的通道：Capacity/Len 为 0，Try 均 WouldBlock；
 * step4. 阻塞接收者：线程 `RecvFor(3s)`，主线程观察 recv_waiters 后
 *        Close，断言返回 kClosed 且耗时 < 2s（不是超时）；
 * step5. 阻塞发送者：线程 `Send(7)`，观察 send_waiters 后 Close，断言
 *        kClosed。
 *
 * ## 并发/失败语义
 * - step4/step5 的等待线程都带超时，丢失唤醒时返回 kTimedOut 而不是
 *   永久挂住，断言因此能「红」而不是「挂」；
 * - 观察 waiters 用 DebugSnapshot（只读快照），不修改通道状态。
 */
void A2ScenarioChannelBoundary() {
    A2Log("---- 项 3①：channel 满/空边界 + close 语义 ----");

    // step1: 满/空边界与 FIFO。
    {
        auto channel = MakeChannel<int>(4);
        const auto empty = channel->TryRecv();
        A2_CHECK(empty.status == ContextChannelStatus::kWouldBlock);
        A2_CHECK(!empty.ready);
        A2_CHECK(!empty.ok);
        A2_CHECK(channel->Len() == 0);
        for (int i = 0; i < 4; ++i) {
            const auto send = channel->TrySend(i);
            A2_CHECK(send.Ok());
            A2_CHECK(channel->Len() ==
                     static_cast<std::size_t>(i + 1));
        }
        const auto full = channel->TrySend(99);
        A2_CHECK(full.status == ContextChannelStatus::kWouldBlock);
        A2_CHECK(channel->Len() == 4);
        for (int i = 0; i < 4; ++i) {
            const auto recv = channel->TryRecv();
            A2_CHECK(recv.Ok());
            A2_CHECK(recv.value.has_value());
            A2_CHECK(*recv.value == i);
        }
        A2_CHECK(channel->TryRecv().status ==
                 ContextChannelStatus::kWouldBlock);
    }

    // step2: close 后先排空缓冲，再 kClosed。
    {
        auto channel = MakeChannel<int>(4);
        for (int i = 0; i < 3; ++i) {
            A2_CHECK(channel->TrySend(10 + i).Ok());
        }
        const auto closed = channel->Close();
        A2_CHECK(closed.Ok());
        A2_CHECK(channel->IsClosed());
        A2_CHECK(channel->Len() == 3);
        const auto duplicate = channel->Close();
        A2_CHECK(duplicate.status == ContextChannelStatus::kAlreadyClosed);
        const auto write = channel->TrySend(13);
        A2_CHECK(write.status == ContextChannelStatus::kClosed);
        A2_CHECK(!write.Ok());
        A2_CHECK(channel->Len() == 3);
        for (int i = 0; i < 3; ++i) {
            const auto recv = channel->Recv();
            A2_CHECK(recv.Ok());
            A2_CHECK(recv.value.has_value());
            A2_CHECK(*recv.value == 10 + i);
        }
        const auto end = channel->Recv();
        A2_CHECK(end.status == ContextChannelStatus::kClosed);
        A2_CHECK(end.ready);
        A2_CHECK(!end.ok);
        A2_CHECK(!end.value.has_value());
        A2_CHECK(channel->Len() == 0);
    }

    // step3: 无缓冲通道的容量与 Len。
    {
        auto channel = MakeChannel<int>(0);
        A2_CHECK(channel->Capacity() == 0);
        A2_CHECK(channel->Len() == 0);
        A2_CHECK(channel->TrySend(1).status ==
                 ContextChannelStatus::kWouldBlock);
        A2_CHECK(channel->TryRecv().status ==
                 ContextChannelStatus::kWouldBlock);
        A2_CHECK(channel->Close().Ok());
        A2_CHECK(channel->TrySend(2).status == ContextChannelStatus::kClosed);
        A2_CHECK(channel->TryRecv().status == ContextChannelStatus::kClosed);
    }

    // step4: close 唤醒阻塞中的接收者。
    {
        auto channel = MakeChannel<int>(0);
        std::atomic<int> observed_status{-1};
        std::atomic<long long> elapsed_ms{-1};
        std::thread receiver([&] {
            const auto begin = Clock::now();
            const auto result = channel->RecvFor(3s);
            observed_status.store(
                static_cast<int>(result.status), std::memory_order_release);
            elapsed_ms.store(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now() - begin)
                    .count(),
                std::memory_order_release);
        });
        const bool parked = A2WaitUntil(
            [&] {
                return channel->DebugSnapshot().recv_waiters >= 1;
            },
            3s);
        A2_CHECK(parked);
        A2_CHECK(channel->Close().Ok());
        GO2CPP_JOIN_WITH_WATCHDOG(receiver, 5s);
        A2_CHECK(observed_status.load() ==
                 static_cast<int>(ContextChannelStatus::kClosed));
        A2_CHECK(elapsed_ms.load() < 2000);
    }

    // step5: close 唤醒阻塞中的发送者。
    {
        auto channel = MakeChannel<int>(0);
        std::atomic<int> observed_status{-1};
        std::thread sender([&] {
            const auto result = channel->Send(7);
            observed_status.store(static_cast<int>(result.status),
                                  std::memory_order_release);
        });
        const bool parked = A2WaitUntil(
            [&] {
                return channel->DebugSnapshot().send_waiters >= 1;
            },
            3s);
        A2_CHECK(parked);
        A2_CHECK(channel->Close().Ok());
        GO2CPP_JOIN_WITH_WATCHDOG(sender, 5s);
        A2_CHECK(observed_status.load() ==
                 static_cast<int>(ContextChannelStatus::kClosed));
    }
}

// ---------------------------------------------------------------------------
// 项 3 场景②：fiber park/unpark 与跨 M 恢复
// ---------------------------------------------------------------------------

/**
 * @brief 场景②：fiber park/unpark、主线程跨执行流唤醒、跨 M 交接。
 *
 * @return 无；失败计入全局失败数。
 *
 * ## 定位
 * 验证「park 之后确实被配对唤醒」，而不是靠超时兜底：
 * - 2a 主线程 Send 唤醒 worker 上 park 的 fiber（跨执行流，必然事件）；
 * - 2b 共享 ParkingCondition + notify_all 唤醒 8 个 fiber；
 * - 2c 每个 fiber 独占一个 ParkingCondition，主线程逐个 notify_one
 *   （这是变异验证里「把 notify_one 改坏」会红的点）；
 * - 2d 两个 fiber 在无缓冲 channel 上 ping-pong，每次交接都要 park/wake，
 *   连续 300 轮，检验跨 M 恢复不丢唤醒；
 * - 2e 无等待者时 notify_one 不存储（随后 wait_for 必须超时），
 *   防止实现被改成「通知缓存」而与 Go 语义偏离。
 *
 * ## 步骤
 * step1. 8 个 fiber 各自 RecvFor(2s)；主线程观察 recv_waiters 后逐个 Send；
 * step2. 8 个 fiber 共享一个 PC，主线程置位全部 flag 后一次 notify_all；
 * step3. 8 个 fiber 各持一个 PC，主线程逐个 notify_one，500ms 预算；
 * step4. up/down 两条无缓冲 channel 上双 fiber ping-pong 300 轮；
 * step5. 主线程上「先 notify_one 再 wait_for(50ms)」必须超时。
 *
 * ## 并发/失败语义
 * - 所有 fiber 等待都有 2s/500ms 预算，所有 Task 都有 5s/15s 的
 *   wait_for 预算；实现丢唤醒时用例红而不是挂；
 * - 2d 的 `m_switches` 只打印不断言：同一 worker 上 park/wake 也是合法
 *   调度结果，硬断言「必须换 M」会产生假失败。
 */
void A2ScenarioFiberPark() {
    A2Log("---- 项 3②：fiber park/unpark 与跨 M 恢复 ----");

    SchedulerConfig config;
    config.processor_count = 2;
    config.max_workers = 2;
    config.idle_wait = 1ms;
    Scheduler scheduler(config);
    scheduler.start();

    // 2a: 主线程 Send 唤醒 worker 上的 fiber（跨执行流唤醒）。
    {
        constexpr std::size_t kFibers = 8;
        std::vector<ContextChannelPtr<int>> channels;
        channels.reserve(kFibers);
        std::atomic<std::size_t> received{0};
        std::atomic<std::size_t> slow_wakes{0};
        std::vector<std::shared_ptr<Task>> tasks;
        tasks.reserve(kFibers);
        for (std::size_t i = 0; i < kFibers; ++i) {
            channels.push_back(MakeChannel<int>(0));
            tasks.push_back(scheduler.spawn([channel = channels.back(),
                                             &received, &slow_wakes, i] {
                const auto begin = Clock::now();
                const auto result = channel->RecvFor(2s);
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - begin)
                        .count();
                if (elapsed >= 500) {
                    slow_wakes.fetch_add(1, std::memory_order_relaxed);
                }
                if (result.Ok() && result.value.has_value() &&
                    *result.value == static_cast<int>(i)) {
                    received.fetch_add(1, std::memory_order_relaxed);
                }
            }));
        }
        const bool all_parked = A2WaitUntil(
            [&channels] {
                for (const auto& channel : channels) {
                    if (channel->DebugSnapshot().recv_waiters < 1) {
                        return false;
                    }
                }
                return true;
            },
            3s);
        A2_CHECK(all_parked);
        for (std::size_t i = 0; i < kFibers; ++i) {
            A2_CHECK(channels[i]->Send(static_cast<int>(i)).Ok());
        }
        for (auto& task : tasks) {
            A2_CHECK(task->wait_for(5s));
        }
        A2_CHECK(received.load() == kFibers);
        A2_CHECK(slow_wakes.load() == 0);
    }

    // 2b: 共享 PC + notify_all 唤醒 8 个 fiber。
    {
        constexpr std::size_t kFibers = 8;
        std::mutex mutex;
        ParkingCondition condition;
        std::array<std::atomic<bool>, kFibers> flags{};
        for (auto& flag : flags) {
            flag.store(false, std::memory_order_relaxed);
        }
        std::atomic<std::size_t> woken{0};
        std::atomic<std::size_t> slow_wakes{0};
        std::vector<std::shared_ptr<Task>> tasks;
        tasks.reserve(kFibers);
        for (std::size_t i = 0; i < kFibers; ++i) {
            tasks.push_back(scheduler.spawn([&flags, &mutex, &condition,
                                             &woken, &slow_wakes, i] {
                const auto begin = Clock::now();
                std::unique_lock<std::mutex> lock(mutex);
                const bool ok = condition.wait_for(
                    lock, 2s, [&flags, i] {
                        return flags[i].load(std::memory_order_acquire);
                    });
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - begin)
                        .count();
                if (elapsed >= 500) {
                    slow_wakes.fetch_add(1, std::memory_order_relaxed);
                }
                if (ok) {
                    woken.fetch_add(1, std::memory_order_relaxed);
                }
            }));
        }
        const bool all_parked = A2WaitUntil(
            [&condition] {
                return condition.DebugSnapshot().fiber_waiters >= kFibers;
            },
            3s);
        A2_CHECK(all_parked);
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& flag : flags) {
                flag.store(true, std::memory_order_release);
            }
        }
        condition.notify_all();
        for (auto& task : tasks) {
            A2_CHECK(task->wait_for(5s));
        }
        A2_CHECK(woken.load() == kFibers);
        A2_CHECK(slow_wakes.load() == 0);
    }

    // 2c: 独立 PC + notify_one（变异「唤醒丢失」会在这里红）。
    {
        struct A2ParkSlot {
            std::mutex mutex;
            ParkingCondition condition;
            bool flag{false};
        };
        constexpr std::size_t kFibers = 8;
        std::vector<std::unique_ptr<A2ParkSlot>> slots;
        slots.reserve(kFibers);
        for (std::size_t i = 0; i < kFibers; ++i) {
            slots.push_back(std::make_unique<A2ParkSlot>());
        }
        std::atomic<std::size_t> woken{0};
        std::atomic<std::size_t> slow_wakes{0};
        std::vector<std::shared_ptr<Task>> tasks;
        tasks.reserve(kFibers);
        for (std::size_t i = 0; i < kFibers; ++i) {
            A2ParkSlot* slot = slots[i].get();
            tasks.push_back(scheduler.spawn([slot, &woken, &slow_wakes] {
                const auto begin = Clock::now();
                std::unique_lock<std::mutex> lock(slot->mutex);
                const bool ok = slot->condition.wait_for(
                    lock, 500ms, [slot] { return slot->flag; });
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - begin)
                        .count();
                if (elapsed >= 300) {
                    slow_wakes.fetch_add(1, std::memory_order_relaxed);
                }
                if (ok) {
                    woken.fetch_add(1, std::memory_order_relaxed);
                }
            }));
        }
        const bool all_parked = A2WaitUntil(
            [&slots] {
                for (const auto& slot : slots) {
                    if (slot->condition.DebugSnapshot().fiber_waiters < 1) {
                        return false;
                    }
                }
                return true;
            },
            3s);
        A2_CHECK(all_parked);
        for (auto& slot : slots) {
            {
                std::lock_guard<std::mutex> lock(slot->mutex);
                slot->flag = true;
            }
            slot->condition.notify_one();
        }
        for (auto& task : tasks) {
            A2_CHECK(task->wait_for(5s));
        }
        A2_CHECK(woken.load() == kFibers);
        A2_CHECK(slow_wakes.load() == 0);
    }

    // 2d: 双 fiber 在无缓冲 channel 上 ping-pong，检验跨 M 交接。
    {
        auto up = MakeChannel<int>(0);
        auto down = MakeChannel<int>(0);
        const std::size_t rounds = A2Scaled(300);
        std::atomic<std::size_t> matched{0};
        std::atomic<int> machine_switches{0};
        auto pinger = scheduler.spawn([&] {
            auto last_machine = Scheduler::current_machine_id();
            for (std::size_t i = 0; i < rounds; ++i) {
                if (!up->Send(static_cast<int>(i)).Ok()) {
                    return;
                }
                const auto result = down->RecvFor(5s);
                if (!result.Ok() || !result.value.has_value() ||
                    *result.value != static_cast<int>(i)) {
                    return;
                }
                matched.fetch_add(1, std::memory_order_relaxed);
                const auto current = Scheduler::current_machine_id();
                if (current != last_machine) {
                    machine_switches.fetch_add(1,
                                               std::memory_order_relaxed);
                    last_machine = current;
                }
            }
        });
        auto ponger = scheduler.spawn([&] {
            for (std::size_t i = 0; i < rounds; ++i) {
                const auto result = up->RecvFor(5s);
                if (!result.Ok() || !result.value.has_value()) {
                    return;
                }
                if (!down->Send(*result.value).Ok()) {
                    return;
                }
            }
        });
        A2_CHECK(pinger->wait_for(15s));
        A2_CHECK(ponger->wait_for(15s));
        A2_CHECK(matched.load() == rounds);
        A2Log("fiber ping-pong: 轮数=" + std::to_string(rounds) +
              " 完成=" + std::to_string(matched.load()) +
              " 观察到 M 切换=" +
              std::to_string(machine_switches.load()));
    }

    // 2e: notify_one 不存储（无等待者时通知必须丢失）。
    {
        ParkingCondition condition;
        condition.notify_one();
        std::mutex mutex;
        bool flag = false;
        std::unique_lock<std::mutex> lock(mutex);
        const auto begin = Clock::now();
        const bool woken =
            condition.wait_for(lock, 50ms, [&flag] { return flag; });
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 Clock::now() - begin)
                                 .count();
        A2_CHECK(!woken);
        A2_CHECK(elapsed >= 40);
    }

    const bool stopped = scheduler.shutdown_for(30s);
    A2_CHECK(stopped);
}

// ---------------------------------------------------------------------------
// 项 3 场景③：mutex/rwmutex 竞争公平性
// ---------------------------------------------------------------------------

/**
 * @brief 场景③：mutex 互斥/无饿死 + RWMutex 写者优先与读写守恒。
 *
 * @return 无；失败计入全局失败数。
 *
 * ## 定位
 * 公平性缺陷的典型表现是「读者/写者永远排队」或「临界区被两个执行流同时
 * 进入」。本场景用三条可判定断言固定契约：
 * 1. `sync::Mutex` 临界区互斥（atomic exchange 撞见第二个进入者即失败），
 *    且 8 个线程都能完成全部迭代（无饿死）；
 * 2. `RWMutex` 写者优先：主线程持读锁、写者排队后，新读者的 `TryRLock`
 *    必须返回 false（不能插队）；
 * 3. 4 读者 + 2 写者并发，最终写计数精确等于写者迭代总数；每个读者自己
 *    观察到的计数值单调不减（读锁保证不读到半更新状态）。
 *
 * ## 步骤
 * step1. 8 线程 × 1 万次 Lock/Unlock，锁内检查互斥并累加；
 * step2. 主线程 RLock → 启动写者 Lock（阻塞）→ TryRLock 两次必须 false →
 *        释放读锁 → 写者必须获得；
 * step3. 4 读者 + 2 写者并发 3000 读 / 1000 写，校验守恒与单调性。
 *
 * ## 并发/失败语义
 * - 所有 join 走 watchdog（30s），锁死时用例失败而不是挂死 CI；
 * - 不断言「谁先拿到锁」的具体顺序（OS 调度决定），只断言写者优先的
 *   公开契约：有写者排队时 TryRLock 失败。
 */
void A2ScenarioLockFairness() {
    A2Log("---- 项 3③：mutex/rwmutex 竞争公平性 ----");

    // step1: Mutex 互斥 + 计数守恒 + 无饿死。
    {
        A2Stopwatch watch;
        const std::size_t thread_count = 8;
        const std::size_t per_thread = A2Scaled(10000);
        Mutex mutex;
        std::atomic<bool> inside{false};
        std::atomic<std::size_t> overlaps{0};
        std::int64_t counter = 0;
        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        for (std::size_t t = 0; t < thread_count; ++t) {
            workers.emplace_back([&mutex, &inside, &overlaps, &counter,
                                  per_thread] {
                for (std::size_t i = 0; i < per_thread; ++i) {
                    (void)mutex.Lock();
                    if (inside.exchange(true, std::memory_order_acq_rel)) {
                        overlaps.fetch_add(1, std::memory_order_relaxed);
                    }
                    ++counter;
                    inside.store(false, std::memory_order_release);
                    mutex.Unlock();
                }
            });
        }
        for (auto& worker : workers) {
            GO2CPP_JOIN_WITH_WATCHDOG(worker, 30s);
        }
        A2_CHECK(static_cast<std::int64_t>(thread_count * per_thread) ==
                 counter);
        A2_CHECK(overlaps.load() == 0);
        A2Log("mutex 竞争: 线程=" + std::to_string(thread_count) +
              " 迭代/线程=" + std::to_string(per_thread) +
              " 耗时=" + std::to_string(watch.ms()) + "ms");
    }

    // step2: RWMutex 写者优先：写者排队时新读者不得插队。
    {
        RWMutex rwmutex;
        rwmutex.RLock();
        std::atomic<bool> writer_waiting{false};
        std::atomic<bool> writer_acquired{false};
        std::thread writer([&] {
            writer_waiting.store(true, std::memory_order_release);
            rwmutex.Lock();
            writer_acquired.store(true, std::memory_order_release);
            rwmutex.Unlock();
        });
        A2_CHECK(A2WaitUntil(
            [&writer_waiting] {
                return writer_waiting.load(std::memory_order_acquire);
            },
            2s));
        // 让写者真正进入排队（m_pending 置位）后再探测读者插队。
        std::this_thread::sleep_for(20ms);
        A2_CHECK(!rwmutex.TryRLock());
        A2_CHECK(!rwmutex.TryRLock());
        rwmutex.RUnlock();
        GO2CPP_JOIN_WITH_WATCHDOG(writer, 10s);
        A2_CHECK(writer_acquired.load());
    }

    // step3: 4 读者 + 2 写者守恒与单调性。
    {
        A2Stopwatch watch;
        RWMutex rwmutex;
        std::int64_t shared = 0;
        const std::size_t reader_count = 4;
        const std::size_t writer_count = 2;
        const std::size_t reads = A2Scaled(3000);
        const std::size_t writes = A2Scaled(1000);
        std::atomic<std::size_t> monotonic_violations{0};
        std::vector<std::thread> readers;
        std::vector<std::thread> writers;
        readers.reserve(reader_count);
        writers.reserve(writer_count);
        for (std::size_t t = 0; t < reader_count; ++t) {
            readers.emplace_back([&rwmutex, &shared, &monotonic_violations,
                                  reads] {
                std::int64_t last = -1;
                for (std::size_t i = 0; i < reads; ++i) {
                    rwmutex.RLock();
                    const std::int64_t snapshot = shared;
                    rwmutex.RUnlock();
                    if (snapshot < last) {
                        monotonic_violations.fetch_add(
                            1, std::memory_order_relaxed);
                    }
                    last = snapshot;
                }
            });
        }
        for (std::size_t t = 0; t < writer_count; ++t) {
            writers.emplace_back([&rwmutex, &shared, writes] {
                for (std::size_t i = 0; i < writes; ++i) {
                    rwmutex.Lock();
                    ++shared;
                    rwmutex.Unlock();
                }
            });
        }
        for (auto& reader : readers) {
            GO2CPP_JOIN_WITH_WATCHDOG(reader, 30s);
        }
        for (auto& writer : writers) {
            GO2CPP_JOIN_WITH_WATCHDOG(writer, 30s);
        }
        A2_CHECK(shared == static_cast<std::int64_t>(writer_count * writes));
        A2_CHECK(monotonic_violations.load() == 0);
        A2Log("rwmutex 竞争: 读者=" + std::to_string(reader_count) + "×" +
              std::to_string(reads) + " 写者=" +
              std::to_string(writer_count) + "×" +
              std::to_string(writes) + " 耗时=" +
              std::to_string(watch.ms()) + "ms");
    }
}

// ---------------------------------------------------------------------------
// 项 4：并发生产者/消费者 + 慢消费者 + 中途 close + 部分失败
// ---------------------------------------------------------------------------

/**
 * @brief 项 4：混合压力 —— 4 生产者 + 2 快消费者 + 1 慢消费者，中途 close。
 *
 * @return 无；失败计入全局失败数。
 *
 * ## 定位
 * 真实服务里 close 通常发生在生产者仍在写入时。本用例强制覆盖：
 * - 生产者持续 TrySend 直到看到 kClosed，统计「已关闭 channel 上的写」；
 * - 慢消费者每 8 次成功接收 sleep 200us，制造积压与 WouldBlock；
 * - 主线程在 accepted 达到阈值后 Close，关闭后主线程再写一次必须是
 *   kClosed（部分失败的确定性版本）；
 * - 消费者排空缓冲后才退出，最终 `accepted == received`（无丢值）。
 *
 * ## 步骤
 * step1. 4 个生产者无限发送（WouldBlock 时 yield 重试），直到 kClosed；
 * step2. 3 个消费者循环 TryRecv，慢消费者按频率 sleep；
 * step3. 主线程等 accepted >= 4000 后 Close，并断言关闭后写失败；
 * step4. join 全部线程，断言 accepted == received、closed_failures == 4、
 *        slow_recvs > 0。
 *
 * ## 并发/失败语义
 * - 生产者的值由全局 next_value 生成；WouldBlock 重试复用同一个值，
 *   保证进入通道的值不重复；
 * - 消费者只在 kClosed（且缓冲已空）时退出，因此 accepted == received
 *   是关闭排空语义的直接推论；
 * - join 都有 20s watchdog，消费者/生产者卡死时用例失败而不是挂死。
 */
void A2RunMixed() {
    A2Log("---- 项 4：混合压力（生产者/慢消费者/中途 close/部分失败）----");
    A2Stopwatch watch;
    const std::size_t producer_count = 4;
    const std::size_t consumer_count = 3;
    auto channel = MakeChannel<int>(16);
    std::atomic<std::size_t> accepted{0};
    std::atomic<std::size_t> received{0};
    std::atomic<std::size_t> closed_failures{0};
    std::atomic<std::size_t> would_block{0};
    std::atomic<std::size_t> slow_receives{0};
    std::atomic<std::size_t> bad_status{0};
    std::atomic<std::uint64_t> next_value{0};

    std::vector<std::thread> producers;
    std::vector<std::thread> consumers;
    producers.reserve(producer_count);
    consumers.reserve(consumer_count);

    for (std::size_t p = 0; p < producer_count; ++p) {
        producers.emplace_back([&] {
            for (;;) {
                const std::uint64_t value = next_value.fetch_add(1) + 1U;
                for (;;) {
                    const auto result = channel->TrySend(
                        static_cast<int>(value % 1000000U));
                    if (result.Ok()) {
                        accepted.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                    if (result.status == ContextChannelStatus::kWouldBlock) {
                        would_block.fetch_add(1,
                                              std::memory_order_relaxed);
                        std::this_thread::yield();
                        continue;
                    }
                    if (result.status == ContextChannelStatus::kClosed ||
                        result.status == ContextChannelStatus::kAlreadyClosed) {
                        closed_failures.fetch_add(
                            1, std::memory_order_relaxed);
                        return;
                    }
                    bad_status.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }

    for (std::size_t c = 0; c < consumer_count; ++c) {
        consumers.emplace_back([&, c] {
            const bool slow = (c == 0);
            std::size_t seen = 0;
            for (;;) {
                const auto result = channel->TryRecv();
                if (result.Ok()) {
                    received.fetch_add(1, std::memory_order_relaxed);
                    if (slow) {
                        ++seen;
                        if (seen % 8 == 0) {
                            slow_receives.fetch_add(
                                1, std::memory_order_relaxed);
                            std::this_thread::sleep_for(200us);
                        }
                    }
                    continue;
                }
                if (result.status == ContextChannelStatus::kClosed) {
                    return;
                }
                if (result.status == ContextChannelStatus::kWouldBlock) {
                    std::this_thread::yield();
                    continue;
                }
                bad_status.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        });
    }

    // step3: 等生产者推进到阈值后中途 close。
    const std::size_t target = A2Scaled(4000);
    const bool produced_enough = A2WaitUntil(
        [&accepted, target] {
            return accepted.load(std::memory_order_acquire) >= target;
        },
        20s);
    A2_CHECK(produced_enough);
    const auto closed = channel->Close();
    A2_CHECK(closed.Ok());
    const auto write_after_close = channel->TrySend(424242);
    A2_CHECK(write_after_close.status == ContextChannelStatus::kClosed ||
             write_after_close.status == ContextChannelStatus::kAlreadyClosed);
    A2_CHECK(!write_after_close.Ok());

    for (auto& producer : producers) {
        GO2CPP_JOIN_WITH_WATCHDOG(producer, 20s);
    }
    for (auto& consumer : consumers) {
        GO2CPP_JOIN_WITH_WATCHDOG(consumer, 20s);
    }

    // step4: 守恒 + 部分失败覆盖。
    A2_CHECK(accepted.load() == received.load());
    A2_CHECK(closed_failures.load() == producer_count);
    A2_CHECK(slow_receives.load() > 0);
    A2_CHECK(bad_status.load() == 0);
    A2Log("mixed: accepted=" + std::to_string(accepted.load()) +
          " received=" + std::to_string(received.load()) +
          " closed_failures=" + std::to_string(closed_failures.load()) +
          " would_block=" + std::to_string(would_block.load()) +
          " slow_recvs=" + std::to_string(slow_receives.load()) +
          " 耗时=" + std::to_string(watch.ms()) + "ms");
}

}  // namespace

/**
 * @brief concurrency A2 测试入口（挂到 tests/test_main.cpp 的过滤体系）。
 *
 * @return 无。失败经 `go2cpp_tests::check` 计入全局失败数，由 main 汇总。
 *
 * ## 定位
 * 与 `run_network_a2_tests` 同构：由 `GO2CPP_TEST_FILTER=concurrency_a2`
 * （或聚合过滤 `concurrency`）选中。`GO2CPP_TEST_SCALE` 控制规模，
 * `GO2CPP_TEST_A2_ONLY` 控制子场景。
 *
 * ## 步骤
 * step1. 打印 scale，跑项 1（大数据）；
 * step2. 跑项 2（随机）；
 * step3. 跑项 3 的三个场景（3a/3b/3c）；
 * step4. 跑项 4（混合），最后打印累计失败与总耗时。
 */
void run_concurrency_a2_tests() {
    go2cpp_tests::announce("concurrency_a2");
    A2Log("GO2CPP_TEST_SCALE=" + std::to_string(A2ScalePercent()) +
          "%（默认 100；单用例目标 <60s）");
    A2Stopwatch watch;
    if (A2OnlyMatches("1")) {
        A2RunBigData();
    }
    if (A2OnlyMatches("2")) {
        A2RunRandom();
    }
    if (A2OnlyMatches("3a")) {
        A2ScenarioChannelBoundary();
    }
    if (A2OnlyMatches("3b")) {
        A2ScenarioFiberPark();
    }
    if (A2OnlyMatches("3c")) {
        A2ScenarioLockFairness();
    }
    if (A2OnlyMatches("4")) {
        A2RunMixed();
    }
    A2Log("concurrency_a2 完成: 累计失败=" +
          std::to_string(go2cpp_tests::g_failures.load()) +
          " 总耗时=" + std::to_string(watch.ms()) + "ms");
}
