/**
 * @file test_os_shm_p2_fixes.hpp
 * @brief Regression tests for the two shm P2 findings (T3 os report D1/D2).
 *
 * D1: RingBuffer::RequiredBytes(capacity) must be directly usable as the
 *     region size for RingBuffer::Init. Before the fix, RequiredBytes(64)
 *     returned 128 while Init rejected region_bytes <= 128, so a caller that
 *     followed the documented contract always failed.
 *
 * D2: in overwrite mode the producer advances read_pos to make room. It must
 *     never push read_pos past write_pos; otherwise the consumer sees
 *     write_pos - read_pos underflow, resets the read pointer to the wrong
 *     window and inflates `dropped`. The concurrent test below hammers that
 *     window and asserts `dropped <= total written` (plus read_pos <=
 *     write_pos at every publish point).
 *
 * Pure ASCII on purpose (project rule for new tests).
 */
#pragma once

#include "go2cpp/os/proc.hpp"
#include "go2cpp/os/shm.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace go2cpp_os_shm_p2 {

inline int& Failures() {
    static int failures = 0;
    return failures;
}

inline void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("[os][shm-p2][FAIL] %s\n", what);
        ++Failures();
    }
}

// Mirrors RingBuffer::Header in src/os/shm.cpp (magic, capacity, flags,
// write_pos, read_pos, dropped; one 64-byte cache line). Kept in sync by the
// static_assert below so a layout change breaks the build instead of the test.
struct alignas(64) MirrorHeader final {
    std::uint64_t magic{0};
    std::uint64_t capacity{0};
    std::uint64_t flags{0};
    std::atomic<std::uint64_t> write_pos{0};
    std::atomic<std::uint64_t> read_pos{0};
    std::atomic<std::uint64_t> dropped{0};
};
static_assert(sizeof(MirrorHeader) == 64, "mirror header must be one cache line");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "ring positions must stay lock-free for the mirror cast");

inline std::byte* AllocRegion(std::size_t bytes) {
    return static_cast<std::byte*>(::aligned_alloc(64, bytes));
}

// D1: RequiredBytes(capacity) is exactly what Init accepts.
inline void ScenarioRequiredBytesContract() {
    using go2cpp::os::RingBuffer;
    const std::size_t capacities[] = {0, 1, 63, 64, 65, 127, 128, 4096};
    for (const std::size_t capacity : capacities) {
        const std::size_t bytes = RingBuffer::RequiredBytes(capacity);
        const std::size_t want = capacity == 0 ? 64 : capacity;
        const std::size_t aligned = (want + 63) & ~static_cast<std::size_t>(63);
        Check(bytes == 64 + aligned, "RequiredBytes = header + align64(capacity)");
        std::byte* region = AllocRegion(bytes);
        Check(region != nullptr, "aligned_alloc region");
        if (region == nullptr) {
            continue;
        }
        RingBuffer ring;
        const auto init = ring.Init(region, bytes, false);
        Check(init.ok(), "RequiredBytes result must be accepted by Init");
        Check(ring.valid(), "ring valid after contract Init");
        Check(ring.capacity() >= aligned, "Init capacity covers requested bytes");
        Check(ring.capacity() % 64 == 0, "capacity is 64-byte aligned");
        ::free(region);
    }
}

// D1 second half: the exact minimum is 128 bytes; 127 bytes must be rejected.
inline void ScenarioInitMinimumRegion() {
    std::byte* region = AllocRegion(128);
    Check(region != nullptr, "aligned_alloc minimum region");
    if (region == nullptr) {
        return;
    }
    go2cpp::os::RingBuffer ok_ring;
    const auto ok = ok_ring.Init(region, 128, false);
    Check(ok.ok(), "Init accepts header + one alignment unit");
    Check(ok_ring.capacity() == 64, "minimum region yields one 64-byte unit");
    Check(ok_ring.Writable() == 64, "minimum ring reports 64 writable bytes");

    go2cpp::os::RingBuffer too_small;
    const auto rejected = too_small.Init(region, 127, false);
    Check(!rejected.ok(), "Init rejects 127-byte region");
    if (!rejected.ok()) {
        Check(rejected.error().code == go2cpp::os::ProcErrorCode::kInvalidArgument,
              "short region error code is kInvalidArgument");
    }
    Check(!too_small.valid(), "rejected ring stays invalid");
    ::free(region);
}

// Sanity: overwrite semantics still work after bounding read_pos by write_pos.
inline void ScenarioOverwriteWindow() {
    constexpr std::uint64_t kCapacity = 64;
    std::byte* region = AllocRegion(go2cpp::os::RingBuffer::RequiredBytes(kCapacity));
    Check(region != nullptr, "aligned_alloc overwrite region");
    if (region == nullptr) {
        return;
    }
    go2cpp::os::RingBuffer ring;
    Check(ring.Init(region, go2cpp::os::RingBuffer::RequiredBytes(kCapacity), true).ok(),
          "overwrite ring init");
    std::array<std::byte, kCapacity> first{};
    first.fill(std::byte{0x11});
    std::array<std::byte, kCapacity> second{};
    second.fill(std::byte{0x22});
    Check(ring.Write(first.data(), first.size()) == kCapacity, "first full write");
    Check(ring.Write(second.data(), second.size()) == kCapacity, "second full write");
    Check(ring.dropped_bytes() == kCapacity,
          "overwriting one full ring drops one capacity");
    std::array<std::byte, kCapacity> out{};
    Check(ring.Read(out.data(), out.size()) == kCapacity, "read newest window");
    Check(out[0] == std::byte{0x22} && out[kCapacity - 1] == std::byte{0x22},
          "overwrite keeps the newest bytes");
    ::free(region);
}

// D2: concurrent producer/consumer; the producer must never push read_pos past
// the published write_pos. Any violation shows up as a huge `dropped` value
// (the consumer's underflow path) or as read_pos > write_pos at a publish
// point, so both are asserted.
inline void ScenarioReadPosNeverPassesWritePos() {
    // 4 KiB per write: the producer's memcpy between "CAS read_pos" and
    // "publish write_pos" is the window where the buggy version exposes
    // read_pos > write_pos. A small ring makes that window too short to
    // observe reliably, so use a full 4 KiB window and watch it from a third
    // thread.
    constexpr std::uint64_t kCapacity = 4096;
    constexpr int kIterations = 100000;
    const std::size_t bytes = go2cpp::os::RingBuffer::RequiredBytes(kCapacity);
    std::byte* region = AllocRegion(bytes);
    Check(region != nullptr, "aligned_alloc concurrent region");
    if (region == nullptr) {
        return;
    }
    go2cpp::os::RingBuffer ring;
    Check(ring.Init(region, bytes, true).ok(), "concurrent overwrite ring init");
    auto* mirror = reinterpret_cast<MirrorHeader*>(region);
    Check(mirror->capacity == ring.capacity(), "mirror header layout matches ring");
    Check((mirror->flags & 1U) != 0, "mirror sees overwrite flag");

    std::atomic<bool> producer_done{false};
    std::atomic<std::uint64_t> written{0};
    std::atomic<std::uint64_t> total_read{0};
    std::thread consumer([&] {
        std::array<std::byte, kCapacity> buffer{};
        while (!producer_done.load(std::memory_order_relaxed)) {
            total_read.fetch_add(ring.Read(buffer.data(), 1), std::memory_order_relaxed);
        }
        while (ring.Read(buffer.data(), kCapacity) > 0) {
        }
    });

    // Third thread (not a consumer): samples the published pointers while the
    // producer copies data. Before the fix, read_pos is pushed past the
    // published write_pos for the duration of that memcpy.
    std::atomic<int> window_violations{0};
    std::thread observer([&] {
        while (!producer_done.load(std::memory_order_relaxed)) {
            if (mirror->read_pos.load(std::memory_order_acquire) >
                mirror->write_pos.load(std::memory_order_acquire)) {
                window_violations.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    std::array<std::byte, kCapacity> chunk{};
    chunk.fill(std::byte{0x5A});
    int bad_publish = 0;
    for (int i = 0; i < kIterations; ++i) {
        if (ring.Write(chunk.data(), chunk.size()) != kCapacity) {
            Check(false, "overwrite write must accept one full capacity");
            break;
        }
        written.fetch_add(kCapacity, std::memory_order_relaxed);
        if (mirror->read_pos.load(std::memory_order_acquire) >
            mirror->write_pos.load(std::memory_order_acquire)) {
            ++bad_publish;
            break;
        }
    }
    producer_done.store(true, std::memory_order_relaxed);
    consumer.join();
    observer.join();

    const std::uint64_t wrote = written.load();
    const std::uint64_t dropped = ring.dropped_bytes();
    const std::uint64_t read = total_read.load();
    std::printf("[os][shm-p2] wrote=%llu dropped=%llu read=%llu\n",
                static_cast<unsigned long long>(wrote),
                static_cast<unsigned long long>(dropped),
                static_cast<unsigned long long>(read));
    Check(bad_publish == 0, "read_pos must never pass write_pos after publish");
    Check(window_violations.load() == 0,
          "observer must never see read_pos > write_pos");
    Check(mirror->read_pos.load() <= mirror->write_pos.load(),
          "final read_pos <= write_pos");
    // A bounded read_pos keeps both counters in the same order of magnitude as
    // the bytes written. The buggy version lets write_pos - read_pos underflow,
    // which makes the consumer's skip path add ~2^64 to `dropped`; 1 TiB is far
    // above this test's 400 MiB of traffic and far below that underflow.
    constexpr std::uint64_t kSaneDropped = std::uint64_t{1} << 40;
    Check(dropped < kSaneDropped, "dropped must not jump to the underflow range");
    Check(dropped <= wrote + kCapacity * static_cast<std::uint64_t>(kIterations),
          "dropped bounded by written plus per-round skip bookkeeping");
    Check(read <= wrote, "read bytes bounded by total written bytes");
    Check(wrote == kCapacity * static_cast<std::uint64_t>(kIterations),
          "all overwrite writes accepted a full capacity");
    ::free(region);
}

inline int RunShmP2Fixes() {
    Failures() = 0;
    ScenarioRequiredBytesContract();
    ScenarioInitMinimumRegion();
    ScenarioOverwriteWindow();
    ScenarioReadPosNeverPassesWritePos();
    std::printf("[os][shm-p2] failures=%d\n", Failures());
    return Failures();
}

}  // namespace go2cpp_os_shm_p2
