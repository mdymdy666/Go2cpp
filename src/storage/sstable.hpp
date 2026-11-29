// Copyright 2026 Go2Cpp Authors. All rights reserved.
// SSTable：不可变有序文件（数据块 + 块索引 + Bloom + footer）。
//
// 与 LevelDB 的差异（性能取向）：
//   * 块内加 offset 数组，二分查找（LevelDB 用 restart 点 + 线性扫描）；
//   * 索引块同样带 offset 数组，二分定位数据块；
//   * 读路径默认 mmap（零拷贝，无 read()/memcpy），Get 只做两次二分；
//   * 不做前缀压缩：短 key 上省下的解码分支比省下的磁盘字节更值钱。
//
// 文件布局：
//   [data block 0] ... [data block N-1] [bloom] [index] [footer]
//
// 数据块：
//   [count:u32][offsets_start:u32] + entries + offsets[count]（u32，相对块首）
//   条目：[klen:varint][key][vlen:varint][type:u8][value]
//
// 索引块：与数据块同布局，条目为
//   [klen:varint][last_key][offset:varint][size:varint]
//
// footer（48B）：magic(8) index_off(8) index_size(8) bloom_off(8)
//                bloom_size(8) num_entries(8)

#ifndef GO2CPP_STORAGE_SSTABLE_HPP
#define GO2CPP_STORAGE_SSTABLE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "format.hpp"
#include "go2cpp/storage/kv.hpp"

namespace go2cpp {
namespace storage {

struct Options;

// 块构建器：攒条目直到超过目标块大小。
class BlockBuilder {
 public:
  explicit BlockBuilder(std::size_t block_size);

  void Add(std::string_view key, internal::ValueType type,
           std::string_view value);
  bool Empty() const { return offsets_.empty(); }
  std::size_t EstimatedSize() const;  // 含 offsets 数组
  std::string Finish() const;
  std::string_view last_key() const { return last_key_; }
  void Reset();

 private:
  std::size_t block_size_;
  std::string entries_;
  std::vector<std::uint32_t> offsets_;
  std::string last_key_;
};

// 构建一个 SSTable 文件（先写 <path>.tmp，Finish 时 fsync + rename）。
class SSTableBuilder {
 public:
  // logical_seq：段的逻辑新旧（越大越新）。文件号只是物理名，compaction
  // 输出段的文件号最大但逻辑位置不一定最新，重开恢复必须按本序号排。
  SSTableBuilder(const Options& options, std::string path,
                 std::uint64_t logical_seq = 0);
  ~SSTableBuilder();

  SSTableBuilder(const SSTableBuilder&) = delete;
  SSTableBuilder& operator=(const SSTableBuilder&) = delete;

  bool Open();
  // 调用方保证 key 递增。
  bool Add(std::string_view key, internal::ValueType type,
           std::string_view value);
  bool Finish();

  std::uint64_t file_size() const { return file_size_; }
  std::uint64_t num_entries() const { return num_entries_; }
  const std::string& path() const { return path_; }

 private:
  bool FlushBlock();
  bool WriteRaw(const void* data, std::size_t n);
  bool FlushOut();

  Options options_;  // 值拷贝：builder 生命周期可能长于调用方临时对象
  std::string path_;
  std::string tmp_path_;
  int fd_ = -1;
  std::string out_;
  BlockBuilder block_;
  std::vector<std::string> index_keys_;
  std::vector<std::uint64_t> index_offsets_;
  std::vector<std::uint64_t> index_sizes_;
  std::vector<std::uint32_t> key_hashes_;
  std::uint64_t file_size_ = 0;
  std::uint64_t num_entries_ = 0;
  std::uint64_t logical_seq_ = 0;
  bool finished_ = false;
};

// 只读 SSTable（mmap；Windows 无 mmap，回退 pread）。
class SSTable {
 public:
  static std::unique_ptr<SSTable> Open(const std::string& path,
                                       const Options& options);
  ~SSTable();

  SSTable(const SSTable&) = delete;
  SSTable& operator=(const SSTable&) = delete;

  internal::Lookup Get(std::string_view key, std::string* value) const;

  // 顺序扫描（迭代器/Compaction 用）。
  void ForEach(const std::function<void(std::string_view, internal::ValueType,
                                        std::string_view)>& fn) const;

  std::uint64_t num_entries() const { return num_entries_; }
  std::uint64_t file_size() const { return size_; }
  // 段持久化的逻辑序号（0 = 旧格式，调用方回退到文件号）。
  std::uint64_t logical_seq() const { return logical_seq_; }
  const std::string& path() const { return path_; }

  /**
   * @brief 标记「最后一个读者关闭后删除文件」（Windows 兼容的延迟删除）。
   *
   * ## 为什么需要
   * Compaction 完成后旧段不再被新快照引用，但**可能仍有读者持有它**。
   * POSIX 允许 `unlink` 一个已打开的文件（inode 由 fd/mmap 引用保活），
   * 所以 `kv.cpp` 在 POSIX 上立即删；Windows 的 `DeleteFileW` 对打开中的
   * 文件返回 `ERROR_ACCESS_DENIED`，**不能**在打开时删。这里把删除推迟到
   * `~SSTable()`：先关闭句柄/解除映射，再删文件。
   *
   * ## 语义差异（WindowsCantDo）
   * - POSIX：调用方可以直接 `unlink`（立即释放目录项，磁盘空间在最后一个
   *   读者释放后回收）；
   * - Windows：必须走本接口，删除时机取决于最后一个 `shared_ptr` 释放，
   *   期间目录项与磁盘空间都还在。这是平台能力缺失，不是可以静默跳过的
   *   优化——调用方必须知道 Windows 上旧段可能滞留。
   *
   * ## 并发/失败语义
   * - 调用约束：任意线程，但**必须在发布新快照之后**调用（否则新读者仍可能
   *   拿到旧表）；重复调用幂等；
   * - 失败语义：析构中的删除失败被忽略（文件残留只多占盘，不会读到旧数据：
   *   新快照已不引用它）；
   * - 不变量：返回后不再有**新**读者能打开该文件（调用方负责先摘除引用）。
   */
  void MarkForDeletionOnClose() { delete_on_close_ = true; }

  /// @brief 是否已标记「关闭后删除」（测试/诊断用）。
  bool delete_on_close() const { return delete_on_close_; }
  bool MayContain(std::string_view key) const;
  // 复用调用方算好的哈希（多段查询时省掉重复的 Hash32）。
  bool MayContain(std::string_view key, std::uint32_t hash) const;

 private:
  friend class SSTableIterator;
  SSTable() = default;

  struct BlockRef {
    const char* data;
    std::uint32_t size;
  };
  // 返回 [lo, count) 中第一个 last_key >= key 的块下标；没有则返回 count。
  std::size_t FindBlock(std::string_view key) const;
  BlockRef GetBlock(std::size_t idx) const;
  // 顺序扫描预取：[from_block, from_block+16) 的字节窗口调用
  // madvise(MADV_WILLNEED)（页对齐；非 mmap/Windows 为空操作）。
  void PrefetchWindow(std::size_t from_block) const;

  std::string path_;
  int fd_ = -1;
  const char* data_ = nullptr;
  std::size_t size_ = 0;
  bool mapped_ = false;
  bool prefetch_ = false;  ///< Options::scan_prefetch 且 mmap 成功时为 true。
  std::string heap_buf_;
  const char* index_ = nullptr;
  std::size_t index_size_ = 0;
  const char* bloom_ = nullptr;
  std::size_t bloom_size_ = 0;
  std::uint64_t num_entries_ = 0;
  std::uint64_t logical_seq_ = 0;
  bool delete_on_close_ = false;  ///< 关闭后删除（Windows 延迟删除，见上）。
};

// 顺序迭代一个 SSTable（Compaction 的 k 路归并输入）。
class SSTableIterator {
 public:
  explicit SSTableIterator(const SSTable& table);
  ~SSTableIterator();

  bool Valid() const { return valid_; }
  std::string_view key() const { return key_; }
  std::string_view value() const { return value_; }
  internal::ValueType type() const { return type_; }
  void Next();

 private:
  bool LoadEntry();
  bool NextBlock();

  const SSTable& table_;
  std::size_t block_idx_ = 0;
  std::size_t entry_idx_ = 0;
  std::size_t block_entries_ = 0;
  const char* block_ = nullptr;
  const char* block_end_ = nullptr;
  const char* offsets_ = nullptr;
  std::string_view key_;
  std::string_view value_;
  internal::ValueType type_ = internal::ValueType::kValue;
  bool valid_ = false;
};

}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_SSTABLE_HPP
