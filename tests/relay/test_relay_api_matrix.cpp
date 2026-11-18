/**
 * @file test_relay_api_matrix.cpp
 * @brief Public-API coverage gap test (added by T3 relay review).
 *
 * Covers the two relay public methods that no other test calls directly:
 * - Stream::NativeFd() default implementation (returns -1);
 * - SplicePipe::UnsupportedReason() and SplicePipe::Config().
 *
 * ASCII only. Standalone main; register in cmake/Go2CppRelayPipe.cmake next round.
 */
#include "go2cpp/relay/relay_pipe.hpp"
#include "go2cpp/relay/splice_pipe.hpp"

#include <cstdio>
#include <cstring>

#if defined(__linux__)
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

/// Minimal Stream whose NativeFd() is overridden; checks the virtual dispatch.
class FdStream final : public go2cpp::relay::Stream {
public:
    explicit FdStream(int fd) : m_fd(fd) {}
    go2cpp::streams::ReadResult Read(char*, std::size_t) override { return {0, {}}; }
    go2cpp::streams::WriteResult Write(const char*, std::size_t n) override { return {n, {}}; }
    go2cpp::ErrorPtr Close() override { return {}; }
    int NativeFd() const noexcept override { return m_fd; }

private:
    int m_fd;
};

} // namespace

int main() {
#if defined(__linux__)
    FdStream fd_stream(7);
    Check(fd_stream.NativeFd() == 7, "Stream::NativeFd override dispatch");

    // Default implementation must report -1 ("not a kernel object").
    class PlainStream final : public go2cpp::relay::Stream {
    public:
        go2cpp::streams::ReadResult Read(char*, std::size_t) override { return {0, {}}; }
        go2cpp::streams::WriteResult Write(const char*, std::size_t n) override { return {n, {}}; }
        go2cpp::ErrorPtr Close() override { return {}; }
    } plain;
    Check(plain.NativeFd() == -1, "Stream::NativeFd default is -1");

    // SplicePipeConfig is default-constructible and normalized by the ctor.
    go2cpp::relay::SpliceConfig cfg{};
    const bool supported = go2cpp::relay::SplicePipe::Supported();
    if (supported) {
        Check(go2cpp::relay::SplicePipe::UnsupportedReason().empty(),
              "UnsupportedReason empty when supported");
        int fds[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
            go2cpp::relay::SplicePipe pipe(fds[0], fds[1], cfg);
            Check(pipe.Config().pipe_bytes >= 1, "SplicePipe::Config normalized");
            ::close(fds[0]);
            ::close(fds[1]);
        }
    } else {
        Check(!go2cpp::relay::SplicePipe::UnsupportedReason().empty(),
              "UnsupportedReason non-empty when unsupported");
    }
#else
    std::printf("test_relay_api_matrix: skipped (non-Linux)\n");
#endif
    if (g_failures != 0) {
        std::fprintf(stderr, "test_relay_api_matrix: %d checks failed\n", g_failures);
        return 1;
    }
    std::printf("test_relay_api_matrix: all checks passed\n");
    return 0;
}
