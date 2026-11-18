#pragma once

/// @file socket.hpp
/// @brief JinShan REQ-006：UDP/TCP 统一 Socket 抽象与四态错误模型（rd::net）。
///
/// @details 本层只做「轻量 rd::net 封装」：
///          - 底层**复用仓库现有的 `go2cpp::net::Socket`**（生命周期、fd、
///            bind/connect/listen/close 与地址类型全部走它），不在本层新建
///            POSIX 实现；收发仍用 `fd()` 拿到的 fd 做非阻塞系统调用，
///            **不建线程**；
///          - 把内核返回值映射成显式状态：kClosed（FIN）/ kReset（RST）/
///            kTruncated（UDP 报文大于缓冲）/ kWouldBlock（非阻塞重试）四态可分；
///          - 不解析任何协议语义，不接管事件循环，不持有缓冲区所有权。
///
///          缓冲区所有权：ByteView / MutableByteView 是**调用方借用的视图**，
///          本层不做拷贝、不延长其生命周期；缓冲区由调用方保证在调用期间有效。
///
///          平台：Linux/POSIX 用 `go2cpp::net::Socket` + 非阻塞系统调用；
///          Windows 用 Winsock 实现，**全部放在 socket.cpp 的
///          `#if defined(_WIN32)` 分支内**，本头不 include 任何 Windows 头
///          （只用整数 `std::uintptr_t` 保存 SOCKET）。因此 Windows 上
///          `last_system_error()` 返回 Winsock 错误码（WSA*），不是 errno。
///          事件循环在 Windows 必须用 `native_handle()` 取 SOCKET；
///          `fd()` 的 int 在 Windows 上只作诊断（SOCKET 为 UINT_PTR，
///          理论上有截断风险）。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace go2cpp::net {
class Socket;
}  // namespace go2cpp::net

namespace go2cpp::bufio {
struct BatchEntry;
}  // namespace go2cpp::bufio

namespace rd::net {

/// @brief 无效原生句柄的整数表示。
/// @details Windows 的 `INVALID_SOCKET` 是 `(SOCKET)(~0)`（UINT_PTR 全 1）；
///          公共头不引 winsock2.h，故这里用字面量表示。POSIX 分支不使用它。
inline constexpr std::uintptr_t kInvalidNativeHandle =
    ~static_cast<std::uintptr_t>(0);

/// @brief 一次 I/O 操作的状态（四态模型 + 通用错误）。
enum class IoStatus : std::uint8_t {
    kOk = 0,        ///< 成功（Recv 时也可能是「收到 0 字节」，见 kClosed）。
    kWouldBlock = 1,///< 非阻塞下当前不可读写，稍后重试。
    kTimeout = 2,   ///< 带超时的操作（如 connect）到期。
    kClosed = 3,    ///< 对端有序关闭（TCP FIN），流上不会再有任何字节。
    kReset = 4,     ///< 连接被重置（TCP RST / 对端 SO_LINGER=0 后 close）。
    kTruncated = 5, ///< 接收缓冲小于数据报，报文被内核截断（UDP）。
    kIoError = 6,   ///< 其它系统调用错误，errno 见 last_system_error()。
    kInvalid = 7,   ///< 参数非法或对象未打开。
};

/// @brief 返回状态的可读名称，用于日志与测试失败信息；未知值返回 "Unknown"。
///
/// @param status [in] IoStatus 枚举值（kOk..kInvalid）；越界整数值按 "Unknown"
///        处理，不触发未定义行为。
///
/// @return 指向静态字符串常量的只读名称（如 "Ok"、"WouldBlock"）；调用方**不要**
///         释放该指针，只可立即打印或比较。
const char* IoStatusName(IoStatus status) noexcept;

/// @brief SendBatch 单次调用允许提交的最大段数（与 go2cpp::net::Socket::kMaxBatch
///        及内核 IOV_MAX 对齐）。
/// @note SendBatch 是显式批量入口，**不受** SocketOptions/DialOptions 里
///       batch_entries 的限制（该配置只影响单条 SendTo/Send 的隐式切段）。
inline constexpr std::size_t kMaxBatchEntries = 1024;

/// @brief 发送结果。token 是本 socket 上单调递增的发送序号（从 1 开始），
///        无论成功、kWouldBlock 还是错误都会分配，便于上层关联完成事件与重试。
struct SendResult {
    IoStatus status{IoStatus::kOk};
    std::uint64_t token{0};
};

/// @brief 网络端点（主机名或 IP 字面量 + 主机字节序端口）。
/// @note host 为空表示通配地址（仅绑定时有意义）；port 为 0 表示由内核分配。
struct Endpoint {
    std::string host;
    std::uint16_t port{0};

    /// @brief 是否为空端点（host 为空且 port 为 0）。
    ///
    /// @return true 表示未设置；调用方应跳过发送/绑定，不要把它当通配地址。
    bool empty() const noexcept { return host.empty() && port == 0; }
};

/// @brief 端点相等（host 逐字节相等 且 port 相等）。
///
/// @param a [in] 左操作数端点。
/// @param b [in] 右操作数端点。
/// @return true 表示两者指向同一 host:port；调用方据此去重或判断同一目标。
inline bool operator==(const Endpoint& a, const Endpoint& b) noexcept {
    return a.port == b.port && a.host == b.host;
}
/// @brief 端点不等（operator== 的取反）。
///
/// @param a [in] 左操作数端点。
/// @param b [in] 右操作数端点。
/// @return true 表示 host 或 port 至少一个不同。
inline bool operator!=(const Endpoint& a, const Endpoint& b) noexcept {
    return !(a == b);
}

/// @brief 只读字节视图（借用，不拥有）。
struct ByteView {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};
};

/// @brief 可写字节视图（借用，不拥有）。
struct MutableByteView {
    std::uint8_t* data{nullptr};
    std::size_t size{0};
};

/// @brief UDP 打开选项。
struct SocketOptions {
    /// @brief SO_RCVBUF，0 = 用系统默认；有效范围 (0, INT_MAX]。
    /// @note 超过 INT_MAX 时 Open 返回 kInvalid/EOVERFLOW，不会静默截断为负数。
    std::uint32_t recv_buffer_bytes{0};
    /// @brief SO_SNDBUF，0 = 用系统默认；有效范围 (0, INT_MAX]。
    /// @note 超过 INT_MAX 时 Open 返回 kInvalid/EOVERFLOW。
    std::uint32_t send_buffer_bytes{0};
    bool reuse_address{false};           ///< SO_REUSEADDR。
    bool broadcast{false};               ///< SO_BROADCAST。

    // ---- 批量写（复用 go2cpp 的 bufio 批量能力；默认全关 = 单次 send）----
    /// @brief 聚合阈值（字节）。0 = 关闭批量路径，走单次 send/sendto。
    /// @note 开启后单次 SendTo/Send 会按 `batch_entries` 切成多段，
    ///       由 `SocketBatchWriter` 用一次 `writev`/`sendmmsg` 提交。
    std::uint32_t batch_bytes{0};
    /// @brief 单次批量提交的段数上限（iovec / sendmsg 数组长度），0 视为 1。
    std::uint32_t batch_entries{0};
    /// @brief TCP 走 `writev(2)` 批量提交（仅在 batch_bytes > 0 时生效）。
    bool enable_writev{false};
    /// @brief UDP 走 `sendmmsg(2)` 批量提交（仅在 batch_bytes > 0 时生效）。
    bool enable_sendmmsg{false};
};

/// @brief TCP 拨号选项。
struct DialOptions {
    std::chrono::milliseconds connect_timeout{std::chrono::milliseconds(3000)};
    bool tcp_no_delay{true};             ///< TCP_NODELAY。
    /// @brief SO_RCVBUF，0 = 用系统默认；有效范围 (0, INT_MAX]。
    /// @note 超过 INT_MAX 时 Open 返回 kInvalid/EOVERFLOW。
    std::uint32_t recv_buffer_bytes{0};
    /// @brief SO_SNDBUF，0 = 用系统默认；有效范围 (0, INT_MAX]。
    /// @note 超过 INT_MAX 时 Open 返回 kInvalid/EOVERFLOW。
    std::uint32_t send_buffer_bytes{0};

    // ---- 批量写（同 SocketOptions，默认全关）----
    /// @brief 聚合阈值（字节）。0 = 关闭批量路径，走单次 send。
    std::uint32_t batch_bytes{0};
    /// @brief 单次批量提交的段数上限（iovec 长度），0 视为 1。
    std::uint32_t batch_entries{0};
    /// @brief 走 `writev(2)` 批量提交（仅在 batch_bytes > 0 时生效）。
    bool enable_writev{false};
};

/// @brief 打开结果：成功时持有可移动的对象，失败时只带状态与 errno。
/// @tparam T 需要可移动；失败分支不构造 T。
template <typename T>
class Result;

/// @brief UDP 套接字：非阻塞、无连接（SendTo 显式给目标），可绑定本地端点。
class DatagramSocket {
public:
    /// @brief 构造未打开的 socket（valid()==false；Open 成功后才可用）。
    DatagramSocket() noexcept = default;
    /// @brief 析构：等价于 Close()，释放 fd 与底层 socket。
    ~DatagramSocket();

    /// @brief 禁止拷贝：socket 独占 fd，拷贝会导致双重关闭。
    DatagramSocket(const DatagramSocket&) = delete;
    /// @brief 禁止拷贝赋值：同拷贝构造，避免双重关闭。
    DatagramSocket& operator=(const DatagramSocket&) = delete;
    /// @brief 移动构造：转移 fd/端点/批量配置，源对象变为未打开。
    ///
    /// @param other [in,out] 源 socket；移动后 valid()==false。
    DatagramSocket(DatagramSocket&& other) noexcept;
    /// @brief 移动赋值：先关闭自身再接管源对象，源对象变为未打开。
    ///
    /// @param other [in,out] 源 socket；移动后 valid()==false。
    /// @return 本对象的引用。
    DatagramSocket& operator=(DatagramSocket&& other) noexcept;

    /// @brief 打开并绑定本地端点（port=0 由内核分配）。
    ///
    /// @param local [in] 本地绑定端点；host 为空表示通配地址（INADDR_ANY），
    ///        port=0 由内核分配，成功后可用 local_endpoint() 读回。
    /// @param options [in] socket 选项快照（收发缓冲/reuse/broadcast/批量写配置）；
    ///        默认值等价于普通单次 send 的 UDP socket。收发缓冲字节数须 <= INT_MAX，
    ///        否则返回 kInvalid/EOVERFLOW（不做隐式截断）。
    ///
    /// @return
    /// - `ok()`：已绑定并处于非阻塞模式，用 `value()`/`operator->` 取对象；
    /// - `!ok()`：`status()` 为 kIoError/kInvalid，`system_error()` 是 errno /
    ///   WSA 错误码——调用方**必须**读它决定重试或上报，不要假定 socket 已打开。
    static Result<DatagramSocket> Open(const Endpoint& local,
                                       const SocketOptions& options = {});

    /// @brief 发送一个数据报。UDP 语义为「全有或全无」，不产生部分发送。
    ///
    /// @param data [in] 数据报载荷借用视图；调用期间有效即可（同步拷入内核）。
    /// @param to [in] 目标端点；每次独立，不依赖连接状态。
    /// @param out [out] 可空。非空时写入本次的 status/token（token 每次分配，含
    ///        失败调用）；失败时 status 为错误码。
    ///
    /// @return
    /// - kOk：整条数据报已交给内核；
    /// - kWouldBlock：发送缓冲满，未发送——调用方应等可写事件后重试；
    /// - kTruncated：载荷超过内核/路径上限——调用方应分片；
    /// - kIoError/kInvalid/kClosed/kReset：见 last_system_error()，不要重试同一连接。
    IoStatus SendTo(ByteView data, const Endpoint& to, SendResult* out);

    /// @brief 设置 SendBatch 的缺省目标端点（只解析地址，不发送数据报）。
    ///
    /// @param to [in] 目标端点（host 可为主机名，本函数解析并缓存）；之后的
    ///        SendBatch 使用该快照。
    /// @param out [out] 可空。非空时写入 status/token（token 每次分配）；失败时
    ///        status 为错误码、token 仍递增。
    ///
    /// @return
    /// - kOk：目标已更新，可继续 SendBatch；
    /// - kInvalid：参数非法或对象未打开（errno 见 last_system_error()）——调用方
    ///   **不要**在失败后直接 SendBatch，先修参数或重开 socket。
    IoStatus SetBatchTarget(const Endpoint& to, SendResult* out = nullptr);

    /// @brief 一次 `sendmmsg(2)` 提交多条数据报（显式批量入口，不阻塞）。
    ///
    /// @details 目标地址来自最近一次 `SetBatchTarget()` 或 `SendTo()` 解析出的
    ///          端点；从未设置过目标时返回 `kInvalid`（errno=EDESTADDRREQ）。
    ///          每条 `entries[i]` 就是**一条独立数据报**，按数组顺序提交；
    ///          size==0 且 data 非空的段提交为空数据报。
    ///          始终走 `SocketBatchWriter::SendToBatch`（一次 `sendmmsg`），
    ///          **不受** `SocketOptions::batch_bytes/batch_entries/
    ///          enable_sendmmsg` 影响——后者只控制单条 `SendTo` 的隐式切段。
    ///
    /// @param entries [in] 数据报数组；每条一项，只在调用期间借用，不保存指针。
    /// @param count [in] 数组长度；0 是合法 no-op（返回 kOk，不产生系统调用）。
    ///        单次最多提交 min(count, kMaxBatchEntries) 段。
    /// @param out [out] 可空。非空时写入本次的 status/token（token 每次分配，
    ///        **不**编码段数）；失败时 status 为错误码。
    ///
    /// @return kOk/kWouldBlock 等状态见下方 @par 返回值；无论返回值如何，
    ///         调用方**必须**用 last_batch_submitted() 判断实际提交前缀。
    ///
    /// @par 上限与截断
    ///      单次最多提交 `min(count, kMaxBatchEntries)` 段（kMaxBatchEntries=1024）。
    ///      超出部分**本次不提交**：返回 `kOk` 时 `last_batch_submitted()` 为
    ///      1024，调用方应从第 1024 段继续提交。
    ///
    /// @par 部分提交规则
    ///      内核发送缓冲不足时 `sendmmsg` 只提交前 K 条：本函数返回
    ///      `kWouldBlock`，`last_batch_submitted() == K`（0 < K < 提交上限），
    ///      表示 `entries[0..K)` 已整条进入内核、`entries[K..)` 均未提交，
    ///      调用方从第 K 条重试即可（UDP 不会产生半条数据报）。token 仍是
    ///      本次调用的发送序号，**不**编码段数。
    ///
    /// @par 返回值
    ///      - kOk：提交上限内的段全部提交（`last_batch_submitted()==limit`）；
    ///      - kWouldBlock：一条都没提交（K==0）或只提交了前 K 条；
    ///      - kInvalid/kIoError/kReset/kClosed/kTimeout：参数非法或系统错误，
    ///        errno 见 last_system_error()；非阻塞入口内部不等待，EAGAIN 一律
    ///        映射成 kWouldBlock。
    /// @note `count == 0` 是合法 no-op：返回 kOk，不产生系统调用，
    ///       `last_batch_submitted()==0`，token 仍按调用分配。
    /// @note entries 只在调用期间借用，本函数不保存指针。
    IoStatus SendBatch(const go2cpp::bufio::BatchEntry* entries, std::size_t count,
                       SendResult* out);

    /// @brief 最近一次 SendBatch 已**完整提交**的前缀段数 K。
    ///
    /// @return K∈[0, 本次提交上限]；调用方应从 entries[K] 继续提交剩余段。
    std::size_t last_batch_submitted() const noexcept { return last_batch_submitted_; }

    /// @brief 接收一个数据报。缓冲不足时返回 kTruncated，*received 给出**实际报文长度**。
    ///
    /// @param buf [in,out] 接收缓冲借用视图（data + capacity）；写入范围
    ///        [0, min(size, 报文长度))，调用期间有效即可。
    /// @param from [out] 可空。非空时写入发送方端点；失败时保持原值（可能未写）。
    /// @param received [out] 可空。非空时写入实际报文长度（kTruncated 时大于
    ///        buf.size）；kOk/kTruncated 之外保持原值。
    ///
    /// @return
    /// - kOk：收到 1 条数据报，长度见 *received；
    /// - kTruncated：数据报大于缓冲，已按缓冲截断——调用方**不要**把 *received
    ///   当缓冲内长度，应换更大缓冲重试；
    /// - kWouldBlock：暂无数据，稍后重试；其它错误见 last_system_error()。
    IoStatus RecvFrom(MutableByteView buf, Endpoint* from, std::size_t* received);

    /// @brief 关闭并释放 fd；幂等。
    void Close() noexcept;

    /// @brief 是否持有可用句柄（POSIX: fd>=0；Windows: SOCKET != INVALID_SOCKET）。
    ///
    /// @return true 表示可继续收发；false 表示未打开或已 Close——调用方**不要**
    ///         对返回 false 的对象调用收发接口。
    bool valid() const noexcept {
#if defined(_WIN32)
        return native_socket_ != kInvalidNativeHandle;
#else
        return fd_ >= 0;
#endif
    }
    /// @brief POSIX fd；Windows 上返回 SOCKET 的低 32 位（仅诊断，可能为负）。
    ///
    /// @return 非负 fd（Windows 可能被截断/为负）；仅用于日志/诊断，注册等待
    ///         请用 native_handle()。
    int fd() const noexcept { return fd_; }
    /// @brief 原生句柄：POSIX 为 fd，Windows 为 SOCKET（事件循环用它注册等待）。
    ///
    /// @return 打开时是 fd/SOCKET；未打开时是 -1/kInvalidNativeHandle——调用方
    ///         **不要**把它传给 poll/WSAEventSelect。
    std::uintptr_t native_handle() const noexcept;
    /// @brief 本端绑定端点（Open 时记录的快照）。
    ///
    /// @return 端点副本（host + 主机字节序端口）；未打开时为空端点。
    Endpoint local_endpoint() const noexcept { return local_; }
    /// @brief 最近一次系统调用错误（POSIX: errno；Windows: WSA* 错误码）。
    ///
    /// @return 0 表示无错误；非 0 只在最近一次操作失败时有意义（成功调用不保证
    ///         清零）。调用方**不要**把它当线程局部错误，仅在操作后立即读取。
    int last_system_error() const noexcept { return last_error_; }

private:
    int fd_{-1};
    Endpoint local_{};
    std::uint64_t next_token_{0};
    int last_error_{0};
#if defined(_WIN32)
    /// @brief Windows：Winsock 句柄（UINT_PTR 宽，不能塞进 int，故单独保存）。
    std::uintptr_t native_socket_{kInvalidNativeHandle};
#else
    /// @brief 底层 go2cpp Socket（拥有 fd；Close 走它的 close）。
    std::shared_ptr<go2cpp::net::Socket> socket_;
#endif
    /// @brief 批量配置快照（Open 时从 SocketOptions 拷入）。
    std::uint32_t batch_bytes_{0};
    std::uint32_t batch_entries_{0};
    bool enable_sendmmsg_{false};
    /// @brief SendBatch 已完整提交的前缀段数（最近一次调用）。
    std::size_t last_batch_submitted_{0};
    /// @brief SendBatch 的缺省目标（SetBatchTarget 或最近一次 SendTo 写入）。
    Endpoint batch_target_{};
};

/// @brief TCP 流套接字：非阻塞连接 + 非阻塞收发。
class StreamSocket {
public:
    /// @brief 构造未打开的 socket（valid()==false；Open 成功后才可用）。
    StreamSocket() noexcept = default;
    /// @brief 析构：等价于 Close()，释放 fd 与底层 socket。
    ~StreamSocket();

    /// @brief 禁止拷贝：socket 独占 fd，拷贝会导致双重关闭。
    StreamSocket(const StreamSocket&) = delete;
    /// @brief 禁止拷贝赋值：同拷贝构造，避免双重关闭。
    StreamSocket& operator=(const StreamSocket&) = delete;
    /// @brief 移动构造：转移 fd/端点/批量配置，源对象变为未打开。
    ///
    /// @param other [in,out] 源 socket；移动后 valid()==false。
    StreamSocket(StreamSocket&& other) noexcept;
    /// @brief 移动赋值：先关闭自身再接管源对象，源对象变为未打开。
    ///
    /// @param other [in,out] 源 socket；移动后 valid()==false。
    /// @return 本对象的引用。
    StreamSocket& operator=(StreamSocket&& other) noexcept;

    /// @brief 非阻塞连接到远端（带 connect_timeout），成功后保持非阻塞。
    ///
    /// @param remote [in] 远端端点（host 可为域名/IP，port 必填）；空 host 非法。
    /// @param options [in] 拨号选项（连接超时/TCP_NODELAY/收发缓冲/批量写）；
    ///        默认 3s 超时、开启 TCP_NODELAY。收发缓冲字节数须 <= INT_MAX，
    ///        否则返回 kInvalid/EOVERFLOW。
    ///
    /// @return
    /// - `ok()`：已连接且保持非阻塞，可 Send/Recv；
    /// - `!ok()`：`status()` 为 kTimeout/kIoError/kInvalid，`system_error()` 是
    ///   errno/WSA 错误码——调用方**不要**对该对象继续收发，按连接失败处理。
    static Result<StreamSocket> Open(const Endpoint& remote,
                                     const DialOptions& options = {});

    /// @brief 发送。可能部分发送：kOk 时用 last_transferred() 取得实发字节数，
    ///        调用方应推进视图后继续发送剩余部分。
    ///
    /// @param data [in] 待发送字节借用视图；调用期间有效即可。
    /// @param out [out] 可空。非空时写入本次的 status/token（token 每次分配，含
    ///        失败与部分发送）；失败时 status 为错误码。
    ///
    /// @return
    /// - kOk：写入 >0 字节（可能小于 data.size，见 last_transferred()）；
    /// - kWouldBlock：发送缓冲满、0 字节写入——调用方应等可写事件后从上次偏移重试；
    /// - kClosed/kReset/kIoError：连接已不可用，停止重试并关闭。
    IoStatus Send(ByteView data, SendResult* out);

    /// @brief 一次 `writev(2)` 提交全部段（显式批量入口，不阻塞）。
    ///
    /// @details 所有段按数组顺序写入同一字节流，等价于把各段拼成一块后一次
    ///          `write`，但保留段边界、不需要调用方先拷贝成大缓冲。始终走
    ///          `SocketBatchWriter::WriteBatch`，**不受** `DialOptions::batch_*`
    ///          与 `enable_writev` 影响——后者只控制单条 `Send` 的隐式切段。
    ///
    /// @param entries [in] 待写段数组；只在调用期间借用，不保存指针。
    /// @param count [in] 段数；0 是合法 no-op（返回 kOk，不产生系统调用），
    ///        单次最多提交 min(count, kMaxBatchEntries) 段。
    /// @param out [out] 可空。非空时写入本次的 status/token（token 每次分配）；
    ///        失败时 status 为错误码。
    ///
    /// @return kOk/kWouldBlock 等状态见下方 @par 部分提交规则；无论返回值如何，
    ///         调用方**必须**用 last_batch_submitted() 与 last_transferred()
    ///         计算续写偏移。
    ///
    /// @par 上限与截断
    ///      单次最多提交 `min(count, kMaxBatchEntries)` 段（1024）；超出部分
    ///      本次不提交，返回 `kOk` 且 `last_batch_submitted()==1024`。
    ///
    /// @par 部分提交规则
    ///      对端读得慢、发送缓冲放不下全部段时，`writev` 只写入前若干字节：
    ///      - 返回 `kWouldBlock`；
    ///      - `last_batch_submitted() == K`：`entries[0..K)` 已**整段**写入；
    ///      - `last_transferred()` 为实际写入的总字节数，满足
    ///        `prefix(K) <= last_transferred() < prefix(K+1)`，其中
    ///        `prefix(K)` 是前 K 段字节和；
    ///      - 调用方应从第 K 段继续，并把该段起点前移
    ///        `last_transferred() - prefix(K)` 字节（该段可能已被部分写入）。
    ///      `kOk` 表示提交上限内的段全部写入（`last_batch_submitted()==limit`）。
    ///
    /// @par 其它
    ///      - `count == 0`：kOk no-op，不产生系统调用；
    ///      - 内部 timeout=0，不等待、不重试；EAGAIN 映射成 kWouldBlock；
    ///      - entries 仅借用，不保存指针。
    IoStatus SendBatch(const go2cpp::bufio::BatchEntry* entries, std::size_t count,
                       SendResult* out);

    /// @brief 最近一次 SendBatch 已**整段提交**的前缀段数 K。
    ///
    /// @return K∈[0, 本次提交上限]；调用方从 entries[K] 继续，段内偏移由
    ///         last_transferred() 与 prefix(K) 计算。
    std::size_t last_batch_submitted() const noexcept { return last_batch_submitted_; }

    /// @brief 接收。返回 0 字节且无错误 → kClosed（FIN）；ECONNRESET → kReset。
    ///
    /// @param buf [in,out] 接收缓冲借用视图；写入 [0, min(size, 可读字节))。
    /// @param received [out] 可空。非空时写入实际读到的字节数（kOk 时 >0，kClosed
    ///        时 0，其它错误时保持原值）。
    ///
    /// @return
    /// - kOk：读到字节，长度见 *received；
    /// - kClosed：对端有序关闭（FIN），之后不会再有字节——调用方应关闭连接；
    /// - kReset：连接被重置——调用方不要重试同一连接；
    /// - kWouldBlock：暂无数据，稍后重试。
    IoStatus Recv(MutableByteView buf, std::size_t* received);

    /// @brief 关闭并释放 fd；幂等。
    void Close() noexcept;

    /// @brief 是否持有可用句柄（POSIX: fd>=0；Windows: SOCKET != INVALID_SOCKET）。
    ///
    /// @return true 表示可继续收发；false 表示未打开或已 Close——调用方**不要**
    ///         对返回 false 的对象调用收发接口。
    bool valid() const noexcept {
#if defined(_WIN32)
        return native_socket_ != kInvalidNativeHandle;
#else
        return fd_ >= 0;
#endif
    }
    /// @brief POSIX fd；Windows 上返回 SOCKET 的低 32 位（仅诊断，可能为负）。
    ///
    /// @return 非负 fd（Windows 可能被截断/为负）；仅用于日志/诊断，注册等待
    ///         请用 native_handle()。
    int fd() const noexcept { return fd_; }
    /// @brief 原生句柄：POSIX 为 fd，Windows 为 SOCKET（事件循环用它注册等待）。
    ///
    /// @return 打开时是 fd/SOCKET；未打开时是 -1/kInvalidNativeHandle——调用方
    ///         **不要**把它传给 poll/WSAEventSelect。
    std::uintptr_t native_handle() const noexcept;
    /// @brief 远端端点（Open 时记录的快照）。
    ///
    /// @return 端点副本（host + 主机字节序端口）；未连接时为空端点。
    Endpoint peer_endpoint() const noexcept { return peer_; }
    /// @brief 本端端点（Open 时记录的快照）。
    ///
    /// @return 端点副本（host + 主机字节序端口）；未连接时为空端点。
    Endpoint local_endpoint() const noexcept { return local_; }
    /// @brief 最近一次 Send/SendBatch 实际写入的字节总数。
    ///
    /// @return kOk/kWouldBlock 时是本函数视角的真实写入量（可能小于请求量）；
    ///         其它错误时为 0 或上次值。调用方据此推进视图偏移。
    std::size_t last_transferred() const noexcept { return last_transferred_; }
    /// @brief 最近一次系统调用错误（POSIX: errno；Windows: WSA* 错误码）。
    ///
    /// @return 0 表示无错误；非 0 只在最近一次操作失败时有意义（成功调用不保证
    ///         清零）。调用方**不要**把它当线程局部错误，仅在操作后立即读取。
    int last_system_error() const noexcept { return last_error_; }

private:
    int fd_{-1};
    Endpoint peer_{};
    Endpoint local_{};
    std::uint64_t next_token_{0};
    std::size_t last_transferred_{0};
    int last_error_{0};
#if defined(_WIN32)
    /// @brief Windows：Winsock 句柄（UINT_PTR 宽，不能塞进 int，故单独保存）。
    std::uintptr_t native_socket_{kInvalidNativeHandle};
#else
    /// @brief 底层 go2cpp Socket（拥有 fd；Close 走它的 close）。
    std::shared_ptr<go2cpp::net::Socket> socket_;
#endif
    /// @brief 批量配置快照（Open 时从 DialOptions 拷入）。
    std::uint32_t batch_bytes_{0};
    std::uint32_t batch_entries_{0};
    bool enable_writev_{false};
    /// @brief SendBatch 已整段提交的前缀段数（最近一次调用）。
    std::size_t last_batch_submitted_{0};
};

/// @brief 最小 Result：成功时持有 T，失败时带 IoStatus + errno。
/// @note 仅允许在 T 完整类型可见后使用（.cpp 与测试中）。
template <typename T>
class Result {
public:
    /// @brief 构造成功结果。
    ///
    /// @param value [in] 成功值，移动进内部 optional。
    /// @return `ok()` 为 true 的结果；调用方用 value()/operator-> 取对象。
    static Result Ok(T value) {
        Result r;
        r.status_ = IoStatus::kOk;
        r.value_.emplace(std::move(value));
        return r;
    }
    /// @brief 构造失败结果。
    ///
    /// @param status [in] 失败状态（kIoError/kInvalid 等；不要传 kOk）。
    /// @param system_error [in] 系统错误码（POSIX errno / Windows WSA*）；0 表示无。
    /// @return `ok()` 为 false 的结果；调用方**不要**取 value()。
    static Result Err(IoStatus status, int system_error = 0) {
        Result r;
        r.status_ = status;
        r.system_error_ = system_error;
        return r;
    }

    /// @brief 是否成功。
    ///
    /// @return true 表示 status==kOk 且持有值；false 时只能读 status/system_error。
    bool ok() const noexcept { return status_ == IoStatus::kOk && value_.has_value(); }
    /// @brief 本次操作状态。
    ///
    /// @return 失败时是 Err 传入的状态；kOk 表示成功。
    IoStatus status() const noexcept { return status_; }
    /// @brief 系统错误码。
    ///
    /// @return errno / WSA* 错误码；0 表示无错误或未提供。
    int system_error() const noexcept { return system_error_; }

    /// @brief 取值的非 const 引用。
    ///
    /// @return 内部值引用；仅 ok() 为 true 时有效（否则 optional 为空，行为未定义）。
    T& value() & { return value_.value(); }
    /// @brief 取值的 const 引用。
    ///
    /// @return 内部值常量引用；仅 ok() 为 true 时有效。
    const T& value() const& { return value_.value(); }
    /// @brief 移动取值。
    ///
    /// @return 右值引用（移出内部值）；仅 ok() 为 true 时有效，移出后不要复用。
    T&& value() && { return std::move(value_.value()); }
    /// @brief 指针访问。
    ///
    /// @return 指向内部值的指针；仅 ok() 为 true 时有效。
    T* operator->() { return &value_.value(); }
    /// @brief 指针访问（const）。
    ///
    /// @return 指向内部值的 const 指针；仅 ok() 为 true 时有效。
    const T* operator->() const { return &value_.value(); }
    /// @brief 解引用访问。
    ///
    /// @return 内部值引用；仅 ok() 为 true 时有效。
    T& operator*() { return value_.value(); }
    /// @brief 解引用访问（const）。
    ///
    /// @return 内部值 const 引用；仅 ok() 为 true 时有效。
    const T& operator*() const { return value_.value(); }

private:
    Result() = default;

    IoStatus status_{IoStatus::kInvalid};
    int system_error_{0};
    std::optional<T> value_;
};

}  // namespace rd::net
