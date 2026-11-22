/**
 * @file tests/config/test_config_directory.cpp
 * @brief Scenario tests for include/go2cpp/config/directory.hpp (module/section
 *        directory config: strong-atomic replacement + lock-free reads).
 *
 * ## Coverage
 *
 * 1. Directory mode read/write: hierarchical Get/Set/SetMany, on-disk layout
 *    `config/<module>/<section>.ini`, value escaping round-trip, Reload.
 * 2. Strong atomicity: 8 reader threads x 100000 Get while the writer performs
 *    100 whole-tree updates. Every observed snapshot must be internally
 *    consistent (all keys of one section carry the same generation value, no
 *    missing keys) -> torn snapshot counter must be zero.
 * 3. Fixed mode: a second Open (file or directory) fails with an explicit
 *    error and the mode/snapshot are unchanged.
 * 4. Compile-time project root: GO2CPP_PROJECT_ROOT points at a real source
 *    tree (CMakeLists.txt exists) and Open("") creates `<root>/config/`.
 * 5. Crash safety: leftover `<root>.new/`, `<root>.old/` and `*.tmp` files are
 *    cleaned before the first read, and the surviving tree is complete.
 * 6. Legacy single-file mode: Open(file) keeps the old IniFile semantics;
 *    GetLegacy works there and is a counted no-op in directory mode.
 * 7. Watch: an external edit of one section file publishes a new snapshot and
 *    the callback carries (module, section).
 *
 * ## Notes
 * - ASCII only (project rule for new test sources).
 * - Every scenario uses go2cpp_test::TempDir, so ctest leaves no files behind.
 * - Standalone main + standalone ctest target so a single scenario can be
 *   rerun with `-R go2cpp_config_directory_test`.
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/temp_dir.hpp"

#include "go2cpp/config/config.hpp"
#include "go2cpp/config/directory.hpp"

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // GetLegacy is [[deprecated]] by design
#else
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

namespace {

namespace fs = std::filesystem;
using go2cpp::config::ConfigChangeBatch;
using go2cpp::config::ConfigMode;
using go2cpp::config::DirectoryConfig;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,       \
                         __LINE__, #condition);                                 \
        }                                                                       \
    } while (0)

std::string Join(const std::string& base, const std::string& name) {
    return (fs::path(base) / name).string();
}

bool WriteText(const std::string& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(stream);
}

std::string ReadText(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(stream)),
                     std::istreambuf_iterator<char>());
    return text;
}

// ---------------------------------------------------------------------------
// Scenario 1: directory mode read/write
// ---------------------------------------------------------------------------
void TestDirectoryReadWrite() {
    go2cpp_test::TempDir temporary("cfg-dir-rw");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    const std::string root = temporary.file("config");
    DirectoryConfig config;
    std::string error;
    CHECK(config.Open(root, &error));
    CHECK(config.Mode() == ConfigMode::kDirectory);
    CHECK(config.IsOpen());
    CHECK(fs::is_directory(root));
    CHECK(config.Version() >= 1);
    CHECK(config.Size() == 0);

    // Unset key -> fallback.
    CHECK(config.Get("net", "tcp", "port", "8080") == "8080");
    CHECK(!config.Has("net", "tcp", "port"));

    // Basic Set.
    CHECK(config.Set("net", "tcp", "port", "9090", &error));
    CHECK(error.empty());
    CHECK(config.Get("net", "tcp", "port") == "9090");
    CHECK(config.Has("net", "tcp", "port"));
    CHECK(config.Size() == 1);

    // On-disk layout: config/<module>/<section>.ini with a [section] header.
    const std::string section_path = Join(Join(root, "net"), "tcp.ini");
    CHECK(fs::is_regular_file(section_path));
    const std::string text = ReadText(section_path);
    CHECK(text.find("[tcp]") != std::string::npos);
    CHECK(text.find("port = 9090") != std::string::npos);

    // Second module/section.
    CHECK(config.Set("log", "default", "level", "Debug", &error));
    CHECK(config.Get("log", "default", "level") == "Debug");
    CHECK(fs::is_regular_file(Join(Join(root, "log"), "default.ini")));

    // SetMany is one transaction: both keys visible or none.
    std::vector<go2cpp::config::detail::TreeEntry> batch;
    batch.push_back({"net", "tcp", "backlog", "128"});
    batch.push_back({"net", "tcp", "port", "7070"});
    batch.push_back({"net", "tcp", "reuse_port", "true"});
    CHECK(config.SetMany(batch, &error));
    CHECK(config.Get("net", "tcp", "backlog") == "128");
    CHECK(config.Get("net", "tcp", "port") == "7070");
    CHECK(config.Get("net", "tcp", "reuse_port") == "true");
    CHECK(config.Size() == 4);

    // Value escaping round-trip (newline, comment markers, trailing spaces).
    const std::string weird = "line1\nline2 #not-comment ;nor-this  ";
    CHECK(config.Set("net", "tcp", "weird", weird, &error));
    CHECK(config.Get("net", "tcp", "weird") == weird);
    // The on-disk text must be re-readable by IniFile after a Reload.
    CHECK(config.Reload(&error));
    CHECK(config.Get("net", "tcp", "weird") == weird);

    // Snapshot handle: several reads on one handle are mutually consistent.
    const auto snapshot = config.Acquire();
    CHECK(snapshot.valid());
    CHECK(snapshot.Get("net", "tcp", "port") == "7070");
    CHECK(snapshot.Get("net", "tcp", "backlog") == "128");
    CHECK(snapshot.size() == 5);
    CHECK(snapshot.raw() != nullptr);
    CHECK(snapshot.stamp() != 0);
    std::string looked_up;
    CHECK(snapshot.TryGet("net", "tcp", "port", &looked_up));
    CHECK(looked_up == "7070");
    CHECK(!snapshot.TryGet("net", "tcp", "missing", &looked_up));
    CHECK(go2cpp::config::ConfigModeName(ConfigMode::kDirectory) != nullptr);
    CHECK(go2cpp::config::ConfigModeName(ConfigMode::kFile) != nullptr);

    // Invalid names are rejected (path traversal / empty / separators).
    CHECK(!config.Set("", "tcp", "port", "1", &error));
    CHECK(!config.Set("net", "", "port", "1", &error));
    CHECK(!config.Set("..", "tcp", "port", "1", &error));
    CHECK(!config.Set("net/x", "tcp", "port", "1", &error));
    CHECK(!config.Set("net", "tcp", "", "1", &error));
    // Rejected writes must not disturb the published snapshot.
    CHECK(config.Get("net", "tcp", "port") == "7070");

    // Reload from a hand-edited file picks up the new value.
    CHECK(WriteText(section_path, "[tcp]\nport = 6060\nbacklog = 64\n"));
    CHECK(config.Reload(&error));
    CHECK(config.Get("net", "tcp", "port") == "6060");
    CHECK(config.Get("net", "tcp", "backlog") == "64");
    // Keys removed from disk disappear from the snapshot.
    CHECK(!config.Has("net", "tcp", "weird"));
}

// ---------------------------------------------------------------------------
// Scenario 2: strong atomicity under concurrent readers
// ---------------------------------------------------------------------------
void TestStrongAtomic() {
    go2cpp_test::TempDir temporary("cfg-dir-atomic");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    const std::string root = temporary.file("config");
    DirectoryConfig config;
    std::string error;
    CHECK(config.Open(root, &error));

    // Store generation 0: four keys, all equal, in one section.
    std::vector<go2cpp::config::detail::TreeEntry> batch;
    const char* keys[] = {"k0", "k1", "k2", "k3"};
    for (const char* key : keys) {
        batch.push_back({"net", "tcp", key, "0"});
    }
    CHECK(config.SetMany(batch, &error));

    constexpr int kReaders = 8;
    constexpr int kReadsPerThread = 100000;
    // Hard bounds: a reader must never spin forever when the writer stalls.
    // Regression (2026-11-22): the loop used to exit only after the writer set
    // `stop`; when SetMany blocked, 8 readers burned ~800% CPU for 30+ minutes.
    constexpr int kMaxReadsPerThread = 5000000;
    constexpr auto kReaderGrace = std::chrono::seconds(5);
    constexpr auto kScenarioDeadline = std::chrono::seconds(20);
    constexpr int kUpdates = 100;

    std::atomic<bool> start{false};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> total_reads{0};
    std::atomic<std::uint64_t> torn_snapshots{0};
    std::atomic<std::uint64_t> invalid_snapshots{0};

    auto reader = [&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        const auto grace_deadline = std::chrono::steady_clock::now() + kReaderGrace;
        // At least kReadsPerThread reads, and keep reading until the writer is
        // done: the concurrency window must cover all 100 updates. The loop is
        // nevertheless bounded (target count + grace period + hard ceiling) so
        // a stalled writer can never turn the readers into an endless spin.
        for (int iteration = 0; iteration < kMaxReadsPerThread; ++iteration) {
            const auto snapshot = config.Acquire();
            if (!snapshot.valid()) {
                invalid_snapshots.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            const std::string first = snapshot.Get("net", "tcp", "k0");
            const std::string second = snapshot.Get("net", "tcp", "k1");
            const std::string third = snapshot.Get("net", "tcp", "k2");
            const std::string fourth = snapshot.Get("net", "tcp", "k3");
            // A snapshot is complete iff all four keys exist and agree.
            if (first.empty() || first != second || second != third || third != fourth) {
                torn_snapshots.fetch_add(1, std::memory_order_relaxed);
            }
            total_reads.fetch_add(1, std::memory_order_relaxed);
            if (iteration + 1 < kReadsPerThread) {
                continue;
            }
            if (stop.load(std::memory_order_acquire)) {
                break;
            }
            if ((iteration & 0x3FF) == 0 &&
                std::chrono::steady_clock::now() >= grace_deadline) {
                break;
            }
        }
    };

    // Hard safety net: if the writer (this thread) or any reader makes no
    // progress before kScenarioDeadline, fail fast with exit code 3 instead of
    // hanging the suite (the old structure hung for 30+ minutes in that case).
    std::atomic<bool> finished{false};
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + kScenarioDeadline;
        while (!finished.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr,
                             "FATAL: strong-atomic scenario exceeded %llds "
                             "(writer/reader stalled); failing fast\n",
                             static_cast<long long>(
                                 std::chrono::duration_cast<std::chrono::seconds>(
                                     kScenarioDeadline)
                                     .count()));
                std::fflush(stderr);
                std::_Exit(3);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    std::vector<std::thread> threads;
    threads.reserve(kReaders);
    for (int index = 0; index < kReaders; ++index) {
        threads.emplace_back(reader);
    }
    start.store(true, std::memory_order_release);

    // 100 whole-tree updates while the readers hammer Get().
    int applied = 0;
    for (int generation = 1; generation <= kUpdates; ++generation) {
        const std::string value = std::to_string(generation);
        std::vector<go2cpp::config::detail::TreeEntry> update;
        for (const char* key : keys) {
            update.push_back({"net", "tcp", key, value});
        }
        std::string update_error;
        if (!config.SetMany(update, &update_error)) {
            std::printf("update %d failed: %s\n", generation, update_error.c_str());
            CHECK(false);
            break;
        }
        ++applied;
    }
    stop.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }
    finished.store(true, std::memory_order_release);
    watchdog.join();

    CHECK(applied == kUpdates);
    CHECK(total_reads.load() >=
          static_cast<std::uint64_t>(kReaders) * kReadsPerThread);
    CHECK(invalid_snapshots.load() == 0);
    // The whole point of the feature: no reader ever saw a half-updated tree.
    CHECK(torn_snapshots.load() == 0);
    CHECK(config.Get("net", "tcp", "k0") == std::to_string(kUpdates));
    std::printf("atomic: readers=%d target_reads=%d reads=%llu torn=%llu invalid=%llu\n",
                kReaders, kReaders * kReadsPerThread,
                static_cast<unsigned long long>(total_reads.load()),
                static_cast<unsigned long long>(torn_snapshots.load()),
                static_cast<unsigned long long>(invalid_snapshots.load()));
}

// ---------------------------------------------------------------------------
// Scenario 3: mode is fixed after a successful Open
// ---------------------------------------------------------------------------
void TestFixedMode() {
    go2cpp_test::TempDir temporary("cfg-dir-mode");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    const std::string root = temporary.file("config");
    const std::string legacy = temporary.file("app.ini");
    CHECK(WriteText(legacy, "[net]\nport = 1\n"));

    DirectoryConfig directory_config;
    std::string error;
    CHECK(directory_config.Open(root, &error));
    CHECK(directory_config.Mode() == ConfigMode::kDirectory);
    const std::string first_root = directory_config.Root();

    // Second Open (same path, other directory, or a file) must fail loudly.
    error.clear();
    CHECK(!directory_config.Open(root, &error));
    CHECK(error.find("Open") != std::string::npos ||
          error.find("fixed") != std::string::npos ||
          error.find("mode") != std::string::npos);
    CHECK(!directory_config.Open(temporary.path(), &error));
    CHECK(!directory_config.Open(legacy, &error));
    // Mode and root are unchanged after the rejected calls.
    CHECK(directory_config.Mode() == ConfigMode::kDirectory);
    CHECK(directory_config.Root() == first_root);

    // A file-mode instance is likewise pinned.
    DirectoryConfig file_config;
    CHECK(file_config.Open(legacy, &error));
    CHECK(file_config.Mode() == ConfigMode::kFile);
    CHECK(!file_config.Open(root, &error));
    CHECK(file_config.Mode() == ConfigMode::kFile);

    // Open("") after a fixed mode also fails.
    CHECK(!file_config.Open(std::string(), &error));
}

// ---------------------------------------------------------------------------
// Scenario 4: compile-time project root + Open("") auto-creates config/
// ---------------------------------------------------------------------------
void TestCompileTimeRoot() {
    const std::string project_root = DirectoryConfig::CompileTimeProjectRoot();
    CHECK(!project_root.empty());
    // The macro must point at a real source tree, not an arbitrary cwd.
    CHECK(fs::is_regular_file(Join(project_root, "CMakeLists.txt")));
    CHECK(fs::is_directory(Join(project_root, "include")));

    // Open("") with an explicit override exercises the very same code path as
    // the compile-time default (join "config", create directories, read tree)
    // without polluting the source tree during tests.
    go2cpp_test::TempDir temporary("cfg-dir-root");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    DirectoryConfig::Options options;
    options.root_override = temporary.path();
    DirectoryConfig config(options);
    std::string error;
    CHECK(config.Open(std::string(), &error));
    CHECK(config.Mode() == ConfigMode::kDirectory);
    const std::string expected = Join(temporary.path(), "config");
    CHECK(config.Root() == expected);
    CHECK(fs::is_directory(expected));
    CHECK(config.Get("net", "tcp", "port", "fallback") == "fallback");
}

// ---------------------------------------------------------------------------
// Scenario 5: crash safety (stale temporary directories are cleaned up)
// ---------------------------------------------------------------------------
void TestCrashRecovery() {
    go2cpp_test::TempDir temporary("cfg-dir-crash");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    const std::string root = temporary.file("config");
    // Simulate a crash between "write new tree" and "rename": both the complete
    // new tree and a half-renamed old tree are left behind, plus a *.tmp file.
    CHECK(fs::create_directories(root + ".new/net"));
    CHECK(WriteText(Join(Join(root + ".new", "net"), "tcp.ini"), "[tcp]\nport = 999\n"));
    CHECK(fs::create_directories(root + ".old"));
    CHECK(fs::create_directories(Join(root, "net")));
    CHECK(WriteText(Join(Join(root, "net"), "tcp.ini"), "[tcp]\nport = 8080\n"));
    CHECK(WriteText(Join(Join(root, "net"), "tcp.ini.tmp"), "half-written"));

    DirectoryConfig config;
    std::string error;
    CHECK(config.Open(root, &error));
    CHECK(config.Mode() == ConfigMode::kDirectory);
    // Stale trees and the partial file are gone.
    CHECK(!fs::exists(root + ".new"));
    CHECK(!fs::exists(root + ".old"));
    CHECK(!fs::exists(Join(Join(root, "net"), "tcp.ini.tmp")));
    // The surviving tree is the complete old one (not the crashed new one).
    CHECK(config.Get("net", "tcp", "port") == "8080");

    // A subsequent Set must produce a complete, exchangeable tree again.
    CHECK(config.Set("net", "tcp", "port", "8081", &error));
    CHECK(config.Get("net", "tcp", "port") == "8081");
    CHECK(!fs::exists(root + ".new"));
    CHECK(!fs::exists(root + ".old"));
    CHECK(WriteText(Join(Join(root, "net"), "tcp.ini"), "[tcp]\nport = 8082\n"));
    CHECK(config.Reload(&error));
    CHECK(config.Get("net", "tcp", "port") == "8082");
}

// ---------------------------------------------------------------------------
// Scenario 6: legacy single-file mode
// ---------------------------------------------------------------------------
void TestLegacyFileMode() {
    go2cpp_test::TempDir temporary("cfg-dir-legacy");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    // IniFile enumeration helpers: the directory writer expands one INI file
    // through them, so their ordering contract is part of the feature.
    go2cpp::config::IniFile enumerated;
    CHECK(enumerated.Parse("[b]\nz = 1\n\n[a]\ny = 2\nx = 3\n"));
    const std::vector<go2cpp::config::IniFile::Entry> flattened = enumerated.Entries();
    CHECK(flattened.size() == 3);
    CHECK(flattened[0].section == "a" && flattened[0].key == "x");
    CHECK(flattened[1].section == "a" && flattened[1].key == "y");
    CHECK(flattened[2].section == "b" && flattened[2].key == "z");
    const std::vector<std::string> section_names = enumerated.SectionNames();
    CHECK(section_names.size() == 2);
    CHECK(section_names[0] == "a" && section_names[1] == "b");

    const std::string legacy = temporary.file("go2cpp.ini");
    CHECK(WriteText(legacy, "[net]\nport = 8080\n\n[log]\nlevel = Debug\n"));

    DirectoryConfig config;
    std::string error;
    CHECK(config.Open(legacy, &error));
    CHECK(config.Mode() == ConfigMode::kFile);
    // Legacy two-key read keeps the old IniFile semantics.
    CHECK(config.GetLegacy("net", "port") == "8080");
    CHECK(config.GetLegacy("net", "port", "fallback") == "8080");
    CHECK(config.GetLegacy("net", "missing", "fallback") == "fallback");
    // Three-key read works in file mode when module is empty.
    CHECK(config.Get("", "net", "port") == "8080");
    CHECK(config.Get("net", "net", "port", "fallback") == "fallback");
    CHECK(config.DeprecatedCalls() == 0);

    // File mode does not support Set (the old write path is Config::SaveToFile).
    error.clear();
    CHECK(!config.Set("net", "tcp", "port", "1", &error));
    CHECK(!error.empty());
    CHECK(config.GetLegacy("net", "port") == "8080");

    // In directory mode GetLegacy is a counted no-op returning the fallback.
    go2cpp_test::TempDir other("cfg-dir-legacy2");
    if (other.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    DirectoryConfig directory_config;
    CHECK(directory_config.Open(other.file("config"), &error));
    CHECK(directory_config.Set("net", "tcp", "port", "9090", &error));
    const std::uint64_t before = directory_config.DeprecatedCalls();
    CHECK(directory_config.GetLegacy("tcp", "port", "fallback") == "fallback");
    CHECK(directory_config.DeprecatedCalls() == before + 1);
    CHECK(directory_config.Get("net", "tcp", "port") == "9090");
}

// ---------------------------------------------------------------------------
// Scenario 7: Watch publishes a new snapshot and reports module/section
// ---------------------------------------------------------------------------
void TestWatch() {
    go2cpp_test::TempDir temporary("cfg-dir-watch");
    if (temporary.empty()) {
        std::printf("SKIP: cannot create temp dir\n");
        return;
    }
    const std::string root = temporary.file("config");
    DirectoryConfig config;
    std::string error;
    CHECK(config.Open(root, &error));
    CHECK(config.Set("net", "tcp", "port", "8080", &error));

    std::atomic<int> callback_count{0};
    std::mutex seen_mutex;
    std::string seen_module;
    std::string seen_section;
    const bool watching = config.Watch(
        [&](const ConfigChangeBatch& batch) {
            std::lock_guard<std::mutex> lock(seen_mutex);
            callback_count.fetch_add(1, std::memory_order_relaxed);
            for (const auto& change : batch) {
                seen_module = change.module;
                seen_section = change.section;
            }
        },
        &error);
    if (!watching) {
        std::printf("SKIP watch (no backend): %s\n", error.c_str());
        return;
    }
    CHECK(config.Watching());

    // External edit of a single section file (simulates an operator edit).
    CHECK(WriteText(Join(Join(root, "net"), "tcp.ini"), "[tcp]\nport = 4321\n"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline &&
           config.Get("net", "tcp", "port") != "4321") {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (config.Get("net", "tcp", "port") != "4321") {
        std::printf("watch diagnostic: last_error=%s watching=%d version=%llu\n",
                    config.LastError().c_str(), config.Watching() ? 1 : 0,
                    static_cast<unsigned long long>(config.Version()));
    }
    CHECK(config.Get("net", "tcp", "port") == "4321");
    CHECK(callback_count.load() > 0);
    {
        std::lock_guard<std::mutex> lock(seen_mutex);
        CHECK(seen_module == "net");
        CHECK(seen_section == "tcp");
    }

    config.StopWatch();
    CHECK(!config.Watching());
    // Reload(force=true) always publishes, so the version strictly advances.
    const std::uint64_t version_before = config.Version();
    CHECK(config.Reload(&error));
    CHECK(config.Version() == version_before + 1);
}

}  // namespace

int main() {
    TestDirectoryReadWrite();
    TestStrongAtomic();
    TestFixedMode();
    TestCompileTimeRoot();
    TestCrashRecovery();
    TestLegacyFileMode();
    TestWatch();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
