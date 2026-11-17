// 功能层示例：KV + Watch + Queue + MemCache 最小用法。
//
// 只依赖自研 KV（GO2CPP_WITH_KV 默认 ON），不依赖 SQLite/LevelDB 可选后端，
// 因此默认构建即可运行。
#include "go2cpp/storage/kv.hpp"
#include "go2cpp/storage/memcache.hpp"
#include "go2cpp/storage/queue.hpp"
#include "go2cpp/storage/watch.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    const std::string dir = "/tmp/go2cpp_storage_demo";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    auto kv = go2cpp::storage::KV::Open(dir + "/kv");
    if (!kv) {
        std::fprintf(stderr, "KV::Open failed: %s\n", kv ? "" : "nullptr");
        return 1;
    }

    // Watch：写成功后在回调里收到事件（默认同步派发）。
    auto watcher = go2cpp::storage::Watcher::Open(kv.get(), dir + "/watch");
    if (!watcher) {
        std::fprintf(stderr, "Watcher::Open failed\n");
        return 1;
    }
    int events = 0;
    watcher->Watch("user/", [&](const go2cpp::storage::WatchEvent& event) {
        ++events;
        std::printf("watch %s = %s (deleted=%d)\n", event.key.c_str(),
                    event.value.c_str(), event.deleted ? 1 : 0);
    });
    watcher->Put("user/1", "alice");
    watcher->Delete("user/1");

    // Queue：Append -> Consume -> Ack（at-least-once）。
    auto queue =
        go2cpp::storage::Queue::Open(kv.get(), dir + "/queue");
    if (!queue) {
        std::fprintf(stderr, "Queue::Open failed\n");
        return 1;
    }
    queue->Append("orders", "order-42");
    go2cpp::storage::QueueMessage message;
    if (queue->Consume("orders", "worker-1", &message)) {
        std::printf("queue %s = %s (offset=%llu)\n", message.topic.c_str(),
                    message.value.c_str(),
                    static_cast<unsigned long long>(message.offset));
        queue->Ack("orders", "worker-1", message.offset);
    }

    // MemCache：TTL + LRU；persist=true 时 Set 写穿到 KV。
    go2cpp::storage::MemCacheOptions cache_options;
    cache_options.persist = true;
    auto cache =
        go2cpp::storage::MemCache::Open(kv.get(), cache_options);
    if (!cache) {
        std::fprintf(stderr, "MemCache::Open failed\n");
        return 1;
    }
    cache->Set("session/1", "token-abc", std::chrono::seconds(30));
    std::string token;
    if (cache->Get("session/1", &token)) {
        std::printf("cache session/1 = %s\n", token.c_str());
    }

    queue->Sync();
    watcher->Sync();
    kv->Close();
    std::printf("events=%d\n", events);
    return events == 2 ? 0 : 2;
}
