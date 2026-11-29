/**
 * @file test_logging_async.cpp
 * @brief `AsyncSink` 异步批量写测试：正确性 + 延迟 + 溢出 + 屏障 + 生命周期。
 *
 * ## 覆盖
 * 1. 基本顺序：1000 条 Flush 后逐字节一致；
 * 2. 批量合并：10000 条写入，`batches()` 远小于记录数且不丢行；
 * 3. 慢 Sink：2 ms/次的下游下，生产 200 条 < 50 ms（同步路径需 ≥400 ms）；
 * 4. 溢出丢弃：配额满 + `kDropNewest`，`dropped()>0` 且 写出+丢弃==尝试数；
 * 5. 溢出阻塞：`kBlock` 下不丢，生产被反压但最终全写出；
 * 6. Flush 屏障：小批量未达阈值也立即写出，且底层 Flush 被调用；
 * 7. 析构 drain：作用域结束不 Flush 也不丢尾部；
 * 8. 多线程：4 线程 × 5000 条，一条不丢、一行不撕；
 * 9. Reopen 转发：返回底层结果且计数一次。
 */
#include "go2cpp/logging/log.hpp"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace go2cpp::log;
using Clock = std::chrono::steady_clock;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        std::fprintf(stderr, "[log-async] FAILED: %s\n", what);
        ++g_failures;
    }
}

/// 记录收到的全部字节、调用次数与 Flush/Reopen 次数；可配置每次写延迟。
class RecordingSink final : public LogSink {
public:
    void SetDelay(std::chrono::milliseconds delay) { m_delay = delay; }

    void Write(const LogRecord&, std::string_view formatted) override {
        if (m_delay.count() > 0) std::this_thread::sleep_for(m_delay);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_writes;
        m_data.append(formatted.data(), formatted.size());
    }
    void Flush() override {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_flushes;
    }
    bool Reopen() override {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_reopens;
        return true;
    }

    std::uint64_t Writes() const { std::lock_guard<std::mutex> l(m_mutex); return m_writes; }
    std::uint64_t Flushes() const { std::lock_guard<std::mutex> l(m_mutex); return m_flushes; }
    std::uint64_t Reopens() const { std::lock_guard<std::mutex> l(m_mutex); return m_reopens; }
    std::size_t Bytes() const { std::lock_guard<std::mutex> l(m_mutex); return m_data.size(); }
    std::string Data() const { std::lock_guard<std::mutex> l(m_mutex); return m_data; }

    std::size_t Lines() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::size_t lines = 0;
        for (char c : m_data) lines += (c == '\n') ? 1u : 0u;
        return lines;
    }

private:
    mutable std::mutex m_mutex;
    std::string m_data;
    std::uint64_t m_writes{0};
    std::uint64_t m_flushes{0};
    std::uint64_t m_reopens{0};
    std::chrono::milliseconds m_delay{0};
};

LogRecord MakeRecord(const std::string& message) {
    LogRecord record;
    record.level = Level::Info;
    record.logger = "async-test";
    record.message = message;
    return record;
}

/// 场景 1：基本顺序与内容。
void ScenarioBasic() {
    auto inner = std::make_shared<RecordingSink>();
    AsyncSink::Config config;
    AsyncSink sink(inner, config);
    std::string expected;
    for (int i = 0; i < 1000; ++i) {
        const std::string line = "line-" + std::to_string(i) + "\n";
        expected += line;
        sink.Write(MakeRecord(line), line);
    }
    sink.Flush();
    Check(inner->Lines() == 1000, "basic: 1000 lines delivered");
    Check(inner->Data() == expected, "basic: byte-exact order");
    Check(sink.pending_bytes() == 0, "basic: pending drained");
    Check(sink.dropped() == 0, "basic: no drops");
}

/// 场景 2：批量度（一次 Write 覆盖多行）。
void ScenarioBatch() {
    auto inner = std::make_shared<RecordingSink>();
    AsyncSink::Config config;
    config.batch_bytes = 4096;
    config.flush_interval = std::chrono::milliseconds(5);
    AsyncSink sink(inner, config);
    const std::string line(100, 'x');
    for (int i = 0; i < 10000; ++i) {
        sink.Write(MakeRecord(line), line + "\n");
    }
    sink.Flush();
    Check(inner->Lines() == 10000, "batch: all lines");
    Check(inner->Writes() < 500, "batch: writes coalesced (<500)");
    Check(sink.batches() == inner->Writes(), "batch: batches() matches sink calls");
}

/// 场景 3：慢下游不阻塞生产。
void ScenarioSlowSink() {
    auto inner = std::make_shared<RecordingSink>();
    inner->SetDelay(std::chrono::milliseconds(2));
    AsyncSink::Config config;
    config.batch_bytes = 64 * 1024;
    config.capacity_bytes = 1u << 20;
    AsyncSink sink(inner, config);
    const auto start = Clock::now();
    for (int i = 0; i < 200; ++i) {
        sink.Write(MakeRecord("slow"), "slow line\n");
    }
    const auto produce = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    sink.Flush();
    Check(produce.count() < 50, "slow: producer not blocked (<50ms)");
    Check(inner->Lines() == 200, "slow: all lines after flush");
}

/// 场景 4：配额满 + 丢弃策略。
void ScenarioDropNewest() {
    auto inner = std::make_shared<RecordingSink>();
    inner->SetDelay(std::chrono::milliseconds(200));
    AsyncSink::Config config;
    config.capacity_bytes = 256;
    config.batch_bytes = 256;
    config.flush_interval = std::chrono::milliseconds(10000);
    config.overflow = AsyncSink::OverflowPolicy::kDropNewest;
    AsyncSink sink(inner, config);
    const std::string line(99, 'd');
    for (int i = 0; i < 100; ++i) {
        sink.Write(MakeRecord(line), line + "\n");
    }
    sink.Flush();
    const std::uint64_t delivered = inner->Lines();
    Check(sink.dropped() > 0, "drop: dropped() > 0");
    Check(delivered + sink.dropped() == 100, "drop: delivered+dropped == attempted");
}

/// 场景 5：配额满 + 阻塞策略（不丢）。
void ScenarioBlock() {
    auto inner = std::make_shared<RecordingSink>();
    inner->SetDelay(std::chrono::milliseconds(10));
    AsyncSink::Config config;
    config.capacity_bytes = 4096;
    config.batch_bytes = 4096;
    config.flush_interval = std::chrono::milliseconds(5);
    config.overflow = AsyncSink::OverflowPolicy::kBlock;
    AsyncSink sink(inner, config);
    const std::string line(100, 'b');
    for (int i = 0; i < 300; ++i) {
        sink.Write(MakeRecord(line), line + "\n");
    }
    sink.Flush();
    Check(inner->Lines() == 300, "block: no loss");
    Check(sink.dropped() == 0, "block: no drops");
}

/// 场景 6：Flush 屏障（未达批量阈值也立即写出）。
void ScenarioFlushBarrier() {
    auto inner = std::make_shared<RecordingSink>();
    AsyncSink::Config config;
    config.batch_bytes = 1u << 20;
    config.flush_interval = std::chrono::milliseconds(10000);
    AsyncSink sink(inner, config);
    for (int i = 0; i < 10; ++i) sink.Write(MakeRecord("barrier"), "barrier\n");
    Check(inner->Lines() == 0, "barrier: not written before Flush");
    sink.Flush();
    Check(inner->Lines() == 10, "barrier: all written after Flush");
    Check(inner->Flushes() >= 1, "barrier: inner Flush called");
    Check(sink.pending_bytes() == 0, "barrier: pending == 0");
}

/// 场景 7：析构 drain。
void ScenarioDestructorDrain() {
    auto inner = std::make_shared<RecordingSink>();
    {
        AsyncSink::Config config;
        config.batch_bytes = 1u << 20;
        config.flush_interval = std::chrono::milliseconds(10000);
        AsyncSink sink(inner, config);
        for (int i = 0; i < 500; ++i) sink.Write(MakeRecord("tail"), "tail\n");
    }
    Check(inner->Lines() == 500, "drain: destructor flushes tail");
    Check(inner->Flushes() >= 1, "drain: final inner Flush");
}

/// 场景 8：多线程不丢不撕。
void ScenarioConcurrent() {
    auto inner = std::make_shared<RecordingSink>();
    AsyncSink::Config config;
    config.batch_bytes = 8192;
    config.capacity_bytes = 4u << 20;
    AsyncSink sink(inner, config);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&sink, t] {
            for (int i = 0; i < 5000; ++i) {
                const std::string line = "t" + std::to_string(t) + "-" + std::to_string(i) + "\n";
                sink.Write(MakeRecord(line), line);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    sink.Flush();
    Check(inner->Lines() == 20000, "concurrent: 20000 lines");
    const std::string data = inner->Data();
    Check(data.find("t0-0\n") != std::string::npos, "concurrent: first line intact");
    Check(data.find("t3-4999\n") != std::string::npos, "concurrent: last line intact");
}

/// 场景 9：Reopen 转发。
void ScenarioReopen() {
    auto inner = std::make_shared<RecordingSink>();
    AsyncSink::Config config;
    AsyncSink sink(inner, config);
    sink.Write(MakeRecord("reopen"), "reopen\n");
    Check(sink.Reopen(), "reopen: returns inner true");
    Check(inner->Reopens() == 1, "reopen: forwarded once");
    Check(inner->Lines() == 1, "reopen: flushed before forwarding");
}

}  // namespace

int main() {
    std::printf("=== AsyncSink 测试 ===\n");
    std::printf("[log-async][场景1] 基本顺序\n");
    ScenarioBasic();
    std::printf("[log-async][场景2] 批量合并\n");
    ScenarioBatch();
    std::printf("[log-async][场景3] 慢 Sink\n");
    ScenarioSlowSink();
    std::printf("[log-async][场景4] 溢出丢弃\n");
    ScenarioDropNewest();
    std::printf("[log-async][场景5] 溢出阻塞\n");
    ScenarioBlock();
    std::printf("[log-async][场景6] Flush 屏障\n");
    ScenarioFlushBarrier();
    std::printf("[log-async][场景7] 析构 drain\n");
    ScenarioDestructorDrain();
    std::printf("[log-async][场景8] 多线程 4x5000\n");
    ScenarioConcurrent();
    std::printf("[log-async][场景9] Reopen 转发\n");
    ScenarioReopen();

    std::printf("\n[log-async] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
