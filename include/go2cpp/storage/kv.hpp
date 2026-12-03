// Copyright 2026 Go2Cpp Authors. All rights reserved.
// 自研 KV 存储引擎：零依赖、嵌入式、单进程多线程。
//
// 设计目标（参考 LevelDB，但刻意砍掉多版本/快照/多级 Compaction）：
//   * 写路径：WriteBatch -> WAL（批量追加 + group commit）-> MemTable
//   * 读路径：MemTable（无锁）-> immutable MemTable -> SSTable（mmap）
//   * 落盘：MemTable 满即刷成 SSTable；SSTable 数量超限时合并最旧的若干段
//
// 线程模型：任意线程可并发 Get；Put/Delete/Write 之间通过内部写锁串行，
// 读路径不持锁（槽位原子发布 + epoch 延迟回收，见 src/storage/kv.cpp）。

#ifndef GO2CPP_STORAGE_KV_HPP
#define GO2CPP_STORAGE_KV_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include "go2cpp/sync.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace go2cpp {
namespace storage {

// 打开参数。默认值面向「小 value、高吞吐」的嵌入式负载。
struct Options {
  // MemTable 数据预算（Arena 字节数）。超过后触发一次刷盘。
  std::size_t memtable_size = 8u << 20;
  // SSTable 数据块目标大小；单条记录超过该值时块会自然变长。
  // 4KB：块内顺序扫描（有序，可提前退出）比 16KB 块的二分更快——后者
  // 每次比较都跳到新的 cache line（实测 1e7 读 1915ns vs 4KB 的 ~700ns）。
  std::size_t block_size = 4096;
  // Compaction 一次合并的段数（N 路）：在连续 N 段窗口里挑「大小最接近」
  // 的窗口合并（见 kv.cpp MaybeCompactLocked）。0/1 按 2 处理，大于当前段数
  // 时合并全部段。默认 2：每段只在遇到同量级邻居时重写，写放大 O(log N)。
  std::size_t sstables_per_compaction = 2;
  // SSTable 段数超过该值时触发一次合并。段数决定每次 Get 的 Bloom 检查
  // 次数与写放大：2 段读最快但 compaction 太频繁（Put 慢 2x），取 4 折中。
  std::size_t max_sstables = 4;
  // WAL 用户态缓冲，攒满后一次 write() 落盘（而不是每条记录一次）。
  std::size_t write_buffer_size = 1u << 20;
  // 每个 key 分配的 Bloom 位数；0 表示关闭 Bloom。
  int bloom_bits_per_key = 10;
  // true：每次 Write 返回前 fdatasync（崩溃不丢已确认写）；
  // false：由内核回写，崩溃可能丢最后一段，但吞吐高一个数量级。
  bool sync_writes = false;
  // true：SSTable 用 mmap 读取（零拷贝）；false：pread 读取。
  bool use_mmap = true;
  // true：SSTable 顺序扫描时对下一窗口调用 madvise(MADV_WILLNEED)
  // （仅 mmap 读路径；Windows/堆缓冲为空操作）。关闭可做同窗口 A/B。
  bool scan_prefetch = true;
  // 目录不存在时创建。
  bool create_if_missing = true;
  // 目录已存在且非空时报错。
  bool error_if_exists = false;
  // WAL 中某个 batch 自身格式损坏（count/变长字段越界）时的恢复策略。
  //
  // false（默认，严格）：Open 返回 nullptr——坏批意味着「已确认写」可能
  //   丢失，必须由调用方显式选择容错，避免在不知情时静默丢数据。
  // true（容错）：跳过损坏批**及其所在 WAL 文件的剩余记录**（损坏点之后
  //   无法再保证前缀语义），Open 仍成功；已应用的记录数见
  //   Stats::recover_records，被丢弃的批数见 Stats::recover_corrupt_batches。
  //   注意：损坏批本身不会半应用（恢复期先整批校验结构，再写 MemTable）。
  bool tolerate_corrupt_wal = false;
  // true：打开时把无法解析的 SSTable 重命名为 `<name>.corrupt` 并告警，其余
  // 段继续加载（单段损坏不再等于整库不可用）。默认 false = fail-fast：自动
  // 跳过损坏段会让用户在不知情时丢数据，必须显式 opt-in 用于灾难恢复。
  bool repair_corrupt_sstables = false;
};

// 原子批。序列化格式与 LevelDB WriteBatch 同构（count + 变长记录），
// 但去掉 sequence number（本引擎单版本）。
class WriteBatch {
 public:
  /// @brief 构造空批（count=0，repr 为空）。
  WriteBatch();
  /// @brief 析构：释放序列化缓冲。
  ~WriteBatch();

  /// @brief 追加一条 Put 到批（只序列化，不立即写库）。
  ///
  /// @param key [in] 键；立即拷贝进批。
  /// @param value [in] 值；立即拷贝进批。
  void Put(std::string_view key, std::string_view value);
  /// @brief 追加一条 Delete 到批。
  ///
  /// @param key [in] 键；立即拷贝进批。
  void Delete(std::string_view key);
  /// @brief 清空批内容（count 归零，缓冲保留容量）。
  void Clear();
  /// @brief 把 `other` 的记录整体追加到本批末尾（顺序：本批原有 → other）。
  ///
  /// @param other [in] 源批；与 `*this` 是同一对象时为空操作。
  /// @note 只拼接序列化缓冲并累加 count，不检查重复 key；WAL 按追加顺序应用。
  void Append(const WriteBatch& other);

  /// @brief 批内记录条数（Put + Delete）。
  ///
  /// @return 条数；空批为 0。
  std::size_t Count() const { return count_; }
  /// @brief 序列化数据大小（字节，近似值）。
  ///
  /// @return repr_ 的字节数；用于估算 WAL 追加量。
  std::size_t ApproximateSize() const { return repr_.size(); }
  /// @brief 批是否为空。
  ///
  /// @return true 表示没有记录（Write 空批等价于 no-op）。
  bool Empty() const { return count_ == 0; }

  /// @brief 内部序列化数据（KV::Write 使用）。
  ///
  /// @return 序列化缓冲的常量引用；生命周期同本对象，调用方**不要**修改。
  const std::string& Data() const { return repr_; }

 private:
  friend class KV;
  std::string repr_;
  std::size_t count_ = 0;
};

// 有序迭代器。key()/value() 返回的视图在下一次 Next()/Seek() 之前有效。
class Iterator {
 public:
  /// @brief 虚析构：释放底层快照资源（不触碰 KV）。
  virtual ~Iterator() = default;

  /// @brief 当前位置是否有效。
  ///
  /// @return true 表示可读 key()/value()；false 表示已越界（遍历结束）。
  virtual bool Valid() const = 0;
  /// @brief 当前 key。
  ///
  /// @return 借用视图，在下一次 Next()/Seek() 或迭代器析构前有效；调用方
  ///         **不要**保存跨迭代步骤的视图。
  virtual std::string_view key() const = 0;
  /// @brief 当前 value。
  ///
  /// @return 借用视图，生命周期同 key()。
  virtual std::string_view value() const = 0;
  /// @brief 前进到下一个 key（有序）；已越界时 no-op。
  virtual void Next() = 0;
  /// @brief 定位到第一个 >= target 的 key；没有则 Valid() 为 false。
  ///
  /// @param target [in] 目标 key（借用视图，调用期间有效即可）。
  virtual void Seek(std::string_view target) = 0;
  /// @brief 定位到最小 key；空表时 Valid() 为 false。
  virtual void SeekToFirst() = 0;
  /// @brief 定位到最大 key；空表时 Valid() 为 false。
  virtual void SeekToLast() = 0;
};

// 运行期统计（快照语义：GetStats() 拷贝一份）。
struct Stats {
  std::uint64_t puts = 0;
  std::uint64_t gets = 0;
  std::uint64_t hits = 0;
  std::uint64_t deletes = 0;
  std::uint64_t write_batches = 0;
  std::uint64_t wal_records = 0;
  std::uint64_t wal_bytes = 0;
  std::uint64_t wal_syncs = 0;
  // 被其它 leader 的组提交覆盖、自身未发起 fdatasync 的写次数。
  std::uint64_t wal_sync_coalesced = 0;
  std::uint64_t memtable_flushes = 0;
  std::uint64_t compactions = 0;
  std::uint64_t memtable_hits = 0;
  std::uint64_t immutable_hits = 0;
  std::uint64_t sstable_hits = 0;
  std::uint64_t bloom_negatives = 0;
  std::uint64_t bytes_read = 0;
  std::uint64_t bytes_written = 0;
  std::uint64_t recover_records = 0;
  std::uint64_t recover_bytes = 0;
  // 恢复期因结构损坏被丢弃的 WAL batch 数（仅 tolerate_corrupt_wal=true 时非 0）。
  std::uint64_t recover_corrupt_batches = 0;
  std::uint64_t memtable_bytes = 0;
  std::uint64_t sstable_count = 0;
  std::uint64_t immutable_count = 0;
};

// 嵌入式 KV 引擎。
//
//   auto db = KV::Open("/tmp/db");
//   db->Put("k", "v");
//   std::string v;
//   db->Get("k", &v);
//   db->Delete("k");
//   auto it = db->NewIterator();
//
// 失败时返回 false，具体原因见 LastError()。
class KV {
 public:
  /// @brief 打开（不存在则创建）数据库目录。
  ///
  /// @param path [in] 数据库目录路径；空串非法。
  /// @param options [in] 引擎参数（MemTable/WAL/Compaction 等）；默认值面向
  ///        小 value 高吞吐负载。
  /// @return 成功返回实例；失败返回 nullptr（原因见 LastError()）——调用方
  ///         **必须**判空，不要解引用。
  static std::unique_ptr<KV> Open(const std::string& path,
                                  const Options& options = Options());
  /// @brief 析构：等价于 Close()（Flush + WAL fsync + 释放文件）。
  ~KV();

  /// @brief 生命周期令牌：把「存活判定 + 解引用」原子化的共享对象。
  ///
  /// ## 为什么需要
  /// 只靠 live_flag() 的原子布尔仍有 TOCTOU：Watcher 线程读到 true 后、
  /// 解引用 KV* 前，另一线程可能已完成 ~KV。这里用一把共享互斥锁把
  /// 「查存活 + 使用 KV」放进同一临界区；~KV 置 live=false 前必须先拿
  /// 同一把锁，因此持锁判定为 true 时 impl_ 一定尚未释放。
  ///
  /// ## 用法（Watcher 等外部组件）
  /// @code
  /// std::lock_guard<go2cpp::sync::Mutex> lk(token->mu);
  /// if (!token->alive) return false;   // 判定与下面的使用同一临界区
  /// kv->Write(batch);
  /// @endcode
  ///
  /// @note 同一时刻只允许 1 个持有者（go2cpp::sync::Mutex，非递归）。
  struct LifetimeToken {
    go2cpp::sync::Mutex mu;   ///< 保护 alive 与「持有期间的 KV 使用」。
    bool alive = true;  ///< KV 析构开始后为 false；受 mu 保护。
  };
  /// @brief 取得生命周期令牌（与 ~KV 互斥的共享对象）。
  ///
  /// @return 共享令牌；KV 存活期间非空，析构后仍可安全持有（对象由
  ///         shared_ptr 保活，只读 false）。
  std::shared_ptr<LifetimeToken> lifetime_token() const { return lifetime_; }

  /// @brief 存活令牌（Watcher 持有 weak 引用，KV 析构后置 false）。
  ///
  /// @return 共享原子令牌；KV 存活期间为 true，析构时置 false。调用方**不要**
  ///         写它，只读或转成 weak_ptr。
  /// @details `Watcher::Open(KV*)` 只能拿到裸指针；KV 先于 Watcher 析构时，
  /// Watcher 的 Sync/Close/回调会解引用悬垂指针（A4 kv 第 3 轮 P2）。
  /// 用共享的原子令牌把「KV 是否还活着」变成可查询状态，不改 Watcher 的
  /// 公开 API（`Open(KV*)` 签名保留）。
  std::shared_ptr<std::atomic<bool>> alive_flag() const { return alive_flag_; }

  /// @brief 禁止拷贝：引擎独占目录锁与 WAL 文件。
  KV(const KV&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  KV& operator=(const KV&) = delete;

  /// @brief 写入/覆盖一个 key（写 WAL + MemTable，不等待刷盘）。
  ///
  /// @param key [in] 键；空 key 合法但会与其它空 key 冲突。
  /// @param value [in] 值；立即被拷贝进 WAL/MemTable，调用后即可释放。
  /// @return true 表示已进入写路径；false 表示失败（磁盘/关闭等），原因见
  ///         LastError()——调用方**不要**把 false 当「稍后重试同一个 key」。
  bool Put(std::string_view key, std::string_view value);
  /// @brief 读取一个 key。
  ///
  /// @param key [in] 键。
  /// @param value [out] 可空。非空时命中写入值；未命中/失败时保持原值。
  /// @return true 表示命中；false 表示未命中或失败（用 ok()/LastError() 区分）。
  bool Get(std::string_view key, std::string* value) const;
  /// @brief 删除一个 key（写 tombstone，空间在 Compaction 时回收）。
  ///
  /// @param key [in] 键；删除不存在的 key 视为成功。
  /// @return true 表示已删除；false 表示失败，原因见 LastError()。
  bool Delete(std::string_view key);

  /// @brief 原子批：要么全部可见，要么全不可见（WAL 单条记录 + 内存一次应用）。
  ///
  /// @param batch [in] 已构造的批；只在调用期间借用，不保存引用。
  /// @return true 表示整批已提交；false 表示失败（整批不可见），原因见 LastError()。
  bool Write(const WriteBatch& batch);

  /// @brief 快照式有序迭代器（当前 MemTable + immutable + SSTable 的并集）。
  ///
  /// 惰性 k 路归并：构造时只复制 MemTable/immutable 的条目（受
  /// memtable_size 预算约束）并持有 SSTable 的 shared_ptr，**不**物化全部
  /// 键值；内存为 O(MemTable 预算 + 段数)，与库总大小无关。代价是
  /// Seek/SeekToLast 对每个 SSTable 是线性扫描（内存仍恒定）。
  ///
  /// @return 新迭代器；已关闭时返回 nullptr。迭代器持有 SSTable 的
  ///         shared_ptr，可在 KV 关闭后继续读到构造时刻的快照。
  std::unique_ptr<Iterator> NewIterator();

  /// @brief 刷盘：把当前 MemTable 落成 SSTable，并切换新 WAL。
  void Flush();

  /// @brief 关闭：Flush + WAL fsync + 释放文件。幂等。
  void Close();

  /// @brief 最近一次操作是否成功。
  ///
  /// @return true 表示无错误；false 表示有失败，详情见 LastError()。
  bool ok() const;
  // 返回**值**：last_error_ 会被其他线程的失败路径改写，返回引用会让
  // 调用方在锁释放后读到已重新分配的字符串（UAF）。
  /// @brief 最近一次失败的错误文本。
  ///
  /// @return 错误文本**副本**（可安全跨线程保存）；从未失败时为空串。
  std::string LastError() const;
  /// @brief 运行期统计快照。
  ///
  /// @return Stats 值副本（计数器单调递增）；调用方可在任意线程读取。
  Stats GetStats() const;
  /// @brief 运行期统计的可读文本（`key=value` 每行一项）。
  ///
  /// @return 统计文本；用于日志/测试断言，不保证格式稳定。
  std::string StatsString() const;

  /// @brief 仅测试/诊断用：当前目录下的文件列表。
  ///
  /// @return 文件名数组（不含父目录）；顺序不保证稳定。
  std::vector<std::string> Files() const;

 private:
  class Impl;
  explicit KV(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
  std::shared_ptr<std::atomic<bool>> alive_flag_ =
      std::make_shared<std::atomic<bool>>(true);
  // 与 alive_flag_ 并行存在的强令牌：Watcher 用它在锁内完成「判定+使用」，
  // 消除 ~KV 与 Watcher 写路径的 TOCTOU（alive_flag_ 保留给无锁快查）。
  std::shared_ptr<LifetimeToken> lifetime_ = std::make_shared<LifetimeToken>();
};

}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_KV_HPP
