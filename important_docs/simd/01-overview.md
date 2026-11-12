# SIMD / 并行计算跨平台加速调研（一）：运行时派发、可移植抽象与 Windows 落地

> 调研对象：simdjson、Google Highway、xxHash、Blosc2、GCC/Clang/MSVC 编译器特性、ARM NEON 与 x86 SSE/AVX 语义差异。
>
> 代码基线：`/UserData/CodexWorkSpace/Go2cpp`，HEAD `af94529`（2026-11-12）。
>
> 上游源码基线（均为本地浅克隆后逐文件阅读，不是博客转述）：
>
> | 项目 | commit | 调研时临时只读路径（任务结束清理） |
> |---|---|---|
> | simdjson | `05da81d4539f6c41cd3993026a045d60bc96c2f1` | `.dsh_tmp/simd_src/simdjson` |
> | Highway | `0e0a01dac5321dafec478d781487d1323492359e` | `.dsh_tmp/simd_src/highway` |
> | xxHash | `2ec67caeb18ec15ae60c0853174331089acddfc0` | `.dsh_tmp/simd_src/xxHash` |
> | c-blosc2 | `9168d0c0cc835c0a94b60b17bae53c4854e1b73f` | `.dsh_tmp/simd_src/c-blosc2` |
>
> 引用约定：`文件:函数` 指上游源码中的真实函数；项目内文件指真树中的真实文件。无法在本机验证的结论标 **待核实**。本文只读源码与写文档，没有修改任何实现代码。

---

## 0. 先给结论

1. **simdjson 不是“多编译单元 + `__builtin_cpu_supports`”**。它把多个 ISA 实现放进同一个 `src/simdjson.cpp` 聚合 TU，用 GCC/Clang 的 `target` pragma 划分 target region；CPU 检测用 CPUID + XGETBV（MSVC 也是），不是 `__builtin_cpu_supports`。运行期通过 `implementation` 虚接口和优先级列表选择，`fallback` 是纯标量实现。
2. **Highway 的“一次编写、多目标编译”本质是“当前 TU 按目标反复自我包含”**：`foreach_target.h` 对每个 `HWY_TARGET` 重新 `#include HWY_TARGET_INCLUDE`，用 `HWY_TARGET_TOGGLE` 翻转 include guard，最后恢复静态目标；每个目标生成独立 `HWY_NAMESPACE`，再由 `HWY_EXPORT` 函数指针表 + `HWY_DYNAMIC_DISPATCH` 分发。
3. **xxHash 与 Blosc2 代表了两种小内核组织**：xxHash 把 SSE2/AVX2/AVX-512/NEON 内核放在同一个头里，按编译期 `XXH_VECTOR` 选一个，另提供可选的 `xxh_x86dispatch.c` 运行期表；Blosc2 把每个 ISA 的 shuffle 源文件单独编译（MSVC 用 `/arch:AVX2`），再用 `shuffle_implementation_t` 函数指针表和 `InitOnceExecuteOnce`/`pthread_once` 选择。Blosc2 是“Windows 多编译单元 + 函数指针”的现成工业样例。
4. **MSVC 没有与 GCC `__attribute__((target))` 等价的公开函数级目标属性**；其 `/arch` 是编译单元级代码生成选项。GCC 的 `target_clones` 依赖 ELF IFUNC 和动态链接器 resolver，不能直接搬到 PE/COFF；Clang 在 `x86_64-pc-windows-msvc` 目标上虽然会生成 clone，但会留下 `__cpu_model`/`__cpu_indicator_init` 未定义引用（本地 clang 18 探针，见 §4.3），不能作为 cl.exe 方案。
5. **ARM NEON 与 x86 的关键差异不是“都是 128 位所以一样”**：NEON 固定 128 位、无通用 gather、32/64 位饱和加减是原生指令；x86 有 128/256/512 位、AVX2 有 gather、但饱和加减只到 8/16 位。统一封装必须把 `gather` 和 `add_sat` 做成“语义接口”，而不是直接暴露 intrinsics。
6. **本项目建议选“函数指针 dispatch + 每内核多版本编译单元 + 标量参考实现”**，复用已有的 `include/go2cpp/platform/cpu_features.hpp`，不引入 Highway/simde 作为第一批依赖。理由见 §6：Windows/MSVC 一等公民、内核少且语义敏感、构建/ABI/代码尺寸可控。现有 `src/storage/format.hpp:ComparePrefix` 在 GCC/Clang 上用 `target("avx2")` + `__builtin_cpu_supports`，MSVC 直接落回标量，这正是需要被新机制替代的现状。

---

## 1. simdjson：target region + 虚拟实现表 + 手写 CPUID

### 1.1 多版本如何组织

simdjson 的常规构建只编译一个源文件：

```cmake
# simdjson/CMakeLists.txt:204
set(SIMDJSON_SOURCES src/simdjson.cpp)
add_library(simdjson ${SIMDJSON_SOURCES})
```

`src/simdjson.cpp` 再按宏把各 ISA 的 `.cpp` 包进来：

```cpp
// simdjson/src/simdjson.cpp:6-31（节选）
#include <to_chars.cpp>
#include <from_chars.cpp>
#include <internal/error_tables.cpp>
...
#include <implementation.cpp>

#define SIMDJSON_CONDITIONAL_INCLUDE

#if SIMDJSON_IMPLEMENTATION_ARM64
#include <arm64.cpp>
#endif
#if SIMDJSON_IMPLEMENTATION_HASWELL
#include <haswell.cpp>
#endif
#if SIMDJSON_IMPLEMENTATION_ICELAKE
#include <icelake.cpp>
#endif
...
#if SIMDJSON_IMPLEMENTATION_FALLBACK
#include <fallback.cpp>
#endif
```

每个 `haswell.cpp` / `westmere.cpp` 在文件开头包含对应的 `begin.h`，在结尾包含 `end.h`。`begin.h` 用 target region 把这一整段函数标成某个 ISA：

```cpp
// simdjson/include/simdjson/haswell/begin.h:1-13（节选）
#define SIMDJSON_IMPLEMENTATION haswell

#include "simdjson/haswell/base.h"
#include "simdjson/haswell/intrinsics.h"

#if !SIMDJSON_CAN_ALWAYS_RUN_HASWELL
#if defined(__clang__)
SIMDJSON_TARGET_REGION("avx2,bmi,bmi2,pclmul,lzcnt,popcnt")
#else
SIMDJSON_TARGET_REGION("avx2,bmi,pclmul,lzcnt,popcnt")
#endif
#endif
```

`SIMDJSON_TARGET_REGION` 的实现是编译器 pragma：

```cpp
// simdjson/include/simdjson/portability.h:169-181（节选）
#if defined(SIMDJSON_IS_X86_64) || defined(SIMDJSON_IS_LSX)
#ifdef __clang__
#define SIMDJSON_TARGET_REGION(T) \
  _Pragma(SIMDJSON_STRINGIFY( \
      clang attribute push(__attribute__((target(T))), apply_to = function)))
#define SIMDJSON_UNTARGET_REGION _Pragma("clang attribute pop")
#elif defined(__GNUC__)
#define SIMDJSON_TARGET_REGION(T) \
  _Pragma("GCC push_options") _Pragma(SIMDJSON_STRINGIFY(GCC target(T)))
#define SIMDJSON_UNTARGET_REGION _Pragma("GCC pop_options")
#endif
#endif
```

关键点：

- 这是 **同 TU 内的 target region**，不是“每个 ISA 一个 `.cpp` 编译单元”。所以不能把 simdjson 描述成“多版本 TU 构建”的范例；它真正的“隔离”在函数属性/pragma 层。
- 没有 MSVC 分支时，`SIMDJSON_TARGET_REGION` 退化为空宏（`portability.h:183-185`）。MSVC 下 haswell 代码若被启用，仍可依赖 MSVC 对 AVX2 intrinsics 的支持而编译；但这不等于 MSVC 获得了函数级 target 代码生成，原因和风险见 §4.4（本机无 MSVC，标 **待核实**）。
- `fallback.cpp` 不包含任何 target region，使用 `char_table` 逐字节扫描（`simdjson/src/fallback.cpp:stage1::structural_scanner::scan`），是真正的标量参考实现。

### 1.2 CPU 检测：CPUID + XGETBV，不是 `__builtin_cpu_supports`

对 x86，`src/internal/isadetection.h:detect_supported_architectures()`（第 202 行起）做如下检查：

```cpp
// simdjson/src/internal/isadetection.h:202-280（节选，去掉注释）
static inline uint32_t detect_supported_architectures() {
  uint32_t eax, ebx, ecx, edx;
  uint32_t host_isa = 0x0;

  eax = 0x1;
  ecx = 0x0;
  cpuid(&eax, &ebx, &ecx, &edx);

  if (ecx & cpuid_sse42_bit) {
    host_isa |= instruction_set::SSE42;
  } else {
    return host_isa; // everything after is redundant
  }

  if (ecx & cpuid_pclmulqdq_bit) {
    host_isa |= instruction_set::PCLMULQDQ;
  }

  if ((ecx & cpuid_osxsave) != cpuid_osxsave) {
    return host_isa;
  }

  uint64_t xcr0 = xgetbv();
  if ((xcr0 & cpuid_avx256_saved) == 0) {
    return host_isa;
  }

  eax = 0x7;
  ecx = 0x0;
  cpuid(&eax, &ebx, &ecx, &edx);
  if (ebx & cpuid_avx2_bit) {
    host_isa |= instruction_set::AVX2;
  }
  ...
  if (!((xcr0 & cpuid_avx512_saved) == cpuid_avx512_saved)) {
     return host_isa;
  }
  if (ebx & cpuid_avx512f_bit) host_isa |= instruction_set::AVX512F;
  ...
}
```

`cpuid()` 和 `xgetbv()` 都有 MSVC 分支：

```cpp
// simdjson/src/internal/isadetection.h:cpuid()
#if defined(_MSC_VER)
  int cpu_info[4];
  __cpuidex(cpu_info, *eax, *ecx);
  *eax = cpu_info[0]; *ebx = cpu_info[1];
  *ecx = cpu_info[2]; *edx = cpu_info[3];
#else
  asm volatile("cpuid\n\t" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
#endif

// simdjson/src/internal/isadetection.h:xgetbv()
#if defined(_MSC_VER)
  return _xgetbv(0);
#else
  asm volatile("xgetbv\n\t" : "=a" (xcr0_lo), "=d" (xcr0_hi) : "c" (0));
  return xcr0_lo | (uint64_t(xcr0_hi) << 32);
#endif
```

这说明：

- **OSXSAVE + XCR0 检查是必须的**。只看 CPUID 的 AVX2 位不够；Hyper-V/旧内核可能没有启用 YMM 状态保存，执行 AVX 指令会 `#UD`。
- simdjson 先检查 SSE4.2，再检查 PCLMUL、AVX2、AVX-512；haswell 的 `required_instruction_sets()` 是 `AVX2 | PCLMULQDQ | BMI1 | BMI2`（`include/simdjson/haswell/implementation.h:implementation()`），不是只有 AVX2。
- 源码中 **没有** `__builtin_cpu_supports`（`grep -R` 全仓为 0）。这一点必须纠正：把 simdjson 当成 `__builtin_cpu_supports` 的例子会误导 Windows 方案。
- ARM64 分支用 `getauxval(AT_HWCAP)` / `getauxval(AT_HWCAP2)` 检查 SVE/SVE2，Windows ARM64 用 `IsProcessorFeaturePresent(PF_ARM_SVE_INSTRUCTIONS_AVAILABLE)`；NEON 在 AArch64 上无条件置位（`isadetection.h:111-160`）。这为“ARM 基线是 NEON”提供了工业源码依据。

### 1.3 运行期 dispatch：优先级列表 + 虚接口 + 惰性探测

`implementation` 是抽象基类，声明了 `name()`、`required_instruction_sets()`、`create_dom_parser_implementation()`、`minify()`、`validate_utf8()` 等虚函数（`include/simdjson/implementation.h:implementation`）。每个 ISA 有单例：

```cpp
// simdjson/src/implementation.cpp:get_available_implementation_pointers()
static const std::initializer_list<const implementation *>&
get_available_implementation_pointers() {
  static const std::initializer_list<const implementation *> available_implementation_pointers {
#if SIMDJSON_IMPLEMENTATION_ICELAKE
    get_icelake_singleton(),
#endif
#if SIMDJSON_IMPLEMENTATION_HASWELL
    get_haswell_singleton(),
#endif
#if SIMDJSON_IMPLEMENTATION_WESTMERE
    get_westmere_singleton(),
#endif
...
#if SIMDJSON_IMPLEMENTATION_FALLBACK
    get_fallback_singleton(),
#endif
  };
  return available_implementation_pointers;
}
```

检测逻辑就是按列表顺序取第一个“全部 required 位都满足”的实现：

```cpp
// simdjson/src/implementation.cpp:286-294
const implementation *available_implementation_list::detect_best_supported() const noexcept {
  uint32_t supported_instruction_sets = internal::detect_supported_architectures();
  for (const implementation *impl : internal::get_available_implementation_pointers()) {
    uint32_t required_instruction_sets = impl->required_instruction_sets();
    if ((supported_instruction_sets & required_instruction_sets) == required_instruction_sets) {
      return impl;
    }
  }
  return get_unsupported_singleton();
}
```

“第一次使用时才探测”的技巧很值得注意：

```cpp
// simdjson/src/implementation.cpp:296-312（节选）
const implementation *detect_best_supported_implementation_on_first_use::set_best() const noexcept {
  char *force_implementation_name = getenv("SIMDJSON_FORCE_IMPLEMENTATION");
  if (force_implementation_name) {
    auto force_implementation = get_available_implementations()[force_implementation_name];
    if (force_implementation) {
      return get_active_implementation() = force_implementation;
    }
    return get_active_implementation() = get_unsupported_singleton();
  }
  return get_active_implementation() = get_available_implementations().detect_best_supported();
}
```

`get_active_implementation()` 的初始值是一个“探测器单例”，它的每个虚函数都转发到 `set_best()`：

```cpp
// simdjson/src/implementation.cpp:321-329（节选）
internal::atomic_ptr<const implementation>& get_active_implementation() {
#if SIMDJSON_SINGLE_IMPLEMENTATION
  static internal::atomic_ptr<const implementation> active_implementation{
      internal::get_single_implementation()};
  return active_implementation;
#else
  static const internal::detect_best_supported_implementation_on_first_use
      detect_best_supported_implementation_on_first_use_singleton;
  static internal::atomic_ptr<const implementation> active_implementation{
      &detect_best_supported_implementation_on_first_use_singleton};
  return active_implementation;
#endif
}
```

`atomic_ptr` 只是 `std::atomic<T*>` 的薄包装（`include/simdjson/internal/atomic_ptr.h`）。因此：

- 每个解析入口会做一次原子指针 load，然后虚调用；处理整个文档的工作量把这点开销摊薄了。
- 两个线程同时首次调用时，可能都执行一次 `set_best()`，但写入的是同一个指针；这是**良性竞争**，代价是重复 CPUID，不是正确性问题。
- `SIMDJSON_FORCE_IMPLEMENTATION` 是测试/排障用的强制降级入口；本项目也应该有同类环境变量（现有 `BENTO_CRYPTO_SIMD` 已经是这个模式）。

### 1.4 simdjson 的可照搬与不可照搬

**可照搬：**

- 用“能力位掩码 + 优先级数组”表达实现选择，`required ⊆ supported` 才命中；不要写成一长串 `if (avx512) ... else if (avx2) ...`，后者容易漏检依赖位（例如 AVX2 之外的 BMI/PCLMUL）。
- 强制实现覆盖（环境变量）用于测试回落路径。
- 没有实现可用时返回一个明确的 `unsupported` 实现，而不是空指针。
- 首次使用惰性初始化 + 原子发布，避免静态初始化顺序问题。

**不可照搬：**

- **单 TU target region 不适合作为 Windows 主方案**：MSVC 没有 target pragma 的函数级等价物（§4.4），target region 会退化为空宏；代码能靠 intrinsics 编译，但拿不到“这个函数按 AVX2 优化”的保证。
- **虚接口 + 每文档一次 dispatch 的开销模型不适用于逐整数/逐格式串调用**。ParseInt/Sprintf 是微秒甚至纳秒级操作，虚调用 + 原子 load 可能吃掉大部分收益。本项目应把 dispatch 提升到“每次调用”甚至“每次批处理”，而不是每个字符。
- **不能把“fallback 是标量”误解成“fallback 一定慢”**。simdjson 的 fallback 用 256 字节查表 + 逐字节扫描，针对解析结构做了专门优化；本项目的标量参考实现首先要正确，再谈性能。

---

## 2. Google Highway：`foreach_target` 与 `ScalableTag`

### 2.1 一次编写、多目标编译的机制

Highway 的入口是一个“自我包含”的源文件。以官方 `hwy/examples/skeleton.cc` 为例：

```cpp
// highway/hwy/examples/skeleton.cc:19-31
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "hwy/examples/skeleton.cc"
#include "hwy/foreach_target.h"

#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace skeleton {
namespace HWY_NAMESPACE {
...
}  // namespace HWY_NAMESPACE
}  // namespace skeleton
HWY_AFTER_NAMESPACE();
```

`foreach_target.h` 的做法是：对每个启用的目标，定义 `HWY_TARGET`，然后**再次 `#include HWY_TARGET_INCLUDE`**：

```cpp
// highway/hwy/foreach_target.h:18-23
// Re-includes the translation unit zero or more times to compile for any
// targets except HWY_STATIC_TARGET. Defines unique HWY_TARGET each time so that
// highway.h defines the corresponding macro/namespace.

#include "hwy/detect_targets.h"
```

以 AVX2 为例：

```cpp
// highway/hwy/foreach_target.h（AVX2 分支，节选）
#if (HWY_TARGETS & HWY_AVX2) && (HWY_STATIC_TARGET != HWY_AVX2)
#undef HWY_TARGET
#define HWY_TARGET HWY_AVX2
#include HWY_TARGET_INCLUDE
#ifdef HWY_TARGET_TOGGLE
#undef HWY_TARGET_TOGGLE
#else
#define HWY_TARGET_TOGGLE
#endif
#endif
```

这里的关键是 **include guard 翻转**：

- 第一次包含时，`HWY_TARGET_TOGGLE` 未定义；`*-inl.h` 的 guard 条件 `#if defined(GUARD) == defined(HWY_TARGET_TOGGLE)` 成立，内容被编译。
- 包含结束后翻转 `HWY_TARGET_TOGGLE`；下一次包含时 guard 条件变为“已定义 == 已定义”，再次成立，于是同一个头文件可以被重新编译。
- 这样每个 target 都能看到同一份模板/内联函数，但生成到不同的 `HWY_NAMESPACE`（`N_SSE2`、`N_AVX2`、`N_AVX3` 等）。

`HWY_ONCE` 控制“只编译一次”的部分：

```cpp
// highway/hwy/foreach_target.h:36-40
#undef HWY_ONCE
#define HWY_ONCE (0 || HWY_IDE)
```

在所有目标都重新包含完之后：

```cpp
// highway/hwy/foreach_target.h（末尾，节选）
#undef HWY_ONCE
#define HWY_ONCE 1

#undef HWY_TARGET
#define HWY_TARGET HWY_STATIC_TARGET

#ifdef HWY_ALREADY_INCLUDED
// Revert the previous toggle to prevent redefinitions for the static target.
...
#endif
```

也就是说：**非静态目标通过反复自我包含生成；静态目标在恢复 `HWY_TARGET` 后由最外层那次正常编译生成**。这避免了静态目标被生成两次。

每个 target 的 `HWY_NAMESPACE` 和编译选项由 `set_macros-inl.h` 定义：

```cpp
// highway/hwy/ops/set_macros-inl.h（AVX2 分支，节选）
#elif HWY_TARGET == HWY_AVX2
#define HWY_NAMESPACE N_AVX2
#define HWY_ALIGN alignas(32)
#define HWY_MAX_BYTES 32
#define HWY_MIN_BYTES 32
#define HWY_HAVE_SCALABLE 0
#define HWY_HAVE_INTEGER64 1
...
#define HWY_TARGET_STR HWY_TARGET_STR_AVX2
```

target 字符串再变成函数属性和 pragma：

```cpp
// highway/hwy/ops/set_macros-inl.h:994-1021（节选）
#if defined(HWY_TARGET_STR) && !defined(HWY_DISABLE_ATTR)
#define HWY_BEFORE_NAMESPACE()        \
    HWY_PUSH_ATTRIBUTES(HWY_TARGET_STR) \
    static_assert(true, "For requiring trailing semicolon")
#else
#define HWY_BEFORE_NAMESPACE() \
    static_assert(true, "For requiring trailing semicolon")
#endif

...

#if defined(HWY_TARGET_STR) && HWY_HAS_ATTRIBUTE(target) && \
      !defined(HWY_DISABLE_ATTR)
#define HWY_ATTR __attribute__((target(HWY_TARGET_STR)))
#else
#define HWY_ATTR
#endif
```

`HWY_PUSH_ATTRIBUTES` 的编译器分支：

```cpp
// highway/hwy/base_c.h:178-193
#if HWY_COMPILER_ICC
#define HWY_PUSH_ATTRIBUTES(targets_str)
#define HWY_POP_ATTRIBUTES
#elif HWY_COMPILER_CLANG
#define HWY_PUSH_ATTRIBUTES(targets_str) \
  HWY_PRAGMA(clang attribute push(__attribute__((target(targets_str))), \
                                  apply_to = function))
#define HWY_POP_ATTRIBUTES HWY_PRAGMA(clang attribute pop)
#elif HWY_COMPILER_GCC_ACTUAL
#define HWY_PUSH_ATTRIBUTES(targets_str) \
  HWY_PRAGMA(GCC push_options) HWY_PRAGMA(GCC target targets_str)
#define HWY_POP_ATTRIBUTES HWY_PRAGMA(GCC pop_options)
#else
#define HWY_PUSH_ATTRIBUTES(targets_str)
#define HWY_POP_ATTRIBUTES
#endif
```

**MSVC 落在最后的 `#else`**：push/pop 都是空操作。`HWY_ATTR` 依赖 `HWY_HAS_ATTRIBUTE(target)`，MSVC 的 `__has_attribute` 为 0（`detect_compiler_arch.h:170-172`），所以也是空。Highway 在 MSVC 上并非“给每个函数加了 target 属性”，而是“靠 intrinsics 能编译 + 运行期只调用已探测支持的代码”。

### 2.2 `ScalableTag`：宽度无关的 lane 计数

Highway 用零大小 tag 选择重载：

```cpp
// highway/hwy/ops/shared-inl.h:219-232（节选）
template <typename Lane, size_t N, int kPow2>
struct Simd {
  constexpr Simd() = default;
  using T = Lane;
  ...
  static constexpr size_t kPrivateLanes =
      HWY_MAX(size_t{1}, detail::ScaleByPower(kWhole, kPow2 - kFrac));
  ...
  constexpr size_t MaxLanes() const { return kPrivateLanes; }
  constexpr size_t MaxBytes() const { return kPrivateLanes * sizeof(Lane); }
```

`ScalableTag<T>` 就是 `N = HWY_LANES(T)`、`kPow2 = 0` 的 `Simd`：

```cpp
// highway/hwy/ops/shared-inl.h:382-388
template <typename T, int kPow2 = 0>
using ScalableTag = typename detail::ScalableTagChecker<T, kPow2>::type;
```

`HWY_LANES(T)` 是该目标“一个完整向量”的 lane 数：SSE2 是 16 字节、AVX2 是 32 字节、AVX-512 是 64 字节；SVE/RVV 是运行期可变，`HWY_HAVE_SCALABLE=1`。`Lanes(d)` 返回实际 lane 数：

```cpp
// highway/hwy/ops/shared-inl.h:490-493
template <class D>
HWY_INLINE HWY_MAYBE_UNUSED HWY_LANES_CONSTEXPR size_t Lanes(D d) {
  return HWY_MAX_LANES_D(d);
}
```

对固定宽度目标，`Lanes()` 是 `constexpr`；对 SVE/RVV，它不是常量，必须运行期取。Highway 的惯用循环是：

```cpp
// highway/hwy/examples/skeleton.cc:FloorLog2（节选）
const hn::ScalableTag<float> df;
const size_t N = hn::Lanes(df);
size_t i = 0;
for (; i + N <= count; i += N) {
  OneFloorLog2(df, values + i, log2 + i);
}
for (; i < count; ++i) {
  hn::CappedTag<float, 1> d1;
  OneFloorLog2(d1, values + i, log2 + i);
}
```

要点：

- 循环步长用 `Lanes(d)`，不是 `HWY_LANES(T)`；否则在 SVE 上会错。
- 尾部用 `CappedTag<T, 1>` 逐元素处理；`CappedTag` 在标量目标上 lane 数可以是 1。
- `Rebind<T>` 保持 lane 数改类型；`Repartition<T>` 保持总字节数改类型。做整数/浮点转换时不要手写 lane 数。

### 2.3 `HWY_EXPORT` / `HWY_DYNAMIC_DISPATCH`：函数指针表 + 首调用初始化

`HWY_EXPORT(FUNC_NAME)` 为每个导出函数生成一张函数指针表，表的第一项是“初始化并转发”的 `ChooseAndCall`：

```cpp
// highway/hwy/highway.h:629-643（节选）
#define HWY_EXPORT(FUNC_NAME)                                                \
  static decltype(&HWY_STATIC_DISPATCH(FUNC_NAME)) const HWY_DISPATCH_TABLE( \
      FUNC_NAME)[static_cast<size_t>(HWY_MAX_DYNAMIC_TARGETS + 2)] = {       \
      &decltype(hwy::DeduceFunctionCache(&HWY_STATIC_DISPATCH(FUNC_NAME))):: \
          template TableChooseAndCall<HWY_DISPATCH_TABLE(FUNC_NAME),         \
                                      HWY_CHOSEN_TARGET_MASK_TARGETS>,        \
      HWY_CHOOSE_TARGET_LIST(FUNC_NAME),                                     \
      HWY_CHOOSE_FALLBACK(FUNC_NAME),                                        \
  }
```

`HWY_DYNAMIC_DISPATCH(F)` 返回一个轻量 `Caller` 对象，调用时按 `ChosenTarget` 索引取表项：

```cpp
// highway/hwy/highway.h:394-426（节选）
template <typename RetType, typename... Args>
struct FunctionCache {
  typedef RetType(FuncType)(Args...);
  using FuncPtr = FuncType*;

  template <int64_t kMask>
  struct Caller {
    const FuncPtr* table;
    HWY_INLINE operator FuncPtr() const {
      return table[ChosenTargetRef().GetIndex(kMask)];
    }
    HWY_INLINE RetType operator()(Args... args) const {
      FuncPtr fn = *this;
      ...
      return fn(static_cast<Args&&>(args)...);
    }
  };
```

`ChosenTarget` 把目标位图映射成表索引：

```cpp
// highway/hwy/targets.h:346-381（节选）
struct ChosenTarget {
  void Update(int64_t targets) {
    StoreMask(HWY_CHOSEN_TARGET_SHIFT(targets) | HWY_CHOSEN_TARGET_MASK_SCALAR);
  }
  size_t HWY_INLINE GetIndex(int64_t mask) const {
    return hwy::Num0BitsBelowLS1Bit_Nonzero64(
        static_cast<uint64_t>(LoadMask() & mask));
  }
 private:
  std::atomic<int64_t> mask_{1};  // Initialized to 1 so GetIndex() returns 0.
};
```

`mask_` 初值是 1，`GetIndex` 返回 0，于是第一次调用落到表的第 0 项 `ChooseAndCall`；`ChooseAndCall` 调用 `SupportedTargets()` 并 `Update()`，再转发到真正的目标函数。后续调用直接命中表项，不再探测。

`SupportedTargets()` 在每次调用时重新 `DetectTargets()`（注释明确说是为了异构 ISA）：

```cpp
// highway/hwy/targets.cc:184-201（节选）
int64_t SupportedTargets() {
  int64_t targets = supported_targets_for_test_;
  if (HWY_LIKELY(targets == 0)) {
    targets = DetectTargets();
    ChosenTargetRef().Update(targets);
  }
  targets &= supported_mask_;
  return targets == 0 ? HWY_STATIC_TARGET : targets;
}
```

但这段只在“首次 dispatch / DisableTargets / SetSupportedTargetsForTest”后执行；正常热路径只有 `ChosenTarget` 的 relaxed atomic load + `ctz`。`mask_` 用 relaxed 是安全的，因为表本身是常量初始化的，不发布其他内存。

`Caller::operator()` 里还有一段针对 LLVM 的防御：Clang 15+ 加 `[[clang::noinline]]`，老 GCC/Clang 用 `PreventElision(fn)`，防止 FDO 间接调用提升把目标函数内联进 baseline caller，导致 intrinsics 不兼容。这一点对“多版本 + LTO”的项目非常关键（§4.5 会展开）。

### 2.4 Highway 在 MSVC 上的真实边界

- `HWY_BROKEN_MSVC` 把 AVX3 及其相邻的一个 target 位标记为 broken（`hwy/detect_targets.h:189-196`，掩码是 `HWY_AVX3 | (HWY_AVX3 - 1)`），注释给出 Flops 的 bug 链接。MSVC 上 Highway 不生成 AVX-512 目标。
- `HWY_PUSH_ATTRIBUTES` / `HWY_ATTR` 在 MSVC 为空（§2.1）。
- Highway README 明确说：MSVC 上如果要 AVX2 目标配合半宽向量，必须 `/arch:AVX2`；但“with `/arch:AVX2` option, the resulting binary will then require AVX2”（`highway/README.md:474-485`）。这与“一个二进制兼容老 CPU”的目标直接冲突。
- 因此 Highway 的“同一份源码生成全部目标”在 MSVC 上只是**语法上**成立；真正的 ISA 代码生成隔离仍然要靠“多个 TU 各自 `/arch`”，而 Highway 的构建模型默认不是这么做的。

### 2.5 Highway 的可照搬与不可照搬

**可照搬：**

- “tag 决定 lane 数、循环用 `Lanes(d)`、尾部用 `CappedTag`”的宽度无关写法。
- `HWY_EXPORT` 的“表第 0 项负责初始化，后续直接命中”的惰性 dispatch 结构。
- `ChosenTarget` 用位图 + `ctz` 得到小索引，避免每个目标一个分支。
- 用 `noinline` 阻止目标函数被内联进 baseline caller（尤其 LTO/FDO 场景）。

**不可照搬：**

- **不要让 `foreach_target` 成为本项目的主要构建方式**。它会把整个 TU 重编译 N 次；本项目如果每个内核一个文件、还要给每个文件配不同 `/arch`，两者模型会打架。
- **不要假设 MSVC 也有 target 属性**。Highway 在 MSVC 上是“空属性 + intrinsics”，不是“函数级 target”。
- **不要为了 3 个小内核引入整套 `ScalableTag` 类型系统**。Highway 的价值在“很多内核、需要 SVE/RVV、需要宽度无关”；本项目的 ParseInt/Sprintf 是定长短输入，宽度无关反而增加尾部/掩码复杂度。
- **不要照搬 `Caller` 的复杂模板**。如果没有 FDO/LTO 的间接调用提升问题，一个普通 `const Fn*` 表就够；把 `Caller` 的防御留到真正启用 LTO 时再加。

---

## 3. xxHash / Blosc2：小内核的 SIMD 组织与 bench

### 3.1 xxHash：编译期选一个向量宽度 + 可选的运行期表

xxHash 的 `XXH3` 长输入路径把核心归约抽象成两个函数：`XXH3_accumulate_512_*` 和 `XXH3_scrambleAcc_*`。选择发生在编译期：

```c
// xxHash/xxhash.h:2684-2714（节选）
#ifndef XXH_VECTOR
#  if (defined(__ARM_NEON__) || defined(__ARM_NEON) ...)
#    define XXH_VECTOR XXH_NEON
#  elif defined(__ARM_FEATURE_SVE)
#    define XXH_VECTOR XXH_SVE
#  elif defined(__AVX512F__)
#    define XXH_VECTOR XXH_AVX512
#  elif defined(__AVX2__)
#    define XXH_VECTOR XXH_AVX2
#  elif defined(__SSE2__) || defined(_M_X64) || ...
#    define XXH_VECTOR XXH_SSE2
...
#  else
#    define XXH_VECTOR XXH_SCALAR
#  endif
#endif
```

AVX2 内核是一个 512 位 stripe（`XXH_STRIPE_LEN`）上的 4 次 256 位迭代：

```c
// xxHash/xxhash.h:3067-3087（节选）
XXH_FORCE_INLINE XXH_TARGET_AVX2 void
XXH3_accumulate_512_avx2(void* XXH_RESTRICT acc,
                         const void* XXH_RESTRICT input,
                         const void* XXH_RESTRICT secret)
{
    __m256i* const xacc = (__m256i*) acc;
    const __m256i* const xinput = (const __m256i*) input;
    const __m256i* const xsecret = (const __m256i*) secret;
    for (size_t i = 0; i < XXH_STRIPE_LEN / sizeof(__m256i); i++) {
        __m256i const data_vec = _mm256_loadu_si256(xinput + i);
        __m256i const key_vec  = _mm256_loadu_si256(xsecret + i);
        __m256i const data_key = _mm256_xor_si256(data_vec, key_vec);
        __m256i const data_key_lo = _mm256_srli_epi64(data_key, 32);
        __m256i const product = _mm256_mul_epu32(data_key, data_key_lo);
        __m256i const data_swap = _mm256_shuffle_epi32(data_vec, _MM_SHUFFLE(1,0,3,2));
        __m256i const sum = _mm256_add_epi64(xacc[i], data_swap);
        xacc[i] = _mm256_add_epi64(product, sum);
    }
}
```

MSVC 的 target 宏是空的：

```c
// xxHash/xxh_x86dispatch.c:166-183（节选）
#if defined(__GNUC__)
#  define XXH_TARGET_SSE2 __attribute__((__target__("sse2")))
#  define XXH_TARGET_AVX2 __attribute__((__target__("avx2")))
#  define XXH_TARGET_AVX512 __attribute__((__target__("avx512f")))
#elif defined(__clang__) && defined(_MSC_VER) /* clang-cl.exe */
#  define XXH_TARGET_SSE2 __attribute__((__target__("sse2")))
...
#elif defined(_MSC_VER)
#  include <intrin.h>
#  define XXH_TARGET_SSE2
#  define XXH_TARGET_AVX2
#  define XXH_TARGET_AVX512
#endif
```

也就是说，MSVC 下 `XXH3_accumulate_512_avx2` 仍然会生成 AVX2 intrinsics，但函数没有 target 注记；它的安全性完全依赖调用前的 `XXH_featureTest()`。这和本项目 `src/bento/net/crypto.cpp` 的 MSVC 处理是同一思路。

可选的 x86 运行期分发在 `xxh_x86dispatch.c`：

```c
// xxHash/xxh_x86dispatch.c:605-625（节选）
static const XXH_dispatchFunctions_s XXH_kDispatch[XXH_NB_DISPATCHES] = {
#if XXH_DISPATCH_SCALAR
    /* Scalar */ { XXHL64_default_scalar, ... },
#else
    /* Scalar */ { NULL, NULL, NULL, NULL },
#endif
    /* SSE2   */ { XXHL64_default_sse2, ... },
#if XXH_DISPATCH_AVX2
    /* AVX2   */ { XXHL64_default_avx2, ... },
#else
    /* AVX2   */ { NULL, NULL, NULL, NULL },
#endif
#if XXH_DISPATCH_AVX512
    /* AVX512 */ { XXHL64_default_avx512, ... }
#else
    /* AVX512 */ { NULL, NULL, NULL, NULL }
#endif
};
static XXH_dispatchFunctions_s XXH_g_dispatch = { NULL, NULL, NULL, NULL };
```

初始化有两种：

```c
// xxHash/xxh_x86dispatch.c:681-697（节选）
static XXH_CONSTRUCTOR void XXH_setDispatch(void)
{
    int vecID = XXH_featureTest();
    XXH_STATIC_ASSERT(XXH_AVX512 == XXH_NB_DISPATCHES-1);
    ...
    XXH_g_dispatch = XXH_kDispatch[vecID];
    XXH_g_dispatch128 = XXH_kDispatch128[vecID];
}
```

- GCC/Clang 有 `__attribute__((constructor))`，进程加载时跑 `XXH_setDispatch`。
- MSVC 没有 constructor 属性，`XXH_CONSTRUCTOR` 为空，`XXH_DISPATCH_MAYBE_NULL` 为 1，于是每个 dispatch 入口在第一次调用时检查 `XXH_g_dispatch.hashLong64_default == NULL`，再调用 `XXH_setDispatch()`（`xxh_x86dispatch.c:708-710`）。

`XXH_featureTest()` 用 CPUID + XGETBV：

```c
// xxHash/xxh_x86dispatch.c:343-457（节选）
int XXH_featureTest(void) {
    ...
    XXH_cpuid(1, 0, abcd);
    if ((abcd[3] & XXH_SSE2_CPUID_MASK) != XXH_SSE2_CPUID_MASK) return best;
    best = XXH_SSE2;
    ...
    XXH_cpuid(7, 0, abcd);
    xgetbv_val = XXH_xgetbv();
    if ((abcd[1] & XXH_AVX2_CPUID_MASK) != XXH_AVX2_CPUID_MASK) return best;
    if ((xgetbv_val & XXH_AVX2_XGETBV_MASK) != XXH_AVX2_XGETBV_MASK) return best;
    best = XXH_AVX2;
    ...
    best = XXH_AVX512;
    return best;
}
```

**xxHash 的 dispatch 粒度是“每次 hash 调用”**：`XXH3_64bits_dispatch` 先走 `XXH3_64bits_internal`，短输入直接标量，长输入才进入 `XXH3_hashLong_64b_defaultSecret_selection`，那里再查表/间接调用。对本项目的短 key（8~32B），这个间接调用可能比 hash 本身还贵；不能照搬“每次 API 调用都 dispatch”的粒度。

### 3.2 xxHash 的 bench 方法

`cli/xsum_bench.c` 的方法非常“老派”：

```c
// xxHash/cli/xsum_bench.c:44-50
#define TIMELOOP_S 1
#define TIMELOOP  (TIMELOOP_S * CLOCKS_PER_SEC)
#define TIMELOOP_MIN (TIMELOOP / 2)
/* Each benchmark iteration attempts to match TIMELOOP (1 second).
 * The nb of loops is adjusted at each iteration to reach that target. */
```

`XSUM_benchHash` 的循环：

```c
// xxHash/cli/xsum_bench.c:228-288（节选）
static void XSUM_benchHash(hashFunction h, const char* hName, int testID,
                           const void* buffer, size_t bufferSize)
{
    XSUM_U32 nbh_perIteration = (XSUM_U32)((XXH_1ST_SPEED_TARGET MB) / (bufferSize+1)) + 1;
    ...
    for (iterationNb = 1; iterationNb <= nbIterations; iterationNb++) {
        cStart = clock();
        while (clock() == cStart);   /* starts clock() at its exact beginning */
        cStart = clock();
        for (u = 0; u < nbh_perIteration; u++)
            r += h(buffer, bufferSize, u);
        if (r == 0) XSUM_logVerbose(3, ".\r");
        {
            clock_t const nbTicks = XSUM_clockSpan(cStart);
            double const ticksPerHash = ((double)nbTicks / TIMELOOP) / nbh_perIteration;
            if (nbTicks < TIMELOOP_MIN) {
                if (nbTicks == 0) nbh_perIteration *= 100;
                else {
                    double nbh_perSecond = (1 / ticksPerHash) + 1;
                    if (nbh_perSecond > (double)(4000U<<20)) nbh_perSecond = (double)(4000U<<20);
                    nbh_perIteration = (XSUM_U32)nbh_perSecond;
                }
                if (g_nbIterations>0) { iterationNb--; continue; }
            }
            if (ticksPerHash < fastestH) fastestH = ticksPerHash;
        }
    }
}
```

特征：

- 每个样本目标 1 秒，自动调整迭代次数，避免计时分辨率不足。
- 只保留 **fastest**（`fastestH`），不是中位数；这对“证明优化有效”不够，容易把噪声当成最好成绩。
- `XSUM_benchMem` 同时测 aligned 和 `buffer+3` unaligned（`xsum_bench.c:351-370`），覆盖了非对齐输入。
- `XSUM_benchInternal` 明确用非零填充避免 Linux 零页导致“只测 cache”的假象（`xsum_bench.c:436-470`）。

`tests/bench/benchHash.c` 则是更细的框架：

```c
// xxHash/tests/bench/benchHash.c:55-115（节选）
static double
bench_hash_internal(BMK_benchFn_t hashfn, void* payload,
                    size_t nbBlocks, sizeFunction_f selectSize, size_t size,
                    unsigned total_time_ms, unsigned iter_time_ms)
{
    ...
    BMK_benchParams_t params = {
        .benchFn = hashfn,
        .blockCount = nbBlocks,
        .srcBuffers = srcBuffers,
        .srcSizes = srcSizes,
        ...
    };
    while (!BMK_isCompleted_TimedFn(txf)) {
        result = BMK_benchTimedFn(txf, params);
    }
    BMK_runTime_t const runTime = BMK_extract_runTime(result);
    return (1000000000U / runTime.nanoSecPerRun) * (double)nbBlocks;
}
```

`bench_hash()` 支持 fixed/random size、throughput/latency 四种组合（`benchHash.c:151-164`），计时器在 Windows 上用 `QueryPerformanceCounter`（`tests/bench/timefn.c:26-30`）。这比 `clock()` 更靠谱。

**对本项目的启示：**

- 应该学习它的 **多尺寸（小 key/大 key）、对齐/非对齐、throughput/latency 分开测**；
- 但 **不要学习“best-of”作为唯一统计量**。本项目标准是“同窗口 A/B、5 轮中位、CV<5%”，必须记录每轮原始值、中位数、CV，而不是只报最快一次。
- xxHash 的 `clock()` 是 CPU 时间；在多线程/降频环境下会偏乐观。项目应使用 `steady_clock`/QPC + 固定 CPU 亲和性。

### 3.3 Blosc2：每文件 `/arch` + 运行期结构体表 + 一次性初始化

Blosc2 的 CMake 直接给每个 ISA 源文件设置编译选项，这是最接近本项目 Windows 方案的工业实现：

```cmake
# c-blosc2/blosc/CMakeLists.txt:261-280（节选）
if(COMPILER_SUPPORT_AVX2)
    if(MSVC)
        set_source_files_properties(
                shuffle-avx2.c bitshuffle-avx2.c
                PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    else()
        set_source_files_properties(
                shuffle-avx2.c bitshuffle-avx2.c
                PROPERTIES COMPILE_OPTIONS -mavx2)
    endif()

    # Define a symbol for the shuffle-dispatch implementation
    # so it knows AVX2 is supported even though that file is
    # compiled without AVX2 support (for portability).
    set_property(
            SOURCE shuffle.c
            APPEND PROPERTY COMPILE_DEFINITIONS SHUFFLE_AVX2_ENABLED)
endif()
```

注意注释：`shuffle.c` **不带** `/arch:AVX2` 编译，只通过 `SHUFFLE_AVX2_ENABLED` 知道“有 AVX2 实现可用”；这正是“基线 dispatcher + 多版本内核 TU”的隔离方式。

运行期选择返回一个函数指针结构体：

```c
// c-blosc2/blosc/shuffle.c:294-360（节选）
static shuffle_implementation_t get_shuffle_implementation(void) {
  blosc_cpu_features cpu_features = blosc_get_cpu_features();
#if defined(SHUFFLE_AVX2_ENABLED)
  if (cpu_features & BLOSC_HAVE_AVX2 && is_shuffle_avx2 && is_bshuf_AVX) {
    shuffle_implementation_t impl_avx2;
    impl_avx2.name = "avx2";
    impl_avx2.shuffle = (shuffle_func)shuffle_avx2;
    impl_avx2.unshuffle = (unshuffle_func)unshuffle_avx2;
    impl_avx2.bitshuffle = (bitshuffle_func) bshuf_trans_bit_elem_AVX;
    impl_avx2.bitunshuffle = (bitunshuffle_func)bshuf_untrans_bit_elem_AVX;
    return impl_avx2;
  }
#endif
...
  shuffle_implementation_t impl_generic;
  impl_generic.name = "generic";
  impl_generic.shuffle = (shuffle_func)shuffle_generic;
  ...
  return impl_generic;
}
```

一次性初始化在 Windows 上用 `InitOnceExecuteOnce`：

```c
// c-blosc2/blosc/shuffle.c:386-407（节选）
#if defined(_WIN32)
static INIT_ONCE implementation_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK set_host_implementation_once(PINIT_ONCE once, PVOID param, PVOID* context) {
  (void)once; (void)param; (void)context;
  set_host_implementation();
  return TRUE;
}

static void init_shuffle_implementation(void) {
  InitOnceExecuteOnce(&implementation_once, set_host_implementation_once, NULL, NULL);
}
#else
static pthread_once_t implementation_once = PTHREAD_ONCE_INIT;
static void init_shuffle_implementation(void) {
  pthread_once(&implementation_once, set_host_implementation);
}
#endif
```

分发调用：

```c
// c-blosc2/blosc/shuffle.c:413-433（节选）
int32_t blosc2_shuffle(const int32_t typesize, const int32_t blocksize,
                       const void* src, void* dest) {
  init_shuffle_implementation();
  if (typesize < 1 || typesize > 256 || blocksize < 0) return BLOSC2_ERROR_INVALID_PARAM;
  if (typesize == 1) { if (dest != src) memcpy(dest, src, (size_t)blocksize); return blocksize; }
  (host_implementation.shuffle)(typesize, blocksize, src, dest);
  return blocksize;
}
```

`shuffle_avx2` 的内核组织：

```c
// c-blosc2/blosc/shuffle-avx2.c:724-775（节选）
void shuffle_avx2(const int32_t bytesoftype, const int32_t blocksize,
                  const uint8_t *_src, uint8_t *_dest) {
  const int32_t vectorized_chunk_size = bytesoftype * (int32_t)sizeof(__m256i);
  if (blocksize < vectorized_chunk_size) {
    shuffle_generic(bytesoftype, blocksize, _src, _dest);
    return;
  }
  const int32_t vectorizable_bytes = blocksize - (blocksize % vectorized_chunk_size);
  ...
  switch (bytesoftype) {
    case 2: shuffle2_avx2(...); break;
    case 4: shuffle4_avx2(...); break;
    case 8: shuffle8_avx2(...); break;
    case 16: shuffle16_avx2(...); break;
    default: ...
  }
  if (vectorizable_bytes < blocksize) {
    shuffle_generic_inline(bytesoftype, vectorizable_bytes, blocksize, _src, _dest);
  }
}
```

几个关键工程细节：

- **小输入直接走 generic**，不做“为了 SIMD 而 SIMD”。
- 主循环只处理 `blocksize` 向下取整到向量块的部分，**尾部交给标量**，避免越界读。
- `typesize` 分支（2/4/8/16）而不是一个泛型循环，让编译器能把 shuffle 模式常量折叠。
- 运行期表是**进程级单例**，用 `InitOnceExecuteOnce` 解决多线程首次调用竞争；注释明确说“plain flag 可能先于结构体填充被看到”。
- 有一个“标签不等于实现”的坑：`SHUFFLE_AVX512_ENABLED` 分支的 `shuffle` 仍然赋给 `shuffle_avx2`（`shuffle.c:299-303`），并不是真正的 AVX-512 shuffle；只有 bitshuffle 用了 AVX512。**不要看到 `name="avx512"` 就以为所有内核都是 AVX-512。**
- NEON 分支注释说当前 NEON bitshuffle 不如标量，所以仍然用 `bshuf_trans_bit_elem_scal`（`shuffle.c:335-347`）。这是“按实测选实现，不按 ISA 名称选”的好例子。

### 3.4 Blosc2 的 bench 方法

`bench/b2bench.c:do_bench` 的框架：

```c
// c-blosc2/bench/b2bench.c:105-135（节选）
void do_bench(char* compressor, char* shuffle, int nthreads, int size_, int elsize,
              int rshift, FILE* ofile) {
  ...
  blosc2_set_nthreads((int16_t) nthreads);
  ...
  retcode = posix_memalign(&src, 32, size);
  ...
  fprintf(ofile, "Dataset size: %d bytes\tType size: %d bytes\n", (int)size, elsize);
  fprintf(ofile, "Working set: %.1f MB\t\t", (float)(size * nchunks) / (float)MB);
  ...
}
```

它先测 `memcpy` 写/读作为基线，再测压缩/解压：

```c
// c-blosc2/bench/b2bench.c:171-233（节选）
blosc_set_timestamp(&last);
for (i = 0; i < niter; i++) {
  for (j = 0; j < nchunks; j++) memcpy(dest[j], src, size);
}
blosc_set_timestamp(&current);
tmemcpy = get_usec_chunk(last, current, niter, nchunks);
fprintf(ofile, "memcpy(write):\t\t %6.1f us, %.1f MB/s\n", ...);

...
blosc_set_timestamp(&last);
for (i = 0; i < niter_c; i++) {
  for (j = 0; j < nchunks; j++) blosc2_compress_ctx(...);
}
blosc_set_timestamp(&current);
tshuf = get_usec_chunk(last, current, niter_c, nchunks);
fprintf(ofile, "comp(write):\t %6.1f us, %.1f MB/s\t  ", ...);
```

特征：

- 有 **memcpy 基线**，能判断“压缩/解压是否真的比内存拷贝慢/快”。
- 用 working set（`size * nchunks`）而不是单块，覆盖 cache/内存带宽两种情形。
- 支持多线程、多种 size、多种 typesize、不同 randomness（`rshift`）；结果以 us/chunk 和 MB/s 给出。
- 计时是 wall-clock timestamp，不是 CPU `clock()`；适合吞吐测试。
- 但它没有 CV/中位数/绑核，更多是“快速扫参数”的工具，不是严格 A/B 框架。

**对本项目的启示：**

- 先测 **memcpy/标量基线**，再谈 SIMD 加速；否则无法判断瓶颈是不是内存带宽。
- 用 working set 覆盖 L1/L2/内存三种规模，不要只测一个 16B key。
- 小内核必须测“函数调用开销占比”：空内核 dispatch 的 ns 数，和实际内核 ns 数对比。

---

## 4. 编译器特性对照与可落地的 Windows 方案

### 4.1 对照表

| 能力 | GCC | Clang | MSVC `cl.exe` |
|---|---|---|---|
| 函数级 ISA 属性 | `__attribute__((target("avx2")))` | 支持 GNU 风格 `target` | **无公开等价物** |
| 一次生成多版本 | `target_clones("avx2","default")` | `target_clones`（ELF 可用；COFF 有运行时依赖，见 §4.3） | 无；需手写多 TU |
| 多版本 resolver | ELF IFUNC，动态链接器选择 | ELF IFUNC / `__cpu_model` | 无；手写函数指针表 |
| TU 级 ISA | `-mavx2` / `-march=haswell` | 同 GCC | `/arch:AVX2` |
| CPU 探测 | `__builtin_cpu_supports` | 同 GCC | `__cpuid`/`__cpuidex` + `_xgetbv` |
| Windows PE/COFF | MinGW 的 `target` 可用；`target_clones` 受 IFUNC 限制 | clang-cl 支持 `target` 属性；`cl.exe` 不支持 | 只能 per-TU + 表 |
| 适合本项目的机制 | 可以 per-TU，也可以 target attr | 可以 per-TU，也可以 target attr | **必须 per-TU + 函数指针** |

### 4.2 GCC：`target` 与 `target_clones`

GCC 文档明确：

- `target(options)` 是**函数属性**，允许为单个函数指定目标编译选项；x86 后端支持 `avx2`、`avx512f` 等（[GCC x86 Attributes](https://gcc.gnu.org/onlinedocs/gcc/x86-Attributes.html)）。
- 不同 target 选项的函数，内联规则不同：x86 上 inliner 不会把 target 选项不同的函数内联进 caller，除非 callee 的选项是 caller 的子集（同上，“Inlining rules”）。这意味着 target 函数天然形成一道“优化边界”，对隔离是好事，但也意味着小函数会有调用开销。
- `target_clones` 生成多个 clone 和一个 resolver；GCC 文档明确说它 **依赖 ELF 的 indirect function 扩展**，需要 Binutils ≥2.20.1、glibc ≥2.11.1（[GCC Function Multiversioning](https://gcc.gnu.org/onlinedocs/gcc/Function-Multiversioning.html)）。这不是 Windows PE/COFF 的机制。
- `target_clones` 的 resolver 在**加载时**由动态链接器调用；它不适合“运行时按环境变量强制某个版本”的测试需求，也没有 `SIMDJSON_FORCE_IMPLEMENTATION` 那种入口。

本地 GCC 13.3 探针（`g++ -O2 -std=c++17 -c`）确认：

```text
$ nm -C probe-gcc.o | grep clone
0000000000000000 i clone_sum(unsigned int const*, unsigned long)
0000000000000030 t clone_sum(...) [clone .avx2]
0000000000000000 t clone_sum(...) [clone .default]
0000000000000000 W clone_sum(...) [clone .resolver]
```

`i` 是 GNU IFUNC 符号；这验证了“ELF resolver”而不是“普通函数指针表”。

### 4.3 Clang：target 属性可用，但 `target_clones` 在 COFF 上不能直接给 cl.exe 用

Clang 支持 GNU 风格的 `__attribute__((target("avx2")))`（[Clang AttributeReference](https://clang.llvm.org/docs/AttributeReference.html)），也支持 `target_clones`。本地 Clang 18.1.3 在 Linux ELF 上生成：

```text
$ clang++ -O2 -std=c++17 -c probe.cpp
$ nm -C probe-clang.o | grep clone
0000000000000000 i clone_sum(...) [clone .ifunc]
00000000000000b0 T clone_sum(...) [clone .avx2.0]
0000000000000160 T clone_sum(...) [clone .default.1]
0000000000000000 W clone_sum(...) [clone .resolver]
```

`i` 是 IFUNC；`objdump` 能看到 `vpmovzxdq`/`vpaddq`（AVX2 指令）只出现在 `.avx2.0` clone 中。

但对 Windows COFF 目标：

```text
$ clang --target=x86_64-pc-windows-msvc -O2 -c probe_win.c -o probe-win.obj
$ llvm-nm -C probe-win.obj
00000000 T clone_add.avx2.0
00000010 T clone_add.default.1
         U __cpu_indicator_init
         U __cpu_model
```

Clang 生成了 clone 和一个普通 dispatcher（不是 IFUNC），但 dispatcher 依赖 `__cpu_model` / `__cpu_indicator_init`。这两个符号来自 GCC 的 CPU 检测运行时；在纯 MSVC 工具链/链接环境下没有保证。**结论：不能把 `target_clones` 当作 cl.exe 的 Windows 方案；即便 clang-cl 能编译，也要先验证链接期运行时由谁提供。**（本机没有 MSVC 链接器，链接失败未实测，标 **待核实**。）

### 4.4 MSVC：`/arch` 是 TU 级，不是函数级

Microsoft 文档说得很清楚：`/arch` 指定 **x64 代码生成架构**，可选 `SSE2|SSE4.2|AVX|AVX2|AVX512|AVX10.1|AVX10.2`；默认是 SSE2；它影响“native functions”的代码生成（[MSVC /arch (x64)](https://learn.microsoft.com/en-us/cpp/build/reference/arch-x64?view=msvc-170)）。文档没有提供“给单个函数加 target”的语法。

MSVC 的替代检测是 `__cpuid`/`__cpuidex`（[MSVC __cpuid, __cpuidex](https://learn.microsoft.com/en-us/cpp/intrinsics/cpuid-cpuidex?view=msvc-170)）和 `_xgetbv`；`/arch` 文档还提到可以用 `__check_isa_support` 检查特性，但那是**检查**，不是给函数切换代码生成。

源码层面的证据更直接：

- Highway 的 `HWY_PUSH_ATTRIBUTES` 在 MSVC 落到 `#else` 空实现（`highway/hwy/base_c.h:191-193`），`HWY_ATTR` 为空（`set_macros-inl.h:1017-1021`）。
- xxHash 的 `XXH_TARGET_SSE2/AVX2/AVX512` 在 `_MSC_VER` 下定义为空（`xxHash/xxh_x86dispatch.c:180-182`）。
- 本项目 `src/bento/net/crypto.cpp:623-628` 的注释已经写明：“MSVC 不支持 `__attribute__((target))`：intrinsics 直接生成对应指令，函数级指令集由编译器按 `/arch` 决定”；于是把 `BENTO_CRYPTO_TARGET_AVX2/AVX512/AVX512IFMA` 定义为空。
- 本项目 `src/hash/sha256.cpp:20-27` 把 SHA-NI 限制在 GCC/Clang x86，MSVC 走标量；`src/storage/format.hpp:340-343` 的 `CpuHasAvx2()` 也只在 GCC/Clang x86-64 下存在。

**重要细微差别：** MSVC 下“target 属性为空”不等于“不能编译 AVX2 intrinsics”。MSVC 允许在 baseline TU 里直接写 `_mm256_*`，并生成 AVX2 指令；只要运行期不调用，程序不会执行非法指令。但这有两个代价：

1. 编译器不会因为“这个函数是 AVX2”而做 AVX2 级别的自动向量化/调度；它只保证 intrinsics 本身对应指令。
2. VEX/SSE 混合可能产生 transition penalty；Highway README 明确建议 MSVC 用 `/arch:AVX2` 来可靠生成 VEX 编码的 SSE，但这会让整个二进制要求 AVX2（`highway/README.md:474-485`）。

因此，**正确做法不是继续扩大“空 target 宏 + intrinsics”模式，而是把每个 ISA 内核放进独立 TU，用 `/arch` 编译，baseline dispatcher 单独 TU 编译。**

### 4.5 可落地的 Windows 方案（建议，不是已实现）

> 说明：当前真树里 **没有** `include/go2cpp/simd/` 目录（`find` 只找到 `docs/longrun/70-simd-topic.md` 和空的 `important_docs/simd/`）。以下是设计建议，不是声称已有文件。

#### 4.5.1 分层

```text
include/go2cpp/platform/cpu_features.hpp     // 已有：CPU 能力查询（复用，扩展）
include/go2cpp/simd/kernel.hpp               // 建议：纯 C 风格函数指针表 + 公开内核签名
src/simd/dispatch.cpp                        // 建议：baseline TU，选择表、缓存、环境变量覆盖
src/simd/kernel_scalar.cpp                   // 建议：标量参考实现（baseline 编译）
src/simd/kernel_sse2.cpp                     // 建议：x86-64 基线，/arch:SSE2
src/simd/kernel_avx2.cpp                     // 建议：/arch:AVX2
src/simd/kernel_neon.cpp                     // 建议：ARM64，NEON 基线
```

公开头只暴露“标量签名 + 函数指针表”，不暴露 `__m256i`/`int32x4_t`。这样：

- 业务代码（`strconv.hpp`、`fmt.hpp`、`format.hpp`）不需要知道 ISA；
- 头文件可以被 MSVC/GCC/Clang 共同包含；
- ABI 边界只有普通函数指针和 POD。

#### 4.5.2 CMake

```cmake
# 建议：每个内核一个 object library，避免把 /arch:AVX2 传染给 dispatcher
add_library(go2cpp_simd_scalar OBJECT src/simd/kernel_scalar.cpp)
add_library(go2cpp_simd_sse2 OBJECT src/simd/kernel_sse2.cpp)
add_library(go2cpp_simd_avx2 OBJECT src/simd/kernel_avx2.cpp)

if(MSVC)
  set_source_files_properties(src/simd/kernel_avx2.cpp
    PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
else()
  set_source_files_properties(src/simd/kernel_avx2.cpp
    PROPERTIES COMPILE_OPTIONS "-mavx2")
endif()

# dispatcher 必须是 baseline：MSVC 默认 SSE2；GCC/Clang 不要加 -mavx2
add_library(go2cpp_simd_dispatch OBJECT src/simd/dispatch.cpp)
```

更稳妥的写法是用生成器表达式，只对 MSVC 生效：

```cmake
set_source_files_properties(src/simd/kernel_avx2.cpp PROPERTIES
  COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/arch:AVX2>$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-mavx2>")
```

注意：

- CMake 的 `COMPILE_OPTIONS` 是**源文件级**的，正好对应 Blosc2 的做法（`c-blosc2/blosc/CMakeLists.txt:261-280`）。
- 不要把 `kernel_avx2.cpp` 和 `dispatch.cpp` 放进同一个 target 后给整个 target 加 `/arch:AVX2`；那会让 dispatcher 也带 AVX2 指令，老 CPU 上可能在初始化阶段就崩。
- 如果开启 LTO/IPO，给 SIMD 内核入口加 `noinline`，并验证反汇编；CMake 的 `SKIP_LTO` 源文件属性是否可用取决于 CMake 版本（**待核实**），更稳的是把 SIMD object library 排除在 IPO 之外。

#### 4.5.3 函数指针表 ABI

```cpp
// 建议：签名的 noexcept 必须两边一致；C++17 起 noexcept 是函数类型的一部分
using parse_int_fn = bool (*)(const char* data, std::size_t size,
                              std::int64_t* out) noexcept;
using compare_prefix_fn = int (*)(const char* a, const char* b,
                                  std::size_t n) noexcept;

struct KernelTable {
    std::uint32_t abi_version;
    parse_int_fn parse_int;
    compare_prefix_fn compare_prefix;
    // ...
};

const KernelTable* GetKernelTable() noexcept;
```

约束：

- 表在 baseline TU 中定义，所有内核 TU 只提供函数；
- 入口加 `noinline`（MSVC `__declspec(noinline)`，GCC/Clang `__attribute__((noinline))`），防止 LTO/FDO 把 AVX2 函数体内联进 baseline caller；
- 不要在跨 DLL 边界传 `std::string`/`std::string_view`；本项目 MSVC 默认静态库（`CMakeLists.txt` 的 `BUILD_SHARED_LIBS OFF`），但 Linux 共享库仍要避免。
- 表指针用 `std::atomic<const KernelTable*>` 发布，或 `std::once_flag` 初始化后只读；不要在每次调用都做 CPUID。

#### 4.5.4 初始化和覆盖

```cpp
// 建议：一次选择，进程内缓存；x86 与 ARM 分开，避免在 ARM 上调用 AVX2 探测
const KernelTable* SelectKernels() noexcept {
    if (EnvIs("GO2CPP_SIMD", "scalar")) return &kScalarTable;
#if defined(__aarch64__) || defined(_M_ARM64)
    return &kNeonTable;
#else
    if (platform::CpuSupportsAvx2()) return &kAvx2Table;
    return &kSse2Table;
#endif
}
```

- 复用 `include/go2cpp/platform/cpu_features.hpp` 的 `CpuSupports()`：GCC/Clang 用 `__builtin_cpu_supports` 并 `__builtin_cpu_init()`；MSVC 用 `__cpuidex` + `_xgetbv`，已经检查 OSXSAVE/XCR0（`cpu_features.hpp:MsvcCpuSupports`）。这比在业务文件里重复写 CPUID 可靠。
- 但现有 `cpu_features.hpp` 只枚举了 `kSsse3/kAvx2/kAvx512f/dq/bw/vl/ifma`，没有 `kSse42`、`kBmi1`、`kBmi2`（`CpuFeature` 枚举）。如果 AVX2 TU 用 `/arch:AVX2` 编译、且 MSVC 可能顺带生成 BMI 指令，建议补上 BMI 位并把 AVX2 门禁设为 `AVX2 && BMI1 && BMI2`（**待核实**：需先用 `/FA` 反汇编确认该 TU 是否真的生成 BMI；MSVC 文档说 `/arch:AVX2` 可能启用某些 BMI 指令）。
- 测试覆盖：环境变量强制 `scalar/sse2/avx2`，逐位对比；强制一个本机不支持的值必须回落到可用实现，不能崩。

#### 4.5.5 运行期门禁

x86-64：

1. SSE2：x86-64 ABI 基线，无需 CPUID；`kernel_sse2.cpp` 可以默认编译。
2. AVX2：CPUID leaf 1 的 AVX/OSXSAVE 位、XCR0[2:1]=11，以及 leaf 7 EBX bit 5；若 TU 可能生成 BMI，再查 leaf 7 EBX bit 3/8。
3. AVX-512：leaf 7 EBX F/DQ/BW/VL + XCR0[7:5]=111；同时考虑频率下降和 Windows 调度，不建议第一批启用。
4. 任何情况下都用 `__cpuidex`，不要用 `__cpuid` 读 leaf 7（`__cpuid` 会把 ECX 清 0，读不到 subleaf 特性）。

ARM64：

- NEON 在 AArch64 上强制存在（simdjson `isadetection.h:111` 的注释、Blosc `shuffle.c` 的 `#if defined(__aarch64__)` 无条件置位），不需要运行期探测。
- Windows ARM64 用 `_M_ARM64`；MSVC 支持 `<arm_neon.h>`；不要假设 SVE（大多数 Windows ARM64 机器没有 SVE）。
- ARMv7 才需要 `-mfpu=neon` 和运行期 HWCAP 检查；本项目若只支持 ARM64，可简化。

#### 4.5.6 测试与验收

1. **逐位等价**：标量参考 vs SSE2 vs AVX2，随机 10 万组 + 边界（空串、`-`、`+`、前导零、`INT64_MIN/MAX`、`UINT64_MAX`、非法字符、超长 20+ 位、非对齐 buffer）。
2. **强制分发**：环境变量覆盖每个实现；确保测试真的跑到了目标内核，而不是“看起来跑了”。可以在内核入口加一个仅测试用的计数器/名字查询。
3. **反向验证**：把 AVX2 内核故意改错一位，测试必须失败；否则测试没有覆盖到该路径。
4. **反汇编门禁**：baseline dispatcher TU 不得出现 `ymm/zmm`/`vadd*`/`vmov*`；用 `objdump -d`（GCC/Clang）或 `dumpbin /disasm`（MSVC）检查。MSVC 可用 `/FA` 生成汇编。
5. **dispatch 开销**：空内核 + 表调用的 ns，对比真实内核 ns；如果开销 >5%，把表指针缓存到调用方/批处理层。
6. **同窗口 A/B**：5 轮中位、CV<5%、绑核；不能只报最快一轮。

### 4.6 反面清单

- ❌ 在 Windows 上使用 `target_clones` 作为主机制（ELF IFUNC / `__cpu_model` 依赖）。
- ❌ 在 MSVC 业务 TU 里写 `__builtin_cpu_supports`（没有这个内建）。
- ❌ 把 `/arch:AVX2` 加到整个 target（dispatcher 也会带 AVX2）。
- ❌ 只查 CPUID 不查 XCR0（AVX/AVX-512 会 `#UD`）。
- ❌ 让 AVX2 内核被 LTO 内联进 baseline caller（Highway 的 `noinline` 防御就是为此）。
- ❌ 对每个字节/每个字符做一次 dispatch（ParseInt 的 20 字节输入会被调用开销吃掉）。
- ❌ 用“函数名带 avx512”判断实现真的是 AVX-512（Blosc 的 AVX512 shuffle 实际是 AVX2，见 §3.3）。

---

## 5. ARM NEON vs x86 SSE/AVX：语义差异与统一封装

### 5.1 差异表

| 维度 | ARM NEON（AArch64） | x86 SSE2 | x86 AVX2 | x86 AVX-512 |
|---|---|---|---|---|
| 向量宽度 | 固定 128 位 | 128 位 | 256 位 | 512 位（可 VL） |
| lane 数（32 位整数） | 4 | 4 | 8 | 16 |
| 基线 | AArch64 强制 NEON | x86-64 基线 | 可选 | 可选 |
| 比较结果 | 全 1 向量 mask | 全 1 向量 mask | 全 1 向量 mask | `k` 掩码寄存器 |
| gather | **无通用 gather** | 无 | `_mm256_i32gather_epi32` 等 | 有，且更丰富 |
| 饱和加/减 | 8/16/32/64 位有符号/无符号 | 8/16 位 | 8/16 位 | 8/16 位 |
| 跨 lane 字节表 | `vqtbl1q_u8`（16B） | `pshufb`（16B） | `vpshufb` 按 128 位 lane | `vpermb` 等 |
| 水平归约 | `vaddvq_*`/`vmaxvq_*` | 需 shuffle/hadd | 需 shuffle/hadd | 需 shuffle/reduce |
| 可变 shift | `vshlq_*` 每 lane 可变 | 立即数/统一 | `_mm256_sllv_epi32` 每 lane | 每 lane |
| 浮点 min/max NaN | 需明确策略 | `minps` 遇 NaN 返回第二操作数 | 同左 | 同左 |
| 加密/哈希 | AES/SHA/PMULL | AES-NI/PCLMUL/SHA-NI | 同左 | VAES/VPCLMULQDQ |

表格中的“无 gather”有本地头文件证据：Clang 18 的 `arm_neon.h` 中 `grep -c gather` 为 **0**；`arm_sve.h:7289` 才出现 `svld1_gather_u32base_index_u32`（SVE，不是 NEON）。x86 侧 `avx2intrin.h:5064` 定义 `_mm256_i32gather_epi32`，对应 `VPGATHERDD`。饱和运算也有本地证据：

- NEON `arm_neon.h` 提供 `vqaddq_s8/s16/s32/s64`、`vqaddq_u8/u16/u32/u64` 和对应 `vqsubq_*`；例如 `vqaddq_s64` 在 `arm_neon.h:18799`。
- x86 头文件只提供 `_mm*_adds_epi8/epi16`、`_mm*_adds_epu8/epu16`、`_mm*_subs_*`；**没有** `_mm256_adds_epi32`/`_mm512_adds_epi32`（本地 clang 18 头文件 `grep` 为 0）。32/64 位饱和需要自己 clamp。

这些差异的官方入口：

- Arm Intrinsics 总览：<https://developer.arm.com/architectures/instruction-sets/intrinsics/>
- Intel Intrinsics Guide：<https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html>
- GCC x86 target 属性支持的选项（含 `avx2`/`avx512f`）：<https://gcc.gnu.org/onlinedocs/gcc/x86-Attributes.html>

### 5.2 为什么“都是 128 位”不能直接互相替换

1. **gather 的缺失改变算法结构**。x86 上可以用 `_mm256_i32gather_epi32` 把“按索引取 8 个 32 位”写成一条指令；NEON 只能：
   - 逐 lane `vld1q_lane`/标量 load + `vsetq_lane`，或者
   - 用 `vqtbl1q_u8` 做表查找（只适用于 16 字节内的表），或者
   - 改成 SoA/分块布局，避免 gather。
   因此，统一封装不能承诺“gather 在所有平台都快”；只能提供 `gather_or_scalar`，并在 NEON 上明确走标量/表查找。

2. **饱和运算的位宽不同**。NEON 原生 `vqaddq_s32/s64`；x86 只有 8/16 位。若算法依赖 32 位饱和（例如音频/图像 clamp），x86 路径必须用 `min/max` 或更宽类型模拟，NEON 路径直接用 `vqaddq`。统一封装的 `add_sat` 必须定义“结果与标量 clamp 完全一致”，而不是“映射到某条指令”。

3. **mask 表示不同**。NEON/SSE2/AVX2 的整数比较结果都是全 1 向量；AVX-512 是 `k` 寄存器。统一封装应暴露 `Mask<T,N>` 类型和 `select(mask, a, b)`，不要让业务代码写 `_mm256_blendv_epi8`/`vbslq_*`。

4. **水平归约的 lane 顺序不同**。`vaddvq_u32` 是跨所有 lane 的归约；`_mm256_hadd_epi32` 只在 128 位 lane 内做水平加，跨 lane 还要 `permute2x128`。浮点归约还会改变舍入顺序。统一封装的 `reduce_add` 必须允许“整数精确、浮点按实现顺序”，或者提供固定顺序的标量归约。

5. **NaN/±0 的 min/max 语义不同**。x86 `minps/maxps` 在任一操作数为 NaN 时返回第二操作数；NEON 的 `fmin/fmax` 在 NaN 输入下的结果依赖具体指令与编译选项，必须按目标手册逐条确认（**待核实**）。如果业务依赖 min/max，统一封装要区分 `min_number`（忽略 NaN）和 `min_propagate_nan`，不能只做一个 `min`。

6. **shift 的粒度不同**。SSE2 的 `_mm_slli_epi32` 是统一立即数；NEON 的 `vshlq_s32` 支持每 lane 不同 shift；AVX2 有 `_mm256_sllv_epi32`。统一封装的 `shift_left(v, counts)` 在 SSE2 上只能退化为“逐 lane 标量”或要求 counts 统一。

### 5.3 统一封装建议（轻量，不造完整 SIMD 库）

**原则：公开接口是“内核函数”，不是“向量类型”。**

```cpp
// 建议：只在 internal 层出现向量类型；业务层只看到标量签名
namespace go2cpp::simd::detail {

template <class T, std::size_t N> struct Vec;
template <class T, std::size_t N> struct Mask;

template <class V> V loadu(const typename V::T* p);
template <class V> void storeu(typename V::T* p, V v);
template <class V> Mask<V> cmpeq(V a, V b);
template <class V> V select(Mask<V> m, V a, V b);
template <class V> V add_sat(V a, V b);       // 语义 = 标量 clamp
template <class V> V gather_or_scalar(const T* base, Vec indexes);
template <class V> T reduce_add(V v);

}  // namespace
```

实现建议：

- **固定 128 位基线**：先做 `Vec<T,16/sizeof(T)>` 的 SSE2/NEON 特化，保证所有平台可用；AVX2 用 `Vec<T,32/sizeof(T)>` 单独特化，不要求业务代码知道宽度。
- **tag 选择宽度**：如果内核需要按目标编译，用 `template <class D> void kernel(D d, ...)`，`D::lanes` 由目标 TU 决定；这比在运行时选 128/256 更简单，也和“每内核多版本 TU”一致。
- **`add_sat` 的 x86 32/64 位实现**：用 `min(max(a+b, MIN), MAX)`，注意有符号溢出是 UB，要先转无符号/宽类型；不要直接 `a+b` 再 clamp。
- **`gather` 不承诺性能**：NEON 上走标量循环或 `vqtbl` 小表；接口返回“正确结果”，性能由调用方按平台选择算法。
- **`reduce_add` 整数用目标归约**；浮点提供 `reduce_add_ordered`（固定顺序）和 `reduce_add_fast`（允许重排），测试要区分。
- **NaN 策略显式化**：`min_number`/`max_number`/`min_propagate_nan` 分开；不要用一个 `min` 兼容所有平台。
- **对齐/越界**：统一用 unaligned load/store；主循环只处理完整向量，尾部用标量；不要读越界 padding（除非调用方承诺 padding，像 simdjson 的 `SIMDJSON_PADDING` 那样）。

### 5.4 测试建议

- 随机 10 万组 lane 值，覆盖 `INT_MIN/MAX`、`UINT_MAX`、0、-1、饱和边界、NaN、±0、非规格化浮点。
- 每个操作和标量参考逐位比较；浮点比较用位模式（避免 NaN != NaN 漏测）。
- 非对齐 buffer（`base+1`、`base+3`）和长度 0/1/15/16/17/31/32/33。
- 在 ARM 上用 qemu 或交叉编译 + `qemu-aarch64` 跑；没有硬件时至少保证编译通过（本项目当前没有 ARM 硬件，见 §7）。

---

## 6. 选型建议：自建轻量 dispatch，还是引入 Highway/simde

### 6.1 结论

**建议选“函数指针 dispatch + 每内核多版本编译单元 + 标量参考实现”，复用现有 `platform::CpuSupports()`；第一批不引入 Highway/simde。**

这不是“排斥第三方”，而是按本项目的内核数量、Windows 优先级、语义敏感度做的阶段性选择。若未来内核数量/目标平台显著扩展，再评估 Highway。

### 6.2 三条理由

#### 理由 1：Windows/MSVC 是一等公民，自建方案是唯一三编译器一致的机制

- GCC 的 `target_clones` 依赖 ELF IFUNC（[GCC 文档](https://gcc.gnu.org/onlinedocs/gcc/Function-Multiversioning.html)），不能用于 PE/COFF；Clang 在 `x86_64-pc-windows-msvc` 上生成 `__cpu_model`/`__cpu_indicator_init` 未定义引用（§4.3 本地探针），不能直接给 cl.exe 用。
- MSVC 没有函数级 target 属性（§4.4），只能 per-TU `/arch` + 函数指针表。
- 本项目现有代码已经证明了这个痛点：`src/storage/format.hpp:ComparePrefix` 在 GCC/Clang 上用 `target("avx2")` + `__builtin_cpu_supports`，MSVC 直接 `#else return CompareScalar(...)`；`src/hash/sha256.cpp` 的 SHA-NI 同样只给 GCC/Clang；`src/bento/net/crypto.cpp` 在 MSVC 上把 target 宏置空，靠运行期探测保证安全，但没有 per-TU `/arch` 的代码生成保证。
- 如果选 Highway，MSVC 上仍然要面对“target 属性为空 / `/arch:AVX2` 让整个二进制要求 AVX2”的矛盾（§2.4）；它不能替我们消掉 Windows 的 per-TU 需求，反而多一层构建模型。

#### 理由 2：内核少、语义敏感，自建层更薄、更容易逐位对拍

- 本项目真正要做的首批内核是：ParseInt/Atoi、Sprintf 整数、kv 短 key 比较（`ComparePrefix`/`EqualBytes`），以及可能的 bloom/prefix；数量少，不需要一个通用 SIMD 库的全部抽象。
- ParseInt **已经有 8/4 字节 SWAR 快路径**（`include/go2cpp/tools/strconv.hpp:ParseBase10`，注释明确写“8/4 字节 SWAR 块 + 尾部标量”），不是“逐字符慢路径”。SIMD 对 1~20 位十进制数的收益需要实测，不能假设；自建层可以只给“确实有收益”的内核加多版本，不强迫所有路径走向量抽象。
- Sprintf 的可见成本主要在格式串扫描/参数分派/`std::string` 追加（`include/go2cpp/tools/fmt.hpp:FormatImpl`），不是纯向量算术；是否有 SIMD 收益必须实测，不能假设。引入 Highway 的 `ScalableTag` 不会自动解决这些，反而要把 `std::string` 逻辑和 SIMD 类型混在一起。
- kv 短 key 比较是语义最敏感的：`CompareBytes` 错一位就会把不存在的 key 判成命中（`src/storage/format.hpp:CompareBytes` 的定位注释写明“数据损坏级”）。自建方案可以强制“标量参考 + 逐位对拍 + 反向变异测试”，比第三方抽象的通用测试更贴合本项目。
- 现有 `ComparePrefix` 已经有 SSE2/AVX2 内核，只是 Windows 不可用；把它收敛到 `kernel_sse2.cpp`/`kernel_avx2.cpp` 的成本远小于引入 Highway 重写。

#### 理由 3：构建、ABI、代码尺寸、审计成本可控

- 本项目 MSVC 默认静态库（`CMakeLists.txt` 的 `BUILD_SHARED_LIBS OFF`），Linux 侧有共享库和 `-Wl,-z,now`；函数指针表 + 普通函数符号最容易跨静态/共享库边界，不需要导出模板实例或 SIMD 类型。
- Highway 的 `foreach_target` 会把整个 TU 重编译 N 次，代码尺寸和编译时间随目标数增长；本项目如果每个内核一个 TU，自建方案只复制“有收益的内核”，而不是整个模块。
- simde 是“intrinsics 翻译层”，不是 dispatcher；它适合“我有一份 AVX2 intrinsics，想跑在 NEON 上”，但会带来额外的 emulation 指令和性能不确定性。本项目如果要支持 ARM，先写 NEON 原生内核 + 标量回落，比 simde 模拟 AVX2 更直接。
- 自建层可以做“反汇编门禁”（baseline TU 不得出现 ymm/zmm）和“空内核 dispatch 开销”测试；第三方库的内部实现不受我们控制，出问题时排查链路更长。

### 6.3 什么时候应该改用第三方

| 条件 | 建议 |
|---|---|
| 内核数量 >10，且需要 AVX2/AVX-512/NEON/SVE/RVV 多目标 | 评估 Highway；它的 `ScalableTag` + `foreach_target` 能摊薄学习/维护成本 |
| 已有一批 AVX2 intrinsics，只需在 ARM 上跑 | 评估 simde；但先测 NEON 原生实现的性能差距 |
| 需要 JSON 解析加速 | 直接用 simdjson，不要自研 parser dispatch |
| 需要 SHA/AES/CRC 等标准算法 | 优先用 CPU 指令 + 成熟库（本项目已有 SHA-NI/CRC32C 路径），不要自己造密码学 |
| 需要 GPU/多线程并行 | 这不是 SIMD dispatch 能解决的，另开专题 |

### 6.4 不可照搬之处（逐项）

1. **simdjson 的“单 TU + target region”**：MSVC 没有 target pragma；它的虚拟接口按文档摊薄 dispatch，不适合逐整数调用。
2. **simdjson 的 `__builtin_cpu_supports` 叙事**：源码里根本没有；它用的是 CPUID + XGETBV。照抄一个不存在的机制会误导 Windows 实现。
3. **Highway 的 `foreach_target` 全 TU 重编译**：对“每内核一个 TU + 每 TU 不同 `/arch`”是反向的；MSVC 上 target 属性还是空。
4. **Highway 的 `ScalableTag` 宽度无关循环**：对 16~32B 的短 key/短数字，尾部/掩码/`CappedTag` 的复杂度可能超过收益；本项目应先做固定 128/256 位内核。
5. **xxHash 的“每次 API 调用 dispatch”**：短 key 的间接调用占比高；应把 dispatch 提升到批处理/调用方缓存。
6. **xxHash 的 best-of bench**：只报最快一次会掩盖方差；本项目必须 5 轮中位 + CV<5% + 同窗口 A/B。
7. **Blosc 的“AVX512 标签”**：它的 AVX512 shuffle 实际复用 `shuffle_avx2`（`c-blosc2/blosc/shuffle.c:299-303`）；不要按名字判断实现。
8. **Blosc 的 `-flax-vector-conversions`**：NEON 编译时放宽向量类型转换，会降低类型安全；本项目应保持严格类型，必要时写显式 `vreinterpretq_*`。
9. **本项目 `crypto.cpp` 的 MSVC 空 target 宏**：它能编译/运行，但不是“函数级 AVX2 代码生成”的等价物；新抽象层应改用 per-TU `/arch`，而不是继续扩大这个模式。
10. **`target_clones` 的“加载时 resolver”**：不能按环境变量在运行时强制切换，也不适合需要“同一进程内多版本对拍”的测试；函数指针表更灵活。

### 6.5 分阶段落地

| 阶段 | 内容 | 验收 |
|---|---|---|
| P0 | 复用/扩展 `platform/cpu_features.hpp`；加 `CpuSupports` 单测；加 `GO2CPP_SIMD` 覆盖 | 能力检测在 MSVC/GCC/Clang 编译通过；强制值回落正确 |
| P1 | 把 `ComparePrefix`/`EqualBytes` 收敛到 `kernel_scalar/sse2/avx2` + 表；MSVC 真正走 AVX2 | 10 万组随机 + 边界逐位对拍；baseline 反汇编无 ymm；同窗口 A/B 收益 ≥5% |
| P2 | Sprintf 整数格式化内核（digit pair 生成/拷贝），先 profile 再决定是否 SIMD | 文本逐字节一致；CV<5%；无收益则回滚 |
| P3 | ParseInt/Atoi：先测现有 SWAR vs SIMD；只有 ≥5% 才保留 | 同上；注意 `INT64_MIN`/`UINT64_MAX`/非法字符 |
| P4 | ARM64 NEON 内核 + qemu/交叉编译 | 至少编译通过；有硬件则跑对拍 |

**关键顺序**：先做 `ComparePrefix`，因为它已经有 profile 证据（`src/storage/format.hpp` 注释说 glibc `__memcmp_evex_movbe` 占 Get 随机命中路径 29.4%），且现有 SSE2/AVX2 内核可直接复用；ParseInt 已经有 SWAR，优先级应降低。不要为了“专题需要 SIMD”而强行给 ParseInt 加向量路径。

---

## 7. 未覆盖项与待核实

1. **没有 MSVC `cl.exe` 实机**：本机 WSL 只有 GCC 13.3 / Clang 18.1.3，没有 Visual Studio。§4.4 的“MSVC 无函数级 target 属性”基于官方 `/arch` 文档 + Highway/xxHash/本项目源码的 `_MSC_VER` 分支；`cl.exe` 实际编译/链接未跑，标 **待核实**。
2. **没有 Windows ARM64 硬件**：NEON 结论基于 AArch64 架构事实、simdjson/Blosc 源码分支、Clang `arm_neon.h` 头文件；未在 Windows ARM64 上跑 E2E。
3. **没有 qemu/交叉工具链**：ARM 内核只做了源码/头文件级分析，未编译；**待核实** MSVC ARM64 对 `<arm_neon.h>` 的具体支持范围。
4. **没有项目 benchmark 数据**：本文没有测 ParseInt/Sprintf/kv 的 before/after；§6 的收益判断是“按现有 profile 注释和代码结构推断”，不是实测。正式落地必须补 5 轮中位 + CV<5% + 指令数。
5. **没有覆盖 AVX-512 频率/调度、SVE/RVV、GPU、多线程并行**：这些是后续专题。
6. **没有覆盖浮点 SIMD 的完整语义**：NaN/±0/舍入模式只给了封装建议；具体指令选择需按目标 ISA 手册核实（标 **待核实**）。
7. **没有验证 `target_clones` 在 clang-cl + MSVC 链接器下的运行时提供者**：本地只看到 COFF 目标留下 `__cpu_model`/`__cpu_indicator_init` 未定义引用，链接失败未实测（**待核实**）。
8. **没有验证 CMake `SKIP_LTO` 源文件属性在当前 CMake 版本的行为**：建议先用“独立 object library 关闭 IPO”的稳妥做法（**待核实**）。

---

## 8. 附录：复现命令与源码索引

### 8.1 上游源码获取（本地已执行）

```bash
# 在 Windows 侧用 Python subprocess 调 git clone（WSL 内 GitHub DNS 可能返回 ::1）
# 目标目录：E:\CodexWorkspace\Go2Cpp\.dsh_tmp\simd_src
# 结果：
# simdjson 05da81d4539f6c41cd3993026a045d60bc96c2f1
# highway  0e0a01dac5321dafec478d781487d1323492359e
# xxHash   2ec67caeb18ec15ae60c0853174331089acddfc0
# c-blosc2 9168d0c0cc835c0a94b60b17bae53c4854e1b73f
```

### 8.2 关键源码索引

| 主题 | 文件:函数/位置 |
|---|---|
| simdjson 聚合 TU | `simdjson/src/simdjson.cpp`（include 各 ISA `.cpp`） |
| simdjson target region | `simdjson/include/simdjson/portability.h:SIMDJSON_TARGET_REGION` |
| simdjson AVX2 target | `simdjson/include/simdjson/haswell/begin.h` |
| simdjson CPUID/XGETBV | `simdjson/src/internal/isadetection.h:detect_supported_architectures` |
| simdjson 选择 | `simdjson/src/implementation.cpp:available_implementation_list::detect_best_supported` |
| simdjson 惰性探测 | `simdjson/src/implementation.cpp:detect_best_supported_implementation_on_first_use::set_best` |
| simdjson 原子指针 | `simdjson/include/simdjson/internal/atomic_ptr.h` |
| simdjson fallback | `simdjson/src/fallback.cpp:stage1::structural_scanner::scan` |
| Highway 自包含 | `highway/hwy/foreach_target.h` |
| Highway 示例 | `highway/hwy/examples/skeleton.cc` |
| Highway ScalableTag | `highway/hwy/ops/shared-inl.h:ScalableTag` / `Simd` |
| Highway 导出表 | `highway/hwy/highway.h:HWY_EXPORT` / `HWY_DYNAMIC_DISPATCH` |
| Highway 目标缓存 | `highway/hwy/targets.h:ChosenTarget` / `highway/hwy/targets.cc:SupportedTargets` |
| Highway MSVC 属性 | `highway/hwy/base_c.h:HWY_PUSH_ATTRIBUTES` / `highway/hwy/ops/set_macros-inl.h:HWY_ATTR` |
| xxHash 向量选择 | `xxHash/xxhash.h:XXH_VECTOR` |
| xxHash AVX2 内核 | `xxHash/xxhash.h:XXH3_accumulate_512_avx2` |
| xxHash x86 分发 | `xxHash/xxh_x86dispatch.c:XXH_featureTest` / `XXH_setDispatch` |
| xxHash bench | `xxHash/cli/xsum_bench.c:XSUM_benchHash` / `XXH/tests/bench/benchHash.c:bench_hash` |
| Blosc 每文件 `/arch` | `c-blosc2/blosc/CMakeLists.txt:261-280` |
| Blosc 运行期表 | `c-blosc2/blosc/shuffle.c:get_shuffle_implementation` |
| Blosc 一次初始化 | `c-blosc2/blosc/shuffle.c:init_shuffle_implementation` |
| Blosc AVX2 内核 | `c-blosc2/blosc/shuffle-avx2.c:shuffle_avx2` |
| Blosc bench | `c-blosc2/bench/b2bench.c:do_bench` |
| 本项目 CPU 能力 | `include/go2cpp/platform/cpu_features.hpp:CpuSupports` |
| 本项目短 key 比较 | `src/storage/format.hpp:ComparePrefix` / `CompareBytes` |
| 本项目 ParseInt SWAR | `include/go2cpp/tools/strconv.hpp:ParseBase10` / `ParseInt` |
| 本项目 Sprintf | `include/go2cpp/tools/fmt.hpp:FormatImpl` / `Sprintf` |
| 本项目 MSVC target 宏 | `src/bento/net/crypto.cpp:623-628` |
| 本项目 SHA-NI 限制 | `src/hash/sha256.cpp:20-27` |

### 8.3 编译器探针

```bash
# GCC/Clang target_clones（ELF IFUNC）
g++ -O2 -std=c++17 -c probe.cpp -o probe-gcc.o
nm -C probe-gcc.o | grep clone

clang++ -O2 -std=c++17 -c probe.cpp -o probe-clang.o
nm -C probe-clang.o | grep clone

# COFF 目标：会留下 __cpu_model/__cpu_indicator_init
clang --target=x86_64-pc-windows-msvc -O2 -c probe_win.c -o probe-win.obj
llvm-nm -C probe-win.obj
```

### 8.4 官方文档

- GCC 函数多版本：<https://gcc.gnu.org/onlinedocs/gcc/Function-Multiversioning.html>
- GCC x86 函数属性（`target`）：<https://gcc.gnu.org/onlinedocs/gcc/x86-Attributes.html>
- Clang 属性参考：<https://clang.llvm.org/docs/AttributeReference.html>
- MSVC `/arch`（x64）：<https://learn.microsoft.com/en-us/cpp/build/reference/arch-x64?view=msvc-170>
- MSVC `__cpuid/__cpuidex`：<https://learn.microsoft.com/en-us/cpp/intrinsics/cpuid-cpuidex?view=msvc-170>
- Arm Intrinsics：<https://developer.arm.com/architectures/instruction-sets/intrinsics/>
- Intel Intrinsics Guide：<https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html>

---

## 9. 一句话总结

**simdjson 给的是“target region + 虚拟实现表”的解析器范式，Highway 给的是“自我包含 + 宽度无关 tag”的库范式，xxHash/Blosc 给的是“每 ISA 内核 + 函数指针表”的小内核范式；本项目的 Windows 约束（MSVC 无函数级 target、PE 无 IFUNC）决定了应选第三种，并在其上加标量参考实现和现有 `CpuSupports`。**

> 注：写入时仓库 HEAD 为 6dca316（相对 af94529 仅新增 docs 提交，含 9f481c4 docs(simd)），SIMD 实现尚未落地；本文引用行号以调研读取时 af94529 为准。

---

## 补充：与并行 SIMDVector<T> SoA 约定的关系

调研期间另一条并行线在 docs/longrun/70-simd-topic.md 第 5 节确定了 SIMDVector<T> 默认 SoA（每个字段一个 MemoryPool，批量按 pool 走 SIMD，单元素 gather 作为慢路径）。这与本文不冲突：本文的“函数指针表 + 每内核多版本 TU”是低层 kernel/dispatch 层，不替代容器层；SIMDVector 的批量 pool 循环可以调用这些内核或内联 ops，单元素 gather 按该文档单独计时。

如果将来统一，建议 SIMDVector 的 lane 宽度选择也复用同一个 CpuSupports/dispatch 表，而不是在容器层另写一套 #ifdef；同时保留 AoS vs SoA 的同窗口 A/B（5 轮中位 + CV<5%）和 cache-miss 证据。
