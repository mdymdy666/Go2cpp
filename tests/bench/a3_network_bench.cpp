/**
 * @file a3_network_bench.cpp
 * @brief network 模块 A3 基准：HTTP/1.1 静态文件服务（对 nginx）+ 解析/序列化处理能力。
 *
 * @details A3 要求「同窗口 A/B」：本基准在**同一次进程运行内**交替测量两个实现
 *          （go2cpp 与 nginx 同时在线，每轮顺序 A/B 与 B/A 交替），用于消除机器
 *          漂移。子命令：
 *
 *   ./a3_network_bench --serve <port> <www>           # 起 go2cpp http::Server
 *   ./a3_network_bench --client <portA> <portB> --rounds 5 --reqs 20000 --path /f1k.bin
 *   ./a3_network_bench --parse 2000000                # 纯内存解析/序列化
 *
 * 输出为逐行可解析文本（NET / PARSE 前缀），中位与 CV 由外部脚本汇总，也由
 * 本程序在各子命令末尾打印 SUMMARY 行。
 *
 * @note 只读使用生产库，不改任何实现；bench 自身不注册 ctest（计时不稳定）。
 * @author go2cpp A3 bench
 * @date 2026-11-14
 * @copyright MIT License
 */

#include "go2cpp/network/http.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using go2cpp::http::Method;
using go2cpp::http::Parser;
using go2cpp::http::Request;
using go2cpp::http::Response;
using go2cpp::http::Server;
using go2cpp::http::StaticFiles;
using go2cpp::http::StaticFilesOptions;
using go2cpp::http::Status;
using go2cpp::net::IPv4Address;
using go2cpp::net::Socket;

using Clock = std::chrono::steady_clock;

struct Summary {
    double median = 0.0;
    double mean = 0.0;
    double cv = 0.0;
    double min = 0.0;
    double max = 0.0;
};

Summary Summarize(std::vector<double> values) {
    Summary out;
    if (values.empty()) {
        return out;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    out.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    out.min = values.front();
    out.max = values.back();
    double sum = 0.0;
    for (double v : values) {
        sum += v;
    }
    out.mean = sum / static_cast<double>(n);
    double var = 0.0;
    for (double v : values) {
        const double d = v - out.mean;
        var += d * d;
    }
    var /= static_cast<double>(n);
    out.cv = (out.mean == 0.0) ? 0.0 : std::sqrt(var) / out.mean * 100.0;
    return out;
}

unsigned long long PeakRssKb() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            (void)std::sscanf(line + 6, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

/// 读 `/proc/self/smaps_rollup` 的 Rss（A3 要求的 RSS 口径）。
unsigned long long SmapsRssKb() {
    FILE* f = std::fopen("/proc/self/smaps_rollup", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "Rss:", 4) == 0) {
            (void)std::sscanf(line + 4, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

// ---------------------------------------------------------------- serve

int ServeMain(const char* port_text, const char* root) {
    const auto port = static_cast<std::uint16_t>(std::strtoul(port_text, nullptr, 10));
    auto listener = Socket::CreateTCP(AF_INET);
    if (!listener) {
        std::fprintf(stderr, "serve: CreateTCP failed\n");
        return 2;
    }
    auto address = IPv4Address::Create("127.0.0.1", port);
    if (!address || !listener->bind(*address) || !listener->listen(256)) {
        std::fprintf(stderr, "serve: bind/listen failed on %u\n", port);
        return 2;
    }

    Server server(listener);
    StaticFilesOptions options;
    options.root = root;
    if (std::strcmp(root, "-") == 0) {
        // 动态场景：内存中的 1 KB 响应，不经过文件系统（隔离 sendfile 路径）。
        auto body = std::make_shared<std::string>(1024, 'x');
        server.route(Method::Get, "/hello", [body](const Request&) {
            Response response;
            response.status = Status::OK;
            response.header.set("Content-Type", "application/octet-stream");
            response.body = *body;
            return response;
        });
    } else {
        auto files = std::make_shared<StaticFiles>(options);
        server.route(Method::Get, "/*path", files->handler());
    }
    server.set_fallback([](const Request&) {
        Response response;
        response.status = Status::NotFound;
        response.body = "not found\n";
        return response;
    });

    std::printf("READY pid=%d port=%u rss_kb=%llu\n", static_cast<int>(getpid()),
                static_cast<unsigned>(port), PeakRssKb());
    std::fflush(stdout);

    for (;;) {
        auto connection = listener->accept(std::chrono::milliseconds(200));
        if (!connection) {
            continue;
        }
        server.serve_connection(connection, 1000000);
        (void)connection->close();
    }
}

// ---------------------------------------------------------------- client

int ConnectTo(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    (void)::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::size_t FindHeader(const std::string& text, const char* name) {
    const std::size_t name_len = std::strlen(name);
    if (text.size() < name_len) {
        return std::string::npos;
    }
    for (std::size_t i = 0; i + name_len <= text.size(); ++i) {
        std::size_t k = 0;
        for (; k < name_len; ++k) {
            char a = text[i + k];
            char b = name[k];
            if (a >= 'A' && a <= 'Z') {
                a = static_cast<char>(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = static_cast<char>(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
        }
        if (k == name_len) {
            return i;
        }
    }
    return std::string::npos;
}

/// 读完整的一条 HTTP 响应（按 Content-Length 定界）；返回 false 表示连接断了。
bool ReadResponse(int fd, std::string* carry, unsigned long long* bytes) {
    char buf[65536];
    std::size_t head = carry->find("\r\n\r\n");
    while (head == std::string::npos) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            return false;
        }
        carry->append(buf, static_cast<std::size_t>(n));
        *bytes += static_cast<unsigned long long>(n);
        head = carry->find("\r\n\r\n");
    }
    std::size_t body = 0;
    const std::size_t cl = FindHeader(*carry, "content-length:");
    if (cl != std::string::npos) {
        body = std::strtoul(carry->c_str() + cl + 15, nullptr, 10);
    }
    const std::size_t total = head + 4 + body;
    while (carry->size() < total) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            return false;
        }
        carry->append(buf, static_cast<std::size_t>(n));
        *bytes += static_cast<unsigned long long>(n);
    }
    carry->erase(0, total);
    return true;
}

struct ClientResult {
    bool ok = false;
    double seconds = 0.0;
    long completed = 0;
    unsigned long long bytes = 0;
};

ClientResult RunClient(std::uint16_t port, long reqs, const std::string& path) {
    ClientResult result;
    const std::string request =
        "GET " + path + " HTTP/1.1\r\nHost: a3bench\r\nConnection: keep-alive\r\n\r\n";
    std::string carry;
    carry.reserve(64 * 1024);
    int fd = ConnectTo(port);
    if (fd < 0) {
        return result;
    }
    const auto t0 = Clock::now();
    for (long i = 0; i < reqs; ++i) {
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            const ssize_t sent = ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
            if (sent != static_cast<ssize_t>(request.size())) {
                ::close(fd);
                fd = ConnectTo(port);
                if (fd < 0) {
                    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
                    return result;
                }
                continue;
            }
            ok = ReadResponse(fd, &carry, &result.bytes);
            if (!ok) {
                ::close(fd);
                fd = ConnectTo(port);
                if (fd < 0) {
                    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
                    return result;
                }
            }
        }
        if (!ok) {
            break;
        }
        ++result.completed;
    }
    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
    ::close(fd);
    result.ok = result.completed > 0;
    return result;
}

int ClientMain(int argc, char** argv, std::uint16_t port_a, std::uint16_t port_b) {
    long reqs = 20000;
    int rounds = 5;
    std::string path = "/f1k.bin";
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--reqs") == 0 && i + 1 < argc) {
            reqs = std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--path") == 0 && i + 1 < argc) {
            path = argv[++i];
        }
    }
    const std::uint16_t ports[2] = {port_a, port_b};
    const char* names[2] = {"go2cpp", "nginx"};

    // 预热：两实现各 2000 请求，不进统计。
    for (int k = 0; k < 2; ++k) {
        (void)RunClient(ports[k], 2000, path);
    }

    std::vector<double> rps[2];
    std::vector<unsigned long long> bytes[2];
    for (int r = 0; r < rounds; ++r) {
        const int order[2] = {(r % 2 == 0) ? 0 : 1, (r % 2 == 0) ? 1 : 0};
        for (int k = 0; k < 2; ++k) {
            const int impl = order[k];
            const ClientResult res = RunClient(ports[impl], reqs, path);
            if (!res.ok || res.seconds <= 0.0) {
                std::printf("NET round=%d impl=%s ERROR\n", r + 1, names[impl]);
                continue;
            }
            const double rate = static_cast<double>(res.completed) / res.seconds;
            rps[impl].push_back(rate);
            bytes[impl].push_back(res.bytes / static_cast<unsigned long long>(res.completed));
            std::printf("NET round=%d impl=%s reqs=%ld ms=%.3f rps=%.2f bytes_per_req=%llu\n",
                        r + 1, names[impl], res.completed, res.seconds * 1e3, rate,
                        bytes[impl].back());
            std::fflush(stdout);
        }
    }
    for (int k = 0; k < 2; ++k) {
        const Summary s = Summarize(rps[k]);
        double bpr = 0.0;
        if (!bytes[k].empty()) {
            bpr = static_cast<double>(bytes[k].front());
        }
        std::printf("NET_SUMMARY impl=%s rounds=%zu median_rps=%.2f cv_pct=%.3f min=%.2f max=%.2f "
                    "bytes_per_req=%.0f\n",
                    names[k], rps[k].size(), s.median, s.cv, s.min, s.max, bpr);
    }
    if (rps[0].size() == rps[1].size() && !rps[0].empty()) {
        const Summary a = Summarize(rps[0]);
        const Summary b = Summarize(rps[1]);
        std::printf("NET_RATIO go2cpp_over_nginx=%.4f (中位比) rss_kb=%llu\n", a.median / b.median,
                    PeakRssKb());
    }
    std::printf("NET_CLIENT_META vmhwm_kb=%llu smaps_rss_kb=%llu\n", PeakRssKb(), SmapsRssKb());
    return 0;
}

// ---------------------------------------------------------------- parse

struct ParseBench {
    static constexpr const char* kRequest =
        "GET /f1k.bin HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "User-Agent: a3-network-bench/1.0\r\n"
        "Accept: */*\r\n"
        "Connection: keep-alive\r\n"
        "\r\n";
};

int ParseMain(long iters) {
    Parser parser;
    Request request;
    Response response;
    response.status = Status::OK;
    response.header.set("Content-Type", "application/octet-stream");
    response.header.set("Server", "go2cpp");
    response.body.assign(1024, 'x');

    std::vector<double> parse_ns;
    std::vector<double> serialize_ns;
    for (int r = 0; r < 5; ++r) {
        {
            const auto t0 = Clock::now();
            std::size_t bad = 0;
            for (long i = 0; i < iters; ++i) {
                parser.reset();
                const auto result = parser.feed(ParseBench::kRequest, request);
                if (result.state != go2cpp::http::ParseState::Complete) {
                    ++bad;
                }
            }
            const double ns =
                std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                static_cast<double>(iters);
            parse_ns.push_back(ns);
            std::printf("PARSE round=%d op=request_parse iters=%ld ns_per_op=%.2f bad=%zu\n", r + 1,
                        iters, ns, bad);
        }
        {
            const auto t0 = Clock::now();
            unsigned long long sink = 0;
            for (long i = 0; i < iters; ++i) {
                const std::string text = response.to_string();
                sink += text.size();
            }
            const double ns =
                std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                static_cast<double>(iters);
            serialize_ns.push_back(ns);
            std::printf("PARSE round=%d op=response_serialize bytes=%llu ns_per_op=%.2f\n", r + 1,
                        sink / static_cast<unsigned long long>(iters), ns);
        }
        std::fflush(stdout);
    }
    const Summary p = Summarize(parse_ns);
    const Summary s = Summarize(serialize_ns);
    std::printf("PARSE_SUMMARY op=request_parse median_ns=%.2f cv_pct=%.3f\n", p.median, p.cv);
    std::printf("PARSE_SUMMARY op=response_serialize median_ns=%.2f cv_pct=%.3f\n", s.median,
                s.cv);
    std::printf("PARSE_META rss_kb=%llu\n", PeakRssKb());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: %s --serve <port> <www> | --client <portA> <portB> [--reqs N] "
                     "[--rounds N] [--path P] | --parse <iters>\n",
                     argv[0]);
        return 2;
    }
    if (std::strcmp(argv[1], "--serve") == 0 && argc >= 4) {
        return ServeMain(argv[2], argv[3]);
    }
    if (std::strcmp(argv[1], "--client") == 0 && argc >= 4) {
        const auto a = static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10));
        const auto b = static_cast<std::uint16_t>(std::strtoul(argv[3], nullptr, 10));
        return ClientMain(argc, argv, a, b);
    }
    if (std::strcmp(argv[1], "--parse") == 0 && argc >= 3) {
        return ParseMain(std::strtol(argv[2], nullptr, 10));
    }
    std::fprintf(stderr, "unknown mode\n");
    return 2;
}
