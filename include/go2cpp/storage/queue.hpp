// Copyright 2026 Go2Cpp Authors. All rights reserved.
// Queue：基于同一套 LSM 的顺序消息队列（MQ）。
//
// 设计（对应 LSM 的 WAL 部件）：
//   * Append 只做「顺序追加」——不写 MemTable、不做随机读，所以不需要
//     MemTable/Arena 的随机写能力。落盘复用 WAL 的块格式（64KB 块 + 7B 头
//     + CRC32C + 1MB 用户态缓冲），多 topic 共用一条日志（一个段序列）。
//   * 消费游标（每 topic × consumer）持久化进 KV：key = "queue/<topic>/
//     <consumer>/offset"。也就是说 MQ 的「位点」本身是 LSM 里的一条普通
//     KV 记录 —— 这是三个功能「共用一套 LSM」的落点。
//   * 段滚动：段文件达到 segment_size 即封段，同时把该段的稀疏检查点写成
//     SSTable（复用块 + footer 格式）。冷启动从检查点定位，不必从头扫。
//
// 语义：at-least-once。Consume 只读取、不推进游标；Ack 才推进。崩溃或
// 进程重启后游标不回退（批量落盘窗口内最多重复投递 N 条，不会丢）。
//
// 并发：任意线程可并发 Append/Consume/Ack；不同 topic 之间不共享锁，
// 同一 topic 内串行（一把 topic 锁，与 LSM 写锁同粒度）。

#ifndef GO2CPP_STORAGE_QUEUE_HPP
#define GO2CPP_STORAGE_QUEUE_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace go2cpp {
namespace storage {

class KV;
class SegLog;

struct QueueOptions {
  // 单个段文件的滚动阈值（字节）。
  std::size_t segment_size = 64u << 20;
  // 写端用户态缓冲。攒满一次 write()，而不是每条消息一次 syscall。
  std::size_t write_buffer = 1u << 20;
  // 段索引的稀疏检查点间隔（条）。
  std::size_t index_interval = 512;
  // Append 后是否 fdatasync（true = 已确认不丢，false = 由内核回写）。
  bool sync_on_append = false;
  // 每 N 次 Ack 把游标批量写一次 KV（0 = 不自动写，只能显式 FlushCursors）。
  std::size_t cursor_flush_interval = 4096;
  // 内存里最多保留多少条已追加消息（0 = 不限制，直到全部被确认回收）。
  // 超过后即使未确认也丢弃内存副本，消费转走日志扫描（冷路径）。
  std::size_t retain = 0;
  // 打开时是否扫描日志重建 topic 状态（next_offset / 条数）。
  bool recover_topics = true;
  // 用 thread_local 缓存最近 topic（稳态下省掉全局锁 + string 构造）。
  // 关掉即回到「每次查找都走 map」的旧路径，用于前后对比。
  bool topic_cache = true;
};

// 一条消息。
struct QueueMessage {
  std::string value;
  std::string topic;
  std::uint64_t offset = 0;  // topic 内序号，从 0 连续递增
};

struct QueueStats {
  std::uint64_t appends = 0;
  std::uint64_t consumes = 0;
  std::uint64_t acks = 0;
  std::uint64_t cold_reads = 0;      // 走日志扫描的消费次数
  std::uint64_t cold_scanned = 0;    // 冷读时扫过的日志记录数
  std::uint64_t cursor_flushes = 0;  // 批量写 KV 的次数
  std::uint64_t cursor_writes = 0;   // 写进 KV 的游标条数
  std::uint64_t persist_errors = 0;
  std::uint64_t produced_bytes = 0;
  std::uint64_t buffered_bytes = 0;
  std::uint64_t segments = 0;
  std::uint64_t retained = 0;        // 当前内存中保留的消息条数
  std::uint64_t topics = 0;
  std::uint64_t consumers = 0;
};

class Queue {
 public:
  /// @brief 打开（或创建）消息队列。
  ///
  /// @param kv [in] 游标持久化用的 KV；**可为 nullptr**（游标只存内存，进程退出
  ///        即丢）。非空时必须比 Queue 活得久。
  /// @param dir [in] 日志目录（通常 `<kv_dir>/queue`）；不存在时创建。
  /// @param options [in] 段大小/写缓冲/游标刷盘间隔等参数。
  /// @return 成功返回实例；失败返回 nullptr（原因见 LastError()）。
  static std::unique_ptr<Queue> Open(KV* kv, const std::string& dir,
                                     const QueueOptions& options = QueueOptions());
  /// @brief 析构：Flush 游标并释放段文件。
  ~Queue();

  /// @brief 禁止拷贝：队列独占日志目录与游标状态。
  Queue(const Queue&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  Queue& operator=(const Queue&) = delete;

  /// @brief 追加一条消息到 topic。返回 topic 内序号（从 0 连续递增）。
  ///
  /// @param topic [in] topic 名；空串合法但会与其它空 topic 合并。
  /// @param msg [in] 消息体；立即拷贝进写缓冲。
  /// @param offset [out] 可空。非空时写入本条消息的 topic 内 offset；失败时保持原值。
  /// @return true 表示已追加（sync_on_append 决定是否已落盘）；false 表示失败，
  ///         原因见 LastError()。
  bool Append(std::string_view topic, std::string_view msg,
              std::uint64_t* offset = nullptr);

  /// @brief 读取 consumer 的下一条消息（不推进游标）。没有新消息返回 false。
  ///
  /// @param topic [in] topic 名。
  /// @param consumer [in] 消费者名（游标键的一部分）。
  /// @param msg [out] 非空。成功时写入 value/topic/offset；失败时保持原值。
  /// @return true 表示取到消息；false 表示暂无新消息或出错（用 ok() 区分）。
  ///         消费后**必须** Ack 才会推进游标（at-least-once）。
  bool Consume(std::string_view topic, std::string_view consumer,
               QueueMessage* msg);

  /// @brief 确认已处理到 offset（含）：游标推进到 offset + 1，不会回退。
  ///
  /// @param topic [in] topic 名。
  /// @param consumer [in] 消费者名。
  /// @param offset [in] 已处理到的 offset（含）；小于当前游标时 no-op。
  /// @return true 表示游标已推进；false 表示失败，原因见 LastError()。
  bool Ack(std::string_view topic, std::string_view consumer,
           std::uint64_t offset);

  /// @brief 直接设置 consumer 的游标（重放/跳过/重置到 0）。
  ///
  /// @param topic [in] topic 名。
  /// @param consumer [in] 消费者名。
  /// @param offset [in] 目标下一条待投递位置；> Head 时下次 Consume 返回 false。
  /// @return true 表示已写入；false 表示失败，原因见 LastError()。
  bool Seek(std::string_view topic, std::string_view consumer,
            std::uint64_t offset);

  /// @brief consumer 的下一条待投递位置（游标）。不存在时返回 0。
  ///
  /// @param topic [in] topic 名。
  /// @param consumer [in] 消费者名。
  /// @return 游标 offset；未知 consumer 返回 0（与「从头消费」不可区分）。
  std::uint64_t Cursor(std::string_view topic, std::string_view consumer);

  /// @brief topic 的下一个 offset（即已追加条数）。
  ///
  /// @param topic [in] topic 名。
  /// @return 下一条消息将使用的 offset；未知 topic 返回 0。
  std::uint64_t Head(std::string_view topic);

  /// @brief 待持久化游标写入 KV（一次 WriteBatch，原子）。
  ///
  /// @return true 表示全部写入成功；false 表示失败（游标可能部分/全部未写），
  ///         原因见 LastError()。
  bool FlushCursors();

  /// @brief 把日志与游标都落到磁盘（fdatasync + FlushCursors）。
  ///
  /// @return true 表示已落盘；false 表示失败，原因见 LastError()。
  bool Sync();

  /// @brief 运行期统计快照。
  ///
  /// @return QueueStats 值副本（计数器单调递增）。
  QueueStats GetStats() const;
  /// @brief 统计的可读文本（`key=value` 每行）。
  ///
  /// @return 统计文本；用于日志/测试断言，不保证格式稳定。
  std::string StatsString() const;

  // 诊断：最近一次错误 / 配置 / topic 列表 / 段数。
  /// @brief 最近一次操作是否成功。
  ///
  /// @return true 表示无错误；false 表示有失败，详情见 LastError()。
  bool ok() const;
  /// @brief 最近一次失败的错误文本。
  ///
  /// @return 错误文本常量引用（生命周期同本对象）；从未失败时为空串。
  const std::string& LastError() const;
  /// @brief 打开时使用的配置。
  ///
  /// @return QueueOptions 常量引用；生命周期同本对象。
  const QueueOptions& options() const;
  /// @brief 当前 topic 列表。
  ///
  /// @return topic 名数组（顺序不保证稳定）；只读快照。
  std::vector<std::string> Topics() const;
  /// @brief 当前日志段数。
  ///
  /// @return 段文件个数（含当前写入段），范围 [0, 已滚动段数+1]。
  std::size_t SegmentCount() const;

  /// @brief 日志层直接读取（诊断/冷读复用）：第 seq 条原始记录。
  ///
  /// @param seq [in] 全局日志序号（从 0 开始）。
  /// @param out [out] 非空。成功时写入原始记录内容；失败时保持原值。
  /// @return true 表示读到；false 表示越界/IO 错误，原因见 LastError()。
  bool ReadRaw(std::uint64_t seq, std::string* out);

 private:
  class Impl;
  explicit Queue(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_QUEUE_HPP
