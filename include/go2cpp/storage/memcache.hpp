// Copyright 2026 Go2Cpp Authors. All rights reserved.
// MemCache：基于 LSM 的内存缓存（可选写穿），TTL + LRU。
//
// 设计（对应 LSM 的 MemTable 部件）：
//   * 条目布局 = MemTable 的「槽/载荷分离」思路：桶数组只存指针（8B），
//     key/value 字节在条目内联（≤32B）或单独一块，命中后只碰一条 cache line。
//   * TTL 复用 cache/detail/time_wheel.hpp 的 256 桶时间轮（桶内侵入式
//     链表 + 桶 min 的 256 叶锦标赛树）：插入/删除 O(1)，取最早到期 O(1)，
//     回绕由绝对时间戳比较保护。
//   * LRU 复用 cache/detail/intrusive.hpp 的侵入式链表与定长节点池：稳态
//     （容量已满，插一条淘汰一条）下堆分配次数为 0。
//   * 可选持久化：persist = true 时 Set 写穿到 KV（同一套 LSM）；read_through
//     时 Get 未命中从 KV 回填，构成 cache-aside。
//
// 并发：按哈希分片（默认 8 片），每片一把锁 + 独立的表/LRU/TTL 轮。
// 单线程访问时锁无竞争（go2cpp::sync::Mutex 无竞争约 20ns，与 std::mutex 同量级）。

#ifndef GO2CPP_STORAGE_MEMCACHE_HPP
#define GO2CPP_STORAGE_MEMCACHE_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace go2cpp {
namespace storage {

class KV;

struct MemCacheOptions {
  // 条目数上限（所有分片合计）。达到后按 LRU 淘汰。
  std::size_t capacity = 1u << 20;
  // 分片数（2 的幂）。每片独立锁，容量均分。
  std::size_t shards = 8;
  // Set 时写穿到 KV（需要 Open 时传 KV）。
  bool persist = false;
  // Get 未命中时从 KV 回填（需要 persist 或独立于 persist 使用）。
  bool read_through = false;
  // 每次 Get/Set 顺带清理的过期条目上限（避免长尾，主动清理用 PurgeExpired）。
  std::size_t purge_batch = 4;
  // true：每次 Get 都扫一次 TTL 轮（旧行为，用于前后对比）；
  // false：每 64 次 Get 扫一次 + 命中时逐条判过期（默认）。
  bool purge_on_get = false;
};

struct MemCacheStats {
  std::uint64_t gets = 0;
  std::uint64_t sets = 0;
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  std::uint64_t deletes = 0;
  std::uint64_t expirations = 0;   // TTL 到期删除
  std::uint64_t evictions = 0;     // LRU 淘汰
  std::uint64_t write_throughs = 0;  // 写穿 LSM 的次数
  std::uint64_t read_throughs = 0;   // 从 LSM 回填的次数
  std::size_t size = 0;
  std::size_t capacity = 0;
  std::size_t bytes = 0;
};

class MemCache {
 public:
  /// @brief 创建（或打开）内存缓存。
  ///
  /// @param kv [in] 持久化用的 KV；**可为 nullptr**（纯内存）。persist 或
  ///        read_through 为 true 时**必须非空**，且须比 MemCache 活得久。
  /// @param options [in] 容量/分片/持久化/TTL 清理参数。
  /// @return 成功返回实例；失败返回 nullptr（原因见 LastError()）。
  static std::unique_ptr<MemCache> Open(KV* kv,
                                        const MemCacheOptions& options =
                                            MemCacheOptions());
  /// @brief 析构：释放全部分片（不 Flush，持久化条目已在 Set 时写穿）。
  ~MemCache();

  /// @brief 禁止拷贝：缓存独占分片锁与节点池。
  MemCache(const MemCache&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  MemCache& operator=(const MemCache&) = delete;

  /// @brief 写入/覆盖。ttl 为 0 表示不过期。
  ///
  /// @param key [in] 键；立即拷贝进条目。
  /// @param value [in] 值；立即拷贝进条目。
  /// @param ttl [in] 存活时间（毫秒，>=0）；0 = 不过期。持久化开启时会写穿到 KV。
  /// @return true 表示已写入（可能触发 LRU 淘汰）；false 表示失败，原因见
  ///         LastError()（写穿失败也会返回 false）。
  bool Set(std::string_view key, std::string_view value,
           std::chrono::milliseconds ttl = std::chrono::milliseconds(0));

  /// @brief 读取（命中会提升 LRU）。未命中返回 false。
  ///
  /// @param key [in] 键。
  /// @param value [out] 非空。命中写入值；未命中/过期时保持原值。
  /// @return true 表示命中且未过期；false 表示未命中/已过期（读穿开启时会尝试
  ///         从 KV 回填，回填成功仍返回 true）。
  bool Get(std::string_view key, std::string* value);

  /// @brief 只查询，不提升 LRU、不计命中统计。
  ///
  /// @param key [in] 键。
  /// @param value [out] 非空。命中写入值；未命中/过期时保持原值。
  /// @return true 表示存在且未过期；false 表示未命中/已过期（不触发读穿）。
  bool Peek(std::string_view key, std::string* value);

  /// @brief 删除一个 key（持久化开启时同时删除 KV 中的副本）。
  ///
  /// @param key [in] 键；删除不存在的 key 返回 false。
  /// @return true 表示确实删除；false 表示不存在或失败。
  bool Delete(std::string_view key);

  /// @brief 立刻让某个 key 过期（等价于 Delete，但计入 expirations）。
  ///
  /// @param key [in] 键；不存在返回 false。
  /// @return true 表示已标记过期；false 表示不存在或失败。
  bool Expire(std::string_view key);

  /// @brief 清空所有分片（含 TTL 轮与 LRU 链）。
  void Clear();

  /// @brief 主动清理已过期条目。
  ///
  /// @return 本次清理掉的条数；0 表示没有过期条目。
  std::size_t PurgeExpired();

  /// @brief 当前条目数。
  ///
  /// @return 所有分片的有效条目总数（可能含尚未被动清理的过期项）。
  std::size_t Size() const;
  /// @brief 容量上限。
  ///
  /// @return 构造时的 capacity（所有分片合计）。
  std::size_t Capacity() const;

  /// @brief 运行期统计快照。
  ///
  /// @return MemCacheStats 值副本（计数器单调递增）。
  MemCacheStats GetStats() const;
  /// @brief 统计的可读文本（`key=value` 每行）。
  ///
  /// @return 统计文本；用于日志/测试断言，不保证格式稳定。
  std::string StatsString() const;

  /// @brief 最近一次操作是否成功。
  ///
  /// @return true 表示无错误；false 表示有失败，详情见 LastError()。
  bool ok() const;
  /// @brief 最近一次失败的错误文本。
  ///
  /// @return 错误文本副本（并发失败安全）；从未失败时为空串。
  std::string LastError() const;
  /// @brief 构造时使用的配置。
  ///
  /// @return MemCacheOptions 常量引用；生命周期同本对象。
  const MemCacheOptions& options() const;

 private:
  class Impl;
  explicit MemCache(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_MEMCACHE_HPP
