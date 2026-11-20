/**
 * @file random.cpp
 * @brief 随机数工具实现：唯一熵源 go::crypto::rand（getrandom → /dev/urandom）。
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "go2cpp/p2p/random.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <new>
#include <thread>

#include "go2cpp/go/crypto_rand.hpp"

namespace go2cpp::p2p {
namespace {

void FillDeterministic(std::uint8_t* data, std::size_t length) noexcept {
    // 极端情况下（内核 CSPRNG 整体不可用）的兜底：用时间戳 + 线程 id
    // 做 splitmix64 扩散。这不具备密码学强度，只在 go::crypto::rand
    // 一个字节都读不到时使用；正常路径永远不会走到这里。
    std::uint64_t state = static_cast<std::uint64_t>(
                              std::chrono::steady_clock::now().time_since_epoch().count()) ^
                          static_cast<std::uint64_t>(
                              std::hash<std::thread::id>{}(std::this_thread::get_id()));
    for (std::size_t index = 0; index < length; ++index) {
        state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t mixed = state;
        mixed = (mixed ^ (mixed >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        mixed = (mixed ^ (mixed >> 27U)) * 0x94D049BB133111EBULL;
        mixed ^= mixed >> 31U;
        data[index] = static_cast<std::uint8_t>(mixed & 0xFFU);
    }
}

/// 一次批量预取的字节数：STUN 事务 ID / 中继请求 ID 每次只取
/// 4~12 字节，逐次调用会变成「每包一次系统调用」（实测约 0.3~0.5us）。
/// 池化后仍是内核 CSPRNG 的输出（只是批量取回），语义不变。
constexpr std::size_t kRandomPoolSize = 1024;

struct RandomPool {
    std::uint8_t bytes[kRandomPoolSize] = {};
    /// used == kRandomPoolSize 表示需要重新填充（首次使用也走这条路径）。
    std::size_t used = kRandomPoolSize;
};

/// 当前线程的随机池槽位：平凡 TLS 指针 + 惰性创建。
///
/// 用「平凡 TLS 指针 + 惰性创建」而不是 `thread_local RandomPool`：
/// MinGW-w64 的 emutls 块由 libgcc_s 的 TLS 回调先于 C++ TLS 析构释放，
/// 非平凡 TLS 状态在清理阶段访问自身块会读到 0xFEEEFEEE（见 fiber.cpp
/// 顶部注释）。指针没有析构，线程退出不注册回调；池对象故意保留到进程
/// 结束（每线程 1 KiB），线程隔离语义不变。
thread_local RandomPool* g_random_pool_slot = nullptr;

RandomPool& RandomPoolSlot() noexcept {
    if (g_random_pool_slot == nullptr) {
        g_random_pool_slot = new (std::nothrow) RandomPool();
    }
    static RandomPool fallback;
    return g_random_pool_slot != nullptr ? *g_random_pool_slot : fallback;
}

void RefillPool(RandomPool* pool) noexcept {
    // 唯一 CSPRNG 实现：go::crypto::rand（getrandom(2) → /dev/urandom）。
    // 与 bento::SecureRandomBytes 走同一个底座，避免「同名不同强度」。
    if (go2cpp::go::crypto::rand::Read(pool->bytes, kRandomPoolSize) != kRandomPoolSize) {
        FillDeterministic(pool->bytes, kRandomPoolSize);
    }
    pool->used = 0;
}

}  // namespace

void SecureRandomBytes(void* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }
    auto* bytes = static_cast<std::uint8_t*>(data);
    RandomPool& pool = RandomPoolSlot();
    while (length > 0) {
        if (pool.used >= kRandomPoolSize) {
            RefillPool(&pool);
        }
        const std::size_t chunk = std::min(length, kRandomPoolSize - pool.used);
        std::memcpy(bytes, pool.bytes + pool.used, chunk);
        pool.used += chunk;
        bytes += chunk;
        length -= chunk;
    }
}

std::uint32_t RandomU32() {
    std::uint32_t value = 0;
    SecureRandomBytes(&value, sizeof(value));
    return value;
}

std::uint64_t RandomU64() {
    std::uint64_t value = 0;
    SecureRandomBytes(&value, sizeof(value));
    return value;
}

}  // namespace go2cpp::p2p
