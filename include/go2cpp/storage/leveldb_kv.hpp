// Copyright 2026 Go2Cpp Authors. All rights reserved.
// 官方 LevelDB（1.23.x）C++ 包装层，接口形状对齐 include/go2cpp/storage/kv.hpp。
//
// **定位：opt-in 对照后端，不是生产默认路径。** 默认/生产存储是自研的
// `include/go2cpp/storage/kv.hpp`；本后端由 `GO2CPP_WITH_LEVELDB`（默认 OFF）
// 显式打开，当前仓库里唯一使用方是 `tests/storage/test_leveldb_kv.cpp`
// （含对拍、边界、kill -9 与 1e7/1e8 压测），没有任何生产代码在运行时切换到它。
//
// 为什么还保留：自研 KV 的块索引 / SSTable 元数据随数据量增长，1e8 级数据的
// RSS 不可控；LevelDB 用固定容量的 block cache + L0-L6 多级 compaction，RSS
// 有界（1e8 实测见 docs/modules/storage-leveldb.md）。这份「RSS 有界」是
// **该后端自身**的实测结论，说明它具备作为可选后端的资格，**不代表**生产
// 已切换。两套实现保留对照，头文件可在同一个 TU 内共存，便于逐操作对拍。
//
// 语义差异（使用前必读）：
//   * Flush() = CompactRange(nullptr, nullptr)：刷 memtable + 全层 compaction，
//     比自研的「只刷 memtable」重一个量级；写路径上不要频繁调用。
//   * WriteBatch 的序列化格式与 LevelDB 同构（12B header + 变长记录），
//     Data() 可直接解析；sequence 字段由 DB::Write 在提交时分配。
//   * Stats 中 LevelDB 不暴露的计数（wal_* / memtable_flushes / compactions 等）
//     恒为 0；memtable_bytes 取 "approximate-memory-usage"（含 memtable 与
//     block cache 的估算值），语义与自研同名统计不同。
//   * Iterator 必须在 DB 关闭前销毁（LevelDB 原生约束）；key()/value() 返回的
//     视图在下一次 Next()/Seek() 之前有效。
//
// 用法：
//   auto db = go2cpp::storage::ldb::DB::Open("/tmp/db");
//   if (!db) { std::fprintf(stderr, "%s\n", DB::LastOpenError().c_str()); }
//   db->Put("k", "v");
//   std::string v;
//   db->Get("k", &v);
//   auto it = db->NewIterator();
//   for (; it->Valid(); it->Next()) { it->Key(); it->Value(); }

#ifndef GO2CPP_STORAGE_LEVELDB_KV_HPP
#define GO2CPP_STORAGE_LEVELDB_KV_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 前置声明：公开头文件不引入 leveldb 的宏与类型，避免污染使用方。
// 定义（leveldb/db.h 等）只在 src/storage/leveldb_kv.cpp 内出现。
namespace leveldb {
class DB;
class Iterator;
class Cache;
class FilterPolicy;
}  // namespace leveldb

namespace go2cpp {
namespace storage {
namespace ldb {

// 实现细节（定义在 .cpp）：DB 与 Iterator 共享它（见 Iterator::owner_）。
// 这样即使 DB 包装对象先销毁，只要迭代器还活着，底层 leveldb::DB 就不会
// 被关闭；显式 Close() 后再析构迭代器则会跳过 delete，避免访问已释放的
// LevelDB 内部结构（宁可泄漏一个迭代器对象，也不崩溃）。
struct DbImpl;

// 打开参数。字段与 leveldb::Options 一一对应，默认值面向「小 value、高吞吐」
// 的嵌入式负载。
struct Options {
  // MemTable 预算：写满转 immutable，触发后台 compaction。
  std::size_t write_buffer_size = 4u << 20;
  // 单个 SSTable 文件上限。
  std::size_t max_file_size = 2u << 20;
  // SSTable 数据块大小。
  std::size_t block_size = 4096;
  // BlockCache（LRU）容量；0 表示关闭，完全依赖内核 page cache。
  // 这是 RSS 有界的关键：块内容与块索引都被这个上限约束。
  std::size_t block_cache_size = 8u << 20;
  // 每个 key 的 Bloom 位数；0 关闭。10 位约 1% 假阳性。
  int bloom_bits_per_key = 10;
  // 压缩开关。本机 libleveldb.a 未链接 snappy，true 会在写表时退化为
  // 不压缩（LevelDB 在压缩不可用时自动回退，不报错），保留开关对齐官方 API。
  bool compression = true;
  bool create_if_missing = true;
  bool error_if_exists = false;
  bool paranoid_checks = false;
  // 默认写策略：true 时每次写返回前 fdatasync（崩溃不丢已确认写）。
  bool sync_writes = false;
  // 默认读策略。
  bool verify_checksums = false;
  bool fill_cache = true;
  // 是否在包装层统计 ops（每次读写多一次 relaxed 原子加）。
  // 压测对比时关掉，让 LevelDB 侧开销最接近裸库。
  bool enable_stats = true;
};

// 单次写的策略（覆盖 Options::sync_writes）。
struct WriteOptions {
  bool sync = false;
};

// 单次读的策略（覆盖 Options::verify_checksums / fill_cache）。
struct ReadOptions {
  bool verify_checksums = false;
  bool fill_cache = true;
};

// 原子批。序列化格式与 leveldb::WriteBatch 相同：
//   fixed64 sequence + fixed32 count + 若干 { type(1) + varint32 len + key +
//   [varint32 len + value] }
// sequence 恒为 0：真正的序列号由 LevelDB 在 DB::Write 内部分配。
class WriteBatch {
 public:
  /// @brief 构造空批（count=0，repr 只有 header）。
  WriteBatch();
  /// @brief 析构：释放序列化缓冲。
  ~WriteBatch();

  /// @brief 追加一条 Put（只序列化，不写库）。
  ///
  /// @param key [in] 键；立即拷贝进批。
  /// @param value [in] 值；立即拷贝进批。
  void Put(std::string_view key, std::string_view value);
  /// @brief 追加一条 Delete。
  ///
  /// @param key [in] 键；立即拷贝进批。
  void Delete(std::string_view key);
  /// @brief 清空批内容（count 归零，缓冲保留容量）。
  void Clear();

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

  /// @brief 内部序列化数据（DB::Write 使用）。
  ///
  /// @return 序列化缓冲的常量引用；生命周期同本对象，调用方**不要**修改。
  const std::string& Data() const { return repr_; }

 private:
  friend class DB;

  void Append(char type, std::string_view key, std::string_view value);

  std::string repr_;
  std::size_t count_ = 0;
};

// 有序迭代器：leveldb::Iterator 的 Go 风格包装。
//   * Key()/Value() 与 kv.hpp 的 key()/value() 同义，二者都提供，便于两套
//     代码无差别切换；
//   * 视图在下一次 Next()/Prev()/Seek() 之前有效（零拷贝）。
class Iterator {
 public:
  /// @brief 析构：在 DB 仍存活时释放原生迭代器（显式 Close 后跳过 delete）。
  ~Iterator();

  /// @brief 禁止拷贝：迭代器独占原生快照。
  Iterator(const Iterator&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  Iterator& operator=(const Iterator&) = delete;

  /// @brief 当前位置是否有效。
  ///
  /// @return true 表示可读 Key()/Value()；false 表示越界或迭代出错。
  bool Valid() const;
  /// @brief 当前 key。
  ///
  /// @return 借用视图，仅在下一次 Next()/Prev()/Seek() 前有效。
  std::string_view Key() const;
  /// @brief 当前 value。
  ///
  /// @return 借用视图，生命周期同 Key()。
  std::string_view Value() const;
  /// @brief Key() 的别名（与 kv.hpp 的 key() 同义）。
  ///
  /// @return 同 Key()。
  std::string_view key() const { return Key(); }
  /// @brief Value() 的别名（与 kv.hpp 的 value() 同义）。
  ///
  /// @return 同 Value()。
  std::string_view value() const { return Value(); }

  /// @brief 前进到下一个 key；已越界时 no-op。
  void Next();
  /// @brief 后退到上一个 key；已越界时 no-op。
  void Prev();
  /// @brief 定位到第一个 >= target 的 key；没有则 Valid() 为 false。
  ///
  /// @param target [in] 目标 key（借用视图，调用期间有效即可）。
  void Seek(std::string_view target);
  /// @brief 定位到最小 key；空表时 Valid() 为 false。
  void SeekToFirst();
  /// @brief 定位到最大 key；空表时 Valid() 为 false。
  void SeekToLast();

  /// @brief 迭代是否发生错误（如磁盘读失败 / checksum 校验失败）。
  ///
  /// @return true 表示无错误；false 表示某次 Next/Seek 失败，详情见 LastError()。
  bool ok() const;
  /// @brief 最近一次迭代错误文本。
  ///
  /// @return 错误文本**副本**（可安全保存）；无错误时为空串。
  std::string LastError() const;

 private:
  friend class DB;

  Iterator(leveldb::Iterator* iter, std::shared_ptr<DbImpl> owner,
           std::shared_ptr<leveldb::DB> db);

  // 与 DB 共享实现对象（见文件内 DbImpl 的说明）。
  std::shared_ptr<DbImpl> owner_;
  // 保活底层 leveldb::DB：Close() 之后迭代器析构仍需要 DB 对象存活才能
  // delete 内部迭代器（P1-d：Close 与迭代器/读写不得竞争裸指针）。
  std::shared_ptr<leveldb::DB> db_;
  leveldb::Iterator* iter_ = nullptr;
};

// 运行期统计快照。字段与 storage::Stats 完全一致，便于对拍与统一报表；
// LevelDB 不暴露的项保持 0（见文件头说明）。
struct Stats {
  std::uint64_t puts = 0;
  std::uint64_t gets = 0;
  std::uint64_t hits = 0;
  std::uint64_t deletes = 0;
  std::uint64_t write_batches = 0;
  std::uint64_t wal_records = 0;
  std::uint64_t wal_bytes = 0;
  std::uint64_t wal_syncs = 0;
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
  std::uint64_t memtable_bytes = 0;
  std::uint64_t sstable_count = 0;
  std::uint64_t immutable_count = 0;
};

// 嵌入式 KV 引擎（LevelDB 后端）。
//
//   auto db = DB::Open("/tmp/db");
//   db->Put("k", "v");
//   std::string v;
//   db->Get("k", &v);
//   db->Delete("k");
//   auto it = db->NewIterator();
//
// 失败时返回 false，原因见 LastError()。Close() 之后除 ok()/LastError()
// 外的操作返回 false（不会崩溃）。
class DB {
 public:
  /// @brief 打开（不存在则创建）LevelDB 数据库目录。
  ///
  /// @param path [in] 数据库目录路径；空串非法。
  /// @param options [in] LevelDB 参数（MemTable/BlockCache/Bloom 等）。
  /// @return 成功返回实例；失败返回 nullptr（原因见 LastOpenError()）——调用方
  ///         **必须**判空。
  static std::unique_ptr<DB> Open(const std::string& path,
                                  const Options& options = Options());
  /// @brief 析构：若未关闭则 Close()。
  ~DB();

  /// @brief 禁止拷贝：连接独占目录锁与 block cache。
  DB(const DB&) = delete;
  /// @brief 禁止拷贝赋值：同拷贝构造。
  DB& operator=(const DB&) = delete;

  // ---- 写 ----
  /// @brief 写入/覆盖一个 key（使用默认写策略）。
  ///
  /// @param key [in] 键。
  /// @param value [in] 值；立即拷贝。
  /// @return true 表示写入成功；false 表示失败，原因见 LastError()。
  bool Put(std::string_view key, std::string_view value);
  /// @brief 写入/覆盖一个 key（单次写策略覆盖默认）。
  ///
  /// @param key [in] 键。
  /// @param value [in] 值；立即拷贝。
  /// @param write_options [in] 本次写策略（sync=true 时返回前 fdatasync）。
  /// @return true 表示成功；false 表示失败，原因见 LastError()。
  bool Put(std::string_view key, std::string_view value,
           const WriteOptions& write_options);
  /// @brief 删除一个 key（默认写策略）。
  ///
  /// @param key [in] 键；删除不存在的 key 视为成功。
  /// @return true 表示成功；false 表示失败，原因见 LastError()。
  bool Delete(std::string_view key);
  /// @brief 删除一个 key（单次写策略）。
  ///
  /// @param key [in] 键。
  /// @param write_options [in] 本次写策略。
  /// @return true 表示成功；false 表示失败，原因见 LastError()。
  bool Delete(std::string_view key, const WriteOptions& write_options);
  /// @brief 原子批：一次 WAL 记录 + 一次可见性切换。
  ///
  /// @param batch [in] 批；只在调用期间借用。
  /// @return true 表示整批提交；false 表示失败（整批不可见）。
  bool Write(const WriteBatch& batch);
  /// @brief 原子批（单次写策略覆盖默认）。
  ///
  /// @param batch [in] 批；只在调用期间借用。
  /// @param write_options [in] 本次写策略。
  /// @return true 表示整批提交；false 表示失败（整批不可见）。
  bool Write(const WriteBatch& batch, const WriteOptions& write_options);

  // ---- 读 ----
  /// @brief 读取一个 key（默认读策略）。
  ///
  /// @param key [in] 键。
  /// @param value [out] 可空。非空时命中写入值；未命中/失败时保持原值。
  /// @return true 表示命中；false 表示未命中或失败（用 ok()/LastError() 区分）。
  bool Get(std::string_view key, std::string* value) const;
  /// @brief 读取一个 key（单次读策略覆盖默认）。
  ///
  /// @param key [in] 键。
  /// @param value [out] 可空。非空时命中写入值；未命中/失败时保持原值。
  /// @param read_options [in] 本次读策略（校验和/fill_cache）。
  /// @return true 表示命中；false 表示未命中或失败。
  bool Get(std::string_view key, std::string* value,
           const ReadOptions& read_options) const;
  /// @brief 快照式有序迭代器（迭代开始时 LevelDB 分配的版本快照）。
  ///
  /// @return 新迭代器；**必须**在 DB 关闭前销毁（LevelDB 原生约束）。
  std::unique_ptr<Iterator> NewIterator();
  /// @brief 快照式有序迭代器（自定义读策略）。
  ///
  /// @param read_options [in] 本次迭代的读策略（校验和/fill_cache）。
  /// @return 新迭代器；必须在 DB 关闭前销毁。
  std::unique_ptr<Iterator> NewIterator(const ReadOptions& read_options);

  // ---- 生命周期 ----
  /// @brief 强制刷盘 + 全层 compaction（见文件头；比自研 KV 重一个量级）。
  void Flush();
  /// @brief 关闭：释放文件句柄与 block cache。之后 Put/Get 等返回 false。幂等。
  void Close();

  // ---- 诊断 ----
  /// @brief 最近一次操作是否成功。
  ///
  /// @return true 表示无错误；false 表示有失败，详情见 LastError()。
  bool ok() const;
  /// @brief 最近一次失败的错误文本。
  ///
  /// @return 错误文本**副本**（可安全跨线程保存）；从未失败时为空串。
  std::string LastError() const;
  /// @brief 运行期统计快照。
  ///
  /// @return Stats 值副本；LevelDB 不暴露的字段恒为 0（见文件头）。
  Stats GetStats() const;
  /// @brief 统计的可读文本（`key=value` 每行）。
  ///
  /// @return 统计文本；用于日志/测试断言，不保证格式稳定。
  std::string StatsString() const;
  /// @brief 当前数据库目录下的文件列表（诊断用）。
  ///
  /// @return 文件名数组（不含父目录）；顺序不保证稳定。
  std::vector<std::string> Files() const;

  /// @brief 最近一次 Open 失败原因（线程局部；Open 返回 nullptr 后用它定位）。
  ///
  /// @return 错误文本常量引用（线程局部存储）；跨线程读取会得到该线程自己的值。
  static const std::string& LastOpenError();

 private:
  DB();
  std::shared_ptr<DbImpl> impl_;
};

}  // namespace ldb
}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_LEVELDB_KV_HPP
