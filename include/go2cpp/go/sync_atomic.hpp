/**
 * @file sync_atomic.hpp
 * @brief Go `sync/atomic` 包的 C++ 对应物（Go 1.27，94 个导出符号全覆盖）。
 *
 * ## 权威来源（逐个符号核对过）
 * 本文件的签名与语义以 Go 1.27.1 源码为准，对照了下列文件：
 * - `sync/atomic/doc.go` —— 包级语义：Swap/CompareAndSwap/Add/Load/Store 的定义，
 *   以及「所有原子操作表现为某个顺序一致的全序，与 C++ 的 seq_cst 相同」；
 * - `sync/atomic/doc_64.go` —— `Int64`/`Uint64` 的 8 个函数（32 位平台的头文件）；
 * - `sync/atomic/type.go` —— 8 个类型（`Bool`/`Pointer[T]`/`Int32`/`Int64`/`Uint32`/
 *   `Uint64`/`Uintptr`）的方法实现：`Bool` 用 `uint32` 存储、`Pointer[T]` 内部是
 *   `unsafe.Pointer`、所有方法都委托给同名包级函数；
 * - `sync/atomic/value.go` —— `Value` 的类型一致性规则、空值 `Load` 返回 nil、
 *   `CompareAndSwap` 的「值相等」比较与类型检查（不一致 panic）；
 * - `internal/runtime/atomic/atomic_amd64.s` —— 底层实现：`Xadd` 用 `LOCK XADD`
 *   （返回旧值）、`Cas` 用 `LOCK CMPXCHG`、`Xchg` 用 `XCHG`（隐式 LOCK）；
 * - `internal/runtime/atomic/atomic_andor_generic.go` —— `And`/`Or` 的 CAS 循环。
 *
 * ## 实现方式
 * **主路径是 `std::atomic_ref<T>` + `std::memory_order_seq_cst`**（C++20）。
 * 选 `atomic_ref` 而不是 `std::atomic<T>` 的原因：Go 的函数式 API 接收的是
 * **普通变量的指针**（`*int32`），`atomic_ref` 正是「对非原子对象做原子访问」的
 * 标准设施，语义与 Go 的 `*addr` 一致；`std::atomic<T>` 要求调用方改变变量类型，
 * 无法对应 Go 的写法。
 *
 * 项目基线标准是 C++17（`cmake/Go2CppOptions.cmake`），而 `std::atomic_ref` 是
 * C++20；因此本文件在 C++17 下回退到等价的编译器内建（GCC/Clang 的 `__atomic_*`、
 * MSVC 的 `_Interlocked*`），**两条路径都固定 seq_cst**。`go_api_atomic` 测试目标
 * 以 C++20 编译，实际验证的是 `atomic_ref` 主路径。
 *
 * ## 符号清单（94 = 39 func + 8 type + 47 method）
 * - 包级函数 39：`Add{Int32,Int64,Uint32,Uint64,Uintptr}`、`And{...}`、`Or{...}`、
 *   `Load{Int32,Int64,Uint32,Uint64,Uintptr,Pointer}`、
 *   `Store{...}`、`Swap{...}`、`CompareAndSwap{Int32,Int64,Uint32,Uint64,Uintptr,Pointer}`；
 * - 类型 8：`Bool`、`Int32`、`Int64`、`Uint32`、`Uint64`、`Uintptr`、`Pointer<T>`、`Value`；
 * - 方法 47：整型/布尔类型各有 `Load/Store/Swap/CompareAndSwap`，整型再加 `Add/And/Or`；
 *   `Pointer<T>` 有 `Load/Store/Swap/CompareAndSwap`；`Value` 有 `Load/Store/Swap/CompareAndSwap`。
 *
 * 另提供 `AtomicBool` / `AtomicInt32` / `AtomicInt64` / `AtomicUint32` /
 * `AtomicUint64` / `AtomicUintptr` / `AtomicPointer<T>` / `AtomicValue` 别名（项目内
 * `Atomic*` 命名风格；同名符号以 Go 名字为准，保证按名检索）。
 *
 * ## 与 Go 的差异（语言差异，语义已对齐）
 * 1. **`Value` 的锁实现**：Go 用「CAS 标记 + 指针交换」的 lock-free 方案（见
 *    `value.go` 的 `firstStoreInProgress`）；本实现用 `std::mutex` + `std::any`。
 *    类型一致性、空值返回 nil、`CompareAndSwap` 的「值相等」语义均按 `value.go`
 *    实现（类型不一致抛 `std::invalid_argument`，文本与 Go 的 panic 一致）；
 *    `Store(std::any)` 重载无法为任意类型生成 `operator==`，其后的
 *    `CompareAndSwap` 只能返回 false（Go 对不可比较类型会 panic，见 `value.go` 注释）。
 * 2. **`uintptr`**：Go 的 `uintptr` → C++ 的 `std::uintptr_t`。
 * 3. **`unsafe.Pointer`**：Go 的 `unsafe.Pointer` → C++ 的 `void*`。
 * 4. **`Pointer[T]`**：Go 1.27 只导出泛型 `atomic.Pointer[T]`；`unsafe.Pointer` 版
 *    由 `LoadPointer/StorePointer/SwapPointer/CompareAndSwapPointer` 覆盖。
 * 5. **对齐**：`std::atomic_ref` 要求对象按 `alignof(T)` 对齐；Go 的 `Int64`/`Uint64`
 *    用 `align64` 保证 64 位对齐（`type.go`），C++ 侧 64 位成员自然满足。
 *
 * ## 零值
 * 8 个类型都「零值可用」（Go 惯例）：默认构造后等价于全零，无需 Init。
 */

#pragma once

#include <atomic>
#include <any>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <utility>

// std::atomic_ref 是 C++20；项目基线 C++17，故保留编译器内建回退。
#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
#define GO2CPP_GO_ATOMIC_REF 1
#else
#define GO2CPP_GO_ATOMIC_REF 0
#endif

#if !GO2CPP_GO_ATOMIC_REF && defined(_MSC_VER)
// MSVC 的 _Interlocked* 内建声明在 <intrin.h>；必须在命名空间外包含。
#include <intrin.h>
#endif

namespace go2cpp::go {

// ============================================================================
// 内建原语层（全部 seq_cst）
// ============================================================================

namespace atomic_detail {

#if GO2CPP_GO_ATOMIC_REF

// ---------------------------------------------------------------------------
// 主路径：std::atomic_ref<T> + memory_order_seq_cst（C++20）
//
// Go 的 *addr 是普通变量，atomic_ref 正是「对非原子对象做原子访问」的标准设施。
// ---------------------------------------------------------------------------

/// 取 `obj` 的 atomic_ref；调用方保证 obj 非 const、非原子、按 alignof(T) 对齐。
template <class T>
inline std::atomic_ref<T> RefOf(T& obj) noexcept {
    return std::atomic_ref<T>(obj);
}

// ---- int32 ----
inline std::int32_t LoadI32(std::int32_t const* p) noexcept {
    return RefOf(const_cast<std::int32_t&>(*p)).load(std::memory_order_seq_cst);
}
inline void StoreI32(std::int32_t* p, std::int32_t v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline std::int32_t ExchangeI32(std::int32_t* p, std::int32_t v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangeI32(std::int32_t* p, std::int32_t old_v,
                               std::int32_t new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}
inline std::int32_t FetchAddI32(std::int32_t* p, std::int32_t d) noexcept {
    return RefOf(*p).fetch_add(d, std::memory_order_seq_cst);
}
inline std::int32_t FetchAndI32(std::int32_t* p, std::int32_t m) noexcept {
    return RefOf(*p).fetch_and(m, std::memory_order_seq_cst);
}
inline std::int32_t FetchOrI32(std::int32_t* p, std::int32_t m) noexcept {
    return RefOf(*p).fetch_or(m, std::memory_order_seq_cst);
}

// ---- int64 ----
inline std::int64_t LoadI64(std::int64_t const* p) noexcept {
    return RefOf(const_cast<std::int64_t&>(*p)).load(std::memory_order_seq_cst);
}
inline void StoreI64(std::int64_t* p, std::int64_t v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline std::int64_t ExchangeI64(std::int64_t* p, std::int64_t v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangeI64(std::int64_t* p, std::int64_t old_v,
                               std::int64_t new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}
inline std::int64_t FetchAddI64(std::int64_t* p, std::int64_t d) noexcept {
    return RefOf(*p).fetch_add(d, std::memory_order_seq_cst);
}
inline std::int64_t FetchAndI64(std::int64_t* p, std::int64_t m) noexcept {
    return RefOf(*p).fetch_and(m, std::memory_order_seq_cst);
}
inline std::int64_t FetchOrI64(std::int64_t* p, std::int64_t m) noexcept {
    return RefOf(*p).fetch_or(m, std::memory_order_seq_cst);
}

// ---- uint32 ----
inline std::uint32_t LoadU32(std::uint32_t const* p) noexcept {
    return RefOf(const_cast<std::uint32_t&>(*p)).load(std::memory_order_seq_cst);
}
inline void StoreU32(std::uint32_t* p, std::uint32_t v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline std::uint32_t ExchangeU32(std::uint32_t* p, std::uint32_t v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangeU32(std::uint32_t* p, std::uint32_t old_v,
                               std::uint32_t new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}
inline std::uint32_t FetchAddU32(std::uint32_t* p, std::uint32_t d) noexcept {
    return RefOf(*p).fetch_add(d, std::memory_order_seq_cst);
}
inline std::uint32_t FetchAndU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return RefOf(*p).fetch_and(m, std::memory_order_seq_cst);
}
inline std::uint32_t FetchOrU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return RefOf(*p).fetch_or(m, std::memory_order_seq_cst);
}

// ---- uint64 ----
inline std::uint64_t LoadU64(std::uint64_t const* p) noexcept {
    return RefOf(const_cast<std::uint64_t&>(*p)).load(std::memory_order_seq_cst);
}
inline void StoreU64(std::uint64_t* p, std::uint64_t v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline std::uint64_t ExchangeU64(std::uint64_t* p, std::uint64_t v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangeU64(std::uint64_t* p, std::uint64_t old_v,
                               std::uint64_t new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}
inline std::uint64_t FetchAddU64(std::uint64_t* p, std::uint64_t d) noexcept {
    return RefOf(*p).fetch_add(d, std::memory_order_seq_cst);
}
inline std::uint64_t FetchAndU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return RefOf(*p).fetch_and(m, std::memory_order_seq_cst);
}
inline std::uint64_t FetchOrU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return RefOf(*p).fetch_or(m, std::memory_order_seq_cst);
}

// ---- uintptr ----
inline std::uintptr_t LoadUptr(std::uintptr_t const* p) noexcept {
    return RefOf(const_cast<std::uintptr_t&>(*p)).load(std::memory_order_seq_cst);
}
inline void StoreUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline std::uintptr_t ExchangeUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangeUptr(std::uintptr_t* p, std::uintptr_t old_v,
                                std::uintptr_t new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}
inline std::uintptr_t FetchAddUptr(std::uintptr_t* p, std::uintptr_t d) noexcept {
    return RefOf(*p).fetch_add(d, std::memory_order_seq_cst);
}
inline std::uintptr_t FetchAndUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return RefOf(*p).fetch_and(m, std::memory_order_seq_cst);
}
inline std::uintptr_t FetchOrUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return RefOf(*p).fetch_or(m, std::memory_order_seq_cst);
}

// ---- unsafe.Pointer（void*）----
inline void* LoadPtr(void* const* p) noexcept {
    return RefOf(const_cast<void*&>(*p)).load(std::memory_order_seq_cst);
}
inline void StorePtr(void** p, void* v) noexcept {
    RefOf(*p).store(v, std::memory_order_seq_cst);
}
inline void* ExchangePtr(void** p, void* v) noexcept {
    return RefOf(*p).exchange(v, std::memory_order_seq_cst);
}
inline bool CompareExchangePtr(void** p, void* old_v, void* new_v) noexcept {
    return RefOf(*p).compare_exchange_strong(old_v, new_v, std::memory_order_seq_cst,
                                             std::memory_order_seq_cst);
}

#elif defined(__GNUC__) || defined(__clang__)

// ---------------------------------------------------------------------------
// C++17 回退（GCC/Clang/MinGW）：__atomic_*，内存序固定 __ATOMIC_SEQ_CST。
// 与 atomic_ref 路径语义逐条等价，供项目基线的 C++17 构建使用。
// ---------------------------------------------------------------------------

// ---- int32 ----
inline std::int32_t LoadI32(std::int32_t const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StoreI32(std::int32_t* p, std::int32_t v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline std::int32_t ExchangeI32(std::int32_t* p, std::int32_t v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangeI32(std::int32_t* p, std::int32_t old_v,
                               std::int32_t new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}
inline std::int32_t FetchAddI32(std::int32_t* p, std::int32_t d) noexcept {
    return __atomic_fetch_add(p, d, __ATOMIC_SEQ_CST);
}
inline std::int32_t FetchAndI32(std::int32_t* p, std::int32_t m) noexcept {
    return __atomic_fetch_and(p, m, __ATOMIC_SEQ_CST);
}
inline std::int32_t FetchOrI32(std::int32_t* p, std::int32_t m) noexcept {
    return __atomic_fetch_or(p, m, __ATOMIC_SEQ_CST);
}

// ---- int64 ----
inline std::int64_t LoadI64(std::int64_t const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StoreI64(std::int64_t* p, std::int64_t v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline std::int64_t ExchangeI64(std::int64_t* p, std::int64_t v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangeI64(std::int64_t* p, std::int64_t old_v,
                               std::int64_t new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}
inline std::int64_t FetchAddI64(std::int64_t* p, std::int64_t d) noexcept {
    return __atomic_fetch_add(p, d, __ATOMIC_SEQ_CST);
}
inline std::int64_t FetchAndI64(std::int64_t* p, std::int64_t m) noexcept {
    return __atomic_fetch_and(p, m, __ATOMIC_SEQ_CST);
}
inline std::int64_t FetchOrI64(std::int64_t* p, std::int64_t m) noexcept {
    return __atomic_fetch_or(p, m, __ATOMIC_SEQ_CST);
}

// ---- uint32 ----
inline std::uint32_t LoadU32(std::uint32_t const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StoreU32(std::uint32_t* p, std::uint32_t v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline std::uint32_t ExchangeU32(std::uint32_t* p, std::uint32_t v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangeU32(std::uint32_t* p, std::uint32_t old_v,
                               std::uint32_t new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}
inline std::uint32_t FetchAddU32(std::uint32_t* p, std::uint32_t d) noexcept {
    return __atomic_fetch_add(p, d, __ATOMIC_SEQ_CST);
}
inline std::uint32_t FetchAndU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return __atomic_fetch_and(p, m, __ATOMIC_SEQ_CST);
}
inline std::uint32_t FetchOrU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return __atomic_fetch_or(p, m, __ATOMIC_SEQ_CST);
}

// ---- uint64 ----
inline std::uint64_t LoadU64(std::uint64_t const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StoreU64(std::uint64_t* p, std::uint64_t v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline std::uint64_t ExchangeU64(std::uint64_t* p, std::uint64_t v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangeU64(std::uint64_t* p, std::uint64_t old_v,
                               std::uint64_t new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}
inline std::uint64_t FetchAddU64(std::uint64_t* p, std::uint64_t d) noexcept {
    return __atomic_fetch_add(p, d, __ATOMIC_SEQ_CST);
}
inline std::uint64_t FetchAndU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return __atomic_fetch_and(p, m, __ATOMIC_SEQ_CST);
}
inline std::uint64_t FetchOrU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return __atomic_fetch_or(p, m, __ATOMIC_SEQ_CST);
}

// ---- uintptr ----
inline std::uintptr_t LoadUptr(std::uintptr_t const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StoreUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline std::uintptr_t ExchangeUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangeUptr(std::uintptr_t* p, std::uintptr_t old_v,
                                std::uintptr_t new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}
inline std::uintptr_t FetchAddUptr(std::uintptr_t* p, std::uintptr_t d) noexcept {
    return __atomic_fetch_add(p, d, __ATOMIC_SEQ_CST);
}
inline std::uintptr_t FetchAndUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return __atomic_fetch_and(p, m, __ATOMIC_SEQ_CST);
}
inline std::uintptr_t FetchOrUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return __atomic_fetch_or(p, m, __ATOMIC_SEQ_CST);
}

// ---- unsafe.Pointer（void*）----
inline void* LoadPtr(void* const* p) noexcept {
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
inline void StorePtr(void** p, void* v) noexcept {
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
inline void* ExchangePtr(void** p, void* v) noexcept {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
inline bool CompareExchangePtr(void** p, void* old_v, void* new_v) noexcept {
    return __atomic_compare_exchange_n(p, &old_v, new_v, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}

#elif defined(_MSC_VER)

// ---------------------------------------------------------------------------
// C++17 回退（MSVC）：_Interlocked*，x86/x64 上带全屏障（等价 seq_cst）。
// Load 用 CAS(p, 0, 0) 读：不改变值，且带全屏障。
// ---------------------------------------------------------------------------

// ---- int32（MSVC 的 long 恒为 32 位）----
inline std::int32_t LoadI32(std::int32_t const* p) noexcept {
    return static_cast<std::int32_t>(_InterlockedCompareExchange(
        reinterpret_cast<long volatile*>(const_cast<std::int32_t*>(p)), 0, 0));
}
inline void StoreI32(std::int32_t* p, std::int32_t v) noexcept {
    _InterlockedExchange(reinterpret_cast<long volatile*>(p),
                         static_cast<long>(v));
}
inline std::int32_t ExchangeI32(std::int32_t* p, std::int32_t v) noexcept {
    return static_cast<std::int32_t>(_InterlockedExchange(
        reinterpret_cast<long volatile*>(p), static_cast<long>(v)));
}
inline bool CompareExchangeI32(std::int32_t* p, std::int32_t old_v,
                               std::int32_t new_v) noexcept {
    return _InterlockedCompareExchange(reinterpret_cast<long volatile*>(p),
                                       static_cast<long>(new_v),
                                       static_cast<long>(old_v)) ==
           static_cast<long>(old_v);
}
inline std::int32_t FetchAddI32(std::int32_t* p, std::int32_t d) noexcept {
    return static_cast<std::int32_t>(_InterlockedExchangeAdd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(d)));
}
inline std::int32_t FetchAndI32(std::int32_t* p, std::int32_t m) noexcept {
    return static_cast<std::int32_t>(_InterlockedAnd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}
inline std::int32_t FetchOrI32(std::int32_t* p, std::int32_t m) noexcept {
    return static_cast<std::int32_t>(
        _InterlockedOr(reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}

// ---- uint32 ----
inline std::uint32_t LoadU32(std::uint32_t const* p) noexcept {
    return static_cast<std::uint32_t>(_InterlockedCompareExchange(
        reinterpret_cast<long volatile*>(const_cast<std::uint32_t*>(p)), 0, 0));
}
inline void StoreU32(std::uint32_t* p, std::uint32_t v) noexcept {
    _InterlockedExchange(reinterpret_cast<long volatile*>(p),
                         static_cast<long>(v));
}
inline std::uint32_t ExchangeU32(std::uint32_t* p, std::uint32_t v) noexcept {
    return static_cast<std::uint32_t>(_InterlockedExchange(
        reinterpret_cast<long volatile*>(p), static_cast<long>(v)));
}
inline bool CompareExchangeU32(std::uint32_t* p, std::uint32_t old_v,
                               std::uint32_t new_v) noexcept {
    return static_cast<std::uint32_t>(_InterlockedCompareExchange(
               reinterpret_cast<long volatile*>(p), static_cast<long>(new_v),
               static_cast<long>(old_v))) == old_v;
}
inline std::uint32_t FetchAddU32(std::uint32_t* p, std::uint32_t d) noexcept {
    return static_cast<std::uint32_t>(_InterlockedExchangeAdd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(d)));
}
inline std::uint32_t FetchAndU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return static_cast<std::uint32_t>(_InterlockedAnd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}
inline std::uint32_t FetchOrU32(std::uint32_t* p, std::uint32_t m) noexcept {
    return static_cast<std::uint32_t>(
        _InterlockedOr(reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}

// ---- int64 ----
inline std::int64_t LoadI64(std::int64_t const* p) noexcept {
    return static_cast<std::int64_t>(_InterlockedCompareExchange64(
        reinterpret_cast<__int64 volatile*>(const_cast<std::int64_t*>(p)), 0, 0));
}
inline void StoreI64(std::int64_t* p, std::int64_t v) noexcept {
    _InterlockedExchange64(reinterpret_cast<__int64 volatile*>(p),
                           static_cast<__int64>(v));
}
inline std::int64_t ExchangeI64(std::int64_t* p, std::int64_t v) noexcept {
    return static_cast<std::int64_t>(_InterlockedExchange64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(v)));
}
inline bool CompareExchangeI64(std::int64_t* p, std::int64_t old_v,
                               std::int64_t new_v) noexcept {
    return _InterlockedCompareExchange64(reinterpret_cast<__int64 volatile*>(p),
                                         static_cast<__int64>(new_v),
                                         static_cast<__int64>(old_v)) ==
           static_cast<__int64>(old_v);
}
inline std::int64_t FetchAddI64(std::int64_t* p, std::int64_t d) noexcept {
    return static_cast<std::int64_t>(_InterlockedExchangeAdd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(d)));
}
inline std::int64_t FetchAndI64(std::int64_t* p, std::int64_t m) noexcept {
    return static_cast<std::int64_t>(_InterlockedAnd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}
inline std::int64_t FetchOrI64(std::int64_t* p, std::int64_t m) noexcept {
    return static_cast<std::int64_t>(_InterlockedOr64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}

// ---- uint64 ----
inline std::uint64_t LoadU64(std::uint64_t const* p) noexcept {
    return static_cast<std::uint64_t>(_InterlockedCompareExchange64(
        reinterpret_cast<__int64 volatile*>(const_cast<std::uint64_t*>(p)), 0, 0));
}
inline void StoreU64(std::uint64_t* p, std::uint64_t v) noexcept {
    _InterlockedExchange64(reinterpret_cast<__int64 volatile*>(p),
                           static_cast<__int64>(v));
}
inline std::uint64_t ExchangeU64(std::uint64_t* p, std::uint64_t v) noexcept {
    return static_cast<std::uint64_t>(_InterlockedExchange64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(v)));
}
inline bool CompareExchangeU64(std::uint64_t* p, std::uint64_t old_v,
                               std::uint64_t new_v) noexcept {
    return static_cast<std::uint64_t>(_InterlockedCompareExchange64(
               reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(new_v),
               static_cast<__int64>(old_v))) == old_v;
}
inline std::uint64_t FetchAddU64(std::uint64_t* p, std::uint64_t d) noexcept {
    return static_cast<std::uint64_t>(_InterlockedExchangeAdd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(d)));
}
inline std::uint64_t FetchAndU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return static_cast<std::uint64_t>(_InterlockedAnd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}
inline std::uint64_t FetchOrU64(std::uint64_t* p, std::uint64_t m) noexcept {
    return static_cast<std::uint64_t>(_InterlockedOr64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}

// ---- uintptr（随指针宽度）----
#if defined(_WIN64)
inline std::uintptr_t LoadUptr(std::uintptr_t const* p) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedCompareExchange64(
        reinterpret_cast<__int64 volatile*>(const_cast<std::uintptr_t*>(p)), 0, 0));
}
inline void StoreUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    _InterlockedExchange64(reinterpret_cast<__int64 volatile*>(p),
                           static_cast<__int64>(v));
}
inline std::uintptr_t ExchangeUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedExchange64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(v)));
}
inline bool CompareExchangeUptr(std::uintptr_t* p, std::uintptr_t old_v,
                                std::uintptr_t new_v) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedCompareExchange64(
               reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(new_v),
               static_cast<__int64>(old_v))) == old_v;
}
inline std::uintptr_t FetchAddUptr(std::uintptr_t* p, std::uintptr_t d) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedExchangeAdd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(d)));
}
inline std::uintptr_t FetchAndUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedAnd64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}
inline std::uintptr_t FetchOrUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedOr64(
        reinterpret_cast<__int64 volatile*>(p), static_cast<__int64>(m)));
}
#else
inline std::uintptr_t LoadUptr(std::uintptr_t const* p) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedCompareExchange(
        reinterpret_cast<long volatile*>(const_cast<std::uintptr_t*>(p)), 0, 0));
}
inline void StoreUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    _InterlockedExchange(reinterpret_cast<long volatile*>(p),
                         static_cast<long>(v));
}
inline std::uintptr_t ExchangeUptr(std::uintptr_t* p, std::uintptr_t v) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedExchange(
        reinterpret_cast<long volatile*>(p), static_cast<long>(v)));
}
inline bool CompareExchangeUptr(std::uintptr_t* p, std::uintptr_t old_v,
                                std::uintptr_t new_v) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedCompareExchange(
               reinterpret_cast<long volatile*>(p), static_cast<long>(new_v),
               static_cast<long>(old_v))) == old_v;
}
inline std::uintptr_t FetchAddUptr(std::uintptr_t* p, std::uintptr_t d) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedExchangeAdd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(d)));
}
inline std::uintptr_t FetchAndUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return static_cast<std::uintptr_t>(_InterlockedAnd(
        reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}
inline std::uintptr_t FetchOrUptr(std::uintptr_t* p, std::uintptr_t m) noexcept {
    return static_cast<std::uintptr_t>(
        _InterlockedOr(reinterpret_cast<long volatile*>(p), static_cast<long>(m)));
}
#endif

// ---- unsafe.Pointer（void*）----
inline void* LoadPtr(void* const* p) noexcept {
    return _InterlockedCompareExchangePointer(
        reinterpret_cast<void* volatile*>(const_cast<void**>(p)), nullptr,
        nullptr);
}
inline void StorePtr(void** p, void* v) noexcept {
    _InterlockedExchangePointer(reinterpret_cast<void* volatile*>(p), v);
}
inline void* ExchangePtr(void** p, void* v) noexcept {
    return _InterlockedExchangePointer(reinterpret_cast<void* volatile*>(p), v);
}
inline bool CompareExchangePtr(void** p, void* old_v, void* new_v) noexcept {
    return _InterlockedCompareExchangePointer(
               reinterpret_cast<void* volatile*>(p), new_v, old_v) == old_v;
}

#else
#error "go2cpp/go/sync_atomic.hpp: 需要 C++20 的 std::atomic_ref，或 GCC/Clang 的 __atomic_*，或 MSVC 的 _Interlocked*"
#endif

}  // namespace atomic_detail

// ============================================================================
// 包级函数（39 个，对应 Go 的 func 声明）
// ============================================================================

/// 对应 `atomic.AddInt32`：原子加并返回**新值**，溢出按补码回绕（与 Go 的 XADD 一致）。
inline std::int32_t AddInt32(std::int32_t* addr, std::int32_t delta) noexcept {
    const std::int32_t old = atomic_detail::FetchAddI32(addr, delta);
    // 有符号加法在 C++ 里溢出是 UB，走无符号再转回，确保与 Go 的回绕一致。
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(old) +
                                     static_cast<std::uint32_t>(delta));
}

/// 对应 `atomic.AddInt64`。
inline std::int64_t AddInt64(std::int64_t* addr, std::int64_t delta) noexcept {
    const std::int64_t old = atomic_detail::FetchAddI64(addr, delta);
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(old) +
                                     static_cast<std::uint64_t>(delta));
}

/// 对应 `atomic.AddUint32`。
inline std::uint32_t AddUint32(std::uint32_t* addr,
                               std::uint32_t delta) noexcept {
    return atomic_detail::FetchAddU32(addr, delta) + delta;
}

/// 对应 `atomic.AddUint64`。
inline std::uint64_t AddUint64(std::uint64_t* addr,
                               std::uint64_t delta) noexcept {
    return atomic_detail::FetchAddU64(addr, delta) + delta;
}

/// 对应 `atomic.AddUintptr`。
inline std::uintptr_t AddUintptr(std::uintptr_t* addr,
                                 std::uintptr_t delta) noexcept {
    return atomic_detail::FetchAddUptr(addr, delta) + delta;
}

/// 对应 `atomic.AndInt32`：原子按位与，返回**旧值**（Go 1.23+）。
inline std::int32_t AndInt32(std::int32_t* addr, std::int32_t mask) noexcept {
    return atomic_detail::FetchAndI32(addr, mask);
}

/// 对应 `atomic.AndInt64`。
inline std::int64_t AndInt64(std::int64_t* addr, std::int64_t mask) noexcept {
    return atomic_detail::FetchAndI64(addr, mask);
}

/// 对应 `atomic.AndUint32`。
inline std::uint32_t AndUint32(std::uint32_t* addr,
                               std::uint32_t mask) noexcept {
    return atomic_detail::FetchAndU32(addr, mask);
}

/// 对应 `atomic.AndUint64`。
inline std::uint64_t AndUint64(std::uint64_t* addr,
                               std::uint64_t mask) noexcept {
    return atomic_detail::FetchAndU64(addr, mask);
}

/// 对应 `atomic.AndUintptr`。
inline std::uintptr_t AndUintptr(std::uintptr_t* addr,
                                 std::uintptr_t mask) noexcept {
    return atomic_detail::FetchAndUptr(addr, mask);
}

/// 对应 `atomic.OrInt32`：原子按位或，返回**旧值**（Go 1.23+）。
inline std::int32_t OrInt32(std::int32_t* addr, std::int32_t mask) noexcept {
    return atomic_detail::FetchOrI32(addr, mask);
}

/// 对应 `atomic.OrInt64`。
inline std::int64_t OrInt64(std::int64_t* addr, std::int64_t mask) noexcept {
    return atomic_detail::FetchOrI64(addr, mask);
}

/// 对应 `atomic.OrUint32`。
inline std::uint32_t OrUint32(std::uint32_t* addr, std::uint32_t mask) noexcept {
    return atomic_detail::FetchOrU32(addr, mask);
}

/// 对应 `atomic.OrUint64`。
inline std::uint64_t OrUint64(std::uint64_t* addr, std::uint64_t mask) noexcept {
    return atomic_detail::FetchOrU64(addr, mask);
}

/// 对应 `atomic.OrUintptr`。
inline std::uintptr_t OrUintptr(std::uintptr_t* addr,
                                std::uintptr_t mask) noexcept {
    return atomic_detail::FetchOrUptr(addr, mask);
}

/// 对应 `atomic.CompareAndSwapInt32`：当前值等于 `old_val` 时写入 `new_val`。
inline bool CompareAndSwapInt32(std::int32_t* addr, std::int32_t old_val,
                                std::int32_t new_val) noexcept {
    return atomic_detail::CompareExchangeI32(addr, old_val, new_val);
}

/// 对应 `atomic.CompareAndSwapInt64`。
inline bool CompareAndSwapInt64(std::int64_t* addr, std::int64_t old_val,
                                std::int64_t new_val) noexcept {
    return atomic_detail::CompareExchangeI64(addr, old_val, new_val);
}

/// 对应 `atomic.CompareAndSwapUint32`。
inline bool CompareAndSwapUint32(std::uint32_t* addr, std::uint32_t old_val,
                                 std::uint32_t new_val) noexcept {
    return atomic_detail::CompareExchangeU32(addr, old_val, new_val);
}

/// 对应 `atomic.CompareAndSwapUint64`。
inline bool CompareAndSwapUint64(std::uint64_t* addr, std::uint64_t old_val,
                                 std::uint64_t new_val) noexcept {
    return atomic_detail::CompareExchangeU64(addr, old_val, new_val);
}

/// 对应 `atomic.CompareAndSwapUintptr`。
inline bool CompareAndSwapUintptr(std::uintptr_t* addr, std::uintptr_t old_val,
                                  std::uintptr_t new_val) noexcept {
    return atomic_detail::CompareExchangeUptr(addr, old_val, new_val);
}

/// 对应 `atomic.CompareAndSwapPointer`（`unsafe.Pointer` 版）。
inline bool CompareAndSwapPointer(void** addr, void* old_val,
                                  void* new_val) noexcept {
    return atomic_detail::CompareExchangePtr(addr, old_val, new_val);
}

/// 对应 `atomic.LoadInt32`。
inline std::int32_t LoadInt32(std::int32_t const* addr) noexcept {
    return atomic_detail::LoadI32(addr);
}

/// 对应 `atomic.LoadInt64`。
inline std::int64_t LoadInt64(std::int64_t const* addr) noexcept {
    return atomic_detail::LoadI64(addr);
}

/// 对应 `atomic.LoadUint32`。
inline std::uint32_t LoadUint32(std::uint32_t const* addr) noexcept {
    return atomic_detail::LoadU32(addr);
}

/// 对应 `atomic.LoadUint64`。
inline std::uint64_t LoadUint64(std::uint64_t const* addr) noexcept {
    return atomic_detail::LoadU64(addr);
}

/// 对应 `atomic.LoadUintptr`。
inline std::uintptr_t LoadUintptr(std::uintptr_t const* addr) noexcept {
    return atomic_detail::LoadUptr(addr);
}

/// 对应 `atomic.LoadPointer`（`unsafe.Pointer` 版）。
inline void* LoadPointer(void* const* addr) noexcept {
    return atomic_detail::LoadPtr(addr);
}

/// 对应 `atomic.StoreInt32`。
inline void StoreInt32(std::int32_t* addr, std::int32_t val) noexcept {
    atomic_detail::StoreI32(addr, val);
}

/// 对应 `atomic.StoreInt64`。
inline void StoreInt64(std::int64_t* addr, std::int64_t val) noexcept {
    atomic_detail::StoreI64(addr, val);
}

/// 对应 `atomic.StoreUint32`。
inline void StoreUint32(std::uint32_t* addr, std::uint32_t val) noexcept {
    atomic_detail::StoreU32(addr, val);
}

/// 对应 `atomic.StoreUint64`。
inline void StoreUint64(std::uint64_t* addr, std::uint64_t val) noexcept {
    atomic_detail::StoreU64(addr, val);
}

/// 对应 `atomic.StoreUintptr`。
inline void StoreUintptr(std::uintptr_t* addr, std::uintptr_t val) noexcept {
    atomic_detail::StoreUptr(addr, val);
}

/// 对应 `atomic.StorePointer`（`unsafe.Pointer` 版）。
inline void StorePointer(void** addr, void* val) noexcept {
    atomic_detail::StorePtr(addr, val);
}

/// 对应 `atomic.SwapInt32`：写入新值并返回**旧值**。
inline std::int32_t SwapInt32(std::int32_t* addr, std::int32_t new_val) noexcept {
    return atomic_detail::ExchangeI32(addr, new_val);
}

/// 对应 `atomic.SwapInt64`。
inline std::int64_t SwapInt64(std::int64_t* addr, std::int64_t new_val) noexcept {
    return atomic_detail::ExchangeI64(addr, new_val);
}

/// 对应 `atomic.SwapUint32`。
inline std::uint32_t SwapUint32(std::uint32_t* addr,
                                std::uint32_t new_val) noexcept {
    return atomic_detail::ExchangeU32(addr, new_val);
}

/// 对应 `atomic.SwapUint64`。
inline std::uint64_t SwapUint64(std::uint64_t* addr,
                                std::uint64_t new_val) noexcept {
    return atomic_detail::ExchangeU64(addr, new_val);
}

/// 对应 `atomic.SwapUintptr`。
inline std::uintptr_t SwapUintptr(std::uintptr_t* addr,
                                  std::uintptr_t new_val) noexcept {
    return atomic_detail::ExchangeUptr(addr, new_val);
}

/// 对应 `atomic.SwapPointer`（`unsafe.Pointer` 版）。
inline void* SwapPointer(void** addr, void* new_val) noexcept {
    return atomic_detail::ExchangePtr(addr, new_val);
}

// ============================================================================
// 类型（8 个，对应 Go 的 type 声明；零值可用）
//
// 所有方法都像 Go 的 type.go 一样**委托给同名包级函数**，保证符号语义只有
// 一份实现。
// ============================================================================

/// 对应 `atomic.Bool`（Go 内部用 `uint32` 存储，见 type.go 的 `b32`）。
class Bool final {
public:
    Bool() noexcept = default;
    Bool(const Bool&) = delete;
    Bool& operator=(const Bool&) = delete;

    bool Load() const noexcept { return LoadUint32(&m_value) != 0; }

    void Store(bool val) noexcept { StoreUint32(&m_value, B32(val)); }

    bool Swap(bool new_val) noexcept {
        return SwapUint32(&m_value, B32(new_val)) != 0;
    }

    bool CompareAndSwap(bool old_val, bool new_val) noexcept {
        return CompareAndSwapUint32(&m_value, B32(old_val), B32(new_val));
    }

private:
    static std::uint32_t B32(bool val) noexcept { return val ? 1u : 0u; }

    std::uint32_t m_value{0};
};

/// 对应 `atomic.Int32`。
class Int32 final {
public:
    Int32() noexcept = default;
    Int32(const Int32&) = delete;
    Int32& operator=(const Int32&) = delete;

    std::int32_t Load() const noexcept { return LoadInt32(&m_value); }

    void Store(std::int32_t val) noexcept { StoreInt32(&m_value, val); }

    std::int32_t Swap(std::int32_t new_val) noexcept {
        return SwapInt32(&m_value, new_val);
    }

    bool CompareAndSwap(std::int32_t old_val, std::int32_t new_val) noexcept {
        return CompareAndSwapInt32(&m_value, old_val, new_val);
    }

    std::int32_t Add(std::int32_t delta) noexcept {
        return AddInt32(&m_value, delta);
    }

    std::int32_t And(std::int32_t mask) noexcept {
        return AndInt32(&m_value, mask);
    }

    std::int32_t Or(std::int32_t mask) noexcept {
        return OrInt32(&m_value, mask);
    }

private:
    std::int32_t m_value{0};
};

/// 对应 `atomic.Int64`（Go 用 `align64` 保证 64 位对齐，type.go）。
class Int64 final {
public:
    Int64() noexcept = default;
    Int64(const Int64&) = delete;
    Int64& operator=(const Int64&) = delete;

    std::int64_t Load() const noexcept { return LoadInt64(&m_value); }

    void Store(std::int64_t val) noexcept { StoreInt64(&m_value, val); }

    std::int64_t Swap(std::int64_t new_val) noexcept {
        return SwapInt64(&m_value, new_val);
    }

    bool CompareAndSwap(std::int64_t old_val, std::int64_t new_val) noexcept {
        return CompareAndSwapInt64(&m_value, old_val, new_val);
    }

    std::int64_t Add(std::int64_t delta) noexcept {
        return AddInt64(&m_value, delta);
    }

    std::int64_t And(std::int64_t mask) noexcept {
        return AndInt64(&m_value, mask);
    }

    std::int64_t Or(std::int64_t mask) noexcept {
        return OrInt64(&m_value, mask);
    }

private:
    std::int64_t m_value{0};
};

/// 对应 `atomic.Uint32`。
class Uint32 final {
public:
    Uint32() noexcept = default;
    Uint32(const Uint32&) = delete;
    Uint32& operator=(const Uint32&) = delete;

    std::uint32_t Load() const noexcept { return LoadUint32(&m_value); }

    void Store(std::uint32_t val) noexcept { StoreUint32(&m_value, val); }

    std::uint32_t Swap(std::uint32_t new_val) noexcept {
        return SwapUint32(&m_value, new_val);
    }

    bool CompareAndSwap(std::uint32_t old_val, std::uint32_t new_val) noexcept {
        return CompareAndSwapUint32(&m_value, old_val, new_val);
    }

    std::uint32_t Add(std::uint32_t delta) noexcept {
        return AddUint32(&m_value, delta);
    }

    std::uint32_t And(std::uint32_t mask) noexcept {
        return AndUint32(&m_value, mask);
    }

    std::uint32_t Or(std::uint32_t mask) noexcept {
        return OrUint32(&m_value, mask);
    }

private:
    std::uint32_t m_value{0};
};

/// 对应 `atomic.Uint64`。
class Uint64 final {
public:
    Uint64() noexcept = default;
    Uint64(const Uint64&) = delete;
    Uint64& operator=(const Uint64&) = delete;

    std::uint64_t Load() const noexcept { return LoadUint64(&m_value); }

    void Store(std::uint64_t val) noexcept { StoreUint64(&m_value, val); }

    std::uint64_t Swap(std::uint64_t new_val) noexcept {
        return SwapUint64(&m_value, new_val);
    }

    bool CompareAndSwap(std::uint64_t old_val, std::uint64_t new_val) noexcept {
        return CompareAndSwapUint64(&m_value, old_val, new_val);
    }

    std::uint64_t Add(std::uint64_t delta) noexcept {
        return AddUint64(&m_value, delta);
    }

    std::uint64_t And(std::uint64_t mask) noexcept {
        return AndUint64(&m_value, mask);
    }

    std::uint64_t Or(std::uint64_t mask) noexcept {
        return OrUint64(&m_value, mask);
    }

private:
    std::uint64_t m_value{0};
};

/// 对应 `atomic.Uintptr`。
class Uintptr final {
public:
    Uintptr() noexcept = default;
    Uintptr(const Uintptr&) = delete;
    Uintptr& operator=(const Uintptr&) = delete;

    std::uintptr_t Load() const noexcept { return LoadUintptr(&m_value); }

    void Store(std::uintptr_t val) noexcept { StoreUintptr(&m_value, val); }

    std::uintptr_t Swap(std::uintptr_t new_val) noexcept {
        return SwapUintptr(&m_value, new_val);
    }

    bool CompareAndSwap(std::uintptr_t old_val, std::uintptr_t new_val) noexcept {
        return CompareAndSwapUintptr(&m_value, old_val, new_val);
    }

    std::uintptr_t Add(std::uintptr_t delta) noexcept {
        return AddUintptr(&m_value, delta);
    }

    std::uintptr_t And(std::uintptr_t mask) noexcept {
        return AndUintptr(&m_value, mask);
    }

    std::uintptr_t Or(std::uintptr_t mask) noexcept {
        return OrUintptr(&m_value, mask);
    }

private:
    std::uintptr_t m_value{0};
};

/**
 * @brief 对应 `atomic.Pointer[T]`（Go 1.19+ 泛型版）；零值为 `nullptr`。
 *
 * @details 与 Go 的 `type.go` 一致：内部存储 `unsafe.Pointer`（这里是 `void*`），
 *          四个方法全部委托给 `LoadPointer/StorePointer/SwapPointer/
 *          CompareAndSwapPointer`。
 */
template <class T>
class Pointer final {
public:
    Pointer() noexcept = default;
    Pointer(const Pointer&) = delete;
    Pointer& operator=(const Pointer&) = delete;

    T* Load() const noexcept {
        return static_cast<T*>(LoadPointer(reinterpret_cast<void* const*>(&m_value)));
    }

    void Store(T* val) noexcept {
        StorePointer(reinterpret_cast<void**>(&m_value), val);
    }

    T* Swap(T* new_val) noexcept {
        return static_cast<T*>(
            SwapPointer(reinterpret_cast<void**>(&m_value), new_val));
    }

    bool CompareAndSwap(T* old_val, T* new_val) noexcept {
        return CompareAndSwapPointer(reinterpret_cast<void**>(&m_value), old_val,
                                     new_val);
    }

private:
    void* m_value{nullptr};
};

/**
 * @brief 对应 `atomic.Value`：可存放任意类型值的原子容器。
 *
 * @details 语义严格按 `value.go`：
 *          - 零值 `Load()` 返回空 `std::any`（Go 返回 nil）；
 *          - 所有 `Store`/`Swap` 的值必须是同一具体类型（否则抛
 *            `std::invalid_argument`，文本与 Go 的 panic 一致）；
 *          - `CompareAndSwap` 用**值相等**比较（`value.go` 的 `i != old`），
 *            且 `old`/`new` 类型必须一致、与当前值类型一致；
 *          - `Store(std::any)` 重载无法为任意类型生成 `operator==`，其后的
 *            `CompareAndSwap` 返回 false（Go 对不可比较类型会 panic）。
 *
 * @note 与 Go 的差异：Go 用 lock-free 的 CAS 标记（`firstStoreInProgress`），
 *       本实现用 `std::mutex`；并发可见性语义相同，性能不同。
 */
class Value final {
public:
    Value() = default;
    Value(const Value&) = delete;
    Value& operator=(const Value&) = delete;

    /// 对应 `atomic.Value.Load`；未 Store 过时返回空 `std::any`（Go 返回 nil）。
    std::any Load() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_value;
    }

    /// 对应 `atomic.Value.Store`（模板版：自动记录类型与相等比较器）。
    template <class T>
    void Store(T val) {
        using Stored = std::decay_t<T>;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::any incoming(Stored(std::move(val)));
        CheckStoreType(incoming, "sync/atomic: store of inconsistently typed value into Value");
        m_value = std::move(incoming);
        m_equal = &Equal<Stored>;
    }

    /// 对应 `atomic.Value.Store`（`std::any` 版：不注册比较器）。
    void Store(std::any val) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!val.has_value()) {
            throw std::invalid_argument("sync/atomic: store of nil value into Value");
        }
        CheckStoreType(val, "sync/atomic: store of inconsistently typed value into Value");
        m_value = std::move(val);
        m_equal = nullptr;
    }

    /// 对应 `atomic.Value.Swap`：写入新值并返回旧值（模板版）。
    template <class T>
    std::any Swap(T val) {
        using Stored = std::decay_t<T>;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::any incoming(Stored(std::move(val)));
        CheckStoreType(incoming, "sync/atomic: swap of inconsistently typed value into Value");
        std::any old = std::move(m_value);
        m_value = std::move(incoming);
        m_equal = &Equal<Stored>;
        return old;
    }

    /// 对应 `atomic.Value.Swap`（`std::any` 版：不注册比较器）。
    std::any Swap(std::any val) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!val.has_value()) {
            throw std::invalid_argument("sync/atomic: swap of nil value into Value");
        }
        CheckStoreType(val, "sync/atomic: swap of inconsistently typed value into Value");
        std::any old = std::move(m_value);
        m_value = std::move(val);
        m_equal = nullptr;
        return old;
    }

    /// 对应 `atomic.Value.CompareAndSwap`：当前值与 `old_val` 相等时写入 `new_val`。
    bool CompareAndSwap(std::any old_val, std::any new_val) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!new_val.has_value()) {
            throw std::invalid_argument(
                "sync/atomic: compare and swap of nil value into Value");
        }
        if (old_val.has_value() && !SameType(old_val, new_val)) {
            throw std::invalid_argument(
                "sync/atomic: compare and swap of inconsistently typed values into Value");
        }
        if (!m_value.has_value()) {
            if (!old_val.has_value()) {
                m_value = std::move(new_val);
                m_equal = nullptr;
                return true;
            }
            return false;
        }
        if (!SameType(m_value, new_val)) {
            throw std::invalid_argument(
                "sync/atomic: compare and swap of inconsistently typed value into Value");
        }
        if (m_equal == nullptr || !m_equal(m_value, old_val)) {
            return false;
        }
        m_value = std::move(new_val);
        return true;
    }

private:
    void CheckStoreType(const std::any& incoming, const char* message) const {
        if (m_value.has_value() && !SameType(m_value, incoming)) {
            throw std::invalid_argument(message);
        }
    }

    static bool SameType(const std::any& lhs, const std::any& rhs) noexcept {
        return lhs.type() == rhs.type();
    }

    template <class T>
    static bool Equal(const std::any& lhs, const std::any& rhs) {
        const T* left = std::any_cast<T>(&lhs);
        const T* right = std::any_cast<T>(&rhs);
        if (left == nullptr || right == nullptr) {
            return false;
        }
        return *left == *right;
    }

    mutable std::mutex m_mutex;
    std::any m_value;
    bool (*m_equal)(const std::any&, const std::any&){nullptr};
};

// ============================================================================
// 别名（项目内 `Atomic*` 命名风格；同名符号仍以 Go 名字为准）
// ============================================================================

using AtomicBool = Bool;
using AtomicInt32 = Int32;
using AtomicInt64 = Int64;
using AtomicUint32 = Uint32;
using AtomicUint64 = Uint64;
using AtomicUintptr = Uintptr;
template <class T>
using AtomicPointer = Pointer<T>;
using AtomicValue = Value;

}  // namespace go2cpp::go
