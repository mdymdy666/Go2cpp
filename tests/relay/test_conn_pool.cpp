/**
 * @file test_conn_pool.cpp
 * @brief ConnPool 单测：复用/未命中/上限/过期/存活谓词/关闭回调。
 *
 * 构建（header-only，无需链接库）：
 *   g++ -std=c++17 -O2 -Wall -Wextra -Iinclude tests/relay/test_conn_pool.cpp \
 *       -pthread -o /tmp/test_conn_pool
 */
#include "go2cpp/relay/conn_pool.hpp"

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

struct FakeConn {
    int id;
    bool alive{true};
};

using Pool = go2cpp::relay::ConnPool<FakeConn>;
using TimePoint = std::chrono::steady_clock::time_point;

void TestReuse() {
    int next_id = 0;
    int closed = 0;
    TimePoint now{};
    Pool pool(go2cpp::relay::ConnPoolConfig{}, 
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              },
              [](const FakeConn& conn) { return conn.alive; },
              [&](std::shared_ptr<FakeConn>) { ++closed; },
              [&] { return now; });
    auto a = pool.Acquire("up1");
    Check(a != nullptr && a->id == 1, "first acquire creates conn 1");
    pool.Release("up1", a);
    Check(pool.IdleCount("up1") == 1, "idle count 1 after release");
    auto b = pool.Acquire("up1");
    Check(b.get() == a.get(), "second acquire reuses same object");
    const auto stats = pool.Stats();
    Check(stats.created == 1, "created == 1");
    Check(stats.hits == 1, "hits == 1");
    Check(stats.misses == 1, "misses == 1");
    Check(closed == 0, "no close on reuse");
    pool.Release("up1", b);
}

void TestKeyIsolation() {
    int next_id = 0;
    Pool pool(go2cpp::relay::ConnPoolConfig{},
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              });
    auto a = pool.Acquire("up1");
    pool.Release("up1", a);
    auto b = pool.Acquire("up2");
    Check(b->id == 2, "different key creates a new conn");
    pool.Release("up2", b);
}

void TestCapacityAndCloser() {
    int next_id = 0;
    int closed = 0;
    go2cpp::relay::ConnPoolConfig cfg;
    cfg.max_idle_per_key = 2;
    cfg.max_total_idle = 3;
    Pool pool(cfg,
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              },
              {},
              [&](std::shared_ptr<FakeConn>) { ++closed; });
    auto a = pool.Acquire("k");
    auto b = pool.Acquire("k");
    auto c = pool.Acquire("k");
    pool.Release("k", a);
    pool.Release("k", b);
    Check(pool.IdleCount("k") == 2, "per-key cap holds two");
    pool.Release("k", c);
    Check(pool.IdleCount("k") == 2, "third release is dropped");
    Check(closed == 1, "closer called for dropped conn");
    Check(pool.Stats().dropped == 1, "dropped stat == 1");
}

void TestExpiry() {
    int next_id = 0;
    TimePoint now{};
    go2cpp::relay::ConnPoolConfig cfg;
    cfg.idle_timeout = std::chrono::milliseconds(100);
    Pool pool(cfg,
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              },
              {}, {}, [&] { return now; });
    auto a = pool.Acquire("k");
    pool.Release("k", a);
    now += std::chrono::milliseconds(101);
    auto b = pool.Acquire("k");
    Check(b->id == 2, "expired conn is not reused");
    Check(pool.Stats().expired == 1, "expired stat == 1");
    Check(pool.Stats().hits == 0, "no hit on expired");
}

void TestStale() {
    int next_id = 0;
    TimePoint now{};
    Pool pool(go2cpp::relay::ConnPoolConfig{},
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              },
              [](const FakeConn& conn) { return conn.alive; },
              {}, [&] { return now; });
    auto a = pool.Acquire("k");
    a->alive = false;
    pool.Release("k", a);
    auto b = pool.Acquire("k");
    Check(b->id == 2, "stale conn replaced");
    Check(pool.Stats().stale == 1, "stale stat == 1");
}

void TestPurge() {
    int next_id = 0;
    TimePoint now{};
    go2cpp::relay::ConnPoolConfig cfg;
    cfg.idle_timeout = std::chrono::milliseconds(10);
    Pool pool(cfg,
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              },
              {}, {}, [&] { return now; });
    pool.Release("a", pool.Acquire("a"));
    pool.Release("b", pool.Acquire("b"));
    now += std::chrono::milliseconds(11);
    pool.PurgeExpired();
    Check(pool.IdleCount() == 0, "purge removes all expired");
    Check(pool.Stats().expired == 2, "purge expired stat == 2");
}

void TestConcurrent() {
    std::atomic<int> next_id{0};
    Pool pool(go2cpp::relay::ConnPoolConfig{},
              [&](const std::string&) {
                  return std::make_shared<FakeConn>(FakeConn{++next_id});
              });
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < 1000; ++i) {
                const std::string key = "k" + std::to_string((i + t) % 4);
                auto conn = pool.Acquire(key);
                if (i % 3 == 0) {
                    pool.Release(key, conn);
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    const auto stats = pool.Stats();
    Check(stats.created >= 1, "concurrent: created >= 1");
    Check(stats.hits + stats.misses == 4000, "concurrent: acquire accounting");
}

}  // namespace

int main() {
    std::printf("[test] conn_pool: reuse\n");
    TestReuse();
    std::printf("[test] conn_pool: key isolation\n");
    TestKeyIsolation();
    std::printf("[test] conn_pool: capacity + closer\n");
    TestCapacityAndCloser();
    std::printf("[test] conn_pool: expiry\n");
    TestExpiry();
    std::printf("[test] conn_pool: stale\n");
    TestStale();
    std::printf("[test] conn_pool: purge\n");
    TestPurge();
    std::printf("[test] conn_pool: concurrent\n");
    TestConcurrent();
    std::printf("test_conn_pool: checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
