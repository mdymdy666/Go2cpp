/**
 * @file address_resolve.cpp
 * @brief `Address::Lookup*()` 的实现：getaddrinfo + Fiber 感知的阻塞区声明。
 * @details 这是地址层的**运行时分支**：解析域名要调 `getaddrinfo()`，而它是
 *          不可中断的同步系统调用，必须按 H-04 在受管 Fiber 里声明阻塞区；
 *          失败时还要打一条 WARN。因此本文件依赖 `go2cpp_scheduler` 与
 *          `go2cpp_log`，被编进 `go2cpp_network`，**不进**零依赖的
 *          `go2cpp_net_addr`（纯地址运算留在 `address.cpp`）。
 *
 * ## 模块定位
 * `address.hpp` 的 DNS 部分：`Lookup()` / `LookupAny()` / `LookupAnyIPAddress()`。
 * 拆分理由见 `docs/modules/low-dependency-architecture.md`：纯地址函数不碰
 * 调度器，DNS 需要阻塞区，二者混在一个 TU 里会让「只想解析字面量地址」的
 * 使用者被迫拖入整个并发运行时。
 *
 * ## 本文件定义什么
 * - 匿名命名空间里的 `host:port` 拆分（`service_host` / `service_port`）；
 * - `Address::Lookup()` / `LookupAny()` / `LookupAnyIPAddress()`。
 *
 * ## 边界与陷阱
 * - `Lookup()` 的 `AI_ADDRCONFIG` 会按本机配置过滤地址族（例如无 IPv6 网卡时
 *   不返回 AAAA），这是与「纯 DNS 查询」的区别；
 * - 阻塞区只覆盖这一次 `getaddrinfo`，不跨 Fiber park/yield，满足
 *   `BlockingRegion` 的使用约束。
 */
#include "go2cpp/network/address.hpp"

#include "go2cpp/concurrency/scheduler/scheduler.hpp"
#include "go2cpp/log.hpp"

#include "go2cpp/platform/net_types.hpp"

// 内部头（不进公开 include/）：Windows 上 getaddrinfo 也要求先 WSAStartup。
#include "winsock_init.hpp"

#include <optional>

namespace go2cpp::net {

namespace {
std::string service_host(const std::string& host) {
    if (!host.empty() && host.front() == '[') {
        const auto close = host.find(']');
        return close == std::string::npos ? host : host.substr(1, close - 1);
    }
    const auto colon = host.rfind(':');
    if (colon != std::string::npos && host.find(':') == colon) return host.substr(0, colon);
    return host;
}
std::string service_port(const std::string& host) {
    if (!host.empty() && host.front() == '[') {
        const auto close = host.find(']');
        if (close != std::string::npos && close + 1 < host.size() && host[close + 1] == ':')
            return host.substr(close + 2);
        return {};
    }
    const auto colon = host.rfind(':');
    if (colon != std::string::npos && host.find(':') == colon) return host.substr(colon + 1);
    return {};
}
}  // namespace

/**
 * @brief 解析 host:service，保留 getaddrinfo 返回的全部候选。
 *
 * ## 步骤
 * step1. 清空结果，按 family/type/protocol 填 hints（`AI_ADDRCONFIG`）；
 * step2. 用 `service_host()`/`service_port()` 拆 `host:port`（支持 `[v6]:port`）；
 * step3. `getaddrinfo()`，失败返回 false；
 * step4. 逐项 `Create()` 并 push（保持系统返回顺序）；
 * step5. `freeaddrinfo()`，返回结果是否非空。
 */
bool Address::Lookup(std::vector<Ptr>& result, const std::string& host,
                     int family, int type, int protocol) {
    // Windows 的 getaddrinfo 要求进程已完成 Winsock 初始化；失败时 errno 已设置。
    if (!EnsureWinsock()) return false;
    result.clear();
    addrinfo hints{};
    hints.ai_family = family;
    hints.ai_socktype = type;
    hints.ai_protocol = protocol;
    hints.ai_flags = AI_ADDRCONFIG;
    const std::string node = service_host(host);
    const std::string service = service_port(host);
    // 端口必须在 0..65535：glibc 的 getaddrinfo 对 "99999" 会静默截断为 34463、
    // 对 "65536" 取 0，让调用方以为解析成功却连到错误端口（A4 P1，实测
    // LookupAnyIPAddress("127.0.0.1:99999")->port()==34463）。
    if (!service.empty()) {
        if (service.size() > 5) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("net.address"))
                << "invalid port (too long): host=" << host;
            return false;
        }
        unsigned long port_value = 0;
        for (const char ch : service) {
            if (ch < '0' || ch > '9') {
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("net.address"))
                    << "invalid port (non-numeric): host=" << host;
                return false;
            }
            port_value = port_value * 10 + static_cast<unsigned long>(ch - '0');
        }
        if (port_value > 65535UL) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("net.address"))
                << "invalid port (>65535): host=" << host;
            return false;
        }
    }
    addrinfo* list = nullptr;
    // H-04：getaddrinfo 是典型的不可中断同步调用——glibc resolver 内部直接
    // 走 socket/connect/poll，不经过本库的 Hook；DNS 慢时当前 M 会被卡住
    // 5–20s（默认 timeout:5 attempts:2），期间这个 P 上的其他 G 全部停摆。
    // 受管 Fiber 里显式声明阻塞区：enter_blocking 把 M 标为 kBlocking、
    // blocking_workers+1，sysmon 超过 long_syscall_threshold 后解绑 P 并
    // 申请替代 M，排队的 G 才能继续运行。普通 OS 线程（current_task() 为空）
    // 上构造是 no-op，不引入额外语义。region 只覆盖这一次 getaddrinfo，
    // 不跨 Fiber park/yield，满足 BlockingRegion 的使用约束。
    // step3: node/service 为空时传 nullptr（表示任意地址/端口）。
    int error = 0;
    {
        std::optional<go2cpp::BlockingRegion> blocking_region;
        if (go2cpp::Scheduler::current_task() != nullptr) {
            blocking_region.emplace();
        }
        error = ::getaddrinfo(node.empty() ? nullptr : node.c_str(),
                              service.empty() ? nullptr : service.c_str(),
                              &hints, &list);
    }
    if (error != 0) {
        // 失败原因在 errno 之外（gai_strerror），调用方只能看到 bool；
        // 这里补一条 WARN，不改变返回值与结果清空语义。
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("net.address"))
            << "getaddrinfo failed: host=" << host << " error=" << error
            << " (" << ::gai_strerror(error) << ")";
        return false;
    }
    for (auto* item = list; item; item = item->ai_next) {
        auto address = Create(item->ai_addr, static_cast<socklen_t>(item->ai_addrlen));
        if (address) result.push_back(std::move(address));
    }
    ::freeaddrinfo(list);
    return !result.empty();
}

Address::Ptr Address::LookupAny(const std::string& host, int family, int type, int protocol) {
    std::vector<Ptr> result;
    return Lookup(result, host, family, type, protocol) ? result.front() : Ptr{};
}

std::shared_ptr<IPAddress> Address::LookupAnyIPAddress(const std::string& host,
                                                        int family, int type,
                                                        int protocol) {
    std::vector<Ptr> result;
    if (!Lookup(result, host, family, type, protocol)) return {};
    for (auto& address : result) {
        if (auto ip = std::dynamic_pointer_cast<IPAddress>(address)) return ip;
    }
    return {};
}

}  // namespace go2cpp::net
