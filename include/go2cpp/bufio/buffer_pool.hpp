/**
 * @file buffer_pool.hpp
 * @brief `bufio::BufferPool`：固定块大小的缓冲池，供 `Reader`/`Writer` 复用。
 *
 * @details **它解决的问题**：`Reader`/`Writer` 每实例持有
 *   `std::vector<std::uint8_t>` 缓冲，构造一次堆分配、析构一次释放。高连接数
 *   服务（accept → 每连接一个 Reader/Writer）下，这块分配/释放落在热路径上，
 *   而块大小固定（默认 4096 B），天然适合池化。
 *
 *   **与 Go/Rust/folly 的关系**：Go `bufio.NewReader` 每个 Reader 一次
 *   `make([]byte)`；Rust `BufReader` 每个实例 `Box<[u8]>`；folly `IOBuf`
 *   有 `createCombined`/arena 复用。本类把「块分配」从连接生命周期里拿出来，
 *   形状借鉴 folly 的 free-list，但不做链式 buffer、不做引用计数。
 *
 *   **线程模型**：`Acquire`/`Release`/统计访问全部由内部 `std::mutex`
 *   保护，可跨线程共享；`Reader`/`Writer` 自身仍不是线程安全的。
 *
 *   **不变量**：
 *   - `block_size()` 恒 `>= kMinBufferSize`（构造时经 `ClampBufferSize`）；
 *   - 池中每块大小恒等于 `block_size()`；大小不符的归还直接丢弃；
 *   - `free_blocks() <= max_free()`；
 *   - `allocations()` 是「池空时新分配」累计次数，`reuses()` 是「命中空闲块」
 *     累计次数；两者之和等于 `Acquire()` 成功调用次数。
 *
 * ## 边界与陷阱
 * - 复用块**不清零**：`Reader` 只写 `[m_w, end)` 并只读 `[m_r, m_w)`，不依赖
 *   初值；若调用方直接拿 `Acquire()` 的块当「全零缓冲」用，需自行清零。
 * - 池生命周期必须覆盖所有借用它的 `Reader`/`Writer`；析构顺序反了会悬空。
 * - `max_free == 0` 会被提升到 1：池至少保留一块，否则「池化」名不副实。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

#include "go2cpp/bufio/limits.hpp"

namespace go2cpp::bufio {

/// 默认空闲块上限：64 × 4 KiB = 256 KiB 常驻（够 64 连接的常见服务）。
inline constexpr std::size_t kDefaultPoolBlocks = 64;

/**
 * @brief 固定块大小的线程安全缓冲池。
 *
 * @details 用法：池的生命周期覆盖工作线程；`Reader(source, pool)` /
 *   `Writer(destination, pool)` 构造时取块、析构时归还。
 *
 * ## 步骤（Acquire）
 * step1. 加锁；有空闲块则弹出一块、`reuses += 1`，解锁后返回；
 * step2. 空闲表为空则 `allocations += 1`，解锁后新分配一块零初始化缓冲。
 *
 * ## 步骤（Release）
 * step1. 加锁；块大小不符（被调用方扩过容）直接丢弃，避免污染池；
 * step2. 空闲表已满则丢弃（多出来的块交给 allocator 释放）；
 * step3. 否则把块移入空闲表，供下一次 `Acquire` 复用。
 */
class BufferPool {
public:
    /**
     * @brief 构造缓冲池。
     * @param block_size 每块字节数；小于 `kMinBufferSize` 时提升到 16。
     * @param max_free 空闲块上限；`0` 会被提升到 1。
     */
    explicit BufferPool(std::size_t block_size = kDefaultBufferSize,
                        std::size_t max_free = kDefaultPoolBlocks)
        : m_block_size(detail::ClampBufferSize(block_size)),
          m_max_free(max_free == 0 ? 1 : max_free) {}

    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;

    /**
     * @brief 取一块缓冲（空闲块优先，否则新分配）。
     * @return 大小恒为 `block_size()` 的缓冲；复用块内容不保证为零。
     */
    std::vector<std::uint8_t> Acquire() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_free.empty()) {
                std::vector<std::uint8_t> block = std::move(m_free.back());
                m_free.pop_back();
                ++m_reuses;
                return block;
            }
            ++m_allocations;
        }
        return std::vector<std::uint8_t>(m_block_size);
    }

    /**
     * @brief 归还一块缓冲。
     * @param block 由 `Acquire()` 得到的块；大小不符或池已满时直接丢弃。
     * @note `noexcept`：归还失败不应影响连接收尾路径。
     */
    void Release(std::vector<std::uint8_t> block) noexcept {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (block.size() != m_block_size) {
            return;
        }
        if (m_free.size() >= m_max_free) {
            return;
        }
        m_free.push_back(std::move(block));
    }

    /// 每块字节数（构造时钳制，之后不变）。
    std::size_t block_size() const noexcept { return m_block_size; }

    /// 空闲块上限。
    std::size_t max_free() const noexcept { return m_max_free; }

    /// 当前空闲块数（加锁读取）。
    std::size_t free_blocks() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_free.size();
    }

    /// 累计「池空时新分配」次数（加锁读取）。
    std::size_t allocations() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_allocations;
    }

    /// 累计「命中空闲块」次数（加锁读取）。
    std::size_t reuses() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reuses;
    }

private:
    std::size_t m_block_size;              ///< 块大小；构造钳制，Acquire/Release 校验
    std::size_t m_max_free;                ///< 空闲块上限；Release 检查
    mutable std::mutex m_mutex;            ///< 保护 m_free/m_allocations/m_reuses
    std::vector<std::vector<std::uint8_t>> m_free;  ///< 空闲块栈（LIFO，热块优先复用）
    std::size_t m_allocations{0};          ///< 新分配累计；Acquire 写、allocations() 读
    std::size_t m_reuses{0};               ///< 复用累计；Acquire 写、reuses() 读
};

}  // namespace go2cpp::bufio
