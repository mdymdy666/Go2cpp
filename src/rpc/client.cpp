/**
 * @file client.cpp
 * @brief RPC 客户端实现：读线程 + call_id 分派 + 超时/取消/流。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "go2cpp/rpc/client.hpp"

#include "go2cpp/logging/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <limits>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "go2cpp/frame/frame_codec.hpp"

#include "send_buffer.hpp"

namespace go2cpp::rpc {
namespace {

using Clock = std::chrono::steady_clock;

/// @brief `~Client` 等待读线程退出的上限（D1）。
///
/// 自定义 `Transport` 若不遵守「`Close` 唤醒阻塞读」契约，join 会永久挂住析构；
/// 超过该上限就 detach（线程由自身持有的 `shared_ptr` 保活到自行退出）。
constexpr std::chrono::milliseconds kReaderJoinTimeout{2000};

/// @brief 由客户端选项构造帧格式。
frame::FrameSpec MakeFrameSpecFromOptions(const ClientOptions& options) {
    int max_payload = static_cast<int>(options.max_payload_bytes);
    if (options.max_payload_bytes > static_cast<std::size_t>(1024) * 1024 * 1024) {
        max_payload = 1024 * 1024 * 1024;
    }
    frame::FrameSpec spec = frame::MakeFrameSpec(frame::MakeMagic("G2RP"), kProtocolVersion,
                                                 max_payload);
    if (!options.checksum) {
        spec.checksum = nullptr;
    }
    return spec;
}

}  // namespace

namespace detail {

/**
 * @brief 一条客户端连接：读线程、写锁、等待表、流表。
 */
class Connection : public std::enable_shared_from_this<Connection> {
   public:
    /// @brief 建立连接对象并启动读线程。
    static std::shared_ptr<Connection> Create(std::unique_ptr<Transport> transport,
                                              const ClientOptions& options, Status* status);

    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    /// @brief 分配下一个调用 id。
    std::uint64_t NextId() noexcept { return m_next_id.fetch_add(1, std::memory_order_relaxed); }

    /// @brief 登记等待中的调用（必须在发送请求前）。
    Status RegisterPending(const std::shared_ptr<CallState>& state);

    /// @brief 移除等待中的调用。
    void RemovePending(std::uint64_t call_id);

    /// @brief 发送请求帧。
    Status SendRequest(std::uint64_t call_id, std::string_view method,
                       const reflect::Buffer& args, bool streaming, bool sync_only);

    /// @brief 发送取消帧。
    void SendCancel(std::uint64_t call_id);

    /// @brief 发送心跳。
    Status SendPing(std::uint64_t call_id);

    /// @brief 等待调用完成。
    Status Wait(const std::shared_ptr<CallState>& state, std::chrono::milliseconds timeout);

    /// @brief 取消调用（本地唤醒 + 发 Cancel 帧）。
    bool CancelCall(std::uint64_t call_id);

    /// @brief 登记流。
    Status RegisterStream(const std::shared_ptr<StreamState>& state);

    /// @brief 移除流。
    void RemoveStream(std::uint64_t call_id);

    /// @brief 取流的下一条消息。
    bool NextStreamFrame(const std::shared_ptr<StreamState>& state, reflect::Buffer* out,
                         Status* status, std::chrono::milliseconds timeout);

    /// @brief 等待流结束。
    Status FinishStream(const std::shared_ptr<StreamState>& state,
                        std::chrono::milliseconds timeout);

    /// @brief 取消流。
    bool CancelStream(std::uint64_t call_id);

    /// @brief 关闭连接（幂等）。
    void Close();

    /// @brief 等待读线程退出（`~Client` 用，保证析构返回时线程已终止）。
    /// @param timeout 最长等待时间；超时后 detach（读线程由 shared_ptr 保活到自行退出）。
    /// @return true 已退出（或本来没有读线程）；false 等待超时（已 detach）。
    bool JoinReader(std::chrono::milliseconds timeout);

    /// @brief 是否已关闭。
    bool closed() const noexcept { return m_closed.load(std::memory_order_acquire); }

    /// @brief 底层 socket 句柄（诊断）。
    /// @note `SocketHandle` 而非 `int`：Windows 的 `SOCKET` 是 64 位，会截断。
    SocketHandle fd() const noexcept {
        return m_transport != nullptr ? m_transport->fd() : kInvalidSocket;
    }

   private:
    Connection(std::unique_ptr<Transport> transport, const ClientOptions& options);

    void Start();
    void ReaderLoop();

    // ---- 调用线程自读路径（m_caller_read 为真时启用）----
    /// 读一轮（poll + recv + 切帧 + 分派）；调用方**必须**持 m_read_mutex。
    bool PumpOnce(Clock::time_point deadline, bool* timed_out);
    /// 抢读权反复读帧，直到 done() 为真、超时或连接错误。
    Status PumpUntil(const std::function<bool()>& done, Clock::time_point deadline,
                     bool* timed_out);
    /// 调用超时的统一收尾（摘等待表 + 发 Cancel + 置终态）。
    void FinishTimedOutCall(const std::shared_ptr<CallState>& state);
    bool Dispatch(const frame::Frame& frame_value);
    bool HandleResponse(const frame::Frame& frame_value);
    bool HandleStreamData(const frame::Frame& frame_value);
    bool HandleStreamEnd(const frame::Frame& frame_value);
    bool HandlePong(const frame::Frame& frame_value);
    bool SendFrame(FrameType type, std::uint16_t flags, const std::vector<std::uint8_t>& payload);
    void FailAll();
    std::shared_ptr<StreamState> FindStream(std::uint64_t call_id);

    std::unique_ptr<Transport> m_transport;  ///< 传输。
    frame::FrameCodec m_codec;               ///< 帧编解码（读线程独占）。
    std::mutex m_write_mutex;                ///< 串行化写。
    std::atomic<bool> m_closed{false};       ///< 关闭标志。
    std::atomic<std::uint64_t> m_next_id{1}; ///< 下一个调用 id。
    std::thread m_reader;                    ///< 读线程。
    std::mutex m_reader_exit_mutex;          ///< 读线程退出标志锁。
    std::condition_variable m_reader_exit_cv;  ///< 读线程退出通知。
    bool m_reader_exited = false;            ///< 读线程是否已退出（受 m_reader_exit_mutex 保护）。
    std::vector<std::uint8_t> m_read_buffer; ///< 读缓冲（读线程独占）。
    std::vector<frame::Frame> m_frames;      ///< 本轮帧（读线程独占）。

    std::mutex m_read_mutex;            ///< 读权（保护 codec 与读缓冲；自读模式仲裁）。
    std::mutex m_read_wait_mutex;       ///< 读权等待互斥（与 m_read_cv 配对）。
    std::condition_variable m_read_cv;  ///< 读权释放通知（自读模式用）。
    bool m_caller_read = false;         ///< 是否由调用线程自读（不启动读线程）。

    std::mutex m_pending_mutex;                                  ///< 等待表锁。
    std::unordered_map<std::uint64_t, std::shared_ptr<CallState>> m_pending;  ///< 等待表。

    std::mutex m_streams_mutex;                                  ///< 流表锁。
    std::unordered_map<std::uint64_t, std::shared_ptr<StreamState>> m_streams;  ///< 流表。
};

std::shared_ptr<Connection> Connection::Create(std::unique_ptr<Transport> transport,
                                               const ClientOptions& options, Status* status) {
    auto connection = std::shared_ptr<Connection>(new Connection(std::move(transport), options));
    connection->Start();
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return connection;
}

Connection::Connection(std::unique_ptr<Transport> transport, const ClientOptions& options)
    : m_transport(std::move(transport)), m_codec(MakeFrameSpecFromOptions(options)) {
    m_read_buffer.resize(64 * 1024);
    // 可 poll 的传输（TCP）让调用线程自己读响应：省掉「读线程唤醒 + 条件变量唤醒」
    // 两次跨线程同步。不支持的传输（WebSocket 等）继续用独立读线程。
#if defined(_WIN32)
    // Windows 上自读路径会挂死（rpc_test 卡在 unary cancel propagation，2026-11-12
    // Windows 本机验证；Linux 正常）。暂时只在 POSIX 启用，Windows 回退
    // 「服务端推送 + 客户端读线程分发」的旧路径。
    m_caller_read = false;
#else
    m_caller_read = options.caller_read && m_transport->pollable();
#endif
}

Connection::~Connection() {
    Close();
    if (m_reader.joinable()) {
        if (m_reader.get_id() == std::this_thread::get_id()) {
            m_reader.detach();  // 最后一个 shared_ptr 在读线程释放：不能 join 自己。
        } else {
            m_reader.join();
        }
    }
}

bool Connection::JoinReader(std::chrono::milliseconds timeout) {
    if (!m_reader.joinable()) {
        return true;  // 自读模式（无独立读线程）或读线程已被 join。
    }
    if (m_reader.get_id() == std::this_thread::get_id()) {
        m_reader.detach();  // 不能 join 自己：最后一个 shared_ptr 在读线程内释放。
        return true;
    }
    {
        std::unique_lock<std::mutex> lock(m_reader_exit_mutex);
        if (!m_reader_exit_cv.wait_for(lock, timeout, [this] { return m_reader_exited; })) {
            // 读线程未在超时内退出：join 可能永久阻塞，detach 保证析构有界返回。
            m_reader.detach();
            return false;
        }
    }
    m_reader.join();
    return true;
}

void Connection::Start() {
    if (m_caller_read) {
        return;  // 自读模式：没有独立读线程，读权由等待者轮流持有。
    }
    auto self = shared_from_this();
    m_reader = std::thread([self]() { self->ReaderLoop(); });
}

void Connection::Close() {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    m_transport->Close();
    FailAll();
}

void Connection::FailAll() {
    std::unordered_map<std::uint64_t, std::shared_ptr<CallState>> pending;
    {
        std::lock_guard<std::mutex> lock(m_pending_mutex);
        pending.swap(m_pending);
    }
    if (!pending.empty()) {
        // 连接断开让在途调用统一失败，数量是定位「批量超时」的第一线索。
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("rpc"))
            << "client: connection closed, " << pending.size()
            << " pending calls failed";
    }
    for (auto& entry : pending) {
        const std::shared_ptr<CallState>& state = entry.second;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->done) {
                state->done = true;
                state->status = Status(StatusCode::kUnavailable, "connection closed");
            }
        }
        state->completed.store(true, std::memory_order_release);
        state->cv.notify_all();
    }
    std::unordered_map<std::uint64_t, std::shared_ptr<StreamState>> streams;
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        streams.swap(m_streams);
    }
    for (auto& entry : streams) {
        const std::shared_ptr<StreamState>& state = entry.second;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->ended) {
                state->ended = true;
                state->end_status = Status(StatusCode::kUnavailable, "connection closed");
            }
        }
        state->cv.notify_all();
    }
}

Status Connection::RegisterPending(const std::shared_ptr<CallState>& state) {
    if (m_closed.load(std::memory_order_acquire)) {
        return Status(StatusCode::kUnavailable, "connection closed");
    }
    std::lock_guard<std::mutex> lock(m_pending_mutex);
    m_pending[state->id] = state;
    return Status::Ok();
}

void Connection::RemovePending(std::uint64_t call_id) {
    std::lock_guard<std::mutex> lock(m_pending_mutex);
    m_pending.erase(call_id);
}

Status Connection::SendRequest(std::uint64_t call_id, std::string_view method,
                               const reflect::Buffer& args, bool streaming, bool sync_only) {
    static thread_local std::vector<std::uint8_t>* payload_slot = nullptr;
    if (payload_slot == nullptr) {
        payload_slot = new (std::nothrow) std::vector<std::uint8_t>();
        if (payload_slot == nullptr) {
            // OOM（P2）：不缓存失败，返回可重试的资源耗尽状态而不是解引用空指针。
            return Status(StatusCode::kResourceExhausted,
                          "out of memory: rpc request buffer");
        }
    }
    std::vector<std::uint8_t>& payload = *payload_slot;
    // P0：把调用线程当前的 TraceContext 注入请求帧；未设置时保持旧格式。
    const distributed::TraceContext& trace = distributed::CurrentTraceContext();
    const std::uint16_t trace_flag = trace.IsValid() ? kFlagTrace : 0;
    if (!EncodeRequest(payload, call_id, method, args, trace)) {
        return Status(StatusCode::kInvalidArgument, "invalid method name or arguments");
    }
    const std::uint16_t flags = static_cast<std::uint16_t>(
        (streaming ? kFlagStreaming : 0) | (sync_only ? kFlagSyncOnly : 0) | trace_flag);
    return SendFrame(FrameType::kRequest, flags, payload)
               ? Status::Ok()
               : Status(StatusCode::kUnavailable, "failed to send request");
}

void Connection::SendCancel(std::uint64_t call_id) {
    static thread_local std::vector<std::uint8_t>* payload_slot = nullptr;
    if (payload_slot == nullptr) {
        payload_slot = new (std::nothrow) std::vector<std::uint8_t>();
        if (payload_slot == nullptr) {
            // OOM（P2）：取消是尽力而为，没有缓冲就无法编码 CANCEL 帧；
            // 记日志后放弃，绝不解引用空指针。
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("rpc"))
                << "client: out of memory, cancel skipped id=" << call_id;
            return;
        }
    }
    std::vector<std::uint8_t>& payload = *payload_slot;
    (void)EncodeCancel(payload, call_id);
    (void)SendFrame(FrameType::kCancel, 0, payload);
}

Status Connection::SendPing(std::uint64_t call_id) {
    static thread_local std::vector<std::uint8_t>* payload_slot = nullptr;
    if (payload_slot == nullptr) {
        payload_slot = new (std::nothrow) std::vector<std::uint8_t>();
        if (payload_slot == nullptr) {
            // OOM（P2）：返回资源耗尽状态，调用方按可重试失败处理。
            return Status(StatusCode::kResourceExhausted,
                          "out of memory: rpc ping buffer");
        }
    }
    std::vector<std::uint8_t>& payload = *payload_slot;
    (void)EncodePing(payload, call_id, false);
    return SendFrame(FrameType::kPing, 0, payload)
               ? Status::Ok()
               : Status(StatusCode::kUnavailable, "failed to send ping");
}

bool Connection::SendFrame(FrameType type, std::uint16_t flags,
                           const std::vector<std::uint8_t>& payload) {
    if (m_closed.load(std::memory_order_acquire)) {
        return false;
    }
    frame::Error error;
    // G2：直接编码进线程本地线缓冲，跳过 `Frame::payload` 的整块拷贝。
    // 帧头 12 字节 + CRC 4 字节，按 payload + 64 预留；容量不足、spec 与预留
    // 不符或分配失败时回退旧 Encode 路径，行为与改造前一致。
    SendBuffer& buffer = ThreadSendBuffer();
    std::uint8_t* wire_data = buffer.Ensure(payload.size() + 64);
    std::size_t wire_size = 0;
    const bool encoded =
        wire_data != nullptr &&
        m_codec.EncodeInto(static_cast<std::uint8_t>(type), flags, payload.data(),
                           payload.size(), wire_data, buffer.capacity(), &wire_size,
                           &error);
    static thread_local std::vector<std::uint8_t>* wire_slot = nullptr;
    if (!encoded) {
        // 回退路径：必须保留，`EncodeInto` 的容量契约依赖 FrameSpec::header_len。
        if (wire_slot == nullptr) {
            wire_slot = new (std::nothrow) std::vector<std::uint8_t>();
        }
        if (wire_slot == nullptr) {
            // OOM（P2）：帧编码缓冲都分配不出来时，按发送失败返回（与写失败
            // 同路径），不把空指针解引用带进写侧。
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("rpc"))
                << "client: out of memory, frame send failed type="
                << static_cast<int>(type) << " bytes=" << payload.size();
            return false;
        }
        frame::Frame frame;
        frame.type = static_cast<std::uint8_t>(type);
        frame.flags = flags;
        frame.payload = payload;
        if (!m_codec.Encode(frame, wire_slot, &error)) {
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("rpc"))
                << "client: frame encode failed type=" << static_cast<int>(type)
                << " bytes=" << payload.size() << " error=" << error.message;
            return false;
        }
        wire_data = wire_slot->data();
        wire_size = wire_slot->size();
    }
    bool written = false;
    {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        written = m_transport->WriteAll(wire_data, wire_size, nullptr);
    }
    if (!written) {
        // 写失败可能已写出半帧，字节流边界不再可信：关闭连接让所有等待者快速失败，
        // 而不是让后续调用继续往错位的流里写。Encode 失败（本地错误）不走这里。
        Close();
    }
    return written;
}

void Connection::FinishTimedOutCall(const std::shared_ptr<CallState>& state) {
    RemovePending(state->id);
    SendCancel(state->id);
    // 超时也是终态：不置 done 会让调用方看到「永久未完成」的句柄，
    // 且第二次 Wait 会在已摘除的等待表上再等一遍超时。
    {
        std::lock_guard<std::mutex> done_lock(state->mutex);
        if (!state->done) {
            state->done = true;
            state->status = Status(StatusCode::kDeadlineExceeded, "rpc call timed out");
        }
    }
    state->completed.store(true, std::memory_order_release);
    state->cv.notify_all();
}

bool Connection::PumpOnce(Clock::time_point deadline, bool* timed_out) {
    *timed_out = false;
    const auto now = Clock::now();
    long long remaining_ms = 0;
    if (deadline == Clock::time_point::max()) {
        remaining_ms = -1;
    } else {
        if (now >= deadline) {
            *timed_out = true;
            return true;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        remaining_ms = remaining <= 0 ? 0 : remaining;
        if (remaining_ms > std::numeric_limits<int>::max()) {
            remaining_ms = std::numeric_limits<int>::max();
        }
    }
    const int ready = m_transport->WaitReadable(static_cast<int>(remaining_ms));
    if (ready == 0) {
        *timed_out = true;
        return true;
    }
    if (ready < 0) {
        return false;
    }
    Status status;
    const std::ptrdiff_t received =
        m_transport->Read(m_read_buffer.data(), m_read_buffer.size(), &status);
    if (received <= 0) {
        return false;
    }
    m_frames.clear();
    frame::Error error;
    std::size_t consumed = 0;
    if (!m_codec.Feed(m_read_buffer.data(), static_cast<std::size_t>(received), &m_frames,
                      &consumed, &error)) {
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("rpc"))
            << "client: frame decode failed, closing connection: " << error.message;
        return false;
    }
    for (const frame::Frame& frame_value : m_frames) {
        if (!Dispatch(frame_value)) {
            return false;
        }
    }
    return true;
}

Status Connection::PumpUntil(const std::function<bool()>& done, Clock::time_point deadline,
                             bool* timed_out) {
    *timed_out = false;
    for (;;) {
        if (done()) {
            return Status::Ok();
        }
        if (m_closed.load(std::memory_order_acquire)) {
            return Status(StatusCode::kUnavailable, "connection closed");
        }
        std::unique_lock<std::mutex> read_lock(m_read_mutex, std::try_to_lock);
        if (!read_lock.owns_lock()) {
            // 其他等待者正在读：等它读完这一轮再抢（200 µs 兜底避免丢唤醒）。
            std::unique_lock<std::mutex> wait_lock(m_read_wait_mutex);
            m_read_cv.wait_for(wait_lock, std::chrono::microseconds(200));
            continue;
        }
        bool round_timed_out = false;
        const bool healthy = PumpOnce(deadline, &round_timed_out);
        read_lock.unlock();
        m_read_cv.notify_all();
        if (!healthy) {
            Close();
            return Status(StatusCode::kUnavailable, "connection read failed");
        }
        if (round_timed_out) {
            *timed_out = true;
            return Status::Ok();
        }
    }
}

Status Connection::Wait(const std::shared_ptr<CallState>& state,
                        std::chrono::milliseconds timeout) {
    const auto deadline = timeout.count() < 0 ? Clock::time_point::max()
                                              : Clock::now() + timeout;
    if (m_caller_read) {
        bool timed_out = false;
        const Status pumped = PumpUntil(
            [&state]() { return state->completed.load(std::memory_order_acquire); }, deadline,
            &timed_out);
        if (!pumped.ok()) {
            if (state->completed.load(std::memory_order_acquire)) {
                return state->status;
            }
            return pumped;
        }
        if (timed_out) {
            // 截止时刻与响应落地可能同时发生：若 state 已经完成，按真实结果
            // 返回而不是误报超时（P2-05）。终态由 state->mutex 保护、先到者胜。
            {
                std::lock_guard<std::mutex> done_lock(state->mutex);
                if (state->done) {
                    return state->status;
                }
            }
            FinishTimedOutCall(state);
            return Status(StatusCode::kDeadlineExceeded, "rpc call timed out");
        }
        return state->status;
    }

    std::unique_lock<std::mutex> lock(state->mutex);
    if (!state->done) {
        if (timeout.count() < 0) {
            state->cv.wait(lock, [&state]() { return state->done; });
        } else {
            const auto remaining = deadline - Clock::now();
            if (remaining <= std::chrono::steady_clock::duration::zero() ||
                !state->cv.wait_for(lock, remaining, [&state]() { return state->done; })) {
                // 同自读路径：wait_for 返回 false 的边界时刻谓词可能已为 true
                // （响应刚落地），先复查 done 再决定是否判超时（P2-05）。
                if (state->done) {
                    return state->status;
                }
                lock.unlock();
                FinishTimedOutCall(state);
                return Status(StatusCode::kDeadlineExceeded, "rpc call timed out");
            }
        }
    }
    return state->status;
}

bool Connection::CancelCall(std::uint64_t call_id) {
    std::shared_ptr<CallState> state;
    {
        std::lock_guard<std::mutex> lock(m_pending_mutex);
        const auto found = m_pending.find(call_id);
        if (found == m_pending.end()) {
            return false;
        }
        state = found->second;
        m_pending.erase(found);
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->done) {
            return false;
        }
        state->done = true;
        state->status = Status(StatusCode::kCancelled, "call cancelled by client");
    }
    state->completed.store(true, std::memory_order_release);
    state->cv.notify_all();
    SendCancel(call_id);
    return true;
}

Status Connection::RegisterStream(const std::shared_ptr<StreamState>& state) {
    if (m_closed.load(std::memory_order_acquire)) {
        return Status(StatusCode::kUnavailable, "connection closed");
    }
    std::lock_guard<std::mutex> lock(m_streams_mutex);
    m_streams[state->id] = state;
    return Status::Ok();
}

void Connection::RemoveStream(std::uint64_t call_id) {
    std::lock_guard<std::mutex> lock(m_streams_mutex);
    m_streams.erase(call_id);
}

std::shared_ptr<StreamState> Connection::FindStream(std::uint64_t call_id) {
    std::lock_guard<std::mutex> lock(m_streams_mutex);
    const auto found = m_streams.find(call_id);
    if (found == m_streams.end()) {
        return nullptr;
    }
    return found->second;
}

bool Connection::NextStreamFrame(const std::shared_ptr<StreamState>& state, reflect::Buffer* out,
                                 Status* status, std::chrono::milliseconds timeout) {
    if (m_caller_read) {
        const auto deadline = timeout.count() < 0 ? Clock::time_point::max()
                                                  : Clock::now() + timeout;
        bool timed_out = false;
        const Status pumped = PumpUntil(
            [&state]() {
                std::lock_guard<std::mutex> lock(state->mutex);
                return state->ended || !state->frames.empty();
            },
            deadline, &timed_out);
        if (!pumped.ok()) {
            if (status != nullptr) {
                *status = pumped;
            }
            return false;
        }
        if (timed_out) {
            if (status != nullptr) {
                *status = Status(StatusCode::kDeadlineExceeded, "stream receive timed out");
            }
            return false;
        }
    } else {
        std::unique_lock<std::mutex> lock(state->mutex);
        bool ready = false;
        if (timeout.count() < 0) {
            state->cv.wait(lock, [&state]() { return state->ended || !state->frames.empty(); });
            ready = true;
        } else {
            ready = state->cv.wait_for(lock, timeout, [&state]() {
                return state->ended || !state->frames.empty();
            });
        }
        if (!ready) {
            if (status != nullptr) {
                *status = Status(StatusCode::kDeadlineExceeded, "stream receive timed out");
            }
            return false;
        }
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    if (!state->frames.empty()) {
        std::vector<std::uint8_t> bytes = std::move(state->frames.front());
        state->frames.pop_front();
        state->buffered_bytes -= bytes.size();
        lock.unlock();
        out->Clear();
        if (!out->PutBytes(bytes.data(), bytes.size())) {
            if (status != nullptr) {
                *status = Status(StatusCode::kResourceExhausted, "stream message too large");
            }
            return false;
        }
        if (status != nullptr) {
            *status = Status::Ok();
        }
        return true;
    }
    if (status != nullptr) {
        *status = state->end_status;
    }
    return false;
}

Status Connection::FinishStream(const std::shared_ptr<StreamState>& state,
                                std::chrono::milliseconds timeout) {
    if (m_caller_read) {
        const auto deadline = timeout.count() < 0 ? Clock::time_point::max()
                                                  : Clock::now() + timeout;
        bool timed_out = false;
        const Status pumped = PumpUntil(
            [&state]() {
                std::lock_guard<std::mutex> lock(state->mutex);
                return state->ended;
            },
            deadline, &timed_out);
        if (!pumped.ok()) {
            return pumped;
        }
        if (timed_out) {
            return Status(StatusCode::kDeadlineExceeded, "stream finish timed out");
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        return state->end_status;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    bool ended = false;
    if (timeout.count() < 0) {
        state->cv.wait(lock, [&state]() { return state->ended; });
        ended = true;
    } else {
        ended = state->cv.wait_for(lock, timeout, [&state]() { return state->ended; });
    }
    if (!ended) {
        return Status(StatusCode::kDeadlineExceeded, "stream finish timed out");
    }
    return state->end_status;
}

bool Connection::CancelStream(std::uint64_t call_id) {
    std::shared_ptr<StreamState> state;
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        const auto found = m_streams.find(call_id);
        if (found == m_streams.end()) {
            return false;
        }
        state = found->second;
        m_streams.erase(found);
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->ended) {
            return false;
        }
        state->ended = true;
        state->end_status = Status(StatusCode::kCancelled, "stream cancelled by client");
        // 取消语义优先于数据面：`Cancel` 之后的下一次 `Next` 必须立刻拿到
        // `kCancelled`，不能先把取消前已入队的帧逐条吐完。高吞吐流（本地
        // `Watch` 每 500us 一条）在调用 `Cancel` 时缓冲里通常已有几十帧，
        // 若继续消费，调用方看到的是「取消成功却还在收 kOk 消息」——
        // 取消与正常结束的语义被混在一起，`Next` 还会被残留帧拖住。
        state->frames.clear();
        state->buffered_bytes = 0;
    }
    state->cv.notify_all();
    SendCancel(call_id);
    return true;
}

/**
 * @brief 客户端读线程主循环：读字节流、切帧、逐帧分派，退出时关闭连接。
 *
 * @return 无返回值；EOF、协议错误或 m_closed 都会结束循环。
 *
 * ## 定位
 * 客户端唯一的帧来源。切帧失败若继续读，后续帧边界会全部错位；退出时不 Close 会让等待者永不苏醒。
 *
 * ## 步骤
 * step1. 循环直到关闭标志；
 * step2. 从 transport 读一块字节，<=0 视为 EOF/错误退出；
 * step3. 交给 codec 切帧，畸形流直接断开；
 * step4. 逐帧 Dispatch，任一失败立即断开；
 * step5. 退出时 Close，唤醒所有等待中的调用。
 *
 * ## 并发/失败语义
 * - 调用约束：每连接一个读线程，由 Start 启动。
 * - 原子性：codec 内部保留跨读的半帧状态，只能单线程 Feed。
 * - 失败语义：不抛异常；Close 幂等。
 * - 不变量：循环退出后连接一定处于关闭状态，所有 pending 调用被唤醒。
 */
void Connection::ReaderLoop() {
    while (!m_closed.load(std::memory_order_acquire)) {
        Status status;
        const std::ptrdiff_t received =
            m_transport->Read(m_read_buffer.data(), m_read_buffer.size(), &status);
        if (received <= 0) {
            break;
        }
        m_frames.clear();
        frame::Error error;
        std::size_t consumed = 0;
        if (!m_codec.Feed(m_read_buffer.data(), static_cast<std::size_t>(received), &m_frames,
                          &consumed, &error)) {
            // 解码失败会让读循环退出并关闭连接：不留痕就无法区分对端异常与本地 bug。
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("rpc"))
                << "client: frame decode failed, closing connection: " << error.message;
            break;
        }
        bool healthy = true;
        for (const frame::Frame& frame_value : m_frames) {
            if (!Dispatch(frame_value)) {
                healthy = false;
                break;
            }
        }
        if (!healthy) {
            break;
        }
    }
    Close();
    // D1：`Close()` 只保证 socket 已 shutdown；这里标记读线程真正退出，
    // 供 `~Client` 的 JoinReader 等待（否则析构返回后线程与 fd 仍可能存活）。
    {
        std::lock_guard<std::mutex> lock(m_reader_exit_mutex);
        m_reader_exited = true;
    }
    m_reader_exit_cv.notify_all();
}

/**
 * @brief 按帧类型把服务端下行帧分派到对应处理器。
 *
 * @param frame_value [in] 已解析的完整帧；引用只在本次调用内有效。
 *
 * @return
 * - true：帧已处理（含可忽略的未知类型）——调用方**必须**继续读下一帧；
 * - false：收到非法方向帧或处理器失败——调用方**必须**断开，字节流已不可信。
 *
 * ## 定位
 * 客户端唯一的帧分派点。把 Request/Cancel 当成可忽略会让协议方向错误被静默掩盖；
 * 把未知类型当致命会让协议无法向前兼容。
 *
 * ## 步骤
 * step1. 按 type 分派 Response/StreamData/StreamEnd/Pong；
 * step2. 服务端方向的 Request/Cancel/Ping 一律返回 false；
 * step3. 未知类型返回 true（向前兼容，忽略）。
 *
 * ## 并发/失败语义
 * - 调用约束：只能在 ReaderLoop 线程调用。
 * - 原子性：单帧处理；各处理器内部自行加锁。
 * - 失败语义：返回 false 表示连接级错误，不抛异常。
 * - 不变量：返回 true 后该帧的协议状态已完全消费。
 */
bool Connection::Dispatch(const frame::Frame& frame_value) {
    switch (static_cast<FrameType>(frame_value.type)) {
        case FrameType::kResponse:
            return HandleResponse(frame_value);
        case FrameType::kStreamData:
            return HandleStreamData(frame_value);
        case FrameType::kStreamEnd:
            return HandleStreamEnd(frame_value);
        case FrameType::kPong:
            return HandlePong(frame_value);
        case FrameType::kRequest:
        case FrameType::kCancel:
        case FrameType::kPing:
            return false;  // 服务端方向不该出现这些帧。
    }
    return true;  // 未知类型：向前兼容，忽略。
}

/**
 * @brief 解码 Response，按 call_id 唤醒等待中的调用；迟到响应直接丢弃。
 *
 * @param frame_value [in] Response 帧；payload 已由 codec 校验。
 *
 * @return true 表示已处理（含丢弃迟到响应）——调用方**必须**继续读；
 *         false 表示协议错误——调用方**必须**断开。
 *
 * ## 定位
 * 客户端等待链路的唯一唤醒点。漏掉 notify 会让调用方等到超时；把迟到响应当成错误会让取消路径误报。
 * 流式请求被服务端用普通 Response 回复时，必须转成 StreamEnd，否则流永远收不到结束。
 *
 * ## 步骤
 * step1. 解码 call_id/status/payload；
 * step2. 持 pending 锁取出并移除 CallState；
 * step3. 找不到调用时查流表：命中则把 Response 转成 StreamEnd 并唤醒；
 * step4. 都找不到说明已超时/取消，返回 true 丢弃；
 * step5. 命中则填状态、置 done、notify_all。
 *
 * ## 并发/失败语义
 * - 调用约束：ReaderLoop 线程调用；与 Wait/CancelCall 通过 CallState::mutex 同步。
 * - 原子性：从 pending 摘除与写状态分两把锁，但 done 标志保证只唤醒一次。
 * - 失败语义：不抛异常；重复响应被 done 检查吞掉。
 * - 不变量：返回 true 后该 call_id 不会再收到第二次唤醒。
 */
bool Connection::HandleResponse(const frame::Frame& frame_value) {
    ResponseMessage message;
    std::string error;
    if (!DecodeResponse(frame_value, &message, &error)) {
        return false;
    }
    std::shared_ptr<CallState> state;
    {
        std::lock_guard<std::mutex> lock(m_pending_mutex);
        const auto found = m_pending.find(message.call_id);
        if (found != m_pending.end()) {
            state = found->second;
            m_pending.erase(found);
        }
    }
    if (!state) {
        // 服务端对「流式请求 + 非流式方法」可能回普通 Response：转成 StreamEnd。
        const std::shared_ptr<StreamState> stream_state = FindStream(message.call_id);
        if (stream_state) {
            {
                std::lock_guard<std::mutex> lock(stream_state->mutex);
                stream_state->ended = true;
                stream_state->end_status = std::move(message.status);
            }
            stream_state->cv.notify_all();
            RemoveStream(message.call_id);
        }
        return true;  // 已超时/取消的调用：迟到响应直接丢弃。
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->done) {
            return true;
        }
        state->status = std::move(message.status);
        state->payload = std::move(message.payload);
        state->done = true;
    }
    state->completed.store(true, std::memory_order_release);
    state->cv.notify_all();
    return true;
}

bool Connection::HandleStreamData(const frame::Frame& frame_value) {
    StreamDataMessage message;
    std::string error;
    if (!DecodeStreamData(frame_value, &message, &error)) {
        return false;
    }
    const std::shared_ptr<StreamState> state = FindStream(message.call_id);
    if (!state) {
        return true;  // 流已取消/结束：丢弃。
    }
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->ended) {
            return true;
        }
        if (state->frames.size() >= state->max_frames ||
            state->buffered_bytes + message.payload.size() > state->max_bytes) {
            state->ended = true;
            state->end_status =
                Status(StatusCode::kResourceExhausted, "stream receive buffer exceeded");
            overflow = true;
        } else {
            state->buffered_bytes += message.payload.size();
            state->frames.push_back(std::move(message.payload));
        }
    }
    state->cv.notify_all();
    if (overflow) {
        RemoveStream(message.call_id);
        SendCancel(message.call_id);
    }
    return true;
}

bool Connection::HandleStreamEnd(const frame::Frame& frame_value) {
    StreamEndMessage message;
    std::string error;
    if (!DecodeStreamEnd(frame_value, &message, &error)) {
        return false;
    }
    const std::shared_ptr<StreamState> state = FindStream(message.call_id);
    if (!state) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->ended = true;
        state->end_status = std::move(message.status);
    }
    state->cv.notify_all();
    RemoveStream(message.call_id);
    return true;
}

bool Connection::HandlePong(const frame::Frame& frame_value) {
    std::uint64_t call_id = 0;
    std::string error;
    if (!DecodeCallId(frame_value, &call_id, &error)) {
        return false;
    }
    std::shared_ptr<CallState> state;
    {
        std::lock_guard<std::mutex> lock(m_pending_mutex);
        const auto found = m_pending.find(call_id);
        if (found == m_pending.end()) {
            return true;  // 无等待者：迟到/伪造的 Pong 直接丢弃。
        }
        if (!found->second->ping_wait) {
            // Pong 只允许完成 `Ping()` 发起的调用。对普通调用伪造/串线的 Pong
            // 必须丢弃，且**不能摘除**等待表条目——真正的 Response 还要唤醒它。
            return true;
        }
        state = found->second;
        m_pending.erase(found);
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->status = Status::Ok();
        state->done = true;
    }
    state->completed.store(true, std::memory_order_release);
    state->cv.notify_all();
    return true;
}

// ---------------------------------------------------------------------------
// 自由函数（模板头文件通过它们访问非模板实现）
// ---------------------------------------------------------------------------

Status WaitForCall(const std::shared_ptr<Connection>& connection,
                   const std::shared_ptr<CallState>& state, std::chrono::milliseconds timeout) {
    if (!connection) {
        return Status(StatusCode::kUnavailable, "connection closed");
    }
    return connection->Wait(state, timeout);
}

bool CancelCall(const std::shared_ptr<Connection>& connection, std::uint64_t call_id) {
    return connection != nullptr && connection->CancelCall(call_id);
}

Status WaitForStreamFrame(const std::shared_ptr<Connection>& connection,
                          const std::shared_ptr<StreamState>& state, reflect::Buffer* out,
                          std::chrono::milliseconds timeout) {
    if (!connection) {
        return Status(StatusCode::kUnavailable, "connection closed");
    }
    Status status;
    (void)connection->NextStreamFrame(state, out, &status, timeout);
    return status;
}

Status WaitForStreamEnd(const std::shared_ptr<Connection>& connection,
                        const std::shared_ptr<StreamState>& state,
                        std::chrono::milliseconds timeout) {
    if (!connection) {
        return Status(StatusCode::kUnavailable, "connection closed");
    }
    return connection->FinishStream(state, timeout);
}

}  // namespace detail

// ---------------------------------------------------------------------------
// ClientStream
// ---------------------------------------------------------------------------

bool ClientStream::NextPayload(reflect::Buffer* out, Status* status,
                               std::chrono::milliseconds timeout) {
    if (!m_connection || !m_state || out == nullptr) {
        if (status != nullptr) {
            *status = Status(StatusCode::kFailedPrecondition, "invalid stream");
        }
        return false;
    }
    const auto resolved = timeout.count() < 0 ? m_timeout : timeout;
    return m_connection->NextStreamFrame(m_state, out, status, resolved);
}

Status ClientStream::Finish(std::chrono::milliseconds timeout) {
    if (!m_connection || !m_state) {
        return Status(StatusCode::kFailedPrecondition, "invalid stream");
    }
    const auto resolved = timeout.count() < 0 ? m_timeout : timeout;
    return m_connection->FinishStream(m_state, resolved);
}

bool ClientStream::Cancel() {
    if (!m_connection || !m_state) {
        return false;
    }
    return m_connection->CancelStream(m_state->id);
}

bool ClientStream::done() const {
    if (!m_state) {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->ended;
}

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------

Client::Client(std::string_view address, ClientOptions options) : m_options(std::move(options)) {
    Endpoint endpoint;
    if (!Endpoint::Parse(address, &endpoint)) {
        m_connect_status = Status(StatusCode::kInvalidArgument, "invalid rpc endpoint");
        return;
    }
    Status status;
    // D17：`tcp_no_delay` 接到传输层（WebSocket 等自定义 Transport 不受该字段影响）。
    auto transport = TcpTransport::Connect(endpoint, m_options.connect_timeout, &status,
                                           m_options.tcp_no_delay);
    if (!transport) {
        m_connect_status = std::move(status);
        return;
    }
    m_connection = detail::Connection::Create(std::move(transport), m_options, &m_connect_status);
}

Client::Client(std::unique_ptr<Transport> transport, ClientOptions options)
    : m_options(std::move(options)) {
    if (!transport) {
        m_connect_status = Status(StatusCode::kInvalidArgument, "null transport");
        return;
    }
    m_connection = detail::Connection::Create(std::move(transport), m_options, &m_connect_status);
}

Client::~Client() {
    // 读线程强持有 shared_ptr<Connection>（Connection::Start），不显式 Close 会让
    // Connection 活到线程退出：每析构泄漏 1 线程 + 1 fd + 服务端连接
    // （rpc A4 第 3 次审查 P1，由 b5e1010 的 Windows 回退路径激活）。
    if (!m_connection) {
        return;
    }
    m_connection->Close();
    // D1：Close 只保证 socket 已 shutdown；析构返回前等读线程真正退出，
    // 让「~Client 返回 = 资源已释放」成立。超时兜底避免析构被不守契约的
    // Transport 永久挂死（此时 detach 并告警，线程自行退出后释放连接）。
    if (!m_connection->JoinReader(kReaderJoinTimeout)) {
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("rpc"))
            << "client: reader thread did not exit within " << kReaderJoinTimeout.count()
            << "ms, detached (transport Close did not wake blocking read)";
    }
}

bool Client::connected() const {
    return m_connection != nullptr && !m_connection->closed();
}

void Client::Close() {
    if (m_connection) {
        m_connection->Close();
    }
}

Status Client::BeginCall(std::string_view method, const reflect::Buffer& args, bool streaming,
                         bool sync_only, std::shared_ptr<detail::CallState>* state) {
    if (state == nullptr) {
        return Status(StatusCode::kInvalidArgument, "null call state");
    }
    if (!m_connection) {
        return m_connect_status.ok() ? Status(StatusCode::kUnavailable, "not connected")
                                     : m_connect_status;
    }
    auto call = std::make_shared<detail::CallState>();
    call->id = m_connection->NextId();
    Status status = m_connection->RegisterPending(call);
    if (!status.ok()) {
        return status;
    }
    status = m_connection->SendRequest(call->id, method, args, streaming, sync_only);
    if (!status.ok()) {
        m_connection->RemovePending(call->id);
        return status;
    }
    *state = std::move(call);
    return Status::Ok();
}

Status Client::WaitCall(const std::shared_ptr<detail::CallState>& state,
                        std::chrono::milliseconds timeout) {
    if (!m_connection) {
        return Status(StatusCode::kUnavailable, "not connected");
    }
    return m_connection->Wait(state, timeout);
}

ClientStream Client::OpenStreamRaw(std::string_view method, const reflect::Buffer& args) {
    if (!m_connection) {
        return ClientStream();
    }
    auto state = std::make_shared<detail::StreamState>();
    state->id = m_connection->NextId();
    state->max_frames = m_options.max_stream_frames;
    state->max_bytes = m_options.max_stream_bytes;
    Status status = m_connection->RegisterStream(state);
    if (!status.ok()) {
        return ClientStream();
    }
    status = m_connection->SendRequest(state->id, method, args, true, /*sync_only=*/false);
    if (!status.ok()) {
        m_connection->RemoveStream(state->id);
        return ClientStream();
    }
    return ClientStream(m_connection, state, DefaultTimeout());
}

Status Client::Ping() {
    if (!m_connection) {
        return m_connect_status.ok() ? Status(StatusCode::kUnavailable, "not connected")
                                     : m_connect_status;
    }
    auto call = std::make_shared<detail::CallState>();
    call->ping_wait = true;  // 只有心跳能被 Pong 完成（见 CallState::ping_wait）。
    call->id = m_connection->NextId();
    Status status = m_connection->RegisterPending(call);
    if (!status.ok()) {
        return status;
    }
    status = m_connection->SendPing(call->id);
    if (!status.ok()) {
        m_connection->RemovePending(call->id);
        return status;
    }
    return m_connection->Wait(call, DefaultTimeout());
}

}  // namespace go2cpp::rpc
