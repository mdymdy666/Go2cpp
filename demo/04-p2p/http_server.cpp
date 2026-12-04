/**
 * @file http_server.cpp
 * @brief demo 04 的最小 HTTP 服务器实现（POSIX socket + 每连接一线程）。
 */

#include "http_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <sstream>
#include <thread>

namespace demo04 {
namespace {

constexpr std::size_t kMaxRequestBytes = 16U << 10U;
constexpr int kReadTimeoutMs = 5000;

bool IsHex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

int HexValue(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    return ch - 'A' + 10;
}

}  // namespace

std::string UrlDecode(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && IsHex(text[i + 1]) && IsHex(text[i + 2])) {
            out.push_back(static_cast<char>(HexValue(text[i + 1]) * 16 + HexValue(text[i + 2])));
            i += 2;
        } else if (text[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string QueryParam(const std::string& query, const std::string& name) {
    std::size_t begin = 0;
    while (begin <= query.size()) {
        const std::size_t end = query.find('&', begin);
        const std::string piece =
            query.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        const std::size_t equal = piece.find('=');
        const std::string key = UrlDecode(piece.substr(0, equal));
        if (key == name) {
            return equal == std::string::npos ? std::string() : UrlDecode(piece.substr(equal + 1));
        }
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
    return {};
}

const char* HttpStatusText(int status) {
    switch (status) {
        case 200:
            return "OK";
        case 204:
            return "No Content";
        case 400:
            return "Bad Request";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 413:
            return "Payload Too Large";
        case 500:
            return "Internal Server Error";
        default:
            return "Unknown";
    }
}

HttpServer::HttpServer(std::string host, std::uint16_t port, HttpHandler handler)
    : m_host(std::move(host)), m_port(port), m_handler(std::move(handler)) {}

HttpServer::~HttpServer() {
    Stop();
}

std::string HttpServer::endpoint() const {
    return m_host + ":" + std::to_string(m_port);
}

bool HttpServer::Start(std::string* error) {
    if (m_running.load()) {
        return true;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (error != nullptr) {
            *error = std::string("socket: ") + std::strerror(errno);
        }
        return false;
    }
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(m_port);
    if (::inet_pton(AF_INET, m_host.c_str(), &address.sin_addr) != 1) {
        if (error != nullptr) {
            *error = "监听地址不是合法 IPv4 字面量: " + m_host;
        }
        ::close(fd);
        return false;
    }
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        if (error != nullptr) {
            *error = "bind " + endpoint() + ": " + std::strerror(errno);
        }
        ::close(fd);
        return false;
    }
    if (::listen(fd, 64) != 0) {
        if (error != nullptr) {
            *error = std::string("listen: ") + std::strerror(errno);
        }
        ::close(fd);
        return false;
    }
    sockaddr_in actual{};
    socklen_t actual_length = sizeof(actual);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&actual), &actual_length) == 0) {
        m_port = ntohs(actual.sin_port);
    }
    m_listen_fd = fd;
    m_running.store(true);
    m_accept_thread = std::thread([this]() { AcceptLoop(); });
    return true;
}

void HttpServer::Stop() {
    if (!m_running.exchange(false)) {
        if (m_accept_thread.joinable()) {
            m_accept_thread.join();
        }
        return;
    }
    const int fd = m_listen_fd;
    m_listen_fd = -1;
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    if (m_accept_thread.joinable()) {
        m_accept_thread.join();
    }
    // 等已接受的连接处理完（最多 3 s），避免析构时 handler 还在读 DemoState。
    std::unique_lock<std::mutex> lock(m_client_mutex);
    m_client_cv.wait_for(lock, std::chrono::seconds(3),
                         [this]() { return m_active_clients == 0; });
}

void HttpServer::AcceptLoop() {
    while (m_running.load()) {
        pollfd descriptor{};
        descriptor.fd = m_listen_fd;
        descriptor.events = POLLIN;
        const int ready = ::poll(&descriptor, 1, 200);
        if (ready <= 0) {
            continue;
        }
        if ((descriptor.revents & POLLIN) == 0) {
            if ((descriptor.revents & (POLLERR | POLLHUP)) != 0) {
                break;
            }
            continue;
        }
        sockaddr_in peer{};
        socklen_t peer_length = sizeof(peer);
        const int client =
            ::accept(m_listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (client < 0) {
            if (m_running.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(m_client_mutex);
            ++m_active_clients;
        }
        std::thread([this, client]() {
            ServeClient(client);
            {
                std::lock_guard<std::mutex> lock(m_client_mutex);
                --m_active_clients;
            }
            m_client_cv.notify_all();
        }).detach();
    }
}

void HttpServer::SendAll(int fd, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t written =
            ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (written == 0) {
            break;
        }
        sent += static_cast<std::size_t>(written);
    }
}

HttpResponse HttpServer::Dispatch(const HttpRequest& request) {
    try {
        return m_handler(request);
    } catch (const std::exception& error) {
        HttpResponse response;
        response.status = 500;
        response.body = std::string("{\"ok\":false,\"error\":\"handler exception: ") +
                        error.what() + "\"}";
        return response;
    } catch (...) {
        HttpResponse response;
        response.status = 500;
        response.body = "{\"ok\":false,\"error\":\"unknown handler exception\"}";
        return response;
    }
}

void HttpServer::ServeClient(int fd) {
    timeval timeout{};
    timeout.tv_sec = kReadTimeoutMs / 1000;
    timeout.tv_usec = (kReadTimeoutMs % 1000) * 1000;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    std::string raw;
    raw.reserve(1024);
    char buffer[2048];
    std::size_t header_end = std::string::npos;
    while (raw.size() < kMaxRequestBytes) {
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return;
        }
        if (received == 0) {
            break;
        }
        raw.append(buffer, static_cast<std::size_t>(received));
        header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            break;
        }
    }
    if (header_end == std::string::npos) {
        const std::string body =
            "{\"ok\":false,\"error\":\"bad request: header incomplete or too large\"}";
        std::ostringstream head;
        head << "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json; charset=utf-8\r\n"
             << "Content-Length: " << body.size() << "\r\nConnection: close\r\n\r\n"
             << body;
        SendAll(fd, head.str());
        ::close(fd);
        return;
    }

    std::istringstream line_stream(raw.substr(0, raw.find("\r\n")));
    HttpRequest request;
    line_stream >> request.method >> request.path >> request.version;
    const std::size_t question = request.path.find('?');
    if (question != std::string::npos) {
        request.query = request.path.substr(question + 1);
        request.path = request.path.substr(0, question);
    }
    request.path = UrlDecode(request.path);

    HttpResponse response;
    if (request.method != "GET" && request.method != "HEAD") {
        response.status = 405;
        response.body = "{\"ok\":false,\"error\":\"only GET/HEAD are supported\"}";
    } else if (request.path.empty() || request.path[0] != '/') {
        response.status = 400;
        response.body = "{\"ok\":false,\"error\":\"invalid request target\"}";
    } else {
        response = Dispatch(request);
    }

    if (response.content_type.empty()) {
        response.content_type = "application/octet-stream";
    }
    std::ostringstream head;
    head << "HTTP/1.1 " << response.status << ' ' << HttpStatusText(response.status) << "\r\n"
         << "Content-Type: " << response.content_type << "\r\n"
         << "Content-Length: " << response.body.size() << "\r\n"
         << "Cache-Control: no-store, no-cache, must-revalidate, max-age=0\r\n"
         << "Pragma: no-cache\r\n"
         << "Connection: close\r\n"
         << "X-Content-Type-Options: nosniff\r\n";
    if (!response.extra_headers.empty()) {
        head << response.extra_headers;
        if (response.extra_headers.back() != '\n') {
            head << "\r\n";
        }
    }
    head << "\r\n";
    if (request.method != "HEAD") {
        head << response.body;
    }
    SendAll(fd, head.str());
    if (request.path.rfind("/api/state", 0) != 0) {
        std::cout << "[http] " << request.method << ' ' << request.path << " -> "
                  << response.status << " (" << response.body.size() << " B)\n";
    }
    ::close(fd);
}

}  // namespace demo04
