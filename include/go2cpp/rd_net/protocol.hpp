#pragma once

/// @file protocol.hpp
/// @brief JinShan REQ-008：协议注入入口（rd::net）。
///
/// @details 边界（G6）：本层只提供「把自定义协议挂到 EventLoop 上」的窄接口——
///          借用视图、SendTo 入队、定时器、detach 原因；**不解析任何字节**：
///          不认 magic、不校验字段、不分帧、不重排、不做重传决策、不做握手、
///          不统计协议层丢包。回调全部在 loop 线程（沿用 REQ-007 的单线程约束）。
///
///          命名空间：REQ-007 / REQ-008 统一到 `rd::net`（不再有 `rd::net::plugin`）。
///          依赖方向是单向的：`event_loop.hpp` → `protocol.hpp` → `socket.hpp`；
///          本头只前置声明 `EventLoop` / `ProtocolContext`，不反向 include
///          `event_loop.hpp`，因此没有头文件循环。
///
///          同一个类型里有两组回调，用重载区分：
///          - **事件循环层**：`OnAttached(EventLoop&)`、`OnDatagram(ByteView,
///            const Endpoint&)`、`OnDetached()`、`OnData(ByteView)`、`OnClosed()`。
///            `EventLoop::AttachDatagram/AttachStream` 直接回调这一组，不需要
///            `ProtocolContext`；
///          - **协议层**：一律带 `ProtocolContext&`。`AttachProtocol` 挂载后由
///            桥接器回调这一组，插件作者实现的是这一组。
///          桥接器（`protocol.cpp` 内部）同时是 `Protocol` 与 `ProtocolContext`，
///          把事件循环层转发成协议层，所以 JinShan 侧只写一个
///          `class Xxx : public rd::net::Protocol` 即可。
///
///          零拷贝契约：
///          - 收到的 ByteView 是**借用**视图，回调返回后立即失效；
///          - SendTo **不拷贝 payload**，入队后真正 send 发生在同一 tick 的回调
///            返回之后（队列超过单 tick 预算时顺延到后续 tick），因此调用方必须
///            保证这块内存在 OnSendComplete 之前不被复用或释放；要提前复用请自己
///            拷一份（调用方拷贝，而不是本层偷偷拷）。
///
///          单 tick 预算：每个 socket 每个 tick 最多入队发送 64 个数据报（与 REQ-007
///          的收包上限一致），剩余部分由 0ms 定时器在下一个 tick 继续，避免一个
///          协议把 loop 卡住。

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

#include "go2cpp/rd_net/socket.hpp"

namespace rd::net {

/// @brief 事件循环（定义见 event_loop.hpp；本头只前置声明，避免循环依赖）。
class EventLoop;

/// @brief 借用字节视图沿用 socket.hpp 的只读视图（data + size，不拥有内存）。

/// @brief 解绑原因。
enum class DetachReason : std::uint8_t {
    kEof = 0,     ///< 对端有序关闭（TCP FIN）。
    kReset = 1,   ///< 连接被重置（TCP RST）。
    kTimeout = 2, ///< 上层判定超时（由协议层决定，本层不产生）。
    kError = 3,   ///< 底层 I/O 错误。
    kClosed = 4,  ///< 本端显式解绑，或 socket 被事件循环摘除。
};

/// @brief 返回解绑原因的可读名称，用于日志与测试失败信息；未知值返回 "Unknown"。
///
/// @param reason [in] 解绑原因枚举值（kEof..kClosed）；越界整数值按 "Unknown"
///        处理，不触发未定义行为。
///
/// @return 指向静态字符串常量的只读名称（如 "Eof"、"Reset"）；调用方**不要**
///         释放或改写该指针，只可立即打印/比较。
const char* DetachReasonName(DetachReason reason) noexcept;

class ProtocolContext;

/// @brief UDP 协议插件：事件循环层 + 协议层两组回调。
/// @note 插件作者通常只实现协议层（带 `ProtocolContext&` 的那组）；事件循环层
///       是 `EventLoop::AttachDatagram` 直接使用的入口，由 `AttachProtocol` 的
///       桥接器实现并转发。
class Protocol {
public:
    /// @brief 虚析构：允许通过基类指针销毁插件实现。
    virtual ~Protocol() = default;

    // ---- 事件循环层：EventLoop 直接回调（AttachProtocol 挂载时由桥接器实现）----

    /// @brief 绑定到事件循环后回调一次（loop 线程）。
    ///
    /// @param loop [in] 正在运行本协议的事件循环；仅该回调期间有效，不要保存引用。
    virtual void OnAttached(EventLoop& loop) { (void)loop; }

    /// @brief 收到一个数据报。data 是借用视图，回调返回后失效。
    ///
    /// @param data [in] 数据报载荷的借用视图（地址+长度，不拥有内存）；回调返回后
    ///        失效，需要保留请自行拷贝。
    /// @param from [in] 发送方端点（借用引用）；回调返回后失效。
    virtual void OnDatagram(ByteView data, const Endpoint& from) {
        (void)data;
        (void)from;
    }

    /// @brief 从事件循环解绑或 socket 因错误被摘除后回调一次。
    virtual void OnDetached() {}

    // ---- 协议层：AttachProtocol 挂载后由桥接器回调（插件作者实现这一组）----

    /// @brief 绑定后回调一次（loop 线程），可在此调度定时器。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效，不要保存引用。
    virtual void OnAttached(ProtocolContext& context) { (void)context; }

    /// @brief 收到一个数据报。data 是借用视图，回调返回后失效。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效。
    /// @param data [in] 数据报载荷借用视图；回调返回后失效。
    /// @param from [in] 发送方端点借用引用；回调返回后失效。
    virtual void OnDatagram(ProtocolContext& context, ByteView data,
                            const Endpoint& from) {
        (void)context;
        (void)data;
        (void)from;
    }

    /// @brief 定时器到期：先回调本方法（带 id），再执行 ScheduleAfter 注册的
    ///        std::function，两者都在 loop 线程。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效。
    /// @param timer_id [in] ScheduleAfter 返回的定时器 id（>=1）；只用于识别是哪个
    ///        定时器，此时取消它已无意义（已触发）。
    virtual void OnTimer(ProtocolContext& context, std::uint64_t timer_id) {
        (void)context;
        (void)timer_id;
    }

    /// @brief 一个已入队的数据报真正发完（成功或失败）：token 与 SendTo 返回值一致。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效。
    /// @param token [in] SendTo 返回的令牌（>=1），与入队时一致，用于匹配payload。
    /// @param result [in] 实际发送结果（status/token 字段）；调用方据此决定回收
    ///        还是重发 payload。
    virtual void OnSendComplete(ProtocolContext& context, std::uint64_t token,
                                SendResult result) {
        (void)context;
        (void)token;
        (void)result;
    }

    /// @brief 解绑（随后不会再有任何回调）。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效（随后即失效）。
    /// @param reason [in] 解绑原因（kEof/kReset/kTimeout/kError/kClosed）；调用方
    ///        可据此决定是否重连。
    virtual void OnDetached(ProtocolContext& context, DetachReason reason) {
        (void)context;
        (void)reason;
    }
};

/// @brief TCP 流协议插件：事件循环层 + 协议层两组回调。
class StreamProtocol {
public:
    /// @brief 虚析构：允许通过基类指针销毁插件实现。
    virtual ~StreamProtocol() = default;

    // ---- 事件循环层：EventLoop 直接回调（AttachProtocol 挂载时由桥接器实现）----

    /// @brief 绑定到事件循环后回调一次（loop 线程）。
    ///
    /// @param loop [in] 正在运行本协议的事件循环；仅该回调期间有效，不要保存引用。
    virtual void OnAttached(EventLoop& loop) { (void)loop; }

    /// @brief 收到一段字节。data 是借用视图，回调返回后失效。
    ///
    /// @param data [in] 收到的字节借用视图（不拥有内存）；回调返回后失效，需要
    ///        跨回调保留请自行拷贝或缓冲。
    virtual void OnData(ByteView data) { (void)data; }

    /// @brief 对端关闭/重置（随后会自动 Detach，并回调 OnDetached）。
    virtual void OnClosed() {}

    /// @brief 从事件循环解绑后回调一次。
    virtual void OnDetached() {}

    // ---- 协议层：AttachProtocol 挂载后由桥接器回调（插件作者实现这一组）----

    /// @brief 绑定后回调一次（loop 线程）。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效，不要保存引用。
    virtual void OnAttached(ProtocolContext& context) { (void)context; }

    /// @brief 收到一段字节。data 是借用视图，回调返回后失效。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效。
    /// @param data [in] 收到的字节借用视图；回调返回后失效。
    virtual void OnData(ProtocolContext& context, ByteView data) {
        (void)context;
        (void)data;
    }

    /// @brief 解绑（对端关闭时原因通常是 kEof）。
    ///
    /// @param context [in] 本次挂载的上下文；仅回调期间有效（随后即失效）。
    /// @param reason [in] 解绑原因；对端有序关闭是 kEof，本端 Detach 是 kClosed。
    virtual void OnDetached(ProtocolContext& context, DetachReason reason) {
        (void)context;
        (void)reason;
    }
};

/// @brief 回调里拿到的上下文：发送、定时器、本地端点。
/// @note 只在回调期间有效；不要在回调返回后保存引用。
class ProtocolContext {
public:
    /// @brief 虚析构：由桥接器实现并销毁，插件不要自行 delete。
    virtual ~ProtocolContext() = default;

    /// @brief 入队一个数据报，**不同步 send**。返回 token（从 1 开始单调递增），
    ///        真正发送完成后用同一个 token 回调 OnSendComplete。
    ///
    /// @param data [in] 数据报载荷的借用视图；**不拷贝**——入队后到 OnSendComplete
    ///        之前调用方必须保证内存不被复用或释放。空视图表示发送 0 字节数据报。
    /// @param to [in] 目标端点（地址+端口，须已解析）；不做 DNS，不建立连接。
    ///
    /// @return
    /// - `status=kOk`：已入队，`token` 为 OnSendComplete 的匹配键；调用方
    ///   **不要**在回调前释放 data 指向的内存；
    /// - `status=kWouldBlock`：单 tick 队列已满（未入队，token=0）——调用方应缓存
    ///   数据并在下一 tick 重试，或主动丢弃；
    /// - `status=kInvalid`：已解绑（未入队，token=0）——调用方按连接已死处理，
    ///   **不要**重试。
    virtual SendResult SendTo(ByteView data, const Endpoint& to) = 0;

    /// @brief 延迟 delay 后在 loop 线程回调（返回定时器 id，>0；0 表示已解绑）。
    ///
    /// @param delay [in] 延迟毫秒数，范围 [-2^63, 2^63)；负数按 0（下一 tick）处理。
    /// @param callback [in] 到期回调；不得为空 std::function，捕获的资源须存活到
    ///        回调执行或解绑。
    ///
    /// @return 定时器 id（>=1）；0 表示已解绑（不会再回调）——调用方**不要**用 0
    ///         去取消，按调度失败处理。
    virtual std::uint64_t ScheduleAfter(std::chrono::milliseconds delay,
                                       std::function<void()> callback) = 0;

    /// @brief 本端绑定端点（Attach 时的快照）。
    ///
    /// @return 本端端点的常量引用（Attach 时快照，不随对端变化）；引用在挂载期间
    ///         有效。调用方**不要**在 attachment 析构后继续使用该引用。
    virtual const Endpoint& LocalEndpoint() const = 0;
};

/// @brief 一次挂载的 RAII 句柄：析构时自动解绑（并回调 OnDetached）。
/// @note 必须比 Protocol/StreamProtocol 与 EventLoop 先析构。
class ProtocolAttachment {
public:
    /// @brief 默认构造空句柄（基类，仅供桥接器派生；不持有任何挂载）。
    ProtocolAttachment() = default;
    /// @brief 虚析构：派生类在此完成解绑并回调 OnDetached。
    virtual ~ProtocolAttachment() = default;
    /// @brief 禁止拷贝：句柄独占一次挂载，拷贝会导致重复解绑。
    ProtocolAttachment(const ProtocolAttachment&) = delete;
    /// @brief 禁止赋值：同拷贝构造，避免重复解绑。
    ProtocolAttachment& operator=(const ProtocolAttachment&) = delete;
};

/// @brief 把 UDP 协议挂到一个已绑定的事件循环 socket 上；失败返回 nullptr。
///
/// @param loop [in,out] 已创建的事件循环；socket 尚未挂载时本函数自动挂载，
///        已 AttachDatagram 过的 socket 也可直接调用（新桥接器会收到 OnAttached）；
///        须比返回的 attachment 活得久。
/// @param socket [in,out] 已在 OS 层绑定、且未关闭的 UDP socket；须比 attachment 活得久。
/// @param handler [in,out] 协议实现；须比 attachment 活得久。桥接器接管事件循环层
///        回调并转发到 handler 的协议层回调。
///
/// @return
/// - 非空：挂载成功；**必须**在 loop 停止前析构（且先于 handler/socket 析构），
///   否则解绑回调会踩悬垂对象；
/// - nullptr：socket 未绑定到该 loop、重复挂载或内存不足——调用方**不要**当成
///   已挂载，关闭 socket 并释放接口。
std::unique_ptr<ProtocolAttachment> AttachProtocol(EventLoop& loop,
                                                  DatagramSocket& socket,
                                                  Protocol& handler);

/// @brief 把 TCP 流协议挂到一个已绑定的事件循环 socket 上；失败返回 nullptr。
///
/// @param loop [in,out] 已创建的事件循环；socket 尚未挂载时本函数自动挂载，
///        已 AttachStream 过的 socket 也可直接调用（新桥接器会收到 OnAttached）；
///        须比返回的 attachment 活得久。
/// @param socket [in,out] 已在 OS 层连接、且未关闭的 TCP socket；须比 attachment 活得久。
/// @param handler [in,out] 流协议实现；须比 attachment 活得久。桥接器接管事件循环
///        层回调并转发到 handler 的协议层回调。
///
/// @return
/// - 非空：挂载成功；**必须**在 loop 停止前析构（且先于 handler/socket 析构），
///   否则解绑回调会踩悬垂对象；
/// - nullptr：socket 未绑定到该 loop、重复挂载或内存不足——调用方**不要**当成
///   已挂载，关闭连接并释放接口。
std::unique_ptr<ProtocolAttachment> AttachProtocol(EventLoop& loop,
                                                  StreamSocket& socket,
                                                  StreamProtocol& handler);

}  // namespace rd::net
