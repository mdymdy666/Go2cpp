#pragma once

/**
 * @file sink.hpp
 * @brief log 模块的级别、记录与 Sink 注册表（编译期门面的运行期骨架）。
 *
 * ## 定位
 * `go2cpp::clog` 是与 `go2cpp::log`（logging 模块，运行期四层）**并存**的
 * 编译期门面：级别在编译期用 `GO2CPP_LOG_COMPILE_LEVEL` 裁剪，关闭态
 * 宏展开为 `(void)0`、实参不求值。本文件只定义运行期需要的轻量类型：
 * Level（数值与 logging 一致，便于桥接）、Record（只读契约）、Sink
 * （单虚函数）与 SinkRegistry（按名注册/查找，补 logging 的 backlog）。
 *
 * ## 不变量
 * - `Record::message` 是视图，只在 `Sink::Write` 调用期间有效；
 * - `Sink::ptr` 是 `shared_ptr`，注册表持强引用，替换/清空即释放；
 * - `SinkRegistry` 的所有方法线程安全（内部 `std::mutex`），且**不做 IO**；
 * - `Dispatch` 只在调用线程同步执行 Sink，不排队、不重试。
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace go2cpp::clog {

/**
 * @brief 日志级别；数值刻意与 `go2cpp::log::Level` 对齐。
 * @details Trace=0 … Off=9，桥接到 logging 时可直接 `static_cast`。
 *          只保留与 syslog 对齐的常用级别，未用别名（Fatal = Critical）。
 */
enum class Level : std::uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Notice = 3,
    Warn = 4,
    Error = 5,
    Crit = 6,
    Alert = 7,
    Critical = 8,
    Off = 9,
};

/// @brief 稳定 ASCII 名称（`"INFO"`/`"WARN"`/…）；未知返回 `"UNKNOWN"`。
const char* ToString(Level level) noexcept;

/// @brief 是否可能输出：`level < Off`。
constexpr bool IsLoggable(Level level) noexcept {
    return static_cast<unsigned>(level) < static_cast<unsigned>(Level::Off);
}

/**
 * @brief 单条日志的只读视图。
 * @details 由 `Log()` 在栈上构造，传给 `Sink::Write` 后立即失效；Sink 若需
 *          长期保存必须自行拷贝。`file`/`func` 指向静态字符串（`__FILE__`
 *          与 `__func__`），生命周期覆盖整个进程。
 */
struct Record {
    Level level{Level::Info};                          ///< 级别
    std::chrono::system_clock::time_point time;        ///< 采集时刻
    const char* file{nullptr};                         ///< `__FILE__`
    int line{0};                                       ///< `__LINE__`
    const char* func{nullptr};                         ///< `__func__`
    std::string_view message;                          ///< 已格式化正文（视图）
};

/**
 * @brief Sink 抽象：唯一必须实现的是 `Write`。
 * @details 基类不承诺线程安全；`Dispatch` 可能被多线程并发调用，实现方
 *          需自行加锁或使用原子。`Flush` 默认空实现。
 */
class Sink {
public:
    using ptr = std::shared_ptr<Sink>;
    virtual ~Sink() = default;

    /// @brief 写一条；`record.message` 仅在本次调用期间有效。
    virtual void Write(const Record& record) = 0;
    /// @brief 刷盘；默认无操作。
    virtual void Flush() {}
};

/**
 * @brief 内置 Sink：写到 `stderr`，`level file:line msg` 单行。
 * @details 内部 `std::mutex` 保护 `fwrite`，`Flush` 调 `fflush`。
 */
class StderrSink final : public Sink {
public:
    void Write(const Record& record) override;
    void Flush() override;

private:
    mutable std::mutex m_mutex;  ///< 保护 fprintf/flush 的输出流
};

/// @brief 内置 Sink：只计数不输出，供测试/压测断言条数。
class CountingSink final : public Sink {
public:
    void Write(const Record&) override { m_count.fetch_add(1, std::memory_order_relaxed); }
    /// @brief 已写条数（relaxed 读，测试中用）。
    std::uint64_t count() const noexcept { return m_count.load(std::memory_order_relaxed); }
    /// @brief 清零。
    void Reset() noexcept { m_count.store(0, std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> m_count{0};
};

/// @brief 按名创建 Sink 的工厂；无状态，注册表可重复调用。
using SinkFactory = std::function<Sink::ptr()>;

/**
 * @brief 按名注册/查找 Sink（补 `logging` 的 backlog：配置驱动建 Sink）。
 *
 * ## 线程模型
 * 所有方法持 `m_mutex`；`Create` 在锁内调用工厂，工厂**不得**回调注册表
 * （否则自锁）。注册名区分大小写。
 *
 * ## 所有权
 * `Register` 存工厂；`Replace` 存实例（覆盖工厂或实例）；表持强引用。
 */
class SinkRegistry {
public:
    /// @brief 进程级单例。
    static SinkRegistry& Instance();

    /// @brief 注册工厂；重名返回 false 且不覆盖。
    bool Register(std::string name, SinkFactory factory);

    /// @brief 按名创建实例；未注册或工厂返回空 -> nullptr。
    Sink::ptr Create(std::string_view name) const;

    /// @brief 注册/覆盖一个现成实例；`nullptr` 视为清除该项并返回 false。
    bool Replace(std::string name, Sink::ptr sink);

    /// @brief 查找已注册实例（不调用工厂）。
    Sink::ptr Get(std::string_view name) const;

    /// @brief 名称是否已注册（工厂或实例任一）。
    bool Contains(std::string_view name) const;

    /// @brief 清空全部注册项（测试用；不触碰默认 Sink）。
    void Clear();

    /// @brief 当前注册项数。
    std::size_t Size() const;

private:
    SinkRegistry() = default;
    struct Entry {
        SinkFactory factory;  ///< 可能为空（仅 Replace 实例）
        Sink::ptr instance;   ///< 可能为空（仅 Register 工厂）
    };
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, Entry> m_entries;
};

/// @brief 取默认 Sink（进程级，初始为 `StderrSink`）。
Sink::ptr DefaultSink();
/// @brief 替换默认 Sink；传 nullptr 恢复为 `StderrSink`。
void SetDefaultSink(Sink::ptr sink);
/// @brief 同步分发到默认 Sink；`ShouldLog` 已由调用方保证。
void Dispatch(const Record& record);

}  // namespace go2cpp::clog
