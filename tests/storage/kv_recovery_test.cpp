// Windows（#19）：本测试依赖 POSIX 临时目录 / fork / 信号，
// Windows 上整文件 SKIP（打印原因并返回 0），不让它变成「编不过」。
#if defined(_WIN32)
#include <cstdio>
int main() {
    std::printf("[SKIP] storage/kv_recovery_test.cpp：需要 POSIX（临时目录/fork），Windows 未实现\n");
    return 0;
}
#else

// Copyright 2026 Go2Cpp Authors. All rights reserved.
// 崩溃恢复测试：kill -9 后 WAL 重放、WAL 截断、WAL 位翻转。

#include "go2cpp/storage/kv.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/temp_dir.hpp"

using go2cpp::storage::KV;
using go2cpp::storage::Options;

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

// 返回目录里第一个扩展名为 ext 的文件路径。
std::string FindFile(const std::string& dir, const std::string& ext) {
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const std::string name = entry.path().filename().string();
    if (name.size() > ext.size() &&
        name.compare(name.size() - ext.size(), ext.size(), ext) == 0) {
      return entry.path().string();
    }
  }
  return std::string();
}

void TestCrashWithSync() {
  const std::string dir = go2cpp_test::MakeTempDir("crash_sync");
  const int kN = 1000;
  const pid_t pid = ::fork();
  if (pid == 0) {
    Options opt;
    opt.sync_writes = true;
    auto db = KV::Open(dir, opt);
    if (!db) {
      ::_exit(2);
    }
    for (int i = 0; i < kN; ++i) {
      if (!db->Put(Key(i), Value(i))) {
        ::_exit(3);
      }
    }
    // 模拟进程被 kill -9：不走析构、不刷盘。
    ::raise(SIGKILL);
    ::_exit(4);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));
  if (WIFSIGNALED(status)) {
    CHECK(WTERMSIG(status) == SIGKILL);
  }

  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  int found = 0;
  for (int i = 0; i < kN; ++i) {
    std::string v;
    if (db->Get(Key(i), &v) && v == Value(i)) {
      ++found;
    }
  }
  CHECK(found == kN);
  CHECK(db->GetStats().recover_records >= static_cast<std::uint64_t>(kN));
  db->Close();
  std::filesystem::remove_all(dir);
}

void TestTruncatedWal() {
  const std::string dir = go2cpp_test::MakeTempDir("crash_trunc");
  const int kN = 200;
  const pid_t pid = ::fork();
  if (pid == 0) {
    Options opt;
    opt.sync_writes = true;
    auto db = KV::Open(dir, opt);
    if (!db) {
      ::_exit(2);
    }
    for (int i = 0; i < kN; ++i) {
      if (!db->Put(Key(i), Value(i))) {
        ::_exit(3);
      }
    }
    ::_exit(0);  // 不析构：WAL 保留
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  const std::string wal = FindFile(dir, ".log");
  CHECK(!wal.empty());
  if (wal.empty()) {
    return;
  }
  struct stat st;
  CHECK(::stat(wal.c_str(), &st) == 0);
  const off_t cut = st.st_size - 3;  // 截掉最后 3 字节：最后一条记录不完整
  CHECK(::truncate(wal.c_str(), cut) == 0);

  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  int found = 0;
  for (int i = 0; i < kN; ++i) {
    std::string v;
    if (db->Get(Key(i), &v) && v == Value(i)) {
      ++found;
    }
  }
  // 最后一条记录被截断：至少恢复 kN-1 条，且不崩溃。
  CHECK(found >= kN - 1);
  db->Close();
  std::filesystem::remove_all(dir);
}

void TestCorruptedWalByte() {
  const std::string dir = go2cpp_test::MakeTempDir("crash_corrupt");
  const int kN = 100;
  const pid_t pid = ::fork();
  if (pid == 0) {
    Options opt;
    opt.sync_writes = true;
    auto db = KV::Open(dir, opt);
    if (!db) {
      ::_exit(2);
    }
    for (int i = 0; i < kN; ++i) {
      if (!db->Put(Key(i), Value(i))) {
        ::_exit(3);
      }
    }
    ::_exit(0);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);

  const std::string wal = FindFile(dir, ".log");
  CHECK(!wal.empty());
  if (wal.empty()) {
    return;
  }
  // 翻转文件中间一个字节，破坏该条记录的 CRC。
  const int fd = ::open(wal.c_str(), O_RDWR);
  CHECK(fd >= 0);
  if (fd < 0) {
    return;
  }
  struct stat st;
  CHECK(::fstat(fd, &st) == 0);
  const off_t pos = st.st_size / 2;
  char byte = 0;
  CHECK(::pread(fd, &byte, 1, pos) == 1);
  byte = static_cast<char>(byte ^ 0x5a);
  CHECK(::pwrite(fd, &byte, 1, pos) == 1);
  ::close(fd);

  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (db) {
    // 损坏点之后的数据不再保证，但必须能打开，且损坏点之前的数据可读。
    int found = 0;
    for (int i = 0; i < kN; ++i) {
      std::string v;
      if (db->Get(Key(i), &v) && v == Value(i)) {
        ++found;
      }
    }
    CHECK(found >= kN / 4);
    db->Close();
  }
  std::filesystem::remove_all(dir);
}

void TestCrashDuringFlush() {
  // 大数据量 + 小 memtable：写到一半 kill，重开后数据要么在 sstable、
  // 要么在 WAL，不能丢也不能错。
  const std::string dir = go2cpp_test::MakeTempDir("crash_flush");
  const int kN = 20000;
  const pid_t pid = ::fork();
  if (pid == 0) {
    Options opt;
    opt.memtable_size = 32 * 1024;  // 频繁 flush
    auto db = KV::Open(dir, opt);
    if (!db) {
      ::_exit(2);
    }
    for (int i = 0; i < kN; ++i) {
      if (!db->Put(Key(i), Value(i))) {
        ::_exit(3);
      }
    }
    ::raise(SIGKILL);
    ::_exit(4);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));

  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (!db) {
    return;
  }
  // sync=false：最后一段可能丢，但已刷盘的部分必须完整且无错值。
  int good = 0;
  int wrong = 0;
  for (int i = 0; i < kN; ++i) {
    std::string v;
    if (db->Get(Key(i), &v)) {
      if (v == Value(i)) {
        ++good;
      } else {
        ++wrong;
      }
    }
  }
  CHECK(wrong == 0);
  CHECK(good >= kN / 2);
  std::printf("  crash_during_flush: recovered %d/%d\n", good, kN);
  db->Close();
  std::filesystem::remove_all(dir);
}


void TestConcurrentWritersKilled() {
  // L5：8 线程并发写（sync_writes=true，Put 返回即表示该条已 fdatasync）+
  // 父进程 kill -9 真杀子进程；重开后断言「progress 已记录完成」的每条 key
  // 都在且值字节一致——即已提交数据零丢失。
  constexpr int kThreads = 8;
  constexpr int kPerThread = 100000;
  const std::string dir = go2cpp_test::MakeTempDir("crash_conc");
  CHECK(!dir.empty());
  if (dir.empty()) {
    return;
  }
  const std::string progress = dir + "-progress.bin";
  const int fd = ::open(progress.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
  CHECK(fd >= 0);
  if (fd < 0) {
    std::filesystem::remove_all(dir);
    return;
  }
  const std::uint32_t zero[kThreads] = {0};
  CHECK(::pwrite(fd, zero, sizeof(zero), 0) == static_cast<ssize_t>(sizeof(zero)));

  const pid_t pid = ::fork();
  if (pid == 0) {
    Options opt;
    opt.sync_writes = true;
    opt.memtable_size = 1024 * 1024;
    auto db = KV::Open(dir, opt);
    if (!db) {
      ::_exit(2);
    }
    std::vector<std::thread> writers;
    for (int t = 0; t < kThreads; ++t) {
      writers.emplace_back([&, t] {
        for (int i = 0; i < kPerThread; ++i) {
          if (!db->Put(Key(t * 1000000 + i), Value(i))) {
            ::_exit(3);
          }
          if ((i % 16) == 0) {
            const std::uint32_t done = static_cast<std::uint32_t>(i + 1);
            ::pwrite(fd, &done, sizeof(done), static_cast<off_t>(t) * 8);
          }
        }
        ::_exit(0);
      });
    }
    for (auto& w : writers) {
      w.join();
    }
    ::_exit(0);
  }

  std::uint32_t done[kThreads] = {0};
  bool progress_ok = false;
  for (int spin = 0; spin < 3000; ++spin) {
    std::uint64_t total = 0;
    for (int t = 0; t < kThreads; ++t) {
      std::uint32_t v = 0;
      if (::pread(fd, &v, sizeof(v), static_cast<off_t>(t) * 8) ==
          static_cast<ssize_t>(sizeof(v))) {
        done[t] = v;
      }
      total += done[t];
    }
    // 每线程至少 64 条已提交再杀，避免只覆盖 8 条导致证据过弱。
    if (total >= static_cast<std::uint64_t>(kThreads) * 64) {
      progress_ok = true;
      break;
    }
    ::usleep(2000);
  }
  CHECK(progress_ok);
  CHECK(::kill(pid, SIGKILL) == 0);
  int status = 0;
  ::waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));
  if (WIFSIGNALED(status)) {
    CHECK(WTERMSIG(status) == SIGKILL);
  }
  ::close(fd);

  std::uint64_t committed = 0;
  {
    const int rfd = ::open(progress.c_str(), O_RDONLY);
    CHECK(rfd >= 0);
    if (rfd >= 0) {
      for (int t = 0; t < kThreads; ++t) {
        std::uint32_t v = 0;
        if (::pread(rfd, &v, sizeof(v), static_cast<off_t>(t) * 8) ==
            static_cast<ssize_t>(sizeof(v))) {
          done[t] = v;
        }
        committed += done[t];
      }
      ::close(rfd);
    }
  }
  CHECK(committed > 0);

  auto db = KV::Open(dir);
  CHECK(db != nullptr);
  if (db) {
    std::uint64_t missing = 0;
    std::uint64_t checked = 0;
    for (int t = 0; t < kThreads; ++t) {
      for (std::uint32_t i = 0; i < done[t]; ++i) {
        std::string v;
        ++checked;
        if (!db->Get(Key(t * 1000000 + static_cast<int>(i)), &v) ||
            v != Value(static_cast<int>(i))) {
          ++missing;
        }
      }
    }
    CHECK(missing == 0);
    CHECK(checked == committed);
    std::printf(
        "  concurrent_kill: %d writers, committed=%llu, checked=%llu, "
        "missing=%llu\n",
        kThreads, static_cast<unsigned long long>(committed),
        static_cast<unsigned long long>(checked),
        static_cast<unsigned long long>(missing));
    db->Close();
  }
  std::filesystem::remove_all(dir);
  std::filesystem::remove(progress);
}

}  // namespace

int main() {
  TestCrashWithSync();
  TestTruncatedWal();
  TestCorruptedWalByte();
  TestCrashDuringFlush();
  TestConcurrentWritersKilled();
  std::printf("kv_recovery_test: %d checks, %d failures\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}

#endif  // !defined(_WIN32)
