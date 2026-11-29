/**
 * @file test_network_m3.cpp
 * @brief T3 大任务 1 · M3：network 模块 L3/L4/L5 证据测试。
 *
 * @details 独立可执行测试（不注册 ctest，避免改动共享 cmake 注册表）：
 *   - L3：10 万条固定种子（0x4E455432303236）随机 HTTP/1 报文，与 oracle 对拍；
 *         合法样本必须 Complete 且 method/target/version/body/头数一致，
 *         非法样本必须 Error，任何一条不符即 bad+1。
 *   - L4：3 场景各 1e5 次：①普通 GET ②keep-alive 4 条流水线 ③chunked + 分片头；
 *         记录 ns/op 与 bad。
 *   - L5：socketpair 混合负载：慢客户端分片头 / 半关闭写 / 中途断连，
 *         断言无挂起（每次 ≤2 s）、无 fd 泄漏，bad=0。
 *
 * 编译（真树根目录）：
 *   g++ -Iinclude -O2 -std=c++17 -Wall -Wextra -pthread \
 *       tests/network/test_network_m3.cpp -o /tmp/test_network_m3 \
 *       -L.build-net-m3 -lgo2cpp_network -lgo2cpp_sync -lgo2cpp_net_addr \
 *       -lgo2cpp_io -lgo2cpp_context -lgo2cpp_error -lgo2cpp_scheduler \
 *       -lgo2cpp_fiber -lgo2cpp_platform -lgo2cpp_log -Wl,-rpath,$PWD/.build-net-m3
 *
 * 退出码：0 = 全绿（bad=0）；1 = 有反例。
 *
 * @note 测试只使用公共头 + 生产库，不改任何 src 逻辑（变异用于验证红绿）。
 * @author go2cpp T3 M3
 * @date 2026-11-30
 * @copyright MIT License
 */

#include "go2cpp/network/http.hpp"

#include <dirent.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using go2cpp::http::Method;
using go2cpp::http::ParseResult;
using go2cpp::http::ParseState;
using go2cpp::http::Parser;
using go2cpp::http::Request;

using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------- RNG / 样本

/// xorshift64*：固定种子可复现，不依赖 <random> 实现差异。
struct Rng {
    std::uint64_t state;

    explicit Rng(std::uint64_t seed) : state(seed ? seed : 0x9E3779B97F4A7C15ULL) {}

    std::uint64_t next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1DULL;
    }

    std::uint32_t below(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next() % bound);
    }
};

struct Sample {
    std::string wire;
    bool valid{false};
    Method method{Method::Get};
    std::string target;
    std::string version;
    std::string body;
    std::size_t headers{0};
    bool chunked{false};
};

constexpr std::uint64_t kSeed = 0x4E455432303236ULL;  // "NET2026" ASCII
constexpr std::size_t kL3Samples = 100000;
constexpr std::size_t kL4Iters = 100000;

const char* const kMethods[] = {"GET",  "PUT",   "HEAD",    "POST",  "TRACE",
                                "PATCH", "DELETE", "CONNECT", "OPTIONS"};
const Method kMethodEnums[] = {Method::Get,     Method::Put,     Method::Head,
                               Method::Post,    Method::Trace,   Method::Patch,
                               Method::Delete,  Method::Connect, Method::Options};

std::string RandomToken(Rng& rng, std::size_t max_len, const char* alphabet) {
    const std::size_t len = rng.below(static_cast<std::uint32_t>(max_len + 1));
    std::string out;
    out.reserve(len);
    const std::size_t alpha_len = std::strlen(alphabet);
    for (std::size_t i = 0; i < len; ++i) out.push_back(alphabet[rng.below(static_cast<std::uint32_t>(alpha_len))]);
    return out;
}

/// 构造一条**合法**请求：方法/目标/版本/0–5 个普通头/无体或 CL 或 chunked。
Sample MakeValid(Rng& rng) {
    Sample s;
    s.valid = true;
    const std::uint32_t pick = rng.below(9);
    s.method = kMethodEnums[pick];
    s.target = "/" + RandomToken(rng, 24, "abcdefghijklmnopqrstuvwxyz0123456789._-");
    s.version = rng.below(2) == 0 ? "HTTP/1.1" : "HTTP/1.0";
    s.headers = rng.below(6);
    std::string head = std::string(kMethods[pick]) + " " + s.target + " " + s.version + "\r\n";
    for (std::size_t i = 0; i < s.headers; ++i) {
        head += "X-H" + std::to_string(i) + ": " +
                RandomToken(rng, 20, "abcdefghijklmnopqrstuvwxyz0123456789 .-_") + "\r\n";
    }
    const std::uint32_t body_mode = rng.below(3);
    if (body_mode == 0) {
        s.wire = head + "\r\n";
    } else if (body_mode == 1) {
        s.body = RandomToken(rng, 64, "abcdefghijklmnopqrstuvwxyz0123456789");
        head += "Content-Length: " + std::to_string(s.body.size()) + "\r\n\r\n";
        ++s.headers;  // oracle 头数必须计入 CL
        s.wire = head + s.body;
    } else {
        s.chunked = true;
        s.body = RandomToken(rng, 48, "abcdefghijklmnopqrstuvwxyz0123456789");
        head += "Transfer-Encoding: chunked\r\n\r\n";
        ++s.headers;  // oracle 头数必须计入 TE
        s.wire = head;
        std::size_t pos = 0;
        while (pos < s.body.size()) {
            const std::size_t take = std::min<std::size_t>(1 + rng.below(16), s.body.size() - pos);
            char size_line[32];
            std::snprintf(size_line, sizeof(size_line), "%zx\r\n", take);
            s.wire += size_line;
            s.wire.append(s.body.data() + pos, take);
            s.wire += "\r\n";
            pos += take;
        }
        s.wire += "0\r\n\r\n";
    }
    return s;
}

/// 构造一条**明确非法**请求（10 类），oracle 判 Error。
Sample MakeInvalid(Rng& rng) {
    Sample s;
    s.valid = false;
    const std::uint32_t kind = rng.below(10);
    switch (kind) {
    case 0:  // 未知方法（长度分派的 default 分支）
        s.wire = "GEXT / HTTP/1.1\r\n\r\n";
        break;
    case 1:  // 空 target：两个连续空格
        s.wire = "GET  HTTP/1.1\r\n\r\n";
        break;
    case 2:  // target 含控制字符
        s.wire = "GET /a\x01"
                 "b HTTP/1.1\r\n\r\n";
        break;
    case 3:  // 版本长度不足 8
        s.wire = "GET / HTTP/1\r\n\r\n";
        break;
    case 4:  // 版本含非数字
        s.wire = "GET / HTTP/a.1\r\n\r\n";
        break;
    case 5:  // Content-Length 非数字
        s.wire = "POST / HTTP/1.1\r\nContent-Length: 1x\r\n\r\n";
        break;
    case 6:  // 重复 Content-Length 且值不同
        s.wire = "POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nab";
        break;
    case 7:  // chunked 与 Content-Length 冲突
        s.wire = "POST / HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n";
        break;
    case 8:  // chunk-size 非十六进制
        s.wire = "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nab\r\n0\r\n\r\n";
        break;
    default:  // 请求行只有两段
        s.wire = "GET /\r\n\r\n";
        break;
    }
    return s;
}

/// 喂入样本：shard=false 一次喂完；true 随机切 1–6 片。
ParseResult FeedSample(Parser& parser, Request& request, const Sample& sample, Rng& rng,
                       bool shard) {
    ParseResult result{};
    if (!shard) {
        result = parser.feed(sample.wire, request);
        return result;
    }
    std::size_t pos = 0;
    while (pos < sample.wire.size()) {
        const std::size_t remain = sample.wire.size() - pos;
        const std::size_t take = std::min<std::size_t>(1 + rng.below(8), remain);
        result = parser.feed(std::string_view(sample.wire).substr(pos, take), request);
        pos += take;
        if (result.state == ParseState::Error) break;
    }
    return result;
}

// ---------------------------------------------------------------- L3

struct L3Stats {
    std::size_t samples{0};
    std::size_t valid{0};
    std::size_t invalid{0};
    std::size_t checks{0};
    std::size_t bad{0};
};

L3Stats RunL3() {
    L3Stats st;
    Rng rng(kSeed);
    for (std::size_t i = 0; i < kL3Samples; ++i) {
        const bool make_valid = rng.below(2) == 0;
        const Sample sample = make_valid ? MakeValid(rng) : MakeInvalid(rng);
        const bool shard = rng.below(2) == 0;
        Parser parser;
        Request request;
        const ParseResult result = FeedSample(parser, request, sample, rng, shard);
        ++st.samples;
        ++st.checks;  // 每条样本至少 1 个状态检查
        if (sample.valid) {
            ++st.valid;
            bool ok = result.state == ParseState::Complete;
            ok = ok && request.method == sample.method;
            ok = ok && request.target == sample.target;
            ok = ok && request.version == sample.version;
            ok = ok && request.body == sample.body;
            ok = ok && request.header.entries().size() == sample.headers;
            st.checks += 5;
            if (!ok) {
                ++st.bad;
                if (st.bad <= 6) {
                    std::fprintf(stderr,
                                 "L3_FAIL valid shard=%d state=%d m=%d/%d t=[%s]/[%s] v=[%s]/[%s] "
                                 "b=[%s]/[%s] h=%zu/%zu wire=[%.140s]\n",
                                 static_cast<int>(shard), static_cast<int>(result.state),
                                 static_cast<int>(request.method), static_cast<int>(sample.method),
                                 request.target.c_str(), sample.target.c_str(),
                                 request.version.c_str(), sample.version.c_str(),
                                 request.body.c_str(), sample.body.c_str(),
                                 request.header.entries().size(), sample.headers,
                                 sample.wire.c_str());
                }
            }
        } else {
            ++st.invalid;
            if (result.state != ParseState::Error) {
                ++st.bad;
                if (st.bad <= 6) {
                    std::fprintf(stderr, "L3_FAIL invalid shard=%d state=%d wire=[%.140s]\n",
                                 static_cast<int>(shard), static_cast<int>(result.state),
                                 sample.wire.c_str());
                }
            }
        }
    }
    return st;
}

// ---------------------------------------------------------------- L4

struct L4Result {
    double ns_per_op{0.0};
    std::size_t bad{0};
};

std::string MakePlainWire() {
    return "GET /plain HTTP/1.1\r\nHost: bench\r\nUser-Agent: m3\r\n\r\n";
}

std::string MakeKeepAliveWire(std::size_t count) {
    std::string wire;
    for (std::size_t i = 0; i < count; ++i) {
        wire += "GET /ka" + std::to_string(i) +
                " HTTP/1.1\r\nHost: bench\r\nConnection: keep-alive\r\n\r\n";
    }
    return wire;
}

L4Result RunPlain() {
    L4Result out;
    const std::string wire = MakePlainWire();
    const auto start = Clock::now();
    for (std::size_t i = 0; i < kL4Iters; ++i) {
        Parser parser;
        Request request;
        const auto r = parser.feed(wire, request);
        if (r.state != ParseState::Complete || request.target != "/plain" || !request.body.empty()) ++out.bad;
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    out.ns_per_op = static_cast<double>(ns) / static_cast<double>(kL4Iters);
    return out;
}

L4Result RunKeepAlive() {
    L4Result out;
    constexpr std::size_t kPerConn = 4;
    const std::string wire = MakeKeepAliveWire(kPerConn);
    const std::size_t iters = kL4Iters / kPerConn;
    const auto start = Clock::now();
    for (std::size_t i = 0; i < iters; ++i) {
        Parser parser;
        std::string pending = wire;
        for (std::size_t n = 0; n < kPerConn; ++n) {
            Request request;
            const auto r = parser.feed(pending, request);
            if (r.state != ParseState::Complete) {
                ++out.bad;
                break;
            }
            pending = parser.take_remaining();
        }
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    out.ns_per_op = static_cast<double>(ns) / static_cast<double>(kL4Iters);
    return out;
}

L4Result RunChunkedSharded() {
    L4Result out;
    const std::string wire =
        "POST /chunk HTTP/1.1\r\nHost: bench\r\nTransfer-Encoding: chunked\r\n\r\n"
        "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
    // 头部切成 3 片 + body 切成 3 片：固定切点，保证每次覆盖分片路径。
    constexpr std::array<std::size_t, 3> kHeadCuts{17, 38, 61};
    const auto start = Clock::now();
    for (std::size_t i = 0; i < kL4Iters; ++i) {
        Parser parser;
        Request request;
        ParseResult r{};
        std::size_t pos = 0;
        std::size_t cut_index = 0;
        // 头部分片
        for (; cut_index < kHeadCuts.size(); ++cut_index) {
            const std::size_t end = std::min(kHeadCuts[cut_index], wire.size());
            r = parser.feed(std::string_view(wire).substr(pos, end - pos), request);
            pos = end;
            if (r.state == ParseState::Error) break;
        }
        // body 分片（每片 2 字节）
        while (r.state != ParseState::Error && pos < wire.size()) {
            const std::size_t take = std::min<std::size_t>(2, wire.size() - pos);
            r = parser.feed(std::string_view(wire).substr(pos, take), request);
            pos += take;
        }
        if (r.state != ParseState::Complete || request.body != "hello world") ++out.bad;
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    out.ns_per_op = static_cast<double>(ns) / static_cast<double>(kL4Iters);
    return out;
}

// ---------------------------------------------------------------- L5

int CountFds() {
    DIR* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) return -1;
    int count = 0;
    while (::readdir(dir) != nullptr) ++count;
    ::closedir(dir);
    return count;
}

/// L5 单轮：mode 0=慢客户端分片头；1=半关闭写；2=发一半即断连。
bool RunL5Case(int mode, int* bad) {
    int fds[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        ++*bad;
        return false;
    }
    const int server_fd = fds[0];
    const int client_fd = fds[1];
    const std::string full =
        "GET /l5 HTTP/1.1\r\nHost: bench\r\nUser-Agent: slow\r\nAccept: */*\r\n\r\n";
    std::thread client([client_fd, mode, &full]() {
        if (mode == 0) {
            // 慢客户端：每 1 ms 一片，逐片写。
            for (std::size_t pos = 0; pos < full.size(); pos += 8) {
                const std::size_t take = std::min<std::size_t>(8, full.size() - pos);
                (void)::send(client_fd, full.data() + pos, take, MSG_NOSIGNAL);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        } else if (mode == 1) {
            (void)::send(client_fd, full.data(), full.size(), MSG_NOSIGNAL);
            (void)::shutdown(client_fd, SHUT_WR);  // 半关闭写
        } else {
            (void)::send(client_fd, full.data(), full.size() / 3, MSG_NOSIGNAL);
            // 中途断连：shutdown 让对端立刻读到 EOF，fd 仍由主线程统一关闭。
            (void)::shutdown(client_fd, SHUT_RDWR);
        }
    });

    bool ok = true;
    bool completed = false;
    bool eof_seen = false;
    Parser parser;
    Request request;
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    char buffer[256];
    while (Clock::now() < deadline) {
        struct pollfd pfd{};
        pfd.fd = server_fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 100);
        if (pr < 0) {
            ok = false;
            break;
        }
        if (pr == 0) continue;  // 超时：继续等，直到总 deadline
        const ssize_t n = ::recv(server_fd, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            eof_seen = true;
            break;  // EOF / 断连
        }
        const auto r = parser.feed(std::string_view(buffer, static_cast<std::size_t>(n)), request);
        if (r.state == ParseState::Error) {
            ok = false;
            break;
        }
        if (r.state == ParseState::Complete) {
            completed = (request.target == "/l5");
            if (mode == 1) continue;  // 半关闭：继续读到 EOF
            break;
        }
    }
    // mode 0：完整请求必须解析成功；mode 1：完整请求 + 半关闭后读到 EOF；
    // mode 2：断连（只发 1/3）不要求 Complete，但必须看到 EOF 且不报协议错误。
    if (mode == 0 && !completed) ok = false;
    if (mode == 1 && (!completed || !eof_seen)) ok = false;
    if (mode == 2 && !eof_seen) ok = false;
    client.join();
    (void)::close(client_fd);
    (void)::close(server_fd);
    if (!ok) ++*bad;
    return ok;
}

// ---------------------------------------------------------------- main

}  // namespace

int main() {
    const int fd_before = CountFds();

    // L3
    const L3Stats l3 = RunL3();
    std::printf("L3 samples=%zu valid=%zu invalid=%zu checks=%zu bad=%zu seed=0x%llX\n",
                l3.samples, l3.valid, l3.invalid, l3.checks, l3.bad,
                static_cast<unsigned long long>(kSeed));

    // L4
    const L4Result plain = RunPlain();
    const L4Result ka = RunKeepAlive();
    const L4Result chunk = RunChunkedSharded();
    std::printf("L4 scenario=plain_get ops=%zu ns_per_op=%.2f bad=%zu\n", kL4Iters,
                plain.ns_per_op, plain.bad);
    std::printf("L4 scenario=keepalive4 ops=%zu ns_per_op=%.2f bad=%zu\n", kL4Iters,
                ka.ns_per_op, ka.bad);
    std::printf("L4 scenario=chunked_sharded ops=%zu ns_per_op=%.2f bad=%zu\n", kL4Iters,
                chunk.ns_per_op, chunk.bad);

    // L5
    int l5_bad = 0;
    constexpr int kL5Rounds = 20;
    const auto l5_start = Clock::now();
    for (int mode = 0; mode < 3; ++mode) {
        for (int round = 0; round < kL5Rounds; ++round) {
            (void)RunL5Case(mode, &l5_bad);
        }
    }
    const auto l5_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - l5_start).count();
    const int fd_after = CountFds();
    const int fd_leak = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : 0;
    std::printf("L5 cases=%d modes=3 slow/shutdown/abort ms=%lld fd_before=%d fd_after=%d leak=%d bad=%d\n",
                kL5Rounds * 3, static_cast<long long>(l5_ms), fd_before, fd_after, fd_leak, l5_bad);

    const std::size_t total_bad = l3.bad + plain.bad + ka.bad + chunk.bad +
                                  static_cast<std::size_t>(l5_bad) +
                                  static_cast<std::size_t>(fd_leak < 0 ? -fd_leak : fd_leak);
    const std::size_t total_checks = l3.checks + kL4Iters * 3 + static_cast<std::size_t>(kL5Rounds * 3);
    std::printf("SUMMARY checks=%zu bad=%zu verdict=%s\n", total_checks, total_bad,
                total_bad == 0 ? "GREEN" : "RED");
    return total_bad == 0 ? 0 : 1;
}
