#pragma once

/**
 * @file send_buffer.hpp
 * @brief RPC 发送侧的线程本地线缓冲：按需增长、不初始化，避免每帧分配。
 *
 * @details 动机来自 Thrift `TBinaryProtocol` 直写 transport 与 gRPC 每 transport
 *          一个写缓冲的结构：编码结果只应存在一份。`frame::FrameCodec::EncodeInto`
 *          已支持把整帧写进调用方缓冲（`include/go2cpp/frame/frame_codec.hpp:457`），
 *          本类只是给它一个可复用的存放处。
 *
 *          用 `new[]` 而不是 `std::vector::resize`：后者对新增元素做值初始化
 *          （整块 memset），在 4 MiB 流帧上等于把省下的拷贝又还回去。
 *
 * @note 线程本地实例，不可跨线程共享；容量只增不减（单帧上限由帧层
 *       `kMaxFrameSize` 约束，单线程最多一份）。
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

namespace go2cpp::rpc::detail {

/// @brief 单线程可复用的发送缓冲。
class SendBuffer {
   public:
    /**
     * @brief 保证容量 ≥ need 并返回可写指针。
     *
     * @param need [in] 需要的字节数；0 合法。
     * @return 容量足够的缓冲区首地址；分配失败返回 nullptr，调用方**必须**回退
     *         到旧编码路径，不得解引用空指针。
     *
     * ## 并发/失败语义
     * - 仅限当前线程调用（实例是 thread_local，不提供同步）。
     * - 失败时原缓冲保持不变（`unique_ptr` 交换提供强保证）。
     */
    std::uint8_t* Ensure(std::size_t need) {
        if (m_capacity >= need) {
            return m_data.get();
        }
        const std::size_t next = need < kMinCapacity ? kMinCapacity : need;
        std::unique_ptr<std::uint8_t[]> fresh(new (std::nothrow) std::uint8_t[next]);
        if (!fresh) {
            return nullptr;
        }
        m_data = std::move(fresh);
        m_capacity = next;
        return m_data.get();
    }

    /// @brief 当前容量（字节）；直接作为 `EncodeInto` 的 `out_capacity`。
    std::size_t capacity() const noexcept { return m_capacity; }

   private:
    /// @brief 首次分配下限，避免小帧反复增长。
    static constexpr std::size_t kMinCapacity = 4096;

    std::unique_ptr<std::uint8_t[]> m_data;  ///< 缓冲（内容未初始化）。
    std::size_t m_capacity = 0;              ///< 已分配字节数。
};

/// @brief 当前线程的发送缓冲（首次调用时构造）。
inline SendBuffer& ThreadSendBuffer() {
    static thread_local SendBuffer buffer;
    return buffer;
}

}  // namespace go2cpp::rpc::detail
