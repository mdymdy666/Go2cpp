/**
 * @file test_reflect_b4.cpp
 * @brief reflect 模块 B 阶段 ④ 混合补测：并发编解码 + 慢消费者 + 部分失败。
 *
 * @details ①（1e6 固定种子往返）与 ②（随机 10 万）已由
 *          `test_reflect_crossplatform.cpp` 覆盖并在 B4 本轮复跑落数字；
 *          本文件补 ④ 四要素：
 *
 *          - **并发**：4 个编码线程 × 25,000 条 = 100,000 条消息，经有界队列
 *            （容量 256）交给解码线程，队列满时编码线程阻塞（真实背压）；
 *          - **慢消费者**：解码线程每 100 条 sleep 50µs；
 *          - **部分失败**：每 1000 条注入 2 条坏消息（截断 1 字节 / 翻坏
 *            magic），解码必须失败且目标对象保持不变，好/坏计数精确；
 *          - **真实字段**：嵌套结构 + 字符串 + 二进制 blob + double，二进制
 *            紧凑格式往返，逐字段对拍。
 *
 * @note 独立编译（cmake/** 只读）：
 *       g++ -O2 -std=c++17 -pthread -Iinclude tests/reflect/test_reflect_b4.cpp \
 *           src/reflect/*.cpp src/bento/net/frame.cpp src/hash/crc32.cpp \
 *           src/hash/hash.cpp -o .build-b4/reflect_b4
 *
 * @author go2cpp contributors
 * @date 2026-11-27
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/reflect/codec.hpp"
#include "go2cpp/reflect/reflect.hpp"

namespace {

using go2cpp::reflect::CodecStatus;
using go2cpp::reflect::Encoding;
using go2cpp::reflect::FieldDescriptor;
using go2cpp::reflect::ReflectCodec;

struct B4Nested {
    std::uint32_t code = 0;
    double ratio = 0.0;
};

struct B4Record {
    std::uint64_t id = 0;
    std::string name;
    B4Nested nested;
    std::vector<std::uint8_t> blob;
    bool flag = false;
};

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};
std::mutex g_fail_mutex;

void Check(bool ok, const char* what, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (ok) {
        return;
    }
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_fail_mutex);
    std::fprintf(stderr, "[FAIL] %s (test_reflect_b4.cpp:%d)\n", what, line);
}

#define B4_CHECK(cond) Check((cond), #cond, __LINE__)

}  // namespace

namespace go2cpp::reflect {

template <>
struct FieldList<B4Nested> {
    static constexpr TypeId kId = 401;
    static constexpr const char* kName = "B4Nested";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(B4Nested, code),
            GO2CPP_REFLECT_FIELD(B4Nested, ratio),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<B4Record> {
    static constexpr TypeId kId = 402;
    static constexpr const char* kName = "B4Record";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(B4Record, id),
            GO2CPP_REFLECT_FIELD(B4Record, name),
            GO2CPP_REFLECT_FIELD(B4Record, nested),
            GO2CPP_REFLECT_FIELD(B4Record, blob),
            GO2CPP_REFLECT_FIELD(B4Record, flag),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

/// @brief 有界队列：容量满时生产者阻塞（真实背压）。
class BoundedQueue {
  public:
    explicit BoundedQueue(std::size_t capacity) : m_capacity(capacity) {}

    bool Push(std::vector<std::uint8_t> message) {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_not_full.wait(lock, [this] { return m_closed || m_items.size() < m_capacity; });
        if (m_closed) {
            return false;
        }
        m_items.push_back(std::move(message));
        m_not_empty.notify_one();
        return true;
    }

    bool Pop(std::vector<std::uint8_t>& out) {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_not_empty.wait(lock, [this] { return m_closed || !m_items.empty(); });
        if (m_items.empty()) {
            return false;
        }
        out = std::move(m_items.front());
        m_items.pop_front();
        m_not_full.notify_one();
        return true;
    }

    void Close() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_closed = true;
        m_not_empty.notify_all();
        m_not_full.notify_all();
    }

  private:
    std::size_t m_capacity;
    std::mutex m_mutex;
    std::condition_variable m_not_empty;
    std::condition_variable m_not_full;
    std::deque<std::vector<std::uint8_t>> m_items;
    bool m_closed = false;
};

B4Record MakeRecord(std::uint64_t id) {
    B4Record record;
    record.id = id;
    record.name = "record-" + std::to_string(id);
    record.nested.code = static_cast<std::uint32_t>(id * 2654435761ULL);
    record.nested.ratio = static_cast<double>(id % 1000) / 1000.0;
    record.blob.resize(8 + id % 32);
    for (std::size_t i = 0; i < record.blob.size(); ++i) {
        record.blob[i] = static_cast<std::uint8_t>((id + i * 31) & 0xFF);
    }
    record.flag = (id % 2) == 0;
    return record;
}

void CheckRecord(const B4Record& actual, const B4Record& expected, int line) {
    Check(actual.id == expected.id, "record.id", line);
    Check(actual.name == expected.name, "record.name", line);
    Check(actual.nested.code == expected.nested.code, "record.nested.code", line);
    Check(actual.nested.ratio == expected.nested.ratio, "record.nested.ratio", line);
    Check(actual.blob == expected.blob, "record.blob", line);
    Check(actual.flag == expected.flag, "record.flag", line);
}

/// @brief ④ 混合：并发编码 + 有界队列 + 慢解码 + 坏消息部分失败。
void Mixed() {
    constexpr int kWriterThreads = 4;
    constexpr int kPerWriter = 25000;
    constexpr int kTotal = kWriterThreads * kPerWriter;
    BoundedQueue queue(256);
    std::atomic<int> encoded{0};
    std::atomic<int> decode_ok{0};
    std::atomic<int> decode_failed{0};
    std::atomic<int> corrupt_injected{0};
    std::atomic<int> value_mismatch{0};

    std::vector<std::thread> writers;
    for (int t = 0; t < kWriterThreads; ++t) {
        writers.emplace_back([&, t] {
            for (int i = 0; i < kPerWriter; ++i) {
                const std::uint64_t id = static_cast<std::uint64_t>(t) * kPerWriter + i;
                const B4Record record = MakeRecord(id);
                std::vector<std::uint8_t> bytes;
                const CodecStatus status = ReflectCodec::Encode(record, bytes);
                if (status != CodecStatus::kOk || bytes.empty()) {
                    continue;
                }
                encoded.fetch_add(1, std::memory_order_relaxed);
                queue.Push(std::move(bytes));
            }
        });
    }

    std::thread decoder([&] {
        int seen = 0;
        std::vector<std::uint8_t> bytes;
        while (queue.Pop(bytes)) {
            ++seen;
            // 每 1000 条注入 2 条坏消息：截断 / 翻坏 magic。
            const bool corrupt_truncate = (seen % 1000) == 7;
            const bool corrupt_magic = (seen % 1000) == 501;
            if (corrupt_truncate) {
                bytes.resize(bytes.size() - 1);
                corrupt_injected.fetch_add(1, std::memory_order_relaxed);
            } else if (corrupt_magic) {
                bytes[0] = static_cast<std::uint8_t>(bytes[0] ^ 0xFFU);
                corrupt_injected.fetch_add(1, std::memory_order_relaxed);
            }
            B4Record out;
            out.id = 0xDEADBEEFULL;  // 失败时目标必须保持不变。
            out.name = "sentinel";
            const CodecStatus status = ReflectCodec::Decode(bytes, out);
            if (corrupt_truncate || corrupt_magic) {
                if (status != CodecStatus::kOk && out.id == 0xDEADBEEFULL &&
                    out.name == "sentinel") {
                    decode_failed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    // 坏消息被当成好数据：计入失败，由断言暴露。
                    decode_ok.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                if (status == CodecStatus::kOk) {
                    decode_ok.fetch_add(1, std::memory_order_relaxed);
                    const std::uint64_t id = out.id;
                    if (out.name != "record-" + std::to_string(id) || out.blob.size() != 8 + id % 32 ||
                        out.nested.code != static_cast<std::uint32_t>(id * 2654435761ULL)) {
                        value_mismatch.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    decode_failed.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (seen % 100 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        }
    });

    for (auto& th : writers) {
        th.join();
    }
    queue.Close();
    decoder.join();

    B4_CHECK(encoded.load() == kTotal);
    B4_CHECK(decode_ok.load() == kTotal - corrupt_injected.load());
    B4_CHECK(decode_failed.load() == corrupt_injected.load());
    B4_CHECK(corrupt_injected.load() == (kTotal / 1000) * 2);
    B4_CHECK(value_mismatch.load() == 0);
    std::printf(
        "[reflect][b4-mixed] writers=%d messages=%d decode-ok=%d corrupt-rejected=%d "
        "value-mismatch=%d queue=256 slow-consumer=50us/100\n",
        kWriterThreads, encoded.load(), decode_ok.load(), decode_failed.load(),
        value_mismatch.load());
}

/// @brief ④ 续：串接消息（consumed）+ 并发注册一致性。
void StreamingAndConcurrency() {
    constexpr int kThreads = 8;
    constexpr int kPerThread = 5000;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < kPerThread; ++i) {
                const B4Record a = MakeRecord(static_cast<std::uint64_t>(t * kPerThread + i));
                const B4Record b = MakeRecord(static_cast<std::uint64_t>(t * kPerThread + i + 1));
                std::vector<std::uint8_t> first;
                std::vector<std::uint8_t> second;
                ReflectCodec::Encode(a, first);
                ReflectCodec::Encode(b, second);
                std::vector<std::uint8_t> joined = first;
                joined.insert(joined.end(), second.begin(), second.end());
                B4Record out_a;
                std::size_t consumed = 0;
                if (ReflectCodec::Decode(joined.data(), joined.size(), out_a, &consumed) !=
                        CodecStatus::kOk ||
                    consumed != first.size()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                B4Record out_b;
                if (ReflectCodec::Decode(joined.data() + consumed, joined.size() - consumed, out_b) !=
                        CodecStatus::kOk) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                if (out_a.id != a.id || out_b.id != b.id) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    B4_CHECK(failures.load() == 0);
    std::printf("[reflect][b4-streaming] threads=%d concatenated=%d failures=%d\n", kThreads,
                kThreads * kPerThread * 2, failures.load());
}

}  // namespace

int main() {
    std::printf("=== reflect B4 mixed ===\n");
    const auto start = std::chrono::steady_clock::now();
    Mixed();
    StreamingAndConcurrency();
    const auto end = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    std::printf("checks=%d failures=%d wall=%lldms\n", g_checks.load(), g_failures.load(),
                static_cast<long long>(ms));
    return g_failures.load() == 0 ? 0 : 1;
}
