/**
 * @file sha256.hpp
 * @brief SHA-256 消息摘要（FIPS 180-4）的 C++ 实现，接口对齐 Go `crypto/sha256`。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 * @copyright BSD-3-Clause（算法按 FIPS 180-4 独立实现）
 *
 * @details 实现依据 FIPS 180-4（<https://doi.org/10.6028/NIST.FIPS.180-4>）：
 *   - 状态 8 个 `uint32`，取前 8 个素数平方根小数部分
 *     （`0x6a09e667` ... `0x5be0cd19`）；
 *   - 64 轮，轮常量 K 取前 64 个素数立方根小数部分（标准表）；
 *   - 消息扩展使用 σ0/σ1，压缩函数使用 Σ0/Σ1 与 Ch/Maj；
 *   - 输入与长度字段均为 **big-endian**；填充规则与 SHA-1 相同。
 *
 * ## 与 Go `crypto/sha256` 的对应关系
 * | Go | 本实现 |
 * |---|---|
 * | `sha256.New() hash.Hash` | `Sha256 h;` |
 * | `sha256.Sum256(data) [32]byte` | `Sha256::Digest(data)` |
 * | `h.Sum(nil)` | `h.Sum()` |
 * | `h.Size()` / `h.BlockSize()` | `kSize`(32) / `kBlockSize`(64) |
 *
 * @note 本类只实现 SHA-256（不含 SHA-224）；`Size()==BlockSize()` 的组合
 *       与 Go 的 `crypto/sha256` 一致（64 字节块）。
 * @note `Sum(ByteSpan)` 不改变状态，实现方式与 `Md5`/`Sha1` 相同。
 * @note 未实现 Go 的 `New()` 工厂、`New224()` 与二进制序列化接口。
 *
 * ## 模块定位
 *
 * 本文件（`include/go2cpp/hash/sha256.hpp`）定义 SHA-256 摘要器，是本模块
 * 推荐的默认安全摘要：新设计需要抗碰撞时优先用它（或 `Sha512`）。位于
 * `hash` 模块最底层，不依赖其它模块；当前仓库引用方只有 `tests/hash/`
 * （FIPS 向量 + 与 Python `hashlib.sha256` 对拍、压测），生产代码尚无调用方
 * —— 不排除将来作为内容寻址/ETag/协议握手的摘要实现接入。
 *
 * ## 本文件定义什么
 *
 * - `Sha256`：流式摘要器（`Hash` 子类），8 个 32 位链接变量 + 64 字节缓冲；
 * - `kSize`/`kBlockSize`：摘要 32 字节、块 64 字节，对应 Go 的 `Size`/`BlockSize`；
 * - `Sha256::Digest`：一次性入口（对应 Go `sha256.Sum256`）。
 *
 * ## 阅读建议
 *
 * 先看 `Write` 的三段式缓冲（补块 → 整块 → 存余），再读 `Transform` 的
 * 消息扩展与 64 轮压缩，最后看 `Finish` 的填充与比特长度。状态转化见
 * `docs/state-machines/Sha256.md`（同时覆盖 `Md5`/`Sha1`）。
 */
#pragma once

#include "go2cpp/hash/hash.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace go2cpp::hash {

/**
 * @brief SHA-256 摘要器（FIPS 180-4）。
 *
 * @details 压缩函数有两套实现，进程内按 CPUID 自动选择：
 *          - x86-64 且 CPU 支持 SHA 扩展（Intel Goldmont / AMD Zen 起）时走
 *            SHA-NI（`sha256rnds2` / `sha256msg1` / `sha256msg2`），按整块
 *            批量压缩，实测约 2.2~2.3 GB/s；
 *          - 其它平台或不支持 SHA-NI 时走标量实现（约 0.42~0.47 GB/s）。
 *          两条路径的输出逐字节一致（`tests/hash/` 对拍）。运行时检测用
 *          `__builtin_cpu_supports("sha")`，进程内只做一次；不引入新的链接
 *          依赖（仍是纯 C++ + 编译器自带 intrinsics）。
 *
 * ## 定位
 *
 * 本模块的默认安全摘要，供需要抗碰撞的调用方直接使用（一次性用 `Digest`，
 * 流式用 `Write`+`Sum`），也可作为 `Hash&` 擦除。生产调用方：
 * `logging/redact`（`key_id`，一次性摘要）与 `app/sha256_ni.hpp`（资源校验，
 * 薄转发到本类）。
 *
 * ## 状态机
 *
 * 与 `Md5`/`Sha1` 同构：对象常驻「吸收中」，`Sum()` 在副本上「收尾」，
 * 原对象状态不变。状态转化表见 `docs/state-machines/Sha256.md`。
 *
 * ## 不变量
 *
 * - `0 <= m_buffer_len < 64`，`m_buffer[0, m_buffer_len)` 是未满块的尾部输入；
 * - `m_length` 是历史 `Write` 字节数之和，与填充无关；
 * - `Sum()` 在副本上 `Finish`，不改变 `*this`，可重复调用。
 */
class Sha256 final : public Hash {
 public:
    /// 摘要长度（字节），对应 Go `sha256.Size`。
    static constexpr std::size_t kSize = 32;
    /// 内部块大小（字节），对应 Go `sha256.BlockSize`。
    static constexpr std::size_t kBlockSize = 64;

    /// 构造即为空输入状态（等价于 Go `sha256.New()`）。
    Sha256() noexcept { Reset(); }

    /// @brief 写入字节；返回实际字节数或负数错误。
    void Write(ByteSpan p) override;

    /// 不改变状态；`out.size()` 必须不小于 `kSize`。
    void Sum(ByteSpan out) const override;

    /// @brief 复位到初始状态。
    void Reset() override;

    /// @brief 返回大小。
    std::size_t Size() const override { return kSize; }
    /// @brief 返回哈希分组大小。
    std::size_t BlockSize() const override { return kBlockSize; }

    using Hash::Sum;
    using Hash::Write;

    /**
     * @brief 一次性计算 SHA-256（对应 Go `sha256.Sum256`）。
     *
     * @details 直接压缩整块 + 一次填充，不经过流式 `Write`/`Sum` 的对象拷贝，
     *          适合 `redact` 这类「短输入、高频调用」的场景。
     * @param data 输入字节视图（只读）。
     * @return 32 字节摘要。
     */
    static std::array<std::uint8_t, kSize> Digest(ByteSpan data);

    /**
     * @brief 批量一次性摘要：对 `inputs[0, count)` 逐条计算，写入 `out` 的连续槽位。
     *
     * @param inputs [in] 消息视图数组，每条只读；数组与指向的数据都必须覆盖本调用。
     *                `count == 0` 时允许为 `nullptr`。
     * @param count [in] 消息条数；0 表示空批，直接返回。
     * @param out [out] 输出缓冲，必须可写 `count * kSize` 字节；不得与任何输入重叠。
     *
     * @return 无返回值；第 i 条消息的 32 字节摘要写入 `out[i*kSize, (i+1)*kSize)`。
     *
     * ## 定位
     * 批量入口：短消息（≤1 块）高频调用场景（ETag / `key_id` / 去重）用它，
     * 一次调用摊掉 N 次外部函数调用与重复的填充缓冲初始化。与逐条调用
     * `Digest` 的输出逐字节一致（`tests/hash/` 对拍）。违约（`out` 为空、
     * 输入重叠）是未定义行为，本函数不做检查——与 `Digest` 的契约一致。
     *
     * ## 步骤
     * step1. 空批直接返回（允许 `inputs == nullptr`）；
     * step2. 逐条调用共用主体 `DigestBytes`，并预取后第 2 条消息的起始字节；
     * step3. 摘要按 `kSize` 步长写入 `out`。
     *
     * ## 并发/失败语义
     * - 无共享状态、无分配、`noexcept`；不同批可在不同线程并发调用；
     * - 失败模式下不做部分写入的位置保证（违约即 UB，不会抛异常）。
     */
    static void DigestMany(const ByteSpan* inputs, std::size_t count,
                           std::uint8_t* out) noexcept;

    /// @brief 当前进程是否启用 SHA-NI 硬件加速（CPUID 只探测一次）。
    /// @note 设置 `GO2CPP_HASH_DISABLE_SHA_NI` 环境变量可强制标量路径（测试用），
    ///       此时返回 false。
    static bool HardwareAccelerated() noexcept;

 private:
    void Transform(const std::uint8_t* block) noexcept;
    /// @brief 连续压缩 `blocks` 个块；硬件路径一次调用摊掉逐块调度开销。
    void TransformRange(const std::uint8_t* data, std::size_t blocks) noexcept;
    void Finish(std::uint8_t* out) noexcept;

    std::uint32_t m_state[8]{};  ///< A..H 八个链接变量；Reset 置初值、Transform 更新、Finish 输出
    std::uint64_t m_length{0};  ///< 已写入的总字节数；Write 累加、Reset 清零、Finish 换算成比特数。
    std::uint8_t m_buffer[kBlockSize]{};  ///< 未满 64 字节的尾部输入；Write 追加、Transform 消费、Reset 只清长度
    std::size_t m_buffer_len{0};  ///< m_buffer 中有效字节数（0..63）；Write 增加、Transform 后归零、Reset 清零
};

}  // namespace go2cpp::hash
