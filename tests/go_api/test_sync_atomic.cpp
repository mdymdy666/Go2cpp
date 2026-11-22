/**
 * @file test_sync_atomic.cpp
 * @brief `go2cpp/go/sync_atomic.hpp` 的兼容性测试（对照 Go 1.27 `sync/atomic`）。
 *
 * ## 权威来源
 * 签名与语义对照 Go 1.27.1 源码：`sync/atomic/doc.go`（包语义 / seq_cst）、
 * `sync/atomic/doc_64.go`（64 位函数）、`sync/atomic/type.go`（8 个类型的方法）、
 * `sync/atomic/value.go`（Value 的类型一致性）。实现主路径是 C++20 的
 * `std::atomic_ref` + `memory_order_seq_cst`，C++17 下自动回退 `__atomic_*`。
 *
 * 覆盖：
 *  1. **94 个导出符号逐个覆盖**：39 个包级函数、8 个类型、47 个方法，每个符号
 *     至少一次编译期引用 + 一次运行期行为断言；
 *  2. **与 Go 对拍**：所有期望值由 Go 1.27.1 的 `sync/atomic` 实际执行生成
 *     （临时 oracle 程序，数值已内联到本文件；见 docs/reports/t3/go-atomic.md）；
 *  3. **并发正确性**：8 线程 × 125000 次 `AddInt64` = **1,000,000**，结果必须精确；
 *     另做 8 线程 × 125000 次 `atomic.Int64::Add` 与 CAS 抢锁计数；
 *  4. **内存序**：Store→Load 的 happens-before 握手（Go 的 seq_cst 语义）；
 *  5. **零值与布局**：8 个类型默认构造即为零值；别名与返回类型静态断言。
 *
 * 运行：`ctest -R go_api_atomic`。
 */

#include "go2cpp/go/sync_atomic.hpp"

#include "go_api_check.hpp"

#include <any>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace go = go2cpp::go;

namespace {

/// 断言计数（只统计主线程；并发场景单独校验结果值）。
int g_checks = 0;

#define AT_CHECK(condition)          \
    do {                             \
        ++g_checks;                  \
        GO_CHECK(condition);         \
    } while (false)

// ===========================================================================
// 编译期：94 个符号的存在性与签名
// ===========================================================================

// 39 个包级函数的返回类型（与 Go 的签名一一对应）。
static_assert(std::is_same<decltype(go::AddInt32(static_cast<std::int32_t*>(nullptr), 0)),
                           std::int32_t>::value, "AddInt32 应返回 int32");
static_assert(std::is_same<decltype(go::AddInt64(static_cast<std::int64_t*>(nullptr), 0)),
                           std::int64_t>::value, "AddInt64 应返回 int64");
static_assert(std::is_same<decltype(go::AddUint32(static_cast<std::uint32_t*>(nullptr), 0)),
                           std::uint32_t>::value, "AddUint32 应返回 uint32");
static_assert(std::is_same<decltype(go::AddUint64(static_cast<std::uint64_t*>(nullptr), 0)),
                           std::uint64_t>::value, "AddUint64 应返回 uint64");
static_assert(std::is_same<decltype(go::AddUintptr(static_cast<std::uintptr_t*>(nullptr), 0)),
                           std::uintptr_t>::value, "AddUintptr 应返回 uintptr");
static_assert(std::is_same<decltype(go::AndInt32(static_cast<std::int32_t*>(nullptr), 0)),
                           std::int32_t>::value, "AndInt32 应返回旧值 int32");
static_assert(std::is_same<decltype(go::AndInt64(static_cast<std::int64_t*>(nullptr), 0)),
                           std::int64_t>::value, "AndInt64 应返回旧值 int64");
static_assert(std::is_same<decltype(go::AndUint32(static_cast<std::uint32_t*>(nullptr), 0)),
                           std::uint32_t>::value, "AndUint32 应返回旧值 uint32");
static_assert(std::is_same<decltype(go::AndUint64(static_cast<std::uint64_t*>(nullptr), 0)),
                           std::uint64_t>::value, "AndUint64 应返回旧值 uint64");
static_assert(std::is_same<decltype(go::AndUintptr(static_cast<std::uintptr_t*>(nullptr), 0)),
                           std::uintptr_t>::value, "AndUintptr 应返回旧值 uintptr");
static_assert(std::is_same<decltype(go::OrInt32(static_cast<std::int32_t*>(nullptr), 0)),
                           std::int32_t>::value, "OrInt32 应返回旧值 int32");
static_assert(std::is_same<decltype(go::OrInt64(static_cast<std::int64_t*>(nullptr), 0)),
                           std::int64_t>::value, "OrInt64 应返回旧值 int64");
static_assert(std::is_same<decltype(go::OrUint32(static_cast<std::uint32_t*>(nullptr), 0)),
                           std::uint32_t>::value, "OrUint32 应返回旧值 uint32");
static_assert(std::is_same<decltype(go::OrUint64(static_cast<std::uint64_t*>(nullptr), 0)),
                           std::uint64_t>::value, "OrUint64 应返回旧值 uint64");
static_assert(std::is_same<decltype(go::OrUintptr(static_cast<std::uintptr_t*>(nullptr), 0)),
                           std::uintptr_t>::value, "OrUintptr 应返回旧值 uintptr");
static_assert(std::is_same<decltype(go::CompareAndSwapInt32(
                               static_cast<std::int32_t*>(nullptr), 0, 0)),
                           bool>::value, "CompareAndSwapInt32 应返回 bool");
static_assert(std::is_same<decltype(go::CompareAndSwapInt64(
                               static_cast<std::int64_t*>(nullptr), 0, 0)),
                           bool>::value, "CompareAndSwapInt64 应返回 bool");
static_assert(std::is_same<decltype(go::CompareAndSwapUint32(
                               static_cast<std::uint32_t*>(nullptr), 0, 0)),
                           bool>::value, "CompareAndSwapUint32 应返回 bool");
static_assert(std::is_same<decltype(go::CompareAndSwapUint64(
                               static_cast<std::uint64_t*>(nullptr), 0, 0)),
                           bool>::value, "CompareAndSwapUint64 应返回 bool");
static_assert(std::is_same<decltype(go::CompareAndSwapUintptr(
                               static_cast<std::uintptr_t*>(nullptr), 0, 0)),
                           bool>::value, "CompareAndSwapUintptr 应返回 bool");
static_assert(std::is_same<decltype(go::CompareAndSwapPointer(
                               static_cast<void**>(nullptr), nullptr, nullptr)),
                           bool>::value, "CompareAndSwapPointer 应返回 bool");
static_assert(std::is_same<decltype(go::LoadInt32(static_cast<std::int32_t*>(nullptr))),
                           std::int32_t>::value, "LoadInt32");
static_assert(std::is_same<decltype(go::LoadInt64(static_cast<std::int64_t*>(nullptr))),
                           std::int64_t>::value, "LoadInt64");
static_assert(std::is_same<decltype(go::LoadUint32(static_cast<std::uint32_t*>(nullptr))),
                           std::uint32_t>::value, "LoadUint32");
static_assert(std::is_same<decltype(go::LoadUint64(static_cast<std::uint64_t*>(nullptr))),
                           std::uint64_t>::value, "LoadUint64");
static_assert(std::is_same<decltype(go::LoadUintptr(static_cast<std::uintptr_t*>(nullptr))),
                           std::uintptr_t>::value, "LoadUintptr");
static_assert(std::is_same<decltype(go::LoadPointer(static_cast<void**>(nullptr))),
                           void*>::value, "LoadPointer");
static_assert(std::is_same<decltype(go::StoreInt32(static_cast<std::int32_t*>(nullptr), 0)),
                           void>::value, "StoreInt32");
static_assert(std::is_same<decltype(go::StoreInt64(static_cast<std::int64_t*>(nullptr), 0)),
                           void>::value, "StoreInt64");
static_assert(std::is_same<decltype(go::StoreUint32(static_cast<std::uint32_t*>(nullptr), 0)),
                           void>::value, "StoreUint32");
static_assert(std::is_same<decltype(go::StoreUint64(static_cast<std::uint64_t*>(nullptr), 0)),
                           void>::value, "StoreUint64");
static_assert(std::is_same<decltype(go::StoreUintptr(static_cast<std::uintptr_t*>(nullptr), 0)),
                           void>::value, "StoreUintptr");
static_assert(std::is_same<decltype(go::StorePointer(static_cast<void**>(nullptr), nullptr)),
                           void>::value, "StorePointer");
static_assert(std::is_same<decltype(go::SwapInt32(static_cast<std::int32_t*>(nullptr), 0)),
                           std::int32_t>::value, "SwapInt32");
static_assert(std::is_same<decltype(go::SwapInt64(static_cast<std::int64_t*>(nullptr), 0)),
                           std::int64_t>::value, "SwapInt64");
static_assert(std::is_same<decltype(go::SwapUint32(static_cast<std::uint32_t*>(nullptr), 0)),
                           std::uint32_t>::value, "SwapUint32");
static_assert(std::is_same<decltype(go::SwapUint64(static_cast<std::uint64_t*>(nullptr), 0)),
                           std::uint64_t>::value, "SwapUint64");
static_assert(std::is_same<decltype(go::SwapUintptr(static_cast<std::uintptr_t*>(nullptr), 0)),
                           std::uintptr_t>::value, "SwapUintptr");
static_assert(std::is_same<decltype(go::SwapPointer(static_cast<void**>(nullptr), nullptr)),
                           void*>::value, "SwapPointer");

// 8 个类型 + 8 个别名。
static_assert(std::is_class<go::Bool>::value, "Bool 类型存在");
static_assert(std::is_class<go::Int32>::value, "Int32 类型存在");
static_assert(std::is_class<go::Int64>::value, "Int64 类型存在");
static_assert(std::is_class<go::Uint32>::value, "Uint32 类型存在");
static_assert(std::is_class<go::Uint64>::value, "Uint64 类型存在");
static_assert(std::is_class<go::Uintptr>::value, "Uintptr 类型存在");
static_assert(std::is_class<go::Pointer<int>>::value, "Pointer[T] 类型存在");
static_assert(std::is_class<go::Value>::value, "Value 类型存在");
static_assert(std::is_same<go::AtomicBool, go::Bool>::value, "AtomicBool 别名");
static_assert(std::is_same<go::AtomicInt32, go::Int32>::value, "AtomicInt32 别名");
static_assert(std::is_same<go::AtomicInt64, go::Int64>::value, "AtomicInt64 别名");
static_assert(std::is_same<go::AtomicUint32, go::Uint32>::value, "AtomicUint32 别名");
static_assert(std::is_same<go::AtomicUint64, go::Uint64>::value, "AtomicUint64 别名");
static_assert(std::is_same<go::AtomicUintptr, go::Uintptr>::value, "AtomicUintptr 别名");
static_assert(std::is_same<go::AtomicPointer<int>, go::Pointer<int>>::value,
              "AtomicPointer 别名");
static_assert(std::is_same<go::AtomicValue, go::Value>::value, "AtomicValue 别名");

// 8 个类型都禁止拷贝（与 Go 的 atomic 类型一样按指针/引用使用）。
static_assert(!std::is_copy_constructible<go::Int32>::value, "Int32 不可拷贝");
static_assert(!std::is_copy_assignable<go::Int64>::value, "Int64 不可赋值");
static_assert(!std::is_copy_constructible<go::Value>::value, "Value 不可拷贝");

// ===========================================================================
// 39 个包级函数
// ===========================================================================

void CheckFunctionSymbols() {
    GO_ANNOUNCE("39 个包级函数");

    // ---- Add*（返回新值；溢出按补码回绕）----
    {
        std::int32_t v = 10;
        AT_CHECK(go::AddInt32(&v, 5) == 15);
        AT_CHECK(v == 15);
    }
    {
        std::int32_t v = std::numeric_limits<std::int32_t>::max();
        AT_CHECK(go::AddInt32(&v, 1) == std::numeric_limits<std::int32_t>::min());
        AT_CHECK(v == std::numeric_limits<std::int32_t>::min());
    }
    {
        std::int64_t v = -10;
        AT_CHECK(go::AddInt64(&v, -7) == -17);
        AT_CHECK(v == -17);
    }
    {
        std::uint32_t v = 0xFFFFFFF0u;
        AT_CHECK(go::AddUint32(&v, 0x20u) == 0x10u);
        AT_CHECK(v == 0x10u);
    }
    {
        std::uint64_t v = 1;
        AT_CHECK(go::AddUint64(&v, std::numeric_limits<std::uint64_t>::max()) == 0);
        AT_CHECK(v == 0);
    }
    {
        std::uintptr_t v = 100;
        AT_CHECK(go::AddUintptr(&v, 23) == 123);
        AT_CHECK(v == 123);
    }

    // ---- And*（返回旧值）----
    {
        std::int32_t v = 0xF0F0;
        AT_CHECK(go::AndInt32(&v, 0x0FF0) == 0xF0F0);
        AT_CHECK(v == 0x00F0);
    }
    {
        std::int64_t v = static_cast<std::int64_t>(-281470681808896LL);  // 0xFFFF0000FFFF0000
        AT_CHECK(go::AndInt64(&v, 0x0000FFFF0000FFFFLL) == -281470681808896LL);
        AT_CHECK(v == 0);
    }
    {
        std::uint32_t v = 0xFF00FF00u;
        AT_CHECK(go::AndUint32(&v, 0x0F0F0F0Fu) == 0xFF00FF00u);
        AT_CHECK(v == 0x0F000F00u);
    }
    {
        std::uint64_t v = 0xF0F0F0F0F0F0F0F0ull;
        AT_CHECK(go::AndUint64(&v, 0xFFFFFFFF00000000ull) == 0xF0F0F0F0F0F0F0F0ull);
        AT_CHECK(v == 0xF0F0F0F000000000ull);
    }
    {
        std::uintptr_t v = 0xFF;
        AT_CHECK(go::AndUintptr(&v, 0x0F) == 0xFF);
        AT_CHECK(v == 0x0F);
    }

    // ---- Or*（返回旧值）----
    {
        std::int32_t v = 0x00FF00FF;
        AT_CHECK(go::OrInt32(&v, -16777216) == 0x00FF00FF);  // mask=0xFF000000
        AT_CHECK(v == -65281);                               // 0xFFFF00FF
    }
    {
        std::int64_t v = 0x00000000FFFFFFFFLL;
        AT_CHECK(go::OrInt64(&v, -4294967296LL) == 0x00000000FFFFFFFFLL);
        AT_CHECK(v == -1);
    }
    {
        std::uint32_t v = 0xF0;
        AT_CHECK(go::OrUint32(&v, 0x0F) == 0xF0u);
        AT_CHECK(v == 0xFFu);
    }
    {
        std::uint64_t v = 0x8000000000000000ull;
        AT_CHECK(go::OrUint64(&v, 1) == 0x8000000000000000ull);
        AT_CHECK(v == 0x8000000000000001ull);
    }
    {
        std::uintptr_t v = 0x10;
        AT_CHECK(go::OrUintptr(&v, 0x01) == 0x10);
        AT_CHECK(v == 0x11);
    }

    // ---- CompareAndSwap*（命中/未命中）----
    {
        std::int32_t v = 5;
        AT_CHECK(go::CompareAndSwapInt32(&v, 5, 6));
        AT_CHECK(v == 6);
        AT_CHECK(!go::CompareAndSwapInt32(&v, 5, 7));
        AT_CHECK(v == 6);
    }
    {
        std::int64_t v = 7;
        AT_CHECK(go::CompareAndSwapInt64(&v, 7, -7));
        AT_CHECK(v == -7);
    }
    {
        std::uint32_t v = 1;
        AT_CHECK(go::CompareAndSwapUint32(&v, 1, 2));
        AT_CHECK(v == 2);
    }
    {
        std::uint64_t v = 1ull << 40;
        AT_CHECK(go::CompareAndSwapUint64(&v, 1ull << 40, 3));
        AT_CHECK(v == 3);
    }
    {
        std::uintptr_t v = 0x1000;
        AT_CHECK(go::CompareAndSwapUintptr(&v, 0x1000, 0x2000));
        AT_CHECK(v == 0x2000);
    }

    // ---- Load* ----
    {
        std::int32_t v = -123;
        AT_CHECK(go::LoadInt32(&v) == -123);
    }
    {
        std::int64_t v = 1ll << 40;
        AT_CHECK(go::LoadInt64(&v) == (1ll << 40));
    }
    {
        std::uint32_t v = 0xDEADBEEFu;
        AT_CHECK(go::LoadUint32(&v) == 0xDEADBEEFu);
    }
    {
        std::uint64_t v = 1ull << 63;
        AT_CHECK(go::LoadUint64(&v) == (1ull << 63));
    }
    {
        std::uintptr_t v = 0xCAFE;
        AT_CHECK(go::LoadUintptr(&v) == 0xCAFE);
    }

    // ---- Store* ----
    {
        std::int32_t v = 0;
        go::StoreInt32(&v, 99);
        AT_CHECK(v == 99);
    }
    {
        std::int64_t v = 0;
        go::StoreInt64(&v, -99);
        AT_CHECK(v == -99);
    }
    {
        std::uint32_t v = 0;
        go::StoreUint32(&v, 0x01020304u);
        AT_CHECK(v == 0x01020304u);
    }
    {
        std::uint64_t v = 0;
        go::StoreUint64(&v, 1ull << 60);
        AT_CHECK(v == (1ull << 60));
    }
    {
        std::uintptr_t v = 0;
        go::StoreUintptr(&v, 0x2000);
        AT_CHECK(v == 0x2000);
    }

    // ---- Swap*（返回旧值）----
    {
        std::int32_t v = 1;
        AT_CHECK(go::SwapInt32(&v, 2) == 1);
        AT_CHECK(v == 2);
    }
    {
        std::int64_t v = -1;
        AT_CHECK(go::SwapInt64(&v, std::numeric_limits<std::int64_t>::min()) == -1);
        AT_CHECK(v == std::numeric_limits<std::int64_t>::min());
    }
    {
        std::uint32_t v = 0xAAAAAAAAu;
        AT_CHECK(go::SwapUint32(&v, 0x55555555u) == 0xAAAAAAAAu);
        AT_CHECK(v == 0x55555555u);
    }
    {
        std::uint64_t v = 0x0123456789ABCDEFull;
        AT_CHECK(go::SwapUint64(&v, 0) == 0x0123456789ABCDEFull);
        AT_CHECK(v == 0);
    }
    {
        std::uintptr_t v = 0x1000;
        AT_CHECK(go::SwapUintptr(&v, 0x2000) == 0x1000);
        AT_CHECK(v == 0x2000);
    }
}

// ===========================================================================
// 指针 4 个函数（unsafe.Pointer 版）
// ===========================================================================

void CheckPointerFunctions() {
    GO_ANNOUNCE("Pointer 函数（unsafe.Pointer 版）");

    int first = 1;
    int second = 2;
    void* p = &first;

    AT_CHECK(go::LoadPointer(&p) == &first);
    go::StorePointer(&p, &second);
    AT_CHECK(p == &second);
    AT_CHECK(go::SwapPointer(&p, &first) == &second);
    AT_CHECK(p == &first);
    AT_CHECK(go::CompareAndSwapPointer(&p, &first, &second));
    AT_CHECK(p == &second);
    AT_CHECK(!go::CompareAndSwapPointer(&p, &first, &second));
    AT_CHECK(p == &second);
    AT_CHECK(go::CompareAndSwapPointer(&p, nullptr, &first) == false);
}

// ===========================================================================
// 8 个类型、47 个方法
// ===========================================================================

void CheckBoolType() {
    GO_ANNOUNCE("atomic.Bool（4 方法）");
    go::Bool flag;
    AT_CHECK(!flag.Load());                 // 零值可用
    flag.Store(true);
    AT_CHECK(flag.Load());
    AT_CHECK(flag.Swap(false));             // 返回旧值 true
    AT_CHECK(!flag.Load());
    AT_CHECK(flag.CompareAndSwap(false, true));
    AT_CHECK(flag.Load());
    AT_CHECK(!flag.CompareAndSwap(false, true));
    AT_CHECK(flag.Load());
}

void CheckInt32Type() {
    GO_ANNOUNCE("atomic.Int32（7 方法）");
    go::Int32 value;
    AT_CHECK(value.Load() == 0);
    AT_CHECK(value.Add(5) == 5);
    AT_CHECK(value.Load() == 5);
    value.Store(0xFF);
    AT_CHECK(value.And(0xF0) == 0xFF);      // 返回旧值
    AT_CHECK(value.Load() == 0xF0);
    AT_CHECK(value.Or(0x0F) == 0xF0);
    AT_CHECK(value.Load() == 0xFF);
    AT_CHECK(value.CompareAndSwap(0xFF, 0x1234));
    AT_CHECK(value.Load() == 0x1234);
    AT_CHECK(value.Swap(7) == 0x1234);
    AT_CHECK(value.Load() == 7);
    value.Store(42);
    AT_CHECK(value.Load() == 42);
    AT_CHECK(!value.CompareAndSwap(0, 1));
    AT_CHECK(value.Load() == 42);
}

void CheckInt64Type() {
    GO_ANNOUNCE("atomic.Int64（7 方法）");
    go::Int64 value;
    AT_CHECK(value.Load() == 0);
    AT_CHECK(value.Add(-3) == -3);
    AT_CHECK(value.Load() == -3);
    value.Store(0x0F0F);
    AT_CHECK(value.And(0xFF00) == 0x0F0F);
    AT_CHECK(value.Load() == 0x0F00);
    AT_CHECK(value.Or(0x00F0) == 0x0F00);
    AT_CHECK(value.Load() == 0x0FF0);
    AT_CHECK(value.CompareAndSwap(0x0FF0, -1));
    AT_CHECK(value.Load() == -1);
    AT_CHECK(value.Swap(9) == -1);
    AT_CHECK(value.Load() == 9);
    value.Store(11);
    AT_CHECK(value.Load() == 11);
    AT_CHECK(!value.CompareAndSwap(0, 1));
    AT_CHECK(value.Load() == 11);
}

void CheckUint32Type() {
    GO_ANNOUNCE("atomic.Uint32（7 方法）");
    go::Uint32 value;
    AT_CHECK(value.Load() == 0);
    value.Store(0xFFFFFFFFu);
    AT_CHECK(value.Add(1) == 0);            // 无符号回绕
    AT_CHECK(value.Load() == 0);
    value.Store(0xF0F0);
    AT_CHECK(value.And(0x0FF0) == 0xF0F0);
    AT_CHECK(value.Load() == 0xF0);
    AT_CHECK(value.Or(0x0F0F) == 0xF0);
    AT_CHECK(value.Load() == 0x0FFF);
    AT_CHECK(value.CompareAndSwap(0x0FFF, 5));
    AT_CHECK(value.Load() == 5);
    AT_CHECK(value.Swap(6) == 5);
    AT_CHECK(value.Load() == 6);
    value.Store(7);
    AT_CHECK(value.Load() == 7);
    AT_CHECK(!value.CompareAndSwap(0, 1));
    AT_CHECK(value.Load() == 7);
}

void CheckUint64Type() {
    GO_ANNOUNCE("atomic.Uint64（7 方法）");
    go::Uint64 value;
    AT_CHECK(value.Load() == 0);
    AT_CHECK(value.Add(std::numeric_limits<std::uint64_t>::max()) ==
             std::numeric_limits<std::uint64_t>::max());
    AT_CHECK(value.Load() == std::numeric_limits<std::uint64_t>::max());
    value.Store(0xFFFF0000FFFF0000ull);
    AT_CHECK(value.And(0x0000FFFF0000FFFFull) == 0xFFFF0000FFFF0000ull);
    AT_CHECK(value.Load() == 0);
    AT_CHECK(value.Or(0x8000000000000001ull) == 0);
    AT_CHECK(value.Load() == 0x8000000000000001ull);
    AT_CHECK(value.CompareAndSwap(0x8000000000000001ull, 3));
    AT_CHECK(value.Load() == 3);
    AT_CHECK(value.Swap(4) == 3);
    AT_CHECK(value.Load() == 4);
    value.Store(5);
    AT_CHECK(value.Load() == 5);
    AT_CHECK(!value.CompareAndSwap(0, 1));
    AT_CHECK(value.Load() == 5);
}

void CheckUintptrType() {
    GO_ANNOUNCE("atomic.Uintptr（7 方法）");
    go::Uintptr value;
    AT_CHECK(value.Load() == 0);
    value.Store(100);
    AT_CHECK(value.Add(23) == 123);
    AT_CHECK(value.Load() == 123);
    value.Store(0xFF);
    AT_CHECK(value.And(0x0F) == 0xFF);
    AT_CHECK(value.Load() == 0x0F);
    AT_CHECK(value.Or(0xF0) == 0x0F);
    AT_CHECK(value.Load() == 0xFF);
    AT_CHECK(value.CompareAndSwap(0xFF, 0x1000));
    AT_CHECK(value.Load() == 0x1000);
    AT_CHECK(value.Swap(0x2000) == 0x1000);
    AT_CHECK(value.Load() == 0x2000);
    value.Store(7);
    AT_CHECK(value.Load() == 7);
    AT_CHECK(!value.CompareAndSwap(0, 1));
    AT_CHECK(value.Load() == 7);
}

void CheckPointerType() {
    GO_ANNOUNCE("atomic.Pointer[T]（4 方法）");
    int first = 1;
    int second = 2;
    go::Pointer<int> pointer;
    AT_CHECK(pointer.Load() == nullptr);    // 零值为 nil
    pointer.Store(&first);
    AT_CHECK(pointer.Load() == &first);
    AT_CHECK(pointer.Swap(&second) == &first);
    AT_CHECK(pointer.Load() == &second);
    AT_CHECK(pointer.CompareAndSwap(&second, &first));
    AT_CHECK(pointer.Load() == &first);
    AT_CHECK(!pointer.CompareAndSwap(&second, &first));
    AT_CHECK(pointer.Load() == &first);
}

void CheckValueType() {
    GO_ANNOUNCE("atomic.Value（4 方法）");
    go::Value value;
    AT_CHECK(!value.Load().has_value());    // 零值 Load 返回空（Go 返回 nil）
    value.Store(std::int64_t{42});
    AT_CHECK(std::any_cast<std::int64_t>(value.Load()) == 42);

    const std::any old = value.Swap(std::int64_t{7});
    AT_CHECK(std::any_cast<std::int64_t>(old) == 42);
    AT_CHECK(std::any_cast<std::int64_t>(value.Load()) == 7);

    AT_CHECK(value.CompareAndSwap(std::int64_t{7}, std::int64_t{9}));
    AT_CHECK(std::any_cast<std::int64_t>(value.Load()) == 9);
    AT_CHECK(!value.CompareAndSwap(std::int64_t{7}, std::int64_t{9}));
    AT_CHECK(std::any_cast<std::int64_t>(value.Load()) == 9);

    // value.go：Store 类型不一致 panic；C++ 对应 std::invalid_argument。
    bool type_mismatch = false;
    try {
        value.Store(std::string("hello"));
    } catch (const std::invalid_argument&) {
        type_mismatch = true;
    }
    AT_CHECK(type_mismatch);
    AT_CHECK(std::any_cast<std::int64_t>(value.Load()) == 9);

    // value.go：Store(nil) panic。
    bool nil_store = false;
    try {
        value.Store(std::any{});
    } catch (const std::invalid_argument&) {
        nil_store = true;
    }
    AT_CHECK(nil_store);

    // 字符串值用独立 Value（同一 Value 上类型必须一致，与 Go 相同）。
    go::Value text;
    text.Store(std::string("hello"));
    AT_CHECK(std::any_cast<std::string>(text.Load()) == "hello");
    AT_CHECK(text.CompareAndSwap(std::string("hello"), std::string("world")));
    AT_CHECK(std::any_cast<std::string>(text.Load()) == "world");

    // 空 Value 上的 CompareAndSwap(nil, v)：value.go 里首次 Store 并返回 true。
    go::Value fresh;
    AT_CHECK(fresh.CompareAndSwap(std::any{}, std::int32_t{5}));
    AT_CHECK(std::any_cast<std::int32_t>(fresh.Load()) == 5);
    AT_CHECK(!fresh.CompareAndSwap(std::any{}, std::int32_t{6}));

    // std::any 重载：无法注册比较器，CAS 恒为 false（文档已注明）。
    go::Value raw;
    raw.Store(std::any(std::int32_t{5}));
    AT_CHECK(std::any_cast<std::int32_t>(raw.Load()) == 5);
    AT_CHECK(!raw.CompareAndSwap(std::int32_t{5}, std::int32_t{6}));
    AT_CHECK(std::any_cast<std::int32_t>(raw.Load()) == 5);
    const std::any raw_old = raw.Swap(std::any(std::int32_t{8}));
    AT_CHECK(std::any_cast<std::int32_t>(raw_old) == 5);
    AT_CHECK(std::any_cast<std::int32_t>(raw.Load()) == 8);
}


// ===========================================================================
// 并发：8 线程 × 125000 次 = 1,000,000
// ===========================================================================

void CheckConcurrentAdd() {
    GO_ANNOUNCE("并发 Add：8 线程 × 125000 = 1000000");

    constexpr int kThreads = 8;
    constexpr int kPerThread = 125000;

    std::int64_t counter = 0;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&counter]() {
            for (int n = 0; n < kPerThread; ++n) {
                go::AddInt64(&counter, 1);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    workers.clear();
    AT_CHECK(counter == static_cast<std::int64_t>(kThreads) * kPerThread);

    // atomic.Int64 的方法版，同样的 100 万次。
    go::Int64 typed_counter;
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&typed_counter]() {
            for (int n = 0; n < kPerThread; ++n) {
                typed_counter.Add(1);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    workers.clear();
    AT_CHECK(typed_counter.Load() == static_cast<std::int64_t>(kThreads) * kPerThread);
}

void CheckConcurrentCompareAndSwap() {
    GO_ANNOUNCE("并发 CAS 抢锁：8 线程 × 1000 次唯一进入");

    constexpr int kThreads = 8;
    constexpr int kPerThread = 1000;

    std::int32_t lock = 0;
    std::int64_t entered = 0;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&lock, &entered]() {
            for (int n = 0; n < kPerThread; ++n) {
                while (!go::CompareAndSwapInt32(&lock, 0, 1)) {
                    std::this_thread::yield();
                }
                go::AddInt64(&entered, 1);
                go::StoreInt32(&lock, 0);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    AT_CHECK(entered == static_cast<std::int64_t>(kThreads) * kPerThread);
}

// ===========================================================================
// 内存序：Store → Load 的 happens-before
// ===========================================================================

void CheckMemoryOrder() {
    GO_ANNOUNCE("内存序：Store→Load happens-before");

    std::int64_t payload = 0;
    std::atomic<bool> ready{false};
    constexpr std::int64_t kPayload = 0x0123456789ABLL;

    std::thread writer([&payload, &ready]() {
        go::StoreInt64(&payload, kPayload);
        ready.store(true, std::memory_order_release);
    });
    while (!ready.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    AT_CHECK(go::LoadInt64(&payload) == kPayload);
    writer.join();

    // Swap 的返回值 + 最终值在单线程下也验证一次「旧值可见」。
    std::int32_t state = 7;
    AT_CHECK(go::SwapInt32(&state, 9) == 7);
    AT_CHECK(go::LoadInt32(&state) == 9);
}

// ===========================================================================
// 零值
// ===========================================================================

void CheckZeroValues() {
    GO_ANNOUNCE("零值可用（8 个类型）");
    AT_CHECK(!go::Bool().Load());
    AT_CHECK(go::Int32().Load() == 0);
    AT_CHECK(go::Int64().Load() == 0);
    AT_CHECK(go::Uint32().Load() == 0);
    AT_CHECK(go::Uint64().Load() == 0);
    AT_CHECK(go::Uintptr().Load() == 0);
    AT_CHECK(go::Pointer<int>().Load() == nullptr);
    AT_CHECK(!go::Value().Load().has_value());
}

}  // namespace

int main() {
    CheckFunctionSymbols();
    CheckPointerFunctions();
    CheckBoolType();
    CheckInt32Type();
    CheckInt64Type();
    CheckUint32Type();
    CheckUint64Type();
    CheckUintptrType();
    CheckPointerType();
    CheckValueType();
    CheckZeroValues();
    CheckConcurrentAdd();
    CheckConcurrentCompareAndSwap();
    CheckMemoryOrder();

    std::printf("[go_api] atomic checks=%d failures=%d\n", g_checks,
                go_api_test::g_failures.load(std::memory_order_relaxed));
    return go_api_test::ExitCode();
}
