/**
 * @file test_half_close.cpp
 * @brief RelayPipe 半关闭（`Stream::ShutdownWrite`）回归测试。
 *
 * 覆盖：① socketpair 上 A→B EOF 后 B 端收到 FIN、反向仍可传输、Run 干净返回；
 *       ② 未实现 `ShutdownWrite` 的流保持旧行为（不发 FIN、half_closes=0）；
 *       ③ `PipeConfig::direct` 直通模式同样传播半关闭；④ 空数据流 EOF 也发 FIN。
 *
 * 构建（独立单文件，不改 CMake）：
 *   g++ -std=c++17 -O2 -Iinclude tests/relay/test_half_close.cpp \
 *       src/relay/relay_pipe.cpp -pthread -o /tmp/test_half_close
 */
#include "go2cpp/relay/relay_pipe.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <cstring>
#include <thread>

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

/// 基于 socketpair 的 Stream；`ShutdownWrite` 映射到 `shutdown(SHUT_WR)`。
class SocketStream : public go2cpp::relay::Stream {
public:
    explicit SocketStream(int fd) : m_fd(fd) {}
    ~SocketStream() override {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }

    go2cpp::streams::ReadResult Read(char* out, std::size_t size) override {
        const ssize_t n = ::read(m_fd, out, size);
        if (n > 0) {
            return {static_cast<std::size_t>(n), {}};
        }
        if (n == 0) {
            return {0, go2cpp::streams::IoEof()};
        }
        return {0, go2cpp::NewError("test: read failed")};
    }

    go2cpp::streams::WriteResult Write(const char* data,
                                       std::size_t size) override {
        const ssize_t n = ::write(m_fd, data, size);
        if (n >= 0) {
            return {static_cast<std::size_t>(n), {}};
        }
        return {0, go2cpp::NewError("test: write failed")};
    }

    go2cpp::ErrorPtr Close() override {
        if (m_fd >= 0) {
            ::shutdown(m_fd, SHUT_RDWR);
        }
        return {};
    }

    bool ShutdownWrite() override {
        return m_fd >= 0 && ::shutdown(m_fd, SHUT_WR) == 0;
    }

private:
    int m_fd;
};

/// 故意不覆写 `ShutdownWrite`，验证默认实现 = 旧行为。
class PlainStream final : public go2cpp::relay::Stream {
public:
    explicit PlainStream(int fd) : m_fd(fd) {}
    ~PlainStream() override {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }

    go2cpp::streams::ReadResult Read(char* out, std::size_t size) override {
        const ssize_t n = ::read(m_fd, out, size);
        if (n > 0) {
            return {static_cast<std::size_t>(n), {}};
        }
        if (n == 0) {
            return {0, go2cpp::streams::IoEof()};
        }
        return {0, go2cpp::NewError("test: plain read failed")};
    }

    go2cpp::streams::WriteResult Write(const char* data,
                                       std::size_t size) override {
        const ssize_t n = ::write(m_fd, data, size);
        if (n >= 0) {
            return {static_cast<std::size_t>(n), {}};
        }
        return {0, go2cpp::NewError("test: plain write failed")};
    }

    go2cpp::ErrorPtr Close() override {
        if (m_fd >= 0) {
            ::shutdown(m_fd, SHUT_RDWR);
        }
        return {};
    }

private:
    int m_fd;
};

struct Pair {
    int local{-1};
    int peer{-1};
};

Pair MakePair() {
    int fds[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        std::abort();
    }
    return {fds[0], fds[1]};
}

bool ReadFullPeer(int fd, char* buf, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t n = ::read(fd, buf + offset, size - offset);
        if (n <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(n);
    }
    return true;
}

/// @return >0 可读；0 超时；<0 出错。
int WaitPeerReadable(int fd, int timeout_ms) {
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    return ::poll(&pfd, 1, timeout_ms);
}

/**
 * @brief 半关闭正向/反向断言。
 * @param expect_fin 目的端是否应收到 FIN（即是否实现 `ShutdownWrite`）。
 */
void RunHalfCloseScenario(bool expect_fin, bool direct) {
    Pair a = MakePair();
    Pair b = MakePair();
    std::unique_ptr<go2cpp::relay::Stream> sa;
    std::unique_ptr<go2cpp::relay::Stream> sb;
    if (expect_fin) {
        sa = std::make_unique<SocketStream>(a.local);
        sb = std::make_unique<SocketStream>(b.local);
    } else {
        sa = std::make_unique<PlainStream>(a.local);
        sb = std::make_unique<PlainStream>(b.local);
    }
    go2cpp::relay::PipeConfig cfg;
    cfg.direct = direct;
    go2cpp::relay::RelayPipe pipe(sa.get(), sb.get(), cfg);
    go2cpp::ErrorPtr err;
    std::atomic<bool> ok{false};
    std::thread runner([&] { ok.store(pipe.Run(&err)); });

    Check(::write(a.peer, "hello", 5) == 5, "a_peer writes hello");
    Check(::shutdown(a.peer, SHUT_WR) == 0, "a_peer shuts down write");

    char buf[16] = {};
    Check(ReadFullPeer(b.peer, buf, 5), "b_peer receives hello");
    Check(std::memcmp(buf, "hello", 5) == 0, "forward payload integrity");

    if (expect_fin) {
        const bool fin_seen = WaitPeerReadable(b.peer, 5000) > 0;
        Check(fin_seen, "b_peer sees FIN");
        if (fin_seen) {
            char one = 0;
            Check(::read(b.peer, &one, 1) == 0, "b_peer reads EOF after FIN");
        }
    } else {
        Check(WaitPeerReadable(b.peer, 150) == 0,
              "no FIN without ShutdownWrite (legacy semantics)");
    }

    Check(::write(b.peer, "world", 5) == 5, "b_peer writes world");
    char rev[16] = {};
    Check(ReadFullPeer(a.peer, rev, 5), "a_peer receives world after half close");
    Check(std::memcmp(rev, "world", 5) == 0, "reverse payload integrity");

    Check(::shutdown(b.peer, SHUT_WR) == 0, "b_peer shuts down write");
    runner.join();
    Check(ok.load(), "Run returns true");
    const go2cpp::relay::PipeStats stats = pipe.Stats();
    Check(stats.a_to_b == 5, "a_to_b == 5");
    Check(stats.b_to_a == 5, "b_to_a == 5");
    Check(stats.half_closes == (expect_fin ? 2U : 0U), "half_closes count");
    ::close(a.peer);
    ::close(b.peer);
}

/// 空数据流：立即 EOF 也应发 FIN，且 half_closes 只在有 ShutdownWrite 时 +1。
void TestEmptyStreamFin(bool expect_fin) {
    Pair a = MakePair();
    Pair b = MakePair();
    std::unique_ptr<go2cpp::relay::Stream> sa;
    std::unique_ptr<go2cpp::relay::Stream> sb;
    if (expect_fin) {
        sa = std::make_unique<SocketStream>(a.local);
        sb = std::make_unique<SocketStream>(b.local);
    } else {
        sa = std::make_unique<PlainStream>(a.local);
        sb = std::make_unique<PlainStream>(b.local);
    }
    go2cpp::relay::RelayPipe pipe(sa.get(), sb.get(),
                                  go2cpp::relay::PipeConfig{});
    go2cpp::ErrorPtr err;
    std::atomic<bool> ok{false};
    std::thread runner([&] { ok.store(pipe.Run(&err)); });

    Check(::shutdown(a.peer, SHUT_WR) == 0, "empty: a_peer shuts down write");
    if (expect_fin) {
        const bool fin_seen = WaitPeerReadable(b.peer, 5000) > 0;
        Check(fin_seen, "empty: b_peer sees FIN");
        if (fin_seen) {
            char one = 0;
            Check(::read(b.peer, &one, 1) == 0, "empty: b_peer reads EOF");
        }
    } else {
        Check(WaitPeerReadable(b.peer, 150) == 0, "empty: no FIN");
    }
    Check(::shutdown(b.peer, SHUT_WR) == 0, "empty: b_peer shuts down write");
    runner.join();
    Check(ok.load(), "empty: Run returns true");
    Check(pipe.Stats().half_closes == (expect_fin ? 2U : 0U),
          "empty: half_closes");
    ::close(a.peer);
    ::close(b.peer);
}

}  // namespace

int main() {
    std::printf("[test] half-close: queued mode with ShutdownWrite\n");
    RunHalfCloseScenario(true, false);
    std::printf("[test] half-close: queued mode without ShutdownWrite\n");
    RunHalfCloseScenario(false, false);
    std::printf("[test] half-close: direct mode with ShutdownWrite\n");
    RunHalfCloseScenario(true, true);
    std::printf("[test] half-close: empty stream FIN\n");
    TestEmptyStreamFin(true);
    std::printf("[test] half-close: empty stream legacy\n");
    TestEmptyStreamFin(false);
    std::printf("test_half_close: checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
