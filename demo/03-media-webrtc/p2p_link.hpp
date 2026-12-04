/**
 * @file p2p_link.hpp
 * @brief P2P 场景用的最小 UDP 端点（真实 socket，不做协议封装）。
 *
 * 它只负责「两个逻辑端点之间的数据报通道」：A 绑定 `127.0.0.1:0`，B 同理，
 * 双方交换端口后即可互发。媒体包的 RTP 封装、SRTP 加解密、delta-I420 编解码
 * 全部来自 `go2cpp::media`，本类只模拟 ICE 选中候选对之后的**数据面**。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace demo03 {

/// @brief 绑定在 127.0.0.1 上的 UDP 端点。
class UdpSocket final {
 public:
    UdpSocket() = default;
    ~UdpSocket();

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&&) = delete;
    UdpSocket& operator=(UdpSocket&&) = delete;

    /// @brief 创建并绑定 `127.0.0.1:0`；失败时写 `error` 并返回 nullptr。
    static std::unique_ptr<UdpSocket> BindLoopback(std::string* error);

    /// @brief 本端端口。
    std::uint16_t port() const noexcept { return port_; }

    /// @brief 发一个数据报到 `127.0.0.1:port`。
    bool SendTo(std::uint16_t port, const std::uint8_t* data, std::size_t bytes) const;

    /**
     * @brief 收一个数据报。
     * @param buffer [out] 接收缓冲。
     * @param capacity [in] 缓冲字节数。
     * @param from_port [out] 可选，来源端口。
     * @param timeout_ms [in] 超时毫秒；0 表示不等待（非阻塞检查）。
     * @return >0 = 收到的字节数；0 = 超时；-1 = 错误。
     */
    int RecvFrom(std::uint8_t* buffer, std::size_t capacity, std::uint16_t* from_port,
                 int timeout_ms) const;

    /// @brief 底层 fd（诊断用；-1 表示未打开）。
    int fd() const noexcept { return fd_; }

 private:
    int fd_ = -1;
    std::uint16_t port_ = 0;
};

/// @brief 单调微秒（P2P 时间线）。
std::uint64_t P2pNowUs();

}  // namespace demo03
