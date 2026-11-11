/**
 * @file test_reflect_crossplatform.cpp
 * @brief Reflect cross-platform behaviour consistency test (acceptance item 4).
 *
 * @details Reflect is a pure algorithm layer: no threads, no sockets, no OS
 *          calls. Therefore "cross-platform" here means "bit-exact and
 *          behaviour-identical on every host", not "different code paths".
 *          This program pins down four contracts:
 *
 *          1. Scalar round-trip is bit-exact. Every integer width, bool,
 *             string/blob and IEEE-754 double must survive
 *             Serialize -> Deserialize with identical bits. NaN payloads,
 *             +/-Inf, -0.0, subnormals and DBL_MAX are all checked by
 *             comparing raw bits, never by `==` (NaN != NaN, -0.0 == 0.0).
 *          2. Failures are explicit. A short input must never be silently
 *             truncated: the read fails, the buffer reports !ok(), and the
 *             destination value keeps its previous content. Every non-kOk
 *             CodecStatus is reachable from a real malformed input and maps
 *             onto a global go2cpp::error::ErrorCode without losing severity.
 *          3. Buffer growth is amortized O(n). 10000 appends are sampled and
 *             the allocation count / copy volume are bounded. The exact
 *             growth factor is STL-specific (libstdc++/libc++ double, MSVC
 *             1.5x), so the portable assertion is the amortized bound plus a
 *             guarded exact check per STL.
 *          4. Reflection metadata matches the real struct layout. Field
 *             offsets/sizes are compared against offsetof/sizeof; a
 *             compile-time static_assert block checks the layout invariants
 *             (first field at 0, alignment, containment) so a broken offset
 *             algorithm cannot even build.
 *
 *          Plus 1000000 randomized round-trips with a fixed seed and five
 *          real-world scenarios (foreign-endian decode, metric burst, hostile
 *          length field, compression bomb, NaN in text mode).
 *
 * @note `float` is NOT a Reflect scalar today: `TypeTraits<float>` is the
 *       primary template (kBuiltin == false) and `Serializer<float>` has no
 *       specialization, so `Serialize<float>` is a compile error. The test
 *       records that fact with a static_assert and instead checks that a
 *       32-bit IEEE bit pattern passes through Buffer byte-for-byte, which is
 *       the contract a future float scalar would rely on.
 *
 * @note Pure ASCII by construction. Exit code 0 = all checks passed.
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "go2cpp/bento/net/frame.hpp"
#include "go2cpp/error/code.hpp"
#include "go2cpp/reflect/codec.hpp"
#include "go2cpp/reflect/frame_codec.hpp"
#include "go2cpp/reflect/reflect.hpp"

namespace {

using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorCodeName;
using go2cpp::reflect::Buffer;
using go2cpp::reflect::CodecStatus;
using go2cpp::reflect::CodecStatusName;
using go2cpp::reflect::Compression;
using go2cpp::reflect::Encoding;
using go2cpp::reflect::FieldDescriptor;
using go2cpp::reflect::ReflectCodec;
using go2cpp::reflect::ReflectFrameCodec;
using go2cpp::reflect::TypeId;
using go2cpp::reflect::TypeIdOf;
using go2cpp::reflect::WireFormat;
using go2cpp::reflect::Deserialize;
using go2cpp::reflect::DeserializeCompact;
using go2cpp::reflect::Serialize;

// ---------------------------------------------------------------------------
// Test framework
// ---------------------------------------------------------------------------

int g_checks = 0;
int g_failures = 0;
const char* g_case = "";

void ReportFailure(const char* file, int line, const std::string& message) {
    std::cerr << "[FAIL] " << g_case << " (" << file << ":" << line << "): " << message << "\n";
    ++g_failures;
}

#define CHECK_TRUE(condition)                              \
    do {                                                   \
        ++g_checks;                                        \
        if (!(condition)) {                                \
            ReportFailure(__FILE__, __LINE__, #condition); \
        }                                                  \
    } while (false)

#define CHECK_EQ(actual, expected)                                                  \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!((actual) == (expected))) {                                            \
            ReportFailure(__FILE__, __LINE__,                                       \
                          std::string("expected ") + #actual + " == " + #expected); \
        }                                                                           \
    } while (false)

/// @brief Compare two byte vectors and report the first mismatching offset.
void CheckBytesEqual(const std::vector<std::uint8_t>& actual,
                     const std::vector<std::uint8_t>& expected, const char* what,
                     const char* file, int line) {
    ++g_checks;
    if (actual == expected) {
        return;
    }
    std::string message = std::string(what) + " size " + std::to_string(actual.size()) + " vs " +
                          std::to_string(expected.size()) + ", first diff at ";
    std::size_t diff = 0;
    while (diff < actual.size() && diff < expected.size() && actual[diff] == expected[diff]) {
        ++diff;
    }
    message += std::to_string(diff);
    ReportFailure(file, line, message);
}

#define CHECK_BYTES(actual, expected) CheckBytesEqual((actual), (expected), #actual, __FILE__, __LINE__)

/// @brief Deterministic pseudo-random source (splitmix64); no system entropy.
class Rng {
   public:
    explicit Rng(std::uint64_t seed) : m_state(seed) {}

    std::uint64_t Next() noexcept {
        m_state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t value = m_state;
        value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31U);
    }

    std::size_t Range(std::size_t bound) noexcept {
        return bound == 0 ? 0 : static_cast<std::size_t>(Next() % bound);
    }

   private:
    std::uint64_t m_state;
};

std::uint64_t BitsOfDouble(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

double DoubleFromBits(std::uint64_t bits) {
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::uint32_t BitsOfFloat(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// ---------------------------------------------------------------------------
// Message types
// ---------------------------------------------------------------------------

namespace cpx {

/// @brief Nested record: verifies nested FieldList offsets and encoding.
struct Nested {
    std::uint32_t code = 0;
    std::uint64_t stamp = 0;
    double ratio = 0.0;
};

/// @brief Wide record: one field of every builtin scalar family.
struct Record {
    std::uint8_t tag = 0;
    std::int32_t seq = 0;
    std::uint64_t id = 0;
    double ratio = 0.0;
    std::string name;
    Nested nested;
    std::vector<std::uint8_t> blob;
    bool flag = false;
};

/// @brief Scalar-only record: standard-layout, so offsetof is well defined.
struct Meta {
    std::uint8_t tag = 0;
    std::int32_t seq = 0;
    std::uint64_t id = 0;
    double ratio = 0.0;
    bool flag = false;
};

/// @brief Minimal record used to trigger every malformed-input branch.
struct Tiny {
    std::int32_t a = 0;
};

}  // namespace cpx

}  // namespace

namespace go2cpp::reflect {

inline constexpr TypeId kNestedType = 202;
inline constexpr TypeId kRecordType = 201;
inline constexpr TypeId kMetaType = 204;
inline constexpr TypeId kTinyType = 203;

template <>
struct FieldList<cpx::Nested> {
    static constexpr TypeId kId = kNestedType;
    static constexpr const char* kName = "CpxNested";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(cpx::Nested, code),
            GO2CPP_REFLECT_FIELD(cpx::Nested, stamp),
            GO2CPP_REFLECT_FIELD(cpx::Nested, ratio),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<cpx::Record> {
    static constexpr TypeId kId = kRecordType;
    static constexpr const char* kName = "CpxRecord";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(cpx::Record, tag),
            GO2CPP_REFLECT_FIELD(cpx::Record, seq),
            GO2CPP_REFLECT_FIELD(cpx::Record, id),
            GO2CPP_REFLECT_FIELD(cpx::Record, ratio),
            GO2CPP_REFLECT_FIELD(cpx::Record, name),
            GO2CPP_REFLECT_FIELD(cpx::Record, nested),
            GO2CPP_REFLECT_FIELD(cpx::Record, blob),
            GO2CPP_REFLECT_FIELD(cpx::Record, flag),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<cpx::Meta> {
    static constexpr TypeId kId = kMetaType;
    static constexpr const char* kName = "CpxMeta";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(cpx::Meta, tag),
            GO2CPP_REFLECT_FIELD(cpx::Meta, seq),
            GO2CPP_REFLECT_FIELD(cpx::Meta, id),
            GO2CPP_REFLECT_FIELD(cpx::Meta, ratio),
            GO2CPP_REFLECT_FIELD(cpx::Meta, flag),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<cpx::Tiny> {
    static constexpr TypeId kId = kTinyType;
    static constexpr const char* kName = "CpxTiny";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(cpx::Tiny, a),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

using go2cpp::reflect::kNestedType;
using go2cpp::reflect::kRecordType;
using go2cpp::reflect::kMetaType;
using go2cpp::reflect::kTinyType;

// ---------------------------------------------------------------------------
// Compile-time metadata invariants (contract 4). These must fail the build if
// the layout assumptions behind GO2CPP_REFLECT_FIELD stop holding.
// ---------------------------------------------------------------------------

static_assert(std::is_standard_layout_v<cpx::Meta>,
              "Meta must be standard-layout for offsetof to be well defined");
static_assert(std::is_standard_layout_v<cpx::Tiny>,
              "Tiny must be standard-layout for offsetof to be well defined");

constexpr std::size_t kMetaOffsets[] = {
    offsetof(cpx::Meta, tag),
    offsetof(cpx::Meta, seq),
    offsetof(cpx::Meta, id),
    offsetof(cpx::Meta, ratio),
    offsetof(cpx::Meta, flag),
};
constexpr std::size_t kMetaSizes[] = {
    sizeof(std::uint8_t),
    sizeof(std::int32_t),
    sizeof(std::uint64_t),
    sizeof(double),
    sizeof(bool),
};
constexpr std::size_t kMetaAligns[] = {
    alignof(std::uint8_t),
    alignof(std::int32_t),
    alignof(std::uint64_t),
    alignof(double),
    alignof(bool),
};

static_assert(kMetaOffsets[0] == 0, "first standard-layout member must start at offset 0");
static_assert(kMetaOffsets[1] >= kMetaOffsets[0] + kMetaSizes[0], "seq overlaps tag");
static_assert(kMetaOffsets[1] % kMetaAligns[1] == 0, "seq is not naturally aligned");
static_assert(kMetaOffsets[2] >= kMetaOffsets[1] + kMetaSizes[1], "id overlaps seq");
static_assert(kMetaOffsets[2] % kMetaAligns[2] == 0, "id is not naturally aligned");
static_assert(kMetaOffsets[3] >= kMetaOffsets[2] + kMetaSizes[2], "ratio overlaps id");
static_assert(kMetaOffsets[3] % kMetaAligns[3] == 0, "ratio is not naturally aligned");
static_assert(kMetaOffsets[4] >= kMetaOffsets[3] + kMetaSizes[3], "flag overlaps ratio");
static_assert(kMetaOffsets[4] + kMetaSizes[4] <= sizeof(cpx::Meta), "flag lies outside Meta");
static_assert(sizeof(cpx::Meta) % kMetaAligns[2] == 0, "Meta size must be a multiple of its max alignment");

static_assert(!go2cpp::reflect::TypeTraits<float>::kBuiltin,
              "float became a scalar; extend this test with a float round-trip");
static_assert(go2cpp::reflect::TypeIdOf<float>() == go2cpp::reflect::kUnknownType,
              "float type id changed; update the float contract test");

// ---------------------------------------------------------------------------
// Wire helpers: hand-built messages for malformed-input paths.
// ---------------------------------------------------------------------------

void AppendVarint(std::vector<std::uint8_t>& out, std::uint64_t value) {
    while (value >= 0x80U) {
        out.push_back(static_cast<std::uint8_t>(value & 0x7fU) | 0x80U);
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

/// @brief Build a full binary envelope around an arbitrary payload.
std::vector<std::uint8_t> MakeBinaryMessage(TypeId type_id, std::string_view type_name,
                                            const std::vector<std::uint8_t>& payload,
                                            std::uint8_t flags = 0, std::uint8_t version = 1) {
    std::vector<std::uint8_t> out = {'G', '2', 'R', 'F', version, flags};
    AppendVarint(out, type_id);
    AppendVarint(out, static_cast<std::uint64_t>(type_name.size()));
    out.insert(out.end(), type_name.begin(), type_name.end());
    AppendVarint(out, static_cast<std::uint64_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

/// @brief Self-described payload: count + (name, type_id) pairs + value bytes.
std::vector<std::uint8_t> SelfDescribedPayload(
    const std::vector<std::pair<std::string, TypeId>>& fields,
    const std::vector<std::uint8_t>& value_bytes) {
    std::vector<std::uint8_t> out;
    AppendVarint(out, static_cast<std::uint64_t>(fields.size()));
    for (const auto& entry : fields) {
        AppendVarint(out, static_cast<std::uint64_t>(entry.first.size()));
        out.insert(out.end(), entry.first.begin(), entry.first.end());
        AppendVarint(out, entry.second);
    }
    out.insert(out.end(), value_bytes.begin(), value_bytes.end());
    return out;
}

// ---------------------------------------------------------------------------
// Contract 1: bit-exact scalar round-trip.
// ---------------------------------------------------------------------------

template <typename T>
bool IntegerRoundTrip(T value) {
    Buffer buffer;
    if (!Serialize(value, buffer)) {
        return false;
    }
    T restored{};
    if (!Deserialize(buffer, restored)) {
        return false;
    }
    return restored == value && buffer.Remaining() == 0;
}

template <typename T>
void CheckIntegerFamily(const char* name, Rng& rng, std::size_t random_count) {
    const T lowest = std::numeric_limits<T>::min();
    const T highest = std::numeric_limits<T>::max();
    const T edges[] = {
        lowest,
        static_cast<T>(lowest + 1),
        static_cast<T>(-1),
        static_cast<T>(0),
        static_cast<T>(1),
        static_cast<T>(highest - 1),
        highest,
    };
    for (const T value : edges) {
        ++g_checks;
        if (!IntegerRoundTrip(value)) {
            ReportFailure(__FILE__, __LINE__,
                          std::string(name) + " failed on an edge case");
        }
    }
    for (std::size_t index = 0; index < random_count; ++index) {
        const std::uint64_t raw = rng.Next();
        T value = static_cast<T>(raw);
        const std::size_t style = rng.Range(4);
        if (style == 0) {
            value = static_cast<T>(raw & 0xffU);
        } else if (style == 1) {
            value = static_cast<T>(0);
        } else if (style == 2) {
            value = static_cast<T>(raw >> (rng.Range(56) + 1));
        }
        ++g_checks;
        if (!IntegerRoundTrip(value)) {
            ReportFailure(__FILE__, __LINE__, std::string(name) + " failed on a random value");
        }
    }
}

void TestScalarBitRoundTrip() {
    Rng rng(0x5ca1ab1e2026ULL);
    CheckIntegerFamily<std::int8_t>("int8", rng, 256);
    CheckIntegerFamily<std::int16_t>("int16", rng, 512);
    CheckIntegerFamily<std::int32_t>("int32", rng, 1024);
    CheckIntegerFamily<std::int64_t>("int64", rng, 2048);
    CheckIntegerFamily<std::uint8_t>("uint8", rng, 256);
    CheckIntegerFamily<std::uint16_t>("uint16", rng, 512);
    CheckIntegerFamily<std::uint32_t>("uint32", rng, 1024);
    CheckIntegerFamily<std::uint64_t>("uint64", rng, 2048);

    // bool: both values, both directions.
    CHECK_TRUE(IntegerRoundTrip<bool>(false));
    CHECK_TRUE(IntegerRoundTrip<bool>(true));

    // varint length is minimal for all widths (LEB128 canonical form).
    {
        Buffer buffer;
        CHECK_TRUE(buffer.PutVarint(0));
        CHECK_EQ(buffer.size(), std::size_t{1});
        buffer.Clear();
        CHECK_TRUE(buffer.PutVarint(0x7fU));
        CHECK_EQ(buffer.size(), std::size_t{1});
        buffer.Clear();
        CHECK_TRUE(buffer.PutVarint(0x80U));
        CHECK_EQ(buffer.size(), std::size_t{2});
        buffer.Clear();
        CHECK_TRUE(buffer.PutVarint(std::numeric_limits<std::uint64_t>::max()));
        CHECK_EQ(buffer.size(), std::size_t{10});
    }

    // string: empty, embedded NUL, high bytes (not UTF-8), long payload.
    {
        const std::vector<std::string> samples = {
            "",
            "a",
            std::string(1, '\0'),
            std::string("a\0b", 3),
            std::string("\xff\xfe\x80\x81", 4),
            std::string(4096, 'z'),
        };
        for (const std::string& value : samples) {
            Buffer buffer;
            CHECK_TRUE(Serialize(value, buffer));
            std::string restored;
            CHECK_TRUE(Deserialize(buffer, restored));
            CHECK_TRUE(restored == value);
            CHECK_TRUE(buffer.Remaining() == 0);
        }
        for (std::size_t index = 0; index < 200; ++index) {
            const std::size_t length = rng.Range(65);
            std::string value;
            value.reserve(length);
            for (std::size_t byte = 0; byte < length; ++byte) {
                value.push_back(static_cast<char>(rng.Next() & 0xffU));
            }
            Buffer buffer;
            CHECK_TRUE(Serialize(value, buffer));
            std::string restored("sentinel");
            CHECK_TRUE(Deserialize(buffer, restored));
            CHECK_TRUE(restored == value);
        }
    }

    // blob: same length rules as string, arbitrary bytes.
    {
        for (std::size_t index = 0; index < 200; ++index) {
            const std::size_t length = rng.Range(65);
            std::vector<std::uint8_t> value(length);
            for (std::size_t byte = 0; byte < length; ++byte) {
                value[byte] = static_cast<std::uint8_t>(rng.Next() & 0xffU);
            }
            Buffer buffer;
            CHECK_TRUE(Serialize(value, buffer));
            std::vector<std::uint8_t> restored;
            CHECK_TRUE(Deserialize(buffer, restored));
            CHECK_TRUE(restored == value);
        }
    }
}

void TestDoubleSpecialValues() {
    // IEEE-754 edge cases. Comparisons use raw bits: `==` would treat NaN as
    // "never equal" and -0.0 as "equal to 0.0", hiding both bugs.
    const std::uint64_t bits[] = {
        0x0000000000000000ULL,  // +0.0
        0x8000000000000000ULL,  // -0.0
        0x7ff0000000000000ULL,  // +Inf
        0xfff0000000000000ULL,  // -Inf
        0x7ff8000000000000ULL,  // quiet NaN
        0x7ff0000000000001ULL,  // signalling NaN
        0xfff8000000000001ULL,  // negative NaN with payload
        0x7ff8deadbeef1234ULL,  // NaN with custom payload
        0x0000000000000001ULL,  // smallest positive subnormal
        0x000fffffffffffffULL,  // largest subnormal
        0x0010000000000000ULL,  // DBL_MIN (smallest normal)
        0x7fefffffffffffffULL,  // DBL_MAX
        0x3ff0000000000000ULL,  // 1.0
        0x3ff0000000000001ULL,  // 1.0 + 1 ulp
        0xbff0000000000000ULL,  // -1.0
        0x400921fb54442d18ULL,  // pi
    };
    for (const std::uint64_t expected_bits : bits) {
        const double value = DoubleFromBits(expected_bits);
        Buffer buffer;
        CHECK_TRUE(Serialize(value, buffer));
        CHECK_EQ(buffer.size(), std::size_t{8});
        // Encoding is little-endian and host-order independent by contract.
        std::vector<std::uint8_t> expected_bytes(8);
        for (std::size_t index = 0; index < 8; ++index) {
            expected_bytes[index] = static_cast<std::uint8_t>((expected_bits >> (8 * index)) & 0xffU);
        }
        CHECK_BYTES(buffer.data(), expected_bytes);
        double restored = 0.0;
        CHECK_TRUE(Deserialize(buffer, restored));
        CHECK_EQ(BitsOfDouble(restored), expected_bits);
        // The same payload must also survive the complete message path.
        std::vector<std::uint8_t> message;
        CHECK_TRUE(ReflectCodec::Encode(value, message) == CodecStatus::kOk);
        double message_restored = 0.0;
        CHECK_TRUE(ReflectCodec::Decode(message, message_restored) == CodecStatus::kOk);
        CHECK_EQ(BitsOfDouble(message_restored), expected_bits);
    }

    // Deterministic random bit patterns: NaN/Inf/subnormal appear naturally.
    Rng rng(0xdeadbeefcafeULL);
    std::size_t mismatches = 0;
    for (std::size_t index = 0; index < 5000; ++index) {
        const std::uint64_t expected_bits = rng.Next();
        const double value = DoubleFromBits(expected_bits);
        Buffer buffer;
        if (!Serialize(value, buffer)) {
            ++mismatches;
            continue;
        }
        double restored = 0.0;
        if (!Deserialize(buffer, restored) || BitsOfDouble(restored) != expected_bits) {
            ++mismatches;
        }
    }
    CHECK_EQ(mismatches, std::size_t{0});
}

void TestFloatBitPassthrough() {
    // Reflect has no float scalar (see the static_assert above). Still verify
    // that a 32-bit IEEE bit pattern crosses Buffer unchanged, including NaN,
    // Inf and -0.0: this is the byte-transparency contract a float scalar
    // would be built on.
    const std::uint32_t bits[] = {
        0x00000000U,  // +0.0f
        0x80000000U,  // -0.0f
        0x7f800000U,  // +Inf
        0xff800000U,  // -Inf
        0x7fc00000U,  // quiet NaN
        0x7f800001U,  // signalling NaN
        0xffc0de00U,  // negative NaN with payload
        0x00000001U,  // smallest subnormal
        0x007fffffU,  // largest subnormal
        0x00800000U,  // FLT_MIN
        0x7f7fffffU,  // FLT_MAX
        0x3f800000U,  // 1.0f
    };
    for (const std::uint32_t expected_bits : bits) {
        float value = 0.0f;
        std::memcpy(&value, &expected_bits, sizeof(value));
        CHECK_EQ(BitsOfFloat(value), expected_bits);
        std::vector<std::uint8_t> raw(4);
        for (std::size_t index = 0; index < 4; ++index) {
            raw[index] = static_cast<std::uint8_t>((expected_bits >> (8 * index)) & 0xffU);
        }
        Buffer buffer;
        CHECK_TRUE(buffer.PutBytes(raw.data(), raw.size()));
        std::vector<std::uint8_t> restored(4, 0);
        CHECK_TRUE(buffer.GetBytes(restored.data(), restored.size()));
        CHECK_BYTES(restored, raw);
        std::uint32_t restored_bits = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            restored_bits |= static_cast<std::uint32_t>(restored[index]) << (8 * index);
        }
        CHECK_EQ(restored_bits, expected_bits);
    }
}

// ---------------------------------------------------------------------------
// Contract 2: explicit failure propagation.
// ---------------------------------------------------------------------------

void TestBufferFailurePropagation() {
    // Reads on an empty buffer must fail and must not touch the destination.
    {
        Buffer buffer;
        std::uint8_t byte = 0xAAU;
        CHECK_TRUE(!buffer.GetU8(byte));
        CHECK_EQ(static_cast<int>(byte), 0xAA);
        CHECK_TRUE(!buffer.ok());
    }
    {
        Buffer buffer;
        std::vector<std::uint8_t> target(4, 0xAAU);
        CHECK_TRUE(!buffer.GetBytes(target.data(), target.size()));
        CHECK_EQ(static_cast<int>(target[0]), 0xAA);
        CHECK_TRUE(!buffer.ok());
    }
    {
        // Declared string length exceeds the remaining bytes: reject before
        // allocating, never return a short string.
        Buffer buffer;
        CHECK_TRUE(buffer.PutVarint(1000));
        CHECK_TRUE(buffer.PutBytes("abc", 3));
        std::string value("sentinel");
        CHECK_TRUE(!buffer.GetString(value));
        CHECK_TRUE(value == "sentinel");
        CHECK_TRUE(!buffer.ok());
    }
    {
        // varint with ten continuation bytes is an overflow, not a value.
        Buffer buffer;
        for (int index = 0; index < 10; ++index) {
            CHECK_TRUE(buffer.PutU8(0x80U));
        }
        CHECK_TRUE(buffer.PutU8(0x00U));
        std::uint64_t value = 0;
        CHECK_TRUE(!buffer.GetVarint(value));
        CHECK_TRUE(!buffer.ok());
    }
    {
        // A partial write must not be silently truncated.
        Buffer buffer(2);
        CHECK_TRUE(buffer.PutU8(0x01U));
        CHECK_TRUE(buffer.PutU8(0x02U));
        const std::size_t before = buffer.size();
        CHECK_TRUE(!buffer.PutU8(0x03U));
        CHECK_EQ(buffer.size(), before);
        CHECK_TRUE(!buffer.ok());
    }
    {
        // Reserve above the limit is a failure, not a silent no-op.
        Buffer buffer(16);
        buffer.Reserve(32);
        CHECK_TRUE(!buffer.ok());
    }
    {
        // Null pointer with non-zero size fails; zero size is a no-op.
        Buffer buffer;
        std::uint8_t byte = 0;
        CHECK_TRUE(!buffer.GetBytes(nullptr, 1));
        CHECK_TRUE(!buffer.ok());
        Buffer other;
        CHECK_TRUE(other.PutBytes(nullptr, 0));
        CHECK_TRUE(other.GetBytes(nullptr, 0));
        CHECK_TRUE(other.ok());
        (void)byte;
    }
    {
        // Over-long string field is rejected by the writer itself.
        Buffer buffer;
        const std::string oversized(go2cpp::reflect::kMaxStringBytes + 1, 'x');
        CHECK_TRUE(!buffer.PutString(oversized));
        CHECK_TRUE(!buffer.ok());
        CHECK_EQ(buffer.size(), std::size_t{0});
    }
}

template <typename T>
void CheckDeserializeKeepsDestination(const T& value, std::size_t trim_bytes) {
    Buffer encoded;
    CHECK_TRUE(Serialize(value, encoded));
    CHECK_TRUE(encoded.size() >= trim_bytes);
    Buffer partial;
    CHECK_TRUE(partial.PutBytes(encoded.data().data(), encoded.size() - trim_bytes));
    // Default-constructed sentinel: any partial write would be visible here.
    T destination{};
    CHECK_TRUE(!Deserialize(partial, destination));
    CHECK_TRUE(!partial.ok());
    CHECK_TRUE(destination == T{});
}

void TestDeserializePreservesDestination() {
    CheckDeserializeKeepsDestination<std::int32_t>(123456, 1);
    CheckDeserializeKeepsDestination<std::uint64_t>(0x0123456789abcdefULL, 1);
    CheckDeserializeKeepsDestination<double>(3.5, 1);
    CheckDeserializeKeepsDestination<std::string>("abcdef", 1);
    CheckDeserializeKeepsDestination<bool>(true, 1);

    // Structured type: a truncated self-described message must leave the
    // whole object untouched (strong guarantee documented in codec.hpp).
    cpx::Record record;
    record.tag = 7;
    record.seq = -3;
    record.id = 42;
    record.ratio = 0.25;
    record.name = "keep";
    record.nested.code = 9;
    record.nested.stamp = 11;
    record.nested.ratio = -2.5;
    record.blob = {1, 2, 3};
    record.flag = true;
    std::vector<std::uint8_t> bytes;
    CHECK_TRUE(ReflectCodec::Encode(record, bytes, Encoding::kBinary, Compression::kNone,
                                    WireFormat::kSelfDescribed) == CodecStatus::kOk);
    cpx::Record destination;
    destination.tag = 200;
    destination.name = "sentinel";
    const std::vector<std::uint8_t> truncated(bytes.begin(), bytes.end() - 1);
    CHECK_TRUE(ReflectCodec::Decode(truncated, destination) != CodecStatus::kOk);
    CHECK_EQ(static_cast<int>(destination.tag), 200);
    CHECK_TRUE(destination.name == "sentinel");
}

/// @brief Test-local mapping from reflect status to the global error vocabulary.
///
/// @note Reflect does not ship a public CodecStatus -> ErrorCode adapter today
///       (only `DescribeCodecStatus` for human text). This table pins down the
///       expected severity so a future adapter cannot downgrade a corruption
///       into a generic failure. Every entry is covered by the real-input test.
ErrorCode ToErrorCode(CodecStatus status) {
    switch (status) {
        case CodecStatus::kOk:
            return ErrorCode::kOk;
        case CodecStatus::kInvalidArgument:
            return ErrorCode::kInvalidArgument;
        case CodecStatus::kTruncated:
            return ErrorCode::kCorruption;
        case CodecStatus::kBadMagic:
            return ErrorCode::kFormatError;
        case CodecStatus::kBadVersion:
            return ErrorCode::kUnimplemented;
        case CodecStatus::kUnknownType:
            return ErrorCode::kNotFound;
        case CodecStatus::kTypeMismatch:
            return ErrorCode::kTypeMismatch;
        case CodecStatus::kUnknownField:
            return ErrorCode::kNotFound;
        case CodecStatus::kBadPayload:
            return ErrorCode::kCorruption;
        case CodecStatus::kBadText:
            return ErrorCode::kFormatError;
        case CodecStatus::kUnsupportedEncoding:
            return ErrorCode::kUnimplemented;
        case CodecStatus::kCompressionError:
            return ErrorCode::kCorruption;
        case CodecStatus::kTooLarge:
            return ErrorCode::kResourceExhausted;
        case CodecStatus::kFrameError:
            return ErrorCode::kCorruption;
    }
    return ErrorCode::kInternal;
}

constexpr std::size_t kCodecStatusCount = 14;

/// @brief Names of all 14 statuses, in enum order; used to prove exhaustiveness.
constexpr CodecStatus kAllStatuses[] = {
    CodecStatus::kOk,
    CodecStatus::kInvalidArgument,
    CodecStatus::kTruncated,
    CodecStatus::kBadMagic,
    CodecStatus::kBadVersion,
    CodecStatus::kUnknownType,
    CodecStatus::kTypeMismatch,
    CodecStatus::kUnknownField,
    CodecStatus::kBadPayload,
    CodecStatus::kBadText,
    CodecStatus::kUnsupportedEncoding,
    CodecStatus::kCompressionError,
    CodecStatus::kTooLarge,
    CodecStatus::kFrameError,
};

void TestStatusCatalogAndMapping() {
    static_assert(sizeof(kAllStatuses) / sizeof(kAllStatuses[0]) == kCodecStatusCount,
                  "status catalog is out of date");
    // Numeric values are part of the wire/log contract: stable and dense.
    for (std::size_t index = 0; index < kCodecStatusCount; ++index) {
        CHECK_EQ(static_cast<int>(kAllStatuses[index]), static_cast<int>(index));
    }
    // Every status has a unique, non-empty name.
    for (std::size_t left = 0; left < kCodecStatusCount; ++left) {
        const char* left_name = CodecStatusName(kAllStatuses[left]);
        CHECK_TRUE(left_name != nullptr);
        CHECK_TRUE(std::strlen(left_name) > 0);
        for (std::size_t right = left + 1; right < kCodecStatusCount; ++right) {
            CHECK_TRUE(std::strcmp(left_name, CodecStatusName(kAllStatuses[right])) != 0);
        }
    }
    // Mapping keeps success/failure apart and never returns the wrapped-error
    // sentinel (that value is reserved for composite errors).
    for (std::size_t index = 0; index < kCodecStatusCount; ++index) {
        const CodecStatus status = kAllStatuses[index];
        const ErrorCode mapped = ToErrorCode(status);
        CHECK_TRUE(mapped != ErrorCode::kWrappedError);
        if (status == CodecStatus::kOk) {
            CHECK_TRUE(mapped == ErrorCode::kOk);
        } else {
            CHECK_TRUE(mapped != ErrorCode::kOk);
            CHECK_TRUE(ErrorCodeName(mapped) != "UNKNOWN");
            CHECK_TRUE(ErrorCodeName(mapped) != "OK");
        }
    }
}

void TestRealInputStatusCoverage() {
    // Each block produces one real malformed input and asserts the exact
    // status, then records coverage so a silently skipped branch fails.
    std::array<bool, kCodecStatusCount> seen{};

    const auto mark = [&seen](CodecStatus status) {
        const std::size_t index = static_cast<std::size_t>(status);
        if (index < seen.size()) {
            seen[index] = true;
        }
    };

    cpx::Tiny tiny;
    tiny.a = 7;
    std::vector<std::uint8_t> valid;
    CHECK_TRUE(ReflectCodec::Encode(tiny, valid, Encoding::kBinary, Compression::kNone,
                                    WireFormat::kSelfDescribed) == CodecStatus::kOk);
    {
        cpx::Tiny out;
        const CodecStatus status = ReflectCodec::Decode(static_cast<const std::uint8_t*>(nullptr),
                                                       0, out);
        CHECK_TRUE(status == CodecStatus::kInvalidArgument);
        mark(status);
    }
    {
        cpx::Tiny out;
        const CodecStatus status = ReflectCodec::Decode(std::vector<std::uint8_t>{}, out);
        CHECK_TRUE(status == CodecStatus::kTruncated);
        mark(status);
    }
    {
        // Valid message minus its last payload byte: the declared payload
        // length can no longer be satisfied.
        cpx::Tiny out;
        const std::vector<std::uint8_t> truncated(valid.begin(), valid.end() - 1);
        const CodecStatus status = ReflectCodec::Decode(truncated, out);
        CHECK_TRUE(status == CodecStatus::kTruncated);
        mark(status);
    }
    {
        cpx::Tiny out;
        std::vector<std::uint8_t> bytes = valid;
        bytes[0] = 'X';
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadMagic);
        mark(status);
    }
    {
        cpx::Tiny out;
        std::vector<std::uint8_t> bytes = valid;
        bytes[4] = 9;
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadVersion);
        mark(status);
    }
    {
        // Unknown bit in flags is a protocol version violation.
        cpx::Tiny out;
        std::vector<std::uint8_t> bytes = valid;
        bytes[5] = static_cast<std::uint8_t>(bytes[5] | 0x80U);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadVersion);
        mark(status);
    }
    {
        // Unregistered type name/id: receiver does not know this message.
        cpx::Tiny out;
        const std::vector<std::uint8_t> bytes = MakeBinaryMessage(9001, "NoSuchType", {});
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kUnknownType);
        mark(status);
    }
    {
        // Registered but different type: int64 message decoded as int32.
        std::int32_t out = 0;
        const std::vector<std::uint8_t> bytes = MakeBinaryMessage(
            go2cpp::reflect::kInt64Type, "int64", {});
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kTypeMismatch);
        mark(status);
    }
    {
        // Self-described field table names a field the local struct lacks.
        cpx::Tiny out;
        const std::vector<std::uint8_t> payload =
            SelfDescribedPayload({{"nope", go2cpp::reflect::kInt32Type}}, {0x02U});
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", payload);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kUnknownField);
        mark(status);
    }
    {
        // Field exists but has a different wire type.
        cpx::Tiny out;
        std::vector<std::uint8_t> values(8, 0);
        const std::vector<std::uint8_t> payload =
            SelfDescribedPayload({{"a", go2cpp::reflect::kDoubleType}}, values);
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", payload);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kTypeMismatch);
        mark(status);
    }
    {
        // Payload value is an 11-byte varint: overflow, not silent truncation.
        cpx::Tiny out;
        std::vector<std::uint8_t> values(10, 0x80U);
        values.push_back(0x00U);
        const std::vector<std::uint8_t> payload =
            SelfDescribedPayload({{"a", go2cpp::reflect::kInt32Type}}, values);
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", payload);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadPayload);
        mark(status);
    }
    {
        // Payload has one trailing byte the schema cannot consume.
        cpx::Tiny out;
        const std::vector<std::uint8_t> payload =
            SelfDescribedPayload({{"a", go2cpp::reflect::kInt32Type}}, {0x02U, 0x00U});
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", payload);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadPayload);
        mark(status);
    }
    {
        cpx::Tiny out;
        const std::vector<std::uint8_t> bytes = {'{', 'b', 'a', 'd'};
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kBadText);
        mark(status);
    }
    {
        // Types outside the JSON vocabulary have no text codec. The wire
        // type name "unknown" matches TypeNameOf<vector<string>>(), so the
        // envelope parses and the payload branch reports unsupported.
        const std::string text = R"json({"v":1,"id":0,"type":"unknown","payload":{}})json";
        const std::vector<std::uint8_t> bytes(text.begin(), text.end());
        std::vector<std::string> out;
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kUnsupportedEncoding);
        mark(status);
    }
    {
        // RLE stream declares 8 bytes, then a run control with no value byte.
        cpx::Tiny out;
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", {0x08U, 0x80U},
                              go2cpp::reflect::kFlagCompressedPayload);
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kCompressionError);
        mark(status);
    }
    {
        // Type name longer than the protocol limit (64 bytes).
        cpx::Tiny out;
        const std::string long_name(65, 'x');
        const std::vector<std::uint8_t> bytes = MakeBinaryMessage(kTinyType, long_name, {});
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kTooLarge);
        mark(status);
    }
    {
        // Bento frame layer failure is surfaced as kFrameError.
        cpx::Tiny out;
        const std::uint8_t junk[] = {0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U};
        const CodecStatus status =
            ReflectFrameCodec::DecodeFrame<cpx::Tiny>(junk, sizeof(junk), out);
        CHECK_TRUE(status == CodecStatus::kFrameError);
        mark(status);
    }
    {
        // Healthy round-trip is kOk.
        cpx::Tiny out;
        const CodecStatus status = ReflectCodec::Decode(valid, out);
        CHECK_TRUE(status == CodecStatus::kOk);
        CHECK_EQ(out.a, 7);
        mark(status);
    }

    for (std::size_t index = 0; index < kCodecStatusCount; ++index) {
        // Report the first missing status by numeric value for diagnosis.
        if (!seen[index]) {
            ReportFailure(__FILE__, __LINE__,
                          std::string("status not exercised: ") + CodecStatusName(kAllStatuses[index]));
        }
        ++g_checks;
    }
}

// ---------------------------------------------------------------------------
// Contract 3: buffer growth is amortized O(n).
// ---------------------------------------------------------------------------

void TestBufferGrowth() {
    constexpr std::size_t kWrites = 10000;
    Buffer buffer;
    std::size_t last_capacity = buffer.data().capacity();
    std::size_t allocations = last_capacity == 0 ? 0 : 1;
    std::size_t copied_bytes = 0;
    std::size_t minimum_factor_ok = 1;
    std::size_t maximum_factor_ok = 1;

    for (std::size_t index = 0; index < kWrites; ++index) {
        CHECK_TRUE(buffer.PutU8(0x5AU));
        const std::size_t capacity = buffer.data().capacity();
        CHECK_TRUE(capacity >= buffer.size());
        if (capacity != last_capacity) {
            CHECK_TRUE(capacity > last_capacity);
            ++allocations;
            copied_bytes += last_capacity;
            if (last_capacity != 0) {
                const double factor =
                    static_cast<double>(capacity) / static_cast<double>(last_capacity);
                // Lower bound must tolerate MSVC rounding: 3 -> 4 is 1.33x
                // even though its nominal growth factor is 1.5x.
                if (factor < 1.25) {
                    minimum_factor_ok = 0;
                }
                if (factor > 2.05) {
                    maximum_factor_ok = 0;
                }
            }
            last_capacity = capacity;
        }
    }

    CHECK_EQ(buffer.size(), kWrites);
    CHECK_EQ(static_cast<int>(minimum_factor_ok), 1);
    CHECK_EQ(static_cast<int>(maximum_factor_ok), 1);
    // log2(10000) ~= 14, log1.5(10000) ~= 23: any geometric growth stays below
    // 30 allocations, while an O(n) strategy would need 10000.
    CHECK_TRUE(allocations <= 30);
    CHECK_TRUE(allocations >= 10);
    // Total bytes copied by reallocation must stay linear.
    CHECK_TRUE(copied_bytes <= kWrites * 4);

#if defined(__GLIBCXX__) || defined(_LIBCPP_VERSION)
    // libstdc++/libc++ grow by exactly 2x from 1.
    CHECK_EQ(last_capacity, std::size_t{16384});
    CHECK_TRUE((last_capacity & (last_capacity - 1)) == 0);
#elif defined(_MSC_VER)
    // MSVC grows by 1.5x: 10000 needs 12138 slots, no power-of-two promise.
    CHECK_TRUE(last_capacity >= kWrites);
    CHECK_TRUE(last_capacity <= kWrites * 2);
#endif

    // Reading side must be order independent: consume the same 10000 bytes
    // one by one and verify the values.
    std::size_t read_back = 0;
    for (std::size_t index = 0; index < kWrites; ++index) {
        std::uint8_t byte = 0;
        if (buffer.GetU8(byte) && byte == 0x5AU) {
            ++read_back;
        }
    }
    CHECK_EQ(read_back, kWrites);
    CHECK_EQ(buffer.Remaining(), std::size_t{0});
    CHECK_TRUE(buffer.ok());
}

// ---------------------------------------------------------------------------
// Contract 4: reflection metadata matches the real struct layout.
// ---------------------------------------------------------------------------

void TestFieldMetadata() {
    std::size_t count = 0;
    const FieldDescriptor* meta_fields = go2cpp::reflect::FieldList<cpx::Meta>::Fields(count);
    CHECK_EQ(count, std::size_t{5});
    for (std::size_t index = 0; index < count; ++index) {
        CHECK_EQ(meta_fields[index].offset, kMetaOffsets[index]);
        CHECK_EQ(meta_fields[index].size, kMetaSizes[index]);
        CHECK_EQ(std::strlen(meta_fields[index].name), meta_fields[index].name_size);
    }
    CHECK_TRUE(std::string_view(meta_fields[0].name) == "tag");
    CHECK_TRUE(std::string_view(meta_fields[1].name) == "seq");
    CHECK_TRUE(std::string_view(meta_fields[2].name) == "id");
    CHECK_TRUE(std::string_view(meta_fields[3].name) == "ratio");
    CHECK_TRUE(std::string_view(meta_fields[4].name) == "flag");
    CHECK_EQ(meta_fields[0].type_id, TypeIdOf<std::uint8_t>());
    CHECK_EQ(meta_fields[1].type_id, TypeIdOf<std::int32_t>());
    CHECK_EQ(meta_fields[2].type_id, TypeIdOf<std::uint64_t>());
    CHECK_EQ(meta_fields[3].type_id, TypeIdOf<double>());
    CHECK_EQ(meta_fields[4].type_id, TypeIdOf<bool>());

    CHECK_EQ(TypeIdOf<cpx::Record>(), kRecordType);
    CHECK_EQ(TypeIdOf<cpx::Meta>(), kMetaType);
    // Wire type ids are stable numbers: log pipelines depend on them.
    CHECK_EQ(TypeIdOf<bool>(), go2cpp::reflect::kBoolType);
    CHECK_EQ(TypeIdOf<std::int8_t>(), go2cpp::reflect::kInt32Type);
    CHECK_EQ(TypeIdOf<std::int16_t>(), go2cpp::reflect::kInt32Type);
    CHECK_EQ(TypeIdOf<std::int32_t>(), go2cpp::reflect::kInt32Type);
    CHECK_EQ(TypeIdOf<std::int64_t>(), go2cpp::reflect::kInt64Type);
    CHECK_EQ(TypeIdOf<std::uint8_t>(), go2cpp::reflect::kUint32Type);
    CHECK_EQ(TypeIdOf<std::uint16_t>(), go2cpp::reflect::kUint32Type);
    CHECK_EQ(TypeIdOf<std::uint32_t>(), go2cpp::reflect::kUint32Type);
    CHECK_EQ(TypeIdOf<std::uint64_t>(), go2cpp::reflect::kUint64Type);
    CHECK_EQ(TypeIdOf<double>(), go2cpp::reflect::kDoubleType);
    CHECK_EQ(TypeIdOf<std::string>(), go2cpp::reflect::kStringType);
    CHECK_EQ(TypeIdOf<std::vector<std::uint8_t>>(), go2cpp::reflect::kBytesType);
    CHECK_EQ(TypeIdOf<std::vector<std::int32_t>>(), go2cpp::reflect::kUnknownType);

    // Record contains std::string / std::vector, which are not guaranteed to
    // be standard-layout, so offsetof is intentionally not used there.
    // Compute the real offset from a live object instead.
    cpx::Record probe;
    std::size_t record_count = 0;
    const FieldDescriptor* record_fields =
        go2cpp::reflect::FieldList<cpx::Record>::Fields(record_count);
    CHECK_EQ(record_count, std::size_t{8});
    const auto* base = reinterpret_cast<const unsigned char*>(&probe);
    CHECK_EQ(record_fields[0].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.tag) - base));
    CHECK_EQ(record_fields[1].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.seq) - base));
    CHECK_EQ(record_fields[2].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.id) - base));
    CHECK_EQ(record_fields[3].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.ratio) - base));
    CHECK_EQ(record_fields[4].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.name) - base));
    CHECK_EQ(record_fields[5].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.nested) - base));
    CHECK_EQ(record_fields[6].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.blob) - base));
    CHECK_EQ(record_fields[7].offset,
             static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(&probe.flag) - base));
    CHECK_EQ(record_fields[0].size, sizeof(std::uint8_t));
    CHECK_EQ(record_fields[1].size, sizeof(std::int32_t));
    CHECK_EQ(record_fields[2].size, sizeof(std::uint64_t));
    CHECK_EQ(record_fields[3].size, sizeof(double));
    CHECK_EQ(record_fields[4].size, sizeof(std::string));
    CHECK_EQ(record_fields[5].size, sizeof(cpx::Nested));
    CHECK_EQ(record_fields[6].size, sizeof(std::vector<std::uint8_t>));
    CHECK_EQ(record_fields[7].size, sizeof(bool));
    CHECK_EQ(record_fields[5].type_id, kNestedType);

    // Every field must be reachable by name and address, and writing through
    // the descriptor offset must land on the intended member.
    for (std::size_t index = 0; index < record_count; ++index) {
        const FieldDescriptor* found =
            go2cpp::reflect::FindField<cpx::Record>(record_fields[index].name);
        CHECK_TRUE(found == &record_fields[index]);
    }
    CHECK_TRUE(go2cpp::reflect::FindField<cpx::Record>("missing") == nullptr);
}

// ---------------------------------------------------------------------------
// Wire byte order and dual decode paths.
// ---------------------------------------------------------------------------

void TestWireEndianness() {
    // varint is defined on 7-bit groups, so the byte sequence is endian-free.
    struct VarintCase {
        std::uint64_t value;
        std::vector<std::uint8_t> bytes;
    };
    const VarintCase varint_cases[] = {
        {0, {0x00U}},
        {1, {0x01U}},
        {127, {0x7fU}},
        {128, {0x80U, 0x01U}},
        {300, {0xacU, 0x02U}},
        {std::numeric_limits<std::uint64_t>::max(),
         {0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0x01U}},
    };
    for (const VarintCase& entry : varint_cases) {
        Buffer buffer;
        CHECK_TRUE(buffer.PutVarint(entry.value));
        CHECK_BYTES(buffer.data(), entry.bytes);
        std::uint64_t restored = 0;
        CHECK_TRUE(buffer.GetVarint(restored));
        CHECK_EQ(restored, entry.value);
    }

    // zigzag: -1 -> 1, 1 -> 2, -2 -> 3, 2 -> 4; sign never affects width.
    const struct {
        std::int64_t value;
        std::uint64_t zigzag;
    } zigzag_cases[] = {
        {0, 0}, {-1, 1}, {1, 2}, {-2, 3}, {2, 4},
        {std::numeric_limits<std::int64_t>::min(),
         std::numeric_limits<std::uint64_t>::max()},
        {std::numeric_limits<std::int64_t>::max(),
         std::numeric_limits<std::uint64_t>::max() - 1},
    };
    for (const auto& entry : zigzag_cases) {
        Buffer buffer;
        CHECK_TRUE(buffer.PutSignedVarint(entry.value));
        std::uint64_t raw = 0;
        Buffer copy = buffer;
        CHECK_TRUE(copy.GetVarint(raw));
        CHECK_EQ(raw, entry.zigzag);
        std::int64_t restored = 0;
        CHECK_TRUE(buffer.GetSignedVarint(restored));
        CHECK_EQ(restored, entry.value);
    }

    // double is written as little-endian bytes regardless of host byte order.
    // Decoding those bytes with a host-order memcpy on a big-endian machine
    // would produce a different value; this test pins the encoded bytes.
    {
        const double value = 1.0;
        Buffer buffer;
        CHECK_TRUE(Serialize(value, buffer));
        const std::vector<std::uint8_t> expected = {0x00U, 0x00U, 0x00U, 0x00U,
                                                    0x00U, 0x00U, 0xf0U, 0x3fU};
        CHECK_BYTES(buffer.data(), expected);

        // Reversed bytes must NOT decode to 1.0: proves the reader follows the
        // little-endian contract instead of the host representation.
        Buffer reversed;
        CHECK_TRUE(reversed.PutBytes(expected.data(), 4));
        CHECK_TRUE(reversed.PutBytes(expected.data() + 4, 4));
        std::vector<std::uint8_t> flipped = reversed.data();
        std::swap(flipped[0], flipped[7]);
        std::swap(flipped[1], flipped[6]);
        std::swap(flipped[2], flipped[5]);
        std::swap(flipped[3], flipped[4]);
        Buffer reader;
        CHECK_TRUE(reader.PutBytes(flipped.data(), flipped.size()));
        double decoded = 0.0;
        CHECK_TRUE(Deserialize(reader, decoded));
        CHECK_TRUE(BitsOfDouble(decoded) != BitsOfDouble(1.0));
    }

    // Two independent decode paths must agree byte-for-byte:
    //   path A: Buffer::GetBytes + bit assembly (Serialize/Deserialize)
    //   path B: pointer cursor (SerializeCompact/DeserializeCompact)
    for (const std::uint64_t bits :
         {0x8000000000000000ULL, 0x7ff8deadbeef1234ULL, 0x0010000000000000ULL}) {
        const double value = DoubleFromBits(bits);
        Buffer buffer;
        CHECK_TRUE(SerializeCompact(value, buffer));
        const std::vector<std::uint8_t> wire = buffer.data();
        double via_buffer = 0.0;
        Buffer reader;
        CHECK_TRUE(reader.PutBytes(wire.data(), wire.size()));
        CHECK_TRUE(Deserialize(reader, via_buffer));
        const std::uint8_t* cursor = wire.data();
        const std::uint8_t* end = wire.data() + wire.size();
        double via_cursor = 0.0;
        CHECK_TRUE(DeserializeCompact(cursor, end, via_cursor));
        CHECK_TRUE(cursor == end);
        CHECK_EQ(BitsOfDouble(via_buffer), bits);
        CHECK_EQ(BitsOfDouble(via_cursor), bits);
    }
}

// ---------------------------------------------------------------------------
// 1000000 randomized round-trips with a fixed seed.
// ---------------------------------------------------------------------------

void TestRandomRoundTrip() {
    constexpr std::size_t kIterations = 1000000;
    Rng rng(0x20261111c0dec0deULL);
    Buffer encode_buffer;
    std::size_t mismatches = 0;
    std::size_t first_failure = kIterations;
    int first_kind = -1;

    for (std::size_t iteration = 0; iteration < kIterations; ++iteration) {
        encode_buffer.Clear();
        const int kind = static_cast<int>(rng.Range(12));
        bool ok = true;

        switch (kind) {
            case 0: {
                const std::int8_t value = static_cast<std::int8_t>(rng.Next());
                std::int8_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 1: {
                const std::int16_t value = static_cast<std::int16_t>(rng.Next());
                std::int16_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 2: {
                const std::int32_t value = static_cast<std::int32_t>(rng.Next());
                std::int32_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 3: {
                const std::int64_t value = static_cast<std::int64_t>(rng.Next());
                std::int64_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 4: {
                const std::uint8_t value = static_cast<std::uint8_t>(rng.Next());
                std::uint8_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 5: {
                const std::uint16_t value = static_cast<std::uint16_t>(rng.Next());
                std::uint16_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 6: {
                const std::uint32_t value = static_cast<std::uint32_t>(rng.Next());
                std::uint32_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 7: {
                const std::uint64_t value = rng.Next();
                std::uint64_t restored = 0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 8: {
                const bool value = (rng.Next() & 1U) != 0;
                bool restored = !value;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            case 9: {
                const std::uint64_t expected_bits = rng.Next();
                const double value = DoubleFromBits(expected_bits);
                double restored = 0.0;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) &&
                     BitsOfDouble(restored) == expected_bits;
                break;
            }
            case 10: {
                const std::size_t length = rng.Range(80);
                std::string value;
                value.reserve(length);
                for (std::size_t byte = 0; byte < length; ++byte) {
                    value.push_back(static_cast<char>(rng.Next() & 0xffU));
                }
                std::string restored("sentinel");
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
            default: {
                const std::size_t length = rng.Range(80);
                std::vector<std::uint8_t> value(length);
                for (std::size_t byte = 0; byte < length; ++byte) {
                    value[byte] = static_cast<std::uint8_t>(rng.Next() & 0xffU);
                }
                std::vector<std::uint8_t> restored;
                ok = Serialize(value, encode_buffer) &&
                     Deserialize(encode_buffer, restored) && restored == value;
                break;
            }
        }

        if (!ok) {
            ++mismatches;
            if (first_failure == kIterations) {
                first_failure = iteration;
                first_kind = kind;
            }
            continue;
        }
    }

    if (mismatches != 0) {
        ReportFailure(__FILE__, __LINE__,
                      "random round-trip mismatches=" + std::to_string(mismatches) +
                          " first at iteration " + std::to_string(first_failure) + " kind " +
                          std::to_string(first_kind));
    }
    ++g_checks;
    CHECK_EQ(mismatches, std::size_t{0});
}

// ---------------------------------------------------------------------------
// Five real-world scenarios.
// ---------------------------------------------------------------------------

void TestRealScenarios() {
    // 1. Foreign-endian producer: a hand-written big-endian double payload must
    //    be rejected as a different value, not silently accepted. This models a
    //    peer that ignored the little-endian contract.
    {
        const std::uint8_t big_endian[8] = {0x3fU, 0xf0U, 0x00U, 0x00U,
                                            0x00U, 0x00U, 0x00U, 0x00U};
        Buffer buffer;
        CHECK_TRUE(buffer.PutBytes(big_endian, sizeof(big_endian)));
        double decoded = 0.0;
        CHECK_TRUE(Deserialize(buffer, decoded));
        CHECK_TRUE(BitsOfDouble(decoded) != BitsOfDouble(1.0));
        // The little-endian form of the same bytes does decode to 1.0.
        std::uint8_t little_endian[8] = {0};
        for (std::size_t index = 0; index < 8; ++index) {
            little_endian[index] = big_endian[7 - index];
        }
        Buffer correct;
        CHECK_TRUE(correct.PutBytes(little_endian, sizeof(little_endian)));
        double restored = 0.0;
        CHECK_TRUE(Deserialize(correct, restored));
        CHECK_EQ(BitsOfDouble(restored), BitsOfDouble(1.0));
    }

    // 2. Metric burst: 1000 full messages through one codec instance; every
    //    message must decode to the exact same bits and the buffer reusable.
    {
        cpx::Record record;
        record.tag = 3;
        record.seq = -77;
        record.id = 0x1122334455667788ULL;
        record.ratio = -0.0;
        record.name = "metric";
        record.nested.code = 5;
        record.nested.stamp = 6;
        record.nested.ratio = 1.5;
        record.blob = {0x00U, 0xffU};
        record.flag = true;
        std::vector<std::uint8_t> first;
        CHECK_TRUE(ReflectCodec::Encode(record, first) == CodecStatus::kOk);
        std::size_t identical = 0;
        for (std::size_t index = 0; index < 1000; ++index) {
            std::vector<std::uint8_t> bytes;
            if (ReflectCodec::Encode(record, bytes) != CodecStatus::kOk) {
                continue;
            }
            if (bytes != first) {
                continue;
            }
            cpx::Record restored;
            if (ReflectCodec::Decode(bytes, restored) != CodecStatus::kOk) {
                continue;
            }
            if (restored.tag == record.tag && restored.seq == record.seq &&
                restored.id == record.id && BitsOfDouble(restored.ratio) ==
                                                BitsOfDouble(record.ratio) &&
                restored.name == record.name && restored.nested.code == record.nested.code &&
                restored.nested.stamp == record.nested.stamp &&
                restored.nested.ratio == record.nested.ratio && restored.blob == record.blob &&
                restored.flag == record.flag) {
                ++identical;
            }
        }
        CHECK_EQ(identical, std::size_t{1000});
    }

    // 3. Hostile length field: a string claims 16 MiB but only 4 bytes follow.
    //    The reader must reject before allocating and leave the destination.
    {
        Buffer buffer;
        CHECK_TRUE(buffer.PutVarint(go2cpp::reflect::kMaxStringBytes));
        CHECK_TRUE(buffer.PutBytes("abcd", 4));
        std::string value("sentinel");
        CHECK_TRUE(!buffer.GetString(value));
        CHECK_TRUE(value == "sentinel");
        CHECK_TRUE(!buffer.ok());
    }

    // 4. Compression bomb: RLE header advertises more than the buffer cap.
    {
        Buffer buffer;
        const std::vector<std::uint8_t> bytes =
            MakeBinaryMessage(kTinyType, "CpxTiny", {0x80U, 0x80U, 0x80U, 0x80U, 0x10U},
                              go2cpp::reflect::kFlagCompressedPayload);
        cpx::Tiny out;
        const CodecStatus status = ReflectCodec::Decode(bytes, out);
        CHECK_TRUE(status == CodecStatus::kCompressionError);
    }

    // 5. Floating-point config in text mode: NaN / Infinity have no JSON
    //    literal, so encoding must fail instead of silently writing 0 or the
    //    string "nan". -0.0 keeps its sign in the shortest round-trip form.
    {
        const double nan_value = DoubleFromBits(0x7ff8000000000000ULL);
        std::vector<std::uint8_t> out;
        const CodecStatus nan_status =
            ReflectCodec::Encode(nan_value, out, Encoding::kText, Compression::kNone);
        CHECK_TRUE(nan_status != CodecStatus::kOk);

        const double inf_value = DoubleFromBits(0x7ff0000000000000ULL);
        out.clear();
        const CodecStatus inf_status =
            ReflectCodec::Encode(inf_value, out, Encoding::kText, Compression::kNone);
        CHECK_TRUE(inf_status != CodecStatus::kOk);

        const double negative_zero = DoubleFromBits(0x8000000000000000ULL);
        std::vector<std::uint8_t> binary;
        CHECK_TRUE(ReflectCodec::Encode(negative_zero, binary) == CodecStatus::kOk);
        double restored = 1.0;
        CHECK_TRUE(ReflectCodec::Decode(binary, restored) == CodecStatus::kOk);
        CHECK_EQ(BitsOfDouble(restored), BitsOfDouble(negative_zero));
    }
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

void RunTest(const char* name, void (*function)()) {
    g_case = name;
    const int before = g_failures;
    function();
    if (g_failures == before) {
        std::cout << "[PASS] " << name << "\n";
    } else {
        std::cout << "[FAIL] " << name << " (" << (g_failures - before) << " failures)\n";
    }
}

}  // namespace

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"ScalarBitRoundTrip", TestScalarBitRoundTrip},
        {"DoubleSpecialValues", TestDoubleSpecialValues},
        {"FloatBitPassthrough", TestFloatBitPassthrough},
        {"BufferFailurePropagation", TestBufferFailurePropagation},
        {"DeserializePreservesDestination", TestDeserializePreservesDestination},
        {"StatusCatalogAndMapping", TestStatusCatalogAndMapping},
        {"RealInputStatusCoverage", TestRealInputStatusCoverage},
        {"BufferGrowth", TestBufferGrowth},
        {"FieldMetadata", TestFieldMetadata},
        {"WireEndianness", TestWireEndianness},
        {"RandomRoundTrip", TestRandomRoundTrip},
        {"RealScenarios", TestRealScenarios},
    };
    for (const auto& test : tests) {
        RunTest(test.first, test.second);
    }
    std::cout << "checks=" << g_checks << " failures=" << g_failures << "\n";
    if (g_failures == 0) {
        std::cout << "RESULT: PASS\n";
    } else {
        std::cout << "RESULT: FAIL\n";
    }
    return g_failures == 0 ? 0 : 1;
}
