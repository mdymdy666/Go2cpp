/**
 * @file test_metadata_store.cpp
 * @brief `MetadataStore`：KV 往返、revision 单调、Watch 顺序、WAL 恢复与损坏拒绝。
 *
 * 覆盖点（对应 P1 验收）：
 * - Put/Get/Delete/List 的 KV 语义与 revision 严格递增；
 * - Watch 前缀过滤 + 按 revision 顺序投递（异步派发 + `Flush` 排空）；
 * - 回调抛异常不破坏 store（后续写仍然成功、错误被计数）；
 * - `Replay` 从历史 revision 补发；
 * - WAL 重启恢复（revision 续接）；
 * - WAL 尾部截断可恢复、中间损坏拒绝打开。
 */

#include "../common/temp_dir.hpp"
#include "go2cpp/distributed/metadata_store.hpp"

#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

using go2cpp::distributed::DurableMode;
using go2cpp::distributed::MetadataEvent;
using go2cpp::distributed::MetadataStore;
using go2cpp::distributed::MetadataStoreOptions;

std::string MakeTempDir(const std::string &name) {
    // 统一入口：GO2CPP_TEST_TMP -> 当前目录 -> GetTempPathA。
    return go2cpp_test::MakeTempDir(name);
}

void TestKvRoundTrip() {
    go2cpp_tests::announce("metadata_store.kv_roundtrip");
    auto opened = MetadataStore::OpenMemory();
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    std::uint64_t first = 0;
    GO2CPP_CHECK(store->Put("a", "1", &first).ok());
    GO2CPP_CHECK(first == 1);
    auto got = store->Get("a");
    GO2CPP_CHECK(got.ok());
    GO2CPP_CHECK(got.value.value == "1");
    GO2CPP_CHECK(got.value.revision == 1);

    std::uint64_t second = 0;
    GO2CPP_CHECK(store->Put("a", "2", &second).ok());
    GO2CPP_CHECK(second == 2);
    got = store->Get("a");
    GO2CPP_CHECK(got.ok() && got.value.value == "2" && got.value.revision == 2);

    std::uint64_t deleted = 0;
    GO2CPP_CHECK(store->Delete("a", &deleted).ok());
    GO2CPP_CHECK(deleted == 3);
    GO2CPP_CHECK(!store->Get("a").ok());

    // 删除不存在的 key 是幂等的，但同样消耗一个 revision（删除屏障语义）。
    std::uint64_t again = 0;
    GO2CPP_CHECK(store->Delete("a", &again).ok());
    GO2CPP_CHECK(again == 4);
    GO2CPP_CHECK(store->Revision() == 4);
}

void TestRevisionMonotonic() {
    go2cpp_tests::announce("metadata_store.revision_monotonic");
    auto opened = MetadataStore::OpenMemory();
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    std::uint64_t previous = 0;
    for (int index = 0; index < 100; ++index) {
        std::uint64_t revision = 0;
        GO2CPP_CHECK(store->Put("k" + std::to_string(index), "v", &revision).ok());
        GO2CPP_CHECK(revision == previous + 1);
        previous = revision;
    }
    GO2CPP_CHECK(store->Revision() == 100);

    // 前缀 List：字典序、只含匹配项。
    GO2CPP_CHECK(store->Put("cfg/a", "1").ok());
    GO2CPP_CHECK(store->Put("cfg/b", "2").ok());
    GO2CPP_CHECK(store->Put("other/c", "3").ok());
    const auto listed = store->List("cfg/");
    GO2CPP_CHECK(listed.size() == 2);
    GO2CPP_CHECK(listed[0].key == "cfg/a" && listed[1].key == "cfg/b");
    GO2CPP_CHECK(listed[0].revision == 101 && listed[1].revision == 102);
}

void TestWatchOrderAndPrefix() {
    go2cpp_tests::announce("metadata_store.watch_order_prefix");
    auto opened = MetadataStore::OpenMemory();
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    std::mutex mutex;
    std::vector<MetadataEvent> events;
    const auto id = store->Watch("cfg/", [&](const MetadataEvent &event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(event);
    });
    GO2CPP_CHECK(id != 0);

    GO2CPP_CHECK(store->Put("cfg/a", "1").ok());
    GO2CPP_CHECK(store->Put("cfg/b", "2").ok());
    GO2CPP_CHECK(store->Put("other/c", "3").ok());  // 前缀不匹配，不应投递。
    GO2CPP_CHECK(store->Delete("cfg/a").ok());
    GO2CPP_CHECK(store->Flush());

    std::lock_guard<std::mutex> lock(mutex);
    GO2CPP_CHECK(events.size() == 3);
    if (events.size() == 3) {
        GO2CPP_CHECK(events[0].key == "cfg/a" && events[0].value == "1");
        GO2CPP_CHECK(events[1].key == "cfg/b" && events[1].value == "2");
        GO2CPP_CHECK(events[2].key == "cfg/a" && events[2].deleted);
        GO2CPP_CHECK(events[0].revision < events[1].revision);
        GO2CPP_CHECK(events[1].revision < events[2].revision);
    }
    GO2CPP_CHECK(store->Unwatch(id));
    GO2CPP_CHECK(!store->Unwatch(id));
}

void TestCallbackExceptionIsolated() {
    go2cpp_tests::announce("metadata_store.callback_exception");
    auto opened = MetadataStore::OpenMemory();
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    const auto id = store->Watch("", [](const MetadataEvent &) {
        throw std::runtime_error("callback boom");
    });
    GO2CPP_CHECK(id != 0);
    // 回调抛异常不能传播到写路径，更不能破坏 store。
    GO2CPP_CHECK(store->Put("x", "1").ok());
    GO2CPP_CHECK(store->Put("y", "2").ok());
    GO2CPP_CHECK(store->Flush());
    GO2CPP_CHECK(store->Flush());
    GO2CPP_CHECK(store->Get("x").ok());
    GO2CPP_CHECK(store->Get("y").ok());
    const auto stats = store->GetStats();
    GO2CPP_CHECK(stats.callback_errors >= 2);
    GO2CPP_CHECK(stats.last_revision == 2);
}

void TestReplay() {
    go2cpp_tests::announce("metadata_store.replay");
    MetadataStoreOptions options;
    options.max_events = 64;
    auto opened = MetadataStore::Open(options);
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    GO2CPP_CHECK(store->Put("cfg/a", "1").ok());
    GO2CPP_CHECK(store->Put("cfg/b", "2").ok());
    GO2CPP_CHECK(store->Put("cfg/c", "3").ok());

    std::mutex mutex;
    std::vector<MetadataEvent> events;
    // 订阅注册在写之后：只收新事件；历史用 Replay 补。
    const auto id = store->Watch("cfg/", [&](const MetadataEvent &event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(event);
    });
    GO2CPP_CHECK(id != 0);
    GO2CPP_CHECK(store->Replay(id, 2).ok());
    {
        std::lock_guard<std::mutex> lock(mutex);
        GO2CPP_CHECK(events.size() == 2);
        if (events.size() == 2) {
            GO2CPP_CHECK(events[0].revision == 2);
            GO2CPP_CHECK(events[1].revision == 3);
        }
    }
    // 历史窗口之外：需要调用方重建订阅。
    GO2CPP_CHECK(!store->Replay(id, 0).ok());
    GO2CPP_CHECK(store->Replay(9999, 0).status ==
                 go2cpp::distributed::Status::kNotFound);
}

void TestWalRestart() {
    go2cpp_tests::announce("metadata_store.wal_restart");
    const std::string dir = MakeTempDir("go2cpp_metadata_wal");
    MetadataStoreOptions options;
    options.wal_path = dir + "/meta.wal";
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        GO2CPP_CHECK(store->Put("a", "1").ok());
        GO2CPP_CHECK(store->Put("b", "2").ok());
        GO2CPP_CHECK(store->Delete("a").ok());
        GO2CPP_CHECK(store->Revision() == 3);
    }
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        GO2CPP_CHECK(store->Revision() == 3);
        GO2CPP_CHECK(!store->Get("a").ok());
        const auto b = store->Get("b");
        GO2CPP_CHECK(b.ok() && b.value.value == "2" && b.value.revision == 2);
        const auto stats = store->GetStats();
        GO2CPP_CHECK(stats.recover_records == 3);
        GO2CPP_CHECK(stats.truncated_bytes == 0);
        // 重启后 revision 续接，而不是从 1 重来。
        std::uint64_t revision = 0;
        GO2CPP_CHECK(store->Put("c", "3", &revision).ok());
        GO2CPP_CHECK(revision == 4);
    }
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

void TestWalTruncatedTailRecovers() {
    go2cpp_tests::announce("metadata_store.wal_truncated_tail");
    const std::string dir = MakeTempDir("go2cpp_metadata_trunc");
    MetadataStoreOptions options;
    options.wal_path = dir + "/meta.wal";
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        GO2CPP_CHECK(store->Put("a", "1").ok());
        GO2CPP_CHECK(store->Put("b", "2").ok());
        GO2CPP_CHECK(store->Put("c", "3").ok());
    }
    const auto size = std::filesystem::file_size(options.wal_path);
    std::filesystem::resize_file(options.wal_path, size - 5);  // 撕裂最后一条记录。
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        GO2CPP_CHECK(store->Revision() == 2);
        GO2CPP_CHECK(store->Get("b").ok());
        GO2CPP_CHECK(!store->Get("c").ok());
        GO2CPP_CHECK(store->GetStats().truncated_bytes > 0);
        GO2CPP_CHECK(store->Put("d", "4").ok());
        GO2CPP_CHECK(store->Revision() == 3);
    }
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

void TestWalMiddleCorruptionRejected() {
    go2cpp_tests::announce("metadata_store.wal_middle_corruption");
    const std::string dir = MakeTempDir("go2cpp_metadata_corrupt");
    MetadataStoreOptions options;
    options.wal_path = dir + "/meta.wal";
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        GO2CPP_CHECK(store->Put("a", "1").ok());
        GO2CPP_CHECK(store->Put("b", "2").ok());
        GO2CPP_CHECK(store->Put("c", "3").ok());
    }
    // 翻转第一条第 30 字节（key/value 区域，必在第一条记录内）。
    {
        std::fstream file(options.wal_path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(30);
        const char flipped = static_cast<char>(0x5A);
        file.write(&flipped, 1);
    }
    auto opened = MetadataStore::Open(options);
    GO2CPP_CHECK(!opened.ok());
    GO2CPP_CHECK(opened.status == go2cpp::distributed::Status::kProtocolError);
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

/**
 * @brief 背压不能死锁：队列满时写者必须让出 `m_queue_mutex` 等派发线程 pop。
 *
 * 旧实现在持有 `m_queue_mutex` 时 `yield()` 自旋等待队列腾空：派发线程连
 * pop 都拿不到锁，队列永远不腾，写者与派发线程互等（本用例会挂死）。
 */
void TestBackpressureNoDeadlock() {
    go2cpp_tests::announce("metadata_store.backpressure_no_deadlock");
    MetadataStoreOptions options;
    options.queue_capacity = 1;  // 最小队列：派发线程一停，第二次写必满。
    options.sync_callbacks = false;
    auto opened = MetadataStore::Open(options);
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    std::atomic<bool> release{false};
    std::atomic<int> delivered{0};
    const std::uint64_t watch_id = store->Watch("", [&](const MetadataEvent&) {
        if (delivered.fetch_add(1) == 0) {
            // 第一条事件把派发线程按在回调里，保证队列被填满。
            while (!release.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    });
    GO2CPP_CHECK(watch_id != 0);

    std::atomic<bool> writer_done{false};
    std::thread writer([&] {
        for (int index = 0; index < 8; ++index) {
            (void)store->Put("backpressure/" + std::to_string(index), "v");
        }
        writer_done.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // 队列容量 1 + 派发线程卡住：此时写者一定处于背压等待。
    GO2CPP_CHECK(!writer_done.load(std::memory_order_acquire));
    release.store(true, std::memory_order_release);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!writer_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!writer_done.load(std::memory_order_acquire)) {
        // 死锁：不能 join 一个永不返回的线程，直接以失败退出让 ctest 判定。
        std::fprintf(stderr, "backpressure deadlock: writer blocked forever\n");
        std::fflush(nullptr);
        std::_Exit(1);
    }
    writer.join();
    GO2CPP_CHECK(store->Flush());
    GO2CPP_CHECK(delivered.load() == 8);
    GO2CPP_CHECK(store->Unwatch(watch_id));
}

/**
 * @brief Watch 断线（Unwatch）期间的事件不会自动补发，必须 Replay 补——且
 *        重建订阅后游标跳到当前 revision，不会把旧事件再投一遍。
 */
void TestWatchGapNeedsReplay() {
    go2cpp_tests::announce("metadata_store.watch_gap_replay");
    auto opened = MetadataStore::OpenMemory();
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);

    std::mutex mutex;
    std::vector<MetadataEvent> seen;
    auto record = [&](const MetadataEvent& event) {
        std::lock_guard<std::mutex> lock(mutex);
        seen.push_back(event);
    };
    const std::uint64_t id = store->Watch("cfg/", record);
    GO2CPP_CHECK(id != 0);
    GO2CPP_CHECK(store->Put("cfg/a", "1").ok());
    GO2CPP_CHECK(store->Flush());
    {
        std::lock_guard<std::mutex> lock(mutex);
        GO2CPP_CHECK(seen.size() == 1);
    }
    // 断线：期间发生的变更没有订阅者，只能靠 Replay 补。
    GO2CPP_CHECK(store->Unwatch(id));
    GO2CPP_CHECK(store->Put("cfg/b", "2").ok());
    GO2CPP_CHECK(store->Flush());

    // 重建订阅（复用 stable_id）：游标 = 当前 revision，只收新事件。
    const std::uint64_t resumed = store->Watch("cfg/", record, id);
    GO2CPP_CHECK(resumed == id);
    GO2CPP_CHECK(store->Put("cfg/c", "3").ok());
    GO2CPP_CHECK(store->Flush());
    {
        std::lock_guard<std::mutex> lock(mutex);
        GO2CPP_CHECK(seen.size() == 2);  // 断线期间的 b 没有被自动补发
        GO2CPP_CHECK(seen.back().key == "cfg/c");
    }
    // 从断线前的 revision 重放：b 与 c 都应补回来。
    GO2CPP_CHECK(store->Replay(id, 2).ok());
    {
        std::lock_guard<std::mutex> lock(mutex);
        bool saw_b = false;
        bool saw_c = false;
        for (const MetadataEvent& event : seen) {
            saw_b = saw_b || (event.revision == 2 && event.key == "cfg/b");
            saw_c = saw_c || (event.revision == 3 && event.key == "cfg/c");
        }
        GO2CPP_CHECK(saw_b);
        GO2CPP_CHECK(saw_c);
    }
    // 前缀不匹配的事件不投递；Replay 未知订阅返回 kNotFound。
    GO2CPP_CHECK(!store->Replay(id + 999, 0).ok());
}

/**
 * @brief `Open` 的错误分类：权限/IO 失败必须是 kUnavailable，不是协议错误。
 *
 * 把 WAL 路径指向一个已存在的目录：`open(O_RDWR|O_CREAT)` 返回 EISDIR，
 * 这是环境/权限问题，调用方应重试或换路径，而不是认定 WAL 内容损坏。
 */
void TestOpenErrorMapping() {
    go2cpp_tests::announce("metadata_store.open_error_mapping");
    const std::string dir = MakeTempDir("go2cpp_metadata_open_map");
    MetadataStoreOptions options;
    options.wal_path = dir;
    const auto opened = MetadataStore::Open(options);
    GO2CPP_CHECK(!opened.ok());
    GO2CPP_CHECK(opened.status == go2cpp::distributed::Status::kUnavailable);

    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

/**
 * #38 回归：默认 `kPeriodic` 下批量写 1000 条只应刷少数几次（而不是 1000 次）。
 * 按 64 条阈值：1000/64 = 15 次；再显式 `Sync()` 一次 = 16。断言用区间
 * [10, 20]，既能抓住「退化成每条刷」（=1000）也能抓住「完全不刷」（=0）。
 * 同时验证 Sync 之后的写全部可恢复。
 */
void TestDurablePeriodicBatches() {
    go2cpp_tests::announce("metadata_store.durable_periodic");
    const std::string dir = MakeTempDir("go2cpp_metadata_periodic");
    const std::string path = dir + "/wal";
    MetadataStoreOptions options;
    options.wal_path = path;  // 默认 durable_mode = kPeriodic
    options.sync_callbacks = true;
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        for (int i = 0; i < 1000; ++i) {
            GO2CPP_CHECK(store->Put("k" + std::to_string(i), "v", nullptr).ok());
        }
        const auto stats = store->GetStats();
        GO2CPP_CHECK(stats.wal_fsyncs >= 10);
        GO2CPP_CHECK(stats.wal_fsyncs <= 20);
        GO2CPP_CHECK(stats.wal_fsyncs < 100);  // 绝不允许退化成每条一刷
        const std::uint64_t before = stats.wal_fsyncs;
        GO2CPP_CHECK(store->Sync());
        GO2CPP_CHECK(store->GetStats().wal_fsyncs == before + 1);
    }
    {
        auto reopened = MetadataStore::Open(options);
        GO2CPP_CHECK(reopened.ok());
        auto store = std::move(reopened.value);
        auto got = store->Get("k999");
        GO2CPP_CHECK(got.ok());
        GO2CPP_CHECK(got.value.value == "v");
        GO2CPP_CHECK(store->GetStats().recover_records == 1000);
    }
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

/// `kAlways`：每条写都刷盘（与旧 `fsync_on_write=true` 语义一致）。
void TestDurableAlways() {
    go2cpp_tests::announce("metadata_store.durable_always");
    const std::string dir = MakeTempDir("go2cpp_metadata_always");
    MetadataStoreOptions options;
    options.wal_path = dir + "/wal";
    options.sync_callbacks = true;
    options.durable_mode = DurableMode::kAlways;
    auto opened = MetadataStore::Open(options);
    GO2CPP_CHECK(opened.ok());
    auto store = std::move(opened.value);
    for (int i = 0; i < 100; ++i) {
        GO2CPP_CHECK(store->Put("a" + std::to_string(i), "1", nullptr).ok());
    }
    GO2CPP_CHECK(store->GetStats().wal_fsyncs == 100);
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

/// `kOff`：写路径不主动刷（旧 `fsync_on_write=false`）；Close 时兜底刷一次。
void TestDurableOff() {
    go2cpp_tests::announce("metadata_store.durable_off");
    const std::string dir = MakeTempDir("go2cpp_metadata_off");
    MetadataStoreOptions options;
    options.wal_path = dir + "/wal";
    options.sync_callbacks = true;
    options.durable_mode = DurableMode::kOff;
    {
        auto opened = MetadataStore::Open(options);
        GO2CPP_CHECK(opened.ok());
        auto store = std::move(opened.value);
        for (int i = 0; i < 100; ++i) {
            GO2CPP_CHECK(store->Put("b" + std::to_string(i), "2", nullptr).ok());
        }
        GO2CPP_CHECK(store->GetStats().wal_fsyncs == 0);
        GO2CPP_CHECK(store->Sync());  // 显式屏障即使 kOff 也必须真刷
        GO2CPP_CHECK(store->GetStats().wal_fsyncs == 1);
    }
    {
        auto reopened = MetadataStore::Open(options);
        GO2CPP_CHECK(reopened.ok());
        auto store = std::move(reopened.value);
        GO2CPP_CHECK(store->GetStats().recover_records == 100);
    }
    std::error_code error;
    std::filesystem::remove_all(dir, error);
}

} // namespace


/// P2-08 ④: a failed write whose rollback also fails must make the store
/// read-only instead of leaving a half record in the WAL.
void TestWalRollbackFailureMarksUnwritable() {
    using namespace go2cpp::distributed;
    go2cpp_tests::announce("metadata_store.wal_rollback_failure");
#if defined(_WIN32)
    return;  // /dev/full is POSIX-only
#else
    if (!std::filesystem::exists("/dev/full")) {
        return;
    }
    MetadataStoreOptions options;
    options.wal_path = "/dev/full";  // write -> ENOSPC, ftruncate -> EINVAL
    auto opened = MetadataStore::Open(options);
    GO2CPP_REQUIRE(opened.ok());
    auto store = std::move(opened.value);

    const Outcome first = store->Put("k1", "v1");
    GO2CPP_CHECK(!first.ok());
    GO2CPP_CHECK(first.message.find("rollback failed") != std::string::npos);

    // The second write must be rejected without touching the WAL again: the
    // message must not start with "write wal".
    const Outcome second = store->Put("k2", "v2");
    GO2CPP_CHECK(!second.ok());
    GO2CPP_CHECK(second.message.find("read-only") != std::string::npos);
    GO2CPP_CHECK(second.message.find("write wal") == std::string::npos);
#endif
}

int main() {
    go2cpp_tests::announce("distributed.metadata_store");
    TestKvRoundTrip();
    TestRevisionMonotonic();
    TestWatchOrderAndPrefix();
    TestCallbackExceptionIsolated();
    TestReplay();
    TestWalRestart();
    TestWalTruncatedTailRecovers();
    TestWalMiddleCorruptionRejected();
    TestOpenErrorMapping();
    TestWalRollbackFailureMarksUnwritable();
    TestBackpressureNoDeadlock();
    TestWatchGapNeedsReplay();
    TestDurablePeriodicBatches();
    TestDurableAlways();
    TestDurableOff();

    const int failures = go2cpp_tests::g_failures.load();
    if (failures != 0) {
        std::fprintf(stderr, "distributed_metadata_store_test: %d checks failed\n", failures);
        return 1;
    }
    std::printf("distributed_metadata_store_test: all cases passed\n");
    return 0;
}
