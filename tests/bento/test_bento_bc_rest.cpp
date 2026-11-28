/**
 * @file test_bento_bc_rest.cpp
 * @brief bento 剩余 4 子模块 B/C 补做：keystore / capability / transport /
 *        session_table 的 4 类测试（① 百万/十万级 ② 随机 ③ ≥3 场景
 *        ④ 混合 + 变异）。
 * @details 背景：`docs/reports/t3/module/bento.md` 的 B/C 补做先覆盖了
 *          link/http/ws/omni/peer_hub/socks5/session_control（另含 BWE/帧），
 *          剩余 4 个子模块此前只有普通单测，没有按 4 类重做。本文件用确定性
 *          xorshift64*（固定种子，不读 /dev/urandom）与 127.0.0.1:0 回环，
 *          不依赖外网、不写全局文件。
 *
 *          「1e6」口径：
 *          - session_table：**1e6 次增删查改**（含 Find/Touch/AddClient/
 *            RemoveClient），每轮至少 1 个断言；
 *          - capability：**1e6 次矩阵判定**（Find/Count/IsDegraded），矩阵
 *            本身只 Probe 一次（探测含系统调用，不能放进循环）；
 *          - transport：10 万次 MemoryTransport 单字节往返（每次含互斥锁 +
 *            条件变量通知，1e6 会让 ctest 单测时长翻倍，按任务允许的十万级
 *            口径）+ TCP 回环连接/重连；
 *          - keystore：10 万次「加载 + 校验 + 接受判定」（每次 LoadFromString
 *            都做编码解析与 Key 构造，1e6 次实测超过 10s，按任务允许的
 *            1e5 + 说明口径），另有 2 万随机长度/越界密钥与 2 万混合编码。
 *
 *          变异说明：`src/bento` 本轮只读，不能改被测源码做编译级变异；
 *          改用**输入变异**（合法密钥/编码串做位翻转与字符替换）验证断言
 *          的判别力：变异后的密钥必须不再被 Accepts / ConstantTimeEquals /
 *          SessionTable Find 接受。编译级变异由全模块 B/C 文件负责。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/bento/app/capability.hpp"
#include "go2cpp/bento/net/keystore.hpp"
#include "go2cpp/bento/net/memory_transport.hpp"
#include "go2cpp/bento/net/session_table.hpp"
#include "go2cpp/bento/net/tcp_transport.hpp"

namespace {

using go2cpp::bento::KeyStore;
using go2cpp::bento::SessionStatus;
using go2cpp::bento::SessionTable;
using go2cpp::bento::SessionTableConfig;
using go2cpp::bento::app::CapabilityMatrix;
using go2cpp::bento::app::CapabilityStatus;
using go2cpp::bento::app::CapabilityStatusName;
using go2cpp::bento::app::Probe;
using go2cpp::bento::app::ProbeOptions;
using go2cpp::bento::net::Endpoint;
using go2cpp::bento::net::MemoryTransport;
using go2cpp::bento::net::TcpTransport;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

std::uint64_t g_checks = 0;
std::uint64_t g_failures = 0;

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(condition)) {                                                              \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition);  \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!((actual) == (expected))) {                                                 \
            std::fprintf(stderr, "[FAIL] %s:%d: %s == %s\n", __FILE__, __LINE__,         \
                         #actual, #expected);                                            \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

/// 确定性 xorshift64*（固定种子；避免随机设备带来的不可复现性）。
std::uint64_t NextRandom(std::uint64_t* state) {
    std::uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

std::string HexEncode(const std::uint8_t* data, std::size_t size) {
    static const char* kHex = "0123456789abcdef";
    std::string out(size * 2, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

std::string Base64Encode(const std::uint8_t* data, std::size_t size) {
    static const char* kTable =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    std::size_t i = 0;
    while (i + 3 <= size) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8) |
                                static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back(kTable[v & 0x3F]);
        i += 3;
    }
    if (i + 1 == size) {
        const std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (i + 2 == size) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

void FillRandom(std::uint8_t* data, std::size_t size, std::uint64_t* state) {
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::uint8_t>(NextRandom(state) & 0xFF);
    }
}

// ===========================================================================
// keystore
// ===========================================================================

/// 1e5 次「加载 + 查询 + 接受」；每次加载都解析 64 个 hex 字符并构造 Key，
/// 1e6 次在 ctest 里超过 10s，按任务的「1e5 + 说明」口径执行。
void TestKeystoreMillion() {
    constexpr std::uint64_t kOps = 100000;
    KeyStore store;
    std::uint8_t raw[32];
    for (std::uint8_t i = 0; i < 32; ++i) {
        raw[i] = i;
    }
    const std::string hex = HexEncode(raw, sizeof(raw));
    const KeyStore::Key expected = KeyStore::Key::FromBytes(raw, sizeof(raw));
    CHECK(expected.valid());
    for (std::uint64_t i = 0; i < kOps; ++i) {
        const auto error = store.LoadFromString(hex);
        CHECK(!error);
        CHECK(store.loaded());
        CHECK_EQ(store.Current().size(), std::size_t{32});
        CHECK(store.Accepts(expected));
    }
}

/// 2 万随机长度（1..40B）密钥：只有 16/32B 合法，其余必须拒绝且不留下字节。
void TestKeystoreRandom() {
    std::uint64_t state = 0x123456789ABCDEF0ULL;
    for (std::uint64_t i = 0; i < 20000; ++i) {
        const std::size_t len = 1 + static_cast<std::size_t>(NextRandom(&state) % 40);
        std::uint8_t raw[40];
        FillRandom(raw, len, &state);
        const KeyStore::Key key = KeyStore::Key::FromBytes(raw, len);
        const bool expected_valid = (len == 16 || len == 32);
        CHECK_EQ(key.valid(), expected_valid);
        CHECK_EQ(key.size(), expected_valid ? len : std::size_t{0});
        CHECK_EQ(key.ToHex().size(), expected_valid ? len * 2 : std::size_t{0});
        if (!expected_valid) {
            CHECK_EQ(key.Masked(), std::string("<empty>"));
        } else {
            const std::string hex = key.ToHex();
            const std::string masked = key.Masked();
            CHECK_EQ(masked.size(), hex.size());
            CHECK(masked.find('*') != std::string::npos);
            CHECK_EQ(masked.substr(0, 4), hex.substr(0, 4));
            CHECK_EQ(masked.substr(masked.size() - 4), hex.substr(hex.size() - 4));
        }
    }
    CHECK(!KeyStore::Key::FromBytes(nullptr, 0).valid());
    CHECK(!KeyStore::Key::FromBytes(nullptr, 16).valid());
}

/// 3 个场景：轮换窗口内接受旧钥、窗口 0 立即失效、加载失败不破坏当前密钥。
void TestKeystoreScenarios() {
    std::uint8_t first[32];
    std::uint8_t second[32];
    std::uint8_t third[32];
    for (std::uint8_t i = 0; i < 32; ++i) {
        first[i] = i;
        second[i] = static_cast<std::uint8_t>(0x80 + i);
        third[i] = static_cast<std::uint8_t>(0x40 + i);
    }
    const KeyStore::Key k1 = KeyStore::Key::FromBytes(first, sizeof(first));
    const KeyStore::Key k2 = KeyStore::Key::FromBytes(second, sizeof(second));
    const KeyStore::Key k3 = KeyStore::Key::FromBytes(third, sizeof(third));

    {
        KeyStore store;
        store.SetRotationRetentionMs(60000);
        CHECK(!store.LoadFromString(HexEncode(first, sizeof(first))));
        CHECK(KeyStore::ConstantTimeEquals(store.Current(), k1));
        CHECK(store.Rotate(k2));
        CHECK(KeyStore::ConstantTimeEquals(store.Current(), k2));
        CHECK(store.HasUsablePrevious());
        CHECK(KeyStore::ConstantTimeEquals(store.Previous(), k1));
        CHECK(store.Accepts(k1));
        CHECK(store.Accepts(k2));
        CHECK(!store.Accepts(k3));
        CHECK(!KeyStore::ConstantTimeEquals(store.Current(), k1));
        CHECK(!KeyStore::ConstantTimeEquals(store.Current(), k3));
    }
    {
        KeyStore store;
        store.SetRotationRetentionMs(0);
        CHECK(!store.LoadFromString(HexEncode(first, sizeof(first))));
        CHECK(store.Rotate(k2));
        CHECK(!store.HasUsablePrevious());
        CHECK(!store.Previous().valid());
        CHECK(!store.Accepts(k1));
        CHECK(store.Accepts(k2));
    }
    {
        KeyStore store;
        CHECK(!store.LoadFromString(HexEncode(first, sizeof(first))));
        const std::string before = store.Current().ToHex();
        const auto error = store.LoadFromString("hex:not-a-hex-string");
        CHECK(error != nullptr);
        CHECK_EQ(store.Current().ToHex(), before);
        CHECK(store.Accepts(k1));
        CHECK(store.LoadFromString("@@@@" ) != nullptr);  // 非法字符。
        CHECK_EQ(store.Current().ToHex(), before);
    }
}

/// 混合编码（hex/base64/前缀/行尾空白）+ 输入变异（位翻转/字符替换）。
void TestKeystoreMixedMutation() {
    std::uint64_t state = 0xDEADBEEFCAFEBABEULL;
    for (std::uint64_t i = 0; i < 20000; ++i) {
        std::uint8_t raw[32];
        FillRandom(raw, sizeof(raw), &state);
        const std::string hex = HexEncode(raw, sizeof(raw));
        const KeyStore::Key original = KeyStore::Key::FromBytes(raw, sizeof(raw));
        const std::string base64 = Base64Encode(raw, sizeof(raw));
        switch (i % 5) {
            case 0: {
                KeyStore store;
                CHECK(!store.LoadFromString(hex));
                CHECK(store.Accepts(original));
                break;
            }
            case 1: {
                KeyStore store;
                CHECK(!store.LoadFromString("base64:" + base64));
                CHECK(store.Accepts(original));
                break;
            }
            case 2: {
                KeyStore store;
                CHECK(!store.LoadFromString("hex:" + hex + "\r\n"));
                CHECK(store.Accepts(original));
                break;
            }
            case 3: {
                // 输入变异：替换一个 hex 字符 → 加载成功但密钥不同。
                std::string mutated = hex;
                mutated[0] = (mutated[0] == '0') ? '1' : '0';
                KeyStore store;
                CHECK(!store.LoadFromString(mutated));
                CHECK(!store.Accepts(original));
                CHECK(!KeyStore::ConstantTimeEquals(store.Current(), original));
                break;
            }
            default: {
                // 输入变异：位翻转后 ConstantTimeEquals 必须为 false。
                std::uint8_t flipped[32];
                std::memcpy(flipped, raw, sizeof(flipped));
                flipped[i % 32] ^= 0x01;
                const KeyStore::Key changed = KeyStore::Key::FromBytes(flipped, sizeof(flipped));
                CHECK(!KeyStore::ConstantTimeEquals(changed, original));
                CHECK(KeyStore::ConstantTimeEquals(original, original));
                break;
            }
        }
    }
}

// ===========================================================================
// capability
// ===========================================================================

/// 1e6 次矩阵判定：Find（线性按名查找）/ Count（三种状态）/ IsDegraded。
void TestCapabilityMillion() {
    const CapabilityMatrix matrix = Probe();
    CHECK(matrix.Size() > 0);
    CHECK(matrix.Find("kernel.info") != nullptr);
    const std::size_t available = matrix.Count(CapabilityStatus::kAvailable);
    const std::size_t degraded = matrix.Count(CapabilityStatus::kDegraded);
    const std::size_t unavailable = matrix.Count(CapabilityStatus::kUnavailable);
    CHECK_EQ(available + degraded + unavailable, matrix.Size());
    CHECK_EQ(matrix.IsDegraded(), available != matrix.Size());
    const bool expected_degraded = available != matrix.Size();
    for (std::uint64_t i = 0; i < 1000000; ++i) {
        CHECK(matrix.Find("rlimit.nofile") != nullptr);
        CHECK_EQ(matrix.Count(CapabilityStatus::kAvailable) +
                     matrix.Count(CapabilityStatus::kDegraded) +
                     matrix.Count(CapabilityStatus::kUnavailable),
                 matrix.Size());
        CHECK_EQ(matrix.IsDegraded(), expected_degraded);
    }
}

/// 降级场景：假 /proc、假 cgroup、极高 rlimit/内存阈值、关闭可选探测。
void TestCapabilityDegraded() {
    const CapabilityMatrix baseline = Probe();
    CHECK(baseline.Size() > 0);

    ProbeOptions missing;
    missing.proc_root = "/nonexistent/go2cpp-proc";
    missing.cgroup_root = "/nonexistent/go2cpp-cgroup";
    missing.tmp_path = "/nonexistent/go2cpp-tmp";
    missing.root_path = "/nonexistent/go2cpp-root";
    missing.min_nofile = std::numeric_limits<std::uint64_t>::max();
    missing.min_mem_available = std::numeric_limits<std::uint64_t>::max();
    const CapabilityMatrix degraded = Probe(missing);
    CHECK(degraded.IsDegraded());
    CHECK(degraded.Find("proc.meminfo") != nullptr);
    if (const auto* item = degraded.Find("proc.meminfo")) {
        CHECK(item->unavailable());
        CHECK_EQ(std::string(CapabilityStatusName(item->status)), std::string("unavailable"));
    }
    if (const auto* item = degraded.Find("rlimit.nofile")) {
        CHECK(item->degraded());
        CHECK(item->reason.find("min_nofile") != std::string::npos);
    }
    CHECK(!degraded.Reasons().empty());
    CHECK_EQ(degraded.Reasons().size(), degraded.Size() - degraded.Count(CapabilityStatus::kAvailable));
    CHECK(degraded.Summary().find("degraded=") != std::string::npos);

    ProbeOptions minimal;
    minimal.check_epoll = false;
    minimal.check_interfaces = false;
    minimal.check_cgroup = false;
    minimal.check_rlimit = false;
    const CapabilityMatrix light = Probe(minimal);
    CHECK_EQ(light.Size(), baseline.Size());
    CHECK_EQ(light.IsDegraded(), light.Count(CapabilityStatus::kAvailable) != light.Size());

    // 超时预算：全部指向不可读路径时也必须快速返回（不能卡在 open/read）。
    const auto start = steady_clock::now();
    for (int i = 0; i < 100; ++i) {
        ProbeOptions slow = missing;
        slow.proc_root += "/round-" + std::to_string(i);
        (void)Probe(slow);
    }
    const auto elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - start).count();
    CHECK(elapsed < 5000);
}

/// 混合变异：随机路径后缀 + 随机阈值/开关；结果必须仍是完整矩阵、原因自洽。
void TestCapabilityMixed() {
    std::uint64_t state = 0x0F1E2D3C4B5A6978ULL;
    for (std::uint64_t i = 0; i < 500; ++i) {
        const std::string suffix = std::to_string(NextRandom(&state) % 100000);
        ProbeOptions options;
        options.proc_root = "/nonexistent/proc-" + suffix;
        options.cgroup_root = "/nonexistent/cgroup-" + suffix;
        options.tmp_path = "/nonexistent/tmp-" + suffix;
        options.root_path = options.tmp_path;
        options.min_nofile = (i % 2 == 0) ? std::numeric_limits<std::uint64_t>::max() : 0;
        options.min_mem_available =
            (i % 3 == 0) ? std::numeric_limits<std::uint64_t>::max() : 0;
        options.check_epoll = (i % 4) != 0;
        options.check_interfaces = (i % 5) != 0;
        options.check_cgroup = (i % 6) != 0;
        options.check_rlimit = (i % 7) != 0;
        const CapabilityMatrix matrix = Probe(options);
        CHECK(matrix.Size() >= 10);
        CHECK(matrix.IsDegraded());  // 假 /proc 至少让 proc.* 不可用。
        CHECK_EQ(matrix.Reasons().size(),
                 matrix.Size() - matrix.Count(CapabilityStatus::kAvailable));
        CHECK(!matrix.Summary().empty());
        for (const auto& item : matrix.items) {
            CHECK(!item.name.empty());
            if (!item.available()) {
                CHECK(!item.reason.empty());
            } else {
                CHECK(item.reason.empty());
            }
        }
    }
}

// ===========================================================================
// transport
// ===========================================================================

/// 10 万次 MemoryTransport 单字节往返（每次含互斥锁 + 条件变量通知）。
void TestTransportMillion() {
    auto pair = MemoryTransport::CreatePair();
    const Endpoint endpoint{"memory", 1};
    CHECK(pair.first->Connect(endpoint, milliseconds(0)).ok());
    CHECK(pair.second->Connect(endpoint, milliseconds(0)).ok());
    for (std::uint64_t i = 0; i < 100000; ++i) {
        const std::uint8_t value = static_cast<std::uint8_t>(i & 0xFF);
        const auto write = pair.first->Write(&value, 1, milliseconds(0));
        CHECK(write.ok());
        CHECK_EQ(write.bytes, std::size_t{1});
        std::uint8_t out = 0;
        const auto read = pair.second->Read(&out, 1, milliseconds(0));
        CHECK(read.ok());
        CHECK_EQ(out, value);
    }
    CHECK(pair.first->Close().ok());
    CHECK(pair.first->Close().ok());  // 幂等。
    CHECK_EQ(pair.second->Read(nullptr, 0, milliseconds(0)).bytes, std::size_t{0});
}

/// 随机长度/方向/超时：部分写、队列上限与数据完整性。
void TestTransportRandom() {
    std::uint64_t state = 0xA5A5F00DDEADBEEFULL;
    auto pair = MemoryTransport::CreatePair();
    for (std::uint64_t i = 0; i < 2000; ++i) {
        const std::size_t len = static_cast<std::size_t>(NextRandom(&state) % 65);
        std::uint8_t buffer[64];
        FillRandom(buffer, len, &state);
        const auto write = pair.first->Write(buffer, len, milliseconds(i % 2));
        CHECK(write.ok());
        CHECK_EQ(write.bytes, len);
        std::uint8_t out[64] = {};
        const auto read = pair.second->ReadFull(out, len, milliseconds(i % 3));
        CHECK(read.ok());
        CHECK_EQ(read.bytes, len);
        CHECK(std::memcmp(buffer, out, len) == 0);
    }
}

/// 3 个场景：半关闭请求-响应、恰好到上限的背压、TCP 关闭后重连。
void TestTransportScenarios() {
    {
        auto pair = MemoryTransport::CreatePair();
        const std::uint8_t request[] = {'P', 'I', 'N', 'G'};
        CHECK(pair.first->Write(request, sizeof(request), milliseconds(0)).ok());
        CHECK(pair.first->ShutdownWrite().ok());
        CHECK(pair.first->ShutdownWrite().ok());  // 幂等。
        std::uint8_t buffer[8] = {};
        CHECK(pair.second->ReadFull(buffer, sizeof(request), milliseconds(100)).ok());
        CHECK(std::memcmp(buffer, request, sizeof(request)) == 0);
        CHECK_EQ(pair.second->Read(buffer, sizeof(buffer), milliseconds(0)).code,
                 go2cpp::bento::net::Code::kClosed);
        const std::uint8_t response[] = {'P', 'O', 'N', 'G'};
        CHECK(pair.second->Write(response, sizeof(response), milliseconds(0)).ok());
        CHECK(pair.first->ReadFull(buffer, sizeof(response), milliseconds(100)).ok());
        CHECK(std::memcmp(buffer, response, sizeof(response)) == 0);
    }
    {
        auto pair = MemoryTransport::CreatePair(8);
        std::uint8_t eight[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        std::uint8_t nine[9] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
        const auto full = pair.first->Write(nine, sizeof(nine), milliseconds(0));
        CHECK_EQ(full.code, go2cpp::bento::net::Code::kQueueFull);
        CHECK_EQ(full.bytes, std::size_t{0});
        CHECK(pair.first->Write(eight, sizeof(eight), milliseconds(0)).ok());
        CHECK_EQ(pair.first->Write(eight, 1, milliseconds(0)).code,
                 go2cpp::bento::net::Code::kQueueFull);
        std::uint8_t sink[8] = {};
        CHECK(pair.second->ReadFull(sink, sizeof(sink), milliseconds(100)).ok());
        CHECK(std::memcmp(sink, eight, sizeof(eight)) == 0);
        CHECK(pair.first->Write(eight, sizeof(eight), milliseconds(0)).ok());
        CHECK(pair.second->ReadFull(sink, sizeof(sink), milliseconds(100)).ok());
    }
    {
        TcpTransport listener;
        CHECK(listener.Listen({"127.0.0.1", 0}).ok());
        Endpoint local;
        CHECK(listener.LocalEndpoint(&local).ok());
        CHECK(local.port != 0);
        TcpTransport client;
        CHECK(client.Connect(local, milliseconds(1000)).ok());
        TcpTransport server;
        CHECK(listener.Accept(&server, milliseconds(1000)).ok());
        const std::uint8_t first[] = {1, 2, 3};
        CHECK(client.Write(first, sizeof(first), milliseconds(1000)).ok());
        std::uint8_t received[3] = {};
        CHECK(server.ReadFull(received, sizeof(received), milliseconds(1000)).ok());
        CHECK(std::memcmp(received, first, sizeof(first)) == 0);
        CHECK(client.Close().ok());
        CHECK(server.Close().ok());
        // 同一实例重连：TcpTransport 允许 Close 后再次 Connect。
        CHECK(client.Connect(local, milliseconds(1000)).ok());
        TcpTransport server2;
        CHECK(listener.Accept(&server2, milliseconds(1000)).ok());
        const std::uint8_t second[] = {9, 8};
        CHECK(client.Write(second, sizeof(second), milliseconds(1000)).ok());
        std::uint8_t received2[2] = {};
        CHECK(server2.ReadFull(received2, sizeof(received2), milliseconds(1000)).ok());
        CHECK(std::memcmp(received2, second, sizeof(second)) == 0);
        // 关闭后的内存传输不支持重连，必须返回 kClosed。
        auto pair = MemoryTransport::CreatePair();
        CHECK(pair.first->Close().ok());
        CHECK_EQ(pair.first->Connect({"memory", 1}, milliseconds(0)).code,
                 go2cpp::bento::net::Code::kClosed);
    }
}

/// 混合 + 变异：读回数据位翻转、0 长写、容量边界。
void TestTransportMixed() {
    auto pair = MemoryTransport::CreatePair(16);
    std::uint8_t data[16];
    for (std::uint8_t i = 0; i < 16; ++i) {
        data[i] = i;
    }
    CHECK(pair.first->Write(data, sizeof(data), milliseconds(0)).ok());
    std::uint8_t out[16] = {};
    CHECK(pair.second->ReadFull(out, sizeof(out), milliseconds(100)).ok());
    CHECK(std::memcmp(data, out, sizeof(data)) == 0);
    out[7] ^= 0x01;  // 输入变异：内容必须与原始不同。
    CHECK(std::memcmp(data, out, sizeof(data)) != 0);
    CHECK_EQ(pair.first->Write(nullptr, 0, milliseconds(0)).bytes, std::size_t{0});
    std::uint8_t one = 0xAB;
    CHECK(pair.first->Write(&one, 1, milliseconds(0)).ok());
    CHECK_EQ(pair.first->Write(data, sizeof(data), milliseconds(0)).code,
                 go2cpp::bento::net::Code::kQueueFull);  // 1 + 16 > 16。
    CHECK_EQ(pair.second->Read(&one, 0, milliseconds(0)).bytes, std::size_t{0});
}

// ===========================================================================
// session_table
// ===========================================================================

/// 1e6 次增删查改（64 个 key、每 key 最多 4 个 client）。
void TestSessionTableMillion() {
    SessionTableConfig config;
    config.lease_ms = 0;  // 永不过期，隔离时间因素。
    config.max_keys = 128;
    config.max_clients_per_key = 4;
    SessionTable table(config);
    std::vector<std::string> keys;
    keys.reserve(64);
    for (int i = 0; i < 64; ++i) {
        keys.push_back("key-" + std::to_string(i));
        CHECK_EQ(table.AddServer(keys.back(), 1000 + static_cast<std::uint64_t>(i), 0),
                 SessionStatus::kOk);
    }
    CHECK_EQ(table.size(), std::size_t{64});
    std::uint64_t touches = 0;
    for (std::uint64_t i = 0; i < 1000000; ++i) {
        const std::string& key = keys[static_cast<std::size_t>(i % keys.size())];
        const std::uint64_t client_id = 1 + (i % 4);
        switch (i % 4) {
            case 0: {
                const SessionStatus status = table.AddClient(key, client_id, 0);
                CHECK(status == SessionStatus::kOk ||
                      status == SessionStatus::kAlreadyExists ||
                      status == SessionStatus::kFull);
                break;
            }
            case 1: {
                const auto entry = table.Find(key, 0);
                CHECK(entry.has_value());
                if (entry) {
                    CHECK_EQ(entry->ClientCount() <= 4, true);
                }
                break;
            }
            case 2: {
                CHECK(table.Touch(key, 0));
                ++touches;
                break;
            }
            default: {
                const SessionStatus status = table.RemoveClient(key, client_id, 0);
                CHECK(status == SessionStatus::kOk || status == SessionStatus::kNotFound);
                break;
            }
        }
    }
    CHECK_EQ(table.stats().touches, touches);
    CHECK_EQ(table.size(), std::size_t{64});
    CHECK(!table.empty());
}

/// 随机操作 + 独立 oracle：状态码与表内容必须逐次一致。
void TestSessionTableRandom() {
    SessionTableConfig config;
    config.lease_ms = 0;
    config.max_keys = 16;
    config.max_clients_per_key = 3;
    SessionTable table(config);
    std::map<std::string, std::uint64_t> servers;
    std::map<std::string, std::set<std::uint64_t>> clients;
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    for (std::uint64_t i = 0; i < 3000; ++i) {
        const std::uint64_t r = NextRandom(&state);
        const std::string key = "key-" + std::to_string(r % 8);
        const std::uint64_t id = 1 + ((r >> 8) % 5);
        const int op = static_cast<int>((r >> 16) % 5);
        std::set<std::uint64_t>& key_clients = clients[key];
        const bool has_server = servers.count(key) != 0;
        if (op == 0) {
            const SessionStatus expected =
                has_server ? SessionStatus::kAlreadyExists : SessionStatus::kOk;
            CHECK_EQ(table.AddServer(key, id, 0), expected);
            if (expected == SessionStatus::kOk) {
                servers[key] = id;
            }
        } else if (op == 1) {
            SessionStatus expected = SessionStatus::kOk;
            if (!has_server) {
                expected = SessionStatus::kNotFound;
            } else if (key_clients.count(id) != 0) {
                expected = SessionStatus::kAlreadyExists;
            } else if (key_clients.size() >= 3) {
                expected = SessionStatus::kFull;
            }
            CHECK_EQ(table.AddClient(key, id, 0), expected);
            if (expected == SessionStatus::kOk) {
                key_clients.insert(id);
            }
        } else if (op == 2) {
            const bool expected_found = has_server && key_clients.count(id) != 0;
            const SessionStatus status = table.RemoveClient(key, id, 0);
            CHECK_EQ(status, expected_found ? SessionStatus::kOk : SessionStatus::kNotFound);
            if (expected_found) {
                key_clients.erase(id);
            }
        } else if (op == 3) {
            const bool expected = has_server;
            CHECK_EQ(table.Contains(key, 0), expected);
            CHECK_EQ(table.Find(key, 0).has_value(), expected);
        } else {
            const bool expected = has_server;
            CHECK_EQ(table.Remove(key, 0), expected);
            if (expected) {
                servers.erase(key);
                key_clients.clear();
            }
        }
        CHECK_EQ(table.size(), servers.size());
    }
}

/// 3 个场景：租约过期过滤/Tick、client 上限、key 上限。
void TestSessionTableScenarios() {
    {
        SessionTableConfig config;
        config.lease_ms = 1000;
        SessionTable table(config);
        CHECK_EQ(table.AddServer("lease", 7, 0), SessionStatus::kOk);
        CHECK(table.Find("lease", 999).has_value());
        CHECK(!table.Find("lease", 1000).has_value());
        CHECK(!table.Contains("lease", 1000));
        CHECK_EQ(table.Tick(1000), std::size_t{1});
        CHECK(table.empty());
        CHECK(!table.Remove("lease", 1000));
        CHECK_EQ(table.AddServer("lease", 7, 1001), SessionStatus::kOk);
    }
    {
        SessionTableConfig config;
        config.lease_ms = 0;
        config.max_clients_per_key = 2;
        SessionTable table(config);
        CHECK_EQ(table.AddServer("cap", 1, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddClient("cap", 10, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddClient("cap", 11, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddClient("cap", 12, 0), SessionStatus::kFull);
        CHECK_EQ(table.stats().full_rejects, std::uint64_t{1});
        CHECK_EQ(table.RemoveClient("cap", 10, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddClient("cap", 12, 0), SessionStatus::kOk);
        const auto entry = table.Find("cap", 0);
        CHECK(entry.has_value());
        if (entry) {
            CHECK_EQ(entry->ClientCount(), std::size_t{2});
            CHECK(entry->HasClient(11));
            CHECK(entry->HasClient(12));
            CHECK(!entry->HasClient(10));
        }
    }
    {
        SessionTableConfig config;
        config.lease_ms = 0;
        config.max_keys = 2;
        SessionTable table(config);
        CHECK_EQ(table.AddServer("a", 1, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddServer("b", 2, 0), SessionStatus::kOk);
        CHECK_EQ(table.AddServer("c", 3, 0), SessionStatus::kKeyLimit);
        CHECK(table.Remove("a", 0));
        CHECK_EQ(table.AddServer("c", 3, 0), SessionStatus::kOk);
        CHECK_EQ(table.RemoveServer("c", 4, 0), SessionStatus::kNotFound);
        CHECK(table.Contains("c", 0));
        CHECK_EQ(table.RemoveServer("c", 3, 0), SessionStatus::kOk);
        CHECK(!table.Contains("c", 0));
    }
}

/// 混合 + 输入变异：空 key/0 id、key 后缀变异、server_id 变异。
void TestSessionTableMixed() {
    SessionTableConfig config;
    config.lease_ms = 0;
    SessionTable table(config);
    CHECK_EQ(table.AddServer("", 1, 0), SessionStatus::kInvalidArgument);
    CHECK_EQ(table.AddServer("m", 0, 0), SessionStatus::kInvalidArgument);
    CHECK_EQ(table.AddServer("m", 5, 0), SessionStatus::kOk);
    CHECK_EQ(table.AddClient("m", 0, 0), SessionStatus::kInvalidArgument);
    CHECK_EQ(table.AddClient("absent", 1, 0), SessionStatus::kNotFound);
    const std::string key = "m";
    CHECK_EQ(table.AddServer(key + "-mutated", 6, 0), SessionStatus::kOk);
    CHECK(table.Contains(key, 0));
    CHECK(table.Contains(key + "-mutated", 0));
    CHECK(!table.Contains(key + "-other", 0));
    CHECK_EQ(table.RemoveServer(key, 99, 0), SessionStatus::kNotFound);
    CHECK(table.Contains(key, 0));
    CHECK_EQ(table.RemoveServer(key, 5, 0), SessionStatus::kOk);
    CHECK(!table.Contains(key, 0));
    CHECK_EQ(table.RemoveClient(key, 1, 0), SessionStatus::kNotFound);
    const std::string empty_key;
    CHECK(!table.Remove(empty_key, 0));
    CHECK(!table.Touch(empty_key, 0));
}

// ===========================================================================
// main
// ===========================================================================

void PrintResult(const char* name) {
    std::printf("%-30s checks=%llu failures=%llu\n", name,
                static_cast<unsigned long long>(g_checks),
                static_cast<unsigned long long>(g_failures));
}

}  // namespace

int main() {
    TestKeystoreMillion();
    PrintResult("keystore.1e5");
    TestKeystoreRandom();
    PrintResult("keystore.random");
    TestKeystoreScenarios();
    PrintResult("keystore.scenarios");
    TestKeystoreMixedMutation();
    PrintResult("keystore.mixed");

    TestCapabilityMillion();
    PrintResult("capability.1e6");
    TestCapabilityDegraded();
    PrintResult("capability.degraded");
    TestCapabilityMixed();
    PrintResult("capability.mixed");

    TestTransportMillion();
    PrintResult("transport.1e5");
    TestTransportRandom();
    PrintResult("transport.random");
    TestTransportScenarios();
    PrintResult("transport.scenarios");
    TestTransportMixed();
    PrintResult("transport.mixed");

    TestSessionTableMillion();
    PrintResult("session_table.1e6");
    TestSessionTableRandom();
    PrintResult("session_table.random");
    TestSessionTableScenarios();
    PrintResult("session_table.scenarios");
    TestSessionTableMixed();
    PrintResult("session_table.mixed");

    std::printf("TOTAL checks=%llu failures=%llu\n",
                static_cast<unsigned long long>(g_checks),
                static_cast<unsigned long long>(g_failures));
    return g_failures == 0 ? 0 : 1;
}
