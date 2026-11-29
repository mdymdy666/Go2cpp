/**
 * @file mux.cpp
 * @brief `MuxSession` / `MuxStream` 的实现。
 *
 * @details 关键不变量：
 *
 * 1. **接收线程永不阻塞在单条流上**：数据投递到 per-stream 有界队列，
 *    队列满就关闭该流（`FailStream`），整条控制连接继续工作。
 * 2. **锁序固定为 stream → session**：`MuxStream` 的方法只在自己的
 *    `m_mutex` 之外调用 session 接口；session 分发时先拷贝 `shared_ptr`
 *    再释放 `m_streams_mutex`，因此不会形成交叉持有。
 * 3. **`Close()` 幂等**：RelayPipe 的看门狗与调用方都可能关闭同一条流。
 * 4. **`Shutdown()` 可重入**：接收线程自己就会调用它，因此它不 join 线程；
 *    join 只在 `Stop()` / 析构里做。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/tunnel/mux.hpp"

#include "go2cpp/logging/log.hpp"
// iovec 由平台适配头提供：Linux 直通 <sys/uio.h>，Windows 按 POSIX 布局补齐。
#include "go2cpp/platform/compiler.hpp"  // GO2CPP_CC_MSVC_SYNTAX
#include "go2cpp/platform/net_types.hpp"
// 模块内扩展状态（异步控制帧队列 + 发送线程）：见该头文件的设计说明。
#include "mux_aux.hpp"

#if !defined(_WIN32)
// 数据到达唤醒（T-04）：eventfd 让协程读者把 `Sleep(1)` 轮询换成
// `WaitFd(fd, POLLIN)`——见 mux.hpp 的 `StreamWake`。
#include <sys/eventfd.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>

#if GO2CPP_CC_MSVC_SYNTAX
/// MSVC 不认识 `[[gnu::noinline]]`（C5030），用 `__declspec` 表达同一意图；
/// 两个编译器都能保证这段冷代码不被内联进 `MuxStream::Write` 的热路径。
#define GO2CPP_TUNNEL_NOINLINE __declspec(noinline)
#else
#define GO2CPP_TUNNEL_NOINLINE [[gnu::noinline]]
#endif

namespace go2cpp {
namespace tunnel {
namespace {

/// 热路径失败日志的冷段：`noinline` + 集中构造，避免日志流被内联进
/// 每 chunk 调用的 `MuxStream::Write`，把栈帧从 ~150 B 撑到 ~750 B。
/// @param stream_id 流 id；@param offset 本 chunk 在本次 Write 内的偏移；
/// @param chunk 本 chunk 字节数；@param detail 失败阶段；@param error 错误文本。
GO2CPP_TUNNEL_NOINLINE void LogStreamWriteFailure(std::uint32_t stream_id,
                                             std::size_t offset,
                                             std::size_t chunk,
                                             const char* detail,
                                             const std::string& error) {
    GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.mux"))
        << detail << " stream=" << stream_id << " offset=" << offset
        << " chunk=" << chunk << " err=" << error;
}

/// 帧写失败的冷段日志（连接不可用 / 写超时）。
GO2CPP_TUNNEL_NOINLINE void LogFrameWriteFailure(int type, std::size_t bytes,
                                            const std::string& error) {
    GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
        << "frame write failed type=" << type << " bytes=" << bytes
        << " err=" << error;
}

/// 把 `stream_id` 拼进 CLOSE 载荷。
std::vector<std::uint8_t> MakeClosePayload(std::uint32_t stream_id,
                                           std::uint8_t code) {
    Close close;
    close.stream_id = stream_id;
    close.code = code;
    std::vector<std::uint8_t> payload;
    (void)EncodeClose(close, &payload, nullptr);
    return payload;
}

/// 从 DATA 帧载荷前 4 字节读出 stream_id（小端）；畸形帧返回 0。
std::uint32_t PayloadStreamId(const frame::Frame& frame) {
    if (frame.payload.size() < 4U) {
        return 0;
    }
    return static_cast<std::uint32_t>(frame.payload[0]) |
           (static_cast<std::uint32_t>(frame.payload[1]) << 8U) |
           (static_cast<std::uint32_t>(frame.payload[2]) << 16U) |
           (static_cast<std::uint32_t>(frame.payload[3]) << 24U);
}

/// 小端写 32 位；批量帧头直接落栈缓冲，不经过 `FrameCodec::Encode`。
void StoreU32Le(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value & 0xFFU);
    out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    out[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    out[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

/// @brief 精确读满 `bytes` 字节（不预读），到期返回 false。
/// @param conn [in] 连接；不可为 nullptr
/// @param out [out] 目标缓冲，至少 `bytes` 字节
/// @param bytes [in] 需要读满的字节数
/// @param deadline [in] 绝对截止时间（steady_clock）
/// @return 读满返回 true；超时 / 对端关闭 / 读错误返回 false
/// @details 只用于 `FrameReader::NextExact`：任何按 8 KiB 缓冲的预读都会
///          吞掉 ACK 之后的裸字节流，因此这里每次只请求剩余字节。
bool ReadExactly(TcpConn* conn, std::uint8_t* out, std::size_t bytes,
                 std::chrono::steady_clock::time_point deadline) {
    std::size_t done = 0;
    while (done < bytes) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const int slice =
            static_cast<int>(std::max<std::int64_t>(1, remaining.count()));
        const IoResult result = conn->Read(out + done, bytes - done, slice);
        if (!result.ok()) {
            return false;
        }
        done += result.count;
    }
    return true;
}

}  // namespace

// ============================================================================
// 流 id 分配器 / 会话扩展状态（异步控制帧）
// ============================================================================

namespace {

/// 流 id 上界：`0xFFFFFFFF` 本身是合法 id；「id 空间耗尽」用计数器归零
/// 表示（0 是协议里保留的无效 id），这样不需要额外的 64 位哨兵值。
constexpr std::uint32_t kMaxStreamId = 0xFFFFFFFFU;

/// 全局注册表：按会话地址索引扩展状态；只在 mux.cpp 的编译单元内可见。
std::mutex& AuxRegistryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<const MuxSession*, std::unique_ptr<MuxSessionAux>>&
AuxRegistry() {
    static std::unordered_map<const MuxSession*,
                              std::unique_ptr<MuxSessionAux>>
        registry;
    return registry;
}

}  // namespace

std::uint32_t NextStreamId(std::atomic<std::uint32_t>& next) {
    std::uint32_t current = next.load(std::memory_order_relaxed);
    for (;;) {
        // 0 既表示「尚未开始」，也表示「id 空间耗尽」：分配完 0xFFFFFFFF
        // 后计数器停在 0，此后调用全部返回 0（失败），绝不回绕到 1——
        // 回绕会让新流撞上仍在活跃的旧流或 RAW 流，DATA 被路由到错误的流。
        if (current == 0U) {
            return 0;
        }
        const std::uint32_t following =
            current == kMaxStreamId ? 0U : current + 1U;
        if (next.compare_exchange_weak(current, following,
                                       std::memory_order_relaxed)) {
            return current;
        }
    }
}

void RegisterMuxSessionAux(const MuxSession* session) {
    if (session == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(AuxRegistryMutex());
    AuxRegistry()[session] = std::unique_ptr<MuxSessionAux>(new MuxSessionAux);
}

void UnregisterMuxSessionAux(const MuxSession* session) {
    std::unique_ptr<MuxSessionAux> aux;
    {
        std::lock_guard<std::mutex> lock(AuxRegistryMutex());
        auto& registry = AuxRegistry();
        const auto found = registry.find(session);
        if (found == registry.end()) {
            return;
        }
        aux = std::move(found->second);
        registry.erase(found);
    }
    if (!aux) {
        return;
    }
    // 正常路径下 `Stop()` 已经 join 过发送线程；这里兜底处理「会话从未
    // Start」或异常退出，确保析构不会留下仍在跑、且引用已销毁对象的线程。
    {
        std::lock_guard<std::mutex> lock(aux->mutex);
        aux->stop_requested = true;
    }
    aux->cv.notify_all();
    if (aux->sender.joinable()) {
        if (aux->sender.get_id() == std::this_thread::get_id()) {
            aux->sender.detach();
        } else {
            aux->sender.join();
        }
    }
}

MuxSessionAux* FindMuxSessionAux(const MuxSession* session) {
    if (session == nullptr) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(AuxRegistryMutex());
    const auto& registry = AuxRegistry();
    const auto found = registry.find(session);
    return found == registry.end() ? nullptr : found->second.get();
}

bool QueueControlFrame(MuxSession* session, int frame_type,
                       std::vector<std::uint8_t> payload) {
    if (session == nullptr || !session->alive()) {
        return false;
    }
    MuxSessionAux* aux = FindMuxSessionAux(session);
    if (aux == nullptr) {
        return false;
    }
    // CLOSE 走独立高优先级队列：PONG 满了可以丢，CLOSE 不能丢（丢了只能
    // 等对端 90 s 空闲超时，期间流与 fd 悬挂）。这里用协议枚举的数值 5
    // （FrameType::kClose），不引 protocol.hpp，保持模块内部头独立。
    const bool critical = frame_type == 5;
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(aux->mutex);
        if (aux->stop_requested) {
            return false;
        }
        MuxControlFrame frame;
        frame.type = frame_type;
        frame.payload = std::move(payload);
        if (critical) {
            if (aux->critical.size() >= kMaxCriticalControlFrames) {
                // 极端兜底：CLOSE 队列也满（发送线程长期阻塞，积压 4096
                // 条）。锁外同步发一次也不丢帧。
                overflow = true;
            } else {
                aux->critical.push_back(std::move(frame));
            }
        } else {
            if (aux->control.size() >= kMaxControlFrames) {
                // 普通队列满说明发送线程长时间被写阻塞。PONG 丢一个只是晚
                // 一个心跳周期，不能反压接收线程。
                return false;
            }
            aux->control.push_back(std::move(frame));
        }
    }
    if (overflow) {
        return session->SendPayload(static_cast<FrameType>(frame_type),
                                    payload);
    }
    aux->cv.notify_one();
    return true;
}

void ControlSendLoop(MuxSession* session) {
    if (session == nullptr) {
        return;
    }
    MuxSessionAux* aux = FindMuxSessionAux(session);
    if (aux == nullptr) {
        return;
    }
    for (;;) {
        MuxControlFrame frame;
        {
            std::unique_lock<std::mutex> lock(aux->mutex);
            // 谓词里读 `alive()`（原子变量），避免「会话已关闭但队列还空」
            // 时线程空等到下一个超时。
            aux->cv.wait(lock, [session, aux] {
                return aux->stop_requested || !aux->control.empty() ||
                       !aux->critical.empty() || !session->alive();
            });
            if (aux->stop_requested || !session->alive()) {
                return;
            }
            // CLOSE 绝对优先：普通队列再长，关闭语义也不能排在 PONG 后面。
            std::deque<MuxControlFrame>& source =
                aux->critical.empty() ? aux->control : aux->critical;
            frame = std::move(source.front());
            source.pop_front();
        }
        // 持锁外发：写可能阻塞到 30 s 写超时，但阻塞的只是本线程。
        (void)session->SendPayload(static_cast<FrameType>(frame.type),
                                   frame.payload);
    }
}

// ============================================================================
// FrameReader / WriteFrame
// ============================================================================

FrameReader::FrameReader(TcpConn::Ptr conn, bool with_checksum)
    : m_conn(std::move(conn)),
      m_codec(MakeTunnelFrameSpec(with_checksum)) {}

bool FrameReader::Next(int timeout_ms, frame::Frame* out, std::string* err) {
    if (out == nullptr) {
        return false;
    }
    if (!m_pending.empty()) {
        *out = std::move(m_pending.front());
        m_pending.pop_front();
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    std::vector<std::uint8_t> buffer(8192);
    std::vector<frame::Frame> frames;
    while (frames.empty()) {
        if (std::chrono::steady_clock::now() > deadline) {
            if (err != nullptr) {
                *err = "frame timeout";
            }
            return false;
        }
        const IoResult result = m_conn->Read(buffer.data(), buffer.size(), 500);
        if (result.eof) {
            if (err != nullptr) {
                *err = "connection closed";
            }
            return false;
        }
        if (result.error == ETIMEDOUT) {
            continue;
        }
        if (!result.ok()) {
            if (err != nullptr) {
                *err = "read fail";
            }
            return false;
        }
        std::size_t consumed = 0;
        frame::Error frame_error;
        if (!m_codec.Feed(buffer.data(), result.count, &frames, &consumed,
                          &frame_error)) {
            if (err != nullptr) {
                *err = frame_error.message;
            }
            return false;
        }
    }
    for (std::size_t index = 1; index < frames.size(); ++index) {
        m_pending.push_back(std::move(frames[index]));
    }
    *out = std::move(frames.front());
    return true;
}

bool FrameReader::NextExact(int timeout_ms, frame::Frame* out,
                            std::string* err) {
    if (out == nullptr) {
        return false;
    }
    if (!m_pending.empty()) {
        *out = std::move(m_pending.front());
        m_pending.pop_front();
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    std::uint8_t header[kFrameHeaderBytes] = {};
    if (!ReadExactly(m_conn.get(), header, sizeof(header), deadline)) {
        if (err != nullptr) {
            *err = "frame header timeout";
        }
        return false;
    }
    const std::size_t length = static_cast<std::size_t>(header[8]) |
                               (static_cast<std::size_t>(header[9]) << 8U) |
                               (static_cast<std::size_t>(header[10]) << 16U) |
                               (static_cast<std::size_t>(header[11]) << 24U);
    if (length > kMaxPayload) {
        if (err != nullptr) {
            *err = "frame payload too large";
        }
        return false;
    }
    const std::size_t trailer = m_codec.Spec().HasChecksum() ? 4U : 0U;
    std::vector<std::uint8_t> wire(kFrameHeaderBytes + length + trailer);
    std::memcpy(wire.data(), header, kFrameHeaderBytes);
    if (!ReadExactly(m_conn.get(), wire.data() + kFrameHeaderBytes,
                     length + trailer, deadline)) {
        if (err != nullptr) {
            *err = "frame payload timeout";
        }
        return false;
    }
    frame::FrameCodec codec(MakeTunnelFrameSpec(m_codec.Spec().HasChecksum()));
    std::vector<frame::Frame> frames;
    std::size_t consumed = 0;
    frame::Error frame_error;
    if (!codec.Feed(wire.data(), wire.size(), &frames, &consumed,
                    &frame_error) ||
        frames.size() != 1U) {
        if (err != nullptr) {
            *err = frame_error.message.empty() ? "malformed frame"
                                               : frame_error.message;
        }
        return false;
    }
    *out = std::move(frames.front());
    return true;
}

bool WriteFrame(const TcpConn::Ptr& conn, bool with_checksum, FrameType type,
                const std::vector<std::uint8_t>& payload) {
    if (!conn) {
        return false;
    }
    frame::FrameCodec codec(MakeTunnelFrameSpec(with_checksum));
    frame::Frame frame;
    frame.type = static_cast<std::uint8_t>(type);
    frame.flags = 0;
    frame.payload = payload;
    std::vector<std::uint8_t> wire;
    frame::Error frame_error;
    if (!codec.Encode(frame, &wire, &frame_error)) {
        return false;
    }
    return conn->WriteAll(wire.data(), wire.size(), 5000, nullptr);
}

// ============================================================================
// StreamWake
// ============================================================================

std::shared_ptr<StreamWake> StreamWake::Create() {
#if defined(_WIN32)
    // WSAPoll 只能 poll socket（CreateEvent 不可 poll）：Windows 退回轮询。
    return nullptr;
#else
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (fd < 0) {
        return nullptr;
    }
    return std::shared_ptr<StreamWake>(new StreamWake(fd));
#endif
}

StreamWake::~StreamWake() {
#if !defined(_WIN32)
    if (m_fd >= 0) {
        (void)::close(m_fd);
    }
#endif
}

void StreamWake::Wake() noexcept {
#if !defined(_WIN32)
    if (m_fd < 0) {
        return;
    }
    const std::uint64_t one = 1;
    // EAGAIN = 计数已满（等待者必然可被唤醒）；其余错误（EBADF 等）不可能
    // 出现：fd 由本对象独占并在析构中关闭。
    const ssize_t written = ::write(m_fd, &one, sizeof(one));
    (void)written;
#endif
}

void StreamWake::Drain() noexcept {
#if !defined(_WIN32)
    if (m_fd < 0) {
        return;
    }
    std::uint64_t value = 0;
    // 非阻塞：读到 EAGAIN 为止（计数信号最多 8 字节，一次即可清空）。
    while (::read(m_fd, &value, sizeof(value)) ==
           static_cast<ssize_t>(sizeof(value))) {
    }
#endif
}

// ============================================================================
// MuxStream
// ============================================================================

MuxStream::MuxStream(std::weak_ptr<MuxSession> session, std::uint32_t id,
                     std::size_t queue_cap)
    : m_session(std::move(session)), m_id(id), m_queue_cap(queue_cap) {}

MuxStream::~MuxStream() {
    // 剩余队列字节只能在这里从会话水位扣除：`Close()` / `MarkPeerClosed()`
    // 之后读线程仍要排空队列（§8.2 #3），提前扣会让水位失真、把「已被
    // 杀死但内存还在」的流从账面上抹掉，会话级上限随之失效。
    std::size_t remaining = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        remaining = m_queued_bytes;
    }
    if (remaining != 0) {
        if (const MuxSession::Ptr session = m_session.lock()) {
            session->SubQueuedBytes(remaining);
        }
    }
}

streams::ReadResult MuxStream::Read(char* data, std::size_t size) {
    if (size == 0) {
        return {0, nullptr};
    }
    std::unique_lock<std::mutex> lock(m_mutex);
    m_cv.wait(lock, [this] {
        return !m_queue.empty() || m_closed.load(std::memory_order_acquire) ||
               m_eof.load(std::memory_order_acquire) ||
               m_peer_write_closed.load(std::memory_order_acquire);
    });
    // 先排空队列，再判 EOF：本地 `Close()` 置位时队列里可能还有已接收
    // 的数据，此前先判 `m_closed` 会把最后一段响应直接丢掉（§8.2 #3）。
    // 队列排空后才返回 EOF，读线程随即退出。
    if (m_queue.empty()) {
        return {0, streams::IoEof()};
    }
    // 批量取：一次锁内把多个队列元素拼进调用方缓冲（最多 size 字节），
    // 减少「每 64 KiB 帧一次加锁 + 一次唤醒」。改前每次 Read 只取一个元素，
    // RelayPipe 的 256 KiB 读缓冲要拆 4 次 Read、4 次条件变量等待。
    std::size_t copied = 0;
    while (copied < size && !m_queue.empty()) {
        std::vector<std::uint8_t>& front = m_queue.front();
        const std::size_t take = std::min(size - copied, front.size());
        std::memcpy(data + copied, front.data(), take);
        copied += take;
        if (take == front.size()) {
            m_queued_bytes -= front.size();
            m_queue.pop_front();
        } else {
            front.erase(front.begin(),
                        front.begin() + static_cast<std::ptrdiff_t>(take));
            m_queued_bytes -= take;
        }
    }
    lock.unlock();
    // 消费即释放会话级 credit：`DATA` 准入与 `OPEN` 准入都按该水位判定。
    if (copied != 0) {
        if (const MuxSession::Ptr session = m_session.lock()) {
            session->SubQueuedBytes(copied);
        }
    }
    return {copied, nullptr};
}

streams::WriteResult MuxStream::Write(const char* data, std::size_t size) {
    if (size == 0) {
        return {0, nullptr};
    }
    if (m_closed.load(std::memory_order_acquire) ||
        m_write_closed.load(std::memory_order_acquire)) {
        return {0, NewError("tunnel: stream write closed")};
    }
    // 对端写半关闭（CLOSE(kWriteShutdown)）不影响本端继续回写。
    if (m_eof.load(std::memory_order_acquire)) {
        return {0, NewError("tunnel: stream closed")};
    }
    const MuxSession::Ptr session = m_session.lock();
    if (!session) {
        return {0, NewError("tunnel: session gone")};
    }
    // 合并写：整段数据切成 DATA 帧后由一次 writev 提交；帧头落栈缓冲，
    // body 直接进 iovec（零拷贝）。改前这里是逐 chunk 的 Encode + send，
    // 每次 RelayPipe 的 32 KiB chunk 各付一次 syscall 与一次发送锁。
    if (!session->SendData(m_id, data, size)) {
        LogStreamWriteFailure(m_id, 0, size, "DATA send failed", std::string());
        return {0, NewError("tunnel: send failed")};
    }
    m_bytes_out.fetch_add(size, std::memory_order_relaxed);
    return {size, nullptr};
}

ErrorPtr MuxStream::Close() {
    return CloseWithCode(static_cast<std::uint8_t>(CloseCode::kNormal));
}

ErrorPtr MuxStream::CloseWithCode(std::uint8_t code) {
    std::shared_ptr<StreamWake> wake;
    {
        // 必须持 `m_mutex` 置位并唤醒：`Read` 在锁内检查谓词后进入等待，
        // 若在锁外 notify，会撞上「谓词已判 false、线程尚未挂上 futex」的
        // 窗口，唤醒直接丢失，读线程永久阻塞——RelayPipe 的 Join 随之卡死
        // （TSan 报 Direction 线程 finished-but-not-joined）。
        std::lock_guard<std::mutex> lock(m_mutex);
        bool expected = false;
        if (!m_closed.compare_exchange_strong(expected, true,
                                              std::memory_order_acq_rel)) {
            return nullptr;
        }
        wake = m_wake;
        m_cv.notify_all();
    }
    if (wake) {
        wake->Wake();
    }
    // 锁外再做关闭动作：CLOSE 走会话的控制帧队列（非阻塞），不再占着流锁
    // 等最长 30 s 的写超时。此前数据帧已由 `Write` 同步写完，队列与数据帧
    // 共用同一把发送锁，因此 CLOSE 不会超车到数据前面（响应不会被截断）。
    const MuxSession::Ptr session = m_session.lock();
    if (session) {
        (void)QueueControlFrame(session.get(),
                                static_cast<int>(FrameType::kClose),
                                MakeClosePayload(m_id, code));
        session->RemoveStream(m_id);
    }
    return nullptr;
}

bool MuxStream::ShutdownWrite() {
    if (m_closed.load(std::memory_order_acquire)) {
        return true;  // 已完全关闭：写方向本就关了，幂等。
    }
    bool expected = false;
    if (!m_write_closed.compare_exchange_strong(expected, true,
                                                 std::memory_order_acq_rel)) {
        return true;  // 幂等。
    }
    const MuxSession::Ptr session = m_session.lock();
    if (!session) {
        return false;
    }
    // 不置 m_closed、不 RemoveStream、不唤醒读线程：写方向关闭后读方向
    // 仍要工作；对端收到 CLOSE(kWriteShutdown) 后仍可回写数据。
    if (!QueueControlFrame(
            session.get(), static_cast<int>(FrameType::kClose),
            MakeClosePayload(
                m_id, static_cast<std::uint8_t>(CloseCode::kWriteShutdown)))) {
        // 返回值只表达「FIN 是否发出」；失败原因进日志（基类契约不允许
        // 把 ErrorPtr 带回调用方）。
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
            << "write-shutdown CLOSE enqueue failed stream=" << m_id;
        return false;
    }
    return true;
}

bool MuxStream::PushData(const std::uint8_t* data, std::size_t length,
                         bool notify) {
    if (length == 0) {
        return true;
    }
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_closed.load(std::memory_order_acquire) ||
        m_eof.load(std::memory_order_acquire) ||
        m_peer_write_closed.load(std::memory_order_acquire)) {
        return true;  // 已停止接收（含对端写半关闭后的越界 DATA）。
    }
    if (m_queued_bytes + length > m_queue_cap) {
        return false;
    }
    m_queue.emplace_back(data, data + length);
    m_queued_bytes += length;
    // 会话级水位：入队即计账（`Read` 消费与析构时扣减）。
    if (const MuxSession::Ptr session = m_session.lock()) {
        session->AddQueuedBytes(length);
    }
    // 统计与 `notify` 无关：批量投递时非末帧也真实入队（此前漏计，导致
    // `bytes_in()` 只是「被唤醒批次」的字节数，与 `bytes_out()` 不可比）。
    m_bytes_in.fetch_add(length, std::memory_order_relaxed);
    // 锁内拷贝唤醒信号：解除关联（SetWake(nullptr)）同样持 `m_mutex`，
    // 因此这里拿到的一定是「已安装且仍存活」的副本；锁外只做一次非阻塞
    // eventfd 写，不把等待者的锁序卷进来。
    const std::shared_ptr<StreamWake> wake = m_wake;
    lock.unlock();
    if (!notify) {
        return true;
    }
    m_cv.notify_one();
    if (wake) {
        wake->Wake();
    }
    return true;
}

void MuxStream::SetWake(const std::shared_ptr<StreamWake>& wake) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_wake = wake;
}

void MuxStream::MarkPeerClosed(std::uint8_t code, const char* /*reason*/) {
    // 同 `Close()`：持锁置位 + 唤醒，避免与 `Read` 的谓词检查交错时丢唤醒。
    std::shared_ptr<StreamWake> wake;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_peer_close_code.store(code, std::memory_order_relaxed);
        m_eof.store(true, std::memory_order_release);
        wake = m_wake;
        m_cv.notify_all();
    }
    // 协程读者也必须在 EOF 时被唤醒，否则只能等 `kWaitMs` 兜底超时。
    if (wake) {
        wake->Wake();
    }
}

void MuxStream::MarkPeerClosed(const char* reason) {
    MarkPeerClosed(kNoCloseCode, reason);
}

void MuxStream::MarkPeerWriteClosed(const char* /*reason*/) {
    std::shared_ptr<StreamWake> wake;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_peer_close_code.store(
            static_cast<std::uint8_t>(CloseCode::kWriteShutdown),
            std::memory_order_relaxed);
        m_peer_write_closed.store(true, std::memory_order_release);
        wake = m_wake;
        m_cv.notify_all();
    }
    // 写半关闭：读方向排空队列后要返回 EOF，必须唤醒协程读者。
    if (wake) {
        wake->Wake();
    }
}

// ============================================================================
// MuxSession
// ============================================================================

MuxSession::MuxSession(TcpConn::Ptr conn, MuxConfig config)
    : m_conn(std::move(conn)), m_config(config) {
    m_encoder.reset(
        new frame::FrameCodec(MakeTunnelFrameSpec(m_config.with_checksum)));
    // 公共头不能为「异步控制帧」加成员，扩展状态按会话地址登记在这里。
    RegisterMuxSessionAux(this);
}

MuxSession::~MuxSession() {
    // 先收掉三条线程（接收 / 心跳 / 控制发送），再注销扩展状态。
    Stop();
    UnregisterMuxSessionAux(this);
}

MuxSession::Ptr MuxSession::Create(TcpConn::Ptr conn, MuxConfig config) {
    if (!conn) {
        return nullptr;
    }
    return Ptr(new MuxSession(std::move(conn), config));
}

bool MuxSession::Start(OnOpen on_open, ErrorPtr* err) {
    bool expected = false;
    if (!m_started.compare_exchange_strong(expected, true,
                                           std::memory_order_acq_rel)) {
        if (err != nullptr) {
            *err = NewError("tunnel: mux already started");
        }
        return false;
    }
    if (!m_conn) {
        if (err != nullptr) {
            *err = NewError("tunnel: mux null connection");
        }
        m_alive.store(false, std::memory_order_release);
        return false;
    }
    m_on_open = std::move(on_open);
    m_last_rx_ms.store(NowMs(), std::memory_order_relaxed);
    MuxSessionAux* aux = FindMuxSessionAux(this);
    if (aux == nullptr) {
        if (err != nullptr) {
            *err = NewError("tunnel: mux state not registered");
        }
        m_alive.store(false, std::memory_order_release);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(aux->mutex);
        aux->stop_requested = false;
    }
    try {
        m_receive_thread = std::thread([this] { ReceiveLoop(); });
        m_heartbeat_thread = std::thread([this] { HeartbeatLoop(); });
        // 第三条线程：接收线程只把 PONG/CLOSE 入队，真正写 socket 的是它。
        // 对端不读时阻塞在此线程，读循环继续跑（任务 1 的核心修复）。
        aux->sender = std::thread([this] { ControlSendLoop(this); });
    } catch (const std::exception& error) {
        if (err != nullptr) {
            *err = NewError(std::string("tunnel: start thread: ") + error.what());
        }
        Shutdown("start thread failed");
        Stop();
        return false;
    }
    return true;
}

bool MuxSession::WaitHelloAck(int timeout_ms, HelloAck* ack) {
    std::unique_lock<std::mutex> lock(m_ack_mutex);
    const bool ready = m_ack_cv.wait_for(
        lock, std::chrono::milliseconds(std::max(0, timeout_ms)), [this] {
            return m_ack_received || !alive();
        });
    if (!ready || !m_ack_received) {
        return false;
    }
    if (ack != nullptr) {
        *ack = m_hello_ack;
    }
    // 收到应答即返回 true：拒绝（status != kOk）也是有效应答，由调用方决定
    // 是否 fatal。旧实现把「拒绝」和「超时/断链」都塞进 false，使 client 的
    // 拒绝判定永远不可达（P1-01 的根因）。
    return true;
}

MuxStream::Ptr MuxSession::OpenStream(const std::string& peer_ip,
                                      std::uint16_t peer_port) {
    if (!alive() || draining()) {
        return nullptr;  // GOAWAY 之后不再开新流（drain 语义）
    }
    const std::uint32_t id = NextStreamId(m_next_id);
    if (id == 0) {
        // id 空间耗尽（约 42.9 亿条流）：不回绕，直接失败让上层换会话。
        return nullptr;
    }
    MuxStream::Ptr stream(new MuxStream(weak_from_this(), id,
                                        m_config.recv_queue_cap));
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        // 分配器单调递增，正常不会撞已有流；这里做防御性检查，避免表被
        // 污染时静默覆盖一条活跃流（那会把两条请求的数据混在一起）。
        if (!m_streams.emplace(id, stream).second) {
            return nullptr;
        }
    }
    m_streams_total.fetch_add(1, std::memory_order_relaxed);

    Open open;
    open.stream_id = id;
    open.peer_ip = peer_ip;
    open.peer_port = peer_port;
    std::vector<std::uint8_t> payload;
    ErrorPtr encode_error;
    if (!EncodeOpen(open, &payload, &encode_error) ||
        !SendPayload(FrameType::kOpen, payload)) {
        FailStream(id, "open send failed");
        return nullptr;
    }
    return stream;
}

std::uint32_t MuxSession::AllocateStreamId() {
    if (!alive() || draining()) {
        return 0;
    }
    // 与 `OpenStream` 共用同一个单调计数器：mux 流与 per-stream RAW 流的
    // id 出自同一空间，所以同一会话内不会重复；耗尽后返回 0 而不是回绕。
    return NextStreamId(m_next_id);
}

bool MuxSession::SendOpenRaw(std::uint32_t stream_id,
                             const std::string& peer_ip,
                             std::uint16_t peer_port) {
    if (stream_id == 0 || !alive() || draining()) {
        return false;
    }
    Open open;
    open.stream_id = stream_id;
    open.peer_ip = peer_ip;
    open.peer_port = peer_port;
    std::vector<std::uint8_t> payload;
    ErrorPtr encode_error;
    if (!EncodeOpen(open, &payload, &encode_error)) {
        return false;
    }
    return SendPayload(FrameType::kOpenRaw, payload);
}

TcpConn::Ptr MuxSession::DetachConn() {
    std::lock_guard<std::mutex> lock(m_conn_mutex);
    TcpConn::Ptr conn = m_conn;
    m_conn.reset();
    return conn;
}

bool MuxSession::SendPayload(FrameType type,
                             const std::vector<std::uint8_t>& payload) {
    if (!alive()) {
        return false;
    }
    frame::Frame frame;
    frame.type = static_cast<std::uint8_t>(type);
    frame.flags = 0;
    frame.payload = payload;
    std::vector<std::uint8_t> wire;
    frame::Error frame_error;
    std::lock_guard<std::mutex> lock(m_send_mutex);
    // 取到发送锁后再次确认会话存活：等锁期间 `Stop()` 可能已经完成，这里
    // 立即失败返回，不进入最长 30 s 的 `WriteAll`（writer 因而可被 join）。
    if (!alive()) {
        return false;
    }
    // `m_conn` 由 `m_conn_mutex` 保护（`DetachConn` 会并发清空它）：持锁取一份
    // 快照，既消除数据竞争，也保证 WriteAll 期间连接不会被摘走。
    TcpConn::Ptr conn;
    {
        std::lock_guard<std::mutex> conn_lock(m_conn_mutex);
        conn = m_conn;
    }
    if (!conn) {
        return false;
    }
    if (!m_encoder || !m_encoder->Encode(frame, &wire, &frame_error)) {
        return false;
    }
    std::string write_error;
    if (!conn->WriteAll(wire.data(), wire.size(), 30000, &write_error)) {
        LogFrameWriteFailure(static_cast<int>(type), wire.size(), write_error);
        return false;
    }
    m_bytes_out.fetch_add(wire.size(), std::memory_order_relaxed);
    return true;
}

bool MuxSession::SendData(std::uint32_t stream_id, const char* data,
                           std::size_t size) {
    if (size == 0) {
        return true;
    }
    if (data == nullptr || !alive()) {
        return false;
    }
    // 流必须仍在本会话流表中：`Close()`/`FailStream()` 会先置本地状态再
    // 删表，上层也可能在流移除后继续持有指针写入。此前不查表，DATA 发
    // 出去在对端被「未知 stream_id」静默丢弃，调用方却收到成功（§8.2 #5）。
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        if (m_streams.find(stream_id) == m_streams.end()) {
            return false;
        }
    }
    // 启用帧尾 CRC 时无法用 iovec 直写（校验和覆盖帧头 + 载荷），
    // 回退到逐帧 Encode + SendPayload；默认配置走批量路径。
    if (m_config.with_checksum) {
        std::vector<std::uint8_t> payload;
        std::size_t offset = 0;
        while (offset < size) {
            const std::size_t chunk = std::min(size - offset, kMaxDataChunk);
            ErrorPtr encode_error;
            if (!EncodeData(stream_id,
                            reinterpret_cast<const std::uint8_t*>(data) + offset,
                            chunk, &payload, &encode_error) ||
                !SendPayload(FrameType::kData, payload)) {
                LogStreamWriteFailure(stream_id, offset, chunk,
                                      "DATA encode/send failed", std::string());
                return false;
            }
            offset += chunk;
        }
        return true;
    }

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data);
    // 帧头（12 B）+ stream_id（4 B）拼在一条栈缓冲里，body 直接引用入参，
    // 因此整个批量发送只有一次 writev、零中间拷贝。
    std::uint8_t headers[kMaxSendBatchFrames][kFrameHeaderBytes + 4U];
    struct iovec vectors[kMaxSendBatchFrames * 2U];
    std::size_t offset = 0;
    std::lock_guard<std::mutex> lock(m_send_mutex);
    while (offset < size) {
        // 每批重新取连接快照：`DetachConn` 摘走连接后必须立刻停止写入。
        TcpConn::Ptr conn;
        {
            std::lock_guard<std::mutex> conn_lock(m_conn_mutex);
            conn = m_conn;
        }
        if (!alive() || !conn) {
            return false;
        }
        std::size_t frames = 0;
        std::size_t cursor = offset;
        std::size_t batch_bytes = 0;
        while (frames < kMaxSendBatchFrames && cursor < size) {
            const std::size_t chunk = std::min(size - cursor, kMaxDataChunk);
            std::uint8_t* const header = headers[frames];
            std::memcpy(header, kFrameMagic, 4U);
            header[4] = static_cast<std::uint8_t>(kProtocolVersion);
            header[5] = static_cast<std::uint8_t>(FrameType::kData);
            header[6] = 0;
            header[7] = 0;
            const std::uint32_t body_length =
                static_cast<std::uint32_t>(chunk) + 4U;
            StoreU32Le(header + 8U, body_length);
            StoreU32Le(header + kFrameHeaderBytes, stream_id);
            vectors[frames * 2U].iov_base = header;
            vectors[frames * 2U].iov_len = kFrameHeaderBytes + 4U;
            vectors[frames * 2U + 1U].iov_base =
                const_cast<std::uint8_t*>(bytes + cursor);
            vectors[frames * 2U + 1U].iov_len = chunk;
            cursor += chunk;
            batch_bytes += kFrameHeaderBytes + 4U + chunk;
            ++frames;
        }
        std::string write_error;
        if (!conn->WriteV(vectors, static_cast<int>(frames * 2U), 30000,
                            &write_error)) {
            LogFrameWriteFailure(static_cast<int>(FrameType::kData), batch_bytes,
                                 write_error);
            return false;
        }
        m_bytes_out.fetch_add(batch_bytes, std::memory_order_relaxed);
        offset = cursor;
    }
    return true;
}

bool MuxSession::SendGoAway(std::uint8_t reason,
                            std::uint32_t retry_after_ms) {
    if (!alive()) {
        return false;
    }
    m_draining.store(true, std::memory_order_release);
    GoAway goaway;
    goaway.reason = reason;
    goaway.retry_after_ms = retry_after_ms;
    std::vector<std::uint8_t> payload;
    if (!EncodeGoAway(goaway, &payload, nullptr)) {
        return false;
    }
    return SendPayload(FrameType::kGoAway, payload);
}

void MuxSession::Shutdown(const char* reason) {
    if (!m_alive.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    (void)reason;
    TcpConn::Ptr conn;
    {
        std::lock_guard<std::mutex> lock(m_conn_mutex);
        conn = m_conn;
    }
    if (conn) {
        conn->Shutdown();
    }
    MarkAllStreamsClosed(reason);
    // 控制发送线程可能正卡在写超时里：上面的 `shutdown(2)` 已打断 socket
    // 写，这里再唤醒一次，让它看到 `alive() == false` 立刻退出。
    if (MuxSessionAux* aux = FindMuxSessionAux(this)) {
        aux->cv.notify_all();
    }
    m_ack_cv.notify_all();
    m_closed_cv.notify_all();
}

void MuxSession::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_stop_mutex);
        if (m_stopped) {
            return;
        }
        m_stopped = true;
    }
    Shutdown("session stopped");
    const auto self = std::this_thread::get_id();
    if (m_receive_thread.joinable()) {
        if (m_receive_thread.get_id() == self) {
            m_receive_thread.detach();
        } else {
            m_receive_thread.join();
        }
    }
    if (m_heartbeat_thread.joinable()) {
        if (m_heartbeat_thread.get_id() == self) {
            m_heartbeat_thread.detach();
        } else {
            m_heartbeat_thread.join();
        }
    }
    // 最后收控制发送线程：`Shutdown()` 已 shutdown 连接，阻塞中的写会立刻
    // 失败返回，因此这里的 join 不会被 30 s 写超时拖住。
    if (MuxSessionAux* aux = FindMuxSessionAux(this)) {
        {
            std::lock_guard<std::mutex> lock(aux->mutex);
            aux->stop_requested = true;
            aux->control.clear();
        }
        aux->cv.notify_all();
        if (aux->sender.joinable()) {
            if (aux->sender.get_id() == self) {
                aux->sender.detach();
            } else {
                aux->sender.join();
            }
        }
    }
}

std::size_t MuxSession::streams_active() const {
    std::lock_guard<std::mutex> lock(m_streams_mutex);
    return m_streams.size();
}

HelloAck MuxSession::hello_ack() const {
    std::lock_guard<std::mutex> lock(m_ack_mutex);
    return m_hello_ack;
}

void MuxSession::RemoveStream(std::uint32_t id) {
    std::lock_guard<std::mutex> lock(m_streams_mutex);
    m_streams.erase(id);
}

void MuxSession::FailStream(std::uint32_t id, const char* reason) {
    MuxStream::Ptr stream;
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        const auto found = m_streams.find(id);
        if (found == m_streams.end()) {
            return;
        }
        stream = found->second;
        m_streams.erase(found);
    }
    stream->MarkPeerClosed(reason);
    // 队列溢出发生在接收线程里：CLOSE 必须入队异步发，否则一条慢流会在
    // 这里把整条控制连接的读循环卡住（见文件头「接收线程永不阻塞」）。
    (void)QueueControlFrame(this, static_cast<int>(FrameType::kClose),
                            MakeClosePayload(id, 1));
}

void MuxSession::MarkAllStreamsClosed(const char* reason) {
    std::vector<MuxStream::Ptr> streams;
    {
        std::lock_guard<std::mutex> lock(m_streams_mutex);
        streams.reserve(m_streams.size());
        for (const auto& entry : m_streams) {
            streams.push_back(entry.second);
        }
        m_streams.clear();
    }
    for (const MuxStream::Ptr& stream : streams) {
        stream->MarkPeerClosed(reason);
    }
}

void MuxSession::Dispatch(const frame::Frame& frame, bool notify_data) {
    switch (static_cast<FrameType>(frame.type)) {
        case FrameType::kHelloAck: {
            HelloAck ack;
            if (!DecodeHelloAck(frame.payload.data(), frame.payload.size(), &ack,
                                nullptr)) {
                Shutdown("malformed HELLO_ACK");
                return;
            }
            {
                std::lock_guard<std::mutex> lock(m_ack_mutex);
                m_hello_ack = ack;
                m_ack_received = true;
            }
            m_ack_cv.notify_all();
            if (ack.status != Status::kOk) {
                Shutdown("HELLO rejected");
            }
            return;
        }
        case FrameType::kOpen: {
            Open open;
            if (!DecodeOpen(frame.payload.data(), frame.payload.size(), &open,
                            nullptr)) {
                Shutdown("malformed OPEN");
                return;
            }
            if (!alive()) {
                return;
            }
            // 会话级排队上限（§8.3 #8）：已排队字节到顶时拒绝新 OPEN，
            // 回 CLOSE(code=1)、不建流、不回调。准入判定与插表分开做：
            // 与消费并发时最坏短暂多接受一条流，不影响「内存有界」——
            // 每流仍有 recv_queue_cap，DATA 路径还有下面那道总闸。
            if (m_config.session_queue_cap != 0 &&
                m_queued_total.load(std::memory_order_relaxed) >=
                    m_config.session_queue_cap) {
                m_opens_rejected.fetch_add(1, std::memory_order_relaxed);
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                    << "session queue cap reached stream=" << open.stream_id
                    << " queued="
                    << m_queued_total.load(std::memory_order_relaxed)
                    << " cap=" << m_config.session_queue_cap;
                (void)QueueControlFrame(
                    this, static_cast<int>(FrameType::kClose),
                    MakeClosePayload(open.stream_id, 1));
                return;
            }
            MuxStream::Ptr stream(new MuxStream(weak_from_this(), open.stream_id,
                                                m_config.recv_queue_cap));
            bool over_limit = false;
            bool duplicate = false;
            {
                std::lock_guard<std::mutex> lock(m_streams_mutex);
                // 会话内流数硬上限：限流此前只在服务端 HTTP 入口，直接嵌入
                // MuxSession 的调用方可被对端无限开流，每流 8 MiB 队列 →
                // 内存耗尽（§8.3 #9）。判定与插入必须在同一把锁内。
                if (m_config.max_streams != 0 &&
                    m_streams.size() >= m_config.max_streams) {
                    over_limit = true;
                } else if (!m_streams.emplace(open.stream_id, stream).second) {
                    // 对端重复使用同一 stream_id：会话内 id 必须唯一，否则
                    // 后到的 DATA 会被路由到错误的流，两条请求的数据互相
                    // 串写。不建流、不回调，直接忽略这条 OPEN。
                    duplicate = true;
                }
            }
            if (over_limit) {
                // 回 CLOSE(code=1) 让对端收尾；不建流、不回调。
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                    << "stream limit reached stream=" << open.stream_id
                    << " limit=" << m_config.max_streams;
                (void)QueueControlFrame(this,
                                        static_cast<int>(FrameType::kClose),
                                        MakeClosePayload(open.stream_id, 1));
                return;
            }
            if (duplicate) {
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                    << "duplicate OPEN stream=" << open.stream_id;
                return;
            }
            m_streams_total.fetch_add(1, std::memory_order_relaxed);
            if (m_on_open) {
                m_on_open(stream);
            } else {
                FailStream(open.stream_id, "no open handler");
            }
            return;
        }
        case FrameType::kOpenRaw: {
            Open open;
            if (!DecodeOpen(frame.payload.data(), frame.payload.size(),
                            &open, nullptr) ||
                open.stream_id == 0) {
                Shutdown("malformed OPEN_RAW");
                return;
            }
            if (!alive()) {
                return;
            }
            if (!m_on_raw_open) {
                Shutdown("no raw open handler");
                return;
            }
            m_on_raw_open(open.stream_id, open.peer_ip);
            return;
        }
        case FrameType::kRawBind:
            // 只有服务端会解析 RAW_BIND（数据连接握手阶段同步读）；
            // 会话层收到它说明对端错发，静默丢弃，不断连接。
            return;
        case FrameType::kData: {
            DataFrame data;
            if (!DecodeData(frame.payload.data(), frame.payload.size(), &data,
                            nullptr)) {
                Shutdown("malformed DATA");
                return;
            }
            MuxStream::Ptr stream;
            {
                std::lock_guard<std::mutex> lock(m_streams_mutex);
                const auto found = m_streams.find(data.stream_id);
                if (found != m_streams.end()) {
                    stream = found->second;
                }
            }
            if (!stream) {
                // 流已被本端关闭：晚到的数据直接丢弃，不必断开连接。
                return;
            }
            // 会话级入站排队上限：本帧会让总排队越过硬上限时关闭该流并
            // 丢弃本帧。阈值含本帧长度，所以总量最多等于上限（不会「先
            // 超再杀」）；被杀的流其已排队字节仍计入，直到读线程排空或
            // 流析构——账面因此不会低估真实内存。
            if (m_config.session_queue_cap != 0 &&
                m_queued_total.load(std::memory_order_relaxed) + data.length >
                    m_config.session_queue_cap) {
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                    << "session queue cap exceeded stream=" << data.stream_id
                    << " queued="
                    << m_queued_total.load(std::memory_order_relaxed)
                    << " frame=" << data.length
                    << " cap=" << m_config.session_queue_cap;
                FailStream(data.stream_id, "session queue cap");
                return;
            }
            if (!stream->PushData(data.body, data.length, notify_data)) {
                GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                    << "recv queue overflow stream=" << data.stream_id
                    << " bytes=" << data.length;
                FailStream(data.stream_id, "recv queue overflow");
            }
            return;
        }
        case FrameType::kClose: {
            Close close;
            if (!DecodeClose(frame.payload.data(), frame.payload.size(), &close,
                             nullptr)) {
                Shutdown("malformed CLOSE");
                return;
            }
            const bool write_shutdown =
                close.code == static_cast<std::uint8_t>(CloseCode::kWriteShutdown);
            MuxStream::Ptr stream;
            {
                std::lock_guard<std::mutex> lock(m_streams_mutex);
                const auto found = m_streams.find(close.stream_id);
                if (found == m_streams.end()) {
                    return;  // 本端已关闭：晚到的 CLOSE 忽略。
                }
                stream = found->second;
                if (!write_shutdown) {
                    m_streams.erase(found);
                }
                // 半关闭**保留**流表项：本端仍要回写，不能删。
            }
            if (write_shutdown) {
                stream->MarkPeerWriteClosed("peer write shutdown");
            } else {
                stream->MarkPeerClosed(close.code, "peer close");
            }
            return;
        }
        case FrameType::kPing: {
            // 原样回 PONG：nonce 不解释，只用于对端配对。这里**必须**入队
            // 异步发：同步 `SendPayload` 撞上「对端不读」时会把接收线程卡在
            // 写超时上（最长 30 s），同会话所有流一起停摆。
            (void)QueueControlFrame(this, static_cast<int>(FrameType::kPong),
                                    frame.payload);
            return;
        }
        case FrameType::kPong:
            return;
        case FrameType::kGoAway: {
            GoAway goaway;
            if (!DecodeGoAway(frame.payload.data(), frame.payload.size(),
                              &goaway, nullptr)) {
                Shutdown("malformed GOAWAY");
                return;
            }
            // 对端要走了：停止开新流，但让在途流继续跑完（drain）。
            m_draining.store(true, std::memory_order_release);
            return;
        }
        case FrameType::kHello:
        case FrameType::kChallenge:
        case FrameType::kAuth:
            Shutdown("unexpected handshake frame on established session");
            return;
    }
    Shutdown("unknown frame type");
}

void MuxSession::ReceiveLoop() {
    frame::FrameCodec codec(MakeTunnelFrameSpec(m_config.with_checksum));
    // 一次 recv 尽量多拿整帧：512 KiB = 2 x 256 KiB 帧，减少 recv 次数与
    // 「半帧留在 FrameCodec 里」的续接开销。
    std::vector<std::uint8_t> buffer(512U * 1024U);
    std::vector<frame::Frame> frames;
    while (alive()) {
        const IoResult result = m_conn->Read(
            buffer.data(), buffer.size(), std::max(1, m_config.read_slice_ms));
        if (result.eof) {
            break;
        }
        if (result.error == ETIMEDOUT) {
            continue;  // 空闲由心跳线程判定，这里只是分片等待
        }
        if (!result.ok()) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                << "control read failed errno=" << result.error;
            break;
        }
        m_last_rx_ms.store(NowMs(), std::memory_order_relaxed);
        m_bytes_in.fetch_add(result.count, std::memory_order_relaxed);
        std::size_t consumed = 0;
        frame::Error frame_error;
        frames.clear();
        if (!codec.Feed(buffer.data(), result.count, &frames, &consumed,
                        &frame_error)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel.mux"))
                << "frame decode failed bytes=" << result.count
                << " err=" << frame_error.message;
            break;  // 帧边界不可信，整条连接作废
        }
        // 同一条流的连续 DATA 帧只对最后一帧唤醒读线程：一次 recv 常含
        // 多帧（512 KiB 缓冲），改前每帧一次 futex 唤醒。
        for (std::size_t index = 0; index < frames.size(); ++index) {
            bool notify = true;
            if (static_cast<FrameType>(frames[index].type) == FrameType::kData &&
                index + 1 < frames.size() &&
                static_cast<FrameType>(frames[index + 1].type) ==
                    FrameType::kData) {
                notify = PayloadStreamId(frames[index]) !=
                         PayloadStreamId(frames[index + 1]);
            }
            Dispatch(frames[index], notify);
            if (!alive()) {
                break;
            }
        }
    }
    Shutdown("receive loop ended");
}

void MuxSession::HeartbeatLoop() {
    const int interval = std::max(1000, m_config.ping_interval_ms);
    while (alive()) {
        {
            std::unique_lock<std::mutex> lock(m_closed_mutex);
            m_closed_cv.wait_for(lock, std::chrono::milliseconds(interval),
                                 [this] { return !alive(); });
        }
        if (!alive()) {
            break;
        }
        const std::int64_t now = NowMs();
        const std::int64_t last =
            m_last_rx_ms.load(std::memory_order_relaxed);
        if (last != 0 && m_config.idle_timeout_ms > 0 &&
            now - last > m_config.idle_timeout_ms) {
            Shutdown("heartbeat timeout");
            break;
        }
        const std::uint64_t nonce = m_ping_nonce.fetch_add(1);
        (void)SendPayload(FrameType::kPing, EncodeNonce(nonce));
    }
}

std::int64_t MuxSession::NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace tunnel
}  // namespace go2cpp
