// Public API gap coverage (ASCII only) for the storage module.
// Covers the public surface that the existing storage tests never call
// directly: WriteBatch::Data/ApproximateSize, KV::alive_flag/Files/Close
// idempotence, MemCache::Capacity/options, Queue::options/Topics/
// SegmentCount/ReadRaw/Cursor/Head/FlushCursors, Watcher::options/Offset/
// last_seq/FlushOffsets/Notify. Added by the T3 storage audit 2026-11-18.

#include "go2cpp/storage/kv.hpp"
#include "go2cpp/storage/memcache.hpp"
#include "go2cpp/storage/queue.hpp"
#include "go2cpp/storage/watch.hpp"

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

#include "../common/temp_dir.hpp"

using go2cpp::storage::KV;
using go2cpp::storage::MemCache;
using go2cpp::storage::MemCacheOptions;
using go2cpp::storage::Queue;
using go2cpp::storage::QueueOptions;
using go2cpp::storage::Watcher;
using go2cpp::storage::WatchOptions;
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

void TestWriteBatchSurface() {
  WriteBatch batch;
  CHECK(batch.Empty());
  CHECK(batch.Count() == 0);
  // A fresh batch owns the 4-byte count header (see WriteBatch ctor).
  CHECK(batch.ApproximateSize() == 4);
  CHECK(batch.Data().size() == 4);

  batch.Put("k1", "v1");
  batch.Put("k2", "v2");
  batch.Delete("k1");
  CHECK(!batch.Empty());
  CHECK(batch.Count() == 3);
  CHECK(batch.ApproximateSize() == batch.Data().size());
  CHECK(batch.Data().size() > 8);

  batch.Clear();
  CHECK(batch.Empty());
  CHECK(batch.Count() == 0);
  CHECK(batch.ApproximateSize() == 4);
}

void TestKvSurface() {
  go2cpp_test::TempDir dir("api-gap-kv");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  auto db = KV::Open(dir.path());
  CHECK(db != nullptr);
  if (db == nullptr) {
    return;
  }
  std::shared_ptr<std::atomic<bool>> flag = db->alive_flag();
  CHECK(flag != nullptr);
  CHECK(flag->load());
  CHECK(db->Files().size() >= 1);  // current WAL exists

  CHECK(db->Put("alpha", "1"));
  CHECK(db->Put("beta", "2"));
  db->Flush();
  CHECK(db->Files().size() >= 2);  // WAL + at least one SST
  CHECK(db->ok());
  CHECK(db->LastError().empty());

  auto it = db->NewIterator();
  CHECK(it != nullptr);
  if (it != nullptr) {
    it->SeekToFirst();
    CHECK(it->Valid());
    CHECK(it->key() == "alpha");
    it->SeekToLast();
    CHECK(it->Valid());
    CHECK(it->key() == "beta");
    it->Next();
    CHECK(!it->Valid());
  }

  db->Close();
  CHECK(db->ok());
  db->Close();         // idempotent
  CHECK(flag->load());  // token flips only at destruction

  db.reset();
  CHECK(!flag->load());  // KV destructor flips the token, Watcher sees it
}

void TestMemCacheSurface() {
  MemCacheOptions options;
  options.capacity = 64;
  options.shards = 4;
  auto cache = MemCache::Open(nullptr, options);
  CHECK(cache != nullptr);
  if (cache == nullptr) {
    return;
  }
  CHECK(cache->Capacity() == 64);
  CHECK(cache->options().capacity == 64);
  CHECK(cache->options().shards == 4);
  CHECK(cache->Size() == 0);
  CHECK(cache->Set("k", "v"));
  CHECK(cache->Size() == 1);
  CHECK(cache->ok());
  CHECK(cache->LastError().empty());
  CHECK(!cache->StatsString().empty());
  CHECK(cache->GetStats().capacity == 64);
}

void TestQueueSurface() {
  go2cpp_test::TempDir dir("api-gap-queue");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  auto db = KV::Open(dir.file("kv"));
  CHECK(db != nullptr);
  if (db == nullptr) {
    return;
  }
  QueueOptions options;
  options.segment_size = 1u << 20;
  auto queue = Queue::Open(db.get(), dir.file("log"), options);
  CHECK(queue != nullptr);
  if (queue == nullptr) {
    return;
  }
  CHECK(queue->options().segment_size == (1u << 20));
  CHECK(queue->Topics().empty());
  CHECK(queue->SegmentCount() >= 1);
  CHECK(queue->Cursor("t", "c") == 0);  // unknown consumer
  CHECK(queue->Head("t") == 0);          // unknown topic
  CHECK(queue->FlushCursors());

  std::string raw;
  CHECK(!queue->ReadRaw(0, &raw));  // empty log: out of range

  std::uint64_t offset = 0;
  CHECK(queue->Append("t", "m0", &offset));
  CHECK(offset == 0);
  CHECK(queue->Head("t") == 1);
  CHECK(queue->Topics().size() == 1);
  CHECK(queue->Sync());  // flush buffered segment so ReadRaw sees it
  CHECK(queue->ReadRaw(0, &raw));
  CHECK(raw.find("m0") != std::string::npos);  // raw segment record embeds the payload
}

void TestWatcherSurface() {
  go2cpp_test::TempDir dir("api-gap-watch");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  auto db = KV::Open(dir.file("kv"));
  CHECK(db != nullptr);
  if (db == nullptr) {
    return;
  }
  WatchOptions options;
  options.persist_events = true;
  options.sync_callbacks = true;
  auto watcher = Watcher::Open(db.get(), dir.file("watch"), options);
  CHECK(watcher != nullptr);
  if (watcher == nullptr) {
    return;
  }
  CHECK(watcher->options().persist_events);
  CHECK(watcher->options().sync_callbacks);
  CHECK(watcher->SubscriptionCount() == 0);
  CHECK(watcher->Offset(999) == 0);  // unknown id
  CHECK(watcher->last_seq() == 0);

  // No subscriber: notify is a no-op fast path but still succeeds.
  CHECK(watcher->Notify("k", "v", false));
  CHECK(watcher->Flush());
  CHECK(watcher->Sync());
  CHECK(watcher->FlushOffsets());
  CHECK(watcher->ok());
  CHECK(watcher->StatsString().find("subs=") != std::string::npos);
}

}  // namespace

int main() {
  TestWriteBatchSurface();
  TestKvSurface();
  TestMemCacheSurface();
  TestQueueSurface();
  TestWatcherSurface();
  if (g_failures != 0) {
    std::fprintf(stderr, "public_api_gap_test: %d/%d checks failed\n",
                 g_failures, g_checks);
    return 1;
  }
  std::printf("public_api_gap_test: %d checks passed\n", g_checks);
  return 0;
}
