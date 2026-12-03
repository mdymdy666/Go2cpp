/**
 * @file h21_stress.cpp
 * @brief H21 抽压：50 个发送线程 + 单 IO owner；验证无死锁、无帧丢失/错序。
 *
 * 场景：
 *  - 50 个线程各自 SendKv 40 条（共 2000 条 KV），校验 (t,i) 无重复/无丢失；
 *  - 50 个线程各自开一条 bytes 流，发 100 个 64B DATA 分块（块号在首字节），
 *    服务端拼接后逐块校验块号单调（同流帧序）；
 *  - 每线程再发一次 Ping（任意线程可调）。
 * 单线程泵同时驱动两端 Step；30s 未完成视为死锁。
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/app/connection.hpp"
#include "go2cpp/app/transport.hpp"

using namespace go2cpp::app;

namespace {

constexpr int kSenders = 50;
constexpr int kKvPerSender = 40;
constexpr int kChunks = 100;
constexpr std::size_t kChunkBytes = 64;

std::uint64_t NowMs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

}  // namespace

int main() {
    ConnectionConfig config;
    config.table.max_concurrent_streams = 20000;
    config.table.max_retired_streams = 20000;
    config.max_frames_per_step = 256;
    config.max_bytes_per_flush = 4u * 1024u * 1024u;

    auto pair = MemoryTransport::CreatePair(64u * 1024u * 1024u);
    Connection client(std::move(pair.first), Role::kClient, config);
    Connection server(std::move(pair.second), Role::kServer, config);

    std::mutex mu;
    std::map<std::uint32_t, std::vector<std::uint8_t>> stream_bytes;
    std::set<std::pair<int, int>> kv_seen;
    int kv_dups = 0;
    int kv_bad = 0;
    std::atomic<int> kv_completed{0};
    std::atomic<int> end_streams{0};
    std::atomic<int> protocol_errors{0};

    server.SetEventHandler([&](const Event& event) {
        if (event.type == EventType::kError) {
            protocol_errors.fetch_add(1);
            return;
        }
        if (event.type == EventType::kKvComplete) {
            if (!event.ok) {
                ++kv_bad;
                return;
            }
            const int t = std::stoi(event.headers.Get("t"));
            const int i = std::stoi(event.headers.Get("i"));
            std::lock_guard<std::mutex> lock(mu);
            if (!kv_seen.insert({t, i}).second) {
                ++kv_dups;
            }
            kv_completed.fetch_add(1);
            return;
        }
        if (event.type == EventType::kData) {
            std::lock_guard<std::mutex> lock(mu);
            auto& buf = stream_bytes[event.stream_id];
            buf.insert(buf.end(), event.data.begin(), event.data.end());
            return;
        }
        if (event.type == EventType::kEndStream) {
            end_streams.fetch_add(1);
        }
    });

    std::string error;
    if (!client.Start(&error) || !server.Start(&error)) {
        std::printf("[stress] start failed: %s\n", error.c_str());
        return 1;
    }

    std::atomic<int> ok{0};
    std::atomic<int> failed{0};
    std::vector<std::thread> senders;
    senders.reserve(kSenders);
    for (int t = 0; t < kSenders; ++t) {
        senders.emplace_back([&, t] {
            for (int i = 0; i < kKvPerSender; ++i) {
                KvTable table;
                table.Set("t", std::to_string(t));
                table.Set("i", std::to_string(i));
                if (client.SendKv(table).ok()) {
                    ok.fetch_add(1);
                } else {
                    failed.fetch_add(1);
                }
            }
            const SendResult opened = client.OpenStream(StreamKind::kBytes);
            if (!opened.ok() ||
                !client.SendHeaders(opened.stream_id, KvTable{}, false).ok()) {
                failed.fetch_add(1);
                return;
            }
            std::vector<std::uint8_t> chunk(kChunkBytes);
            for (int c = 0; c < kChunks; ++c) {
                std::fill(chunk.begin(), chunk.end(), static_cast<std::uint8_t>(t));
                chunk[0] = static_cast<std::uint8_t>(c & 0xFF);
                chunk[1] = static_cast<std::uint8_t>((c >> 8) & 0xFF);
                const bool end = (c + 1 == kChunks);
                if (!client.SendData(opened.stream_id, chunk.data(), chunk.size(), end)
                         .ok()) {
                    failed.fetch_add(1);
                    return;
                }
            }
            (void)client.Ping();
        });
    }

    constexpr int kExpectedKv = kSenders * kKvPerSender;
    const std::uint64_t deadline = NowMs() + 30000;
    int idle = 0;
    while (kv_completed.load() < kExpectedKv || end_streams.load() < kSenders) {
        const int a = client.Step(0);
        const int b = server.Step(0);
        if (a > 0 || b > 0) {
            idle = 0;
        } else {
            ++idle;
        }
        if (NowMs() > deadline) {
            std::printf("[stress] TIMEOUT kv=%d/%d end=%d/%d (deadlock?)\n",
                        kv_completed.load(), kExpectedKv, end_streams.load(), kSenders);
            std::fflush(stdout);
            std::_Exit(2);
        }
        if (idle > 200) {
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
    }
    for (auto& thread : senders) {
        thread.join();
    }

    // 收尾：把剩余帧处理完（ACK/PING 等）。
    for (int round = 0; round < 20000; ++round) {
        const int a = client.Step(0);
        const int b = server.Step(0);
        if (a == 0 && b == 0) {
            break;
        }
    }

    int seq_bad = 0;
    int stream_count = 0;
    {
        std::lock_guard<std::mutex> lock(mu);
        stream_count = static_cast<int>(stream_bytes.size());
        if (stream_count != kSenders) {
            ++seq_bad;
        }
        for (const auto& item : stream_bytes) {
            const std::vector<std::uint8_t>& buf = item.second;
            if (buf.size() != kChunks * kChunkBytes) {
                ++seq_bad;
                continue;
            }
            for (int c = 0; c < kChunks; ++c) {
                const std::uint8_t expect = static_cast<std::uint8_t>(c & 0xFF);
                if (buf[static_cast<std::size_t>(c) * kChunkBytes] != expect ||
                    buf[static_cast<std::size_t>(c) * kChunkBytes + 1] !=
                        static_cast<std::uint8_t>((c >> 8) & 0xFF)) {
                    ++seq_bad;
                    break;
                }
            }
        }
    }

    const bool pass = failed.load() == 0 && protocol_errors.load() == 0 &&
                      kv_dups == 0 && kv_bad == 0 && seq_bad == 0 &&
                      kv_completed.load() == kExpectedKv && end_streams.load() == kSenders;
    std::printf(
        "[stress] senders=%d kv_ok=%d kv_failed=%d kv_completed=%d/%d end_streams=%d/%d "
        "streams=%d seq_bad=%d dup=%d bad=%d protocol_errors=%d "
        "client_closed=%d server_closed=%d\n",
        kSenders, ok.load(), failed.load(), kv_completed.load(), kExpectedKv,
        end_streams.load(), kSenders, stream_count, seq_bad, kv_dups, kv_bad,
        protocol_errors.load(), client.closed() ? 1 : 0, server.closed() ? 1 : 0);
    std::printf("[stress] %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 3;
}
