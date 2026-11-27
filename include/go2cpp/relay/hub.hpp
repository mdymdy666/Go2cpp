#pragma once

/**
 * @file hub.hpp
 * @brief 连接注册表：key → 多条连接的并发安全映射（JinShan REQ-003）。
 *
 * ## 模块定位
 *
 * `Hub` 只回答一个问题：**「这个 key 现在挂着哪些连接」**。它不解析协议、
 * 不配对连接、不做配额、不决定路由——这些是调用方（例如 JinShan 的 relay
 * 房间状态机）的事。对应 Go 侧 `Hub{ Register / Lookup / Unregister /
 * CloseKey / Keys }`，连接就是 Go 的 `io.Closer`。
 *
 * 典型用法是「房间/频道」：一个 key 下注册该房间的控制连接与数据连接，
 * 广播或清理时按 key 取快照，房间销毁时 `CloseKey` 一次性全部关闭。
 *
 * ## 连接契约：Hub::Stream 就是 streams::Closer
 *
 * REQ-003 的 `conn io.Closer` 在本项目里已有对应物：`go2cpp::streams::Closer`
 * （`Close() -> ErrorPtr`）。因此 Hub 不另造一套流接口，而是
 *
 * ```cpp
 * using Stream = ::go2cpp::streams::Closer;   // Hub 的成员别名
 * ```
 *
 * 这样做的两个理由：
 * 1. **复用**：任何实现 `streams::Closer` 的类型都能直接注册（SocketStream、
 *    `relay::Stream`（RelayPipe 的双向流，继承自 Closer）等都满足）；
 * 2. **不抢名字**：`go2cpp::relay::Stream` 已被 RelayPipe 用作「Read/Write/
 *    Close 三件套」的双向流接口；Hub 只需要「可关闭」，把更宽的接口当契约会
 *    逼着控制连接去实现用不到的读写方法。
 *
 * `Close()` 的返回值在 `CloseKey` 里被忽略：Hub 不是 I/O 层，无法对单条连接
 * 的错误做出有意义的重试或回滚；需要错误统计的调用方应在自己的 `Close()`
 * 实现里记账。实现方仍需保证 `Close()` 幂等——同一条连接可能挂在多个 key 下。
 *
 * ## 生命周期与所有权
 *
 * - Hub 只保存 `shared_ptr<Stream>`，**连接对象归调用方与 Hub 共享**；
 *   连接何时真正销毁由引用计数决定，Hub 不额外持有裸指针；
 * - `Unregister` 只把连接从表里摘掉，**不关闭**它；关闭由调用方决定；
 * - `CloseKey` 先摘表、**再在锁外**逐个 `Close()`，因此 `Close()` 里回调
 *   Hub（例如自我注销）不会死锁；也正因为回调在锁外，回调里若重新
 *   `Register` 同一 key，该 key 会**复活**（见 `CloseKey` 的 @details）；
 * - `Stream::Close()` 由实现方保证幂等：同一条连接可能同时挂在多个 key 下，
 *   多次 `CloseKey` 会重复调用它（Hub 无法替代实现方保证这一点）。
 *
 * ## 并发模型
 *
 * 表按 key 哈希切成 `kShardCount`（16）个分片，**每个分片一把
 * `core::FutexMutex`**；同一 key 永远落在同一分片，因此 key 内的一致性
 * （重复登记判重、插入顺序、空 key 自动删除）不需要跨分片协调。不同 key
 * 的 Register/Lookup/Unregister/CloseKey 可以真正并行，单锁时代 8 线程各
 * 用独立 key 仍会串行的问题随之消失。
 *
 * 每个分片内部是一张**自建开放寻址（桶链）表**，不是
 * `std::unordered_map`：
 *
 * - key 与连接列表放在按索引寻址的节点池里，删除后节点进 freelist，
 *   **稳态 Register/Unregister 零堆分配**（`std::unordered_map` 每次插入
 *   都要分配一个节点并在删除时释放，这是本模块此前的主要成本）；
 * - 节点自带 64 位哈希，查找先比哈希、再比长度与字节，且 key 以
 *   `std::string_view` 直接查询，**不再为查找复制临时 `std::string`**
 *   （C++17 的 `unordered_map` 没有异构查找，原实现的
 *   `find(std::string(key))` 每次都要构造一次 key）；
 * - 连接列表内联 4 个 `shared_ptr`（房间典型是控制+数据两条连接），
 *   超出才溢出到 `std::vector`，常见路径不再为 `push_back` 分配。
 *
 * 分片表在构造时预分配 64 个桶；负载因子超过 0.75 时翻倍重建桶数组，
 * 节点池按需增长并复用，避免循环内的 rehash 抖动。
 *
 * 临界区只做容器操作：`Lookup`/`Keys` 在锁内复制快照，`CloseKey` 在锁内把
 * 连接列表搬出、锁外执行用户 `Close()`。因此任意线程都可以在 `Close()`
 * 回调里再次调用 Hub 的任意方法。
 *
 * ## 不做什么
 *
 * - **不内置业务配额**（「一个 key 最多 4 条连接」由调用方或限流组件实现）；
 * - 不检测连接是否已关闭（`streams::Closer` 不暴露状态）；
 * - 析构时不关闭任何连接：析构期做 I/O 会延长对象生命周期并可能触发回调，
 *   调用方应在销毁 Hub 前显式 `CloseKey` 清理。
 *
 * 头文件自包含，只依赖项目公共的 streams/error 与标准库。
 */

#include "go2cpp/concurrency/core/futex_mutex.hpp"
#include "go2cpp/platform/compiler.hpp"
#include "go2cpp/streams.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace go2cpp::relay {

namespace hub_detail {

/** @brief Hub 的连接指针类型（与 `Hub::Stream` 同一类型）。 */
using StreamPtr = std::shared_ptr<::go2cpp::streams::Closer>;

/**
 * @brief 计算 key 的 64 位哈希：FNV-1a 变体，按 8 字节块处理。
 *
 * 不直接用 `std::hash<std::string_view>`：MSVC 与 libstdc++ 的 string 哈希
 * 实现不同（逐字节 vs 分块），两端跑同一份基准时会引入与 Hub 无关的差异；
 * 这里用同一份代码，保证「同一 key 在两端的桶分布一致」。
 */
GO2CPP_FORCE_INLINE std::uint64_t HashKey(std::string_view key) noexcept {
    constexpr std::uint64_t kPrime = 0x00000100000001B3ULL;
    constexpr std::uint64_t kOffset = 0xCBF29CE484222325ULL;
    const char *data = key.data();
    const std::size_t size = key.size();
    std::uint64_t hash = kOffset ^ (static_cast<std::uint64_t>(size) * kPrime);
    std::size_t offset = 0;
    for (; offset + sizeof(std::uint64_t) <= size; offset += sizeof(std::uint64_t)) {
        std::uint64_t block = 0;
        std::memcpy(&block, data + offset, sizeof(block));
        hash = (hash ^ block) * kPrime;
        hash ^= hash >> 29;
    }
    if (offset < size) {
        std::uint64_t tail = 0;
        for (; offset < size; ++offset) {
            tail = (tail << 8) | static_cast<unsigned char>(data[offset]);
        }
        hash = (hash ^ tail) * kPrime;
    }
    // 末轮混合：让高位也参与分片索引，桶数与分片数都是 2 的幂。
    hash ^= hash >> 33;
    hash *= 0xFF51AFD7ED558CCDULL;
    hash ^= hash >> 33;
    return hash;
}

/**
 * @brief 比较节点里保存的 key 与查询 key（长度相等后再按 8 字节块比较）。
 *
 * 不用 `std::memcmp(node.key.data(), key.data(), key.size())`：长度是运行时值，
 * MSVC 会生成对 CRT `memcmp` 的真实调用（每次命中一次，单线程基准里每迭代
 * 三次），而 GCC 往往把 9 字节比较内联。这里统一成两侧相同的内联块比较，
 * 让「命中比较」在两端都只有几条指令。
 */
inline bool KeyEquals(const std::string &stored, std::string_view key) noexcept {
    if (stored.size() != key.size()) {
        return false;
    }
    const char *lhs = stored.data();
    const char *rhs = key.data();
    std::size_t remaining = key.size();
    while (remaining >= sizeof(std::uint64_t)) {
        std::uint64_t left = 0;
        std::uint64_t right = 0;
        std::memcpy(&left, lhs, sizeof(left));
        std::memcpy(&right, rhs, sizeof(right));
        if (left != right) {
            return false;
        }
        lhs += sizeof(std::uint64_t);
        rhs += sizeof(std::uint64_t);
        remaining -= sizeof(std::uint64_t);
    }
    while (remaining > 0) {
        if (*lhs++ != *rhs++) {
            return false;
        }
        --remaining;
    }
    return true;
}

/**
 * @brief key 下的连接列表：内联 4 个 `shared_ptr`，超出才用 vector 溢出。
 *
 * 房间的典型形态是「控制连接 + 数据连接」一到两条，内联容量覆盖常见路径后
 * `Register` 不再为 `push_back` 分配；溢出 vector 只在确实超过 4 条时分配。
 * 列表保持插入顺序（`Lookup` 的契约），删除中间元素时搬移后续元素。
 */
class ConnList final {
public:
    static constexpr std::size_t kInlineCapacity = 4;

    ConnList() noexcept = default;
    ConnList(const ConnList &) = delete;
    ConnList &operator=(const ConnList &) = delete;

    /** @brief 移动构造：节点池扩容时搬移节点用（shared_ptr 不增加引用计数）。 */
    ConnList(ConnList &&other) noexcept : count_(other.count_) {
        for (std::size_t index = 0; index < count_; ++index) {
            inline_[index] = std::move(other.inline_[index]);
        }
        overflow_ = std::move(other.overflow_);
        other.count_ = 0;
    }
    ConnList &operator=(ConnList &&) = delete;

    /** @brief 追加一条连接（保持插入顺序）。 */
    void Push(StreamPtr conn) {
        if (count_ < kInlineCapacity) {
            inline_[count_++] = std::move(conn);
            return;
        }
        overflow_.push_back(std::move(conn));
    }

    /** @brief 按对象地址判重（同一对象在同一个 key 下只登记一次）。 */
    bool Contains(const ::go2cpp::streams::Closer *raw) const noexcept {
        for (std::size_t index = 0; index < count_; ++index) {
            if (inline_[index].get() == raw) {
                return true;
            }
        }
        for (const auto &conn : overflow_) {
            if (conn.get() == raw) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief 删除第一条与 `raw` 同地址的连接，返回是否删除。
     * @details 保持剩余元素的插入顺序：内联段删除后若溢出段非空，把溢出段
     *          首元素补到内联段尾部（此时总数不变）。
     */
    bool Erase(const ::go2cpp::streams::Closer *raw) noexcept {
        for (std::size_t index = 0; index < count_; ++index) {
            if (inline_[index].get() != raw) {
                continue;
            }
            for (std::size_t move = index + 1; move < count_; ++move) {
                inline_[move - 1] = std::move(inline_[move]);
            }
            --count_;
            if (!overflow_.empty()) {
                inline_[count_++] = std::move(overflow_.front());
                overflow_.erase(overflow_.begin());
            }
            return true;
        }
        for (auto it = overflow_.begin(); it != overflow_.end(); ++it) {
            if (it->get() == raw) {
                overflow_.erase(it);
                return true;
            }
        }
        return false;
    }

    /** @brief 复制快照到 `out`（`Lookup` 用；一次 reserve，之后只复制指针）。 */
    void CopyTo(std::vector<StreamPtr> &out) const {
        out.reserve(out.size() + Size());
        for (std::size_t index = 0; index < count_; ++index) {
            out.push_back(inline_[index]);
        }
        for (const auto &conn : overflow_) {
            out.push_back(conn);
        }
    }

    /** @brief 把全部连接搬到 `out`（`CloseKey` 用；锁外关闭）。 */
    void MoveTo(std::vector<StreamPtr> &out) {
        out.reserve(out.size() + Size());
        for (std::size_t index = 0; index < count_; ++index) {
            out.push_back(std::move(inline_[index]));
        }
        for (auto &conn : overflow_) {
            out.push_back(std::move(conn));
        }
        count_ = 0;
        overflow_.clear();
    }

    /** @brief 列表是否为空。 */
    bool Empty() const noexcept { return count_ == 0 && overflow_.empty(); }

    /** @brief 当前连接数。 */
    std::size_t Size() const noexcept { return count_ + overflow_.size(); }

    /** @brief 清空并释放引用（节点回收时调用，保留溢出 vector 的容量）。 */
    void Reset() noexcept {
        for (std::size_t index = 0; index < count_; ++index) {
            inline_[index].reset();
        }
        count_ = 0;
        overflow_.clear();
    }

private:
    std::shared_ptr<::go2cpp::streams::Closer> inline_[kInlineCapacity];
    std::size_t count_ = 0;
    std::vector<StreamPtr> overflow_;
};

} // namespace hub_detail

/**
 * @brief key → 多条共享连接的注册表。
 *
 * ## 使用约束
 * - `Register`/`Lookup`/`Unregister`/`CloseKey`/`Keys` 全部可并发调用；
 * - 同一连接对象（按对象地址判等）在同一 key 下只登记一次，重复 `Register`
 *   返回 `false` 且不改变表；不同 key 下允许重复登记同一条连接；
 * - `key` 与 `conn` 为空时按失败/空操作处理，不抛异常。
 *
 * ## 典型时序
 * @code
 * hub.Register("room:42", control);       // 建立房间
 * auto conns = hub.Lookup("room:42");     // 广播/转发时取快照
 * hub.Unregister("room:42", control);     // 单条下线
 * hub.CloseKey("room:42");                // 房间销毁：全部关闭并摘表
 * @endcode
 */
class Hub final {
public:
    /**
     * @brief Hub 管理的连接契约：等价于 Go 的 `io.Closer`。
     * @details 直接复用 `go2cpp::streams::Closer`，不新造接口：RelayPipe 的
     *          `relay::Stream`（Reader+Writer+Closer）也能隐式转换为它。
     */
    using Stream = ::go2cpp::streams::Closer;
    using ConnList = std::vector<std::shared_ptr<Stream>>;

    Hub() = default;
    ~Hub() = default;
    Hub(const Hub &) = delete;
    Hub &operator=(const Hub &) = delete;
    Hub(Hub &&) = delete;
    Hub &operator=(Hub &&) = delete;

    /**
     * @brief 把连接登记到 key 下，key 不存在时自动创建。
     * @param key 任意非空字节串（内部按值复制，允许包含 `\0`）。
     * @param conn 连接；为空时返回 `false`。
     * @return 新登记返回 `true`；连接为空、或同一对象已在该 key 下时返回 `false`。
     * @note 已经关闭的连接仍可登记——Hub 不感知连接状态，由调用方保证不这么做。
     */
    GO2CPP_FORCE_INLINE bool Register(std::string_view key, std::shared_ptr<Stream> conn);

    /**
     * @brief 返回 key 下连接的快照（插入顺序）。
     * @param key 要查询的 key。
     * @return 空 vector 表示 key 不存在或已无连接；返回值是 `shared_ptr` 副本，
     *         调用方遍历期间连接不会被 Hub 的并发操作销毁。
     * @note 每次调用都构造一个新 vector（一次堆分配）。反复查询同一个 key 的
     *       热路径改用下面的出参重载，可复用调用方 vector 的容量。
     * @note 这里**不用** `GO2CPP_FORCE_INLINE`：MSVC 拒绝内联返回
     *       `std::vector` 的函数（C4714，2026-11-23 实测 bench_relay.cpp 3 个
     *       调用点 4 条警告），强制标注只会制造一条无法消除的警告，代码生成
     *       与普通 `inline` 相同。
     */
    std::vector<std::shared_ptr<Stream>> Lookup(std::string_view key) const;

    /**
     * @brief 出参版本：把快照写入 `out`，复用其已有容量（重复查询零分配）。
     * @param key [in] 要查询的 key。
     * @param out [out] 快照写入目标；**调用前内容被清空**；key 不存在时为空。
     *         `out` 的容量足够时 `CopyTo` 不再分配，热路径应把 `out` 放在
     *         循环外复用。
     * @note 语义与返回值版本完全一致（插入顺序、`shared_ptr` 副本、锁内复制），
     *       两者可互换。
     */
    GO2CPP_FORCE_INLINE void Lookup(std::string_view key,
                                    std::vector<std::shared_ptr<Stream>> &out) const;

    /**
     * @brief 按对象身份从 key 下移除一条连接（不关闭它）。
     * @param key 连接所属 key。
     * @param conn 要移除的连接；为空时为空操作。
     * @note **幂等**：连接不存在、key 不存在、重复调用都不会报错或崩溃；
     *       移除最后一条连接后 key 自动从表中删除。
     */
    GO2CPP_FORCE_INLINE void Unregister(std::string_view key,
                                        const std::shared_ptr<Stream> &conn);

    /**
     * @brief 关闭 key 下的全部连接并从表中删除该 key。
     * @param key 要关闭的 key。
     * @return key 原本存在（无论有几条连接）返回 `true`；不存在返回 `false`。
     * @details 实现顺序是「锁内摘表 → 锁外 Close」，因此：
     *          - `Close()` 内可以安全回调 Hub（自我注销、登记新连接）；
     *          - **只有在「无并发 Register」的前提下**，返回时该 key 才不可见、
     *            `Lookup` 为空。`Close()` 在锁外执行，若回调里重新
     *            `Register(key, ...)`（或别的线程在摘表后并发 `Register`），
     *            该 key 会**重新出现在表中**，返回后的 `Lookup` 非空——这是
     *            允许的重入语义，**不是「关闭后必空」的保证**。依赖该保证的
     *            调用方必须自行串行化 `Register` 与 `CloseKey`，或保证在
     *            `Close()` 回调里不复活同一 key；
     *          - 每条连接调用一次 `Close()`（同一条连接挂在多个 key 下时，
     *            每个 key 各调用一次，依赖 `Close()` 的幂等性）；
     *          - `Close()` 返回的错误被忽略（Hub 不做 I/O 错误处理）。
     */
    GO2CPP_FORCE_INLINE bool CloseKey(std::string_view key);

    /**
     * @brief 返回当前全部 key 的快照，按字典序排序（输出稳定，便于断言/日志）。
     * @details 持有全部分片锁复制，保证快照与某个时刻的表一致（原单锁实现的
     *          语义）；Keys 是调试/运维接口，不在热路径上。
     */
    std::vector<std::string> Keys() const;

private:
    static constexpr std::size_t kShardBits = 4;
    static constexpr std::size_t kShardCount = std::size_t{1} << kShardBits;
    static constexpr std::size_t kInitialBuckets = 64;
    static constexpr std::uint32_t kNoIndex = 0xFFFFFFFFU;

    /** @brief 表节点：key、连接列表与桶链/hash 元数据。 */
    struct Node {
        Node() = default;
        Node(Node &&) noexcept = default;
        Node(const Node &) = delete;
        Node &operator=(const Node &) = delete;
        Node &operator=(Node &&) = delete;

        std::string key;
        hub_detail::ConnList conns;
        std::uint64_t hash = 0;
        std::uint32_t next = kNoIndex;
    };

    /** @brief 分片：独立锁 + 自建桶链表 + 节点池。 */
    struct Shard {
        Shard() : buckets(kInitialBuckets, kNoIndex) {}

        mutable ::go2cpp::core::FutexMutex mutex;
        // 桶数组（下标为 hash & mask，值为节点索引链头）与节点池。节点池只
        // 增长、删除的节点进 free_head 链复用，因此稳态不产生堆分配。
        std::vector<std::uint32_t> buckets;
        std::vector<Node> nodes;
        std::uint32_t free_head = kNoIndex;
        std::size_t size = 0;
    };

    /** @brief 按哈希高位选分片（桶用低位，避免分片与桶位置相关）。 */
    Shard &ShardFor(std::uint64_t hash) const noexcept {
        return m_shards[static_cast<std::size_t>(hash >> 32) & (kShardCount - 1)];
    }

    static GO2CPP_FORCE_INLINE std::uint32_t FindIndex(const Shard &shard, std::string_view key,
                                   std::uint64_t hash) noexcept {
        std::uint32_t index =
            shard.buckets[static_cast<std::size_t>(hash) & (shard.buckets.size() - 1)];
        while (index != kNoIndex) {
            const Node &node = shard.nodes[index];
            if (node.hash == hash && hub_detail::KeyEquals(node.key, key)) {
                return index;
            }
            index = node.next;
        }
        return kNoIndex;
    }

    /** @brief 从 freelist 取节点（或扩容节点池），写入 key/hash。 */
    static GO2CPP_FORCE_INLINE std::uint32_t AllocNode(Shard &shard, std::string_view key, std::uint64_t hash) {
        std::uint32_t index = kNoIndex;
        if (shard.free_head != kNoIndex) {
            index = shard.free_head;
            shard.free_head = shard.nodes[index].next;
        } else {
            if (shard.nodes.empty()) {
                shard.nodes.reserve(32);
            }
            index = static_cast<std::uint32_t>(shard.nodes.size());
            shard.nodes.emplace_back();
        }
        Node &node = shard.nodes[index];
        node.key.clear();
        if (!key.empty()) {
            node.key.assign(key.data(), key.size());
        }
        node.hash = hash;
        node.next = kNoIndex;
        return index;
    }

    /** @brief 把新节点挂到对应桶链头。 */
    static GO2CPP_FORCE_INLINE void LinkNode(Shard &shard, std::uint32_t index, std::uint64_t hash) noexcept {
        const std::size_t bucket = static_cast<std::size_t>(hash) & (shard.buckets.size() - 1);
        shard.nodes[index].next = shard.buckets[bucket];
        shard.buckets[bucket] = index;
        ++shard.size;
    }

    /** @brief 桶负载超过 0.75 时翻倍重建桶数组（节点不搬移，只改链）。 */
    static void GrowIfNeeded(Shard &shard) {
        if (shard.size * 4 <= shard.buckets.size() * 3) {
            return;
        }
        std::vector<std::uint32_t> grown(shard.buckets.size() * 2, kNoIndex);
        const std::size_t mask = grown.size() - 1;
        for (const std::uint32_t head : shard.buckets) {
            std::uint32_t index = head;
            while (index != kNoIndex) {
                const std::uint32_t next = shard.nodes[index].next;
                const std::size_t bucket =
                    static_cast<std::size_t>(shard.nodes[index].hash) & mask;
                shard.nodes[index].next = grown[bucket];
                grown[bucket] = index;
                index = next;
            }
        }
        shard.buckets.swap(grown);
    }

    /** @brief 从桶链摘除节点并归还 freelist（调用方保证节点存在且已无连接）。 */
    static void RemoveNode(Shard &shard, std::uint32_t index, std::uint64_t hash) noexcept {
        const std::size_t bucket = static_cast<std::size_t>(hash) & (shard.buckets.size() - 1);
        std::uint32_t *link = &shard.buckets[bucket];
        while (*link != index) {
            link = &shard.nodes[*link].next;
        }
        *link = shard.nodes[index].next;
        Node &node = shard.nodes[index];
        node.conns.Reset();
        node.key.clear();
        node.hash = 0;
        node.next = shard.free_head;
        shard.free_head = index;
        --shard.size;
    }

    // 分片数组：Shard 含不可移动的 FutexMutex，std::array 默认构造即可。
    // mutable 让 const 的 Lookup/Keys 能对分片加锁（与原 m_mutex 的 mutable 同因）。
    mutable std::array<Shard, kShardCount> m_shards;
};

GO2CPP_FORCE_INLINE bool Hub::Register(std::string_view key,
                                       std::shared_ptr<Hub::Stream> conn) {
    if (!conn) {
        return false;
    }
    const std::uint64_t hash = hub_detail::HashKey(key);
    Shard &shard = ShardFor(hash);
    const std::lock_guard<::go2cpp::core::FutexMutex> lock(shard.mutex);
    const std::uint32_t index = FindIndex(shard, key, hash);
    if (index != kNoIndex) {
        // 按对象地址判重：同一对象重复登记会让 CloseKey 对同一对象调用两次
        // Close（虽然要求幂等），也会让 Lookup 出现重复项。
        hub_detail::ConnList &conns = shard.nodes[index].conns;
        if (conns.Contains(conn.get())) {
            return false;
        }
        conns.Push(std::move(conn));
        return true;
    }
    const std::uint32_t new_index = AllocNode(shard, key, hash);
    shard.nodes[new_index].conns.Push(std::move(conn));
    LinkNode(shard, new_index, hash);
    GrowIfNeeded(shard);
    return true;
}

GO2CPP_FORCE_INLINE void Hub::Lookup(
    std::string_view key, std::vector<std::shared_ptr<Hub::Stream>> &out) const {
    out.clear();
    const std::uint64_t hash = hub_detail::HashKey(key);
    Shard &shard = ShardFor(hash);
    const std::lock_guard<::go2cpp::core::FutexMutex> lock(shard.mutex);
    const std::uint32_t index = FindIndex(shard, key, hash);
    if (index == kNoIndex) {
        return;
    }
    // 复制 shared_ptr：调用方拿到快照后，即使并发 Unregister/CloseKey 把表
    // 清空，手里的连接对象仍然有效，不会出现悬空指针。out 由调用方复用，
    // 容量足够时这里只复制指针，不再分配。
    shard.nodes[index].conns.CopyTo(out);
}

inline std::vector<std::shared_ptr<Hub::Stream>> Hub::Lookup(std::string_view key) const {
    std::vector<std::shared_ptr<Stream>> snapshot;
    Lookup(key, snapshot);
    return snapshot;
}

GO2CPP_FORCE_INLINE void Hub::Unregister(std::string_view key,
                                         const std::shared_ptr<Hub::Stream> &conn) {
    if (!conn) {
        return;
    }
    const std::uint64_t hash = hub_detail::HashKey(key);
    Shard &shard = ShardFor(hash);
    const std::lock_guard<::go2cpp::core::FutexMutex> lock(shard.mutex);
    const std::uint32_t index = FindIndex(shard, key, hash);
    if (index == kNoIndex) {
        return;
    }
    hub_detail::ConnList &conns = shard.nodes[index].conns;
    // 与原实现一致：删除该 key 下所有同地址条目（正常只有一条）。
    while (conns.Erase(conn.get())) {
    }
    // 空 key 不留在表里：Keys()/Lookup() 的语义是「key 存在即有连接」，
    // 保留空壳会让 CloseKey 对已经不存在的房间返回 true。
    if (conns.Empty()) {
        RemoveNode(shard, index, hash);
    }
}

GO2CPP_FORCE_INLINE bool Hub::CloseKey(std::string_view key) {
    const std::uint64_t hash = hub_detail::HashKey(key);
    Shard &shard = ShardFor(hash);
    std::vector<std::shared_ptr<Stream>> conns;
    {
        const std::lock_guard<::go2cpp::core::FutexMutex> lock(shard.mutex);
        const std::uint32_t index = FindIndex(shard, key, hash);
        if (index == kNoIndex) {
            return false;
        }
        shard.nodes[index].conns.MoveTo(conns);
        RemoveNode(shard, index, hash);
    }
    // 锁外关闭：Close() 里允许回调 Hub（自我注销/登记新连接）。
    for (const auto &conn : conns) {
        if (conn) {
            // 忽略 Close() 返回的错误：Hub 不是 I/O 层，无法对单连接错误做
            // 有意义的重试；需要统计的调用方在自己的 Close() 里记账。
            conn->Close();
        }
    }
    return true;
}

} // namespace go2cpp::relay
