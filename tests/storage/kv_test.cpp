// Copyright 2026 Go2Cpp Authors. All rights reserved.
// KV 功能 / 边界 / 持久化 / 迭代器 / 批 / Compaction 测试。

#include "go2cpp/storage/kv.hpp"

// 内部头（不在公开 include 路径里）：验证延迟删除（#13）需要直接构造 SSTable。
// 用相对路径是因为 go2cpp_kv 只把 include/ 暴露给测试 target，src/storage 是私有目录。
#include "../../src/storage/sstable.hpp"
// 内部头：手工构造 WAL 记录需要与实现完全一致的 CRC32C / 记录头格式。
#include "../../src/storage/format.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(__linux__)
#include <fstream>
#endif

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "../common/temp_dir.hpp"

// A2 测试增强：大数据量 / 随机数据 / 三场景真实形态（见该头文件顶部说明）。
// 新用例挂在本 target 上，避免改 cmake/Go2CppKv.cmake（实现/构建文件只读）。
#include "kv_stress_a2.hpp"

using go2cpp::storage::Iterator;
using go2cpp::storage::KV;
using go2cpp::storage::Options;
using go2cpp::storage::WriteBatch;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                        \
    }                                                                      \
  } while (0)

std::string Key(int i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "key-%08d", i);
  return std::string(buf);
}

std::string Value(int i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "val-%08d", i);
  return std::string(buf);
}

// ---------------------------------------------------------------------------
// WAL 坏 batch 容错（S-1，P1）的测试材料
//
// 不经过 KV 写路径，直接按 WalWriter 的格式拼一条 full-type 记录：
//   7 字节头 = CRC32C(覆盖 type+payload) + 长度(2, LE) + 类型(1) + payload。
// 这样能把「WAL 帧完好、batch 自身损坏」单独构造出来——若直接翻文件字节，
// WalReader 会先判帧 CRC 坏并按「半写尾部」丢掉整个后缀，走不到 batch 校验。
// ---------------------------------------------------------------------------
std::string MakeWalRecord(std::string_view payload) {
  constexpr std::size_t kHeaderSize = 7;
  constexpr char kFullType = 1;
  char header[kHeaderSize];
  const std::uint32_t crc = go2cpp::storage::internal::Crc32cMask(
      go2cpp::storage::internal::Crc32cExtend(
          go2cpp::storage::internal::Crc32cValue(&kFullType, 1),
          payload.data(), payload.size()));
  go2cpp::storage::internal::EncodeFixed32(header, crc);
  header[4] = static_cast<char>(payload.size() & 0xff);
  header[5] = static_cast<char>((payload.size() >> 8) & 0xff);
  header[6] = kFullType;
  std::string out(header, kHeaderSize);
  out.append(payload.data(), payload.size());
  return out;
}

bool WriteFileBytes(const std::string& path, const std::string& bytes) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    return false;
  }
  const bool wrote =
      std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  const bool closed = std::fclose(f) == 0;
  return wrote && closed;
}

// 3 个单条 batch，第 2 个的 count 由 1 改成 2（第二条记录会越过 payload 末尾）。
bool WriteCorruptBatchWal(const std::string& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    return false;
  }
  WriteBatch b1;
  WriteBatch b2;
  WriteBatch b3;
  b1.Put("batch1", "v1");
  b2.Put("batch2", "v2");
  b3.Put("batch3", "v3");
  std::string bad = b2.Data();
  if (bad.size() < 5) {
    return false;
  }
  bad[0] = 2;  // count 1 -> 2（小端首字节）：batch 结构损坏
  std::string wal;
  wal += MakeWalRecord(b1.Data());
  wal += MakeWalRecord(bad);
  wal += MakeWalRecord(b3.Data());
  return WriteFileBytes((std::filesystem::path(dir) / "000001.log").string(),
                        wal);
}

void TestBasic() {
  const std::string dir = go2cpp_test::MakeTempDir("basic");
  {
    auto db = KV::Open(dir);
    CHECK(db != nullptr);
    if (!db) {
      return;
    }
    CHECK(db->Get("missing", nullptr) == false);
    CHECK(db->Put("a", "1"));
    CHECK(db->Put("b", "2"));
    std::string v;
    CHECK(db->Get("a", &v) && v == "1");
    CHECK(db->Get("b", &v) && v == "2");
    CHECK(db->Put("a", "3"));
    CHECK(db->Get("a", &v) && v == "3");
    CHECK(db->Delete("a"));
    CHECK(db->Get("a", &v) == false);
    CHECK(db->Get("b", &v) && v == "2");
    CHECK(db->ok());
  }
  {
    auto db = KV::Open(dir);
    CHECK(db != nullptr);
    if (db) {
      std::string v;
      CHECK(db->Get("b", &v) && v == "2");
      CHECK(db->Get("a", &v) == false);
    }
  }
  std::filesystem::remove_all(dir);
}

void TestBoundary() {
  const std::string dir = go2cpp_test::MakeTempDir("boundary");
  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  // 空 key / 空 value
  CHECK(db->Put("", "empty-key"));
  std::string v;
  CHECK(db->Get("", &v) && v == "empty-key");
  CHECK(db->Put("empty-val", ""));
  CHECK(db->Get("empty-val", &v) && v.empty());
  CHECK(db->Delete(""));
  CHECK(db->Get("", &v) == false);

  // 二进制 key（含 '\0'）
  const std::string bin_key("bin\0key", 7);
  CHECK(db->Put(bin_key, "bin-value"));
  CHECK(db->Get(bin_key, &v) && v == "bin-value");
  CHECK(db->Delete(bin_key));

  // 大 value（1MB，超过块大小，跨块）
  const std::string big(1 << 20, 'x');
  CHECK(db->Put("big", big));
  CHECK(db->Get("big", &v) && v == big);

  // 超长 key（64KB）
  const std::string long_key(64 * 1024, 'k');
  CHECK(db->Put(long_key, "long-key-value"));
  CHECK(db->Get(long_key, &v) && v == "long-key-value");

  // 大 value 落盘后仍可读
  db->Flush();
  CHECK(db->Get("big", &v) && v == big);
  CHECK(db->Get(long_key, &v) && v == "long-key-value");
  // Windows：打开中的文件不能被删除。POSIX 的 unlink-on-open 语义在这里
  // 不成立，remove_all 会抛 filesystem_error（MSVC 的 C++ 异常 ->
  // terminate -> 0xC0000409）。必须先关闭 KV 再删目录。
  db.reset();
  std::filesystem::remove_all(dir);
}

void TestWriteBatch() {
  const std::string dir = go2cpp_test::MakeTempDir("batch");
  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  WriteBatch batch;
  for (int i = 0; i < 1000; ++i) {
    batch.Put(Key(i), Value(i));
  }
  CHECK(batch.Count() == 1000);
  CHECK(db->Write(batch));
  for (int i = 0; i < 1000; ++i) {
    std::string v;
    CHECK(db->Get(Key(i), &v) && v == Value(i));
  }
  WriteBatch del;
  for (int i = 0; i < 500; ++i) {
    del.Delete(Key(i));
  }
  CHECK(db->Write(del));
  for (int i = 0; i < 500; ++i) {
    std::string v;
    CHECK(db->Get(Key(i), &v) == false);
  }
  for (int i = 500; i < 1000; ++i) {
    std::string v;
    CHECK(db->Get(Key(i), &v) && v == Value(i));
  }
  WriteBatch empty;
  CHECK(db->Write(empty));

  // Append：拼接保持顺序、count 累加；自追加为 no-op。
  {
    WriteBatch head;
    WriteBatch tail;
    head.Put("app-a", "1");
    tail.Put("app-b", "2");
    tail.Delete("app-a");
    head.Append(tail);
    CHECK(head.Count() == 3);
    head.Append(head);
    CHECK(head.Count() == 3);
    CHECK(db->Write(head));
    std::string av;
    std::string bv;
    CHECK(db->Get("app-a", &av) == false);
    CHECK(db->Get("app-b", &bv) && bv == "2");
  }
  db.reset();
  std::filesystem::remove_all(dir);
}

void TestIterator() {
  const std::string dir = go2cpp_test::MakeTempDir("iter");
  Options opt;
  opt.memtable_size = 64 * 1024;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  for (int i = 0; i < 3000; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  for (int i = 0; i < 3000; i += 3) {
    CHECK(db->Delete(Key(i)));
  }
  auto it = db->NewIterator();
  CHECK(it != nullptr);
  int count = 0;
  bool ordered = true;
  bool deleted_absent = true;
  std::string prev;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    const std::string k(it->key());
    if (!prev.empty() && !(prev < k)) {
      ordered = false;
    }
    prev = k;
    ++count;
    int idx = std::atoi(k.c_str() + 4);
    if (idx % 3 == 0) {
      deleted_absent = false;
    }
  }
  CHECK(count == 2000);
  CHECK(ordered);
  CHECK(deleted_absent);

  // Seek：1500 已被删除（i%3==0），应定位到下一个存活 key。
  it->Seek(Key(1500));
  CHECK(it->Valid());
  CHECK(std::string(it->key()) == Key(1501));
  it->Seek(Key(1502));
  CHECK(it->Valid());
  CHECK(std::string(it->key()) == Key(1502));
  it->SeekToLast();
  CHECK(it->Valid());
  CHECK(std::string(it->key()) == Key(2999));

  // 空库迭代器
  const std::string dir2 = go2cpp_test::MakeTempDir("iter-empty");
  auto db2 = KV::Open(dir2);
  auto it2 = db2->NewIterator();
  it2->SeekToFirst();
  CHECK(!it2->Valid());
  it2->SeekToLast();
  CHECK(!it2->Valid());
  db2.reset();
  // 迭代器按零复制语义持有 SSTable（shared_ptr）。必须先销毁迭代器再销毁
  // KV，否则 Windows 上 remove_all 会撞到仍打开的 .sst（rc=3）。Close 的
  // ReleaseAll 也能释放，但显式 reset 让生命周期在测试里可见。
  it.reset();
  db.reset();
  std::filesystem::remove_all(dir2);
  std::filesystem::remove_all(dir);
}

void TestFlushAndCompaction() {
  const std::string dir = go2cpp_test::MakeTempDir("flush");
  Options opt;
  opt.memtable_size = 64 * 1024;
  opt.max_sstables = 4;
  opt.sstables_per_compaction = 2;
  opt.block_size = 1024;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  const int kN = 20000;
  for (int i = 0; i < kN; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  const auto stats = db->GetStats();
  CHECK(stats.memtable_flushes >= 2);
  CHECK(stats.compactions >= 1);

  // 跨 flush/compaction 的读
  int bad = 0;
  for (int i = 0; i < kN; ++i) {
    std::string v;
    if (!db->Get(Key(i), &v) || v != Value(i)) {
      ++bad;
    }
  }
  CHECK(bad == 0);

  // 覆盖写：旧值被新值遮蔽
  for (int i = 0; i < 1000; ++i) {
    CHECK(db->Put(Key(i), "updated-" + Value(i)));
  }
  db->Flush();
  for (int i = 0; i < 1000; ++i) {
    std::string v;
    CHECK(db->Get(Key(i), &v) && v == "updated-" + Value(i));
  }
  for (int i = 1000; i < kN; ++i) {
    std::string v;
    CHECK(db->Get(Key(i), &v) && v == Value(i));
  }
  db.reset();
  std::filesystem::remove_all(dir);
}

void TestPersistence() {
  const std::string dir = go2cpp_test::MakeTempDir("persist");
  {
    Options opt;
    opt.memtable_size = 32 * 1024;
    opt.max_sstables = 3;
    auto db = KV::Open(dir, opt);
    CHECK(db != nullptr);
    if (!db) {
      return;
    }
    for (int i = 0; i < 5000; ++i) {
      CHECK(db->Put(Key(i), Value(i)));
    }
    db->Close();
    // Close 之后的目录只剩 sstable
    int sst = 0;
    for (const auto& f : db->Files()) {
      if (f.size() > 4 && f.substr(f.size() - 4) == ".sst") {
        ++sst;
      }
    }
    CHECK(sst >= 1);
  }
  {
    auto db = KV::Open(dir);
    CHECK(db != nullptr);
    if (db) {
      int bad = 0;
      for (int i = 0; i < 5000; ++i) {
        std::string v;
        if (!db->Get(Key(i), &v) || v != Value(i)) {
          ++bad;
        }
      }
      CHECK(bad == 0);
    }
  }
  std::filesystem::remove_all(dir);
}

void TestOverwriteDeleteReverse() {
  const std::string dir = go2cpp_test::MakeTempDir("ow");
  Options opt;
  opt.memtable_size = 32 * 1024;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  // 同一 key 反复写，最后一次生效；跨 flush 依然正确
  for (int round = 0; round < 200; ++round) {
    CHECK(db->Put("hot", "round-" + std::to_string(round)));
    db->Flush();
    std::string v;
    CHECK(db->Get("hot", &v) && v == "round-" + std::to_string(round));
  }
  CHECK(db->Delete("hot"));
  db->Flush();
  std::string v;
  CHECK(db->Get("hot", &v) == false);
  CHECK(db->Put("hot", "resurrected"));
  CHECK(db->Get("hot", &v) && v == "resurrected");
  db.reset();
  std::filesystem::remove_all(dir);
}

void TestReopenAfterKill() {
  // 不做 fork：直接 Close 前多次 Flush，再重开验证。
  const std::string dir = go2cpp_test::MakeTempDir("reopen");
  {
    auto db = KV::Open(dir);
    CHECK(db != nullptr);
    if (!db) {
      // 目录不可写时 Open 返回 nullptr：必须早退，否则 db->Put 直接崩
      // （Windows 本机运行验证的 0xC0000005 首因之一）。
      return;
    }
    for (int i = 0; i < 100; ++i) {
      CHECK(db->Put(Key(i), Value(i)));
    }
    db->Flush();
    for (int i = 100; i < 200; ++i) {
      CHECK(db->Put(Key(i), Value(i)));
    }
    // 不 Close，直接析构（析构会 Close 并刷盘）
  }
  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (db) {
    int bad = 0;
    for (int i = 0; i < 200; ++i) {
      std::string v;
      if (!db->Get(Key(i), &v) || v != Value(i)) {
        ++bad;
      }
    }
    CHECK(bad == 0);
  }
  db.reset();
  std::filesystem::remove_all(dir);
}

// 统计进程内仍指向 dir 下文件的 fd 数（Linux 直接读 /proc/self/fd）。
// Windows 没有等价的可移植接口：那边用「Close 后 remove_all 成功」判定，
// 因为 DeleteFileW 对打开中的文件返回 ACCESS_DENIED。
int CountOpenFilesUnder(const std::string& dir) {
#if defined(__linux__)
  int count = 0;
  std::error_code ec;
  const std::string prefix = dir + "/";
  for (const auto& entry :
       std::filesystem::directory_iterator("/proc/self/fd", ec)) {
    std::error_code link_ec;
    const auto target = std::filesystem::read_symlink(entry.path(), link_ec);
    if (link_ec) {
      continue;
    }
    const std::string path = target.string();
    if (path.compare(0, prefix.size(), prefix) == 0) {
      ++count;
    }
  }
  return count;
#else
  (void)dir;
  return 0;
#endif
}

// 真实缺陷（阶段 3 归因 #8）：Close 必须释放全部 SSTable 句柄/映射。
// 修复前 Close 只换掉 KV 快照，存活迭代器仍持 shared_ptr<SSTable>：
// Windows 上 remove_all 报 000002.sst 被占用（rc=3），Linux 的 unlink-on-open
// 掩盖了问题。这里用 /proc/self/fd 做平台无关的「句柄已释放」证据，并在
// 两平台都断言 Close 后目录可删。
void TestCloseReleasesSSTableHandles() {
  const std::string dir = go2cpp_test::MakeTempDir("close-release");
  Options opt;
  opt.memtable_size = 16 * 1024;
  opt.max_sstables = 8;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  for (int i = 0; i < 2000; ++i) {
    CHECK(db->Put(Key(i), Value(i)));
  }
  db->Flush();
  const auto stats = db->GetStats();
  CHECK(stats.sstable_count >= 1);

  // 故意让迭代器活过 Close：它按零复制语义持有全部 SSTable。
  auto it = db->NewIterator();
  CHECK(it != nullptr);
  if (it != nullptr) {
    it->SeekToFirst();
    CHECK(it->Valid());
  }

  db->Close();
  // Close 契约：句柄全部释放（Linux 观测 fd，Windows 观测 remove_all）。
  CHECK(CountOpenFilesUnder(dir) == 0);
  if (it != nullptr) {
    it->SeekToFirst();
    CHECK(!it->Valid());  // Close 后迭代器退化为空，不读到半释放快照
  }
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  CHECK(!ec);
  it.reset();
  db.reset();
}

void TestClosedState() {
  // Close 之后指针仍可能被调用方持有（嵌入式场景常见）：所有入口必须
  // 返回确定的失败/空值，不能崩溃、不能继续写、不能留下 .log。
  const std::string dir = go2cpp_test::MakeTempDir("closed");
  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  CHECK(db->Put("k", "v"));
  db->Close();
  std::string v;
  CHECK(db->Get("k", &v) == false);
  CHECK(db->Put("k2", "v2") == false);  // 关闭后写必须失败
  CHECK(db->LastError().find("closed") != std::string::npos);
  CHECK(!db->ok());
  CHECK(db->Delete("k") == false);
  WriteBatch batch;
  batch.Put("a", "b");
  CHECK(db->Write(batch) == false);
  CHECK(db->NewIterator() == nullptr);
  db->Flush();  // 关闭后 Flush 是 no-op，不得崩溃
  db->Close();  // 二次关闭必须幂等
  CHECK(db->Get("k2", &v) == false);
  for (const auto& f : db->Files()) {
    CHECK(f.size() < 4 || f.substr(f.size() - 4) != ".log");
  }
  db.reset();
  std::filesystem::remove_all(dir);
}

void TestOptionsVariants() {
  // use_mmap=false：POSIX 上走 pread 读入堆缓冲（Windows 本来就走这条），
  // 之前没有任何测试覆盖；bloom 关闭时 MayContain 恒为 true，不能误判为
  // 「键不存在」。两条路径都必须跨 flush/重开读回全部键。
  for (const bool use_mmap : {false, true}) {
    for (const int bloom : {0, 10}) {
      const std::string dir = go2cpp_test::MakeTempDir("optvar");
      Options opt;
      opt.use_mmap = use_mmap;
      opt.bloom_bits_per_key = bloom;
      opt.memtable_size = 32 * 1024;
      opt.block_size = 512;
      {
        auto db = KV::Open(dir, opt);
        CHECK(db != nullptr);
        if (!db) {
          continue;
        }
        for (int i = 0; i < 2000; ++i) {
          CHECK(db->Put(Key(i), Value(i)));
        }
        db->Flush();
        for (int i = 0; i < 2000; ++i) {
          std::string v;
          CHECK(db->Get(Key(i), &v) && v == Value(i));
        }
        db.reset();
      }
      {
        auto db = KV::Open(dir, opt);
        CHECK(db != nullptr);
        if (db) {
          int bad = 0;
          for (int i = 0; i < 2000; ++i) {
            std::string v;
            if (!db->Get(Key(i), &v) || v != Value(i)) {
              ++bad;
            }
          }
          CHECK(bad == 0);
          std::string v;
          CHECK(db->Get(Key(9999), &v) == false);
          db.reset();
        }
      }
      std::filesystem::remove_all(dir);
    }
  }
}

void TestCompactionNWay() {
  // 阶段④：Options::sstables_per_compaction 从「预留字段」变为实际生效。
  // N=4 + max_sstables=8：多次 flush 后必须发生合并，段数压回上限内，且
  // 三个版本的数据全部指向最新值；重开后逐 key 复核（footer logical_seq /
  // 快照发布 / 旧段删除三条路径同时被覆盖）。
  const std::string dir = go2cpp_test::MakeTempDir("comp-nway");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  Options opt;
  opt.memtable_size = 16 * 1024;
  opt.block_size = 512;
  opt.max_sstables = 8;
  opt.sstables_per_compaction = 4;
  {
    auto db = KV::Open(dir, opt);
    CHECK(db != nullptr);
    if (!db) {
      return;
    }
    for (int ver = 0; ver < 3; ++ver) {
      const std::string suffix = "#" + std::to_string(ver);
      for (int i = 0; i < 5000; ++i) {
        CHECK(db->Put(Key(i), Value(i) + suffix));
      }
      db->Flush();
    }
    const auto st = db->GetStats();
    // N=4 时一次合并净减 3 段：约 (flush 总数 - max_sstables) / 3 次合并；
    // 若选择器退回固定 2 段，合并次数约 ×3（实验值 50+），本上界即失败。
    // 实测值打印出来供报告引用（避免「只看绿不看数」）。
    std::printf("[NWAY] flushes=%llu compactions=%llu sstables=%llu\n",
                static_cast<unsigned long long>(st.memtable_flushes),
                static_cast<unsigned long long>(st.compactions),
                static_cast<unsigned long long>(st.sstable_count));
    CHECK(st.compactions >= 1);
    CHECK(st.compactions <= 30);
    CHECK(st.sstable_count <= opt.max_sstables);
    for (int i = 0; i < 5000; ++i) {
      std::string v;
      CHECK(db->Get(Key(i), &v) && v == Value(i) + "#2");
    }
    db.reset();
  }
  {
    auto db = KV::Open(dir, opt);
    CHECK(db != nullptr);
    if (db) {
      int bad = 0;
      for (int i = 0; i < 5000; ++i) {
        std::string v;
        if (!db->Get(Key(i), &v) || v != Value(i) + "#2") {
          ++bad;
        }
      }
      CHECK(bad == 0);
      db.reset();
    }
  }
  std::filesystem::remove_all(dir);
}

void TestL3FixedSeed100k() {
  // L3（三件套①）：10 万条固定种子随机序列，Put/Get/Delete 逐条与内存模型比对，
  // 收尾再全量回读。种子写死 0x4B56C0DE2026（= 82858674729318），失败可原地复现；
  // 规模不受 GO2CPP_TEST_SCALE / GO2CPP_TEST_SEED 影响，保证恒为 100000。
  constexpr std::uint64_t kL3Seed = 0x4B56C0DE2026ull;
  constexpr int kN = 100000;
  std::mt19937_64 rng(kL3Seed);
  const std::string dir = go2cpp_test::MakeTempDir("kv-l3-seed");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  Options opt;
  opt.memtable_size = 256 * 1024;
  opt.block_size = 1024;
  opt.max_sstables = 4;
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    std::filesystem::remove_all(dir);
    return;
  }

  std::unordered_map<std::string, std::string> model;
  int applied = 0;
  int mismatches = 0;
  for (int i = 0; i < kN; ++i) {
    const std::uint64_t dice = rng() % 100;
    const std::size_t klen = 1 + static_cast<std::size_t>(rng() % 64);
    std::string key(klen, '\0');
    for (std::size_t j = 0; j < klen; ++j) {
      key[j] = static_cast<char>(rng() & 0xFF);
    }
    if (dice < 50) {
      const std::size_t vlen = static_cast<std::size_t>(rng() % 512);
      std::string value(vlen, '\0');
      for (std::size_t j = 0; j < vlen; ++j) {
        value[j] = static_cast<char>(rng() & 0xFF);
      }
      CHECK(db->Put(key, value));
      model[key] = value;
      ++applied;
    } else if (dice < 80) {
      std::string got;
      const auto it = model.find(key);
      if (it == model.end()) {
        CHECK(!db->Get(key, &got));
      } else {
        CHECK(db->Get(key, &got) && got == it->second);
      }
    } else {
      CHECK(db->Delete(key));
      model.erase(key);
    }
  }
  for (const auto& entry : model) {
    std::string got;
    if (!db->Get(entry.first, &got) || got != entry.second) {
      ++mismatches;
    }
  }
  CHECK(mismatches == 0);
  std::printf("[L3] seed=0x%llX ops=%d applied=%d live=%zu mismatches=%d\n",
              static_cast<unsigned long long>(kL3Seed), kN, applied,
              model.size(), mismatches);
  db.reset();
  std::filesystem::remove_all(dir);
}

}  // namespace

/**
 * #13 回归：`MarkForDeletionOnClose()` 必须「标记时不删、关闭后才删」。
 *
 * 这正是 Windows 分支的语义（打开时 DeleteFileW 会 ERROR_ACCESS_DENIED），
 * 在 POSIX 上跑同一份代码可以验证延迟删除机制本身；两个平台共用
 * `~SSTable()` 的删除实现，只有 compaction 的触发点按平台分流。
 */
void TestSSTableDeleteOnClose() {
  const std::string dir = go2cpp_test::MakeTempDir("sst_del");
  CHECK(!dir.empty());
  const std::string path = dir + "/000001.sst";
  go2cpp::storage::Options opt;
  opt.block_size = 512;
  {
    go2cpp::storage::SSTableBuilder builder(opt, path);
    CHECK(builder.Open());
    CHECK(builder.Add("a", go2cpp::storage::internal::ValueType::kValue, "1"));
    CHECK(builder.Add("b", go2cpp::storage::internal::ValueType::kValue, "2"));
    CHECK(builder.Finish());
  }
  CHECK(std::filesystem::exists(path));

  auto table = go2cpp::storage::SSTable::Open(path, opt);
  CHECK(table != nullptr);
  if (!table) {
    // Open 失败时不能解引用（同类空指针隐患，见 TestReopenAfterKill）。
    return;
  }
  table->MarkForDeletionOnClose();
  CHECK(table->delete_on_close());
  // 关键断言：标记之后、关闭之前，文件必须仍在（Windows 语义）。
  CHECK(std::filesystem::exists(path));
  table.reset();
  // 关闭之后文件必须真的被删。
  CHECK(!std::filesystem::exists(path));
  std::filesystem::remove_all(dir);
}

// P1-c：NewIterator 必须是惰性/流式 —— 构造时只复制 MemTable、不物化
// SSTable。这里在已 Flush（MemTable 落盘、mutable 为空）后测 RSS 增量：
// 旧实现会扫描全部 SST 并把 20 万条键值搬进 vector，RSS 增量数十 MB；
// 新实现只建每段一个迭代器，增量应接近 0。
void TestLazyIterator() {
  const std::string dir = go2cpp_test::MakeTempDir("iter_lazy");
  Options opt;
  opt.memtable_size = 1 << 20;  // 1 MiB：必然产生多个 SST 段
  auto db = KV::Open(dir, opt);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  constexpr int kCount = 200000;
  const std::string value(100, 'v');
  for (int i = 0; i < kCount; ++i) {
    char key[32];
    std::snprintf(key, sizeof(key), "k%08d", i);
    if (!db->Put(key, value)) {
      CHECK(false);
      return;
    }
  }
  db->Flush();  // 当前 MemTable 全部落成 SST，mutable 为空
  CHECK(db->GetStats().sstable_count >= 2);

#if defined(__linux__)
  auto read_vm_rss = []() -> std::size_t {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
      if (line.compare(0, 6, "VmRSS:") == 0) {
        return static_cast<std::size_t>(std::strtoull(line.c_str() + 6,
                                                      nullptr, 10)) *
               1024u;
      }
    }
    return 0;
  };
  const std::size_t before = read_vm_rss();
  auto it = db->NewIterator();
  const std::size_t after = read_vm_rss();
  CHECK(it != nullptr);
  // 200k 条 * (key+value+string 开销) 旧实现约 30-60MB；16MB 是明确分界。
  const std::size_t growth = after > before ? after - before : 0;
  CHECK(growth < (16u << 20));
  if (it != nullptr) {
    int count = 0;
    bool ordered = true;
    std::string prev;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      const std::string k(it->key());
      if (!prev.empty() && !(prev < k)) {
        ordered = false;
      }
      prev = k;
      ++count;
    }
    CHECK(count == kCount);
    CHECK(ordered);
    it->Seek("k00099999");
    CHECK(it->Valid() && std::string(it->key()) == "k00099999");
    it->SeekToLast();
    CHECK(it->Valid() && std::string(it->key()) == "k00199999");
    it->Next();
    CHECK(!it->Valid());
  } else {
    CHECK(false);
  }
#else
  auto it = db->NewIterator();
  CHECK(it != nullptr);
  if (it != nullptr) {
    int count = 0;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      ++count;
    }
    CHECK(count == kCount);
  }
#endif
  // Windows：remove_all 遇到仍被打开的 .sst 会抛 filesystem_error（rc=3）。
  // db/it 是栈对象，原本要到函数返回才析构——必须先显式销毁再删目录。
  it.reset();
  db.reset();
  std::filesystem::remove_all(dir);
}

// S-1（P1）：WAL 中单个 batch 结构损坏时不能「一个坏批 = 整库报废」。
// 默认严格模式保持旧行为（Open 失败，调用方须显式选择容错）；显式开启
// tolerate_corrupt_wal 后跳过坏批及其后记录，前缀数据完整可读。
void TestCorruptWalBatchTolerance() {
  {
    const std::string dir = go2cpp_test::MakeTempDir("wal_corrupt_strict");
    CHECK(WriteCorruptBatchWal(dir));
    auto db = KV::Open(dir);
    CHECK(db == nullptr);  // 默认严格：坏批 = 整库不可开（旧行为保持）
    db.reset();
    std::filesystem::remove_all(dir);
  }
  {
    const std::string dir = go2cpp_test::MakeTempDir("wal_corrupt_tolerant");
    CHECK(WriteCorruptBatchWal(dir));
    Options opt;
    opt.tolerate_corrupt_wal = true;
    auto db = KV::Open(dir, opt);
    CHECK(db != nullptr);
    if (db != nullptr) {
      std::string v;
      // 坏批之前：完整保留。
      CHECK(db->Get("batch1", &v) && v == "v1");
      // 坏批：整批丢弃，不能只应用前一条（先校验后应用）。
      CHECK(!db->Get("batch2", &v));
      // 坏批之后：前缀语义，不保证、按丢弃处理。
      CHECK(!db->Get("batch3", &v));
      const auto st = db->GetStats();
      CHECK(st.recover_records == 1);
      CHECK(st.recover_corrupt_batches == 1);
      CHECK(db->StatsString().find("recover_corrupt_batches=1") !=
            std::string::npos);
    }
    db.reset();
    std::filesystem::remove_all(dir);
  }
}

void TestCorruptSSTableRepair() {
  const std::string dir = go2cpp_test::MakeTempDir("sst_repair");
  {
    Options opt;
    opt.memtable_size = 16 * 1024;
    opt.max_sstables = 8;
    auto db = KV::Open(dir, opt);
    CHECK(db != nullptr);
    if (!db) return;
    for (int i = 0; i < 5000; ++i) CHECK(db->Put(Key(i), Value(i)));
    db->Close();
  }
  // 找到第一个 .sst 并截断成 8 字节，制造不可解析段。
  std::string victim;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() == ".sst") {
      victim = entry.path().string();
      break;
    }
  }
  CHECK(!victim.empty());
  if (victim.empty()) {
    std::filesystem::remove_all(dir);
    return;
  }
  std::error_code size_error;
  std::filesystem::resize_file(victim, 8, size_error);
  CHECK(!size_error);

  {
    // 默认严格：单段损坏 = Open 失败（不静默丢数据）。
    auto strict_db = KV::Open(dir);
    CHECK(strict_db == nullptr);
  }
  {
    // opt-in：损坏段被隔离，其余段继续打开。
    Options repair;
    repair.repair_corrupt_sstables = true;
    auto db = KV::Open(dir, repair);
    CHECK(db != nullptr);
    if (db) {
      CHECK(std::filesystem::exists(victim + ".corrupt"));
      db->Close();
    }
  }
  std::filesystem::remove_all(dir);
}

int main() {
  TestBasic();
  TestBoundary();
  TestWriteBatch();
  TestIterator();
  TestFlushAndCompaction();
  TestPersistence();
  TestOverwriteDeleteReverse();
  TestReopenAfterKill();
  TestSSTableDeleteOnClose();
  TestCorruptSSTableRepair();
  TestClosedState();
  TestCloseReleasesSSTableHandles();
  TestOptionsVariants();
  TestCompactionNWay();
  TestLazyIterator();
  // S-1（P1）：坏 WAL batch 的严格 / 容错恢复。
  TestCorruptWalBatchTolerance();
  // L3：10 万固定种子 0x4B56C0DE2026 随机序列全量比对。
  TestL3FixedSeed100k();
  // A2：大数据量 / 随机 / 三场景；各用例自行打印 [A2] 结果行。
  for (const auto& a2 : go2cpp_test::kv_a2::RunSerialScenarios()) {
    g_checks += a2.checks;
    g_failures += a2.failures;
  }
  // P1-3：logical_seq 零回归（v1/v2 混存 / compaction 后重开 / 同 seq 回退）。
  for (const auto& p13 : go2cpp_test::kv_a2::RunLogicalSeqScenarios()) {
    g_checks += p13.checks;
    g_failures += p13.failures;
  }
  std::printf("kv_test: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}

