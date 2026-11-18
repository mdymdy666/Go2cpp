// rd_net P2 修复回归测试（POSIX）：poll 超时饱和、fd 快照（generation）、
// SocketOptions/DialOptions 的 uint32 缓冲字节数有界转换。
//
// 运行：ctest --test-dir .build-t4-rdnetfix -R rd_net_p2 --output-on-failure
#if defined(_WIN32)
#include <cstdio>
int main() {
    std::printf("[SKIP] rd_net p2 hardening: POSIX-only\n");
    return 0;
}
#else

#include "go2cpp/rd_net/event_loop.hpp"
#include "go2cpp/rd_net/protocol.hpp"
#include "go2cpp/rd_net/socket.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <thread>
#include <utility>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            ++g_failures;                                                        \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                        \
    } while (false)

using ms = std::chrono::milliseconds;

// ---- 1. poll 超时：先除后加 + 饱和钳制（P2：旧 `(us+999)` 有符号溢出 UB）----
void TestPollTimeoutSaturation() {
    using rd::net::detail::PollTimeoutMsFromMicros;
    CHECK(PollTimeoutMsFromMicros(0, 60000) == 0);
    CHECK(PollTimeoutMsFromMicros(-1, 60000) == 0);
    CHECK(PollTimeoutMsFromMicros(1, 60000) == 1);
    CHECK(PollTimeoutMsFromMicros(999, 60000) == 1);    // 向上取整
    CHECK(PollTimeoutMsFromMicros(1000, 60000) == 1);   // 整除
    CHECK(PollTimeoutMsFromMicros(1001, 60000) == 2);   // 向上取整
    CHECK(PollTimeoutMsFromMicros(1234567, 60000) == 1235);
    CHECK(PollTimeoutMsFromMicros(60000LL * 1000 - 1, 60000) == 60000);
    CHECK(PollTimeoutMsFromMicros(60000LL * 1000, 60000) == 60000);
    CHECK(PollTimeoutMsFromMicros(60000LL * 1000 + 1, 60000) == 60000);
    // 旧实现 (LLONG_MAX + 999) 溢出为 UB；新实现必须稳定钳到上限。
    CHECK(PollTimeoutMsFromMicros(std::numeric_limits<long long>::max(), 60000) ==
          60000);
    CHECK(PollTimeoutMsFromMicros(
              std::numeric_limits<long long>::max() - 998, 60000) == 60000);
    CHECK(PollTimeoutMsFromMicros(std::numeric_limits<long long>::max(),
                                  std::numeric_limits<int>::max()) ==
          std::numeric_limits<int>::max());
}

// ---- 2. 生产路径：100 年后的定时器被钳到 60s，Stop 必须能及时唤醒 ----
void TestHugeTimerDoesNotStall() {
    auto created = rd::net::EventLoop::Create();
    CHECK(created.ok());
    if (!created.ok()) {
        return;
    }
    auto loop = std::move(created.value());
    loop->ScheduleAfter(std::chrono::hours(24 * 365 * 100), [] {});
    const auto started = std::chrono::steady_clock::now();
    std::thread stopper([&loop] {
        std::this_thread::sleep_for(ms(30));
        loop->Stop();
    });
    loop->Run();
    stopper.join();
    const auto elapsed = std::chrono::duration_cast<ms>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    CHECK(elapsed < 2000);
}

// ---- 3. uint32 缓冲字节数 > INT_MAX：必须显式报错，不得截断成负数 ----
void TestBufferOptionBound() {
    {
        rd::net::SocketOptions options;
        options.recv_buffer_bytes = 0x80000000u;
        auto opened = rd::net::DatagramSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 0}, options);
        CHECK(!opened.ok());
        if (!opened.ok()) {
            CHECK(opened.status() == rd::net::IoStatus::kInvalid);
            CHECK(opened.system_error() == EOVERFLOW);
        }
    }
    {
        rd::net::SocketOptions options;
        options.send_buffer_bytes = 0xFFFFFFFFu;
        auto opened = rd::net::DatagramSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 0}, options);
        CHECK(!opened.ok());
        if (!opened.ok()) {
            CHECK(opened.status() == rd::net::IoStatus::kInvalid);
            CHECK(opened.system_error() == EOVERFLOW);
        }
    }
    {
        rd::net::DialOptions options;
        options.recv_buffer_bytes = 0x80000001u;
        auto opened = rd::net::StreamSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 9}, options);
        CHECK(!opened.ok());
        if (!opened.ok()) {
            CHECK(opened.status() == rd::net::IoStatus::kInvalid);
            CHECK(opened.system_error() == EOVERFLOW);
        }
    }
    {
        rd::net::DialOptions options;
        options.send_buffer_bytes = 0xFFFFFFFFu;
        auto opened = rd::net::StreamSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 9}, options);
        CHECK(!opened.ok());
        if (!opened.ok()) {
            CHECK(opened.status() == rd::net::IoStatus::kInvalid);
            CHECK(opened.system_error() == EOVERFLOW);
        }
    }
    {
        // 边界内的合法值仍必须成功打开。
        rd::net::SocketOptions options;
        options.recv_buffer_bytes = 1u << 20;
        options.send_buffer_bytes = 1u << 20;
        auto opened = rd::net::DatagramSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 0}, options);
        CHECK(opened.ok());
        if (opened.ok()) {
            CHECK(opened.value().valid());
        }
    }
}

struct CountingProbe final : rd::net::Protocol {
    int datagrams{0};
    void OnAttached(rd::net::ProtocolContext&) override {}
    void OnDatagram(rd::net::ByteView, const rd::net::Endpoint&) override {
        ++datagrams;
    }
    void OnDetached(rd::net::ProtocolContext&, rd::net::DetachReason) override {}
};

// ---- 4. 轮询前校验：已关闭但未 Detach 的 fd 不得进入 poll 集合 ----
void TestStaleFdSkippedBeforePoll() {
    auto opened = rd::net::DatagramSocket::Open(
        rd::net::Endpoint{"127.0.0.1", 0});
    CHECK(opened.ok());
    if (!opened.ok()) {
        return;
    }
    auto created = rd::net::EventLoop::Create();
    CHECK(created.ok());
    if (!created.ok()) {
        return;
    }
    auto loop = std::move(created.value());
    CountingProbe probe;
    CHECK(loop->AttachDatagram(opened.value(), &probe));
    // 违反「socket 存活到 Detach」的约定：close 但不 Detach。
    opened.value().Close();
    CHECK(!opened.value().valid());
    loop->ScheduleAfter(ms(30), [&loop] { loop->Stop(); });
    loop->Run();
    // 新行为：轮询前识别 fd 无效 → 本轮跳过该槽位（不静默摘除，回收仍归用户）。
    CHECK(loop->attached_count() == 1);
    CHECK(loop->Detach(opened.value()));
    CHECK(loop->attached_count() == 0);
    CHECK(probe.datagrams == 0);
}

// fd 复用场景：A 的回调里 Detach+Close B，并立刻开新 socket C（复用 B 的 fd 与
// slot）；旧实现会把 B 在本轮 poll 的 revents 派发给 C，新实现靠 generation 丢弃。
struct ReuseScenario final : rd::net::Protocol {
    rd::net::EventLoop* loop{nullptr};
    rd::net::DatagramSocket* stale{nullptr};
    std::optional<rd::net::DatagramSocket>* fresh{nullptr};
    rd::net::Protocol* fresh_handler{nullptr};
    int phase{0};
    int a_datagrams{0};
    int stale_fd{-1};
    int fresh_fd{-1};
    int fresh_datagrams{0};
    int fresh_phase{-1};

    void OnAttached(rd::net::ProtocolContext&) override {}
    void OnDetached(rd::net::ProtocolContext&, rd::net::DetachReason) override {}
    void OnDatagram(rd::net::ByteView, const rd::net::Endpoint&) override {
        ++a_datagrams;
        if (phase != 0 || fresh == nullptr || stale == nullptr) {
            return;
        }
        phase = 1;
        stale_fd = stale->fd();
        (void)loop->Detach(*stale);
        stale->Close();
        auto opened = rd::net::DatagramSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 0});
        if (opened.ok()) {
            *fresh = std::move(opened.value());
            fresh_fd = (*fresh)->fd();
            (void)loop->AttachDatagram(**fresh, fresh_handler);
            auto sender = rd::net::DatagramSocket::Open(
                rd::net::Endpoint{"127.0.0.1", 0});
            if (sender.ok()) {
                const std::uint8_t payload[] = {0x42};
                (void)sender.value().SendTo(
                    rd::net::ByteView{payload, sizeof(payload)},
                    (*fresh)->local_endpoint(), nullptr);
            }
        }
        // 下一 tick 的 Post 阶段把 phase 推到 2；若旧实现本轮就派发 C，
        // C 观察到的 phase 仍是 1。
        loop->Post([this] { phase = 2; });
    }
};

struct PhaseProbe final : rd::net::Protocol {
    ReuseScenario* scenario{nullptr};
    void OnAttached(rd::net::ProtocolContext&) override {}
    void OnDetached(rd::net::ProtocolContext&, rd::net::DetachReason) override {}
    void OnDatagram(rd::net::ByteView, const rd::net::Endpoint&) override {
        if (scenario != nullptr) {
            ++scenario->fresh_datagrams;
            scenario->fresh_phase = scenario->phase;
        }
    }
};

void TestFdReuseGeneration() {
    auto a = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
    auto b = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
    CHECK(a.ok());
    CHECK(b.ok());
    if (!a.ok() || !b.ok()) {
        return;
    }
    auto created = rd::net::EventLoop::Create();
    CHECK(created.ok());
    if (!created.ok()) {
        return;
    }
    auto loop = std::move(created.value());
    ReuseScenario scenario;
    PhaseProbe fresh_probe;
    std::optional<rd::net::DatagramSocket> fresh;
    scenario.loop = loop.get();
    scenario.stale = &b.value();
    scenario.fresh = &fresh;
    scenario.fresh_handler = &fresh_probe;
    fresh_probe.scenario = &scenario;
    CHECK(loop->AttachDatagram(a.value(), &scenario));
    CHECK(loop->AttachDatagram(b.value(), nullptr));

    auto sender = rd::net::DatagramSocket::Open(
        rd::net::Endpoint{"127.0.0.1", 0});
    CHECK(sender.ok());
    if (sender.ok()) {
        const std::uint8_t payload[] = {0x11};
        CHECK(sender.value().SendTo(rd::net::ByteView{payload, sizeof(payload)},
                                    a.value().local_endpoint(), nullptr) ==
              rd::net::IoStatus::kOk);
        CHECK(sender.value().SendTo(rd::net::ByteView{payload, sizeof(payload)},
                                    b.value().local_endpoint(), nullptr) ==
              rd::net::IoStatus::kOk);
    }
    loop->ScheduleAfter(ms(300), [&loop] { loop->Stop(); });
    loop->Run();

    CHECK(scenario.a_datagrams == 1);
    CHECK(scenario.stale_fd >= 0);
    CHECK(scenario.fresh_fd == scenario.stale_fd);  // fd 确实被内核复用
    CHECK(scenario.fresh_datagrams >= 1);
    // 新实现：旧 poll 项被 generation 丢弃，C 在下一 tick（Post 之后）才被派发。
    CHECK(scenario.fresh_phase == 2);

    CHECK(loop->Detach(a.value()));
    if (fresh.has_value()) {
        CHECK(loop->Detach(*fresh));
    }
}

}  // namespace

int main() {
    std::printf("== rd_net P2 hardening tests ==\n");
    TestPollTimeoutSaturation();
    TestHugeTimerDoesNotStall();
    TestBufferOptionBound();
    TestStaleFdSkippedBeforePoll();
    TestFdReuseGeneration();
    std::printf("== checks=%d failures=%d ==\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
#endif  // !_WIN32
