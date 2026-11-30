/**
 * @file stream_table.cpp
 * @brief 流表实现：状态机、两级窗口、依赖树 WFQ 调度。
 *
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "go2cpp/app/stream_table.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>

namespace go2cpp::app {
namespace {

constexpr std::int64_t kMaxWindow = 0x7fffffff;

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

}  // namespace

const char* StreamStateName(StreamState state) noexcept {
    switch (state) {
        case StreamState::kIdle:
            return "idle";
        case StreamState::kOpen:
            return "open";
        case StreamState::kHalfClosedLocal:
            return "half_closed_local";
        case StreamState::kHalfClosedRemote:
            return "half_closed_remote";
        case StreamState::kClosed:
            return "closed";
    }
    return "unknown";
}

const char* StreamTableStateName(StreamState state) noexcept {
    return StreamStateName(state);
}

const char* StreamKindName(StreamKind kind) noexcept {
    switch (kind) {
        case StreamKind::kControl:
            return "control";
        case StreamKind::kKv:
            return "kv";
        case StreamKind::kResource:
            return "resource";
        case StreamKind::kBytes:
            return "bytes";
    }
    return "unknown";
}

const char* StreamKindKey(StreamKind kind) noexcept {
    switch (kind) {
        case StreamKind::kControl:
            return "control";
        case StreamKind::kKv:
            return "kv";
        case StreamKind::kResource:
            return "resource";
        case StreamKind::kBytes:
            return "bytes";
    }
    return "bytes";
}

bool ParseStreamKind(std::string_view key, StreamKind* kind) noexcept {
    if (kind == nullptr) {
        return false;
    }
    if (key == "kv") {
        *kind = StreamKind::kKv;
        return true;
    }
    if (key == "resource") {
        *kind = StreamKind::kResource;
        return true;
    }
    if (key == "bytes") {
        *kind = StreamKind::kBytes;
        return true;
    }
    if (key == "control") {
        *kind = StreamKind::kControl;
        return true;
    }
    return false;
}

StreamTable::StreamTable(StreamTableConfig config) : m_config(std::move(config)) {
    if (m_config.max_concurrent_streams == 0) {
        m_config.max_concurrent_streams = 1;
    }
    if (m_config.initial_stream_window <= 0) {
        m_config.initial_stream_window = 65535;
    }
    if (m_config.connection_window <= 0) {
        m_config.connection_window = m_config.initial_stream_window;
    }
    if (m_config.max_frame_payload == 0) {
        m_config.max_frame_payload = 256u * 1024u;
    }
    if (m_config.default_weight == 0) {
        m_config.default_weight = 16;
    }
    m_config.max_stream_id = std::min(m_config.max_stream_id, kMaxStreamId);
    m_conn_send_window = m_config.connection_window;
    m_conn_recv_window = m_config.connection_window;
    m_initial_window = m_config.initial_stream_window;
    m_next_local_id = m_config.client ? 1u : 2u;
    m_last_local_id = 0;
}

std::uint32_t StreamTable::AllocateLocalId() {
    const std::uint32_t step = 2;
    if (m_next_local_id > m_config.max_stream_id || m_next_local_id > kMaxStreamId) {
        return 0;
    }
    // 跳过已经被对端占用（或本地已用）的 id。
    while (m_streams.count(m_next_local_id) != 0) {
        if (m_next_local_id > kMaxStreamId - step) {
            return 0;
        }
        m_next_local_id += step;
    }
    const std::uint32_t id = m_next_local_id;
    if (id > kMaxStreamId - step) {
        m_next_local_id = kMaxStreamId + 1;
    } else {
        m_next_local_id += step;
    }
    m_last_local_id = id;
    return id;
}

std::size_t StreamTable::LiveStreamCount() const noexcept { return m_live_streams; }

// ---------------------------------------------------------------------------
// ready 最小堆（按 (finish, id) 排序）+ 生产者索引
// ---------------------------------------------------------------------------

namespace {

/// @brief ready 堆的分支因子。2 叉堆 256 项要下沉 8 层；4 叉只要 4 层。
/// @details flush 消融实测：每帧对堆顶 ChargeFinish 后的下沉是串行依赖链
///          （每层的 index 依赖上一层选中的子项），8 层 × ~12 cycles ≈ 100
///          cycles，是单帧最大的固定成本。4 叉堆每层比较 4 个子项（同层
///          entry 可并行 load），层数减半，依赖链随之减半。
inline constexpr std::size_t kHeapBranch = 4;

/// @brief ready 堆比较：finish 小者优先，同 finish 按 id 升序（确定性）。
/// @note 只读堆项自身（24B，通常同一条 cacheline），不追 Stream 指针。
bool EntryBefore(const ReadyEntry& a, const ReadyEntry& b) noexcept {
    if (a.finish != b.finish) {
        return a.finish < b.finish;
    }
    return a.id < b.id;
}

}  // namespace

// sift 统一用 hole 法：待移动项先存寄存器，逐层把子/父项搬进空位，最后
// 一次落位。相比逐层 swap（每层 3 个 8B 写 + 2 次 ready_slot 回写），
// 每层只搬 1 项 + 回写 1 个 slot，且比较完全在堆数组内完成。
void StreamTable::SiftUp(std::size_t i) noexcept {
    ReadyEntry hole = m_ready[i];
    while (i > 0) {
        const std::size_t parent = (i - 1) / kHeapBranch;
        ReadyEntry& up = m_ready[parent];
        if (!EntryBefore(hole, up)) {
            break;
        }
        m_ready[i] = up;
        m_ready[i].stream->ready_slot = static_cast<std::uint32_t>(i);
        i = parent;
    }
    m_ready[i] = hole;
    m_ready[i].stream->ready_slot = static_cast<std::uint32_t>(i);
}

void StreamTable::SiftDown(std::size_t i) noexcept {
    const std::size_t count = m_ready.size();
    ReadyEntry hole = m_ready[i];
    while (true) {
        const std::size_t first = i * kHeapBranch + 1;
        if (first >= count) {
            break;
        }
        // 4 个子项同层连续：一次取 4 项比较，选出最小者。
        std::size_t best = first;
        const std::size_t last = std::min(first + kHeapBranch, count);
        for (std::size_t child = first + 1; child < last; ++child) {
            if (EntryBefore(m_ready[child], m_ready[best])) {
                best = child;
            }
        }
        if (!EntryBefore(m_ready[best], hole)) {
            break;
        }
        m_ready[i] = m_ready[best];
        m_ready[i].stream->ready_slot = static_cast<std::uint32_t>(i);
        i = best;
    }
    m_ready[i] = hole;
    m_ready[i].stream->ready_slot = static_cast<std::uint32_t>(i);
}

void StreamTable::PushReady(Stream& stream) noexcept {
    if (stream.ready_slot != Stream::kNoSlot) {
        return;  // 已在堆中（幂等）。
    }
    ReadyEntry entry;
    entry.finish = stream.finish;
    entry.id = stream.id;
    entry.stream = &stream;
    stream.ready_slot = static_cast<std::uint32_t>(m_ready.size());
    m_ready.push_back(entry);
    SiftUp(m_ready.size() - 1);
}

void StreamTable::RemoveReady(Stream& stream) noexcept {
    if (stream.ready_slot == Stream::kNoSlot) {
        return;
    }
    const std::size_t index = stream.ready_slot;
    stream.ready_slot = Stream::kNoSlot;
    // ST-1：ready_slot 与堆数组不一致时（外部破坏/旧 bug 残留）必须防御，
    // 否则空堆会让 size()-1 下溢成 SIZE_MAX，m_ready[index] 越界写。
    if (index >= m_ready.size()) {
        return;
    }
    const std::size_t last = m_ready.size() - 1;
    if (index == last) {
        m_ready.pop_back();
        return;
    }
    m_ready[index] = m_ready[last];
    m_ready[index].stream->ready_slot = static_cast<std::uint32_t>(index);
    m_ready.pop_back();
    // 尾部项换到 index 后，只需修正一个方向：比父小则上浮，否则下沉。
    // （旧实现无条件 SiftUp + SiftDown：上浮后 index 处已换成父项，第二次
    //   下沉作用在错误的元素上，靠「父项必然不小于其子」才侥幸无害。）
    if (index > 0 && EntryBefore(m_ready[index], m_ready[(index - 1) / kHeapBranch])) {
        SiftUp(index);
    } else {
        SiftDown(index);
    }
}

void StreamTable::AddProducer(Stream& stream) noexcept {
    if (stream.producer_slot != Stream::kNoSlot) {
        return;
    }
    stream.producer_slot = static_cast<std::uint32_t>(m_producers.size());
    m_producers.push_back(&stream);
}

void StreamTable::RemoveProducerAt(std::size_t index) noexcept {
    if (index >= m_producers.size()) {
        return;
    }
    Stream* victim = m_producers[index];
    victim->producer_slot = Stream::kNoSlot;
    const std::size_t last = m_producers.size() - 1;
    if (index != last) {
        m_producers[index] = m_producers[last];
        m_producers[index]->producer_slot = static_cast<std::uint32_t>(index);
    }
    m_producers.pop_back();
}

void StreamTable::DetachIndexes(Stream& stream) noexcept {
    RemoveReady(stream);
    if (stream.idle_slot != Stream::kNoSlot) {
        RemoveIdleAt(stream.idle_slot);
    }
    if (stream.producer_slot != Stream::kNoSlot) {
        RemoveProducerAt(stream.producer_slot);
    }
}

void StreamTable::AddIdle(Stream& stream) noexcept {
    if (stream.idle_slot != Stream::kNoSlot) {
        return;  // 已在待补产列表里（幂等）。
    }
    stream.idle_slot = static_cast<std::uint32_t>(m_idle.size());
    m_idle.push_back(&stream);
}

void StreamTable::RemoveIdleAt(std::size_t index) noexcept {
    if (index >= m_idle.size()) {
        return;
    }
    Stream* victim = m_idle[index];
    victim->idle_slot = Stream::kNoSlot;
    const std::size_t last = m_idle.size() - 1;
    if (index != last) {
        m_idle[index] = m_idle[last];
        m_idle[index]->idle_slot = static_cast<std::uint32_t>(index);
    }
    m_idle.pop_back();
}

void StreamTable::DrainIdle(std::uint32_t max_payload) {
    // 为「没有待发帧」的流各补产一帧。稳态下这里只有刚发完的那一条，
    // 因此摊到每帧就是 O(1)；窗口不足的流会留在列表里下轮再试。
    std::size_t i = 0;
    while (i < m_idle.size()) {
        Stream* stream = m_idle[i];
        if (stream->closed() || stream->producer_done || !stream->producer) {
            RemoveIdleAt(i);
            continue;
        }
        if (!stream->has_pending) {
            FillPending(*stream, max_payload);  // 成功时内部入堆。
        }
        if (stream->has_pending || stream->producer_done) {
            RemoveIdleAt(i);
        } else {
            ++i;
        }
    }
}

void StreamTable::RefillReady(std::uint32_t max_payload) {
    m_refill_hint = false;
    DrainIdle(max_payload);
    for (std::size_t i = 0; i < m_producers.size();) {
        Stream* stream = m_producers[i];
        // 已有待发帧的先入堆：生产者结束（producer_done）的流也可能还剩最后
        // 一帧没发出去（窗口不足时「生产完就结束」），不能连带 pending 一起丢。
        if (stream->has_pending && IsReady(*stream)) {
            PushReady(*stream);  // 窗口恢复：把已有待发帧的流重新入堆。
        }
        // 只有「生产者结束且没有待发帧」才算真正做完；producer_done 但仍卡着
        // 最后一帧（窗口不足）的流必须留在候选里，等窗口恢复后重新入堆。
        if (stream->closed() || !stream->producer ||
            (stream->producer_done && !stream->has_pending)) {
            RemoveProducerAt(i);  // 已结束：从候选里摘除（O(1) swap-remove）。
            continue;
        }
        ++i;
    }
}

Stream* StreamTable::CreateLocal(StreamKind kind, FrameProducerPtr producer,
                                 std::uint16_t weight, std::uint32_t parent,
                                 std::string* error) {
    if (m_goaway) {
        SetError(error, "connection is going away");
        return nullptr;
    }
    if (LiveStreamCount() >= m_config.max_concurrent_streams) {
        SetError(error, "max concurrent streams reached");
        return nullptr;
    }
    const std::uint32_t id = AllocateLocalId();
    if (id == 0) {
        SetError(error, "stream id space exhausted");
        return nullptr;
    }
    auto stream = std::make_unique<Stream>();
    stream->id = id;
    stream->kind = kind;
    stream->weight = weight == 0 ? m_config.default_weight : std::min<std::uint16_t>(weight, 256);
    stream->parent_id = parent;
    stream->parent = parent == 0 ? nullptr : Find(parent);
    stream->local = true;
    stream->send_window = m_initial_window;
    stream->recv_window = m_initial_window;
    stream->opened_at_ms = NowMs();
    stream->producer = std::move(producer);
    Stream* raw = stream.get();
    m_streams.emplace(id, std::move(stream));
    ++m_live_streams;
    RecordCreated();
    if (raw->producer) {
        AddProducer(*raw);
        AddIdle(*raw);  // 首次调度前需要生产 HEADERS。
    }
    return raw;
}

Stream* StreamTable::CreateRemote(std::uint32_t id, StreamKind kind,
                                  std::string* error) {
    if (id == 0 || id > m_config.max_stream_id) {
        SetError(error, "invalid stream id");
        return nullptr;
    }
    if (m_streams.count(id) != 0) {
        SetError(error, "duplicate stream id");
        return nullptr;
    }
    if (LiveStreamCount() >= m_config.max_concurrent_streams) {
        SetError(error, "max concurrent streams reached");
        return nullptr;
    }
    auto stream = std::make_unique<Stream>();
    stream->id = id;
    stream->kind = kind;
    stream->weight = m_config.default_weight;
    stream->parent_id = 0;
    stream->local = false;
    stream->send_window = m_initial_window;
    stream->recv_window = m_initial_window;
    stream->opened_at_ms = NowMs();
    Stream* raw = stream.get();
    m_streams.emplace(id, std::move(stream));
    ++m_live_streams;
    RecordCreated();
    return raw;
}

Stream* StreamTable::Find(std::uint32_t id) noexcept {
    const auto it = m_streams.find(id);
    return it == m_streams.end() ? nullptr : it->second.get();
}

const Stream* StreamTable::Find(std::uint32_t id) const noexcept {
    const auto it = m_streams.find(id);
    return it == m_streams.end() ? nullptr : it->second.get();
}

bool StreamTable::Erase(std::uint32_t id) noexcept {
    const auto it = m_streams.find(id);
    if (it == m_streams.end()) {
        return false;
    }
    Stream& stream = *it->second;
    if (stream.state != StreamState::kClosed && m_live_streams > 0) {
        --m_live_streams;
    }
    ClearChildParents(stream);
    DetachIndexes(stream);
    m_streams.erase(it);
    return true;
}

void StreamTable::RecordCreated() { ++m_total_created; }

namespace {

/// @brief 把流标记为 closed 并记账（幂等；只在真正转变时计数）。
void MarkClosedLocked(Stream& stream, std::size_t* live, std::uint64_t* total_closed,
                      std::deque<std::uint32_t>* closed_order, std::uint64_t now_ms) {
    if (stream.state == StreamState::kClosed) {
        return;
    }
    stream.state = StreamState::kClosed;
    stream.closed_at_ms = now_ms;
    ++(*total_closed);
    if (*live > 0) {
        --(*live);
    }
    closed_order->push_back(stream.id);
}

}  // namespace

void StreamTable::RefreshState(Stream& stream) noexcept {
    if (!stream.opened) {
        stream.state = StreamState::kIdle;
        return;
    }
    if (stream.local_closed && stream.remote_closed) {
        MarkClosedLocked(stream, &m_live_streams, &m_total_closed, &m_closed_order, NowMs());
        return;
    }
    if (stream.local_closed) {
        stream.state = StreamState::kHalfClosedLocal;
        return;
    }
    if (stream.remote_closed) {
        stream.state = StreamState::kHalfClosedRemote;
        return;
    }
    stream.state = StreamState::kOpen;
}

void StreamTable::MarkClosed(Stream& stream) noexcept {
    MarkClosedLocked(stream, &m_live_streams, &m_total_closed, &m_closed_order, NowMs());
    stream.local_closed = true;
    stream.remote_closed = true;
}

bool StreamTable::SendHeaders(Stream& stream, bool end_stream) noexcept {
    if (!stream.opened) {
        if (stream.state != StreamState::kIdle || stream.closed()) {
            return false;
        }
        stream.opened = true;
        stream.local_closed = end_stream;
        RefreshState(stream);
        return true;
    }
    if (!stream.can_send()) {
        return false;
    }
    if (end_stream) {
        stream.local_closed = true;
    }
    RefreshState(stream);
    return true;
}

bool StreamTable::ReceiveHeaders(Stream& stream, bool end_stream) noexcept {
    if (!stream.opened) {
        if (stream.state != StreamState::kIdle) {
            return false;
        }
        stream.opened = true;
        stream.remote_closed = end_stream;
        RefreshState(stream);
        return true;
    }
    if (!stream.can_receive()) {
        return false;
    }
    if (end_stream) {
        stream.remote_closed = true;
    }
    RefreshState(stream);
    return true;
}

bool StreamTable::SendData(Stream& stream, std::size_t bytes, bool end_stream) noexcept {
    if (!stream.can_send()) {
        return false;
    }
    stream.bytes_sent += bytes;
    ++stream.frames_sent;
    m_total_bytes_sent += bytes;
    if (end_stream) {
        stream.local_closed = true;
    }
    RefreshState(stream);
    return true;
}

bool StreamTable::ReceiveData(Stream& stream, std::size_t bytes,
                              bool end_stream) noexcept {
    if (!stream.can_receive()) {
        return false;
    }
    if (bytes > 0) {
        if (static_cast<std::int64_t>(bytes) > stream.recv_window ||
            static_cast<std::int64_t>(bytes) > m_conn_recv_window) {
            return false;
        }
        stream.recv_window -= static_cast<std::int64_t>(bytes);
        m_conn_recv_window -= static_cast<std::int64_t>(bytes);
        stream.bytes_received += bytes;
        m_total_bytes_received += bytes;
    }
    ++stream.frames_received;
    if (end_stream) {
        stream.remote_closed = true;
    }
    RefreshState(stream);
    return true;
}

bool StreamTable::Reset(Stream& stream, ErrorCode error) noexcept {
    if (stream.state == StreamState::kClosed) {
        return false;
    }
    stream.reset = true;
    stream.reset_error = static_cast<std::uint32_t>(error);
    ++m_total_resets;
    MarkClosed(stream);
    return true;
}

bool StreamTable::Close(Stream& stream) noexcept {
    if (stream.state == StreamState::kClosed) {
        return false;
    }
    MarkClosed(stream);
    return true;
}

void StreamTable::AttachProducer(Stream& stream, FrameProducerPtr producer) noexcept {
    stream.producer = std::move(producer);
    stream.producer_done = false;
    if (stream.producer) {
        AddProducer(stream);
        if (!stream.has_pending) {
            AddIdle(stream);
        }
    } else if (stream.producer_slot != Stream::kNoSlot) {
        RemoveProducerAt(stream.producer_slot);
    }
}

bool StreamTable::FillPending(Stream& stream, std::uint32_t max_payload) {
    if (stream.has_pending) {
        if (IsReady(stream)) {
            PushReady(stream);
        }
        return true;
    }
    if (!stream.producer || stream.producer_done) {
        return false;
    }
    // idle 流仍要允许生产首帧 HEADERS；已打开的流才检查发送方向是否关闭。
    if (stream.opened && !stream.can_send()) {
        return false;
    }
    const std::uint32_t limit = std::min(
        max_payload == 0 ? m_config.max_frame_payload : max_payload,
        m_config.max_frame_payload);
    std::uint32_t allowed = limit;
    if (stream.opened) {
        const std::int64_t window = SendWindow(stream);
        if (window <= 0) {
            return false;
        }
        allowed = static_cast<std::uint32_t>(
            std::min<std::int64_t>(static_cast<std::int64_t>(limit), window));
        // 小于一个最小有效载荷时不生产：等 WINDOW_UPDATE，避免碎片化。
        if (allowed < 16) {
            return false;
        }
    }
    // 复用 pending 的缓冲：稳态下这里的 payload 已有足够容量，不再分配。
    Frame& frame = stream.pending;
    frame.Clear();
    if (!stream.producer->Produce(allowed, &frame)) {
        if (stream.producer->done()) {
            stream.producer_done = true;
        }
        return false;
    }
    if (frame.Size() > kMaxFramePayloadLimit || frame.Size() > limit) {
        // 生产者违约：不把非法帧放进调度器。
        frame.Clear();
        stream.producer_done = true;
        return false;
    }
    frame.stream_id = stream.id;
    stream.has_pending = true;
    if (stream.producer->done()) {
        stream.producer_done = true;
    }
    if (IsReady(stream)) {
        PushReady(stream);
    }
    return true;
}

bool StreamTable::IsReady(const Stream& stream) const noexcept {
    if (!stream.has_pending) {
        return false;
    }
    const Frame& frame = stream.pending;
    if (frame.type != FrameType::kData) {
        return true;
    }
    if (frame.Empty()) {
        return true;  // 空 DATA（结束确认）不占窗口。
    }
    const std::int64_t window = SendWindow(stream);
    return window >= static_cast<std::int64_t>(frame.Size());
}

bool StreamTable::HasReadyAncestor(const Stream& stream) const noexcept {
    const Stream* parent = stream.parent;
    std::uint32_t guard = 0;
    while (parent != nullptr && guard < m_streams.size() + 1) {
        if (IsReady(*parent)) {
            return true;
        }
        parent = parent->parent;
        ++guard;
    }
    return false;
}

void StreamTable::ClearChildParents(Stream& stream) noexcept {
    for (auto& item : m_streams) {
        if (item.second->parent == &stream) {
            item.second->parent = nullptr;
        }
    }
}

Stream* StreamTable::PickNext(std::uint32_t max_payload) {
    // 1) 补产：给「上一帧刚发完」的流准备下一帧（稳态只有 1 条 → O(1)）。
    //    这一步让 ready 堆里始终包含全部「可发」的流，WFQ 才能按
    //    finish 选到真正最小的那条，而不是被迫选堆里唯一剩下的。
    // 2) 兜底：堆空或连接窗口刚恢复时做一次全量刷新（低频）。
    if (!m_idle.empty()) {
        DrainIdle(max_payload);
    }
    if (m_ready.empty() || m_refill_hint) {
        RefillReady(max_payload);
    }
    m_held.clear();
    Stream* best = nullptr;
    while (!m_ready.empty()) {
        // 堆顶即 finish 最小的流：命中时**不做任何堆操作**直接返回。
        // 旧实现对所有候选都 RemoveReady+PushReady（每帧 2 次 O(log n) sift），
        // 256 流规模下这是 ~600ns/帧 的纯浪费；这里把「留在堆里」当常态，
        // 只有真正要让位的流（关闭/窗口不足/父优先）才出堆。
        Stream* stream = m_ready.front().stream;
        if (stream->opened && !stream->can_send()) {
            RemoveReady(*stream);  // 已关闭/被重置：不再参与调度。
            continue;
        }
        if (!IsReady(*stream)) {
            // 窗口在入堆后被吃掉：等对端 WINDOW_UPDATE 后由 refill 重新入堆。
            RemoveReady(*stream);
            continue;
        }
        if (HasReadyAncestor(*stream)) {
            RemoveReady(*stream);
            m_held.push_back(stream);  // 父优先：本轮先让父流走。
            continue;
        }
        best = stream;
        break;
    }
    for (Stream* stream : m_held) {
        PushReady(*stream);
    }
    m_held.clear();
    // best 仍留在就绪堆里：调用方写出帧后必须调 ConsumePending 释放 pending；
    // 若调用方还没写出就再次 PickNext，仍会选中它（与旧语义一致）。
    return best;
}

bool StreamTable::HasWork() const noexcept {
    for (const auto& item : m_streams) {
        const Stream& stream = *item.second;
        if (stream.has_pending) {
            return true;
        }
        if ((!stream.opened || stream.can_send()) && stream.producer &&
            !stream.producer_done) {
            return true;
        }
    }
    return false;
}

std::size_t StreamTable::ReadyCount() const noexcept {
    std::size_t count = 0;
    for (const auto& item : m_streams) {
        if (IsReady(*item.second)) {
            ++count;
        }
    }
    return count;
}

std::size_t StreamTable::BlockedCount() const noexcept {
    std::size_t count = 0;
    for (const auto& item : m_streams) {
        const Stream& stream = *item.second;
        if ((!stream.opened || stream.can_send()) && stream.producer &&
            !stream.producer_done && !stream.has_pending) {
            ++count;
        }
    }
    return count;
}

bool StreamTable::ConsumeSend(Stream& stream, std::size_t bytes) noexcept {
    if (bytes > 0) {
        if (static_cast<std::int64_t>(bytes) > stream.send_window ||
            static_cast<std::int64_t>(bytes) > m_conn_send_window) {
            return false;
        }
        stream.send_window -= static_cast<std::int64_t>(bytes);
        m_conn_send_window -= static_cast<std::int64_t>(bytes);
    }
    return true;
}

void StreamTable::ConsumePending(Stream& stream) noexcept {
    stream.has_pending = false;
    stream.pending.Clear();  // 保留 payload 容量供下一帧复用。
    if (stream.producer && !stream.producer_done && !stream.closed()) {
        AddIdle(stream);  // 下一帧的生产候选（由 PickNext 补产，保持 O(1)/帧）。
        // 关键：**不从 ready 堆里摘除**。稳态下这条流是堆顶，下轮 PickNext
        // 补产一帧后直接命中堆顶；旧实现「出堆 → 补产 → 再入堆」等于每帧
        // 多 2 次 O(log n) 的 sift。补产不改变 finish，堆序因此保持有效。
        return;
    }
    RemoveReady(stream);  // 没有后续帧：立即出堆。
}

void StreamTable::Requeue(Stream& stream) noexcept {
    if (IsReady(stream)) {
        PushReady(stream);
    }
}

namespace {

/// @brief 2 的幂权重 → `20 - log2(weight)`；非 2 的幂为 0xFF。
constexpr std::array<std::uint8_t, 257> MakePow2Shift() {
    std::array<std::uint8_t, 257> table{};
    for (std::uint32_t w = 1; w <= 256; ++w) {
        table[w] = 0xFF;
        for (int k = 0; k <= 20; ++k) {
            if ((1u << k) == w) {
                table[w] = static_cast<std::uint8_t>(20 - k);
                break;
            }
        }
    }
    return table;
}

constexpr std::array<std::uint8_t, 257> kPow2Shift = MakePow2Shift();

}  // namespace

void StreamTable::ChargeFinish(Stream& stream, std::size_t bytes) noexcept {
    if (bytes == 0) {
        return;
    }
    const std::uint32_t weight = std::max<std::uint16_t>(1, stream.weight);
    // 旧实现每帧一次 64 位除法（idiv ~20-40 周期）。权重在 [1,256] 且默认
    // 16，2 的幂时 `bytes * 2^20 / weight` 精确等价于定长左移，查表 O(1)。
    const std::uint8_t shift = weight <= 256 ? kPow2Shift[weight] : 0xFF;
    if (shift != 0xFF) {
        stream.finish += static_cast<std::int64_t>(bytes) << shift;
    } else {
        stream.finish += static_cast<std::int64_t>(bytes) * (1 << 20) / weight;
    }
    // 流仍在就绪堆里时 finish 变大 → 只需下沉（finish 单调增，永不需上浮）。
    // 堆项里的 finish 是快照：先同步再下沉，比较才不会用旧键。
    if (stream.ready_slot != Stream::kNoSlot) {
        m_ready[stream.ready_slot].finish = stream.finish;
        SiftDown(stream.ready_slot);
    }
}

std::int64_t StreamTable::SendWindow(const Stream& stream) const noexcept {
    return std::min(m_conn_send_window, stream.send_window);
}

bool StreamTable::OnWindowUpdate(std::uint32_t stream_id, std::uint32_t increment,
                                 std::string* error) {
    if (increment == 0 || increment > kMaxStreamId) {
        SetError(error, "invalid window increment");
        return false;
    }
    if (stream_id == 0) {
        if (m_conn_send_window > kMaxWindow - static_cast<std::int64_t>(increment)) {
            SetError(error, "connection window overflow");
            return false;
        }
        m_conn_send_window += static_cast<std::int64_t>(increment);
        // 连接窗口恢复：被阻塞的流要重新参与生产/调度。
        m_refill_hint = true;
        return true;
    }
    Stream* stream = Find(stream_id);
    if (stream == nullptr) {
        // 已关闭/未知流上的 WINDOW_UPDATE 按 RFC 允许忽略。
        return true;
    }
    if (stream->send_window > kMaxWindow - static_cast<std::int64_t>(increment)) {
        SetError(error, "stream window overflow");
        return false;
    }
    stream->send_window += static_cast<std::int64_t>(increment);
    if (stream->has_pending && IsReady(*stream)) {
        PushReady(*stream);  // 只重排这一条，不惊动全表。
    }
    return true;
}

bool StreamTable::SetInitialWindowSize(std::int64_t new_window, std::string* error) {
    if (new_window <= 0 || new_window > kMaxWindow) {
        SetError(error, "invalid initial window size");
        return false;
    }
    const std::int64_t delta = new_window - m_initial_window;
    for (auto& item : m_streams) {
        Stream& stream = *item.second;
        stream.send_window += delta;
        if (stream.send_window < 0) {
            SetError(error, "initial window change makes stream window negative");
            return false;
        }
        if (stream.send_window > kMaxWindow) {
            SetError(error, "initial window change overflows stream window");
            return false;
        }
    }
    m_initial_window = new_window;
    m_config.initial_stream_window = new_window;
    if (m_conn_send_window < 0) {
        m_conn_send_window = 0;
    }
    // 所有流窗口按同一 delta 变化：整体重新评估一次（低频事件）。
    m_refill_hint = true;
    return true;
}

std::uint32_t StreamTable::AcknowledgeReceived(Stream& stream, std::size_t bytes) noexcept {
    stream.consumed_since_update += bytes;
    const std::uint64_t threshold = static_cast<std::uint64_t>(
        std::max<std::int64_t>(1, m_initial_window / 2));
    if (stream.consumed_since_update < threshold) {
        return 0;
    }
    const std::uint32_t delta =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(stream.consumed_since_update,
                                                           static_cast<std::uint64_t>(kMaxStreamId)));
    stream.consumed_since_update -= delta;
    stream.recv_window += delta;
    if (stream.recv_window > m_initial_window) {
        stream.recv_window = m_initial_window;
    }
    return delta;
}

std::uint32_t StreamTable::AcknowledgeConnection(std::size_t bytes) noexcept {
    m_conn_consumed += bytes;
    const std::uint64_t threshold = static_cast<std::uint64_t>(
        std::max<std::int64_t>(1, m_config.connection_window / 2));
    if (m_conn_consumed < threshold) {
        return 0;
    }
    const std::uint32_t delta =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(m_conn_consumed,
                                                           static_cast<std::uint64_t>(kMaxStreamId)));
    m_conn_consumed -= delta;
    m_conn_recv_window += delta;
    if (m_conn_recv_window > m_config.connection_window) {
        m_conn_recv_window = m_config.connection_window;
    }
    return delta;
}

bool StreamTable::IsAncestor(std::uint32_t ancestor, std::uint32_t id) const noexcept {
    if (ancestor == 0 || ancestor == id) {
        return false;
    }
    const Stream* stream = Find(id);
    if (stream == nullptr) {
        return false;
    }
    const Stream* parent = stream->parent;
    std::size_t guard = 0;
    while (parent != nullptr && guard <= m_streams.size() + 1) {
        if (parent->id == ancestor) {
            return true;
        }
        parent = parent->parent;
        ++guard;
    }
    return false;
}

bool StreamTable::SetPriority(std::uint32_t id, std::uint32_t parent, std::uint16_t weight,
                              std::string* error) {
    Stream* stream = Find(id);
    if (stream == nullptr) {
        SetError(error, "unknown stream");
        return false;
    }
    if (parent != 0 && Find(parent) == nullptr) {
        SetError(error, "unknown parent stream");
        return false;
    }
    if (parent == id || IsAncestor(id, parent)) {
        SetError(error, "priority dependency cycle");
        return false;
    }
    stream->parent_id = parent;
    stream->parent = parent == 0 ? nullptr : Find(parent);
    stream->weight = weight == 0 ? 1 : std::min<std::uint16_t>(weight, 256);
    return true;
}

std::uint16_t StreamTable::WeightOf(std::uint32_t id) const noexcept {
    const Stream* stream = Find(id);
    return stream == nullptr ? 0 : stream->weight;
}

void StreamTable::GoAway(std::uint32_t last_stream_id, ErrorCode error,
                         std::string debug) {
    m_goaway = true;
    m_goaway_last_stream_id = last_stream_id & kMaxStreamId;
    m_goaway_error = error;
    m_goaway_debug = std::move(debug);
}

std::size_t StreamTable::active_streams() const noexcept {
    std::size_t count = 0;
    for (const auto& item : m_streams) {
        const Stream& stream = *item.second;
        if (stream.active()) {
            ++count;
        }
    }
    return count;
}

std::size_t StreamTable::pending_streams() const noexcept {
    std::size_t count = 0;
    for (const auto& item : m_streams) {
        if (item.second->has_pending) {
            ++count;
        }
    }
    return count;
}

void StreamTable::PruneClosedStreams() {
    const std::size_t keep = m_config.max_retired_streams;
    if (m_closed_order.size() <= keep) {
        return;  // 绝大多数 Step 走这里：O(1)，不再扫全表。
    }
    // 按关闭顺序 FIFO 淘汰（closed_at_ms 单调，等价于原「保留最近 keep 条」）。
    while (m_closed_order.size() > keep) {
        const std::uint32_t id = m_closed_order.front();
        m_closed_order.pop_front();
        const auto it = m_streams.find(id);
        if (it == m_streams.end()) {
            continue;  // 已被 Erase：懒删除，直接跳过。
        }
        Stream& stream = *it->second;
        if (stream.state != StreamState::kClosed) {
            continue;
        }
        ClearChildParents(stream);
        DetachIndexes(stream);
        m_streams.erase(it);
        ++m_retired_streams;
    }
}

void StreamTable::ResetStats() noexcept {
    m_total_created = 0;
    m_total_closed = 0;
    m_total_bytes_sent = 0;
    m_total_bytes_received = 0;
    m_total_resets = 0;
    m_retired_streams = 0;
}



}  // namespace go2cpp::app
