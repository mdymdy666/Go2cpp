#pragma once

/**
 * @file byte_array.hpp
 * @brief 面向协议编解码的可增长字节缓冲。
 * @details 默认小端用于本地序列化；网络协议应显式调用 set_little_endian(false)。
 *          ByteArray 是单所有者对象，读写游标不能被多个线程同时修改。
 *
 * ## 模块定位
 * 协议编解码用的可增长字节缓冲：定长整数、变长整数（protobuf 风格）、长度前缀
 * 字符串与 iovec 批量读写。被网络层与协议示例使用；不依赖 Socket 或调度器。
 *
 * ## 本文件定义什么
 * - `ByteOrder`：字节序（默认小端，为本地序列化优化）；
 * - `ByteArray`：读/写游标 + 可增长缓冲 + 定长/变长/字符串编解码 + iovec 视图。
 *
 * ## 阅读建议
 * 先看 `m_position`（读游标）与 `m_data`（全部字节）的关系，再看 `write_*`/`read_*`
 * 成对函数，最后看 varint 的 7 位组编码与 zigzag。
 *
 * ## 边界与陷阱
 * - 默认**小端**；网络协议必须显式 `set_little_endian(false)`，否则线上字节序错；
 * - 单所有者对象：读写游标不能被多个线程同时修改（非线程安全）；
 * - `read_*` 越界由 `ensure_read()` 抛 `std::length_error`，不会返回部分数据；
 * - varint 是 **protobuf 语义**（7 位组 + zigzag），不要与 LEB128 无符号变体混用。
 */

#include <cstdint>
#include <string>
#include <vector>
#include <stdexcept>
// iovec 由平台适配头统一提供（Windows 下按 POSIX 布局补齐）。
#include "go2cpp/platform/net_types.hpp"

namespace go2cpp::net {

/** @brief 字节序。 */
enum class ByteOrder { Little, Big };

/**
 * @brief 可增长的协议字节缓冲，提供定长、变长和长度前缀字符串操作。
 *
 * ## 定位
 * 被协议代码/示例当作双向缓冲：写入用 `write_*`，读取用 `read_*`；
 * `get_read_buffers()` / `get_write_buffers()` 供 socket 的 `writev`/`readv` 零拷贝使用。
 *
 * ## 不变量
 * - `m_position <= m_data.size()`：读游标不越过已写内容；
 * - 写总在末尾追加，读只推进 `m_position`；
 * - `readable_size() == m_data.size() - m_position`。
 *
 * ## 状态机
 * 没有显式状态机：`m_position` 是唯一游标，`clear()` 复位、`set_position()` 可回退
 * （调用方负责不越界）。
 */
class ByteArray final {
public:
    explicit ByteArray(std::size_t base_size = 4096);
    /// @brief 当前位置。
    std::size_t position() const noexcept { return m_position; }
    /// @brief 设置读写位置。
    void set_position(std::size_t position);
    /// @brief 返回大小。
    std::size_t size() const noexcept { return m_data.size(); }
    /// @brief 返回容量上限。
    std::size_t capacity() const noexcept { return m_data.capacity(); }
    /// @brief 返回便于阅读的大小文本。
    std::size_t readable_size() const noexcept;
    /// @brief 清空缓冲并复位读写位置。
    void clear() noexcept;
    /// @brief 返回当前字节序。
    ByteOrder order() const noexcept { return m_order; }
    /// @brief 设置按小端（false 为大端）读写。
    void set_little_endian(bool little) noexcept;
    /// @brief 返回当前是否小端。
    bool little_endian() const noexcept { return m_order == ByteOrder::Little; }

    /// @brief 写入原始字节；容量不足时自动扩容。
    void write(const void* data, std::size_t length);
    /// @brief 读取。
    std::size_t read(void* data, std::size_t length);
    /// @brief 返回文本表示。
    std::string to_string() const;
    /// @brief 返回十六进制文本。
    std::string to_hex_string() const;

    /// @brief 按当前字节序写入 8 位无符号整数。
    void write_fuint8(std::uint8_t value); std::uint8_t read_fuint8();
    /// @brief 按当前字节序写入 8 位有符号整数。
    void write_fint8(std::int8_t value); std::int8_t read_fint8();
    /// @brief 按当前字节序写入 16 位无符号整数。
    void write_fuint16(std::uint16_t value); std::uint16_t read_fuint16();
    /// @brief 按当前字节序写入 16 位有符号整数。
    void write_fint16(std::int16_t value); std::int16_t read_fint16();
    /// @brief 按当前字节序写入 32 位无符号整数。
    void write_fuint32(std::uint32_t value); std::uint32_t read_fuint32();
    /// @brief 按当前字节序写入 32 位有符号整数。
    void write_fint32(std::int32_t value); std::int32_t read_fint32();
    /// @brief 按当前字节序写入 64 位无符号整数。
    void write_fuint64(std::uint64_t value); std::uint64_t read_fuint64();
    /// @brief 按当前字节序写入 64 位有符号整数。
    void write_fint64(std::int64_t value); std::int64_t read_fint64();
    /// @brief 按当前字节序写入/读取 float。
    void write_float(float value); float read_float();
    /// @brief 按当前字节序写入/读取 double。
    void write_double(double value); double read_double();

    /// @brief 按当前字节序写入 32 位无符号整数。
    void write_uint32(std::uint32_t value); std::uint32_t read_uint32();
    /// @brief 按当前字节序写入 64 位无符号整数。
    void write_uint64(std::uint64_t value); std::uint64_t read_uint64();
    /// @brief 按当前字节序写入 32 位有符号整数。
    void write_int32(std::int32_t value); std::int32_t read_int32();
    /// @brief 按当前字节序写入 64 位有符号整数。
    void write_int64(std::int64_t value); std::int64_t read_int64();

    /// @brief 写入带 16 位长度前缀的字符串。
    void write_string_f16(const std::string& value);
    /// @brief 写入带 32 位长度前缀的字符串。
    void write_string_f32(const std::string& value);
    /// @brief 写入带 varint 长度前缀的字符串。
    void write_string_vint(const std::string& value);
    /// @brief 写入不带长度前缀的字符串。
    void write_string_without_length(const std::string& value);
    /// @brief 读取字符串。
    std::string read_string_f16();
    /// @brief 读取字符串。
    std::string read_string_f32();
    /// @brief 读取字符串。
    std::string read_string_vint();
    /// @brief 读取字符串。
    std::string read_string_without_length(std::size_t length);
    /// @brief 写入 protobuf 风格变长无符号整数（32 位）。
    void write_varuint32(std::uint32_t value);
    /**
     * @brief 写 protobuf 风格的变长无符号整数（7 位一组）。
     *
     * ## 说明
     * 每字节低 7 位是数据、最高位是「还有后续」；64 位值最多 10 字节。
     * 对应 `read_varuint64()` 必须按同样规则循环解码。
     */
    void write_varuint64(std::uint64_t value);
    /// @brief 读取变长无符号整数（32 位）。
    std::uint32_t read_varuint32();
    /// @brief 读取变长无符号整数（64 位）。
    std::uint64_t read_varuint64();
    /// @brief 写入 zigzag 变长有符号整数。
    void write_varint32(std::int32_t value);
    /**
     * @brief 写 zigzag 变长有符号整数。
     *
     * ## 说明
     * 先 zigzag 映射（`(n << 1) ^ (n >> 63)`）把负数变成小正整数，再走 varuint；
     * 这样绝对值小的负数也只占 1 字节。
     */
    void write_varint64(std::int64_t value);
    /// @brief 读取变长有符号整数（32 位）。
    std::int32_t read_varint32();
    /// @brief 读取变长有符号整数（64 位）。
    std::int64_t read_varint64();

    /** @brief 返回从 position 开始的只读 iovec，最多 max_count 段。 */
    std::size_t get_read_buffers(std::vector<iovec>& buffers,
                                 std::size_t max_count = 16) const;
    /** @brief 返回可直接接收数据的写 iovec。 */
    std::size_t get_write_buffers(std::vector<iovec>& buffers,
                                  std::size_t length,
                                  std::size_t max_count = 16);

private:
    template <class T> void write_fixed(T value);
    template <class T> T read_fixed();
    void ensure_write(std::size_t length);
    /**
     * @brief 校验剩余可读字节足够（不足抛 std::length_error）。
     *
     * ## 说明
     * 所有 `read_*` 都先过这里：**先校验再读**，避免把半截数据交付给调用方；
     * 抛异常而不是返回 false，是为了让调用方在任何读点都不必写错误分支。
     */
    void ensure_read(std::size_t length) const;
    /// 初始容量提示；ensure_write() 扩容时参考（不参与逻辑判定）。
    std::size_t m_base_size;
    /// 全部字节（含已读部分）；write/ensure_write 追加与扩容，clear 清空。
    std::vector<std::uint8_t> m_data;
    /// 读游标；read/read_* 推进，set_position 设置，clear 清零。
    std::size_t m_position{0};
    /// 字节序；默认小端，set_little_endian 修改，read/write_fixed 使用。
    ByteOrder m_order{ByteOrder::Little};
};

}  // namespace go2cpp::net

namespace go2cpp { using net::ByteArray; using net::ByteOrder; }
