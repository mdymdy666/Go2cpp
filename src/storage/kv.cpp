// Copyright 2026 Go2Cpp Authors. All rights reserved.
// KV 引擎主体：写路径（WAL + MemTable + 刷盘 + 合并）、读路径（无锁）、
// 崩溃恢复、epoch 延迟回收、快照式迭代器。
//
// 读路径设计（性能关键）：
//   1. 先查 mutable MemTable —— 只做一次 atomic load，命中则完全不碰锁/
//      读者注册/epoch，热读开销 = 哈希 + 1 次 cache miss；
//   2. 未命中才进入慢路径：epoch Guard 保护下读 immutable + SSTable；
//   3. SSTable 读是 mmap 上的两次二分 + 一次 value memcpy，无 read() 系统调用。
//
// 写路径：一把写锁串行化 WAL 追加与内存更新；fsync 用 group commit 放到锁外，
// 并发 sync 写只付一次 fdatasync 的钱。刷盘/合并在写锁内完成（与 LevelDB 的
// 后台 compaction 不同，换来实现简单和读路径的强一致）。合并只挑「大小相近的
// 相邻段」：固定合并最旧两段会让最旧的大段被之后每个新段反复重写（1e7 条实测
// 17.7 GiB、写放大 36x、Put 16 万/s）。

#include "go2cpp/storage/kv.hpp"

#include "go2cpp/logging/log.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
// 注意：不用 <filesystem>——MinGW-w64 8.1 的 libstdc++ 在 -std=c++17 下
// fs_path.h 自身编译不过（缺 path::operator!=），导致本模块无法做 Windows
// 交叉语法检查。目录创建改用 mkdir(2) 递归（见 EnsureDirectory），语义等价。
#include <functional>
#include <memory>
#include <mutex>

#include "go2cpp/sync.hpp"
#include <queue>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <filesystem>
#include "go2cpp/platform/dirent_compat.hpp"  // ForEachDirEntry（std::filesystem）
#include <fcntl.h>
#include <sys/stat.h>
#include "go2cpp/platform/net_types.hpp"  // POSIX 头平台聚合点

#if defined(_WIN32)
#include <direct.h>  // _mkdir：POSIX mkdir 的 CRT 等价物
#endif

#include "format.hpp"
#include "memtable.hpp"
#include "sstable.hpp"
#include "wal.hpp"

namespace go2cpp {
namespace storage {

namespace {

// ---------------------------------------------------------------------------
// 工具
// ---------------------------------------------------------------------------

inline int Compare(std::string_view a, std::string_view b) {
  const std::size_t n = a.size() < b.size() ? a.size() : b.size();
  if (n > 0) {
    const int r = std::memcmp(a.data(), b.data(), n);
    if (r != 0) {
      return r;
    }
  }
  if (a.size() < b.size()) {
    return -1;
  }
  if (a.size() > b.size()) {
    return 1;
  }
  return 0;
}

std::string JoinPath(const std::string& dir, const std::string& name) {
  if (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) {
    return dir + name;
  }
  return dir + "/" + name;
}

/**
 * @brief 递归创建目录（`std::filesystem::create_directories` 的最小等价物）。
 *
 * @param path [in] 目标目录；空串返回 false。允许相对/绝对路径。
 * @return true = 已存在且是目录，或创建成功；false = 已存在但不是目录、
 *         或创建失败（权限/磁盘/父路径是文件）。调用方**必须**检查返回值，
 *         失败时目录不可用。
 *
 * ## 定位
 * `KV::Impl::Open()` 的唯一目录准备工作，等价原 `create_directories` +
 * `is_directory` 的语义。改用 `mkdir(2)` 是为了避开 MinGW 8.1 的
 * `<filesystem>` 头缺陷（见文件头注释）。
 *
 * ## 并发/失败语义
 * - 调用约束：单线程（Open 期间）；多线程同时建同一目录也安全（EEXIST 分支处理）；
 * - 失败语义：返回 false 时不留下半成品以外的副作用（最多创建了部分父目录）；
 * - 不变量：返回 true 时 `path` 一定是可访问目录。
 */
/// @brief POSIX 上把目录 fsync 一次；Windows 返回 true（无等价原语）。
[[maybe_unused]] bool SyncDirectoryPath(const std::string& dir) {
#if defined(_WIN32)
  (void)dir;
  return true;
#else
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  const int rc = ::fsync(fd);
  ::close(fd);
  return rc == 0;
#endif
}

bool EnsureDirectory(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  struct stat st;
  if (::stat(path.c_str(), &st) == 0) {
    return S_ISDIR(st.st_mode);
  }
  // 先递归创建父目录（`/a`、`.`、`..` 这类不需要额外创建父级）。
  const std::size_t slash = path.find_last_of('/');
  if (slash != std::string::npos && slash > 0) {
    const std::string parent = path.substr(0, slash);
    if (parent != "." && parent != "..") {
      (void)EnsureDirectory(parent);
    }
  }
#if defined(_WIN32)
  const int rc = ::_mkdir(path.c_str());
#else
  const int rc = ::mkdir(path.c_str(), 0755);
#endif
  if (rc == 0) {
    return true;
  }
  if (errno == EEXIST) {
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  }
  return false;
}

std::string FileName(std::uint64_t no, const char* ext) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%06llu.%s",
                static_cast<unsigned long long>(no), ext);
  return std::string(buf);
}

bool ParseFileName(const std::string& name, std::uint64_t* no,
                   std::string* ext) {
  const std::size_t dot = name.find('.');
  if (dot == std::string::npos || dot == 0) {
    return false;
  }
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < dot; ++i) {
    const char c = name[i];
    if (c < '0' || c > '9') {
      return false;
    }
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
    if (value > (1ull << 48)) {
      return false;
    }
  }
  *no = value;
  *ext = name.substr(dot + 1);
  return true;
}

// ---------------------------------------------------------------------------
// 分片计数器：读热路径按线程分片，避免多线程读同一个 cache line。
// ---------------------------------------------------------------------------

class Counters {
 public:
  enum Field : std::size_t {
    kPuts,
    kGets,
    kHits,
    kDeletes,
    kWriteBatches,
    kWalRecords,
    kWalBytes,
    kWalSyncs,
    kWalSyncCoalesced,
    kMemtableFlushes,
    kCompactions,
    kMemtableHits,
    kImmutableHits,
    kSstableHits,
    kBloomNegatives,
    kBytesRead,
    kBytesWritten,
    kRecoverRecords,
    kRecoverBytes,
    kRecoverCorruptBatches,
    kNumFields,
  };

  Counters() {
    for (std::size_t i = 0; i < kShards; ++i) {
      for (std::size_t j = 0; j < kNumFields; ++j) {
        shards_[i].v[j].store(0, std::memory_order_relaxed);
      }
    }
  }

  void Add(Field field, std::uint64_t n = 1) const {
    shards_[TlsShard()].v[field].fetch_add(n, std::memory_order_relaxed);
  }

  Stats Snapshot() const {
    Stats s;
    const std::uint64_t* sum = Sum();
    s.puts = sum[kPuts];
    s.gets = sum[kGets];
    s.hits = sum[kHits];
    s.deletes = sum[kDeletes];
    s.write_batches = sum[kWriteBatches];
    s.wal_records = sum[kWalRecords];
    s.wal_bytes = sum[kWalBytes];
    s.wal_syncs = sum[kWalSyncs];
    s.wal_sync_coalesced = sum[kWalSyncCoalesced];
    s.memtable_flushes = sum[kMemtableFlushes];
    s.compactions = sum[kCompactions];
    s.memtable_hits = sum[kMemtableHits];
    s.immutable_hits = sum[kImmutableHits];
    s.sstable_hits = sum[kSstableHits];
    s.bloom_negatives = sum[kBloomNegatives];
    s.bytes_read = sum[kBytesRead];
    s.bytes_written = sum[kBytesWritten];
    s.recover_records = sum[kRecoverRecords];
    s.recover_bytes = sum[kRecoverBytes];
    s.recover_corrupt_batches = sum[kRecoverCorruptBatches];
    return s;
  }

 private:
  static constexpr std::size_t kShards = 8;

  struct alignas(64) Shard {
    std::atomic<std::uint64_t> v[kNumFields];
  };

  static std::size_t TlsShard() {
    static std::atomic<std::size_t> next{0};
    thread_local std::size_t shard =
        next.fetch_add(1, std::memory_order_relaxed) % kShards;
    return shard;
  }

  const std::uint64_t* Sum() const {
    thread_local std::uint64_t sum[kNumFields];
    for (std::size_t i = 0; i < kNumFields; ++i) {
      std::uint64_t total = 0;
      for (std::size_t j = 0; j < kShards; ++j) {
        total += shards_[j].v[i].load(std::memory_order_relaxed);
      }
      sum[i] = total;
    }
    return sum;
  }

  mutable Shard shards_[kShards];
};

// ---------------------------------------------------------------------------
// Epoch / 延迟回收
//
// 读者在慢路径上注册一个「当前 epoch」到自己的槽位（每个线程独占一条
// cache line），退出时恢复。回收者推进 epoch 后扫描所有槽位，只要最小活跃
// epoch > 被回收对象的 retire_epoch，就说明所有可能持有该对象的读者都已退出。
// 读热路径不经过这里（只有 mutable 未命中才注册）。
// ---------------------------------------------------------------------------

class EpochManager {
 public:
  static constexpr std::uint64_t kIdle = 0;
  static constexpr std::size_t kMaxSlots = 128;

  struct alignas(64) Slot {
    std::atomic<std::uint64_t> value{kIdle};
  };

  class Guard {
   public:
    explicit Guard(EpochManager& m) : m_(m) {
      Slot* s = m_.AcquireSlot();
      if (s == nullptr) {
        // 槽位耗尽（>kMaxSlots 并发注册）：不注册，靠 Reclaim 的保守开关兜底。
        // 旧实现让超限线程共享 0 号槽，Guard 析构按 prev_ 回写会把别人的活跃
        // 标记清成 kIdle → Reclaim 提前回收 → heap-use-after-free。
        slot_ = nullptr;
        return;
      }
      prev_ = s->value.load(std::memory_order_relaxed);
      s->value.store(m_.epoch_.load(std::memory_order_acquire),
                     std::memory_order_release);
      slot_ = s;
    }
    ~Guard() {
      if (slot_ == nullptr) {
        m_.unregistered_.fetch_sub(1, std::memory_order_relaxed);
        return;
      }
      slot_->value.store(prev_, std::memory_order_release);
    }

    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    EpochManager& m_;
    Slot* slot_ = nullptr;
    std::uint64_t prev_ = kIdle;
  };

  static EpochManager& Global() {
    // 故意不析构：线程退出时 thread_local 槽还要写回自己的 value。
    static EpochManager* instance = new EpochManager();
    return *instance;
  }

  void Retire(std::function<void()> fn) {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    const std::uint64_t e = epoch_.load(std::memory_order_relaxed);
    epoch_.store(e + 1, std::memory_order_release);
    retired_.push_back({std::move(fn), e});
  }

  void Reclaim() {
    // 有未注册读者（槽位耗尽）时保守不回收：它们持有的对象可能仍在使用。
    if (unregistered_.load(std::memory_order_acquire) > 0) {
      return;
    }
    std::vector<Retired> free_now;
    {
      std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
      if (retired_.empty()) {
        return;
      }
      std::uint64_t min_active = UINT64_MAX;
      const std::uint32_t n =
          std::min(next_slot_.load(std::memory_order_relaxed),
                   static_cast<std::uint32_t>(kMaxSlots));
      for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint64_t v = slots_[i].value.load(std::memory_order_acquire);
        if (v != kIdle && v < min_active) {
          min_active = v;
        }
      }
      auto it = retired_.begin();
      while (it != retired_.end()) {
        if (it->epoch < min_active) {
          free_now.push_back(std::move(*it));
          it = retired_.erase(it);
        } else {
          ++it;
        }
      }
    }
    for (auto& r : free_now) {
      r.fn();
    }
  }

 private:
  struct Retired {
    std::function<void()> fn;
    std::uint64_t epoch;
  };

  EpochManager() = default;

  struct Tls {
    Slot* slot = nullptr;
    std::uint32_t index = 0;
    ~Tls() {
      if (slot != nullptr) {
        slot->value.store(kIdle, std::memory_order_release);
        // 归还槽索引：next_slot_ 不回退，不归还的话线程 churn 128 次后新线程
        // 永远 unregistered_，Reclaim 永久保守（P2-17 kv #1）。
        Global().ReleaseSlot(index);
      }
    }
  };

  static Tls& TlsRef() {
    static thread_local Tls* tls_slot = nullptr;
    if (tls_slot == nullptr) tls_slot = new (std::nothrow) Tls();
    Tls& tls = *tls_slot;
    return tls;
  }

  Slot* AcquireSlot() {
    Tls& tls = TlsRef();
    if (tls.slot != nullptr) {
      return tls.slot;
    }
    // 优先复用已归还的槽（线程 churn 后 next_slot_ 不回退，不复用会在 128 个
    // 线程后耗尽，新线程永久未注册 → Reclaim 永久保守）。
    std::uint32_t idx = kMaxSlots;
    {
      std::lock_guard<go2cpp::sync::Mutex> lk(free_mu_);
      if (!free_slots_.empty()) {
        idx = free_slots_.back();
        free_slots_.pop_back();
      }
    }
    if (idx == kMaxSlots) {
      idx = next_slot_.fetch_add(1, std::memory_order_relaxed);
      if (idx >= kMaxSlots) {
        // 超限返回 nullptr（未注册），由 Reclaim 的保守开关兜底。
        unregistered_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
      }
    }
    tls.slot = &slots_[idx];
    tls.index = idx;
    return tls.slot;
  }

  /// @brief 线程退出时归还槽索引（由 Tls 析构调用）。
  void ReleaseSlot(std::uint32_t index) {
    std::lock_guard<go2cpp::sync::Mutex> lk(free_mu_);
    if (free_slots_.size() < kMaxSlots) {
      free_slots_.push_back(index);
    }
  }

  std::atomic<std::uint64_t> epoch_{1};
  Slot slots_[kMaxSlots];
  std::atomic<std::uint32_t> next_slot_{1};  // 0 号槽不再被超限线程共享
  go2cpp::sync::Mutex free_mu_;                      ///< 保护 free_slots_（线程退出路径）。
  std::vector<std::uint32_t> free_slots_;   ///< 已归还的槽索引（复用优先）。
  /// 未注册读者数（槽位耗尽时 >0）：Reclaim 在非零时保守不回收。
  std::atomic<std::uint32_t> unregistered_{0};
  go2cpp::sync::Mutex mu_;
  std::vector<Retired> retired_;
};

// ---------------------------------------------------------------------------
// 快照：immutable MemTable + SSTable 列表（新 -> 旧）
// ---------------------------------------------------------------------------

struct Snapshot {
  std::vector<std::shared_ptr<MemTable>> immutables;
  std::vector<std::shared_ptr<SSTable>> sstables;
};

}  // namespace

// ---------------------------------------------------------------------------
// 流式归并迭代器（NEW；P1-c 修复）
//
// 旧实现把 MemTable + immutable + 全部 SSTable 复制进一个 vector<Item> 再
// 排序：每次 NewIterator 的时间/内存都是 O(全库)，1e6 键约数百 MB，大库
// 直接 OOM。新实现是 k 路归并：
//   * MemTable/immutable：构造时在写锁内复制（受 memtable_size 预算约束，
//     默认 8 MiB），排序后作为内存游标；
//   * SSTable：**零复制**，每个段只持一个 SSTableIterator + shared_ptr 保活，
//     归并时按块懒加载。
// 峰值内存 = O(MemTable 预算 + 段数)，与库总大小无关。代价：Seek/SeekToLast
// 对 SSTable 是线性扫描（内存仍恒定），见 kv.hpp 的接口注释。
// ---------------------------------------------------------------------------

// 一个有序归并输入。key()/value() 的视图在下一次 Next/Seek 前有效。
class MergeCursor {
 public:
  virtual ~MergeCursor() = default;
  virtual bool Valid() const = 0;
  virtual std::string_view key() const = 0;
  virtual std::string_view value() const = 0;
  virtual bool deleted() const = 0;
  virtual void Next() = 0;
  virtual void SeekToFirst() = 0;
  virtual void Seek(std::string_view target) = 0;
  virtual void SeekToLast() = 0;
  // Close() 时由 IteratorRegistry 调用：立即释放底层文件句柄/映射，
  // 让快照对象即使仍被迭代器引用也不再占用 SST 文件（Windows 下否则
  // remove_all 会因 00000N.sst 被打开而失败）。内存游标无资源可放。
  virtual void ReleaseFiles() {}
};

struct MemItem {
  std::string key;
  std::string value;
  bool deleted = false;
};

// MemTable / immutable 快照游标：数据已在构造时复制并排序。
class SortedMemCursor : public MergeCursor {
 public:
  explicit SortedMemCursor(std::vector<MemItem> items)
      : items_(std::move(items)) {}

  bool Valid() const override { return index_ < items_.size(); }
  std::string_view key() const override { return items_[index_].key; }
  std::string_view value() const override { return items_[index_].value; }
  bool deleted() const override { return items_[index_].deleted; }
  void Next() override {
    if (index_ < items_.size()) {
      ++index_;
    }
  }
  void SeekToFirst() override { index_ = 0; }
  void Seek(std::string_view target) override {
    index_ = static_cast<std::size_t>(
        std::lower_bound(items_.begin(), items_.end(), target,
                         [](const MemItem& item, std::string_view k) {
                           return Compare(item.key, k) < 0;
                         }) -
        items_.begin());
  }
  void SeekToLast() override {
    index_ = items_.empty() ? 0 : items_.size() - 1;
  }

 private:
  std::vector<MemItem> items_;
  std::size_t index_ = 0;
};

// SSTable 顺序游标：只持 shared_ptr<SSTable> + 一个块迭代器，不复制条目。
class SSTableCursor : public MergeCursor {
 public:
  explicit SSTableCursor(std::shared_ptr<SSTable> table)
      : table_(std::move(table)) {
    SeekToFirst();
  }

  bool Valid() const override {
    return !released_ && iter_ != nullptr && iter_->Valid();
  }
  std::string_view key() const override { return iter_->key(); }
  std::string_view value() const override { return iter_->value(); }
  bool deleted() const override {
    return iter_->type() == internal::ValueType::kDeletion;
  }
  void Next() override {
    if (iter_ != nullptr) {
      iter_->Next();
    }
  }
  void SeekToFirst() override {
    if (released_ || table_ == nullptr) {
      iter_.reset();
      return;
    }
    iter_ = std::make_unique<SSTableIterator>(*table_);
  }
  void Seek(std::string_view target) override {
    SeekToFirst();
    while (Valid() && Compare(key(), target) < 0) {
      Next();
    }
  }
  void SeekToLast() override {
    // SSTableIterator 没有反向定位：顺序扫到最后，再 Seek 回去。O(N) 时间、
    // O(1) 内存；只在显式 SeekToLast 时付这个代价。
    SeekToFirst();
    if (!Valid()) {
      return;
    }
    std::string last(key());
    while (Valid()) {
      last.assign(key());
      Next();
    }
    Seek(last);
  }

  void ReleaseFiles() override {
    released_ = true;
    iter_.reset();
    table_.reset();
  }

 private:
  std::shared_ptr<SSTable> table_;
  std::unique_ptr<SSTableIterator> iter_;
  bool released_ = false;
};

class IteratorRegistry;  // 定义在 MergingIterator 之后（需完整类型）。

class MergingIterator : public Iterator {
 public:
  MergingIterator(std::vector<std::unique_ptr<MergeCursor>> cursors,
                  std::shared_ptr<IteratorRegistry> registry);
  ~MergingIterator() override;

  bool Valid() const override { return valid_; }
  std::string_view key() const override { return key_; }
  std::string_view value() const override { return value_; }

  void Next() override {
    if (!valid_) {
      return;
    }
    if (at_last_) {
      // SeekToLast 之后 Next 越界（与 LevelDB 语义一致）。
      valid_ = false;
      key_.clear();
      value_.clear();
      return;
    }
    for (const std::size_t i : winners_) {
      cursors_[i]->Next();
    }
    Rebuild(false);
  }

  void Seek(std::string_view target) override {
    if (released_) {
      return;
    }
    at_last_ = false;
    for (auto& c : cursors_) {
      c->Seek(target);
    }
    Rebuild(false);
  }

  void SeekToFirst() override {
    if (released_) {
      return;
    }
    at_last_ = false;
    for (auto& c : cursors_) {
      c->SeekToFirst();
    }
    Rebuild(false);
  }

  void SeekToLast() override {
    if (released_) {
      return;
    }
    at_last_ = true;
    for (auto& c : cursors_) {
      c->SeekToLast();
    }
    Rebuild(true);
  }

  /// @brief Close 时由 IteratorRegistry 调用：释放全部文件句柄并退化为空。
  void ReleaseFiles() {
    released_ = true;
    for (auto& c : cursors_) {
      c->ReleaseFiles();
    }
    cursors_.clear();
    winners_.clear();
    valid_ = false;
    at_last_ = false;
    key_.clear();
    value_.clear();
  }

 private:
  // 选出当前最小（last=false）或最大（last=true）key；同 key 取**最小下标**
  // 的来源（构造顺序：mutable -> immutables -> sstables，越小越新）。
  void Rebuild(bool last) {
    valid_ = false;
    winners_.clear();
    std::size_t best = 0;
    for (std::size_t i = 0; i < cursors_.size(); ++i) {
      if (!cursors_[i]->Valid()) {
        continue;
      }
      if (!valid_) {
        valid_ = true;
        best = i;
        continue;
      }
      const int c = Compare(cursors_[i]->key(), cursors_[best]->key());
      if ((!last && c < 0) || (last && c > 0)) {
        best = i;
      }
    }
    if (!valid_) {
      key_.clear();
      value_.clear();
      return;
    }
    for (std::size_t i = 0; i < cursors_.size(); ++i) {
      if (cursors_[i]->Valid() &&
          Compare(cursors_[i]->key(), cursors_[best]->key()) == 0) {
        winners_.push_back(i);
      }
    }
    key_.assign(cursors_[best]->key());
    if (cursors_[best]->deleted()) {
      value_.clear();
      // tombstone：推进所有同 key 来源后继续找下一个可见 key。循环而非
      // 递归，避免大段删除时爆栈。
      for (;;) {
        for (const std::size_t i : winners_) {
          cursors_[i]->Next();
        }
        winners_.clear();
        valid_ = false;
        for (std::size_t i = 0; i < cursors_.size(); ++i) {
          if (!cursors_[i]->Valid()) {
            continue;
          }
          if (!valid_) {
            valid_ = true;
            best = i;
            continue;
          }
          const int c = Compare(cursors_[i]->key(), cursors_[best]->key());
          if ((!last && c < 0) || (last && c > 0)) {
            best = i;
          }
        }
        if (!valid_) {
          key_.clear();
          value_.clear();
          return;
        }
        for (std::size_t i = 0; i < cursors_.size(); ++i) {
          if (cursors_[i]->Valid() &&
              Compare(cursors_[i]->key(), cursors_[best]->key()) == 0) {
            winners_.push_back(i);
          }
        }
        key_.assign(cursors_[best]->key());
        if (!cursors_[best]->deleted()) {
          value_.assign(cursors_[best]->value());
          return;
        }
        value_.clear();
      }
    }
    value_.assign(cursors_[best]->value());
  }

  std::vector<std::unique_ptr<MergeCursor>> cursors_;
  std::vector<std::size_t> winners_;
  std::string key_;
  std::string value_;
  bool valid_ = false;
  bool at_last_ = false;
  bool released_ = false;
  std::shared_ptr<IteratorRegistry> registry_;
};

// ---------------------------------------------------------------------------
// 存活迭代器注册表（Close 同步释放 SST 句柄）
//
// 迭代器按零复制语义持 shared_ptr<SSTable>；Close 只换掉 KV 的快照不够——
// 存活迭代器仍让 SST 文件保持打开。Windows 的 DeleteFileW 对打开中的文件
// 返回 ACCESS_DENIED（Linux 的 unlink-on-open 掩盖了这点），实测 kv 测试
// remove_all 报 000002.sst 被占用。Close 因此通过本表同步调用每个存活
// 迭代器的 ReleaseFiles()：关闭 fd、迭代器退化为空迭代器。
//
// 由 Impl 与每个迭代器以 shared_ptr 共享：迭代器比 KV 活得久也不会 UAF。
// 并发约束：Close 与「正在被另一线程使用的迭代器」并发不安全；Close 后
// 继续使用迭代器是调用方错误（现在得到空迭代器，而非读到已释放的数据）。
// ---------------------------------------------------------------------------
class IteratorRegistry {
 public:
  void Add(MergingIterator* it) {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    live_.push_back(it);
  }
  void Remove(MergingIterator* it) {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    for (auto i = live_.begin(); i != live_.end(); ++i) {
      if (*i == it) {
        live_.erase(i);
        return;
      }
    }
  }
  void ReleaseAll() {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    for (auto* it : live_) {
      it->ReleaseFiles();
    }
    live_.clear();
  }

 private:
  go2cpp::sync::Mutex mu_;
  std::vector<MergingIterator*> live_;
};

inline MergingIterator::MergingIterator(
    std::vector<std::unique_ptr<MergeCursor>> cursors,
    std::shared_ptr<IteratorRegistry> registry)
    : cursors_(std::move(cursors)), registry_(std::move(registry)) {
  if (registry_ != nullptr) {
    registry_->Add(this);
  }
  SeekToFirst();
}

inline MergingIterator::~MergingIterator() {
  if (registry_ != nullptr) {
    registry_->Remove(this);
  }
}

namespace {

// 逐条遍历 WAL batch 的序列化内容，**不触碰 MemTable**。
//
// 为什么单独抽出来（P1：坏批 = 整库不可开）：恢复期必须在「应用前」判定
// 整批结构是否合法。直接调用 ApplyBatch 的话，坏批可能先应用了前几条才在
// 后面的变长字段上失败；容错恢复随后跳过该批时，这些前缀记录已经留在
// MemTable 里，变成「半批可见」——比丢整批更难解释、也会写进 SST。
//
// 返回 false：结构非法，或 on_record 返回 false（应用阶段装不下）。
// 兼容性：与旧 ApplyBatch 的判定保持一致（不校验 type、不要求恰好消费完）。
template <typename OnRecord>
bool WalkBatch(std::string_view data, OnRecord on_record) {
  if (data.size() < sizeof(std::uint32_t)) {
    return false;
  }
  const char* p = data.data() + sizeof(std::uint32_t);
  const char* limit = data.data() + data.size();
  const std::uint32_t count = internal::DecodeFixed32(data.data());
  for (std::uint32_t i = 0; i < count; ++i) {
    if (p >= limit) {
      return false;
    }
    const auto type =
        static_cast<internal::ValueType>(static_cast<std::uint8_t>(*p));
    ++p;
    std::uint32_t klen = 0;
    p = internal::GetVarint32(p, limit, &klen);
    if (p == nullptr || static_cast<std::size_t>(limit - p) < klen) {
      return false;
    }
    const std::string_view key(p, klen);
    p += klen;
    std::uint32_t vlen = 0;
    p = internal::GetVarint32(p, limit, &vlen);
    if (p == nullptr || static_cast<std::size_t>(limit - p) < vlen) {
      return false;
    }
    const std::string_view value(p, vlen);
    p += vlen;
    if (!on_record(key, value, type)) {
      return false;
    }
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// WriteBatch
// ---------------------------------------------------------------------------

WriteBatch::WriteBatch() { repr_.resize(4, '\0'); }
WriteBatch::~WriteBatch() = default;

void WriteBatch::Put(std::string_view key, std::string_view value) {
  repr_.push_back(static_cast<char>(internal::ValueType::kValue));
  char buf[16];
  char* end =
      internal::EncodeVarint32(buf, static_cast<std::uint32_t>(key.size()));
  repr_.append(buf, static_cast<std::size_t>(end - buf));
  if (!key.empty()) {
    repr_.append(key.data(), key.size());
  }
  end = internal::EncodeVarint32(buf, static_cast<std::uint32_t>(value.size()));
  repr_.append(buf, static_cast<std::size_t>(end - buf));
  if (!value.empty()) {
    repr_.append(value.data(), value.size());
  }
  ++count_;
  internal::EncodeFixed32(&repr_[0], static_cast<std::uint32_t>(count_));
}

void WriteBatch::Delete(std::string_view key) {
  repr_.push_back(static_cast<char>(internal::ValueType::kDeletion));
  char buf[16];
  char* end =
      internal::EncodeVarint32(buf, static_cast<std::uint32_t>(key.size()));
  repr_.append(buf, static_cast<std::size_t>(end - buf));
  if (!key.empty()) {
    repr_.append(key.data(), key.size());
  }
  end = internal::EncodeVarint32(buf, 0);
  repr_.append(buf, static_cast<std::size_t>(end - buf));
  ++count_;
  internal::EncodeFixed32(&repr_[0], static_cast<std::uint32_t>(count_));
}

void WriteBatch::Clear() {
  repr_.resize(4, '\0');
  count_ = 0;
}

void WriteBatch::Append(const WriteBatch& other) {
  if (&other == this || other.count_ == 0) {
    return;
  }
  // repr_ 前 4B 是小端 count：只拼负载，再回写合并后的计数，避免二次拷贝。
  repr_.append(other.repr_.data() + 4, other.repr_.size() - 4);
  count_ += other.count_;
  internal::EncodeFixed32(&repr_[0], static_cast<std::uint32_t>(count_));
}

// ---------------------------------------------------------------------------
// KV::Impl
// ---------------------------------------------------------------------------

class KV::Impl {
 public:
  Impl(std::string dir, Options options)
      : opt_(options), dir_(std::move(dir)), epoch_(EpochManager::Global()) {}

  ~Impl() {
    Close();
    const Snapshot* s = snapshot_.exchange(nullptr, std::memory_order_acq_rel);
    delete s;
  }

  bool Open();
  bool Get(std::string_view key, std::string* value) const;
  bool Put(std::string_view key, std::string_view value);
  bool Delete(std::string_view key);
  bool Write(const WriteBatch& batch);
  std::unique_ptr<Iterator> NewIterator();
  void Flush();
  void Close();

  bool ok() const {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    return last_error_.empty();
  }
  std::string LastError() const {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    return last_error_;
  }
  Stats GetStats() const;
  std::string StatsString() const;
  std::vector<std::string> Files() const;

 private:
  struct EntryRef {
    std::string_view key;
    std::string_view value;
    internal::ValueType type;
  };

  bool Recover();
  bool ApplyBatch(std::string_view data);
  // 只校验 batch 结构、不写 MemTable：容错恢复据此整批丢弃坏批。
  bool ValidateBatch(std::string_view data) const;
  bool WriteLocked(std::string_view data);
  bool WriteSingle(std::string_view key, std::string_view value,
                   internal::ValueType type);
  bool FlushLocked();
  bool RotateWalLocked();
  void MaybeCompactLocked();
  void PublishSnapshot(std::unique_ptr<Snapshot> next);
  bool GroupSync(std::uint64_t seq);
  std::string PathFor(std::uint64_t no, const char* ext) const;
  void SetError(const std::string& what);

  Options opt_;
  std::string dir_;
  mutable go2cpp::sync::Mutex mu_;
  std::unique_ptr<MemTable> mutable_;
  std::atomic<MemTable*> mutable_ptr_{nullptr};
  std::atomic<const Snapshot*> snapshot_{nullptr};
  EpochManager& epoch_;
  // shared_ptr：GroupSync 会在 mu_ 之外持有快照做 fdatasync，而
  // FlushLocked→RotateWalLocked 会在锁内替换 wal_。裸 unique_ptr 会让
  // 「锁外 Sync」撞上「锁内替换」= UAF；shared_ptr 让旧 writer 活到
  // 最后一个使用者放手。
  std::shared_ptr<WalWriter> wal_;
  std::string wal_path_;
  std::uint64_t next_file_no_ = 1;
  // SST 段的逻辑序号分配器：Flush 取新值，compaction 输出继承被合并
  // 段中最新者的序号（见 MaybeCompactLocked）。
  std::uint64_t next_logical_seq_ = 1;
  std::atomic<std::uint64_t> issued_{0};
  std::atomic<std::uint64_t> sync_done_{0};
  std::atomic<bool> sync_failed_{false};
  go2cpp::sync::Mutex sync_mu_;
  mutable Counters counters_;
  std::string last_error_;
  std::string scratch_;
  bool closed_ = false;
  // 刷盘失败后置位：写路径在故障态直接拒绝写入，直到一次成功 flush
  // 清除。没有它时失败后的写会继续进 WAL/memtable，调用方误以为已持久化。
  bool flush_failed_ = false;
  // 存活迭代器：Close 时同步释放它们的 SSTable 句柄（见 IteratorRegistry）。
  std::shared_ptr<IteratorRegistry> iter_registry_ =
      std::make_shared<IteratorRegistry>();
};

std::string KV::Impl::PathFor(std::uint64_t no, const char* ext) const {
  return JoinPath(dir_, FileName(no, ext));
}

void KV::Impl::SetError(const std::string& what) {
  if (last_error_.empty()) {
    last_error_ = what;
  }
}

bool KV::Impl::Open() {
  if (opt_.create_if_missing && !EnsureDirectory(dir_)) {
    SetError("cannot create directory: " + dir_);
    return false;
  }
  struct stat st;
  if (::stat(dir_.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
    SetError("directory not found: " + dir_);
    return false;
  }
  if (opt_.error_if_exists && !Files().empty()) {
    SetError("directory not empty: " + dir_);
    return false;
  }
  return Recover();
}

bool KV::Impl::Recover() {
  std::vector<std::pair<std::uint64_t, std::string>> sst_files;
  std::vector<std::pair<std::uint64_t, std::string>> log_files;

  // Windows 无 POSIX 的 opendir/readdir：统一走 platform/dirent_compat.hpp 的
  // ForEachDirEntry（std::filesystem 实现，两平台一致，不返回 "." / ".."）。
  const std::error_code dir_ec = go2cpp::platform::ForEachDirEntry(
      dir_, [&](const std::filesystem::directory_entry& entry) {
        const std::string name = entry.path().filename().string();
        std::uint64_t no = 0;
        std::string ext;
        if (!ParseFileName(name, &no, &ext)) {
          return true;  // 继续
        }
        if (ext == "sst") {
          sst_files.emplace_back(no, name);
        } else if (ext == "log") {
          log_files.emplace_back(no, name);
        }
        return true;
      });
  if (dir_ec) {
    SetError("opendir failed");
    return false;
  }

  std::sort(sst_files.begin(), sst_files.end());
  std::sort(log_files.begin(), log_files.end());

  auto snap = std::make_unique<Snapshot>();
  // 段的「新旧」以段内持久化的逻辑序号为准（越大越新）。文件号只是物理
  // 名：compaction 输出段文件号最大，但逻辑位置不一定最新；按文件号排序
  // 会把它误当最新段，让旧值/墓碑遮蔽新值。旧格式段（无 logical_seq）
  // 回退到文件号，保持向后兼容。
  std::vector<std::pair<std::uint64_t, std::unique_ptr<SSTable>>> loaded;
  loaded.reserve(sst_files.size());
  for (const auto& f : sst_files) {
    const std::string sst_path = JoinPath(dir_, f.second);
    auto table = SSTable::Open(sst_path, opt_);
    if (table == nullptr) {
      if (opt_.repair_corrupt_sstables) {
        // R3（opt-in）：隔离损坏段，保留其余数据可用性。重命名失败仍按
        // fail-fast 处理——不能假装恢复成功却留下一个打不开的同名段。
        const std::string quarantine = sst_path + ".corrupt";
        std::error_code rename_error;
        std::filesystem::rename(sst_path, quarantine, rename_error);
        if (rename_error) {
          SetError("corrupt sstable (quarantine failed): " + f.second);
          return false;
        }
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
            << "SSTable " << f.second
            << " is corrupt; quarantined as " << quarantine
            << " (repair_corrupt_sstables=true), continuing with remaining "
               "segments";
        continue;
      }
      SetError("corrupt sstable: " + f.second);
      return false;
    }
    loaded.emplace_back(f.first, std::move(table));
  }
  std::sort(loaded.begin(), loaded.end(),
            [](const std::pair<std::uint64_t, std::unique_ptr<SSTable>>& a,
               const std::pair<std::uint64_t, std::unique_ptr<SSTable>>& b) {
              const std::uint64_t la = a.second->logical_seq();
              const std::uint64_t lb = b.second->logical_seq();
              if (la != lb) {
                return la > lb;  // 逻辑序号大 = 更新
              }
              return a.first > b.first;  // 旧格式：文件号大 = 更新
            });
  std::uint64_t max_logical = 0;
  for (auto& entry : loaded) {
    max_logical = std::max(max_logical, entry.second->logical_seq());
    snap->sstables.push_back(std::move(entry.second));
  }
  next_logical_seq_ = max_logical + 1;

  // 恢复期的 MemTable 给双倍预算：一个 WAL 里的记录可能刚好超过常规预算，
  // 若在这里装不下会误判为损坏。
  Options recover_opt = opt_;
  recover_opt.memtable_size = opt_.memtable_size * 2;
  mutable_ = std::make_unique<MemTable>(recover_opt);
  std::uint64_t recovered_records = 0;
  std::uint64_t recovered_bytes = 0;
  std::uint64_t corrupt_batches = 0;
  for (const auto& f : log_files) {
    WalReader reader(opt_);
    // 打开失败（权限/IO）不能静默跳过：跳过等于把这段已确认写丢弃，
    // 且 Open 仍返回成功，调用方无从得知。
    if (!reader.Open(JoinPath(dir_, f.second))) {
      SetError("cannot open wal: " + f.second);
      return false;
    }
    std::string record;
    while (reader.ReadRecord(&record)) {
      // 先整批校验结构、再应用：坏批必须在**任何**一条记录进 MemTable 之前
      // 被识别，否则容错恢复跳过该批时前几条已经生效（半批可见）。
      if (!ValidateBatch(record)) {
        if (!opt_.tolerate_corrupt_wal) {
          // 默认严格：坏批意味着已确认写可能丢失，Open 必须失败，由调用方
          // 显式选择容错（避免在不知情时静默丢数据）。
          SetError("corrupt wal batch: " + f.second);
          return false;
        }
        ++corrupt_batches;
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
            << "WAL " << f.second << " has a corrupt batch after "
            << recovered_records << " recovered record(s) ("
            << record.size() << " bytes); tolerant recovery drops this batch "
            << "and the remaining records of this file";
        break;  // 前缀语义：损坏批之后不再重放本文件（WAL 帧边界仍可信，
                // 但调用方已无法据此判断后续批是否完整语义）。
      }
      if (!ApplyBatch(record)) {
        // 结构已校验通过，失败只可能来自 MemTable 容量（恢复期预算已翻倍）。
        // 不能当「坏批」跳过——那会把已确认写静默丢掉。
        SetError("cannot apply wal batch: " + f.second);
        return false;
      }
      ++recovered_records;
      recovered_bytes += record.size();
    }
    if (reader.corrupted()) {
      // 半写尾部是崩溃恢复的正常现象：截断点之前的记录已重放，之后的
      // 记录未确认，丢弃即可；但必须留下可见痕迹，便于排查数据少了一块。
      GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
          << "WAL " << f.second << " has a partial/corrupt tail; "
          << "records after the damage are dropped";
    }
  }
  if (recovered_records > 0) {
    counters_.Add(Counters::kRecoverRecords, recovered_records);
    counters_.Add(Counters::kRecoverBytes, recovered_bytes);
  }
  if (corrupt_batches > 0) {
    counters_.Add(Counters::kRecoverCorruptBatches, corrupt_batches);
  }

  std::uint64_t max_no = 0;
  if (!sst_files.empty()) {
    max_no = std::max(max_no, sst_files.back().first);
  }
  if (!log_files.empty()) {
    max_no = std::max(max_no, log_files.back().first);
  }
  next_file_no_ = max_no + 1;

  // 重放期用双倍预算，结束后回到常规预算：否则恢复出来的表会一直以
  // 双倍阈值判断刷盘，1e6 条数据可能永远不落盘（实测 flushes=0）。
  mutable_->SetBudget(opt_.memtable_size);
  mutable_ptr_.store(mutable_.get(), std::memory_order_release);
  snapshot_.store(snap.release(), std::memory_order_release);

  wal_ = std::make_shared<WalWriter>(opt_);
  wal_path_ = PathFor(next_file_no_++, "log");
  if (!wal_->Open(wal_path_)) {
    SetError("cannot create wal: " + wal_path_);
    return false;
  }

  // 重放过的 WAL 必须先落成 SST，再删除旧文件。旧 log 留在目录里会在下次
  // 重启时被再次重放，而它携带的是更旧的版本，会盖掉之后写入 SST 的新值
  // （实测：崩溃恢复 v1 → Put v2 + Flush → 重启读回 v1）。
  // 先 flush 再删：SST 内容就是这些 log 的重放结果，即使删前崩溃，再次
  // 重放也是幂等的；反过来先删后 flush 则会在崩溃窗口丢数据。
  if (recovered_records > 0 && !FlushLocked()) {
    SetError("flush recovered wal failed");
    return false;
  }
  for (const auto& f : log_files) {
    const std::string path = JoinPath(dir_, f.second);
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
      SetError("cannot remove recovered wal: " + f.second);
      return false;
    }
  }
#if !defined(_WIN32)
  // 与 RotateWalLocked 同理：删完 WAL 必须钉住目录项，否则崩溃后旧 log
  // 复活会在下次恢复时覆盖刚重放落盘的 SST（回滚）。
  if (!log_files.empty() && !SyncDirectoryPath(dir_)) {
    SetError("cannot fsync dir after removing recovered wal");
    return false;
  }
#endif
  return true;
}

bool KV::Impl::ApplyBatch(std::string_view data) {
  return WalkBatch(data, [this](std::string_view key, std::string_view value,
                                internal::ValueType type) {
    return type == internal::ValueType::kValue ? mutable_->Put(key, value)
                                               : mutable_->Delete(key);
  });
}

bool KV::Impl::ValidateBatch(std::string_view data) const {
  return WalkBatch(data, [](std::string_view, std::string_view,
                            internal::ValueType) { return true; });
}

bool KV::Impl::WriteLocked(std::string_view data) {
  if (flush_failed_) {
    // 故障态：上一次刷盘失败，内存表与旧 WAL 仍保有已确认写；继续写会
    // 让调用方误判持久化成功，也让失败重试路径更复杂。
    SetError("write stalled: previous flush failed");
    return false;
  }
  if (mutable_->ShouldFlush()) {
    if (!FlushLocked()) {
      return false;
    }
  }
  // 超过单个 memtable 容量的 batch 无法原子应用：必须在写 WAL 之前拒绝，
  // 否则 WAL 落盘后 Flush 腾空也装不下，重放必失败（A4 P0）。
  // 注意真实上限是**槽数**不是字节数（A4 第 3 轮 P0-N1）：8MB 预算下
  // 「3B key × 524289 条 ≈ 3.1MB」能通过字节检查，但 memtable 只有
  // NextPow2(8MB/48)=262144 个槽，ApplyBatch 仍会中途失败并把
  // 262144 条刷进 SST —— 原子性被破坏，且重启判 corrupt WAL → Open 永久失败。
  if (data.size() > opt_.memtable_size) {
    SetError("batch exceeds memtable capacity");
    return false;
  }
  if (data.size() >= sizeof(std::uint32_t)) {
    const std::uint32_t batch_count = internal::DecodeFixed32(data.data());
    const std::size_t slot_capacity =
        std::max<std::size_t>(1024, opt_.memtable_size / 48);
    if (batch_count > slot_capacity) {
      SetError("batch exceeds memtable slot capacity");
      return false;
    }
  }
  if (wal_ == nullptr || !wal_->AddRecord(data)) {
    SetError("wal append failed");
    return false;
  }
  // A4 P0：ApplyBatch 可能中途表满返回 false（部分应用），而 WAL 已完整落盘——
  // Recover 重放时同一条 batch 判 corrupt，库永久打不开。这里失败后先刷盘
  // 腾空再重放（Put/Delete 幂等），保证「WAL 有记录 => 内存表完整应用」。
  if (!ApplyBatch(data)) {
    if (!FlushLocked() || !ApplyBatch(data)) {
      SetError("apply batch failed");
      return false;
    }
  }
  counters_.Add(Counters::kWalRecords);
  counters_.Add(Counters::kWalBytes, data.size());
  issued_.fetch_add(1, std::memory_order_relaxed);
  return true;
}

bool KV::Impl::WriteSingle(std::string_view key, std::string_view value,
                           internal::ValueType type) {
  if (key.size() > 0xffffffffull || value.size() > 0xffffffffull) {
    SetError("key/value too large");
    return false;
  }
  std::uint64_t my = 0;
  {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    if (closed_) {
      SetError("closed");
      return false;
    }
    scratch_.clear();
    scratch_.resize(4, '\0');
    scratch_.push_back(static_cast<char>(type));
    char buf[16];
    char* end = internal::EncodeVarint32(
        buf, static_cast<std::uint32_t>(key.size()));
    scratch_.append(buf, static_cast<std::size_t>(end - buf));
    if (!key.empty()) {
      scratch_.append(key.data(), key.size());
    }
    end =
        internal::EncodeVarint32(buf, static_cast<std::uint32_t>(value.size()));
    scratch_.append(buf, static_cast<std::size_t>(end - buf));
    if (!value.empty()) {
      scratch_.append(value.data(), value.size());
    }
    internal::EncodeFixed32(&scratch_[0], 1);
    if (!WriteLocked(scratch_)) {
      return false;
    }
    my = issued_.load(std::memory_order_relaxed);
    counters_.Add(type == internal::ValueType::kValue ? Counters::kPuts
                                                      : Counters::kDeletes);
  }
  if (opt_.sync_writes) {
    return GroupSync(my);
  }
  return true;
}

bool KV::Impl::Put(std::string_view key, std::string_view value) {
  return WriteSingle(key, value, internal::ValueType::kValue);
}

bool KV::Impl::Delete(std::string_view key) {
  return WriteSingle(key, std::string_view(), internal::ValueType::kDeletion);
}

bool KV::Impl::Write(const WriteBatch& batch) {
  if (batch.Empty()) {
    return true;
  }
  std::uint64_t my = 0;
  {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    if (closed_) {
      SetError("closed");
      return false;
    }
    if (!WriteLocked(batch.Data())) {
      return false;
    }
    my = issued_.load(std::memory_order_relaxed);
    counters_.Add(Counters::kWriteBatches);
  }
  if (opt_.sync_writes) {
    return GroupSync(my);
  }
  return true;
}

bool KV::Impl::GroupSync(std::uint64_t seq) {
  // 一轮 = 抢 leader 资格 + 把自己批次之前的所有待同步记录写盘 + 一次
  // fdatasync。等待者必须回到循环顶部重新抢锁：leader 的 target 可能不含
  // 自己的序号，只自旋等 sync_done_ 会永久阻塞（实测 8 线程 sync 写死锁）。
  for (;;) {
    if (sync_done_.load(std::memory_order_acquire) >= seq) {
      // 本次写没有发起 fdatasync：已被其它 leader 的组提交覆盖。
      counters_.Add(Counters::kWalSyncCoalesced);
      return true;
    }
    // 注意：sync_failed_ 的早退已移除（A4 P1-1 只部分修的根因）。旧的
    // `if (sync_failed_) return false;` 让失败后的每次调用立即失败，
    // 成功路径上的清零永远不可达 → 瞬态 I/O 错误后永久失败。现在失败
    // 后仍会重试一次完整 leader 流程：成功则清零（见下方 kWalSyncs 处），
    // 失败则重新置位并返回 false（不会无限重试，每次调用最多尝试一轮）。
    std::unique_lock<go2cpp::sync::Mutex> leader(sync_mu_, std::try_to_lock);
    if (!leader.owns_lock()) {
      std::this_thread::yield();
      continue;
    }
    std::uint64_t target = 0;
    // 锁内取 writer 快照：FlushLocked→RotateWalLocked 会在别的线程替换
    // wal_，裸指针出锁即 UAF。shared_ptr 拷贝保证本批次用的 writer 活到
    // SyncRaw 返回；FlushBuffer 也必须留在锁内（它 append/erase buf_，
    // 与持锁的 AddRecord 互斥）。
    std::shared_ptr<WalWriter> writer;
    {
      std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
      writer = wal_;
      if (writer == nullptr || !writer->FlushBuffer()) {
        // 错误必须可见：调用方只能看到 Put 返回 false，没有 LastError
        // 就无从判断是磁盘错误还是逻辑拒绝（sync 失败不写错误在审查中
        // 实测为 `ok()==true` + 大量写失败）。
        SetError("wal flush failed");
        sync_failed_.store(true, std::memory_order_release);
        return false;
      }
      target = issued_.load(std::memory_order_acquire);
    }
    // 锁外只做 fdatasync：不碰 buf_，与持锁写路径无数据竞争。
    if (!writer->SyncRaw()) {
      // 竞态：另一个线程可能在本线程出 mu_ 之后完成 FlushLocked ->
      // RotateWalLocked，把同一个 writer Close 掉（fd_ = -1），于是这里的
      // SyncRaw 立即失败。这不是数据丢失：FlushLocked 的 SST 已经
      // fdatasync + rename，而本线程写进旧 WAL 的记录在被 Close 前已
      // FlushBuffer 到内核并被收进该 SST；sync_done_ 可以安全推进。
      // 只有 writer 仍是当前 wal_ 时才是真正的同步失败（磁盘错误）。
      bool rotated = false;
      {
        std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
        rotated = (wal_.get() != writer.get());
      }
      if (rotated) {
        sync_done_.store(target, std::memory_order_release);
        continue;
      }
      // 真失败（磁盘错误）：同样要让 LastError 可见。SetError 只写
      // last_error_，那把锁保护的是它与 LastError() 的并发。
      {
        std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
        SetError("wal sync failed");
      }
      sync_failed_.store(true, std::memory_order_release);
      return false;
    }
    counters_.Add(Counters::kWalSyncs);
    // 一次完整 sync 成功后清除故障态：瞬态 I/O 错误（如 remount ro 后恢复）
    // 不应让后续所有 sync 写永久失败，只能重建 KV（A4 P1-1）。
    sync_failed_.store(false, std::memory_order_release);
    sync_done_.store(target, std::memory_order_release);
  }
}

bool KV::Impl::Get(std::string_view key, std::string* value) const {
  counters_.Add(Counters::kGets);
  // 快速路径也必须注册 epoch，且注册必须早于 mutable_ptr_ 的 load：
  // FlushLocked 先把新表发布到 mutable_ptr_，再把旧表交给 epoch 回收；
  // 读者若不注册，Reclaim 会认为「没有活跃读者」，在 Lookup 进行中 delete
  // 旧表（ASan 实测 heap-use-after-free，释放点是 FlushLocked 末尾的
  // epoch_.Reclaim）。注册放在 load 之前是 epoch 的时序约定：读到
  // epoch >= Retire 的值时，mutable_ptr_ 一定已经是新指针。
  EpochManager::Guard guard(epoch_);
  MemTable* m = mutable_ptr_.load(std::memory_order_acquire);
  if (m != nullptr) {
    const internal::Lookup r = m->Lookup(key, value);
    if (r == internal::Lookup::kFound) {
      counters_.Add(Counters::kHits);
      counters_.Add(Counters::kMemtableHits);
      return true;
    }
    if (r == internal::Lookup::kDeleted) {
      return false;
    }
  }

  const Snapshot* snap = snapshot_.load(std::memory_order_acquire);
  if (snap == nullptr) {
    return false;
  }
  for (const auto& im : snap->immutables) {
    const internal::Lookup r = im->Lookup(key, value);
    if (r == internal::Lookup::kFound) {
      counters_.Add(Counters::kHits);
      counters_.Add(Counters::kImmutableHits);
      return true;
    }
    if (r == internal::Lookup::kDeleted) {
      return false;
    }
  }
  const std::uint32_t key_hash = internal::Hash32(key);
  for (const auto& table : snap->sstables) {
    if (!table->MayContain(key, key_hash)) {
      counters_.Add(Counters::kBloomNegatives);
      continue;
    }
    const internal::Lookup r = table->Get(key, value);
    if (r == internal::Lookup::kFound) {
      counters_.Add(Counters::kHits);
      counters_.Add(Counters::kSstableHits);
      counters_.Add(Counters::kBytesRead,
                    value != nullptr ? value->size() : 0);
      return true;
    }
    if (r == internal::Lookup::kDeleted) {
      return false;
    }
  }
  return false;
}

void KV::Impl::PublishSnapshot(std::unique_ptr<Snapshot> next) {
  const Snapshot* old =
      snapshot_.exchange(next.release(), std::memory_order_acq_rel);
  if (old != nullptr) {
    epoch_.Retire([old]() { delete old; });
  }
}

/**
 * @brief 把内存表与未落盘的 immutable 表合并成一个 SSTable，成功后才切换
 *        内存表与 WAL。
 *
 * @return
 * - true：SSTable 已持久化（builder 内部 fdatasync + rename），快照已发布，
 *   新 WAL 已接上——调用方可以继续写；
 * - false：失败已通过 LastError() 可见。SSTable 构建阶段失败时内存表、
 *   immutable 表与旧 WAL 全部保持原样；即使失败发生在 WAL 轮换阶段，数据
 *   也已持久化在 SST 里——没有任何一条已确认写丢失。flush_failed_ 置位，
 *   写路径进入故障态，直到下一次成功 flush。
 *
 * ## 定位
 * 数据从内存/WAL 转移到 SSTable 的唯一提交点。旧实现的顺序是「先换空表并
 * 发布 immutable，再构建 SSTable」：构建失败时 immutable 永久停在内存里，
 * 后续 flush 成功只写新表并 unlink 旧 WAL，immutable 数据在进程退出后
 * 永久丢失（P1-1）。现在还修了「忽略 wal_->Close() 返回值」（P1-3）。
 *
 * ## 步骤
 * step1. 若上次在 WAL 轮换阶段失败（wal_ 已关闭），先把 WAL 接上；
 * step2. 收集 mutable_（优先级 0）与所有 immutables（优先级递增）的条目，
 *        用 shared_ptr 持有表，保证条目视图在构建期间有效；
 * step3. 按 key 升序、同 key 优先级升序排序，同一 key 只写最新版本；
 * step4. 构建 SSTable（写 tmp 文件 + fdatasync + rename），失败直接返回，
 *        不动任何已发布结构；
 * step5. 发布新快照（新 SSTable 头插、清空 immutables）并换空表；旧表交给
 *        epoch 延迟回收，避免并发 Get 持有旧指针时 UAF；
 * step6. 轮换 WAL：检查旧 WAL Close 的返回值；失败时数据已在 SST，删除
 *        旧 WAL 防止恢复回滚，同时把这次 I/O 失败上抛并置故障态（P1-3）。
 *
 * ## 并发/失败语义
 * - 调用约束：必须持有 mu_；与写路径串行，Get 无锁读 mutable_ptr_。
 * - 原子性：SSTable 持久化之前不改任何已发布结构；之后发布快照。
 * - 失败语义：失败时内存数据与旧 WAL 完好，重启可重放；flush_failed_ 置位。
 * - 不变量：返回 true 后 mutable_ 为空表、immutables 为空、WAL 指向新文件。
 */
bool KV::Impl::FlushLocked() {
  // step1: 上次 flush 若在 WAL 轮换阶段失败，wal_ 已被 Close；先接上新
  // WAL，否则后续 AddRecord 必然失败。数据已在 SST 里，轮换可重试。
  if (wal_ == nullptr || !wal_->is_open()) {
    if (!RotateWalLocked()) {
      return false;
    }
  }

  // step2: 收集待落盘条目。mutable_ 最新（prio 0），immutables 依次更旧。
  // shared_ptr 拷贝让条目视图在构建期间保持有效（表不会被释放/修改）。
  const Snapshot* snap = snapshot_.load(std::memory_order_acquire);
  std::vector<std::shared_ptr<MemTable>> pending;
  if (snap != nullptr) {
    pending = snap->immutables;
  }
  struct Ref {
    std::string_view key;
    std::string_view value;
    internal::ValueType type;
    std::uint32_t prio;
  };
  std::vector<Ref> refs;
  if (mutable_ != nullptr) {
    mutable_->ForEach([&refs](std::string_view k, std::string_view v, bool del) {
      refs.push_back({k, v,
                      del ? internal::ValueType::kDeletion
                          : internal::ValueType::kValue,
                      0});
    });
  }
  std::uint32_t prio = 1;
  for (const auto& im : pending) {
    im->ForEach([&refs, prio](std::string_view k, std::string_view v,
                              bool del) {
      refs.push_back({k, v,
                      del ? internal::ValueType::kDeletion
                          : internal::ValueType::kValue,
                      prio});
    });
    ++prio;
  }
  if (refs.empty()) {
    flush_failed_ = false;
    return true;
  }

  // step3: 同 key 只保留优先级最高（最新）的一条，旧版本不能再写回 SST。
  std::sort(refs.begin(), refs.end(), [](const Ref& a, const Ref& b) {
    if (a.key != b.key) {
      return a.key < b.key;
    }
    return a.prio < b.prio;
  });

  // step4: 构建 SSTable。任何一步失败都直接返回，已发布结构保持原样。
  const std::uint64_t no = next_file_no_++;
  const std::string path = PathFor(no, "sst");
  std::uint64_t sst_size = 0;
  bool built = false;
  {
    // 新刷盘段一定比所有现有段新（Recover 后从 max+1 起步）。
    SSTableBuilder builder(opt_, path, next_logical_seq_++);
    if (builder.Open()) {
      built = true;
      for (std::size_t i = 0; i < refs.size() && built; ++i) {
        if (i > 0 && refs[i].key == refs[i - 1].key) {
          continue;  // 同 key 的旧版本
        }
        if (!builder.Add(refs[i].key, refs[i].type, refs[i].value)) {
          built = false;
        }
      }
      if (built && !builder.Finish()) {
        built = false;
      }
      sst_size = builder.file_size();
    }
  }
  if (!built) {
    ::unlink(path.c_str());
    SetError("sstable build failed: " + path);
    flush_failed_ = true;
    return false;
  }
  auto table = SSTable::Open(path, opt_);
  if (table == nullptr) {
    ::unlink(path.c_str());
    SetError("reopen sstable failed: " + path);
    flush_failed_ = true;
    return false;
  }

  // step5: 发布快照并换空表。旧 mutable_/immutables 的引用转交给 epoch，
  // 等所有已进入慢路径的读者退出后再释放（Get 先查 mutable_ptr_ 无锁）。
  auto next = std::make_unique<Snapshot>();
  if (snap != nullptr) {
    *next = *snap;
  }
  next->sstables.insert(next->sstables.begin(), std::move(table));
  next->immutables.clear();
  PublishSnapshot(std::move(next));

  std::shared_ptr<MemTable> old_mutable;
  if (mutable_ != nullptr) {
    old_mutable = std::shared_ptr<MemTable>(mutable_.release());
  }
  mutable_ = std::make_unique<MemTable>(opt_);
  mutable_ptr_.store(mutable_.get(), std::memory_order_release);
  pending.push_back(std::move(old_mutable));
  epoch_.Retire([pending]() {});

  // step6: 轮换 WAL。Close 失败时 RotateWalLocked 保留旧文件并置故障态。
  if (!RotateWalLocked()) {
    return false;
  }
  flush_failed_ = false;
  counters_.Add(Counters::kMemtableFlushes);
  counters_.Add(Counters::kBytesWritten, sst_size);
  epoch_.Reclaim();
  MaybeCompactLocked();
  return true;
}

/**
 * @brief 把 WAL 切换到新文件；旧 WAL 只有确认尾部全部落盘后才允许删除。
 *
 * @return
 * - true：新 WAL 已打开，旧 WAL（若存在）已 Close 并 unlink，wal_path_ 指向
 *   新文件——调用方可以继续 AddRecord；
 * - false：切换失败，flush_failed_ 已置位。调用方**必须**立即返回错误并
 *   停止写入，直到下一次成功 flush。
 *
 * ## 定位
 * 刷盘与崩溃恢复的交界点。旧实现直接 `wal_->Close(); unlink(...)`，忽略
 * Close 返回值：ENOSPC/EIO 导致 WAL 尾部没落盘时，调用方仍以为刷盘成功，
 * 写路径继续前进，I/O 错误被静默吞掉（P1-3——恢复时的数据完整性依赖
 * 「SST 已持久」这一前提，但失败必须可见，否则上层无法降级/告警）。
 *
 * ## 步骤
 * step1. 先创建并打开新 WAL；失败时旧 WAL 与旧 fd 原样保留；
 * step2. 再 Close 旧 WAL：失败说明尾部可能只落了前缀，保留文件供恢复重放
 *        （重放幂等：本次 SST 已包含这些记录）；同时丢弃刚建的空 WAL；
 * step3. Close 成功后 unlink 旧文件；unlink 失败只告警（残留旧文件下次
 *        恢复会重放并清理，数据正确性不受影响）。
 *
 * ## 并发/失败语义
 * - 调用约束：由 KV 写锁串行化。
 * - 失败语义：wal_ 可能仍指向旧对象（fd 已关）或新对象；wal_path_ 始终
 *   指向需要保留的文件；flush_failed_ = true。
 */
bool KV::Impl::RotateWalLocked() {
  // step1
  const std::string next_path = PathFor(next_file_no_++, "log");
  auto next = std::make_shared<WalWriter>(opt_);
  if (!next->Open(next_path)) {
    SetError("cannot create wal: " + next_path);
    flush_failed_ = true;
    return false;
  }

  // step2
  if (wal_ != nullptr && !wal_->Close()) {
    // Close 失败说明旧 WAL 尾部可能没落盘；但轮换发生在 SSTable 已
    // fdatasync + rename 之后，内存里的全部数据都在 SST，旧 WAL 只是
    // 子集。保留旧 WAL 反而会在下次恢复时把旧值重放到 SST 之上（回滚），
    // 因此这里必须删除它；错误本身不能静默：上抛 + 故障态，让写路径
    // 和调用方看见这次 I/O 失败。
    const std::string failed = wal_path_;
    next.reset();  // 关闭并删除刚建的空 WAL
    ::unlink(next_path.c_str());
    if (!failed.empty()) {
      ::unlink(failed.c_str());  // 数据已在 SST：删除旧 WAL，防止恢复回滚
    }
    SetError("wal close failed: " + failed);
    flush_failed_ = true;
    return false;
  }

  // step3
  wal_ = std::move(next);
  if (!wal_path_.empty() && ::unlink(wal_path_.c_str()) != 0 && errno != ENOENT) {
    GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
        << "cannot remove old wal: " << wal_path_ << " errno=" << errno;
  }
#if !defined(_WIN32)
  // unlink 的目录项也要落盘：否则崩溃后旧 log 可能复活，下次恢复把旧值
  // 重放到刚写好的 SST 之上（数据回滚）。失败只告警——文件已删，无法回退；
  // 且 SST 已持久，最坏情况只是读放大。
  if (!wal_path_.empty() && !SyncDirectoryPath(dir_)) {
    GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
        << "cannot fsync dir after wal unlink: " << dir_;
  }
#endif
  wal_path_ = next_path;
  return true;
}

void KV::Impl::MaybeCompactLocked() {
  const Snapshot* cur = snapshot_.load(std::memory_order_acquire);
  if (cur == nullptr || cur->sstables.size() <= opt_.max_sstables) {
    return;
  }
  const std::size_t total = cur->sstables.size();
  // 合并宽度 = Options::sstables_per_compaction（默认 2）。窗口必须是「连续
  // width 段」：每段只在遇到同量级邻居时才重写，单字节重写 O(log N) 次；
  // 旧实现固定取最旧两段，最旧的大段会被之后每个新段反复重写——1e7 条实测
  // 17.7 GiB / 写放大 36x / Put 163k/s。
  // clamp：0/1 视为 2（保持历史行为），> total 退化为「合并全部段」（只有
  // 此时才允许丢 tombstone）。width==2 时窗口集合与旧实现完全一致、ratio
  // 公式也一致，因此默认配置下选择结果逐段不变。
  std::size_t width = opt_.sstables_per_compaction;
  if (width < 2) {
    width = 2;
  }
  if (width > total) {
    width = total;
  }
  // 窗口均衡度 = 窗口内最大文件大小 / 最小文件大小（越小越接近同量级）。
  std::size_t first = total - width;
  std::uint64_t best_ratio = ~static_cast<std::uint64_t>(0);
  for (std::size_t i = total; i >= width; --i) {
    std::uint64_t hi = 0;
    std::uint64_t lo = ~static_cast<std::uint64_t>(0);
    for (std::size_t j = i - width; j < i; ++j) {
      const std::uint64_t sz = cur->sstables[j]->file_size();
      hi = sz > hi ? sz : hi;
      lo = sz < lo ? sz : lo;
    }
    const std::uint64_t ratio =
        lo == 0 ? ~static_cast<std::uint64_t>(0) : (hi * 1024) / lo;
    if (ratio < best_ratio) {
      best_ratio = ratio;
      first = i - width;
    }
  }
  std::vector<std::shared_ptr<SSTable>> inputs(
      cur->sstables.begin() + static_cast<std::ptrdiff_t>(first),
      cur->sstables.begin() + static_cast<std::ptrdiff_t>(first) +
          static_cast<std::ptrdiff_t>(width));

  const std::uint64_t no = next_file_no_++;
  const std::string path = PathFor(no, "sst");
  // 合并输出段继承窗口最老段（inputs[0]）的逻辑序号：它替换
  // [first, first+width) 后仍处于同一逻辑位置（比 first-1 旧、比原
  // first+width 新）。文件号单调递增，不能用来判断新旧。
  SSTableBuilder builder(opt_, path, inputs[0]->logical_seq());
  if (!builder.Open()) {
    SetError("open compaction output failed: " + path);
    // P3（R5）：与 Finish/重开失败分支一致，必须进入故障态；否则
    // compaction 反复失败、写却继续成功，段数增长、读放大恶化。
    flush_failed_ = true;
    return;
  }

  std::vector<std::unique_ptr<SSTableIterator>> iters;
  iters.reserve(inputs.size());
  for (const auto& t : inputs) {
    iters.push_back(std::make_unique<SSTableIterator>(*t));
  }

  struct Node {
    std::string_view key;
    std::size_t src;
  };
  struct NodeCmp {
    bool operator()(const Node& a, const Node& b) const {
      const int c = Compare(a.key, b.key);
      if (c != 0) {
        return c > 0;  // 最小堆
      }
      return a.src > b.src;  // 相同 key：src 小（更新）优先
    }
  };
  std::priority_queue<Node, std::vector<Node>, NodeCmp> heap;
  for (std::size_t i = 0; i < iters.size(); ++i) {
    if (iters[i]->Valid()) {
      heap.push({iters[i]->key(), i});
    }
  }

  const bool drop_tombstones = (inputs.size() == total);
  while (!heap.empty()) {
    const Node top = heap.top();
    heap.pop();
    const std::string_view key = top.key;
    std::vector<std::size_t> same_key;
    same_key.push_back(top.src);
    while (!heap.empty() && Compare(heap.top().key, key) == 0) {
      same_key.push_back(heap.top().src);
      heap.pop();
    }
    const std::size_t winner = same_key.front();
    const internal::ValueType type = iters[winner]->type();
    const std::string_view value = iters[winner]->value();
    const bool drop = (type == internal::ValueType::kDeletion) && drop_tombstones;
    if (!drop && !builder.Add(key, type, value)) {
      SetError("compaction add failed");
      return;
    }
    for (const std::size_t s : same_key) {
      iters[s]->Next();
      if (iters[s]->Valid()) {
        heap.push({iters[s]->key(), s});
      }
    }
  }
  if (!builder.Finish()) {
    SetError("compaction finish failed: " + path);
    // 失败必须进入故障态并清理半成品：否则后续写继续成功、compaction 每次 Flush
    // 都重试同一合并，目录里残留半成品 .sst（A4 P1-2）。
    flush_failed_ = true;
    (void)::unlink(path.c_str());
    return;
  }
  auto table = SSTable::Open(path, opt_);
  if (table == nullptr) {
    SetError("reopen compaction output failed: " + path);
    flush_failed_ = true;
    // 正式 .sst 已被 Finish rename 到 path：不 unlink 会让下次 Open 读到
    // 「存在但损坏」的段并判整库 corrupt，导致库永久打不开（A4 P1-2）。
    (void)::unlink(path.c_str());
    return;
  }

  auto next =
      std::make_unique<Snapshot>(*snapshot_.load(std::memory_order_acquire));
  // 原地替换 [first, first+width) 为新段：合并只发生在相邻段之间，新旧顺序
  // 不变（新段仍比更旧的段新，比更新的段旧）。
  next->sstables[first] = std::move(table);
  next->sstables.erase(
      next->sstables.begin() + static_cast<std::ptrdiff_t>(first) + 1,
      next->sstables.begin() + static_cast<std::ptrdiff_t>(first) +
          static_cast<std::ptrdiff_t>(width));
  PublishSnapshot(std::move(next));
  // 旧文件删除：不删会让目录里的 .sst 随合并次数无限增长（实测 2.6 万）。
  // 两条路径语义不同（WindowsCantDo）：
  // - POSIX：立即 unlink 合法——已经 mmap 的读者仍持有 inode，新读者从新
  //   快照读不到它们；磁盘空间在最后一个读者释放后回收；
  // - Windows：`DeleteFileW` 对打开中的文件返回 ERROR_ACCESS_DENIED，**不能**
  //   在打开时删。改为标记「关闭后删除」，由 `~SSTable()` 在 close 之后删；
  //   代价是旧段会滞留到最后一个读者释放（删除时机不确定）。
  for (const auto& t : inputs) {
#if defined(_WIN32)
    t->MarkForDeletionOnClose();
#else
    ::unlink(t->path().c_str());
#endif
  }
#if !defined(_WIN32)
  // 删除旧段也要把目录项钉住：否则崩溃后可能「新段目录项未落盘 + 旧段
  // 已删」→ 数据丢失。新段的 rename 已在 SSTableBuilder::Finish 里补过
  // 目录 fsync；这里补的是 unlink 的持久性。失败只告警（旧文件残留无害）。
  if (!SyncDirectoryPath(dir_)) {
    GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
        << "cannot fsync dir after compaction unlink: " << dir_;
  }
#endif
  counters_.Add(Counters::kCompactions);
  counters_.Add(Counters::kBytesWritten,
                static_cast<std::uint64_t>(builder.file_size()));
  epoch_.Reclaim();
}

void KV::Impl::Flush() {
  std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
  if (closed_) {
    return;
  }
  FlushLocked();
}

std::unique_ptr<Iterator> KV::Impl::NewIterator() {
  // 峰值内存只与 MemTable 预算/段数有关：SSTable 零复制，只持 shared_ptr。
  std::vector<std::unique_ptr<MergeCursor>> cursors;
  std::vector<std::shared_ptr<SSTable>> tables;
  {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    if (closed_) {
      return nullptr;
    }
    const Snapshot* snap = snapshot_.load(std::memory_order_acquire);
    // MemTable 必须持写锁复制：写路径按同一把锁串行，锁外扫描会有数据竞争。
    // 复制量受 memtable_size 预算约束（默认 8 MiB），不是全库。
    if (mutable_ != nullptr) {
      std::vector<MemItem> items;
      mutable_->ForEach([&](std::string_view k, std::string_view v, bool del) {
        items.push_back({std::string(k), std::string(v), del});
      });
      if (!items.empty()) {
        std::sort(items.begin(), items.end(),
                  [](const MemItem& a, const MemItem& b) {
                    return Compare(a.key, b.key) < 0;
                  });
        cursors.push_back(
            std::make_unique<SortedMemCursor>(std::move(items)));
      }
    }
    if (snap != nullptr) {
      // immutable 不再被写入，复制即可：同样受单表预算约束。
      for (const auto& im : snap->immutables) {
        std::vector<MemItem> items;
        im->ForEach([&](std::string_view k, std::string_view v, bool del) {
          items.push_back({std::string(k), std::string(v), del});
        });
        if (!items.empty()) {
          std::sort(items.begin(), items.end(),
                    [](const MemItem& a, const MemItem& b) {
                      return Compare(a.key, b.key) < 0;
                    });
          cursors.push_back(
              std::make_unique<SortedMemCursor>(std::move(items)));
        }
      }
      tables = snap->sstables;
    }
  }
  // 锁外构造 SSTable 游标：只读 mmap/预读第一个块，不阻塞写入。
  for (const auto& table : tables) {
    cursors.push_back(std::make_unique<SSTableCursor>(table));
  }
  return std::make_unique<MergingIterator>(std::move(cursors),
                                           iter_registry_);
}

void KV::Impl::Close() {
  bool ok = true;
  {
    std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
    if (closed_) {
      return;
    }
    ok = FlushLocked();
    if (wal_ != nullptr) {
      if (ok && opt_.sync_writes) {
        ok = wal_->Sync();
      }
      if (!wal_->Close()) {
        ok = false;
      }
      if (ok) {
        ::unlink(wal_path_.c_str());
#if !defined(_WIN32)
        // Close 也删 WAL：目录项不持久会让旧 log 在下次启动时复活并重放，
        // 把本次已刷进 SST 的新值盖回旧值。
        if (!wal_path_.empty() && !SyncDirectoryPath(dir_)) {
          GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("storage"))
              << "cannot fsync dir after close unlink: " << dir_;
        }
#endif
      }
      wal_.reset();
    }
    closed_ = true;
    // Close 契约：释放全部文件句柄。存活迭代器仍持有快照里的 SSTable
    // shared_ptr，必须在这里同步断开（Windows：否则 remove_all 报文件占用）。
    iter_registry_->ReleaseAll();
    const Snapshot* dummy = new Snapshot();
    const Snapshot* old = snapshot_.exchange(dummy, std::memory_order_acq_rel);
    if (old != nullptr) {
      epoch_.Retire([old]() { delete old; });
    }
    mutable_ptr_.store(nullptr, std::memory_order_release);
    mutable_.reset();
  }
  epoch_.Reclaim();
}

Stats KV::Impl::GetStats() const {
  Stats s = counters_.Snapshot();
  // mutable_ 是非原子 unique_ptr，FlushLocked 会在 mu_ 内重新赋值；snapshot_
  // 指针也可能在换段后被 epoch 回收。Stats 是诊断接口，不在热路径上，直接
  // 借写锁取得一致视图（TSAN 实测：无锁读 mutable_->MemoryUsage() 与写路径
  // 的 Arena::AllocateFallback 构成 data race）。
  std::lock_guard<go2cpp::sync::Mutex> lk(mu_);
  const Snapshot* snap = snapshot_.load(std::memory_order_acquire);
  if (snap != nullptr) {
    s.immutable_count = snap->immutables.size();
    s.sstable_count = snap->sstables.size();
  }
  if (mutable_ != nullptr) {
    s.memtable_bytes = mutable_->MemoryUsage();
  }
  return s;
}

std::string KV::Impl::StatsString() const {
  const Stats s = GetStats();
  char buf[1024];
  std::snprintf(
      buf, sizeof(buf),
      "puts=%llu gets=%llu hits=%llu deletes=%llu wal_records=%llu "
      "wal_bytes=%llu wal_syncs=%llu wal_coalesced=%llu "
      "flushes=%llu compactions=%llu "
      "mem_hits=%llu imm_hits=%llu sst_hits=%llu bloom_neg=%llu "
      "memtable_bytes=%llu sstables=%llu immutables=%llu "
      "recover_records=%llu recover_corrupt_batches=%llu",
      static_cast<unsigned long long>(s.puts),
      static_cast<unsigned long long>(s.gets),
      static_cast<unsigned long long>(s.hits),
      static_cast<unsigned long long>(s.deletes),
      static_cast<unsigned long long>(s.wal_records),
      static_cast<unsigned long long>(s.wal_bytes),
      static_cast<unsigned long long>(s.wal_syncs),
      static_cast<unsigned long long>(s.wal_sync_coalesced),
      static_cast<unsigned long long>(s.memtable_flushes),
      static_cast<unsigned long long>(s.compactions),
      static_cast<unsigned long long>(s.memtable_hits),
      static_cast<unsigned long long>(s.immutable_hits),
      static_cast<unsigned long long>(s.sstable_hits),
      static_cast<unsigned long long>(s.bloom_negatives),
      static_cast<unsigned long long>(s.memtable_bytes),
      static_cast<unsigned long long>(s.sstable_count),
      static_cast<unsigned long long>(s.immutable_count),
      static_cast<unsigned long long>(s.recover_records),
      static_cast<unsigned long long>(s.recover_corrupt_batches));
  return std::string(buf);
}

std::vector<std::string> KV::Impl::Files() const {
  std::vector<std::string> out;
  (void)go2cpp::platform::ForEachDirEntry(
      dir_, [&](const std::filesystem::directory_entry& entry) {
        out.push_back(entry.path().filename().string());
        return true;
      });
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// KV 公共接口
// ---------------------------------------------------------------------------

KV::KV(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
KV::~KV() {
    // P1-b：在共享生命周期锁内置 alive=false。Watcher 的每个使用点都在同一
    // 把锁内完成「判定 + 解引用」，因此这里拿到锁就说明没有 Watcher 正在使用
    // kv_；此后任何新的使用点都会看到 false，不会解引用已销毁的 impl_。
    if (lifetime_) {
        std::lock_guard<go2cpp::sync::Mutex> lk(lifetime_->mu);
        lifetime_->alive = false;
    }
    // 兼容旧的无锁快查接口（Watcher::KvAlive 快路径）。
    if (alive_flag_) {
        alive_flag_->store(false, std::memory_order_release);
    }
}

std::unique_ptr<KV> KV::Open(const std::string& path, const Options& options) {
  auto impl = std::make_unique<Impl>(path, options);
  if (!impl->Open()) {
    // 返回 nullptr 而丢弃 LastError() 会让「打不开」变成无信息失败。
    GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("storage"))
        << "KV::Open failed: path=" << path << " error=" << impl->LastError();
    return nullptr;
  }
  return std::unique_ptr<KV>(new KV(std::move(impl)));
}

bool KV::Put(std::string_view key, std::string_view value) {
  return impl_->Put(key, value);
}

bool KV::Get(std::string_view key, std::string* value) const {
  return impl_->Get(key, value);
}

bool KV::Delete(std::string_view key) { return impl_->Delete(key); }

bool KV::Write(const WriteBatch& batch) { return impl_->Write(batch); }

std::unique_ptr<Iterator> KV::NewIterator() { return impl_->NewIterator(); }

void KV::Flush() { impl_->Flush(); }
void KV::Close() { impl_->Close(); }

bool KV::ok() const { return impl_->ok(); }
std::string KV::LastError() const { return impl_->LastError(); }
Stats KV::GetStats() const { return impl_->GetStats(); }
std::string KV::StatsString() const { return impl_->StatsString(); }
std::vector<std::string> KV::Files() const { return impl_->Files(); }

}  // namespace storage
}  // namespace go2cpp
