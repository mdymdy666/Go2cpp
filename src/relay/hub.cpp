/**
 * @file hub.cpp
 * @brief Hub 连接注册表的非热路径实现：Keys 全表快照。
 *
 * ## 为什么热路径（Register/Lookup/Unregister/CloseKey）在头文件里
 *
 * 这四个函数是 Hub 的全部热路径，调用方（relay/房间状态机）每收发一条消息
 * 都要过一遍。定义在 .cpp 里意味着跨翻译单元调用：即便带 LTO，MSVC 与
 * libstdc++ 对「小函数是否会内联」的启发式也不一致，同一份代码在两端会跑出
 * 不同的调用/内联形态，跨编译器基准的比值因此掺入了与算法无关的噪声。
 * 把它们放进头文件并标 `GO2CPP_FORCE_INLINE`，两端执行同一套内联后的代码，
 * 剩下的差异只来自编译器代码生成。
 *
 * ## 为什么 Keys 留在 .cpp
 *
 * Keys 要复制全部 key、排序并返回，是调试/运维接口，不在热路径上；留在
 * .cpp 可以避免每个包含 hub.hpp 的翻译单元都编译一遍排序与分配逻辑。
 *
 * ## 为什么用分片锁 + 自建桶链表
 *
 * 详见 hub.hpp 的「并发模型」：单锁时代 8 线程各用独立 key 也会因为同一把
 * 锁串行；`std::unordered_map` 每次插入/删除都要分配/释放节点，且 C++17 没有
 * 异构查找，`find(std::string(key))` 每次都要复制一次 key。分片 + 节点池
 * freelist + `std::string_view` 查询把这三项成本都从热路径上拿掉，同时保持
 * 「同一 key 内一致、Close 在锁外」的原有语义。
 */
#include "go2cpp/relay/hub.hpp"

#include <algorithm>
#include <mutex>

namespace go2cpp::relay {

std::vector<std::string> Hub::Keys() const {
    // 同时持有全部分片锁：与原单锁实现一样，返回某一时刻的一致快照。
    // 锁顺序固定为分片下标升序；其余方法最多持一把分片锁，不会死锁。
    std::array<std::unique_lock<::go2cpp::core::FutexMutex>, kShardCount> locks;
    for (std::size_t shard_index = 0; shard_index < kShardCount; ++shard_index) {
        locks[shard_index] =
            std::unique_lock<::go2cpp::core::FutexMutex>(m_shards[shard_index].mutex);
    }

    std::size_t total = 0;
    for (const Shard &shard : m_shards) {
        total += shard.size;
    }
    std::vector<std::string> keys;
    keys.reserve(total);
    for (const Shard &shard : m_shards) {
        for (const std::uint32_t head : shard.buckets) {
            for (std::uint32_t index = head; index != kNoIndex;
                 index = shard.nodes[index].next) {
                keys.push_back(shard.nodes[index].key);
            }
        }
    }
    // 排序不是功能需求，而是为了让日志、测试断言和「取第一个房间」这类
    // 调试代码有稳定输出；桶链的遍历顺序与插入历史有关，不稳定。
    std::sort(keys.begin(), keys.end());
    return keys;
}

} // namespace go2cpp::relay
