/**
 * @file h21_guard.cpp
 * @brief H21 变异靶：50 发送线程 + IO 线程归属监控 transport。
 *
 * 正常实现：所有 `ITransport::WriteAll` 只由 IO owner（pump 线程）在
 * `DrainTxQueue()` 锁外调用 → violations=0，PASS。
 * 变异实现（发送路径改回锁内直接 WriteAll）：SendHeaders/SendData 在 50 个
 * 发送线程里直接写 transport → violations>0（且每帧 500µs park 延迟被串行化）
 * → FAIL。确定性变红，不依赖时序。
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/app/connection.hpp"
#include "go2cpp/app/transport.hpp"

using namespace go2cpp::app;

namespace {

constexpr int kSenders = 50;
constexpr int kChunksPerStream = 100;
constexpr std::size_t kChunkBytes = 64;
constexpr auto kParkDelay = std::chrono::microseconds(500);

std::uint64_t NowMs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/// 包一层 transport：记录非 IO 线程的 Read/WriteAll（模拟 socket park 延迟）。
class IoGuardTransport final : public ITransport {
   public:
    explicit IoGuardTransport(std::unique_ptr<ITransport> inner)
        : m_inner(std::move(inner)) {}

    void SetIoThread(std::thread::id id) { m_io_thread.store(id); }

    bool WriteAll(const std::uint8_t* data, std::size_t size) override {
        Check("WriteAll");
        std::this_thread::sleep_for(kParkDelay);
        return m_inner->WriteAll(data, size);
    }

    int Read(std::uint8_t* data, std::size_t capacity,
             std::uint32_t timeout_ms) override {
        Check("Read");
        return m_inner->Read(data, capacity, timeout_ms);
    }

    void Close() override { m_inner->Close(); }
    bool closed() const override { return m_inner->closed(); }
    std::string Describe() const override { return m_inner->Describe(); }

    int violations() const { return m_violations.load(); }

   private:
    void Check(const char* op) {
        if (std::this_thread::get_id() == m_io_thread.load()) {
            return;
        }
        const int count = m_violations.fetch_add(1) + 1;
        if (count <= 3) {
            std::printf("[guard] VIOLATION: %s from non-IO thread (#%d)\n", op,
                        count);
            std::fflush(stdout);
        }
    }

    std::unique_ptr<ITransport> m_inner;
    std::atomic<std::thread::id> m_io_thread{};
    std::atomic<int> m_violations{0};
};

}  // namespace

int main() {
    ConnectionConfig config;
    config.table.max_concurrent_streams = 20000;
    config.table.max_retired_streams = 20000;
    config.table.initial_stream_window = 1024 * 1024;
    config.table.connection_window = 64u * 1024u * 1024u;
    config.max_frames_per_step = 256;
    config.max_bytes_per_flush = 8u * 1024u * 1024u;

    auto pair = MemoryTransport::CreatePair();
    auto guard = std::make_unique<IoGuardTransport>(std::move(pair.first));
    IoGuardTransport* guard_ptr = guard.get();
    Connection client(std::move(guard), Role::kClient, config);
    Connection server(std::move(pair.second), Role::kServer, config);

    std::atomic<int> data_events{0};
    std::atomic<int> end_streams{0};
    std::atomic<int> errors{0};
    server.SetEventHandler([&](const Event& event) {
        if (event.type == EventType::kData) {
            data_events.fetch_add(1);
        } else if (event.type == EventType::kEndStream) {
            end_streams.fetch_add(1);
        } else if (event.type == EventType::kError) {
            errors.fetch_add(1);
        }
    });

    std::string error;
    guard_ptr->SetIoThread(std::this_thread::get_id());
    if (!client.Start(&error) || !server.Start(&error)) {
        std::printf("[guard] start failed: %s\n", error.c_str());
        return 1;
    }

    std::atomic<int> send_failures{0};
    std::vector<std::thread> senders;
    senders.reserve(kSenders);
    for (int t = 0; t < kSenders; ++t) {
        senders.emplace_back([&] {
            const SendResult opened = client.OpenStream(StreamKind::kBytes);
            if (!opened.ok() ||
                !client.SendHeaders(opened.stream_id, KvTable{}, false).ok()) {
                send_failures.fetch_add(1);
                return;
            }
            std::vector<std::uint8_t> chunk(kChunkBytes, 0x5a);
            for (int c = 0; c < kChunksPerStream; ++c) {
                const bool end = (c + 1 == kChunksPerStream);
                if (!client.SendData(opened.stream_id, chunk.data(), chunk.size(), end)
                         .ok()) {
                    send_failures.fetch_add(1);
                    return;
                }
            }
            (void)client.Ping();
        });
    }

    const std::uint64_t deadline = NowMs() + 20000;
    while (data_events.load() < kSenders * kChunksPerStream ||
           end_streams.load() < kSenders) {
        const int a = client.Step(0);
        const int b = server.Step(0);
        if (NowMs() > deadline) {
            std::printf("[guard] TIMEOUT data=%d/%d end=%d/%d violations=%d\n",
                        data_events.load(), kSenders * kChunksPerStream,
                        end_streams.load(), kSenders, guard_ptr->violations());
            std::fflush(stdout);
            std::_Exit(2);
        }
        if (a == 0 && b == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    }
    for (auto& thread : senders) {
        thread.join();
    }

    const bool pass = guard_ptr->violations() == 0 && errors.load() == 0 &&
                      send_failures.load() == 0 &&
                      data_events.load() == kSenders * kChunksPerStream &&
                      end_streams.load() == kSenders;
    std::printf(
        "[guard] senders=%d data=%d/%d end=%d/%d violations=%d errors=%d "
        "send_failures=%d\n",
        kSenders, data_events.load(), kSenders * kChunksPerStream, end_streams.load(),
        kSenders, guard_ptr->violations(), errors.load(), send_failures.load());
    std::printf("[guard] %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 3;
}
