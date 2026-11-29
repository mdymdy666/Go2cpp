/**
 * @file debug_event_ring.cpp
 * @brief 线程局部双段调度事件环的实现（GO2CPP_DEBUG_DUMP=ON 才记录）。
 *
 * ## 并发模型
 *
 * 每个线程独占自己的 `ThreadRing`，写入者只有本线程，读者是任意线程的
 * `Snapshot()`/`ReadSince()`。写入顺序是「先清 seq、写槽位字段、最后写 seq，
 * 再 release 写 head」；读者先 acquire 读 head 再复制槽位，并用**每线程唯一**
 * 的 seq 二次校验：若复制期间槽位被下一轮覆盖，`slot.seq != record.seq`，
 * 该条被丢弃而不是当成撕裂记录返回。
 *
 * ## 两段环形
 *
 * 普通区与关键区各自有独立的 head 与槽位数组，共享同一 per-thread
 * 序号计数器（v6：不再有全局 seq 原子）。
 * 关键事件选择目标段由 `SchedEventCodeIsCritical()` 决定；两段互不覆盖。
 * 两段容量都是编译期常量，见 debug_event_ring.hpp。
 */

#include "go2cpp/config/env.hpp"
#include "go2cpp/debug/debug_event_ring.hpp"
#include "go2cpp/debug/debug_resources.hpp"

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <unordered_map>

#if defined(__linux__)
#include <dlfcn.h>
#include <execinfo.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <type_traits>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace go2cpp::debug {
namespace {

/// 普通区容量（与头文件中的编译期常量保持同一来源）。
constexpr std::size_t kNormalSlots = EventRing::kCapacity;
/// 关键区容量。
constexpr std::size_t kCriticalSlots = EventRing::kCriticalCapacity;

/// 普通区槽位数组类型：容量固定为 kNormalSlots。
struct NormalSegment {
    std::atomic<std::uint32_t> head{0};
    EventRecord slots[kNormalSlots];
};

/// 关键区槽位数组类型：容量固定为 kCriticalSlots。
struct CriticalSegment {
    std::atomic<std::uint32_t> head{0};
    EventRecord slots[kCriticalSlots];
};

struct ThreadRing {
    std::atomic<std::uint32_t> tid{0};
    NormalSegment normal;
    CriticalSegment critical;
};

struct Table {
    // shared_ptr：Snapshot()/CurrentCursor() 遍历期间必须保活 ThreadRing，
    // 否则线程退出（~Registration → RemoveRing → TLS 析构）时读者会 UAF
    // （P2-09 EventRing Snapshot/CurrentCursor 与 ~Registration 竞态）。
    std::array<std::shared_ptr<ThreadRing>, EventRing::kMaxThreads> rings{};
    std::mutex rings_mutex;  ///< 保护 rings：注册/注销/快照拷贝都在锁内。
    std::atomic<std::size_t> count{0};
    std::atomic<std::uint64_t> dropped_threads{0};
};

/// 堆上常驻：避免 thread_local 析构顺序与静态析构顺序互相踩。
Table& GetTable() {
    static Table* table = new Table();
    return *table;
}

/// 单调时钟纳秒。
/// @note v7 起移出 `GO2CPP_DEBUG_DUMP` 宏保护：`CaptureStackSampleImpl` 在
///       OFF 构建里仍然参与编译（只是没有调用者），若 `NowNs` 只在 ON 构建
///       可见，OFF 构建会因符号缺失编译失败（实测 build-work）。
std::uint64_t NowNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP

thread_local ThreadRing* t_ring = nullptr;

/// 每线程 ring 持有者槽：平凡 TLS 指针 + 惰性创建。
///
/// 用「平凡 TLS 指针 + 惰性创建」而不是 `thread_local std::shared_ptr`：
/// MinGW-w64 的 emutls 块由 libgcc_s 的 TLS 回调先于 C++ TLS 析构释放，
/// shared_ptr 析构访问自身块会读到 0xFEEEFEEE，按控制块解引用即
/// 0xC0000374（见 fiber.cpp 顶部注释）。指针没有析构，线程退出不注册
/// 回调；槽对象故意保留到进程结束，owner 的 shared_ptr 永远有效，
/// Snapshot/CurrentCursor 读者不会 UAF。
thread_local std::shared_ptr<ThreadRing>* t_ring_owner_slot = nullptr;

std::shared_ptr<ThreadRing>& RingOwnerSlot() noexcept {
    if (t_ring_owner_slot == nullptr) {
        t_ring_owner_slot = new (std::nothrow) std::shared_ptr<ThreadRing>();
    }
    static std::shared_ptr<ThreadRing> fallback;
    return t_ring_owner_slot != nullptr ? *t_ring_owner_slot : fallback;
}

/// 当前线程的稳定 id（1 起；0=未分配，首次记录时分配一次）。
thread_local std::uint32_t t_thread_id = 0;
/// 当前线程的事件序号（1 起；普通自增，无原子）。
thread_local std::uint64_t t_local_seq = 0;
/// 当前线程已发布的 P；未绑定为 kInvalidProcessorId。
thread_local std::uint32_t t_processor_id = kInvalidProcessorId;
/// 当前线程正在执行的 G（0=未绑定）。
thread_local std::uint64_t t_bound_task = 0;

/// 原语提示槽（park / wake 各一）：0 表示未设置。
struct HintSlot {
    std::uint16_t reason{0};
    std::uint64_t context{0};
};
/// 原语提示槽访问器：平凡 TLS 指针 + 惰性创建（原因同上）。
thread_local HintSlot* t_park_hint_slot = nullptr;
thread_local HintSlot* t_wake_hint_slot = nullptr;

HintSlot& ParkHintSlot() noexcept {
    if (t_park_hint_slot == nullptr) {
        t_park_hint_slot = new (std::nothrow) HintSlot();
    }
    static HintSlot fallback;
    return t_park_hint_slot != nullptr ? *t_park_hint_slot : fallback;
}

HintSlot& WakeHintSlot() noexcept {
    if (t_wake_hint_slot == nullptr) {
        t_wake_hint_slot = new (std::nothrow) HintSlot();
    }
    static HintSlot fallback;
    return t_wake_hint_slot != nullptr ? *t_wake_hint_slot : fallback;
}

/// 采样计数器（按事件码低 8 位索引；只在本线程读写）。
thread_local std::uint32_t t_sample_counters[256] = {};
/// 资源事件记录采样计数器（v7；与 t_sample_counters 分开，避免相位耦合）。
thread_local std::uint32_t t_resource_sample_counters[256] = {};
/// 调度器高频事件记录采样计数器（v7）。
thread_local std::uint32_t t_sched_sample_counters[256] = {};
/// 线程 id 哈希缓存（注册时计算一次；避免每事件读 ring 的原子字段）。
thread_local std::uint32_t t_tid_hash = 0;
/// 本线程的累计计数分片（v7：把 256 个全局原子拆成 16 个分片，
/// 消除同类事件集中在多核上的 cacheline 争用；读取时求和仍精确）。
thread_local std::uint32_t t_total_shard = 0;

/// 累计计数分片数（2 的幂，便于用位与取模）。
constexpr std::size_t kTotalShards = 16;

/// 进程级累计事件计数（按事件码 x 分片）。堆上常驻，避免静态析构顺序问题。
struct EventTotals {
    std::atomic<std::uint64_t> codes[kTotalShards][256];
    EventTotals() {
        for (auto& shard : codes) {
            for (auto& counter : shard) {
                counter.store(0, std::memory_order_relaxed);
            }
        }
    }
};

EventTotals& GetTotals() {
    static EventTotals* totals = new EventTotals();
    return *totals;
}

/// 本线程的计数分片指针（Registration 构造时绑定；之后只解引用）。
thread_local EventTotals* t_totals = nullptr;

/**
 * 每线程 id 分配器：线程首次记录时 fetch_add 一次，之后只读
 * thread_local。不在热路径上（每线程一次）；这是去掉每事件全局原子的
 * 关键：稳定 id 只需分配一次，排序与游标用它而不是全局序号。
 */
std::atomic<std::uint32_t> g_next_thread_id{1};

void AddRing(std::shared_ptr<ThreadRing> ring) {
    Table& table = GetTable();
    std::lock_guard<std::mutex> lock(table.rings_mutex);
    for (auto& slot : table.rings) {
        if (!slot) {
            slot = std::move(ring);
            table.count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    table.dropped_threads.fetch_add(1, std::memory_order_relaxed);
}

void RemoveRing(const ThreadRing* ring) {
    Table& table = GetTable();
    std::lock_guard<std::mutex> lock(table.rings_mutex);
    for (auto& slot : table.rings) {
        if (slot && slot.get() == ring) {
            slot.reset();
            table.count.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
    }
}

struct Registration {
    Registration() {
        // 每线程一次的全局原子：分配稳定 thread_id 后写入 thread_local，
        // 后续 Record() 只读本地变量。
        t_thread_id =
            g_next_thread_id.fetch_add(1, std::memory_order_relaxed);
        t_tid_hash = static_cast<std::uint32_t>(
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
        std::shared_ptr<ThreadRing>& owner = RingOwnerSlot();
        owner = std::make_shared<ThreadRing>();
        t_ring = owner.get();
        t_ring->tid.store(t_tid_hash, std::memory_order_relaxed);
        t_totals = &GetTotals();
        t_total_shard = static_cast<std::uint32_t>(
            t_thread_id & (kTotalShards - 1U));
        AddRing(owner);
    }
    ~Registration() {
        RemoveRing(t_ring);
        t_ring = nullptr;
        // 释放本线程的引用；Snapshot 若已拷贝 shared_ptr 会保活到遍历结束。
        RingOwnerSlot().reset();
    }
};

thread_local Registration* t_registration = nullptr;

/// @brief 取当前线程的注册对象；线程首次记录事件时惰性构造。
///
/// @details 用平凡 TLS 指针而不是 `thread_local Registration`：
///          MinGW-w64 的 emutls 块由 libgcc_s 的 TLS 回调先于 C++ TLS
///          析构释放，`~Registration` 访问自身 TLS 块会读到 0xFEEEFEEE
///          （见 fiber.cpp 顶部注释）。指针没有析构，线程退出不再注销
///          ring，表项按进程生命周期保留（debug 构建的取舍）；Snapshot
///          仍由 shared_ptr 保活，不存在 UAF。
Registration& RegistrationSlot() noexcept {
    if (t_registration == nullptr) {
        t_registration = new (std::nothrow) Registration();
        if (t_registration == nullptr) {
            // 分配失败的兜底：构造一个进程级注册对象，避免 Record
            // 解引用空 ring；正常路径不会走到这里。
            static Registration fallback;
            return fallback;
        }
    }
    return *t_registration;
}

/// 把一条记录写入指定段（调用方保证本线程独占该 ring）。
static_assert(std::is_trivially_copyable<EventRecord>::value,
              "EventRecord must stay trivially copyable for bulk writes");

template <typename SegmentT>
void WriteSlot(SegmentT& segment, const EventRecord& record,
               std::size_t capacity) noexcept {
    const std::uint32_t write_index =
        segment.head.load(std::memory_order_relaxed);
    EventRecord& slot = segment.slots[write_index % capacity];
    // 先失效 seq：读者在此期间复制到残缺记录会因 seq 不匹配而丢弃。
    // v7：seq 之外的字段整块 memcpy（EventRecord 是 POD，19 次独立 store
    // 变成 2 条 cacheline 的批量写），热路径每条事件省约 10 ns。
    slot.seq = 0;
    std::memcpy(reinterpret_cast<char*>(&slot) + sizeof(std::uint64_t),
                reinterpret_cast<const char*>(&record) + sizeof(std::uint64_t),
                sizeof(EventRecord) - sizeof(std::uint64_t));
    // seq 最后写：读者以 seq 作为「本条已完整发布」的判据。
    slot.seq = record.seq;
    segment.head.store(write_index + 1U, std::memory_order_release);
}

/// 事件全序：时间戳主序，thread_id 次序，同线程再按 local seq。
bool EventOrderLess(const EventRecord& lhs, const EventRecord& rhs) noexcept {
    if (lhs.ts_ns != rhs.ts_ns) {
        return lhs.ts_ns < rhs.ts_ns;
    }
    if (lhs.thread_id != rhs.thread_id) {
        return lhs.thread_id < rhs.thread_id;
    }
    return lhs.seq < rhs.seq;
}

/// 采集单段事件（调用方保证 ring 指针有效）。
template <typename SegmentT>
void CollectSegment(const SegmentT& segment, std::size_t capacity,
                    std::vector<EventRecord>& out) {
    const std::uint32_t head = segment.head.load(std::memory_order_acquire);
    const std::uint32_t count = std::min<std::uint32_t>(
        head, static_cast<std::uint32_t>(capacity));
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(
            (head - count + i) % capacity);
        const EventRecord record = segment.slots[index];
        if (record.seq == 0U) {
            continue;
        }
        // 二次校验 seq：读字段期间被下一轮写入覆盖时丢弃该条，
        // 而不是把撕裂的记录当成真实事件。
        if (segment.slots[index].seq != record.seq) {
            continue;
        }
        out.push_back(record);
    }
}

/// 取单段最新一条的游标（用于订阅起点）。
template <typename SegmentT>
void CollectSegmentCursor(const SegmentT& segment, std::size_t capacity,
                          EventCursor* cursor) {
    const std::uint32_t head = segment.head.load(std::memory_order_acquire);
    if (head == 0U) {
        return;
    }
    const std::uint32_t index = (head - 1U) %
                                static_cast<std::uint32_t>(capacity);
    const EventRecord record = segment.slots[index];
    if (record.seq == 0U) {
        return;
    }
    // 与 CollectSegment 同样的二次校验：正在被覆盖的槽位不作为起点。
    if (segment.slots[index].seq != record.seq) {
        return;
    }
    const EventCursor candidate = CursorOf(record);
    if (EventCursorLess(*cursor, candidate)) {
        *cursor = candidate;
    }
}

#endif  // GO2CPP_DEBUG_DUMP

/// wake 事件码判定：ON/OFF 构建都需要（JSON 导出在 OFF 构建也编译）。
/// 只读枚举值、无副作用，放在 #if 外避免 OFF 构建未定义。
bool IsWakeCodeValue(std::uint32_t value) noexcept {
    return value == static_cast<std::uint32_t>(SchedEventCode::kWakeEnqueued) ||
           value == static_cast<std::uint32_t>(SchedEventCode::kWakePending) ||
           value == static_cast<std::uint32_t>(SchedEventCode::kWakeRejected) ||
           value == static_cast<std::uint32_t>(SchedEventCode::kWakeBatch);
}


std::string JsonString(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (const char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(ch); break;
        }
    }
    out.push_back('"');
    return out;
}

/// 追加进程级累计计数（DumpText 用；键名稳定）。
void AppendTotalCountersText(std::string& out) {
    struct Entry {
        const char* key;
        SchedEventCode code;
    };
    static const Entry kEntries[] = {
        {"total_events", SchedEventCode::kUnknown},
        {"park_total", SchedEventCode::kParkEnter},
        {"park_return_total", SchedEventCode::kParkReturn},
        {"park_rejected_total", SchedEventCode::kParkRejected},
        {"wake_total", SchedEventCode::kWakeEnqueued},
        {"wake_pending_total", SchedEventCode::kWakePending},
        {"wake_rejected_total", SchedEventCode::kWakeRejected},
        {"enqueue_total", SchedEventCode::kEnqueue},
        {"enqueue_rejected_total", SchedEventCode::kEnqueueRejected},
        {"claim_ok_total", SchedEventCode::kRunQueueClaimOk},
        {"claim_fail_total", SchedEventCode::kRunQueueClaimFail},
        {"steal_ok_total", SchedEventCode::kStealOk},
        {"mutex_lock_total", SchedEventCode::kMutexLock},
        {"mutex_unlock_total", SchedEventCode::kMutexUnlock},
        {"mutex_fast_total", SchedEventCode::kMutexFastLock},
        {"channel_send_block_total", SchedEventCode::kChannelSend},
        {"channel_recv_block_total", SchedEventCode::kChannelRecv},
        {"channel_send_ok_total", SchedEventCode::kChannelSendOk},
        {"channel_recv_ok_total", SchedEventCode::kChannelRecvOk},
        {"channel_select_total", SchedEventCode::kChannelSelect},
        {"pc_wait_total", SchedEventCode::kPCWait},
        {"pc_notify_total", SchedEventCode::kPCNotify},
        {"timer_callback_total", SchedEventCode::kTimerCallback},
        {"timer_enqueue_total", SchedEventCode::kTimerEnqueue},
        {"g_created_total", SchedEventCode::kGCreated},
        {"g_started_total", SchedEventCode::kGStarted},
        {"g_completed_total", SchedEventCode::kGCompleted},
        {"g_failed_total", SchedEventCode::kGFailed},
        {"g_cancelled_total", SchedEventCode::kGCancelled},
    };
    for (const auto& entry : kEntries) {
        const std::uint64_t value =
            entry.code == SchedEventCode::kUnknown
                ? EventRing::TotalCountAll()
                : EventRing::TotalCount(entry.code);
        out += std::string(entry.key) + "=" + std::to_string(value) + "\n";
    }
}

/// 进程级累计计数（JSON 对象；键名与文本版一致）。
std::string TotalCountersJson() {
    struct Entry {
        const char* key;
        SchedEventCode code;
    };
    static const Entry kEntries[] = {
        {"total_events", SchedEventCode::kUnknown},
        {"park_total", SchedEventCode::kParkEnter},
        {"park_return_total", SchedEventCode::kParkReturn},
        {"park_rejected_total", SchedEventCode::kParkRejected},
        {"wake_total", SchedEventCode::kWakeEnqueued},
        {"wake_pending_total", SchedEventCode::kWakePending},
        {"wake_rejected_total", SchedEventCode::kWakeRejected},
        {"enqueue_total", SchedEventCode::kEnqueue},
        {"enqueue_rejected_total", SchedEventCode::kEnqueueRejected},
        {"claim_ok_total", SchedEventCode::kRunQueueClaimOk},
        {"claim_fail_total", SchedEventCode::kRunQueueClaimFail},
        {"steal_ok_total", SchedEventCode::kStealOk},
        {"mutex_lock_total", SchedEventCode::kMutexLock},
        {"mutex_unlock_total", SchedEventCode::kMutexUnlock},
        {"mutex_fast_total", SchedEventCode::kMutexFastLock},
        {"channel_send_block_total", SchedEventCode::kChannelSend},
        {"channel_recv_block_total", SchedEventCode::kChannelRecv},
        {"channel_send_ok_total", SchedEventCode::kChannelSendOk},
        {"channel_recv_ok_total", SchedEventCode::kChannelRecvOk},
        {"channel_select_total", SchedEventCode::kChannelSelect},
        {"pc_wait_total", SchedEventCode::kPCWait},
        {"pc_notify_total", SchedEventCode::kPCNotify},
        {"timer_callback_total", SchedEventCode::kTimerCallback},
        {"timer_enqueue_total", SchedEventCode::kTimerEnqueue},
        {"g_created_total", SchedEventCode::kGCreated},
        {"g_started_total", SchedEventCode::kGStarted},
        {"g_completed_total", SchedEventCode::kGCompleted},
        {"g_failed_total", SchedEventCode::kGFailed},
        {"g_cancelled_total", SchedEventCode::kGCancelled},
    };
    std::string out = "{";
    bool first = true;
    for (const auto& entry : kEntries) {
        if (!first) {
            out += ',';
        }
        first = false;
        const std::uint64_t value =
            entry.code == SchedEventCode::kUnknown
                ? EventRing::TotalCountAll()
                : EventRing::TotalCount(entry.code);
        out += std::string("\"") + entry.key + "\":" + std::to_string(value);
    }
    out += '}';
    return out;
}

/// 统计事件中的关键/普通条数（Dump 用）。
void CountBySegment(const std::vector<EventRecord>& events,
                    std::size_t* critical, std::size_t* normal) {
    std::size_t critical_count = 0;
    for (const auto& event : events) {
        if (SchedEventCodeIsCritical(static_cast<SchedEventCode>(event.code))) {
            ++critical_count;
        }
    }
    *critical = critical_count;
    *normal = events.size() - critical_count;
}

}  // namespace


// ===========================================================================
// 粒度配置（DebugConfig）：类别掩码 + 采样位移 + 环境变量
//
// 状态全部放在本文件：`go2cpp_debug_event` 是 scheduler/sync/channel 直接
// 链接的零依赖小库，配置实现放这里可以避免新增 CMake 源文件与目标依赖。
// ===========================================================================

namespace detail {

std::atomic<std::uint32_t> g_debug_category_mask{
    static_cast<std::uint32_t>(DebugCategory::kAll)};
std::atomic<std::uint32_t> g_debug_sample_shift{0};
std::atomic<bool> g_debug_env_ready{false};

}  // namespace detail

namespace {

constexpr std::uint32_t kAllCategoryBits =
    static_cast<std::uint32_t>(DebugCategory::kAll);
/// 采样位移上限：2^16 已经把任何事件降到可忽略的频率。
constexpr std::uint32_t kMaxSampleShift = 16U;

std::mutex g_debug_config_mutex;
std::atomic<bool> g_debug_env_ok{true};
std::atomic<bool> g_debug_env_warned{false};

std::uint32_t MaskOf(const DebugConfig& config) noexcept {
    std::uint32_t mask = 0;
    if (config.lifecycle) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kLifecycle);
    }
    if (config.sched) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kSched);
    }
    if (config.park) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kPark);
    }
    if (config.primitives) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kPrimitives);
    }
    if (config.timer) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kTimer);
    }
    if (config.io) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kIo);
    }
    if (config.stacks) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kStacks);
    }
    if (config.chains) {
        mask |= static_cast<std::uint32_t>(DebugCategory::kChains);
    }
    return mask;
}

DebugConfig ConfigOf(std::uint32_t mask,
                     std::uint32_t sample_shift) noexcept {
    DebugConfig config;
    config.lifecycle =
        (mask & static_cast<std::uint32_t>(DebugCategory::kLifecycle)) != 0U;
    config.sched =
        (mask & static_cast<std::uint32_t>(DebugCategory::kSched)) != 0U;
    config.park =
        (mask & static_cast<std::uint32_t>(DebugCategory::kPark)) != 0U;
    config.primitives =
        (mask & static_cast<std::uint32_t>(DebugCategory::kPrimitives)) != 0U;
    config.timer =
        (mask & static_cast<std::uint32_t>(DebugCategory::kTimer)) != 0U;
    config.io = (mask & static_cast<std::uint32_t>(DebugCategory::kIo)) != 0U;
    config.stacks =
        (mask & static_cast<std::uint32_t>(DebugCategory::kStacks)) != 0U;
    config.chains =
        (mask & static_cast<std::uint32_t>(DebugCategory::kChains)) != 0U;
    config.sample_shift = sample_shift;
    return config;
}

/// 取下一个逗号分隔 token，去首尾空白并转小写。返回 false 表示已到末尾。
bool NextToken(const char** cursor, std::string* token) {
    const char* begin = *cursor;
    if (begin == nullptr || *begin == '\0') {
        return false;
    }
    const char* end = begin;
    while (*end != '\0' && *end != ',') {
        ++end;
    }
    const char* trimmed_begin = begin;
    while (trimmed_begin < end &&
           std::isspace(static_cast<unsigned char>(*trimmed_begin)) != 0) {
        ++trimmed_begin;
    }
    const char* trimmed_end = end;
    while (trimmed_end > trimmed_begin &&
           std::isspace(static_cast<unsigned char>(trimmed_end[-1])) != 0) {
        --trimmed_end;
    }
    token->assign(trimmed_begin, trimmed_end);
    for (char& ch : *token) {
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
    }
    *cursor = (*end == ',') ? end + 1 : end;
    return true;
}

/// 单个 token → 掩码位；未知 token 返回 false 且不改 mask。
bool ApplyCategoryToken(const std::string& token, std::uint32_t* mask) {
    if (token.empty()) {
        return true;  // 空 token（连续逗号/尾逗号）视为无操作
    }
    if (token == "all") {
        *mask = kAllCategoryBits;
        return true;
    }
    if (token == "none") {
        *mask = 0U;
        return true;
    }
    if (token == "lifecycle" || token == "g" || token == "g-lifecycle") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kLifecycle);
        return true;
    }
    if (token == "sched" || token == "scheduler" || token == "schedule") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kSched);
        return true;
    }
    if (token == "park" || token == "wake" || token == "parking") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kPark);
        return true;
    }
    if (token == "primitives" || token == "primitive" || token == "sync" ||
        token == "mutex" || token == "rwmutex" || token == "rwlock" ||
        token == "recursive" || token == "channel" || token == "pc" ||
        token == "parking_condition" || token == "cv" ||
        token == "condition_variable" || token == "waitgroup" ||
        token == "select") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kPrimitives);
        return true;
    }
    if (token == "timer" || token == "timers") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kTimer);
        return true;
    }
    if (token == "io" || token == "i/o") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kIo);
        return true;
    }
    if (token == "stacks" || token == "stack") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kStacks);
        return true;
    }
    if (token == "chains" || token == "chain" || token == "fiber-chain") {
        *mask |= static_cast<std::uint32_t>(DebugCategory::kChains);
        return true;
    }
    return false;
}

}  // namespace

const char* DebugCategoryName(DebugCategory category) noexcept {
    switch (category) {
        case DebugCategory::kNone: return "none";
        case DebugCategory::kLifecycle: return "lifecycle";
        case DebugCategory::kSched: return "sched";
        case DebugCategory::kPark: return "park";
        case DebugCategory::kPrimitives: return "primitives";
        case DebugCategory::kTimer: return "timer";
        case DebugCategory::kIo: return "io";
        case DebugCategory::kStacks: return "stacks";
        case DebugCategory::kChains: return "chains";
        case DebugCategory::kAll: return "all";
    }
    return "none";
}

bool DebugConfig::ParseCategories(const char* text, DebugConfig* out) noexcept {
    if (out == nullptr) {
        return false;
    }
    if (text == nullptr || *text == '\0') {
        *out = DebugConfig{};
        return true;
    }
    std::uint32_t mask = 0U;
    bool ok = true;
    const char* cursor = text;
    std::string token;
    while (NextToken(&cursor, &token)) {
        if (!ApplyCategoryToken(token, &mask)) {
            ok = false;
        }
    }
    *out = ConfigOf(mask, out->sample_shift);
    return ok;
}

void detail::EnsureDebugConfigEnv() noexcept {
    std::lock_guard<std::mutex> lock(g_debug_config_mutex);
    if (detail::g_debug_env_ready.load(std::memory_order_relaxed)) {
        return;
    }
    DebugConfig config;
    bool ok = true;
    const auto categories = go2cpp::config::GetEnv("GO2CPP_DEBUG_CATEGORIES");
    if (categories.has_value() && !categories->empty()) {
        ok = DebugConfig::ParseCategories(categories->c_str(), &config);
    }
    const auto shift_text = go2cpp::config::GetEnv("GO2CPP_DEBUG_SAMPLE_SHIFT");
    if (shift_text.has_value() && !shift_text->empty()) {
        char* end = nullptr;
        const unsigned long value = std::strtoul(shift_text->c_str(), &end, 10);
        if (end == shift_text->c_str() || *end != '\0' || value > kMaxSampleShift) {
            ok = false;
        } else {
            config.sample_shift = static_cast<std::uint32_t>(value);
        }
    }
    if (!ok && !g_debug_env_warned.exchange(true)) {
        std::fprintf(stderr,
                     "[go2cpp] invalid GO2CPP_DEBUG_CATEGORIES/"
                     "GO2CPP_DEBUG_SAMPLE_SHIFT value; using parsed subset\n");
    }
    detail::g_debug_sample_shift.store(config.sample_shift,
                                       std::memory_order_relaxed);
    detail::g_debug_category_mask.store(MaskOf(config),
                                        std::memory_order_release);
    g_debug_env_ok.store(ok, std::memory_order_relaxed);
    detail::g_debug_env_ready.store(true, std::memory_order_release);
}

bool DebugConfig::LoadFromEnv() noexcept {
    detail::EnsureDebugConfigEnv();
    return g_debug_env_ok.load(std::memory_order_relaxed);
}

DebugConfig DebugConfig::Get() noexcept {
    if (!detail::g_debug_env_ready.load(std::memory_order_acquire)) {
        detail::EnsureDebugConfigEnv();
    }
    return ConfigOf(
        detail::g_debug_category_mask.load(std::memory_order_relaxed),
        detail::g_debug_sample_shift.load(std::memory_order_relaxed));
}

void DebugConfig::Set(const DebugConfig& config) noexcept {
    std::lock_guard<std::mutex> lock(g_debug_config_mutex);
    std::uint32_t shift = config.sample_shift;
    if (shift > kMaxSampleShift) {
        shift = kMaxSampleShift;
    }
    detail::g_debug_sample_shift.store(shift, std::memory_order_relaxed);
    detail::g_debug_category_mask.store(MaskOf(config),
                                        std::memory_order_release);
    g_debug_env_ok.store(true, std::memory_order_relaxed);
    // 显式 Set 之后不再让环境变量覆盖配置。
    detail::g_debug_env_ready.store(true, std::memory_order_release);
}

void DebugConfig::Reset() noexcept {
    Set(DebugConfig{});
}


const char* PrimitiveReasonName(PrimitiveReasonCode reason) noexcept {
    switch (reason) {
        case PrimitiveReasonCode::kUnknown: return "kUnknown";
        case PrimitiveReasonCode::kYield: return "kYield";
        case PrimitiveReasonCode::kChannelSend: return "kChannelSend";
        case PrimitiveReasonCode::kChannelRecv: return "kChannelRecv";
        case PrimitiveReasonCode::kSelect: return "kSelect";
        case PrimitiveReasonCode::kMutex: return "kMutex";
        case PrimitiveReasonCode::kParkingCondition: return "kParkingCondition";
        case PrimitiveReasonCode::kIo: return "kIo";
        case PrimitiveReasonCode::kTimer: return "kTimer";
        case PrimitiveReasonCode::kFuture: return "kFuture";
        case PrimitiveReasonCode::kScheduler: return "kScheduler";
        case PrimitiveReasonCode::kWait: return "kWait";
        case PrimitiveReasonCode::kShutdown: return "kShutdown";
    }
    return "kUnknown";
}

const char* SchedEventCodeName(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kUnknown: return "kUnknown";
        case SchedEventCode::kParkEnter: return "kParkEnter";
        case SchedEventCode::kParkReturn: return "kParkReturn";
        case SchedEventCode::kParkRejected: return "kParkRejected";
        case SchedEventCode::kWakeRequest: return "kWakeRequest";
        case SchedEventCode::kWakeEnqueued: return "kWakeEnqueued";
        case SchedEventCode::kWakePending: return "kWakePending";
        case SchedEventCode::kWakeRejected: return "kWakeRejected";
        case SchedEventCode::kWakeBatch: return "kWakeBatch";
        case SchedEventCode::kEnqueue: return "kEnqueue";
        case SchedEventCode::kEnqueueRejected: return "kEnqueueRejected";
        case SchedEventCode::kRequeueWorker: return "kRequeueWorker";
        case SchedEventCode::kRequeueProcessor: return "kRequeueProcessor";
        case SchedEventCode::kRunQueuePush: return "kRunQueuePush";
        case SchedEventCode::kRunQueuePop: return "kRunQueuePop";
        case SchedEventCode::kRunQueueClaimOk: return "kRunQueueClaimOk";
        case SchedEventCode::kRunQueueClaimFail: return "kRunQueueClaimFail";
        case SchedEventCode::kIoWait: return "kIoWait";
        case SchedEventCode::kIoWake: return "kIoWake";
        case SchedEventCode::kIoWakeBatch: return "kIoWakeBatch";
        case SchedEventCode::kIoRead: return "kIoRead";
        case SchedEventCode::kIoWrite: return "kIoWrite";
        case SchedEventCode::kSchedulerStart: return "kSchedulerStart";
        case SchedEventCode::kSchedulerStop: return "kSchedulerStop";
        case SchedEventCode::kThreadStart: return "kThreadStart";
        case SchedEventCode::kThreadStop: return "kThreadStop";
        case SchedEventCode::kDiagnosticSuspected:
            return "kDiagnosticSuspected";
        case SchedEventCode::kDiagnosticForceWake:
            return "kDiagnosticForceWake";
        case SchedEventCode::kDiagnosticMutexUnlock:
            return "kDiagnosticMutexUnlock";
        case SchedEventCode::kMutexLock: return "kMutexLock";
        case SchedEventCode::kMutexUnlock: return "kMutexUnlock";
        case SchedEventCode::kRwLockRead: return "kRwLockRead";
        case SchedEventCode::kRwUnlockRead: return "kRwUnlockRead";
        case SchedEventCode::kRwLockWrite: return "kRwLockWrite";
        case SchedEventCode::kRwUnlockWrite: return "kRwUnlockWrite";
        case SchedEventCode::kRecursiveLock: return "kRecursiveLock";
        case SchedEventCode::kRecursiveUnlock: return "kRecursiveUnlock";
        case SchedEventCode::kCvWait: return "kCvWait";
        case SchedEventCode::kCvNotify: return "kCvNotify";
        case SchedEventCode::kChannelSend: return "kChannelSend";
        case SchedEventCode::kChannelRecv: return "kChannelRecv";
        case SchedEventCode::kChannelWake: return "kChannelWake";
        case SchedEventCode::kTimerArm: return "kTimerArm";
        case SchedEventCode::kTimerFire: return "kTimerFire";
        case SchedEventCode::kTimerCancel: return "kTimerCancel";
        case SchedEventCode::kTimerReschedule: return "kTimerReschedule";
        case SchedEventCode::kGCreated: return "kGCreated";
        case SchedEventCode::kGStarted: return "kGStarted";
        case SchedEventCode::kGResumed: return "kGResumed";
        case SchedEventCode::kGCompleted: return "kGCompleted";
        case SchedEventCode::kGFailed: return "kGFailed";
        case SchedEventCode::kGCancelled: return "kGCancelled";
        case SchedEventCode::kStealOk: return "kStealOk";
        case SchedEventCode::kStealFail: return "kStealFail";
        case SchedEventCode::kWorkerPark: return "kWorkerPark";
        case SchedEventCode::kWorkerUnpark: return "kWorkerUnpark";
        case SchedEventCode::kSysmonPass: return "kSysmonPass";
        case SchedEventCode::kTimerEnqueue: return "kTimerEnqueue";
        case SchedEventCode::kMutexFastLock: return "kMutexFastLock";
        case SchedEventCode::kChannelSendOk: return "kChannelSendOk";
        case SchedEventCode::kChannelRecvOk: return "kChannelRecvOk";
        case SchedEventCode::kChannelSelectEnter:
            return "kChannelSelectEnter";
        case SchedEventCode::kChannelSelect: return "kChannelSelect";
        case SchedEventCode::kPCWait: return "kPCWait";
        case SchedEventCode::kPCNotify: return "kPCNotify";
        case SchedEventCode::kPCNotifyAll: return "kPCNotifyAll";
        case SchedEventCode::kTimerCallback: return "kTimerCallback";
        case SchedEventCode::kParkCaptured: return "kParkCaptured";
        case SchedEventCode::kWaitGroupWait: return "kWaitGroupWait";
        case SchedEventCode::kWaitGroupDone: return "kWaitGroupDone";
        case SchedEventCode::kCvNotifyAll: return "kCvNotifyAll";
        case SchedEventCode::kWaitGroupAdd: return "kWaitGroupAdd";
    }
    return "kUnknown";
}

bool SchedEventCodeIsCritical(SchedEventCode code) noexcept {
    switch (code) {
        // wake 系列：唤醒丢失/重复唤醒是调度器最难查的一类缺陷。
        case SchedEventCode::kWakeRequest:
        case SchedEventCode::kWakeEnqueued:
        case SchedEventCode::kWakePending:
        case SchedEventCode::kWakeRejected:
        case SchedEventCode::kWakeBatch:
        // 入队/认领/ park 失败：出现即意味着状态机走了异常分支。
        case SchedEventCode::kEnqueueRejected:
        case SchedEventCode::kRunQueueClaimFail:
        case SchedEventCode::kParkRejected:
        // Doctor 的受控干预是低频且必须可追溯的事件。
        // G 终态：每个 G 只发生一次，是生命周期回溯的锚点。
        case SchedEventCode::kGCompleted:
        case SchedEventCode::kGFailed:
        case SchedEventCode::kGCancelled:
        // Doctor 的受控干预是低频且必须可追溯的事件。
        case SchedEventCode::kDiagnosticSuspected:
        case SchedEventCode::kDiagnosticForceWake:
        case SchedEventCode::kDiagnosticMutexUnlock:
            return true;
        default:
            return false;
    }
}

namespace {

/// v7：默认降采样的调度器高频事件（数值 = SchedEventCode）。
/// 只包含「同一 G 的日常搬运」码；关键事件（wake/*Rejected/claim fail/
/// G 终态）不在其中，配对与异常分支不受影响。
[[maybe_unused]] bool IsSchedHotEventCode(std::uint32_t code) noexcept {
    switch (code) {
        case 20:  // kEnqueue
        case 22:  // kRequeueWorker
        case 23:  // kRequeueProcessor
        case 30:  // kRunQueuePush
        case 31:  // kRunQueuePop
        case 32:  // kRunQueueClaimOk
        case 101: // kGStarted
        case 102: // kGResumed
            return true;
        default:
            return false;
    }
}

}  // namespace

bool EventRing::Enabled() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return true;
#else
    return false;
#endif
}

void EventRing::Record(SchedEventCode code, std::uint64_t gid,
                       std::uint64_t arg2) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // 首次调用会惰性构造注册对象并登记本线程 ring（见 RegistrationSlot）。
    (void)RegistrationSlot();
    // v7：调度器高频事件默认降采样。pc/select 场景里 enqueue/push/pop/
    // claim/resume 合计 4~8 条/op，是环形窗口被覆盖 490~1354 倍的主因；
    // 采样在**累计计数之前**返回，事件量与窗口覆盖同步下降。
    const std::uint32_t code_value = static_cast<std::uint32_t>(code);
    if (IsSchedHotEventCode(code_value)) {
        const std::uint32_t every = SchedEventSampleEvery();
        if (every > 1U) {
            std::uint32_t& counter =
                t_sched_sample_counters[code_value & 0xFFU];
            ++counter;
            if ((counter % every) != 1U) {
                return;
            }
        }
    }
    EventRecord record;
    // per-thread 序号：普通自增，无原子、无 cacheline 争用。
    record.seq = ++t_local_seq;
    record.ts_ns = NowNs();
    record.thread_id = t_thread_id;
    record.gid = gid;
    record.arg2 = arg2;
    record.code = code_value;
    record.tid = t_tid_hash;
    record.pid = t_processor_id;
    // 累计计数：环形窗口会被覆盖，覆盖率报告用进程级总量。
    // v7：写本线程分片（无跨核争用），读取时求和。
    if (t_totals != nullptr) {
        t_totals->codes[t_total_shard][code_value & 0xFFU].fetch_add(
            1, std::memory_order_relaxed);
    }
    // park/wake 事件带上当前线程的原语原因（RAII 作用域写入）。
    if (code == SchedEventCode::kParkEnter) {
        const HintSlot& hint = ParkHintSlot();
        record.arg3 = hint.reason;
        record.arg4 = hint.context;
    } else if (IsWakeCodeValue(code_value)) {
        record.arg3 = WakeHintSlot().reason;
    }
    if (SchedEventCodeIsCritical(code)) {
        WriteSlot(t_ring->critical, record, kCriticalSlots);
    } else {
        WriteSlot(t_ring->normal, record, kNormalSlots);
    }
#else
    (void)code;
    (void)gid;
    (void)arg2;
#endif
}

void EventRing::RecordTimer(SchedEventCode code, std::uint64_t timer_id,
                            std::uint64_t deadline_ns, std::uint8_t kind,
                            std::uint32_t source_gid) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // 与 Record 相同：先惰性注册本线程，保证 ring 已登记。
    (void)RegistrationSlot();
    EventRecord record;
    record.seq = ++t_local_seq;
    record.ts_ns = NowNs();
    record.thread_id = t_thread_id;
    record.gid = timer_id;
    record.arg2 = deadline_ns;
    record.code = static_cast<std::uint32_t>(code);
    record.tid = t_ring->tid.load(std::memory_order_relaxed);
    record.pid = t_processor_id;
    record.arg3 = kind;
    record.arg4 = source_gid;
    record.tid = t_tid_hash;
    if (t_totals != nullptr) {
        t_totals->codes[t_total_shard]
                       [static_cast<std::uint32_t>(code) & 0xFFU]
            .fetch_add(1, std::memory_order_relaxed);
    }
    // timer 事件走普通区：10k 级 arm 压测不应挤掉关键区里的 wake 线索。
    WriteSlot(t_ring->normal, record, kNormalSlots);
#else
    (void)code;
    (void)timer_id;
    (void)deadline_ns;
    (void)kind;
    (void)source_gid;
#endif
}

PrimitiveHintScope::PrimitiveHintScope(bool wake_hint,
                                       PrimitiveReasonCode reason,
                                       std::uint64_t context) noexcept
    : m_wake_hint(wake_hint) {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    HintSlot& slot = m_wake_hint ? WakeHintSlot() : ParkHintSlot();
    // 外层优先：已有一个未退出的原因作用域时不覆盖。
    if (slot.reason == 0) {
        m_active = true;
        m_prior_reason = static_cast<PrimitiveReasonCode>(slot.reason);
        m_prior_context = slot.context;
        slot.reason = static_cast<std::uint16_t>(reason);
        slot.context = context;
    }
#else
    (void)reason;
    (void)context;
#endif
}

PrimitiveHintScope::~PrimitiveHintScope() {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    if (!m_active) {
        return;
    }
    HintSlot& slot = m_wake_hint ? WakeHintSlot() : ParkHintSlot();
    slot.reason = static_cast<std::uint16_t>(m_prior_reason);
    slot.context = m_prior_context;
#endif
}

void EventRing::RecordSampled(SchedEventCode code, std::uint64_t gid,
                              std::uint64_t arg2,
                              std::uint32_t every) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // 全局采样位移：0 时保持调用点的采样周期不变；n>0 时周期再乘 2^n。
    std::uint32_t effective = every <= 1U ? 1U : every;
    const std::uint32_t shift = DebugConfig::SampleShift();
    if (shift > 0U) {
        const std::uint32_t cap = 0xFFFFFFFFU >> shift;
        effective = effective > cap ? 0xFFFFFFFFU : (effective << shift);
    }
    if (effective <= 1U) {
        Record(code, gid, arg2);
        return;
    }
    std::uint32_t& counter =
        t_sample_counters[static_cast<std::uint32_t>(code) & 0xFFU];
    ++counter;
    // v7：周期是 2 的幂时用位与代替除法（热路径上省 10+ ns）。
    const bool hit =
        (effective & (effective - 1U)) == 0U
            ? (counter & (effective - 1U)) == 0U
            : (counter % effective) == 0U;
    if (!hit) {
        return;
    }
    Record(code, gid, arg2);
#else
    (void)code;
    (void)gid;
    (void)arg2;
    (void)every;
#endif
}

std::uint64_t EventRing::TotalCount(SchedEventCode code) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    const std::uint32_t index = static_cast<std::uint32_t>(code) & 0xFFU;
    EventTotals& totals = GetTotals();
    std::uint64_t total = 0;
    for (auto& shard : totals.codes) {
        total += shard[index].load(std::memory_order_relaxed);
    }
    return total;
#else
    (void)code;
    return 0;
#endif
}

std::uint64_t EventRing::TotalCountAll() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    std::uint64_t total = 0;
    EventTotals& totals = GetTotals();
    for (auto& shard : totals.codes) {
        for (auto& counter : shard) {
            total += counter.load(std::memory_order_relaxed);
        }
    }
    return total;
#else
    return 0;
#endif
}

void EventRing::ResetTotals() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    EventTotals& totals = GetTotals();
    for (auto& shard : totals.codes) {
        for (auto& counter : shard) {
            counter.store(0, std::memory_order_relaxed);
        }
    }
#endif
}

void EventRing::BindProcessor(std::uint32_t pid) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    t_processor_id = pid;
#else
    (void)pid;
#endif
}

void EventRing::UnbindProcessor() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    t_processor_id = kInvalidProcessorId;
#endif
}

std::uint32_t EventRing::BoundProcessor() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return t_processor_id;
#else
    return kInvalidProcessorId;
#endif
}

void EventRing::BindTask(std::uint64_t gid) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    t_bound_task = gid;
#else
    (void)gid;
#endif
}

void EventRing::UnbindTask() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    t_bound_task = 0;
#endif
}

std::uint64_t EventRing::BoundTask() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return t_bound_task;
#else
    return 0;
#endif
}

std::size_t EventRing::ThreadCount() noexcept {
    return GetTable().count.load(std::memory_order_relaxed);
}

std::uint64_t EventRing::DroppedThreads() noexcept {
    return GetTable().dropped_threads.load(std::memory_order_relaxed);
}

std::uint64_t EventRing::PublishedEvents() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // 累计发布数本身就是单调的；用它代替旧的全局 seq 作一致性探针。
    return TotalCountAll();
#else
    return 0;
#endif
}

std::uint64_t EventRing::PublishSeq() noexcept { return PublishedEvents(); }

std::vector<EventRecord> EventRing::Snapshot(std::size_t max) {
    std::vector<EventRecord> events;
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    Table& table = GetTable();
    events.reserve(table.count.load(std::memory_order_relaxed) * 32U + 16U);
    // 锁内只拷贝 shared_ptr（保活），锁外再读槽位：Reader 读到一半线程退出
    // 也不会 UAF（此前直接读裸指针，~Registration 后可能已释放 TLS）。
    std::vector<std::shared_ptr<ThreadRing>> rings;
    {
        std::lock_guard<std::mutex> lock(table.rings_mutex);
        rings.reserve(table.count.load(std::memory_order_relaxed));
        for (auto& slot : table.rings) {
            if (slot) {
                rings.push_back(slot);
            }
        }
    }
    for (const auto& ring : rings) {
        CollectSegment(ring->normal, kNormalSlots, events);
        CollectSegment(ring->critical, kCriticalSlots, events);
    }
    std::sort(events.begin(), events.end(), EventOrderLess);
    if (max != 0U && events.size() > max) {
        events.erase(events.begin(),
                     events.end() - static_cast<std::ptrdiff_t>(max));
    }
#endif
    (void)max;
    return events;
}

EventCursor EventRing::CurrentCursor() {
    EventCursor cursor{};
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    Table& table = GetTable();
    std::vector<std::shared_ptr<ThreadRing>> rings;
    {
        std::lock_guard<std::mutex> lock(table.rings_mutex);
        rings.reserve(table.count.load(std::memory_order_relaxed));
        for (auto& slot : table.rings) {
            if (slot) {
                rings.push_back(slot);
            }
        }
    }
    for (const auto& ring : rings) {
        CollectSegmentCursor(ring->normal, kNormalSlots, &cursor);
        CollectSegmentCursor(ring->critical, kCriticalSlots, &cursor);
    }
#endif
    return cursor;
}

std::vector<EventRecord> EventRing::ReadSince(const EventCursor& cursor,
                                              std::size_t max) {
    std::vector<EventRecord> events = Snapshot(0);
    events.erase(std::remove_if(events.begin(), events.end(),
                                [&cursor](const EventRecord& event) {
                                    return !EventAfterCursor(event, cursor);
                                }),
                 events.end());
    if (max != 0U && events.size() > max) {
        // 保留最旧的 max 条：订阅端需要按全序连续推进游标，
        // 先交付新的会让中间事件永久丢失。
        events.resize(max);
    }
    return events;
}

std::vector<EventRecord> EventRing::ReadSince(std::uint64_t ts_cursor_ns,
                                              std::size_t max) {
    return ReadSince(EventCursor{ts_cursor_ns, 0, 0}, max);
}

void EventRing::Reset() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    Table& table = GetTable();
    std::vector<std::shared_ptr<ThreadRing>> rings;
    {
        std::lock_guard<std::mutex> lock(table.rings_mutex);
        for (auto& slot : table.rings) {
            if (slot) {
                rings.push_back(slot);
            }
        }
    }
    for (const auto& ring : rings) {
        ring->normal.head.store(0, std::memory_order_release);
        ring->critical.head.store(0, std::memory_order_release);
        for (auto& record : ring->normal.slots) {
            record = EventRecord{};
        }
        for (auto& record : ring->critical.slots) {
            record = EventRecord{};
        }
    }
    // 当前线程的序号归零；它线程的序号保持单调（Reset 不跨线程同步）。
    t_local_seq = 0;
#endif
}

std::string EventRing::DumpText(std::size_t max) {
    const std::uint64_t seq_start = PublishSeq();
    const std::vector<EventRecord> events = Snapshot(max);
    const std::uint64_t seq_end = PublishSeq();
    std::size_t critical_count = 0;
    std::size_t normal_count = 0;
    CountBySegment(events, &critical_count, &normal_count);
    std::size_t timer_event_count = 0;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (code == SchedEventCode::kTimerArm ||
            code == SchedEventCode::kTimerFire ||
            code == SchedEventCode::kTimerCancel ||
            code == SchedEventCode::kTimerReschedule) {
            ++timer_event_count;
        }
    }

    std::string out;
    out += "schema=go2cpp.dump.events/1\n";
    out += "version=1\n";
    out += std::string("enabled=") + (Enabled() ? "true" : "false") + "\n";
    out += "capacity=" + std::to_string(kCapacity) + "\n";
    out += "critical_capacity=" + std::to_string(kCriticalCapacity) + "\n";
    out += "total_capacity=" + std::to_string(kTotalCapacity) + "\n";
    out += "critical_policy=isolated\n";
    out += "consistency=per_call\n";
    out += "threads=" + std::to_string(ThreadCount()) + "\n";
    out += "dropped_threads=" + std::to_string(DroppedThreads()) + "\n";
    out += "seq_last=" + std::to_string(seq_end) + "\n";
    out += "seq_at_start=" + std::to_string(seq_start) + "\n";
    out += "seq_at_end=" + std::to_string(seq_end) + "\n";
    out += std::string("changed_during_dump=") +
           (seq_start != seq_end ? "true" : "false") + "\n";
    out += "event_count=" + std::to_string(events.size()) + "\n";
    out += "critical_event_count=" + std::to_string(critical_count) + "\n";
    out += "normal_event_count=" + std::to_string(normal_count) + "\n";
    out += "timer_event_count=" + std::to_string(timer_event_count) + "\n";
    AppendTotalCountersText(out);
    out += "# seq ts_ns tid code gid arg2 pid\n";
    for (const auto& event : events) {
        out += std::to_string(event.seq);
        out += ' ';
        out += std::to_string(event.ts_ns);
        out += ' ';
        out += std::to_string(event.tid);
        out += ' ';
        out += SchedEventCodeName(static_cast<SchedEventCode>(event.code));
        out += ' ';
        out += std::to_string(event.gid);
        out += ' ';
        out += std::to_string(event.arg2);
        out += ' ';
        out += std::to_string(event.pid);
        out += '\n';
    }
    return out;
}

std::string EventRing::DumpJson(std::size_t max) {
    const std::uint64_t seq_start = PublishSeq();
    const std::vector<EventRecord> events = Snapshot(max);
    const std::uint64_t seq_end = PublishSeq();
    std::size_t critical_count = 0;
    std::size_t normal_count = 0;
    CountBySegment(events, &critical_count, &normal_count);
    std::size_t timer_event_count = 0;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (code == SchedEventCode::kTimerArm ||
            code == SchedEventCode::kTimerFire ||
            code == SchedEventCode::kTimerCancel ||
            code == SchedEventCode::kTimerReschedule) {
            ++timer_event_count;
        }
    }

    std::string out = "{\"schema\":\"go2cpp.dump.events/1\",\"version\":1";
    out += ",\"enabled\":";
    out += Enabled() ? "true" : "false";
    out += ",\"capacity\":" + std::to_string(kCapacity);
    out += ",\"critical_capacity\":" + std::to_string(kCriticalCapacity);
    out += ",\"total_capacity\":" + std::to_string(kTotalCapacity);
    out += ",\"critical_policy\":\"isolated\"";
    out += ",\"consistency\":\"per_call\"";
    out += ",\"threads\":" + std::to_string(ThreadCount());
    out += ",\"dropped_threads\":" + std::to_string(DroppedThreads());
    out += ",\"seq_last\":" + std::to_string(seq_end);
    out += ",\"seq_at_start\":" + std::to_string(seq_start);
    out += ",\"seq_at_end\":" + std::to_string(seq_end);
    out += ",\"changed_during_dump\":";
    out += seq_start != seq_end ? "true" : "false";
    out += ",\"event_count\":" + std::to_string(events.size());
    out += ",\"critical_event_count\":" + std::to_string(critical_count);
    out += ",\"normal_event_count\":" + std::to_string(normal_count);
    out += ",\"timer_event_count\":" + std::to_string(timer_event_count);
    out += ",\"totals\":";
    out += TotalCountersJson();
    out += ",\"events\":[";
    bool first = true;
    for (const auto& event : events) {
        if (!first) {
            out += ',';
        }
        first = false;
        out += "{\"seq\":" + std::to_string(event.seq);
        out += ",\"ts_ns\":" + std::to_string(event.ts_ns);
        out += ",\"tid\":" + std::to_string(event.tid);
        out += ",\"thread_id\":" + std::to_string(event.thread_id);
        out += ",\"code\":" +
               JsonString(SchedEventCodeName(
                   static_cast<SchedEventCode>(event.code)));
        out += ",\"code_value\":" + std::to_string(event.code);
        out += ",\"gid\":" + std::to_string(event.gid);
        out += ",\"arg2\":" + std::to_string(event.arg2);
        // timer 事件用语义字段名暴露（非 timer 事件恒为 0，字段集合稳定）。
        const auto event_code = static_cast<SchedEventCode>(event.code);
        const bool is_timer_event =
            event_code == SchedEventCode::kTimerArm ||
            event_code == SchedEventCode::kTimerFire ||
            event_code == SchedEventCode::kTimerCancel ||
            event_code == SchedEventCode::kTimerReschedule;
        out += ",\"timer_id\":" +
               std::to_string(is_timer_event ? event.gid : 0);
        out += ",\"timer_kind\":" +
               std::to_string(is_timer_event ? event.arg3 : 0);
        out += ",\"deadline_ns\":" +
               std::to_string(is_timer_event ? event.arg2 : 0);
        out += ",\"source_gid\":" +
               std::to_string(is_timer_event ? event.arg4 : 0);
        out += ",\"pid\":" + std::to_string(event.pid);
        out += ",\"arg3\":" + std::to_string(event.arg3);
        out += ",\"arg4\":" + std::to_string(event.arg4);
        out += ",\"resource_id\":" + std::to_string(event.resource_id);
        out += ",\"target_gid\":" + std::to_string(event.target_gid);
        out += ",\"stack_id\":" + std::to_string(event.stack_id);
        out += ",\"chain_id\":" + std::to_string(event.chain_id);
        out += ",\"result\":" + std::to_string(event.result);
        out += ",\"flags\":" + std::to_string(event.flags);
        out += ",\"value\":" + std::to_string(event.value);
        out += ",\"waiters\":" + std::to_string(event.waiters);
        // park/wake 的语义原因（非 park/wake 事件为空串，字段集合稳定）。
        const bool is_park_enter = event_code == SchedEventCode::kParkEnter;
        const bool is_wake_event =
            IsWakeCodeValue(static_cast<std::uint32_t>(event.code));
        std::string primitive_name;
        std::uint64_t primitive_code = 0;
        if (is_park_enter || is_wake_event) {
            primitive_code = event.arg3;
            primitive_name = PrimitiveReasonName(
                static_cast<PrimitiveReasonCode>(event.arg3));
        }
        out += ",\"primitive_reason\":\"" + primitive_name + "\"";
        out += ",\"primitive_reason_code\":" +
               std::to_string(primitive_code);
        out += ",\"park_context\":" +
               std::to_string(is_park_enter ? event.arg4 : 0);
        out += ",\"critical\":";
        out += SchedEventCodeIsCritical(
                   static_cast<SchedEventCode>(event.code))
                   ? "true"
                   : "false";
        out += '}';
    }
    out += "]}";
    return out;
}

bool EventRing::WriteToFile(const std::string& path, bool json,
                            std::string* error, std::size_t max) {
    const std::string content = json ? DumpJson(max) : DumpText(max);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        if (error != nullptr) {
            *error = "cannot open " + path + ": " + std::strerror(errno);
        }
        return false;
    }
    stream.write(content.data(),
                 static_cast<std::streamsize>(content.size()));
    stream.flush();
    if (!stream) {
        if (error != nullptr) {
            *error = "write failed for " + path + ": " + std::strerror(errno);
        }
        return false;
    }
    return true;
}

// ===========================================================================
// 资源级历史：注册表 / 线程栈样本 / 资源事件（v3）
//
// 这些实现放在本文件而不是新 .cpp：`go2cpp_debug_event` 是 sync/channel/
// parking_condition/fiber 在 DEBUG ON 时直接链接的零依赖小库，新增源文件
// 需要改 CMake 目标列表；追加在本文件可保持构建图不变。
// ===========================================================================

namespace {

constexpr std::uint32_t kDefaultStackSampleEvery = 16;
constexpr std::uint32_t kDefaultChainSampleEvery = 8;
/// v7：资源事件记录采样周期（1/8）。只稀释非关键成功路径；阻塞/唤醒全量。
constexpr std::uint32_t kDefaultResourceEventSampleEvery = 8;
/// v7：调度器高频事件记录采样周期（1/8）。
constexpr std::uint32_t kDefaultSchedEventSampleEvery = 8;
/// v7：资源事件栈/链捕获周期（1/16，critical 同样受约束）。
constexpr std::uint32_t kDefaultResourceStackSampleEvery = 16;
constexpr std::uint32_t kDefaultResourceChainSampleEvery = 16;
/// 资源注册表容量上限：含墓碑。满时批量回收最旧的已注销条目；全是存活
/// 条目时拒绝新注册（返回 0），避免诊断设施无限吃内存。
constexpr std::size_t kMaxResourceEntries = 4096;

std::uint32_t ReadSampleEnv(const char* name, std::uint32_t fallback) noexcept {
    try {
        const auto text = go2cpp::config::GetEnv(
            name != nullptr ? std::string_view(name) : std::string_view{});
        if (!text.has_value() || text->empty()) {
            return fallback;
        }
        char* end = nullptr;
        const unsigned long value = std::strtoul(text->c_str(), &end, 10);
        if (end == text->c_str() || value == 0UL || value > 1000000UL) {
            return fallback;
        }
        return static_cast<std::uint32_t>(value);
    } catch (...) {
        // noexcept 函数：读取失败退化为默认采样周期。
        return fallback;
    }
}

std::atomic<std::uint32_t>& StackEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

std::atomic<std::uint32_t>& ChainEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

std::atomic<std::uint32_t>& ResourceEventEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

std::atomic<std::uint32_t>& SchedEventEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

std::atomic<std::uint32_t>& ResourceStackEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

std::atomic<std::uint32_t>& ResourceChainEverySlot() {
    static std::atomic<std::uint32_t> slot{0};
    return slot;
}

/// 采样周期按 2^shift 放大（v7：资源栈/链与全局位移相乘）。
[[maybe_unused]] std::uint32_t ScaleSampleEvery(std::uint32_t every,
                               std::uint32_t shift) noexcept {
    if (every <= 1U) {
        every = 1U;
    }
    if (shift == 0U) {
        return every;
    }
    const std::uint32_t cap = 0xFFFFFFFFU >> shift;
    return every > cap ? 0xFFFFFFFFU : (every << shift);
}

/// 惰性读取环境变量并缓存（与 StackSampleEvery 同模式）。
std::uint32_t LoadEvery(std::atomic<std::uint32_t>& slot, const char* name,
                        std::uint32_t fallback) noexcept {
    std::uint32_t value = slot.load(std::memory_order_relaxed);
    if (value == 0U) {
        value = ReadSampleEnv(name, fallback);
        slot.store(value, std::memory_order_relaxed);
    }
    return value;
}

/// 资源注册表：shared_mutex 保护，读多写少（每次资源事件按地址查一次）。
struct ResourceRegistry {
    mutable std::shared_mutex mutex;
    std::vector<ResourceInfo> entries; ///< 按 id 升序，含墓碑
    std::unordered_map<const void*, ResourceId> by_address; ///< 仅存活条目
    std::atomic<std::uint64_t> next_id{1};
    /// 注册表版本：任何写操作在锁内递增（release）；读路径据此校验 TLS 缓存。
    std::atomic<std::uint64_t> version{1};
    std::size_t dead_count{0}; ///< entries 中已注销条目数（受 mutex 保护）
};

/// owner 断言失败计数（只有 GO2CPP_DEBUG_OWNER_ASSERT 递增）。
std::atomic<std::uint64_t> g_owner_violations{0};


/// 地址 -> 资源 id 的线程本地直接映射缓存（8 项，无锁无分配）。
///
/// 命中条件：条目版本 == Registry().version。写操作（注册/注销/回收/重置）
/// 在锁内递增 version，因此注销后的旧 id 不会长期命中；地址复用同样因版本
/// 变化而失效。缓存只存 id，不存 ResourceInfo，避免悬垂字符串/指针。
struct AddressCacheEntry {
    std::uint64_t version{0};
    const void* address{nullptr};
    ResourceId id{0};
    bool valid{false};
};

struct AddressCache {
    AddressCacheEntry entries[8];
};

thread_local AddressCache t_address_cache;

constexpr std::size_t kAddressCacheMask = 7;

[[maybe_unused]] std::size_t AddressCacheSlot(const void* address) noexcept {
    return (reinterpret_cast<std::uintptr_t>(address) >> 4) & kAddressCacheMask;
}

[[maybe_unused]] ResourceRegistry& Registry() {
    static ResourceRegistry* registry = new ResourceRegistry();
    return *registry;
}

/// 栈样本表分片数（2 的幂）。按**帧哈希**选分片：相同调用栈仍落在同一
/// 分片（跨线程去重语义不变），不同栈分散到 16 把锁上。
constexpr std::size_t kStackShards = 16;
/// id 低位留给分片内序号（每分片最多 2^28 条，实际受全局 4096 限制）。
constexpr std::uint32_t kStackShardShift = 28U;

struct StackShard {
    mutable std::mutex mutex;
    std::vector<StackSample> samples;
    std::unordered_map<std::uint64_t, StackSampleId> by_hash;
    std::uint32_t next_local{1};
};

/// 栈样本表：相同帧序列按哈希去重，引用计数递增。
struct StackTable {
    StackShard shards[kStackShards];
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint32_t> total{0};
};

StackTable& StackSamples() {
    static StackTable* table = new StackTable();
    return *table;
}

std::uint64_t HashFrames(const std::uintptr_t* frames,
                         std::size_t count) noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t value = static_cast<std::uint64_t>(frames[i]);
        for (int byte = 0; byte < 8; ++byte) {
            hash ^= (value >> (byte * 8)) & 0xFFU;
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

std::uint32_t ThreadHash() noexcept {
    return static_cast<std::uint32_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

[[maybe_unused]] bool IsCriticalResult(ResourceResult result) noexcept {
    switch (result) {
        case ResourceResult::kBlocked:
        case ResourceResult::kWake:
        case ResourceResult::kTimeout:
        case ResourceResult::kCancelled:
        case ResourceResult::kClosed:
            return true;
        default:
            return false;
    }
}

}  // namespace

const char* ResourceKindName(ResourceKind kind) noexcept {
    switch (kind) {
        case ResourceKind::kUnknown: return "kUnknown";
        case ResourceKind::kMutex: return "kMutex";
        case ResourceKind::kRwMutex: return "kRwMutex";
        case ResourceKind::kRecursiveMutex: return "kRecursiveMutex";
        case ResourceKind::kParkingCondition: return "kParkingCondition";
        case ResourceKind::kChannel: return "kChannel";
        case ResourceKind::kWaitGroup: return "kWaitGroup";
        case ResourceKind::kConditionVariable: return "kConditionVariable";
        case ResourceKind::kTimedMutex: return "kTimedMutex";
        case ResourceKind::kSpinMutex: return "kSpinMutex";
        case ResourceKind::kFutexMutex: return "kFutexMutex";
        case ResourceKind::kIoManager: return "kIoManager";
    }
    return "kUnknown";
}

ResourceKind ParseResourceKind(const std::string& text) noexcept {
    if (text == "mutex" || text == "kMutex") return ResourceKind::kMutex;
    if (text == "rwmutex" || text == "kRwMutex") return ResourceKind::kRwMutex;
    if (text == "recursive_mutex" || text == "recursive" ||
        text == "kRecursiveMutex") {
        return ResourceKind::kRecursiveMutex;
    }
    if (text == "parking_condition" || text == "kParkingCondition") {
        return ResourceKind::kParkingCondition;
    }
    if (text == "channel" || text == "kChannel") return ResourceKind::kChannel;
    if (text == "waitgroup" || text == "kWaitGroup") {
        return ResourceKind::kWaitGroup;
    }
    if (text == "condition_variable" || text == "kConditionVariable") {
        return ResourceKind::kConditionVariable;
    }
    if (text == "timed_mutex" || text == "kTimedMutex") {
        return ResourceKind::kTimedMutex;
    }
    if (text == "spin_mutex" || text == "kSpinMutex") {
        return ResourceKind::kSpinMutex;
    }
    if (text == "futex_mutex" || text == "kFutexMutex") {
        return ResourceKind::kFutexMutex;
    }
    if (text == "io_manager" || text == "iomanager" ||
        text == "kIoManager") {
        return ResourceKind::kIoManager;
    }
    return ResourceKind::kUnknown;
}

const char* ResourceResultName(ResourceResult result) noexcept {
    switch (result) {
        case ResourceResult::kOk: return "ok";
        case ResourceResult::kBlocked: return "blocked";
        case ResourceResult::kWake: return "wake";
        case ResourceResult::kTimeout: return "timeout";
        case ResourceResult::kCancelled: return "cancelled";
        case ResourceResult::kWouldBlock: return "would_block";
        case ResourceResult::kClosed: return "closed";
        case ResourceResult::kFailed: return "failed";
    }
    return "kUnknown";
}

ResourceId RegisterResource(ResourceKind kind, const void* address,
                            const char* name) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (address == nullptr || kind == ResourceKind::kUnknown) {
        return kInvalidResourceId;
    }
    ResourceRegistry& registry = Registry();
    std::unique_lock<std::shared_mutex> lock(registry.mutex);
    const auto existing = registry.by_address.find(address);
    if (existing != registry.by_address.end()) {
        return existing->second;
    }
    if (registry.entries.size() >= kMaxResourceEntries) {
        // 满表：先批量回收已注销条目（一次 O(n)）；若全是存活条目则
        // O(1) 拒绝，避免高频临时对象（如 Channel 内部 PC）把注册路径
        // 退化成每次 O(n) 扫描。
        if (registry.dead_count == 0) {
            return kInvalidResourceId;
        }
        registry.entries.erase(
            std::remove_if(registry.entries.begin(), registry.entries.end(),
                           [](const ResourceInfo& entry) {
                               return !entry.alive;
                           }),
            registry.entries.end());
        registry.dead_count = 0;
        registry.version.fetch_add(1, std::memory_order_release);
        if (registry.entries.size() >= kMaxResourceEntries) {
            return kInvalidResourceId;
        }
    }
    const ResourceId id =
        registry.next_id.fetch_add(1, std::memory_order_relaxed);
    ResourceInfo info;
    info.id = id;
    info.kind = kind;
    info.address = address;
    info.alive = true;
    info.created_seq = EventRing::PublishedEvents();
    info.created_ts_ns = NowNs();
    if (name != nullptr && *name != '\0') {
        info.name = name;
    } else {
        info.name = std::string(ResourceKindName(kind)) + "#" + std::to_string(id);
    }
    registry.entries.push_back(info);
    registry.by_address[address] = id;
    registry.version.fetch_add(1, std::memory_order_release);
    return id;
#else
    (void)kind;
    (void)address;
    (void)name;
    return kInvalidResourceId;
#endif
}

void UnregisterResource(ResourceId id) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (id == kInvalidResourceId) {
        return;
    }
    ResourceRegistry& registry = Registry();
    std::unique_lock<std::shared_mutex> lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (entry.id != id) {
            continue;
        }
        if (!entry.alive) {
            return;
        }
        entry.alive = false;
        entry.destroyed_seq = EventRing::PublishedEvents();
        entry.destroyed_ts_ns = NowNs();
        registry.by_address.erase(entry.address);
        ++registry.dead_count;
        registry.version.fetch_add(1, std::memory_order_release);
        return;
    }
#else
    (void)id;
#endif
}

void UnregisterResourceByAddress(const void* address) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (address == nullptr) {
        return;
    }
    ResourceRegistry& registry = Registry();
    std::unique_lock<std::shared_mutex> lock(registry.mutex);
    const auto it = registry.by_address.find(address);
    if (it == registry.by_address.end()) {
        return;
    }
    const ResourceId id = it->second;
    registry.by_address.erase(it);
    for (auto& entry : registry.entries) {
        if (entry.id == id) {
            entry.alive = false;
            entry.destroyed_seq = EventRing::PublishedEvents();
            entry.destroyed_ts_ns = NowNs();
            ++registry.dead_count;
        registry.version.fetch_add(1, std::memory_order_release);
            break;
        }
    }
#else
    (void)address;
#endif
}

bool LookupResource(ResourceId id, ResourceInfo* out) {
#if GO2CPP_DEBUG_RESOURCES
    if (out == nullptr || id == kInvalidResourceId) {
        return false;
    }
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    for (const auto& entry : registry.entries) {
        if (entry.id == id) {
            *out = entry;
            return true;
        }
    }
    return false;
#else
    (void)id;
    (void)out;
    return false;
#endif
}

const void* LookupResourceAddress(ResourceId id) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (id == kInvalidResourceId) {
        return nullptr;
    }
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    // 快速路径：id 从 1 起递增且墓碑保留，通常 entries[id-1].id == id。
    if (id <= registry.entries.size() &&
        registry.entries[id - 1U].id == id) {
        const ResourceInfo& entry = registry.entries[id - 1U];
        return entry.alive ? entry.address : nullptr;
    }
    for (const auto& entry : registry.entries) {
        if (entry.id == id) {
            return entry.alive ? entry.address : nullptr;
        }
    }
    return nullptr;
#else
    (void)id;
    return nullptr;
#endif
}

ResourceId FindResourceByAddress(const void* address) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (address == nullptr) {
        return kInvalidResourceId;
    }
    ResourceRegistry& registry = Registry();
    const std::uint64_t version =
        registry.version.load(std::memory_order_acquire);
    AddressCacheEntry& slot =
        t_address_cache.entries[AddressCacheSlot(address)];
    if (slot.valid && slot.version == version && slot.address == address) {
        return slot.id;
    }
    ResourceId id = kInvalidResourceId;
    {
        std::shared_lock<std::shared_mutex> lock(registry.mutex);
        const auto it = registry.by_address.find(address);
        if (it != registry.by_address.end()) {
            id = it->second;
        }
    }
    slot.version = version;
    slot.address = address;
    slot.id = id;
    slot.valid = true;
    return id;
#else
    (void)address;
    return kInvalidResourceId;
#endif
}

std::vector<ResourceInfo> SnapshotResources() {
#if GO2CPP_DEBUG_RESOURCES
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    return registry.entries;
#else
    return {};
#endif
}

std::size_t ResourceAliveCount() noexcept {
#if GO2CPP_DEBUG_RESOURCES
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    std::size_t alive = 0;
    for (const auto& entry : registry.entries) {
        if (entry.alive) {
            ++alive;
        }
    }
    return alive;
#else
    return 0;
#endif
}

void ResetResourceRegistry() noexcept {
#if GO2CPP_DEBUG_RESOURCES
    ResourceRegistry& registry = Registry();
    std::unique_lock<std::shared_mutex> lock(registry.mutex);
    registry.entries.clear();
    registry.by_address.clear();
    registry.next_id.store(1, std::memory_order_relaxed);
    registry.version.store(1, std::memory_order_release);
#endif
}

void SetResourceOwner(ResourceId id, std::uint64_t gid) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (id == kInvalidResourceId) {
        return;
    }
    ResourceRegistry& registry = Registry();
    std::unique_lock<std::shared_mutex> lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (entry.id != id) {
            continue;
        }
        if (!entry.alive) {
            return;
        }
        entry.owner_gid = gid;
        entry.owner_seq = EventRing::PublishedEvents();
        entry.owner_ts_ns = NowNs();
        ++entry.owner_sets;
        return;
    }
#else
    (void)id;
    (void)gid;
#endif
}

ResourceOwnerState CheckResourceOwner(ResourceId id,
                                      std::uint64_t gid) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (id == kInvalidResourceId) {
        return ResourceOwnerState::kUnknown;
    }
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    for (const auto& entry : registry.entries) {
        if (entry.id != id) {
            continue;
        }
        if (!entry.alive || entry.owner_gid == 0) {
            return ResourceOwnerState::kUnknown;
        }
        return entry.owner_gid == gid ? ResourceOwnerState::kMatch
                                      : ResourceOwnerState::kMismatch;
    }
    return ResourceOwnerState::kUnknown;
#else
    (void)id;
    (void)gid;
    return ResourceOwnerState::kUnknown;
#endif
}

std::uint64_t ResourceOwnerViolations() noexcept {
#if GO2CPP_DEBUG_RESOURCES
    return g_owner_violations.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

void AssertResourceOwner(ResourceId id, std::uint64_t gid) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    if (CheckResourceOwner(id, gid) == ResourceOwnerState::kMismatch) {
        g_owner_violations.fetch_add(1, std::memory_order_relaxed);
    }
#else
    (void)id;
    (void)gid;
#endif
}

LeakScanResult ScanLeakedResources(std::vector<ResourceInfo>* out,
                                   std::size_t max_entries,
                                   std::uint64_t min_age_ns) noexcept {
    LeakScanResult result;
#if GO2CPP_DEBUG_RESOURCES
    ResourceRegistry& registry = Registry();
    std::shared_lock<std::shared_mutex> lock(registry.mutex);
    result.scanned = registry.entries.size();
    for (const auto& entry : registry.entries) {
        if (entry.alive) {
            ++result.alive;
        }
    }
    if (out != nullptr) {
        out->clear();
        out->reserve(std::min(max_entries, result.alive));
    }
    const std::uint64_t now = NowNs();
    for (const auto& entry : registry.entries) {
        if (!entry.alive) {
            continue;
        }
        const std::uint64_t age_ns =
            now >= entry.created_ts_ns ? now - entry.created_ts_ns : 0;
        if (age_ns < min_age_ns) {
            continue;
        }
        ++result.leaked;
        if (out != nullptr && out->size() < max_entries) {
            out->push_back(entry);
        }
    }
    result.reported = out != nullptr ? out->size() : 0;
    result.truncated = result.reported < result.leaked;
#else
    (void)out;
    (void)max_entries;
    (void)min_age_ns;
#endif
    return result;
}

std::uint32_t StackSampleEvery() noexcept {
    std::atomic<std::uint32_t>& slot = StackEverySlot();
    std::uint32_t value = slot.load(std::memory_order_relaxed);
    if (value == 0) {
        value = ReadSampleEnv("GO2CPP_DEBUG_STACK_SAMPLE",
                              kDefaultStackSampleEvery);
        slot.store(value, std::memory_order_relaxed);
    }
    return value;
}

std::uint32_t FiberChainSampleEvery() noexcept {
    std::atomic<std::uint32_t>& slot = ChainEverySlot();
    std::uint32_t value = slot.load(std::memory_order_relaxed);
    if (value == 0) {
        value = ReadSampleEnv("GO2CPP_DEBUG_FIBER_CHAIN_SAMPLE",
                              kDefaultChainSampleEvery);
        slot.store(value, std::memory_order_relaxed);
    }
    return value;
}

void SetDebugCaptureSampleEvery(std::uint32_t stack_every,
                                std::uint32_t chain_every) noexcept {
    StackEverySlot().store(stack_every == 0 ? kDefaultStackSampleEvery
                                            : stack_every,
                           std::memory_order_relaxed);
    ChainEverySlot().store(chain_every == 0 ? kDefaultChainSampleEvery
                                            : chain_every,
                           std::memory_order_relaxed);
}

std::uint32_t ResourceEventSampleEvery() noexcept {
    return LoadEvery(ResourceEventEverySlot(), "GO2CPP_DEBUG_RESOURCE_SAMPLE",
                     kDefaultResourceEventSampleEvery);
}

std::uint32_t SchedEventSampleEvery() noexcept {
    return LoadEvery(SchedEventEverySlot(), "GO2CPP_DEBUG_SCHED_SAMPLE",
                     kDefaultSchedEventSampleEvery);
}

/// 是否已安装回放录制汇（定义在本文件后部的回放区）。
bool ReplayRecordingActive() noexcept;

bool ResourceEventWanted(SchedEventCode code, ResourceResult result,
                         bool critical) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // 回放录制要求事件流完整：只要安装了 sink 就关闭采样，保证回放
    // 序列与真实操作一一对应（诊断采样只影响 dump 视图）。
    if (ReplayRecordingActive()) {
        return true;
    }
    // 关键结果（阻塞/唤醒/超时/取消/关闭）与 park 捕获不受采样影响：
    // park/wake/lock/unlock 的配对语义必须完整。
    if (critical || IsCriticalResult(result) ||
        code == SchedEventCode::kParkCaptured) {
        return true;
    }
    const std::uint32_t every = ResourceEventSampleEvery();
    if (every <= 1U) {
        return true;
    }
    std::uint32_t& counter =
        t_resource_sample_counters[static_cast<std::uint32_t>(code) & 0xFFU];
    ++counter;
    return (counter % every) == 1U;
#else
    // REPLAY-only 构建：事件必须全量转发给录制汇，不能因诊断采样缺失。
    (void)code;
    (void)result;
    (void)critical;
    return true;
#endif
}

std::uint32_t ResourceStackSampleEvery() noexcept {
    return LoadEvery(ResourceStackEverySlot(),
                     "GO2CPP_DEBUG_RESOURCE_STACK_SAMPLE",
                     kDefaultResourceStackSampleEvery);
}

std::uint32_t ResourceChainSampleEvery() noexcept {
    return LoadEvery(ResourceChainEverySlot(),
                     "GO2CPP_DEBUG_RESOURCE_CHAIN_SAMPLE",
                     kDefaultResourceChainSampleEvery);
}

void SetDebugEventSampleEvery(std::uint32_t resource_every,
                              std::uint32_t sched_every) noexcept {
    ResourceEventEverySlot().store(
        resource_every == 0 ? kDefaultResourceEventSampleEvery : resource_every,
        std::memory_order_relaxed);
    SchedEventEverySlot().store(
        sched_every == 0 ? kDefaultSchedEventSampleEvery : sched_every,
        std::memory_order_relaxed);
}

void SetDebugResourceCaptureSampleEvery(std::uint32_t stack_every,
                                        std::uint32_t chain_every) noexcept {
    ResourceStackEverySlot().store(
        stack_every == 0 ? kDefaultResourceStackSampleEvery : stack_every,
        std::memory_order_relaxed);
    ResourceChainEverySlot().store(
        chain_every == 0 ? kDefaultResourceChainSampleEvery : chain_every,
        std::memory_order_relaxed);
}

namespace {

/// 栈捕获核心：`every` 已包含全局位移等所有放大因子。
/// 采样相位是「第 1 次必命中」：低频调用（< every 次）全部保留原始栈。
[[maybe_unused]] StackSampleId CaptureStackSampleImpl(std::uint64_t gid, std::uint32_t every,
                                     std::uint32_t& sample_counter) noexcept {
    (void)sample_counter;  // 非 Linux 平台不采样；参数仅为跨平台签名统一。
#if defined(__linux__)
    ++sample_counter;
    if (every > 1U && (sample_counter % every) != 1U) {
        return 0;
    }
    void* buffer[kMaxStackFrames] = {};
    const int frames = ::backtrace(buffer, static_cast<int>(kMaxStackFrames));
    if (frames <= 0) {
        return 0;
    }
    int skip = 2; // backtrace 自身 + CaptureStackSampleImpl
    if (skip >= frames) {
        skip = frames - 1;
    }
    const int count = frames - skip;
    if (count <= 0) {
        return 0;
    }
    std::uintptr_t addresses[kMaxStackFrames] = {};
    for (int i = 0; i < count; ++i) {
        addresses[i] = reinterpret_cast<std::uintptr_t>(buffer[skip + i]);
    }
    const std::uint64_t hash =
        HashFrames(addresses, static_cast<std::size_t>(count));
    StackTable& table = StackSamples();
    const std::size_t shard_index =
        static_cast<std::size_t>(hash) & (kStackShards - 1U);
    StackShard& shard = table.shards[shard_index];
    std::lock_guard<std::mutex> lock(shard.mutex);
    const auto found = shard.by_hash.find(hash);
    if (found != shard.by_hash.end()) {
        for (StackSample& sample : shard.samples) {
            if (sample.id != found->second) {
                continue;
            }
            if (sample.frame_count == static_cast<std::uint32_t>(count) &&
                std::memcmp(sample.frames.data(), addresses,
                            sizeof(std::uintptr_t) *
                                static_cast<std::size_t>(count)) == 0) {
                ++sample.refs;
                return sample.id;
            }
            break;
        }
    }
    if (table.total.load(std::memory_order_relaxed) >= kMaxStackSamples) {
        table.dropped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    StackSample sample;
    const std::uint32_t local = shard.next_local++;
    sample.id = ((static_cast<std::uint32_t>(shard_index) + 1U)
                 << kStackShardShift) |
                local;
    sample.thread_id = ThreadHash();
    sample.gid = gid;
    sample.ts_ns = NowNs();
    sample.frame_count = static_cast<std::uint32_t>(count);
    sample.refs = 1;
    for (int i = 0; i < count; ++i) {
        sample.frames[static_cast<std::size_t>(i)] = addresses[i];
    }
    shard.samples.push_back(sample);
    shard.by_hash[hash] = sample.id;
    table.total.fetch_add(1, std::memory_order_relaxed);
    return sample.id;
#else
    (void)gid;
    (void)every;
    return 0;
#endif
}

}  // namespace

/// 显式捕获（park/调度路径与测试）的采样计数器；与资源路径分开，
/// 避免两条调用链的相位互相推进。
thread_local std::uint32_t t_direct_stack_counter = 0;
/// 资源事件栈捕获的采样计数器（独立相位）。
thread_local std::uint32_t t_resource_stack_counter = 0;

StackSampleId CaptureStackSample(std::uint64_t gid, bool critical) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP && defined(__linux__)
    // 粒度开关：stacks 关闭时不做 backtrace、不加锁、不建样本。
    if (!DebugConfig::Enabled(DebugCategory::kStacks)) {
        return 0;
    }
    // 显式 critical 捕获保持「总是捕获」（公开 API 语义，测试与 park
    // 诊断依赖它）；降采样只作用于非 critical 与资源事件路径。
    const std::uint32_t every =
        critical ? 1U
                 : ScaleSampleEvery(StackSampleEvery(),
                                    DebugConfig::SampleShift());
    return CaptureStackSampleImpl(gid, every, t_direct_stack_counter);
#else
    (void)gid;
    (void)critical;
    return 0;
#endif
}

StackSampleId CaptureStackSampleForResource(std::uint64_t gid,
                                            bool critical) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP && defined(__linux__)
    // v7：资源事件走独立周期，critical（park/阻塞/唤醒）也受采样约束。
    // 这是 FULL 配置下每条 Mutex ok 事件都 backtrace 的直接解药。
    (void)critical;
    if (!DebugConfig::Enabled(DebugCategory::kStacks)) {
        return 0;
    }
    const std::uint32_t every = ScaleSampleEvery(
        ResourceStackSampleEvery(), DebugConfig::SampleShift());
    return CaptureStackSampleImpl(gid, every, t_resource_stack_counter);
#else
    (void)gid;
    (void)critical;
    return 0;
#endif
}

bool LookupStackSample(StackSampleId id, StackSample* out) {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    if (out == nullptr || id == 0) {
        return false;
    }
    const std::uint32_t shard_code = id >> kStackShardShift;
    if (shard_code == 0U || shard_code > kStackShards) {
        return false;
    }
    StackShard& shard = StackSamples().shards[shard_code - 1U];
    std::lock_guard<std::mutex> lock(shard.mutex);
    for (const StackSample& sample : shard.samples) {
        if (sample.id == id) {
            *out = sample;
            return true;
        }
    }
    return false;
#else
    (void)id;
    (void)out;
    return false;
#endif
}

std::vector<StackFrameInfo> ResolveStackSample(StackSampleId id) {
    std::vector<StackFrameInfo> frames;
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP && defined(__linux__)
    StackSample sample;
    if (!LookupStackSample(id, &sample)) {
        return frames;
    }
    frames.reserve(sample.frame_count);
    for (std::uint32_t i = 0; i < sample.frame_count; ++i) {
        StackFrameInfo info;
        info.address = sample.frames[i];
        Dl_info dl{};
        if (::dladdr(reinterpret_cast<void*>(info.address), &dl) != 0) {
            if (dl.dli_sname != nullptr) {
                info.symbol = dl.dli_sname;
            }
            if (dl.dli_fname != nullptr) {
                info.module = dl.dli_fname;
            }
            info.offset = info.address -
                          reinterpret_cast<std::uintptr_t>(dl.dli_fbase);
            info.resolved = !info.symbol.empty();
        }
        frames.push_back(std::move(info));
    }
#else
    (void)id;
#endif
    return frames;
}

std::size_t StackSampleCount() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return StackSamples().total.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

std::uint64_t StackSampleDropped() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return StackSamples().dropped.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

void ResetStackSamples() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    StackTable& table = StackSamples();
    for (auto& shard : table.shards) {
        std::lock_guard<std::mutex> lock(shard.mutex);
        shard.samples.clear();
        shard.by_hash.clear();
        shard.next_local = 1;
    }
    table.total.store(0, std::memory_order_relaxed);
    table.dropped.store(0, std::memory_order_relaxed);
#endif
}

namespace {

/// 回放录制汇（未安装时热路径只有一次 acquire 读）。
std::atomic<ResourceReplaySink> g_resource_replay_sink{nullptr};
std::atomic<void*> g_resource_replay_user{nullptr};
std::mutex g_resource_replay_mutex;
/// 在途回调计数：`SetResourceReplaySink(nullptr, ...)` 清空 sink 后等待它
/// 归零才返回，保证 `Recorder` 析构后不会再有回调进入（P2-09 #2）。
/// 计数窗口只覆盖「复核 sink -> 调用回调」，不含写事件环，避免把落盘/回环
/// 耗时算进卸载等待。
std::atomic<std::uint32_t> g_resource_replay_inflight{0};
std::mutex g_resource_replay_inflight_mutex;
std::condition_variable g_resource_replay_inflight_cv;
/// 录制构建中把「录制文件写入」与「事件环写入」串行化：两路必须同序，
/// 否则 `--view history`（事件环）无法与回放序列逐条对照。
std::mutex g_resource_record_mutex;

/// 在途回调守卫：构造时登记，析构时注销；`Leave()` 可提前注销。
///
/// 为什么需要它：事件线程读到非空 sink 后、真正调用回调前存在一个窗口；
/// 卸载方若在这个窗口里清空 sink 并直接返回，`Recorder` 已析构而回调仍会
/// 进入（use-after-free）。守卫让「已经决定调用」的线程在卸载方等待的计数
/// 里可见，卸载方等计数归零再返回，保证析构返回后没有回调再进入。
class ReplayInflightGuard {
public:
    ReplayInflightGuard() noexcept {
        g_resource_replay_inflight.fetch_add(1, std::memory_order_acq_rel);
    }

    ~ReplayInflightGuard() { Leave(); }

    ReplayInflightGuard(const ReplayInflightGuard&) = delete;
    ReplayInflightGuard& operator=(const ReplayInflightGuard&) = delete;

    /// 注销（幂等）。最后一个回调退出时唤醒等待中的卸载方。
    void Leave() noexcept {
        if (left_) {
            return;
        }
        left_ = true;
        if (g_resource_replay_inflight.fetch_sub(
                1, std::memory_order_acq_rel) == 1) {
            // 减到 0 后必须持锁 notify，否则等待方可能错过这次唤醒。
            std::lock_guard<std::mutex> lock(g_resource_replay_inflight_mutex);
            g_resource_replay_inflight_cv.notify_all();
        }
    }

private:
    bool left_{false};
};

/// 等待所有已登记的回调退出（仅卸载方调用，调用时持有
/// `g_resource_replay_mutex`）。
void WaitResourceReplayDrained() noexcept {
    std::unique_lock<std::mutex> lock(g_resource_replay_inflight_mutex);
    g_resource_replay_inflight_cv.wait(lock, []() noexcept {
        return g_resource_replay_inflight.load(std::memory_order_acquire) == 0;
    });
}

}  // namespace

bool ReplayRecordingActive() noexcept {
    return g_resource_replay_sink.load(std::memory_order_relaxed) != nullptr;
}

void SetResourceReplaySink(ResourceReplaySink sink, void* user) noexcept {
    std::lock_guard<std::mutex> lock(g_resource_replay_mutex);
    if (sink == nullptr) {
        // P2-09 #2：先清 sink 阻止新回调进入，再等在途回调退出，最后清 user。
        // 顺序不能反：若先清 user，已进入分发路径的线程会拿到悬空 user
        // （Recorder 此时可能已被析构）；只有等在途计数归零后，旧 user 才
        // 保证不再被任何回调读取。返回后不会再有回调进入。
        g_resource_replay_sink.store(nullptr, std::memory_order_release);
        WaitResourceReplayDrained();
        g_resource_replay_user.store(nullptr, std::memory_order_relaxed);
        return;
    }
    g_resource_replay_user.store(user, std::memory_order_relaxed);
    g_resource_replay_sink.store(sink, std::memory_order_release);
}

ResourceReplaySink GetResourceReplaySink(void** user) noexcept {
    if (user != nullptr) {
        *user = g_resource_replay_user.load(std::memory_order_relaxed);
    }
    return g_resource_replay_sink.load(std::memory_order_acquire);
}

void RecordResourceEvent(const ResourceEventRecord& event) noexcept {
#if GO2CPP_DEBUG_RESOURCES
    // 类别过滤：直接调用本 API 的路径（宏不经过）也要生效。
    if (!DebugConfig::Enabled(DebugCategoryOf(event.code))) {
        return;
    }
    const auto write_ring = [&event]() {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        (void)RegistrationSlot();
        const std::uint32_t code_value =
            static_cast<std::uint32_t>(event.code);
        const bool critical =
            IsCriticalResult(event.result) ||
            event.code == SchedEventCode::kParkCaptured;
        // 采样已在 `ResourceEventWanted()`（宏内、结构体构造之前）完成；
        // 走宏的 27 个插桩点在 7/8 的情况下零构造、零调用。直接调用本函数
        // 的路径（fiber 的 kParkCaptured、IO 与测试）不采样：它们要么关键、
        // 要么低频。
        EventRecord record;
        record.seq = ++t_local_seq;
        record.ts_ns = NowNs();
        record.thread_id = t_thread_id;
        record.gid = event.actor_gid;
        record.arg2 = event.arg2;
        record.code = code_value;
        record.tid = t_tid_hash;
        record.pid = t_processor_id;
        record.resource_id = event.resource_id;
        record.target_gid = event.target_gid;
        record.result = static_cast<std::uint32_t>(event.result);
        record.flags = event.flags;
        record.chain_id = event.chain_id;
        record.value = event.value;
        record.waiters = event.waiters;
        if (event.code == SchedEventCode::kParkCaptured) {
            const HintSlot& hint = ParkHintSlot();
            record.arg3 = hint.reason;
            record.arg4 = hint.context;
        }
        // v7：资源路径独立采样周期，critical 同样受约束（STACK_SAMPLE=1
        // 不再意味着「每条 Mutex ok 事件都 backtrace」）。
        record.stack_id =
            CaptureStackSampleForResource(event.actor_gid, critical);
        if (!critical && record.stack_id != 0) {
            record.flags |= kResourceFlagStackSampled;
        }
        if (t_totals != nullptr) {
            t_totals->codes[t_total_shard][code_value & 0xFFU].fetch_add(
                1, std::memory_order_relaxed);
        }
        // v7.1（P1 修复）：资源事件一律写**关键区**。
        // 此前写普通区，300 条普通噪声就能把 Mutex 慢路径的 lock(blocked)
        // 与 unlock(wake) 冲掉，造成「有 wake 无 lock」的假配对失败。
        // 资源事件本身已按 1/8 采样，与 wake 系列共享保留窗口符合
        // 「异常/交接分支优先保留」的设计目标。
        WriteSlot(t_ring->critical, record, kCriticalSlots);
#endif
    };
    // 回放录制：先转发再写环（录制顺序更接近决定点；栈捕获较慢，放在后面）。
    ResourceReplaySink sink =
        g_resource_replay_sink.load(std::memory_order_acquire);
    if (sink != nullptr) {
        // P2-09 #2：先登记在途再复核 sink。卸载方清空 sink 后等待计数归零；
        // 这里二次读到空说明卸载已开始，直接写环退出。二次读到非空时，user
        // 在 `inflight.Leave()` 之前不会被卸载方清空，因此回调拿到的 user
        // 一定仍有效（见 SetResourceReplaySink）。
        ReplayInflightGuard inflight;
        sink = g_resource_replay_sink.load(std::memory_order_acquire);
        if (sink != nullptr) {
            void* user =
                g_resource_replay_user.load(std::memory_order_relaxed);
            // 文件与事件环在同一临界区写入：两个并发原语事件在两路里的相对
            // 顺序一致，`--view history` 与回放序列才能逐条比较。
            std::lock_guard<std::mutex> lock(g_resource_record_mutex);
            sink(user, event);
            // 回调已返回即可退出在途窗口：写事件环不再读 sink/user，但仍在
            // 同一临界区内与回调保持同序。
            inflight.Leave();
            write_ring();
            return;
        }
    }
    write_ring();
#else
    (void)event;
#endif  // GO2CPP_DEBUG_RESOURCES
}


}  // namespace go2cpp::debug
