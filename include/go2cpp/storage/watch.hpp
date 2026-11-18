// Copyright 2026 Go2Cpp Authors. All rights reserved.
// Watch：基于同一套 LSM 的键空间变更订阅。
//
// 设计（对应 LSM 的 WAL 变更通知）：
//   * 写路径包装 KV::Put / KV::Delete：写成功之后，按前缀匹配订阅者，
//     把变更事件追加进变更日志（复用 SegLog = WAL 块格式 + SSTable 段索引），
//     再派发回调。
//   * 订阅者游标（每个订阅已派发到哪个 seq）持久化进 KV：
//     key = "watch/<id>/offset"。订阅者「从哪个 offset 开始」就是这条记录，
//     重启后可以按游标重放（Replay）没来得及处理的历史事件。
//   * 没有订阅者时写路径只多一次原子读（~1ns），不写事件日志 —— 这是
//     Subscribe 相对 Queue 的关键差别：通知是「有人听才记录」。
//
// 派发模式：
//   * 同步（默认）：写线程内直接回调，顺序严格 = 写入顺序，零队列开销；
//   * 异步：写线程入队、单后台线程派发。队列满时阻塞（背压），不丢事件。
//
// 顺序保证：同一 Watcher 实例内，事件 seq 严格递增，派发顺序与 seq 一致；
// 同步模式下回调返回时对应 KV 写入已完成（可以立刻 Get 到新值）。

#ifndef GO2CPP_STORAGE_WATCH_HPP
#define GO2CPP_STORAGE_WATCH_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace go2cpp {
namespace storage {

class KV;
class SegLog;
class WriteBatch;

struct WatchOptions {
  // 事件日志的段滚动阈值 / 写缓冲 / 索引间隔（同 SegLog）。
  std::size_t segment_size = 64u << 20;
  std::size_t write_buffer = 1u << 20;
  std::size_t index_interval = 512;
  // true：写线程内同步回调（顺序最强）；false：单后台线程异步派发。
  bool sync_callbacks = true;
  // 异步模式的待派发队列上限；满了写线程阻塞（背压），不丢事件。
  std::size_t queue_capacity = 65536;
  // 是否把事件写进变更日志（false = 纯内存通知，不能 Replay）。
  bool persist_events = true;
  // 每 N 次游标推进批量写一次 KV（0 = 只在 Flush 时写）。
  std::size_t cursor_flush_interval = 1024;
};

// 一次变更事件。
struct WatchEvent {
  std::uint64_t seq = 0;         // 全局事件序号（与变更日志一致）
  std::string key;
  std::string value;             // 删除事件为空
  bool deleted = false;
  std::uint64_t timestamp_ns = 0;
};

struct WatchStats {
  std::uint64_t writes = 0;        // 包装的 Put/Delete/Write 次数
  std::uint64_t events = 0;        // 产生的事件数（有订阅者且匹配）
  std::uint64_t delivered = 0;     // 回调调用次数（多订阅者分别计数）
  std::uint64_t matched = 0;       // 命中至少一个订阅者的事件数
  std::uint64_t replayed = 0;      // Replay 派发的事件数
  std::uint64_t cursor_flushes = 0;
  std::uint64_t callback_ns = 0;   // 回调累计耗时（同步模式）
  std::uint64_t async_backpressure = 0;  // 异步队列满导致写线程等待的次数
  std::uint64_t subscriptions = 0;       // 当前订阅数
  std::uint64_t last_seq = 0;
  std::uint64_t log_bytes = 0;
};

class Watcher {
 public:
  // 回调在「写已经落到 LSM（MemTable+WAL）」之后被调用。
  using Callback = std::function<void(const WatchEvent&)>;

  /// @brief 打开（或创建）变更订阅器。
  ///
  /// @param kv [in] 被监听的 KV，**必须非空**，且须比 Watcher 活得久。
  /// @param dir [in] 变更日志目录（通常 `<kv_dir>/watch`）；不存在时创建。
  /// @param options [in] 段大小/同步回调/队列容量等参数。
  /// @return 成功返回实例；失败返回 nullptr（原因见 LastError()）。
  static std::unique_ptr<Watcher> Open(KV* kv, const std::string& dir,
                                       const WatchOptions& options =
                                           WatchOptions());
  /// @brief 析构：Flush 游标、停止异步派发线程并释放日志。
  ~Watcher();

  /// @brief 禁止拷贝：订阅器独占日志与回调状态。
  Watcher(const Watcher&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  Watcher& operator=(const Watcher&) = delete;

  /// @brief 订阅一个 key 前缀。
  ///
  /// @param prefix [in] key 前缀（逐字节匹配，空前缀匹配所有 key）。
  /// @param cb [in] 变更回调；不得为空 std::function。同步模式在写线程调用，
  ///        异步模式在后台派发线程调用。
  /// @param stable_id [in] 0 表示自动分配 id；非 0 时用它作为游标在 KV 里的
  ///        名字（重启后可用同一个 id 续上）。
  /// @return 订阅 id（>=1）；失败返回 0——调用方**不要**用 0 去 Unwatch。
  std::uint64_t Watch(std::string_view prefix, Callback cb,
                      std::uint64_t stable_id = 0);
  /// @brief 取消订阅。
  ///
  /// @param id [in] Watch 返回的订阅 id。
  /// @return true 表示找到并移除；false 表示 id 不存在（幂等 no-op）。
  bool Unwatch(std::uint64_t id);
  /// @brief 当前订阅数。
  ///
  /// @return 活跃订阅个数，范围 [0, ...)。
  std::size_t SubscriptionCount() const;

  // 写路径（等价于 kv->Put/Delete/Write，额外触发订阅回调）。
  /// @brief 写一个 key 并触发匹配的订阅回调。
  ///
  /// @param key [in] 键。
  /// @param value [in] 值；立即拷贝进 KV。
  /// @return true 表示写入成功（同步模式下回调已执行）；false 表示失败，
  ///         原因见 LastError()。
  bool Put(std::string_view key, std::string_view value);
  /// @brief 删除一个 key 并触发匹配的订阅回调。
  ///
  /// @param key [in] 键。
  /// @return true 表示删除成功；false 表示失败，原因见 LastError()。
  bool Delete(std::string_view key);
  /// @brief 原子写一批并触发匹配的订阅回调（每对 key/value 一个事件）。
  ///
  /// @param batch [in] 批；只在调用期间借用。
  /// @return true 表示整批成功；false 表示失败（整批不可见）。
  bool Write(const WriteBatch& batch);

  /// @brief 通知一个「不经过本 Watcher」的变更（外部写 / 复制流）。
  ///
  /// @param key [in] 变更的 key。
  /// @param value [in] 新值；deleted=true 时忽略。
  /// @param deleted [in] true 表示删除事件。
  /// @return true 表示事件已记录/派发；false 表示失败，原因见 LastError()。
  bool Notify(std::string_view key, std::string_view value, bool deleted);

  /// @brief 从变更日志重放 seq >= from_seq 且匹配订阅前缀的事件。
  /// @note 只有「产生时至少有一个匹配订阅」的事件才写日志：无订阅或
  ///       无前缀匹配期间的写不会被记录，Replay 也看不到（设计如此）。
  ///       需要完整历史时，必须在写发生之前先 Watch()。
  ///
  /// @param id [in] 订阅 id（决定前缀与回调）。
  /// @param from_seq [in] 起始事件序号（含）；通常传 Offset(id)。
  /// @return true 表示重放完成；false 表示 id 非法/日志缺失/回调失败。
  bool Replay(std::uint64_t id, std::uint64_t from_seq);

  /// @brief 订阅游标（已派发到的 seq）。
  ///
  /// @param id [in] 订阅 id。
  /// @return 已派发到的 seq；未知 id 返回 0。
  std::uint64_t Offset(std::uint64_t id) const;
  /// @brief 把全部订阅游标写进 KV。
  ///
  /// @return true 表示全部写入成功；false 表示失败，原因见 LastError()。
  bool FlushOffsets();

  /// @brief 已记录的最新事件序号。
  ///
  /// @return 最新 seq（无事件时为 0）。
  std::uint64_t last_seq() const;
  /// @brief 把日志缓冲刷到段文件（不 fsync）。
  ///
  /// @return true 表示成功；false 表示失败，原因见 LastError()。
  bool Flush();
  /// @brief 把日志与游标都 fsync 到磁盘。
  ///
  /// @return true 表示成功；false 表示失败，原因见 LastError()。
  bool Sync();

  /// @brief 运行期统计快照。
  ///
  /// @return WatchStats 值副本（计数器单调递增）。
  WatchStats GetStats() const;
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
  /// @brief 打开时使用的配置。
  ///
  /// @return WatchOptions 常量引用；生命周期同本对象。
  const WatchOptions& options() const;

 private:
  class Impl;
  explicit Watcher(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_WATCH_HPP
