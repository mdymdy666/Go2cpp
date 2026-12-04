/**
 * @file netinfo_card.cpp
 * @brief 卡片 6：本机网络接口清单 + 生产 TCP ICE 端口的只读探测入口。
 *
 * @details 本卡只读系统信息，不改路由、不监听端口：
 *          - `getifaddrs(3)` 枚举接口名、地址族、地址、掩码与 flags；
 *          - `EnumerateLocalAddresses(0, true)` 给出基座 P2P 模块眼中的
 *            「可用 host 候选地址」，两者可对照；
 *          - `uname(2)` / `gethostname(3)` 记录运行环境；
 *          - 页面上的「公网只读探测」按钮由 DemoState 单独执行（TCP connect
 *            到 8.148.80.173:30003，握手后立刻关闭，发送 0 字节应用数据），
 *            结果写入本卡日志与全局 public_probe 字段。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::EnumerateLocalAddresses;

struct InterfaceRow {
    std::string name;
    std::string family;
    std::string address;
    std::string netmask;
    std::string flags;
};

std::string FamilyName(int family) {
    switch (family) {
        case AF_INET:
            return "IPv4";
        case AF_INET6:
            return "IPv6";
        default:
            return "family=" + std::to_string(family);
    }
}

std::string PrefixFromMask(const sockaddr* mask, int family) {
    const unsigned char* bytes = nullptr;
    int length = 0;
    if (family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(mask);
        bytes = reinterpret_cast<const unsigned char*>(&in->sin_addr);
        length = 4;
    } else if (family == AF_INET6) {
        const auto* in6 = reinterpret_cast<const sockaddr_in6*>(mask);
        bytes = reinterpret_cast<const unsigned char*>(&in6->sin6_addr);
        length = 16;
    } else {
        return "—";
    }
    int bits = 0;
    bool zero_seen = false;
    for (int i = 0; i < length; ++i) {
        for (int bit = 7; bit >= 0; --bit) {
            const bool set = (bytes[i] & (1U << bit)) != 0;
            if (set && !zero_seen) {
                ++bits;
            } else if (!set) {
                zero_seen = true;
            }
        }
    }
    return "/" + std::to_string(bits);
}

std::string FlagsText(unsigned int flags) {
    std::string text;
    auto append = [&text](const char* name) {
        if (!text.empty()) {
            text += ',';
        }
        text += name;
    };
    if ((flags & IFF_UP) != 0) {
        append("UP");
    }
    if ((flags & IFF_RUNNING) != 0) {
        append("RUNNING");
    }
    if ((flags & IFF_LOOPBACK) != 0) {
        append("LOOPBACK");
    }
    if ((flags & IFF_BROADCAST) != 0) {
        append("BROADCAST");
    }
    if ((flags & IFF_MULTICAST) != 0) {
        append("MULTICAST");
    }
    return text.empty() ? "—" : text;
}

}  // namespace

void RunNetinfoCard(CardSink& sink) {
    sink.Metric("探测目标", "8.148.80.173:30003");
    sink.SetColumns({"接口", "地址族", "地址", "掩码 / 前缀", "flags"});

    char hostname[256] = {0};
    if (::gethostname(hostname, sizeof(hostname) - 1) == 0) {
        sink.Metric("hostname", hostname);
        sink.Log(std::string("hostname = ") + hostname);
    }
    utsname uts{};
    if (::uname(&uts) == 0) {
        sink.Metric("kernel", std::string(uts.sysname) + " " + uts.release);
        sink.Log(std::string("kernel = ") + uts.sysname + " " + uts.release + " " +
                 uts.machine);
    }

    std::vector<InterfaceRow> rows;
    std::vector<std::string> p2p_addresses;
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) != 0) {
        sink.Log(std::string("getifaddrs 失败: ") + std::strerror(errno));
    } else {
        for (ifaddrs* item = interfaces; item != nullptr; item = item->ifa_next) {
            if (item->ifa_addr == nullptr) {
                continue;
            }
            const int family = item->ifa_addr->sa_family;
            if (family != AF_INET && family != AF_INET6) {
                continue;
            }
            const socklen_t length =
                family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
            const Endpoint endpoint =
                Endpoint::FromSockaddr(item->ifa_addr, length);
            if (!endpoint.valid()) {
                continue;
            }
            InterfaceRow row;
            row.name = item->ifa_name != nullptr ? item->ifa_name : "?";
            row.family = FamilyName(family);
            row.address = endpoint.AddressString();
            if (item->ifa_netmask != nullptr) {
                row.netmask = PrefixFromMask(item->ifa_netmask, family);
                const Endpoint mask =
                    Endpoint::FromSockaddr(item->ifa_netmask, length);
                if (mask.valid()) {
                    row.netmask += " (" + mask.AddressString() + ")";
                }
            } else {
                row.netmask = "—";
            }
            row.flags = FlagsText(item->ifa_flags);
            rows.push_back(row);
        }
        ::freeifaddrs(interfaces);
    }

    std::sort(rows.begin(), rows.end(), [](const InterfaceRow& left, const InterfaceRow& right) {
        if (left.name != right.name) {
            return left.name < right.name;
        }
        return left.family < right.family;
    });
    for (const InterfaceRow& row : rows) {
        sink.AddRow({row.name, row.family, row.address, row.netmask, row.flags});
    }

    // 基座 P2P 模块眼中的 host 候选地址（端口 0 表示不绑定）。
    for (const Endpoint& endpoint : EnumerateLocalAddresses(0, true)) {
        p2p_addresses.push_back(endpoint.AddressString());
        sink.Log("P2P host 候选地址: " + endpoint.AddressString());
    }
    std::sort(p2p_addresses.begin(), p2p_addresses.end());
    p2p_addresses.erase(std::unique(p2p_addresses.begin(), p2p_addresses.end()),
                        p2p_addresses.end());
    sink.Metric("接口 / 地址", std::to_string(rows.size()) + " 条");
    sink.Metric("P2P host 候选", std::to_string(p2p_addresses.size()) + " 个");

    sink.AddRow({"—", "TCP", "8.148.80.173:30003", "生产 TCP ICE 端口",
                 "只读探测：点击卡片右上「公网只读探测」"});
    sink.Log("生产 TCP ICE 目标 8.148.80.173:30003 仅做只读 connect，不发送应用数据");

    if (rows.empty()) {
        sink.Fail("未枚举到任何 IPv4/IPv6 接口地址");
        return;
    }
    sink.Done("发现 " + std::to_string(rows.size()) + " 条接口地址、" +
              std::to_string(p2p_addresses.size()) +
              " 个 P2P host 候选；公网端口可通过只读探测单独验证");
}

}  // namespace demo04
