/**
 * @file examples/distributed/metadata_store_demo.cpp
 * @brief distributed 模块最小可运行示例：内存 `MetadataStore` 的 KV + Watch。
 *
 * 运行输出：
 *   1. Put/Get 的 value 与单调 revision；
 *   2. Watch 前缀事件（异步派发，`Flush()` 排空）；
 *   3. List 计数、Delete 与删除后 Get 返回 non-ok；退出码 0 表示全部成功。
 */
#include "go2cpp/distributed/metadata_store.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

int main() {
    using go2cpp::distributed::MetadataEvent;
    using go2cpp::distributed::MetadataStore;

    auto opened = MetadataStore::OpenMemory();
    if (!opened.ok()) {
        std::printf("open failed: status=%d\n", static_cast<int>(opened.status));
        return 1;
    }
    auto store = std::move(opened.value);

    std::uint64_t revision = 0;
    if (!store->Put("nodes/a", "alive", &revision).ok()) {
        std::printf("put nodes/a failed\n");
        return 1;
    }
    std::printf("put nodes/a rev=%llu\n", static_cast<unsigned long long>(revision));

    auto entry = store->Get("nodes/a");
    if (!entry.ok()) {
        std::printf("get nodes/a failed: status=%d\n", static_cast<int>(entry.status));
        return 1;
    }
    std::printf("get nodes/a value=%s revision=%llu\n", entry.value.value.c_str(),
                static_cast<unsigned long long>(entry.value.revision));

    const std::uint64_t watch = store->Watch("nodes/", [](const MetadataEvent &event) {
        std::printf("event rev=%llu key=%s value=%s deleted=%d\n",
                    static_cast<unsigned long long>(event.revision), event.key.c_str(),
                    event.value.c_str(), event.deleted ? 1 : 0);
    });
    if (watch == 0) {
        std::printf("watch failed\n");
        return 1;
    }
    if (!store->Put("nodes/b", "alive", &revision).ok() || !store->Flush()) {
        std::printf("put nodes/b or flush failed\n");
        return 1;
    }

    const auto entries = store->List("nodes/");
    std::printf("list prefix=nodes/ count=%zu revision=%llu\n", entries.size(),
                static_cast<unsigned long long>(store->Revision()));

    if (!store->Delete("nodes/a", &revision).ok() || !store->Flush()) {
        std::printf("delete nodes/a or flush failed\n");
        return 1;
    }
    std::printf("delete nodes/a rev=%llu\n", static_cast<unsigned long long>(revision));
    std::printf("get after delete ok=%d\n", store->Get("nodes/a").ok() ? 1 : 0);

    return entries.size() == 2 && store->Revision() == 3 && !store->Get("nodes/a").ok()
               ? 0
               : 1;
}
