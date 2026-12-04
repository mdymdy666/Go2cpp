/**
 * @file p2p_link.cpp
 * @brief UdpSocket 的 POSIX 实现（Linux / WSL2）。
 */
#include "p2p_link.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace demo03 {
namespace {

/// @brief 把 sockaddr_in 填成 127.0.0.1。
sockaddr_in LoopbackAddress(std::uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

}  // namespace

UdpSocket::~UdpSocket() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

std::unique_ptr<UdpSocket> UdpSocket::BindLoopback(std::string* error) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        if (error != nullptr) {
            *error = std::string("socket(): ") + std::strerror(errno);
        }
        return nullptr;
    }
    int buffer_bytes = 1 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes));

    const sockaddr_in address = LoopbackAddress(0);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        if (error != nullptr) {
            *error = std::string("bind(): ") + std::strerror(errno);
        }
        ::close(fd);
        return nullptr;
    }
    sockaddr_in bound{};
    socklen_t length = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
        if (error != nullptr) {
            *error = std::string("getsockname(): ") + std::strerror(errno);
        }
        ::close(fd);
        return nullptr;
    }
    auto socket = std::unique_ptr<UdpSocket>(new UdpSocket());
    socket->fd_ = fd;
    socket->port_ = ntohs(bound.sin_port);
    return socket;
}

bool UdpSocket::SendTo(std::uint16_t port, const std::uint8_t* data, std::size_t bytes) const {
    if (fd_ < 0 || data == nullptr || bytes == 0) {
        return false;
    }
    const sockaddr_in target = LoopbackAddress(port);
    const ssize_t sent = ::sendto(fd_, data, bytes, 0, reinterpret_cast<const sockaddr*>(&target),
                                  sizeof(target));
    return sent == static_cast<ssize_t>(bytes);
}

int UdpSocket::RecvFrom(std::uint8_t* buffer, std::size_t capacity, std::uint16_t* from_port,
                        int timeout_ms) const {
    if (fd_ < 0 || buffer == nullptr || capacity == 0) {
        return -1;
    }
    if (timeout_ms >= 0) {
        pollfd descriptor{};
        descriptor.fd = fd_;
        descriptor.events = POLLIN;
        const int ready = ::poll(&descriptor, 1, timeout_ms);
        if (ready == 0) {
            return 0;
        }
        if (ready < 0) {
            return -1;
        }
    }
    sockaddr_in source{};
    socklen_t length = sizeof(source);
    const ssize_t received =
        ::recvfrom(fd_, buffer, capacity, 0, reinterpret_cast<sockaddr*>(&source), &length);
    if (received < 0) {
        return -1;
    }
    if (from_port != nullptr) {
        *from_port = ntohs(source.sin_port);
    }
    return static_cast<int>(received);
}

std::uint64_t P2pNowUs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000U +
           static_cast<std::uint64_t>(now.tv_nsec) / 1000U;
}

}  // namespace demo03
