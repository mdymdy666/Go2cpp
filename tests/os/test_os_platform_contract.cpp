// Cross-platform contract tests for go2cpp::os.
//
// Two invariants are checked on both platforms:
//   1. "placeholder means explicit failure": every unsupported entry point
//      returns a non-ok result with ENOSYS, never a silent success. On Linux
//      the same entry points are expected to work, which keeps this file from
//      degenerating into a skip.
//   2. every failure is bridged into go2cpp::error::ErrorPtr with
//      Code() != kOk and the original code name preserved in Message().
//
// NOTE: this file is ASCII-only on purpose (see project rule for new tests).
#include "../common/temp_dir.hpp"
#include <filesystem>
#include "go2cpp/os/channel.hpp"
#include "go2cpp/os/error_bridge.hpp"
#include "go2cpp/os/mq.hpp"
#include "go2cpp/os/os.hpp"
#include "go2cpp/os/pty.hpp"
#include "go2cpp/os/shm.hpp"

#if defined(_WIN32)
// Internal implementation header; see CheckRawIoContract().
#include "../../src/os/raw_io.hpp"
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        std::fprintf(stderr, "[os-contract] FAILED: %s\n", what);
        ++g_failures;
    }
}

bool MessageContains(const go2cpp::error::ErrorPtr& error, const char* needle) {
    return error != nullptr && error->Message().find(needle) != std::string::npos;
}

/// Every bridged failure must be non-null, non-kOk and keep the code name.
void CheckBridged(const go2cpp::error::ErrorPtr& error, const char* code_name,
                  const char* what) {
    Check(error != nullptr, what);
    if (error == nullptr) {
        return;
    }
    Check(error->Code() != go2cpp::error::ErrorCode::kOk, what);
    Check(error->Message().rfind("os(", 0) == 0, what);
    Check(MessageContains(error, code_name), what);
}

/// A `FileStatus` failure must carry ENOSYS and bridge to a non-kOk code.
void CheckFileStatusFailure(const go2cpp::os::FileStatus& status, const char* code_name,
                            const char* what) {
    Check(!status.ok(), what);
    Check(status.system_error == ENOSYS, what);
    CheckBridged(go2cpp::os::ToErrorPtr(status), code_name, what);
}

/// A `Result<T>` failure must carry kUnsupported + ENOSYS.
void CheckResultFailure(const go2cpp::os::ProcError& error, const char* code_name,
                        const char* what) {
    Check(error.code == go2cpp::os::ProcErrorCode::kUnsupported, what);
    Check(error.system_error == ENOSYS, what);
    CheckBridged(go2cpp::os::ToErrorPtr(error), code_name, what);
}

// ---------------------------------------------------------------------------
// 1. Capability bits are platform-consistent at compile time and runtime.
// ---------------------------------------------------------------------------
void CheckCapabilities() {
#if defined(_WIN32)
    static_assert(!go2cpp::os::supports_sendfile(), "Windows has no file-to-file sendfile");
    static_assert(!go2cpp::os::supports_epoll(), "Windows has no epoll");
    static_assert(!go2cpp::os::supports_posix_mq(), "Windows has no POSIX mqueue");
    static_assert(!go2cpp::os::supports_posix_shm(), "Windows has no POSIX shm");
    static_assert(!go2cpp::os::supports_pty(), "Windows has no posix_openpt");
    static_assert(!go2cpp::os::supports_fallocate(), "Windows has no fallocate");
    static_assert(!go2cpp::os::supports_inotify(), "Windows has no inotify");
    Check(!go2cpp::os::supports_sendfile() && !go2cpp::os::supports_epoll() &&
              !go2cpp::os::supports_posix_mq() && !go2cpp::os::supports_posix_shm() &&
              !go2cpp::os::supports_pty(),
          "windows: every os capability bit must be false");
#else
    static_assert(go2cpp::os::supports_sendfile(), "Linux must report sendfile");
    static_assert(go2cpp::os::supports_epoll(), "Linux must report epoll");
    static_assert(go2cpp::os::supports_posix_mq(), "Linux must report POSIX mqueue");
    static_assert(go2cpp::os::supports_posix_shm(), "Linux must report POSIX shm");
    static_assert(go2cpp::os::supports_pty(), "Linux must report PTY");
    Check(go2cpp::os::supports_sendfile() && go2cpp::os::supports_epoll() &&
              go2cpp::os::supports_posix_mq() && go2cpp::os::supports_posix_shm() &&
              go2cpp::os::supports_pty(),
          "linux: every os capability bit must be true");
#endif
}

// ---------------------------------------------------------------------------
// 2. os::File / ReadFile / WriteFile / environment / args.
// ---------------------------------------------------------------------------
void CheckFileContract() {
    using go2cpp::os::File;
    using go2cpp::os::OpenFlag;

    const std::string contract_dir = go2cpp_test::MakeTempDir("os_contract_file");
    if (contract_dir.empty()) {
        Check(false, "MakeTempDir(os_contract_file) failed");
        return;
    }
    const std::string path = contract_dir + "/file.txt";
    File file;
    const auto opened = File::Open(path, OpenFlag::kReadOnly, 0644, &file);

#if defined(_WIN32)
    CheckFileStatusFailure(opened, "kOpenFailed", "windows: File::Open must fail");
    // Every IO entry point must also fail explicitly instead of pretending.
    char byte = 0;
    Check(file.Read(&byte, 1) == -1 && file.last_error() == ENOSYS,
          "windows: File::Read must fail with ENOSYS");
    Check(file.Write(&byte, 1) == -1 && file.last_error() == ENOSYS,
          "windows: File::Write must fail with ENOSYS");
    Check(file.WriteAll(&byte, 1) == 0 && file.last_error() == ENOSYS,
          "windows: File::WriteAll must fail with ENOSYS");
    Check(file.Seek(0, SEEK_SET) == -1 && file.last_error() == ENOSYS,
          "windows: File::Seek must fail with ENOSYS");
    Check(file.Size() == -1, "windows: File::Size must fail");
    Check(!file.Sync(), "windows: File::Sync must fail");
    struct ::stat info {};
    Check(!file.Stat(&info), "windows: File::Stat must fail");
    Check(file.Truncate(0).system_error == ENOSYS,
          "windows: File::Truncate must fail with ENOSYS");
    Check(file.CopyTo(file).system_error == ENOSYS,
          "windows: File::CopyTo must fail with ENOSYS");
    Check(file.WriteAt(&byte, 1, 0) == -1 && file.last_error() == ENOSYS,
          "windows: File::WriteAt must fail with ENOSYS");
    Check(file.ReadAt(&byte, 1, 0) == -1 && file.last_error() == ENOSYS,
          "windows: File::ReadAt must fail with ENOSYS");

    std::string text = "stale";
    const auto read_file = go2cpp::os::ReadFile(path, &text);
    Check(read_file.system_error == ENOSYS && text.empty(),
          "windows: ReadFile must fail and clear output");
    const auto write_file = go2cpp::os::WriteFile(path, "x");
    Check(write_file.system_error == ENOSYS, "windows: WriteFile must fail");

    const auto setenv = go2cpp::os::Setenv("GO2CPP_CONTRACT", "1");
    Check(setenv.system_error == ENOSYS, "windows: Setenv must fail");
    const auto unsetenv = go2cpp::os::Unsetenv("GO2CPP_CONTRACT");
    Check(unsetenv.system_error == ENOSYS, "windows: Unsetenv must fail");

    // Args are pure memory and must work on every platform (no syscall).
    char name[] = "tool";
    char first[] = "tool";
    char second[] = "arg";
    char* argv[] = {first, second};
    go2cpp::os::SetArgs(2, argv);
    Check(go2cpp::os::Args().size() == 2 && go2cpp::os::Args()[0] == name,
          "windows: SetArgs/Args must work (pure memory)");
    Check(go2cpp::os::ProgramName() == "tool", "windows: ProgramName must work");
#else
    // Clean start: the file may be left over from a previous run.
    (void)go2cpp::os::RemoveAll(path);
    const auto written = go2cpp::os::WriteFile(path, "hello");
    Check(written.ok(), "linux: WriteFile must succeed");
    std::string text;
    const auto read = go2cpp::os::ReadFile(path, &text);
    Check(read.ok() && text == "hello", "linux: ReadFile must read back");

    File created;
    const auto create_status = File::Create(path, 0644, &created);
    Check(create_status.ok(), "linux: File::Create must succeed");
    if (create_status.ok()) {
        const std::size_t wrote = created.WriteAll("abcdef", 6);
        Check(wrote == 6, "linux: WriteAll must write every byte");
        char buffer[7] = {};
        Check(created.ReadAt(buffer, 3, 1) == 3 && std::strncmp(buffer, "bcd", 3) == 0,
              "linux: ReadAt must read at offset");
        Check(created.Tell() == 6, "linux: ReadAt must not move the file offset");
        Check(created.WriteAt("Z", 1, 0) == 1, "linux: WriteAt must succeed");
        Check(created.Tell() == 6, "linux: WriteAt must not move the file offset");
    }

    File append;
    const auto append_status =
        File::Open(path, OpenFlag::kWriteOnly | OpenFlag::kAppend, 0, &append);
    Check(append_status.ok(), "linux: append Open must succeed");
    if (append_status.ok()) {
        Check(append.WriteAt("Z", 1, 0) == -1 && append.last_error() == EINVAL,
              "linux: WriteAt on O_APPEND handle must fail with EINVAL");
    }

    // CopyTo: the sendfile path must preserve every byte and cap max_bytes.
    const std::string source_path = contract_dir + "/src.bin";
    const std::string dest_path = contract_dir + "/dst.bin";
    (void)go2cpp::os::RemoveAll(source_path);
    (void)go2cpp::os::RemoveAll(dest_path);
    std::string payload(4096, 'q');
    Check(go2cpp::os::WriteFile(source_path, payload).ok(), "linux: seed CopyTo source");
    File source;
    File dest;
    if (File::Open(source_path, OpenFlag::kReadOnly, 0, &source).ok() &&
        File::Create(dest_path, 0644, &dest).ok()) {
        std::size_t copied = 0;
        const auto copied_status = source.CopyTo(dest, &copied, 1024);
        Check(copied_status.ok(), "linux: CopyTo(sendfile) must succeed");
        Check(copied == 1024, "linux: CopyTo must honor max_bytes");
        Check(dest.Size() == 1024, "linux: CopyTo destination size");
    }
    (void)go2cpp::os::RemoveAll(source_path);
    (void)go2cpp::os::RemoveAll(dest_path);
    (void)go2cpp::os::RemoveAll(path);
#endif
    std::error_code remove_ec;
    std::filesystem::remove_all(contract_dir, remove_ec);
}

// ---------------------------------------------------------------------------
// 3. Directory entries.
// ---------------------------------------------------------------------------
void CheckDirContract() {
    const std::string root = go2cpp_test::MakeTempDir("os_contract_dir");
    if (root.empty()) {
        Check(false, "MakeTempDir(os_contract_dir) failed");
        return;
    }
    std::vector<go2cpp::os::DirEntry> entries;

#if defined(_WIN32)
    CheckFileStatusFailure(go2cpp::os::ReadDir(root, &entries), "kIoFailed",
                           "windows: ReadDir must fail");
    Check(entries.empty(), "windows: ReadDir must not fabricate entries");
    CheckFileStatusFailure(go2cpp::os::MkdirAll(root), "kIoFailed",
                           "windows: MkdirAll must fail");
    CheckFileStatusFailure(go2cpp::os::RemoveAll(root), "kIoFailed",
                           "windows: RemoveAll must fail");
    std::string target;
    CheckFileStatusFailure(go2cpp::os::Readlink(root, &target), "kIoFailed",
                           "windows: Readlink must fail");
    CheckFileStatusFailure(go2cpp::os::Symlink(root, root + "_link"), "kIoFailed",
                           "windows: Symlink must fail");
    struct timespec times[2] = {{0, 0}, {0, 0}};
    CheckFileStatusFailure(go2cpp::os::SetTimes(root, times[0], times[1]), "kIoFailed",
                           "windows: SetTimes must fail");
    struct ::stat info {};
    CheckFileStatusFailure(go2cpp::os::StatPath(root, &info), "kIoFailed",
                           "windows: StatPath must fail");
#else
    (void)go2cpp::os::RemoveAll(root);
    Check(go2cpp::os::MkdirAll(root + "/a/b").ok(), "linux: MkdirAll must succeed");
    Check(go2cpp::os::WriteFile(root + "/a/b/f.txt", "x").ok(), "linux: seed file");
    const auto read_dir = go2cpp::os::ReadDir(root + "/a/b", &entries);
    Check(read_dir.ok() && entries.size() == 1 && entries[0].name == "f.txt",
          "linux: ReadDir must list the file");
    Check(go2cpp::os::RemoveAll(root).ok(), "linux: RemoveAll must succeed");
    const auto missing = go2cpp::os::ReadDir(root, &entries);
    Check(!missing.ok() && missing.system_error == ENOENT,
          "linux: ReadDir on missing dir must fail with ENOENT");
#endif
    std::error_code remove_ec;
    std::filesystem::remove_all(root, remove_ec);
}

// ---------------------------------------------------------------------------
// 4. Shared memory, PTY and POSIX message queue.
// ---------------------------------------------------------------------------
void CheckIpcContract() {
#if defined(_WIN32)
    go2cpp::os::SharedMemory memory;
    CheckResultFailure(go2cpp::os::SharedMemory::Create("/go2cpp_contract_shm", 4096, &memory)
                           .error(),
                       "kUnsupported", "windows: SharedMemory::Create must fail");
    Check(!go2cpp::os::SharedMemory::Unlink("/go2cpp_contract_shm").ok(),
          "windows: SharedMemory::Unlink must fail");

    go2cpp::os::Pty pty;
    CheckResultFailure(go2cpp::os::Pty::Open(80, 24, false, &pty).error(), "kUnsupported",
                       "windows: Pty::Open must fail");
    CheckResultFailure(pty.Resize(80, 24).error(), "kUnsupported",
                       "windows: Pty::Resize must fail");

    go2cpp::os::MessageQueue queue;
    CheckResultFailure(
        go2cpp::os::MessageQueue::Create("/go2cpp_contract_mq", 4, 64, &queue).error(),
        "kUnsupported", "windows: MessageQueue::Create must fail");
    CheckResultFailure(queue.Send(go2cpp::os::ByteSpan("x", 1), 0,
                                  std::chrono::milliseconds(0))
                           .error(),
                       "kUnsupported", "windows: MessageQueue::Send must fail");
    CheckResultFailure(queue.Receive(std::chrono::milliseconds(0)).error(), "kUnsupported",
                       "windows: MessageQueue::Receive must fail");
    Check(!queue.Capability().async_supported,
          "windows: MessageQueue capability must not claim async support");
#else
    go2cpp::os::SharedMemory memory;
    const std::string shm_name = "/go2cpp_contract_shm_" + std::to_string(::getpid());
    const auto created = go2cpp::os::SharedMemory::Create(shm_name, 4096, &memory);
    Check(created.ok(), "linux: SharedMemory::Create must succeed");
    if (created.ok()) {
        Check(memory.valid() && memory.size() == 4096, "linux: SharedMemory mapping size");
        Check(go2cpp::os::SharedMemory::Unlink(shm_name).ok(),
              "linux: SharedMemory::Unlink must succeed");
    }

    go2cpp::os::Pty pty;
    const auto pty_status = go2cpp::os::Pty::Open(80, 24, false, &pty);
    Check(pty_status.ok(), "linux: Pty::Open must succeed");
    if (pty_status.ok()) {
        Check(pty.Resize(100, 40).ok(), "linux: Pty::Resize must succeed");
    }

    go2cpp::os::MessageQueue queue;
    const std::string mq_name = "/go2cpp_contract_mq_" + std::to_string(::getpid());
    const auto mq_status = go2cpp::os::MessageQueue::Create(mq_name, 4, 64, &queue);
    if (mq_status.ok()) {
        Check(queue.Send(go2cpp::os::ByteSpan("hi", 2), 0,
                         std::chrono::milliseconds(10))
                  .ok(),
              "linux: MessageQueue::Send must succeed");
        const auto received = queue.Receive(std::chrono::milliseconds(10));
        Check(received.ok() && received.value().payload.size() == 2,
              "linux: MessageQueue::Receive must return the message");
        Check(go2cpp::os::MessageQueue::Unlink(mq_name).ok(),
              "linux: MessageQueue::Unlink must succeed");
    } else {
        // Some containers do not mount /dev/mqueue; the failure must still be
        // explicit (kMqFailed + a non-kOk code), never a silent success.
        Check(mq_status.error().code != go2cpp::os::ProcErrorCode::kOk,
              "linux: MessageQueue failure must be explicit");
    }
#endif
}

// ---------------------------------------------------------------------------
// 5. Error bridge: full enum tables, on both platforms.
// ---------------------------------------------------------------------------
void CheckErrorBridgeTables() {
    const go2cpp::os::OsError os_errors[] = {
        go2cpp::os::OsError::kOk,
        go2cpp::os::OsError::kOpenFailed,
        go2cpp::os::OsError::kIoFailed,
        go2cpp::os::OsError::kIsSocket,
        go2cpp::os::OsError::kNotRegularFile,
        go2cpp::os::OsError::kInvalidHandle,
        go2cpp::os::OsError::kInvalidArgument,
    };
    for (const auto code : os_errors) {
        Check(go2cpp::os::ToErrorCode(code) != go2cpp::error::ErrorCode::kUnknown,
              "every OsError must map to a non-kUnknown code");
        if (code == go2cpp::os::OsError::kOk) {
            Check(go2cpp::os::ToErrorPtr(code) == nullptr, "OsError::kOk must bridge to null");
            continue;
        }
        const auto error = go2cpp::os::ToErrorPtr(code);
        Check(error != nullptr && error->Code() != go2cpp::error::ErrorCode::kOk,
              "every OsError failure must bridge to a non-kOk ErrorPtr");
    }

    const go2cpp::os::ProcErrorCode proc_errors[] = {
        go2cpp::os::ProcErrorCode::kOk,
        go2cpp::os::ProcErrorCode::kInvalidArgument,
        go2cpp::os::ProcErrorCode::kSpawnFailed,
        go2cpp::os::ProcErrorCode::kExecFailed,
        go2cpp::os::ProcErrorCode::kWaitFailed,
        go2cpp::os::ProcErrorCode::kTimeout,
        go2cpp::os::ProcErrorCode::kNotRunning,
        go2cpp::os::ProcErrorCode::kPermissionDenied,
        go2cpp::os::ProcErrorCode::kUnsupported,
        go2cpp::os::ProcErrorCode::kResourceLimit,
        go2cpp::os::ProcErrorCode::kIoFailed,
        go2cpp::os::ProcErrorCode::kClosed,
        go2cpp::os::ProcErrorCode::kAgain,
        go2cpp::os::ProcErrorCode::kQueueFull,
        go2cpp::os::ProcErrorCode::kChannelClosed,
        go2cpp::os::ProcErrorCode::kShmFailed,
        go2cpp::os::ProcErrorCode::kMqFailed,
        go2cpp::os::ProcErrorCode::kPtyFailed,
        go2cpp::os::ProcErrorCode::kInternal,
    };
    for (const auto code : proc_errors) {
        Check(go2cpp::os::ToErrorCode(code) != go2cpp::error::ErrorCode::kUnknown,
              "every ProcErrorCode must map to a non-kUnknown code");
        if (code == go2cpp::os::ProcErrorCode::kOk) {
            continue;
        }
        go2cpp::os::ProcError error;
        error.code = code;
        error.system_error = 0;
        error.message = "diagnostic";
        const auto bridged = go2cpp::os::ToErrorPtr(error);
        Check(bridged != nullptr && bridged->Code() != go2cpp::error::ErrorCode::kOk,
              "every ProcError failure must bridge to a non-kOk ErrorPtr");
        Check(MessageContains(bridged, "os("), "bridged message must start with os(");
        // No misleading errno=0 when the original error has no errno.
        Check(bridged->Message().find("errno=") == std::string::npos,
              "bridged message must omit errno when system_error is 0");
    }

    Check(go2cpp::os::ToErrorCode(go2cpp::os::ProcErrorCode::kUnsupported) ==
              go2cpp::error::ErrorCode::kPlatformUnsupported,
          "kUnsupported must map to kPlatformUnsupported");
}

// ---------------------------------------------------------------------------
// 6. errno fidelity: the raw errno must be visible in Message().
// ---------------------------------------------------------------------------
void CheckErrnoFidelity() {
    go2cpp::os::ProcError error;
    error.code = go2cpp::os::ProcErrorCode::kExecFailed;
    error.system_error = ENOENT;
    error.message = "exec failed";
    error.context = "execve(/nope)";
    const auto bridged = go2cpp::os::ToErrorPtr(error);
    const std::string expected = "[errno=" + std::to_string(ENOENT) + "]";
    Check(MessageContains(bridged, expected.c_str()),
          "bridged message must keep the raw errno");

    go2cpp::os::FileStatus status;
    status.code = go2cpp::os::OsError::kIoFailed;
    status.system_error = EACCES;
    const auto status_bridged = go2cpp::os::ToErrorPtr(status);
    const std::string status_expected = "[errno=" + std::to_string(EACCES) + "]";
    Check(MessageContains(status_bridged, status_expected.c_str()),
          "FileStatus bridge must keep the raw errno");
}

#if defined(_WIN32)
// Every channel entry point must either work as pure memory or fail with
// kUnsupported + ENOSYS; fd-backed types must never pretend to be usable.
// This function also forces the linker to resolve every public channel symbol.
void CheckChannelContract() {
    using namespace go2cpp::os;

    // -- FdChannel: constructible, but every IO entry fails explicitly.
    FdChannel channel(-1, false);
    Check(channel.closed(), "windows: FdChannel starts closed");
    Check(channel.native_fd() == -1, "windows: FdChannel has no fd");
    Check(channel.Capability().kind == IoKind::kUnknown,
          "windows: FdChannel capability is unknown");
    Check(!channel.Capability().reason.empty(),
          "windows: FdChannel capability has a reason");
    Check(!channel.async_enabled(), "windows: FdChannel async is off");
    CheckResultFailure(channel.Write(ByteSpan("x", 1), std::chrono::milliseconds(0)).error(),
                       "kUnsupported", "windows: FdChannel::Write");
    char byte = 0;
    CheckResultFailure(
        channel.Read(MutableByteSpan(&byte, 1), std::chrono::milliseconds(0)).error(),
        "kUnsupported", "windows: FdChannel::Read");
    CheckResultFailure(channel.ReadLine(std::chrono::milliseconds(0)).error(),
                       "kUnsupported", "windows: FdChannel::ReadLine");
    CheckResultFailure(channel.ReadFrame(std::chrono::milliseconds(0)).error(),
                       "kUnsupported", "windows: FdChannel::ReadFrame");
    CheckResultFailure(
        channel.WriteFrame(1, ByteSpan(), std::chrono::milliseconds(0)).error(),
        "kUnsupported", "windows: FdChannel::WriteFrame");
    CheckResultFailure(channel.WriteLine("line", std::chrono::milliseconds(0)).error(),
                       "kUnsupported", "windows: FdChannel::WriteLine");
    CheckResultFailure(channel.ReadToEnd(16, std::chrono::milliseconds(0)).error(),
                       "kUnsupported", "windows: FdChannel::ReadToEnd");
    CheckResultFailure(channel.SetNonBlocking(true).error(), "kUnsupported",
                       "windows: FdChannel::SetNonBlocking");
    CheckResultFailure(channel.EnableAsync(nullptr).error(), "kUnsupported",
                       "windows: FdChannel::EnableAsync");
    Check(channel.DisableAsync().ok(), "windows: FdChannel::DisableAsync is idempotent");
    channel.Close();
    Check(channel.closed(), "windows: FdChannel::Close");
    Check(channel.stats().bytes_read == 0, "windows: FdChannel stats are zero");

    const auto made = MakeFdChannel(-1, false);
    Check(made != nullptr && made->closed(),
          "windows: MakeFdChannel returns a closed channel");

    // -- Pipe / SocketPair: creation fails, lifetime stays safe.
    CheckResultFailure(Pipe::Create().error(), "kUnsupported", "windows: Pipe::Create");
    Pipe pipe;
    Check(!pipe.valid() && pipe.read_fd() == -1 && pipe.write_fd() == -1,
          "windows: default Pipe is invalid");
    Check(pipe.ReleaseRead() == -1 && pipe.ReleaseWrite() == -1,
          "windows: Pipe::Release* return -1");
    pipe.CloseRead();
    pipe.CloseWrite();
    Pipe moved_pipe(std::move(pipe));
    pipe = std::move(moved_pipe);
    Check(!pipe.valid(), "windows: Pipe move assignment keeps it invalid");
    CheckResultFailure(pipe.SetNonBlocking(true).error(), "kUnsupported",
                       "windows: Pipe::SetNonBlocking");
    Check(pipe.Capability().kind == IoKind::kUnknown,
          "windows: Pipe capability is unknown");

    CheckResultFailure(SocketPair::Create().error(), "kUnsupported",
                       "windows: SocketPair::Create");
    SocketPair pair;
    Check(!pair.valid() && pair.first_fd() == -1 && pair.second_fd() == -1,
          "windows: default SocketPair is invalid");
    Check(pair.ReleaseFirst() == -1 && pair.ReleaseSecond() == -1,
          "windows: SocketPair::Release* return -1");
    pair.CloseFirst();
    pair.CloseSecond();
    SocketPair moved_pair(std::move(pair));
    pair = std::move(moved_pair);
    Check(!pair.valid(), "windows: SocketPair move assignment keeps it invalid");
    CheckResultFailure(pair.SetNonBlocking(true).error(), "kUnsupported",
                       "windows: SocketPair::SetNonBlocking");

    // -- FlowBuffer: a REAL implementation on Windows, not a stub.
    FlowControlPolicy policy;
    policy.high_watermark = 8;
    policy.low_watermark = 4;
    policy.action = BackpressureAction::kTimeout;
    FlowBuffer buffer(policy);
    Check(buffer.empty() && buffer.size() == 0, "windows: FlowBuffer starts empty");
    Check(buffer.policy().high_watermark == 8, "windows: FlowBuffer keeps its policy");
    Check(buffer.Push(ByteSpan("12345678", 8), std::chrono::milliseconds(0)).ok(),
          "windows: FlowBuffer::Push up to the high watermark");
    Check(buffer.size() == 8 && buffer.above_high(), "windows: FlowBuffer holds 8 bytes");
    Check(!buffer.below_low(), "windows: FlowBuffer is above the low watermark");
    Check(buffer.Push(ByteSpan("x", 1), std::chrono::milliseconds(0)).error().code ==
              ProcErrorCode::kQueueFull,
          "windows: FlowBuffer rejects beyond the high watermark");
    char peeked[4] = {};
    Check(buffer.Peek(MutableByteSpan(peeked, 4)) == 4 && peeked[0] == '1',
          "windows: FlowBuffer::Peek");
    Check(buffer.size() == 8, "windows: FlowBuffer::Peek does not consume");
    char popped[3] = {};
    Check(buffer.Pop(MutableByteSpan(popped, 3)) == 3 && popped[2] == '3',
          "windows: FlowBuffer::Pop");
    Check(buffer.size() == 5, "windows: FlowBuffer size shrinks");
    buffer.Clear();
    Check(buffer.empty(), "windows: FlowBuffer::Clear");

    FlowControlPolicy drop_policy;
    drop_policy.high_watermark = 4;
    drop_policy.action = BackpressureAction::kDrop;
    FlowBuffer dropping(drop_policy);
    Check(dropping.Push(ByteSpan("abcd", 4), std::chrono::milliseconds(0)).ok() &&
              dropping.Push(ByteSpan("e", 1), std::chrono::milliseconds(0)).ok() &&
              dropping.stats().dropped_bytes == 1,
          "windows: FlowBuffer kDrop counts dropped bytes");

    FlowControlPolicy block_policy;
    block_policy.high_watermark = 4;
    block_policy.action = BackpressureAction::kBlock;
    FlowBuffer blocking(block_policy);
    Check(blocking.Push(ByteSpan("abcd", 4), std::chrono::milliseconds(0)).ok(),
          "windows: FlowBuffer kBlock fills up");
    Check(blocking.Push(ByteSpan("e", 1), std::chrono::milliseconds(5)).error().code ==
              ProcErrorCode::kTimeout,
          "windows: FlowBuffer kBlock times out");

    // -- ChannelRegistry: a real registry; built-in creation fails explicitly.
    auto& registry = ChannelRegistry::Instance();
    Check(registry.Has("pipe") && registry.Has("socketpair") && registry.Has("shm") &&
              registry.Has("mq"),
          "windows: built-in backends are registered");
    Check(registry.Backends().size() >= 4, "windows: Backends lists them");
    ChannelSpec spec;
    spec.kind = ChannelKind::kPipe;
    CheckResultFailure(registry.Create(spec).error(), "kUnsupported",
                       "windows: ChannelRegistry pipe create");
    spec.kind = ChannelKind::kSocketPair;
    CheckResultFailure(registry.Create(spec).error(), "kUnsupported",
                       "windows: ChannelRegistry socketpair create");
    spec.kind = ChannelKind::kSharedMemory;
    spec.name = "/go2cpp_contract_ch";
    CheckResultFailure(registry.Create(spec).error(), "kUnsupported",
                       "windows: ChannelRegistry shm create");
    spec.kind = ChannelKind::kMessageQueue;
    CheckResultFailure(registry.Create(spec).error(), "kUnsupported",
                       "windows: ChannelRegistry mq create");
    Check(registry.Create("missing-backend", spec).error().code ==
              ProcErrorCode::kUnsupported,
          "windows: unknown backend fails explicitly");
    Check(registry.Register(
              "probe-backend",
              [](const ChannelSpec&) -> Result<std::unique_ptr<MessageChannel>> {
                  return MakeError(ProcErrorCode::kUnsupported, ENOSYS, "probe backend",
                                   "probe");
              }),
          "windows: Register accepts a factory");
    CheckResultFailure(registry.Create("probe-backend", spec).error(), "kUnsupported",
                       "windows: the custom factory is really called");
    Check(registry.Unregister("probe-backend"), "windows: Unregister removes the factory");
    Check(!registry.Has("probe-backend"), "windows: the backend is gone");

    Check(std::strcmp(ToString(ChannelKind::kSharedMemory), "shm") == 0,
          "windows: ToString(ChannelKind)");
}

// A memory-backed MessageChannel: proves the framing layer is REAL on Windows,
// not a stub. The base class only needs Pull/Write/Close/closed/stats, so a
// caller can implement a Win32 (HANDLE/IOCP) backend on top of it.
class MemoryChannel final : public go2cpp::os::MessageChannel {
public:
    MemoryChannel(std::string input, go2cpp::os::ChannelOptions options = {})
        : MessageChannel(options), m_input(std::move(input)) {}

    go2cpp::os::Result<void> Write(go2cpp::os::ByteSpan data,
                                   std::chrono::milliseconds /*timeout*/) override {
        m_output.append(reinterpret_cast<const char*>(data.data), data.size);
        return go2cpp::os::OkResult();
    }

    void Close() noexcept override { m_closed = true; }
    bool closed() const noexcept override { return m_closed; }
    const go2cpp::os::ChannelStats& stats() const noexcept override { return m_stats; }

    const std::string& output() const noexcept { return m_output; }

protected:
    go2cpp::os::Result<std::size_t> Pull(std::chrono::milliseconds /*timeout*/) override {
        if (m_offset >= m_input.size()) {
            MarkEof();
            return std::size_t{0};
        }
        const std::size_t chunk = std::min<std::size_t>(m_input.size() - m_offset, 4096);
        AppendRx(m_input.data() + m_offset, chunk);
        m_offset += chunk;
        return chunk;
    }

private:
    std::string m_input;
    std::size_t m_offset{0};
    std::string m_output;
    bool m_closed{false};
};

// The G2CF frame codec and the line framing must round-trip on Windows.
void CheckWindowsFraming() {
    using namespace go2cpp::os;

    ChannelOptions frame_options;
    frame_options.framing = Framing::kLengthPrefixed;
    MemoryChannel writer("", frame_options);
    Check(writer.WriteFrame(7, ByteSpan("payload", 7), std::chrono::milliseconds(0)).ok(),
          "windows: WriteFrame on a real subclass");
    Check(writer.output().size() == kFrameHeaderSize + 7 + kFrameTrailerSize,
          "windows: frame layout size");
    Check(writer.stats().frames_written == 1, "windows: frames_written counter");

    MemoryChannel reader(writer.output(), frame_options);
    const auto frame = reader.ReadFrame(std::chrono::milliseconds(0));
    const std::string payload =
        frame.ok() ? AsString(ByteSpan(frame.value().payload.data(),
                                       frame.value().payload.size()))
                   : std::string();
    Check(frame.ok() && frame.value().type == 7 && payload == "payload",
          "windows: ReadFrame decodes the frame written by WriteFrame");
    Check(reader.stats().frames_read == 1, "windows: frames_read counter");

    ChannelOptions line_options;
    line_options.framing = Framing::kLine;
    MemoryChannel line_writer("", line_options);
    Check(line_writer.WriteLine("hello", std::chrono::milliseconds(0)).ok(),
          "windows: WriteLine");
    Check(line_writer.WriteLine("a\nb", std::chrono::milliseconds(0)).error().code ==
              ProcErrorCode::kInvalidArgument,
          "windows: WriteLine rejects embedded newline");
    MemoryChannel line_reader(line_writer.output(), line_options);
    const auto line = line_reader.ReadLine(std::chrono::milliseconds(0));
    Check(line.ok() && line.value() == "hello", "windows: ReadLine round-trips");

    MemoryChannel end_reader("abcdef", ChannelOptions{});
    const auto text = end_reader.ReadToEnd(0, std::chrono::milliseconds(0));
    Check(text.ok() && text.value() == "abcdef", "windows: ReadToEnd collects to EOF");
    // ReadToEnd deliberately reports EOF as an empty SUCCESS (it already
    // collected everything); that is the Linux contract and must match here.
    const auto again = end_reader.ReadToEnd(0, std::chrono::milliseconds(0));
    Check(again.ok() && again.value().empty(),
          "windows: ReadToEnd at EOF returns an empty success (Linux parity)");

    // A truncated frame must be reported, never returned as a short payload.
    MemoryChannel truncated(writer.output().substr(0, kFrameHeaderSize + 2), frame_options);
    const auto cut = truncated.ReadFrame(std::chrono::milliseconds(0));
    Check(!cut.ok(), "windows: a truncated frame must fail");
}

// raw_io.hpp is an INTERNAL implementation header (src/os/, not include/). It is
// included by relative path on purpose: this section is the only caller that
// proves the raw-syscall layer is linkable on Windows (no production code on
// Windows uses it), and it pins the contract to -1 / false + ENOSYS.
void CheckRawIoContract() {
    using namespace go2cpp::os::detail;
    pollfd descriptor{};
    descriptor.fd = -1;
    timespec wait{};
    errno = 0;
    Check(RawRead(0, nullptr, 0) == -1 && errno == ENOSYS, "windows: RawRead");
    Check(RawWrite(0, nullptr, 0) == -1 && errno == ENOSYS, "windows: RawWrite");
    Check(RawClose(0) == -1 && errno == ENOSYS, "windows: RawClose");
    Check(RawPoll(&descriptor, 1, 0) == -1 && errno == ENOSYS, "windows: RawPoll");
    Check(RawPpoll(&descriptor, 1, &wait, nullptr) == -1 && errno == ENOSYS,
          "windows: RawPpoll");
    Check(RawFcntl(0, 0, 0) == -1 && errno == ENOSYS, "windows: RawFcntl");
    Check(RawDup(0) == -1 && errno == ENOSYS, "windows: RawDup");
    Check(RawDup2(0, 1) == -1 && errno == ENOSYS, "windows: RawDup2");
    Check(RawDup3(0, 1, 0) == -1 && errno == ENOSYS, "windows: RawDup3");
    int fds[2] = {-1, -1};
    Check(RawPipe2(fds, 0) == -1 && errno == ENOSYS && fds[0] == -1 && fds[1] == -1,
          "windows: RawPipe2 must not fabricate fds");
    Check(RawSocketPair(1, 1, 0, fds) == -1 && errno == ENOSYS,
          "windows: RawSocketPair");
    Check(RawCloseRange(0, 0, 0) == -1 && errno == ENOSYS, "windows: RawCloseRange");
    Check(RawNanosleep(0, 0) == -1 && errno == ENOSYS, "windows: RawNanosleep");
    Check(!SetNonBlocking(0) && errno == ENOSYS, "windows: SetNonBlocking");
    Check(!SetBlocking(0) && errno == ENOSYS, "windows: SetBlocking");
    Check(!SetCloseOnExec(0, true) && errno == ENOSYS, "windows: SetCloseOnExec");
}
#endif

}  // namespace

int main() {
    std::printf("=== os cross-platform contract tests ===\n");

    std::printf("[os-contract] capabilities\n");
    CheckCapabilities();
    std::printf("[os-contract] file\n");
    CheckFileContract();
    std::printf("[os-contract] dir\n");
    CheckDirContract();
    std::printf("[os-contract] ipc (shm/pty/mq)\n");
    CheckIpcContract();
#if defined(_WIN32)
    std::printf("[os-contract] channel (windows explicit failure)\n");
    CheckChannelContract();
    std::printf("[os-contract] raw_io (windows explicit failure)\n");
    CheckRawIoContract();
    CheckWindowsFraming();
#endif
    std::printf("[os-contract] error bridge tables\n");
    CheckErrorBridgeTables();
    std::printf("[os-contract] errno fidelity\n");
    CheckErrnoFidelity();

    std::printf("\n[os-contract] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
