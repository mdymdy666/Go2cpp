/**
 * @file connection.cpp
 * @brief 应用层连接实现：握手、帧分发、发送调度、资源/KV 业务组装。
 *
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "go2cpp/app/connection.hpp"

#include "go2cpp/logging/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <utility>

namespace go2cpp::app {
namespace {

constexpr std::uint8_t kPreface[8] = {'A', 'P', 'P', '2', '\r', '\n', '\r', '\n'};
constexpr std::size_t kPrefaceBytes = sizeof(kPreface);

std::uint64_t NowMs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void SetError(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

/// FC-1：成员初始化列表里 decoder 依赖 max_frame_payload，必须在构造 decoder
/// 之前把 0 归一化为默认值；否则 decoder 只接受 <=64B 帧，而配置却变成 256KiB。
ConnectionConfig NormalizeConnectionConfig(ConnectionConfig config) {
    if (config.max_frame_payload == 0) {
        config.max_frame_payload = 256u * 1024u;
    }
    if (config.read_chunk_bytes == 0) {
        config.read_chunk_bytes = 64u * 1024u;
    }
    return config;
}

/**
 * @brief 裸字节流的生产者：HEADERS（可选元数据）+ DATA 分片 + END_STREAM。
 * @details 首帧一定是 HEADERS（即使 meta 为空），这样流表可以在不占用
 *          DATA 窗口的情况下推进流状态。
 */
class BytesProducer final : public FrameProducer {
   public:
    BytesProducer(std::vector<std::uint8_t> data, KvTable meta)
        : m_data(std::move(data)), m_meta(std::move(meta)) {}

    bool Produce(std::uint32_t max_payload, Frame* out) override {
        if (m_done || out == nullptr) {
            return false;
        }
        if (!m_headers_sent) {
            KvTable headers = m_meta;
            headers.Set(kAppKindKey, StreamKindKey(StreamKind::kBytes));
            std::vector<std::uint8_t> payload = headers.ToBinary();
            if (payload.size() > max_payload || payload.size() > kMaxFramePayloadLimit) {
                m_done = true;
                return false;
            }
            out->type = FrameType::kHeaders;
            out->flags = kFlagEndHeaders;
            out->payload = std::move(payload);
            m_headers_sent = true;
            if (m_data.empty()) {
                out->SetFlag(kFlagEndStream);
                m_done = true;
            }
            return true;
        }
        if (m_offset >= m_data.size()) {
            m_done = true;
            return false;
        }
        const std::size_t take = std::min<std::size_t>(max_payload, m_data.size() - m_offset);
        out->type = FrameType::kData;
        out->flags = 0;
        out->payload.assign(m_data.begin() + static_cast<std::ptrdiff_t>(m_offset),
                            m_data.begin() + static_cast<std::ptrdiff_t>(m_offset + take));
        m_offset += take;
        if (m_offset >= m_data.size()) {
            out->SetFlag(kFlagEndStream);
            m_done = true;
        }
        return true;
    }

    bool done() const override { return m_done; }
    std::uint64_t produced_bytes() const override { return m_offset; }

   private:
    std::vector<std::uint8_t> m_data;  ///< 数据。
    KvTable m_meta;                    ///< 元数据。
    std::size_t m_offset = 0;          ///< 已发送偏移。
    bool m_headers_sent = false;       ///< 是否已发 HEADERS。
    bool m_done = false;               ///< 是否完成。
};

/**
 * @brief 作用域内把 bool 标志置 true，析构时复位（异常安全）。
 *
 * @details `Step` 以前是 `m_in_handle = true; HandleFrame(frame); m_in_handle = false;`，
 *          中间任何异常（handler/sink 工厂/producer）都会让标志永久为 true，
 *          后续 `Step` 恒返回 0，连接既不推进也不关闭。RAII 保证异常路径复位。
 */
class BoolScopeGuard {
   public:
    explicit BoolScopeGuard(bool& flag) noexcept : m_flag(flag) { m_flag = true; }
    ~BoolScopeGuard() { m_flag = false; }

    BoolScopeGuard(const BoolScopeGuard&) = delete;
    BoolScopeGuard& operator=(const BoolScopeGuard&) = delete;

   private:
    bool& m_flag;  ///< 被守护的标志。
};

}  // namespace

const char* RoleName(Role role) noexcept {
    return role == Role::kClient ? "client" : "server";
}

const char* EventTypeName(EventType type) noexcept {
    switch (type) {
        case EventType::kHeaders:
            return "HEADERS";
        case EventType::kData:
            return "DATA";
        case EventType::kEndStream:
            return "END_STREAM";
        case EventType::kReset:
            return "RESET";
        case EventType::kGoAway:
            return "GOAWAY";
        case EventType::kPing:
            return "PING";
        case EventType::kSettings:
            return "SETTINGS";
        case EventType::kKvComplete:
            return "KV_COMPLETE";
        case EventType::kResourceComplete:
            return "RESOURCE_COMPLETE";
        case EventType::kResourceIndex:
            return "RESOURCE_INDEX";
        case EventType::kClosed:
            return "CLOSED";
        case EventType::kError:
            return "ERROR";
        case EventType::kWindowUpdate:
            return "WINDOW_UPDATE";
    }
    return "UNKNOWN";
}

std::string Event::Describe() const {
    std::string out = EventTypeName(type);
    out += " stream=";
    out += std::to_string(stream_id);
    if (error_code != ErrorCode::kNoError) {
        out += " error=";
        out += ErrorCodeName(error_code);
    }
    if (!message.empty()) {
        out += " message=";
        out += message;
    }
    if (!headers.empty()) {
        out += " keys=";
        out += std::to_string(headers.size());
    }
    if (!data.empty()) {
        out += " bytes=";
        out += std::to_string(data.size());
    }
    return out;
}

Connection::Connection(TransportPtr transport, Role role, ConnectionConfig config)
    : m_transport(std::move(transport)),
      m_role(role),
      m_config(NormalizeConnectionConfig(std::move(config))),
      m_table([this] {
          StreamTableConfig table = m_config.table;
          table.client = (m_role == Role::kClient);
          return table;
      }()),
      m_decoder(m_config.max_frame_payload + 64) {
    if (m_transport == nullptr) {
        m_closed = true;
        m_close_error = ErrorCode::kInternalError;
        m_close_message = "null transport";
    }
    m_read_buffer.resize(std::max<std::size_t>(4096, m_config.read_chunk_bytes));
    m_write_buffer.reserve(static_cast<std::size_t>(m_config.max_frame_payload) +
                           kFrameHeaderBytes);
    m_last_ping_ms = NowMs();
}

Connection::~Connection() {
    if (m_transport != nullptr) {
        CloseInternal(ErrorCode::kNoError, "connection destroyed", false);
    }
}

ConnectionStats Connection::stats() const {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return m_stats;
}

const StreamTable& Connection::table() const { return m_table; }

bool Connection::closed() const {
    // 事件循环（ReadEvent/PumpUntil）每轮都会问一次 closed()：旧实现每次拿
    // recursive_mutex（实测 4.9ns），改成原子读后 ~0.2ns。
    return m_closed.load(std::memory_order_acquire);
}

bool Connection::ready() const {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return m_preface_received && m_settings_received && !m_closed;
}

bool Connection::goaway_received() const {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return m_goaway_received;
}

void Connection::SetResourceSinkFactory(
    std::function<std::unique_ptr<ResourceSink>(const ResourceMeta&)> factory) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    m_sink_factory = std::move(factory);
}

void Connection::SetEventHandler(std::function<void(const Event&)> handler) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    m_event_handler = std::move(handler);
}

/**
 * @brief 发布一条事件：先入事件队列，再在安全时机同步派发给回调。
 *
 * @param event [in] 待发布事件；所有权移交给本函数（内部复制一份入事件队列）。
 *
 * @return 无。
 *
 * ## 定位
 * 所有事件（数据/完成/错误/关闭）的唯一发布点。错了会丢事件、乱序，或在
 * 帧处理栈内执行用户回调，让 `ResetStream` 释放 `HandleFrame` 正在使用的
 * `Stream`（UAF）。
 *
 * ## 步骤
 * step1. 队列满时丢最旧事件，再追加新事件（关闭/错误事件也走同一队列）。
 * step2. 唤醒等待 `ReadEvent` 的线程。
 * step3. 没有回调、或回调已抛过异常：只入队，不再调用。
 * step4. 帧处理中（`m_in_handle=true`）：只入待派发队列，帧结束后统一派发。
 * step5. 其余场景立即同步派发（异常由 `InvokeHandler` 兜底）。
 *
 * ## 并发/失败语义
 * - 调用约束：内部路径在持 `m_io_mutex` 时调用；析构路径单线程、不派发。
 * - 原子性：`m_events` 由 `m_event_mutex` 保护，`m_pending_dispatch` 由 IO 锁串行化。
 * - 失败语义：回调异常不会穿透本函数（转 kError + 关闭连接）。
 * - 不变量：事件先入 `m_events`；已发布事件不会因回调异常而丢失。
 */
void Connection::Publish(Event event) {
    {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_event_mutex);
        if (m_events.size() >= m_event_limit) {
            m_events.pop_front();
        }
        m_events.push_back(event);
    }
    m_event_cv.notify_all();
    if (!m_event_handler || m_handler_failed) {
        return;
    }
    if (m_in_handle) {
        // 帧处理期间只入队：HandleFrame 栈内可能正持有 Stream*（map 迭代器），
        // 同步回调里的 ResetStream/Close 会释放它，返回后继续使用就是 UAF。
        // 等这一帧处理完、m_in_handle 复位后再由 DispatchPendingEvents 派发。
        m_pending_dispatch.push_back(std::move(event));
        return;
    }
    InvokeHandler(event);
}

/**
 * @brief 同步调用一次事件回调，并把回调异常转成 `kError` + 关闭连接。
 *
 * @param event [in] 事件；仅回调期间借用，所有权仍归调用方（通常在事件队列中）。
 *
 * @return 无。
 *
 * ## 定位
 * 用户回调与连接核心之间唯一的异常边界。漏掉 try/catch 会让异常穿透
 * `HandleFrame`/`Step`，并让 `m_in_handle` 永久为 true（连接假死）。
 *
 * ## 步骤
 * step1. 没有回调或回调已失败时直接返回。
 * step2. 调用回调。
 * step3. 捕获异常：先置 `m_handler_failed`（阻止 `FailConnection` 的 kError
 *        再次回调同一个坏回调），再 `FailConnection` 关闭连接。
 *
 * ## 并发/失败语义
 * - 调用约束：在 IO 线程/持 `m_io_mutex` 时调用；回调内可重入发送 API。
 * - 原子性：失败标志与关闭在同一 IO 锁临界区内完成。
 * - 失败语义：回调异常不向外传播；连接被关闭，事件队列保留 kError。
 * - 不变量：返回后 `m_handler_failed` 为 true 时不会再次调用该回调。
 */
void Connection::InvokeHandler(const Event& event) {
    if (!m_event_handler || m_handler_failed) {
        return;
    }
    try {
        m_event_handler(event);
    } catch (const std::exception& e) {
        // 回调异常不能穿透 HandleFrame/Step：转成 kError 并关闭连接。
        // 先置 m_handler_failed，FailConnection 内部 Publish(kError) 就不会
        // 再回调已经抛过异常的回调（避免无限递归）。
        m_handler_failed = true;
        FailConnection(ErrorCode::kInternalError,
                       std::string("event handler threw: ") + e.what());
    } catch (...) {
        m_handler_failed = true;
        FailConnection(ErrorCode::kInternalError,
                       "event handler threw unknown exception");
    }
}

/**
 * @brief 帧处理结束后派发本帧产生的事件（此时 `m_in_handle` 已复位）。
 *
 * @return 无。
 *
 * ## 定位
 * 把「帧处理」与「用户回调」解耦的唯一派发点。在 `HandleFrame` 栈内回调会让
 * 回调里的 `ResetStream` 释放帧处理正持有的 `Stream`/map 迭代器（UAF）。
 *
 * ## 步骤
 * step1. 交换出待派发队列（派发期间新产生的事件走 `Publish` 的常规路径）。
 * step2. 置 `m_dispatching`：回调内重入 `Step` 被拒绝，避免打乱帧/事件顺序。
 * step3. 逐条调用 `InvokeHandler`；回调失败后停止派发剩余事件。
 *
 * ## 并发/失败语义
 * - 调用约束：只在 IO 线程、帧处理完成且持 `m_io_mutex` 时调用。
 * - 原子性：待派发队列由 IO 锁串行化。
 * - 失败语义：回调异常已在 `InvokeHandler` 内转成关闭；剩余事件丢弃（仍可从
 *   `ReadEvent` 的队列读取）。
 * - 不变量：返回后 `m_in_handle`/`m_dispatching` 均为 false。
 */
void Connection::DispatchPendingEvents() {
    // 只在帧处理完成后调用（m_in_handle=false）：此时 HandleFrame 的栈帧
    // 已退出，回调里 ResetStream 释放 Stream 不会再被帧处理代码解引用。
    std::deque<Event> pending;
    pending.swap(m_pending_dispatch);
    if (pending.empty()) {
        return;
    }
    BoolScopeGuard guard(m_dispatching);
    for (const Event& event : pending) {
        if (m_handler_failed) {
            break;
        }
        InvokeHandler(event);
    }
    // 回调抛异常后剩余事件不再派发（连接已关闭），避免重复触发坏回调。
    m_pending_dispatch.clear();
}

void Connection::CloseInternal(ErrorCode code, std::string message, bool notify) {
    if (m_closed) {
        return;
    }
    m_closed = true;
    m_close_error = code;
    m_close_message = std::move(message);
    if (m_transport != nullptr) {
        m_transport->Close();
    }
    if (notify) {
        Event event;
        event.type = EventType::kClosed;
        event.error_code = code;
        event.message = m_close_message;
        Publish(std::move(event));
    }
    m_event_cv.notify_all();
}

void Connection::FailConnection(ErrorCode code, std::string message) {
    if (m_closed) {
        return;
    }
    Event event;
    event.type = EventType::kError;
    event.error_code = code;
    event.message = message;
    Publish(std::move(event));
    CloseInternal(code, std::move(message), false);
}

/**
 * @brief 锁内把一帧追加到发送队列（**不碰 transport**）。
 *
 * @param frame [in] 待发送帧；按值接收，局部帧可直接 move 入队。
 *
 * @return 入队成功返回 true；连接已关闭/transport 为空返回 false。
 *
 * ## 定位
 * 所有发送路径（发送 API / 帧处理响应 / Flush / PING）的唯一入队点。
 * 真正的 `WriteAll` 只发生在 `DrainTxQueue()`，且只由 IO owner 在锁外调用。
 *
 * ## 并发/失败语义
 * - 调用约束：必须持有 `m_io_mutex`。
 * - 原子性：队列由 `m_io_mutex` 串行化；写出顺序等于入队顺序（全局 FIFO）。
 * - 失败语义：本函数不做 IO，不会 park；写失败推迟到 `DrainTxQueue()` 关连接。
 * - 不变量：入队帧的载荷必须「拥有」；借用视图在这里复制成拥有，避免
 *   解码器缓冲复用后队列里的字节悬空。
 */
bool Connection::QueueFrame(Frame frame) {
    if (m_closed || m_transport == nullptr) {
        return false;
    }
    if (frame.is_view()) {
        frame.payload.assign(frame.view, frame.view + frame.view_bytes);
        frame.view = nullptr;
        frame.view_bytes = 0;
    }
    m_control_queue.push_back(std::move(frame));
    return true;
}

/**
 * @brief IO owner 在**锁外**把发送队列按 FIFO 写入 transport。
 *
 * @return 无。
 *
 * ## 定位
 * 唯一的 transport 写出点。发送 API / 帧处理只入队，因此任意线程都不会
 * 持 `m_io_mutex` 做可能 park 的 socket 写；写失败时再短暂拿锁关连接。
 *
 * ## 步骤
 * step1. 锁内：已关闭则返回；取出 preface 待写标志并 swap 出队列快照。
 * step2. 锁外：先写 preface（若有），再逐帧编码 + `WriteAll`。
 * step3. 锁内：累计发送统计；任一步失败则 `FailConnection`。
 *
 * ## 并发/失败语义
 * - 调用约束：只允许 IO owner（`Step`/`ReadEvent` 的调用线程/Fiber）调用。
 * - 原子性：只 swap 一次快照；写期间新入队的帧留到下一次 Step，保证帧序
 *   仍是全局 FIFO（不会插队到快照之前）。
 * - 失败语义：`WriteAll` 失败不重试，关连接并丢弃剩余帧。
 * - 不变量：preface 永远先于任何帧写出。
 */
void Connection::DrainTxQueue() {
    if (m_transport == nullptr) {
        return;
    }
    std::deque<Frame> batch;
    bool write_preface = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
        if (m_closed) {
            return;
        }
        write_preface = m_preface_pending;
        m_preface_pending = false;
        batch.swap(m_control_queue);
    }
    if (write_preface) {
        if (!m_transport->WriteAll(kPreface, kPrefaceBytes)) {
            std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
            FailConnection(ErrorCode::kInternalError, "failed to write preface");
            return;
        }
    }
    if (batch.empty()) {
        return;
    }
    std::size_t frames_sent = 0;
    std::size_t bytes_sent = 0;
    bool failed = false;
    for (const Frame& frame : batch) {
        // 编码缓冲只在 IO owner 使用：旧实现由 m_io_mutex 保护（任意线程都可
        // 能写 socket），现在写只发生在锁外，可以无锁复用这块缓冲。
        m_write_buffer.clear();
        if (!AppendEncodedFrame(frame, &m_write_buffer) ||
            !m_transport->WriteAll(m_write_buffer.data(), m_write_buffer.size())) {
            failed = true;
            break;
        }
        ++frames_sent;
        bytes_sent += frame.Size();
    }
    {
        std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
        m_stats.frames_sent += frames_sent;
        m_stats.bytes_sent += bytes_sent;
        if (failed) {
            FailConnection(ErrorCode::kInternalError, "transport write failed");
        }
    }
}

/**
 * @brief 锁内把解码器里已就绪的帧处理掉（最多 `max_frames_per_step`）。
 *
 * @param processed [in,out] 本 Step 已处理帧数；达到上限即停止。
 * @return true 继续；false 表示解码/帧处理失败，连接已关闭。
 *
 * ## 并发/失败语义
 * - 调用约束：持 `m_io_mutex`，只在 IO owner 的 Step 内调用。
 * - 失败语义：解码错误 → `kProtocolError`；handler 抛异常 → `kInternalError`；
 *   半帧状态不派发事件，直接关闭。
 */
bool Connection::DrainFramesLocked(int* processed) {
    const int max_frames = static_cast<int>(m_config.max_frames_per_step);
    while (*processed < max_frames) {
        Frame frame;
        const FrameStatus status = m_decoder.NextView(&frame);
        if (status == FrameStatus::kNeedMoreData) {
            break;
        }
        if (status != FrameStatus::kOk) {
            FailConnection(ErrorCode::kProtocolError,
                           std::string("frame decode failed: ") +
                               FrameStatusName(status));
            return false;
        }
        ++m_stats.frames_received;
        bool frame_ok = true;
        std::string failure;
        {
            // RAII：HandleFrame（含 Publish 之外可能抛出的 sink 工厂/
            // producer）异常时也保证 m_in_handle 复位，否则后续 Step
            // 会永久返回 0（连接假死）。
            BoolScopeGuard guard(m_in_handle);
            try {
                HandleFrame(frame);
            } catch (const std::exception& e) {
                frame_ok = false;
                failure = std::string("frame handler threw: ") + e.what();
            } catch (...) {
                frame_ok = false;
                failure = "frame handler threw unknown exception";
            }
        }
        if (!frame_ok) {
            // 半帧状态（流表/聚合器可能只推进了一部分）不再派发事件，
            // 直接失败关闭，避免把不一致状态暴露给业务回调。
            m_pending_dispatch.clear();
            FailConnection(ErrorCode::kInternalError, std::move(failure));
            return false;
        }
        DispatchPendingEvents();
        ++(*processed);
        if (m_closed) {
            return false;
        }
    }
    return true;
}

void Connection::ApplyLocalSettings() {
    m_control_queue.clear();
    std::vector<SettingsEntry> entries;
    entries.push_back({SettingId::kMaxConcurrentStreams,
                       m_config.table.max_concurrent_streams});
    entries.push_back({SettingId::kInitialWindowSize,
                       static_cast<std::uint32_t>(m_config.table.initial_stream_window)});
    entries.push_back({SettingId::kMaxFrameSize, m_config.max_frame_payload});
    entries.push_back({SettingId::kMaxHeaderListSize, m_config.max_frame_payload});
    entries.push_back({SettingId::kSmallKvThreshold, m_config.small_kv_threshold});
    entries.push_back({SettingId::kResourceChunkSize, m_config.resource_chunk_size});
    Frame frame;
    frame.type = FrameType::kSettings;
    frame.payload = EncodeSettings(entries);
    m_control_queue.push_back(std::move(frame));
}

/**
 * @brief 启动连接：把 preface 与本地 SETTINGS 放入发送队列（不做 socket 写）。
 *
 * @param error [out] 失败原因（仅在状态非法时填写）。
 * @return 启动成功（已入队）返回 true。
 *
 * ## 定位
 * 握手的第一步。旧实现在锁内直接 `WriteAll(preface)` + 写 SETTINGS，
 * 任意线程懒启动发送 API 时会持 IO 锁做可能 park 的 socket 写；现在只入队，
 * 由 IO owner 在 `Step()` 锁外 `DrainTxQueue()` 按「preface → SETTINGS」
 * 顺序写出（preface 顺序由 `m_preface_pending` 保证）。
 *
 * ## 并发/失败语义
 * - 调用约束：持 `m_io_mutex`；可由任意线程懒启动。
 * - 失败语义：写失败无法在本函数同步暴露，由 `DrainTxQueue()` 关连接；
 *   错误码集合不变（kInternalError）。
 * - 不变量：`m_started` 为 true 后 preface 已登记且只登记一次。
 */
bool Connection::Start(std::string* error) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_started) {
        return !m_closed;
    }
    if (m_closed || m_transport == nullptr) {
        SetError(error, m_close_message.empty() ? "connection is closed" : m_close_message);
        return false;
    }
    m_preface_pending = true;
    m_started = true;
    ApplyLocalSettings();
    return true;
}

/**
 * @brief 推进一次 IO：处理帧 → 锁外写出 → 锁外读 → 处理 → 锁外写出。
 *
 * @param timeout_ms [in] 读超时（0 = 非阻塞）。
 * @return 本 Step 处理的帧数；-1 表示连接已关闭/失败。
 *
 * ## 定位
 * 单 IO owner 的唯一驱动入口。旧实现整段持 `m_io_mutex`，锁内 `Read` 与
 * `WriteAll` 都可能 park（socket hook），导致其它线程（含托管 G）等锁时
 * 钉死 M。现在锁只包纯内存状态：状态机/帧处理 → 锁外写 → 锁外读 →
 * 锁内处理/Flush → 锁外写。
 *
 * ## 步骤
 * step1. 抢 `m_stepping`：并发 Step 直接返回 0（不阻塞、不死锁）。
 * step2. 锁内：状态检查、懒启动、处理解码器残留帧。
 * step3. 锁外：`DrainTxQueue()` 先写（握手 preface/SETTINGS 必须在阻塞
 *        Read 之前发出，否则双方互等）。
 * step4. 锁外：`transport->Read()`；负值关连接。
 * step5. 锁内：preface/解码/帧处理、`FlushLocked()`（只入队）、PING、清理。
 * step6. 锁外：再次 `DrainTxQueue()` 写出本轮响应。
 *
 * ## 并发/失败语义
 * - 调用约束：仅 IO owner；并发调用被拒绝（返回 0），与文档契约一致。
 * - 原子性：`m_stepping` 保证同一时刻只有一个 Step 在读写 transport。
 * - 失败语义：`Read < 0` → `kClosed` 事件；写失败 → `DrainTxQueue` 关连接。
 * - 不变量：返回时本轮入队的帧已写出（除非写失败/连接已关闭）。
 */
int Connection::Step(std::uint32_t timeout_ms) {
    // 单 IO owner：旧实现靠 m_io_mutex 把并发 Step 串行化，第二个调用者会
    // 阻塞在可能 park 的 IO 上；契约本来就禁止并发 Step，这里直接拒绝。
    if (m_stepping.exchange(true, std::memory_order_acq_rel)) {
        return 0;
    }
    struct SteppingGuard {
        std::atomic<bool>& flag;
        ~SteppingGuard() { flag.store(false, std::memory_order_release); }
    } stepping_guard{m_stepping};

    int processed = 0;
    bool need_read = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
        if (m_in_handle || m_dispatching) {
            // 事件回调里重入 Step：帧处理中当前帧载荷是解码缓冲的借用视图，
            // 追加数据会让它失效；派发回调中重入也会打乱事件顺序，直接拒绝
            // （回调返回后下一轮 Step 照常推进）。
            return 0;
        }
        if (m_closed) {
            return -1;
        }
        if (!m_started) {
            std::string error;
            if (!Start(&error)) {
                return -1;
            }
        }
        // 处理上一次 Step 留在解码器里的帧。
        if (!DrainFramesLocked(&processed)) {
            return -1;
        }
        need_read = (processed < static_cast<int>(m_config.max_frames_per_step) &&
                     !m_closed);
    }
    // 锁外先写：Start 入队的 preface/SETTINGS 必须在阻塞 Read 前发出。
    DrainTxQueue();
    if (closed()) {
        return -1;
    }
    int n = 0;
    if (need_read) {
        n = m_transport->Read(m_read_buffer.data(), m_read_buffer.size(), timeout_ms);
    }
    {
        std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
        if (m_closed) {
            return -1;
        }
        if (n < 0) {
            CloseInternal(ErrorCode::kNoError, "peer closed", true);
            return -1;
        }
        if (n > 0) {
            if (!m_preface_received) {
                m_rx_pending.insert(m_rx_pending.end(), m_read_buffer.begin(),
                                    m_read_buffer.begin() + n);
                if (m_rx_pending.size() < kPrefaceBytes) {
                    return processed;
                }
                if (std::memcmp(m_rx_pending.data(), kPreface, kPrefaceBytes) != 0) {
                    FailConnection(ErrorCode::kProtocolError, "invalid app preface");
                    return -1;
                }
                m_rx_pending.erase(m_rx_pending.begin(),
                                   m_rx_pending.begin() +
                                       static_cast<std::ptrdiff_t>(kPrefaceBytes));
                m_preface_received = true;
                if (!m_rx_pending.empty()) {
                    m_decoder.Append(m_rx_pending.data(), m_rx_pending.size());
                    m_rx_pending.clear();
                }
            } else {
                m_decoder.Append(m_read_buffer.data(), static_cast<std::size_t>(n));
            }
            if (!DrainFramesLocked(&processed)) {
                return -1;
            }
        }
        if (m_closed) {
            return -1;
        }
        FlushLocked();
        SendPendingPingLocked(NowMs());
        m_table.PruneClosedStreams();
        if (m_closed) {
            return -1;
        }
    }
    DrainTxQueue();
    return processed;
}

bool Connection::ReadEvent(Event* out, std::uint32_t timeout_ms) {
    if (out == nullptr) {
        return false;
    }
    const std::uint64_t start = NowMs();
    while (true) {
        {
            std::lock_guard<go2cpp::sync::Mutex> lock(m_event_mutex);
            if (!m_events.empty()) {
                *out = std::move(m_events.front());
                m_events.pop_front();
                return true;
            }
        }
        if (closed()) {
            std::lock_guard<go2cpp::sync::Mutex> lock(m_event_mutex);
            if (!m_events.empty()) {
                *out = std::move(m_events.front());
                m_events.pop_front();
                return true;
            }
            return false;
        }
        const std::uint64_t elapsed = NowMs() - start;
        if (elapsed >= timeout_ms) {
            // 最后做一次非阻塞推进，避免刚到达的数据被漏掉。
            if (timeout_ms == 0) {
                Step(0);
                std::lock_guard<go2cpp::sync::Mutex> lock(m_event_mutex);
                if (!m_events.empty()) {
                    *out = std::move(m_events.front());
                    m_events.pop_front();
                    return true;
                }
            }
            return false;
        }
        const std::uint32_t remaining =
            static_cast<std::uint32_t>(timeout_ms - elapsed);
        const std::uint32_t wait = std::min<std::uint32_t>(remaining, 20);
        Step(wait);
        if (closed()) {
            std::lock_guard<go2cpp::sync::Mutex> lock(m_event_mutex);
            if (!m_events.empty()) {
                *out = std::move(m_events.front());
                m_events.pop_front();
                return true;
            }
            return false;
        }
    }
}

void Connection::Close(ErrorCode code, std::string message) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    CloseInternal(code, std::move(message), true);
}

// ---------------------------------------------------------------------------
// 发送调度
// ---------------------------------------------------------------------------

void Connection::EmitWindowUpdates() {
    for (auto& item : m_pending_window_updates) {
        if (item.second == 0) {
            continue;
        }
        Frame frame;
        frame.type = FrameType::kWindowUpdate;
        frame.stream_id = item.first;
        frame.payload = EncodeWindowUpdate(item.second);
        if (!QueueFrame(std::move(frame))) {
            return;
        }
        ++m_stats.window_updates_sent;
    }
    m_pending_window_updates.clear();
    if (m_pending_conn_window_update != 0) {
        Frame frame;
        frame.type = FrameType::kWindowUpdate;
        frame.stream_id = 0;
        frame.payload = EncodeWindowUpdate(m_pending_conn_window_update);
        if (!QueueFrame(std::move(frame))) {
            return;
        }
        ++m_stats.window_updates_sent;
        m_pending_conn_window_update = 0;
    }
}

void Connection::FlushLocked() {
    if (m_closed) {
        return;
    }
    EmitWindowUpdates();
    if (m_closed) {
        return;
    }
    std::size_t budget = m_config.max_bytes_per_flush;
    std::size_t rounds = 0;
    while (budget > 0 && !m_closed) {
        Stream* stream = m_table.PickNext(m_config.max_frame_payload);
        if (stream == nullptr) {
            break;
        }
        // 零拷贝：直接用流上的 pending 缓冲（不再 move 出来再 reset）。
        Frame& frame = stream->pending;
        const std::size_t bytes = frame.Size();
        const FrameType frame_type = frame.type;
        const bool end_stream = frame.EndStream();
        if (frame_type == FrameType::kData && bytes > 0 &&
            !m_table.ConsumeSend(*stream, bytes)) {
            // 理论上 PickNext 已保证窗口足够；并发更新导致回退时重排。
            m_table.Requeue(*stream);
            ++m_stats.flow_control_blocks;
            break;
        }
        // 这里必须拷贝（不能 move）：stream->pending 的 payload 容量要留给
        // 下一帧生产，保持稳态零分配。
        if (!QueueFrame(frame)) {
            break;
        }
        // 帧已写出：清空 pending 但保留 payload 容量，下一帧生产零分配。
        m_table.ConsumePending(*stream);
        bool ok = true;
        if (frame_type == FrameType::kData) {
            ok = m_table.SendData(*stream, bytes, end_stream);
        } else if (frame_type == FrameType::kHeaders) {
            ok = m_table.SendHeaders(*stream, end_stream);
        } else {
            m_table.ChargeFinish(*stream, bytes);
        }
        if (frame_type == FrameType::kData) {
            m_table.ChargeFinish(*stream, bytes);
        }
        ++m_stats.flush_rounds;
        if (!ok) {
            // 状态推进失败说明对端/本端状态不一致，重置这条流。
            const std::uint32_t id = stream->id;
            Frame rst;
            rst.type = FrameType::kRstStream;
            rst.stream_id = id;
            rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
            QueueFrame(std::move(rst));
            m_table.Reset(*stream, ErrorCode::kProtocolError);
            ++m_stats.resets;
            CleanupStream(id);
            budget = 0;
            break;
        }
        if (bytes >= budget) {
            budget = 0;
        } else {
            budget -= bytes;
        }
        if (end_stream && stream->closed()) {
            const std::uint32_t id = stream->id;
            CleanupStream(id);
        }
        if (++rounds > 200000) {
            break;
        }
    }
}

void Connection::SendPendingPingLocked(std::uint64_t now_ms) {
    if (m_config.ping_interval_ms == 0 || m_closed) {
        return;
    }
    if (now_ms - m_last_ping_ms < m_config.ping_interval_ms) {
        return;
    }
    m_last_ping_ms = now_ms;
    Frame frame;
    frame.type = FrameType::kPing;
    frame.payload = EncodePing({});
    if (QueueFrame(std::move(frame))) {
        ++m_stats.ping_sent;
    }
}

// ---------------------------------------------------------------------------
// 接收分发
// ---------------------------------------------------------------------------

void Connection::HandleFrame(const Frame& frame) {
    m_stats.bytes_received += frame.Size();
    switch (frame.type) {
        case FrameType::kHeaders:
            HandleHeaders(frame);
            break;
        case FrameType::kData:
            HandleData(frame);
            break;
        case FrameType::kRstStream:
            HandleRstStream(frame);
            break;
        case FrameType::kSettings:
            HandleSettings(frame);
            break;
        case FrameType::kPing:
            HandlePing(frame);
            break;
        case FrameType::kGoAway:
            HandleGoAway(frame);
            break;
        case FrameType::kWindowUpdate:
            HandleWindowUpdate(frame);
            break;
        case FrameType::kPriority:
            HandlePriority(frame);
            break;
        case FrameType::kResourceIndex:
            HandleResourceIndex(frame);
            break;
    }
}

void Connection::HandleHeaders(const Frame& frame) {
    if (frame.stream_id == 0) {
        FailConnection(ErrorCode::kProtocolError, "HEADERS on stream 0");
        return;
    }
    KvTable table;
    std::string error;
    if (!KvTable::ParseBinary(frame.Bytes(), frame.Size(), &table,
                              &error)) {
        Frame rst;
        rst.type = FrameType::kRstStream;
        rst.stream_id = frame.stream_id;
        rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
        QueueFrame(std::move(rst));
        return;
    }
    Stream* stream = m_table.Find(frame.stream_id);
    if (stream == nullptr) {
        const bool odd = (frame.stream_id & 1u) != 0;
        const bool local_odd = (m_role == Role::kClient);
        if (odd == local_odd) {
            FailConnection(ErrorCode::kProtocolError,
                           "peer opened a stream with local parity");
            return;
        }
        StreamKind kind = StreamKind::kBytes;
        ParseStreamKind(table.Get(kAppKindKey), &kind);
        stream = m_table.CreateRemote(frame.stream_id, kind, &error);
        if (stream == nullptr) {
            Frame rst;
            rst.type = FrameType::kRstStream;
            rst.stream_id = frame.stream_id;
            rst.payload = EncodeRstStream(ErrorCode::kRefusedStream);
            QueueFrame(std::move(rst));
            return;
        }
        m_last_remote_stream_id = std::max(m_last_remote_stream_id, frame.stream_id);
    }
    if (!m_table.ReceiveHeaders(*stream, frame.EndStream())) {
        Frame rst;
        rst.type = FrameType::kRstStream;
        rst.stream_id = frame.stream_id;
        rst.payload = EncodeRstStream(ErrorCode::kStreamClosed);
        QueueFrame(std::move(rst));
        return;
    }
    const std::uint32_t id = stream->id;
    switch (stream->kind) {
        case StreamKind::kKv: {
            auto assembler = std::make_unique<KvAssembler>();
            if (!assembler->OnHeaders(table, &error)) {
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kProtocolError);
                CleanupStream(id);
                return;
            }
            if (frame.EndStream()) {
                KvTable out;
                const bool ok = assembler->Finish(&out, &error);
                Event event;
                event.type = EventType::kKvComplete;
                event.stream_id = id;
                event.headers = std::move(out);
                event.ok = ok;
                event.message = error;
                Publish(std::move(event));
                ++m_stats.streams_completed;
                CompleteReceive(id);
                return;
            }
            m_kv_assemblers[id] = std::move(assembler);
            return;
        }
        case StreamKind::kResource: {
            ResourceMeta meta;
            if (!ResourceMeta::FromKv(table, &meta, &error)) {
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kProtocolError);
                CleanupStream(id);
                return;
            }
            std::unique_ptr<ResourceSink> sink;
            if (m_sink_factory) {
                sink = m_sink_factory(meta);
            }
            const std::uint32_t resume_chunk = meta.resume_chunk;
            auto receiver = std::make_unique<ResourceReceiver>(std::move(meta),
                                                              std::move(sink),
                                                              resume_chunk);
            if (!receiver->error().empty()) {
                Event event;
                event.type = EventType::kResourceComplete;
                event.stream_id = id;
                event.resource_meta = receiver->meta();
                event.resource_stats = receiver->stats();
                event.ok = false;
                event.message = receiver->error();
                Publish(std::move(event));
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kInternalError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kInternalError);
                CleanupStream(id);
                return;
            }
            m_receivers[id] = std::move(receiver);
            if (frame.EndStream()) {
                // 空资源：直接完成。
                auto it = m_receivers.find(id);
                ResourceReceiver& rx = *it->second;
                const bool ok = rx.Finish(&error);
                Event event;
                event.type = EventType::kResourceComplete;
                event.stream_id = id;
                event.resource_meta = rx.meta();
                event.resource_stats = rx.stats();
                event.ok = ok;
                event.message = error;
                Publish(std::move(event));
                if (ok) {
                    ++m_stats.streams_completed;
                    CompleteReceive(id);
                } else {
                    m_table.Reset(*stream, ErrorCode::kChecksumError);
                    CleanupStream(id);
                }
            }
            return;
        }
        case StreamKind::kControl:
        case StreamKind::kBytes: {
            Event event;
            event.type = EventType::kHeaders;
            event.stream_id = id;
            event.headers = table;
            event.bytes = 0;
            Publish(std::move(event));
            if (frame.EndStream()) {
                Event end;
                end.type = EventType::kEndStream;
                end.stream_id = id;
                Publish(std::move(end));
                ++m_stats.streams_completed;
                CompleteReceive(id);
            }
            return;
        }
    }
}

void Connection::HandleData(const Frame& frame) {
    if (frame.stream_id == 0) {
        FailConnection(ErrorCode::kProtocolError, "DATA on stream 0");
        return;
    }
    Stream* stream = m_table.Find(frame.stream_id);
    if (stream == nullptr) {
        // 迟到帧（流已清理）：按关闭流忽略，避免误杀连接。
        return;
    }
    const std::uint32_t id = stream->id;
    const std::size_t bytes = frame.Size();
    if (!m_table.ReceiveData(*stream, bytes, frame.EndStream())) {
        FailConnection(ErrorCode::kFlowControlError,
                       "flow control violation on stream " + std::to_string(id));
        return;
    }
    if (stream->local && bytes == 0 && frame.EndStream()) {
        // 对端对单向流（KV/资源/bytes）回的关闭确认：只推进状态并清理，
        // 不把它当成普通数据交给业务，也绝不能因「没有 assembler」而 RST。
        if (stream->closed()) {
            CleanupStream(id);
        }
        return;
    }
    switch (stream->kind) {
        case StreamKind::kKv: {
            auto it = m_kv_assemblers.find(id);
            if (it == m_kv_assemblers.end()) {
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kProtocolError);
                CleanupStream(id);
                return;
            }
            std::string error;
            if (!it->second->OnData(frame.Bytes(), bytes, &error)) {
                Event event;
                event.type = EventType::kError;
                event.stream_id = id;
                event.error_code = ErrorCode::kProtocolError;
                event.message = error;
                Publish(std::move(event));
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kProtocolError);
                ++m_stats.resets;
                CleanupStream(id);
                return;
            }
            // 框架已消费，立即归还接收窗口。
            if (m_config.auto_window_update) {
                const std::uint32_t delta = m_table.AcknowledgeReceived(*stream, bytes);
                if (delta != 0) {
                    m_pending_window_updates[id] += delta;
                }
                const std::uint32_t conn_delta = m_table.AcknowledgeConnection(bytes);
                if (conn_delta != 0) {
                    m_pending_conn_window_update += conn_delta;
                }
            }
            if (frame.EndStream()) {
                KvTable out;
                const bool ok = it->second->Finish(&out, &error);
                Event event;
                event.type = EventType::kKvComplete;
                event.stream_id = id;
                event.headers = std::move(out);
                event.ok = ok;
                event.message = error;
                Publish(std::move(event));
                m_kv_assemblers.erase(it);
                if (ok) {
                    ++m_stats.streams_completed;
                    CompleteReceive(id);
                } else {
                    m_table.Reset(*stream, ErrorCode::kProtocolError);
                    CleanupStream(id);
                }
            }
            return;
        }
        case StreamKind::kResource: {
            auto it = m_receivers.find(id);
            if (it == m_receivers.end()) {
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kProtocolError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kProtocolError);
                CleanupStream(id);
                return;
            }
            std::string error;
            if (!it->second->OnData(frame.Bytes(), bytes, &error)) {
                Event event;
                event.type = EventType::kResourceComplete;
                event.stream_id = id;
                event.resource_meta = it->second->meta();
                event.resource_stats = it->second->stats();
                event.ok = false;
                event.message = error;
                Publish(std::move(event));
                Frame rst;
                rst.type = FrameType::kRstStream;
                rst.stream_id = id;
                rst.payload = EncodeRstStream(ErrorCode::kChecksumError);
                QueueFrame(std::move(rst));
                m_table.Reset(*stream, ErrorCode::kChecksumError);
                ++m_stats.resets;
                CleanupStream(id);
                return;
            }
            if (m_config.auto_window_update) {
                const std::uint32_t delta = m_table.AcknowledgeReceived(*stream, bytes);
                if (delta != 0) {
                    m_pending_window_updates[id] += delta;
                }
                const std::uint32_t conn_delta = m_table.AcknowledgeConnection(bytes);
                if (conn_delta != 0) {
                    m_pending_conn_window_update += conn_delta;
                }
            }
            if (frame.EndStream()) {
                ResourceReceiver& rx = *it->second;
                const bool ok = rx.Finish(&error);
                Event event;
                event.type = EventType::kResourceComplete;
                event.stream_id = id;
                event.resource_meta = rx.meta();
                event.resource_stats = rx.stats();
                event.ok = ok;
                event.message = error;
                Publish(std::move(event));
                m_receivers.erase(it);
                if (ok) {
                    ++m_stats.streams_completed;
                    CompleteReceive(id);
                } else {
                    m_table.Reset(*stream, ErrorCode::kChecksumError);
                    CleanupStream(id);
                }
            }
            return;
        }
        case StreamKind::kControl:
        case StreamKind::kBytes: {
            Event event;
            event.type = EventType::kData;
            event.stream_id = id;
            event.data.assign(frame.Bytes(), frame.Bytes() + bytes);
            event.bytes = bytes;
            Publish(std::move(event));
            if (m_config.auto_window_update) {
                const std::uint32_t delta = m_table.AcknowledgeReceived(*stream, bytes);
                if (delta != 0) {
                    m_pending_window_updates[id] += delta;
                }
                const std::uint32_t conn_delta = m_table.AcknowledgeConnection(bytes);
                if (conn_delta != 0) {
                    m_pending_conn_window_update += conn_delta;
                }
            }
            if (frame.EndStream()) {
                Event end;
                end.type = EventType::kEndStream;
                end.stream_id = id;
                end.bytes = bytes;
                Publish(std::move(end));
                ++m_stats.streams_completed;
                CompleteReceive(id);
            }
            return;
        }
    }
}

void Connection::HandleRstStream(const Frame& frame) {
    if (frame.stream_id == 0) {
        FailConnection(ErrorCode::kProtocolError, "RST_STREAM on stream 0");
        return;
    }
    ErrorCode code = ErrorCode::kNoError;
    if (!DecodeRstStream(frame.Bytes(), frame.Size(), &code)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid RST_STREAM payload");
        return;
    }
    Stream* stream = m_table.Find(frame.stream_id);
    if (stream != nullptr) {
        m_table.Reset(*stream, code);
    }
    Event event;
    event.type = EventType::kReset;
    event.stream_id = frame.stream_id;
    event.error_code = code;
    Publish(std::move(event));
    ++m_stats.resets;
    CleanupStream(frame.stream_id);
}

void Connection::HandleSettings(const Frame& frame) {
    if (frame.stream_id != 0) {
        FailConnection(ErrorCode::kProtocolError, "SETTINGS on non-zero stream");
        return;
    }
    if (frame.HasFlag(kFlagAck)) {
        if (!frame.Empty()) {
            FailConnection(ErrorCode::kFrameSizeError, "SETTINGS ACK with payload");
            return;
        }
        Event event;
        event.type = EventType::kSettings;
        event.stream_id = 0;
        event.ok = true;
        Publish(std::move(event));
        return;
    }
    std::vector<SettingsEntry> entries;
    if (!DecodeSettings(frame.Bytes(), frame.Size(), &entries)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid SETTINGS payload");
        return;
    }
    std::string error;
    KvTable view;
    for (const SettingsEntry& entry : entries) {
        switch (entry.id) {
            case SettingId::kInitialWindowSize:
                if (!m_table.SetInitialWindowSize(entry.value, &error)) {
                    FailConnection(ErrorCode::kFlowControlError, error);
                    return;
                }
                break;
            case SettingId::kMaxConcurrentStreams:
                m_peer_max_concurrent_streams = entry.value;
                break;
            case SettingId::kMaxFrameSize:
                if (entry.value >= 16384) {
                    m_peer_max_frame_payload =
                        std::min<std::uint32_t>(entry.value, m_config.max_frame_payload);
                }
                break;
            case SettingId::kSmallKvThreshold:
                if (entry.value > 0) {
                    m_peer_small_kv_threshold = entry.value;
                }
                break;
            case SettingId::kResourceChunkSize:
                if (entry.value >= kMinResourceChunkSize &&
                    entry.value <= kMaxResourceChunkSize) {
                    m_peer_resource_chunk_size = entry.value;
                }
                break;
            case SettingId::kMaxHeaderListSize:
                break;
        }
        view.Set(std::to_string(static_cast<std::uint16_t>(entry.id)),
                 std::to_string(entry.value));
    }
    m_settings_received = true;
    Event event;
    event.type = EventType::kSettings;
    event.stream_id = 0;
    event.headers = std::move(view);
    event.ok = true;
    Publish(std::move(event));
    if (m_config.auto_settings_ack) {
        Frame ack;
        ack.type = FrameType::kSettings;
        ack.flags = kFlagAck;
        ack.stream_id = 0;
        QueueFrame(std::move(ack));
    }
}

void Connection::HandlePing(const Frame& frame) {
    if (frame.stream_id != 0) {
        FailConnection(ErrorCode::kProtocolError, "PING on non-zero stream");
        return;
    }
    std::array<std::uint8_t, 8> opaque{};
    if (!DecodePing(frame.Bytes(), frame.Size(), &opaque)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid PING payload");
        return;
    }
    ++m_stats.ping_received;
    Event event;
    event.type = EventType::kPing;
    event.ping = opaque;
    event.ok = frame.HasFlag(kFlagAck);
    Publish(std::move(event));
    if (!frame.HasFlag(kFlagAck)) {
        Frame ack;
        ack.type = FrameType::kPing;
        ack.flags = kFlagAck;
        ack.payload = EncodePing(opaque);
        QueueFrame(std::move(ack));
    }
}

void Connection::HandleGoAway(const Frame& frame) {
    if (frame.stream_id != 0) {
        FailConnection(ErrorCode::kProtocolError, "GOAWAY on non-zero stream");
        return;
    }
    std::uint32_t last_stream_id = 0;
    ErrorCode code = ErrorCode::kNoError;
    std::string debug;
    if (!DecodeGoAway(frame.Bytes(), frame.Size(), &last_stream_id, &code,
                      &debug)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid GOAWAY payload");
        return;
    }
    m_goaway_received = true;
    Event event;
    event.type = EventType::kGoAway;
    event.error_code = code;
    event.message = std::move(debug);
    event.bytes = last_stream_id;
    Publish(std::move(event));
}

void Connection::HandleWindowUpdate(const Frame& frame) {
    std::uint32_t increment = 0;
    if (!DecodeWindowUpdate(frame.Bytes(), frame.Size(), &increment)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid WINDOW_UPDATE payload");
        return;
    }
    std::string error;
    if (!m_table.OnWindowUpdate(frame.stream_id, increment, &error)) {
        FailConnection(ErrorCode::kFlowControlError, error);
        return;
    }
    Event event;
    event.type = EventType::kWindowUpdate;
    event.stream_id = frame.stream_id;
    event.bytes = increment;
    Publish(std::move(event));
}

void Connection::HandlePriority(const Frame& frame) {
    if (frame.stream_id == 0) {
        FailConnection(ErrorCode::kProtocolError, "PRIORITY on stream 0");
        return;
    }
    std::uint32_t parent = 0;
    std::uint16_t weight = 16;
    if (!DecodePriority(frame.Bytes(), frame.Size(), &parent, &weight)) {
        FailConnection(ErrorCode::kFrameSizeError, "invalid PRIORITY payload");
        return;
    }
    std::string error;
    if (!m_table.SetPriority(frame.stream_id, parent, weight, &error)) {
        // FC-5：自依赖/环是明确的协议错误，不能静默吞掉（对端会以为已生效）。
        // 未知流/未知父流按 HTTP/2 允许依赖 idle stream，保持忽略。
        if (error.find("cycle") != std::string::npos) {
            FailConnection(ErrorCode::kProtocolError, error);
        }
    }
}

void Connection::HandleResourceIndex(const Frame& frame) {
    if (frame.stream_id != 0) {
        FailConnection(ErrorCode::kProtocolError, "RESOURCE_INDEX on non-zero stream");
        return;
    }
    ResourceIndex index;
    std::string error;
    if (!ResourceIndex::Decode(frame.Bytes(), frame.Size(), &index,
                               &error)) {
        Event event;
        event.type = EventType::kError;
        event.error_code = ErrorCode::kProtocolError;
        event.message = "invalid resource index: " + error;
        Publish(std::move(event));
        return;
    }
    Event event;
    event.type = EventType::kResourceIndex;
    event.resource_index = std::move(index);
    event.ok = true;
    Publish(std::move(event));
}

void Connection::CompleteReceive(std::uint32_t stream_id) {
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return;
    }
    if (m_config.auto_close_ack && stream->can_send()) {
        Frame ack;
        ack.type = FrameType::kData;
        ack.stream_id = stream_id;
        ack.flags = kFlagEndStream;
        if (!QueueFrame(std::move(ack))) {
            // 写失败已 FailConnection（帧处理中 kError 会延迟到帧后派发），
            // 不再用旧指针推进状态。
            return;
        }
        // 按 id 重查而不是继续用上面借到的 stream：事件回调可能在帧处理
        // 结束后回收这条流，任何缓存指针都不能跨回调边界使用。
        stream = m_table.Find(stream_id);
        if (stream == nullptr) {
            return;
        }
        m_table.SendData(*stream, 0, true);
    }
    stream = m_table.Find(stream_id);
    if (stream != nullptr && stream->closed()) {
        CleanupStream(stream_id);
    }
}

void Connection::CleanupStream(std::uint32_t stream_id) {
    m_kv_assemblers.erase(stream_id);
    m_receivers.erase(stream_id);
    m_pending_window_updates.erase(stream_id);
    if (m_table.Find(stream_id) != nullptr) {
        m_table.Erase(stream_id);
    }
}

// ---------------------------------------------------------------------------
// 发送 API
// ---------------------------------------------------------------------------

SendResult Connection::Fail(ErrorCode code, std::string message) const {
    SendResult result;
    result.error = code;
    result.message = std::move(message);
    return result;
}

SendResult Connection::OpenStream(StreamKind kind, std::uint16_t weight,
                                  std::uint32_t parent_id) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    if (m_goaway_received || m_goaway_sent) {
        return Fail(ErrorCode::kRefusedStream, "peer sent GOAWAY");
    }
    if (!m_started) {
        std::string error;
        if (!Start(&error)) {
            return Fail(ErrorCode::kInternalError, error);
        }
    }
    std::string error;
    Stream* stream = m_table.CreateLocal(kind, nullptr, weight, parent_id, &error);
    if (stream == nullptr) {
        return Fail(ErrorCode::kRefusedStream, error);
    }
    ++m_stats.streams_opened;
    SendResult result;
    result.stream_id = stream->id;
    return result;
}

SendResult Connection::EnqueueKv(const KvTable& table, KvMode mode, std::uint16_t weight,
                                 std::vector<std::uint32_t>* ids) {
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    if (m_goaway_received || m_goaway_sent) {
        return Fail(ErrorCode::kRefusedStream, "peer sent GOAWAY");
    }
    if (!m_started) {
        std::string error;
        if (!Start(&error)) {
            return Fail(ErrorCode::kInternalError, error);
        }
    }
    SendResult result;
    std::string error;
    if (mode == KvMode::kPerKey) {
        for (const auto& entry : table.entries()) {
            KvTable single;
            single.Set(entry.first, entry.second);
            Stream* stream = m_table.CreateLocal(StreamKind::kKv, nullptr, weight, 0,
                                                 &error);
            if (stream == nullptr) {
                result.error = ErrorCode::kRefusedStream;
                result.message = error;
                return result;
            }
            auto producer = std::make_unique<KvProducer>(
                std::move(single), m_config.small_kv_threshold,
                m_config.small_value_limit, KvMode::kPerKey);
            m_table.AttachProducer(*stream, std::move(producer));
            if (ids != nullptr) {
                ids->push_back(stream->id);
            }
            if (result.stream_id == 0) {
                result.stream_id = stream->id;
            }
            ++m_stats.streams_opened;
            ++m_stats.kv_streams;
        }
        return result;
    }
    Stream* stream = m_table.CreateLocal(StreamKind::kKv, nullptr, weight, 0, &error);
    if (stream == nullptr) {
        return Fail(ErrorCode::kRefusedStream, error);
    }
    auto producer = std::make_unique<KvProducer>(table, m_config.small_kv_threshold,
                                                 m_config.small_value_limit);
    m_table.AttachProducer(*stream, std::move(producer));
    ++m_stats.streams_opened;
    ++m_stats.kv_streams;
    result.stream_id = stream->id;
    if (ids != nullptr) {
        ids->push_back(stream->id);
    }
    return result;
}

SendResult Connection::SendKv(const KvTable& table, std::uint16_t weight) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return EnqueueKv(table, KvMode::kSingle, weight, nullptr);
}

SendResult Connection::SendKvText(std::string_view text, std::uint16_t weight) {
    KvTable table;
    std::string error;
    if (!KvTable::ParseText(text, &table, &error)) {
        return Fail(ErrorCode::kProtocolError, "invalid kv text: " + error);
    }
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return EnqueueKv(table, KvMode::kSingle, weight, nullptr);
}

SendResult Connection::SendKvPerKey(const KvTable& table,
                                    std::vector<std::uint32_t>* stream_ids,
                                    std::uint16_t weight) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    return EnqueueKv(table, KvMode::kPerKey, weight, stream_ids);
}

SendResult Connection::SendResource(ResourceMeta meta,
                                    std::shared_ptr<ChunkSource> source,
                                    std::uint32_t start_chunk, std::uint16_t weight) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    if (m_goaway_received || m_goaway_sent) {
        return Fail(ErrorCode::kRefusedStream, "peer sent GOAWAY");
    }
    if (source == nullptr) {
        return Fail(ErrorCode::kInternalError, "null resource source");
    }
    std::string error;
    if (!meta.Validate(&error)) {
        return Fail(ErrorCode::kProtocolError, "invalid resource meta: " + error);
    }
    if (meta.size != source->size()) {
        return Fail(ErrorCode::kProtocolError, "resource meta/source size mismatch");
    }
    if (meta.sha256_hex.empty()) {
        ResourceMeta built = BuildResourceMeta(meta.name, *source, meta.chunk_size,
                                               meta.extra, &error);
        if (built.name.empty()) {
            return Fail(ErrorCode::kInternalError,
                        "failed to build resource meta: " + error);
        }
        built.version = meta.version;
        meta = std::move(built);
    }
    if (meta.chunk_count == 0) {
        meta.chunk_count = static_cast<std::uint32_t>(
            (meta.size + meta.chunk_size - 1) / meta.chunk_size);
    }
    if (start_chunk > meta.chunk_count) {
        return Fail(ErrorCode::kResumeOutOfRange, "start chunk out of range");
    }
    if (!m_started) {
        if (!Start(&error)) {
            return Fail(ErrorCode::kInternalError, error);
        }
    }
    Stream* stream = m_table.CreateLocal(StreamKind::kResource, nullptr, weight, 0,
                                         &error);
    if (stream == nullptr) {
        return Fail(ErrorCode::kRefusedStream, error);
    }
    auto producer = std::make_unique<ResourceProducer>(meta, std::move(source), start_chunk);
    m_table.AttachProducer(*stream, std::move(producer));
    ++m_stats.streams_opened;
    ++m_stats.resource_streams;
    SendResult result;
    result.stream_id = stream->id;
    return result;
}

SendResult Connection::SendBytes(std::vector<std::uint8_t> data, const KvTable& meta,
                                 std::uint16_t weight, StreamKind kind) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    if (m_goaway_received || m_goaway_sent) {
        return Fail(ErrorCode::kRefusedStream, "peer sent GOAWAY");
    }
    if (!m_started) {
        std::string error;
        if (!Start(&error)) {
            return Fail(ErrorCode::kInternalError, error);
        }
    }
    std::string error;
    Stream* stream = m_table.CreateLocal(kind, nullptr, weight, 0, &error);
    if (stream == nullptr) {
        return Fail(ErrorCode::kRefusedStream, error);
    }
    m_table.AttachProducer(*stream,
                           std::make_unique<BytesProducer>(std::move(data), meta));
    ++m_stats.streams_opened;
    ++m_stats.bytes_streams;
    SendResult result;
    result.stream_id = stream->id;
    return result;
}

bool Connection::EnsureStartedLocked(std::string* error) {
    if (m_started) {
        return !m_closed;
    }
    return Start(error);
}

SendResult Connection::SendHeaders(std::uint32_t stream_id, const KvTable& headers,
                                   bool end_stream) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return Fail(ErrorCode::kStreamClosed, "unknown stream");
    }
    std::vector<std::uint8_t> payload = headers.ToBinary();
    if (payload.size() > m_config.max_frame_payload) {
        return Fail(ErrorCode::kFrameSizeError, "headers exceed max frame size");
    }
    Frame frame;
    frame.type = FrameType::kHeaders;
    frame.stream_id = stream_id;
    frame.flags = kFlagEndHeaders | (end_stream ? kFlagEndStream : 0);
    frame.payload = std::move(payload);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    if (!m_table.SendHeaders(*stream, end_stream)) {
        return Fail(ErrorCode::kProtocolError, "invalid stream state");
    }
    if (stream->closed()) {
        CleanupStream(stream_id);
    }
    SendResult result;
    result.stream_id = stream_id;
    return result;
}

std::uint32_t Connection::EffectiveMaxFramePayload() const {
    // 对端 SETTINGS 的 MAX_FRAME_SIZE 只在收到后生效；0 表示未通告，沿用本端配置。
    // HandleSettings 已将其裁到不超过本端上限。
    if (m_peer_max_frame_payload == 0) {
        return m_config.max_frame_payload;
    }
    return std::min(m_config.max_frame_payload, m_peer_max_frame_payload);
}

SendResult Connection::SendData(std::uint32_t stream_id, const std::uint8_t* data,
                                std::size_t size, bool end_stream) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    if (data == nullptr && size != 0) {
        return Fail(ErrorCode::kInternalError, "null data");
    }
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return Fail(ErrorCode::kStreamClosed, "unknown stream");
    }
    if (!stream->can_send()) {
        return Fail(ErrorCode::kStreamClosed, "stream is not writable");
    }
    if (size > EffectiveMaxFramePayload()) {
        return Fail(ErrorCode::kFrameSizeError, "data exceeds max frame size");
    }
    const std::int64_t window = m_table.SendWindow(*stream);
    if (static_cast<std::int64_t>(size) > window) {
        return Fail(ErrorCode::kFlowControlError, "insufficient send window");
    }
    Frame frame;
    frame.type = FrameType::kData;
    frame.stream_id = stream_id;
    frame.flags = end_stream ? kFlagEndStream : 0;
    if (size != 0) {
        frame.payload.assign(data, data + size);
    }
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    if (!m_table.ConsumeSend(*stream, size)) {
        return Fail(ErrorCode::kFlowControlError, "window consume failed");
    }
    if (!m_table.SendData(*stream, size, end_stream)) {
        return Fail(ErrorCode::kProtocolError, "invalid stream state");
    }
    if (stream->closed()) {
        CleanupStream(stream_id);
    }
    SendResult result;
    result.stream_id = stream_id;
    return result;
}

SendResult Connection::ResetStream(std::uint32_t stream_id, ErrorCode error) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return Fail(ErrorCode::kStreamClosed, "unknown stream");
    }
    Frame frame;
    frame.type = FrameType::kRstStream;
    frame.stream_id = stream_id;
    frame.payload = EncodeRstStream(error);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    m_table.Reset(*stream, error);
    ++m_stats.resets;
    CleanupStream(stream_id);
    SendResult result;
    result.stream_id = stream_id;
    return result;
}

SendResult Connection::SendPriority(std::uint32_t stream_id, std::uint32_t parent_id,
                                    std::uint16_t weight) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return Fail(ErrorCode::kStreamClosed, "unknown stream");
    }
    if (!m_table.SetPriority(stream_id, parent_id, weight)) {
        return Fail(ErrorCode::kProtocolError, "invalid priority dependency");
    }
    Frame frame;
    frame.type = FrameType::kPriority;
    frame.stream_id = stream_id;
    frame.payload = EncodePriority(parent_id, weight);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    SendResult result;
    result.stream_id = stream_id;
    return result;
}

SendResult Connection::SendResourceIndex(const ResourceIndex& index) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    std::vector<std::uint8_t> payload = index.Encode();
    if (payload.size() > m_config.max_frame_payload) {
        return Fail(ErrorCode::kFrameSizeError, "resource index exceeds max frame size");
    }
    Frame frame;
    frame.type = FrameType::kResourceIndex;
    frame.stream_id = 0;
    frame.payload = std::move(payload);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    return SendResult{};
}

SendResult Connection::Ping(const std::array<std::uint8_t, 8>& opaque) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Frame frame;
    frame.type = FrameType::kPing;
    frame.payload = EncodePing(opaque);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    ++m_stats.ping_sent;
    return SendResult{};
}

SendResult Connection::SendSettings(const std::vector<SettingsEntry>& entries) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Frame frame;
    frame.type = FrameType::kSettings;
    frame.payload = EncodeSettings(entries);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    return SendResult{};
}

SendResult Connection::SendGoAway(std::uint32_t last_stream_id, ErrorCode error,
                                  std::string debug) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    if (m_closed) {
        return Fail(ErrorCode::kStreamClosed, "connection closed");
    }
    std::string start_error;
    if (!EnsureStartedLocked(&start_error)) {
        return Fail(ErrorCode::kInternalError, start_error);
    }
    Frame frame;
    frame.type = FrameType::kGoAway;
    frame.stream_id = 0;
    frame.payload = EncodeGoAway(last_stream_id, error, debug);
    if (!QueueFrame(std::move(frame))) {
        return Fail(ErrorCode::kInternalError, "write failed");
    }
    m_goaway_sent = true;
    m_table.GoAway(last_stream_id, error, std::move(debug));
    return SendResult{};
}

bool Connection::Acknowledge(std::uint32_t stream_id, std::size_t bytes) {
    std::lock_guard<std::recursive_mutex> lock(m_io_mutex);
    Stream* stream = m_table.Find(stream_id);
    if (stream == nullptr) {
        return false;
    }
    const std::uint32_t delta = m_table.AcknowledgeReceived(*stream, bytes);
    if (delta != 0) {
        m_pending_window_updates[stream_id] += delta;
    }
    const std::uint32_t conn_delta = m_table.AcknowledgeConnection(bytes);
    if (conn_delta != 0) {
        m_pending_conn_window_update += conn_delta;
    }
    return true;
}

}  // namespace go2cpp::app
