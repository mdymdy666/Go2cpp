# 02 · SIMD Vector 与内存/缓存架构加速

> 专题：SIMD / 数据布局 / 缓存层次。本文是「可落地」文档，不是 ISA 手册摘要：每个结论尽量给
> `file:function`（或 `file:line`）与可复现命令；每个优化都给「预期收益 / 风险 / ROI」。
>
> 基线：写作时为 `af799de`；写作期间并行提交把 HEAD 推到 `923f761`，worktree 仍有并行 agent 的在途改动
> （`src/storage/format.hpp`、`src/storage/memtable.cpp`、`src/storage/sstable.cpp` 等，未提交），
> 文中标注「在途」的条目以当时 worktree 为准；合入后行号可能漂移，函数名不变。
>
> 本机口径：AMD Ryzen 9 8945HX（Zen 4，6 核 12 线程），L1d 32 KB/核、L2 1 MB/核、L3 32 MB；
> AVX-512F/DQ/BW/VL/IFMA/VNNI 可用；WSL2 Ubuntu 24.04，g++ 13.3，`-O3 -march=native`；
> 线程绑核 `taskset -c 2`。注意：写作期间同机还有其它 agent 的 `go2cpp_tests`/`get_only` 在跑，
> 噪声窗口的 CV 会超标，本文把「干净窗口」和「受干扰窗口」分开写，不混用。
>
> **结论先行（TL;DR）**
>
> 1. SIMD 的收益上限由「每元素指令数 ÷ 宽度」与「每元素字节数 ÷ 带宽」两者较小值决定；
>    本机 256 MB 随机指针追逐 202.6 ns/次，而 8 MB 只有 7.6 ns——**内存/TLB bound 时换宽指令几乎无用**。
> 2. `SIMDVector<T>` **默认 SoA** 是正确默认值：批量字段操作（add/reduce/field-sum）按 pool 走 SIMD，
>    1.5 MB 工作集（L2/L3 边界）下 `Point{x,y}` 的 add 从 0.537 ns/元素降到 0.203 ns/元素（2.65×），
>    x-only 求和从 0.203 降到 0.066 ns/元素（3.08×）；但 `v[i]` 单元素 gather 比 AoS 慢 1.44×（小集）
>    到 1.72×（大集），大集 cache miss 从 1.38/次涨到 2.82/次——**必须把 `v[i]` 标成慢路径**。
> 3. 布局收益只在「工作集超过 cache 容量或字段访问不均衡」时出现：同一 field-sum，1.5 MB 时
>    AoS/SoA 标量都是 0.203 ns（无差），48 MB 时 SoA 0.208 vs AoS 0.323（1.55×）。
> 4. 本项目最值得做的不是「到处加 intrinsics」，而是：`SIMDVector` 抽象 + kv bloom 的 64 B 块布局/
>    批量 prefetch + bento 分片拷贝消除 + tools 数字解析的 SIMD/SWAR 收敛；logging 的 64 B 对齐
>    和 websocket 的 16→32 B 这类「小内核」预计 <5%，应先用 A/B 证伪再决定。

---

## 1. 测量口径：先把「天花板」测出来

### 1.1 本机缓存层次实测

命令（源码 `important_docs/simd/prototype/bw_probe_v2.cpp`）：

```bash
g++ -O2 -march=native -std=c++17 bw_probe_v2.cpp -o bw_probe
taskset -c 2 ./bw_probe
```

| 工作集 | 顺序读 GB/s | memcpy GB/s | 随机指针追逐 ns/次 |
|---|---:|---:|---:|
| 16 KB（L1） | 20.50 | 34.40 | 1.94 |
| 256 KB（L2） | 21.74 | 36.43 | 1.89 |
| 8 MB（L3） | 18.06 | 16.66 | 7.63 |
| 256 MB（DRAM） | 11.78 | 4.88 | **202.59** |

口径说明（重要，避免把表读错）：

- 「顺序读」是标量 `sum += buf[i]`，16 KB/256 KB 两行被**标量循环本身**限制在 ~20 GB/s，
  不代表 L1/L2 硬件上限；它只用于说明「单核标量循环也能到 20 GB/s」这个事实。
- `memcpy` 走 glibc 的 AVX-512 实现，16 KB 34 GB/s、256 KB 36 GB/s、8 MB 16.7 GB/s、
  256 MB 4.9 GB/s（含读+写+RFO 的总流量口径约翻倍）。
- 指针追逐每 64 B 一个节点、随机排列、依赖加载。**256 MB 的 202.6 ns 不是纯 DRAM 延迟**，
  其中含 4 KB 页的 TLB miss/页表遍历；这一点在第 3.7 节单独展开。

### 1.2 计时与统计规则

本文所有 A/B 满足：

1. 同一进程、同一轮次内交替跑各变体（同窗口，避免「先跑的快、后跑的慢」）；
2. `taskset -c 2` 绑核；
3. 每个变体每轮先跑 3 次取**最小 CPU 时间**（`CLOCK_PROCESS_CPUTIME_ID`），
   跨 5~9 轮取**中位**，并给 CV；
4. 指令数用 `perf stat -e instructions`；cache 用 `-e cache-misses,cache-references`；
   本机 `LLC-load-misses` 不被 WSL 支持（`<not supported>`），所以 LLC miss 用
   `cache-misses/cache-references` 近似；
5. 报告里区分「干净窗口」（CV<5%，可作验收）与「受干扰窗口」（CV>5%，只能看中位方向）。

本机负载不安静时，同一变体 5 轮内会出现 2× 的整段抖动（并行 agent 的编译/测试抢 SMT 兄弟核）。
遇到这种情况本文不修饰数据：直接标注 CV，并把干净窗口的独立复测放在旁边做交叉核对。

---

## 2. SIMD Vector 分层：SSE2 / SSE4.2 / AVX2 / AVX-512F

### 2.1 四代 ISA 的硬差异

| 维度 | SSE2（x86-64 基线） | SSE4.2 | AVX2 | AVX-512F（+BW/VL/DQ） |
|---|---|---|---|---|
| 向量寄存器 | 128 bit（xmm0-15） | 128 bit | 256 bit（ymm0-15） | 512 bit（zmm0-31）+ k0-k7 掩码 |
| u8/u16/u32/u64 lane | 16 / 8 / 4 / 2 | 同左 | 32 / 16 / 8 / 4 | 64 / 32 / 16 / 8 |
| 比较结果 | 全 1 向量，需 `movemask` | 同左 + `pcmpistri` 隐式长度 | 同左，32 位 mask | **k 寄存器**（每 lane 1 bit），可直接做掩码运算 |
| 混合/选择 | 无 `blend`，只能 and/andnot/or | `blendv_epi8`（SSE4.1 起） | `vpblendvb` | `vpblendmb`（BW）/ 掩码 load/store |
| 对齐要求 | `load_epi*` 必须 16 B 对齐 | 同左 | `load_si256` 必须 32 B 对齐 | `load_si512` 必须 64 B 对齐 |
| 跨 lane 重排 | `pshufd` 只在 128 bit 内 | 同左 | `vpshufb` **lane 内**；跨 lane 要 `vpermq/vperm2i128` | `vpermd/vpermq` 全 512 位 |
| gather | 无 | 无 | **只有 dword/qword gather**（`vpgatherdd` 等），无 byte/word gather | gather/scatter 都有（仍慢） |
| 字节/字运算 | 完整 | 完整 | 完整 | **F 只有 dword/qword**；byte/word 要 BW，byte 压缩要 VBMI2 |
| OS 状态 | 无需 XCR0 | 无需 | XCR0[2:1]=11 | XCR0[7:5]=111（+ opmask/ZMM） |
| 编译开关 | 默认 | `-msse4.2` | `-mavx2` | `-mavx512f -mavx512bw -mavx512vl` |
| 典型代价 | 基线，无额外 | 基线 | 256 位上下半 lane 易踩坑 | Intel 有频率 license；**Zen 4 把 512 位拆成 2×256 位 µop** |

两条必须记住的架构事实：

1. **AVX-512F 不是「AVX2 的两倍」**。F 只保证 dword/qword；做字节分类/字符串扫描必须
   `AVX512BW`，做 byte compress/expand 还要 `AVX512VBMI2`。只查 `avx512f` 就写 `_mm512_cmp_epi8_mask`
   会在只支持 F 的机器上编译失败或 #UD。
2. **本机 Zen 4 的 512 位是双泵**：一条 512 位加法在吞吐上约等于两条 256 位加法，**浮点/整数
   峰值吞吐不比 AVX2 高**；它的真实收益是「指令数减半、掩码省分支、32 个寄存器」。
   这与第 5 节实测一致：`soa_avx512_add` 0.221 ns/元素，反而略慢于 AVX2 的 0.203。

### 2.2 同一内核的四种写法

**（a）SSE2：比较 + movemask + ctz（字符串扫描的母版）**

项目里已有实例：`include/go2cpp/json/parser.hpp:312`（`ScanPlainRun`）用 16 B 一次找
`"`、`\`、`<0x20` 三类事件：

```cpp
const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cursor));
const __m128i is_quote = _mm_cmpeq_epi8(chunk, quote);
const __m128i is_control = _mm_cmpeq_epi8(_mm_subs_epu8(chunk, _mm_set1_epi8(0x1F)), zero);
const unsigned mask = _mm_movemask_epi8(_mm_or_si128(is_quote, is_control));
if (mask != 0) return cursor + __builtin_ctz(mask);
```

要点：SSE2 没有 `_mm_blendv_epi8`，多条件选择只能 `and/andnot/or`；`movemask` 是 16 位，
`ctz` 找第一个事件；尾部不足 16 B 必须标量收尾。

**（b）SSE4.2：`pcmpistri`/`pcmpestri` 的隐式长度字符串比较**

```cpp
// 在 [cursor, end) 中找第一个属于 ranges 的字节；返回 16 位块内下标（单位是 word！）
const __m128i ranges = _mm_setr_epi8('"', '"', '\\', '\\', 0x00, 0x1F, 0, 0,
                                     0, 0, 0, 0, 0, 0, 0, 0);
int idx = _mm_cmpestri(ranges, 6, chunk, 16, _SIDD_CMP_RANGES | _SIDD_UBYTE_OPS);
```

坑：`pcmpistri` 的「unit」是 16 位（word），`_SIDD_UBYTE_OPS` 只影响比较粒度；
隐式长度遇到 NUL 会截断；`_SIDD_NEGATIVE_POLARITY` 的语义容易写反。
项目最终没用它扫 JSON（`parser.hpp` 用 SSE2 比较 + movemask），原因就是「短字符串 +
事件种类多」时 STTNI 的 3~4 周期固定开销不如两条 `pcmpeqb`。**SSE4.2 真正不可替代的是
`crc32`（本项目 WAL 已用，`src/storage/wal.cpp:107`）与 `popcnt`
（同代引入，但 CPUID 位独立，必须单独检测）**。

**（c）AVX2：256 位 + lane 陷阱 + 没有 byte gather**

```cpp
// 32 B 一次；注意 _mm256_shuffle_epi8 只在每个 128 位 lane 内查表！
const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
const __m256i x = _mm256_shuffle_epi8(v, mask_lo_hi_repeated);
```

AVX2 最常被误用的两点：

- `vpshufb` 的 16 项 LUT 是 **lane 内**的：低 128 位和高 128 位各自查自己的 16 字节，
  想把 32 字节当成一张 32 项表必须先 `vperm2i128` 拼；
- `vpgatherdd` 只支持 32 位元素。要 gather 字节/字，只能「gather 32 位再移位」或退回标量。
  并且 gather 在 Zen 4 上仍是多 µop、吞吐低，**对随机 cache line 的延迟没有魔法**。

**（d）AVX-512F/BW/VL：掩码是一等公民**

```cpp
// 字节分类：F 没有，必须 BW；结果直接是 k 掩码
const __mmask64 m = _mm512_cmp_epu8_mask(v, limit, _MM_CMPINT_LE);
if (m != 0) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(m));
    // 掩码 load：只加载有效 lane，尾部不用标量收尾
    const __m512i tail = _mm512_maskz_loadu_epi8((1ULL << n) - 1, p);
}
// 压缩写出（VBMI2）：
_mm512_mask_compressstoreu_epi8(out, m, v);
```

AVX-512 的写法收益主要来自三处：**k 掩码消除「比较→movemask→分支」**、
**32 个寄存器减少 spill**、**masked load/store 消除尾部标量循环**。
在 Zen 4 上不要指望 512 位带来 2× 吞吐；把它当「更少指令、更少分支的 AVX2」用。

### 2.3 没有 gather 时怎么办（按优先级）

1. **标量 load + `set_epi32`**：≤8 个元素时通常最快。8 次独立 load 可被 OoO 重叠，
   比一条 `vpgatherdd` 的微码序列更划算。项目 `websocket.cpp:181` 的掩码异或就是
   「4 字节模式 + 16 B 循环」，不需要 gather。
2. **转置/解交错**：AoS 的 `Point[]` 想变 SoA 向量，用 8×8 转置（SSE2）或
   `vpshufb + vpermq`（AVX2）；一次性代价 O(N)，只在「同一批数据要反复按字段算」时值得。
3. **`pshufb` 16 项 LUT**：十六进制 nibble、base64、大小写折叠这类「值域 ≤16」的映射，
   一条 `pshufb` 就是查表；超出 16 项要分段或 `vpermb`（VBMI）。
4. **改布局（SoA）**：把「跨结构体 gather」变成「同字段连续 load」，这是本文第 3 节的主题，
   也是 `SIMDVector<T>` 默认 SoA 的根本理由。
5. **分桶/基数划分**：先把数据按 hash 高位分到桶，桶内连续，再向量化；代价是额外一遍写。
6. **预取 + 标量**：bloom/哈希表这类「每元素随机一行」的访问，prefetch 往往比 gather 有效；
   见 3.5。

**反例（必须记住）**：kv bloom 的探测是 `k=6` 个随机 bit，分布在 2.5 MB~10 MB 的位图上
（`src/storage/sstable.cpp:565` `SSTable::MayContain`）。用 AVX-512 gather 一次性取 16 个
32 位字，仍然要触碰 16 条随机 cache line；gather 不会减少 line 数，只会把「标量 6 次
load」换成「一条多 µop 指令」。这类内核的正确方向是**布局（64 B 块）+ 预取**，不是 SIMD。

### 2.4 向量化收益公式（什么时候值得）

记：

- `N`：元素数；`f`：频率；`W`：向量 lane 数（u32 时 SSE2=4、AVX2=8、AVX-512=16）；
- `I_s`：标量每元素指令数；`I_v`：向量循环摊到每元素的指令数（不是每条指令的 lane 数）；
- `IPC_s/IPC_v`：标量/向量 IPC；`L_eff`：有效 lane 吞吐（Zen 4 的 512 位取 8 而不是 16）；
- `E`：每元素真实搬运字节数（含被 cache line 拉进来的浪费）；`BW`：该层可持续带宽。

```text
T_scalar(elem) = I_s / (f * IPC_s)
T_vec(elem)    = I_v / (f * IPC_v * L_eff) + T_tail / N
T_mem(elem)    = E / BW
T(elem)        = max(T_vec, T_mem)            # 计算与访存重叠时取大者
S = T_scalar / T
S_compute      = (I_s * IPC_v * L_eff) / (I_v * IPC_s)
S_memory       = (I_s * BW) / (f * IPC_s * E)
```

判据：

- `S_compute < 1.1` → 别向量化（指令数没降，或 prologue/epilogue 吃掉收益）；
- `T_mem > T_compute` → **memory bound，SIMD 无效**，应改布局/分块/预取；
- 两者接近 → 先降 `E`（SoA、去 padding、去临时数组），再考虑加宽。

用第 5 节实测代入（`Point{x,y}` 的 add，逻辑 `E=12 B/元素`（含写分配 RFO 实际约 32 B），`I_s≈9`，`I_v≈1.3`）：

- 1.5 MB 工作集（L2/L3 边界）：实测 2.65×，接近 `S_compute≈44` 被 prologue 与 load/store 端口压到 2.6；
- 48 MB 工作集（>L3）：实测只有 1.10~1.20×，因为 `E/BW` 成为上限；
- x-only field-sum：AoS 的 `E=8 B`（y 被 cache line 白拉进来），SoA 的 `E=4 B`，
  理论上限 2×；48 MB 实测 1.55×，1.5 MB 实测 1.00×（此时不是带宽 bound，是循环延迟 bound）。

**一句话**：先算 `E/BW` 的纳秒下限，再决定要不要写 intrinsics；下限已经高于标量耗时，
写什么都白搭。

### 2.5 SIMD 没用的六种情况（附本项目例子）

| 情况 | 判据 | 本项目例子 |
|---|---|---|
| memory bound | `E/BW > I_s/(f·IPC_s)` | `Point` add 在 48 MB 时 SIMD 仅 1.1×；`Get` 的 value memcpy |
| latency bound / 指针追逐 | 依赖链 + 随机行 | bloom 6 个 bit、SSTable 块内二分、链表 |
| 不规则 gather | 每元素一条随机 line | kv bloom、哈希开放寻址、trace 头解析（字符少） |
| 分支密集 | 每元素分支不可预测 | JSON 转义、日志格式化字段 switch |
| N 很小 | prologue/epilogue > 主体 | 16 字节 key 比较、单个 trace id（32 字符） |
| 已被更底层吃掉 | libc 已用 AVX-512 | `memcpy/memmove`（日志格式化的 53% 曾在这里，见 `log.hpp:265`） |

---

## 3. 数据布局与缓存：SoA、对齐、分块、预取、大页

### 3.0 关于「ESC 架构」

在真树全量检索 `ESC`（`grep -rn '\bESC\b' include src docs important_docs`）没有命中任何
架构命名；结合上下文（SoA、cache line、批量 SIMD），本文按 **「Explicit Structure-of-Arrays /
cache-conscious layout」** 理解。若你指的是别的（例如 Event-Sourced Cache、ESC 硬件单元），
请指出，我会把对应语义补进来——**不臆造一个不存在的项目术语**。

### 3.1 `SIMDVector<T>`：默认 SoA 的设计（用户 2026-11-12 明确要求）

#### 3.1.1 目标形态

```cpp
struct Point { int x; int y; };
SIMDVector<Point> v;   // 内部不是 Point[]（AoS），而是：
// MemoryPool<decltype(Point::x)> xs;   // 连续 int，64B 对齐
// MemoryPool<decltype(Point::y)> ys;   // 连续 int，64B 对齐
```

不变式：

- 所有 pool 的 `size()` 相同；`v.size()` 等于任一 pool 的大小；
- 每个 pool 的 `data()` 至少 64 B 对齐（覆盖 AVX-512 的 64 B load 与 cache line）；
- 批量操作**按 pool 逐个走 SIMD 循环**；只有同字段的地址才是连续的，这是「架构带来
  缓存加速」的真正来源；
- `v[i]` 返回**构造出的 T**（从各 pool gather），是慢路径，文档/命名都要显式标注；
- `SIMDVector` 不满足「`T` 的地址连续」这一 ABI 假设；需要 AoS 时显式 `ToAos()`。

#### 3.1.2 字段枚举：复用现有反射，而不是另造一套

项目已有 `include/go2cpp/reflect/field.hpp`：

- `FieldDescriptor` 带 `name/type_id/offset/size`（`field.hpp:97`）；
- `FieldList<T>::Fields(count)` 是静态字段表（`field.hpp:187` 注释里的用法）；
- `GO2CPP_REFLECT_FIELD(Class, member)` 生成偏移与类型擦除的序列化回调（`field.hpp:205` 起）。

`SIMDVector<T>` 的第一版可以只依赖 `offset + size + type_id`：

```cpp
template <class T>
class SIMDVector {
  static constexpr std::size_t K = reflect::FieldCount<T>();
  // 运行期字段池表：每个字段一个 PoolBase*
  // PoolBase 只暴露 data()/size()/elem_size()，typed kernel 按 type_id 分派：
  //   kInt32 -> int32_t kernel；kInt64 -> int64_t；kDouble -> double
  std::array<PoolBase*, K> pools_;
};
```

局限（必须写清，否则实现会踩空）：

- C++17 没有编译期反射，`FieldList<T>::Fields()` 是运行期数组，**无法直接生成
  `std::tuple<MemoryPool<field_type>...>`**；要么给 `SIMDVector` 加一个用户特化的
  `FieldTypes<T> = std::tuple<int,int>`，要么接受「类型擦除 + 按 TypeId 分派」的间接层。
- 现有 `FieldOps` 是序列化回调（`field.hpp:73`），不是 typed getter；给 SIMD 用需要新增
  `void* (*field_ptr)(void*)` 或 `GO2CPP_SIMD_FIELD` 宏，**不要改现有宏的 ABI**。
- 只支持 `trivially_copyable` 的算术/枚举字段；`std::string`、指针、引用、嵌套结构体
  第一版一律拒绝（`static_assert`），否则 pool 的「连续」是假的。
- 字段顺序按 `FieldList` 声明顺序固定；结构体 padding 不进入 pool（这正是收益之一）。

#### 3.1.3 `MemoryPool<T>`：64 B 对齐、按 lane 补齐

```cpp
template <class T>
class MemoryPool {
 public:
  void Resize(std::size_t n) {
    const std::size_t aligned = RoundUp(n, kLanes);   // 例：int + AVX2 -> 8 的倍数
    if (aligned > capacity_) {
      void* p = nullptr;
      if (posix_memalign(&p, 64, aligned * sizeof(T)) != 0) throw std::bad_alloc();
      // 迁移旧数据（memcpy），释放旧块；pool 指针失效，迭代器失效
      ...
    }
    size_ = n;  // 逻辑大小；[n, aligned) 是尾部 padding，供 masked/标量收尾读
  }
  T* data() noexcept { return data_; }          // 64B 对齐
  std::size_t size() const noexcept { return size_; }
 private:
  static constexpr std::size_t kLanes = 64 / sizeof(T);  // 至少覆盖一条 cache line
  T* data_ = nullptr;
  std::size_t size_ = 0, capacity_ = 0;
};
```

分配与对齐规则：

- POSIX：`posix_memalign(&p, 64, bytes)`（或 C++17 `std::aligned_alloc`，但要求 size 是
  alignment 的整数倍，容易踩坑）；Windows：`_aligned_malloc/_aligned_free`；
- 对齐取 `max(64, 64)` 即可覆盖 SSE2/AVX2/AVX-512 的 aligned load；**不要**为了 64 B 对齐
  把每个元素补到 64 B（那是 8× 内存浪费）；对齐的是 pool 起点，不是元素跨度；
- `capacity` 按 1.5×/2× 增长；增长会让 `data()` 与迭代器失效，API 要标 `noexcept`/失效说明；
- 每个 pool 独立增长会让「同一 `v` 的多个 pool 指针」在不同时刻失效；`Resize` 必须先完成
  所有 pool 的扩容再改 `size()`，否则中途异常会破坏不变式；
- 64 B 对齐的代价：小 vector（N<16）会浪费半条到一条 line，**小对象不要用 SIMDVector**。

#### 3.1.4 批量操作：按 pool 走 SIMD，不构造 T

```cpp
// a + b -> c：每个字段池一个连续循环，尾部标量/掩码
void Add(const SIMDVector<Point>& a, const SIMDVector<Point>& b, SIMDVector<Point>* c) {
  AddI32(a.xs(), b.xs(), c->xs(), a.size());   // AVX2: 8 ints/iter
  AddI32(a.ys(), b.ys(), c->ys(), a.size());   // 同字段连续，cache line 100% 有用
}
// reduce：sum(x)+sum(y)，两个 pool 各自归约，最后合并
// map：f(x) 只触碰 x pool，y 完全不被拉进 cache
```

这就是「SoA 带来的缓存加速」的机制：**字段级操作只搬运该字段的字节**。AoS 下
`sum(x)` 仍会把 y 拉进 cache line（8 B 里只用 4 B），有效带宽减半；SoA 下 x pool 连续，
一条 64 B line 装 16 个 int，全部有用。

#### 3.1.5 `v[i]`：gather 慢路径（必须量化）

```cpp
Point operator[](std::size_t i) const { return Point{xs_[i], ys_[i]}; }  // 2 次随机 load
```

实测（`Point{x,y}`，1M 次随机下标，n=65536/2M）：

| 场景 | AoS `p[i]` | SoA `v[i]` | 倍率 |
|---|---:|---:|---:|
| 1.5 MB 工作集（L2/L3 边界） | 0.587 ns/次 | 0.848 ns/次 | **1.44× 慢** |
| 48 MB 工作集（>L3） | 3.328 ns/次 | 5.726 ns/次 | **1.72× 慢** |
| 8M 元素 cache miss/次 | 1.38 | 2.82 | **2.05×** |

原因：AoS 一次随机访问只碰 1 条 line；SoA 要碰 x、y 两条独立 line。批量路径（顺序）
则相反：SoA 每条 line 全用，AoS 半用。**这就是「默认 SoA + 显式慢路径」的全部理由**。

因此：

- `operator[]` 必须文档标注「gather，O(字段数) 次随机 load」；
- 提供 `FieldSpan<0>` / `field<0>()` 供批量循环，禁止在热循环里写 `for (i) v[i].x`；
- 需要「逐元素随机访问」的算法（图遍历、哈希索引、稀疏）不要用 `SIMDVector` 存主体数据，
  或者额外保留一份 AoS 索引/副本（内存换延迟）。

#### 3.1.6 迭代器语义：跨 pool 的 zipper

```cpp
class iterator {
 public:
  Point operator*() const { return (*owner_)[index_]; }   // gather：慢
  iterator& operator++() { ++index_; return *this; }
  bool operator!=(const iterator& o) const { return index_ != o.index_; }
 private:
  const SIMDVector* owner_;
  std::size_t index_;
};
```

- `begin()/end()` 是 **zip 语义**：同一个 `index_` 同时索引所有 pool；
- `operator*` 返回值（不是引用），因为 T 在内存里不存在；`operator->` 只能返回 proxy，
  且 proxy 的字段地址不稳定，**不要暴露 `&v[i].x`**；
- 批量算法不要用 `iterator`：用 `field<F>()` 拿 `FieldSpan`（`T* data, size`）+ `size()`；
- 两个 `SIMDVector` 做 `zip(a,b)` 时，若 size 不同按 `min` 截断并断言；
- 并行/线程安全：不同线程读同一 `SIMDVector` 安全（只读）；写要外部同步；
  `Resize` 与任何迭代器并发都是数据竞争。

#### 3.1.7 AoS→SoA 转换成本与盈亏平衡

转换一次的成本：

```text
C_conv ≈ (N * sizeof(T) + N * sum(sizeof(field))) / BW_conv
       = 2 * AoS_bytes / BW_conv          # 读旧 + 写新，忽略分配
```

以 8M 个 `Point`（AoS 64 MB）为例，按 10 GB/s 有效带宽：`C_conv ≈ 12.8 ms`。
若后续每个批量 pass 省 `Δ` ns/元素，则盈亏平衡 pass 数：

```text
P_break_even = C_conv / (N * Δ)
```

- field-sum：`Δ = 0.323 - 0.208 = 0.115 ns`（48 MB 实测），`P ≈ 12.8ms / 0.92ms ≈ 14` 次；
- add：SoA 标量 1.504 vs AoS 1.519（无收益），**只为 add 转 SoA 永远不划算**；
  但若批量 add 走 AVX2，1.5 MB 档（65536 个 Point，AoS 512 KB）`Δ = 0.537-0.203=0.334 ns`，0.5 MB 数据的
  `C_conv≈0.1 ms`，`P≈0.1/(65536*0.334ns=0.022ms)≈5` 次——**小数据、多次复用才划算**。

结论：**转换不是免费的；默认 SoA 只应存在于「从构造起就批量使用」的容器**，
不要给已有 AoS 数据偷偷加一层转换。

#### 3.1.8 什么时候不该 SoA

| 条件 | 原因 | 建议 |
|---|---|---|
| 元素少（N < 几百） | 64 B 对齐/padding 浪费，SIMD 尾部占比高 | 用 `std::vector<T>` |
| 单元素随机访问为主 | 2× cache miss（实测 1.44~2.05×） | 保留 AoS 或加索引副本 |
| 字段总是一起读写、且不做字段级过滤 | SoA 只增加流数量，不减少字节 | AoS 更简单 |
| 需要 `T*` 连续数组的 ABI/第三方库 | SoA 没有 `T[]` | `ToAos()` 边界转换 |
| 字段类型差异大 / 含字符串 | 每字段独立 pool 的收益被分配/间接层吃掉 | 只对数值字段 SoA |
| 写多读少且随机 | 写要碰多个 pool，cache miss 翻倍 | AoS 或分块 |

### 3.2 64 B 对齐、hot/cold 拆分、false sharing

**对齐。** `alignas(64)` 的收益是「一条 line 不跨边界」：AVX-512 的 64 B load 跨 line 会被
拆成两次；原子/锁变量跨 line 会有 split lock。代价是内存浪费与分配器复杂度。规则：

- 只对「热、批量、会被 SIMD 读」的缓冲做 64 B 对齐（`MemoryPool`、日志批量缓冲、
  网络 ring slot）；
- 不要给每个小对象加 `alignas(64)`；`std::vector<T>` 的默认 16 B 对齐对 AVX2 unaligned
  load 已经足够（本机 unaligned 与 aligned 在 L1 内几乎无差）；
- 需要跨平台时用 `std::hardware_destructive_interference_size`（libstdc++ 定义为 64，
  但 GCC 12 会给 `-Winterference-size` 警告；直接写 64 更稳）。

**hot/cold 拆分。** `LogRecord`（`include/go2cpp/logging/log.hpp:101`）把 5 个
`std::string`（logger/message/file/function/thread_name）和 timestamp/level/line 放在
同一个结构里；热路径只读 `level/timestamp/file_literal/line`，冷字段是 5 个 string 头
（32 B each）。拆成 `LogRecordHot`（≤64 B）+ `LogRecordCold*` 可让每条日志少碰 1~2 条 line；
但 `LogRecord` 是公开 API，拆分要加适配层，**收益需实测**（本条列为 P2）。
SSTable 对象同理：`bloom_/bloom_size_/index_/num_entries_` 是 Get 热字段，
`path_/owned buffer/延迟删除回调`是冷字段（`src/storage/sstable.hpp:160` 起）。

**false sharing。** 本项目已经做对了一处：kv 的 `Counters`
（`src/storage/kv.cpp:183`）按线程 TLS 分片，`struct alignas(64) Shard`，8 个 shard，
每 shard 18 个 `atomic<uint64_t>`（144 B，跨 3 条 line）。两个线程各写自己的 shard，
不会互相抢 line。仍可优化的是「每次 Get 一次 `fetch_add`」：高 QPS 下原子 RFO 本身是
成本，可改成线程局部累加、每 1024 次 flush 到 shard（统计延迟变大，需 API 说明）。
其它可能的 false sharing 点：Epoch 槽位（每线程一个槽，需确认是否 `alignas(64)`）、
日志 `BufferedSink` 的 `m_flush_count`（原子，低频）、连接统计。

### 3.3 分块（tiling/blocking）：让工作集落进 L1/L2 的定量方法

**方法**：先测「延迟/带宽 vs 工作集」曲线（1.1 的表），再令 tile 的工作集
`W_tile ≤ 0.75 × 目标层容量`，并保证 tile 内是**顺序**访问。

例 1：3 个 int32 数组的逐元素运算。L1 32 KB：

```text
W_tile = B * 3 * 4 B ≤ 0.75 * 32768  →  B ≤ 2048
```

即每次处理 2048 个元素（24 KB），剩下 8 KB 给别的流/栈。实测 n=8192 时
`Point` add 的 SIMD 约 2.7× 能成立，n=2M（48 MB）就掉到 1.1×——**分块就是把这个 2.65×
尽量保持住**。

例 2：SSTable 的 4 KB 数据块。`Options::block_size=4096`（`include/go2cpp/storage/kv.hpp:27`），
一块 64 条 line，正好落 L1；块内 40 条记录、顺序扫描平均 20 次比较。`sstable.hpp:4-7`
明确写了「4 KB 块内顺序扫描比 16 KB 块二分快：后者每次比较跳新 line，1e7 读 1915 ns
vs 4 KB 的 ~700 ns」。这是**用布局换 cache**的现成案例，不要再加「块内二分」。

例 3：MemTable 开放寻址。`memtable.cpp:14` 的 `kEntryEstimate=48` 注释：
「槽容量按 48 B/条估算（负载 ~0.7）。实测调成 32 B/条（负载 ~0.5）反而使 Get 慢 12%：
槽数组翻倍带来的 cache/TLB 压力盖过了少探测几次的收益」。8 MB memtable →
`8MB/48 ≈ 174k` 槽 → `NextPow2=262144` 槽 × 16 B = 4 MB > L2 1 MB；每次查找 1~2 条 line。
这说明**哈希表的 tiling 不是「块大小」，而是「槽数组能否进 L2」**；要降 miss 只能
降槽大小/负载或分片。

**测量口径**：`perf stat -e cache-misses,cache-references`（本机可用），
`perf c2c` 查 false sharing（需要 root/内核支持），`perf record -e LLC-load-misses`
（本机 WSL 不支持 LLC 事件，用 cache-misses 近似）。验收时同时给「工作集大小 +
cache-miss/元素 + ns/元素」，否则无法判断是算法还是缓存。

### 3.4 预取：`_mm_prefetch` 的距离与失效场景

```cpp
_mm_prefetch(reinterpret_cast<const char*>(next), _MM_HINT_T0);  // 进 L1
_mm_prefetch(ptr, _MM_HINT_T1);   // L2
_mm_prefetch(ptr, _MM_HINT_NTA);  // 非临时，污染最小
```

距离公式（按迭代次数）：

```text
D = ceil( t_latency_ns * f_GHz * bytes_per_iter / 64 )
```

- DRAM 延迟 ~100 ns、f=2.5 GHz、每迭代消费 1 条 line → `D ≈ 250` 次迭代；
- L3 延迟 ~15 ns → `D ≈ 37`；
- 实际从 `D/2` 开始试 4/8/16/32，**用 A/B 选**；太远会把有用数据挤出 L1，太近等于没预取。

硬件预取器：

- 对**顺序/固定步长、且在同一 4 KB 页内**的流有效；跨页会断；
- 对指针追逐、哈希、bloom、树遍历**无效**（本机 256 MB 随机追逐 202.6 ns，8 MB 7.6 ns，
  差 26×，其中含 TLB）；
- 对「每元素随机一行」的内核，软件 prefetch 也只能隐藏**已知地址**的延迟；bloom 的
  6 个 bit 地址可以先全部算出来再 prefetch（见下）。

本项目可落地点：

- `KV::Impl::Get` 的 SSTable 循环（`src/storage/kv.cpp:1027`）最多 4 张表：在进入循环前
  对每张表的 bloom 头/首字节做一次 `_mm_prefetch`，把 4 次串行 L3/DRAM miss 变成并行；
  预期负查询 3~10%，风险是「bloom 很小、全在 L1」时多几条 µop；
- `SSTable::Get` 的块内扫描（`sstable.cpp:600` 起）：预取下一个 64 B 的 offset 数组；
- bento `link.cpp:1296` 的 ring slot memcpy：预取目标 slot；
- **不要**给 32 B 的 trace id 解析加 prefetch（数据已经在寄存器/栈上）。

### 3.5 非临时存储（`_mm_stream_*`）的适用条件

```cpp
_mm_stream_si128(reinterpret_cast<__m128i*>(dst), v);   // SSE2，16B 对齐
_mm_stream_si256(reinterpret_cast<__m256i*>(dst), v);   // AVX2，32B 对齐
_mm_stream_si512(reinterpret_cast<__m512i*>(dst), v);   // AVX-512F，64B 对齐
_mm_sfence();                                            // 写完必须 fence
```

适用条件（缺一不可）：

1. 目标缓冲**只写不读**，且写完前不会被读；
2. 工作集 ≥ L3（否则绕过 cache 反而让下一次读变慢）；
3. 写入按完整 cache line 覆盖（否则 WC buffer 要读-改-写，更慢）；
4. 地址按指令要求对齐（16/32/64 B）；
5. 写完后有 `_mm_sfence()`，否则其它线程可能看不到顺序。

反例：1 KB 的 bento 帧拷贝、日志行、SSTable 块构建——都在 L1/L2，NT store 只会更慢。
正例候选：`FileTransfer` 的大块落盘、`media` 的大帧清零/填充、`SendBatch` 的大缓冲
（但发送缓冲通常要立刻被内核读，仍不建议）。

### 3.6 大页（THP/madvise）与 TLB

- 4 KB 页：512 条 dTLB 覆盖 2 MB；2 MB 大页：同样 512 条覆盖 1 GB；
- 本机随机 256 MB 指针追逐 202.6 ns/次，而 8 MB 只有 7.63 ns——**26× 差距里含 TLB miss
  与页表遍历**；顺序流有硬件预取 + 大页机会，随机流没有；
- THP 状态：`/sys/kernel/mm/transparent_hugepage/enabled` = `always [madvise] never`，
  `AnonHugePages: 0 kB`——默认不给你大页，必须显式 `madvise(MADV_HUGEPAGE)`；
- 用法：

```cpp
void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
madvise(p, bytes, MADV_HUGEPAGE);
// 验证：grep AnonHugePages /proc/<pid>/smaps，或 /proc/meminfo
```

- 代价：内存膨胀（2 MB 粒度）、khugepaged 后台延迟尖峰、碎片化、VM/容器可能不支持；
  Windows 大页需要 `SeLockMemoryPrivilege`，不能默认开；
- 本项目候选：`src/storage/arena.cpp` 的匿名 Arena（8 MB memtable 预算，可覆盖 4 个 2 MB
  大页）、`media` 的大帧缓冲、`bento` 的 ring（`kRxRingSlots=1024 × 2048 B = 2 MB`，
  正好 1 个大页）。**先测 TLB miss 再开**，不要全局 `always`。

---

## 4. 本项目可落地点清单（按 ROI 排序）

> 说明：收益是「该模块热路径」的预估，不是端到端；标「待测」的必须先做 A/B。
> 文件/函数是 2026-11-12 的 worktree 位置；在途改动见文首。

| # | 模块 | 现状（file:function / 事实） | 预期收益 | 风险 | ROI |
|---|---|---|---|---|---|
| 1 | `SIMDVector<T>` 抽象 | 无统一 SoA 容器；各模块各自 `vector<Struct>` | 批量字段操作 2.6~3.1×（原型实测）；架构级复用 | 反射限制、API 面大、`v[i]` 语义 | **高** |
| 2 | kv bloom 布局 | `sstable.cpp:565 MayContain`：全局位图，`h % nbits`（运行时除法），k=6 随机 bit；最多 4 表（`kv.hpp:37`） | 大库负查询 10~25%（bloom 路径），端到端 3~8% | FPR 必须不变；旧 SST 需重建/兼容；分块后 k 个 bit 的相关性 | **高**（需原型） |
| 3 | kv bloom 批量 prefetch | `kv.cpp:1027` 串行 4 张表，每表一次 bloom 头 | 负查询 3~10%，代码 <20 行 | 小 bloom 全在 L1 时无效；prefetch 越界安全但费 µop | **中高** |
| 4 | bento 分片拷贝 | `protocol.hpp:175/417`：`kMaxFramePayload=1300`、`kStreamFragmentBytes=1292`；发送 `channel.cpp:463` 一次 memcpy、接收 `channel.cpp:226` 一次、最后 `channel.cpp:236-241` 又整体 `vector` 拷贝 | 消除最后 1 次 1.3 KB 拷贝，分片路径 10~20%，端到端 1~3% | 缓冲所有权/生命周期；回调里再注入 | **中高** |
| 5 | bento RX ring | `link.hpp:668 kRxSlotBytes=2048`；`link.cpp:1296` 每包 memcpy 到 ring | 批量 recv 直接解析/切片，pps 5~10% | 对齐、跨包生命周期、零拷贝 API 复杂 | **中** |
| 6 | tools ParseInt | `strconv.hpp:483 ParseInt`；worktree 在途 `ParseBase10`（8/4 字节 SWAR） | 相对 `strtol` 已 3.38×；SIMD 16 位再 1.2~1.4×，端到端看调用频次 | 溢出/钳制/前导符号语义必须逐位一致 | **中** |
| 7 | kv SSTable 块 | `kv.hpp:27 block_size=4096`；`sstable.cpp:600` 块内顺序扫 40 条 | 预取下一 line/块 1~3% | 4 KB 已是最优；16 KB 二分是负优化（文件头注释） | **中** |
| 8 | kv Counters | `kv.cpp:183` TLS 8 shard + `alignas(64)`，已防 false sharing；每 Get 一次 `fetch_add` | 线程局部累加+批量 flush，1~3% 高 QPS | 统计延迟/快照一致性 | **中** |
| 9 | logging 格式缓冲 | `log.cpp:696 FormatTo` 512 B 栈 scratch；worktree 在途 `FormatToRaw`（`log.hpp:280`）已消除 9 次小 memmove（注释称曾占 53%） | 64 B 对齐 scratch 预计 <5%，**可能不值得** | 栈对齐收益被 memmove 的 unaligned 处理吃掉 | **低** |
| 10 | distributed trace hex | `trace.hpp:59 HexValue`；`TraceId::TryParse:184` 32 字符；`TryParseHeader:386` 约 70 字符/请求 | SIMD hex 解码 4~8× 内核；端到端 <1%（RPC 50 µs 时约 0.2~0.5 µs） | 非法字符/大小写/长度语义；收益依赖 trace 采样率 | **低~中** |
| 11 | kv 前缀比较 | `sstable.hpp:6-7` 明确「不做前缀压缩」；`format.hpp:375 CompareBytes`、`memtable.cpp:147 EqualBytes` 在途已 SSE2 | 已在做；只需测量/回归 | 不要为了「前缀」加压缩（短 key 上解码分支更贵） | **中**（维护） |
| 12 | json 字符串扫描 | `parser.hpp:312` 已 SSE2 16 B；短 key 12~14 B 正好一块 | AVX2 32 B 对长字符串 1.3~1.8×，短串无收益 | 32 B 跨块/尾部处理；项目 JSON 以短串为主 | **低** |
| 13 | websocket 掩码 | `websocket.cpp:181` SSE2 16 B XOR 1 KB 帧 | AVX2 32 B 理论 2× 内核；L1 bound，实际 <5% | 1 KB 在 L1，Memmove 级别；不值得 | **低** |
| 14 | WAL CRC32C | `wal.cpp:107` 已 SSE4.2 `_mm_crc32_u64`（串行依赖 3 cycle/8 B） | PCLMUL 折叠对大记录 2~4×；WAL 记录小，收益低 | 正确性/多项式；先测记录大小分布 | **低** |
| 15 | ChaCha20/Poly1305 | `crypto.cpp:671` 已 AVX2 8 路转置 | Zen 4 上 AVX-512 无宽度收益（双泵），不追 | 寄存器压力/频率 | **不做** |
| 16 | memtable 比较 | `memtable.cpp:147 EqualBytes` 在途 SSE2 | 16~32 B key 比较 1.5~2×（相对逐字节） | 需与 `memcmp` 逐位一致；短 key 的尾部 | **中** |

### 4.1 不建议做的事（负结果，省时间）

- **给 1 KB 帧加 AVX-512 拷贝**：`memcpy` 已是 AVX-512；帧在 L1，宽度不是瓶颈；
- **给 trace hex 加 gather**：32 字符在栈上，gather 只会更慢；
- **给日志格式化加 64 B 对齐**：`FormatToRaw` 已把 9 次 memmove 降到 1 次，剩余是对齐不敏感的
  一次 178 B 拷贝；
- **全局 THP `always`**：内存膨胀 + khugepaged 抖动，必须按 arena 粒度 `madvise`；
- **给 bloom 加 AVX-512 gather**：见 2.3 反例，line 数不变。

---

## 5. 原型：`SIMDVector<Point>` 最小 SoA 验证

### 5.1 假设与实现

- H1：批量字段操作，SoA 比 AoS 快，且 SIMD 能再叠一层；
- H2：单元素 `v[i]` 是 gather，SoA 比 AoS 慢；
- H3：布局收益随工作集增大而显现（cache/带宽拐点）。

实现（`important_docs/simd/prototype/simdvector_soa_bench_v2.cpp`）：

- `MemoryPool<int>`：`posix_memalign(64)`，`Resize` 按需扩容，`data()` 64 B 对齐；
- `SimdVectorPoint`：`xs_/ys_` 两个 pool，`operator[]` 返回 `Point{x,y}`，`iterator` 是 zipper；
- 批量 `AddScalar/AddSse2/AddAvx2/AddAvx512`：每个字段池独立循环；
- `SumXSoa/SumXAos` 与 AVX2 版本；`aos_gather/soa_gather` 用 1M 随机下标；
- 编译：`g++ -O3 -march=native -fno-tree-vectorize -std=c++17`（关闭自动向量化，
  保证「标量」基线是真标量；手写 intrinsics 不受影响）；
- 计时：每变体 3 次取最小 CPU 时间，跨 9 轮取中位；同时用 `perf stat` 采
  `instructions/cache-misses/cache-references`；
- 正确性：`soa_check` 用 n=10007（非 16 倍数，覆盖尾部）对拍 AoS/SSE2/AVX2/AVX-512，
  `mismatches=0`。

命令：

```bash
g++ -O3 -march=native -fno-tree-vectorize -std=c++17 \
    simdvector_soa_bench_v2.cpp -o soa_bench
taskset -c 2 ./soa_bench --n 65536 --rounds 9
taskset -c 2 ./soa_bench --n 2097152 --rounds 7
g++ -O2 -march=native -fno-tree-vectorize -std=c++17 soa_check.cpp -o soa_check
taskset -c 2 ./soa_check
```

### 5.2 A/B 结果（干净窗口，n=65536，9 轮）

工作集：AoS `a/b/c` 各 512 KB（总 1.5 MB），SoA 6 个 pool 各 256 KB（总 1.5 MB），
处于 L2(1 MB)/L3(32 MB) 边界；对齐检查 `align_x=0 align_y=0`（64 B 整除）。

| 变体 | ns/元素 | CV | 相对 AoS 标量 |
|---|---:|---:|---:|
| AoS 标量 add | 0.537 | 1.65% | 1.00× |
| SoA 标量 add | 0.576 | 1.00% | 0.93× |
| SoA SSE2 add (4 int) | 0.207 | 0.72% | 2.59× |
| SoA AVX2 add (8 int) | 0.203 | 3.67% | **2.65×** |
| SoA AVX-512 add (16 int) | 0.221 | 1.00% | 2.43× |
| AoS 标量 field-sum(x) | 0.203 | 0.78% | 1.00× |
| SoA 标量 field-sum(x) | 0.204 | 0.70% | 1.00× |
| AoS AVX2 field-sum（解交错） | 0.106 | 0.72% | 1.92× |
| SoA AVX2 field-sum | **0.066** | 0.88% | **3.08×** |
| AoS `p[i]` gather | 0.587 | 3.82% | 1.00× |
| SoA `v[i]` gather | 0.848 | 2.04% | **0.69×（慢 1.44×）** |

解读：

- **add 的 2.65× 是「SIMD + SoA」共同结果**：SoA 标量 0.576 与 AoS 标量 0.537 基本持平，
  说明这个操作在 1.5 MB 工作集下布局本身不赚；SIMD 把 9 条标量指令压到 ~1.3 条/元素，
  才是 2.65× 的来源。
- field-sum 的 3.08× 里，布局贡献 1.61×（SoA AVX2 0.066 vs AoS AVX2 0.106），
  SIMD 贡献 1.92×（AoS AVX2 vs AoS 标量）。
- AVX-512 在本机没有超过 AVX2（0.221 vs 0.203），与 Zen 4 双泵一致；**不要把 512 位
  当免费 2×**。

### 5.3 大工作集（n=2M，48 MB > L3，7 轮）

| 变体 | ns/元素 | CV | 说明 |
|---|---:|---:|---|
| AoS 标量 add | 1.519 | 5.73% | 1.00× |
| SoA 标量 add | 1.504 | 5.70% | 1.01× |
| SoA SSE2 add | 1.262 | 9.61% | 1.20× |
| SoA AVX2 add | 1.365 | 10.12% | 1.11× |
| SoA AVX-512 add | 1.382 | 9.90% | 1.10× |
| AoS field-sum | 0.323 | 6.56% | 1.00× |
| SoA field-sum | 0.208 | 3.33% | **1.55×** |
| SoA AVX2 field-sum | 0.066 | 3.01% | **4.90×** |
| AoS `p[i]` gather | 3.328 | 10.75% | 1.00× |
| SoA `v[i]` gather | 5.726 | 3.49% | **0.58×（慢 1.72×）** |

说明：这一档多数 CV>5%（并行 agent 的编译/测试干扰），**只能看中位方向，不作为验收**；
但本窗口与更早一次 7 轮窗口的中位接近（AoS add 1.657→1.519、SoA field-sum 0.215→0.208、
AoS gather 3.006→3.328、SoA gather 6.220→5.726），方向可信。关键结论：**工作集超过 L3 后，SIMD 宽度被带宽吃掉（add 只剩 1.1×），
而 SoA 的「少读一半字节」仍有 1.55×（field-sum）；gather 的 2 条随机 line 则稳定慢 1.7×。**

### 5.4 cache-miss 与指令数（`perf stat`，n=8M，3 轮）

数组：AoS 每个 64 MB（a/b/c 共 192 MB），SoA 每个 pool 32 MB（6 个共 192 MB）；
field-sum 只读 x（AoS 64 MB / SoA 32 MB），gather 1M 次随机访问（3 轮共 3.146M 次）。

| 操作 | cache-references | cache-misses | miss/查询 | instructions | 指令/元素 |
|---|---:|---:|---:|---:|---:|
| 仅初始化（none） | 24.90 M | 0.140 M | — | 303.87 M | — |
| AoS field-sum | 36.31 M | 0.250 M | — | 429.70 M | 5.00 |
| SoA field-sum | 20.07 M | 0.200 M | — | 429.70 M | 5.00 |
| SoA AVX2 field-sum | 26.13 M | 0.222 M | — | 335.33 M | **1.25** |
| AoS gather | 44.21 M | 4.476 M | **1.38** | 329.04 M | 8.00 |
| SoA gather | 56.99 M | 9.011 M | **2.82** | 329.04 M | 8.00 |

读法：

- field-sum 的 SoA 把 cache-references 从 36.3M 降到 20.1M（**少 45% 的 line 访问**），
  这是 1.55× 的来源；AVX2 把指令数从 5.0/元素降到 1.25/元素；
- gather 的 SoA 把 miss 从 1.38/次抬到 2.82/次（**2.05×**），与 1.72× 的耗时一致；
- 指令数相同（gather 都是 8.0/次），**差异全在 cache，不在指令**——这正是「布局 > 位宽」
  的证据；反之 field-sum 的 AVX2 是「指令数 4× 下降」，但只兑现 3.08×，被带宽/端口限制。

### 5.5 `v[i]` 与批量路径的耗时比（用户要求）

| 对比 | 数值 | 倍率 |
|---|---:|---:|
| SoA `v[i]`（0.848 ns/元素） vs SoA 标量 field-sum（0.204） | 4.16× 慢 | 单元素 gather vs 顺序字段 |
| SoA `v[i]`（0.848） vs AoS `p[i]`（0.587） | 1.44× 慢 | 2 条 line vs 1 条 |
| 大集 SoA `v[i]`（5.726） vs AoS `p[i]`（3.328） | 1.72× 慢 | cache miss 2.05× |

**API 结论**：`operator[]` 可以保留（语义完整），但必须：

1. 文档标注「gather 慢路径，O(字段数) 次随机 load」；
2. 热循环提供 `field<F>()`/`FieldSpan`，禁止 `for (i) v[i].x`；
3. 需要随机访问的算法，保留 AoS 副本或索引数组，不要强行 SoA。

### 5.6 失败/未完成实验（如实记录）

- **kv bloom 64 B 块布局**：做过一版原型，基线 FPR 1.163%（10 bits/key、k=6、4 表），
  块布局 FPR **19.0%**——原因是我把 6 个 bit 用同一个 LCG 在 512 位块内连续取，
  导致「6 个 bit 在环上相邻」，覆盖呈长 run，FPR 爆炸。修复方案是每 bit 用独立的
  9 位切片（`r >> (9*j)`），但修复版没来得及重跑，**因此本文不引用该原型的性能数字**。
  这是有价值的负结果：**块布局必须保持 k 个 bit 的独立性，否则 FPR 会坏 16 倍**。
- **bloom 的 mul-shift 替代 `%`**：`(u64(h)*nbits)>>32` 去掉除法，构建期从 2006 ms
  降到 652 ms（8M×4 表），但查询期没有稳定收益（CV 10~20%，噪声大于差异）；
  未达到「同窗口 CV<5%」的验收线，不作为落地依据。
- **`mmap` 大页**：本机 THP 为 `madvise` 且 `AnonHugePages=0`；未做 `MADV_HUGEPAGE`
  的 A/B，第 3.6 节只给方法和预期，不给数字。

---

## 6. 落地顺序与验收清单

### 6.1 顺序（先架构，后指令）

| 阶段 | 内容 | 验收 |
|---|---|---|
| P0 | `SIMDVector<T>` 接口与 `MemoryPool`（64 B、lane 补齐、zipper） | 单测：对齐、尾部、`v[i]` 逐位、AoS↔SoA 往返 |
| P0 | `Point`/`Vec3` 等数值类型的 SoA 批量 add/reduce | 本文 5.2 的 A/B 复现，CV<5% |
| P1 | kv bloom 64 B 块布局（FPR 对拍 + 旧 SST 兼容） | FPR 不高于基线 + 负查询 A/B ≥5% |
| P1 | kv bloom 批量 prefetch（4 表） | 负查询 A/B ≥3% |
| P1 | bento 分片最后拷贝消除 | 分片路径 A/B ≥10%，生命周期测试 |
| P2 | tools ParseInt/FormatInt SIMD | 10 万随机对拍 + 指令数 |
| P2 | trace hex SIMD | 非法字符/大小写对拍；端到端 A/B |
| P3 | logging/websocket/json 小内核 | 先证伪（<5% 就拒绝） |

### 6.2 每个优化项的验收模板

```bash
# 1) 正确性：逐位/边界/随机
taskset -c 2 ./unit_tests --gtest_filter='SimdVector*:Bloom*'
# 2) 性能：同窗口 5 轮中位 + CV<5%
for i in 1 2 3 4 5; do taskset -c 2 ./bench --variant A; taskset -c 2 ./bench --variant B; done
# 3) 指令数 / cache
perf stat -e instructions,cycles,cache-misses,cache-references taskset -c 2 ./bench --variant B
# 4) 汇编（可选）：热点函数指令数
objdump -d --no-show-raw-insn ./bench | awk '/<kernel>:/,/^$/'
```

拒绝条件（与项目性能标准一致）：

- 收益 <5% 且增加复杂度 → 拒绝；
- CV >5% → 先修基准（隔离负载/加大样本/用 CPU 时间），不许拿噪声当结论；
- 只快在微基准、端到端退化 → 拒绝；
- 正确性对拍不过（含尾部、溢出、非法字符）→ 拒绝。

### 6.3 跨平台注意

- MSVC 没有 `target_clones`/`target` 属性：用「多编译单元 + 运行时函数指针」或
  `/arch:AVX2` 分目标；项目已有 `include/go2cpp/platform/cpu_features.hpp` 的
  `CpuSupports()`（GCC `__builtin_cpu_supports` / MSVC CPUID+XGETBV），直接复用；
- ARM NEON：128 位、无 `movemask`（用 `vmaxvq`/`vshrn` 归约）、无 gather；
  `SIMDVector` 的标量回落必须逐位一致；
- AVX-512 只在 `avx512f+bw+vl` 同时可用时启用字节内核；只查 F 会 #UD。

---

## 7. 参考（URL）

- Intel Intrinsics Guide：<https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html>
- Intel 64 and IA-32 Architectures Optimization Reference Manual / SDM：
  <https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html>
- AMD Software Optimization Guides（Zen 4 双泵/512 位行为）：
  <https://www.amd.com/en/developer/resources/optimization-guides.html>
- Agner Fog，Instruction Tables / Microarchitecture：
  <https://www.agner.org/optimize/>
- uops.info（gather/512 位指令的 µop、吞吐、延迟）：<https://uops.info/>
- Ulrich Drepper，What Every Programmer Should Know About Memory：
  <https://people.freebsd.org/~lstewart/articles/cpumemory.pdf>
- simdjson（运行时 dispatch、SIMD 字符串扫描）：
  <https://github.com/simdjson/simdjson>，论文 <https://arxiv.org/abs/1902.08318>
- Google Highway（可移植 SIMD 抽象、foreach_target）：
  <https://github.com/google/highway>
- Linux THP 文档：<https://www.kernel.org/doc/html/latest/admin-guide/mm/transhuge.html>
- GCC 函数属性（`target_clones`）：
  <https://gcc.gnu.org/onlinedocs/gcc/Common-Function-Attributes.html>
- `perf c2c`（false sharing 定位）：<https://perf.wiki.kernel.org/index.php/Tutorial>

---

## 附录 A：本文用到的项目位置索引

| 主题 | 位置 |
|---|---|
| KV 读路径 | `src/storage/kv.cpp:989 KV::Impl::Get`，SSTable 循环 `:1027` |
| bloom 构建/探测 | `src/storage/sstable.cpp:293`（构建）、`:565 SSTable::MayContain` |
| SSTable 块/索引 | `src/storage/sstable.cpp:600 SSTable::Get`；`sstable.hpp:4-7` 设计说明 |
| memtable 槽/比较 | `src/storage/memtable.cpp:14 kEntryEstimate`、`:122 Lookup`、`:147 EqualBytes` |
| 哈希/比较/CRC | `src/storage/format.hpp:142 Hash32`、`:375 CompareBytes`、`:409 CRC32C` |
| kv 计数器 | `src/storage/kv.cpp:183 Counters`（TLS shard + `alignas(64)`） |
| 日志格式 | `src/logging/log.cpp:696 PatternFormatter::FormatTo`；`include/go2cpp/logging/log.hpp:101 LogRecord`、`:280 FormatToRaw`（在途） |
| 数字解析 | `include/go2cpp/tools/strconv.hpp:483 ParseInt`；worktree `detail::ParseBase10`（在途） |
| 帧/分片 | `include/go2cpp/bento/net/protocol.hpp:175/417`；`src/bento/net/channel.cpp:454-463`、`:203-241`；`src/bento/net/link.cpp:1296` |
| trace | `include/go2cpp/distributed/trace.hpp:59 HexValue`、`:184 TraceId::TryParse`、`:386 TryParseHeader` |
| 已有 SIMD | `json/parser.hpp:312`（SSE2）、`network/websocket.cpp:181`（SSE2 XOR）、`bento/net/crypto.cpp:671`（AVX2 ChaCha20）、`storage/wal.cpp:107`（SSE4.2 CRC32C）、`concurrency/sync.cpp:276`（`_mm_pause`） |
| CPU 能力 | `include/go2cpp/platform/cpu_features.hpp`（GCC/MSVC 统一入口） |
| 反射 | `include/go2cpp/reflect/field.hpp:73/97/187/205` |

## 附录 B：原型文件与复现

```text
important_docs/simd/prototype/
  simdvector_soa_bench_v2.cpp   # AoS/SoA × scalar/SSE2/AVX2/AVX-512 的 add/fieldsum/gather
  cache_probe.cpp               # 单操作 perf 计数（include 上面文件）
  soa_check.cpp                 # 10007 元素逐位对拍
  bw_probe_v2.cpp               # 缓存层次带宽/延迟
  run_soa.sh / run_cache.sh     # 绑核、5~9 轮、perf 采集
```

复现：

```bash
cd important_docs/simd/prototype
g++ -O3 -march=native -fno-tree-vectorize -std=c++17 simdvector_soa_bench_v2.cpp -o soa_bench
taskset -c 2 ./soa_bench --n 65536 --rounds 9
g++ -O2 -march=native -fno-tree-vectorize -std=c++17 soa_check.cpp -o soa_check
taskset -c 2 ./soa_check          # 期望 mismatches=0
```

> 最后更新：2026-11-12，基线 `af799de`。若行号/在途状态已变，以函数名为准。
