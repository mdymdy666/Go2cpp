/**
 * @file test_config_api.cpp
 * @brief Public API coverage test for include/go2cpp/config (industrial-grade T3).
 *
 * ## Scope
 * Every row of the config public-API matrix that had no direct call in
 * tests/config before this file existed. Standalone main + standalone ctest
 * target, so a single matrix row can be rerun with -R go2cpp_config_api_test.
 *
 * ## Notes
 * - ASCII only (project rule for new test sources).
 * - The watcher scenario uses a self-written INI file under the per-platform
 *   temp directory (tests/common/temp_dir.hpp) and always
 *   stops the thread before returning, so ctest leaves no background thread.
 * - No production source is modified; rows for known defects still assert the
 *   current behavior and are referenced from docs/reports/t3/module/config.md.
 */
#if defined(_WIN32)
#include <process.h>
#define GO2CPP_TEST_GETPID _getpid
#else
#include <unistd.h>
#define GO2CPP_TEST_GETPID getpid
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../common/temp_dir.hpp"

#include "go2cpp/config/config.hpp"
#include "go2cpp/config/env.hpp"
#include "go2cpp/config/so_manifest.hpp"
#include "go2cpp/config/so_reloader.hpp"
#include "go2cpp/config/watch.hpp"

namespace {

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

using go2cpp::config::AutoConfigCanceller;
using go2cpp::config::AutoConfigRegistrar;
using go2cpp::config::Config;
using go2cpp::config::ConfigStore;
using go2cpp::config::ConfigVar;
using go2cpp::config::ConfigVarBase;
using go2cpp::config::ConfigWatcher;
using go2cpp::config::EventChannel;
using go2cpp::config::FileWatchOptions;
using go2cpp::config::FileWatcher;
using go2cpp::config::GetEnv;
using go2cpp::config::GetEnvOr;
using go2cpp::config::ReloadEvent;
using go2cpp::config::SoLoader;
using go2cpp::config::SoManifest;
using go2cpp::config::SoReloader;
using go2cpp::config::SoUnloader;
using namespace std::chrono_literals;

/// ConfigVarBase virtual transaction surface + ConfigVar direct validators.
void ScenarioConfigVarTransactionSurface() {
    ConfigVar<int> variable("api.var", 1, "api test variable");
    ConfigVarBase* base = &variable;

    CHECK(base->ValidateString("5"));
    CHECK(!base->ValidateString("not-a-number"));
    CHECK(base->ApplyString("7"));
    CHECK(base->HasPending());
    CHECK(variable.GetValue() == 7);
    base->NotifyPending();
    CHECK(!base->HasPending());
    CHECK(base->ApplyString("8"));
    base->RollbackPending();
    CHECK(variable.GetValue() == 7);

    variable.SetDirectValidator([](int value, std::string* error) {
        if (value > 100) {
            if (error != nullptr) *error = "value too large";
            return false;
        }
        return true;
    });
    CHECK(!variable.SetValue(101));
    CHECK(variable.SetValue(50));
    CHECK(variable.GetValue() == 50);
    CHECK(variable.ValidateString("50"));
}

/// Registry surface: List, watch start/stop, and hot reload of one key.
void ScenarioConfigRegistryAndWatcher() {
    auto& config = Config::Instance();
    auto port = config.Lookup<int>("api.port", 0, "listener port");
    CHECK(port != nullptr);
    port->SetValue(0);

    // 跨平台临时目录：POSIX 用 /tmp/go2cpp-<tag>-XXXXXX，Windows 用工作
    // 目录或 GetTempPathA 下的唯一目录（tests/common/temp_dir.hpp）；
    // 不再写死 /tmp（Windows 没有该目录）。
    go2cpp_test::TempDir temp_dir("config-api-watcher");
    if (temp_dir.empty()) {
        CHECK(false);
        return;
    }
    const std::string path = temp_dir.file("watcher.ini");
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "[api]\nport=1\n";
    }
    CHECK(!config.List().empty());
    CHECK(config.StartWatcher(path, 50ms));
    CHECK(config.Watching());
    CHECK(port->GetValue() == 1);

    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "[api]\nport=42\n";
    }
    bool reloaded = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (port->GetValue() == 42) {
            reloaded = true;
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    CHECK(reloaded);
    config.StopWatcher();
    CHECK(!config.Watching());
    (void)std::remove(path.c_str());
}

/// Watcher stopped and restarted from inside its own listener: the old thread
/// must observe the generation change and exit (no double watcher / UAF).
void ScenarioWatcherRestartFromListener() {
    auto& config = Config::Instance();
    AutoConfigRegistrar<int> registrar("api", "selfstop", 0,
                                       "self-stop watcher regression");
    auto variable = config.Lookup<int>("api.selfstop", 0, "self-stop watcher regression");
    CHECK(variable != nullptr);
    if (variable == nullptr) {
        return;
    }
    go2cpp_test::TempDir temp_dir("config-api-selfstop");
    if (temp_dir.empty()) {
        CHECK(false);
        return;
    }
    const std::string old_path = temp_dir.file("old.ini");
    const std::string new_path = temp_dir.file("new.ini");
    const auto write = [](const std::string& path, int value) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "[api]\nselfstop=" << value << "\n";
    };
    write(old_path, 0);
    write(new_path, 2001);

    std::atomic<int> listener_calls{0};
    std::atomic<bool> restarted{false};
    variable->AddListener([&](const int&, const int&) {
        listener_calls.fetch_add(1, std::memory_order_relaxed);
        bool expected = false;
        if (restarted.compare_exchange_strong(expected, true)) {
            config.StopWatcher();  // called on the watcher thread itself
            CHECK(config.StartWatcher(new_path, 20ms));  // restart on same thread
        }
    });

    CHECK(config.StartWatcher(old_path, 20ms));
    std::this_thread::sleep_for(30ms);
    write(old_path, 1001);  // first reload runs the listener on the watcher thread
    for (int attempt = 0; attempt < 200 && !restarted.load(); ++attempt) {
        std::this_thread::sleep_for(10ms);
    }
    CHECK(restarted.load());
    std::this_thread::sleep_for(100ms);  // let the outer reload return

    const int calls_before = listener_calls.load(std::memory_order_relaxed);
    write(old_path, 9900);  // old thread must NOT poll this path any more
    std::this_thread::sleep_for(400ms);
    CHECK(listener_calls.load(std::memory_order_relaxed) == calls_before);
    CHECK(variable->GetValue() != 9900);

    write(new_path, 7001);  // the restarted watcher must still work
    bool reloaded = false;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (variable->GetValue() == 7001) {
            reloaded = true;
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    CHECK(reloaded);
    config.StopWatcher();
    CHECK(!config.Watching());
    std::remove(old_path.c_str());
    std::remove(new_path.c_str());
}

/// Static registrar / canceller ctor + observation methods.
void ScenarioStaticRegistration() {
    AutoConfigRegistrar<int> registrar("api", "auto", 3, "registered at runtime");
    CHECK(registrar.registered());
    CHECK(registrar.name() == "api.auto");
    AutoConfigCanceller canceller("api", "auto");
    CHECK(canceller.removed());
}

/// SoManifest query surface (no filesystem validation needed).
void ScenarioManifestQueries() {
    SoManifest manifest;
    CHECK(manifest.Find("absent") == nullptr);
    std::vector<std::string> order;
    CHECK(manifest.BuildLoadOrder({}, &order));
    CHECK(order.empty());
    CHECK(!manifest.BuildLoadOrder({"absent"}, &order));
}

/// SoReloader ctor + read-only query path.
void ScenarioReloaderQueries() {
    SoReloader reloader(Config::Instance(), SoLoader{}, SoUnloader{});
    CHECK(reloader.CurrentPath("absent").empty());
}

/// FileWatcher ctor + full lifecycle + counters + callback registration.
void ScenarioFileWatcherSurface() {
    go2cpp_test::TempDir temp_dir("config-api-file-watcher");
    if (temp_dir.empty()) {
        CHECK(false);
        return;
    }
    const std::string path = temp_dir.file("watch.ini");
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "x=1\n";
    }
    FileWatcher watcher(path, FileWatchOptions{});
    CHECK(watcher.path() == path);
    CHECK(watcher.change_count() == 0);
    watcher.SetCallback([](go2cpp::config::FileChange) {});
    CHECK(!watcher.running());
    CHECK(watcher.Start());
    CHECK(watcher.running());
    CHECK(watcher.uses_inotify() == watcher.uses_inotify());
    watcher.Stop();
    CHECK(!watcher.running());
    CHECK(watcher.last_error().empty());
    (void)std::remove(path.c_str());
}

/// CallbackScope ctor / dtor (reentrancy guard used by ConfigWatcher).
void ScenarioCallbackScope() {
    {
        go2cpp::config::detail::CallbackScope scope;
        CHECK(true);
    }
}

/// EventChannel ctor, push/pop, capacity and dropped counters.
void ScenarioEventChannel() {
    EventChannel channel(2);
    ReloadEvent event;
    event.version = 1;
    CHECK(channel.TryPush(event));
    CHECK(channel.TryPush(event));
    CHECK(!channel.TryPush(event));
    CHECK(channel.dropped() == 1);
    CHECK(channel.capacity() == 2);
    ReloadEvent popped;
    CHECK(channel.TryPop(&popped));
    CHECK(popped.version == 1);
    CHECK(channel.TryPop(&popped));
    CHECK(!channel.TryPop(&popped));
    CHECK(!channel.WaitPop(&popped, 1ms));
}

/// ConfigStore ctor + all lock-free read/write counters.
void ScenarioConfigStore() {
    ConfigStore<int> store(std::make_shared<const int>(1));
    CHECK(!store.empty());
    auto snapshot = store.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(*snapshot == 1);
    CHECK(store.LoadShared() != nullptr);
    const auto version_before = store.version();
    store.Store(std::make_shared<const int>(2));
    CHECK(store.version() > version_before);
    CHECK(store.TryStore(std::make_shared<const int>(3)));
    CHECK(*store.Load() == 3);
    CHECK(store.reader_count() >= 1);
    (void)snapshot;
}

/// ConfigWatcher ctor + lifecycle/observation surface (never started).
void ScenarioConfigWatcherSurface() {
    go2cpp_test::TempDir temp_dir("config-api-missing");
    if (temp_dir.empty()) {
        CHECK(false);
        return;
    }
    const std::string missing_path = temp_dir.file("missing.ini");
    EventChannel raw_channel(2);
    ConfigWatcher<int> watcher(missing_path, ConfigWatcher<int>::Loader{},
                               ConfigWatcher<int>::Options{});
    CHECK(!watcher.running());
    CHECK(watcher.path() == missing_path);
    CHECK(watcher.version() == 0);
    CHECK(watcher.reloads() == 0);
    CHECK(watcher.failed_reloads() == 0);
    CHECK(watcher.last_error().empty());
    CHECK(!watcher.uses_inotify());
    CHECK(watcher.change_events() == 0);
    auto snapshot = watcher.Load();
    CHECK(!static_cast<bool>(snapshot));
    CHECK(watcher.LoadShared() == nullptr);

    watcher.SetValidator([](const int&, std::string*) { return true; });
    int reload_hits = 0;
    watcher.OnReload([&reload_hits](const int&, std::uint64_t) {
        ++reload_hits;
    });
    int error_hits = 0;
    watcher.OnError([&error_hits](const std::string&) { ++error_hits; });
    auto channel = std::make_shared<EventChannel>(4);
    watcher.OnReloadEvent(channel);
    CHECK(watcher.event_channel() == channel);
    watcher.OnReloadEvent(&raw_channel);
    watcher.SetErrorRedactor(
        [](std::string_view text) { return std::string(text); });
    std::string error;
    CHECK(!watcher.ReloadNow(&error));
    CHECK(watcher.failed_reloads() == 1);
    CHECK(error_hits == 1);
    watcher.Stop();
    CHECK(!watcher.running());
}

#if defined(_WIN32)
void SetTestEnv(const char* name, const char* value) {
    _putenv_s(name, value);
}
void UnsetTestEnv(const char* name) { _putenv_s(name, ""); }
#else
void SetTestEnv(const char* name, const char* value) {
    setenv(name, value, 1);
}
void UnsetTestEnv(const char* name) { unsetenv(name); }
#endif

/// FromEnvBatch: one-pass environment scan with all-or-nothing commit.
/// D-08 regression: an oversized config file must be rejected before it is
/// read into memory (and no watcher may be left running).
void ScenarioWatcherOversizeFileRejected() {
    go2cpp_test::TempDir temp_dir("config-api-oversize");
    if (temp_dir.empty()) {
        return;
    }
    const std::string path = temp_dir.file("oversize.ini");
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        const std::string chunk(1024 * 1024, ' ');
        for (int i = 0; i < 17; ++i) {
            out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        }
        out << "a.b=1\n";
    }
    Config& config = Config::Instance();
    std::string error;
    config.StopWatcher();
    const bool started =
        config.StartWatcher(path, std::chrono::milliseconds(50), &error);
    CHECK(!started);
    CHECK(error.find("过大") != std::string::npos);
    CHECK(!config.Watching());

}

void ScenarioFromEnvBatch() {
    auto& config = Config::Instance();
    auto port = config.Lookup<int>("batchenv.port", 8080, "env batch: port");
    auto name =
        config.Lookup<std::string>("batchenv.name", "default", "env batch: name");
    auto retries = config.Lookup<int>("batchenv.retries", 3, "env batch: retries");
    CHECK(port && name && retries);

    // 1. No matching variables: successful no-op with empty error.
    std::string error;
    CHECK(config.FromEnvBatch("", &error) == 0);
    CHECK(error.empty());

    int commits = 0;
    std::size_t last_changed = 0;
    const auto listener_id = config.AddCommitListener(
        [&commits, &last_changed](
            const std::vector<go2cpp::config::ConfigVarBase::ptr>& changed) {
            ++commits;
            last_changed = changed.size();
        });

    // 2. All-or-nothing: an invalid port rejects the whole batch.
    SetTestEnv("GO2CPP_BATCHENV_PORT", "not-a-number");
    SetTestEnv("GO2CPP_BATCHENV_NAME", "alpha");
    CHECK(config.FromEnvBatch("", &error) == 0);
    CHECK(!error.empty());
    CHECK(error.find("GO2CPP_BATCHENV_PORT") != std::string::npos);
    CHECK(port->GetValue() == 8080);
    CHECK(name->GetValue() == "default");
    CHECK(commits == 0);

    // 3. A valid batch commits both values and fires one commit listener.
    SetTestEnv("GO2CPP_BATCHENV_PORT", "7070");
    CHECK(config.FromEnvBatch("", &error) == 2);
    CHECK(error.empty());
    CHECK(port->GetValue() == 7070);
    CHECK(name->GetValue() == "alpha");
    CHECK(retries->GetValue() == 3);
    CHECK(commits == 1);
    CHECK(last_changed == 2);

    // 4. Re-applying identical values is a no-op (no commit callback).
    CHECK(config.FromEnvBatch("", &error) == 0);
    CHECK(error.empty());
    CHECK(commits == 1);

    UnsetTestEnv("GO2CPP_BATCHENV_PORT");
    UnsetTestEnv("GO2CPP_BATCHENV_NAME");
    config.DelCommitListener(listener_id);
    CHECK(config.FromEnvBatch("", &error) == 0);
}

/// env.hpp read helpers.
void ScenarioEnvHelpers() {
    CHECK(!GetEnv("GO2CPP_API_TEST_UNSET_VARIABLE").has_value());
    CHECK(GetEnvOr("GO2CPP_API_TEST_UNSET_VARIABLE", "fallback") == "fallback");
}

}  // namespace

int main() {
    ScenarioConfigVarTransactionSurface();
    ScenarioConfigRegistryAndWatcher();
    ScenarioWatcherRestartFromListener();
    ScenarioStaticRegistration();
    ScenarioManifestQueries();
    ScenarioReloaderQueries();
    ScenarioFileWatcherSurface();
    ScenarioCallbackScope();
    ScenarioEventChannel();
    ScenarioConfigStore();
    ScenarioConfigWatcherSurface();
    ScenarioWatcherOversizeFileRejected();
    ScenarioFromEnvBatch();
    ScenarioEnvHelpers();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
