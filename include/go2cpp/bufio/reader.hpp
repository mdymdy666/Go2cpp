/**
 * @file reader.hpp
 * @brief `bufio::Reader` —— 给任意 Reader 加一层缓冲区（对应 Go 的 `bufio.Reader`）。
 *
 * @details **它解决的问题**：底层 Reader 每次 `Read` 都要一次系统调用
 *   （或一次网络往返）。逐行/逐字节解析时，N 次小读 = N 次昂贵调用。
 *   `bufio::Reader` 把「填充缓冲」与「交付调用方」解耦：一次底层读最多
 *   撑满 `size` 字节，之后 `ReadByte`/`Peek`/`ReadLine` 都只动内存。
 *
 *   ## 底层 Reader 的契约（模板参数 `ReaderT`）
 *
 *   `ReaderT` 必须提供：
 *   @code
 *   streams::ReadResult Read(char* buffer, std::size_t size);
 *   @endcode
 *   其中 `streams::ReadResult` 含 `count`（实际读到的字节数）与
 *   `error`（`ErrorPtr`，可为空）。这与项目 `streams::Reader` 接口、
 *   `bufio::Reader` 自身、以及测试里的桩类型都兼容，因此可以任意嵌套。
 *   **允许 `count > 0` 同时带错误**（Go 的 `io.Reader` 契约），错误会被
 *   记住并在缓冲耗尽后交付。
 *
 *   ## 与 Go 对齐的语义
 *
 *   - `Read(p)`：**最多触发一次底层读**（缓冲为空时）。`n` 可能小于
 *     `p.size()`——这正是 Go `bufio.Reader.Read` 的契约；要「读满」请循环
 *     或自行用 `Peek`/`Buffered` 组合。缓冲为空且 `p.size() >= Size()`
 *     时直接读进 `p`，省掉一次内存拷贝（Go 的快路径）。
 *   - `Peek(n)`：**零拷贝**返回指向内部缓冲的 `ByteSpan`，不消耗数据；
 *     `n > Size()` → `ErrBufferFull`（**这里不预读**，见下）。
 *   - `ReadLine()`：去掉行尾 `\n`，同时去掉 `\r`（CRLF）；末行无换行符
 *     时正常返回该行。**行长超过缓冲区容量 → `ErrTooLong`**，返回前
 *     丢弃该行剩余字节直到行终止符，流恢复到下一行起点（见下）。
 *   - `ReadString(delim)`：包含分隔符；可跨多次填充无限累积（Go 同）。
 *   - EOF 是**粘性**的：一旦底层返回 EOF，后续操作直接返回 EOF，
 *     可通过 `Err()` 查看。
 *
 *   ## 有意保留的差异（都写了理由，不是遗漏）
 *
 *   1. `Peek(n > Size())` 直接报错、**不预读**。Go 会先把缓冲填满再报
 *      `ErrBufferFull` 并返回已有数据；本实现返回纯错误。原因是
 *      `Result<ByteSpan>` 的失败态默认不带值——需要「部分数据 + 错误」的
 *      调用方本来就是少数，而"先把源读掉一截再报错"更难排查。
 *   2. `ReadLine()` 超长行返回 `ErrTooLong`。Go 的 `ReadLine` 通过
 *      `isPrefix=true` 把长行拆成多段返回（只有 `Scanner` 才用
 *      `ErrTooLong`）。本项目的接口签名 `Result<std::string>` 没有
 *      `isPrefix` 位置，按任务要求统一成错误；**超长行的剩余字节会被
 *      丢弃到行终止符（或 EOF），Reader 从下一行继续**——宁可丢一行，
 *      也不把流留在半行位置。需要保留任意长行内容请用无界的
 *      `ReadString('\n')`。
 *   3. 连续 100 次「0 字节且无错误」的底层读 → `streams::IoErrNoProgress`，
 *      与项目 `streams` 模块的防挂死策略一致（Go 的 `bufio` 会无限循环）。
 *
 * ## 模块定位
 *
 * `bufio` 的核心：把「每次都要系统调用/网络往返」的底层读，变成「一次读一大块、
 * 之后只动内存」的缓冲读。上游是任意满足 `Read(char*, size_t)` 契约的类型
 * （`streams::Reader` 家族、`os::File`、`bufio::Reader` 自身、测试桩），下游是
 * `bufio::Scanner` 与所有逐行/逐字节/逐 rune 的协议解析。
 *
 * ## 本文件定义什么
 *
 * - `Rune`/`RuneError`：UTF-8 码位与替换码位（U+FFFD）；
 * - `ReadRuneResult`：`ReadRune` 的 `(rune, size, error)` 三件套；
 * - `detail::DecodeUtf8`：header-only 的 UTF-8 解码器（供 `ReadRune` 使用）；
 * - `Reader<ReaderT>`：本模块最重要的类型，见其类注释。
 *
 * ## 阅读建议
 *
 * 1. 先读类的「不变量」与 `docs/state-machines/Reader.md`：游标与 Unread 子状态
 *    是所有难缠 bug 的来源；
 * 2. 再看 `Read` 的快慢路径与 `fill()` 的压缩逻辑；
 * 3. 最后看 `ReadLine`/`ReadSlice`/`Peek` 在「超长」「缓冲满」「EOF」三种边界下
 *    各自的返回形态（它们故意不一致）。
 */
#pragma once

#include "go2cpp/bufio/buffer_pool.hpp"
#include "go2cpp/bufio/byte_span.hpp"
#include "go2cpp/bufio/errors.hpp"
#include "go2cpp/bufio/limits.hpp"
#include "go2cpp/bufio/result.hpp"
#include "go2cpp/streams.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace go2cpp::bufio {

/// Unicode 码位（对应 Go 的 `rune` = `int32`）。
using Rune = std::int32_t;

/// 非法 UTF-8 字节的替换码位（对应 Go `utf8.RuneError` = U+FFFD）。
inline constexpr Rune RuneError = 0xFFFD;

/// `Reader::ReadRune` 的返回值（对应 Go 的 `(rune, size, error)`）。
struct ReadRuneResult final {
    /// 解出的码位；错误时为 0。
    Rune rune{0};
    /// 消耗的字节数（非法/截断序列也返回 1，与 Go `utf8.DecodeRune` 一致）。
    int size{0};
    /// 出错时的错误（EOF 等）；成功为空。
    ErrorPtr error;

    /// 成功即 true（与 Go 的 `err == nil` 对应）。
    bool ok() const noexcept { return error == nullptr; }
    /// @brief 是否有效（可用于 if 判断）。
    explicit operator bool() const noexcept { return ok(); }
};

namespace detail {

/**
 * @brief 从 `[data, data + available)` 解码一个 UTF-8 rune。
 * @param out 成功/替换时写入码位。
 * @return 消耗的字节数（1..4）。非法或截断序列返回 U+FFFD + 1，与 Go
 *         `utf8.DecodeRune` 的约定一致。
 */
inline int DecodeUtf8(const std::uint8_t* data, std::size_t available,
                      Rune* out) noexcept {
    if (available == 0) {
        return 1;
    }
    const std::uint8_t first = data[0];
    if (first < 0x80) {
        *out = static_cast<Rune>(first);
        return 1;
    }
    std::size_t need = 0;
    std::uint32_t code = 0;
    std::uint32_t minimum = 0;
    if ((first & 0xE0u) == 0xC0u) {
        need = 2;
        code = first & 0x1Fu;
        minimum = 0x80u;
    } else if ((first & 0xF0u) == 0xE0u) {
        need = 3;
        code = first & 0x0Fu;
        minimum = 0x800u;
    } else if ((first & 0xF8u) == 0xF0u) {
        need = 4;
        code = first & 0x07u;
        minimum = 0x10000u;
    } else {
        *out = RuneError;
        return 1;
    }
    if (available < need) {
        *out = RuneError;
        return 1;  // 截断序列：只吃掉首字节，后续字节下一轮再判
    }
    for (std::size_t i = 1; i < need; ++i) {
        if ((data[i] & 0xC0u) != 0x80u) {
            *out = RuneError;
            return 1;
        }
        code = (code << 6) | (data[i] & 0x3Fu);
    }
    if (code < minimum || code > 0x10FFFFu ||
        (code >= 0xD800u && code <= 0xDFFFu)) {
        *out = RuneError;
        return 1;
    }
    *out = static_cast<Rune>(code);
    return static_cast<int>(need);
}

}  // namespace detail

/**
 * @brief 带缓冲的 Reader 装饰器。
 * @tparam ReaderT 底层 Reader 类型（需满足上面文件注释里的 `Read` 契约）。
 *
 * @warning `Reader` 只**引用**底层对象，不拥有它。底层 Reader 的生命周期
 *          必须覆盖本对象。
 *
 * ## 定位
 * `bufio` 的核心装饰器：把「每次都要系统调用/网络往返」的底层读变成「一次读一大块、
 * 之后只动内存」。上游是任意满足 `Read(char*, size_t)` 契约的类型（`streams::Reader`
 * 家族、`os::File`、另一个 `Reader`、测试桩），下游是 `bufio::Scanner` 与所有
 * 逐行/逐字节/逐 rune 的协议解析。
 *
 * ## 生命周期与线程模型
 * 构造时按引用绑定底层 Reader 并分配固定容量缓冲；`Reader` 不可拷贝/赋值（游标与
 * 缓冲必须一一对应）。谁创建谁销毁，底层对象必须比它活得久。所有公开方法都假定
 * 同一线程串行调用，内部**不加锁**；把同一个 `Reader` 跨线程共享是未定义行为。
 *
 * ## 状态机
 * 缓冲区游标状态（Empty/Buffered/Terminated）与 Unread 子状态（None/Byte/Rune）
 * 的转化表见 `docs/state-machines/Reader.md`。
 *
 * ## 不变量
 * - `0 <= m_r <= m_w <= m_buffer.size()`；
 * - `Buffered() == m_w - m_r` 恒成立；
 * - `m_err` 非空后 `fill()` 不再调用底层，所有读方法最终都以该错误收尾（粘性）；
 * - `m_can_unread_byte` 为真时 `m_r > 0`；`m_last_rune_size > 0` 时
 *   `m_r >= m_last_rune_size`（回退不会越界）；
 * - 快路径直接读进调用方缓冲时不经过 `m_buffer`，此时 `m_r == m_w`。
 */
template <typename ReaderT>
class Reader {
public:
    /**
     * @brief 用默认 4096 字节缓冲包装底层 Reader。
     * @param source 底层 Reader，按引用保存。
     */
    explicit Reader(ReaderT& source) : Reader(source, kDefaultBufferSize) {}

    /**
     * @brief 包装底层 Reader 并指定缓冲容量。
     * @param source 底层 Reader，按引用保存。
     * @param size 缓冲容量；小于 `kMinBufferSize` 时提升到 16（Go 同）。
     */
    explicit Reader(ReaderT& source, std::size_t size)
        : m_source(&source), m_buffer(detail::ClampBufferSize(size)) {}

    /**
     * @brief 用缓冲池的块包装底层 Reader（项目扩展）。
     * @param source 底层 Reader，按引用保存。
     * @param pool 缓冲池；缓冲容量 = `pool.block_size()`。
     * @note 析构时把块归还池；`pool` 必须比本 Reader 活得久。
     *
     * ## 步骤
     * step1. 记录 source / pool 指针；
     * step2. 从池取一块作为缓冲（大小由池钳制，>= `kMinBufferSize`）。
     */
    Reader(ReaderT& source, BufferPool& pool)
        : m_source(&source), m_pool(&pool), m_buffer(pool.Acquire()) {}

    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    /**
     * @brief 析构：池化缓冲归还池，非池化缓冲随成员销毁。
     * @note 不读写底层、不改变任何外部状态。
     */
    ~Reader() {
        if (m_pool != nullptr) {
            m_pool->Release(std::move(m_buffer));
        }
    }

    /**
     * @brief 读入 `p`（至多一次底层读）。
     * @param p 目标缓冲。
     * @return 实际写入 `p` 的字节数；`0` 表示「当前没有数据」，
     *         用 `Err()` 区分正常 EOF 与错误。
     *
     * ## 步骤
     * step1. 先让 Unread 子状态失效；空目标直接返回 0；
     * step2. 缓冲为空且 `p` 不小于 `Size()` 时走快路径：直接读进调用方缓冲，
     *        省掉一次内部缓冲拷贝；
     * step3. 否则 `fill()`；仍无数据就返回 0（错误由 `Err()` 暴露）；
     * step4. 从内部缓冲拷贝 `min(p.size(), Buffered())` 字节并推进 `m_r`。
     */
#if defined(__GNUC__) && !defined(_MSC_VER)
    [[gnu::always_inline]]
#endif
    inline std::size_t Read(ByteSpan p) {
        // step1: 任何读操作都让上一次 Unread 失效
        InvalidateUnread();
        if (p.empty()) {
            return 0;
        }
        if (m_r == m_w) {
            if (m_err) {
                return 0;
            }
            // step2: Go 的快路径——缓冲区空且目标足够大时直接读进目标，少一次拷贝
            if (p.size() >= m_buffer.size()) {
                const streams::ReadResult result =
                    m_source->Read(reinterpret_cast<char*>(p.data()), p.size());
                if (result.count > 0) {
                    m_empty_reads = 0;
                    if (result.error) {
                        m_err = result.error;
                    }
                    return result.count;
                }
                NoteIdleRead(result.error);
                return 0;
            }
            // step3: 目标不够大，走内部缓冲
            fill();
            if (m_r == m_w) {
                return 0;
            }
        }
        // step4: 从内部缓冲交付，最多一次拷贝。缓冲足够时按 p.size() 整块交付——
        // 调用点传入常量长度（如 512）时，memcpy 被展开成定长向量拷贝，省掉一次
        // libc 调用（热态每 512 B 一次，实测占循环约 5%）。
        const std::size_t available = m_w - m_r;
        if (available >= p.size()) {
            std::memcpy(p.data(), m_buffer.data() + m_r, p.size());
            m_r += p.size();
            return p.size();
        }
        std::memcpy(p.data(), m_buffer.data() + m_r, available);
        m_r += available;
        return available;
    }

    /**
     * @brief `bufio::Reader` 也满足底层 Reader 契约，可与 `Scanner` 等组合。
     * @details 与 `Read(ByteSpan)` 的区别：按 Go 的 `(n, err)` 语义交付错误——
     *          有数据时先返回数据（错误留到下一次调用）。
     */
#if defined(__GNUC__) && !defined(_MSC_VER)
    [[gnu::always_inline]]
#endif
    inline streams::ReadResult Read(char* buffer, std::size_t size) {
        // Go 的 bufio.Reader.Read 对 len(p)==0 返回 (0, nil)；这里不能落到
        // 下面的 count==0 分支（那会把「读 0 字节」误报成 EOF）。
        if (size == 0) {
            return streams::ReadResult{0, {}};
        }
        const std::size_t count = Read(AsBytes(buffer, size));
        if (count > 0) {
            return streams::ReadResult{count, {}};
        }
        return streams::ReadResult{0, m_err ? m_err : streams::IoEof()};
    }

    /**
     * @brief 读一个字节。
     * @return 成功时 `Value()` 为字节值；EOF/错误时 `Err()` 非空。
     */
    Result<std::uint8_t> ReadByte() {
        InvalidateUnread();
        while (m_r == m_w && !m_err) {
            fill();
        }
        if (m_r == m_w) {
            return Result<std::uint8_t>(m_err ? m_err : streams::IoEof());
        }
        const std::uint8_t value = m_buffer[m_r++];
        m_can_unread_byte = true;
        return Result<std::uint8_t>(value);
    }

    /**
     * @brief 对应 Go `Reader.ReadRune`：解码一个 UTF-8 码位。
     * @return 码位 + 消耗字节数；非法/截断序列返回 `RuneError`（U+FFFD）且
     *         `size == 1`，与 Go `utf8.DecodeRune` 一致（**不是**错误）。
     *         EOF/底层错误时 `error` 非空。
     * @note 成功后可立即 `UnreadRune()`；任何其它读操作都会让 Unread 失效。
     */
    ReadRuneResult ReadRune() {
        InvalidateUnread();
        while (m_r == m_w && !m_err) {
            fill();
        }
        if (m_r == m_w) {
            return ReadRuneResult{0, 0, m_err ? m_err : streams::IoEof()};
        }
        const std::uint8_t first = m_buffer[m_r];
        std::size_t need = 1;
        if (first >= 0xF0u) {
            need = 4;
        } else if (first >= 0xE0u) {
            need = 3;
        } else if (first >= 0xC0u) {
            need = 2;
        }
        // 码位可能跨填充边界：先尽量凑够 need 字节（EOF 时以现有字节解码）。
        while (m_w - m_r < need && !m_err) {
            fill();
        }
        Rune decoded = RuneError;
        const int size = detail::DecodeUtf8(m_buffer.data() + m_r, m_w - m_r,
                                            &decoded);
        m_r += static_cast<std::size_t>(size);
        m_last_rune_size = size;
        return ReadRuneResult{decoded, size, nullptr};
    }

    /**
     * @brief 对应 Go `Reader.UnreadByte`：撤销最近一次 `ReadByte`。
     * @return 最近一次操作不是 `ReadByte` 时返回 `ErrInvalidUnreadByte()`。
     */
    Result<void> UnreadByte() {
        if (!m_can_unread_byte || m_r == 0) {
            return Result<void>(ErrInvalidUnreadByte());
        }
        --m_r;
        m_can_unread_byte = false;
        m_last_rune_size = -1;
        return Result<void>();
    }

    /**
     * @brief 对应 Go `Reader.UnreadRune`：撤销最近一次 `ReadRune`。
     * @return 最近一次操作不是 `ReadRune` 时返回 `ErrInvalidUnreadRune()`。
     */
    Result<void> UnreadRune() {
        if (m_last_rune_size <= 0 ||
            static_cast<std::size_t>(m_last_rune_size) > m_r) {
            return Result<void>(ErrInvalidUnreadRune());
        }
        m_r -= static_cast<std::size_t>(m_last_rune_size);
        m_last_rune_size = -1;
        m_can_unread_byte = false;
        return Result<void>();
    }

    /**
     * @brief 读一行（不含 `\n`，并去掉行尾 `\r`）。
     * @return 成功时为整行；末行无换行符时返回该行；
     *         行长超过 `Size()` 时为 `ErrTooLong`（同时带已读到的、不超过
     *         `Size()` 字节的前缀）。
     * @warning 超长行不静默丢数据：返回 `ErrTooLong` 前会**丢弃该行剩余
     *          字节直到行终止符（或 EOF）**，把流恢复到行边界，后续
     *          `ReadLine` 从下一行开始。需要保留任意长行内容请改用
     *          `ReadString('\n')`（无界累积）。
     * @note 末行**没有** `\n` 时，行尾的 `\r` 会保留——这是 Go `ReadLine`
     *       的原始行为（只有 `\r\n` 成对时才丢 `\r`）。`Scanner` 的
     *       `ScanLines` 则会在 EOF 时也丢掉 `\r`（同样对齐 Go）。
     *
     * ## 步骤
     * step1. 在 `[m_r, m_w)` 内找 `\n`；找到则按「行长预算」判断是否超长，
     *        未超长就追加本段（去掉行尾 `\r`）并消费；
     * step2. 没找到换行符，则整段并入行缓冲（同样先估上限），并把缓冲读空；
     * step3. 缓冲空后若已有粘性错误：有内容先交付、无内容才报错；
     * step4. 否则 `fill()` 继续向底层要数据，直到换行、超长或 EOF。
     *
     * ## 失败语义
     * 超长时丢弃该行剩余字节到行终止符（或 EOF），再返回带前缀的
     * `ErrTooLong()`；返回后 Reader 已回到行边界，可继续读下一行。
     * 底层错误/EOF 留在粘性 `m_err` 中，由后续读取交付。
     */
    Result<std::string> ReadLine() {
        InvalidateUnread();
        std::string line;
        const std::size_t max_length = m_buffer.size();
        while (true) {
            // step1: 先在当前缓冲内找换行符，找到即按行长预算交付
            if (m_r < m_w) {
                const std::uint8_t* const start = m_buffer.data() + m_r;
                const std::size_t available = m_w - m_r;
                const void* const found = std::memchr(start, '\n', available);
                if (found != nullptr) {
                    const std::size_t take =
                        static_cast<std::size_t>(
                            static_cast<const std::uint8_t*>(found) - start) +
                        1;
                    const std::size_t consumed = take - 1;  // 本段不含 '\n' 的字节数
                    // 行尾的 '\r' 会被丢掉，不占「行长」预算；否则恰好等于
                    // 缓冲容量的 CRLF 行会被误判为超长。
                    std::size_t projected = line.size() + consumed;
                    const std::uint8_t trailing =
                        consumed > 0 ? start[consumed - 1]
                                     : (line.empty()
                                            ? std::uint8_t{0}
                                            : static_cast<std::uint8_t>(line.back()));
                    if (trailing == '\r') {
                        --projected;
                    }
                    if (projected > max_length) {
                        // 超长：先丢弃本行剩余字节到 '\n'，把流恢复到行边界
                        DiscardLineRemainder();
                        return Result<std::string>(std::move(line), ErrTooLong());
                    }
                    line.append(reinterpret_cast<const char*>(start), consumed);
                    m_r += take;
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    return Result<std::string>(std::move(line));
                }
                // step2: 没有换行符，整段并入行缓冲；先判上限，避免「先吃后报」
                // 末字节可能是即将被丢掉的 '\r'，先按「可能丢」估算，宁可少算 1
                // 也不要把合法的 CRLF 长行误判成超长（真正的上限仍由上面的
                // projected 精确检查兜底）。
                std::size_t projected = line.size() + available;
                if (available > 0 && start[available - 1] == '\r') {
                    --projected;
                }
                if (projected > max_length) {
                    // 超长：段内没有 '\n'，丢弃本段后继续丢弃到行尾
                    DiscardLineRemainder();
                    return Result<std::string>(std::move(line), ErrTooLong());
                }
                line.append(reinterpret_cast<const char*>(start), available);
                m_r = m_w;
            }
            // step3: 缓冲空且已有粘性错误：有内容先交付、无内容才报错
            if (m_err) {
                // 与 Go 一致：末行没有换行符时照常交付，下次调用才是 EOF。
                if (!line.empty()) {
                    return Result<std::string>(std::move(line));
                }
                return Result<std::string>(m_err);
            }
            // step4: 继续向底层要数据
            fill();
        }
    }

    /**
     * @brief 批量读取「当前缓冲内已完整」的多行，零拷贝返回视图（项目扩展，
     *        Go `bufio.Reader` 无对应 API）。
     * @param lines 输出：按出现顺序追加，**调用前清空**；视图不含 `\n`，
     *        行尾 `\r` 已剥离（与 `ReadLine` 一致）。
     * @param max_lines 本次最多交付行数；`0` 表示不限制（直到当前缓冲
     *        没有完整行）。
     * @return 交付的行数；`0` 表示当前缓冲没有以 `\n` 结尾的完整行，
     *         调用方应改用 `ReadLine()` 处理跨缓冲长行或末行。
     *
     * @warning 视图指向内部缓冲，**下一次任何读操作**（`Read`/`Peek`/
     *          `ReadLine`/`ReadLines*`/`Discard`）后失效；不要跨调用保存。
     *          与 `Peek`/`ReadSlice` 的失效契约相同。
     * @note 在交付第一个视图之前会按需 `fill()`（因此能处理跨缓冲的行，
     *       最长不超过缓冲容量）；**一旦产出视图就不再触发底层读**，避免
     *       压缩让本次返回的视图失效。缓冲满仍无 `\n` 的超长行返回 `0`，
     *       由调用方改用 `ReadLine()`。
     *
     * ## 步骤
     * step1. 让 Unread 子状态失效，清空输出并确定本次上限；
     * step2. 从 `m_r` 开始逐行 `memchr('\n')`：找到一行就压入视图、
     *        剥离行尾 `\r`、把扫描位置推到 `\n` 之后；
     * step3. 没有更多完整行或达到 `max_lines` 时停止，一次性推进 `m_r`
     *        到扫描位置（未交付的半行原样留在缓冲里）。
     */
    std::size_t ReadLinesView(std::vector<ByteSpan>& lines,
                              std::size_t max_lines = 0) {
        InvalidateUnread();
        lines.clear();
        const std::size_t limit =
            max_lines == 0 ? static_cast<std::size_t>(-1) : max_lines;
        while (lines.size() < limit) {
            // step0: 缓冲空则先填一次（此时还没有任何视图，fill 安全）。
            if (m_r == m_w) {
                if (m_err) {
                    break;
                }
                fill();
                if (m_r == m_w) {
                    break;
                }
            }
            // step1: 扫描当前缓冲内的完整行。
            std::size_t position = m_r;
            while (position < m_w && lines.size() < limit) {
                const std::uint8_t* const start = m_buffer.data() + position;
                const std::size_t available = m_w - position;
                const void* const found = std::memchr(start, '\n', available);
                if (found == nullptr) {
                    break;
                }
                const std::size_t line_end = static_cast<std::size_t>(
                    static_cast<const std::uint8_t*>(found) - m_buffer.data());
                std::size_t length = line_end - position;
                // 与 ReadLine 一致：CRLF 的 '\r' 不进入结果，也不占行长预算。
                if (length > 0 && m_buffer[line_end - 1] == '\r') {
                    --length;
                }
                lines.emplace_back(m_buffer.data() + position, length);
                position = line_end + 1;
            }
            m_r = position;
            // step2: 已交付视图就不再 fill（压缩会让视图失效）；否则把
            //        「跨缓冲的半行」补全后重试一次扫描。
            if (!lines.empty() || m_err || m_w == m_buffer.size()) {
                break;
            }
            fill();
            if (m_r == m_w) {
                break;
            }
        }
        return lines.size();
    }

    /**
     * @brief 批量读取多行并交付**拥有的** `std::string`（项目扩展）。
     * @param lines 输出：按出现顺序追加，**调用前清空**；每行不含 `\n`，
     *        行尾 `\r` 已剥离。
     * @param max_lines 本次最多交付行数；`0` 表示读到 EOF 或遇到错误为止。
     * @return 交付的行数；错误（含 EOF）由 `Err()` 观察，与 `ReadLine`
     *         的粘性语义一致。
     *
     * @details 实现复用 `ReadLinesView()`：缓冲内的完整行走零拷贝视图 +
     *   一次拷贝构造（省掉逐行 `fill()` 与逐行函数调用开销）；当当前缓冲
     *   只剩「跨缓冲的半行」或「末行无 `\n`」时，退回一次 `ReadLine()`
     *   处理该行。超长行按 `ReadLine` 语义最多交付前缀并停止。
     */
    std::size_t ReadLines(std::vector<std::string>& lines,
                          std::size_t max_lines = 0) {
        lines.clear();
        const std::size_t limit =
            max_lines == 0 ? static_cast<std::size_t>(-1) : max_lines;
        std::vector<ByteSpan> views;
        while (lines.size() < limit) {
            const std::size_t got = ReadLinesView(views, limit - lines.size());
            for (const ByteSpan& view : views) {
                lines.emplace_back(reinterpret_cast<const char*>(view.data()),
                                   view.size());
            }
            if (lines.size() >= limit) {
                break;
            }
            if (got > 0) {
                // 上一轮交付了行但没到上限：继续扫描（缓冲里可能还有完整行）。
                continue;
            }
            // 当前缓冲没有完整行：交给 ReadLine 处理跨缓冲行/末行。
            if (m_err && m_r == m_w) {
                break;
            }
            Result<std::string> line = ReadLine();
            if (!line.Value().empty()) {
                lines.push_back(std::move(line).Value());
            }
            if (!line.ok()) {
                break;
            }
        }
        return lines.size();
    }

    /**
     * @brief 读到分隔符 `delim` 为止，**结果包含分隔符**（对应 Go 的 `ReadString`）。
     * @param delim 分隔字节（`char` 的位模式按 `uint8_t` 比较）。
     * @return 成功时为 `[起点, delim]`；EOF 前无分隔符时返回已读内容 + EOF；
     *         完全没有数据且已 EOF 时为纯 EOF 错误。
     * @note 长度不受缓冲容量限制（与 Go 一致）：内容会跨多次填充累积。
     */
    Result<std::string> ReadString(char delim) {
        InvalidateUnread();
        const std::uint8_t target = static_cast<std::uint8_t>(delim);
        std::string text;
        while (true) {
            if (m_r < m_w) {
                const std::uint8_t* const start = m_buffer.data() + m_r;
                const std::size_t available = m_w - m_r;
                const void* const found = std::memchr(start, target, available);
                if (found != nullptr) {
                    const std::size_t take =
                        static_cast<std::size_t>(
                            static_cast<const std::uint8_t*>(found) - start) +
                        1;
                    text.append(reinterpret_cast<const char*>(start), take);
                    m_r += take;
                    return Result<std::string>(std::move(text));
                }
                text.append(reinterpret_cast<const char*>(start), available);
                m_r = m_w;
            }
            if (m_err) {
                return Result<std::string>(std::move(text), m_err);
            }
            fill();
        }
    }

    /**
     * @brief 对应 Go `Reader.ReadSlice`：读到分隔符为止，**结果包含分隔符**。
     * @return 指向内部缓冲的视图（下一次读操作后失效）。
     *         - 找到分隔符：成功；
     *         - 缓冲（`Size()` 字节）已满仍未找到：返回**已有全部数据** +
     *           `ErrBufferFull()`（Go 同样消费掉这些字节）；
     *         - EOF 前无分隔符：返回已有数据 + `streams::IoEof()`；完全没数据时
     *           只返回 EOF。
     * @note 与 Go 一致：`ReadSlice` 不剥离 `\r`，也不跨 `ErrBufferFull` 拼接；
     *       需要「一次拿到整行」请用 `ReadBytes`/`ReadString`。
     *
     * ## 步骤
     * step1. 在 `[m_r, m_w)` 内找分隔符；找到就返回包含分隔符的零拷贝切片并消费；
     * step2. 没找到且可读区恰好等于缓冲容量：返回已有全部数据 + `ErrBufferFull()`；
     * step3. 否则先看粘性错误：有剩余数据就「数据 + 错误」，完全没数据才返回纯错误；
     * step4. 既没找到也没错误才 `fill()`，继续下一轮。
     */
    Result<ByteSpan> ReadSlice(char delim) {
        InvalidateUnread();
        const std::uint8_t target = static_cast<std::uint8_t>(delim);
        for (;;) {
            // step1: 当前缓冲内命中分隔符
            if (m_r < m_w) {
                const std::uint8_t* const start = m_buffer.data() + m_r;
                const std::size_t available = m_w - m_r;
                const void* const found = std::memchr(start, target, available);
                if (found != nullptr) {
                    const std::size_t take =
                        static_cast<std::size_t>(
                            static_cast<const std::uint8_t*>(found) - start) +
                        1;
                    const ByteSpan slice(m_buffer.data() + m_r, take);
                    m_r += take;
                    return Result<ByteSpan>(slice);
                }
                // step2: 缓冲满仍无分隔符，交付全部数据并报 ErrBufferFull
                if (available == m_buffer.size()) {
                    const ByteSpan slice(m_buffer.data() + m_r, available);
                    m_r = m_w;
                    return Result<ByteSpan>(slice, ErrBufferFull());
                }
            }
            // step3: 已有粘性错误，交付剩余数据（可能为空）并带上错误
            if (m_err) {
                const std::size_t available = m_w - m_r;
                if (available > 0) {
                    const ByteSpan slice(m_buffer.data() + m_r, available);
                    m_r = m_w;
                    return Result<ByteSpan>(slice, m_err);
                }
                return Result<ByteSpan>(m_err);
            }
            // step4: 缓冲还有空间，补一次数据
            fill();
        }
    }

    /**
     * @brief 对应 Go `Reader.ReadBytes`：与 `ReadString` 相同，结果按字节串返回。
     * @note C++ 侧用 `std::string` 承载任意字节（不是 C 字符串语义）。
     */
    Result<std::string> ReadBytes(char delim) {
        return ReadString(delim);
    }

    /**
     * @brief 查看缓冲区接下来的 `n` 字节，**零拷贝、不消费**。
     * @param n 期望看到的字节数。
     * @return 指向内部缓冲的 `ByteSpan`（长度 `n`）；`n > Size()` 时为
     *         `ErrBufferFull`；数据不足且已 EOF 时为「已有部分 + EOF」。
     * @warning 返回的 span 在下一次 `Read`/`Peek`/`ReadLine`/`Discard`
     *          之后失效。不要改写它指向的内容。
     *
     * ## 步骤
     * step1. `n > Size()` 直接返回 `ErrBufferFull()`——本实现**不预读**
     *        （与 Go 的差异，理由见文件头）；
     * step2. 反复 `fill()`，直到缓冲内至少有 `n` 字节或出现粘性错误；
     * step3. 够 `n` 字节返回零拷贝视图；否则返回「已有部分 + 错误」。
     */
    Result<ByteSpan> Peek(std::size_t n) {
        InvalidateUnread();
        // step1: 超出缓冲容量，直接报错而不是先把源读掉一截
        if (n > m_buffer.size()) {
            return Result<ByteSpan>(ErrBufferFull());
        }
        // step2: 补数据，直到够 n 字节或遇到粘性错误
        while (m_w - m_r < n && !m_err) {
            fill();
        }
        const std::size_t available = m_w - m_r;
        // step3: 够数返回视图；不够则带上已有数据与错误
        if (available >= n) {
            return Result<ByteSpan>(ByteSpan(m_buffer.data() + m_r, n));
        }
        // 数据不足：必定已经 EOF 或出错，否则循环不会退出。
        return Result<ByteSpan>(ByteSpan(m_buffer.data() + m_r, available),
                                m_err ? m_err : ErrBufferFull());
    }

    /**
     * @brief 丢弃 `n` 字节。
     * @return 实际丢弃的字节数；小于 `n` 说明中途遇到 EOF/错误（见 `Err()`）。
     */
    std::size_t Discard(std::size_t n) {
        InvalidateUnread();
        std::size_t discarded = 0;
        while (discarded < n) {
            if (m_r < m_w) {
                const std::size_t take = std::min(n - discarded, m_w - m_r);
                m_r += take;
                discarded += take;
                continue;
            }
            if (m_err) {
                break;
            }
            fill();
        }
        return discarded;
    }

    /// 缓冲区里还剩多少字节可读（不触发底层读）。
    std::size_t Buffered() const noexcept { return m_w - m_r; }

    /// 缓冲区容量（构造时确定）。
    std::size_t Size() const noexcept { return m_buffer.size(); }

    /// 粘性错误：正常读到末尾时为 `streams::IoEof()`；一切正常时为空。
    const ErrorPtr& Err() const noexcept { return m_err; }

private:
    /// 任何读操作（除 Unread* 与 ReadByte/ReadRune 自身）都会让 Unread 失效，
    /// 与 Go 的 `lastByte`/`lastRuneSize` 语义一致。
    void InvalidateUnread() noexcept {
        m_can_unread_byte = false;
        m_last_rune_size = -1;
    }

    /**
     * @brief 丢弃当前行剩余字节，直到 `\n`（含）或 EOF/底层错误。
     * @details 只在 `ReadLine()` 判定超长时调用：把行内剩余数据读掉并
     *          丢弃，使流恢复到下一行起点；不累积内容，内存不随行长增长。
     *
     * ## 步骤
     * step1. 当前缓冲内找 `\n`：找到就消费到其后并返回 true；
     * step2. 没有 `\n` 就丢弃整段缓冲；遇到粘性错误（EOF/底层错）返回 false；
     * step3. 否则 `fill()` 继续读下一段，重复直到行尾或 EOF。
     *
     * @return true 表示已越过行终止符；false 表示已到 EOF/错误（该行无换行符）。
     */
    bool DiscardLineRemainder() {
        for (;;) {
            // step1: 当前缓冲内命中 '\n'，消费到它后面（含 '\n'）
            if (m_r < m_w) {
                const std::uint8_t* const start = m_buffer.data() + m_r;
                const std::size_t available = m_w - m_r;
                const void* const found = std::memchr(start, '\n', available);
                if (found != nullptr) {
                    const std::size_t take =
                        static_cast<std::size_t>(
                            static_cast<const std::uint8_t*>(found) - start) +
                        1;
                    m_r += take;
                    return true;
                }
                // step2: 这段没有 '\n'，整段丢弃；EOF/错误则到此为止
                m_r = m_w;
            }
            if (m_err) {
                return false;
            }
            // step3: 继续向底层要数据
            fill();
        }
    }

    /// 记录「无进展」的底层读结果；连续太多次就判定底层违约。
    void NoteIdleRead(const ErrorPtr& error) {
        if (error) {
            m_err = error;
            return;
        }
        if (++m_empty_reads >= kMaxConsecutiveEmptyReads) {
            m_err = streams::IoErrNoProgress();
        }
    }

    /**
     * @brief 向底层要一次数据，尽量把缓冲填满。
     * @details 先把已消费的前缀压掉（`memmove`），再读到剩余空间。只在
     *          `m_err` 为空、缓冲未满时才会真正调用底层 `Read`。
     *
     * ## 步骤
     * step1. 已有粘性错误直接返回：EOF/错误之后不再碰底层；
     * step2. 把 `[m_r, m_w)` 的有效数据搬到缓冲头部，游标归零；
     * step3. 读入剩余空间；有数据先入缓冲，错误记住、等缓冲耗尽再交付；
     * step4. 0 字节读交给 `NoteIdleRead()`，连续 100 次判 `IoErrNoProgress`。
     */
#if defined(__GNUC__) && !defined(_MSC_VER)
    [[gnu::always_inline]]
#endif
    inline void fill() {
        // step1: 粘性错误后不再调用底层
        if (m_err) {
            return;
        }
        // step2: 压缩已消费前缀，让写入空间连续
        if (m_r > 0) {
            const std::size_t buffered = m_w - m_r;
            if (buffered > 0) {
                std::memmove(m_buffer.data(), m_buffer.data() + m_r, buffered);
            }
            m_w = buffered;
            m_r = 0;
        }
        const std::size_t room = m_buffer.size() - m_w;
        if (room == 0) {
            return;
        }
        // step3: 一次底层读；数据先入缓冲，错误延后交付
        const streams::ReadResult result = m_source->Read(
            reinterpret_cast<char*>(m_buffer.data() + m_w), room);
        if (result.count > 0) {
            m_w += result.count;
            m_empty_reads = 0;
            // 数据先留在缓冲里；错误记住，等缓冲耗尽再交付（Go 的 defer 语义）。
            if (result.error) {
                m_err = result.error;
            }
            return;
        }
        // step4: 无进展读累计，过多则判定底层违约
        NoteIdleRead(result.error);
    }

    ReaderT* m_source;              ///< 底层 Reader（不拥有）；fill() 与 Read() 快路径调用其 Read()
    BufferPool* m_pool{nullptr};    ///< 缓冲池（不拥有，可空）；构造时取块、析构时归还
    std::vector<std::uint8_t> m_buffer; ///< 缓冲区本体，容量固定=Size()；fill() 写 [m_w, end)，读操作消费 [m_r, m_w)
    std::size_t m_r{0};          ///< 读游标（已交付给调用方的位置）；读操作推进、Unread* 回退、fill() 压缩时归零
    std::size_t m_w{0};          ///< 写游标（已从底层读到的位置）；fill()/Read() 快路径推进，m_r==m_w 表示缓冲空
    std::size_t m_empty_reads{0};  ///< 连续「0 字节无错误」次数；fill()/NoteIdleRead 累加、读到数据清零，达 100 终止
    ErrorPtr m_err;              ///< 粘性错误（含 EOF）；fill()/NoteIdleRead/Read() 快路径写入，Err() 读取；非空后不再碰底层
    bool m_can_unread_byte{false};  ///< 上一次操作是否是可撤销的 ReadByte；ReadByte() 置真，InvalidateUnread()/UnreadByte() 置假
    int m_last_rune_size{-1};       ///< ReadRune 消耗的字节数（-1 表示不可撤销）；ReadRune() 写，UnreadRune() 读并复位
};

}  // namespace go2cpp::bufio
