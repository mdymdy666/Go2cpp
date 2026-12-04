/**
 * @file json_util.hpp
 * @brief demo 03 的 JSON / 数字格式化小工具（无第三方依赖）。
 *
 * 只做「把已经算好的结果序列化成合法 JSON」与时间/字节格式化，不解析输入。
 * 所有函数都是纯函数或仅操作本对象的缓冲，可被多个 HTTP worker 线程并发调用
 * （JsonWriter 每个请求各用一个实例）。
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace demo03 {

/// @brief 转义 JSON 字符串内容（不含两侧引号）。
std::string JsonEscape(std::string_view text);

/// @brief 保留 `precision` 位小数；NaN/Inf 输出 0（JSON 不支持这两个字面量）。
std::string FormatDouble(double value, int precision = 2);

/// @brief 人类可读字节数（B / KiB / MiB / GiB，1 位小数）。
std::string FormatBytes(std::uint64_t bytes);

/// @brief 人类可读速率（B/s / KiB/s / MiB/s，1 位小数）。
std::string FormatRate(double bytes_per_sec);

/// @brief 本地时间 `HH:MM:SS.mmm`（日志表用）。
std::string NowClockStamp();

/// @brief Unix 毫秒时间戳（墙钟，仅展示用）。
std::int64_t NowUnixMs();

/// @brief steady_clock 纳秒（单调，媒体时间线用）。
std::uint64_t MonotonicNs();

/// @brief steady_clock 微秒（单调，TWCC / GCC 用）。
std::uint64_t MonotonicUs();

/**
 * @brief 最小 JSON 写入器：按调用顺序拼出对象/数组，自动补逗号。
 *
 * 使用约定：每个 `Key()` 后必须紧跟一个值（`String/Number/Double/Bool/Null/
 * BeginObject/BeginArray`），否则输出会在下一次 `Key` 前报错并置空。这里不抛
 * 异常——HTTP handler 不希望因为一个数值格式把整条连接打断。
 */
class JsonWriter final {
 public:
    JsonWriter() = default;

    /// @brief 开始一个对象；必须是值位置（顶层或数组元素）。
    void BeginObject();
    /// @brief 结束当前对象。
    void EndObject();
    /// @brief 开始一个数组。
    void BeginArray();
    /// @brief 结束当前数组。
    void EndArray();
    /// @brief 写对象 key（仅对象内合法）。
    void Key(std::string_view key);
    /// @brief 写字符串值。
    void String(std::string_view value);
    /// @brief 写有符号整数。
    void Number(std::int64_t value);
    /// @brief 写无符号整数。
    void Number(std::uint64_t value);
    /// @brief 写浮点数（非有限值写成 0）。
    void Double(double value, int precision = 3);
    /// @brief 写布尔值。
    void Bool(bool value);
    /// @brief 写 null。
    void Null();

    /// @brief 已完成的内容。
    const std::string& str() const noexcept { return out_; }
    /// @brief 移出内容（之后本对象为空）。
    std::string Take() { return std::move(out_); }
    /// @brief 是否处于错误状态（key 后缺值等）。
    bool failed() const noexcept { return failed_; }

 private:
    /// @brief 在写下一个值前补逗号/冒号，并处理 key 后缺值。
    void BeforeValue();
    /// @brief 写原始片段（内部生成，不再转义）。
    void Raw(std::string_view raw);

    std::string out_;
    /// @brief 每层容器「是否已经写过元素」栈；空栈表示顶层。
    std::vector<bool> first_;
    /// @brief 刚写完 key，下一个值前需要冒号。
    bool key_pending_ = false;
    /// @brief 是否处于对象内部（用于 key 合法性检查）。
    std::vector<bool> object_stack_;
    bool failed_ = false;
};

}  // namespace demo03
