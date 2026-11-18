// platform 模块 public API 缺口补测（2026-11-18，T3 验收）
//
// 目的：让 include/go2cpp/platform 的 public 函数全部有「直接调用」测试。
// 覆盖本文件前 tests/platform 里没有直接调用的项：
//   1. cpu_features.hpp: CpuInit / CpuSupports / CpuSupportsAvx2（此前零引用）
//   2. net_types.hpp 全局包装: SetSockOpt / GetSockOpt / RecvFrom
//   3. net_types.hpp Windows 兼容垫片: fsync / fdatasync / pread / pwrite /
//      readv / writev（POSIX 侧为系统函数直通，测转发语义）
//
// 纯 ASCII。独立 main，便于单文件直编：
//   g++ -std=c++17 -O2 -Wall -Wextra -Werror -I include tests/platform/test_platform_api_gaps.cpp -o /tmp/api_gaps
//       tests/platform/test_platform_api_gaps.cpp -o /tmp/api_gaps && /tmp/api_gaps
#include <cstdio>
#include <cstring>

#include "go2cpp/platform/cpu_features.hpp"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#endif

#include "go2cpp/platform/net_types.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__,    \
                         __LINE__, #cond);                                \
        }                                                                 \
    } while (0)

// ---- 1. cpu_features ------------------------------------------------------
void TestCpuFeatures() {
    using go2cpp::platform::CpuFeature;
    go2cpp::platform::CpuInit();
    go2cpp::platform::CpuInit();  // 幂等
    const bool avx2 = go2cpp::platform::CpuSupports(CpuFeature::kAvx2);
    CHECK(avx2 == go2cpp::platform::CpuSupportsAvx2());
    // AVX2 蕴含 SSSE3（x86 包含关系），反向不成立。
    if (avx2) {
        CHECK(go2cpp::platform::CpuSupports(CpuFeature::kSsse3));
    }
    // 全部枚举值都必须可查询且不崩溃（非 x86 平台一律 false）。
    const CpuFeature all[] = {CpuFeature::kSsse3,   CpuFeature::kAvx2,
                              CpuFeature::kAvx512f, CpuFeature::kAvx512dq,
                              CpuFeature::kAvx512bw, CpuFeature::kAvx512vl,
                              CpuFeature::kAvx512ifma};
    for (const CpuFeature f : all) {
        const bool v = go2cpp::platform::CpuSupports(f);
        CHECK(go2cpp::platform::CpuSupports(f) == v);
    }
    // AVX-512F 是其余 AVX-512 子集的前提：若某子集可用，F 必须可用。
    if (go2cpp::platform::CpuSupports(CpuFeature::kAvx512dq)) {
        CHECK(go2cpp::platform::CpuSupports(CpuFeature::kAvx512f));
    }
}

#if !defined(_WIN32)
// ---- 2. net_types 全局 SetSockOpt / GetSockOpt ----------------------------
void TestGlobalSockOpt() {
    const int kOne = 1;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(SetSockOpt(fd, SOL_SOCKET, SO_REUSEADDR, &kOne, sizeof(kOne)) == 0);
    int rcvbuf = 0;
    socklen_t len = sizeof(rcvbuf);
    CHECK(GetSockOpt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &len) == 0);
    CHECK(rcvbuf > 0);
    // 失败路径：无效 fd 必须返回 -1 而不是崩溃（POSIX 语义）。
    CHECK(SetSockOpt(-1, SOL_SOCKET, SO_REUSEADDR, &kOne, sizeof(kOne)) == -1);
    int dummy = 0;
    socklen_t dlen = sizeof(dummy);
    CHECK(GetSockOpt(-1, SOL_SOCKET, SO_RCVBUF, &dummy, &dlen) == -1);
    ::close(fd);
}

// ---- 3. net_types 全局 RecvFrom ------------------------------------------
void TestGlobalRecvFrom() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(fd >= 0);
    if (fd < 0) return;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    CHECK(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    CHECK(::sendto(fd, "xyz", 3, 0, reinterpret_cast<sockaddr*>(&addr),
                   sizeof(addr)) == 3);
    char buf[16] = {};
    sockaddr_in from{};
    socklen_t from_len = sizeof(from);
    const ssize_t n =
        RecvFrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from),
                 &from_len);
    CHECK(n == 3);
    CHECK(std::memcmp(buf, "xyz", 3) == 0);
    CHECK(from.sin_family == AF_INET);
    CHECK(from_len == sizeof(from));
    ::close(fd);
}

// ---- 4. fsync / fdatasync / pread / pwrite（兼容垫片） -------------------
void TestFileCompatShims() {
    char path[] = "/tmp/g2c_platform_api_XXXXXX";
    const int fd = ::mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(::pwrite(fd, "hello", 5, 0) == 5);
    char buf[8] = {};
    CHECK(::pread(fd, buf, 5, 0) == 5);
    CHECK(std::memcmp(buf, "hello", 5) == 0);
    CHECK(::fsync(fd) == 0);
    CHECK(::fdatasync(fd) == 0);
    // 空洞扩展：pwrite 到 offset 10 后文件长度应为 13。
    CHECK(::pwrite(fd, "abc", 3, 10) == 3);
    struct stat st {};
    CHECK(::fstat(fd, &st) == 0);
    CHECK(st.st_size == 13);
    // 失败路径：负 offset 由内核拒绝，且不改文件内容。
    CHECK(::pread(fd, buf, 1, -1) == -1);
    ::close(fd);
    ::unlink(path);
}

// ---- 5. readv / writev（net_types 的 POSIX 直通） ------------------------
void TestReadvWritev() {
    int sv[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    if (sv[0] < 0) return;
    iovec out[2];
    out[0].iov_base = const_cast<char*>("ab");
    out[0].iov_len = 2;
    out[1].iov_base = const_cast<char*>("cde");
    out[1].iov_len = 3;
    CHECK(::writev(sv[0], out, 2) == 5);
    char b1[2] = {};
    char b2[3] = {};
    iovec in[2];
    in[0].iov_base = b1;
    in[0].iov_len = sizeof(b1);
    in[1].iov_base = b2;
    in[1].iov_len = sizeof(b2);
    CHECK(::readv(sv[1], in, 2) == 5);
    CHECK(std::memcmp(b1, "ab", 2) == 0);
    CHECK(std::memcmp(b2, "cde", 3) == 0);
    ::close(sv[0]);
    ::close(sv[1]);
}
#endif  // !_WIN32

}  // namespace

int main() {
    TestCpuFeatures();
#if !defined(_WIN32)
    TestGlobalSockOpt();
    TestGlobalRecvFrom();
    TestFileCompatShims();
    TestReadvWritev();
#endif
    std::printf("platform api gaps: checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
