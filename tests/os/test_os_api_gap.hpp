/**
 * @file test_os_api_gap.hpp
 * @brief T3 API-gap tests for go2cpp::os (shm / mq / pty / conditions / pool).
 *
 * These tests close the "no direct call" gaps found by the T3 public-API
 * matrix: RingBuffer/SharedMemory/SharedRingBuffer, MessageQueue,
 * Pty, Supervisor conditions, ProcessPool and Supervisor non-spawn surface.
 * Pure ASCII on purpose (project rule for new tests).
 */
#pragma once

#include "go2cpp/os/channel.hpp"
#include "go2cpp/os/mq.hpp"
#include "go2cpp/os/pool.hpp"
#include "go2cpp/os/pty.hpp"
#include "go2cpp/os/shm.hpp"
#include "go2cpp/os/supervisor.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace go2cpp_os_api_gap {

inline int& Failures() {
    static int failures = 0;
    return failures;
}

inline void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("[os][gap][FAIL] %s\n", what);
        ++Failures();
    }
}

// ---- RingBuffer -----------------------------------------------------------
inline void ScenarioRingBuffer() {
    const std::size_t need = go2cpp::os::RingBuffer::RequiredBytes(256);
    Check(need >= 256 + 64, "RequiredBytes >= capacity + header");
    std::vector<std::byte> region(need);
    go2cpp::os::RingBuffer ring;
    auto init = ring.Init(region.data(), region.size(), false);
    Check(init.ok(), "RingBuffer::Init ok");
    Check(ring.valid(), "RingBuffer::valid after Init");
    Check(ring.capacity() >= 256, "RingBuffer::capacity >= requested");
    Check(ring.Readable() == 0, "empty ring Readable()==0");
    Check(ring.Writable() >= 256, "empty ring Writable()");

    const char payload[] = "ring-buffer-payload";
    const std::uint64_t wrote =
        ring.Write(payload, sizeof(payload) - 1);
    Check(wrote == sizeof(payload) - 1, "RingBuffer::Write full");
    Check(ring.Readable() == wrote, "Readable matches written");
    char out[64] = {0};
    const std::uint64_t got = ring.Read(out, sizeof(out));
    Check(got == wrote, "RingBuffer::Read count");
    Check(std::memcmp(out, payload, static_cast<std::size_t>(wrote)) == 0,
          "RingBuffer round-trip bytes");
    Check(ring.Readable() == 0, "Read drains ring");
    Check(ring.dropped_bytes() == 0, "no drops without overwrite");

    // Attach to a second view of the same region.
    go2cpp::os::RingBuffer attached;
    auto att = attached.Attach(region.data(), region.size());
    Check(att.ok(), "RingBuffer::Attach ok");
    Check(attached.capacity() == ring.capacity(), "Attach keeps capacity");
}

inline void ScenarioRingBufferOverwrite() {
    const std::size_t cap = 256;
    std::vector<std::byte> region(go2cpp::os::RingBuffer::RequiredBytes(cap));
    go2cpp::os::RingBuffer ring;
    Check(ring.Init(region.data(), region.size(), true).ok(),
          "overwrite RingBuffer::Init");
    Check(ring.overwrite(), "overwrite flag visible");
    std::vector<std::byte> big(static_cast<std::size_t>(cap) * 3);
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<std::byte>(i & 0xFF);
    }
    const std::uint64_t wrote = ring.Write(big.data(), big.size());
    Check(wrote == cap, "single write larger than capacity keeps last capacity bytes");
    const std::vector<std::byte> extra(128, std::byte{0x11});
    Check(ring.Write(extra.data(), extra.size()) == extra.size(),
          "overwrite write while full accepted");
    Check(ring.dropped_bytes() > 0, "overwrite drops oldest bytes");
    std::vector<std::byte> out(big.size());
    const std::uint64_t got = ring.Read(out.data(), out.size());
    Check(got <= cap, "overwrite read bounded by capacity");
    Check(ring.Readable() == 0, "overwrite ring drained");
}

// ---- SharedMemory / SharedRingBuffer -------------------------------------
inline std::string ShmName(const char* tag) {
    return std::string("/g2c_t3_") + tag + "_" +
           std::to_string(static_cast<long>(::getpid()));
}

inline void ScenarioSharedMemory() {
    const std::string name = ShmName("shm");
    go2cpp::os::SharedMemory mem;
    auto created = go2cpp::os::SharedMemory::Create(name, 4096, &mem);
    Check(created.ok(), "SharedMemory::Create ok");
    if (!created.ok()) {
        return;
    }
    Check(mem.valid(), "SharedMemory::valid");
    Check(mem.size() == 4096, "SharedMemory::size");
    Check(mem.name() == name, "SharedMemory::name");
    Check(mem.fd() >= 0, "SharedMemory::fd");
    Check(mem.data() != nullptr, "SharedMemory::data");
    std::memset(mem.data(), 0x5A, mem.size());

    go2cpp::os::SharedMemory other;
    auto opened = go2cpp::os::SharedMemory::Open(name, &other, 
                                                 go2cpp::os::ShmAccess::kReadOnly);
    Check(opened.ok(), "SharedMemory::Open ok");
    if (opened.ok()) {
        Check(other.size() == mem.size(), "Open size matches");
        const auto* bytes = static_cast<const unsigned char*>(other.data());
        Check(bytes[0] == 0x5A && bytes[other.size() - 1] == 0x5A,
              "mapped bytes shared across handles");
        other.Close();
    }
    Check(mem.Resize(8192).ok(), "SharedMemory::Resize ok");
    Check(mem.size() == 8192, "Resize updates size");
    mem.Close();
    Check(!mem.valid(), "Close invalidates handle");
    mem.Close();  // idempotent
    Check(go2cpp::os::SharedMemory::Unlink(name).ok(), "SharedMemory::Unlink ok");
}

inline void ScenarioSharedRingBuffer() {
    const std::string name = ShmName("ring");
    go2cpp::os::SharedRingBuffer ring;
    auto created = go2cpp::os::SharedRingBuffer::Create(name, 1024, &ring, false);
    Check(created.ok(), "SharedRingBuffer::Create ok");
    if (!created.ok()) {
        return;
    }
    Check(ring.valid(), "SharedRingBuffer::valid");
    Check(ring.name() == name, "SharedRingBuffer::name");
    Check(ring.memory().size() >= 1024, "SharedRingBuffer::memory size");
    const char msg[] = "shared-ring";
    Check(ring.ring().Write(msg, sizeof(msg) - 1) == sizeof(msg) - 1,
          "SharedRingBuffer write");

    go2cpp::os::SharedRingBuffer reader;
    auto opened = go2cpp::os::SharedRingBuffer::Open(name, &reader);
    Check(opened.ok(), "SharedRingBuffer::Open ok");
    if (opened.ok()) {
        Check(reader.ring().Readable() == sizeof(msg) - 1,
              "reader sees same ring");
        char out[32] = {0};
        const std::uint64_t got = reader.ring().Read(out, sizeof(out));
        Check(got == sizeof(msg) - 1 && std::memcmp(out, msg, got) == 0,
              "SharedRingBuffer cross-handle round-trip");
    }
    Check(ring.Unlink().ok(), "SharedRingBuffer::Unlink ok");
}

// ---- MessageQueue ---------------------------------------------------------
inline void ScenarioMessageQueue() {
    const std::string name = ShmName("mq");
    go2cpp::os::MessageQueue queue;
    auto created = go2cpp::os::MessageQueue::Create(name, 8, 256, &queue);
    if (!created.ok()) {
        std::printf("[os][gap][SKIP] MessageQueue unavailable: %s\n",
                    created.error().message.c_str());
        return;
    }
    Check(queue.valid(), "MessageQueue::valid");
    Check(queue.name() == name, "MessageQueue::name");
    Check(queue.max_messages() == 8, "MessageQueue::max_messages");
    Check(queue.max_message_size() == 256, "MessageQueue::max_message_size");
    Check(queue.dropped() == 0, "MessageQueue::dropped initial");

    const char first[] = "first";
    Check(queue.Send(go2cpp::os::ByteSpan(first, sizeof(first) - 1), 1,
                     std::chrono::milliseconds(200))
              .ok(),
          "MessageQueue::Send ok");

    std::vector<go2cpp::os::QueueMessage> batch(2);
    batch[0].priority = 3;
    batch[0].payload.resize(4);
    std::memcpy(batch[0].payload.data(), "aaaa", 4);
    batch[1].priority = 2;
    batch[1].payload.resize(4);
    std::memcpy(batch[1].payload.data(), "bbbb", 4);
    auto sent = queue.SendBatch(batch, std::chrono::milliseconds(200));
    Check(sent.ok() && sent.value() == 2, "MessageQueue::SendBatch 2 msgs");

    auto received = queue.ReceiveBatch(8, std::chrono::milliseconds(200));
    Check(received.ok() && received.value().size() == 3,
          "MessageQueue::ReceiveBatch 3 msgs");
    if (received.ok() && received.value().size() == 3) {
        Check(received.value()[0].priority == 3, "highest priority first");
        Check(received.value()[2].payload.size() == sizeof(first) - 1,
              "lowest priority payload size");
    }
    queue.Close();
    Check(!queue.valid(), "MessageQueue::Close invalidates");
    go2cpp::os::MessageQueue::Unlink(name);
}

// ---- Pty ------------------------------------------------------------------
inline void ScenarioPty() {
    go2cpp::os::Pty pty;
    auto opened = go2cpp::os::Pty::Open(80, 24, false, &pty);
    if (!opened.ok()) {
        std::printf("[os][gap][SKIP] Pty unavailable: %s\n",
                    opened.error().message.c_str());
        return;
    }
    Check(pty.valid(), "Pty::valid");
    Check(pty.master_fd() >= 0 && pty.slave_fd() >= 0, "Pty fds");
    Check(!pty.slave_name().empty(), "Pty::slave_name non-empty");
    Check(pty.SetEcho(true).ok(), "Pty::SetEcho(true)");
    Check(pty.Resize(100, 30).ok(), "Pty::Resize");
    Check(pty.Capability().pollable, "Pty master pollable");

    const char line[] = "pty-hello\n";
    Check(pty.Write(go2cpp::os::ByteSpan(line, sizeof(line) - 1),
                    std::chrono::milliseconds(200))
              .ok(),
          "Pty::Write ok");
    char buffer[32] = {0};
    bool echoed = false;
    for (int attempt = 0; attempt < 5 && !echoed; ++attempt) {
        auto read = pty.Read(
            go2cpp::os::MutableByteSpan(buffer, sizeof(buffer)),
            std::chrono::milliseconds(100));
        if (read.ok() && read.value() > 0) {
            echoed = true;
        }
    }
    Check(echoed, "Pty echo read-back");

    const std::intptr_t master = pty.ReleaseMaster();
    Check(master >= 0, "Pty::ReleaseMaster returns fd");
    if (master >= 0) {
        ::close(static_cast<int>(master));
    }
    const std::intptr_t slave = pty.ReleaseSlave();
    Check(slave >= 0, "Pty::ReleaseSlave returns fd");
    if (slave >= 0) {
        ::close(static_cast<int>(slave));
    }
    Check(!pty.valid(), "Pty invalid after release");
    pty.CloseMaster();  // idempotent
    pty.CloseSlave();
}

// ---- Supervisor conditions / non-spawn surface ----------------------------
inline void ScenarioConditions() {
    auto probe = go2cpp::os::MakeProbeFailureCondition(
        2, [](const go2cpp::os::ConditionContext&) { return false; },
        std::chrono::milliseconds(10));
    Check(probe != nullptr, "MakeProbeFailureCondition non-null");
    Check(probe->Interval().count() == 10, "Condition::Interval");
    go2cpp::os::ConditionContext context;
    context.now = std::chrono::steady_clock::now();
    context.started = context.now;
    context.last_heartbeat = context.now;
    std::string reason;
    const bool first = probe->Evaluate(context, &reason);
    (void)first;
    const bool second = probe->Evaluate(context, &reason);
    const bool third = probe->Evaluate(context, &reason);
    Check(!third, "probe failure triggers after K failures");
    Check(!reason.empty(), "probe trigger writes reason");
    (void)second;
    Check(!probe->Describe().empty(), "Condition::Describe non-empty");

    auto heartbeat = go2cpp::os::MakeHeartbeatLostCondition(
        std::chrono::milliseconds(100));
    context.started = context.now - std::chrono::seconds(1);
    context.last_heartbeat = context.started;
    std::string hb_reason;
    Check(!heartbeat->Evaluate(context, &hb_reason),
          "heartbeat condition triggers when stale");
    Check(!hb_reason.empty(), "heartbeat reason written");

    auto output = go2cpp::os::MakeOutputMatchCondition("panic");
    context.stderr_tail = "fatal: panic occurred";
    std::string out_reason;
    Check(!output->Evaluate(context, &out_reason),
          "output match triggers on needle");
    Check(!out_reason.empty(), "output match reason written");

    auto rss = go2cpp::os::MakeRssCondition(1);
    Check(rss != nullptr, "MakeRssCondition non-null");
}

inline void ScenarioSupervisorSurface() {
    go2cpp::os::Supervisor supervisor;
    Check(!supervisor.active(), "Supervisor::active initial false");
    Check(supervisor.active_count() == 0, "Supervisor::active_count initial 0");
    Check(!supervisor.Snapshot(1).has_value(), "Supervisor::Snapshot unknown id");
    Check(supervisor.CollectedStdout(1).empty(), "Supervisor::CollectedStdout empty");
    Check(supervisor.CollectedStderr(1).empty(), "Supervisor::CollectedStderr empty");
    (void)supervisor.stats();
    supervisor.Stop();      // idempotent on empty supervisor
    supervisor.Stop();
    Check(!supervisor.PollOnce(std::chrono::milliseconds(0)),
          "Supervisor::PollOnce empty -> false");
}

// ---- ProcessPool ----------------------------------------------------------
inline void ScenarioProcessPool() {
    go2cpp::os::ProcessPool pool;
    Check(!pool.Submit(go2cpp::os::PoolTask{}).ok(),
          "Submit before Start fails");
    Check(!pool.Resize(0).ok(), "Resize(0) rejected");
    go2cpp::os::PoolOptions options;
    options.workers = 1;
    options.queue_capacity = 2;
    Check(pool.Start(options).ok(), "ProcessPool::Start ok");
    Check(!pool.Start(options).ok(), "double Start rejected");
    Check(pool.running(), "ProcessPool::running true");
    (void)pool.Stats();
    auto immediate = pool.SubmitAndWait(go2cpp::os::PoolTask{},
                                        std::chrono::milliseconds(100));
    Check(!immediate.ok() || !immediate.value().error.ok(),
          "SubmitAndWait empty argv reports failure");
    pool.Shutdown(std::chrono::milliseconds(100));
    Check(!pool.running(), "ProcessPool::Shutdown stops");
    pool.Shutdown(std::chrono::milliseconds(100));  // idempotent
}

inline int RunApiGapTests() {
    Failures() = 0;
    ScenarioRingBuffer();
    ScenarioRingBufferOverwrite();
    ScenarioSharedMemory();
    ScenarioSharedRingBuffer();
    ScenarioMessageQueue();
    ScenarioPty();
    ScenarioConditions();
    ScenarioSupervisorSurface();
    ScenarioProcessPool();
    std::printf("[os][gap] failures=%d\n", Failures());
    return Failures();
}

}  // namespace go2cpp_os_api_gap
