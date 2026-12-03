// 并发豁免（C 类，见 docs/reports/concurrency-full-audit-2026-12-03.md §C）：
// 依赖方向豁免：concurrency 反向依赖 logging，改则循环依赖无法编译。
/**
 * @file src/logging/log.cpp
 * @brief 轻量日志实现：格式项注册表、内置 Sink、Worker 快照与 Logger 分发。
 *
 * ## 模块定位
 * `log.hpp` 的实现：格式项解析与注册表、内置 Formatter/Sink、Worker 快照、
 * Logger 分发与 LoggerManager 配置。全部只依赖 C++17 标准库。
 *
 * ## 本文件定义什么
 * - 格式项注册表与内置项（`EnsureBuiltinFormats()` / `ParsePattern()`）；
 * - `PatternFormatter`、`MinimumLevelFilter`、`ParseLevel`；
 * - 全部 Sink 的写入与刷盘实现（含 `BufferedSink` 的批量逻辑）；
 * - `LogItemWorker` 的快照替换、`Logger`/`LoggerManager` 的生命周期与传播。
 *
 * ## 阅读建议
 * 先看 `FileSink::Write()` 的刷盘时机，再看 `BufferedSink::Write()` 的三条路径
 * （绕过 / 立即 / 缓冲）与 `FlushBatch()` 的锁外 IO，最后看 `Logger::Log()`。
 *
 * ## 边界与陷阱
 * - 所有 Sink 在锁内只做写流/追加，**不刷盘**（`Warn`+ 的 FileSink 例外）；
 * - `BufferedSink` 的两把锁不嵌套：先释放 `m_mutex` 再取 `m_io_mutex`，无锁序死锁；
 * - `LogItemWorker::Submit()` 不在锁内调用用户代码，避免自定义 Sink 重入死锁；
 *   用户代码里再次打日志会被线程局部重入守卫丢弃并计数（不会递归）；
 * - `LogLine` 析构吞异常：日志失败不影响业务，但也意味着错误被静默。
 */
#include "go2cpp/log.hpp"

#include <filesystem>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>
#include <thread>
#include <cstdio>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


namespace go2cpp::log {

// ---------------------------------------------------------------------------
// LogStreamBuf：消息拼接缓冲（无 ostringstream）
// ---------------------------------------------------------------------------

bool LogStreamBuf::Grow(std::size_t needed) {
    const std::size_t used = m_size;
    std::size_t next = m_capacity == 0 ? 256 : m_capacity;
    while (next < used + needed) {
        if (next > (SIZE_MAX / 2)) return false;
        next *= 2;
    }
    char* block = new (std::nothrow) char[next];
    if (block == nullptr) return false;
    if (used != 0) std::memcpy(block, m_base, used);
    delete[] m_owned;
    m_owned = block;
    m_base = block;
    m_capacity = next;
    return true;
}

void LogStreamBuf::AppendSlow(const char* source, std::size_t count) {
    // 扩容到「现有内容 + 新增内容」都放得下，然后整体追加一次。
    if (!Grow(count)) return;
    std::memcpy(m_base + m_size, source, count);
    m_size += count;
}

namespace {

/// 直接写裸缓冲的小块拷贝；容量不足返回 false（调用方回退慢路径）。
inline bool CopyRaw(char* dst, std::size_t capacity, const char* source, std::size_t size,
                    std::size_t* written) noexcept {
    if (size > capacity) return false;
    std::memcpy(dst, source, size);
    *written = size;
    return true;
}

/// 同上，源为 NUL 结尾字符串（`__FILE__`/`__func__` 与级别名）。
inline bool CopyCStrRaw(char* dst, std::size_t capacity, const char* source,
                        std::size_t* written) noexcept {
    return CopyRaw(dst, capacity, source, std::strlen(source), written);
}

/// 无符号整数直接写裸缓冲（`to_chars` 不经过 `std::string`，零中间拷贝）。
inline bool FormatUnsignedRaw(char* dst, std::size_t capacity, std::uint64_t value,
                              std::size_t* written) noexcept {
    const auto result = std::to_chars(dst, dst + capacity, value);
    if (result.ec != std::errc()) return false;
    *written = static_cast<std::size_t>(result.ptr - dst);
    return true;
}

/// 有符号整数直接写裸缓冲。
inline bool FormatSignedRaw(char* dst, std::size_t capacity, std::int64_t value,
                            std::size_t* written) noexcept {
    const auto result = std::to_chars(dst, dst + capacity, value);
    if (result.ec != std::errc()) return false;
    *written = static_cast<std::size_t>(result.ptr - dst);
    return true;
}

/// 把无符号整数按十进制追加到 `out`（等价 `ostream <<`，无 locale/分配）。
void AppendUnsigned(std::string& out, std::uint64_t value) {
    char text[24];
    const auto result = std::to_chars(text, text + sizeof(text), value);
    out.append(text, static_cast<std::size_t>(result.ptr - text));
}

/// 把有符号整数按十进制追加到 `out`。
void AppendSigned(std::string& out, std::int64_t value) {
    char text[24];
    const auto result = std::to_chars(text, text + sizeof(text), value);
    out.append(text, static_cast<std::size_t>(result.ptr - text));
}

/**
 * @brief 把 Unix 毫秒时间格式化成 `YYYY-mm-dd HH:MM:SS.mmm` 追加到 `out`。
 *
 * ## 为什么要缓存
 * 原实现每条日志都做 `localtime_r` + `strftime` + `snprintf` + 两次字符串构造，
 * 单条约 100 ns。同一秒内的秒级部分完全相同，这里按线程缓存「上一次格式化过的
 * 秒」，只在跨秒时重新 `strftime`，毫秒部分固定 3 位直接写字符。
 *
 * ## 正确性
 * - 缓存键是整秒，时间戳回退（同一线程内乱序）也会重算；
 * - `localtime_r` 仍然每秒调用一次，因此时区/DST 变更最多延迟一秒生效；
 * - `strftime` 失败时输出空（与旧实现一致），不写毫秒；
 * - **不输出时区名**：默认格式固定为「秒级 + 毫秒」。时区名在 Windows 上是
 *   本地化文本（如「中国标准时间」）、Linux 上是 `CST`，跨平台不一致，因此
 *   本文件与 `DateItem` 都不使用它；需要时区时用数字偏移（如 `+0800`），
 *   或调用方显式传含 `%z` 的自定义格式，两端输出一致。
 */
/// `{time}` 的秒级文本缓存（每线程一份；跨秒才重新 `strftime`）。
struct TimeTextCache {
    std::time_t second{-1};  ///< 已格式化的整秒
    std::size_t length{0};   ///< 秒级文本长度
    bool valid{false};       ///< 上一次 strftime 是否成功
    char text[32]{};         ///< 秒级文本（"YYYY-mm-dd HH:MM:SS"）
};

/// 返回当前线程的时间缓存；`AppendTime` 与 `AppendTimeRaw` 共享同一份。
TimeTextCache& LocalTimeCache() {
    static thread_local TimeTextCache* cache_slot = nullptr;
    if (cache_slot == nullptr) cache_slot = new (std::nothrow) TimeTextCache();
    TimeTextCache& cache = *cache_slot;
    return cache;
}

/// 刷新时间缓存并返回秒级文本长度（0 表示 strftime 失败，与旧实现一致输出空）。
std::size_t RefreshTimeCache(std::uint64_t timestamp_ms) {
    TimeTextCache& cache = LocalTimeCache();
    const auto second = static_cast<std::time_t>(timestamp_ms / 1000);
    if (!cache.valid || cache.second != second) {
        std::tm local{};
#if defined(_WIN32)
        localtime_s(&local, &second);
#else
        localtime_r(&second, &local);
#endif
        cache.length = std::strftime(cache.text, sizeof(cache.text), "%Y-%m-%d %H:%M:%S", &local);
        cache.second = second;
        cache.valid = cache.length != 0;
    }
    return cache.valid ? cache.length : 0;
}

void AppendTime(std::string& out, std::uint64_t timestamp_ms) {
    TimeTextCache& cache = LocalTimeCache();
    const auto length = RefreshTimeCache(timestamp_ms);
    if (length == 0) return;
    out.append(cache.text, length);

    const auto millis = static_cast<unsigned>(timestamp_ms % 1000);
    char tail[4];
    tail[0] = '.';
    tail[1] = static_cast<char>('0' + (millis / 100) % 10);
    tail[2] = static_cast<char>('0' + (millis / 10) % 10);
    tail[3] = static_cast<char>('0' + millis % 10);
    out.append(tail, sizeof(tail));
}

/// 同 `AppendTime`，但直接写裸缓冲；容量不足返回 false（调用方回退慢路径）。
bool AppendTimeRaw(char* dst, std::size_t capacity, std::uint64_t timestamp_ms,
                   std::size_t* written) noexcept {
    TimeTextCache& cache = LocalTimeCache();
    const auto length = RefreshTimeCache(timestamp_ms);
    if (length == 0) {
        *written = 0;
        return true;
    }
    if (length + 4 > capacity) return false;
    std::memcpy(dst, cache.text, length);
    const auto millis = static_cast<unsigned>(timestamp_ms % 1000);
    dst[length] = '.';
    dst[length + 1] = static_cast<char>('0' + (millis / 100) % 10);
    dst[length + 2] = static_cast<char>('0' + (millis / 10) % 10);
    dst[length + 3] = static_cast<char>('0' + millis % 10);
    *written = length + 4;
    return true;
}

/** @brief 将一个格式项对象追加到流中。 */
class TextItem final : public LogFormatter::Item {
public:
    explicit TextItem(std::string text) : m_text(std::move(text)) {}

    void Format(std::ostream& stream, const LogRecord&) const override {
        stream << m_text;
    }

    void FormatTo(std::string& out, const LogRecord&) const override { out.append(m_text); }

    /// 固定文本直接写裸缓冲（常见 1~2 字节，逐字节避免 libc memcpy 调用）。
    bool FormatToRaw(char* dst, std::size_t capacity, std::size_t* written,
                     const LogRecord&) const override {
        const std::size_t size = m_text.size();
        if (size > capacity) return false;
        for (std::size_t index = 0; index < size; ++index) dst[index] = m_text[index];
        *written = size;
        return true;
    }

private:
    std::string m_text;  ///< 固定文本；TextItem 构造时写入，Format 只读
};

/** @brief 输出日志记录中一个简单字符串或数字字段的格式项。 */
class FieldItem final : public LogFormatter::Item {
public:
    enum class Field : std::uint8_t {
        Level,
        Logger,
        Message,
        Thread,
        Fiber,
        Elapse,
        ThreadName,
        File,
        Line,
        Function,
    };

    explicit FieldItem(Field field) : m_field(field) {}

    void Format(std::ostream& stream, const LogRecord& record) const override {
        switch (m_field) {
            case Field::Level: stream << ToString(record.level); break;
            case Field::Logger: stream << record.logger; break;
            case Field::Message: stream << record.message; break;
            case Field::Thread: stream << record.thread_id; break;
            case Field::Fiber: stream << record.fiber_id; break;
            case Field::Elapse: stream << record.elapse_ms; break;
            case Field::ThreadName: stream << record.thread_name; break;
            case Field::File: stream << record.File(); break;
            case Field::Line: stream << record.line; break;
            case Field::Function: stream << record.Function(); break;
        }
    }

    /// 零流路径：字符串直接 append，整数走 `to_chars`（输出与 `ostream` 一致）。
    void FormatTo(std::string& out, const LogRecord& record) const override {
        switch (m_field) {
            case Field::Level: out.append(ToString(record.level)); break;
            case Field::Logger: out.append(record.logger); break;
            case Field::Message: out.append(record.message); break;
            case Field::Thread: AppendUnsigned(out, record.thread_id); break;
            case Field::Fiber: AppendUnsigned(out, record.fiber_id); break;
            case Field::Elapse: AppendUnsigned(out, record.elapse_ms); break;
            case Field::ThreadName: out.append(record.thread_name); break;
            case Field::File: out.append(record.File()); break;
            case Field::Line: AppendSigned(out, record.line); break;
            case Field::Function: out.append(record.Function()); break;
        }
    }

    /// 零流零拷贝路径：字段直接写裸缓冲；容器不足时返回 false 交给慢路径。
    bool FormatToRaw(char* dst, std::size_t capacity, std::size_t* written,
                     const LogRecord& record) const override {
        switch (m_field) {
            case Field::Level: return CopyCStrRaw(dst, capacity, ToString(record.level), written);
            case Field::Logger:
                return CopyRaw(dst, capacity, record.logger.data(), record.logger.size(), written);
            case Field::Message:
                return CopyRaw(dst, capacity, record.message.data(), record.message.size(), written);
            case Field::Thread:
                return FormatUnsignedRaw(dst, capacity, record.thread_id, written);
            case Field::Fiber:
                return FormatUnsignedRaw(dst, capacity, record.fiber_id, written);
            case Field::Elapse:
                return FormatUnsignedRaw(dst, capacity, record.elapse_ms, written);
            case Field::ThreadName:
                return CopyRaw(dst, capacity, record.thread_name.data(), record.thread_name.size(),
                                written);
            case Field::File: return CopyCStrRaw(dst, capacity, record.File(), written);
            case Field::Line: return FormatSignedRaw(dst, capacity, record.line, written);
            case Field::Function: return CopyCStrRaw(dst, capacity, record.Function(), written);
        }
        return false;
    }

private:
    Field m_field;  ///< 要输出的字段枚举；构造时固定，Format 按它 switch
};

/** @brief 按 strftime 规则输出日志时间的格式项。 */
class DateItem final : public LogFormatter::Item {
public:
    explicit DateItem(std::string format) : m_format(std::move(format)) {}

    void Format(std::ostream& stream, const LogRecord& record) const override {
        const auto seconds = static_cast<std::time_t>(record.timestamp_ms / 1000);
        std::tm local_time{};
#if defined(_WIN32)
        localtime_s(&local_time, &seconds);
#else
        localtime_r(&seconds, &local_time);
#endif
        char buffer[128]{};
        if (std::strftime(buffer, sizeof(buffer), m_format.c_str(), &local_time) != 0) {
            stream << buffer;
        }
    }

    /// 零流路径：strftime 一次到栈缓冲后整体追加（自定义模式低频，不缓存）。
    void FormatTo(std::string& out, const LogRecord& record) const override {
        const auto seconds = static_cast<std::time_t>(record.timestamp_ms / 1000);
        std::tm local_time{};
#if defined(_WIN32)
        localtime_s(&local_time, &seconds);
#else
        localtime_r(&seconds, &local_time);
#endif
        char buffer[128]{};
        if (std::strftime(buffer, sizeof(buffer), m_format.c_str(), &local_time) != 0) {
            out.append(buffer);
        }
    }

    /// 零流路径：strftime 到栈缓冲后直接写裸缓冲（自定义时间模式低频，不缓存）。
    bool FormatToRaw(char* dst, std::size_t capacity, std::size_t* written,
                     const LogRecord& record) const override {
        const auto seconds = static_cast<std::time_t>(record.timestamp_ms / 1000);
        std::tm local_time{};
#if defined(_WIN32)
        localtime_s(&local_time, &seconds);
#else
        localtime_r(&seconds, &local_time);
#endif
        char buffer[128]{};
        if (std::strftime(buffer, sizeof(buffer), m_format.c_str(), &local_time) == 0) return false;
        return CopyRaw(dst, capacity, buffer, std::strlen(buffer), written);
    }

private:
    std::string m_format;  ///< strftime 模式；DateItem 构造时固定，Format 读
};

/** @brief 输出带毫秒部分的默认时间格式项，对应 `{time}`。 */
class TimeItem final : public LogFormatter::Item {
public:
    void Format(std::ostream& stream, const LogRecord& record) const override {
        std::string text;
        AppendTime(text, record.timestamp_ms);
        stream << text;
    }

    void FormatTo(std::string& out, const LogRecord& record) const override {
        AppendTime(out, record.timestamp_ms);
    }

    bool FormatToRaw(char* dst, std::size_t capacity, std::size_t* written,
                     const LogRecord& record) const override {
        return AppendTimeRaw(dst, capacity, record.timestamp_ms, written);
    }
};

std::unordered_map<std::string, LogFormatter::ItemFactory>& FormatRegistry() {
    static std::unordered_map<std::string, LogFormatter::ItemFactory> registry;
    return registry;
}

std::mutex& FormatRegistryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::once_flag& BuiltinFormatFlag() {
    static std::once_flag flag;
    return flag;
}

/**
 * @brief 用 `std::call_once` 注册全部内置格式项，保证多线程只初始化一次。
 *
 * ## 步骤
 * step1. `call_once` 保证注册只执行一次，避免重复插入改变已有工厂；
 * step2. `add` 辅助函数每次注册都取注册表锁；
 * step3. 注册单字符别名与命名别名（`m`/`level` 等都指向同一字段）；
 * step4. 注册 `%d`/`%%`/`%T`/`%n`/`{time}` 等需要特殊处理的项。
 *
 * @note 工厂对象只捕获不可变的字段枚举，格式化热路径不查表。
 */
void EnsureBuiltinFormats() {
    // step1: 内置项必须只注册一次；重复注册会与用户覆盖冲突
    std::call_once(BuiltinFormatFlag(), [] {
        // 内置项的工厂只保存不可变的字段枚举，构造后格式化无需查表。
        // step2: 每个 add 都在锁内 emplace，已存在的 key 不会被覆盖
        const auto add = [](const char* key, FieldItem::Field field) {
            std::lock_guard<std::mutex> lock(FormatRegistryMutex());
            FormatRegistry().emplace(key, [field](const std::string&) {
                return std::make_shared<FieldItem>(field);
            });
        };
        // step3: 单字符与命名别名映射到同一 Field，保持 Sylar 兼容
        add("m", FieldItem::Field::Message);
        add("p", FieldItem::Field::Level);
        add("N", FieldItem::Field::Logger);
        add("e", FieldItem::Field::Elapse);
        add("E", FieldItem::Field::Elapse);
        add("f", FieldItem::Field::File);
        add("l", FieldItem::Field::Line);
        add("t", FieldItem::Field::Thread);
        add("F", FieldItem::Field::Fiber);
        add("c", FieldItem::Field::ThreadName);
        add("logger", FieldItem::Field::Logger);
        add("level", FieldItem::Field::Level);
        add("message", FieldItem::Field::Message);
        add("thread", FieldItem::Field::Thread);
        add("fiber", FieldItem::Field::Fiber);
        add("elapse", FieldItem::Field::Elapse);
        add("thread_name", FieldItem::Field::ThreadName);
        add("file", FieldItem::Field::File);
        add("line", FieldItem::Field::Line);
        add("function", FieldItem::Field::Function);
        // step4: 需要选项/特殊文本的项单独注册
        {
            std::lock_guard<std::mutex> lock(FormatRegistryMutex());
            FormatRegistry().emplace("d", [](const std::string& option) {
                return std::make_shared<DateItem>(
                    option.empty() ? "%Y-%m-%d %H:%M:%S" : option);
            });
            FormatRegistry().emplace("%", [](const std::string&) {
                return std::make_shared<TextItem>("%");
            });
            FormatRegistry().emplace("T", [](const std::string&) {
                return std::make_shared<TextItem>("\t");
            });
            FormatRegistry().emplace("n", [](const std::string&) {
                return std::make_shared<TextItem>("\n");
            });
            FormatRegistry().emplace("__time", [](const std::string&) {
                return std::make_shared<TimeItem>();
            });
        }
    });
}

LogFormatter::Item::ptr FindFormatItem(const std::string& key, const std::string& option) {
    LogFormatter::ItemFactory factory;
    {
        std::lock_guard<std::mutex> lock(FormatRegistryMutex());
        const auto it = FormatRegistry().find(key);
        if (it != FormatRegistry().end()) factory = it->second;
    }
    // 工厂属于用户代码，不能在注册表锁内执行，避免回调再次注册格式项时死锁。
    return factory ? factory(option) : nullptr;
}

std::string ResolveBraceKey(std::string_view token) {
    if (token == "time") return "__time";
    return std::string(token);
}

/**
 * @brief 把 `{name}` 或 `%x{opt}` 模式解析成 Item 链。
 *
 * ## 步骤
 * step1. 确保内置格式项已注册；
 * step2. 准备输出链与「待 flush 的纯文本」缓冲；
 * step3. `append_item`：查工厂；找不到就把原文字面量留在文本里并置 error；
 * step4. 扫描 `{...}` 命名占位符；闭合则解析并跳过整段；
 * step5. 普通字符累积到文本；单独的 `%` 原样保留；
 * step6. `%x{option}`：解析选项；缺 `}` 时把剩余模式原样保留并置 error；
 * step7. 收尾 flush 文本，返回 Item 链。
 *
 * ## 失败语义
 * 未知/未闭合占位符不会抛异常，而是原样保留 + `*error = true`；调用方
 * （`PatternFormatter`）据此让 `HasError()` 为真。
 */
std::vector<LogFormatter::Item::ptr> ParsePattern(const std::string& pattern, bool* error) {
    EnsureBuiltinFormats();
    // step2: items 是最终链；text 暂存相邻纯文本，避免每个字符一个 Item
    std::vector<LogFormatter::Item::ptr> items;
    std::string text;
    const auto flush_text = [&] {
        if (!text.empty()) {
            items.push_back(std::make_shared<TextItem>(std::move(text)));
            text.clear();
        }
    };
    // step3: 工厂查不到时保留字面量，便于用户看到原始模式
    const auto append_item = [&](const std::string& key, const std::string& option,
                                 const std::string& literal) {
        auto item = FindFormatItem(key, option);
        if (!item) {
            text += literal;
            if (error) *error = true;
            return;
        }
        flush_text();
        items.push_back(std::move(item));
    };
    // step4: 主扫描循环；两种语法共用同一条 Item 链
    for (std::size_t index = 0; index < pattern.size(); ++index) {
        if (pattern[index] == '{') {
            const auto end = pattern.find('}', index + 1);
            if (end != std::string::npos) {
                const auto token = pattern.substr(index + 1, end - index - 1);
                const auto key = ResolveBraceKey(token);
                append_item(key, {}, pattern.substr(index, end - index + 1));
                index = end;
                continue;
            }
        }
        // step5: 非 `%` 字符进入文本缓冲，连续文本最后合并成一个 TextItem
        if (pattern[index] != '%') {
            text.push_back(pattern[index]);
            continue;
        }
        if (index + 1 >= pattern.size()) {
            text.push_back('%');
            continue;
        }
        // step6: `%` 后可能跟 `{option}`；缺右花括号时整段保留
        const auto token_start = index;
        const char code = pattern[++index];
        std::string key(1, code);
        std::string option;
        if (index + 1 < pattern.size() && pattern[index + 1] == '{') {
            const auto end = pattern.find('}', index + 2);
            if (end == std::string::npos) {
                text.append(pattern, token_start, pattern.size() - token_start);
                if (error) *error = true;
                index = pattern.size();
                continue;
            }
            option = pattern.substr(index + 2, end - index - 2);
            index = end;
        }
        append_item(key, option, pattern.substr(token_start, index - token_start + 1));
    }
    // step7: 收尾：把最后一段纯文本物化成 TextItem
    flush_text();
    return items;
}

std::uint64_t CurrentTimeMs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

std::uint64_t CurrentThreadId() noexcept {
    // 线程 ID 在进程内对同一线程恒定，每条日志重新哈希没有意义；
    // thread_local 缓存后热路径只剩一次 TLS 读。
    static thread_local const std::uint64_t cached =
        static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return cached;
}

}  // namespace

const char* ToString(Level level) noexcept {
    switch (level) {
        case Level::Trace: return "TRACE";
        case Level::Debug: return "DEBUG";
        case Level::Info: return "INFO";
        case Level::Notice: return "NOTICE";
        case Level::Warn: return "WARN";
        case Level::Error: return "ERROR";
        case Level::Crit: return "CRIT";
        case Level::Alert: return "ALERT";
        case Level::Critical: return "CRITICAL";
        case Level::Off: return "OFF";
    }
    return "UNKNOWN";
}

/// 注册用户自定义日志格式项。
/// 执行流程：
/// 1. 校验 key 和工厂函数；
/// 2. 获取格式项注册表锁；
/// 3. 拒绝重复 key，成功后发布工厂；
/// 4. 后续创建的 PatternFormatter 会把工厂实例化为 Item 链。
/// @param key 格式项名称，可以是单字符或命名字符串。
/// @param factory Item 工厂，参数为格式项附加选项。
/// @return 注册成功返回 true，参数无效或名称冲突返回 false。
bool LogFormatter::AddFormat(std::string key, ItemFactory factory) {
    if (key.empty() || !factory) return false;
    EnsureBuiltinFormats();
    std::lock_guard<std::mutex> lock(FormatRegistryMutex());
    return FormatRegistry().emplace(std::move(key), std::move(factory)).second;
}

/// 注册不带格式选项的日志格式项工厂。
/// @param key 格式项名称。
/// @param factory 无参数 Item 工厂。
/// @return 注册成功返回 true，参数无效或名称冲突返回 false。
bool LogFormatter::AddFormat(std::string key, std::function<Item::ptr()> factory) {
    if (!factory) return false;
    return AddFormat(std::move(key), [factory = std::move(factory)](const std::string&) {
        return factory();
    });
}

/// 删除日志格式项注册。
/// @param key 要删除的格式项名称。
/// @return 存在并删除返回 true，否则返回 false。
bool LogFormatter::RemoveFormat(const std::string& key) {
    EnsureBuiltinFormats();
    std::lock_guard<std::mutex> lock(FormatRegistryMutex());
    return FormatRegistry().erase(key) != 0;
}

/// 查询日志格式项是否已经注册。
/// @param key 要查询的格式项名称。
/// @return 已注册返回 true。
bool LogFormatter::HasFormat(const std::string& key) {
    EnsureBuiltinFormats();
    std::lock_guard<std::mutex> lock(FormatRegistryMutex());
    return FormatRegistry().find(key) != FormatRegistry().end();
}

/// 返回格式项注册表名称快照。
/// @return 当前注册的名称列表；调用方可以安全地在锁外遍历。
std::vector<std::string> LogFormatter::Formats() {
    EnsureBuiltinFormats();
    std::vector<std::string> result;
    std::lock_guard<std::mutex> lock(FormatRegistryMutex());
    result.reserve(FormatRegistry().size());
    for (const auto& entry : FormatRegistry()) result.push_back(entry.first);
    return result;
}

bool ParseLevel(std::string_view text, Level* level) noexcept {
    if (!level) return false;
    std::string value(text);
    for (auto& character : value) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    if (value == "trace") *level = Level::Trace;
    else if (value == "debug") *level = Level::Debug;
    else if (value == "info") *level = Level::Info;
    else if (value == "notice") *level = Level::Notice;
    else if (value == "warn" || value == "warning") *level = Level::Warn;
    else if (value == "error") *level = Level::Error;
    else if (value == "crit") *level = Level::Crit;
    else if (value == "alert") *level = Level::Alert;
    else if (value == "critical" || value == "fatal") *level = Level::Critical;
    else if (value == "off") *level = Level::Off;
    else return false;
    return true;
}

bool MinimumLevelFilter::Accept(const LogRecord& record) const {
    const auto minimum = m_level.load(std::memory_order_acquire);
    return minimum != Level::Off && record.level != Level::Off &&
           record.level >= minimum;
}

PatternFormatter::PatternFormatter(std::string pattern) : m_pattern(std::move(pattern)) {
    m_items = ParsePattern(m_pattern, &m_error);
}

std::string PatternFormatter::Format(const LogRecord& record) const {
    // 直接写 string：不再构造 ostringstream，也不做 str() 的二次深拷贝。
    // 160 B 覆盖默认 pattern 下常见一行（约 110~130 B），避免首次扩容。
    std::string out;
    out.reserve(160);
    FormatTo(out, record);
    return out;
}

/**
 * @brief 把一条日志拼装进 `out`：优先用线程局部栈缓冲一次成型，否则逐项回退。
 *
 * ## 步骤
 * step1. 逐项调用 `FormatToRaw` 写入线程局部栈缓冲；内置项全部支持，因此默认
 *        格式（约 178 B）不产生任何 `std::string::append` / 小 `memmove`；
 * step2. 全部成功 -> 一次 `out.assign()` 覆盖输出（每条日志只一次大拷贝）；
 * step3. 任一项不支持（用户自定义 Item）或超长 -> 清空缓冲，按旧路径逐项
 *        `FormatTo(out, record)`，保证行为与性能与旧实现完全一致。
 *
 * ## 为什么用线程局部缓冲
 * `PatternFormatter` 被多个 worker 共享，回调期间不能有可变成员；栈缓冲容量
 * 512 B，超出即回退，不会截断。重入路径（用户 Item 在 FormatTo 里再格式化）
 * 只在回退分支发生，此时外层已不再读取栈缓冲。
 */
void PatternFormatter::FormatTo(std::string& out, const LogRecord& record) const {
    // step1: 快路径只在全部内置项都支持时成立；容量不足立即放弃
    char scratch[512];
    std::size_t used = 0;
    bool raw_ok = true;
    for (const auto& item : m_items) {
        if (!item) continue;
        std::size_t written = 0;
        if (!item->FormatToRaw(scratch + used, sizeof(scratch) - used, &written, record)) {
            raw_ok = false;
            break;
        }
        used += written;
    }
    // step2: 整行只做一次覆盖写
    if (raw_ok) {
        out.assign(scratch, used);
        return;
    }
    // step3: 回退到逐项 append（含自定义 Item / 超长行）
    out.clear();
    for (const auto& item : m_items) {
        if (item) item->FormatTo(out, record);
    }
}

namespace {

/**
 * @brief 按规范化路径共享的进程级写锁（D-02）。
 *
 * 同一进程内多个 `FileSink` 指向同一路径时，各自的 `m_mutex` 不跨实例；
 * 这里用「路径 -> 弱引用 mutex」注册表让它们共享一把写锁，串行化
 * 「写 / 轮转 / 重开」。弱引用保证最后一个 Sink 析构后锁自然回收。
 */
std::shared_ptr<std::mutex> PathWriteMutexFor(const std::string& path) {
    static std::mutex registry_mutex;
    static std::unordered_map<std::string, std::weak_ptr<std::mutex>> registry;
    std::string key = path;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(path, error);
    if (!error) key = absolute.lexically_normal().string();
    std::lock_guard<std::mutex> lock(registry_mutex);
    auto& slot = registry[key];
    if (auto existing = slot.lock()) return existing;
    auto created = std::make_shared<std::mutex>();
    slot = created;
    return created;
}

/**
 * @brief 以追加模式打开且禁用用户态缓冲的流（D-02）。
 *
 * `O_APPEND`（`std::ios::app`）让每次 `write(2)` 的偏移与写入在内核内原子；
 * 关闭 `filebuf` 后每条格式化记录只对应一次 `write(2)`，同进程多实例由
 * 路径锁串行化，跨进程也不会把一行拆成两段。
 */
std::unique_ptr<std::ofstream> OpenAppendStream(const std::string& path) {
    auto stream = std::make_unique<std::ofstream>();
    // libstdc++ 只在流未打开时记录 pubsetbuf(nullptr, 0)，因此先设置再 open。
    (void)stream->rdbuf()->pubsetbuf(nullptr, 0);
    stream->open(path, std::ios::app | std::ios::out);
    if (!stream->is_open()) return nullptr;
    return stream;
}

}  // namespace

FileSink::FileSink(std::string path)
    : m_path(std::move(path)), m_path_mutex(PathWriteMutexFor(m_path)) {
    Reopen();
}

std::string FileSink::last_error() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_last_error;
}

void FileSink::SetLastErrorLocked(std::string message) {
    m_write_errors.fetch_add(1, std::memory_order_relaxed);
    m_last_error = std::move(message);
}

/**
 * @brief 锁内重开文件；失败保留旧流（D-03）。
 *
 * ## 步骤
 * step1. 非强制调用做 100 ms 限频，避免磁盘故障时每条日志都 open 一次；
 * step2. 创建父目录并以无缓冲追加模式打开；
 * step3. 只有成功才替换 `m_stream`；失败记录 `last_error` 并保留旧流，
 *        已打开的 fd 仍可继续写，不会因为一次拒绝而丢后续日志。
 */
bool FileSink::TryReopenLocked(bool force) {
    const auto now = std::chrono::steady_clock::now();
    if (!force && m_reopen_attempted &&
        now - m_last_reopen_attempt < std::chrono::milliseconds(100)) {
        return false;
    }
    m_last_reopen_attempt = now;
    m_reopen_attempted = true;
    try {
        const auto parent = std::filesystem::path(m_path).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent);
        auto stream = OpenAppendStream(m_path);
        if (!stream) {
            SetLastErrorLocked("打开日志文件失败: " + m_path);
            return false;
        }
        m_stream = std::move(stream);
        m_file_stream = static_cast<std::ofstream*>(m_stream.get());
        m_last_error.clear();
        return true;
    } catch (...) {
        SetLastErrorLocked("打开日志文件异常: " + m_path);
        return false;
    }
}

/**
 * @brief 写一条日志到文件（路径锁内只写，Warn+ 立即刷盘）。
 *
 * ## 步骤
 * step1. 取实例锁 + 共享路径锁（同进程多实例串行化，D-02）；
 * step2. 流为空或状态坏时按限频自动重开；失败保留旧流并计数（D-03）；
 * step3. 一次 `stream->write()` 写出整条格式化文本（无用户态缓冲 = 一次 write）；
 * step4. 立即 `flush()`：MSVC 的 `basic_filebuf::setbuf` 是空操作，
 *        `pubsetbuf(nullptr, 0)` 不生效，超过内部缓冲区的记录会被拆成多次系统写；
 *        同路径多实例下第二次写可能被别的实例插入而出现半行（D-02 在 MSVC 回归）。
 *        写完即 flush 让本条记录在持有路径锁期间完整落盘，与 libstdc++ 的无缓冲语义对齐。
 */
void FileSink::Write(const LogRecord& record, std::string_view formatted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::lock_guard<std::mutex> path_lock(*m_path_mutex);
    if (m_file_stream == nullptr || !m_file_stream->good()) {
        if (!TryReopenLocked(false)) return;
    }
    m_file_stream->write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
    if (!m_file_stream->good()) {
        SetLastErrorLocked("写入日志文件失败: " + m_path);
        return;
    }
    // MSVC 上 setbuf 不生效：每条记录写完立即 flush，保证整条记录一次落盘（D-02）。
    (void)record;
    m_file_stream->flush();
}

void FileSink::Flush() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::lock_guard<std::mutex> path_lock(*m_path_mutex);
    if (m_file_stream != nullptr) m_file_stream->flush();
}

/**
 * @brief 显式重开日志文件（追加模式）。
 *
 * @return 成功返回 true；失败返回 false 且保留旧流，原因见 `last_error()`。
 */
bool FileSink::Reopen() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::lock_guard<std::mutex> path_lock(*m_path_mutex);
    return TryReopenLocked(true);
}

RotatingFileSink::RotatingFileSink(std::string path, std::size_t max_bytes,
                                   std::size_t max_files)
    : FileSink(std::move(path)), m_max_bytes(max_bytes), m_max_files(max_files) {
    // 进程重启后继续追加同一个文件时，旋转阈值必须包含已有字节数；
    // 否则第一次写入会暂时突破 max_bytes。
    std::error_code error;
    const auto existing = std::filesystem::file_size(m_path, error);
    if (!error) {
        m_bytes = existing;
    }
}

/**
 * @brief 写日志并在超过容量时滚动备份。
 *
 * ## 步骤
 * step1. 取锁，判断 `m_bytes + 本次长度` 是否超限；
 * step2. 超限时关闭流，从高到低重命名 `path.N-1 -> path.N`；
 * step3. 删除当前文件并以 `app` 模式重建，`m_bytes` 清零；
 * step4. 写入本次文本并累加 `m_bytes`。
 *
 * ## 边界
 * 单条记录本身就超过 `max_bytes` 时仍会写入（滚动后从空文件开始，不会死循环）。
 */
void RotatingFileSink::Write(const LogRecord&, std::string_view formatted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::lock_guard<std::mutex> path_lock(*m_path_mutex);
    // step1: 上一轮旋转/重开失败可能留下坏流；入口限频重开，不再永久丢弃（D-03）。
    if (m_file_stream == nullptr || !m_file_stream->good()) {
        if (!TryReopenLocked(false)) return;
    }
    // step2: 先滚动再写，避免本次记录被拆到两个文件。
    if (m_max_bytes != 0 && m_bytes + formatted.size() > m_max_bytes) {
        if (m_file_stream != nullptr) m_file_stream->close();
        bool rotation_failed = false;
        for (std::size_t i = m_max_files; i > 0; --i) {
            const auto source = i == 1 ? m_path : m_path + "." + std::to_string(i - 1);
            const auto target = m_path + "." + std::to_string(i);
            // 必须用 error_code 版：抛异常版在权限错/路径异常时会抛 filesystem_error，
            // 一路穿过 noexcept 的 ~BufferedSink -> std::terminate（A4 第 3 轮新 P1，
            // 实测 SIGABRT）。
            std::error_code exists_error;
            const bool source_exists = std::filesystem::exists(source, exists_error);
            if (exists_error) {
                rotation_failed = true;
                break;
            }
            if (source_exists) {
                std::error_code error;
                std::filesystem::remove(target, error);
                std::filesystem::rename(source, target, error);
                if (error) {
                    // rename 失败（目标被占/只读/跨进程）时不能继续走 remove(m_path)：
                    // 那会删掉当前文件、把整段日志丢掉且无错误计数（A4 P1-2）。
                    // 放弃本轮滚动，维持现有文件继续写（下次再试）。
                    rotation_failed = true;
                    break;
                }
            }
        }
        if (rotation_failed) {
            // 重新打开当前文件（旧流已 close）；失败时保留 m_bytes：文件没有被
            // rename，大小不变，不能把它归零后假装空文件（D-03）。
            if (!TryReopenLocked(true)) {
                SetLastErrorLocked("轮转失败后重开日志文件失败: " + m_path);
            }
        } else {
            std::error_code error;
            std::filesystem::remove(m_path, error);
            m_stream.reset();
            // 重置后必须同步裸指针：下面写入走 m_file_stream，不同步就写到已释放
            // 的 ofstream（UAF），触发滚动的那条日志丢失（滚动分支此前漏了
            // FileSink::Reopen 的同步步骤，实测 20 条 × 45B / max=300 时丢 1 条）。
            m_file_stream = nullptr;
            m_bytes = 0;
            if (!TryReopenLocked(true)) {
                // 归档已完成，仅新建失败；错误计数 + last_error 可观测，
                // 后续 Write 入口会限频重开，不再永久丢日志（D-03）。
                SetLastErrorLocked("轮转后新建日志文件失败: " + m_path);
                return;
            }
        }
    }
    if (m_file_stream == nullptr) return;
    m_file_stream->write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
    if (!m_file_stream->good()) {
        SetLastErrorLocked("写入日志文件失败: " + m_path);
        return;
    }
    m_bytes += formatted.size();
}

void StdoutSink::Write(const LogRecord&, std::string_view formatted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::cout.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
}

void StderrSink::Write(const LogRecord&, std::string_view formatted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::cerr.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
}

void MemorySink::Write(const LogRecord&, std::string_view formatted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lines.emplace_back(formatted);
}

std::vector<std::string> MemorySink::Snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lines;
}

void MemorySink::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lines.clear();
}

void CallbackSink::Write(const LogRecord& record, std::string_view formatted) {
    if (m_callback) m_callback(record, formatted);
}

LogItemWorker::LogItemWorker(LogFilter::ptr filter, LogFormatter::ptr formatter,
                             LogSink::ptr sink) {
    auto published = std::make_unique<const Snapshot>(
        Snapshot{std::move(filter), std::move(formatter), std::move(sink)});
    m_snapshot.store(published.get(), std::memory_order_release);
    m_snapshot_versions.push_back(std::move(published));
}

namespace {

/// 当前线程的 Submit 嵌套深度；>0 表示正在执行用户 Formatter/Sink 代码。
thread_local std::uint32_t t_submit_depth = 0;
/// 进程内累计因重入被丢弃的记录数；热路径只在重入分支做一次原子加。
std::atomic<std::uint64_t> g_reentrant_drops{0};

/// 用 RAII 维护 Submit 嵌套深度，异常路径也能恢复。
class SubmitDepthGuard final {
public:
    SubmitDepthGuard() noexcept { ++t_submit_depth; }
    ~SubmitDepthGuard() noexcept { --t_submit_depth; }
    SubmitDepthGuard(const SubmitDepthGuard&) = delete;
    SubmitDepthGuard& operator=(const SubmitDepthGuard&) = delete;
};

}  // namespace

std::uint64_t LogItemWorker::ReentrantDropCount() noexcept {
    return g_reentrant_drops.load(std::memory_order_relaxed);
}

void LogItemWorker::ResetReentrantDropCount() noexcept {
    g_reentrant_drops.store(0, std::memory_order_relaxed);
}

/**
 * @brief 提交一条记录：重入守卫 -> 过滤 -> 格式化 -> 写 Sink。
 *
 * ## 步骤
 * step0. 线程局部重入检查：本线程已在 Formatter/Sink 用户代码里则丢弃并计数；
 * step1. 原子读一次配置快照（热路径不加锁）；
 * step2. 任一组件为空或 filter 拒绝 -> 返回 false，不格式化；
 * step3. 调用户 Formatter 与 Sink —— 此时**没有持有任何 Worker 锁**；
 * step4. 返回是否真正写出。
 *
 * ## 为什么既要锁外调用又要重入守卫
 * 自定义 Sink 可能在 Write 里再次打日志：持锁调用会递归锁死，锁外调用则会
 * 沿同一线程无限递归直到栈溢出。重入守卫把「再次打日志」变成可观测的丢弃，
 * 让日志系统在任何用户 Sink 下都不会破坏调用线程的栈。
 */
bool LogItemWorker::Submit(const LogRecord& record) {
    // step0: 同一线程已经在某条日志的 Formatter/Sink 里，再写日志会沿同一
    // 调用栈递归（每层 LogLine 析构都会再次进入这里）。直接丢弃并计数，
    // 保证 Sink 里写日志不会把业务线程打爆。
    if (t_submit_depth != 0) {
        g_reentrant_drops.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const auto* snapshot = m_snapshot.load(std::memory_order_acquire);
    if (snapshot == nullptr) return false;
    // 不在 Worker 锁内调用用户 Formatter/Sink；这样自定义 Sink 再次记录
    // 日志时不会形成同一 Worker 的递归锁死。
    const SubmitDepthGuard depth_guard;
    // step2: 先过滤，省掉未通过记录的格式化开销。
    if (!snapshot->filter || !snapshot->formatter || !snapshot->sink ||
        !snapshot->filter->Accept(record)) return false;
    // step3: 锁外调用用户代码；重入的日志由 step0 的守卫丢弃。
    // 复用线程局部缓冲：首次格式化后容量常驻，后续每条日志零分配。
    // 重入已被 step0 丢弃，所以同一线程不会有第二条日志覆盖同一块缓冲。
    //
    // 注意：**不能**用 `static thread_local std::string`——MinGW-w64 的
    // emutls 析构顺序是 libgcc_s 的 __mingwthr_run_key_dtors 先释放 emutls
    // 块、exe CRT 的 run_dtor_list 后跑 C++ 析构，析构访问已释放块 →
    // 0xC0000374（大任务 4 根因，见 fiber 同模式修复）。平凡指针 + 惰性
    // new（故意泄漏，进程生命周期）无析构，也就没有顺序问题。
    static thread_local std::string* t_formatted = nullptr;
    if (t_formatted == nullptr) {
        t_formatted = new std::string();
    }
    snapshot->formatter->FormatTo(*t_formatted, record);
    snapshot->sink->Write(record, *t_formatted);
    return true;
}

void LogItemWorker::SetFilter(LogFilter::ptr filter) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto* current = m_snapshot.load(std::memory_order_acquire);
    auto next = std::make_unique<Snapshot>(current != nullptr ? *current : Snapshot{});
    next->filter = std::move(filter);
    m_snapshot.store(next.get(), std::memory_order_release);
    m_snapshot_versions.push_back(std::move(next));
}
void LogItemWorker::SetMinimumLevel(Level level) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto* current = m_snapshot.load(std::memory_order_acquire);
    if (current != nullptr) {
        if (auto filter = std::dynamic_pointer_cast<MinimumLevelFilter>(current->filter)) {
            filter->SetLevel(level);
        }
    }
}
void LogItemWorker::SetFormatter(LogFormatter::ptr formatter) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto* current = m_snapshot.load(std::memory_order_acquire);
    auto next = std::make_unique<Snapshot>(current != nullptr ? *current : Snapshot{});
    next->formatter = std::move(formatter);
    m_snapshot.store(next.get(), std::memory_order_release);
    m_snapshot_versions.push_back(std::move(next));
}
void LogItemWorker::SetSink(LogSink::ptr sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto* current = m_snapshot.load(std::memory_order_acquire);
    auto next = std::make_unique<Snapshot>(current != nullptr ? *current : Snapshot{});
    next->sink = std::move(sink);
    m_snapshot.store(next.get(), std::memory_order_release);
    m_snapshot_versions.push_back(std::move(next));
}
LogSink::ptr LogItemWorker::Sink() const {
    const auto* snapshot = m_snapshot.load(std::memory_order_acquire);
    return snapshot != nullptr ? snapshot->sink : nullptr;
}
void LogItemWorker::Flush() {
    const auto* snapshot = m_snapshot.load(std::memory_order_acquire);
    if (snapshot != nullptr && snapshot->sink) snapshot->sink->Flush();
}

Logger::Logger(std::string name)
    : m_name(std::move(name)) {
    m_worker_versions.push_back(std::make_unique<const std::vector<LogItemWorker::ptr>>(m_workers));
    m_worker_snapshot.store(m_worker_versions.back().get(), std::memory_order_release);
}
void Logger::SetLevel(Level level) noexcept {
    m_level.store(level, std::memory_order_release);
    const auto* workers = m_worker_snapshot.load(std::memory_order_acquire);
    if (workers == nullptr) return;
    for (const auto& worker : *workers) {
        // LoggerManager 重新加载配置时同步更新默认过滤器；用户自定义过滤器
        // 不是 MinimumLevelFilter 时保持原样。
        if (worker) worker->SetMinimumLevel(level);
    }
}
Level Logger::level() const noexcept { return m_level.load(std::memory_order_acquire); }
bool Logger::ShouldLog(Level value) const noexcept {
    const auto minimum = m_level.load(std::memory_order_relaxed);
    return minimum != Level::Off && value != Level::Off && value >= minimum;
}
void PublishLoggerWorkers(
    std::vector<LogItemWorker::ptr>* workers,
    std::atomic<const std::vector<LogItemWorker::ptr>*>* snapshot,
    std::vector<std::unique_ptr<const std::vector<LogItemWorker::ptr>>>* versions) {
    // 旧版本不释放（见 log.hpp 里 m_worker_versions 的说明），读者指针永不悬空。
    versions->push_back(std::make_unique<const std::vector<LogItemWorker::ptr>>(*workers));
    snapshot->store(versions->back().get(), std::memory_order_release);
}
void Logger::AddWorker(LogItemWorker::ptr worker) {
    if (!worker) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_custom_workers.push_back(std::move(worker));
    m_workers = m_default_workers;
    m_workers.insert(m_workers.end(), m_custom_workers.begin(), m_custom_workers.end());
    PublishLoggerWorkers(&m_workers, &m_worker_snapshot, &m_worker_versions);
}

/// 移除一个自定义日志工作单元并发布新的无锁快照。
/// @param worker 要移除的工作单元，按 shared_ptr 身份比较。
/// @return 无；找不到时保持原配置不变。
void Logger::RemoveWorker(const LogItemWorker::ptr& worker) {
    if (!worker) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto iter = std::find(m_custom_workers.rbegin(), m_custom_workers.rend(), worker);
    if (iter == m_custom_workers.rend()) return;
    m_custom_workers.erase(std::next(iter).base());
    m_workers = m_default_workers;
    m_workers.insert(m_workers.end(), m_custom_workers.begin(), m_custom_workers.end());
    PublishLoggerWorkers(&m_workers, &m_worker_snapshot, &m_worker_versions);
}
void Logger::AddDefaultWorker(LogItemWorker::ptr worker) {
    if (!worker) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_default_workers.push_back(std::move(worker));
    m_workers = m_default_workers;
    m_workers.insert(m_workers.end(), m_custom_workers.begin(), m_custom_workers.end());
    PublishLoggerWorkers(&m_workers, &m_worker_snapshot, &m_worker_versions);
}
void Logger::ConfigureDefaults(std::vector<LogItemWorker::ptr> workers) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_default_workers = std::move(workers);
    m_workers = m_default_workers;
    m_workers.insert(m_workers.end(), m_custom_workers.begin(), m_custom_workers.end());
    PublishLoggerWorkers(&m_workers, &m_worker_snapshot, &m_worker_versions);
}
void Logger::ClearWorkers() { std::lock_guard<std::mutex> lock(m_mutex); m_workers.clear(); m_default_workers.clear(); m_custom_workers.clear(); PublishLoggerWorkers(&m_workers, &m_worker_snapshot, &m_worker_versions); }
/**
 * @brief 设置父记录器，拒绝自环与间接环。
 *
 * ## 步骤
 * step1. 取进程级父图锁，串行化所有 SetParent（父链是共享结构）；
 * step2. 从候选父节点沿 `m_parent` 向上走；
 * step3. 遇到 `this` 说明成环，直接返回、不修改；
 * step4. `visited` 去重，已有环的旧图也不会让本函数死循环；
 * step5. 检查通过后取自身锁写入 `m_parent`。
 *
 * ## 为什么需要全局锁
 * 只锁单个 Logger 无法原子地检查整条父链；两个线程同时把对方设为父会各自
 * 通过局部检查。父图锁把「检查 + 写入」变成一个临界区。
 */
void Logger::SetParent(Logger::ptr parent) {
    // 父链是有向树；禁止自环和间接环，避免 Log() 递归永不返回。
    // step1: 父图是多个 Logger 共享的结构，必须用进程级锁串行化
    static std::mutex parent_graph_mutex;
    // step1b: 先拿父图锁，再逐个取节点锁（固定顺序，避免互相等待）
    std::lock_guard<std::mutex> graph_lock(parent_graph_mutex);
    // step2: 为空表示断开父链，无需环检查
    if (parent) {
        // step4: visited 兼作「旧图已有环」的保护，避免无限上升
        const auto candidate = parent;
        std::unordered_set<const Logger*> visited;
        auto current = candidate;
        while (current) {
            if (current.get() == this ||
                !visited.insert(current.get()).second) {
                return;
            }
            std::lock_guard<std::mutex> lock(current->m_mutex);
            current = current->m_parent.lock();
        }
    }
    // step5: 检查通过才写；此时仍持有父图锁，其他 SetParent 不会插入中间态
    std::lock_guard<std::mutex> lock(m_mutex);
    m_parent = std::move(parent);
}
void Logger::SetPropagate(bool propagate) noexcept { m_propagate.store(propagate, std::memory_order_release); }
bool Logger::propagate() const noexcept { return m_propagate.load(std::memory_order_acquire); }
void Logger::Flush() const {
    const auto* workers = m_worker_snapshot.load(std::memory_order_acquire);
    if (workers == nullptr) return;
    for (const auto& worker : *workers) if (worker) worker->Flush();
}
/**
 * @brief 分发一条记录给所有 worker，并按需向父记录器传播。
 *
 * ## 步骤
 * step1. `ShouldLog()` 级别过滤（原子读，无锁）；
 * step2. 原子读 worker 快照，逐个 `Submit()`；
 * step3. 若开启 propagate，取父记录器（弱引用加锁提升）并递归 `Log()`。
 */
void Logger::Log(const LogRecord& record) const {
    Logger::ptr parent;
    if (!ShouldLog(record.level)) return;
    // step2: 无锁读取 worker 快照并逐个提交。
    const auto* workers = m_worker_snapshot.load(std::memory_order_acquire);
    if (workers != nullptr) {
        for (const auto& worker : *workers) (void)worker->Submit(record);
    }
    const bool propagate = m_propagate.load(std::memory_order_acquire);
    if (propagate) { std::lock_guard<std::mutex> lock(m_mutex); parent = m_parent.lock(); }
    // step3: 传播到父记录器（调用方负责避免环）。
    if (propagate && parent) parent->Log(record);
}

LoggerManager& LoggerManager::Instance() { static LoggerManager manager; return manager; }

/**
 * @brief 取/建指定路径的共享 FileSink（D-04）。
 *
 * 同一路径只打开一次文件；`Configure` 热更新复用旧 sink，不再每次重建
 * `FileSink` 并 open 新 fd。路径未变时 fd 数量不随配置次数增长。
 */
std::shared_ptr<FileSink> LoggerManager::SharedFileSinkLocked(const std::string& path) {
    std::string key = path;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(path, error);
    if (!error) key = absolute.lexically_normal().string();
    const auto iter = m_file_sinks.find(key);
    if (iter != m_file_sinks.end()) return iter->second;
    auto sink = std::make_shared<FileSink>(path);
    m_file_sinks.emplace(key, std::move(sink));
    return m_file_sinks[key];
}

LoggerManager::LoggerManager() : m_root(std::make_shared<Logger>("root")) {
    m_loggers.push_back(m_root);
    Configure(m_level, m_stdout_enabled, m_directory, m_file);
}

/**
 * @brief 按名字查找 Logger；不存在则按当前默认配置创建。
 *
 * ## 步骤
 * step1. 取注册表锁，保证「查找 + 创建 + 入表」原子；
 * step2. 线性查找同名 Logger，命中直接返回（注册表通常很小）；
 * step3. 未命中：创建 Logger 并同步当前级别；
 * step4. 用当前 pattern 建共享 `PatternFormatter`；
 * step5. 建默认 worker：FileSink 必选，stdout 可选；
 * step6. 非 root 的记录器把 root 设为父，形成传播链；
 * step7. 入表后返回，后续 `Get` 复用同一对象。
 */
Logger::ptr LoggerManager::Get(const std::string& name) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step2: 名字即身份；已存在的 Logger 不重建，保留其自定义 worker
    for (const auto& logger : m_loggers) if (logger->name() == name) return logger;
    // step3: 新 Logger 先继承当前默认级别
    auto logger = std::make_shared<Logger>(name);
    // step4: 同一 Logger 的 File/Stdout worker 共享一个 Formatter，省解析
    logger->SetLevel(m_level);
    const auto formatter = std::make_shared<PatternFormatter>(m_pattern);
    std::vector<LogItemWorker::ptr> defaults;
    defaults.push_back(std::make_shared<LogItemWorker>(std::make_shared<MinimumLevelFilter>(m_level), formatter,
                                                       SharedFileSinkLocked((std::filesystem::path(m_directory) / m_file).string())));
    if (m_stdout_enabled) defaults.push_back(std::make_shared<LogItemWorker>(std::make_shared<MinimumLevelFilter>(m_level), formatter, std::make_shared<StdoutSink>()));
    // step5: 默认 worker 与自定义 worker 分离，后续 Configure 只重建默认部分
    logger->ConfigureDefaults(std::move(defaults));
    // step6: root 自己是根；其余默认向 root 传播
    if (name != "root") logger->SetParent(m_root);
    // step7: 入表后 Get 才能命中；shared_ptr 保证调用方持有期间不析构
    m_loggers.push_back(logger);
    return logger;
}

Logger::ptr LoggerManager::Root() { return Get("root"); }

/**
 * @brief 更新默认级别/输出位置/格式，并重建所有 Logger 的默认 worker。
 *
 * ## 步骤
 * step1. 取注册表锁，冻结 Logger 列表与默认配置；
 * step2. 空目录/空文件名/空模式回退到内置默认值；
 * step3. `make_defaults` 每次重建 FileSink（以及可选 StdoutSink）；
 * step4. 遍历所有 Logger：同步级别并整体替换默认 worker；自定义 worker 保留。
 *
 * ## 代价
 * 每次 Configure 都会新建 FileSink（重新打开文件）。热更新频率应远低于日志
 * 写入频率，否则打开文件的成本会显现。
 */
void LoggerManager::Configure(Level level, bool stdout_enabled, const std::string& directory,
                              const std::string& file, const std::string& pattern) {
    // step1: 整个重建过程持锁，避免 Get 看到一半新一半旧的默认配置
    std::lock_guard<std::mutex> lock(m_mutex);
    // step2: 空值回退保证 Configure 永远不会产出不可用的路径/模式
    m_level = level; m_stdout_enabled = stdout_enabled; m_directory = directory.empty() ? "log" : directory;
    m_file = file.empty() ? "go2cpp.log" : file; m_pattern = pattern.empty() ? "{time} [{level}] {logger} ({file}:{line}) {message}\n" : pattern;
    // step3: 每个 Logger 拿到独立 FileSink，但共享同一个 Formatter
    const auto make_defaults = [this, level]() {
        std::vector<LogItemWorker::ptr> defaults;
        const auto formatter = std::make_shared<PatternFormatter>(m_pattern);
        defaults.push_back(std::make_shared<LogItemWorker>(std::make_shared<MinimumLevelFilter>(level), formatter,
                                                           SharedFileSinkLocked((std::filesystem::path(m_directory) / m_file).string())));
        if (m_stdout_enabled) defaults.push_back(std::make_shared<LogItemWorker>(std::make_shared<MinimumLevelFilter>(level), formatter, std::make_shared<StdoutSink>()));
        return defaults;
    };
    // step4: 只重建默认 worker；Logger 的自定义 worker 不受影响
    for (const auto& logger : m_loggers) { logger->SetLevel(level); logger->ConfigureDefaults(make_defaults()); }
}

void LoggerManager::ConfigureLogger(const std::string& name, Level level, bool propagate,
                                    std::vector<LogItemWorker::ptr> workers) {
    auto logger = Get(name);
    logger->SetLevel(level);
    logger->SetPropagate(propagate);
    if (!workers.empty()) logger->ConfigureDefaults(std::move(workers));
}

void LoggerManager::Remove(const std::string& name) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (name == "root") return;
    m_loggers.erase(std::remove_if(m_loggers.begin(), m_loggers.end(), [&](const Logger::ptr& logger) { return logger && logger->name() == name; }), m_loggers.end());
}

std::vector<Logger::ptr> LoggerManager::List() const { std::lock_guard<std::mutex> lock(m_mutex); return m_loggers; }
void LoggerManager::Flush() { for (const auto& logger : List()) if (logger) logger->Flush(); }

/**
 * @brief 构造日志行：抓位置/时间/线程，级别未通过则不启用。
 *
 * ## 说明
 * 构造只做开销很小的字段拷贝；格式化与输出推迟到析构，避免未通过过滤时浪费。
 */
LogLine::LogLine(Logger::ptr logger, Level level, const char* file, int line, const char* function)
    : m_logger(std::move(logger)),
      m_buffer(m_message, sizeof(m_message)),
      m_stream(&m_buffer) {
    m_enabled = m_logger && m_logger->ShouldLog(level);
    if (!m_enabled) return;
    // file/function 直接保存 `__FILE__`/`__func__` 指针（静态生命周期），
    // 省掉每条日志两次堆分配；Formatter 通过 File()/Function() 读取。
    m_record.level = level;
    m_record.file_literal = file;
    m_record.function_literal = function;
    m_record.line = line;
    if (m_logger) { m_record.logger = m_logger->name(); }
    m_record.timestamp_ms = CurrentTimeMs(); m_record.thread_id = CurrentThreadId();
}

/**
 * @brief 析构时把流内容提交给 Logger。
 *
 * ## 说明
 * 整体 `try/catch(...)`：日志失败不能影响业务。`m_stream.str()` 可能分配，
 * 因此这里的 catch 不是装饰。
 */
LogLine::~LogLine() noexcept {
    if (!m_enabled || !m_logger) return;
    try {
        // 直接从消息缓冲取字节，不再经过 ostringstream::str() 的深拷贝。
        m_record.message.assign(m_buffer.data(), m_buffer.size());
        m_logger->Log(m_record);
    } catch (...) {}
}

namespace {

/// 无 record 上下文时的占位记录（批量写时底层 Sink 通常只用 formatted）。
LogRecord MakePlaceholderRecord() {
    LogRecord record;
    return record;
}

/// 保证单条格式化文本以换行结尾（D-07：绕过/立即/缓冲三条路径一致）。
std::string NormalizedLine(std::string_view formatted) {
    std::string line(formatted);
    if (line.empty() || line.back() != '\n') {
        line.push_back('\n');
    }
    return line;
}

}  // namespace

BufferedSink::BufferedSink(LogSink::ptr inner, Config config)
    : m_inner(std::move(inner)), m_config(config), m_last_flush(std::chrono::steady_clock::now()) {
    if (m_config.capacity_bytes == 0) {
        // 容量为 0 会让 kBySize 立刻触发，等价于立即刷新，这里显式兜底成 1
        m_config.capacity_bytes = 1;
    }
}

bool BufferedSink::ShouldFlushLocked() const noexcept {
    const auto now = std::chrono::steady_clock::now();
    const bool size_full = m_buffer.size() >= m_config.capacity_bytes;
    const bool time_due = (now - m_last_flush) >= m_config.flush_interval;
    switch (m_config.policy) {
        case FlushPolicy::kImmediate: return true;
        case FlushPolicy::kBySize: return size_full;
        case FlushPolicy::kByTime: return time_due;
        case FlushPolicy::kBySizeOrTime: return size_full || time_due;
    }
    return false;
}

/**
 * @brief 锁外执行一次批量写。
 *
 * ## 步骤
 * step1. 空批次或 inner 为空直接返回；
 * step2. 取 `m_io_mutex`（此时 `m_mutex` 已释放，两锁不嵌套）；
 * step3. 优先 `WriteRaw()` 批量写；不支持则退化为把整批当一条 `Write()`；
 * step4. `Flush()` 并累加刷新计数。
 */
void BufferedSink::FlushBatch(std::string batch, const LogRecord& last_record) {
    if (batch.empty() || !m_inner) {
        return;
    }
    // 锁外串行化对底层 Sink 的调用。注意 m_mutex 此时已经释放，
    // 两把锁不嵌套，因此不存在死锁。
    // step2: 在此串行化对底层 Sink 的调用（Sink 的线程安全契约由实现决定）。
    std::lock_guard<std::mutex> io_lock(m_io_mutex);
    if (!m_inner->WriteRaw(batch)) {
        // 底层不支持批量：退化为把它当作一条记录写下去。
        m_inner->Write(last_record, batch);
    }
    m_inner->Flush();
    m_flush_count.fetch_add(1, std::memory_order_relaxed);
}

/**
 * @brief 写一条日志（绕过 / 立即 / 缓冲三条路径）。
 *
 * ## 步骤
 * step1. 单条记录 >= `bypass_threshold` -> 绕过缓冲直接写并 flush；
 * step2. `kImmediate` 策略 -> 直接写并 flush（等价于不缓冲）；
 * step3. 否则在 `m_mutex` 内 append，补换行，`ShouldFlushLocked()` 判定是否该刷；
 * step4. 需要刷时把缓冲 `swap` 到局部变量，出锁后 `FlushBatch()`。
 *
 * ## 并发要点
 * 锁内只碰缓冲与统计；IO 全在锁外，多个线程可各自持有自己的批次依次写入。
 */
void BufferedSink::Write(const LogRecord& record, std::string_view formatted) {
    if (!m_inner) {
        return;
    }
    // 超大单条记录：绕过缓冲，避免撑爆缓冲区或长期滞留。
    // step1: 超大单条记录绕过缓冲，避免撑爆或长期滞留。
    if (m_config.bypass_threshold > 0 && formatted.size() >= m_config.bypass_threshold) {
        // 先把已缓冲的旧记录刷出去：否则 bypass 写的大记录会插到这些旧记录之前，
        // 落盘顺序与调用顺序相反（A4 第 3 轮 P1-1，实测先写 SMALL 再写 200B
        // 大记录时 inner 先看到 BIG）。
        std::string pending;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pending.swap(m_buffer);
            m_last_flush = std::chrono::steady_clock::now();
        }
        if (!pending.empty()) {
            FlushBatch(std::move(pending), MakePlaceholderRecord());
        }
        std::lock_guard<std::mutex> io_lock(m_io_mutex);
        m_inner->Write(record, NormalizedLine(formatted));
        m_inner->Flush();
        m_flush_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // 立即策略：不缓冲。
    // step2: 立即策略不缓冲（同样要先把可能残留的旧缓冲刷出去，保持顺序）。
    if (m_config.policy == FlushPolicy::kImmediate) {
        std::string pending;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pending.swap(m_buffer);
            m_last_flush = std::chrono::steady_clock::now();
        }
        if (!pending.empty()) {
            FlushBatch(std::move(pending), MakePlaceholderRecord());
        }
        std::lock_guard<std::mutex> io_lock(m_io_mutex);
        m_inner->Write(record, NormalizedLine(formatted));
        m_inner->Flush();
        m_flush_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    std::string batch;
    bool should_flush = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_buffer.append(formatted.data(), formatted.size());
        // 保证批量文本以换行结尾，便于按行解析的 Sink 使用。
        if (m_buffer.empty() || m_buffer.back() != '\n') {
            m_buffer.push_back('\n');
        }
        // step3: 只有尺寸/时间条件满足才刷（kByTime 是惰性检查）。
        should_flush = ShouldFlushLocked();
        if (should_flush) {
            batch.swap(m_buffer);
            m_last_flush = std::chrono::steady_clock::now();
        }
    }
    if (should_flush) {
        FlushBatch(std::move(batch), record);
    }
}

/**
 * @brief 把当前缓冲区整体刷出；空缓冲时只转发一次底层 `Flush`。
 *
 * ## 步骤
 * step1. 锁内 `swap` 出缓冲区并更新刷新时间，随即释放锁；
 * step2. 有数据则走 `FlushBatch`（锁外 IO）；
 * step3. 无数据也要转发 `m_inner->Flush()`，保证时间策略下底层缓冲不滞留。
 */
BufferedSink::~BufferedSink() {
    // 未达到刷新阈值的缓冲在析构时曾静默丢弃（A4 P1：写 1 条后 destroy，
    // Snapshot 为空）。退出前补一次 Flush；析构不抛异常，Sink 写契约不抛。
    Flush();
}

void BufferedSink::Flush() {
    if (!m_inner) {
        return;
    }
    // step1: 只交换缓冲区，持锁时间与批量大小无关
    std::string batch;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        batch.swap(m_buffer);
        m_last_flush = std::chrono::steady_clock::now();
    }
    // step2: 批量写走锁外路径；空批次跳过
    if (!batch.empty()) {
        FlushBatch(std::move(batch), MakePlaceholderRecord());
    } else {
        std::lock_guard<std::mutex> io_lock(m_io_mutex);
        m_inner->Flush();
    }
}

bool BufferedSink::Reopen() {
    Flush();
    if (!m_inner) {
        return false;
    }
    std::lock_guard<std::mutex> io_lock(m_io_mutex);
    return m_inner->Reopen();
}

std::size_t BufferedSink::FlushCount() const noexcept {
    return m_flush_count.load(std::memory_order_relaxed);
}

std::size_t BufferedSink::BufferedBytes() const noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_buffer.size();
}


/**
 * @brief 创建异步装饰器并启动后台线程。
 *
 * ## 步骤
 * step1. 校准配置：`batch_bytes=0` 按 64 KiB，容量不得小于一批，间隔必须为正；
 * step2. 底层为空是 API 误用：不启动线程，`Write` 直接丢弃（不让线程空转）；
 * step3. 启动 `WorkerLoop`；构造完成后 `Write` 即可入队。
 */
AsyncSink::AsyncSink(LogSink::ptr inner, Config config)
    : m_inner(std::move(inner)), m_config(config) {
    if (m_config.batch_bytes == 0) m_config.batch_bytes = 64 * 1024;
    if (m_config.capacity_bytes != 0 &&
        m_config.capacity_bytes < m_config.batch_bytes) {
        m_config.capacity_bytes = m_config.batch_bytes;
    }
    if (m_config.flush_interval.count() <= 0) {
        m_config.flush_interval = std::chrono::milliseconds(50);
    }
    if (!m_inner) {
        m_stopping = true;
        return;
    }
    m_thread = std::thread([this] { WorkerLoop(); });
}

/**
 * @brief 析构：置停止标志、唤醒后台线程、join；尾部由 `WorkerLoop` drain。
 *
 * ## 步骤
 * step1. 持锁置 `m_stopping`（之后 `Write` 立即丢弃，不再增长队列）；
 * step2. 唤醒所有等待者（工作线程 + 可能被容量阻塞的生产者）；
 * step3. join；`WorkerLoop` 在批次为空且缓冲为空时退出，退出前再 Flush 一次。
 */
AsyncSink::~AsyncSink() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_work_cv.notify_all();
    m_space_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

/**
 * @brief 生产路径：只把格式化文本追加到缓冲，达阈值才封批。
 *
 * ## 步骤
 * step1. 持锁；已停止或底层为空则直接返回（不抛异常）；
 * step2. 容量检查：超配额时按策略阻塞（等 `m_space_cv`）或丢弃（`m_dropped++`）；
 *        单条大于容量的记录**不阻塞**，直接放行，避免永久等待；
 * step3. `append` 一次 + 更新 `m_pending_bytes`/`m_last_record`；
 * step4. 缓冲达到 `batch_bytes` 时整体移入批次队列并唤醒后台线程（锁外不做 IO）。
 *
 * ## 为什么 `m_last_record` 只拷两个标量
 * `LogRecord` 含 4 个 `std::string`；异步路径每条都深拷贝会把生产开销翻倍。
 * 内置 Sink 只用 `level`（Warn+ 立即刷）与 `timestamp_ms`，其余字段由
 * `formatted` 承载；需要完整字段的 Sink 不应包本类（类注释已写明）。
 */
void AsyncSink::Write(const LogRecord& record, std::string_view formatted) {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_stopping || !m_inner) return;
    const std::size_t size = formatted.size();
    const bool oversize = m_config.capacity_bytes != 0 &&
                          size > m_config.capacity_bytes;
    if (!oversize && m_config.capacity_bytes != 0 &&
        m_pending_bytes + size > m_config.capacity_bytes) {
        if (m_config.overflow == OverflowPolicy::kDropNewest) {
            ++m_dropped;
            return;
        }
        m_space_cv.wait(lock, [this, size] {
            return m_stopping || m_pending_bytes + size <= m_config.capacity_bytes;
        });
        if (m_stopping || (m_config.capacity_bytes != 0 &&
                           m_pending_bytes + size > m_config.capacity_bytes)) {
            ++m_dropped;
            return;
        }
    }
    m_buffer.append(formatted.data(), formatted.size());
    m_pending_bytes += size;
    m_last_record.level = record.level;
    m_last_record.timestamp_ms = record.timestamp_ms;
    if (m_buffer.size() >= m_config.batch_bytes) {
        Batch batch;
        batch.bytes.swap(m_buffer);
        m_batches.push_back(std::move(batch));
        m_work_cv.notify_one();
    }
}

/**
 * @brief Flush 屏障：把当前缓冲封批并等待后台线程处理到本次请求。
 *
 * ## 步骤
 * step1. 持锁把缓冲（可能为空）封成一个带 `flush_requests=1` 的批次；
 * step2. `target = ++m_flush_requests`，唤醒后台线程；
 * step3. 等 `m_flushes_done >= target`；后台线程写完该批后在锁外调用底层
 *        `Flush`，再回锁累加 `m_flushes_done` 并通知，因此本函数返回即已落盘。
 *
 * 空缓冲也入队是刻意的：屏障需要一个可被后台线程观察到的「到此为止」标记。
 */
void AsyncSink::Flush() {
    if (!m_thread.joinable()) return;
    std::unique_lock<std::mutex> lock(m_mutex);
    Batch batch;
    batch.bytes.swap(m_buffer);
    batch.flush_requests = 1;
    m_batches.push_back(std::move(batch));
    const std::uint64_t target = ++m_flush_requests;
    m_work_cv.notify_all();
    m_idle_cv.wait(lock, [this, target] {
        return m_flushes_done >= target || m_stopping;
    });
}

/**
 * @brief 先屏障刷新（保证此前数据已落盘），再串行转发 `Reopen` 到底层。
 */
bool AsyncSink::Reopen() {
    Flush();
    std::lock_guard<std::mutex> io(m_io_mutex);
    return m_inner ? m_inner->Reopen() : false;
}

/// @brief 读丢弃计数（诊断）。
std::uint64_t AsyncSink::dropped() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

/// @brief 读底层 Write 调用次数（诊断/批量度）。
std::uint64_t AsyncSink::batches() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_batches_written;
}

/// @brief 读已完成屏障数（诊断）。
std::uint64_t AsyncSink::flushes() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_flushes_done;
}

/// @brief 读未写字节数（诊断）。
std::size_t AsyncSink::pending_bytes() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pending_bytes;
}

/**
 * @brief 后台消费循环：定时/阈值封批 -> 合并多批 -> 锁外写 -> 回收容量。
 *
 * ## 步骤
 * step1. 队列与缓冲都空且未停止时，按 `flush_interval` 定时等待；
 *        `m_work_cv` 被阈值/Flush/停止唤醒时立即返回；
 * step2. 停止且全部排空 -> 退出循环；退出前在 `m_io_mutex` 内再 Flush 一次；
 * step3. 非空缓冲封成批次；把批次队列合并到 `4 * batch_bytes` 或队空；
 *        合并时累加 `flush_requests` 并扣减 `m_pending_bytes`；
 * step4. 锁外、`m_io_mutex` 内调用底层 `Write`（一次调用写整批）与 `Flush`；
 * step5. 回锁累加 `m_flushes_done`，通知被容量阻塞的生产者与 Flush 等待者。
 *
 * ## 为什么合并上限是 4 批
 * 无上限时，持续高吞吐会让单次 `Write` 的字符串无限增长（拷贝成本与内存峰值
 * 不可控）；4 批约 256 KiB，已足够摊薄 syscall，又能让 Flush 及时插入。
 */
void AsyncSink::WorkerLoop() {
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        if (m_batches.empty() && m_buffer.empty() && !m_stopping) {
            m_work_cv.wait_for(lock, m_config.flush_interval);
        }
        if (m_stopping && m_batches.empty() && m_buffer.empty()) break;
        if (!m_buffer.empty()) {
            Batch batch;
            batch.bytes.swap(m_buffer);
            m_batches.push_back(std::move(batch));
        }
        if (m_batches.empty()) continue;
        std::string text;
        std::uint64_t flush_requests = 0;
        const std::size_t coalesce_limit = m_config.batch_bytes * 4;
        while (!m_batches.empty() && text.size() < coalesce_limit) {
            Batch& front = m_batches.front();
            text += front.bytes;
            flush_requests += front.flush_requests;
            m_pending_bytes -= front.bytes.size();
            m_batches.pop_front();
        }
        const LogRecord record = m_last_record;
        ++m_batches_written;
        lock.unlock();
        {
            std::lock_guard<std::mutex> io(m_io_mutex);
            if (!text.empty()) m_inner->Write(record, text);
            if (flush_requests > 0) m_inner->Flush();
        }
        lock.lock();
        if (flush_requests > 0) m_flushes_done += flush_requests;
        m_space_cv.notify_all();
        m_idle_cv.notify_all();
    }
    lock.unlock();
    std::lock_guard<std::mutex> io(m_io_mutex);
    if (m_inner) m_inner->Flush();
}

}  // namespace go2cpp::log