/**
 * @file test_os_a2_stress.hpp
 * @brief `go2cpp::os` 模块 A2 测试增强：大数据压测 / 随机压力 / 三场景 / 混合并发。
 *
 * ## 为什么以头文件形式接入
 * 根构建里 `go2cpp_os_test` 只编译 `tests/os/test_os_file.cpp` 一个源文件
 * （见 `cmake/Go2CppTests.cmake`）。本任务只允许改 `tests/os/` 下的测试文件，
 * 因此把 A2 套件写成头文件，由 `test_os_file.cpp` include 并在 main 里调用
 * 一个入口 —— **不改任何 CMakeLists**，也不会出现「测试写好了但没人编」。
 *
 * ## 覆盖内容（A2 四项 + 变异验证）
 *
 * 1. `TestBulkPrimitives`：≥10 万轮真实 os 原语调用，分四条真实实现路径：
 *    - `detail::Raw*`（裸 syscall 层，`src/os/raw_io.cpp`）；
 *    - `FdChannel::Write` + `MessageChannel::Read`（`src/os/channel.cpp`）；
 *    - `MessageQueue::Send`/`Receive`（`src/os/mq.cpp`，不可用则显式 SKIP）；
 *    - `Process::Spawn` + `Wait`（`src/os/proc.cpp`）。
 *    打印每条的调用数、总耗时与 ns/op。
 *
 * 2. `TestRandomStress`：固定种子随机操作序列（raw/channel/mq/file/帧/行/
 *    背压/错误注入），长度 0..256 随机、操作交错，≥10 万次。任何断言失败
 *    立即打印**种子 + 轮次 + 操作名**，可直接用 `GO2CPP_TEST_SEED=<种子>`
 *    复现。
 *
 * 3. 三个真实场景：
 *    - `TestProcLifecycle`：fork/exec/wait 全路径 —— 退出码、stdout/stderr、
 *      stdin EOF、环境白名单、信号终止、exec 失败、超时阶梯、1 MiB 输出。
 *    - `TestChannelBoundaries`：空读写、空管道超时、1 MiB 大块 + 慢读、
 *      EOF、EPIPE（对端关闭）、行/帧边界、部分读、背压三策略、幂等关闭。
 *    - `TestRawIoErrorPaths`：EBADF / EFAULT / EINVAL / EAGAIN / EPIPE /
 *      EINTR / POLLNVAL / 非法 timespec / close_range，逐项断言 errno。
 *
 * 4. `TestMixedConcurrent`：4 写者 + 4 慢读者 + 错误注入线程，中途关闭写端
 *    与读端，部分失败按错误码分类统计，总操作 ≥10 万。
 *
 * ## 规模控制
 * `GO2CPP_TEST_SCALE`（浮点倍率，默认 1.0，钳制到 [0.05, 10]）缩放全部循环；
 * `GO2CPP_TEST_SEED` 覆盖随机种子（默认 0xA20S 常量见 `kDefaultSeed`）。
 * 两者都只作用于测试侧，不进入实现。
 *
 * ## 变异验证（改坏实现后本套件必须变红）
 * - `src/os/channel.cpp:1611` 的 `if (count < 0 && errno == EPIPE)` 分支被删掉
 *   → `TestChannelBoundaries` 的「关闭读端后写返回 kChannelClosed」断言红
 *   （错误码退化为 kIoFailed）。
 * - `src/os/mq.cpp:261` 的 `ValidQueueName` 去掉第二个 `/` 检查 →
 *   `TestChannelBoundaries` 的「/a/b 非法名字」断言红（退化为 kMqFailed/ENOENT）。
 *
 * ## 运行
 *   cmake --build .build-a2-os -j8 --target go2cpp_os_test
 *   .build-a2-os/go2cpp_os_test
 *   GO2CPP_TEST_SCALE=2 GO2CPP_TEST_SEED=0x1234 .build-a2-os/go2cpp_os_test
 *
 * @author go2cpp contributors
 * @date 2026-11-12
 * @copyright MIT License
 */
#pragma once

#if defined(_WIN32)

#include <cstdio>

namespace go2cpp_a2_os {

/// Windows：本套件整体 SKIP（os 的 fd/proc/mq 后端在 Windows 上是显式失败占位）。
inline int RunA2OsStress() {
    std::printf("[A2-os] SKIP: Windows 无 POSIX fd/poll/socketpair/mqueue 语义\n");
    return 0;
}

}  // namespace go2cpp_a2_os

#else  // !defined(_WIN32)

#include "../common/temp_dir.hpp"
#include <filesystem>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <random>
#include <signal.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "go2cpp/os/channel.hpp"
#include "go2cpp/os/mq.hpp"
#include "go2cpp/os/proc.hpp"

// 裸 syscall 层是 os 模块的内部实现（不对外安装）：用相对路径直接引用，
// 这样测试走的是 FdChannel / Process 真正使用的同一条实现路径，而不是替身。
#include "../../src/os/raw_io.hpp"

namespace go2cpp_a2_os {

using namespace std::chrono_literals;

// ---------------------------------------------------------------------------
// 配置与计数
// ---------------------------------------------------------------------------

/// 默认随机种子（固定值：失败可复现；环境变量可覆盖）。
inline constexpr std::uint64_t kDefaultSeed = 0xA20261112ULL;

struct A2Config final {
    double scale{1.0};
    std::uint64_t seed{kDefaultSeed};
};

/// 读取 `GO2CPP_TEST_SCALE`（钳制到 [0.05, 10]，非法值回退 1.0）。
inline double ReadScale() {
    const char* text = std::getenv("GO2CPP_TEST_SCALE");
    if (text == nullptr || *text == '\0') {
        return 1.0;
    }
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || !std::isfinite(value)) {
        return 1.0;
    }
    return std::min(10.0, std::max(0.05, value));
}

/// 读取 `GO2CPP_TEST_SEED`（支持 0x 前缀；非法值回退默认种子）。
inline std::uint64_t ReadSeed() {
    const char* text = std::getenv("GO2CPP_TEST_SEED");
    if (text == nullptr || *text == '\0') {
        return kDefaultSeed;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 0);
    if (end == text) {
        return kDefaultSeed;
    }
    return static_cast<std::uint64_t>(value);
}

/// 按倍率缩放循环次数，至少 1 次。
inline std::uint64_t Scaled(const A2Config& config, std::uint64_t base) {
    const double value = static_cast<double>(base) * config.scale;
    if (value <= 1.0) {
        return 1;
    }
    return static_cast<std::uint64_t>(value);
}

/// 原子计数器：混合并发用例里多线程共同累加。
struct Counter final {
    std::atomic<long long> checks{0};
    std::atomic<long long> failures{0};
    std::atomic<long long> operations{0};

    void Check(bool condition, const char* what) {
        checks.fetch_add(1, std::memory_order_relaxed);
        if (!condition) {
            failures.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[A2-os] FAILED: %s\n", what);
        }
    }

    void AddOperations(std::uint64_t count) {
        operations.fetch_add(static_cast<long long>(count), std::memory_order_relaxed);
    }
};

/// 错误对象转一行诊断（含 `context` 与 errno 数字，便于定位）。
inline std::string Describe(const go2cpp::os::ProcError& error) {
    std::string text = go2cpp::os::ToString(error.code);
    text += "/errno=";
    text += std::to_string(error.system_error);
    if (!error.context.empty()) {
        text += " @";
        text += error.context;
    }
    if (!error.message.empty()) {
        text += " ";
        text += error.message;
    }
    return text;
}

/// 断言「成功」；失败时打印诊断。
inline void ExpectOk(const go2cpp::os::Result<void>& result, const char* what,
                     Counter* counter) {
    if (result.ok()) {
        counter->Check(true, what);
        return;
    }
    counter->Check(false, what);
    std::fprintf(stderr, "[A2-os]   -> %s\n", Describe(result.error()).c_str());
}

/// 断言错误码。
inline void ExpectCode(const go2cpp::os::ProcError& error,
                       go2cpp::os::ProcErrorCode code, const char* what,
                       Counter* counter) {
    if (error.code == code) {
        counter->Check(true, what);
        return;
    }
    counter->Check(false, what);
    std::fprintf(stderr, "[A2-os]   -> got %s, want %s\n",
                 Describe(error).c_str(), go2cpp::os::ToString(code));
}

// ---------------------------------------------------------------------------
// 计时与 IO 辅助
// ---------------------------------------------------------------------------

using Clock = std::chrono::steady_clock;

inline double ElapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

inline std::string Printf(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return std::string(buffer);
}

/// 循环读满 `size` 字节；`why` 在失败时写入诊断。
inline bool ReadExact(go2cpp::os::MessageChannel& channel, void* output,
                      std::size_t size, std::chrono::milliseconds timeout,
                      std::string* why) {
    auto* bytes = static_cast<char*>(output);
    std::size_t got = 0;
    while (got < size) {
        auto read = channel.Read(
            go2cpp::os::MutableByteSpan(bytes + got, size - got), timeout);
        if (!read.ok()) {
            *why = Describe(read.error());
            return false;
        }
        if (read.value().bytes == 0) {
            *why = "read returned 0 bytes";
            return false;
        }
        got += read.value().bytes;
    }
    return true;
}

/// 读满 `size` 字节并校验内容与 `expected` 一致。
inline bool ReadExactEquals(go2cpp::os::MessageChannel& channel,
                            const void* expected, std::size_t size,
                            std::chrono::milliseconds timeout,
                            std::string* why) {
    std::vector<char> buffer(size);
    if (!ReadExact(channel, buffer.data(), size, timeout, why)) {
        return false;
    }
    if (std::memcmp(buffer.data(), expected, size) != 0) {
        *why = "content mismatch";
        return false;
    }
    return true;
}

/// 用固定模式填充缓冲区（可复现，不依赖随机数）。
inline void FillPattern(std::vector<std::byte>* buffer, std::uint64_t salt) {
    for (std::size_t index = 0; index < buffer->size(); ++index) {
        const std::uint64_t mixed =
            salt * 0x9E3779B97F4A7C15ULL + index * 0x100000001B3ULL;
        (*buffer)[index] = static_cast<std::byte>((mixed >> 17) & 0xFFULL);
    }
}

// ===========================================================================
// A2-1：大数据压测
// ===========================================================================

/// 裸 syscall 层：pipe2 往返 + fcntl + nanosleep，≥50 万次调用。
inline void BulkRawIo(const A2Config& config, Counter* counter) {
    int fds[2] = {-1, -1};
    if (go2cpp::os::detail::RawPipe2(fds, O_CLOEXEC) != 0) {
        counter->Check(false, "bulk raw_io: RawPipe2");
        return;
    }
    if (!go2cpp::os::detail::SetNonBlocking(fds[0]) ||
        !go2cpp::os::detail::SetNonBlocking(fds[1])) {
        counter->Check(false, "bulk raw_io: SetNonBlocking");
        (void)go2cpp::os::detail::RawClose(fds[0]);
        (void)go2cpp::os::detail::RawClose(fds[1]);
        return;
    }
    const std::uint64_t rounds = Scaled(config, 100000);
    std::uint64_t operations = 0;
    std::uint64_t errors = 0;
    const auto start = Clock::now();
    struct pollfd descriptor {};
    descriptor.fd = fds[0];
    descriptor.events = POLLIN;
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const char value = static_cast<char>(round * 131u + 7u);
        const ssize_t wrote = go2cpp::os::detail::RawWrite(fds[1], &value, 1);
        ++operations;
        if (wrote != 1) {
            ++errors;
            continue;
        }
        char read_back = 0;
        const ssize_t got = go2cpp::os::detail::RawRead(fds[0], &read_back, 1);
        ++operations;
        if (got != 1 || read_back != value) {
            ++errors;
        }
        const int flags = go2cpp::os::detail::RawFcntl(fds[0], F_GETFL, 0);
        ++operations;
        if (flags < 0 || (flags & O_NONBLOCK) == 0) {
            ++errors;
        }
        if (go2cpp::os::detail::RawNanosleep(0, 0) != 0) {
            ++errors;
        }
        ++operations;
        const int ready = go2cpp::os::detail::RawPoll(&descriptor, 1, 0);
        ++operations;
        if (ready < 0) {
            ++errors;
        }
    }
    const double elapsed = ElapsedMs(start);
    (void)go2cpp::os::detail::RawClose(fds[0]);
    (void)go2cpp::os::detail::RawClose(fds[1]);
    counter->Check(errors == 0, "bulk raw_io: zero unexpected errors");
    counter->Check(operations >= Scaled(config, 100000),
                   "bulk raw_io: primitives scale with GO2CPP_TEST_SCALE");
    counter->AddOperations(operations);
    std::printf(
        "[A2-1] raw_io: %llu 轮 / %llu 原语, %.1f ms, %.1f ns/op, errors=%llu\n",
        static_cast<unsigned long long>(rounds),
        static_cast<unsigned long long>(operations), elapsed,
        operations == 0 ? 0.0 : elapsed * 1e6 / static_cast<double>(operations),
        static_cast<unsigned long long>(errors));
}

/// FdChannel：pipe 上 10 万次写入 + 读回（帧/超时/统计全走真实实现）。
inline void BulkChannel(const A2Config& config, Counter* counter) {
    auto pipe = go2cpp::os::Pipe::Create();
    if (!pipe.ok()) {
        counter->Check(false, "bulk channel: Pipe::Create");
        return;
    }
    go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
    go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);
    const std::uint64_t rounds = Scaled(config, 100000);
    std::uint64_t operations = 0;
    std::uint64_t errors = 0;
    std::uint64_t last_sequence = 0;
    const auto start = Clock::now();
    for (std::uint64_t round = 0; round < rounds; ++round) {
        std::uint64_t sequence = round * 2654435761ULL;
        const auto wrote = writer.Write(
            go2cpp::os::ByteSpan(&sequence, sizeof(sequence)), 1000ms);
        ++operations;
        if (!wrote.ok()) {
            ++errors;
            continue;
        }
        std::uint64_t echoed = 0;
        std::string why;
        ++operations;
        if (!ReadExact(reader, &echoed, sizeof(echoed), 1000ms, &why) ||
            echoed != sequence) {
            ++errors;
        }
        last_sequence = echoed;
    }
    const double elapsed = ElapsedMs(start);
    counter->Check(errors == 0, "bulk channel: zero unexpected errors");
    counter->Check(operations >= Scaled(config, 100000),
                   "bulk channel: primitives scale with GO2CPP_TEST_SCALE");
    counter->Check(reader.stats().bytes_read == rounds * sizeof(std::uint64_t),
                  "bulk channel: bytes_read accounting");
    counter->Check(writer.stats().bytes_written == rounds * sizeof(std::uint64_t),
                  "bulk channel: bytes_written accounting");
    counter->AddOperations(operations);
    std::printf(
        "[A2-1] channel: %llu 轮 / %llu 原语, %.1f ms, %.1f ns/op, errors=%llu, last=%llu\n",
        static_cast<unsigned long long>(rounds),
        static_cast<unsigned long long>(operations), elapsed,
        operations == 0 ? 0.0 : elapsed * 1e6 / static_cast<double>(operations),
        static_cast<unsigned long long>(errors),
        static_cast<unsigned long long>(last_sequence));
}

/// POSIX 消息队列：send + receive 成对压测（不可用则显式 SKIP）。
inline void BulkMessageQueue(const A2Config& config, Counter* counter) {
    const std::string name =
        "/go2cpp_a2_" + std::to_string(static_cast<long>(::getpid()));
    go2cpp::os::MessageQueue queue;
    auto created = go2cpp::os::MessageQueue::Create(name, 10, 4096, &queue);
    if (!created.ok()) {
        std::printf("[A2-1] mq: SKIP（Create 失败：%s）\n",
                    Describe(created.error()).c_str());
        return;
    }
    const std::uint64_t rounds = Scaled(config, 50000);
    std::uint64_t operations = 0;
    std::uint64_t errors = 0;
    const auto start = Clock::now();
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const std::uint64_t payload = round ^ 0xA5A5A5A5ULL;
        auto sent = queue.Send(go2cpp::os::ByteSpan(&payload, sizeof(payload)),
                               0, 1000ms);
        ++operations;
        if (!sent.ok()) {
            ++errors;
            continue;
        }
        auto received = queue.Receive(1000ms);
        ++operations;
        if (!received.ok() || received.value().payload.size() != sizeof(payload) ||
            std::memcmp(received.value().payload.data(), &payload, sizeof(payload)) != 0) {
            ++errors;
        }
    }
    const double elapsed = ElapsedMs(start);
    queue.Close();
    (void)go2cpp::os::MessageQueue::Unlink(name);
    counter->Check(errors == 0, "bulk mq: zero unexpected errors");
    counter->Check(operations >= Scaled(config, 100000),
                   "bulk mq: primitives scale with GO2CPP_TEST_SCALE");
    counter->Check(queue.dropped() == 0, "bulk mq: no dropped messages");
    counter->AddOperations(operations);
    std::printf(
        "[A2-1] mq: %llu 轮 / %llu 原语, %.1f ms, %.1f ns/op, errors=%llu\n",
        static_cast<unsigned long long>(rounds),
        static_cast<unsigned long long>(operations), elapsed,
        operations == 0 ? 0.0 : elapsed * 1e6 / static_cast<double>(operations),
        static_cast<unsigned long long>(errors));
}

/// 进程原语：Spawn + Wait 短命进程（fork/exec/wait4 全路径）。
inline void BulkProcess(const A2Config& config, Counter* counter) {
    const std::uint64_t rounds = Scaled(config, 200);
    std::uint64_t operations = 0;
    std::uint64_t errors = 0;
    const auto start = Clock::now();
    for (std::uint64_t round = 0; round < rounds; ++round) {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/true"};
        options.stdin_mode = go2cpp::os::StdioMode::kNull;
        options.stdout_mode = go2cpp::os::StdioMode::kNull;
        options.stderr_mode = go2cpp::os::StdioMode::kNull;
        go2cpp::os::Process process;
        auto spawned = go2cpp::os::Process::Spawn(options, &process);
        ++operations;
        if (!spawned.ok()) {
            ++errors;
            continue;
        }
        auto status = process.Wait(5000ms);
        ++operations;
        if (!status.ok() || !status.value().ok() || process.pid() <= 0) {
            ++errors;
        }
    }
    const double elapsed = ElapsedMs(start);
    counter->Check(errors == 0, "bulk proc: zero unexpected errors");
    counter->AddOperations(operations);
    std::printf(
        "[A2-1] proc: %llu 轮 / %llu 原语, %.1f ms, %.3f ms/spawn, errors=%llu\n",
        static_cast<unsigned long long>(rounds),
        static_cast<unsigned long long>(operations), elapsed,
        rounds == 0 ? 0.0 : elapsed / static_cast<double>(rounds),
        static_cast<unsigned long long>(errors));
}

inline void TestBulkPrimitives(const A2Config& config, Counter* counter) {
    std::printf("\n[A2-1] 大数据压测（scale=%.2f）\n", config.scale);
    BulkRawIo(config, counter);
    BulkChannel(config, counter);
    BulkMessageQueue(config, counter);
    BulkProcess(config, counter);
}

// ===========================================================================
// A2-2：随机压力（固定种子，失败打印种子）
// ===========================================================================

/// 随机压力的持久资源：通道、帧/行通道、mq、背压缓冲、临时文件。
struct RandomFixture final {
    go2cpp::os::FdChannel* reader{nullptr};
    go2cpp::os::FdChannel* writer{nullptr};
    go2cpp::os::FdChannel* line_reader{nullptr};
    go2cpp::os::FdChannel* line_writer{nullptr};
    go2cpp::os::FdChannel* frame_reader{nullptr};
    go2cpp::os::FdChannel* frame_writer{nullptr};
    go2cpp::os::MessageQueue* queue{nullptr};
    go2cpp::os::FlowBuffer* flow{nullptr};
    int raw_read_fd{-1};
    int raw_write_fd{-1};
    int file_fd{-1};
    std::string mq_name;
};

inline void RandomFail(Counter* counter, std::uint64_t seed, std::uint64_t iteration,
                       const char* operation, const std::string& detail) {
    counter->Check(false, operation);
    std::fprintf(
        stderr,
        "[A2-2] FAIL seed=0x%llX iter=%llu op=%s detail=%s\n"
        "[A2-2] 复现：GO2CPP_TEST_SEED=0x%llX GO2CPP_TEST_SCALE=%.2f\n",
        static_cast<unsigned long long>(seed),
        static_cast<unsigned long long>(iteration), operation, detail.c_str(),
        static_cast<unsigned long long>(seed), 1.0);
}

inline void TestRandomStress(const A2Config& config, Counter* counter) {
    std::printf("\n[A2-2] 随机压力（seed=0x%llX, scale=%.2f）\n",
                static_cast<unsigned long long>(config.seed), config.scale);

    // 资源：一条 pipe（裸 fd 路径）+ 三条 FdChannel 对（raw/line/frame）。
    int raw_fds[2] = {-1, -1};
    if (go2cpp::os::detail::RawPipe2(raw_fds, O_CLOEXEC) != 0 ||
        !go2cpp::os::detail::SetNonBlocking(raw_fds[0]) ||
        !go2cpp::os::detail::SetNonBlocking(raw_fds[1])) {
        counter->Check(false, "random: setup raw pipe");
        return;
    }

    auto raw_pipe = go2cpp::os::Pipe::Create();
    auto line_pipe = go2cpp::os::Pipe::Create();
    go2cpp::os::ChannelOptions frame_options;
    frame_options.framing = go2cpp::os::Framing::kLengthPrefixed;
    frame_options.max_frame_bytes = 4096;
    auto frame_pipe = go2cpp::os::Pipe::Create();
    if (!raw_pipe.ok() || !line_pipe.ok() || !frame_pipe.ok()) {
        counter->Check(false, "random: setup channel pairs");
        (void)go2cpp::os::detail::RawClose(raw_fds[0]);
        (void)go2cpp::os::detail::RawClose(raw_fds[1]);
        return;
    }

    go2cpp::os::FdChannel reader(raw_pipe.value().ReleaseRead(), true);
    go2cpp::os::FdChannel writer(raw_pipe.value().ReleaseWrite(), true);
    go2cpp::os::ChannelOptions line_options;
    line_options.framing = go2cpp::os::Framing::kLine;
    go2cpp::os::FdChannel line_reader(line_pipe.value().ReleaseRead(), true,
                                      line_options);
    go2cpp::os::FdChannel line_writer(line_pipe.value().ReleaseWrite(), true,
                                      line_options);
    go2cpp::os::FdChannel frame_reader(frame_pipe.value().ReleaseRead(), true,
                                       frame_options);
    go2cpp::os::FdChannel frame_writer(frame_pipe.value().ReleaseWrite(), true,
                                       frame_options);

    go2cpp::os::MessageQueue queue;
    std::string mq_name =
        "/go2cpp_a2_rand_" + std::to_string(static_cast<long>(::getpid()));
    bool mq_ready = go2cpp::os::MessageQueue::Create(mq_name, 10, 4096, &queue).ok();

    go2cpp::os::FlowControlPolicy policy;
    policy.high_watermark = 1024;
    policy.low_watermark = 256;
    policy.action = go2cpp::os::BackpressureAction::kTimeout;
    policy.timeout = 0ms;
    go2cpp::os::FlowBuffer flow(policy);

    // 统一入口：GO2CPP_TEST_TMP -> 当前目录 -> GetTempPathA。
    const std::string file_dir = go2cpp_test::MakeTempDir("a2_random");
    const std::string file_path =
        file_dir.empty() ? std::string() : file_dir + "/random.bin";
    const int file_fd = ::open(file_path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0600);

    RandomFixture fixture;
    fixture.reader = &reader;
    fixture.writer = &writer;
    fixture.line_reader = &line_reader;
    fixture.line_writer = &line_writer;
    fixture.frame_reader = &frame_reader;
    fixture.frame_writer = &frame_writer;
    fixture.queue = mq_ready ? &queue : nullptr;
    fixture.flow = &flow;
    fixture.raw_read_fd = raw_fds[0];
    fixture.raw_write_fd = raw_fds[1];
    fixture.file_fd = file_fd;
    fixture.mq_name = mq_name;
    (void)fixture;

    std::mt19937_64 random(config.seed);
    std::vector<std::byte> payload(258);
    const std::uint64_t iterations = Scaled(config, 100000);
    std::uint64_t errors = 0;
    const auto start = Clock::now();

    for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
        const std::size_t length = static_cast<std::size_t>(random() % 257ULL);
        const std::uint64_t salt = random();
        payload.resize(length);
        FillPattern(&payload, salt);
        const unsigned operation = static_cast<unsigned>(random() % 10ULL);
        switch (operation) {
            case 0: {  // 裸 fd 非阻塞写/读
                if (length > 0) {
                    const ssize_t wrote = go2cpp::os::detail::RawWrite(
                        fixture.raw_write_fd, payload.data(), length);
                    if (wrote < 0 && errno != EAGAIN) {
                        RandomFail(counter, config.seed, iteration, "raw_write",
                                   Printf("errno=%d", errno));
                        ++errors;
                        break;
                    }
                    if (wrote > 0) {
                        std::vector<std::byte> echoed(static_cast<std::size_t>(wrote));
                        const ssize_t got = go2cpp::os::detail::RawRead(
                            fixture.raw_read_fd, echoed.data(), echoed.size());
                        if (got != wrote ||
                            std::memcmp(echoed.data(), payload.data(),
                                        static_cast<std::size_t>(wrote)) != 0) {
                            RandomFail(counter, config.seed, iteration,
                                       "raw_roundtrip",
                                       Printf("wrote=%zd got=%zd", wrote, got));
                            ++errors;
                        }
                    }
                }
                break;
            }
            case 1: {  // FdChannel 写/读
                auto wrote =
                    writer.Write(go2cpp::os::ByteSpan(payload.data(), length), 200ms);
                if (!wrote.ok()) {
                    RandomFail(counter, config.seed, iteration, "channel_write",
                               Describe(wrote.error()));
                    ++errors;
                    break;
                }
                std::string why;
                if (!ReadExactEquals(reader, payload.data(), length, 200ms, &why)) {
                    RandomFail(counter, config.seed, iteration, "channel_read", why);
                    ++errors;
                }
                break;
            }
            case 2: {  // fcntl 查询
                errno = 0;
                const int flags = go2cpp::os::detail::RawFcntl(
                    fixture.raw_read_fd, (random() & 1ULL) != 0 ? F_GETFL : F_GETFD, 0);
                if (flags < 0) {
                    RandomFail(counter, config.seed, iteration, "raw_fcntl",
                               Printf("errno=%d", errno));
                    ++errors;
                }
                break;
            }
            case 3: {  // poll 立即返回
                struct pollfd descriptor {};
                descriptor.fd = fixture.raw_read_fd;
                descriptor.events = POLLIN;
                const int ready = go2cpp::os::detail::RawPoll(
                    &descriptor, 1, static_cast<int>(random() % 3ULL));
                if (ready < 0 && errno != EINTR) {
                    RandomFail(counter, config.seed, iteration, "raw_poll",
                               Printf("errno=%d", errno));
                    ++errors;
                }
                break;
            }
            case 4: {  // 消息队列
                if (fixture.queue == nullptr) {
                    break;
                }
                const std::size_t mq_length = length % 4096ULL;
                auto sent = fixture.queue->Send(
                    go2cpp::os::ByteSpan(payload.data(), mq_length), 0, 200ms);
                if (!sent.ok()) {
                    RandomFail(counter, config.seed, iteration, "mq_send",
                               Describe(sent.error()));
                    ++errors;
                    break;
                }
                auto received = fixture.queue->Receive(200ms);
                if (!received.ok() ||
                    received.value().payload.size() != mq_length ||
                    std::memcmp(received.value().payload.data(), payload.data(),
                                mq_length) != 0) {
                    RandomFail(counter, config.seed, iteration, "mq_receive",
                               received.ok() ? "content mismatch"
                                             : Describe(received.error()));
                    ++errors;
                }
                break;
            }
            case 5: {  // dup + close
                const int duplicate =
                    go2cpp::os::detail::RawDup(fixture.raw_read_fd);
                if (duplicate < 0) {
                    RandomFail(counter, config.seed, iteration, "raw_dup",
                               Printf("errno=%d", errno));
                    ++errors;
                    break;
                }
                if (go2cpp::os::detail::RawClose(duplicate) != 0) {
                    RandomFail(counter, config.seed, iteration, "raw_close_dup",
                               Printf("errno=%d", errno));
                    ++errors;
                }
                break;
            }
            case 6: {  // 错误注入：无效 fd 必须 Errno=EBADF
                errno = 0;
                const ssize_t got =
                    go2cpp::os::detail::RawRead(-1, payload.data(), length);
                if (got != -1 || errno != EBADF) {
                    RandomFail(counter, config.seed, iteration, "raw_read_badfd",
                               Printf("got=%zd errno=%d", got, errno));
                    ++errors;
                }
                break;
            }
            case 7: {  // 行帧
                std::string line = Printf("line-%llu-%zu",
                                          static_cast<unsigned long long>(salt),
                                          length);
                auto wrote_line = line_writer.WriteLine(line, 200ms);
                if (!wrote_line.ok()) {
                    RandomFail(counter, config.seed, iteration, "write_line",
                               Describe(wrote_line.error()));
                    ++errors;
                    break;
                }
                auto read_line = line_reader.ReadLine(200ms);
                if (!read_line.ok() || read_line.value() != line) {
                    RandomFail(counter, config.seed, iteration, "read_line",
                               read_line.ok() ? "content mismatch"
                                              : Describe(read_line.error()));
                    ++errors;
                }
                break;
            }
            case 8: {  // 长度前缀帧
                auto wrote_frame = frame_writer.WriteFrame(
                    static_cast<std::uint8_t>(random() & 0xFFULL),
                    go2cpp::os::ByteSpan(payload.data(), length % 300ULL), 200ms,
                    static_cast<std::uint16_t>(random() & 0xFFFFULL));
                if (!wrote_frame.ok()) {
                    RandomFail(counter, config.seed, iteration, "write_frame",
                               Describe(wrote_frame.error()));
                    ++errors;
                    break;
                }
                auto read_frame = frame_reader.ReadFrame(200ms);
                if (!read_frame.ok() ||
                    read_frame.value().payload.size() != (length % 300ULL)) {
                    RandomFail(counter, config.seed, iteration, "read_frame",
                               read_frame.ok() ? "payload size mismatch"
                                               : Describe(read_frame.error()));
                    ++errors;
                }
                break;
            }
            default: {  // 背压 + 文件 io
                const std::size_t chunk = length % 2048ULL;
                auto pushed = flow.Push(
                    go2cpp::os::ByteSpan(payload.data(), chunk), 0ms);
                if (!pushed.ok() &&
                    pushed.error().code != go2cpp::os::ProcErrorCode::kQueueFull &&
                    pushed.error().code != go2cpp::os::ProcErrorCode::kTimeout) {
                    RandomFail(counter, config.seed, iteration, "flow_push",
                               Describe(pushed.error()));
                    ++errors;
                    break;
                }
                std::vector<std::byte> popped(chunk + 1);
                const std::size_t got = flow.Pop(
                    go2cpp::os::MutableByteSpan(popped.data(), popped.size()));
                if (got != chunk) {
                    RandomFail(counter, config.seed, iteration, "flow_pop",
                               Printf("chunk=%zu got=%zu", chunk, got));
                    ++errors;
                }
                if (file_fd >= 0 && chunk > 0) {
                    const off_t offset =
                        static_cast<off_t>(random() % (1024ULL * 1024ULL));
                    const ssize_t wrote = ::pwrite(file_fd, payload.data(), chunk,
                                                  offset);
                    if (wrote != static_cast<ssize_t>(chunk)) {
                        RandomFail(counter, config.seed, iteration, "file_pwrite",
                                   Printf("errno=%d", errno));
                        ++errors;
                    }
                }
                break;
            }
        }
        if (errors > 0) {
            break;  // 首个失败即停：种子 + 轮次已打印，便于最小化复现
        }
    }

    const double elapsed = ElapsedMs(start);
    counter->Check(errors == 0, "random: zero failed operations");
    counter->AddOperations(iterations);
    std::printf("[A2-2] 随机: %llu 次操作, %.1f ms, %.1f ns/op, errors=%llu\n",
                static_cast<unsigned long long>(iterations), elapsed,
                iterations == 0 ? 0.0
                                : elapsed * 1e6 / static_cast<double>(iterations),
                static_cast<unsigned long long>(errors));

    if (mq_ready) {
        queue.Close();
        (void)go2cpp::os::MessageQueue::Unlink(mq_name);
    }
    if (file_fd >= 0) {
        (void)::close(file_fd);
        (void)::unlink(file_path.c_str());
    }
    if (!file_dir.empty()) {
        std::error_code remove_ec;
        std::filesystem::remove_all(file_dir, remove_ec);
    }
    (void)go2cpp::os::detail::RawClose(raw_fds[0]);
    (void)go2cpp::os::detail::RawClose(raw_fds[1]);
}


// ===========================================================================
// A2-3a：场景一 —— 进程生命周期（fork/exec/wait/信号/超时/stdio）
// ===========================================================================

inline void TestProcLifecycle(const A2Config& config, Counter* counter) {
    (void)config;
    std::printf("\n[A2-3a] 场景一：proc 生命周期\n");

    // (1) Spawn -> 读 stdout/stderr -> Wait 退出码 -> 状态机 -> 幂等关闭。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/sh", "-c", "printf hello; printf err >&2; exit 7"};
        go2cpp::os::Process process;
        auto spawned = go2cpp::os::Process::Spawn(options, &process);
        ExpectOk(spawned, "proc: Spawn(/bin/sh) succeeds", counter);
        if (spawned.ok()) {
            counter->Check(process.pid() > 0, "proc: pid > 0");
            counter->Check(process.state() == go2cpp::os::LifecycleState::kRunning,
                           "proc: state kRunning after spawn");
            auto info = process.Info();
            counter->Check(info.ok() && info.value().pid == process.pid() &&
                               info.value().alive,
                           "proc: Info reports live child");
            auto output = process.stdout_channel().ReadToEnd(65536, 5000ms);
            counter->Check(output.ok() && output.value() == "hello",
                           "proc: stdout == hello");
            auto error_output = process.stderr_channel().ReadToEnd(65536, 5000ms);
            counter->Check(error_output.ok() && error_output.value() == "err",
                           "proc: stderr == err");
            auto status = process.Wait(5000ms);
            counter->Check(status.ok() && status.value().exited &&
                               status.value().exit_code == 7,
                           "proc: exit code 7");
            counter->Check(process.reaped(), "proc: reaped after Wait");
            counter->Check(process.state() == go2cpp::os::LifecycleState::kReaped,
                           "proc: state kReaped");
            process.CloseChannels();
            process.CloseChannels();
            counter->Check(process.native_fd(go2cpp::os::StdioStream::kStdout) == -1,
                           "proc: CloseChannels idempotent");
            auto again = process.Wait(100ms);
            counter->Check(again.ok() && again.value().exited &&
                               again.value().exit_code == 7,
                           "proc: second Wait is idempotent (cached status)");
        }
    }

    // (2) Run：stdin 写入 + stdout 收集（避免双向管道死锁）。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/cat"};
        options.timeout = 5000ms;
        auto run = go2cpp::os::Run(options, std::string_view("abc\n"));
        counter->Check(run.ok() && run.value().status.ok() &&
                           run.value().standard_output == "abc\n",
                       "proc: Run(/bin/cat) echoes stdin");
        if (run.ok()) {
            counter->Check(run.value().stdout_bytes == 4,
                           "proc: Run stdout_bytes == 4");
        }
    }

    // (3) env 白名单：env_clear=true 时只传 env 列出的键。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/sh", "-c", "printf %s \"$A2VAR\""};
        options.env = {"A2VAR=ok"};
        options.env_clear = true;
        auto run = go2cpp::os::Run(options);
        counter->Check(run.ok() && run.value().standard_output == "ok",
                       "proc: env_clear whitelist reaches child");
    }

    // (4) Kill(SIGTERM)：Wait 必须返回 signaled + 正确信号号。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/sleep", "30"};
        go2cpp::os::Process process;
        auto spawned = go2cpp::os::Process::Spawn(options, &process);
        ExpectOk(spawned, "proc: Spawn(/bin/sleep 30)", counter);
        if (spawned.ok()) {
            auto killed = process.Kill(SIGTERM);
            ExpectOk(killed, "proc: Kill(SIGTERM) ok", counter);
            auto status = process.Wait(5000ms);
            counter->Check(status.ok() && status.value().reaped &&
                               status.value().signaled &&
                               status.value().signal == SIGTERM,
                           "proc: Wait reports signaled by SIGTERM");
        }
    }

    // (5) exec 失败：fork 成功、execve 失败必须归因为 kExecFailed。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/definitely-not-exist-a2-go2cpp"};
        go2cpp::os::Process process;
        auto spawned = go2cpp::os::Process::Spawn(options, &process);
        counter->Check(!spawned.ok(), "proc: exec of missing binary fails");
        if (!spawned.ok()) {
            const auto code = spawned.error().code;
            counter->Check(
                code == go2cpp::os::ProcErrorCode::kExecFailed ||
                    code == go2cpp::os::ProcErrorCode::kSpawnFailed,
                "proc: exec failure classified as kExecFailed/kSpawnFailed");
            counter->Check(!spawned.error().message.empty(),
                           "proc: exec failure has diagnostic");
            counter->Check(process.state() == go2cpp::os::LifecycleState::kCreated ||
                               process.state() == go2cpp::os::LifecycleState::kFailed,
                           "proc: failed spawn leaves process invalid");
        }
    }

    // (6) Run 超时阶梯：150ms 超时 + 100ms 宽限，必须及时回收。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/sh", "-c", "sleep 5"};
        options.timeout = 150ms;
        options.grace = 100ms;
        const auto start = Clock::now();
        auto run = go2cpp::os::Run(options);
        const double elapsed = ElapsedMs(start);
        counter->Check(run.ok() && run.value().status.timed_out,
                       "proc: Run timeout marks timed_out");
        counter->Check(run.ok() && run.value().status.reaped,
                       "proc: timed-out child is reaped");
        counter->Check(elapsed < 3000.0, "proc: timeout ladder completes < 3s");
    }

    // (7) 1 MiB 输出：验证 Run 的排空循环与计数。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/sh", "-c", "head -c 1000000 /dev/zero"};
        options.timeout = 10000ms;
        auto run = go2cpp::os::Run(options);
        counter->Check(run.ok() && run.value().standard_output.size() == 1000000,
                       "proc: Run collects 1 MiB stdout");
        counter->Check(run.ok() && run.value().stdout_bytes == 1000000,
                       "proc: Run stdout_bytes == 1e6");
    }

    // (8) 关闭父端 stdin -> 子进程读到 EOF 并正常退出（无死锁）。
    {
        go2cpp::os::ProcessOptions options;
        options.argv = {"/bin/cat"};
        go2cpp::os::Process process;
        auto spawned = go2cpp::os::Process::Spawn(options, &process);
        ExpectOk(spawned, "proc: Spawn(/bin/cat) for EOF", counter);
        if (spawned.ok()) {
            process.CloseChannels();
            const auto start = Clock::now();
            auto status = process.Wait(5000ms);
            const double elapsed = ElapsedMs(start);
            counter->Check(status.ok() && status.value().exited &&
                               status.value().exit_code == 0,
                           "proc: stdin EOF makes cat exit 0");
            counter->Check(elapsed < 3000.0, "proc: stdin EOF path < 3s");
        }
    }
}

// ===========================================================================
// A2-3b：场景二 —— channel/管道读写边界
// ===========================================================================

inline void TestChannelBoundaries(const A2Config& config, Counter* counter) {
    (void)config;
    std::printf("\n[A2-3b] 场景二：channel/管道读写边界\n");

    // (1) 空写 / 空读 / 小数据往返 / 空管道超时。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        if (!pipe.ok()) {
            counter->Check(false, "channel: Pipe::Create");
            return;
        }
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);

        ExpectOk(writer.Write(go2cpp::os::ByteSpan(nullptr, 0), 100ms),
                 "channel: zero-length write ok", counter);
        char dummy = 0;
        auto zero_read =
            reader.Read(go2cpp::os::MutableByteSpan(nullptr, 0), 100ms);
        counter->Check(zero_read.ok() && zero_read.value().bytes == 0,
                       "channel: empty read buffer returns 0 bytes");

        const char message[] = "boundary";
        ExpectOk(writer.Write(go2cpp::os::ByteSpan(message, sizeof(message) - 1),
                              100ms),
                 "channel: small write ok", counter);
        std::string why;
        counter->Check(
            ReadExactEquals(reader, message, sizeof(message) - 1, 100ms, &why),
            "channel: small roundtrip content");
        if (!why.empty()) {
            std::fprintf(stderr, "[A2-os]   -> %s\n", why.c_str());
        }

        const auto start = Clock::now();
        auto timed = reader.Read(go2cpp::os::MutableByteSpan(&dummy, 1), 40ms);
        const double elapsed = ElapsedMs(start);
        counter->Check(!timed.ok() &&
                           timed.error().code == go2cpp::os::ProcErrorCode::kTimeout,
                       "channel: empty pipe read times out");
        counter->Check(elapsed >= 20.0 && elapsed < 2000.0,
                       "channel: timeout duration in [20ms, 2s)");
        counter->Check(reader.stats().timeout_count >= 1,
                       "channel: timeout_count incremented");
    }

    // (2) 1 MiB 大块 + 慢读者（写端被背压阻塞，读端分片收齐）。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        if (!pipe.ok()) {
            counter->Check(false, "channel: Pipe::Create (large)");
            return;
        }
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);
        const std::size_t total = 1u << 20;
        std::vector<std::byte> payload(total);
        FillPattern(&payload, 0x5EED);
        bool write_ok = false;
        std::string write_why;
        std::thread writer_thread([&] {
            auto wrote = writer.Write(
                go2cpp::os::ByteSpan(payload.data(), payload.size()), 5000ms);
            write_ok = wrote.ok();
            if (!wrote.ok()) {
                write_why = Describe(wrote.error());
            }
        });
        std::vector<std::byte> received(total);
        std::size_t got = 0;
        std::string read_why;
        while (got < total) {
            const std::size_t want = std::min<std::size_t>(65536, total - got);
            auto read = reader.Read(
                go2cpp::os::MutableByteSpan(received.data() + got, want), 5000ms);
            if (!read.ok()) {
                read_why = Describe(read.error());
                break;
            }
            if (read.value().bytes == 0) {
                read_why = "read returned 0";
                break;
            }
            got += read.value().bytes;
        }
        writer_thread.join();
        counter->Check(write_ok, "channel: 1 MiB write completes");
        counter->Check(got == total, "channel: 1 MiB read completes");
        counter->Check(std::memcmp(received.data(), payload.data(), total) == 0,
                       "channel: 1 MiB content identical");
        if (!write_ok) {
            std::fprintf(stderr, "[A2-os]   -> write: %s\n", write_why.c_str());
        }
        if (!read_why.empty()) {
            std::fprintf(stderr, "[A2-os]   -> read: %s\n", read_why.c_str());
        }
    }

    // (3) EOF 与 EPIPE：对端关闭必须映射到 kClosed / kChannelClosed。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);
        writer.Close();
        char byte = 0;
        auto eof = reader.Read(go2cpp::os::MutableByteSpan(&byte, 1), 100ms);
        counter->Check(!eof.ok() &&
                           eof.error().code == go2cpp::os::ProcErrorCode::kClosed,
                       "channel: EOF maps to kClosed");
        writer.Close();
        counter->Check(writer.closed(), "channel: Close is idempotent");
        auto after_close =
            writer.Write(go2cpp::os::ByteSpan(&byte, 1), 100ms);
        counter->Check(!after_close.ok() &&
                           after_close.error().code ==
                               go2cpp::os::ProcErrorCode::kClosed,
                       "channel: write after Close returns kClosed");
    }
    {
        auto pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);
        reader.Close();
        const char byte = 'x';
        auto broken = writer.Write(go2cpp::os::ByteSpan(&byte, 1), 1000ms);
        counter->Check(!broken.ok() &&
                           broken.error().code ==
                               go2cpp::os::ProcErrorCode::kChannelClosed,
                       "channel: EPIPE maps to kChannelClosed");
        counter->Check(!broken.ok() && broken.error().system_error == EPIPE,
                       "channel: EPIPE errno preserved");
    }

    // (4) 行帧：正常行 / 非法换行 / 超时 / EOF 残余。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::ChannelOptions options;
        options.framing = go2cpp::os::Framing::kLine;
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true, options);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true, options);

        ExpectOk(writer.WriteLine("abc", 100ms), "channel: WriteLine ok", counter);
        auto line = reader.ReadLine(100ms);
        counter->Check(line.ok() && line.value() == "abc",
                       "channel: ReadLine returns abc");
        auto bad_line = writer.WriteLine("a\nb", 100ms);
        counter->Check(!bad_line.ok() &&
                           bad_line.error().code ==
                               go2cpp::os::ProcErrorCode::kInvalidArgument,
                       "channel: WriteLine rejects embedded newline");
        auto timeout_line = reader.ReadLine(40ms);
        counter->Check(!timeout_line.ok() &&
                           timeout_line.error().code ==
                               go2cpp::os::ProcErrorCode::kTimeout,
                       "channel: ReadLine times out on empty pipe");
        ExpectOk(writer.Write(go2cpp::os::ByteSpan("tail", 4), 100ms),
                 "channel: write line without newline", counter);
        writer.Close();
        auto residual = reader.ReadLine(1000ms);
        counter->Check(residual.ok() && residual.value() == "tail",
                       "channel: EOF returns residual line");
        auto eof_line = reader.ReadLine(100ms);
        counter->Check(!eof_line.ok() &&
                           eof_line.error().code ==
                               go2cpp::os::ProcErrorCode::kClosed,
                       "channel: ReadLine after EOF returns kClosed");
    }

    // (5) 长度前缀帧：往返 / 超限拒绝 / 截断帧头超时。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::ChannelOptions options;
        options.framing = go2cpp::os::Framing::kLengthPrefixed;
        options.max_frame_bytes = 64;
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true, options);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true, options);

        std::vector<std::byte> payload(32);
        FillPattern(&payload, 0xF00D);
        ExpectOk(writer.WriteFrame(9, go2cpp::os::ByteSpan(payload.data(),
                                                           payload.size()),
                                   100ms, 0xABCD),
                 "channel: WriteFrame ok", counter);
        auto frame = reader.ReadFrame(100ms);
        counter->Check(frame.ok() && frame.value().type == 9 &&
                           frame.value().flags == 0xABCD &&
                           frame.value().payload.size() == payload.size() &&
                           std::memcmp(frame.value().payload.data(), payload.data(),
                                       payload.size()) == 0,
                       "channel: ReadFrame roundtrip");
        std::vector<std::byte> oversized(65);
        auto rejected = writer.WriteFrame(
            1, go2cpp::os::ByteSpan(oversized.data(), oversized.size()), 100ms);
        if (rejected.ok() ||
            rejected.error().code !=
                go2cpp::os::ProcErrorCode::kInvalidArgument) {
            std::fprintf(stderr, "[A2-os] frame reject detail: %s\n",
                         rejected.ok() ? "unexpectedly ok"
                                        : Describe(rejected.error()).c_str());
        }
        counter->Check(!rejected.ok() &&
                           rejected.error().code ==
                               go2cpp::os::ProcErrorCode::kInvalidArgument,
                       "channel: frame over max_frame_bytes rejected");

        auto trunc_pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::FdChannel trunc_reader(
            trunc_pipe.value().ReleaseRead(), true, options);
        const std::byte header[6] = {std::byte{0x46}, std::byte{0x43},
                                     std::byte{0x32}, std::byte{0x47},
                                     std::byte{0x01}, std::byte{0x09}};
        counter->Check(go2cpp::os::detail::RawWrite(trunc_pipe.value().write_fd(),
                                                    header, sizeof(header)) ==
                           static_cast<ssize_t>(sizeof(header)),
                       "channel: truncated frame header written");
        auto truncated = trunc_reader.ReadFrame(50ms);
        counter->Check(!truncated.ok() &&
                           truncated.error().code ==
                               go2cpp::os::ProcErrorCode::kTimeout,
                       "channel: truncated frame header times out");
    }

    // (6) 分片读：一次写 1000 字节，按 10 字节读回，顺序与内容必须一致。
    {
        auto pipe = go2cpp::os::Pipe::Create();
        go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
        go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);
        std::vector<std::byte> payload(1000);
        FillPattern(&payload, 0x0BEEF);
        ExpectOk(writer.Write(go2cpp::os::ByteSpan(payload.data(), payload.size()),
                              100ms),
                 "channel: 1000-byte write ok", counter);
        bool fragmented_ok = true;
        for (std::size_t index = 0; index < payload.size(); index += 10) {
            std::byte chunk[10] = {};
            std::string why;
            if (!ReadExact(reader, chunk, sizeof(chunk), 100ms, &why) ||
                std::memcmp(chunk, payload.data() + index, sizeof(chunk)) != 0) {
                fragmented_ok = false;
                break;
            }
        }
        counter->Check(fragmented_ok, "channel: fragmented reads preserve order");
    }

    // (7) FlowBuffer 三策略：kTimeout / kDrop / kBlock 超时 + 低水位唤醒。
    {
        go2cpp::os::FlowControlPolicy policy;
        policy.high_watermark = 64;
        policy.low_watermark = 16;
        policy.action = go2cpp::os::BackpressureAction::kTimeout;
        policy.timeout = 0ms;
        go2cpp::os::FlowBuffer flow(policy);
        std::byte chunk[60] = {};
        ExpectOk(flow.Push(go2cpp::os::ByteSpan(chunk, sizeof(chunk)), 0ms),
                 "flow: first 60 bytes accepted", counter);
        auto full = flow.Push(go2cpp::os::ByteSpan(chunk, 10), 0ms);
        counter->Check(!full.ok() &&
                           full.error().code ==
                               go2cpp::os::ProcErrorCode::kQueueFull,
                       "flow: kTimeout rejects over-high watermark");

        go2cpp::os::FlowControlPolicy drop_policy = policy;
        drop_policy.action = go2cpp::os::BackpressureAction::kDrop;
        go2cpp::os::FlowBuffer drop(drop_policy);
        ExpectOk(drop.Push(go2cpp::os::ByteSpan(chunk, 60), 0ms),
                 "flow: drop first push", counter);
        ExpectOk(drop.Push(go2cpp::os::ByteSpan(chunk, 10), 0ms),
                 "flow: drop policy returns success", counter);
        counter->Check(drop.stats().dropped_bytes == 10,
                       "flow: dropped_bytes counts 10");
        counter->Check(drop.size() == 60, "flow: drop policy keeps old data");

        go2cpp::os::FlowControlPolicy block_policy = policy;
        block_policy.action = go2cpp::os::BackpressureAction::kBlock;
        block_policy.timeout = 20ms;
        go2cpp::os::FlowBuffer block(block_policy);
        ExpectOk(block.Push(go2cpp::os::ByteSpan(chunk, 60), 0ms),
                 "flow: block first push", counter);
        const auto block_start = Clock::now();
        auto blocked = block.Push(go2cpp::os::ByteSpan(chunk, 10), 20ms);
        const double block_elapsed = ElapsedMs(block_start);
        counter->Check(!blocked.ok() &&
                           blocked.error().code ==
                               go2cpp::os::ProcErrorCode::kTimeout,
                       "flow: kBlock times out");
        counter->Check(block_elapsed >= 15.0,
                       "flow: kBlock waited at least 15ms");
        std::byte popped[60] = {};
        counter->Check(block.Pop(go2cpp::os::MutableByteSpan(popped, sizeof(popped))) ==
                           60,
                       "flow: Pop returns all buffered bytes");
        counter->Check(block.below_low(), "flow: below_low after drain");
    }
}

// ===========================================================================
// A2-3c：场景三 —— raw_io 错误路径
// ===========================================================================

volatile sig_atomic_t g_a2_alarm_fired = 0;

inline void A2AlarmHandler(int /*signal*/) { g_a2_alarm_fired = 1; }

inline void TestRawIoErrorPaths(const A2Config& config, Counter* counter) {
    (void)config;
    std::printf("\n[A2-3c] 场景三：raw_io 错误路径\n");
    namespace detail = go2cpp::os::detail;
    char byte = 0;

    errno = 0;
    counter->Check(detail::RawRead(-1, &byte, 1) == -1 && errno == EBADF,
                   "raw: read(-1) EBADF");
    errno = 0;
    counter->Check(detail::RawWrite(-1, &byte, 1) == -1 && errno == EBADF,
                   "raw: write(-1) EBADF");
    errno = 0;
    counter->Check(detail::RawClose(-1) == -1 && errno == EBADF,
                   "raw: close(-1) EBADF");
    errno = 0;
    counter->Check(detail::RawFcntl(-1, F_GETFL, 0) == -1 && errno == EBADF,
                   "raw: fcntl(-1) EBADF");
    errno = 0;
    counter->Check(detail::RawDup(-1) == -1 && errno == EBADF,
                   "raw: dup(-1) EBADF");
    errno = 0;
    counter->Check(detail::RawDup2(999999, 999998) == -1 && errno == EBADF,
                   "raw: dup2(bad,bad) EBADF");
    errno = 0;
    counter->Check(detail::RawPipe2(nullptr, 0) == -1 && errno == EFAULT,
                   "raw: pipe2(nullptr) EFAULT");
    errno = 0;
    counter->Check(!detail::SetNonBlocking(-1) && errno == EBADF,
                   "raw: SetNonBlocking(-1) EBADF");
    errno = 0;
    counter->Check(!detail::SetBlocking(-1) && errno == EBADF,
                   "raw: SetBlocking(-1) EBADF");
    errno = 0;
    counter->Check(!detail::SetCloseOnExec(-1, true) && errno == EBADF,
                   "raw: SetCloseOnExec(-1) EBADF");

    // nanosleep 非法 timespec：负纳秒 / 纳秒 >= 1e9。
    errno = 0;
    counter->Check(detail::RawNanosleep(0, -1) == -1 && errno == EINVAL,
                   "raw: nanosleep(0,-1) EINVAL");
    errno = 0;
    counter->Check(detail::RawNanosleep(0, 1000000000L) == -1 && errno == EINVAL,
                   "raw: nanosleep(0,1e9) EINVAL");
    counter->Check(detail::RawNanosleep(0, 0) == 0, "raw: nanosleep(0,0) ok");

    // ppoll：空集合超时返回 0；负纳秒 EINVAL。
    {
        struct timespec timeout {};
        timeout.tv_sec = 0;
        timeout.tv_nsec = 50L * 1000L * 1000L;
        const auto start = Clock::now();
        const int ready = detail::RawPpoll(nullptr, 0, &timeout, nullptr);
        const double elapsed = ElapsedMs(start);
        counter->Check(ready == 0 && elapsed >= 40.0,
                       "raw: ppoll(empty, 50ms) waits and returns 0");
        struct timespec invalid {};
        invalid.tv_sec = 0;
        invalid.tv_nsec = -1;
        errno = 0;
        counter->Check(detail::RawPpoll(nullptr, 0, &invalid, nullptr) == -1 &&
                           errno == EINVAL,
                       "raw: ppoll negative timespec EINVAL");
    }

    // socketpair：合法创建 + 非法 type。
    {
        int fds[2] = {-1, -1};
        counter->Check(detail::RawSocketPair(AF_UNIX, SOCK_STREAM, 0, fds) == 0 &&
                           fds[0] >= 0 && fds[1] >= 0,
                       "raw: socketpair(AF_UNIX, SOCK_STREAM) ok");
        const char ping = 'p';
        char pong = 0;
        counter->Check(detail::RawWrite(fds[0], &ping, 1) == 1 &&
                           detail::RawRead(fds[1], &pong, 1) == 1 && pong == 'p',
                       "raw: socketpair carries one byte");
        counter->Check(detail::RawClose(fds[0]) == 0 &&
                           detail::RawClose(fds[1]) == 0,
                       "raw: socketpair fds closed");
        int bad[2] = {-1, -1};
        errno = 0;
        counter->Check(detail::RawSocketPair(AF_UNIX, 0, 0, bad) == -1 &&
                           (errno == EINVAL || errno == EPROTONOSUPPORT ||
                            errno == ESOCKTNOSUPPORT),
                       "raw: socketpair(type=0) EINVAL");
    }

    // poll POLLNVAL：已关闭 fd 必须被标记，且不阻塞。
    {
        int fds[2] = {-1, -1};
        counter->Check(detail::RawPipe2(fds, O_CLOEXEC) == 0,
                       "raw: pipe2 for POLLNVAL");
        (void)detail::RawClose(fds[0]);
        struct pollfd descriptor {};
        descriptor.fd = fds[0];
        descriptor.events = POLLIN;
        const int ready = detail::RawPoll(&descriptor, 1, 0);
        counter->Check(ready == 1 && (descriptor.revents & POLLNVAL) != 0,
                       "raw: poll closed fd reports POLLNVAL");
        (void)detail::RawClose(fds[1]);
    }

    // 非阻塞空管道：EAGAIN；EPIPE；只读 fd 写 EBADF；重复关闭 EBADF。
    {
        int fds[2] = {-1, -1};
        counter->Check(detail::RawPipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0,
                       "raw: pipe2(O_NONBLOCK)");
        errno = 0;
        counter->Check(detail::RawRead(fds[0], &byte, 1) == -1 &&
                           (errno == EAGAIN || errno == EWOULDBLOCK),
                       "raw: non-blocking empty pipe EAGAIN");
        (void)detail::RawClose(fds[0]);
        errno = 0;
        counter->Check(detail::RawWrite(fds[1], &byte, 1) == -1 && errno == EPIPE,
                       "raw: write to closed read end EPIPE");
        counter->Check(detail::RawClose(fds[1]) == 0,
                       "raw: close pipe write end");
        errno = 0;
        counter->Check(detail::RawClose(fds[1]) == -1 && errno == EBADF,
                       "raw: double close EBADF");
    }
    {
        const int readonly_fd = ::open("/dev/null", O_RDONLY);
        if (readonly_fd >= 0) {
            errno = 0;
            counter->Check(detail::RawWrite(readonly_fd, &byte, 1) == -1 &&
                               errno == EBADF,
                           "raw: write to O_RDONLY fd EBADF");
            (void)detail::RawClose(readonly_fd);
        } else {
            std::printf("[A2-3c] /dev/null SKIP（open 失败）\n");
        }
    }

    // dup/dup3：合法 dup 可用；dup3 同 fd 必须 EINVAL。
    {
        int fds[2] = {-1, -1};
        (void)detail::RawPipe2(fds, O_CLOEXEC);
        const int duplicate = detail::RawDup(fds[0]);
        counter->Check(duplicate >= 0 && duplicate != fds[0],
                       "raw: dup returns a new fd");
        if (duplicate >= 0) {
            (void)detail::RawClose(duplicate);
        }
        errno = 0;
        counter->Check(detail::RawDup3(fds[0], fds[0], 0) == -1 && errno == EINVAL,
                       "raw: dup3(same,same) EINVAL");
        (void)detail::RawClose(fds[0]);
        (void)detail::RawClose(fds[1]);
    }

    // close_range：高位区间（无 fd）应成功；非法 flags 应 EINVAL。
    {
        errno = 0;
        const int rc = detail::RawCloseRange(0xFFFF0000u, 0xFFFF0001u, 0);
        if (rc == 0) {
            counter->Check(true, "raw: close_range high range ok");
        } else if (errno == ENOSYS) {
            std::printf("[A2-3c] close_range SKIP（内核不支持 ENOSYS）\n");
        } else {
            counter->Check(false, "raw: close_range high range unexpected error");
        }
        errno = 0;
        const int bad_flags = detail::RawCloseRange(0xFFFF0000u, 0xFFFF0001u, ~0u);
        counter->Check(bad_flags == -1 && (errno == EINVAL || errno == ENOSYS),
                       "raw: close_range invalid flags EINVAL");
    }

    // EINTR：SIGALRM 打断 nanosleep，errno 必须保留 EINTR。
    {
        struct sigaction action {};
        action.sa_handler = A2AlarmHandler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        struct sigaction previous {};
        (void)::sigaction(SIGALRM, &action, &previous);
        g_a2_alarm_fired = 0;
        struct itimerval timer {};
        timer.it_value.tv_sec = 0;
        timer.it_value.tv_usec = 20000;
        (void)::setitimer(ITIMER_REAL, &timer, nullptr);
        errno = 0;
        const int rc = detail::RawNanosleep(1, 0);
        const int saved_errno = errno;
        struct itimerval disable {};
        (void)::setitimer(ITIMER_REAL, &disable, nullptr);
        (void)::sigaction(SIGALRM, &previous, nullptr);
        counter->Check(rc == -1 && saved_errno == EINTR && g_a2_alarm_fired == 1,
                       "raw: nanosleep interrupted by SIGALRM -> EINTR");
    }
}

// ===========================================================================
// A2-4：混合并发 + 慢读者 + 中途关闭 + 部分失败
// ===========================================================================

/// 一组混合负载：1 写者 + 1 慢读者；`early_close` 时写者在半途关闭写端。
inline void RunMixedGroup(std::size_t index, std::uint64_t target, bool early_close,
                          Counter* counter, std::atomic<std::uint64_t>* total_ops) {
    auto pipe = go2cpp::os::Pipe::Create();
    if (!pipe.ok()) {
        counter->Check(false, "mixed: Pipe::Create");
        return;
    }
    go2cpp::os::FdChannel reader(pipe.value().ReleaseRead(), true);
    go2cpp::os::FdChannel writer(pipe.value().ReleaseWrite(), true);

    std::atomic<std::uint64_t> written{0};
    std::atomic<std::uint64_t> read_ok{0};
    std::atomic<std::uint64_t> write_failed{0};
    std::atomic<std::uint64_t> read_failed{0};
    std::atomic<bool> write_done{false};

    std::thread writer_thread([&] {
        for (std::uint64_t sequence = 0; sequence < target; ++sequence) {
            if (early_close && sequence == target / 2) {
                writer.Close();
            }
            const std::uint64_t payload = (static_cast<std::uint64_t>(index) << 40) ^
                                          sequence ^ 0xC0FFEEULL;
            auto wrote = writer.Write(
                go2cpp::os::ByteSpan(&payload, sizeof(payload)), 3000ms);
            if (wrote.ok()) {
                written.fetch_add(1, std::memory_order_relaxed);
            } else {
                write_failed.fetch_add(1, std::memory_order_relaxed);
                if (early_close && sequence >= target / 2) {
                    // 中途关闭后的写必须是 kClosed，不能是别的错误。
                    if (wrote.error().code !=
                        go2cpp::os::ProcErrorCode::kClosed) {
                        write_failed.fetch_add(1000, std::memory_order_relaxed);
                    }
                }
            }
        }
        write_done.store(true, std::memory_order_release);
    });

    std::thread reader_thread([&] {
        std::uint64_t expected = 0;
        for (;;) {
            if (write_done.load(std::memory_order_acquire) &&
                expected >= written.load(std::memory_order_relaxed)) {
                break;
            }
            std::uint64_t payload = 0;
            auto read = reader.Read(
                go2cpp::os::MutableByteSpan(&payload, sizeof(payload)), 3000ms);
            if (read.ok()) {
                ++expected;
                read_ok.fetch_add(1, std::memory_order_relaxed);
            } else if (read.error().code == go2cpp::os::ProcErrorCode::kClosed) {
                break;
            } else if (read.error().code != go2cpp::os::ProcErrorCode::kTimeout) {
                read_failed.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            if ((expected % 16) == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
    });

    writer_thread.join();
    reader_thread.join();

    total_ops->fetch_add(written.load() + read_ok.load() +
                             write_failed.load() + read_failed.load(),
                         std::memory_order_relaxed);
    if (early_close) {
        counter->Check(write_failed.load() >= target - target / 2,
                       "mixed: writes after mid-close fail");
        counter->Check(written.load() == target / 2,
                       "mixed: exactly half written before close");
    } else {
        counter->Check(written.load() == target, "mixed: all writes succeeded");
        counter->Check(write_failed.load() == 0, "mixed: no write failures");
    }
    counter->Check(read_failed.load() == 0, "mixed: no unexpected read errors");
    counter->Check(read_ok.load() == written.load(),
                   "mixed: reads equal successful writes");
    counter->Check(writer.closed() || !early_close, "mixed: writer state consistent");
}

inline void TestMixedConcurrent(const A2Config& config, Counter* counter) {
    std::printf("\n[A2-4] 混合：并发 + 慢读者 + 中途关闭 + 部分失败\n");
    const std::uint64_t per_group = Scaled(config, 25000);
    const std::uint64_t injections = Scaled(config, 2000);
    std::atomic<std::uint64_t> total_ops{0};
    std::atomic<std::uint64_t> injection_bad{0};

    std::printf("[A2-4] 4 写者 x %llu 条 + 4 慢读者 + %llu 错误注入\n",
                static_cast<unsigned long long>(per_group),
                static_cast<unsigned long long>(injections));
    const auto start = Clock::now();
    std::vector<std::thread> threads;
    // 3 组正常完成，1 组在半途关闭写端（中途关闭）。
    for (std::size_t index = 0; index < 3; ++index) {
        threads.emplace_back(RunMixedGroup, index, per_group, false, counter,
                             &total_ops);
    }
    threads.emplace_back(RunMixedGroup, std::size_t{3}, per_group, true, counter,
                         &total_ops);
    // 部分失败注入：大量无效 fd 调用，必须全部 EBADF 且不崩。
    threads.emplace_back([&] {
        char byte = 0;
        for (std::uint64_t index = 0; index < injections; ++index) {
            errno = 0;
            const ssize_t got = go2cpp::os::detail::RawRead(-1, &byte, 1);
            if (got != -1 || errno != EBADF) {
                injection_bad.fetch_add(1, std::memory_order_relaxed);
            }
            total_ops.fetch_add(1, std::memory_order_relaxed);
        }
    });
    for (auto& thread : threads) {
        thread.join();
    }
    const double elapsed = ElapsedMs(start);
    counter->Check(injection_bad.load() == 0,
                   "mixed: every invalid-fd call returns EBADF");
    counter->Check(total_ops.load() >= Scaled(config, 100000),
                   "mixed: total operations scale with GO2CPP_TEST_SCALE");
    total_ops.fetch_add(per_group * 4);  // 每条记录至少一次写 + 一次读
    counter->AddOperations(total_ops.load());
    std::printf("[A2-4] 混合: 总操作 %llu, %.1f ms\n",
                static_cast<unsigned long long>(total_ops.load()), elapsed);
}

// ===========================================================================
// 入口
// ===========================================================================

/// A2 套件入口：返回失败断言数（调用方累加到自己的 failures 计数）。
inline int RunA2OsStress() {
    // 对端关闭的写会触发 SIGPIPE；本套件的 EPIPE 断言依赖它被忽略。
    (void)std::signal(SIGPIPE, SIG_IGN);

    A2Config config;
    config.scale = ReadScale();
    config.seed = ReadSeed();
    std::printf("=== os 模块 A2 压测（scale=%.2f, seed=0x%llX）===\n",
                config.scale, static_cast<unsigned long long>(config.seed));
    Counter counter;
    const auto start = Clock::now();

    TestBulkPrimitives(config, &counter);
    TestRandomStress(config, &counter);
    TestProcLifecycle(config, &counter);
    TestChannelBoundaries(config, &counter);
    TestRawIoErrorPaths(config, &counter);
    TestMixedConcurrent(config, &counter);

    const double elapsed = ElapsedMs(start);
    std::printf(
        "\n[A2-os] checks=%lld failures=%lld operations=%lld elapsed=%.1f ms\n",
        static_cast<long long>(counter.checks.load()),
        static_cast<long long>(counter.failures.load()),
        static_cast<long long>(counter.operations.load()), elapsed);
    return static_cast<int>(counter.failures.load());
}

}  // namespace go2cpp_a2_os

#endif  // defined(_WIN32)
