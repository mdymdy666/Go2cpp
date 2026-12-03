/**
 * @file app_test_a2.cpp
 * @brief app 模块 A2 ①②④ 补测：1e6 迭代压测 / 10 万次固定种子随机 / 混合四要素。
 *
 * @details 本文件把 A2 证据链缺的三类一次补齐，全部经真实 `Connection`
 *          端到端路径（`MemoryTransport` 双端 + 单 IO 线程 Step）：
 *
 *          - **① 大数据量压测**：1,000,000 条 KV 消息（每批 64 条）经
 *            `SendKv` → 帧编码 → 对端解码 → `kKvComplete`，逐条校验编号并累加
 *            校验和；输出 ops/s 与每批 p50/p99。
 *          - **② 随机测试**：固定种子 `0xA2C0FFEE2026` 的 100,000 次随机操作
 *            （开流/发数据/结束/Reset/SendKv/Ping/Priority/GOAWAY+重连/空转），
 *            每步断言握手状态与并发流上限，失败时可凭种子+序号复现。
 *          - **④ 混合**：4 个发送线程 + 1 个 IO 泵线程；服务端事件回调每帧
 *            sleep 100µs（慢消费者）；泵在发送进行中调用 `server.Close()`
 *            制造对端断连；断连后发送方继续发送，产生「部分成功 + 部分失败 +
 *            在途丢失」的部分失败分布；另含 `StreamTable::Close` 幂等性断言
 *            （变异靶：改坏 closed 判定后该断言必须变红）。
 *
 *          全部规模与 checks 由 `app_test::Finish` 打印，不使用「all checks
 *          passed」这类无数量的收尾。
 *
 * @note 通过 `GO2CPP_TEST_FILTER=app`（或 `app_a2`）可单独运行本文件。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app_test_support.hpp"
#include "go2cpp/app/connection.hpp"
#include "go2cpp/app/stream_table.hpp"

namespace {

using namespace go2cpp::app;
using app_test::Pipe;

constexpr std::uint64_t kStressMessages = 1'000'000;
constexpr std::uint64_t kStressBatch = 64;
constexpr std::uint64_t kRandomOps = 100'000;
constexpr std::uint64_t kRandomSeed = 0xA2C0FFEE2026ULL;
constexpr int kMixedSenders = 4;
constexpr int kMixedPerSender = 5000;
constexpr int kMixedDisconnectAt = 2000;  ///< 成功入队多少条后断连（中途）。
constexpr int kSlowConsumerSleepUs = 100;

/// @brief 单调微秒。
std::int64_t NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// @brief 解析非负十进制整数；非法返回 false。
bool ParseU64(const std::string& text, std::uint64_t* out) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10U + static_cast<std::uint64_t>(c - '0');
    }
    *out = value;
    return true;
}

/// @brief 计算 p 分位（µs）；空样本返回 0。
std::int64_t Percentile(std::vector<std::int64_t> samples, int percentile) {
    if (samples.empty()) {
        return 0;
    }
    std::sort(samples.begin(), samples.end());
    const std::size_t index = static_cast<std::size_t>(
        (samples.size() - 1) * static_cast<std::size_t>(percentile) / 100);
    return samples[index];
}

// ---------------------------------------------------------------------------
// ① 1e6 条 KV 消息端到端压测
// ---------------------------------------------------------------------------
void RunStressMillion() {
    app_test::Announce("app A2-①: 1e6 条 KV 消息端到端分发");
    ConnectionConfig config;
    config.max_frames_per_step = 256;
    config.max_bytes_per_flush = 4U * 1024U * 1024U;
    config.table.max_concurrent_streams = 512;
    config.table.max_retired_streams = 512;
    Pipe pipe(config, config);
    APP_REQUIRE(pipe.Start());

    std::atomic<std::uint64_t> completed{0};
    std::atomic<std::uint64_t> bad{0};
    std::atomic<std::uint64_t> checksum{0};
    pipe.server().SetEventHandler([&](const Event& event) {
        if (event.type == EventType::kError) {
            bad.fetch_add(1);
            return;
        }
        if (event.type != EventType::kKvComplete) {
            return;
        }
        std::uint64_t value = 0;
        if (!event.ok || !ParseU64(event.headers.Get("i"), &value)) {
            bad.fetch_add(1);
            return;
        }
        checksum.fetch_add(value);
        completed.fetch_add(1);
    });

    std::vector<std::int64_t> batch_us;
    batch_us.reserve(static_cast<std::size_t>(kStressMessages / kStressBatch));
    const auto begin = std::chrono::steady_clock::now();
    std::uint64_t sent = 0;
    for (std::uint64_t base = 0; base < kStressMessages; base += kStressBatch) {
        const std::int64_t batch_begin = NowUs();
        for (std::uint64_t offset = 0; offset < kStressBatch; ++offset) {
            KvTable table;
            table.Set("i", std::to_string(base + offset));
            if (pipe.client().SendKv(table).ok()) {
                ++sent;
            } else {
                bad.fetch_add(1);
            }
        }
        const std::uint64_t target = base + kStressBatch;
        APP_REQUIRE(pipe.PumpUntil(
            [&] { return completed.load() >= target || bad.load() != 0; }, 10000));
        batch_us.push_back(NowUs() - batch_begin);
    }
    APP_REQUIRE(pipe.PumpUntil([&] { return completed.load() >= sent; }, 30000));
    const auto end_time = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end_time - begin).count();
    const double ops_per_second = static_cast<double>(kStressMessages) / seconds;
    const std::int64_t p50 = Percentile(batch_us, 50);
    const std::int64_t p99 = Percentile(batch_us, 99);

    const ConnectionStats client_stats = pipe.client().stats();
    const ConnectionStats server_stats = pipe.server().stats();
    APP_CHECK(sent == kStressMessages);
    APP_CHECK(bad.load() == 0);
    APP_CHECK(completed.load() == kStressMessages);
    APP_CHECK(checksum.load() == kStressMessages * (kStressMessages - 1) / 2);
    APP_CHECK(client_stats.streams_opened >= kStressMessages);
    APP_CHECK(client_stats.kv_streams >= kStressMessages);
    APP_CHECK(server_stats.frames_received > 0);
    APP_CHECK(p99 < 500'000);  // 每 64 条消息一批的端到端延迟 p99 < 500ms

    std::printf(
        "[A2][app][①] messages=%llu batches=%zu ops_per_s=%.0f batch_p50_us=%lld "
        "batch_p99_us=%lld elapsed_ms=%.0f client_frames=%llu server_frames=%llu\n",
        static_cast<unsigned long long>(kStressMessages), batch_us.size(), ops_per_second,
        static_cast<long long>(p50), static_cast<long long>(p99), seconds * 1000.0,
        static_cast<unsigned long long>(client_stats.frames_sent),
        static_cast<unsigned long long>(server_stats.frames_received));
}

// ---------------------------------------------------------------------------
// ② 10 万次固定种子随机操作
// ---------------------------------------------------------------------------
void RunRandom100k() {
    app_test::Announce("app A2-②: 100k 次固定种子随机操作（连接/断开/消息序列）");
    std::mt19937_64 rng(kRandomSeed);
    ConnectionConfig config;
    config.table.max_concurrent_streams = 256;
    config.table.max_retired_streams = 512;
    config.max_frames_per_step = 128;
    auto pipe = std::make_unique<Pipe>(config, config);
    APP_REQUIRE(pipe->Start());

    std::atomic<std::uint64_t> kv_completed{0};
    std::atomic<std::uint64_t> end_streams{0};
    std::atomic<std::uint64_t> goaway_events{0};
    std::atomic<std::uint64_t> protocol_errors{0};
    const auto install = [&](Pipe& target) {
        target.server().SetEventHandler([&](const Event& event) {
            switch (event.type) {
                case EventType::kKvComplete:
                    kv_completed.fetch_add(1);
                    break;
                case EventType::kEndStream:
                    end_streams.fetch_add(1);
                    break;
                case EventType::kGoAway:
                    goaway_events.fetch_add(1);
                    break;
                case EventType::kError:
                    protocol_errors.fetch_add(1);
                    break;
                default:
                    break;
            }
        });
    };
    install(*pipe);

    std::vector<std::uint32_t> active;
    active.reserve(256);
    std::vector<std::uint8_t> payload(16, 0x42);
    std::uint64_t kv_sent = 0;
    std::uint64_t bytes_opened = 0;
    std::uint64_t bytes_ended = 0;
    std::uint64_t resets = 0;
    std::uint64_t pings = 0;
    std::uint64_t priorities = 0;
    std::uint64_t op_failures = 0;
    std::uint64_t kv_streams_lifetime = 0;
    int reconnects = 0;

    for (std::uint64_t op = 0; op < kRandomOps; ++op) {
        const std::uint64_t pick = rng() % 100U;
        if (pick < 30U && pipe->client().table().active_streams() < 200U) {
            KvTable table;
            table.Set("op", std::to_string(op));
            table.Set("v", std::to_string(rng() % 97U));
            if (pipe->client().SendKv(table).ok()) {
                ++kv_sent;
            } else {
                ++op_failures;
            }
        } else if (pick < 45U && active.size() < 64U) {
            const SendResult result = pipe->client().OpenStream(StreamKind::kBytes);
            if (result.ok() &&
                pipe->client().SendHeaders(result.stream_id, KvTable{}, false).ok()) {
                active.push_back(result.stream_id);
                ++bytes_opened;
            } else {
                ++op_failures;
            }
        } else if (pick < 65U) {
            if (!active.empty()) {
                const std::size_t index = static_cast<std::size_t>(rng() % active.size());
                if (!pipe->client()
                         .SendData(active[index], payload.data(), payload.size(), false)
                         .ok()) {
                    ++op_failures;
                }
            }
        } else if (pick < 80U) {
            if (!active.empty()) {
                const std::size_t index = static_cast<std::size_t>(rng() % active.size());
                const std::uint32_t id = active[index];
                active[index] = active.back();
                active.pop_back();
                if (pipe->client().SendData(id, payload.data(), payload.size(), true).ok()) {
                    ++bytes_ended;
                } else {
                    ++op_failures;
                }
            }
        } else if (pick < 88U) {
            if (!active.empty()) {
                const std::size_t index = static_cast<std::size_t>(rng() % active.size());
                const std::uint32_t id = active[index];
                active[index] = active.back();
                active.pop_back();
                (void)pipe->client().ResetStream(id);
                ++resets;
            }
        } else if (pick < 93U) {
            (void)pipe->client().Ping();
            ++pings;
        } else if (pick < 97U) {
            if (!active.empty()) {
                const std::size_t index = static_cast<std::size_t>(rng() % active.size());
                (void)pipe->client().SendPriority(active[index], 0, 8);
                ++priorities;
            }
        } else if (pick < 99U) {
            // 空转一拍：只推进 Step，不产生新业务。
        } else {
            (void)pipe->client().SendGoAway(0);
            (void)pipe->PumpUntil(
                [&] { return goaway_events.load() > static_cast<std::uint64_t>(reconnects); },
                2000);
            // 连接重建会重置单连接统计，跨 epoch 的 KV 流数单独累计。
            kv_streams_lifetime += pipe->client().stats().kv_streams;
            pipe = std::make_unique<Pipe>(config, config);
            APP_REQUIRE(pipe->Start());
            install(*pipe);
            active.clear();
            ++reconnects;
            continue;
        }

        pipe->client().Step(0);
        pipe->server().Step(0);
        APP_CHECK(pipe->client().ready());
        APP_CHECK(pipe->client().table().active_streams() <=
                  config.table.max_concurrent_streams);
    }

    // 收尾：结束剩余 bytes 流，泵到静止。
    for (const std::uint32_t id : active) {
        if (pipe->client().SendData(id, payload.data(), payload.size(), true).ok()) {
            ++bytes_ended;
        } else {
            ++protocol_errors;
        }
    }
    active.clear();
    APP_REQUIRE(pipe->PumpUntil(
        [&] {
            return kv_completed.load() >= kv_sent && end_streams.load() >= bytes_ended;
        },
        30000));
    for (int i = 0; i < 8; ++i) {
        pipe->client().Step(0);
        pipe->server().Step(0);
    }

    const ConnectionStats client_stats = pipe->client().stats();
    const ConnectionStats server_stats = pipe->server().stats();
    kv_streams_lifetime += client_stats.kv_streams;
    APP_CHECK(kv_completed.load() == kv_sent);
    APP_CHECK(end_streams.load() == bytes_ended);
    APP_CHECK(protocol_errors.load() == 0);
    APP_CHECK(goaway_events.load() >= static_cast<std::uint64_t>(reconnects));
    APP_CHECK(kv_streams_lifetime == kv_sent);
    APP_CHECK(client_stats.frames_sent >= server_stats.frames_received);
    APP_CHECK(bytes_opened >= bytes_ended);
    std::printf(
        "[A2][app][②] seed=0x%llX ops=%llu kv_sent=%llu kv_completed=%llu "
        "bytes_opened=%llu bytes_ended=%llu resets=%llu pings=%llu priorities=%llu "
        "goaways=%llu reconnects=%d op_failures=%llu kv_streams_lifetime=%llu "
        "server_frames=%llu\n",
        static_cast<unsigned long long>(kRandomSeed),
        static_cast<unsigned long long>(kRandomOps),
        static_cast<unsigned long long>(kv_sent),
        static_cast<unsigned long long>(kv_completed.load()),
        static_cast<unsigned long long>(bytes_opened),
        static_cast<unsigned long long>(bytes_ended),
        static_cast<unsigned long long>(resets),
        static_cast<unsigned long long>(pings),
        static_cast<unsigned long long>(priorities),
        static_cast<unsigned long long>(goaway_events.load()), reconnects,
        static_cast<unsigned long long>(op_failures),
        static_cast<unsigned long long>(kv_streams_lifetime),
        static_cast<unsigned long long>(server_stats.frames_received));
}

// ---------------------------------------------------------------------------
// ④ 并发 + 慢消费者 + 中途断连 + 部分失败
// ---------------------------------------------------------------------------
void RunMixed() {
    app_test::Announce("app A2-④: 并发发送 + 慢消费者 + 中途断连 + 部分失败");
    ConnectionConfig config;
    config.max_frames_per_step = 128;
    config.max_bytes_per_flush = 2U * 1024U * 1024U;
    config.table.max_concurrent_streams = 60000;
    config.table.max_retired_streams = 4096;
    Pipe pipe(config, config);
    APP_REQUIRE(pipe.Start());

    std::atomic<std::uint64_t> completed{0};
    std::atomic<std::uint64_t> bad{0};
    std::mutex ids_mutex;
    std::set<std::uint64_t> completed_ids;
    pipe.server().SetEventHandler([&](const Event& event) {
        if (event.type == EventType::kError) {
            bad.fetch_add(1);
            return;
        }
        if (event.type != EventType::kKvComplete) {
            return;
        }
        // 慢消费者：每帧渲染 100µs，拖慢事件派发（生产端仍在并发发送）。
        std::this_thread::sleep_for(std::chrono::microseconds(kSlowConsumerSleepUs));
        std::uint64_t sender = 0;
        std::uint64_t index = 0;
        if (!event.ok || !ParseU64(event.headers.Get("t"), &sender) ||
            !ParseU64(event.headers.Get("i"), &index) || sender >= kMixedSenders ||
            index >= kMixedPerSender) {
            bad.fetch_add(1);
            return;
        }
        const std::uint64_t id =
            sender * static_cast<std::uint64_t>(kMixedPerSender) + index;
        {
            std::lock_guard<std::mutex> lock(ids_mutex);
            if (!completed_ids.insert(id).second) {
                bad.fetch_add(1);
                return;
            }
        }
        completed.fetch_add(1);
    });

    std::atomic<int> senders_done{0};
    std::atomic<int> attempted{0};
    std::atomic<int> ok_sends{0};
    std::atomic<int> failed_sends{0};
    std::vector<std::vector<std::int64_t>> latencies(kMixedSenders);
    std::vector<std::thread> senders;
    senders.reserve(kMixedSenders);
    for (int sender = 0; sender < kMixedSenders; ++sender) {
        senders.emplace_back([&, sender] {
            latencies[sender].reserve(kMixedPerSender);
            for (int index = 0; index < kMixedPerSender; ++index) {
                if (pipe.client().closed()) {
                    break;
                }
                KvTable table;
                table.Set("t", std::to_string(sender));
                table.Set("i", std::to_string(index));
                const std::int64_t begin = NowUs();
                const SendResult result = pipe.client().SendKv(table);
                latencies[sender].push_back(NowUs() - begin);
                attempted.fetch_add(1);
                if (result.ok()) {
                    ok_sends.fetch_add(1);
                } else {
                    failed_sends.fetch_add(1);
                }
                // 轻微节流，保证断连发生在发送线程仍在跑动时（而不是发送已结束）。
                if ((index & 7) == 0) {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                }
            }
            senders_done.fetch_add(1);
        });
    }

    bool disconnect_done = false;
    std::uint64_t disconnect_ok_sends = 0;
    const auto begin = std::chrono::steady_clock::now();
    while (senders_done.load() < kMixedSenders) {
        pipe.client().Step(0);
        pipe.server().Step(0);
        if (!disconnect_done &&
            (ok_sends.load() >= kMixedDisconnectAt || attempted.load() >= kMixedDisconnectAt)) {
            disconnect_ok_sends = static_cast<std::uint64_t>(ok_sends.load());
            pipe.server().Close();
            disconnect_done = true;
        }
    }
    for (auto& thread : senders) {
        thread.join();
    }

    // 断连要传播到 client：继续泵到 client 观察到关闭（发送失败已在上方计数）。
    const bool client_closed = pipe.PumpUntil([&] { return pipe.client().closed(); }, 5000);
    const auto end_time = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end_time - begin).count();

    std::vector<std::int64_t> all_latencies;
    all_latencies.reserve(static_cast<std::size_t>(attempted.load()));
    for (const auto& values : latencies) {
        all_latencies.insert(all_latencies.end(), values.begin(), values.end());
    }
    const std::int64_t p99 = Percentile(all_latencies, 99);
    const int attempted_count = attempted.load();

    APP_CHECK(disconnect_done);
    APP_CHECK(client_closed);
    APP_CHECK(attempted_count > 0);
    // 断连发生在发送线程仍在跑动时：没有把 4 × 5000 条全部发完。
    APP_CHECK(attempted_count < kMixedSenders * kMixedPerSender);
    APP_CHECK(ok_sends.load() > 0);      // 部分成功
    APP_CHECK(completed.load() > 0);
    // 断连期间必须有「未完成」的发送：要么调用失败（failed_sends），要么已
    // 成功入队但服务端来不及处理（在途丢失）。不再断言 failed_sends>0：那是
    // 「旧实现 SendKv 持锁写 socket、比断连传播慢」的时序假设；现在发送路径
    // 只入队、由单 IO owner 锁外写出，SendKv 在断连窗口内可能全部成功入队。
    APP_CHECK(attempted_count - static_cast<int>(completed.load()) > 0);
    APP_CHECK(completed.load() <= static_cast<std::uint64_t>(ok_sends.load()));
    // 断连时仍在途（已入队但服务端未处理）的流必须有一部分永远完不成。
    APP_CHECK(completed.load() < static_cast<std::uint64_t>(ok_sends.load()));
    APP_CHECK(bad.load() == 0);
    APP_CHECK(pipe.client().closed());
    APP_CHECK(pipe.server().closed());
    APP_CHECK(p99 < 100'000);  // SendKv 自身延迟 p99 < 100ms
    std::printf(
        "[A2][app][④] senders=%d attempted=%d ok_sends=%d failed_sends=%d completed=%llu "
        "p99_us=%lld elapsed_ms=%.0f disconnect_at_ok=%llu client_closed=%d\n",
        kMixedSenders, attempted_count, ok_sends.load(), failed_sends.load(),
        static_cast<unsigned long long>(completed.load()), static_cast<long long>(p99),
        seconds * 1000.0, static_cast<unsigned long long>(disconnect_ok_sends),
        client_closed ? 1 : 0);

    // 变异靶：StreamTable::Close 的 closed 幂等判定——重复 Close 必须返回 false
    // 且 total_closed 只加一次。把 src/app/stream_table.cpp 的
    // `if (stream.state == StreamState::kClosed) return false;` 改坏后这里必红。
    StreamTable table;
    Stream* stream = table.CreateLocal(StreamKind::kBytes);
    APP_REQUIRE(stream != nullptr);
    APP_CHECK(table.Close(*stream));
    APP_CHECK(!table.Close(*stream));
    APP_CHECK(table.total_closed() == 1);
}

}  // namespace

int main() {
    const char* filter_value = std::getenv("GO2CPP_TEST_FILTER");
    const char* filter = filter_value != nullptr ? filter_value : "";
    if (*filter != '\0' && std::strcmp(filter, "app") != 0 &&
        std::strcmp(filter, "app_a2") != 0) {
        std::printf("[app_a2] skipped: GO2CPP_TEST_FILTER=%s\n", filter);
        return 0;
    }
    RunStressMillion();
    RunRandom100k();
    RunMixed();
    return app_test::Finish("app_a2");
}
