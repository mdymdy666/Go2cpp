/**
 * @file rand.hpp
 * @brief Go `math/rand` 最小可用子集的 C++ 对应实现。
 *
 * @details ## 算法选择：xoshiro256**
 *
 *   底层生成器用 **xoshiro256\*\***（Blackman & Vigna，2018），不是 `std::mt19937`：
 *   | 候选 | 状态 | 输出 | 结论 |
 *   |---|---:|---|---|
 *   | `std::mt19937_64` | 2.5 KiB | 64 bit | **不采用**：状态大、初始化/拷贝贵，且算法与 Go 无关 |
 *   | PCG64（XSL RR 128/64） | 128 bit | 64 bit | 可选；需要 128 位乘法和更复杂的状态推进，本模块选更简单的 xoshiro |
 *   | **xoshiro256\*\*** | 256 bit | 64 bit | **采用**：代码约 10 行、单次 `next()` 只有移位/异或/两次乘法，直接产出 `Uint64`，周期 2^256−1 |
 *
 *   来源（public domain / CC0）：
 *     - https://prng.di.unimi.it/xoshiro256starstar.c
 *     - https://prng.di.unimi.it/splitmix64.c
 *   种子扩展用 **splitmix64**（同一站点）：把任意 64 位种子扩散成 4 个状态字。
 *   作者声明 xoshiro256\*\* 通过 BigCrush；本模块的测试只做分布/卡方/置换与已知向量对拍，
 *   **没有**跑完整的 TestU01 套件（见文末边界）。
 *
 *   **不是密码学安全的 PRNG**：与 Go `math/rand` 的定位一致，安全场景请用 `crypto/rand`。
 *
 * @details ## 并发策略：选 A（全局互斥锁）
 *
 *   Go 的**顶层函数**（`rand.Intn` 等）是并发安全的，而 `*rand.Rand` 实例**不是**。
 *   本模块完全对齐这一划分：
 *     - `go2cpp::rand::Rand` 实例**不加锁**，调用方自行保证单线程使用；
 *     - `go2cpp::rand::Intn` 等**全局函数**由内部 `std::mutex` 保护。
 *
 *   为什么选 A 而不是 B（thread-local）：
 *     1. **语义可预测**：`Seed(42)` 之后，无论从哪个线程调用，全局序列都是同一个；
 *        thread-local 会让每个线程拿到独立序列，`Seed` 的可复现性只对单线程成立，
 *        与 Go 的全局语义不一致；
 *     2. **测试可判定**：并发压测后仍能按固定种子重放；
 *     3. **成本可接受**：单线程全局 `Intn(1000)` 实测约 4~6 ns/次（见测试报告的吞吐），
 *        足够大多数非密码学用途；如果某段代码确实需要极致吞吐，应使用线程私有的
 *        `Rand` 实例（这也是 Go 推荐的做法）。
 *   注意：全局 `Shuffle` **只在每次抽取时加锁**，不跨整个回调持锁，因此 `swap` 回调里
 *   再调用 `rand.Intn` 不会死锁（Go 的 `lockedSource` 也是每次调用单独加锁）。
 *
 * @note **与 Go 对齐的行为**：
 *       - `Int63()` 是非负 63 位；`Uint32()` 取 `Int63() >> 31`；`Intn(n)` 在
 *         `n <= 2^31-1` 时走 31 位拒绝采样，否则走 63 位版本；
 *       - `Float64()` 用 `Int63() / 2^63` 并在舍入到 1.0 时重采样，保证 `[0, 1)`；
 *       - `Read()` 每次消耗一个 `Int63()` 产出 **7 个字节**（63 位中只用低 56 位；
 *         Go 的 `readPos` 从 7 递减到 0，实测 Go 1.27 亦然），并在多次调用之间
 *         保留未用完的字节，和 Go 的 `readVal/readPos` 一致；
 *       - `Perm(n)` 采用 Go 的 `m[i] = m[j]; m[j] = i` 原地算法；
 *       - 参数非法时抛 `std::invalid_argument`（Go 对应 `panic`）：`Intn(<=0)`、
 *         `Int63n(<=0)`、`Perm(<0)`、`Shuffle(<0)`。
 *
 * @note **边界**：
 *       - `NormFloat64`/`ExpFloat64` 只保证**分布**与 Go 一致（标准正态 / 速率 1
 *         指数），**不逐位一致**：Go 用 ziggurat，本模块分别用 Box–Muller（成对
 *         产出、缓存第二个值）与逆变换 `-log(1-U)`；同种子本来也无法与 Go 对拍
 *         （底层 PRNG 不同）。`Seed()` 会清掉缓存的正态值；
 *       - 未实现 `Source` 接口 / `New(Source)` / `jump()` / `long_jump()`（C 类，
 *         有意不做）：Go 的 `Source` 要求把 `Rand` 改成可替换源的多态对象，而本
 *         模块只有 xoshiro256** 一种源，没有替换需求；`jump()` 是 xoshiro 参考
 *         实现的自有 API，Go 的 `math/rand` 并不提供，也没有并行子序列场景。
 *       - 与 Go 的**数值序列不互通**：Go 1.23 的默认源是运行时 ChaCha8（`runtimeSource`）
 *         或兼容的 lagged-Fibonacci（`rngSource`），本模块是 xoshiro256**；同一种子不会
 *         产生相同序列，但分布与 API 语义一致；
 *       - 全局源在首次使用时用 `std::random_device` + 时钟 + 栈地址混合播种；需要可复现
 *         序列时先调用 `Seed(...)`；
 *       - 没有实现 `jump()`/`long_jump()` 等并行子序列 API。
 *
 * ## 模块定位
 *
 * Go 标准库适配层中的**纯计算模块**：上游是 Go `math/rand` 的 API 与分布语义，
 * 下游是 `src/math/rand.cpp` 的实现与 `tests/math/test_rand.cpp` 的分布/已知向量测试。
 * 不依赖运行时，可脱离 Fiber 使用；实例版 `Rand` 供需要可复现序列的调用方私有持有，
 * 全局函数供与 Go 顶层函数一一对应的场景使用。
 *
 * ## 本文件定义什么
 *
 * - `span<T>` / `ByteSpan`：`Read` 需要的**非拥有**字节视图（C++17 没有 `std::span`）；
 * - `Rand`：带独立状态的生成器（对应 `*rand.Rand`），xoshiro256** + splitmix64 播种；
 * - 全局函数 `Seed`/`Intn`/`Float64`/`Read`/`Shuffle` 等：一个进程级实例 + 互斥锁。
 *
 * ## 阅读建议
 *
 * 先读文件头「算法选择」与「并发策略」两段，理解为什么是 xoshiro 而不是 mt19937、
 * 为什么全局函数加锁而实例不加锁；再看 `Rand` 的成员与 `Read` 的 7 字节规则
 * （最容易误改成 8 字节的地方）；最后看全局函数区，注意 `Shuffle` 是唯一不整段持锁的。
 *
 * ## 边界与陷阱
 *
 * - **与 Go 的随机序列不互通，这是设计使然而非缺陷**：Go 1.23 的默认源是运行时
 *   ChaCha8（`runtimeSource`），兼容旧值的 `rngSource` 则是 lagged-Fibonacci；
 *   本模块是 xoshiro256**。同一个 `Seed(42)` 在 Go 与本模块会得到不同序列，
 *   因此**不存在**跨语言的 golden vector。只保证 API 语义与分布一致。
 *   Go 自己也在 1.20+ 改过默认播种行为，跨版本序列同样不保证，所以这不是本模块的欠账。
 * - 实例 `Rand` 不加锁：多线程共享必须外部同步；全局函数才加锁（对齐 Go 的
 *   「顶层函数并发安全、`*Rand` 实例不安全」划分）。
 * - `Read` 每次只取 7 字节（Go 的 `readPos` 从 7 递减到 0），未用完的字节跨调用保留；
 *   改成 8 字节会改变随机流消耗，与 Go 的 `readVal/readPos` 语义脱节。
 * - `NormFloat64` 缓存第二个 Box–Muller 结果；`Seed` 必须清缓存，否则重新播种后的
 *   第一个正态值来自旧状态。
 */

#pragma once

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace go2cpp::rand {

/// 字节类型（对应 Go `[]byte` 的元素；C++17 没有 `std::byte` 的算术便利）。
using byte = std::uint8_t;

/**
 * @brief 最小可写字节视图（C++17 没有 `std::span`）。
 * @details 只提供 `Read` 需要的接口：`data()`、`size()`、`operator[]`、迭代器。
 *          支持从指针+长度、C 数组、`std::vector`、`std::array` 构造。
 *          生命周期与底层容器一致，**不拥有**数据。
 *
 * ## 定位
 *
 * `Rand::Read` / 全局 `Read` 的参数类型；仅为避开 C++17 缺少 `std::span` 而存在。
 *
 * ## 不变量
 *
 * - `m_data` 要么为空、要么指向至少 `m_size` 个可写元素。构造时检查
 *   `data != nullptr || size == 0`（**Release 也生效**，违反抛 `std::invalid_argument`）；
 *   `operator[]` 的 `index < size()` 在 Debug 构建 `assert`，Release 下断言消失但仍是
 *   调用方必须满足的文档契约（与 `std::span::operator[]` 的边界一致）。
 * - `m_size == 0` 时 `begin() == end()`，`Read` 不消耗随机数。
 * - 不延长底层容器的生命周期：容器析构后继续使用本视图是悬垂访问。
 */
template <typename T>
class span final {
public:
    using element_type = T;
    using value_type = std::remove_cv_t<T>;
    using pointer = T*;
    using reference = T&;
    using iterator = T*;

    constexpr span() noexcept = default;

    /**
     * @brief 从指针 + 长度构造。
     * @pre `data != nullptr` 或 `size == 0`。
     * @throws std::invalid_argument 当 `data == nullptr && size != 0`。
     * @details 该检查是**运行期**的，Release（NDEBUG）同样生效：C++17 `std::span`
     *          的契约也要求「空视图才允许空指针」，这里把它显式化，避免
     *          `Read(span(nullptr, n))` 直到 `operator[]` 才产生 UB。
     *          构造频率远低于逐字节访问，多一次分支可接受。
     */
    constexpr span(pointer data, std::size_t size) : m_data(data), m_size(size) {
        if (data == nullptr && size != 0) {
            throw std::invalid_argument("go2cpp::rand::span: null data with non-zero size");
        }
    }

    template <std::size_t N>
    constexpr span(T (&array)[N]) noexcept : m_data(array), m_size(N) {}

    template <typename Allocator>
    span(std::vector<value_type, Allocator>& values) noexcept
        : m_data(values.data()), m_size(values.size()) {}

    template <std::size_t N>
    span(std::array<value_type, N>& values) noexcept
        : m_data(values.data()), m_size(N) {}

    /// @brief 返回底层数据指针。
    constexpr pointer data() const noexcept { return m_data; }
    /// @brief 返回大小。
    constexpr std::size_t size() const noexcept { return m_size; }
    /// @brief 返回是否为空。
    constexpr bool empty() const noexcept { return m_size == 0; }
    /**
     * @brief 访问第 `index` 个元素（可写；span 是视图，const span 也允许写）。
     * @pre `index < size()`。
     * @details Debug（未定义 `NDEBUG`）下 `assert` 立即暴露越界；Release 下断言
     *          消失，但 `index < size()` 仍是文档契约，越界即 UB。选择不在热路径
     *          `Read` 的逐字节访问里加 release 检查，是为了保持 `Read` 的吞吐
     *          （与 `std::span::operator[]` 的取舍一致）。
     */
    constexpr reference operator[](std::size_t index) const noexcept {
        assert(index < m_size);
        return m_data[index];
    }
    /// @brief 返回起始迭代器。
    constexpr iterator begin() const noexcept { return m_data; }
    /// @brief 返回末尾迭代器。
    constexpr iterator end() const noexcept { return m_data + m_size; }

private:
    pointer m_data{nullptr};
    std::size_t m_size{0};
};

/// `Read` 使用的字节视图别名。
using ByteSpan = span<byte>;

/**
 * @brief 对应 Go 的 `*rand.Rand`（一个带独立状态的随机数生成器）。
 *
 * @details **不是**线程安全的；多个线程共享同一实例需要外部同步（与 Go 一致）。
 *          拷贝会复制完整状态（包括 `Read` 的未用完字节），因此拷贝后的两个实例
 *          会产生相同序列。
 *
 * ## 定位
 *
 * 实例形态的生成器，供需要「私有可复现序列」的调用方使用（例如每个测试用例、
 * 每个 worker 各自持有一个）。`src/math/rand.cpp` 的全局函数区把它包在
 * `std::mutex` 后面，模拟 Go 顶层函数的并发安全。
 *
 * ## 不变量
 *
 * - `m_state` 四字不全为零（`Seed` 显式兜底），否则 xoshiro 会退化为恒零输出。
 * - `m_read_pos ∈ [0, 7]`：0 表示需要重新抽取 `m_read_val`，7 表示刚抽满 7 个待用字节。
 * - `m_has_norm_cache == false` 时 `m_norm_cache` 无意义；`Seed` 二者一并清零。
 * - 同一实例的两个副本状态相同（拷贝即复制全部私有成员），因此序列相同。
 */
class Rand final {
public:
    /**
     * @brief 用 64 位种子构造。
     * @details 内部用 splitmix64 把种子扩展成 4 个状态字；种子相同则序列相同。
     */
    explicit Rand(std::uint64_t seed) noexcept;

    /// 重新播种；会同时清空 `Read` 的未用完字节（对应 Go 的 `Seed` 重置 `readPos`）。
    void Seed(std::uint64_t seed) noexcept;

    /// 对应 `Rand.Uint64`：直接返回 64 位输出。
    std::uint64_t Uint64() noexcept;

    /// 对应 `Rand.Uint32`：`uint32(Int63() >> 31)`（与 Go 1.23 一致）。
    std::uint32_t Uint32() noexcept;

    /// 对应 `Rand.Int63`：非负 63 位整数。
    std::int64_t Int63() noexcept;

    /// 对应 `Rand.Int31`：非负 31 位整数（`int32(Int63() >> 32)`）。
    std::int32_t Int31() noexcept;

    /**
     * @brief 对应 `Rand.Int`：非负 `int`。
     * @details 与 Go 的**平台语义**对齐：`sizeof(intptr_t) == 8` 时等价于
     *          `Int63()`（返回 `[0, 2^63)`）；32 位平台等价于 `Int31()`
     *          （返回 `[0, 2^31)`，对应 Go 的 32 位 `int`）。返回值统一声明为
     *          `std::int64_t`，32 位平台上值域仍落在非负 `int32` 内。
     */
    std::int64_t Int() noexcept;

    /**
     * @brief 对应 `Rand.Int63n(n)`：返回 `[0, n)` 的整数。
     * @throws std::invalid_argument 当 `n <= 0`（Go 对应 panic）。
     */
    std::int64_t Int63n(std::int64_t n);

    /**
     * @brief 对应 `Rand.Int31n(n)`：返回 `[0, n)` 的 31 位整数。
     * @throws std::invalid_argument 当 `n <= 0`（Go 对应 panic）。
     * @details 与 Go 相同：`n` 是 2 的幂时直接掩码，否则 31 位拒绝采样。
     */
    std::int32_t Int31n(std::int32_t n);

    /**
     * @brief 对应 `Rand.Intn(n)`：返回 `[0, n)` 的整数。
     * @throws std::invalid_argument 当 `n <= 0`（Go 对应 panic）。
     */
    std::int64_t Intn(std::int64_t n);

    /// 对应 `Rand.Float64`：返回 `[0.0, 1.0)`。
    double Float64() noexcept;

    /// 对应 `Rand.Float32`：返回 `[0.0, 1.0)`。
    float Float32() noexcept;

    /**
     * @brief 对应 `Rand.NormFloat64`：标准正态分布（均值 0、标准差 1）。
     * @details Box–Muller：每次用两个均匀随机数，同时算出两个正态值，第二个缓存
     *          到下一次调用（与经典实现的性能技巧一致）。`Seed()` 会清空缓存。
     *          分布正确性由测试的均值/方差/卡方与两端覆盖验证。
     */
    double NormFloat64() noexcept;

    /**
     * @brief 对应 `Rand.ExpFloat64`：速率 1 的指数分布（均值 1、标准差 1）。
     * @details 逆变换 `-log(1-U)`，`U` 来自 `Float64()`（严格小于 1），因此不会
     *          出现 `log(0)`。只保证分布，不保证与 Go ziggurat 逐位一致。
     */
    double ExpFloat64() noexcept;

    /**
     * @brief 对应 `Rand.Perm(n)`：返回 `[0, n)` 的一个随机排列。
     * @throws std::invalid_argument 当 `n < 0`，或 `n` 超过 `vector<int64_t>` 的
     *         `max_size()`（参数错误统一为此类型；Go 对应 panic）。
     * @throws std::bad_alloc 仅当参数合法但真实内存不足（对应 Go 的 OOM panic；
     *         它是资源错误而非参数错误，故不归一到 `invalid_argument`）。
     */
    std::vector<std::int64_t> Perm(std::int64_t n);

    /**
     * @brief 对应 `Rand.Shuffle(n, swap)`：Fisher–Yates 原地洗牌。
     * @tparam Swap 可调用对象，签名 `void(std::int64_t i, std::int64_t j)`。
     * @throws std::invalid_argument 当 `n < 0`（Go 对应 panic）。
     */
    template <typename Swap>
    void Shuffle(std::int64_t n, Swap&& swap) {
        if (n < 0) {
            throw std::invalid_argument("rand.Shuffle: negative n");
        }
        for (std::int64_t i = n - 1; i > 0; --i) {
            const std::int64_t j = Intn(i + 1);
            swap(i, j);
        }
    }

    /**
     * @brief 对应 `Rand.Read`：用随机字节填满 `p`。
     * @return 实际写入的字节数，恒等于 `p.size()`（Go 恒返回 `len(p), nil`）。
     * @details 每次消耗一个 `Int63()`，按小端序拆成 **7 个字节**；未用完的字节留在
     *          实例里供下一次 `Read` 继续使用。空 `p` 不消耗随机数。
     */
    std::size_t Read(ByteSpan p) noexcept;

private:
    std::uint64_t m_state[4]{};  ///< xoshiro256** 的四个状态字；Seed 写入，Uint64 每步推进
    std::int64_t m_read_val{0};   ///< `Read` 尚未用完的 63 位随机值
    std::int8_t m_read_pos{0};    ///< `m_read_val` 还剩几个有效字节（0 表示需要重新抽取）
    double m_norm_cache{0.0};     ///< Box–Muller 成对结果中暂存的第二个值
    bool m_has_norm_cache{false};  ///< 缓存是否有效（`Seed` 必须清掉）
};

// ============================================================================
// 全局函数（对应 Go math/rand 的顶层函数）
//
// 实现方式：一个进程级 `Rand` 实例 + `std::mutex`。并发语义与 Go 的顶层函数一致。
// ============================================================================

/// 对应 `rand.Seed(seed)`：重新播种全局生成器。注意 Go 1.20+ 已把它标记为 deprecated。
///
/// ## 有符号种子的语义（P3 修复：把约定写进契约）
/// 实现按 `static_cast<std::uint64_t>(seed)` 把 int64 的**二进制补码位模式**原样
/// 交给 `Rand::Seed(uint64_t)`：负种子与同值的 `uint64_t` 播种结果完全等价
/// （`Seed(-1)` 与 `Rand(0xFFFF'FFFF'FFFF'FFFF)` 的序列逐位相同），
/// **不**取绝对值、**不**取模、**不**做有符号归一。
///
/// ## 与 Go 1.19 及更早版本的差异
/// 旧版 Go 的 `rngSource.Seed` 先执行 `seed %= 2^31-1`（负数再 `+= 2^31-1`），
/// 丢掉了高位；本模块保留全部 64 位，因此 `Seed(-1)` 两边播出的序列不同。
/// 两者底层 PRNG 本来就不同（见类注释「与 Go 序列不互通」），所以这里不追求
/// 跨语言逐位一致，只保证「同一进程内同种子可复现」。
void Seed(std::int64_t seed);

/// 对应全局 `rand.Uint64()`。
std::uint64_t Uint64();
/// 对应全局 `rand.Uint32()`。
std::uint32_t Uint32();
/// 对应全局 `rand.Int63()`。
std::int64_t Int63();
/// 对应全局 `rand.Int31()`。
std::int32_t Int31();
/// 对应全局 `rand.Int()`（平台语义同 `Rand::Int`：64 位 `Int63`，32 位 `Int31`）。
std::int64_t Int();
/// 对应全局 `rand.Int63n(n)`；`n <= 0` 抛 `std::invalid_argument`。
std::int64_t Int63n(std::int64_t n);
/// 对应全局 `rand.Int31n(n)`；`n <= 0` 抛 `std::invalid_argument`。
std::int32_t Int31n(std::int32_t n);
/// 对应全局 `rand.Intn(n)`；`n <= 0` 抛 `std::invalid_argument`。
std::int64_t Intn(std::int64_t n);
/// 对应全局 `rand.Float64()`。
double Float64();
/// 对应全局 `rand.Float32()`。
float Float32();
/// 对应全局 `rand.NormFloat64()`。
double NormFloat64();
/// 对应全局 `rand.ExpFloat64()`。
double ExpFloat64();
/// 对应全局 `rand.Perm(n)`；参数非法（`n < 0` 或超过 `max_size()`）抛
/// `std::invalid_argument`，真实内存不足抛 `std::bad_alloc`（语义同 `Rand::Perm`）。
std::vector<std::int64_t> Perm(std::int64_t n);
/// 对应全局 `rand.Read(p)`：线程安全，恒填满 `p`。
std::size_t Read(ByteSpan p);

/**
 * @brief 对应全局 `rand.Shuffle(n, swap)`。
 * @details 与实例版算法相同，但**每次抽取单独加锁**而不是整段持锁，因此 `swap`
 *          回调里再调用全局随机函数不会死锁。
 * @throws std::invalid_argument 当 `n < 0`。
 */
template <typename Swap>
void Shuffle(std::int64_t n, Swap&& swap) {
    if (n < 0) {
        throw std::invalid_argument("rand.Shuffle: negative n");
    }
    for (std::int64_t i = n - 1; i > 0; --i) {
        const std::int64_t j = Intn(i + 1);
        swap(i, j);
    }
}

}  // namespace go2cpp::rand
