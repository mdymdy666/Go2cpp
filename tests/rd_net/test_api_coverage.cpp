// Windows：本补测使用 POSIX socket 头（arpa/inet.h 等），Windows 构建下整文件跳过。
#if defined(_WIN32)
#include <cstdio>
int main() {
    std::printf("[SKIP] rd_net api coverage: POSIX-only\n");
    return 0;
}
#else

// rd_net public API 覆盖补测（验收补齐，POSIX 专用，不依赖第三方测试框架）。
// 覆盖项：DatagramSocket/StreamSocket::valid、StreamSocket::peer_endpoint、
// EventLoop::timer_count、EventLoop::AttachStream/Detach(StreamSocket&)、
// StreamProtocol 事件循环层 OnData/OnClosed/OnDetached、
// ProtocolContext::LocalEndpoint、RttEstimator::params，以及 AttachProtocol
// 预挂载顺序的行为契约（见 TestAttachOrderContractGap）。
#include "go2cpp/rd_net/event_loop.hpp"
#include "go2cpp/rd_net/protocol.hpp"
#include "go2cpp/rd_net/reliability.hpp"
#include "go2cpp/rd_net/socket.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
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

int MakeListener(std::uint16_t* port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 4) != 0) {
        ::close(fd);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    return fd;
}

bool WaitFor(const std::atomic<int>& flag, int want, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + ms(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (flag.load() >= want) {
            return true;
        }
        std::this_thread::sleep_for(ms(1));
    }
    return flag.load() >= want;
}

// ---- 1. DatagramSocket::valid ----
void TestDatagramValid() {
    auto opened = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
    CHECK(opened.ok());
    if (!opened.ok()) {
        return;
    }
    rd::net::DatagramSocket& socket = opened.value();
    CHECK(socket.valid());
    CHECK(socket.native_handle() != rd::net::kInvalidNativeHandle);
    socket.Close();
    CHECK(!socket.valid());
    socket.Close();  // 幂等
    CHECK(!socket.valid());
    CHECK(socket.native_handle() == rd::net::kInvalidNativeHandle);
}

// ---- 2. StreamSocket::valid + peer_endpoint ----
void TestStreamValidAndPeer() {
    std::uint16_t port = 0;
    const int listener = MakeListener(&port);
    CHECK(listener >= 0);
    if (listener < 0) {
        return;
    }
    auto opened = rd::net::StreamSocket::Open(rd::net::Endpoint{"127.0.0.1", port});
    CHECK(opened.ok());
    if (!opened.ok()) {
        ::close(listener);
        return;
    }
    rd::net::StreamSocket& stream = opened.value();
    const int peer = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    CHECK(peer >= 0);
    CHECK(stream.valid());
    const rd::net::Endpoint remote = stream.peer_endpoint();
    CHECK(remote.port == port);
    CHECK(!remote.host.empty());
    stream.Close();
    CHECK(!stream.valid());
    if (peer >= 0) {
        ::close(peer);
    }
}

// ---- 3. EventLoop::timer_count ----
void TestTimerCount() {
    auto created = rd::net::EventLoop::Create();
    CHECK(created.ok());
    if (!created.ok()) {
        return;
    }
    auto loop = std::move(created.value());
    const std::uint64_t first =
        loop->ScheduleAfter(std::chrono::hours(1), [] {});
    const std::uint64_t second =
        loop->ScheduleAfter(std::chrono::hours(1), [] {});
    CHECK(first >= 1);
    CHECK(second > first);
    CHECK(loop->timer_count() == 2);
    CHECK(loop->CancelTimer(first));
    CHECK(loop->timer_count() >= 1);  // 惰性删除：已取消项可能仍在堆中
    CHECK(loop->timer_count() <= 2);
    CHECK(!loop->CancelTimer(0));
}

// ---- 4/5. AttachStream + StreamProtocol 事件循环层 OnData/OnClosed/OnDetached ----
struct StreamProbe final : rd::net::StreamProtocol {
    std::atomic<int> data_calls{0};
    std::atomic<int> closed_calls{0};
    std::atomic<int> detached_calls{0};
    std::atomic<std::size_t> bytes{0};

    void OnData(rd::net::ByteView view) override {
        bytes.fetch_add(view.size);
        data_calls.fetch_add(1);
    }
    void OnClosed() override { closed_calls.fetch_add(1); }
    void OnDetached() override { detached_calls.fetch_add(1); }
};

void TestStreamAttachDataClosed() {
    std::uint16_t port = 0;
    const int listener = MakeListener(&port);
    CHECK(listener >= 0);
    if (listener < 0) {
        return;
    }
    auto opened = rd::net::StreamSocket::Open(rd::net::Endpoint{"127.0.0.1", port});
    CHECK(opened.ok());
    if (!opened.ok()) {
        ::close(listener);
        return;
    }
    rd::net::StreamSocket& stream = opened.value();
    const int peer = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    CHECK(peer >= 0);
    if (peer < 0) {
        return;
    }

    auto created = rd::net::EventLoop::Create();
    CHECK(created.ok());
    if (!created.ok()) {
        ::close(peer);
        return;
    }
    auto loop = std::move(created.value());
    StreamProbe probe;
    CHECK(loop->AttachStream(stream, &probe));
    CHECK(loop->attached_count() == 1);
    CHECK(loop->Detach(stream));
    CHECK(!loop->Detach(stream));
    CHECK(loop->attached_count() == 0);
    CHECK(loop->AttachStream(stream, &probe));

    std::thread runner([&loop] { loop->Run(); });
    const char payload[] = "hello";
    CHECK(::write(peer, payload, sizeof(payload) - 1) ==
          static_cast<ssize_t>(sizeof(payload) - 1));
    CHECK(WaitFor(probe.data_calls, 1, 2000));
    ::shutdown(peer, SHUT_WR);
    CHECK(WaitFor(probe.closed_calls, 1, 2000));
    loop->Stop();
    runner.join();
    CHECK(probe.bytes.load() == sizeof(payload) - 1);
    CHECK(probe.detached_calls.load() >= 1);
    ::close(peer);
}

// ---- 6. ProtocolContext::LocalEndpoint（直接挂载路径）----
struct DatagramProbe final : rd::net::Protocol {
    bool attached{false};
    int detached{0};
    int datagrams{0};
    std::uint16_t local_port{0};

    void OnAttached(rd::net::ProtocolContext& context) override {
        local_port = context.LocalEndpoint().port;
        attached = true;
    }
    void OnDatagram(rd::net::ProtocolContext&, rd::net::ByteView,
                    const rd::net::Endpoint&) override {
        ++datagrams;
    }
    void OnDetached(rd::net::ProtocolContext&, rd::net::DetachReason) override {
        ++detached;
    }
};

void TestProtocolContextLocalEndpoint() {
    auto opened = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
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
    DatagramProbe probe;
    auto attachment = rd::net::AttachProtocol(*loop, opened.value(), probe);
    CHECK(attachment != nullptr);
    CHECK(probe.attached);
    CHECK(probe.local_port == opened.value().local_endpoint().port);
    CHECK(probe.local_port != 0);
    attachment.reset();
    CHECK(probe.detached >= 1);
}

// ---- 7. 契约：先 AttachDatagram 再 AttachProtocol 也必须真正生效 ----
void TestAttachOrderContractGap() {
    auto opened = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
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
    DatagramProbe probe;
    // protocol.hpp 允许调用方先 AttachDatagram；修复 P1-1 后，替换 handler 必须
    // 给新桥接器补发 OnAttached，并且后续数据报要真正转发到协议层。
    CHECK(loop->AttachDatagram(opened.value(), nullptr));
    auto attachment = rd::net::AttachProtocol(*loop, opened.value(), probe);
    CHECK(attachment != nullptr);
    CHECK(probe.attached);
    if (attachment != nullptr) {
        auto sender = rd::net::DatagramSocket::Open(
            rd::net::Endpoint{"127.0.0.1", 0});
        CHECK(sender.ok());
        if (sender.ok()) {
            const std::uint8_t payload[] = {0x5a};
            CHECK(sender.value().SendTo(
                      rd::net::ByteView{payload, sizeof(payload)},
                      opened.value().local_endpoint(), nullptr) ==
                  rd::net::IoStatus::kOk);
        }
        loop->ScheduleAfter(ms(100), [&loop] { loop->Stop(); });
        loop->Run();
        CHECK(probe.datagrams == 1);
    }
    attachment.reset();
}

// ---- 8. RttEstimator::params ----
void TestRttParamsAccessor() {
    rd::net::RttParams params;
    params.initial_rto = ms(200);
    params.max_rto = ms(5000);
    rd::net::RttEstimator estimator(params);
    CHECK(estimator.params().initial_rto == ms(200));
    CHECK(estimator.params().max_rto == ms(5000));
    CHECK(estimator.rto() == ms(200));
    CHECK(!estimator.has_sample());
    estimator.OnSample(ms(400));
    CHECK(estimator.has_sample());
    CHECK(estimator.rto() >= ms(200));
    CHECK(estimator.rto() <= ms(5000));
    CHECK(estimator.rto() == estimator.rto());  // 幂等读取
}

}  // namespace

int main() {
    std::printf("== rd_net public API coverage (supplement) ==\n");
    TestDatagramValid();
    TestStreamValidAndPeer();
    TestTimerCount();
    TestStreamAttachDataClosed();
    TestProtocolContextLocalEndpoint();
    TestAttachOrderContractGap();
    TestRttParamsAccessor();
    std::printf("== checks=%d failures=%d ==\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
#endif  // !_WIN32
